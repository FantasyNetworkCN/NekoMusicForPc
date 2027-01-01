/**
 * @file titlebar.cpp
 * @brief 自定义标题栏实现
 *
 * 56px 紧凑，毛玻璃背景 + 底部薰衣草紫微光线。
 */

#include "titlebar.h"
#include "theme/theme.h"
#include "theme/thememanager.h"
#include "ui/svgicon.h"
#include "ui/vippillbutton.h"
#include "core/i18n.h"
#include "core/usermanager.h"

#include <QHBoxLayout>
#include <QLineEdit>
#include <QLabel>
#include <QPushButton>
#include <QPainter>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QStyle>
#include <QEvent>
#include <QGuiApplication>
#include <QWindow>
#include <QToolTip>
#include "core/nekonetworkaccessmanager.h"
#include <QNetworkReply>
#include <QFontMetrics>
#include <QPainterPath>
#include <QUrl>
#include <QResizeEvent>
#include <QSizePolicy>

namespace {

constexpr int kTbAvatarPx = 28;
constexpr int kTbChevronPx = 12;

QColor iconNormal() {
    return Theme::ThemeManager::instance().isDarkMode() 
        ? QColor(245, 240, 255, 166) 
        : QColor(33, 37, 41, 166);
}

QColor iconActive() {
    return Theme::ThemeManager::instance().isDarkMode() 
        ? QColor(245, 240, 255, 230) 
        : QColor(33, 37, 41, 230);
}

QColor closeNormal() {
    return Theme::ThemeManager::instance().isDarkMode() 
        ? QColor(245, 240, 255, 180) 
        : QColor(33, 37, 41, 180);
}

QColor closeActive() {
    return QColor(242, 100, 100, 230); // 红色，保持不变
}

QColor chevronMuted()
{
    return Theme::ThemeManager::instance().isDarkMode() ? QColor(245, 240, 255, 140)
                                                        : QColor(33, 37, 41, 128);
}

/** 与 old TitleBar.vue 搜索图标 --text-light 一致 */
QColor searchBarIconMuted()
{
    return Theme::ThemeManager::instance().isDarkMode() ? QColor(245, 240, 255, 128)
                                                        : QColor(33, 37, 41, 140);
}
}

TitleBar::TitleBar(QWidget *parent) : QWidget(parent)
    , m_nam(new NekoNetworkAccessManager(this))
{
    setupUi();
    // 安装事件过滤器到 QApplication，捕获标题栏内所有子控件的鼠标事件
    QGuiApplication::instance()->installEventFilter(this);

    // 监听用户状态变化
    connect(&UserManager::instance(), &UserManager::loginStateChanged,
            this, &TitleBar::updateAvatar);
    connect(&UserManager::instance(), &UserManager::userInfoChanged,
            this, &TitleBar::updateAvatar);
    connect(&UserManager::instance(), &UserManager::vipStatusChanged,
            this, &TitleBar::updateVipPill);
    connect(&Theme::ThemeManager::instance(), &Theme::ThemeManager::themeChanged,
            this, [this](Theme::ThemeMode) {
                updateChevronPixmap();
                refreshSearchGlyph();
                if (m_backBtn)
                    m_backBtn->setIcon(Icons::iconNamed("NavigateBefore", 20, iconNormal(), iconActive()));
                m_notifyBtn->setIcon(Icons::iconNamed("Bell", 18, iconNormal(), iconActive()));
                m_settingsBtn->setIcon(Icons::iconNamed("Settings", 18, iconNormal(), iconActive()));
                findChild<QPushButton *>("tbMinBtn")->setIcon(Icons::iconNamed("WindowMinimize", 20, iconNormal(), iconActive()));
                updateMaximizeButton();
                findChild<QPushButton *>("tbCloseBtn")->setIcon(Icons::iconNamed("WindowClose", 20, closeNormal(), closeActive()));
            });
}

TitleBar::~TitleBar()
{
    if (m_avatarReply) {
        m_avatarReply->disconnect();
        m_avatarReply->abort();
        m_avatarReply->deleteLater();
        m_avatarReply = nullptr;
    }
}

