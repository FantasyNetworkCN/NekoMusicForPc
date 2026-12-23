#pragma once

#include "lyrics.h"

#include <QChar>
#include <QString>
#include <QVector>

/**
 * AMLL 歌词数据管线。
 *
 * 对应上游 @applemusic-like-lyrics/core 的 LyricDataManager 与
 * optimizeLyricLines：规范化空格、重建行时间、合并背景人声、稳定排序、
 * 清理非刻意重叠、提前点亮以及不雅词遮罩。
 */
namespace LyricsProcessor {

enum class MaskMode {
    Disabled,
    FullMask,
    PartialMask,
};

struct OptimizeOptions {
    bool normalizeSpaces = true;
    bool resetLineTimestamps = true;
    bool syncMainAndBackgroundLines = true;
    bool cleanUnintentionalOverlaps = true;
    bool tryAdvanceStartTime = true;
};

struct Result {
    QVector<LyricLine> lines;
    bool nonDynamic = false;
    bool hasDuet = false;
};

/** 应用完整的 AMLL 歌词优化、遮罩与动态歌词判定流程。 */
Result process(const QVector<LyricLine> &source,
               const OptimizeOptions &options = OptimizeOptions(),
               MaskMode maskMode = MaskMode::Disabled,
               QChar maskChar = QLatin1Char('*'));

/** 仅执行歌词优化，不修改原始歌词。 */
QVector<LyricLine> optimize(const QVector<LyricLine> &source,
                            const OptimizeOptions &options = OptimizeOptions());

/** 将文本拆分为 Unicode 字素簇。 */
QVector<QString> graphemeSegments(const QString &text);

/** 判断文本是否全部由 CJK 相关字符组成（与 AMLL isCJK 语义一致）。 */
bool isCjkText(const QString &text);

} // namespace LyricsProcessor
