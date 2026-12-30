#include <QRhiWidget>
#include "snow_shot/presentation/screenshotscrollingthumbnailwidget.h"
#ifdef Q_OS_WIN
#include "../src/platform/windows/captureexclusioncomposition.h"
#include "snow_shot/platform/windowcaptureexclusion.h"
#endif

#include <QApplication>
#include <QEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QWheelEvent>

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

bool close(qreal first, qreal second) {
    return std::abs(first - second) < 0.00001;
}

void mouse(ScreenshotScrollingThumbnailWidget& thumbnail, QEvent::Type type,
           const QPointF& position, Qt::MouseButton button = Qt::NoButton,
           Qt::MouseButtons buttons = Qt::NoButton) {
    QMouseEvent event(type, position, thumbnail.mapToGlobal(position), button, buttons,
                      Qt::NoModifier);
    QApplication::sendEvent(&thumbnail, &event);
}

void applyTrimRequests(ScreenshotScrollingThumbnailWidget& thumbnail, int extent) {
    QObject::connect(&thumbnail, &ScreenshotScrollingThumbnailWidget::trimBoundaryMoved, &thumbnail,
                     [&thumbnail, extent](ScreenshotScrollingTrimEdge edge, int position) {
                         const ScreenshotScrollingTrimRange trim{thumbnail.trimTop(),
                                                                 thumbnail.trimBottom()};
                         thumbnail.setTrimRange(trim.withBoundary(edge, position, extent));
                     });
}

void hoverGeometryAndNavigation(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setRecognitionMode(mode);
    const QSize capture = horizontal ? QSize(400, 640) : QSize(640, 400);
    const QSize source = horizontal ? QSize(2400, 640) : QSize(640, 2400);
    thumbnail.setCaptureViewportSize(capture);
    thumbnail.reset();
    thumbnail.setMaximumPreviewExtent(260);
    QImage preview(horizontal ? QSize(480, 128) : QSize(128, 480), QImage::Format_RGBA8888);
    preview.fill(QColor(80, 100, 120));
    thumbnail.applyPreview({source, 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 2400});
    parent.show();
    thumbnail.show();
    QApplication::processEvents();
    auto* scrollBar = thumbnail.findChild<QScrollBar*>();
    require(scrollBar != nullptr && scrollBar->isVisible(), "long preview needs a scrollbar");
    require(scrollBar->geometry().isValid(), "oriented scrollbar must have a usable hit area");
    scrollBar->setValue(0);
    int notifications = 0;
    QRect notifiedSource;
    QObject::connect(&thumbnail, &ScreenshotScrollingThumbnailWidget::hoverSourceRectChanged,
                     &thumbnail, [&](const QRect& sourceRect) {
                         ++notifications;
                         notifiedSource = sourceRect;
                     });
    const auto position = [horizontal](qreal axis) {
        return horizontal ? QPointF(axis, 64) : QPointF(64, axis);
    };
    mouse(thumbnail, QEvent::MouseMove, position(130));
    QRectF box = thumbnail.hoverPreviewRectForTesting();
    require(close(box.width(), capture.width() * 0.2) &&
                close(box.height(), capture.height() * 0.2),
            "hover rectangle must use the complete capture viewport at uniform scale");
    require(close(horizontal ? box.left() : box.top(), 90), "hover rectangle must be centered");
    require(notifiedSource == (horizontal ? QRect(450, 0, 400, 640) : QRect(0, 450, 640, 400)),
            "hover source crop must match the displayed rectangle");
    mouse(thumbnail, QEvent::MouseMove, position(130.01));
    require(notifications == 1, "subpixel moves inside the same source crop must be coalesced");
    scrollBar->setValue(265);
    require(thumbnail.hoverSourceRectForTesting() ==
                (horizontal ? QRect(715, 0, 400, 640) : QRect(0, 715, 640, 400)),
            "scrolling with a stationary cursor must update the source crop");
    mouse(thumbnail, QEvent::MouseMove, position(1));
    box = thumbnail.hoverPreviewRectForTesting();
    require(close(horizontal ? box.left() : box.top(), 0), "hover must clamp at the near edge");
    require(thumbnail.hoverSourceRectForTesting() ==
                (horizontal ? QRect(265, 0, 400, 640) : QRect(0, 265, 640, 400)),
            "edge clamping must happen before mapping the scrolled source crop");
    mouse(thumbnail, QEvent::MouseMove, position(259));
    box = thumbnail.hoverPreviewRectForTesting();
    require(close(horizontal ? box.right() : box.bottom(), 260),
            "hover must stay entirely inside the far edge");
    require(QRectF(thumbnail.rect()).contains(box), "the hover rectangle must fit the thumbnail");

    mouse(thumbnail, QEvent::MouseMove, QPointF(scrollBar->geometry().center()));
    require(thumbnail.hoverSourceRectForTesting().isEmpty(),
            "scrollbar hover must suppress preview");
    mouse(thumbnail, QEvent::MouseMove, position(130));
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(&thumbnail, &leave);
    require(thumbnail.hoverSourceRectForTesting().isEmpty() && notifiedSource.isEmpty(),
            "leaving must emit an empty source crop");
    const int afterLeave = notifications;
    scrollBar->setValue(20);
    require(notifications == afterLeave, "scrolling after leaving must not reactivate hover");
}

