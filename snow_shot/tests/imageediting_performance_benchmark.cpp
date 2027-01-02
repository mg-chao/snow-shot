// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingwindow.h"
#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/presentation/imageeditingcanvas.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_canvas_renderer.h"
#include "../src/presentation/imageediting/imagecropcoverage_p.h"
#include "../../test-support/memorysnapshot.h"
#include <QApplication>
#include <QFontDatabase>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>
#include <QWheelEvent>
#include <QMouseEvent>
#include <iostream>
#include <stdexcept>
#include <algorithm>
#include <array>
#include <utility>

using namespace snow_shot::presentation;
using snow_shot::ImageCropEffect;
namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
double milliseconds(const QElapsedTimer& timer) {
    return double(timer.nsecsElapsed()) / 1e6;
}
constexpr quint32 cropSeed = 697;
enum class Blur { None, Distant, Centered };
struct CropFixture {
    QSize size;
    ImageStripAxis axis;
    int prior = 0;
    int depth = 100;
    QColor previousGap = Qt::transparent;
    QColor gap = Qt::transparent;
    QImage::Format format = QImage::Format_ARGB32_Premultiplied;
    bool framed = false;
    bool parallel = false;
    int holes = 0;

    ImageStripAxis priorAxis() const {
        if (parallel)
            return axis;
        return axis == ImageStripAxis::Rows ? ImageStripAxis::Columns : ImageStripAxis::Rows;
    }
    ImageCropEffect effect() const {
        return {ImageCropEffect::Style::TornPaper, depth, gap};
    }
    void open(ImageEditingDocument& document) const {
        const bool priorRows = priorAxis() == ImageStripAxis::Rows;
        ImageEditingSource source;
        source.image = QImage(size + (priorRows ? QSize(0, prior) : QSize(prior, 0)), format);
        source.image.fill(QColor(230, 240, 250, 160));
        source.canvasRect = QRectF(QPointF(), source.image.size());
        if (framed)
            source.borderAppearance = snow_shot::ImageFrame{
                source.image.size(), source.canvasRect.adjusted(28, 20, -32, -40), 24, true, {}};
        if (holes && source.borderAppearance) {
            auto& frame = *source.borderAppearance;
            const auto rect = frame.contentRect;
            QPainterPath path;
            path.addRoundedRect(QRectF(QPointF(), rect.size()), 24, 24);
            for (int i = 0; i < holes; ++i)
                path.addEllipse(QPointF(rect.width() / 2, (i + 1) * rect.height() / (holes + 1)),
                                20, 5);
            frame.region = ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Curve);
            frame.cornerRadius = 0;
        }
        require(document.load(source), "crop benchmark opens");
        for (int i = 0; i < prior; ++i) {
            ImageEditingStrip strip{priorAxis(),
                                    (i + 1) * imageStripExtent(priorAxis(), size) / (prior + 1),
                                    -1,
                                    {ImageCropEffect::Style::Wave, depth, previousGap}};
            require(document.applyEdit(ImageEditingDocument::prepareEdit(
                        document.stripRequest(strip))) == SnowCanvasImageEditResult::Applied,
                    "apply preceding cut");
        }
        require(document.image().size() == size, "same benchmark size");
    }
    QJsonObject description() const {
        const bool rows = axis == ImageStripAxis::Rows;
        return {{QStringLiteral("prior_row_cuts"), priorAxis() == ImageStripAxis::Rows ? prior : 0},
                {QStringLiteral("prior_column_cuts"),
                 priorAxis() == ImageStripAxis::Columns ? prior : 0},
                {QStringLiteral("holes"), holes},
                {QStringLiteral("axis"), rows ? QStringLiteral("rows") : QStringLiteral("columns")},
                {QStringLiteral("width"), size.width()},
                {QStringLiteral("height"), size.height()},
                {QStringLiteral("effect_px"), depth},
                {QStringLiteral("format"), int(format)},
                {QStringLiteral("prior_gap"), previousGap.name(QColor::HexArgb)},
                {QStringLiteral("gap"), gap.name(QColor::HexArgb)},
                {QStringLiteral("framed"), framed},
                {QStringLiteral("seed"), int(cropSeed)}};
    }
};

