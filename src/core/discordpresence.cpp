/**
 * @file discordpresence.cpp
 * @brief Discord Rich Presence（本地 IPC）实现
 */

#include "discordpresence.h"

#include "core/covercache.h"
#include "theme/theme.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QUuid>
#include <QtEndian>

#if defined(Q_OS_LINUX)
#include <unistd.h>
#endif
#if defined(Q_OS_UNIX)
#include <sys/stat.h>
#endif

namespace {

constexpr int kMaxPresenceTextUnits = 128;
constexpr int kMinPresenceTextUnits = 2;
constexpr int kMaxPresenceImageUrlBytes = 256;
constexpr int kMaxIpcFrameBytes = 1024 * 1024;
constexpr qint64 kSeekDriftThresholdMs = 3000;

const QString kDiscordOpenSongText = QStringLiteral("查看音乐/Visit Music");
const QString kDiscordJoinTogetherText = QStringLiteral("加入一起听/Join Together");
const QString kDiscordPausedText = QStringLiteral("已暂停/Paused");
const QString kDiscordLocalText = QStringLiteral("本地/Local");
const QString kDiscordUnknownArtistText = QStringLiteral("未知艺术家/Unknown Artist");

QString sanitizePresenceText(const QString &raw)
{
    QString result;
    result.reserve(raw.size());
    bool pendingSpace = false;

    const QList<uint> codePoints = raw.toUcs4();
    for (uint cp : codePoints) {
        if (cp == 0x200Bu || cp == 0x2060u || cp == 0xFEFFu
            || (cp >= 0x202Au && cp <= 0x202Eu)
            || (cp >= 0x2066u && cp <= 0x2069u)) {
            continue;
        }
        if (QChar::isSpace(cp)) {
            pendingSpace = !result.isEmpty();
            continue;
        }
        if (QChar::category(cp) == QChar::Other_Control)
            continue;
        if (pendingSpace) {
            result.append(QLatin1Char(' '));
            pendingSpace = false;
        }
        const char32_t cp32 = static_cast<char32_t>(cp);
        result.append(QString::fromUcs4(&cp32, 1));
    }
    return result;
}

QString fitPresenceText(const QString &raw, int minUnits = kMinPresenceTextUnits,
                        int maxUnits = kMaxPresenceTextUnits)
{
    QString text = sanitizePresenceText(raw);
    if (text.isEmpty())
        return {};

    // Discord 按 UTF-16 码元计数校验 2~128 的长度上限。
    if (text.size() > maxUnits) {
        int cut = maxUnits - 1;
        if (cut > 0 && text.at(cut - 1).isHighSurrogate())
            --cut;
        text = text.left(cut) + QChar(0x2026);
    }
    while (text.size() < minUnits)
        text.append(QLatin1Char(' '));
    return text;
}

bool looksLikeCredentialBearingQuery(const QUrl &url)
{
    if (!url.hasQuery())
        return false;

    static const QStringList exactNames = {
        QStringLiteral("t"), QStringLiteral("s"),
        QStringLiteral("u"), QStringLiteral("p"),
    };
    static const QStringList fragments = {
        QStringLiteral("token"), QStringLiteral("secret"), QStringLiteral("passwd"),
        QStringLiteral("password"), QStringLiteral("pwd"), QStringLiteral("apikey"),
        QStringLiteral("api_key"), QStringLiteral("key"), QStringLiteral("signature"),
        QStringLiteral("sig"), QStringLiteral("auth"), QStringLiteral("cred"),
        QStringLiteral("session"), QStringLiteral("sid"), QStringLiteral("cert"),
        QStringLiteral("nonce"), QStringLiteral("jwt"),
    };

    const QUrlQuery query(url);
    const auto items = query.queryItems(QUrl::PrettyDecoded);
    for (const auto &item : items) {
        const QString name = item.first.toLower();
        if (exactNames.contains(name))
            return true;
        for (const QString &fragment : fragments) {
            if (name.contains(fragment))
                return true;
        }
    }
    return false;
}

bool isPublicHttpsUrl(const QUrl &url)
{
    if (!url.isValid()
        || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0
        || url.host().isEmpty() || !url.userInfo().isEmpty()) {
        return false;
    }

    QString host = url.host().toLower();
    if (host == QStringLiteral("localhost")
        || host.endsWith(QStringLiteral(".localhost"))
        || host.endsWith(QStringLiteral(".local"))
        || host.endsWith(QStringLiteral(".internal"))) {
        return false;
    }

    QString addressText = host;
    if (addressText.startsWith(QLatin1Char('[')) && addressText.endsWith(QLatin1Char(']')))
        addressText = addressText.mid(1, addressText.size() - 2);
    const QHostAddress address(addressText);
    if (address.isNull())
        return true;

    bool ipv4Ok = false;
    const quint32 ipv4 = address.toIPv4Address(&ipv4Ok);
    if (ipv4Ok) {
        const quint8 first = static_cast<quint8>(ipv4 >> 24);
        const quint8 second = static_cast<quint8>(ipv4 >> 16);
        if (first == 0 || first == 10 || first == 127
            || (first == 100 && second >= 64 && second <= 127)
            || (first == 169 && second == 254)
            || (first == 172 && second >= 16 && second <= 31)
            || (first == 192 && second == 168)
            || first >= 224) {
            return false;
        }
        return true;
    }
    return !(address == QHostAddress::Any
             || address == QHostAddress::AnyIPv4
             || address == QHostAddress::AnyIPv6
             || address.isLoopback() || address.isLinkLocal()
             || address.isSiteLocal() || address.isUniqueLocalUnicast()
             || address.isMulticast() || address.isBroadcast());
}

QString fetchableCoverUrl(const QString &rawUrl)
{
    const QString resolved = CoverCache::resolveCoverUrl(rawUrl);
    if (resolved.isEmpty())
        return {};

    const QUrl url(resolved, QUrl::StrictMode);
    if (!isPublicHttpsUrl(url))
        return {};
    if (url.toEncoded().size() > kMaxPresenceImageUrlBytes)
        return {};
    if (looksLikeCredentialBearingQuery(url))
        return {};

    // 封面地址会直接展示给 Discord 好友，去掉不会发送给服务器的片段。
    QUrl safeUrl = url;
    safeUrl.setFragment({});
    return safeUrl.toString(QUrl::FullyEncoded);
}

QString publicSiteBase(const QString &rawBase)
{
    const QUrl url(rawBase.trimmed(), QUrl::StrictMode);
    if (!isPublicHttpsUrl(url) || url.hasQuery() || url.hasFragment())
        return {};
    QString base = url.toString(QUrl::FullyEncoded);
    while (base.endsWith(QLatin1Char('/')))
        base.chop(1);
    return base;
}

#if defined(Q_OS_UNIX)
bool isSocketPath(const QString &path)
{
    struct stat st {};
    return ::stat(QFile::encodeName(path).constData(), &st) == 0 && S_ISSOCK(st.st_mode);
}
#endif

} // namespace

