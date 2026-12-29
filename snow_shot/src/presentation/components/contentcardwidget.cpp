#include "snow_shot/presentation/components/contentcardwidget.h"

#include "snow_shot/app/editionfeatures.h"

#include "snow_shot/presentation/components/aboutpagewidget.h"
#if !SNOW_SHOT_EDITION_MINI
#include "snow_shot/presentation/components/accountpagewidget.h"
#include "snow_shot/app/accountsessionservice.h"
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
#include "snow_shot/presentation/components/translationpagewidget.h"
#endif
#include "snow_shot/presentation/components/settingspagewidget.h"
#include "snow_shot/presentation/components/screenshothistorypagewidget.h"
#include "snow_shot/presentation/components/pinnedwindowmanagementpagewidget.h"
#include "snow_shot/presentation/settings/settingsregistry.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/presentation/styles/mainwindowcomponenttoken.h"
#include "snow_shot/presentation/styles/thememanager.h"

#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QEvent>
#include <QPainter>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

ContentCardWidget::ContentCardWidget(
    const snow_shot::presentation::settings::SettingsRegistry& registry,
    snow_shot::presentation::settings::SettingsRuntimeSession& runtimeSession, QWidget* parent,
    SnowShotApiClient* translationClient)
    : QFrame(parent), m_registry(registry), m_runtimeSession(runtimeSession),
      m_translationClient(translationClient),
      m_colorScheme(snow_shot::presentation::styles::ThemeManager::instance().themeColorScheme()),
      m_backgroundBrush(m_colorScheme.map.colorBgContainer) {
    setFrameShape(QFrame::NoFrame);
    setLineWidth(0);
    setAutoFillBackground(false);

    auto* cardLayout = new QVBoxLayout(this);
    cardLayout->setContentsMargins(0, 0, 0, 0);
    cardLayout->setSpacing(0);

#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
    auto& applicationStorage = snow_shot::storage::ApplicationStorage::instance();
    if (!applicationStorage.isInitialized()) {
        static_cast<void>(applicationStorage.initialize());
    }
    connect(&applicationStorage.configuration(),
            &snow_shot::storage::ConfigurationStore::valuesCommitted, this,
            [this](snow_shot::storage::ConfigurationWriteOrigin origin, const auto&,
                   const auto& values) {
                if (origin != snow_shot::storage::ConfigurationWriteOrigin::Remote &&
                    values.contains(QStringLiteral("extended_features/translation_page_enabled")) &&
                    m_currentLocation.pageId == QStringLiteral("translation") &&
                    !snow_shot::storage::ExtendedFeaturesSettings().translationPageEnabled()) {
                    navigateTo({QStringLiteral("text-recognition-translation"),
                                QStringLiteral("translation"),
                                {}});
                }
            });

#endif
    const auto& themeManager = snow_shot::presentation::styles::ThemeManager::instance();
    connect(&themeManager, &snow_shot::presentation::styles::ThemeManager::themeChanged, this,
            &ContentCardWidget::applyTheme);
}

ContentCardWidget::~ContentCardWidget() {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (auto* page = qobject_cast<TranslationPageWidget*>(m_activePage.data())) {
        page->deactivate();
    }
#endif
}

void ContentCardWidget::ensureInitialPage() {
    if (!m_activePage)
        navigateTo({m_registry.defaultLocation().pageId, {}, {}});
}

QString ContentCardWidget::currentRoute() const {
    const auto* page = m_registry.catalog().page(m_currentLocation.pageId);
    return page ? page->route : QString();
}

snow_shot::presentation::settings::SettingsLocation ContentCardWidget::currentLocation() const {
    return m_currentLocation;
}

QVector<snow_shot::presentation::settings::SettingsSectionSummary>
ContentCardWidget::currentSections() const {
    return m_registry.catalog().sectionSummaries(m_currentLocation.pageId);
}

void ContentCardWidget::setCurrentRoute(const QString& route) {
    const auto* page = m_registry.catalog().pageForRoute(route);
    navigateTo(page != nullptr
                   ? snow_shot::presentation::settings::SettingsLocation{page->id, {}, {}}
                   : snow_shot::presentation::settings::SettingsLocation{});
}

void ContentCardWidget::activateSection(const QString& sectionId) {
    navigateTo({m_currentLocation.pageId, sectionId, {}});
}

