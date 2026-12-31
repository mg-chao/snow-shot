#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/image/screenshotselectioneffect.h"

#include "snow_shot/storage/persistedselectioncodec.h"
#include "snow_shot/storage/storagelogging.h"
#include "snowimageqtcodec.h"

#include <shared_mutex>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>
#include <variant>

namespace snow_shot::storage {
namespace {
constexpr qint64 kMiB = 1024 * 1024;
constexpr qint64 kMaximumCanvasBytes = 16 * kMiB;
constexpr qint64 kMaximumPixelsPerImage = 64'000'000;
constexpr qint64 kMaximumPixelsPerRecord = 128'000'000;
constexpr int kMaximumDisplays = 32;
// Older writers must not silently discard favorites or prune their files.
constexpr int kIndexVersion = 5;
// Bounds arithmetic on persisted sizes without consulting payload files.
constexpr qint64 kMaximumStoredBytes = 1LL << 40;
constexpr auto kWorkerIdleTimeout = std::chrono::seconds(5);

struct StoredRecord {
    CaptureHistoryRecord record;
    QString canvasFileName = QStringLiteral("canvas_history.json");
    QVector<QString> displayFileNames;
    std::optional<QString> resultFileName;
};

struct Snapshot {
    QVector<StoredRecord> records;
    QMap<QString, qint64> pendingDeletions;
};

using EncodedFile = std::variant<QByteArray, PreparedPngPayload>;

struct EncodedDraft {
    StoredRecord stored;
    QMap<QString, EncodedFile> files;
};

template <typename Result> std::shared_future<Result> readyFuture(Result result) {
    std::promise<Result> promise;
    promise.set_value(std::move(result));
    return promise.get_future().share();
}

bool validUuid(const QString& id) {
    const QUuid uuid(id);
    return !uuid.isNull() && uuid.toString(QUuid::WithoutBraces) == id;
}

bool integer(const QJsonValue& value, qint64 minimum, qint64 maximum, qint64* result) {
    if (!value.isDouble() || !std::isfinite(value.toDouble()) ||
        std::floor(value.toDouble()) != value.toDouble() ||
        value.toDouble() < static_cast<double>(minimum) ||
        value.toDouble() > static_cast<double>(maximum)) {
        return false;
    }
    *result = value.toInteger();
    return true;
}

bool validCanvas(const QByteArray& bytes) {
    if (bytes.isEmpty() || bytes.size() > kMaximumCanvasBytes) {
        return false;
    }
    const QJsonDocument document = QJsonDocument::fromJson(bytes);
    return document.isObject() || document.isArray();
}

QString sourceText(CaptureHistorySource source) {
    switch (source) {
    case CaptureHistorySource::CopiedToClipboard:
        return QStringLiteral("copied_to_clipboard");
    case CaptureHistorySource::SavedToFile:
        return QStringLiteral("saved_to_file");
    case CaptureHistorySource::PinnedToScreen:
        return QStringLiteral("pinned_to_screen");
    case CaptureHistorySource::CurrentMonitor:
        return QStringLiteral("current_monitor");
    case CaptureHistorySource::FocusedWindow:
        return QStringLiteral("focused_window");
    case CaptureHistorySource::RepeatLastCapture:
        return QStringLiteral("repeat_last_capture");
    case CaptureHistorySource::OpenedInImageEditing:
        return QStringLiteral("opened_in_image_editing");
    case CaptureHistorySource::OpenedInAnotherApp:
        return QStringLiteral("opened_in_another_app");
    }
    return {};
}

QJsonObject imageJson(const QSize& size, qint64 bytes, const QString& file) {
    return {{QStringLiteral("width"), size.width()},
            {QStringLiteral("height"), size.height()},
            {QStringLiteral("encoded_bytes"), bytes},
            {QStringLiteral("image_file"), file}};
}

QJsonObject recordJson(const StoredRecord& stored) {
    const auto& record = stored.record;
    QJsonArray displays;
    for (qsizetype i = 0; i < record.displays.size(); ++i) {
        const auto& display = record.displays[i];
        QJsonObject object =
            imageJson(display.imageSize, display.encodedBytes, stored.displayFileNames[i]);
        object.insert(QStringLiteral("stable_id"), display.stableId);
        object.insert(QStringLiteral("display_name"), display.name);
        if (display.sourceCanvasOrigin.has_value()) {
            object.insert(QStringLiteral("source_canvas_origin"),
                          QJsonObject{{QStringLiteral("x"), display.sourceCanvasOrigin->x()},
                                      {QStringLiteral("y"), display.sourceCanvasOrigin->y()}});
        }
        if (display.sourceCanvasRect.has_value()) {
            const QRect rect = *display.sourceCanvasRect;
            object.insert(QStringLiteral("source_canvas_rect"),
                          QJsonObject{{QStringLiteral("x"), rect.x()},
                                      {QStringLiteral("y"), rect.y()},
                                      {QStringLiteral("width"), rect.width()},
                                      {QStringLiteral("height"), rect.height()}});
            object.insert(QStringLiteral("backing_scale"), display.backingScale);
            object.insert(QStringLiteral("native_display_id"),
                          static_cast<qint64>(display.nativeDisplayId));
            object.insert(QStringLiteral("canvas_space"), display.canvasUsesPoints
                                                              ? QStringLiteral("points")
                                                              : QStringLiteral("pixels"));
        }
        if (display.cursor) {
            const auto& cursor = *display.cursor;
            auto patch = imageJson(cursor.pixelRect.size(), cursor.encodedBytes,
                                   QStringLiteral("cursor_%1.png").arg(i));
            patch.insert(QStringLiteral("x"), cursor.pixelRect.x());
            patch.insert(QStringLiteral("y"), cursor.pixelRect.y());
            object.insert(QStringLiteral("cursor_patch"), patch);
        }
        displays.append(object);
    }
    QJsonObject object{
        {QStringLiteral("id"), record.id},
        {QStringLiteral("created_utc"), record.createdUtc.toString(Qt::ISODateWithMs)},
        {QStringLiteral("favorite"), record.favorite},
        {QStringLiteral("source"), sourceText(record.source)},
        {QStringLiteral("canvas_bounds"),
         QJsonObject{{QStringLiteral("x"), record.canvasBounds.x()},
                     {QStringLiteral("y"), record.canvasBounds.y()},
                     {QStringLiteral("width"), record.canvasBounds.width()},
                     {QStringLiteral("height"), record.canvasBounds.height()}}},
        {QStringLiteral("selection"), persistedSelectionToJson(record.selection)},
        {QStringLiteral("total_record_size"), record.totalBytes}};
    if (record.contentKind != CaptureHistoryContentKind::ResultOnly) {
        object.insert(QStringLiteral("canvas_history_file"), stored.canvasFileName);
        object.insert(QStringLiteral("canvas_byte_size"), record.canvasBytes);
        object.insert(QStringLiteral("displays"), displays);
        object.insert(QStringLiteral("cursor_visible"), record.cursorVisible);
        object.insert(QStringLiteral("cursor_available"), record.cursorAvailable);
    }
    if (record.result.has_value()) {
        auto image = imageJson(record.result->imageSize, record.result->encodedBytes,
                               *stored.resultFileName);
        const auto& layout = record.result->layout;
        image.insert(QStringLiteral("render_scale"), layout.renderScale);
        image.insert(QStringLiteral("layout_compaction_enabled"), layout.compaction.enabled);
        image.insert(QStringLiteral("layout_compaction_spacing"), layout.compaction.spacing);
        object.insert(QStringLiteral("result"), image);
    }
    if (record.contentKind == CaptureHistoryContentKind::ResultOnly) {
        object.insert(QStringLiteral("content_kind"), QStringLiteral("result_only"));
    } else if (record.contentKind == CaptureHistoryContentKind::Image) {
        object.insert(QStringLiteral("content_kind"), QStringLiteral("image"));
    }
    if (record.scrolling.has_value()) {
        object.insert(QStringLiteral("scrolling"), *record.scrolling);
    }
    if (record.desktopGeometry) {
        const auto& desktop = *record.desktopGeometry;
        object.insert(QStringLiteral("desktop_geometry"),
                      QJsonObject{{QStringLiteral("x"), desktop.canvasOrigin.x()},
                                  {QStringLiteral("y"), desktop.canvasOrigin.y()},
                                  {QStringLiteral("space"), desktop.canvasUsesPoints
                                                                ? QStringLiteral("points")
                                                                : QStringLiteral("pixels")}});
    }
    return object;
}

bool parseImage(const QJsonObject& object, const QString& file, QSize* size, qint64* bytes,
                qint64* pixels) {
    qint64 width = 0;
    qint64 height = 0;
    if (object.value(QStringLiteral("image_file")).toString() != file ||
        !integer(object.value(QStringLiteral("width")), 1, kMaximumPixelsPerImage, &width) ||
        !integer(object.value(QStringLiteral("height")), 1, kMaximumPixelsPerImage, &height) ||
        !integer(object.value(QStringLiteral("encoded_bytes")), 1, kMaximumStoredBytes, bytes) ||
        !CaptureHistoryRepository::supportsImageSize(
            QSize(static_cast<int>(width), static_cast<int>(height))) ||
        *pixels > kMaximumPixelsPerRecord - width * height) {
        return false;
    }
    *pixels += width * height;
    *size = QSize(static_cast<int>(width), static_cast<int>(height));
    return true;
}

bool parseRecord(const QJsonObject& object, StoredRecord* stored) {
    auto& record = stored->record;
    for (const auto* key : {"cursor_visible", "cursor_available", "favorite"}) {
        const auto value = object.value(QLatin1String(key));
        if (!value.isUndefined() && !value.isBool())
            return false;
    }
    record.cursorVisible = object.value(QStringLiteral("cursor_visible")).toBool();
    record.cursorAvailable = object.value(QStringLiteral("cursor_available")).toBool();
    record.favorite = object.value(QStringLiteral("favorite")).toBool();
    const QJsonValue contentKind = object.value(QStringLiteral("content_kind"));
    if (!contentKind.isUndefined()) {
        if (contentKind.toString() == QStringLiteral("result_only"))
            record.contentKind = CaptureHistoryContentKind::ResultOnly;
        else if (contentKind.toString() == QStringLiteral("image"))
            record.contentKind = CaptureHistoryContentKind::Image;
        else
            return false;
    }
    const QJsonValue scrolling = object.value(QStringLiteral("scrolling"));
    if (!scrolling.isUndefined()) {
        if (!scrolling.isBool())
            return false;
        record.scrolling = scrolling.toBool();
    }
    record.id = object.value(QStringLiteral("id")).toString();
    const QJsonValue desktop = object.value(QStringLiteral("desktop_geometry"));
    if (!desktop.isUndefined()) {
        const auto geometry = desktop.toObject();
        qint64 x = 0, y = 0;
        const QString space = geometry.value(QStringLiteral("space")).toString();
        if (!desktop.isObject() ||
            (space != QStringLiteral("points") && space != QStringLiteral("pixels")) ||
            !integer(geometry.value(QStringLiteral("x")), std::numeric_limits<int>::min(),
                     std::numeric_limits<int>::max(), &x) ||
            !integer(geometry.value(QStringLiteral("y")), std::numeric_limits<int>::min(),
                     std::numeric_limits<int>::max(), &y)) {
            return false;
        }
        record.desktopGeometry = CaptureHistoryDesktopGeometry{
            QPoint(static_cast<int>(x), static_cast<int>(y)), space == QStringLiteral("points")};
    }
    const QString date = object.value(QStringLiteral("created_utc")).toString();
    record.createdUtc = QDateTime::fromString(date, Qt::ISODateWithMs);
    if (!validUuid(record.id) || !date.endsWith(u'Z') || !record.createdUtc.isValid() ||
        (record.contentKind != CaptureHistoryContentKind::ResultOnly &&
         (object.value(QStringLiteral("canvas_history_file")).toString() !=
              stored->canvasFileName ||
          !integer(object.value(QStringLiteral("canvas_byte_size")), 1, kMaximumCanvasBytes,
                   &record.canvasBytes))) ||
        !integer(object.value(QStringLiteral("total_record_size")), 1, kMaximumStoredBytes,
                 &record.totalBytes)) {
        return false;
    }
    bool sourceFound = false;
    for (const auto source :
         {CaptureHistorySource::CopiedToClipboard, CaptureHistorySource::SavedToFile,
          CaptureHistorySource::PinnedToScreen, CaptureHistorySource::CurrentMonitor,
          CaptureHistorySource::FocusedWindow, CaptureHistorySource::RepeatLastCapture,
          CaptureHistorySource::OpenedInImageEditing, CaptureHistorySource::OpenedInAnotherApp}) {
        if (object.value(QStringLiteral("source")).toString() == sourceText(source)) {
            record.source = source;
            sourceFound = true;
        }
    }
    const QJsonObject bounds = object.value(QStringLiteral("canvas_bounds")).toObject();
    qint64 x = 0, y = 0, width = 0, height = 0;
    const auto selection = normalizePersistedSelection(object.value(QStringLiteral("selection")));
    if (!sourceFound || !selection.valid ||
        !integer(bounds.value(QStringLiteral("x")), std::numeric_limits<int>::min(),
                 std::numeric_limits<int>::max(), &x) ||
        !integer(bounds.value(QStringLiteral("y")), std::numeric_limits<int>::min(),
                 std::numeric_limits<int>::max(), &y) ||
        !integer(bounds.value(QStringLiteral("width")), 1, std::numeric_limits<int>::max(),
                 &width) ||
        !integer(bounds.value(QStringLiteral("height")), 1, std::numeric_limits<int>::max(),
                 &height) ||
        x + width - 1 > std::numeric_limits<int>::max() ||
        y + height - 1 > std::numeric_limits<int>::max()) {
        return false;
    }
    record.canvasBounds = QRect(static_cast<int>(x), static_cast<int>(y), static_cast<int>(width),
                                static_cast<int>(height));
    record.selection = selection.value;
    qint64 pixels = 0;
    qint64 bytes = record.canvasBytes;
    const QJsonValue result = object.value(QStringLiteral("result"));
    const auto resultObject = result.toObject();
    const auto scale = resultObject.value(QStringLiteral("render_scale"));
    if (!result.isUndefined()) {
        CaptureHistoryResultRecord image;
        stored->resultFileName = QStringLiteral("capture_result.png");
        if (!result.isObject() || !parseImage(resultObject, *stored->resultFileName,
                                              &image.imageSize, &image.encodedBytes, &pixels)) {
            return false;
        }
        if (!scale.isUndefined()) {
            image.layout.renderScale = scale.toDouble();
            if (!qIsFinite(image.layout.renderScale) || image.layout.renderScale < 1.0)
                return false;
        }
        const auto enabled = resultObject.value(QStringLiteral("layout_compaction_enabled"));
        const auto spacing = resultObject.value(QStringLiteral("layout_compaction_spacing"));
        if (enabled.isUndefined() && spacing.isUndefined()) {
            // Older results stored only the capture session's layout preference.
            image.layout.compaction = record.selection.layoutCompaction;
        } else {
            qint64 gap = 0;
            if (!enabled.isBool() ||
                !integer(spacing, 0, ScreenshotLayoutCompaction::maximumSpacing, &gap))
                return false;
            image.layout.compaction = {enabled.toBool(), static_cast<int>(gap)};
        }
        record.result = image;
        bytes += image.encodedBytes;
    }
    if (record.contentKind == CaptureHistoryContentKind::ResultOnly)
        return record.result && record.desktopGeometry && record.totalBytes == bytes &&
               !object.contains(QStringLiteral("canvas_history_file")) &&
               !object.contains(QStringLiteral("canvas_byte_size")) &&
               !object.contains(QStringLiteral("displays"));
    const QJsonArray displays = object.value(QStringLiteral("displays")).toArray();
    if (displays.isEmpty() || displays.size() > kMaximumDisplays) {
        return false;
    }
    for (qsizetype i = 0; i < displays.size(); ++i) {
        const QJsonObject display = displays[i].toObject();
        const QString file = QStringLiteral("display_%1.png").arg(i);
        CaptureHistoryDisplayRecord image;
        if (!display.value(QStringLiteral("stable_id")).isString() ||
            !display.value(QStringLiteral("display_name")).isString() ||
            !parseImage(display, file, &image.imageSize, &image.encodedBytes, &pixels)) {
            return false;
        }
        image.stableId = display.value(QStringLiteral("stable_id")).toString();
        image.name = display.value(QStringLiteral("display_name")).toString();
        const QJsonValue origin = display.value(QStringLiteral("source_canvas_origin"));
        if (!origin.isUndefined()) {
            qint64 originX = 0, originY = 0;
            if (!origin.isObject() ||
                !integer(origin.toObject().value(QStringLiteral("x")),
                         std::numeric_limits<int>::min(),
                         std::numeric_limits<int>::max() - image.imageSize.width() + 1, &originX) ||
                !integer(
                    origin.toObject().value(QStringLiteral("y")), std::numeric_limits<int>::min(),
                    std::numeric_limits<int>::max() - image.imageSize.height() + 1, &originY)) {
                return false;
            }
            image.sourceCanvasOrigin = QPoint(static_cast<int>(originX), static_cast<int>(originY));
        }
        const QJsonValue sourceRect = display.value(QStringLiteral("source_canvas_rect"));
        if (!sourceRect.isUndefined()) {
            const QJsonObject rect = sourceRect.toObject();
            qint64 rx = 0, ry = 0, rw = 0, rh = 0;
            const QString space = display.value(QStringLiteral("canvas_space")).toString();
            if (!sourceRect.isObject() ||
                (space != QStringLiteral("points") && space != QStringLiteral("pixels")) ||
                !integer(rect.value(QStringLiteral("width")), 1, std::numeric_limits<int>::max(),
                         &rw) ||
                !integer(rect.value(QStringLiteral("height")), 1, std::numeric_limits<int>::max(),
                         &rh) ||
                !integer(rect.value(QStringLiteral("x")), std::numeric_limits<int>::min(),
                         std::numeric_limits<int>::max() - rw, &rx) ||
                !integer(rect.value(QStringLiteral("y")), std::numeric_limits<int>::min(),
                         std::numeric_limits<int>::max() - rh, &ry))
                return false;
            image.sourceCanvasRect = QRect(static_cast<int>(rx), static_cast<int>(ry),
                                           static_cast<int>(rw), static_cast<int>(rh));
            image.canvasUsesPoints = space == QStringLiteral("points");
            qint64 nativeId = 0;
            if (display.contains(QStringLiteral("native_display_id")) &&
                !integer(display.value(QStringLiteral("native_display_id")), 0,
                         std::numeric_limits<quint32>::max(), &nativeId))
                return false;
            image.nativeDisplayId = static_cast<quint32>(nativeId);
            image.backingScale = display.value(QStringLiteral("backing_scale"))
                                     .toDouble(std::max(image.imageSize.width() / double(rw),
                                                        image.imageSize.height() / double(rh)));
            if (!std::isfinite(image.backingScale) || image.backingScale <= 0)
                return false;
            // Older sessions kept the source displays but omitted the render
            // scale. Match the highest backing scale used by the selection.
            if (record.result && scale.isUndefined() && image.canvasUsesPoints &&
                image.sourceCanvasRect->intersects(record.selection.rectangle))
                record.result->layout.renderScale =
                    std::max(record.result->layout.renderScale, image.backingScale);
        }
        const auto cursor = display.value(QStringLiteral("cursor_patch"));
        if (!cursor.isUndefined()) {
            QSize patchSize;
            qint64 patchBytes = 0, patchX = 0, patchY = 0;
            const auto patch = cursor.toObject();
            if (!cursor.isObject() ||
                !parseImage(patch, QStringLiteral("cursor_%1.png").arg(i), &patchSize, &patchBytes,
                            &pixels) ||
                !integer(patch.value(QStringLiteral("x")), 0, image.imageSize.width(), &patchX) ||
                !integer(patch.value(QStringLiteral("y")), 0, image.imageSize.height(), &patchY) ||
                patchX + patchSize.width() > image.imageSize.width() ||
                patchY + patchSize.height() > image.imageSize.height())
                return false;
            image.cursor =
                CaptureHistoryCursorRecord{QRect(static_cast<int>(patchX), static_cast<int>(patchY),
                                                 patchSize.width(), patchSize.height()),
                                           patchBytes};
            bytes += patchBytes;
        }
        record.displays.append(image);
        stored->displayFileNames.append(file);
        bytes += image.encodedBytes;
    }
    record.cursorAvailable =
        record.cursorAvailable &&
        std::any_of(record.displays.cbegin(), record.displays.cend(),
                    [](const auto& display) { return display.cursor.has_value(); });
    return record.totalBytes == bytes &&
           (record.contentKind != CaptureHistoryContentKind::Image ||
            (record.displays.size() == 1 && record.result.has_value()));
}

QByteArray indexBytes(const Snapshot& snapshot) {
    QJsonArray records;
    for (const auto& record : snapshot.records) {
        records.append(recordJson(record));
    }
    QJsonArray pending;
    for (auto it = snapshot.pendingDeletions.cbegin(); it != snapshot.pendingDeletions.cend();
         ++it) {
        pending.append(
            QJsonObject{{QStringLiteral("id"), it.key()}, {QStringLiteral("bytes"), it.value()}});
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("format_version"), kIndexVersion},
                                     {QStringLiteral("records"), records},
                                     {QStringLiteral("pending_deletions"), pending}})
        .toJson(QJsonDocument::Compact);
}