DiscordPresence &DiscordPresence::instance()
{
    static DiscordPresence presence;
    return presence;
}

DiscordPresence::DiscordPresence(QObject *parent)
    : DiscordPresence(Options(), parent)
{
}

DiscordPresence::DiscordPresence(const Options &options, QObject *parent)
    : QObject(parent)
    , m_options(options)
    , m_socket(new QLocalSocket(this))
    , m_retryTimer(new QTimer(this))
    , m_throttleTimer(new QTimer(this))
    , m_handshakeTimer(new QTimer(this))
{
    m_options.reconnectIntervalMs = qMax(10, m_options.reconnectIntervalMs);
    m_options.minimumUpdateIntervalMs = qMax(0, m_options.minimumUpdateIntervalMs);
    m_options.handshakeTimeoutMs = qMax(100, m_options.handshakeTimeoutMs);

    static const QRegularExpression appIdPattern(QStringLiteral("^\\d{15,20}$"));
    const bool hasValidAppId = appIdPattern.match(m_options.applicationId).hasMatch();
    if (!hasValidAppId)
        qWarning() << "[Discord] Application ID 无效，已停用 Discord 状态显示";

    m_retryTimer->setSingleShot(true);
    m_throttleTimer->setSingleShot(true);
    m_handshakeTimer->setSingleShot(true);
    m_clock.start();

    connect(m_socket, &QLocalSocket::connected,
            this, &DiscordPresence::onSocketConnected);
    connect(m_socket, &QLocalSocket::disconnected,
            this, &DiscordPresence::onSocketDisconnected);
    connect(m_socket, &QLocalSocket::readyRead,
            this, &DiscordPresence::onSocketReadyRead);
    connect(m_socket, &QLocalSocket::errorOccurred,
            this, [this](QLocalSocket::LocalSocketError) { onSocketError(); });
    connect(m_retryTimer, &QTimer::timeout,
            this, &DiscordPresence::onRetryTimeout);
    connect(m_throttleTimer, &QTimer::timeout,
            this, &DiscordPresence::onThrottleTimeout);
    connect(m_handshakeTimer, &QTimer::timeout,
            this, &DiscordPresence::onHandshakeTimeout);

    if (qApp) {
        connect(qApp, &QCoreApplication::aboutToQuit,
                this, &DiscordPresence::shutdown, Qt::DirectConnection);
    }
    if (hasValidAppId)
        QTimer::singleShot(0, this, &DiscordPresence::tryNextIpcPath);
}

