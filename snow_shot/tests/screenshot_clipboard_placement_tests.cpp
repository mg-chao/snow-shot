#include "snow_shot/presentation/screenshotclipboardplacement.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snowimageqtcodec.h"
#include "../src/presentation/services/screenshotclipboardfilepayload.h"
#include <QApplication>
#include <QClipboard>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QDir>
#include <QScopeGuard>
#include <QJsonDocument>
#include <QJsonArray>
#include <QDateTime>
#include <QUrl>
#include <limits>
#include <QJsonObject>
#include <QMimeData>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <thread>
#include <atomic>
#if defined(Q_OS_WIN)
#include <qt_windows.h>
#include <shellapi.h>
#include <shlobj.h>
#endif
#include <QtEndian>
#include <iostream>
#include <stdexcept>
#include <cstring>
#include <string>

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
ScreenshotClipboardPlacement fixture() {
    ScreenshotClipboardPlacement p;
    p.placement = {QStringLiteral("primary"), QStringLiteral("serial-1"), QPointF(123, 234),
                   QSize(320, 200)};
    p.windowRect = QRect(123, 234, 320, 200);
    p.rasterSize = QSize(640, 400);
    p.displays = {{QStringLiteral("primary"), QStringLiteral("serial-1"), QRect(0, 0, 1920, 1080),
                   QRect(0, 0, 1920, 1080), QRect(0, 0, 1920, 1040), 1.0}};
    return p;
}
QByteArray replaceJson(const QByteArray& bytes, const QJsonObject& object) {
    auto result = bytes.left(12);
    const auto json = QJsonDocument(object).toJson(QJsonDocument::Compact);
    qToLittleEndian(static_cast<quint32>(json.size()), result.data() + 8);
    return result + json;
}
void codecAndRecovery() {
    auto value = fixture();
    const auto bytes = encodeScreenshotClipboardPlacement(value);
    auto decoded = decodeScreenshotClipboardPlacement(bytes);
    require(decoded && decoded->placement == value.placement &&
                decoded->windowRect == value.windowRect &&
                decoded->rasterSize == value.rasterSize && decoded->displays == value.displays,
            "metadata roundtrip loses geometry or density");
    auto resolved = resolveScreenshotClipboardPlacement(*decoded, value.displays, true);
    require(resolved.windowRect == value.windowRect, "unchanged display must not center or shrink");
    auto reordered = value.displays;
    reordered.append({QStringLiteral("left"),
                      {},
                      QRect(-1920, 0, 1920, 1080),
                      QRect(-1920, 0, 1920, 1080),
                      QRect(-1920, 0, 1920, 1040),
                      1});
    value.displays = reordered;
    reordered.swapItemsAt(0, 1);
    require(resolveScreenshotClipboardPlacement(value, reordered, true).windowRect ==
                value.windowRect,
            "display enumeration order must not change exact placement");
    auto removed = value.displays.mid(1);
    resolved = resolveScreenshotClipboardPlacement(value, removed, true);
    require(resolved.displayIndex == 0 && resolved.windowRect == QRect(-320, 234, 320, 200),
            "missing display recovers nearest visible placement");
    auto moved = value.displays;
    moved[0].desktopBounds.translate(1000, -1000);
    moved[0].nativeBounds.translate(1000, -1000);
    moved[0].usableBounds.translate(1000, -1000);
    require(resolveScreenshotClipboardPlacement(value, moved, true).windowRect ==
                QRect(1123, -766, 320, 200),
            "display-local position follows a rearranged original display");
    auto smaller = fixture().displays;
    smaller[0].desktopBounds.setSize(QSize(200, 100));
    smaller[0].nativeBounds.setSize(QSize(200, 100));
    smaller[0].usableBounds.setSize(QSize(200, 100));
    resolved = resolveScreenshotClipboardPlacement(fixture(), smaller, true);
    require(resolved.windowRect.size() == QSize(160, 100) &&
                resolved.initialWindowSize == QSize(320, 200),
            "recovery fit must preserve initial zoom basis");
    resolved = resolveScreenshotClipboardPlacement(fixture(), smaller, false);
    require(resolved.windowRect == QRect(0, 0, 320, 200),
            "disabled resize preserves size and accessible origin");

    auto spanning = fixture();
    spanning.displays = value.displays;
    spanning.windowRect.moveLeft(-10);
    spanning.placement.position.setX(-10);
    require(resolveScreenshotClipboardPlacement(spanning, spanning.displays, true).windowRect ==
                spanning.windowRect,
            "cross-display selection must retain its exact extent");

    auto fractional = fixture();
    fractional.displays[0].desktopBounds = QRect(-1600, -900, 1600, 900);
    fractional.displays[0].usableBounds = fractional.displays[0].desktopBounds;
    fractional.displays[0].nativeBounds = fractional.displays[0].desktopBounds;
    fractional.displays[0].scale = 1.25;
    const qreal unitScale = snow_shot::storage::pinnedGeometryScale(1.25);
    fractional.windowRect = QRect(-1437, -693, 320, 200);
    fractional.placement.position = QPointF(163 / unitScale, 207 / unitScale);
    require(fractional.isValid(), "negative-origin fractional scale fixture");
    const auto fractionalBytes = encodeScreenshotClipboardPlacement(fractional);
    auto fractionalDecoded = decodeScreenshotClipboardPlacement(fractionalBytes);
    require(fractionalDecoded &&
                resolveScreenshotClipboardPlacement(*fractionalDecoded, fractional.displays, true)
                        .windowRect == fractional.windowRect,
            "fractional scale roundtrip shifts the native rectangle");
    auto newDpi = fractional.displays;
    newDpi[0].scale = 1.5;
    require(resolveScreenshotClipboardPlacement(fractional, newDpi, false).windowRect.size() ==
                fractional.windowRect.size(),
            "DPI recovery must preserve platform-sized extent");
    auto tied = fixture().displays;
    tied[0].name = QStringLiteral("replacement-primary");
    tied[0].serial.clear();
    tied.append(tied.first());
    tied[1].name = QStringLiteral("replacement-secondary");
    require(resolveScreenshotClipboardPlacement(fixture(), tied, true).displayIndex == 0,
            "equidistant display recovery must prefer the primary display");
    auto renamed = fixture().displays;
    renamed[0].name = QStringLiteral("renamed");
    renamed[0].desktopBounds.translate(500, 0);
    renamed[0].nativeBounds.translate(500, 0);
    renamed[0].usableBounds.translate(500, 0);
    require(resolveScreenshotClipboardPlacement(fixture(), renamed, true).windowRect.x() == 623,
            "display serial must take precedence over a changed name");

    require(!decodeScreenshotClipboardPlacement(bytes.left(10)), "truncated header accepted");
    auto unknown = bytes;
    qToLittleEndian(quint32(2), unknown.data() + 4);
    require(!decodeScreenshotClipboardPlacement(unknown), "unknown version accepted");
    require(!decodeScreenshotClipboardPlacement(QByteArray(16385, 'a')),
            "oversized payload accepted");
    require(decodeScreenshotClipboardPlacement(bytes + QByteArray(4, '\0')).has_value(),
            "native allocation zero padding must be accepted");
    require(decodeScreenshotClipboardPlacement(bytes + QByteArray(7, 'x')).has_value(),
            "uninitialized native allocation padding must not invalidate the framed payload");
    auto invalidBody = bytes;
    invalidBody[12] = '!';
    require(!decodeScreenshotClipboardPlacement(invalidBody), "malformed framed JSON accepted");
    auto json = QJsonDocument::fromJson(bytes.mid(12)).object();
    json.insert("window", QJsonArray{2147483647, 0, 100, 100});
    require(!decodeScreenshotClipboardPlacement(replaceJson(bytes, json)),
            "overflowing native rectangle accepted");
    json = QJsonDocument::fromJson(bytes.mid(12)).object();
    json.insert("raster", QJsonArray{1000000, 1000000});
    require(!decodeScreenshotClipboardPlacement(replaceJson(bytes, json)),
            "unbounded raster dimensions accepted");
    auto truncatedBody = bytes;
    qToLittleEndian(quint32(16384), truncatedBody.data() + 8);
    require(!decodeScreenshotClipboardPlacement(truncatedBody), "truncated body accepted");
    value = fixture();
    value.placement.position.setX(std::numeric_limits<double>::infinity());
    require(encodeScreenshotClipboardPlacement(value).isEmpty(), "nonfinite coordinates accepted");
    value = fixture();
    value.displays[0].scale = 0;
    require(encodeScreenshotClipboardPlacement(value).isEmpty(), "invalid display scale accepted");
}
QImage image() {
    QImage image(640, 400, QImage::Format_ARGB32);
    image.fill(QColor(40, 90, 150, 170));
    return image;
}
bool samePixels(const QImage& actual, const QImage& expected) {
    if (actual.size() != expected.size())
        return false;
    const auto actualArgb = actual.convertToFormat(QImage::Format_ARGB32);
    const auto expectedArgb = expected.convertToFormat(QImage::Format_ARGB32);
    for (int row = 0; row < actual.height(); ++row) {
        if (std::memcmp(actualArgb.constScanLine(row), expectedArgb.constScanLine(row),
                        static_cast<size_t>(actual.width()) * 4) != 0)
            return false;
    }
    return true;
}
void payloadUsesRequestedEncoding() {
    const QImage pixels = image();
    const auto rows = snow_shot::image_codec::srgbRowSource(pixels);
    for (auto compression : {ScreenshotCompressionLevel::Low, ScreenshotCompressionLevel::Medium,
                             ScreenshotCompressionLevel::High}) {
        const ScreenshotImageEncodingOptions encoding{45, compression};
        const int level =
            ScreenshotImageFileService::encodeOptions(ScreenshotImageFileFormat::Png, encoding)
                .compression_level;
        const QByteArray expected = snow_shot::image_codec::encodePng(rows, level);
        auto fromRows = ScreenshotClipboardService::prepare(rows, encoding);
        auto fromImage = ScreenshotClipboardService::prepareImage(pixels, encoding);
        require(fromRows.isValid() && fromImage.isValid() && fromRows.pngBytes() == expected &&
                    fromImage.pngBytes() == expected,
                "clipboard payload preparation ignored the requested export compression");
        auto reused = ScreenshotClipboardService::prepareEncoded(rows, expected);
        require(reused.isValid() && reused.pngBytes().constData() == expected.constData(),
                "native payload preparation re-encoded the supplied PNG");
    }
    require(!ScreenshotClipboardService::prepareEncoded(rows, {}).isValid(),
            "missing encoded PNG silently fell back to a new encoding");
    auto cancelled = rows;
    cancelled.cancellationRequested = [] { return true; };
    require(!ScreenshotClipboardService::prepare(cancelled).isValid(),
            "cancelled clipboard PNG encoding produced a payload");
    require(!ScreenshotClipboardService::prepareEncoded(cancelled,
                                                        snow_shot::image_codec::encodePng(rows))
                 .isValid(),
            "cancelled native payload preparation succeeded");
    auto unreadable = rows;
    unreadable.readRows = [](int, int, qsizetype, uchar*, qsizetype) { return false; };
    require(!ScreenshotClipboardService::prepare(unreadable).isValid(),
            "failed clipboard PNG encoding produced a payload");
}