void viewportHighlightFollowsCapture(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    const auto size = [horizontal](int extent) {
        return horizontal ? QSize(extent, 128) : QSize(128, extent);
    };
    const auto viewport = [horizontal, &size](int start) {
        return QRect(horizontal ? QPoint(start, 0) : QPoint(0, start), size(100));
    };
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setRecognitionMode(mode);
    thumbnail.setCaptureViewportSize(size(100));
    thumbnail.setMaximumPreviewExtent(260);
    QImage preview(size(800), QImage::Format_RGBA8888);
    preview.fill(Qt::white);
    thumbnail.applyPreview({preview.size(), 415, ScreenshotScrollingPreviewPatch{preview}},
                           {10, 790});
    auto* bar = thumbnail.findChild<QScrollBar*>();
    require(bar && bar->value() == 255 && thumbnail.highlightedRowsForTesting() == viewport(415),
            "a replacement must reveal its explicit viewport with minimal scrolling");
    const auto bytes = thumbnail.previewAllocatedBytesForTesting();
    const auto moveViewport = [&](int start) {
        thumbnail.applyPreview({preview.size(), start}, {10, 790});
    };
    moveViewport(320);
    require(bar->value() == 255 && thumbnail.highlightedRowsForTesting() == viewport(320),
            "an interior viewport must move independently of the scrollbar");
    QImage rendered(thumbnail.size(), QImage::Format_ARGB32_Premultiplied);
    thumbnail.render(&rendered);
    for (int axis = 0; axis < 260; ++axis) {
        const QColor color =
            horizontal ? rendered.pixelColor(axis, 32) : rendered.pixelColor(32, axis);
        require((color == Qt::white) == (axis >= 65 && axis < 165),
                "only the current viewport should be unmasked after reversing direction");
    }
    moveViewport(100);
    require(bar->value() == 100, "the leading edge should scroll just into view");
    moveViewport(290);
    require(bar->value() == 130, "the trailing edge should scroll just into view");
    bar->setValue(400);
    moveViewport(290);
    require(bar->value() == 400, "repeating a position must preserve manual navigation");
    bar->setSliderDown(true);
    moveViewport(140);
    require(bar->value() == 400 && thumbnail.highlightedRowsForTesting() == viewport(140),
            "a frame in flight must not move the scrollbar being dragged");
    bar->setSliderDown(false);
    moveViewport(810);
    require(bar->value() == bar->maximum() &&
                thumbnail.highlightedRowsForTesting() == viewport(700),
            "the last viewport must end at the last source pixel");
    moveViewport(-1);
    require(bar->value() == 0 && thumbnail.highlightedRowsForTesting() == viewport(0),
            "the first viewport must start at zero");
    require(thumbnail.trimTop() == 10 && thumbnail.trimBottom() == 790 &&
                thumbnail.previewAllocatedBytesForTesting() == bytes &&
                thumbnail.previewImageForTesting() == preview,
            "moving the highlight must preserve trim and preview tiles");
    thumbnail.reset();
    moveViewport(80);
    require(thumbnail.highlightedRowsForTesting().isEmpty() && bar->value() == 0,
            "position updates cannot restore a cleared preview");
}

