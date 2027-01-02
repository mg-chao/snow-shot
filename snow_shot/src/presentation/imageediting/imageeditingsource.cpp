// SPDX-License-Identifier: GPL-3.0-or-later
#include "imageeditingrender_p.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/image/imageimportlimits.h"
#include "snow_shot/presentation/historypinplacement.h"
#include "snow_shot/presentation/collagedocument.h"
#include "../services/imageimportsourcereader_p.h"
#include "../pinned/screenshotpinnedexportgeometry.h"
#include "../services/screenshotpinnedrenderbytes_p.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
#include "snow_shot/presentation/screenshotimagesource.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include <QColorSpace>
#include <QPointer>
#include <QTimer>
#include <algorithm>
#include <limits>
#include <utility>

namespace snow_shot::presentation {
namespace {
ScreenshotExportImageResult loadHistoryImage(storage::CaptureHistoryRepository& repository,
                                             const storage::CaptureHistoryRecord& record) {
    ScreenshotExportImageResult result;
    result.image = repository.loadResultImagePreservingRecord(record).value_or(QImage());
    if (record.result && record.result->imageSize == result.image.size()) {
        result.appearance = screenshotRasterAppearance(result.image.size(),
                                                       historySelectionBorderAppearance(record));
    }
    return result;
}

qint64 historyDecodeWorkingBytes(const storage::CaptureHistoryRecord& record) {
    if (!record.result)
        return 0;
    const auto raster = screenshot_pinned_render::rasterBytes(record.result->imageSize);
    // The encoded input can coexist with the decoder's raster and a packed output raster.
    auto bytes = record.result->encodedBytes;
    if (!raster || bytes < 0 || !screenshot_pinned_render::addBytes(bytes, *raster) ||
        !screenshot_pinned_render::addBytes(bytes, *raster))
        return std::numeric_limits<qint64>::max();
    return bytes;
}

template <typename Read>
ScreenshotExportJobHandle requestStoredEditingRecord(QObject& receiver, Read read,
                                                     ImageEditingRecordReady ready,
                                                     qint64 workingBytes = 0) {
    auto result = std::make_shared<ImageImportSource>();
    auto job = ScreenshotExportCoordinator::shared().submit(
        &receiver, ScreenshotExportCoordinator::Priority::Foreground,
        [read = std::move(read), result](const ScreenshotExportCancellation& cancel) {
            ImageImportSource loaded;
            if (!cancel.isCancellationRequested())
                loaded = read(cancel);
            if (cancel.isCancellationRequested())
                return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Cancelled,
                                                           {});
            // An unsuccessful reservation is retried by the coordinator when the bytes are free.
            if (loaded.image.isNull() || !loaded.error.isEmpty())
                return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Source,
                                                           {});
            *result = std::move(loaded);
            return ScreenshotExportTaskResult{};
        },
        [result, ready](ScreenshotExportTaskResult task) {
            if (task.succeeded()) {
                ready({ScreenshotExportSource::fromImage(std::move(result->image), {},
                                                         std::move(result->appearance)),
                       std::move(result->originalFileName),
                       {}});
            } else {
                ready({{}, {}, ImageEditingError::LoadFailed});
            }
        },
        workingBytes);
    if (!job.isValid()) {
        QTimer::singleShot(0, &receiver, [ready = std::move(ready)] {
            ready({{}, {}, ImageEditingError::LoadFailed});
        });
    }
    return job;
}
} // namespace

QImage renderImageEditingBaseImage(const ScreenshotImageSource& source, const QRectF& canvasRect,
                                   const QSize& pixelSize) {
    if (!source.isValid())
        return {};
    QList<CanvasExportSource> sources;
    if (source.isMaterialized()) {
        sources.append({source.materializedImage, source.materializedCanvasRect, {}});
    } else {
        sources.reserve(source.layers.size());
        for (const auto& layer : source.layers) {
            const auto visible = layer.imageCanvasRect.intersected(canvasRect);
            if (visible.isEmpty())
                continue;
            // The output already clips the selection. Avoid an additional rounded clip at
            // fractional source edges unless the layer excludes pixels inside the output.
            const auto coverage = layer.destinationCanvasRect.contains(visible)
                                      ? QRectF{}
                                      : layer.destinationCanvasRect;
            sources.append({layer.image, layer.imageCanvasRect, coverage});
        }
    }
    auto image = SnowCanvasRuntime::renderImageSourcesToImage(canvasRect, pixelSize, sources);
    image.setColorSpace(QColorSpace::SRgb);
    return image;
}

