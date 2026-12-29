#include "snow_shot/storage/pinnedwindowrepository.h"
#include "snow_shot/image/screenshotresultcompositor.h"
#include "snow_shot/presentation/screenshotselectionshadowrenderer.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snowimageqtcodec.h"
#include "pinned_animation_fixtures.h"
#include "warning_counter.h"

#include <QCoreApplication>
#include <QBuffer>
#include <QColor>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>

#include <atomic>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <future>
#include <iostream>
#include <memory>

namespace storage = snow_shot::storage;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

QImage patternedImage(const QSize& size, int seed) {
    QImage image(size, QImage::Format_ARGB32);
    for (int y = 0; y < size.height(); ++y) {
        for (int x = 0; x < size.width(); ++x) {
            image.setPixel(x, y,
                           qRgb((x * 7 + seed) % 256, (y * 13 + seed * 3) % 256,
                                ((x + y) * 5 + seed * 11) % 256));
        }
    }
    return image;
}

struct TrackedImageOwner final {
    QImage image;
    std::shared_ptr<int> lifetime = std::make_shared<int>(0);
};

QImage trackedImage(std::weak_ptr<int>* lifetime, int seed) {
    auto* owner = new TrackedImageOwner{patternedImage(QSize(33, 17), seed)};
    *lifetime = owner->lifetime;
    return QImage(
        owner->image.bits(), owner->image.width(), owner->image.height(),
        owner->image.bytesPerLine(), owner->image.format(),
        [](void* data) { delete static_cast<TrackedImageOwner*>(data); }, owner);
}

bool samePixels(const QImage& first, const QImage& second) {
    if (first.size() != second.size())
        return false;
    // QImage equality also checks color metadata. These round trips assert the
    // pixel contents independently of the decoder's explicit sRGB tag.
    const auto firstArgb = first.convertToFormat(QImage::Format_ARGB32);
    const auto secondArgb = second.convertToFormat(QImage::Format_ARGB32);
    const auto rowBytes = static_cast<std::size_t>(first.width()) * sizeof(QRgb);
    for (int row = 0; row < first.height(); ++row) {
        if (std::memcmp(firstArgb.constScanLine(row), secondArgb.constScanLine(row), rowBytes) != 0)
            return false;
    }
    return true;
}

storage::PinnedWindowRecord recordWithId(const QString& id, const QImage& image) {
    storage::PinnedWindowRecord value;
    value.id = id;
    value.image = image;
    value.nativeGeometry = QRect(0, 0, 2, 2);
    value.canvasSourceRect = QRectF(0, 0, 2, 2);
    value.contentCanvasRect = QRectF(0, 0, 2, 2);
    value.surfaceCanvasRect = QRectF(0, 0, 2, 2);
    value.initialWindowSize = image.size();
    value.screenDpi = 1.0;
    value.firstCreationTextDpi = 1.0;
    value.scalePercent = 100.0;
    value.opacityPercent = 100;
    return value;
}

void thumbnailSourcesAreBounded() {
    const QImage original = patternedImage(QSize(1024, 512), 7);
    for (auto format :
         {snow::image::Format::png, snow::image::Format::jpeg, snow::image::Format::webp}) {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        require(buffer.open(QIODevice::WriteOnly) &&
                    snow_shot::image_codec::encodeToDevice(original, &buffer, format, {}),
                "encode thumbnail fixture");
        QSize naturalSize;
        const auto thumbnail =
            snow_shot::image_codec::decodeThumbnail(bytes, format, QSize(80, 60), &naturalSize);
        if (thumbnail.size() != QSize(80, 40) || naturalSize != original.size())
            std::cerr << "thumbnail format=" << static_cast<int>(format)
                      << " image=" << thumbnail.width() << 'x' << thumbnail.height()
                      << " natural=" << naturalSize.width() << 'x' << naturalSize.height() << '\n';
        require(thumbnail.size() == QSize(80, 40) && naturalSize == original.size(),
                "native thumbnail decoding preserves natural size and aspect ratio");
        require(snow_shot::image_codec::decodeThumbnail(bytes, format, QSize(80, 60), nullptr,
                                                        [] { return true; })
                    .isNull(),
                "cancelled thumbnails must not decode");
    }
    QTemporaryDir directory;
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    require(repository.upsert(recordWithId(id, original)).success, "seed thumbnail source");
    const auto resident = repository.loadThumbnailSource(id, QSize(120, 100));
    require(resident && resident->naturalSize == original.size() &&
                resident->image.size() == QSize(120, 60),
            "resident source thumbnails are bounded without modifying the source");
    require(repository.flush().success, "persist thumbnail source");
    storage::PinnedWindowRepository reopened(directory.path());
    const auto persisted = reopened.loadThumbnailSource(id, QSize(120, 100));
    const auto full = reopened.loadPreviewSource(id);
    require(persisted && persisted->naturalSize == original.size() &&
                persisted->image.size() == QSize(120, 60) && full &&
                full->image.size() == original.size(),
            "persisted thumbnail requests leave full-resolution source loading intact");
    require(!reopened.loadThumbnailSource(id, QSize(120, 100), [] { return true; }),
            "cancelled source requests must not read payloads");
}

void editablePinCroppedImageRoundTrip() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(12, 6), 3));
    record.canvasSession = QByteArrayLiteral("full session with undo and redo");
    require(repository.upsert(record).success && repository.flush().success,
            "write an editable pin with only its cropped background");
    auto loaded = repository.loadRecord(id);
    require(loaded && samePixels(loaded->image, record.image) &&
                loaded->canvasSession == record.canvasSession,
            "cropped background and editable session round trip independently");
    loaded->canvasSession = QByteArrayLiteral("updated undo stack");
    require(repository.updateState(*loaded).success && repository.flush().success,
            "document-only updates retain the cropped background");
    const auto sourcePath = repository.imagePath(id);
    require(sourcePath.has_value(), "editable pin has a cropped source file");
    const auto samplingPath =
        QFileInfo(*sourcePath).dir().filePath(QStringLiteral("canvas_sampling.bin"));
    require(!QFileInfo::exists(samplingPath), "editable pins do not write sampling images");

    QFile manifest(directory.filePath(QStringLiteral("pinned_windows_v2/index.json")));
    require(manifest.open(QIODevice::ReadOnly), "read editable pin manifest");
    auto root = QJsonDocument::fromJson(manifest.readAll()).object();
    manifest.close();
    auto records = root.value(QStringLiteral("records")).toArray();
    auto legacy = records.at(0).toObject();
    auto payloads = legacy.value(QStringLiteral("payloads")).toObject();
    require(payloads.size() == 3 && payloads.contains(QStringLiteral("directory")) &&
                payloads.contains(QStringLiteral("image")) &&
                payloads.contains(QStringLiteral("canvas_session")),
            "editable pins store just the composed background and drawing session");
    payloads.insert(QStringLiteral("canvas_sampling"), QStringLiteral("canvas_sampling.bin"));
    legacy.insert(QStringLiteral("payloads"), payloads);
    records.replace(0, legacy);
    root.insert(QStringLiteral("records"), records);
    require(manifest.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "write a legacy sampling descriptor");
    const auto bytes = QJsonDocument(root).toJson();
    require(manifest.write(bytes) == bytes.size(), "legacy fixture writes");
    manifest.close();
    for (const bool withObsoleteFile : {false, true}) {
        if (withObsoleteFile) {
            QFile obsolete(samplingPath);
            require(obsolete.open(QIODevice::WriteOnly) && obsolete.write("invalid") == 7,
                    "write an unreadable obsolete sampling payload");
        }
        storage::PinnedWindowRepository restarted(directory.path(), false);
        loaded = restarted.loadRecord(id);
        require(loaded && samePixels(loaded->image, record.image) &&
                    loaded->canvasSession == QByteArrayLiteral("updated undo stack"),
                "legacy pins restore without reading missing or corrupt sampling images");
        require(!restarted.loadRecord(id, [](qint64) { return false; }),
                "cropped background still obeys allocation admission");
    }

    payloads.insert(QStringLiteral("unknown_mask"), QStringLiteral("mask.bin"));
    legacy.insert(QStringLiteral("payloads"), payloads);
    records.replace(0, legacy);
    root.insert(QStringLiteral("records"), records);
    require(manifest.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "write an unsupported payload descriptor");
    const auto unsupported = QJsonDocument(root).toJson();
    require(manifest.write(unsupported) == unsupported.size(), "unsupported fixture writes");
    manifest.close();
    storage::PinnedWindowRepository restarted(directory.path(), false);
    require(!restarted.loadRecord(id) && !restarted.loadPreviewSource(id),
            "unknown payloads must not expose unprocessed image pixels");
}

void legacyPinsSurviveFailedMaskReads() {
    QTemporaryDir directory;
    const auto plain = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto masked = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto image = patternedImage(QSize(60, 40), 3);
    const auto name = QStringLiteral("result_style.bin");
    QString source;
    QString plainStyle;
    {
        storage::PinnedWindowRepository seed(directory.path(), true, 30000);
        for (const auto& id : {plain, masked}) {
            auto record = recordWithId(id, image);
            record.canvasSourceRect = record.contentCanvasRect = record.surfaceCanvasRect =
                QRectF(image.rect());
            require(seed.upsert(record).success, "seed two legacy pins");
        }
        require(seed.flush().success && seed.imagePath(plain) && seed.imagePath(masked),
                "persist both legacy images");
        plainStyle = QFileInfo(*seed.imagePath(plain)).dir().filePath(name);
        source = *seed.imagePath(masked);
    }
    QFile manifest(directory.filePath(QStringLiteral("pinned_windows_v2/index.json")));
    require(manifest.open(QIODevice::ReadOnly), "read the two-pin index");
    auto index = QJsonDocument::fromJson(manifest.readAll()).object();
    manifest.close();
    auto records = index.value(QStringLiteral("records")).toArray();
    for (auto item : records) {
        auto record = item.toObject();
        auto payloads = record.value(QStringLiteral("payloads")).toObject();
        payloads.insert(QStringLiteral("result_style"), name);
        record.insert(QStringLiteral("payloads"), payloads);
        item = record;
    }
    index.insert(QStringLiteral("records"), records);
    const auto bytes = QJsonDocument(index).toJson();
    require(manifest.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                manifest.write(bytes) == bytes.size(),
            "attach both legacy style descriptors");
    manifest.close();
    const auto writeStyle = [](const QString& path, const QByteArray& geometry) {
        QFile file(path);
        require(file.open(QIODevice::WriteOnly), "open legacy style");
        QDataStream stream(&file);
        stream.setVersion(QDataStream::Qt_6_11);
        stream << 0 << 0 << QColor(Qt::black) << quint32(0x53535247) << quint8(1) << qreal(1)
               << geometry;
        require(stream.status() == QDataStream::Ok, "write legacy style");
    };
    {
        storage::PinnedWindowRepository writer(directory.path(), true, 30000);
        require(!writer.loadRecord(plain) && !writer.loadPreviewSource(plain) &&
                    writer.needsFileMigration(plain),
                "an unavailable style must block access until it can be verified");
        writeStyle(plainStyle, {});
        const auto preview = writer.loadPreviewSource(plain);
        const auto recovered = writer.loadRecord(plain);
        require(preview && recovered && samePixels(preview->image, image) &&
                    samePixels(recovered->image, image) && !writer.needsFileMigration(plain) &&
                    writer.imagePath(plain),
                "recheck a repaired plain style in the same repository without replacing pixels");
        require(!writer.loadRecord(masked) && !writer.loadPreviewSource(masked) &&
                    !writer.loadThumbnailSource(masked, QSize(30, 20)) &&
                    !writer.imagePath(masked) && !writer.revealPath(masked),
                "a missing style blocks all access to the original pixels");
        require(writer.flush().success && !QFileInfo::exists(plainStyle),
                "the ordinary pin triggers an index rewrite");
    }
    const auto maskStyle = QFileInfo(source).dir().filePath(name);
    const ScreenshotRegionGeometry region(QRegion(image.rect()).subtracted(QRect(15, 10, 30, 20)));
    writeStyle(maskStyle, QJsonDocument(region.toJson()).toJson(QJsonDocument::Compact));
    const auto verifyCacheReleased = [] {
        const auto stats = ScreenshotSelectionShadowRenderer::diagnosticsForCurrentThread();
        require(stats.regionCacheRetainedBytes == 0 && stats.regionPathCacheElements == 0,
                "legacy pin reads release the worker's temporary mask and contour");
    };
    {
        storage::PinnedWindowRepository writer(directory.path(), true, 30000);
        ScreenshotSelectionShadowRenderer::resetCacheForCurrentThread();
        snow_shot::image::testing::failNextRegionMaskAllocation();
        require(!writer.loadRecord(masked) && writer.flush().success &&
                    QFileInfo::exists(maskStyle) && QFileInfo::exists(source) &&
                    !writer.imagePath(masked),
                "a failed mask allocation must leave the legacy files intact");
        verifyCacheReleased();
    }
    {
        storage::PinnedWindowRepository retry(directory.path(), true, 30000);
        const auto thumbnail = retry.loadThumbnailSource(masked, QSize(30, 20));
        require(thumbnail && thumbnail->image.pixelColor(15, 10).alpha() == 0,
                "a legacy thumbnail uses the full-resolution mask");
        verifyCacheReleased();
        const auto pin = retry.loadRecord(masked);
        require(pin && pin->image.pixelColor(30, 20).alpha() == 0 &&
                    pin->image.pixelColor(5, 5) == image.pixelColor(5, 5) &&
                    retry.flush().success && !QFileInfo::exists(maskStyle),
                "retry migration only after a successful masked render");
        verifyCacheReleased();
    }
    storage::PinnedWindowRepository reader(directory.path(), false);
    const auto pin = reader.loadRecord(masked);
    require(reader.loadRecord(plain) && pin && pin->image.pixelColor(30, 20).alpha() == 0,
            "both pins survive restart with the hole preserved");
}

void legacyPinStylesMigrateOnce() {
    enum class Source { Plain, Masked, DoubleResolution, File, Text };
    const auto renderText = [](const storage::PinnedWindowRecord& pin,
                               const std::function<bool(qint64)>&,
                               const std::function<bool()>& cancelled) {
        require(pin.originalText == QStringLiteral("legacy text"),
                "restore the text before masking");
        if (cancelled && cancelled())
            return QImage{};
        return patternedImage(QSize(180, 80), 3);
    };
    for (const auto kind :
         {Source::Plain, Source::Masked, Source::DoubleResolution, Source::File, Source::Text}) {
        const bool masked = kind != Source::Plain;
        const int scale = kind == Source::DoubleResolution ? 2 : 1;
        const QSize canvasSize(60, 40);
        const QRect hole(8, 6, 16, 10);
        QTemporaryDir directory;
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto record = recordWithId(id, patternedImage(canvasSize * scale, 3));
        record.canvasSourceRect = QRectF(QPoint(100, -20), canvasSize);
        if (kind == Source::File || kind == Source::Text) {
            record.canvasSourceRect.moveTop(20);
            const auto original = patternedImage(QSize(180, 80), 3);
            record.image = original.copy(record.canvasSourceRect.toRect());
            if (kind == Source::File) {
                record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
                record.originalFileName = QStringLiteral("input.png");
                record.originalFileBytes = snow_shot::image_codec::encodePng(original);
            } else {
                record.sourceKind = storage::PinnedWindowSourceKind::ClipboardText;
                record.originalText = QStringLiteral("legacy text");
            }
        }
        record.contentCanvasRect = record.canvasSourceRect;
        record.surfaceCanvasRect =
            masked ? record.canvasSourceRect.adjusted(-4, -4, 4, 4) : record.canvasSourceRect;
        record.initialWindowSize = record.surfaceCanvasRect.size().toSize();
        record.canvasSession = QByteArrayLiteral("editable document");
        record.cropRect = QRectF(10, 8, 32, 20);
        QString source;
        {
            storage::PinnedWindowRepository seed(directory.path(), true, 30000);
            require(seed.upsert(record).success && seed.flush().success && seed.revealPath(id),
                    "seed a legacy pin");
            source = *seed.revealPath(id);
        }
        QFile manifest(directory.filePath(QStringLiteral("pinned_windows_v2/index.json")));
        const auto readIndex = [&] {
            require(manifest.open(QIODevice::ReadOnly), "read pin index");
            const auto index = QJsonDocument::fromJson(manifest.readAll()).object();
            manifest.close();
            return index;
        };
        auto index = readIndex();
        auto item = index.value(QStringLiteral("records")).toArray().first().toObject();
        auto payloads = item.value(QStringLiteral("payloads")).toObject();
        const auto name = QStringLiteral("result_style.bin");
        payloads.insert(QStringLiteral("result_style"), name);
        item.insert(QStringLiteral("payloads"), payloads);
        index.insert(QStringLiteral("records"), QJsonArray{item});
        const auto bytes = QJsonDocument(index).toJson();
        require(manifest.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                    manifest.write(bytes) == bytes.size(),
                "write the old payload descriptor");
        manifest.close();
        QFile file(QFileInfo(source).dir().filePath(name));
        require(file.open(QIODevice::WriteOnly) && file.write("invalid") == 7,
                "write a malformed old style");
        file.close();
        {
            storage::PinnedWindowRepository corrupt(directory.path(), false);
            require(!corrupt.loadRecord(id) && !corrupt.loadPreviewSource(id) &&
                        !corrupt.imagePath(id),
                    "never expose a source with an unreadable mask");
        }
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "write legacy style");
        QDataStream stream(&file);
        stream.setVersion(QDataStream::Qt_6_11);
        QByteArray geometry;
        if (masked) {
            const ScreenshotRegionGeometry region(
                QRegion(QRect(QPoint(), canvasSize)).subtracted(hole));
            geometry = QJsonDocument(region.toJson()).toJson(QJsonDocument::Compact);
        }
        stream << 0 << 0 << QColor(0x33, 0x33, 0x33) << quint32(0x53535247)
               << quint8(masked ? 4 : 1) << qreal(1) << geometry;
        if (masked)
            stream << 0 << quint8(1) << 4 << QColor(Qt::red) << 0;
        require(stream.status() == QDataStream::Ok, "encode legacy style");
        file.close();
        const auto verify = [&](const storage::PinnedWindowRecord& pin) {
            require(pin.sourceKind == storage::PinnedWindowSourceKind::ImageData &&
                        pin.originalFilePath.isEmpty() && pin.originalText.isEmpty() &&
                        pin.canvasSourceRect == record.surfaceCanvasRect &&
                        pin.contentCanvasRect == record.surfaceCanvasRect &&
                        pin.surfaceCanvasRect == record.surfaceCanvasRect &&
                        pin.image.size() == record.initialWindowSize * scale &&
                        pin.canvasSession == record.canvasSession &&
                        pin.cropRect == record.cropRect->translated(masked ? 4 * scale : 0,
                                                                    masked ? 4 * scale : 0),
                    "migrate the source bounds and crop once without moving the drawing session");
            if (masked)
                require(pin.image.pixelColor(20 * scale, 15 * scale).alpha() == 0 &&
                            pin.image.pixelColor(2 * scale, 24 * scale) == Qt::red &&
                            pin.image.pixelColor(50 * scale, 36 * scale) ==
                                record.image.pixelColor(46 * scale, 32 * scale),
                        "bake the old border and mask into the selected pixels");
            else
                require(samePixels(pin.image, record.image), "leave an already composed pin alone");
        };
        {
            storage::PinnedWindowRepository reader(directory.path(), false);
            if (kind == Source::Text) {
                reader.setLegacyTextRenderer([](const storage::PinnedWindowRecord&,
                                                const std::function<bool(qint64)>&,
                                                const std::function<bool()>& cancelled) {
                    require(cancelled && !cancelled(), "legacy text receives preview cancellation");
                    return QImage{};
                });
                require(!reader.loadPreviewSource(id, {}, [] { return false; }),
                        "a failed text render cannot publish an unmasked preview");
            }
            reader.setLegacyTextRenderer(renderText);
            require(!reader.loadRecord(id, [](qint64) { return false; }),
                    "legacy images must respect allocation admission");
            const auto preview = reader.loadPreviewSource(id);
            const auto thumbnail = reader.loadThumbnailSource(id, QSize(34, 24));
            const auto loaded = reader.loadRecord(id);
            require(
                loaded && preview && thumbnail && samePixels(preview->image, loaded->image) &&
                    thumbnail->naturalSize == record.initialWindowSize * scale &&
                    (!masked || (!reader.imagePath(id) && !reader.revealPath(id) &&
                                 thumbnail->image.pixelColor(10, 7).alpha() == 0)),
                "legacy previews and thumbnails must respect the same mask as the restored pin");
            verify(*loaded);
        }
        {
            storage::PinnedWindowRepository writer(directory.path(), true, 30000);
            writer.setLegacyTextRenderer(renderText);
            require(writer.needsFileMigration(id) == masked,
                    "only unbaked pins need preparation for file actions");
            // A second reader supplies the composed image without migrating the
            // writer's descriptor, as when admission was deferred by a full queue.
            const bool deferred = kind == Source::DoubleResolution;
            storage::PinnedWindowRepository reader(directory.path(), false);
            const auto loaded = deferred ? reader.loadRecord(id) : writer.loadRecord(id);
            require(loaded.has_value(), "load a composed legacy pin");
            if (deferred) {
                auto peer = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                         patternedImage({4, 4}, 9));
                require(writer.upsert(peer).success && writer.needsFileMigration(id),
                        "a deferred migration shares the batch with an ordinary pin");
                int publications = 0;
                writer.setChangedCallback([&] { ++publications; });
                const auto revision = writer.revision();
                const auto closed = writer.closeWindowsDeferred({peer, *loaded});
                writer.setChangedCallback({});
                require(closed.success && publications == 1 && writer.revision() == revision + 1 &&
                            writer.summary(id)->ignored && writer.summary(peer.id)->ignored &&
                            writer.summary(id)->activitySequence >
                                writer.summary(peer.id)->activitySequence,
                        "publish the composed image and both close transitions together");
            } else {
                require(writer.updateState(*loaded).success,
                        "queue a legacy pin alongside a state update");
            }
            if (kind == Source::Masked) {
                const auto path = manifest.fileName();
                const auto backup = path + QStringLiteral(".bak");
                require(QFile::rename(path, backup) && QDir().mkpath(path) &&
                            !writer.flush().success && file.exists() && QFileInfo::exists(source) &&
                            writer.needsFileMigration(id) && !writer.imagePath(id) &&
                            !writer.revealPath(id),
                        "a failed index commit preserves the previous source and mask");
                require(QDir().rmdir(path) && QFile::rename(backup, path),
                        "unblock the legacy index commit");
                storage::PinnedWindowRepository previous(directory.path(), false);
                const auto old = previous.loadRecord(id);
                require(old.has_value(),
                        "the previous index still loads after an interrupted commit");
                verify(*old);
            }
            require(writer.flush().success, "commit a migrated pin");
            verify(*loaded);
            require(!file.exists() && writer.imagePath(id) && !writer.needsFileMigration(id) &&
                        writer.revealPath(id) == writer.imagePath(id) &&
                        QFileInfo::exists(source) == !masked,
                    "prune obsolete files only after the new manifest is committed");
        }
        require(!readIndex()
                     .value(QStringLiteral("records"))
                     .toArray()
                     .first()
                     .toObject()
                     .value(QStringLiteral("payloads"))
                     .toObject()
                     .contains(QStringLiteral("result_style")),
                "migrated pins no longer depend on legacy payloads");
        storage::PinnedWindowRepository reopened(directory.path(), false);
        const auto restored = reopened.loadRecord(id);
        require(restored.has_value(), "reopen the migrated pin");
        verify(*restored);
    }
}