DiscordPresence::~DiscordPresence()
{
    shutdown();
}

void DiscordPresence::shutdown()
{
    if (m_shuttingDown)
        return;
    m_shuttingDown = true;

    if (m_retryTimer)
        m_retryTimer->stop();
    if (m_throttleTimer)
        m_throttleTimer->stop();
    if (m_handshakeTimer)
        m_handshakeTimer->stop();

    if (m_ready)
        closeIpcGracefully();
    markDisconnected(true);
}

void DiscordPresence::updatePlayback(const MusicInfo &music, PlayerEngine::PlaybackState state,
                                     qint64 positionMs, qint64 durationMs)
{
    updatePlayback(music, state, positionMs, durationMs, TogetherInfo());
}

void DiscordPresence::updatePlayback(const MusicInfo &music, PlayerEngine::PlaybackState state,
                                     qint64 positionMs, qint64 durationMs,
                                     const TogetherInfo &together)
{
    m_music = music;
    m_playbackState = state;
    m_positionMs = qMax<qint64>(0, positionMs);
    m_durationMs = qMax<qint64>(0, durationMs);
    m_together = together;

    if (m_shuttingDown || !m_ready)
        return;
    syncActivity(false);
}

void DiscordPresence::onPositionMsChanged(qint64 positionMs)
{
    m_positionMs = qMax<qint64>(0, positionMs);
    if (m_shuttingDown || !m_ready)
        return;
    if (m_playbackState != PlayerEngine::Playing
        || !m_hasLastSent || !m_lastSentWasActive) {
        return;
    }

    const qint64 now = m_clock.elapsed();
    const qint64 expectedPosition = m_lastSentPositionMs + (now - m_lastSentAtMonoMs);
    if (qAbs(m_positionMs - expectedPosition) > kSeekDriftThresholdMs)
        syncActivity(true);
}

QString DiscordPresence::semanticKey() const
{
    if (m_playbackState == PlayerEngine::Stopped)
        return QStringLiteral("clear");
    if (buildActivity(m_music, m_playbackState, 0, m_durationMs, 0, m_together).isEmpty())
        return QStringLiteral("clear");

    const QStringList parts = {
        QString::number(static_cast<int>(m_playbackState)),
        musicKeyOf(m_music),
        m_music.title,
        m_music.artist,
        m_music.album,
        m_music.coverUrl,
        QString::number(m_durationMs / 1000),
        m_together.partyId,
        m_together.roomUrl,
        QString::number(m_together.memberCount),
        QString::number(m_together.maxMembers),
    };
    return parts.join(QChar(0x1F));
}

