#include "core/discordpresence.h"
#include "theme/theme.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <functional>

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

static bool waitFor(const std::function<bool()> &predicate, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QTest::qSleep(5);
    }
    return predicate();
}

namespace {

constexpr auto kTestAppId = "123456789012345678";

struct ReceivedFrame {
    quint32 opcode = 0;
    QByteArray payload;
    QJsonObject json;
};

class FakeDiscordServer
{
public:
    explicit FakeDiscordServer(QString expectedClientId)
        : m_expectedClientId(std::move(expectedClientId))
    {
    }

    bool listen(const QString &serverName)
    {
        QObject::connect(&m_server, &QLocalServer::newConnection, &m_server, [this]() {
            auto *socket = m_server.nextPendingConnection();
            m_client = socket;
            m_buffer.clear();
            QObject::connect(socket, &QLocalSocket::readyRead, socket, [this, socket]() {
                if (socket != m_client)
                    return;
                m_buffer.append(socket->readAll());
                parseFrames(socket);
            });
            QObject::connect(socket, &QLocalSocket::disconnected, socket, [this, socket]() {
                if (m_client == socket)
                    m_client = nullptr;
                socket->deleteLater();
            });
        });
        return m_server.listen(serverName);
    }

    void dropClient()
    {
        if (m_client)
            m_client->abort();
    }

    bool handshakeValid() const { return m_handshakeValid; }
    int handshakes() const { return m_handshakes; }
    int closeFrames() const { return m_closeFrames; }

    QList<QJsonObject> setActivities() const
    {
        QList<QJsonObject> result;
        for (const ReceivedFrame &frame : m_frames) {
            if (frame.opcode == 1
                && frame.json.value(QStringLiteral("cmd")).toString()
                    == QStringLiteral("SET_ACTIVITY")) {
                result << frame.json;
            }
        }
        return result;
    }

private:
    void parseFrames(QLocalSocket *socket)
    {
        while (m_buffer.size() >= 8) {
            const auto *raw = reinterpret_cast<const uchar *>(m_buffer.constData());
            const quint32 opcode = qFromLittleEndian<quint32>(raw);
            const quint32 length = qFromLittleEndian<quint32>(raw + 4);
            if (length > 1024 * 1024) {
                m_buffer.clear();
                return;
            }
            if (static_cast<quint32>(m_buffer.size()) < 8u + length)
                break;

            ReceivedFrame frame;
            frame.opcode = opcode;
            frame.payload = m_buffer.mid(8, static_cast<int>(length));
            m_buffer.remove(0, 8 + static_cast<int>(length));
            frame.json = QJsonDocument::fromJson(frame.payload).object();
            m_frames << frame;

            if (opcode == 0) {
                ++m_handshakes;
                m_lastClientId =
                    frame.json.value(QStringLiteral("client_id")).toString();
                m_handshakeValid = frame.json.value(QStringLiteral("v")).toInt() == 1
                    && m_lastClientId == m_expectedClientId;
                QJsonObject ready;
                ready.insert(QStringLiteral("cmd"), QStringLiteral("DISPATCH"));
                ready.insert(QStringLiteral("evt"), QStringLiteral("READY"));
                QJsonObject user;
                user.insert(QStringLiteral("id"), QStringLiteral("1"));
                user.insert(QStringLiteral("username"), QStringLiteral("tester"));
                QJsonObject data;
                data.insert(QStringLiteral("v"), 1);
                data.insert(QStringLiteral("user"), user);
                ready.insert(QStringLiteral("data"), data);
                sendFrame(socket, 1, ready);
            } else if (opcode == 1) {
                QJsonObject response;
                response.insert(QStringLiteral("cmd"),
                                frame.json.value(QStringLiteral("cmd")));
                const QJsonObject args =
                    frame.json.value(QStringLiteral("args")).toObject();
                response.insert(QStringLiteral("data"),
                                args.value(QStringLiteral("activity")));
                response.insert(QStringLiteral("evt"), QJsonValue::Null);
                response.insert(QStringLiteral("nonce"),
                                frame.json.value(QStringLiteral("nonce")));
                sendFrame(socket, 1, response);
            } else if (opcode == 2) {
                ++m_closeFrames;
                socket->disconnectFromServer();
            }
        }
    }

