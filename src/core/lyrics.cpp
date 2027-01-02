#include "lyrics.h"

#include <QRegularExpression>

#include <algorithm>

namespace {

int subsecondToMs(const QString &frac)
{
    if (frac.isEmpty())
        return 0;
    bool ok = false;
    const int value = frac.toInt(&ok);
    if (!ok || value < 0)
        return 0;
    const int length = frac.length();
    if (length < 1 || length > 5)
        return 0;
    static const qint64 powers[] = {1, 10, 100, 1000, 10000, 100000};
    const qint64 denominator = powers[length];
    return static_cast<int>((qint64{value} * 1000 + denominator / 2) / denominator);
}

qint64 readTime(const QVariantMap &map, const QString &primary,
                const QString &fallback)
{
    if (map.contains(primary))
        return map.value(primary).toLongLong();
    return map.value(fallback).toLongLong();
}

QString readString(const QVariantMap &map, const QString &primary,
                   const QString &fallback)
{
    if (map.contains(primary))
        return map.value(primary).toString();
    return map.value(fallback).toString();
}

QVector<LyricRuby> parseRubies(const QVariant &value)
{
    QVector<LyricRuby> out;
    for (const QVariant &rowValue : value.toList()) {
        const QVariantMap row = rowValue.toMap();
        LyricRuby ruby;
        ruby.startMs = readTime(row, QStringLiteral("startMs"),
                                QStringLiteral("startTime"));
        ruby.endMs = readTime(row, QStringLiteral("endMs"),
                              QStringLiteral("endTime"));
        ruby.text = readString(row, QStringLiteral("text"), QStringLiteral("word"));
        ruby.endMs = qMax(ruby.startMs, ruby.endMs);
        if (!ruby.text.isEmpty())
            out.append(std::move(ruby));
    }
    return out;
}

QVector<LyricWord> parseWords(const QVariantList &wordRows)
{
    QVector<LyricWord> out;
    out.reserve(wordRows.size());
    for (const QVariant &wordValue : wordRows) {
        const QVariantMap wordMap = wordValue.toMap();
        LyricWord word;
        word.startMs = readTime(wordMap, QStringLiteral("startMs"),
                                QStringLiteral("startTime"));
        word.endMs = readTime(wordMap, QStringLiteral("endMs"),
                              QStringLiteral("endTime"));
        word.endMs = qMax(word.startMs, word.endMs);
        word.text = readString(wordMap, QStringLiteral("text"),
                               QStringLiteral("word"));
        word.romanization = readString(
            wordMap, QStringLiteral("romanWord"), QStringLiteral("romanization"));
        word.obscene = wordMap.value(QStringLiteral("obscene")).toBool();
        word.ruby = parseRubies(wordMap.value(QStringLiteral("ruby")));
        if (!word.text.isEmpty())
            out.append(std::move(word));
    }
    return out;
}

QVector<LyricLine> parseRich(const QVariantMap &rich)
{
    QVector<LyricLine> out;
    const QVariantList rows = rich.value(QStringLiteral("lines")).toList();
    out.reserve(rows.size());
    for (const QVariant &rowValue : rows) {
        const QVariantMap row = rowValue.toMap();
        if (row.isEmpty())
            continue;

        LyricLine line;
        line.time = readTime(row, QStringLiteral("startMs"),
                             QStringLiteral("startTime"));
        line.endTime = readTime(row, QStringLiteral("endMs"),
                                QStringLiteral("endTime"));
        line.text = readString(row, QStringLiteral("text"),
                               QStringLiteral("word"));
        line.translation = readString(row, QStringLiteral("translation"),
                                      QStringLiteral("translatedLyric"));
        line.romanization = readString(row, QStringLiteral("romanization"),
                                       QStringLiteral("romanLyric"));
        line.background = row.contains(QStringLiteral("background"))
            ? row.value(QStringLiteral("background")).toBool()
            : row.value(QStringLiteral("isBG")).toBool();
        line.agent = row.value(QStringLiteral("agent")).toString();
        line.agentType = row.value(QStringLiteral("agentType")).toString();
        line.duet = row.contains(QStringLiteral("duet"))
            ? row.value(QStringLiteral("duet")).toBool()
            : row.value(QStringLiteral("isDuet")).toBool();
        line.words = parseWords(row.value(QStringLiteral("words")).toList());

        if (line.text.isEmpty()) {
            for (const LyricWord &word : line.words)
                line.text += word.text;
        }
        line.endTime = qMax(line.time, line.endTime);
        if (!line.text.isEmpty() || !line.words.isEmpty())
            out.append(line);
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const LyricLine &a, const LyricLine &b) {
                         return a.time < b.time;
                     });
    return out;
}

} // namespace

namespace LyricsParser {

QVector<LyricLine> parsePayload(const QVariantMap &data)
{
    const QVariantMap rich = data.value(QStringLiteral("lyricsRich")).toMap();
    if (!rich.isEmpty()) {
        QVector<LyricLine> parsed = parseRich(rich);
        if (!parsed.isEmpty())
            return parsed;
    }
    return parseLrc(data.value(QStringLiteral("lyrics")).toString());
}

QVector<LyricLine> parseLrc(const QString &lrc)
{
    QVector<LyricLine> out;
    // 支持 [m:s]、小数 1～5 位（与后端一致）、一行多时间轴；小数按 F/10^L 秒四舍五入为毫秒
    static const QRegularExpression timeRe(R"(\[(\d+):(\d{1,2})(?:\.(\d{1,5}))?\])");
    static const QRegularExpression transRe(R"(^\{["'](.+)["']\}$)");
    static const QRegularExpression offsetRe(
        R"(^\[offset:\s*([+-]?\d+)\]$)", QRegularExpression::CaseInsensitiveOption);

    const QStringList lines = lrc.split(QLatin1Char('\n'));
    qint64 offsetMs = 0;
    for (int i = 0; i < lines.size(); ++i) {
        const QString line = lines[i].trimmed();
        if (line.isEmpty())
            continue;

        const QRegularExpressionMatch offsetMatch = offsetRe.match(line);
        if (offsetMatch.hasMatch()) {
            offsetMs = offsetMatch.captured(1).toLongLong();
            continue;
        }

        QRegularExpressionMatchIterator tagIt = timeRe.globalMatch(line);
        if (!tagIt.hasNext())
            continue;

        QString plain = line;
        plain.remove(timeRe);
        plain = plain.trimmed();

        QString translation;
        if (i + 1 < lines.size()) {
            const auto match = transRe.match(lines[i + 1].trimmed());
            if (match.hasMatch())
                translation = match.captured(1);
        }

        tagIt = timeRe.globalMatch(line);
        while (tagIt.hasNext()) {
            const auto match = tagIt.next();
            const qint64 minutes = match.captured(1).toLongLong();
            const qint64 seconds = match.captured(2).toLongLong();
            const int milliseconds = subsecondToMs(match.captured(3));
            LyricLine parsed;
            parsed.time = qMax<qint64>(0,
                (minutes * 60 + seconds) * 1000 + milliseconds + offsetMs);
            parsed.text = plain;
            parsed.translation = translation;
            out.append(parsed);
        }
    }

    std::sort(out.begin(), out.end(),
              [](const LyricLine &a, const LyricLine &b) { return a.time < b.time; });
    return out;
}

int wordIndexAt(const LyricLine &line, qint64 positionMs)
{
    int index = -1;
    for (int i = 0; i < line.words.size(); ++i) {
        if (positionMs < line.words.at(i).startMs)
            break;
        index = i;
    }
    return index;
}

} // namespace LyricsParser
