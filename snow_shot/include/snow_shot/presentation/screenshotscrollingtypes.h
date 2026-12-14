#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGTYPES_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGTYPES_H

#include <QRect>
#include <QSize>

#include <algorithm>
#include <array>
#include <optional>

inline constexpr int kScreenshotScrollingAutoScrollIntervalDefault = 200;
inline constexpr int kScreenshotScrollingAutoScrollIntervalMinimum = 128;
inline constexpr int kScreenshotScrollingAutoScrollIntervalMaximum = 1000;
inline constexpr qint64 kScreenshotScrollingMaximumInteractivePixels = 8LL * 3840 * 2160;

[[nodiscard]] constexpr bool isScrollingScreenshotFileOnly(QSize size) {
    return !size.isEmpty() &&
           qint64(size.width()) * size.height() > kScreenshotScrollingMaximumInteractivePixels;
}

// One canvas rectangle for a scrolling tool session, including gaps between streams
// during a border resize. An empty viewport leaves the editor in control.
class ScreenshotScrollingViewport final {
  public:
    [[nodiscard]] QRect bounds() const {
        return m_bounds;
    }
    [[nodiscard]] bool present() const {
        return !m_bounds.isEmpty();
    }
    [[nodiscard]] quint64 revision() const {
        return m_revision;
    }

    void setBounds(QRect bounds) {
        if (m_bounds != bounds) {
            m_bounds = bounds;
            ++m_revision;
        }
    }

  private:
    QRect m_bounds;
    quint64 m_revision = 0;
};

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

enum class ScreenshotScrollingTrimEdge {
    Head,
    Tail,
};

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
                const QSize& size, ScreenshotScrollingStitchChange change, int addedRows) const {
        if (size.isEmpty()) {
            return {};
        }
        const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
        const int extent = horizontal ? size.width() : size.height();
        const bool sameCrossExtent = horizontal ? previousSize.height() == size.height()
                                                : previousSize.width() == size.width();
        if (isValid() && !previousSize.isEmpty() && sameCrossExtent) {
            switch (change) {
            case ScreenshotScrollingStitchChange::AppendedDown:
            case ScreenshotScrollingStitchChange::AppendedRight:
                return {std::min(top, extent - 1), extent};
            case ScreenshotScrollingStitchChange::PrependedUp:
            case ScreenshotScrollingStitchChange::PrependedLeft:
                return {0, static_cast<int>(
                               std::min(qint64(extent), qint64(bottom) + std::max(0, addedRows)))};
            case ScreenshotScrollingStitchChange::Initial:
            case ScreenshotScrollingStitchChange::Replaced:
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
