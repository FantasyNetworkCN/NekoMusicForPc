#include "core/apiclient.h"
#include "core/playerengine.h"
#include "core/stemaudiomixer.h"
#include "core/usermanager.h"
#include "theme/theme.h"
#include "ui/playerbar.h"
#include "ui/stemmixerdialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QMediaDevices>
#include <QNetworkProxy>
#include <QPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QSlider>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <cstring>

namespace {

QByteArray trackFixture(quint32 seconds = 1)
{
    constexpr quint32 sampleRate = 44100;
    const quint32 frames = sampleRate * seconds;
    const quint32 dataBytes = frames * 8;
    QByteArray data;
    QDataStream wav(&data, QIODevice::WriteOnly);
    wav.setByteOrder(QDataStream::LittleEndian);
    wav.writeRawData("RIFF", 4);
    wav << quint32(4 + (8 + 16) + (8 + 4) + (8 + 24) + (8 + dataBytes));
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32(16) << quint16(3) << quint16(2) << sampleRate
        << quint32(sampleRate * 8) << quint16(8) << quint16(32);
    wav.writeRawData("fact", 4);
    wav << quint32(4) << frames;
    wav.writeRawData("PEAK", 4);
    wav << quint32(24) << quint32(0) << quint32(0) << qint64(0) << qint64(0);
    wav.writeRawData("data", 4);
    wav << dataBytes;
    for (quint32 frame = 0; frame < frames; ++frame) {
        const float sample = (frame % 110 < 55 ? 600 : -600) / 32768.0f;
        quint32 bits = 0;
        static_assert(sizeof(bits) == sizeof(sample));
        memcpy(&bits, &sample, sizeof(bits));
        wav << bits << bits;
    }
    return data;
}

class StemTest : public QObject
{
    Q_OBJECT

private slots:
    void slowStreamAndCancellation();
    void masterVolumeFollowsEngine();
    void cachedJobWithOnlyDone();
    void followsTracksAndRestoresPreference();
    void cachedChunksFollowTrackChanges();
    void reportsHttpErrorBody();
};

void StemTest::slowStreamAndCancellation()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    const QUrl url(QStringLiteral("http://127.0.0.1:%1/test.wav").arg(server.serverPort()));
    PlayerEngine engine;
    auto *player = engine.findChild<QMediaPlayer *>();
    QVERIFY(player);
    QSignalSpy errors(&engine, &PlayerEngine::mediaError);
    // 服务端也跑在主线程，若挂载时同步等待首包，测试将无法处理请求。
    engine.play(url);
    QTRY_VERIFY_WITH_TIMEOUT(server.hasPendingConnections(), 1500);
    auto *stalled = server.nextPendingConnection();
    QTRY_VERIFY(stalled->bytesAvailable() > 0);
    QVERIFY(stalled->readAll().contains("User-Agent: NekoMusic-PC/"));
    QVERIFY(!player->sourceDevice());
    engine.stop();
    QTRY_COMPARE_WITH_TIMEOUT(stalled->state(), QAbstractSocket::UnconnectedState, 1500);

    engine.play(url);
    QTRY_VERIFY(server.hasPendingConnections());
    auto *next = server.nextPendingConnection();
    QTRY_VERIFY(next->bytesAvailable() > 0);
    const auto data = trackFixture();
    next->write("HTTP/1.1 200 OK\r\nContent-Type: audio/wav\r\nContent-Length: "
                + QByteArray::number(data.size()) + "\r\nConnection: close\r\n\r\n" + data.left(1024));
    QTest::qWait(60);
    QVERIFY(!player->sourceDevice());
    next->write(data.mid(1024));
    next->disconnectFromHost();
    QTRY_VERIFY(player->sourceDevice());
    QTRY_VERIFY(engine.duration() > 0);
    QCOMPARE(errors.size(), 0);
    engine.stop();
    // 连续切源，覆盖网络线程尚未创建请求就被取消的路径。
    for (int i = 0; i < 8; ++i) {
        engine.play(url);
        engine.stop();
    }
    QTest::qWait(100);
    QCOMPARE(errors.size(), 0);
    QCOMPARE(engine.playbackState(), PlayerEngine::Stopped);
}

