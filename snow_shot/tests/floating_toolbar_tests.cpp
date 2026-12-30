#include "snow_shot/platform/focusedwindowmonitor.h"
#include "snow_shot/presentation/floatingtoolbarcontroller.h"
#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/presentation/floatingtoolbarplacement.h"
#include "snow_shot/presentation/screenshottoolbarmainpanel.h"
#include "snow_shot/presentation/globalshortcutmanager.h"
#include "snow_shot/presentation/settings/settingsbackend.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/presentation/screenshottoolbarlayoutmodel.h"
#include "snow_shot/presentation/screenshotcontentdrop.h"
#include "snow_shot/platform/focusedfullscreenwindow.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/floatingtoolbarsettings.h"
#include "snow_shot/shortcuts/shortcutdisplayservice.h"
#include "toolbar_tooltip_test_support.h"
#include "widgets/tooltip.h"
#include "widgets/button.h"
#include "widgets/context_menu.h"
#include "widgets/popover.h"
#include "widgets/message.h"
#include "widgets/notification.h"

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCursor>
#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QEnterEvent>
#include <QHelpEvent>
#include <QHoverEvent>
#include <QJsonDocument>
#include <QJsonArray>
#include <QMenu>
#include <QPointer>
#include <QMimeData>
#include <QMouseEvent>
#include <QScreen>
#include <QTemporaryDir>
#include <QTimer>
#include <QTranslator>
#include <QDir>
#include <QFile>
#include <QUrl>
#include <QWindow>
#include <algorithm>
#include <cstdlib>
#include <iostream>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dwmapi.h>
#endif

