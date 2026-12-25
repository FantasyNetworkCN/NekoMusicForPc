/**
 * @file mainwindow.cpp
 * @brief 主窗口实现 — 浮层玻璃布局
 *
 * 雾面侧栏 + 清晰内容区 + 悬浮播放器；背景统一缓存。
 */

#include "mainwindow.h"
#include "ui/titlebar.h"
#include "ui/sidebar.h"
#include "ui/homepage.h"
#include "ui/settingspage.h"
#include "ui/favoritespage.h"
#include "ui/recentpage.h"
#include "ui/downloadpage.h"
#include "ui/playerbar.h"
#include "ui/logindialog.h"
#include "ui/musiclistpage.h"
#include "ui/playerpage.h"
#include "ui/playlistdetailpage.h"
#include "ui/searchpage.h"
#include "ui/artistdetailpage.h"
#include "ui/vippage.h"
#include "ui/addtoplaylistdialog.h"
#include "ui/neteaseimportdialog.h"
#include "ui/qqimportdialog.h"
#include "ui/kugouimportdialog.h"
#include "ui/qishuiimportdialog.h"
#include "ui/playlistpanel.h"
#include "ui/commentpanel.h"
#include "ui/notificationpanel.h"
#include "ui/toast.h"
#include "ui/updatedialog.h"
#include "ui/defaultmusicplayerdialog.h"
#include "ui/searchpage.h"
#include "ui/desktoplrc.h"
#include "ui/stemmixerdialog.h"
#include <QSettings>
#include <QUrlQuery>
#include <QSet>
#include <QPointer>
#include "core/playerengine.h"
#include "core/mcpserver.h"
#include "core/mcpbridge.h"
#include "core/i18n.h"
#include "core/discordpresence.h"
#include "core/apiclient.h"
#include "core/httpprotocollabel.h"
#include "core/musicdownloader.h"
#include "core/musicurlresolver.h"
#include "core/musicdownloadmanager.h"
#include "core/notificationcenter.h"
#include "core/systemnotifier.h"
#include "core/linuxtmpfscache.h"
#include "core/usermanager.h"
#include "core/playlistdb.h"
#include "core/landevicemanager.h"
#include "core/playlistmanager.h"
#include "core/updatechecker.h"
#include "theme/theme.h"
#include "theme/thememanager.h"
#include "ui/glasspaint.h"
#include "ui/glasswidget.h"
#include "ui/liquidglass.h"
#include "core/appearancesettings.h"
#include "version.h"
#include "core/systemmediacontroller.h"
#include "core/localmusicmeta.h"
#include "core/defaultmusicappchecker.h"
#include "core/appshortcuts.h"
#include "core/applog.h"
#include "core/globalshortcutcontroller.h"
#include "core/micsynccontroller.h"
#include "core/shellbackdropsettings.h"
#include "core/togetherroomclient.h"

#include <QApplication>
#include <QClipboard>
#include <QGuiApplication>
#include <QPointer>
#include <QMouseEvent>
#include <QWindow>
#include <QPainter>
#include <QList>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QEasingCurve>
#include <QtConcurrent>
#include <functional>

namespace {

/** 抽屉遮罩：高斯模糊 + 轻微压暗，淡入淡出（对齐 SPlayer backdrop-filter） */
class PlaylistDrawerScrim final : public QWidget {
public:
    explicit PlaylistDrawerScrim(QWidget *parent = nullptr) : QWidget(parent)
    {
        setAttribute(Qt::WA_StyledBackground, true);
        setCursor(Qt::ArrowCursor);
        m_opacityFx = new QGraphicsOpacityEffect(this);
        m_opacityFx->setOpacity(0.0);
        setGraphicsEffect(m_opacityFx);
        connect(&AppearanceSettings::instance(), &AppearanceSettings::liquidGlassProgressChanged,
                this, [this]() { update(); });
        hide();
    }

    std::function<void()> onClicked;

    void setFullPlayerMode(bool on)
    {
        if (m_fullPlayerMode == on)
            return;
        m_fullPlayerMode = on;
        update();
    }

    void refreshBackdrop(QWidget *host, PlaylistPanel *drawerPanel)
    {
        if (!host)
            return;
        const auto &appearance = AppearanceSettings::instance();
        const bool hasGlass = appearance.liquidGlassEnabled() || appearance.liquidGlassProgress() > 0;
        if (appearance.liquidGlassEnabled() && drawerPanel) {
            const QRect area = host->rect().adjusted(
                qMax(0, host->width() - drawerPanel->width() - LiquidGlass::kCaptureMargin),
                0, 0, 0);
            const QImage frame = LiquidGlass::capture(host, area, this);
            drawerPanel->setLiquidGlassBackdrop(frame, area);
            update();
            return;
        }
        if (!hasGlass && drawerPanel)
            drawerPanel->setLiquidGlassBackdrop({}, {});
        const qreal blurRadius = m_fullPlayerMode ? 80.0 : 48.0;
        const auto frame = QPixmap::fromImage(LiquidGlass::capture(host, host->rect(), this));
        m_blurPixmap = GlassPaint::blurredPixmap(frame, host->size(), blurRadius);
        update();
    }

    void fadeIn(int durationMs = Theme::kAnimNormal)
    {
        stopFadeAnim();
        m_opacityFx->setOpacity(0.0);
        show();
        m_fadeAnim = new QPropertyAnimation(m_opacityFx, "opacity", this);
        m_fadeAnim->setDuration(durationMs);
        m_fadeAnim->setStartValue(0.0);
        m_fadeAnim->setEndValue(1.0);
        m_fadeAnim->setEasingCurve(QEasingCurve::OutCubic);
        connect(m_fadeAnim.data(), &QPropertyAnimation::finished, this,
                [this]() { m_fadeAnim = nullptr; });
        m_fadeAnim->start(QAbstractAnimation::DeleteWhenStopped);
    }

    void fadeOut(int durationMs = Theme::kAnimNormal)
    {
        stopFadeAnim();
        if (!isVisible()) {
            m_opacityFx->setOpacity(0.0);
            return;
        }
        m_fadeAnim = new QPropertyAnimation(m_opacityFx, "opacity", this);
        m_fadeAnim->setDuration(durationMs);
        m_fadeAnim->setStartValue(m_opacityFx->opacity());
        m_fadeAnim->setEndValue(0.0);
        m_fadeAnim->setEasingCurve(QEasingCurve::InCubic);
        connect(m_fadeAnim.data(), &QPropertyAnimation::finished, this, [this]() {
            m_fadeAnim = nullptr;
            hide();
            m_opacityFx->setOpacity(0.0);
        });
        m_fadeAnim->start(QAbstractAnimation::DeleteWhenStopped);
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        Q_UNUSED(event);
        QPainter p(this);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        const qreal progress = AppearanceSettings::instance().liquidGlassProgress();
        if (progress > 0)
            p.fillRect(rect(), QColor(0, 0, 0, m_fullPlayerMode ? 25 : 62));
        if (progress >= 1)
            return;
        p.setOpacity(1 - progress);
        if (!m_blurPixmap.isNull())
            p.drawPixmap(rect(), m_blurPixmap);
        else if (!m_fullPlayerMode)
            p.fillRect(rect(), QColor(36, 36, 36, 220));
        // 主界面：blur + 轻压暗；播放页：仅 blur（SPlayer .full-player background transparent）
        if (!m_fullPlayerMode)
            p.fillRect(rect(), QColor(0, 0, 0, 72));
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (onClicked)
            onClicked();
        event->accept();
    }

private:
    void stopFadeAnim()
    {
        if (m_fadeAnim.isNull())
            return;
        // DeleteWhenStopped：stop() 之后 Qt 会负责销毁，不需要（也不能）再 deleteLater
        m_fadeAnim->stop();
        m_fadeAnim = nullptr;
    }

    QPixmap m_blurPixmap;
    bool m_fullPlayerMode = false;
    QGraphicsOpacityEffect *m_opacityFx = nullptr;
    // QPointer：动画在 DeleteWhenStopped 下由 Qt 自行回收，裸指针会悬垂
    QPointer<QPropertyAnimation> m_fadeAnim;
};

/** 铺满 centralWidget 的整窗底图（含首页） */
class AppShellBackdrop final : public QWidget {
public:
    explicit AppShellBackdrop(MainWindow *main, QWidget *parent)
        : QWidget(parent)
        , m_main(main)
    {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAutoFillBackground(false);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        if (!m_main)
            return;
        QPainter p(this);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        m_main->paintShellBackdrop(p, rect());
    }

private:
    MainWindow *m_main = nullptr;
};

constexpr int kFramelessResizeMargin = 8;

Qt::Edges framelessResizeEdgesAt(const QWidget *win, const QPoint &globalPos)
{
    if (!win || win->isMaximized())
        return {};
    const QRect g = win->frameGeometry();
    Qt::Edges edges;
    if (globalPos.x() - g.left() < kFramelessResizeMargin)
        edges |= Qt::LeftEdge;
    if (g.right() - globalPos.x() < kFramelessResizeMargin)
        edges |= Qt::RightEdge;
    if (globalPos.y() - g.top() < kFramelessResizeMargin)
        edges |= Qt::TopEdge;
    if (g.bottom() - globalPos.y() < kFramelessResizeMargin)
        edges |= Qt::BottomEdge;
    return edges;
}

Qt::CursorShape cursorForResizeEdges(Qt::Edges edges)
{
    const bool left = edges.testFlag(Qt::LeftEdge);
    const bool right = edges.testFlag(Qt::RightEdge);
    const bool top = edges.testFlag(Qt::TopEdge);
    const bool bottom = edges.testFlag(Qt::BottomEdge);
    if ((left && top) || (right && bottom))
        return Qt::SizeFDiagCursor;
    if ((right && top) || (left && bottom))
        return Qt::SizeBDiagCursor;
    if (left || right)
        return Qt::SizeHorCursor;
    if (top || bottom)
        return Qt::SizeVerCursor;
    return Qt::ArrowCursor;
}

} // namespace
#include <QPointer>
#include <QDebug>
#include "ui/lineinputdialog.h"
#include <QTimer>
#include <QElapsedTimer>
#include <memory>

#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QPainter>
#include <QFile>
#include <QFileInfo>
#include <QPropertyAnimation>
#include <QEasingCurve>
#include <QGraphicsOpacityEffect>
#include <QCloseEvent>
#include <QFileOpenEvent>
#include <QAction>
#include <QUrl>
#include <QSystemTrayIcon>
#include <QMenu>
#include "core/nekonetworkaccessmanager.h"
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCheckBox>
#include <QAbstractButton>

namespace {
/** 单次远程起播：超过此时长仍未进入 Playing 则计一次失败并重试（最多 3 次）。 */
constexpr int kStreamReadyTimeoutMs = 12000;
constexpr int kStreamRetryDelayMs = 350;
/** 起播稳定后再后台缓存，避免与 QMediaPlayer 并行拉同一 URL 触发服务端断流 */
constexpr int kBgCacheDelayMs = 2500;
/** 断流后若 .part 已达此大小则改播本地部分文件 */
constexpr qint64 kMinPartResumeBytes = 512 * 1024;

bool isRecoverablePlaybackError(const QString &err)
{
    const QString e = err.toLower();
    return e.contains(QStringLiteral("demux"))
        || e.contains(QStringLiteral("failed"))
        || e.contains(QStringLiteral("input/output"))
        || e.contains(QStringLiteral("resource error"))
        || e.contains(QStringLiteral("network"));
}

QString buildShareClipboardText(const MusicInfo &m)
{
    I18n &i18n = I18n::instance();
    const QString title = m.title.isEmpty() ? i18n.tr(QStringLiteral("unknown")) : m.title;
    const QString artist = m.artist.isEmpty() ? i18n.tr(QStringLiteral("unknown")) : m.artist;
    const QString link = m.isLocalFile()
        ? QUrl::fromLocalFile(m.localPath).toString()
        : QStringLiteral("%1/detail/%2").arg(QString::fromUtf8(Theme::kApiBase)).arg(m.id);

    QString t;
    if (m.isLocalFile())
        t += i18n.tr(QStringLiteral("shareClipboardHeaderLocal"));
    else
        t += i18n.tr(QStringLiteral("shareClipboardHeaderOnline"));
    t += QStringLiteral("\n\n");
    t += i18n.tr(QStringLiteral("shareClipboardTrack")).arg(title);
    t += QStringLiteral("\n");
    t += i18n.tr(QStringLiteral("shareClipboardArtist")).arg(artist);
    t += QStringLiteral("\n");
    if (!m.album.isEmpty()) {
        t += i18n.tr(QStringLiteral("shareClipboardAlbum")).arg(m.album);
        t += QStringLiteral("\n");
    }
    t += QStringLiteral("\n");
    if (m.isLocalFile())
        t += i18n.tr(QStringLiteral("shareClipboardPromoLocal"));
    else
        t += i18n.tr(QStringLiteral("shareClipboardPromo"));
    t += QStringLiteral("\n\n");
    t += (m.isLocalFile() ? i18n.tr(QStringLiteral("shareClipboardLinkLocal"))
                          : i18n.tr(QStringLiteral("shareClipboardLinkOnline")));
    t += QStringLiteral("\n");
    t += link;
    t += QStringLiteral("\n");
    return t;
}

MusicInfo musicInfoFromTogetherItem(const QVariantMap &item)
{
    const QVariantMap track = item.value(QStringLiteral("track")).toMap();
    MusicInfo info;
    info.id = track.value(QStringLiteral("id")).toInt();
    info.title = track.value(QStringLiteral("title")).toString();
    info.artist = track.value(QStringLiteral("artist")).toString();
    info.album = track.value(QStringLiteral("album")).toString();
    info.duration = track.value(QStringLiteral("duration")).toInt();
    info.maxQuality = track.value(QStringLiteral("maxQuality")).toString();
    if (info.id > 0) {
        info.coverUrl = QString::fromUtf8("%1/api/music/cover/%2")
                            .arg(QString::fromUtf8(Theme::kApiBase))
                            .arg(info.id);
    }
    return info;
}

} // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent)
{
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_TranslucentBackground, false);
    setAutoFillBackground(false);

    setWindowIcon(QIcon(QStringLiteral(":/icons/app.png")));
    QElapsedTimer ctorTimer;
    ctorTimer.start();
    auto ctorLog = [&ctorTimer](const char *step) {
        qInfo().noquote() << QStringLiteral("[Startup] %1 用时 %2")
                                 .arg(QString::fromLatin1(step), QString::number(ctorTimer.elapsed()));
        ctorTimer.restart();
    };
    m_engine = new PlayerEngine(this);
    m_downloader = &MusicDownloader::instance();
    m_together = &TogetherRoomClient::instance();
    setupUi();
    if (StemMixerDialog::enabledPreference())
        ensureStemMixer();
    m_playabilityTimer = new QTimer(this);
    m_playabilityTimer->setInterval(10000);
    connect(m_playabilityTimer, &QTimer::timeout,
            this, &MainWindow::checkCurrentTrackPlayability);
    m_playabilityTimer->start();
    ctorLog("setupUi");
    setupMcpServer();
    ctorLog("setupMcpServer");
    loadStyleSheet();
    ctorLog("loadStyleSheet");
    AppShortcuts::instance().load();
    GlobalShortcutController::instance().installFallback(this);
    ctorLog("快捷键");
    setupKeyboardShortcuts();
    createTrayIcon();
    ctorLog("托盘/键盘");

    m_systemMedia = new SystemMediaController(this);
    m_systemMedia->setHostWindow(this);
    m_systemMedia->setPlayerEngine(m_engine);
    connect(m_systemMedia, &SystemMediaController::raiseRequested, this, &MainWindow::onTrayShow);
    connect(m_systemMedia, &SystemMediaController::quitRequested, qApp, &QApplication::quit);
    connect(m_systemMedia, &SystemMediaController::nextRequested, this, &MainWindow::playNext);
    connect(m_systemMedia, &SystemMediaController::previousRequested, this, &MainWindow::playPrevious);
    connect(m_systemMedia, &SystemMediaController::playPauseRequested, this, &MainWindow::togglePlaybackForSystemUi);
    connect(m_systemMedia, &SystemMediaController::playRequested, this, &MainWindow::resumePlaybackForSystemUi);
    connect(m_systemMedia, &SystemMediaController::pauseRequested, this, &MainWindow::pausePlaybackForSystemUi);
    connect(m_systemMedia, &SystemMediaController::stopRequested, this, [this]() {
        if (m_together && m_together->isActive())
            m_together->pause();
        else if (m_engine)
            m_engine->stop();
    });
    connect(m_systemMedia, &SystemMediaController::seekRelativeUs, this, [this](qint64 us) {
        if (!m_engine)
            return;
        qint64 ms = m_engine->position() + us / 1000;
        if (ms < 0)
            ms = 0;
        seekPlaybackForUi(ms);
    });
    connect(m_systemMedia, &SystemMediaController::seekAbsoluteUs, this, [this](qint64 us) {
        if (!m_engine)
            return;
        qint64 ms = us / 1000;
        if (ms < 0)
            ms = 0;
        seekPlaybackForUi(ms);
    });
    connect(m_systemMedia, &SystemMediaController::loopStatusSetRequested, this, [this](const QString &status) {
        if (m_together && m_together->isActive()) {
            m_together->setPlayMode(status == QStringLiteral("Track")
                                        ? QStringLiteral("single_repeat")
                                        : QStringLiteral("list_repeat"));
            return;
        }
        auto &mgr = PlaylistManager::instance();
        if (status == QStringLiteral("Track"))
            mgr.setPlayMode(QStringLiteral("single"));
        else if (status == QStringLiteral("Playlist"))
            mgr.setPlayMode(QStringLiteral("list"));
        else
            mgr.setPlayMode(mgr.playMode() == QStringLiteral("random") ? QStringLiteral("list")
                                                                       : mgr.playMode());
        syncPlayModeUi();
        refreshSystemMediaIntegration();
    });
    connect(m_systemMedia, &SystemMediaController::shuffleSetRequested, this, [this](bool shuffle) {
        if (m_together && m_together->isActive()) {
            m_together->setPlayMode(shuffle ? QStringLiteral("shuffle")
                                            : QStringLiteral("list_repeat"));
            return;
        }
        auto &mgr = PlaylistManager::instance();
        if (shuffle)
            mgr.setPlayMode(QStringLiteral("random"));
        else if (mgr.playMode() == QStringLiteral("random"))
            mgr.setPlayMode(QStringLiteral("list"));
        syncPlayModeUi();
        refreshSystemMediaIntegration();
    });
    connect(m_systemMedia, &SystemMediaController::volumeSetByOs, this, [this](double v) {
        if (m_engine)
            m_engine->setVolume(static_cast<float>(v));
    });
    connect(m_engine, &PlayerEngine::stateChanged, this, &MainWindow::refreshSystemMediaIntegration);
    connect(m_engine, &PlayerEngine::mediaPlaybackStateChanged, this, &MainWindow::refreshSystemMediaIntegration);
    connect(m_engine, &PlayerEngine::fadeComplete, this, &MainWindow::refreshSystemMediaIntegration);
    connect(m_engine, &PlayerEngine::durationChanged, this, &MainWindow::refreshSystemMediaIntegration);
    connect(m_engine, &PlayerEngine::positionChanged, m_systemMedia, &SystemMediaController::onPositionMsChanged);
    connect(&PlaylistManager::instance(), &PlaylistManager::playlistChanged, this, &MainWindow::refreshSystemMediaIntegration);
    connect(&PlaylistManager::instance(), &PlaylistManager::playModeChanged, this, [this](const QString &) {
        refreshSystemMediaIntegration();
        syncPlayModeUi();
    });
    connect(m_engine, &PlayerEngine::volumeChanged, m_systemMedia,
            &SystemMediaController::syncVolumeFromEngine);
    refreshSystemMediaIntegration();

    auto &discordPresence = DiscordPresence::instance();
    connect(m_engine, &PlayerEngine::stateChanged, this, &MainWindow::refreshDiscordPresence);
    connect(m_engine, &PlayerEngine::mediaPlaybackStateChanged, this,
            &MainWindow::refreshDiscordPresence);
    connect(m_engine, &PlayerEngine::fadeComplete, this, &MainWindow::refreshDiscordPresence);
    connect(m_engine, &PlayerEngine::currentMusicChanged, this,
            &MainWindow::refreshDiscordPresence);
    connect(m_engine, &PlayerEngine::musicStarted, this, &MainWindow::refreshDiscordPresence);
    connect(m_engine, &PlayerEngine::durationChanged, this, &MainWindow::refreshDiscordPresence);
    connect(m_engine, &PlayerEngine::positionChanged, &discordPresence,
            &DiscordPresence::onPositionMsChanged);
    connect(&PlaylistManager::instance(), &PlaylistManager::playlistChanged, this,
            &MainWindow::refreshDiscordPresence);
    connect(&PlaylistManager::instance(), &PlaylistManager::currentIndexChanged, this,
            &MainWindow::refreshDiscordPresence);
    connect(&PlaylistManager::instance(), &PlaylistManager::playModeChanged, this,
            [this](const QString &) { refreshDiscordPresence(); });
    connect(m_together, &TogetherRoomClient::stateChanged, this,
            &MainWindow::refreshDiscordPresence);
    connect(m_together, &TogetherRoomClient::playbackChanged, this,
            &MainWindow::refreshDiscordPresence);
    connect(m_together, &TogetherRoomClient::activeChanged, this,
            [this](bool) { refreshDiscordPresence(); });
    refreshDiscordPresence();

    // 连接主题变化信号
    connect(&Theme::ThemeManager::instance(), &Theme::ThemeManager::themeChanged,
            this, &MainWindow::applyTheme);
    m_shellBackdropRebuildTimer = new QTimer(this);
    m_shellBackdropRebuildTimer->setSingleShot(true);
    connect(m_shellBackdropRebuildTimer, &QTimer::timeout, this, &MainWindow::rebuildShellBackdropCache);
    connect(&ShellBackdropSettings::instance(), &ShellBackdropSettings::changed, this, [this]() {
        m_shellBackdropCache = QPixmap();
        m_shellLiquidBackdropCache = QPixmap();
        m_shellBackdropCacheSize = QSize();
        scheduleShellBackdropRebuild(0);
        updateChromeForShellBackdrop();
    });
    connect(&AppearanceSettings::instance(), &AppearanceSettings::liquidGlassChanged,
            this, [this](bool enabled) {
                if (enabled)
                    rebuildShellBackdropCache();
                if (m_playlistScrim && m_playlistPanel && m_playlistPanel->isDrawerOpen()) {
                    static_cast<PlaylistDrawerScrim *>(m_playlistScrim)
                        ->refreshBackdrop(playlistDrawerHost(), m_playlistPanel);
                    if (enabled && m_playerPageVisible)
                        m_playlistGlassRefresh->start();
                    else
                        m_playlistGlassRefresh->stop();
                }
            });
    connect(&AppearanceSettings::instance(), &AppearanceSettings::liquidGlassProgressChanged,
            this, [this](qreal progress) {
                m_shellBackdrop->update();
                if (progress <= 0 && !AppearanceSettings::instance().liquidGlassEnabled()) {
                    m_shellLiquidBackdropCache = QPixmap();
                    setProperty("nekoLiquidBackdrop", QPixmap());
                    if (m_playlistPanel)
                        m_playlistPanel->setLiquidGlassBackdrop({}, {});
                }
            });

    setWindowTitle(QStringLiteral("NekoMusic"));
    resize(1200, 800);
    setMinimumSize(960, 640);
    scheduleShellBackdropRebuild(0);

    qApp->installEventFilter(this);

    // 启动后自动检查更新；发现新版本会直接弹窗询问，并异步加载 GitHub 更新日志。
    QTimer::singleShot(1800, this, [this]() { checkForUpdates(false); });
    QTimer::singleShot(6000, this, [this]() { maybePromptDefaultMusicPlayer(); });
}