void restrictImageEditingSource(ImageEditingSource& source, const QRectF& visible) {
    const QRectF full = source.canvasRect;
    if (source.image.isNull())
        source.image = renderImageEditingBaseImage(source.layeredImage, full, source.pixelSize);
    if (source.image.isNull() || full.isEmpty() || visible.isEmpty())
        return;
    const auto colorSpace = source.image.colorSpace();
    const qreal sx = source.image.width() / full.width();
    const qreal sy = source.image.height() / full.height();
    source.samplingSources.append({source.image, full});
    QRectF rasterBounds = full;
    if (source.resultStyle) {
        // Bake text marks before masking the full backdrop. Painting them after the crop
        // would restore transparent pixels outside the pin's rounded or shaped selection.
        if (!source.textAnnotations.empty()) {
            source.image =
                renderScreenshotTextAnnotations(source.image, full, source.textAnnotations);
            if (source.image.isNull()) {
                source.error = ImageEditingError::LoadFailed;
                return;
            }
            source.textAnnotations = {};
        }
        const auto style = ScreenshotResultCompositor::scaledStyle(*source.resultStyle, sx);
        const auto layout =
            ScreenshotResultCompositor::layoutForContent(source.image.size(), style);
        source.borderAppearance = screenshotSelectionBorderAppearance(source.image.size(), style);
        source.image = ScreenshotResultCompositor::compose(source.image, style);
        rasterBounds =
            QRectF(full.x() - layout.contentRect.x() / sx, full.y() - layout.contentRect.y() / sy,
                   layout.outputRect.width() / sx, layout.outputRect.height() / sy);
        source.resultStyle.reset();
    }
    source.image = SnowCanvasRuntime::renderImageSourcesToImage(
        visible,
        QSize(std::max(1, qRound(visible.width() * sx)),
              std::max(1, qRound(visible.height() * sy))),
        {{source.image, rasterBounds}});
    source.image.setColorSpace(colorSpace);
    source.borderAppearance = screenshot_pinned_export::borderForViewport(
        source.borderAppearance, {}, rasterBounds, visible, source.image.size());
    source.canvasRect = visible;
    source.pixelSize = source.image.size();
    source.layeredImage = {};
}

ImageEditingSource readImageEditingHistory(storage::CaptureHistoryRepository& repository,
                                           const storage::CaptureHistoryRecord& record) {
    return completeImageEditingComposite({}, loadHistoryImage(repository, record));
}
ImageEditingSource readImageEditingPinned(storage::PinnedWindowRecord record,
                                          const ScreenshotPinnedRenderPreparation& preparation) {
    const auto name = record.originalFileName;
    auto rendered = renderScreenshotPinnedImageRecord(std::move(record), preparation, {}, {},
                                                      ScreenshotPinnedRenderMode::SourceResolution);
    ImageEditingSource result;
    result.originalFileName = name;
    return completeImageEditingComposite(std::move(result), std::move(rendered));
}

ImageEditingSource readImageEditingPinned(storage::PinnedWindowRecord record,
                                          const ScreenshotPinnedTextPreparation& preparation) {
    ScreenshotPinnedRenderPreparation rendering;
    rendering.text = preparation;
    rendering.font = QFont();
    rendering.textColor = Qt::black;
    rendering.backgroundColor = preparation.baseColor;
    rendering.exportOptions = storage::pinnedImageExportOptions();
    return readImageEditingPinned(std::move(record), rendering);
}

ScreenshotExportJobHandle requestImageEditingRecord(QObject& receiver,
                                                    storage::CaptureHistoryRecord record,
                                                    ImageEditingRecordReady ready) {
    const auto workingBytes = historyDecodeWorkingBytes(record);
    return requestStoredEditingRecord(
        receiver,
        [record = std::move(record)](const ScreenshotExportCancellation&) {
            auto& repository = storage::ApplicationStorage::instance().captureHistory();
            auto result = loadHistoryImage(repository, record);
            ImageImportSource loaded;
            loaded.image = std::move(result.image);
            loaded.appearance = std::move(result.appearance);
            return loaded;
        },
        std::move(ready), workingBytes);
}

