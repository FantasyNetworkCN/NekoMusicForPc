#pragma once

/**
 * @file discordpresence.h
 * @brief Discord Rich Presence（本地 IPC）集成
 *
 * 通过本机 Discord 桌面客户端的 IPC 管道上报当前播放歌曲，使 Discord
 * 个人资料显示「正在听 NekoMusic」以及歌曲名、歌手、专辑与封面。
 */

#include "core/musicinfo.h"
#include "core/playerengine.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QStringList>

class QLocalSocket;
class QTimer;

class DiscordPresence : public QObject
{
    Q_OBJECT

public:
    struct Options {
        /**
         * Discord 应用 ID；本机 Rich Presence 只需要这一个凭据。
         * 开发者后台的 Public Key 用于 Interactions 验签，不参与本地 IPC。
         */
        QString applicationId = QStringLiteral("1585991253118685266");
        /** 为空时自动探测 Discord 的本地 IPC 路径；主要用于测试或特殊环境。 */
        QStringList ipcPaths;
        int reconnectIntervalMs = 5000;
        int minimumUpdateIntervalMs = 4000;
        int handshakeTimeoutMs = 5000;
    };

    /** 一起听房间上下文：用于 Discord 队伍信息与加入按钮。 */
    struct TogetherInfo {
        QString roomUrl;
        QString partyId;
        int memberCount = 0;
        int maxMembers = 0;
    };

    static DiscordPresence &instance();

    explicit DiscordPresence(QObject *parent = nullptr);
    explicit DiscordPresence(const Options &options, QObject *parent = nullptr);
    ~DiscordPresence() override;

    bool isConnected() const { return m_ready; }

    /** 应用退出前清空活动并关闭 IPC 连接。 */
    void shutdown();

    /**
     * 更新当前播放状态。Playing / Paused 展示活动，Stopped 清空。
     * positionMs / durationMs 单位均为毫秒。
     */
    void updatePlayback(const MusicInfo &music, PlayerEngine::PlaybackState state,
                        qint64 positionMs, qint64 durationMs);
    void updatePlayback(const MusicInfo &music, PlayerEngine::PlaybackState state,
                        qint64 positionMs, qint64 durationMs,
                        const TogetherInfo &together);

    /** 播放进度变化；仅在检测到跳转偏差时刷新时间戳，避免频繁发送。 */
    void onPositionMsChanged(qint64 positionMs);

    /** 构造 Discord activity 对象；无需展示时返回空对象。 */
    static QJsonObject buildActivity(const MusicInfo &music, PlayerEngine::PlaybackState state,
                                     qint64 positionMs, qint64 durationMs, qint64 nowMs = -1);
    static QJsonObject buildActivity(const MusicInfo &music, PlayerEngine::PlaybackState state,
                                     qint64 positionMs, qint64 durationMs, qint64 nowMs,
                                     const TogetherInfo &together);

    /** 编码 Discord IPC 帧：小端 opcode + 小端长度 + JSON 负载。 */
    static QByteArray encodeFrame(quint32 opcode, const QByteArray &payload);

signals:
    void connectionChanged(bool connected);

private slots:
    void onSocketConnected();
    void onSocketDisconnected();
    void onSocketReadyRead();
    void onSocketError();
    void onRetryTimeout();
    void onThrottleTimeout();
    void onHandshakeTimeout();

private:
    void tryNextIpcPath();
    void scheduleReconnect();
    void sendHandshake();
    void sendRawFrame(quint32 opcode, const QByteArray &payload);
    void sendJsonFrame(quint32 opcode, const QJsonObject &object);
    void sendSetActivity(const QJsonValue &activity);
    void closeIpcGracefully();
    void handleFrame(quint32 opcode, const QByteArray &payload);
    void handleReady();
    void markDisconnected(bool abortSocket);
    void syncActivity(bool forceTimestampRefresh = false);
    void sendActivityNow();
    QString semanticKey() const;
    static QStringList platformIpcPaths();

    Options m_options;
    QLocalSocket *m_socket = nullptr;
    QTimer *m_retryTimer = nullptr;
    QTimer *m_throttleTimer = nullptr;
    QTimer *m_handshakeTimer = nullptr;
    QElapsedTimer m_clock;

    QByteArray m_readBuffer;
    QStringList m_ipcPaths;
    int m_nextPathIndex = 0;
    bool m_connecting = false;
    bool m_ready = false;
    bool m_shuttingDown = false;

    MusicInfo m_music;
    PlayerEngine::PlaybackState m_playbackState = PlayerEngine::Stopped;
    qint64 m_positionMs = 0;
    qint64 m_durationMs = 0;
    TogetherInfo m_together;

    bool m_pendingSync = false;
    bool m_hasLastSent = false;
    bool m_lastSentWasActive = false;
    QString m_lastSentSemanticKey;
    qint64 m_lastSendMonoMs = 0;
    qint64 m_lastSentPositionMs = 0;
    qint64 m_lastSentAtMonoMs = 0;
};
