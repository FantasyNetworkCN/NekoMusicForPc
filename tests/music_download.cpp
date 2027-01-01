#include "core/musicdownloadmanager.h"
#include "core/playlistdb.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QNetworkProxy>
#include <QSignalSpy>
#include <QSqlQuery>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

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

class DownloadTest
{
public:
    static void run(const QString &directory)
    {
        MusicDownloadManager manager(directory);
        QSignalSpy completed(&manager, &MusicDownloadManager::downloadCompleted);
        QSignalSpy failed(&manager, &MusicDownloadManager::downloadFailed);
        auto &db = PlaylistDatabase::instance();
        MusicInfo track;
        track.id = 901;
        track.artist = QStringLiteral("测试歌手");
        track.title = QStringLiteral("缓存歌曲");
        const QByteArray audio = QByteArray("fLaC") + QByteArray(300000, 'a');
        QFile cache(manager.downloadDir() + "/cache");
        if (!cache.open(QIODevice::WriteOnly) || cache.write(audio) != audio.size()) {
            check(false, "创建临时缓存");
            return;
        }
        cache.close();
        auto read = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        check(manager.downloadMusic(track) && manager.isPending(track.id)
                  && !manager.isActiveDownload(track.id) && completed.isEmpty() && failed.isEmpty(),
              "下载入队返回时尚未发出完成或失败信号");
        manager.cancelDownload(track.id);
        QCoreApplication::processEvents();
        check(!manager.hasPendingDownloads(), "取消已入队的任务不会再启动");
        manager.m_current = track;
        manager.m_busy = true;
        manager.copyCachedToDownload(cache.fileName());
        check(completed.isEmpty(), "缓存复制异步完成");
        check(QTest::qWaitFor([&] { return !manager.hasPendingDownloads(); }, 3000), "缓存复制已完成");
        const QString saved = db.getDownloadFilePath(track.id);
        check(completed.size() == 1 && failed.isEmpty() && saved.endsWith(".flac")
                  && read(saved) == audio && read(cache.fileName()) == audio,
              "缓存下载保留原缓存及完整音频，缺省专辑和封面可写入下载表");

        manager.m_current = track;
        manager.m_current.id = 904;
        manager.m_busy = true;
        manager.copyCachedToDownload(cache.fileName());
        manager.cancelDownload(904);
        check(!manager.isDownloaded(904) && !manager.hasPendingDownloads(), "复制中取消不会发布下载文件");

        // 使用本地响应走实际网络回调，避免访问线上接口。
        QTcpServer server;
        server.setProxy(QNetworkProxy::NoProxy);
        manager.m_nam->setProxy(QNetworkProxy::NoProxy);
        if (!server.listen(QHostAddress::LocalHost)) {
            check(false, "启动下载测试服务");
            return;
        }
        const QUrl url(QStringLiteral("http://127.0.0.1:%1/audio").arg(server.serverPort()));
        QObject::connect(&server, &QTcpServer::newConnection, &server, [&server, audio] {
            QTcpSocket *socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, audio] {
                socket->readAll();
                socket->write("HTTP/1.1 200 OK\r\nContent-Type: audio/flac\r\nContent-Length: "
                              + QByteArray::number(audio.size()) + "\r\nConnection: close\r\n\r\n" + audio);
                socket->disconnectFromHost();
            });
        });
        track.id = 902;
        manager.m_current = track;
        manager.m_busy = true;
        manager.startNetworkDownloadResolved(url);
        check(QTest::qWaitFor([&] { return !manager.hasPendingDownloads(); }, 3000)
                  && completed.size() == 2 && failed.isEmpty() && read(saved) == audio
                  && saved != db.getDownloadFilePath(track.id) && read(db.getDownloadFilePath(track.id)) == audio,
              "网络下载完整落盘并且不覆盖已有同名音频");
        track.id = 903;
        track.title = QStringLiteral("异常歌曲");
        for (const QByteArray &data : {QByteArray(), QByteArray("fLaC")}) {
            manager.m_current = track;
            manager.m_busy = true;
            if (manager.openTemporaryFile() && manager.writeChunk(data))
                manager.finalizeDownload(audio.size());
        }
        check(failed.size() == 2 && completed.size() == 2 && !manager.isDownloaded(track.id)
                  && QDir(directory).entryList({"*.part"}, QDir::Files).isEmpty(),
              "空文件和短写均报告失败并清理临时文件");
        QSqlQuery query;
        check(query.exec("PRAGMA query_only=ON"), "切换临时数据库只读");
        manager.m_current = track;
        manager.m_busy = true;
        manager.copyCachedToDownload(cache.fileName());
        check(QTest::qWaitFor([&] { return !manager.hasPendingDownloads(); }, 3000), "等待只读数据库写入结果");
        check(query.exec("PRAGMA query_only=OFF"), "恢复临时数据库写入");
        check(failed.size() == 3 && completed.size() == 2 && !manager.isDownloaded(track.id)
                  && failed.last().at(1).toString().contains(directory)
                  && read(directory + QStringLiteral("/测试歌手 - 异常歌曲.flac")) == audio,
              "数据库写入失败保留音频并明确提示保存路径");
        db.removeDownload(901);
        db.removeDownload(902);
    }
};

int main(int argc, char **argv)
{
    QTemporaryDir temporary;
    if (!temporary.isValid())
        return 1;
    qputenv("XDG_DATA_HOME", temporary.path().toUtf8());
    QCoreApplication app(argc, argv);
    app.setApplicationName("NekoMusicDownloadTest-" + QDir(temporary.path()).dirName());
    if (!PlaylistDatabase::instance().init())
        return 1;
    DownloadTest::run(temporary.filePath("downloads"));
    return failures == 0 ? 0 : 1;
}
