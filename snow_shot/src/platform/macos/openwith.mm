// SPDX-License-Identifier: GPL-3.0-or-later
#include "openwith_p.h"

#include <QCoreApplication>
#include <QPromise>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <memory>

namespace snow_shot::platform {
QFuture<OpenWithResult> detail::chooseApplication(const QString& path, ShowPanel panel,
                                                  OpenApplication open) {
    NSURL* image = [NSURL fileURLWithPath:path.toNSString() isDirectory:NO];
    if (!image)
        return QtFuture::makeReadyValueFuture(OpenWithResult::Failed);

    auto promise = std::make_shared<QPromise<OpenWithResult>>();
    promise->start();
    auto finish = ^(OpenWithResult result) {
      promise->addResult(result);
      promise->finish();
    };
    // Let the originating UI close before presenting the application picker.
    dispatch_async(dispatch_get_main_queue(), ^{
      NSString* message =
          QCoreApplication::translate("ScreenshotOpenWith", "Choose an application to open “%1”")
              .arg(QString::fromNSString(image.lastPathComponent))
              .toNSString();
      panel(message, ^(NSModalResponse response, NSURL* app) {
        if (response != NSModalResponseOK || !app) {
            finish(response == NSModalResponseCancel ? OpenWithResult::Dismissed
                                                     : OpenWithResult::Failed);
            return;
        }
        open(image, app, ^(NSRunningApplication* application, NSError* error) {
          finish(application && !error ? OpenWithResult::Accepted : OpenWithResult::Failed);
        });
      });
    });
    return promise->future();
}

QFuture<OpenWithResult> showOpenWith(const QString& path) {
    return detail::chooseApplication(
        path,
        ^(NSString* message, detail::PanelCompletion complete) {
          [NSApp activate];
          NSOpenPanel* panel = NSOpenPanel.openPanel;
          panel.message = message;
          panel.allowedContentTypes = @[ UTTypeApplicationBundle ];
          panel.canChooseDirectories = NO;
          panel.allowsMultipleSelection = NO;
          panel.directoryURL = [NSFileManager.defaultManager URLsForDirectory:NSApplicationDirectory
                                                                    inDomains:NSLocalDomainMask]
                                   .firstObject;
          [panel beginWithCompletionHandler:^(NSModalResponse response) {
            complete(response, panel.URL);
          }];
        },
        ^(NSURL* image, NSURL* app, detail::OpenCompletion completion) {
          [NSWorkspace.sharedWorkspace openURLs:@[ image ]
                           withApplicationAtURL:app
                                  configuration:NSWorkspaceOpenConfiguration.configuration
                              completionHandler:completion];
        });
}
} // namespace snow_shot::platform