StorageResult writeFile(const QString& path, const EncodedFile& contents) {
    QSaveFile file(path);
    const auto write = [&] {
        if (const auto* png = std::get_if<PreparedPngPayload>(&contents))
            return png->writeTo(file);
        const auto& bytes = std::get<QByteArray>(contents);
        return file.write(bytes) == bytes.size();
    };
    if (!file.open(QIODevice::WriteOnly) || !write() || !file.commit()) {
        return StorageResult::failure(
            QCoreApplication::translate("CaptureHistoryRepository",
                                        "Unable to write screenshot history file %1: %2")
                .arg(QFileInfo(path).fileName(), file.errorString()));
    }
    return StorageResult::ok();
}

// Called only at an actual I/O boundary, never to resolve metadata or URLs.
bool containedPath(const QString& root, const QString& path) {
    const QString canonicalRoot = QFileInfo(root).canonicalFilePath();
    const QFileInfo info(path);
    if (canonicalRoot.isEmpty() || info.isSymLink()) {
        return false;
    }
    const QString canonical = info.exists() ? info.canonicalFilePath()
                                            : QFileInfo(info.absolutePath()).canonicalFilePath();
#ifdef Q_OS_WIN
    constexpr auto sensitivity = Qt::CaseInsensitive;
#else
    constexpr auto sensitivity = Qt::CaseSensitive;
#endif
    return canonical.compare(canonicalRoot, sensitivity) == 0 ||
           canonical.startsWith(canonicalRoot + u'/', sensitivity);
}

