#include "core/covercache.h"
#include "core/i18n.h"
#include "core/localmusicmeta.h"
#include "core/playlistdb.h"
#include "core/playlistmanager.h"
#include "theme/theme.h"
#include "ui/legaldialog.h"
#include "ui/scrollareafix.h"

#include <QFile>
#include <QNetworkProxy>
#include <QPushButton>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

class ResponsivenessTest : public QObject
{
    Q_OBJECT
private slots:
    void consentRetry();
    void batchRemoval();
    void asynchronousCover();
    void trackpadScroll();
    void hiddenScrollBars();
    void localMetadata();
};

void ResponsivenessTest::consentRetry()
{
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    Theme::setApiBase(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    LegalConsentDialog dialog;
    auto button = [&dialog](const QString &key) -> QPushButton * {
        for (auto *btn : dialog.findChildren<QPushButton *>())
            if (btn->text() == I18n::instance().tr(key))
                return btn;
        return nullptr;
    };
    auto *agree = button("legalAgree");
    auto *retry = button("legalRetry");
    dialog.show();
    QVERIFY(agree && !agree->isEnabled() && retry && retry->isHidden());
    QTRY_VERIFY(server.hasPendingConnections());
    auto *first = server.nextPendingConnection();
    QTRY_VERIFY(first->bytesAvailable() > 0);
    first->readAll();
    first->write("HTTP/1.1 503 Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    first->disconnectFromHost();
    QTRY_VERIFY(retry->isVisible());
    QVERIFY(!agree->isEnabled());
    retry->click();
    QVERIFY(retry->isHidden() && !agree->isEnabled());
    QTRY_VERIFY(server.hasPendingConnections());
    auto *second = server.nextPendingConnection();
    QTRY_VERIFY(second->bytesAvailable() > 0);
    second->readAll();
    const QByteArray body = R"({"success":true,"data":{"revision":"fixture",
        "userAgreement":{"translations":{"en":{"content":"agreement"}}},
        "privacyPolicy":{"translations":{"en":{"content":"privacy"}}}}})";
    second->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size())
                  + "\r\nConnection: close\r\n\r\n" + body);
    second->disconnectFromHost();
    QTRY_VERIFY(agree->isEnabled());
    QVERIFY(!Legal::hasAcceptedConsent());
}

void ResponsivenessTest::batchRemoval()
{
    QVERIFY(PlaylistDatabase::instance().init());
    auto &queue = PlaylistManager::instance();
    QList<MusicInfo> tracks;
    QSet<int> removed;
    for (int id = 1; id <= 2000; ++id) {
        MusicInfo track;
        track.id = id;
        tracks.append(track);
        if (id % 2 == 0)
            removed.insert(id);
    }
    queue.replacePlaylist(tracks, 1500);
    QSignalSpy changes(&queue, &PlaylistManager::playlistChanged);
    QCOMPARE(queue.removeTracks(removed), 1000);
    QCOMPARE(changes.size(), 1);
    QCOMPARE(queue.currentIndex(), 750);
    QCOMPARE(queue.lastPlayedMusic().id, 1501);
    queue.load();
    QCOMPARE(queue.count(), 1000);
    QCOMPARE(queue.lastPlayedMusic().id, 1501);
    QCOMPARE(queue.removeTracks(removed), 0);
    QCOMPARE(changes.size(), 1);
    queue.removeFromPlaylist(1501);
    QCOMPARE(queue.lastPlayedMusic().id, 1503);
    queue.clearPlaylist();
    PlaylistDatabase::instance().close();
}

