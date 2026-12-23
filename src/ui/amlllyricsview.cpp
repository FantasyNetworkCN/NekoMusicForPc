#include "amlllyricsview.h"

#include "core/lyriceffectsettings.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFont>
#include <QFontMetricsF>
#include <QHash>
#include <QImage>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QShowEvent>
#include <QTextLayout>
#include <QTextOption>
#include <QTimer>
#include <QTouchEvent>
#include <QWheelEvent>
#include <QtMath>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace {

constexpr qreal kGroupPaddingEm = 0.40;
constexpr qreal kGroupGapEm = 0.30;
constexpr qreal kSubGapEm = 0.25;
constexpr qreal kBlurMax = 5.0;
constexpr qint64 kTailMs = 8000;
constexpr qint64 kInterludeMinGapMs = 7000;
constexpr qint64 kAutoAlignResumeDelayMs = 500;
constexpr qreal kMaxFrameDeltaSecs = 0.10;
constexpr qint64 kMaxVisualLeadMs = 120;
constexpr qreal kPi = 3.14159265358979323846;

constexpr qreal kDotInactiveOpacity = 0.2;
constexpr qreal kDotActiveOpacity = 0.9;
constexpr qreal kInterludeEnterHoldMs = 500.0;
constexpr qreal kInterludeEnterFadeMs = 180.0;
constexpr qreal kInterludeDotEnterFadeMs = 750.0;
constexpr qreal kInterludeDotEnterStaggerMs = 80.0;
constexpr qreal kInterludeDotEnterTotalMs =
    (3.0 - 1.0) * kInterludeDotEnterStaggerMs + kInterludeDotEnterFadeMs;
constexpr qreal kInterludeBreatheBasePeriodMs = 4000.0;
constexpr qreal kInterludeFallbackThresholdMs = 3000.0;
constexpr qreal kInterludeBreatheMaxScale = 1.25;
constexpr qreal kInterludeBreatheMinScale = 0.4;
constexpr qreal kInterludeDot3TrailingMs = 750.0;
constexpr qreal kInterludeExitPhase1Ms = 750.0;
constexpr qreal kInterludeExitPhase2Ms = 250.0;
constexpr qreal kInterludeExitTotalMs =
    kInterludeExitPhase1Ms + kInterludeExitPhase2Ms;
constexpr qreal kInterludeExitFadeMs = 250.0;
constexpr qreal kInterludeDismissFadeMs = 150.0;

int effectiveFontPx(int baseFontPx)
{
    return qBound(16,
                  qRound(baseFontPx
                         * LyricEffectSettings::instance().fontScale()),
                  96);
}

struct Spring {
    Spring() = default;
    explicit Spring(qreal position) { setPosition(position); }

    void setPosition(qreal position)
    {
        m_target = position;
        m_current = position;
        m_time = 0;
        m_queuedTarget.reset();
        m_value = [position](qreal) { return position; };
        m_velocity = [](qreal) { return 0.0; };
        m_acceleration = [](qreal) { return 0.0; };
    }

    void setTarget(qreal target, qreal delaySecs = 0)
    {
        if (delaySecs > 0 && qAbs(m_target - target) >= 0.001) {
            if (m_queuedTarget && qAbs(m_queuedTarget->position - target) < 0.001)
                return;
            m_queuedTarget = QueuedTarget{target, delaySecs};
            return;
        }
        m_queuedTarget.reset();
        if (qAbs(m_target - target) < 0.001)
            return;
        const qreal velocity = m_velocity(m_time);
        m_target = target;
        resetSolver(velocity);
    }

    void setParams(qreal stiffness, qreal damping, qreal mass = 1.0)
    {
        stiffness = qMax<qreal>(1.0, stiffness);
        damping = qMax<qreal>(0.0, damping);
        mass = qMax<qreal>(0.01, mass);
        if (qFuzzyCompare(m_stiffness, stiffness)
            && qFuzzyCompare(m_damping, damping)
            && qFuzzyCompare(m_mass, mass)) {
            return;
        }
        const qreal velocity = m_velocity(m_time);
        m_stiffness = stiffness;
        m_damping = damping;
        m_mass = mass;
        resetSolver(velocity);
    }

    bool arrived() const
    {
        return !m_queuedTarget
            && qAbs(m_target - m_current) < 0.05
            && qAbs(m_velocity(m_time)) < 0.50;
    }

    void update(qreal deltaSecs)
    {
        if (deltaSecs <= 0)
            return;
        if (m_queuedTarget && m_queuedTarget->remaining <= deltaSecs) {
            const auto queued = *m_queuedTarget;
            m_time += queued.remaining;
            m_current = m_value(m_time);
            deltaSecs -= queued.remaining;
            setTarget(queued.position);
        } else if (m_queuedTarget) {
            m_queuedTarget->remaining -= deltaSecs;
        }
        m_time += deltaSecs;
        m_current = m_value(m_time);
        if (arrived())
            setPosition(m_target);
    }

    qreal current() const { return m_current; }
    qreal target() const { return m_target; }

private:
    struct QueuedTarget {
        qreal position = 0;
        qreal remaining = 0;
    };

    void resetSolver(qreal initialVelocity)
    {
        const qreal from = m_current;
        const qreal to = m_target;
        const qreal mass = m_mass;
        const qreal stiffness = m_stiffness;
        const qreal damping = m_damping;
        const qreal offset = from - to;
        const qreal omega = std::sqrt(stiffness / mass);
        const qreal zeta = damping / (2.0 * std::sqrt(stiffness * mass));
        m_time = 0;

        if (zeta > 1.0001) {
            const qreal root = std::sqrt(zeta * zeta - 1.0);
            const qreal slow = -omega / (zeta + root);
            const qreal fast = -omega * (zeta + root);
            const qreal a = (initialVelocity - fast * offset) / (slow - fast);
            const qreal b = offset - a;
            m_value = [to, slow, fast, a, b](qreal t) {
                return to + a * std::exp(slow * t) + b * std::exp(fast * t);
            };
            m_velocity = [slow, fast, a, b](qreal t) {
                return slow * a * std::exp(slow * t)
                    + fast * b * std::exp(fast * t);
            };
            m_acceleration = [slow, fast, a, b](qreal t) {
                return slow * slow * a * std::exp(slow * t)
                    + fast * fast * b * std::exp(fast * t);
            };
            return;
        }
        if (zeta >= 0.9999) {
            const qreal slope = initialVelocity + omega * offset;
            m_value = [to, omega, offset, slope](qreal t) {
                return to + (offset + t * slope) * std::exp(-omega * t);
            };
            m_velocity = [omega, initialVelocity, slope](qreal t) {
                return (initialVelocity - omega * t * slope) * std::exp(-omega * t);
            };
            m_acceleration = [omega, initialVelocity, slope](qreal t) {
                return -omega * (slope + initialVelocity - omega * t * slope)
                    * std::exp(-omega * t);
            };
            return;
        }

        const qreal omegaD = omega * std::sqrt(1.0 - zeta * zeta);
        const qreal a = offset;
        const qreal b = (initialVelocity + zeta * omega * a) / omegaD;
        m_value = [to, omega, zeta, omegaD, a, b](qreal t) {
            return to + std::exp(-zeta * omega * t)
                * (a * std::cos(omegaD * t) + b * std::sin(omegaD * t));
        };
        m_velocity = [omega, zeta, omegaD, a, b](qreal t) {
            const qreal decay = std::exp(-zeta * omega * t);
            return decay
                * ((-zeta * omega * a + omegaD * b) * std::cos(omegaD * t)
                   + (-zeta * omega * b - omegaD * a) * std::sin(omegaD * t));
        };
        m_acceleration = [omega, zeta, omegaD, a, b](qreal t) {
            const qreal decay = std::exp(-zeta * omega * t);
            const qreal c = -zeta * omega * a + omegaD * b;
            const qreal d = -zeta * omega * b - omegaD * a;
            return decay
                * ((-zeta * omega * c - omegaD * d) * std::cos(omegaD * t)
                   + (-zeta * omega * d + omegaD * c) * std::sin(omegaD * t));
        };
    }

    qreal m_current = 0;
    qreal m_target = 0;
    qreal m_time = 0;
    qreal m_mass = 1.0;
    qreal m_stiffness = 100.0;
    qreal m_damping = 10.0;
    std::function<qreal(qreal)> m_value = [](qreal) { return 0.0; };
    std::function<qreal(qreal)> m_velocity = [](qreal) { return 0.0; };
    std::function<qreal(qreal)> m_acceleration = [](qreal) { return 0.0; };
    std::optional<QueuedTarget> m_queuedTarget;
};

struct CubicBezier {
    qreal x1 = 0;
    qreal y1 = 0;
    qreal x2 = 1;
    qreal y2 = 1;

    qreal sampleX(qreal t) const
    {
        const qreal inv = 1.0 - t;
        return 3.0 * inv * inv * t * x1
            + 3.0 * inv * t * t * x2 + t * t * t;
    }

    qreal sampleY(qreal t) const
    {
        const qreal inv = 1.0 - t;
        return 3.0 * inv * inv * t * y1
            + 3.0 * inv * t * t * y2 + t * t * t;
    }

    qreal operator()(qreal x) const
    {
        if (x <= 0.0)
            return 0.0;
        if (x >= 1.0)
            return 1.0;
        qreal lo = 0.0;
        qreal hi = 1.0;
        for (int i = 0; i < 24; ++i) {
            const qreal mid = (lo + hi) * 0.5;
            if (sampleX(mid) < x)
                lo = mid;
            else
                hi = mid;
        }
        return sampleY((lo + hi) * 0.5);
    }
};

struct RubyMotion {
    QString text;
    qint64 startMs = 0;
    qint64 endMs = 0;
    qreal x = 0;
    qreal width = 0;
};

struct GlyphMotion {
    QString text;
    qreal x = 0;
    qreal width = 0;
    qreal sweepStart = 0;
    qreal sweepEnd = 0;
};

struct WordUnit {
    QString text;
    QString romanization;
    qint64 startMs = 0;
    qint64 endMs = 0;
    bool emphasize = false;
    bool lastWord = false;
    bool obscured = false;
    bool hasRuby = false;
    qreal leadingSpaceWidth = 0;
    qreal width = 0;
    qreal baseWidth = 0;
    qreal romanWidth = 0;
    qreal rubyWidth = 0;
    int row = 0;
    qreal x = 0;
    std::vector<GlyphMotion> glyphs;
    std::vector<RubyMotion> rubies;
};

struct FlowLayoutData {
    std::vector<WordUnit> words;
    int rowCount = 1;
    qreal height = 0;
    qreal baseRowHeight = 0;
    qreal rubyBand = 0;
    qreal romanBand = 0;
    qreal rowStride = 0;
    qreal ascent = 0;
    qreal romanAscent = 0;
    qreal rubyAscent = 0;
    bool hasRuby = false;
    bool hasWordRoman = false;
};

struct TextBlock {
    QString text;
    QFont font;
    std::unique_ptr<QTextLayout> layout;
    qreal height = 0;
};

struct LineLayout {
    LyricLine source;
    qint64 startMs = 0;
    qint64 endMs = 0;
    qint64 seekMs = 0;
    bool background = false;
    bool duet = false;
    bool nonDynamic = true;
    QFont mainFont;
    QFont romanWordFont;
    QFont rubyFont;
    QFont subFont;
    FlowLayoutData flow;
    TextBlock translation;
    TextBlock romanization;
    qreal contentLeft = 0;
    qreal contentWidth = 0;
    qreal mainHeight = 0;
    qreal height = 0;
    qreal subGap = 0;
    Spring scale{1.0};
    qreal blur = 0;
    qreal blurTarget = 0;
    QImage sharpCache;
    QHash<int, QImage> blurCache;
    int cacheWidth = 0;
    qreal cacheDpr = 0;
};

struct GroupLayout {
    LineLayout main;
    std::unique_ptr<LineLayout> background;
    qint64 startMs = 0;
    qint64 endMs = 0;
    qint64 seekMs = 0;
    qreal top = 0;
    qreal height = 0;
    qreal mainTop = 0;
    qreal bgTop = 0;
    qreal padding = 0;
    qreal gap = 0;
    bool bgFirst = false;
    bool bgInFlow = false;
    bool active = false;
    bool highlighted = false;
    Spring y;
    Spring bgSlideY{-80.0};
    qreal highlight = 0;
    qreal hover = 0;
    qreal blur = 0;
    qreal blurTarget = 0;
    qint64 fadeOutPositionMs = 0;
    QRectF screenRect;
};

struct InterludeRange {
    qint64 startMs = 0;
    qint64 endMs = 0;
    int anchorIndex = -1;
};

enum class InterludePhase {
    Idle,
    Performing,
    Fading,
};

enum class InterludeMode {
    Breathe,
    FallbackHold,
};

struct InterludeState {
    static qreal clamp01(qreal value)
    {
        return std::clamp(value, 0.0, 1.0);
    }

    static qreal smoothStep(qreal value)
    {
        const qreal t = clamp01(value);
        return t * t * (3.0 - 2.0 * t);
    }