QImage decodeImage(const QString& path) {
#if defined(Q_OS_WIN) || defined(_WIN32)
    return snow_shot::image_codec::decodeFileBgra(path, snow::image::Format::png);
#else
    return snow_shot::image_codec::decodeFile(path, snow::image::Format::png);
#endif
}

bool encodeDraft(const CaptureHistoryDraft& draft, qint64 quota, EncodedDraft* result) {
    const bool resultOnly = draft.contentKind == CaptureHistoryContentKind::ResultOnly;
    if (resultOnly &&
        (!draft.desktopGeometry || (!draft.resultImage && !draft.preparedResultImage) ||
         !draft.canvasHistory.isEmpty() || !draft.displays.isEmpty()))
        return false;
    if (draft.contentKind == CaptureHistoryContentKind::Image &&
        (draft.displays.size() != 1 || (!draft.resultImage && !draft.preparedResultImage)))
        return false;
    if (!validUuid(draft.id) || !draft.createdUtc.isValid() ||
        draft.createdUtc.timeSpec() != Qt::UTC || draft.canvasBounds.isEmpty() ||
        draft.selection.rectangle.isEmpty() || !draft.selection.shadowColor.isValid() ||
        draft.selection.cornerRadius < 0 || draft.selection.cornerRadius > 256 ||
        draft.selection.shadowWidth < 0 || draft.selection.shadowWidth > 64 ||
        draft.selection.borderWidth < 0 || draft.selection.borderWidth > 64 ||
        draft.selection.shadowOffset !=
            clampedScreenshotSelectionOffset(draft.selection.shadowOffset) ||
        draft.selection.borderOffset !=
            clampedScreenshotSelectionOffset(draft.selection.borderOffset) ||
        !draft.selection.borderColor.isValid() ||
        (draft.selection.borderType != ScreenshotSelectionBorderType::Shadow &&
         draft.selection.borderType != ScreenshotSelectionBorderType::Border) ||
        (!resultOnly && (!validCanvas(draft.canvasHistory) || draft.displays.isEmpty())) ||
        draft.displays.size() > kMaximumDisplays || sourceText(draft.source).isEmpty()) {
        return false;
    }
    auto& stored = result->stored;
    auto& record = stored.record;
    record = captureHistoryMetadata(draft);
    record.totalBytes = record.canvasBytes;
    if (!resultOnly)
        result->files.insert(stored.canvasFileName, draft.canvasHistory);
    qint64 pixels = 0;
    const auto addImage = [&](const QSize& size, const QString& name, auto encode) -> qint64 {
        const qint64 count = static_cast<qint64>(size.width()) * size.height();
        if (!CaptureHistoryRepository::supportsImageSize(size) ||
            pixels > kMaximumPixelsPerRecord - count) {
            return 0;
        }
        pixels += count;
        EncodedFile contents = encode();
        const auto* png = std::get_if<PreparedPngPayload>(&contents);
        const qint64 length = png ? png->byteCount() : std::get<QByteArray>(contents).size();
        if (length <= 0 || record.totalBytes > quota - length)
            return 0;
        record.totalBytes += length;
        result->files.insert(name, std::move(contents));
        return length;
    };
    if (draft.resultImage.has_value() || draft.preparedResultImage.has_value()) {
        const auto& layout = draft.resultLayout;
        if (!std::isfinite(layout.renderScale) || layout.renderScale < 1.0 ||
            layout.compaction != layout.compaction.normalized())
            return false;
        const QSize size = draft.preparedResultImage ? draft.preparedResultImage->pixelSize()
                                                     : draft.resultImage->size();
        stored.resultFileName = QStringLiteral("capture_result.png");
        const qint64 bytes = addImage(size, *stored.resultFileName, [&]() -> EncodedFile {
            if (draft.preparedResultImage)
                return *draft.preparedResultImage;
            return snow_shot::image_codec::encodePng(*draft.resultImage, draft.pngCompressionLevel);
        });
        if (bytes == 0)
            return false;
        record.result = CaptureHistoryResultRecord{size, bytes, layout};
    }
    for (qsizetype i = 0; i < draft.displays.size(); ++i) {
        const auto& display = draft.displays[i];
        if (display.sourceCanvasOrigin.has_value() &&
            (static_cast<qint64>(display.sourceCanvasOrigin->x()) + display.image.width() - 1 >
                 std::numeric_limits<int>::max() ||
             static_cast<qint64>(display.sourceCanvasOrigin->y()) + display.image.height() - 1 >
                 std::numeric_limits<int>::max())) {
            return false;
        }
        if (display.canvasUsesPoints &&
            (!display.sourceCanvasRect || display.sourceCanvasRect->isEmpty()))
            return false;
        if (display.sourceCanvasRect && (display.sourceCanvasRect->isEmpty() ||
                                         static_cast<qint64>(display.sourceCanvasRect->x()) +
                                                 display.sourceCanvasRect->width() >
                                             std::numeric_limits<int>::max() ||
                                         static_cast<qint64>(display.sourceCanvasRect->y()) +
                                                 display.sourceCanvasRect->height() >
                                             std::numeric_limits<int>::max()))
            return false;
        const qreal backingScale =
            !display.sourceCanvasRect ? 0.0
            : display.backingScale > 0
                ? display.backingScale
                : (display.canvasUsesPoints
                       ? std::max(display.image.width() / double(display.sourceCanvasRect->width()),
                                  display.image.height() /
                                      double(display.sourceCanvasRect->height()))
                       : 1.0);
        if (!std::isfinite(backingScale) || (display.sourceCanvasRect && backingScale <= 0))
            return false;
        const QString name = QStringLiteral("display_%1.png").arg(i);
        const qint64 bytes = addImage(display.image.size(), name, [&]() {
            return snow_shot::image_codec::encodePng(display.image,
                                                     draft.displayPngCompressionLevel);
        });
        if (bytes == 0)
            return false;
        std::optional<CaptureHistoryCursorRecord> cursor;
        if (!display.cursorPatch.isNull()) {
            if (display.cursorPatch.size() != display.cursorPixelRect.size() ||
                !display.image.rect().contains(display.cursorPixelRect))
                return false;
            const qint64 patchBytes =
                addImage(display.cursorPatch.size(), QStringLiteral("cursor_%1.png").arg(i), [&] {
                    return snow_shot::image_codec::encodePng(display.cursorPatch,
                                                             draft.displayPngCompressionLevel);
                });
            if (patchBytes <= 0)
                return false;
            cursor = CaptureHistoryCursorRecord{display.cursorPixelRect, patchBytes};
        }
        stored.displayFileNames.append(name);
        record.displays.append({display.stableId, display.name, display.image.size(), bytes,
                                display.sourceCanvasOrigin, display.sourceCanvasRect,
                                display.canvasUsesPoints, backingScale, display.nativeDisplayId,
                                cursor});
    }
    record.cursorAvailable =
        record.cursorAvailable &&
        std::any_of(record.displays.cbegin(), record.displays.cend(),
                    [](const auto& display) { return display.cursor.has_value(); });
    return record.totalBytes <= quota;
}

