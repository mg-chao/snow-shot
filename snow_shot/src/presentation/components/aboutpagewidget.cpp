#include "snow_shot/app/edition.h"
#include "snow_shot/presentation/components/aboutpagewidget.h"

#include "brandwordmark_p.h"
#include "snow_shot/presentation/components/pagecontainerwidget.h"
#include "snow_shot/presentation/styles/mainwindowcomponenttoken.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/websiteurl.h"
#include "snow_shot/update/updateservice.h"
#include "snow_shot/app/distribution.h"

#include "antd_icons.h"
#include "icon_renderer.h"
#include "widgets/button.h"
#include "widgets/divider.h"
#include "widgets/progress.h"
#include "widgets/spin.h"
#include "theme/theme.h"
#include "widgets/scroll_area.h"

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QRegularExpression>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace {
namespace styles = snow_shot::presentation::styles;
namespace custom = snow_shot::presentation::icons::custom;
namespace outlined = adqt::icons::antd::outlined;
using adqt::widgets::AdButton;
using adqt::widgets::AdDivider;
using adqt::widgets::AdProgress;
using adqt::widgets::AdSpin;
using snow_shot::presentation::localizedWebsiteUrl;

// Link palettes are derived from an opaque seed, while the text tokens use alpha.
QColor linkColor(const QColor& text, const QColor& surface) {
    const float alpha = text.alphaF();
    return QColor::fromRgbF(std::lerp(surface.redF(), text.redF(), alpha),
                            std::lerp(surface.greenF(), text.greenF(), alpha),
                            std::lerp(surface.blueF(), text.blueF(), alpha));
}

QLabel* aboutLabel(const QString& objectName, QWidget* parent) {
    auto* label = new QLabel(parent);
    label->setObjectName(objectName);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setMinimumWidth(0);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    return label;
}

void styleAboutLabel(QLabel* label, int pixelSize, QFont::Weight weight, const QColor& color) {
    QFont font = label->font();
    font.setPixelSize(pixelSize);
    font.setWeight(weight);
    label->setFont(font);
    label->setForegroundRole(QPalette::WindowText);
    QPalette palette = label->palette();
    palette.setColor(QPalette::WindowText, color);
    label->setPalette(palette);
}

int fitVersionLabel(QLabel* label, int availableWidth, int pixelSize) {
    const auto margins = label->contentsMargins();
    const int width = qMax(1, availableWidth);
    const int padding = margins.left() + margins.right();
    const int textWidth = qMax(1, width - padding);
    const auto text = label->text();
    auto font = label->font();
    font.setPixelSize(pixelSize);
    const int naturalWidth = QFontMetrics(font).size(Qt::TextSingleLine, text).width();
    const bool wrap = naturalWidth > textWidth;
    // QLabel wraps at word boundaries. Only shrink if a single word still overflows.
    const QRect bounds(0, 0, textWidth, QWIDGETSIZE_MAX);
    while (wrap && font.pixelSize() > 1) {
        const int required =
            QFontMetrics(font).boundingRect(bounds, Qt::TextWordWrap, text).width();
        if (required <= textWidth) {
            break;
        }
        font.setPixelSize(qMax(1, font.pixelSize() * textWidth / required));
    }
    if (font != label->font()) {
        label->setFont(font);
    }
    label->setWordWrap(wrap);
    // The centered layouts can otherwise cap a wrapped label at its single-line size hint.
    label->setMinimumSize(wrap ? QSize(width, label->heightForWidth(width)) : QSize(0, 0));
    return naturalWidth + padding;
}

QPixmap aboutIcon(const adqt::icons::IconRef& icon, const QSize& size, const QWidget* widget,
                  const QColor& color = {}) {
    adqt::icons::IconRenderRequest request;
    request.logicalSize = size;
    request.devicePixelRatio = widget->devicePixelRatioF();
    const auto colored =
        color.isValid() ? icon.withColors(adqt::icons::IconColors::primary(color)) : icon;
    return adqt::icons::renderIconPixmap(colored, request);
}

AdButton* aboutButton(QWidget* parent, const QString& name, AdButton::ButtonStyle style) {
    auto* button = new AdButton(parent);
    button->setObjectName(name);
    button->setButtonStyle(style);
    button->setFocusPolicy(Qt::StrongFocus);
    button->setSizeClass(AdButton::SizeClass::Small);
    button->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    return button;
}

void setLink(AdButton* button, const QString& title, const QUrl& url,
             const QString& description = {}) {
    button->setText(title);
    button->setAccessibleName(title);
    button->setAccessibleDescription(description);
    button->setToolTip(description.isEmpty() ? url.toDisplayString()
                                             : description + u'\n' + url.toDisplayString());
}

QUrl aboutProjectUrl(const QString& suffix = {}) {
    QUrl url(QStringLiteral(SNOW_SHOT_PROJECT_URL));
    QString path = url.path();
    while (path.endsWith(QLatin1Char('/'))) {
        path.chop(1);
    }
    url.setPath(path + suffix);
    return url;
}
} // namespace