    static qreal breathingProgress(qreal t)
    {
        if (t <= 0)
            return 0;
        if (t >= 1)
            return 1;
        const qreal angle = 4.0 * kPi * t;
        const qreal s = std::sin(angle);
        const qreal c = std::cos(angle);
        return t - 0.084 * s + 0.008 * (1.0 - c) + 0.0046 * s * (c - s);
    }

    static qreal dotOpacity(qreal fraction)
    {
        return kDotInactiveOpacity
            + (kDotActiveOpacity - kDotInactiveOpacity) * clamp01(fraction);
    }

    static qreal dotEnterAlpha(int index, qreal internalMs)
    {
        const qreal t = clamp01(
            (internalMs - index * kInterludeDotEnterStaggerMs)
            / kInterludeDotEnterFadeMs);
        return t * t;
    }

    qreal computeDotFraction(qreal startDelay, qreal duration,
                             qreal internalMs, qreal target) const
    {
        if (internalMs <= startDelay || duration <= 0.0)
            return 0;
        const qreal local = (internalMs - startDelay) / duration;
        return lightingEasing(clamp01(local)) * target;
    }

    void writeDotOpacities(qreal internalMs,
                           const std::array<qreal, 3> &fractions)
    {
        for (int i = 0; i < 3; ++i) {
            dotOpacities[static_cast<std::size_t>(i)] =
                dotOpacity(fractions[static_cast<std::size_t>(i)])
                * dotEnterAlpha(i, internalMs);
        }
    }

    void setPlaying(bool value)
    {
        playing = value;
        if (!playing && phase == InterludePhase::Fading)
            hidePerformance();
    }

    void setInterlude(qint64 start, qint64 end, qint64 current,
                      bool forceReset, int anchor)
    {
        const bool same = startTime == start && endTime == end;
        if (!forceReset && same && phase != InterludePhase::Fading)
            return;

        startTime = start;
        endTime = end;
        currentTime = current;
        anchorIndex = anchor;

        if (forceReset) {
            anchorTime = current;
            delayEndMs = kInterludeEnterHoldMs;
        } else {
            anchorTime = start;
            delayEndMs = anchor == -1 ? 0.0 : kInterludeEnterHoldMs;
        }

        const qreal remaining = qMax<qreal>(0.0, end - anchorTime);
        const qreal body = remaining - delayEndMs - kInterludeExitTotalMs;
        if (body < kInterludeDotEnterTotalMs) {
            hidePerformance(false);
            return;
        }

        bodyEndMs = delayEndMs + body;
        totalEndMs = bodyEndMs + kInterludeExitTotalMs;
        if (body < kInterludeFallbackThresholdMs) {
            mode = InterludeMode::FallbackHold;
            dot3Target = 1.0;
            breathePeriodMs = kInterludeBreatheBasePeriodMs;
            segmentMs = 0;
            dot3DurationMs = 0;
        } else {
            mode = InterludeMode::Breathe;
            const qreal cycles = qMax<qreal>(
                1.0, std::floor(body / kInterludeBreatheBasePeriodMs));
            breathePeriodMs = body / cycles;
            segmentMs = std::round((body + kInterludeDot3TrailingMs) / 3.0);
            dot3DurationMs = body - segmentMs * 2.0;
            dot3Target = segmentMs > 0 ? dot3DurationMs / segmentMs : 1.0;
        }
        phase = InterludePhase::Performing;
        shouldSnapY = true;
        update(0);
    }

    void clearInterlude(bool immediate = false)
    {
        startTime = 0;
        endTime = 0;
        anchorIndex = -1;
        dismiss(immediate);
    }

    void dismiss(bool immediate = false)
    {
        if (phase == InterludePhase::Idle)
            return;
        if (immediate || !playing || opacity <= 0.0001) {
            hidePerformance();
            return;
        }
        if (phase == InterludePhase::Fading)
            return;
        fadeElapsedMs = 0;
        fadeInitialOpacity = opacity;
        phase = InterludePhase::Fading;
    }

    void hidePerformance(bool renderHidden = true)
    {
        phase = InterludePhase::Idle;
        visible = false;
        if (renderHidden) {
            opacity = 0;
            scale = 1;
            dotOpacities = {0, 0, 0};
        }
    }

    void syncClock(qint64 time) { currentTime = time; }

    bool update(qreal deltaMs)
    {
        if (phase == InterludePhase::Idle)
            return false;

        if (phase == InterludePhase::Fading) {
            fadeElapsedMs += deltaMs;
            const qreal progress = clamp01(fadeElapsedMs / kInterludeDismissFadeMs);
            if (progress >= 1.0) {
                hidePerformance();
                return false;
            }
            opacity = fadeInitialOpacity * (1.0 - exitFadeEasing(progress));
            visible = true;
            posY.update(deltaMs / 1000.0);
            return true;
        }

        if (playing)
            currentTime += deltaMs;
        const qreal elapsed = qMax<qreal>(0.0, currentTime - anchorTime);
        resolveSnapshot(elapsed);
        posY.update(deltaMs / 1000.0);
        if (!visible)
            phase = InterludePhase::Idle;
        return visible;
    }

    void resolveSnapshot(qreal elapsedMs)
    {
        if (elapsedMs >= totalEndMs) {
            visible = false;
            scale = 1;
            opacity = 0;
            dotOpacities = {0, 0, 0};
            return;
        }

        visible = true;
        if (elapsedMs < delayEndMs) {
            opacity = 0;
            scale = 1;
            dotOpacities = {0, 0, 0};
            return;
        }

        const qreal internalMs = elapsedMs - delayEndMs;
        if (elapsedMs >= bodyEndMs) {
            const qreal exitElapsed = elapsedMs - bodyEndMs;
            const qreal fadeT = clamp01(
                (exitElapsed - (kInterludeExitTotalMs - kInterludeExitFadeMs))
                / kInterludeExitFadeMs);
            opacity = enterOpacity(internalMs) * (1.0 - exitFadeEasing(fadeT));

            if (exitElapsed < kInterludeExitPhase1Ms) {
                scale = 1.0 + exitPhase1Easing(
                    exitElapsed / kInterludeExitPhase1Ms)
                    * (kInterludeBreatheMaxScale - 1.0);
            } else {
                const qreal phase2 = clamp01(
                    (exitElapsed - kInterludeExitPhase1Ms)
                    / kInterludeExitPhase2Ms);
                scale = kInterludeBreatheMaxScale
                    - exitPhase2Easing(phase2)
                        * (kInterludeBreatheMaxScale - kInterludeBreatheMinScale);
            }

            const qreal trailing = clamp01(
                exitElapsed / kInterludeDot3TrailingMs);
            writeDotOpacities(internalMs,
                              {1.0, 1.0,
                               dot3Target + (1.0 - dot3Target) * trailing});
            return;
        }

        opacity = enterOpacity(internalMs);
        if (mode == InterludeMode::FallbackHold) {
            scale = 1;
            writeDotOpacities(internalMs, {1.0, 1.0, 1.0});
            return;
        }

        const qreal cycleT =
            (internalMs - std::floor(internalMs / breathePeriodMs) * breathePeriodMs)
            / qMax<qreal>(1.0, breathePeriodMs);
        const qreal progress = breathingProgress(cycleT);
        scale = progress <= 0.5
            ? 1.0 + (progress / 0.5) * (kInterludeBreatheMaxScale - 1.0)
            : kInterludeBreatheMaxScale
                - ((progress - 0.5) / 0.5) * (kInterludeBreatheMaxScale - 1.0);

        writeDotOpacities(
            internalMs,
            {computeDotFraction(0.0, segmentMs, internalMs, 1.0),
             computeDotFraction(segmentMs, segmentMs, internalMs, 1.0),
             computeDotFraction(segmentMs * 2.0, dot3DurationMs,
                                internalMs, dot3Target)});
    }

    qreal enterOpacity(qreal internalMs) const
    {
        return enterFadeEasing(clamp01(internalMs / kInterludeEnterFadeMs));
    }

    void setTransform(qreal left, qreal top, bool immediate)
    {
        this->left = left;
        if (!immediate && phase != InterludePhase::Idle && !shouldSnapY)
            posY.setTarget(top);
        else {
            shouldSnapY = false;
            posY.setPosition(top);
        }
    }

    static const CubicBezier lightingEasing;
    static const CubicBezier enterFadeEasing;
    static const CubicBezier exitPhase1Easing;
    static const CubicBezier exitPhase2Easing;
    static const CubicBezier exitFadeEasing;

    InterludePhase phase = InterludePhase::Idle;
    InterludeMode mode = InterludeMode::Breathe;
    bool playing = true;
    bool visible = false;
    bool shouldSnapY = true;
    qint64 currentTime = 0;
    qint64 startTime = 0;
    qint64 endTime = 0;
    qint64 anchorTime = 0;
    int anchorIndex = -1;
    qreal delayEndMs = 0;
    qreal bodyEndMs = 0;
    qreal totalEndMs = 0;
    qreal breathePeriodMs = kInterludeBreatheBasePeriodMs;
    qreal segmentMs = 0;
    qreal dot3DurationMs = 0;
    qreal dot3Target = 0;
    qreal fadeElapsedMs = 0;
    qreal fadeInitialOpacity = 0;
    qreal opacity = 0;
    qreal scale = 1;
    qreal left = 0;
    std::array<qreal, 3> dotOpacities{0, 0, 0};
    Spring posY;
};

const CubicBezier InterludeState::lightingEasing{0.56, 0.01, 0.45, 1.0};
const CubicBezier InterludeState::enterFadeEasing{0.59, 0.02, 0.07, 1.0};
const CubicBezier InterludeState::exitPhase1Easing{0.14, 0.06, 0.25, 1.0};
const CubicBezier InterludeState::exitPhase2Easing{0.29, 0.03, 1.0, 0.38};
const CubicBezier InterludeState::exitFadeEasing{0.43, 0.08, 0.83, 0.31};

QColor blendColor(const QColor &from, const QColor &to, qreal progress)
{
    const qreal t = std::clamp(progress, 0.0, 1.0);
    return QColor(
        qRound(from.red() + (to.red() - from.red()) * t),
        qRound(from.green() + (to.green() - from.green()) * t),
        qRound(from.blue() + (to.blue() - from.blue()) * t),
        qRound(from.alpha() + (to.alpha() - from.alpha()) * t));
}

