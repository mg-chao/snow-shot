#include "macos_recording_modal_probe.h"

#include <QWidget>
#import <AppKit/AppKit.h>

bool macosRecordingModalAboveControls(QWidget* modal, QWidget* area, QWidget* toolbar) {
    NSWindow* surface = reinterpret_cast<NSView*>(modal->winId()).window;
    NSArray<NSNumber*>* ordered = [NSWindow windowNumbersWithOptions:0];
    const NSUInteger surfaceIndex = [ordered indexOfObject:@(surface.windowNumber)];
    if (!surface.visible || surface.alphaValue < 0.99 || surfaceIndex == NSNotFound)
        return false;
    for (QWidget* widget : {area, toolbar}) {
        NSWindow* control = reinterpret_cast<NSView*>(widget->winId()).window;
        const NSUInteger controlIndex = [ordered indexOfObject:@(control.windowNumber)];
        if (!control.visible || controlIndex == NSNotFound || surface.level <= control.level ||
            surfaceIndex >= controlIndex)
            return false;
        if (qAbs(control.alphaValue - widget->windowOpacity()) > 0.01)
            return false;
    }
    return true;
}

bool macosFinishRecordingSavePanel(QWidget* area, QWidget* toolbar, bool accept) {
    NSWindow* owner = reinterpret_cast<NSView*>(area->winId()).window;
    NSWindow* sheet = owner.attachedSheet;
    if (![sheet isKindOfClass:[NSSavePanel class]] || !sheet.visible || !sheet.keyWindow ||
        sheet.ignoresMouseEvents ||
        sheet.level <= reinterpret_cast<NSView*>(toolbar->winId()).window.level)
        return false;

    auto* panel = static_cast<NSSavePanel*>(sheet);
    if (accept)
        [owner endSheet:panel returnCode:NSModalResponseOK];
    else
        [panel cancel:nil];
    return true;
}