struct AboutPageWidget::Ui {
    styles::ThemeColorScheme scheme;
    qreal backgroundOpacity = 1.0;
    PageContainerWidget* container = nullptr;
    QVBoxLayout* brandLayout = nullptr;
    QLabel* logo = nullptr;
    QGraphicsDropShadowEffect* logoShadow = nullptr;
    QLabel* productName = nullptr;
    QBoxLayout* versionLayout = nullptr;
    QHBoxLayout* versionNumber = nullptr;
    QLabel* versionPrefix = nullptr;
    QLabel* versionValue = nullptr;
    QLabel* previewBadge = nullptr;
    AdDivider* versionDivider = nullptr;
    AdButton* releaseNotes = nullptr;
    AdButton* copyButton = nullptr;
    AdButton* privacyPolicy = nullptr;
    AdButton* userAgreement = nullptr;
    QTimer* copyFeedbackTimer = nullptr;
    snow_shot::update::UpdateService* updates = nullptr;
    QGridLayout* updateSlot = nullptr;
    QFrame* versionPanel = nullptr;
    QBoxLayout* updateLayout = nullptr;
    QHBoxLayout* statusRow = nullptr;
    QVBoxLayout* statusDetails = nullptr;
    QLabel* updateStatus = nullptr;
    QLabel* updatePercent = nullptr;
    QLabel* updateReason = nullptr;
    QLabel* updateIcon = nullptr;
    AdSpin* updateSpin = nullptr;
    AdProgress* updateProgress = nullptr;
    bool downloading = false;
    QWidget* updateActionRow = nullptr;
    QHBoxLayout* actionLayout = nullptr;
    bool compactActions = false;
    AdButton* updateCheck = nullptr;
    AdButton* updateAction = nullptr;
    AdButton* updateCancel = nullptr;
    QGridLayout* resourceLayout = nullptr;
    std::array<AdButton*, 4> resources{};
    QLabel* linkError = nullptr;
    QBoxLayout* policyLayout = nullptr;
    QLabel* license = nullptr;
    int resourceColumns = 0;
};