void sortRecords(QVector<StoredRecord>& records) {
    std::sort(records.begin(), records.end(), [](const auto& a, const auto& b) {
        return captureHistoryNewestFirst(a.record, b.record);
    });
}
} // namespace

bool CaptureHistoryRepository::supportsImageSize(QSize size) {
    return !size.isEmpty() && qint64(size.width()) * size.height() <= kMaximumPixelsPerImage;
}

class CaptureHistoryRepositoryImpl final : public CaptureHistoryRepository {
  public:
    CaptureHistoryRepositoryImpl(QString root, CaptureHistoryRepositoryOptions options)
        : m_configurationDirectory(QDir::cleanPath(std::move(root))),
          m_root(QDir(m_configurationDirectory).filePath(QStringLiteral("capture_history"))),
          m_recordsRoot(QDir(m_root).filePath(QStringLiteral("records"))),
          m_indexPath(QDir(m_root).filePath(QStringLiteral("index.json"))),
          m_options(std::move(options)), m_policy(m_options.policy) {
        if (!m_policy.isValid())
            m_policy = {};
        if (!m_options.clock)
            m_options.clock = []() { return QDateTime::currentDateTimeUtc(); };
        loadIndex();
        if (m_indexHealthy)
            requestExpiryCleanup();
    }

    ~CaptureHistoryRepositoryImpl() override {
        {
            std::lock_guard lock(m_queueMutex);
            m_stopping = true;
        }
        m_condition.notify_all();
        if (m_worker.joinable())
            m_worker.join();
    }

    QVector<CaptureHistoryRecord> records() const override {
        std::lock_guard lock(m_stateMutex);
        QVector<CaptureHistoryRecord> result;
        result.reserve(m_snapshot.records.size());
        for (const auto& stored : m_snapshot.records)
            result.append(stored.record);
        return result;
    }

    CaptureHistoryUsage usage() const override {
        std::lock_guard lock(m_stateMutex);
        return m_usage;
    }