MainWindow::~MainWindow()
{
    qApp->removeEventFilter(this);
    while (QApplication::overrideCursor())
        QApplication::restoreOverrideCursor();

    // 清理下载器连接
    disconnectDownloader();
    // 先结束分轨会话，再由窗口析构播放器和网络客户端。
    delete m_stemMixerDialog;
    m_stemMixerDialog = nullptr;

    if (m_desktopLrc) {
        m_desktopLrc->hide();
        delete m_desktopLrc;
        m_desktopLrc = nullptr;
    }

    // 清理托盘图标
    if (m_trayIcon) {
        m_trayIcon->hide();
        delete m_trayIcon;
    }
}

void MainWindow::setupUi()
{
    auto *central = new QWidget(this);
    central->setObjectName("centralWidget");
    central->setAutoFillBackground(false);
    setCentralWidget(central);

    m_shellBackdrop = new AppShellBackdrop(this, central);
    m_shellBackdrop->setObjectName(QStringLiteral("shellBackdrop"));
    m_shellBackdrop->lower();

    auto *mainV = new QVBoxLayout(central);
    mainV->setContentsMargins(12, 12, 12, 12);
    mainV->setSpacing(14);

    // 中间区域：侧栏（全高）+ 内容列（顶栏 + 页面）
    m_midWidget = new QWidget(this);
    m_midWidget->setObjectName("midWidget");
    m_midWidget->setAttribute(Qt::WA_StyledBackground, true);
    auto *midH = new QHBoxLayout(m_midWidget);
    midH->setContentsMargins(0, 0, 0, 0);
    midH->setSpacing(8);

    m_apiClient = new ApiClient(this);
    m_sidebar = new Sidebar(m_apiClient, this);
    midH->addWidget(m_sidebar);

    m_contentColumn = new QWidget(m_midWidget);
    m_contentColumn->setObjectName("contentColumn");
    auto *contentCol = m_contentColumn;
    auto *contentV = new QVBoxLayout(contentCol);
    contentV->setContentsMargins(0, 0, 0, 0);
    contentV->setSpacing(0);

    m_titleBar = new TitleBar(contentCol);
    contentV->addWidget(m_titleBar);

    m_stack = new QStackedWidget(contentCol);
    m_stack->setObjectName("pageStack");
    // 逐页计时：开机慢主要卡在这一段（实测 4.8 秒才建完），先把耗时打出来再决定哪些改懒加载。
    QElapsedTimer pageTimer;
    pageTimer.start();
    auto logPage = [&pageTimer](const char *label) {
        const qint64 ms = pageTimer.elapsed();
        pageTimer.restart();
        if (ms >= 20)
            qInfo().noquote() << QStringLiteral("[Startup] 建页 %1 用时 %2")
                                     .arg(QString::fromLatin1(label), QString::number(ms));
    };
    m_homePage = new HomePage(m_apiClient, this);
    logPage("HomePage");
    m_settingsPage = new SettingsPage(m_apiClient, this);
    logPage("SettingsPage");
    m_favoritesPage = new FavoritesPage(m_apiClient, this);
    logPage("FavoritesPage");
    m_recentPage = new RecentPage(this);
    logPage("RecentPage");
    m_downloadPage = new DownloadPage(this);
    logPage("DownloadPage");
    MusicDownloadManager::instance().setApiClient(m_apiClient);
    m_hotMusicPage = new MusicListPage(MusicListPage::Hot, this);
    logPage("HotMusicPage");
    m_latestMusicPage = new MusicListPage(MusicListPage::Latest, this);
    logPage("LatestMusicPage");
    m_dailyMusicPage = new MusicListPage(MusicListPage::Daily, this);
    logPage("DailyMusicPage");
    m_playlistDetailPage = new PlaylistDetailPage(m_apiClient, this);
    logPage("PlaylistDetailPage");
    m_searchPage = new SearchPage(m_apiClient, this);
    logPage("SearchPage");
    m_artistDetailPage = new ArtistDetailPage(this);
    logPage("ArtistDetailPage");
    m_vipPage = new VipPage(m_apiClient, this);
    logPage("VipPage");
    m_stack->addWidget(m_homePage);
    m_stack->addWidget(m_settingsPage);
    m_stack->addWidget(m_favoritesPage);
    m_stack->addWidget(m_recentPage);
    m_stack->addWidget(m_downloadPage);
    m_stack->addWidget(m_hotMusicPage);
    m_stack->addWidget(m_latestMusicPage);
    m_stack->addWidget(m_dailyMusicPage);
    m_stack->addWidget(m_playlistDetailPage);
    m_stack->addWidget(m_searchPage);
    m_stack->addWidget(m_artistDetailPage);
    m_stack->addWidget(m_vipPage);
    contentV->addWidget(m_stack, 1);
    midH->addWidget(contentCol, 1);

    mainV->addWidget(m_midWidget, 1);

    // 播放栏（横跨整个窗口底部）
    m_playerBar = new PlayerBar(m_engine, this);
    mainV->addWidget(m_playerBar);
    connect(m_playerBar, &PlayerBar::volumeSettingsClicked, this, &MainWindow::openStemMixer);
    logPage("PlayerBar");

    // 播放页面 — 全屏覆盖层（覆盖侧边栏和标题栏，不覆盖播放栏）
    m_playerPage = new PlayerPage(m_engine, m_apiClient, m_midWidget);
    connect(m_playerPage, &PlayerPage::volumeSettingsClicked, this, &MainWindow::openStemMixer);
    m_playerPage->hide();
    logPage("PlayerPage");

    // 播放队列抽屉：贴窗口右缘滑入，层级盖住底栏播放器（对齐 SPlayer n-drawer）
    m_commentPanel = new CommentPanel(m_apiClient, central);
    connect(m_commentPanel, &CommentPanel::hideRequested, this, &MainWindow::hideCommentDrawer);
    connect(m_commentPanel, &CommentPanel::commentCountChanged, this, [this](int count) {
        if (m_playerPage)
            m_playerPage->setCommentCount(count);
    });
    // 切歌时抽屉若开着，自动加载新歌曲的评论（同一首歌暂停/继续不会重复请求）
    connect(m_engine, &PlayerEngine::musicStarted, this, [this](const MusicInfo &music) {
        if (m_commentPanel && m_commentPanel->isDrawerOpen())
            m_commentPanel->showMusicComments(music.id);
    });

    m_playlistPanel = new PlaylistPanel(central);
    m_playlistScrim = new PlaylistDrawerScrim(central);
    logPage("PlaylistPanel/Scrim");

    // 消息中心抽屉：铃铛入口在标题栏，实时增量由 SSE 推送（未读数不做轮询）
    m_notificationPanel = new NotificationPanel(m_apiClient, central);
    logPage("NotificationPanel");
    connect(m_notificationPanel, &NotificationPanel::hideRequested, this,
            &MainWindow::hideNotificationDrawer);
    connect(m_notificationPanel, &NotificationPanel::messageActivated, this,
            &MainWindow::openNotificationTarget);
    NotificationCenter::instance().setApiClient(m_apiClient);
    connect(&NotificationCenter::instance(), &NotificationCenter::unreadChanged, m_titleBar,
            &TitleBar::setUnreadCount);
    connect(&NotificationCenter::instance(), &NotificationCenter::messageReceived, this,
            &MainWindow::showSystemNotification);
    connect(&NotificationCenter::instance(), &NotificationCenter::missedMessages, this,
            &MainWindow::showMissedNotifications);
    connect(&SystemNotifier::instance(), &SystemNotifier::clicked, this,
            &MainWindow::onSystemNotificationClicked);
    static_cast<PlaylistDrawerScrim *>(m_playlistScrim)->onClicked = [this]() { hidePlaylistDrawer(); };
    connect(m_playlistPanel, &PlaylistPanel::hideRequested, this, &MainWindow::hidePlaylistDrawer);
    connect(m_playlistPanel, &PlaylistPanel::drawerClosed, this, [this]() {
        m_playlistPanel->setLiquidGlassBackdrop({}, {});
        if (m_playerBar)
            m_playerBar->setFloatingProgressSuppressed(false);
    });
    auto *liquidGlassRefresh = new QTimer(m_playlistPanel);
    liquidGlassRefresh->setInterval(80);
    connect(liquidGlassRefresh, &QTimer::timeout, this, [this]() {
        if (m_playerPageVisible && m_engine->playbackState() == PlayerEngine::Playing
            && AppearanceSettings::instance().liquidGlassEnabled()) {
            static_cast<PlaylistDrawerScrim *>(m_playlistScrim)
                ->refreshBackdrop(playlistDrawerHost(), m_playlistPanel);
        }
    });
    connect(m_playlistPanel, &PlaylistPanel::drawerClosed, liquidGlassRefresh, &QTimer::stop);
    m_playlistGlassRefresh = liquidGlassRefresh;

    // 一起听会话：实时状态只驱动现有播放栏 / 播放页 / 播放队列抽屉，不新开房间页。
    m_togetherSyncTimer = new QTimer(this);
    m_togetherSyncTimer->setInterval(1500);
    connect(m_togetherSyncTimer, &QTimer::timeout, this, &MainWindow::applyTogetherPlayback);
    connect(m_together, &TogetherRoomClient::stateChanged, this, [this]() {
        syncTogetherUi();
        applyTogetherPlayback();
    });
    connect(m_together, &TogetherRoomClient::playbackChanged, this,
            &MainWindow::applyTogetherPlayback);
    connect(m_together, &TogetherRoomClient::activeChanged, this, [this](bool active) {
        syncTogetherUi();
        if (active) {
            m_togetherSyncTimer->start();
            Toast::show(this, QStringLiteral("已加入一起听房间"), Toast::Success);
        } else {
            m_togetherSyncTimer->stop();
        }
    });
    connect(m_together, &TogetherRoomClient::connectionChanged, this, [this](bool connected) {
        Q_UNUSED(connected);
        syncTogetherUi();
    });
    connect(m_together, &TogetherRoomClient::roomUrlReady, this, [this](const QString &url) {
        QApplication::clipboard()->setText(url);
        Toast::show(this, QStringLiteral("一起听房间已创建，链接已复制"), Toast::Success, 5200);
    });
    connect(m_together, &TogetherRoomClient::errorOccurred, this, [this](const QString &message) {
        Toast::show(this, message.isEmpty() ? QStringLiteral("一起听操作失败") : message,
                    Toast::Error, 5200);
    });
    connect(m_together, &TogetherRoomClient::roomClosed, this, [this]() {
        Toast::show(this, QStringLiteral("一起听房间已关闭"), Toast::Info);
        syncTogetherUi();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
        if (m_together && m_together->isActive())
            m_together->leaveRoom();
    });

    // 加载播放队列
    PlaylistManager::instance().load();
    LanDeviceManager::instance().setPlayerEngine(m_engine);
    connect(&LanDeviceManager::instance(), &LanDeviceManager::deviceDiscovered, this,
            [this](const QString &deviceName) {
        const QString name = deviceName.trimmed().isEmpty()
            ? I18n::instance().tr(QStringLiteral("unknown"))
            : deviceName.trimmed();
        Toast::show(this,
                    QStringLiteral("已连接到%1").arg(name),
                    Toast::Success);
    });
    connect(&LanDeviceManager::instance(), &LanDeviceManager::deviceDisconnected, this,
            [this](const QString &deviceName) {
        const QString name = deviceName.trimmed().isEmpty()
            ? I18n::instance().tr(QStringLiteral("unknown"))
            : deviceName.trimmed();
        Toast::show(this,
                    QStringLiteral("已断开与%1的连接").arg(name),
                    Toast::Info);
    });
    LanDeviceManager::instance().start();

#ifdef Q_OS_LINUX
    LinuxTmpfsCache::runStartupMaintenance();
#endif
    MusicDownloader::purgeLegacyMd5CacheFiles();

    // 恢复上次播放的音乐
    if (PlaylistManager::instance().hasLastPlayed()) {
        auto lastMusic = PlaylistManager::instance().lastPlayedMusic();
        m_playerBar->setCurrentMusicId(lastMusic.id);
        m_playerBar->setSongInfo(lastMusic.title, lastMusic.artist, lastMusic.coverUrl);
        m_playerPage->setMusicInfo(lastMusic.id, lastMusic.title, lastMusic.artist, lastMusic.album, lastMusic.coverUrl);
        m_playerPage->loadLyricsForTrack(lastMusic);
        m_engine->setCurrentMusic(lastMusic);

        // 检查收藏状态（loadFavoritesCache 会在之后异步更新，但这里先设置初始状态）
        bool isFavorited = checkIsFavorited(lastMusic.id);
        m_playerBar->setFavoriteStatus(isFavorited);
        if (m_playerPage)
            m_playerPage->setFavoriteStatus(isFavorited);

        // 与点歌一致：远程起播 + 并行写缓存；外部文件则直接本地起播；起播后暂停等待用户操作
        disconnectDownloader();
        const quint64 restoreSeq = m_enginePlaySeq;
        m_playerBar->setLoading(true);
        if (lastMusic.isLocalFile()) {
            QTimer::singleShot(0, this, [this, lastMusic, restoreSeq]() {
                if (restoreSeq != m_enginePlaySeq)
                    return;
                cancelStreamWatch();
                m_streamRetryActive = false;
                m_playerBar->setLoading(false);
                m_engine->play(QUrl::fromLocalFile(lastMusic.localPath));
                QTimer::singleShot(80, this, [this]() { m_engine->pause(); });
            });
        } else {
            const QUrl url(QString::fromUtf8("%1/api/music/file/%2")
                               .arg(QString::fromUtf8(Theme::kApiBase))
                               .arg(lastMusic.id));
            // 略延迟远程起播：窗口 show 与 PipeWire/FFmpeg 设备就绪后再拉流，降低偶发 SIGSEGV 风险
            QTimer::singleShot(120, this, [this, lastMusic, restoreSeq, url]() {
                if (restoreSeq != m_enginePlaySeq)
                    return;
                startRemotePlaybackWithBackgroundCache(lastMusic.id, restoreSeq, url, true);
            });
        }
    }

    // 连接导航
    connect(m_sidebar, &Sidebar::navigationRequested, this, [this](const QString &key) {
        if (key == "home") switchPage(m_homePage);
        else if (key == "favorites") {
            m_favoritesPage->refresh();
            switchPage(m_favoritesPage);
        }
        else if (key == "recent") {
            syncListPageFavoriteIds();
            m_recentPage->refresh();
            switchPage(m_recentPage);
        }
        else if (key == "downloads") {
            syncListPageFavoriteIds();
            m_downloadPage->refresh();
            switchPage(m_downloadPage);
        }
        else if (key == "search") switchPage(m_searchPage);
        else if (key == "settings") switchPage(m_settingsPage);
    });
    connect(m_favoritesPage, &FavoritesPage::playRequested, this, &MainWindow::playMusicById);
    connect(m_favoritesPage, &FavoritesPage::unfavoriteRequested, this, &MainWindow::toggleFavorite);
    connect(m_favoritesPage, &FavoritesPage::playPauseRequested, this, &MainWindow::togglePlaybackForSystemUi);
    connect(m_favoritesPage, &FavoritesPage::playAllRequested, this, [this](const QList<MusicInfo> &results) {
        playAllMusic(results);
    });
    connect(&UserManager::instance(), &UserManager::loginStateChanged, this, [this]() {
        if (UserManager::instance().isLoggedIn()) {
            LanDeviceManager::instance().start();
            if (!m_pendingTogetherToken.isEmpty()) {
                const QString token = m_pendingTogetherToken;
                m_pendingTogetherToken.clear();
                QTimer::singleShot(0, this, [this, token]() {
                    if (m_together)
                        m_together->joinRoom(token);
                });
            }
        } else {
            LanDeviceManager::instance().stop();
        }
        if (m_favoritesPage) m_favoritesPage->refresh();
        loadFavoritesCache();
        m_sidebar->loadPlaylists();
    });
    connect(qApp, &QGuiApplication::applicationStateChanged, this,
            [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive && UserManager::instance().isLoggedIn()) {
            m_apiClient->fetchUserInfo([](bool, const QString &, const QVariantMap &) {});
        }
    });
    // 启动时可能错过了信号，手动检查一次。
    // 注意：这些网络请求 + 歌单/收藏解析会阻塞首帧（实测开机 12.9 秒才出窗口），
    // 推迟到窗口 show 之后执行，用户先看到界面，数据随后填进来。
    QTimer::singleShot(0, this, [this]() {
        if (!UserManager::instance().isLoggedIn())
            return;
        loadFavoritesCache();
        m_sidebar->loadPlaylists();
        // 昵称等资料不再写进本地配置，启动时用 Token 拉一次最新信息
        m_apiClient->fetchUserInfo([](bool ok, const QString &, const QVariantMap &user) {
            if (!ok || user.isEmpty())
                return;
            UserManager::instance().applyUserInfo(user);
            // 局域网配对按账号标签过滤，资料到位后标签才正确，重启一次广播
            LanDeviceManager::instance().start();
        });
    });
    connect(m_recentPage, &RecentPage::playRequested, this, &MainWindow::playMusicFromInfo);
    connect(m_recentPage, &RecentPage::playAllRequested, this, [this](const QList<MusicInfo> &results) {
        playAllMusic(results);
    });
    connect(m_recentPage, &RecentPage::favoriteRequested, this, &MainWindow::toggleFavorite);
    connect(m_recentPage, &RecentPage::playPauseRequested, this, &MainWindow::togglePlaybackForSystemUi);
    connect(m_downloadPage, &DownloadPage::playRequested, this, &MainWindow::playMusicFromInfo);
    connect(m_downloadPage, &DownloadPage::playAllRequested, this, [this](const QList<MusicInfo> &results) {
        playAllMusic(results);
    });
    connect(m_downloadPage, &DownloadPage::favoriteRequested, this, &MainWindow::toggleFavorite);
    connect(m_downloadPage, &DownloadPage::playPauseRequested, this, &MainWindow::togglePlaybackForSystemUi);
    connect(m_sidebar, &Sidebar::playlistClicked, this, &MainWindow::showPlaylistDetailPage);
    connect(m_sidebar, &Sidebar::playlistCreateRequested, this, &MainWindow::createPlaylist);
    connect(m_sidebar, &Sidebar::neteaseImportRequested, this, [this]() {
        if (!UserManager::instance().isLoggedIn()) {
            Toast::show(this, I18n::instance().tr("loginRequired"), Toast::Error);
            return;
        }
        auto *dlg = new NeteaseImportDialog(m_apiClient, this);
        connect(dlg, &NeteaseImportDialog::importCompleted, this,
                [this](int addedCount, int totalCount, int failCount, bool importedToFavorites) {
            m_sidebar->refreshPlaylists();
            if (importedToFavorites && m_favoritesPage)
                m_favoritesPage->refresh();
            Toast::show(this,
                        I18n::instance().tr(QStringLiteral("importSuccess"))
                            .arg(addedCount)
                            .arg(totalCount)
                            .arg(failCount),
                        Toast::Success);
        });
        dlg->exec();
        dlg->deleteLater();
    });
    connect(m_sidebar, &Sidebar::qqImportRequested, this, [this]() {
        if (!UserManager::instance().isLoggedIn()) {
            Toast::show(this, I18n::instance().tr("loginRequired"), Toast::Error);
            return;
        }
        auto *dlg = new QqImportDialog(m_apiClient, this);
        connect(dlg, &QqImportDialog::importCompleted, this,
                [this](int addedCount, int totalCount, int failCount, bool importedToFavorites) {
            m_sidebar->refreshPlaylists();
            if (importedToFavorites && m_favoritesPage)
                m_favoritesPage->refresh();
            Toast::show(this,
                        I18n::instance().tr(QStringLiteral("importSuccess"))
                            .arg(addedCount)
                            .arg(totalCount)
                            .arg(failCount),
                        Toast::Success);
        });
        dlg->exec();
        dlg->deleteLater();
    });
    connect(m_sidebar, &Sidebar::kugouImportRequested, this, [this]() {
        if (!UserManager::instance().isLoggedIn()) {
            Toast::show(this, I18n::instance().tr("loginRequired"), Toast::Error);
            return;
        }
        auto *dlg = new KugouImportDialog(m_apiClient, this);
        connect(dlg, &KugouImportDialog::importCompleted, this,
                [this](int addedCount, int totalCount, int failCount, bool importedToFavorites) {
            m_sidebar->refreshPlaylists();
            if (importedToFavorites && m_favoritesPage)
                m_favoritesPage->refresh();
            Toast::show(this,
                        I18n::instance().tr(QStringLiteral("importSuccess"))
                            .arg(addedCount)
                            .arg(totalCount)
                            .arg(failCount),
                        Toast::Success);
        });
        dlg->exec();
        dlg->deleteLater();
    });
    connect(m_sidebar, &Sidebar::qishuiImportRequested, this, [this]() {
        if (!UserManager::instance().isLoggedIn()) {
            Toast::show(this, I18n::instance().tr("loginRequired"), Toast::Error);
            return;
        }
        auto *dlg = new QishuiImportDialog(m_apiClient, this);
        connect(dlg, &QishuiImportDialog::importCompleted, this,
                [this](int, int, int, bool) {
            m_sidebar->refreshPlaylists();
            Toast::show(this, I18n::instance().tr(QStringLiteral("importSuccess")), Toast::Success);
        });
        dlg->exec();
        dlg->deleteLater();
    });
    connect(m_titleBar, &TitleBar::settingsClicked, this, [this]() {
        switchPage(m_settingsPage);
    });
    connect(m_titleBar, &TitleBar::vipClicked, this, [this]() {
        if (!UserManager::instance().isLoggedIn())
            return;
        m_vipPage->refresh();
        switchPage(m_vipPage);
    });
    connect(m_titleBar, &TitleBar::notificationsClicked, this,
            &MainWindow::toggleNotificationDrawer);
    connect(m_titleBar, &TitleBar::backRequested, this, &MainWindow::navigateBack);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_homePage, &HomePage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_sidebar, &Sidebar::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_titleBar, &TitleBar::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_playerBar, &PlayerBar::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_playerPage, &PlayerPage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_favoritesPage, &FavoritesPage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_recentPage, &RecentPage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_downloadPage, &DownloadPage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_notificationPanel,
            &NotificationPanel::retranslate);

    // 音乐加载器连接 — 由各播放方法按需单独连接

    // QMediaPlayer 缓冲状态监控
    connect(m_engine, &PlayerEngine::stateChanged, this, [this](PlayerEngine::PlaybackState state) {
        if (state == PlayerEngine::Playing) {
            m_playerBar->setLoading(false);
        }
        if (m_favoritesPage) {
            m_favoritesPage->setPlaybackPaused(state != PlayerEngine::Playing);
        }
        if (m_playlistDetailPage) {
            m_playlistDetailPage->setPlaybackPaused(state != PlayerEngine::Playing);
        }
        if (m_recentPage) {
            m_recentPage->setPlaybackPaused(state != PlayerEngine::Playing);
        }
        if (m_downloadPage) {
            m_downloadPage->setPlaybackPaused(state != PlayerEngine::Playing);
        }
        if (m_searchPage) {
            m_searchPage->setPlaybackPaused(state != PlayerEngine::Playing);
        }
        if (m_artistDetailPage) {
            m_artistDetailPage->setPlaybackPaused(state != PlayerEngine::Playing);
        }
        if (m_hotMusicPage) {
            m_hotMusicPage->setPlaybackPaused(state != PlayerEngine::Playing);
        }
        if (m_latestMusicPage) {
            m_latestMusicPage->setPlaybackPaused(state != PlayerEngine::Playing);
        }
        if (m_dailyMusicPage) {
            m_dailyMusicPage->setPlaybackPaused(state != PlayerEngine::Playing);
        }
    });

    // 记录最近播放，并刷新列表页正在播放高亮
    connect(m_engine, &PlayerEngine::musicStarted, this, [this](const MusicInfo &music) {
        QTimer::singleShot(0, this, &MainWindow::checkCurrentTrackPlayability);
        refreshMusicStats(music.id);
        PlaylistDatabase::instance().recordRecentPlay(music);
        if (m_favoritesPage)
            m_favoritesPage->updatePlayingHighlight();
        if (m_playlistDetailPage)
            m_playlistDetailPage->updatePlayingHighlight();
        if (m_recentPage)
            m_recentPage->updatePlayingHighlight();
        if (m_downloadPage)
            m_downloadPage->updatePlayingHighlight();
        if (m_searchPage)
            m_searchPage->updatePlayingHighlight();
        if (m_artistDetailPage)
            m_artistDetailPage->updatePlayingHighlight();
        if (m_hotMusicPage)
            m_hotMusicPage->updatePlayingHighlight();
        if (m_latestMusicPage)
            m_latestMusicPage->updatePlayingHighlight();
        if (m_dailyMusicPage)
            m_dailyMusicPage->updatePlayingHighlight();
    });

    // 起播阶段由 attachStreamPlaybackGuards 处理；起播成功后断流/Demux 失败由此恢复
    connect(m_engine, &PlayerEngine::mediaError, this, [this](const QString &err) {
        qDebug() << "[播放错误]" << err;
        if (m_streamRetryActive)
            return;
        if (!isRecoverablePlaybackError(err)) {
            m_playerBar->setLoading(false);
            return;
        }
        const int musicId = m_playerBar->currentMusicId();
        if (musicId <= 0 || m_engine->currentMusic().isLocalFile()) {
            m_playerBar->setLoading(false);
            return;
        }
        qDebug() << "[Music] 播放中途错误，尝试恢复 id=" << musicId << err;
        handleRemoteStreamFailure(musicId, m_enginePlaySeq, true);
    });

    // 播放完成自动切歌
    connect(m_engine, &PlayerEngine::playbackFinished, this, [this]() {
        // 房间内的曲目推进由服务端权威状态驱动，本地播放器只负责跟随。
        if (m_together && m_together->isActive())
            return;
        auto& manager = PlaylistManager::instance();
        if (manager.count() == 0) return;

        const QString mode = manager.playMode();
        qDebug() << "[播放完成] 当前模式:" << mode;

        if (mode == "single") {
            // 单曲循环：重新播放当前歌曲
            qDebug() << "[单曲循环] 重新播放:" << manager.playlist()[manager.currentIndex()].title;
        }
        // 所有模式都调用 playNext()：
        // - single: nextIndex() 返回相同索引，重新播放当前歌曲
        // - list:   nextIndex() 返回下一首，列表循环
        // - random: nextIndex() 由洗牌袋给出，一轮内每首歌只播一次
        playNext();
    });

    // 头像点击 - 显示登录/登出菜单
    connect(m_titleBar, &TitleBar::avatarClicked, this, [this]() {
        if (UserManager::instance().isLoggedIn()) {
            // 已登录：悬浮窗只保留退出登录；账号资料请前往侧边栏「账号信息」页面
            QMenu *menu = new QMenu(this);
            menu->setAttribute(Qt::WA_DeleteOnClose);

            auto *logoutAction =
                menu->addAction(I18n::instance().tr(QStringLiteral("logout")));
            connect(logoutAction, &QAction::triggered, this, [this, menu]() {
                const QString token = UserManager::instance().token();
                if (!m_apiClient || token.isEmpty()) {
                    UserManager::instance().logout();
                    menu->close();
                    return;
                }
                const QPointer<QMenu> menuGuard(menu);
                m_apiClient->logout(token, [menuGuard](bool) {
                    // 只退出当前客户端。Web 与其它设备由 NekoAuth 独立维护。
                    UserManager::instance().logout();
                    // QAction 触发后菜单通常会立即关闭并因 WA_DeleteOnClose
                    // 进入删除队列；异步回调不能再直接使用裸指针。
                    if (menuGuard)
                        menuGuard->close();
                });
            });

            menu->popup(m_titleBar->avatarPos());
        } else {
            // 未登录，显示登录对话框
            LoginDialog dlg(this);
            dlg.exec();
        }
    });

    // 音乐列表页面导航
    connect(m_homePage, &HomePage::navigateToMusicList, this, &MainWindow::showMusicListPage);
    connect(m_homePage, &HomePage::navigateToDailyRecommendations, this, &MainWindow::showDailyRecommendationsPage);
    connect(m_homePage, &HomePage::navigateToPlaylist, this, &MainWindow::showPlaylistDetailPage);
    connect(m_homePage, &HomePage::playPlaylist, this, [this](int playlistId) {
        syncListPageFavoriteIds();
        m_playlistDetailPage->loadPlaylist(playlistId, true);
        switchPage(m_playlistDetailPage);
    });

    // 音乐列表页面返回
    connect(m_hotMusicPage, &MusicListPage::backRequested, this, [this]() {
        switchPage(m_homePage);
    });
    connect(m_latestMusicPage, &MusicListPage::backRequested, this, [this]() {
        switchPage(m_homePage);
    });
    connect(m_dailyMusicPage, &MusicListPage::backRequested, this, [this]() {
        switchPage(m_homePage);
    });

    // 搜索请求
    connect(m_titleBar, &TitleBar::searchRequested, this, [this](const QString &query) {
        syncListPageFavoriteIds();
        m_searchPage->search(query);
        switchPage(m_searchPage);
    });

    connect(m_searchPage, &SearchPage::playMusic, this, [this](const MusicInfo &info) {
        playMusicFromInfo(info);
    });
    connect(m_searchPage, &SearchPage::playAllRequested, this,
            [this](const QList<MusicInfo> &songs) { playAllMusic(songs); });
    connect(m_searchPage, &SearchPage::addAllToQueueRequested, this,
            [this](const QList<MusicInfo> &songs) {
                if (m_together && m_together->isActive()) {
                    QList<int> ids;
                    for (const MusicInfo &song : songs) {
                        if (song.id > 0 && !song.isLocalFile())
                            ids.append(song.id);
                    }
                    m_together->addTracks(ids);
                    Toast::show(this, QStringLiteral("已添加到房间临时播放列表"),
                                Toast::Success);
                    return;
                }
                auto &mgr = PlaylistManager::instance();
                const int before = mgr.count();
                mgr.addAllToPlaylist(songs);
                const int added = qMax(0, mgr.count() - before);
                if (added <= 0) {
                    Toast::show(this, I18n::instance().tr(QStringLiteral("queueAddAllNone")),
                                Toast::Info);
                } else {
                    Toast::show(this,
                                I18n::instance().tr(QStringLiteral("addAllToQueueDone")).arg(added),
                                Toast::Success);
                }
            });
    connect(m_searchPage, &SearchPage::playNextRequested, this, &MainWindow::queueAsNextTrack);
    connect(m_searchPage, &SearchPage::favoriteRequested, this, &MainWindow::toggleFavorite);
    connect(m_searchPage, &SearchPage::playPauseRequested, this,
            &MainWindow::togglePlaybackForSystemUi);
    connect(m_searchPage, &SearchPage::openPlaylist, this, [this](int playlistId) {
        m_playlistDetailPage->loadPlaylist(playlistId);
        switchPage(m_playlistDetailPage);
    });
    connect(m_searchPage, &SearchPage::openArtist, this, [this](const QVariantMap &artist) {
        syncListPageFavoriteIds();
        m_artistDetailPage->loadArtist(artist);
        switchPage(m_artistDetailPage);
    });
    connect(m_artistDetailPage, &ArtistDetailPage::backRequested, this, [this]() {
        switchPage(m_searchPage);
    });
    connect(m_artistDetailPage, &ArtistDetailPage::playMusic, this, [this](const MusicInfo &info) {
        playMusicFromInfo(info);
    });
    connect(m_artistDetailPage, &ArtistDetailPage::playAllRequested, this,
            [this](const QList<MusicInfo> &songs) {
                playAllMusic(songs);
            });
    connect(m_artistDetailPage, &ArtistDetailPage::favoriteRequested, this,
            &MainWindow::toggleFavorite);
    connect(m_artistDetailPage, &ArtistDetailPage::playPauseRequested, this,
            &MainWindow::togglePlaybackForSystemUi);
    connect(m_hotMusicPage, &MusicListPage::playMusic, this, &MainWindow::playMusicFromInfo);
    connect(m_latestMusicPage, &MusicListPage::playMusic, this, &MainWindow::playMusicFromInfo);
    connect(m_dailyMusicPage, &MusicListPage::playMusic, this, &MainWindow::playMusicFromInfo);

    const auto onMusicListPlayAll = [this](const QList<MusicInfo> &results) {
        playAllMusic(results);
    };
    connect(m_hotMusicPage, &MusicListPage::playAllRequested, this, onMusicListPlayAll);
    connect(m_latestMusicPage, &MusicListPage::playAllRequested, this, onMusicListPlayAll);
    connect(m_dailyMusicPage, &MusicListPage::playAllRequested, this, onMusicListPlayAll);

    connect(m_hotMusicPage, &MusicListPage::addToQueue, this, [this](const MusicInfo &info) {
        if (m_together && m_together->isActive())
            m_together->addTrack(info.id);
        else
            PlaylistManager::instance().addToPlaylist(info);
    });
    connect(m_latestMusicPage, &MusicListPage::addToQueue, this, [this](const MusicInfo &info) {
        if (m_together && m_together->isActive())
            m_together->addTrack(info.id);
        else
            PlaylistManager::instance().addToPlaylist(info);
    });
    connect(m_dailyMusicPage, &MusicListPage::addToQueue, this, [this](const MusicInfo &info) {
        if (m_together && m_together->isActive())
            m_together->addTrack(info.id);
        else
            PlaylistManager::instance().addToPlaylist(info);
    });

    connect(m_hotMusicPage, &MusicListPage::addToPlaylist, this, [this](const MusicInfo &info) {
        showAddToPlaylistDialog(info);
    });
    connect(m_latestMusicPage, &MusicListPage::addToPlaylist, this, [this](const MusicInfo &info) {
        showAddToPlaylistDialog(info);
    });
    connect(m_dailyMusicPage, &MusicListPage::addToPlaylist, this, [this](const MusicInfo &info) {
        showAddToPlaylistDialog(info);
    });

    auto onDownloadRequested = [this](const MusicInfo &info) { downloadMusic(info); };
    auto onDownloadAllRequested = [this](const QList<MusicInfo> &songs) { downloadAllMusic(songs); };
    connect(m_hotMusicPage, &MusicListPage::downloadRequested, this, onDownloadRequested);
    connect(m_latestMusicPage, &MusicListPage::downloadRequested, this, onDownloadRequested);
    connect(m_dailyMusicPage, &MusicListPage::downloadRequested, this, onDownloadRequested);
    connect(m_hotMusicPage, &MusicListPage::downloadAllRequested, this, onDownloadAllRequested);
    connect(m_latestMusicPage, &MusicListPage::downloadAllRequested, this, onDownloadAllRequested);
    connect(m_dailyMusicPage, &MusicListPage::downloadAllRequested, this, onDownloadAllRequested);

    connect(m_favoritesPage, &FavoritesPage::downloadRequested, this, onDownloadRequested);
    connect(m_favoritesPage, &FavoritesPage::downloadAllRequested, this, onDownloadAllRequested);
    connect(m_recentPage, &RecentPage::downloadRequested, this, onDownloadRequested);
    connect(m_recentPage, &RecentPage::downloadAllRequested, this, onDownloadAllRequested);
    connect(m_playlistDetailPage, &PlaylistDetailPage::downloadRequested, this, onDownloadRequested);
    connect(m_playlistDetailPage, &PlaylistDetailPage::downloadAllRequested, this, onDownloadAllRequested);
    connect(m_searchPage, &SearchPage::downloadRequested, this, onDownloadRequested);
    connect(m_searchPage, &SearchPage::downloadAllRequested, this, onDownloadAllRequested);
    connect(m_artistDetailPage, &ArtistDetailPage::downloadRequested, this, onDownloadRequested);
    connect(m_artistDetailPage, &ArtistDetailPage::downloadAllRequested, this, onDownloadAllRequested);

    auto &downloadMgr = MusicDownloadManager::instance();
    connect(&downloadMgr, &MusicDownloadManager::downloadsChanged, this,
            &MainWindow::syncListPageDownloadState);
    connect(&downloadMgr, &MusicDownloadManager::downloadCompleted, this, [this](int) {
        syncListPageDownloadState();
        if (!MusicDownloadManager::instance().hasPendingDownloads())
            Toast::show(this, I18n::instance().tr(QStringLiteral("downloadComplete")), Toast::Success);
    });
    connect(&downloadMgr, &MusicDownloadManager::downloadFailed, this,
            [this](int, const QString &err) {
                syncListPageDownloadState();
                Toast::show(this,
                            QStringLiteral("%1: %2")
                                .arg(I18n::instance().tr(QStringLiteral("downloadFailed")), err),
                            Toast::Error);
            });

    connect(m_hotMusicPage, &MusicListPage::favoriteRequested, this, &MainWindow::toggleFavorite);
    connect(m_latestMusicPage, &MusicListPage::favoriteRequested, this, &MainWindow::toggleFavorite);
    connect(m_dailyMusicPage, &MusicListPage::favoriteRequested, this, &MainWindow::toggleFavorite);

    // ── 单曲列表批量编辑模式：批量入歌单 / 批量下载 / 批量取消收藏 ──
    // 批量移出歌单由 PlaylistDetailPage 自己直接调接口，不走主窗口
    const auto onBatchAddToPlaylist = [this](const QList<MusicInfo> &songs) {
        showAddToPlaylistDialogForSongs(songs);
    };
    const auto onBatchDownload = [this](const QList<MusicInfo> &songs) { downloadMusicBatch(songs); };
    const auto onBatchUnfavorite = [this](const QList<int> &ids) { unfavoriteMusicBatch(ids); };

    connect(m_favoritesPage, &FavoritesPage::batchAddToPlaylistRequested, this, onBatchAddToPlaylist);
    connect(m_favoritesPage, &FavoritesPage::batchDownloadRequested, this, onBatchDownload);
    connect(m_favoritesPage, &FavoritesPage::batchFavoriteToggleRequested, this, onBatchUnfavorite);
    connect(m_recentPage, &RecentPage::batchAddToPlaylistRequested, this, onBatchAddToPlaylist);
    connect(m_recentPage, &RecentPage::batchDownloadRequested, this, onBatchDownload);
    connect(m_recentPage, &RecentPage::batchFavoriteToggleRequested, this, onBatchUnfavorite);
    connect(m_downloadPage, &DownloadPage::batchAddToPlaylistRequested, this, onBatchAddToPlaylist);
    connect(m_downloadPage, &DownloadPage::batchFavoriteToggleRequested, this, onBatchUnfavorite);
    connect(m_artistDetailPage, &ArtistDetailPage::batchAddToPlaylistRequested, this,
            onBatchAddToPlaylist);
    connect(m_artistDetailPage, &ArtistDetailPage::batchDownloadRequested, this, onBatchDownload);
    connect(m_artistDetailPage, &ArtistDetailPage::batchFavoriteToggleRequested, this,
            onBatchUnfavorite);
    connect(m_searchPage, &SearchPage::batchAddToPlaylistRequested, this, onBatchAddToPlaylist);
    connect(m_searchPage, &SearchPage::batchDownloadRequested, this, onBatchDownload);
    connect(m_searchPage, &SearchPage::batchFavoriteToggleRequested, this, onBatchUnfavorite);
    connect(m_playlistDetailPage, &PlaylistDetailPage::batchAddToPlaylistRequested, this,
            onBatchAddToPlaylist);
    connect(m_playlistDetailPage, &PlaylistDetailPage::batchDownloadRequested, this, onBatchDownload);
    connect(m_hotMusicPage, &MusicListPage::batchAddToPlaylistRequested, this, onBatchAddToPlaylist);
    connect(m_hotMusicPage, &MusicListPage::batchDownloadRequested, this, onBatchDownload);
    connect(m_hotMusicPage, &MusicListPage::batchFavoriteToggleRequested, this, onBatchUnfavorite);
    connect(m_latestMusicPage, &MusicListPage::batchAddToPlaylistRequested, this,
            onBatchAddToPlaylist);
    connect(m_latestMusicPage, &MusicListPage::batchDownloadRequested, this, onBatchDownload);
    connect(m_latestMusicPage, &MusicListPage::batchFavoriteToggleRequested, this, onBatchUnfavorite);
    connect(m_dailyMusicPage, &MusicListPage::batchAddToPlaylistRequested, this, onBatchAddToPlaylist);
    connect(m_dailyMusicPage, &MusicListPage::batchDownloadRequested, this, onBatchDownload);
    connect(m_dailyMusicPage, &MusicListPage::batchFavoriteToggleRequested, this, onBatchUnfavorite);
    connect(m_hotMusicPage, &MusicListPage::playPauseRequested, this,
            &MainWindow::togglePlaybackForSystemUi);
    connect(m_latestMusicPage, &MusicListPage::playPauseRequested, this,
            &MainWindow::togglePlaybackForSystemUi);
    connect(m_dailyMusicPage, &MusicListPage::playPauseRequested, this,
            &MainWindow::togglePlaybackForSystemUi);

    connect(m_playerBar, &PlayerBar::coverClicked, this, &MainWindow::openPlayerPage);

    // 播放队列按钮
    connect(m_playerBar, &PlayerBar::playlistClicked, this, &MainWindow::togglePlaylistPanel);

    // 上一首/下一首
    connect(m_playerBar, &PlayerBar::previousClicked, this, &MainWindow::playPrevious);
    connect(m_playerBar, &PlayerBar::nextClicked, this, &MainWindow::playNext);

    // 收藏按钮
    connect(m_playerBar, &PlayerBar::favoriteClicked, this, &MainWindow::toggleFavorite);
    connect(m_playerBar, &PlayerBar::addToPlaylistClicked, this, &MainWindow::addToPlaylistFromPlayer);
    connect(m_playerBar, &PlayerBar::downloadClicked, this, [this](int musicId) {
        downloadMusic(musicInfoForPlayerAction(musicId));
    });
    connect(m_playerBar, &PlayerBar::shareClicked, this, &MainWindow::copyCurrentTrackShare);
    connect(m_playerBar, &PlayerBar::togetherClicked, this, &MainWindow::toggleTogetherRoom);
    connect(m_playerBar, &PlayerBar::playPauseRequested, this,
            &MainWindow::togglePlaybackForSystemUi);
    connect(m_playerBar, &PlayerBar::seekRequested, this, &MainWindow::seekPlaybackForUi);

    connect(m_playerBar, &PlayerBar::playModeClicked, this, [this]() {
        if (m_together && m_together->isActive())
            m_together->togglePlayMode();
        else
            PlaylistManager::instance().togglePlayMode();
    });

    connect(m_playerPage, &PlayerPage::backRequested, this, &MainWindow::closePlayerPage);
    connect(m_playerPage, &PlayerPage::favoriteClicked, this, &MainWindow::toggleFavorite);
    connect(m_playerPage, &PlayerPage::addToPlaylistClicked, this, &MainWindow::addToPlaylistFromPlayer);
    connect(m_playerPage, &PlayerPage::downloadClicked, this, [this](int musicId) {
        downloadMusic(musicInfoForPlayerAction(musicId));
    });
    connect(m_playerPage, &PlayerPage::previousClicked, this, &MainWindow::playPrevious);
    connect(m_playerPage, &PlayerPage::nextClicked, this, &MainWindow::playNext);
    connect(m_playerPage, &PlayerPage::playPauseRequested, this,
            &MainWindow::togglePlaybackForSystemUi);
    connect(m_playerPage, &PlayerPage::seekRequested, this, &MainWindow::seekPlaybackForUi);
    connect(m_playerPage, &PlayerPage::playModeClicked, this, [this]() {
        if (m_together && m_together->isActive())
            m_together->togglePlayMode();
        else
            PlaylistManager::instance().togglePlayMode();
    });
    connect(m_playerPage, &PlayerPage::leaveTogetherRequested, this, [this]() {
        if (m_together && m_together->isActive()) {
            m_together->leaveRoom();
            Toast::show(this, QStringLiteral("已离开一起听"), Toast::Info);
        }
    });
    connect(m_playerPage, &PlayerPage::playlistClicked, this, &MainWindow::togglePlaylistPanel);
    connect(m_playerPage, &PlayerPage::commentsClicked, this, &MainWindow::toggleCommentDrawer);
    connect(m_playerPage, &PlayerPage::desktopLyricsToggled, this, [this](bool enabled) {
        applyDesktopLyricsEnabled(enabled, true);
    });
    connect(m_playerBar, &PlayerBar::audioQualityChanged, this, [this](const QString &quality) {
        const MusicInfo info = m_engine ? m_engine->currentMusic() : MusicInfo{};
        if (info.id <= 0 || info.isLocalFile())
            return;
        if (m_playerPage)
            m_playerPage->refreshAudioQuality(quality);
        QUrl url(QStringLiteral("%1/api/music/file/%2").arg(Theme::kApiBase).arg(info.id));
        QUrlQuery query(url);
        query.addQueryItem(QStringLiteral("quality"), quality);
        url.setQuery(query);
        ++m_enginePlaySeq;
        cancelStreamWatch();
        m_downloader->cancel();
        const QString cachedPath = MusicDownloader::cachedAudioFilePath(info.id, quality);
        if (QFile::exists(cachedPath)) {
            m_engine->switchSourceWithoutRestart(QUrl::fromLocalFile(cachedPath));
        } else {
            const quint64 switchSeq = m_enginePlaySeq;
            // 音质接口返回 JSON：先解析成固定媒体地址再切换（失败时回退原地址）
            MusicUrlResolver::instance().resolve(url, this,
                [this, info, switchSeq](bool ok, const QUrl &resolved,
                                        int status, const QString &message) {
                    if (switchSeq != m_enginePlaySeq)
                        return;
                    if (!ok) {
                        m_playerBar->setLoading(false);
                        if (status == 403) {
                            MusicInfo current = m_engine->currentMusic();
                            if (current.id == info.id) {
                                current.playable = false;
                                m_engine->setCurrentMusic(current);
                                PlaylistManager::instance().setPlayable(info.id, false);
                                MusicDownloader::purgeCachedAudio(info.id);
                            }
                            Toast::show(this,
                                        I18n::instance().tr(QStringLiteral("musicNotPlayable")),
                                        Toast::Info);
                            QTimer::singleShot(0, this, &MainWindow::playNext);
                        } else {
                            Toast::show(this, message, Toast::Info);
                        }
                        return;
                    }
                    m_engine->switchSourceWithoutRestart(resolved);
                    startBackgroundCacheDownload(info.id, switchSeq, resolved);
                });
        }
        m_playerBar->setLoading(false);
    });

    // 播放位置变化时更新歌词高亮
    connect(m_engine, &PlayerEngine::positionChanged, m_playerPage, &PlayerPage::updateLyricHighlight);
    connect(m_playerPage, &PlayerPage::barLyricLineChanged, m_playerBar, &PlayerBar::setBarLyricLine);
    // 注意：自动切歌仅连接上方 playbackFinished 的 lambda，勿重复 connect playNext

    // 语言切换
    connect(m_settingsPage, &SettingsPage::languageChanged, m_hotMusicPage, &MusicListPage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_latestMusicPage, &MusicListPage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_dailyMusicPage, &MusicListPage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_playlistDetailPage, &PlaylistDetailPage::retranslate);
    connect(m_settingsPage, &SettingsPage::checkForUpdatesRequested, this, [this]() {
        checkForUpdates(true);
    });

    // 播放列表页面返回
    connect(m_playlistDetailPage, &PlaylistDetailPage::backRequested, this, [this]() {
        switchPage(m_homePage);
    });

    // 播放列表页面播放
    connect(m_playlistDetailPage, &PlaylistDetailPage::playMusic, this, [this](const MusicInfo &info) {
        playMusicFromInfo(info);
    });
    connect(m_playlistDetailPage, &PlaylistDetailPage::playNextRequested, this,
            &MainWindow::queueAsNextTrack);
    connect(m_playlistDetailPage, &PlaylistDetailPage::playAllRequested, this,
            [this](const QList<MusicInfo> &songs) {
                playAllMusic(songs);
            });
    connect(m_playlistDetailPage, &PlaylistDetailPage::playPauseRequested, this,
            &MainWindow::togglePlaybackForSystemUi);
    connect(m_playlistDetailPage, &PlaylistDetailPage::favoriteRequested, this,
            &MainWindow::toggleFavorite);

    // 语言切换
    connect(m_settingsPage, &SettingsPage::languageChanged, m_searchPage, &SearchPage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_artistDetailPage,
            &ArtistDetailPage::retranslate);
    connect(m_settingsPage, &SettingsPage::languageChanged, m_vipPage, &VipPage::retranslate);

    // 播放列表页面刷新侧边栏
    connect(m_playlistDetailPage, &PlaylistDetailPage::refreshSidebarPlaylists, this, [this]() {
        m_sidebar->refreshPlaylists();
    });

    connect(m_playlistPanel, &PlaylistPanel::playRequested, this, [this](int musicId) {
        if (m_together && m_together->isActive()) {
            m_together->playTrack(musicId);
            return;
        }
        const QString selected = LanDeviceManager::instance().selectedDeviceId();
        if (!selected.isEmpty()) {
            const auto &remote = LanDeviceManager::instance().remoteQueue();
            for (int i = 0; i < remote.items.size(); ++i) {
                if (remote.items.at(i).id != musicId)
                    continue;
                PlaylistManager::instance().replacePlaylist(remote.items, i);
                playMusicFromInfo(remote.items.at(i));
                LanDeviceManager::instance().selectDevice(QString());
                if (m_playlistPanel)
                    m_playlistPanel->refresh();
                return;
            }
        }
        playMusicFromPlaylist(musicId);
    });
    connect(m_playlistPanel, &PlaylistPanel::remoteReplaceRequested, this, [this](bool play) {
        const auto &remote = LanDeviceManager::instance().remoteQueue();
        if (remote.items.isEmpty())
            return;

        const int startIndex = qBound(0, remote.currentIndex, remote.items.size() - 1);
        PlaylistManager::instance().replacePlaylist(remote.items, startIndex);
        if (play)
            playMusicFromInfo(remote.items.at(startIndex));

        LanDeviceManager::instance().selectDevice(QString());
        if (m_playlistPanel)
            m_playlistPanel->refresh();
    });

    // 播放队列抽屉的行内菜单：收藏态查主窗口的收藏缓存（不猜），下载走既有链路
    m_playlistPanel->isFavorited = [this](int musicId) { return checkIsFavorited(musicId); };
    m_playlistPanel->onToggleFavorite = [this](const MusicInfo &info) { toggleFavorite(info.id); };
    m_playlistPanel->onDownload = [this](const MusicInfo &info) { downloadMusic(info); };
    connect(m_playlistPanel, &PlaylistPanel::batchAddToPlaylistRequested, this,
            [this](const QList<MusicInfo> &songs) { showAddToPlaylistDialogForSongs(songs); });
    connect(m_playlistPanel, &PlaylistPanel::batchDownloadRequested, this,
            [this](const QList<MusicInfo> &songs) { downloadMusicBatch(songs); });
    connect(m_playlistPanel, &PlaylistPanel::batchUnfavoriteRequested, this,
            [this](const QList<int> &ids) { unfavoriteMusicBatch(ids); });
    connect(m_playlistPanel, &PlaylistPanel::togetherClearRequested, this, [this]() {
        if (m_together && m_together->isActive())
            m_together->clearPlaylist();
    });
    connect(m_playlistPanel, &PlaylistPanel::togetherRemoveRequested, this,
            [this](const QString &entryId) {
                if (m_together && m_together->isActive())
                    m_together->removeEntry(entryId);
            });

    connect(m_vipPage, &VipPage::loginRequested, this, [this]() {
        LoginDialog dlg(this);
        if (dlg.exec() == QDialog::Accepted)
            m_vipPage->refresh();
    });

    // 桌面歌词：同进程内的独立顶层窗口（parent=nullptr 避免随主窗口最小化）
    m_desktopLrc = new DesktopLrc(nullptr);

    connect(m_engine, &PlayerEngine::positionChanged, m_desktopLrc, &DesktopLrc::updatePosition);
    connect(m_engine, &PlayerEngine::durationChanged, m_desktopLrc, &DesktopLrc::setDuration);
    connect(m_engine, &PlayerEngine::stateChanged, m_desktopLrc,
            [this](PlayerEngine::PlaybackState state) {
                if (!m_desktopLrc)
                    return;
                m_desktopLrc->setPlaybackState(state == PlayerEngine::Playing);
                m_desktopLrc->setPlaybackAvailable(state == PlayerEngine::Playing
                                                   || state == PlayerEngine::Paused);
            });

    connect(m_engine, &PlayerEngine::musicStarted, m_desktopLrc, [this](const MusicInfo &music) {
        if (m_desktopLrc) {
            m_desktopLrc->setCurrentSong(music.title, music.artist);
            m_desktopLrc->setDuration(m_engine->duration());
            m_desktopLrc->setPlaybackAvailable(true);
            if (m_playerPage) {
                m_playerPage->emitDesktopLyricsPayload();
            }
        }
    });

    connect(m_playerPage, &PlayerPage::lyricsPayloadReady, m_desktopLrc, &DesktopLrc::loadLrcText);
    connect(m_desktopLrc, &DesktopLrc::previousRequested, this, [this]() { playPrevious(); });
    connect(m_desktopLrc, &DesktopLrc::nextRequested, this, [this]() { playNext(); });
    connect(m_desktopLrc, &DesktopLrc::playPauseRequested,
            this, &MainWindow::togglePlaybackForSystemUi);
    connect(m_desktopLrc, &DesktopLrc::seekRequested, this, [this](qint64 positionMs) {
        seekPlaybackForUi(positionMs);
    });
    connect(m_desktopLrc, &DesktopLrc::closeRequested, this, [this]() {
        applyDesktopLyricsEnabled(false, true);
    });

    connect(m_playerBar, &PlayerBar::desktopLyricsToggled, this, [this](bool enabled) {
        applyDesktopLyricsEnabled(enabled, true);
    });

    syncPlayModeUi();
    applyDesktopLyricsEnabled(QSettings().value(QStringLiteral("desktopLyrics"), false).toBool(), false);
}
void MainWindow::setupMcpServer()
{
    m_mcpBridge = new McpBridge(m_engine, m_apiClient, this);
    m_mcpBridge->setPlayCallback([this](const MusicInfo &info) {
        playMusicFromInfo(info);
    });
    m_mcpBridge->setNextCallback([this]() { playNext(); });
    m_mcpBridge->setPreviousCallback([this]() { playPrevious(); });
    m_mcpBridge->setPlayNextCallback([this](const MusicInfo &info) { queueAsNextTrack(info); });
    m_mcpBridge->setReplaceQueueCallback([this](const QList<MusicInfo> &tracks, int index) {
        if (m_together && m_together->isActive()) {
            playAllMusic(tracks, index);
            return;
        }
        PlaylistManager::instance().replacePlaylist(tracks, index);
        if (index >= 0 && index < tracks.size())
            playMusicFromInfo(tracks.at(index));
    });
    m_mcpBridge->setFavoriteQueryCallback([this](int musicId) { return checkIsFavorited(musicId); });
    m_mcpBridge->setFavoritesRefreshCallback([this]() {
        loadFavoritesCache();
        if (m_favoritesPage)
            m_favoritesPage->refresh();
        syncListPageFavoriteIds();
    });
    m_mcpBridge->setOpenPageCallback([this](const QString &page) {
        if (page == QLatin1String("home")) {
            switchPage(m_homePage);
        } else if (page == QLatin1String("favorites")) {
            if (m_favoritesPage) {
                m_favoritesPage->refresh();
                switchPage(m_favoritesPage);
            }
        } else if (page == QLatin1String("recent")) {
            if (m_recentPage) {
                m_recentPage->refresh();
                switchPage(m_recentPage);
            }
        } else if (page == QLatin1String("downloads")) {
            if (m_downloadPage) {
                m_downloadPage->refresh();
                switchPage(m_downloadPage);
            }
        } else if (page == QLatin1String("hot")) {
            showMusicListPage(true);
        } else if (page == QLatin1String("latest")) {
            showMusicListPage(false);
        } else if (page == QLatin1String("daily")) {
            showDailyRecommendationsPage();
        } else if (page == QLatin1String("settings")) {
            if (m_settingsPage)
                switchPage(m_settingsPage);
        }
    });
    m_mcpBridge->setAudioQualityQueryCallback([this]() {
        return m_playerBar ? m_playerBar->selectedAudioQuality() : QStringLiteral("hq");
    });
    m_mcpBridge->setAudioQualityCallback([this](const QString &quality) {
        return m_playerBar && m_playerBar->setAudioQuality(quality);
    });
    m_mcpBridge->setDesktopLyricsQueryCallback([this]() {
        return QSettings().value(QStringLiteral("desktopLyrics"), false).toBool();
    });
    m_mcpBridge->setDesktopLyricsCallback([this](bool enabled) {
        applyDesktopLyricsEnabled(enabled, true);
    });
    m_mcpBridge->setOpenLocalFileCallback([this](const QString &path) { openAudioFileFromPath(path); });
    m_mcpBridge->setOpenPlaylistPageCallback([this](int playlistId) {
        m_playlistDetailPage->loadPlaylist(playlistId);
        switchPage(m_playlistDetailPage);
    });
    m_mcpBridge->setOpenArtistPageCallback([this](const QString &query) {
        if (!m_apiClient)
            return;
        m_apiClient->searchArtists(query, [this](bool ok, const QVariantMap &artist) {
            if (!ok || artist.isEmpty())
                return;
            syncListPageFavoriteIds();
            m_artistDetailPage->loadArtist(artist);
            switchPage(m_artistDetailPage);
        });
    });
    m_mcpBridge->setCheckUpdateCallback([this]() { checkForUpdates(true); });

    m_mcpServer = new McpServer(this);
    m_mcpServer->setHost(m_mcpBridge);

    if (m_settingsPage) {
        m_settingsPage->attachMcpServer(m_mcpServer);
        connect(m_settingsPage, &SettingsPage::mcpSettingsChanged, this,
                &MainWindow::applyMcpSettings);
    }
    applyMcpSettings();
}

