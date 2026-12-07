#include "snow_shot/platform/macos/applicationactivation.h"
#include "snow_shot/platform/macos/loginitemservice.h"
#include "widgets/detail/native_window_chrome.h"

#import <AppKit/AppKit.h>

#include <QApplication>
#include <QGuiApplication>
#include <QThread>
#include <QWidget>
#include <QWindow>

#include <utility>

@interface SnowShotApplicationDelegateProxy : NSObject <NSApplicationDelegate> {
  @private
    id<NSApplicationDelegate> m_forwardDelegate;
    std::function<void()> m_reopen;
}
- (instancetype)initWithForwardDelegate:(id<NSApplicationDelegate>)forwardDelegate
                                 reopen:(std::function<void()>)reopen;
@end

@implementation SnowShotApplicationDelegateProxy
- (instancetype)initWithForwardDelegate:(id<NSApplicationDelegate>)forwardDelegate
                                 reopen:(std::function<void()>)reopen {
    self = [super init];
    if (self != nil) {
        m_forwardDelegate = [forwardDelegate retain];
        m_reopen = std::move(reopen);
    }
    return self;
}

- (void)dealloc {
    [m_forwardDelegate release];
    [super dealloc];
}

- (BOOL)respondsToSelector:(SEL)selector {
    return [super respondsToSelector:selector] || [m_forwardDelegate respondsToSelector:selector];
}

- (id)forwardingTargetForSelector:(SEL)selector {
    if ([m_forwardDelegate respondsToSelector:selector]) {
        return m_forwardDelegate;
    }
    return [super forwardingTargetForSelector:selector];
}

- (BOOL)applicationShouldHandleReopen:(NSApplication*)application
                    hasVisibleWindows:(BOOL)hasVisibleWindows {
    if (snow_shot::platform::macos::isNativeLoginItemLaunch())
        return YES;
    if ([m_forwardDelegate
            respondsToSelector:@selector(applicationShouldHandleReopen:hasVisibleWindows:)]) {
        [m_forwardDelegate applicationShouldHandleReopen:application
                                       hasVisibleWindows:hasVisibleWindows];
    }
    if (m_reopen) {
        m_reopen();
    }
    return YES;
}
@end

namespace snow_shot::platform::macos {
void configureMainWindowTitleBar(QWidget* window, int titleBarHeight) {
    if (window == nullptr || titleBarHeight <= 0 || QThread::currentThread() != qApp->thread() ||
        QGuiApplication::platformName() != QStringLiteral("cocoa") ||
        window->internalWinId() == 0) {
        return;
    }

    NSView* view = reinterpret_cast<NSView*>(window->internalWinId());
    NSWindow* nativeWindow = view.window;
    if (nativeWindow == nil) {
        return;
    }

    // The main interface is an ordinary app window, even if its native surface
    // previously acquired a floating level. Reapply this on show and state changes.
    nativeWindow.level = NSNormalWindowLevel;
    adqt::widgets::detail::layoutMacWindowCaption(window, titleBarHeight);
}

void activateWindow(QWidget* window) {
    if (window == nullptr || QThread::currentThread() != qApp->thread() ||
        QGuiApplication::platformName() != QStringLiteral("cocoa")) {
        return;
    }
    static_cast<void>(window->winId());
    NSView* view = reinterpret_cast<NSView*>(window->internalWinId());
    NSWindow* nativeWindow = view.window;
    [NSApp activate];
    window->raise();
    window->activateWindow();
    if (QWindow* handle = window->windowHandle()) {
        handle->requestActivate();
    }
    [nativeWindow makeKeyAndOrderFront:nil];
}

class ApplicationReopenHandler::Impl final {
  public:
    explicit Impl(std::function<void()> reopen) {
        previousDelegate = [NSApp.delegate retain];
        proxy =
            [[SnowShotApplicationDelegateProxy alloc] initWithForwardDelegate:previousDelegate
                                                                       reopen:std::move(reopen)];
        NSApp.delegate = proxy;
    }

    ~Impl() {
        if (NSApp.delegate == proxy) {
            NSApp.delegate = previousDelegate;
        }
        [proxy release];
        [previousDelegate release];
    }

  private:
    id<NSApplicationDelegate> previousDelegate = nil;
    SnowShotApplicationDelegateProxy* proxy = nil;
};

ApplicationReopenHandler::ApplicationReopenHandler(std::function<void()> reopen)
    : m_impl(std::make_unique<Impl>(std::move(reopen))) {}

ApplicationReopenHandler::~ApplicationReopenHandler() = default;
} // namespace snow_shot::platform::macos
