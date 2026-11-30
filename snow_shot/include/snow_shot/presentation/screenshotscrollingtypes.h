#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGTYPES_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGTYPES_H

#include <QRect>

#include <array>
#include <optional>

inline constexpr int kScreenshotScrollingAutoScrollIntervalDefault = 200;
inline constexpr int kScreenshotScrollingAutoScrollIntervalMinimum = 128;
inline constexpr int kScreenshotScrollingAutoScrollIntervalMaximum = 1000;

enum class ScreenshotScrollingRecognitionMode {
    Vertical,
    Horizontal,
};

enum class ScreenshotScrollingStitchChange {
    Initial,
    AppendedDown,
    PrependedUp,
    AppendedRight,
    PrependedLeft,
    Replaced,
};

struct ScreenshotScrollingTrimRange {
    int top = 0;
    int bottom = 0;

    [[nodiscard]] bool isValid() const {
        return bottom > top;
    }
};

struct ScreenshotScrollingCropGuides {
    Qt::Orientation orientation = Qt::Horizontal;
    // Positions are normalized along the preview axis, with 0 and 1 at its edges.
    std::array<std::optional<qreal>, 2> positions{};

    bool operator==(const ScreenshotScrollingCropGuides&) const = default;

    [[nodiscard]] static ScreenshotScrollingCropGuides
    forPreview(ScreenshotScrollingRecognitionMode mode, const QRect& viewport,
               const QSize& sourceSize, const ScreenshotScrollingTrimRange& trim, bool dragging) {
        const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
        ScreenshotScrollingCropGuides guides{horizontal ? Qt::Vertical : Qt::Horizontal};
        if (dragging) {
            guides.positions[0] = 0.5;
            return guides;
        }
        if (viewport.isEmpty() || !trim.isValid()) {
            return guides;
        }

        const int start = horizontal ? viewport.x() : viewport.y();
        const int extent = horizontal ? viewport.width() : viewport.height();
        const int sourceExtent = horizontal ? sourceSize.width() : sourceSize.height();
        const auto positionForBoundary = [&](int boundary) -> std::optional<qreal> {
            if (boundary <= 0 || boundary >= sourceExtent || boundary < start ||
                boundary > start + extent) {
                return std::nullopt;
            }
            return qreal(boundary - start) / extent;
        };
        guides.positions = {positionForBoundary(trim.top), positionForBoundary(trim.bottom)};
        return guides;
    }
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGTYPES_H