// Measure the first event pass after publishing the new raster separately from
// drag and preparation. A paint event confirms the canvas consumed the edit.
void measureCropRepaint(const CropFixture& fixture, ImageEditingDocument& document,
                        ImageEditingCanvas& canvas, QJsonObject& result) {
    struct PaintMonitor : QObject {
        bool painted = false;
        bool eventFilter(QObject*, QEvent* event) override {
            painted |= event->type() == QEvent::Paint;
            return false;
        }
    } monitor;
    canvas.installEventFilter(&monitor);
    const int extent = imageStripExtent(fixture.axis, fixture.size);
    const ImageEditingStrip strip{fixture.axis, extent / 3, -extent / 6, fixture.effect(),
                                  cropSeed};
    std::vector<double> paints;
    for (int pass = 0; pass <= 5; ++pass) {
        QApplication::processEvents();
        document.waitForRasterReleaseForTesting();
        auto edit = ImageEditingDocument::prepareEdit(document.stripRequest(strip));
        require(document.applyEdit(std::move(edit)) == SnowCanvasImageEditResult::Applied,
                "publish the crop before measuring paint");
        monitor.painted = false;
        QElapsedTimer timer;
        timer.start();
        QApplication::processEvents();
        if (pass)
            paints.push_back(milliseconds(timer));
        require(monitor.painted, "the committed image reached a paint event");
        const auto& diagnostics = snow_canvas_renderer::filterRenderDiagnosticsForCurrentThread();
        result.insert(QStringLiteral("reference_pixels"),
                      qint64(diagnostics.referenceSceneUpdatedPixels));
        result.insert(QStringLiteral("filter_scratch_pixels"),
                      qint64(diagnostics.totalWorkingPixelCount));
        require(document.undo(), "restore the image for the next repaint");
    }
    std::ranges::sort(paints);
    result.insert(QStringLiteral("commit_repaint_p50_ms"), paints[paints.size() / 2]);
}

QJsonObject measureCropPreview(const CropFixture& fixture, Blur blur = Blur::None) {
    const auto size = fixture.size;
    const bool rows = fixture.axis == ImageStripAxis::Rows;
    ImageEditingDocument document;
    fixture.open(document);
    if (blur != Blur::None) {
        const auto bounds = blur == Blur::Centered ? QJsonArray{size.width() / 2 - 400,
                                                                size.height() / 2 - 300, 800, 600}
                                                   : QJsonArray{0, 0, 800, 600};
        const QJsonObject style{{QStringLiteral("filter"), QStringLiteral("gaussian_blur")},
                                {QStringLiteral("strength"), 0.5}};
        const QJsonObject op{{QStringLiteral("type"), QStringLiteral("rectangle_filter")},
                             {QStringLiteral("bounds"), bounds},
                             {QStringLiteral("style"), style}};
        const QJsonObject transaction{{QStringLiteral("version"), 1},
                                      {QStringLiteral("operations"), QJsonArray{op}}};
        require(!document.runtime()
                     .applyAnnotationTransaction(
                         QJsonDocument(transaction).toJson(QJsonDocument::Compact))
                     .isEmpty(),
                "crop filter fixture");
    }
    ImageEditingCanvas canvas(document);
    canvas.resize(1280, 800);
    canvas.setMode(rows ? ImageEditingMode::CropRows : ImageEditingMode::CropColumns);
    canvas.setCropEffect(fixture.effect());
    canvas.show();
    canvas.fit();
    QApplication::processEvents();
    const auto move = [&](double fraction, bool press) {
        const auto view = canvas.canvasToViewTransform().map(QPointF(
            size.width() * (rows ? 0.5 : fraction), size.height() * (rows ? fraction : 0.5)));
        QMouseEvent event(press ? QEvent::MouseButtonPress : QEvent::MouseMove, view,
                          canvas.mapToGlobal(view), press ? Qt::LeftButton : Qt::NoButton,
                          Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &event);
        QApplication::processEvents();
    };
    move(0.4, true);
    canvas.setStripDragSeedForTesting(cropSeed);
    move(0.42, false);
    require(canvas.stripDragActive(), "crop benchmark starts a real drag");
    const auto before = snow::test_support::memorySnapshot();
    QElapsedTimer timer;
    std::vector<double> frames;
    cropMaskCounters = {};
    for (int i = 0; i < 40; ++i) {
        timer.start();
        move(0.43 + i * 0.004, false);
        frames.push_back(milliseconds(timer));
    }
    const auto after = snow::test_support::memorySnapshot();
    require(canvas.cancelDrag(), "crop preview remains active until cancellation");
    std::sort(frames.begin(), frames.end());
    auto result = fixture.description();
    result.insert(QStringLiteral("filtered"), blur != Blur::None);
    result.insert(QStringLiteral("centered_blur"), blur == Blur::Centered);
    result.insert(QStringLiteral("mask_builds"), cropMaskCounters.builds);
    result.insert(QStringLiteral("mask_hits"), cropMaskCounters.hits);
    result.insert(QStringLiteral("drag_p50_ms"), frames[20]);
    result.insert(QStringLiteral("drag_p95_ms"), frames[37]);
    result.insert(QStringLiteral("peak_resident_bytes"), qint64(after.peakResidentBytes));
    result.insert(QStringLiteral("drag_private_bytes_delta"),
                  qint64(after.footprintBytes) - qint64(before.footprintBytes));
    if (blur != Blur::None || (!fixture.prior && !fixture.framed && fixture.gap == Qt::transparent))
        measureCropRepaint(fixture, document, canvas, result);
    return result;
}