using namespace snow_shot::presentation;
namespace storage = snow_shot::storage;
namespace geometry = snow_shot::presentation::floating_toolbar;
namespace {
struct OptionalAction {
    const char* id;
    const char* label;
};
const QVector<OptionalAction> kOptionalActions{
    {"screenshot-history", "Screenshot history"},
    {"global-canvas", "Full-screen canvas"},
    {"stitch-selected-images", "Stitch selected images"},
    {"split-selected-images", "Split selected images"},
    {"edit-selected-images", "Edit selected images"},
};

void require(bool result, const char* message) {
    if (!result) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
void pump() {
    for (int iteration = 0; iteration < 5; ++iteration)
        QCoreApplication::processEvents();
}
QWidget* window(const char* name) {
    for (auto* widget : QApplication::topLevelWidgets())
        if (widget->objectName() == QLatin1String(name))
            return widget;
    return nullptr;
}
void timer(FloatingToolbarController& controller, const char* name) {
    auto* found = controller.findChild<QTimer*>(QString::fromLatin1(name));
    require(found, "named interaction timer exists");
    found->stop();
    QMetaObject::invokeMethod(found, "timeout", Qt::DirectConnection);
    pump();
}
void mouse(QWidget* target, QEvent::Type type, const QPoint& global, Qt::MouseButton button,
           Qt::MouseButtons buttons) {
    QMouseEvent event(type, QPointF(target->mapFromGlobal(global)), QPointF(global), button,
                      buttons, Qt::NoModifier);
    QApplication::sendEvent(target, &event);
}
void click(QWidget* target) {
    const QPoint global = target->mapToGlobal(target->rect().center());
    mouse(target, QEvent::MouseButtonPress, global, Qt::LeftButton, Qt::LeftButton);
    mouse(target, QEvent::MouseButtonRelease, global, Qt::LeftButton, Qt::NoButton);
    pump();
}
adqt::widgets::AdContextMenu* context(QWidget* target) {
    QContextMenuEvent event(QContextMenuEvent::Mouse, target->rect().center(),
                            target->mapToGlobal(target->rect().center()));
    QApplication::sendEvent(target, &event);
    pump();
    return qobject_cast<adqt::widgets::AdContextMenu*>(window("floatingToolbarContextMenu"));
}
void verifySettings() {
    const storage::FloatingToolbarSettings stored;
    require(!stored.enabled() && !stored.toolbarMode() && stored.hideInFullscreen() &&
                stored.hideDuringCapture() && stored.opacity() == 50,
            "initial floating toolbar preferences");
    const auto defaults = storage::defaultFloatingToolbarLayout();
    require(storage::ScreenshotToolbarSettings().layout(
                storage::ScreenshotToolbarLayoutKind::FloatingTools) == defaults,
            "stored default layout equals editor default");
    require(defaults.positions.size() == 4 &&
                defaults.positions.back().back() == QStringLiteral("text-recognition"),
            "default row contains four positions with OCR as group entry");
    require(defaults.hidden.contains(QStringLiteral("save-as-file")), "save-as-file starts hidden");
    for (const auto& action : kOptionalActions) {
        const QString id = QString::fromLatin1(action.id);
        require(defaults.hidden.count(id) == 1 &&
                    std::none_of(defaults.positions.cbegin(), defaults.positions.cend(),
                                 [&id](const auto& position) { return position.contains(id); }),
                "optional desktop actions start hidden exactly once");
        const auto exposed = toolbar_layout::moveItemToPosition(
            defaults, storage::ScreenshotToolbarLayoutKind::FloatingTools, id, 0);
        require(exposed.positions.front() == QStringList{id} && !exposed.hidden.contains(id),
                "the floating editor can expose each optional action");
        const auto hiddenAgain = toolbar_layout::moveItemToHidden(
            exposed, storage::ScreenshotToolbarLayoutKind::FloatingTools, id,
            static_cast<int>(defaults.hidden.indexOf(id)));
        require(hiddenAgain == defaults, "hiding an optional action restores its original layout");
    }
    // A configuration from before these actions existed must keep its custom positions.
    auto legacy = defaults;
    legacy.positions.swapItemsAt(0, 1);
    for (const auto& action : kOptionalActions)
        legacy.hidden.removeAll(QString::fromLatin1(action.id));
    legacy.hidden.removeIf([](const QString& id) {
        return id.startsWith(QLatin1String("global_shortcuts/"));
    });
    require(toolbar_layout::normalizedLayout(legacy,
                                             storage::ScreenshotToolbarLayoutKind::FloatingTools)
                    .positions == legacy.positions,
            "editor normalization preserves legacy custom positions");
    QJsonArray legacyPositions;
    for (const auto& position : legacy.positions)
        legacyPositions.append(QJsonArray::fromStringList(position));
    auto document = storage::ConfigurationSchema::completeDefaultDocument();
    document.insert(QStringLiteral("floating_toolbar"),
                    QJsonObject{{QStringLiteral("layout"),
                                 QJsonObject{{QStringLiteral("positions"), legacyPositions},
                                             {QStringLiteral("hidden"),
                                              QJsonArray::fromStringList(legacy.hidden)}}}});
    QTemporaryDir legacyDirectory;
    const QString legacyPath = legacyDirectory.filePath(QStringLiteral("configuration.json"));
    {
        QFile file(legacyPath);
        require(file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(document).toJson()) > 0,
                "write a configuration predating optional desktop actions");
    }
    storage::ConfigurationStore upgraded(legacyPath, true, true);
    const auto upgradedLayout =
        upgraded.value(QStringLiteral("floating_toolbar/layout")).toObject();
    require(upgradedLayout.value(QStringLiteral("positions")) == legacyPositions &&
                upgradedLayout.value(QStringLiteral("hidden")) ==
                    QJsonArray::fromStringList(defaults.hidden),
            "loading an older layout appends new actions to hidden tools without reordering it");
    auto hidden = toolbar_layout::moveItemToHidden(
        defaults, storage::ScreenshotToolbarLayoutKind::FloatingTools, QStringLiteral("screenshot"),
        0);
    auto grouped = toolbar_layout::stackItemInPosition(
        hidden, storage::ScreenshotToolbarLayoutKind::FloatingTools, QStringLiteral("save-as-file"),
        0, 0);
    require(grouped.positions[0].contains(QStringLiteral("save-as-file")) &&
                grouped.hidden.contains(QStringLiteral("screenshot")),
            "floating editor supports hiding and regrouping");
    require(storage::ScreenshotToolbarSettings().setLayout(
                storage::ScreenshotToolbarLayoutKind::FloatingTools, grouped),
            "custom layout commits");
    require(storage::ScreenshotToolbarSettings().layout(
                storage::ScreenshotToolbarLayoutKind::FloatingTools) == grouped,
            "layout persists without changing group order");
    GlobalShortcutManager manager;
    settings::BuiltInSettingsBackend backend(manager);
    settings::SettingsRuntimeSession session(settings::builtInSettingsRegistry(), backend);
    require(session.sliderValue(settings::SettingsSliderBinding::FloatingToolbarOpacity) == 50,
            "toolbar opacity defaults to 50 percent in settings");
    require(session.applySliderValue(settings::SettingsSliderBinding::FloatingToolbarOpacity, 75) &&
                stored.opacity() == 75,
            "settings runtime persists toolbar opacity");
    QTemporaryDir exportedDirectory;
    const QString exportPath = exportedDirectory.filePath(QStringLiteral("opacity.json"));
    {
        storage::ConfigurationStore exported(exportPath, false, true, 0);
        require(exported.applySnapshot(
                    storage::ApplicationStorage::instance().configuration().snapshot()) &&
                    exported.flushNow().success,
                "toolbar opacity exports with configuration");
    }
    storage::ConfigurationStore imported(exportPath, true, true);
    require(imported.value(QStringLiteral("floating_toolbar/opacity")).toInt() == 75,
            "toolbar opacity survives configuration reload");
    require(
        session.applySwitchValue(settings::SettingsSwitchBinding::FloatingToolbarEnabled, true) &&
            stored.enabled(),
        "settings runtime writes visibility");
    require(backend.resetSection(settings::SettingsSectionReset::FloatingToolbar) &&
                !stored.enabled(),
            "the unified toolbar reset turns the toolbar off");
    require(stored.opacity() == 50, "interface section reset restores default toolbar opacity");
    require(storage::ScreenshotToolbarSettings().layout(
                storage::ScreenshotToolbarLayoutKind::FloatingTools) == defaults,
            "reset restores hidden tools and grouping");
    const auto& catalog = settings::builtInSettingsRegistry().catalog();
    require(catalog.validationErrors().isEmpty(), "settings catalog validates");
    const auto* desktopTools = catalog.page(QStringLiteral("desktop-tools"));
    require(desktopTools != nullptr, "desktop tools settings page exists");
    require(desktopTools->sections.size() == 4 &&
                desktopTools->sections.at(0).id == QStringLiteral("tray") &&
                desktopTools->sections.at(1).id == QStringLiteral("image-editing-action-toolbar") &&
                desktopTools->sections.at(2).id == QStringLiteral("floating-toolbar") &&
                desktopTools->sections.at(2).items.size() == 4 &&
                desktopTools->sections.at(2).items.at(0).id ==
                    QStringLiteral("floating-toolbar.enabled") &&
                desktopTools->sections.at(2).items.at(1).id ==
                    QStringLiteral("floating-toolbar.drop-behavior") &&
                desktopTools->sections.at(3).id == QStringLiteral("wheel-menu"),
            "Image editing follows Tray and the floating toolbar precedes Wheel Menu");
}
void verifyHoverMovementWithoutEnter() {
    const storage::FloatingToolbarSettings stored;
    stored.setHideInFullscreen(false);
    stored.setToolbarMode(false);
    stored.setOpacity(50);
    for (const bool overHandle : {false, true}) {
        stored.setEnabled(false);
        snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
        FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
        stored.setEnabled(true);
        pump();
        auto* icon = window("floatingToolbarIconWindow");
        require(icon && icon->isVisible(), "icon mode must expose its hover surface");
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(icon, &leave);
        auto* reveal = controller.findChild<QTimer*>(QStringLiteral("floatingToolbarRevealTimer"));
        require(reveal && !reveal->isActive(), "leaving the icon must cancel pending reveal");
        QWidget* target =
            overHandle
                ? icon->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"))
                : icon;
        require(target, "the hover target must exist");
        const QPoint local = target->rect().center();
        QHoverEvent move(QEvent::HoverMove, local, target->mapToGlobal(local), QPointF(-1, -1),
                         Qt::NoModifier);
        QApplication::sendEvent(target, &move);
        require(reveal->isActive(), "hover movement without Enter must schedule toolbar reveal");
        const auto deadline = reveal->id();
        QApplication::sendEvent(target, &move);
        require(reveal->id() == deadline,
                "continued hover movement must preserve the toolbar reveal deadline");
        require(qAbs(icon->windowOpacity() - 1.0) < 0.005,
                "hover movement over the surface or handle must restore full opacity");
        timer(controller, "floatingToolbarRevealTimer");
        auto* toolbar = window("floatingToolbarWindow");
        require(toolbar && toolbar->isVisible(), "the hover deadline must reveal the toolbar");
        require(qAbs(toolbar->windowOpacity() - 1.0) < 0.005,
                "the first reveal must create a fully opaque toolbar");
        stored.setEnabled(false);
        pump();
    }
}

void verifyOpacity() {
    const storage::FloatingToolbarSettings stored;
    stored.setHideInFullscreen(false);
    stored.setToolbarMode(true);
    stored.setOpacity(50);
    snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
    FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
    stored.setEnabled(true);
    pump();
    auto* toolbar = window("floatingToolbarWindow");
    require(toolbar && toolbar->isVisible(), "toolbar exists for opacity test");
    const auto expectOpacity = [](QWidget* surface, qreal expected, const char* message) {
        // QWidget stores native opacity with eight-bit precision.
        require(qAbs(surface->windowOpacity() - expected) < 0.005, message);
    };
    const auto leave = [](QWidget* surface) {
        QEvent event(QEvent::Leave);
        QApplication::sendEvent(surface, &event);
    };
    const auto enter = [](QWidget* surface) {
        QEnterEvent event(QPointF(1, 1), QPointF(1, 1), surface->mapToGlobal(QPoint(1, 1)));
        QApplication::sendEvent(surface, &event);
    };
    leave(toolbar);
    expectOpacity(toolbar, 0.5, "idle toolbar uses the default 50 percent opacity");
    enter(toolbar);
    expectOpacity(toolbar, 1.0, "hover restores full toolbar opacity");
    auto* handle = toolbar->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
    require(handle, "toolbar contains its snowflake handle");
    leave(handle);
    expectOpacity(toolbar, 1.0, "moving between toolbar children does not dim the toolbar");
    stored.setOpacity(75);
    pump();
    expectOpacity(toolbar, 1.0, "changing idle opacity preserves full opacity while hovered");
    leave(toolbar);
    expectOpacity(toolbar, 0.75, "leaving the toolbar restores the configured opacity");
    stored.setOpacity(25);
    pump();
    expectOpacity(toolbar, 0.25, "opacity changes apply immediately to an idle toolbar");
    stored.setOpacity(10);
    pump();
    expectOpacity(toolbar, 0.1, "minimum opacity keeps the toolbar discoverable");
    enter(toolbar);
    expectOpacity(toolbar, 1.0, "hover restores full opacity from the minimum setting");
    stored.setOpacity(100);
    pump();
    leave(toolbar);
    expectOpacity(toolbar, 1.0, "100 percent keeps the idle toolbar opaque");
    stored.setOpacity(50);
    stored.setToolbarMode(false);
    pump();
    auto* icon = window("floatingToolbarIconWindow");
    require(icon && icon->isVisible(), "icon mode is visible");
    require(snow_shot::tests::showsToolbarTooltip(icon->findChild<QAbstractButton*>()),
            "the collapsed toolbar icon uses the same tooltip appearance");
    leave(icon);
    expectOpacity(icon, 0.5, "icon mode uses the configured idle opacity");
    enter(icon);
    expectOpacity(icon, 1.0, "hover restores full icon opacity");
    timer(controller, "floatingToolbarRevealTimer");
    require(toolbar->isVisible(), "hover reveals the expanded toolbar");
    expectOpacity(toolbar, 1.0, "icon hover keeps the newly revealed toolbar opaque");
    auto* retreat = controller.findChild<QTimer*>(QStringLiteral("floatingToolbarRetreatTimer"));
    leave(icon);
    require(retreat && retreat->isActive(), "leaving the icon schedules collapse");
    expectOpacity(toolbar, 1.0, "crossing from the icon to the toolbar must not dim it");
    enter(toolbar);
    require(!retreat->isActive(), "entering the expanded toolbar cancels collapse");
    expectOpacity(icon, 1.0, "toolbar hover keeps the icon opaque after leaving the icon");
    expectOpacity(toolbar, 1.0, "expanded toolbar remains opaque on hover");
    stored.setOpacity(25);
    pump();
    expectOpacity(icon, 1.0, "opacity settings preserve shared icon hover opacity");
    expectOpacity(toolbar, 1.0, "opacity settings preserve shared toolbar hover opacity");
    enter(icon);
    leave(toolbar);
    expectOpacity(toolbar, 1.0, "returning to the icon keeps the expanded toolbar opaque");
    leave(icon);
    require(retreat->isActive() && toolbar->isVisible(), "collapse waits for the retreat timer");
    expectOpacity(icon, 1.0, "the icon stays opaque until collapse");
    expectOpacity(toolbar, 1.0, "the expanded toolbar stays opaque until collapse");
    const auto opacityCheck = QObject::connect(
        toolbar->windowHandle(), &QWindow::opacityChanged, toolbar, [toolbar](qreal opacity) {
            require(!toolbar->isVisible() || opacity == 1.0,
                    "collapse must hide the toolbar before lowering its opacity");
        });
    timer(controller, "floatingToolbarRetreatTimer");
    QObject::disconnect(opacityCheck);
    require(!toolbar->isVisible(), "the retreat deadline hides the expanded toolbar");
    expectOpacity(icon, 0.25, "collapse restores the configured idle icon opacity");

    QPointer<adqt::widgets::AdContextMenu> menu = context(icon);
    require(menu && menu->isVisible(), "toolbar context menu opens for opacity test");
    leave(icon);
    expectOpacity(icon, 1.0, "context menu interaction keeps the icon opaque");
    menu->dismissPopup();
    pump();
    expectOpacity(icon, 0.25, "closing the context menu restores idle icon opacity");

    enter(icon);
    timer(controller, "floatingToolbarRevealTimer");
    const auto popovers = toolbar->findChildren<adqt::widgets::AdPopover*>();
    require(!popovers.isEmpty(), "toolbar has a grouped tool popover for opacity test");
    auto* popover = popovers.front();
    popover->show();
    pump();
    require(popover->isVisible(), "tool group popover opens for opacity test");
    leave(icon);
    leave(toolbar);
    expectOpacity(icon, 1.0, "tool group popover interaction keeps the icon opaque");
    expectOpacity(toolbar, 1.0, "tool group popover interaction keeps the toolbar opaque");
    popover->hide();
    pump();
    expectOpacity(icon, 1.0, "closing the popover keeps the icon opaque until collapse");
    expectOpacity(toolbar, 1.0, "closing the popover keeps the toolbar opaque until collapse");
    enter(toolbar);
    const auto waitForHide = controller.beginCaptureActivity(QStringLiteral("opacity-test"));
#ifdef Q_OS_WIN
    require(bool(waitForHide), "a visible desktop toolbar supplies an acquisition fence");
#endif
    require(!controller.beginCaptureActivity(QStringLiteral("opacity-test")),
            "an already hidden toolbar requires no additional wait");
    require(!icon->isVisible() && !toolbar->isVisible(), "capture hides hovered toolbar surfaces");
    expectOpacity(icon, 0.25, "hidden toolbar cannot retain shared hover opacity");
    controller.setCaptureActive(QStringLiteral("opacity-test"), false);
    pump();
    leave(icon);
    expectOpacity(icon, 0.25, "restored idle icon has no stale toolbar hover state");

    enter(icon);
    timer(controller, "floatingToolbarRevealTimer");
    stored.setToolbarMode(true);
    pump();
    leave(toolbar);
    expectOpacity(toolbar, 0.25, "toolbar mode does not inherit the icon's expanded state");
    stored.setEnabled(false);
    pump();
}

void verifyPlacement() {
    for (const QRect bounds :
         {QRect(-1920, -300, 1920, 1080), QRect(0, 0, 800, 600), QRect(1920, 200, 2560, 1400)}) {
        for (const int size : {38, 48, 72}) {
            const QSize extent(size, size);
            for (const QPointF fraction : {QPointF(0, 0), QPointF(1, 1), QPointF(0.37, 0.81)}) {
                const auto restored = geometry::restore(fraction, extent, bounds);
                require(bounds.contains(QRect(restored, extent)),
                        "restored icon is inside monitor work area");
                require(geometry::restore(geometry::remember(restored, extent, bounds), extent,
                                          bounds) == restored,
                        "placement round trips at differing scales and negative origins");
            }
            auto left = geometry::dock(bounds.topLeft() + QPoint(12, 80), extent, bounds);
            require(left.x() == bounds.left() &&
                        geometry::tucked(left, extent, bounds).x() == bounds.left() - size / 2,
                    "left edge hides exactly half");
            auto right = geometry::dock(bounds.topRight() + QPoint(-size - 10, 80), extent, bounds);
            require(geometry::rightSide(right, extent, bounds) &&
                        geometry::tucked(right, extent, bounds).x() == right.x() + size / 2,
                    "right edge hides exactly half");
            auto middle = geometry::restore({0.5, 0}, extent, bounds);
            require(geometry::tucked(middle, extent, bounds) == middle, "top edge does not tuck");
        }
    }
    require(geometry::constrain(QPoint(-300, 900), QSize(500, 90), QRect(0, 0, 120, 80)) ==
                QPoint(),
            "oversized content clamps deterministically on a constrained work area");
}
void verifyContentDrops(const QString& visualDirectory = {}) {
    const storage::FloatingToolbarSettings stored;
    stored.setHideInFullscreen(false);
    snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
    FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
    stored.setEnabled(true);
    ScreenshotClipboardContentSnapshot captured;
    QStringList capturedPaths;
    int delivered = 0;
    QObject::connect(&controller, &FloatingToolbarController::contentDropped, &controller,
                     [&](const auto& snapshot, const auto& paths) {
                         captured = snapshot;
                         capturedPaths = paths;
                         ++delivered;
                     });
    QApplication::clipboard()->setText(QStringLiteral("preserved clipboard"));
    for (const bool toolbarMode : {false, true}) {
        stored.setToolbarMode(toolbarMode);
        pump();
        auto* target = window(toolbarMode ? "floatingToolbarWindow" : "floatingToolbarIconWindow");
        require(target && target->isVisible(), "content drop surface is visible");
        auto* handle =
            target->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
        require(handle, "drop surface contains its icon handle");
        // Offscreen windows can assign initial focus, which is lost when hidden.
        handle->clearFocus();
        const QImage idle = handle->grab().toImage();
        const auto saveFrame = [&](const QString& name, const QImage& frame) {
            if (!visualDirectory.isEmpty()) {
                QDir().mkpath(visualDirectory);
                require(frame.save(QDir(visualDirectory)
                                       .filePath(QStringLiteral("drop-%1-%2.png")
                                                     .arg(toolbarMode ? QStringLiteral("toolbar")
                                                                      : QStringLiteral("icon"),
                                                          name))),
                        "drop feedback visual frame saves");
            }
        };
        saveFrame(QStringLiteral("idle"), idle);
        const auto dragEnter = [&](const QMimeData& mime) {
            const int before = delivered;
            QDragEnterEvent enter(QPointF(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                                  Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(target, &enter);
            require(enter.isAccepted() && enter.dropAction() == Qt::CopyAction,
                    "content drag is accepted as copy");
            const QImage ready = handle->grab().toImage();
            require(ready != idle && delivered == before,
                    "acceptable content highlights the icon before release without dispatching");
            require(qAbs(target->windowOpacity() - 1.0) < 0.005,
                    "dragging acceptable content makes the drop surface fully opaque");
            QDragMoveEvent move(QPointF(12, 12), Qt::CopyAction | Qt::MoveAction, &mime,
                                Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(target, &move);
            require(move.isAccepted() && move.dropAction() == Qt::CopyAction &&
                        handle->grab().toImage() == ready && delivered == before,
                    "drag movement retains the ready highlight and copy action");
            saveFrame(QStringLiteral("ready"), ready);
        };
        const auto drop = [&](const QMimeData& mime) {
            const int before = delivered;
            dragEnter(mime);
            QDropEvent event(QPointF(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                             Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(target, &event);
            require(event.isAccepted() && event.dropAction() == Qt::CopyAction &&
                        delivered == before + 1,
                    "content drop dispatches once as copy");
            require(handle->grab().toImage() == idle,
                    "release clears the drag highlight without a post-drop animation");
        };
        QMimeData text;
        text.setText(QStringLiteral("Dropped text"));
        drop(text);
        auto decoded = decodeScreenshotDropContent(captured);
        require(decoded && decoded->isFormattedText() && decoded->plainText == text.text() &&
                    capturedPaths.isEmpty(),
                "text drop preserves and renders the text");
        const auto identity = decoded->sourceIdentity.key;
        require(decodeScreenshotDropContent(captured)->sourceIdentity.key == identity,
                "repeated text drops share a duplicate identity");
        text.setText(QStringLiteral("Different text"));
        drop(text);
        require(decodeScreenshotDropContent(captured)->sourceIdentity.key != identity,
                "different text drops have different identities");
        QMimeData html;
        html.setHtml(QStringLiteral("<b>Dropped HTML</b>"));
        drop(html);
        decoded = decodeScreenshotDropContent(captured);
        require(decoded && decoded->isFormattedText() &&
                    decoded->originalContent.html == html.html(),
                "HTML drops retain formatted source");
        QMimeData files;
        files.setUrls({QUrl::fromLocalFile(QStringLiteral("/text.TXT")),
                       QUrl::fromLocalFile(QStringLiteral("/page.HTML")),
                       QUrl::fromLocalFile(QStringLiteral("/page.htm")),
                       QUrl::fromLocalFile(QStringLiteral("/ignore.pdf"))});
        drop(files);
        require(capturedPaths.size() == 3 && !captured.isValid(),
                "file drops dispatch supported paths without GUI-thread file reads");
        QMimeData image;
        QImage pixels(4, 4, QImage::Format_ARGB32_Premultiplied);
        pixels.fill(Qt::red);
        image.setImageData(pixels);
        drop(image);
        require(captured.isValid() && capturedPaths.isEmpty(), "image drops confirm acceptance");
        QDragEnterEvent move(QPointF(10, 10), Qt::MoveAction, &text, Qt::LeftButton,
                             Qt::NoModifier);
        QApplication::sendEvent(target, &move);
        require(!move.isAccepted(), "move-only drops are rejected");
        QMimeData unsupported;
        unsupported.setUrls({QUrl::fromLocalFile(QStringLiteral("/ignore.pdf"))});
        QDragEnterEvent invalid(QPointF(10, 10), Qt::CopyAction, &unsupported, Qt::LeftButton,
                                Qt::NoModifier);
        QApplication::sendEvent(target, &invalid);
        require(!invalid.isAccepted(), "unsupported files are not treated as URL text");
        require(handle->grab().toImage() == idle, "rejected content does not highlight the icon");
        dragEnter(text);
        QDragMoveEvent moveOnly(QPointF(12, 12), Qt::MoveAction, &text, Qt::LeftButton,
                                Qt::NoModifier);
        QApplication::sendEvent(target, &moveOnly);
        require(!moveOnly.isAccepted() && handle->grab().toImage() == idle,
                "losing the copy action during a drag clears the ready highlight");
        QDragMoveEvent copyAgain(QPointF(12, 12), Qt::CopyAction, &text, Qt::LeftButton,
                                 Qt::NoModifier);
        QApplication::sendEvent(target, &copyAgain);
        require(copyAgain.isAccepted() && handle->grab().toImage() != idle,
                "restoring the copy action during a drag restores the highlight");
        QDragLeaveEvent leave;
        QApplication::sendEvent(target, &leave);
        require(handle->grab().toImage() == idle, "leaving or cancelling a drag clears feedback");
        dragEnter(text);
        controller.setCaptureActive(QStringLiteral("drop-feedback-test"), true);
        controller.setCaptureActive(QStringLiteral("drop-feedback-test"), false);
        pump();
        saveFrame(QStringLiteral("restored"), handle->grab().toImage());
        require(handle->grab().toImage() == idle,
                "restoring the toolbar does not replay stale feedback");
        if (!toolbarMode) {
            timer(controller, "floatingToolbarRevealTimer");
            target = window("floatingToolbarWindow");
            require(target && target->isVisible(), "expanded drop surface is visible");
            drop(text);
            require(handle->grab().toImage() == idle,
                    "drops on the expanded toolbar clear the docked icon highlight");
            dragEnter(text);
            timer(controller, "floatingToolbarRetreatTimer");
            require(target->isVisible() && handle->grab().toImage() != idle,
                    "expanded toolbar stays available throughout an acceptable drag");
            QDragLeaveEvent expandedLeave;
            QApplication::sendEvent(target, &expandedLeave);
            require(handle->grab().toImage() == idle,
                    "leaving the expanded toolbar clears the docked icon highlight");
        }
    }
    require(QApplication::clipboard()->text() == QStringLiteral("preserved clipboard"),
            "all content drops preserve the clipboard");
    stored.setEnabled(false);
    stored.setToolbarMode(false);
    stored.setHideInFullscreen(true);
}

void verifyImageDrops() {
    const storage::FloatingToolbarSettings stored;
    snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
    FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
    stored.setEnabled(true);
    using Action = FloatingToolbarImageAction;
    int pinCount = 0;
    int imageCount = 0;
    Action action = Action::Stitch;
    ScreenshotClipboardContentSnapshot snapshot;
    QStringList paths;
    QObject::connect(&controller, &FloatingToolbarController::contentDropped, &controller,
                     [&] { ++pinCount; });
    QObject::connect(&controller, &FloatingToolbarController::imageContentDropped, &controller,
                     [&](Action selected, ScreenshotClipboardContentSnapshot captured,
                         QStringList files,
                         const std::shared_ptr<ImageStitchingImportReservation>& reservation) {
                         ++imageCount;
                         action = selected;
                         snapshot = std::move(captured);
                         paths = std::move(files);
                         require((snapshot.isValid() || !snapshot.encodedAppearance.isEmpty()) ==
                                     bool(reservation),
                                 "both inline pixels and file outlines carry their reservation");
                     });

    QMimeData text;
    text.setText(QStringLiteral("Dropped text"));
    text.setHtml(QStringLiteral("<b>Dropped text</b>"));
    QMimeData unsupported;
    unsupported.setData(QStringLiteral("image/svg+xml"), QByteArrayLiteral("<svg/>"));
    unsupported.setUrls({QUrl::fromLocalFile(QStringLiteral("/note.txt")),
                         QUrl(QStringLiteral("https://example.invalid/image.png"))});
    const auto first = QUrl::fromLocalFile(QStringLiteral("/first.PNG"));
    const auto second = QUrl::fromLocalFile(QStringLiteral("/second.webp"));
    QImage pixels(4, 4, QImage::Format_ARGB32_Premultiplied);
    pixels.fill(Qt::red);
    QMimeData mixed;
    mixed.setUrls({first, unsupported.urls().first(), second, unsupported.urls().last()});
    mixed.setImageData(pixels);
    ScreenshotClipboardAppearance appearance;
    appearance.rasterSize = pixels.size();
    appearance.borderAppearance =
        snow_shot::ImageFrame{pixels.size(), QRectF(1, 1, 2, 2), 1, true, {}};
    appearance.filePath = screenshotClipboardFilePath(first.toLocalFile());
    appearance.fileSize = 123;
    appearance.fileModifiedMs = 456;
    setScreenshotClipboardAppearance(mixed, appearance);
    QMimeData image;
    image.setImageData(pixels);
    image.setHtml(text.html());
    QMimeData encoded;
    encoded.setData(QStringLiteral("image/png"), QByteArrayLiteral("corrupt PNG data"));
    encoded.setText(text.text());
    const std::pair<const char*, Action> choices[] = {
        {"image_stitching", Action::Stitch},
        {"image_splitting", Action::Split},
        {"image_editing", Action::Edit},
    };

    QApplication::clipboard()->setText(QStringLiteral("preserved clipboard"));
    for (const bool toolbarMode : {false, true}) {
        stored.setToolbarMode(toolbarMode);
        pump();
        auto* target = window(toolbarMode ? "floatingToolbarWindow" : "floatingToolbarIconWindow");
        require(target && target->isVisible(), "image drop surface is visible");
        const auto enter = [&](const QMimeData& mime, Qt::DropActions actions = Qt::CopyAction) {
            QDragEnterEvent event(QPointF(10, 10), actions, &mime, Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(target, &event);
            return event.isAccepted();
        };
        const auto drop = [&](const QMimeData& mime) {
            require(enter(mime), "drop is admitted before release");
            QDropEvent event(QPointF(10, 10), Qt::CopyAction | Qt::MoveAction, &mime,
                             Qt::LeftButton, Qt::ShiftModifier);
            QApplication::sendEvent(target, &event);
            require(event.isAccepted() && event.dropAction() == Qt::CopyAction,
                    "drop uses copy even if the source proposes move");
        };
        require(stored.setDropBehavior(QStringLiteral("pin_to_screen")), "select pin drop mode");
        const int pinsBefore = pinCount;
        drop(text);
        for (const auto& [value, expected] : choices) {
            require(stored.setDropBehavior(QString::fromLatin1(value)), "select image drop mode");
            const int imagesBefore = imageCount;
            require(!enter(text) && !enter(unsupported) && !enter(image, Qt::MoveAction) &&
                        imageCount == imagesBefore,
                    "image modes reject formatted text, unsupported inputs and move-only drops");
            drop(mixed);
            require(imageCount == imagesBefore + 1 && action == expected && !snapshot.isValid() &&
                        paths == QStringList{first.toLocalFile(), second.toLocalFile()},
                    "the selected image action receives only supported local paths in order");
            require(
                !snapshot.appearance &&
                    (expected == Action::Edit) ==
                        decodeScreenshotClipboardAppearance(snapshot.encodedAppearance).has_value(),
                "only the editor receives the encoded file identity and outline");
            drop(image);
            require(imageCount == imagesBefore + 2 && action == expected && paths.isEmpty() &&
                        snapshot.detachedImage == pixels && snapshot.html.isEmpty(),
                    "the selected image action receives inline pixels without HTML");
        }
        drop(encoded);
        require(snapshot.encodedImages.size() == 1 && snapshot.text.isEmpty() &&
                    !ScreenshotClipboardContentReader::decode(snapshot),
                "corrupt image bytes cannot fall back to text rendering");
        require(pinCount == pinsBefore + 1, "image modes never dispatch to the pin action");
    }
    require(QApplication::clipboard()->text() == QStringLiteral("preserved clipboard"),
            "image drops preserve the clipboard");
    stored.setEnabled(false);
    stored.setToolbarMode(false);
    stored.setDropBehavior(QStringLiteral("pin_to_screen"));
}

void verifyDropIdentity() {
    ScreenshotClipboardContentSnapshot first;
    first.detachedImage = QImage(5, 7, QImage::Format_RGB32);
    first.detachedImage.fill(Qt::red);
    auto decoded = decodeScreenshotDropContent(first);
    require(decoded && decoded->sourceIdentity.isValid(),
            "image drops have duplicate-pin identities");
    auto second = first;
    second.detachedImage = first.detachedImage.convertToFormat(QImage::Format_RGBA8888);
    auto equivalent = decodeScreenshotDropContent(second);
    require(equivalent && equivalent->sourceIdentity == decoded->sourceIdentity,
            "identical pixels across formats use the same duplicate-pin identity");
    second.detachedImage.setPixelColor(1, 1, Qt::blue);
    auto different = decodeScreenshotDropContent(second);
    require(different && different->sourceIdentity != decoded->sourceIdentity,
            "different images do not collide in duplicate-pin preferences");
    require(!decodeScreenshotDropContent(first, [] { return true; }),
            "cancelled image decoding is discarded");
}

void verifyCustomizedActions() {
    const storage::FloatingToolbarSettings stored;
    stored.setToolbarMode(true);
    stored.setHideInFullscreen(false);
    const auto ids = storage::floatingToolbarItemIds();
    const storage::ScreenshotToolbarLayout allTools{{ids}, {}};
    constexpr auto kind = storage::ScreenshotToolbarLayoutKind::FloatingTools;
    const storage::ScreenshotToolbarSettings toolbarSettings;
    require(toolbarSettings.setLayout(kind, allTools),
            "all floating tools can be combined into one position");
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES && SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    const storage::ExtendedFeaturesSettings extended;
    const bool wasTranslationEnabled = extended.translationPageEnabled();
    require(extended.setTranslationPageEnabled(false), "start with selected text disabled");
#endif
    snow_shot::platform::FocusedWindowMonitor focusMonitor;
    FloatingToolbarController controller(focusMonitor);
    QString selected;
    QObject::connect(&controller, &FloatingToolbarController::actionRequested, &controller,
                     [&](const QString& id) { selected = id; });
    stored.setEnabled(true);
    pump();
    auto* toolbar = window("floatingToolbarWindow");
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES && SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    const auto translationId = QStringLiteral("global_shortcuts/translate_selected_text");
    require(toolbar, "the toolbar stays visible with translation disabled");
    auto* disabledPopover = toolbar->findChild<adqt::widgets::AdPopover*>();
    require(disabledPopover, "the remaining group tools still have a popover");
    disabledPopover->show();
    pump();
    auto* disabledContent = disabledPopover->contentWidget();
    require(disabledContent &&
                !disabledContent->findChild<adqt::widgets::AdButton*>(translationId) &&
                toolbarSettings.layout(kind) == allTools,
            "omit the disabled translation tool while keeping its saved position");
    require(extended.setTranslationPageEnabled(true), "enable the selected text tool");
    pump();
#endif
    const auto popovers = toolbar->findChildren<adqt::widgets::AdPopover*>();
    require(popovers.size() == 1, "custom group uses one shared hover popover");
    for (const auto& id : ids) {
        popovers.front()->show();
        pump();
        auto* content = popovers.front()->contentWidget();
        require(content && content->width() <= toolbar->screen()->availableGeometry().width(),
                "a group with every available action fits the screen");
        auto* item = content->findChild<adqt::widgets::AdButton*>(id);
        require(item && item->iconRef().isValid() && !item->toolTip().isEmpty() &&
                    adqt::widgets::AdTooltip::widgetContent(item).shortcut.isEmpty() &&
                    item->accessibleName() == item->toolTip(),
                "every configured tool has a labeled accessible icon in its group");
        if (id == u"screenshot")
            require(snow_shot::tests::showsToolbarTooltip(item),
                    "a floating group option shows an arrowless label");
        item->click();
        require(selected == id, "group dispatches its selected workflow");
        bool repeats = false;
        for (auto* button : toolbar->findChildren<adqt::widgets::AdButton*>())
            repeats |= button->property("floatingToolbarAction").toString() == id;
        require(repeats, "each selected tool becomes the repeated main action");
        if (id == u"screenshot") {
            auto* trigger = popovers.front()->sourceWidget();
            const storage::GlobalShortcutSettings keys;
            const auto original = keys.bindings(GlobalShortcutAction::Screenshot);
            const auto shortcut = [trigger] {
                return adqt::widgets::AdTooltip::widgetContent(trigger).shortcut;
            };
            require(trigger &&
                        shortcut() == snow_shot::shortcuts::formatShortcutListDisplayText(original),
                    "the floating action shows its configured global binding");
            require(keys.setBindings(GlobalShortcutAction::Screenshot,
                                     {QStringLiteral("Ctrl+Alt+F10")}) &&
                        !shortcut().isEmpty() &&
                        shortcut() == snow_shot::shortcuts::formatShortcutListDisplayText(
                                          keys.bindings(GlobalShortcutAction::Screenshot)),
                    "a visible floating toolbar follows rebinding");
            require(keys.setBindings(GlobalShortcutAction::Screenshot, {}) &&
                        shortcut().isEmpty() && snow_shot::tests::showsToolbarTooltip(trigger) &&
                        trigger->toolTip() == trigger->accessibleName(),
                    "removing the global shortcut keeps the toolbar style without a badge");
            require(keys.setBindings(GlobalShortcutAction::Screenshot, original),
                    "restore the screenshot shortcut");
        }
    }
    const auto snapshot = storage::ApplicationStorage::instance().configuration().snapshot();
    QTemporaryDir persisted;
    const auto path = persisted.filePath(QStringLiteral("configuration.json"));
    {
        storage::ConfigurationStore exported(path, false, true, 0);
        require(exported.applySnapshot(snapshot) && exported.flushNow().success,
                "floating preferences participate in configuration export");
    }
    storage::ConfigurationStore imported(path, true, true);
    require(imported.value(QStringLiteral("floating_toolbar/layout")) ==
                    snapshot.value(QStringLiteral("floating_toolbar/layout")) &&
                imported.value(QStringLiteral("floating_toolbar/mode")) ==
                    QStringLiteral("toolbar"),
            "mode and layout survive disk reload and configuration import");
    stored.setEnabled(false);
    pump();
#if SNOW_SHOT_ENABLE_EXTENDED_FEATURES && SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    require(extended.setTranslationPageEnabled(wasTranslationEnabled),
            "restore the original translation setting");
#endif
    toolbarSettings.setLayout(kind, storage::defaultFloatingToolbarLayout());
}
void verifyOptionalActions() {
    constexpr auto kind = storage::ScreenshotToolbarLayoutKind::FloatingTools;
    const storage::FloatingToolbarSettings stored;
    stored.setHideInFullscreen(false);
    storage::ScreenshotToolbarLayout layout = storage::defaultFloatingToolbarLayout();
    for (const auto& action : kOptionalActions)
        layout =
            toolbar_layout::moveItemToPosition(layout, kind, QString::fromLatin1(action.id), 0);
    require(storage::ScreenshotToolbarSettings().setLayout(kind, layout),
            "expose optional actions as individual buttons");
    snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
    FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
    QStringList requested;
    QObject::connect(&controller, &FloatingToolbarController::actionRequested, &controller,
                     [&](const QString& id) { requested.append(id); });
    stored.setToolbarMode(true);
    stored.setEnabled(true);
    pump();
    const auto verifyButtons = [&] {
        auto* toolbar = window("floatingToolbarWindow");
        require(toolbar && toolbar->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus) &&
                    toolbar->testAttribute(Qt::WA_ShowWithoutActivating),
                "desktop action buttons retain a non-activating toolbar surface");
        for (const auto& action : kOptionalActions) {
            const QString id = QString::fromLatin1(action.id);
            const QString label = QCoreApplication::translate("FloatingToolbar", action.label);
            adqt::widgets::AdButton* button = nullptr;
            for (auto* candidate : toolbar->findChildren<adqt::widgets::AdButton*>())
                if (candidate->property("floatingToolbarAction").toString() == id)
                    button = candidate;
            require(
                button && button->iconRef().isValid() &&
                    adqt::widgets::AdTooltip::widgetContent(button).text == label &&
                    button->accessibleName() == label,
                "optional buttons have translated tooltips, accessible names and feature icons");
            requested.clear();
            button->click();
            require(requested == QStringList{id}, "an optional button dispatches exactly once");
        }
    };
    verifyButtons();
#ifdef SNOW_FLOATING_TEST_TRANSLATIONS_DIR
    for (const auto& language :
         {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"), QStringLiteral("en_US")}) {
        QTranslator catalog;
        require(catalog.load(QDir(QStringLiteral(SNOW_FLOATING_TEST_TRANSLATIONS_DIR))
                                 .filePath(QStringLiteral("snow_shot_%1.qm").arg(language))),
                "compiled optional action language catalog loads");
        QApplication::installTranslator(&catalog);
        pump();
        // English identity entries are intentionally removed from the compiled catalog.
        if (language != QStringLiteral("en_US"))
            for (const auto& action : kOptionalActions)
                require(!catalog.translate("FloatingToolbar", action.label).isEmpty(),
                        "each non-English catalog translates every optional action");
        verifyButtons();
        QApplication::removeTranslator(&catalog);
        pump();
    }
#endif
    stored.setEnabled(false);
    require(storage::ScreenshotToolbarSettings().setLayout(kind,
                                                           storage::defaultFloatingToolbarLayout()),
            "restore hidden optional actions after button checks");
    pump();
}
void nativeProbe() {
    auto* screen = QGuiApplication::primaryScreen();
    require(screen && QGuiApplication::platformName() != QStringLiteral("offscreen"),
            "native probe requires a desktop platform");
    // Keep the short-lived fixture above a test launcher's own desktop panel.
    QWidget backdrop(nullptr, Qt::Window | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    backdrop.setStyleSheet(QStringLiteral("background: #d41c9a;"));
    backdrop.setGeometry(screen->geometry());
    backdrop.showFullScreen();
    backdrop.raise();
    backdrop.activateWindow();
    pump();
#ifdef Q_OS_WIN
    SetForegroundWindow(reinterpret_cast<HWND>(backdrop.winId()));
#endif
    // Native activation and fullscreen presentation are asynchronous. Finish
    // the fixture's presentation before testing the synchronous hide boundary.
    QEventLoop presentation;
    QTimer::singleShot(250, &presentation, &QEventLoop::quit);
    presentation.exec();
#ifdef Q_OS_WIN
    const auto backdropHandle = reinterpret_cast<HWND>(backdrop.winId());
    if (GetForegroundWindow() != backdropHandle) {
        // Background test launchers cannot request foreground activation.
        // Click only our verified, empty fixture, and restore the pointer.
        RECT frame{};
        GetWindowRect(backdropHandle, &frame);
        POINT point{};
        bool found = false;
        for (const int x : {75, 25, 50, 90, 10}) {
            for (const int y : {75, 25, 50, 90, 10}) {
                const POINT candidate{frame.left + (frame.right - frame.left) * x / 100,
                                      frame.top + (frame.bottom - frame.top) * y / 100};
                if (WindowFromPoint(candidate) == backdropHandle) {
                    point = candidate;
                    found = true;
                    break;
                }
            }
            if (found)
                break;
        }
        require(found, "native focus fixture owns the click target");
        POINT previous{};
        GetCursorPos(&previous);
        SetCursorPos(point.x, point.y);
        INPUT input[2]{};
        input[0].type = INPUT_MOUSE;
        input[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        input[1].type = INPUT_MOUSE;
        input[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        require(SendInput(2, input, sizeof(INPUT)) == 2,
                "native fixture receives its activation click");
        pump();
        SetCursorPos(previous.x, previous.y);
    }
    require(GetForegroundWindow() == backdropHandle,
            "native fixture is foreground before testing focus preservation");
#endif
    const storage::FloatingToolbarSettings stored;
    stored.setToolbarMode(false);
    stored.setHideInFullscreen(false);
    stored.setHideDuringCapture(true);
    stored.setPlacement({{QStringLiteral("screen"), screen->name()},
                         {QStringLiteral("x"), 0.75},
                         {QStringLiteral("y"), 0.75}});
    snow_shot::platform::FocusedWindowMonitor focusMonitor;
    FloatingToolbarController controller(focusMonitor);
    stored.setEnabled(true);
    pump();
    auto* iconWindow = window("floatingToolbarIconWindow");
    require(iconWindow && iconWindow->isVisible(), "native icon is visible over ordinary windows");
    require(QApplication::activeWindow() == &backdrop,
            "showing floating surfaces does not steal activation");
    const QRect region = iconWindow->geometry();
    const auto capture = [&] {
        const auto local = region.topLeft() - screen->geometry().topLeft();
        return screen->grabWindow(0, local.x(), local.y(), region.width(), region.height())
            .toImage();
    };
    const auto before = capture();
    controller.setCaptureActive(QStringLiteral("native-probe"), true);
    const auto hidden = capture();
    require(!before.isNull() && !hidden.isNull() && before != hidden,
            "native capture sees the icon disappear before acquisition");
    const auto center = hidden.pixelColor(hidden.width() / 2, hidden.height() / 2);
    require(qAbs(center.red() - 212) < 4 && qAbs(center.green() - 28) < 4 &&
                qAbs(center.blue() - 154) < 4,
            "capture output contains the unobstructed backdrop instead of toolbar pixels");
    controller.setCaptureActive(QStringLiteral("native-probe"), false);
    pump();
#ifdef Q_OS_WIN
    require(GetForegroundWindow() == backdropHandle,
            "restoring the native toolbar does not steal focus");
    const auto style = GetWindowLongPtrW(reinterpret_cast<HWND>(iconWindow->winId()), GWL_EXSTYLE);
    require((style & WS_EX_TOOLWINDOW) && (style & WS_EX_TOPMOST) && !(style & WS_EX_APPWINDOW),
            "native toolbar stays above ordinary windows without a taskbar entry");
    RECT frame{};
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    require(SUCCEEDED(DwmGetWindowAttribute(backdropHandle, DWMWA_EXTENDED_FRAME_BOUNDS, &frame,
                                            sizeof(frame))) &&
                GetMonitorInfoW(MonitorFromWindow(backdropHandle, MONITOR_DEFAULTTONULL),
                                reinterpret_cast<MONITORINFO*>(&monitor)) != 0 &&
                qAbs(frame.left - monitor.rcMonitor.left) <= 1 &&
                qAbs(frame.top - monitor.rcMonitor.top) <= 1 &&
                qAbs(frame.right - monitor.rcMonitor.right) <= 1 &&
                qAbs(frame.bottom - monitor.rcMonitor.bottom) <= 1,
            "own native fullscreen fixture fills the entire monitor");
#endif
    require(snow_shot::platform::createFocusedWindowMatcher()(
                {snow_shot::platform::FullscreenWindowFilter::AllWindows, {}}) ==
                snow_shot::platform::WindowMatch::Unmatched,
            "native detector ignores own focused fullscreen windows");
    for (auto* other : QGuiApplication::screens())
        require(!snow_shot::platform::focusedFullscreenWindowOnScreen(other),
                "own native fullscreen does not suppress any monitor");
    stored.setHideInFullscreen(true);
    pump();
    require(iconWindow->isVisible(), "own fullscreen does not hide the native toolbar surface");
    std::cout << "Native floating toolbar probe passed on " << QGuiApplication::screens().size()
              << " monitor(s).\n";
    stored.setEnabled(false);
    pump();
}
class FloatingTranslator final : public QTranslator {
  public:
    QString translate(const char* context, const char* source, const char*, int) const override {
        if (qstrcmp(context, "FloatingToolbar") == 0 && qstrcmp(source, "Screenshot") == 0)
            return QStringLiteral("Translated screenshot");
        if (qstrcmp(context, "FloatingToolbar") == 0 && qstrcmp(source, "Show toolbar") == 0)
            return QStringLiteral("Translated show toolbar");
        return {};
    }
    bool isEmpty() const override {
        return false;
    }
};
void reveal(FloatingToolbarController& controller) {
    auto* icon = window("floatingToolbarIconWindow");
    require(icon && icon->isVisible(), "icon visible before hover");
    QEnterEvent event(QPointF(20, 20), QPointF(20, 20), QPointF(icon->mapToGlobal(QPoint(20, 20))));
    QApplication::sendEvent(icon, &event);
    timer(controller, "floatingToolbarRevealTimer");
}
void verifyMenuLifecycle() {
    adqt::widgets::AdTooltip::installApplicationTooltips();
    const storage::FloatingToolbarSettings stored;
    stored.setHideInFullscreen(false);
    snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
    FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
    stored.setEnabled(true);
    pump();
    auto* icon = window("floatingToolbarIconWindow")
                     ->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
    require(icon && icon->findChildren<QMenu*>().isEmpty(), "startup allocates no popup menus");
    for (int opening = 0; opening < 2; ++opening) {
        QPointer<adqt::widgets::AdContextMenu> popup = context(icon);
        require(popup && popup->isPopupVisible(), "each context request creates a fresh popup");
        QPointer<QAction> action = popup->actions().first();
        popup->dismissPopup();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        require(!popup && !action && !window("floatingToolbarContextMenu"),
                "context dismissal releases actions and popup resources");
    }
    storage::ScreenshotToolbarLayout separateTools;
    for (const auto& id : storage::floatingToolbarItemIds())
        separateTools.positions.append(QStringList{id});
    require(storage::ScreenshotToolbarSettings().setLayout(
                storage::ScreenshotToolbarLayoutKind::FloatingTools, separateTools),
            "separate tool positions create the overflow fixture");
    pump();
    reveal(controller);
    auto* toolbar = window("floatingToolbarWindow");
    adqt::widgets::AdButton* overflow = nullptr;
    for (auto* candidate : toolbar->findChildren<adqt::widgets::AdButton*>())
        if (candidate->accessibleName() == QStringLiteral("More tools"))
            overflow = candidate;
    require(overflow && overflow->isVisible() && toolbar->findChildren<QMenu*>().isEmpty(),
            "a narrow desktop needs overflow without allocating its menu");
    for (int opening = 0; opening < 2; ++opening) {
        overflow->click();
        QPointer<adqt::widgets::AdContextMenu> popup =
            overflow->findChild<adqt::widgets::AdContextMenu*>();
        require(popup && popup->isPopupVisible() && !popup->actions().isEmpty(),
                "each overflow request creates its current tools");
        QPointer<QAction> action = popup->actions().first();
        action->setToolTip(QStringLiteral("Overflow action help"));
        const auto pos = popup->actionGeometry(action).center();
        QHelpEvent help(QEvent::ToolTip, pos, popup->mapToGlobal(pos));
        QApplication::sendEvent(popup, &help);
        require(snow_shot::tests::toolbarTooltipVisible(popup, action->toolTip()),
                "each new overflow menu shows arrowless help for its actions");
        popup->dismissPopup();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        require(!popup && !action && toolbar->findChildren<QMenu*>().isEmpty(),
                "overflow dismissal releases actions and popup resources");
    }
    QStringList requested;
    QObject::connect(&controller, &FloatingToolbarController::actionRequested, &controller,
                     [&](const QString& id) { requested.append(id); });
    for (const auto& action : kOptionalActions) {
        reveal(controller);
        overflow->click();
        auto* popup = overflow->findChild<adqt::widgets::AdContextMenu*>();
        require(popup && popup->isPopupVisible(), "overflow opens for optional actions");
        auto* item = popup->findChild<QAction*>(QString::fromLatin1(action.id));
        require(item && item->text() == QString::fromUtf8(action.label),
                "optional actions have their labels in the overflow menu");
        requested.clear();
        item->trigger();
        require(requested == QStringList{QString::fromLatin1(action.id)},
                "overflow dispatches each optional action exactly once");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    stored.setEnabled(false);
    pump();
}

void verifyHoverPlacement() {
    const storage::FloatingToolbarSettings stored;
    stored.setToolbarMode(false);
    stored.setHideInFullscreen(false);
    stored.setHideDuringCapture(true);
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const QRect bounds = QGuiApplication::primaryScreen()->availableGeometry();
    for (const auto& size : {QStringLiteral("normal"), QStringLiteral("small")}) {
        configuration.setValue(QStringLiteral("screenshot_ui/toolbar_size"), size);
        for (const double x : {0.7, 0.3, 1.0, 0.0}) {
            for (const double y : {0.5, 0.0, 1.0, 0.01, 0.99}) {
                snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
                FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
                // Settle the configured scale before restoring saved placement fractions.
                pump();
                stored.setPlacement({{QStringLiteral("x"), x}, {QStringLiteral("y"), y}});
                stored.setEnabled(true);
                pump();
                auto* iconWindow = window("floatingToolbarIconWindow");
                require(iconWindow, "placement fixture creates an icon window");
                auto* icon = iconWindow->findChild<QAbstractButton*>(
                    QStringLiteral("floatingToolbarSnowflake"));
                require(icon, "placement fixture creates an icon");
                const QPoint anchor = geometry::restore({x, y}, icon->size(), bounds);
                const QPoint shown = geometry::tucked(anchor, icon->size(), bounds);
                // The concealed child origin can cross onto a monitor with another DPR.
                // Keep this placement comparison in the owning window's logical coordinate space.
                const auto iconPosition = [&] {
                    return iconWindow->pos() + icon->mapTo(iconWindow, QPoint());
                };
                require(iconPosition() == shown,
                        "first icon show respects saved placement and edge clipping");
                const QRect iconFrame = iconWindow->geometry();
                for (int iteration = 0; iteration < 4; ++iteration) {
                    if (iteration == 1 || iteration == 2) {
                        auto layout = storage::defaultFloatingToolbarLayout();
                        if (iteration == 1)
                            layout = toolbar_layout::moveItemToHidden(
                                layout, storage::ScreenshotToolbarLayoutKind::FloatingTools,
                                QStringLiteral("screenshot"), 0);
                        storage::ScreenshotToolbarSettings().setLayout(
                            storage::ScreenshotToolbarLayoutKind::FloatingTools, layout);
                        pump();
                    }
                    reveal(controller);
                    auto* toolbar = window("floatingToolbarWindow");
                    require(toolbar && toolbar->isVisible(), "hover shows the toolbar");
                    ScreenshotToolbarMainPanel* panel = nullptr;
                    for (auto* child : toolbar->findChildren<QWidget*>())
                        if (auto* candidate = dynamic_cast<ScreenshotToolbarMainPanel*>(child))
                            panel = candidate;
                    require(panel, "hover toolbar has a main panel");
                    const QPoint panelPosition = toolbar->pos() + panel->mapTo(toolbar, QPoint());
                    require(
                        panelPosition.y() == shown.y() + (icon->height() - panel->height()) / 2,
                        "hover toolbar stays vertically centered on the icon near screen edges");
                    require(panelPosition.x() == (geometry::rightSide(anchor, icon->size(), bounds)
                                                      ? shown.x() - panel->width() - 4
                                                      : shown.x() + icon->width() + 4),
                            "first and repeated reveals align the settled panel beside the icon");
                    const QRect panelFrame(panelPosition, panel->size());
                    require(
                        bounds.contains(panelFrame) && bounds.contains(toolbar->geometry()),
                        "hover toolbar surface and shadow allocation stay on the owning screen");
                    require(toolbar->geometry() ==
                                panelFrame.marginsAdded(ScreenshotToolbarMainPanel::shadowMargins())
                                    .intersected(bounds),
                            "only the hover toolbar shadow is clipped at screen edges");
                    require(iconPosition() == shown && iconWindow->geometry() == iconFrame,
                            "hover preserves icon position and partial clipping at either edge");
                    const QRect toolbarFrame = toolbar->geometry();
                    QPointer<adqt::widgets::AdContextMenu> menu = context(icon);
                    require(menu && menu->isVisible(), "icon context menu opens");
                    require(iconPosition() == shown && iconWindow->geometry() == iconFrame &&
                                toolbar->geometry() == toolbarFrame,
                            "opening a menu preserves the icon and hover toolbar placement");
                    menu->close();
                    if (iteration == 2 && y != 0.5) {
                        stored.setPlacement(
                            {{QStringLiteral("x"), 0.5}, {QStringLiteral("y"), 0.5}});
                        pump();
                        const QMargins shadow = ScreenshotToolbarMainPanel::shadowMargins();
                        require(panel->pos() == QPoint(shadow.left(), shadow.top()) &&
                                    toolbar->size() ==
                                        panel->size() + QSize(shadow.left() + shadow.right(),
                                                              shadow.top() + shadow.bottom()),
                                "moving the hover toolbar inside restores the complete shadow");
                        stored.setPlacement({{QStringLiteral("x"), x}, {QStringLiteral("y"), y}});
                        pump();
                        require(iconPosition() == shown && iconWindow->geometry() == iconFrame &&
                                    toolbar->geometry() == toolbarFrame,
                                "returning to the edge restores the aligned hover toolbar");
                    }
                    controller.setCaptureActive(QStringLiteral("placement-test"), true);
                    controller.setCaptureActive(QStringLiteral("placement-test"), false);
                    pump();
                }
                stored.setEnabled(false);
                pump();
            }
        }
    }
    configuration.setValue(QStringLiteral("screenshot_ui/toolbar_size"), QStringLiteral("normal"));
    stored.setPlacement({});
    stored.setHideInFullscreen(true);
}
void verifyFeedbackOwnership() {
    using adqt::widgets::AdMessageService;
    using adqt::widgets::AdNotificationService;
    const storage::FloatingToolbarSettings stored;
    stored.setHideInFullscreen(false);
    for (const bool toolbarMode : {false, true}) {
        stored.setToolbarMode(toolbarMode);
        stored.setEnabled(true);
        snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
        FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
        pump();
        auto* surface = window(toolbarMode ? "floatingToolbarWindow" : "floatingToolbarIconWindow");
        require(surface && surface->isVisible(), "startup fixture shows the floating surface");
        require(!AdMessageService::error(QStringLiteral("Startup error")),
                "ownerless startup messages must not render inside floating toolbar windows");
        require(!AdNotificationService::instance(),
                "ownerless notifications must not attach to floating toolbar windows");
        require(surface->findChildren<adqt::widgets::AdMessage*>().isEmpty() &&
                    surface->findChildren<adqt::widgets::AdNotification*>().isEmpty(),
                "automatic feedback resolution does not create hosts on auxiliary surfaces");
        QWidget owner;
        owner.resize(640, 480);
        owner.show();
        pump();
        QWidget activeTool(nullptr, Qt::Tool);
        activeTool.show();
        activeTool.activateWindow();
        pump();
        require(QApplication::activeWindow() == &activeTool,
                "fixture activates an auxiliary window");
        auto* message = AdMessageService::error(QStringLiteral("Startup error"), 0);
        auto* notification = AdNotificationService::instance();
        require(message && message->noticeWidget()->window() == &owner && notification &&
                    notification->ownerWindow() == &owner,
                "an active tool window cannot displace the normal application feedback owner");
        owner.showMinimized();
        pump();
        require(!AdMessageService::instance() && !AdNotificationService::instance(),
                "minimized application windows are not implicit feedback owners");
        owner.hide();
        require(!AdMessageService::instance() && !AdNotificationService::instance(),
                "hidden application windows are not implicit feedback owners");
        {
            QWidget dialog(nullptr, Qt::Dialog);
            dialog.show();
            dialog.activateWindow();
            pump();
            auto* messages = AdMessageService::instance();
            auto* notifications = AdNotificationService::instance();
            require(messages && messages->ownerWindow() == &dialog && notifications &&
                        notifications->ownerWindow() == &dialog,
                    "visible dialogs remain valid implicit feedback owners");
        }
        require(AdMessageService::instance(surface)->ownerWindow() == surface &&
                    AdNotificationService::instance(surface)->ownerWindow() == surface,
                "explicit owners remain supported for tool-specific feedback");
        stored.setEnabled(false);
        pump();
    }
    stored.setToolbarMode(false);
}
void verifyToolbarIconSizing() {
    const storage::FloatingToolbarSettings stored;
    stored.setHideInFullscreen(false);
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    for (const bool startInToolbarMode : {false, true}) {
        stored.setToolbarMode(startInToolbarMode);
        snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
        FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
        stored.setEnabled(true);
        pump();
        for (const auto& size :
             {QStringLiteral("normal"), QStringLiteral("small"), QStringLiteral("normal")}) {
            configuration.setValue(QStringLiteral("screenshot_ui/toolbar_size"), size);
            stored.setToolbarMode(true);
            pump();
            auto* toolbar = window("floatingToolbarWindow");
            require(toolbar && toolbar->isVisible(), "sizing fixture shows toolbar mode");
            auto* handle =
                toolbar->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
            const qreal scale = size == QStringLiteral("small") ? 0.8 : 1.0;
            const QSize buttonSize(qRound(32 * scale), qRound(32 * scale));
            const QSize iconSize(qRound(24 * scale), qRound(24 * scale));
            require(handle && handle->size() == buttonSize,
                    "toolbar snowflake follows the tool button size on mode and size changes");
            int visibleTools = 0;
            for (auto* tool : toolbar->findChildren<adqt::widgets::AdButton*>()) {
                if (!tool->isVisible())
                    continue;
                ++visibleTools;
                require(tool->size() == buttonSize && tool->iconSize() == iconSize,
                        "toolbar tool buttons and icons follow the configured size");
                require(tool->mapToGlobal(QPoint(0, tool->height() / 2)).y() ==
                            handle->mapToGlobal(QPoint(0, handle->height() / 2)).y(),
                        "toolbar snowflake and tools remain vertically aligned");
            }
            require(visibleTools > 0, "sizing fixture includes visible tool icons");
            stored.setToolbarMode(false);
            pump();
            auto* iconWindow = window("floatingToolbarIconWindow");
            auto* icon =
                iconWindow->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
            require(icon && icon->size() == QSize(qRound(48 * scale), qRound(48 * scale)),
                    "standalone snowflake retains the floating icon size");
            stored.setToolbarMode(true);
            pump();
        }
        stored.setEnabled(false);
        pump();
    }
    stored.setToolbarMode(false);
    stored.setHideInFullscreen(true);
}
void verifyToolbarEdgePlacement() {
    const storage::FloatingToolbarSettings stored;
    stored.setHideInFullscreen(false);
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const QRect bounds = QGuiApplication::primaryScreen()->availableGeometry();
    for (const auto& size : {QStringLiteral("normal"), QStringLiteral("small")}) {
        configuration.setValue(QStringLiteral("screenshot_ui/toolbar_size"), size);
        stored.setToolbarMode(false);
        stored.setPlacement({{QStringLiteral("x"), 0.5}, {QStringLiteral("y"), 0.5}});
        snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
        FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
        stored.setEnabled(true);
        pump();
        stored.setToolbarMode(true);
        pump();
        auto* toolbar = window("floatingToolbarWindow");
        require(toolbar && toolbar->isVisible(), "edge fixture switches to toolbar mode");
        auto* handle =
            toolbar->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
        ScreenshotToolbarMainPanel* panel = nullptr;
        for (auto* child : toolbar->findChildren<QWidget*>())
            if (auto* candidate = dynamic_cast<ScreenshotToolbarMainPanel*>(child))
                panel = candidate;
        require(handle && panel, "edge fixture has a toolbar handle and panel");
        for (const QPoint edge :
             {bounds.topLeft(), bounds.topRight(), bounds.bottomLeft(), bounds.bottomRight()}) {
            const QPoint from = handle->mapToGlobal(handle->rect().center());
            mouse(handle, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
            mouse(handle, QEvent::MouseMove, edge, Qt::NoButton, Qt::LeftButton);
            mouse(handle, QEvent::MouseButtonRelease, edge, Qt::LeftButton, Qt::NoButton);
            pump();
            const auto verifyEdge = [&] {
                const QRect surface(panel->mapToGlobal(QPoint()), panel->size());
                require(bounds.contains(surface), "toolbar surface stays within monitor bounds");
                require(bounds.contains(toolbar->geometry()),
                        "toolbar shadow window stays within monitor bounds");
                require(
                    (edge.x() == bounds.left() ? surface.left() : surface.right()) == edge.x() &&
                        (edge.y() == bounds.top() ? surface.top() : surface.bottom()) == edge.y(),
                    "toolbar reaches monitor edges without reserving a margin");
            };
            verifyEdge();
            controller.refreshConfiguration();
            pump();
            verifyEdge();
            const auto saved = stored.placement();
            stored.setPlacement({{QStringLiteral("x"), 0.5}, {QStringLiteral("y"), 0.5}});
            pump();
            const QMargins shadow = ScreenshotToolbarMainPanel::shadowMargins();
            require(panel->pos() == QPoint(shadow.left(), shadow.top()) &&
                        toolbar->size() == panel->size() + QSize(shadow.left() + shadow.right(),
                                                                 shadow.top() + shadow.bottom()),
                    "moving inside the monitor restores the complete shadow");
            stored.setPlacement(saved);
            pump();
            verifyEdge();
        }
        stored.setEnabled(false);
        pump();
    }
    configuration.setValue(QStringLiteral("screenshot_ui/toolbar_size"), QStringLiteral("normal"));
    stored.setToolbarMode(false);
    stored.setPlacement({});
    stored.setHideInFullscreen(true);
}
void verifyIconActivation() {
    const storage::FloatingToolbarSettings stored;
    stored.setHideInFullscreen(false);
    snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
    FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
    stored.setEnabled(true);
    QStringList actions;
    QObject::connect(&controller, &FloatingToolbarController::actionRequested, &controller,
                     [&](const QString& action) { actions << action; });
    for (const bool toolbarMode : {false, true, false}) {
        stored.setToolbarMode(toolbarMode);
        pump();
#ifdef Q_OS_MACOS
        const bool opensToolbar = !toolbarMode;
#else
        const bool opensToolbar = false;
#endif
        auto* surface = window(toolbarMode ? "floatingToolbarWindow" : "floatingToolbarIconWindow");
        require(surface && surface->isVisible(), "activation fixture shows the selected mode");
        auto* icon =
            surface->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
        require(icon, "activation fixture has a snowflake button");
        actions.clear();
        const QPoint position = icon->mapToGlobal(icon->rect().center());
        mouse(icon, QEvent::MouseButtonPress, position, Qt::LeftButton, Qt::LeftButton);
        timer(controller, "floatingToolbarRevealTimer");
        if (opensToolbar)
            require(!window("floatingToolbarWindow") ||
                        !window("floatingToolbarWindow")->isVisible(),
                    "pressing the collapsed icon keeps the toolbar hidden until release");
        require(actions.isEmpty(), "pressing the snowflake does not dispatch an action");
        mouse(icon, QEvent::MouseButtonRelease, position, Qt::LeftButton, Qt::NoButton);
        pump();
        const auto verifyActivation = [&] {
            if (opensToolbar) {
                auto* toolbar = window("floatingToolbarWindow");
                require(actions.isEmpty() && toolbar && toolbar->isVisible(),
                        "macOS collapsed icon activation reveals the toolbar without capturing");
                require(!stored.toolbarMode() && surface->isVisible(),
                        "revealing the toolbar preserves icon mode");
                for (const auto* name :
                     {"floatingToolbarRevealTimer", "floatingToolbarRetreatTimer"})
                    require(!controller.findChild<QTimer*>(QString::fromLatin1(name))->isActive(),
                            "explicit reveal does not leave a pending reveal or retreat");
            } else {
                require(actions == QStringList{QStringLiteral("screenshot")},
                        "screenshot handle activation starts exactly one screenshot");
            }
        };
        verifyActivation();
        require(!window("floatingToolbarContextMenu"), "snowflake click does not create a menu");
        if (opensToolbar) {
            auto* toolbar = window("floatingToolbarWindow");
            click(icon);
            verifyActivation();
            require(window("floatingToolbarWindow") == toolbar,
                    "repeated icon clicks reuse the expanded toolbar");
            adqt::widgets::AdButton* screenshot = nullptr;
            for (auto* button : toolbar->findChildren<adqt::widgets::AdButton*>())
                if (button->property("floatingToolbarAction").toString() ==
                    QStringLiteral("screenshot"))
                    screenshot = button;
            require(screenshot && screenshot->isVisible(), "expanded toolbar offers screenshot");
            click(screenshot);
            require(actions == QStringList{QStringLiteral("screenshot")} && !toolbar->isVisible(),
                    "the expanded screenshot tool captures once and collapses the toolbar");
        }
        actions.clear();
        icon->click();
        pump();
        verifyActivation();
        if (opensToolbar) {
            reveal(controller);
            click(icon);
            verifyActivation();
        }
        require(!window("floatingToolbarContextMenu"), "button activation does not create a menu");
        FloatingTranslator translator;
        QApplication::installTranslator(&translator);
        pump();
        const auto content = adqt::widgets::AdTooltip::widgetContent(icon);
        const QString shortcut =
            toolbarMode
                ? snow_shot::shortcuts::formatShortcutListDisplayText(
                      storage::GlobalShortcutSettings().bindings(GlobalShortcutAction::Screenshot))
                : QString();
        require(icon->accessibleName() == (opensToolbar
                                               ? QStringLiteral("Translated show toolbar")
                                               : QStringLiteral("Translated screenshot")) &&
                    content.text == icon->accessibleName() && content.shortcut == shortcut,
                "snowflake action name and tooltip retranslate in either mode");
        QApplication::removeTranslator(&translator);
        pump();
        actions.clear();
        const QPoint from = icon->mapToGlobal(icon->rect().center());
        const QPoint to = from + QPoint(QApplication::startDragDistance() + 20, 0);
        mouse(icon, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
        mouse(icon, QEvent::MouseMove, to, Qt::NoButton, Qt::LeftButton);
        mouse(icon, QEvent::MouseButtonRelease, to, Qt::LeftButton, Qt::NoButton);
        pump();
        require(actions.isEmpty() && !window("floatingToolbarContextMenu"),
                "dragging the snowflake neither captures nor opens a menu in either mode");
        if (opensToolbar)
            require(
                !window("floatingToolbarWindow")->isVisible(),
                "dragging the collapsed icon hides the toolbar without reopening it on release");
    }
    stored.setToolbarMode(true);
    pump();
    auto* toolbarIcon =
        window("floatingToolbarWindow")
            ->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
    auto* menu = context(toolbarIcon);
    require(menu && menu->isPopupVisible() && actions.isEmpty(),
            "toolbar snowflake context menu remains available without starting a screenshot");
    menu->dismissPopup();
    stored.setToolbarMode(false);
    stored.setEnabled(false);
    stored.setHideInFullscreen(true);
    stored.setPlacement({});
    pump();
}
void verifyWindows(const QString& visualDirectory) {
    bool fullscreen = false;
    int polls = 0;
    const storage::FloatingToolbarSettings stored;
    snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
    FloatingToolbarController controller(focusMonitor, [&](QScreen*) {
        ++polls;
        return fullscreen;
    });
    pump();
    require(!window("floatingToolbarIconWindow") && !window("floatingToolbarWindow"),
            "disabled toolbar creates no desktop surfaces");
    require(polls == 0, "disabled toolbar never polls fullscreen");
    stored.setEnabled(true);
    pump();
    auto* iconWindow = window("floatingToolbarIconWindow");
    require(iconWindow && iconWindow->isVisible() && !window("floatingToolbarWindow"),
            "first show creates only the icon");
    auto* icon =
        iconWindow->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
    require(icon && icon->width() == 48, "normal icon has a 48-unit hit target");
    QStringList actions;
    QObject::connect(&controller, &FloatingToolbarController::actionRequested, &controller,
                     [&](const QString& action) { actions << action; });
    click(icon);
#ifdef Q_OS_MACOS
    require(actions.isEmpty() && window("floatingToolbarWindow") &&
                window("floatingToolbarWindow")->isVisible(),
            "macOS icon click opens the toolbar without starting a screenshot");
#else
    require(actions == QStringList{QStringLiteral("screenshot")},
            "icon click starts standard screenshot");
#endif
    reveal(controller);
    auto* toolbar = window("floatingToolbarWindow");
    require(toolbar && toolbar->isVisible(), "hover materializes the toolbar");
    require(toolbar->geometry().center().x() < iconWindow->geometry().center().x(),
            "right-side icon expands left");
    auto* ocr = toolbar->findChild<adqt::widgets::AdButton*>();
    for (auto* candidate : toolbar->findChildren<adqt::widgets::AdButton*>())
        if (candidate->property("floatingToolbarAction").toString() ==
            QStringLiteral("text-recognition"))
            ocr = candidate;
    require(ocr && ocr->property("floatingToolbarAction").toString() ==
                       QStringLiteral("text-recognition"),
            "default main recognition action is OCR");
    auto* popover = ocr->findChild<adqt::widgets::AdPopover*>();
    require(popover && popover->triggers() == adqt::widgets::AdPopover::Trigger::Hover,
            "OCR uses the drawing toolbar hover group implementation");
    require(toolbar->findChildren<adqt::widgets::AdButton*>().size() == 5,
            "four groups and overflow use one button each without special arrow buttons");
    popover->show();
    pump();
    require(popover->contentWidget(), "recognition options materialize lazily");
    timer(controller, "floatingToolbarRetreatTimer");
    require(toolbar->isVisible() && popover->isVisible(),
            "open group keeps the floating toolbar expanded");
    auto* scrolling = popover->contentWidget()->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("scrolling-screenshot"));
    require(scrolling, "scrolling screenshot is available in the group");
    scrolling->click();
    require(actions.back() == QStringLiteral("scrolling-screenshot") &&
                ocr->property("floatingToolbarAction").toString() ==
                    QStringLiteral("scrolling-screenshot"),
            "group selection becomes the repeated action");
    ocr->click();
    require(actions.back() == QStringLiteral("scrolling-screenshot"),
            "split button repeats its selection");

    reveal(controller);
    QPoint from = icon->mapToGlobal(icon->rect().center());
    mouse(icon, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    mouse(icon, QEvent::MouseMove, from - QPoint(180, 40), Qt::NoButton, Qt::LeftButton);
    require(!toolbar->isVisible(), "drag immediately hides the popup");
    timer(controller, "floatingToolbarRevealTimer");
    require(!toolbar->isVisible(), "hover timer cannot reveal while dragging");
    const auto count = actions.size();
    mouse(icon, QEvent::MouseButtonRelease, from - QPoint(180, 40), Qt::LeftButton, Qt::NoButton);
    require(actions.size() == count && !stored.placement().isEmpty(),
            "drag saves placement and never captures");

    controller.setCaptureActive(QStringLiteral("selection"), true);
    require(!iconWindow->isVisible(), "capture hides before acquisition returns");
    controller.setCaptureActive(QStringLiteral("direct"), true);
    controller.setCaptureActive(QStringLiteral("selection"), false);
    pump();
    require(!iconWindow->isVisible(), "one finished producer cannot restore another capture");
    controller.setCaptureActive(QStringLiteral("direct"), false);
    controller.setCaptureActive(QStringLiteral("recording"), true);
    pump();
    require(!iconWindow->isVisible(), "capture-to-recording transition remains hidden");
    controller.setCaptureActive(QStringLiteral("recording"), false);
    pump();
    require(iconWindow->isVisible(), "last completion restores icon");
    fullscreen = true;
    focusMonitor.pollRequested();
    pump();
    require(!iconWindow->isVisible(), "fullscreen on target monitor hides icon");
    fullscreen = false;
    focusMonitor.pollRequested();
    pump();
    require(iconWindow->isVisible(), "leaving fullscreen restores icon");
    stored.setHideDuringCapture(false);
    pump();
    controller.setCaptureActive(QStringLiteral("selection"), true);
    require(iconWindow->isVisible(), "unchecked capture hiding is honored");
    controller.setCaptureActive(QStringLiteral("selection"), false);
    stored.setHideDuringCapture(true);
    pump();

    QMimeData mime;
    QImage image(32, 24, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::red);
    mime.setImageData(image);
    int drops = 0;
    const auto dropConnection = QObject::connect(
        &controller, &FloatingToolbarController::contentDropped, &controller,
        [&](const ScreenshotClipboardContentSnapshot& snapshot, const QStringList& paths) {
            require(snapshot.detachedImage.size() == QSize(32, 24) && paths.isEmpty(),
                    "drop snapshots image without clipboard substitution");
            ++drops;
        });
    QApplication::clipboard()->setText(QStringLiteral("preserve clipboard"));
    QDragEnterEvent enter(QPointF(20, 20), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(iconWindow, &enter);
    require(enter.isAccepted(), "image drag is accepted");
    QDropEvent drop(QPointF(20, 20), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(iconWindow, &drop);
    require(drops == 1 && QApplication::clipboard()->text() == QStringLiteral("preserve clipboard"),
            "drop dispatch preserves clipboard");
    QObject::disconnect(dropConnection);
    QStringList droppedPaths;
    QObject::connect(&controller, &FloatingToolbarController::contentDropped, &controller,
                     [&](const ScreenshotClipboardContentSnapshot&, const QStringList& paths) {
                         droppedPaths = paths;
                     });
    QMimeData files;
    files.setUrls({QUrl::fromLocalFile(QStringLiteral("/one.png")),
                   QUrl::fromLocalFile(QStringLiteral("/two.jpg")),
                   QUrl::fromLocalFile(QStringLiteral("/ignore.pdf")),
                   QUrl(QStringLiteral("https://example.com/remote.png"))});
    QDragEnterEvent filesEnter(QPointF(20, 20), Qt::CopyAction, &files, Qt::LeftButton,
                               Qt::NoModifier);
    QApplication::sendEvent(iconWindow, &filesEnter);
    QDropEvent filesDrop(QPointF(20, 20), Qt::CopyAction, &files, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(iconWindow, &filesDrop);
    require(
        filesDrop.isAccepted() && droppedPaths.size() == 2,
        "multiple local image files dispatch together while remote and nonimage files are ignored");

    FloatingTranslator translator;
    QApplication::installTranslator(&translator);
    pump();
#ifdef Q_OS_MACOS
    require(icon->accessibleName() == QStringLiteral("Translated show toolbar"),
#else
    require(icon->accessibleName() == QStringLiteral("Translated screenshot"),
#endif
            "visible icon retranslates immediately");
    QApplication::removeTranslator(&translator);
    pump();

    stored.setPlacement({{QStringLiteral("screen"), QStringLiteral("removed-monitor")},
                         {QStringLiteral("x"), 0.0},
                         {QStringLiteral("y"), 0.5}});
    pump();
    reveal(controller);
    require(toolbar->geometry().center().x() > iconWindow->geometry().center().x(),
            "missing monitor falls back to primary and left-side icon expands right");
    const QPoint preservedAnchor = icon->mapToGlobal(QPoint());

    QPointer<adqt::widgets::AdContextMenu> menu = context(icon);
    require(menu && menu->actions().size() == 6 && menu->actions()[2]->isSeparator(),
            "Ant Design context menu preserves action order and separator");
    require(menu->actions()[3]->isCheckable() && menu->actions()[3]->isChecked() &&
                menu->actions()[4]->isCheckable() && menu->actions()[4]->isChecked(),
            "Ant Design context menu reflects fullscreen and capture preferences");
    require(toolbar->findChildren<QMenu*>().isEmpty(),
            "overflow menus are allocated only when opened");
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(iconWindow, &leave);
    timer(controller, "floatingToolbarRetreatTimer");
    require(toolbar->isVisible() && menu->isVisible(),
            "an owned menu keeps the hover toolbar open across the interaction gap");
    int customizations = 0;
    QObject::connect(&controller, &FloatingToolbarController::customizeRequested, &controller,
                     [&] { ++customizations; });
    menu->actions()[1]->trigger();
    require(customizations == 1, "customization navigation is dispatched");
    menu->actions()[0]->trigger();
    menu->close();
    pump();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!menu, "hiding the floating context menu releases its session");
    toolbar = window("floatingToolbarWindow");
    require(stored.toolbarMode() && toolbar->isVisible() && !iconWindow->isVisible(),
            "toolbar mode has one visible desktop window");
    auto* toolbarIcon =
        toolbar->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
    require(toolbarIcon && toolbarIcon->isVisible() && toolbarIcon->width() > 0,
            "toolbar mode contains reachable snowflake");
    stored.setToolbarMode(false);
    pump();
    reveal(controller);
    require(icon->mapToGlobal(QPoint()) == preservedAnchor,
            "switching modes preserves the icon anchor even when toolbar bounds clamp");
    stored.setToolbarMode(true);
    pump();
    actions.clear();
    click(toolbarIcon);
    require(actions == QStringList{QStringLiteral("screenshot")},
            "toolbar snowflake click starts exactly one standard screenshot");
    menu = qobject_cast<adqt::widgets::AdContextMenu*>(window("floatingToolbarContextMenu"));
    require(!menu || !menu->isPopupVisible(), "toolbar snowflake click does not open a menu");
    actions.clear();
    menu = context(toolbarIcon);
    require(menu && menu->isPopupVisible() &&
                menu->actions()[0]->text() == QStringLiteral("Toolbar mode"),
            "toolbar icon context menu retains the current mode label");
    require(actions.isEmpty(), "toolbar context menu does not start a screenshot");
    menu->close();
    for (const auto mode : {styles::ThemeMode::Light, styles::ThemeMode::Dark}) {
        styles::ThemeManager::instance().setThemeMode(mode);
        pump();
        menu = context(toolbarIcon);
        require(menu && menu->isPopupVisible(), "toolbar context menu opens in either theme");
        adqt::widgets::AdContextMenu reference;
        reference.ensurePolished();
        require(menu->colorScheme() == adqt::widgets::AdContextMenu::ColorScheme::Inherit &&
                    menu->palette() == reference.palette(),
                "floating menu inherits the shared Ant Design theme without palette overrides");
        controller.setCaptureActive(QStringLiteral("menu-test"), true);
        require(!menu->isPopupVisible(), "capture dismisses the Ant Design context menu");
        controller.setCaptureActive(QStringLiteral("menu-test"), false);
        pump();
    }
    if (!visualDirectory.isEmpty()) {
        QDir().mkpath(visualDirectory);
        for (const auto mode : {styles::ThemeMode::Light, styles::ThemeMode::Dark}) {
            styles::ThemeManager::instance().setThemeMode(mode);
            pump();
            const auto name =
                mode == styles::ThemeMode::Light ? QStringLiteral("light") : QStringLiteral("dark");
            toolbar->grab().save(visualDirectory + QStringLiteral("/toolbar-") + name +
                                 QStringLiteral(".png"));
            stored.setToolbarMode(false);
            pump();
            reveal(controller);
            iconWindow->grab().save(visualDirectory + QStringLiteral("/icon-") + name +
                                    QStringLiteral(".png"));
            toolbar->grab().save(visualDirectory + QStringLiteral("/hover-") + name +
                                 QStringLiteral(".png"));
            stored.setToolbarMode(true);
            pump();
        }
        storage::ApplicationStorage::instance().configuration().setValue(
            QStringLiteral("screenshot_ui/toolbar_size"), QStringLiteral("small"));
        pump();
        toolbar->grab().save(visualDirectory + QStringLiteral("/toolbar-small.png"));
#ifdef SNOW_FLOATING_TEST_TRANSLATIONS_DIR
        for (const auto& language :
             {QStringLiteral("en_US"), QStringLiteral("zh_CN"), QStringLiteral("zh_TW")}) {
            QTranslator catalog;
            require(catalog.load(QDir(QStringLiteral(SNOW_FLOATING_TEST_TRANSLATIONS_DIR))
                                     .filePath(QStringLiteral("snow_shot_%1.qm").arg(language))),
                    "compiled toolbar language catalog loads");
            QApplication::installTranslator(&catalog);
            pump();
            auto* translatedMenu = context(toolbarIcon);
            translatedMenu->grab().save(visualDirectory + QStringLiteral("/menu-") + language +
                                        QStringLiteral(".png"));
            translatedMenu->close();
            QApplication::removeTranslator(&catalog);
            pump();
        }
#endif
    }
    menu = context(toolbarIcon);
    menu->actions().last()->trigger();
    menu->close();
    pump();
    require(!stored.enabled() && !window("floatingToolbarIconWindow") &&
                !window("floatingToolbarWindow"),
            "Close persists off and releases desktop surfaces");
    auto* poll = focusMonitor.findChild<QTimer*>(QStringLiteral("focusedWindowPoll"));
    require(poll && !poll->isActive(), "disabled fullscreen polling stops");
    const auto placement = stored.placement();
    stored.setEnabled(true);
    pump();
    require(stored.toolbarMode() && stored.placement() == placement &&
                window("floatingToolbarWindow")->isVisible(),
            "re-enable restores mode and placement");
    stored.setToolbarMode(false);
    pump();
    reveal(controller);
    toolbar = window("floatingToolbarWindow");
    bool resetToDefault = false;
    for (auto* button : toolbar->findChildren<adqt::widgets::AdButton*>())
        resetToDefault |= button->property("floatingToolbarAction").toString() ==
                          QStringLiteral("scrolling-screenshot");
    require(resetToDefault, "disabling and reenabling in the same session preserves split choices");
    stored.setEnabled(false);
    pump();
}
void verifyMemoryIdleSafety() {
    const storage::FloatingToolbarSettings stored;
    stored.setToolbarMode(true);
    stored.setHideInFullscreen(false);
    snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
    FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
    stored.setEnabled(true);
    pump();
    auto* toolbar = window("floatingToolbarWindow");
    auto* icon = window("floatingToolbarIconWindow");
    require(toolbar && icon && toolbar->isVisible(), "memory safety fixture creates both surfaces");
    require(controller.ownsIdleSurface(toolbar) && controller.ownsIdleSurface(icon),
            "only controller-owned toolbar surfaces belong to its idle allowlist");
    QWidget unrelated;
    require(!controller.ownsIdleSurface(&unrelated), "an unrelated window is not an idle toolbar");

    // Keep the real cursor outside both windows so host input cannot alter the idle assertion.
    const QPoint previousCursor = QCursor::pos();
    QCursor::setPos(toolbar->geometry().bottomRight() + QPoint(80, 80));
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(toolbar, &leave);
    QApplication::sendEvent(icon, &leave);
    pump();
    require(!controller.blocksMemoryTrimming(), "a static unattended toolbar permits trimming");

    auto* handle = toolbar->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
    require(handle, "memory safety fixture has its drag handle");
    const QPoint press = handle->mapToGlobal(handle->rect().center());
    mouse(handle, QEvent::MouseButtonPress, press, Qt::LeftButton, Qt::LeftButton);
    require(controller.blocksMemoryTrimming(), "a pressed toolbar handle blocks memory trimming");
    QEvent ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(handle, &ungrab);
    require(!controller.blocksMemoryTrimming(),
            "cancelled toolbar press restores trim eligibility");

    auto* menu = context(toolbar);
    require(menu && menu->isPopupVisible() && controller.blocksMemoryTrimming(),
            "an open toolbar menu blocks memory trimming");
    menu->dismissPopup();
    pump();
    require(!controller.blocksMemoryTrimming(),
            "closing the toolbar menu restores trim eligibility");
    const auto popovers = toolbar->findChildren<adqt::widgets::AdPopover*>();
    require(!popovers.isEmpty(), "memory safety fixture contains a grouped tool popover");
    popovers.front()->show();
    pump();
    require(controller.blocksMemoryTrimming(), "an open tool group blocks memory trimming");
    popovers.front()->hide();
    pump();
    require(!controller.blocksMemoryTrimming(),
            "a settled toolbar permits trimming after its group");
    stored.setEnabled(false);
    pump();
    QCursor::setPos(previousCursor);
}

void benchmark() {
    const storage::FloatingToolbarSettings stored;
    stored.setToolbarMode(false);
    stored.setHideInFullscreen(false);
    snow_shot::platform::FocusedWindowMonitor focusMonitor(nullptr);
    FloatingToolbarController controller(focusMonitor, [](QScreen*) { return false; });
    QElapsedTimer clock;
    clock.start();
    stored.setEnabled(true);
    pump();
    reveal(controller);
    const double first = static_cast<double>(clock.nsecsElapsed()) / 1e6;
    QVector<double> samples;
    for (int iteration = 0; iteration < 200; ++iteration) {
        controller.setCaptureActive(QStringLiteral("benchmark"), true);
        clock.restart();
        controller.setCaptureActive(QStringLiteral("benchmark"), false);
        pump();
        reveal(controller);
        samples.append(static_cast<double>(clock.nsecsElapsed()) / 1e6);
    }
    std::sort(samples.begin(), samples.end());
    const auto baseline = QApplication::allWidgets().size();
    auto* icon = window("floatingToolbarIconWindow")
                     ->findChild<QAbstractButton*>(QStringLiteral("floatingToolbarSnowflake"));
    const QPoint start = icon->mapToGlobal(icon->rect().center());
    mouse(icon, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    clock.restart();
    for (int iteration = 0; iteration < 200; ++iteration)
        mouse(icon, QEvent::MouseMove, start - QPoint(40 + iteration % 80, 40), Qt::NoButton,
              Qt::LeftButton);
    const double drag = static_cast<double>(clock.nsecsElapsed()) / 1e6 / 200;
    mouse(icon, QEvent::MouseButtonRelease, start - QPoint(80, 40), Qt::LeftButton, Qt::NoButton);
    pump();
    clock.restart();
    for (int iteration = 0; iteration < 100; ++iteration) {
        stored.setToolbarMode(iteration % 2 == 0);
        pump();
    }
    const double modeChange = static_cast<double>(clock.nsecsElapsed()) / 1e6 / 100;
    require(QApplication::allWidgets().size() <= baseline + 1,
            "repeated mode changes do not accumulate widgets");
    class PaintCounter final : public QObject {
      public:
        int count = 0;
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::Paint)
                ++count;
            return false;
        }
    } paints;
    const auto waitForEvents = [](int milliseconds) {
        QEventLoop loop;
        QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
        loop.exec();
    };
    waitForEvents(500);
    for (auto* widget : QApplication::allWidgets())
        widget->installEventFilter(&paints);
    waitForEvents(600);
    require(paints.count == 0, "stationary toolbar performs no continuous repainting");
    std::cout << "{\"first_reveal_ms\":" << first << ",\"warm_median_ms\":" << samples[100]
              << ",\"warm_p95_ms\":" << samples[190] << ",\"drag_move_ms\":" << drag
              << ",\"mode_change_ms\":" << modeChange << ",\"idle_paints\":" << paints.count
              << ",\"widgets\":" << baseline << "}\n";
    stored.setEnabled(false);
    pump();
    require(!window("floatingToolbarIconWindow") && !window("floatingToolbarWindow") &&
                !focusMonitor.findChild<QTimer*>(QStringLiteral("focusedWindowPoll"))->isActive(),
            "disabled benchmark state retains no native surfaces or polling");
}
} // namespace
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    QTemporaryDir directory;
    auto& storage = storage::ApplicationStorage::instance();
    require(
        storage.initialize({directory.filePath(QStringLiteral("bin")), directory.path()}).success,
        "temporary storage initializes");
    styles::ThemeManager::instance().initialize(app);
    if (app.arguments().contains(QStringLiteral("--memory-idle-only"))) {
        verifyMemoryIdleSafety();
    } else if (app.arguments().contains(QStringLiteral("--benchmark"))) {
        benchmark();
    } else if (app.arguments().contains(QStringLiteral("--menu-lifecycle-only"))) {
        verifyMenuLifecycle();
    } else if (app.arguments().contains(QStringLiteral("--native-probe"))) {
        nativeProbe();
    } else if (app.arguments().contains(QStringLiteral("--toolbar-edge-placement-only"))) {
        verifyToolbarEdgePlacement();
    } else if (app.arguments().contains(QStringLiteral("--hover-placement-only"))) {
        verifyHoverPlacement();
    } else if (app.arguments().contains(QStringLiteral("--content-drops-only"))) {
        verifyDropIdentity();
        const qsizetype visual = app.arguments().indexOf(QStringLiteral("--visual-output"));
        verifyContentDrops(visual >= 0 ? app.arguments().value(visual + 1) : QString());
        verifyImageDrops();
    } else if (app.arguments().contains(QStringLiteral("--icon-activation-only"))) {
        verifyIconActivation();
    } else if (app.arguments().contains(QStringLiteral("--feedback-ownership-only"))) {
        verifyFeedbackOwnership();
    } else {
        verifySettings();
        verifyFeedbackOwnership();
        verifyOpacity();
        verifyHoverMovementWithoutEnter();
        verifyPlacement();
        verifyDropIdentity();
        verifyContentDrops();
        verifyImageDrops();
        verifyIconActivation();
        verifyToolbarEdgePlacement();
        verifyHoverPlacement();
        verifyToolbarIconSizing();
        const qsizetype visual = app.arguments().indexOf(QStringLiteral("--visual-output"));
        verifyWindows(visual >= 0 ? app.arguments().value(visual + 1) : QString());
        verifyCustomizedActions();
        verifyOptionalActions();
    }
    storage.shutdown();
    return 0;
}
