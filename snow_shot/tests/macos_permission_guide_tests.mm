#include "snow_shot/presentation/permissionguidecontroller.h"
#include "snow_shot/presentation/components/permissionguidewidget.h"
#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMimeData>
#include <QScopeGuard>
#include <QTimer>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <optional>

using namespace snow_shot::presentation;
namespace {
void require(bool value, const char* message) {
    if (!value) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
bool waitFor(const std::function<bool()>& predicate) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!predicate() && elapsed.elapsed() < 5000) {
        QEventLoop loop;
        QTimer::singleShot(50, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return predicate();
}
bool isAbove(NSInteger guide, quint32 settings) {
    NSArray<NSNumber*>* windows =
        [NSWindow windowNumbersWithOptions:NSWindowNumberListAllApplications];
    const NSUInteger guideIndex = [windows indexOfObject:@(guide)];
    const NSUInteger settingsIndex = [windows indexOfObject:@(settings)];
    return windows && settingsIndex != NSNotFound && guideIndex < settingsIndex;
}
#ifndef SNOW_PERMISSION_GUIDE_BENCHMARK
void closeSettingsWindow(pid_t pid) {
    const auto settings = AXUIElementCreateApplication(pid);
    const auto releaseSettings = qScopeGuard([&] { CFRelease(settings); });
    CFTypeRef window = nullptr;
    require(AXUIElementCopyAttributeValue(settings, kAXMainWindowAttribute, &window) ==
                kAXErrorSuccess,
            "get the Settings main window");
    const auto releaseWindow = qScopeGuard([&] { CFRelease(window); });
    CFTypeRef close = nullptr;
    require(AXUIElementCopyAttributeValue(static_cast<AXUIElementRef>(window),
                                          kAXCloseButtonAttribute, &close) == kAXErrorSuccess,
            "get the Settings close button");
    const auto releaseClose = qScopeGuard([&] { CFRelease(close); });
    require(AXUIElementPerformAction(static_cast<AXUIElementRef>(close), kAXPressAction) ==
                kAXErrorSuccess,
            "close the Settings window via its close button");
}
#endif
class ProbePermissions final : public AppPermissionBackend {
    AppPermissionSnapshot query() override {
        AppPermissionSnapshot result;
        result.statuses.fill(AppPermissionStatus::Missing);
        return result;
    }
    void request(AppPermission, std::function<void()> done) override {
        done();
    }
    bool openSettings(AppPermission permission) override {
        return createAppPermissionBackend()->openSettings(permission);
    }
};
} // namespace
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    // Model the real workflow: the app already has a settings window before
    // the user opens System Settings. Qt activates on its first visible window.
    QWidget host;
    host.setWindowTitle(QStringLiteral("Snow Shot Permission Guide Test"));
    host.resize(320, 160);
    host.show();
    QApplication::processEvents();
    auto platform = createPermissionGuidePlatform();
    const auto bundleUrl = platform->application().bundleUrl;
    require(bundleUrl.isLocalFile(), "native fixture must run from its .app bundle");
    AppPermissionService permissions(std::make_unique<ProbePermissions>());
    PermissionGuideController controller(permissions);
    require(permissions.openSettings(AppPermission::ScreenRecording),
            "native fixture opens System Settings without requesting access");
    auto* widget = controller.widget();
    require(widget, "opening Settings creates a guide");
    std::optional<PermissionGuideWindow> settingsWindow;
    require(waitFor([&] {
                const auto state = platform->environment();
                settingsWindow = selectPermissionGuideWindow(state.windows, 0);
                return state.settingsActive && settingsWindow && widget->isVisible();
            }),
            "Settings and its guide must be visible before testing focus");
    NSView* view = reinterpret_cast<NSView*>(widget->winId());
    require(view.window && !view.window.hidesOnDeactivate && view.window.hasShadow,
            "guide persists alongside Settings with a native shadow");
    require(!view.window.keyWindow && platform->environment().settingsActive,
            "showing guide must not activate Snow Shot or take keyboard focus");
    require(isAbove(view.window.windowNumber, settingsWindow->id),
            "guide is stacked above the visible Settings window");
    std::unique_ptr<QMimeData> payload(widget->createDragMimeData());
    require(payload && payload->urls() == QList<QUrl>{bundleUrl},
            "native bundle exports a file URL for Finder-compatible dragging");
    const auto grants = createAppPermissionBackend()->query();
    std::cout << "Native metadata tracking: screen-recording="
              << grants.granted(AppPermission::ScreenRecording)
              << ", accessibility=" << grants.granted(AppPermission::Accessibility) << std::endl;
    if (app.arguments().contains(QStringLiteral("--show-guidance"))) {
        host.hide();
        QObject::connect(widget, &PermissionGuideWidget::dismissed, &app, &QCoreApplication::quit);
        QTimer::singleShot(180000, &app, &QCoreApplication::quit);
        return app.exec();
    }
#ifdef SNOW_PERMISSION_GUIDE_BENCHMARK
    controller.dismiss();
    const auto state = platform->environment();
    require(state.settingsActive && selectPermissionGuideWindow(state.windows, 0).has_value(),
            "benchmark needs the visible Settings window");
    constexpr int samples = 200;
    const auto tracked = selectPermissionGuideWindow(state.windows, 0);
    QElapsedTimer elapsed;
    elapsed.start();
    for (int i = 0; i < samples; ++i) {
        const auto environment = platform->environment(tracked->id);
        const auto window = selectPermissionGuideWindow(environment.windows, tracked->id);
        require(window.has_value(), "Settings must stay visible during measurement");
        static_cast<void>(
            permissionGuidePlacement(window->bounds, environment.availableScreens, 110));
    }
    std::cout << "Active native discovery and placement: "
              << static_cast<double>(elapsed.nsecsElapsed()) / samples / 1000000.0 << " ms/sample ("
              << samples << " samples)\n";
#else
    // Other Snow Shot tools install Qt's Cocoa window ordering observer.
    QWidget tool(nullptr, Qt::Tool);
    tool.setAttribute(Qt::WA_MacAlwaysShowToolWindow);
    static_cast<void>(tool.winId());
    NSWorkspaceOpenConfiguration* configuration = [NSWorkspaceOpenConfiguration configuration];
    configuration.addsToRecentItems = NO;
    configuration.promptsUserIfNeeded = NO;
    [NSWorkspace.sharedWorkspace openApplicationAtURL:NSBundle.mainBundle.bundleURL
                                        configuration:configuration
                                    completionHandler:nil];
    require(waitFor([&] { return NSApp.active && app.focusWindow() == host.windowHandle(); }),
            "the Snow Shot main window can regain focus");
    controller.updatePlacement();
    require(widget->isVisible() && isAbove(view.window.windowNumber, settingsWindow->id),
            "activating the main window keeps the guide above Settings");
    require(permissions.openSettings(AppPermission::Accessibility),
            "open another authorization pane in the running Settings app");
    require(widget->isVisible() && isAbove(view.window.windowNumber, settingsWindow->id),
            "reusing an already visible Settings window displays the guide immediately");
    require(waitFor([&] { return platform->environment().settingsActive; }),
            "Settings can regain focus");
    require(widget->isVisible() && isAbove(view.window.windowNumber, settingsWindow->id) &&
                !view.window.keyWindow,
            "the guide remains above Settings when returning to the authorization pane");
    if (app.arguments().contains(QStringLiteral("--close-settings"))) {
        require(AXIsProcessTrusted(), "closing Settings in the fixture requires Accessibility");
        NSWorkspace* workspace = NSWorkspace.sharedWorkspace;
        const pid_t settingsPid = workspace.frontmostApplication.processIdentifier;
        NSURL* finder = [workspace URLForApplicationWithBundleIdentifier:@"com.apple.finder"];
        require(finder, "the fixture can select a different foreground app before close");
        [workspace openApplicationAtURL:finder configuration:configuration completionHandler:nil];
        require(waitFor([&] {
                    return [workspace.frontmostApplication.bundleIdentifier
                               isEqualToString:@"com.apple.finder"] &&
                           !widget->isVisible() && controller.tracking();
                }),
                "foreground can move to another app before the Settings window disappears");
        closeSettingsWindow(settingsPid);
        require(waitFor([&] { return !widget->isVisible() && !controller.tracking(); }),
                "closing Settings hides the guide and ends its session");
        require(
            [workspace.frontmostApplication.bundleIdentifier isEqualToString:@"com.apple.finder"],
            "closing Settings leaves the current foreground app active");
    }
#endif
    return 0;
}