AboutPageWidget::AboutPageWidget(QWidget* parent, UrlOpener urlOpener,
                                 snow_shot::update::UpdateService* updates)
    : QWidget(parent), m_version(QCoreApplication::applicationVersion()),
      m_urlOpener(urlOpener ? std::move(urlOpener) : QDesktopServices::openUrl),
      m_ui(std::make_unique<Ui>()) {
    setObjectName(QStringLiteral("aboutPage"));
    const auto& themeManager = styles::ThemeManager::instance();
    m_ui->scheme = themeManager.themeColorScheme();
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    m_ui->container = new PageContainerWidget(m_ui->scheme.metricAlias, this);
    root->addWidget(m_ui->container);
    auto* content = m_ui->container->contentWidget();
    auto* layout = m_ui->container->contentLayout();
    layout->setSpacing(0);
    layout->addStretch(1);
    m_ui->brandLayout = new QVBoxLayout;
    layout->addLayout(m_ui->brandLayout);
    m_ui->logo = new QLabel(content);
    m_ui->logo->setObjectName(QStringLiteral("aboutLogo"));
    m_ui->logoShadow = new QGraphicsDropShadowEffect(m_ui->logo);
    m_ui->logo->setGraphicsEffect(m_ui->logoShadow);
    m_ui->brandLayout->addWidget(m_ui->logo, 0, Qt::AlignHCenter);
    m_ui->productName = new QLabel(content);
    m_ui->productName->setObjectName(QStringLiteral("aboutProductName"));
    m_ui->productName->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_ui->productName->setAlignment(Qt::AlignCenter);
    m_ui->brandLayout->addWidget(m_ui->productName);

    m_ui->versionLayout = new QBoxLayout(QBoxLayout::LeftToRight);
    m_ui->versionLayout->setAlignment(Qt::AlignCenter);
    m_ui->versionNumber = new QHBoxLayout;
    m_ui->versionNumber->setAlignment(Qt::AlignCenter);
    m_ui->versionPrefix = new QLabel(content);
    m_ui->versionPrefix->setObjectName(QStringLiteral("aboutVersionPrefix"));
    m_ui->versionPrefix->setTextFormat(Qt::PlainText);
    m_ui->versionNumber->addWidget(m_ui->versionPrefix);
    m_ui->versionValue = aboutLabel(QStringLiteral("aboutVersionValue"), content);
    m_ui->versionValue->setAlignment(Qt::AlignCenter);
    m_ui->versionValue->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                                Qt::TextSelectableByKeyboard);
    m_ui->versionValue->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    m_ui->versionNumber->addWidget(m_ui->versionValue);
    m_ui->copyButton =
        aboutButton(content, QStringLiteral("aboutCopyVersion"), AdButton::ButtonStyle::Text);
    m_ui->versionNumber->addWidget(m_ui->copyButton);
    m_ui->versionLayout->addLayout(m_ui->versionNumber);
    m_ui->previewBadge = aboutLabel(QStringLiteral("aboutPreviewBadge"), content);
    m_ui->previewBadge->setAlignment(Qt::AlignCenter);
    m_ui->previewBadge->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Maximum);
    m_ui->versionLayout->addWidget(m_ui->previewBadge, 0, Qt::AlignCenter);
    m_ui->versionDivider = new AdDivider(content);
    m_ui->versionDivider->setOrientation(AdDivider::Orientation::Vertical);
    m_ui->versionLayout->addWidget(m_ui->versionDivider, 0, Qt::AlignCenter);
    m_ui->releaseNotes =
        aboutButton(content, QStringLiteral("aboutReleaseNotes"), AdButton::ButtonStyle::Link);
    m_ui->releaseNotes->setContentPaddingEnabled(false);
    m_ui->versionLayout->addWidget(m_ui->releaseNotes, 0, Qt::AlignCenter);
    layout->addLayout(m_ui->versionLayout);

    m_ui->updates =
        updates != nullptr ? updates : qApp->findChild<snow_shot::update::UpdateService*>();
    if (m_ui->updates != nullptr) {
        m_ui->versionPanel = new QFrame(content);
        m_ui->versionPanel->setObjectName(QStringLiteral("aboutVersionPanel"));
        m_ui->updateSlot = new QGridLayout;
        m_ui->updateSlot->addWidget(m_ui->versionPanel, 0, 0, Qt::AlignVCenter);
        layout->addLayout(m_ui->updateSlot);
        m_ui->updateLayout = new QBoxLayout(QBoxLayout::LeftToRight, m_ui->versionPanel);
        m_ui->statusRow = new QHBoxLayout;
        m_ui->updateIcon = new QLabel(m_ui->versionPanel);
        m_ui->updateIcon->setObjectName(QStringLiteral("aboutUpdateIcon"));
        m_ui->updateIcon->setAlignment(Qt::AlignCenter);
        m_ui->statusRow->addWidget(m_ui->updateIcon, 0, Qt::AlignVCenter);
        m_ui->updateSpin = new AdSpin(m_ui->versionPanel);
        m_ui->updateSpin->setObjectName(QStringLiteral("aboutUpdateSpin"));
        m_ui->updateSpin->setSizeClass(AdSpin::SizeClass::Small);
        m_ui->statusRow->addWidget(m_ui->updateSpin, 0, Qt::AlignVCenter);

        m_ui->statusDetails = new QVBoxLayout;
        m_ui->updateStatus = aboutLabel(QStringLiteral("aboutUpdateStatus"), m_ui->versionPanel);
        m_ui->updateReason = aboutLabel(QStringLiteral("aboutUpdateReason"), m_ui->versionPanel);
        m_ui->updateProgress = new AdProgress(m_ui->versionPanel);
        m_ui->updateProgress->setObjectName(QStringLiteral("aboutUpdateProgress"));
        m_ui->updateProgress->setType(AdProgress::Type::Line);
        m_ui->updateProgress->setSizeClass(AdProgress::Size::Small);
        m_ui->updateProgress->setStatus(AdProgress::Status::Active);
        // Keep Ant's active highlight, but follow incoming bytes without restarting a tween.
        AdProgress::ComponentTokens progressTokens;
        progressTokens.metrics.animationDurationMs = 0;
        m_ui->updateProgress->setComponentTokens(progressTokens);
        // Keep the track width independent of the number of digits in the readout.
        m_ui->updateProgress->setShowInfo(false);
        m_ui->updateProgress->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        m_ui->statusDetails->addStretch();
        auto* readout = new QHBoxLayout;
        readout->addWidget(m_ui->updateStatus, 1);
        m_ui->updatePercent = new QLabel(m_ui->versionPanel);
        m_ui->updatePercent->setObjectName(QStringLiteral("aboutUpdatePercent"));
        m_ui->updatePercent->setTextFormat(Qt::PlainText);
        m_ui->updatePercent->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        readout->addWidget(m_ui->updatePercent);
        m_ui->statusDetails->addLayout(readout);
        m_ui->statusDetails->addWidget(m_ui->updateReason);
        m_ui->statusDetails->addWidget(m_ui->updateProgress);
        m_ui->statusDetails->addStretch();
        m_ui->statusRow->addLayout(m_ui->statusDetails, 1);
        m_ui->updateLayout->addLayout(m_ui->statusRow, 1);

        m_ui->updateActionRow = new QWidget(m_ui->versionPanel);
        m_ui->actionLayout = new QHBoxLayout(m_ui->updateActionRow);
        m_ui->actionLayout->setContentsMargins(0, 0, 0, 0);
        m_ui->updateCheck = aboutButton(m_ui->updateActionRow, QStringLiteral("aboutUpdateCheck"),
                                        AdButton::ButtonStyle::Text);
        m_ui->updateCheck->setIconRef(outlined::Sync());
        m_ui->updateAction = aboutButton(m_ui->updateActionRow, QStringLiteral("aboutUpdateAction"),
                                         AdButton::ButtonStyle::Outline);
        m_ui->updateCancel = aboutButton(m_ui->updateActionRow, QStringLiteral("aboutUpdateCancel"),
                                         AdButton::ButtonStyle::Outline);
        for (auto* button : {m_ui->updateCheck, m_ui->updateAction, m_ui->updateCancel}) {
            button->setSizeClass(AdButton::SizeClass::Medium);
            m_ui->actionLayout->addWidget(button);
        }
        m_ui->updateLayout->addWidget(m_ui->updateActionRow, 0, Qt::AlignVCenter);
        connect(m_ui->updates, &snow_shot::update::UpdateService::statusChanged, this, [this] {
            // A byte-count notification only needs to refresh the download readout.
            const auto& status = m_ui->updates->status();
            if (m_ui->downloading && status.state == snow_shot::update::UpdateState::Downloading &&
                (status.total <= 0) == m_ui->updateProgress->isHidden() &&
                m_ui->updates->canCancel() == !m_ui->updateCancel->isHidden()) {
                refreshDownloadProgress();
                return;
            }
            refreshUpdateStatus();
        });
        connect(m_ui->updateCheck, &AdButton::clicked, m_ui->updates,
                [service = m_ui->updates] { service->check(); });
        connect(m_ui->updateCancel, &adqt::widgets::AdButton::clicked, m_ui->updates,
                &snow_shot::update::UpdateService::cancel);
        connect(m_ui->updateAction, &adqt::widgets::AdButton::clicked, this, [this] {
            if (m_ui->updates->managedByStore()) {
                openProjectLink(QUrl(QStringLiteral("ms-windows-store://downloadsandupdates")));
                return;
            }
            using snow_shot::update::UpdateState;
            switch (m_ui->updates->status().state) {
            case UpdateState::Available:
                if (m_ui->updates->capabilities().download)
                    m_ui->updates->download();
                else
                    openProjectLink(m_ui->updates->status().downloadUrl);
                break;
            case UpdateState::Ready:
                m_ui->updates->requestRestart();
                break;
            default:
                m_ui->updates->check();
                break;
            }
        });
    }

    m_ui->resourceLayout = new QGridLayout;
    m_ui->resourceLayout->setAlignment(Qt::AlignVCenter);
    const auto resource = [this, content](const QString& name, const adqt::icons::IconRef& icon) {
        auto* button = aboutButton(content, name, AdButton::ButtonStyle::Link);
        button->setContentPaddingEnabled(false);
        button->setIconRef(icon);
        button->installEventFilter(this);
        return button;
    };
    m_ui->resources = {resource(QStringLiteral("aboutWebsite"), outlined::Global()),
                       resource(QStringLiteral("aboutSourceCode"), outlined::Github()),
                       resource(QStringLiteral("aboutFeedback"), outlined::Comment()),
                       resource(QStringLiteral("aboutQqGroup4"), outlined::Qq())};
    layout->addLayout(m_ui->resourceLayout);
    m_ui->linkError = aboutLabel(QStringLiteral("aboutLinkError"), content);
    m_ui->linkError->setAlignment(Qt::AlignCenter);
    m_ui->linkError->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                             Qt::TextSelectableByKeyboard);
    m_ui->linkError->hide();
    layout->addWidget(m_ui->linkError);
    layout->addStretch(1);

    m_ui->policyLayout = new QBoxLayout(QBoxLayout::LeftToRight);
    m_ui->policyLayout->setAlignment(Qt::AlignCenter);
    m_ui->userAgreement =
        aboutButton(content, QStringLiteral("aboutUserAgreement"), AdButton::ButtonStyle::Link);
    m_ui->privacyPolicy =
        aboutButton(content, QStringLiteral("aboutPrivacyPolicy"), AdButton::ButtonStyle::Link);
    for (auto* button : {m_ui->userAgreement, m_ui->privacyPolicy}) {
        button->setContentPaddingEnabled(false);
        button->installEventFilter(this);
        m_ui->policyLayout->addWidget(button, 0, Qt::AlignCenter);
    }
    layout->addLayout(m_ui->policyLayout);
    m_ui->license = aboutLabel(QStringLiteral("aboutLicense"), content);
    m_ui->license->setAlignment(Qt::AlignCenter);
    layout->addWidget(m_ui->license);

    m_ui->copyFeedbackTimer = new QTimer(this);
    m_ui->copyFeedbackTimer->setObjectName(QStringLiteral("aboutCopyFeedbackTimer"));
    m_ui->copyFeedbackTimer->setSingleShot(true);
    m_ui->copyFeedbackTimer->setInterval(2000);
    connect(m_ui->copyButton, &AdButton::clicked, this, [this]() {
        if (!m_version.trimmed().isEmpty()) {
            QApplication::clipboard()->setText(m_version);
            m_ui->copyFeedbackTimer->start();
            refreshCopyButton();
        }
    });
    connect(m_ui->copyFeedbackTimer, &QTimer::timeout, this, &AboutPageWidget::refreshCopyButton);
    connect(m_ui->releaseNotes, &AdButton::clicked, this, [this] {
        openProjectLink(localizedWebsiteUrl(QUrl(QStringLiteral("/changelog.html"))));
    });
    connect(m_ui->resources[0], &QAbstractButton::clicked, this,
            [this] { openProjectLink(localizedWebsiteUrl()); });
    connect(m_ui->resources[1], &QAbstractButton::clicked, this,
            [this]() { openProjectLink(aboutProjectUrl()); });
    connect(m_ui->resources[2], &QAbstractButton::clicked, this,
            [this]() { openProjectLink(aboutProjectUrl(QStringLiteral("/issues"))); });
    connect(m_ui->resources[3], &QAbstractButton::clicked, this,
            [this]() { openProjectLink(QUrl(QStringLiteral(SNOW_SHOT_QQ_GROUP_4_URL))); });
    connect(m_ui->privacyPolicy, &AdButton::clicked, this, [this] {
        openProjectLink(
            localizedWebsiteUrl(QUrl(snow_shot::app::distribution::privacyPolicyUrl())));
    });
    connect(m_ui->userAgreement, &AdButton::clicked, this, [this] {
        openProjectLink(
            localizedWebsiteUrl(QUrl(snow_shot::app::distribution::userAgreementUrl())));
    });
    connect(&themeManager, &styles::ThemeManager::themeChanged, this, &AboutPageWidget::applyTheme);
    connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged, this,
            [this] { updateSkinBackgrounds(); });
    applyTheme(m_ui->scheme);
    m_ui->container->scrollArea()->viewport()->installEventFilter(this);
}

