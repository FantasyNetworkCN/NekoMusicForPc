#include "playerengine.h"
#include "httpmediadevice.h"
#include "core/applog.h"
#include <QDebug>
#include <QElapsedTimer>
#include <QMediaMetaData>
#include <QSettings>
#include <QSignalBlocker>
#include <QUrl>
#include <QTimer>
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
#include <QAudioBuffer>
#include <QAudioBufferOutput>
#endif
#include <cmath>
#include <memory>

namespace {
const auto kVolumeSettingsKey = QStringLiteral("player/volume");
}

PlayerEngine::PlayerEngine(QObject *parent)
    : QObject(parent)
    , m_player(new QMediaPlayer(this))
    , m_audioOutput(new QAudioOutput(this))
{
    const int savedVolume = QSettings().value(kVolumeSettingsKey, 80).toInt();
    m_targetVolume = qBound(0, savedVolume, 100) / 100.0f;
    m_audioOutput->setVolume(m_targetVolume);
    m_volumeSaveTimer = new QTimer(this);
    m_volumeSaveTimer->setSingleShot(true);
    m_volumeSaveTimer->setInterval(250);
    connect(m_volumeSaveTimer, &QTimer::timeout, this, &PlayerEngine::persistVolume);
    m_player->setAudioOutput(m_audioOutput);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    m_audioBufferOutput = new QAudioBufferOutput(this);
    connect(m_audioBufferOutput, &QAudioBufferOutput::audioBufferReceived,
            this, &PlayerEngine::analyzeAudioBuffer);
    m_player->setAudioBufferOutput(m_audioBufferOutput);
#endif

    connectPlayerSignals(m_player);
}

PlayerEngine::~PlayerEngine()
{
    if (m_volumeSaveTimer->isActive())
        persistVolume();
    qInfo().noquote() << QStringLiteral("[Player] 引擎析构，开始停止播放器");
    retireStreamDevice(m_streamDevice);
    retireStreamDevice(m_qualitySwitchDevice);
    if (m_player)
        m_player->stop();
    if (m_qualitySwitchPlayer)
        m_qualitySwitchPlayer->stop();
}

namespace {

bool isHttpUrl(const QUrl &url)
{
    const QString scheme = url.scheme().toLower();
    return scheme == QLatin1String("http") || scheme == QLatin1String("https");
}

} // namespace

void PlayerEngine::attachHttpDevice(QMediaPlayer *player, const QUrl &url, HttpMediaDevice *&slot,
                                    qint64 resumeMs)
{
    auto *device = new HttpMediaDevice(url, this);
    slot = device;
    connect(device, &HttpMediaDevice::fetchError, this, [this, device, gen = m_openGen](const QString &error) {
        if (device == m_qualitySwitchDevice) {
            cancelQualitySwitch();
            qWarning() << "[音质切换] 预缓冲失败" << error;
        } else if (device == m_streamDevice && gen == m_openGen) {
            emit mediaError(error);
        }
    }, Qt::QueuedConnection);

    // 等首包和预缓冲就绪再交给 Qt。切歌、停止或取消切换后丢弃旧回调。
    connect(device, &HttpMediaDevice::bufferReady, player, [this, player, device, url, resumeMs]() {
        if (device->isShutDown() || device->hasFailed()
            || (device != m_streamDevice && device != m_qualitySwitchDevice))
            return;
        QElapsedTimer timer;
        timer.start();
        const bool switching = device == m_qualitySwitchDevice;
        player->setSourceDevice(device, url);
        // 部分后端在 setSourceDevice 内同步触发接管，接管后保留原先的暂停状态。
        if (device->isShutDown() || (switching && device != m_qualitySwitchDevice))
            return;
        if (device == m_streamDevice && m_pauseOnAttach)
            player->pause();
        else
            player->play();
        if (device == m_streamDevice && resumeMs > 0)
            scheduleResumeAfterOpen(resumeMs);
        if (timer.elapsed() >= 200)
            qWarning() << "[播放器] 挂载已缓冲音频耗时" << AppLog::msText(timer.elapsed());
    }, Qt::QueuedConnection);
    device->open(QIODevice::ReadOnly);
    device->start();
}

