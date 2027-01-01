#include "musicdownloadmanager.h"
#include "apiclient.h"
#include "musicdownloader.h"
#include "musicurlresolver.h"
#include "playlistdb.h"
#include "theme/theme.h"

#include <QDir>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QFile>
#include <QFileInfo>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>

namespace {

QString sanitizeFileComponent(const QString &text)
{
    return QString(text).replace(QRegularExpression(QStringLiteral("[/\\\\:*?\"<>|]")), QStringLiteral("_"));
}

QString extensionFromBuffer(const QByteArray &head)
{
    if (head.startsWith("fLaC"))
        return QStringLiteral("flac");
    if (head.startsWith("RIFF") && head.size() >= 12 && head.mid(8, 4) == "WAVE")
        return QStringLiteral("wav");
    if (head.startsWith("OggS"))
        return QStringLiteral("ogg");
    if (head.startsWith("ID3"))
        return QStringLiteral("mp3");
    if (head.size() >= 2) {
        const auto b0 = static_cast<unsigned char>(head[0]);
        const auto b1 = static_cast<unsigned char>(head[1]);
        if (b0 == 0xFF && (b1 & 0xE0) == 0xE0)
            return QStringLiteral("mp3");
    }
    return QStringLiteral("mp3");
}

QString extensionFromContentType(const QString &contentType)
{
    const QString ct = contentType.toLower();
    if (ct.contains(QStringLiteral("flac")))
        return QStringLiteral("flac");
    if (ct.contains(QStringLiteral("wav")))
        return QStringLiteral("wav");
    if (ct.contains(QStringLiteral("ogg")))
        return QStringLiteral("ogg");
    if (ct.contains(QStringLiteral("aac")))
        return QStringLiteral("aac");
    if (ct.contains(QStringLiteral("m4a")) || ct.contains(QStringLiteral("mp4")))
        return QStringLiteral("m4a");
    if (ct.contains(QStringLiteral("mpeg")) || ct.contains(QStringLiteral("mp3")))
        return QStringLiteral("mp3");
    return QStringLiteral("mp3");
}

QString buildAudioFileName(const MusicInfo &music, const QString &extension)
{
    const QString base = sanitizeFileComponent(
        QStringLiteral("%1 - %2").arg(music.artist, music.title));
    return base + QLatin1Char('.') + extension;
}

bool validDownload(const QString &path)
{
    const QFileInfo file(path);
    return file.isFile() && file.size() > 0;
}

QString detectExtension(const QString &path, const QString &contentType = {})
{
    QFile f(path);
    if (f.open(QIODevice::ReadOnly)) {
        const QString ext = extensionFromBuffer(f.read(16));
        if (!ext.isEmpty())
            return ext;
    }
    if (!contentType.isEmpty())
        return extensionFromContentType(contentType);
    return QStringLiteral("mp3");
}

} // namespace

MusicDownloadManager &MusicDownloadManager::instance()
{
    static MusicDownloadManager inst;
    return inst;
}

MusicDownloadManager::MusicDownloadManager(const QString &directory)
    : m_nam(new NekoNetworkAccessManager(this)),
      m_directory(directory.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DownloadLocation)
                                           + QStringLiteral("/NekoMusic") : directory)
{
    m_nam->setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);
}

MusicDownloadManager::~MusicDownloadManager()
{
    cancelCurrent();
}

void MusicDownloadManager::setApiClient(ApiClient *apiClient)
{
    m_apiClient = apiClient;
}

QString MusicDownloadManager::downloadDir() const
{
    QDir().mkpath(m_directory);
    return m_directory;
}

bool MusicDownloadManager::isDownloaded(int musicId) const
{
    const QString path = PlaylistDatabase::instance().getDownloadFilePath(musicId);
    return validDownload(path);
}

bool MusicDownloadManager::isPending(int musicId) const
{
    if (musicId <= 0)
        return false;
    if (m_busy && m_current.id == musicId)
        return true;
    for (const MusicInfo &queued : m_queue) {
        if (queued.id == musicId)
            return true;
    }
    return false;
}

bool MusicDownloadManager::hasPendingDownloads() const
{
    return (m_busy && m_current.id > 0) || !m_queue.isEmpty();
}

