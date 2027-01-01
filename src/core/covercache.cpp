/**
 * @file covercache.cpp
 * @brief 封面图片缓存实现
 *
 * Linux：进程内内存 LRU，避免 tmpfs 持续增长。
 * 其他平台：<Temp>/nekomusic-cache/covers/
 */

#include "covercache.h"
#include "theme/theme.h"

#include <QStandardPaths>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDebug>
#include <QUrl>
#include <QRegularExpression>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QBuffer>
#include <QImageReader>
#include <QSaveFile>

namespace {

constexpr int kMaxCoverLongSide = 960;

QString safeCacheKey(const QString &value)
{
    QString key = value.trimmed();
    if (key.isEmpty())
        return {};

    const int query = key.indexOf(QLatin1Char('?'));
    if (query >= 0)
        key.truncate(query);
    const int fragment = key.indexOf(QLatin1Char('#'));
    if (fragment >= 0)
        key.truncate(fragment);

    if (key.isEmpty())
        return {};

    static const QRegularExpression safePattern(QStringLiteral("^[A-Za-z0-9._-]+$"));
    if (safePattern.match(key).hasMatch())
        return key;

    const QByteArray digest = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex();
    return QStringLiteral("url-") + QString::fromLatin1(digest);
}

QString resourcePathFromUrl(const QString &url)
{
    if (url.startsWith(QLatin1String("qrc:"), Qt::CaseInsensitive)) {
        const QUrl qurl(url);
        QString path = qurl.path();
        if (path.startsWith(QLatin1Char('/')))
            return QLatin1Char(':') + path;
        return QStringLiteral(":/") + path;
    }
    if (url.startsWith(QLatin1Char(':')))
        return url;
    return {};
}

void constrainReaderSize(QImageReader &reader)
{
    QSize sz = reader.size();
    if (!sz.isValid())
        return;
    const int longSide = qMax(sz.width(), sz.height());
    if (longSide <= kMaxCoverLongSide)
        return;
    sz.scale(kMaxCoverLongSide, kMaxCoverLongSide, Qt::KeepAspectRatio);
    reader.setScaledSize(sz);
}

QImage readCoverImage(QIODevice *device)
{
    QImageReader reader(device);
    reader.setAutoTransform(true);
    reader.setDecideFormatFromContent(true);
    constrainReaderSize(reader);
    return reader.read();
}

QImage loadCoverImage(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return readCoverImage(&file);
}

QImage loadCoverImageFromData(const QByteArray &data)
{
    QBuffer buffer;
    buffer.setData(data);
    if (!buffer.open(QIODevice::ReadOnly))
        return {};
    return readCoverImage(&buffer);
}

} // namespace

CoverCache *CoverCache::instance()
{
    static CoverCache inst;
    return &inst;
}

CoverCache::CoverCache(QObject *parent) : QObject(parent)
{
    m_nam.setTransferTimeout(10000);
    // 同一队列串行读写和清理，避免清空缓存后旧任务又写回文件。
    m_workers.setMaxThreadCount(1);
#ifndef Q_OS_LINUX
    m_cacheDir = QStandardPaths::writableLocation(QStandardPaths::TempLocation)
                 + QStringLiteral("/nekomusic-cache/covers/");
#endif
}

QString CoverCache::musicIdFromCoverUrl(const QString &coverUrl)
{
    const QString resolved = resolveCoverUrl(coverUrl);
    const QString u = resolved.isEmpty() ? coverUrl.trimmed() : resolved;
    if (u.isEmpty())
        return {};

    const QString resourcePath = resourcePathFromUrl(u);
    if (!resourcePath.isEmpty())
        return safeCacheKey(resourcePath);

    const QUrl parsed(u);
    if (parsed.isLocalFile()) {
        const QFileInfo fi(parsed.toLocalFile());
        return safeCacheKey(fi.absoluteFilePath());
    }

    QString path = parsed.isValid() && !parsed.path().isEmpty() ? parsed.path() : u;
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    const int slash = path.lastIndexOf(QLatin1Char('/'));
    if (slash < 0)
        return safeCacheKey(path);
    QString id = path.mid(slash + 1);
    const int q = id.indexOf(QLatin1Char('?'));
    if (q >= 0)
        id.truncate(q);
    const int fragment = id.indexOf(QLatin1Char('#'));
    if (fragment >= 0)
        id.truncate(fragment);
    static const QRegularExpression numericPattern(QStringLiteral("^[0-9]+$"));
    if (!id.isEmpty()
        && (path.contains(QStringLiteral("/api/music/cover/")) || numericPattern.match(id).hasMatch())) {
        return safeCacheKey(id);
    }
    return safeCacheKey(u);
}