void imagePathsResolveOnlyPersistedImages() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(12, 6), 3));
    require(!repository.imagePath(id) && !repository.imagePath(QStringLiteral("../invalid")),
            "unknown and invalid pins have no image file path");
    require(repository.upsert(record).success && repository.flush().success,
            "persist an image for path lookup");
    const auto path = repository.imagePath(id);
    require(path && QFileInfo(*path).isAbsolute() && QFileInfo(*path).isFile() &&
                QFileInfo(*path).fileName() == QStringLiteral("source.png"),
            "image path lookup returns the complete persisted image filename");
    repository.suspendWrites(true);
    require(!repository.imagePath(id), "storage relocation suspends image path resolution");
    repository.suspendWrites(false);
    require(repository.imagePath(id) == path, "image path lookup resumes after relocation");
    require(QFile::remove(*path), "remove the image path fixture");
    require(!repository.imagePath(id), "a missing image never resolves to its containing folder");

    const auto textId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto text = recordWithId(textId, {});
    text.sourceKind = storage::PinnedWindowSourceKind::ClipboardText;
    text.originalText = QStringLiteral("Pinned text");
    text.initialWindowSize = QSize(120, 60);
    require(repository.create(text).success && repository.flush().success &&
                !repository.imagePath(textId),
            "text payloads cannot be copied as image file paths");

    const QString originalPath = directory.filePath(QStringLiteral("selected image.png"));
    require(record.image.save(originalPath), "write an imported image path fixture");
    record.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
    record.originalFilePath = originalPath;
    record.originalFileName = QFileInfo(originalPath).fileName();
    require(repository.create(record).success && repository.flush().success &&
                QFile::remove(originalPath),
            "persist an imported image and remove its original file");
    const auto importedPath = repository.imagePath(record.id);
    require(importedPath && *importedPath != originalPath && QFileInfo(*importedPath).isFile(),
            "imported image paths use the retained file after the original disappears");

    const auto fixture = pinned_animation_fixtures::images().front();
    const auto animation = snow_shot::image_codec::decodeAnimationSource(fixture.bytes);
    require(animation && animation->isAnimated(), "decode an animated image path fixture");
    auto animated =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), animation->firstFrame);
    animated.animationSource = animation;
    require(repository.create(animated).success && repository.flush().success,
            "persist an animation for image path lookup");
    const auto animatedPath = repository.imagePath(animated.id);
    require(animatedPath && QFileInfo(*animatedPath).suffix() == animation->format,
            "animated pins resolve the retained animation rather than a preview frame");
}

void pinnedTextStyleMetadataRoundTrips() {
    QTemporaryDir directory;
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, {});
    record.sourceKind = storage::PinnedWindowSourceKind::ClipboardText;
    record.originalText = QStringLiteral("Captured styled text");
    record.originalFileName = QStringLiteral("styled-source.txt");
    record.createdUtc = QDateTime::fromString(QStringLiteral("2026-10-14T00:00:00Z"), Qt::ISODate);
    record.initialWindowSize = QSize(320, 80);
    storage::PinnedTextStyle style;
    style.fontFamily = QStringLiteral("Arial");
    style.maximumWidth = 320;
    style.fontSize = 24;
    style.textColor = QColor(255, 0, 0, 128);
    style.backgroundColor = Qt::transparent;
    record.textStyle = style;
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        require(repository.upsert(record).success && repository.flush().success,
                "persist styled text");
        const auto preview = repository.loadPreviewSource(id);
        require(preview && preview->textStyle == style &&
                    preview->originalFileName == record.originalFileName &&
                    preview->createdUtc == record.createdUtc,
                "preview sources retain text style, original filename, and creation time");
        const auto revision = repository.previewSourceRevision(id);
        auto state = *repository.loadRecord(id);
        state.textStyle.reset();
        state.opacityPercent = 70;
        require(repository.updateState(state).success && repository.flush().success,
                "state-only style update");
        require(repository.loadRecord(id)->textStyle == style &&
                    repository.previewSourceRevision(id) == revision,
                "state-only updates preserve style and preview revision");
        record.textStyle->fontSize = 32;
        require(repository.upsert(record).success && repository.flush().success &&
                    repository.previewSourceRevision(id) != revision,
                "a source style change invalidates its preview");
    }
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        const auto restored = repository.loadRecord(id);
        const auto preview = repository.loadPreviewSource(id);
        require(restored && restored->textStyle == record.textStyle &&
                    restored->originalText == record.originalText && preview &&
                    preview->textStyle == record.textStyle &&
                    preview->originalFileName == record.originalFileName &&
                    preview->createdUtc == record.createdUtc,
                "styled sources and preview naming metadata survive repository restart");
    }
    const QString manifest = directory.filePath(QStringLiteral("pinned_windows_v2/index.json"));
    QFile file(manifest);
    require(file.open(QIODevice::ReadOnly), "read styled manifest");
    auto root = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    auto records = root.value(QStringLiteral("records")).toArray();
    auto legacy = records.at(0).toObject();
    legacy.remove(QStringLiteral("text_style"));
    records.replace(0, legacy);
    root.insert(QStringLiteral("records"), records);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "write legacy manifest");
    const auto bytes = QJsonDocument(root).toJson();
    require(file.write(bytes) == bytes.size(), "legacy fixture writes");
    file.close();
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto restored = repository.loadRecord(id);
    require(restored && !restored->textStyle && restored->originalText == record.originalText,
            "records without style metadata keep legacy rendering semantics");
}

void pinnedColorSwatchMetadataRoundTrips() {
    QTemporaryDir directory;
    auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), {});
    record.sourceKind = storage::PinnedWindowSourceKind::ClipboardText;
    record.originalText = QStringLiteral("#7DD35380");
    record.initialWindowSize = QSize(342, 210);
    record.nativeGeometry = QRect(0, 0, 342, 210);
    record.canvasSourceRect = QRectF(0, 0, 342, 210);
    record.contentCanvasRect = record.canvasSourceRect;
    record.surfaceCanvasRect = record.canvasSourceRect;
    storage::PinnedTextStyle style;
    style.fontFamily = QStringLiteral("Arial");
    style.fontSize = 16;
    style.maximumWidth = 342;
    style.colorSwatch = true;
    record.textStyle = style;
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        require(repository.upsert(record).success && repository.flush().success, "save color card");
    }
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        const auto restored = repository.loadRecord(record.id);
        const auto preview = repository.loadPreviewSource(record.id);
        require(restored && restored->textStyle == style && preview && preview->textStyle == style,
                "color card layout survives repository and preview round trips");
        record.textStyle->colorSwatchSize = QSize(470, 288);
        record.textStyle->maximumWidth = 470;
        record.initialWindowSize = QSize(470, 288);
        record.nativeGeometry = QRect(0, 0, 470, 288);
        record.canvasSourceRect = QRectF(record.nativeGeometry);
        record.contentCanvasRect = record.canvasSourceRect;
        record.surfaceCanvasRect = record.canvasSourceRect;
        require(repository.upsert(record).success && repository.flush().success,
                "save earlier swatch layout");
    }
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        const auto restored = repository.loadRecord(record.id);
        require(restored && restored->textStyle &&
                    restored->textStyle->colorSwatchSize == QSize(470, 288),
                "earlier swatch layout remains readable");
    }
    QFile file(directory.filePath(QStringLiteral("pinned_windows_v2/index.json")));
    require(file.open(QIODevice::ReadOnly), "read color manifest");
    auto root = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    auto records = root.value(QStringLiteral("records")).toArray();
    auto legacy = records.at(0).toObject();
    auto legacyStyle = legacy.value(QStringLiteral("text_style")).toObject();
    legacyStyle.remove(QStringLiteral("color_swatch"));
    legacyStyle.remove(QStringLiteral("color_swatch_width"));
    legacyStyle.remove(QStringLiteral("color_swatch_height"));
    legacy.insert(QStringLiteral("text_style"), legacyStyle);
    records.replace(0, legacy);
    root.insert(QStringLiteral("records"), records);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "write legacy color text");
    file.write(QJsonDocument(root).toJson());
    file.close();
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto restored = repository.loadRecord(record.id);
    require(restored && restored->textStyle && !restored->textStyle->colorSwatch &&
                restored->originalText == record.originalText,
            "existing color-shaped text pins keep ordinary presentation");
}

void markdownFormatMetadataRoundTrips() {
    QTemporaryDir directory;
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, {});
    record.sourceKind = storage::PinnedWindowSourceKind::ClipboardText;
    record.originalText = QStringLiteral("# Saved Markdown\n\n**body**");
    record.initialWindowSize = QSize(320, 100);
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        require(repository.upsert(record).success && repository.flush().success,
                "save an initially plain text source");
        const auto revision = repository.previewSourceRevision(id);
        record.textFormat = storage::PinnedTextFormat::Markdown;
        require(repository.upsert(record).success && repository.flush().success &&
                    repository.previewSourceRevision(id) != revision,
                "changing only text format invalidates the preview source");
        const auto markdownRevision = repository.previewSourceRevision(id);
        auto state = *repository.loadRecord(id);
        state.textFormat = storage::PinnedTextFormat::PlainText;
        state.opacityPercent = 75;
        require(repository.updateState(state).success && repository.flush().success &&
                    repository.loadRecord(id)->textFormat == storage::PinnedTextFormat::Markdown &&
                    repository.previewSourceRevision(id) == markdownRevision,
                "state-only updates preserve Markdown format and preview revision");
    }
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        const auto restored = repository.loadRecord(id);
        const auto preview = repository.loadPreviewSource(id);
        require(restored && preview && restored->originalText == record.originalText &&
                    preview->originalText == record.originalText &&
                    restored->textFormat == storage::PinnedTextFormat::Markdown &&
                    preview->textFormat == storage::PinnedTextFormat::Markdown,
                "Markdown source and format survive disk reload and source-only previews");
    }
    QFile manifest(directory.filePath(QStringLiteral("pinned_windows_v2/index.json")));
    require(manifest.open(QIODevice::ReadOnly), "read Markdown manifest");
    auto root = QJsonDocument::fromJson(manifest.readAll()).object();
    manifest.close();
    auto records = root.value(QStringLiteral("records")).toArray();
    auto legacy = records.first().toObject();
    legacy.remove(QStringLiteral("text_format"));
    records.replace(0, legacy);
    root.insert(QStringLiteral("records"), records);
    require(manifest.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "write legacy text manifest");
    const auto bytes = QJsonDocument(root).toJson();
    require(manifest.write(bytes) == bytes.size(), "write legacy source format fixture");
    manifest.close();
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto restored = repository.loadRecord(id);
    require(restored && restored->textFormat == storage::PinnedTextFormat::PlainText &&
                restored->originalText == record.originalText,
            "missing format metadata keeps existing plain-text behavior");
}

QString payloadFilePath(const QString& root, const QString& id) {
    return QDir(root).filePath(QStringLiteral("pinned_windows_v2/pins/%1/source.png").arg(id));
}

QByteArray pngBytes(const QImage& image, int compression) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    require(buffer.open(QIODevice::WriteOnly) && image.save(&buffer, "PNG", compression),
            "failed to encode PNG test data");
    return bytes;
}

QByteArray readBytes(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "failed to read committed payload");
    return file.readAll();
}

void verifyStyledAnimationMigration(const pinned_animation_fixtures::Fixture& fixture,
                                    bool fileOnly) {
    QTemporaryDir directory;
    const auto source = snow_shot::image_codec::decodeAnimationSource(fixture.bytes);
    require(source && source->isAnimated(), "decode the styled animation fixture");
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, source->firstFrame);
    record.animationSource = source;
    if (fileOnly) {
        record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
        record.originalFileName = QStringLiteral("input.") + fixture.suffix;
        record.originalFilePath = directory.filePath(record.originalFileName);
    }
    record.animationPlaying = false;
    record.animationSpeedPercent = 170;
    record.surfaceCanvasRect = record.contentCanvasRect.adjusted(-1, -1, 1, 1);
    record.initialWindowSize = record.surfaceCanvasRect.size().toSize();
    QString original;
    {
        storage::PinnedWindowRepository seed(directory.path());
        require(seed.create(record).success && seed.flush().success && seed.imagePath(id),
                "persist the original animation");
        original = *seed.imagePath(id);
    }
    const auto previewPath = payloadFilePath(directory.path(), id);
    const auto originalPreview = readBytes(previewPath);
    ScreenshotResultStyle style;
    style.cornerRadius = 1;
    style.shadowWidth = 1;
    style.shadowColor = Qt::black;
    if (fileOnly)
        style.region = ScreenshotRegionGeometry(QRegion(QRect(0, 0, 1, 2)));
    const auto name = QStringLiteral("result_style.bin");
    QFile styleFile(QFileInfo(original).dir().filePath(name));
    require(styleFile.open(QIODevice::WriteOnly), "open the legacy animation style");
    QDataStream stream(&styleFile);
    stream.setVersion(QDataStream::Qt_6_11);
    stream << style.cornerRadius << style.shadowWidth << style.shadowColor;
    if (style.region)
        stream << quint32(0x53535247) << quint8(1) << qreal(1)
               << QJsonDocument(style.region->toJson()).toJson(QJsonDocument::Compact);
    require(stream.status() == QDataStream::Ok, "save the rounded shadow");
    styleFile.close();
    QFile manifest(directory.filePath(QStringLiteral("pinned_windows_v2/index.json")));
    auto index = QJsonDocument::fromJson(readBytes(manifest.fileName())).object();
    auto item = index.value(QStringLiteral("records")).toArray().first().toObject();
    auto payloads = item.value(QStringLiteral("payloads")).toObject();
    if (fileOnly)
        payloads.insert(QStringLiteral("image"), payloads.take(QStringLiteral("animation")));
    payloads.insert(QStringLiteral("result_style"), name);
    item.insert(QStringLiteral("payloads"), payloads);
    index.insert(QStringLiteral("records"), QJsonArray{item});
    const auto bytes = QJsonDocument(index).toJson();
    require(manifest.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                manifest.write(bytes) == bytes.size(),
            "attach the animation style");
    manifest.close();
    const auto expected = ScreenshotResultCompositor::composeOnce(source->firstFrame, style);
    const auto verify = [&](const std::optional<storage::PinnedWindowRecord>& pin) {
        require(pin && pin->animationSource && !pin->animationPlaying &&
                    pin->sourceKind == storage::PinnedWindowSourceKind::ImageData &&
                    pin->originalFilePath.isEmpty() && pin->animationSpeedPercent == 170 &&
                    pin->animationSource->frameDurationsNs == source->frameDurationsNs &&
                    pin->animationSource->totalPlayCount == source->totalPlayCount &&
                    pin->canvasSourceRect == record.surfaceCanvasRect &&
                    pin->contentCanvasRect == record.surfaceCanvasRect &&
                    samePixels(pin->image, expected) &&
                    samePixels(pin->animationSource->firstDisplayFrame, expected),
                "keep playback settings and align the initial masked frame with its canvas");
        auto before = snow_shot::image_codec::openAnimationDecoder(source);
        auto after = snow_shot::image_codec::openAnimationDecoder(pin->animationSource);
        require(before && after, "open original and migrated playback");
        for (qsizetype i = 0; i < source->frameDurationsNs.size(); ++i)
            require(before->advance() && after->advance() &&
                        samePixels(after->snapshot(), ScreenshotResultCompositor::composeOnce(
                                                          before->snapshot(), style)),
                    "every playback frame must include the mask and padding exactly once");
        require(!after->advance(), "preserve the animation frame count");
    };
    {
        storage::PinnedWindowRepository repo(directory.path(), true, 30000);
        if (fileOnly) {
            snow_shot::image::testing::failNextRegionMaskAllocation();
            require(!repo.loadRecord(id) && repo.flush().success && styleFile.exists() &&
                        readBytes(original) == fixture.bytes && !repo.imagePath(id),
                    "a failed mask must leave the animated input available for retry");
        }
        const auto preview = repo.loadPreviewSource(id);
        const auto thumbnail = repo.loadThumbnailSource(id, QSize(2, 2));
        require(preview && samePixels(preview->image, expected) && thumbnail &&
                    thumbnail->naturalSize == expected.size() && !repo.imagePath(id) &&
                    !repo.revealPath(id),
                "mask previews without exposing raw animation files");
        const auto loaded = repo.loadRecord(id);
        verify(loaded);
        require(repo.updateState(*loaded).success && !repo.imagePath(id),
                "keep animation paths private until the migration commits");
        const auto path = manifest.fileName();
        const auto backup = path + QStringLiteral(".bak");
        require(QFile::rename(path, backup) && QDir().mkpath(path) && !repo.flush().success &&
                    readBytes(original) == fixture.bytes &&
                    readBytes(previewPath) == originalPreview && styleFile.exists() &&
                    !repo.imagePath(id) && !repo.revealPath(id),
                "a failed commit must preserve both original files and the mask");
        require(QDir().rmdir(path) && QFile::rename(backup, path) && repo.flush().success,
                "retry the animation commit");
        require(!styleFile.exists() && !QFileInfo::exists(original) &&
                    !QFileInfo::exists(previewPath) && repo.imagePath(id) &&
                    repo.imagePath(id) == repo.revealPath(id) &&
                    readBytes(*repo.imagePath(id)) == loaded->animationSource->encoded,
                "publish only the composed animation after commit");
    }
    storage::PinnedWindowRepository reopened(directory.path(), false);
    verify(reopened.loadRecord(id));
    const auto preview = reopened.loadPreviewSource(id);
    require(preview && samePixels(preview->image, expected) && !reopened.needsFileMigration(id),
            "reopen the composed preview without reapplying the style");
}

void styledAnimationsMigrateEveryFrame() {
    for (const auto& fixture : pinned_animation_fixtures::images())
        verifyStyledAnimationMigration(fixture, false);
    verifyStyledAnimationMigration(pinned_animation_fixtures::hiddenPosterAnimation(), true);
}

void animatedSourcesRoundTripWithoutRewritingFrames() {
    for (const auto& fixture : pinned_animation_fixtures::images()) {
        for (bool fileSource : {false, true}) {
            QTemporaryDir directory;
            require(directory.isValid(), "animation storage fixture must exist");
            const auto source = snow_shot::image_codec::decodeAnimationSource(fixture.bytes);
            require(source && source->isAnimated(), "animation fixture must decode");
            const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            auto record = recordWithId(id, source->firstFrame);
            record.animationSource = source;
            record.animationSpeedPercent = 170;
            record.animationPlaying = fileSource;
            record.thumbnailMode = fileSource;
            record.preThumbnailNativeGeometry = record.nativeGeometry;
            if (fileSource) {
                record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
                record.originalFilePath =
                    directory.filePath(QStringLiteral("original.") + fixture.suffix);
                record.originalFileName = QFileInfo(record.originalFilePath).fileName();
                record.sourceIdentity = {QStringLiteral("file:") + record.originalFilePath};
                QFile file(record.originalFilePath);
                require(file.open(QIODevice::WriteOnly) &&
                            file.write(fixture.bytes) == fixture.bytes.size(),
                        "original animation file must be written");
                file.close();
                require(file.remove(), "the original may disappear after immutable import");
            }
            const auto payloadDirectory =
                QDir(directory.path())
                    .filePath(QStringLiteral("pinned_windows_v2/pins/%1").arg(id));
            const auto encodedPath =
                QDir(payloadDirectory)
                    .filePath(QStringLiteral("source_animation.") + source->format);
            const auto previewPath = QDir(payloadDirectory).filePath(QStringLiteral("source.png"));
            const auto stamp =
                QDateTime::fromString(QStringLiteral("2001-01-01T00:00:00Z"), Qt::ISODate);
            {
                storage::PinnedWindowRepository repository(directory.path());
                require(repository.create(record).success && repository.flush().success,
                        "animation bytes must persist without the original file");
                require(readBytes(encodedPath) == fixture.bytes,
                        "animation storage must preserve exact encoded source bytes");
                const auto revision = repository.previewSourceRevision(id);
                const auto preview = repository.loadPreviewSource(id);
                require(preview && samePixels(preview->image, source->firstFrame),
                        "management must retain a static initial-frame preview");
                QFile committed(encodedPath);
                require(committed.open(QIODevice::ReadWrite) &&
                            committed.setFileTime(stamp, QFileDevice::FileModificationTime),
                        "committed animation payload must be timestamped");
                committed.close();
                QFile committedPreview(previewPath);
                require(committedPreview.open(QIODevice::ReadWrite) &&
                            committedPreview.setFileTime(stamp, QFileDevice::FileModificationTime),
                        "committed first-frame preview must be timestamped");
                committedPreview.close();
                // A displayed frame or UI preference save cannot replace the
                // immutable source or invalidate the management thumbnail.
                record.image = patternedImage(QSize(2, 2), 31);
                record.opacityPercent = 70;
                record.animationSpeedPercent = 220;
                record.canvasSession = QByteArrayLiteral("mutable state");
                require(repository.updateState(record).success && repository.flush().success &&
                            repository.previewSourceRevision(id) == revision,
                        "animation state must save independently of immutable source identity");
                require(QFileInfo(encodedPath).lastModified() == stamp &&
                            QFileInfo(previewPath).lastModified() == stamp &&
                            readBytes(encodedPath) == fixture.bytes,
                        "state saves must not rewrite animation or preview payloads");
                require(!repository.loadRecord(id, [](qint64) { return false; }),
                        "animation restoration must honor read admission");
            }
            {
                storage::PinnedWindowRepository repository(directory.path());
                const auto loaded = repository.loadRecord(id);
                require(
                    loaded && loaded->animationSource &&
                        loaded->animationSource->encoded == fixture.bytes &&
                        loaded->animationSpeedPercent == 220 &&
                        loaded->animationPlaying == record.animationPlaying &&
                        loaded->thumbnailMode == record.thumbnailMode &&
                        loaded->opacityPercent == 70 &&
                        samePixels(loaded->image, source->firstFrame) &&
                        loaded->sourceIdentity == record.sourceIdentity,
                    "restart must retain complete animation, playback preferences and identity");
                if (fileSource)
                    require(loaded->originalFilePath == encodedPath,
                            "restored original content must use the private animation source");
                auto replacement = recordWithId(id, patternedImage(QSize(2, 2), 47));
                require(repository.upsertExisting(replacement).success &&
                            repository.flush().success && !QFile::exists(encodedPath),
                        "static replacement must remove obsolete animation payloads");
                const auto staticRecord = repository.loadRecord(id);
                require(staticRecord && !staticRecord->animationSource &&
                            samePixels(staticRecord->image, replacement.image),
                        "replacing an animation must restore an ordinary static image record");
            }
        }
    }
}

