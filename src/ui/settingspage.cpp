/**
 * @file settingspage.cpp
 * @brief 设置页面实现
 */

#include "settingspage.h"
#include "core/apiclient.h"
#include "core/i18n.h"
#include "core/mcpserver.h"
#include "core/appshortcuts.h"
#include "core/micsynccontroller.h"
#include "core/shellbackdropsettings.h"
#include "core/appearancesettings.h"
#include "core/lyriceffectsettings.h"
#include "core/usermanager.h"
#include "ui/logindialog.h"
#include "ui/legaldialog.h"
#include "ui/shortcutcapturebutton.h"
#include "ui/toggleswitch.h"
#include "ui/toast.h"
#include "theme/theme.h"
#include "theme/thememanager.h"
#include "ui/glasswidget.h"
#include "ui/glasspaint.h"
#include "ui/liquidglass.h"
#include "ui/scrollareafix.h"
#include "ui/svgicon.h"
#include "version.h"

#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QComboBox>
#include <QLineEdit>
#include "core/nekonetworkaccessmanager.h"
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QDateTime>
#include <QScrollArea>
#include <QStackedWidget>
#include <QScrollBar>
#include <QSlider>
#include <QSignalBlocker>
#include <QFrame>
#include <QSettings>
#include <QCheckBox>
#include <QClipboard>
#include <QGuiApplication>
#include <QIntValidator>
#include <QUuid>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>
#include <QDesktopServices>
#include <QUrl>
#include <QFileDialog>
#include <QColorDialog>
#include <QFileInfo>
#include <QPixmap>
#include <QColor>
#include <QResizeEvent>
#include <QSizePolicy>
#include <QFontMetrics>

#include <functional>

namespace {

constexpr auto kGithubUrl = "https://github.com/FantasyNetworkCN/NekoMusicForPc";
constexpr auto kApiDocsUrl = "https://github.com/FantasyNetworkCN/NekoMusicDocs";
constexpr int kSettingsTabCount = 5;

QString formatAccountDate(const QString &raw)
{
    if (raw.isEmpty())
        return QStringLiteral("-");
    QDateTime dt = QDateTime::fromString(raw, Qt::ISODate);
    if (!dt.isValid())
        dt = QDateTime::fromString(raw, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (!dt.isValid())
        return raw;
    return dt.toString(QStringLiteral("yyyy-MM-dd"));
}

bool isLoopbackHost(const QString &host)
{
    const QString normalized = host.trimmed().toLower();
    return normalized == QStringLiteral("localhost")
        || normalized == QStringLiteral("::1")
        || normalized == QStringLiteral("[::1]")
        || normalized.startsWith(QStringLiteral("127."));
}

QString normalizeMusicSourceBase(const QString &raw)
{
    const QString text = raw.trimmed();
    if (text.isEmpty())
        return {};
    const QUrl url(text.contains(QStringLiteral("://")) ? text
                                                        : QStringLiteral("https://") + text,
                   QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
        || url.hasQuery() || url.hasFragment()) {
        return {};
    }
    const QString scheme = url.scheme().toLower();
    if (scheme != QStringLiteral("https")
        && !(scheme == QStringLiteral("http") && isLoopbackHost(url.host()))) {
        return {};
    }
    QUrl normalized;
    normalized.setScheme(scheme);
    normalized.setHost(url.host().toLower());
    normalized.setPort(url.port());
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    normalized.setPath(path);
    QString result = normalized.toString(QUrl::FullyEncoded);
    while (result.endsWith(QLatin1Char('/')))
        result.chop(1);
    return result;
}

bool isValidGithubSegment(const QString &value)
{
    if (value.isEmpty())
        return false;
    for (const QChar ch : value) {
        if (!ch.isLetterOrNumber() && ch != QLatin1Char('-') && ch != QLatin1Char('_')
            && ch != QLatin1Char('.')) {
            return false;
        }
    }
    return true;
}

QString normalizeGithubRepositoryUrl(const QString &raw)
{
    const QUrl url(raw.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.host().compare(QStringLiteral("github.com"), Qt::CaseInsensitive) != 0
        || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()
        || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0) {
        return {};
    }
    QString path = url.path();
    while (path.startsWith(QLatin1Char('/')))
        path.remove(0, 1);
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    const QStringList segments = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (segments.size() != 2 || !isValidGithubSegment(segments[0])
        || !isValidGithubSegment(segments[1])) {
        return {};
    }
    QString repository = segments[1];
    if (repository.endsWith(QStringLiteral(".git")))
        repository.chop(4);
    if (repository.isEmpty())
        return {};
    return QStringLiteral("https://github.com/%1/%2").arg(segments[0], repository);
}

bool readMusicSourceManifest(const QByteArray &body, QString *sourceUrl)
{
    QJsonParseError parseError{};
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        return false;
    const QJsonObject root = document.object();
    if (!root.value(QStringLiteral("success")).toBool())
        return false;
    const QJsonObject data = root.value(QStringLiteral("data")).toObject();
    if (data.value(QStringLiteral("schema")).toString() != QStringLiteral("nekomusic-agpl-source/v1")
        || data.value(QStringLiteral("project")).toString() != QStringLiteral("NekoMusic")
        || data.value(QStringLiteral("license")).toString() != QStringLiteral("AGPL-3.0-only")
        || data.value(QStringLiteral("apiProtocol")).toInt() != 1) {
        return false;
    }
    const QString normalized = normalizeGithubRepositoryUrl(
        data.value(QStringLiteral("sourceUrl")).toString());
    if (normalized.isEmpty())
        return false;
    *sourceUrl = normalized;
    return true;
}

bool isAgplGithubLicense(const QJsonObject &repository)
{
    const QString spdx = repository.value(QStringLiteral("license")).toObject()
                             .value(QStringLiteral("spdx_id")).toString();
    return spdx == QStringLiteral("AGPL-3.0")
        || spdx == QStringLiteral("AGPL-3.0-only")
        || spdx == QStringLiteral("AGPL-3.0-or-later");
}

} // namespace

SettingsPage::SettingsPage(ApiClient *apiClient, QWidget *parent)
    : QWidget(parent), m_apiClient(apiClient)
{
    setAttribute(Qt::WA_StyledBackground, false);
    setAutoFillBackground(false);
    m_nam = new NekoNetworkAccessManager(this);
    setupUi();
    scheduleMusicSourceComplianceCheck(true);
    connect(&Theme::ThemeManager::instance(), &Theme::ThemeManager::themeChanged, this,
            [this](Theme::ThemeMode mode) {
                Q_UNUSED(mode);
                const auto cards = findChildren<GlassWidget *>();
                for (auto *card : cards)
                    GlassPaint::applyFrostedSurface(card, Theme::ThemeManager::instance().isDarkMode());
                applyScrollbarStyle();
            });
    connect(&UserManager::instance(), &UserManager::loginStateChanged, this,
            &SettingsPage::refreshAccountSection);
    connect(&UserManager::instance(), &UserManager::userInfoChanged, this,
            &SettingsPage::refreshAccountSection);
    refreshAccountSection();
}

QWidget *SettingsPage::createSettingsCard(QWidget *parent, QVBoxLayout **layoutOut)
{
    auto *card = new GlassWidget(parent);
    card->setBorderRadius(Theme::kRXl);
    GlassPaint::applyFrostedSurface(card, Theme::ThemeManager::instance().isDarkMode());
    QWidget *cardBody = card->contentWidget();

    auto *cardLay = new QVBoxLayout(cardBody);
    cardLay->setContentsMargins(24, 20, 24, 20);
    cardLay->setSpacing(16);
    if (layoutOut)
        *layoutOut = cardLay;
    return card;
}

QPushButton *SettingsPage::createTabButton(const QString &text, const char *iconName, QWidget *parent)
{
    auto *btn = new QPushButton(text, parent);
    btn->setObjectName(QStringLiteral("settingsTabBtn"));
    btn->setCheckable(true);
    btn->setCursor(Qt::PointingHandCursor);
    btn->setMinimumHeight(38);
    btn->setIcon(Icons::renderNamed(iconName, 18, QColor(22, 119, 184)));
    btn->setIconSize(QSize(18, 18));
    return btn;
}

void SettingsPage::setActiveSettingsTab(int index)
{
    if (!m_settingsStack || index < 0 || index >= m_settingsStack->count())
        return;
    m_settingsStack->setCurrentIndex(index);
    const QList<QPushButton *> tabs = {m_generalTabBtn, m_appearanceTabBtn, m_shortcutsTabBtn, m_aboutTabBtn, m_mcpTabBtn};
    for (int i = 0; i < tabs.size(); ++i) {
        if (tabs[i])
            tabs[i]->setChecked(i == index);
    }
    QSettings settings;
    settings.setValue(QStringLiteral("settings/pageTab"), index);
    if (m_scrollArea && m_scrollArea->verticalScrollBar())
        m_scrollArea->verticalScrollBar()->setValue(0);
    updateTabBarGeometry();
}

void SettingsPage::updateTabBarGeometry()
{
    if (!m_tabBarWidget)
        return;

    const int available = m_scrollArea ? qMax(320, m_scrollArea->viewport()->width() - 64) : width();
    const bool compact = available < 620;
    const QList<QPushButton *> tabs = {m_generalTabBtn, m_appearanceTabBtn, m_shortcutsTabBtn, m_aboutTabBtn, m_mcpTabBtn};
    for (auto *tab : tabs) {
        if (!tab)
            continue;
        tab->setMinimumWidth(compact ? 104 : 118);
        tab->setSizePolicy(compact ? QSizePolicy::Fixed : QSizePolicy::Preferred, QSizePolicy::Fixed);
    }
    m_tabBarWidget->setMinimumWidth(compact ? 5 * 112 : 0);
}

void SettingsPage::setupUi()
{
    auto *scroll = new QScrollArea(this);
    m_scrollArea = scroll;
    scroll->setObjectName(QStringLiteral("settingsScroll"));
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setFrameShape(QFrame::NoFrame);

    auto *container = new QWidget(scroll);
    auto *lay = new QVBoxLayout(container);
    lay->setContentsMargins(32, 32, 32, 32);
    lay->setSpacing(16);

    auto *headerRow = new QWidget(container);
    auto *headerLay = new QHBoxLayout(headerRow);
    headerLay->setContentsMargins(0, 0, 0, 0);
    headerLay->setSpacing(12);

    auto *titleWrap = new QWidget(headerRow);
    auto *titleLay = new QVBoxLayout(titleWrap);
    titleLay->setContentsMargins(0, 0, 0, 0);
    titleLay->setSpacing(4);
    m_titleLabel = new QLabel(I18n::instance().settingsTitle(), titleWrap);
    m_titleLabel->setObjectName(QStringLiteral("settingsTitle"));
    titleLay->addWidget(m_titleLabel);
    m_descLabel = new QLabel(I18n::instance().tr(QStringLiteral("settingsDesc")), titleWrap);
    m_descLabel->setObjectName(QStringLiteral("settingsInfo"));
    m_descLabel->setWordWrap(true);
    titleLay->addWidget(m_descLabel);
    headerLay->addWidget(titleWrap, 1);
    lay->addWidget(headerRow);

    auto *tabsScroller = new QScrollArea(container);
    tabsScroller->setObjectName(QStringLiteral("settingsTabScroller"));
    m_tabScroller = tabsScroller;
    tabsScroller->setWidgetResizable(true);
    tabsScroller->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    tabsScroller->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tabsScroller->setFrameShape(QFrame::NoFrame);
    tabsScroller->setFixedHeight(46);

    auto *tabsRow = new QWidget(tabsScroller);
    m_tabBarWidget = tabsRow;
    tabsRow->setObjectName(QStringLiteral("settingsTabBar"));
    auto *tabsLay = new QHBoxLayout(tabsRow);
    tabsLay->setContentsMargins(0, 0, 0, 0);
    tabsLay->setSpacing(8);
    m_generalTabBtn = createTabButton(I18n::instance().tr(QStringLiteral("settingsTabGeneral")), "Settings", tabsRow);
    m_appearanceTabBtn = createTabButton(I18n::instance().tr(QStringLiteral("settingsTabAppearance")), "Palette", tabsRow);
    m_shortcutsTabBtn = createTabButton(I18n::instance().tr(QStringLiteral("settingsTabShortcuts")), "Keyboard", tabsRow);
    m_aboutTabBtn = createTabButton(I18n::instance().tr(QStringLiteral("settingsTabAbout")), "Info", tabsRow);
    m_mcpTabBtn = createTabButton(I18n::instance().tr(QStringLiteral("settingsTabMcp")), "Extension", tabsRow);
    tabsLay->addWidget(m_generalTabBtn);
    tabsLay->addWidget(m_appearanceTabBtn);
    tabsLay->addWidget(m_shortcutsTabBtn);
    tabsLay->addWidget(m_aboutTabBtn);
    tabsLay->addWidget(m_mcpTabBtn);
    tabsLay->addStretch();
    tabsScroller->setWidget(tabsRow);
    lay->addWidget(tabsScroller);

    m_settingsStack = new QStackedWidget(container);
    m_settingsStack->setObjectName(QStringLiteral("settingsStack"));
    lay->addWidget(m_settingsStack);

    connect(m_generalTabBtn, &QPushButton::clicked, this, [this]() { setActiveSettingsTab(0); });
    connect(m_appearanceTabBtn, &QPushButton::clicked, this, [this]() { setActiveSettingsTab(1); });
    connect(m_shortcutsTabBtn, &QPushButton::clicked, this, [this]() { setActiveSettingsTab(2); });
    connect(m_aboutTabBtn, &QPushButton::clicked, this, [this]() { setActiveSettingsTab(3); });
    connect(m_mcpTabBtn, &QPushButton::clicked, this, [this]() { setActiveSettingsTab(4); });

    QVBoxLayout *generalLay = nullptr;
    QWidget *generalCard = createSettingsCard(container, &generalLay);
    QWidget *generalBody = static_cast<GlassWidget *>(generalCard)->contentWidget();

    // ── 账号（直接内嵌展示，可修改昵称）────────────────────
    m_accountSectionLabel = new QLabel(I18n::instance().tr(QStringLiteral("account")), generalBody);
    m_accountSectionLabel->setObjectName("settingsLabel");
    generalLay->addWidget(m_accountSectionLabel);

    m_accountContent = new QWidget(generalBody);
    auto *accountLay = new QHBoxLayout(m_accountContent);
    accountLay->setContentsMargins(0, 0, 0, 0);
    accountLay->setSpacing(18);

    m_accountAvatar = new QLabel(m_accountContent);
    m_accountAvatar->setFixedSize(72, 72);
    accountLay->addWidget(m_accountAvatar, 0, Qt::AlignTop);

    auto *accountInfoCol = new QVBoxLayout();
    accountInfoCol->setSpacing(10);

    auto *nicknameRow = new QHBoxLayout();
    nicknameRow->setSpacing(10);

    m_accountNicknameCaption = new QLabel(I18n::instance().tr(QStringLiteral("nickname")), m_accountContent);
    m_accountNicknameCaption->setObjectName("settingsLabel");
    nicknameRow->addWidget(m_accountNicknameCaption);

    m_accountNicknameValue = new QLabel(m_accountContent);
    m_accountNicknameValue->setObjectName("settingsLabel");
    m_accountNicknameValue->setTextInteractionFlags(Qt::TextSelectableByMouse);
    nicknameRow->addWidget(m_accountNicknameValue, 1);

    m_accountEditBtn = new QPushButton(
            I18n::instance().tr(QStringLiteral("nekoAuthAccountCenter")), m_accountContent);
    m_accountEditBtn->setObjectName("settingsLinkBtn");
    m_accountEditBtn->setCursor(Qt::PointingHandCursor);
    m_accountEditBtn->setFlat(true);
    connect(m_accountEditBtn, &QPushButton::clicked, this, &SettingsPage::openNekoAuthAccountCenter);
    nicknameRow->addWidget(m_accountEditBtn);

    accountInfoCol->addLayout(nicknameRow);

    auto addAccountRow = [&](QLabel *&caption, QLabel *&value) {
        auto *row = new QHBoxLayout();
        row->setSpacing(10);
        caption = new QLabel(m_accountContent);
        caption->setObjectName("settingsLabel");
        row->addWidget(caption);
        value = new QLabel(m_accountContent);
        value->setObjectName("settingsInfo");
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        row->addWidget(value, 1);
        accountInfoCol->addLayout(row);
    };
    addAccountRow(m_accountEmailCaption, m_accountEmailValue);
    addAccountRow(m_accountVipCaption, m_accountVipValue);
    addAccountRow(m_accountCreatedCaption, m_accountCreatedValue);
    m_accountEmailCaption->setText(I18n::instance().tr(QStringLiteral("email")));
    m_accountVipCaption->setText(I18n::instance().tr(QStringLiteral("vipStatusLabel")));
    m_accountCreatedCaption->setText(I18n::instance().tr(QStringLiteral("registerTime")));
    updateAccountCaptionWidth();
    accountInfoCol->addStretch();

    accountLay->addLayout(accountInfoCol, 1);
    generalLay->addWidget(m_accountContent);

    // 未登录：提示 + 去登录
    m_accountGuestWrap = new QWidget(generalBody);
    auto *guestLay = new QHBoxLayout(m_accountGuestWrap);
    guestLay->setContentsMargins(0, 0, 0, 0);
    guestLay->setSpacing(12);

    m_accountGuestHint = new QLabel(I18n::instance().tr(QStringLiteral("loginRequired")), m_accountGuestWrap);
    m_accountGuestHint->setObjectName("settingsInfo");
    m_accountGuestHint->setWordWrap(true);
    guestLay->addWidget(m_accountGuestHint);
    guestLay->addStretch();

    m_accountLoginBtn = new QPushButton(I18n::instance().tr(QStringLiteral("goToLogin")), m_accountGuestWrap);
    m_accountLoginBtn->setObjectName("settingsLinkBtn");
    m_accountLoginBtn->setCursor(Qt::PointingHandCursor);
    m_accountLoginBtn->setFlat(true);
    connect(m_accountLoginBtn, &QPushButton::clicked, this, [this]() {
        LoginDialog dlg(window());
        dlg.exec();
        refreshAccountSection();
    });
    guestLay->addWidget(m_accountLoginBtn);
    generalLay->addWidget(m_accountGuestWrap);

    auto *accountDivider = new QFrame(generalBody);
    accountDivider->setFrameShape(QFrame::HLine);
    accountDivider->setObjectName("settingsDivider");
    generalLay->addWidget(accountDivider);

    // 语言设置
    auto *langRow = new QHBoxLayout();
    m_langLabel = new QLabel(I18n::instance().languageLabel(), generalBody);
    m_langLabel->setObjectName("settingsLabel");
    langRow->addWidget(m_langLabel);
    langRow->addStretch();

    m_langCombo = new QComboBox(generalBody);
    LiquidGlass::installComboBox(m_langCombo);
    m_langCombo->setObjectName("settingsCombo");
    m_langCombo->blockSignals(true);
    m_langCombo->addItem(I18n::instance().languageChinese(), I18n::ZhCN);
    m_langCombo->addItem(I18n::instance().languageNya(), I18n::NyaCN);
    m_langCombo->addItem(I18n::instance().languageEnglish(), I18n::EnUS);

    // 恢复保存的语言设置
    QSettings settings;
    I18n::Language savedLang = static_cast<I18n::Language>(
        settings.value("language", static_cast<int>(I18n::ZhCN)).toInt());
    I18n::instance().setLanguage(savedLang);
    int idx = (savedLang == I18n::ZhCN) ? 0 : (savedLang == I18n::NyaCN) ? 1 : 2;
    m_langCombo->setCurrentIndex(idx);

    m_langCombo->blockSignals(false);
    connect(m_langCombo, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        auto lang = static_cast<I18n::Language>(m_langCombo->itemData(index).toInt());
        I18n::instance().setLanguage(lang);
        // 保存设置
        QSettings settings;
        settings.setValue("language", static_cast<int>(lang));
        retranslate();
        emit languageChanged(lang);
    });
    langRow->addWidget(m_langCombo);
    generalLay->addLayout(langRow);