AboutPageWidget::~AboutPageWidget() {
    m_ui->container->scrollArea()->viewport()->removeEventFilter(this);
}

void AboutPageWidget::applyTheme(const styles::ThemeColorScheme& scheme) {
    m_ui->scheme = scheme;
    m_ui->backgroundOpacity = styles::mainWindowBackgroundOpacity(this);
    const auto& metric = scheme.metricAlias;
    const auto& colors = scheme.map;
    const int logoSize = 2 * metric.controlHeightLG;
    m_ui->logo->setFixedSize(logoSize, logoSize);
    m_ui->logo->setPixmap(aboutIcon(custom::app::ApplicationIcon(), m_ui->logo->size(), this));
    m_ui->logoShadow->setOffset(0, metric.paddingXXS * devicePixelRatioF());
    m_ui->logoShadow->setBlurRadius(metric.padding * devicePixelRatioF());
    m_ui->logoShadow->setColor(QColor(48, 36, 83, 24));
    m_ui->brandLayout->setSpacing(metric.padding);
    m_ui->brandLayout->setContentsMargins(0, metric.paddingLG, 0, metric.paddingXS);
    for (auto* label : {m_ui->versionPrefix, m_ui->versionValue}) {
        styleAboutLabel(label, metric.fontSize, QFont::Normal, colors.colorTextSecondary);
    }
    styleAboutLabel(m_ui->previewBadge, metric.fontSizeSM, QFont::Normal, colors.colorPrimary);
    const QSize iconSize(metric.fontSize, metric.fontSize);
    m_ui->copyButton->setIconSize(iconSize);
    m_ui->versionNumber->setSpacing(metric.paddingXXS);
    m_ui->versionLayout->setSpacing(metric.paddingXXS);
    m_ui->versionLayout->setContentsMargins(0, 0, 0,
                                            m_ui->updates ? metric.padding : metric.paddingXL);
    m_ui->versionDivider->setFixedHeight(metric.fontSizeSM);
    AdDivider::ComponentTokens divider;
    divider.colors.splitColor = colors.colorSplit;
    m_ui->versionDivider->setComponentTokens(divider);
    auto& theme = adqt::theme::ThemeManager::instance();
    adqt::theme::ThemeOverride mutedLink;
    mutedLink.link = linkColor(colors.colorTextSecondary, colors.colorBgContainer);
    for (auto* button : m_ui->resources) {
        theme.setScopeOverride(button, mutedLink);
        button->setMinimumHeight(metric.controlHeight);
        button->setIconSize(iconSize);
    }
    m_ui->resourceLayout->setHorizontalSpacing(metric.paddingMD);
    m_ui->resourceLayout->setVerticalSpacing(metric.paddingXXS);
    m_ui->linkError->setContentsMargins(0, metric.paddingXS, 0, 0);
    styleAboutLabel(m_ui->linkError, metric.fontSizeSM, QFont::Normal, colors.colorErrorText);
    m_ui->policyLayout->setContentsMargins(0, metric.paddingLG, 0, metric.paddingXXS);
    mutedLink.fontSize = metric.fontSizeSM;
    mutedLink.link = linkColor(colors.colorTextTertiary, colors.colorBgContainer);
    for (auto* button : {m_ui->userAgreement, m_ui->privacyPolicy}) {
        theme.setScopeOverride(button, mutedLink);
    }
    styleAboutLabel(m_ui->license, metric.fontSizeSM, QFont::Normal, colors.colorTextTertiary);
    if (m_ui->updates) {
        m_ui->updateLayout->setSpacing(metric.paddingSM);
        m_ui->statusDetails->setSpacing(metric.paddingXXS);
        m_ui->updateIcon->setFixedSize(iconSize);
        m_ui->updateSpin->setFixedSize(iconSize);
        m_ui->statusRow->setSpacing(metric.paddingXS);
        // CJK and numeric runs can have different line heights even at the same font size.
        m_ui->updateStatus->setMinimumHeight(
            qRound(metric.fontSize * scheme.metricMap.font.lineHeight));
        m_ui->actionLayout->setSpacing(metric.paddingXS);
        for (auto* button : {m_ui->updateCheck, m_ui->updateAction}) {
            button->setIconSize(iconSize);
        }
    }
    updateBackgroundStyles();
    retranslateUi();
}