bool TitleBar::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::WindowStateChange && watched == window())
        updateMaximizeButton();
    // 只处理 TitleBar 及其子控件的事件
    auto *w = qobject_cast<QWidget *>(watched);
    if (!w || !isAncestorOf(w)) {
        return QObject::eventFilter(watched, event);
    }

    switch (event->type()) {
    case QEvent::FocusIn: {
        if (watched == m_search && m_searchWrap) {
            m_searchWrap->setProperty("searchFocus", true);
            m_searchWrap->style()->unpolish(m_searchWrap);
            m_searchWrap->style()->polish(m_searchWrap);
        }
        break;
    }
    case QEvent::FocusOut: {
        if (watched == m_search && m_searchWrap) {
            m_searchWrap->setProperty("searchFocus", false);
            m_searchWrap->style()->unpolish(m_searchWrap);
            m_searchWrap->style()->polish(m_searchWrap);
        }
        break;
    }
    case QEvent::MouseButtonPress: {
        auto *e = static_cast<QMouseEvent *>(event);
        if (e->button() == Qt::LeftButton) {
            // 按钮和输入框不拦截，让它们自己处理
            if (qobject_cast<QPushButton *>(w) || qobject_cast<QLineEdit *>(w)) {
                return false;
            }
            // 点击搜索条空白处（如放大镜旁）时让输入框获得焦点
            if (m_searchWrap && (w == m_searchWrap || w == m_searchGlyph)) {
                if (m_search)
                    m_search->setFocus(Qt::MouseFocusReason);
                return true;
            }
            // 头像点击 - 扩大判定范围到整个头像区域及其子控件
            if (w == m_avatarWidget || 
                w == m_avatarIcon || 
                w == m_nicknameLabel || 
                w == m_dropdownIcon ||
                (m_avatarWidget && m_avatarWidget->isAncestorOf(w))) {
                emit avatarClicked();
                return true;
            }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            if (window()) window()->windowHandle()->startSystemMove();
#endif
            return true;
        }
        break;
    }
    case QEvent::MouseButtonDblClick: {
        auto *e = static_cast<QMouseEvent *>(event);
        if (e->button() == Qt::LeftButton && window()) {
            if (qobject_cast<QPushButton *>(w)) return false;
            window()->isMaximized() ? window()->showNormal() : window()->showMaximized();
            return true;
        }
        break;
    }
    case QEvent::Enter: {
        if (w == m_avatarWidget) {
            QString tip = UserManager::instance().isLoggedIn()
                ? UserManager::instance().userInfo().value("nickname").toString()
                : I18n::instance().tr("goToLogin");
            QToolTip::showText(QCursor::pos(), tip);
        }
        break;
    }
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent *e)
{
    if (e->button() == Qt::LeftButton && window())
        window()->isMaximized() ? window()->showNormal() : window()->showMaximized();
}

