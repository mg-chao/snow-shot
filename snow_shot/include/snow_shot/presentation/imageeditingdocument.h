// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_shot/presentation/imageeditingerror.h"
#include "snow_shot/presentation/imageeditingtransform.h"
#include "snow_shot/presentation/imagecropedges.h"
#include "snow_shot/presentation/screenshotrecognitionresults.h"
#include "snow_shot/presentation/screenshotimagesource.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/screenshotpinnedtextpreparation.h"
#include "snow_shot/presentation/screenshotpinnedrenderpreparation.h"
#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/storage/pinnedwindowtypes.h"
#include <QObject>
#include <QFuture>
#include <QHash>
#include <QMap>
#include <optional>
#include <variant>

namespace snow_shot::presentation {

class PinnedWindowGroupManager;
struct ImageEditingRenderPlan;

struct ImageEditingSource {
    QImage image;
    ScreenshotImageSource layeredImage;
    QSize pixelSize;
    QRectF canvasRect;
    QByteArray canvasSession;
    QFont canvasFont;
    QByteArray canvasHistory;
    SnowCanvasSmartEraseSnapshot smartErase;
    QList<SnowCanvasBaseImageSource> samplingSources;
    ScreenshotRecognitionResults recognition;
    QString originalFileName;
    ImageEditingError error;
    bool flattened = false;
    // Exact axes are already applied to image and canvasSession. Preserve
    // their provenance for editing and apply only the residual tilt on output.
    ImageEditingTransform transform;
    // Geometry of effects already present in image, independent of pending composition.
    std::optional<snow_shot::ImageFrame> borderAppearance;
    // A pending pin appearance is composed before importing into a rectangular document.
    std::optional<ScreenshotResultStyle> resultStyle;
    // Baked into the base raster before applying a pin appearance or publishing the document.
    ScreenshotTextAnnotationRenderSnapshot textAnnotations;

    QSizeF unitsPerPixel() const {
        if (image.isNull() || canvasRect.isEmpty())
            return {1, 1};
        return {canvasRect.width() / image.width(), canvasRect.height() / image.height()};
    }
};

ImageEditingSource readImageEditingHistory(storage::CaptureHistoryRepository& repository,
                                           const storage::CaptureHistoryRecord& record);
ImageEditingSource readImageEditingPinned(storage::PinnedWindowRecord record,
                                          const ScreenshotPinnedTextPreparation& preparation);
ImageEditingSource readImageEditingPinned(storage::PinnedWindowRecord record,
                                          const ScreenshotPinnedRenderPreparation& preparation);

struct ImageEditingRecordSource {
    ScreenshotExportSource source;
    QString originalFileName;
    ImageEditingError error;
};

using ImageEditingRecordReady = std::function<void(ImageEditingRecordSource)>;

// Resolve on the GUI thread. Delivery is asynchronous and tied to the receiver's lifetime.
// The handle cancels a pending repository read, if one was scheduled.
[[nodiscard]] ScreenshotExportJobHandle
requestImageEditingRecord(QObject& receiver, storage::CaptureHistoryRecord record,
                          ImageEditingRecordReady ready);
[[nodiscard]] ScreenshotExportJobHandle requestImageEditingRecord(QObject& receiver,
                                                                  PinnedWindowGroupManager* pins,
                                                                  const QString& id,
                                                                  ImageEditingRecordReady ready);

// Restrict the base raster, baking pending text marks before a pin appearance.
// Retain the drawing document and its canvas origin.
void restrictImageEditingSource(ImageEditingSource& source, const QRectF& visible);

[[nodiscard]] QImage renderImageEditingBaseImage(const ScreenshotImageSource& source,
                                                 const QRectF& canvasRect, const QSize& pixelSize);
[[nodiscard]] ScreenshotExportSource imageEditingCompositeSource(const ImageEditingSource& source);
[[nodiscard]] ScreenshotExportSource imageEditingExportSource(const ImageEditingSource& source);
[[nodiscard]] ImageEditingSource completeImageEditingComposite(ImageEditingSource source,
                                                               ScreenshotExportImageResult result);

class ImageEditingDocument final : public QObject {
    Q_OBJECT
  public:
    using CropAxis = ImageStripAxis;
    using Transform = ImageEditingTransform::Operation;
    struct BaseImageChange {
        QTransform canvasTransform;
        std::optional<QPointF> rotationCenter;
        // The output projection changes, but the working pixels and canvas bounds are unchanged.
        bool viewportOnly = false;
    };
    struct StripDelta {
        ImageStripPlan plan;
        // For a styled cut this includes the two modified margins as well as the deletion.
        QImage removed;
        QByteArray sample;
    };

  private:
    struct OrientationDelta {
        ImageEditingTransform target;
        SnowCanvasOrientation axes;
    };
    // Only the inactive side of a rasterization lives in history. Travel swaps
    // it with the active raster, so redo never has to render the drawing again.
    struct RasterSnapshot {
        QImage pixels;
        QList<SnowCanvasBaseImageSource> samplingSources;
        SnowCanvasSmartEraseSnapshot smartErase;
        QTransform toOther;
    };
    using RasterizeDelta = std::shared_ptr<const RasterSnapshot>;
    using Delta = std::variant<std::monostate, StripDelta, OrientationDelta, RasterizeDelta>;
    enum class Action { Commit, Undo, Redo };

  public:
    // A worker owns the request while preparing its pixels. Only applyEdit can publish it.
    class Edit {
      public:
        enum class Kind { Unchanged, DrawingHistory, Viewport, Reorient, Strip, Rasterize };
        Kind kind() const;
        bool needsWorker() const;
        bool changesImage() const {
            return !std::holds_alternative<std::monostate>(delta);
        }
        qint64 workingBytes() const;
        bool prepared() const {
            return !result.isNull();
        }