qreal smoothStep(qreal value)
{
    const qreal t = std::clamp(value, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

qreal wordLift(qreal elapsed, qreal duration, qreal glyphStart)
{
    const qreal spread = qMin(95.0, duration * 0.25);
    const qreal riseTime = qBound(175.0, duration * 0.60 + 55.0, 560.0);
    return smoothStep((elapsed - glyphStart * spread) / riseTime);
}

qreal emphasizeEasing(qreal progress)
{
    static const CubicBezier bezIn{0.2, 0.4, 0.58, 1.0};
    static const CubicBezier bezOut{0.3, 0.0, 0.58, 1.0};
    const qreal x = std::clamp(progress, 0.0, 1.0);
    if (x < 0.5)
        return bezIn(x / 0.5);
    return 1.0 - bezOut((x - 0.5) / 0.5);
}

bool approach(qreal &value, qreal target, qreal step)
{
    if (value == target)
        return false;
    value = value < target ? qMin(target, value + step)
                           : qMax(target, value - step);
    return value != target;
}

bool isCjkText(const QString &text)
{
    return LyricsProcessor::isCjkText(text);
}

void configureFont(QFont &font, int pixelSize)
{
    font.setPixelSize(qMax(8, pixelSize));
    font.setWeight(QFont::Normal);
    font.setHintingPreference(QFont::PreferNoHinting);
}

QTextLayout *buildTextBlock(TextBlock &block, const QString &text,
                            const QFont &font, qreal width, bool rightAligned)
{
    block.text = text.trimmed();
    block.font = font;
    block.layout.reset();
    block.height = 0;
    if (block.text.isEmpty() || width <= 1)
        return nullptr;

    block.layout = std::make_unique<QTextLayout>(block.text, block.font);
    QTextOption option;
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    option.setAlignment((rightAligned ? Qt::AlignRight : Qt::AlignLeft)
                        | Qt::AlignTop);
    block.layout->setTextOption(option);
    qreal y = 0;
    block.layout->beginLayout();
    while (true) {
        QTextLine line = block.layout->createLine();
        if (!line.isValid())
            break;
        line.setLineWidth(width);
        line.setPosition(QPointF(0, y));
        y += line.height();
    }
    block.layout->endLayout();
    block.height = y;
    return block.layout.get();
}

struct RawToken {
    bool space = false;
    QString text;
    QString romanization;
    qint64 startMs = 0;
    qint64 endMs = 0;
    bool obscured = false;
    QVector<LyricRuby> ruby;
};

void appendSpaceToken(std::vector<RawToken> &tokens, const QString &text,
                      qint64 start, qint64 end, bool obscured)
{
    RawToken token;
    token.space = true;
    token.text = text;
    token.startMs = start;
    token.endMs = end;
    token.obscured = obscured;
    tokens.push_back(std::move(token));
}

void appendWordToken(std::vector<RawToken> &tokens, const QString &text,
                     const QString &romanization, qint64 start, qint64 end,
                     bool obscured, const QVector<LyricRuby> &ruby = {})
{
    if (text.isEmpty())
        return;
    RawToken token;
    token.text = text;
    token.romanization = romanization;
    token.startMs = start;
    token.endMs = qMax(start, end);
    token.obscured = obscured;
    token.ruby = ruby;
    tokens.push_back(std::move(token));
}

QStringList splitKeepingWhitespace(const QString &text)
{
    QStringList parts;
    if (text.isEmpty())
        return parts;
    int start = 0;
    bool whitespace = text.at(0).isSpace();
    for (int i = 1; i < text.size(); ++i) {
        const bool currentWhitespace = text.at(i).isSpace();
        if (currentWhitespace != whitespace) {
            parts.append(text.mid(start, i - start));
            start = i;
            whitespace = currentWhitespace;
        }
    }
    parts.append(text.mid(start));
    return parts;
}

std::vector<RawToken> tokenizeLineWords(const LyricLine &line)
{
    std::vector<RawToken> tokens;
    if (line.words.isEmpty()) {
        const int totalLength = qMax(1, line.text.size());
        const qreal timePerChar =
            qreal(qMax<qint64>(1, line.endTime - line.time)) / totalLength;
        int offset = 0;
        for (const QString &part : splitKeepingWhitespace(line.text)) {
            if (part.isEmpty())
                continue;
            const qint64 start =
                line.time + qRound64(offset * timePerChar);
            const qint64 end =
                line.time + qRound64((offset + part.size()) * timePerChar);
            offset += part.size();
            if (part.trimmed().isEmpty()) {
                appendSpaceToken(tokens, part, start, end, false);
            } else {
                appendWordToken(tokens, part, QString(), start, end, false);
            }
        }
        return tokens;
    }

    for (const LyricWord &word : line.words) {
        if (word.text.isEmpty())
            continue;
        if (word.text.trimmed().isEmpty()) {
            appendSpaceToken(tokens, word.text, word.startMs, word.endMs,
                             word.obscene);
            continue;
        }
        if (!word.ruby.isEmpty()) {
            int first = 0;
            while (first < word.text.size() && word.text.at(first).isSpace())
                ++first;
            int last = word.text.size();
            while (last > first && word.text.at(last - 1).isSpace())
                --last;
            if (first > 0) {
                appendSpaceToken(tokens, word.text.left(first),
                                 word.startMs, word.startMs, word.obscene);
            }
            appendWordToken(tokens, word.text.mid(first, last - first),
                            word.romanization, word.startMs, word.endMs,
                            word.obscene, word.ruby);
            if (last < word.text.size()) {
                appendSpaceToken(tokens, word.text.mid(last),
                                 word.endMs, word.endMs, word.obscene);
            }
            continue;
        }

        const QStringList parts = splitKeepingWhitespace(word.text);
        QStringList trimmedParts;
        for (const QString &part : parts) {
            if (!part.trimmed().isEmpty()) {
                trimmedParts.append(part.trimmed());
            }
        }
        const QString romanTrimmed = word.romanization.trimmed();
        const QStringList romanParts = romanTrimmed.isEmpty()
            ? QStringList()
            : romanTrimmed.split(QRegularExpression(QStringLiteral("\\s+")),
                                 Qt::SkipEmptyParts);
        const bool romanMatched =
            !trimmedParts.isEmpty() && trimmedParts.size() == romanParts.size();

        int nonSpaceLength = 0;
        for (QChar ch : word.text) {
            if (!ch.isSpace())
                ++nonSpaceLength;
        }
        const qreal timePerUnit =
            qreal(qMax<qint64>(1, word.endMs - word.startMs))
            / qMax(1, nonSpaceLength);
        int currentOffset = 0;
        int nonSpaceIndex = 0;
        for (const QString &part : parts) {
            if (part.isEmpty())
                continue;
            if (part.trimmed().isEmpty()) {
                const qint64 at = word.startMs
                    + qRound64(currentOffset * timePerUnit);
                appendSpaceToken(tokens, part, at, at, word.obscene);
                continue;
            }

            QString partRoman;
            if (!romanParts.isEmpty()) {
                if (romanMatched)
                    partRoman = romanParts.value(nonSpaceIndex);
                else if (nonSpaceIndex == 0)
                    partRoman = romanTrimmed;
            }
            ++nonSpaceIndex;

            if (isCjkText(part) && part.size() > 1
                && romanTrimmed.isEmpty()) {
                const auto graphemes = LyricsProcessor::graphemeSegments(part);
                for (const QString &grapheme : graphemes) {
                    const qint64 start = word.startMs
                        + qRound64(currentOffset * timePerUnit);
                    const qint64 duration =
                        qRound64(grapheme.size() * timePerUnit);
                    appendWordToken(tokens, grapheme, QString(), start,
                                    start + duration, word.obscene);
                    currentOffset += grapheme.size();
                }
            } else {
                const qint64 start = word.startMs
                    + qRound64(currentOffset * timePerUnit);
                const qint64 duration =
                    qRound64(part.size() * timePerUnit);
                appendWordToken(tokens, part, partRoman, start, start + duration,
                                word.obscene);
                currentOffset += part.size();
            }
        }
    }
    return tokens;
}

void mergeAdjacentLatinTokens(std::vector<RawToken> &tokens)
{
    std::vector<RawToken> merged;
    merged.reserve(tokens.size());
    for (size_t i = 0; i < tokens.size(); ++i) {
        RawToken current = std::move(tokens[i]);
        if (!current.space && merged.size() > 0 && !merged.back().space
            && merged.back().ruby.isEmpty() && current.ruby.isEmpty()
            && !isCjkText(merged.back().text) && !isCjkText(current.text)) {
            RawToken &previous = merged.back();
            previous.text += current.text;
            if (previous.romanization.trimmed().isEmpty())
                previous.romanization = current.romanization;
            else if (!current.romanization.trimmed().isEmpty()) {
                previous.romanization += QLatin1Char(' ')
                    + current.romanization.trimmed();
            }
            previous.endMs = qMax(previous.endMs, current.endMs);
            previous.startMs = qMin(previous.startMs, current.startMs);
            continue;
        }
        merged.push_back(std::move(current));
    }
    tokens = std::move(merged);
}

bool shouldEmphasizeWord(const WordUnit &word, bool nonDynamic)
{
    if (nonDynamic || word.endMs <= word.startMs)
        return false;
    const qint64 duration = word.endMs - word.startMs;
    if (duration < 1000)
        return false;
    if (isCjkText(word.text))
        return true;
    const int length = word.text.trimmed().size();
    return length > 1 && length <= 7;
}

std::vector<WordUnit> buildWordUnits(const LyricLine &line, bool nonDynamic,
                                     bool oneLineRoman,
                                     const QFontMetricsF &mainMetrics,
                                     const QFontMetricsF &romanMetrics,
                                     const QFontMetricsF &rubyMetrics)
{
    auto tokens = tokenizeLineWords(line);
    mergeAdjacentLatinTokens(tokens);

    std::vector<WordUnit> units;
    qreal pendingSpace = 0;
    for (const RawToken &token : tokens) {
        if (token.space) {
            pendingSpace += mainMetrics.horizontalAdvance(token.text);
            continue;
        }

        const QString trimmed = token.text.trimmed();
        if (trimmed.isEmpty())
            continue;

        WordUnit unit;
        unit.text = trimmed;
        unit.romanization = token.romanization.trimmed();
        unit.startMs = token.startMs;
        unit.endMs = token.endMs;
        unit.obscured = token.obscured;
        unit.hasRuby = !token.ruby.isEmpty();
        const QString lastSourceWord = line.words.isEmpty()
            ? QString() : line.words.last().text.trimmed();
        unit.lastWord = line.words.isEmpty()
            || (!lastSourceWord.isEmpty() && unit.text.contains(lastSourceWord));
        unit.leadingSpaceWidth = pendingSpace;
        pendingSpace = 0;
        unit.romanWidth = oneLineRoman && !unit.romanization.isEmpty()
            ? romanMetrics.horizontalAdvance(unit.romanization)
            : 0;

        const auto graphemes = LyricsProcessor::graphemeSegments(unit.text);
        qreal glyphX = 0;
        for (const QString &grapheme : graphemes) {
            const qreal advance = mainMetrics.horizontalAdvance(grapheme);
            GlyphMotion glyph;
            glyph.text = grapheme;
            glyph.x = glyphX;
            glyph.width = advance;
            unit.glyphs.push_back(std::move(glyph));
            glyphX += advance;
        }
        unit.baseWidth = glyphX;

        if (!token.ruby.isEmpty()) {
            qreal rubyX = 0;
            for (const LyricRuby &ruby : token.ruby) {
                RubyMotion motion;
                motion.text = ruby.text;
                motion.startMs = ruby.startMs;
                motion.endMs = ruby.endMs;
                motion.width = rubyMetrics.horizontalAdvance(ruby.text);
                motion.x = rubyX;
                rubyX += motion.width;
                unit.rubies.push_back(std::move(motion));
            }
            unit.rubyWidth = rubyX;
        }

        unit.width = qMax(unit.baseWidth,
                          qMax(unit.romanWidth, unit.rubyWidth));
        const qreal baseOffset = (unit.width - unit.baseWidth) * 0.5;
        for (GlyphMotion &glyph : unit.glyphs) {
            glyph.x += baseOffset;
            glyph.sweepStart = unit.baseWidth > 0
                ? (glyph.x - baseOffset) / unit.baseWidth : 0;
            glyph.sweepEnd = unit.baseWidth > 0
                ? (glyph.x - baseOffset + glyph.width) / unit.baseWidth : 1;
        }
        const qreal rubyOffset = (unit.width - unit.rubyWidth) * 0.5;
        for (RubyMotion &motion : unit.rubies)
            motion.x += rubyOffset;
        unit.emphasize = shouldEmphasizeWord(unit, nonDynamic);
        units.push_back(std::move(unit));
    }
    return units;
}

void splitOversizedUnits(std::vector<WordUnit> &units, qreal contentWidth)
{
    if (contentWidth <= 1)
        return;
    std::vector<WordUnit> result;
    result.reserve(units.size());
    for (WordUnit &unit : units) {
        const qreal visualWidth = unit.width;
        if (visualWidth <= contentWidth || unit.glyphs.size() <= 1) {
            result.push_back(std::move(unit));
            continue;
        }

        const qint64 duration = qMax<qint64>(1, unit.endMs - unit.startMs);
        const qreal totalWidth = qMax<qreal>(1.0, unit.baseWidth);
        qreal consumed = 0;
        for (size_t i = 0; i < unit.glyphs.size(); ++i) {
            GlyphMotion glyph = unit.glyphs[i];
            WordUnit part;
            part.text = glyph.text;
            part.startMs = unit.startMs + qRound64(consumed / totalWidth * duration);
            consumed += glyph.width;
            part.endMs = unit.startMs + qRound64(consumed / totalWidth * duration);
            part.obscured = unit.obscured;
            part.baseWidth = glyph.width;
            part.width = glyph.width;
            part.leadingSpaceWidth = i == 0 ? unit.leadingSpaceWidth : 0;
            glyph.x = 0;
            glyph.sweepStart = 0;
            glyph.sweepEnd = 1;
            part.glyphs.push_back(std::move(glyph));
            result.push_back(std::move(part));
        }
    }
    units = std::move(result);
}

qreal rowWidthOf(const std::vector<WordUnit> &units, int from, int to)
{
    if (from >= to)
        return 0;
    qreal width = 0;
    for (int i = from; i < to; ++i) {
        const WordUnit &unit = units[static_cast<std::size_t>(i)];
        if (i > from)
            width += unit.leadingSpaceWidth;
        width += unit.width;
    }
    return width;
}

bool endsWithPunctuation(const QString &text)
{
    static const QRegularExpression punctuationRe(
        QStringLiteral("[,;:!?，。；：！？、）】》」』’”)\\]}>~…]$"));
    return punctuationRe.match(text.trimmed()).hasMatch();
}

int wrapWordUnits(std::vector<WordUnit> &units, qreal contentWidth, bool duet)
{
    if (units.empty())
        return 1;
    splitOversizedUnits(units, contentWidth);
    const int n = static_cast<int>(units.size());
    const qreal safeWidth = qMax<qreal>(1.0, contentWidth);
    const qreal totalWidth = rowWidthOf(units, 0, n);
    if (totalWidth <= safeWidth) {
        qreal x = 0;
        for (int i = 0; i < n; ++i) {
            WordUnit &unit = units[static_cast<std::size_t>(i)];
            unit.row = 0;
            if (i > 0)
                x += unit.leadingSpaceWidth;
            unit.x = x;
            x += unit.width;
        }
        if (duet) {
            for (WordUnit &unit : units)
                unit.x += safeWidth - totalWidth;
        }
        return 1;
    }

    const qreal penaltyCjk = qPow(safeWidth * 0.15, 2.0);
    const qreal penaltySingleCjk = qPow(safeWidth * 0.35, 2.0);
    const qreal penaltyNormal = qPow(safeWidth * 0.5, 2.0);
    const qreal rewardPunctuation = qPow(safeWidth * 0.6, 2.0);
    const qreal rewardSpace = qPow(safeWidth * 0.4, 2.0);

    std::vector<qreal> dp(static_cast<size_t>(n + 1),
                          std::numeric_limits<qreal>::infinity());
    std::vector<int> nextBreak(static_cast<size_t>(n + 1), -1);
    dp[static_cast<size_t>(n)] = 0;

    for (int i = n - 1; i >= 0; --i) {
        for (int j = i + 1; j <= n; ++j) {
            const qreal width = rowWidthOf(units, i, j);
            qreal lineCost = 0;
            if (width > safeWidth) {
                if (j == i + 1)
                    lineCost = qPow(width - safeWidth, 2.0) * 1000.0;
                else
                    break;
            } else {
                lineCost = qPow(safeWidth - width, 2.0);
            }

            qreal breakPenalty = 0;
            if (j < n) {
                const WordUnit &previous = units[static_cast<std::size_t>(j - 1)];
                const WordUnit &next = units[static_cast<std::size_t>(j)];
                if (endsWithPunctuation(previous.text))
                    breakPenalty = -rewardPunctuation;
                else if (next.leadingSpaceWidth > 0.01)
                    breakPenalty = -rewardSpace;
                else if (isCjkText(previous.text) || isCjkText(next.text)) {
                    const bool singleChar =
                        LyricsProcessor::graphemeSegments(previous.text).size() == 1
                        || LyricsProcessor::graphemeSegments(next.text).size() == 1;
                    breakPenalty = singleChar ? penaltySingleCjk : penaltyCjk;
                } else {
                    breakPenalty = penaltyNormal;
                }
            }

            const qreal total =
                lineCost + breakPenalty + dp[static_cast<size_t>(j)];
            if (total < dp[static_cast<size_t>(i)]) {
                dp[static_cast<size_t>(i)] = total;
                nextBreak[static_cast<size_t>(i)] = j;
            }
        }
    }

    int row = 0;
    int start = 0;
    while (start < n) {
        int end = nextBreak[static_cast<size_t>(start)];
        if (end <= start)
            end = qMin(n, start + 1);
        const qreal rowWidth = rowWidthOf(units, start, end);
        qreal x = 0;
        for (int i = start; i < end; ++i) {
            WordUnit &unit = units[static_cast<std::size_t>(i)];
            if (i > start)
                x += unit.leadingSpaceWidth;
            unit.row = row;
            unit.x = x;
            x += unit.width;
        }
        if (duet) {
            for (int i = start; i < end; ++i)
                units[static_cast<std::size_t>(i)].x += safeWidth - rowWidth;
        }
        start = end;
        ++row;
    }
    return qMax(1, row);
}

FlowLayoutData buildFlowLayout(const LyricLine &line, int fontPx,
                               const QFont &mainFont, const QFont &romanFont,
                               const QFont &rubyFont, qreal contentWidth,
                               bool duet, bool nonDynamic)
{
    FlowLayoutData flow;
    const QFontMetricsF mainMetrics(mainFont);
    const QFontMetricsF romanMetrics(romanFont);
    const QFontMetricsF rubyMetrics(rubyFont);
    bool hasRuby = false;
    bool hasWordRoman = false;
    for (const LyricWord &word : line.words) {
        hasRuby = hasRuby || !word.ruby.isEmpty();
        hasWordRoman = hasWordRoman
            || !word.romanization.trimmed().isEmpty();
    }
    flow.hasRuby = hasRuby;
    flow.hasWordRoman = hasWordRoman;
    flow.baseRowHeight = qMax<qreal>(fontPx * 1.2, mainMetrics.height());
    flow.rubyBand = hasRuby ? rubyFont.pixelSize() * 1.15 : 0.0;
    flow.romanBand = hasWordRoman ? romanFont.pixelSize() * 1.2 : 0.0;
    flow.rowStride = flow.rubyBand + flow.baseRowHeight + flow.romanBand;
    flow.ascent = mainMetrics.ascent();
    flow.romanAscent = romanMetrics.ascent();
    flow.rubyAscent = rubyMetrics.ascent();

    flow.words = buildWordUnits(line, nonDynamic, hasWordRoman,
                                mainMetrics, romanMetrics, rubyMetrics);
    flow.rowCount = wrapWordUnits(flow.words, contentWidth, duet);
    flow.height = flow.rowCount * flow.rowStride;
    return flow;
}

LineLayout buildLineLayout(const LyricLine &source, bool background,
                           bool forcedDuet, int rootFontPx, qreal width,
                           qreal sidePadding, bool hasDuet, bool nonDynamic,
                           qreal lineSpacing)
{
    LineLayout line;
    line.source = source;
    line.startMs = source.time;
    line.endMs = qMax(source.time, source.endTime);
    line.seekMs = source.time;
    line.background = background;
    line.duet = source.duet || forcedDuet;
    line.nonDynamic = nonDynamic;

    const int fontPx = background
        ? qMax(10, qRound(rootFontPx * 0.7))
        : rootFontPx;
    configureFont(line.mainFont, fontPx);
    configureFont(line.romanWordFont, qMax(10, qRound(fontPx * 0.5)));
    configureFont(line.rubyFont, qMax(10, qRound(fontPx * 0.5)));
    configureFont(line.subFont, qMax(10, qRound(fontPx * 0.5)));

    const qreal available = qMax<qreal>(120.0, width - sidePadding * 2.0);
    const qreal duetPadding = hasDuet ? available * 0.15 : 0.0;
    line.contentLeft = sidePadding + (line.duet ? duetPadding : 0.0);
    line.contentWidth = qMax<qreal>(80.0, available - duetPadding);

    line.flow = buildFlowLayout(source, fontPx, line.mainFont,
                                line.romanWordFont, line.rubyFont,
                                line.contentWidth, line.duet, nonDynamic);
    line.mainHeight = line.flow.height;
    line.subGap = fontPx * kSubGapEm * lineSpacing;

    buildTextBlock(line.translation, source.translation, line.subFont,
                   line.contentWidth, line.duet);
    buildTextBlock(line.romanization, source.romanization, line.subFont,
                   line.contentWidth, line.duet);

    qreal contentHeight = line.mainHeight;
    if (line.translation.height > 0)
        contentHeight += line.subGap + line.translation.height;
    if (line.romanization.height > 0)
        contentHeight += line.subGap + line.romanization.height;
    line.height = qMax<qreal>(fontPx * 1.2, contentHeight);
    return line;
}

void setPosYSpringPolicy(Spring &spring, bool seeking, bool interlude,
                         qint64 intervalMs, bool endOfSong,
                         qreal strength, qreal dampingScale)
{
    qreal stiffness = 90.0;
    qreal damping = 15.0;
    if (seeking || interlude) {
        stiffness = 90.0;
        damping = 15.0;
    } else if (endOfSong) {
        stiffness = 140.0;
        damping = 22.0;
    } else if (intervalMs > 0) {
        const qreal clamped = std::clamp<qreal>(qreal(intervalMs), 100.0, 800.0);
        qreal ratio = 1.0 - (clamped - 100.0) / 700.0;
        ratio = std::pow(ratio, 0.2);
        stiffness = 170.0 + ratio * 50.0;
        damping = std::sqrt(stiffness) * 2.2;
    }
    spring.setParams(stiffness * strength, damping * dampingScale, 0.9);
}

QImage blurImage(const QImage &source, qreal radius)
{
    if (source.isNull() || radius <= 0.1)
        return source;
    const qreal factor = 1.0 / (1.0 + radius * 0.24);
    const QSize small(
        qMax(1, qRound(source.width() * factor)),
        qMax(1, qRound(source.height() * factor)));
    QImage result = source.scaled(small, Qt::IgnoreAspectRatio,
                                  Qt::SmoothTransformation)
                        .scaled(source.size(), Qt::IgnoreAspectRatio,
                                Qt::SmoothTransformation);
    result.setDevicePixelRatio(source.devicePixelRatio());
    return result;
}

struct RenderStyle {
    QColor activeColor;
    QColor dimColor;
    QColor secondaryColor;
    qreal wordFadeWidth = 0.5;
    qint64 positionMs = 0;
    bool wordSweep = true;
    bool wordFloat = true;
    bool emphasisGlow = true;
};

void drawSubLines(QPainter &painter, const LineLayout &line,
                  const QColor &secondaryColor)
{
    QColor secondary = secondaryColor;
    secondary.setAlphaF(qMin<qreal>(secondary.alphaF(), 0.30));
    qreal y = line.mainHeight + line.subGap;
    if (line.translation.layout) {
        painter.setPen(secondary);
        line.translation.layout->draw(&painter, QPointF(0, y));
        y += line.translation.height + line.subGap;
    }
    if (line.romanization.layout) {
        painter.setPen(secondary);
        line.romanization.layout->draw(&painter, QPointF(0, y));
    }
}

void drawLineContent(QPainter &painter, const LineLayout &line,
                     const RenderStyle &style, qint64 positionMs,
                     qreal highlight, bool karaoke)
{
    const int fontPx = qMax(8, line.mainFont.pixelSize());
    const qreal rowStride = line.flow.rowStride;
    const qreal rubyBand = line.flow.rubyBand;
    const qreal baseRowHeight = line.flow.baseRowHeight;
    const qreal liftHeight = fontPx * (line.background ? 0.10 : 0.05)
        * smoothStep(highlight);

    painter.setFont(line.mainFont);
    for (const WordUnit &unit : line.flow.words) {
        if (unit.glyphs.empty())
            continue;

        const qreal rowTop = unit.row * rowStride;
        const qreal baseTop = rowTop + rubyBand;
        const qreal baseline = baseTop + line.flow.ascent;
        const qreal romanBaseline =
            baseTop + baseRowHeight + line.flow.romanAscent;
        const qreal rubyBaseline = rowTop + rubyBand - fontPx * 0.08;
        const qint64 duration = qMax<qint64>(1, unit.endMs - unit.startMs);
        const qreal elapsed = qreal(positionMs - unit.startMs);
        const qreal progress = std::clamp(elapsed / qreal(duration), 0.0, 1.0);
        const qreal floatDuration = qMax<qreal>(1000.0, qreal(duration));

        qreal decorationFloat = 0.0;
        if (karaoke && style.wordFloat) {
            const qreal lastStart = unit.glyphs.back().sweepStart;
            decorationFloat = -liftHeight
                * wordLift(qMax<qreal>(0.0, elapsed), floatDuration, lastStart);
        }

        if (!karaoke) {
            for (const RubyMotion &motion : unit.rubies) {
                painter.setPen(style.dimColor);
                painter.drawText(QPointF(unit.x + motion.x, rubyBaseline),
                                 motion.text);
            }
            if (!unit.romanization.isEmpty() && line.flow.hasWordRoman) {
                painter.setFont(line.romanWordFont);
                painter.setPen(style.dimColor);
                painter.drawText(
                    QPointF(unit.x + (unit.width - unit.romanWidth) * 0.5,
                            romanBaseline),
                    unit.romanization);
                painter.setFont(line.mainFont);
            }
            painter.setPen(style.dimColor);
            for (const GlyphMotion &glyph : unit.glyphs) {
                painter.drawText(QPointF(unit.x + glyph.x, baseline),
                                 glyph.text);
            }
            continue;
        }

        if (line.flow.hasWordRoman && !unit.romanization.isEmpty()) {
            painter.setFont(line.romanWordFont);
            painter.setPen(blendColor(style.dimColor, style.activeColor,
                                      smoothStep(progress)));
            painter.drawText(
                QPointF(unit.x + (unit.width - unit.romanWidth) * 0.5,
                        romanBaseline + decorationFloat),
                unit.romanization);
            painter.setFont(line.mainFont);
        }

        for (const RubyMotion &motion : unit.rubies) {
            const qreal rubyDuration =
                qMax<qreal>(1.0, qreal(motion.endMs - motion.startMs));
            const qreal rubyProgress = std::clamp(
                qreal(positionMs - motion.startMs) / rubyDuration,
                0.0, 1.0);
            painter.setPen(blendColor(style.dimColor, style.activeColor,
                                      smoothStep(rubyProgress)));
            painter.drawText(QPointF(unit.x + motion.x, rubyBaseline),
                             motion.text);
        }

        const qreal fadeWidth = fontPx * style.wordFadeWidth;
        const qreal feather = std::clamp<qreal>(
            fadeWidth / qMax<qreal>(1.0, unit.baseWidth * 2.0), 0.02, 0.5);
        const qreal head = progress * (1.0 + 2.0 * feather) - feather;
        const auto sweepColorAt = [&](qreal normalizedX) {
            const qreal t = smoothStep(
                (head - normalizedX) / (2.0 * feather) + 0.5);
            return blendColor(style.dimColor, style.activeColor, t);
        };

        const int glyphCount = int(unit.glyphs.size());
        for (int glyphIndex = 0; glyphIndex < glyphCount; ++glyphIndex) {
            const GlyphMotion &glyph =
                unit.glyphs[static_cast<size_t>(glyphIndex)];
            if (glyph.text.trimmed().isEmpty())
                continue;

            qreal floatY = 0.0;
            if (style.wordFloat) {
                floatY = -liftHeight * wordLift(
                    qMax<qreal>(0.0, elapsed), floatDuration,
                    glyph.sweepStart);
            }

            qreal emphasis = 0.0;
            qreal emphasisScale = 1.0;
            qreal emphasisX = 0.0;
            qreal emphasisY = 0.0;
            if (style.emphasisGlow && unit.emphasize) {
                qreal du = qMax<qreal>(1000.0, qreal(duration));
                const qreal baseAmount = du / 2000.0;
                qreal amount = baseAmount > 1.0
                    ? std::sqrt(baseAmount)
                    : std::pow(baseAmount, 3.0);
                amount *= 0.6;
                if (unit.lastWord) {
                    amount *= 1.6;
                    du *= 1.2;
                }
                amount = qMin<qreal>(1.2, amount);
                const qreal charDelay = du / 2.5
                    / qMax(1, glyphCount) * glyphIndex;
                const qreal local = std::clamp(
                    (elapsed - charDelay) / du, 0.0, 1.0);
                emphasis = emphasizeEasing(local);
                emphasisScale = 1.0 + emphasis * 0.1 * amount;
                emphasisX = emphasis * 0.03 * amount
                    * (glyphCount * 0.5 - glyphIndex) * fontPx;
                emphasisY = -emphasis * 0.025 * amount * fontPx;
            }

            QPen pen;
            if (!style.wordSweep) {
                pen.setColor(style.activeColor);
            } else {
                const QColor leftColor = sweepColorAt(glyph.sweepStart);
                const QColor rightColor = sweepColorAt(glyph.sweepEnd);
                if (leftColor == rightColor) {
                    pen.setColor(leftColor);
                } else {
                    const qreal left = unit.x + glyph.x;
                    QLinearGradient gradient(left, 0,
                                             left + glyph.width, 0);
                    gradient.setColorAt(0.0, leftColor);
                    gradient.setColorAt(1.0, rightColor);
                    pen.setBrush(gradient);
                }
            }

            const QPointF position(unit.x + glyph.x,
                                   baseline + floatY + emphasisY);
            painter.save();
            if (emphasis > 0.001) {
                const QPointF pivot = position
                    + QPointF(glyph.width * 0.5, -fontPx * 0.3);
                painter.translate(pivot + QPointF(emphasisX, 0));
                painter.scale(emphasisScale, emphasisScale);
                painter.translate(-pivot);
                QColor glow = style.activeColor;
                glow.setAlphaF(glow.alphaF() * 0.12 * emphasis);
                painter.setPen(glow);
                painter.drawText(position + QPointF(-0.8, -0.6), glyph.text);
                painter.drawText(position + QPointF(0.8, 0.35), glyph.text);
            }
            painter.setPen(pen);
            painter.drawText(position, glyph.text);
            painter.restore();
        }
    }

    drawSubLines(painter, line, style.secondaryColor);
}

QImage renderSharpLineImage(LineLayout &line, const RenderStyle &style,
                            qreal dpr)
{
    const int logicalWidth = qMax(1, qCeil(line.contentWidth));
    const int logicalHeight = qMax(1, qCeil(line.height));
    if (line.cacheWidth == logicalWidth && !line.sharpCache.isNull()
        && qFuzzyCompare(line.cacheDpr, dpr)) {
        return line.sharpCache;
    }

    QImage image(qCeil(logicalWidth * dpr), qCeil(logicalHeight * dpr),
                 QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    image.setDevicePixelRatio(dpr);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setRenderHint(QPainter::VerticalSubpixelPositioning, true);
    drawLineContent(painter, line, style, 0, 0.0, false);
    painter.end();

    line.sharpCache = image;
    line.blurCache.clear();
    line.cacheWidth = logicalWidth;
    line.cacheDpr = dpr;
    return line.sharpCache;
}

void drawLineWithEffects(QPainter &painter, LineLayout &line, qreal y,
                         qreal focus, qreal opacity, qreal blurLevel,
                         qreal presentationScale, bool active,
                         qint64 activePosition, qint64 fadeOutPosition,
                         const RenderStyle &style, qreal dpr)
{
    if (opacity <= 0.0002)
        return;

    const qreal scale = line.scale.current() * presentationScale;
    const qreal pivotX = line.duet
        ? line.contentLeft + line.contentWidth : line.contentLeft;
    const qreal pivotY = y + line.height * 0.5;
    painter.save();
    painter.translate(pivotX, pivotY);
    painter.scale(scale, scale);
    painter.translate(-pivotX, -pivotY);

    if (focus < 1.0) {
        const QImage sharp = renderSharpLineImage(line, style, dpr);
        QImage image = sharp;
        const int blurKey = qRound(blurLevel * 4.0);
        if (blurKey > 0) {
            const auto cached = line.blurCache.constFind(blurKey);
            if (cached != line.blurCache.cend()) {
                image = cached.value();
            } else {
                image = blurImage(sharp, blurKey / 4.0);
                if (line.blurCache.size() >= 6)
                    line.blurCache.erase(line.blurCache.begin());
                line.blurCache.insert(blurKey, image);
            }
        }
        const qreal inactiveOpacity = line.nonDynamic ? 0.20 : 1.0;
        painter.setOpacity(opacity * (1.0 - focus) * inactiveOpacity);
        painter.drawImage(QPointF(line.contentLeft, y), image);
    }

    if (focus > 0.0) {
        painter.save();
        painter.setOpacity(opacity * 0.85 * focus);
        painter.translate(line.contentLeft, y);
        drawLineContent(painter, line, style,
                        active ? activePosition : fadeOutPosition,
                        focus, true);
        painter.restore();
    }
    painter.restore();
}

} // namespace

struct AmllLyricsView::Impl {
    QVector<LyricLine> rawLyrics;
    LyricsProcessor::Result processed;
    LyricsProcessor::OptimizeOptions optimizeOptions{
        true, true, true, true, false};
    LyricsProcessor::MaskMode maskMode = LyricsProcessor::MaskMode::Disabled;
    QChar maskChar = QLatin1Char('*');

    std::vector<GroupLayout> groups;
    std::vector<InterludeRange> interludes;
    QVector<bool> playingFlags;
    QVector<bool> highlightFlags;

    QColor activeColor = QColor(Qt::white);
    QColor dimColor = QColor(255, 255, 255, 77);
    QColor secondaryColor = QColor(255, 255, 255, 77);
    int mainFontPx = 42;
    QString emptyText;

    bool nonDynamic = false;
    bool hasDuet = false;
    qreal wordFadeWidth = 0.5;
    bool hidePassedLines = false;
    bool alwaysPostpositionBackground = false;
    bool enableScale = true;
    bool enableBlur = true;
    bool enableSpring = true;
    AmllLyricsView::AlignAnchor alignAnchor =
        AmllLyricsView::AlignAnchor::Center;

    qint64 positionMs = 0;
    qint64 sampledPositionMs = 0;
    QElapsedTimer sampleClock;
    bool waitingForSeek = false;
    qint64 maxEndMs = 0;
    bool playing = false;
    bool endOfSong = false;

    int scrollToIndex = 0;
    int latestHighlighted = -1;
    int activeInterlude = -1;
    bool canDisplayInterlude = false;
    InterludeState interludeState;
    QRectF interludeGeometry;

    int hoveredIndex = -1;
    bool pointerInside = false;

    qreal manualScroll = 0;
    qreal manualScrollMin = 0;
    qreal manualScrollMax = 0;
    bool autoAlignSuspended = false;
    qreal anchorBase = 0;
    qreal frozenAnchorBase = 0;
    qint64 interactionEndMs = 0;
    qreal inertiaVelocity = 0;
    bool touchScrolling = false;
    bool touchPending = false;
    QPointF touchStart;
    qreal touchStartScroll = 0;
    qreal touchLastY = 0;
    qreal touchVelocity = 0;
    qint64 touchLastTimeMs = 0;

    QElapsedTimer frameClock;
    QTimer *frameTimer = nullptr;
};

AmllLyricsView::AmllLyricsView(QWidget *parent)
    : QWidget(parent), m_impl(std::make_unique<Impl>())
{
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_AcceptTouchEvents);
    setAutoFillBackground(false);
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    const auto &initial = LyricEffectSettings::instance();
    m_impl->wordFadeWidth = initial.wordFadeWidth();
    m_impl->hidePassedLines = initial.hidePassedLines();
    m_impl->alwaysPostpositionBackground =
        initial.alwaysPostpositionBackground();

    m_impl->frameTimer = new QTimer(this);
    m_impl->frameTimer->setTimerType(Qt::PreciseTimer);
    m_impl->frameTimer->setInterval(16);
    connect(m_impl->frameTimer, &QTimer::timeout, this, [this]() {
        if (!isVisible() || m_impl->groups.empty()) {
            m_impl->frameTimer->stop();
            return;
        }
        const qreal delta = std::clamp<qreal>(
            m_impl->frameClock.restart() / 1000.0, 0.001, kMaxFrameDeltaSecs);

        bool clockMoving = false;
        if (m_impl->playing && m_impl->sampleClock.isValid()
            && !m_impl->waitingForSeek) {
            const qint64 elapsed = m_impl->sampleClock.elapsed();
            const qint64 position = m_impl->sampledPositionMs
                + qMin(elapsed, kMaxVisualLeadMs);
            if (position > m_impl->positionMs)
                updateTimeline(position, false);
            clockMoving = elapsed < kMaxVisualLeadMs;
        }

        if (m_impl->canDisplayInterlude)
            m_impl->interludeState.syncClock(m_impl->positionMs);

        bool inertiaEnded = false;
        if (!qFuzzyIsNull(m_impl->inertiaVelocity)) {
            const qreal decay = std::exp(-5.6 * delta);
            const qreal next = m_impl->manualScroll
                + m_impl->inertiaVelocity * (1.0 - decay) / 5.6;
            m_impl->manualScroll = next;
            m_impl->inertiaVelocity *= decay;
            updateLineTargets(false, false);
            if (m_impl->manualScroll != next
                || qAbs(m_impl->inertiaVelocity) < 20.0) {
                m_impl->inertiaVelocity = 0;
                inertiaEnded = true;
            }
        }
        if (inertiaEnded)
            updateBlurTargets();

        bool moving = false;
        for (GroupLayout &group : m_impl->groups) {
            if (m_impl->enableSpring) {
                if (!group.y.arrived())
                    group.y.update(delta);
                if (!group.bgSlideY.arrived())
                    group.bgSlideY.update(delta);
                if (!group.main.scale.arrived())
                    group.main.scale.update(delta);
                if (group.background && !group.background->scale.arrived())
                    group.background->scale.update(delta);
                moving = moving || !group.y.arrived()
                    || !group.bgSlideY.arrived()
                    || !group.main.scale.arrived()
                    || (group.background && !group.background->scale.arrived());
            }
            moving |= approach(group.highlight, group.active ? 1.0 : 0.0,
                               delta / (group.active ? 0.30 : 0.45));
            moving |= approach(group.hover,
                               m_impl->pointerInside
                                       && m_impl->hoveredIndex
                                           == int(&group - m_impl->groups.data())
                                   ? 1.0 : 0.0,
                               delta / 0.16);
            moving |= approach(group.blur, group.blurTarget, delta * 44.0);
        }

        bool interludeMoving = false;
        if (m_impl->interludeState.phase != InterludePhase::Idle) {
            interludeMoving = m_impl->interludeState.update(delta * 1000.0);
            if (!m_impl->playing
                && m_impl->interludeState.phase == InterludePhase::Performing) {
                interludeMoving = false;
            }
        }
        if (m_impl->interludeState.phase == InterludePhase::Idle)
            m_impl->canDisplayInterlude = false;

        update();
        if (!clockMoving && !moving && !interludeMoving
            && qFuzzyIsNull(m_impl->inertiaVelocity)) {
            m_impl->frameTimer->stop();
        }
    });

    auto &fx = LyricEffectSettings::instance();
    connect(&fx, &LyricEffectSettings::layoutChanged, this, [this]() {
        const auto &settings = LyricEffectSettings::instance();
        m_impl->alwaysPostpositionBackground =
            settings.alwaysPostpositionBackground();
        rebuildLayout(true);
        updateLineTargets(false, false);
        update();
    });
    connect(&fx, &LyricEffectSettings::effectsChanged, this, [this]() {
        const auto &settings = LyricEffectSettings::instance();
        m_impl->wordFadeWidth = settings.wordFadeWidth();
        m_impl->hidePassedLines = settings.hidePassedLines();
        updateLineTargets(false, false);
        update();
    });
}

AmllLyricsView::~AmllLyricsView() = default;

void AmllLyricsView::setLyrics(const QVector<LyricLine> &lyrics)
{
    m_impl->rawLyrics = lyrics;
    m_impl->positionMs = 0;
    m_impl->sampledPositionMs = 0;
    m_impl->sampleClock.invalidate();
    m_impl->waitingForSeek = false;
    m_impl->scrollToIndex = 0;
    m_impl->latestHighlighted = -1;
    m_impl->activeInterlude = -1;
    m_impl->canDisplayInterlude = false;
    m_impl->interludeState = InterludeState();
    m_impl->manualScroll = 0;
    m_impl->inertiaVelocity = 0;
    m_impl->autoAlignSuspended = false;
    m_impl->touchScrolling = false;
    m_impl->touchPending = false;
    m_impl->hoveredIndex = -1;
    m_impl->endOfSong = false;

    rebuildProcessedLines();
    updateTimeline(0, true);
    resetView();
    scheduleFrame();
    update();
}

void AmllLyricsView::rebuildProcessedLines(bool preservePosition)
{
    m_impl->processed = LyricsProcessor::process(
        m_impl->rawLyrics, m_impl->optimizeOptions,
        m_impl->maskMode, m_impl->maskChar);
    m_impl->nonDynamic = m_impl->processed.nonDynamic;
    m_impl->hasDuet = m_impl->processed.hasDuet;
    rebuildLayout(preservePosition);
    updateTimeline(m_impl->positionMs, true);
}

void AmllLyricsView::rebuildLayout(bool preservePosition)
{
    struct SavedState {
        qreal y = 0;
        qreal bgSlide = 0;
        qreal mainScale = 1;
        qreal bgScale = 1;
        qreal highlight = 0;
        qreal hover = 0;
        qreal blur = 0;
        bool active = false;
        bool highlighted = false;
        qint64 fadeOutPosition = 0;
    };
    std::vector<SavedState> saved;
    if (preservePosition) {
        saved.reserve(m_impl->groups.size());
        for (const GroupLayout &group : m_impl->groups) {
            SavedState state;
            state.y = group.y.current();
            state.bgSlide = group.bgSlideY.current();
            state.mainScale = group.main.scale.current();
            state.bgScale = group.background
                ? group.background->scale.current() : 1.0;
            state.highlight = group.highlight;
            state.hover = group.hover;
            state.blur = group.blur;
            state.active = group.active;
            state.highlighted = group.highlighted;
            state.fadeOutPosition = group.fadeOutPositionMs;
            saved.push_back(state);
        }
    }

    m_impl->groups.clear();
    if (width() <= 0 || m_impl->processed.lines.isEmpty()) {
        m_impl->interludes.clear();
        update();
        return;
    }

    const int rootFontPx = effectiveFontPx(m_impl->mainFontPx);
    const qreal sidePadding = qBound<qreal>(16.0, rootFontPx, 34.0);
    const qreal lineSpacing = LyricEffectSettings::instance().lineSpacing();
    QVector<LyricLine> lines = m_impl->processed.lines;
    for (int i = 0; i < lines.size(); ++i) {
        LyricLine &line = lines[i];
        if (line.background || line.endTime > line.time)
            continue;
        qint64 end = line.time + kTailMs;
        for (int j = i + 1; j < lines.size(); ++j) {
            if (!lines.at(j).background && lines.at(j).time > line.time) {
                end = lines.at(j).time;
                break;
            }
        }
        line.endTime = end;
    }
    for (int i = 0; i < lines.size(); ++i) {
        const LyricLine &source = lines.at(i);
        if (source.background && !m_impl->groups.empty()) {
            GroupLayout &group = m_impl->groups.back();
            LyricLine effective = source;
            if (effective.endTime <= effective.time)
                effective.endTime = group.main.endMs;
            group.background = std::make_unique<LineLayout>(
                buildLineLayout(effective, true, group.main.duet, rootFontPx,
                                width(), sidePadding, m_impl->hasDuet,
                                m_impl->nonDynamic, lineSpacing));
            group.background->endMs = qMax(group.background->endMs,
                                           group.background->startMs);
            continue;
        }

        GroupLayout group;
        group.main = buildLineLayout(source, false, false, rootFontPx,
                                     width(), sidePadding, m_impl->hasDuet,
                                     m_impl->nonDynamic, lineSpacing);
        group.startMs = group.main.startMs;
        group.endMs = group.main.endMs;
        group.seekMs = group.main.seekMs;
        m_impl->groups.push_back(std::move(group));
    }

    for (size_t i = 0; i < m_impl->groups.size(); ++i) {
        GroupLayout &group = m_impl->groups[i];
        if (group.background) {
            const qint64 bgStart = !group.background->source.words.isEmpty()
                ? group.background->source.words.first().startMs
                : group.background->startMs;
            const qint64 mainStart = !group.main.source.words.isEmpty()
                ? group.main.source.words.first().startMs
                : group.main.startMs;
            group.bgFirst = bgStart < mainStart;
        }

        if (preservePosition && i < saved.size()) {
            const SavedState &state = saved[i];
            group.y.setPosition(state.y);
            group.bgSlideY.setPosition(state.bgSlide);
            group.main.scale.setPosition(state.mainScale);
            if (group.background)
                group.background->scale.setPosition(state.bgScale);
            group.highlight = state.highlight;
            group.hover = state.hover;
            group.blur = state.blur;
            group.active = state.active;
            group.highlighted = state.highlighted;
            group.fadeOutPositionMs = state.fadeOutPosition;
        } else {
            group.y.setPosition(height() * 2.0 + i * 2.0);
            group.main.scale.setPosition(1.0);
            if (group.background)
                group.background->scale.setPosition(1.0);
            const bool shouldBgFirst = group.background
                && !m_impl->alwaysPostpositionBackground && group.bgFirst;
            group.bgSlideY.setPosition(shouldBgFirst ? 80.0 : -80.0);
        }
    }

    m_impl->playingFlags.resize(m_impl->groups.size());
    m_impl->highlightFlags.resize(m_impl->groups.size());
    if (!preservePosition)
        std::fill(m_impl->playingFlags.begin(), m_impl->playingFlags.end(), false);
    if (!preservePosition)
        std::fill(m_impl->highlightFlags.begin(), m_impl->highlightFlags.end(), false);

    // 重新预计算间奏区间。
    m_impl->interludes.clear();
    qint64 maxEnd = 0;
    for (size_t i = 0; i < m_impl->groups.size(); ++i)
        maxEnd = qMax(maxEnd, m_impl->groups[i].endMs);
    m_impl->maxEndMs = maxEnd;

    const int count = static_cast<int>(m_impl->groups.size());
    qint64 prefixMaxEnd = 0;
    for (int i = -1; i < count - 1; ++i) {
        if (i >= 0)
            prefixMaxEnd = qMax(prefixMaxEnd,
                                m_impl->groups[static_cast<size_t>(i)].endMs);
        const qint64 nextStart = m_impl->groups[static_cast<size_t>(i + 1)].startMs;
        const qint64 gapEnd = qMax(prefixMaxEnd, nextStart);
        if (gapEnd - prefixMaxEnd >= kInterludeMinGapMs) {
            m_impl->interludes.push_back(
                InterludeRange{prefixMaxEnd, gapEnd, i});
        }
    }

    if (m_impl->activeInterlude >= int(m_impl->interludes.size()))
        m_impl->activeInterlude = -1;
    if (m_impl->activeInterlude >= 0) {
        const InterludeRange &range =
            m_impl->interludes[static_cast<size_t>(m_impl->activeInterlude)];
        if (m_impl->positionMs < range.startMs
            || m_impl->positionMs >= range.endMs) {
            m_impl->activeInterlude = -1;
            m_impl->canDisplayInterlude = false;
        }
    }

    updateLineTargets(false, false);
    update();
}

void AmllLyricsView::updateLineTargets(bool stagger, bool seeking)
{
    if (m_impl->groups.empty() || height() <= 0)
        return;

    const auto &fx = LyricEffectSettings::instance();
    const qreal fontPx = effectiveFontPx(m_impl->mainFontPx);
    const qreal lineSpacing = fx.lineSpacing();
    const qreal padding = fontPx * kGroupPaddingEm * lineSpacing;
    const qreal gap = fontPx * kGroupGapEm * lineSpacing;

    for (GroupLayout &group : m_impl->groups) {
        const qreal mainHeight = group.main.height;
        const qreal bgHeight = group.background ? group.background->height : 0.0;
        const bool shouldBgFirst = group.background
            && !m_impl->alwaysPostpositionBackground && group.bgFirst;
        group.bgInFlow = group.background
            && (shouldBgFirst || group.active || !m_impl->playing);
        group.padding = padding;
        group.gap = gap;
        group.mainTop = padding * 0.5 + (shouldBgFirst ? bgHeight + gap : 0.0);
        group.bgTop = shouldBgFirst
            ? padding * 0.5 : group.mainTop + mainHeight + gap;
        group.height = padding + mainHeight
            + (group.bgInFlow ? bgHeight + gap : 0.0);
    }

    std::vector<qreal> prefix(m_impl->groups.size() + 1, 0.0);
    for (size_t i = 0; i < m_impl->groups.size(); ++i)
        prefix[i + 1] = prefix[i] + m_impl->groups[i].height;

    const qreal dotHeight = std::clamp<qreal>(
        fontPx * 0.5, height() * 0.01, fontPx * 3.0);
    const qreal dotMargin = fontPx * 0.4;
    const qreal interludeHeight = dotHeight + dotMargin * 2.0;
    const int activeInterlude = m_impl->canDisplayInterlude
        ? m_impl->activeInterlude : -1;
    const int interludeAnchor = activeInterlude >= 0
        ? m_impl->interludes[static_cast<size_t>(activeInterlude)].anchorIndex
        : -1;

    int focus = qBound(0, m_impl->scrollToIndex,
                       int(m_impl->groups.size()) - 1);
    if (m_impl->activeInterlude >= 0 && !m_impl->canDisplayInterlude) {
        const InterludeRange &range =
            m_impl->interludes[static_cast<size_t>(m_impl->activeInterlude)];
        focus = qBound(0, range.anchorIndex + 1,
                       int(m_impl->groups.size()) - 1);
    }
    if (m_impl->endOfSong)
        focus = int(m_impl->groups.size()) - 1;

    qreal focalTop = prefix[static_cast<size_t>(focus)];
    qreal focalHeight = m_impl->groups[static_cast<size_t>(focus)].height;
    if (activeInterlude >= 0) {
        focalTop = prefix[static_cast<size_t>(interludeAnchor + 1)];
        focalHeight = interludeHeight;
    }

    qreal anchorOffset = focalHeight * 0.5;
    if (m_impl->alignAnchor == AlignAnchor::Top)
        anchorOffset = 0.0;
    else if (m_impl->alignAnchor == AlignAnchor::Bottom)
        anchorOffset = focalHeight;
    const qreal anchorBase = m_impl->autoAlignSuspended
        ? m_impl->frozenAnchorBase
        : height() * fx.alignPosition() - focalTop - anchorOffset;
    m_impl->anchorBase = anchorBase;
    const qreal contentBottom = anchorBase + prefix.back()
        + (activeInterlude >= 0 ? interludeHeight : 0.0);
    m_impl->manualScrollMax = height() * 0.78 - anchorBase;
    m_impl->manualScrollMin = height() * 0.22 - contentBottom;
    m_impl->manualScroll = std::clamp(
        m_impl->manualScroll, m_impl->manualScrollMin, m_impl->manualScrollMax);
    const qreal base = anchorBase + m_impl->manualScroll;

    const bool cascade = stagger && !m_impl->autoAlignSuspended;
    qint64 intervalMs = 0;
    if (focus > 0) {
        intervalMs = m_impl->groups[static_cast<size_t>(focus)].startMs
            - m_impl->groups[static_cast<size_t>(focus - 1)].startMs;
    }
    const qreal cascadeStep = qBound<qreal>(0.006, intervalMs / 42000.0, 0.017);

    for (int i = 0; i < int(m_impl->groups.size()); ++i) {
        GroupLayout &group = m_impl->groups[static_cast<size_t>(i)];
        if (m_impl->autoAlignSuspended) {
            group.y.setParams((m_impl->touchScrolling ? 520 : 190)
                                  * fx.springStrength(),
                              (m_impl->touchScrolling ? 46 : 27.5)
                                  * fx.springDamping());
        } else {
            setPosYSpringPolicy(group.y, seeking, activeInterlude >= 0,
                                intervalMs, m_impl->endOfSong,
                                fx.springStrength(), fx.springDamping());
        }
        const qreal extra = activeInterlude >= 0
                && i > interludeAnchor ? interludeHeight : 0.0;
        const qreal target = base + prefix[static_cast<size_t>(i)] + extra;
        const qreal delay = cascade
            ? qBound<qreal>(0.0, i - focus, 3.0) * cascadeStep : 0.0;
        if (m_impl->enableSpring)
            group.y.setTarget(target, delay);
        else
            group.y.setPosition(target);

        if (m_impl->autoAlignSuspended) {
            group.bgSlideY.setParams(
                (m_impl->touchScrolling ? 520 : 190) * fx.springStrength(),
                (m_impl->touchScrolling ? 46 : 27.5) * fx.springDamping(), 0.9);
        } else {
            setPosYSpringPolicy(group.bgSlideY, seeking,
                                activeInterlude >= 0, intervalMs,
                                m_impl->endOfSong, fx.springStrength(),
                                fx.springDamping());
        }
        const bool shouldBgFirst = group.background
            && !m_impl->alwaysPostpositionBackground && group.bgFirst;
        const qreal bgTarget = (!m_impl->playing || group.active) ? 0.0
            : (shouldBgFirst ? 80.0 : -80.0);
        if (m_impl->enableSpring)
            group.bgSlideY.setTarget(bgTarget, delay);
        else
            group.bgSlideY.setPosition(bgTarget);

        const auto applyScale = [&](Spring &spring, qreal targetScale,
                                    qreal targetDelay, qreal stiffness,
                                    qreal damping, qreal mass) {
            spring.setParams(stiffness * fx.springStrength(),
                             damping * fx.springDamping(), mass);
            if (m_impl->enableSpring)
                spring.setTarget(targetScale, targetDelay);
            else
                spring.setPosition(targetScale);
        };
        const qreal mainScale = m_impl->enableScale && m_impl->playing
                && !group.active ? fx.inactiveScale() : 1.0;
        applyScale(group.main.scale, mainScale, delay, 100, 25, 2);
        if (group.background) {
            const qreal bgScale = m_impl->playing && !group.active
                ? qMin<qreal>(1.0, fx.inactiveScale() * 0.78) : 1.0;
            applyScale(group.background->scale, bgScale, delay, 50, 20, 1);
        }
    }

    if (activeInterlude >= 0 && interludeAnchor < int(m_impl->groups.size())) {
        const qreal interludeY =
            base + prefix[static_cast<size_t>(interludeAnchor + 1)];
        const int nextIndex = interludeAnchor + 1;
        const bool nextDuet = nextIndex < int(m_impl->groups.size())
            && m_impl->groups[static_cast<size_t>(nextIndex)].main.duet;
        const qreal dotsWidth = dotHeight * 0.6 * 3.0
            + dotHeight * 0.36 * 2.0;
        const qreal sidePadding = qBound<qreal>(16.0, fontPx, 34.0);
        const qreal left = nextDuet
            ? width() - sidePadding - dotsWidth : sidePadding;
        m_impl->interludeState.setTransform(
            left, interludeY + dotMargin,
            !m_impl->enableSpring || m_impl->touchScrolling);
        m_impl->interludeGeometry = QRectF(
            left, interludeY + dotMargin, dotsWidth, dotHeight);
    }
    updateBlurTargets();
    scheduleFrame();
}

void AmllLyricsView::updateBlurTargets()
{
    const auto &fx = LyricEffectSettings::instance();
    const bool touchInteractionActive = m_impl->touchScrolling
        || !qFuzzyIsNull(m_impl->inertiaVelocity);
    const bool enabled = m_impl->enableBlur && fx.distanceBlur()
        && !m_impl->pointerInside && !touchInteractionActive;
    const int latest = m_impl->latestHighlighted >= 0
        ? m_impl->latestHighlighted : m_impl->scrollToIndex;
    for (int i = 0; i < int(m_impl->groups.size()); ++i) {
        GroupLayout &group = m_impl->groups[static_cast<size_t>(i)];
        const int distance = i < m_impl->scrollToIndex
            ? m_impl->scrollToIndex - i + 1 : qAbs(i - latest);
        group.blurTarget = enabled && !group.active
            ? fx.blurStrength() * qMin(
                  kBlurMax, (width() <= 1024 ? 0.8 : 1.0) * (1.0 + distance))
            : 0.0;
    }
}

void AmllLyricsView::scheduleFrame()
{
    if (!m_impl->frameTimer->isActive() && isVisible()
        && !m_impl->groups.empty()) {
        m_impl->frameClock.start();
        m_impl->frameTimer->start();
    }
}

void AmllLyricsView::updateTimeline(qint64 positionMs, bool jumped)
{
    if (m_impl->groups.empty())
        return;
    if (!jumped && positionMs == m_impl->positionMs) {
        m_impl->interludeState.syncClock(positionMs);
        return;
    }

    const int previousScrollTo = m_impl->scrollToIndex;
    const int previousInterlude = m_impl->activeInterlude;
    const bool previousEnd = m_impl->endOfSong;
    const qint64 previousPosition = m_impl->positionMs;
    m_impl->positionMs = positionMs;

    int activeInterlude = -1;
    for (int i = 0; i < int(m_impl->interludes.size()); ++i) {
        const InterludeRange &range = m_impl->interludes[static_cast<size_t>(i)];
        if (positionMs >= range.startMs && positionMs < range.endMs) {
            activeInterlude = i;
            break;
        }
    }
    m_impl->activeInterlude = activeInterlude;

    if (activeInterlude >= 0) {
        const InterludeRange &range =
            m_impl->interludes[static_cast<size_t>(activeInterlude)];
        m_impl->interludeState.setInterlude(
            range.startMs, range.endMs, positionMs,
            jumped,
            range.anchorIndex);
        m_impl->canDisplayInterlude =
            m_impl->interludeState.phase != InterludePhase::Idle;
    } else {
        if (previousInterlude >= 0)
            m_impl->interludeState.clearInterlude(false);
        m_impl->canDisplayInterlude = false;
    }
    m_impl->interludeState.syncClock(positionMs);

    const bool pastLastLine = m_impl->maxEndMs > 0
        && positionMs >= m_impl->maxEndMs;
    m_impl->endOfSong = pastLastLine;

    const int count = int(m_impl->groups.size());
    QVector<bool> nextPlaying(count, false);
    QVector<bool> nextHighlight(count, false);

    if (jumped) {
        int anchorIndex = -1;
        for (int i = count - 1; i >= 0; --i) {
            const GroupLayout &group = m_impl->groups[static_cast<size_t>(i)];
            if (group.startMs <= positionMs && group.endMs > group.startMs) {
                anchorIndex = i;
                break;
            }
        }
        if (anchorIndex >= 0) {
            const qint64 anchorStart =
                m_impl->groups[static_cast<size_t>(anchorIndex)].startMs;
            for (int i = anchorIndex; i >= 0; --i) {
                const GroupLayout &group = m_impl->groups[static_cast<size_t>(i)];
                if (group.endMs <= anchorStart)
                    continue;
                if (group.startMs <= positionMs && group.endMs > positionMs)
                    nextPlaying[i] = true;
                nextHighlight[i] = true;
            }
            if ((activeInterlude >= 0 || pastLastLine)
                && !nextPlaying.contains(true)) {
                std::fill(nextHighlight.begin(), nextHighlight.end(), false);
            }
        }
    } else {
        bool addedPlaying = false;
        for (int i = 0; i < count; ++i) {
            const GroupLayout &group = m_impl->groups[static_cast<size_t>(i)];
            const bool playing = positionMs >= group.startMs
                && positionMs < group.endMs;
            nextPlaying[i] = playing;
            if (playing && !m_impl->playingFlags.value(i, false))
                addedPlaying = true;
        }
        nextHighlight = m_impl->highlightFlags;
        if (addedPlaying) {
            for (int i = 0; i < count; ++i) {
                if (!nextPlaying[i] && nextHighlight[i])
                    nextHighlight[i] = false;
            }
            for (int i = 0; i < count; ++i) {
                if (nextPlaying[i])
                    nextHighlight[i] = true;
            }
        }
        if ((activeInterlude >= 0 || pastLastLine)
            && !nextPlaying.contains(true)) {
            std::fill(nextHighlight.begin(), nextHighlight.end(), false);
        }
    }

    bool highlightedChanged = false;
    bool addedHighlight = false;
    int firstHighlighted = -1;
    int latestHighlighted = -1;
    for (int i = 0; i < count; ++i) {
        GroupLayout &group = m_impl->groups[static_cast<size_t>(i)];
        const bool wasHighlighted = group.highlighted;
        const bool highlighted = nextHighlight.value(i, false);
        if (wasHighlighted && !highlighted) {
            group.fadeOutPositionMs = jumped
                ? previousPosition : qMin(positionMs, group.endMs);
        }
        if (!wasHighlighted && highlighted)
            addedHighlight = true;
        group.highlighted = highlighted;
        highlightedChanged = highlightedChanged || wasHighlighted != highlighted;
        if (highlighted) {
            if (firstHighlighted < 0)
                firstHighlighted = i;
            latestHighlighted = i;
        }
    }

    if (firstHighlighted >= 0 || jumped)
        m_impl->scrollToIndex = firstHighlighted >= 0 ? firstHighlighted : 0;

    m_impl->latestHighlighted = latestHighlighted;
    for (int i = 0; i < count; ++i) {
        GroupLayout &group = m_impl->groups[static_cast<size_t>(i)];
        group.active = nextHighlight.value(i, false)
            || (i >= m_impl->scrollToIndex && i < latestHighlighted);
    }
    m_impl->playingFlags = nextPlaying;
    m_impl->highlightFlags = nextHighlight;

    const bool resume = m_impl->autoAlignSuspended
        && !m_impl->touchScrolling
        && (jumped
            || (addedHighlight && qFuzzyIsNull(m_impl->inertiaVelocity)
                && QDateTime::currentMSecsSinceEpoch()
                        - m_impl->interactionEndMs >= kAutoAlignResumeDelayMs));
    if (resume)
        resetScrollPosition();

    if (jumped || resume || previousInterlude != activeInterlude
        || highlightedChanged || previousScrollTo != m_impl->scrollToIndex
        || previousEnd != m_impl->endOfSong) {
        const bool advancing = !jumped && previousInterlude == activeInterlude
            && activeInterlude < 0
            && m_impl->scrollToIndex > previousScrollTo;
        updateLineTargets(advancing, jumped);
    }
}

void AmllLyricsView::setPosition(qint64 positionMs, bool seek)
{
    if (m_impl->rawLyrics.isEmpty() || height() <= 0)
        return;
    positionMs = qMax<qint64>(0, positionMs);
    if (m_impl->waitingForSeek) {
        if (!seek && m_impl->sampleClock.isValid()
            && m_impl->sampleClock.elapsed() < 350
            && qAbs(positionMs - m_impl->sampledPositionMs) > 120) {
            return;
        }
        m_impl->waitingForSeek = false;
    }
    const bool jumped = seek || positionMs < m_impl->sampledPositionMs - 250
        || positionMs > m_impl->positionMs + 500;
    if (!m_impl->sampleClock.isValid() || jumped
        || positionMs != m_impl->sampledPositionMs) {
        m_impl->sampledPositionMs = positionMs;
        m_impl->sampleClock.start();
    }
    if (jumped || !m_impl->playing || !isVisible()
        || positionMs > m_impl->positionMs) {
        updateTimeline(positionMs, jumped);
    }
    scheduleFrame();
    update();
}

void AmllLyricsView::setPlaying(bool playing)
{
    const bool changed = m_impl->playing != playing;
    m_impl->playing = playing;
    m_impl->interludeState.setPlaying(playing);
    if (!changed)
        return;
    m_impl->sampleClock.invalidate();
    updateLineTargets(false, false);
    scheduleFrame();
    update();
}

void AmllLyricsView::setTextStyle(const QColor &active, const QColor &dim,
                                  const QColor &secondary, int mainFontPx)
{
    const int safeFontPx = qBound(24, mainFontPx, 64);
    if (m_impl->activeColor == active && m_impl->dimColor == dim
        && m_impl->secondaryColor == secondary
        && m_impl->mainFontPx == safeFontPx) {
        return;
    }
    m_impl->activeColor = active;
    m_impl->dimColor = dim;
    m_impl->secondaryColor = secondary.isValid() ? secondary : dim;
    m_impl->mainFontPx = safeFontPx;
    rebuildLayout(true);
    updateLineTargets(false, false);
    update();
}

void AmllLyricsView::setEmptyText(const QString &text)
{
    if (m_impl->emptyText == text)
        return;
    m_impl->emptyText = text;
    update();
}

void AmllLyricsView::setWordFadeWidth(qreal width)
{
    m_impl->wordFadeWidth = std::clamp(width, 0.01, 1.0);
    update();
}

void AmllLyricsView::setHidePassedLines(bool hide)
{
    m_impl->hidePassedLines = hide;
    update();
}

void AmllLyricsView::setAlwaysPostpositionBackground(bool alwaysPostposition)
{
    if (m_impl->alwaysPostpositionBackground == alwaysPostposition)
        return;
    m_impl->alwaysPostpositionBackground = alwaysPostposition;
    rebuildLayout(true);
    updateLineTargets(false, false);
    update();
}

void AmllLyricsView::setEnableScale(bool enable)
{
    if (m_impl->enableScale == enable)
        return;
    m_impl->enableScale = enable;
    updateLineTargets(false, false);
    update();
}

void AmllLyricsView::setEnableBlur(bool enable)
{
    if (m_impl->enableBlur == enable)
        return;
    m_impl->enableBlur = enable;
    updateBlurTargets();
    update();
}

void AmllLyricsView::setEnableSpring(bool enable)
{
    if (m_impl->enableSpring == enable)
        return;
    m_impl->enableSpring = enable;
    updateLineTargets(false, false);
    update();
}

void AmllLyricsView::setAlignAnchor(AlignAnchor anchor)
{
    if (m_impl->alignAnchor == anchor)
        return;
    m_impl->alignAnchor = anchor;
    updateLineTargets(false, false);
    update();
}

void AmllLyricsView::setMaskObsceneWords(LyricsProcessor::MaskMode mode,
                                         QChar maskChar)
{
    if (m_impl->maskMode == mode && m_impl->maskChar == maskChar)
        return;
    m_impl->maskMode = mode;
    m_impl->maskChar = maskChar.isNull() ? QLatin1Char('*') : maskChar;
    rebuildProcessedLines(true);
    updateLineTargets(false, false);
    update();
}

void AmllLyricsView::setOptimizeOptions(
    const LyricsProcessor::OptimizeOptions &options)
{
    m_impl->optimizeOptions = options;
    rebuildProcessedLines(true);
    updateLineTargets(false, false);
    update();
}

void AmllLyricsView::resetScrollPosition()
{
    m_impl->manualScroll = 0;
    m_impl->autoAlignSuspended = false;
    m_impl->inertiaVelocity = 0;
    m_impl->touchScrolling = false;
    m_impl->touchPending = false;
    m_impl->frozenAnchorBase = 0;
}

void AmllLyricsView::setAutoAlignSuspended(bool suspended, bool touchInteraction)
{
    if (!m_impl->autoAlignSuspended)
        m_impl->frozenAnchorBase = m_impl->anchorBase;
    m_impl->autoAlignSuspended = suspended;
    m_impl->touchScrolling = suspended && touchInteraction;
}

void AmllLyricsView::resetView()
{
    updateLineTargets(false, false);
    for (GroupLayout &group : m_impl->groups) {
        group.y.setPosition(group.y.target());
        group.bgSlideY.setPosition(group.bgSlideY.target());
        group.main.scale.setPosition(group.main.scale.target());
        if (group.background)
            group.background->scale.setPosition(group.background->scale.target());
        group.blur = group.blurTarget;
        group.main.blur = group.blurTarget;
        if (group.background)
            group.background->blur = group.blurTarget;
        group.highlight = group.active ? 1.0 : 0.0;
    }
    update();
}

void AmllLyricsView::paintEvent(QPaintEvent *event)
{
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::TextAntialiasing, true);
    painter.setRenderHint(QPainter::VerticalSubpixelPositioning, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    if (m_impl->groups.empty()) {
        const QColor emptyColor = m_impl->dimColor;
        const int cx = width() / 2;
        const int cy = height() / 2 - 8;
        painter.setPen(QPen(emptyColor, 2.0));
        painter.setBrush(Qt::NoBrush);
        QPainterPath doc;
        doc.moveTo(cx - 15, cy - 20);
        doc.lineTo(cx + 8, cy - 20);
        doc.lineTo(cx + 16, cy - 12);
        doc.lineTo(cx + 16, cy + 20);
        doc.lineTo(cx - 15, cy + 20);
        doc.closeSubpath();
        painter.drawPath(doc);
        painter.drawLine(QPointF(cx - 8, cy - 7), QPointF(cx + 9, cy - 7));
        painter.drawLine(QPointF(cx - 8, cy + 2), QPointF(cx + 9, cy + 2));
        painter.drawLine(QPointF(cx - 8, cy + 11), QPointF(cx + 3, cy + 11));
        painter.setPen(emptyColor);
        painter.setFont(font());
        painter.drawText(QRect(0, cy + 36, width(), 36),
                         Qt::AlignHCenter | Qt::AlignTop, m_impl->emptyText);
        return;
    }

    const qreal fontPx = effectiveFontPx(m_impl->mainFontPx);
    const auto &fx = LyricEffectSettings::instance();
    const RenderStyle style{
        m_impl->activeColor,
        m_impl->dimColor,
        m_impl->secondaryColor,
        m_impl->wordFadeWidth,
        m_impl->positionMs,
        fx.wordSweep(),
        fx.wordFloat(),
        fx.emphasisGlow(),
    };
    const qreal dpr = devicePixelRatioF();
    const int passedBoundary = m_impl->canDisplayInterlude
        && m_impl->activeInterlude >= 0
        ? m_impl->interludes[static_cast<size_t>(m_impl->activeInterlude)].anchorIndex + 1
        : m_impl->scrollToIndex;

    for (int i = 0; i < int(m_impl->groups.size()); ++i) {
        GroupLayout &group = m_impl->groups[static_cast<size_t>(i)];
        const qreal groupY = group.y.current();
        const qreal groupHeight = group.height;
        if (groupY + groupHeight < -16 || groupY > height() + 16) {
            group.screenRect = {};
            continue;
        }

        group.screenRect = QRectF(0, groupY, width(), qMax(1.0, groupHeight));
        const qreal focus = smoothStep(group.highlight);
        qreal groupOpacity = 1.0;
        if (m_impl->hidePassedLines && m_impl->playing
            && i < passedBoundary && !group.highlighted) {
            groupOpacity = 0.0001;
        }

        if (group.hover > 0.0) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(255, 255, 255,
                                    qRound(19 * smoothStep(group.hover))));
            painter.drawRoundedRect(
                QRectF(group.main.contentLeft - 8, groupY + 2,
                       group.main.contentWidth + 16,
                       qMax(1.0, groupHeight - 4)),
                8, 8);
        }

        drawLineWithEffects(painter, group.main,
                            groupY + group.mainTop, focus, groupOpacity,
                            group.blur, 1.0, group.active,
                            m_impl->positionMs, group.fadeOutPositionMs,
                            style, dpr);
        if (group.background) {
            const bool bgVisible = !m_impl->playing || group.active;
            if (bgVisible) {
                const qreal slide = group.bgSlideY.current();
                const qreal activeProgress = qBound<qreal>(
                    0.0, 1.0 - qAbs(slide) / 80.0, 1.0);
                const qreal presentationScale =
                    0.8 + activeProgress * 0.2;
                const qreal bgY = groupY + group.bgTop
                    + (slide / 100.0) * qMax<qreal>(1.0, group.background->height);
                drawLineWithEffects(painter, *group.background, bgY, focus,
                                    groupOpacity * 0.4, group.blur,
                                    presentationScale, group.active,
                                    m_impl->positionMs, group.fadeOutPositionMs,
                                    style, dpr);
            }
        }
    }

    if (m_impl->interludeState.visible
        && m_impl->interludeGeometry.width() > 0) {
        const qreal dotHeight = m_impl->interludeGeometry.height();
        const qreal dotDiameter = dotHeight * 0.6;
        const qreal gap = dotHeight * 0.36;
        const qreal widthDots = dotDiameter * 3.0 + gap * 2.0;
        const qreal left = m_impl->interludeGeometry.left();
        const qreal top = m_impl->interludeState.posY.current();
        const QPointF center(left + widthDots * 0.5,
                             top + dotHeight * 0.5);
        painter.save();
        painter.translate(center);
        painter.scale(m_impl->interludeState.scale,
                      m_impl->interludeState.scale);
        painter.translate(-center);
        painter.setPen(Qt::NoPen);
        for (int i = 0; i < 3; ++i) {
            QColor dot = m_impl->activeColor;
            dot.setAlphaF(dot.alphaF() * m_impl->interludeState.opacity
                          * m_impl->interludeState.dotOpacities[
                              static_cast<size_t>(i)]);
            painter.setBrush(dot);
            painter.drawEllipse(
                QPointF(left + dotDiameter * 0.5
                            + i * (dotDiameter + gap),
                        top + dotHeight * 0.5),
                dotDiameter * 0.5, dotDiameter * 0.5);
        }
        painter.restore();
    }
}