QJsonObject measureCropCommit(const CropFixture& fixture) {
    ImageEditingDocument document;
    fixture.open(document);
    const int extent = imageStripExtent(fixture.axis, fixture.size);
    const ImageEditingStrip strip{fixture.axis, extent / 3, -extent / 6, fixture.effect(),
                                  cropSeed};
    const auto original = document.image();
    auto result = fixture.description();
    result.insert(QStringLiteral("working_bytes"), document.stripRequest(strip).workingBytes());
    std::vector<double> commit, undo, redo;
    // Pass zero warms all three transitions and still checks the full round trip.
    constexpr int sampleCount = 9;
    for (int pass = 0; pass <= sampleCount; ++pass) {
        const auto measure = [&](auto& samples, auto action) {
            // Exclude the previous raster's release while keeping the copy workers warm.
            document.waitForRasterReleaseForTesting();
            QElapsedTimer timer;
            timer.start();
            require(action(), "crop history transition");
            if (pass > 0)
                samples.push_back(milliseconds(timer));
        };
        measure(commit, [&] {
            return document.applyEdit(ImageEditingDocument::prepareEdit(
                       document.stripRequest(strip))) == SnowCanvasImageEditResult::Applied;
        });
        const auto cropped = document.image();
        measure(undo, [&] { return document.undo(); });
        require(document.image() == original, "crop undo restores every pixel");
        measure(redo, [&] { return document.redo(); });
        require(document.image() == cropped && document.undo(), "crop redo restores every pixel");
    }
    document.waitForRasterReleaseForTesting();
    const auto median = [](auto& samples) {
        std::ranges::sort(samples);
        return samples[samples.size() / 2];
    };
    result.insert(QStringLiteral("commit_p50_ms"), median(commit));
    result.insert(QStringLiteral("undo_p50_ms"), median(undo));
    result.insert(QStringLiteral("redo_p50_ms"), median(redo));
    return result;
}

QJsonObject measureExpansion(const QString& name, QSize size, ImageStripAxis axis) {
    ImageEditingSource source;
    source.image = QImage(size, QImage::Format_ARGB32_Premultiplied);
    source.image.fill(QColor(230, 240, 250, 160));
    source.canvasRect = QRectF(QPointF(), size);
    ImageEditingDocument document;
    require(document.load(source), "expansion benchmark image opens");
    const int extent = imageStripExtent(axis, size);
    const ImageEditingStrip strip{axis, extent / 3, extent / 6};

    constexpr int repetitions = 5;
    double expandMs = 0;
    double undoMs = 0;
    double redoMs = 0;
    QElapsedTimer timer;
    for (int pass = 0; pass < repetitions; ++pass) {
        timer.start();
        require(document.applyEdit(ImageEditingDocument::prepareEdit(
                    document.stripRequest(strip, QPoint(size.width() / 2, size.height() / 2)))) ==
                    SnowCanvasImageEditResult::Applied,
                "prepare and commit an expansion");
        expandMs += milliseconds(timer);
        timer.restart();
        require(document.undo(), "undo an expansion");
        undoMs += milliseconds(timer);
        timer.restart();
        require(document.redo(), "redo an expansion");
        redoMs += milliseconds(timer);
        require(imageStripExtent(strip.axis, document.image().size()) == extent + strip.length() &&
                    document.undo() && document.image().size() == size,
                "expansion benchmark round-trips dimensions");
    }
    return {
        {QStringLiteral("fixture"), name},
        {QStringLiteral("axis"), strip.rows() ? QStringLiteral("rows") : QStringLiteral("columns")},
        {QStringLiteral("expand_mean_ms"), expandMs / repetitions},
        {QStringLiteral("undo_mean_ms"), undoMs / repetitions},
        {QStringLiteral("redo_mean_ms"), redoMs / repetitions}};
}