void PlayerEngine::retireStreamDevice(HttpMediaDevice *device)
{
    if (!device || device->isShutDown())
        return;
    QElapsedTimer timer;
    timer.start();
    // 只停机、不析构：FFmpeg 解复用线程在切源之后仍可能回调 readData()/size()/seek()。
    // 对象是 PlayerEngine 的子对象，会随 m_player（先创建、先析构）之后一起销毁，
    // 那时后端线程已经 join 完毕，不会再出现 use-after-free。
    device->shutdown();
    qInfo().noquote() << QStringLiteral("[Player] 退役音频流设备 耗时%1")
                             .arg(AppLog::msText(timer.elapsed()));
}

QAudioDevice PlayerEngine::outputDevice() const
{
    return m_audioOutput ? m_audioOutput->device() : QAudioDevice();
}

void PlayerEngine::setOutputDevice(const QAudioDevice &device)
{
    if (!m_audioOutput || device.isNull())
        return;
    if (m_audioOutput->device() == device)
        return;
    QElapsedTimer timer;
    timer.start();
    m_audioOutput->setDevice(device);
    emit outputDeviceChanged(device);
    const qint64 cost = timer.elapsed();
    // 播放中换设备会同步停/启 QAudioSink，是已知的可卡顿点，记录下来。
    if (cost >= 200) {
        qWarning().noquote() << QStringLiteral("[Player] 切换音频输出设备阻塞 GUI %1（%2）")
                                    .arg(AppLog::msText(cost), device.description());
    } else {
        qInfo().noquote() << QStringLiteral("[Player] 切换音频输出设备 耗时%1（%2）")
                                 .arg(AppLog::msText(cost), device.description());
    }
}

void PlayerEngine::cancelFade()
{
    if (m_fadeTimer) {
        m_fadeTimer->stop();
        // 不能 delete：cancelFade 可能在 fade 的 timeout 回调链里被调用，
        // 直接析构正在发信号的定时器是未定义行为。
        m_fadeTimer->deleteLater();
        m_fadeTimer = nullptr;
    }
    m_fadingIn = false;
    m_fadingOut = false;
}

void PlayerEngine::play(const QUrl &url)
{
    openMedia(url);
}

void PlayerEngine::playLocalResuming(const QString &localPath, qint64 resumeMs)
{
    openMedia(QUrl::fromLocalFile(localPath), resumeMs);
}

void PlayerEngine::playResuming(const QUrl &url, qint64 resumeMs)
{
    openMedia(url, resumeMs);
}

void PlayerEngine::switchSourceWithoutRestart(const QUrl &url)
{
    if (url.isEmpty() || !m_player)
        return;

    cancelFade();
    cancelQualitySwitch();
    const quint64 generation = ++m_qualitySwitchGen;
    QMediaPlayer *oldPlayer = m_player;
    QAudioOutput *oldOutput = m_audioOutput;
    const bool wasPlaying = oldPlayer->playbackState() == QMediaPlayer::PlayingState;
    const PlaybackState previousState = m_state;

    auto *candidate = new QMediaPlayer(this);
    auto *candidateOutput = new QAudioOutput(this);
    candidateOutput->setDevice(oldOutput->device());
    candidateOutput->setVolume(0.0f);
    candidate->setAudioOutput(candidateOutput);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    oldPlayer->setAudioBufferOutput(nullptr);
    candidate->setAudioBufferOutput(m_audioBufferOutput);
#endif
    m_qualitySwitchPlayer = candidate;
    m_qualitySwitchOutput = candidateOutput;

    auto handedOff = std::make_shared<bool>(false);
    connect(candidate, &QMediaPlayer::mediaStatusChanged, this,
        [this, candidate, candidateOutput, oldPlayer, oldOutput, wasPlaying, previousState, generation, handedOff]
        (QMediaPlayer::MediaStatus status) {
            if (*handedOff || generation != m_qualitySwitchGen
                || (status != QMediaPlayer::LoadedMedia
                    && status != QMediaPlayer::BufferedMedia))
                return;
            *handedOff = true;

            const qint64 handoffPosition = qMax<qint64>(0, oldPlayer->position());
            emit seekStarted();
            candidate->setPosition(handoffPosition);
            if (wasPlaying)
                candidate->play();
            else
                candidate->pause();

            const QSignalBlocker oldPlayerSignals(oldPlayer);
            retireStreamDevice(m_streamDevice);
            oldPlayer->pause();
            oldPlayer->stop();
            oldPlayer->deleteLater();
            oldOutput->deleteLater();

            m_player = candidate;
            m_audioOutput = candidateOutput;
            m_qualitySwitchPlayer = nullptr;
            m_qualitySwitchOutput = nullptr;
            m_streamDevice = m_qualitySwitchDevice;
            m_qualitySwitchDevice = nullptr;
            disconnect(candidate, nullptr, this, nullptr);
            connectPlayerSignals(candidate);
            candidateOutput->setVolume(m_targetVolume);
            candidateOutput->setMuted(m_originalAudioMuted);
            m_state = previousState;
            emit durationChanged(candidate->duration());
            emit positionChanged(handoffPosition);
            emit stateChanged(m_state);
            qDebug() << "[音质切换] 无感接管 position=" << handoffPosition;
        });
    connect(candidate, &QMediaPlayer::errorOccurred, this,
        [this, candidate, candidateOutput, oldPlayer, generation](QMediaPlayer::Error error, const QString &message) {
            Q_UNUSED(error);
            if (generation != m_qualitySwitchGen)
                return;
            qWarning() << "[音质切换] 新音质加载失败:" << message;
            if (m_qualitySwitchPlayer == candidate) {
                m_qualitySwitchPlayer = nullptr;
                m_qualitySwitchOutput = nullptr;
                retireStreamDevice(m_qualitySwitchDevice);
                m_qualitySwitchDevice = nullptr;
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
                candidate->setAudioBufferOutput(nullptr);
                if (m_player == oldPlayer)
                    oldPlayer->setAudioBufferOutput(m_audioBufferOutput);
#endif
                candidate->deleteLater();
                candidateOutput->deleteLater();
            }
        });

    if (isHttpUrl(url))
        attachHttpDevice(candidate, url, m_qualitySwitchDevice);
    else {
        candidate->setSource(url);
        candidate->play();
    }
}