ScreenshotClipboardAppearance appearanceFixture() {
    ScreenshotClipboardAppearance value;
    value.rasterSize = QSize(640, 400);
    value.borderAppearance =
        snow_shot::ImageFrame{QSize(320, 200), QRectF(8, 8, 304, 184), 12, true, {}};
    value.showBorder = false;
    value.showShadow = true;
    return value;
}
void appearanceUsesIndependentRasterLimits() {
    auto value = appearanceFixture();
    value.rasterSize = QSize(5000, 3500);
    value.borderAppearance =
        snow_shot::ImageFrame{QSize(10000, 7000), QRectF(16, 16, 9968, 6968), 24, true, {}};
    const auto decoded =
        decodeScreenshotClipboardAppearance(encodeScreenshotClipboardAppearance(value));
    require(decoded && decoded->rasterSize == value.rasterSize &&
                decoded->borderAppearance == value.borderAppearance,
            "a downscaled clipboard image keeps its full-resolution outline");
    value.rasterSize = QSize(8000, 8000);
    value.borderAppearance->sourceSize = QSize(10000, 10000);
    require(value.isValid(), "both raster limits are inclusive");
    value.rasterSize.setHeight(8001);
    require(!value.isValid(), "a larger reference grid must not relax the clipboard pixel limit");
    value.rasterSize.setHeight(8000);
    value.borderAppearance->sourceSize.setHeight(10001);
    require(!value.isValid(), "reject a reference grid beyond the selection render limit");
    value.borderAppearance = snow_shot::ImageFrame::empty(QSize(10000, 10000));
    require(value.isValid(), "empty outlines use the same reference grid limit");
    value.borderAppearance->sourceSize.setHeight(10001);
    require(!value.isValid(), "reject oversized empty reference grids");
}