void StemTest::masterVolumeFollowsEngine()
{
    const auto volumeKey = QStringLiteral("player/volume");
    QSettings().setValue(volumeKey, 47);
    PlayerEngine engine;
    QWidget host;
    PlayerBar bar(&engine, &host);
    StemMixerDialog dialog(nullptr, &engine);
    auto *popup = host.findChild<QSlider *>(QStringLiteral("pbVolumeSlider"));
    auto *percentage = host.findChild<QLabel *>(QStringLiteral("pbVolumeLabel"));
    auto *master = dialog.findChild<QSlider *>(QStringLiteral("stemMasterSlider"));
    QVERIFY(popup && percentage && master);
    QCOMPARE(popup->value(), 47);
    QCOMPARE(master->value(), 47);
    QSignalSpy changes(&engine, &PlayerEngine::volumeChanged);
    master->setValue(66);
    QCOMPARE(popup->value(), 66);
    QCOMPARE(percentage->text(), QStringLiteral("66%"));
    popup->setValue(15);
    QCOMPARE(master->value(), 15);
    engine.setVolume(0.394f);
    QCOMPARE(master->value(), 39);
    QCOMPARE(popup->value(), 39);
    QCOMPARE(engine.volume(), 0.394f);
    QCOMPARE(changes.size(), 3);
    QTRY_COMPARE(QSettings().value(volumeKey).toInt(), 39);
}

static void replyLanguage(QTcpSocket *socket, bool instrumental = false)
{
    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
    socket->write(instrumental ? R"({"success":true,"data":{"language":"纯音乐"}})"
                               : R"({"success":true,"data":{"language":"中文"}})");
    socket->disconnectFromHost();
}

