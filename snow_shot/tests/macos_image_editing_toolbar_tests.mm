// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingwindow.h"
#include "snow_shot/presentation/imageeditingcanvas.h"
#include "snow_shot/presentation/screenshotfloatingtoolpalettewindow.h"
#include "widgets/modal.h"
#include "../src/platform/macos/windowcursorcoordinator_p.h"
#include "../../cmake/test-support/macos_native_input.h"

#include <QAbstractEventDispatcher>
#include <QApplication>
#include <QCursor>
#include <QEventLoop>
#include <QScopedValueRollback>
#include <QTimer>
#include <QWindow>
#include <QtCore/qtestsupport_core.h>
#include <optional>
#include <stdexcept>
#include <utility>
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

bool cocoa() {
    return QGuiApplication::platformName() == QStringLiteral("cocoa");
}

NSWindow* native(QWidget& widget) {
    return reinterpret_cast<NSView*>(widget.winId()).window;
}

void settle() {
    QEventLoop loop;
    QObject::connect(QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock,
                     &loop, &QEventLoop::quit, Qt::QueuedConnection);
    QTimer::singleShot(100, &loop, &QEventLoop::quit);
    loop.exec();
}

void requireAbove(QWidget& toolbar, QWidget& preview) {
    settle();
    require(toolbar.isVisible() && preview.isVisible(),
            "the editor preview and toolbar must remain visible");
    require(!toolbar.parentWidget() &&
                toolbar.windowHandle()->transientParent() == preview.windowHandle(),
            "the independent toolbar must retain the preview as its transient owner");
    if (!cocoa())
        return;
    CFArrayRef windows =
        CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    require(windows, "WindowServer must provide the visible window order");
    const auto list = reinterpret_cast<NSArray*>(windows);
    NSUInteger toolbarIndex = NSNotFound;
    NSUInteger previewIndex = NSNotFound;
    for (NSUInteger index = 0; index < list.count; ++index) {
        NSDictionary* info = list[index];
        const NSInteger number = [info[reinterpret_cast<NSString*>(kCGWindowNumber)] integerValue];
        if (number == native(toolbar).windowNumber)
            toolbarIndex = index;
        if (number == native(preview).windowNumber)
            previewIndex = index;
    }
    CFRelease(windows);
    require(toolbarIndex != NSNotFound && previewIndex != NSNotFound,
            "the preview and toolbar must both exist in WindowServer order");
    require(toolbarIndex < previewIndex,
            "raising the image preview must not cover its floating editing toolbar");
    require(native(toolbar).parentWindow == native(preview),
            "Cocoa must maintain child-window ordering above the image preview");
}

void requireDetached(QWidget& toolbar) {
    if (cocoa())
        require(native(toolbar).parentWindow == nil,
                "a hidden or unowned editing toolbar must release its Cocoa owner");
}

// Exercise the editor's own registration and transient ownership without AppKit.
struct OffscreenCursor {
    using Coordinator = snow_shot::platform::macos::detail::WindowCursorCoordinator;
    QPointer<QWidget> hovered;
    QPointer<QWidget> updated;
    Coordinator coordinator{{[] { return true; },
                             [] { return false; },
                             [this](std::optional<QPointF>) { return hovered.data(); },
                             []() -> QWidget* { return nullptr; },
                             [](QWidget*) { return true; },
                             [this](QWidget* target, bool) { updated = target; },
                             {}}};
    QScopedValueRollback<QPointer<Coordinator>> install{Coordinator::shared(), &coordinator};

    bool updates(QWidget* target) {
        hovered = target;
        updated.clear();
        coordinator.invalidateHover();
        QCoreApplication::sendPostedEvents(&coordinator, QEvent::MetaCall);
        return updated == target;
    }
};

