#include "window_close_shortcut_test_support.h"
#include "translation_test_support.h"
#include "snow_shot/network/snowshotapiclient.h"
#include "snow_shot/presentation/components/actionrow.h"
#include "snow_shot/presentation/components/contentcardwidget.h"
#include "snow_shot/presentation/components/maincontentheaderwidget.h"
#include "snow_shot/presentation/components/pinnedwindowmanagementpagewidget.h"
#include "snow_shot/presentation/components/settingspagewidget.h"
#include "snow_shot/presentation/components/sidebarwidget.h"
#include "snow_shot/presentation/components/titlebarwidget.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "icon_renderer.h"
#include <QPainter>
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/mainwindow.h"
#include "snow_shot/presentation/mainwindowskincontroller.h"
#include "snow_shot/presentation/mainwindowskinwidget.h"
#include "snow_shot/presentation/settings/settingsbackend.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/storage/settingsadapters.h"
#include "theme/theme_manager.h"
#include "widgets/button.h"
#include "widgets/checkbox.h"
#include "widgets/context_menu.h"
#include "widgets/message.h"
#include "widgets/modal.h"
#include "widgets/navigation_menu.h"
#include "widgets/scroll_area.h"
#include "widgets/select.h"
#include "widgets/slider.h"
#include "widgets/input_text_edit.h"
#include "snowimageqtcodec.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QImage>
#include <QElapsedTimer>
#include <QFile>
#include <QLinearGradient>
#include <QPixmap>
#include <QFontDatabase>
#include <QLabel>
#include <QMenu>
#include <QKeyEvent>
#include <QPointer>
#include <QPalette>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTemporaryDir>
#include <QThread>
#include <QTranslator>
#include <QWidget>

#include <cstdlib>
#include <algorithm>
#include <iostream>
#include <functional>

namespace settings = snow_shot::presentation::settings;
namespace styles = snow_shot::presentation::styles;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void flushEvents() {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
}

void requireSmoothTitles(QWidget& container, int expectedSize) {
    int titleCount = 0;
    for (const auto* label : container.findChildren<QLabel*>()) {
        if (label->text().isEmpty() || label->font().pixelSize() != expectedSize) {
            continue;
        }
        ++titleCount;
        require(label->font().hintingPreference() == QFont::PreferNoHinting,
                "large titles must inherit the main window's unhinted outline rendering");
    }
    require(titleCount > 0, "exercise actual large title labels, not just the window font");
}

void customTitleBarUsesPlatformWindowControls() {
    const auto scheme = styles::ThemeManager::instance().themeColorScheme();
    QWidget host;
    host.resize(360, 80);
    host.setWindowTitle(QStringLiteral("SnowShot"));
    TitleBarWidget titleBar(scheme.metricAlias, &host);
    titleBar.resize(host.width(), titleBar.height());
    host.show();
    flushEvents();

    auto* closeButton = titleBar.findChild<QAbstractButton*>(QStringLiteral("closeWindowButton"));
    auto* minimizeButton =
        titleBar.findChild<QAbstractButton*>(QStringLiteral("minimizeWindowButton"));
    auto* maximizeButton =
        titleBar.findChild<QAbstractButton*>(QStringLiteral("maximizeWindowButton"));
#ifdef Q_OS_MACOS
    require(closeButton == nullptr && minimizeButton == nullptr && maximizeButton == nullptr,
            "macOS must leave traffic-light rendering and interaction to AppKit");
#else
    require(closeButton != nullptr && minimizeButton != nullptr && maximizeButton != nullptr,
            "the custom title bar must own close, minimize, and maximize controls");
    require(minimizeButton->x() < maximizeButton->x() && maximizeButton->x() < closeButton->x(),
            "caption buttons must keep the Windows minimize/maximize/close order");
    require(minimizeButton->x() >= titleBar.width() / 2,
            "Windows caption buttons must stay right-aligned in the custom title bar");

#ifdef Q_OS_WIN
    require(titleBar.height() == 32, "Windows caption must use the standard 32 DIP height");
    auto* icon = titleBar.findChild<QLabel*>(QStringLiteral("windowSystemMenuIcon"));
    require(icon != nullptr && icon->geometry() == QRect(16, 8, 16, 16),
            "the 16 DIP app icon must have the standard leading inset and vertical alignment");
    require(!icon->pixmap().isNull(), "the caption must render the actual application icon");
    const QImage captionIcon = icon->pixmap().toImage();
    bool paintsWhiteBackdrop = false;
    for (int y = 0; y < captionIcon.height() && !paintsWhiteBackdrop; ++y) {
        for (int x = 0; x < captionIcon.width(); ++x) {
            const QColor pixel = captionIcon.pixelColor(x, y);
            if (pixel.alpha() >= 250 && pixel.red() >= 240 && pixel.green() >= 240 &&
                pixel.blue() >= 240) {
                paintsWhiteBackdrop = true;
                break;
            }
        }
    }
    require(!paintsWhiteBackdrop,
            "the caption icon must drop the application icon's white background");
    for (const auto* button : {minimizeButton, maximizeButton, closeButton}) {
        require(button->size() == QSize(46, 32) && button->y() == 0,
                "caption buttons must provide full-height 46 DIP targets");
    }
    require(closeButton->geometry().right() == titleBar.width() - 1 &&
                minimizeButton->geometry().right() + 1 == maximizeButton->x() &&
                maximizeButton->geometry().right() + 1 == closeButton->x(),
            "caption buttons must touch each other and the right window edge");
    const QImage maximizeImage = maximizeButton->grab().toImage();
#endif
    const QString maximizeText = maximizeButton->accessibleName();
    titleBar.setMaximized(true);
    require(!maximizeButton->accessibleName().isEmpty() &&
                maximizeButton->accessibleName() != maximizeText,
            "the maximize control must expose its restore action while maximized");
#ifdef Q_OS_WIN
    require(maximizeButton->grab().toImage() != maximizeImage,
            "maximizing must change the visible glyph to overlapping restore windows");
#endif
    titleBar.setMaximized(false);
    require(maximizeButton->accessibleName() == maximizeText,
            "the maximize control must restore its maximize action in the normal state");
#ifdef Q_OS_WIN
    require(maximizeButton->grab().toImage() == maximizeImage,
            "restoring must recover the original maximize glyph");
    for (const auto appearance : {styles::ThemeAppearance::Light, styles::ThemeAppearance::Dark}) {
        styles::ThemeManager::instance().setThemeAppearance(appearance);
        flushEvents();
        closeButton->setDown(true);
        require(closeButton->grab().toImage().pixelColor(0, 0) == QColor(196, 43, 28),
                "close pressed state must fill the entire button red in both themes");
        closeButton->setDown(false);
        const QImage minimize = minimizeButton->grab().toImage();
        const QColor buttonBackground = minimize.pixelColor(0, 0);
        const auto currentScheme = styles::ThemeManager::instance().themeColorScheme();
        const QColor ink = host.isActiveWindow() ? currentScheme.map.colorText
                                                 : currentScheme.map.colorTextTertiary;
        QImage solid(1, 1, QImage::Format_ARGB32_Premultiplied);
        solid.fill(buttonBackground);
        {
            QPainter painter(&solid);
            painter.fillRect(solid.rect(), ink);
        }
        const QColor solidInk = solid.pixelColor(0, 0);
        // The straight minimize stroke must consist entirely of solid physical
        // pixels, even when the window is rendered at a fractional display scale.
        for (int y = 0; y < minimize.height(); ++y) {
            for (int x = 0; x < minimize.width(); ++x) {
                const QColor pixel = minimize.pixelColor(x, y);
                require(pixel == buttonBackground || pixel == solidInk,
                        "caption strokes must not acquire blurred fractional-pixel edges");
            }
        }
        const auto normal = titleBar.grab().toImage();
        const qreal scale = normal.devicePixelRatio();
        const QColor background = titleBar.palette().color(QPalette::Window);
        adqt::icons::IconRenderRequest wordmarkRequest;
        const int logoHeight = std::clamp(scheme.metricAlias.fontSizeSM, 10, 14);
        wordmarkRequest.logicalSize = QSize(qRound(logoHeight * 100.0 / 17.0), logoHeight);
        wordmarkRequest.devicePixelRatio = scale;
        const auto wordmark = adqt::icons::renderIconPixmap(
            snow_shot::presentation::icons::custom::brand::SnowShotLogo(
                adqt::icons::IconColors::primary(ink)),
            wordmarkRequest);
        QImage expected(wordmark.size(), QImage::Format_ARGB32_Premultiplied);
        expected.setDevicePixelRatio(scale);
        expected.fill(background);
        {
            QPainter painter(&expected);
            painter.drawPixmap(0, 0, wordmark);
        }
        const int wordmarkX = icon->x() + icon->width() + 10;
        const QRect wordmarkRect(qRound(wordmarkX * scale),
                                 qRound((titleBar.height() * scale - wordmark.height()) / 2.0),
                                 wordmark.width(), wordmark.height());
        require(normal.copy(wordmarkRect).convertToFormat(expected.format()) == expected,
                "the original SVG wordmark must start 10 DIP after the app icon");
        bool hasCaptionText = false;
        for (int y = 8; y < 24; ++y) {
            for (int x = wordmarkX; x < 110; ++x) {
                hasCaptionText |=
                    normal.pixelColor(qRound(x * scale), qRound(y * scale)) != background;
            }
        }
        require(hasCaptionText, "the original wordmark must be rendered next to the left icon");
        const QString renderDir = qEnvironmentVariable("SNOW_TITLEBAR_RENDER_DIR");
        if (!renderDir.isEmpty()) {
            QDir().mkpath(renderDir);
            require(
                normal.save(QDir(renderDir).filePath(appearance == styles::ThemeAppearance::Light
                                                         ? QStringLiteral("titlebar-light.png")
                                                         : QStringLiteral("titlebar-dark.png"))),
                "save requested title-bar visual review images");
        }
    }
    host.setWindowTitle(QString(200, QLatin1Char('W')));
    titleBar.resize(240, titleBar.height());
    flushEvents();
    require(closeButton->geometry().right() == titleBar.width() - 1 &&
                minimizeButton->x() == titleBar.width() - 138,
            "a long caption must not displace or shrink the window controls");
    titleBar.grab();
#endif
#endif
}