void animationAdmissionIncludesPreparedDisplayStorage() {
    for (bool separateDisplay : {false, true}) {
        QTemporaryDir directory;
        const auto fixture = pinned_animation_fixtures::images().first();
        auto source = snow_shot::image_codec::decodeAnimationSource(fixture.bytes);
        require(source && !source->firstDisplayFrame.isNull(),
                "animation fixture prepares its initial display raster");
        if (separateDisplay) {
            auto distinct = std::make_shared<ScreenshotAnimationSource>(*source);
            distinct->firstDisplayFrame = source->firstDisplayFrame.copy();
            source = std::move(distinct);
            require(source->firstDisplayFrame.constBits() != source->firstFrame.constBits(),
                    "admission fixture retains a separate display raster");
        }
        const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto record = recordWithId(id, source->firstFrame);
        record.animationSource = source;
        const bool sharedDisplay =
            source->firstDisplayFrame.constBits() == source->firstFrame.constBits();
        const qint64 residentBytes = source->encoded.size() + source->firstFrame.sizeInBytes() +
                                     (sharedDisplay ? 0 : source->firstDisplayFrame.sizeInBytes());
        const std::weak_ptr<const ScreenshotAnimationSource> owner = source;
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        require(repository.upsert(std::move(record)).success, "queue prepared animation source");
        qint64 admittedBytes = 0;
        auto loaded = repository.loadRecord(id, [&](qint64 bytes) {
            admittedBytes = std::max(admittedBytes, bytes);
            return true;
        });
        require(loaded && loaded->animationSource == source && admittedBytes == 2 * residentBytes,
                "resident read admission deduplicates shared display pixels and counts separate "
                "rasters");
        loaded.reset();
        source.reset();
        require(repository.flush().success && owner.expired(),
                "committed source demotion releases display and immutable source owners");
    }
}

void legacyAnimatedFileSourcesAndPlaybackDefaultsRecover() {
    auto fixtures = pinned_animation_fixtures::images();
    fixtures.append(pinned_animation_fixtures::hiddenPosterAnimation());
    for (const auto& fixture : fixtures) {
        for (const bool mislabeled : {false, true}) {
            QTemporaryDir directory;
            const auto source = snow_shot::image_codec::decodeAnimationSource(fixture.bytes);
            const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            auto record = recordWithId(id, source->firstFrame);
            record.animationSource = source;
            record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
            record.originalFilePath =
                directory.filePath(QStringLiteral("missing.") + fixture.suffix);
            record.originalFileName = QFileInfo(record.originalFilePath).fileName();
            {
                storage::PinnedWindowRepository repository(directory.path());
                require(repository.create(record).success && repository.flush().success,
                        "legacy animation fixture must commit");
            }
            const auto manifest =
                QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
            auto document = QJsonDocument::fromJson(readBytes(manifest)).object();
            auto records = document.value(QStringLiteral("records")).toArray();
            auto item = records.at(0).toObject();
            auto payloads = item.value(QStringLiteral("payloads")).toObject();
            auto imageName = payloads.take(QStringLiteral("animation")).toString();
            if (mislabeled) {
                const QDir payloadDirectory(
                    directory.filePath(QStringLiteral("pinned_windows_v2/pins/%1").arg(id)));
                const auto renamed = QStringLiteral("misleading.jpg");
                require(QFile::rename(payloadDirectory.filePath(imageName),
                                      payloadDirectory.filePath(renamed)),
                        "rename legacy animation to a still-image suffix");
                imageName = renamed;
            }
            payloads.insert(QStringLiteral("image"), imageName);
            item.insert(QStringLiteral("payloads"), payloads);
            item.remove(QStringLiteral("animation_speed_percent"));
            item.remove(QStringLiteral("animation_playing"));
            records.replace(0, item);
            document.insert(QStringLiteral("records"), records);
            QFile file(manifest);
            const auto bytes = QJsonDocument(document).toJson();
            require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                        file.write(bytes) == bytes.size(),
                    "legacy source descriptor must be written");
            file.close();
            storage::PinnedWindowRepository repository(directory.path());
            const auto preview = repository.loadPreviewSource(id);
            require(preview && samePixels(preview->image, source->firstFrame),
                    "old animated file records must still expose a static first-frame preview");
            const auto restored = repository.loadRecord(id);
            require(restored && restored->animationSource &&
                        restored->animationSource->encoded == fixture.bytes &&
                        restored->animationSpeedPercent == 100 && restored->animationPlaying &&
                        samePixels(restored->image, source->firstFrame),
                    "old private animated files must acquire playback with compatible defaults");
        }
    }
}

void animationSourceIdentityIncludesEncodedBytes() {
    QTemporaryDir directory;
    const auto fixture = pinned_animation_fixtures::images().first();
    const auto source = snow_shot::image_codec::decodeAnimationSource(fixture.bytes);
    require(source && source->isAnimated(), "animation identity fixture must decode");
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, source->firstFrame);
    record.animationSource = source;
    storage::PinnedWindowRepository repository(directory.path());
    require(repository.create(record).success && repository.flush().success,
            "initial animation source must commit");
    const auto originalRevision = repository.previewSourceRevision(id);
    auto changed = std::make_shared<ScreenshotAnimationSource>(*source);
    const auto delay = changed->encoded.indexOf(QByteArray::fromHex("21f904000a00"));
    require(delay >= 0, "GIF identity fixture must expose its first-frame delay");
    changed->encoded[delay + 4] = char(11);
    changed->frameDurationsNs[0] += 10000000;
    record.animationSource = changed;
    require(record.image.cacheKey() == source->firstFrame.cacheKey() &&
                repository.upsertExisting(record).success && repository.flush().success &&
                repository.previewSourceRevision(id) != originalRevision,
            "changed encoded bytes must replace a source even when initial pixels share identity");
    const auto restored = repository.loadRecord(id);
    require(restored && restored->animationSource &&
                restored->animationSource->encoded == changed->encoded &&
                restored->animationSource->frameDurationsNs[0] == changed->frameDurationsNs[0],
            "animation source replacement must retain changed timing instead of stale bytes");
}

void animationStateUpdatesDoNotInspectOrRetainImmutableSources() {
    QTemporaryDir directory;
    const auto fixture = pinned_animation_fixtures::images().first();
    auto source = snow_shot::image_codec::decodeAnimationSource(fixture.bytes);
    require(source && source->isAnimated(), "decode immutable-source activity fixture");
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, source->firstFrame);
    record.animationSource = source;
    std::atomic_int inspections{0};
    storage::PinnedWindowRepository repository(
        directory.path(), true, 1000, [&](storage::PinnedWindowOperation operation) {
            if (operation == storage::PinnedWindowOperation::AnimationSourceHash)
                ++inspections;
        });
    require(repository.create(record).success && repository.flush().success && inspections == 1,
            "new animation source requires one full identity inspection");
    const auto previewRevision = repository.previewSourceRevision(id);
    for (int speed = 110; speed <= 220; speed += 10) {
        record.animationSpeedPercent = speed;
        record.animationPlaying = !record.animationPlaying;
        require(repository.upsertExisting(record).success && repository.flush().success,
                "save animation playback preferences after resident payload demotion");
    }
    record.canvasSession = QByteArrayLiteral("mutable annotation state");
    require(repository.updateState(record).success && repository.flush().success &&
                repository.upsertExisting(record).success && repository.flush().success &&
                inspections == 1 && repository.previewSourceRevision(id) == previewRevision,
            "preference and document updates never inspect unchanged encoded animation bytes");

    auto changed = std::make_shared<ScreenshotAnimationSource>(*source);
    const auto delay = changed->encoded.indexOf(QByteArray::fromHex("21f904000a00"));
    require(delay >= 0, "activity fixture exposes its first-frame delay");
    changed->encoded[delay + 4] = char(11);
    changed->frameDurationsNs[0] += 10000000;
    record.animationSource = changed;
    require(repository.upsertExisting(record).success && repository.flush().success &&
                inspections == 2 && repository.previewSourceRevision(id) != previewRevision,
            "changed immutable source requires a new identity inspection and preview revision");
    record.animationSpeedPercent = 230;
    require(repository.upsertExisting(record).success && repository.flush().success &&
                inspections == 2,
            "the replacement source also avoids repeated inspection for playback changes");
    const std::weak_ptr<const ScreenshotAnimationSource> originalOwner = source;
    const std::weak_ptr<const ScreenshotAnimationSource> replacementOwner = changed;
    record.animationSource.reset();
    source.reset();
    changed.reset();
    require(originalOwner.expired() && replacementOwner.expired(),
            "identity reuse must not keep encoded sources resident after live owners release them");
}

void stateUpdatesBeforeFirstFlushPreserveRestorableSources() {
    for (int source = 0; source < 3; ++source) {
        QTemporaryDir directory;
        require(directory.isValid(), "temporary storage directory is unavailable");
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString group = QUuid::createUuid().toString(QUuid::WithoutBraces);
        auto record = recordWithId(id, patternedImage(QSize(29, 13), 3));
        if (source == 0) {
            record.image.setPixelColor(0, 0, Qt::transparent);
        }
        record.checkerboardEnabled = source == 0;
        const QImage originalImage = record.image;
        const QByteArray encoded = pngBytes(originalImage, 8);
        if (source == 1) {
            record.sourceKind = storage::PinnedWindowSourceKind::ClipboardText;
            record.image = {};
            record.originalText = QStringLiteral("Pinned text");
            record.originalHtml = QStringLiteral("<b>Pinned text</b>");
        } else if (source == 2) {
            record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
            record.originalFileName = QStringLiteral("original.png");
            record.originalFilePath = QDir(directory.path()).filePath(record.originalFileName);
            require(originalImage.save(record.originalFilePath), "save original file source");
        }
        {
            storage::PinnedWindowRepository repository(directory.path(), true, 30000);
            require(repository
                        .setGroups({{QStringLiteral("default"), QStringLiteral("Default"), true},
                                    {group, QStringLiteral("Other"), false}},
                                   QStringLiteral("default"))
                        .success,
                    "create inactive group");
            if (source == 0) {
                const auto prepared = storage::PreparedPngImage::fromBytes(
                    originalImage.size(), std::make_shared<const QByteArray>(encoded));
                require(prepared && repository.create(record, *prepared).success,
                        "create resident prepared source");
            } else {
                require(repository.create(record).success, "create resident clipboard source");
            }
            record.canvasSession = QByteArrayLiteral("annotations");
            record.recognitionResults = QByteArrayLiteral("recognition");
            require(repository.updateState(record).success, "update state before first flush");
            require(repository.setRecordGroup(id, group).success &&
                        repository.setActiveGroup(group).success,
                    "move pin into inactive group and activate it");
            const auto beforeFlush = repository.loadRecord(id);
            require(beforeFlush && beforeFlush->groupId == group &&
                        beforeFlush->checkerboardEnabled == record.checkerboardEnabled &&
                        beforeFlush->canvasSession == record.canvasSession &&
                        beforeFlush->recognitionResults == record.recognitionResults &&
                        (source == 1 ? beforeFlush->originalHtml == record.originalHtml
                                     : samePixels(beforeFlush->image, originalImage)),
                    "group activation must load source and state before first flush");
            // Destruction flushes the same pending record as application shutdown.
        }
        storage::PinnedWindowRepository reopened(directory.path(), false);
        const auto restored = reopened.loadRecord(id);
        require(reopened.summaries().size() == 1 && reopened.activeGroupId() == group && restored &&
                    restored->groupId == group &&
                    restored->checkerboardEnabled == record.checkerboardEnabled &&
                    restored->canvasSession == record.canvasSession &&
                    restored->recognitionResults == record.recognitionResults &&
                    (source == 1 ? restored->originalText == record.originalText &&
                                       restored->originalHtml == record.originalHtml
                                 : samePixels(restored->image, originalImage)),
                "restart must retain group count, source, annotations, and recognition");
    }
}

void allocationAdmissionPrecedesSourceDecode() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto image = patternedImage(QSize(81, 63), 23);
    auto record = recordWithId(id, image);
    record.canvasSession = QByteArrayLiteral("retained editor session");
    record.originalText = QStringLiteral("retained source text");
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto prepared = storage::PreparedPngImage::fromBytes(
        image.size(), std::make_shared<const QByteArray>(pngBytes(image, 8)));
    require(prepared && repository.create(record, *prepared).success && repository.flush().success,
            "publish pinned source admission fixture");
    int rejectedCalls = 0;
    require(!repository.loadRecord(
                id,
                [&](qint64 bytes) {
                    ++rejectedCalls;
                    require(bytes > 0, "pin admission must include retained text/session payloads");
                    return false;
                }) &&
                rejectedCalls == 1,
            "rejected pin payload must stop before reading or decoding the image");
    qint64 peak = 0;
    const auto accepted = repository.loadRecord(id, [&](qint64 bytes) {
        peak = std::max(peak, bytes);
        return true;
    });
    require(accepted && samePixels(accepted->image, image) && peak >= 2 * image.sizeInBytes() &&
                accepted->canvasSession == record.canvasSession,
            "pin admission must account for decoded buffers and preserve source payloads");
    int decodedReservations = 0;
    require(!repository.loadRecord(id,
                                   [&](qint64 bytes) {
                                       if (bytes >= 2 * image.sizeInBytes()) {
                                           ++decodedReservations;
                                           return false;
                                       }
                                       return true;
                                   }) &&
                decodedReservations == 1,
            "encoded pin may be admitted while decoded raster allocation is rejected");
}

void sourceOnlyAdmissionAndCancellationExcludeDocumentPayloads() {
    QTemporaryDir directory;
    auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                               patternedImage({64, 32}, 9));
    record.canvasSession = QByteArray(1024 * 1024, 'c');
    record.recognitionResults = QByteArray(1024 * 1024, 'r');
    record.originalFileName = QStringLiteral("split-source.png");
    record.createdUtc = QDateTime::fromString(QStringLiteral("2026-10-14T00:00:00Z"), Qt::ISODate);
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    require(repository.upsert(record).success && repository.flush().success,
            "persist source-only admission fixture");
    qint64 fullPeak = 0;
    require(repository
                .loadRecord(record.id,
                            [&](qint64 bytes) {
                                fullPeak = std::max(fullPeak, bytes);
                                return true;
                            })
                .has_value(),
            "load full admission reference");
    qint64 sourcePeak = 0;
    const auto source = repository.loadPreviewSource(record.id, [&](qint64 bytes) {
        sourcePeak = std::max(sourcePeak, bytes);
        return true;
    });
    require(source && samePixels(source->image, record.image) && sourcePeak < fullPeak &&
                sourcePeak >= 2 * record.image.sizeInBytes(),
            "source-only admission preserves pixels without budgeting discarded annotations");
    require(source->originalFileName == record.originalFileName &&
                source->createdUtc == record.createdUtc,
            "source-only reads retain original naming and creation metadata");
    int calls = 0;
    require(!repository.loadPreviewSource(record.id,
                                          [&](qint64) {
                                              ++calls;
                                              return false;
                                          }) &&
                calls == 1,
            "source-only admission rejects before image payload decoding");
    bool cancelled = false;
    calls = 0;
    require(!repository.loadPreviewSource(
                record.id,
                [&](qint64) {
                    ++calls;
                    cancelled = true;
                    return true;
                },
                [&] { return cancelled; }) &&
                calls == 1,
            "source-only cancellation stops between admission and payload reads");
    require(!repository.loadPreviewSource(record.id, {}, [] { return true; }),
            "source-only cancellation can reject before acquiring a payload lease");

    cancelled = false;
    calls = 0;
    require(!repository.loadRecord(
                record.id,
                [&](qint64) {
                    ++calls;
                    cancelled = true;
                    return true;
                },
                [&] { return cancelled; }) &&
                calls == 1,
            "full record cancellation stops before decoding image or document payloads");

    auto text = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), {});
    text.sourceKind = storage::PinnedWindowSourceKind::ClipboardText;
    text.initialWindowSize = QSize(64, 32);
    text.originalHtml = QStringLiteral("<b>source-only text</b>");
    text.originalText = QStringLiteral("source-only text");
    text.firstCreationTextDpi = 2.75;
    text.canvasSession = record.canvasSession;
    require(repository.upsert(text).success && repository.flush().success,
            "persist source-only text fixture");
    const auto original = repository.loadPreviewSource(text.id, [](qint64) { return true; });
    require(original && original->image.isNull() && original->originalHtml == text.originalHtml &&
                original->originalText == text.originalText &&
                original->firstCreationTextDpi == text.firstCreationTextDpi,
            "source-only text preserves original HTML/plain text and creation DPI");
}

void persistedSourceLoadsShareTheDecodedRasterLimit() {
    constexpr qint64 maximumRasterBytes = qint64{256} * 1024 * 1024;
    const QSize boundarySize(8192, 8192);
    const QColor color(31, 59, 97);
    QTemporaryDir directory;
    require(directory.isValid(), "large source fixture directory must exist");
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    {
        // Persist once and release the original raster before any decoded load.
        QImage image(boundarySize, QImage::Format_RGBA8888);
        require(!image.isNull() && image.sizeInBytes() == maximumRasterBytes,
                "large source fixture must reach the repository's exact raster limit");
        image.fill(color);
        const auto prepared = storage::PreparedPngImage::fromBytes(
            boundarySize, snow_shot::image_codec::encodePng(image, 1));
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        require(prepared && repository.create(recordWithId(id, image), *prepared).success &&
                    repository.flush().success,
                "persist a source larger than the former decimal 64-million-pixel cap");
    }
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto validRaster = [&](const QImage& image) {
        return image.size() == boundarySize && image.sizeInBytes() == maximumRasterBytes &&
               image.pixelColor(0, 0) == color && image.pixelColor(8191, 8191) == color;
    };
    {
        const auto preview = repository.loadPreviewSource(id);
        require(preview && validRaster(preview->image),
                "unadmitted previews must accept the repository's exact decoded raster limit");
    }
    qint64 peak = 0;
    const auto admit = [&](qint64 bytes) {
        peak = std::max(peak, bytes);
        return true;
    };
    {
        const auto preview = repository.loadPreviewSource(id, admit);
        require(preview && validRaster(preview->image) && peak >= 2 * maximumRasterBytes,
                "admitted previews must preserve large pixels and include decoded working buffers");
    }
    {
        const auto record = repository.loadRecord(id, admit);
        require(record && validRaster(record->image),
                "admitted full-record loads must share the preview raster limit");
    }
    int decodedAdmissions = 0;
    require(!repository.loadPreviewSource(id,
                                          [&](qint64 bytes) {
                                              if (bytes >= 2 * maximumRasterBytes) {
                                                  ++decodedAdmissions;
                                                  return false;
                                              }
                                              return true;
                                          }) &&
                decodedAdmissions == 1,
            "large preview admission must reject decoded storage before allocation");
    bool cancelled = false;
    decodedAdmissions = 0;
    require(!repository.loadPreviewSource(
                id,
                [&](qint64 bytes) {
                    if (bytes >= 2 * maximumRasterBytes) {
                        ++decodedAdmissions;
                        cancelled = true;
                    }
                    return true;
                },
                [&] { return cancelled; }) &&
                decodedAdmissions == 1,
            "cancellation after large decoded admission must stop before allocation");

    // Produce the oversized payload with bounded rows rather than another full raster.
    ScreenshotImageRowSource oversized;
    oversized.size = QSize(8192, 8193);
    oversized.isKnownOpaque = true;
    oversized.readRows = [size = oversized.size](int first, int count, qsizetype stride,
                                                 uchar* target, qsizetype capacity) {
        const qsizetype rowBytes = qsizetype(size.width()) * 4;
        if (!target || first < 0 || count <= 0 || first > size.height() ||
            count > size.height() - first || stride < rowBytes || capacity < rowBytes ||
            count - 1 > (capacity - rowBytes) / stride)
            return false;
        for (int row = 0; row < count; ++row)
            std::memset(target + qsizetype(row) * stride, 255, size_t(rowBytes));
        return true;
    };
    const QByteArray bytes = snow_shot::image_codec::encodePng(oversized, 1);
    QFile payload(payloadFilePath(directory.path(), id));
    require(!bytes.isEmpty() && payload.open(QIODevice::WriteOnly) &&
                payload.write(bytes) == bytes.size(),
            "write a valid PNG just above the decoded raster limit");
    payload.close();
    decodedAdmissions = 0;
    require(!repository.loadPreviewSource(id) &&
                !repository.loadPreviewSource(id,
                                              [&](qint64 requested) {
                                                  if (requested >= 2 * maximumRasterBytes)
                                                      ++decodedAdmissions;
                                                  return true;
                                              }) &&
                decodedAdmissions == 0,
            "oversized previews must reject dimensions before decoded admission or allocation");
}

void preparedSourceIsWrittenOnceAndStateUpdatesPreserveIt() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QImage resident = patternedImage(QSize(29, 13), 3);
    const QImage persisted = patternedImage(QSize(29, 13), 19);
    storage::PinnedWindowRecord record = recordWithId(id, resident);
    record.canvasSession = QByteArrayLiteral("canvas-1");
    const auto sharedBytes = std::make_shared<const QByteArray>(pngBytes(persisted, 8));
    const auto prepared = storage::PreparedPngImage::fromBytes(persisted.size(), sharedBytes);
    require(prepared.has_value(), "prepared pinned PNG was rejected");

    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    require(repository.create(record, *prepared).success,
            "failed to create a pinned source from prepared PNG bytes");
    require(repository.flush().success, "failed to flush the prepared pinned source");
    const QString sourcePath = payloadFilePath(directory.path(), id);
    require(readBytes(sourcePath) == *sharedBytes,
            "pinned storage replaced the prepared source bytes");
    const auto loaded = repository.loadRecord(id);
    require(loaded.has_value() && samePixels(loaded->image, persisted),
            "pinned storage did not load the prepared source image");

    record.nativeGeometry.moveTo(31, 47);
    record.canvasSession = QByteArrayLiteral("canvas-2");
    require(repository.updateState(record).success && repository.updateState(record).success &&
                repository.upsertExisting(record).success,
            "queue identical updates while the session is pending");
    const auto pending = repository.loadRecord(id);
    require(pending && pending->canvasSession == record.canvasSession,
            "identical updates must keep the pending session until it reaches disk");
    require(repository.flush().success, "failed to flush the pinned state update");
    require(readBytes(sourcePath) == *sharedBytes,
            "a pinned state update rewrote the immutable source image");
    const auto updated = repository.loadRecord(id);
    require(updated.has_value() && updated->nativeGeometry.topLeft() == QPoint(31, 47) &&
                updated->canvasSession == QByteArrayLiteral("canvas-2") &&
                samePixels(updated->image, persisted),
            "pinned state update did not preserve source and update session metadata");

    record.canvasSession.clear();
    require(repository.updateState(record).success, "failed to clear pinned session state");
    require(repository.flush().success, "failed to flush the cleared pinned state");
    storage::PinnedWindowRepository restored(directory.path(), true, 30000);
    const auto cleared = restored.loadRecord(id);
    require(cleared.has_value() && cleared->canvasSession.isEmpty() &&
                samePixels(cleared->image, persisted),
            "cleared pinned state left a stale payload descriptor");
    require(
        !QFileInfo::exists(
            QDir(directory.path())
                .filePath(QStringLiteral("pinned_windows_v2/pins/%1/canvas_session.bin").arg(id))),
        "a committed state removal must prune its obsolete payload file");
}