    CaptureHistorySnapshot recordsSnapshot() const override {
        std::lock_guard lock(m_stateMutex);
        CaptureHistorySnapshot result;
        result.revision = m_revision;
        result.records.reserve(m_snapshot.records.size());
        for (const auto& stored : m_snapshot.records)
            result.records.append(stored.record);
        return result;
    }

    std::shared_future<StorageResult>
    removeIfRevision(QVector<QString> ids, quint64 expectedRevision, bool clear) override {
        Command command;
        command.kind = clear ? Kind::ConditionalClear : Kind::Remove;
        command.ids = std::move(ids);
        command.expectedRevision = expectedRevision;
        return submit(std::move(command));
    }

    CaptureHistoryPolicy policy() const override {
        std::lock_guard lock(m_stateMutex);
        return m_policy;
    }

    QString lastError() const override {
        std::lock_guard lock(m_stateMutex);
        return m_error;
    }

    std::shared_future<CaptureHistoryPublishResult> publish(CaptureHistoryDraft draft) override {
        {
            std::lock_guard lock(m_stateMutex);
            if (!m_options.writeAvailable || !m_indexHealthy ||
                m_policy.mode == CaptureHistoryMode::Disabled) {
                return readyFuture(
                    CaptureHistoryPublishResult{StorageResult::failure(QStringLiteral(
                                                    "Capture-history publication is unavailable")),
                                                {}});
            }
        }
        Command command;
        command.kind = Kind::Publish;
        command.draft = std::move(draft);
        command.publication = std::make_shared<std::promise<CaptureHistoryPublishResult>>();
        auto future = command.publication->get_future().share();
        enqueue(std::move(command));
        return future;
    }

    std::optional<QString> revealPath(const QString& id) const override {
        std::shared_lock access(m_relocationMutex);
        std::lock_guard queue(m_queueMutex);
        if (m_suspended || m_stopping)
            return std::nullopt;
        std::lock_guard state(m_stateMutex);
        const auto index = m_recordIndex.constFind(id);
        if (!m_indexHealthy || index == m_recordIndex.cend())
            return std::nullopt;
        const auto& stored = m_snapshot.records[*index];
        const QDir directory(recordPath(id));
        if (!containedPath(m_root, directory.absolutePath()) || !directory.exists())
            return std::nullopt;
        QString name;
        if (stored.resultFileName)
            name = *stored.resultFileName;
        else if (stored.displayFileNames.size() == 1)
            name = stored.displayFileNames.constFirst();
        if (!name.isEmpty()) {
            const QString path = directory.filePath(name);
            if (containedPath(m_root, path) && QFileInfo(path).isFile())
                return path;
        }
        return directory.absolutePath();
    }

    std::optional<CaptureHistoryAssetSet>
    displayAssets(const CaptureHistoryRecord& record) const override {
        std::shared_lock access(m_relocationMutex);
        const auto stored = find(record);
        if (!stored)
            return std::nullopt;
        CaptureHistoryAssetSet assets;
        assets.recordId = record.id;
        const QDir directory(recordPath(record.id));
        if (record.result) {
            assets.result = CaptureHistoryResultAsset{
                record.id, record.result->imageSize,
                QUrl::fromLocalFile(directory.filePath(*stored->resultFileName))};
        }
        for (qsizetype i = 0; i < record.displays.size(); ++i) {
            const auto& display = record.displays[i];
            assets.displays.append(
                {record.id, display.stableId, display.name, display.imageSize,
                 QUrl::fromLocalFile(directory.filePath(stored->displayFileNames[i]))});
        }
        return assets;
    }

    std::optional<CaptureHistoryPayload> load(const CaptureHistoryRecord& record) const override {
        std::shared_lock access(m_relocationMutex);
        const auto stored = find(record);
        if (!stored || record.contentKind != CaptureHistoryContentKind::ScreenshotSession)
            return std::nullopt;
        const QDir directory(recordPath(record.id));
        const QString canvasPath = directory.filePath(stored->canvasFileName);
        observe(CaptureHistoryOperation::PayloadRead);
        QFile canvas(canvasPath);
        CaptureHistoryPayload payload;
        if (!containedPath(m_root, canvasPath) || !canvas.open(QIODevice::ReadOnly)) {
            readFailed(record);
            return std::nullopt;
        }
        payload.canvasHistory = canvas.read(kMaximumCanvasBytes + 1);
        const bool readError = canvas.error() != QFileDevice::NoError;
        canvas.close();
        if (readError || payload.canvasHistory.size() != record.canvasBytes ||
            !validCanvas(payload.canvasHistory)) {
            readFailed(record);
            return std::nullopt;
        }
        for (qsizetype i = 0; i < stored->displayFileNames.size(); ++i) {
            const auto image = readImage(record, directory.filePath(stored->displayFileNames[i]),
                                         record.displays[i].imageSize);
            if (!image)
                return std::nullopt;
            payload.displayImages.append(*image);
            QImage patch;
            if (record.displays[i].cursor) {
                const auto loaded =
                    readImage(record, directory.filePath(QStringLiteral("cursor_%1.png").arg(i)),
                              record.displays[i].cursor->pixelRect.size(),
                              record.displays[i].cursor->encodedBytes);
                if (!loaded)
                    return std::nullopt;
                patch = *loaded;
            }
            payload.cursorPatches.append(patch);
        }
        return payload;
    }

    std::optional<QImage> loadResultImage(const CaptureHistoryRecord& record) const override {
        std::shared_lock access(m_relocationMutex);
        const auto stored = find(record);
        if (!stored || !record.result)
            return std::nullopt;
        return readImage(record, QDir(recordPath(record.id)).filePath(*stored->resultFileName),
                         record.result->imageSize);
    }

    std::optional<QImage>
    loadResultImagePreservingRecord(const CaptureHistoryRecord& record) const override {
        std::shared_lock access(m_relocationMutex);
        const auto stored = find(record);
        if (!stored || !record.result || !stored->resultFileName)
            return std::nullopt;
        const QString path = QDir(recordPath(record.id)).filePath(*stored->resultFileName);
        observe(CaptureHistoryOperation::PayloadRead);
        if (!containedPath(m_root, path) || QFileInfo(path).size() != record.result->encodedBytes)
            return std::nullopt;
        QImage image = decodeImage(path);
        if (image.isNull() || image.size() != record.result->imageSize)
            return std::nullopt;
        return image;
    }

    std::optional<PreparedPngImage>
    loadResultPng(const CaptureHistoryRecord& record) const override {
        std::shared_lock access(m_relocationMutex);
        const auto stored = find(record);
        if (!stored || !record.result)
            return std::nullopt;
        QFile file;
        if (!openStoredResult(*stored, file)) {
            readFailed(record);
            return std::nullopt;
        }
        auto png = PreparedPngImage::fromBytes(record.result->imageSize, file.readAll());
        if (file.error() != QFileDevice::NoError || !png.has_value()) {
            readFailed(record);
            return std::nullopt;
        }
        return png;
    }

    StorageResult
    copyResultPngPreservingRecord(const CaptureHistoryRecord& record, const QString& destination,
                                  const std::function<bool()>& cancelled) const override {
        const auto stopped = [&] { return cancelled && cancelled(); };
        if (stopped())
            return {};

        QFile input;
        {
            std::shared_lock access(m_relocationMutex);
            const auto stored = find(record);
            if (!stored || !openStoredResult(*stored, input))
                return {};
        }

        QFile output(destination);
        if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return StorageResult::failure(output.errorString());
        auto removeIncomplete = qScopeGuard([&] { output.remove(); });
        auto remaining = record.result->encodedBytes;
        QByteArray buffer(std::min(remaining, kMiB), Qt::Uninitialized);
        while (remaining > 0 && !stopped()) {
            const auto count = input.read(buffer.data(), std::min(remaining, kMiB));
            if (count <= 0)
                return {};
            if (output.write(buffer.constData(), count) != count)
                return StorageResult::failure(output.errorString());
            remaining -= count;
        }
        if (stopped() || remaining != 0 || input.size() != record.result->encodedBytes)
            return {};
        input.close();
        if (!output.flush())
            return StorageResult::failure(output.errorString());
        output.close();
        if (!image_codec::validatePngFile(destination, record.result->imageSize, cancelled) ||
            stopped())
            return {};
        removeIncomplete.dismiss();
        return StorageResult::ok();
    }