void appearanceCodecAndContent() {
    auto value = appearanceFixture();
    auto empty = value;
    empty.borderAppearance = snow_shot::ImageFrame::empty(value.rasterSize);
    const auto decodedEmpty =
        decodeScreenshotClipboardAppearance(encodeScreenshotClipboardAppearance(empty));
    require(decodedEmpty && decodedEmpty->borderAppearance == empty.borderAppearance,
            "a shadow-only frame survives clipboard transport");
    const auto bytes = encodeScreenshotClipboardAppearance(value);
    auto decoded = decodeScreenshotClipboardAppearance(bytes);
    require(decoded && decoded->borderAppearance == value.borderAppearance &&
                decoded->showBorder == false && decoded->showShadow == true &&
                !decoded->checkerboardEnabled,
            "appearance codec changes the baked outline");
    require(decodeScreenshotClipboardAppearance(bytes + QByteArray(7, 'x')).has_value(),
            "native allocation padding invalidates appearance");
    require(!decodeScreenshotClipboardAppearance(bytes.left(10)), "truncated appearance accepted");
    auto unknown = bytes;
    qToLittleEndian(quint32(2), unknown.data() + 4);
    require(!decodeScreenshotClipboardAppearance(unknown), "unknown appearance version accepted");
    require(!decodeScreenshotClipboardAppearance(
                QByteArray(kScreenshotClipboardAppearanceMaximumBytes + 1, 'x')),
            "oversized appearance accepted");
    auto truncatedBody = bytes;
    qToLittleEndian(quint32(kScreenshotClipboardAppearanceMaximumBytes), truncatedBody.data() + 8);
    require(!decodeScreenshotClipboardAppearance(truncatedBody),
            "truncated appearance body accepted");
    auto json = QJsonDocument::fromJson(bytes.mid(12)).object();
    json.remove(QStringLiteral("show_shadow"));
    const auto legacy = decodeScreenshotClipboardAppearance(replaceJson(bytes, json));
    require(legacy && !legacy->showShadow.has_value(),
            "legacy appearance must defer shadow visibility to the creation default");
    json.insert(QStringLiteral("show_shadow"), false);
    const auto hidden = decodeScreenshotClipboardAppearance(replaceJson(bytes, json));
    require(hidden && hidden->showShadow == false && hidden->showBorder == false,
            "appearance must preserve an explicit hidden shadow independently of the border");
    json.insert(QStringLiteral("show_shadow"), 1);
    require(!decodeScreenshotClipboardAppearance(replaceJson(bytes, json)),
            "non-boolean presentation shadow visibility accepted");
    json = QJsonDocument::fromJson(bytes.mid(12)).object();
    auto border = json[QStringLiteral("border")].toObject();
    border.insert(QStringLiteral("corner_radius"), -1);
    json.insert(QStringLiteral("border"), border);
    require(!decodeScreenshotClipboardAppearance(replaceJson(bytes, json)),
            "negative corner radius accepted");
    json = QJsonDocument::fromJson(bytes.mid(12)).object();
    json.insert(QStringLiteral("checkerboard"), 1);
    require(!decodeScreenshotClipboardAppearance(replaceJson(bytes, json)),
            "non-boolean transparency policy accepted");
    value.borderAppearance->contentRect = QRectF(-1, 0, 320, 200);
    require(encodeScreenshotClipboardAppearance(value).isEmpty(),
            "outline outside its reference raster accepted");
    value = appearanceFixture();
    QPainterPath path;
    path.addEllipse(QRectF(0, 0, 304, 184));
    value.borderAppearance->region =
        ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Curve);
    value.checkerboardEnabled = true;
    decoded = decodeScreenshotClipboardAppearance(encodeScreenshotClipboardAppearance(value));
    require(decoded && decoded->borderAppearance == value.borderAppearance &&
                decoded->checkerboardEnabled,
            "custom selection geometry lost during appearance roundtrip");

    const auto pixels = image();
    auto payload = ScreenshotClipboardService::prepareImage(pixels, {}, fixture(), value);
    const auto png = payload.pngBytes();
    const auto metadata = payload.appearanceBytes();
    auto moved = std::move(payload);
    require(moved.isValid() && !payload.isValid() && moved.appearanceBytes() == metadata,
            "appearance payload move loses bytes or ownership");
    auto reused = ScreenshotClipboardService::prepareEncoded(
        snow_shot::image_codec::srgbRowSource(pixels), png, fixture(), value);
    require(reused.pngBytes().constData() == png.constData() &&
                reused.appearanceBytes() == metadata,
            "appearance publication re-encodes the canonical PNG");
    QMimeData mime;
    mime.setData(QStringLiteral("image/png"), png);
    setScreenshotClipboardAppearance(mime, value);
    auto snapshot = ScreenshotClipboardContentReader::snapshotMimeData(&mime, 2, Qt::white);
    value.checkerboardEnabled = false;
    setScreenshotClipboardAppearance(mime, value);
    auto content = ScreenshotClipboardContentReader::decode(*snapshot);
    require(content && !content->placement && content->appearance &&
                content->appearance->checkerboardEnabled,
            "appearance-only snapshot observes later changes or requires a position");
    value.rasterSize = QSize(1, 1);
    setScreenshotClipboardAppearance(mime, value);
    content = ScreenshotClipboardContentReader::readMimeData(&mime, 1);
    require(content && !content->appearance, "appearance with another raster size attached");
    mime.setData(screenshotClipboardAppearanceNativeMimeType(), QByteArray("invalid"));
    content = ScreenshotClipboardContentReader::readMimeData(&mime, 1);
    require(content && !content->appearance, "invalid appearance rejected usable pixels");
    QMimeData detached;
    detached.setImageData(pixels);
    setScreenshotClipboardAppearance(detached, appearanceFixture());
    content = ScreenshotClipboardContentReader::readMimeData(&detached, 1);
    require(content && content->appearance, "detached image loses appearance");
    QMimeData text;
    text.setText(QStringLiteral("clipboard text"));
    setScreenshotClipboardAppearance(text, appearanceFixture());
    require(!ScreenshotClipboardContentReader::readMimeData(&text, 1)->appearance,
            "appearance leaked to formatted text");

    QTemporaryDir directory;
    const auto file = directory.filePath(QStringLiteral("appearance.png"));
    require(pixels.save(file, "PNG"), "save appearance file fixture");
    const QFileInfo info(file);
    value = appearanceFixture();
    value.filePath = screenshotClipboardFilePath(file);
    value.fileSize = info.size();
    value.fileModifiedMs = info.lastModified().toUTC().toMSecsSinceEpoch();
    QMimeData fileMime;
    fileMime.setUrls({QUrl::fromLocalFile(file)});
    setScreenshotClipboardAppearance(fileMime, value);
    content = ScreenshotClipboardContentReader::readMimeData(&fileMime, 1);
    require(content && content->appearance && !content->placement,
            "file appearance requires independent placement");
    value.fileModifiedMs += 1;
    setScreenshotClipboardAppearance(fileMime, value);
    require(!ScreenshotClipboardContentReader::readMimeData(&fileMime, 1)->appearance,
            "appearance ignores changed file identity");
    fileMime.setData(QStringLiteral("image/png"), png);
    value.fileModifiedMs -= 1;
    setScreenshotClipboardAppearance(fileMime, value);
    require(!ScreenshotClipboardContentReader::readMimeData(&fileMime, 1)->appearance,
            "file appearance leaked to an encoded image");
}
void contentAndPayload() {
    const auto pixels = image();
    auto value = fixture();
    auto payload = ScreenshotClipboardService::prepareImage(pixels, {}, value);
    require(payload.isValid() && !payload.placementBytes().isEmpty(),
            "image preparation drops metadata");
    const auto png = payload.pngBytes();
    const auto metadata = payload.placementBytes();
    ScreenshotClipboardPayload moved = std::move(payload);
    require(moved.isValid() && moved.placementBytes() == metadata && !payload.isValid(),
            "payload move loses metadata or ownership");
    auto reused = ScreenshotClipboardService::prepareEncoded(
        snow_shot::image_codec::srgbRowSource(pixels), png, value);
    require(reused.pngBytes() == png && reused.placementBytes() == metadata,
            "placement changes canonical PNG bytes");
    QMimeData mime;
    mime.setData(QStringLiteral("image/png"), png);
    setScreenshotClipboardPlacement(mime, value);
    auto content = ScreenshotClipboardContentReader::readMimeData(&mime, 2.0);
    require(content && content->placement && content->placement->windowRect == value.windowRect &&
                content->image.size() == pixels.size(),
            "PNG clipboard metadata not retained");
    const auto snapshot = ScreenshotClipboardContentReader::snapshotMimeData(&mime, 2, Qt::white);
    auto newer = value;
    newer.windowRect.translate(40, 50);
    newer.placement.position += QPointF(40, 50);
    setScreenshotClipboardPlacement(mime, newer);
    const auto older = ScreenshotClipboardContentReader::decode(*snapshot);
    require(older && older->placement->windowRect == value.windowRect,
            "clipboard changes after snapshot must not replace captured geometry");
    value.rasterSize = QSize(10, 10);
    setScreenshotClipboardPlacement(mime, value);
    content = ScreenshotClipboardContentReader::readMimeData(&mime, 1.0);
    require(content && !content->placement, "raster mismatch must use ordinary placement");
    QMimeData empty;
    setScreenshotClipboardPlacement(empty, fixture());
    require(!ScreenshotClipboardContentReader::readMimeData(&empty, 1.0),
            "metadata alone is pin content");
    empty.setText(QStringLiteral("clipboard text"));
    content = ScreenshotClipboardContentReader::readMimeData(&empty, 1.0);
    require(content && content->isFormattedText() && !content->placement,
            "placement must not leak into text fallback");
    QMimeData external;
    external.setImageData(pixels);
    require(!ScreenshotClipboardContentReader::readMimeData(&external, 1.0)->placement,
            "external images must retain default placement");
    mime.setData(screenshotClipboardPlacementNativeMimeType(), QByteArray("invalid"));
    require(!ScreenshotClipboardContentReader::readMimeData(&mime, 1.0)->placement,
            "invalid metadata must not reject a usable image");

    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("copied.png"));
    require(pixels.save(path, "PNG"), "save file fixture");
    QFileInfo info(path);
    value = fixture();
    value.filePath = screenshotClipboardFilePath(path);
    value.fileSize = info.size();
    value.fileModifiedMs = info.lastModified().toUTC().toMSecsSinceEpoch();
    QMimeData fileMime;
    fileMime.setUrls({QUrl::fromLocalFile(path)});
    setScreenshotClipboardPlacement(fileMime, value);
    content = ScreenshotClipboardContentReader::readMimeData(&fileMime, 1.0);
    require(content && content->placement && !content->originalContent.localFilePath.isEmpty(),
            "matching saved file must retain placement");
    value.fileSize += 1;
    setScreenshotClipboardPlacement(fileMime, value);
    content = ScreenshotClipboardContentReader::readMimeData(&fileMime, 1.0);
    require(content && !content->placement, "changed file must lose placement but remain loadable");
    // Even a same-sized image format cannot borrow metadata belonging to a file URL.
    fileMime.setData(QStringLiteral("image/png"), png);
    value.fileSize = info.size();
    setScreenshotClipboardPlacement(fileMime, value);
    content = ScreenshotClipboardContentReader::readMimeData(&fileMime, 1.0);
    require(content && !content->placement,
            "file metadata incorrectly attaches to preferred encoded image");
    fileMime.removeFormat(QStringLiteral("image/png"));
    const auto unrelated = directory.filePath(QStringLiteral("unrelated.png"));
    require(pixels.save(unrelated, "PNG"), "save unrelated file fixture");
    fileMime.setUrls({QUrl::fromLocalFile(unrelated), QUrl::fromLocalFile(path)});
    content = ScreenshotClipboardContentReader::readMimeData(&fileMime, 1.0);
    require(content && !content->placement, "file placement leaked to an unrelated batch member");
    fileMime.setUrls({QUrl::fromLocalFile(path), QUrl::fromLocalFile(unrelated)});
    require(ScreenshotClipboardContentReader::readMimeData(&fileMime, 1.0)->placement.has_value(),
            "matching file in a batch lost placement");
    QImage replacement(320, 200, QImage::Format_ARGB32);
    replacement.fill(Qt::green);
    require(replacement.save(path, "PNG"), "replace saved file fixture");
    content = ScreenshotClipboardContentReader::readMimeData(&fileMime, 1.0);
    require(content && !content->placement && content->image.size() == replacement.size(),
            "replaced file retained the original placement");
}
void processUntil(const std::function<bool()>& ready) {
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    require(ready(), "clipboard commit timed out");
}
#ifdef Q_OS_WIN
void windowsFilePayloadPreservesShellFormats() {
    using snow_shot::presentation::clipboard_detail::encodeWindowsClipboardFiles;
    const QList<QUrl> urls{QUrl::fromLocalFile(QStringLiteral("C:/clipboard/first image.png")),
                           QUrl::fromLocalFile(QStringLiteral("//server/share/雪-📷.png"))};
    const auto data = encodeWindowsClipboardFiles(urls);
    require(data.isValid() && data.paths.size() > qsizetype(sizeof(DROPFILES)),
            "local clipboard files must produce a complete Shell file list");
    DROPFILES header{};
    std::memcpy(&header, data.paths.constData(), sizeof(header));
    require(header.pFiles == sizeof(DROPFILES) && header.fWide,
            "the Shell file list must use a valid UTF-16 DROPFILES header");
    const HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(data.paths.size()));
    require(memory != nullptr, "allocate the Shell file-list parser fixture");
    const auto free = qScopeGuard([&] { GlobalFree(memory); });
    void* bytes = GlobalLock(memory);
    require(bytes != nullptr, "lock the Shell file-list parser fixture");
    std::memcpy(bytes, data.paths.constData(), static_cast<size_t>(data.paths.size()));
    GlobalUnlock(memory);
    const auto drop = static_cast<HDROP>(memory);
    require(DragQueryFileW(drop, 0xffffffff, nullptr, 0) == static_cast<UINT>(urls.size()),
            "the Windows Shell must recover every copied path");
    for (UINT index = 0; index < static_cast<UINT>(urls.size()); ++index) {
        const UINT length = DragQueryFileW(drop, index, nullptr, 0);
        std::wstring path(size_t(length) + 1, L'\0');
        require(DragQueryFileW(drop, index, path.data(), length + 1) == length &&
                    QString::fromWCharArray(path.data()) ==
                        QDir::toNativeSeparators(urls[qsizetype(index)].toLocalFile()),
                "Shell file copying must preserve path order, spaces, Unicode and UNC paths");
    }
    require(QString::fromUtf16(reinterpret_cast<const char16_t*>(data.wideUrl.constData())) ==
                    urls.first().toString() &&
                QString::fromLocal8Bit(data.url.constData()) == urls.first().toString() &&
                data.preferredDropEffect.size() == qsizetype(sizeof(DWORD)) &&
                qFromLittleEndian<quint32>(data.preferredDropEffect.constData()) == DROPEFFECT_COPY,
            "native file copying must retain URL formats and explicitly prefer copy over move");
    const QUrl remote(QStringLiteral("https://example.com/image.png"));
    require(!encodeWindowsClipboardFiles({}).isValid() &&
                !encodeWindowsClipboardFiles({remote}).isValid() &&
                !encodeWindowsClipboardFiles({urls.first(), remote}).isValid(),
            "native file packing must not discard remote entries from general or mixed URLs");
}
#endif
void generalUrlsPreserveQtPublication() {
    const QUrl first = QUrl::fromLocalFile(QStringLiteral("C:/clipboard/first image.png"));
    const QUrl second = QUrl::fromLocalFile(QStringLiteral("C:/clipboard/second image.png"));
    const QUrl remote(QStringLiteral("https://example.com/image.png"));
    QObject receiver;
    for (const QList<QUrl>& urls :
         {QList<QUrl>{first, second}, QList<QUrl>{remote}, QList<QUrl>{first, remote}}) {
        auto* mime = new QMimeData;
        mime->setUrls(urls);
        bool completed = false;
        auto handle = ScreenshotClipboardService::commitMimeData(
            QApplication::clipboard(), &receiver, mime,
            [&](ScreenshotClipboardCommitResult result) {
                require(result.succeeded(), "Qt URL publication must complete");
                completed = true;
            });
        require(handle.isValid(), "Qt URL publication must be queued");
        processUntil([&] { return completed; });
        require(handle.isFinished() && QApplication::clipboard()->mimeData()->urls() == urls,
                "offscreen local files and general or mixed URLs must retain every Qt URL");
    }
}
void publishFile(const QString& path, bool expectRetry = false) {
    auto value = fixture();
    const QFileInfo info(path);
    value.filePath = screenshotClipboardFilePath(path);
    value.fileSize = info.size();
    value.fileModifiedMs = info.lastModified().toUTC().toMSecsSinceEpoch();
    auto* mime = new QMimeData;
    mime->setUrls({QUrl::fromLocalFile(path)});
    setScreenshotClipboardPlacement(*mime, value);
    auto appearance = appearanceFixture();
    appearance.filePath = value.filePath;
    appearance.fileSize = value.fileSize;
    appearance.fileModifiedMs = value.fileModifiedMs;
    setScreenshotClipboardAppearance(*mime, appearance);
    bool done = false, success = false;
    int attempts = 0;
    QObject receiver;
    auto handle = ScreenshotClipboardService::commitMimeData(
        QApplication::clipboard(), &receiver, mime, [&](ScreenshotClipboardCommitResult result) {
            success = result.succeeded();
            done = true;
            attempts = result.attempts;
        });
    require(handle.isValid(), "file commit not queued");
    processUntil([&] { return done; });
    require(success, "file commit failed");
    require(!expectRetry || attempts > 1, "file publication must retry with metadata intact");
#if defined(Q_OS_WIN)
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        processUntil([] { return OpenClipboard(nullptr) != FALSE; });
        const auto close = qScopeGuard([] { CloseClipboard(); });
        const auto native = static_cast<HGLOBAL>(
            GetClipboardData(RegisterClipboardFormatW(L"Preferred DropEffect")));
        const auto* effect = native ? static_cast<const DWORD*>(GlobalLock(native)) : nullptr;
        const bool copy =
            effect && GlobalSize(native) >= sizeof(DWORD) && *effect == DROPEFFECT_COPY;
        if (effect)
            GlobalUnlock(native);
        require(copy, "native file publication must preserve its copy operation for Shell pasting");
    }