QList<MusicInfo> MusicDownloadManager::pendingDownloads() const
{
    // 入队和开工时都已校验下载记录，展示排队状态不再逐首访问数据库和磁盘。
    if (!m_busy || m_current.id <= 0)
        return m_queue;
    QList<MusicInfo> list;
    list.reserve(m_queue.size() + 1);
    list.append(m_current);
    list.append(m_queue);
    return list;
}

bool MusicDownloadManager::isActiveDownload(int musicId) const
{
    return m_busy && m_current.id == musicId;
}

qint64 MusicDownloadManager::progressReceived(int musicId) const
{
    if (isActiveDownload(musicId))
        return m_progressReceived;
    return 0;
}

qint64 MusicDownloadManager::progressTotal(int musicId) const
{
    if (isActiveDownload(musicId))
        return m_progressTotal;
    return 0;
}

bool MusicDownloadManager::downloadMusic(const MusicInfo &music)
{
    if (music.id <= 0 || music.isLocalFile())
        return false;

    if (isDownloaded(music.id)) {
        emit downloadCompleted(music.id);
        emit downloadsChanged();
        return false;
    }

    for (const MusicInfo &queued : m_queue) {
        if (queued.id == music.id)
            return false;
    }
    if (m_busy && m_current.id == music.id)
        return false;

    m_queue.append(music);
    emit downloadsChanged();
    scheduleNext();
    return true;
}

int MusicDownloadManager::enqueueAll(const QList<MusicInfo> &songs)
{
    if (songs.isEmpty())
        return 0;

    // 队列内去重
    QSet<int> known;
    known.reserve(m_queue.size() + songs.size() + 1);
    if (m_busy && m_current.id > 0)
        known.insert(m_current.id);
    for (const MusicInfo &queued : m_queue)
        known.insert(queued.id);

    // 已下载的一次性读出来，避免逐首 isDownloaded() 查库 + stat
    QSet<int> downloadedIds;
    for (const MusicInfo &row : PlaylistDatabase::instance().getDownloads()) {
        if (validDownload(row.localPath))
            downloadedIds.insert(row.id);
    }

    int queuedCount = 0;
    for (const MusicInfo &music : songs) {
        if (music.id <= 0 || music.isLocalFile())
            continue;
        if (downloadedIds.contains(music.id) || known.contains(music.id))
            continue;
        known.insert(music.id);
        m_queue.append(music);
        ++queuedCount;
    }

    if (queuedCount <= 0)
        return 0;

    emit downloadsChanged();
    scheduleNext();
    return queuedCount;
}

void MusicDownloadManager::abortCurrentTransfer()
{
    if (m_reply) {
        m_reply->disconnect();
        m_reply->abort();
        m_reply->deleteLater();
        m_reply = nullptr;
    }
    // 临时文件由 QTemporaryFile 在失败或取消时自动清理。
    if (m_cacheCopy) {
        m_cacheCopy->cancel();
        m_cacheCopy = nullptr;
    }
    m_file.reset();
    m_progressReceived = 0;
    m_progressTotal = 0;
}

void MusicDownloadManager::cancelCurrent()
{
    abortCurrentTransfer();
    m_busy = false;
    m_current = {};
}

void MusicDownloadManager::cancelDownload(int musicId)
{
    if (musicId <= 0)
        return;

    for (int i = 0; i < m_queue.size(); ++i) {
        if (m_queue.at(i).id == musicId) {
            m_queue.removeAt(i);
            emit downloadCancelled(musicId);
            emit downloadsChanged();
            return;
        }
    }

    if (!m_busy || m_current.id != musicId)
        return;

    abortCurrentTransfer();
    m_current = {};
    m_busy = false;
    emit downloadCancelled(musicId);
    emit downloadsChanged();
    scheduleNext();
}

void MusicDownloadManager::scheduleNext()
{
    if (m_scheduled || m_busy || m_queue.isEmpty())
        return;
    // 入队返回后才开始处理，避免缓存同步完成导致提示倒序和批量递归。
    m_scheduled = true;
    QTimer::singleShot(0, this, [this] {
        m_scheduled = false;
        if (!m_busy && !m_queue.isEmpty())
            startNext();
    });
}