void MainWindow::applyMcpSettings()
{
    if (!m_mcpServer)
        return;
    QSettings settings;
    if (!settings.value(QStringLiteral("mcp/enabled"), false).toBool()) {
        m_mcpServer->stop();
        return;
    }
    const int port =
        qBound(1024, settings.value(QStringLiteral("mcp/port"), 7788).toInt(), 65535);
    const QString token = settings.value(QStringLiteral("mcp/token")).toString().trimmed();
    const bool allowRemote = settings.value(QStringLiteral("mcp/allowRemote"), false).toBool();
    // start() 内部会先 stop()，因此端口/令牌/监听范围变化时可直接重启生效。
    m_mcpServer->start(static_cast<quint16>(port), token, allowRemote);
}

void MainWindow::loadStyleSheet()
{
    applyTheme();
}

void MainWindow::applyTheme()
{
    const QString style = Theme::ThemeManager::instance().currentStyleSheet();
    /* 挂在 QApplication 上：QComboBox 下拉、部分弹出层不是 MainWindow 子控件，
     * 仅 setStyleSheet(this) 时 Windows/Fusion 下会丢失样式。 */
    setStyleSheet(QString());
    if (style.isEmpty())
        qApp->setStyleSheet(QString());
    else
        qApp->setStyleSheet(style);
    if (m_shellBackdrop)
        m_shellBackdrop->update();
    m_shellBackdropCache = QPixmap();
    m_shellLiquidBackdropCache = QPixmap();
    m_shellBackdropCacheSize = QSize();
    scheduleShellBackdropRebuild(0);
    updateChromeForShellBackdrop();
}