void wheelReachesEndAfterFractionalFollow(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setRecognitionMode(mode);
    const QSize capture = horizontal ? QSize(400, 640) : QSize(640, 400);
    const QSize source = horizontal ? QSize(2400, 640) : QSize(640, 2400);
    thumbnail.setCaptureViewportSize(capture);
    thumbnail.setMaximumPreviewExtent(400);
    QImage preview(horizontal ? QSize(480, 128) : QSize(128, 480), QImage::Format_RGBA8888);
    preview.fill(Qt::white);
    thumbnail.applyPreview({source, 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 2400});
    parent.show();
    thumbnail.show();
    QApplication::processEvents();

    // The automatic scroll ends at 79.2 logical pixels. Rounding to 80 would
    // make the scrollbar think it has already reached the last source pixel.
    thumbnail.applyPreview({source, 1996}, {0, 2400});
    const QPointF point = horizontal ? QPointF(395, 60) : QPointF(60, 395);
    mouse(thumbnail, QEvent::MouseMove, point);
    const auto hoverStart = [&] {
        const auto rect = thumbnail.hoverSourceRectForTesting();
        return horizontal ? rect.x() : rect.y();
    };
    require(hoverStart() == 1996, "following must retain the fractional display offset");
    QWheelEvent wheel(point, thumbnail.mapToGlobal(point), QPoint(), QPoint(0, -120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&thumbnail, &wheel);
    require(wheel.isAccepted() && hoverStart() == 2000,
            "one wheel step must reach the final four source pixels");
}

void fineWheelMovementAccumulates(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setRecognitionMode(mode);
    thumbnail.setCaptureViewportSize(horizontal ? QSize(50, 32) : QSize(32, 50));
    thumbnail.setMaximumPreviewExtent(240);
    const QSize source = horizontal ? QSize(150, 32) : QSize(32, 150);
    QImage preview(source * 4, QImage::Format_RGBA8888);
    preview.fill(Qt::white);
    thumbnail.applyPreview({source, 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 150});
    parent.show();
    thumbnail.show();
    QApplication::processEvents();
    auto* bar = thumbnail.findChild<QScrollBar*>();
    require(bar && bar->isVisible(), "the enlarged preview must be scrollable");
    const QPointF point(64, 64);
    const auto wheel = [&](int pixels) {
        const QPoint delta = horizontal ? QPoint(pixels, 0) : QPoint(0, pixels);
        QWheelEvent event(point, thumbnail.mapToGlobal(point), delta, {}, Qt::NoButton,
                          Qt::NoModifier, Qt::ScrollUpdate, false);
        QApplication::sendEvent(&thumbnail, &event);
        require(event.isAccepted(), "fractional wheel movement must stay in the thumbnail");
    };
    for (int i = 0; i < 20; ++i)
        wheel(-1);
    require(bar->value() == 5, "twenty preview pixels at 4x must scroll five source pixels");
    wheel(20);
    require(bar->value() == 0, "one reverse event must undo the same distance in small steps");

    wheel(3);
    wheel(-4);
    require(bar->value() == 1, "scrolling past the start must not delay reversing direction");
    wheel(-1);
    bar->setValue(10);
    wheel(-1);
    require(bar->value() == 10, "manual navigation must discard pending wheel movement");
    thumbnail.applyPreview({source, 100}, {0, 150});
    wheel(-3);
    wheel(4);
    require(bar->value() == bar->maximum() - 1,
            "scrolling past the end must not delay reversing direction");
}

void exactFitKeepsScrollbarOutOfHoverArea(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    const auto size = [horizontal](int extent, int cross) {
        return horizontal ? QSize(extent, cross) : QSize(cross, extent);
    };
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setRecognitionMode(mode);
    thumbnail.setCaptureViewportSize(size(400, 420));
    thumbnail.setMaximumPreviewExtent(256);
    QImage preview(size(256, 128), QImage::Format_RGBA8888);
    preview.fill(Qt::white);
    thumbnail.applyPreview({size(840, 420), 440, ScreenshotScrollingPreviewPatch{preview}},
                           {0, 840});
    parent.show();
    thumbnail.show();
    QApplication::processEvents();
    auto* bar = thumbnail.findChild<QScrollBar*>();
    require(bar && !bar->isVisible() && bar->maximum() == 0,
            "840 source pixels at scale 128/420 must fit exactly in 256 preview pixels");
    mouse(thumbnail, QEvent::MouseMove, horizontal ? QPointF(100, 125) : QPointF(125, 100));
    require(!thumbnail.hoverSourceRectForTesting().isEmpty(),
            "the scrollbar strip must remain available for hover when the image fits");

    QImage patch(size(1, 128), QImage::Format_RGBA8888);
    patch.fill(Qt::white);
    thumbnail.applyPreview(
        {size(841, 420), 441,
         ScreenshotScrollingPreviewPatch{patch, ScreenshotScrollingStitchChange::Append}},
        {0, 841});
    require(bar->isVisible() && bar->maximum() == 1 && bar->value() == 1,
            "one extra source pixel must enable exactly one step of scrolling");
}

void cropDistanceUsesPhysicalPixels(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    const auto size = [horizontal](int extent, int cross) {
        return horizontal ? QSize(extent, cross) : QSize(cross, extent);
    };
    constexpr int extent = 256;
    for (const int cross : {64, 128, 512}) {
        const qreal scale = 128.0 / cross;
        const QSize source = size(extent, cross);
        QImage preview(size(qRound(extent * scale), 128), QImage::Format_RGBA8888);
        preview.fill(Qt::white);
        QWidget parent;
        ScreenshotScrollingThumbnailWidget thumbnail(parent);
        thumbnail.setRecognitionMode(mode);
        thumbnail.setCaptureViewportSize(source);
        applyTrimRequests(thumbnail, extent);
        for (const bool head : {true, false}) {
            // Supply a fractional display scale independently of the thumbnail scale.
            thumbnail.reset(
                [](const QPointF& from, const QPointF& to) { return (to - from) * 1.5; });
            thumbnail.applyPreview({source, 0, ScreenshotScrollingPreviewPatch{preview}},
                                   {16, 240});
            const int start = head ? 16 : 240;
            const int direction = head ? 1 : -1;
            const auto point = [&](qreal pixels, int lateral = 0) {
                const qreal axis = start * scale + direction * (2 + pixels / 1.5);
                return horizontal ? QPointF(axis, 64 + lateral) : QPointF(64 + lateral, axis);
            };
            const auto check = [&](int pixels) {
                const int boundary = start + direction * pixels;
                require(
                    thumbnail.trimTop() == (head ? boundary : 16) &&
                        thumbnail.trimBottom() == (head ? 240 : boundary),
                    "only physical displacement on the crop axis should move the selected edge");
            };
            mouse(thumbnail, QEvent::MouseButtonPress, point(0), Qt::LeftButton, Qt::LeftButton);
            // Subpixel samples must accumulate before rounding in either drag direction.
            for (int step = 1; step <= 5; ++step) {
                mouse(thumbnail, QEvent::MouseMove, point(step / 5.0), Qt::NoButton,
                      Qt::LeftButton);
                check(step < 3 ? 0 : 1);
            }
            for (int pixels = 1; pixels <= 10; ++pixels) {
                mouse(thumbnail, QEvent::MouseMove, point(pixels, 20), Qt::NoButton,
                      Qt::LeftButton);
                check(pixels);
            }
            for (const int pixels : {0, -10, -50, 500, 9}) {
                mouse(thumbnail, QEvent::MouseMove, point(pixels), Qt::NoButton, Qt::LeftButton);
                check(std::clamp(pixels, -16, 223));
            }
            mouse(thumbnail, QEvent::MouseButtonRelease, point(10), Qt::LeftButton);
            check(10);
        }
        // Reusing a thumbnail with the switch off restores absolute preview positioning.
        thumbnail.reset();
        thumbnail.applyPreview({source, 0, ScreenshotScrollingPreviewPatch{preview}}, {0, extent});
        const QPointF origin = horizontal ? QPointF(0, 64) : QPointF(64, 0);
        mouse(thumbnail, QEvent::MouseButtonPress, origin, Qt::LeftButton, Qt::LeftButton);
        mouse(thumbnail, QEvent::MouseButtonRelease,
              origin + (horizontal ? QPointF(10, 0) : QPointF(0, 10)), Qt::LeftButton);
        require(thumbnail.trimTop() == qRound(10 / scale),
                "disabled precision must map the pointer through the preview scale");
    }
}

void preciseCropIgnoresPreviewNavigationAndCancelsOnReplacement() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.reset([](const QPointF& from, const QPointF& to) { return to - from; });
    thumbnail.setCaptureViewportSize(QSize(512, 400));
    thumbnail.setMaximumPreviewExtent(150);
    QImage preview(128, 300, QImage::Format_RGBA8888);
    preview.fill(Qt::white);
    const ScreenshotScrollingPreviewUpdate frame{QSize(512, 1200), 0,
                                                 ScreenshotScrollingPreviewPatch{preview}};
    thumbnail.applyPreview(frame, {0, 1200});
    applyTrimRequests(thumbnail, 1200);
    parent.show();
    QApplication::processEvents();
    auto* bar = thumbnail.findChild<QScrollBar*>();
    require(bar && bar->isVisible(), "the long preview must be scrollable");
    const QPointF start(64, 2);
    mouse(thumbnail, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    QWheelEvent wheel(start, thumbnail.mapToGlobal(start), {}, QPoint(0, -120), Qt::LeftButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&thumbnail, &wheel);
    require(bar->value() > 0 && thumbnail.trimTop() == 0,
            "scrolling the preview alone must not trim any pixels");
    thumbnail.move(thumbnail.pos() + QPoint(0, 5));
    require(!thumbnail.hoverSourceRectForTesting().isEmpty(),
            "moving the thumbnail during a drag must preserve the active crop guide");
    mouse(thumbnail, QEvent::MouseMove, QPointF(64, 7), Qt::NoButton, Qt::LeftButton);
    require(thumbnail.trimTop() == 10 && bar->value() == 10,
            "the next drag step must bring the precise edge back into view");
    thumbnail.applyPreview(frame, {0, 1200});
    mouse(thumbnail, QEvent::MouseButtonRelease, QPointF(64, 32), Qt::LeftButton);
    require(thumbnail.trimTop() == 0 && QWidget::mouseGrabber() != &thumbnail,
            "a stale drag must not trim a replacement image");
}

void growthKeepsDraggedBoundaryOnSameContent(ScreenshotScrollingRecognitionMode mode,
                                             bool precise) {
    using Change = ScreenshotScrollingStitchChange;
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    const auto size = [horizontal](int extent) {
        return horizontal ? QSize(extent, 128) : QSize(128, extent);
    };
    QImage preview(size(500), QImage::Format_RGBA8888);
    preview.fill(Qt::white);
    // Each in-flight patch contains 30 new pixels and 10 pixels of overlap.
    QImage patch(size(40), QImage::Format_RGBA8888);
    patch.fill(Qt::white);
    const ScreenshotScrollingTrimRange original{40, 460};
    for (const auto change : {Change::Prepend, Change::Append}) {
        for (const bool head : {true, false}) {
            QWidget parent;
            ScreenshotScrollingThumbnailWidget thumbnail(parent);
            thumbnail.setRecognitionMode(mode);
            if (precise)
                thumbnail.reset([](const QPointF& from, const QPointF& to) { return to - from; });
            thumbnail.setCaptureViewportSize(size(100));
            thumbnail.setMaximumPreviewExtent(100);
            thumbnail.applyPreview({size(500), 0, ScreenshotScrollingPreviewPatch{preview}},
                                   original);
            parent.show();
            thumbnail.show();
            QApplication::processEvents();
            auto* bar = thumbnail.findChild<QScrollBar*>();
            require(bar != nullptr, "the preview needs a scrollbar");
            bar->setValue(head ? 0 : bar->maximum());
            applyTrimRequests(thumbnail, 530);
            std::optional<int> draggedBoundary;
            QObject::connect(
                &thumbnail, &ScreenshotScrollingThumbnailWidget::hoverSourceRectChanged, &thumbnail,
                [&](const QRect&, std::optional<int> boundary) { draggedBoundary = boundary; });
            // Press slightly inside the hit area on one edge to check that
            // stationary release does not snap the crop to the pointer.
            const int axis = head ? 42 : 60;
            const QPointF point = horizontal ? QPointF(axis, 64) : QPointF(64, axis);
            mouse(thumbnail, QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::LeftButton);
            const auto before = thumbnail.hoverPreviewRectForTesting();
            const int boundary = head ? original.top : original.bottom;
            require(!before.isEmpty() && draggedBoundary == boundary,
                    "pressing a handle must identify its source boundary");

            const ScreenshotScrollingPreviewUpdate growth{
                size(530), change == Change::Prepend ? 0 : 430,
                ScreenshotScrollingPreviewPatch{patch, change, 10}};
            thumbnail.applyPreview(growth,
                                   original.afterStitch(mode, size(500), growth, draggedBoundary));
            const int expected = boundary + (change == Change::Prepend ? 30 : 0);
            require(thumbnail.hoverPreviewRectForTesting() == before && draggedBoundary == expected,
                    "growth mid-drag must keep the same content under the pointer");
            const QPointF end =
                precise ? point + (horizontal ? QPointF(10, 0) : QPointF(0, 10)) : point;
            if (precise) {
                bar->setValue(bar->maximum() / 2);
                mouse(thumbnail, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
                require(
                    draggedBoundary == expected + 10 && bar->value() <= *draggedBoundary &&
                        bar->value() + bar->pageStep() >= *draggedBoundary,
                    "after growth and scrolling, the preview must follow the moved source edge");
            }
            mouse(thumbnail, QEvent::MouseButtonRelease, end, Qt::LeftButton);
            require((head ? thumbnail.trimTop() : thumbnail.trimBottom()) ==
                        expected + (precise ? 10 : 0),
                    "releasing without moving must preserve the rebased crop boundary");
        }
    }
}

void constrainedViewportPreservesAspectAndSourceBounds(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setRecognitionMode(mode);
    const QSize capture = horizontal ? QSize(400, 64) : QSize(64, 400);
    const QSize source = horizontal ? QSize(2417, 64) : QSize(64, 2417);
    thumbnail.setCaptureViewportSize(capture);
    thumbnail.setMaximumPreviewExtent(127);
    QImage preview(horizontal ? QSize(4834, 128) : QSize(128, 4834), QImage::Format_RGBA8888);
    preview.fill(Qt::white);
    thumbnail.applyPreview({source, 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 2417});
    parent.show();
    thumbnail.show();
    QApplication::processEvents();
    auto* scrollBar = thumbnail.findChild<QScrollBar*>();
    require(scrollBar != nullptr, "constrained preview needs a scrollbar");
    const QPointF point = horizontal ? QPointF(60, 4) : QPointF(4, 60);
    thumbnail.applyPreview({source, 1003}, {0, 2417});
    QImage rendered(thumbnail.size() * 2, QImage::Format_ARGB32_Premultiplied);
    rendered.setDevicePixelRatio(2);
    thumbnail.render(&rendered);
    const int last = (horizontal ? rendered.width() : rendered.height()) - 1;
    for (const int axis : {0, last}) {
        require(rendered.pixelColor(horizontal ? QPoint(axis, 8) : QPoint(8, axis)) == Qt::white,
                "no masked strip should remain when the full viewport fits exactly");
    }
    mouse(thumbnail, QEvent::MouseMove, point);
    require(thumbnail.hoverSourceRectForTesting() == thumbnail.highlightedRowsForTesting() &&
                thumbnail.hoverSourceRectForTesting().topLeft() ==
                    (horizontal ? QPoint(1003, 0) : QPoint(0, 1003)),
            "a full-size highlight must stay visible at a fractional scroll offset");
    scrollBar->setValue(scrollBar->maximum());
    const QRectF box = thumbnail.hoverPreviewRectForTesting();
    require(!box.isEmpty() && close(box.width() / box.height(),
                                    static_cast<qreal>(capture.width()) / capture.height()),
            "constrained thumbnail must retain capture aspect ratio");
    require(QRectF(thumbnail.rect()).contains(box),
            "a narrow capture rectangle must fit the visible thumbnail");
    require(close(horizontal ? box.width() : box.height(), 127),
            "uniform shrink must make the complete capture fit the available extent");
    const QRect expected = horizontal ? QRect(2017, 0, 400, 64) : QRect(0, 2017, 64, 400);
    require(thumbnail.hoverSourceRectForTesting() == expected,
            "fractional display extent at the scrollbar maximum must reach the final source pixel");
}

void lifecycleAndTrimPriority() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setCaptureViewportSize(QSize(128, 100));
    QImage preview(128, 400, QImage::Format_RGBA8888);
    preview.fill(Qt::white);
    thumbnail.applyPreview({preview.size(), 0, ScreenshotScrollingPreviewPatch{preview}},
                           {0, preview.height()});
    parent.show();
    thumbnail.show();
    QApplication::processEvents();
    applyTrimRequests(thumbnail, preview.height());
    std::optional<int> draggedBoundary;
    QObject::connect(
        &thumbnail, &ScreenshotScrollingThumbnailWidget::hoverSourceRectChanged, &thumbnail,
        [&](const QRect&, std::optional<int> boundary) { draggedBoundary = boundary; });
    mouse(thumbnail, QEvent::MouseMove, QPointF(64, 100));
    require(!thumbnail.hoverSourceRectForTesting().isEmpty(), "hover should start before trimming");
    mouse(thumbnail, QEvent::MouseButtonPress, QPointF(64, 0), Qt::LeftButton, Qt::LeftButton);
    require(draggedBoundary == 0 &&
                thumbnail.hoverSourceRectForTesting() == QRect(0, -50, 128, 100),
            "trim press must preview the viewport centered on the crop boundary");
    mouse(thumbnail, QEvent::MouseMove, QPointF(64, 20), Qt::NoButton, Qt::LeftButton);
    require(thumbnail.trimTop() == 20 && draggedBoundary == 20 &&
                thumbnail.hoverSourceRectForTesting() == QRect(0, -30, 128, 100),
            "active trim drag must update the crop and its boundary-centered preview");
    mouse(thumbnail, QEvent::MouseButtonRelease, QPointF(64, 20), Qt::LeftButton);
    require(!draggedBoundary && !thumbnail.hoverSourceRectForTesting().isEmpty(),
            "trim release must restore ordinary hover and clear the dragged boundary");
    for (const auto type : {QEvent::Hide, QEvent::WindowDeactivate, QEvent::UngrabMouse}) {
        mouse(thumbnail, QEvent::MouseMove, QPointF(64, 100));
        QEvent interruption(type);
        QApplication::sendEvent(&thumbnail, &interruption);
        require(thumbnail.hoverSourceRectForTesting().isEmpty(),
                "lifecycle event must clear hover");
    }
    mouse(thumbnail, QEvent::MouseMove, QPointF(64, 100));
    thumbnail.move(thumbnail.pos() + QPoint(1, 1));
    require(thumbnail.hoverSourceRectForTesting().isEmpty(),
            "moving the thumbnail must clear hover");
    mouse(thumbnail, QEvent::MouseMove, QPointF(64, 100));
    thumbnail.setCaptureViewportSize(QSize(128, 80));
    require(thumbnail.hoverSourceRectForTesting().isEmpty(),
            "capture-area changes must clear hover");
    mouse(thumbnail, QEvent::MouseMove, QPointF(64, 100));
    thumbnail.reset();
    require(thumbnail.hoverSourceRectForTesting().isEmpty(), "reset must clear hover");
    thumbnail.applyPreview({preview.size(), 0, ScreenshotScrollingPreviewPatch{preview}},
                           {0, preview.height()});
    mouse(thumbnail, QEvent::MouseMove, QPointF(64, 100));
    require(thumbnail.hoverSourceRectForTesting().height() == 80,
            "reset must preserve an explicitly configured capture viewport");
    thumbnail.setRecognitionMode(ScreenshotScrollingRecognitionMode::Horizontal);
    require(thumbnail.hoverSourceRectForTesting().isEmpty(),
            "recognition changes must clear hover");
}

void cropPreviewTracksBothHandlesAndThumbnailScrolling(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    const QSize capture = horizontal ? QSize(400, 650) : QSize(650, 400);
    const QSize source = horizontal ? QSize(2417, 650) : QSize(650, 2417);
    const qreal scale = 128.0 / 650;
    for (const bool head : {true, false}) {
        QWidget parent;
        ScreenshotScrollingThumbnailWidget thumbnail(parent);
        thumbnail.setRecognitionMode(mode);
        thumbnail.setCaptureViewportSize(capture);
        thumbnail.setMaximumPreviewExtent(260);
        QImage preview(horizontal ? QSize(476, 128) : QSize(128, 476), QImage::Format_RGBA8888);
        preview.fill(Qt::white);
        thumbnail.applyPreview({source, 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 2417});
        parent.show();
        thumbnail.show();
        QApplication::processEvents();
        auto* scrollBar = thumbnail.findChild<QScrollBar*>();
        require(scrollBar != nullptr, "crop navigation requires a scrollbar");
        scrollBar->setValue(head ? 0 : scrollBar->maximum());
        applyTrimRequests(thumbnail, horizontal ? source.width() : source.height());
        std::optional<int> draggedBoundary;
        QObject::connect(
            &thumbnail, &ScreenshotScrollingThumbnailWidget::hoverSourceRectChanged, &thumbnail,
            [&](const QRect&, std::optional<int> boundary) { draggedBoundary = boundary; });
        const auto position = [horizontal](qreal axis, qreal cross = 64) {
            return horizontal ? QPointF(axis, cross) : QPointF(cross, axis);
        };
        const auto checkBoundary = [&] {
            const int boundary = head ? thumbnail.trimTop() : thumbnail.trimBottom();
            const QRect expected = horizontal ? QRect(boundary - 200, 0, 400, 650)
                                              : QRect(0, boundary - 200, 650, 400);
            require(draggedBoundary == boundary &&
                        thumbnail.hoverSourceRectForTesting() == expected,
                    "crop preview must follow the actual trim boundary at full capture size");
            const QRectF box = thumbnail.hoverPreviewRectForTesting();
            const qreal offset = std::min(scrollBar->value() * scale, 2417 * scale - 260);
            require(
                close(horizontal ? box.center().x() : box.center().y(), boundary * scale - offset),
                "thumbnail crop highlight must stay centered on its boundary after scrolling");
        };
        mouse(thumbnail, QEvent::MouseButtonPress, position(head ? 0 : 259), Qt::LeftButton,
              Qt::LeftButton);
        const int pressedOffset = scrollBar->value();
        thumbnail.applyPreview({source, head ? 2017 : 1}, {0, 2417});
        require(scrollBar->value() == pressedOffset,
                "a final capture during a trim drag must not displace the handle");
        checkBoundary();
        require(!QRect(QPoint(), source).contains(thumbnail.hoverSourceRectForTesting()),
                "crop windows at either result edge must extend beyond the result");
        mouse(thumbnail, QEvent::MouseMove, position(120), Qt::NoButton, Qt::LeftButton);
        checkBoundary();
        scrollBar->setValue(head ? 70 : scrollBar->maximum() - 70);
        checkBoundary();
        const int oldOffset = scrollBar->value();
        mouse(thumbnail, QEvent::MouseMove, position(head ? -40 : 300, -100), Qt::NoButton,
              Qt::LeftButton);
        checkBoundary();
        require(head ? scrollBar->value() < oldOffset : scrollBar->value() > oldOffset,
                "dragging outside the thumbnail must preserve trim auto-scrolling");
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(&thumbnail, &leave);
        checkBoundary();
        QEvent enterScrollBar(QEvent::Enter);
        QApplication::sendEvent(scrollBar, &enterScrollBar);
        checkBoundary();
        mouse(thumbnail, QEvent::MouseButtonRelease, position(head ? -40 : 300), Qt::LeftButton);
        require(!draggedBoundary && thumbnail.hoverSourceRectForTesting().isEmpty(),
                "releasing outside the thumbnail must remove crop preview and its guide");

        scrollBar->setValue(head ? 0 : scrollBar->maximum());
        const int boundary = head ? thumbnail.trimTop() : thumbnail.trimBottom();
        const qreal offset = std::min(scrollBar->value() * scale, 2417 * scale - 260);
        mouse(thumbnail, QEvent::MouseButtonPress, position(boundary * scale - offset),
              Qt::LeftButton, Qt::LeftButton);
        require(draggedBoundary == boundary,
                "a second trim press must activate crop preview again");
        QEvent interruption(QEvent::WindowDeactivate);
        QApplication::sendEvent(&thumbnail, &interruption);
        require(!draggedBoundary && thumbnail.hoverSourceRectForTesting().isEmpty(),
                "interrupting a crop drag must remove its transient preview");
    }
}

void cropPreviewUsesClampedTrimAndFullCaptureSize() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setCaptureViewportSize(QSize(128, 100));
    QImage preview(128, 50, QImage::Format_RGBA8888);
    preview.fill(Qt::white);
    thumbnail.applyPreview({preview.size(), 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 50});
    applyTrimRequests(thumbnail, preview.height());
    mouse(thumbnail, QEvent::MouseButtonPress, QPointF(64, 0), Qt::LeftButton, Qt::LeftButton);
    mouse(thumbnail, QEvent::MouseMove, QPointF(64, 100), Qt::NoButton, Qt::LeftButton);
    require(thumbnail.trimTop() == 49 &&
                thumbnail.hoverSourceRectForTesting() == QRect(0, -1, 128, 100),
            "crossing the opposite trim must center on the clamped boundary without shrinking");
    mouse(thumbnail, QEvent::MouseButtonRelease, QPointF(64, 100), Qt::LeftButton);
}

