#include "snow_shot/presentation/screenshotgeometry.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void landscapeAndPortraitResultsFitBothAxes() {
    const QRect logicalScreen(100, 50, 1920, 1080);
    const QRect available(100, 50, 1920, 1040);
    const QRect nativeScreen(100, 50, 2880, 1620);

    const ScreenshotPinnedImageFit landscape =
        ScreenshotGeometryMapper::fitImageToAvailableGeometry(QSize(5000, 1000), available,
                                                              logicalScreen, nativeScreen);
    require(landscape.valid && landscape.nativeGeometry.width() <= 2832 &&
                landscape.nativeGeometry.height() <= 1512,
            "landscape result did not fit the inset work area");

    const ScreenshotPinnedImageFit portrait = ScreenshotGeometryMapper::fitImageToAvailableGeometry(
        QSize(800, 5000), available, logicalScreen, nativeScreen);
    require(portrait.valid && portrait.nativeGeometry.width() <= 2832 &&
                portrait.nativeGeometry.height() <= 1512,
            "portrait result did not fit the inset work area");
}

void fitUsesAvailableGeometryMarginAndNeverUpscales() {
    const ScreenshotPinnedImageFit small = ScreenshotGeometryMapper::fitImageToAvailableGeometry(
        QSize(320, 200), QRect(0, 0, 1280, 680), QRect(0, 0, 1280, 720), QRect(0, 0, 1600, 900));
    require(small.valid && small.nativeGeometry.size() == QSize(320, 200) &&
                small.scalePercent == 100.0,
            "small result was initially upscaled");

    const QRect insetNative = ScreenshotGeometryMapper::nativeRectForLogicalRect(
        QRect(16, 16, 1248, 648), QRect(0, 0, 1280, 720), QRect(0, 0, 1600, 900));
    require(insetNative.contains(small.nativeGeometry),
            "result is not centered inside the taskbar-safe inset");
}

void fitDoesNotDropBelowMinimumZoom() {
    const ScreenshotPinnedImageFit huge = ScreenshotGeometryMapper::fitImageToAvailableGeometry(
        QSize(10000, 10000), QRect(0, 0, 1280, 680), QRect(0, 0, 1280, 720),
        QRect(0, 0, 1600, 900));
    require(huge.valid && huge.scalePercent == 10.0 &&
                huge.initialWindowSize == QSize(10000, 10000) &&
                huge.nativeGeometry.size() == QSize(1000, 1000),
            "adaptive fit dropped below the minimum zoom");
}

void fullResolutionPlacementCentersWithoutFitting() {
    const QRect logicalScreen(100, 50, 1600, 900);
    const QRect available(100, 50, 1600, 860);
    const QRect nativeScreen(200, 100, 2400, 1350);
    const QSize imageSize(5000, 3000);
    const ScreenshotPinnedImageFit placement =
        ScreenshotGeometryMapper::centerImageAtFullResolution(imageSize, available, logicalScreen,
                                                              nativeScreen);
    const QRect availableNative =
        ScreenshotGeometryMapper::nativeRectForLogicalRect(available, logicalScreen, nativeScreen);
    const QPointF availableCenter(availableNative.left() + availableNative.width() / 2.0,
                                  availableNative.top() + availableNative.height() / 2.0);
    const QPointF placementCenter(
        placement.nativeGeometry.left() + placement.nativeGeometry.width() / 2.0,
        placement.nativeGeometry.top() + placement.nativeGeometry.height() / 2.0);

    require(placement.valid && placement.nativeGeometry.size() == imageSize &&
                placement.initialWindowSize == imageSize && placement.scalePercent == 100.0,
            "full-resolution placement should preserve the image pixel dimensions");
    require((placementCenter - availableCenter).manhattanLength() <= 1.0 &&
                !availableNative.contains(placement.nativeGeometry),
            "full-resolution placement should center in the work area while allowing overflow");
}

void cursorPanelPlacementUsesEveryAvailableQuadrant() {
    constexpr int gap = 16;
    const QRect bounds(0, 0, 800, 600);
    const QSize panelSize(160, 220);

    require(ScreenshotGeometryMapper::cursorPanelPosition(QPoint(100, 100), panelSize, bounds,
                                                          gap) == QPoint(116, 116),
            "cursor panel should prefer the bottom-right position");
    require(ScreenshotGeometryMapper::cursorPanelPosition(QPoint(700, 100), panelSize, bounds,
                                                          gap) == QPoint(524, 116),
            "cursor panel should move to bottom-left when the right side is too narrow");
    require(ScreenshotGeometryMapper::cursorPanelPosition(QPoint(100, 500), panelSize, bounds,
                                                          gap) == QPoint(116, 264),
            "cursor panel should move to top-right when the bottom side is too short");
    require(ScreenshotGeometryMapper::cursorPanelPosition(QPoint(700, 500), panelSize, bounds,
                                                          gap) == QPoint(524, 264),
            "cursor panel should move to top-left when the right and bottom sides are too small");
}

