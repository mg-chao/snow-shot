// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/image/imagecontentgeometry.h"
#include "snow_shot/image/screenshotselectionrasterplan.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/imageeditingmode.h"
#include "snow_shot/image/screenshotresultcompositor.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "../src/presentation/imageediting/imagecroppixels_p.h"
#include "../src/presentation/imageediting/imageeditingrender_p.h"
#include <QApplication>
#include <QColorSpace>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainterPath>
#include <QPointer>
#include <QSemaphore>
#include <QThread>
#include <QThreadPool>
#include <chrono>
#include <cmath>
#include <future>
#include <memory>
#include <new>
#include <stdexcept>

namespace {
using namespace snow_shot::presentation;
using snow_shot::ImageCropEffect;
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
ImageEditingSource source() {
    ImageEditingSource result;
    result.image = QImage(32, 24, QImage::Format_ARGB32_Premultiplied);
    result.image.fill(QColor(21, 72, 124, 160));
    result.canvasRect = QRectF(-8, 12, 32, 24);
    return result;
}
void rejectedReplacementPreservesDocument() {
    ImageEditingDocument document;
    const auto original = source();
    require(document.load(original), "atomic-load fixture opens");
    require(!document.runtime()
                 .applyAnnotationTransaction(QByteArrayLiteral(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[0,16,8,4]}]})"))
                 .isEmpty(),
            "atomic-load fixture has annotations");
    require(document.crop(ImageEditingDocument::CropAxis::Rows, 2, 4),
            "atomic-load fixture has raster history");
    const auto checkpoint = document.checkpoint();
    const auto image = document.image();
    const auto history = document.runtime().serializeDocumentSession();
    auto failed = original;
    failed.error = ImageEditingError::ImageTooLarge;
    require(!document.load(failed) && document.checkpoint() == checkpoint,
            "a failed source cannot replace the document even if it contains pixels");
    for (const bool session : {false, true}) {
        auto invalid = original;
        if (session)
            invalid.canvasSession = QByteArrayLiteral("invalid session");
        else
            invalid.canvasHistory = QByteArrayLiteral("invalid history");
        require(!document.load(invalid), "malformed replacement is rejected");
        require(document.image() == image && document.checkpoint() == checkpoint &&
                    document.runtime().serializeDocumentSession() == history,
                "failed replacement preserves raster annotations and mixed undo history");
    }
    require(document.undo() && document.undo() && document.image() == original.image &&
                !document.dirty(),
            "mixed history still works after a rejected replacement");
}
void historicalEditsDoNotLimitContentOperations() {
    ImageEditingDocument document;
    const auto original = source();
    require(document.load(original), "history-pressure fixture opens");
    const auto checkpoint = document.checkpoint();
    QJsonArray points;
    for (int i = 0; i < 8192; ++i)
        points.append(QJsonArray{-6.0 + double(i) / 8192 * 28.0, 23.0 + std::sin(i * 0.07) * 10.0});
    const auto transaction =
        QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                  {QStringLiteral("operations"),
                                   QJsonArray{QJsonObject{
                                       {QStringLiteral("type"), QStringLiteral("freehand")},
                                       {QStringLiteral("points"), points}}}}})
            .toJson(QJsonDocument::Compact);
    for (int round = 0; round < 24; ++round) {
        require(!document.runtime().applyAnnotationTransaction(transaction).isEmpty(),
                "large freehand stroke is created");
        SnowCanvasRuntimeEditor editor(document.runtime());
        require(editor.deleteAllElements(), "large freehand stroke is deleted");
    }
    require(document.runtime().serializeDocumentSession().isEmpty(),
            "fixture exceeds the persisted full-session size limit");
    require(!document.runtime().hasDocumentContent() && document.runtime().canUndo() &&
                document.image() == original.image && document.checkpoint() == checkpoint &&
                !document.dirty(),
            "historical edits do not change current pixels or the saved checkpoint");
    const auto snapshot = document.snapshot();
    require(snapshot.error.isEmpty() && !snapshot.canvasSession.isEmpty(),
            "current-content export snapshot remains available beyond the history limit");
    SnowCanvasRuntime restored;
    require(restored.restoreDocumentSession(snapshot.canvasSession) && !restored.canUndo() &&
                !restored.canRedo() && !restored.hasDocumentContent(),
            "render snapshot restores current content without historical edits");
    auto artifact = std::make_shared<ScreenshotExportArtifact>(imageEditingExportSource(snapshot));
    bool completed = false;
    ScreenshotExportImageResult result;
    require(artifact->requestImage(&document,
                                   [&](auto value) {
                                       result = std::move(value);
                                       completed = true;
                                   }),
            "history-pressure image export starts");
    QElapsedTimer timer;
    timer.start();
    while (!completed && timer.elapsed() < 15000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    require(completed && result.succeeded() &&
                result.image.convertToFormat(QImage::Format_ARGB32) ==
                    original.image.convertToFormat(QImage::Format_ARGB32),
            "history-pressure export preserves full-resolution base pixels and alpha");
    require(document.undo() && document.dirty() && document.redo() && !document.dirty(),
            "creating render snapshots preserves the editor's undo and redo history");
}

void samplingContextDoesNotRevealOriginalPixelsAfterCrop() {
    auto imported = source();
    imported.image.fill(Qt::transparent);
    QImage donor(64, 48, QImage::Format_ARGB32_Premultiplied);
    donor.fill(Qt::red);
    imported.samplingSources = {{donor, QRectF(-16, 0, 64, 48), {}}};
    ImageEditingDocument document;
    require(document.load(imported), "transparent document imports exterior sampling context");
    require(document.crop(ImageEditingDocument::CropAxis::Rows, 4, 8),
            "transparent sampling fixture crops rows");
    require(
        !document.runtime()
             .applyAnnotationTransaction(QByteArrayLiteral(
                 R"({"version":1,"operations":[{"type":"rectangle","bounds":[-2,18,2,2],"style":{"fill":[255,0,0,255],"stroke":[0,0,0,0]}}]})"))
             .isEmpty(),
        "transparent sampling fixture includes ordinary drawing for tiled export");
    QList<CanvasExportSource> sources;
    for (const auto& layer : document.baseImageSources())
        sources.append({layer.image, layer.canvasRect, layer.coverage});
    const auto image =
        document.runtime().renderToImage(imported.canvasRect, imported.image.size(), sources);
    require(image.pixelColor(4, 4).alpha() == 0 && image.pixelColor(4, 22).alpha() == 0,
            "transparent edited pixels and removed strips never expose retained original donors");
    const auto tiled = document.runtime().renderTilesToImage(
        imported.canvasRect, imported.image.size(), imported.image.size(),
        {{QRect(QPoint(), imported.image.size()), QPoint()}}, sources);
    require(tiled == image, "ordinary tiled drawing exports preserve donor coverage and alpha");
    const auto exterior =
        document.runtime().renderToImage(QRectF(-16, 0, 4, 4), QSize(4, 4), sources);
    require(exterior.pixelColor(1, 1) == QColor(Qt::red),
            "sampling pixels outside the original editable bounds remain available");
}

void expandedBoundsExcludeOriginalSamplingDonors() {
    auto imported = source();
    imported.image.fill(Qt::transparent);
    QImage donor(64, 48, QImage::Format_ARGB32_Premultiplied);
    donor.fill(Qt::red);
    imported.samplingSources = {{donor, QRectF(-16, 0, 64, 48), {}}};
    ImageEditingDocument document;
    require(document.load(imported), "expansion fixture imports exterior sampling context");
    const ImageEditingStrip strip{ImageStripAxis::Rows, 20, 4};
    require(document.applyEdit(ImageEditingDocument::prepareEdit(
                document.stripRequest(strip, QPoint(2, 22)))) == SnowCanvasImageEditResult::Applied,
            "transparent expansion overlaps the original exterior donor area");
    QList<CanvasExportSource> sources;
    for (const auto& layer : document.baseImageSources())
        sources.append({layer.image, layer.canvasRect, layer.coverage});
    const auto rendered =
        document.runtime().renderToImage(document.bounds(), document.image().size(), sources);
    require(!rendered.isNull() && rendered.pixelColor(5, rendered.height() - 1).alpha() == 0,
            "the enlarged image remains transparent where it covers a retained original donor");
    const auto exterior =
        document.runtime().renderToImage(QRectF(-16, 0, 4, 4), QSize(4, 4), sources);
    require(exterior.pixelColor(1, 1) == QColor(Qt::red),
            "sampling outside the expanded image keeps the original exterior context");
}

void cropHistoryPreservesPixelsAndCancellation() {
    for (const auto axis :
         {ImageEditingDocument::CropAxis::Rows, ImageEditingDocument::CropAxis::Columns}) {
        auto original = source();
        for (int y = 0; y < original.image.height(); ++y)
            for (int x = 0; x < original.image.width(); ++x)
                original.image.setPixelColor(x, y, QColor(x * 7, y * 9, (x + y) * 3, 180));
        ImageEditingDocument document;
        require(document.load(original), "crop history fixture opens");
        const auto saved = document.checkpoint();
        require(document.crop(axis, 5, 11), "crop removes the requested strip");
        const auto cropped = document.image();
        const auto edited = document.checkpoint();
        require(document.applyEdit(document.historyTransition(false)) !=
                        SnowCanvasImageEditResult::Applied &&
                    document.image() == cropped && document.checkpoint() == edited,
                "unprepared raster history cannot advance the engine stack");
        for (int round = 0; round < 3; ++round) {
            for (const bool redo : {false, true}) {
                const auto before = document.image();
                auto cancelled = document.historyTransition(redo);
                cancelled =
                    ImageEditingDocument::prepareEdit(std::move(cancelled), [] { return true; });
                require(document.applyEdit(std::move(cancelled)) !=
                                SnowCanvasImageEditResult::Applied &&
                            document.image() == before,
                        "cancelled pixel preparation leaves mixed history untouched");
                require(redo ? document.redo() : document.undo(),
                        "crop history transition succeeds");
                require(document.image() == (redo ? cropped : original.image) &&
                            document.checkpoint() == (redo ? edited : saved) &&
                            document.dirty() == redo,
                        "repeated undo and redo preserve every pixel and saved-content identity");
            }
        }
    }
}

QJsonArray annotationSlots(const ImageEditingDocument& document) {
    return QJsonDocument::fromJson(document.snapshot().canvasSession)
        .object()
        .value(QStringLiteral("document"))
        .toObject()
        .value(QStringLiteral("slots"))
        .toArray();
}

