#pragma once

/**
 * @file mainwindow.h
 * @brief 主窗口 — 日系动漫风
 *
 * 无边框窗口：
 * TitleBar(56) + Sidebar(240) | HomePage + PlayerBar(80)
 */

#include <QMainWindow>
#include <QEvent>
#include <QUrl>
#include <QList>
#include <QVariantMap>
#include <QVariantList>
#include <QStackedWidget>
#include <QSystemTrayIcon>
#include <QPixmap>
#include <QSize>
#include <QPainter>
#include <QRect>
#include "core/musicinfo.h"
#include "theme/thememanager.h"

class QCloseEvent;
class TitleBar;
class Sidebar;
class HomePage;
class SettingsPage;
class FavoritesPage;
class RecentPage;
class DownloadPage;
class PlayerBar;
class PlayerEngine;
class MusicDownloader;
class MusicListPage;
class PlayerPage;
class QMenu;
class QTimer;
class PlaylistDetailPage;
class AddToPlaylistDialog;
class PlaylistPanel;
class CommentPanel;
class NotificationPanel;
class SearchPage;
class ArtistDetailPage;
class VipPage;
class ApiClient;
class UpdateChecker;
class UpdateDialog;
class SearchPage;
class DesktopLrc;
class SystemMediaController;
class McpServer;
class McpBridge;
class TogetherRoomClient;
class StemMixerDialog;

class MainWindow : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    /** 资源管理器「打开方式」或命令行传入的本地音频路径（mp3/flac/wav 等） */
    void openAudioFileFromPath(const QString &path);
    /** 处理 nekomusic://sso/complete?handoff=... 登录回跳。 */
    void handleSsoCallback(const QUrl &url);
    /** 处理 nekomusic://together/{token} 房间邀请链接。 */
    void handleTogetherLink(const QUrl &url);

    void paintShellBackdrop(QPainter &p, const QRect &r) const;
    /** 供播放页模糊底图复用，避免再次 render 整窗。 */
    QPixmap shellBackdropPixmapForSize(const QSize &size);
    /** 当前用于绘制窗口背景的缓存（列表边缘渐隐取样用，随壁纸/主题重建）。 */
    QPixmap shellBackdropCachePixmap() const { return m_shellBackdropCache; }