namespace {

constexpr int kMaxBackdropCacheSide = 1600;

QSize cappedBackdropCacheSize(const QSize &widgetSize)
{
    if (widgetSize.isEmpty())
        return widgetSize;
    QSize t = widgetSize;
    const int side = qMax(t.width(), t.height());
    if (side <= kMaxBackdropCacheSide)
        return t;
    t.scale(kMaxBackdropCacheSide, kMaxBackdropCacheSide, Qt::KeepAspectRatio);
    return t;
}

} // namespace

void MainWindow::scheduleShellBackdropRebuild(int delayMs)
{
    if (!m_shellBackdropRebuildTimer)
        return;
    m_shellBackdropRebuildTimer->start(qMax(0, delayMs));
}

void MainWindow::rebuildShellBackdropCache()
{
    if (!m_shellBackdrop)
        return;

    const auto &appearance = AppearanceSettings::instance();
    const bool useLiquid = appearance.liquidGlassEnabled() || appearance.liquidGlassProgress() > 0;
    const QSize classicSize = cappedBackdropCacheSize(m_shellBackdrop->size());
    if (classicSize.isEmpty())
        return;
    QSize glassSize = m_shellBackdrop->size() * m_shellBackdrop->devicePixelRatioF();
    if (qMax(glassSize.width(), glassSize.height()) > 4096)
        glassSize.scale(4096, 4096, Qt::KeepAspectRatio);
    const bool rebuildClassic = m_shellBackdropCacheSize != classicSize || m_shellBackdropCache.isNull();
    const bool rebuildLiquid = useLiquid && m_shellLiquidBackdropCache.size() != glassSize;
    if (!rebuildClassic && !rebuildLiquid)
        return;

    auto &settings = ShellBackdropSettings::instance();
    const bool dark = Theme::ThemeManager::instance().isDarkMode();
    const auto renderCover = [&](const QSize &size, bool liquid) {
        QPixmap cover(size);
        cover.fill(Qt::transparent);
        QPainter painter(&cover);
        if (settings.kind() == ShellBackdropSettings::Kind::SolidColor) {
            GlassPaint::paintMainWindowSolidBackdrop(painter, cover.rect(), settings.solidColor());
        } else if (settings.kind() == ShellBackdropSettings::Kind::CustomImage) {
            const QPixmap source = settings.cachedSourcePixmap();
            const QPixmap image = liquid && !source.isNull()
                ? source.scaled(size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation)
                : GlassPaint::blurredPixmap(source, size, 16);
            GlassPaint::paintMainWindowPagesImageBackdrop(painter, cover.rect(),
                image.size() != size && !image.isNull()
                    ? image.copy((image.width() - size.width()) / 2,
                                 (image.height() - size.height()) / 2,
                                 size.width(), size.height())
                    : image, dark);
        } else {
            GlassPaint::paintMainWindowDeepBackdrop(painter, cover.rect(), dark);
        }
        painter.end();
        return cover;
    };
    if (rebuildClassic) {
        m_shellBackdropCache = renderCover(classicSize, false);
        m_shellBackdropCacheSize = classicSize;
        setProperty("nekoFrostedBackdrop", settings.kind() == ShellBackdropSettings::Kind::SolidColor
                    ? m_shellBackdropCache : GlassPaint::blurredPixmap(m_shellBackdropCache, classicSize, 32));
    }
    if (rebuildLiquid) {
        m_shellLiquidBackdropCache = renderCover(glassSize, true);
        setProperty("nekoLiquidBackdrop", m_shellLiquidBackdropCache);
    }
    m_shellBackdrop->update();
    updateChromeForShellBackdrop();
    centralWidget()->update();
    if (m_settingsPage) {
        for (auto *card : m_settingsPage->findChildren<GlassWidget *>())
            card->refreshBackdrop();
    }
}