    static void sendFrame(QLocalSocket *socket, quint32 opcode, const QJsonObject &object)
    {
        if (!socket || socket->state() != QLocalSocket::ConnectedState)
            return;
        const QByteArray payload =
            QJsonDocument(object).toJson(QJsonDocument::Compact);
        socket->write(DiscordPresence::encodeFrame(opcode, payload));
    }

    QLocalServer m_server;
    QLocalSocket *m_client = nullptr;
    QByteArray m_buffer;
    QList<ReceivedFrame> m_frames;
    QString m_expectedClientId;
    QString m_lastClientId;
    int m_handshakes = 0;
    int m_closeFrames = 0;
    bool m_handshakeValid = false;
};

} // namespace

static void testPayloadBuilding()
{
    MusicInfo music;
    music.id = 42;
    music.title = QStringLiteral("星河");
    music.artist = QStringLiteral("测试歌手");
    music.album = QStringLiteral("测试专辑");
    music.coverUrl = QStringLiteral("https://cdn.example.com/cover.jpg");

    const qint64 nowMs = 1700000000000LL;
    const QJsonObject activity = DiscordPresence::buildActivity(
        music, PlayerEngine::Playing, 65000, 240000, nowMs);
    check(!activity.isEmpty(), "播放中可生成 Discord 活动");
    check(activity.value(QStringLiteral("type")).toInt() == 2,
          "Discord 活动类型为正在听");
    check(activity.value(QStringLiteral("status_display_type")).toInt() == 2,
          "Discord 成员列表显示歌曲名");
    check(activity.value(QStringLiteral("details")).toString() == music.title,
          "歌曲名写入 details");
    check(activity.value(QStringLiteral("state")).toString() == music.artist,
          "歌手写入 state");

    const QJsonObject timestamps =
        activity.value(QStringLiteral("timestamps")).toObject();
    check(qint64(timestamps.value(QStringLiteral("start")).toDouble())
              == 1700000000LL - 65,
          "开始时间戳按当前播放进度回推");
    check(qint64(timestamps.value(QStringLiteral("end")).toDouble())
              == 1700000000LL + 175,
          "结束时间戳包含剩余时长");

    const QJsonObject assets =
        activity.value(QStringLiteral("assets")).toObject();
    check(assets.value(QStringLiteral("large_image")).toString()
              == music.coverUrl,
          "公开 HTTPS 封面写入 large_image");
    check(assets.value(QStringLiteral("large_text")).toString() == music.album,
          "专辑写入 large_text");

    const QJsonArray buttons = activity.value(QStringLiteral("buttons")).toArray();
    check(buttons.size() == 1, "在线歌曲只提供歌曲页面按钮");
    check(buttons.at(0).toObject().value(QStringLiteral("label")).toString()
              == QStringLiteral("查看音乐/Visit Music"),
          "歌曲页面按钮使用固定中英文案");
    check(buttons.at(0).toObject().value(QStringLiteral("url")).toString()
              == QStringLiteral("https://music.nekocore.cn/detail/42"),
          "歌曲页面按钮指向对应音乐详情页");
    check(activity.value(QStringLiteral("details_url")).toString()
              == QStringLiteral("https://music.nekocore.cn/detail/42"),
          "歌曲标题可点击跳到歌曲页面");
    check(activity.value(QStringLiteral("state_url")).toString()
              == QStringLiteral("https://music.nekocore.cn/detail/42"),
          "歌手可点击跳到歌曲页面");
    check(activity.value(QStringLiteral("assets")).toObject()
                  .value(QStringLiteral("large_url")).toString()
              == QStringLiteral("https://music.nekocore.cn/detail/42"),
          "封面可点击跳到歌曲页面");

    check(DiscordPresence::buildActivity(music, PlayerEngine::Stopped, 0, 0, nowMs)
              .isEmpty(),
          "停止时不生成 Discord 活动");

    const QJsonObject paused = DiscordPresence::buildActivity(
        music, PlayerEngine::Paused, 65000, 240000, nowMs);
    check(!paused.isEmpty(), "暂停时保留 Discord 活动");
    check(paused.value(QStringLiteral("details")).toString() == music.title,
          "暂停时保留歌曲名");
    check(paused.value(QStringLiteral("state")).toString()
              == music.artist + QStringLiteral(" · ")
                     + QStringLiteral("已暂停/Paused"),
          "暂停时在歌手后显示暂停状态");
    check(paused.value(QStringLiteral("timestamps")).isObject()
              && paused.value(QStringLiteral("timestamps")).toObject().isEmpty(),
          "暂停时用空 timestamps 清除计时");
    check(paused.value(QStringLiteral("buttons")).toArray().size() == 1,
          "暂停时保留歌曲页面按钮");
    check(paused.value(QStringLiteral("details_url")).toString()
              == QStringLiteral("https://music.nekocore.cn/detail/42"),
          "暂停时保留页面链接");

    DiscordPresence::TogetherInfo together;
    together.roomUrl = QStringLiteral("https://music.nekocore.cn/together/room-token-123");
    together.partyId = QStringLiteral("room-token-123");
    together.memberCount = 3;
    together.maxMembers = 10;
    const QJsonObject togetherActivity = DiscordPresence::buildActivity(
        music, PlayerEngine::Playing, 65000, 240000, nowMs, together);
    const QJsonObject party = togetherActivity.value(QStringLiteral("party")).toObject();
    const QJsonArray partySize = party.value(QStringLiteral("size")).toArray();
    check(party.value(QStringLiteral("id")).toString()
                  == QStringLiteral("room-token-123")
              && partySize.size() == 2
              && partySize.at(0).toInt() == 3
              && partySize.at(1).toInt() == 10,
          "一起听状态携带队伍人数");
    check(togetherActivity.value(QStringLiteral("state")).toString()
              == music.artist + QStringLiteral(" · 3/10"),
          "一起听状态把队伍人数写入可见状态行");
    const QJsonArray togetherButtons =
        togetherActivity.value(QStringLiteral("buttons")).toArray();
    check(togetherButtons.size() == 2
              && togetherButtons.at(0).toObject()
                         .value(QStringLiteral("label")).toString()
                     == QStringLiteral("加入一起听/Join Together")
              && togetherButtons.at(0).toObject()
                         .value(QStringLiteral("url")).toString()
                     == together.roomUrl
              && togetherButtons.at(1).toObject()
                         .value(QStringLiteral("label")).toString()
                     == QStringLiteral("查看音乐/Visit Music")
              && togetherButtons.at(1).toObject()
                         .value(QStringLiteral("url")).toString()
                     == QStringLiteral("https://music.nekocore.cn/detail/42"),
          "一起听状态提供加入按钮和音乐按钮");
    const QJsonObject togetherPaused = DiscordPresence::buildActivity(
        music, PlayerEngine::Paused, 65000, 240000, nowMs, together);
    check(togetherPaused.value(QStringLiteral("party")).toObject()
                  .value(QStringLiteral("id")).toString()
              == QStringLiteral("room-token-123")
              && togetherPaused.value(QStringLiteral("buttons")).toArray().size() == 2
              && togetherPaused.value(QStringLiteral("state")).toString()
                     == music.artist + QStringLiteral(" · 3/10 · 已暂停/Paused"),
          "一起听暂停时仍显示队伍人数与加入按钮");

    const QStringList unsafeCovers = {
        QStringLiteral("http://cdn.example.com/cover.jpg"),
        QStringLiteral("file:///tmp/cover.jpg"),
        QStringLiteral("https://127.0.0.1/cover.jpg"),
        QStringLiteral("https://192.168.1.20/cover.jpg"),
        QStringLiteral("https://cdn.example.com/cover.jpg?token=secret"),
        QStringLiteral("https://user:pass@cdn.example.com/cover.jpg"),
        QStringLiteral("https://localhost/cover.jpg"),
    };
    for (const QString &cover : unsafeCovers) {
        MusicInfo candidate = music;
        candidate.coverUrl = cover;
        const QJsonObject built = DiscordPresence::buildActivity(
            candidate, PlayerEngine::Playing, 0, 0, nowMs);
        check(!built.contains(QStringLiteral("assets")),
              "拒绝不适合公开显示的封面地址");
    }

    MusicInfo oneChar;
    oneChar.id = 43;
    oneChar.title = QStringLiteral("A");
    oneChar.artist = QStringLiteral("B");
    const QJsonObject padded = DiscordPresence::buildActivity(
        oneChar, PlayerEngine::Playing, 0, 0, nowMs);
    check(padded.value(QStringLiteral("details")).toString().size() >= 2,
          "单字符歌曲名补齐到 Discord 的最小长度");
    check(padded.value(QStringLiteral("state")).toString().size() >= 2,
          "单字符歌手名补齐到 Discord 的最小长度");

    MusicInfo longTitle;
    longTitle.id = 44;
    longTitle.title = QString(140, QChar(0x957F));
    const QJsonObject clamped = DiscordPresence::buildActivity(
        longTitle, PlayerEngine::Playing, 0, 0, nowMs);
    const QString details = clamped.value(QStringLiteral("details")).toString();
    check(details.size() <= 128 && details.endsWith(QChar(0x2026)),
          "过长歌曲名按 Discord 上限截断");

    MusicInfo dirty;
    dirty.id = 45;
    dirty.title = QStringLiteral("  星\u200B河\n现场\u202E  ");
    const QJsonObject cleaned = DiscordPresence::buildActivity(
        dirty, PlayerEngine::Playing, 0, 0, nowMs);
    check(cleaned.value(QStringLiteral("details")).toString()
              == QStringLiteral("星河 现场"),
          "清理控制字符、零宽字符与双向覆盖字符");

    MusicInfo albumFallback;
    albumFallback.id = 46;
    albumFallback.title = QStringLiteral("无歌手歌曲");
    albumFallback.album = QStringLiteral("专辑名");
    const QJsonObject fallback = DiscordPresence::buildActivity(
        albumFallback, PlayerEngine::Playing, 0, 0, nowMs);
    check(fallback.value(QStringLiteral("state")).toString()
              == QStringLiteral("专辑名"),
          "缺少歌手时用专辑填充第二行");

    MusicInfo local;
    local.id = -1;
    local.localPath = QStringLiteral("/tmp/My Local Song.flac");
    const QJsonObject localActivity = DiscordPresence::buildActivity(
        local, PlayerEngine::Playing, 0, 0, nowMs);
    check(localActivity.value(QStringLiteral("details")).toString()
              == QStringLiteral("My Local Song"),
          "本地文件无标题时使用文件名");
    check(!localActivity.value(QStringLiteral("state")).toString().isEmpty(),
          "本地文件无歌手时显示本地标识");
    check(localActivity.value(QStringLiteral("state")).toString()
              == QStringLiteral("本地/Local"),
          "本地标识使用固定中英文案");
    check(!localActivity.contains(QStringLiteral("buttons")),
          "本地文件不生成跳转按钮");
    check(!localActivity.contains(QStringLiteral("details_url"))
              && !localActivity.contains(QStringLiteral("state_url")),
          "本地文件不生成对外歌曲链接");

    Theme::setApiBase(QStringLiteral("https://custom.example.com/"));
    {
        const QJsonObject custom = DiscordPresence::buildActivity(
            music, PlayerEngine::Playing, 0, 0, nowMs);
        const QJsonArray customButtons =
            custom.value(QStringLiteral("buttons")).toArray();
        check(customButtons.size() == 1
                  && customButtons.at(0).toObject()
                             .value(QStringLiteral("url")).toString()
                         == QStringLiteral("https://custom.example.com/detail/42"),
              "自定义公开音乐源使用对应详情页");
        check(custom.value(QStringLiteral("details_url")).toString()
                      == QStringLiteral("https://custom.example.com/detail/42")
                  && custom.value(QStringLiteral("state_url")).toString()
                      == QStringLiteral("https://custom.example.com/detail/42")
                  && custom.value(QStringLiteral("assets")).toObject()
                             .value(QStringLiteral("large_url")).toString()
                      == QStringLiteral("https://custom.example.com/detail/42"),
              "自定义源链接应用到标题、歌手与封面");
    }
    Theme::setApiBase(QStringLiteral("http://127.0.0.1:8080"));
    {
        const QJsonObject localSource = DiscordPresence::buildActivity(
            music, PlayerEngine::Playing, 0, 0, nowMs);
        check(!localSource.contains(QStringLiteral("buttons")),
              "非公开音乐源不生成跳转按钮");
        check(!localSource.contains(QStringLiteral("details_url"))
                  && !localSource.contains(QStringLiteral("state_url")),
              "非公开音乐源不生成对外歌曲链接");
    }
    Theme::setApiBase(QString::fromLatin1(Theme::kDefaultApiBase));

    const QByteArray payload = QByteArrayLiteral("{\"v\":1}");
    const QByteArray frame = DiscordPresence::encodeFrame(0, payload);
    check(frame.size() == 8 + payload.size()
              && qFromLittleEndian<quint32>(frame.constData()) == 0
              && qFromLittleEndian<quint32>(frame.constData() + 4)
                  == static_cast<quint32>(payload.size()),
          "Discord IPC 帧使用小端 opcode 与长度");
}