    auto *musicSourceDivider = new QFrame(generalBody);
    musicSourceDivider->setFrameShape(QFrame::HLine);
    musicSourceDivider->setObjectName("settingsDivider");
    generalLay->addWidget(musicSourceDivider);

    m_musicSourceLabel = createBoundLabel(QStringLiteral("musicSource"), generalBody);
    generalLay->addWidget(m_musicSourceLabel);

    m_musicSourceHintLabel = createBoundLabel(QStringLiteral("musicSourceHint"), generalBody,
                                              "settingsInfo");
    m_musicSourceHintLabel->setWordWrap(true);
    generalLay->addWidget(m_musicSourceHintLabel);

    auto *musicSourceRow = new QHBoxLayout();
    musicSourceRow->setSpacing(10);
    m_musicSourceEdit = new QLineEdit(Theme::apiBase(), generalBody);
    m_musicSourceEdit->setObjectName(QStringLiteral("settingsInput"));
    m_musicSourceEdit->setPlaceholderText(QString::fromLatin1(Theme::kDefaultApiBase));
    musicSourceRow->addWidget(m_musicSourceEdit, 1);

    m_musicSourceVerifyBtn = new QPushButton(
        I18n::instance().tr(QStringLiteral("musicSourceVerify")), generalBody);
    m_musicSourceVerifyBtn->setObjectName(QStringLiteral("settingsPrimaryBtn"));
    m_musicSourceVerifyBtn->setCursor(Qt::PointingHandCursor);
    connect(m_musicSourceVerifyBtn, &QPushButton::clicked, this,
            [this]() { verifyMusicSource(false); });
    musicSourceRow->addWidget(m_musicSourceVerifyBtn);

    m_musicSourceResetBtn = new QPushButton(
        I18n::instance().tr(QStringLiteral("musicSourceReset")), generalBody);
    m_musicSourceResetBtn->setObjectName(QStringLiteral("settingsLinkBtn"));
    m_musicSourceResetBtn->setCursor(Qt::PointingHandCursor);
    m_musicSourceResetBtn->setFlat(true);
    m_musicSourceResetBtn->setEnabled(
        Theme::apiBase() != QString::fromLatin1(Theme::kDefaultApiBase));
    connect(m_musicSourceResetBtn, &QPushButton::clicked, this, [this]() {
        applyMusicSource(QString::fromLatin1(Theme::kDefaultApiBase));
    });
    musicSourceRow->addWidget(m_musicSourceResetBtn);
    generalLay->addLayout(musicSourceRow);

    m_musicSourceStatusLabel = new QLabel(generalBody);
    m_musicSourceStatusLabel->setObjectName(QStringLiteral("settingsInfo"));
    m_musicSourceStatusLabel->setWordWrap(true);
    m_musicSourceStatusLabel->setText(
        Theme::apiBase() == QString::fromLatin1(Theme::kDefaultApiBase)
            ? I18n::instance().tr(QStringLiteral("musicSourceDefault"))
            : I18n::instance().tr(QStringLiteral("musicSourceCurrent")).arg(Theme::apiBase()));
    generalLay->addWidget(m_musicSourceStatusLabel);

    auto *generalDivider = new QFrame(generalBody);
    generalDivider->setFrameShape(QFrame::HLine);
    generalDivider->setObjectName("settingsDivider");
    generalLay->addWidget(generalDivider);

    // 系统通知：消息中心收到新消息时额外弹一条桌面通知
    auto *sysNotifyRow = new QHBoxLayout();
    m_sysNotifyLabel = new QLabel(I18n::instance().tr("systemNotifyEnable"), generalBody);
    m_sysNotifyLabel->setObjectName("settingsLabel");
    sysNotifyRow->addWidget(m_sysNotifyLabel);
    sysNotifyRow->addStretch();

    m_sysNotifyToggle = new ToggleSwitch(generalBody);
    m_sysNotifyToggle->setChecked(
        settings.value(QStringLiteral("notifications/system"), true).toBool());
    connect(m_sysNotifyToggle, &QAbstractButton::toggled, this, [](bool on) {
        QSettings store;
        store.setValue(QStringLiteral("notifications/system"), on);
    });
    sysNotifyRow->addWidget(m_sysNotifyToggle);
    generalLay->addLayout(sysNotifyRow);

    m_sysNotifyHintLabel = new QLabel(I18n::instance().tr("systemNotifyHint"), generalBody);
    m_sysNotifyHintLabel->setObjectName("settingsInfo");
    m_sysNotifyHintLabel->setWordWrap(true);
    generalLay->addWidget(m_sysNotifyHintLabel);

    // 麦克风同步（快捷键可在「快捷键」设置中修改）
    m_micSyncSectionLabel = new QLabel(I18n::instance().tr("micSyncSection"), generalBody);
    m_micSyncSectionLabel->setObjectName("settingsLabel");
    generalLay->addWidget(m_micSyncSectionLabel);

    auto *micSyncRow = new QHBoxLayout();
    m_micSyncEnableLabel = new QLabel(I18n::instance().tr("micSyncEnable"), generalBody);
    m_micSyncEnableLabel->setObjectName("settingsLabel");
    micSyncRow->addWidget(m_micSyncEnableLabel);
    micSyncRow->addStretch();

    m_micSyncToggle = new ToggleSwitch(generalBody);
    m_micSyncToggle->setChecked(MicSyncController::instance().isEnabled());
    connect(m_micSyncToggle, &QAbstractButton::toggled, this, [](bool on) {
        MicSyncController::instance().setEnabled(on);
    });
    micSyncRow->addWidget(m_micSyncToggle);
    m_micSyncInstallBtn = new QPushButton(I18n::instance().tr("micSyncInstall"), generalBody);
    m_micSyncInstallBtn->setObjectName("settingsSecondaryButton");
    m_micSyncInstallBtn->setVisible(false);
    connect(m_micSyncInstallBtn, &QPushButton::clicked, this, [this]() {
        if (MicSyncController::installBundledDriver())
            Toast::show(window(), I18n::instance().tr("micSyncInstallPending"), Toast::Info, 5000);
        else
            Toast::show(window(), I18n::instance().tr("micSyncWindowsNoCable"), Toast::Error, 5000);
    });
    micSyncRow->addWidget(m_micSyncInstallBtn);
    generalLay->addLayout(micSyncRow);

    m_micSyncHintLabel = new QLabel(generalBody);
    m_micSyncHintLabel->setObjectName("settingsInfo");
    m_micSyncHintLabel->setWordWrap(true);
    generalLay->addWidget(m_micSyncHintLabel);

    auto &micSync = MicSyncController::instance();
    connect(&micSync, &MicSyncController::enabledChanged, this, [this](bool on) {
        if (m_micSyncToggle)
            m_micSyncToggle->setChecked(on);
    });
    connect(&micSync, &MicSyncController::failed, this, [this](const QString &reason) {
        if (m_micSyncToggle)
            m_micSyncToggle->setChecked(MicSyncController::instance().isEnabled());
        Toast::show(window(), reason, Toast::Error, 5000);
    });
    connect(&AppShortcuts::instance(), &AppShortcuts::shortcutsChanged, this, [this]() {
        refreshMicSyncRow();
    });