// Invariant: payload data is available before the writer commits it and is
// served from disk afterwards. A resident in-memory copy shares the upserted
// QImage's cache key; a disk round-trip produces a fresh one.
void committedPayloadsAreServedFromDisk() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QImage image = patternedImage(QSize(33, 17), 5);
    storage::PinnedWindowRecord record = recordWithId(id, image);
    record.originalHtml = QStringLiteral("<p>original</p>");
    record.originalText = QStringLiteral("original");
    record.textAnnotations = QByteArrayLiteral("text annotations");
    record.canvasSession = QByteArrayLiteral("canvas-session");
    record.recognitionResults = QByteArrayLiteral("recognition");
    {
        // The long debounce keeps the writer from committing before flush().
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        auto& activity = snow_shot::runtime::RuntimeActivityTracker::shared();
        const auto baseline = activity.snapshot().activeCount;
        require(baseline == 0, "an idle pinned writer must not reserve runtime activity");
        require(repository.upsert(record).success, "failed to upsert the pinned record");
        require(activity.snapshot().activeCount == baseline + 1,
                "a pending debounced pin write must block memory trimming");
        const auto resident = repository.loadRecord(id);
        require(resident.has_value() && resident->image.cacheKey() == image.cacheKey(),
                "an uncommitted payload should be served from the resident record");

        require(repository.flush().success, "failed to flush the pinned record");
        require(activity.snapshot().activeCount == baseline,
                "a committed pinned write must release runtime activity before becoming idle");
        const auto lazy = repository.loadRecord(id);
        require(lazy.has_value(), "the committed record disappeared from the repository");
        require(lazy->image.cacheKey() != image.cacheKey(),
                "the committed payload is still served from a resident in-memory copy");
        require(samePixels(lazy->image, image), "the committed image changed on round-trip");
        require(lazy->originalHtml == record.originalHtml &&
                    lazy->originalText == record.originalText &&
                    lazy->textAnnotations == record.textAnnotations &&
                    lazy->canvasSession == record.canvasSession &&
                    lazy->recognitionResults == record.recognitionResults,
                "the committed payload fields changed on round-trip");
    }
    // The lazy form produced by a committing session must reload in a fresh
    // repository instance exactly like the manifest-loaded form.
    storage::PinnedWindowRepository restored(directory.path(), true, 30000);
    const auto reloaded = restored.loadRecord(id);
    require(reloaded.has_value() && samePixels(reloaded->image, image) &&
                reloaded->canvasSession == record.canvasSession &&
                reloaded->originalHtml == record.originalHtml,
            "the committed lazy record did not survive a repository restart");
}

void unwrittenPreparedPinsReleaseDecodedPixels() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString blockedPins =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/pins"));
    QFile blocker(blockedPins);
    require(blocker.open(QIODevice::WriteOnly), "block the prepared source write");
    blocker.close();

    std::weak_ptr<int> pixels;
    auto record = recordWithId(id, trackedImage(&pixels, 9));
    const auto expected = patternedImage(record.image.size(), 9);
    auto prepared = storage::PreparedPngImage::fromBytes(expected.size(), pngBytes(expected, 8));
    repository.reserveCreation(id);
    require(prepared && repository.createReserved(std::move(record), *prepared).success &&
                repository.markClosedDeferred(id).success && !repository.flush().success &&
                pixels.expired(),
            "a closed pin should retain only encoded source bytes during a write failure");

    const auto loaded = repository.loadRecord(id);
    require(loaded && loaded->ignored && samePixels(loaded->image, expected),
            "reopen a closed prepared source before storage recovers");
    bool rejectedDecode = false;
    require(!repository.loadRecord(id,
                                   [&](qint64 bytes) {
                                       rejectedDecode = bytes >= 2 * expected.sizeInBytes();
                                       return !rejectedDecode;
                                   }) &&
                rejectedDecode,
            "pending encoded images must respect decoded memory admission");
    const auto preview = repository.loadThumbnailSource(id, QSize(12, 12));
    require(preview && !preview->image.isNull() && preview->naturalSize == expected.size() &&
                preview->image.width() <= 12 && preview->image.height() <= 12,
            "pending encoded images must support bounded thumbnails");

    require(blocker.remove() && repository.flush().success &&
                samePixels(repository.loadRecord(id)->image, expected),
            "recovery must persist the original prepared pixels");
}

void unwrittenFilePinsPreserveOriginalBytes(const QString& originalName, const QByteArray& encoded,
                                            QImage image) {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QFile blocker(directory.filePath(QStringLiteral("pinned_windows_v2/pins")));
    require(blocker.open(QIODevice::WriteOnly), "block the original file payload write");
    blocker.close();

    QFile original(directory.filePath(originalName));
    require(original.open(QIODevice::WriteOnly) && original.write(encoded) == encoded.size(),
            "write the original file pin fixture");
    original.close();

    auto* decoded = new TrackedImageOwner{std::move(image)};
    require(!decoded->image.isNull() && encoded.size() <= decoded->image.sizeInBytes(),
            "decode a compact static file pin fixture");
    const std::weak_ptr<int> pixels = decoded->lifetime;
    const auto expected = decoded->image.copy();
    auto record = recordWithId(
        id, QImage(
                decoded->image.bits(), decoded->image.width(), decoded->image.height(),
                decoded->image.bytesPerLine(), decoded->image.format(),
                [](void* data) { delete static_cast<TrackedImageOwner*>(data); }, decoded));
    record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
    record.originalFilePath = original.fileName();
    record.originalFileName = originalName;
    record.originalFileBytes = encoded;
    repository.reserveCreation(id);
    require(repository.createReserved(std::move(record)).success && original.remove() &&
                repository.markClosedDeferred(id).success && !repository.flush().success &&
                pixels.expired(),
            "the closed file pin retains original bytes without retaining the decoded raster");

    const auto loaded = repository.loadRecord(id);
    require(loaded && loaded->ignored && loaded->originalFileBytes.isEmpty() &&
                samePixels(loaded->image, expected),
            "a closed file pin can be loaded before storage recovers");
    const auto preview = repository.loadThumbnailSource(id, QSize(12, 12));
    require(preview && !preview->image.isNull() && preview->naturalSize == expected.size() &&
                preview->image.width() <= 12 && preview->image.height() <= 12,
            "the pending original bytes support bounded thumbnails");

    require(blocker.remove() && repository.flush().success,
            "write the retained original file after storage recovers");
    storage::PinnedWindowRepository reopened(directory.path());
    const auto committed = reopened.loadRecord(id);
    require(committed && committed->ignored && committed->originalFileBytes.isEmpty() &&
                committed->originalFilePath != original.fileName() &&
                readBytes(committed->originalFilePath) == encoded &&
                samePixels(committed->image, expected),
            "recovery commits the exact original bytes to the private pin directory");
    const auto committedPreview = reopened.loadThumbnailSource(id, QSize(12, 12));
    require(committedPreview && committedPreview->naturalSize == preview->naturalSize &&
                samePixels(committedPreview->image, preview->image),
            "the pending thumbnail must show the same pixels as the committed thumbnail");
}

void unwrittenFilePinsPreserveOriginalBytes() {
    QImage fixture(64, 64, QImage::Format_RGB32);
    fixture.fill(Qt::green);
    for (const auto format : {snow::image::Format::jpeg, snow::image::Format::gif}) {
        QByteArray encoded;
        QBuffer buffer(&encoded);
        require(buffer.open(QIODevice::WriteOnly) &&
                    snow_shot::image_codec::encodeToDevice(fixture, &buffer, format, {}),
                "encode the original file pin fixture");
        buffer.close();
        const QString originalName = format == snow::image::Format::jpeg
                                         ? QStringLiteral("original.jpg")
                                         : QStringLiteral("original.gif");
        unwrittenFilePinsPreserveOriginalBytes(
            originalName, encoded, snow_shot::image_codec::decode(encoded, format, nullptr));
    }

    // A blue 64x64 poster is excluded from playback. The single playback frame
    // has a red pixel at (8, 8) on an otherwise transparent canvas.
    const auto apng = QByteArray::fromBase64(
        "iVBORw0KGgoAAAANSUhEUgAAAEAAAABACAYAAACqaXHeAAAACGFjVEwAAAABAAAAALQt6aAAAACo"
        "SURBVHic5c4hAQAADASh61/6FwMxgafafuMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0"
        "HtB4QOMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0HtB4"
        "QOMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0HtB4QOMBjQc0HrAOYajh"
        "0m1y8tcAAAAaZmNUTAAAAAAAAAABAAAAAQAAAAgAAAAIAAEACgAA01Of8gAAABFmZEFUAAAAAXic"
        "Y/jPwPAfAAUAAf/m9La/AAAAAElFTkSuQmCC");
    const auto source = snow_shot::image_codec::decodeAnimationSource(apng);
    require(source && !source->isAnimated() && source->firstFrame.pixelColor(0, 0).alpha() == 0 &&
                source->firstFrame.pixelColor(8, 8) == Qt::red,
            "the single-frame APNG fixture composes its playback frame");
    unwrittenFilePinsPreserveOriginalBytes(QStringLiteral("poster.png"), apng, source->firstFrame);
}

void indexFailureWarnsOnceUntilSaved() {
    QTemporaryDir root;
    require(root.isValid(), "create pin retry fixture");
    snow_shot::test::WarningCounter warnings(
        QStringLiteral("Pinned-window index could not be saved"));
    storage::PinnedWindowRepository repository(root.path(), true, 1);
    const auto index = root.filePath(QStringLiteral("pinned_windows_v2/index.json"));
    for (int episode = 1; episode <= 2; ++episode) {
        require(QDir().mkpath(index), "obstruct the pin manifest");
        (void)repository.allocateHideToTopAccent();
        require(!repository.flush().success && !repository.flush().success &&
                    warnings.count() == episode,
                "repeated save attempts report one failure");
        require(QDir().rmdir(index) && repository.flush().success && QFile::remove(index),
                "a successful retry re-arms the next index warning");
    }
}

void failedWritesBoundThePendingPayloadBacklog() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    QFile blocker(QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/pins")));
    require(blocker.open(QIODevice::WriteOnly), "block pending payload writes");
    blocker.close();

    // Sharing the buffer keeps the fixture small while exercising accounting across records.
    const QByteArray payload(32 * 1024 * 1024, 'x');
    auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                               patternedImage(QSize(33, 17), 11));
    record.canvasSession = payload;
    record.recognitionResults = payload;
    record.textAnnotations = payload;
    const auto first = record.id;
    require(repository.upsert(record).success && repository.markClosedDeferred(first).success &&
                !repository.flush().success,
            "keep the first closed record pending after a write error");
    record.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto second = record.id;
    require(repository.upsert(record).success, "admit a second record within the byte budget");
    record.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto third = record.id;
    repository.reserveCreation(third);
    require(!repository.upsert(record).success && repository.summaries().size() == 2 &&
                repository.pendingSummaries().size() == 1,
            "a rejected write must leave the records and reservation intact");
    require(repository.remove(first).success && repository.upsert(record).success &&
                repository.pendingSummaries().isEmpty(),
            "releasing a pending record makes room for the reserved write");
    require(repository.removeMany({second, third}).success && blocker.remove(),
            "remove the test backlog before shutdown");
}

void manifestFailuresReleaseWrittenPayloadsAndRetryMetadata() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString manifestPath =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    const QImage expected = patternedImage(QSize(33, 17), 7);
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        require(QDir().mkpath(manifestPath), "block the manifest commit");
        std::weak_ptr<int> lifetime;
        auto record = recordWithId(id, trackedImage(&lifetime, 7));
        record.originalHtml = QStringLiteral("<p>original</p>");
        record.originalText = QStringLiteral("original");
        record.textAnnotations = QByteArrayLiteral("text annotations");
        record.canvasSession = QByteArrayLiteral("annotations");
        record.recognitionResults = QByteArrayLiteral("recognition");
        require(repository.upsert(std::move(record)).success &&
                    repository.markClosedDeferred(id).success,
                "save and close a pin before its first commit");
        require(!repository.flush().success && lifetime.expired(),
                "a manifest failure must release completely written image buffers");
        const auto loaded = repository.loadRecord(id);
        require(loaded && loaded->ignored && samePixels(loaded->image, expected) &&
                    loaded->originalHtml == QStringLiteral("<p>original</p>") &&
                    loaded->originalText == QStringLiteral("original") &&
                    loaded->textAnnotations == QByteArrayLiteral("text annotations") &&
                    loaded->canvasSession == QByteArrayLiteral("annotations") &&
                    loaded->recognitionResults == QByteArrayLiteral("recognition"),
                "uncommitted metadata must still reload its written payloads");
        QFile source(payloadFilePath(directory.path(), id));
        const QDateTime originalTimestamp =
            QDateTime::fromString(QStringLiteral("2000-01-01T00:00:00Z"), Qt::ISODate);
        require(source.open(QIODevice::ReadWrite) &&
                    source.setFileTime(originalTimestamp, QFileDevice::FileModificationTime),
                "stamp the independently written source");
        source.close();
        require(QDir(manifestPath).removeRecursively() && repository.flush().success,
                "retry the manifest after storage recovers");
        require(QFileInfo(source.fileName()).lastModified() == originalTimestamp,
                "a manifest retry must not rewrite already durable payloads");
    }
    storage::PinnedWindowRepository reopened(directory.path(), false);
    const auto restored = reopened.loadRecord(id);
    require(restored && restored->ignored && samePixels(restored->image, expected) &&
                restored->canvasSession == QByteArrayLiteral("annotations"),
            "recovered manifest metadata and payloads must survive restart");
}

void partialPayloadFailuresDemoteOnlyCompleteRevisions() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const QString firstId = QStringLiteral("11111111-1111-4111-8111-111111111111");
    const QString secondId = QStringLiteral("eeeeeeee-eeee-4eee-8eee-eeeeeeeeeeee");
    const QString blockedSession = QDir(directory.path())
                                       .filePath(QStringLiteral("pinned_windows_v2/pins/%1/"
                                                                "canvas_session.bin")
                                                     .arg(secondId));
    require(QDir().mkpath(blockedSession), "block the second record's session write");
    std::weak_ptr<int> firstLifetime;
    std::weak_ptr<int> secondLifetime;
    auto first = recordWithId(firstId, trackedImage(&firstLifetime, 11));
    first.canvasSession = QByteArrayLiteral("first annotations");
    auto second = recordWithId(secondId, trackedImage(&secondLifetime, 13));
    second.canvasSession = QByteArrayLiteral("second annotations");
    require(repository.upsert(std::move(first)).success &&
                repository.upsert(std::move(second)).success && !repository.flush().success,
            "fail after writing one complete record and part of the next");
    require(firstLifetime.expired() && !secondLifetime.expired(),
            "only the completely written payload revision may release its image");
    {
        const auto loaded = repository.loadRecord(secondId);
        require(loaded && loaded->canvasSession == QByteArrayLiteral("second annotations") &&
                    samePixels(loaded->image, patternedImage(QSize(33, 17), 13)),
                "a partially written record must preserve its complete resident source");
    }
    std::weak_ptr<int> replacementLifetime;
    auto replacement = recordWithId(firstId, trackedImage(&replacementLifetime, 17));
    replacement.canvasSession = QByteArrayLiteral("replacement annotations");
    require(repository.upsertExisting(std::move(replacement)).success &&
                !replacementLifetime.expired(),
            "an older written revision must not demote a new source replacement");
    require(QDir(blockedSession).removeRecursively() && repository.flush().success &&
                replacementLifetime.expired() && secondLifetime.expired(),
            "successful retry must release the remaining original image buffers");
    const auto loaded = repository.loadRecord(firstId);
    require(loaded && loaded->canvasSession == QByteArrayLiteral("replacement annotations") &&
                samePixels(loaded->image, patternedImage(QSize(33, 17), 17)),
            "retry must reload the replacement rather than an older source revision");

    const QString abandonedId = QStringLiteral("ffffffff-ffff-4fff-8fff-ffffffffffff");
    const QString abandonedDirectory =
        QDir(directory.path())
            .filePath(QStringLiteral("pinned_windows_v2/pins/%1").arg(abandonedId));
    require(QDir().mkpath(QDir(abandonedDirectory).filePath(QStringLiteral("canvas_session.bin"))),
            "block a payload that will be deleted before its first manifest commit");
    auto abandoned = recordWithId(abandonedId, patternedImage(QSize(33, 17), 31));
    abandoned.canvasSession = QByteArrayLiteral("abandoned annotations");
    require(repository.upsert(std::move(abandoned)).success && !repository.flush().success &&
                repository.remove(abandonedId).success && repository.flush().success &&
                !QFileInfo::exists(abandonedDirectory),
            "deleting a partially written record must reclaim its uncommitted payload directory");
}

void failedManifestSourceReplacementsKeepCurrentPayloadDescriptors() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const QString manifestPath =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    require(QDir().mkpath(manifestPath), "block replacement manifest commits");
    const QString importedPath = QDir(directory.path()).filePath(QStringLiteral("imported.png"));
    const QImage expected = patternedImage(QSize(33, 17), 19);
    require(expected.save(importedPath), "save replacement file source");
    for (int source = 0; source < 3; ++source) {
        auto record = recordWithId(id, expected);
        record.canvasSession = QByteArrayLiteral("old annotations");
        record.recognitionResults = QByteArrayLiteral("old recognition");
        if (source == 1) {
            record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
            record.originalFilePath = importedPath;
            record.originalFileName = QStringLiteral("imported.png");
        } else if (source == 2) {
            record.sourceKind = storage::PinnedWindowSourceKind::ClipboardText;
            record.image = {};
            record.originalText = QStringLiteral("replacement text");
            record.originalHtml = QStringLiteral("<b>replacement text</b>");
        }
        require(repository.upsert(std::move(record)).success && !repository.flush().success,
                "write a source replacement while its manifest remains blocked");
        const auto loaded = repository.loadRecord(id);
        require(loaded && loaded->canvasSession == QByteArrayLiteral("old annotations") &&
                    (source == 2
                         ? loaded->sourceKind == storage::PinnedWindowSourceKind::ClipboardText &&
                               loaded->originalText == QStringLiteral("replacement text") &&
                               loaded->originalHtml == QStringLiteral("<b>replacement text</b>")
                         : samePixels(loaded->image, expected)),
                "each written replacement must reload its own source kind and descriptor");
        if (source == 1) {
            require(
                QFile::remove(importedPath) && !repository.flush().success &&
                    repository.loadRecord(id).has_value(),
                "manifest retry must use the private file after its external source disappears");
        }
    }
    auto state = *repository.loadRecord(id);
    state.canvasSession = QByteArrayLiteral("new annotations");
    state.recognitionResults = QByteArrayLiteral("new recognition");
    require(repository.updateState(state).success, "update demoted state before retry");
    const auto beforeFlush = repository.loadRecord(id);
    require(beforeFlush && beforeFlush->canvasSession == state.canvasSession &&
                beforeFlush->recognitionResults == state.recognitionResults,
            "lazy source reload must not overwrite newer resident state with older disk bytes");
    require(!repository.flush().success && QDir(manifestPath).removeRecursively() &&
                repository.flush().success,
            "commit the final replacement after manifest recovery");
    storage::PinnedWindowRepository reopened(directory.path(), false);
    const auto restored = reopened.loadRecord(id);
    require(restored && restored->sourceKind == storage::PinnedWindowSourceKind::ClipboardText &&
                restored->canvasSession == state.canvasSession &&
                restored->recognitionResults == state.recognitionResults &&
                !QFileInfo::exists(payloadFilePath(directory.path(), id)),
            "final metadata must restore current text/state and prune obsolete image payloads");
}

void continuousChangesDoNotPostponePayloadWrites() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    storage::PinnedWindowRepository repository(directory.path(), true, 200);
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(33, 17), 23));
    require(repository.upsert(record).success, "queue a source with a debounce deadline");
    const QString manifestPath =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    QElapsedTimer timeout;
    timeout.start();
    while (!QFileInfo::exists(manifestPath) && timeout.elapsed() < 3000) {
        record.opacityPercent = record.opacityPercent == 100 ? 99 : 100;
        require(repository.updateState(record).success, "keep changing queued pin metadata");
        QThread::msleep(1);
    }
    require(QFileInfo::exists(manifestPath),
            "continuous mutations must not postpone the first payload commit indefinitely");
    const auto loaded = repository.loadRecord(id);
    require(loaded && loaded->image.cacheKey() != record.image.cacheKey(),
            "the continuously updated record must release its original resident source");
}

void residentPayloadPressureBypassesLongDebounce() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    std::weak_ptr<int> lifetime;
    auto record = recordWithId(id, trackedImage(&lifetime, 29));
    constexpr qsizetype bytes = 24 * 1024 * 1024;
    record.textAnnotations = QByteArray(bytes, 't');
    record.canvasSession = QByteArray(bytes, 'c');
    record.recognitionResults = QByteArray(bytes, 'r');
    require(repository.upsert(std::move(record)).success, "queue a large resident payload batch");
    QElapsedTimer timeout;
    timeout.start();
    while (!lifetime.expired() && timeout.elapsed() < 3000)
        QThread::msleep(1);
    require(lifetime.expired(),
            "resident payload pressure must trigger a write before the long debounce expires");
    const auto loaded = repository.loadRecord(id);
    require(loaded && loaded->textAnnotations.size() == bytes &&
                loaded->textAnnotations.front() == 't' && loaded->canvasSession.size() == bytes &&
                loaded->canvasSession.front() == 'c' &&
                loaded->recognitionResults.size() == bytes &&
                loaded->recognitionResults.front() == 'r',
            "pressure-triggered demotion must preserve every state payload");
}

void missingOptionalPayloadDoesNotHideRestorableImage() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QImage image = patternedImage(QSize(33, 17), 8);
    auto record = recordWithId(id, image);
    record.canvasSession = QByteArrayLiteral("drawing");
    record.recognitionResults = QByteArrayLiteral("recognition");
    const QString missingPath =
        QDir(directory.path())
            .filePath(QStringLiteral("pinned_windows_v2/pins/%1/recognition_results.bin").arg(id));
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        require(repository.upsert(record).success && repository.flush().success,
                "commit the pin with optional recognition results");
        require(QFile::remove(missingPath), "simulate an interrupted optional-payload cleanup");
        const auto loaded = repository.loadRecord(id);
        require(loaded && samePixels(loaded->image, image) &&
                    loaded->canvasSession == record.canvasSession &&
                    loaded->recognitionResults.isEmpty(),
                "a missing optional payload must not block full image loading or restore");
    }
    storage::PinnedWindowRepository reopened(directory.path(), true, 30000);
    const auto loaded = reopened.loadRecord(id);
    require(loaded && samePixels(loaded->image, image) &&
                loaded->canvasSession == record.canvasSession &&
                loaded->recognitionResults.isEmpty(),
            "a missing optional payload must not hide the pin after restart");
    require(reopened.markClosed(id).success && reopened.flush().success,
            "persist the recovered record");
    const QJsonObject manifest =
        QJsonDocument::fromJson(
            readBytes(
                QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"))))
            .object();
    const QJsonObject payloads = manifest.value(QStringLiteral("records"))
                                     .toArray()
                                     .first()
                                     .toObject()
                                     .value(QStringLiteral("payloads"))
                                     .toObject();
    require(!payloads.contains(QStringLiteral("recognition_results")),
            "the recovered index must drop the missing optional payload reference");
}

// Invariant: demotion must not corrupt payload identity. A metadata-only
// update after a commit reuses the committed payload instead of re-encoding
// and re-writing it.
void textAnnotationsSurviveLazyUpdatesAndClear() {
    QTemporaryDir directory;
    require(directory.isValid(), "text annotation temporary storage is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(24, 12), 9));
    record.canvasSession = QByteArrayLiteral("ordinary annotations");
    record.textAnnotations = QByteArrayLiteral("first text annotations");
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        require(repository.upsert(record).success && repository.flush().success,
                "text annotations commit with the source");
        const auto loaded = repository.loadRecord(id);
        require(loaded && loaded->textAnnotations == record.textAnnotations,
                "committed text annotations reload after source demotion");
        record.textAnnotations = QByteArrayLiteral("recoloured text annotations");
        require(repository.updateState(record).success && repository.flush().success,
                "changing text marks updates a demoted mutable payload");
    }
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        auto loaded = repository.loadRecord(id);
        require(loaded && loaded->textAnnotations == record.textAnnotations &&
                    loaded->canvasSession == record.canvasSession,
                "reopening retains text marks independently of ordinary drawing content");
        loaded->opacityPercent = 83;
        require(repository.updateState(*loaded).success && repository.flush().success,
                "metadata-only saves retain text marks");
        loaded->textAnnotations.clear();
        require(repository.updateState(*loaded).success && repository.flush().success,
                "clearing text marks removes the lazy payload descriptor");
        const auto cleared = repository.loadRecord(id);
        require(cleared && cleared->textAnnotations.isEmpty() &&
                    cleared->canvasSession == record.canvasSession,
                "clearing text marks retains the image and ordinary drawing document");
        require(
            !QFileInfo::exists(
                QDir(directory.path())
                    .filePath(
                        QStringLiteral("pinned_windows_v2/pins/%1/text_annotations.bin").arg(id))),
            "cleared text annotation payload files are pruned");
    }
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        const auto loaded = repository.loadRecord(id);
        require(loaded && loaded->textAnnotations.isEmpty(),
                "records without a text annotation payload remain restorable");
    }
}