void requireToolbarCursor(QWidget& toolbar, QWidget& preview,
                          std::optional<OffscreenCursor>& cursor) {
    auto* button = toolbar.findChild<QWidget*>(QStringLiteral("imageEditingCropRows"));
    require(button && button->isVisible() && button->isEnabled() &&
                button->cursor().shape() == Qt::PointingHandCursor,
            "the editor crop button must request a pointing hand");
    if (cursor) {
        require(cursor->updates(&toolbar),
                "the editor must coordinate cursors for its transient toolbar");
        return;
    }
    if (!macCanPostMouseEvents()) {
        qInfo("Skipping native toolbar hover without event-posting permission");
        return;
    }

    MacCursorRestore restore;
    macActivateApplication();
    [native(preview) makeKeyAndOrderFront:nil];
    require(QTest::qWaitFor([&] { return NSApp.active && native(preview).keyWindow; }),
            "the editor must own keyboard focus before hovering its toolbar");
    auto* focus = QApplication::focusWidget();
    const auto canvasPoint = preview.mapToGlobal(QPoint(100, 100));
    macPostMove(canvasPoint);
    require(QTest::qWaitFor([&] {
                return QCursor::pos() == canvasPoint &&
                       macWindowReceivesPoint(&preview, canvasPoint) &&
                       NSCursor.currentCursor == NSCursor.openHandCursor;
            }),
            "the editor canvas must show the pan cursor before entering the toolbar");
    const auto buttonCenter = [&] { return button->mapToGlobal(button->rect().center()); };
    require(QTest::qWaitFor([&] {
                return toolbar.windowHandle()->isExposed() &&
                       macWindowReceivesPoint(&toolbar, buttonCenter());
            }),
            "the toolbar must be above the preview at the crop button");
    const auto point = buttonCenter();
    macPostMove(point);
    require(QTest::qWaitFor(
                [&] { return button->underMouse() && macWindowReceivesPoint(&toolbar, point); }),
            "the editor crop button must receive the native hover");
    require(
        QTest::qWaitFor([] { return NSCursor.currentCursor == NSCursor.pointingHandCursor; }, 1000),
        "the non-key editor toolbar must display its button's pointing hand");
    require(native(preview).keyWindow && QApplication::focusWidget() == focus,
            "hovering the toolbar must preserve editor focus");
}
} // namespace

void runMacImageEditingToolbarStackingTests() {
    using namespace snow_shot::presentation;
    @autoreleasepool {
        std::optional<OffscreenCursor> cursor;
        if (!cocoa())
            cursor.emplace();
        ImageEditingSource source;
        source.image = QImage(320, 240, QImage::Format_ARGB32_Premultiplied);
        source.image.fill(Qt::white);
        source.canvasRect = QRectF(QPointF(), QSizeF(source.image.size()));
        ImageEditingWindow window;
        window.present(std::move(source));
        auto* preview = window.canvas()->window();
        auto* toolbar =
            qobject_cast<ScreenshotFloatingToolPaletteWindow*>(window.palette()->window());
        require(toolbar, "the editor must use the shared floating toolbar");
        // Overlap the image as a user can by dragging the floating toolbar.
        toolbar->moveContentTo(preview->geometry().center() -
                               toolbar->occupiedContentRect().center());
        toolbar->dragFinished();
        preview->raise();
        preview->activateWindow();
        requireAbove(*toolbar, *preview);
        requireToolbarCursor(*toolbar, *preview, cursor);

        for (const bool staysOnTop : {false, true}) {
            window.modal()->setWindowAlwaysOnTop(staysOnTop);
            preview->raise();
            requireAbove(*toolbar, *preview);

            window.modal()->windowInteractionStarted();
            require(!toolbar->isVisible(), "moving the preview must hide the toolbar");
            requireDetached(*toolbar);
            preview->move(preview->pos() + QPoint(5, 5));
            window.modal()->windowInteractionFinished();
            preview->raise();
            requireAbove(*toolbar, *preview);

            preview->hide();
            require(!toolbar->isVisible(), "hiding the preview must hide its toolbar");
            requireDetached(*toolbar);
            preview->show();
            preview->raise();
            requireAbove(*toolbar, *preview);

            toolbar->releaseNativeSurface();
            require(toolbar->internalWinId() == 0,
                    "the regression must exercise toolbar native-surface recreation");
            toolbar->restoreNativeSurface();
            toolbar->show();
            preview->raise();
            requireAbove(*toolbar, *preview);
        }

        toolbar->setTransientOwnerWindow(nullptr);
        require(!toolbar->windowHandle()->transientParent(),
                "clearing the toolbar owner must clear Qt ownership");
        requireDetached(*toolbar);
        if (cursor)
            require(!cursor->updates(toolbar), "a detached toolbar must release cursor ownership");
        toolbar->setTransientOwnerWindow(preview);
        preview->raise();
        requireAbove(*toolbar, *preview);
        requireToolbarCursor(*toolbar, *preview, cursor);
    }
}
