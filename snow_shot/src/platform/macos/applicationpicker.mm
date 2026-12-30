// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/applicationpicker.h"
#include "snow_shot/platform/applicationpath.h"
#include "applicationpanel_p.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QPointer>
#include <QWidget>

namespace snow_shot::platform {
void chooseApplicationPath(QWidget* parent, std::function<void(QString)> completion) {
    const QPointer<QWidget> owner(parent);
    NSView* view =
        parent ? (__bridge NSView*)reinterpret_cast<void*>(parent->window()->winId()) : nil;
    NSOpenPanel* panel = detail::applicationPanel(
        QCoreApplication::translate("SpecificAppsSettings", "Add app").toNSString());
    const bool hasOwner = parent != nullptr;
    auto finished = ^(NSModalResponse response) {
      if (hasOwner && !owner)
          return;
      NSURL* url = response == NSModalResponseOK ? panel.URL : nil;
      completion(url.isFileURL ? QString::fromNSString(url.path) : QString());
    };
    if (view.window)
        [panel beginSheetModalForWindow:view.window completionHandler:finished];
    else
        [panel beginWithCompletionHandler:finished];
}

bool isSelectableApplication(const QString& path) {
    const QString normalized = normalizedApplicationPath(path);
    if (normalized.isEmpty())
        return false;
    NSURL* url = [NSURL fileURLWithPath:normalized.toNSString() isDirectory:YES];
    NSNumber* local = nil;
    if (![url getResourceValue:&local forKey:NSURLVolumeIsLocalKey error:nil] || !local.boolValue)
        return false;
    NSBundle* bundle = [NSBundle bundleWithURL:url];
    NSString* type = [bundle objectForInfoDictionaryKey:@"CFBundlePackageType"];
    return [type isKindOfClass:[NSString class]] && [type isEqualToString:@"APPL"] &&
           bundle.executablePath &&
           QFileInfo(QString::fromNSString(bundle.executablePath)).isFile();
}
} // namespace snow_shot::platform