void AmllLyricsView::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    rebuildLayout(true);
    updateLineTargets(false, false);
    scheduleFrame();
}

void AmllLyricsView::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    scheduleFrame();
}

void AmllLyricsView::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    m_impl->frameTimer->stop();
    m_impl->inertiaVelocity = 0;
    m_impl->touchScrolling = false;
    m_impl->touchPending = false;
    m_impl->pointerInside = false;
    m_impl->hoveredIndex = -1;
    updateBlurTargets();
}

void AmllLyricsView::wheelEvent(QWheelEvent *event)
{
    if (m_impl->groups.empty()) {
        QWidget::wheelEvent(event);
        return;
    }
    const QPoint pixelDelta = event->pixelDelta();
    const qreal delta = !pixelDelta.isNull()
        ? pixelDelta.y() : event->angleDelta().y() * 0.55;
    if (!m_impl->autoAlignSuspended)
        m_impl->frozenAnchorBase = m_impl->anchorBase;
    m_impl->manualScroll += delta;
    m_impl->autoAlignSuspended = true;
    m_impl->touchScrolling = false;
    m_impl->interactionEndMs = QDateTime::currentMSecsSinceEpoch();
    m_impl->inertiaVelocity = 0;
    updateLineTargets(false, false);
    update();
    event->accept();
}