#endif
}
void scopedPublicationsPreservePlacement() {
    ScreenshotClipboardCommitScope scope;
    QObject receiver;
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("scoped.png"));
    require(image().save(path, "PNG"), "save scoped publication fixture");
    for (const bool file : {false, true}) {
        auto placement = fixture();
        auto appearance = appearanceFixture();
        bool completed = false;
        ScreenshotClipboardCommitHandle handle;
        auto completion = [&](ScreenshotClipboardCommitResult result) {
            require(result.succeeded() && handle.isFinished() && scope.pendingCount() == 0,
                    "scoped metadata publications must retire before completion");
            completed = true;
        };
        if (file) {
            const QFileInfo info(path);
            placement.filePath = screenshotClipboardFilePath(path);
            placement.fileSize = info.size();
            placement.fileModifiedMs = info.lastModified().toUTC().toMSecsSinceEpoch();
            auto* mime = new QMimeData;
            mime->setUrls({QUrl::fromLocalFile(path)});
            setScreenshotClipboardPlacement(*mime, placement);
            appearance.filePath = placement.filePath;
            appearance.fileSize = placement.fileSize;
            appearance.fileModifiedMs = placement.fileModifiedMs;
            setScreenshotClipboardAppearance(*mime, appearance);
            handle = scope.commitMimeData(QApplication::clipboard(), &receiver, mime, completion);
        } else {
            handle = scope.commit(
                QApplication::clipboard(), &receiver,
                ScreenshotClipboardService::prepareImage(image(), {}, placement, appearance),
                completion);
        }
        require(handle.isValid() && scope.pendingCount() == 1,
                "scoped metadata publication must be tracked");
        processUntil([&] { return completed; });
        auto snapshot = ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(), 1);
        require(snapshot.has_value(), "snapshot scoped clipboard publication");
        const auto content = ScreenshotClipboardContentReader::decode(std::move(*snapshot));
        const bool pixelsPreserved = content && samePixels(content->image, image());
        if (!content || !content->appearance || !content->placement ||
            content->appearance->borderAppearance != appearance.borderAppearance ||
            content->placement->windowRect != placement.windowRect ||
            content->placement->filePath != placement.filePath ||
            content->image.size() != placement.rasterSize || !pixelsPreserved) {
            std::cerr << "scoped publication file=" << file << " content=" << bool(content)
                      << " appearance=" << bool(content && content->appearance)
                      << " placement=" << bool(content && content->placement)
                      << " pixels=" << pixelsPreserved;
            if (content) {
                std::cerr << " image=" << content->image.width() << ',' << content->image.height();
                if (content->placement)
                    std::cerr << " path=" << content->placement->filePath.toStdString()
                              << " expected=" << placement.filePath.toStdString()
                              << " rect=" << content->placement->windowRect.x() << ','
                              << content->placement->windowRect.y() << ','
                              << content->placement->windowRect.width() << ','
                              << content->placement->windowRect.height();
            }
            std::cerr << '\n';
        }
        require(content && content->appearance &&
                    content->appearance->borderAppearance == appearance.borderAppearance &&
                    content->placement && content->placement->windowRect == placement.windowRect &&
                    content->placement->filePath == placement.filePath &&
                    content->image.size() == placement.rasterSize && pixelsPreserved,
                "retiring scoped image and file publications must preserve placement and pixels");
    }
}
void publicationOrderAndCancellation() {
    QObject receiver;
    auto newer = fixture();
    newer.windowRect.translate(30, 40);
    newer.placement.position += QPointF(30, 40);
    const auto oldId = ScreenshotClipboardService::reservePublication();
    const auto newId = ScreenshotClipboardService::reservePublication();
    int callbacks = 0;
    auto newHandle = ScreenshotClipboardService::commit(
        QApplication::clipboard(), &receiver,
        ScreenshotClipboardService::prepareImage(image(), {}, newer, appearanceFixture()), newId,
        [&](ScreenshotClipboardCommitResult result) {
            require(result.succeeded(), "new publication failed");
            ++callbacks;
        });
    auto oldHandle = ScreenshotClipboardService::commit(
        QApplication::clipboard(), &receiver,
        ScreenshotClipboardService::prepareImage(image(), {}, fixture()), oldId,
        [&](ScreenshotClipboardCommitResult result) {
            require(result.succeeded(), "superseded publication failed");
            ++callbacks;
        });
    require(newHandle.isValid() && oldHandle.isValid(), "ordered publication not queued");
    processUntil([&] { return callbacks == 2; });
    auto captured = ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(), 1);
    require(captured && captured->appearance && captured->placement &&
                captured->placement->windowRect == newer.windowRect,
            "older export overwrote the latest image placement");

    ScreenshotClipboardCommitResult cancelled;
    bool done = false;
    auto handle = ScreenshotClipboardService::commit(
        QApplication::clipboard(), &receiver,
        ScreenshotClipboardService::prepareImage(image(), {}, fixture()),
        [&](ScreenshotClipboardCommitResult result) {
            cancelled = result;
            done = true;
        });
    handle.cancel();
    processUntil([&] { return done; });
    require(cancelled.failure == ScreenshotClipboardCommitFailure::Cancelled &&
                cancelled.attempts == 0,
            "cancelled publication must not touch image or metadata");
    captured = ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(), 1);
    require(captured && captured->appearance && captured->placement &&
                captured->placement->windowRect == newer.windowRect,
            "cancelled publication replaced metadata");
    QApplication::clipboard()->setText(QStringLiteral("external replacement"));
    auto replacement = ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(), 1);
    require(replacement && !replacement->placement && !replacement->appearance,
            "external content retained old placement");
}
void publishNativeImage() {
    QObject receiver;
    bool done = false;
    ScreenshotClipboardCommitResult result;
    auto handle = ScreenshotClipboardService::commit(
        QApplication::clipboard(), &receiver,
        ScreenshotClipboardService::prepareImage(image(), {}, fixture(), appearanceFixture()),
        [&](ScreenshotClipboardCommitResult completed) {
            result = completed;
            done = true;
        });
    require(handle.isValid(), "native image publication must be queued");
    processUntil([&] { return done; });
    require(result.succeeded(), "native image copy failed");
}
void nativeRead() {
    const auto snapshot = ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(), 1);
    require(snapshot.has_value(), "native content absent");
    const auto earlyPlacement = snapshotScreenshotClipboardPlacement(QApplication::clipboard());
    require(earlyPlacement && earlyPlacement->windowRect == fixture().windowRect,
            "bounded early clipboard metadata snapshot failed");
    const auto content = ScreenshotClipboardContentReader::decode(*snapshot);
    require(content && content->placement &&
                content->placement->windowRect == fixture().windowRect &&
                content->image.size() == image().size() && content->appearance &&
                content->appearance->borderAppearance == appearanceFixture().borderAppearance &&
                samePixels(content->image, image()),
            "native cross-process metadata roundtrip failed");
}
void runChild(const QStringList& args) {
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(), args);
    // Native clipboard requests can invoke the owner's lazy Qt provider.
    // Keep its GUI event loop running while the other process reads.
    processUntil([&] { return child.state() == QProcess::NotRunning; });
    if (child.exitCode() != 0)
        std::cerr << child.readAllStandardError().constData();
    require(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0,
            "native child failed");
}
void publishRichText(bool expectRetry) {
    auto* clipboard = QApplication::clipboard();
    const QString plain = QStringLiteral("Snow \u2603\nSecond line");
    const QString html = QStringLiteral("<html><body><!--StartFragment--><b>\u2603</b>"
                                        "<!--EndFragment--></body></html>");
    const QString custom = QStringLiteral("application/x-snow-shot-table-html");
    auto mime = std::make_unique<QMimeData>();
    mime->setText(plain);
    mime->setHtml(html);
    mime->setData(custom, "<table></table>");
    QObject receiver;
    bool done = false;
    const auto id = ScreenshotClipboardService::reservePublication(clipboard);
    const auto handle = ScreenshotClipboardService::publishMimeData(
        clipboard, &receiver, std::move(mime), id, [&](ScreenshotClipboardCommitResult result) {
            require(result.succeeded() && !result.superseded &&
                        (!expectRetry || result.attempts > 1),
                    "rich text copy completes");
            done = true;
        });
    require(handle.isValid() && done != expectRetry,
            "a busy clipboard yields to the event loop and an available clipboard publishes now");
    processUntil([&] { return done; });
    const auto* result = clipboard->mimeData();
    require(
        result && result->text() == plain &&
            result->html().contains(QStringLiteral("<b>\u2603</b>")) &&
            result->data(custom).startsWith("<table></table>"),
        "plain Unicode text, HTML and the private table representation all survive publication");
    require(ScreenshotClipboardService::publicationCurrent(id),
            "the commit recognizes its own change");
    clipboard->setText(QStringLiteral("later copy"));
    require(!ScreenshotClipboardService::publicationCurrent(id),
            "a later write outside the service supersedes a queued close");
}