void AboutPageWidget::updateSkinBackgrounds() {
    const qreal opacity = styles::mainWindowBackgroundOpacity(this);
    if (m_ui->backgroundOpacity == opacity) {
        return;
    }
    m_ui->backgroundOpacity = opacity;
    updateBackgroundStyles();
}

void AboutPageWidget::updateBackgroundStyles() {
    const auto& scheme = m_ui->scheme;
    const auto& metric = scheme.metricAlias;
    const auto& colors = scheme.map;
    m_ui->previewBadge->setStyleSheet(
        QStringLiteral("background-color: %1; border-radius: %2px; padding: %3px %4px;")
            .arg(styles::mainWindowBackgroundColor(m_ui->previewBadge, colors.colorPrimaryBg)
                     .name(QColor::HexArgb))
            .arg(metric.borderRadiusSM)
            .arg(metric.lineWidth)
            .arg(metric.paddingXS));
    if (!m_ui->updates) {
        return;
    }
    m_ui->versionPanel->setStyleSheet(
        QStringLiteral("QFrame#aboutVersionPanel { background-color: %1; border-radius: %2px; }")
            .arg(styles::mainWindowBackgroundColor(m_ui->versionPanel, colors.colorFillQuaternary)
                     .name(QColor::HexArgb))
            .arg(metric.borderRadiusLG));
    m_ui->updateProgress->setRailColor(
        styles::mainWindowBackgroundColor(m_ui->updateProgress, colors.colorFillSecondary));
    // Re-polishing the frame can reset its children's palettes during a theme change.
    styleAboutLabel(m_ui->updatePercent, metric.fontSizeSM, QFont::Normal,
                    colors.colorTextSecondary);
    styleAboutLabel(m_ui->updateReason, metric.fontSizeSM, QFont::Normal,
                    colors.colorTextSecondary);
}

void AboutPageWidget::retranslateUi() {
    const bool hasVersion = !m_version.trimmed().isEmpty();
    setAccessibleName(snow_shot::app::edition::isMini
                          ? tr("About %1").arg(snow_shot::app::edition::productName())
                          : tr("About Snow Shot"));
    m_ui->productName->setAccessibleName(snow_shot::app::edition::productName());
    m_ui->logo->setAccessibleName(snow_shot::app::edition::isMini
                                      ? tr("%1 logo").arg(snow_shot::app::edition::productName())
                                      : tr("Snow Shot logo"));
    m_ui->versionPrefix->setText(tr("Version"));
    m_ui->versionValue->setText(hasVersion ? m_version : tr("Unavailable"));
    m_ui->versionValue->setAccessibleName(
        tr("Current version: %1").arg(m_ui->versionValue->text()));
    m_ui->previewBadge->setText(tr("Preview"));
    static const QRegularExpression prerelease(
        QStringLiteral("^\\d+\\.\\d+\\.\\d+-[^+]+(?:\\+.*)?$"));
    m_ui->previewBadge->setVisible(prerelease.match(m_version).hasMatch());
    m_ui->copyButton->setEnabled(hasVersion);
    refreshCopyButton();
    setLink(m_ui->releaseNotes, tr("Changelog"),
            localizedWebsiteUrl(QUrl(QStringLiteral("/changelog.html"))));
    setLink(m_ui->resources[0], tr("Official website"), localizedWebsiteUrl());
    setLink(m_ui->resources[1], tr("GitHub"), aboutProjectUrl());
    setLink(m_ui->resources[2], tr("Feedback"), aboutProjectUrl(QStringLiteral("/issues")));
    setLink(m_ui->resources[3], tr("QQ group 4"), QUrl(QStringLiteral(SNOW_SHOT_QQ_GROUP_4_URL)),
            tr("Discussion and support · group no. %1").arg(QStringLiteral("1131891935")));
    setLink(m_ui->privacyPolicy, tr("Privacy policy"),
            localizedWebsiteUrl(QUrl(snow_shot::app::distribution::privacyPolicyUrl())));
    setLink(m_ui->userAgreement, tr("User agreement"),
            localizedWebsiteUrl(QUrl(snow_shot::app::distribution::userAgreementUrl())));
    m_ui->license->setText(tr("%1 · %2").arg(
        tr("Copyright © %1 %2").arg(QStringLiteral("2025–2026"), QStringLiteral("mg-chao")),
        tr("GNU General Public License v3.0 or later")));
    m_ui->license->setToolTip(
        tr("Free and open-source software. Distributed without any warranty"));
    m_ui->license->setAccessibleDescription(m_ui->license->toolTip());
    refreshLinkError();
    if (m_ui->updateProgress) {
        m_ui->updateProgress->setFormat(
            [](qreal percent, qreal) { return tr("%1%").arg(qFloor(percent)); });
    }
    refreshUpdateStatus();
    updateLayout();
}

