#include "crosshairbitmap.h"

#include <QImage>
#include <QPixmap>
#import <AppKit/AppKit.h>

namespace snow_shot::platform::macos {
QCursor crosshairBitmap(qreal dpr) {
    @autoreleasepool {
        NSCursor* cursor = NSCursor.crosshairCursor;
        NSImage* image = cursor.image;
        const NSSize size = image.size;
        QImage bitmap(qRound(size.width * dpr), qRound(size.height * dpr),
                      QImage::Format_ARGB32_Premultiplied);
        if (bitmap.isNull())
            return QCursor(Qt::CrossCursor);
        bitmap.fill(Qt::transparent);
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        if (!space)
            return QCursor(Qt::CrossCursor);
        const auto info = static_cast<CGBitmapInfo>(kCGBitmapByteOrder32Host) |
                          static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedFirst);
        CGContextRef context =
            CGBitmapContextCreate(bitmap.bits(), static_cast<size_t>(bitmap.width()),
                                  static_cast<size_t>(bitmap.height()), 8,
                                  static_cast<size_t>(bitmap.bytesPerLine()), space, info);
        CGColorSpaceRelease(space);
        if (!context)
            return QCursor(Qt::CrossCursor);
        // Let AppKit select the native image representation at the target display scale.
        CGContextScaleCTM(context, dpr, dpr);
        NSGraphicsContext* graphics = [NSGraphicsContext graphicsContextWithCGContext:context
                                                                              flipped:NO];
        if (!graphics) {
            CGContextRelease(context);
            return QCursor(Qt::CrossCursor);
        }
        [NSGraphicsContext saveGraphicsState];
        NSGraphicsContext.currentContext = graphics;
        [image drawInRect:NSMakeRect(0, 0, size.width, size.height)];
        [NSGraphicsContext restoreGraphicsState];
        CGContextRelease(context);
        bitmap.setDevicePixelRatio(dpr);
        return QCursor(QPixmap::fromImage(bitmap), qRound(cursor.hotSpot.x),
                       qRound(cursor.hotSpot.y));
    }
}
} // namespace snow_shot::platform::macos