void blueHoverFillKeepsTrimHandlesVisible() {
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setCaptureViewportSize(QSize(128, 100));
    QImage preview(128, 200, QImage::Format_RGBA8888);
    preview.fill(QColor(80, 100, 120));
    thumbnail.applyPreview({preview.size(), 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 200});
    QImage before(thumbnail.size(), QImage::Format_ARGB32_Premultiplied);
    before.fill(Qt::transparent);
    thumbnail.render(&before);
    mouse(thumbnail, QEvent::MouseMove, QPointF(64, 25));
    QImage after(thumbnail.size(), QImage::Format_ARGB32_Premultiplied);
    after.fill(Qt::transparent);
    thumbnail.render(&after);
    const QColor base = before.pixelColor(64, 25);
    const QColor hovered = after.pixelColor(64, 25);
    require(hovered.blue() > base.blue() && hovered.red() < base.red(),
            "hover must add a semi-transparent blue fill");
    require(after.pixelColor(64, 0) == QColor(QStringLiteral("#faad14")),
            "orange trim handles must be painted above hover fill");
}

void terminalTrimHandleReachesRasterEdge(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    for (const int sourceExtent : {1001, 1003, 1300}) {
        QWidget parent;
        ScreenshotScrollingThumbnailWidget thumbnail(parent);
        thumbnail.setRecognitionMode(mode);
        const QSize source = horizontal ? QSize(sourceExtent, 650) : QSize(650, sourceExtent);
        thumbnail.setCaptureViewportSize(source);
        const int previewExtent = qRound(sourceExtent * 128.0 / 650);
        QImage preview(horizontal ? QSize(previewExtent, 128) : QSize(128, previewExtent),
                       QImage::Format_RGBA8888);
        preview.fill(Qt::white);
        thumbnail.applyPreview({source, 0, ScreenshotScrollingPreviewPatch{preview}},
                               {0, sourceExtent});
        for (const qreal dpr : {1.0, 1.5, 2.0}) {
            QImage rendered(
                QSize(qRound(thumbnail.width() * dpr), qRound(thumbnail.height() * dpr)),
                QImage::Format_ARGB32_Premultiplied);
            rendered.setDevicePixelRatio(dpr);
            rendered.fill(Qt::transparent);
            thumbnail.render(&rendered);
            const int crossExtent = horizontal ? rendered.height() : rendered.width();
            for (int cross = 0; cross < crossExtent; ++cross) {
                const QColor edge = horizontal ? rendered.pixelColor(rendered.width() - 1, cross)
                                               : rendered.pixelColor(cross, rendered.height() - 1);
                require(edge == QColor(QStringLiteral("#faad14")),
                        "terminal trim handle must reach the raster edge without a black strip");
            }
        }
    }
}