void DiscordPresence::syncActivity(bool forceTimestampRefresh)
{
    if (m_shuttingDown || !m_ready)
        return;

    const QString key = semanticKey();
    const bool wantActive = key != QStringLiteral("clear");
    if (m_hasLastSent && m_lastSentWasActive == wantActive
        && (!wantActive
            || (!forceTimestampRefresh && m_lastSentSemanticKey == key))) {
        return;
    }

    const qint64 now = m_clock.elapsed();
    if (m_hasLastSent && m_options.minimumUpdateIntervalMs > 0
        && now - m_lastSendMonoMs < m_options.minimumUpdateIntervalMs) {
        m_pendingSync = true;
        const int remaining = static_cast<int>(
            m_options.minimumUpdateIntervalMs - (now - m_lastSendMonoMs));
        if (!m_throttleTimer->isActive() || m_throttleTimer->remainingTime() > remaining)
            m_throttleTimer->start(qMax(1, remaining));
        return;
    }
    sendActivityNow();
}

void DiscordPresence::sendActivityNow()
{
    if (m_shuttingDown || !m_ready || !m_socket
        || m_socket->state() != QLocalSocket::ConnectedState) {
        return;
    }

    const QJsonObject activity =
        buildActivity(m_music, m_playbackState, m_positionMs, m_durationMs, -1, m_together);
    const QJsonValue activityValue =
        activity.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(activity);
    if (activityValue.isNull() && m_hasLastSent && !m_lastSentWasActive) {
        m_pendingSync = false;
        return;
    }

    sendSetActivity(activityValue);

    m_hasLastSent = true;
    m_lastSentWasActive = !activityValue.isNull();
    m_lastSentSemanticKey = m_lastSentWasActive ? semanticKey() : QStringLiteral("clear");
    m_lastSendMonoMs = m_clock.elapsed();
    m_lastSentPositionMs = m_positionMs;
    m_lastSentAtMonoMs = m_lastSendMonoMs;
    m_pendingSync = false;
}

void DiscordPresence::sendSetActivity(const QJsonValue &activity)
{
    QJsonObject args;
    args.insert(QStringLiteral("pid"),
                static_cast<qint64>(QCoreApplication::applicationPid()));
    args.insert(QStringLiteral("activity"), activity);

    QJsonObject payload;
    payload.insert(QStringLiteral("cmd"), QStringLiteral("SET_ACTIVITY"));
    payload.insert(QStringLiteral("args"), args);
    payload.insert(QStringLiteral("nonce"),
                   QUuid::createUuid().toString(QUuid::WithoutBraces));
    sendJsonFrame(1, payload);
}

void DiscordPresence::closeIpcGracefully()
{
    if (!m_socket || m_socket->state() != QLocalSocket::ConnectedState)
        return;

    sendSetActivity(QJsonValue(QJsonValue::Null));
    QJsonObject close;
    close.insert(QStringLiteral("v"), 1);
    close.insert(QStringLiteral("client_id"), m_options.applicationId);
    sendJsonFrame(2, close);

    const QSignalBlocker blocker(m_socket);
    m_socket->flush();
    m_socket->waitForBytesWritten(200);
    m_socket->disconnectFromServer();
    if (m_socket->state() != QLocalSocket::UnconnectedState)
        m_socket->waitForDisconnected(200);
    if (m_socket->state() != QLocalSocket::UnconnectedState)
        m_socket->abort();
}

QJsonObject DiscordPresence::buildActivity(const MusicInfo &music,
                                           PlayerEngine::PlaybackState state,
                                           qint64 positionMs, qint64 durationMs,
                                           qint64 nowMs)
{
    return buildActivity(music, state, positionMs, durationMs, nowMs, TogetherInfo());
}

