// SPDX-License-Identifier: Apache-2.0
#include "native_window_chrome.h"

#include <QGuiApplication>
#include <QWidget>
#import <AppKit/AppKit.h>

// AppKit reserves this space when laying out and truncating the window title.
// The Qt pin underneath still handles drawing, input and accessibility.
@interface AdqtCaptionPinSpace : NSView
@end

@implementation AdqtCaptionPinSpace
- (NSView*)hitTest:(NSPoint)point {
    if (![super hitTest:point])
        return nil;
    NSView* content = self.window.contentView;
    return [content hitTest:[self.superview convertPoint:point toView:content.superview]];
}
@end

namespace adqt::widgets::detail {
namespace {
constexpr CGFloat kButtonLeadingInset = 14;
constexpr CGFloat kButtonSpacing = 6;

void layoutCaption(NSWindow* window, int height, NSWindowTitleVisibility titleVisibility) {
    NSView* content = window.contentView;
    if (!content)
        return;
    window.titleVisibility = titleVisibility;
    window.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
    window.movableByWindowBackground = NO;
    [content.superview layoutSubtreeIfNeeded];
    CGFloat x = NSMinX(content.bounds) + kButtonLeadingInset;
    const CGFloat centerY = content.isFlipped ? NSMinY(content.bounds) + height * 0.5
                                              : NSMaxY(content.bounds) - height * 0.5;
    for (auto kind : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
        NSButton* button = [window standardWindowButton:kind];
        if (!button.superview)
            continue;
        const NSPoint center =
            [button.superview convertPoint:NSMakePoint(x + NSWidth(button.frame) * 0.5, centerY)
                                  fromView:content];
        [button setFrameOrigin:NSMakePoint(center.x - NSWidth(button.frame) * 0.5,
                                           center.y - NSHeight(button.frame) * 0.5)];
        x += NSWidth(button.frame) + kButtonSpacing;
    }
}
} // namespace

void syncMacModalCaption(QWidget* caption, QWidget* pin) {
    QWidget* surface = caption->window();
    if (!surface->internalWinId() || QGuiApplication::platformName() != QStringLiteral("cocoa"))
        return;
    NSView* view = reinterpret_cast<NSView*>(surface->internalWinId());
    NSWindow* window = view.window;
    if (!window)
        return;

    const bool dark = caption->palette().color(QPalette::Window).lightness() < 128;
    NSAppearance* appearance =
        [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    if (window.appearance != appearance)
        window.appearance = appearance;

    NSTitlebarAccessoryViewController* accessory = nil;
    for (NSTitlebarAccessoryViewController* item in window.titlebarAccessoryViewControllers) {
        if ([item.view isKindOfClass:AdqtCaptionPinSpace.class]) {
            accessory = item;
            break;
        }
    }
    // Keep the leading accessory installed: without it AppKit can place the title
    // beside the traffic lights. A hidden pin needs no space in the centered layout.
    const CGFloat pinWidth = pin->isHidden() ? 0 : pin->width();
    if (!accessory) {
        accessory = [[[NSTitlebarAccessoryViewController alloc] init] autorelease];
        accessory.layoutAttribute = NSLayoutAttributeLeading;
        accessory.view = [[[AdqtCaptionPinSpace alloc]
            initWithFrame:NSMakeRect(0, 0, pinWidth, caption->height())] autorelease];
        [window addTitlebarAccessoryViewController:accessory];
    } else if (NSWidth(accessory.view.frame) != pinWidth) {
        [accessory.view setFrameSize:NSMakeSize(pinWidth, NSHeight(accessory.view.frame))];
    }

    layoutCaption(window, caption->height(), NSWindowTitleVisible);
    if (pinWidth > 0) {
        const NSRect frame = [accessory.view convertRect:accessory.view.bounds toView:view];
        pin->move(caption->mapFrom(surface, QPoint(qRound(NSMinX(frame)), 0)));
    }
}

void layoutMacWindowCaption(QWidget* surface, int height) {
    if (!surface || !surface->internalWinId() || height <= 0 ||
        QGuiApplication::platformName() != QStringLiteral("cocoa"))
        return;
    NSWindow* window = reinterpret_cast<NSView*>(surface->internalWinId()).window;
    layoutCaption(window, height, NSWindowTitleHidden);
}
} // namespace adqt::widgets::detail
