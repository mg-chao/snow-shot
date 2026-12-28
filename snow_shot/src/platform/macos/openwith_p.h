// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/platform/openwith.h"
#import <AppKit/AppKit.h>

namespace snow_shot::platform::detail {
using PanelCompletion = void (^)(NSModalResponse, NSURL*);
using ShowPanel = void (^)(NSString* message, PanelCompletion);
using OpenCompletion = void (^)(NSRunningApplication*, NSError*);
using OpenApplication = void (^)(NSURL* image, NSURL* app, OpenCompletion);

// Offscreen tests supply the panel and workspace completions independently.
[[nodiscard]] QFuture<OpenWithResult> chooseApplication(const QString& path, ShowPanel panel,
                                                        OpenApplication open);
} // namespace snow_shot::platform::detail