void PlayerEngine::openMedia(const QUrl &url, qint64 resumeMs)
{
    cancelFade();
    cancelQualitySwitch();
    ++m_qualitySwitchGen;
    if (m_audioOutput)
        m_audioOutput->setVolume(m_targetVolume);

    // 丢弃上一轮未完成的断点 seek，避免误跳到新曲目的位置。
    clearPendingResume();

    retireStreamDevice(m_streamDevice);
    m_streamDevice = nullptr;
    m_pauseOnAttach = false;
    ++m_openGen;
    const quint64 gen = m_openGen;
    m_pendingUrl = url;
    m_pendingResumeMs = resumeMs;

    qInfo().noquote() << QStringLiteral("[Player] openMedia state=%1 resume=%2 %3")
                             .arg(static_cast<int>(m_player->playbackState()))
                             .arg(resumeMs)
                             .arg(AppLog::safeUrl(url));

    if (m_player->playbackState() == QMediaPlayer::StoppedState) {
        applyPendingOpen(gen);
        return;
    }

    if (!m_stopForOpenConn) {
        m_stopForOpenConn = connect(m_player, &QMediaPlayer::playbackStateChanged, this,
            [this](QMediaPlayer::PlaybackState state) {
                if (state != QMediaPlayer::StoppedState)
                    return;
                applyPendingOpen(m_openGen);
            });
    }

    // stop() 会同步等待 FFmpeg 解复用线程收工，播放中切歌时这一步也可能阻塞 GUI。
    QElapsedTimer stopTimer;
    stopTimer.start();
    m_player->stop();
    const qint64 stopMs = stopTimer.elapsed();
    if (stopMs >= 200) {
        qWarning().noquote() << QStringLiteral("[Player] QMediaPlayer::stop() 阻塞 GUI 线程 %1")
                                    .arg(AppLog::msText(stopMs));
    }
}