void AboutPageWidget::refreshCopyButton() {
    const bool copied = m_ui->copyFeedbackTimer->isActive();
    m_ui->copyButton->setAccessibleName(copied ? tr("Copied") : tr("Copy version number"));
    m_ui->copyButton->setToolTip(copied ? tr("Copied")
                                        : tr("Copy the version number to the clipboard"));
    m_ui->copyButton->setIconRef(copied ? outlined::Check() : outlined::Copy());
    m_ui->copyButton->setAccentRole(copied ? AdButton::AccentRole::Success
                                           : AdButton::AccentRole::Neutral);
}

void AboutPageWidget::refreshLinkError() {
    m_ui->linkError->setText(m_failedUrl.isEmpty()
                                 ? QString()
                                 : tr("Could not open the link. Open %1 in your browser")
                                       .arg(m_failedUrl.toDisplayString()));
    m_ui->linkError->setVisible(!m_failedUrl.isEmpty());
}

void AboutPageWidget::updateLayout() {
    const auto& metric = m_ui->scheme.metricAlias;
    auto* content = m_ui->container->contentWidget();
    auto* viewport = m_ui->container->scrollArea()->viewport();
    // The scroll area normally fits the content to its natural height. Give the stretches
    // spare room to center the page when it fits, and let it scroll on short windows.
    content->setMinimumHeight(viewport->height());
    const int margin = qMax(metric.padding, (viewport->width() - 40 * metric.fontSize) / 2);
    m_ui->container->contentLayout()->setContentsMargins(margin, 0, margin, metric.paddingLG);
    const int width = viewport->width() - 2 * margin;

    // Measure both possible rows using the translated button labels.
    const int gap = m_ui->resourceLayout->horizontalSpacing();
    int rowWidth = 3 * gap;
    int pairWidth = gap;
    for (size_t i = 0; i < 4; ++i) {
        const int buttonWidth = m_ui->resources[i]->sizeHint().width();
        rowWidth += buttonWidth;
        if (i < 2) {
            pairWidth += qMax(buttonWidth, m_ui->resources[i + 2]->sizeHint().width());
        }
    }
    // Keep the strip and resource links aligned, allowing space for longer translations.
    const int sideMargin = qMax(0, (width - qMax(32 * metric.fontSize, rowWidth)) / 2);
    const int stripWidth = width - 2 * sideMargin;
    m_ui->resourceLayout->setContentsMargins(sideMargin, m_ui->updates ? metric.paddingXXS : 0,
                                             sideMargin, 0);

    namespace icons = snow_shot::presentation::icons;
    const int wordmarkHeight =
        qBound(1, qFloor(width / icons::kWordmarkAspectRatio), metric.fontSizeHeading3);
    m_ui->productName->setPixmap(icons::renderBrandWordmark(
        wordmarkHeight, m_ui->scheme.map.colorText, devicePixelRatioF()));

    const int copyWidth = m_ui->copyButton->sizeHint().width() + m_ui->versionNumber->spacing();
    const int numberWidth =
        fitVersionLabel(m_ui->versionValue, width - copyWidth, metric.fontSize) + copyWidth;
    const int badgeWidth = m_ui->previewBadge->isHidden()
                               ? 0
                               : fitVersionLabel(m_ui->previewBadge, width, metric.fontSizeSM);
    const int versionWidth = numberWidth + badgeWidth + m_ui->releaseNotes->sizeHint().width() +
                             m_ui->versionDivider->sizeHint().width() +
                             3 * m_ui->versionLayout->spacing();
    const int prefixWidth =
        m_ui->versionPrefix->sizeHint().width() + m_ui->versionNumber->spacing();
    m_ui->versionPrefix->setVisible(!m_version.trimmed().isEmpty() &&
                                    versionWidth + prefixWidth <= width);
    m_ui->versionDivider->setVisible(versionWidth <= width);
    m_ui->versionLayout->setDirection(versionWidth <= width ? QBoxLayout::LeftToRight
                                                            : QBoxLayout::TopToBottom);
    if (m_ui->updates) {
        // Use the same breakpoint for every state, including the longest translated actions.
        m_ui->updateSlot->setContentsMargins(sideMargin, 0, sideMargin, 0);
        const int panelWidth = stripWidth - 2 * metric.padding;
        const bool compact = panelWidth < 19 * metric.fontSize;
        if (m_ui->compactActions != compact) {
            m_ui->compactActions = compact;
            refreshUpdateStatus();
        }
        const auto fm = m_ui->updateStatus->fontMetrics();
        const int recheck = m_ui->updateCheck->sizeHint().width() + m_ui->actionLayout->spacing();
        const int actionWidth =
            std::max({fm.horizontalAdvance(tr("Check for updates")),
                      fm.horizontalAdvance(tr("Restart and update")),
                      fm.horizontalAdvance(tr("Cancel download")),
                      fm.horizontalAdvance(tr("Open Microsoft Store")),
                      fm.horizontalAdvance(tr("Download update")) + recheck,
                      fm.horizontalAdvance(tr("View update details")) + recheck}) +
            2 * metric.controlPaddingHorizontal + metric.fontSize + metric.paddingXS;
        const int textWidth = panelWidth - m_ui->updateIcon->width() - m_ui->statusRow->spacing();
        const bool stacked =
            textWidth < actionWidth + m_ui->updateLayout->spacing() + 11 * metric.fontSize;
        const int inset = stacked ? metric.paddingSM : metric.padding;
        const int vertical = stacked ? metric.paddingSM : metric.paddingXS;
        m_ui->updateLayout->setContentsMargins(inset, vertical, inset, vertical);
        m_ui->updateLayout->setDirection(stacked ? QBoxLayout::TopToBottom
                                                 : QBoxLayout::LeftToRight);
        for (auto* button : {m_ui->updateAction, m_ui->updateCancel}) {
            button->setSizePolicy(stacked ? QSizePolicy::Expanding : QSizePolicy::Maximum,
                                  QSizePolicy::Fixed);
        }
        // Let a wrapped explanation use the gaps above and below the strip before moving
        // the logo or links. Stacked actions keep their space even while checking.
        const int statusHeight =
            qMax(2 * metric.controlHeight, 3 * fm.lineSpacing()) + (compact ? metric.paddingSM : 0);
        const int actionHeight =
            stacked ? m_ui->updateLayout->spacing() + m_ui->updateAction->sizeHint().height() : 0;
        const int stripHeight = statusHeight + actionHeight;
        m_ui->updateSlot->setRowMinimumHeight(0, stripHeight + 2 * metric.padding);
        m_ui->versionPanel->setMinimumHeight(stripHeight);
    }

    const int columns = rowWidth <= stripWidth ? 4 : pairWidth <= stripWidth ? 2 : 1;
    if (m_ui->resourceColumns != columns) {
        for (auto* resource : m_ui->resources) {
            m_ui->resourceLayout->removeWidget(resource);
        }
        for (int i = 0; i < 4; ++i) {
            m_ui->resourceLayout->addWidget(m_ui->resources[static_cast<size_t>(i)], i / columns,
                                            i % columns, Qt::AlignCenter);
        }
        m_ui->resourceColumns = columns;
    }

    const int policyWidth = m_ui->userAgreement->sizeHint().width() +
                            m_ui->privacyPolicy->sizeHint().width() + metric.padding;
    m_ui->policyLayout->setDirection(policyWidth <= width ? QBoxLayout::LeftToRight
                                                          : QBoxLayout::TopToBottom);
    m_ui->policyLayout->setSpacing(policyWidth <= width ? metric.padding : metric.paddingXXS);
}