void stripEditsMoveWholeAnnotations() {
    for (const auto mode : {ImageEditingMode::CropRows, ImageEditingMode::CropColumns,
                            ImageEditingMode::ExpandRows, ImageEditingMode::ExpandColumns}) {
        auto original = source();
        const auto strip =
            ImageEditingStripSelection::fromDrag(mode, original.image.size(), 8, 2).edit();
        const qreal dividingLine = strip.expands() ? 8 : 2;
        require(strip.start == dividingLine && strip.length() == 6,
                "reverse gestures divide at the expansion anchor or crop edge for their tool");
        // Exact fractional scales and a non-zero origin exercise the pixel-to-canvas conversion.
        original.canvasRect.setSize(QSizeF(40, 36));
        const qreal scale = strip.rows() ? 1.5 : 1.25;
        const qreal origin = strip.rows() ? original.canvasRect.y() : original.canvasRect.x();
        const int extent = imageStripExtent(strip.axis, original.image.size());
        QJsonArray operations;
        const qreal centers[]{dividingLine - 1, dividingLine, dividingLine + 0.5, dividingLine + 8,
                              qreal(extent) + 1};
        for (const qreal pixel : centers) {
            const qreal coordinate = origin + pixel * scale;
            const QPointF center = strip.rows() ? QPointF(5, coordinate) : QPointF(coordinate, 24);
            operations.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("rectangle")},
                {QStringLiteral("bounds"), QJsonArray{center.x() - 2, center.y() - 2, 4, 4}}});
        }
        ImageEditingDocument document;
        require(document.load(original), "strip annotation fixture opens");
        require(!document.runtime()
                     .applyAnnotationTransaction(
                         QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                                   {QStringLiteral("operations"), operations}})
                             .toJson(QJsonDocument::Compact))
                     .isEmpty(),
                "strip annotation fixture inserts shapes");
        const auto before = annotationSlots(document);
        auto after = before;
        const auto axis = strip.rows() ? QStringLiteral("y") : QStringLiteral("x");
        const qreal offset = strip.offset * scale;
        for (qsizetype i = 2; i < after.size(); ++i) {
            auto slot = after.at(i).toObject();
            auto data = slot.value(QStringLiteral("data")).toObject();
            auto rectangle = data.value(QStringLiteral("Rectangle")).toObject();
            auto center = rectangle.value(QStringLiteral("center")).toObject();
            center[axis] = center.value(axis).toDouble() + offset;
            rectangle[QStringLiteral("center")] = center;
            data[QStringLiteral("Rectangle")] = rectangle;
            slot[QStringLiteral("data")] = data;
            after[i] = slot;
        }
        const auto saved = document.checkpoint();
        document.markExported(saved);
        int publications = 0;
        bool publishedPair = false;
        QObject::connect(&document, &ImageEditingDocument::changed, &document, [&] {
            ++publications;
            publishedPair =
                imageStripExtent(strip.axis, document.image().size()) == extent + strip.offset &&
                annotationSlots(document) == after;
        });
        require(document.applyEdit(ImageEditingDocument::prepareEdit(document.stripRequest(
                    strip, QPoint(8, 9)))) == SnowCanvasImageEditResult::Applied,
                "strip edit commits");
        require(publications == 1 && publishedPair,
                "the first document notification sees both new dimensions and translated shapes");
        require(
            after.size() == 5 && annotationSlots(document) == after &&
                document.bounds().topLeft() == original.canvasRect.topLeft(),
            "the seam leaves tied centers in place and moves all later centers as intact objects");
        const auto edited = document.image();
        require(!document.runtime().undo(), "engine-only undo cannot advance raster history");
        require(document.undo() && annotationSlots(document) == before &&
                    document.image() == original.image && document.checkpoint() == saved &&
                    !document.dirty(),
                "one undo restores both raster and exact annotation placement");
        require(document.redo() && annotationSlots(document) == after && document.image() == edited,
                "one redo restores both raster and exact annotation placement");
        require(document.undo() && document.undo() && !document.runtime().hasDocumentContent() &&
                    document.redo() && document.redo() && annotationSlots(document) == after,
                "annotation creation and strip edits share chronological history");
    }
}

void expansionKeepsNativePixelsAndRejectsStaleWork() {
    for (const auto format : {QImage::Format_Indexed8, QImage::Format_RGBA64_Premultiplied}) {
        for (const auto mode : {ImageEditingMode::ExpandRows, ImageEditingMode::ExpandColumns}) {
            auto original = source();
            original.image = QImage(original.image.size(), format);
            if (format == QImage::Format_Indexed8)
                original.image.setColorTable({qRgba(80, 30, 10, 0), qRgba(40, 90, 180, 112)});
            original.image.setColorSpace(QColorSpace::SRgb);
            for (int y = 0; y < original.image.height(); ++y) {
                for (int x = 0; x < original.image.width(); ++x) {
                    if (format == QImage::Format_Indexed8)
                        original.image.setPixel(x, y, uint((x + y) % 2));
                    else
                        original.image.setPixelColor(x, y, QColor(x * 7, y * 9, 75, 123));
                }
            }
            ImageEditingDocument document;
            require(document.load(original), "native pixel fixture opens");
            const int extent = imageStripExtent(stripAxis(mode), original.image.size());
            const auto strip =
                ImageEditingStripSelection::fromDrag(mode, original.image.size(), extent, 0).edit();
            const QPoint sample = strip.rows() ? QPoint(9, extent - 1) : QPoint(extent - 1, 11);
            const auto prepared =
                ImageEditingDocument::prepareEdit(document.stripRequest(strip, sample));
            require(document.load(original) &&
                        document.applyEdit(prepared) != SnowCanvasImageEditResult::Applied &&
                        !document.dirty(),
                    "a replacement using the same image rejects the old worker result");

            const auto request = document.stripRequest(strip, sample);
            require(document.applyEdit(ImageEditingDocument::prepareEdit(
                        request, [] { return true; })) != SnowCanvasImageEditResult::Applied &&
                        !document.dirty(),
                    "cancelled expansion has no content or history effect");
            require(document.applyEdit(ImageEditingDocument::prepareEdit(request)) ==
                        SnowCanvasImageEditResult::Applied,
                    "a reverse drag can append a full image extent at the last boundary");
            const auto expanded = document.image();
            require(expanded.format() == format &&
                        expanded.colorTable() == original.image.colorTable() &&
                        expanded.colorSpace() == original.image.colorSpace() &&
                        imageStripExtent(strip.axis, expanded.size()) == strip.length() * 2,
                    "expansion preserves pixel format, palette and color space");
            for (int y = 0; y < expanded.height(); ++y) {
                for (int x = 0; x < expanded.width(); ++x) {
                    const int coord = strip.rows() ? y : x;
                    const QPoint sourcePixel = coord < extent ? QPoint(x, y) : sample;
                    require(expanded.pixelColor(x, y) == original.image.pixelColor(sourcePixel),
                            "the entire inserted band equals the original sampled color and alpha");
                }
            }
            require(document.undo() && document.image() == original.image && document.redo() &&
                        document.image() == expanded,
                    "native pixels round-trip exactly");
            require(document.undo() && document.crop(ImageEditingDocument::CropAxis::Rows, 1, 2) &&
                        !document.redo(),
                    "a crop discards the abandoned expansion redo branch");
        }
    }
}