void PlayerEngine::applyPendingOpen(quint64 gen)
{
    if (gen != m_openGen || m_pendingUrl.isEmpty())
        return;

    const QUrl url = m_pendingUrl;
    const qint64 resumeMs = m_pendingResumeMs;
    m_pendingUrl = QUrl();
    m_pendingResumeMs = -1;

    // 先清空再加载，降低 QFFmpeg demuxer 在快速切源时的崩溃概率
    QElapsedTimer timer;
    timer.start();
    m_player->setSource(QUrl());
    const qint64 resetMs = timer.elapsed();

    if (isHttpUrl(url)) {
        attachHttpDevice(m_player, url, m_streamDevice, resumeMs);
        return;
    }
    m_player->setSource(url);
    const qint64 loadMs = timer.elapsed() - resetMs;

    m_player->play();
    const qint64 playMs = timer.elapsed() - resetMs - loadMs;

    // 这三段耗时都发生在 GUI 线程上：切源慢会直接表现为界面无响应。
    qInfo().noquote() << QStringLiteral("[Player] 打开完成 清空%1 加载%2 起播%3（合计%4）")
                             .arg(AppLog::msText(resetMs), AppLog::msText(loadMs),
                                  AppLog::msText(playMs), AppLog::msText(timer.elapsed()));
    if (loadMs >= 300 || resetMs >= 300) {
        qWarning().noquote() << QStringLiteral("[Player] 切源在 GUI 线程耗时偏高（%1），界面可能卡顿")
                                    .arg(AppLog::msText(timer.elapsed()));
    }

    if (resumeMs > 0)
        scheduleResumeAfterOpen(resumeMs);
}

bool PlayerEngine::resumeMediaReady() const
{
    if (m_player->duration() <= 0)
        return false;
    // 注意：isSeekable() 在 LoadingMedia 阶段就可能为 true，但此时 setPosition 会被
    // 后端静默丢弃（实测 FFmpeg/HTTP）。必须等 mediaStatus 至少 LoadedMedia 再 seek。
    const auto st = m_player->mediaStatus();
    return st == QMediaPlayer::LoadedMedia
        || st == QMediaPlayer::StalledMedia
        || st == QMediaPlayer::BufferingMedia
        || st == QMediaPlayer::BufferedMedia;
}

void PlayerEngine::scheduleResumeAfterOpen(qint64 resumeMs)
{
    clearPendingResume();
    if (resumeMs <= 0)
        return;

    // 切源瞬间 duration()/可 seek 状态都没就绪，直接 setPosition 会被后端丢弃，
    // 于是新档从 0 开始。这里保留目标，等媒体就绪后 seek，并持续重试直到命中。
    m_resumeTargetMs = resumeMs;
    qDebug() << "[PlayerEngine] 断点续传等待就绪 target=" << resumeMs;

    m_resumeStatusConn = connect(m_player, &QMediaPlayer::mediaStatusChanged, this,
        [this](QMediaPlayer::MediaStatus) { applyPendingResume(); });
    m_resumeDurationConn = connect(m_player, &QMediaPlayer::durationChanged, this,
        [this](qint64 dur) { if (dur > 0) applyPendingResume(); });
    m_resumeSeekableConn = connect(m_player, &QMediaPlayer::seekableChanged, this,
        [this](bool seekable) { if (seekable) applyPendingResume(); });

    // 成功判定：position 落到目标附近（seek 生效）即结束；否则由上面的信号重试。
    m_resumePositionConn = connect(m_player, &QMediaPlayer::positionChanged, this,
        [this](qint64 pos) {
            if (m_resumeTargetMs <= 0)
                return;
            if (qAbs(pos - m_resumeTargetMs) <= 2000) {
                qDebug() << "[PlayerEngine] 断点续传命中 pos=" << pos
                         << "target=" << m_resumeTargetMs;
                clearPendingResume();
            }
        });

    // 兜底超时，避免 pending 一直挂着。
    if (!m_resumeTimeoutTimer) {
        m_resumeTimeoutTimer = new QTimer(this);
        m_resumeTimeoutTimer->setSingleShot(true);
        m_resumeTimeoutTimer->setInterval(8000);
        connect(m_resumeTimeoutTimer, &QTimer::timeout, this, [this]() {
            qDebug() << "[PlayerEngine] 断点续传超时 target=" << m_resumeTargetMs
                     << "pos=" << m_player->position()
                     << "seekable=" << m_player->isSeekable();
            clearPendingResume();
        });
    }
    m_resumeTimeoutTimer->start();
}

void PlayerEngine::applyPendingResume()
{
    if (m_resumeTargetMs <= 0)
        return;
    if (!resumeMediaReady())
        return;

    const qint64 dur = m_player->duration();
    const qint64 target = qMin(m_resumeTargetMs, qMax(qint64(0), dur - 1));
    qDebug() << "[PlayerEngine] 断点续传 seek ->" << target
             << "dur=" << dur << "seekable=" << m_player->isSeekable();
    // 不清除 pending：若这次 seek 被后端丢弃，后续状态信号会继续重试。
    m_player->setPosition(target);
}