int AmllLyricsView::groupIndexAt(const QPointF &position) const
{
    for (int i = 0; i < int(m_impl->groups.size()); ++i) {
        if (m_impl->groups[static_cast<size_t>(i)].screenRect.contains(position))
            return i;
    }
    return -1;
}

void AmllLyricsView::mouseMoveEvent(QMouseEvent *event)
{
    const bool entered = !m_impl->pointerInside;
    m_impl->pointerInside = true;
    const int index = groupIndexAt(event->position());
    if (entered) {
        updateBlurTargets();
        scheduleFrame();
    }
    if (m_impl->hoveredIndex != index) {
        m_impl->hoveredIndex = index;
        setCursor(index >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
        scheduleFrame();
    }
    QWidget::mouseMoveEvent(event);
}

void AmllLyricsView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        const int index = groupIndexAt(event->position());
        if (index >= 0) {
            const qint64 targetMs =
                m_impl->groups[static_cast<size_t>(index)].seekMs;
            m_impl->inertiaVelocity = 0;
            m_impl->touchScrolling = false;
            setPosition(targetMs, true);
            m_impl->waitingForSeek = true;
            emit seekRequested(targetMs);
            event->accept();
            return;
        }
    }
    QWidget::mousePressEvent(event);
}

void AmllLyricsView::leaveEvent(QEvent *event)
{
    m_impl->pointerInside = false;
    m_impl->hoveredIndex = -1;
    unsetCursor();
    updateBlurTargets();
    scheduleFrame();
    QWidget::leaveEvent(event);
}

