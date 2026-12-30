#include "window_close_shortcut_test_support.h"
#include "window_always_on_top_test_support.h"
#include "translation_test_support.h"
#include "snow_shot/network/snowshotapiclient.h"
#include "snow_shot/presentation/components/standalonetranslationwindow.h"
#include "snow_shot/presentation/selectedtexttranslationcoordinator.h"
#include "snow_shot/presentation/selectedtexttranslationcontroller.h"
#include "snow_shot/presentation/components/translationpagewidget.h"
#include "snow_shot/presentation/languagemanager.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/translationpagecontroller.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/windowmemorysettings.h"
#include "widgets/modal.h"
#include "widgets/window_caption.h"
#include "widgets/input_text_edit.h"
#include "widgets/select.h"
#include "widgets/button.h"
#include "widgets/context_menu.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QCursor>
#include <QToolButton>
#include <QWindow>
#include <QLabel>
#include <QScreen>
#include <QTemporaryDir>
#include <QTranslator>

using namespace translation_tests;
using namespace snow_shot::presentation;
using adqt::widgets::AdModal;
namespace storage = snow_shot::storage;

namespace {
struct CaptureState {
    SelectedTextCaptureResult initial;
    SelectedTextCaptureResult result;
    int starts = 0;
    int polls = 0;
    int cancellations = 0;
};
class FakeCaptureBackend final : public SelectedTextCaptureBackend {
  public:
    explicit FakeCaptureBackend(std::shared_ptr<CaptureState> state) : m_state(std::move(state)) {}
    SelectedTextCaptureResult start() override {
        ++m_state->starts;
        return m_state->initial;
    }
    SelectedTextCaptureResult poll() override {
        ++m_state->polls;
        return m_state->result;
    }
    void cancel() override {
        ++m_state->cancellations;
    }

  private:
    std::shared_ptr<CaptureState> m_state;
};

void flushEvents() {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
}

void triggerTranslationMenuAction(TranslationPageWidget& page, const QString& actionName) {
    auto* trigger = page.findChild<adqt::widgets::AdButton*>(QStringLiteral("translationActions"));
    require(trigger != nullptr && trigger->isVisible(),
            "the translation action trigger is visible");
    trigger->click();
    adqt::widgets::AdContextMenu* activeMenu = nullptr;
    for (auto* menu : page.findChildren<adqt::widgets::AdContextMenu*>(
             QStringLiteral("translationActionsMenu"))) {
        if (menu->isPopupVisible() && !menu->isRetiring()) {
            activeMenu = menu;
            break;
        }
    }
    require(activeMenu != nullptr, "opening translation actions creates a live popup session");
    auto* action = activeMenu->findChild<QAction*>(actionName);
    require(action != nullptr && action->isEnabled(),
            "the live translation copy action is enabled");
    action->trigger();
}

int visibleTranslationWindows() {
    int count = 0;
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        if (widget->isVisible() && widget->objectName() == QStringLiteral("ad-modal-overlay")) {
            ++count;
        }
    }
    return count;
}

#ifdef Q_OS_MACOS
void standardCloseAndReopen() {
    Server server;
    SnowShotApiClient client(server.url());
    auto state = std::make_shared<CaptureState>();
    SelectedTextTranslationCoordinator coordinator(
        storage::ApplicationStorage::instance().configuration(), &client, nullptr,
        std::make_unique<FakeCaptureBackend>(state));
    const storage::ExtendedFeaturesSettings settings;
    require(settings.setTranslationPageEnabled(true) &&
                settings.setStandaloneTranslationWindow(true),
            "enable standalone window");
    auto* modal = coordinator.findChild<AdModal*>();
    QWidget otherWindow;
    otherWindow.show();
    for (int i = 0; i < 2; ++i) {
        coordinator.presentText(QStringLiteral("translate"));
        auto* page = qobject_cast<TranslationPageWidget*>(modal->contentWidget());
        require(page && modal->isOpen(), "standalone translation opens and reopens");
        QPointer<TranslationPageWidget> retired = page;
        require(triggerWindowCloseShortcut(page->window(), page->findChild<QWidget*>(QStringLiteral(
                                                               "translationSourceText"))),
                "standalone surface has exactly one standard Close binding");
        flushEvents();
        require(!modal->isOpen() && !retired && otherWindow.isVisible(),
                "standard Close releases the translation page and preserves other windows");
    }
}
#endif