protected:
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
#endif
    void resizeEvent(QResizeEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    bool event(QEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private slots:
    void onTrayIconActivated(QSystemTrayIcon::ActivationReason reason);
    void onTrayPrevious();
    void onTrayPlayPause();
    void onTrayNext();
    void onTrayShow();
    void onTrayQuit();

private:
    void setupUi();
    void loadStyleSheet();
    void applyTheme();
    void scheduleShellBackdropRebuild(int delayMs = 120);
    void rebuildShellBackdropCache();
    void updateChromeForShellBackdrop();
    void switchPage(QWidget *target);
    void navigateBack();
    void showMusicListPage(bool isHot);
    void showDailyRecommendationsPage();
    void showPlaylistDetailPage(int localId);
    void playMusicById(int musicId, const QString &title, const QString &artist, const QString &coverUrl = QString());
    void playMusicFromInfo(const MusicInfo &info);
    /** 打开当前在线曲目的服务端人声/伴奏分离播放器。 */
    void openStemMixer(int musicId);
    void ensureStemMixer();
    /** 「播放全部」：房间里原子替换临时列表并从指定位置起播，否则走本机队列。 */
    void playAllMusic(const QList<MusicInfo> &songs, int startIndex = 0);
    /** 「下一首播放」：把曲目插到当前曲目之后并强制下一首为它 */
    void queueAsNextTrack(const MusicInfo &info);
    void playLocalMusicInfo(const MusicInfo &info);
    void createTrayIcon();
    void createPlaylist();
    void showAddToPlaylistDialog(const MusicInfo &music);
    void addToPlaylistFromPlayer(int musicId);
    MusicInfo musicInfoForPlayerAction(int musicId) const;
    void togglePlaylistPanel();
    void toggleCommentDrawer(int musicId);
    void hideCommentDrawer();
    void showCommentDrawerFor(int musicId);
    void toggleNotificationDrawer();
    void hideNotificationDrawer();
    void syncNotificationDrawerGeometry();
    /** 消息中心点击一条消息：按 link 跳到对应内容 */
    void openNotificationTarget(const QVariantMap &item);
    /** 新消息到达时弹一条系统通知（可在设置里关闭） */
    void showSystemNotification(const QVariantMap &item);
    /** 断线重连后补拉到的漏推消息：一条正常弹，多条只弹一条汇总 */
    void showMissedNotifications(const QVariantList &items);
    /** 系统通知的实际出口：Linux 走 D-Bus，其余平台回退托盘气泡 */
    void popSystemNotification(const QString &title, const QString &body);
    /** 点击系统通知：唤起窗口并打开消息中心 */
    void onSystemNotificationClicked();
    void showPlaylistDrawer();
    void hidePlaylistDrawer();
    QWidget *playlistDrawerHost() const;
    void syncPlaylistDrawerGeometry();
    /** 评论抽屉：与播放队列抽屉互斥，跟随播放页宿主 */
    void syncCommentDrawerGeometry();
    void raisePlaylistDrawerStack();
    void playMusicFromPlaylist(int musicId);
    void playNext();
    void playPrevious();
    void toggleFavorite(int musicId);
    void downloadMusic(const MusicInfo &info);
    void downloadAllMusic(const QList<MusicInfo> &songs);
    /** 批量编辑：批量下载（复用「下载全部」的一次入队实现） */
    void downloadMusicBatch(const QList<MusicInfo> &songs);
    /** 批量编辑：批量加入歌单（浮层支持一次多首） */
    void showAddToPlaylistDialogForSongs(const QList<MusicInfo> &songs);
    /** 批量编辑：批量取消收藏（只取消已收藏的，不会误把没收藏的加进去） */
    void unfavoriteMusicBatch(const QList<int> &musicIds);
    void syncListPageDownloadState();
    void copyCurrentTrackShare();
    /** @param showNoUpdateToast 为 true 时表示用户从设置页手动检查，已是最新版本时弹出 Toast */
    void checkForUpdates(bool showNoUpdateToast = false);
    void refreshSystemMediaIntegration();
    void refreshDiscordPresence();
    void syncPlayModeUi();
    void applyDesktopLyricsEnabled(bool enabled, bool showToast = false);
    void togglePlaybackForSystemUi();
    void resumePlaybackForSystemUi();
    void pausePlaybackForSystemUi();
    void seekPlaybackForUi(qint64 positionMs);
    void toggleTogetherRoom();
    void applyTogetherPlayback();
    void startTogetherTrack(const QVariantMap &item, bool startPaused);
    void syncTogetherUi();
    void setupKeyboardShortcuts();
    void reloadKeyboardShortcuts();
    /** 创建内置 MCP 服务端与播放器工具桥，并绑定设置页。 */
    void setupMcpServer();
    /** 依据 QSettings 启动/停止/重启 MCP 服务端。 */
    void applyMcpSettings();

    /** 打开/关闭全屏播放页（SPlayer：隐藏底栏 MainPlayer，播放页铺满窗口） */
    void openPlayerPage();
    void closePlayerPage();
    QRect playerPageOverlayGeometry() const;

private:
    void maybePromptDefaultMusicPlayer();

    bool checkIsFavorited(int musicId);
    void loadFavoritesCache();
    void syncListPageFavoriteIds();
    void disconnectDownloader();
    void cancelStreamWatch();
    /** 播放始终走 HTTP 远程 URL；并行触发本地缓存（无文件则下载，已有则下载器立即完成）。
     *  @param resumeMs 起播后跳转到的位置（ms，<0/0 = 从头；音质切换断点续传用）。 */
    void startRemotePlaybackWithBackgroundCache(int musicId, quint64 playSeq, const QUrl &remoteUrl,
                                                bool pauseWhenReady = false, qint64 resumeMs = -1);
    /** 已拿到固定媒体地址后的起播实现；[startRemotePlaybackWithBackgroundCache] 负责先做音质解析。 */
    void startResolvedRemotePlayback(int musicId, quint64 playSeq, const QUrl &remoteUrl,
                                     bool pauseWhenReady, qint64 resumeMs);
    void refreshPlayerMaxQuality(int musicId);
    /** 拉取并刷新当前曲目的收藏数 / 评论数角标 */
    void refreshMusicStats(int musicId);
    /** 当前在线曲目的播放权限复核；禁播后停止播放但保留队列数据。 */
    void checkCurrentTrackPlayability();
    void handleCurrentTrackUnplayable(int musicId);
    /** 仅刷新收藏数（收藏状态变更后调用） */
    void refreshFavoriteCount(int musicId);
    void startBackgroundCacheDownload(int musicId, quint64 playSeq, const QUrl &url);
    void attachStreamPlaybackGuards(int musicId, quint64 playSeq);
  /** @param midPlaybackError true=播放中途断流（Demuxing failed 等），需强制恢复 */
    void handleRemoteStreamFailure(int musicId, quint64 playSeq, bool midPlaybackError = false);

    bool m_switching = false;
    bool m_navigatingBack = false;
    /** 页面切换序号：动画被意外中断时用它判断「还是不是同一次切换」，避免卡死。 */
    quint64 m_switchToken = 0;
    bool m_playerPageVisible = false;
    QList<QWidget *> m_pageHistory;
    TitleBar *m_titleBar = nullptr;
    Sidebar *m_sidebar = nullptr;
    HomePage *m_homePage = nullptr;
    SettingsPage *m_settingsPage = nullptr;
    FavoritesPage *m_favoritesPage = nullptr;
    RecentPage *m_recentPage = nullptr;
    DownloadPage *m_downloadPage = nullptr;
    MusicListPage *m_hotMusicPage = nullptr;
    MusicListPage *m_latestMusicPage = nullptr;
    MusicListPage *m_dailyMusicPage = nullptr;
    PlayerPage *m_playerPage = nullptr;
    PlaylistDetailPage *m_playlistDetailPage = nullptr;
    SearchPage *m_searchPage = nullptr;
    ArtistDetailPage *m_artistDetailPage = nullptr;
    VipPage *m_vipPage = nullptr;
    PlaylistPanel *m_playlistPanel = nullptr;
    CommentPanel *m_commentPanel = nullptr;
    NotificationPanel *m_notificationPanel = nullptr;
    QWidget *m_playlistScrim = nullptr;
    PlayerBar *m_playerBar = nullptr;
    QWidget *m_midWidget = nullptr;
    QWidget *m_contentColumn = nullptr;
    QStackedWidget *m_stack = nullptr;
    PlayerEngine *m_engine = nullptr;
    MusicDownloader *m_downloader = nullptr;
    ApiClient *m_apiClient = nullptr;
    QSystemTrayIcon *m_trayIcon = nullptr;
    QMenu *m_trayMenu = nullptr;
    QList<int> m_favoritesCache;  // 缓存已收藏的音乐ID
    UpdateChecker *m_updateChecker = nullptr;
    UpdateDialog *m_updateDialog = nullptr;
    DesktopLrc *m_desktopLrc = nullptr;
    SystemMediaController *m_systemMedia = nullptr;
    McpServer *m_mcpServer = nullptr;
    McpBridge *m_mcpBridge = nullptr;
    TogetherRoomClient *m_together = nullptr;
    StemMixerDialog *m_stemMixerDialog = nullptr;
    QTimer *m_togetherSyncTimer = nullptr;
    QString m_pendingTogetherToken;

    // Download state
    bool m_isDownloading = false;
    /** 每次切歌递增；延后回调里若与当前不一致则丢弃，避免叠多个 singleShot 播错文件。 */
    quint64 m_enginePlaySeq = 0;

    // Downloader signal connections
    QMetaObject::Connection m_finishedConn;
    QMetaObject::Connection m_errorConn;
    QMetaObject::Connection m_bufferConn;
    QMetaObject::Connection m_progressConn;
    QMetaObject::Connection m_bgCacheFinishedConn;
    QMetaObject::Connection m_bgCacheErrorConn;
    QMetaObject::Connection m_streamPlayConn;
    QMetaObject::Connection m_streamErrorConn;
    AddToPlaylistDialog *m_addToPlaylistOverlay = nullptr;
    QTimer *m_streamAttemptTimer = nullptr;
    QTimer *m_playabilityTimer = nullptr;
    bool m_playabilityCheckInFlight = false;
    bool m_streamRetryActive = false;
    QUrl m_streamRemoteUrl;
    bool m_streamPauseWhenReady = false;
    int m_remoteStreamFailureCount = 0;
    /** 同一轮远程起播内只处理一次失败（避免 timeout 与 mediaError 双计）。 */
    bool m_streamFailHandledThisRound = false;
    /** 播放中途断流恢复进行中，避免 Demux 错误连发时叠多个 stop/重试。 */
    bool m_midPlaybackRecoveryInFlight = false;
    /** 本地文件异步探测序号，避免连续打开多个文件时旧回调覆盖当前播放。 */
    quint64 m_localOpenSeq = 0;
    bool m_defaultMusicPromptInFlight = false;
    int m_qualityInfoMusicId = 0;

    QWidget *m_shellBackdrop = nullptr;
    QTimer *m_playlistGlassRefresh = nullptr;
    QTimer *m_shellBackdropRebuildTimer = nullptr;
    QPixmap m_shellBackdropCache;
    QSize m_shellBackdropCacheSize;
    QPixmap m_shellLiquidBackdropCache;
};