void tilePaintingPreservesOffsetsAfterEdgePatches(ScreenshotScrollingRecognitionMode mode) {
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setRecognitionMode(mode);
    thumbnail.setCaptureViewportSize(horizontal ? QSize(100, 128) : QSize(128, 100));
    thumbnail.setMaximumPreviewExtent(400);
    const auto image = [horizontal](int extent, const QColor& color) {
        QImage value(horizontal ? QSize(extent, 128) : QSize(128, extent), QImage::Format_RGBA8888);
        value.fill(color);
        return value;
    };
    const QColor initialColor(20, 40, 60);
    const QColor appendedColor(80, 100, 120);
    const QColor prependedColor(140, 160, 180);
    const QImage initial = image(520, initialColor);
    thumbnail.applyPreview({initial.size(), 0, ScreenshotScrollingPreviewPatch{initial}}, {0, 520});
    thumbnail.applyPreview(
        {horizontal ? QSize(600, 128) : QSize(128, 600), 500,
         ScreenshotScrollingPreviewPatch{image(180, appendedColor),
                                         ScreenshotScrollingStitchChange::Append, 100}},
        {0, 600});
    thumbnail.applyPreview(
        {horizontal ? QSize(660, 128) : QSize(128, 660), 0,
         ScreenshotScrollingPreviewPatch{image(150, prependedColor),
                                         ScreenshotScrollingStitchChange::Prepend, 90}},
        {0, 660});
    parent.show();
    thumbnail.show();
    QApplication::processEvents();
    auto* scrollBar = thumbnail.findChild<QScrollBar*>();
    require(scrollBar != nullptr, "edge-patch paint needs its scrollbar");
    const auto paint = [&] {
        QImage rendered(thumbnail.size(), QImage::Format_ARGB32_Premultiplied);
        rendered.fill(Qt::transparent);
        thumbnail.render(&rendered);
        return rendered;
    };
    const auto pixel = [horizontal](const QImage& rendered, int axis) {
        return horizontal ? rendered.pixelColor(axis, 64) : rendered.pixelColor(64, axis);
    };
    const QImage first = paint();
    require(pixel(first, 20) == prependedColor,
            "paint index must include the new partially filled leading tile");
    require(pixel(first, 80) == prependedColor,
            "paint index must cross the refreshed leading overlap correctly");
    scrollBar->setValue(scrollBar->maximum());
    const QImage last = paint();
    const QColor initialDimmed = pixel(last, 20);
    const QColor appendedDimmed = pixel(last, 300);
    require(initialDimmed.red() < appendedDimmed.red() &&
                initialDimmed.blue() < appendedDimmed.blue(),
            "paint index must keep source order across appended tiles at the viewport end");
}