void AboutPageWidget::openProjectLink(const QUrl& url) {
    m_failedUrl = m_urlOpener(url) ? QUrl() : url;
    refreshLinkError();
    if (!m_failedUrl.isEmpty()) {
        // Let the newly visible error take its place in the responsive layout before scrolling.
        QTimer::singleShot(0, this, [this]() {
            if (!m_failedUrl.isEmpty()) {
                m_ui->container->scrollArea()->ensureWidgetVisible(m_ui->linkError);
            }
        });
    }
}

void AboutPageWidget::refreshUpdateStatus() {
    if (m_ui->updates == nullptr || m_ui->updateStatus == nullptr) {
        return;
    }
    using snow_shot::update::UpdateState;
    const auto& status = m_ui->updates->status();
    const bool storeManaged = m_ui->updates->managedByStore();
    const auto& colors = m_ui->scheme.map;
    const auto& metric = m_ui->scheme.metricAlias;
    QColor statusColor = colors.colorTextSecondary;
    QColor iconColor = colors.colorPrimary;
    auto statusIcon = outlined::InfoCircle();
    auto actionIcon = outlined::Sync();
    QString text;
    const QString checkAction = tr("Check for updates");
    QString action = checkAction;
    QString compactAction = tr("Check");
    switch (status.state) {
    case UpdateState::Unavailable:
        iconColor = statusColor = colors.colorTextSecondary;
        text = status.error.isEmpty() ? tr("Automatic updates are unavailable for this copy")
                                      : status.error;
        break;
    case UpdateState::Idle:
        statusIcon = outlined::CloudDownload();
        text = status.version.isEmpty() ? tr("Software updates") : tr("You are up to date");
        if (!status.version.isEmpty()) {
            statusIcon = outlined::CheckCircle();
            iconColor = colors.colorSuccess;
        }
        break;
    case UpdateState::Checking:
        text = tr("Checking for updates…");
        break;
    case UpdateState::Available:
        text = tr("Update available: %1").arg(status.version);
        statusIcon = outlined::CloudDownload();
        if (m_ui->updates->capabilities().download) {
            action = tr("Download update");
            compactAction = tr("Download");
            actionIcon = outlined::Download();
        } else {
            action = tr("View update details");
            compactAction = tr("Details");
            actionIcon = outlined::Export();
        }
        break;
    case UpdateState::Downloading:
        statusIcon = outlined::CloudDownload();
        break;
    case UpdateState::Verifying:
        text = tr("Verifying update…");
        break;
    case UpdateState::Ready:
        text = m_ui->updates->installsOnQuit()
                   ? tr("Update %1 will install when you quit").arg(status.version)
                   : tr("Ready to install %1").arg(status.version);
        action = tr("Restart and update");
        compactAction = tr("Restart");
        statusIcon = outlined::CheckCircle();
        actionIcon = outlined::Reload();
        iconColor = colors.colorSuccess;
        break;
    case UpdateState::Applying:
        text = tr("Preparing to restart and update…");
        break;
    case UpdateState::Failed:
        text = tr("Update failed");
        statusIcon = outlined::ExclamationCircle();
        iconColor = colors.colorError;
        statusColor = colors.colorErrorText;
        break;
    }
    if (storeManaged) {
        text = tr("Updates are managed by Microsoft Store");
        action = tr("Open Microsoft Store");
        compactAction = tr("Microsoft Store");
        statusIcon = outlined::InfoCircle();
        actionIcon = outlined::Link();
        iconColor = statusColor = colors.colorTextSecondary;
    }
    if (!status.error.isEmpty() && status.state == UpdateState::Ready) {
        statusIcon = outlined::ExclamationCircle();
        iconColor = colors.colorWarning;
        statusColor = colors.colorWarningText;
    }
    styleAboutLabel(m_ui->updateStatus, metric.fontSize, QFont::Normal, statusColor);
    m_ui->downloading = !storeManaged && status.state == UpdateState::Downloading;
    const bool hasProgress = m_ui->downloading && status.total > 0;
    const bool busy =
        !storeManaged &&
        (status.state == UpdateState::Checking || status.state == UpdateState::Verifying ||
         status.state == UpdateState::Applying || (m_ui->downloading && status.total <= 0));
    m_ui->updateSpin->setVisible(busy);
    m_ui->updateIcon->setVisible(!busy);
    if (!busy) {
        m_ui->updateIcon->setPixmap(
            aboutIcon(statusIcon, m_ui->updateIcon->size(), this, iconColor));
    }
    const bool showReason =
        !storeManaged && !status.error.isEmpty() &&
        (status.state == UpdateState::Failed || status.state == UpdateState::Ready);
    m_ui->updateReason->setText(showReason ? status.error : QString());
    m_ui->updateReason->setVisible(showReason);
    m_ui->updatePercent->setVisible(hasProgress);
    if (m_ui->downloading) {
        m_ui->updateProgress->setAccessibleName(tr("Update download progress"));
        refreshDownloadProgress();
    } else {
        m_ui->updateStatus->setText(text);
        m_ui->updateStatus->setAccessibleName(text);
    }
    m_ui->updateProgress->setVisible(hasProgress);
    const QString detail = status.state == UpdateState::Ready && m_ui->updates->installsOnQuit()
                               ? tr("Update %1 is ready. It will install after you quit and be "
                                    "available on your next launch")
                                     .arg(status.version)
                               : QString();
    m_ui->updateStatus->setToolTip(showReason ? status.error : detail);
    m_ui->updateStatus->setAccessibleDescription(m_ui->updateStatus->toolTip());
    const auto setActionState = [this](AdButton* button, bool visible, bool enabled) {
        // Keep Tab navigation at the update status. Hiding or disabling a focused
        // button would otherwise advance focus to the website link.
        if ((!visible || !enabled) && button->hasFocus()) {
            m_ui->updateStatus->setFocus(Qt::OtherFocusReason);
        }
        button->setVisible(visible);
        button->setEnabled(enabled);
    };
    const bool canCheck = m_ui->updates->canCheck();
    m_ui->updateCheck->setToolTip(checkAction);
    m_ui->updateCheck->setAccessibleName(checkAction);
    setActionState(m_ui->updateCheck, !storeManaged && status.state == UpdateState::Available,
                   canCheck);
    m_ui->updateAction->setText(m_ui->compactActions ? compactAction : action);
    m_ui->updateAction->setAccessibleName(action);
    m_ui->updateAction->setIconRef(actionIcon);
    const bool primaryAction =
        status.state == UpdateState::Available || status.state == UpdateState::Ready;
    m_ui->updateAction->setButtonStyle(primaryAction ? AdButton::ButtonStyle::Solid
                                                     : AdButton::ButtonStyle::Outline);
    m_ui->updateAction->setAccentRole(primaryAction ? AdButton::AccentRole::Primary
                                                    : AdButton::AccentRole::Neutral);
    // A helper launch failure also reports Unavailable, but can be retried manually.
    const bool checkState = status.state == UpdateState::Idle ||
                            status.state == UpdateState::Failed ||
                            (status.state == UpdateState::Unavailable && !status.error.isEmpty());
    const bool showAction = storeManaged || primaryAction || (checkState && canCheck);
    setActionState(m_ui->updateAction, showAction, showAction);
    m_ui->updateAction->setToolTip(storeManaged
                                       ? QStringLiteral("ms-windows-store://downloadsandupdates")
                                       : (m_ui->compactActions ? action : QString()));
    const auto cancel = tr("Cancel download");
    m_ui->updateCancel->setText(m_ui->compactActions ? tr("Cancel") : cancel);
    m_ui->updateCancel->setAccessibleName(cancel);
    m_ui->updateCancel->setToolTip(m_ui->compactActions ? cancel : QString());
    const bool cancelable = m_ui->downloading && m_ui->updates->canCancel();
    setActionState(m_ui->updateCancel, cancelable, true);
    m_ui->updateActionRow->setVisible(cancelable || showAction);
}

