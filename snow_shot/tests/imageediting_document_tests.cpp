// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/imageeditingmode.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include <QApplication>
#include <QColorSpace>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QThread>
#include <chrono>
#include <cmath>
#include <future>
#include <memory>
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
            require(paintCropEdge(whole, {}, edge, history), "paint the entire crossing");
        // Tile boundaries cut across old and new bands, including the expanded region.
        for (int y = 0; y < image.height(); y += 11) {
            for (int x = 0; x < image.width(); x += 7) {
                const auto bounds = QRect(x, y, 7, 11).intersected(image.rect());
                auto tile = image.copy(bounds);
                for (const auto& edge : plan.edges)
                    require(paintCropEdge(tile, bounds.topLeft(), edge, history),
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
          QImage::Format_BGR888, QImage::Format_Grayscale8, QImage::Format_Grayscale16}) {
        auto original = source();
        original.image = pattern.convertToFormat(format);
        original.image.setColorSpace(QColorSpace::SRgb);
        original.canvasRect = original.image.rect();
        for (auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
            ImageEditingDocument document;
            require(document.load(original), "open padded strip copy fixture");
            const ImageEditingStrip strip{
                axis, 287, -73, {ImageCropEffect::Style::TornPaper, 26}, 697};
            const auto plan = ImageStripPlan::make(strip, original.image);
            if (format == QImage::Format_RGB888 || format == QImage::Format_BGR888 ||
                format == QImage::Format_Grayscale8) {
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
                require(paintCropEdge(whole, {}, edge, {}), "paint full reference image");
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
    cropIntersectionsAndConversions();
    transparentCropKeepsEarlierGapColors();
    largeStripCopiesMatchNativePixels();
    cropHistoryTracksOnlySurvivingPixels();
    clippedCropIntersectionsMatchWholeImage();
    transformsRespectPixelAndCanvasCoordinates();
    largeReplacedImagesReleaseOffTheOwnerThread();
    orientationsRestoreExactAnnotatedCheckpoints();
    quarterTurnMasksRemainEditable();
    transformsShareHistoryWithDrawingsAndStrips();
    transformExteriorContextOnce();
    transformRestrictedMonochromeSource();
    stripEditsMoveWholeAnnotations();
    expansionKeepsNativePixelsAndRejectsStaleWork();
    contentCheckpointsFollowReplacementAndSavedRevisions();
    expansionKeepsMosaicCoverageInExport(false);
    expansionKeepsMosaicCoverageInExport(true);
    exportsShareOnlyUnchangedImmutablePixels();
}
