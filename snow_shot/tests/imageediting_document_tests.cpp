// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/imageeditingmode.h"
#include <QApplication>
#include <QColorSpace>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>
#include <cmath>
#include <stdexcept>

namespace {
using namespace snow_shot::presentation;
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
    require(document.applyStrip(ImageEditingDocument::prepareStrip(
                document.stripRequest(strip, QPoint(2, 22)))) == SnowCanvasStripResult::Applied,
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
        require(!document.applyHistoryTransition(document.historyTransition(false)) &&
                    document.image() == cropped && document.checkpoint() == edited,
                "unprepared raster history cannot advance the engine stack");
        for (int round = 0; round < 3; ++round) {
            for (const bool redo : {false, true}) {
                const auto before = document.image();
                auto cancelled = document.historyTransition(redo);
                ImageEditingDocument::prepareHistoryTransition(cancelled, [] { return true; });
                require(!document.applyHistoryTransition(std::move(cancelled)) &&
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
        require(document.applyStrip(ImageEditingDocument::prepareStrip(
                    document.stripRequest(strip, QPoint(8, 9)))) == SnowCanvasStripResult::Applied,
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
                ImageEditingDocument::prepareStrip(document.stripRequest(strip, sample));
            require(document.load(original) &&
                        document.applyStrip(prepared) != SnowCanvasStripResult::Applied &&
                        !document.dirty(),
                    "a replacement using the same image rejects the old worker result");

            const auto request = document.stripRequest(strip, sample);
            require(document.applyStrip(ImageEditingDocument::prepareStrip(
                        request, [] { return true; })) != SnowCanvasStripResult::Applied &&
                        !document.dirty(),
                    "cancelled expansion has no content or history effect");
            require(document.applyStrip(ImageEditingDocument::prepareStrip(request)) ==
                        SnowCanvasStripResult::Applied,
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
                    const QPoint sourcePixel = coord < extent ? QPoint(x, y) : request.sample;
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
        require(document.applyStrip(ImageEditingDocument::prepareStrip(
                    document.stripRequest(edit))) == SnowCanvasStripResult::Applied,
                "insert through the mosaic");
        const QPoint moved = marker + (rows ? QPoint(0, 20) : QPoint(20, 0));
        const auto after = rendered(document.exportSource());
        require(document.image().pixelColor(moved) == Qt::black && qGray(after.pixel(moved)) > 200,
                "the exported mosaic still covers the displaced source pixel");
        require(document.undo() && rendered(document.exportSource()) == before && document.redo() &&
                    rendered(document.exportSource()) == after,
                "undo and redo restore the exact masked exports");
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
    stripEditsMoveWholeAnnotations();
    expansionKeepsNativePixelsAndRejectsStaleWork();
    contentCheckpointsFollowReplacementAndSavedRevisions();
    expansionKeepsMosaicCoverageInExport(false);
    expansionKeepsMosaicCoverageInExport(true);
    exportsShareOnlyUnchangedImmutablePixels();
}
