// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform/macos/openwith_p.h"

#include <QDeadlineTimer>
#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

template <typename Predicate> void runMainQueueUntil(Predicate ready) {
    QDeadlineTimer timeout(3000);
    while (!ready() && !timeout.hasExpired())
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, true);
    require(ready(), "the native handoff did not finish its next step");
}
} // namespace

void fileManagerMacOSTests() {
    using namespace snow_shot::platform;
    using Result = OpenWithResult;
    struct Scenario {
        NSModalResponse response;
        NSURL* selection;
        Result expected;
    };
    @autoreleasepool {
        NSURL* app = [NSURL fileURLWithPath:@"/Applications/Example.app"];
        const Scenario cases[] = {
            {NSModalResponseCancel, app, Result::Dismissed},
            {NSModalResponseAbort, nil, Result::Failed},
            {NSModalResponseOK, nil, Result::Failed},
            {NSModalResponseOK, app, Result::Accepted},
            {NSModalResponseOK, app, Result::Failed},
        };
        const QString path = QStringLiteral("/tmp/Export #1/Capture ①.png");
        for (const auto& scenario : cases) {
            __block detail::PanelCompletion choose = nil;
            __block detail::OpenCompletion launch = nil;
            auto result = detail::chooseApplication(
                path,
                ^(NSString* message, detail::PanelCompletion complete) {
                  require(NSThread.isMainThread && !choose && !launch,
                          "show the application picker first and only once on the main thread");
                  require(
                      [message isEqualToString:@"Choose an application to open “Capture ①.png”"],
                      "the picker names the image without exposing the staging directory");
                  choose = complete;
                },
                ^(NSURL* image, NSURL* url, detail::OpenCompletion complete) {
                  require([image.path isEqualToString:path.toNSString()] && url == app && !launch,
                          "open the original image with the selected application exactly once");
                  launch = complete;
                });
            require(!choose && !result.isFinished(), "defer the picker until the source UI closes");
            runMainQueueUntil(^{
              return choose != nil;
            });
            require(!result.isFinished() && !launch, "wait for the application picker");
            choose(scenario.response, scenario.selection);
            const bool shouldLaunch = scenario.response == NSModalResponseOK && scenario.selection;
            if (shouldLaunch) {
                runMainQueueUntil(^{
                  return launch != nil;
                });
                require(!result.isFinished(), "wait for the workspace completion");
                if (scenario.expected == Result::Accepted)
                    launch(NSRunningApplication.currentApplication, nil);
                else
                    launch(nil, [NSError errorWithDomain:NSCocoaErrorDomain code:1 userInfo:nil]);
            }
            runMainQueueUntil([&] { return result.isFinished(); });
            require(result.resultCount() == 1 && result.result() == scenario.expected &&
                        (launch != nil) == shouldLaunch,
                    "native outcomes must distinguish cancellation, success and failure");
        }
    }
}