ScreenshotExportJobHandle requestImageEditingRecord(QObject& receiver,
                                                    PinnedWindowGroupManager* pins,
                                                    const QString& id,
                                                    ImageEditingRecordReady ready) {
    if (auto* pin = pins ? pins->liveWindow(id) : nullptr) {
        pin->requestRenderedImageSnapshot(
            [guard = QPointer(&receiver),
             ready = std::move(ready)](ScreenshotPinnedImageSnapshot snapshot) mutable {
                if (!guard)
                    return;
                QTimer::singleShot(
                    0, guard, [ready = std::move(ready), snapshot = std::move(snapshot)]() mutable {
                        ImageEditingError error(std::move(snapshot.error));
                        if (error.isEmpty() && !snapshot.source.isValid())
                            error = ImageEditingError::LoadFailed;
                        ready({std::move(snapshot.source), std::move(snapshot.originalFileName),
                               std::move(error)});
                    });
            },
            ScreenshotPinnedRenderMode::SourceResolution);
        return {};
    }

    return requestStoredEditingRecord(
        receiver,
        [id, preparation = captureScreenshotPinnedRenderPreparation()](
            const ScreenshotExportCancellation& cancel) {
            return readImageImportPinnedRecord(
                id, [&] { return cancel.isCancellationRequested(); },
                [&](qint64 bytes) { return cancel.reserveWorkingBytes(bytes); }, preparation,
                ScreenshotPinnedRenderMode::SourceResolution);
        },
        std::move(ready));
}

ScreenshotExportSource imageEditingCompositeSource(const ImageEditingSource& source) {
    if (!source.resultStyle)
        return {};
    return imageEditingExportSource(source);
}

static ScreenshotPinnedViewportExportSource imageEditingViewport(const ImageEditingSource& source) {
    auto outputStyle = source.resultStyle.value_or(ScreenshotResultStyle{});
    const qreal scale =
        source.canvasRect.width() > 0 ? source.image.width() / source.canvasRect.width() : 1.0;
    outputStyle = ScreenshotResultCompositor::scaledStyle(outputStyle, scale);
    ScreenshotPinnedViewportExportSource viewport{{source.canvasSession, source.canvasFont},
                                                  source.image,
                                                  source.canvasRect,
                                                  source.image.size(),
                                                  outputStyle,
                                                  source.smartErase};
    viewport.samplingSources = source.samplingSources;
    viewport.textAnnotations = source.textAnnotations;
    if (source.resultStyle)
        viewport.clipboardAppearance = screenshotSelectionClipboardAppearance(
            screenshotSelectionBorderAppearance(source.image.size(), outputStyle));
    else
        viewport.clipboardAppearance =
            screenshotRasterAppearance(source.image.size(), source.borderAppearance);
    return viewport;
}