#ifdef Q_OS_WIN
void thumbnailCaptureCompositionRegistration() {
    namespace composition = snow_shot::platform::windows::detail;
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    require(composition::allowsCaptureExclusionComposition(&thumbnail),
            "scrolling thumbnail must opt into the older Windows capture exclusion fallback");
    thumbnail.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                             Qt::WindowDoesNotAcceptFocus);
    thumbnail.setAttribute(Qt::WA_ShowWithoutActivating);
    thumbnail.setAttribute(Qt::WA_TranslucentBackground);
    for (const auto mode : {ScreenshotScrollingRecognitionMode::Vertical,
                            ScreenshotScrollingRecognitionMode::Horizontal}) {
        thumbnail.setRecognitionMode(mode);
        thumbnail.reset();
        thumbnail.releaseNativeSurface();
        require(thumbnail.internalWinId() == 0 && !thumbnail.isVisible() &&
                    !composition::usesCaptureExclusionComposition(&thumbnail),
                "thumbnail registration and reset must not create a native or GPU surface");
        require(composition::allowsCaptureExclusionComposition(&thumbnail),
                "thumbnail fallback eligibility must survive reset and native surface release");
    }
}

void thumbnailNativeCaptureComposition(ScreenshotScrollingRecognitionMode mode, bool visible) {
    namespace composition = snow_shot::platform::windows::detail;
    QWidget parent;
    ScreenshotScrollingThumbnailWidget thumbnail(parent);
    thumbnail.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                             Qt::WindowDoesNotAcceptFocus);
    thumbnail.setAttribute(Qt::WA_ShowWithoutActivating);
    thumbnail.setAttribute(Qt::WA_TranslucentBackground);
    thumbnail.setRecognitionMode(mode);
    QImage preview(mode == ScreenshotScrollingRecognitionMode::Horizontal ? QSize(256, 128)
                                                                          : QSize(128, 256),
                   QImage::Format_RGBA8888);
    preview.fill(QColor(80, 100, 120));
    thumbnail.applyPreview({preview.size(), 0, ScreenshotScrollingPreviewPatch{preview}}, {0, 256});
    // The overlay anchors the thumbnail before exclusion; otherwise Qt chooses
    // the initial native position when the first HWND is created.
    thumbnail.move(80, 80);
    if (visible)
        thumbnail.show();
    QApplication::processEvents();
    const QRect geometry = thumbnail.geometry();
    require(snow_shot::platform::setWindowExcludedFromCapture(&thumbnail, true),
            "thumbnail must support capture exclusion before its first frame is shown");
    // Also exercise the rendering upgrade on hosts whose native affinity already works.
    if (!composition::usesCaptureExclusionComposition(&thumbnail)) {
        require(composition::applyCaptureExclusionCompositionFallback(&thumbnail),
                "registered thumbnail must accept the composition upgrade");
    }
    require(snow_shot::platform::setWindowExcludedFromCapture(&thumbnail, true),
            "composited thumbnail must accept capture exclusion");
    const auto verify = [&] {
        DWORD affinity = WDA_NONE;
        require(GetWindowDisplayAffinity(reinterpret_cast<HWND>(thumbnail.winId()), &affinity) &&
                    affinity == WDA_EXCLUDEFROMCAPTURE,
                "thumbnail native surface must remain excluded from capture");
        const auto children = thumbnail.findChildren<QRhiWidget*>(
            QStringLiteral("snowCaptureExclusionComposition"), Qt::FindDirectChildrenOnly);
        require(children.size() == 1 && children.front()->isHidden(),
                "thumbnail must retain exactly one hidden composition helper");
        if (thumbnail.geometry() != geometry) {
            const QRect actual = thumbnail.geometry();
            std::cerr << "thumbnail geometry expected=" << geometry.x() << ',' << geometry.y()
                      << ',' << geometry.width() << ',' << geometry.height()
                      << " actual=" << actual.x() << ',' << actual.y() << ',' << actual.width()
                      << ',' << actual.height() << " visible=" << visible << '\n';
        }
        require(thumbnail.isVisible() == visible,
                "capture exclusion must preserve thumbnail visibility");
        require(thumbnail.geometry() == geometry,
                "capture exclusion must preserve thumbnail geometry");
        require(thumbnail.windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus),
                "capture exclusion must preserve thumbnail focus policy");
    };
    verify();
    thumbnail.releaseNativeSurface();
    require(composition::usesCaptureExclusionComposition(&thumbnail),
            "native release must preserve the thumbnail composition helper");
    require(snow_shot::platform::setWindowExcludedFromCapture(&thumbnail, true),
            "recreated thumbnail surface must accept capture exclusion");
    if (visible)
        thumbnail.show();
    QApplication::processEvents();
    verify();
    require(snow_shot::platform::setWindowExcludedFromCapture(&thumbnail, false),
            "thumbnail capture sharing must be restorable");
    DWORD affinity = WDA_EXCLUDEFROMCAPTURE;
    require(GetWindowDisplayAffinity(reinterpret_cast<HWND>(thumbnail.winId()), &affinity) &&
                affinity == WDA_NONE,
            "thumbnail cleanup must restore native capture sharing");
}
#endif
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
#ifdef Q_OS_WIN
    thumbnailCaptureCompositionRegistration();
    if (application.arguments().contains(QStringLiteral("--capture-composition-only"))) {
        for (const auto mode : {ScreenshotScrollingRecognitionMode::Vertical,
                                ScreenshotScrollingRecognitionMode::Horizontal}) {
            for (const bool visible : {false, true})
                thumbnailNativeCaptureComposition(mode, visible);
        }
        std::cout << "scrolling thumbnail capture composition tests passed\n";
        return 0;
    }
#endif
    for (const auto mode : {ScreenshotScrollingRecognitionMode::Vertical,
                            ScreenshotScrollingRecognitionMode::Horizontal}) {
        hoverGeometryAndNavigation(mode);
        viewportHighlightFollowsCapture(mode);
        wheelReachesEndAfterFractionalFollow(mode);
        fineWheelMovementAccumulates(mode);
        exactFitKeepsScrollbarOutOfHoverArea(mode);
        cropDistanceUsesPhysicalPixels(mode);
        growthKeepsDraggedBoundaryOnSameContent(mode, false);
        growthKeepsDraggedBoundaryOnSameContent(mode, true);
        constrainedViewportPreservesAspectAndSourceBounds(mode);
        tilePaintingPreservesOffsetsAfterEdgePatches(mode);
        terminalTrimHandleReachesRasterEdge(mode);
        cropPreviewTracksBothHandlesAndThumbnailScrolling(mode);
    }
    lifecycleAndTrimPriority();
    preciseCropIgnoresPreviewNavigationAndCancelsOnReplacement();
    cropPreviewUsesClampedTrimAndFullCaptureSize();
    blueHoverFillKeepsTrimHandlesVisible();
    std::cout << "scrolling hover geometry tests passed\n";
    return 0;
}