    generalLay->addStretch();

    QVBoxLayout *appearanceLay = nullptr;
    QWidget *appearanceCard = createSettingsCard(container, &appearanceLay);
    QWidget *appearanceBody = static_cast<GlassWidget *>(appearanceCard)->contentWidget();

    // 主题设置（桌面歌词入口在播放栏「词」按钮，此处不重复）
    auto *themeRow = new QHBoxLayout();
    m_themeLabel = new QLabel(I18n::instance().tr("theme"), appearanceBody);
    m_themeLabel->setObjectName("settingsLabel");
    themeRow->addWidget(m_themeLabel);
    themeRow->addStretch();

    m_themeCombo = new QComboBox(appearanceBody);
    LiquidGlass::installComboBox(m_themeCombo);
    m_themeCombo->setObjectName("settingsCombo");
    m_themeCombo->blockSignals(true);
    m_themeCombo->addItem(I18n::instance().tr("themeSystem"), static_cast<int>(Theme::System));
    m_themeCombo->addItem(I18n::instance().tr("themeDark"), static_cast<int>(Theme::Dark));
    m_themeCombo->addItem(I18n::instance().tr("themeLight"), static_cast<int>(Theme::Light));

    const Theme::ThemeMode savedTheme = Theme::ThemeManager::instance().currentMode();
    const int themeIdx = (savedTheme == Theme::System) ? 0 : (savedTheme == Theme::Dark) ? 1 : 2;
    m_themeCombo->setCurrentIndex(themeIdx);

    m_themeCombo->blockSignals(false);
    connect(m_themeCombo, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        const auto theme = static_cast<Theme::ThemeMode>(m_themeCombo->itemData(index).toInt());
        Theme::ThemeManager::instance().setMode(theme);
    });
    themeRow->addWidget(m_themeCombo);
    appearanceLay->addLayout(themeRow);

    auto &appearance = AppearanceSettings::instance();
    auto *glassRow = new QHBoxLayout();
    auto *glassLabel = createBoundLabel(QStringLiteral("liquidGlass"), appearanceBody);
    auto *glassToggle = new ToggleSwitch(appearanceBody);
    m_liquidGlassToggle = glassToggle;
    glassToggle->setObjectName(QStringLiteral("liquidGlassToggle"));
    glassToggle->setAccessibleName(glassLabel->text());
    glassToggle->setChecked(appearance.liquidGlassEnabled());
    connect(glassToggle, &QAbstractButton::toggled, &appearance,
            &AppearanceSettings::setLiquidGlassEnabled);
    connect(&appearance, &AppearanceSettings::liquidGlassChanged, glassToggle, [glassToggle](bool on) {
        const QSignalBlocker blocker(glassToggle);
        glassToggle->setChecked(on);
    });
    glassRow->addWidget(glassLabel, 1);
    glassRow->addWidget(glassToggle, 0, Qt::AlignRight);
    appearanceLay->addLayout(glassRow);

    auto *lineEffects = new QFrame(appearanceBody);
    lineEffects->setFrameShape(QFrame::HLine);
    lineEffects->setObjectName("settingsDivider");
    appearanceLay->addWidget(lineEffects);
    setupLyricEffectSection(appearanceLay, appearanceBody);

    auto *linePersonalize = new QFrame(appearanceBody);
    linePersonalize->setFrameShape(QFrame::HLine);
    linePersonalize->setObjectName("settingsDivider");
    appearanceLay->addWidget(linePersonalize);

    setupPersonalizationSection(appearanceLay, appearanceBody);
    appearanceLay->addStretch();

    QVBoxLayout *shortcutsLay = nullptr;
    QWidget *shortcutsCard = createSettingsCard(container, &shortcutsLay);
    QWidget *shortcutsBody = static_cast<GlassWidget *>(shortcutsCard)->contentWidget();

    m_shortcutsSectionLabel = new QLabel(I18n::instance().tr("shortcuts"), shortcutsBody);
    m_shortcutsSectionLabel->setObjectName("settingsLabel");
    shortcutsLay->addWidget(m_shortcutsSectionLabel);

    setupShortcutRow(shortcutsLay, shortcutsBody, AppShortcuts::PlayPause, &m_shortcutPlayPauseLabel,
                     &m_shortcutPlayPauseBtn, &m_shortcutResetPlayPauseBtn);
    setupShortcutRow(shortcutsLay, shortcutsBody, AppShortcuts::PreviousTrack, &m_shortcutPrevLabel,
                     &m_shortcutPrevBtn, &m_shortcutResetPrevBtn);
    setupShortcutRow(shortcutsLay, shortcutsBody, AppShortcuts::NextTrack, &m_shortcutNextLabel,
                     &m_shortcutNextBtn, &m_shortcutResetNextBtn);
    setupShortcutRow(shortcutsLay, shortcutsBody, AppShortcuts::MicSync, &m_shortcutMicSyncLabel,
                     &m_shortcutMicSyncBtn, &m_shortcutResetMicSyncBtn);
    setupShortcutRow(shortcutsLay, shortcutsBody, AppShortcuts::ToggleDesktopLyrics,
                     &m_shortcutDesktopLyricsLabel, &m_shortcutDesktopLyricsBtn,
                     &m_shortcutResetDesktopLyricsBtn);

    m_shortcutResetAllBtn = new QPushButton(I18n::instance().tr("shortcutResetAll"), shortcutsBody);
    m_shortcutResetAllBtn->setObjectName("settingsLinkBtn");
    m_shortcutResetAllBtn->setCursor(Qt::PointingHandCursor);
    m_shortcutResetAllBtn->setFlat(true);
    connect(m_shortcutResetAllBtn, &QPushButton::clicked, this, [this]() {
        AppShortcuts::instance().resetAllAndSave();
        refreshShortcutEditors();
    });
    shortcutsLay->addWidget(m_shortcutResetAllBtn, 0, Qt::AlignLeft);
    shortcutsLay->addStretch();

    QVBoxLayout *aboutLay = nullptr;
    QWidget *aboutCard = createSettingsCard(container, &aboutLay);
    QWidget *aboutBody = static_cast<GlassWidget *>(aboutCard)->contentWidget();

    // 关于
    m_aboutLabel = new QLabel(I18n::instance().tr("about"), aboutBody);
    m_aboutLabel->setObjectName("settingsLabel");
    aboutLay->addWidget(m_aboutLabel);

    // 版本 & 系统
    m_versionLabel = new QLabel(QString("%1: %2").arg(I18n::instance().version(), QString::fromUtf8(APP_VERSION)), aboutBody);
    m_versionLabel->setObjectName("settingsInfo");
    aboutLay->addWidget(m_versionLabel);

    m_systemLabel = new QLabel(QString("%1: %2").arg(I18n::instance().system()).arg(QSysInfo::prettyProductName()), aboutBody);
    m_systemLabel->setObjectName("settingsInfo");
    aboutLay->addWidget(m_systemLabel);

    auto *linksRow = new QHBoxLayout();
    linksRow->setSpacing(20);

    m_githubBtn = new QPushButton(I18n::instance().tr("githubRepo"), aboutBody);
    m_githubBtn->setObjectName("settingsLinkBtn");
    m_githubBtn->setCursor(Qt::PointingHandCursor);
    m_githubBtn->setFlat(true);
    connect(m_githubBtn, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl(QString::fromUtf8(kGithubUrl)));
    });
    linksRow->addWidget(m_githubBtn);

    m_apiDocsBtn = new QPushButton(I18n::instance().tr("apiDocs"), aboutBody);
    m_apiDocsBtn->setObjectName("settingsLinkBtn");
    m_apiDocsBtn->setCursor(Qt::PointingHandCursor);
    m_apiDocsBtn->setFlat(true);
    connect(m_apiDocsBtn, &QPushButton::clicked, this, []() {
        QDesktopServices::openUrl(QUrl(QString::fromUtf8(kApiDocsUrl)));
    });
    linksRow->addWidget(m_apiDocsBtn);
    linksRow->addStretch();
    aboutLay->addLayout(linksRow);

    // 法律与声明：用户协议 / 隐私政策
    auto *legalRow = new QHBoxLayout();
    legalRow->setSpacing(20);

    m_userAgreementBtn = new QPushButton(I18n::instance().tr(QStringLiteral("userAgreement")), aboutBody);
    m_userAgreementBtn->setObjectName("settingsLinkBtn");
    m_userAgreementBtn->setCursor(Qt::PointingHandCursor);
    m_userAgreementBtn->setFlat(true);
    connect(m_userAgreementBtn, &QPushButton::clicked, this, [this]() {
        LegalDialog::showUserAgreement(this);
    });
    legalRow->addWidget(m_userAgreementBtn);

    m_privacyPolicyBtn = new QPushButton(I18n::instance().tr(QStringLiteral("privacyPolicy")), aboutBody);
    m_privacyPolicyBtn->setObjectName("settingsLinkBtn");
    m_privacyPolicyBtn->setCursor(Qt::PointingHandCursor);
    m_privacyPolicyBtn->setFlat(true);
    connect(m_privacyPolicyBtn, &QPushButton::clicked, this, [this]() {
        LegalDialog::showPrivacyPolicy(this);
    });
    legalRow->addWidget(m_privacyPolicyBtn);
    legalRow->addStretch();
    aboutLay->addLayout(legalRow);

    // 检查更新按钮
    m_checkUpdateBtn = new QPushButton(I18n::instance().tr("checkForUpdates"), aboutBody);
    m_checkUpdateBtn->setObjectName("checkUpdateBtn");
    m_checkUpdateBtn->setFixedHeight(40);
    m_checkUpdateBtn->setCursor(Qt::PointingHandCursor);
    connect(m_checkUpdateBtn, &QPushButton::clicked, this, &SettingsPage::checkForUpdatesRequested);
    aboutLay->addWidget(m_checkUpdateBtn);

    aboutLay->addStretch();

    // MCP（Model Context Protocol）服务端设置
    QVBoxLayout *mcpLay = nullptr;
    QWidget *mcpCard = createSettingsCard(container, &mcpLay);
    QWidget *mcpBody = static_cast<GlassWidget *>(mcpCard)->contentWidget();
    setupMcpSection(mcpLay, mcpBody);

    m_settingsStack->addWidget(generalCard);
    m_settingsStack->addWidget(appearanceCard);
    m_settingsStack->addWidget(shortcutsCard);
    m_settingsStack->addWidget(aboutCard);
    m_settingsStack->addWidget(mcpCard);
    const int savedTab = qBound(0, settings.value(QStringLiteral("settings/pageTab"), 0).toInt(),
                                kSettingsTabCount - 1);
    setActiveSettingsTab(savedTab);
    lay->addStretch();

    scroll->setWidget(container);
    nekoPolishScrollAreaViewport(scroll);

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->addWidget(scroll);
    updateTabBarGeometry();
    applyScrollbarStyle();
    refreshMicSyncRow();
}

QLabel *SettingsPage::createBoundLabel(const QString &key, QWidget *parent,
                                       const char *objectName)
{
    auto *label = new QLabel(I18n::instance().tr(key), parent);
    label->setObjectName(QString::fromLatin1(objectName));
    m_boundLabels.insert(label, key);
    return label;
}