void addAnnotations(SnowCanvasRuntime& runtime, QSize size, int count, int strokePoints = 0) {
    QJsonArray operations;
    for (int i = 0; i < count; ++i) {
        if (strokePoints) {
            QJsonArray points;
            for (int k = 0; k < strokePoints; ++k)
                points.append(QJsonArray{k % 1000, i * 2 + (k % 13)});
            operations.append(QJsonObject{{QStringLiteral("type"), QStringLiteral("freehand")},
                                          {QStringLiteral("points"), points}});
        } else {
            operations.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("rectangle")},
                {QStringLiteral("bounds"), QJsonArray{(i * 31) % (size.width() - 100),
                                                      (i * 53) % (size.height() - 100), 80, 50}}});
        }
        if (operations.size() == (strokePoints ? 8 : 100) || i + 1 == count) {
            const auto payload =
                QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                          {QStringLiteral("operations"), operations}})
                    .toJson(QJsonDocument::Compact);
            require(!runtime.applyAnnotationTransaction(payload).isEmpty(), "annotation fixture");
            operations = {};
        }
    }
}

void measureAngleTransitions(ImageEditingDocument& document, QJsonObject& result) {
    const auto measure = [&](const QString& key, auto operation) {
        document.waitForRasterReleaseForTesting();
        QElapsedTimer timer;
        timer.start();
        require(operation(), "angle transition succeeds");
        result.insert(key, milliseconds(timer));
    };
    const auto commit = [&](int angle) {
        return document.applyEdit(ImageEditingDocument::prepareEdit(
                   document.angleRequest(angle))) == SnowCanvasImageEditResult::Applied;
    };
    const auto pixels = document.image().cacheKey();
    measure(QStringLiteral("tilt_commit_ms"), [&] { return commit(45); });
    measure(QStringLiteral("tilt_undo_ms"), [&] { return document.undo(); });
    measure(QStringLiteral("tilt_redo_ms"), [&] { return document.redo(); });
    require(document.image().cacheKey() == pixels, "tilt history reuses the original storage");
    measure(QStringLiteral("cross_45_to_46_ms"), [&] { return commit(46); });
    measure(QStringLiteral("cross_46_to_45_undo_ms"), [&] { return document.undo(); });
    require(document.transform().angle() == 45, "undo restores the boundary angle");
}

void measureRepeatedExports(ImageEditingDocument& document, QJsonObject& result) {
    const auto exportImage = [&](const QString& key) {
        QObject receiver;
        QElapsedTimer timer;
        timer.start();
        ScreenshotExportArtifact artifact(document.exportSource());
        std::optional<ScreenshotExportImageResult> output;
        require(artifact.requestImage(&receiver, [&](auto value) { output = std::move(value); }),
                "start tilted export");
        while (!output && timer.elapsed() < 60000) {
            QApplication::processEvents();
            QThread::yieldCurrentThread();
        }
        require(output && output->succeeded(), "complete tilted export");
        result.insert(key, milliseconds(timer));
        require(output->image.size() == document.projection().size, "projected export size");
        // Release the consumer's image between requests. Only the editor cache
        // should retain the first result, particularly for the tall fixture.
        return output->image.cacheKey();
    };
    const auto first = exportImage(QStringLiteral("first_export_ms"));
    const auto second = exportImage(QStringLiteral("repeat_export_ms"));
    result.insert(QStringLiteral("export_reused_pixels"), first == second);
}

double measureTiltedSnapping(ImageEditingCanvas& canvas, ImageEditingDocument& document) {
    canvas.setMode(ImageEditingMode::Draw);
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "select the rectangle tool");
    canvas.fit();
    QApplication::processEvents();
    const auto before = document.runtime().documentRevision();
    const auto start =
        canvas.canvasToViewTransform().map(document.bounds().bottomRight() - QPointF(5, 5));
    const auto send = [&](QEvent::Type type, QPointF point) {
        const bool move = type == QEvent::MouseMove;
        QMouseEvent event(type, point, canvas.mapToGlobal(point),
                          move ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonPress ? Qt::NoModifier : Qt::ControlModifier);
        QApplication::sendEvent(&canvas, &event);
    };
    send(QEvent::MouseButtonPress, start);
    std::array<double, 40> samples;
    auto point = start;
    for (auto& sample : samples) {
        point -= QPointF(1, 5);
        QElapsedTimer timer;
        timer.start();
        send(QEvent::MouseMove, point);
        sample = milliseconds(timer);
        QApplication::processEvents();
    }
    send(QEvent::MouseButtonRelease, point);
    require(document.runtime().documentRevision() != before, "snapped drag commits a shape");
    std::ranges::sort(samples);
    return samples[37];
}

