#ifndef SNOW_SHOT_PRESENTATION_PREVIEWRENDERER_H
#define SNOW_SHOT_PRESENTATION_PREVIEWRENDERER_H

#include "snow_shot/presentation/screenshotoriginalimagepreviewwindow.h"

#include <QFont>
#include <functional>
#include <optional>

namespace snow_shot::presentation {

// Only inputs that affect pixel values belong in the cache key. A physical
// desktop move can require a new DPR tag without changing any image bytes.
struct PreviewRenderPlan final {
    struct Image {
        QRectF sourcePixels;
        bool linear = false;
        bool operator==(const Image&) const = default;
    };
    struct Formula {
        FormulaPreviewContent content;
        qreal statusDpr = 0;
        std::optional<QFont> statusFont;
        bool operator==(const Formula&) const = default;
    };

    qint64 sourceKey = 0;
    QSize pixelSize;
    QRectF destinationPixels;
    std::variant<Image, Formula> layer{Image{}};
    bool operator==(const PreviewRenderPlan&) const = default;
};

[[nodiscard]] bool previewFitsRaster(const QSize& extent, qreal pixelsPerUnit);

// The full target retains the user's zoom and anchor. The client can be a
// desktop-clipped portion of that target for very large images.
[[nodiscard]] std::optional<PreviewRenderPlan>
previewRenderPlan(const ScreenshotOriginalImagePreviewState& state, const QRect& target,
                  const QRect& client, qreal scale, qreal dpr, bool physical, const QFont& font);

class PreviewOverlay final {
  public:
    void compose(const QImage& base, const QRect& logicalBounds,
                 const std::function<void(QPainter&)>& paint);
    void exchangePixels(uchar* pixels, qsizetype stride);
    [[nodiscard]] bool empty() const {
        return m_patch.isNull();
    }
    [[nodiscard]] qsizetype sizeInBytes() const {
        return m_patch.sizeInBytes();
    }

  private:
    QImage m_patch;
    QPoint m_origin;
};

// Copies share the cached pixels. Preparing a replacement never writes into
// the committed frame, even when a native placement subsequently fails.
class PreviewFrame final {
  public:
    [[nodiscard]] bool prepare(const PreviewRenderPlan& plan, const QImage& source, qreal dpr);
    [[nodiscard]] const QImage& image() const {
        return m_image;
    }
    void setOverlay(const QRect& logicalBounds, const std::function<void(QPainter&)>& paint);
    [[nodiscard]] bool publish(QWidget& window, const QRect& target, bool force);

  private:
    [[nodiscard]] bool allocate(const QSize& pixels);
    void setOutputScale(qreal dpr);

    PreviewRenderPlan m_plan;
    QImage m_image;
#ifdef Q_OS_WIN
    struct Bitmap;
    std::shared_ptr<Bitmap> m_bitmap;
    PreviewOverlay m_overlay;
    bool m_pending = false;
#endif
};

} // namespace snow_shot::presentation

#endif