static void testIpcExchange()
{
    QTemporaryDir temp;
    if (!temp.isValid()) {
        check(false, "创建 Discord IPC 测试目录");
        return;
    }

#if defined(Q_OS_WIN)
    const QString serverName =
        QStringLiteral("neko-discord-test-%1").arg(QCoreApplication::applicationPid());
    const QString connectPath = QStringLiteral("\\\\.\\pipe\\") + serverName;
#else
    const QString serverName = temp.filePath(QStringLiteral("discord-ipc-0"));
    const QString connectPath = serverName;
#endif

    FakeDiscordServer server(QString::fromLatin1(kTestAppId));
    check(server.listen(serverName), "启动伪造 Discord IPC 服务");

    DiscordPresence::Options options;
    options.applicationId = QString::fromLatin1(kTestAppId);
    options.ipcPaths = {connectPath};
    options.reconnectIntervalMs = 80;
    options.minimumUpdateIntervalMs = 0;
    options.handshakeTimeoutMs = 800;

    DiscordPresence presence(options);
    check(waitFor([&]() { return presence.isConnected(); }, 2000),
          "DiscordPresence 完成握手并连接");
    check(server.handshakes() == 1 && server.handshakeValid(),
          "握手携带正确版本与 Application ID");

    MusicInfo music;
    music.id = 101;
    music.title = QStringLiteral("测试歌曲");
    music.artist = QStringLiteral("测试歌手");
    music.album = QStringLiteral("测试专辑");
    music.coverUrl = QStringLiteral("https://cdn.example.com/test.jpg");

    presence.updatePlayback(music, PlayerEngine::Playing, 0, 180000);
    check(waitFor([&]() { return server.setActivities().size() == 1; }, 2000),
          "播放时发送 SET_ACTIVITY");
    {
        const QJsonObject frame = server.setActivities().last();
        const QJsonObject args = frame.value(QStringLiteral("args")).toObject();
        const QJsonObject activity = args.value(QStringLiteral("activity")).toObject();
        check(qint64(args.value(QStringLiteral("pid")).toDouble())
                  == QCoreApplication::applicationPid(),
              "SET_ACTIVITY 携带当前进程 PID");
        check(activity.value(QStringLiteral("details")).toString()
                  == music.title,
              "IPC 活动包含歌曲名");
        check(activity.value(QStringLiteral("buttons")).toArray().size() == 1,
              "IPC 活动仅包含歌曲页面按钮");
        check(activity.value(QStringLiteral("details_url")).toString()
                  == QStringLiteral("https://music.nekocore.cn/detail/101"),
              "IPC 活动标题链接指向对应歌曲页面");
    }

    presence.updatePlayback(music, PlayerEngine::Paused, 30000, 180000);
    check(waitFor([&]() { return server.setActivities().size() == 2; }, 2000),
          "暂停时更新 Discord 暂停状态");
    {
        const QJsonObject activity = server.setActivities().last()
                                         .value(QStringLiteral("args")).toObject()
                                         .value(QStringLiteral("activity")).toObject();
        const QString pausedSuffix = QStringLiteral(" · ")
            + QStringLiteral("已暂停/Paused");
        check(!activity.isEmpty()
                  && activity.value(QStringLiteral("details")).toString()
                         == music.title
                  && activity.value(QStringLiteral("state")).toString()
                         .endsWith(pausedSuffix)
                  && activity.value(QStringLiteral("timestamps")).isObject()
                  && activity.value(QStringLiteral("timestamps")).toObject().isEmpty(),
              "暂停状态发送空 timestamps 清除计时");
    }

    presence.updatePlayback(music, PlayerEngine::Playing, 10000, 180000);
    check(waitFor([&]() { return server.setActivities().size() == 3; }, 2000),
          "恢复播放时重新展示 Discord 活动");
    check(!server.setActivities().last()
               .value(QStringLiteral("args")).toObject()
               .value(QStringLiteral("activity")).isNull(),
          "恢复后活动重新出现");

    presence.onPositionMsChanged(90000);
    check(waitFor([&]() { return server.setActivities().size() == 4; }, 2000),
          "进度跳转后刷新 Discord 时间戳");

    const int beforeDrop = server.handshakes();
    const int activitiesBeforeDrop = server.setActivities().size();
    server.dropClient();
    check(waitFor([&]() {
              return presence.isConnected() && server.handshakes() > beforeDrop;
          }, 2000),
          "Discord 断开后自动重连");
    check(waitFor([&]() {
              const auto frames = server.setActivities();
              return frames.size() > activitiesBeforeDrop
                  && !frames.last().value(QStringLiteral("args")).toObject()
                          .value(QStringLiteral("activity")).isNull();
          }, 2000),
          "重连后自动恢复当前歌曲");

    MusicInfo nextMusic = music;
    nextMusic.id = 102;
    nextMusic.title = QStringLiteral("下一首");
    presence.updatePlayback(nextMusic, PlayerEngine::Playing, 0, 200000);
    check(waitFor([&]() {
              const auto frames = server.setActivities();
              return !frames.isEmpty()
                  && frames.last().value(QStringLiteral("args")).toObject()
                          .value(QStringLiteral("activity")).toObject()
                          .value(QStringLiteral("details")).toString()
                      == nextMusic.title;
          }, 2000),
          "切歌后更新为新的歌曲信息");

    DiscordPresence::TogetherInfo together;
    together.roomUrl = QStringLiteral("https://music.nekocore.cn/together/room-token-123");
    together.partyId = QStringLiteral("room-token-123");
    together.memberCount = 2;
    together.maxMembers = 10;
    presence.updatePlayback(nextMusic, PlayerEngine::Playing, 0, 200000, together);
    check(waitFor([&]() {
              const auto frames = server.setActivities();
              if (frames.isEmpty())
                  return false;
              const QJsonObject activity = frames.last()
                                               .value(QStringLiteral("args")).toObject()
                                               .value(QStringLiteral("activity")).toObject();
              const QJsonArray size = activity.value(QStringLiteral("party")).toObject()
                                          .value(QStringLiteral("size")).toArray();
              const QJsonArray buttons =
                  activity.value(QStringLiteral("buttons")).toArray();
              return activity.value(QStringLiteral("party")).toObject()
                             .value(QStringLiteral("id")).toString()
                         == QStringLiteral("room-token-123")
                  && size.size() == 2 && size.at(0).toInt() == 2
                  && size.at(1).toInt() == 10
                  && activity.value(QStringLiteral("state")).toString()
                         == music.artist + QStringLiteral(" · 2/10")
                  && buttons.size() == 2
                  && buttons.at(0).toObject().value(QStringLiteral("label")).toString()
                         == QStringLiteral("加入一起听/Join Together");
          }, 2000),
          "一起听状态发送加入按钮与队伍信息");

    presence.shutdown();
    check(waitFor([&]() { return !presence.isConnected(); }, 1000),
          "退出前关闭 Discord IPC 连接");
    check(waitFor([&]() { return server.closeFrames() >= 1; }, 1000),
          "退出时发送 IPC 关闭帧");
    check(waitFor([&]() {
              const auto frames = server.setActivities();
              return !frames.isEmpty()
                  && frames.last().value(QStringLiteral("args")).toObject()
                          .value(QStringLiteral("activity")).isNull();
          }, 1000),
          "退出时清空 Discord 活动");
}