QJsonObject measureAngleEditing(const QString& name, QSize size, int count = 0) {
    ImageEditingDocument document;
    ImageEditingCanvas canvas(document);
    canvas.resize(1280, 800);
    canvas.show();
    ImageEditingSource source;
    source.image = QImage(size, QImage::Format_ARGB32_Premultiplied);
    source.image.fill(QColor(230, 240, 250, 160));
    source.canvasRect = QRectF(QPointF(), size);
    require(document.load(source), "angle benchmark opens");
    addAnnotations(document.runtime(), size, count);
    canvas.fit();
    QApplication::processEvents();
    const auto initial = document.checkpoint();
    const auto sourceKey = document.image().cacheKey();
    const auto initialState = document.baseState();
    const auto before = snow::test_support::memorySnapshot();
    QElapsedTimer timer;
    std::vector<double> inputs, frames;
    for (int i = 1; i <= 40; ++i) {
        timer.start();
        canvas.previewAngle(i * 3 / 2);
        inputs.push_back(milliseconds(timer));
        QApplication::processEvents();
        frames.push_back(milliseconds(timer));
        require(document.image().cacheKey() == sourceKey && document.baseState() == initialState,
                "preview shares the source and leaves history alone");
    }
    const auto preview = snow::test_support::memorySnapshot();
    std::sort(frames.begin(), frames.end());
    std::sort(inputs.begin(), inputs.end());
    require(document.checkpoint() == initial, "preview does not change the drawing");
    canvas.previewAngle(15);
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.angleRequest(15))) ==
                SnowCanvasImageEditResult::Applied,
            "commit angle");
    canvas.previewAngle(std::nullopt);
    const auto tilted = document.checkpoint();
    const auto reserved = imageStitchingResourceUsage().reservedBytes;
    timer.start();
    auto request = document.rasterizeRequest();
    const auto capture = milliseconds(timer);
    auto edit = ImageEditingDocument::prepareEdit(std::move(request));
    const auto prepared = milliseconds(timer);
    require(document.applyEdit(std::move(edit)) == SnowCanvasImageEditResult::Applied,
            "rasterize projected image");
    const auto applied = milliseconds(timer);
    require(document.undo() && document.checkpoint() == tilted && document.redo(),
            "restore the tilted drawing and redo rasterization");
    document.waitForRasterReleaseForTesting();
    const auto after = snow::test_support::memorySnapshot();
    const auto retained = imageStitchingResourceUsage().reservedBytes - reserved;
    require(retained == document.image().sizeInBytes(),
            "the flattened raster has exactly one lease");
    QJsonObject result{{QStringLiteral("fixture"), name},
                       {QStringLiteral("rasterize_retained_bytes"), retained},
                       {QStringLiteral("input_p95_ms"), inputs[37]},
                       {QStringLiteral("frame_p50_ms"), frames[19]},
                       {QStringLiteral("frame_p95_ms"), frames[37]},
                       {QStringLiteral("preview_private_bytes_delta"),
                        qint64(preview.footprintBytes) - qint64(before.footprintBytes)},
                       {QStringLiteral("rasterize_owner_ms"), capture + applied - prepared},
                       {QStringLiteral("rasterize_prepare_ms"), prepared - capture},
                       {QStringLiteral("peak_resident_bytes"), qint64(after.peakResidentBytes)},
                       {QStringLiteral("retained_private_bytes_delta"),
                        qint64(after.footprintBytes) - qint64(before.footprintBytes)}};
    require(document.undo() && document.checkpoint() == tilted, "restore editable layers");
    measureRepeatedExports(document, result);
    measureAngleTransitions(document, result);
    if (count > 0)
        result.insert(QStringLiteral("snap_input_p95_ms"), measureTiltedSnapping(canvas, document));
    return result;
}

