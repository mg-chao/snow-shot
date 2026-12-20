#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTORIGINALIMAGEPREVIEWWINDOW_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTORIGINALIMAGEPREVIEWWINDOW_H

#include <QImage>
#include <QColor>
#include <QPointer>
#include <QRectF>
#include <QWidget>

#include "snow_shot/presentation/pinnedsurface.h"
#include "snow_shot/presentation/screenshotwheelinput.h"

#include <memory>
#include <optional>
#include <variant>

namespace snow_shot::presentation {
class PreviewFrame;
}

class ScreenshotOriginalImagePreviewWindowTestAccess;
class CanvasStatusReadout;

// Anchor coordinates are native Windows pixels, desktop points on other backends.
// They describe the comparison area, never the sampling resolution.
struct RecognitionCompanionAnchor {
    QRect resultRect;
    QPointer<QWidget> transientOwner;
    bool pinned = false;
    bool staysOnTop = true;
    QPointer<QWidget> aboveSibling;
    QString mouseWheelZoomMode = QStringLiteral("mouse_position");
    bool preferLeft = false;
};

struct OriginalImageContent final {
    QRect sourcePixels;
    Qt::TransformationMode upscaling = Qt::SmoothTransformation;
    bool operator==(const OriginalImageContent&) const = default;
};

struct FormulaPreviewContent final {
    bool dimmed = false;
    QColor background;
    QColor statusColor;
    QString status;
    bool operator==(const FormulaPreviewContent&) const = default;
};

struct ScreenshotOriginalImagePreviewState final : RecognitionCompanionAnchor {
    QImage image;
    // Explicit projection for laid-out content. A source slice instead fills the
    // preview, independently of image DPR metadata.
    QRectF imageRectInViewport;
    std::variant<OriginalImageContent, FormulaPreviewContent> content;

    [[nodiscard]] const FormulaPreviewContent* formula() const {
        return std::get_if<FormulaPreviewContent>(&content);
    }
    [[nodiscard]] QRect sourcePixels() const {
        const auto* source = std::get_if<OriginalImageContent>(&content);
        return source ? source->sourcePixels : QRect{};
    }
    [[nodiscard]] bool isValid() const;
    [[nodiscard]] bool setSourceRegion(const QRectF& imageCanvas, const QRectF& visibleCanvas,
                                       Qt::TransformationMode upscaling);
};

class ScreenshotOriginalImagePreviewWindow final : public QWidget {
    Q_OBJECT

  public:
    struct Placement final {
        QRect geometry;
        qreal scale = 1.0;
    };

    explicit ScreenshotOriginalImagePreviewWindow(QWidget* parent = nullptr);
    ~ScreenshotOriginalImagePreviewWindow() override;

    [[nodiscard]] bool present(const ScreenshotOriginalImagePreviewState& state);
    void clear();
    // A suspended comparison retains only the window shell. Rebuild the frame on present().
    void suspend();
    void refreshStacking();
    struct Output {
        qreal dpr;
        qreal scale;
    };
    [[nodiscard]] Output formulaOutput(const RecognitionCompanionAnchor& anchor) const;
    [[nodiscard]] qreal scaleFactor() const {
        return m_scalePercent / 100.0;
    }

    [[nodiscard]] static Placement placement(const QRect& resultRect, const QRect& workArea,
                                             int gap, bool preferLeft = false,
                                             QSize desiredSize = {});
    [[nodiscard]] static QRect nativeClientRect(QWidget* widget);
    [[nodiscard]] static bool usesPhysicalGeometry();

  signals:
    // Presentation can briefly unmap the window while applying native flags.
    void hidden();
    void outputChanged();

  protected:
    void hideEvent(QHideEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

  private:
    friend class ScreenshotOriginalImagePreviewWindowTestAccess;
    struct PlacementInputs {
        QRect result;
        QRect workArea;
        QPointer<QScreen> screen;
        QSize baseline;
        int gap = 0;
        bool preferLeft = false;

        bool operator==(const PlacementInputs&) const = default;
        [[nodiscard]] Placement automatic() const;
    };
    [[nodiscard]] static PlacementInputs placementInputs(const RecognitionCompanionAnchor& anchor,
                                                         const QRect& source = {});
    [[nodiscard]] const QImage& raster() const;
    void scheduleRefresh();
    [[nodiscard]] bool presentFrame(const ScreenshotOriginalImagePreviewState& state,
                                    const QRect& target, qreal percent);
    [[nodiscard]] bool applyGeometry(const QRect& target, QScreen* screen);
    void reconcileNativeGeometry();
    [[nodiscard]] bool beginDrag(const QPointF& cursor);
    void moveDrag(const QPointF& cursor);
    void endDrag();
    [[nodiscard]] bool applyWheelScaleSteps(int steps, const QPointF& cursor);
    void hideScaleReadout();
    void updateScaleReadout();
    [[nodiscard]] QRectF scaleReadoutAnchor() const;

    snow_shot::presentation::PinnedSurface m_surface;
    ScreenshotOriginalImagePreviewState m_state;
    PlacementInputs m_placement;
    // The zoomed image may extend beyond the desktop-clipped native client.
    QRect m_targetGeometry;
    qreal m_scalePercent = 100.0;
    snow_shot::presentation::WheelStepAccumulator m_wheelSteps;
    CanvasStatusReadout* m_scaleLabel = nullptr;
    std::unique_ptr<snow_shot::presentation::PreviewFrame> m_frame;
    quint64 m_rasterGeneration = 0;
    bool m_refreshPending = false;
    bool m_presenting = false;
    bool m_applyingGeometry = false;
    bool m_readoutDirty = false;
    bool m_adjustingPaintSurface = false;
    bool m_forwardingWindowEvent = false;
    bool m_siblingStackedAbove = false;
    std::optional<QPoint> m_dragOffset;
    bool m_autoPlacementPending = false;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTORIGINALIMAGEPREVIEWWINDOW_H