void contentCheckpointsFollowReplacementAndSavedRevisions() {
    ImageEditingDocument document;
    require(document.load(source()), "checkpoint fixture opens");
    const auto empty = document.checkpoint();
    require(!document.runtime()
                 .applyAnnotationTransaction(QByteArrayLiteral(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[0,16,8,4]}]})"))
                 .isEmpty(),
            "checkpoint fixture adds content");
    const auto first = document.checkpoint();
    require(first != empty && document.dirty(), "content mutation changes the checkpoint");
    document.markExported(first);
    require(document.undo() && document.checkpoint() == empty && document.dirty(),
            "undo remains dirty relative to exported content");
    require(document.redo() && document.checkpoint() == first && !document.dirty(),
            "redo restores exported content identity");
    auto replacement = source();
    SnowCanvasRuntime other;
    require(!other
                 .applyAnnotationTransaction(QByteArrayLiteral(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[4,20,6,3]}]})"))
                 .isEmpty(),
            "replacement has different content at the same local revision");
    replacement.canvasSession = other.serializeDocumentSnapshot();
    require(document.load(replacement) && document.checkpoint() != first && !document.dirty(),
            "runtime replacement invalidates cached content identity");
    document.markExported(first);
    require(document.dirty(), "late export completion cannot mark newer content clean");

    const auto replacementCheckpoint = document.runtime().documentCheckpoint();
    SnowCanvasRuntime alternative;
    require(!alternative
                 .applyAnnotationTransaction(QByteArrayLiteral(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[1,2,3,4]}]})"))
                 .isEmpty(),
            "in-place replacement fixture has distinct content");
    require(document.runtime().restoreDocumentHistoryPreservingEditorStyles(
                alternative.serializeDocumentHistory()) &&
                document.runtime().documentCheckpoint() == alternative.documentCheckpoint() &&
                document.runtime().documentCheckpoint() != replacementCheckpoint,
            "in-place history replacement invalidates canonical bytes even if revisions collide");
    const auto beforeClear = document.runtime().documentCheckpoint();
    require(document.runtime().clearDocumentPreservingViewports() &&
                !document.runtime().hasDocumentContent() &&
                document.runtime().documentCheckpoint() != beforeClear,
            "clearing a document invalidates canonical bytes before publishing its new state");
}
QImage rendered(ScreenshotExportSource source) {
    QObject receiver;
    auto artifact = std::make_shared<ScreenshotExportArtifact>(std::move(source));
    bool completed = false;
    ScreenshotExportImageResult result;
    require(artifact->requestImage(&receiver,
                                   [&](auto value) {
                                       result = std::move(value);
                                       completed = true;
                                   }),
            "cached export starts");
    QElapsedTimer timer;
    timer.start();
    while (!completed && timer.elapsed() < 15000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    require(completed && result.succeeded(), "cached export completes");
    return result.image;
}

using Transform = ImageEditingDocument::Transform;
void transform(ImageEditingDocument& document, Transform operation) {
    require(document.applyEdit(ImageEditingDocument::prepareEdit(
                document.transformRequest(operation))) == SnowCanvasImageEditResult::Applied,
            "commit prepared image transform");
}

void applyStrip(ImageEditingDocument& document, ImageEditingStrip strip) {
    auto edit = ImageEditingDocument::prepareEdit(document.stripRequest(strip));
    require(document.applyEdit(std::move(edit)) == SnowCanvasImageEditResult::Applied,
            "apply strip with captured edge options");
}

void cropEffectsPreserveGeometryAndHistory() {
    using Style = ImageCropEffect::Style;
    for (const auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
        const bool rows = axis == ImageStripAxis::Rows;
        const auto point = [rows](int u, int v) { return rows ? QPoint(u, v) : QPoint(v, u); };
        auto original = source();
        original.image = QImage(304, 304, QImage::Format_RGB32);
        original.image.fill(Qt::white);
        original.image.setColorSpace(QColorSpace::SRgb);
        original.canvasRect = QRectF(-4, -10, 152, 152);
        for (const auto style : {Style::None, Style::Sawtooth, Style::Wave, Style::TornPaper}) {
            for (int size : {3, 10, 100}) {
                ImageEditingDocument document;
                require(document.load(original), "open opaque image for edge effects");
                const ImageEditingStrip cut{axis, 126, -52, {style, size, Qt::transparent}, 87};
                const int margins = style == Style::None ? 0 : 2 * size;
                require(document.stripRequest(cut).workingBytes() >=
                            original.image.sizeInBytes() + 304 * margins * 4,
                        "the worker budgets for the original pixels in both margins");
                applyStrip(document, cut);
                const auto result = document.image();
                require(result.size() == (rows ? QSize(304, 252) : QSize(252, 304)) &&
                            result.colorSpace() == original.image.colorSpace() &&
                            result.pixelColor(point(2, 0)) == QColor(Qt::white) &&
                            result.pixelColor(point(2, 251)) == QColor(Qt::white),
                        "crop preserves distant pixels and only removes the selected extent");
                int lowest = 2 * size * 255, highest = 0;
                for (int i = 0; i < 304; ++i) {
                    int missing = 0;
                    for (int j = 126 - size; j < 126 + size; ++j)
                        missing += 255 - qAlpha(result.pixel(point(i, j)));
                    lowest = std::min(lowest, missing);
                    highest = std::max(highest, missing);
                    if (style == Style::Sawtooth || style == Style::Wave)
                        require(std::abs(missing - 255 * size) <= 1,
                                "matching contours keep the selected gap across the image");
                }
                if (style == Style::TornPaper)
                    require(lowest != highest, "independent tears have varying separation");
                if (style == Style::None)
                    require(highest == 0 && result.format() == original.image.format(),
                            "None is a lossless join with no hairline");
                require(document.undo() && document.image() == original.image &&
                            document.image().format() == original.image.format() &&
                            document.cropHistory().size() == 0 && !document.dirty(),
                        "undo restores edge margins and the original opaque format");
                require(document.redo() && document.image() == result,
                        "redo reproduces the exact tear and antialiasing");
                if (size == 10 && style == Style::TornPaper)
                    require(rendered(document.exportSource()) == result,
                            "transparent torn edges are present in exported pixels");
            }
        }
        const auto mode = rows ? ImageEditingMode::CropRows : ImageEditingMode::CropColumns;
        for (int boundary : {-50, 400}) {
            auto cut =
                ImageEditingStripSelection::fromDrag(mode, original.image.size(), 140, boundary)
                    .edit();
            cut.effect = {Style::Sawtooth, 10, Qt::transparent};
            ImageEditingDocument document;
            require(document.load(original), "open boundary crop fixture");
            applyStrip(document, cut);
            const int last = imageStripExtent(axis, document.image().size()) - 1;
            require(
                document.cropHistory()
                            .crossings(document.image().rect(),
                                       rows ? ImageStripAxis::Columns : ImageStripAxis::Rows)
                            .size() == 1 &&
                    document.image().pixelColor(point(5, boundary < 0 ? 0 : last)).alpha() == 0 &&
                    document.image().pixelColor(point(5, boundary < 0 ? last : 0)).alpha() == 255,
                "overdrag styles only the surviving side");
        }
        for (int width : {1, 2, 4}) {
            ImageEditingDocument document;
            require(document.load(original), "open narrow crop fixture");
            applyStrip(document, {axis, width, -(304 - 2 * width), {Style::Wave, 100}});
            for (int i = 0; i < 304; ++i)
                require(document.image().pixelColor(point(i, 0)).alpha() == 255 &&
                            document.image().pixelColor(point(i, 2 * width - 1)).alpha() == 255,
                        "both thin sides preserve at least one full pixel");
        }
    }
}

void cropHistoryTracksOnlySurvivingPixels() {
    using Axis = ImageStripAxis;
    ImageEditingDocument document;
    auto original = source();
    original.image = QImage(360, 360, QImage::Format_ARGB32_Premultiplied);
    original.image.fill(Qt::white);
    original.canvasRect = original.image.rect();
    require(document.load(original), "open crop history fixture");
    const ImageCropEffect wave{ImageCropEffect::Style::Wave, 3};
    applyStrip(document, {Axis::Rows, 0, -10, wave});
    applyStrip(document, {Axis::Columns, 15, 7});
    applyStrip(document, {Axis::Columns, 40, -5});
    transform(document, Transform::RotateClockwise);
    const auto crossings = [&](int y) {
        return document.cropHistory().crossings(QRect(348, y, 1, 1), Axis::Rows);
    };
    require(crossings(18).isEmpty(), "expansion has no inherited contour");
    for (int y : {12, 29, 60}) {
        auto edges = crossings(y);
        const int originalX = y < 15 ? y : y < 40 ? y - 7 : y - 2;
        require(edges.size() == 1 && edges.first().toLocal.map(QPointF(348.5, y + 0.5)) ==
                                         QPointF(originalX + 0.5, 1.5),
                "local phase follows the surviving pixels through rotation");
    }
    require(document.undo() && document.undo() && document.undo(),
            "undo rotation, crop and expansion");
    applyStrip(document, {Axis::Rows, 0, -5});
    require(document.cropHistory().crossings(document.image().rect(), Axis::Columns).isEmpty() &&
                !document.redo(),
            "a new branch loses deleted edges and obsolete transforms");
    require(document.load(original) && document.cropHistory().size() == 0,
            "reloading clears contour history");
    for (int i = 0; i < 100; ++i)
        applyStrip(document, {i % 2 == 0 ? Axis::Columns : Axis::Rows, 5 + 6 * (i / 2), -1, wave});
    const auto result = document.image();
    require(document.cropHistory().size() == 100 && document.undo() &&
                document.cropHistory().size() == 99 && document.redo() &&
                document.image() == result,
            "alternating cuts retain one reversible operation per edit");
}

void coloredGapsStayInsideTheScreenshot() {
    using Axis = ImageStripAxis;
    using Style = ImageCropEffect::Style;
    // Geometry is half the raster size. All pixels have the same alpha, including the
    // shadow and border, so using transparency as a mask cannot satisfy this test.
    auto original = source();
    original.image = QImage(96, 96, QImage::Format_ARGB32_Premultiplied);
    original.image.fill(QColor(40, 90, 160, 180));
    original.canvasRect = QRectF(11, -8, 48, 48);
    const auto base = original.image.pixel(0, 0);
    const QColor gap(230, 10, 20, 128);
    const auto full = gap.rgba64().premultiplied().toArgb32();
    ImageEditingDocument document;
    for (const auto axis : {Axis::Rows, Axis::Columns}) {
        const auto point = [axis](int along, int depth) {
            return axis == Axis::Rows ? QPoint(along, depth) : QPoint(depth, along);
        };
        for (const auto style : {Style::Wave, Style::Sawtooth, Style::TornPaper}) {
            const ImageEditingStrip cut{axis, 18, -3, {style, 12, gap}, 73};
            original.borderAppearance.reset();
            require(document.load(original), "open plain reference");
            applyStrip(document, cut);
            const auto regular = document.image();
            for (const bool shadow : {true, false}) {
                original.borderAppearance = snow_shot::ImageFrame{
                    QSize(48, 48), QRectF(3, 3, 40, 40), 10, shadow, {}, !shadow};
                require(document.load(original), "open scaled screenshot with a frame");
                applyStrip(document, cut);
                const auto result = document.image();
                bool clippedCorner = false, partial = false, filled = false;
                for (int i = 0; i < 96; ++i) {
                    for (int j = 6; j < 30; ++j) {
                        const auto p = point(i, j);
                        const int y = j < 18 ? j : j + 3;
                        const auto pixel = result.pixel(p);
                        const auto expected = regular.pixel(p);
                        if (i < 6 || i >= 86) {
                            require(pixel == base,
                                    "gap cannot overwrite a border or offset shadow");
                            continue;
                        }
                        const double dx = std::max({26 - i - 0.5, i + 0.5 - 66, 0.0});
                        const double dy = std::max(26 - y - 0.5, 0.0);
                        const double distance = std::hypot(dx, dy);
                        if (distance > 21) {
                            require(pixel == base, "rounded corners reject exterior gap pixels");
                            clippedCorner |= expected != base;
                        } else if (distance < 19) {
                            require(pixel == expected,
                                    "the pattern keeps its phase inside the frame");
                            filled |= pixel == full;
                        } else {
                            partial |= expected == full && pixel != full && pixel != base;
                        }
                    }
                }
                require(filled && clippedCorner && partial,
                        "clip the gap with antialiased corners");
                require(document.undo() && document.image() == original.image && document.redo() &&
                            document.image() == result,
                        "framed crop replays pixel for pixel");
            }
        }
        const ImageEditingStrip transparent{axis, 40, -5, {Style::Wave, 8, Qt::transparent}};
        require(document.load(original), "reload framed screenshot");
        applyStrip(document, transparent);
        const auto erased = document.image();
        original.borderAppearance.reset();
        require(document.load(original) && !document.cropHistory().hasOutline(),
                "a replacement image forgets the previous frame");
        applyStrip(document, transparent);
        require(document.image() == erased, "transparent crop remains a full edge erasure");
    }
}

void cropOutlineFollowsRetainedPixels() {
    using Axis = ImageStripAxis;
    using Style = ImageCropEffect::Style;
    auto original = source();
    original.image.fill(Qt::black);
    const auto shape = QRegion(0, 0, 24, 16).subtracted(QRect(6, 0, 4, 16));
    original.borderAppearance = snow_shot::ImageFrame{QSize(32, 24), QRectF(3, 2, 24, 16), 0, true,
                                                      ScreenshotRegionGeometry(shape)};
    ImageEditingDocument document;
    require(document.load(original) && document.crop(Axis::Columns, 4, 7),
            "a plain cut moves the right side of a custom outline");
    transform(document, Transform::FlipHorizontal);
    transform(document, Transform::RotateClockwise);
    const ImageEditingStrip cut{Axis::Columns, 13, -2, {Style::Wave, 5, Qt::red}};
    applyStrip(document, cut);
    const auto result = document.image();
    for (int y = 0; y < result.height(); ++y) {
        const int x = 28 - y;
        const bool inside = shape.contains(QPoint(x + (x >= 4 ? 3 : 0) - 3, 8));
        require((result.pixelColor(12, y) == QColor(Qt::red) ||
                 result.pixelColor(13, y) == QColor(Qt::red)) == inside,
                "rotated gap follows the translated hole and both margins");
    }
    require(document.undo() && document.undo() && document.undo() && document.undo(),
            "return to original before branching");
    applyStrip(document, {Axis::Rows, 10, -2, {Style::Sawtooth, 5, Qt::green}});
    require(!document.redo() && document.image().pixelColor(10, 9) == QColor(Qt::black) &&
                document.image().pixelColor(10, 10) == QColor(Qt::black),
            "a new branch uses the original hole");
}

void simpleCropFramesMatchPathCoverage() {
    using Axis = ImageStripAxis;
    using Style = ImageCropEffect::Style;
    auto original = source();
    original.image = QImage(256, 288, QImage::Format_ARGB32_Premultiplied);
    original.image.fill(QColor(70, 120, 130, 170));
    original.canvasRect = original.image.rect();
    for (const bool fractional : {false, true}) {
        const QRectF bounds(fractional ? 4.25 : 4, fractional ? 5.25 : 5, 119, 84);
        original.borderAppearance = snow_shot::ImageFrame{
            QSize(128, 96), bounds, 9, true, ScreenshotRegionGeometry(QRegion(0, 0, 119, 84))};
        ImageEditingDocument document;
        require(document.load(original), "open scaled rectangular frame");
        const auto& frame = *original.borderAppearance;
        const auto path = QTransform::fromScale(2, 3).map(
            screenshotSelectionPath(bounds, frame.region, frame.cornerRadius));
        // An arbitrary path with identical geometry always takes the exact coverage path.
        auto reference = ImageCropHistory::prepare({path, {}}).value();
        const auto compare = [&](ImageEditingStrip strip, bool straight) {
            const auto& image = document.image();
            const auto history = document.cropHistory();
            const auto plan = ImageStripPlan::make(strip, image);
            auto expected = image;
            auto actual = image;
            for (const auto& edge : plan.edges) {
                if (straight)
                    require((history.coverageBytes(edge) == 0) == !fractional,
                            "only integer-aligned straight sides bypass path coverage");
                require(ImageCropRenderer(reference).paintEdge(expected, {}, edge) &&
                            ImageCropRenderer(history).paintEdge(actual, {}, edge),
                        "render the same cut through both frame representations");
            }
            require(actual == expected, "direct frame clipping preserves the antialiased raster");
        };
        for (const auto axis : {Axis::Rows, Axis::Columns}) {
            for (const auto style : {Style::Wave, Style::Sawtooth, Style::TornPaper}) {
                const ImageCropEffect effect{style, 24, QColor(230, 40, 90, 140)};
                compare({axis, 100, -15, effect, 41}, true);
                compare({axis, 17, -5, effect, 81}, false);
            }
        }
        const auto append = [&](ImageEditingStrip strip) {
            reference.append(ImageStripPlan::make(strip, document.image()));
            applyStrip(document, strip);
        };
        append({Axis::Rows, 110, -19, {Style::Wave, 18, Qt::red}});
        append({Axis::Columns, 20, 9});
        const auto transparentBudget = [&](Axis axis) {
            const ImageEditingStrip strip{axis, 82, -7, {Style::Sawtooth, 12, Qt::transparent}};
            const auto plan = ImageStripPlan::make(strip, document.image());
            return document.cropHistory().coverageBytes(plan.edges.first());
        };
        require(transparentBudget(Axis::Rows) == 0 && transparentBudget(Axis::Columns) > 0,
                "only perpendicular colored cuts can require a mask for erasure");
        reference.append(QTransform(0, 1, -1, 0, document.image().height(), 0));
        transform(document, Transform::RotateClockwise);
        require(transparentBudget(Axis::Columns) == 0 && transparentBudget(Axis::Rows) > 0,
                "quarter turns swap the axes of colored contours");
        for (const auto axis : {Axis::Rows, Axis::Columns})
            for (const QColor& color : {QColor(Qt::blue), QColor(Qt::transparent)})
                compare({axis, 97, -8, {Style::TornPaper, 35, color}, 123}, false);
    }
}

void longCropBandsKeepTheirPhase(int length) {
    for (const auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
        const bool rows = axis == ImageStripAxis::Rows;
        const QSize size = rows ? QSize(length, 48) : QSize(48, length);
        QImage image(size, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::black);
        const ImageEditingStrip strip{
            axis, 19, -3, {ImageCropEffect::Style::TornPaper, 13, Qt::red}, 75};
        const auto plan = ImageStripPlan::make(strip, image);
        QPainterPath outline;
        outline.addRect(QRectF(image.rect()).adjusted(4, 4, -4, -4));
        outline.addRect(rows ? QRectF(2045, 5, 8, 35) : QRectF(5, 2045, 35, 8));
        outline.addEllipse(rows ? QPointF(4096.25, 19.5) : QPointF(19.5, 4096.25), 8.25, 7.5);
        const auto history = ImageCropHistory::prepare({outline, {}}).value();
        ImageCropRenderer preview(history, ImageCropRenderer::Purpose::Preview);
        auto whole = image;
        for (const auto& edge : plan.edges) {
            require(history.coverageBytes(edge) < qint64(length) * strip.effect.size &&
                        ImageCropRenderer(history).paintEdge(whole, {}, edge),
                    "the coverage allocation stays bounded along a long seam");
        }
        for (const int offset : {2032, 4080}) {
            const QRect bounds = rows ? QRect(offset, 0, 40, 48) : QRect(0, offset, 48, 40);
            auto tile = image.copy(bounds);
            for (const auto& edge : plan.edges)
                require(ImageCropRenderer(history).paintEdge(tile, bounds.topLeft(), edge),
                        "render partial seam");
            require(whole.copy(bounds) == tile && tile != image.copy(bounds),
                    "preview and output agree across coverage tile boundaries");
        }
        for (int move : {0, 2, -4, 7, -1}) {
            auto moved = strip;
            moved.start += move;
            if (move == 7)
                moved.effect.style = ImageCropEffect::Style::Wave;
            if (move == -1)
                ++moved.seed;
            auto cached = image;
            auto fresh = image;
            for (const auto& edge : ImageStripPlan::make(moved, image).edges) {
                require(preview.paintEdge(cached, {}, edge) &&
                            ImageCropRenderer(history).paintEdge(fresh, {}, edge),
                        "paint a moving edge across the hole");
            }
            require(cached == fresh, "cached coverage stays anchored to absolute source pixels");
        }
    }
}

void uniformCropPiecesRespectFillRules() {
    QImage original(180, 96, QImage::Format_ARGB32_Premultiplied);
    original.fill(Qt::black);
    const ImageEditingStrip strip{
        ImageStripAxis::Columns, 80, -8, {ImageCropEffect::Style::Wave, 16, Qt::red}};
    const auto plan = ImageStripPlan::make(strip, original);
    QPainterPath outline;
    outline.addRect(-3, -3, 186, 102);
    outline.addRect(45.25, -2, 80, 100);
    for (const auto rule : {Qt::OddEvenFill, Qt::WindingFill}) {
        outline.setFillRule(rule);
        const auto history = ImageCropHistory::prepare({outline, {}}).value();
        auto actual = original;
        auto expected = original;
        for (const auto& edge : plan.edges) {
            require(history.coverageBytes(edge) == 0 &&
                        ImageCropRenderer(history).paintEdge(actual, {}, edge),
                    "uniform pieces in a compound outline need no mask");
            if (rule == Qt::WindingFill)
                require(ImageCropRenderer().paintEdge(expected, {}, edge), "paint solid interior");
        }
        require(actual == expected,
                "the path fill rule determines eligibility inside nested contours");
    }
    QPainterPath frame;
    frame.addRect(4, 6, 172, 84);
    frame.addEllipse(QPointF(15, 43), 4, 10);
    const auto straight = ImageCropHistory::prepare({frame, {}}).value();
    auto clipped = original;
    for (const auto& edge : plan.edges) {
        require(straight.coverageBytes(edge) == 0 &&
                    ImageCropRenderer(straight).paintEdge(clipped, {}, edge),
                "straight outside edges with a distant hole need only a rectangle");
    }
    require(clipped.pixelColor(79, 2) == Qt::black && clipped.pixelColor(79, 47) == Qt::red,
            "the rectangular fast path preserves the outer margins");
    frame.addEllipse(QPointF(80, 48), 13, 26);
    for (const auto rule : {Qt::OddEvenFill, Qt::WindingFill}) {
        frame.setFillRule(rule);
        const auto curved = ImageCropHistory::prepare({frame, {}}).value();
        auto actual = original;
        for (const auto& edge : plan.edges)
            require(ImageCropRenderer(curved).paintEdge(actual, {}, edge),
                    "paint a tile with local and distant subpaths");
        require(actual.pixelColor(79, 47) == (rule == Qt::OddEvenFill ? Qt::black : Qt::red) &&
                    actual.pixelColor(79, 2) == Qt::black && actual.pixelColor(79, 15) == Qt::red,
                "culling preserves the enclosing contour, hole winding and margins");
    }

    QPainterPath open;
    open.moveTo(20, 0);
    open.lineTo(20, 110);
    open.lineTo(150, 110);
    for (const auto& edge : plan.edges)
        require(ImageCropHistory::prepare({open, {}}).value().coverageBytes(edge) > 0,
                "the implicit closing segment can cross a crop band");
}

void longCropCrossingsMatchSerialTiles() {
    using Axis = ImageStripAxis;
    using Style = ImageCropEffect::Style;
    for (const auto axis : {Axis::Rows, Axis::Columns}) {
        const bool rows = axis == Axis::Rows;
        QImage image(rows ? QSize(4173, 96) : QSize(96, 4173), QImage::Format_ARGB32_Premultiplied);
        image.fill(QColor(70, 80, 30, 120));
        QPainterPath path;
        path.addRoundedRect(QRectF(image.rect()).adjusted(3, 4, -3, -4), 20, 20);
        path.addEllipse(rows ? QPointF(2048.5, 48) : QPointF(48, 2048.5), 16.5, 19.25);
        auto history = ImageCropHistory::prepare({path, {}}).value();
        for (int at : {255, 270, 2047, 4094}) {
            const ImageEditingStrip old{rows ? Axis::Columns : Axis::Rows,
                                        at,
                                        -1,
                                        {Style::Wave, 35, QColor(240, 70, 20, 160)}};
            const auto plan = ImageStripPlan::make(old, image);
            history.append(plan);
            image = image.copy(QRect(QPoint(), plan.resultSize));
        }
        for (const auto& color : {QColor(Qt::transparent), QColor(20, 70, 220, 130)}) {
            const ImageEditingStrip strip{axis, 48, -5, {Style::TornPaper, 40, color}, 75};
            const auto plan = ImageStripPlan::make(strip, image);
            auto whole = image;
            for (const auto& edge : plan.edges)
                require(ImageCropRenderer(history).paintEdge(whole, {}, edge),
                        "paint long crossing");
            for (int i = 0; i < (rows ? image.width() : image.height()); i += 173) {
                const auto bounds =
                    (rows ? QRect(i, 0, 173, 96) : QRect(0, i, 96, 173)) & image.rect();
                auto tile = image.copy(bounds);
                for (const auto& edge : plan.edges)
                    require(ImageCropRenderer(history).paintEdge(tile, bounds.topLeft(), edge),
                            "paint serial tile of the crossing");
                require(whole.copy(bounds) == tile,
                        "worker boundaries preserve seam order and alpha");
            }
            int polls = 0;
            auto* caller = QThread::currentThread();
            require(!ImageCropRenderer(history).paintEdge(
                        whole, {}, plan.edges.first(),
                        [&] {
                            require(QThread::currentThread() == caller,
                                    "only the caller polls cancellation");
                            return ++polls == 2;
                        }),
                    "a cancelled edge is never published");
        }
    }
}

void cropChunkFailuresRejectPartialResults() {
    QThreadPool pool;
    pool.setMaxThreadCount(1);
    QSemaphore workerStarted, callerFinished;
    auto* caller = QThread::currentThread();
    bool processed = false;
    bool threw = false;
    // The helper claims the first chunk. Let it fail only once the caller has
    // processed the final chunk, even on hosts with a single logical CPU.
    const auto cancelled = [&] { return !processed && !workerStarted.tryAcquire(1, 5000); };
    const bool success = crop::runChunks(pool, 2, 2, cancelled, [&](int) {
        if (QThread::currentThread() == caller) {
            processed = true;
            callerFinished.release();
        } else {
            workerStarted.release();
            if (callerFinished.tryAcquire(1, 5000)) {
                threw = true;
                throw std::bad_alloc();
            }
        }
    });
    require(processed && threw && !success,
            "the caller waits for a failed crop worker and rejects its partial result");
    require(!crop::runChunks(pool, 1, 1, {}, [](int) { throw std::bad_alloc(); }),
            "a caller-side allocation failure also rejects the crop");
}

void clippedCropIntersectionsMatchWholeImage() {
    using Axis = ImageStripAxis;
    using Style = ImageCropEffect::Style;
    for (const auto format : {QImage::Format_ARGB32_Premultiplied, QImage::Format_RGBA8888,
                              QImage::Format_RGBA64_Premultiplied, QImage::Format_ARGB32}) {
        ImageEditingDocument document;
        auto original = source();
        original.image = QImage(95, 81, format);
        original.image.fill(QColor(145, 85, 70, 110));
        original.canvasRect = original.image.rect();
        original.borderAppearance =
            snow_shot::ImageFrame{original.image.size(), QRectF(7, 5, 75, 72), 19, true, {}};
        require(document.load(original), "open overlapping crop fixture");
        applyStrip(document, {Axis::Rows, 30, -6, {Style::Wave, 14, QColor(190, 20, 80, 170)}});
        applyStrip(document, {Axis::Rows, 33, -8, {Style::Sawtooth, 12, Qt::transparent}});
        applyStrip(document, {Axis::Columns, 44, 5});
        transform(document, Transform::RotateClockwise);
        const auto& image = document.image();
        const auto history = document.cropHistory();
        const ImageEditingStrip strip{
            Axis::Rows, 42, -9, {Style::TornPaper, 20, QColor(40, 90, 10, 105)}, 23};
        const auto plan = ImageStripPlan::make(strip, image);
        auto whole = image;
        for (const auto& edge : plan.edges)
            require(ImageCropRenderer(history).paintEdge(whole, {}, edge),
                    "paint the entire crossing");
        // Tile boundaries cut across old and new bands, including the expanded region.
        for (int y = 0; y < image.height(); y += 11) {
            for (int x = 0; x < image.width(); x += 7) {
                const auto bounds = QRect(x, y, 7, 11).intersected(image.rect());
                auto tile = image.copy(bounds);
                for (const auto& edge : plan.edges)
                    require(ImageCropRenderer(history).paintEdge(tile, bounds.topLeft(), edge),
                            "paint clipped crossing");
                require(tile == whole.copy(bounds),
                        "clipping preserves contour phase, alpha and overlap order");
            }
        }
        applyStrip(document, strip);
        const auto& result = document.image();
        const QRect prefix(0, 0, result.width(), strip.start);
        const QRect suffix(0, strip.start, result.width(), result.height() - strip.start);
        require(result.copy(prefix) == whole.copy(prefix) &&
                    result.copy(suffix) == whole.copy(suffix.translated(0, strip.length())),
                "the committed bands match both sides of the preview");
    }
}

void transparentCrossingsNeverAddOpacity() {
    using Style = ImageCropEffect::Style;
    for (bool fractional : {false, true}) {
        ImageEditingSource input;
        input.image = QImage(100, 100, QImage::Format_ARGB32_Premultiplied);
        input.canvasRect = input.image.rect();
        if (fractional) {
            input.image.fill(Qt::transparent);
            input.borderAppearance =
                snow_shot::ImageFrame{input.image.size(), QRectF(26.9375, 0, 70, 100), 0, true, {}};
        } else {
            input.image.fill(Qt::black);
            ScreenshotResultStyle style;
            style.cornerRadius = 30;
            input.borderAppearance = screenshotSelectionBorderAppearance(input.image.size(), style);
            input.image = ScreenshotResultCompositor::compose(input.image, style);
        }
        ImageEditingDocument document;
        require(document.load(input), "load partially covered edge");
        applyStrip(document,
                   {ImageStripAxis::Columns, fractional ? 33 : 18, -3, {Style::Wave, 12, Qt::red}});
        const auto previous = document.image();
        const ImageEditingStrip cut{
            ImageStripAxis::Rows, fractional ? 68 : 20, -3, {Style::Wave, 12, Qt::transparent}};
        auto preview = previous;
        ImageCropRenderer renderer(document.cropHistory(), ImageCropRenderer::Purpose::Preview);
        for (const auto& edge : ImageStripPlan::make(cut, previous).edges) {
            auto colored = edge;
            colored.effect.gapColor = Qt::blue;
            auto discarded = previous;
            require(renderer.paintEdge(discarded, {}, colored), "prime the colored preview cache");
            require(renderer.paintEdge(preview, {}, edge), "paint a transparent crossing");
        }
        applyStrip(document, cut);
        for (int y = 0; y < document.image().height(); ++y) {
            const int sourceY = y < cut.start ? y : y + cut.length();
            for (int x = 0; x < previous.width(); ++x) {
                const auto alpha = qAlpha(previous.pixel(x, sourceY));
                require(qAlpha(preview.pixel(x, sourceY)) <= alpha &&
                            qAlpha(document.image().pixel(x, y)) <= alpha,
                        "an erasing edge cannot restore color outside fractional coverage");
            }
        }
    }
}

void transparentCropKeepsEarlierGapColors() {
    using Axis = ImageStripAxis;
    using Style = ImageCropEffect::Style;
    const ImageCropEffect clear{Style::Sawtooth, 10};
    const ImageCropEffect blue{Style::Sawtooth, 10, QColor(0, 0, 255, 128)};
    ImageEditingDocument document;
    auto original = source();
    original.image = QImage(128, 128, QImage::Format_ARGB32_Premultiplied);
    original.image.fill(Qt::white);
    original.canvasRect = original.image.rect();
    require(document.load(original), "open mixed transparent and colored crossing fixture");
    applyStrip(document, {Axis::Rows, 0, -10, clear});
    applyStrip(document, {Axis::Columns, 0, -8, blue});
    // The new edge crosses a transparent row, but that row's raster now also
    // contains the blue of the previous parallel edge. It must not be cleared.
    const auto previous = document.image().pixelColor(1, 4);
    applyStrip(document, {Axis::Columns, 0, -1, clear});
    const auto mixed = document.image();
    const auto corner = mixed.pixelColor(0, 4);
    require(corner.blue() == 255 && corner.alpha() > 0 && corner.alpha() < previous.alpha() &&
                document.undo() && document.redo() && document.image() == mixed,
            "a transparent crossing preserves the earlier color weighted by distance");
    require(document.undo() && document.undo() && document.cropHistory().hasOnlyTransparentGaps(),
            "undo restores the transparent history before the colored cut");
    applyStrip(document, {Axis::Columns, 0, -20, clear});
    for (int i = 0; i < 10; ++i)
        require(document.image().pixelColor(i, i).alpha() == 0,
                "a new branch of complementary transparent teeth has no seam");
}

void largeStripCopiesMatchNativePixels() {
    // Odd sizes exercise padding and partial chunks. Both retained spans change on every row.
    QImage pattern(1103, 713, QImage::Format_ARGB32_Premultiplied);
    for (int y = 0; y < pattern.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(pattern.scanLine(y));
        for (int x = 0; x < pattern.width(); ++x)
            row[x] = qPremultiply(qRgba(x % 256, y % 256, (x + y) % 256, (3 * x + y) % 256));
    }
    pattern.setDotsPerMeterX(4280);
    pattern.setOffset({9, 11});
    pattern.setText(QStringLiteral("test"), QStringLiteral("crop"));
    for (const auto format :
         {QImage::Format_ARGB32_Premultiplied, QImage::Format_RGB32, QImage::Format_RGB888,
          QImage::Format_BGR888, QImage::Format_Grayscale8, QImage::Format_Grayscale16,
          QImage::Format_RGBA64_Premultiplied}) {
        auto original = source();
        original.image = pattern.convertToFormat(format);
        if (format == QImage::Format_Grayscale16) {
            // Exercise all 16-bit values, including those between 8-bit levels.
            for (int y = 0; y < pattern.height(); ++y) {
                auto* row = reinterpret_cast<quint16*>(original.image.scanLine(y));
                for (int x = 0; x < pattern.width(); ++x)
                    row[x] = static_cast<quint16>(y * pattern.width() + x);
            }
        }
        original.image.setColorSpace(QColorSpace::SRgb);
        original.canvasRect = original.image.rect();
        for (auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
            ImageEditingDocument document;
            require(document.load(original), "open padded strip copy fixture");
            const ImageEditingStrip strip{
                axis, 287, -73, {ImageCropEffect::Style::TornPaper, 26}, 697};
            const auto plan = ImageStripPlan::make(strip, original.image);
            if (format == QImage::Format_RGB888 || format == QImage::Format_BGR888 ||
                format == QImage::Format_Grayscale8 || format == QImage::Format_Grayscale16) {
                require(document.stripRequest(strip).workingBytes() ==
                            snowCanvasImageStorageBytes(plan.resultSize, plan.resultFormat),
                        "direct alpha promotion reserves only the final output");
            }
            // Paint the reference through Qt's generic pixel accessors. The two
            // 32-bit premultiplied formats differ only in channel order.
            const auto referenceFormat = plan.resultFormat == QImage::Format_ARGB32_Premultiplied
                                             ? QImage::Format_RGBA8888_Premultiplied
                                             : plan.resultFormat;
            auto whole = original.image.convertToFormat(referenceFormat);
            for (const auto& edge : plan.edges)
                require(ImageCropRenderer().paintEdge(whole, {}, edge),
                        "paint full reference image");
            whole = whole.convertToFormat(plan.resultFormat);
            applyStrip(document, strip);
            const auto result = document.image();
            auto prefix = result.rect();
            auto suffix = result.rect();
            if (strip.rows()) {
                prefix.setHeight(strip.start);
                suffix.setTop(strip.start);
            } else {
                prefix.setWidth(strip.start);
                suffix.setLeft(strip.start);
            }
            require(result.format() == plan.resultFormat && result.size() == plan.resultSize &&
                        result.copy(prefix) == whole.copy(prefix) &&
                        result.copy(suffix) ==
                            whole.copy(suffix.translated(-plan.suffixOffset())) &&
                        result.colorSpace() == whole.colorSpace() &&
                        result.offset() == whole.offset() &&
                        result.dotsPerMeterX() == whole.dotsPerMeterX() &&
                        result.text() == whole.text(),
                    "cut and conversion match both retained spans and their metadata");
            if (plan.needsConversion())
                require(document.historyTransition(false).workingBytes() == 0,
                        "undo after conversion shares the full original raster");
            require(document.undo() && document.image() == original.image &&
                        document.image().format() == format && document.redo() &&
                        document.image() == result,
                    "large styled crops round-trip exactly");
        }
    }

    auto original = source();
    original.image = pattern;
    original.canvasRect = pattern.rect();
    ImageEditingDocument document;
    require(document.load(original), "open large strip cancellation fixture");
    const auto caller = QThread::currentThread();
    for (auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
        for (int offset : {-33, 33}) {
            const ImageEditingStrip strip{axis, 100, offset};
            int polls = 0;
            const auto cancelled = [&] {
                require(QThread::currentThread() == caller,
                        "only the preparing thread polls cancellation");
                return ++polls >= 3;
            };
            const auto edit =
                ImageEditingDocument::prepareEdit(document.stripRequest(strip), cancelled);
            require(!edit.prepared() && polls >= 3 && document.image() == pattern &&
                        !document.dirty(),
                    "cancellation discards partial rows");
            applyStrip(document, strip);
            require(document.undo() && document.image() == pattern,
                    "a subsequent strip can reuse workers and undo exactly");
        }
    }
}

void cropIntersectionsAndConversions() {
    using Style = ImageCropEffect::Style;
    ImageEditingDocument document;
    auto original = source();
    original.image = QImage(128, 128, QImage::Format_RGBA64_Premultiplied);
    original.image.fill(Qt::white);
    original.canvasRect = QRectF(original.image.rect());
    require(document.load(original), "open high precision corner fixture");
    const ImageCropEffect red{Style::Sawtooth, 10, QColor(255, 0, 0, 128)};
    const ImageCropEffect blue{Style::Sawtooth, 10, QColor(0, 0, 255, 128)};
    applyStrip(document, {ImageStripAxis::Rows, 0, -10, red});
    const auto first = document.image();
    applyStrip(document, {ImageStripAxis::Columns, 0, -8, blue});
    const auto both = document.image();
    // The first tooth now starts at x = -8. At (0, 4) both gaps extend four pixels
    // beyond the pixel center, so the two colors contribute equally.
    const auto corner = both.pixelColor(0, 4);
    require(both.format() == original.image.format() && corner.alpha() == 128 &&
                std::abs(corner.red() - corner.blue()) <= 1 &&
                both.pixelColor(80, 0) == first.pixelColor(88, 0),
            "adjacent translucent edges blend once at their corner");
    require(document.undo() && document.image() == first && document.redo() &&
                document.image() == both,
            "corner blending is reversible");
    transform(document, Transform::RotateClockwise);
    transform(document, Transform::FlipHorizontal);
    const auto transformed = document.image();
    applyStrip(document, {ImageStripAxis::Columns, 45, -5, {Style::Wave, 8, Qt::transparent}});
    require(
        document.undo() && document.image() == transformed &&
            document.cropHistory().crossings(transformed.rect(), ImageStripAxis::Rows).size() ==
                1 &&
            document.cropHistory().crossings(transformed.rect(), ImageStripAxis::Columns).size() ==
                1,
        "undo restores transformed edge records");
    applyStrip(document, {ImageStripAxis::Rows, 38, 4});
    require(document.undo() && document.image() == transformed,
            "expansion preserves styled pixels");
    require(document.load(original), "open coincident sawtooth fixture");
    const ImageCropEffect clear{Style::Sawtooth, 10};
    applyStrip(document, {ImageStripAxis::Rows, 0, -10, clear});
    applyStrip(document, {ImageStripAxis::Columns, 0, -20, clear});
    for (int i = 0; i < 10; ++i)
        require(document.image().pixelColor(i, i).alpha() == 0,
                "complementary teeth meet without an antialiased diagonal seam");
    original.image = QImage(128, 128, QImage::Format_Indexed8);
    original.image.setColorTable({qRgb(20, 70, 120), qRgb(20, 70, 120)});
    original.image.fill(1);
    require(document.load(original), "load indexed crop source");
    applyStrip(document, {ImageStripAxis::Columns, 22, -8, blue});
    require(document.image().hasAlphaChannel() && document.undo() &&
                document.image().pixelIndex(0, 0) == 1 && document.image() == original.image,
            "undo restores the exact indices after alpha promotion");
}

void transformsRespectPixelAndCanvasCoordinates() {
    auto original = source();
    original.image = QImage(7, 5, QImage::Format_ARGB32);
    original.canvasRect = QRectF(-8.5, 12.25, 14, 7.5);
    for (int y = 0; y < original.image.height(); ++y)
        for (int x = 0; x < original.image.width(); ++x)
            original.image.setPixel(x, y, qRgba(11 * x, y * 9, x + y, x * y));
    ImageEditingDocument document;
    require(document.load(original), "open a non-square image at a fractional canvas origin");
    const auto initial = document.checkpoint();
    require(!document.hasTransform() &&
                !ImageEditingDocument::prepareEdit(document.transformRequest(Transform::Reset))
                     .prepared() &&
                !document.runtime().canUndo(),
            "reset at identity creates no history");
    const auto frozen = document.exportSource();
    transform(document, Transform::RotateClockwise);
    require(document.hasTransform() && document.dirty() &&
                document.bounds() == QRectF(-8.5, 12.25, 7.5, 14) &&
                document.imagePixelAt({-7.0, 16.25}) == QPointF(1, 2) &&
                document.image().size() == QSize(5, 7),
            "a quarter turn swaps pixel scales and canvas extents");
    const auto rotated = document.image();
    const auto saved = document.checkpoint();
    document.markExported(saved);
    transform(document, Transform::FlipHorizontal);
    for (int y = 0; y < original.image.height(); ++y) {
        for (int x = 0; x < original.image.width(); ++x) {
            const auto pixel = original.image.pixel(x, y);
            require(rotated.pixel(4 - y, x) == pixel && document.image().pixel(y, x) == pixel,
                    "a horizontal flip uses displayed axes and preserves straight alpha");
        }
    }
    const auto reflected = document.image();
    require(rendered(document.exportSource()) == reflected && rendered(frozen) == original.image,
            "exports use transformed pixels and earlier snapshots stay immutable");
    transform(document, Transform::Reset);
    require(document.image() == original.image && document.bounds() == original.canvasRect &&
                !document.hasTransform() && document.dirty(),
            "reset removes the composed orientation");
    require(document.undo() && document.image() == reflected && document.hasTransform() &&
                document.undo() && document.image() == rotated && !document.dirty() &&
                document.undo() && !document.hasTransform() && document.checkpoint() == initial &&
                document.redo() && document.checkpoint() == saved && !document.dirty(),
            "reset, flip, and turn each own one undo step with exact saved checkpoints");
    transform(document, Transform::RotateCounterclockwise);
    require(document.image() == original.image && !document.hasTransform() && !document.redo(),
            "a new transform after undo abandons redo");
    for (int i = 0; i < 4; ++i)
        transform(document, Transform::RotateClockwise);
    require(!document.hasTransform() && document.image() == original.image &&
                document.checkpoint() == initial,
            "four turns restore every pixel and the same content identity");
    document.markExported(document.checkpoint());
    transform(document, Transform::FlipVertical);
    require(document.image().pixel(2, 0) == original.image.pixel(2, 4),
            "vertical flip reverses rows");
    transform(document, Transform::FlipVertical);
    require(!document.hasTransform() && document.image() == original.image && !document.dirty(),
            "two vertical flips restore every pixel without a spurious unsaved change");

    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.angleRequest(30))) ==
                SnowCanvasImageEditResult::Applied,
            "tilt the non-square pixel grid");
    const auto logicalRotation = QTransform().scale(1. / 2, 1. / 1.5).rotate(30).scale(2, 1.5);
    const auto expected = original.image.transformed(logicalRotation, Qt::SmoothTransformation);
    require(document.projection().size == expected.size() &&
                rendered(document.exportSource()) == expected,
            "the exported pixels rotate with the canvas at the original sampling densities");
}