void metadataOnlyUpdatesDoNotRewriteCommittedPayloads() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QImage image = patternedImage(QSize(24, 12), 9);
    storage::PinnedWindowRecord record = recordWithId(id, image);
    record.canvasSession = QByteArrayLiteral("canvas-session");

    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    require(repository.upsert(record).success, "failed to upsert the pinned record");
    require(repository.flush().success, "failed to flush the pinned record");
    const QString payloadPath = payloadFilePath(directory.path(), id);
    const QFileInfo payload(payloadPath);
    require(payload.isFile(), "the committed payload file is missing");
    const QDateTime committedAt = payload.lastModified();

    record.nativeGeometry = QRect(16, 12, 2, 2);
    require(repository.upsert(record).success, "failed to upsert the metadata update");
    require(repository.flush().success, "failed to flush the metadata update");
    require(payload.lastModified() == committedAt,
            "a metadata-only update re-wrote the committed payload");

    const QString sessionPath =
        QDir(directory.path())
            .filePath(QStringLiteral("pinned_windows_v2/pins/%1/canvas_session.bin").arg(id));
    const QFileInfo session(sessionPath);
    const QDateTime sessionCommittedAt = session.lastModified();
    record.opacityPercent = 87;
    require(repository.updateState(record).success && repository.flush().success &&
                session.lastModified() == sessionCommittedAt,
            "a state-only update must not rewrite an unchanged drawing session");

    const auto updated = repository.loadRecord(id);
    require(updated.has_value() && updated->nativeGeometry == QRect(16, 12, 2, 2),
            "the metadata update did not persist");
    require(samePixels(updated->image, image) && updated->canvasSession == record.canvasSession,
            "the payload drifted after a metadata-only update");
}

// Invariant: a genuinely changed payload re-commits and is demoted again.
void changedPayloadsRecommitAndStayLazy() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QImage first = patternedImage(QSize(20, 10), 1);
    const QImage second = patternedImage(QSize(20, 10), 2);
    storage::PinnedWindowRecord record = recordWithId(id, first);

    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    require(repository.upsert(record).success, "failed to upsert the pinned record");
    require(repository.flush().success, "failed to flush the pinned record");

    record.image = second;
    require(repository.upsert(record).success, "failed to upsert the changed payload");
    require(repository.flush().success, "failed to flush the changed payload");
    const auto loaded = repository.loadRecord(id);
    require(loaded.has_value() && samePixels(loaded->image, second),
            "the changed payload did not commit");
    require(loaded->image.cacheKey() != second.cacheKey(),
            "the re-committed payload is still served from a resident in-memory copy");
}

// Invariant: a removed record releases its slot, and the payloads written for
// it are pruned from disk, also after the record has been demoted.
void removedRecordsPruneTheirPayloads() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QImage image = patternedImage(QSize(8, 8), 3);
    storage::PinnedWindowRecord record = recordWithId(id, image);

    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    require(repository.upsert(record).success, "failed to upsert the pinned record");
    require(repository.flush().success, "failed to flush the pinned record");
    require(repository.remove(id).success, "failed to remove the pinned record");
    require(repository.flush().success, "failed to flush the removal");
    require(!repository.loadRecord(id).has_value(), "the removed record is still served");
    require(!QFileInfo::exists(payloadFilePath(directory.path(), id)),
            "the removed record's payload survived on disk");
}

void specifiedGroupRemovalIsAtomicAndPersistent() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary group-removal storage is unavailable");
    const QString defaultId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString alphaRecordId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString betaRecordId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString alphaGroupId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString betaGroupId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString missingGroupId = QUuid::createUuid().toString(QUuid::WithoutBraces);

    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    require(repository
                .setGroups({{QStringLiteral("default"), QStringLiteral("Default"), true},
                            {alphaGroupId, QStringLiteral("Alpha"), false},
                            {betaGroupId, QStringLiteral("Beta"), false}},
                           betaGroupId)
                .success,
            "failed to seed removable groups");
    auto defaultRecord = recordWithId(defaultId, patternedImage(QSize(8, 8), 1));
    auto alphaRecord = recordWithId(alphaRecordId, patternedImage(QSize(8, 8), 2));
    auto betaRecord = recordWithId(betaRecordId, patternedImage(QSize(8, 8), 3));
    alphaRecord.groupId = alphaGroupId;
    betaRecord.groupId = betaGroupId;
    require(repository.upsert(defaultRecord).success && repository.upsert(alphaRecord).success &&
                repository.upsert(betaRecord).success && repository.flush().success,
            "failed to persist group-removal records");

    require(repository.removeGroupAndRecords(QStringLiteral("default")).success,
            "clearing Default should succeed");
    require(repository.groups().size() == 3 && repository.activeGroupId() == betaGroupId &&
                !repository.loadRecord(defaultId).has_value() &&
                repository.loadRecord(alphaRecordId).has_value() &&
                repository.loadRecord(betaRecordId).has_value(),
            "clearing Default must preserve all groups, active selection, and unrelated records");

    require(repository.removeGroupAndRecords(betaGroupId).success,
            "deleting the active custom group should succeed");
    require(
        repository.groups().size() == 2 && repository.activeGroupId() == "default" &&
            !repository.loadRecord(betaRecordId).has_value() &&
            repository.loadRecord(alphaRecordId).has_value(),
        "deleting an active custom group must remove only its records and fall back to Default");
    require(!repository.removeGroupAndRecords(missingGroupId).success &&
                repository.groups().size() == 2 && repository.loadRecord(alphaRecordId).has_value(),
            "an unknown group must fail without partial mutation");
    require(repository.flush().success, "failed to flush specified group removal");
    require(!QFileInfo::exists(payloadFilePath(directory.path(), defaultId)) &&
                !QFileInfo::exists(payloadFilePath(directory.path(), betaRecordId)) &&
                QFileInfo::exists(payloadFilePath(directory.path(), alphaRecordId)),
            "group removal must prune only the deleted records' payloads");

    storage::PinnedWindowRepository restored(directory.path(), true, 30000);
    require(restored.groups().size() == 2 && restored.activeGroupId() == "default" &&
                restored.loadRecord(alphaRecordId).has_value() &&
                !restored.loadRecord(defaultId).has_value() &&
                !restored.loadRecord(betaRecordId).has_value(),
            "specified group removal must survive a repository restart");
    storage::PinnedWindowRepository readOnly(directory.path(), false, 30000);
    require(!readOnly.removeGroupAndRecords(alphaGroupId).success &&
                readOnly.groups().size() == 2 && readOnly.loadRecord(alphaRecordId).has_value(),
            "read-only group removal must fail without changing repository state");
}
void recognitionVisibilityRoundTripsAndDefaultsToHidden() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(8, 8), 3));
    const QString manifest =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    {
        storage::PinnedWindowRepository repository(directory.path());
        record.recognitionVisible = true;
        record.translationVisible = true;
        require(repository.upsert(record).success && repository.flush().success,
                "visible recognition state should be saved");
        require(repository.loadRecord(id)->recognitionVisible &&
                    repository.loadRecord(id)->translationVisible,
                "visible recognition state should survive payload demotion");
        record.recognitionVisible = false;
        record.translationVisible = false;
        require(repository.updateState(record).success && repository.flush().success,
                "hidden recognition state should be saved");
    }
    {
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded.has_value() && !loaded->recognitionVisible && !loaded->translationVisible,
                "hidden recognition state should survive reopening");
        record.recognitionVisible = true;
        record.translationVisible = true;
        require(repository.updateState(record).success && repository.flush().success,
                "recognition can be made visible again");
    }
    auto root = QJsonDocument::fromJson(readBytes(manifest)).object();
    auto records = root.value(QStringLiteral("records")).toArray();
    require(records.size() == 1 &&
                records[0].toObject().value(QStringLiteral("recognition_visible")).toBool() &&
                records[0].toObject().value(QStringLiteral("translation_visible")).toBool(),
            "the manifest must explicitly store visible recognition");
    auto legacyRecord = records[0].toObject();
    legacyRecord.remove(QStringLiteral("recognition_visible"));
    legacyRecord.remove(QStringLiteral("translation_visible"));
    records[0] = legacyRecord;
    root.insert(QStringLiteral("records"), records);
    QFile file(manifest);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "open legacy manifest fixture");
    const QByteArray legacyBytes = QJsonDocument(root).toJson();
    require(file.write(legacyBytes) == legacyBytes.size(), "write legacy manifest fixture");
    file.close();
    storage::PinnedWindowRepository legacy(directory.path());
    const auto loaded = legacy.loadRecord(id);
    require(loaded.has_value() && !loaded->recognitionVisible && !loaded->translationVisible,
            "records without recognition visibility must default to hidden");
}
void textTypeRoundTripsAndMigratesLegacyVisibility() {
    QTemporaryDir directory;
    require(directory.isValid(), "create text type storage fixture");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage({24, 12}, 9));
    record.textType = storage::PinnedTextType::TranslationResults;
    record.quickTextSelection = false;
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "persist hidden translation selection");
    }
    {
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(
            loaded && loaded->textType == storage::PinnedTextType::TranslationResults &&
                loaded->quickTextSelection == false && !loaded->recognitionVisible &&
                !loaded->translationVisible,
            "text type and disabled quick selection survive reopening independently of visibility");
        record.textType = storage::PinnedTextType::RecognitionResults;
        record.quickTextSelection = true;
        record.recognitionVisible = true;
        record.translationVisible = true;
        require(repository.updateState(record).success && repository.flush().success &&
                    repository.loadRecord(id)->textType ==
                        storage::PinnedTextType::RecognitionResults,
                "explicit recognition selection overrides legacy translation visibility");
    }
    const QString manifest =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    auto root = QJsonDocument::fromJson(readBytes(manifest)).object();
    auto records = root.value(QStringLiteral("records")).toArray();
    require(records.size() == 1 &&
                records[0].toObject().value(QStringLiteral("quick_text_selection")) == true,
            "the updated quick text selection choice reaches the manifest");
    for (int scenario : {0, 1, 2}) {
        auto legacy = records[0].toObject();
        legacy.remove(QStringLiteral("text_type"));
        legacy.remove(QStringLiteral("quick_text_selection"));
        legacy.insert(QStringLiteral("translation_visible"), scenario == 0);
        if (scenario == 2)
            legacy.insert(QStringLiteral("text_type"), QStringLiteral("unknown"));
        records[0] = legacy;
        root.insert(QStringLiteral("records"), records);
        QFile file(manifest);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
                "write legacy text type fixture");
        const auto bytes = QJsonDocument(root).toJson();
        require(file.write(bytes) == bytes.size(), "save legacy text type fixture");
        file.close();
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded && !loaded->quickTextSelection.has_value(),
                "older pins have no saved choice and can inherit the current default");
        require(loaded && loaded->textType == (scenario == 0
                                                   ? storage::PinnedTextType::TranslationResults
                                                   : storage::PinnedTextType::RecognitionResults),
                "legacy records infer translation and invalid text types default to recognition");
    }
}

void clickThroughStateRoundTripsAndRecoversLegacyOrConflictingMetadata() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary click-through storage is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(200, 100), 7));
    record.clickThroughMode = true;
    record.clickThroughOpacityPercent = 37;
    record.lockedMode = true;
    record.preThumbnailNativeGeometry = record.nativeGeometry;
    record.hideToTopHandleNativeGeometry = QRect(record.nativeGeometry.topLeft(), QSize(30, 6));
    record.hideToTopAccentIndex = 0;
    const QString manifest =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "click-through state must be committed to disk");
        const auto demoted = repository.loadRecord(id);
        require(demoted.has_value() && demoted->clickThroughMode && demoted->lockedMode &&
                    demoted->clickThroughOpacityPercent == 37,
                "click-through state must survive payload demotion");

        record.clickThroughMode = false;
        record.lockedMode = false;
        require(repository.updateState(record).success && repository.flush().success,
                "exiting click-through must update persisted metadata");
        require(!repository.loadRecord(id)->clickThroughMode &&
                    !repository.loadRecord(id)->lockedMode,
                "the repository must expose the persisted click-through exit");

        record.clickThroughMode = true;
        record.lockedMode = true;
        require(repository.updateState(record).success && repository.flush().success,
                "re-entering click-through must update persisted metadata");
    }
    {
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded.has_value() && loaded->clickThroughMode && loaded->lockedMode &&
                    loaded->clickThroughOpacityPercent == 37,
                "click-through state must survive repository recreation");
    }

    const auto original = QJsonDocument::fromJson(readBytes(manifest)).object();
    for (int scenario = 0; scenario < 3; ++scenario) {
        auto root = original;
        auto records = root.value(QStringLiteral("records")).toArray();
        auto item = records.at(0).toObject();
        if (scenario == 0) {
            item.remove(QStringLiteral("click_through_mode"));
            item.remove(QStringLiteral("locked_mode"));
        } else if (scenario == 1) {
            item.insert(QStringLiteral("thumbnail_mode"), true);
        } else {
            item.insert(QStringLiteral("hide_to_top_mode"), true);
        }
        records.replace(0, item);
        root.insert(QStringLiteral("records"), records);
        QFile file(manifest);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
                "open click-through compatibility fixture");
        const QByteArray bytes = QJsonDocument(root).toJson();
        require(file.write(bytes) == bytes.size(), "write click-through compatibility fixture");
        file.close();

        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded.has_value() && !loaded->clickThroughMode && !loaded->lockedMode,
                "legacy and conflicting records must restore as interactive windows");
        if (scenario == 1) {
            require(loaded->thumbnailMode,
                    "thumbnail mode must win a conflicting click-through record");
        } else if (scenario == 2) {
            require(loaded->hideToTopMode,
                    "Hide to Top must win a conflicting click-through record");
        }
    }
    const QList<QJsonValue> opacityValues{QJsonValue(QJsonValue::Undefined),
                                          QJsonValue(),
                                          QJsonValue(-1),
                                          QJsonValue(101),
                                          QJsonValue(37.5),
                                          QJsonValue(QStringLiteral("42")),
                                          QJsonValue(true),
                                          QJsonValue(0),
                                          QJsonValue(100),
                                          QJsonValue(61)};
    for (const auto& value : opacityValues) {
        auto root = original;
        auto records = root.value(QStringLiteral("records")).toArray();
        auto item = records.at(0).toObject();
        item.insert(QStringLiteral("click_through_opacity_percent"), value);
        records.replace(0, item);
        root.insert(QStringLiteral("records"), records);
        QFile file(manifest);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
                "open opacity metadata fixture");
        const auto bytes = QJsonDocument(root).toJson();
        require(file.write(bytes) == bytes.size(), "write opacity metadata fixture");
        file.close();
        storage::PinnedWindowRepository repository(directory.path());
        auto loaded = repository.loadRecord(id);
        const int expected =
            value.isDouble() && value.toInt(-1) >= 0 && value.toInt(-1) <= 100 ? value.toInt() : 50;
        require(loaded && loaded->clickThroughOpacityPercent == expected &&
                    loaded->opacityPercent == 100 && loaded->clickThroughMode,
                "missing or malformed opacity must recover independently without losing the pin");
        require(repository.updateState(*loaded).success && repository.flush().success,
                "recovered opacity must be writable");
        storage::PinnedWindowRepository reopened(directory.path());
        require(reopened.loadRecord(id)->clickThroughOpacityPercent == expected,
                "opacity endpoints and recovered defaults must survive another round trip");
    }
}
void alwaysOnTopStateRoundTripsAndDefaultsToEnabledForLegacyRecords() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary always-on-top storage is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(200, 100), 5));
    record.alwaysOnTop = false;
    const QString manifest =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "the always-on-top opt-out must be committed to disk");
        const auto demoted = repository.loadRecord(id);
        require(demoted.has_value() && !demoted->alwaysOnTop,
                "the always-on-top opt-out must survive payload demotion");
        record.alwaysOnTop = true;
        require(repository.updateState(record).success && repository.flush().success,
                "re-enabling always-on-top must update persisted metadata");
    }
    {
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded.has_value() && loaded->alwaysOnTop,
                "always-on-top state must survive repository recreation");
    }

    // Records saved before the preference existed only ever floated above
    // everything, so a missing key must restore as enabled.
    auto root = QJsonDocument::fromJson(readBytes(manifest)).object();
    auto records = root.value(QStringLiteral("records")).toArray();
    auto item = records.at(0).toObject();
    item.remove(QStringLiteral("always_on_top"));
    records.replace(0, item);
    root.insert(QStringLiteral("records"), records);
    QFile file(manifest);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "open always-on-top legacy fixture");
    const QByteArray bytes = QJsonDocument(root).toJson();
    require(file.write(bytes) == bytes.size(), "write always-on-top legacy fixture");
    file.close();
    storage::PinnedWindowRepository repository(directory.path());
    const auto loaded = repository.loadRecord(id);
    require(loaded.has_value() && loaded->alwaysOnTop,
            "legacy records must restore with always-on-top enabled");
}
void mislabeledImageFilesSurviveRestart() {
    for (const auto format : {snow::image::Format::jpeg, snow::image::Format::png}) {
        QTemporaryDir directory;
        require(directory.isValid(), "mislabeled repository fixture directory");
        const auto suffix =
            format == snow::image::Format::jpeg ? QStringLiteral("png") : QStringLiteral("jpg");
        const auto path = directory.filePath(QStringLiteral("original.") + suffix);
        QByteArray encoded;
        QBuffer buffer(&encoded);
        require(buffer.open(QIODevice::WriteOnly) &&
                    snow_shot::image_codec::encodeToDevice(patternedImage({32, 24}, 7), &buffer,
                                                           format, {}),
                "encode repository content detection fixture");
        QFile file(path);
        require(file.open(QIODevice::WriteOnly) && file.write(encoded) == encoded.size(),
                "write mislabeled repository source");
        file.close();
        const auto reference = snow_shot::image_codec::decode(encoded, format, nullptr);
        auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), reference);
        record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
        record.originalFilePath = path;
        record.originalFileName = QFileInfo(path).fileName();
        record.sourceIdentity = {QStringLiteral("file:") + path};
        {
            storage::PinnedWindowRepository repository(directory.path());
            require(repository.create(record).success && repository.flush().success,
                    "persist mislabeled image file");
        }
        storage::PinnedWindowRepository repository(directory.path());
        const auto restored = repository.loadRecord(record.id);
        const auto admitted = repository.loadRecord(record.id, [](qint64) { return true; });
        const auto preview = repository.loadPreviewSource(record.id);
        require(restored && admitted && preview && samePixels(restored->image, reference) &&
                    samePixels(admitted->image, reference) &&
                    samePixels(preview->image, reference) &&
                    restored->sourceIdentity == record.sourceIdentity &&
                    readBytes(restored->originalFilePath) == encoded,
                "restored pins and previews decode original bytes regardless of file extension");
        require(!repository.loadRecord(record.id, [](qint64) { return false; }) &&
                    !repository.loadPreviewSource(record.id, {}, [] { return true; }),
                "mislabeled stored sources must retain admission and cancellation checks");
    }
}

void pinSourceIdentitySurvivesRestart() {
    QTemporaryDir directory;
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(20, 10), 5));
    const QString sourcePath = directory.filePath(QStringLiteral("original.png"));
    require(record.image.save(sourcePath), "save original file fixture");
    record.sourceKind = storage::PinnedWindowSourceKind::ClipboardImageFile;
    record.originalFilePath = sourcePath;
    record.sourceIdentity = {QStringLiteral("file:") + sourcePath};
    const auto identity = record.sourceIdentity;
    const QString manifest =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "commit source identity");
        const auto stored = repository.loadRecord(id);
        require(stored && stored->sourceIdentity == identity &&
                    stored->originalFilePath != sourcePath,
                "original identity survives rewriting file paths to a private copy");
        record.sourceIdentity = {};
        record.nativeGeometry.translate(20, 30);
        require(repository.updateState(record).success && repository.flush().success,
                "ordinary state updates preserve immutable source identity");
    }
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.sourceIdentity(id) == identity,
                "source identity is available before image loading");
        const auto restored = repository.loadRecord(id);
        require(restored && restored->sourceIdentity == identity,
                "source identity survives restart");
    }
    auto root = QJsonDocument::fromJson(readBytes(manifest)).object();
    auto records = root.value(QStringLiteral("records")).toArray();
    auto item = records.first().toObject();
    item.remove(QStringLiteral("pin_source_identity"));
    records.replace(0, item);
    root.insert(QStringLiteral("records"), records);
    QFile file(manifest);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "open legacy identity fixture");
    file.write(QJsonDocument(root).toJson());
    file.close();
    storage::PinnedWindowRepository repository(directory.path());
    const auto legacy = repository.loadRecord(id);
    require(legacy && !legacy->sourceIdentity.isValid(),
            "legacy records remain readable without invented identity");
}