QPixmap MainWindow::shellBackdropPixmapForSize(const QSize &size)
{
    if (size.isEmpty())
        return {};

    auto &backdrop = ShellBackdropSettings::instance();
    if (backdrop.kind() == ShellBackdropSettings::Kind::SolidColor) {
        QPixmap pm(size);
        pm.fill(backdrop.solidColor());
        return pm;
    }

    if (!m_shellBackdropCache.isNull()) {
        if (m_shellBackdropCache.size() == size)
            return m_shellBackdropCache;
        return m_shellBackdropCache.scaled(size, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    }

    const QPixmap src = backdrop.cachedSourcePixmap();
    if (src.isNull())
        return {};
    QPixmap cover = src.scaled(size, Qt::KeepAspectRatioByExpanding, Qt::FastTransformation);
    if (cover.width() > size.width() || cover.height() > size.height()) {
        const int x = (cover.width() - size.width()) / 2;
        const int y = (cover.height() - size.height()) / 2;
        cover = cover.copy(x, y, size.width(), size.height());
    } else if (cover.size() != size) {
        cover = cover.scaled(size, Qt::IgnoreAspectRatio, Qt::FastTransformation);
    }
    return cover;
}

void MainWindow::paintShellBackdrop(QPainter &p, const QRect &r) const
{
    auto &backdrop = ShellBackdropSettings::instance();
    const bool dark = Theme::ThemeManager::instance().isDarkMode();
    if (backdrop.kind() == ShellBackdropSettings::Kind::SolidColor) {
        GlassPaint::paintMainWindowSolidBackdrop(p, r, backdrop.solidColor());
        return;
    }
    if (m_shellBackdropCache.isNull()) {
        GlassPaint::paintMainWindowDeepBackdrop(p, r, dark);
        return;
    }
    const qreal progress = AppearanceSettings::instance().liquidGlassProgress();
    const bool hasGlass = !m_shellLiquidBackdropCache.isNull();
    if (progress < 1 || !hasGlass)
        p.drawPixmap(r, m_shellBackdropCache);
    if (progress > 0 && hasGlass) {
        p.save();
        p.setOpacity(progress);
        p.drawPixmap(r, m_shellLiquidBackdropCache);
        p.restore();
    }
}

void MainWindow::updateChromeForShellBackdrop()
{
    if (m_sidebar)
        m_sidebar->update();
    if (m_titleBar)
        m_titleBar->update();
    if (m_playerBar)
        m_playerBar->applyShellBackdropChrome();
}

void MainWindow::switchPage(QWidget *target)
{
    if (m_switching) return;
    QWidget *current = m_stack->currentWidget();
    if (current == target) return;

    if (!m_navigatingBack && current) {
        m_pageHistory.append(current);
        if (m_pageHistory.size() > 50)
            m_pageHistory.removeFirst();
    }
    if (m_titleBar)
        m_titleBar->setBackEnabled(!m_pageHistory.isEmpty());

    // 离开热门/最新列表时释放内存，下次进入 refresh() 会重新请求。
    // 每日推荐保留当前内容，避免返回首页后再次进入时先闪到空白/loading。
    if (current == m_hotMusicPage)
        m_hotMusicPage->releaseCachedData();
    else if (current == m_latestMusicPage)
        m_latestMusicPage->releaseCachedData();

    m_switching = true;

    // Make target visible alongside current for cross-fade
    target->show();

    // Opacity effects
    auto *currentEff = new QGraphicsOpacityEffect(current);
    currentEff->setOpacity(1.0);
    current->setGraphicsEffect(currentEff);

    auto *targetEff = new QGraphicsOpacityEffect(target);
    targetEff->setOpacity(0.0);
    target->setGraphicsEffect(targetEff);

    // Parallel cross-fade
    auto *fadeOut = new QPropertyAnimation(currentEff, "opacity");
    fadeOut->setDuration(Theme::kAnimNormal);
    fadeOut->setStartValue(1.0);
    fadeOut->setEndValue(0.0);
    fadeOut->setEasingCurve(QEasingCurve::OutCubic);

    auto *fadeIn = new QPropertyAnimation(targetEff, "opacity");
    fadeIn->setDuration(Theme::kAnimNormal);
    fadeIn->setStartValue(0.0);
    fadeIn->setEndValue(1.0);
    fadeIn->setEasingCurve(QEasingCurve::OutCubic);

    // 用 QPointer 兜底：页面本身是长生命周期对象，但一旦某条路径提前销毁了它，
    // 这里对已销毁控件调 setGraphicsEffect 正是 0xc0000005 的来源之一。
    QPointer<QWidget> guardCurrent(current);
    QPointer<QWidget> guardTarget(target);
    const quint64 token = ++m_switchToken;

    connect(fadeIn, &QPropertyAnimation::finished, this,
            [this, guardCurrent, guardTarget, token]() {
                if (token != m_switchToken)
                    return;
                if (!guardCurrent.isNull())
                    guardCurrent->setGraphicsEffect(nullptr);
                if (!guardTarget.isNull()) {
                    guardTarget->setGraphicsEffect(nullptr);
                    m_stack->setCurrentWidget(guardTarget.data());
                }
                m_switching = false;
                if (m_playerBar)
                    m_playerBar->refreshGlassBackdrop();
            });

    // 兜底：动画若被中止（这种情况不会发 finished），m_switching 会永久为 true，
    // 之后所有页面切换都被静默忽略，表现就是「界面点不动了」。
    QTimer::singleShot(Theme::kAnimNormal + 600, this, [this, token]() {
        if (token != m_switchToken || !m_switching)
            return;
        qWarning().noquote()
            << QStringLiteral("[UI] 页面切换动画未回调，已强制解除 m_switching 锁定");
        m_switching = false;
    });

    fadeOut->start(QAbstractAnimation::DeleteWhenStopped);
    fadeIn->start(QAbstractAnimation::DeleteWhenStopped);
}

void MainWindow::navigateBack()
{
    if (m_switching || m_pageHistory.isEmpty())
        return;
    QWidget *target = m_pageHistory.takeLast();
    if (m_titleBar)
        m_titleBar->setBackEnabled(!m_pageHistory.isEmpty());
    m_navigatingBack = true;
    switchPage(target);
    m_navigatingBack = false;
}

void MainWindow::showMusicListPage(bool isHot)
{
    syncListPageFavoriteIds();
    if (isHot) {
        switchPage(m_hotMusicPage);
        QTimer::singleShot(0, m_hotMusicPage, &MusicListPage::refresh);
    } else {
        switchPage(m_latestMusicPage);
        QTimer::singleShot(0, m_latestMusicPage, &MusicListPage::refresh);
    }
}

void MainWindow::showDailyRecommendationsPage()
{
    syncListPageFavoriteIds();
    switchPage(m_dailyMusicPage);
    QTimer::singleShot(0, m_dailyMusicPage, &MusicListPage::refreshKeepingContent);
}

void MainWindow::showPlaylistDetailPage(int localId)
{
    syncListPageFavoriteIds();
    m_playlistDetailPage->loadPlaylist(localId);
    switchPage(m_playlistDetailPage);
}

void MainWindow::playMusicFromInfo(const MusicInfo &info)
{
    if (!info.playable) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("musicNotPlayable")), Toast::Info);
        return;
    }
    if (m_together && m_together->isActive()) {
        if (info.isLocalFile() || info.id <= 0) {
            Toast::show(this, QStringLiteral("一起听房间中无法播放本地音乐，请先离开一起听"),
                        Toast::Info);
            return;
        }
        m_together->playTrack(info.id);
        return;
    }
    if (info.isLocalFile()) {
        playLocalMusicInfo(info);
        return;
    }
    playMusicById(info.id, info.title, info.artist, info.coverUrl);
}

void MainWindow::openStemMixer(int musicId)
{
    if (musicId <= 0 || !m_engine || !m_apiClient)
        return;
    MusicInfo info = m_engine->currentMusic();
    if (info.id != musicId)
        return;
    if (info.isLocalFile()) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("musicNotPlayable")), Toast::Info);
        return;
    }

    ensureStemMixer();
    m_stemMixerDialog->show();
    m_stemMixerDialog->raise();
    m_stemMixerDialog->activateWindow();
}

void MainWindow::ensureStemMixer()
{
    if (!m_stemMixerDialog)
        m_stemMixerDialog = new StemMixerDialog(m_apiClient, m_engine, this);
}

void MainWindow::playAllMusic(const QList<MusicInfo> &songs, int startIndex)
{
    if (songs.isEmpty())
        return;

    const MusicInfo clicked = songs.value(startIndex);
    QList<MusicInfo> playableSongs;
    playableSongs.reserve(songs.size());
    for (const MusicInfo &song : songs) {
        if (song.playable)
            playableSongs.append(song);
    }
    if (playableSongs.isEmpty()) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("musicNotPlayable")), Toast::Info);
        return;
    }

    if (m_together && m_together->isActive()) {
        QList<int> ids;
        int roomStart = 0;
        for (int i = 0; i < playableSongs.size(); ++i) {
            const MusicInfo &song = playableSongs.at(i);
            if (song.id <= 0 || song.isLocalFile())
                continue;
            if (song.id == clicked.id)
                roomStart = ids.size();
            if (!ids.contains(song.id))
                ids.append(song.id);
        }
        if (ids.isEmpty()) {
            Toast::show(this, QStringLiteral("一起听只支持在线歌曲"), Toast::Info);
            return;
        }
        m_together->playTracks(ids, roomStart);
        return;
    }

    PlaylistManager::instance().clearPlaylist();
    PlaylistManager::instance().addAllToPlaylist(playableSongs);
    int index = 0;
    for (int i = 0; i < playableSongs.size(); ++i) {
        if (playableSongs.at(i).id == clicked.id) {
            index = i;
            break;
        }
    }
    playMusicFromInfo(playableSongs.at(index));
}

void MainWindow::queueAsNextTrack(const MusicInfo &info)
{
    if (m_together && m_together->isActive()) {
        if (info.isLocalFile() || info.id <= 0) {
            Toast::show(this, QStringLiteral("一起听房间中无法播放本地音乐，请先离开一起听"),
                        Toast::Info);
            return;
        }
        m_together->queueAsNext(info.id);
        return;
    }
    if (info.id <= 0 && info.localPath.isEmpty())
        return;

    const bool queued = PlaylistManager::instance().playNext(info);
    if (m_playlistPanel && m_playlistPanel->isDrawerOpen())
        m_playlistPanel->refresh();

    if (!queued) {
        // 队列里还没有正在播放的曲目：直接起播，否则「下一首」无从谈起
        playMusicFromInfo(info);
        return;
    }

    Toast::show(this, I18n::instance().tr(QStringLiteral("playNextAdded")), Toast::Success);
}

void MainWindow::openAudioFileFromPath(const QString &path)
{
    if (m_together && m_together->isActive()) {
        Toast::show(this, QStringLiteral("一起听房间中无法播放本地音乐，请先离开一起听"),
                    Toast::Info);
        return;
    }
    const QString local = LocalMusic::normalizeOpenPathArgument(path);
    if (local.isEmpty() || !LocalMusic::isSupportedLocalAudioFile(local))
        return;
    QFileInfo fi(local);
    if (!fi.exists() || !fi.isFile())
        return;

    const QString playbackPath = LocalMusic::resolveToPlayableLocalPath(local);
    if (playbackPath.isEmpty())
        return;

    show();
    raise();
    activateWindow();

    const quint64 openSeq = ++m_localOpenSeq;
    const MusicInfo info = LocalMusic::probeAndBuildInfo(playbackPath);
    if (openSeq == m_localOpenSeq && info.isLocalFile())
        playLocalMusicInfo(info);
}

void MainWindow::handleSsoCallback(const QUrl &url)
{
    if (url.scheme().compare(QStringLiteral("nekomusic"), Qt::CaseInsensitive) != 0
        || url.host().compare(QStringLiteral("sso"), Qt::CaseInsensitive) != 0
        || url.path() != QStringLiteral("/complete")) {
        return;
    }
    const QString handoff = QUrlQuery(url).queryItemValue(QStringLiteral("handoff"), QUrl::FullyDecoded);
    if (handoff.isEmpty()) {
        Toast::show(this, QStringLiteral("登录交接参数缺失，请重新登录"), Toast::Error);
        return;
    }
    if (!m_apiClient) {
        Toast::show(this, QStringLiteral("登录服务暂时不可用"), Toast::Error);
        return;
    }
    m_apiClient->claimSso(handoff, [this](bool ok, const QString &message,
                                          const QString &token, const QVariantMap &user,
                                          const QString &idToken) {
        if (!ok || token.isEmpty() || user.isEmpty()) {
            Toast::show(this, message.isEmpty() ? QStringLiteral("登录交接失败，请重新登录") : message,
                        Toast::Error);
            return;
        }
        UserManager::instance().setLoginInfo(token, user, idToken);
        for (QWidget *widget : QApplication::topLevelWidgets()) {
            if (auto *dialog = qobject_cast<LoginDialog *>(widget))
                dialog->accept();
        }
        show();
        raise();
        activateWindow();
        Toast::show(this, QStringLiteral("NekoAuth 登录成功"), Toast::Success);
    });
}

void MainWindow::handleTogetherLink(const QUrl &url)
{
    QString token;
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/')) && path.size() > 1)
        path.chop(1);
    if (url.scheme().compare(QStringLiteral("nekomusic"), Qt::CaseInsensitive) == 0
        && url.host().compare(QStringLiteral("together"), Qt::CaseInsensitive) == 0) {
        token = path.section(QLatin1Char('/'), 1, 1);
    } else if ((url.scheme() == QStringLiteral("https") || url.scheme() == QStringLiteral("http"))
               && path.startsWith(QStringLiteral("/together/"))) {
        token = path.section(QLatin1Char('/'), -1);
    }
    token = token.trimmed();
    if (token.isEmpty()) {
        Toast::show(this, QStringLiteral("一起听房间地址无效"), Toast::Error);
        return;
    }

    show();
    raise();
    activateWindow();

    if (!UserManager::instance().isLoggedIn()) {
        m_pendingTogetherToken = token;
        Toast::show(this, QStringLiteral("登录后即可加入一起听房间"), Toast::Info);
        LoginDialog dialog(this);
        dialog.exec();
        return;
    }

    m_pendingTogetherToken.clear();
    if (m_together)
        m_together->joinRoom(token);
}

void MainWindow::playLocalMusicInfo(const MusicInfo &info)
{
    if (m_together && m_together->isActive()) {
        Toast::show(this, QStringLiteral("一起听房间中无法播放本地音乐，请先离开一起听"),
                    Toast::Info);
        return;
    }
    if (!info.isLocalFile())
        return;

    m_isDownloading = false;
    disconnectDownloader();
    m_downloader->cancel();
    m_engine->stop();

    ++m_enginePlaySeq;
    const quint64 playSeq = m_enginePlaySeq;

    PlaylistManager::instance().addToPlaylist(info);

    const auto &pl = PlaylistManager::instance().playlist();
    for (int i = 0; i < pl.size(); ++i) {
        if (pl[i].id == info.id && pl[i].localPath == info.localPath) {
            PlaylistManager::instance().setCurrentIndex(i);
            break;
        }
    }

    if (m_playlistPanel && m_playlistPanel->isDrawerOpen())
        m_playlistPanel->refresh();

    m_playerBar->setCurrentMusicId(info.id);
    m_playerBar->setSongInfo(info.title, info.artist, info.coverUrl);
    m_playerBar->setFavoriteStatus(false);
    if (m_playerPage)
        m_playerPage->setFavoriteStatus(false);
    m_playerPage->setMusicInfo(info.id, info.title, info.artist, info.album, info.coverUrl);
    m_playerPage->loadLyricsForTrack(info);
    m_engine->setCurrentMusic(info);

    m_playerBar->setLoading(true);
    QTimer::singleShot(0, this, [this, info, playSeq]() {
        if (playSeq != m_enginePlaySeq)
            return;
        cancelStreamWatch();
        m_streamRetryActive = false;
        m_playerBar->setLoading(false);
        m_engine->play(QUrl::fromLocalFile(info.localPath));
    });
    refreshSystemMediaIntegration();
}

void MainWindow::createPlaylist()
{
    if (!m_apiClient || !UserManager::instance().isLoggedIn()) {
        return;
    }

    LineInputDialog dlg(this,
                        I18n::instance().tr(QStringLiteral("createPlaylist")),
                        I18n::instance().tr(QStringLiteral("playlistName")),
                        I18n::instance().tr(QStringLiteral("newPlaylist")),
                        QString(),
                        I18n::instance().tr(QStringLiteral("create")),
                        false);
    if (dlg.exec() != QDialog::Accepted)
        return;
    const QString name = dlg.value();
    if (name.isEmpty())
        return;

    m_apiClient->createPlaylist(name, QString(), [this](bool success, const QString &message, const QVariantMap &) {
        if (success) {
            m_sidebar->loadPlaylists();
        }
    });
}

void MainWindow::showAddToPlaylistDialog(const MusicInfo &music)
{
    QWidget *host = centralWidget();
    if (!host)
        return;

    if (m_addToPlaylistOverlay) {
        m_addToPlaylistOverlay->close();
        m_addToPlaylistOverlay = nullptr;
    }

    auto *overlay = new AddToPlaylistDialog(music, m_apiClient, host);
    m_addToPlaylistOverlay = overlay;
    connect(overlay, &AddToPlaylistDialog::playlistsChanged, this, [this]() {
        if (m_sidebar)
            m_sidebar->refreshPlaylists();
    });
    connect(overlay, &AddToPlaylistDialog::closed, this, [this]() {
        m_addToPlaylistOverlay = nullptr;
    });
    overlay->openOn(host);
    overlay->raise();
}

/** 批量版：一次把多首曲目加入同一个歌单（浮层内部逐首调用接口并报进度） */
void MainWindow::showAddToPlaylistDialogForSongs(const QList<MusicInfo> &songs)
{
    if (songs.isEmpty())
        return;

    QWidget *host = centralWidget();
    if (!host)
        return;

    if (m_addToPlaylistOverlay) {
        m_addToPlaylistOverlay->close();
        m_addToPlaylistOverlay = nullptr;
    }

    auto *overlay = new AddToPlaylistDialog(songs, m_apiClient, host);
    m_addToPlaylistOverlay = overlay;
    connect(overlay, &AddToPlaylistDialog::playlistsChanged, this, [this]() {
        if (m_sidebar)
            m_sidebar->refreshPlaylists();
    });
    connect(overlay, &AddToPlaylistDialog::closed, this, [this]() {
        m_addToPlaylistOverlay = nullptr;
    });
    overlay->openOn(host);
    overlay->raise();
}

void MainWindow::addToPlaylistFromPlayer(int musicId)
{
    if (musicId <= 0)
        return;

    showAddToPlaylistDialog(musicInfoForPlayerAction(musicId));
}

QWidget *MainWindow::playlistDrawerHost() const
{
    if (m_playerPageVisible && m_playerPage)
        return m_playerPage;
    return centralWidget();
}

void MainWindow::syncPlaylistDrawerGeometry()
{
    QWidget *host = playlistDrawerHost();
    if (!host || !m_playlistPanel)
        return;

    if (m_playlistPanel->parentWidget() != host)
        m_playlistPanel->setParent(host);
    if (m_playlistScrim && m_playlistScrim->parentWidget() != host)
        m_playlistScrim->setParent(host);

    if (m_playlistScrim)
        m_playlistScrim->setGeometry(host->rect());

    m_playlistPanel->syncToHost();
    if (m_playlistPanel->isDrawerOpen()) {
        m_playlistPanel->show();
        raisePlaylistDrawerStack();
    }
}

void MainWindow::raisePlaylistDrawerStack()
{
    if (!m_playlistPanel || !m_playlistPanel->isDrawerOpen())
        return;
    if (m_playlistScrim && m_playlistScrim->isVisible()) {
        m_playlistScrim->raise();
    }
    m_playlistPanel->raise();
}

void MainWindow::showPlaylistDrawer()
{
    if (!m_playlistPanel)
        return;
    if (m_commentPanel && m_commentPanel->isDrawerOpen())
        hideCommentDrawer();
    const bool fullPlayer = m_playerPageVisible && m_playerPage && playlistDrawerHost() == m_playerPage;
    if (m_playerBar)
        m_playerBar->setFloatingProgressSuppressed(true);
    m_playlistPanel->setFullPlayerMode(fullPlayer);
    syncPlaylistDrawerGeometry();
    if (m_playlistScrim) {
        auto *scrim = static_cast<PlaylistDrawerScrim *>(m_playlistScrim);
        scrim->setFullPlayerMode(fullPlayer);
        scrim->refreshBackdrop(playlistDrawerHost(), m_playlistPanel);
        scrim->fadeIn();
    }
    m_playlistPanel->openDrawer();
    if (fullPlayer && AppearanceSettings::instance().liquidGlassEnabled())
        m_playlistGlassRefresh->start();
    raisePlaylistDrawerStack();
}

void MainWindow::hidePlaylistDrawer()
{
    if (!m_playlistPanel || !m_playlistPanel->isDrawerOpen())
        return;
    m_playlistGlassRefresh->stop();
    if (m_playlistScrim)
        static_cast<PlaylistDrawerScrim *>(m_playlistScrim)->fadeOut();
    m_playlistPanel->closeDrawer();
}

void MainWindow::syncCommentDrawerGeometry()
{
    if (!m_commentPanel)
        return;
    QWidget *host = playlistDrawerHost();
    if (!host)
        return;
    if (m_commentPanel->parentWidget() != host)
        m_commentPanel->setParent(host);
    m_commentPanel->syncToHost();
    if (m_commentPanel->isDrawerOpen()) {
        m_commentPanel->show();
        m_commentPanel->raise();
    }
}

void MainWindow::hideCommentDrawer()
{
    if (m_commentPanel && m_commentPanel->isDrawerOpen())
        m_commentPanel->closeDrawer();
}

void MainWindow::toggleCommentDrawer(int musicId)
{
    if (!m_commentPanel)
        return;
    if (m_commentPanel->isDrawerOpen()) {
        hideCommentDrawer();
        return;
    }
    showCommentDrawerFor(musicId);
}

/** 无条件打开某首歌的评论抽屉（与 toggleCommentDrawer 共用，消息中心跳转用）。 */
void MainWindow::showCommentDrawerFor(int musicId)
{
    if (!m_commentPanel)
        return;
    if (m_playlistPanel && m_playlistPanel->isDrawerOpen())
        hidePlaylistDrawer();
    hideNotificationDrawer();
    syncCommentDrawerGeometry();
    m_commentPanel->openFor(musicId);
    m_commentPanel->show();
    m_commentPanel->raise();
}

void MainWindow::syncNotificationDrawerGeometry()
{
    if (!m_notificationPanel)
        return;
    QWidget *host = playlistDrawerHost();
    if (!host)
        return;
    if (m_notificationPanel->parentWidget() != host)
        m_notificationPanel->setParent(host);
    m_notificationPanel->syncToHost();
    if (m_notificationPanel->isDrawerOpen()) {
        m_notificationPanel->show();
        m_notificationPanel->raise();
    }
}

void MainWindow::toggleNotificationDrawer()
{
    if (!m_notificationPanel)
        return;
    if (m_notificationPanel->isDrawerOpen()) {
        hideNotificationDrawer();
        return;
    }
    if (!UserManager::instance().isLoggedIn()) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("notificationsLoginHint")),
                    Toast::Info);
        return;
    }
    if (m_playlistPanel && m_playlistPanel->isDrawerOpen())
        hidePlaylistDrawer();
    hideCommentDrawer();
    syncNotificationDrawerGeometry();
    m_notificationPanel->openDrawer();
    m_notificationPanel->raise();
}

void MainWindow::hideNotificationDrawer()
{
    if (m_notificationPanel && m_notificationPanel->isDrawerOpen())
        m_notificationPanel->closeDrawer();
}

/**
 * 消息中心点击一条消息：站内跳转路径形如 `/detail/{musicId}`。
 *
 * 客户端没有 web 的详情页路由，对应的「详情」就是这首歌的评论抽屉——消息本身
 * 也是评论回复，直接把评论区打开最贴合上下文，且不会打断当前播放。
 */
void MainWindow::openNotificationTarget(const QVariantMap &item)
{
    const QString link = item.value(QStringLiteral("link")).toString().trimmed();
    static const QString prefix = QStringLiteral("/detail/");
    if (!link.startsWith(prefix))
        return;
    bool ok = false;
    const int musicId = link.mid(prefix.size()).section(QLatin1Char('/'), 0, 0).toInt(&ok);
    if (ok && musicId > 0)
        showCommentDrawerFor(musicId);
}

/**
 * 站内消息到达时补一条系统通知。
 *
 * Linux 上没有托盘装不上时也能弹（直接走桌面通知服务）；Windows/macOS 沿用托盘气泡。
 */
void MainWindow::showSystemNotification(const QVariantMap &item)
{
    const QString title = item.value(QStringLiteral("title")).toString().trimmed();
    const QString body = item.value(QStringLiteral("body")).toString().trimmed();
    if (title.isEmpty() && body.isEmpty())
        return;
    popSystemNotification(
        title.isEmpty() ? I18n::instance().tr(QStringLiteral("notificationsTitle")) : title, body);
}

/**
 * 断线重连后补推漏掉的消息。
 *
 * 一条就照常弹；多条只弹一条汇总——反正桌面通知本来就复用同一个 id，逐条弹只会互相顶掉。
 */
void MainWindow::showMissedNotifications(const QVariantList &items)
{
    if (items.isEmpty())
        return;
    if (items.size() == 1) {
        showSystemNotification(items.constFirst().toMap());
        return;
    }
    popSystemNotification(I18n::instance().tr(QStringLiteral("notificationsTitle")),
                          I18n::instance().tr(QStringLiteral("systemNotifyMissedFmt"))
                              .arg(items.size()));
}

