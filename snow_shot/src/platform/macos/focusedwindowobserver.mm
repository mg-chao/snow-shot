#include "snow_shot/platform/focusedwindowobserver.h"

#import <AppKit/AppKit.h>

#include <QPointer>

namespace snow_shot::platform {

std::unique_ptr<FocusedWindowObserver> createFocusedWindowObserver() {
    auto observer = std::make_unique<FocusedWindowObserver>();
    const QPointer<FocusedWindowObserver> lifetime(observer.get());
    auto* workspace = NSWorkspace.sharedWorkspace;
    auto* center = workspace.notificationCenter;
    // Native fullscreen can switch Spaces without activating a different application.
    for (NSNotificationName name in @[
             NSWorkspaceDidActivateApplicationNotification,
             NSWorkspaceActiveSpaceDidChangeNotification
         ]) {
        id token = [center addObserverForName:name
                                       object:workspace
                                        queue:NSOperationQueue.mainQueue
                                   usingBlock:^(NSNotification*) {
                                     if (lifetime)
                                         emit lifetime->foregroundChanged();
                                   }];
        QObject::connect(observer.get(), &QObject::destroyed,
                         [center, token] { [center removeObserver:token]; });
    }
    return observer;
}

} // namespace snow_shot::platform