void largeReplacedImagesReleaseOffTheOwnerThread() {
    auto released = std::make_shared<std::promise<QPointer<QThread>>>();
    auto done = released->get_future();
    auto resource = std::shared_ptr<void>(
        released.get(), [released](void*) { released->set_value(QThread::currentThread()); });
    auto input = source();
    input.image = QImage(1024, 512, QImage::Format_ARGB32);
    input.image.fill(Qt::red);
    input.image = snowCanvasRetainImage(input.image, std::move(resource));
    input.canvasRect = input.image.rect();
    ImageEditingDocument document;
    require(document.load(input), "load a tracked large raster");
    input.image = {};
    transform(document, Transform::RotateClockwise);
    require(done.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
            "the replaced raster is released");
    const auto worker = done.get();
    require(worker && worker != QThread::currentThread(),
            "the last reference to a replaced large raster retires on a worker");
    const auto rotated = document.image();
    require(document.undo() && document.image().size() == QSize(1024, 512) &&
                document.image().pixelColor(0, 0) == QColor(Qt::red),
            "undo reconstructs the image without retaining the released allocation");
    document.waitForRasterReleaseForTesting();
    require(rotated.isDetached(), "waiting for undo releases the document's rotated raster");
    require(!worker.isNull(), "waiting for a raster release keeps the pool worker alive");
}

