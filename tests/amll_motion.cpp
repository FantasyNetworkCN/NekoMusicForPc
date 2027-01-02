#include "core/lyriceffectsettings.h"
#include "core/lyrics.h"
#include "core/lyricsprocessor.h"
#include "ui/amllbackgroundwidget.h"
#include "ui/amlllyricsview.h"

#include <QApplication>
#include <QFontMetricsF>
#include <QSettings>
#include <QTemporaryDir>
#include <QTest>

#include <limits>

static int failures = 0;
static void check(bool condition, const char *description)
{
    if (!condition) {
        qCritical() << "FAIL:" << description;
        ++failures;
    } else {
        qInfo() << "PASS:" << description;
    }
}

static int differingPixels(const QImage &a, const QImage &b)
{
    if (a.size() != b.size())
        return std::numeric_limits<int>::max();
    int count = 0;
    for (int y = 0; y < a.height(); ++y) {
        const QRgb *la = reinterpret_cast<const QRgb *>(a.constScanLine(y));
        const QRgb *lb = reinterpret_cast<const QRgb *>(b.constScanLine(y));
        for (int x = 0; x < a.width(); ++x) {
            if (la[x] != lb[x])
                ++count;
        }
    }
    return count;
}

static qreal alphaCenterY(const QImage &image, const QRect &area)
{
    qreal sum = 0;
    qreal weightedY = 0;
    for (int y = area.top(); y <= area.bottom(); ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = area.left(); x <= area.right(); ++x) {
            const int alpha = qAlpha(row[x]);
            sum += alpha;
            weightedY += y * alpha;
        }
    }
    return sum > 0 ? weightedY / sum : -1.0;
}

static QRect alphaBounds(const QImage &image, int minAlpha = 20)
{
    int left = image.width();
    int top = image.height();
    int right = -1;
    int bottom = -1;
    for (int y = 0; y < image.height(); ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(row[x]) < minAlpha)
                continue;
            left = qMin(left, x);
            top = qMin(top, y);
            right = qMax(right, x);
            bottom = qMax(bottom, y);
        }
    }
    return right >= left && bottom >= top
        ? QRect(QPoint(left, top), QPoint(right, bottom))
        : QRect();
}