void SettingsPage::setupLyricEffectSection(QVBoxLayout *cardLay, QWidget *cardBody)
{
    auto &fx = LyricEffectSettings::instance();

    m_lyricEffectsSectionLabel =
        createBoundLabel(QStringLiteral("lyricEffectsSection"), cardBody);
    cardLay->addWidget(m_lyricEffectsSectionLabel);

    m_lyricEffectsHintLabel =
        createBoundLabel(QStringLiteral("lyricEffectsHint"), cardBody,
                         "settingsInfo");
    m_lyricEffectsHintLabel->setWordWrap(true);
    cardLay->addWidget(m_lyricEffectsHintLabel);

    const auto addSliderRow =
        [this, cardLay, cardBody](const QString &key, QLabel **labelOut,
                                  QSlider **sliderOut, QLabel **valueOut,
                                  int minimum, int maximum, int value) {
        auto *row = new QWidget(cardBody);
        auto *rowLay = new QVBoxLayout(row);
        rowLay->setContentsMargins(0, 0, 0, 0);
        rowLay->setSpacing(6);
        auto *head = new QHBoxLayout();
        *labelOut = createBoundLabel(key, row);
        head->addWidget(*labelOut, 1);
        *valueOut = new QLabel(row);
        (*valueOut)->setObjectName("settingsInfo");
        (*valueOut)->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        (*valueOut)->setMinimumWidth(68);
        head->addWidget(*valueOut);
        rowLay->addLayout(head);

        *sliderOut = new QSlider(Qt::Horizontal, row);
        (*sliderOut)->setObjectName("settingsSlider");
        (*sliderOut)->setRange(minimum, maximum);
        (*sliderOut)->setValue(value);
        (*sliderOut)->setFixedHeight(22);
        rowLay->addWidget(*sliderOut);
        cardLay->addWidget(row);
    };

    addSliderRow(QStringLiteral("lyricFontScale"), &m_lyricFontScaleLabel,
                 &m_lyricFontScaleSlider, &m_lyricFontScaleValue, 60, 220,
                 qRound(fx.fontScale() * 100.0));
    connect(m_lyricFontScaleSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setFontScale(value / 100.0);
    });

    addSliderRow(QStringLiteral("lyricLineSpacing"), &m_lyricLineSpacingLabel,
                 &m_lyricLineSpacingSlider, &m_lyricLineSpacingValue, 65, 200,
                 qRound(fx.lineSpacing() * 100.0));
    connect(m_lyricLineSpacingSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setLineSpacing(value / 100.0);
    });

    addSliderRow(QStringLiteral("lyricAlignPosition"), &m_lyricAlignLabel,
                 &m_lyricAlignSlider, &m_lyricAlignValue, 15, 85,
                 qRound(fx.alignPosition() * 100.0));
    connect(m_lyricAlignSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setAlignPosition(value / 100.0);
    });

    addSliderRow(QStringLiteral("lyricInactiveScale"),
                 &m_lyricInactiveScaleLabel, &m_lyricInactiveScaleSlider,
                 &m_lyricInactiveScaleValue, 80, 100,
                 qRound(fx.inactiveScale() * 100.0));
    connect(m_lyricInactiveScaleSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setInactiveScale(value / 100.0);
    });

    auto *blurRow = new QHBoxLayout();
    m_lyricDistanceBlurLabel =
        createBoundLabel(QStringLiteral("lyricDistanceBlur"), cardBody);
    blurRow->addWidget(m_lyricDistanceBlurLabel, 1);
    m_lyricDistanceBlurToggle = new ToggleSwitch(cardBody);
    m_lyricDistanceBlurToggle->setChecked(fx.distanceBlur());
    connect(m_lyricDistanceBlurToggle, &QAbstractButton::toggled, this, [this](bool on) {
        LyricEffectSettings::instance().setDistanceBlur(on);
        refreshLyricEffectControls();
    });
    blurRow->addWidget(m_lyricDistanceBlurToggle, 0, Qt::AlignRight);
    cardLay->addLayout(blurRow);

    addSliderRow(QStringLiteral("lyricBlurStrength"),
                 &m_lyricBlurStrengthLabel, &m_lyricBlurStrengthSlider,
                 &m_lyricBlurStrengthValue, 0, 250,
                 qRound(fx.blurStrength() * 100.0));
    connect(m_lyricBlurStrengthSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setBlurStrength(value / 100.0);
    });

    const auto addToggleRow =
        [this, cardLay, cardBody](const QString &key, QLabel **labelOut,
                                  ToggleSwitch **toggleOut, bool checked,
                                  const std::function<void(bool)> &setter) {
        auto *row = new QHBoxLayout();
        *labelOut = createBoundLabel(key, cardBody);
        row->addWidget(*labelOut, 1);
        *toggleOut = new ToggleSwitch(cardBody);
        (*toggleOut)->setChecked(checked);
        connect(*toggleOut, &QAbstractButton::toggled, this,
                [setter](bool on) { setter(on); });
        row->addWidget(*toggleOut, 0, Qt::AlignRight);
        cardLay->addLayout(row);
    };

    addToggleRow(
        QStringLiteral("lyricWordSweep"), &m_lyricWordSweepLabel,
        &m_lyricWordSweepToggle, fx.wordSweep(),
        [](bool on) { LyricEffectSettings::instance().setWordSweep(on); });
    addToggleRow(
        QStringLiteral("lyricWordFloat"), &m_lyricWordFloatLabel,
        &m_lyricWordFloatToggle, fx.wordFloat(),
        [](bool on) { LyricEffectSettings::instance().setWordFloat(on); });
    addToggleRow(
        QStringLiteral("lyricEmphasisGlow"), &m_lyricEmphasisGlowLabel,
        &m_lyricEmphasisGlowToggle, fx.emphasisGlow(),
        [](bool on) { LyricEffectSettings::instance().setEmphasisGlow(on); });

    addSliderRow(QStringLiteral("lyricWordFadeWidth"),
                 &m_lyricWordFadeWidthLabel, &m_lyricWordFadeWidthSlider,
                 &m_lyricWordFadeWidthValue, 10, 100,
                 qRound(fx.wordFadeWidth() * 100.0));
    connect(m_lyricWordFadeWidthSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setWordFadeWidth(value / 100.0);
    });

    addToggleRow(
        QStringLiteral("lyricHidePassedLines"), &m_lyricHidePassedLinesLabel,
        &m_lyricHidePassedLinesToggle, fx.hidePassedLines(),
        [](bool on) { LyricEffectSettings::instance().setHidePassedLines(on); });
    addToggleRow(
        QStringLiteral("lyricBgPostfix"), &m_lyricBgPostfixLabel,
        &m_lyricBgPostfixToggle, fx.alwaysPostpositionBackground(),
        [](bool on) {
            LyricEffectSettings::instance().setAlwaysPostpositionBackground(on);
        });

    addSliderRow(QStringLiteral("lyricSpringStrength"),
                 &m_lyricSpringStrengthLabel, &m_lyricSpringStrengthSlider,
                 &m_lyricSpringStrengthValue, 30, 250,
                 qRound(fx.springStrength() * 100.0));
    connect(m_lyricSpringStrengthSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setSpringStrength(value / 100.0);
    });
    addSliderRow(QStringLiteral("lyricSpringDamping"),
                 &m_lyricSpringDampingLabel, &m_lyricSpringDampingSlider,
                 &m_lyricSpringDampingValue, 30, 250,
                 qRound(fx.springDamping() * 100.0));
    connect(m_lyricSpringDampingSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setSpringDamping(value / 100.0);
    });

    auto *backgroundDivider = new QFrame(cardBody);
    backgroundDivider->setFrameShape(QFrame::HLine);
    backgroundDivider->setObjectName("settingsDivider");
    cardLay->addWidget(backgroundDivider);

    m_amllBackgroundSectionLabel =
        createBoundLabel(QStringLiteral("amllBackgroundSection"), cardBody);
    cardLay->addWidget(m_amllBackgroundSectionLabel);

    auto *backgroundRow = new QHBoxLayout();
    m_amllBackgroundEnabledLabel =
        createBoundLabel(QStringLiteral("amllBackgroundEnabled"), cardBody);
    backgroundRow->addWidget(m_amllBackgroundEnabledLabel, 1);
    m_amllBackgroundToggle = new ToggleSwitch(cardBody);
    m_amllBackgroundToggle->setChecked(fx.backgroundEnabled());
    connect(m_amllBackgroundToggle, &QAbstractButton::toggled, this, [this](bool on) {
        LyricEffectSettings::instance().setBackgroundEnabled(on);
        refreshLyricEffectControls();
    });
    backgroundRow->addWidget(m_amllBackgroundToggle, 0, Qt::AlignRight);
    cardLay->addLayout(backgroundRow);

    m_amllBackgroundHintLabel =
        createBoundLabel(QStringLiteral("amllBackgroundHint"), cardBody,
                         "settingsInfo");
    m_amllBackgroundHintLabel->setWordWrap(true);
    cardLay->addWidget(m_amllBackgroundHintLabel);

    addSliderRow(QStringLiteral("amllFlowSpeed"), &m_amllFlowSpeedLabel,
                 &m_amllFlowSpeedSlider, &m_amllFlowSpeedValue, 0, 250,
                 qRound(fx.backgroundFlowSpeed() * 100.0));
    connect(m_amllFlowSpeedSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setBackgroundFlowSpeed(value / 100.0);
    });
    addSliderRow(QStringLiteral("amllBassReactivity"),
                 &m_amllBassReactivityLabel, &m_amllBassReactivitySlider,
                 &m_amllBassReactivityValue, 0, 250,
                 qRound(fx.backgroundBassReactivity() * 100.0));
    connect(m_amllBassReactivitySlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setBackgroundBassReactivity(value / 100.0);
    });
    addSliderRow(QStringLiteral("amllScrimStrength"),
                 &m_amllScrimStrengthLabel, &m_amllScrimStrengthSlider,
                 &m_amllScrimStrengthValue, 20, 95,
                 qRound(fx.backgroundScrimStrength() * 100.0));
    connect(m_amllScrimStrengthSlider, &QSlider::valueChanged, this, [](int value) {
        LyricEffectSettings::instance().setBackgroundScrimStrength(value / 100.0);
    });

    const auto bindPercentLabel = [this](QSlider *slider, QLabel *label) {
        connect(slider, &QSlider::valueChanged, this, [label](int value) {
            label->setText(QStringLiteral("%1%").arg(value));
        });
    };
    const auto bindScaleLabel = [this](QSlider *slider, QLabel *label) {
        connect(slider, &QSlider::valueChanged, this, [label](int value) {
            label->setText(
                QStringLiteral("×%1").arg(value / 100.0, 0, 'f', 2));
        });
    };
    bindPercentLabel(m_lyricFontScaleSlider, m_lyricFontScaleValue);
    bindPercentLabel(m_lyricLineSpacingSlider, m_lyricLineSpacingValue);
    bindPercentLabel(m_lyricAlignSlider, m_lyricAlignValue);
    bindPercentLabel(m_lyricInactiveScaleSlider, m_lyricInactiveScaleValue);
    bindPercentLabel(m_lyricBlurStrengthSlider, m_lyricBlurStrengthValue);
    bindPercentLabel(m_lyricWordFadeWidthSlider, m_lyricWordFadeWidthValue);
    bindScaleLabel(m_lyricSpringStrengthSlider, m_lyricSpringStrengthValue);
    bindScaleLabel(m_lyricSpringDampingSlider, m_lyricSpringDampingValue);
    bindPercentLabel(m_amllFlowSpeedSlider, m_amllFlowSpeedValue);
    bindPercentLabel(m_amllBassReactivitySlider, m_amllBassReactivityValue);
    bindPercentLabel(m_amllScrimStrengthSlider, m_amllScrimStrengthValue);

    m_lyricEffectsResetBtn =
        new QPushButton(I18n::instance().tr(QStringLiteral("effectsResetDefaults")),
                        cardBody);
    m_lyricEffectsResetBtn->setObjectName("settingsLinkBtn");
    m_lyricEffectsResetBtn->setCursor(Qt::PointingHandCursor);
    m_lyricEffectsResetBtn->setFlat(true);
    connect(m_lyricEffectsResetBtn, &QPushButton::clicked, this, [this]() {
        LyricEffectSettings::instance().resetToDefaults();
        refreshLyricEffectControls();
    });
    cardLay->addWidget(m_lyricEffectsResetBtn, 0, Qt::AlignLeft);

    refreshLyricEffectControls();
}

void SettingsPage::refreshLyricEffectControls()
{
    const auto &fx = LyricEffectSettings::instance();
    const auto setPercent = [](QLabel *label, int value) {
        if (label)
            label->setText(QStringLiteral("%1%").arg(value));
    };
    const auto setScale = [](QLabel *label, int value) {
        if (label)
            label->setText(QStringLiteral("×%1").arg(value / 100.0, 0, 'f', 2));
    };

    const QList<QSlider *> sliders = {
        m_lyricFontScaleSlider, m_lyricLineSpacingSlider,
        m_lyricAlignSlider, m_lyricInactiveScaleSlider,
        m_lyricBlurStrengthSlider, m_lyricWordFadeWidthSlider,
        m_lyricSpringStrengthSlider, m_lyricSpringDampingSlider, m_amllFlowSpeedSlider,
        m_amllBassReactivitySlider, m_amllScrimStrengthSlider,
    };
    for (QSlider *slider : sliders) {
        if (slider)
            slider->blockSignals(true);
    }
    const QList<ToggleSwitch *> toggles = {
        m_lyricDistanceBlurToggle,
        m_lyricWordSweepToggle, m_lyricWordFloatToggle,
        m_lyricEmphasisGlowToggle, m_lyricHidePassedLinesToggle,
        m_lyricBgPostfixToggle, m_amllBackgroundToggle,
    };
    for (ToggleSwitch *toggle : toggles) {
        if (toggle)
            toggle->blockSignals(true);
    }

    if (m_lyricFontScaleSlider)
        m_lyricFontScaleSlider->setValue(qRound(fx.fontScale() * 100.0));
    if (m_lyricLineSpacingSlider)
        m_lyricLineSpacingSlider->setValue(qRound(fx.lineSpacing() * 100.0));
    if (m_lyricAlignSlider)
        m_lyricAlignSlider->setValue(qRound(fx.alignPosition() * 100.0));
    if (m_lyricInactiveScaleSlider)
        m_lyricInactiveScaleSlider->setValue(qRound(fx.inactiveScale() * 100.0));
    if (m_lyricDistanceBlurToggle)
        m_lyricDistanceBlurToggle->setChecked(fx.distanceBlur());
    if (m_lyricBlurStrengthSlider)
        m_lyricBlurStrengthSlider->setValue(qRound(fx.blurStrength() * 100.0));
    if (m_lyricWordSweepToggle)
        m_lyricWordSweepToggle->setChecked(fx.wordSweep());
    if (m_lyricWordFloatToggle)
        m_lyricWordFloatToggle->setChecked(fx.wordFloat());
    if (m_lyricEmphasisGlowToggle)
        m_lyricEmphasisGlowToggle->setChecked(fx.emphasisGlow());
    if (m_lyricWordFadeWidthSlider)
        m_lyricWordFadeWidthSlider->setValue(qRound(fx.wordFadeWidth() * 100.0));
    if (m_lyricHidePassedLinesToggle)
        m_lyricHidePassedLinesToggle->setChecked(fx.hidePassedLines());
    if (m_lyricBgPostfixToggle)
        m_lyricBgPostfixToggle->setChecked(fx.alwaysPostpositionBackground());
    if (m_lyricSpringStrengthSlider)
        m_lyricSpringStrengthSlider->setValue(qRound(fx.springStrength() * 100.0));
    if (m_lyricSpringDampingSlider)
        m_lyricSpringDampingSlider->setValue(qRound(fx.springDamping() * 100.0));
    if (m_amllBackgroundToggle)
        m_amllBackgroundToggle->setChecked(fx.backgroundEnabled());
    if (m_amllFlowSpeedSlider)
        m_amllFlowSpeedSlider->setValue(qRound(fx.backgroundFlowSpeed() * 100.0));
    if (m_amllBassReactivitySlider)
        m_amllBassReactivitySlider->setValue(
            qRound(fx.backgroundBassReactivity() * 100.0));
    if (m_amllScrimStrengthSlider)
        m_amllScrimStrengthSlider->setValue(
            qRound(fx.backgroundScrimStrength() * 100.0));

    for (QSlider *slider : sliders) {
        if (slider)
            slider->blockSignals(false);
    }
    for (ToggleSwitch *toggle : toggles) {
        if (toggle)
            toggle->blockSignals(false);
    }

    setPercent(m_lyricFontScaleValue, m_lyricFontScaleSlider->value());
    setPercent(m_lyricLineSpacingValue, m_lyricLineSpacingSlider->value());
    setPercent(m_lyricAlignValue, m_lyricAlignSlider->value());
    setPercent(m_lyricInactiveScaleValue, m_lyricInactiveScaleSlider->value());
    setPercent(m_lyricBlurStrengthValue, m_lyricBlurStrengthSlider->value());
    setPercent(m_lyricWordFadeWidthValue, m_lyricWordFadeWidthSlider->value());
    setScale(m_lyricSpringStrengthValue, m_lyricSpringStrengthSlider->value());
    setScale(m_lyricSpringDampingValue, m_lyricSpringDampingSlider->value());
    setPercent(m_amllFlowSpeedValue, m_amllFlowSpeedSlider->value());
    setPercent(m_amllBassReactivityValue, m_amllBassReactivitySlider->value());
    setPercent(m_amllScrimStrengthValue, m_amllScrimStrengthSlider->value());

    if (m_lyricBlurStrengthSlider)
        m_lyricBlurStrengthSlider->setEnabled(fx.distanceBlur());

    const bool backgroundOn = fx.backgroundEnabled();
    if (m_amllFlowSpeedSlider)
        m_amllFlowSpeedSlider->setEnabled(backgroundOn);
    if (m_amllBassReactivitySlider)
        m_amllBassReactivitySlider->setEnabled(backgroundOn);
    if (m_amllScrimStrengthSlider)
        m_amllScrimStrengthSlider->setEnabled(backgroundOn);
}