ImageEditingRenderPlan ImageEditingRenderPlan::make(const ImageEditingSource& source,
                                                    ImageEditingError* error) {
    if (error)
        *error = {};
    const auto reject = [error](ImageEditingError reason) {
        if (error)
            *error = std::move(reason);
        return ImageEditingRenderPlan{};
    };
    if (!source.error.isEmpty())
        return reject(source.error);
    if (source.image.isNull())
        return reject(ImageEditingError::ExportPreparationFailed);

    ImageEditingRenderPlan plan;
    const int tilt = source.transform.tilt();
    const bool compose =
        !source.canvasSession.isEmpty() || source.resultStyle || !source.textAnnotations.empty();
    constexpr auto composedFormat = QImage::Format_ARGB32_Premultiplied;
    plan.size = source.image.size();
    if (compose) {
        auto viewport = imageEditingViewport(source);
        const auto composition = screenshotPinnedViewportRenderPlan(viewport);
        if (!composition)
            return reject(ImageEditingError::ExportPreparationFailed);
        plan.size = composition->outputSize();
        plan.outputBytes = snowCanvasImageStorageBytes(plan.size, composedFormat);
        if (plan.outputBytes <= 0 || plan.outputBytes > image::maximumImageImportBytes)
            return reject(ImageEditingError::ImageTooLarge);
        plan.workingBytes = std::max(plan.outputBytes, composition->workingBytes);
        if (tilt == 0)
            plan.appearance = std::move(viewport.clipboardAppearance);
        plan.render = [viewport = std::move(viewport)](const Cancelled& cancelled) {
            return renderScreenshotPinnedViewport(viewport, cancelled);
        };
    } else {
        plan.render = [image = source.image](const Cancelled&) { return image; };
        if (tilt == 0) {
            plan.sharesInput = true;
            plan.outputBytes = source.image.sizeInBytes();
            plan.appearance = screenshotRasterAppearance(plan.size, source.borderAppearance);
        }
    }
    if (tilt == 0)
        return plan;

    // The compositor releases its scratch before rotation. Only its output
    // coexists with the new pixels. A bare source is already owned by the caller.
    const auto projection =
        ImageEditingProjection::forImage(plan.size, source.unitsPerPixel(), tilt);
    const auto rotatedSize = projection.size;
    const auto rotation = compose
                              ? snowCanvasRotationStorage(plan.size, composedFormat, rotatedSize)
                              : snowCanvasRotationStorage(source.image, rotatedSize);
    qint64 rotationBytes = plan.outputBytes;
    // A narrow input can project to a huge square. The coordinator limits
    // concurrent work but admits even an oversized job when idle.
    if (rotation.outputBytes <= 0 || rotation.outputBytes > image::maximumImageImportBytes ||
        !screenshot_pinned_render::addBytes(rotationBytes, rotation.outputBytes) ||
        !screenshot_pinned_render::addBytes(rotationBytes, rotation.temporaryBytes))
        return reject(ImageEditingError::ImageTooLarge);
    plan.size = rotatedSize;
    plan.outputBytes = rotation.outputBytes;
    plan.workingBytes = std::max(plan.workingBytes, rotationBytes);
    plan.render = [render = std::move(plan.render),
                   transform = projection.rotation](const Cancelled& cancelled) {
        const auto image = render(cancelled);
        if (image.isNull() || (cancelled && cancelled()))
            return QImage{};
        return snowCanvasTransformImage(image, transform, Qt::SmoothTransformation);
    };
    return plan;
}

QImage ImageEditingRenderPlan::rasterize(const Cancelled& cancelled) const {
    if (!render || (cancelled && cancelled()))
        return {};
    if (sharesInput)
        return render(cancelled);
    if (outputBytes > workingBytes)
        return {};
    // Reserve the peak before rendering. The lease shrinks to the actual
    // raster size when temporaries are gone and follows every shared copy.
    return retainImageStitchingRaster(size, workingBytes, [&] {
        const auto result = render(cancelled);
        return result.sizeInBytes() <= outputBytes ? result : QImage{};
    });
}

ScreenshotExportSource ImageEditingRenderPlan::exportSource() && {
    if (!render)
        return {};
    const auto bytes = workingBytes;
    auto clipboardAppearance = std::move(appearance);
    return ScreenshotExportSource::fromSharedProducer(
        [plan = std::move(*this)](const ScreenshotExportCancellation& cancel) {
            return plan.rasterize([&] { return cancel.isCancellationRequested(); });
        },
        bytes, {}, std::move(clipboardAppearance));
}

ScreenshotExportSource imageEditingExportSource(const ImageEditingSource& source) {
    return ImageEditingRenderPlan::make(source).exportSource();
}

ImageEditingSource completeImageEditingComposite(ImageEditingSource source,
                                                 ScreenshotExportImageResult result) {
    source.image = std::move(result.image);
    source.transform = {};
    source.borderAppearance.reset();
    if (result.appearance && result.appearance->rasterSize == source.image.size())
        source.borderAppearance = std::move(result.appearance->borderAppearance);
    source.layeredImage = {};
    source.pixelSize = source.image.size();
    source.canvasRect = QRectF(QPointF(), QSizeF(source.pixelSize));
    source.canvasSession.clear();
    source.canvasHistory.clear();
    source.smartErase = {};
    source.samplingSources.clear();
    source.recognition = {};
    source.resultStyle.reset();
    source.textAnnotations = {};
    source.flattened = true;
    if (source.image.isNull() && source.error.isEmpty())
        source.error = ImageEditingError::LoadFailed;
    return source;
}
} // namespace snow_shot::presentation