      private:
        friend class ImageEditingDocument;
        Action action = Action::Commit;
        quint64 state = 0;
        quint64 nextState = 0;
        quint64 revision = 0;
        quint64 generation = 0;
        qint64 sourceKey = 0;
        Delta delta;
        QPoint sample;
        SnowCanvasOrientation axes() const;
        SnowCanvasProjectionEdit drawing;
        QTransform canvasTransform;
        QList<SnowCanvasBaseImageSource> samplingSources;
        QFuture<void> previousRelease;
        std::shared_ptr<const ImageEditingRenderPlan> composition;
        QImage sourceImage;
        QImage result;
        ImageCropHistory cropHistory;
    };
    explicit ImageEditingDocument(QObject* parent = nullptr);
    // Freeze the source and its raster-space outline together. Only the owner
    // thread may restore the runtime and publish the prepared document.
    class Load {
      public:
        const ImageEditingSource& source() const {
            return m_source;
        }

      private:
        friend class ImageEditingDocument;
        ImageEditingSource m_source;
        ImageCropHistory m_cropHistory;
    };
    [[nodiscard]] static Load prepareLoad(ImageEditingSource source,
                                          const std::function<bool()>& cancelled = {});
    bool applyLoad(const Load& load);
    bool load(ImageEditingSource source);
    SnowCanvasRuntime& runtime() {
        return m_runtime;
    }
    const QImage& image() const {
        return m_image;
    }
    QRectF bounds() const;
    QRectF stripBounds(const ImageEditingStrip& strip) const;
    ImageCropHistory cropHistory() const;
    QPointF imagePixelAt(QPointF canvasPoint) const;
    QTransform pixelsToCanvas() const;
    // Working canvas coordinates to the projected raster's canvas coordinates.
    QTransform canvasToOutput() const;
    quint64 baseState() const {
        return m_runtime.hostHistoryState();
    }
    // Stable across undo, redo and equivalent sequences of turns and flips.
    QString rasterKey() const;
    bool retainsRaster(const QString& key) const;
    bool isOriginalRaster() const;
    ImageEditingTransform transform() const;
    bool hasTransform() const {
        return !transform().isIdentity();
    }
    ImageEditingProjection projection() const {
        return ImageEditingProjection::forImage(m_image.size(), m_unitsPerPixel,
                                                transform().tilt());
    }
    bool canRasterize() const {
        return !m_image.isNull() && (hasTransform() || m_runtime.hasDocumentContent());
    }
    QList<SnowCanvasBaseImageSource> baseImageSources() const;
    Edit stripRequest(ImageEditingStrip strip, QPoint sample = {}) const;
    Edit transformRequest(Transform transform) const;
    Edit angleRequest(int degrees) const;
    Edit rasterizeRequest() const;
    Edit historyTransition(bool redo) const;
    static Edit prepareEdit(Edit edit, const std::function<bool()>& cancelled = {});
    SnowCanvasImageEditResult applyEdit(Edit edit);
    bool crop(CropAxis axis, int first, int last);
    bool undo();
    bool redo();
    QByteArray checkpoint() const;
    bool dirty() const;
    void markExported(QByteArray checkpoint);
    enum class Layers { Base, All };
    ImageEditingSource snapshot(Layers layers = Layers::All) const;
    ScreenshotExportSource exportSource(ImageEditingError* error = nullptr) const;
    // Discard reproducible data without touching undo history or the saved revision.
    void releaseDerivedCaches();
#if defined(SNOW_SHOT_TEST_HOOKS)
    // Settle this document's previous edit without draining the shared worker pool.
    void waitForRasterReleaseForTesting() {
        if (m_rasterRelease.isValid())
            m_rasterRelease.waitForFinished();
    }
#endif

  signals:
    void changed();
    void baseImageChanged(const BaseImageChange& change);

  private:
    struct Raster {
        qint64 pixels = 0;
        ImageEditingTransform transform;
        bool sameBasePixels(const Raster& other) const {
            return pixels == other.pixels && transform.axes() == other.transform.axes();
        }
        QString key() const;
    };
    struct ImageEntry {
        Raster raster;
        Delta delta;
        ImageCropHistory cropHistory;
    };
    Raster raster() const;
    ImageEditingSource renderSource() const;
    Edit projectionRequest(ImageEditingTransform target) const;
    Edit editRequest(Action action, Delta delta) const;
    QRectF boundsForPixelSize(QSize size) const;
    void discardRedoBranch(quint64 state);
    void notifyBaseImageChanged(const BaseImageChange& change);
    SnowCanvasRuntime m_runtime;
    QImage m_image;
    QList<SnowCanvasBaseImageSource> m_samplingSources;
    QList<SnowCanvasBaseImageSource> m_baseSources;
    QFuture<void> m_rasterRelease;
    QString m_originalFileName;
    QPointF m_origin;
    QSizeF m_unitsPerPixel;
    Raster m_original;
    ImageCropHistory m_originalCropHistory;
    std::optional<snow_shot::ImageFrame> m_originalAppearance;
    QMap<quint64, ImageEntry> m_imageEdits;
    QHash<QString, qsizetype> m_rasterReferences;
    quint64 m_serial = 0;
    quint64 m_baseGeneration = 0;
    bool m_publishingImageEdit = false;
    QByteArray m_saved;
    struct ExportCache {
        QByteArray checkpoint;
        QByteArray smartEraseKey;
        QFont canvasFont;
        ScreenshotExportSource source;
    };
    mutable ExportCache m_exportCache;
};
} // namespace snow_shot::presentation