void cursorPanelPlacementRespectsOffsetMonitorBounds() {
    constexpr int gap = 14;
    const QRect bounds(-1920, -160, 1920, 1080);
    const QSize panelSize(228, 84);

    require(ScreenshotGeometryMapper::cursorPanelPosition(QPoint(-10, 900), panelSize, bounds,
                                                          gap) == QPoint(-252, 802),
            "cursor panel should flip above-left inside an offset monitor");
    const QPoint clamped = ScreenshotGeometryMapper::cursorPanelPosition(
        QPoint(-1918, -158), QSize(2400, 1200), bounds, gap);
    require(clamped == bounds.topLeft(),
            "an oversized cursor panel should clamp to an offset monitor origin");
}

void selectionToolbarPrefersTopLeftThenSidesThenBottom() {
    const QRect bounds(0, 0, 1920, 1080);
    const QSize toolbar(200, 32);
    constexpr int gap = 4;
    const auto place = [&](const QRectF& selection) {
        return ScreenshotGeometryMapper::selectionToolbarContentPosition(selection, toolbar, bounds,
                                                                         gap);
    };
    const auto inside = [&](const QPoint& position) {
        const QRect occupied(position, toolbar);
        return occupied.intersected(bounds) == occupied;
    };

    const QPoint above = place(QRectF(400, 300, 500, 200));
    require(above == QPoint(400, 264) && inside(above),
            "selection toolbar should sit above the top-left when that fits");

    const QPoint right = place(QRectF(400, 10, 500, 200));
    require(right == QPoint(904, 10) && inside(right),
            "selection toolbar should use the top of the right side when the top does not fit");

    const QPoint left = place(QRectF(1800, 10, 100, 200));
    require(
        left == QPoint(1596, 10) && inside(left),
        "selection toolbar should use the top of the left side when the right side does not fit");

    const QPoint below = place(QRectF(10, 8, 1900, 200));
    require(below == QPoint(10, 212) && inside(below),
            "selection toolbar should use the bottom-left when both sides do not fit");

    require(place(QRectF(400.6, 300.4, 100, 80)) == QPoint(401, 264),
            "selection toolbar anchors should round logical selection edges");
}

void selectionToolbarInsetsLeftAndTopOnlyInFallback() {
    const QRect bounds(-1200, -900, 1200, 900);
    const QSize toolbar(200, 32);
    constexpr int gap = 4;
    const auto place = [&](const QRect& selection) {
        return ScreenshotGeometryMapper::selectionToolbarContentPosition(QRectF(selection), toolbar,
                                                                         bounds, gap) -
               bounds.topLeft();
    };

    require(place(bounds) == QPoint(gap, gap),
            "a full-display selection must leave room for both selection edge handles");
    require(place(bounds.adjusted(2, 38, 0, 0)) == QPoint(2, 2),
            "a fitting top-left placement must keep its original anchor");
    require(place(bounds.adjusted(10, 0, 0, 0)) == QPoint(10, gap),
            "fallback must preserve sufficient left clearance while adjusting the top");
    require(place(bounds.adjusted(-8, 46, 0, 0)) == QPoint(gap, 10),
            "fallback must preserve sufficient top clearance while adjusting the left");
    require(place(bounds.adjusted(2, 0, 0, 0)) == QPoint(gap, gap),
            "fallback must move a toolbar with partial left clearance only as far as needed");
}

} // namespace

int main() {
    try {
        landscapeAndPortraitResultsFitBothAxes();
        fitUsesAvailableGeometryMarginAndNeverUpscales();
        fitDoesNotDropBelowMinimumZoom();
        fullResolutionPlacementCentersWithoutFitting();
        cursorPanelPlacementUsesEveryAvailableQuadrant();
        cursorPanelPlacementRespectsOffsetMonitorBounds();
        selectionToolbarPrefersTopLeftThenSidesThenBottom();
        selectionToolbarInsetsLeftAndTopOnlyInFallback();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