void orientationsRestoreExactAnnotatedCheckpoints() {
    auto original = source();
    original.canvasRect = QRectF(-3.7, 5.1, 97.1, 101.2);
    ImageEditingDocument document;
    require(document.load(original), "fractional orientation fixture loads");
    require(
        !document.runtime()
             .applyAnnotationTransaction(QByteArrayLiteral(
                 R"({"version":1,"operations":[{"type":"rectangle","bounds":[10.1,12.1,20,20]},{"type":"freehand","points":[[15.1,3],[20,8],[41,13]]}]})"))
             .isEmpty(),
        "add fractional geometry and a stroke");
    const auto saved = document.checkpoint();
    document.markExported(saved);
    transform(document, Transform::RotateClockwise);
    const auto turned = document.checkpoint();
    transform(document, Transform::Reset);
    require(!document.dirty() && document.checkpoint() == saved, "reset restores exact geometry");
    for (int i = 0; i < 4; ++i)
        transform(document, Transform::RotateClockwise);
    require(!document.dirty(), "four rotations restore fractional coordinates");
    for (const auto flip : {Transform::FlipHorizontal, Transform::FlipVertical}) {
        transform(document, flip);
        transform(document, flip);
        require(!document.dirty(), "involutions restore fractional coordinates");
    }
    transform(document, Transform::RotateClockwise);
    require(document.checkpoint() == turned, "the same orientation has one content identity");
    require(document.undo() && !document.dirty() && document.redo() &&
                document.checkpoint() == turned,
            "orientation history restores saved content");
}