void StemTest::cachedJobWithOnlyDone()
{
    constexpr int musicId = 319804121;
    const QByteArray audio = trackFixture();
    int streamRequests = 0;
    int trackRequests = 0;
    int authorized = 0;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    connect(&server, &QTcpServer::newConnection, &server, [&]() {
        while (auto *socket = server.nextPendingConnection()) {
            connect(socket, &QTcpSocket::readyRead, &server, [&, socket, request = QByteArray()]() mutable {
                request += socket->readAll();
                if (!request.contains("\r\n\r\n"))
                    return;
                if (request.toLower().contains("\r\nauthorization: bearer fixture")
                    && request.toLower().contains("\r\nuser-agent: nekomusic-pc/"))
                    ++authorized;
                if (request.startsWith("GET /api/music/info/"))
                    return replyLanguage(socket);
                if (request.startsWith("GET /api/music/file/319804121/stream?separate=1 ")) {
                    if (!request.toLower().contains("\r\naccept: text/event-stream"))
                        return socket->disconnectFromHost();
                    ++streamRequests;
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                                  "Connection: close\r\n\r\n: connected\r\n\r\n"
                                  "event: done\r\ndata: {\"vocalsUrl\":\"/vocals.wav\","
                                  "\"accompanimentUrl\":\"/accompaniment.wav\"}");
                } else if (request.startsWith("GET /vocals.wav ") || request.startsWith("GET /accompaniment.wav ")) {
                    ++trackRequests;
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: audio/wav\r\nContent-Length: "
                                  + QByteArray::number(audio.size()) + "\r\nConnection: close\r\n\r\n" + audio);
                }
                socket->disconnectFromHost();
            });
        }
    });
    Theme::setApiBase(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    ApiClient api;
    PlayerEngine engine;
    engine.setVolume(0.42f);
    MusicInfo song;
    song.id = musicId;
    engine.setCurrentMusic(song);
    StemMixerDialog dialog(&api, &engine);
    auto *toggle = dialog.findChild<QCheckBox *>(QStringLiteral("stemToggle"));
    QVERIFY(toggle && !toggle->isEnabled());
    UserManager::instance().setLoginInfo(QStringLiteral("fixture"), {{QStringLiteral("isVip"), true}});
    QVERIFY(toggle->isEnabled());
    toggle->setChecked(true);
    auto *mixer = dialog.findChild<StemAudioMixer *>();
    QVERIFY(mixer);
    QSignalSpy fullReady(mixer, &StemAudioMixer::fullTracksReady);
    QSignalSpy fullFailed(mixer, &StemAudioMixer::fullTracksFailed);
    QSignalSpy output(mixer, &StemAudioMixer::mixOutputChanged);
    auto *original = engine.findChild<QAudioOutput *>();
    QVERIFY(original && !original->isMuted());
    QCOMPARE(engine.volume(), 0.42f);
    QTRY_COMPARE_WITH_TIMEOUT(fullReady.size() + fullFailed.size(), 1, 7000);
    QVERIFY2(fullFailed.isEmpty(), qPrintable(fullFailed.isEmpty() ? QString()
                                         : fullFailed.first().first().toString()));
    QCOMPARE(streamRequests, 1);
    QCOMPARE(trackRequests, 2);
    QCOMPARE(authorized, 4);
    QVERIFY(output.isEmpty());
    QVERIFY(!original->isMuted());
    QCOMPARE(engine.volume(), 0.42f);
    toggle->setChecked(false);
    QCOMPARE(engine.volume(), 0.42f);
    toggle->setChecked(true);
    QCOMPARE(streamRequests, 1);

    auto *vocals = dialog.findChild<QSlider *>(QStringLiteral("stemVocalsSlider"));
    auto *accompaniment = dialog.findChild<QSlider *>(QStringLiteral("stemAccompanimentSlider"));
    QVERIFY(vocals && accompaniment);
    QSignalSpy masterChanges(&engine, &PlayerEngine::volumeChanged);
    const auto vocalKey = QStringLiteral("stem/vocalsGain");
    const auto accompanimentKey = QStringLiteral("stem/accompanimentGain");
    vocals->setSliderDown(true);
    for (int gain = 100; gain >= 37; --gain)
        vocals->setSliderPosition(gain);
    QTest::qWait(320);
    QVERIFY(!QSettings().contains(vocalKey));
    QCOMPARE(vocals->value(), 37);
    vocals->setSliderDown(false);
    accompaniment->setValue(61);
    QTRY_COMPARE(QSettings().value(vocalKey).toInt(), 37);
    QCOMPARE(QSettings().value(accompanimentKey).toInt(), 61);
    QCOMPARE(engine.volume(), 0.42f);
    QVERIFY(masterChanges.isEmpty());

    // 手动运行可用隔离声卡验证 PCM 接管和缺片回退；默认测试不向用户声卡写入。
    if (qEnvironmentVariableIsSet("NEKO_STEM_TEST_AUDIO")) {
        const auto device = QMediaDevices::defaultAudioOutput();
        QVERIFY(!device.isNull());
        QTemporaryDir source;
        QVERIFY(source.isValid());
        QFile wave(source.filePath(QStringLiteral("original.wav")));
        const QByteArray originalAudio = trackFixture(3);
        QVERIFY(wave.open(QIODevice::WriteOnly));
        QCOMPARE(wave.write(originalAudio), originalAudio.size());
        wave.close();
        engine.setOutputDevice(device);
        engine.setCurrentMusic(song);
        engine.play(QUrl::fromLocalFile(wave.fileName()));
        QTRY_VERIFY_WITH_TIMEOUT(original->isMuted() && !output.isEmpty(), 5000);
        QVERIFY(output.last().first().toBool());
        const auto outputChanges = output.size();
        accompaniment->setSliderDown(true);
        for (int gain = 0; gain <= 100; ++gain)
            accompaniment->setSliderPosition(gain);
        QTest::qWait(120);
        QCOMPARE(output.size(), outputChanges);
        QCOMPARE(QSettings().value(accompanimentKey).toInt(), 61);
        QVERIFY(original->isMuted());
        accompaniment->setSliderDown(false);
        engine.setPosition(1400);
        QTRY_VERIFY_WITH_TIMEOUT(engine.position() >= 1400 && !original->isMuted(), 5000);
        QTest::qWait(170);
        QVERIFY(!original->isMuted() && !output.last().first().toBool());
        QCOMPARE(engine.volume(), 0.42f);
        engine.stop();
    }
}