QJsonObject DiscordPresence::buildActivity(const MusicInfo &music,
                                           PlayerEngine::PlaybackState state,
                                           qint64 positionMs, qint64 durationMs,
                                           qint64 nowMs, const TogetherInfo &together)
{
    if (state != PlayerEngine::Playing && state != PlayerEngine::Paused)
        return {};

    const bool hasTogether = !together.partyId.trimmed().isEmpty()
        || !together.roomUrl.trimmed().isEmpty()
        || together.memberCount > 0;
    const int togetherMaxMembers = hasTogether
        ? (together.maxMembers > 0 ? together.maxMembers : 10)
        : 0;
    const int togetherMemberCount = hasTogether
        ? qBound(1, together.memberCount > 0 ? together.memberCount : 1,
                 togetherMaxMembers)
        : 0;

    QString titleSource = music.title;
    if (sanitizePresenceText(titleSource).isEmpty() && music.isLocalFile())
        titleSource = QFileInfo(music.localPath).completeBaseName();

    QString details = fitPresenceText(titleSource);
    QString artist = fitPresenceText(music.artist);
    QString album = fitPresenceText(music.album);
    if (details.isEmpty())
        details = artist;

    QString stateLine;
    if (!artist.isEmpty() && artist != details)
        stateLine = artist;
    else if (!album.isEmpty() && album != details)
        stateLine = album;
    if (stateLine.isEmpty()) {
        const QString fallback =
            music.isLocalFile() ? kDiscordLocalText : kDiscordUnknownArtistText;
        stateLine = fitPresenceText(fallback);
    }
    const QString baseStateLine = stateLine;

    // Listening 类型不会渲染 party.size，把队伍人数同步写进第二行以便好友直接看到。
    QStringList stateSuffixes;
    if (hasTogether) {
        stateSuffixes << QStringLiteral("%1/%2")
                             .arg(togetherMemberCount)
                             .arg(togetherMaxMembers);
    }
    if (state == PlayerEngine::Paused)
        stateSuffixes << kDiscordPausedText;
    if (!stateSuffixes.isEmpty()) {
        const QString suffix =
            QStringLiteral(" · ") + stateSuffixes.join(QStringLiteral(" · "));
        const int maxBaseUnits = kMaxPresenceTextUnits - suffix.size();
        if (!stateLine.isEmpty() && maxBaseUnits >= 2)
            stateLine = fitPresenceText(stateLine, 1, maxBaseUnits) + suffix;
        else
            stateLine = fitPresenceText(stateSuffixes.join(QStringLiteral(" · ")),
                                        1, kMaxPresenceTextUnits);
    }
    if (details.isEmpty())
        return {};

    QJsonObject activity;
    activity.insert(QStringLiteral("type"), 2); // Listening
    activity.insert(QStringLiteral("status_display_type"), 2); // 成员列表显示歌曲名
    activity.insert(QStringLiteral("details"), details);
    if (!stateLine.isEmpty() && stateLine != details)
        activity.insert(QStringLiteral("state"), stateLine);

    if (state == PlayerEngine::Playing) {
        const qint64 pos = qMax<qint64>(0, positionMs);
        const qint64 dur = qMax<qint64>(0, durationMs);
        const qint64 clampedPos = dur > 0 ? qMin(pos, dur) : pos;
        const qint64 nowSec =
            (nowMs >= 0 ? nowMs : QDateTime::currentMSecsSinceEpoch()) / 1000;
        const qint64 startSec = qMax<qint64>(0, nowSec - clampedPos / 1000);
        QJsonObject timestamps;
        timestamps.insert(QStringLiteral("start"), static_cast<double>(startSec));
        if (dur > clampedPos) {
            const qint64 endSec = nowSec + (dur - clampedPos) / 1000;
            if (endSec > startSec)
                timestamps.insert(QStringLiteral("end"), static_cast<double>(endSec));
        }
        activity.insert(QStringLiteral("timestamps"), timestamps);
    } else if (state == PlayerEngine::Paused) {
        // Discord 会在省略 timestamps 时沿用上一帧的计时；显式发送空对象才会清除进度。
        activity.insert(QStringLiteral("timestamps"), QJsonObject());
    }

    if (hasTogether) {
        QString partyId = together.partyId.trimmed();
        if (partyId.isEmpty())
            partyId = together.roomUrl.trimmed();
        if (partyId.size() > 128)
            partyId.truncate(128);
        if (!partyId.isEmpty()) {
            QJsonObject party;
            party.insert(QStringLiteral("id"), partyId);
            QJsonArray size;
            size.append(togetherMemberCount);
            size.append(togetherMaxMembers);
            party.insert(QStringLiteral("size"), size);
            activity.insert(QStringLiteral("party"), party);
        }
    }

    const QString sourceBase = publicSiteBase(Theme::apiBase());
    const QString songUrl = (!music.isLocalFile() && music.id > 0 && !sourceBase.isEmpty())
        ? sourceBase + QStringLiteral("/detail/") + QString::number(music.id)
        : QString();
    const auto isLinkableUrl = [](const QString &url) {
        return !url.isEmpty() && url.toUtf8().size() <= 512;
    };

    if (isLinkableUrl(songUrl)) {
        activity.insert(QStringLiteral("details_url"), songUrl);
        if (!stateLine.isEmpty() && stateLine != details)
            activity.insert(QStringLiteral("state_url"), songUrl);
    }

    const QString coverUrl = fetchableCoverUrl(music.coverUrl);
    if (!coverUrl.isEmpty()) {
        QJsonObject assets;
        assets.insert(QStringLiteral("large_image"), coverUrl);
        if (!album.isEmpty() && album != details && album != baseStateLine)
            assets.insert(QStringLiteral("large_text"), album);
        if (isLinkableUrl(songUrl))
            assets.insert(QStringLiteral("large_url"), songUrl);
        activity.insert(QStringLiteral("assets"), assets);
    }

    QJsonArray buttons;
    const auto addButton = [&buttons](const QString &label, const QString &url) {
        if (buttons.size() >= 2 || label.isEmpty() || url.isEmpty())
            return;
        if (label.size() > 32 || url.toUtf8().size() > 512)
            return;
        QJsonObject button;
        button.insert(QStringLiteral("label"), label);
        button.insert(QStringLiteral("url"), url);
        buttons.append(button);
    };

    if (hasTogether) {
        const QString joinUrl = publicSiteBase(together.roomUrl);
        if (!joinUrl.isEmpty()) {
            addButton(fitPresenceText(kDiscordJoinTogetherText, 1, 32), joinUrl);
        }
    }
    if (!songUrl.isEmpty()) {
        addButton(fitPresenceText(kDiscordOpenSongText, 1, 32),
                  songUrl);
    }
    if (!buttons.isEmpty())
        activity.insert(QStringLiteral("buttons"), buttons);

    activity.insert(QStringLiteral("instance"), false);
    return activity;
}