void MainWindow::popSystemNotification(const QString &title, const QString &body)
{
    if (!QSettings().value(QStringLiteral("notifications/system"), true).toBool())
        return;
    if (SystemNotifier::isSupported() && SystemNotifier::instance().notify(title, body))
        return;
    if (m_trayIcon && m_trayIcon->isVisible() && QSystemTrayIcon::supportsMessages())
        m_trayIcon->showMessage(title, body, QSystemTrayIcon::Information, 6000);
}

void MainWindow::onSystemNotificationClicked()
{
    onTrayShow();
    if (!m_notificationPanel)
        return;
    if (m_notificationPanel->isDrawerOpen()) {
        syncNotificationDrawerGeometry();
        return;
    }
    toggleNotificationDrawer();
}

void MainWindow::togglePlaylistPanel()
{
    if (!m_playlistPanel)
        return;
    if (m_playlistPanel->isDrawerOpen())
        hidePlaylistDrawer();
    else
        showPlaylistDrawer();
}

void MainWindow::playMusicFromPlaylist(int musicId)
{
    if (m_together && m_together->isActive()) {
        m_together->playTrack(musicId);
        return;
    }
    auto& manager = PlaylistManager::instance();
    const auto& playlist = manager.playlist();
    for (int i = 0; i < playlist.size(); ++i) {
        if (playlist[i].id == musicId) {
            manager.setCurrentIndex(i);
            playMusicFromInfo(playlist[i]);
            break;
        }
    }
}

void MainWindow::cancelStreamWatch()
{
    if (m_streamAttemptTimer) {
        m_streamAttemptTimer->stop();
        m_streamAttemptTimer->deleteLater();
        m_streamAttemptTimer = nullptr;
    }
    if (m_streamPlayConn) {
        disconnect(m_streamPlayConn);
        m_streamPlayConn = QMetaObject::Connection();
    }
    if (m_streamErrorConn) {
        disconnect(m_streamErrorConn);
        m_streamErrorConn = QMetaObject::Connection();
    }
}

void MainWindow::startRemotePlaybackWithBackgroundCache(int musicId, quint64 playSeq, const QUrl &remoteUrl,
                                                        bool pauseWhenReady, qint64 resumeMs)
{
    // 音质接口现在返回 200 + JSON：先解析成固定媒体地址，再交给播放器 / 下载器
    if (MusicUrlResolver::isMusicFileApiUrl(remoteUrl)) {
        MusicUrlResolver::instance().resolve(remoteUrl, this,
            [this, musicId, playSeq, pauseWhenReady, resumeMs]
            (bool ok, const QUrl &resolved, int status, const QString &message) {
                if (playSeq != m_enginePlaySeq)
                    return;
                if (!ok) {
                    m_playerBar->setLoading(false);
                    m_streamRetryActive = false;
                    if (status == 403) {
                        MusicInfo current = m_engine->currentMusic();
                        if (current.id == musicId) {
                            current.playable = false;
                            m_engine->setCurrentMusic(current);
                            PlaylistManager::instance().setPlayable(musicId, false);
                        }
                        Toast::show(this,
                                    I18n::instance().tr(QStringLiteral("musicNotPlayable")),
                                    Toast::Info);
                        QTimer::singleShot(0, this, &MainWindow::playNext);
                    } else if (!message.isEmpty()) {
                        Toast::show(this, message, Toast::Info);
                    }
                    return;
                }
                startResolvedRemotePlayback(musicId, playSeq, resolved,
                                            pauseWhenReady, resumeMs);
            });
        return;
    }
    startResolvedRemotePlayback(musicId, playSeq, remoteUrl, pauseWhenReady, resumeMs);
}

void MainWindow::startResolvedRemotePlayback(int musicId, quint64 playSeq, const QUrl &remoteUrl,
                                            bool pauseWhenReady, qint64 resumeMs)
{
    refreshPlayerMaxQuality(musicId);
    const QString quality = m_playerBar ? m_playerBar->selectedAudioQuality() : QStringLiteral("hq");
    // 音质标识必须以**当前选择**重新探测：否则 PlayerPage 的探测档位停留在
    // hq（或上一首的档位），切档后播放页仍显示旧音质。此处是远程（重）起播
    // 的唯一入口（含底栏切档重启），在此同步档位并触发探测。
    if (m_playerPage)
        m_playerPage->refreshAudioQuality(quality);
    QUrl effectiveUrl = remoteUrl;
    QUrlQuery query(effectiveUrl);
    if (!query.hasQueryItem(QStringLiteral("quality"))) {
        query.addQueryItem(QStringLiteral("quality"), quality);
        effectiveUrl.setQuery(query);
    }
    const QString cachedPath = MusicDownloader::cachedAudioFilePath(musicId, quality);
    if (QFile::exists(cachedPath)) {
#ifdef Q_OS_LINUX
        LinuxTmpfsCache::touchAudioCacheFile(cachedPath);
#endif
        // 已有整文件：本地播，避免单曲循环/切回已缓存曲时反复开 HTTP 流导致卡顿。
        // resumeMs > 0 时从断点续播（音质切换）。
        cancelStreamWatch();
        m_streamRetryActive = false;
        m_playerBar->setLoading(false);
        m_engine->playResuming(QUrl::fromLocalFile(cachedPath), resumeMs);
        if (pauseWhenReady)
            QTimer::singleShot(50, this, [this]() { m_engine->pause(); });
        return;
    }

    cancelStreamWatch();
    m_streamRetryActive = true;
    m_streamRemoteUrl = effectiveUrl;
    m_streamPauseWhenReady = pauseWhenReady;
    m_remoteStreamFailureCount = 0;

    attachStreamPlaybackGuards(musicId, playSeq);
    // 远程流从断点续播（音质切换断点续传）；resumeMs <= 0 等同从头。
    m_engine->playResuming(effectiveUrl, resumeMs);
}

void MainWindow::startBackgroundCacheDownload(int musicId, quint64 playSeq, const QUrl &url)
{
    const QString quality = m_playerBar ? m_playerBar->selectedAudioQuality() : QStringLiteral("hq");
    if (m_bgCacheFinishedConn) {
        disconnect(m_bgCacheFinishedConn);
        m_bgCacheFinishedConn = QMetaObject::Connection();
    }
    if (m_bgCacheErrorConn) {
        disconnect(m_bgCacheErrorConn);
        m_bgCacheErrorConn = QMetaObject::Connection();
    }

    m_bgCacheFinishedConn = connect(m_downloader, &MusicDownloader::downloadFinished, this,
        [this, playSeq, musicId](const QString &path) {
            if (playSeq != m_enginePlaySeq)
                return;
            qDebug() << "[后台缓存完成] id=" << musicId << path;
            if (m_playerPage && m_playerBar && m_playerBar->currentMusicId() == musicId)
                m_playerPage->refreshAudioQuality();
        });
    m_bgCacheErrorConn = connect(m_downloader, &MusicDownloader::downloadError, this,
        [this, playSeq, musicId](const QString &err) {
            if (playSeq != m_enginePlaySeq)
                return;
            qDebug() << "[后台缓存失败] id=" << musicId << err;
        });

    m_downloader->download(url, musicId, quality);
}

void MainWindow::refreshPlayerMaxQuality(int musicId)
{
    if (!m_apiClient || !m_playerBar || musicId <= 0 || m_qualityInfoMusicId == musicId)
        return;
    m_qualityInfoMusicId = musicId;
    m_apiClient->fetchMusicInfo(musicId, [this, musicId](bool ok, const QVariantMap &info) {
        if (!ok || !m_playerBar || m_playerBar->currentMusicId() != musicId)
            return;
        m_playerBar->setMaxQuality(info.value(QStringLiteral("maxQuality")).toString());
    });
}

void MainWindow::refreshMusicStats(int musicId)
{
    if (!m_playerBar || !m_playerPage)
        return;
    m_playerBar->setFavoriteCount(0);
    m_playerPage->setFavoriteCount(0);
    m_playerPage->setCommentCount(0);

    if (musicId <= 0 || !m_apiClient)
        return;

    m_apiClient->fetchMusicInfo(musicId, [this, musicId](bool ok, const QVariantMap &info) {
        if (!ok || !m_playerBar || m_playerBar->currentMusicId() != musicId)
            return;
        const int count = info.value(QStringLiteral("favoriteCount")).toInt();
        m_playerBar->setFavoriteCount(count);
        if (m_playerPage)
            m_playerPage->setFavoriteCount(count);
    });

    m_apiClient->fetchComments(musicId, 1, 1,
        [this, musicId](bool ok, const QString &, const QVariantMap &data) {
            if (!ok || !m_playerBar || m_playerBar->currentMusicId() != musicId)
                return;
            if (m_playerPage)
                m_playerPage->setCommentCount(data.value(QStringLiteral("totalComments")).toInt());
        });
}

void MainWindow::checkCurrentTrackPlayability()
{
    if (!m_engine || !m_apiClient || m_playabilityCheckInFlight)
        return;
    const MusicInfo current = m_engine->currentMusic();
    if (current.id <= 0 || current.isLocalFile() || !current.playable)
        return;

    m_playabilityCheckInFlight = true;
    const int musicId = current.id;
    m_apiClient->fetchMusicInfo(musicId, [this, musicId](bool ok, const QVariantMap &data) {
        m_playabilityCheckInFlight = false;
        if (!ok || !m_engine || m_engine->currentMusic().id != musicId)
            return;
        if (data.contains(QStringLiteral("playable"))
            && !data.value(QStringLiteral("playable")).toBool()) {
            handleCurrentTrackUnplayable(musicId);
        }
    });
}

void MainWindow::handleCurrentTrackUnplayable(int musicId)
{
    if (!m_engine || musicId <= 0 || m_engine->currentMusic().id != musicId)
        return;
    MusicInfo current = m_engine->currentMusic();
    if (!current.playable)
        return;

    current.playable = false;
    m_engine->setCurrentMusic(current);
    PlaylistManager::instance().setPlayable(musicId, false);
    MusicDownloader::purgeCachedAudio(musicId);

    m_isDownloading = false;
    disconnectDownloader();
    m_downloader->cancel();
    m_streamRetryActive = false;
    m_engine->stop();
    m_playerBar->setLoading(false);
    refreshSystemMediaIntegration();
    Toast::show(this, I18n::instance().tr(QStringLiteral("musicNotPlayable")), Toast::Info);
    playNext();
}

void MainWindow::refreshFavoriteCount(int musicId)
{
    if (musicId <= 0 || !m_apiClient)
        return;
    m_apiClient->fetchMusicInfo(musicId, [this, musicId](bool ok, const QVariantMap &info) {
        if (!ok || !m_playerBar || m_playerBar->currentMusicId() != musicId)
            return;
        const int count = info.value(QStringLiteral("favoriteCount")).toInt();
        m_playerBar->setFavoriteCount(count);
        if (m_playerPage)
            m_playerPage->setFavoriteCount(count);
    });
}

void MainWindow::attachStreamPlaybackGuards(int musicId, quint64 playSeq)
{
    cancelStreamWatch();
    m_streamFailHandledThisRound = false;

    m_streamAttemptTimer = new QTimer(this);
    m_streamAttemptTimer->setSingleShot(true);
    m_streamAttemptTimer->setInterval(kStreamReadyTimeoutMs);
    connect(m_streamAttemptTimer, &QTimer::timeout, this, [this, musicId, playSeq]() {
        QTimer *t = m_streamAttemptTimer;
        m_streamAttemptTimer = nullptr;
        if (t)
            t->deleteLater();
        if (playSeq != m_enginePlaySeq)
            return;
        if (m_engine->playbackState() == PlayerEngine::Playing)
            return;
        qDebug() << "[Music] 远程起播超时 id=" << musicId;
        handleRemoteStreamFailure(musicId, playSeq);
    });

    m_streamPlayConn = connect(m_engine, &PlayerEngine::stateChanged, this,
        [this, playSeq, musicId](PlayerEngine::PlaybackState st) {
            if (playSeq != m_enginePlaySeq || st != PlayerEngine::Playing)
                return;
            m_streamRetryActive = false;
            cancelStreamWatch();
            if (m_streamPauseWhenReady)
                QTimer::singleShot(50, this, [this]() { m_engine->pause(); });
            QTimer::singleShot(kBgCacheDelayMs, this, [this, playSeq, musicId]() {
                if (playSeq != m_enginePlaySeq || m_streamRemoteUrl.isEmpty())
                    return;
                startBackgroundCacheDownload(musicId, playSeq, m_streamRemoteUrl);
            });
        });

    m_streamErrorConn = connect(m_engine, &PlayerEngine::mediaError, this,
        [this, musicId, playSeq](const QString &err) {
            if (playSeq != m_enginePlaySeq)
                return;
            qDebug() << "[Music] 远程播放错误 id=" << musicId << err;
            handleRemoteStreamFailure(musicId, playSeq, true);
        });

    m_streamAttemptTimer->start();
}

void MainWindow::handleRemoteStreamFailure(int musicId, quint64 playSeq, bool midPlaybackError)
{
    if (playSeq != m_enginePlaySeq)
        return;
    if (midPlaybackError && m_midPlaybackRecoveryInFlight)
        return;
    if (!midPlaybackError && m_engine->playbackState() == PlayerEngine::Playing)
        return;
    if (!midPlaybackError && m_streamFailHandledThisRound)
        return;
    if (!midPlaybackError)
        m_streamFailHandledThisRound = true;
    if (midPlaybackError) {
        m_midPlaybackRecoveryInFlight = true;
        QTimer::singleShot(900, this, [this]() { m_midPlaybackRecoveryInFlight = false; });
    }

    const qint64 resumePos = midPlaybackError ? m_engine->position() : 0;
    m_engine->stop();
    m_downloader->cancel();
    if (m_bgCacheFinishedConn) {
        disconnect(m_bgCacheFinishedConn);
        m_bgCacheFinishedConn = QMetaObject::Connection();
    }
    if (m_bgCacheErrorConn) {
        disconnect(m_bgCacheErrorConn);
        m_bgCacheErrorConn = QMetaObject::Connection();
    }

    if (midPlaybackError) {
        const QString quality = m_playerBar ? m_playerBar->selectedAudioQuality() : QStringLiteral("hq");
        const QString cachedPath = MusicDownloader::cachedAudioFilePath(musicId, quality);
        if (QFile::exists(cachedPath)) {
            qDebug() << "[Music] 断流，改播完整缓存 id=" << musicId << "pos=" << resumePos;
            m_remoteStreamFailureCount = 0;
            m_streamRetryActive = false;
            cancelStreamWatch();
            m_playerBar->setLoading(false);
            m_engine->playLocalResuming(cachedPath, resumePos);
            return;
        }
        const QString partPath = MusicDownloader::cachedAudioFilePath(musicId, quality) + QStringLiteral(".part");
        if (QFileInfo(partPath).size() >= kMinPartResumeBytes) {
            qDebug() << "[Music] 断流，尝试从部分缓存续播 id=" << musicId << "pos=" << resumePos;
            m_remoteStreamFailureCount = 0;
            m_streamRetryActive = true;
            cancelStreamWatch();
            attachStreamPlaybackGuards(musicId, playSeq);
            m_engine->playLocalResuming(partPath, resumePos);
            return;
        }
    }

    m_remoteStreamFailureCount++;
    if (m_remoteStreamFailureCount >= 3) {
        m_streamRetryActive = false;
        cancelStreamWatch();
        m_playerBar->setLoading(false);
        qDebug() << "[Music] 远程播放失败已达 3 次，切下一首 id=" << musicId;
        playNext();
        return;
    }

    cancelStreamWatch();
    QTimer::singleShot(kStreamRetryDelayMs, this, [this, musicId, playSeq]() {
        if (playSeq != m_enginePlaySeq)
            return;
        m_streamRetryActive = true;
        attachStreamPlaybackGuards(musicId, playSeq);
        m_engine->play(m_streamRemoteUrl);
    });
}

void MainWindow::disconnectDownloader()
{
    qDebug() << "[MainWindow] disconnectDownloader called";
    cancelStreamWatch();
    if (m_finishedConn) {
        disconnect(m_finishedConn);
        m_finishedConn = QMetaObject::Connection();
    }
    if (m_errorConn) {
        disconnect(m_errorConn);
        m_errorConn = QMetaObject::Connection();
    }
    if (m_bufferConn) {
        disconnect(m_bufferConn);
        m_bufferConn = QMetaObject::Connection();
    }
    if (m_progressConn) {
        disconnect(m_progressConn);
        m_progressConn = QMetaObject::Connection();
    }
    if (m_bgCacheFinishedConn) {
        disconnect(m_bgCacheFinishedConn);
        m_bgCacheFinishedConn = QMetaObject::Connection();
    }
    if (m_bgCacheErrorConn) {
        disconnect(m_bgCacheErrorConn);
        m_bgCacheErrorConn = QMetaObject::Connection();
    }
}

void MainWindow::playNext()
{
    if (m_together && m_together->isActive()) {
        m_together->next();
        return;
    }
    qDebug() << "[MainWindow] playNext called";
    QElapsedTimer timer;
    timer.start();

    m_isDownloading = false;
    disconnectDownloader();
    m_downloader->cancel();
    m_engine->stop();
    if (timer.elapsed() >= 200) {
        qWarning().noquote() << QStringLiteral("[UI] playNext: engine->stop() 阻塞 GUI %1")
                                    .arg(AppLog::msText(timer.elapsed()));
    }

    ++m_enginePlaySeq;
    const quint64 playSeq = m_enginePlaySeq;

    auto& manager = PlaylistManager::instance();
    if (manager.count() == 0) return;

    int nextIdx = manager.nextIndex();
    if (manager.count() > 1
        && manager.currentIndex() >= 0
        && manager.currentIndex() < manager.playlist().size()
        && !manager.playlist().at(manager.currentIndex()).playable
        && manager.playMode() == QStringLiteral("single")) {
        // 单曲循环下当前曲已禁播，必须跳出当前索引，不能反复重播同一首。
        nextIdx = (manager.currentIndex() + 1) % manager.count();
    }
    int skipped = 0;
    while (nextIdx >= 0 && nextIdx < manager.count()
           && !manager.playlist().at(nextIdx).playable
           && skipped < manager.count()) {
        if (manager.playMode() == QStringLiteral("single")) {
            nextIdx = (nextIdx + 1) % manager.count();
        } else {
            manager.setCurrentIndex(nextIdx);
            nextIdx = manager.nextIndex();
        }
        ++skipped;
    }
    if (nextIdx < 0 || nextIdx >= manager.count()) {
        qWarning() << "[MainWindow] playNext: 无法取得下一首，队列大小:" << manager.count();
        return;
    }
    if (!manager.playlist().at(nextIdx).playable) {
        m_playerBar->setLoading(false);
        Toast::show(this, I18n::instance().tr(QStringLiteral("musicNotPlayable")), Toast::Info);
        return;
    }
    const MusicInfo info = manager.playlist()[nextIdx];
    manager.setCurrentIndex(nextIdx);

    // 与上一曲、点歌一致：立即同步播放栏与播放页（勿等 singleShot，避免播放页滞后）
    m_playerBar->setCurrentMusicId(info.id);
    m_playerBar->setSongInfo(info.title, info.artist, info.coverUrl);
    const bool favorited = checkIsFavorited(info.id);
    m_playerBar->setFavoriteStatus(favorited);
    if (m_playerPage)
        m_playerPage->setFavoriteStatus(favorited);
    m_playerPage->setMusicInfo(info.id, info.title, info.artist, info.album, info.coverUrl);
    m_playerPage->loadLyricsForTrack(info);
    m_engine->setCurrentMusic(info);

    // Refresh system media with the new song info immediately
    // This ensures MPRIS clients get the correct metadata even during stop() state
    refreshSystemMediaIntegration();

    QTimer::singleShot(80, this, [this, info, playSeq]() {
        if (playSeq != m_enginePlaySeq)
            return;

        if (info.isLocalFile()) {
            cancelStreamWatch();
            m_streamRetryActive = false;
            m_playerBar->setLoading(false);
            m_engine->play(QUrl::fromLocalFile(info.localPath));
            return;
        }

        m_playerBar->setLoading(true);
        const QUrl url(QStringLiteral("%1/api/music/file/%2").arg(Theme::kApiBase).arg(info.id));
        startRemotePlaybackWithBackgroundCache(info.id, playSeq, url, false);
    });
}

void MainWindow::playPrevious()
{
    if (m_together && m_together->isActive()) {
        m_together->previous();
        return;
    }
    qDebug() << "[MainWindow] playPrevious called";
    auto& manager = PlaylistManager::instance();
    if (manager.count() == 0) {
        qDebug() << "[MainWindow] Playlist is empty";
        Toast::show(this, tr("播放列表为空"));
        return;
    }

    m_isDownloading = false;
    disconnectDownloader();
    m_downloader->cancel();
    {
        QElapsedTimer stopTimer;
        stopTimer.start();
        m_engine->stop();
        if (stopTimer.elapsed() >= 200) {
            qWarning().noquote() << QStringLiteral("[UI] playPrevious: engine->stop() 阻塞 GUI %1")
                                        .arg(AppLog::msText(stopTimer.elapsed()));
        }
    }

    ++m_enginePlaySeq;
    const quint64 playSeq = m_enginePlaySeq;

    int prevIdx = manager.previousIndex();
    if (prevIdx < 0 || prevIdx >= manager.count()) {
        qWarning() << "[MainWindow] playPrevious: 无法取得上一首，队列大小:" << manager.count();
        return;
    }
    const MusicInfo info = manager.playlist()[prevIdx];

    qDebug() << "[切歌] 上一曲:" << info.title << "-" << info.artist << "(ID:" << info.id << ")";

    manager.setCurrentIndex(prevIdx);

    m_playerBar->setCurrentMusicId(info.id);
    m_playerBar->setSongInfo(info.title, info.artist, info.coverUrl);
    const bool favorited = checkIsFavorited(info.id);
    m_playerBar->setFavoriteStatus(favorited);
    if (m_playerPage)
        m_playerPage->setFavoriteStatus(favorited);
    m_playerPage->setMusicInfo(info.id, info.title, info.artist, info.album, info.coverUrl);
    m_playerPage->loadLyricsForTrack(info);
    m_engine->setCurrentMusic(info);

    // Refresh system media with the new song info immediately
    refreshSystemMediaIntegration();

    QTimer::singleShot(0, this, [this, info, playSeq]() {
        if (playSeq != m_enginePlaySeq)
            return;

        if (info.isLocalFile()) {
            cancelStreamWatch();
            m_streamRetryActive = false;
            m_playerBar->setLoading(false);
            m_engine->play(QUrl::fromLocalFile(info.localPath));
            return;
        }

        const QUrl url(QString::fromUtf8("%1/api/music/file/%2").arg(Theme::kApiBase).arg(info.id));
        qDebug() << "[音乐加载] 远程起播并并行缓存:" << url.toString();

        m_playerBar->setLoading(true);
        startRemotePlaybackWithBackgroundCache(info.id, playSeq, url, false);
    });
}