void directTextRouting() {
    Server server;
    SnowShotApiClient client(server.url());
    auto state = std::make_shared<CaptureState>();
    int screenReads = 0;
    SelectedTextTranslationCoordinator coordinator(
        storage::ApplicationStorage::instance().configuration(), &client, nullptr,
        std::make_unique<FakeCaptureBackend>(state), [&] {
            ++screenReads;
            return qApp->primaryScreen();
        });
    auto* modal = coordinator.findChild<AdModal*>();
    int mainRequests = 0;
    QString mainText;
    QObject::connect(&coordinator, &SelectedTextTranslationCoordinator::mainTranslationRequested,
                     &coordinator, [&](const QString& text) {
                         ++mainRequests;
                         mainText = text;
                     });
    const storage::ExtendedFeaturesSettings settings;
    require(settings.setTranslationPageEnabled(false) &&
                settings.setStandaloneTranslationWindow(false),
            "disable direct-text routing");
    coordinator.presentText(QStringLiteral("ignored"));
    require(mainRequests == 0 && screenReads == 0 && !modal->isOpen() && state->starts == 0,
            "master-off direct text must not capture or present");

    require(settings.setTranslationPageEnabled(true), "enable direct main-page routing");
    const QString payload = QString::fromUtf8(
        "  Recognized \xe4\xb8\xad\xe6\x96\x87 \xf0\x9f\x8c\x8d\r\nsecond line  ");
    coordinator.presentText(payload);
    require(mainRequests == 1 && mainText == payload && state->starts == 0 && !modal->isOpen(),
            "direct text must preserve its payload and use main-page routing without capture");

    int captureOpens = 0;
    QString localText;
    QObject::connect(&coordinator,
                     &SelectedTextTranslationCoordinator::mainTranslationCaptureStarted,
                     &coordinator, [&] { ++captureOpens; });
    QObject::connect(&coordinator,
                     &SelectedTextTranslationCoordinator::mainTranslationCaptureFinished,
                     &coordinator, [&](const QString& text) {
                         require(captureOpens == 1, "open the main page before local handoff");
                         localText = text;
                     });
    coordinator.capture(payload);
    require(localText == payload && state->starts == 0 && !modal->isOpen(),
            "a selection from the main window survives switching to the translation route");

    require(settings.setStandaloneTranslationWindow(true), "enable direct standalone routing");
    const QString whitespaceOnly = QStringLiteral(" \n\t ");
    coordinator.presentText(whitespaceOnly);
    auto* page = qobject_cast<TranslationPageWidget*>(modal->contentWidget());
    auto* controller = page != nullptr ? page->findChild<TranslationPageController*>() : nullptr;
    require(modal->isOpen() && controller != nullptr &&
                controller->sourceText() == whitespaceOnly &&
                modal->windowScreen() == qApp->primaryScreen() && mainRequests == 1 &&
                state->starts == 0,
            "direct text must preserve whitespace-only payloads in standalone routing");
    modal->close();
    flushEvents();
    require(settings.setStandaloneTranslationWindow(false) &&
                settings.setTranslationPageEnabled(false),
            "restore direct-text routing settings");
}