void PlayerEngine::clearPendingResume()
{
    m_resumeTargetMs = -1;
    if (m_resumeTimeoutTimer)
        m_resumeTimeoutTimer->stop();

    if (m_resumeStatusConn) {
        disconnect(m_resumeStatusConn);
        m_resumeStatusConn = QMetaObject::Connection();
    }
    if (m_resumeDurationConn) {
        disconnect(m_resumeDurationConn);
        m_resumeDurationConn = QMetaObject::Connection();
    }
    if (m_resumeSeekableConn) {
        disconnect(m_resumeSeekableConn);
        m_resumeSeekableConn = QMetaObject::Connection();
    }
    if (m_resumePositionConn) {
        disconnect(m_resumePositionConn);
        m_resumePositionConn = QMetaObject::Connection();
    }
}

void PlayerEngine::play()
{
    cancelFade();
    if (m_streamDevice && m_streamDevice->isShutDown()) {
        openMedia(m_streamDevice->url());
        return;
    }
    m_pauseOnAttach = false;
    if (m_streamDevice && !m_player->sourceDevice())
        return;
    if (m_audioOutput)
        m_audioOutput->setVolume(m_targetVolume);
    m_player->play();
}

void PlayerEngine::pause()
{
    cancelFade();
    m_pauseOnAttach = true;
    if (m_streamDevice && !m_player->sourceDevice())
        return;
    m_player->pause();
}

void PlayerEngine::stop()
{
    cancelFade();
    cancelQualitySwitch();
    ++m_qualitySwitchGen;
    ++m_openGen;
    m_pendingUrl = QUrl();
    m_pendingResumeMs = -1;
    clearPendingResume();
    // 先唤醒可能正在等待网络数据的解码线程，避免 stop 同步等到读取超时。
    retireStreamDevice(m_streamDevice);
    m_player->stop();
}

void PlayerEngine::cancelQualitySwitch()
{
    retireStreamDevice(m_qualitySwitchDevice);
    if (m_qualitySwitchPlayer) {
        disconnect(m_qualitySwitchPlayer, nullptr, this, nullptr);
        m_qualitySwitchPlayer->stop();
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        m_qualitySwitchPlayer->setAudioBufferOutput(nullptr);
        if (m_player)
            m_player->setAudioBufferOutput(m_audioBufferOutput);
#endif
        m_qualitySwitchPlayer->deleteLater();
        m_qualitySwitchPlayer = nullptr;
    }
    if (m_qualitySwitchOutput) {
        m_qualitySwitchOutput->deleteLater();
        m_qualitySwitchOutput = nullptr;
    }
    m_qualitySwitchDevice = nullptr;
}

void PlayerEngine::setVolume(float volume)
{
    const float target = qBound(0.0f, volume, 1.0f);
    if (m_targetVolume == target)
        return;
    m_targetVolume = target;
    if (!m_fadingIn && !m_fadingOut)
        m_audioOutput->setVolume(m_targetVolume);
    m_volumeSaveTimer->start();
    emit volumeChanged(m_targetVolume);
}

void PlayerEngine::persistVolume()
{
    QSettings().setValue(kVolumeSettingsKey, qRound(m_targetVolume * 100.0f));
}

void PlayerEngine::setOriginalAudioMuted(bool muted)
{
    m_originalAudioMuted = muted;
    if (m_audioOutput)
        m_audioOutput->setMuted(muted);
}

void PlayerEngine::fadeIn()
{
    if (m_streamDevice && (m_streamDevice->isShutDown() || !m_player->sourceDevice())) {
        play();
        return;
    }
    cancelFade();
    m_fadingIn = true;
    m_audioOutput->setVolume(0.0f);
    m_player->play();

    // 若在 fadeOut 过程中 m_state 已提前为 Paused，而 QMediaPlayer 仍在 Playing，
    // 此时再 play() 可能不会再次触发 playbackStateChanged，导致系统媒体与引擎状态脱节。
    auto syncPlaying = [this]() {
        if (m_player->playbackState() == QMediaPlayer::PlayingState && m_state != Playing) {
            m_state = Playing;
            emit stateChanged(m_state);
        }
    };
    syncPlaying();
    QTimer::singleShot(0, this, syncPlaying);

    m_fadeTimer = new QTimer(this);
    connect(m_fadeTimer, &QTimer::timeout, this, &PlayerEngine::onFadeTick);
    m_fadeTimer->start(20); // ~50 ticks for 1s fade
}