    void reportReadFailure(const CaptureHistoryRecord& record, const QString& reason) override {
        if (!find(record))
            return;
        Command command;
        command.kind = Kind::ReadFailure;
        command.record = record;
        command.reason = reason;
        enqueue(std::move(command));
    }

    std::shared_future<StorageResult> toggleFavorite(const QString& id) override {
        Command command;
        command.kind = Kind::ToggleFavorite;
        command.record.id = id;
        return submit(std::move(command));
    }

    std::shared_future<StorageResult> remove(const QString& id) override {
        return removeMany({id});
    }

    std::shared_future<StorageResult> removeMany(QVector<QString> ids) override {
        if (ids.isEmpty()) {
            return readyFuture(StorageResult::ok());
        }
        Command command;
        command.kind = Kind::Remove;
        command.ids = std::move(ids);
        return submit(std::move(command));
    }

    std::shared_future<StorageResult> updatePolicy(CaptureHistoryPolicy policy) override {
        if (!policy.isValid())
            return readyFuture(
                StorageResult::failure(QStringLiteral("The capture-history policy is invalid")));
        Command command;
        command.kind = Kind::Policy;
        command.policy = policy;
        return submit(std::move(command));
    }

    std::shared_future<StorageResult>
    requestClear(std::optional<quint64> expectedRevision) override {
        Command command;
        command.kind = Kind::Clear;
        command.expectedRevision = expectedRevision;
        return submit(std::move(command));
    }

    void requestExpiryCleanup() override {
        if (!m_options.writeAvailable || !needsMaintenance())
            return;
        Command command;
        command.kind = Kind::Maintenance;
        enqueue(std::move(command));
    }

    void suspendWrites(bool suspended) override {
        std::lock_guard lock(m_queueMutex);
        m_suspended = suspended;
    }

    StorageResult relocate(const QString& directory) override {
        drain();
        std::unique_lock access(m_relocationMutex);
        m_configurationDirectory = QDir::cleanPath(directory);
        m_root = QDir(directory).filePath(QStringLiteral("capture_history"));
        m_recordsRoot = QDir(m_root).filePath(QStringLiteral("records"));
        m_indexPath = QDir(m_root).filePath(QStringLiteral("index.json"));
        {
            std::lock_guard stateLock(m_stateMutex);
            m_indexHealthy = true;
            m_error.clear();
        }
        m_failedReads.clear();
        install({}, 0, true);
        loadIndex();
        changed();
        return m_indexHealthy ? StorageResult::ok() : StorageResult::failure(lastError());
    }

    void drain() override {
        std::unique_lock lock(m_queueMutex);
        m_drained.wait(lock, [&]() { return m_queue.empty() && !m_active; });
    }

  private:
    enum class Kind {
        Publish,
        ToggleFavorite,
        Remove,
        Policy,
        Clear,
        ConditionalClear,
        Maintenance,
        ReadFailure
    };
    struct Command {
        snow_shot::runtime::RuntimeActivityLease activity;
        Kind kind = Kind::Maintenance;
        CaptureHistoryDraft draft;
        CaptureHistoryRecord record;
        CaptureHistoryPolicy policy;
        QVector<QString> ids;
        QString reason;
        std::optional<quint64> expectedRevision;
        std::shared_ptr<std::promise<CaptureHistoryPublishResult>> publication;
        std::shared_ptr<std::promise<StorageResult>> completion;
    };

    void observe(CaptureHistoryOperation operation) const {
        if (m_options.operationObserved)
            m_options.operationObserved(operation);
    }

    QString recordPath(const QString& id) const {
        return QDir(m_recordsRoot).filePath(id);
    }

    std::optional<StoredRecord> find(const CaptureHistoryRecord& record) const {
        std::lock_guard lock(m_stateMutex);
        const auto index = m_recordIndex.constFind(record.id);
        if (index == m_recordIndex.cend() ||
            !sameCapture(m_snapshot.records[*index].record, record)) {
            return std::nullopt;
        }
        return m_snapshot.records[*index];
    }

    // Caller holds the relocation lock while resolving and opening the managed file.
    bool openStoredResult(const StoredRecord& stored, QFile& file) const {
        if (!stored.record.result || !stored.resultFileName)
            return false;
        observe(CaptureHistoryOperation::PayloadRead);
        const QString path = QDir(recordPath(stored.record.id)).filePath(*stored.resultFileName);
        file.setFileName(path);
        return containedPath(m_root, path) && file.open(QIODevice::ReadOnly) &&
               file.size() == stored.record.result->encodedBytes;
    }

    void readFailed(const CaptureHistoryRecord& record) const {
        const_cast<CaptureHistoryRepositoryImpl*>(this)->reportReadFailure(
            record, QStringLiteral("Unable to read a capture-history payload"));
    }

    std::optional<QImage> readImage(const CaptureHistoryRecord& record, const QString& path,
                                    const QSize& size, qint64 encodedBytes = -1) const {
        observe(CaptureHistoryOperation::PayloadRead);
        if (!containedPath(m_root, path) ||
            (encodedBytes >= 0 && QFileInfo(path).size() != encodedBytes)) {
            readFailed(record);
            return std::nullopt;
        }
        const QImage image = decodeImage(path);
        if (image.isNull() || image.size() != size) {
            readFailed(record);
            return std::nullopt;
        }
        return image;
    }

    StorageResult fail(const QString& error) {
        {
            std::lock_guard lock(m_stateMutex);
            m_error = error;
        }
        if (m_options.callbacks.errorChanged)
            m_options.callbacks.errorChanged(error);
        return StorageResult::failure(error);
    }

    Snapshot snapshot() const {
        std::lock_guard lock(m_stateMutex);
        return m_snapshot;
    }

    quint64 revision() const {
        std::lock_guard lock(m_stateMutex);
        return m_revision;
    }

    void install(Snapshot next, qint64 bytes, bool recordsChanged) {
        // The serialized writer knows whether records changed. Cleanup-only commits
        // must neither scan records for equality nor invalidate clients' revisions.
        CaptureHistoryUsage usage;
        usage.entryCount = static_cast<int>(next.records.size());
        usage.indexBytes = bytes;
        for (const auto& stored : next.records)
            usage.recordBytes += stored.record.totalBytes;
        for (const qint64 pending : next.pendingDeletions)
            usage.pendingDeletionBytes += pending;
        usage.totalBytes = usage.recordBytes + usage.indexBytes + usage.pendingDeletionBytes;
        {
            std::lock_guard lock(m_stateMutex);
            if (recordsChanged)
                ++m_revision;
            m_snapshot = std::move(next);
            m_recordIndex.clear();
            for (qsizetype i = 0; i < m_snapshot.records.size(); ++i) {
                m_recordIndex.insert(m_snapshot.records[i].record.id, i);
            }
            m_usage = usage;
        }
        if (m_options.callbacks.usageChanged)
            m_options.callbacks.usageChanged(usage);
    }

    void changed() {
        if (m_options.callbacks.recordsChanged)
            m_options.callbacks.recordsChanged();
    }

    bool commit(Snapshot next, bool recordsChanged) {
        const QByteArray bytes = indexBytes(next);
        observe(CaptureHistoryOperation::IndexWrite);
        if (!QDir().mkpath(m_root) || !containedPath(m_configurationDirectory, m_root)) {
            fail(QStringLiteral("Unable to commit the capture-history index"));
            return false;
        }
        if (const auto write = writeFile(m_indexPath, bytes); !write.success) {
            fail(write.error);
            return false;
        }
        install(std::move(next), bytes.size(), recordsChanged);
        return true;
    }