bool AmllLyricsView::event(QEvent *event)
{
    switch (event->type()) {
    case QEvent::TouchBegin:
    case QEvent::TouchUpdate:
    case QEvent::TouchEnd:
    case QEvent::TouchCancel: {
        auto *touch = static_cast<QTouchEvent *>(event);
        const auto points = touch->points();
        if (event->type() == QEvent::TouchBegin && !points.isEmpty()) {
            m_impl->touchStart = points.first().position();
            m_impl->touchLastY = m_impl->touchStart.y();
            m_impl->touchStartScroll = m_impl->manualScroll;
            m_impl->touchVelocity = 0;
            m_impl->touchLastTimeMs = QDateTime::currentMSecsSinceEpoch();
            m_impl->touchPending = true;
            m_impl->touchScrolling = false;
            m_impl->inertiaVelocity = 0;
            touch->accept();
            return true;
        }
        if (event->type() == QEvent::TouchUpdate && !points.isEmpty()) {
            const QPointF position = points.first().position();
            if (m_impl->touchPending) {
                const QPointF delta = position - m_impl->touchStart;
                if (qAbs(delta.y()) <= 10.0 && qAbs(delta.x()) <= 10.0) {
                    touch->accept();
                    return true;
                }
                m_impl->touchPending = false;
                m_impl->touchScrolling = true;
                m_impl->touchStartScroll = m_impl->manualScroll;
                m_impl->touchLastY = position.y();
                m_impl->touchLastTimeMs = QDateTime::currentMSecsSinceEpoch();
                setAutoAlignSuspended(true, true);
                updateLineTargets(false, false);
            }
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            const qreal dt = qMax<qreal>(
                1.0, now - m_impl->touchLastTimeMs) / 1000.0;
            m_impl->manualScroll =
                m_impl->touchStartScroll + (position.y() - m_impl->touchStart.y());
            const qreal velocity =
                (position.y() - m_impl->touchLastY) / dt;
            m_impl->touchVelocity += (velocity - m_impl->touchVelocity)
                * (1.0 - std::exp(-dt / 0.026));
            m_impl->touchLastY = position.y();
            m_impl->touchLastTimeMs = now;
            m_impl->interactionEndMs = now;
            updateLineTargets(false, false);
            update();
            touch->accept();
            return true;
        }
        if (event->type() == QEvent::TouchEnd
            || event->type() == QEvent::TouchCancel) {
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (event->type() == QEvent::TouchEnd && m_impl->touchScrolling
                && now - m_impl->touchLastTimeMs <= 90) {
                m_impl->inertiaVelocity = std::clamp<qreal>(
                    m_impl->touchVelocity, -2200.0, 2200.0);
                if (qAbs(m_impl->inertiaVelocity) < 20.0)
                    m_impl->inertiaVelocity = 0;
            } else {
                m_impl->inertiaVelocity = 0;
            }
            m_impl->touchPending = false;
            m_impl->touchScrolling = false;
            m_impl->interactionEndMs = now;
            updateLineTargets(false, false);
            touch->accept();
            return true;
        }
        break;
    }
    default:
        break;
    }
    return QWidget::event(event);
}