QByteArray DiscordPresence::encodeFrame(quint32 opcode, const QByteArray &payload)
{
    QByteArray frame;
    frame.resize(8);
    qToLittleEndian<quint32>(opcode, reinterpret_cast<uchar *>(frame.data()));
    qToLittleEndian<quint32>(static_cast<quint32>(payload.size()),
                             reinterpret_cast<uchar *>(frame.data()) + 4);
    frame.append(payload);
    return frame;
}

QStringList DiscordPresence::platformIpcPaths()
{
    QStringList paths;
#if defined(Q_OS_WIN)
    for (int i = 0; i < 10; ++i)
        paths << QStringLiteral("\\\\.\\pipe\\discord-ipc-%1").arg(i);
#elif defined(Q_OS_UNIX)
    QStringList roots;
    const auto addRoot = [&roots](const QString &dir) {
        const QString trimmed = dir.trimmed();
        if (trimmed.isEmpty())
            return;
        const QString clean = QDir::cleanPath(trimmed);
        if (!clean.isEmpty() && !roots.contains(clean))
            roots << clean;
    };

    addRoot(qEnvironmentVariable("XDG_RUNTIME_DIR"));
#if defined(Q_OS_LINUX)
    addRoot(QStringLiteral("/run/user/%1").arg(::getuid()));
#endif
    addRoot(qEnvironmentVariable("TMPDIR"));
    addRoot(qEnvironmentVariable("TMP"));
    addRoot(qEnvironmentVariable("TEMP"));
    addRoot(QDir::tempPath());
    addRoot(QStringLiteral("/tmp"));

    // 普通安装、Snap 与 Flatpak 版本的 Discord 使用不同的运行目录。
    const QStringList variants = {
        QStringLiteral("."),
        QStringLiteral("snap.discord"),
        QStringLiteral("app/com.discordapp.Discord"),
        QStringLiteral("app/com.discordapp.DiscordCanary"),
        QStringLiteral("app/com.discordapp.DiscordPTB"),
    };
    for (const QString &root : roots) {
        for (const QString &variant : variants) {
            const QString dir = variant == QStringLiteral(".")
                ? root
                : QDir(root).filePath(variant);
            if (!QFileInfo(dir).isDir())
                continue;
            for (int i = 0; i < 10; ++i) {
                const QString path =
                    QDir(dir).filePath(QStringLiteral("discord-ipc-%1").arg(i));
                if (!isSocketPath(path) || paths.contains(path))
                    continue;
                paths << path;
            }
        }
    }
#endif
    return paths;
}