void ContentCardWidget::navigateTo(
    const snow_shot::presentation::settings::SettingsLocation& requested) {
    auto resolved = m_registry.catalog().resolveLocation(requested);
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES
    if (resolved.pageId == QStringLiteral("translation") &&
        !snow_shot::storage::ExtendedFeaturesSettings().translationPageEnabled()) {
        resolved = m_registry.catalog().resolveLocation(
            {QStringLiteral("text-recognition-translation"), QStringLiteral("translation"), {}});
    }
#endif
    const auto* pageDefinition = m_registry.catalog().page(resolved.pageId);
    if (!pageDefinition)
        return;

    const bool pageChanged = !m_activePage || m_currentLocation.pageId != resolved.pageId;
    if (pageChanged) {
        destroyActivePage();
        m_activePage = createPage(*pageDefinition);
        if (!m_activePage)
            return;
        updateHistoryBatchExportActions();
        layout()->addWidget(m_activePage);
    }

    m_currentLocation = resolved;
    if (pageChanged) {
        emit routeChanged(pageDefinition->route);
        emit sectionListChanged();
        m_activePage->show();
    }
    if (auto* page = qobject_cast<SettingsPageWidget*>(m_activePage.data())) {
        // Keep page-level navigation distinct from an explicit request for the first section.
        // The canonical location selects that section for the header, but the page-level request
        // must leave any introductory content above it visible.
        page->reveal(requested.pageId == resolved.pageId ? requested : resolved);
    }

    emit locationChanged(m_currentLocation);
}

void ContentCardWidget::trackHistoryBatchExport(QObject& session) {
    m_historyBatchExport = &session;
    connect(&session, &QObject::destroyed, this,
            &ContentCardWidget::updateHistoryBatchExportActions);
    updateHistoryBatchExportActions();
}

void ContentCardWidget::updateHistoryBatchExportActions() {
    const bool busy = !m_historyBatchExport.isNull();
    if (auto* page = qobject_cast<ScreenshotHistoryPageWidget*>(m_activePage.data()))
        page->setBatchExportBusy(busy);
    else if (auto* pinnedPage =
                 qobject_cast<PinnedWindowManagementPageWidget*>(m_activePage.data()))
        pinnedPage->setBatchExportBusy(busy);
}

QWidget* ContentCardWidget::createPage(
    const snow_shot::presentation::settings::SettingsPageDefinition& definition) {
    using snow_shot::presentation::settings::SettingsPageKind;
    switch (definition.kind) {
    case SettingsPageKind::ScreenshotHistory: {
        auto* historyPage = new ScreenshotHistoryPageWidget(this);
        connect(historyPage, &ScreenshotHistoryPageWidget::imageDragRequested, this,
                &ContentCardWidget::imageDragRequested);
        connect(historyPage, &ScreenshotHistoryPageWidget::batchExportRequested, this,
                &ContentCardWidget::historyBatchExportRequested);
        connect(historyPage, &ScreenshotHistoryPageWidget::editRequested, this,
                &ContentCardWidget::screenshotHistoryEditRequested);
        connect(historyPage, &ScreenshotHistoryPageWidget::pinRequested, this,
                &ContentCardWidget::screenshotHistoryPinRequested);
        connect(historyPage, &ScreenshotHistoryPageWidget::stitchImagesRequested, this,
                &ContentCardWidget::screenshotHistoryStitchImagesRequested);
        connect(historyPage, &ScreenshotHistoryPageWidget::splitRequested, this,
                &ContentCardWidget::screenshotHistorySplitRequested);
        connect(historyPage, &ScreenshotHistoryPageWidget::imageEditingRequested, this,
                &ContentCardWidget::screenshotHistoryImageEditingRequested);
        connect(historyPage, &ScreenshotHistoryPageWidget::imageCompressionRequested, this,
                &ContentCardWidget::screenshotHistoryImageCompressionRequested);
        return historyPage;
    }
    case SettingsPageKind::PinnedWindowManagement: {
        auto* pinnedPage = new PinnedWindowManagementPageWidget(this);
        connect(pinnedPage, &PinnedWindowManagementPageWidget::imageDragRequested, this,
                &ContentCardWidget::imageDragRequested);
        connect(pinnedPage, &PinnedWindowManagementPageWidget::batchExportRequested, this,
                &ContentCardWidget::historyBatchExportRequested);
        connect(pinnedPage, &PinnedWindowManagementPageWidget::stitchImagesRequested, this,
                &ContentCardWidget::pinnedWindowStitchImagesRequested);
        connect(pinnedPage, &PinnedWindowManagementPageWidget::splitRequested, this,
                &ContentCardWidget::pinnedWindowSplitRequested);
        connect(pinnedPage, &PinnedWindowManagementPageWidget::imageEditingRequested, this,
                &ContentCardWidget::pinnedWindowImageEditingRequested);
        connect(pinnedPage, &PinnedWindowManagementPageWidget::imageCompressionRequested, this,
                &ContentCardWidget::pinnedWindowImageCompressionRequested);
        return pinnedPage;
    }
    case SettingsPageKind::Translation: {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        auto* translationPage = new TranslationPageWidget(this, m_translationClient);
        connect(translationPage, &TranslationPageWidget::closeWindowRequested, this,
                &ContentCardWidget::closeWindowRequested);
        return translationPage;
#else
        return nullptr;
#endif
    }
    case SettingsPageKind::Account:
#if !SNOW_SHOT_EDITION_MINI
        return new AccountPageWidget(
            snow_shot::app::AccountSessionService::forClient(m_translationClient), this);
#else
        return nullptr;
#endif
    case SettingsPageKind::About:
        return new AboutPageWidget(this);
    case SettingsPageKind::GeneratedSettings: {
        auto* settingsPage =
            new SettingsPageWidget(m_registry, definition.id, m_runtimeSession, this);
        connect(settingsPage, &SettingsPageWidget::commandRequested, this,
                &ContentCardWidget::handleCommand);
        connect(settingsPage, &SettingsPageWidget::visibleSectionChanged, this,
                [this, settingsPage](const QString& sectionId) {
                    if (m_activePage != settingsPage || sectionId.isEmpty() ||
                        (m_currentLocation.sectionId == sectionId &&
                         m_currentLocation.itemId.isEmpty())) {
                        return;
                    }
                    m_currentLocation.sectionId = sectionId;
                    m_currentLocation.itemId.clear();
                    emit locationChanged(m_currentLocation);
                });
        return settingsPage;
    }
    }
    return nullptr;
}