#ifdef Q_OS_WIN
void modalWindowSizeIconsMatchMainTitleBar() {
    QWidget host;
    host.resize(360, 80);
    TitleBarWidget titleBar(styles::ThemeManager::instance().themeColorScheme().metricAlias, &host);
    titleBar.resize(host.width(), titleBar.height());
    host.show();
    auto* mainButton = titleBar.findChild<QAbstractButton*>(QStringLiteral("maximizeWindowButton"));
    require(mainButton != nullptr, "main caption exposes its size control");

    adqt::widgets::AdModal modal(nullptr, adqt::widgets::AdModal::WindowTitleBar::Platform);
    modal.setMode(adqt::widgets::AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowResizable(true);
    modal.setWindowAlwaysOnTopButtonVisible(true);
    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowMaximizeButtonVisible(true);
    auto* content = new QWidget;
    modal.setContentWidget(content);
    modal.open();
    flushEvents();
    auto* surface = content->window();
    auto* modalButton = surface->findChild<QAbstractButton*>(QStringLiteral("ad-modal-maximize"));
    require(modalButton != nullptr, "collage-style window exposes its size control");
    auto* pin = surface->findChild<QAbstractButton*>(QStringLiteral("ad-modal-always-on-top"));
    auto* minimize = surface->findChild<QAbstractButton*>(QStringLiteral("ad-modal-minimize"));
    require(pin && minimize && pin->isVisible() && minimize->isVisible() &&
                pin->geometry().right() + 1 == minimize->x() &&
                minimize->geometry().right() + 1 == modalButton->x() &&
                modalButton->size() == mainButton->size(),
            "the modal pin sits immediately before the full-size caption buttons");

    // Compare the visible silhouettes, independent of each header's background,
    // foreground color, button dimensions, and active-window state.
    const auto silhouette = [](QAbstractButton* button) {
        const QImage pixels = button->grab().toImage();
        const QColor background = pixels.pixelColor(0, 0);
        const auto contrast = [&](int x, int y) {
            const QColor pixel = pixels.pixelColor(x, y);
            return std::max({std::abs(pixel.red() - background.red()),
                             std::abs(pixel.green() - background.green()),
                             std::abs(pixel.blue() - background.blue())});
        };
        int maximum = 0;
        for (int y = 0; y < pixels.height(); ++y)
            for (int x = 0; x < pixels.width(); ++x)
                maximum = std::max(maximum, contrast(x, y));
        require(maximum > 0, "window size glyph must be visible");
        QImage mask(pixels.size(), QImage::Format_RGB32);
        mask.fill(Qt::white);
        QRect bounds;
        for (int y = 0; y < pixels.height(); ++y) {
            for (int x = 0; x < pixels.width(); ++x) {
                if (contrast(x, y) > maximum / 2) {
                    mask.setPixelColor(x, y, Qt::black);
                    bounds |= QRect(x, y, 1, 1);
                }
            }
        }
        return mask.copy(bounds);
    };

    for (const auto appearance : {styles::ThemeAppearance::Light, styles::ThemeAppearance::Dark}) {
        styles::ThemeManager::instance().setThemeAppearance(appearance);
        flushEvents();
        QImage maximize;
        for (const bool maximized : {false, true, false}) {
            titleBar.setMaximized(maximized);
            if (surface->isMaximized() != maximized)
                modalButton->click();
            flushEvents();
            require(surface->isMaximized() == maximized,
                    "modal caption click must toggle maximize and restore");
            const QImage mainGlyph = silhouette(mainButton);
            require(silhouette(modalButton) == mainGlyph,
                    "modal maximize and restore glyphs must match the main interface");
            if (maximized)
                require(mainGlyph != maximize, "restore must show overlapping windows");
            else
                maximize = mainGlyph;
        }
    }
    modal.close();
    styles::ThemeManager::instance().setThemeAppearance(styles::ThemeAppearance::Light);
}
#endif

void titleBarBackgroundMatchesNavigationMenu() {
    auto& themeManager = styles::ThemeManager::instance();
    themeManager.setThemeAppearance(styles::ThemeAppearance::Light);

    QWidget host;
    host.resize(360, 80);
    TitleBarWidget titleBar(themeManager.themeColorScheme().metricAlias, &host);
    titleBar.resize(host.width(), titleBar.height());
    host.show();
    flushEvents();

    const auto lightMenuColors = adqt::widgets::AdNavigationMenu::resolveColorTokens(&titleBar);
    require(titleBar.autoFillBackground() &&
                titleBar.palette().color(QPalette::Window) == lightMenuColors.itemBackground &&
                lightMenuColors.itemBackground ==
                    themeManager.themeColorScheme().map.colorBgContainer,
            "the light title bar must use the navigation menu item background");

    themeManager.setThemeAppearance(styles::ThemeAppearance::Dark);
    flushEvents();
    const auto darkMenuColors = adqt::widgets::AdNavigationMenu::resolveColorTokens(&titleBar);
    require(titleBar.palette().color(QPalette::Window) == darkMenuColors.itemBackground &&
                darkMenuColors.itemBackground !=
                    themeManager.themeColorScheme().map.colorBgContainer,
            "the dark title bar must use the navigation menu item background");

    themeManager.setThemeAppearance(styles::ThemeAppearance::Light);
    flushEvents();
    require(titleBar.palette().color(QPalette::Window) ==
                adqt::widgets::AdNavigationMenu::resolveColorTokens(&titleBar).itemBackground,
            "returning to the light theme must restore the navigation menu item background");
}

void skinMasksCompositeOnceAndSurviveThemeChanges() {
    const auto& registry = settings::builtInSettingsRegistry();
    auto& themeManager = styles::ThemeManager::instance();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    const QColor base(40, 80, 160);
    QWidget host;
    host.resize(900, 560);
    QPalette hostPalette = host.palette();
    hostPalette.setColor(QPalette::Window, base);
    host.setPalette(hostPalette);
    host.setAutoFillBackground(true);
    TitleBarWidget titleBar(themeManager.themeColorScheme().metricAlias, &host);
    titleBar.resize(host.width(), titleBar.height());
    SidebarWidget sidebar(registry, &host);
    sidebar.setGeometry(0, 50, 220, 500);
    MainContentHeaderWidget header(themeManager.themeColorScheme().metricAlias, &host);
    header.setSections(registry.catalog().sectionSummaries(QStringLiteral("global-hotkeys")),
                       registry.defaultLocation().sectionId);
    header.setGeometry(230, 50, 650, 90);
    ContentCardWidget card(registry, session, &host);
    card.setGeometry(230, 150, 650, 400);
    card.ensureInitialPage();
    host.show();
    flushEvents();

    const auto composite = [&base](QColor mask, qreal opacity) {
        QImage image(1, 1, QImage::Format_ARGB32_Premultiplied);
        image.fill(base);
        mask.setAlphaF(mask.alphaF() * static_cast<float>(opacity));
        QPainter painter(&image);
        painter.fillRect(image.rect(), mask);
        painter.end();
        return image.pixelColor(0, 0);
    };
    for (const auto appearance : {styles::ThemeAppearance::Light, styles::ThemeAppearance::Dark}) {
        // Set the mask before changing theme so the theme event must preserve it.
        titleBar.setSkinMaskOpacity(0.5);
        sidebar.setSkinMaskOpacity(0.5);
        header.setSkinMaskOpacity(0.5);
        card.setSkinMaskOpacity(0.5);
        themeManager.setThemeAppearance(appearance);
        flushEvents();
        const QColor navigation =
            adqt::widgets::AdNavigationMenu::resolveColorTokens(&sidebar).itemBackground;
        const QColor container = themeManager.themeColorScheme().map.colorBgContainer;
        for (const qreal opacity : {0.5, 0.0, 1.0}) {
            titleBar.setSkinMaskOpacity(opacity);
            sidebar.setSkinMaskOpacity(opacity);
            header.setSkinMaskOpacity(opacity);
            card.setSkinMaskOpacity(opacity);
            flushEvents();
            const QImage rendered = host.grab().toImage();
            const qreal scale = rendered.devicePixelRatio();
            const auto sample = [&rendered, scale](const QWidget& widget, const QPoint& point) {
                const QPoint hostPoint = widget.pos() + point;
                return rendered.pixelColor(qRound(hostPoint.x() * scale),
                                           qRound(hostPoint.y() * scale));
            };
            require(sample(titleBar, QPoint(2, 2)) == composite(navigation, opacity),
                    "the title-bar mask must blend the theme surface once over the skin");
            require(sample(sidebar, QPoint(2, 2)) == composite(navigation, opacity),
                    "navigation menu and scroll viewport must not duplicate the sidebar mask");
            require(sample(sidebar, QPoint(2, sidebar.height() - 10)) ==
                        composite(navigation, opacity),
                    "the collapse trigger must share the sidebar's single mask");
            require(sample(header, QPoint(2, 2)) == composite(container, opacity),
                    "the header must retain its mask through theme changes");
            require(sample(card, QPoint(8, 40)) == composite(container, opacity),
                    "the page card must blend one container mask over the skin");
            require(sidebar.palette().color(QPalette::Base).alpha() == 255 &&
                        titleBar.palette().color(QPalette::Base).alpha() == 255 &&
                        header.palette().color(QPalette::Base).alpha() == 255,
                    "skin masks must not make inherited control base colors translucent");
        }
        require(sidebar.findChild<adqt::widgets::AdNavigationMenu*>()
                        ->resolvedColorTokens()
                        .itemBackground == navigation,
                "clearing a skin mask must restore the original navigation tokens");
    }
    themeManager.setThemeAppearance(styles::ThemeAppearance::Light);
}

void sidebarLayoutIsFinalAtFirstShow() {
    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    const auto metric = styles::ThemeManager::instance().themeColorScheme().metricAlias;
    snow_shot::storage::InterfaceSettings preferences;

    for (bool collapsed : {false, true}) {
        preferences.setSidebarCollapsed(collapsed);
        MainWindow window(registry, session);
        auto* sidebar = window.findChild<SidebarWidget*>();
        require(sidebar && sidebar->isCollapsed() == collapsed, "restore sidebar before showing");
        auto* scroll = sidebar->findChild<adqt::widgets::AdScrollArea*>();
        auto* search =
            sidebar->findChild<QWidget*>(collapsed ? QStringLiteral("sidebarSearchButton")
                                                   : QStringLiteral("globalTopSearchBar"));
        auto* trigger = sidebar->findChild<QWidget*>(QStringLiteral("sidebarCollapseTrigger"));
        require(scroll && search && trigger, "sidebar must contain search, navigation and trigger");

        // Windows may paint synchronously inside show(), before posted layout requests run.
        window.show();
        const QPoint searchPosition = search->mapTo(sidebar, QPoint());
        const QRect navigation = scroll->geometry();
        const QRect triggerRect = trigger->geometry();
        require(search->isVisible() && searchPosition.y() == metric.paddingXS &&
                    navigation.top() == searchPosition.y() + search->height() + metric.paddingXXS &&
                    navigation.width() == sidebar->width() &&
                    navigation.bottom() + 1 == triggerRect.top() &&
                    triggerRect.bottom() == sidebar->contentsRect().bottom(),
                "first show must reserve space for only the active search control and its margins");
        flushEvents();
        require(search->mapTo(sidebar, QPoint()) == searchPosition &&
                    scroll->geometry() == navigation && trigger->geometry() == triggerRect,
                "processing posted layouts must not move the visible sidebar controls");
    }
    preferences.setSidebarCollapsed(false);
}

void firstShowUsesOnlyTheRequestedPage() {
    class FilterTranslator final : public QTranslator {
      public:
        QString translate(const char*, const char* source, const char*, int) const override {
            if (QLatin1StringView(source) == "All sources")
                ++lookups;
            return {};
        }
        mutable int lookups = 0;
    };

    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    int syncChecks = 0;
    QObject::connect(&session, &settings::SettingsRuntimeSession::cloudSettingsSyncCheckRequested,
                     &session, [&] { ++syncChecks; });
    for (const auto& pageId :
         {QStringLiteral("screenshot-history"), QStringLiteral("pin-to-screen-management"),
          QStringLiteral("about")}) {
        MainWindow window(registry, session);
        auto* card = window.findChild<ContentCardWidget*>();
        auto* sidebar = window.findChild<SidebarWidget*>();
        auto* header = window.findChild<MainContentHeaderWidget*>();
        require(card && sidebar && header && card->currentLocation().isEmpty() &&
                    card->currentRoute().isEmpty() && !card->findChild<SettingsPageWidget*>(),
                "constructing the window must leave the first destination open");
        int navigations = 0;
        QObject::connect(card, &ContentCardWidget::routeChanged, &window, [&] { ++navigations; });
        QObject::connect(&window, &MainWindow::aboutToShowAndActivate, &window, [&] {
            require(card->currentLocation().pageId == pageId &&
                        sidebar->currentRoute() == registry.catalog().page(pageId)->route &&
                        header->isHidden(),
                    "the requested page and sidebar must be ready before activation");
        });
        if (pageId == u"screenshot-history")
            window.showScreenshotHistory();
        else if (pageId == u"pin-to-screen-management")
            window.showPinToScreenManagement();
        else
            window.showAbout();
        flushEvents();
        window.hide();
        window.showAndActivate();
        flushEvents();
        require(navigations == 1 && syncChecks == 0 && !card->findChild<SettingsPageWidget*>(),
                "show and reactivation must skip the unrelated settings page and sync check");
        if (pageId != u"about") {
            FilterTranslator translator;
            require(QCoreApplication::installTranslator(&translator), "install filter translator");
            QEvent languageChange(QEvent::LanguageChange);
            QApplication::sendEvent(&window, &languageChange);
            require(translator.lookups == 1, "the active page translates its filters exactly once");
            QCoreApplication::removeTranslator(&translator);
        }
    }

    {
        MainWindow activated(registry, session);
        bool ready = false;
        QObject::connect(&activated, &MainWindow::aboutToShowAndActivate, &activated, [&] {
            auto* card = activated.findChild<ContentCardWidget*>();
            auto* header = activated.findChild<MainContentHeaderWidget*>();
            ready = card && header &&
                    card->currentLocation().pageId == registry.defaultLocation().pageId &&
                    card->currentLocation().itemId.isEmpty() &&
                    header->currentSection() == registry.defaultLocation().sectionId;
        });
        activated.showAndActivate();
        require(ready, "default navigation must finish before the activation notification");
    }

    MainWindow window(registry, session);
    auto* card = window.findChild<ContentCardWidget*>();
    auto* header = window.findChild<MainContentHeaderWidget*>();
    auto* sidebar = window.findChild<SidebarWidget*>();
    require(card && header && sidebar, "the main window must expose its navigation widgets");
    window.show();
    const QSize firstSize = card->size();
    flushEvents();
    require(card->size() == firstSize, "the first layout must already include the section header");
    require(card->currentLocation().pageId == registry.defaultLocation().pageId &&
                sidebar->currentRoute() == card->currentRoute() && header->isVisible() &&
                header->currentSection() == registry.defaultLocation().sectionId,
            "a generic first show must select the default page and section");

    const auto sections = card->currentSections();
    require(sections.size() > 2, "the default page has multiple sections");
    const auto sectionId = sections.at(2).id;
    card->activateSection(sectionId);
    flushEvents();
    QEvent languageChange(QEvent::LanguageChange);
    QApplication::sendEvent(&window, &languageChange);
    flushEvents();
    require(card->currentLocation().sectionId == sectionId && header->currentSection() == sectionId,
            "retranslating a page must preserve its active section and tab");

    QPointer<SettingsPageWidget> retiring = card->findChild<SettingsPageWidget*>();
    require(retiring, "the active settings page should own navigation until it is replaced");
    settings::SettingsCommand command;
    command.location.pageId = QStringLiteral("about");
    retiring->commandRequested(command);
    require(retiring && !retiring->isVisible() && !card->findChild<SettingsPageWidget*>(),
            "a page may navigate away during its own signal and leave the layout immediately");
    command.location.pageId = QStringLiteral("general");
    retiring->commandRequested(command);
    require(card->currentLocation().pageId == QStringLiteral("about"),
            "a retiring page cannot navigate the new page");
    flushEvents();
    require(retiring.isNull(), "navigation releases the old page on the next event loop");
}

void mainWindowTitlesKeepSmoothRendering() {
    const QFont applicationFont = QApplication::font();
    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    MainWindow window(registry, session);
    window.show();
    flushEvents();
    require(window.findChild<QWidget*>(QStringLiteral("titleBarBottomShadow")) != nullptr,
            "the main window retains its title-bar separator shadow");
#ifdef Q_OS_MACOS
    auto* titleBar = window.findChild<TitleBarWidget*>();
    require(titleBar != nullptr,
            "macOS must place native traffic lights over SnowShot's in-content title bar");
    require(window.windowFlags().testFlag(Qt::ExpandedClientAreaHint) &&
                window.windowFlags().testFlag(Qt::NoTitleBarBackgroundHint) &&
                window.testAttribute(Qt::WA_LayoutOnEntireRect),
            "macOS must expand SnowShot's layout into the transparent native title-bar area");
    require(titleBar->findChildren<QAbstractButton*>().isEmpty(),
            "the macOS main title bar leaves the window controls to AppKit");
    adqt::widgets::AdModal modal(&window, adqt::widgets::AdModal::WindowTitleBar::Platform);
    modal.setMode(adqt::widgets::AdModal::Mode::Window);
    modal.setContentWidget(new QWidget);
    modal.open();
    auto* caption =
        modal.contentWidget()->window()->findChild<QWidget*>(QStringLiteral("ad-modal-header"));
    require(caption != nullptr, "the dialog must expose a platform caption");
    for (auto preset : {styles::ThemePreset::Compact, styles::ThemePreset::Default}) {
        auto& themes = styles::ThemeManager::instance();
        themes.setThemePreset(preset);
        flushEvents();
        require(caption->mapTo(caption->window(), QPoint()).y() ==
                    titleBar->mapTo(&window, QPoint()).y(),
                "main and dialog captions must start at the same offset from the window top");
        require(titleBar->height() == themes.themeColorScheme().metricAlias.controlHeight &&
                    caption->height() == titleBar->height(),
                "main and dialog title bars must follow the same theme height");
    }
    modal.close();
#else
    auto* titleBar = window.findChild<TitleBarWidget*>();
    require(titleBar != nullptr, "non-macOS windows must retain the existing custom title bar");
    require(titleBar->maximizeButton() != nullptr,
            "the custom main-window title bar must expose a maximize control");
    titleBar->maximizeButton()->click();
    flushEvents();
    require(window.isMaximized(), "the maximize title-bar control must maximize the main window");
    titleBar->maximizeButton()->click();
    flushEvents();
    require(!window.isMaximized(), "the maximize title-bar control must restore the main window");
#endif
    auto* card = window.findChild<ContentCardWidget*>();
    require(card != nullptr, "main window content exists");
    const QString shortcutRoute = card->currentRoute();
    require(!card->findChildren<ActionRow*>().isEmpty(), "default route contains shortcut buttons");

    for (auto appearance : {styles::ThemeAppearance::Light, styles::ThemeAppearance::Dark}) {
        styles::ThemeManager::instance().setThemeAppearance(appearance);
        for (bool settingsPage : {false, true, false}) {
            if (settingsPage) {
                window.showGeneralSettings();
            } else {
                card->setCurrentRoute(shortcutRoute);
            }
            flushEvents();
            const int titleSize =
                styles::ThemeManager::instance().themeColorScheme().metricAlias.fontSizeLG;
            requireSmoothTitles(*card, titleSize);
            QEvent languageChange(QEvent::LanguageChange);
            QApplication::sendEvent(&window, &languageChange);
            QEvent dpiChange(QEvent::DevicePixelRatioChange);
            QApplication::sendEvent(&window, &dpiChange);
            flushEvents();
            requireSmoothTitles(*card, titleSize);
        }
    }
    require(QApplication::font() == applicationFont,
            "main window typography must not change the application font for other windows");
    QStringList families = QFontDatabase::families();
    families.removeAll(applicationFont.family());
    require(!families.isEmpty(), "font change fixture needs an installed alternative family");
    const QString family = families.first();
    require(styles::ThemeManager::instance().setAppFontFamily(family),
            "apply a new interface family");
    flushEvents();
    require(window.font().family() == family, "existing main window follows app font changes");
    for (const auto* label : card->findChildren<QLabel*>()) {
        require(label->font().family() == family,
                "existing main window labels follow app font changes");
    }
    require(styles::ThemeManager::instance().setAppFontFamily(QString()), "restore system font");
    flushEvents();
    require(window.font().family() == applicationFont.family(),
            "main window restores the platform family");
}

void mainWindowFontSizeUpdates() {
    auto& themeManager = styles::ThemeManager::instance();
    const QFont originalFont = QApplication::font();
    const int originalFontSize = themeManager.appFontSize();
    const int originalTitleSize = themeManager.themeColorScheme().metricAlias.fontSizeLG;
    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    MainWindow window(registry, session);
    window.showLocation({QStringLiteral("general-appearance"), QStringLiteral("general"), {}});
    window.show();
    flushEvents();
    auto* card = window.findChild<ContentCardWidget*>();
    auto* slider = window.findChild<adqt::widgets::AdSlider*>(settings::generatedObjectName(
        QStringLiteral("settings-control"), QStringLiteral("interface.app-font-size")));
    require(card && slider && slider->minimum() == 12 && slider->maximum() == 32,
            "the main window exposes the font size slider in Appearance");
    auto* valueLabel =
        slider->parentWidget()->findChild<QLabel*>(QStringLiteral("form-field-value"));
    require(valueLabel, "font size slider has a pixel size preview");
    const QString previews = qEnvironmentVariable("SNOW_SHOT_FONT_SIZE_PREVIEWS");
    if (!previews.isEmpty()) {
        require(QDir().mkpath(previews), "create the font size preview directory");
    }
    for (const int pixelSize : {12, 14, 21, 32, 14}) {
        require(themeManager.setAppFontSize(pixelSize), "change the live app font size");
        flushEvents();
        const int titleSize = themeManager.themeColorScheme().metricAlias.fontSizeLG;
        requireSmoothTitles(*card, titleSize);
        require((pixelSize == originalFontSize
                     ? titleSize == originalTitleSize
                     : (pixelSize > originalFontSize ? titleSize > originalTitleSize
                                                     : titleSize < originalTitleSize)) &&
                    slider->value() == pixelSize &&
                    valueLabel->text() == QStringLiteral("%1%2").arg(pixelSize).arg(
                                              QCoreApplication::translate("SettingsCatalog", "px")),
                "existing title fonts and slider state follow external font size changes");
        if (!previews.isEmpty()) {
            require(window.grab().save(
                        QDir(previews).filePath(QStringLiteral("font-size-%1.png").arg(pixelSize))),
                    "save a font size preview");
        }
    }
    require(QApplication::font() == originalFont, "restoring 14 pixels restores application font");
}

void mainWindowSkinIsContinuousAndRestoresTheme(const QString& previewDirectory) {
    namespace presentation = snow_shot::presentation;
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    auto& themeManager = styles::ThemeManager::instance();
    const auto previousAppearance = themeManager.themeColorScheme().appearance;
    const auto snapshot = configuration.snapshot();
    const auto savedTranslationPage =
        snapshot.value(QStringLiteral("extended_features/translation_page_enabled"));
    QMap<QString, QJsonValue> savedSkin;
    for (auto it = snapshot.cbegin(); it != snapshot.cend(); ++it) {
        if (it.key().startsWith(QStringLiteral("interface/skin_"))) {
            savedSkin.insert(it.key(), it.value());
        }
    }
    QTemporaryDir fixtureDirectory;
    require(fixtureDirectory.isValid(), "create the main-window skin fixture directory");
    QImage source(1200, 700, QImage::Format_ARGB32_Premultiplied);
    {
        QPainter painter(&source);
        QLinearGradient gradient(QPointF(0, 0), QPointF(source.width(), source.height()));
        gradient.setColorAt(0.0, QColor(245, 196, 164));
        gradient.setColorAt(0.45, QColor(112, 161, 209));
        gradient.setColorAt(1.0, QColor(73, 56, 117));
        painter.fillRect(source.rect(), gradient);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(237, 218, 187));
        painter.drawEllipse(QRectF(890, 80, 190, 190));
        painter.setBrush(QColor(177, 218, 231));
        painter.drawRoundedRect(QRectF(110, 110, 150, 450), 75, 75);
    }
    const QString fixturePath = fixtureDirectory.filePath(QStringLiteral("skin.png"));
    QFile fixture(fixturePath);
    require(fixture.open(QIODevice::WriteOnly), "open the main-window skin fixture");
    const QByteArray encoded = snow_shot::image_codec::encodePng(source);
    require(!encoded.isEmpty() && fixture.write(encoded) == encoded.size(),
            "write the main-window skin fixture");
    fixture.close();

    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    MainWindow window(registry, session);
    window.showScreenshotSettings();
    flushEvents();
    // Offscreen screens can constrain the initial show at fractional DPI.
    // Resize the visible window so these checks use the real 900 by 640 layout.
    window.resize(900, 640);
    flushEvents();
    auto* root = window.centralWidget();
    auto* titleBar = window.findChild<TitleBarWidget*>();
    auto* sidebar = window.findChild<SidebarWidget*>();
    auto* header = window.findChild<MainContentHeaderWidget*>();
    auto* card = window.findChild<ContentCardWidget*>();
    require(root && titleBar && sidebar && header && card,
            "exercise the actual main-window skin and surface hierarchy");
    require(root->metaObject() == &QWidget::staticMetaObject && root->autoFillBackground() &&
                window.findChild<presentation::MainWindowSkinWidget*>() == nullptr &&
                presentation::MainWindowSkinController::existingInstance() == nullptr,
            "an unset skin must use the original QWidget without any skin runtime or hooks");
    for (int step = 0; step < 12; ++step) {
        window.resize(900 + step, 640 + step);
        QEvent dprChange(QEvent::DevicePixelRatioChange);
        QApplication::sendEvent(root, &dprChange);
        flushEvents();
    }
    window.resize(900, 640);
    flushEvents();
    require(presentation::MainWindowSkinController::existingInstance() == nullptr &&
                window.findChild<presentation::MainWindowSkinWidget*>() == nullptr,
            "ordinary no-skin resize, DPI and paint events must never create a skin runtime");
    const QImage original = root->grab().toImage();
    const auto waitUntil = [](const std::function<bool()>& ready) {
        QElapsedTimer timer;
        timer.start();
        for (;;) {
            flushEvents();
            if (ready()) {
                return;
            }
            require(timer.elapsed() < 15000, "main-window skin preparation must complete");
            QThread::msleep(1);
        }
    };
    require(configuration.setValues({{QStringLiteral("interface/skin_opacity"), 0},
                                     {QStringLiteral("interface/skin_path"), fixturePath}}),
            "configure a persisted but invisible main-window skin");
    flushEvents();
    require(root->autoFillBackground() &&
                window.findChild<presentation::MainWindowSkinWidget*>() == nullptr &&
                presentation::MainWindowSkinController::existingInstance() == nullptr,
            "zero-opacity startup must keep the original widget without a skin runtime");
    require(configuration.setValue(QStringLiteral("interface/skin_path"), QString()),
            "clear the invisible startup fixture before enabling the normal skin");
    require(configuration.setValues(
                {{QStringLiteral("interface/skin_path"), fixturePath},
                 {QStringLiteral("interface/skin_display_mode"), QStringLiteral("overlay")},
                 {QStringLiteral("interface/skin_opacity"), 100},
                 {QStringLiteral("interface/skin_blur_level"), 0},
                 {QStringLiteral("interface/skin_mask_opacity"), 0}}),
            "configure the main-window skin fixture");
    waitUntil([&] {
        auto* skin = window.findChild<presentation::MainWindowSkinWidget*>();
        auto* controller = presentation::MainWindowSkinController::existingInstance();
        return skin && skin->skinActive() && controller && !controller->diagnostics().busy;
    });
    QPointer<presentation::MainWindowSkinController> controller =
        presentation::MainWindowSkinController::existingInstance();
    require(configuration.setValue(QStringLiteral("interface/skin_opacity"), 0),
            "disable the main-window skin without removing its saved path");
    waitUntil([&] { return controller && !controller->diagnostics().busy; });
    require(root->autoFillBackground() &&
                window.findChild<presentation::MainWindowSkinWidget*>() == nullptr &&
                controller->diagnostics().retainedBytes == 0 &&
                controller->diagnostics().executorCount == 0 &&
                controller->diagnostics().scratchRetainedBytes == 0,
            "zero opacity must restore the opaque widget path and release skin resources");
    require(configuration.setValue(QStringLiteral("interface/skin_opacity"), 100),
            "restore the skin on the existing main window");
    waitUntil([&] {
        auto* skin = window.findChild<presentation::MainWindowSkinWidget*>();
        return skin && skin->skinActive() && !controller->diagnostics().busy;
    });
    QPointer<presentation::MainWindowSkinWidget> retiringBackground =
        window.findChild<presentation::MainWindowSkinWidget*>();
    bool restoredDuringRemoval = false;
    QObject::connect(retiringBackground, &QObject::destroyed, &window, [&] {
        restoredDuringRemoval = true;
        require(configuration.setValue(QStringLiteral("interface/skin_opacity"), 100),
                "restore opacity synchronously while the old background is destroyed");
    });
    require(configuration.setValue(QStringLiteral("interface/skin_opacity"), 0),
            "remove the background with a synchronous opacity restoration listener");
    require(restoredDuringRemoval && retiringBackground.isNull() &&
                window.findChild<presentation::MainWindowSkinWidget*>() != nullptr,
            "background removal must preserve a replacement created by a synchronous listener");
    waitUntil([&] {
        auto* skin = window.findChild<presentation::MainWindowSkinWidget*>();
        return skin && skin->skinActive() && !controller->diagnostics().busy;
    });
    require(!root->autoFillBackground(),
            "reentrant opacity restoration must retain the active skin appearance");

    QPointer<MainWindow> closingWindow = new MainWindow(registry, session);
    closingWindow->showScreenshotSettings();
    waitUntil([&] {
        auto* skin = closingWindow->findChild<presentation::MainWindowSkinWidget*>();
        return skin && skin->skinActive() && !controller->diagnostics().busy;
    });
    auto* detachedBackground = closingWindow->findChild<presentation::MainWindowSkinWidget*>();
    // The callback deletes the window while its background is being destroyed.
    // Remove that background from the QObject child list before deleting its parent.
    detachedBackground->setParent(nullptr);
    QObject::connect(detachedBackground, &QObject::destroyed, closingWindow,
                     [&] { delete closingWindow.data(); });
    require(configuration.setValue(QStringLiteral("interface/skin_opacity"), 0),
            "remove a background whose destruction synchronously closes its window");
    require(closingWindow.isNull(),
            "background removal must stop safely when a listener deletes the main window");
    require(configuration.setValue(QStringLiteral("interface/skin_opacity"), 100),
            "restore the surviving main window after the receiver lifetime regression");
    waitUntil([&] {
        auto* skin = window.findChild<presentation::MainWindowSkinWidget*>();
        return skin && skin->skinActive() && !controller->diagnostics().busy;
    });
    struct SurfaceSample {
        QWidget* surface;
        QPoint point;
        bool navigation;
    };
    const SurfaceSample samples[] = {{titleBar, QPoint(2, 2), true},
                                     {sidebar, QPoint(2, 10), true},
                                     {sidebar, QPoint(2, sidebar->height() - 10), true},
                                     {header, QPoint(2, 10), false},
                                     {card, QPoint(8, 40), false}};
    const auto sample = [root](const QImage& image, const QWidget& surface, const QPoint& point) {
        const QPoint position = surface.mapTo(root, point);
        const qreal scale = image.devicePixelRatio();
        return image.pixelColor(qRound(position.x() * scale), qRound(position.y() * scale));
    };
    const auto closeColor = [](const QColor& actual, const QColor& expected) {
        return std::abs(actual.red() - expected.red()) <= 2 &&
               std::abs(actual.green() - expected.green()) <= 2 &&
               std::abs(actual.blue() - expected.blue()) <= 2 && actual.alpha() == expected.alpha();
    };
    const auto reference =
        presentation::prepareMainWindowSkin(source, root->size(), root->devicePixelRatioF(),
                                            presentation::MainWindowSkinDisplayMode::Overlay, 0);
    require(!reference.image.isNull(), "prepare the continuous main-window reference image");
    const auto paintCounts = controller->diagnostics();
    for (const auto appearance : {styles::ThemeAppearance::Light, styles::ThemeAppearance::Dark}) {
        themeManager.setThemeAppearance(appearance);
        for (const int mask : {0, 50, 100}) {
            require(configuration.setValue(QStringLiteral("interface/skin_mask_opacity"), mask),
                    "adjust the actual main-window mask");
            waitUntil([&] {
                return !controller->diagnostics().busy && controller->maskOpacity() == mask / 100.0;
            });
            const QImage rendered = root->grab().toImage();
            QImage skinOnly(rendered.size(), QImage::Format_ARGB32_Premultiplied);
            skinOnly.setDevicePixelRatio(rendered.devicePixelRatio());
            {
                QPainter painter(&skinOnly);
                painter.setRenderHint(QPainter::SmoothPixmapTransform);
                painter.fillRect(root->rect(), themeManager.themeColorScheme().map.colorBgLayout);
                painter.drawImage(QRectF(root->rect()), reference.image,
                                  QRectF(reference.image.rect()));
            }
            for (const auto& surface : samples) {
                QColor expected = sample(skinOnly, *surface.surface, surface.point);
                QImage composite(1, 1, QImage::Format_ARGB32_Premultiplied);
                composite.fill(expected);
                QColor tint =
                    surface.navigation
                        ? adqt::widgets::AdNavigationMenu::resolveColorTokens(root).itemBackground
                        : themeManager.themeColorScheme().map.colorBgContainer;
                tint.setAlphaF(tint.alphaF() * static_cast<float>(mask / 100.0));
                {
                    QPainter painter(&composite);
                    painter.fillRect(composite.rect(), tint);
                }
                expected = composite.pixelColor(0, 0);
                const QColor actual = sample(rendered, *surface.surface, surface.point);
                if (!closeColor(actual, expected)) {
                    const QPoint position = surface.surface->mapTo(root, surface.point);
                    std::cerr << "skin surface " << surface.surface->metaObject()->className()
                              << " at root " << position.x() << ',' << position.y() << " mask "
                              << mask << " theme "
                              << (appearance == styles::ThemeAppearance::Light ? "light" : "dark")
                              << " actual " << actual.name(QColor::HexArgb).toStdString()
                              << " expected " << expected.name(QColor::HexArgb).toStdString()
                              << " root " << root->width() << 'x' << root->height() << " raster "
                              << rendered.width() << 'x' << rendered.height() << " DPR "
                              << rendered.devicePixelRatio() << " frame "
                              << controller->frame().image.width() << 'x'
                              << controller->frame().image.height() << '\n';
                    const QString diagnosticDirectory =
                        previewDirectory.isEmpty()
                            ? QDir::current().absoluteFilePath(QStringLiteral("skin-diagnostics"))
                            : previewDirectory;
                    require(QDir().mkpath(diagnosticDirectory), "create skin diagnostics folder");
                    require(
                        rendered.save(QDir(diagnosticDirectory)
                                          .filePath(QStringLiteral("skin-failure-actual.png"))) &&
                            skinOnly.save(
                                QDir(diagnosticDirectory)
                                    .filePath(QStringLiteral("skin-failure-background.png"))),
                        "save skin compositing failure diagnostics");
                }
                require(closeColor(actual, expected),
                        "title, navigation, header and pages must share one continuous skin image "
                        "with one mask per surface");
            }
            require(closeColor(sample(rendered, *card, QPoint(-4, 40)),
                               sample(skinOnly, *card, QPoint(-4, 40))),
                    "structural content fills must expose skin gaps even at 100 percent mask");
        }
    }
    require(configuration.setValue(QStringLiteral("interface/skin_mask_opacity"), 0),
            "expose the skin for scrolling alignment verification");
    waitUntil([&] { return !controller->diagnostics().busy && controller->maskOpacity() == 0.0; });
    auto* pageScroll = card->findChild<adqt::widgets::AdScrollArea*>(settings::generatedObjectName(
        QStringLiteral("settings-scroll"), QStringLiteral("screenshots")));
    require(pageScroll && pageScroll->verticalScrollBar()->maximum() > 0,
            "the actual function settings page must provide real scrolling content");
    const QImage beforeScroll = root->grab().toImage();
    QScrollBar* scrollBar = pageScroll->verticalScrollBar();
    scrollBar->setValue(scrollBar->maximum());
    waitUntil([&] { return scrollBar->value() > 0; });
    const QImage afterScroll = root->grab().toImage();
    for (const int y : {40, card->height() / 2, card->height() - 40}) {
        const QPoint position(8, y);
        require(pageScroll->viewport()->rect().contains(
                    pageScroll->viewport()->mapFrom(card, position)),
                "scrolling alignment samples must be inside the scrolling page viewport");
        require(
            closeColor(sample(afterScroll, *card, position), sample(beforeScroll, *card, position)),
            "scrolling page content must leave the skin fixed in main-window coordinates");
    }
    scrollBar->setValue(scrollBar->minimum());
    waitUntil([&] { return scrollBar->value() == scrollBar->minimum(); });
    require(controller->diagnostics().decodeJobs == paintCounts.decodeJobs &&
                controller->diagnostics().preparationJobs == paintCounts.preparationJobs,
            "theme, mask and scroll changes in the actual main window must reuse the raster");

    // Exercise actual generated controls and the persistent header selector. Render
    // their own paint into transparent images so parent card masks cannot disguise
    // an opaque control fill or whole-widget opacity that also fades its text.
    // Keep unchanged shadows and border antialiasing in the zero-mask reference.
    const auto controlImage = [](QWidget& control) {
        QImage image(control.size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        control.render(&image, QPoint(), QRegion(), QWidget::DrawChildren);
        return image;
    };
    for (const auto appearance : {styles::ThemeAppearance::Light, styles::ThemeAppearance::Dark}) {
        themeManager.setThemeAppearance(appearance);
        window.showLocation({QStringLiteral("general-appearance"), QStringLiteral("skin"), {}});
        require(configuration.setValue(QStringLiteral("interface/skin_mask_opacity"), 100),
                "restore control backgrounds before taking their reference");
        waitUntil([&] { return controller->maskOpacity() == 1.0; });
        auto* select = card->findChild<adqt::widgets::AdSelect*>(settings::generatedObjectName(
            QStringLiteral("settings-control"), QStringLiteral("interface.skin.display-mode")));
        auto* button =
            card->findChild<adqt::widgets::AdButton*>(QStringLiteral("pathInputBrowseButton"));
        auto* search = sidebar->findChild<adqt::widgets::AdSelect*>();
        require(select && button && search, "review real settings buttons, selects and search");
        const QList<QWidget*> controls{select, button, search};
        QList<QImage> references;
        for (auto* control : controls) {
            references.push_back(controlImage(*control));
        }
        require(configuration.setValue(QStringLiteral("interface/skin_mask_opacity"), 0),
                "capture control shadows and ink without background fills");
        waitUntil([&] { return controller->maskOpacity() == 0.0; });
        QList<QImage> zeroReferences;
        for (auto* control : controls) {
            zeroReferences.push_back(controlImage(*control));
        }
        for (const int mask : {50, 0, 100}) {
            require(configuration.setValue(QStringLiteral("interface/skin_mask_opacity"), mask),
                    "change mask with existing controls still alive");
            waitUntil([&] { return controller->maskOpacity() == mask / 100.0; });
            for (qsizetype index = 0; index < controls.size(); ++index) {
                const QImage actual = controlImage(*controls[index]);
                const QPoint fill(8, 4);
                const QColor referenceColor = references[index].pixelColor(fill);
                const QColor zeroColor = zeroReferences[index].pixelColor(fill);
                require(referenceColor.alpha() > 0, "sample an actual painted control fill");
                require(
                    referenceColor != zeroColor,
                    "zero mask must expose the control's background while retaining its shadow");
                const int expectedAlpha =
                    qRound(zeroColor.alpha() +
                           (referenceColor.alpha() - zeroColor.alpha()) * mask / 100.0);
                if (std::abs(actual.pixelColor(fill).alpha() - expectedAlpha) > 1) {
                    std::cerr << "control " << controls[index]->metaObject()->className() << ' '
                              << controls[index]->objectName().toStdString() << " mask " << mask
                              << " opacity "
                              << adqt::theme::ThemeManager::instance().backgroundOpacity(
                                     controls[index])
                              << " reference " << referenceColor.name(QColor::HexArgb).toStdString()
                              << " zero " << zeroColor.name(QColor::HexArgb).toStdString()
                              << " actual "
                              << actual.pixelColor(fill).name(QColor::HexArgb).toStdString()
                              << '\n';
                }
                require(std::abs(actual.pixelColor(fill).alpha() - expectedAlpha) <= 1,
                        "settings and search control backgrounds must track the skin mask");
                if (mask == 0) {
                    bool preservesInk = false;
                    for (int y = 0; y < actual.height(); ++y) {
                        for (int x = 0; x < actual.width(); ++x) {
                            preservesInk |= actual.pixelColor(x, y).alpha() > zeroColor.alpha();
                        }
                    }
                    require(preservesInk, "zero background opacity must preserve control ink");
                }
            }
            QWidget dialog(root, Qt::Dialog);
            adqt::widgets::AdButton dialogButton(&dialog);
            require(adqt::theme::ThemeManager::instance()
                            .resolveTheme(&dialogButton)
                            .backgroundOpacity == 1.0,
                    "owned dialogs without a skin must keep opaque control backgrounds");
        }
    }

    if (!previewDirectory.isEmpty()) {
        require(QDir().mkpath(previewDirectory), "create the requested main-window preview folder");
        const auto save = [&](const QString& name) {
            flushEvents();
            require(
                root->grab().save(QDir(previewDirectory).filePath(name + QStringLiteral(".png"))),
                "save the requested main-window skin preview");
        };
        for (const auto appearance :
             {styles::ThemeAppearance::Light, styles::ThemeAppearance::Dark}) {
            themeManager.setThemeAppearance(appearance);
            const QString theme = appearance == styles::ThemeAppearance::Light
                                      ? QStringLiteral("light")
                                      : QStringLiteral("dark");
            window.showLocation({QStringLiteral("general-appearance"), QStringLiteral("skin"), {}});
            for (const QString& mode : {QStringLiteral("overlay"), QStringLiteral("contain")}) {
                require(
                    configuration.setValues({{QStringLiteral("interface/skin_display_mode"), mode},
                                             {QStringLiteral("interface/skin_blur_level"), 0},
                                             {QStringLiteral("interface/skin_mask_opacity"), 80}}),
                    "configure the main-window preview mode");
                waitUntil([&] {
                    return !controller->diagnostics().busy &&
                           window.findChild<presentation::MainWindowSkinWidget*>()->skinActive();
                });
                save(QStringLiteral("skin-%1-%2").arg(theme, mode));
                if (mode == QStringLiteral("overlay")) {
                    sidebar->setCollapsed(false);
                    save(QStringLiteral("skin-%1-sidebar-expanded").arg(theme));
                    sidebar->setCollapsed(true);
                    save(QStringLiteral("skin-%1-sidebar-collapsed").arg(theme));
                    sidebar->setCollapsed(false);
                }
            }
            require(configuration.setValues(
                        {{QStringLiteral("interface/skin_display_mode"), QStringLiteral("overlay")},
                         {QStringLiteral("interface/skin_blur_level"), 100}}),
                    "configure the maximum-blur preview");
            waitUntil([&] {
                return !controller->diagnostics().busy &&
                       window.findChild<presentation::MainWindowSkinWidget*>()->skinActive();
            });
            save(QStringLiteral("skin-%1-max-blur").arg(theme));
            window.showAbout();
            save(QStringLiteral("skin-%1-about").arg(theme));
            window.showScreenshotHistory();
            save(QStringLiteral("skin-%1-history").arg(theme));
            window.showPinToScreenManagement();
            save(QStringLiteral("skin-%1-pinned").arg(theme));

            require(configuration.setValues(
                        {{QStringLiteral("interface/skin_blur_level"), 0},
                         {QStringLiteral("interface/skin_mask_opacity"), 50},
                         {QStringLiteral("extended_features/translation_page_enabled"), true}}),
                    "configure clear skin previews for every main-interface page");
            waitUntil([&] {
                return !controller->diagnostics().busy && controller->maskOpacity() == 0.5;
            });
            for (const auto& page : registry.catalog().pages()) {
                card->navigateTo({page.id, {}, {}});
                require(card->currentLocation().pageId == page.id,
                        "visual review must visit every actual catalog page");
                save(QStringLiteral("page-%1-%2").arg(theme, page.id));
                for (const auto& section : page.sections) {
                    card->navigateTo({page.id, section.id, {}});
                    save(QStringLiteral("section-%1-%2-%3").arg(theme, page.id, section.id));
                }
            }
        }
    }

    themeManager.setThemeAppearance(previousAppearance);
    window.showScreenshotSettings();
    require(configuration.setValues(savedSkin), "restore the original skin preferences");
    require(configuration.setValue(QStringLiteral("extended_features/translation_page_enabled"),
                                   savedTranslationPage),
            "restore the original translation-page preference");
    waitUntil(
        [&] { return presentation::MainWindowSkinController::existingInstance() == nullptr; });
    const QImage restored = root->grab().toImage();
    require(root->metaObject() == &QWidget::staticMetaObject && root->autoFillBackground() &&
                window.findChild<presentation::MainWindowSkinWidget*>() == nullptr,
            "removing the skin must remove its widget and restore the original Qt paint path");
    for (const auto& surface : samples) {
        require(sample(restored, *surface.surface, surface.point) ==
                    sample(original, *surface.surface, surface.point),
                "removing the skin must recover the original main-window surface colors");
    }
    require(sample(restored, *card, QPoint(-4, 40)) == sample(original, *card, QPoint(-4, 40)),
            "removing the skin must restore the original content-area background");
}

#ifdef Q_OS_MACOS
void standardCloseClosesMainWindow() {
    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    QPointer<MainWindow> window = new MainWindow(registry, session);
    window->show();
    require(triggerWindowCloseShortcut(window), "main window registers standard Close");
    flushEvents();
    require(!window, "standard Close disposes the main window");
}

void permissionRedirectShowsMainInterfacePrompt() {
    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    MainWindow window(registry, session);
    auto* messages = adqt::widgets::AdMessageService::instance(&window);
    QPointer<adqt::widgets::AdMessageHandle> prompt;
    QObject::connect(messages, &adqt::widgets::AdMessage::messageOpened, &window,
                     [&prompt](adqt::widgets::AdMessageHandle* handle) { prompt = handle; });

    window.showAppPermissions(QStringLiteral("accessibility"));
    flushEvents();
    auto* card = window.findChild<ContentCardWidget*>();
    require(window.isVisible() && card != nullptr &&
                card->currentLocation().pageId == QStringLiteral("app-permissions") &&
                card->currentLocation().itemId == QStringLiteral("accessibility"),
            "permission failure must open the main interface at the affected permission");
    require(prompt != nullptr && messages->count() == 1 &&
                prompt->key() == QStringLiteral("main-app-permission-required") &&
                prompt->type() == adqt::widgets::AdMessage::Type::Warning &&
                prompt->content() == QStringLiteral("Grant the required permission to continue"),
            "permission failure must show a warning through the main-interface message component");

    window.showAppPermissions(QStringLiteral("screen-recording"));
    flushEvents();
    require(messages->count() == 1 &&
                card->currentLocation().itemId == QStringLiteral("screen-recording"),
            "repeated permission failures must update one prompt while navigating to the latest "
            "permission");
}
#endif

void triggerBatchAction(adqt::widgets::AdButton* trigger, int index) {
    trigger->click();
    QCoreApplication::processEvents();
    auto* menu = trigger->window()->findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("pinnedManagementBatchActionsMenu"));
    require(menu && menu->isPopupVisible(), "Batch Actions opens its menu");
    menu->setActiveAction(menu->actions().at(index));
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(menu, &enter);
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void pinnedImageStitchingRequestReachesMainWindow() {
    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    snow_shot::storage::PinnedWindowRecord record;
    record.id = QStringLiteral("11111111-1111-4111-8111-111111111111");
    record.image = QImage(120, 60, QImage::Format_RGB32);
    record.image.fill(Qt::green);
    record.nativeGeometry = QRect(QPoint(), record.image.size());
    record.canvasSourceRect = QRectF(record.nativeGeometry);
    record.contentCanvasRect = record.canvasSourceRect;
    record.surfaceCanvasRect = record.canvasSourceRect;
    record.initialWindowSize = record.image.size();
    auto& repository = snow_shot::storage::ApplicationStorage::instance().pinnedWindows();
    require(repository.upsert(record).success, "save the pinned navigation fixture");
    MainWindow window(registry, session);
    QStringList requested;
    QObject::connect(&window, &MainWindow::pinnedWindowStitchImagesRequested, &window,
                     [&](const QStringList& ids) { requested = ids; });
    window.showPinToScreenManagement();
    flushEvents();
    auto* page = window.findChild<PinnedWindowManagementPageWidget*>();
    require(page != nullptr, "main window creates the pinned management page");
    auto* checkbox = page->findChild<adqt::widgets::AdCheckbox*>();
    auto* batchActions =
        page->findChild<adqt::widgets::AdButton*>(QStringLiteral("pinnedManagementBatchActions"));
    require(checkbox && batchActions, "pinned navigation exposes selection and collage controls");
    checkbox->setChecked(true);
    triggerBatchAction(batchActions, 0);
    require(requested == QStringList{record.id},
            "pinned collage selection reaches MainWindow through ContentCardWidget");
    QVector<QStringList> showRequests;
    QObject::connect(&snow_shot::storage::ApplicationStorage::instance(),
                     &snow_shot::storage::ApplicationStorage::pinnedWindowsShowRequested, &window,
                     [&](const QStringList& ids) { showRequests.append(ids); });
    triggerBatchAction(batchActions, 1);
    require(showRequests == QVector<QStringList>{QStringList{record.id}},
            "the production page forwards one complete restoration batch through storage");
    require(repository.remove(record.id).success, "remove the pinned navigation fixture");
}

void historyBatchExportBusyFollowsNavigation() {
    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    namespace storage = snow_shot::storage;
    auto& applicationStorage = storage::ApplicationStorage::instance();

    QImage image(120, 60, QImage::Format_RGB32);
    image.fill(Qt::green);
    const QRect bounds(QPoint(), image.size());
    storage::CaptureHistoryDraft draft;
    draft.id = QStringLiteral("11111111-1111-4111-8111-111111111111");
    draft.createdUtc = QDateTime::currentDateTimeUtc();
    draft.contentKind = storage::CaptureHistoryContentKind::ResultOnly;
    draft.canvasBounds = bounds;
    draft.selection.rectangle = bounds;
    draft.selection.shadowColor = Qt::black;
    draft.desktopGeometry = storage::CaptureHistoryDesktopGeometry{};
    draft.resultImage = image;
    require(applicationStorage.captureHistory().publish(std::move(draft)).get().storage.success,
            "save the screenshot history navigation fixture");

    storage::PinnedWindowRecord pin;
    pin.id = QStringLiteral("22222222-2222-4222-8222-222222222222");
    pin.image = image;
    pin.nativeGeometry = bounds;
    pin.canvasSourceRect = QRectF(bounds);
    pin.contentCanvasRect = pin.canvasSourceRect;
    pin.surfaceCanvasRect = pin.canvasSourceRect;
    pin.initialWindowSize = image.size();
    require(applicationStorage.pinnedWindows().upsert(pin).success,
            "save the pinned history navigation fixture");

    MainWindow window(registry, session);
    QPointer<QObject> batch;
    QList<snow_shot::presentation::HistoryBatchExportAction> requests;
    QObject::connect(&window, &MainWindow::historyBatchExportRequested, &window,
                     [&](const auto& request) {
                         require(!batch, "only one batch can be requested at a time");
                         requests.append(request.action);
                         batch = new QObject(&window);
                         window.trackHistoryBatchExport(*batch);
                     });
    const auto openBatchMenu = [&](const QString& prefix) {
        flushEvents();
        auto* checkbox = window.findChild<adqt::widgets::AdCheckbox*>();
        auto* trigger =
            window.findChild<adqt::widgets::AdButton*>(prefix + QStringLiteral("Actions"));
        require(checkbox && trigger, "the management page exposes selection and batch controls");
        checkbox->setChecked(true);
        trigger->click();
        flushEvents();
        auto* menu =
            window.findChild<adqt::widgets::AdContextMenu*>(prefix + QStringLiteral("ActionsMenu"));
        require(menu && menu->isPopupVisible(), "open the management page's batch menu");
        return menu;
    };
    const auto checkActions = [](QMenu* menu, bool enabled) {
        const auto actions = menu->actions();
        require(actions.size() == 4 && actions.at(0)->isEnabled() && actions.at(1)->isEnabled() &&
                    actions.at(2)->isEnabled() == enabled && actions.at(3)->isEnabled() == enabled,
                "batch copy and save reflect the export session while stitch and pin stay enabled");
    };

    using Action = snow_shot::presentation::HistoryBatchExportAction;
    window.showScreenshotHistory();
    auto* historyMenu = openBatchMenu(QStringLiteral("screenshotHistoryBatch"));
    checkActions(historyMenu, true);
    historyMenu->actions().at(2)->trigger();
    checkActions(historyMenu, false);
    historyMenu->actions().at(3)->trigger();
    require(requests == QList{Action::CopyFiles}, "a disabled save dispatches no request");
    historyMenu->close();

    window.showPinToScreenManagement();
    auto* pinnedMenu = openBatchMenu(QStringLiteral("pinnedManagementBatch"));
    checkActions(pinnedMenu, false);
    delete batch.data();
    checkActions(pinnedMenu, true);
    pinnedMenu->actions().at(3)->trigger();
    checkActions(pinnedMenu, false);
    require(requests == QList{Action::CopyFiles, Action::SaveAsFile},
            "save is available from the pinned page when the previous batch has ended");
    delete batch.data();
}

void applicationTypographyCoversUnownedSurfaces() {
    // The theme owns application-wide typography: tooltips, message boxes, native menus,
    // and ownerless overlay-style windows all resolve unhinted outlines at fractional DPI.
    require(QApplication::font().hintingPreference() == QFont::PreferNoHinting,
            "the themed application font must render unhinted outlines");
    for (const char* popupClass : {"QTipLabel", "QMessageBox", "QMenu"}) {
        const QFont popupFont = QApplication::font(popupClass);
        require(popupFont.hintingPreference() == QFont::PreferNoHinting,
                "native popup class fonts must render unhinted outlines");
    }
    QWidget standalone; // models overlay, palette, pinned, and recognition windows
    require(standalone.font().hintingPreference() == QFont::PreferNoHinting,
            "parentless top-level widgets must inherit unhinted outlines");
    QMenu trayMenu; // seeds from the QMenu class font instead of an owner chain
    require(trayMenu.font().hintingPreference() == QFont::PreferNoHinting,
            "native menus must render unhinted outlines");
}

void translationNavigationPreservesSelectionFeedback() {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    const auto& registry = settings::builtInSettingsRegistry();
    snow_shot::presentation::GlobalShortcutManager shortcuts;
    settings::BuiltInSettingsBackend backend(shortcuts);
    settings::SettingsRuntimeSession session(registry, backend);
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    require(
        configuration.setValue(QStringLiteral("extended_features/translation_page_enabled"), true),
        "enable translation for isolated navigation fixture");
    translation_tests::Server server;
    SnowShotApiClient client(server.url());
    MainWindow window(registry, session, nullptr, &client);
    auto* messages = adqt::widgets::AdMessageService::instance(&window);
    int warnings = 0;
    QObject::connect(messages, &adqt::widgets::AdMessage::messageOpened, &window,
                     [&](adqt::widgets::AdMessageHandle* handle) {
                         if (handle->key() == u"main-translation-empty-selection")
                             ++warnings;
                     });
    window.openTranslationPage();
    flushEvents();
    auto* card = window.findChild<ContentCardWidget*>();
    auto* source =
        window.findChild<adqt::widgets::AdTextEdit*>(QStringLiteral("translationSourceText"));
    require(window.isVisible() && card && card->currentLocation().pageId == u"translation" &&
                source && warnings == 0,
            "navigation opens translation without reporting a failed selection");
    {
        // This test exercises navigation, without scheduling a provider translation.
        const QSignalBlocker block(source);
        source->setPlainText(QStringLiteral("existing draft"));
    }
    window.openTranslationPage();
    require(source->toPlainText() == u"existing draft" && warnings == 0,
            "navigation preserves an existing translation draft");
    window.showTranslation({});
    flushEvents();
    require(warnings == 1, "a failed selected-text request still reports its failure");
    require(
        configuration.setValue(QStringLiteral("extended_features/translation_page_enabled"), false),
        "disable translation for navigation policy fixture");
    window.openTranslationPage();
    require(card->currentLocation().pageId == u"text-recognition-translation" && warnings == 1,
            "disabled-page navigation keeps its settings destination without a false warning");
#endif
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
#ifdef Q_OS_WIN
    const QDir fonts(qEnvironmentVariable("WINDIR") + QStringLiteral("/Fonts"));
    QFontDatabase::addApplicationFont(fonts.filePath(QStringLiteral("msyh.ttc")));
    QFontDatabase::addApplicationFont(fonts.filePath(QStringLiteral("segoeui.ttf")));
#endif
    QCoreApplication::setOrganizationName(QStringLiteral("SnowShotTests"));
    QCoreApplication::setApplicationName(QStringLiteral("main_window_font_tests"));
    QTemporaryDir directory;
    require(directory.isValid(), "isolated font test storage");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    require(storage.initialize({directory.path(), directory.path(), 8000}).success,
            "initialize isolated font test storage");
    styles::ThemeManager::instance().initialize(application);
    if (QApplication::arguments().contains(QStringLiteral("--initial-navigation-only"))) {
        firstShowUsesOnlyTheRequestedPage();
        storage.shutdown();
        return 0;
    }
    if (QApplication::arguments().contains(QStringLiteral("--translation-navigation-only"))) {
        translationNavigationPreservesSelectionFeedback();
        storage.shutdown();
        return 0;
    }
    if (QApplication::arguments().contains(QStringLiteral("--pinned-collage-only"))) {
        pinnedImageStitchingRequestReachesMainWindow();
        storage.shutdown();
        return 0;
    }
    if (QApplication::arguments().contains(QStringLiteral("--history-export-navigation-only"))) {
        historyBatchExportBusyFollowsNavigation();
        storage.shutdown();
        return 0;
    }
#ifdef Q_OS_WIN
    if (QApplication::arguments().contains(QStringLiteral("--window-icons-only"))) {
        customTitleBarUsesPlatformWindowControls();
        modalWindowSizeIconsMatchMainTitleBar();
        storage.shutdown();
        return 0;
    }
#endif
    sidebarLayoutIsFinalAtFirstShow();
    applicationTypographyCoversUnownedSurfaces();
    pinnedImageStitchingRequestReachesMainWindow();
    customTitleBarUsesPlatformWindowControls();
#ifdef Q_OS_WIN
    modalWindowSizeIconsMatchMainTitleBar();
#endif
    titleBarBackgroundMatchesNavigationMenu();
    skinMasksCompositeOnceAndSurviveThemeChanges();
    mainWindowTitlesKeepSmoothRendering();
    mainWindowFontSizeUpdates();
    QString skinPreviewDirectory;
    const QStringList arguments = application.arguments();
    const auto previewArgument = arguments.indexOf(QStringLiteral("--skin-previews"));
    if (previewArgument >= 0) {
        require(previewArgument + 1 < arguments.size(),
                "--skin-previews requires an output folder");
        skinPreviewDirectory = QDir(arguments.at(previewArgument + 1)).absolutePath();
    }
    mainWindowSkinIsContinuousAndRestoresTheme(skinPreviewDirectory);
#ifdef Q_OS_MACOS
    standardCloseClosesMainWindow();
    permissionRedirectShowsMainInterfacePrompt();
#endif
    storage.shutdown();
    return 0;
}