void MusicDownloadManager::startNext()
{
    ++m_transferId;
    m_busy = true;
    m_current = m_queue.takeFirst();
    m_progressReceived = 0;
    m_progressTotal = 0;
    emit downloadsChanged();

    if (isDownloaded(m_current.id)) {
        finishCurrent(true);
        return;
    }

    const QString cachePath = MusicDownloader::cachedAudioFilePath(m_current.id);
    if (validDownload(cachePath)) {
        copyCachedToDownload(cachePath);
        return;
    }

    startNetworkDownload(m_current);
}

void MusicDownloadManager::finishCurrent(bool success, const QString &error)
{
    const int musicId = m_current.id;
    const QString title = m_current.title;
    cancelCurrent();

    if (success)
        emit downloadCompleted(musicId);
    else if (musicId > 0)
        emit downloadFailed(musicId, QStringLiteral("%1：%2").arg(title, error));

    emit downloadsChanged();
    scheduleNext();
}

bool MusicDownloadManager::openTemporaryFile()
{
    m_file = std::make_shared<QTemporaryFile>(downloadDir() + QStringLiteral("/neko-XXXXXX.part"));
    if (m_file->open())
        return true;
    finishCurrent(false, QStringLiteral("无法创建下载文件：%1").arg(m_file->errorString()));
    return false;
}

bool MusicDownloadManager::writeChunk(const QByteArray &data)
{
    if (m_file->write(data) == data.size())
        return true;
    finishCurrent(false, QStringLiteral("下载文件写入失败：%1").arg(m_file->errorString()));
    return false;
}

void MusicDownloadManager::copyCachedToDownload(const QString &cachePath)
{
    struct CopyResult {
        std::shared_ptr<QTemporaryFile> file;
        qint64 size;
        QString error;
    };

    auto *watcher = new QFutureWatcher<CopyResult>(this);
    m_cacheCopy = watcher;
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        watcher->deleteLater();
        if (m_cacheCopy != watcher)
            return;
        m_cacheCopy = nullptr;
        const auto result = watcher->result();
        if (!result.file) {
            finishCurrent(false, result.error);
            return;
        }
        m_file = result.file;
        m_file->moveToThread(thread());
        finalizeDownload(result.size);
    });

    const QString pattern = downloadDir() + QStringLiteral("/neko-XXXXXX.part");
    watcher->setFuture(QtConcurrent::run([cachePath, pattern](QPromise<CopyResult> &promise) {
        auto fail = [&promise](const QString &reason) {
            promise.addResult(CopyResult{nullptr, 0, reason});
        };
        QFile cache(cachePath);
        if (!cache.open(QIODevice::ReadOnly))
            return fail(QStringLiteral("无法打开缓存：%1").arg(cache.errorString()));
        const qint64 size = cache.size();
        auto file = std::make_shared<QTemporaryFile>(pattern);
        if (!file->open())
            return fail(QStringLiteral("无法创建下载文件：%1").arg(file->errorString()));
        while (!cache.atEnd()) {
            if (promise.isCanceled())
                return;
            const QByteArray chunk = cache.read(256 * 1024);
            if (chunk.isEmpty())
                return fail(QStringLiteral("读取缓存失败：%1").arg(cache.errorString()));
            if (file->write(chunk) != chunk.size())
                return fail(QStringLiteral("下载文件写入失败：%1").arg(file->errorString()));
        }
        if (!file->flush())
            return fail(QStringLiteral("下载文件写入失败：%1").arg(file->errorString()));
        // 成功后才把临时文件交给界面线程发布，取消或失败时自动回收。
        file->moveToThread(nullptr);
        promise.addResult(CopyResult{file, size, {}});
    }));
}

void MusicDownloadManager::startNetworkDownload(const MusicInfo &music)
{
    const QUrl apiUrl(QString::fromUtf8("%1/api/music/file/%2")
                          .arg(QString::fromUtf8(Theme::kApiBase))
                          .arg(music.id));
    if (MusicUrlResolver::isMusicFileApiUrl(apiUrl)) {
        // 音质接口现在返回 200 + JSON，必须先解析成固定媒体地址
        MusicUrlResolver::instance().resolve(apiUrl, this,
            [this, music, transferId = m_transferId](bool ok, const QUrl &resolved,
                          int, const QString &message) {
                if (transferId != m_transferId || m_current.id != music.id)
                    return; // 期间已被取消 / 切换
                if (!ok) {
                    finishCurrent(false, message.isEmpty()
                                             ? QStringLiteral("播放地址解析失败")
                                             : message);
                    return;
                }
                startNetworkDownloadResolved(resolved);
            });
        return;
    }
    startNetworkDownloadResolved(apiUrl);
}