    void loadIndex() {
        observe(CaptureHistoryOperation::IndexRead);
        QFile file(m_indexPath);
        if (!file.open(QIODevice::ReadOnly)) {
            if (!QFileInfo::exists(m_indexPath))
                return;
            indexFailed();
            return;
        }
        const QByteArray bytes = file.readAll();
        const QJsonDocument document = QJsonDocument::fromJson(bytes);
        const QJsonObject object = document.object();
        const auto version = object.value(QStringLiteral("format_version")).toInteger();
        if (file.error() != QFileDevice::NoError || !document.isObject() || version < 1 ||
            version > kIndexVersion || !object.value(QStringLiteral("records")).isArray() ||
            !object.value(QStringLiteral("pending_deletions")).isArray()) {
            indexFailed();
            return;
        }
        Snapshot next;
        QSet<QString> ids;
        qint64 totalBytes = 0;
        for (const auto& value : object.value(QStringLiteral("records")).toArray()) {
            StoredRecord stored;
            if (!value.isObject() || !parseRecord(value.toObject(), &stored) ||
                ids.contains(stored.record.id) ||
                totalBytes > kMaximumStoredBytes - stored.record.totalBytes) {
                indexFailed();
                return;
            }
            totalBytes += stored.record.totalBytes;
            ids.insert(stored.record.id);
            next.records.append(std::move(stored));
        }
        for (const auto& value : object.value(QStringLiteral("pending_deletions")).toArray()) {
            const QJsonObject pending = value.toObject();
            const QString id = pending.value(QStringLiteral("id")).toString();
            qint64 size = 0;
            if (!validUuid(id) || ids.contains(id) ||
                !integer(pending.value(QStringLiteral("bytes")), 0, kMaximumStoredBytes, &size) ||
                totalBytes > kMaximumStoredBytes - size) {
                indexFailed();
                return;
            }
            totalBytes += size;
            ids.insert(id);
            next.pendingDeletions.insert(id, size);
        }
        sortRecords(next.records);
        const bool hasRecords = !next.records.isEmpty();
        install(std::move(next), bytes.size(), hasRecords);
    }

    void indexFailed() {
        m_indexHealthy = false;
        fail(QStringLiteral("Unable to read the capture-history index; clear history to reset it"));
    }

    bool needsMaintenance() const {
        const auto currentSnapshot = snapshot();
        if (!currentSnapshot.pendingDeletions.isEmpty())
            return true;
        const auto current = policy();
        if (current.keepPermanently)
            return false;
        const auto cutoff = m_options.clock().toUTC().addDays(-current.retentionDays);
        return std::any_of(currentSnapshot.records.cbegin(), currentSnapshot.records.cend(),
                           [&](const auto& stored) {
                               return !stored.record.favorite && stored.record.createdUtc < cutoff;
                           });
    }

    void prune(Snapshot& next, bool capacity, const QString& protectedId = {}) const {
        const auto current = policy();
        if (current.keepPermanently)
            return;
        const auto cutoff = m_options.clock().toUTC().addDays(-current.retentionDays);
        qint64 bytes = 0;
        qsizetype count = 0;
        if (capacity) {
            for (const auto& stored : std::as_const(next.records)) {
                if (!stored.record.favorite) {
                    bytes += stored.record.totalBytes;
                    ++count;
                }
            }
        }
        QSet<QString> victims;
        for (auto it = next.records.crbegin(); it != next.records.crend(); ++it) {
            const auto& record = it->record;
            if (record.favorite || record.id == protectedId)
                continue;
            if (record.createdUtc < cutoff ||
                (capacity && (count > current.maxEntries ||
                              bytes > static_cast<qint64>(current.maxDiskMiB) * kMiB))) {
                victims.insert(record.id);
                next.pendingDeletions.insert(record.id, record.totalBytes);
                if (capacity) {
                    bytes -= record.totalBytes;
                    --count;
                }
            }
        }
        next.records.removeIf(
            [&](const auto& record) { return victims.contains(record.record.id); });
    }

    bool cleanup() {
        Snapshot next = snapshot();
        bool removed = false;
        bool success = true;
        for (auto it = next.pendingDeletions.begin(); it != next.pendingDeletions.end();) {
            const QString path = recordPath(it.key());
            if ((!QFileInfo::exists(path) && !QFileInfo(path).isSymLink()) ||
                (containedPath(m_root, path) && QDir(path).removeRecursively())) {
                it = next.pendingDeletions.erase(it);
                removed = true;
            } else {
                success = false;
                ++it;
            }
        }
        if (removed && !commit(std::move(next), false))
            return false;
        if (!success)
            fail(QStringLiteral("Unable to delete some capture-history payloads"));
        return success;
    }

    CaptureHistoryPublishResult publishNow(CaptureHistoryDraft& draft) {
        const auto current = policy();
        if (current.mode == CaptureHistoryMode::Disabled)
            return {fail(QStringLiteral("Capture history is disabled")), {}};
        Snapshot next = snapshot();
        if (next.pendingDeletions.contains(draft.id) ||
            std::any_of(next.records.cbegin(), next.records.cend(),
                        [&](const auto& r) { return r.record.id == draft.id; })) {
            return {fail(QStringLiteral("The capture-history ID already exists")), {}};
        }
        if (current.mode == CaptureHistoryMode::ResultsOnly) {
            draft.contentKind = CaptureHistoryContentKind::ResultOnly;
            draft.canvasHistory.clear();
            draft.displays.clear();
            draft.cursorVisible = false;
            draft.cursorAvailable = false;
        }
        EncodedDraft encoded;
        const qint64 quota = current.keepPermanently
                                 ? kMaximumStoredBytes
                                 : static_cast<qint64>(current.maxDiskMiB) * kMiB;
        if (!encodeDraft(draft, quota, &encoded)) {
            return {
                fail(QStringLiteral("The capture-history draft is invalid or exceeds its quota")),
                {}};
        }
        if (!QDir().mkpath(m_recordsRoot) ||
            !containedPath(m_configurationDirectory, m_recordsRoot)) {
            return {fail(QStringLiteral("Unable to create the capture-history directory")), {}};
        }
        // The index publishes the record. Renaming a populated directory here would fail on
        // Windows if another process opened one of its payloads without delete sharing.
        if (!QDir(m_recordsRoot).mkdir(draft.id)) {
            return {fail(QCoreApplication::translate(
                        "CaptureHistoryRepository",
                        "Unable to create the screenshot history entry folder")),
                    {}};
        }
        QDir directory(recordPath(draft.id));
        for (auto it = encoded.files.cbegin(); it != encoded.files.cend(); ++it) {
            const auto write = writeFile(directory.filePath(it.key()), it.value());
            if (!write.success) {
                directory.removeRecursively();
                return {fail(write.error), {}};
            }
            observe(CaptureHistoryOperation::PayloadWritten);
        }
        next.records.append(encoded.stored);
        sortRecords(next.records);
        prune(next, true, draft.id);
        if (!commit(std::move(next), true)) {
            directory.removeRecursively();
            return {StorageResult::failure(lastError()), {}};
        }
        changed();
        cleanup();
        return {StorageResult::ok(), encoded.stored.record};
    }

    StorageResult toggleFavoriteNow(const QString& id) {
        Snapshot next;
        qsizetype index;
        {
            std::lock_guard lock(m_stateMutex);
            index = m_recordIndex.value(id, -1);
            if (index < 0)
                return StorageResult::failure(QStringLiteral("stale_revision"));
            next = m_snapshot;
        }
        auto& record = next.records[index].record;
        record.favorite = !record.favorite;
        if (!commit(std::move(next), true))
            return StorageResult::failure(lastError());
        changed();
        return StorageResult::ok();
    }

    StorageResult removeManyNow(const QVector<QString>& ids) {
        Snapshot next = snapshot();
        const QSet<QString> requested(ids.cbegin(), ids.cend());
        bool removed = false;
        for (auto iterator = next.records.begin(); iterator != next.records.end();) {
            if (!requested.contains(iterator->record.id)) {
                ++iterator;
                continue;
            }
            next.pendingDeletions.insert(iterator->record.id, iterator->record.totalBytes);
            iterator = next.records.erase(iterator);
            removed = true;
        }
        if (!removed) {
            return StorageResult::ok();
        }
        if (!commit(std::move(next), true))
            return StorageResult::failure(lastError());
        changed();
        return cleanup() ? StorageResult::ok() : StorageResult::failure(lastError());
    }

