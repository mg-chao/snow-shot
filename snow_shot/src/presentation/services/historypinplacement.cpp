#include "snow_shot/presentation/historypinplacement.h"

#include "snow_shot/platform/windows/monitorgeometry.h"

#include <QGuiApplication>
#include <QScreen>

#include <limits>

namespace snow_shot::presentation {
namespace {
ScreenshotResultStyle historyStyle(const snow_shot::storage::PersistedSelection& selection) {
    ScreenshotResultStyle style{
        selection.cornerRadius, selection.shadowWidth, selection.shadowColor, {}, 1.0};
    style.borderType = selection.borderType;
    style.borderWidth = selection.borderWidth;
    style.borderColor = selection.borderColor;
    style.backgroundOpacityPercent = selection.backgroundOpacityPercent;
    style.backgroundBlurPercent = selection.backgroundBlurPercent;
    style.shadowOffset = selection.shadowOffset;
    style.borderOffset = selection.borderOffset;
    if (selection.region)
        style.region = selection.region->translated(-selection.rectangle.topLeft());
    return ScreenshotResultCompositor::normalizedStyle(style);
}

bool selectionMeetsDesktop(const ScreenshotDisplaySession& displays, const QRect& selection,
                           bool canvasUsesPoints) {
    const ScreenshotHalfOpenRect target = ScreenshotHalfOpenRect::fromRect(selection);
    bool meets = false;
    bool compatible = true;
    displays.forEachActiveDisplay([&](qsizetype, const CapturedDisplayModel& display) {
        compatible = compatible && display.canvasUsesPoints == canvasUsesPoints;
        meets = meets || target.intersects(ScreenshotHalfOpenRect::fromRect(display.canvasRect));
    });
    return compatible && meets;
}

#if defined(Q_OS_WIN)
// Pre-capture geometry keeps Qt's logical origin for the overlay. Capture canvas coordinates
// are the physical monitor rectangle, so a missing monitor cannot fall back to that Qt rect
// without moving the pin.
bool applyNativeMonitorRect(CapturedDisplayModel& display, const QScreen& screen,
                            const HistoryPinNativeMonitorRect& nativeMonitorRect) {
    const QRect monitor = nativeMonitorRect(screen);
    if (monitor.isEmpty()) {
        return false;
    }
    display.physicalRect = monitor;
    return true;
}
#endif
} // namespace

std::optional<snow_shot::ImageFrame>
historySelectionBorderAppearance(const snow_shot::storage::CaptureHistoryRecord& record) {
    if (record.contentKind == snow_shot::storage::CaptureHistoryContentKind::Image ||
        !record.result || record.result->imageSize.isEmpty()) {
        return {};
    }
    const auto style = historyStyle(record.selection);
    if (!record.selection.rectangle.size().isEmpty() && record.scrolling != true) {
        const auto& layout = record.result->layout;
        const auto pixels = screenshotSelectionRenderedPixelSize(record.selection.rectangle.size(),
                                                                 layout.renderScale);
        if (pixels.isEmpty())
            return {};
        const auto raster = ScreenshotSelectionRasterPlan::make(pixels, layout.renderScale, style,
                                                                layout.compaction);
        const auto frame = raster.frame();
        if (frame.sourceSize.isEmpty())
            return {};
        return frame;
    }
    // Scrolling changes the content height, but retains the selection width.
    const auto insets = screenshotSelectionEffectInsets(style.effectWidth(), style.effectOffset());
    const qreal scale =
        record.selection.rectangle.width() > 0
            ? qreal(record.result->imageSize.width()) /
                  (qreal(record.selection.rectangle.width()) + insets.left() + insets.right())
            : 1.0;
    const QRectF content = QRectF(QPointF(), QSizeF(record.result->imageSize))
                               .marginsRemoved(QMarginsF(insets) * scale);
    if (!content.isValid()) {
        return {};
    }
    return snow_shot::ImageFrame{
        record.result->imageSize,
        content,
        style.cornerRadius * scale,
        style.borderType == ScreenshotSelectionBorderType::Shadow && style.shadowWidth > 0,
        {},
        style.borderType == ScreenshotSelectionBorderType::Border && style.borderWidth > 0};
}

bool historyRecordSupportsSelectionPin(const snow_shot::storage::CaptureHistoryRecord& record) {
    // Legacy canvas coordinates alone cannot recover an absolute desktop position.
    return record.contentKind != snow_shot::storage::CaptureHistoryContentKind::Image &&
           record.result.has_value() && record.scrolling == false && record.desktopGeometry &&
           record.selection.rectangle.width() >= 1 && record.selection.rectangle.height() >= 1;
}

ScreenshotPinnedSelectionRequest
historySelectionPinPlacement(const snow_shot::storage::CaptureHistoryRecord& record,
                             const ScreenshotDisplaySession& displays,
                             const ScreenshotGeometryMapper& geometry) {
    if (!historyRecordSupportsSelectionPin(record)) {
        return {};
    }
    const auto& desktop = *record.desktopGeometry;
    const QRect saved = record.selection.rectangle;
    // Translate via desktop coordinates, using wide arithmetic for untrusted persisted data.
    const qint64 x = qint64(saved.x()) + desktop.canvasOrigin.x() - geometry.canvasOrigin().x();
    const qint64 y = qint64(saved.y()) + desktop.canvasOrigin.y() - geometry.canvasOrigin().y();
    if (x < std::numeric_limits<int>::min() || y < std::numeric_limits<int>::min() ||
        x > qint64(std::numeric_limits<int>::max()) - saved.width() ||
        y > qint64(std::numeric_limits<int>::max()) - saved.height()) {
        return {};
    }
    const QRect selection(QPoint(static_cast<int>(x), static_cast<int>(y)), saved.size());
    if (!selectionMeetsDesktop(displays, selection, desktop.canvasUsesPoints)) {
        return {};
    }
    const auto style = historyStyle(record.selection);
    auto request = screenshotSelectionPinRequest(displays, geometry, selection, style,
                                                 record.result->layout.compaction);
    request.rasterFrame = historySelectionBorderAppearance(record);
    return request;
}

ScreenshotPinnedSelectionRequest
historySelectionPinPlacement(const snow_shot::storage::CaptureHistoryRecord& record) {
    if (!historyRecordSupportsSelectionPin(record)) {
        return {};
    }
    auto displays = currentCaptureDisplaySession();
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    return historySelectionPinPlacement(record, displays, geometry);
}

ScreenshotDisplaySession
historyPinDisplaySession(const QList<QScreen*>& screens,
                         const HistoryPinNativeMonitorRect& nativeMonitorRect) {
    ScreenshotDisplaySession session;
    session.reserve(screens.size());
    for (QScreen* screen : screens) {
        if (screen == nullptr) {
            continue;
        }
        CapturedDisplayModel display = ScreenshotGeometryMapper::preCaptureDisplayModel(*screen);
#if defined(Q_OS_WIN)
        if (!applyNativeMonitorRect(display, *screen, nativeMonitorRect)) {
            return {};
        }
#else
        static_cast<void>(nativeMonitorRect);
#endif
        session.appendDisplay(std::move(display));
    }
    return session;
}

ScreenshotDisplaySession currentCaptureDisplaySession() {
    return historyPinDisplaySession(QGuiApplication::screens(), [](const QScreen& screen) {
        return snow_shot::platform::windows::nativeMonitorRect(screen);
    });
}
} // namespace snow_shot::presentation
