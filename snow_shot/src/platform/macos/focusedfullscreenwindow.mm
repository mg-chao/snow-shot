#include "snow_shot/platform/focusedfullscreenwindow.h"
#include "snow_shot/platform/gamewindowclassification.h"
#include "../focusedwindowrules_p.h"
#include "focusedwindowtarget_p.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

#include <vector>
#include <QScreen>

namespace snow_shot::platform {
namespace {

bool matchesVisibleWindow(NSRunningApplication* frontmost, QScreen* target,
                          FullscreenWindowFilter required) {
    const pid_t processId = frontmost.processIdentifier;
    if (required == FullscreenWindowFilter::GameWindows) {
        NSBundle* bundle = frontmost.bundleURL ? [NSBundle bundleWithURL:frontmost.bundleURL] : nil;
        QJsonObject metadata;
        NSString* category = [bundle objectForInfoDictionaryKey:@"LSApplicationCategoryType"];
        if ([category isKindOfClass:[NSString class]])
            metadata.insert(QStringLiteral("LSApplicationCategoryType"),
                            QString::fromNSString(category));
        for (NSString* key in @[ @"LSSupportsGameMode", @"GCSupportsGameMode" ]) {
            id value = [bundle objectForInfoDictionaryKey:key];
            // Only plist Booleans count: NSNumber integers and strings are not opt-ins.
            if (value != nil && CFGetTypeID(static_cast<CFTypeRef>(value)) == CFBooleanGetTypeID())
                metadata.insert(QString::fromNSString(key), [value boolValue] == YES);
        }
        if (!isMacOSGameApplication(metadata))
            return false;
    }

    CFArrayRef rawWindows = CGWindowListCopyWindowInfo(
        kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID);
    if (rawWindows == nullptr) {
        return false;
    }
    const auto focused = detail::focusedRuleWindowTarget(rawWindows, processId, required);
    CFRelease(rawWindows);
    if (!focused.id)
        return false;
    if (required == FullscreenWindowFilter::None)
        return true;
    const auto& rect = focused.bounds;
    const QRectF bounds(rect.origin.x, rect.origin.y, rect.size.width, rect.size.height);
    if (target)
        return focusedWindowCoversDisplay(bounds, QRectF(target->geometry()));
    uint32_t displayCount = 0;
    if (CGGetActiveDisplayList(0, nullptr, &displayCount) != kCGErrorSuccess || displayCount == 0) {
        return false;
    }
    std::vector<CGDirectDisplayID> displays(displayCount);
    if (CGGetActiveDisplayList(displayCount, displays.data(), &displayCount) != kCGErrorSuccess) {
        return false;
    }
    displays.resize(displayCount);
    for (CGDirectDisplayID display : displays) {
        const CGRect screen = CGDisplayBounds(display);
        if (focusedWindowCoversDisplay(bounds, QRectF(screen.origin.x, screen.origin.y,
                                                      screen.size.width, screen.size.height)))
            return true;
    }
    return false;
}

WindowMatch matchesForeground(const FocusedWindowRules& rules, QScreen* target) {
    NSRunningApplication* frontmost = NSWorkspace.sharedWorkspace.frontmostApplication;
    const pid_t processId = frontmost.processIdentifier;
    return detail::matchesFocusedWindowRules(
        processId, rules,
        [frontmost] {
            NSURL* bundle = frontmost.bundleURL;
            return bundle.isFileURL ? QString::fromNSString(bundle.path) : QString();
        },
        [frontmost, target](FullscreenWindowFilter required) {
            return matchesVisibleWindow(frontmost, target, required);
        },
        [processId] {
            return NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == processId;
        });
}
} // namespace

FocusedWindowMatcher createFocusedWindowMatcher() {
    return [](const FocusedWindowRules& rules) { return matchesForeground(rules, nullptr); };
}
bool focusedFullscreenWindowOnScreen(QScreen* screen) {
    return screen && matchesForeground({FullscreenWindowFilter::AllWindows, {}}, screen) ==
                         WindowMatch::Matched;
}
} // namespace snow_shot::platform