void AboutPageWidget::refreshDownloadProgress() {
    const auto& status = m_ui->updates->status();
    const bool known = status.total > 0;
    const qint64 bytes = known ? std::clamp(status.received, qint64{0}, status.total) : 0;
    constexpr qint64 bytesPerMB = 1024 * 1024;
    const auto received = bytes / bytesPerMB;
    const auto total = status.total / bytesPerMB;
    const QString description = total > 0 ? tr("Downloading %1 of %2 MB").arg(received).arg(total)
                                          : tr("Downloading update…");
    // Keep the readout on one line as the total becomes known and the digit count grows.
    const QString text =
        (m_ui->compactActions || total >= 1000)
            ? (total > 0 ? tr("%1 / %2 MB").arg(received).arg(total) : tr("Downloading…"))
            : description;
    if (text != m_ui->updateStatus->text()) {
        m_ui->updateStatus->setText(text);
    }
    if (description != m_ui->updateStatus->accessibleName()) {
        m_ui->updateStatus->setAccessibleName(description);
    }
    if (known) {
        m_ui->updateProgress->setPercent(100.0 * static_cast<double>(bytes) /
                                         static_cast<double>(status.total));
        m_ui->updatePercent->setText(m_ui->updateProgress->formattedText());
    }
}

bool AboutPageWidget::event(QEvent* event) {
    if (m_ui && event->type() == QEvent::LanguageChange) {
        retranslateUi();
    } else if (m_ui && event->type() == QEvent::DevicePixelRatioChange) {
        applyTheme(m_ui->scheme);
    }
    return QWidget::event(event);
}

bool AboutPageWidget::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::Resize && watched == m_ui->container->scrollArea()->viewport()) {
        updateLayout();
    } else if (event->type() == QEvent::Enter || event->type() == QEvent::Leave) {
        if (auto* link = qobject_cast<AdButton*>(watched)) {
            link->setAccentRole(event->type() == QEvent::Enter ? AdButton::AccentRole::Primary
                                                               : AdButton::AccentRole::Neutral);
        }
    }
    return QWidget::eventFilter(watched, event);
}