void quarterTurnMasksRemainEditable() {
    ImageEditingSource original;
    original.image = QImage(100, 100, QImage::Format_ARGB32);
    original.image.fill(Qt::white);
    original.canvasRect = QRectF(0, 0, 100, 100);
    for (auto operation : {Transform::RotateClockwise, Transform::RotateCounterclockwise,
                           Transform::FlipVertical, Transform::FlipHorizontal}) {
        ImageEditingDocument document;
        require(
            document.load(original) &&
                !document.runtime()
                     .applyAnnotationTransaction(QByteArrayLiteral(
                         R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[40,30,20,40]}]})"))
                     .isEmpty(),
            "add a rectangular mask");
        transform(document, operation);
        const auto before = document.checkpoint();
        require(document.crop(ImageStripAxis::Rows, 50, 53) && document.undo() &&
                    document.checkpoint() == before,
                "axis aligned mask supports crop and undo");
    }
}

void transformsShareHistoryWithDrawingsAndStrips() {
    auto original = source();
    ImageEditingDocument document;
    require(document.load(original) && document.crop(ImageStripAxis::Rows, 20, 24),
            "crop before rotating");
    const auto cropped = document.image();
    const auto addRectangle = [&] {
        require(
            !document.runtime()
                 .applyAnnotationTransaction(QByteArrayLiteral(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[-6,14,6,6],"style":{"fill":[255,0,0,255],"stroke":[0,0,0,0]}}]})"))
                 .isEmpty(),
            "add an editable rectangle");
    };
    auto stale =
        ImageEditingDocument::prepareEdit(document.transformRequest(Transform::FlipHorizontal));
    addRectangle();
    const auto before = document.checkpoint();
    const auto annotations = annotationSlots(document);
    require(document.applyEdit(std::move(stale)) == SnowCanvasImageEditResult::Failed &&
                document.checkpoint() == before && document.image() == cropped,
            "a drawing change rejects pending orientation work");
    const auto request = document.transformRequest(Transform::RotateClockwise);
    require(document.applyEdit(ImageEditingDocument::prepareEdit(request, [] { return true; })) ==
                    SnowCanvasImageEditResult::Failed &&
                document.checkpoint() == before,
            "cancellation leaves both layers untouched");
    transform(document, Transform::RotateClockwise);
    const auto rotated = document.checkpoint();
    const auto pixels = rendered(document.exportSource());
    require(pixels.size() == QSize(20, 32) && pixels.pixelColor(14, 5) == QColor(Qt::red) &&
                pixels.pixelColor(5, 5) != QColor(Qt::red) && annotationSlots(document).size() == 1,
            "rotated export keeps the rectangle aligned and individually editable");
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.stripRequest(
                {ImageStripAxis::Rows, 30, 3}, {1, 1}))) == SnowCanvasImageEditResult::Applied,
            "an expansion uses the rotated axes");
    addRectangle();
    const auto expanded = document.checkpoint();
    transform(document, Transform::Reset);
    require(document.image().size() == QSize(35, 20) && annotationSlots(document).size() == 2 &&
                !document.hasTransform(),
            "reset retains the expansion and both drawings");
    require(document.undo() && document.checkpoint() == expanded && document.hasTransform(),
            "undo reset restores the expanded, rotated drawing");
    require(document.undo() && document.undo() && document.checkpoint() == rotated,
            "undo the second rectangle and expansion in order");
    // Deleting the second rectangle can leave an unused trailing slot in session storage.
    require(document.undo() && document.checkpoint() == before &&
                annotationSlots(document).first() == annotations.first() &&
                document.image() == cropped,
            "undo rotation restores the original annotation and cropped pixels");
    require(document.redo() && rendered(document.exportSource()) == pixels,
            "redo reproduces the rotated annotated export");
    const auto replaced =
        ImageEditingDocument::prepareEdit(document.transformRequest(Transform::Reset));
    require(document.load(original) && !document.hasTransform() &&
                document.applyEdit(replaced) == SnowCanvasImageEditResult::Failed &&
                !document.dirty(),
            "replacement resets orientation and ignores work from the previous document");
}

void angle(ImageEditingDocument& document, int degrees) {
    auto edit = document.angleRequest(degrees);
    require(document.applyEdit(ImageEditingDocument::prepareEdit(std::move(edit))) ==
                SnowCanvasImageEditResult::Applied,
            "apply an arbitrary angle");
}

void turnsSnapInTheRequestedDirection() {
    const struct {
        int start;
        int clockwise;
        int counterclockwise;
    } cases[] = {
        {-180, -90, 90}, {-179, -90, -180}, {-91, -90, -180}, {-90, 0, -180}, {-89, 0, -90},
        {-18, 0, -90},   {-1, 0, -90},      {0, 90, -90},     {1, 90, 0},     {18, 90, 0},
        {89, 90, 0},     {90, 180, 0},      {91, 180, 90},    {179, 180, 90}, {180, -90, 90},
    };
    for (const auto& test : cases) {
        for (bool mirrored : {false, true}) {
            ImageEditingTransform start;
            if (mirrored)
                start = start.applied(Transform::FlipHorizontal);
            start = start.withAngle(test.start);
            require(start.applied(Transform::RotateClockwise) == start.withAngle(test.clockwise) &&
                        start.applied(Transform::RotateCounterclockwise) ==
                            start.withAngle(test.counterclockwise),
                    "turns advance to the next signed right angle without losing a mirror");
        }
    }
}

void orientationBoundariesAndMirrors() {
    auto original = source();
    original.image.setPixelColor(2, 3, Qt::red);
    ImageEditingDocument document;
    require(document.load(original), "load angle fixture");
    const auto saved = document.checkpoint();
    for (int sign : {1, -1}) {
        for (int magnitude : {1, 44, 45, 46, 90, 134, 135, 136, 179, 180}) {
            const auto turns = magnitude <= 45 ? 0 : magnitude <= 135 ? 1 : 2;
            const auto target = sign * magnitude;
            const auto expected =
                original.image.transformed(QTransform().rotate(90 * sign * turns));
            angle(document, target);
            require(document.transform().angle() == target && document.image() == expected &&
                        document.transform().tilt() == target - 90 * sign * turns,
                    "axis selection is deterministic on either side of the diagonals");
            const auto output = rendered(document.exportSource());
            require(output.size() == document.projection().size,
                    "the full extent of each tilted raster matches its output projection");
        }
        require(!ImageEditingDocument::prepareEdit(document.angleRequest(-sign * 180)).prepared(),
                "both ends of the slider describe one projection");
        transform(document, Transform::Reset);
        require(document.checkpoint() == saved && document.image() == original.image,
                "many angle changes preserve the original pixels");
    }
    angle(document, 24);
    const auto tilted = document.checkpoint();
    transform(document, Transform::FlipHorizontal);
    require(document.transform().angle() == -24 &&
                document.image() == original.image.flipped(Qt::Horizontal),
            "a displayed horizontal mirror also reflects the tilt");
    transform(document, Transform::FlipVertical);
    require(document.transform().angle() == -156 &&
                document.image() == original.image.flipped(Qt::Horizontal | Qt::Vertical),
            "perpendicular mirrors compose to a half turn");
    transform(document, Transform::RotateClockwise);
    require(document.transform().angle() == -90, "the first turn removes the residual tilt");
    transform(document, Transform::RotateClockwise);
    require(document.transform().angle() == 0 && document.checkpoint() == saved,
            "the second turn restores the original orientation");
    angle(document, 24);
    require(document.checkpoint() == tilted, "equivalent orientations identify the same content");
}