void StemTest::followsTracksAndRestoresPreference()
{
    const auto setting = QStringLiteral("stem/enabled");
    QSettings().remove(setting);
    UserManager::instance().setLoginInfo(QStringLiteral("fixture"), {{QStringLiteral("isVip"), true}});
    QList<int> started;
    QList<QPointer<QTcpSocket>> oldDownloads;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    connect(&server, &QTcpServer::newConnection, &server, [&]() {
        while (auto *socket = server.nextPendingConnection()) {
            connect(socket, &QTcpSocket::readyRead, &server, [&, socket, request = QByteArray()]() mutable {
                request += socket->readAll();
                if (!request.contains("\r\n\r\n"))
                    return;
                const QByteArray target = request.split(' ').value(1);
                if (target.startsWith("/api/music/info/"))
                    return replyLanguage(socket);
                if (target.startsWith("/api/music/file/") && target.endsWith("/stream?separate=1")) {
                    const int track = target.split('/').value(4).toInt();
                    started.append(track);
                    if (track == 40104) {
                        socket->write("HTTP/1.1 403 Forbidden\r\nContent-Type: application/json\r\n"
                                      "Connection: close\r\n\r\n{\"message\":\"fixture VIP required\"}");
                        socket->disconnectFromHost();
                        return;
                    }
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n"
                                  "Connection: close\r\n\r\n");
                    if (track == 40101) {
                        socket->write("event: done\ndata: {\"vocalsUrl\":\"/old-vocals.wav\","
                                      "\"accompanimentUrl\":\"/old-accompaniment.wav\"}\n\n");
                        socket->disconnectFromHost();
                    } else {
                        socket->write("event: queued\ndata: {\"queuePosition\":1}\n\n");
                    }
                } else if (target.startsWith("/old-")) {
                    oldDownloads.append(socket); // 故意不响应，验证切歌会取消旧下载。
                } else {
                    socket->disconnectFromHost();
                }
            });
        }
    });
    Theme::setApiBase(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    ApiClient api;
    const auto song = [](int id) {
        MusicInfo info;
        info.id = id;
        info.title = QString::number(id);
        return info;
    };
    {
        PlayerEngine engine;
        engine.setCurrentMusic(song(40101));
        StemMixerDialog dialog(&api, &engine);
        auto *toggle = dialog.findChild<QCheckBox *>(QStringLiteral("stemToggle"));
        QVERIFY(toggle && toggle->isEnabled() && !toggle->isChecked());
        toggle->setChecked(true);
        dialog.close();
        QTRY_VERIFY(QSettings().value(setting).toBool());
        QTRY_COMPARE(oldDownloads.size(), 2);

        engine.setCurrentMusic(song(40102));
        QTRY_COMPARE(started, (QList<int>{40101, 40102}));
        QTRY_VERIFY(std::all_of(oldDownloads.cbegin(), oldDownloads.cend(), [](const auto &socket) {
            return !socket || socket->state() == QAbstractSocket::UnconnectedState;
        }));
        QVERIFY(toggle->isChecked());

        MusicInfo local;
        local.localPath = QStringLiteral("/fixture.wav");
        engine.setCurrentMusic(local);
        QVERIFY(toggle->isChecked() && !toggle->isEnabled());
        UserManager::instance().setVipStatus(false);
        engine.setCurrentMusic(song(40103));
        QVERIFY(toggle->isChecked() && !toggle->isEnabled());
        QTest::qWait(100);
        QCOMPARE(started.size(), 2);
        QVERIFY(QSettings().value(setting).toBool());
        UserManager::instance().setVipStatus(true);
        QTRY_COMPARE(started, (QList<int>{40101, 40102, 40103}));
    }
    {
        PlayerEngine engine;
        StemMixerDialog dialog(&api, &engine);
        auto *toggle = dialog.findChild<QCheckBox *>(QStringLiteral("stemToggle"));
        QVERIFY(toggle && toggle->isChecked() && !toggle->isEnabled());
        engine.setCurrentMusic(song(40104));
        QTRY_COMPARE(started, (QList<int>{40101, 40102, 40103, 40104}));
        auto *mixer = dialog.findChild<StemAudioMixer *>();
        QVERIFY(mixer);
        QTRY_VERIFY(!mixer->isEnabled());
        QVERIFY(QSettings().value(setting).toBool());
        QVERIFY(toggle->isChecked() && toggle->isEnabled());
        toggle->setChecked(false);
        engine.setCurrentMusic(song(40105));
        QTest::qWait(100);
        QCOMPARE(started.size(), 4);
        QVERIFY(!QSettings().value(setting, true).toBool());
    }
    {
        PlayerEngine engine;
        engine.setCurrentMusic(song(40106));
        StemMixerDialog dialog(&api, &engine);
        auto *toggle = dialog.findChild<QCheckBox *>(QStringLiteral("stemToggle"));
        QVERIFY(toggle && !toggle->isChecked());
        QCOMPARE(started.size(), 4);
    }
}