void MainWindow::playMusicById(int musicId, const QString &title, const QString &artist, const QString &coverUrl)
{
    if (musicId <= 0) return;
    if (m_together && m_together->isActive()) {
        m_together->playTrack(musicId);
        return;
    }

    m_isDownloading = false;
    disconnectDownloader();
    m_downloader->cancel();
    m_engine->stop();

    ++m_enginePlaySeq;
    const quint64 playSeq = m_enginePlaySeq;

    qDebug() << "[音乐加载] 播放音乐:" << title << "-" << artist << "(ID:" << musicId << ")";

    // 自动添加到播放队列（去重）
    MusicInfo mInfo;
    mInfo.id = musicId;
    mInfo.title = title;
    mInfo.artist = artist;
    mInfo.album = QString();
    mInfo.duration = 0;
    mInfo.coverUrl = coverUrl;
    PlaylistManager::instance().addToPlaylist(mInfo);

    // 更新当前索引到刚添加的音乐
    const auto& playlist = PlaylistManager::instance().playlist();
    for (int i = 0; i < playlist.size(); ++i) {
        if (playlist[i].id == musicId) {
            PlaylistManager::instance().setCurrentIndex(i);
            break;
        }
    }

    if (m_playlistPanel && m_playlistPanel->isDrawerOpen())
        m_playlistPanel->refresh();

    // Update player bar
    m_playerBar->setCurrentMusicId(musicId);
    m_playerBar->setSongInfo(title, artist, coverUrl);

    // 检查收藏状态
    bool isFavorited = checkIsFavorited(musicId);
    m_playerBar->setFavoriteStatus(isFavorited);
    if (m_playerPage)
        m_playerPage->setFavoriteStatus(isFavorited);

    // Update player page
    m_playerPage->setMusicInfo(musicId, title, artist, QString(), coverUrl);
    m_playerPage->loadLyricsForTrack(mInfo);

    // Set current music info for recent play tracking
    m_engine->setCurrentMusic(mInfo);

    const QUrl url(QString::fromUtf8("%1/api/music/file/%2").arg(Theme::kApiBase).arg(musicId));
    qDebug() << "[音乐加载] 远程起播并并行缓存:" << url.toString();

    m_playerBar->setLoading(true);
    startRemotePlaybackWithBackgroundCache(musicId, playSeq, url, false);
}

QRect MainWindow::playerPageOverlayGeometry() const
{
    if (QWidget *central = centralWidget())
        return central->rect();
    return rect();
}

void MainWindow::openPlayerPage()
{
    if (!m_playerPage || m_playerPageVisible)
        return;

    if (m_playlistPanel && m_playlistPanel->isDrawerOpen())
        hidePlaylistDrawer();
    if (m_commentPanel && m_commentPanel->isDrawerOpen())
        hideCommentDrawer();

    m_playerPageVisible = true;
    if (m_playerBar) {
        m_playerBar->setChromeVisible(false);
        m_playerBar->setCoverVisible(false);
        m_playerBar->hide();
    }

    QWidget *host = centralWidget();
    if (!host)
        host = this;
    const QRect area = playerPageOverlayGeometry();
    // 先挂到 host 但保持隐藏，低分辨率 render 主界面后再 show，避免全屏 grab 卡顿
    m_playerPage->setParent(host);
    m_playerPage->setGeometry(area);
    m_playerPage->move(0, area.height());
    m_playerPage->setOpenTransitionActive(true);
    const QPixmap snap = shellBackdropPixmapForSize(area.size());
    if (!snap.isNull())
        m_playerPage->setUnderlaySnapshot(snap, area.size());
    else
        m_playerPage->refreshUnderlayBackdrop(host, area.size());
    m_playerPage->show();
    m_playerPage->raise();
    syncPlayModeUi();
    applyDesktopLyricsEnabled(QSettings().value(QStringLiteral("desktopLyrics"), false).toBool(), false);

    auto *anim = new QPropertyAnimation(m_playerPage, "pos", this);
    anim->setDuration(Theme::kAnimNormal);
    anim->setStartValue(QPoint(0, area.height()));
    anim->setEndValue(QPoint(0, 0));
    anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(anim, &QPropertyAnimation::finished, this, [this]() {
        if (m_playerPage)
            m_playerPage->setOpenTransitionActive(false);
    });
    anim->start(QAbstractAnimation::DeleteWhenStopped);
}

void MainWindow::closePlayerPage()
{
    if (!m_playerPage || !m_playerPageVisible)
        return;

    if (m_commentPanel && m_commentPanel->isDrawerOpen())
        hideCommentDrawer();
    if (m_playlistPanel && m_playlistPanel->isDrawerOpen())
        hidePlaylistDrawer();

    const QRect area = playerPageOverlayGeometry();
    m_playerPage->setOpenTransitionActive(true);
    auto *anim = new QPropertyAnimation(m_playerPage, "pos", this);
    anim->setDuration(Theme::kAnimNormal);
    anim->setStartValue(m_playerPage->pos());
    anim->setEndValue(QPoint(0, area.height()));
    anim->setEasingCurve(QEasingCurve::InCubic);
    connect(anim, &QPropertyAnimation::finished, this, [this]() {
        if (m_playerPage)
            m_playerPage->setOpenTransitionActive(false);
        m_playerPageVisible = false;
        if (m_playerPage) {
            m_playerPage->hide();
            if (m_midWidget)
                m_playerPage->setParent(m_midWidget);
            m_playerPage->move(0, 0);
            m_playerPage->setGeometry(m_midWidget ? m_midWidget->rect() : QRect());
        }
        if (m_playerBar) {
            m_playerBar->show();
            m_playerBar->setCoverVisible(true);
            m_playerBar->setChromeVisible(true);
            m_playerBar->relayoutChrome();
        }
    });
    anim->start(QAbstractAnimation::DeleteWhenStopped);
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    if (m_shellBackdrop && centralWidget()) {
        m_shellBackdrop->setGeometry(centralWidget()->rect());
        scheduleShellBackdropRebuild(150);
    }
    if (m_playerPage) {
        if (m_playerPageVisible)
            m_playerPage->setGeometry(playerPageOverlayGeometry());
        else if (m_midWidget)
            m_playerPage->setGeometry(m_midWidget->rect());
    }
    if (m_playlistPanel && m_playlistPanel->isDrawerOpen()) {
        const bool fullPlayer = m_playerPageVisible && m_playerPage && playlistDrawerHost() == m_playerPage;
        m_playlistPanel->setFullPlayerMode(fullPlayer);
        syncPlaylistDrawerGeometry();
        if (m_playlistScrim) {
            auto *scrim = static_cast<PlaylistDrawerScrim *>(m_playlistScrim);
            scrim->setFullPlayerMode(fullPlayer);
            scrim->refreshBackdrop(playlistDrawerHost(), m_playlistPanel);
        }
    }
    if (m_commentPanel && m_commentPanel->isDrawerOpen())
        syncCommentDrawerGeometry();
    if (m_notificationPanel && m_notificationPanel->isDrawerOpen())
        syncNotificationDrawerGeometry();
    if (m_playerBar && m_playerBar->isVisible())
        m_playerBar->relayoutChrome();
    if (m_playlistPanel && m_playlistPanel->isDrawerOpen())
        raisePlaylistDrawerStack();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    // 最小化到托盘而不是直接退出
    hide();
    event->ignore();
}

bool MainWindow::event(QEvent *event)
{
    if (event->type() == QEvent::FileOpen) {
        auto *e = static_cast<QFileOpenEvent *>(event);
        const QUrl url = e->url();
        if (url.isValid()
            && url.scheme().compare(QStringLiteral("nekomusic"), Qt::CaseInsensitive) == 0) {
            if (url.host().compare(QStringLiteral("sso"), Qt::CaseInsensitive) == 0
                && url.path() == QStringLiteral("/complete")) {
                QTimer::singleShot(0, this, [this, url]() { handleSsoCallback(url); });
                return true;
            }
            if (url.host().compare(QStringLiteral("together"), Qt::CaseInsensitive) == 0) {
                QTimer::singleShot(0, this, [this, url]() { handleTogetherLink(url); });
                return true;
            }
        }
        const QString p = e->file();
        if (!p.isEmpty()) {
            QTimer::singleShot(0, this, [this, p]() { openAudioFileFromPath(p); });
        }
        return true;
    }
    return QMainWindow::event(event);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    // 鼠标侧键（Back）沿用标题栏返回按钮的页面历史。
    if (event->type() == QEvent::MouseButtonPress) {
        auto *mouseEvent = static_cast<QMouseEvent *>(event);
        auto *widget = qobject_cast<QWidget *>(watched);
        if (mouseEvent->button() == Qt::BackButton && widget && widget->window() == this) {
            navigateBack();
            return true;
        }
    }

    if (!isMaximized() && windowHandle()) {
        QWidget *w = qobject_cast<QWidget *>(watched);
        if (w && w->window() == this) {
            switch (event->type()) {
            case QEvent::MouseButtonPress: {
                auto *e = static_cast<QMouseEvent *>(event);
                if (e->button() == Qt::LeftButton) {
                    const Qt::Edges edges =
                        framelessResizeEdgesAt(this, e->globalPosition().toPoint());
                    if (edges) {
                        windowHandle()->startSystemResize(edges);
                        return true;
                    }
                }
                break;
            }
            case QEvent::MouseMove: {
                auto *e = static_cast<QMouseEvent *>(event);
                const Qt::Edges edges =
                    framelessResizeEdgesAt(this, e->globalPosition().toPoint());
                if (edges) {
                    const Qt::CursorShape shape = cursorForResizeEdges(edges);
                    const QCursor *cur = QApplication::overrideCursor();
                    if (!cur || cur->shape() != shape)
                        QApplication::setOverrideCursor(shape);
                } else if (QApplication::overrideCursor()) {
                    QApplication::restoreOverrideCursor();
                }
                break;
            }
            case QEvent::Leave: {
                if (QApplication::overrideCursor())
                    QApplication::restoreOverrideCursor();
                break;
            }
            default:
                break;
            }
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

void MainWindow::createTrayIcon()
{
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        m_trayIcon = new QSystemTrayIcon(this);
        m_trayMenu = new QMenu(this);
        
        // 设置托盘图标
        QIcon trayIcon(QStringLiteral(":/icons/app.png"));
        if (trayIcon.isNull())
            trayIcon = QApplication::windowIcon();
        m_trayIcon->setIcon(trayIcon);
        m_trayIcon->setToolTip("Neko歌姬计划");
        
        // 创建托盘菜单
        QAction *previousAction = new QAction("上一首", this);
        QAction *playPauseAction = new QAction("播放/暂停", this);
        QAction *nextAction = new QAction("下一首", this);
        QAction *micSyncAction = new QAction(I18n::instance().tr(QStringLiteral("micSyncSection")), this);
        micSyncAction->setCheckable(true);
        micSyncAction->setChecked(MicSyncController::instance().isEnabled());
        // Windows may install the bundled VB-CABLE helper when triggered.
        micSyncAction->setEnabled(true);
        connect(micSyncAction, &QAction::triggered, this, []() {
            MicSyncController::instance().toggle();
        });
        connect(&MicSyncController::instance(), &MicSyncController::enabledChanged, micSyncAction,
                &QAction::setChecked);
        QAction *showAction = new QAction("显示主窗口", this);
        QAction *quitAction = new QAction("退出", this);
        
        connect(previousAction, &QAction::triggered, this, &MainWindow::onTrayPrevious);
        connect(playPauseAction, &QAction::triggered, this, &MainWindow::onTrayPlayPause);
        connect(nextAction, &QAction::triggered, this, &MainWindow::onTrayNext);
        connect(showAction, &QAction::triggered, this, &MainWindow::onTrayShow);
        connect(quitAction, &QAction::triggered, this, &MainWindow::onTrayQuit);
        
        m_trayMenu->addAction(previousAction);
        m_trayMenu->addAction(playPauseAction);
        m_trayMenu->addAction(nextAction);
        m_trayMenu->addAction(micSyncAction);
        m_trayMenu->addSeparator();
        m_trayMenu->addAction(showAction);
        m_trayMenu->addSeparator();
        m_trayMenu->addAction(quitAction);
        
        m_trayIcon->setContextMenu(m_trayMenu);
        
        // 连接托盘图标激活信号
        connect(m_trayIcon, &QSystemTrayIcon::activated, this, &MainWindow::onTrayIconActivated);
        // Windows/macOS 的托盘气泡有点击回调；Linux 由 SystemNotifier 走 D-Bus
        connect(m_trayIcon, &QSystemTrayIcon::messageClicked, this,
                &MainWindow::onSystemNotificationClicked);
        
        // 显示托盘图标
        m_trayIcon->show();
    }
}

void MainWindow::onTrayIconActivated(QSystemTrayIcon::ActivationReason reason)
{
    if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
        onTrayShow();
    }
}

void MainWindow::onTrayPrevious()
{
    playPrevious();
}

void MainWindow::onTrayPlayPause()
{
    togglePlaybackForSystemUi();
}

void MainWindow::onTrayNext()
{
    playNext();
}

void MainWindow::onTrayShow()
{
    show();
    raise();
    activateWindow();
}

void MainWindow::onTrayQuit()
{
    // 真正退出应用
    QApplication::quit();
}

void MainWindow::downloadMusic(const MusicInfo &info)
{
    if (info.id <= 0 || info.isLocalFile())
        return;

    if (MusicDownloadManager::instance().isDownloaded(info.id)) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("alreadyDownloaded")), Toast::Info);
        return;
    }

    if (MusicDownloadManager::instance().downloadMusic(info)) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("downloadStarted")), Toast::Info);
    } else if (MusicDownloadManager::instance().isPending(info.id)) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("downloadingStatus")), Toast::Info);
    }
}

void MainWindow::downloadAllMusic(const QList<MusicInfo> &songs)
{
    auto &mgr = MusicDownloadManager::instance();
    const int queued = mgr.enqueueAll(songs);

    if (queued <= 0) {
        // 区分「这批歌还在下载中」和「这批歌都已经下载好了」，别误导用户
        bool alreadyQueued = false;
        for (const MusicInfo &info : songs) {
            if (mgr.isPending(info.id)) {
                alreadyQueued = true;
                break;
            }
        }
        Toast::show(this,
                    I18n::instance().tr(alreadyQueued ? QStringLiteral("downloadingStatus")
                                                      : QStringLiteral("allSongsDownloaded")),
                    Toast::Info);
        return;
    }

    Toast::show(this,
                I18n::instance().tr(QStringLiteral("batchDownloadStarted")).arg(queued),
                Toast::Info);
}

/** 批量编辑：批量下载直接复用「下载全部」的一次入队实现（内部已去重 + 一次 downloadsChanged） */
void MainWindow::downloadMusicBatch(const QList<MusicInfo> &songs)
{
    if (songs.isEmpty())
        return;
    downloadAllMusic(songs);
}

/**
 * 批量取消收藏：逐首 DELETE，收尾刷新一次收藏缓存。
 *
 * 刻意不复用 toggleFavorite —— 那是「开关」语义，对一首没收藏的歌会变成「添加收藏」，
 * 批量场景下点「取消收藏」却把歌加进收藏是错的，所以这里只处理确实已收藏的曲目。
 */
void MainWindow::unfavoriteMusicBatch(const QList<int> &musicIds)
{
    if (musicIds.isEmpty())
        return;

    if (!m_apiClient || !UserManager::instance().isLoggedIn()) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("pleaseLoginFirst")), Toast::Info);
        return;
    }

    QList<int> targets;
    targets.reserve(musicIds.size());
    for (int id : musicIds) {
        if (id > 0 && m_favoritesCache.contains(id) && !targets.contains(id))
            targets.append(id);
    }

    if (targets.isEmpty()) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("batchUnfavoriteNone")), Toast::Info);
        return;
    }

    const int total = targets.size();
    auto okCount = std::make_shared<int>(0);
    auto failCount = std::make_shared<int>(0);
    auto step = std::make_shared<std::function<void(int)>>();
    QPointer<MainWindow> self(this);

    *step = [this, self, targets, total, okCount, failCount, step](int index) {
        if (!self)
            return;
        if (index >= total) {
            // 全部结束后统一刷新一次收藏态，避免逐首刷新列表
            loadFavoritesCache();
            if (m_favoritesPage)
                m_favoritesPage->refresh();
            if (*failCount > 0) {
                Toast::show(this,
                            I18n::instance()
                                .tr(QStringLiteral("batchPartialDone"))
                                .arg(*okCount)
                                .arg(*failCount),
                            Toast::Info);
            } else {
                Toast::show(this, I18n::instance().tr(QStringLiteral("batchDone")).arg(*okCount),
                            Toast::Success);
            }
            return;
        }

        const int musicId = targets.at(index);
        QUrl url(QString::fromUtf8("%1/api/user/favorites/%2").arg(Theme::kApiBase).arg(musicId));
        QNetworkRequest req(url);
        req.setRawHeader("Authorization", UserManager::instance().token().toUtf8());

        auto *nam = new NekoNetworkAccessManager(this);
        auto *reply = nam->deleteResource(req);
        QObject::connect(reply, &QNetworkReply::finished, this,
                         [this, reply, nam, musicId, okCount, failCount, step, index]() {
                             reply->deleteLater();
                             nam->deleteLater();
                             if (reply->error() == QNetworkReply::NoError) {
                                 m_favoritesCache.removeAll(musicId);
                                 ++(*okCount);
                             } else {
                                 ++(*failCount);
                             }
                             (*step)(index + 1);
                         });
    };
    (*step)(0);
}

MusicInfo MainWindow::musicInfoForPlayerAction(int musicId) const
{
    if (musicId <= 0)
        return {};

    if (m_engine) {
        const MusicInfo &eng = m_engine->currentMusic();
        if (eng.id == musicId)
            return eng;
    }

    const auto &playlist = PlaylistManager::instance().playlist();
    for (const MusicInfo &m : playlist) {
        if (m.id == musicId)
            return m;
    }

    MusicInfo stub;
    stub.id = musicId;
    return stub;
}

void MainWindow::syncListPageDownloadState()
{
    if (m_favoritesPage)
        m_favoritesPage->refreshDownloadDisplay();
    if (m_recentPage)
        m_recentPage->refreshDownloadDisplay();
    if (m_playlistDetailPage)
        m_playlistDetailPage->refreshDownloadDisplay();
    if (m_searchPage)
        m_searchPage->refreshDownloadDisplay();
    if (m_artistDetailPage)
        m_artistDetailPage->refreshDownloadDisplay();
    if (m_hotMusicPage)
        m_hotMusicPage->refreshDownloadDisplay();
    if (m_latestMusicPage)
        m_latestMusicPage->refreshDownloadDisplay();
    if (m_dailyMusicPage)
        m_dailyMusicPage->refreshDownloadDisplay();
}

void MainWindow::toggleFavorite(int musicId)
{
    qDebug() << "[收藏] 切换收藏, musicId =" << musicId;
    qDebug() << "[收藏] m_apiClient =" << (m_apiClient != nullptr) << ", 登录状态 =" << UserManager::instance().isLoggedIn();

    if (musicId <= 0 || !m_apiClient) return;

    bool isFavorited = checkIsFavorited(musicId);
    qDebug() << "[收藏] 当前收藏状态 =" << isFavorited;

    if (isFavorited) {
        qDebug() << "[收藏] 正在取消收藏, musicId =" << musicId;
        QUrl url(QString::fromUtf8("%1/api/user/favorites/%2").arg(Theme::kApiBase).arg(musicId));
        QNetworkRequest req(url);
        req.setRawHeader("Authorization", UserManager::instance().token().toUtf8());

        auto *nam = new NekoNetworkAccessManager(this);
        auto *reply = nam->deleteResource(req);
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, musicId, nam]() {
            reply->deleteLater();
            nam->deleteLater();
            QByteArray body = reply->readAll();
            qDebug() << "[收藏] 取消收藏响应, 协议:" << httpProtocolLabel(reply)
                     << ", error =" << reply->error() << ", body =" << body;
            if (reply->error() == QNetworkReply::NoError) {
                m_favoritesCache.removeAll(musicId);
                m_playerBar->setFavoriteStatus(false);
                if (m_playerPage)
                    m_playerPage->setFavoriteStatus(false);
                refreshFavoriteCount(musicId);
                if (m_favoritesPage)
                    m_favoritesPage->refresh();
                syncListPageFavoriteIds();
                Toast::show(this, I18n::instance().tr("cancelFavoriteSuccess"), Toast::Success);
                qDebug() << "[收藏] 已从缓存移除并更新UI";
            } else {
                QString reason = reply->errorString();
                // 尝试从 JSON body 中提取错误信息
                QJsonDocument doc = QJsonDocument::fromJson(body);
                if (!doc.isNull() && doc.isObject()) {
                    QString msg = doc.object().value("message").toString();
                    if (!msg.isEmpty()) reason = msg;
                }
                Toast::show(this, I18n::instance().tr("cancelFavoriteFailed") + ": " + reason, Toast::Error);
            }
        });
    } else {
        qDebug() << "[收藏] 正在添加收藏, musicId =" << musicId;
        QUrl url(QString::fromUtf8("%1/api/user/favorites").arg(Theme::kApiBase));
        QNetworkRequest req(url);
        req.setRawHeader("Authorization", UserManager::instance().token().toUtf8());
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");

        QJsonObject obj;
        obj.insert("musicId", musicId);
        QJsonDocument doc(obj);

        auto *nam = new NekoNetworkAccessManager(this);
        auto *reply = nam->post(req, doc.toJson());
        QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, musicId, nam]() {
            reply->deleteLater();
            nam->deleteLater();
            QByteArray body = reply->readAll();
            qDebug() << "[收藏] 添加收藏响应, 协议:" << httpProtocolLabel(reply)
                     << ", error =" << reply->error() << ", body =" << body;
            if (reply->error() == QNetworkReply::NoError) {
                if (!m_favoritesCache.contains(musicId)) {
                    m_favoritesCache.append(musicId);
                }
                m_playerBar->setFavoriteStatus(true);
                if (m_playerPage)
                    m_playerPage->setFavoriteStatus(true);
                refreshFavoriteCount(musicId);
                syncListPageFavoriteIds();
                Toast::show(this, I18n::instance().tr("favoriteSuccess"), Toast::Success);
                qDebug() << "[收藏] 已加入缓存并更新UI";
            } else {
                QString reason = reply->errorString();
                QJsonDocument doc = QJsonDocument::fromJson(body);
                if (!doc.isNull() && doc.isObject()) {
                    QString msg = doc.object().value("message").toString();
                    if (!msg.isEmpty()) reason = msg;
                }
                Toast::show(this, I18n::instance().tr("favoriteFailed") + ": " + reason, Toast::Error);
            }
        });
    }
}