void routingAndCancellation() {
    Server server;
    SnowShotApiClient client(server.url());
    auto state = std::make_shared<CaptureState>();
    int screenReads = 0;
    SelectedTextTranslationCoordinator coordinator(
        storage::ApplicationStorage::instance().configuration(), &client, nullptr,
        std::make_unique<FakeCaptureBackend>(state), [&] {
            ++screenReads;
            return qApp->primaryScreen();
        });
    auto* modal = coordinator.findChild<AdModal*>();
    int mainRequests = 0;
    int mainOpens = 0;
    QString mainText;
    QObject::connect(&coordinator,
                     &SelectedTextTranslationCoordinator::mainTranslationCaptureStarted,
                     &coordinator, [&] {
                         require(state->starts > mainOpens, "the backend samples the source first");
                         ++mainOpens;
                     });
    QObject::connect(&coordinator,
                     &SelectedTextTranslationCoordinator::mainTranslationCaptureFinished,
                     &coordinator, [&](const QString& text) {
                         require(mainOpens > mainRequests, "open the main page before handoff");
                         ++mainRequests;
                         mainText = text;
                     });
    const storage::ExtendedFeaturesSettings settings;
    for (const bool standalone : {false, true}) {
        require(settings.setTranslationPageEnabled(false) &&
                    settings.setStandaloneTranslationWindow(standalone),
                "set disabled routing matrix");
        coordinator.capture();
        require(state->starts == 0 && screenReads == 0 && mainOpens == 0 && !modal->isOpen(),
                "master off never captures or presents either destination");
    }
    require(settings.setTranslationPageEnabled(true) &&
                settings.setStandaloneTranslationWindow(false),
            "enable main-page routing");
    coordinator.capture();
    require(mainOpens == 1 && mainRequests == 0 && !modal->isOpen(),
            "main-page presentation starts while capture is pending");
    state->result = {SelectedTextStatus::Selected, QStringLiteral("main page")};
    waitUntil([&] { return mainRequests == 1; }, "deliver pending main-page capture");
    require(mainRequests == 1 && mainText == QStringLiteral("main page") && !modal->isOpen(),
            "standalone off routes successful capture to the main-page signal");
    state->initial = {SelectedTextStatus::NoSelection, {}};
    coordinator.capture();
    require(mainRequests == 2 && mainText.isEmpty() && !modal->isOpen(),
            "standalone off routes empty selections to the main-page signal");
    require(settings.setStandaloneTranslationWindow(true), "enable standalone routing");
    state->initial = {};
    state->result = {};
    coordinator.capture();
    auto* page = qobject_cast<TranslationPageWidget*>(modal->contentWidget());
    require(page && modal->isOpen() && page->isVisible(),
            "standalone page is visible while capture is pending");
    require(!page->window()->findChild<QLabel*>(QStringLiteral("ad-message-content")),
            "opening a pending translation does not show a failure warning");
    auto* controller = page->findChild<TranslationPageController*>();
    const int readsBeforeDuplicate = screenReads;
    const int startsBeforeDuplicate = state->starts;
    coordinator.capture();
    require(screenReads == readsBeforeDuplicate && state->starts == startsBeforeDuplicate,
            "ignored trigger cannot overwrite captured screen or destination");
    state->result = {SelectedTextStatus::Selected, QStringLiteral("standalone")};
    waitUntil([&] { return controller->sourceText() == QStringLiteral("standalone"); },
              "deliver capture in the open standalone page");
    require(mainRequests == 2 && visibleTranslationWindows() == 1 &&
                modal->windowScreen() == qApp->primaryScreen(),
            "standalone uses trigger screen and never requests main presentation");
    state->initial = {SelectedTextStatus::Selected, QStringLiteral("replacement")};
    coordinator.capture();
    require(modal->contentWidget() == page &&
                controller->sourceText() == QStringLiteral("replacement") &&
                visibleTranslationWindows() == 1 && mainRequests == 2,
            "retrigger reuses the same page and replaces source text");
    require(settings.setStandaloneTranslationWindow(false), "turn standalone off");
    require(!modal->isOpen() && !controller->active(),
            "setting off closes and deactivates page immediately");
    flushEvents();
    state->initial = {};
    state->result = {};
    coordinator.capture();
    const int cancellations = state->cancellations;
    require(settings.setStandaloneTranslationWindow(true), "change routing during pending capture");
    require(state->cancellations > cancellations, "setting change cancels pending capture");
    state->result = {SelectedTextStatus::Selected, QStringLiteral("stale")};
    flushEvents();
    require(!modal->isOpen() && mainRequests == 2,
            "cancelled capture does not deliver text or reroute to standalone");
    state->initial = {SelectedTextStatus::Selected, QStringLiteral("fresh")};
    coordinator.capture();
    require(modal->isOpen(), "next trigger reads new routing preference");
    require(settings.setTranslationPageEnabled(false), "disable master while open");
    require(!modal->isOpen() && settings.standaloneTranslationWindow(),
            "master off closes window and preserves child preference");
    require(settings.setTranslationPageEnabled(true), "re-enable master");
    for (const auto status : {SelectedTextStatus::NoSelection, SelectedTextStatus::TimedOut,
                              SelectedTextStatus::Failed, SelectedTextStatus::Busy,
                              SelectedTextStatus::Unsupported, SelectedTextStatus::Selected}) {
        // Only a Selected capture carries text; the other statuses report empty payloads.
        const QString payload =
            status == SelectedTextStatus::Selected ? QStringLiteral("  ") : QString();
        state->initial = {status, payload};
        coordinator.capture();
        require(modal->isOpen(), "unusable capture still opens the standalone translation page");
        QWidget* surface = modal->contentWidget()->window();
        auto* warning = surface->findChild<QLabel*>(QStringLiteral("ad-message-content"));
        require(warning != nullptr && warning->isVisible() &&
                    warning->text() == QStringLiteral("Failed to retrieve selected text"),
                "unusable capture warns on the opened page instead of notifying the system");
        modal->close();
        flushEvents();
    }
    require(!modal->isOpen() && mainRequests == 2,
            "every unusable capture stays on the standalone destination");
    state->initial = {};
    state->result = {};
    coordinator.capture();
    require(settings.setTranslationPageEnabled(false), "master cancels pending request");
    require(settings.setTranslationPageEnabled(true), "master re-enable permits new capture");
    state->initial = {SelectedTextStatus::Selected, QStringLiteral("after cancellation")};
    coordinator.capture();
    require(modal->isOpen(), "cancelled controller remains reusable");
    coordinator.shutdown();
    coordinator.capture();
    require(!modal->isOpen(), "shutdown closes presentation and prevents subsequent captures");
    flushEvents();
}