void SettingsPage::setupPersonalizationSection(QVBoxLayout *cardLay, QWidget *cardBody)
{
    m_personalizeSectionLabel = new QLabel(I18n::instance().tr("personalization"), cardBody);
    m_personalizeSectionLabel->setObjectName("settingsLabel");
    cardLay->addWidget(m_personalizeSectionLabel);

    auto *kindRow = new QHBoxLayout();
    m_backdropKindLabel = new QLabel(I18n::instance().tr("shellBackdrop"), cardBody);
    m_backdropKindLabel->setObjectName("settingsLabel");
    kindRow->addWidget(m_backdropKindLabel);
    kindRow->addStretch();

    m_backdropKindCombo = new QComboBox(cardBody);
    LiquidGlass::installComboBox(m_backdropKindCombo);
    m_backdropKindCombo->setObjectName("settingsCombo");
    m_backdropKindCombo->addItem(I18n::instance().tr("shellBackdropDefaultImage"),
        static_cast<int>(ShellBackdropSettings::Kind::DefaultImage));
    m_backdropKindCombo->addItem(I18n::instance().tr("shellBackdropCustomImage"),
        static_cast<int>(ShellBackdropSettings::Kind::CustomImage));
    m_backdropKindCombo->addItem(I18n::instance().tr("shellBackdropSolidColor"),
        static_cast<int>(ShellBackdropSettings::Kind::SolidColor));

    auto &backdrop = ShellBackdropSettings::instance();
    for (int i = 0; i < m_backdropKindCombo->count(); ++i) {
        if (m_backdropKindCombo->itemData(i).toInt() == static_cast<int>(backdrop.kind())) {
            m_backdropKindCombo->setCurrentIndex(i);
            break;
        }
    }

    connect(m_backdropKindCombo, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        const auto kind = static_cast<ShellBackdropSettings::Kind>(
            m_backdropKindCombo->itemData(index).toInt());
        ShellBackdropSettings::instance().setKind(kind);
        updateBackdropOptionRows();
    });
    kindRow->addWidget(m_backdropKindCombo);
    cardLay->addLayout(kindRow);

    m_backdropImageRow = new QWidget(cardBody);
    auto *imageLay = new QHBoxLayout(m_backdropImageRow);
    imageLay->setContentsMargins(0, 0, 0, 0);
    imageLay->setSpacing(12);

    m_backdropPickImageBtn = new QPushButton(I18n::instance().tr("shellBackdropPickImage"), m_backdropImageRow);
    m_backdropPickImageBtn->setObjectName("settingsLinkBtn");
    m_backdropPickImageBtn->setCursor(Qt::PointingHandCursor);
    m_backdropPickImageBtn->setFlat(true);
    connect(m_backdropPickImageBtn, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(
            window(), I18n::instance().tr("shellBackdropPickImage"), QString(),
            tr("Images (*.png *.jpg *.jpeg *.bmp *.webp)"));
        if (path.isEmpty())
            return;
        QPixmap probe;
        if (!probe.load(path)) {
            Toast::show(window(), I18n::instance().tr("shellBackdropImageInvalid"), Toast::Error);
            return;
        }
        auto &bd = ShellBackdropSettings::instance();
        bd.setCustomImagePath(path);
        bd.setKind(ShellBackdropSettings::Kind::CustomImage);
        for (int i = 0; i < m_backdropKindCombo->count(); ++i) {
            if (m_backdropKindCombo->itemData(i).toInt()
                == static_cast<int>(ShellBackdropSettings::Kind::CustomImage)) {
                m_backdropKindCombo->setCurrentIndex(i);
                break;
            }
        }
        refreshBackdropPathLabel();
        updateBackdropOptionRows();
    });
    imageLay->addWidget(m_backdropPickImageBtn);

    m_backdropResetImageBtn = new QPushButton(I18n::instance().tr("shellBackdropResetImage"), m_backdropImageRow);
    m_backdropResetImageBtn->setObjectName("settingsLinkBtn");
    m_backdropResetImageBtn->setCursor(Qt::PointingHandCursor);
    m_backdropResetImageBtn->setFlat(true);
    connect(m_backdropResetImageBtn, &QPushButton::clicked, this, [this]() {
        ShellBackdropSettings::instance().resetToDefaultImage();
        for (int i = 0; i < m_backdropKindCombo->count(); ++i) {
            if (m_backdropKindCombo->itemData(i).toInt()
                == static_cast<int>(ShellBackdropSettings::Kind::DefaultImage)) {
                m_backdropKindCombo->setCurrentIndex(i);
                break;
            }
        }
        refreshBackdropPathLabel();
        updateBackdropOptionRows();
    });
    imageLay->addWidget(m_backdropResetImageBtn);
    imageLay->addStretch();
    cardLay->addWidget(m_backdropImageRow);

    m_backdropPathLabel = new QLabel(cardBody);
    m_backdropPathLabel->setObjectName("settingsInfo");
    m_backdropPathLabel->setWordWrap(true);
    cardLay->addWidget(m_backdropPathLabel);

    m_backdropSolidRow = new QWidget(cardBody);
    auto *solidLay = new QHBoxLayout(m_backdropSolidRow);
    solidLay->setContentsMargins(0, 0, 0, 0);
    solidLay->setSpacing(12);

    m_backdropPickColorBtn = new QPushButton(I18n::instance().tr("shellBackdropPickColor"), m_backdropSolidRow);
    m_backdropPickColorBtn->setObjectName("settingsLinkBtn");
    m_backdropPickColorBtn->setCursor(Qt::PointingHandCursor);
    m_backdropPickColorBtn->setFlat(true);
    connect(m_backdropPickColorBtn, &QPushButton::clicked, this, [this]() {
        const QColor picked = QColorDialog::getColor(
            ShellBackdropSettings::instance().solidColor(), window(),
            I18n::instance().tr("shellBackdropPickColor"));
        if (!picked.isValid())
            return;
        ShellBackdropSettings::instance().setSolidColor(picked);
        refreshBackdropColorSwatch();
    });
    solidLay->addWidget(m_backdropPickColorBtn);

    m_backdropColorSwatch = new QLabel(m_backdropSolidRow);
    m_backdropColorSwatch->setFixedSize(28, 28);
    m_backdropColorSwatch->setObjectName("settingsColorSwatch");
    solidLay->addWidget(m_backdropColorSwatch);
    solidLay->addStretch();
    cardLay->addWidget(m_backdropSolidRow);

    refreshBackdropPathLabel();
    refreshBackdropColorSwatch();
    updateBackdropOptionRows();
}

void SettingsPage::updateBackdropOptionRows()
{
    const auto kind = ShellBackdropSettings::instance().kind();
    const bool imageMode = kind != ShellBackdropSettings::Kind::SolidColor;
    if (m_backdropImageRow)
        m_backdropImageRow->setVisible(imageMode);
    if (m_backdropPathLabel)
        m_backdropPathLabel->setVisible(imageMode);
    if (m_backdropSolidRow)
        m_backdropSolidRow->setVisible(!imageMode);
    if (m_backdropResetImageBtn)
        m_backdropResetImageBtn->setEnabled(kind == ShellBackdropSettings::Kind::CustomImage);
}

void SettingsPage::refreshBackdropPathLabel()
{
    if (!m_backdropPathLabel)
        return;
    auto &backdrop = ShellBackdropSettings::instance();
    if (backdrop.kind() == ShellBackdropSettings::Kind::DefaultImage) {
        m_backdropPathLabel->setText(I18n::instance().tr("shellBackdropUsingDefault"));
        return;
    }
    if (backdrop.customImagePath().isEmpty()) {
        m_backdropPathLabel->setText(I18n::instance().tr("shellBackdropNoCustomImage"));
        return;
    }
    m_backdropPathLabel->setText(
        QStringLiteral("%1: %2").arg(I18n::instance().tr("shellBackdropCurrentFile"),
                                       backdrop.customImagePath()));
}

void SettingsPage::refreshBackdropColorSwatch()
{
    if (!m_backdropColorSwatch)
        return;
    const QColor c = ShellBackdropSettings::instance().solidColor();
    m_backdropColorSwatch->setStyleSheet(
        QStringLiteral("#settingsColorSwatch { background: %1; border: 1px solid rgba(255,255,255,0.2);"
                       " border-radius: 6px; }")
            .arg(c.name(QColor::HexRgb)));
}

void SettingsPage::setupShortcutRow(QVBoxLayout *parentLayout, QWidget *cardBody, AppShortcuts::Action action,
                                    QLabel **labelOut, ShortcutCaptureButton **captureOut,
                                    QPushButton **resetOut)
{
    QString labelKey;
    switch (action) {
    case AppShortcuts::PlayPause:
        labelKey = QStringLiteral("shortcutPlayPause");
        break;
    case AppShortcuts::NextTrack:
        labelKey = QStringLiteral("shortcutNextTrack");
        break;
    case AppShortcuts::PreviousTrack:
        labelKey = QStringLiteral("shortcutPreviousTrack");
        break;
    case AppShortcuts::MicSync:
        labelKey = QStringLiteral("shortcutMicSync");
        break;
    case AppShortcuts::ToggleDesktopLyrics:
        labelKey = QStringLiteral("shortcutToggleDesktopLyrics");
        break;
    default:
        break;
    }

    auto *row = new QHBoxLayout();
    *labelOut = new QLabel(I18n::instance().tr(labelKey), cardBody);
    (*labelOut)->setObjectName("settingsLabel");
    row->addWidget(*labelOut);
    row->addStretch();

    *captureOut = new ShortcutCaptureButton(cardBody);
    (*captureOut)->setKeySequence(AppShortcuts::instance().sequence(action));
    connect(*captureOut, &ShortcutCaptureButton::keySequenceChanged, this,
            [this, action, captureOut](const QKeySequence &seq) {
                applyShortcutChange(action, seq, *captureOut);
            });
    row->addWidget(*captureOut);

    *resetOut = new QPushButton(I18n::instance().tr("shortcutResetDefault"), cardBody);
    (*resetOut)->setObjectName("settingsLinkBtn");
    (*resetOut)->setCursor(Qt::PointingHandCursor);
    (*resetOut)->setFlat(true);
    connect(*resetOut, &QPushButton::clicked, this, [this, action, captureOut]() {
        const QKeySequence seq = AppShortcuts::defaultSequence(action);
        (*captureOut)->setKeySequence(seq);
        applyShortcutChange(action, seq, *captureOut);
    });
    row->addWidget(*resetOut);
    parentLayout->addLayout(row);
}

void SettingsPage::applyShortcutChange(AppShortcuts::Action action, const QKeySequence &seq,
                                       ShortcutCaptureButton *editor)
{
    if (!seq.isEmpty()) {
        for (int i = 0; i < AppShortcuts::ActionCount; ++i) {
            const auto other = static_cast<AppShortcuts::Action>(i);
            if (other == action)
                continue;
            if (AppShortcuts::instance().sequence(other) == seq) {
                editor->setKeySequence(AppShortcuts::instance().sequence(action));
                Toast::show(window(), I18n::instance().tr("shortcutConflict").arg(seq.toString(QKeySequence::NativeText)),
                            Toast::Error);
                return;
            }
        }
    }
    AppShortcuts::instance().setSequence(action, seq);
}

