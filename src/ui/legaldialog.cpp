/**
 * @file legaldialog.cpp
 * @brief 用户协议 / 隐私政策展示弹窗与首次启动同意弹窗（内容来自后端 API）
 */

#include "legaldialog.h"
#include "authdialogchrome.h"
#include "scrollareafix.h"

#include "core/i18n.h"
#include "theme/theme.h"

#include <QApplication>
#include <QEventLoop>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QRect>
#include <QScreen>
#include <QScrollArea>
#include <QStringList>
#include <QVBoxLayout>

namespace {

constexpr int kDocWidth = 660;
constexpr int kConsentWidth = 520;
constexpr int kOuterPad = 16;
constexpr int kCardPadH = 28;
constexpr int kCardPadV = 22;

void polishFramelessDialog(QDialog *dlg)
{
    dlg->setWindowFlags(Qt::Dialog | Qt::FramelessWindowHint | Qt::WindowSystemMenuHint);
    dlg->setAttribute(Qt::WA_TranslucentBackground);
    dlg->setModal(true);

    auto *shadow = new QGraphicsDropShadowEffect(dlg);
    shadow->setBlurRadius(30);
    shadow->setOffset(0, 6);
    shadow->setColor(QColor(0, 0, 0, 110));
    dlg->setGraphicsEffect(shadow);
}

QString cardStyle(const AuthDialogChrome::Palette &p)
{
    return QStringLiteral(
               "QWidget#legalCard { background: %1; border: 1px solid %2; border-radius: 16px; }")
        .arg(p.cardBg, p.cardBorder);
}

QString scrollStyle(const AuthDialogChrome::Palette &p)
{
    return QStringLiteral(
               "QScrollArea { background: transparent; border: none; }"
               "QScrollBar:vertical { background: transparent; width: 8px; margin: 2px 0; }"
               "QScrollBar::handle:vertical { background: %1; border-radius: 4px; min-height: 32px; }"
               "QScrollBar::handle:vertical:hover { background: %2; }"
               "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }"
               "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }")
        .arg(QString::fromUtf8(Theme::kBorderGlass), p.accent);
}

QString primaryButtonStyle()
{
    return QStringLiteral(
        "QPushButton {"
        "  background: qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 #8ADFF5, stop:1 #1677B8);"
        "  color: #1a1625; border: none; border-radius: 10px;"
        "  font-size: 14px; font-weight: 700; padding: 0 22px; }"
        "QPushButton:hover { background: qlineargradient(x1:0,y1:0,x2:1,y2:0, stop:0 #D4BFF0, stop:1 #B89AE8); }"
        "QPushButton:disabled { background: rgba(255, 255, 255, 0.12); color: rgba(255, 255, 255, 0.4); }");
}

QString secondaryButtonStyle(const AuthDialogChrome::Palette &p)
{
    return QStringLiteral(
               "QPushButton {"
               "  background: rgba(255, 255, 255, 0.06); color: %1;"
               "  border: 1px solid %2; border-radius: 10px;"
               "  font-size: 14px; padding: 0 22px; }"
               "QPushButton:hover { background: rgba(255, 255, 255, 0.1); }")
        .arg(p.titleColor, p.cardBorder);
}

QString linkButtonStyle(const AuthDialogChrome::Palette &p)
{
    return QStringLiteral(
               "QPushButton { background: transparent; border: none; color: %1;"
               "  font-size: 13.5px; font-weight: 700; text-align: left; padding: 2px 0; }"
               "QPushButton:hover { color: %2; }"
               "QPushButton:disabled { color: rgba(255, 255, 255, 0.35); }")
        .arg(p.accent, p.accentHover);
}

/** HTML 转义。 */
QString escapeHtml(QString text)
{
    text.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
    text.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
    text.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
    return text;
}

QString applyBold(QString text)
{
    bool bold = false;
    int idx = 0;
    while ((idx = text.indexOf(QStringLiteral("**"), idx)) >= 0) {
        text.replace(idx, 2, bold ? QStringLiteral("</b>") : QStringLiteral("<b>"));
        bold = !bold;
        idx += bold ? 3 : 4;
    }
    return text;
}

/** 行内 Markdown：**加粗**、[文本](链接)、裸链接。 */
QString renderInline(const QString &raw, const QString &accent)
{
    QString text = escapeHtml(raw);
    QStringList placeholders;
    static const QRegularExpression mdLinkRe(
        QStringLiteral("\\[([^\\]]+)\\]\\((https?://[^)\\s]+|mailto:[^)\\s]+)\\)"));

    QString withPlaceholders;
    int last = 0;
    auto it = mdLinkRe.globalMatch(text);
    while (it.hasNext()) {
        const auto match = it.next();
        withPlaceholders += text.mid(last, match.capturedStart() - last);
        const QString label = applyBold(match.captured(1));
        const QString url = match.captured(2);
        placeholders << QStringLiteral(
                            "<a href=\"%1\" style=\"color:%2; text-decoration:none;\">%3</a>")
                            .arg(url, accent, label);
        withPlaceholders += QStringLiteral("\x01%1\x02").arg(placeholders.size() - 1);
        last = match.capturedEnd();
    }
    withPlaceholders += text.mid(last);
    text = applyBold(withPlaceholders);

    // 裸链接 → 可点击（排除中英文括号与常见标点，避免把尾随标点吸入链接）
    static const QRegularExpression urlRe(
        QStringLiteral("(https?://[^\\s<>()\\[\\]（）【】「」,，。；;、]+)"));
    text.replace(urlRe, QStringLiteral("<a href=\"\\1\" style=\"color:%1; text-decoration:none;\">\\1</a>").arg(accent));

    for (int i = placeholders.size() - 1; i >= 0; --i) {
        text.replace(QStringLiteral("\x01%1\x02").arg(i), placeholders.at(i));
    }
    return text;
}

QStringList splitTableRow(const QString &line)
{
    QString inner = line.trimmed();
    if (inner.startsWith(QLatin1Char('|')))
        inner.remove(0, 1);
    if (inner.endsWith(QLatin1Char('|')))
        inner.chop(1);

    QStringList cells;
    QString current;
    for (int i = 0; i < inner.size(); ++i) {
        if (inner.at(i) == QLatin1Char('\\') && i + 1 < inner.size()
            && inner.at(i + 1) == QLatin1Char('|')) {
            current += QLatin1Char('|');
            ++i;
        } else if (inner.at(i) == QLatin1Char('|')) {
            cells << current.trimmed();
            current.clear();
        } else {
            current += inner.at(i);
        }
    }
    cells << current.trimmed();
    return cells;
}

bool isTableSeparator(const QString &line)
{
    static const QRegularExpression re(
        QStringLiteral("^\\|?\\s*:?-{3,}:?\\s*(\\|\\s*:?-{3,}:?\\s*)*\\|?$"));
    return re.match(line.trimmed()).hasMatch();
}

bool isBlockStart(const QStringList &lines, int index)
{
    const QString line = lines.at(index).trimmed();
    return line.isEmpty()
           || line.startsWith(QStringLiteral("## "))
           || line.startsWith(QStringLiteral("### "))
           || line.startsWith(QStringLiteral("#### "))
           || line.startsWith(QStringLiteral("> "))
           || line.startsWith(QStringLiteral("- "))
           || line.startsWith(QStringLiteral("* "))
           || QRegularExpression(QStringLiteral("^\\d+\\.\\s+")).match(line).hasMatch()
           || QRegularExpression(QStringLiteral("^---+$")).match(line).hasMatch()
           || (line.startsWith(QLatin1Char('|')) && index + 1 < lines.size()
               && isTableSeparator(lines.at(index + 1)));
}

/** 将后台维护的 Markdown 转成 QLabel 可显示的富文本 HTML。 */
QString renderMarkdownHtml(const QString &raw, const QString &accent,
                           const QString &titleColor, const QString &bodyColor)
{
    const QStringList lines = raw.split(QLatin1Char('\n'));
    QString html;
    int i = 0;
    while (i < lines.size()) {
        const QString trimmed = lines.at(i).trimmed();
        if (trimmed.isEmpty()) {
            ++i;
            continue;
        }

        if (trimmed.startsWith(QLatin1Char('|')) && i + 1 < lines.size()
            && isTableSeparator(lines.at(i + 1))) {
            const QStringList headers = splitTableRow(trimmed);
            i += 2;
            QString table = QStringLiteral(
                "<table border=\"1\" cellspacing=\"0\" cellpadding=\"6\" width=\"100%\" "
                "style=\"border-collapse:collapse; margin:8px 0 12px 0;\">");
            table += QStringLiteral("<tr>");
            for (const QString &header : headers) {
                table += QStringLiteral("<th align=\"left\" style=\"color:%1;\">%2</th>")
                             .arg(titleColor, renderInline(header, accent));
            }
            table += QStringLiteral("</tr>");
            while (i < lines.size() && lines.at(i).trimmed().startsWith(QLatin1Char('|'))) {
                const QStringList cells = splitTableRow(lines.at(i).trimmed());
                table += QStringLiteral("<tr>");
                for (int c = 0; c < headers.size(); ++c) {
                    const QString cell = c < cells.size() ? cells.at(c) : QString();
                    table += QStringLiteral("<td valign=\"top\" style=\"color:%1;\">%2</td>")
                                 .arg(bodyColor, renderInline(cell, accent));
                }
                table += QStringLiteral("</tr>");
                ++i;
            }
            table += QStringLiteral("</table>");
            html += table;
            continue;
        }

        if (trimmed.startsWith(QStringLiteral("#### "))) {
            html += QStringLiteral("<div style=\"margin:14px 0 5px 0; font-weight:700; color:%1;\">%2</div>")
                        .arg(titleColor, renderInline(trimmed.mid(5), accent));
            ++i;
            continue;
        }
        if (trimmed.startsWith(QStringLiteral("### "))) {
            html += QStringLiteral("<div style=\"margin:16px 0 6px 0; font-size:14px; font-weight:700; color:%1;\">%2</div>")
                        .arg(titleColor, renderInline(trimmed.mid(4), accent));
            ++i;
            continue;
        }
        if (trimmed.startsWith(QStringLiteral("## "))) {
            html += QStringLiteral("<div style=\"margin:18px 0 8px 0; font-size:15px; font-weight:700; color:%1;\">%2</div>")
                        .arg(titleColor, renderInline(trimmed.mid(3), accent));
            ++i;
            continue;
        }
        if (QRegularExpression(QStringLiteral("^---+$")).match(trimmed).hasMatch()) {
            html += QStringLiteral("<hr>");
            ++i;
            continue;
        }
        if (trimmed.startsWith(QStringLiteral("> "))) {
            QStringList parts;
            while (i < lines.size() && lines.at(i).trimmed().startsWith(QStringLiteral("> "))) {
                parts << renderInline(lines.at(i).trimmed().mid(2), accent);
                ++i;
            }
            html += QStringLiteral(
                        "<div style=\"margin:8px 0 12px 0; padding:8px 10px; color:%1;\">"
                        "<span style=\"color:%2;\">▎</span> %3</div>")
                        .arg(bodyColor, accent, parts.join(QStringLiteral("<br>")));
            continue;
        }
        if (trimmed.startsWith(QStringLiteral("- ")) || trimmed.startsWith(QStringLiteral("* "))) {
            html += QStringLiteral("<ul style=\"margin:6px 0 10px 0;\">");
            while (i < lines.size()) {
                const QString item = lines.at(i).trimmed();
                if (!item.startsWith(QStringLiteral("- ")) && !item.startsWith(QStringLiteral("* ")))
                    break;
                html += QStringLiteral("<li>%1</li>").arg(renderInline(item.mid(2), accent));
                ++i;
            }
            html += QStringLiteral("</ul>");
            continue;
        }
        if (QRegularExpression(QStringLiteral("^\\d+\\.\\s+")).match(trimmed).hasMatch()) {
            static const QRegularExpression orderedRe(QStringLiteral("^\\d+\\.\\s+"));
            html += QStringLiteral("<ol style=\"margin:6px 0 10px 0;\">");
            while (i < lines.size()
                   && orderedRe.match(lines.at(i).trimmed()).hasMatch()) {
                const QString item = lines.at(i).trimmed();
                html += QStringLiteral("<li>%1</li>")
                            .arg(renderInline(item.mid(orderedRe.match(item).capturedLength()), accent));
                ++i;
            }
            html += QStringLiteral("</ol>");
            continue;
        }

        QStringList paragraph;
        while (i < lines.size() && !isBlockStart(lines, i)) {
            paragraph << renderInline(lines.at(i).trimmed(), accent);
            ++i;
        }
        if (!paragraph.isEmpty()) {
            html += QStringLiteral("<div style=\"margin:0 0 10px 0; line-height:1.7;\">%1</div>")
                        .arg(paragraph.join(QStringLiteral("<br>")));
        }
    }
    return html;
}

/** 组装整篇文档的 HTML。 */
QString buildDocumentHtml(const LegalDocument &doc, const AuthDialogChrome::Palette &p)
{
    QString html = QStringLiteral("<div style=\"line-height:1.7;\">");
    if (!doc.summary.trimmed().isEmpty()) {
        html += QStringLiteral("<div style=\"margin-bottom:12px;\">%1</div>")
                    .arg(renderInline(doc.summary, p.accent));
    }
    html += renderMarkdownHtml(doc.content, p.accent, p.titleColor, p.bodyColor);
    html += QStringLiteral("</div>");
    return html;
}

int clampedDialogHeight(QWidget *parent)
{
    const QScreen *screen = parent ? parent->screen() : QGuiApplication::primaryScreen();
    const int available = screen ? screen->availableGeometry().height() : 800;
    return qBound(440, static_cast<int>(available * 0.85), 780);
}

void centerOnScreen(QWidget *widget)
{
    const QScreen *screen = widget->screen() ? widget->screen() : QGuiApplication::primaryScreen();
    if (!screen)
        return;
    const QRect available = screen->availableGeometry();
    widget->move(available.center() - widget->rect().center());
}

bool documentsReady()
{
    return Legal::userAgreement().isValid() && Legal::privacyPolicy().isValid();
}

bool ensureDocumentsLoaded()
{
    if (documentsReady())
        return true;
    Legal::refreshBlocking(8000);
    return documentsReady();
}

} // namespace