void pendingStandaloneHandoffs() {
    Server server;
    SnowShotApiClient client(server.url());
    auto state = std::make_shared<CaptureState>();
    const storage::ExtendedFeaturesSettings settings;
    require(settings.setTranslationPageEnabled(true) &&
                settings.setStandaloneTranslationWindow(true),
            "enable standalone pending handoffs");
    SelectedTextTranslationCoordinator coordinator(
        storage::ApplicationStorage::instance().configuration(), &client, nullptr,
        std::make_unique<FakeCaptureBackend>(state));
    auto* modal = coordinator.findChild<AdModal*>();
    auto* capture = coordinator.findChild<SelectedTextTranslationController*>();

    coordinator.capture();
    require(modal->isOpen() && capture->pending(), "open before the first capture poll");
    state->result = {SelectedTextStatus::TimedOut, {}};
    waitUntil([&] { return !capture->pending(); }, "finish timed-out capture");
    auto* warning =
        modal->contentWidget()->window()->findChild<QLabel*>(QStringLiteral("ad-message-content"));
    require(warning && warning->isVisible(), "show failure after capture completes");

    state->result = {};
    coordinator.capture();
    auto* source = modal->contentWidget()->findChild<adqt::widgets::AdTextEdit*>(
        QStringLiteral("translationSourceText"));
    source->insertPlainText(QStringLiteral("typed while waiting"));
    state->result = {SelectedTextStatus::Selected, QStringLiteral("stale selection")};
    waitUntil([&] { return !capture->pending(); }, "finish capture after a source edit");
    require(source->toPlainText() == QStringLiteral("typed while waiting"),
            "a later capture result preserves the user's edit");

    state->result = {};
    coordinator.capture();
    modal->close();
    state->result = {SelectedTextStatus::Selected, QStringLiteral("closed selection")};
    waitUntil([&] { return !capture->pending(); }, "finish capture after close");
    require(!modal->isOpen(), "a later capture result leaves the closed page dismissed");

    state->result = {};
    coordinator.capture();
    coordinator.presentText(QStringLiteral("newer direct text"));
    source = modal->contentWidget()->findChild<adqt::widgets::AdTextEdit*>(
        QStringLiteral("translationSourceText"));
    require(!capture->pending() && source->toPlainText() == QStringLiteral("newer direct text"),
            "direct text supersedes the pending capture");
}

void nativeDisplayCheck() {
    Server server;
    server.holdModels = true;
    SnowShotApiClient client(server.url());
    auto state = std::make_shared<CaptureState>();
    const storage::ExtendedFeaturesSettings settings;
    require(settings.setTranslationPageEnabled(true) &&
                settings.setStandaloneTranslationWindow(true),
            "enable native standalone display check");
    SelectedTextTranslationCoordinator coordinator(
        storage::ApplicationStorage::instance().configuration(), &client, nullptr,
        std::make_unique<FakeCaptureBackend>(state));
    auto* modal = coordinator.findChild<AdModal*>();
    QWidget selectionOwner;
    selectionOwner.setWindowTitle(QStringLiteral("Selected text source"));
    selectionOwner.resize(320, 200);
    const QPoint previousCursor = QCursor::pos();
    for (QScreen* screen : qApp->screens()) {
        const QRect available = screen->availableGeometry();
        selectionOwner.show();
        selectionOwner.raise();
        selectionOwner.activateWindow();
        waitUntil([&] { return selectionOwner.isActiveWindow(); },
                  "activate the source window before capturing");
        QCursor::setPos(available.center());
        state->initial = {};
        state->result = {};
        coordinator.capture();
        require(modal->isOpen(), "the native translation window opens while capture is pending");
        QWidget* surface = modal->contentWidget()->window();
        waitUntil([&] { return surface->windowHandle()->isExposed(); },
                  "the pending native surface is exposed");
        require(selectionOwner.isActiveWindow() && !surface->isActiveWindow(),
                "native pending presentation retains the source window's focus");
        // Moving the pointer during asynchronous capture must not change its destination.
        QCursor::setPos(qApp->screens().last()->availableGeometry().center());
        state->result = {SelectedTextStatus::Selected, QStringLiteral("native display check")};
        waitUntil([&] { return surface->isActiveWindow(); },
                  "native capture completion activates standalone");
        require(surface->screen() == screen && modal->windowScreen() == screen,
                "native window uses the screen recorded before asynchronous capture");
        require((surface->geometry().center() - available.center()).manhattanLength() <= 2,
                "native window is centered on cursor display");
        const QRect geometry = surface->geometry();
        QWidget* content = modal->contentWidget();
        surface->showMinimized();
        selectionOwner.raise();
        selectionOwner.activateWindow();
        waitUntil([&] { return selectionOwner.isActiveWindow(); },
                  "reactivate the source after minimizing the translation window");
        state->result = {};
        coordinator.capture();
        waitUntil([&] { return !surface->isMinimized() && surface->windowHandle()->isExposed(); },
                  "native retrigger shows the minimized window during capture");
        require(selectionOwner.isActiveWindow() && !surface->isActiveWindow(),
                "restoring the destination leaves focus with the source");
        state->result = {SelectedTextStatus::Selected, QStringLiteral("native replacement")};
        waitUntil([&] { return !surface->isMinimized() && surface->isActiveWindow(); },
                  "native retrigger restores and activates standalone window");
        require(modal->contentWidget() == content && surface->geometry() == geometry,
                "native retrigger reuses page and preserves geometry");
        std::cout << "Verified display " << screen->name().toStdString()
                  << " DPR=" << screen->devicePixelRatio() << " size=" << available.width() << 'x'
                  << available.height() << '\n';
        modal->close();
        flushEvents();
    }
    QCursor::setPos(previousCursor);
}