void StemTest::cachedChunksFollowTrackChanges()
{
    constexpr int firstId = 72001;
    constexpr int secondId = 72002;
    const auto writeCache = [](int id) {
        const QDir cache(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)
                         + QStringLiteral("/stem-cache-v4/") + QString::number(id));
        if (!QDir().mkpath(cache.absolutePath()))
            return false;
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile file(cache.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.flush();
        };
        const QByteArray audio = trackFixture(4);
        return write(QStringLiteral("vocals-chunk-000.wav"), audio)
            && write(QStringLiteral("accompaniment-chunk-000.wav"), audio)
            && write(QStringLiteral("chunk-000.json"),
                     R"({"index":0,"startSec":0,"endSec":4,"totalChunks":1})");
    };
    QVERIFY(writeCache(firstId));
    QVERIFY(writeCache(secondId));
    QVERIFY(writeCache(72003));
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    connect(&server, &QTcpServer::newConnection, &server, [&]() {
        while (auto *socket = server.nextPendingConnection()) {
            connect(socket, &QTcpSocket::readyRead, &server, [socket]() {
                const auto request = socket->readAll();
                QVERIFY(request.startsWith("GET /api/music/info/"));
                replyLanguage(socket, request.contains("/72003 "));
            });
        }
    });
    Theme::setApiBase(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    ApiClient api;
    UserManager::instance().setLoginInfo(QStringLiteral("fixture"), {{QStringLiteral("isVip"), true}});
    QSettings().setValue(QStringLiteral("stem/enabled"), true);
    PlayerEngine engine;
    MusicInfo song;
    song.id = firstId;
    engine.setCurrentMusic(song);
    StemMixerDialog dialog(&api, &engine);
    auto *mixer = dialog.findChild<StemAudioMixer *>();
    QVERIFY(mixer);
    QTRY_VERIFY(mixer->isEnabled());
    song.id = 72003;
    engine.setCurrentMusic(song);
    auto *toggle = dialog.findChild<QCheckBox *>(QStringLiteral("stemToggle"));
    QTRY_VERIFY(toggle && !toggle->isEnabled() && !toggle->isChecked());
    QVERIFY(!mixer->isEnabled());
    QVERIFY(QSettings().value(QStringLiteral("stem/enabled")).toBool());
    song.id = firstId;
    engine.setCurrentMusic(song);
    QTRY_VERIFY(mixer->isEnabled());
    QSignalSpy decoding(mixer, &StemAudioMixer::chunkDecoding);
    QSignalSpy playback(mixer, &StemAudioMixer::playbackActive);

    if (qEnvironmentVariableIsSet("NEKO_STEM_TEST_AUDIO")) {
        // 虚拟声卡上走真实播放链路，分别确认两首缓存曲目都能接管原声。
        const auto device = QMediaDevices::defaultAudioOutput();
        QVERIFY(!device.isNull());
        engine.setOutputDevice(device);
        QTemporaryDir source;
        QVERIFY(source.isValid());
        QFile wave(source.filePath(QStringLiteral("original.wav")));
        const auto audio = trackFixture(4);
        QVERIFY(wave.open(QIODevice::WriteOnly));
        QCOMPARE(wave.write(audio), audio.size());
        wave.close();
        engine.play(QUrl::fromLocalFile(wave.fileName()));
        QTRY_COMPARE_WITH_TIMEOUT(playback.size(), 1, 5000);
        engine.stop();
        song.id = secondId;
        engine.setCurrentMusic(song);
        QCOMPARE(dialog.findChild<StemAudioMixer *>(), mixer);
        QTRY_VERIFY(mixer->isEnabled());
        engine.play(QUrl::fromLocalFile(wave.fileName()));
        QTRY_COMPARE_WITH_TIMEOUT(playback.size(), 2, 5000);
        QCOMPARE(playback.last().first().toInt(), 0);
        engine.stop();
    } else {
        // 只送入触发首片解码的 PCM，不需要真实声卡。
        QAudioFormat format;
        format.setSampleRate(44100);
        format.setChannelCount(1);
        format.setSampleFormat(QAudioFormat::Int16);
        const QAudioBuffer buffer(QByteArray(format.bytesForFrames(128), '\0'), format, 0);
        mixer->processOriginalBuffer(buffer, 0);
        QCOMPARE(decoding.size(), 1);
        song.id = secondId;
        engine.setCurrentMusic(song);
        QCOMPARE(dialog.findChild<StemAudioMixer *>(), mixer);
        QTRY_VERIFY(mixer->isEnabled());
        mixer->processOriginalBuffer(buffer, 0);
        QCOMPARE(decoding.size(), 2);
        QCOMPARE(decoding.last().first().toInt(), 0);
    }
}

