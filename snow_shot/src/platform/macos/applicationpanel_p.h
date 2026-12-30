// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#import <AppKit/AppKit.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

namespace snow_shot::platform::detail {
inline NSOpenPanel* applicationPanel(NSString* message) {
    NSOpenPanel* panel = NSOpenPanel.openPanel;
    panel.message = message;
    panel.allowedContentTypes = @[ UTTypeApplicationBundle ];
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = NO;
    panel.directoryURL = [NSFileManager.defaultManager URLsForDirectory:NSApplicationDirectory
                                                              inDomains:NSLocalDomainMask]
                             .firstObject;
    return panel;
}
} // namespace snow_shot::platform::detail