void TitleBar::setupUi()
{
    setObjectName(QStringLiteral("titleBar"));
    setFixedHeight(Theme::kTitleBarH);
    setAttribute(Qt::WA_StyledBackground, false);
    setAutoFillBackground(false);

    auto *lay = new QHBoxLayout(this);
    lay->setContentsMargins(24, 0, 8, 0);
    lay->setSpacing(8);

    m_backBtn = new QPushButton(this);
    m_backBtn->setObjectName("tbBackBtn");
    m_backBtn->setFixedSize(36, 36);
    m_backBtn->setIcon(Icons::iconNamed("NavigateBefore", 20, iconNormal(), iconActive()));
    m_backBtn->setCursor(Qt::PointingHandCursor);
    m_backBtn->setToolTip(I18n::instance().tr("back"));
    m_backBtn->setAccessibleName(I18n::instance().tr("back"));
    m_backBtn->setEnabled(false);
    connect(m_backBtn, &QPushButton::clicked, this, &TitleBar::backRequested);
    lay->addWidget(m_backBtn, 0, Qt::AlignVCenter);

    // ─── 搜索框（SPlayer Nav 居中条）────────────────
    m_searchWrap = new QWidget(this);
    m_searchWrap->setObjectName("tbSearchWrap");
    m_searchWrap->setAttribute(Qt::WA_StyledBackground, true);
    m_searchWrap->setCursor(Qt::PointingHandCursor);
    m_searchWrap->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_searchWrap->setFixedHeight(40);
    m_searchWrap->setMinimumWidth(180);
    m_searchWrap->setMaximumWidth(380);
    auto *searchLay = new QHBoxLayout(m_searchWrap);
    searchLay->setContentsMargins(14, 0, 14, 0);
    searchLay->setSpacing(8);

    m_searchGlyph = new QLabel(m_searchWrap);
    m_searchGlyph->setObjectName("tbSearchGlyph");
    m_searchGlyph->setFixedSize(16, 16);
    m_searchGlyph->setScaledContents(false);
    m_searchGlyph->setCursor(Qt::PointingHandCursor);
    searchLay->addWidget(m_searchGlyph, 0, Qt::AlignVCenter);

    m_search = new QLineEdit(m_searchWrap);
    m_search->setObjectName("tbSearchInner");
    m_search->setAttribute(Qt::WA_StyledBackground, true);
    m_search->setFrame(false);
    m_search->setAttribute(Qt::WA_MacShowFocusRect, false);
    m_search->setPlaceholderText(I18n::instance().tr("searchPlaceholder"));
    m_search->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_search->setMinimumHeight(24);
    m_search->setCursor(Qt::IBeamCursor);
    searchLay->addWidget(m_search, 1, Qt::AlignVCenter);

    refreshSearchGlyph();
    connect(m_search, &QLineEdit::returnPressed, this, [this]() {
        const QString q = m_search->text().trimmed();
        if (!q.isEmpty())
            emit searchRequested(q);
    });
    lay->addWidget(m_searchWrap, 1, Qt::AlignVCenter);
    lay->addStretch(1);

    // 账号区与设置、窗口按钮分组留白
    lay->addSpacing(8);

    // ─── 右侧控制 ────────────────────────────────────
    m_vipPill = new VipPillButton(this);
    connect(m_vipPill, &QPushButton::clicked, this, &TitleBar::vipClicked);
    lay->addWidget(m_vipPill, 0, Qt::AlignVCenter);
    lay->addSpacing(8);

    // 账号胶囊：头像 + 昵称 + 下拉提示
    m_avatarWidget = new QWidget(this);
    m_avatarWidget->setObjectName("tbAvatarWidget");
    m_avatarWidget->setCursor(Qt::PointingHandCursor);
    m_avatarWidget->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    auto *avatarLay = new QHBoxLayout(m_avatarWidget);
    avatarLay->setContentsMargins(10, 5, 10, 5);
    avatarLay->setSpacing(8);
    avatarLay->setAlignment(Qt::AlignVCenter);

    m_avatarIcon = new QLabel(m_avatarWidget);
    m_avatarIcon->setFixedSize(kTbAvatarPx, kTbAvatarPx);
    m_avatarIcon->setScaledContents(false);
    m_avatarIcon->setPixmap(QPixmap(QStringLiteral(":/icons/app.png"))
                               .scaled(kTbAvatarPx, kTbAvatarPx, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    avatarLay->addWidget(m_avatarIcon, 0, Qt::AlignVCenter);

    m_nicknameLabel = new QLabel(m_avatarWidget);
    m_nicknameLabel->setObjectName("tbNickname");
    m_nicknameLabel->setCursor(Qt::PointingHandCursor);
    m_nicknameLabel->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
    m_nicknameLabel->setMinimumWidth(48);
    m_nicknameLabel->setMaximumWidth(200);
    m_nicknameLabel->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_nicknameLabel->setMinimumHeight(kTbAvatarPx);
    avatarLay->addWidget(m_nicknameLabel, 0, Qt::AlignVCenter);

    m_dropdownIcon = new QLabel(m_avatarWidget);
    m_dropdownIcon->setObjectName("tbAccountChevron");
    m_dropdownIcon->setFixedSize(kTbChevronPx, kTbChevronPx);
    m_dropdownIcon->setCursor(Qt::PointingHandCursor);
    m_dropdownIcon->setScaledContents(false);
    avatarLay->addWidget(m_dropdownIcon, 0, Qt::AlignVCenter);

    updateAvatar();
    updateVipPill();
    lay->addWidget(m_avatarWidget, 0, Qt::AlignVCenter);

    lay->addSpacing(10);

    // 消息中心：铃铛 + 未读红点（未读数由 SSE 推送，无轮询）
    m_notifyBtn = new QPushButton(this);
    m_notifyBtn->setObjectName("tbIconBtn");
    m_notifyBtn->setFixedSize(36, 36);
    m_notifyBtn->setIcon(Icons::iconNamed("Bell", 18, iconNormal(), iconActive()));
    m_notifyBtn->setCursor(Qt::PointingHandCursor);
    connect(m_notifyBtn, &QPushButton::clicked, this, &TitleBar::notificationsClicked);
    m_notifyBadge = new QLabel(m_notifyBtn);
    m_notifyBadge->setObjectName("tbNotifyBadge");
    m_notifyBadge->setAlignment(Qt::AlignCenter);
    m_notifyBadge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_notifyBadge->hide();
    lay->addWidget(m_notifyBtn, 0, Qt::AlignVCenter);

    lay->addSpacing(4);

    auto *settingsBtn = new QPushButton(this);
    m_settingsBtn = settingsBtn;
    settingsBtn->setObjectName("tbIconBtn");
    settingsBtn->setFixedSize(36, 36);
    settingsBtn->setIcon(Icons::iconNamed("Settings", 18, iconNormal(), iconActive()));
    settingsBtn->setCursor(Qt::PointingHandCursor);
    settingsBtn->setToolTip(I18n::instance().tr("settings"));
    connect(settingsBtn, &QPushButton::clicked, this, &TitleBar::settingsClicked);
    lay->addWidget(settingsBtn, 0, Qt::AlignVCenter);

    lay->addSpacing(6);

    // 窗口控制（圆形彩色按钮）
    const QColor kMinHover = QColor(22, 119, 184);
    const QColor kCloseHover = QColor(232, 93, 117); // 红色

    auto *minBtn = new QPushButton(this);
    minBtn->setObjectName("tbMinBtn");
    minBtn->setFixedSize(32, 32);
    minBtn->setIcon(Icons::iconNamed("WindowMinimize", 20, iconNormal(), kMinHover));
    minBtn->setCursor(Qt::PointingHandCursor);
    minBtn->setToolTip(QStringLiteral("最小化"));
    connect(minBtn, &QPushButton::clicked, this, [this]() { if (window()) window()->showMinimized(); });
    lay->addWidget(minBtn, 0, Qt::AlignVCenter);

    auto *maxBtn = new QPushButton(this);
    m_maximizeBtn = maxBtn;
    maxBtn->setObjectName("tbMaxBtn");
    maxBtn->setFixedSize(32, 32);
    updateMaximizeButton();
    maxBtn->setCursor(Qt::PointingHandCursor);
    connect(maxBtn, &QPushButton::clicked, this, [this]() {
        if (window()) window()->isMaximized() ? window()->showNormal() : window()->showMaximized();
    });
    lay->addWidget(maxBtn, 0, Qt::AlignVCenter);

    auto *closeBtn = new QPushButton(this);
    closeBtn->setObjectName("tbCloseBtn");
    closeBtn->setFixedSize(32, 32);
    closeBtn->setIcon(Icons::iconNamed("WindowClose", 20, closeNormal(), kCloseHover));
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setToolTip(QStringLiteral("关闭"));
    connect(closeBtn, &QPushButton::clicked, this, [this]() { if (window()) window()->close(); });
    lay->addWidget(closeBtn, 0, Qt::AlignVCenter);
}

void TitleBar::updateMaximizeButton()
{
    const bool maximized = window()->isMaximized();
    m_maximizeBtn->setIcon(Icons::iconNamed(maximized ? "WindowRestore" : "WindowMaximize",
                                            20, iconNormal(), QColor(64, 197, 241)));
    const QString text = I18n::instance().tr(maximized ? "windowRestore" : "windowMaximize");
    m_maximizeBtn->setToolTip(text);
    m_maximizeBtn->setAccessibleName(text);
}

void TitleBar::retranslate()
{
    updateMaximizeButton();
    auto *search = findChild<QLineEdit *>("tbSearchInner");
    if (search) search->setPlaceholderText(I18n::instance().tr("searchPlaceholder"));

    // 铃铛与设置按钮同为 tbIconBtn 样式，只能用成员指针区分（findChild 会拿到先建的那个）
    if (m_settingsBtn) m_settingsBtn->setToolTip(I18n::instance().tr("settings"));
    if (m_backBtn) {
        m_backBtn->setToolTip(I18n::instance().tr("back"));
        m_backBtn->setAccessibleName(I18n::instance().tr("back"));
    }
    updateNotifyBadge();

    updateAvatar();
    updateVipPill();
}

void TitleBar::setBackEnabled(bool enabled)
{
    if (m_backBtn)
        m_backBtn->setEnabled(enabled);
}

void TitleBar::setUnreadCount(int unread)
{
    const int next = qMax(0, unread);
    if (next == m_unreadCount)
        return;
    m_unreadCount = next;
    updateNotifyBadge();
}

void TitleBar::updateNotifyBadge()
{
    if (!m_notifyBtn || !m_notifyBadge)
        return;

    m_notifyBtn->setToolTip(
        I18n::instance().tr(QStringLiteral("notificationsTooltip")).arg(m_unreadCount));
    if (m_unreadCount <= 0) {
        m_notifyBadge->hide();
        return;
    }

    m_notifyBadge->setText(m_unreadCount > 99 ? QStringLiteral("99+")
                                              : QString::number(m_unreadCount));
    m_notifyBadge->setStyleSheet(QStringLiteral(
        "QLabel#tbNotifyBadge { background: #E63950; color: #ffffff; border-radius: 8px; "
        "font-size: 10px; font-weight: 700; padding: 0 4px; }"));
    m_notifyBadge->adjustSize();
    const int w = qMax(16, m_notifyBadge->width());
    m_notifyBadge->setFixedSize(w, 16);
    m_notifyBadge->move(m_notifyBtn->width() - w, 0);
    m_notifyBadge->raise();
    m_notifyBadge->show();
}

void TitleBar::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    elideNickname();
}

QPoint TitleBar::avatarPos() const
{
    if (m_avatarWidget) {
        return m_avatarWidget->mapToGlobal(QPoint(m_avatarWidget->width() / 2, m_avatarWidget->height()));
    }
    return mapToGlobal(QPoint(width() - 40, height()));
}

void TitleBar::elideNickname()
{
    if (!m_nicknameLabel)
        return;

    if (!UserManager::instance().isLoggedIn()) {
        m_nicknameLabel->setText(I18n::instance().tr("goToLogin"));
        m_nicknameLabel->setToolTip(I18n::instance().tr("goToLogin"));
        return;
    }

    QString nickname = UserManager::instance().userInfo().value("nickname").toString();
    if (nickname.isEmpty())
        nickname = QStringLiteral("User");
    m_nicknameLabel->setToolTip(nickname);

    int avail = m_nicknameLabel->width() - 2;
    if (avail < 32)
        avail = 140;
    QFontMetrics fm(m_nicknameLabel->font());
    m_nicknameLabel->setText(fm.elidedText(nickname, Qt::ElideRight, avail));
}

void TitleBar::refreshSearchGlyph()
{
    if (!m_searchGlyph)
        return;
    m_searchGlyph->setPixmap(Icons::renderNamed("Search", 16, searchBarIconMuted()));
}

void TitleBar::updateChevronPixmap()
{
    if (!m_dropdownIcon)
        return;
    QPixmap arrow(kTbChevronPx, kTbChevronPx);
    arrow.fill(Qt::transparent);
    QPainter p(&arrow);
    p.setRenderHint(QPainter::Antialiasing);
    const QColor c = chevronMuted();
    p.setPen(QPen(c, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const qreal cx = kTbChevronPx * 0.5;
    const qreal y1 = kTbChevronPx * 0.38;
    const qreal y2 = kTbChevronPx * 0.62;
    p.drawLine(QPointF(cx - 3.0, y1), QPointF(cx, y2));
    p.drawLine(QPointF(cx, y2), QPointF(cx + 3.0, y1));
    m_dropdownIcon->setPixmap(arrow);
}

void TitleBar::updateAvatar()
{
    if (!m_avatarIcon || !m_nicknameLabel || !m_dropdownIcon) return;

    if (UserManager::instance().isLoggedIn()) {
        int userId = UserManager::instance().userInfo().value("id").toInt();
        if (userId > 0) {
            QString avatarUrl = QString::fromUtf8("%1/api/user/avatar/%2")
                .arg(Theme::kApiBase).arg(userId);
            loadAvatarAsync(avatarUrl, userId);
        } else {
            m_avatarIcon->setPixmap(QPixmap(QStringLiteral(":/icons/app.png"))
                               .scaled(kTbAvatarPx, kTbAvatarPx, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
        elideNickname();
    } else {
        if (m_avatarReply) {
            m_avatarReply->disconnect();
            m_avatarReply->abort();
            m_avatarReply->deleteLater();
            m_avatarReply = nullptr;
        }
        m_avatarIcon->setPixmap(QPixmap(QStringLiteral(":/icons/app.png"))
                               .scaled(kTbAvatarPx, kTbAvatarPx, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        m_nicknameLabel->setText(I18n::instance().tr("goToLogin"));
        m_nicknameLabel->setToolTip(I18n::instance().tr("goToLogin"));
    }

    updateChevronPixmap();
    updateVipPill();
}

void TitleBar::updateVipPill()
{
    if (!m_vipPill)
        return;

    const bool loggedIn = UserManager::instance().isLoggedIn();
    m_vipPill->setVisible(loggedIn);
    if (!loggedIn)
        return;

    const bool isVip = UserManager::instance().isVip();
    m_vipPill->setVipActive(isVip);
    m_vipPill->setToolTip(isVip ? I18n::instance().tr(QStringLiteral("vipPillTooltipActive"))
                                : I18n::instance().tr(QStringLiteral("vipPillTooltipInactive")));
}

void TitleBar::loadAvatarAsync(const QString &url, int userId)
{
    m_avatarIcon->setPixmap(QPixmap(QStringLiteral(":/icons/app.png"))
                               .scaled(kTbAvatarPx, kTbAvatarPx, Qt::KeepAspectRatio, Qt::SmoothTransformation));

    if (m_avatarReply) {
        m_avatarReply->disconnect();
        m_avatarReply->abort();
        m_avatarReply->deleteLater();
        m_avatarReply = nullptr;
    }

    QNetworkRequest req{QUrl(url)};
    req.setTransferTimeout(5000);
    QNetworkReply *reply = m_nam->get(req);
    m_avatarReply = reply;

    connect(reply, &QNetworkReply::finished, this, [this, reply, userId]() {
        if (m_avatarReply == reply)
            m_avatarReply = nullptr;
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
            return;
        if (!UserManager::instance().isLoggedIn())
            return;
        if (UserManager::instance().userInfo().value("id").toInt() != userId)
            return;
        QPixmap pixmap;
        if (!pixmap.loadFromData(reply->readAll()))
            return;
        QPixmap scaled = pixmap.scaled(kTbAvatarPx, kTbAvatarPx, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        QPixmap rounded(kTbAvatarPx, kTbAvatarPx);
        rounded.fill(Qt::transparent);
        QPainter p(&rounded);
        p.setRenderHint(QPainter::Antialiasing);
        QPainterPath path;
        path.addRoundedRect(0, 0, kTbAvatarPx, kTbAvatarPx, kTbAvatarPx / 2, kTbAvatarPx / 2);
        p.setClipPath(path);
        p.drawPixmap(0, 0, scaled);
        m_avatarIcon->setPixmap(rounded);
    });
}

void TitleBar::paintEvent(QPaintEvent *)
{
    /* 不绘制底色，透出整窗底图；搜索框等子控件仍由 QSS 单独样式 */
}
