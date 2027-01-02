#include "lyricsprocessor.h"

#include <QStringList>
#include <QTextBoundaryFinder>

#include <algorithm>
#include <limits>

namespace {

bool isCjkChar(QChar ch)
{
    const ushort u = ch.unicode();
    return (u >= 0x1100 && u <= 0x11ff)
        || (u >= 0x2000 && u <= 0x33ff)
        || (u >= 0x3400 && u <= 0x4dbf)
        || (u >= 0x4e00 && u <= 0x9fff)
        || (u >= 0xf900 && u <= 0xfaff)
        || (u >= 0xfe30 && u <= 0xfe4f)
        || (u >= 0xff00 && u <= 0xffef)
        || (u >= 0x20000 && u <= 0x3ffff);
}

QString collapseWhitespace(const QString &text)
{
    QString out;
    out.reserve(text.size());
    bool inWhitespace = false;
    for (QChar ch : text) {
        if (ch.isSpace()) {
            if (!inWhitespace)
                out.append(QLatin1Char(' '));
            inWhitespace = true;
        } else {
            out.append(ch);
            inWhitespace = false;
        }
    }
    return out;
}

void normalizeSpaces(QVector<LyricLine> &lines)
{
    for (LyricLine &line : lines) {
        for (LyricWord &word : line.words)
            word.text = collapseWhitespace(word.text);
    }
}

void resetLineTimestamps(QVector<LyricLine> &lines)
{
    for (LyricLine &line : lines) {
        if (line.words.size() == 1
            && line.words.first().startMs == 0
            && line.words.first().endMs == 0
            && (line.time != 0 || line.endTime != 0)) {
            line.words.first().startMs = line.time;
            line.words.first().endMs = line.endTime;
        } else if (!line.words.isEmpty()) {
            line.time = line.words.first().startMs;
            line.endTime = line.words.last().endMs;
        }
    }
}

void convertExcessiveBackgroundLines(QVector<LyricLine> &lines)
{
    int consecutiveBackground = 0;
    for (int i = 0; i < lines.size(); ++i) {
        LyricLine &line = lines[i];
        if (line.background) {
            ++consecutiveBackground;
            if (i == 0 || consecutiveBackground > 1)
                line.background = false;
            else
                line.duet = lines.at(i - 1).duet;
        } else {
            consecutiveBackground = 0;
        }
    }
}

void syncMainAndBackgroundLines(QVector<LyricLine> &lines)
{
    for (int i = lines.size() - 1; i >= 0; --i) {
        LyricLine &line = lines[i];
        if (line.background)
            continue;
        if (i + 1 >= lines.size() || !lines.at(i + 1).background)
            continue;

        LyricLine &backgroundLine = lines[i + 1];
        qint64 start = qMin(line.time, backgroundLine.time);
        qint64 end = qMax(line.endTime, backgroundLine.endTime);
        const auto includeWords = [&start, &end](const QVector<LyricWord> &words) {
            for (const LyricWord &word : words) {
                if (word.text.trimmed().isEmpty())
                    continue;
                start = qMin(start, word.startMs);
                end = qMax(end, word.endMs);
            }
        };
        includeWords(line.words);
        includeWords(backgroundLine.words);
        line.time = start;
        line.endTime = end;
        backgroundLine.time = start;
        backgroundLine.endTime = end;
    }
}

void sortLyricLines(QVector<LyricLine> &lines)
{
    struct Group {
        QVector<LyricLine> items;
        qint64 startMs = 0;
        int originalIndex = 0;
    };

    QVector<Group> groups;
    for (int i = 0; i < lines.size(); ++i) {
        Group group;
        group.items.append(lines.at(i));
        group.startMs = lines.at(i).time;
        group.originalIndex = groups.size();
        if (!lines.at(i).background && i + 1 < lines.size()
            && lines.at(i + 1).background) {
            ++i;
            group.items.append(lines.at(i));
        }
        groups.append(std::move(group));
    }

    std::stable_sort(groups.begin(), groups.end(), [](const Group &a, const Group &b) {
        if (a.startMs != b.startMs)
            return a.startMs < b.startMs;
        return a.originalIndex < b.originalIndex;
    });

    lines.clear();
    lines.reserve(groups.size() * 2);
    for (const Group &group : groups) {
        for (const LyricLine &line : group.items)
            lines.append(line);
    }
}

void cleanUnintentionalOverlaps(QVector<LyricLine> &lines,
                                bool syncBackgroundLines)
{
    for (int i = 0; i + 1 < lines.size(); ++i) {
        LyricLine &line = lines[i];
        if (line.background)
            continue;

        for (int j = i + 1; j < lines.size(); ++j) {
            const LyricLine &nextLine = lines.at(j);
            if (nextLine.background)
                continue;

            const qint64 overlap = line.endTime - nextLine.time;
            if (overlap <= 0)
                break;

            const qint64 nextDuration = nextLine.endTime - nextLine.time;
            const qreal percentageThreshold = nextDuration * 0.1;
            const bool intentional = overlap >= 500
                || (overlap > 100 && overlap > percentageThreshold);
            if (intentional)
                continue;

            line.endTime = nextLine.time;
            if (syncBackgroundLines && i + 1 < lines.size()
                && lines.at(i + 1).background) {
                lines[i + 1].endTime = nextLine.time;
            }
            break;
        }
    }
}

void tryAdvanceStartTime(QVector<LyricLine> &lines, bool syncBackgroundLines)
{
    constexpr qint64 kDefaultAdvance = 600;
    constexpr qint64 kOverlapAdvance = 400;
    constexpr qreal kOverlapRatio = 0.7;

    qint64 prevLineStart = 0;
    qint64 prevLineEnd = 0;
    qint64 prevGroupStart = 0;
    qint64 prevGroupEnd = 0;
    bool hasPrevLine = false;

    for (int i = 0; i < lines.size(); ++i) {
        LyricLine &line = lines[i];
        if (line.background)
            continue;

        const qint64 originalStart = line.time;
        const qint64 originalEnd = line.endTime;
        qint64 targetAdvance = 0;
        qint64 safeBoundary = 0;

        if (hasPrevLine) {
            if (originalStart >= prevLineEnd) {
                targetAdvance = kDefaultAdvance;
                safeBoundary = prevGroupEnd;
            } else {
                const qint64 overlap = prevLineEnd - originalStart;
                targetAdvance = overlap < kOverlapAdvance
                    ? qint64(overlap * kOverlapRatio)
                    : kOverlapAdvance;
                safeBoundary = prevLineStart;
            }
        } else {
            targetAdvance = kDefaultAdvance;
            safeBoundary = 0;
        }

        const qint64 newStart = qMax(safeBoundary, line.time - targetAdvance);
        if (newStart < line.time)
            line.time = newStart;

        if (syncBackgroundLines && i + 1 < lines.size()
            && lines.at(i + 1).background) {
            lines[i + 1].time = line.time;
        }

        if (hasPrevLine) {
            const bool overlapsPrevGroup = originalStart < prevGroupEnd
                && originalEnd > prevGroupStart;
            if (overlapsPrevGroup) {
                prevGroupStart = qMin(prevGroupStart, originalStart);
                prevGroupEnd = qMax(prevGroupEnd, originalEnd);
            } else {
                prevGroupStart = originalStart;
                prevGroupEnd = originalEnd;
            }
        } else {
            prevGroupStart = originalStart;
            prevGroupEnd = originalEnd;
        }

        prevLineStart = line.time;
        prevLineEnd = originalEnd;
        hasPrevLine = true;
    }
}

QString maskText(const QString &text, LyricsProcessor::MaskMode mode, QChar maskChar)
{
    if (mode == LyricsProcessor::MaskMode::Disabled)
        return text;
    if (mode == LyricsProcessor::MaskMode::FullMask) {
        const auto graphemes = LyricsProcessor::graphemeSegments(text);
        QString out;
        out.reserve(text.size());
        for (const QString &grapheme : graphemes) {
            if (grapheme.trimmed().isEmpty())
                out += grapheme;
            else
                out += maskChar;
        }
        return out;
    }

    const auto graphemes = LyricsProcessor::graphemeSegments(text);
    QStringList visible;
    for (const QString &grapheme : graphemes) {
        if (!grapheme.trimmed().isEmpty())
            visible.append(grapheme);
    }
    if (visible.size() <= 2)
        return maskText(text, LyricsProcessor::MaskMode::FullMask, maskChar);

    int visibleIndex = 0;
    QString out;
    out.reserve(text.size());
    for (const QString &grapheme : graphemes) {
        if (grapheme.trimmed().isEmpty()) {
            out += grapheme;
            continue;
        }
        if (visibleIndex == 0 || visibleIndex == visible.size() - 1)
            out += grapheme;
        else
            out += maskChar;
        ++visibleIndex;
    }
    return out;
}

void applyMasks(QVector<LyricLine> &lines, LyricsProcessor::MaskMode mode,
                QChar maskChar)
{
    if (mode == LyricsProcessor::MaskMode::Disabled)
        return;
    for (LyricLine &line : lines) {
        for (LyricWord &word : line.words) {
            if (word.obscene)
                word.text = maskText(word.text, mode, maskChar);
        }
    }
}

} // namespace