QJsonObject measureTransforms(const QString& name, QSize size, int count = 0,
                              int strokePoints = 0) {
    using Transform = ImageEditingDocument::Transform;
    ImageEditingSource source;
    source.image = QImage(size, QImage::Format_ARGB32);
    source.image.fill(QColor(230, 240, 250, 160));
    source.image.setPixelColor(0, 0, QColor(12, 34, 56, 78));
    source.canvasRect = QRectF(QPointF(), size);
    ImageEditingDocument document;
    require(document.load(source), "transform benchmark image opens");
    addAnnotations(document.runtime(), size, count, strokePoints);
    const auto initial = document.checkpoint();
    double ownerMs = 0;
    double prepareMs = 0;
    const auto perform = [&](Transform operation) {
        QElapsedTimer timer;
        timer.start();
        auto request = document.transformRequest(operation);
        const double requested = milliseconds(timer);
        auto edit = ImageEditingDocument::prepareEdit(std::move(request));
        const double prepared = milliseconds(timer);
        require(document.applyEdit(std::move(edit)) == SnowCanvasImageEditResult::Applied,
                "prepare and commit transform");
        const double total = milliseconds(timer);
        ownerMs += requested + (total - prepared);
        prepareMs += prepared - requested;
        return total;
    };
    perform(Transform::RotateClockwise);
    const auto firstOwnerMs = ownerMs;
    perform(Transform::Reset);
    ownerMs = prepareMs = 0;
    // Compare quiescent footprints, excluding any mapped raster still retiring.
    document.waitForRasterReleaseForTesting();
    const auto before = snow::test_support::memorySnapshot();
    constexpr int repetitions = 6;
    double rotateMs = 0;
    double flipMs = 0;
    double resetMs = 0;
    double undoMs = 0;
    double redoMs = 0;
    QElapsedTimer timer;
    for (int pass = 0; pass < repetitions; ++pass) {
        rotateMs += perform(Transform::RotateClockwise);
        flipMs += perform(Transform::FlipHorizontal);
        resetMs += perform(Transform::Reset);
        timer.start();
        require(document.undo(), "undo reset");
        undoMs += milliseconds(timer);
        timer.restart();
        require(document.redo(), "redo reset");
        redoMs += milliseconds(timer);
    }
    document.waitForRasterReleaseForTesting();
    const auto after = snow::test_support::memorySnapshot();
    require(document.image() == source.image && !document.hasTransform() &&
                document.checkpoint() == initial,
            "repeated rotations, flips and resets round trip");
    return {{QStringLiteral("fixture"), name},
            {QStringLiteral("first_owner_ms"), firstOwnerMs},
            {QStringLiteral("owner_mean_ms"), ownerMs / (3 * repetitions)},
            {QStringLiteral("prepare_mean_ms"), prepareMs / (3 * repetitions)},
            {QStringLiteral("rotate_mean_ms"), rotateMs / repetitions},
            {QStringLiteral("flip_mean_ms"), flipMs / repetitions},
            {QStringLiteral("reset_mean_ms"), resetMs / repetitions},
            {QStringLiteral("undo_mean_ms"), undoMs / repetitions},
            {QStringLiteral("redo_mean_ms"), redoMs / repetitions},
            {QStringLiteral("peak_resident_bytes"), qint64(after.peakResidentBytes)},
            {QStringLiteral("retained_private_bytes_delta"),
             qint64(after.footprintBytes) - qint64(before.footprintBytes)}};
}