void pageActionsAndLifecycle() {
    Server server;
    SnowShotApiClient client(server.url());
    auto state = std::make_shared<CaptureState>();
    const storage::ExtendedFeaturesSettings settings;
    // Earlier suites in this binary close windows and persist their geometry.
    require(storage::ApplicationStorage::instance().configuration().setValue(
                QStringLiteral("interface/translation_window_size"), QJsonObject()) &&
                storage::ApplicationStorage::instance().configuration().setValue(
                    QStringLiteral("interface/translation_window_geometry"), QJsonObject()),
            "clear remembered standalone window geometry");
    require(settings.setTranslationPageEnabled(true) &&
                settings.setStandaloneTranslationWindow(true),
            "enable standalone page behavior");
    QWidget existingMain;
    existingMain.setObjectName(QStringLiteral("existing-main-window"));
    existingMain.resize(400, 300);
    existingMain.show();
    SelectedTextTranslationCoordinator coordinator(
        storage::ApplicationStorage::instance().configuration(), &client, nullptr,
        std::make_unique<FakeCaptureBackend>(state));
    auto* modal = coordinator.findChild<AdModal*>();
    state->initial = {SelectedTextStatus::Selected, QStringLiteral("translate this")};
    coordinator.capture();
    auto* page = qobject_cast<TranslationPageWidget*>(modal->contentWidget());
    require(page && modal->mode() == AdModal::Mode::Window && modal->windowModeDetached() &&
                modal->windowModality() == Qt::NonModal && modal->footerVisible() &&
                modal->windowTaskbarVisible() && modal->windowMinimizeButtonVisible() &&
                modal->windowAlwaysOnTopButtonVisible() && modal->ownerWindow() == nullptr,
            "detached taskbar-enabled modal with footer has no main-window owner");
    QWidget* surface = page->window();
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    require(caption && caption->titleLabel()->text() == modal->windowTitle(),
            "standalone translation displays its name in the shared caption");
    require(surface != &existingMain && surface->parentWidget() == nullptr &&
                modal->closeButtonVisible(),
            "standalone has its own title bar and native surface");
    require((surface->windowFlags() & Qt::WindowType_Mask) == Qt::Window &&
                surface->findChild<QToolButton*>(QStringLiteral("ad-modal-minimize")) &&
                surface->findChild<QToolButton*>(QStringLiteral("ad-modal-always-on-top")),
            "standalone chrome exposes a taskbar window with minimize and pin buttons");
    require(modal->acceptButton()->text() == QStringLiteral("Copy and close") &&
                modal->rejectButton()->text() == QStringLiteral("Close"),
            "footer buttons offer copy-and-close and close");
    const QRect available = qApp->primaryScreen()->availableGeometry().adjusted(16, 16, -16, -16);
    require(surface->size() == QSize(720, 500).boundedTo(available.size()) &&
                surface->minimumSize() == QSize(650, 400).boundedTo(available.size()),
            "explicit geometry is clamped to available display");
    require(modal->componentTokens().contentPaddingHorizontal.value_or(-1) == 0 &&
                modal->componentTokens().contentPaddingVertical.value_or(-1) == 0,
            "standalone window pads only the modal chrome, not the content area");
    require(modal->componentTokens().headerMarginBottom.value_or(-1) == 0,
            "standalone window drops the chrome gap between header and options");
    surface->resize(surface->size() - QSize(40, 40));
    surface->move(surface->pos() + QPoint(9, 7));
    const QRect geometry = surface->geometry();
    auto* controller = page->findChild<TranslationPageController*>();
    auto* result =
        page->findChild<adqt::widgets::AdTextEdit*>(QStringLiteral("translationResultText"));
    auto* copy = page->findChild<adqt::widgets::AdButton*>(QStringLiteral("translationResultCopy"));
    require(copy != nullptr, "standalone page exposes the inline copy control");
    waitUntil([&] { return server.streams.size() == 1; }, "standalone starts translation");
    server.delta(0, QStringLiteral("translated result"));
    waitUntil([&] { return result->toPlainText() == QStringLiteral("translated result"); },
              "standalone renders streamed output");
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const QString standaloneKey = QStringLiteral("extended_features/standalone_translation_window");
    require(configuration.setValue(standaloneKey, false, storage::ConfigurationWriteOrigin::Remote),
            "save synchronized changes to the standalone preference");
    flushEvents();
    require(modal->isOpen() && controller->translating() &&
                result->toPlainText() == QStringLiteral("translated result"),
            "a remote preference leaves work in an existing standalone window intact");
    require(configuration.setValue(standaloneKey, true, storage::ConfigurationWriteOrigin::Remote),
            "restore the preference for later requests");
    const QString snapshotDirectory = qEnvironmentVariable("SNOW_TRANSLATION_QA_DIR");
    if (!snapshotDirectory.isEmpty()) {
        require(QDir().mkpath(snapshotDirectory),
                "create standalone visual verification directory");
        require(surface->grab().save(
                    QDir(snapshotDirectory).filePath(QStringLiteral("standalone-translation.png"))),
                "save standalone page rendering");
    }
    copy->click();
    require(qApp->clipboard()->text() == QStringLiteral("translated result") && modal->isOpen(),
            "inline copy preserves standalone window");
    qApp->clipboard()->setText(QStringLiteral("stale clipboard"));
    triggerTranslationMenuAction(*page, QStringLiteral("translationCopy"));
    require(qApp->clipboard()->text() == QStringLiteral("translated result") && modal->isOpen(),
            "menu copy preserves standalone window");
    styles::ThemeManager::instance().setThemeMode(styles::ThemeMode::Dark);
    flushEvents();
    bool themedLabel = false;
    for (auto* label : page->findChildren<QLabel*>()) {
        themedLabel |= label->palette().color(QPalette::WindowText) ==
                       styles::ThemeManager::instance().themeColorScheme().map.colorTextTertiary;
    }
    require(themedLabel && surface->geometry() == geometry,
            "theme change reaches page without resetting geometry");
    QTranslator translator;
    require(translator.load(QStringLiteral(SNOW_SHOT_TEST_TRANSLATIONS_DIR "/snow_shot_zh_CN.qm")),
            "load translated standalone title");
    qApp->installTranslator(&translator);
    LanguageManager::instance().languageChanged(QStringLiteral("zh_CN"), QLocale(QLocale::Chinese));
    flushEvents();
    require(modal->windowTitle() == QStringLiteral("\u7ffb\u8bd1") &&
                surface->geometry() == geometry,
            "language change retranslates title without resetting geometry");
    qApp->removeTranslator(&translator);
    LanguageManager::instance().languageChanged(QStringLiteral("en_US"), QLocale(QLocale::English));
    flushEvents();
    QPointer<TranslationPageWidget> oldPage = page;
    triggerTranslationMenuAction(*page, QStringLiteral("translationCopyAndClose"));
    require(!modal->isOpen() && existingMain.isVisible() && !controller->active(),
            "copy-and-close closes only standalone and deactivates streaming page");
    waitUntil([&] { return server.disconnected(0); }, "closing cancels translation stream");
    flushEvents();
    require(oldPage.isNull(), "closed content is disposed after action callback");
    coordinator.capture();
    page = qobject_cast<TranslationPageWidget*>(modal->contentWidget());
    require(page && page->window() == surface && visibleTranslationWindows() == 1,
            "reopening creates fresh content in the same modal surface");
    require(page->window()->size() == QSize(680, 460).boundedTo(available.size()),
            "reopen restores the remembered size instead of the default");
    require(page->window()->geometry() == geometry,
            "reopen restores the remembered position and size");
    controller = page->findChild<TranslationPageController*>();
    waitUntil([&] { return server.streams.size() == 2; }, "reopened page translates");
    server.fail(1);
    waitUntil([&] { return !controller->errorText().isEmpty(); },
              "page exposes translation failure");
    controller->retry();
    waitUntil([&] { return server.streams.size() == 3; }, "retry retains existing page behavior");
    server.delta(2, QStringLiteral("retried"));
    server.finish(2);
    waitUntil([&] { return !controller->translating(); }, "retry finishes");
    auto* target =
        page->findChild<adqt::widgets::AdSelect*>(QStringLiteral("translationTargetLanguage"));
    auto* service = page->findChild<adqt::widgets::AdSelect*>(QStringLiteral("translationService"));
    require(target && service && !service->options().isEmpty(),
            "existing language and service controls available");
    controller->setPreferences(QStringLiteral("auto"), QStringLiteral("ja"),
                               QStringLiteral("general"));
    waitUntil([&] { return server.streams.size() == 4; },
              "preference changes start new translation");
    require(target->currentValue().toString() == QStringLiteral("ja"),
            "page synchronizes target selection");
    server.delta(3, QStringLiteral("final preference result"));
    server.finish(3);
    waitUntil([&] { return !controller->translating(); },
              "preference translation finishes before accepting");
    qApp->clipboard()->setText(QStringLiteral("stale clipboard"));
    modal->acceptButton()->click();
    require(!modal->isOpen() &&
                qApp->clipboard()->text() == QStringLiteral("final preference result"),
            "footer accept copies the result and closes the standalone window");
    require(settings.setStandaloneTranslationWindow(false), "disable standalone while streaming");
    waitUntil([&] { return server.disconnected(3); }, "setting off cancels active stream");
    require(!modal->isOpen() && existingMain.isVisible(),
            "disabling standalone preserves main window");
    flushEvents();
    styles::ThemeManager::instance().setThemeMode(styles::ThemeMode::Light);
}

