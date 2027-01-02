// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/imageeditingmode.h"
#include "snow_shot/presentation/imagecroppreview.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_draw_qt/snow_canvas_custom_renderer.h"
#include <optional>

class CanvasStatusReadout;

namespace snow_shot::presentation {
class ImageEditingCanvas final : public SnowCanvasWidget, private SnowCanvasCustomRenderer {
  public:
    using Mode = ImageEditingMode;
    explicit ImageEditingCanvas(ImageEditingDocument& document, QWidget* parent = nullptr);
    ~ImageEditingCanvas() override;
    void setMode(Mode mode);
    void setCropEffect(const ImageCropEffect& effect) {
        m_cropEffect = effect;
    }
    ImageCropEffect cropEffect() const {
        return m_cropEffect;
    }
    Mode mode() const {
        return m_mode;
    }
    void fit(bool showZoomReadout = false);
    void actualSize();
    void previewAngle(std::optional<int> degrees);
    QPointF outputPixelAt(QPointF view) const;
    QTransform recognitionToView() const;
    QRectF outputBounds() const;
    void setRecognitionDisplay(QImage raster, bool showImage, bool showFiltered);
    void setRecognitionBackground(QImage image = {}, const QRectF& outputRect = {});
    [[nodiscard]] const QImage& recognitionBackground() const {
        return m_recognitionBackground;
    }
    [[nodiscard]] const QRectF& recognitionBackgroundRect() const {
        return m_recognitionBackgroundRect;
    }
    double zoom() const {
        return m_zoom;
    }
    QPointF center() const {
        return m_center;
    }
    bool stripDragActive() const {
        return m_stripDrag.has_value();
    }
#if defined(SNOW_SHOT_TEST_HOOKS)
    void cacheNextRotationFrameForTesting() {
        if (m_rotationPreview)
            m_rotationPreview->cacheNextFrame = true;
    }
    // Set after press and before the first move so benchmarks replay the same tear.
    void setStripDragSeedForTesting(quint32 seed) {
        if (m_stripDrag)
            m_stripDrag->seed = seed;
    }
#endif
    bool cancelDrag();
    void restoreModeCursor();
    bool undo() override;
    bool redo() override;
    std::function<void(ImageEditingStrip, QPoint)> stripRequested;
    std::function<bool(const QWheelEvent&)> styleWheel;
    std::function<bool(bool)> historyRequested;
    std::function<void()> viewportChanged;

  protected:
    bool event(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void enterEvent(QEnterEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

  private:
    struct RotationPreview {
        bool cacheNextFrame = false;
        QImage frame;
        QTransform pixelsToCanvas;
        quint64 revision = 0;
    };
    struct StripDrag {
        QPointF first;
        QPointF last;
        QSize imageSize;
        QPoint sample;
        ImageCropEffect effect{};
        quint32 seed = 0;
    };
    void syncImage(const ImageEditingDocument::BaseImageChange& change);
    void syncView(qreal tilt, const QTransform& transform, std::optional<QPointF> rotationCenter);
    void syncCamera(bool showZoomReadout = false);
    double actualSizeZoom() const;
    void paintRecognition(const QRegion& exposed);
    QPointF pixelAt(QPointF view) const;
    ImageEditingStripSelection dragSelection(const StripDrag& drag) const;
    ImageEditingStrip dragEdit(const StripDrag& drag) const;
    void refreshCropPreview();
    bool showsCropPreview(SnowCanvasRenderContext::Purpose purpose) const;
    bool canCacheOriginalBackground(SnowCanvasRenderContext::Purpose purpose) const override;
    std::optional<ImageEditingStrip> previewStrip() const;
    QRegion stripPreviewDamage() const;
    QRegion stripMotionDamage(const ImageEditingStripSelection& before,
                              const ImageEditingStripSelection& after) const;
    QRectF expansionLabelRect(const QRectF& view, const QString& text) const;
    std::uint64_t contentRevision() const override;
    QList<SnowCanvasBaseImageSource> baseImageSources() const override;
    std::optional<SnowCanvasFilterRenderReference> filterRenderReference() const override;
    void renderBeforeCanvas(QPainter&, const SnowCanvasRenderContext&) override;
    void renderOriginalBackground(QPainter&, const SnowCanvasRenderContext&) override;
    void renderAfterCanvas(QPainter&, const SnowCanvasRenderContext&) override;
    ImageEditingDocument& m_document;
    CanvasStatusReadout* m_zoomReadout;
    Mode m_mode = Mode::Pan;
    QPointF m_center;
    double m_zoom = 1;
    qreal m_tilt = 0;
    std::optional<RotationPreview> m_rotationPreview;
    enum class ViewMode { Initial, Fit, ActualSize, Manual };
    ViewMode m_viewMode = ViewMode::Initial;
    bool m_panning = false;
    std::optional<QPointF> m_pointerView;
    std::optional<StripDrag> m_stripDrag;
    ImageCropEffect m_cropEffect;
    ImageCropPreview m_cropPreview;
    QPointF m_last;
    QImage m_recognitionBackground;
    QRectF m_recognitionBackgroundRect;
    QImage m_recognitionRaster;
    bool m_showImage = true;
    bool m_showFiltered = false;
};
} // namespace snow_shot::presentation