static QImage renderView(AmllLyricsView &view)
{
    return view.grab().toImage().convertToFormat(QImage::Format_ARGB32);
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QTemporaryDir temporary;
    if (!temporary.isValid())
        return 1;
    app.setOrganizationName(QStringLiteral("NekoMusicAmllMotionTest"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());

    if (qEnvironmentVariableIsSet("NEKO_UI_TEST_AMLL_GL")) {
        AmllBackgroundWidget background;
        background.resize(360, 240);
        background.setScrimStrength(0.2);
        QPixmap red(64, 64);
        red.fill(QColor("#fe6050"));
        background.setAlbum(red);
        background.show();
        if (!QTest::qWaitFor([&] { return background.isValid(); }, 3000)) {
            check(false, "AMLL 背景可建立 OpenGL 上下文");
            return 1;
        }
        const auto center = [&] {
            const auto frame = background.grabFramebuffer();
            return frame.isNull() ? QColor() : frame.pixelColor(frame.rect().center());
        };
        const QColor initial = center();
        background.setAlbum(red);
        QTest::qWait(320);
        const QColor identical = center();
        check(initial.isValid() && initial.red() > 50
                  && qAbs(initial.red() - identical.red()) <= 2,
              "相同封面交叉淡化时不会暗一下");
        QPixmap blue(64, 64);
        blue.fill(QColor("#507bfe"));
        background.setAlbum(blue);
        QTest::qWait(300);
        const QColor mixing = center();
        QTest::qWait(520);
        const QColor finished = center();
        check(initial.red() > mixing.red() && mixing.red() > finished.red()
                  && initial.blue() < mixing.blue() && mixing.blue() < finished.blue(),
              "不同封面颜色平滑交叉淡化");
        return failures ? 1 : 0;
    }

    {
        QVariantMap ruby{{QStringLiteral("startTime"), 100},
                         {QStringLiteral("endTime"), 300},
                         {QStringLiteral("word"), QStringLiteral("かん")}};
        QVariantMap word{{QStringLiteral("startTime"), 0},
                         {QStringLiteral("endTime"), 800},
                         {QStringLiteral("word"), QStringLiteral("漢")},
                         {QStringLiteral("romanWord"), QStringLiteral("kan")},
                         {QStringLiteral("obscene"), true},
                         {QStringLiteral("ruby"), QVariantList{ruby}}};
        QVariantMap line{{QStringLiteral("startTime"), 0},
                         {QStringLiteral("endTime"), 1000},
                         {QStringLiteral("isDuet"), true},
                         {QStringLiteral("translatedLyric"), QStringLiteral("汉字")},
                         {QStringLiteral("romanLyric"), QStringLiteral("kanji")},
                         {QStringLiteral("words"), QVariantList{word}}};
        QVariantMap rich{{QStringLiteral("lines"), QVariantList{line}}};
        QVariantMap payload{{QStringLiteral("lyricsRich"), rich}};
        const auto parsed = LyricsParser::parsePayload(payload);
        check(parsed.size() == 1 && parsed.first().duet
                  && parsed.first().translation == QStringLiteral("汉字")
                  && parsed.first().romanization == QStringLiteral("kanji")
                  && parsed.first().words.size() == 1
                  && parsed.first().words.first().romanization
                      == QStringLiteral("kan")
                  && parsed.first().words.first().obscene
                  && parsed.first().words.first().ruby.size() == 1
                  && parsed.first().words.first().ruby.first().text
                      == QStringLiteral("かん"),
              "解析 AMLL 对唱、逐词罗马音、注音与不雅词标记");
    }

    {
        QVariantMap solo{{QStringLiteral("startMs"), 1000}, {QStringLiteral("endMs"), 2000},
                         {QStringLiteral("text"), QStringLiteral("右侧")},
                         {QStringLiteral("agent"), QStringLiteral("v2")},
                         {QStringLiteral("agentType"), QStringLiteral("person")},
                         {QStringLiteral("duet"), true}};
        QVariantMap harmony{{QStringLiteral("startMs"), 1100}, {QStringLiteral("endMs"), 1900},
                            {QStringLiteral("text"), QStringLiteral("和声")},
                            {QStringLiteral("background"), true}};
        QVariantMap chorus{{QStringLiteral("startMs"), 2100}, {QStringLiteral("endMs"), 3000},
                           {QStringLiteral("text"), QStringLiteral("合唱")},
                           {QStringLiteral("agentType"), QStringLiteral("group")}};
        QVariantMap rich{{QStringLiteral("lines"), QVariantList{solo, harmony, chorus}}};
        auto result = LyricsProcessor::process(LyricsParser::parsePayload(
            {{QStringLiteral("lyricsRich"), rich}}));
        check(result.hasDuet && result.lines.size() == 3
                  && result.lines[0].agent == QStringLiteral("v2") && result.lines[0].duet
                  && result.lines[1].background && result.lines[1].duet
                  && result.lines[2].agentType == QStringLiteral("group") && !result.lines[2].duet,
              "保留演唱者，和声跟随主行，合唱靠左");
    }

    {
        LyricLine main;
        main.time = 1000;
        main.endTime = 2000;
        main.text = QStringLiteral("主唱");
        main.words = {{1000, 2000, QStringLiteral("主唱")}};
        LyricLine bg;
        bg.time = 800;
        bg.endTime = 2500;
        bg.text = QStringLiteral("合声");
        bg.background = true;
        bg.words = {{800, 2500, QStringLiteral("合声")}};
        LyricLine extraBg = bg;
        extraBg.time = 2200;
        extraBg.endTime = 2600;
        extraBg.words = {{2200, 2600, QStringLiteral("合声")}};

        LyricsProcessor::OptimizeOptions options;
        options.tryAdvanceStartTime = false;
        const auto grouped = LyricsProcessor::process(
            {main, bg, extraBg}, options);
        check(grouped.lines.size() == 3
                  && grouped.lines.at(0).time == 800
                  && grouped.lines.at(0).endTime == 2500
                  && grouped.lines.at(1).background
                  && grouped.lines.at(1).time == 800
                  && grouped.lines.at(1).endTime == 2500
                  && !grouped.lines.at(2).background,
              "同步主歌词与合声时间并合并连续合声行");

        LyricLine first;
        first.time = 0;
        first.endTime = 1200;
        first.text = QStringLiteral("A");
        LyricLine second;
        second.time = 1100;
        second.endTime = 2000;
        second.text = QStringLiteral("B");
        const auto cleaned = LyricsProcessor::optimize(
            {first, second}, options);
        check(cleaned.size() == 2 && cleaned.first().endTime == 1100,
              "清理非刻意的短重叠");

        LyricLine firstOverlap;
        firstOverlap.time = 0;
        firstOverlap.endTime = 2000;
        firstOverlap.text = QStringLiteral("A");
        LyricLine secondOverlap;
        secondOverlap.time = 1500;
        secondOverlap.endTime = 2600;
        secondOverlap.text = QStringLiteral("B");
        const auto keptOverlap = LyricsProcessor::optimize(
            {firstOverlap, secondOverlap}, options);
        check(keptOverlap.first().endTime == 2000,
              "保留至少 500ms 的有意重叠");

        LyricLine earlyA;
        earlyA.time = 0;
        earlyA.endTime = 1000;
        earlyA.text = QStringLiteral("A");
        LyricLine earlyB;
        earlyB.time = 2000;
        earlyB.endTime = 3000;
        earlyB.text = QStringLiteral("B");
        LyricsProcessor::OptimizeOptions advanceOptions = options;
        advanceOptions.tryAdvanceStartTime = true;
        const auto advanced = LyricsProcessor::optimize(
            {earlyA, earlyB}, advanceOptions);
        check(advanced.size() == 2 && advanced.at(1).time == 1400,
              "按 AMLL 策略提前点亮下一句");

        LyricLine masked;
        masked.time = 0;
        masked.endTime = 1000;
        masked.text = QStringLiteral("Fuck you");
        masked.words = {{0, 1000, QStringLiteral("Fuck you"), QString(),
                         true, {}}};
        const auto fullMask = LyricsProcessor::process(
            {masked}, options, LyricsProcessor::MaskMode::FullMask);
        const auto partialMask = LyricsProcessor::process(
            {masked}, options, LyricsProcessor::MaskMode::PartialMask);
        check(fullMask.lines.first().words.first().text
                  == QStringLiteral("**** ***")
                  && partialMask.lines.first().words.first().text
                      == QStringLiteral("F*** **u"),
              "完整与部分不雅词遮罩均按 AMLL 规则生效");
    }

    {
        AmllLyricsView sweep;
        sweep.resize(460, 300);
        auto &effects = LyricEffectSettings::instance();
        const bool wordFloat = effects.wordFloat();
        effects.setWordFloat(false);
        LyricLine phrase;
        phrase.time = 1000;
        phrase.endTime = 1600;
        phrase.text = QStringLiteral("MMMM");
        phrase.words = {{1000, 1600, phrase.text}};
        sweep.setLyrics({phrase});
        sweep.setPosition(1150, true);
        sweep.show();
        QTest::qWait(240);

        const auto capture = [&] {
            return sweep.grab().toImage().convertToFormat(QImage::Format_ARGB32);
        };
        sweep.setPlaying(true);
        sweep.setPosition(1150);
        const auto first = capture();
        QTest::qWait(72);
        const auto midway = capture();
        QTest::qWait(120);
        const auto bounded = capture();
        check(differingPixels(first, midway) > 30 && differingPixels(midway, bounded) > 30,
              "引擎进度通知之间仍有连续扫光");
        QTest::qWait(180);
        check(differingPixels(bounded, capture()) == 0,
              "进度停滞时扫光不会无限向前");
        sweep.setPosition(1350);
        sweep.setPlaying(false);
        const auto paused = capture();
        QTest::qWait(170);
        check(differingPixels(paused, capture()) == 0, "暂停时逐字动效停在原处");
        sweep.setPosition(1040, true);
        check(differingPixels(paused, capture()) > 30, "回跳会立即回正扫光位置");
        effects.setWordFloat(wordFloat);
    }

    {
        AmllLyricsView interlude;
        interlude.resize(460, 380);
        LyricLine before;
        before.time = 0;
        before.endTime = 2000;
        before.text = QStringLiteral("Before the break");
        LyricLine after;
        after.time = 10000;
        after.endTime = 12000;
        after.text = QStringLiteral("After the break");
        interlude.setLyrics({before, after});
        interlude.show();
        QTest::qWait(280);
        const auto capture = [&] {
            return interlude.grab().toImage().convertToFormat(QImage::Format_ARGB32);
        };
        const auto beforeGap = capture();
        interlude.setPosition(2000, true);
        check(differingPixels(beforeGap, capture()) == 0,
              "进入间奏的首帧不会突然插入留白或圆点");
        QTest::qWait(280);
        const auto inGap = capture();
        check(differingPixels(beforeGap, inGap) > 100, "间奏圆点和留白渐入");
        interlude.setPosition(10000, true);
        check(differingPixels(inGap, capture()) == 0,
              "间奏结束时留白不会立即消失");
    }

    {
        auto &effects = LyricEffectSettings::instance();
        const bool savedWordSweep = effects.wordSweep();
        const bool savedEmphasisGlow = effects.emphasisGlow();
        const bool savedDistanceBlur = effects.distanceBlur();
        effects.setWordSweep(false);
        effects.setEmphasisGlow(false);
        effects.setDistanceBlur(false);

        AmllLyricsView lift;
        lift.resize(360, 280);
        lift.setTextStyle(Qt::white, QColor(255, 255, 255, 77), Qt::white, 64);
        LyricLine phrase;
        phrase.time = 1000;
        phrase.endTime = 3600;
        phrase.text = QStringLiteral("MM");
        phrase.words = {{2000, 2700, phrase.text}};
        lift.setLyrics({phrase});
        lift.setPosition(2000, true);
        lift.show();
        QTest::qWait(220);
        const auto captureLift = [&] {
            return lift.grab().toImage().convertToFormat(QImage::Format_ARGB32);
        };
        const auto baseline = captureLift();
        QFont mainFont = lift.font();
        mainFont.setPixelSize(64);
        mainFont.setWeight(QFont::Normal);
        mainFont.setHintingPreference(QFont::PreferNoHinting);
        const int half = qRound((34 + QFontMetricsF(mainFont).horizontalAdvance(QLatin1Char('M')))
                                * baseline.devicePixelRatio());
        const QRect left(0, 0, half, baseline.height());
        const QRect right(half, 0, baseline.width() - half, baseline.height());
        const qreal leftBaseline = alphaCenterY(baseline, left);
        const qreal rightBaseline = alphaCenterY(baseline, right);
        lift.setPosition(2025);
        check(leftBaseline >= 0 && rightBaseline >= 0
                  && qAbs(leftBaseline - alphaCenterY(captureLift(), left)) < 0.65,
              "逐字上浮从基线柔和起步");
        lift.setPosition(2240);
        const auto rising = captureLift();
        const qreal leftRise = leftBaseline - alphaCenterY(rising, left);
        const qreal rightRise = rightBaseline - alphaCenterY(rising, right);
        check(leftRise > 1.0 && rightRise > 0.25 && leftRise > rightRise + 0.15,
              "同一词的字形按扫光方向依次上浮");
        lift.setPosition(2650);
        const auto lifted = captureLift();
        check(leftBaseline - alphaCenterY(lifted, left) > leftRise + 0.75,
              "上浮过程平滑推进至最终高度");
        lift.setPosition(500, true);
        check(differingPixels(lifted, captureLift()) == 0,
              "回跳时淡出的旧歌词不会立刻掉回基线");

        AmllLyricsView roll;
        roll.resize(360, 400);
        LyricLine previous;
        previous.time = 1000;
        previous.endTime = 2000;
        previous.text = QStringLiteral("I");
        previous.words = {{1000, 2000, previous.text}};
        LyricLine next;
        next.time = 2000;
        next.endTime = 3000;
        next.text = QStringLiteral("MMMM");
        next.words = {{2000, 3000, next.text}};
        roll.setLyrics({previous, next});
        roll.setPosition(1950, true);
        roll.show();
        QTest::qWait(220);
        const auto nextLineY = [&] {
            const QImage frame = roll.grab().toImage().convertToFormat(QImage::Format_ARGB32);
            const int x = qRound(65 * frame.devicePixelRatio());
            return alphaCenterY(frame, QRect(x, 0, frame.width() - x, frame.height()));
        };
        const qreal before = nextLineY();
        roll.setPosition(2000);
        const qreal firstFrame = nextLineY();
        QTest::qWait(95);
        const qreal during = nextLineY();
        QTest::qWait(500);
        const qreal after = nextLineY();
        check(after > 0 && qAbs(firstFrame - before) < 1.0
                  && before > during + 8.0 && during > after + 8.0,
              "自动切行连续上移，不在换句首帧瞬移");
        effects.setWordSweep(savedWordSweep);
        effects.setEmphasisGlow(savedEmphasisGlow);
        effects.setDistanceBlur(savedDistanceBlur);
    }

    {
        AmllLyricsView left;
        AmllLyricsView right;
        left.resize(460, 260);
        right.resize(460, 260);
        left.setTextStyle(Qt::white, QColor(255, 255, 255, 90), Qt::white, 40);
        right.setTextStyle(Qt::white, QColor(255, 255, 255, 90), Qt::white, 40);
        LyricLine normal;
        normal.time = 0;
        normal.endTime = 2000;
        normal.text = QStringLiteral("A");
        normal.words = {{0, 2000, normal.text}};
        left.setLyrics({normal});
        LyricLine duet = normal;
        duet.duet = true;
        right.setLyrics({duet});
        left.setPosition(500, true);
        right.setPosition(500, true);
        left.show();
        right.show();
        QTest::qWait(520);
        const QRect leftBounds = alphaBounds(renderView(left));
        const QRect rightBounds = alphaBounds(renderView(right));
        check(!leftBounds.isEmpty() && !rightBounds.isEmpty()
                  && leftBounds.center().x() < 200
                  && rightBounds.center().x() > 260,
              "对唱歌词行按 AMLL 规则右对齐并保留左右安全边距");
    }

    {
        auto makeChorusView = [](AmllLyricsView &view, bool withChorus) {
            view.setEnableSpring(false);
            view.resize(520, 300);
            view.setTextStyle(Qt::white, QColor(255, 255, 255, 80), Qt::white, 40);
            LyricLine main;
            main.time = 1000;
            main.endTime = 3000;
            main.text = QStringLiteral("Main line");
            main.words = {{1000, 1500, QStringLiteral("Main")},
                          {1500, 3000, QStringLiteral(" line")}};
            QVector<LyricLine> lines{main};
            if (withChorus) {
                LyricLine chorus;
                chorus.time = 1000;
                chorus.endTime = 3000;
                chorus.background = true;
                chorus.text = QStringLiteral("Harmony");
                chorus.words = {{1000, 3000, chorus.text}};
                lines.append(chorus);
            }
            view.setLyrics(lines);
        };
        AmllLyricsView plain;
        AmllLyricsView chorus;
        makeChorusView(plain, false);
        makeChorusView(chorus, true);
        plain.setPlaying(true);
        chorus.setPlaying(true);
        plain.setPosition(0, true);
        chorus.setPosition(0, true);
        plain.show();
        chorus.show();
        QTest::qWait(520);
        check(differingPixels(renderView(plain), renderView(chorus)) == 0,
              "播放中非当前歌词组的合声不占位也不提前显示");
        plain.setPosition(1600, true);
        chorus.setPosition(1600, true);
        QTest::qWait(650);
        const QImage plainImage = renderView(plain);
        const QImage chorusImage = renderView(chorus);
        check(differingPixels(plainImage, chorusImage) > 120,
              "主歌词激活时合声随组展开并显示");
    }

    {
        AmllLyricsView first;
        first.setEnableSpring(false);
        first.resize(480, 300);
        first.setTextStyle(Qt::white, QColor(255, 255, 255, 80), Qt::white, 40);
        LyricLine main;
        main.time = 1000;
        main.endTime = 3000;
        main.text = QStringLiteral("Main");
        main.words = {{2000, 3000, QStringLiteral("Main")}};
        LyricLine chorus;
        chorus.time = 1000;
        chorus.endTime = 3000;
        chorus.background = true;
        chorus.text = QStringLiteral("Harmony");
        chorus.words = {{1000, 1500, QStringLiteral("Harmony")}};
        first.setLyrics({main, chorus});
        first.setPlaying(true);
        first.setPosition(1500, true);
        first.show();
        QTest::qWait(80);
        const QImage aboveImage = renderView(first);
        first.setAlwaysPostpositionBackground(true);
        const QImage belowImage = renderView(first);
        check(differingPixels(aboveImage, belowImage) > 100,
              "合声早于主歌词开始时可按选项固定显示在主歌词下方");
    }

    {
        AmllLyricsView base;
        AmllLyricsView rich;
        base.resize(420, 320);
        rich.resize(420, 320);
        base.setTextStyle(Qt::white, QColor(255, 255, 255, 80), Qt::white, 44);
        rich.setTextStyle(Qt::white, QColor(255, 255, 255, 80), Qt::white, 44);
        LyricLine plainLine;
        plainLine.time = 0;
        plainLine.endTime = 2400;
        plainLine.text = QStringLiteral("漢");
        plainLine.words = {{0, 2400, QStringLiteral("漢")}};
        LyricLine rubyLine = plainLine;
        rubyLine.words[0].ruby = {{0, 1200, QStringLiteral("かん")}};
        LyricLine wordRoman = plainLine;
        wordRoman.words[0].romanization = QStringLiteral("kan");
        LyricLine subLines = plainLine;
        subLines.translation = QStringLiteral("汉字");
        subLines.romanization = QStringLiteral("kanji");

        base.setLyrics({plainLine});
        base.setPosition(600, true);
        base.show();
        QTest::qWait(520);
        const QImage baseImage = renderView(base);

        rich.setLyrics({rubyLine});
        rich.setPosition(600, true);
        rich.show();
        QTest::qWait(520);
        check(differingPixels(baseImage, renderView(rich)) > 50,
              "AMLL 注音显示在主字形上方");

        rich.setLyrics({wordRoman});
        rich.setPosition(600, true);
        QTest::qWait(520);
        check(differingPixels(baseImage, renderView(rich)) > 40,
              "逐词罗马音显示在对应歌词词下方");

        rich.setLyrics({subLines});
        rich.setPosition(600, true);
        QTest::qWait(520);
        check(differingPixels(baseImage, renderView(rich)) > 80,
              "翻译与整行罗马音按翻译在前、音译在后显示");

        rich.setLyrics({plainLine});
        rich.setPosition(600, true);
        QTest::qWait(520);
        rich.setWordFadeWidth(0.1);
        const QImage narrowFade = renderView(rich);
        rich.setWordFadeWidth(1.0);
        const QImage wideFade = renderView(rich);
        check(differingPixels(narrowFade, wideFade) > 20,
              "扫光渐变宽度实时改变逐字过渡");
    }

    {
        AmllLyricsView view;
        view.resize(500, 360);
        view.setTextStyle(Qt::white, QColor(255, 255, 255, 80), Qt::white, 38);
        LyricLine earlier;
        earlier.time = 0;
        earlier.endTime = 2000;
        earlier.text = QStringLiteral("Earlier line");
        earlier.words = {{0, 2000, earlier.text}};
        LyricLine current;
        current.time = 2000;
        current.endTime = 4000;
        current.text = QStringLiteral("Current line");
        current.words = {{2000, 4000, current.text}};
        view.setLyrics({earlier, current});
        view.setPlaying(true);
        view.setPosition(2500, true);
        view.show();
        QTest::qWait(650);
        const QImage showPassed = renderView(view);
        view.setHidePassedLines(true);
        const QImage hidePassed = renderView(view);
        check(differingPixels(showPassed, hidePassed) > 100,
              "隐藏已唱歌词可立即生效");
    }

    return failures ? 1 : 0;
}