void editPlansFollowTheSameAxesInBothDirections() {
    using Kind = ImageEditingDocument::Edit::Kind;
    ImageEditingDocument document;
    require(document.load(source()), "load edit planning fixture");
    const auto check = [](const ImageEditingDocument::Edit& edit, Kind kind, bool worker) {
        require(edit.kind() == kind && edit.needsWorker() == worker,
                "forward and reverse edit plans agree on required work");
    };
    check(document.angleRequest(0), Kind::Unchanged, false);
    check(document.angleRequest(45), Kind::Viewport, false);
    angle(document, 45);
    check(document.historyTransition(false), Kind::Viewport, false);
    require(document.undo(), "undo a viewport change");
    check(document.historyTransition(true), Kind::Viewport, false);
    require(document.redo(), "redo a viewport change");
    check(document.angleRequest(46), Kind::Reorient, true);
    angle(document, 46);
    check(document.historyTransition(false), Kind::Reorient, true);
    require(document.undo(), "undo an exact reorientation");
    check(document.historyTransition(true), Kind::Reorient, true);
    check(document.rasterizeRequest(), Kind::Rasterize, true);
    check(document.stripRequest({ImageStripAxis::Rows, 3, 1}), Kind::Strip, true);
}

void tiltedSnapshotsRetainTheirTransform() {
    ImageEditingDocument document;
    auto input = source();
    input.image.setPixelColor(2, 5, Qt::red);
    require(document.load(input), "load snapshot fixture");
    transform(document, Transform::FlipHorizontal);
    for (int degrees : {30, 60, -135, 90}) {
        angle(document, degrees);
        const auto first = rendered(document.exportSource());
        require(rendered(document.exportSource()).cacheKey() == first.cacheKey(),
                "unannotated exports share unchanged projected pixels");
        ImageEditingDocument restored;
        require(
            restored.load(document.snapshot()) && restored.transform() == document.transform() &&
                restored.image().cacheKey() == document.image().cacheKey() &&
                rendered(restored.exportSource()) == first && !restored.dirty(),
            "loading restores orientation metadata without applying the pixel permutation twice");
        transform(restored, Transform::Reset);
        require(restored.image() == input.image && !restored.hasTransform(),
                "reset after a snapshot undoes the original axes exactly once");
    }
}

void oversizedRotationFailsBeforeRendering() {
    auto stretched = source();
    stretched.canvasRect.setWidth(1e12);
    stretched.transform = stretched.transform.withAngle(30);
    ImageEditingError extentError;
    require(!ImageEditingRenderPlan::make(stretched, &extentError).render &&
                extentError == ImageEditingError::ImageTooLarge,
            "reject an unrepresentable projected extent before rounding to integer pixels");
    ImageEditingSource input;
    input.image = QImage(8, 80000, QImage::Format_ARGB32_Premultiplied);
    input.image.fill(Qt::blue);
    input.canvasRect = input.image.rect();
    ImageEditingDocument document;
    require(document.load(input), "a narrow source fits in the editor");
    angle(document, 45);
    const auto before = document.checkpoint();
    const auto base = document.snapshot(ImageEditingDocument::Layers::Base);
    require(!ImageEditingRenderPlan::make(base).render && !imageEditingExportSource(base).isValid(),
            "the projected 12 GiB base cannot start a recognition render");
    ImageEditingError error;
    require(!document.exportSource(&error).isValid() && error == ImageEditingError::ImageTooLarge,
            "export and color sampling reject an oversized projection");
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.rasterizeRequest())) ==
                    SnowCanvasImageEditResult::Failed &&
                document.checkpoint() == before,
            "denied rasterization keeps editable content and history intact");
    auto composed = base;
    composed.resultStyle = ScreenshotResultStyle{};
    require(!imageEditingCompositeSource(composed).isValid(),
            "the projected extent is checked after composition planning");
    require(document.undo() && document.exportSource().isValid(),
            "undoing the tilt restores the original export");
}

void tiltedExportReservesPeakAndRetainsOnlyOutput() {
    const auto usage = [] { return imageStitchingResourceUsage().reservedBytes; };
    const auto before = usage();
    ImageEditingSource input;
    input.image = QImage(600, 480, QImage::Format_Grayscale16);
    input.image.fill(Qt::gray);
    input.canvasRect = input.image.rect();
    input.transform = input.transform.withAngle(-30);
    auto plan = ImageEditingRenderPlan::make(input);
    const auto expected =
        input.image.transformed(QTransform().rotate(-30), Qt::SmoothTransformation);
    require(plan.outputBytes == expected.sizeInBytes() && plan.workingBytes == 2 * plan.outputBytes,
            "the temporary Qt image coexists with the final mapped copy");
    const auto peak = plan.workingBytes;
    plan.render = [render = std::move(plan.render), usage, before, peak](const auto& cancelled) {
        if (usage() != before + peak)
            return QImage{};
        return render(cancelled);
    };
    {
        const auto frozen = std::move(plan).exportSource();
        const auto first = rendered(frozen);
        require(first == expected && rendered(frozen).cacheKey() == first.cacheKey() &&
                    usage() == before + expected.sizeInBytes(),
                "shared exports release the temporary charge and retain one output");
    }
    require(usage() == before, "the last exported reference releases the rotated raster");
}

void rasterizedHistoryOwnsItsPixels() {
    const auto usage = [] { return imageStitchingResourceUsage().reservedBytes; };
    const auto before = usage();
    auto input = source();
    input.transform = input.transform.withAngle(30);
    auto plan = ImageEditingRenderPlan::make(input);
    require(plan.outputBytes > input.image.sizeInBytes() && plan.workingBytes == plan.outputBytes,
            "a bare tilt admits the projected extent, including transparent corners");
    bool attempted = false;
    plan.render = [&](const auto&) {
        attempted = true;
        return input.image;
    };
    plan.workingBytes = imageStitchingResourceUsage().limitBytes + 1;
    require(plan.rasterize({}).isNull() && !attempted && usage() == before,
            "denial occurs before any rendering or persistent allocation");
    QImage snapshot;
    {
        ImageEditingDocument document;
        require(document.load(source()), "load raster budget fixture");
        qint64 total = before;
        for (int i = 0; i < 3; ++i) {
            angle(document, 30);
            require(document.applyEdit(ImageEditingDocument::prepareEdit(
                        document.rasterizeRequest())) == SnowCanvasImageEditResult::Applied,
                    "rasterize a growing image");
            total += document.image().sizeInBytes();
            require(usage() == total, "each undoable raster is charged exactly once");
        }
        snapshot = document.image();
        require(document.undo() && usage() == total && document.redo() && usage() == total &&
                    document.image().cacheKey() == snapshot.cacheKey(),
                "undo and redo share reservations with the inactive history entry");
    }
    require(usage() == before + snapshot.sizeInBytes(),
            "the exported snapshot owns its reservation");
    snapshot = {};
    require(usage() == before, "the final reference releases the raster reservation");
}

void rasterizeTiltedGrayscale() {
    for (const auto format : {QImage::Format_Grayscale8, QImage::Format_Grayscale16}) {
        ImageEditingSource input;
        input.image = QImage(115, 65, format);
        input.image.fill(QColor::fromRgba64(0x4321, 0x4321, 0x4321, 0xffff));
        input.canvasRect = input.image.rect();
        const auto shared = ImageEditingRenderPlan::make(input);
        require(shared.sharesInput && shared.workingBytes == 0 &&
                    shared.outputBytes == input.image.sizeInBytes(),
                "an unchanged grayscale raster retains its native storage and row padding");

        ImageEditingDocument document;
        require(document.load(input), "load the grayscale raster");
        angle(document, 30);
        const auto expected =
            input.image.transformed(QTransform().rotate(30), Qt::SmoothTransformation);
        auto request = document.rasterizeRequest();
        require(request.workingBytes() == expected.sizeInBytes(),
                "rotation reserves the full alpha-capable output at native channel precision");
        require(document.applyEdit(ImageEditingDocument::prepareEdit(std::move(request))) ==
                        SnowCanvasImageEditResult::Applied &&
                    document.image() == expected && document.image().pixelColor(0, 0).alpha() == 0,
                "a bare grayscale image rasterizes with transparent corners");
        require(document.undo() && document.image() == input.image &&
                    document.transform().angle() == 30,
                "undo restores the original grayscale pixels and tilt");
    }
}

void rasterizeTiltedComposition() {
    ImageEditingDocument document;
    require(document.load(source()) && !document.canRasterize(), "no redundant rasterization");
    const auto original = document.checkpoint();
    const auto key = document.image().cacheKey();
    auto tilt = document.angleRequest(30);
    require(tilt.workingBytes() == 0 &&
                document.applyEdit(ImageEditingDocument::prepareEdit(std::move(tilt))) ==
                    SnowCanvasImageEditResult::Applied &&
                document.image().cacheKey() == key,
            "a tilt reuses the source pixels");
    const auto bare = rendered(document.exportSource());
    auto stale = ImageEditingDocument::prepareEdit(document.rasterizeRequest());
    require(
        !document.runtime()
             .applyAnnotationTransaction(QByteArrayLiteral(
                 R"({"version":1,"operations":[{"type":"rectangle","bounds":[-6,14,6,6],"style":{"fill":[255,0,0,255],"stroke":[0,0,0,0]}}]})"))
             .isEmpty(),
        "add editable content before rasterization");
    require(document.applyEdit(std::move(stale)) == SnowCanvasImageEditResult::Failed &&
                rendered(document.exportSource()) != bare,
            "a stale flatten cannot lose annotations");
    auto scene = document.snapshot();
    const auto rotated = ImageEditingRenderPlan::make(scene);
    scene.transform = {};
    const auto composed = ImageEditingRenderPlan::make(scene);
    require(rotated.workingBytes ==
                std::max(composed.workingBytes, composed.outputBytes + rotated.outputBytes),
            "composition scratch is released before rotating the completed canvas");
    angle(document, 60);
    require(document.image().size() == QSize(24, 32) &&
                document.applyEdit(ImageEditingDocument::prepareEdit(document.stripRequest(
                    {ImageStripAxis::Rows, 29, 3}, {0, 0}))) == SnowCanvasImageEditResult::Applied,
            "expansion follows the nearest rotated axis");
    const auto before = document.checkpoint();
    const auto slotsBefore = annotationSlots(document);
    const auto pixels = document.image();
    const auto exported = rendered(document.exportSource());
    require(rendered(document.exportSource()).cacheKey() == exported.cacheKey(),
            "repeated annotated exports reuse the rendered, rotated image");
    require(
        exported.size() == document.projection().size && exported.pixelColor(0, 0).alpha() == 0 &&
            exported.pixelColor(document.projection().pixelsToOutput.map(QPointF(19, 5)).toPoint())
                    .red() > 240,
        "export rotates editable content once and preserves transparent corners");
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.rasterizeRequest(),
                                                                 [] { return true; })) ==
                    SnowCanvasImageEditResult::Failed &&
                document.checkpoint() == before,
            "cancellation is atomic");
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.rasterizeRequest())) ==
                    SnowCanvasImageEditResult::Applied &&
                document.image() == exported && !document.hasTransform() &&
                !document.runtime().hasDocumentContent() && !document.canRasterize(),
            "Rasterize bakes the exported scene and clears the editable layers");
    const auto flattened = document.checkpoint();
    require(document.undo() && document.checkpoint() == before && document.image() == pixels &&
                annotationSlots(document) == slotsBefore && document.transform().angle() == 60,
            "undo restores the exact editable scene and angle");
    require(document.undo() && document.image().size() == QSize(24, 32) && document.undo() &&
                document.transform().angle() == 30 && document.undo() && document.undo() &&
                document.checkpoint() == original,
            "all history before rasterization is still available");
    require(document.redo() && document.redo() && document.redo() && document.redo() &&
                document.redo() && document.checkpoint() == flattened &&
                document.image() == exported,
            "redo reuses the identical flattened pixels");
    require(document.undo(), "undo Rasterize again");
    angle(document, -42);
    require(!document.redo() && !document.runtime().canRedo() &&
                annotationSlots(document).size() == 1,
            "a new angle branches from the restored drawing");
}