void DiscordPresence::tryNextIpcPath()
{
    if (m_shuttingDown || m_ready || m_connecting || !m_socket)
        return;
    if (m_socket->state() != QLocalSocket::UnconnectedState)
        return;

    if (m_nextPathIndex <= 0)
        m_ipcPaths = m_options.ipcPaths.isEmpty()
            ? platformIpcPaths()
            : m_options.ipcPaths;

    while (m_nextPathIndex < m_ipcPaths.size()) {
        const QString path = m_ipcPaths.at(m_nextPathIndex++);
        if (path.isEmpty())
            continue;
        m_connecting = true;
        m_readBuffer.clear();
        m_socket->connectToServer(path, QIODevice::ReadWrite);
        if (!m_connecting)
            return;
        if (m_socket->state() == QLocalSocket::UnconnectedState) {
            m_connecting = false;
            continue;
        }
        return;
    }

    m_nextPathIndex = 0;
    m_ipcPaths.clear();
    scheduleReconnect();
}

void DiscordPresence::scheduleReconnect()
{
    if (m_shuttingDown || m_ready || m_connecting)
        return;
    if (m_retryTimer && !m_retryTimer->isActive())
        m_retryTimer->start(m_options.reconnectIntervalMs);
}

void DiscordPresence::onRetryTimeout()
{
    if (m_shuttingDown || m_ready || m_connecting)
        return;
    m_nextPathIndex = 0;
    m_ipcPaths.clear();
    tryNextIpcPath();
}

void DiscordPresence::onSocketConnected()
{
    m_connecting = false;
    m_readBuffer.clear();
    if (m_retryTimer)
        m_retryTimer->stop();
    m_handshakeTimer->start(m_options.handshakeTimeoutMs);
    sendHandshake();
}

void DiscordPresence::sendHandshake()
{
    QJsonObject handshake;
    handshake.insert(QStringLiteral("v"), 1);
    handshake.insert(QStringLiteral("client_id"), m_options.applicationId);
    sendJsonFrame(0, handshake);
}

void DiscordPresence::onSocketDisconnected()
{
    if (m_shuttingDown)
        return;
    if (m_ready)
        qInfo() << "[Discord] 与 Discord 的连接已断开";
    markDisconnected(false);
    scheduleReconnect();
}

void DiscordPresence::onSocketError()
{
    if (m_shuttingDown || !m_socket)
        return;

    if (m_ready || m_socket->state() == QLocalSocket::ConnectedState) {
        qWarning() << "[Discord] IPC 连接异常:" << m_socket->errorString();
        markDisconnected(true);
        scheduleReconnect();
        return;
    }
    if (m_connecting) {
        m_connecting = false;
        {
            const QSignalBlocker blocker(m_socket);
            if (m_socket->state() != QLocalSocket::UnconnectedState)
                m_socket->abort();
        }
        QTimer::singleShot(0, this, &DiscordPresence::tryNextIpcPath);
        return;
    }

    markDisconnected(true);
    scheduleReconnect();
}