void SettingsPage::refreshMicSyncRow()
{
    if (m_micSyncSectionLabel)
        m_micSyncSectionLabel->setText(I18n::instance().tr("micSyncSection"));
    if (m_micSyncEnableLabel)
        m_micSyncEnableLabel->setText(I18n::instance().tr("micSyncEnable"));
    if (!m_micSyncToggle)
        return;

    // Windows can install the bundled VB-CABLE helper on first use, so the
    // toggle must remain clickable even before the virtual device exists.
    m_micSyncToggle->setEnabled(true);
    m_micSyncToggle->setChecked(MicSyncController::instance().isEnabled());
    if (m_micSyncInstallBtn)
        m_micSyncInstallBtn->setVisible(!MicSyncController::isSupported());

    if (m_micSyncHintLabel) {
        const QString seq = AppShortcuts::instance()
                                .sequence(AppShortcuts::MicSync)
                                .toString(QKeySequence::NativeText);
        m_micSyncHintLabel->setText(
            I18n::instance().tr(MicSyncController::hintKey())
                .arg(MicSyncController::deviceName(), seq));
    }
}

void SettingsPage::refreshShortcutEditors()
{
    if (m_shortcutPlayPauseBtn)
        m_shortcutPlayPauseBtn->setKeySequence(AppShortcuts::instance().sequence(AppShortcuts::PlayPause));
    if (m_shortcutPrevBtn)
        m_shortcutPrevBtn->setKeySequence(AppShortcuts::instance().sequence(AppShortcuts::PreviousTrack));
    if (m_shortcutNextBtn)
        m_shortcutNextBtn->setKeySequence(AppShortcuts::instance().sequence(AppShortcuts::NextTrack));
    if (m_shortcutMicSyncBtn)
        m_shortcutMicSyncBtn->setKeySequence(AppShortcuts::instance().sequence(AppShortcuts::MicSync));
    if (m_shortcutDesktopLyricsBtn)
        m_shortcutDesktopLyricsBtn->setKeySequence(
            AppShortcuts::instance().sequence(AppShortcuts::ToggleDesktopLyrics));
}

void SettingsPage::retranslate()
{
    if (m_titleLabel)
        m_titleLabel->setText(I18n::instance().settingsTitle());
    if (m_descLabel)
        m_descLabel->setText(I18n::instance().tr(QStringLiteral("settingsDesc")));
    if (m_generalTabBtn)
        m_generalTabBtn->setText(I18n::instance().tr(QStringLiteral("settingsTabGeneral")));
    if (m_appearanceTabBtn)
        m_appearanceTabBtn->setText(I18n::instance().tr(QStringLiteral("settingsTabAppearance")));
    if (m_shortcutsTabBtn)
        m_shortcutsTabBtn->setText(I18n::instance().tr(QStringLiteral("settingsTabShortcuts")));
    if (m_aboutTabBtn)
        m_aboutTabBtn->setText(I18n::instance().tr(QStringLiteral("settingsTabAbout")));
    if (m_mcpTabBtn)
        m_mcpTabBtn->setText(I18n::instance().tr(QStringLiteral("settingsTabMcp")));
    if (m_mcpTitleLabel)
        m_mcpTitleLabel->setText(I18n::instance().tr(QStringLiteral("mcpSectionTitle")));
    if (m_mcpEnableLabel)
        m_mcpEnableLabel->setText(I18n::instance().tr(QStringLiteral("mcpEnable")));
    if (m_mcpPortLabel)
        m_mcpPortLabel->setText(I18n::instance().tr(QStringLiteral("mcpPort")));
    if (m_mcpTokenLabel)
        m_mcpTokenLabel->setText(I18n::instance().tr(QStringLiteral("mcpToken")));
    if (m_mcpGenerateBtn)
        m_mcpGenerateBtn->setText(I18n::instance().tr(QStringLiteral("mcpGenerate")));
    if (m_mcpRemoteCheck)
        m_mcpRemoteCheck->setText(I18n::instance().tr(QStringLiteral("mcpAllowRemote")));
    if (m_mcpApplyBtn)
        m_mcpApplyBtn->setText(I18n::instance().tr(QStringLiteral("mcpApply")));
    if (m_mcpCopyBtn)
        m_mcpCopyBtn->setText(I18n::instance().tr(QStringLiteral("mcpCopyConfig")));
    if (m_mcpHintLabel)
        m_mcpHintLabel->setText(I18n::instance().tr(QStringLiteral("mcpHint")));
    refreshMcpStatus();
    if (m_accountSectionLabel)
        m_accountSectionLabel->setText(I18n::instance().tr(QStringLiteral("account")));
    if (m_accountNicknameCaption)
        m_accountNicknameCaption->setText(I18n::instance().tr(QStringLiteral("nickname")));
    if (m_accountEmailCaption)
        m_accountEmailCaption->setText(I18n::instance().tr(QStringLiteral("email")));
    if (m_accountVipCaption)
        m_accountVipCaption->setText(I18n::instance().tr(QStringLiteral("vipStatusLabel")));
    if (m_accountCreatedCaption)
        m_accountCreatedCaption->setText(I18n::instance().tr(QStringLiteral("registerTime")));
    updateAccountCaptionWidth();
    if (m_accountEditBtn)
        m_accountEditBtn->setText(I18n::instance().tr(QStringLiteral("nekoAuthAccountCenter")));
    if (m_accountGuestHint)
        m_accountGuestHint->setText(I18n::instance().tr(QStringLiteral("loginRequired")));
    if (m_accountLoginBtn)
        m_accountLoginBtn->setText(I18n::instance().tr(QStringLiteral("goToLogin")));
    refreshAccountSection();
    m_langLabel->setText(I18n::instance().languageLabel());
    if (m_sysNotifyLabel)
        m_sysNotifyLabel->setText(I18n::instance().tr(QStringLiteral("systemNotifyEnable")));
    if (m_sysNotifyHintLabel)
        m_sysNotifyHintLabel->setText(I18n::instance().tr(QStringLiteral("systemNotifyHint")));
    if (m_musicSourceVerifyBtn)
        m_musicSourceVerifyBtn->setText(I18n::instance().tr(QStringLiteral("musicSourceVerify")));
    if (m_musicSourceResetBtn)
        m_musicSourceResetBtn->setText(I18n::instance().tr(QStringLiteral("musicSourceReset")));
    if (m_musicSourceStatusLabel && !m_musicSourceVerificationBusy) {
        m_musicSourceStatusLabel->setText(
            Theme::apiBase() == QString::fromLatin1(Theme::kDefaultApiBase)
                ? I18n::instance().tr(QStringLiteral("musicSourceDefault"))
                : I18n::instance().tr(QStringLiteral("musicSourceCurrent")).arg(Theme::apiBase()));
    }
    m_langCombo->setItemText(0, I18n::instance().languageChinese());
    m_langCombo->setItemText(1, I18n::instance().languageNya());
    m_langCombo->setItemText(2, I18n::instance().languageEnglish());
    if (m_themeLabel)
        m_themeLabel->setText(I18n::instance().tr("theme"));
    if (m_themeCombo) {
        m_themeCombo->setItemText(0, I18n::instance().tr("themeSystem"));
        m_themeCombo->setItemText(1, I18n::instance().tr("themeDark"));
        m_themeCombo->setItemText(2, I18n::instance().tr("themeLight"));
    }
    for (auto it = m_boundLabels.cbegin(); it != m_boundLabels.cend(); ++it) {
        if (it.key())
            it.key()->setText(I18n::instance().tr(it.value()));
    }
    if (m_liquidGlassToggle)
        m_liquidGlassToggle->setAccessibleName(I18n::instance().tr(QStringLiteral("liquidGlass")));
    if (m_lyricEffectsResetBtn) {
        m_lyricEffectsResetBtn->setText(
            I18n::instance().tr(QStringLiteral("effectsResetDefaults")));
    }
    refreshLyricEffectControls();
    if (m_personalizeSectionLabel)
        m_personalizeSectionLabel->setText(I18n::instance().tr("personalization"));
    if (m_backdropKindLabel)
        m_backdropKindLabel->setText(I18n::instance().tr("shellBackdrop"));
    if (m_backdropKindCombo) {
        m_backdropKindCombo->setItemText(0, I18n::instance().tr("shellBackdropDefaultImage"));
        m_backdropKindCombo->setItemText(1, I18n::instance().tr("shellBackdropCustomImage"));
        m_backdropKindCombo->setItemText(2, I18n::instance().tr("shellBackdropSolidColor"));
    }
    if (m_backdropPickImageBtn)
        m_backdropPickImageBtn->setText(I18n::instance().tr("shellBackdropPickImage"));
    if (m_backdropResetImageBtn)
        m_backdropResetImageBtn->setText(I18n::instance().tr("shellBackdropResetImage"));
    if (m_backdropPickColorBtn)
        m_backdropPickColorBtn->setText(I18n::instance().tr("shellBackdropPickColor"));
    refreshBackdropPathLabel();
    refreshBackdropColorSwatch();
    if (m_aboutLabel)
        m_aboutLabel->setText(I18n::instance().tr("about"));
    m_versionLabel->setText(QString("%1: %2").arg(I18n::instance().version(), QString::fromUtf8(APP_VERSION)));
    m_systemLabel->setText(QString("%1: %2").arg(I18n::instance().system()).arg(QSysInfo::prettyProductName()));
    if (m_githubBtn)
        m_githubBtn->setText(I18n::instance().tr("githubRepo"));
    if (m_apiDocsBtn)
        m_apiDocsBtn->setText(I18n::instance().tr("apiDocs"));
    if (m_userAgreementBtn)
        m_userAgreementBtn->setText(I18n::instance().tr(QStringLiteral("userAgreement")));
    if (m_privacyPolicyBtn)
        m_privacyPolicyBtn->setText(I18n::instance().tr(QStringLiteral("privacyPolicy")));
    if (m_checkUpdateBtn)
        m_checkUpdateBtn->setText(I18n::instance().tr("checkForUpdates"));
    if (m_shortcutsSectionLabel)
        m_shortcutsSectionLabel->setText(I18n::instance().tr("shortcuts"));
    if (m_shortcutPlayPauseLabel)
        m_shortcutPlayPauseLabel->setText(I18n::instance().tr("shortcutPlayPause"));
    if (m_shortcutPrevLabel)
        m_shortcutPrevLabel->setText(I18n::instance().tr("shortcutPreviousTrack"));
    if (m_shortcutNextLabel)
        m_shortcutNextLabel->setText(I18n::instance().tr("shortcutNextTrack"));
    if (m_shortcutMicSyncLabel)
        m_shortcutMicSyncLabel->setText(I18n::instance().tr("shortcutMicSync"));
    if (m_shortcutDesktopLyricsLabel)
        m_shortcutDesktopLyricsLabel->setText(I18n::instance().tr("shortcutToggleDesktopLyrics"));
    if (m_shortcutResetAllBtn)
        m_shortcutResetAllBtn->setText(I18n::instance().tr("shortcutResetAll"));
    if (m_shortcutResetPlayPauseBtn)
        m_shortcutResetPlayPauseBtn->setText(I18n::instance().tr("shortcutResetDefault"));
    if (m_shortcutResetPrevBtn)
        m_shortcutResetPrevBtn->setText(I18n::instance().tr("shortcutResetDefault"));
    if (m_shortcutResetNextBtn)
        m_shortcutResetNextBtn->setText(I18n::instance().tr("shortcutResetDefault"));
    if (m_shortcutResetMicSyncBtn)
        m_shortcutResetMicSyncBtn->setText(I18n::instance().tr("shortcutResetDefault"));
    if (m_shortcutResetDesktopLyricsBtn)
        m_shortcutResetDesktopLyricsBtn->setText(I18n::instance().tr("shortcutResetDefault"));
    refreshMicSyncRow();
    refreshShortcutEditors();
}

void SettingsPage::paintEvent(QPaintEvent *) {}

void SettingsPage::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    updateTabBarGeometry();
}

// ─── 账号信息（内嵌于「通用」页）────────────────────────────

void SettingsPage::updateAccountCaptionWidth()
{
    const QLabel *captions[] = {m_accountNicknameCaption, m_accountEmailCaption,
                                m_accountVipCaption, m_accountCreatedCaption};
    int maxWidth = 0;
    for (const QLabel *caption : captions) {
        if (!caption || caption->text().isEmpty())
            continue;
        maxWidth = qMax(maxWidth, caption->fontMetrics().horizontalAdvance(caption->text()));
    }
    if (maxWidth <= 0)
        return;

    // 统一标题列宽度并留出与数值列之间的间距，随语言/字体自适应。
    const int width = maxWidth + 12;
    for (QLabel *caption : {m_accountNicknameCaption, m_accountEmailCaption,
                            m_accountVipCaption, m_accountCreatedCaption}) {
        if (caption)
            caption->setFixedWidth(width);
    }
}