// ─────────────────────────────────────────────────────────────

LegalDialog::LegalDialog(const LegalDocument &document, QWidget *parent)
    : QDialog(parent)
{
    polishFramelessDialog(this);

    const AuthDialogChrome::Palette p = AuthDialogChrome::currentPalette();

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(kOuterPad, kOuterPad, kOuterPad, kOuterPad);
    outer->setSpacing(0);

    auto *card = new QWidget(this);
    card->setObjectName(QStringLiteral("legalCard"));
    card->setStyleSheet(cardStyle(p));

    auto *cardLay = new QVBoxLayout(card);
    cardLay->setContentsMargins(kCardPadH, kCardPadV, kCardPadH, kCardPadV);
    cardLay->setSpacing(8);

    auto *titleLabel = new QLabel(document.title, card);
    titleLabel->setWordWrap(true);
    titleLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; font-size: 21px; font-weight: 700; }").arg(p.titleColor));
    cardLay->addWidget(titleLabel);

    QStringList metaParts;
    if (!document.publishedAt.isEmpty()) {
        metaParts << QStringLiteral("%1 %2")
                         .arg(I18n::instance().tr(QStringLiteral("legalPublishedLabel")),
                              document.publishedAt);
    }
    if (!document.updatedAt.isEmpty()) {
        metaParts << QStringLiteral("%1 %2")
                         .arg(I18n::instance().tr(QStringLiteral("legalUpdatedLabel")),
                              document.updatedAt);
    }
    if (!document.effectiveAt.isEmpty()) {
        metaParts << QStringLiteral("%1 %2")
                         .arg(I18n::instance().tr(QStringLiteral("legalEffectiveLabel")),
                              document.effectiveAt);
    }
    if (!metaParts.isEmpty()) {
        auto *metaLabel = new QLabel(metaParts.join(QStringLiteral("  ·  ")), card);
        metaLabel->setStyleSheet(
            QStringLiteral("QLabel { color: %1; font-size: 12px; }").arg(p.bodyColor));
        cardLay->addWidget(metaLabel);
    }
    cardLay->addSpacing(4);

    auto *scroll = new QScrollArea(card);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setStyleSheet(scrollStyle(p));
    nekoPolishScrollAreaViewport(scroll);

    auto *content = new QLabel(scroll);
    content->setTextFormat(Qt::RichText);
    content->setText(buildDocumentHtml(document, p));
    content->setWordWrap(true);
    content->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    content->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::LinksAccessibleByMouse);
    content->setOpenExternalLinks(true);
    content->setStyleSheet(
        QStringLiteral("QLabel { color: %1; font-size: 13px; background: transparent; }").arg(p.bodyColor));
    scroll->setWidget(content);
    cardLay->addWidget(scroll, 1);

    auto *buttonRow = new QHBoxLayout();
    buttonRow->addStretch();
    auto *closeBtn = new QPushButton(I18n::instance().tr(QStringLiteral("close")), card);
    closeBtn->setFixedHeight(40);
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setStyleSheet(primaryButtonStyle());
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    buttonRow->addWidget(closeBtn);
    cardLay->addLayout(buttonRow);

    outer->addWidget(card);

    setFixedWidth(kDocWidth);
    setFixedHeight(clampedDialogHeight(parent));
}