void StemTest::reportsHttpErrorBody()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    connect(&server, &QTcpServer::newConnection, &server, [&]() {
        auto *socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, &server, [socket]() {
            socket->readAll();
            socket->write("HTTP/1.1 403 Forbidden\r\nContent-Type: application/json\r\n"
                          "Connection: close\r\n\r\n{\"message\":\"fixture VIP required\"}");
            socket->disconnectFromHost();
        });
    });
    Theme::setApiBase(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    ApiClient api;
    int status = -1;
    QString detail;
    api.streamStemSeparation(1, {}, [&status, &detail](int code, const QString &message) {
        status = code;
        detail = message;
    });
    QTRY_COMPARE_WITH_TIMEOUT(status, 403, 5000);
    QCOMPARE(detail, QStringLiteral("fixture VIP required"));
}

} // namespace

int main(int argc, char **argv)
{
    QTemporaryDir temporary;
    if (!temporary.isValid())
        return 1;
    qputenv("XDG_CONFIG_HOME", temporary.filePath(QStringLiteral("config")).toUtf8());
    qputenv("XDG_CACHE_HOME", temporary.filePath(QStringLiteral("cache")).toUtf8());
    QApplication app(argc, argv);
#ifndef Q_OS_UNIX
    QStandardPaths::setTestModeEnabled(true);
#endif
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    app.setOrganizationName(QStringLiteral("NekoMusicStemTest"));
    app.setApplicationName(QFileInfo(temporary.path()).fileName());
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    StemTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "stem_separation.moc"