#ifdef Q_OS_WIN
void withLockedClipboard(const std::function<void(std::jthread&)>& run) {
    std::atomic_bool locked{false};
    std::jthread locker([&](std::stop_token stop) {
        bool opened = false;
        for (int i = 0; i < 500 && !opened && !stop.stop_requested(); ++i) {
            opened = OpenClipboard(nullptr) != FALSE;
            if (!opened)
                QThread::msleep(1);
        }
        locked.store(opened);
        while (opened && !stop.stop_requested())
            QThread::msleep(1);
        if (opened)
            CloseClipboard();
    });
    processUntil([&] { return locked.load(); });
    run(locker);
}
void whileClipboardBusy(const std::function<void()>& publish) {
    withLockedClipboard([&](std::jthread& locker) {
        QObject timerReceiver;
        QTimer::singleShot(40, &timerReceiver, [&] { locker.request_stop(); });
        publish();
    });
}
#endif

void nativeRoundtrip() {
    auto* clipboard = QApplication::clipboard();
    ensureScreenshotClipboardPlacementMimeSupport();
    ensureScreenshotClipboardAppearanceMimeSupport();
    auto saved = std::make_unique<QMimeData>();
    if (const auto* mime = clipboard->mimeData()) {
        for (const auto& format : mime->formats())
            saved->setData(format, mime->data(format));
        if (mime->hasImage())
            saved->setImageData(mime->imageData());
    }
    struct Restore {
        QClipboard* clipboard;
        std::unique_ptr<QMimeData>& saved;
        ~Restore() {
            clipboard->setMimeData(saved.release());
            QCoreApplication::processEvents();
#if defined(Q_OS_WIN)
            using Flush = HRESULT(WINAPI*)();
            const auto module = GetModuleHandleW(L"ole32.dll");
            const auto flush =
                module ? reinterpret_cast<Flush>(GetProcAddress(module, "OleFlushClipboard"))
                       : nullptr;
            if (flush)
                static_cast<void>(flush());
#endif
        }
    } restore{clipboard, saved};
    scopedPublicationsPreservePlacement();
    publicationOrderAndCancellation();
    publishNativeImage();
#if defined(Q_OS_WIN)
    withLockedClipboard([](std::jthread& locker) {
        // The native snapshot initially fails. Qt can read the same publication
        // as soon as the other thread releases it, including both private formats.
        std::jthread release([&] {
            QThread::msleep(30);
            locker.request_stop();
        });
        const auto snapshot =
            ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(), 1);
        require(snapshot && snapshot->placement && snapshot->appearance,
                "clipboard read after contention must preserve both private metadata formats");
    });