void borderAndShadowStatesRoundTripWithLegacyDefaults() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary show border storage is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(200, 100), 5));
    record.showBorder = false;
    record.showShadow = true;
    record.borderAppearance =
        snow_shot::ImageFrame{QSize(200, 100), QRectF(8, 8, 184, 84), 16.0, false, {}, true};
    const QString manifest =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "the show border opt-out must be committed to disk");
        const auto demoted = repository.loadRecord(id);
        require(demoted.has_value() && !demoted->showBorder && demoted->showShadow &&
                    demoted->borderAppearance == record.borderAppearance,
                "the show border opt-out must survive payload demotion");
        record.showBorder = true;
        record.showShadow = false;
        require(repository.updateState(record).success && repository.flush().success,
                "re-enabling the border must update persisted metadata");
    }
    {
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded.has_value() && loaded->showBorder && !loaded->showShadow &&
                    loaded->borderAppearance == record.borderAppearance,
                "show border state must survive repository recreation");
        record.borderAppearance = snow_shot::ImageFrame::empty(record.image.size());
        require(repository.updateState(record).success && repository.flush().success,
                "save a pin cropped to the shadow");
    }
    {
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded && loaded->borderAppearance == record.borderAppearance,
                "a known empty frame survives pin storage");
    }

    // Records saved before the preference existed always rendered their rim,
    // so a missing key must restore with the border visible.
    auto root = QJsonDocument::fromJson(readBytes(manifest)).object();
    auto records = root.value(QStringLiteral("records")).toArray();
    auto item = records.at(0).toObject();
    item.remove(QStringLiteral("show_border"));
    item.remove(QStringLiteral("show_shadow"));
    item.remove(QStringLiteral("border_appearance"));
    records.replace(0, item);
    root.insert(QStringLiteral("records"), records);
    QFile file(manifest);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "open show border legacy fixture");
    const QByteArray bytes = QJsonDocument(root).toJson();
    require(file.write(bytes) == bytes.size(), "write show border legacy fixture");
    file.close();
    storage::PinnedWindowRepository repository(directory.path());
    const auto loaded = repository.loadRecord(id);
    require(loaded.has_value() && loaded->showBorder && !loaded->showShadow &&
                !loaded->borderAppearance,
            "legacy records must restore with the border visible and shadow hidden");
}
void transparentLayerModesRoundTrip() {
    using Mode = storage::PinnedTransparentLayerMode;
    QTemporaryDir directory;
    require(directory.isValid(), "transparent layer fixture storage must exist");
    auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                               patternedImage(QSize(200, 100), 5));
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "save the initial pinned record");
    }
    const auto manifest = directory.filePath(QStringLiteral("pinned_windows_v2/index.json"));
    const auto modeKey = QStringLiteral("transparent_layer_mode");
    for (const auto& [mode, key] :
         {std::pair{Mode::ClickThrough, QStringLiteral("click_through")},
          std::pair{Mode::KeepTransparent, QStringLiteral("keep_transparent")},
          std::pair{Mode::Checkerboard, QStringLiteral("checkerboard")}}) {
        {
            storage::PinnedWindowRepository repository(directory.path());
            record.transparentLayerMode = mode;
            require(repository.updateState(record).success && repository.flush().success,
                    "save the transparent layer mode as presentation state");
        }
        const auto root = QJsonDocument::fromJson(readBytes(manifest)).object();
        require(root.value(QStringLiteral("records")).toArray().first().toObject().value(modeKey) ==
                    key,
                "persist each mode with its stable string value");
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(record.id);
        require(loaded && loaded->transparentLayerMode == mode, "load the saved mode from disk");
    }

    auto root = QJsonDocument::fromJson(readBytes(manifest)).object();
    auto records = root.value(QStringLiteral("records")).toArray();
    auto item = records.first().toObject();
    for (const auto& value :
         {QJsonValue(QJsonValue::Undefined), QJsonValue(QStringLiteral("future")), QJsonValue(1)}) {
        item.insert(modeKey, value);
        records.replace(0, item);
        root.insert(QStringLiteral("records"), records);
        const auto bytes = QJsonDocument(root).toJson();
        QFile file(manifest);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                    file.write(bytes) == bytes.size(),
                "write missing or invalid transparent layer metadata");
        file.close();
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(record.id);
        require(loaded && !loaded->transparentLayerMode,
                "older or invalid layer metadata retains the source's default");
    }
}

void malformedCustomBorderRejectsRecord() {
    QTemporaryDir directory;
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(200, 100), 5));
    record.borderAppearance =
        snow_shot::ImageFrame{QSize(200, 100), QRectF(0, 0, 200, 100), 0, false, {}};
    QPainterPath shape;
    shape.addEllipse(QRectF(0, 0, 200, 100));
    record.borderAppearance->region =
        ScreenshotRegionGeometry::fromPath(shape, ScreenshotRegionType::Curve);
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "save custom pin fixture");
    }
    const auto manifest =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    auto root = QJsonDocument::fromJson(readBytes(manifest)).object();
    auto records = root.value(QStringLiteral("records")).toArray();
    auto item = records.first().toObject();
    auto border = item.value(QStringLiteral("border_appearance")).toObject();
    border.insert(QStringLiteral("geometry"), QJsonObject{{QStringLiteral("version"), 999}});
    item.insert(QStringLiteral("border_appearance"), border);
    records[0] = item;
    root.insert(QStringLiteral("records"), records);
    QFile file(manifest);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "open malformed pin fixture");
    file.write(QJsonDocument(root).toJson());
    file.close();
    storage::PinnedWindowRepository repository(directory.path());
    require(!repository.loadRecord(id),
            "malformed custom outline must not restore as a bounding rectangle");
}
void thumbnailStateSurvivesRestartAndExit() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary thumbnail storage is unavailable");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(400, 200), 3));
    record.nativeGeometry = QRect(120, 80, 125, 125);
    record.thumbnailMode = true;
    record.preThumbnailNativeGeometry = QRect(50, 40, 800, 400);
    record.screenDpi = 1.5;
    record.scalePercent = 200.0;
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "thumbnail state must be committed to disk");
    }
    {
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded.has_value() && loaded->thumbnailMode &&
                    loaded->nativeGeometry == record.nativeGeometry &&
                    loaded->preThumbnailNativeGeometry == record.preThumbnailNativeGeometry &&
                    loaded->scalePercent == record.scalePercent,
                "repository restart must retain the mode and both physical rectangles");
        record.thumbnailMode = false;
        record.nativeGeometry = record.preThumbnailNativeGeometry;
        require(repository.updateState(record).success && repository.flush().success,
                "leaving thumbnail mode must update persisted metadata");
    }
    storage::PinnedWindowRepository repository(directory.path());
    const auto loaded = repository.loadRecord(id);
    require(loaded.has_value() && !loaded->thumbnailMode &&
                loaded->nativeGeometry == record.nativeGeometry,
            "thumbnail exit must survive another repository restart");
}
void hideToTopRoundTripsAndRecoversLegacyMetadata() {
    QTemporaryDir directory;
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(200, 100), 2));
    record.nativeGeometry = QRect(-900, 46, 200, 100);
    record.hideToTopMode = true;
    record.hideToTopHandleNativeGeometry = QRect(-900, 40, 30, 6);
    {
        storage::PinnedWindowRepository repository(directory.path());
        record.hideToTopAccentIndex = repository.allocateHideToTopAccent();
        require(record.hideToTopAccentIndex == 0, "first accent starts at blue");
        require(repository.upsert(record).success && repository.flush().success,
                "hide-to-top metadata must commit");
    }
    {
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded && loaded->hideToTopMode && loaded->hideToTopAccentIndex == 0 &&
                    loaded->hideToTopHandleNativeGeometry == record.hideToTopHandleNativeGeometry &&
                    loaded->nativeGeometry == record.nativeGeometry,
                "hide-to-top geometry and accent must survive restart");
        for (int i = 1; i < 14; ++i) {
            require(repository.allocateHideToTopAccent() == i % 13,
                    "accent allocation must continue across restart and wrap at thirteen");
        }
        record.hideToTopMode = false;
        require(repository.updateState(record).success && repository.flush().success,
                "exit must persist while retaining the assigned color");
    }
    const QString manifest =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    const auto original = QJsonDocument::fromJson(readBytes(manifest)).object();
    for (int scenario = 0; scenario < 3; ++scenario) {
        auto root = original;
        auto records = root.value(QStringLiteral("records")).toArray();
        auto item = records.at(0).toObject();
        if (scenario == 0) {
            item.remove(QStringLiteral("hide_to_top_mode"));
            item.remove(QStringLiteral("hide_to_top_handle_geometry"));
            item.remove(QStringLiteral("hide_to_top_accent_index"));
            root.remove(QStringLiteral("next_hide_to_top_accent"));
        } else {
            item.insert(QStringLiteral("hide_to_top_mode"), true);
            item.insert(scenario == 1 ? QStringLiteral("hide_to_top_accent_index")
                                      : QStringLiteral("hide_to_top_handle_geometry"),
                        QStringLiteral("invalid"));
        }
        records.replace(0, item);
        root.insert(QStringLiteral("records"), records);
        QFile file(manifest);
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "open test manifest");
        file.write(QJsonDocument(root).toJson());
        file.close();
        storage::PinnedWindowRepository repository(directory.path());
        const auto loaded = repository.loadRecord(id);
        require(loaded && !loaded->hideToTopMode && loaded->nativeGeometry == record.nativeGeometry,
                "legacy and malformed hide metadata must retain a recoverable normal window");
    }
}

void precisePlacementAndPreviousVersionIsolation() {
    QTemporaryDir directory;
    const QString oldDirectory = QDir(directory.path()).filePath(QStringLiteral("pinned_windows"));
    require(QDir().mkpath(oldDirectory), "create previous-version fixture");
    const QString oldIndex = QDir(oldDirectory).filePath(QStringLiteral("index.json"));
    QFile oldFile(oldIndex);
    require(oldFile.open(QIODevice::WriteOnly), "write previous-version fixture");
    const QByteArray oldBytes = QByteArrayLiteral("{\"format_version\":1,\"records\":[]}");
    oldFile.write(oldBytes);
    oldFile.close();
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto record = recordWithId(id, patternedImage(QSize(321, 181), 9));
    record.initialWindowSize = QSize(301, 201);
    record.screenDpi = 2.;
    record.placement = {QStringLiteral("Retina"), QStringLiteral("display-serial"),
                        QPointF(-10.5, 38.5), QSize(321, 181)};
    record.preThumbnailPlacement = {QStringLiteral("External"), QStringLiteral("external-serial"),
                                    QPointF(40.25, 60.75), QSize(800, 450)};
    record.hideToTopPlacement = {QStringLiteral("Retina"), QStringLiteral("display-serial"),
                                 QPointF(10.5, 38), QSize(60, 12)};
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "save precise placement");
    }
    storage::PinnedWindowRepository restored(directory.path());
    const auto loaded = restored.loadRecord(id);
    require(loaded && loaded->placement == record.placement &&
                loaded->preThumbnailPlacement == record.preThumbnailPlacement &&
                loaded->hideToTopPlacement == record.hideToTopPlacement &&
                loaded->initialWindowSize == record.initialWindowSize &&
                loaded->image.size() == record.image.size() &&
                loaded->placement.units == storage::kPinnedGeometryUnits,
            "all placement states must retain display identity and fractional point positions");
    require(readBytes(oldIndex) == oldBytes,
            "version two must not modify or reinterpret previous-version storage");
}

void managementLifecycleAndRetention() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto now = QDateTime::currentDateTimeUtc();
    const auto make = [&]() {
        return recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                            patternedImage({8, 8}, 1));
    };
    auto first = make();
    first.creationSource = storage::PinnedWindowCreationSource::Clipboard;
    auto second = make();
    auto protectedRecord = make();
    require(repository.upsert(first).success && repository.upsert(second).success &&
                repository.upsert(protectedRecord).success,
            "create management records");
    const auto original = repository.loadRecord(first.id);
    require(original && original->createdUtc.isValid() && !original->ignored,
            "new pins must have creation metadata and be retained");
    require(repository.markClosed(first.id, now).success &&
                repository.markClosed(second.id, now).success,
            "close pins");
    require(repository.loadRecord(second.id)->activitySequence >
                repository.loadRecord(first.id)->activitySequence,
            "equal-time closes must retain deterministic order");
    require(repository.updateState(first).success, "stale snapshot update");
    auto closed = repository.loadRecord(first.id);
    require(closed->ignored &&
                closed->creationSource == storage::PinnedWindowCreationSource::Clipboard &&
                closed->createdUtc == original->createdUtc,
            "state updates must preserve lifecycle metadata");
    auto policy = repository.policy();
    policy.maxEntries = 1;
    require(repository.setPolicy(policy).success, "set closed-record count limit");
    require(!repository.loadRecord(first.id) && repository.loadRecord(second.id) &&
                repository.loadRecord(protectedRecord.id),
            "prune oldest closed pin without affecting retained pins");
    require(!repository.upsertExisting(first).success,
            "late state save must not recreate pruned record");
    require(repository.markRestored(second.id).success &&
                !repository.loadRecord(second.id)->ignored,
            "restore must unignore record");
    require(repository.clearClosed().success && repository.summaries().size() == 2,
            "clear closed must protect restored pins");
    auto pending = make();
    repository.reserveCreation(pending.id);
    require(repository.markClosed(pending.id, now).success && repository.upsert(pending).success &&
                repository.loadRecord(pending.id)->ignored,
            "close before first image publication must survive");
    require(repository.remove(pending.id).success && !repository.upsertExisting(pending).success,
            "destroy blocks late state publication");
    require(repository.markClosed(second.id, now).success, "close before disabling history");
    policy.enabled = false;
    require(repository.setPolicy(policy).success, "disable closed history");
    require(repository.loadRecord(second.id).has_value(),
            "disabling keeps existing closed records");
    require(repository.markClosed(protectedRecord.id, now).success &&
                !repository.loadRecord(protectedRecord.id),
            "future closes delete when disabled");
    require(repository.flush().success, "flush management metadata");
    storage::PinnedWindowRepository reloaded(directory.path(), true, 30000);
    const auto restored = reloaded.loadRecord(second.id);
    require(restored && restored->ignored && restored->lastClosedUtc == now &&
                restored->activitySequence > 0,
            "closed lifecycle survives restart");
    policy.enabled = true;
    policy.retentionDays = 1;
    require(reloaded.setPolicy(policy).success && reloaded.enforcePolicy(now.addDays(2)).success &&
                reloaded.summaries().isEmpty(),
            "retention age uses close date");
}

void managementDiskQuotaAndRestorationProtection() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto make = [&]() {
        return recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                            patternedImage({2, 2}, 1));
    };
    auto active = make();
    auto closed = make();
    require(repository.upsert(active).success && repository.upsert(closed).success,
            "seed quota records");
    auto policy = repository.policy();
    policy.keepPermanently = true;
    policy.maxDiskMiB = 128;
    require(repository.setPolicy(policy).success && repository.markClosed(closed.id).success &&
                repository.setRecordsHidden({active.id}, true).success &&
                repository.flush().success,
            "persist quota fixture");
    for (const auto& id : {active.id, closed.id}) {
        QFile payload(payloadFilePath(directory.path(), id));
        require(payload.open(QIODevice::ReadWrite) && payload.resize(129LL * 1024 * 1024),
                "extend payload for deterministic byte accounting");
    }
    require(repository.enforcePolicy().success && repository.summaries().size() == 2,
            "permanent retention bypasses disk quota");
    require(repository.beginRestore(closed.id).success &&
                !repository.beginRestore(closed.id).success,
            "restoration reservation excludes duplicate attempts");
    policy.keepPermanently = false;
    require(repository.setPolicy(policy).success && repository.summaries().size() == 2,
            "quota must protect an in-flight restoration");
    repository.cancelRestore(closed.id);
    require(repository.enforcePolicy().success, "apply disk quota after restore cancellation");
    const auto survivor = repository.summary(active.id);
    require(!repository.summary(closed.id) && survivor && !survivor->ignored && survivor->hidden,
            "disk quota removes closed pins without revealing hidden pins");
}

void membershipAndPreviewRevisionsTrackOnlyTheirSources() {
    QTemporaryDir directory;
    require(directory.isValid(), "revision fixture needs a directory");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    quint64 previewRevision = 0;
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        auto record = recordWithId(id, patternedImage({12, 8}, 1));
        require(repository.upsert(record).success, "create revision fixture");
        const quint64 membershipRevision = repository.membershipRevision();
        previewRevision = *repository.previewSourceRevision(id);
        record.opacityPercent = 70;
        require(repository.updateState(record).success &&
                    repository.membershipRevision() == membershipRevision &&
                    repository.previewSourceRevision(id) == previewRevision,
                "state-only saves must not rebuild membership or thumbnails");
        require(repository.markClosed(id).success &&
                    repository.membershipRevision() > membershipRevision,
                "closing a pin changes membership");
        const quint64 closedRevision = repository.membershipRevision();
        require(repository.markRestored(id).success &&
                    repository.membershipRevision() > closedRevision,
                "restoring a pin changes membership");
        record.image = patternedImage({12, 8}, 2);
        require(repository.upsert(record).success, "change preview source");
        previewRevision = *repository.previewSourceRevision(id);
        require(repository.flush().success, "commit stable preview revision");
    }
    {
        storage::PinnedWindowRepository reloaded(directory.path(), true, 30000);
        require(reloaded.previewSourceRevision(id) == previewRevision,
                "disk thumbnail keys must remain stable across restart");
        require(reloaded.remove(id).success && reloaded.flush().success,
                "remove source before reusing its id");
    }
    storage::PinnedWindowRepository recreated(directory.path(), true, 30000);
    require(recreated.upsert(recordWithId(id, patternedImage({12, 8}, 3))).success &&
                *recreated.previewSourceRevision(id) > previewRevision,
            "recreated ids must not reuse a stale disk thumbnail key");
}

void deferredPolicyEnforcementRunsOnlyWhenRequested() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    auto first =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({2, 2}, 1));
    auto second =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({2, 2}, 2));
    const auto peer =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({2, 2}, 3));
    const QString pending = QUuid::createUuid().toString(QUuid::WithoutBraces);
    repository.reserveCreation(pending);
    require(repository.upsert(first).success && repository.upsert(second).success &&
                repository.upsert(peer).success &&
                repository.markClosedDeferred(first.id).success &&
                repository.markClosedDeferred(second.id).success &&
                repository.setRecordsHidden({peer.id, pending}, true).success,
            "seed closed history alongside hidden persisted and pending pins");
    const auto visibility = repository.visibilityRevision();
    auto policy = repository.policy();
    policy.maxEntries = 1;
    require(repository.setPolicy(policy, false).success && repository.summary(first.id),
            "deferred policy update leaves cleanup to the maintenance worker");
    require(repository.enforcePolicy().success && !repository.summary(first.id) &&
                repository.summary(second.id),
            "maintenance removes only the oldest closed pin");
    const auto saved = repository.summary(peer.id);
    const auto reserved = repository.summary(pending);
    require(saved && saved->hidden && !saved->ignored && reserved && reserved->hidden &&
                !reserved->ignored && repository.visibilityRevision() == visibility,
            "count quota preserves hidden pins without publishing a visibility change");
    require(repository.flush().success, "flush the pruned history");
    storage::PinnedWindowRepository reloaded(directory.path(), false);
    const auto restored = reloaded.summary(peer.id);
    require(!reloaded.summary(first.id) && restored && restored->hidden,
            "the removal and surviving hidden state persist together");
}

void managementPolicySizeCacheTracksPayloadCommits() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    auto record =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({2, 2}, 1));
    auto policy = repository.policy();
    policy.maxDiskMiB = 128;
    require(repository.setPolicy(policy).success && repository.upsert(record).success &&
                repository.markClosed(record.id).success && repository.flush().success &&
                repository.enforcePolicy().success,
            "warm closed-record disk usage");

    auto changed = repository.loadRecord(record.id);
    require(changed.has_value(), "load closed record before payload update");
    changed->canvasSession = QByteArrayLiteral("changed canvas state");
    require(repository.updateState(*changed).success && repository.flush().success,
            "commit changed payload after disk usage was cached");
    QFile payload(payloadFilePath(directory.path(), record.id));
    require(payload.open(QIODevice::ReadWrite) && payload.resize(129LL * 1024 * 1024),
            "extend committed payload for deterministic quota accounting");
    require(repository.enforcePolicy().success && !repository.loadRecord(record.id),
            "payload commit invalidates cached disk usage before quota enforcement");
}

void managementCreationOrderSurvivesOutOfOrderEncoding() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto now = QDateTime::currentDateTimeUtc();
    auto first =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({2, 2}, 1));
    auto second = first;
    second.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    repository.reserveCreation(first.id, now);
    repository.reserveCreation(second.id, now);
    require(repository.upsert(second).success && repository.upsert(first).success,
            "image encoding may finish in reverse creation order");
    require(repository.loadRecord(first.id)->activitySequence <
                    repository.loadRecord(second.id)->activitySequence &&
                repository.loadRecord(first.id)->createdUtc == now,
            "creation order and date belong to window creation, not encoding completion");
}

void managementExpiresBeforeApplyingQuotas() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto now = QDateTime::currentDateTimeUtc();
    auto policy = repository.policy();
    policy.keepPermanently = true;
    policy.maxEntries = 1;
    require(repository.setPolicy(policy).success, "suspend cleanup for clock-change fixture");
    const auto retained =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({2, 2}, 1));
    auto expired = retained;
    expired.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    require(repository.upsert(retained).success && repository.upsert(expired).success &&
                repository.markClosed(retained.id, now).success &&
                repository.markClosed(expired.id, now.addDays(-8)).success,
            "close records across a backward wall-clock adjustment");
    policy.keepPermanently = false;
    require(repository.setPolicy(policy).success && repository.summaries().size() == 1 &&
                repository.loadRecord(retained.id).has_value(),
            "expired records must be removed before count quota consumes an unexpired record");
}

void managementLegacyMetadataDefaults() {
    QTemporaryDir directory;
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    {
        storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(recordWithId(id, patternedImage({2, 2}, 1))).success &&
                    repository.flush().success,
                "write legacy fixture");
    }
    const QString path =
        QDir(directory.path()).filePath(QStringLiteral("pinned_windows_v2/index.json"));
    auto root = QJsonDocument::fromJson(readBytes(path)).object();
    auto entries = root.value(QStringLiteral("records")).toArray();
    auto item = entries[0].toObject();
    for (const auto* key :
         {"creation_source", "created_utc", "last_closed_utc", "ignored", "activity_sequence"})
        item.remove(QString::fromLatin1(key));
    entries[0] = item;
    root.insert(QStringLiteral("records"), entries);
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "edit legacy fixture");
    file.write(QJsonDocument(root).toJson());
    file.close();
    storage::PinnedWindowRepository repository(directory.path());
    const auto loaded = repository.loadRecord(id);
    require(loaded && !loaded->ignored &&
                loaded->creationSource == storage::PinnedWindowCreationSource::Other &&
                loaded->createdUtc == loaded->updatedUtc,
            "legacy records remain retained with recoverable metadata");
}

void managementHasNoTotalRecordCap() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    for (int i = 0; i < 140; ++i) {
        auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                   patternedImage({2, 2}, i));
        require(repository.upsert(record).success,
                "active pins must not be capped by closed-history limits");
    }
    require(repository.flush().success, "flush more than 128 pins");
    storage::PinnedWindowRepository reloaded(directory.path());
    require(reloaded.summaries().size() == 140, "loading must not truncate at 128 pins");
}

void previewsReadOnlySourcePayloadAndKeepStableRevision() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                               patternedImage({64, 32}, 7));
    record.canvasSession = QByteArrayLiteral("first drawing");
    record.recognitionResults = QByteArrayLiteral("first recognition");
    require(repository.upsert(record).success && repository.flush().success,
            "save preview source with unrelated payloads");

    const auto revision = repository.previewSourceRevision(record.id);
    const auto preview = repository.loadPreviewSource(record.id);
    require(revision && preview && samePixels(preview->image, record.image) &&
                preview->originalHtml.isEmpty() && preview->originalText.isEmpty(),
            "preview reads the saved source image");

    const QString extraPath =
        QDir(directory.path())
            .filePath(
                QStringLiteral("pinned_windows_v2/pins/%1/canvas_session.bin").arg(record.id));
    require(QFile::remove(extraPath), "remove unrelated drawing payload");
    const auto recovered = repository.loadRecord(record.id);
    require(repository.loadPreviewSource(record.id).has_value() && recovered &&
                samePixels(recovered->image, record.image) && recovered->canvasSession.isEmpty(),
            "a missing drawing payload must not hide the restorable source image");

    record.canvasSession = QByteArrayLiteral("second drawing");
    require(repository.updateState(record).success &&
                repository.previewSourceRevision(record.id) == revision,
            "drawing updates do not invalidate the source preview");
    require(repository.upsert(record).success &&
                repository.previewSourceRevision(record.id) == revision,
            "a subsequent state save keeps the immutable source revision");
    record.image = patternedImage({64, 32}, 19);
    require(repository.upsert(record).success &&
                repository.previewSourceRevision(record.id) != revision,
            "replacing image content invalidates the source preview");
}