QJsonObject run(const QString& name, QSize size, int annotations, bool filtered = false) {
    ImageEditingSource source;
    source.image = QImage(size, QImage::Format_ARGB32_Premultiplied);
    source.image.fill(QColor(230, 240, 250, 160));
    source.canvasRect = QRectF(QPointF(), size);
    SnowCanvasRuntime runtime;
    addAnnotations(runtime, size, annotations);
    if (filtered) {
        require(
            !runtime
                 .applyAnnotationTransaction(QByteArrayLiteral(
                     R"({"version":1,"operations":[{"type":"rectangle_filter","bounds":[0,0,800,600],"style":{"filter":"gaussian_blur","strength":0.5}}]})"))
                 .isEmpty(),
            "filter fixture");
    }
    if (annotations || filtered)
        source.canvasSession = runtime.serializeDocumentSession();
    const auto before = snow::test_support::memorySnapshot();
    QElapsedTimer timer;
    double openMs = 0, cropMs = 0, undoMs = 0, redoMs = 0, exportMs = 0;
    double checkpointMs = 0, snapshotMs = 0;
    std::vector<double> cameraMs;
    std::vector<double> editMs;
    for (int pass = 0; pass < 3; ++pass) {
        timer.start();
        auto editor = std::make_unique<ImageEditingWindow>();
        editor->present(source);
        QApplication::processEvents();
        openMs += milliseconds(timer);
        for (int frame = 0; frame < 40; ++frame) {
            QWheelEvent wheel(QPointF(300, 200), editor->canvas()->mapToGlobal(QPoint(300, 200)),
                              {}, QPoint(0, frame % 2 ? 120 : -120), Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            timer.start();
            QApplication::sendEvent(editor->canvas(), &wheel);
            QMouseEvent press(QEvent::MouseButtonPress, QPointF(300, 200),
                              editor->canvas()->mapToGlobal(QPoint(300, 200)), Qt::MiddleButton,
                              Qt::MiddleButton, Qt::NoModifier);
            QMouseEvent move(QEvent::MouseMove, QPointF(305, 203),
                             editor->canvas()->mapToGlobal(QPoint(305, 203)), Qt::NoButton,
                             Qt::MiddleButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, QPointF(305, 203),
                                editor->canvas()->mapToGlobal(QPoint(305, 203)), Qt::MiddleButton,
                                Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(editor->canvas(), &press);
            QApplication::sendEvent(editor->canvas(), &move);
            QApplication::sendEvent(editor->canvas(), &release);
            QApplication::processEvents();
            cameraMs.push_back(milliseconds(timer));
        }
        editor->canvas()->fit();
        QApplication::processEvents();
        for (int edit = 0; edit < 12; ++edit) {
            const QJsonObject operation{
                {QStringLiteral("type"), QStringLiteral("rectangle")},
                {QStringLiteral("bounds"), QJsonArray{20 + edit * 12, 30, 8, 8}}};
            const auto transaction =
                QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                          {QStringLiteral("operations"), QJsonArray{operation}}})
                    .toJson(QJsonDocument::Compact);
            timer.start();
            require(
                !editor->document()->runtime().applyAnnotationTransaction(transaction).isEmpty(),
                "small annotation edit");
            QApplication::processEvents();
            editMs.push_back(milliseconds(timer));
        }
        timer.start();
        for (int query = 0; query < 100; ++query)
            require(editor->dirty(), "edited content remains dirty");
        checkpointMs += milliseconds(timer) / 100;
        timer.start();
        require(editor->document()->crop(ImageEditingDocument::CropAxis::Rows, size.height() / 3,
                                         size.height() / 2),
                "crop");
        cropMs += milliseconds(timer);
        timer.start();
        require(editor->document()->undo(), "undo");
        undoMs += milliseconds(timer);
        timer.start();
        require(editor->document()->redo(), "redo");
        redoMs += milliseconds(timer);
        timer.start();
        const auto snapshot = editor->document()->snapshot();
        snapshotMs += milliseconds(timer);
        auto artifact =
            std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromPinnedViewport(
                {{snapshot.canvasSession, snapshot.canvasFont},
                 snapshot.image,
                 snapshot.canvasRect,
                 snapshot.image.size(),
                 {},
                 snapshot.smartErase}));
        bool completed = false, success = false;
        timer.start();
        require(artifact->requestImage(editor.get(),
                                       [&](auto result) {
                                           success = result.succeeded();
                                           completed = true;
                                       }),
                "start export");
        while (!completed && timer.elapsed() < 60000) {
            QApplication::processEvents();
            QThread::msleep(1);
        }
        require(completed && success, "export");
        exportMs += milliseconds(timer);
        editor->shutdown();
        editor.reset();
        artifact.reset();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
    }
    std::sort(cameraMs.begin(), cameraMs.end());
    std::sort(editMs.begin(), editMs.end());
    const auto after = snow::test_support::memorySnapshot();
    return {{QStringLiteral("fixture"), name},
            {QStringLiteral("open_mean_ms"), openMs / 3},
            {QStringLiteral("pan_zoom_p95_ms"), cameraMs[size_t(cameraMs.size() * 0.95)]},
            {QStringLiteral("small_edit_p95_ms"), editMs[size_t(editMs.size() * 0.95)]},
            {QStringLiteral("dirty_check_mean_ms"), checkpointMs / 3},
            {QStringLiteral("snapshot_mean_ms"), snapshotMs / 3},
            {QStringLiteral("crop_mean_ms"), cropMs / 3},
            {QStringLiteral("undo_mean_ms"), undoMs / 3},
            {QStringLiteral("redo_mean_ms"), redoMs / 3},
            {QStringLiteral("export_mean_ms"), exportMs / 3},
            {QStringLiteral("peak_resident_bytes"), qint64(after.peakResidentBytes)},
            {QStringLiteral("retained_private_bytes_delta"),
             qint64(after.footprintBytes) - qint64(before.footprintBytes)}};
}
} // namespace
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    const int font = QFontDatabase::addApplicationFont(
        QStringLiteral(":/recording-test-fonts/SnowRecordingTestSans-Regular.ttf"));
    if (font >= 0)
        app.setFont(QFont(QFontDatabase::applicationFontFamilies(font).first(), 12));
    QTemporaryDir temporary;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!temporary.isValid() ||
        !storage
             .initialize({QDir(temporary.path()).filePath(QStringLiteral("bin")),
                          QDir(temporary.path()).filePath(QStringLiteral("settings")), 0})
             .success)
        return 1;
    try {
        QJsonArray report;
        const bool preview =
            QApplication::arguments().contains(QStringLiteral("--crop-preview-only"));
        if (preview || QApplication::arguments().contains(QStringLiteral("--crop-commit-only"))) {
            const auto add = [&](const CropFixture& fixture) {
                report.append(preview ? measureCropPreview(fixture) : measureCropCommit(fixture));
            };
            using Axis = ImageStripAxis;
            const QSize tall(2160, 16000);
            for (auto size : {QSize(3840, 2160), tall}) {
                for (auto axis : {Axis::Rows, Axis::Columns}) {
                    add({size, axis});
                    if (preview)
                        report.append(measureCropPreview({size, axis}, Blur::Distant));
                }
            }
            add({tall, Axis::Columns, 20});
            add({tall.transposed(), Axis::Rows, 20});
            add({tall, Axis::Columns, 20, 10});
            const QColor red(210, 30, 40, 160);
            for (const auto axis : {Axis::Rows, Axis::Columns}) {
                CropFixture fixture{QSize(3840, 2160), axis, 0, 100, Qt::transparent, red};
                add(fixture);
                fixture.framed = true;
                add(fixture);
            }
            add({tall, Axis::Columns, 20, 100, red, QColor(50, 90, 210, 128)});
            add({tall, Axis::Columns, 20, 100, red});
            if (preview)
                report.append(measureCropPreview({tall, Axis::Columns}, Blur::Centered));
            add({QSize(3840, 2160), Axis::Columns, 0, 100, Qt::transparent, Qt::transparent,
                 QImage::Format_RGB888});
            CropFixture framed{tall, Axis::Columns, 0, 100, Qt::transparent, red};
            framed.framed = true;
            add(framed);
            if (preview)
                report.append(measureCropPreview(framed, Blur::Centered));
            auto custom = framed;
            custom.holes = 100;
            add(custom);
            for (auto format : {QImage::Format_Grayscale16, QImage::Format_RGBA64_Premultiplied}) {
                auto wide = framed;
                wide.format = format;
                add(wide);
            }
            framed.previousGap = red;
            framed.prior = 20;
            framed.gap = QColor(50, 90, 210, 128);
            add(framed);
            custom = framed;
            custom.holes = 100;
            add(custom);
            if (preview)
                report.append(measureCropPreview(framed, Blur::Centered));
            framed.gap = Qt::transparent;
            add(framed);
            framed.prior = 1;
            framed.parallel = true;
            add(framed);
        } else if (QApplication::arguments().contains(QStringLiteral("--angle-editing-only"))) {
            report.append(measureAngleEditing(QStringLiteral("4k"), QSize(3840, 2160)));
            report.append(measureAngleEditing(QStringLiteral("tall"), QSize(2160, 16000)));
            report.append(
                measureAngleEditing(QStringLiteral("8000-rectangles"), QSize(2000, 2000), 8000));
        } else if (QApplication::arguments().contains(QStringLiteral("--transforms-only"))) {
            report.append(measureTransforms(QStringLiteral("4k"), QSize(3840, 2160)));
            report.append(measureTransforms(QStringLiteral("tall"), QSize(2160, 16000)));
            report.append(
                measureTransforms(QStringLiteral("8000-rectangles"), QSize(2000, 2000), 8000));
            report.append(measureTransforms(QStringLiteral("100-long-strokes"), QSize(2000, 2000),
                                            100, 2000));
        } else if (QApplication::arguments().contains(QStringLiteral("--expansion-only"))) {
            for (const auto axis : {ImageStripAxis::Rows, ImageStripAxis::Columns}) {
                report.append(measureExpansion(QStringLiteral("4k"), QSize(3840, 2160), axis));
                report.append(measureExpansion(QStringLiteral("tall"), QSize(2160, 16000), axis));
            }
        } else {
            report.append(run(QStringLiteral("4k"), QSize(3840, 2160), 0));
            report.append(run(QStringLiteral("tall"), QSize(2160, 16000), 0));
            report.append(run(QStringLiteral("annotation-heavy"), QSize(3840, 2160), 500));
            report.append(run(QStringLiteral("filtered-4k"), QSize(3840, 2160), 0, true));
            report.append(run(QStringLiteral("filtered-tall"), QSize(2160, 16000), 0, true));
        }
        std::cout << QJsonDocument(report).toJson().constData();
    } catch (const std::exception& error) {
        std::cerr << error.what();
        return 1;
    }
    ScreenshotExportCoordinator::shared().shutdown();
    storage.shutdown();
    return 0;
}