void LegalDialog::showUserAgreement(QWidget *parent)
{
    if (!ensureDocumentsLoaded()) {
        QMessageBox::warning(parent,
                             I18n::instance().tr(QStringLiteral("legalLoadFailedTitle")),
                             I18n::instance().tr(QStringLiteral("legalLoadFailed")));
        return;
    }
    LegalDialog dlg(Legal::userAgreement(), parent);
    dlg.exec();
}

void LegalDialog::showPrivacyPolicy(QWidget *parent)
{
    if (!ensureDocumentsLoaded()) {
        QMessageBox::warning(parent,
                             I18n::instance().tr(QStringLiteral("legalLoadFailedTitle")),
                             I18n::instance().tr(QStringLiteral("legalLoadFailed")));
        return;
    }
    LegalDialog dlg(Legal::privacyPolicy(), parent);
    dlg.exec();
}

// ─────────────────────────────────────────────────────────────

LegalConsentDialog::LegalConsentDialog(QWidget *parent)
    : QDialog(parent)
{
    polishFramelessDialog(this);

    const AuthDialogChrome::Palette p = AuthDialogChrome::currentPalette();

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(kOuterPad, kOuterPad, kOuterPad, kOuterPad);
    outer->setSpacing(0);

    auto *card = new QWidget(this);
    card->setObjectName(QStringLiteral("legalCard"));
    card->setStyleSheet(cardStyle(p));

    auto *cardLay = new QVBoxLayout(card);
    cardLay->setContentsMargins(kCardPadH, kCardPadV, kCardPadH, kCardPadV);
    cardLay->setSpacing(12);

    auto *titleLabel = new QLabel(I18n::instance().tr(QStringLiteral("legalConsentTitle")), card);
    titleLabel->setWordWrap(true);
    titleLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; font-size: 20px; font-weight: 700; }").arg(p.titleColor));
    cardLay->addWidget(titleLabel);

    auto *introLabel = new QLabel(card);
    introLabel->setTextFormat(Qt::RichText);
    introLabel->setText(renderInline(I18n::instance().tr(QStringLiteral("legalConsentIntro")), p.accent));
    introLabel->setWordWrap(true);
    introLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; font-size: 13px; }").arg(p.bodyColor));
    cardLay->addWidget(introLabel);

    m_agreementLink = new QPushButton(
        I18n::instance().tr(QStringLiteral("legalViewAgreement")), card);
    m_agreementLink->setCursor(Qt::PointingHandCursor);
    m_agreementLink->setStyleSheet(linkButtonStyle(p));
    connect(m_agreementLink, &QPushButton::clicked, this, [this]() {
        if (!ensureDocuments()) {
            refreshDocumentState();
            return;
        }
        LegalDialog::showUserAgreement(this);
    });
    cardLay->addWidget(m_agreementLink);

    m_privacyLink = new QPushButton(
        I18n::instance().tr(QStringLiteral("legalViewPrivacy")), card);
    m_privacyLink->setCursor(Qt::PointingHandCursor);
    m_privacyLink->setStyleSheet(linkButtonStyle(p));
    connect(m_privacyLink, &QPushButton::clicked, this, [this]() {
        if (!ensureDocuments()) {
            refreshDocumentState();
            return;
        }
        LegalDialog::showPrivacyPolicy(this);
    });
    cardLay->addWidget(m_privacyLink);

    m_statusLabel = new QLabel(card);
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setStyleSheet(
        QStringLiteral("QLabel { color: #ffb3b3; font-size: 12.5px; }"));
    cardLay->addWidget(m_statusLabel);

    m_retryBtn = new QPushButton(I18n::instance().tr(QStringLiteral("legalRetry")), card);
    m_retryBtn->setCursor(Qt::PointingHandCursor);
    m_retryBtn->setStyleSheet(linkButtonStyle(p));
    connect(m_retryBtn, &QPushButton::clicked, this, [this]() {
        m_statusLabel->setText(I18n::instance().tr(QStringLiteral("legalLoading")));
        QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
        ensureDocuments();
        refreshDocumentState();
    });
    cardLay->addWidget(m_retryBtn);

    cardLay->addSpacing(6);

    auto *buttonRow = new QHBoxLayout();
    buttonRow->setSpacing(10);

    auto *declineBtn = new QPushButton(I18n::instance().tr(QStringLiteral("legalDecline")), card);
    declineBtn->setFixedHeight(42);
    declineBtn->setCursor(Qt::PointingHandCursor);
    declineBtn->setStyleSheet(secondaryButtonStyle(p));
    connect(declineBtn, &QPushButton::clicked, this, &QDialog::reject);
    buttonRow->addWidget(declineBtn, 1);

    m_agreeBtn = new QPushButton(I18n::instance().tr(QStringLiteral("legalAgree")), card);
    m_agreeBtn->setFixedHeight(42);
    m_agreeBtn->setCursor(Qt::PointingHandCursor);
    m_agreeBtn->setStyleSheet(primaryButtonStyle());
    connect(m_agreeBtn, &QPushButton::clicked, this, [this]() {
        if (!ensureDocuments()) {
            refreshDocumentState();
            return;
        }
        accept();
    });
    buttonRow->addWidget(m_agreeBtn, 1);

    cardLay->addLayout(buttonRow);

    outer->addWidget(card);

    setFixedWidth(kConsentWidth);
    refreshDocumentState();
    centerOnScreen(this);
}

bool LegalConsentDialog::ensureDocuments()
{
    if (documentsReady())
        return true;
    ensureDocumentsLoaded();
    return documentsReady();
}

void LegalConsentDialog::refreshDocumentState()
{
    const bool ready = documentsReady();
    if (m_statusLabel) {
        m_statusLabel->setText(ready ? QString()
                                     : I18n::instance().tr(QStringLiteral("legalLoadFailed")));
        m_statusLabel->setVisible(!ready);
    }
    if (m_retryBtn) {
        m_retryBtn->setVisible(!ready);
    }
    if (m_agreementLink) {
        m_agreementLink->setEnabled(ready);
    }
    if (m_privacyLink) {
        m_privacyLink->setEnabled(ready);
    }
    if (m_agreeBtn) {
        m_agreeBtn->setEnabled(ready);
    }
    adjustSize();
    centerOnScreen(this);
}
