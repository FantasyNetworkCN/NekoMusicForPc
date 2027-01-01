#pragma once

/**
 * @file covercache.h
 * @brief 封面图片磁盘缓存
 *
 * 单例类，负责封面图片的磁盘缓存与网络回源。
 * Linux：封面仅保留在进程内存（不写 tmpfs/硬盘）；其他平台仍用磁盘缓存。
 */

#include <QObject>
#include <QCache>
#include <QThreadPool>
#include <QPixmap>
#include <QHash>
#include "core/nekonetworkaccessmanager.h"

class QNetworkReply;

class CoverCache : public QObject
{
    Q_OBJECT

public:
    static CoverCache *instance();

    /** 从封面 URL 解析稳定缓存键（路径最后一段，去掉查询串；非 musicId URL 使用哈希键）。 */
    static QString musicIdFromCoverUrl(const QString &coverUrl);

    /** 将相对路径、协议相对 URL 补全为可请求的绝对地址（基于 Theme::kApiBase）。 */
    static QString resolveCoverUrl(const QString &rawUrl);

    /** 获取封面：先查缓存，未命中则从网络下载 */
    void fetchCover(const QString &musicId, const QString &coverUrl);

    /** 只查内存，未命中时由 fetchCover 异步读盘或下载 */
    QPixmap get(const QString &musicId) const;

    /** 更新内存缓存，在支持落盘的平台异步保存 */
    void set(const QString &musicId, const QPixmap &pixmap);

    /** 清理全部缓存 */
    void clear();

signals:
    void coverLoaded(const QString &musicId, const QPixmap &pixmap);

private:
    friend class ResponsivenessTest;
    explicit CoverCache(QObject *parent = nullptr);
    void download(const QString &key, const QString &url);
    void decode(const QString &key, const QString &path, const QByteArray &bytes,
                const QString &fallbackUrl = {});

    NekoNetworkAccessManager m_nam;
    QCache<QString, QPixmap> m_memory{32 * 1024 * 1024};
    QString m_cacheDir;
    // 读盘、网络与解码共用一个去重表。空指针表示正在等待后台文件任务。
    QHash<QString, QNetworkReply *> m_inFlight;
    quint64 m_generation = 0;
    QThreadPool m_workers;
};