void PlayerEngine::fadeOut()
{
    cancelFade();
    m_fadingOut = true;

    // Immediately update state so UI shows paused
    m_state = Paused;
    emit stateChanged(m_state);

    m_fadeTimer = new QTimer(this);
    connect(m_fadeTimer, &QTimer::timeout, this, &PlayerEngine::onFadeTick);
    m_fadeTimer->start(20);
}

void PlayerEngine::onFadeTick()
{
    if (!m_audioOutput) return;

    const float step = 0.04f;

    if (m_fadingIn) {
        float vol = m_audioOutput->volume() + step;
        if (vol >= m_targetVolume) {
            vol = m_targetVolume;
            m_fadingIn = false;
            m_fadeTimer->stop();
            m_fadeTimer->deleteLater();
            m_fadeTimer = nullptr;
            emit fadeComplete();
        }
        m_audioOutput->setVolume(vol);
    } else if (m_fadingOut) {
        float vol = m_audioOutput->volume() - step;
        if (vol <= 0.0f) {
            vol = 0.0f;
            m_audioOutput->setVolume(vol);
            m_player->pause();
            m_fadingOut = false;
            m_fadeTimer->stop();
            m_fadeTimer->deleteLater();
            m_fadeTimer = nullptr;
            emit fadeComplete();
        } else {
            m_audioOutput->setVolume(vol);
        }
    }
}

PlayerEngine::PlaybackState PlayerEngine::playbackState() const
{
    return m_state;
}

bool PlayerEngine::isActuallyPlaying() const
{
    return m_player->playbackState() == QMediaPlayer::PlayingState;
}

PlayerEngine::PlaybackState PlayerEngine::transportStateForOs() const
{
    const auto ps = m_player->playbackState();
    if (m_fadingOut && ps == QMediaPlayer::PlayingState)
        return Paused;
    switch (ps) {
    case QMediaPlayer::PlayingState:
        return Playing;
    case QMediaPlayer::PausedState:
        return Paused;
    case QMediaPlayer::StoppedState:
    default:
        return Stopped;
    }
}

qint64 PlayerEngine::duration() const
{
    return m_player->duration();
}

qint64 PlayerEngine::position() const
{
    return m_player->position();
}

QUrl PlayerEngine::currentMediaUrl() const
{
    if (m_streamDevice)
        return m_streamDevice->url();
    return m_player ? m_player->source() : QUrl();
}

int PlayerEngine::audioBitRateBps() const
{
    if (!m_player)
        return 0;
    const QVariant v = m_player->metaData().value(QMediaMetaData::AudioBitRate);
    if (!v.isValid())
        return 0;
    bool ok = false;
    const int bps = v.toInt(&ok);
    return ok && bps > 0 ? bps : 0;
}

void PlayerEngine::onPlayerMetaDataChanged()
{
    if (audioBitRateBps() > 0)
        emit audioMetaReady();
}

void PlayerEngine::connectPlayerSignals(QMediaPlayer *player)
{
    connect(player, &QMediaPlayer::playbackStateChanged,
            this, &PlayerEngine::onMediaStateChanged);
    connect(player, &QMediaPlayer::positionChanged,
            this, &PlayerEngine::positionChanged);
    connect(player, &QMediaPlayer::durationChanged,
            this, &PlayerEngine::durationChanged);
    connect(player, &QMediaPlayer::errorOccurred,
            this, [this](QMediaPlayer::Error error, const QString &errorString) {
                Q_UNUSED(error);
                emit mediaError(errorString);
            });
    connect(player, &QMediaPlayer::mediaStatusChanged,
            this, [this](QMediaPlayer::MediaStatus status) {
                // 记录"数据供给中断"：BufferingMedia / StalledMedia 出现时，
                // 用户听到的就是断音。蓝牙链路抖动通常不触发这两个状态，
                // 因此这份日志也用来区分"是数据没来"还是"声卡侧吞不下"。
                if (status == QMediaPlayer::StalledMedia)
                    qWarning().noquote() << QStringLiteral("[Player] 媒体停滞(StalledMedia)：音频数据供给中断");
                else if (status == QMediaPlayer::BufferingMedia)
                    qInfo().noquote() << QStringLiteral("[Player] 缓冲中(BufferingMedia)");
                if (status == QMediaPlayer::EndOfMedia)
                    emit playbackFinished();
            });
    connect(player, &QMediaPlayer::metaDataChanged, this, &PlayerEngine::onPlayerMetaDataChanged);
}

