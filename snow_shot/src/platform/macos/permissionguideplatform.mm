#include "snow_shot/presentation/permissionguidecontroller.h"
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#include <QApplication>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QScreen>
#include <QWidget>

namespace snow_shot::presentation {
namespace {
QVector<PermissionGuideWindow> settingsWindows(pid_t processId, quint32 windowId) {
    QVector<PermissionGuideWindow> result;
    CFArrayRef windows = CGWindowListCopyWindowInfo(windowId ? kCGWindowListOptionIncludingWindow
                                                             : kCGWindowListExcludeDesktopElements,
                                                    windowId);
    if (!windows)
        return result;
    for (CFIndex index = 0; index < CFArrayGetCount(windows); ++index) {
        const auto info = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(windows, index));
        const auto number = [info](CFStringRef key, CFNumberType type, void* value) {
            const auto entry = static_cast<CFNumberRef>(CFDictionaryGetValue(info, key));
            return entry && CFGetTypeID(entry) == CFNumberGetTypeID() &&
                   CFNumberGetValue(entry, type, value);
        };
        int owner = 0;
        if (!number(kCGWindowOwnerPID, kCFNumberIntType, &owner) || owner != processId)
            continue;
        CGRect bounds = CGRectZero;
        const auto rectangle =
            static_cast<CFDictionaryRef>(CFDictionaryGetValue(info, kCGWindowBounds));
        if (rectangle)
            CGRectMakeWithDictionaryRepresentation(rectangle, &bounds);
        PermissionGuideWindow window;
        int identifier = 0;
        double alpha = 0;
        if (!number(kCGWindowNumber, kCFNumberIntType, &identifier) ||
            !number(kCGWindowLayer, kCFNumberIntType, &window.layer) ||
            !number(kCGWindowAlpha, kCFNumberDoubleType, &alpha))
            continue;
        window.id = static_cast<quint32>(identifier);
        window.alpha = alpha;
        window.bounds =
            QRectF(bounds.origin.x, bounds.origin.y, bounds.size.width, bounds.size.height);
        window.onScreen = CFDictionaryGetValue(info, kCGWindowIsOnscreen) == kCFBooleanTrue;
        result.append(window);
    }
    CFRelease(windows);
    return result;
}
class MacPermissionGuidePlatform final : public PermissionGuidePlatform {
  public:
    PermissionGuideApplication application() override {
        NSBundle* bundle = NSBundle.mainBundle;
        NSString* name = [bundle objectForInfoDictionaryKey:@"CFBundleDisplayName"];
        if (!name)
            name = [bundle objectForInfoDictionaryKey:@"CFBundleName"];
        const QString path = QString::fromNSString(bundle.bundlePath);
        PermissionGuideApplication result;
        result.name = name ? QString::fromNSString(name) : QApplication::applicationDisplayName();
        if (path.endsWith(QStringLiteral(".app"), Qt::CaseInsensitive)) {
            result.bundleUrl = QUrl::fromLocalFile(path);
            result.icon = QFileIconProvider().icon(QFileInfo(path));
        } else {
            result.icon = QApplication::windowIcon();
        }
        return result;
    }
    PermissionGuideEnvironment environment(quint32 trackedWindow) override {
        PermissionGuideEnvironment result;
        for (QScreen* screen : QGuiApplication::screens())
            result.availableScreens.append(screen->availableGeometry());
        NSRunningApplication* settings =
            [NSRunningApplication
                runningApplicationsWithBundleIdentifier:@"com.apple.systempreferences"]
                .firstObject;
        if (!settings || settings.terminated)
            return result;
        result.settingsRunning = true;
        const pid_t settingsPid = settings.processIdentifier;
        const pid_t frontmost = NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier;
        result.settingsActive = frontmost == settingsPid;
        result.snowShotActive =
            frontmost == NSRunningApplication.currentApplication.processIdentifier;
        // Keep checking the same window across foreground changes and minimization.
        if (trackedWindow)
            result.windows = settingsWindows(settingsPid, trackedWindow);
        if (result.windows.isEmpty() &&
            (trackedWindow || result.settingsActive || result.snowShotActive))
            result.windows = settingsWindows(settingsPid, 0);
        return result;
    }
    void prepareWindow(QWidget* widget) override {
        NSView* view = reinterpret_cast<NSView*>(widget->winId());
        NSWindow* window = view.window;
        window.hidesOnDeactivate = NO;
        window.hasShadow = YES;
        window.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces |
                                    NSWindowCollectionBehaviorFullScreenAuxiliary;
        if ([window isKindOfClass:NSPanel.class]) {
            window.styleMask |= NSWindowStyleMaskNonactivatingPanel;
            static_cast<NSPanel*>(window).becomesKeyOnlyIfNeeded = YES;
        }
    }
};
} // namespace
std::unique_ptr<PermissionGuidePlatform> createPermissionGuidePlatform() {
    return std::make_unique<MacPermissionGuidePlatform>();
}
} // namespace snow_shot::presentation