void SettingsPage::applyScrollbarStyle()
{
    // 与歌单列表 / 播放队列 / 评论抽屉保持一致的滚动条样式。
    // 单独设置在设置页的滚动区上，避免依赖全局 QSS 被上级或子容器覆盖。
    const bool dark = Theme::ThemeManager::instance().isDarkMode();
    const QString sheet = QStringLiteral(
        "QScrollArea { background: transparent; border: none; }"
        "QScrollBar:vertical { width: 6px; background: transparent; margin: 2px 0; }"
        "QScrollBar::handle:vertical { background: rgba(22, 119, 184,%1); border-radius: 3px; min-height: 40px; }"
        "QScrollBar::handle:vertical:hover { background: rgba(22, 119, 184,%2); }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; border: none; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"
        "QScrollBar:horizontal { height: 6px; background: transparent; margin: 0 2px; }"
        "QScrollBar::handle:horizontal { background: rgba(22, 119, 184,%1); border-radius: 3px; min-width: 40px; }"
        "QScrollBar::handle:horizontal:hover { background: rgba(22, 119, 184,%2); }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0; border: none; }"
        "QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal { background: transparent; }")
                              .arg(dark ? 70 : 82)
                              .arg(dark ? 108 : 125);
    if (m_scrollArea)
        m_scrollArea->setStyleSheet(sheet);
    if (m_tabScroller)
        m_tabScroller->setStyleSheet(sheet);
}

void SettingsPage::refreshAccountSection()
{
    const bool loggedIn = UserManager::instance().isLoggedIn();

    if (m_accountContent)
        m_accountContent->setVisible(loggedIn);
    if (m_accountGuestWrap)
        m_accountGuestWrap->setVisible(!loggedIn);

    if (!loggedIn) {
        setAccountAvatar(QPixmap(QStringLiteral(":/icons/app.png")));
        return;
    }

    const QVariantMap info = UserManager::instance().userInfo();
    if (m_accountNicknameValue)
        m_accountNicknameValue->setText(info.value(QStringLiteral("nickname")).toString());
    if (m_accountEmailValue)
        m_accountEmailValue->setText(info.value(QStringLiteral("email")).toString());
    if (m_accountCreatedValue)
        m_accountCreatedValue->setText(
            formatAccountDate(info.value(QStringLiteral("createdAt")).toString()));

    if (m_accountVipValue) {
        if (UserManager::instance().isVip()) {
            QString text = I18n::instance().tr(QStringLiteral("vipStatusActive"));
            const QString expires = UserManager::instance().vipExpiresAt();
            if (!expires.isEmpty()) {
                text += QStringLiteral(" · ")
                        + I18n::instance().tr(QStringLiteral("vipStatusExpires"))
                              .arg(formatAccountDate(expires));
            }
            m_accountVipValue->setText(text);
        } else {
            m_accountVipValue->setText(I18n::instance().tr(QStringLiteral("vipStatusInactive")));
        }
    }

    loadAccountAvatar(info.value(QStringLiteral("id")).toInt());
}

void SettingsPage::openNekoAuthAccountCenter()
{
    if (!m_apiClient)
        return;
    m_apiClient->fetchPortalUrl(QStringLiteral("account"),
                                [this](bool ok, const QString &message, const QString &url) {
        if (!ok || url.isEmpty()) {
            Toast::show(window(),
                        message.isEmpty() ? I18n::instance().tr(QStringLiteral("nekoAuthSsoFailed"))
                                          : message,
                        Toast::Error);
            return;
        }
        if (!QDesktopServices::openUrl(QUrl(url))) {
            Toast::show(window(), I18n::instance().tr(QStringLiteral("nekoAuthSsoFailed")),
                        Toast::Error);
            return;
        }
        Toast::show(window(), I18n::instance().tr(QStringLiteral("nekoAuthAccountOpened")),
                    Toast::Success);
    });
}

void SettingsPage::loadAccountAvatar(int userId)
{
    if (userId <= 0) {
        setAccountAvatar(QPixmap(QStringLiteral(":/icons/app.png")));
        return;
    }

    if (m_avatarReply) {
        m_avatarReply->disconnect();
        m_avatarReply->abort();
        m_avatarReply->deleteLater();
        m_avatarReply = nullptr;
    }

    const QUrl url(QString::fromUtf8("%1/api/user/avatar/%2").arg(Theme::kApiBase).arg(userId));
    QNetworkRequest req(url);
    req.setTransferTimeout(5000);
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::PreferNetwork);
    QNetworkReply *reply = m_nam->get(req);
    m_avatarReply = reply;

    connect(reply, &QNetworkReply::finished, this, [this, reply]() {
        if (m_avatarReply == reply)
            m_avatarReply = nullptr;
        reply->deleteLater();

        if (reply->error() != QNetworkReply::NoError) {
            setAccountAvatar(QPixmap(QStringLiteral(":/icons/app.png")));
            return;
        }
        QPixmap pm;
        if (!pm.loadFromData(reply->readAll()) || pm.isNull()) {
            setAccountAvatar(QPixmap(QStringLiteral(":/icons/app.png")));
            return;
        }
        setAccountAvatar(pm);
    });
}

void SettingsPage::setAccountAvatar(const QPixmap &pixmap)
{
    if (!m_accountAvatar)
        return;

    constexpr int size = 72;
    const QPixmap scaled =
        pixmap.scaled(size, size, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);

    QPixmap rounded(size, size);
    rounded.fill(Qt::transparent);
    QPainter painter(&rounded);
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath clip;
    clip.addEllipse(0, 0, size, size);
    painter.setClipPath(clip);
    painter.drawPixmap(0, 0, scaled);
    painter.end();

    m_accountAvatar->setPixmap(rounded);
}

// ──────────────────────────── 音乐连接源 ────────────────────────────

void SettingsPage::setMusicSourceBusy(bool busy)
{
    m_musicSourceVerificationBusy = busy;
    if (m_musicSourceEdit)
        m_musicSourceEdit->setEnabled(!busy);
    if (m_musicSourceVerifyBtn) {
        m_musicSourceVerifyBtn->setEnabled(!busy);
        m_musicSourceVerifyBtn->setText(
            I18n::instance().tr(QString::fromLatin1(
                busy ? "musicSourceVerifying" : "musicSourceVerify")));
    }
    if (m_musicSourceResetBtn) {
        m_musicSourceResetBtn->setEnabled(
            !busy && Theme::apiBase() != QString::fromLatin1(Theme::kDefaultApiBase));
    }
}

void SettingsPage::failMusicSourceVerification()
{
    const bool complianceCheck = m_musicSourceComplianceCheck;
    m_musicSourceComplianceCheck = false;
    setMusicSourceBusy(false);
    if (complianceCheck) {
        const QString failedBase = Theme::apiBase();
        if (failedBase != QString::fromLatin1(Theme::kDefaultApiBase))
            applyMusicSource(QString::fromLatin1(Theme::kDefaultApiBase), false);
        Toast::show(window(), I18n::instance().tr(QStringLiteral("musicSourceComplianceFailed")),
                    Toast::Error, 6000);
        return;
    }
    if (m_musicSourceStatusLabel) {
        m_musicSourceStatusLabel->setText(
            I18n::instance().tr(QStringLiteral("musicSourceFailed")));
    }
}

void SettingsPage::verifyMusicSource(bool complianceCheck)
{
    if (m_musicSourceVerificationBusy || !m_musicSourceEdit)
        return;

    m_musicSourceComplianceCheck = complianceCheck;
    const QString baseUrl = normalizeMusicSourceBase(
        complianceCheck ? Theme::apiBase() : m_musicSourceEdit->text());
    if (baseUrl.isEmpty()) {
        m_musicSourceComplianceCheck = false;
        if (m_musicSourceStatusLabel) {
            m_musicSourceStatusLabel->setText(
                I18n::instance().tr(QStringLiteral("musicSourceInvalid")));
        }
        return;
    }

    setMusicSourceBusy(true);
    if (m_musicSourceStatusLabel) {
        m_musicSourceStatusLabel->setText(
            I18n::instance().tr(QStringLiteral("musicSourceVerifying")));
    }

    QNetworkRequest manifestRequest(QUrl(baseUrl + QStringLiteral("/api/music/source")));
    manifestRequest.setRawHeader("Accept", "application/json");
    manifestRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                QNetworkRequest::NoLessSafeRedirectPolicy);
    auto *manifestReply = m_nam->get(manifestRequest);
    m_musicSourceManifestReply = manifestReply;
    QTimer::singleShot(10000, manifestReply, &QNetworkReply::abort);
    connect(manifestReply, &QNetworkReply::finished, this, [this, manifestReply, baseUrl]() {
        if (m_musicSourceManifestReply == manifestReply)
            m_musicSourceManifestReply = nullptr;
        manifestReply->deleteLater();
        if (m_musicSourceVerificationBusy == false)
            return;
        if (manifestReply->error() != QNetworkReply::NoError) {
            failMusicSourceVerification();
            return;
        }
        const int status =
            manifestReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status < 200 || status >= 400) {
            failMusicSourceVerification();
            return;
        }

        QString sourceUrl;
        if (!readMusicSourceManifest(manifestReply->readAll(), &sourceUrl)) {
            failMusicSourceVerification();
            return;
        }

        verifyMusicSourceGithub(baseUrl, sourceUrl);
    });
}

void SettingsPage::verifyMusicSourceGithub(const QString &baseUrl, const QString &sourceUrl)
{
    const QUrl repoUrl(sourceUrl);
    QString path = repoUrl.path();
    while (path.startsWith(QLatin1Char('/')))
        path.remove(0, 1);
    while (path.endsWith(QLatin1Char('/')))
        path.chop(1);
    const QStringList segments = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (segments.size() != 2) {
        failMusicSourceVerification();
        return;
    }

    QNetworkRequest sourceRequest(
        QUrl(QStringLiteral("https://api.github.com/repos/%1/%2").arg(segments[0], segments[1])));
    sourceRequest.setRawHeader("Accept", "application/vnd.github+json");
    sourceRequest.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    sourceRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                               QNetworkRequest::NoLessSafeRedirectPolicy);
    auto *sourceReply = m_nam->get(sourceRequest);
    m_musicSourceRepositoryReply = sourceReply;
    QTimer::singleShot(10000, sourceReply, &QNetworkReply::abort);
    connect(sourceReply, &QNetworkReply::finished, this, [this, sourceReply, baseUrl, segments]() {
        if (m_musicSourceRepositoryReply == sourceReply)
            m_musicSourceRepositoryReply = nullptr;
        sourceReply->deleteLater();
        if (!m_musicSourceVerificationBusy)
            return;
        const int sourceStatus =
            sourceReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (sourceReply->error() != QNetworkReply::NoError
            || sourceStatus < 200 || sourceStatus >= 400) {
            failMusicSourceVerification();
            return;
        }
        QJsonParseError parseError{};
        const QJsonDocument document = QJsonDocument::fromJson(sourceReply->readAll(), &parseError);
        const QJsonObject repository = document.object();
        if (parseError.error != QJsonParseError::NoError || !document.isObject()
            || repository.value(QStringLiteral("private")).toBool()
            || repository.value(QStringLiteral("disabled")).toBool()
            || !isAgplGithubLicense(repository)) {
            failMusicSourceVerification();
            return;
        }
        const QString htmlUrl = repository.value(QStringLiteral("html_url")).toString();
        const QString requestedUrl = QStringLiteral("https://github.com/%1/%2")
                                         .arg(segments[0], segments[1]);
        if (htmlUrl.compare(requestedUrl, Qt::CaseInsensitive) != 0) {
            failMusicSourceVerification();
            return;
        }
        const QString defaultBranch =
            repository.value(QStringLiteral("default_branch")).toString().trimmed();
        if (defaultBranch.isEmpty()) {
            failMusicSourceVerification();
            return;
        }
        verifyMusicSourceGithubTree(baseUrl, segments[0], segments[1], defaultBranch);
    });
}

void SettingsPage::verifyMusicSourceGithubTree(const QString &baseUrl, const QString &owner,
                                               const QString &repository,
                                               const QString &defaultBranch)
{
    const QString encodedBranch =
        QString::fromUtf8(QUrl::toPercentEncoding(defaultBranch));
    QNetworkRequest sourceRequest(QUrl(QStringLiteral(
        "https://api.github.com/repos/%1/%2/git/trees/%3?recursive=1")
                                            .arg(owner, repository, encodedBranch)));
    sourceRequest.setRawHeader("Accept", "application/vnd.github+json");
    sourceRequest.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    sourceRequest.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                               QNetworkRequest::NoLessSafeRedirectPolicy);
    auto *sourceReply = m_nam->get(sourceRequest);
    m_musicSourceRepositoryReply = sourceReply;
    QTimer::singleShot(15000, sourceReply, &QNetworkReply::abort);
    connect(sourceReply, &QNetworkReply::finished, this, [this, sourceReply, baseUrl]() {
        if (m_musicSourceRepositoryReply == sourceReply)
            m_musicSourceRepositoryReply = nullptr;
        sourceReply->deleteLater();
        if (!m_musicSourceVerificationBusy)
            return;
        const int status =
            sourceReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (sourceReply->error() != QNetworkReply::NoError || status < 200 || status >= 400) {
            failMusicSourceVerification();
            return;
        }
        QJsonParseError parseError{};
        const QJsonDocument document = QJsonDocument::fromJson(sourceReply->readAll(), &parseError);
        const QJsonObject tree = document.object();
        if (parseError.error != QJsonParseError::NoError || !document.isObject()
            || tree.value(QStringLiteral("truncated")).toBool()) {
            failMusicSourceVerification();
            return;
        }

        const QJsonArray entries = tree.value(QStringLiteral("tree")).toArray();
        QHash<QString, qint64> blobs;
        qint64 totalBytes = 0;
        for (const QJsonValue &value : entries) {
            const QJsonObject entry = value.toObject();
            if (entry.value(QStringLiteral("type")).toString() != QStringLiteral("blob")) {
                continue;
            }
            const QString path = entry.value(QStringLiteral("path")).toString();
            const qint64 size = entry.value(QStringLiteral("size")).toInteger();
            if (!path.isEmpty()) {
                blobs.insert(path, size);
                totalBytes += size;
            }
        }
        static const QHash<QString, qint64> requiredFiles = {
            {QStringLiteral("backend/pom.xml"), 4096},
            {QStringLiteral("backend/src/main/java/com/neko/music/Main.java"), 1024},
            {QStringLiteral("backend/src/main/java/com/neko/music/handlers/AgplSourceManifestHandler.java"), 1024},
            {QStringLiteral("backend/src/main/java/com/neko/music/handlers/ServletRegistrar.java"), 4096},
            {QStringLiteral("frontend/package.json"), 256},
            {QStringLiteral("frontend/src/main.js"), 256},
            {QStringLiteral("README.md"), 256},
        };
        static const QStringList licensePaths = {
            QStringLiteral("LICENSE"),
            QStringLiteral("LICENSE.txt"),
            QStringLiteral("LICENSE.md"),
            QStringLiteral("COPYING"),
            QStringLiteral("COPYING.txt"),
        };
        bool hasLicense = false;
        for (const QString &path : licensePaths) {
            if (blobs.contains(path)) {
                hasLicense = true;
                break;
            }
        }
        if (blobs.size() < 50 || totalBytes < 100000 || !hasLicense) {
            failMusicSourceVerification();
            return;
        }
        for (auto it = requiredFiles.cbegin(); it != requiredFiles.cend(); ++it) {
            if (blobs.value(it.key(), 0) < it.value()) {
                failMusicSourceVerification();
                return;
            }
        }
        applyMusicSource(baseUrl, !m_musicSourceComplianceCheck);
    });
}

