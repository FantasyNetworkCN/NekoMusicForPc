/**
 * @file legaltext.cpp
 * @brief 全端统一法律文档远端获取、缓存与同意状态实现
 */

#include "legaltext.h"
#include "core/i18n.h"
#include "core/nekonetworkaccessmanager.h"
#include "theme/theme.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

namespace
{

const QString kApiPath = QStringLiteral("/api/legal/documents");

struct LegalState
{
    QString apiBase;
    QString revision;
    QJsonObject privacyPolicy;
    QJsonObject userAgreement;
    bool loaded = false;
    bool initialized = false;
};

LegalState &state()
{
    static LegalState s;
    return s;
}

QString cachePath()
{
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return QDir(dir).filePath(QStringLiteral("legal-documents.json"));
}

QUrl documentsUrl()
{
    return QUrl(QString::fromUtf8(Theme::kApiBase) + kApiPath);
}

QString fallbackLocale(const QString &requested, const QJsonObject &translations)
{
    QStringList chain;
    const QString primary = requested == QStringLiteral("en") ? QStringLiteral("en")
                                                               : QStringLiteral("zh-CN");
    chain << primary;
    if (primary != QStringLiteral("zh-CN"))
        chain << QStringLiteral("zh-CN");
    if (primary != QStringLiteral("en"))
        chain << QStringLiteral("en");
    for (const QString &tag : chain) {
        if (translations.contains(tag))
            return tag;
    }
    return translations.isEmpty() ? QString() : translations.keys().first();
}

LegalDocument makeDocument(const QString &type, const QJsonObject &doc)
{
    LegalDocument result;
    result.type = type;
    if (doc.isEmpty())
        return result;

    const QJsonObject translations = doc.value(QStringLiteral("translations")).toObject();
    const bool wantEnglish = I18n::instance().language() == I18n::EnUS;
    result.locale = fallbackLocale(wantEnglish ? QStringLiteral("en") : QStringLiteral("zh-CN"),
                                   translations);
    const QJsonObject translation = translations.value(result.locale).toObject();
    result.title = translation.value(QStringLiteral("title")).toString();
    result.summary = translation.value(QStringLiteral("summary")).toString();
    result.content = translation.value(QStringLiteral("content")).toString();
    result.publishedAt = doc.value(QStringLiteral("publishedAt")).toString();
    result.updatedAt = doc.value(QStringLiteral("updatedAt")).toString();
    result.effectiveAt = doc.value(QStringLiteral("effectiveAt")).toString();
    return result;
}

bool applyData(const QJsonObject &data, const QString &apiBase)
{
    if (data.isEmpty())
        return false;
    const QJsonObject privacy = data.value(QStringLiteral("privacyPolicy")).toObject();
    const QJsonObject agreement = data.value(QStringLiteral("userAgreement")).toObject();
    const bool privacyOk = !privacy.value(QStringLiteral("translations")).toObject().isEmpty();
    const bool agreementOk = !agreement.value(QStringLiteral("translations")).toObject().isEmpty();
    if (!privacyOk || !agreementOk)
        return false;

    LegalState &s = state();
    s.apiBase = apiBase;
    s.revision = data.value(QStringLiteral("revision")).toString();
    s.privacyPolicy = privacy;
    s.userAgreement = agreement;
    s.loaded = true;
    return true;
}

void saveCache(const QJsonObject &data)
{
    const QString path = cachePath();
    const QString dir = QFileInfo(path).absolutePath();
    if (!QDir().mkpath(dir))
        return;

    QJsonObject wrapper;
    wrapper.insert(QStringLiteral("apiBase"), QString::fromUtf8(Theme::kApiBase));
    wrapper.insert(QStringLiteral("savedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    wrapper.insert(QStringLiteral("data"), data);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return;
    file.write(QJsonDocument(wrapper).toJson(QJsonDocument::Compact));
    file.commit();
}

bool handleResponseBytes(const QByteArray &bytes, QString *error = nullptr)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        if (error)
            *error = QStringLiteral("invalid response");
        return false;
    }
    const QJsonObject root = document.object();
    if (!root.value(QStringLiteral("success")).toBool()) {
        if (error)
            *error = root.value(QStringLiteral("message")).toString();
        return false;
    }
    const QJsonObject data = root.value(QStringLiteral("data")).toObject();
    if (!applyData(data, QString::fromUtf8(Theme::kApiBase))) {
        if (error)
            *error = QStringLiteral("empty legal documents");
        return false;
    }
    saveCache(data);
    return true;
}

void ensureInitialized()
{
    LegalState &s = state();
    if (!s.initialized)
        Legal::initialize();
}

} // namespace

namespace Legal
{

void initialize()
{
    LegalState &s = state();
    s = LegalState{};
    s.initialized = true;

    QFile file(cachePath());
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject())
        return;
    const QJsonObject wrapper = document.object();
    const QString cachedBase = wrapper.value(QStringLiteral("apiBase")).toString();
    if (cachedBase != QString::fromUtf8(Theme::kApiBase))
        return;
    applyData(wrapper.value(QStringLiteral("data")).toObject(), cachedBase);
}

void refresh(std::function<void(bool ok, const QString &message)> cb, QObject *parent)
{
    auto *nam = new NekoNetworkAccessManager(parent);
    QNetworkRequest request(documentsUrl());
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    QNetworkReply *reply = nam->get(request);
    QTimer::singleShot(8000, reply, [reply]() {
        if (reply->isRunning())
            reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, reply, [reply, nam, cb, base = Theme::apiBase()] {
        const QByteArray bytes = reply->isReadable() ? reply->readAll() : QByteArray();
        const bool ok = reply->error() == QNetworkReply::NoError;
        const QString error = ok ? QString() : reply->errorString();
        reply->deleteLater();
        nam->deleteLater();
        QString parseError;
        const bool parsed = ok && base == Theme::apiBase() && handleResponseBytes(bytes, &parseError);
        if (cb)
            cb(parsed, parsed ? QString() : (parseError.isEmpty() ? error : parseError));
    });
}

LegalDocument userAgreement()
{
    ensureInitialized();
    return makeDocument(QStringLiteral("user_agreement"), state().userAgreement);
}

LegalDocument privacyPolicy()
{
    ensureInitialized();
    return makeDocument(QStringLiteral("privacy_policy"), state().privacyPolicy);
}

QString revision()
{
    ensureInitialized();
    return state().revision;
}

bool hasAcceptedConsent()
{
    QSettings settings;
    const QString accepted = settings.value(QStringLiteral("legal/consentRevision")).toString();
    const QString current = revision();
    return !current.isEmpty() && accepted == current;
}

void acceptConsent()
{
    QSettings settings;
    settings.setValue(QStringLiteral("legal/consentRevision"), revision());
}

} // namespace Legal
