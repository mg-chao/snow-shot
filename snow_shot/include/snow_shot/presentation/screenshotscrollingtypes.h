#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGTYPES_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGTYPES_H

#include <QImage>
#include <QRect>
#include <QSize>

#include <algorithm>
#include <array>
#include <functional>
#include <optional>

inline constexpr int kScreenshotScrollingAutoScrollIntervalDefault = 200;
inline constexpr int kScreenshotScrollingAutoScrollIntervalMinimum = 128;
inline constexpr int kScreenshotScrollingAutoScrollIntervalMaximum = 1000;
inline constexpr qint64 kScreenshotScrollingMaximumInteractivePixels = 8LL * 3840 * 2160;

[[nodiscard]] constexpr bool isScrollingScreenshotFileOnly(QSize size) {
    return !size.isEmpty() &&
           qint64(size.width()) * size.height() > kScreenshotScrollingMaximumInteractivePixels;
}

// The ordinary selection and a usable scrolling result both support interactive actions.
enum class ScreenshotImageAvailability { Interactive, Preparing, FileOnly };

enum class ScreenshotScrollingRecognitionMode {
    Vertical,
    Horizontal,
};

enum class ScreenshotScrollingStitchChange { Replace, Append, Prepend };

struct ScreenshotScrollingPreviewPatch {
    QImage image;
    ScreenshotScrollingStitchChange change = ScreenshotScrollingStitchChange::Replace;
    // Number of existing preview pixels to discard at the patched edge.
    int replacedExtent = 0;
};

struct ScreenshotScrollingPreviewUpdate {
    QSize sourceSize;
    // Absolute position in source pixels along the stitching axis.
    int viewportStart = 0;
    // Moving inside the canvas changes the viewport without rewriting any tiles.
    std::optional<ScreenshotScrollingPreviewPatch> patch = std::nullopt;

    [[nodiscard]] int prependedExtent(ScreenshotScrollingRecognitionMode mode,
                                      const QSize& previousSize) const {
        if (!patch || patch->change != ScreenshotScrollingStitchChange::Prepend ||
            previousSize.isEmpty()) {
            return 0;
        }
        return mode == ScreenshotScrollingRecognitionMode::Horizontal
                   ? sourceSize.width() - previousSize.width()
                   : sourceSize.height() - previousSize.height();
    }
};

enum class ScreenshotScrollingTrimEdge {
    Head,
    Tail,
};

// Map consecutive global pointer samples to signed physical pixel travel.
// An empty mapper selects absolute preview dragging.
using ScreenshotScrollingCropMapper =
    std::function<QPointF(const QPointF& from, const QPointF& to)>;

struct ScreenshotScrollingTrimRange {
    int top = 0;
    int bottom = 0;

    bool operator==(const ScreenshotScrollingTrimRange&) const = default;

    [[nodiscard]] bool isValid() const {
        return top >= 0 && bottom > top;
    }

    [[nodiscard]] ScreenshotScrollingTrimRange withBoundary(ScreenshotScrollingTrimEdge edge,
                                                            int position, int extent) const {
        if (!isValid() || bottom > extent) {
            return *this;
        }
        if (edge == ScreenshotScrollingTrimEdge::Head) {
            return {std::clamp(position, 0, bottom - 1), bottom};
        }
        return {top, std::clamp(position, top + 1, extent)};
    }

    [[nodiscard]] ScreenshotScrollingTrimRange
    afterStitch(ScreenshotScrollingRecognitionMode mode, const QSize& previousSize,
                const ScreenshotScrollingPreviewUpdate& update,
                std::optional<int> draggedBoundary) const {
        if (!update.patch)
            return *this;
        const QSize size = update.sourceSize;
        if (size.isEmpty())
            return {};
        const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
        const int extent = horizontal ? size.width() : size.height();
        const bool sameCrossExtent = horizontal ? previousSize.height() == size.height()
                                                : previousSize.width() == size.width();
        const int previousExtent = horizontal ? previousSize.width() : previousSize.height();
        if (isValid() && sameCrossExtent && bottom <= previousExtent && previousExtent <= extent) {
            // Normally growth opens the new edge. A drag already in progress
            // keeps its boundary attached to the same source content.
            switch (update.patch->change) {
            case ScreenshotScrollingStitchChange::Append:
                return draggedBoundary == bottom ? *this
                                                 : ScreenshotScrollingTrimRange{top, extent};
            case ScreenshotScrollingStitchChange::Prepend: {
                const int inserted = update.prependedExtent(mode, previousSize);
                return {draggedBoundary == top ? top + inserted : 0, bottom + inserted};
            }
            case ScreenshotScrollingStitchChange::Replace:
                break;
            }
        }
        return {0, extent};
    }
};

struct ScreenshotScrollingCropGuides {
    Qt::Orientation orientation = Qt::Horizontal;
    // Positions are normalized along the preview axis, with 0 and 1 at its edges.
    std::array<std::optional<qreal>, 2> positions{};

    bool operator==(const ScreenshotScrollingCropGuides&) const = default;

    [[nodiscard]] static ScreenshotScrollingCropGuides
    forPreview(ScreenshotScrollingRecognitionMode mode, const QRect& viewport,
               const QSize& sourceSize, const ScreenshotScrollingTrimRange& trim,
               std::optional<int> draggedBoundary = std::nullopt) {
        const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
        ScreenshotScrollingCropGuides guides{horizontal ? Qt::Vertical : Qt::Horizontal};
        if (viewport.isEmpty() || !trim.isValid()) {
            return guides;
        }

        const int start = horizontal ? viewport.x() : viewport.y();
        const int extent = horizontal ? viewport.width() : viewport.height();
        const int sourceExtent = horizontal ? sourceSize.width() : sourceSize.height();
        const auto positionForBoundary = [&](int boundary) -> std::optional<qreal> {
            if (boundary < start || boundary > start + extent ||
                (!draggedBoundary && (boundary <= 0 || boundary >= sourceExtent))) {
                return std::nullopt;
            }
            return qreal(boundary - start) / extent;
        };
        if (draggedBoundary) {
            guides.positions[0] = positionForBoundary(*draggedBoundary);
        } else {
            guides.positions = {positionForBoundary(trim.top), positionForBoundary(trim.bottom)};
        }
        return guides;
    }
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGTYPES_H