void bulkRemovalIsAtomicAndNotifiesOnce() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    QVector<QString> ids;
    for (int index = 0; index < 20; ++index) {
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        ids.push_back(id);
        require(repository.upsert(recordWithId(id, patternedImage({2, 2}, index))).success,
                "create bulk-removal fixture");
    }
    require(repository.flush().success, "commit bulk-removal fixture");
    std::atomic_int notifications{0};
    repository.setChangedCallback([&notifications]() { ++notifications; });
    require(!repository.removeMany({ids.front(), QStringLiteral("../invalid")}).success &&
                repository.summaries().size() == ids.size() && notifications == 0,
            "invalid bulk removal leaves every record untouched");
    require(repository.removeMany(ids).success && repository.summaries().isEmpty() &&
                notifications == 1,
            "bulk removal updates all records with one change notification");
    repository.setChangedCallback({});
}

void batchGroupAssignmentPreflightsAndNotifiesOnce() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary batch-group storage is unavailable");
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const QString groupId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    require(repository
                .setGroups({{QStringLiteral("default"), QStringLiteral("Default"), true},
                            {groupId, QStringLiteral("Batch"), false}},
                           QStringLiteral("default"))
                .success,
            "create batch-group destination");
    QVector<QString> ids;
    for (int index = 0; index < 3; ++index) {
        const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        ids.append(id);
        require(repository.upsert(recordWithId(id, patternedImage({4, 4}, index))).success,
                "create batch-group source records");
    }
    const QString pendingId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    repository.reserveCreation(pendingId);
    require(repository.flush().success, "commit batch-group source records");
    const auto sourceRevision = repository.previewSourceRevision(ids.front());
    const auto membershipRevision = repository.membershipRevision();
    std::atomic_int notifications{0};
    repository.setChangedCallback([&notifications]() { ++notifications; });

    require(
        !repository.setRecordsGroup({ids.front(), QStringLiteral("../invalid")}, groupId).success &&
            !repository
                 .setRecordsGroup({ids.front(), ids.at(1)},
                                  QUuid::createUuid().toString(QUuid::WithoutBraces))
                 .success &&
            repository.loadRecord(ids.front())->groupId == QStringLiteral("default") &&
            repository.loadRecord(ids.at(1))->groupId == QStringLiteral("default") &&
            repository.membershipRevision() == membershipRevision && notifications == 0,
        "invalid IDs or destination must reject a complete batch without partial changes");
    repository.suspendWrites(true);
    const bool suspendedAssignment = repository.setRecordsGroup(ids, groupId).success;
    repository.suspendWrites(false);
    require(!suspendedAssignment &&
                repository.loadRecord(ids.front())->groupId == QStringLiteral("default") &&
                repository.membershipRevision() == membershipRevision && notifications == 0,
            "storage migration rejects batch assignment without changing membership");

    require(repository.setRecordsGroup({ids.front(), ids.at(1), ids.front(), pendingId}, groupId)
                    .success &&
                repository.loadRecord(ids.front())->groupId == groupId &&
                repository.loadRecord(ids.at(1))->groupId == groupId &&
                repository.loadRecord(ids.back())->groupId == QStringLiteral("default") &&
                !repository.loadRecord(pendingId).has_value() &&
                repository.membershipRevision() == membershipRevision + 1 && notifications == 1 &&
                repository.previewSourceRevision(ids.front()) == sourceRevision,
            "batch assignment changes only selected records with one metadata notification");
    require(repository.setRecordsGroup({ids.front(), ids.at(1)}, groupId).success &&
                repository.setRecordsGroup({}, groupId).success && notifications == 1 &&
                repository.membershipRevision() == membershipRevision + 1,
            "unchanged and empty assignments must not invalidate membership or previews");
    repository.setChangedCallback({});

    auto pending = recordWithId(pendingId, patternedImage({4, 4}, 9));
    pending.groupId = groupId;
    const auto prepared =
        storage::PreparedPngImage::fromBytes(pending.image.size(), pngBytes(pending.image, 6));
    require(prepared && repository.createReserved(pending, *prepared).success &&
                repository.flush().success,
            "batch assignment preserves reservation for a later source save in the new group");
    storage::PinnedWindowRepository reopened(directory.path(), false, 30000);
    require(reopened.loadRecord(ids.front())->groupId == groupId &&
                reopened.loadRecord(ids.at(1))->groupId == groupId &&
                reopened.loadRecord(ids.back())->groupId == QStringLiteral("default") &&
                reopened.loadRecord(pendingId)->groupId == groupId &&
                !reopened.setRecordsGroup({ids.front(), ids.at(1)}, QStringLiteral("default"))
                     .success &&
                reopened.loadRecord(ids.front())->groupId == groupId,
            "batch group assignment survives reload and read-only rejection");
}

void canceledCreationReleasesLifecycleState() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary storage directory is unavailable");
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const QDateTime firstTime = QDateTime::currentDateTimeUtc().addSecs(-60);
    const QDateTime secondTime = firstTime.addSecs(30);
    auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                               patternedImage({8, 8}, 17));
    const auto prepared =
        storage::PreparedPngImage::fromBytes(record.image.size(), pngBytes(record.image, 6));
    require(prepared.has_value(), "prepare reserved pin source");

    repository.reserveCreation(record.id, firstTime);
    require(repository.markClosed(record.id, firstTime).success,
            "close can precede first publication");
    repository.cancelCreation(record.id);
    require(!repository.createReserved(record, *prepared).success,
            "canceled asynchronous publication must not create a record");

    repository.reserveCreation(record.id, secondTime);
    require(repository.createReserved(record, *prepared).success,
            "a new explicit reservation can create a record");
    const auto created = repository.loadRecord(record.id);
    require(created && !created->ignored && created->createdUtc == secondTime,
            "cancellation must release both creation and close state");
    require(repository.remove(record.id).success && !repository.upsertExisting(record).success,
            "a late update must not recreate a removed record");

    repository.reserveCreation(record.id, secondTime);
    require(repository.createReserved(record, *prepared).success,
            "removed IDs must not remain in a permanent tombstone set");
    require(repository.remove(record.id).success, "remove explicitly recreated record");

    const QString removedBeforeCreate = QUuid::createUuid().toString(QUuid::WithoutBraces);
    record.id = removedBeforeCreate;
    repository.reserveCreation(record.id);
    require(repository.remove(record.id).success &&
                !repository.createReserved(record, *prepared).success,
            "deletion must revoke an outstanding first save");

    record.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    repository.reserveCreation(record.id);
    require(repository.markClosed(record.id).success && repository.clearClosed().success &&
                !repository.createReserved(record, *prepared).success,
            "clearing closed pins must revoke an outstanding first save");
}

class OperationBarrier final {
  public:
    explicit OperationBarrier(storage::PinnedWindowOperation operation)
        : m_operation(operation), m_entered(m_entry.get_future()),
          m_released(m_release.get_future().share()) {}

    void arm() {
        m_armed.store(true);
    }

    void observe(storage::PinnedWindowOperation operation) {
        if (operation == m_operation && m_armed.exchange(false)) {
            m_entry.set_value();
            m_released.wait();
        }
    }

    void waitUntilEntered() {
        require(m_entered.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
                "repository operation did not reach its barrier");
    }

    void release() {
        m_release.set_value();
    }

  private:
    storage::PinnedWindowOperation m_operation;
    std::atomic_bool m_armed = false;
    std::promise<void> m_entry;
    std::future<void> m_entered;
    std::promise<void> m_release;
    std::shared_future<void> m_released;
};

void payloadReadsKeepTheirRevisionWithoutBlockingMetadata() {
    for (const bool preview : {false, true}) {
        QTemporaryDir directory;
        OperationBarrier barrier(storage::PinnedWindowOperation::PayloadRead);
        storage::PinnedWindowRepository repository(
            directory.path(), true, 30000,
            [&barrier](storage::PinnedWindowOperation operation) { barrier.observe(operation); });
        auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                   patternedImage({19, 13}, 29));
        record.canvasSession = QByteArrayLiteral("original canvas revision");
        const auto original = record;
        require(repository.upsert(record).success && repository.flush().success,
                "commit the original payload read revision");
        barrier.arm();
        auto reading = std::async(std::launch::async, [&repository, &record, preview]() {
            if (preview) {
                const auto source = repository.loadPreviewSource(record.id);
                return source ? source->image : QImage();
            }
            const auto loaded = repository.loadRecord(record.id);
            require(loaded &&
                        loaded->canvasSession == QByteArrayLiteral("original canvas revision"),
                    "admitted full reads must keep their original canvas revision");
            return loaded->image;
        });
        barrier.waitUntilEntered();
        record.image = patternedImage({19, 13}, 31);
        record.canvasSession = QByteArrayLiteral("replacement canvas revision");
        auto mutation = std::async(std::launch::async, [&repository, record]() {
            return repository.upsertExisting(record).success &&
                   repository.markClosedDeferred(record.id).success &&
                   repository.beginRestore(record.id).success &&
                   repository.markRestored(record.id).success;
        });
        const bool responsive =
            mutation.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        auto writing =
            std::async(std::launch::async, [&repository]() { return repository.flush(); });
        barrier.release();
        const auto image = reading.get();
        require(responsive && mutation.get(),
                "payload reads must not block source updates, close, or restore metadata");
        const auto writeResult = writing.get();
        require(writeResult.success, "commit the replacement after the admitted read finishes");
        require(samePixels(image, original.image),
                "an admitted read must finish before its files are overwritten");
        const auto replaced = repository.loadRecord(record.id);
        require(replaced && samePixels(replaced->image, record.image) &&
                    replaced->canvasSession == record.canvasSession && !replaced->ignored,
                "later reads must see the complete replacement revision and restored lifecycle");
    }
}

void recordDeletionDoesNotInvalidateAdmittedPayloadRead() {
    QTemporaryDir directory;
    OperationBarrier barrier(storage::PinnedWindowOperation::PayloadRead);
    storage::PinnedWindowRepository repository(
        directory.path(), true, 30000,
        [&barrier](storage::PinnedWindowOperation operation) { barrier.observe(operation); });
    const auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                     patternedImage({17, 11}, 33));
    require(repository.upsert(record).success && repository.flush().success,
            "commit a payload before its concurrent deletion");
    barrier.arm();
    auto reading = std::async(
        std::launch::async, [&repository, &record]() { return repository.loadRecord(record.id); });
    barrier.waitUntilEntered();
    auto removing = std::async(std::launch::async, [&repository, &record]() {
        return repository.remove(record.id).success && !repository.upsertExisting(record).success &&
               repository.summaries().isEmpty();
    });
    const bool responsive = removing.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    auto writing = std::async(std::launch::async, [&repository]() { return repository.flush(); });
    barrier.release();
    const auto loaded = reading.get();
    require(responsive && removing.get(),
            "deletion must complete while an admitted read is paused");
    require(
        writing.get().success && loaded && samePixels(loaded->image, record.image) &&
            !repository.loadRecord(record.id) &&
            !QFileInfo::exists(payloadFilePath(directory.path(), record.id)),
        "deletion must reclaim files after admitted readers finish without resurrecting records");
}

void retentionWorkDoesNotBlockLifecycleUpdates() {
    enum class Entry { Sweep, Close, Policy };
    for (const auto entry : {Entry::Sweep, Entry::Close, Entry::Policy}) {
        for (const bool waitForWriter : {false, true}) {
            QTemporaryDir directory;
            OperationBarrier barrier(waitForWriter ? storage::PinnedWindowOperation::PayloadWrite
                                                   : storage::PinnedWindowOperation::RetentionScan);
            std::promise<void> retentionWait;
            auto waiting = retentionWait.get_future();
            std::atomic_bool waitObserved = false;
            storage::PinnedWindowRepository repository(
                directory.path(), true, 30000,
                [&barrier, &retentionWait,
                 &waitObserved](storage::PinnedWindowOperation operation) {
                    barrier.observe(operation);
                    if (operation == storage::PinnedWindowOperation::RetentionWait &&
                        !waitObserved.exchange(true))
                        retentionWait.set_value();
                });
            auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                       patternedImage({13, 9}, 35));
            require(repository.upsert(record).success && repository.flush().success &&
                        repository.markClosedDeferred(record.id).success,
                    "seed a closed record for concurrent maintenance");
            auto policy = repository.policy();
            policy.maxEntries = 1;
            require(repository.setPolicy(policy, false).success,
                    "defer the single-entry retention policy");
            barrier.arm();
            std::future<storage::StorageResult> writing;
            if (waitForWriter) {
                writing =
                    std::async(std::launch::async, [&repository]() { return repository.flush(); });
                barrier.waitUntilEntered();
            }
            auto maintenance =
                std::async(std::launch::async, [&repository, record, policy, entry]() {
                    switch (entry) {
                    case Entry::Close:
                        return repository.markClosed(record.id);
                    case Entry::Policy:
                        return repository.setPolicy(policy);
                    case Entry::Sweep:
                        return repository.enforcePolicy();
                    }
                    return storage::StorageResult::failure(
                        QStringLiteral("Unknown retention test entry"));
                });
            if (waitForWriter) {
                require(waiting.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
                        "retention must reach its active-writer wait");
            } else {
                barrier.waitUntilEntered();
            }
            auto pending = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                        patternedImage({13, 9}, 37));
            const auto prepared = storage::PreparedPngImage::fromBytes(pending.image.size(),
                                                                       pngBytes(pending.image, 6));
            require(prepared.has_value(), "prepare the late pinned source");
            auto mutation =
                std::async(std::launch::async, [&repository, record, pending, prepared]() mutable {
                    if (!repository.beginRestore(record.id).success ||
                        !repository.markRestored(record.id).success)
                        return false;
                    record.canvasSession =
                        QByteArrayLiteral("updated while maintenance was paused");
                    if (!repository.updateState(record).success)
                        return false;
                    repository.reserveCreation(pending.id);
                    if (!repository.markClosedDeferred(pending.id).success ||
                        !repository.createReserved(pending, *prepared).success)
                        return false;
                    pending.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
                    repository.reserveCreation(pending.id);
                    return repository.markClosedDeferred(pending.id).success &&
                           repository.remove(pending.id).success &&
                           !repository.createReserved(pending, *prepared).success;
                });
            const bool responsive =
                mutation.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
            barrier.release();
            require(responsive && mutation.get(),
                    "retention scans and writer waits must not block lifecycle mutations");
            if (writing.valid())
                require(writing.get().success,
                        "commit concurrent metadata after the writer resumes");
            require(maintenance.get().success && repository.flush().success,
                    "complete concurrent maintenance and payload commits");
            const auto restored = repository.loadRecord(record.id);
            const auto lateClosed = repository.loadRecord(pending.id);
            require(
                restored && !restored->ignored && lateClosed && lateClosed->ignored &&
                    repository.summaries().size() == 2,
                "stale sweeps must protect restored records and preserve closes before first save");
        }
    }
}

void disabledRetentionDoesNotWaitForActiveWriter() {
    for (const bool permanent : {false, true}) {
        QTemporaryDir directory;
        OperationBarrier barrier(storage::PinnedWindowOperation::PayloadWrite);
        storage::PinnedWindowRepository repository(
            directory.path(), true, 30000,
            [&barrier](storage::PinnedWindowOperation operation) { barrier.observe(operation); });
        const auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                         patternedImage({11, 7}, 39));
        require(repository.upsert(record).success, "create a record before a paused write");
        auto policy = repository.policy();
        policy.enabled = permanent;
        policy.keepPermanently = permanent;
        require(repository.setPolicy(policy, false).success, "defer bypassed retention settings");
        barrier.arm();
        auto writing =
            std::async(std::launch::async, [&repository]() { return repository.flush(); });
        barrier.waitUntilEntered();
        auto maintenance =
            std::async(std::launch::async, [&repository]() { return repository.enforcePolicy(); });
        const bool responsive =
            maintenance.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        barrier.release();
        require(responsive && maintenance.get().success && writing.get().success,
                "disabled and permanent retention must bypass active-writer waits");
    }
}

void storageExchangeDrainsReadersAndRejectsStaleAdmissions() {
    for (const bool preview : {false, true}) {
        for (const bool leased : {false, true}) {
            QTemporaryDir sourceDirectory;
            QTemporaryDir destinationDirectory;
            OperationBarrier barrier(leased ? storage::PinnedWindowOperation::PayloadRead
                                            : storage::PinnedWindowOperation::PayloadReadAdmission);
            std::promise<void> drainReached;
            auto draining = drainReached.get_future();
            std::atomic_bool drainObserved = false;
            std::atomic_bool oldPayloadRead = false;
            storage::PinnedWindowRepository repository(
                sourceDirectory.path(), true, 30000,
                [&barrier, &drainReached, &drainObserved,
                 &oldPayloadRead](storage::PinnedWindowOperation operation) {
                    if (operation == storage::PinnedWindowOperation::PayloadRead)
                        oldPayloadRead.store(true);
                    barrier.observe(operation);
                    if (operation == storage::PinnedWindowOperation::StorageReadDrain &&
                        !drainObserved.exchange(true))
                        drainReached.set_value();
                });
            auto prepared = std::make_unique<storage::PinnedWindowRepository>(
                destinationDirectory.path(), true, 30000);
            auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                       patternedImage({9, 5}, 41));
            const auto originalImage = record.image;
            require(repository.upsert(record).success && repository.flush().success,
                    "commit the original storage generation");
            record.image = patternedImage({9, 5}, 43);
            require(prepared->upsert(record).success && prepared->flush().success,
                    "commit the prepared storage generation");
            barrier.arm();
            auto reading = std::async(
                std::launch::async, [&repository, &record, preview]() -> std::optional<QImage> {
                    if (preview) {
                        const auto source = repository.loadPreviewSource(record.id);
                        return source ? std::optional<QImage>(source->image) : std::nullopt;
                    }
                    const auto loaded = repository.loadRecord(record.id);
                    return loaded ? std::optional<QImage>(loaded->image) : std::nullopt;
                });
            barrier.waitUntilEntered();
            auto exchanging =
                std::async(std::launch::async, [&repository, &prepared, &sourceDirectory]() {
                    repository.suspendWrites(true);
                    repository.exchangeStorage(*prepared);
                    prepared.reset();
                    // The real migration removes old files after activation.
                    const bool removed = QDir(sourceDirectory.path()).removeRecursively();
                    repository.suspendWrites(false);
                    return removed;
                });
            require(draining.wait_for(std::chrono::seconds(5)) == std::future_status::ready,
                    "migration must fence new readers before draining its payload leases");
            if (leased) {
                require(!repository.loadRecord(record.id) &&
                            !repository.loadPreviewSource(record.id) &&
                            repository.summaries().size() == 1 &&
                            exchanging.wait_for(std::chrono::milliseconds(0)) !=
                                std::future_status::ready,
                        "migration must wait for admitted readers while metadata queries proceed");
                barrier.release();
                const auto original = reading.get();
                require(original && samePixels(*original, originalImage) && exchanging.get(),
                        "admitted reads must finish before migration unlinks their source files");
            } else {
                require(exchanging.wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
                            exchanging.get(),
                        "a captured generation without a file lease must not block migration");
                barrier.release();
                require(
                    !reading.get() && !oldPayloadRead.load(),
                    "stale full and preview captures must revalidate before reading old payloads");
            }
            const auto current = repository.loadRecord(record.id);
            require(current && samePixels(current->image, record.image),
                    "new reads must use the activated storage generation after old-file cleanup");
        }
    }
}

storage::StorageResult createVisibilityImage(storage::PinnedWindowRepository& repository,
                                             const storage::PinnedWindowRecord& record,
                                             bool reserved = false) {
    const auto prepared =
        storage::PreparedPngImage::fromBytes(record.image.size(), pngBytes(record.image, 6));
    require(prepared.has_value(), "prepare visibility fixture source");
    return reserved ? repository.createReserved(record, *prepared)
                    : repository.create(record, *prepared);
}

void lifecycleSummariesCoverPendingAndPersistedPinsWithoutPayloadReads() {
    QTemporaryDir directory;
    int payloadReads = 0;
    storage::PinnedWindowRepository repository(
        directory.path(), true, 30000, [&](storage::PinnedWindowOperation operation) {
            if (operation == storage::PinnedWindowOperation::PayloadRead)
                ++payloadReads;
        });
    const auto created = QDateTime::currentDateTimeUtc();
    auto pending = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                patternedImage({4, 4}, 21));
    auto persisted = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                  patternedImage({4, 4}, 23));
    persisted.updatedUtc = created.addSecs(1);
    repository.reserveCreation(pending.id, created);
    require(repository.upsert(persisted).success &&
                repository.setRecordsHidden({pending.id, persisted.id}, true).success,
            "seed pending and persisted lifecycle metadata");
    const auto revision = repository.revision();
    const auto pendingSummary = repository.summary(pending.id);
    const auto persistedSummary = repository.summary(persisted.id);
    require(pendingSummary && pendingSummary->pending && pendingSummary->hidden &&
                !pendingSummary->ignored && pendingSummary->createdUtc == created &&
                persistedSummary && !persistedSummary->pending && persistedSummary->hidden,
            "ID lookup preserves hidden metadata across both lifecycle states");
    const auto combined = repository.summariesIncludingPending();
    require(repository.summaries().size() == 1 && combined.size() == 2 &&
                combined.first().id == pending.id && combined.last().id == persisted.id &&
                !repository.summary(QStringLiteral("../invalid")) &&
                !repository.summary(QUuid::createUuid().toString(QUuid::WithoutBraces)) &&
                repository.revision() == revision && payloadReads == 0,
            "unified metadata is sorted, complete and read-only without loading payloads");
    require(repository.markClosedDeferred(pending.id).success, "close a pending metadata pin");
    const auto closed = repository.summary(pending.id);
    require(closed && closed->pending && closed->ignored && !closed->hidden &&
                closed->lastClosedUtc.isValid() &&
                closed->activitySequence > pendingSummary->activitySequence,
            "pending metadata gives Close precedence over Hide");
    require(createVisibilityImage(repository, pending, true).success,
            "transfer a pending pin into persisted storage");
    const auto saved = repository.summary(pending.id);
    const auto savedSummaries = repository.summariesIncludingPending();
    require(saved && !saved->pending && saved->ignored && saved->createdUtc == closed->createdUtc &&
                saved->activitySequence == closed->activitySequence && savedSummaries.size() == 2 &&
                std::count_if(savedSummaries.cbegin(), savedSummaries.cend(),
                              [&pending](const auto& item) { return item.id == pending.id; }) ==
                    1 &&
                repository.pendingSummaries().isEmpty() && payloadReads == 0,
            "first save transfers metadata once without losing lifecycle state or reading pixels");
    const auto canceled = QUuid::createUuid().toString(QUuid::WithoutBraces);
    repository.reserveCreation(canceled);
    require(repository.summary(canceled)->pending, "new reservation is discoverable");
    repository.cancelCreation(canceled);
    require(!repository.summary(canceled) && repository.summariesIncludingPending().size() == 2,
            "canceled reservations leave no lifecycle metadata");
}

