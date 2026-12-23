#pragma once

#include <QColor>
#include <QString>
#include <QVector>
#include <QWidget>

#include "core/lyrics.h"
#include "core/lyricsprocessor.h"

#include <memory>

class QImage;
class QPainter;
class QPointF;

/**
 * AMLL 风格歌词画布的原生 Qt 实现。
 *
 * <p>对齐 Web 端 @applemusic-like-lyrics/vue 的 LyricPlayer 行为：
 * 跟随焦点弹簧滚动、滞后的高亮生命周期、逐词上浮/扫光、行级缩放与
 * 距离模糊；同时提供悬停、点击跳转、滚轮/触摸惯性与间奏圆点。</p>
 */
class AmllLyricsView final : public QWidget {
    Q_OBJECT

public:
    enum class AlignAnchor {
        Top,
        Center,
        Bottom,
    };

    explicit AmllLyricsView(QWidget *parent = nullptr);
    ~AmllLyricsView() override;

    void setLyrics(const QVector<LyricLine> &lyrics);
    void setPosition(qint64 positionMs, bool seek = false);
    void setPlaying(bool playing);
    void setTextStyle(const QColor &active, const QColor &dim,
                      const QColor &secondary, int mainFontPx);
    void setEmptyText(const QString &text);
    void resetView();

    /** 设置逐字扫光的渐变宽度，单位为歌词主字号的比例（默认 0.5）。 */
    void setWordFadeWidth(qreal width);
    /** 是否隐藏已经唱过的歌词行。 */
    void setHidePassedLines(bool hide);
    /** 是否强制让合声/背景人声始终位于主歌词下方。 */
    void setAlwaysPostpositionBackground(bool alwaysPostposition);
    /** 是否启用非当前歌词行缩放。 */
    void setEnableScale(bool enable);
    /** 是否启用距离模糊。 */
    void setEnableBlur(bool enable);
    /** 是否启用物理弹簧动画。 */
    void setEnableSpring(bool enable);
    /** 设置焦点对齐锚点，与 AMLL 的 setAlignAnchor 一致。 */
    void setAlignAnchor(AlignAnchor anchor);
    /** 设置不雅用语遮罩模式。 */
    void setMaskObsceneWords(LyricsProcessor::MaskMode mode,
                             QChar maskChar = QLatin1Char('*'));
    /** 更新 AMLL 歌词优化策略；传入后立即重建歌词视图。 */
    void setOptimizeOptions(const LyricsProcessor::OptimizeOptions &options);

signals:
    /** 用户点击某一行歌词，请求跳转到该行起点（毫秒）。 */
    void seekRequested(qint64 positionMs);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *event) override;
    bool event(QEvent *event) override;

private:
    void rebuildLayout(bool preservePosition);
    void rebuildProcessedLines(bool preservePosition = false);
    void updateTimeline(qint64 positionMs, bool jumped);
    void updateLineTargets(bool stagger, bool seeking);
    void updateBlurTargets();
    void scheduleFrame();
    int groupIndexAt(const QPointF &position) const;
    void setAutoAlignSuspended(bool suspended, bool touchInteraction);
    void resetScrollPosition();

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};