    StorageResult maintenance() {
        Snapshot next = snapshot();
        const auto count = next.records.size();
        prune(next, false);
        if (next.records.size() != count) {
            if (!commit(std::move(next), true))
                return StorageResult::failure(lastError());
            changed();
        }
        return cleanup() ? StorageResult::ok() : StorageResult::failure(lastError());
    }

    StorageResult clearNow() {
        // Only explicit clear walks the history tree for unmanaged leftovers.
        bool success = true;
        if (QFileInfo::exists(m_root) && (!containedPath(m_configurationDirectory, m_root) ||
                                          !QDir(m_root).removeRecursively())) {
            success = false;
        }
        if (!success) {
            return fail(QStringLiteral("Unable to clear all managed capture-history data"));
        }
        if (!commit({}, !snapshot().records.isEmpty()))
            return StorageResult::failure(lastError());
        {
            std::lock_guard lock(m_stateMutex);
            m_indexHealthy = true;
            m_error.clear();
        }
        if (m_options.callbacks.errorChanged)
            m_options.callbacks.errorChanged({});
        changed();
        return StorageResult::ok();
    }

    std::shared_future<StorageResult> submit(Command command) {
        command.completion = std::make_shared<std::promise<StorageResult>>();
        auto future = command.completion->get_future().share();
        enqueue(std::move(command));
        return future;
    }

    void finish(Command& command, const StorageResult& result) {
        if (command.completion)
            command.completion->set_value(result);
        if (command.kind == Kind::Policy && m_options.callbacks.policyFinished) {
            m_options.callbacks.policyFinished(result.success, result.error);
        }
        if (command.kind == Kind::Clear && m_options.callbacks.clearFinished) {
            m_options.callbacks.clearFinished(result.success, result.error);
        }
    }

    void reject(Command& command, const QString& reason) {
        const auto result = StorageResult::failure(reason);
        if (command.publication)
            command.publication->set_value({result, {}});
        finish(command, result);
    }

    void enqueue(Command command) {
        command.activity = snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
        std::unique_lock lock(m_queueMutex);
        QString rejection;
        {
            std::lock_guard stateLock(m_stateMutex);
            if (!m_options.writeAvailable || (!m_indexHealthy && command.kind != Kind::Clear)) {
                rejection = QStringLiteral("Capture-history storage is not writable");
            }
        }
        if (m_suspended)
            rejection = QCoreApplication::translate("StorageDirectoryChange",
                                                    "Storage migration is in progress");
        if (m_stopping)
            rejection = QStringLiteral("Capture-history storage is shutting down");
        if (command.kind == Kind::Publish &&
            m_publications >= std::max(0, m_options.maxQueuedPublications) + 1) {
            rejection = QStringLiteral("The capture-history write queue is full");
        }
        if (!rejection.isEmpty()) {
            lock.unlock();
            reject(command, rejection);
            return;
        }
        if (command.kind == Kind::ReadFailure && m_failedReads.contains(command.record.id))
            return;
        if (!m_workerRunning) {
            if (m_worker.joinable())
                m_worker.join();
            try {
                m_workerRunning = true;
                m_worker = std::thread([this]() {
                    snow_shot::platform::applyApplicationQoSToCurrentThread();
                    run();
                });
            } catch (...) {
                m_workerRunning = false;
                lock.unlock();
                reject(command, QStringLiteral("Unable to start the capture-history worker"));
                return;
            }
        }
        // Capture admission changes immediately, even if an earlier write occupies the worker.
        // Limit changes and expiry maintenance still complete in queue order.
        if (command.kind == Kind::Policy) {
            std::lock_guard stateLock(m_stateMutex);
            m_policy.mode = command.policy.mode;
        }
        if (command.kind == Kind::ReadFailure)
            m_failedReads.insert(command.record.id);
        if (command.kind == Kind::Publish)
            ++m_publications;
        std::deque<Command> cancelled;
        // A revision-checked clear must follow queued changes (including a new
        // favorite) and cannot cancel publications before its revision check.
        if (command.kind == Kind::Clear && !command.expectedRevision) {
            for (auto it = m_queue.begin(); it != m_queue.end();) {
                if (it->kind == Kind::Publish) {
                    cancelled.push_back(std::move(*it));
                    it = m_queue.erase(it);
                    --m_publications;
                } else
                    ++it;
            }
            m_queue.push_front(std::move(command));
        } else
            m_queue.push_back(std::move(command));
        lock.unlock();
        for (auto& cancelledCommand : cancelled) {
            reject(cancelledCommand,
                   QStringLiteral("The capture-history publication was cancelled by clear"));
        }
        m_condition.notify_one();
    }

    void run() {
        observe(CaptureHistoryOperation::WorkerStarted);
        for (;;) {
            Command command;
            {
                std::unique_lock lock(m_queueMutex);
                const bool ready = m_condition.wait_for(
                    lock, kWorkerIdleTimeout, [&]() { return m_stopping || !m_queue.empty(); });
                if (!ready || m_queue.empty()) {
                    m_workerRunning = false;
                    return;
                }
                command = std::move(m_queue.front());
                m_queue.pop_front();
                m_active = true;
            }
            try {
                StorageResult result = StorageResult::ok();
                if (command.expectedRevision && revision() != *command.expectedRevision) {
                    result = StorageResult::failure(QStringLiteral("stale_revision"));
                } else
                    switch (command.kind) {
                    case Kind::Publish:
                        command.publication->set_value(publishNow(command.draft));
                        break;
                    case Kind::ToggleFavorite:
                        result = toggleFavoriteNow(command.record.id);
                        break;
                    case Kind::Remove:
                        result = removeManyNow(command.ids);
                        break;
                    case Kind::Clear:
                    case Kind::ConditionalClear:
                        result = clearNow();
                        break;
                    case Kind::Maintenance:
                        result = maintenance();
                        break;
                    case Kind::ReadFailure:
                        if (const auto stored = find(command.record)) {
                            fail(command.reason);
                            if (!stored->record.favorite)
                                result = removeManyNow({command.record.id});
                        }
                        break;
                    case Kind::Policy: {
                        {
                            std::lock_guard lock(m_stateMutex);
                            static_cast<HistoryRetentionLimits&>(m_policy) = command.policy;
                        }
                        result = maintenance();
                        break;
                    }
                    }
                finish(command, result);
            } catch (...) {
                reject(command, QStringLiteral("Capture-history storage operation failed"));
            }
            {
                std::lock_guard lock(m_queueMutex);
                if (command.kind == Kind::Publish)
                    --m_publications;
                if (command.kind == Kind::ReadFailure)
                    m_failedReads.remove(command.record.id);
                m_active = false;
                if (m_queue.empty())
                    m_drained.notify_all();
            }
        }
    }

    mutable std::shared_mutex m_relocationMutex;
    bool m_suspended = false;
    QString m_configurationDirectory;
    QString m_root;
    QString m_recordsRoot;
    QString m_indexPath;
    CaptureHistoryRepositoryOptions m_options;
    mutable std::mutex m_stateMutex;
    Snapshot m_snapshot;
    quint64 m_revision = 0;
    QHash<QString, qsizetype> m_recordIndex;
    CaptureHistoryPolicy m_policy;
    CaptureHistoryUsage m_usage;
    QString m_error;
    bool m_indexHealthy = true;
    mutable std::mutex m_queueMutex;
    std::condition_variable m_condition;
    std::condition_variable m_drained;
    std::deque<Command> m_queue;
    QSet<QString> m_failedReads;
    std::thread m_worker;
    int m_publications = 0;
    bool m_stopping = false;
    bool m_active = false;
    // joinable() also includes workers that have already retired after idle expiry.
    bool m_workerRunning = false;
};

std::unique_ptr<CaptureHistoryRepository>
makeCaptureHistoryRepository(QString configurationDirectory,
                             CaptureHistoryRepositoryOptions options) {
    return std::make_unique<CaptureHistoryRepositoryImpl>(std::move(configurationDirectory),
                                                          std::move(options));
}
} // namespace snow_shot::storage