static void testUpdateThrottle()
{
    QTemporaryDir temp;
    if (!temp.isValid()) {
        check(false, "创建节流测试目录");
        return;
    }

#if defined(Q_OS_WIN)
    const QString serverName =
        QStringLiteral("neko-discord-throttle-%1").arg(QCoreApplication::applicationPid());
    const QString connectPath = QStringLiteral("\\\\.\\pipe\\") + serverName;
#else
    const QString serverName = temp.filePath(QStringLiteral("discord-ipc-0"));
    const QString connectPath = serverName;
#endif

    FakeDiscordServer server(QString::fromLatin1(kTestAppId));
    check(server.listen(serverName), "启动节流测试用 Discord IPC 服务");

    DiscordPresence::Options options;
    options.applicationId = QString::fromLatin1(kTestAppId);
    options.ipcPaths = {connectPath};
    options.reconnectIntervalMs = 80;
    options.minimumUpdateIntervalMs = 250;
    options.handshakeTimeoutMs = 800;

    DiscordPresence presence(options);
    check(waitFor([&]() { return presence.isConnected(); }, 2000),
          "节流测试连接 Discord IPC");

    MusicInfo first;
    first.id = 201;
    first.title = QStringLiteral("歌曲甲");
    first.artist = QStringLiteral("歌手");
    presence.updatePlayback(first, PlayerEngine::Playing, 0, 10000);
    check(waitFor([&]() { return server.setActivities().size() == 1; }, 2000),
          "首条播放活动立即发送");

    MusicInfo second = first;
    second.id = 202;
    second.title = QStringLiteral("歌曲乙");
    MusicInfo third = first;
    third.id = 203;
    third.title = QStringLiteral("歌曲丙");
    presence.updatePlayback(second, PlayerEngine::Playing, 0, 10000);
    presence.updatePlayback(third, PlayerEngine::Playing, 0, 10000);

    check(waitFor([&]() {
              const auto frames = server.setActivities();
              return frames.size() >= 2
                  && frames.last().value(QStringLiteral("args")).toObject()
                          .value(QStringLiteral("activity")).toObject()
                          .value(QStringLiteral("details")).toString()
                      == third.title;
          }, 2000),
          "节流窗口内只保留最新歌曲");
    check(server.setActivities().size() == 2,
          "快速切歌不会向 Discord 发送中间状态");

    presence.shutdown();
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("NekoMusicDiscordPresenceTest"));

    testPayloadBuilding();
    testIpcExchange();
    testUpdateThrottle();

    return failures == 0 ? 0 : 1;
}