void ContentCardWidget::destroyActivePage() {
    QWidget* page = m_activePage.data();
    if (!page)
        return;

    // Navigation can originate in a page's own signal handler. Stop forwarding
    // its commands now and let Qt destroy the subtree after that handler returns.
    m_activePage.clear();
    m_currentLocation = {};
    disconnect(page, nullptr, this, nullptr);
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (auto* translation = qobject_cast<TranslationPageWidget*>(page))
        translation->deactivate();
#endif
    page->hide();
    layout()->removeWidget(page);
    page->setParent(nullptr);
    page->deleteLater();
}

TranslationPageWidget* ContentCardWidget::translationPage() const {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    return qobject_cast<TranslationPageWidget*>(m_activePage.data());
#else
    return nullptr;
#endif
}

void ContentCardWidget::handleCommand(
    const snow_shot::presentation::settings::SettingsCommand& command) {
    switch (command.kind) {
    case snow_shot::presentation::settings::SettingsCommandKind::CaptureScreenshot:
        emit screenshotRequested();
        break;
    case snow_shot::presentation::settings::SettingsCommandKind::ExecuteQuickAction:
        emit quickActionRequested(command.shortcutAction);
        break;
    case snow_shot::presentation::settings::SettingsCommandKind::BeginGlobalMouseDrag:
        emit globalMouseDragRequested(command.globalMouseAction);
        break;
    case snow_shot::presentation::settings::SettingsCommandKind::Navigate:
        navigateTo(command.location);
        break;
    }
}

void ContentCardWidget::applyTheme(
    const snow_shot::presentation::styles::ThemeColorScheme& scheme) {
    m_colorScheme = scheme;
    updateBackgroundBrush();
    update();
}

void ContentCardWidget::setSkinMaskOpacity(qreal opacity) {
    const qreal normalized = std::isfinite(opacity) ? std::clamp(opacity, 0.0, 1.0) : 1.0;
    if (m_skinMaskOpacity == normalized) {
        return;
    }
    m_skinMaskOpacity = normalized;
    updateBackgroundBrush();
    update();
}

void ContentCardWidget::updateBackgroundBrush() {
    QColor background = m_colorScheme.map.colorBgContainer;
    if (m_skinMaskOpacity != 1.0) {
        background.setAlphaF(background.alphaF() * static_cast<float>(m_skinMaskOpacity));
    }
    m_backgroundBrush = QBrush(background);
}

void ContentCardWidget::changeEvent(QEvent* event) {
    QFrame::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        emit sectionListChanged();
    }
}

void ContentCardWidget::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const auto mainWindowMetric =
        snow_shot::presentation::styles::buildMainWindowComponentMetricToken(m_colorScheme);
    const QRectF cardRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    painter.setPen(Qt::NoPen);
    painter.setBrush(m_backgroundBrush);
    painter.drawRoundedRect(cardRect, static_cast<qreal>(mainWindowMetric.cardRadius),
                            static_cast<qreal>(mainWindowMetric.cardRadius));
}