void transformExteriorContextOnce() {
    auto original = source();
    QImage donor(64, 48, QImage::Format_ARGB32);
    donor.fill(Qt::white);
    donor.setPixelColor(1, 2, Qt::red);
    original.samplingSources.append({donor, QRectF(-16, 0, 64, 48), {}, false});
    ImageEditingDocument document;
    require(document.load(original), "open exterior sampling sources");
    const auto before = document.baseImageSources();
    transform(document, Transform::RotateClockwise);
    const auto after = document.baseImageSources();
    require(before.size() == 5 && after.size() == 5 &&
                after.first().image.pixelColor(45, 1) == QColor(Qt::red),
            "the donor pixels rotate with their four exterior regions");
    const QTransform map(0, 1, -1, 0, 28, 20);
    for (qsizetype i = 0; i < 4; ++i) {
        require(after[i].image.cacheKey() == after.first().image.cacheKey() &&
                    after[i].canvasRect == map.mapRect(before[i].canvasRect) &&
                    after[i].coverage == map.mapRect(before[i].coverage) &&
                    !after[i].coverage.intersects(document.bounds()) && !after[i].smartEraseSource,
                "shared sampling pixels, coverage and donor eligibility remain consistent");
    }
    require(document.undo() && document.baseImageSources().first().image == donor,
            "undo restores the native exterior pixels");
}

void rasterizationResetsSamplingWhenPixelsAreShared() {
    auto input = source();
    restrictImageEditingSource(input, input.canvasRect.adjusted(4, 0, 0, 0));
    for (const auto operation : {Transform::RotateClockwise, Transform::FlipHorizontal}) {
        ImageEditingDocument document;
        require(document.load(input), "load a cropped image with exterior sampling pixels");
        transform(document, operation);
        const auto sources = document.baseImageSources();
        require(sources.size() == 2, "the oriented image retains one exterior donor");
        const auto pixels = document.image().cacheKey();
        require(document.applyEdit(ImageEditingDocument::prepareEdit(
                    document.rasterizeRequest())) == SnowCanvasImageEditResult::Applied &&
                    document.image().cacheKey() == pixels,
                "rasterizing an exact orientation shares the already transformed pixels");
        const auto checkFlattened = [&] {
            const auto active = document.baseImageSources();
            require(active.size() == 1 &&
                        active.first().image.cacheKey() == document.image().cacheKey() &&
                        document.snapshot().samplingSources.size() == 1,
                    "only flattened pixels are available to canvas and export sampling");
        };
        checkFlattened();
        require(document.undo(), "undo rasterization with shared pixels");
        const auto restored = document.baseImageSources();
        require(restored.size() == 2 &&
                    restored.first().image.cacheKey() == sources.first().image.cacheKey() &&
                    restored.first().coverage == sources.first().coverage,
                "undo restores the oriented donor and its coverage");
        require(document.redo(), "redo rasterization with shared pixels");
        checkFlattened();
        transform(document, Transform::RotateClockwise);
        require(document.undo(), "return to the flattened image after another turn");
        checkFlattened();
    }
}

void transformRestrictedMonochromeSource() {
    for (const auto format : {QImage::Format_Mono, QImage::Format_MonoLSB}) {
        ImageEditingSource original;
        original.image = QImage(37, 23, format);
        original.image.setColorTable({qRgb(25, 58, 70), qRgb(186, 197, 208)});
        original.image.fill(0);
        original.image.setPixel(1, 2, 1);
        original.image.setPixel(14, 9, 1);
        original.canvasRect = original.image.rect();
        const auto donor = original.image;
        restrictImageEditingSource(original, QRectF(4, 5, 20, 10));
        ImageEditingDocument document;
        require(document.load(original), "load a restricted monochrome image");
        transform(document, Transform::RotateClockwise);
        const auto sources = document.baseImageSources();
        require(sources.size() == 5, "the crop retains all four exterior sampling regions");
        const auto& rotated = sources.first().image;
        require(rotated.size() == donor.size().transposed() && rotated.format() == format &&
                    rotated.colorTable() == donor.colorTable() && rotated.pixelIndex(20, 1) == 1 &&
                    document.image() == original.image.transformed(QTransform().rotate(90)),
                "the visible image and packed sampling pixels rotate together");
        require(document.undo() && document.image() == original.image &&
                    document.baseImageSources().first().image == donor && !document.dirty(),
                "undo restores the restricted image and original monochrome sampling pixels");
    }
}

void expansionKeepsMosaicCoverageInExport(bool solid) {
    for (const auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
        ImageEditingSource original;
        const bool rows = axis == ImageStripAxis::Rows;
        const QPoint marker = rows ? QPoint(20, 55) : QPoint(55, 20);
        original.image =
            QImage(rows ? QSize(40, 100) : QSize(100, 40), QImage::Format_ARGB32_Premultiplied);
        original.image.fill(Qt::white);
        original.image.setPixelColor(marker, Qt::black);
        original.canvasRect = QRectF(QPointF{}, original.image.size());
        ImageEditingDocument document;
        require(document.load(original), "open mosaic fixture");
        const auto result = document.runtime().applyAnnotationTransaction(
            QByteArrayLiteral(
                R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":)") +
            (rows ? "[10,40,20,20]" : "[40,10,20,20]") +
            R"(,"style":{"filter":"mosaic","strength":1.0}}]})");
        require(!result.isEmpty(), "mask the source pixel");
        if (solid) {
            const auto id = QJsonDocument::fromJson(result)
                                .object()
                                .value(QStringLiteral("created_element_ids"))
                                .toArray()
                                .first()
                                .toObject();
            SnowCanvasRuntimeEditor editor(document.runtime());
            SnowCanvasFilterStyle style;
            style.solidFill = true;
            style.solidFillColor = Qt::white;
            require(
                editor.select(
                    static_cast<quint32>(id.value(QStringLiteral("index")).toInteger()),
                    static_cast<quint32>(id.value(QStringLiteral("generation")).toInteger())) &&
                    editor.setFilterStyleFromToolbar(style, SnowCanvasFilterStylePropertyType |
                                                                SnowCanvasFilterStylePropertyColor),
                "apply an opaque solid mask");
        }
        const auto before = rendered(document.exportSource());
        require(qGray(before.pixel(marker)) > 200, "the source pixel is concealed");
        const ImageEditingStrip edit{axis, 50, 20};
        require(document.applyEdit(ImageEditingDocument::prepareEdit(
                    document.stripRequest(edit))) == SnowCanvasImageEditResult::Applied,
                "insert through the mosaic");
        const QPoint moved = marker + (rows ? QPoint(0, 20) : QPoint(20, 0));
        const auto after = rendered(document.exportSource());
        require(document.image().pixelColor(moved) == Qt::black && qGray(after.pixel(moved)) > 200,
                "the exported mosaic still covers the displaced source pixel");
        require(document.undo() && rendered(document.exportSource()) == before && document.redo() &&
                    rendered(document.exportSource()) == after,
                "undo and redo restore the exact masked exports");
        transform(document, Transform::RotateClockwise);
        const QPoint rotatedMarker(after.height() - 1 - moved.y(), moved.x());
        const auto rotated = rendered(document.exportSource());
        require(document.image().pixelColor(rotatedMarker) == Qt::black &&
                    qGray(rotated.pixel(rotatedMarker)) > 200 && document.undo() &&
                    rendered(document.exportSource()) == after,
                "rotation and undo keep the marker masked");
    }
}

void exportsShareOnlyUnchangedImmutablePixels() {
    ImageEditingDocument document;
    const auto original = source();
    require(document.load(original), "reusable export fixture opens");
    require(rendered(document.exportSource()) == document.image(),
            "image-only export preserves original pixels and alpha");
    require(
        !document.runtime()
             .applyAnnotationTransaction(QByteArrayLiteral(
                 R"({"version":1,"operations":[{"type":"rectangle","bounds":[0,16,8,4],"style":{"fill":[255,0,0,255]}}]})"))
             .isEmpty(),
        "reusable export fixture adds an annotation");
    const auto frozen = document.exportSource();
    const auto first = rendered(frozen);
    document.markExported(document.checkpoint());
    const auto repeated = rendered(document.exportSource());
    require(first.cacheKey() == repeated.cacheKey(),
            "separate unchanged-content exports share the same rendered raster");
    const auto saved = document.checkpoint();
    const auto bytes = document.runtime().documentCheckpoint();
    require(!bytes.isEmpty() && bytes.isDetached(),
            "the editor and runtime retain no serialized copy for save comparisons");
    document.releaseDerivedCaches();
    document.releaseDerivedCaches();
    require(document.checkpoint() == saved && !document.dirty() && rendered(frozen) == first,
            "cache eviction preserves the saved revision and submitted export pixels");
    const auto rebuilt = rendered(document.exportSource());
    require(rebuilt == first && rebuilt.cacheKey() != first.cacheKey(),
            "the next export rebuilds the released raster with identical pixels");
    auto cancelled = std::make_shared<ScreenshotExportArtifact>(document.exportSource());
    cancelled->cancel();
    require(rendered(document.exportSource()) == first,
            "cancelling an export cannot poison another consumer of cached pixels");
    require(document.crop(ImageEditingDocument::CropAxis::Columns, 2, 6),
            "reusable export fixture crops columns");
    const auto edited = document.checkpoint();
    document.releaseDerivedCaches();
    require(document.dirty() && document.checkpoint() == edited && edited != saved,
            "eviction keeps unsaved edits dirty");
    require(rendered(document.exportSource()).size() == document.image().size() &&
                rendered(frozen) == first,
            "a crop invalidates current output while in-flight snapshots retain their pixels");
    require(document.undo() && !document.dirty() && rendered(document.exportSource()) == first,
            "undo re-renders the correct complete content");
}
} // namespace
void runImageEditingDocumentTests() {
    rejectedReplacementPreservesDocument();
    historicalEditsDoNotLimitContentOperations();
    samplingContextDoesNotRevealOriginalPixelsAfterCrop();
    expandedBoundsExcludeOriginalSamplingDonors();
    cropHistoryPreservesPixelsAndCancellation();
    cropEffectsPreserveGeometryAndHistory();
    coloredGapsStayInsideTheScreenshot();
    cropOutlineFollowsRetainedPixels();
    simpleCropFramesMatchPathCoverage();
    longCropBandsKeepTheirPhase(4160);
    longCropBandsKeepTheirPhase(8320);
    uniformCropPiecesRespectFillRules();
    longCropCrossingsMatchSerialTiles();
    cropChunkFailuresRejectPartialResults();
    cropIntersectionsAndConversions();
    transparentCrossingsNeverAddOpacity();
    transparentCropKeepsEarlierGapColors();
    largeStripCopiesMatchNativePixels();
    cropHistoryTracksOnlySurvivingPixels();
    clippedCropIntersectionsMatchWholeImage();
    transformsRespectPixelAndCanvasCoordinates();
    largeReplacedImagesReleaseOffTheOwnerThread();
    orientationsRestoreExactAnnotatedCheckpoints();
    quarterTurnMasksRemainEditable();
    transformsShareHistoryWithDrawingsAndStrips();
    turnsSnapInTheRequestedDirection();
    orientationBoundariesAndMirrors();
    editPlansFollowTheSameAxesInBothDirections();
    tiltedSnapshotsRetainTheirTransform();
    oversizedRotationFailsBeforeRendering();
    tiltedExportReservesPeakAndRetainsOnlyOutput();
    rasterizedHistoryOwnsItsPixels();
    rasterizeTiltedGrayscale();
    rasterizeTiltedComposition();
    transformExteriorContextOnce();
    rasterizationResetsSamplingWhenPixelsAreShared();
    transformRestrictedMonochromeSource();
    stripEditsMoveWholeAnnotations();
    expansionKeepsNativePixelsAndRejectsStaleWork();
    contentCheckpointsFollowReplacementAndSavedRevisions();
    expansionKeepsMosaicCoverageInExport(false);
    expansionKeepsMosaicCoverageInExport(true);
    exportsShareOnlyUnchangedImmutablePixels();
}