void MusicDownloadManager::startNetworkDownloadResolved(const QUrl &url)
{
    if (!openTemporaryFile())
        return;

    QNetworkRequest req(url);
    req.setTransferTimeout(60000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);

    m_reply = m_nam->get(req);
    connect(m_reply, &QNetworkReply::downloadProgress, this, &MusicDownloadManager::onNetworkProgress);
    connect(m_reply, &QNetworkReply::readyRead, this, [this]() {
        if (m_reply && m_file && m_file->isOpen())
            writeChunk(m_reply->readAll());
    });
    connect(m_reply, &QNetworkReply::finished, this, &MusicDownloadManager::onNetworkFinished);
}

void MusicDownloadManager::onNetworkProgress(qint64 bytesReceived, qint64 bytesTotal)
{
    if (m_current.id <= 0)
        return;
    m_progressReceived = bytesReceived;
    m_progressTotal = bytesTotal;
    emit downloadProgress(m_current.id, bytesReceived, bytesTotal);
}

void MusicDownloadManager::onNetworkFinished()
{
    if (!m_reply)
        return;

    QNetworkReply *reply = m_reply;
    m_reply = nullptr;

    reply->deleteLater();
    if (reply->error() != QNetworkReply::NoError) {
        finishCurrent(false, reply->errorString());
        return;
    }
    if (!writeChunk(reply->readAll()))
        return;
    const auto length = reply->header(QNetworkRequest::ContentLengthHeader);
    const QString type = reply->header(QNetworkRequest::ContentTypeHeader).toString().toLower();
    if (type.startsWith(QStringLiteral("text/")) || type.contains(QStringLiteral("json"))) {
        finishCurrent(false, QStringLiteral("服务器未返回音频文件"));
        return;
    }
    finalizeDownload(length.isValid() ? length.toLongLong() : -1, type);
}

void MusicDownloadManager::finalizeDownload(qint64 expectedSize, const QString &contentType)
{
    if (!m_file->flush()) {
        finishCurrent(false, QStringLiteral("下载文件写入失败：%1").arg(m_file->errorString()));
        return;
    }
    const qint64 size = m_file->size();
    if (size <= 0 || (expectedSize >= 0 && size != expectedSize)) {
        finishCurrent(false, QStringLiteral("下载文件为空或不完整"));
        return;
    }
    m_file->close();
    const QString ext = detectExtension(m_file->fileName(), contentType);
    QString finalPath = downloadDir() + QLatin1Char('/') + buildAudioFileName(m_current, ext);
    // 始终从独立临时文件发布，保留已有同名文件。
    if (QFile::exists(finalPath)) {
        finalPath.chop(ext.size() + 1);
        finalPath += QStringLiteral(" (%1).%2").arg(m_current.id).arg(ext);
    }
    if (!m_file->rename(finalPath)) {
        finishCurrent(false, QStringLiteral("保存下载文件失败：%1").arg(m_file->errorString()));
        return;
    }
    if (!validDownload(finalPath) || QFileInfo(finalPath).size() != size) {
        finishCurrent(false, QStringLiteral("保存后的下载文件无效"));
        return;
    }
    m_file->setAutoRemove(false);
    if (!PlaylistDatabase::instance().recordDownload(m_current, finalPath)) {
        finishCurrent(false, QStringLiteral("下载记录写入失败，音频已保存至 %1").arg(finalPath));
        return;
    }
    saveLyrics(m_current, finalPath);
    finishCurrent(true);
}

void MusicDownloadManager::saveLyrics(const MusicInfo &music, const QString &audioPath)
{
    if (!m_apiClient)
        return;

    const QFileInfo audio(audioPath);
    const QString path = audio.dir().filePath(audio.completeBaseName() + QStringLiteral(".lrc"));
    m_apiClient->fetchLyrics(music.id, [path](bool ok, const QString &lyrics) {
        if (!ok || lyrics.trimmed().isEmpty())
            return;

        QSaveFile out(path);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return;
        out.write(lyrics.toUtf8());
        out.commit();
    });
}