void SettingsPage::applyMusicSource(const QString &baseUrl, bool notify)
{
    const QString normalized = normalizeMusicSourceBase(baseUrl);
    if (normalized.isEmpty()) {
        failMusicSourceVerification();
        return;
    }

    const bool complianceCheck = m_musicSourceComplianceCheck;
    m_musicSourceComplianceCheck = false;
    const QString official = QString::fromLatin1(Theme::kDefaultApiBase);
    const QString previous = Theme::apiBase();
    QSettings settings;
    if (normalized == official)
        settings.remove(QStringLiteral("network/apiBase"));
    else
        settings.setValue(QStringLiteral("network/apiBase"), normalized);
    settings.sync();

    Theme::setApiBase(normalized);
    if (previous != normalized)
        UserManager::instance().logout();

    if (m_musicSourceEdit && (!complianceCheck || !m_musicSourceEdit->hasFocus()))
        m_musicSourceEdit->setText(normalized);
    setMusicSourceBusy(false);
    if (m_musicSourceStatusLabel) {
        m_musicSourceStatusLabel->setText(
            normalized == official
                ? I18n::instance().tr(QStringLiteral("musicSourceDefault"))
                : I18n::instance().tr(QString::fromLatin1(
                      complianceCheck ? "musicSourceCompliancePassed" : "musicSourceCurrent"))
                      .arg(normalized));
    }
    scheduleMusicSourceComplianceCheck();
    if (notify) {
        Toast::show(window(), I18n::instance().tr(QStringLiteral("musicSourceSwitched")),
                    Toast::Info, 3500);
    }
}

void SettingsPage::scheduleMusicSourceComplianceCheck(bool checkSoon)
{
    if (!m_musicSourceComplianceTimer) {
        m_musicSourceComplianceTimer = new QTimer(this);
        m_musicSourceComplianceTimer->setInterval(6 * 60 * 60 * 1000);
        connect(m_musicSourceComplianceTimer, &QTimer::timeout, this, [this]() {
            if (!m_musicSourceVerificationBusy
                && Theme::apiBase() != QString::fromLatin1(Theme::kDefaultApiBase)) {
                verifyMusicSource(true);
            }
        });
    }
    if (Theme::apiBase() == QString::fromLatin1(Theme::kDefaultApiBase)) {
        m_musicSourceComplianceTimer->stop();
        return;
    }
    m_musicSourceComplianceTimer->start();
    if (checkSoon) {
        QTimer::singleShot(30000, this, [this]() {
            if (!m_musicSourceVerificationBusy
                && Theme::apiBase() != QString::fromLatin1(Theme::kDefaultApiBase)) {
                verifyMusicSource(true);
            }
        });
    }
}

// ──────────────────────────── MCP（Model Context Protocol） ────────────────────────────

namespace {
QString mcpTr(const char *key)
{
    return I18n::instance().tr(QString::fromLatin1(key));
}
} // namespace

void SettingsPage::setupMcpSection(QVBoxLayout *cardLay, QWidget *cardBody)
{
    QSettings settings;

    m_mcpTitleLabel = new QLabel(mcpTr("mcpSectionTitle"), cardBody);
    m_mcpTitleLabel->setObjectName("settingsLabel");
    cardLay->addWidget(m_mcpTitleLabel);

    auto *enableRow = new QHBoxLayout();
    enableRow->setSpacing(12);
    m_mcpEnableLabel = new QLabel(mcpTr("mcpEnable"), cardBody);
    m_mcpEnableLabel->setObjectName("settingsLabel");
    m_mcpEnableLabel->setWordWrap(true);
    enableRow->addWidget(m_mcpEnableLabel, 1);
    m_mcpToggle = new ToggleSwitch(cardBody);
    m_mcpToggle->setChecked(settings.value(QStringLiteral("mcp/enabled"), false).toBool());
    connect(m_mcpToggle, &ToggleSwitch::toggled, this, [this]() { persistMcpSettings(); });
    enableRow->addWidget(m_mcpToggle, 0, Qt::AlignRight);
    cardLay->addLayout(enableRow);

    auto *portRow = new QHBoxLayout();
    portRow->setSpacing(12);
    m_mcpPortLabel = new QLabel(mcpTr("mcpPort"), cardBody);
    m_mcpPortLabel->setObjectName("settingsLabel");
    m_mcpPortLabel->setWordWrap(true);
    portRow->addWidget(m_mcpPortLabel, 1);
    m_mcpPortEdit = new QLineEdit(cardBody);
    m_mcpPortEdit->setObjectName("settingsInput");
    m_mcpPortEdit->setFixedWidth(120);
    m_mcpPortEdit->setFixedHeight(34);
    m_mcpPortEdit->setValidator(new QIntValidator(1024, 65535, m_mcpPortEdit));
    m_mcpPortEdit->setText(QString::number(settings.value(QStringLiteral("mcp/port"), 7788).toInt()));
    connect(m_mcpPortEdit, &QLineEdit::editingFinished, this, [this]() { persistMcpSettings(); });
    portRow->addWidget(m_mcpPortEdit, 0, Qt::AlignRight);
    cardLay->addLayout(portRow);

    auto *tokenRow = new QHBoxLayout();
    tokenRow->setSpacing(12);
    m_mcpTokenLabel = new QLabel(mcpTr("mcpToken"), cardBody);
    m_mcpTokenLabel->setObjectName("settingsLabel");
    m_mcpTokenLabel->setWordWrap(true);
    tokenRow->addWidget(m_mcpTokenLabel, 1);
    m_mcpTokenEdit = new QLineEdit(cardBody);
    m_mcpTokenEdit->setObjectName("settingsInput");
    m_mcpTokenEdit->setFixedHeight(34);
    m_mcpTokenEdit->setEchoMode(QLineEdit::PasswordEchoOnEdit);
    m_mcpTokenEdit->setPlaceholderText(mcpTr("mcpTokenPlaceholder"));
    m_mcpTokenEdit->setText(settings.value(QStringLiteral("mcp/token")).toString());
    connect(m_mcpTokenEdit, &QLineEdit::editingFinished, this, [this]() { persistMcpSettings(); });
    tokenRow->addWidget(m_mcpTokenEdit, 1);
    m_mcpGenerateBtn = new QPushButton(mcpTr("mcpGenerate"), cardBody);
    m_mcpGenerateBtn->setObjectName("settingsLinkBtn");
    m_mcpGenerateBtn->setCursor(Qt::PointingHandCursor);
    m_mcpGenerateBtn->setFlat(true);
    connect(m_mcpGenerateBtn, &QPushButton::clicked, this, [this]() {
        m_mcpTokenEdit->setText(QUuid::createUuid().toString(QUuid::WithoutBraces));
        persistMcpSettings();
    });
    tokenRow->addWidget(m_mcpGenerateBtn);
    cardLay->addLayout(tokenRow);

    m_mcpRemoteCheck = new QCheckBox(mcpTr("mcpAllowRemote"), cardBody);
    m_mcpRemoteCheck->setObjectName("settingsInfo");
    m_mcpRemoteCheck->setChecked(settings.value(QStringLiteral("mcp/allowRemote"), false).toBool());
    connect(m_mcpRemoteCheck, &QCheckBox::toggled, this, [this]() { persistMcpSettings(); });
    cardLay->addWidget(m_mcpRemoteCheck);

    m_mcpStatusLabel = new QLabel(cardBody);
    m_mcpStatusLabel->setObjectName("settingsInfo");
    m_mcpStatusLabel->setWordWrap(true);
    m_mcpStatusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    cardLay->addWidget(m_mcpStatusLabel);

    auto *btnRow = new QHBoxLayout();
    btnRow->setSpacing(12);
    m_mcpApplyBtn = new QPushButton(mcpTr("mcpApply"), cardBody);
    m_mcpApplyBtn->setObjectName("settingsPrimaryBtn");
    m_mcpApplyBtn->setCursor(Qt::PointingHandCursor);
    m_mcpApplyBtn->setFixedHeight(36);
    connect(m_mcpApplyBtn, &QPushButton::clicked, this, [this]() { persistMcpSettings(); });
    btnRow->addWidget(m_mcpApplyBtn);
    m_mcpCopyBtn = new QPushButton(mcpTr("mcpCopyConfig"), cardBody);
    m_mcpCopyBtn->setObjectName("settingsLinkBtn");
    m_mcpCopyBtn->setCursor(Qt::PointingHandCursor);
    m_mcpCopyBtn->setFlat(true);
    connect(m_mcpCopyBtn, &QPushButton::clicked, this, &SettingsPage::copyMcpClientConfig);
    btnRow->addWidget(m_mcpCopyBtn);
    btnRow->addStretch();
    cardLay->addLayout(btnRow);

    m_mcpFeedbackLabel = new QLabel(cardBody);
    m_mcpFeedbackLabel->setObjectName("settingsInfo");
    m_mcpFeedbackLabel->setWordWrap(true);
    cardLay->addWidget(m_mcpFeedbackLabel);

    m_mcpHintLabel = new QLabel(mcpTr("mcpHint"), cardBody);
    m_mcpHintLabel->setObjectName("settingsInfo");
    m_mcpHintLabel->setWordWrap(true);
    cardLay->addWidget(m_mcpHintLabel);

    cardLay->addStretch();
    refreshMcpStatus();
}

void SettingsPage::persistMcpSettings()
{
    QSettings settings;
    settings.setValue(QStringLiteral("mcp/enabled"), m_mcpToggle && m_mcpToggle->isChecked());
    settings.setValue(QStringLiteral("mcp/port"),
                      m_mcpPortEdit ? m_mcpPortEdit->text().toInt() : 7788);
    settings.setValue(QStringLiteral("mcp/token"),
                      m_mcpTokenEdit ? m_mcpTokenEdit->text().trimmed() : QString());
    settings.setValue(QStringLiteral("mcp/allowRemote"),
                      m_mcpRemoteCheck && m_mcpRemoteCheck->isChecked());
    emit mcpSettingsChanged();
}

void SettingsPage::attachMcpServer(McpServer *server)
{
    m_mcpServer = server;
    if (m_mcpServer) {
        connect(m_mcpServer, &McpServer::runningChanged, this,
                [this](bool) { refreshMcpStatus(); });
    }
    refreshMcpStatus();
}

void SettingsPage::refreshMcpStatus()
{
    if (!m_mcpStatusLabel)
        return;
    const bool enabled = m_mcpToggle && m_mcpToggle->isChecked();
    if (!enabled) {
        m_mcpStatusLabel->setText(mcpTr("mcpStatusStopped"));
        return;
    }
    if (m_mcpServer && m_mcpServer->isRunning()) {
        m_mcpStatusLabel->setText(mcpTr("mcpStatusRunning").arg(m_mcpServer->endpointUrl()));
    } else {
        const QString error = m_mcpServer ? m_mcpServer->errorString() : QString();
        m_mcpStatusLabel->setText(
            error.isEmpty() ? mcpTr("mcpStatusStopped") : mcpTr("mcpStatusError").arg(error));
    }
}

void SettingsPage::copyMcpClientConfig()
{
    const int port = m_mcpPortEdit ? m_mcpPortEdit->text().toInt() : 7788;
    const QString token = m_mcpTokenEdit ? m_mcpTokenEdit->text().trimmed() : QString();

    QJsonObject server{{QStringLiteral("url"),
                        QStringLiteral("http://127.0.0.1:%1/mcp").arg(port)}};
    if (!token.isEmpty()) {
        server.insert(QStringLiteral("headers"),
                      QJsonObject{{QStringLiteral("Authorization"), QStringLiteral("Bearer ") + token}});
    }
    const QJsonObject root{{QStringLiteral("mcpServers"),
                            QJsonObject{{QStringLiteral("nekomusic"), server}}}};
    QGuiApplication::clipboard()->setText(
        QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented)));

    if (m_mcpFeedbackLabel) {
        m_mcpFeedbackLabel->setText(mcpTr("mcpCopied"));
        QTimer::singleShot(3000, this, [this]() {
            if (m_mcpFeedbackLabel)
                m_mcpFeedbackLabel->clear();
        });
    }
}