void ResponsivenessTest::asynchronousCover()
{
    QTemporaryDir dir;
    const QString path = dir.filePath("test-cover.png");
    QImage cover(1600, 800, QImage::Format_RGB32);
    cover.fill(Qt::blue);
    QVERIFY(cover.save(path));
    // 在独立临时目录下覆盖 Windows/macOS 的磁盘缓存路径。
    CoverCache diskCache;
    auto *cache = &diskCache;
    cache->m_cacheDir = dir.filePath("disk/");
    QSignalSpy loaded(cache, &CoverCache::coverLoaded);
    const QString key = CoverCache::musicIdFromCoverUrl(path);
    cache->fetchCover(key, path);
    cache->fetchCover(key, path);
    QVERIFY(loaded.isEmpty());
    QTRY_COMPARE(loaded.size(), 1);
    QCOMPARE(cache->get(key).size(), QSize(960, 480));
    cache->m_memory.clear();
    cache->fetchCover(key, "http://127.0.0.1:9/cover");
    QCOMPARE(loaded.size(), 1);
    QTRY_COMPARE(loaded.size(), 2);
    QCOMPARE(cache->get(key).size(), QSize(960, 480));
    cache->fetchCover("stale", path);
    cache->clear();
    QVERIFY(cache->m_workers.waitForDone(2000));
    QCoreApplication::processEvents();
    QCOMPARE(loaded.size(), 2);
    QVERIFY(cache->get("stale").isNull());
    QVERIFY(QDir(cache->m_cacheDir).entryList({"*.jpg"}, QDir::Files).isEmpty());
}

void ResponsivenessTest::localMetadata()
{
    QTemporaryDir dir;
    QFile audio(dir.filePath("artist - title.wav"));
    QVERIFY(audio.open(QIODevice::WriteOnly));
    audio.write("invalid");
    audio.close();
    MusicInfo result;
    QObject context;
    LocalMusic::probeAndBuildInfo(audio.fileName(), &context, [&](const MusicInfo &info) { result = info; });
    QVERIFY(!result.isLocalFile());
    QTRY_VERIFY(result.isLocalFile());
    QCOMPARE(result.artist, QStringLiteral("artist"));
    QCOMPARE(result.title, QStringLiteral("title"));
}

void ResponsivenessTest::trackpadScroll()
{
    QScrollArea area;
    auto *content = new QWidget;
    nekoHideScrollBars(&area);
    area.resize(320, 180);
    content->resize(200, 2400);
    area.setWidget(content);
    area.show();
    auto *bar = area.verticalScrollBar();
    bar->setValue(500);
    auto send = [&](int pixels, int angle) {
        QWheelEvent event({}, {}, QPoint(0, pixels), QPoint(0, angle), Qt::NoButton,
                          Qt::NoModifier, Qt::ScrollUpdate, false);
        QApplication::sendEvent(area.viewport(), &event);
    };
    send(0, -120);
    send(35, 0);
    QCOMPARE(bar->value(), 465);
    QTest::qWait(250);
    QCOMPARE(bar->value(), 465);
}

void ResponsivenessTest::hiddenScrollBars()
{
    QScrollArea area;
    nekoHideScrollBars(&area);
    area.setFrameShape(QFrame::NoFrame);
    area.resize(320, 180);
    auto *content = new QWidget;
    content->resize(900, 1200);
    area.setWidget(content);
    area.show();

    auto *x = area.horizontalScrollBar();
    auto *y = area.verticalScrollBar();
    QTRY_VERIFY(area.isVisible() && x->maximum() > 0 && y->maximum() > 0);
    QVERIFY(!x->isVisible() && !y->isVisible());
    QCOMPARE(area.viewport()->size(), area.size());

    QTest::keyClick(&area, Qt::Key_PageDown);
    QVERIFY(y->value() > 0);
    area.ensureVisible(890, 1190);
    QCOMPARE(x->value(), x->maximum());
    QCOMPARE(y->value(), y->maximum());

    // 设置标签栏仅横向溢出时，纵向滚轮也应能访问后面的标签。
    content->resize(900, 100);
    QTRY_COMPARE(y->maximum(), 0);
    x->setValue(0);
    QWheelEvent wheel({}, {}, {}, QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                      Qt::ScrollUpdate, false);
    QApplication::sendEvent(area.viewport(), &wheel);
    QTRY_VERIFY(x->value() > 0);
    QVERIFY(!x->isVisible() && !y->isVisible());
}

int main(int argc, char **argv)
{
    QTemporaryDir temporary;
    if (!temporary.isValid())
        return 1;
    qputenv("XDG_CONFIG_HOME", temporary.path().toUtf8());
    qputenv("XDG_DATA_HOME", temporary.path().toUtf8());
    QApplication app(argc, argv);
    app.setApplicationName("NekoMusicResponsivenessTest");
    app.setOrganizationName("NekoMusicTests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
    nekoInstallSmoothScroll(app);
    ResponsivenessTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "responsiveness.moc"