void windowPinMemory() {
    Server server;
    SnowShotApiClient client(server.url());
    int writes = 0;
    StandaloneTranslationWindow window(&client);
    QObject::connect(
        &storage::ApplicationStorage::instance().configuration(),
        &storage::ConfigurationStore::valuesCommitted, &window,
        [&](auto, const auto&, const auto& values) {
            if (values.contains(QStringLiteral("interface/translation_window_always_on_top")))
                ++writes;
        });
    auto* modal = window.findChild<AdModal*>();
    window.beginSelectedTextTranslation(qApp->primaryScreen());
    require(writes == 0, "opening does not save the default");
    requireWindowPin(modal, false, require)->click();
    requireWindowPin(modal, true, require);
    window.close();

    // A closed modal is reused, but its last in-memory state is not the saved preference.
    modal->setWindowAlwaysOnTop(false);
    window.showTranslation(QStringLiteral("reopened"), qApp->primaryScreen());
    requireWindowPin(modal, true, require);
    require(writes == 1, "closing, modifying a hidden modal and restoring never write the pin");
    window.close();

    StandaloneTranslationWindow recreated(&client);
    recreated.beginSelectedTextTranslation(qApp->primaryScreen());
    auto* next = recreated.findChild<AdModal*>();
    requireWindowPin(next, true, require)->click();
    recreated.close();
    window.beginSelectedTextTranslation(qApp->primaryScreen());
    requireWindowPin(modal, false, require);
    window.close();
    require(writes == 2, "each window writes once for an explicit change");
    for (int i = 0; i < 4; ++i) {
        const bool enabled = i % 2 != 0;
        modal->setWindowAlwaysOnTop(!enabled);
        window.beginSelectedTextTranslation(qApp->primaryScreen());
        window.showTranslation(QStringLiteral("replace while open"), qApp->primaryScreen());
        requireWindowPin(modal, enabled, require)->click();
        window.close();
        require(writes == 3 + i, "reusing the same modal keeps exactly one save connection");
    }
    flushEvents();
}