void PlayerEngine::analyzeAudioBuffer(const QAudioBuffer &buffer)
{
    if (buffer.isValid())
        emit decodedAudioBuffer(buffer);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    if (!buffer.isValid())
        return;
    const QAudioFormat format = buffer.format();
    const int sampleRate = format.sampleRate();
    const int channels = format.channelCount();
    const qsizetype frames = buffer.frameCount();
    if (sampleRate <= 0 || channels <= 0 || frames <= 0)
        return;

    const uchar *data = buffer.constData<uchar>();
    if (!data)
        return;
    const int bytesPerSample = format.bytesPerSample();
    if (bytesPerSample <= 0)
        return;

    // 120 Hz 一阶低通，再对滤波结果求 RMS。比逐帧 FFT 便宜，且足以把
    // 鼓点/贝斯包络喂给 AMLL 背景的 lowFreqVolume。
    const qreal alpha = 1.0 - std::exp(
        -2.0 * 3.14159265358979323846 * 120.0 / sampleRate);
    qreal sumSquares = 0;
    for (qsizetype frame = 0; frame < frames; ++frame) {
        qreal mixed = 0;
        const uchar *frameData = data + frame * channels * bytesPerSample;
        for (int channel = 0; channel < channels; ++channel) {
            const uchar *sampleData =
                frameData + channel * bytesPerSample;
            switch (format.sampleFormat()) {
            case QAudioFormat::UInt8:
                mixed += (qreal(*sampleData) - 128.0) / 128.0;
                break;
            case QAudioFormat::Int16:
                mixed += qreal(*reinterpret_cast<const qint16 *>(sampleData))
                    / 32768.0;
                break;
            case QAudioFormat::Int32:
                mixed += qreal(*reinterpret_cast<const qint32 *>(sampleData))
                    / 2147483648.0;
                break;
            case QAudioFormat::Float:
                mixed += qreal(*reinterpret_cast<const float *>(sampleData));
                break;
            default:
                return;
            }
        }
        mixed /= channels;
        m_audioLowPass += alpha * (mixed - m_audioLowPass);
        sumSquares += m_audioLowPass * m_audioLowPass;
    }

    const qreal rms = std::sqrt(sumSquares / frames);
    const qreal target = qBound<qreal>(0.0, rms * 4.0, 1.0);
    m_audioLevel += (target - m_audioLevel) * 0.42;
    emit lowFrequencyLevelChanged(m_audioLevel);
#else
    Q_UNUSED(buffer)
#endif
}

float PlayerEngine::volume() const
{
    return m_targetVolume;
}

void PlayerEngine::setPosition(qint64 position)
{
    if (!m_player) return;
    if (m_seekLimitMs >= 0 && position > m_seekLimitMs) {
        position = m_seekLimitMs;
    }
    if (m_player->position() != position && m_player->isSeekable())
        emit seekStarted();
    m_player->setPosition(position);
}

void PlayerEngine::onMediaStateChanged(QMediaPlayer::PlaybackState state)
{
    // fadeOut 期间 QMediaPlayer 仍为 Playing，避免把已对外声明的 Paused 又改回 m_state
    if (!(m_fadingOut && state == QMediaPlayer::PlayingState)) {
        switch (state) {
        case QMediaPlayer::PlayingState:
            m_state = Playing;
            if (m_currentMusic.id > 0 || m_currentMusic.isLocalFile()) {
                emit musicStarted(m_currentMusic);
            }
            break;
        case QMediaPlayer::PausedState:
            m_state = Paused;
            break;
        case QMediaPlayer::StoppedState:
            m_state = Stopped;
            // 勿在此处 emit playbackFinished：用户 stop() 切歌也会进入 Stopped，
            // 会与「自然播完」竞态，误触发自动下一首。自然结束由 MediaStatus::EndOfMedia 发出。
            break;
        }
        emit stateChanged(m_state);
    }
    emit mediaPlaybackStateChanged();
}

void PlayerEngine::setCurrentMusic(const MusicInfo& music)
{
    m_currentMusic = music;
    emit currentMusicChanged(m_currentMusic);
}