void hiddenStatePersistsWithoutClosingOrChangingPayloads() {
    QTemporaryDir directory;
    auto record =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({8, 8}, 3));
    {
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        require(repository.upsert(record).success, "seed hidden metadata fixture");
        const auto membership = repository.membershipRevision();
        const auto preview = repository.previewSourceRevision(record.id);
        const auto visibility = repository.visibilityRevision();
        int notifications = 0;
        repository.setChangedCallback([&notifications] { ++notifications; });
        require(
            !repository.setRecordsHidden({record.id, QStringLiteral("../invalid")}, true).success &&
                !repository.loadRecord(record.id)->hidden && notifications == 0,
            "invalid hide batches must leave all records unchanged");
        require(repository.setRecordsHidden({record.id, record.id}, true).success &&
                    repository.visibilityRevision() == visibility + 1 && notifications == 1 &&
                    repository.membershipRevision() == membership &&
                    repository.previewSourceRevision(record.id) == preview,
                "hiding changes visibility once without changing membership or image previews");
        require(repository.setRecordsHidden({record.id}, true).success && notifications == 1,
                "repeated hiding must not publish another change");
        repository.setChangedCallback({});
        record.opacityPercent = 77;
        require(repository.updateState(record).success &&
                    repository.upsertExisting(record).success &&
                    repository.loadRecord(record.id)->hidden &&
                    !repository.loadRecord(record.id)->ignored &&
                    !repository.loadRecord(record.id)->lastClosedUtc.isValid(),
                "late snapshots must retain hidden state separately from close history");
        repository.suspendWrites(true);
        const bool changedWhileSuspended = repository.setRecordsHidden({record.id}, false).success;
        repository.suspendWrites(false);
        require(!changedWhileSuspended && repository.loadRecord(record.id)->hidden &&
                    repository.flush().success,
                "migration rejection must preserve durable hidden state");
    }
    {
        storage::PinnedWindowRepository reloaded(directory.path(), false, 30000);
        const auto restored = reloaded.loadRecord(record.id);
        require(restored && restored->hidden && !restored->ignored &&
                    reloaded.summaries().front().hidden &&
                    !reloaded.setRecordsHidden({record.id}, false).success,
                "hidden records survive reload and read-only restoration rejection");
    }
    const QString index = QDir(directory.path()).filePath("pinned_windows_v2/index.json");
    auto manifest = QJsonDocument::fromJson(readBytes(index)).object();
    auto records = manifest.value(QStringLiteral("records")).toArray();
    auto legacy = records.at(0).toObject();
    legacy.remove(QStringLiteral("hidden"));
    records[0] = legacy;
    manifest.insert(QStringLiteral("records"), records);
    QFile file(index);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                file.write(QJsonDocument(manifest).toJson()) > 0,
            "write legacy hidden-state fixture");
    file.close();
    storage::PinnedWindowRepository legacyRepository(directory.path(), false, 30000);
    require(!legacyRepository.loadRecord(record.id)->hidden,
            "legacy records default to visible without a schema migration");
}

void membershipChangesRevealOnlyAffectedGroups() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const QString target = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString unrelated = QUuid::createUuid().toString(QUuid::WithoutBraces);
    require(repository
                .setGroups({{"default", "Default", true},
                            {target, "Target", false},
                            {unrelated, "Unrelated", false}},
                           "default")
                .success,
            "seed visibility groups");
    const auto make = [](const QString& group) {
        auto record = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                   patternedImage({4, 4}, 5));
        record.groupId = group;
        return record;
    };
    auto moving = make("default");
    auto sourcePeer = make("default");
    auto targetPeer = make(target);
    auto unrelatedPeer = make(unrelated);
    require(repository.upsert(moving).success && repository.upsert(sourcePeer).success &&
                repository.upsert(targetPeer).success && repository.upsert(unrelatedPeer).success &&
                repository.setRecordsHidden({sourcePeer.id, targetPeer.id, unrelatedPeer.id}, true)
                    .success,
            "seed hidden group members");
    require(repository.setRecordsGroup({moving.id}, "default").success &&
                repository.loadRecord(sourcePeer.id)->hidden,
            "same-group assignment must preserve hidden siblings");
    require(repository.setRecordsGroup({moving.id}, target).success &&
                !repository.loadRecord(sourcePeer.id)->hidden &&
                !repository.loadRecord(targetPeer.id)->hidden &&
                repository.loadRecord(unrelatedPeer.id)->hidden,
            "transfer reveals every source and destination sibling, preserving unrelated groups");
    require(repository.updateState(moving).success && repository.upsertExisting(moving).success &&
                repository.loadRecord(moving.id)->groupId == target,
            "late snapshots must not undo authoritative group assignment");
    require(repository.setRecordsHidden({targetPeer.id}, true).success &&
                repository.remove(moving.id).success &&
                !repository.loadRecord(targetPeer.id)->hidden,
            "permanent removal reveals surviving hidden group members");
    require(repository.setRecordsHidden({sourcePeer.id}, true).success &&
                createVisibilityImage(repository, make("default")).success &&
                !repository.loadRecord(sourcePeer.id)->hidden,
            "a successful new record reveals existing hidden members");
    auto pending = make("default");
    repository.reserveCreation(pending.id);
    require(repository.setRecordsHidden({sourcePeer.id, targetPeer.id}, true).success &&
                repository.setRecordsGroup({pending.id}, target).success &&
                repository.pendingSummaries().front().groupId == target &&
                !repository.loadRecord(sourcePeer.id)->hidden &&
                !repository.loadRecord(targetPeer.id)->hidden &&
                repository.setRecordsHidden({pending.id}, true).success &&
                createVisibilityImage(repository, pending, true).success &&
                repository.loadRecord(pending.id)->groupId == target &&
                repository.loadRecord(pending.id)->hidden,
            "pending transfers reveal both groups and preserve ownership through a stale save");
    require(repository.setRecordsHidden({targetPeer.id}, true).success &&
                repository.removeMany({pending.id}).success &&
                !repository.loadRecord(targetPeer.id)->hidden,
            "removing a formerly pending pin reveals its current group");
    const auto alreadyClosed = make(unrelated);
    const auto open = make(target);
    require(repository.upsert(open).success && repository.upsert(alreadyClosed).success &&
                repository.markClosedDeferred(alreadyClosed.id).success &&
                repository.setRecordsHidden({unrelatedPeer.id, targetPeer.id}, true).success &&
                repository.closeWindowsDeferred({alreadyClosed, open}).success &&
                repository.loadRecord(unrelatedPeer.id)->hidden &&
                !repository.loadRecord(targetPeer.id)->hidden,
            "a repeated close in another group does not reveal that group's hidden siblings");
    require(repository.flush().success, "commit membership visibility");
    storage::PinnedWindowRepository reloaded(directory.path(), false, 30000);
    require(!reloaded.loadRecord(sourcePeer.id)->hidden &&
                !reloaded.loadRecord(targetPeer.id)->hidden &&
                reloaded.loadRecord(unrelatedPeer.id)->hidden,
            "affected-group visibility must remain cleared after restart");
}

void pendingVisibilityDoesNotReplayAfterSourcePersistence() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    auto sibling =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({4, 4}, 7));
    auto pending =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({4, 4}, 9));
    require(repository.upsert(sibling).success &&
                repository.setRecordsHidden({sibling.id}, true).success,
            "seed a hidden peer before pending creation");
    repository.reserveCreation(pending.id);
    require(repository.markCreationPresented(pending.id).success &&
                !repository.loadRecord(sibling.id)->hidden,
            "successful first presentation reveals hidden siblings");
    require(repository.setRecordsHidden({sibling.id, pending.id}, true).success &&
                repository.markCreationPresented(pending.id).success &&
                repository.pendingSummaries().front().hidden &&
                createVisibilityImage(repository, pending, true).success &&
                repository.loadRecord(pending.id)->hidden &&
                repository.loadRecord(sibling.id)->hidden,
            "late source insertion preserves a newer Hide without replaying addition reveal");
    require(repository.markClosedDeferred(pending.id).success &&
                repository.loadRecord(pending.id)->ignored &&
                !repository.loadRecord(pending.id)->hidden &&
                !repository.loadRecord(sibling.id)->hidden,
            "ordinary Close of a hidden pin closes it before revealing surviving siblings");
    auto neverPresented = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                       patternedImage({4, 4}, 11));
    repository.reserveCreation(neverPresented.id);
    require(repository.setRecordsHidden({sibling.id, neverPresented.id}, true).success &&
                repository.markCreationPresented(neverPresented.id).success &&
                createVisibilityImage(repository, neverPresented, true).success &&
                repository.loadRecord(sibling.id)->hidden &&
                repository.loadRecord(neverPresented.id)->hidden,
            "Hide before first frame remains hidden after its source arrives");
    auto pendingPeer = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                    patternedImage({4, 4}, 13));
    repository.reserveCreation(pendingPeer.id);
    require(repository.setRecordsHidden({pendingPeer.id}, true).success &&
                repository.remove(neverPresented.id).success &&
                !repository.pendingSummaries().front().hidden,
            "membership reveal clears pending hidden peers before they have persisted sources");
    require(repository.markClosedDeferred(pendingPeer.id).success &&
                repository.setRecordsHidden({sibling.id}, true).success &&
                repository.markClosedDeferred(pendingPeer.id).success &&
                repository.loadRecord(sibling.id)->hidden,
            "repeated Close is not a second membership removal");
    require(repository.clearClosed().success && repository.pendingSummaries().isEmpty() &&
                !repository.loadRecord(sibling.id)->hidden,
            "clearing closed pending reservations reveals remaining siblings");
    const QString destroyedPending = QUuid::createUuid().toString(QUuid::WithoutBraces);
    repository.reserveCreation(destroyedPending);
    require(repository.setRecordsHidden({sibling.id}, true).success &&
                repository.remove(destroyedPending).success &&
                !repository.loadRecord(sibling.id)->hidden &&
                repository.pendingSummaries().isEmpty(),
            "removing a pending pin reveals siblings without waiting for image persistence");
}

void closeWindowsPublishesFinalStateAndOrderOnce() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto makePin = [](int seed) {
        return recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                            patternedImage({4, 4}, seed));
    };
    auto first = makePin(31);
    auto second = makePin(32);
    const auto pending = makePin(33);
    const auto sibling = makePin(34);
    require(createVisibilityImage(repository, first).success &&
                createVisibilityImage(repository, second).success &&
                createVisibilityImage(repository, sibling).success && repository.flush().success,
            "seed committed pins for a batched close");
    repository.reserveCreation(pending.id);
    require(repository.setRecordsHidden({sibling.id}, true).success, "hide the surviving sibling");
    first.canvasSession = QByteArrayLiteral("final drawing");
    first.nativeGeometry.translate(17, 23);
    second.recognitionResults = QByteArrayLiteral("final recognition");
    second.textAnnotations = QByteArrayLiteral("final annotations");
    const auto revision = repository.revision();
    const auto membership = repository.membershipRevision();
    require(repository.closeWindowsDeferred({second, pending, first}).success &&
                repository.revision() == revision + 1 &&
                repository.membershipRevision() == membership + 1 &&
                !repository.summary(sibling.id)->hidden && repository.summary(pending.id)->ignored,
            "one publication closes both committed and pending pins and reveals siblings");
    require(createVisibilityImage(repository, pending, true).success && repository.flush().success,
            "a pending pin can finish its initial save after the batch");
    const auto a = repository.loadRecord(first.id);
    const auto b = repository.loadRecord(second.id);
    const auto late = repository.loadRecord(pending.id);
    require(a && b && late && a->ignored && b->ignored && late->ignored &&
                a->activitySequence > late->activitySequence &&
                late->activitySequence > b->activitySequence &&
                a->canvasSession == first.canvasSession &&
                a->nativeGeometry == first.nativeGeometry &&
                b->recognitionResults == second.recognitionResults &&
                b->textAnnotations == second.textAnnotations,
            "final metadata, payloads and close order survive a late source commit");
    require(repository.markRestored(first.id).success && repository.markRestored(second.id).success,
            "restore the batch for a failed state update");
    first.initialWindowSize = {};
    second.opacityPercent = 73;
    require(!repository.closeWindowsDeferred({first, second}).success &&
                repository.summary(first.id)->ignored && repository.summary(second.id)->ignored &&
                repository.loadRecord(first.id)->initialWindowSize == a->initialWindowSize &&
                repository.loadRecord(second.id)->opacityPercent == 73,
            "invalid state preserves the last valid snapshot without losing another close");
}

void closeHiddenRecordsTogether() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    const auto group = repository.activeGroupId();
    auto saved =
        recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces), patternedImage({4, 4}, 9));
    auto pending = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                patternedImage({4, 4}, 11));
    require(createVisibilityImage(repository, saved).success, "create a saved peer");
    repository.reserveCreation(pending.id);
    const QStringList ids{saved.id, pending.id};
    require(repository.setRecordsHidden(ids, true).success, "hide both close targets");
    const auto targets = repository.unpresentedGroupPins(group, {});
    require(targets.size() == 2 &&
                targets.value(saved.id) == storage::UnpresentedPinState::Hidden &&
                targets.value(pending.id) == storage::UnpresentedPinState::Hidden,
            "hidden targets include pending first saves");
    require(repository.setRecordsHidden({pending.id}, false).success &&
                !repository.closeUnpresentedDeferred(group, targets).success &&
                repository.summary(saved.id)->hidden && !repository.summary(saved.id)->ignored &&
                !repository.summary(pending.id)->ignored,
            "showing one target cancels the whole hidden close");
    require(repository.setRecordsHidden({pending.id}, true).success &&
                repository.closeUnpresentedDeferred(group, targets).success &&
                createVisibilityImage(repository, pending, true).success &&
                repository.summary(saved.id)->ignored && repository.summary(pending.id)->ignored &&
                repository.unpresentedGroupPins(group, {}).isEmpty(),
            "closing a hidden reservation survives its first source save");
    require(repository.beginRestore(saved.id).success, "begin restoring a closed history record");
    const auto restoring = repository.unpresentedGroupPins(group, {});
    require(restoring.size() == 1 &&
                restoring.value(saved.id) == storage::UnpresentedPinState::AwaitingPresentation &&
                repository.unpresentedGroupPins(group, {saved.id}).isEmpty(),
            "count an explicit restore once, including when its widget has been presented");
    repository.cancelRestore(saved.id);
    require(!repository.closeUnpresentedDeferred(group, restoring).success,
            "a canceled history restore invalidates the recorded close target");
}

void explicitHistoryActionsRevealHiddenSiblings() {
    for (int operation = 0; operation < 3; ++operation) {
        QTemporaryDir directory;
        storage::PinnedWindowRepository repository(directory.path(), true, 30000);
        auto peer = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                 patternedImage({4, 4}, 15));
        auto closed = recordWithId(QUuid::createUuid().toString(QUuid::WithoutBraces),
                                   patternedImage({4, 4}, 17));
        require(repository.upsert(peer).success && repository.upsert(closed).success &&
                    repository.markClosedDeferred(closed.id).success &&
                    repository.setRecordsHidden({peer.id}, true).success,
                "seed hidden peer and closed history");
        if (operation == 0) {
            require(repository.markRestored(closed.id).success,
                    "closed-to-active restoration succeeds");
        } else if (operation == 1) {
            require(repository.clearClosed().success, "clear closed visibility fixture");
        } else {
            auto policy = repository.policy();
            policy.enabled = false;
            require(repository.setPolicy(policy, false).success &&
                        repository.markClosedDeferred(closed.id).success &&
                        !repository.loadRecord(closed.id),
                    "disabled-history Close removes the record");
        }
        require(!repository.loadRecord(peer.id)->hidden && !repository.loadRecord(peer.id)->ignored,
                "Close, Restore and Clear reveal active peers without closing them");
    }
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication application(argc, argv);
    if (application.arguments().contains(QStringLiteral("--transparent-layer-only"))) {
        transparentLayerModesRoundTrip();
        return 0;
    }
    thumbnailSourcesAreBounded();
    if (application.arguments().contains(QStringLiteral("--thumbnail-only")))
        return EXIT_SUCCESS;
    if (application.arguments().contains(QStringLiteral("--editable-pin-only"))) {
        editablePinCroppedImageRoundTrip();
        legacyPinsSurviveFailedMaskReads();
        legacyPinStylesMigrateOnce();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--text-annotations-only"))) {
        textAnnotationsSurviveLazyUpdatesAndClear();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--image-path-only"))) {
        imagePathsResolveOnlyPersistedImages();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--source-limit-only"))) {
        persistedSourceLoadsShareTheDecodedRasterLimit();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--source-only"))) {
        mislabeledImageFilesSurviveRestart();
        sourceOnlyAdmissionAndCancellationExcludeDocumentPayloads();
        persistedSourceLoadsShareTheDecodedRasterLimit();
        previewsReadOnlySourcePayloadAndKeepStableRevision();
        legacyAnimatedFileSourcesAndPlaybackDefaultsRecover();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--animation-only"))) {
        styledAnimationsMigrateEveryFrame();
        animatedSourcesRoundTripWithoutRewritingFrames();
        animationAdmissionIncludesPreparedDisplayStorage();
        legacyAnimatedFileSourcesAndPlaybackDefaultsRecover();
        animationSourceIdentityIncludesEncodedBytes();
        animationStateUpdatesDoNotInspectOrRetainImmutableSources();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--memory-activity-only"))) {
        committedPayloadsAreServedFromDisk();
        unwrittenPreparedPinsReleaseDecodedPixels();
        unwrittenFilePinsPreserveOriginalBytes();
        failedWritesBoundThePendingPayloadBacklog();
        require(snow_shot::runtime::RuntimeActivityTracker::shared().snapshot().activeCount == 0,
                "idle pinned repositories must not retain runtime activity");
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--visibility-only"))) {
        lifecycleSummariesCoverPendingAndPersistedPinsWithoutPayloadReads();
        hiddenStatePersistsWithoutClosingOrChangingPayloads();
        membershipChangesRevealOnlyAffectedGroups();
        pendingVisibilityDoesNotReplayAfterSourcePersistence();
        closeWindowsPublishesFinalStateAndOrderOnce();
        closeHiddenRecordsTogether();
        explicitHistoryActionsRevealHiddenSiblings();
        deferredPolicyEnforcementRunsOnlyWhenRequested();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--text-type-only"))) {
        recognitionVisibilityRoundTripsAndDefaultsToHidden();
        textTypeRoundTripsAndMigratesLegacyVisibility();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--batch-group-only"))) {
        batchGroupAssignmentPreflightsAndNotifiesOnce();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--color-swatch-only"))) {
        pinnedColorSwatchMetadataRoundTrips();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--text-style-only"))) {
        pinnedTextStyleMetadataRoundTrips();
        markdownFormatMetadataRoundTrips();
        return 0;
    }
    editablePinCroppedImageRoundTrip();
    legacyPinsSurviveFailedMaskReads();
    legacyPinStylesMigrateOnce();
    styledAnimationsMigrateEveryFrame();
    imagePathsResolveOnlyPersistedImages();
    pinnedTextStyleMetadataRoundTrips();
    mislabeledImageFilesSurviveRestart();
    markdownFormatMetadataRoundTrips();
    payloadReadsKeepTheirRevisionWithoutBlockingMetadata();
    recordDeletionDoesNotInvalidateAdmittedPayloadRead();
    retentionWorkDoesNotBlockLifecycleUpdates();
    disabledRetentionDoesNotWaitForActiveWriter();
    storageExchangeDrainsReadersAndRejectsStaleAdmissions();
    managementLifecycleAndRetention();
    managementHasNoTotalRecordCap();
    previewsReadOnlySourcePayloadAndKeepStableRevision();
    bulkRemovalIsAtomicAndNotifiesOnce();
    batchGroupAssignmentPreflightsAndNotifiesOnce();
    lifecycleSummariesCoverPendingAndPersistedPinsWithoutPayloadReads();
    hiddenStatePersistsWithoutClosingOrChangingPayloads();
    membershipChangesRevealOnlyAffectedGroups();
    pendingVisibilityDoesNotReplayAfterSourcePersistence();
    closeWindowsPublishesFinalStateAndOrderOnce();
    explicitHistoryActionsRevealHiddenSiblings();
    canceledCreationReleasesLifecycleState();
    managementDiskQuotaAndRestorationProtection();
    membershipAndPreviewRevisionsTrackOnlyTheirSources();
    deferredPolicyEnforcementRunsOnlyWhenRequested();
    managementPolicySizeCacheTracksPayloadCommits();
    managementLegacyMetadataDefaults();
    managementExpiresBeforeApplyingQuotas();
    managementCreationOrderSurvivesOutOfOrderEncoding();
    precisePlacementAndPreviousVersionIsolation();
    stateUpdatesBeforeFirstFlushPreserveRestorableSources();
    animatedSourcesRoundTripWithoutRewritingFrames();
    animationAdmissionIncludesPreparedDisplayStorage();
    legacyAnimatedFileSourcesAndPlaybackDefaultsRecover();
    animationSourceIdentityIncludesEncodedBytes();
    animationStateUpdatesDoNotInspectOrRetainImmutableSources();
    committedPayloadsAreServedFromDisk();
    unwrittenPreparedPinsReleaseDecodedPixels();
    unwrittenFilePinsPreserveOriginalBytes();
    indexFailureWarnsOnceUntilSaved();
    failedWritesBoundThePendingPayloadBacklog();
    manifestFailuresReleaseWrittenPayloadsAndRetryMetadata();
    partialPayloadFailuresDemoteOnlyCompleteRevisions();
    failedManifestSourceReplacementsKeepCurrentPayloadDescriptors();
    continuousChangesDoNotPostponePayloadWrites();
    residentPayloadPressureBypassesLongDebounce();
    missingOptionalPayloadDoesNotHideRestorableImage();
    preparedSourceIsWrittenOnceAndStateUpdatesPreserveIt();
    allocationAdmissionPrecedesSourceDecode();
    sourceOnlyAdmissionAndCancellationExcludeDocumentPayloads();
    persistedSourceLoadsShareTheDecodedRasterLimit();
    metadataOnlyUpdatesDoNotRewriteCommittedPayloads();
    textAnnotationsSurviveLazyUpdatesAndClear();
    changedPayloadsRecommitAndStayLazy();
    removedRecordsPruneTheirPayloads();
    specifiedGroupRemovalIsAtomicAndPersistent();
    recognitionVisibilityRoundTripsAndDefaultsToHidden();
    textTypeRoundTripsAndMigratesLegacyVisibility();
    clickThroughStateRoundTripsAndRecoversLegacyOrConflictingMetadata();
    alwaysOnTopStateRoundTripsAndDefaultsToEnabledForLegacyRecords();
    pinSourceIdentitySurvivesRestart();
    borderAndShadowStatesRoundTripWithLegacyDefaults();
    transparentLayerModesRoundTrip();
    malformedCustomBorderRejectsRecord();
    thumbnailStateSurvivesRestartAndExit();
    hideToTopRoundTripsAndRecoversLegacyMetadata();
    return 0;
}