void MainWindow::copyCurrentTrackShare()
{
    if (!m_engine)
        return;
    QClipboard *clip = QGuiApplication::clipboard();
    if (!clip)
        return;

    const MusicInfo &m = m_engine->currentMusic();
    if (m.isLocalFile()) {
        if (m.localPath.isEmpty()) {
            Toast::show(this, I18n::instance().tr(QStringLiteral("shareNothingPlaying")), Toast::Error);
            return;
        }
        clip->setText(buildShareClipboardText(m));
        Toast::show(this, I18n::instance().tr(QStringLiteral("shareLocalCopied")), Toast::Success);
        return;
    }
    if (m.id <= 0) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("shareNothingPlaying")), Toast::Error);
        return;
    }
    clip->setText(buildShareClipboardText(m));
    Toast::show(this, I18n::instance().tr(QStringLiteral("shareOnlineCopied")), Toast::Success);
}

bool MainWindow::checkIsFavorited(int musicId)
{
    return m_favoritesCache.contains(musicId);
}

void MainWindow::loadFavoritesCache()
{
    qDebug() << "[收藏] 加载收藏缓存, 登录状态 =" << UserManager::instance().isLoggedIn();
    m_favoritesCache.clear();

    if (!UserManager::instance().isLoggedIn()) {
        qDebug() << "[收藏] 未登录，跳过加载";
        return;
    }
    if (!m_apiClient) {
        qWarning() << "[收藏] ApiClient 未初始化，跳过加载";
        return;
    }

    QPointer<MainWindow> self(this);
    m_apiClient->fetchFavorites([self](bool success, const QList<QVariantMap> &favorites) {
        if (!self)
            return;
        qDebug() << "[收藏] 获取收藏列表: success =" << success << ", 数量 =" << favorites.size();
        if (success) {
            for (const auto &fav : favorites) {
                int id = fav.value(QStringLiteral("id")).toInt();
                if (id > 0)
                    self->m_favoritesCache.append(id);
            }
            qDebug() << "[收藏] 缓存加载完成, 共" << self->m_favoritesCache.size() << "条";

            if (self->m_playerBar && self->m_playerBar->currentMusicId() > 0) {
                const int currentId = self->m_playerBar->currentMusicId();
                const bool isFavorited = self->m_favoritesCache.contains(currentId);
                self->m_playerBar->setFavoriteStatus(isFavorited);
                if (self->m_playerPage)
                    self->m_playerPage->setFavoriteStatus(isFavorited);
                qDebug() << "[收藏] 缓存加载后更新收藏状态, id =" << currentId << ", favorited =" << isFavorited;
            }
            self->syncListPageFavoriteIds();
        }
    });
}

void MainWindow::syncListPageFavoriteIds()
{
    const QSet<int> ids(m_favoritesCache.begin(), m_favoritesCache.end());
    // 播放队列抽屉的行内菜单也要按同一份收藏缓存显示「收藏 / 取消收藏」
    if (m_playlistPanel)
        m_playlistPanel->refreshFavoriteDisplay();
    if (m_playlistDetailPage)
        m_playlistDetailPage->setFavoritedMusicIds(ids);
    if (m_recentPage)
        m_recentPage->setFavoritedMusicIds(ids);
    if (m_downloadPage)
        m_downloadPage->setFavoritedMusicIds(ids);
    if (m_searchPage)
        m_searchPage->setFavoritedMusicIds(ids);
    if (m_artistDetailPage)
        m_artistDetailPage->setFavoritedMusicIds(ids);
    if (m_hotMusicPage)
        m_hotMusicPage->setFavoritedMusicIds(ids);
    if (m_latestMusicPage)
        m_latestMusicPage->setFavoritedMusicIds(ids);
    if (m_dailyMusicPage)
        m_dailyMusicPage->setFavoritedMusicIds(ids);
}

void MainWindow::maybePromptDefaultMusicPlayer()
{
    QSettings settings;
    if (settings.value(QStringLiteral("defaultMusicPlayer/skipPrompt"), false).toBool())
        return;
    if (m_defaultMusicPromptInFlight)
        return;

    m_defaultMusicPromptInFlight = true;
    QtConcurrent::run([]() {
        return DefaultMusicAppChecker::isDefaultMusicPlayer();
    }).then(this, [this](bool isDefault) {
        m_defaultMusicPromptInFlight = false;
        if (isDefault)
            return;

        QSettings settings;
        if (settings.value(QStringLiteral("defaultMusicPlayer/skipPrompt"), false).toBool())
            return;

        DefaultMusicPlayerDialog dlg(this);
        const int r = dlg.exec();
        if (dlg.dontAskAgain())
            settings.setValue(QStringLiteral("defaultMusicPlayer/skipPrompt"), true);
        if (r != QDialog::Accepted)
            return;

        auto setDefaultFuture = QtConcurrent::run([]() {
            DefaultMusicAppChecker::trySetAsDefaultMusicPlayer();
        });
        Q_UNUSED(setDefaultFuture);
    });
}

void MainWindow::checkForUpdates(bool showNoUpdateToast)
{
    // 防止重复检查
    if (m_updateChecker && m_updateDialog && m_updateDialog->isVisible()) {
        return;
    }

    m_updateChecker = new UpdateChecker(QString::fromUtf8(APP_VERSION), this);

    connect(m_updateChecker, &UpdateChecker::updateAvailable, this, [this](const UpdateInfo &info) {
        qDebug() << "[更新] 发现新版本:" << info.version << "下载链接:" << info.downloadUrl;
        m_updateDialog = new UpdateDialog(m_updateChecker->currentVersion(), info.version,
                                         info.downloadUrl, info.installKind, this);
        connect(m_updateChecker, &UpdateChecker::changelogReady,
                m_updateDialog, &UpdateDialog::setChangelog);
        connect(m_updateChecker, &UpdateChecker::changelogFailed,
                m_updateDialog, &UpdateDialog::setChangelogFailed);
        m_updateChecker->fetchChangelog(info.version);

        if (info.installKind == UpdateInstallKind::DownloadInstaller) {
            connect(m_updateDialog, &UpdateDialog::downloadRequested, this, [this](const QString &url) {
                m_updateChecker->downloadUpdate(url);
            });
            connect(m_updateChecker, &UpdateChecker::downloadProgress, m_updateDialog,
                    &UpdateDialog::showDownloadProgress);
            connect(m_updateChecker, &UpdateChecker::downloadFinished, m_updateDialog,
                    &UpdateDialog::showDownloadFinished);
            connect(m_updateChecker, &UpdateChecker::downloadFailed, m_updateDialog,
                    &UpdateDialog::showDownloadFailed);
        }

        m_updateDialog->exec();
        m_updateDialog->deleteLater();
        m_updateDialog = nullptr;
    });

    connect(m_updateChecker, &UpdateChecker::noUpdate, this, [this, showNoUpdateToast]() {
        qDebug() << "[更新] 已是最新版本";
        if (showNoUpdateToast)
            Toast::show(this, I18n::instance().tr("isLatest"), Toast::Info);
    });

    connect(m_updateChecker, &UpdateChecker::checkFailed, this, [](const QString &error) {
        qDebug() << "[更新] 检查失败:" << error;
    });

    m_updateChecker->checkForUpdates();
}

void MainWindow::syncPlayModeUi()
{
    QString mode = PlaylistManager::instance().playMode();
    if (m_together && m_together->isActive()) {
        const QString roomMode = m_together->playlist().value(QStringLiteral("repeatMode")).toString();
        if (roomMode == QStringLiteral("single_repeat"))
            mode = QStringLiteral("single");
        else if (roomMode == QStringLiteral("shuffle"))
            mode = QStringLiteral("random");
        else
            mode = QStringLiteral("list");
    }
    if (m_playerBar)
        m_playerBar->updatePlayModeBtn(mode);
    if (m_playerPage)
        m_playerPage->updatePlayModeBtn(mode);
}

void MainWindow::applyDesktopLyricsEnabled(bool enabled, bool showToast)
{
    qInfo().noquote() << QStringLiteral("[UI] 桌面歌词 -> %1").arg(enabled ? QStringLiteral("开") : QStringLiteral("关"));
    QSettings().setValue(QStringLiteral("desktopLyrics"), enabled);
    if (m_playerBar)
        m_playerBar->setDesktopLyricsChecked(enabled);
    if (m_playerPage)
        m_playerPage->setDesktopLyricsChecked(enabled);
    if (m_desktopLrc) {
        if (enabled)
            m_desktopLrc->showWindow();
        else
            m_desktopLrc->hideWindow();
    }
    if (showToast) {
        Toast::show(this, enabled ? I18n::instance().tr("desktopLyricsEnabled")
                                 : I18n::instance().tr("desktopLyricsDisabled"));
    }
}

void MainWindow::refreshSystemMediaIntegration()
{
    if (!m_systemMedia || !m_engine)
        return;
    if (m_together && m_together->isActive()) {
        const QVariantMap playback = m_together->playback();
        const QString currentEntryId =
            playback.value(QStringLiteral("currentEntryId")).toString();
        const QVariantList items = m_together->playlist().value(QStringLiteral("items")).toList();
        MusicInfo current;
        for (const QVariant &value : items) {
            const QVariantMap item = value.toMap();
            if (item.value(QStringLiteral("entryId")).toString() == currentEntryId) {
                current = musicInfoFromTogetherItem(item);
                break;
            }
        }
        const bool hasQueue = !items.isEmpty();
        m_systemMedia->updateCapabilities(hasQueue, hasQueue, current.id > 0);
        const QString roomMode =
            m_together->playlist().value(QStringLiteral("repeatMode")).toString();
        m_systemMedia->updateLoopShuffle(
            roomMode == QStringLiteral("single_repeat")
                ? QStringLiteral("single")
                : roomMode == QStringLiteral("shuffle") ? QStringLiteral("random")
                                                       : QStringLiteral("list"));
        m_systemMedia->syncVolumeFromEngine(m_engine->volume());
        m_systemMedia->updateFromEngineState(
            playback.value(QStringLiteral("playing")).toBool() ? PlayerEngine::Playing
                                                              : PlayerEngine::Paused);
        m_systemMedia->updateMetadata(current, m_engine->duration());
        return;
    }
    auto &mgr = PlaylistManager::instance();
    const bool hasQueue = mgr.count() > 0;
    const bool canSeek = m_engine->duration() > 0;
    qDebug() << "[SystemMedia] refreshSystemMediaIntegration: hasQueue =" << hasQueue
             << "canSeek =" << canSeek
             << "transportState =" << m_engine->transportStateForOs();
    m_systemMedia->updateCapabilities(hasQueue, hasQueue, canSeek);
    m_systemMedia->updateLoopShuffle(mgr.playMode());
    m_systemMedia->syncVolumeFromEngine(m_engine->volume());
    m_systemMedia->updateFromEngineState(m_engine->transportStateForOs());
    if (hasQueue && mgr.currentIndex() >= 0 && mgr.currentIndex() < mgr.playlist().size()) {
        const MusicInfo &info = mgr.playlist()[mgr.currentIndex()];
        m_systemMedia->updateMetadata(info, m_engine->duration());
    } else {
        MusicInfo empty;
        m_systemMedia->updateMetadata(empty, 0);
    }
}

void MainWindow::refreshDiscordPresence()
{
    auto &discord = DiscordPresence::instance();
    if (!m_engine) {
        discord.updatePlayback(MusicInfo{}, PlayerEngine::Stopped, 0, 0);
        return;
    }

    if (m_together && m_together->isActive()) {
        const QVariantMap playback = m_together->playback();
        const QString currentEntryId =
            playback.value(QStringLiteral("currentEntryId")).toString();
        const QVariantList items =
            m_together->playlist().value(QStringLiteral("items")).toList();
        MusicInfo current;
        for (const QVariant &value : items) {
            const QVariantMap item = value.toMap();
            if (item.value(QStringLiteral("entryId")).toString() == currentEntryId) {
                current = musicInfoFromTogetherItem(item);
                break;
            }
        }
        const bool playing = playback.value(QStringLiteral("playing")).toBool();
        DiscordPresence::TogetherInfo together;
        together.roomUrl = m_together->roomUrl();
        together.partyId = m_together->roomToken();
        const QVariantMap room = m_together->roomState();
        together.memberCount = room.value(QStringLiteral("memberCount"),
                                          m_together->members().size()).toInt();
        together.maxMembers =
            room.value(QStringLiteral("maxMembers"), 10).toInt();
        if (together.memberCount <= 0)
            together.memberCount = qMax(1, m_together->members().size());
        if (together.maxMembers <= 0)
            together.maxMembers = qMax(10, together.memberCount);
        discord.updatePlayback(
            current,
            playing ? PlayerEngine::Playing : PlayerEngine::Paused,
            m_together->estimatedPositionMs(),
            m_engine->duration(),
            together);
        return;
    }

    discord.updatePlayback(m_engine->currentMusic(), m_engine->transportStateForOs(),
                           m_engine->position(), m_engine->duration());
}

void MainWindow::togglePlaybackForSystemUi()
{
    if (!m_engine)
        return;
    if (m_together && m_together->isActive()) {
        m_together->togglePlayPause();
        return;
    }
    const MusicInfo current = m_engine->currentMusic();
    if (current.id > 0 && !current.isLocalFile() && !current.playable) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("musicNotPlayable")), Toast::Info);
        return;
    }
    QElapsedTimer timer;
    timer.start();
    const bool pausing = m_engine->isActuallyPlaying() && !m_engine->isFadingOut();
    qInfo().noquote() << QStringLiteral("[UI] 播放/暂停 -> %1").arg(pausing ? QStringLiteral("暂停") : QStringLiteral("播放"));
    if (pausing)
        m_engine->fadeOut();
    else
        m_engine->fadeIn();
    if (timer.elapsed() >= 200) {
        qWarning().noquote() << QStringLiteral("[UI] 播放/暂停处理耗时 %1（同步阻塞）")
                                    .arg(AppLog::msText(timer.elapsed()));
    }
}

void MainWindow::setupKeyboardShortcuts()
{
    auto &global = GlobalShortcutController::instance();
    MicSyncController::instance().setPlayerEngine(m_engine);
    global.setHostWindow(windowHandle());
    connect(&global, &GlobalShortcutController::playPauseTriggered, this,
            &MainWindow::togglePlaybackForSystemUi);
    connect(&global, &GlobalShortcutController::nextTrackTriggered, this, &MainWindow::playNext);
    connect(&global, &GlobalShortcutController::previousTrackTriggered, this,
            &MainWindow::playPrevious);
    connect(&global, &GlobalShortcutController::micSyncTriggered, this, []() {
        MicSyncController::instance().toggle();
    });
    connect(&global, &GlobalShortcutController::desktopLyricsToggleTriggered, this, [this]() {
        const bool enabled = QSettings().value(QStringLiteral("desktopLyrics"), false).toBool();
        applyDesktopLyricsEnabled(!enabled, true);
    });

    auto &micSync = MicSyncController::instance();
    connect(&micSync, &MicSyncController::enabledChanged, this, [this](bool enabled) {
        if (enabled) {
            Toast::show(this,
                        I18n::instance().tr(QStringLiteral("micSyncEnabled"))
                            .arg(MicSyncController::deviceName()),
                        Toast::Success, 5200);
        } else {
            Toast::show(this, I18n::instance().tr(QStringLiteral("micSyncDisabled")), Toast::Info);
        }
    });
    connect(&micSync, &MicSyncController::failed, this, [this](const QString &reason) {
        Toast::show(this, reason, Toast::Error, 5200);
    });

    connect(&AppShortcuts::instance(), &AppShortcuts::shortcutsChanged, &global,
            &GlobalShortcutController::scheduleRebindAfterSettingsChange);
    connect(&global, &GlobalShortcutController::bindingFailed, this,
            [this](const QString &reason) {
                Toast::show(this, reason, Toast::Info, 4500);
            });

    QTimer::singleShot(0, this, [this]() {
        GlobalShortcutController::instance().setHostWindow(windowHandle());
        GlobalShortcutController::instance().start();
    });
}

void MainWindow::reloadKeyboardShortcuts()
{
    GlobalShortcutController::instance().rebind();
}

void MainWindow::resumePlaybackForSystemUi()
{
    if (!m_engine)
        return;
    if (m_together && m_together->isActive()) {
        m_together->resume();
        return;
    }
    const MusicInfo current = m_engine->currentMusic();
    if (current.id > 0 && !current.isLocalFile() && !current.playable) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("musicNotPlayable")), Toast::Info);
        return;
    }
    if (!m_engine->isActuallyPlaying())
        m_engine->fadeIn();
}

void MainWindow::pausePlaybackForSystemUi()
{
    if (!m_engine)
        return;
    if (m_together && m_together->isActive()) {
        m_together->pause();
        return;
    }
    if (m_engine->isActuallyPlaying())
        m_engine->fadeOut();
}

void MainWindow::seekPlaybackForUi(qint64 positionMs)
{
    if (!m_engine)
        return;
    positionMs = qMax<qint64>(0, positionMs);
    if (m_together && m_together->isActive()) {
        m_together->seekTo(positionMs);
        return;
    }
    m_engine->setPosition(positionMs);
    if (m_systemMedia)
        m_systemMedia->notifySeeked(positionMs * 1000);
}

void MainWindow::toggleTogetherRoom()
{
    if (!m_together)
        return;
    if (m_together->isActive()) {
        QApplication::clipboard()->setText(m_together->roomUrl());
        Toast::show(this, QStringLiteral("一起听房间链接已复制"), Toast::Success);
        return;
    }
    if (!UserManager::instance().isLoggedIn()) {
        Toast::show(this, I18n::instance().tr(QStringLiteral("loginRequired")), Toast::Info);
        LoginDialog dialog(this);
        dialog.exec();
        return;
    }

    const MusicInfo current = m_engine ? m_engine->currentMusic() : MusicInfo{};
    const int musicId = current.id > 0 && !current.isLocalFile() ? current.id : 0;
    m_together->createWithMusic(musicId);
}

void MainWindow::startTogetherTrack(const QVariantMap &item, bool startPaused)
{
    const MusicInfo info = musicInfoFromTogetherItem(item);
    if (info.id <= 0 || !m_engine || !m_playerBar || !m_playerPage)
        return;

    m_isDownloading = false;
    disconnectDownloader();
    m_downloader->cancel();
    m_engine->stop();

    ++m_enginePlaySeq;
    const quint64 playSeq = m_enginePlaySeq;

    m_playerBar->setCurrentMusicId(info.id);
    m_playerBar->setSongInfo(info.title, info.artist, info.coverUrl);
    const bool favorited = checkIsFavorited(info.id);
    m_playerBar->setFavoriteStatus(favorited);
    m_playerPage->setFavoriteStatus(favorited);
    m_playerPage->setMusicInfo(info.id, info.title, info.artist, info.album, info.coverUrl);
    m_playerPage->loadLyricsForTrack(info);
    m_engine->setCurrentMusic(info);
    refreshSystemMediaIntegration();

    m_playerBar->setLoading(true);
    const QUrl url(QString::fromUtf8("%1/api/music/file/%2")
                       .arg(QString::fromUtf8(Theme::kApiBase))
                       .arg(info.id));
    startRemotePlaybackWithBackgroundCache(info.id, playSeq, url, startPaused);

    QTimer::singleShot(350, this, &MainWindow::applyTogetherPlayback);
    QTimer::singleShot(900, this, &MainWindow::applyTogetherPlayback);
    QTimer::singleShot(1800, this, &MainWindow::applyTogetherPlayback);
}

void MainWindow::applyTogetherPlayback()
{
    if (!m_together || !m_together->isActive() || !m_engine)
        return;

    const QVariantMap playback = m_together->playback();
    const QString currentEntryId =
        playback.value(QStringLiteral("currentEntryId")).toString();
    const QVariantList items = m_together->playlist().value(QStringLiteral("items")).toList();
    QVariantMap currentItem;
    for (const QVariant &value : items) {
        const QVariantMap item = value.toMap();
        if (item.value(QStringLiteral("entryId")).toString() == currentEntryId) {
            currentItem = item;
            break;
        }
    }

    const MusicInfo currentTrack = musicInfoFromTogetherItem(currentItem);
    if (currentTrack.id <= 0) {
        m_playerBar->setLoading(false);
        if (m_engine->isActuallyPlaying() && !m_engine->isFadingOut())
            m_engine->fadeOut();
        return;
    }

    const bool roomPlaying = playback.value(QStringLiteral("playing")).toBool();
    const bool differentTrack =
        m_engine->currentMusic().id != currentTrack.id
        || m_playerBar->currentMusicId() != currentTrack.id;
    if (differentTrack) {
        startTogetherTrack(currentItem, !roomPlaying);
        return;
    }

    // 远程流首帧未就绪时 duration 仍为 0，此时 setPosition 会被 Qt 后端丢弃；
    // 等下一轮定时校正再对齐，且每次都重新计算目标进度。
    if (m_engine->duration() <= 0)
        return;

    m_playerBar->setLoading(false);

    qint64 target = m_together->estimatedPositionMs();
    const qint64 duration = m_engine->duration();
    target = qBound<qint64>(0, target, duration);
    if (qAbs(m_engine->position() - target) > 500)
        m_engine->setPosition(target);

    if (roomPlaying && !m_engine->isActuallyPlaying() && !m_engine->isFadingOut())
        m_engine->fadeIn();
    else if (!roomPlaying && m_engine->isActuallyPlaying() && !m_engine->isFadingOut())
        m_engine->fadeOut();

    refreshSystemMediaIntegration();
}

void MainWindow::syncTogetherUi()
{
    const bool active = m_together && m_together->isActive();
    const bool connected = m_together && m_together->isConnected();
    if (m_playerBar)
        m_playerBar->setTogetherActive(active);
    if (m_playerPage) {
        m_playerPage->setTogetherState(
            active, m_together ? m_together->members() : QVariantList(), connected);
    }
    if (m_playlistPanel) {
        m_playlistPanel->setTogetherState(
            active, m_together ? m_together->playlist() : QVariantMap(), connected);
    }
    syncPlayModeUi();
    refreshSystemMediaIntegration();
}