void windowGeometryMemory() {
    Server server;
    SnowShotApiClient client(server.url());
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const storage::WindowMemorySettings settings;
    const QRect available = qApp->primaryScreen()->availableGeometry().adjusted(16, 16, -16, -16);
    const auto clearGeometry = [&] {
        require(configuration.setValue(QStringLiteral("interface/translation_window_geometry"),
                                       QJsonObject()),
                "clear translation geometry");
    };
    const auto surfaceFor = [](StandaloneTranslationWindow& window) {
        auto* modal = window.findChild<AdModal*>();
        require(modal && modal->isOpen() && modal->contentWidget(),
                "translation modal has visible content");
        return modal->contentWidget()->window();
    };
    clearGeometry();
    require(
        configuration.setValue(QStringLiteral("interface/translation_window_size"), QJsonObject()),
        "clear legacy translation size");
    QRect remembered;
    {
        StandaloneTranslationWindow window(&client);
        window.showTranslation(QStringLiteral("first"), qApp->primaryScreen());
        flushEvents();
        QWidget* surface = surfaceFor(window);
        require(surface->size() == QSize(720, 500).boundedTo(available.size()) &&
                    (surface->geometry().center() - available.center()).manhattanLength() <= 2,
                "fresh translation window uses the default centered geometry");
        surface->setGeometry(QRect(available.topLeft() + QPoint(23, 31),
                                   QSize(681, 461).boundedTo(available.size())));
        flushEvents();
        remembered = surface->geometry();
        window.findChild<AdModal*>()->rejectButton()->click();
        const auto saved = settings.translationWindowGeometry();
        require(saved && saved->normalGeometry == remembered,
                "footer close saves the last visible position and size");
        flushEvents();
        for (int reopen = 0; reopen < 3; ++reopen) {
            window.showTranslation(QStringLiteral("reopen"), qApp->primaryScreen());
            flushEvents();
            require(surfaceFor(window)->geometry() == remembered,
                    "repeated reopening restores geometry without position drift");
            window.showTranslation(QStringLiteral("replace while open"), qApp->primaryScreen());
            require(surfaceFor(window)->geometry() == remembered,
                    "another translation preserves the current open window geometry");
            window.close();
            flushEvents();
        }
    }
    {
        StandaloneTranslationWindow window(&client);
        window.showTranslation(QStringLiteral("recreated"), qApp->primaryScreen());
        flushEvents();
        QWidget* surface = surfaceFor(window);
        require(surface->geometry() == remembered,
                "recreated translation window restores the persisted geometry");
        surface->move(remembered.topLeft() + QPoint(7, 9));
        flushEvents();
        remembered = surface->geometry();
        // Destruction must capture the latest placement even without an explicit close.
    }
    require(settings.translationWindowGeometry()->normalGeometry == remembered,
            "destroying an open translation window saves its position");
    flushEvents();
    {
        StandaloneTranslationWindow window(&client);
        window.showTranslation(QStringLiteral("minimized"), qApp->primaryScreen());
        flushEvents();
        QWidget* surface = surfaceFor(window);
        require(surface->geometry() == remembered, "destructor geometry is restored");
        surface->showMinimized();
        flushEvents();
        window.close();
        require(settings.translationWindowGeometry()->normalGeometry == remembered,
                "closing while minimized saves the normal position and size");
        flushEvents();
        window.showTranslation(QStringLiteral("restore minimized"), qApp->primaryScreen());
        flushEvents();
        require(surfaceFor(window)->geometry() == remembered && !surfaceFor(window)->isMinimized(),
                "reopening after minimizing restores a visible normal window");
    }
    flushEvents();
    clearGeometry();
    require(settings.setTranslationWindowSize(QSize(680, 460)), "seed legacy translation size");
    {
        StandaloneTranslationWindow window(&client);
        window.showTranslation(QStringLiteral("legacy"), qApp->primaryScreen());
        flushEvents();
        QWidget* surface = surfaceFor(window);
        require(surface->size() == QSize(680, 460).boundedTo(available.size()) &&
                    (surface->geometry().center() - available.center()).manhattanLength() <= 2,
                "legacy size preferences remain centered until a position is saved");
    }
    flushEvents();
    require(configuration.setValue(QStringLiteral("interface/translation_window_geometry"),
                                   QJsonObject{{QStringLiteral("x"), QStringLiteral("invalid")}}),
            "seed malformed translation geometry");
    {
        StandaloneTranslationWindow window(&client);
        window.showTranslation(QStringLiteral("invalid geometry"), qApp->primaryScreen());
        flushEvents();
        require(surfaceFor(window)->size() == QSize(680, 460).boundedTo(available.size()),
                "malformed geometry falls back to the legacy size");
    }
    flushEvents();
    for (const QRect& saved :
         {QRect(50000, 40000, 681, 461), QRect(available.topLeft(), QSize(10000, 10000)),
          QRect(available.topLeft(), QSize(40, 40))}) {
        require(settings.setTranslationWindowGeometry(saved), "seed geometry to fit to display");
        StandaloneTranslationWindow window(&client);
        window.showTranslation(QStringLiteral("fit geometry"), qApp->primaryScreen());
        flushEvents();
        QWidget* surface = surfaceFor(window);
        require(available.contains(surface->geometry()) &&
                    surface->size() ==
                        saved.size().expandedTo(QSize(650, 400)).boundedTo(available.size()),
                "remembered geometry fits the current screen and minimum window size");
        window.close();
        flushEvents();
    }
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir directory;
    auto& storage = storage::ApplicationStorage::instance();
    require(directory.isValid() &&
                storage.initialize({directory.path(), directory.path(), 60000}).success,
            "initialize isolated standalone translation storage");
    require(storage.configuration().setValue(QStringLiteral("screenshot_translation/model"),
                                             QStringLiteral("general")),
            "select the server fixture for translation UI tests");
    styles::ThemeManager::instance().initialize(app);
    if (app.arguments().contains(QStringLiteral("--native-display-check"))) {
        nativeDisplayCheck();
        storage.shutdown();
        return 0;
    }
#ifdef Q_OS_MACOS
    standardCloseAndReopen();
#endif
    directTextRouting();
    routingAndCancellation();
    pendingStandaloneHandoffs();
    pageActionsAndLifecycle();
    windowPinMemory();
    windowGeometryMemory();
    storage.shutdown();
    return 0;
}