#endif
    runChild({QStringLiteral("--native-read")});
    runChild({QStringLiteral("--native-image-producer")});
    nativeRead();
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("copied.png"));
    require(image().save(path, "PNG"), "native file fixture");
#if defined(Q_OS_WIN)
    whileClipboardBusy([&] { publishFile(path, true); });
    whileClipboardBusy([&] { publishRichText(true); });
    publishFile(path);
#else
    publishFile(path);
#endif
    runChild({QStringLiteral("--native-read")});
    // Qt must materialize the private native type before the publisher exits.
    runChild({QStringLiteral("--native-producer"), path});
    nativeRead();
}
} // namespace
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        const auto args = app.arguments();
        if (args.contains(QStringLiteral("--native-read")))
            nativeRead();
        else if (args.contains(QStringLiteral("--native-producer")))
            publishFile(args.last());
        else if (args.contains(QStringLiteral("--native-image-producer")))
            publishNativeImage();
        else if (args.contains(QStringLiteral("--native-roundtrip")))
            nativeRoundtrip();
        else {
            require(QGuiApplication::platformName() == QStringLiteral("offscreen"),
                    "clipboard placement unit tests require the offscreen platform");
            codecAndRecovery();
            payloadUsesRequestedEncoding();
            contentAndPayload();
            appearanceUsesIndependentRasterLimits();
            appearanceCodecAndContent();
            generalUrlsPreserveQtPublication();
            publishRichText(false);
#if defined(Q_OS_WIN)
            windowsFilePayloadPreservesShellFormats();
#endif
#if !defined(Q_OS_WIN)
            scopedPublicationsPreservePlacement();
            publicationOrderAndCancellation();
#endif
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