void DiscordPresence::onSocketReadyRead()
{
    if (!m_socket)
        return;
    m_readBuffer.append(m_socket->readAll());

    while (m_readBuffer.size() >= 8) {
        const auto *raw = reinterpret_cast<const uchar *>(m_readBuffer.constData());
        const quint32 opcode = qFromLittleEndian<quint32>(raw);
        const quint32 length = qFromLittleEndian<quint32>(raw + 4);
        if (length > static_cast<quint32>(kMaxIpcFrameBytes)) {
            qWarning() << "[Discord] 收到过大的 IPC 帧，断开重连";
            markDisconnected(true);
            scheduleReconnect();
            return;
        }
        if (static_cast<quint32>(m_readBuffer.size()) < 8u + length)
            break;

        const QByteArray payload = m_readBuffer.mid(8, static_cast<int>(length));
        m_readBuffer.remove(0, 8 + static_cast<int>(length));
        handleFrame(opcode, payload);
        if (!m_socket || m_socket->state() != QLocalSocket::ConnectedState)
            return;
    }
}

void DiscordPresence::handleFrame(quint32 opcode, const QByteArray &payload)
{
    if (opcode == 3) { // Ping
        sendRawFrame(4, payload);
        return;
    }
    if (opcode == 2) { // Close
        const QJsonDocument document = QJsonDocument::fromJson(payload);
        const QString message = document.isObject()
            ? document.object().value(QStringLiteral("message")).toString()
            : QString();
        qWarning() << "[Discord] Discord 关闭了 IPC 连接:" << message;
        markDisconnected(true);
        scheduleReconnect();
        return;
    }
    if (opcode != 1)
        return;

    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        qWarning() << "[Discord] 收到无法解析的 IPC 消息";
        return;
    }
    const QJsonObject object = document.object();
    const QString evt = object.value(QStringLiteral("evt")).toString();
    if (evt == QStringLiteral("READY")) {
        handleReady();
        return;
    }
    if (evt == QStringLiteral("ERROR")) {
        const QJsonObject data = object.value(QStringLiteral("data")).toObject();
        qWarning() << "[Discord] Discord 返回错误:"
                   << data.value(QStringLiteral("message")).toString();
        if (!m_ready) {
            markDisconnected(true);
            scheduleReconnect();
        }
    }
}

void DiscordPresence::handleReady()
{
    m_handshakeTimer->stop();
    if (m_ready)
        return;

    m_ready = true;
    m_connecting = false;
    qInfo() << "[Discord] 已连接到 Discord";
    emit connectionChanged(true);

    m_pendingSync = false;
    m_hasLastSent = false;
    m_lastSentWasActive = false;
    m_lastSentSemanticKey.clear();
    if (m_playbackState == PlayerEngine::Playing
        || m_playbackState == PlayerEngine::Paused) {
        syncActivity(true);
    }
}

void DiscordPresence::markDisconnected(bool abortSocket)
{
    const bool wasReady = m_ready;
    m_ready = false;
    m_connecting = false;
    m_readBuffer.clear();
    if (m_handshakeTimer)
        m_handshakeTimer->stop();
    if (m_throttleTimer)
        m_throttleTimer->stop();
    m_pendingSync = false;
    m_hasLastSent = false;
    m_lastSentWasActive = false;
    m_lastSentSemanticKey.clear();

    if (abortSocket && m_socket) {
        const QSignalBlocker blocker(m_socket);
        m_socket->abort();
    }
    if (wasReady)
        emit connectionChanged(false);
}

void DiscordPresence::onThrottleTimeout()
{
    if (m_pendingSync && m_ready)
        sendActivityNow();
}

void DiscordPresence::onHandshakeTimeout()
{
    if (m_ready || m_shuttingDown)
        return;
    qWarning() << "[Discord] 握手超时，稍后重试";
    markDisconnected(true);
    scheduleReconnect();
}

void DiscordPresence::sendRawFrame(quint32 opcode, const QByteArray &payload)
{
    if (!m_socket || m_socket->state() != QLocalSocket::ConnectedState)
        return;
    const QByteArray frame = encodeFrame(opcode, payload);
    const qint64 written = m_socket->write(frame);
    if (written != frame.size())
        qWarning() << "[Discord] 写入 IPC 帧失败";
}

void DiscordPresence::sendJsonFrame(quint32 opcode, const QJsonObject &object)
{
    sendRawFrame(opcode, QJsonDocument(object).toJson(QJsonDocument::Compact));
}