namespace LyricsProcessor {

QVector<QString> graphemeSegments(const QString &text)
{
    QVector<QString> out;
    QTextBoundaryFinder boundary(QTextBoundaryFinder::Grapheme, text);
    int offset = 0;
    while (offset < text.size()) {
        boundary.setPosition(offset);
        int next = boundary.toNextBoundary();
        if (next <= offset || next > text.size())
            next = offset + (text.at(offset).isHighSurrogate() ? 2 : 1);
        out.append(text.mid(offset, next - offset));
        offset = next;
    }
    return out;
}

bool isCjkText(const QString &text)
{
    if (text.isEmpty())
        return false;
    for (QChar ch : text) {
        if (!isCjkChar(ch))
            return false;
    }
    return true;
}

QVector<LyricLine> optimize(const QVector<LyricLine> &source,
                            const OptimizeOptions &options)
{
    QVector<LyricLine> lines = source;
    if (options.normalizeSpaces)
        normalizeSpaces(lines);
    if (options.resetLineTimestamps)
        resetLineTimestamps(lines);
    convertExcessiveBackgroundLines(lines);
    if (options.syncMainAndBackgroundLines)
        syncMainAndBackgroundLines(lines);
    sortLyricLines(lines);
    if (options.cleanUnintentionalOverlaps)
        cleanUnintentionalOverlaps(lines, options.syncMainAndBackgroundLines);
    if (options.tryAdvanceStartTime)
        tryAdvanceStartTime(lines, options.syncMainAndBackgroundLines);
    return lines;
}

Result process(const QVector<LyricLine> &source,
               const OptimizeOptions &options,
               MaskMode maskMode,
               QChar maskChar)
{
    Result result;
    result.lines = optimize(source, options);

    bool nonDynamic = !result.lines.isEmpty();
    for (const LyricLine &line : result.lines) {
        if (line.words.size() > 1)
            nonDynamic = false;
        if (line.duet)
            result.hasDuet = true;
    }
    result.nonDynamic = nonDynamic;
    applyMasks(result.lines, maskMode,
               maskChar.isNull() ? QLatin1Char('*') : maskChar);
    return result;
}

} // namespace LyricsProcessor