QString CoverCache::resolveCoverUrl(const QString &rawUrl)
{
    const QString u = rawUrl.trimmed();
    if (u.isEmpty())
        return {};

    if (u.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)
        || u.startsWith(QLatin1String("qrc:"), Qt::CaseInsensitive)
        || u.startsWith(QLatin1Char(':'))) {
        return u;
    }
    if (u.startsWith(QLatin1String("http://"), Qt::CaseInsensitive)
        || u.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        return u;
    }
    if (u.startsWith(QLatin1String("//"))) {
        return QStringLiteral("https:") + u;
    }

    if (QDir::isAbsolutePath(u) && QFileInfo::exists(u))
        return QUrl::fromLocalFile(QFileInfo(u).absoluteFilePath()).toString();

    QString base = QString::fromUtf8(Theme::kApiBase);
    while (base.endsWith(QLatin1Char('/')))
        base.chop(1);
    if (u.startsWith(QLatin1Char('/')))
        return base + u;
    return base + QLatin1Char('/') + u;
}

QPixmap CoverCache::get(const QString &musicId) const
{
    const QPixmap *hit = m_memory.object(safeCacheKey(musicId));
    return hit ? *hit : QPixmap();
}

void CoverCache::set(const QString &musicId, const QPixmap &pixmap)
{
    const QString key = safeCacheKey(musicId);
    if (key.isEmpty() || pixmap.isNull())
        return;
    m_memory.insert(key, new QPixmap(pixmap), qint64(pixmap.width()) * pixmap.height() * 4);
    if (m_cacheDir.isEmpty())
        return;

    m_workers.start([dir = m_cacheDir, key, image = pixmap.toImage()] {
        if (!QDir().mkpath(dir))
            return;
        QSaveFile file(dir + key + QStringLiteral(".jpg"));
        if (file.open(QIODevice::WriteOnly) && image.save(&file, "JPEG", 85))
            file.commit();
    });
}

void CoverCache::decode(const QString &key, const QString &path, const QByteArray &bytes,
                        const QString &fallbackUrl)
{
    // 后台只操作 QImage，QPixmap 和信号始终由界面线程处理。
    m_workers.start([this, key, path, bytes, fallbackUrl, generation = m_generation] {
        const QImage image = path.isEmpty() ? loadCoverImageFromData(bytes) : loadCoverImage(path);
        QMetaObject::invokeMethod(this, [this, key, image, fallbackUrl, generation] {
            if (generation != m_generation)
                return;
            if (image.isNull() && !fallbackUrl.isEmpty()) {
                download(key, fallbackUrl);
                return;
            }
            m_inFlight.remove(key);
            if (image.isNull()) {
                qWarning() << "[CoverCache] 封面解码失败" << key;
                return;
            }
            const QPixmap pixmap = QPixmap::fromImage(image);
            if (fallbackUrl.isEmpty())
                set(key, pixmap);
            else
                m_memory.insert(key, new QPixmap(pixmap), image.sizeInBytes());
            emit coverLoaded(key, pixmap);
        }, Qt::QueuedConnection);
    });
}

void CoverCache::fetchCover(const QString &musicId, const QString &coverUrl)
{
    const QString url = resolveCoverUrl(coverUrl);
    if (url.isEmpty())
        return;
    QString key = safeCacheKey(musicId);
    if (key.isEmpty())
        key = musicIdFromCoverUrl(url);
    if (key.isEmpty() || m_inFlight.contains(key))
        return;
    const QPixmap cached = get(key);
    if (!cached.isNull()) {
        emit coverLoaded(key, cached);
        return;
    }

    m_inFlight.insert(key, nullptr);
    const QString resource = resourcePathFromUrl(url);
    if (!resource.isEmpty())
        decode(key, resource, {});
    else if (url.startsWith(QLatin1String("file:"), Qt::CaseInsensitive))
        decode(key, QUrl(url).toLocalFile(), {});
    else if (!m_cacheDir.isEmpty())
        decode(key, m_cacheDir + key + QStringLiteral(".jpg"), {}, url);
    else
        download(key, url);
}

void CoverCache::download(const QString &key, const QString &url)
{
    QNetworkRequest req{QUrl(url)};
    req.setTransferTimeout(10000);
    req.setRawHeader("Accept", "image/png,image/jpeg,image/jpg,image/gif,image/bmp,image/svg+xml,image/*;q=0.8,*/*;q=0.5");
    QNetworkReply *reply = m_nam.get(req);
    m_inFlight.insert(key, reply);
    connect(reply, &QNetworkReply::finished, this, [this, reply, key]() {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            m_inFlight.remove(key);
            qWarning() << "[CoverCache] 请求封面失败" << key << reply->errorString();
            return;
        }
        m_inFlight.insert(key, nullptr);
        decode(key, {}, reply->readAll());
    });
}

void CoverCache::clear()
{
    ++m_generation;
    m_workers.clear();
    m_memory.clear();
    const auto requests = m_inFlight;
    m_inFlight.clear();
    for (QNetworkReply *reply : requests) {
        if (reply) {
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }
    if (!m_cacheDir.isEmpty()) {
        m_workers.start([dir = m_cacheDir] {
            const QDir cache(dir);
            const auto files = cache.entryList({QStringLiteral("*.jpg")}, QDir::Files);
            for (const auto &name : files)
                QFile::remove(cache.filePath(name));
        });
    }
}
