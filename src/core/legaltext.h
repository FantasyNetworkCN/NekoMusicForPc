#pragma once

/**
 * @file legaltext.h
 * @brief 全端统一法律文档（隐私政策 / 用户协议）远端获取、缓存与同意状态
 *
 * 文案由后端 `GET /api/legal/documents` 统一下发，客户端只做本地缓存与按当前语言选择译文。
 */

#include <QString>
#include <functional>

class QObject;

/** 单篇法律文档的当前语言译文。 */
struct LegalDocument
{
    QString type;        ///< privacy_policy / user_agreement
    QString locale;      ///< 实际命中的语言标签
    QString title;       ///< 文档标题
    QString summary;     ///< 标题下摘要
    QString publishedAt; ///< 发布日期 YYYY-MM-DD
    QString updatedAt;   ///< 更新日期 YYYY-MM-DD
    QString effectiveAt; ///< 生效日期 YYYY-MM-DD
    QString content;     ///< Markdown 正文

    bool isValid() const { return !title.trimmed().isEmpty() || !content.trimmed().isEmpty(); }
};

namespace Legal
{

/** 启动时调用：读取上次缓存（若与当前 API 地址一致）。 */
void initialize();

/** 异步从后端刷新法律文档并写入本地缓存；回调在主线程执行。 */
void refresh(std::function<void(bool ok, const QString &message)> cb = nullptr, QObject *parent = nullptr);

/** 同步刷新（用于首次启动同意前加载）；超时或失败返回 false。 */
bool refreshBlocking(int timeoutMs = 8000);

/** 当前语言译文；未加载时返回空文档（isValid() == false）。 */
LegalDocument userAgreement();
LegalDocument privacyPolicy();

/** 最近一次成功获取的版本摘要；用于判断是否需要重新同意。 */
QString revision();

/** 是否已同意当前版本的用户协议与隐私政策。 */
bool hasAcceptedConsent();

/** 记录用户已同意当前版本的用户协议与隐私政策。 */
void acceptConsent();

} // namespace Legal
