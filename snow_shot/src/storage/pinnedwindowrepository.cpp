#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "snow_shot/storage/pinnedwindowstackingorder.h"

#include "snowimageqtcodec.h"
#include "snow_shot/storage/storagelogging.h"
#include "snow_shot/storage/settingsadapters.h"
#include "pinnedwindowstorageconstants_p.h"
#include "legacypinnedstyle_p.h"
#include "snow_draw_qt/snow_canvas_image.h"

#include <QBuffer>
#include <QCache>
#include <QColorSpace>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <condition_variable>
#include <cmath>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <thread>
#include <utility>

namespace snow_shot::storage {
namespace {
constexpr int kFormatVersion = 2;
constexpr auto kDefaultGroupId = "default";
constexpr auto kDefaultGroupName = "Default";
constexpr int kMaximumGroups = PinnedWindowRepository::maximumGroupCount();
constexpr qint64 kMaximumImageBytes = 256LL * 1024LL * 1024LL;
constexpr qint64 kMaximumPayloadBytes = 32LL * 1024LL * 1024LL;
constexpr qint64 kResidentPayloadWriteThreshold = 64LL * 1024LL * 1024LL;
constexpr qint64 kMaximumPendingPayloadBytes = 256LL * 1024LL * 1024LL;
constexpr auto kManifestName = "index.json";

QString sourceKindToString(PinnedWindowSourceKind kind) {
    switch (kind) {
    case PinnedWindowSourceKind::ImageData:
        return QStringLiteral("image_data");
    case PinnedWindowSourceKind::ClipboardText:
        return QStringLiteral("clipboard_text");
    case PinnedWindowSourceKind::ClipboardImageFile:
        return QStringLiteral("clipboard_image_file");
    }
    return QStringLiteral("image_data");
}

bool sourceKindFromString(const QString& value, PinnedWindowSourceKind* kind) {
    if (kind == nullptr) {
        return false;
    }
    if (value == QStringLiteral("image_data")) {
        *kind = PinnedWindowSourceKind::ImageData;
    } else if (value == QStringLiteral("clipboard_text")) {
        *kind = PinnedWindowSourceKind::ClipboardText;
    } else if (value == QStringLiteral("clipboard_image_file")) {
        *kind = PinnedWindowSourceKind::ClipboardImageFile;
    } else {
        return false;
    }
    return true;
}

QString transparentLayerModeToString(PinnedTransparentLayerMode mode) {
    switch (mode) {
    case PinnedTransparentLayerMode::ClickThrough:
        return QStringLiteral("click_through");
    case PinnedTransparentLayerMode::KeepTransparent:
        return QStringLiteral("keep_transparent");
    case PinnedTransparentLayerMode::Checkerboard:
        return QStringLiteral("checkerboard");
    }
    return QStringLiteral("checkerboard");
}

std::optional<PinnedTransparentLayerMode> transparentLayerModeFromString(const QString& value) {
    if (value == QStringLiteral("click_through"))
        return PinnedTransparentLayerMode::ClickThrough;
    if (value == QStringLiteral("keep_transparent"))
        return PinnedTransparentLayerMode::KeepTransparent;
    if (value == QStringLiteral("checkerboard"))
        return PinnedTransparentLayerMode::Checkerboard;
    return std::nullopt;
}

QJsonObject rectFToJson(const QRectF& rect) {
    return {{QStringLiteral("x"), rect.x()},
            {QStringLiteral("y"), rect.y()},
            {QStringLiteral("width"), rect.width()},
            {QStringLiteral("height"), rect.height()}};
}

QJsonObject rectToJson(const QRect& rect) {
    return {{QStringLiteral("x"), rect.x()},
            {QStringLiteral("y"), rect.y()},
            {QStringLiteral("width"), rect.width()},
            {QStringLiteral("height"), rect.height()}};
}

bool finiteNumber(const QJsonValue& value, double minimum, double maximum, double* result) {
    if (!value.isDouble() || !std::isfinite(value.toDouble()) || value.toDouble() < minimum ||
        value.toDouble() > maximum) {
        return false;
    }
    if (result != nullptr) {
        *result = value.toDouble();
    }
    return true;
}

bool rectFromJson(const QJsonValue& value, QRect* result) {
    if (result == nullptr || !value.isObject()) {
        return false;
    }
    const QJsonObject object = value.toObject();
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    if (!finiteNumber(object.value(QStringLiteral("x")), std::numeric_limits<int>::min(),
                      std::numeric_limits<int>::max(), &x) ||
        !finiteNumber(object.value(QStringLiteral("y")), std::numeric_limits<int>::min(),
                      std::numeric_limits<int>::max(), &y) ||
        !finiteNumber(object.value(QStringLiteral("width")), 1.0, std::numeric_limits<int>::max(),
                      &width) ||
        !finiteNumber(object.value(QStringLiteral("height")), 1.0, std::numeric_limits<int>::max(),
                      &height)) {
        return false;
    }
    *result = QRect(qRound(x), qRound(y), qRound(width), qRound(height));
    return result->isValid() && !result->isEmpty();
}

bool rectFFromJson(const QJsonValue& value, QRectF* result) {
    if (result == nullptr || !value.isObject()) {
        return false;
    }
    const QJsonObject object = value.toObject();
    double x = 0.0;
    double y = 0.0;
    double width = 0.0;
    double height = 0.0;
    if (!finiteNumber(object.value(QStringLiteral("x")), -1e9, 1e9, &x) ||
        !finiteNumber(object.value(QStringLiteral("y")), -1e9, 1e9, &y) ||
        !finiteNumber(object.value(QStringLiteral("width")), 0.001, 1e9, &width) ||
        !finiteNumber(object.value(QStringLiteral("height")), 0.001, 1e9, &height)) {
        return false;
    }
    *result = QRectF(x, y, width, height);
    return result->isValid() && !result->isEmpty();
}

bool optionalRectFromJson(const QJsonValue& value, QRect* result) {
    if (result == nullptr || !value.isObject()) {
        return false;
    }
    if (rectFromJson(value, result)) {
        return true;
    }
    const QJsonObject object = value.toObject();
    if (object.value(QStringLiteral("x")).toDouble(-1.0) == 0.0 &&
        object.value(QStringLiteral("y")).toDouble(-1.0) == 0.0 &&
        object.value(QStringLiteral("width")).toDouble(-1.0) == 0.0 &&
        object.value(QStringLiteral("height")).toDouble(-1.0) == 0.0) {
        *result = {};
        return true;
    }
    return false;
}

QJsonObject sizeToJson(const QSize& size) {
    return {{QStringLiteral("width"), size.width()}, {QStringLiteral("height"), size.height()}};
}

bool sizeFromJson(const QJsonValue& value, QSize* result) {
    if (result == nullptr || !value.isObject()) {
        return false;
    }
    const QJsonObject object = value.toObject();
    const int width = object.value(QStringLiteral("width")).toInt(-1);
    const int height = object.value(QStringLiteral("height")).toInt(-1);
    if (width < 1 || height < 1) {
        return false;
    }
    *result = QSize(width, height);
    return true;
}

QJsonArray transformToJson(const QTransform& transform) {
    return {transform.m11(), transform.m12(), transform.m13(), transform.m21(), transform.m22(),
            transform.m23(), transform.m31(), transform.m32(), transform.m33()};
}

bool transformFromJson(const QJsonValue& value, QTransform* result) {
    if (result == nullptr || !value.isArray() || value.toArray().size() != 9) {
        return false;
    }
    const QJsonArray values = value.toArray();
    double matrix[9]{};
    for (int index = 0; index < 9; ++index) {
        if (!finiteNumber(values.at(index), -1e6, 1e6, &matrix[index])) {
            return false;
        }
    }
    *result = QTransform(matrix[0], matrix[1], matrix[2], matrix[3], matrix[4], matrix[5],
                         matrix[6], matrix[7], matrix[8]);
    return true;
}

bool safeId(const QString& id) {
    const QUuid uuid(id);
    return !uuid.isNull() && uuid.toString(QUuid::WithoutBraces) == id;
}

bool safeGroupId(const QString& id) {
    return id == QString::fromLatin1(kDefaultGroupId) || safeId(id);
}

bool safeFileName(const QString& name) {
    return !name.isEmpty() && name != QStringLiteral(".") && name != QStringLiteral("..") &&
           !QDir::isAbsolutePath(name) && QFileInfo(name).fileName() == name &&
           !name.contains(u'/') && !name.contains(u'\\') && !name.contains(u':');
}

bool validAnimationSource(const std::shared_ptr<const ScreenshotAnimationSource>& source) {
    return source && source->isAnimated() && !source->encoded.isEmpty() &&
           source->encoded.size() <= kMaximumImageBytes && !source->firstFrame.isNull() &&
           source->firstFrame.size() == source->canvasSize &&
           source->firstFrame.sizeInBytes() <= kMaximumImageBytes &&
           !source->firstDisplayFrame.isNull() &&
           source->firstDisplayFrame.size() == source->canvasSize &&
           source->firstDisplayFrame.sizeInBytes() <= kMaximumImageBytes &&
           source->firstDisplayFrame.format() == QImage::Format_ARGB32_Premultiplied &&
           (!source->firstDisplayFrame.colorSpace().isValid() ||
            source->firstDisplayFrame.colorSpace() == QColorSpace(QColorSpace::SRgb)) &&
           source->firstDisplayFrame.devicePixelRatio() == 1.0 &&
           (source->format == QStringLiteral("gif") || source->format == QStringLiteral("webp") ||
            source->format == QStringLiteral("png"));
}

QString animationFileName(const ScreenshotAnimationSource& source) {
    return QStringLiteral("source_animation.") + source.format;
}

void preserveInvalidIndex(const QString& path) {
    if (!QFileInfo::exists(path)) {
        return;
    }
    const QString timestamp =
        QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd'T'HHmmsszzz'Z'"));
    QString backup = path + QStringLiteral(".corrupt.") + timestamp;
    for (int suffix = 1; QFileInfo::exists(backup); ++suffix) {
        backup = path + QStringLiteral(".corrupt.") + timestamp + QStringLiteral(".%1").arg(suffix);
    }
    if (!QFile::copy(path, backup)) {
        qCWarning(storageLog) << "Failed to preserve invalid pinned-window index" << path;
    }
}

// Fingerprint of the payload-backed fields of a record. Payload identity has
// to survive the demotion that clears those fields from memory once the
// writer has committed them, so the fields cannot be compared directly.
struct PayloadSignature final {
    qint64 imageCacheKey = 0;
    QSize imageSize;
    size_t animationHash = 0;
    qsizetype animationBytes = 0;
    size_t originalHtmlHash = 0;
    size_t originalTextHash = 0;
    size_t canvasSessionHash = 0;
    size_t recognitionResultsHash = 0;
    size_t textAnnotationsHash = 0;
};

bool operator==(const PayloadSignature& first, const PayloadSignature& second) {
    return first.imageCacheKey == second.imageCacheKey && first.imageSize == second.imageSize &&
           first.animationHash == second.animationHash &&
           first.animationBytes == second.animationBytes &&
           first.originalHtmlHash == second.originalHtmlHash &&
           first.originalTextHash == second.originalTextHash &&
           first.canvasSessionHash == second.canvasSessionHash &&
           first.recognitionResultsHash == second.recognitionResultsHash &&
           first.textAnnotationsHash == second.textAnnotationsHash;
}

size_t payloadHash(const QByteArray& bytes) {
    return bytes.isEmpty() ? 0
                           : qHashBits(bytes.constData(), static_cast<std::size_t>(bytes.size()));
}

PayloadSignature payloadSignature(const PinnedWindowRecord& record,
                                  std::optional<size_t> animationHash = {}) {
    PayloadSignature signature;
    signature.imageCacheKey = record.image.cacheKey();
    signature.imageSize = record.image.size();
    if (record.animationSource) {
        signature.animationHash =
            animationHash ? *animationHash : payloadHash(record.animationSource->encoded);
        signature.animationBytes = record.animationSource->encoded.size();
    }
    signature.originalHtmlHash = qHash(record.originalHtml);
    signature.originalTextHash = qHash(record.originalText);
    signature.canvasSessionHash = payloadHash(record.canvasSession);
    signature.recognitionResultsHash = payloadHash(record.recognitionResults);
    signature.textAnnotationsHash = payloadHash(record.textAnnotations);
    return signature;
}

PinnedWindowGroup defaultGroup() {
    return {QString::fromLatin1(kDefaultGroupId), QString::fromLatin1(kDefaultGroupName), true};
}

bool groupNameInUse(const QVector<PinnedWindowGroup>& groups, const QString& name) {
    return std::any_of(groups.cbegin(), groups.cend(), [&name](const PinnedWindowGroup& group) {
        return group.name.trimmed().compare(name, Qt::CaseInsensitive) == 0;
    });
}

QJsonObject groupToJson(const PinnedWindowGroup& group) {
    return {{QStringLiteral("id"), group.id},
            {QStringLiteral("name"), group.name},
            {QStringLiteral("built_in"), group.builtIn}};
}

QByteArray encodeImage(const QImage& image, const QString& compression) {
    const auto encoder = image_codec::encoderInfo(snow::image::Format::png);
    if (!encoder)
        return {};
    const auto range = encoder->compression_level;
    const int level = compression == QStringLiteral("low")    ? range.minimum
                      : compression == QStringLiteral("high") ? range.maximum
                                                              : range.default_value;
    return image_codec::encodePng(image, level);
}

QImage decodeImageBytes(const QByteArray& bytes, snow::image::Format format,
                        const std::function<bool(qint64)>& allocationCheck,
                        const std::function<bool()>& cancelled, bool firstFrameOnly,
                        QSize targetSize = {}, QSize* naturalSize = nullptr) {
    if (allocationCheck || cancelled || firstFrameOnly || !targetSize.isEmpty()) {
        const auto size = image_codec::inspectSize(bytes, format);
        // Admission and first-frame previews share the repository's decoded RGBA limit.
        // Check before multiplying so oversized dimensions cannot overflow byte estimates.
        if (size.isEmpty() || qint64(size.width()) > kMaximumImageBytes / 4 / size.height())
            return {};
        const qint64 pixels = static_cast<qint64>(size.width()) * size.height();
        if ((allocationCheck && !allocationCheck(2 * bytes.size() + 8 * pixels)) ||
            (cancelled && cancelled()))
            return {};
        if (!targetSize.isEmpty())
            return image_codec::decodeThumbnail(bytes, format, targetSize, naturalSize, cancelled);
        auto image = firstFrameOnly ? image_codec::decodeFirstFrame(bytes, format, cancelled)
                                    : image_codec::decode(bytes, format, nullptr);
        return cancelled && cancelled() ? QImage{} : std::move(image);
    }
#if defined(Q_OS_WIN) || defined(_WIN32)
    // Original file pins can use codecs such as GIF that only support RGBA output.
    if (format == snow::image::Format::png)
        return image_codec::decodeBgra(bytes, format);
#endif
    return image_codec::decode(bytes, format, nullptr);
}

QImage decodeImage(const QString& path, const std::function<bool(qint64)>& allocationCheck = {},
                   const std::function<bool()>& cancelled = {}, bool firstFrameOnly = false,
                   QSize targetSize = {}, QSize* naturalSize = nullptr) {
    if (allocationCheck || cancelled || firstFrameOnly || !targetSize.isEmpty()) {
        QFile file(path);
        const auto encodedBytes = file.size();
        if (encodedBytes <= 0 || encodedBytes > kMaximumImageBytes ||
            (allocationCheck && !allocationCheck(2 * encodedBytes)) || (cancelled && cancelled()) ||
            !file.open(QIODevice::ReadOnly))
            return {};
        const auto bytes = file.read(encodedBytes + 1);
        if (bytes.size() != encodedBytes || (cancelled && cancelled()))
            return {};
        return decodeImageBytes(bytes, snow::image::Format::png, allocationCheck, cancelled,
                                firstFrameOnly, targetSize, naturalSize);
    }
#if defined(Q_OS_WIN) || defined(_WIN32)
    return image_codec::decodeFileBgra(path, snow::image::Format::png);
#else
    return image_codec::decodeFile(path, snow::image::Format::png);
#endif
}

struct StoredRecord final {
    PinnedWindowRecord record;
    quint64 payloadRevision = 1;
    // Reload descriptor for the on-disk payload; empty while the payload is
    // only resident in `record`.
    QJsonObject payloads;
    PayloadSignature signature;
    std::optional<PreparedPngImage> preparedSource = std::nullopt;
    quint64 previewSourceRevision = 1;
    // A live pin retains the immutable source after the repository demotes its
    // payload. Remember its identity without retaining any encoded/pixel bytes.
    std::weak_ptr<const ScreenshotAnimationSource> animationOwner = {};
    // Use a separate file until the index no longer references the unmasked image.
    QString migrationStem{};

    bool needsFileMigration() const {
        return payloads.contains(QStringLiteral("result_style")) || !migrationStem.isEmpty();
    }

    QString replacementStem() const {
        if (payloads.contains(QStringLiteral("result_style")))
            return QUuid::createUuid().toString(QUuid::WithoutBraces);
        return migrationStem;
    }
};

bool samePayload(const StoredRecord& stored, const PinnedWindowRecord& incoming,
                 const PayloadSignature& incomingSignature) {
    return stored.signature == incomingSignature &&
           stored.record.sourceKind == incoming.sourceKind &&
           stored.record.textFormat == incoming.textFormat &&
           stored.record.originalFilePath == incoming.originalFilePath &&
           stored.record.originalFileName == incoming.originalFileName &&
           stored.record.textStyle == incoming.textStyle;
}

bool samePreviewSource(const StoredRecord& stored, const PinnedWindowRecord& incoming,
                       const PayloadSignature& incomingSignature) {
    return stored.record.sourceKind == incoming.sourceKind &&
           stored.record.textFormat == incoming.textFormat &&
           stored.record.originalFilePath == incoming.originalFilePath &&
           stored.record.originalFileName == incoming.originalFileName &&
           stored.record.firstCreationTextDpi == incoming.firstCreationTextDpi &&
           stored.record.textStyle == incoming.textStyle &&
           stored.signature.imageCacheKey == incomingSignature.imageCacheKey &&
           stored.signature.imageSize == incomingSignature.imageSize &&
           stored.signature.animationHash == incomingSignature.animationHash &&
           stored.signature.animationBytes == incomingSignature.animationBytes &&
           stored.signature.originalHtmlHash == incomingSignature.originalHtmlHash &&
           stored.signature.originalTextHash == incomingSignature.originalTextHash;
}

void preserveLifecycle(PinnedWindowRecord& target, const PinnedWindowRecord& source) {
    target.sourceIdentity = source.sourceIdentity;
    target.creationSource = source.creationSource;
    target.createdUtc = source.createdUtc;
    target.lastClosedUtc = source.lastClosedUtc;
    target.ignored = source.ignored;
    target.hidden = source.hidden;
    target.activitySequence = source.activitySequence;
}

PinnedWindowSummary summarizeRecord(const PinnedWindowRecord& record) {
    return {record.id,         record.groupId,       record.updatedUtc, record.creationSource,
            record.createdUtc, record.lastClosedUtc, record.ignored,    record.activitySequence,
            record.hidden};
}

struct Snapshot final {
    bool notifyCompletion = false;
    QVector<PinnedWindowGroup> groups;
    QHash<QString, QStringList> stackingOrders;
    QString activeGroupId;
    int nextHideToTopAccent = 0;
    QVector<StoredRecord> records;
    quint64 revision = 0;
    quint64 nextPreviewSourceRevision = 1;
    QString compressionLevel;
};

QString payloadDirectory(const QString& root, const QString& id) {
    return QDir(root).filePath(QStringLiteral("pins/%1").arg(id));
}

QJsonObject payloadsToJson(const PinnedWindowRecord& record) {
    QJsonObject payloads{{QStringLiteral("directory"), record.id}};
    if (record.animationSource) {
        payloads.insert(QStringLiteral("image"), QStringLiteral("source.png"));
        payloads.insert(QStringLiteral("animation"), animationFileName(*record.animationSource));
    } else if (record.sourceKind == PinnedWindowSourceKind::ImageData) {
        payloads.insert(QStringLiteral("image"), QStringLiteral("source.png"));
    } else if (record.sourceKind == PinnedWindowSourceKind::ClipboardImageFile) {
        payloads.insert(QStringLiteral("image"), record.originalFileName);
    }
    if (!record.originalHtml.isEmpty()) {
        payloads.insert(QStringLiteral("html"), QStringLiteral("original.html"));
    }
    if (!record.originalText.isEmpty()) {
        payloads.insert(QStringLiteral("text"), QStringLiteral("original.txt"));
    }
    if (!record.canvasSession.isEmpty()) {
        payloads.insert(QStringLiteral("canvas_session"), QStringLiteral("canvas_session.bin"));
    }
    if (!record.recognitionResults.isEmpty()) {
        payloads.insert(QStringLiteral("recognition_results"),
                        QStringLiteral("recognition_results.bin"));
    }
    if (!record.textAnnotations.isEmpty()) {
        payloads.insert(QStringLiteral("text_annotations"), QStringLiteral("text_annotations.bin"));
    }
    return payloads;
}

PinnedWindowPlacement placementForRecord(const PinnedWindowPlacement& placement,
                                         const QRect& pixels, const PinnedWindowRecord& record) {
    if (placement.isValid())
        return placement;
    const qreal dpr = pinnedGeometryScale(record.screenDpi > 0 ? record.screenDpi : 1.);
    return {record.screenName, record.screenSerial,
            QPointF(pixels.topLeft() - record.screenWindowGeometry.topLeft()) / dpr, pixels.size()};
}
void normalizePlacement(PinnedWindowRecord& record) {
    record.placement = placementForRecord(record.placement, record.nativeGeometry, record);
    record.preThumbnailPlacement =
        placementForRecord(record.preThumbnailPlacement, record.preThumbnailNativeGeometry, record);
    record.hideToTopPlacement =
        placementForRecord(record.hideToTopPlacement, record.hideToTopHandleNativeGeometry, record);
}
QJsonObject placementToJson(const PinnedWindowPlacement& placement) {
    if (!placement.isValid())
        return {};
    return {{QStringLiteral("display_name"), placement.displayName},
            {QStringLiteral("display_serial"), placement.displaySerial},
            {QStringLiteral("x_points"), placement.position.x()},
            {QStringLiteral("y_points"), placement.position.y()},
            {QStringLiteral("window_size"), sizeToJson(placement.windowSize)},
            {QStringLiteral("geometry_units"), placement.units == PinnedGeometryUnits::LogicalPixels
                                                   ? QStringLiteral("logical_pixels")
                                                   : QStringLiteral("physical_pixels")}};
}
bool placementFromJson(const QJsonValue& value, PinnedWindowPlacement* placement,
                       bool optional = false) {
    if (!value.isObject())
        return false;
    const auto object = value.toObject();
    if (optional && object.isEmpty())
        return true;
    const QString units = object.value(QStringLiteral("geometry_units")).toString();
    const QString expected = kPinnedGeometryUnits == PinnedGeometryUnits::LogicalPixels
                                 ? QStringLiteral("logical_pixels")
                                 : QStringLiteral("physical_pixels");
    if (units != expected)
        return false;
    placement->units = kPinnedGeometryUnits;
    double x = 0, y = 0;
    if (!finiteNumber(object.value(QStringLiteral("x_points")), -10000000, 10000000, &x) ||
        !finiteNumber(object.value(QStringLiteral("y_points")), -10000000, 10000000, &y) ||
        !sizeFromJson(object.value(QStringLiteral("window_size")), &placement->windowSize))
        return false;
    placement->displayName = object.value(QStringLiteral("display_name")).toString();
    placement->displaySerial = object.value(QStringLiteral("display_serial")).toString();
    placement->position = QPointF(x, y);
    return placement->isValid();
}

QJsonValue borderAppearanceToJson(const std::optional<ImageFrame>& appearance) {
    if (!appearance) {
        return QJsonValue();
    }
    QJsonObject result{{QStringLiteral("source_size"), sizeToJson(appearance->sourceSize)},
                       {QStringLiteral("content_rect"), rectFToJson(appearance->contentRect)},
                       {QStringLiteral("corner_radius"), appearance->cornerRadius},
                       {QStringLiteral("has_shadow"), appearance->hasShadow},
                       {QStringLiteral("has_border"), appearance->hasBorder}};
    if (appearance->isEmpty())
        result.insert(QStringLiteral("empty"), true);
    if (appearance->region && appearance->region->custom()) {
        result.insert(QStringLiteral("geometry"), appearance->region->toJson());
    } else if (appearance->region) {
        QJsonArray regions;
        for (const QRect& rect : *appearance->region)
            regions.push_back(rectToJson(rect));
        result.insert(QStringLiteral("regions"), regions);
    }
    return result;
}

std::optional<ImageFrame> borderAppearanceFromJson(const QJsonValue& value) {
    const auto object = value.toObject();
    ImageFrame appearance;
    if (object.value(QStringLiteral("empty")).toBool()) {
        if (!sizeFromJson(object.value(QStringLiteral("source_size")), &appearance.sourceSize))
            return {};
        return ImageFrame::empty(appearance.sourceSize);
    }
    double radius = 0;
    if (!sizeFromJson(object.value(QStringLiteral("source_size")), &appearance.sourceSize) ||
        !rectFFromJson(object.value(QStringLiteral("content_rect")), &appearance.contentRect) ||
        !finiteNumber(object.value(QStringLiteral("corner_radius")), 0, 1e9, &radius) ||
        !QRectF(QPointF(), QSizeF(appearance.sourceSize)).contains(appearance.contentRect)) {
        return {};
    }
    if (object.contains(QStringLiteral("geometry"))) {
        const auto geometry =
            ScreenshotRegionGeometry::fromJson(object.value(QStringLiteral("geometry")));
        if (!geometry || geometry->isEmpty() ||
            !QRectF(QPointF(), appearance.contentRect.size())
                 .contains(geometry->path().boundingRect()))
            return std::nullopt;
        appearance.region = *geometry;
    } else if (object.contains(QStringLiteral("regions"))) {
        const auto regions = object.value(QStringLiteral("regions"));
        if (!regions.isArray() || regions.toArray().isEmpty() || regions.toArray().size() > 65536)
            return {};
        QRegion region;
        for (const auto& item : regions.toArray()) {
            QRect rect;
            if (!rectFromJson(item, &rect) || !rect.isValid() ||
                !QRectF(QPointF(), appearance.contentRect.size()).contains(QRectF(rect)))
                return {};
            region += rect;
        }
        appearance.region = region;
    }
    appearance.cornerRadius = radius;
    appearance.hasShadow = object.value(QStringLiteral("has_shadow")).toBool(false);
    if (object.contains(QStringLiteral("has_border")) &&
        !object.value(QStringLiteral("has_border")).isBool())
        return {};
    appearance.hasBorder = object.value(QStringLiteral("has_border")).toBool(false);
    return appearance;
}

QJsonValue textStyleToJson(const std::optional<PinnedTextStyle>& style) {
    if (!style)
        return QJsonValue();
    return QJsonObject{
        {QStringLiteral("maximum_width"), style->maximumWidth},
        {QStringLiteral("font_family"), style->fontFamily},
        {QStringLiteral("font_size"), style->fontSize},
        {QStringLiteral("color_swatch"), style->colorSwatch},
        {QStringLiteral("color_swatch_width"), style->colorSwatchSize.width()},
        {QStringLiteral("color_swatch_height"), style->colorSwatchSize.height()},
        {QStringLiteral("text_color"), colorToRgbaString(style->textColor)},
        {QStringLiteral("background_color"), colorToRgbaString(style->backgroundColor)}};
}

bool textStyleFromJson(const QJsonValue& value, std::optional<PinnedTextStyle>* result) {
    if (value.isNull() || value.isUndefined()) {
        result->reset();
        return true;
    }
    if (!value.isObject())
        return false;
    const auto object = value.toObject();
    PinnedTextStyle style;
    style.maximumWidth = object.value(QStringLiteral("maximum_width")).toInt(-1);
    style.fontFamily = object.value(QStringLiteral("font_family")).toString();
    style.fontSize = object.value(QStringLiteral("font_size")).toInt(-1);
    const auto swatch = object.value(QStringLiteral("color_swatch"));
    if (!swatch.isUndefined() && !swatch.isBool())
        return false;
    style.colorSwatch = swatch.toBool(false);
    if (style.colorSwatch) {
        const auto width = object.value(QStringLiteral("color_swatch_width"));
        const auto height = object.value(QStringLiteral("color_swatch_height"));
        style.colorSwatchSize = QSize(width.toInt(-1), height.toInt(-1));
        if (width.toDouble(-1) != style.colorSwatchSize.width() ||
            height.toDouble(-1) != style.colorSwatchSize.height())
            return false;
    }
    style.textColor = colorFromRgbaString(object.value(QStringLiteral("text_color")).toString());
    style.backgroundColor =
        colorFromRgbaString(object.value(QStringLiteral("background_color")).toString());
    if (!style.isValid() ||
        object.value(QStringLiteral("maximum_width")).toDouble(-1) != style.maximumWidth ||
        object.value(QStringLiteral("font_size")).toDouble(-1) != style.fontSize)
        return false;
    *result = std::move(style);
    return true;
}

QJsonObject recordToJson(const PinnedWindowRecord& record, const QJsonObject& payloads,
                         quint64 previewSourceRevision) {
    return QJsonObject{
        {QStringLiteral("id"), record.id},
        {QStringLiteral("group_id"), record.groupId},
        {QStringLiteral("source_kind"), sourceKindToString(record.sourceKind)},
        {QStringLiteral("crop_rect"), record.cropRect ? QJsonValue(rectFToJson(*record.cropRect))
                                                      : QJsonValue(QJsonValue::Null)},
        {QStringLiteral("animation_crop_rect"), rectToJson(record.animationCropRect)},
        {QStringLiteral("canvas_source_rect"), rectFToJson(record.canvasSourceRect)},
        {QStringLiteral("content_canvas_rect"), rectFToJson(record.contentCanvasRect)},
        {QStringLiteral("surface_canvas_rect"), rectFToJson(record.surfaceCanvasRect)},
        {QStringLiteral("initial_window_size"), sizeToJson(record.initialWindowSize)},
        {QStringLiteral("exact_initial_window_rect"),
         rectFToJson(QRectF(QPointF(), record.exactInitialWindowSize))},
        {QStringLiteral("placement"),
         placementToJson(placementForRecord(record.placement, record.nativeGeometry, record))},
        {QStringLiteral("pre_thumbnail_placement"),
         placementToJson(placementForRecord(record.preThumbnailPlacement,
                                            record.preThumbnailNativeGeometry, record))},
        {QStringLiteral("hide_to_top_placement"),
         placementToJson(placementForRecord(record.hideToTopPlacement,
                                            record.hideToTopHandleNativeGeometry, record))},
        {QStringLiteral("native_geometry"), rectToJson(record.nativeGeometry)},
        {QStringLiteral("screen_name"), record.screenName},
        {QStringLiteral("screen_serial"), record.screenSerial},
        {QStringLiteral("screen_logical_geometry"), rectToJson(record.screenLogicalGeometry)},
        {QStringLiteral("screen_window_geometry"), rectToJson(record.screenWindowGeometry)},
        {QStringLiteral("screen_dpi"), record.screenDpi},
        {QStringLiteral("first_creation_text_dpi"), record.firstCreationTextDpi},
        {QStringLiteral("text_style"), textStyleToJson(record.textStyle)},
        {QStringLiteral("text_format"), record.textFormat == PinnedTextFormat::Markdown
                                            ? QStringLiteral("markdown")
                                            : QStringLiteral("plain_text")},
        {QStringLiteral("scale_percent"), record.scalePercent},
        {QStringLiteral("opacity_percent"), record.opacityPercent},
        {QStringLiteral("click_through_opacity_percent"), record.clickThroughOpacityPercent},
        {QStringLiteral("quarter_turns"), record.quarterTurns},
        {QStringLiteral("image_transform"), transformToJson(record.imageTransform)},
        {QStringLiteral("hide_to_top_mode"), record.hideToTopMode},
        {QStringLiteral("hide_to_top_handle_geometry"),
         rectToJson(record.hideToTopHandleNativeGeometry)},
        {QStringLiteral("hide_to_top_accent_index"), record.hideToTopAccentIndex},
        {QStringLiteral("thumbnail_mode"), record.thumbnailMode},
        {QStringLiteral("animation_speed_percent"), record.animationSpeedPercent},
        {QStringLiteral("animation_playing"), record.animationPlaying},
        {QStringLiteral("click_through_mode"), record.clickThroughMode},
        {QStringLiteral("locked_mode"), record.lockedMode},
        {QStringLiteral("always_on_top"), record.alwaysOnTop},
        {QStringLiteral("show_border"), record.showBorder},
        {QStringLiteral("show_shadow"), record.showShadow},
        {QStringLiteral("transparent_layer_mode"),
         record.transparentLayerMode
             ? QJsonValue(transparentLayerModeToString(*record.transparentLayerMode))
             : QJsonValue()},
        {QStringLiteral("border_appearance"), borderAppearanceToJson(record.borderAppearance)},
        {QStringLiteral("checkerboard_enabled"),
         record.checkerboardEnabled ? QJsonValue(*record.checkerboardEnabled) : QJsonValue()},
        {QStringLiteral("quick_text_selection"),
         record.quickTextSelection ? QJsonValue(*record.quickTextSelection) : QJsonValue()},
        {QStringLiteral("recognition_visible"), record.recognitionVisible},
        {QStringLiteral("translation_visible"), record.translationVisible},
        {QStringLiteral("text_type"), record.textType == PinnedTextType::TranslationResults
                                          ? QStringLiteral("translation")
                                          : QStringLiteral("recognition")},
        {QStringLiteral("pre_thumbnail_geometry"), rectToJson(record.preThumbnailNativeGeometry)},
        {QStringLiteral("original_file_name"), record.originalFileName},
        {QStringLiteral("updated_utc"), record.updatedUtc.toUTC().toString(Qt::ISODateWithMs)},
        {QStringLiteral("creation_source"), static_cast<int>(record.creationSource)},
        {QStringLiteral("pin_source_identity"), record.sourceIdentity.key},
        {QStringLiteral("created_utc"), record.createdUtc.toUTC().toString(Qt::ISODateWithMs)},
        {QStringLiteral("last_closed_utc"),
         record.lastClosedUtc.toUTC().toString(Qt::ISODateWithMs)},
        {QStringLiteral("ignored"), record.ignored},
        {QStringLiteral("hidden"), record.hidden},
        {QStringLiteral("activity_sequence"), QString::number(record.activitySequence)},
        {QStringLiteral("preview_source_revision"), QString::number(previewSourceRevision)},
        {QStringLiteral("payloads"), payloads},
    };
}

// The descriptor that reloads a record's payload from disk: the stored one
// once the record has been demoted, otherwise one derived from the resident
// payload fields.
QJsonObject payloadsDescriptor(const StoredRecord& stored) {
    if (!stored.payloads.isEmpty())
        return stored.payloads;
    auto payloads = payloadsToJson(stored.record);
    if (!stored.migrationStem.isEmpty()) {
        payloads.insert(QStringLiteral("image"), stored.migrationStem + QStringLiteral(".png"));
        if (stored.record.animationSource)
            payloads.insert(QStringLiteral("animation"), stored.migrationStem +
                                                             QStringLiteral("_animation.") +
                                                             stored.record.animationSource->format);
    }
    return payloads;
}

void clearResidentPayload(PinnedWindowRecord* record) {
    record->image = {};
    record->animationSource.reset();
    record->originalFileBytes.clear();
    record->originalHtml.clear();
    record->originalText.clear();
    record->canvasSession.clear();
    record->recognitionResults.clear();
    record->textAnnotations.clear();
}

// Demotes a fully written record to its lazy form: the on-disk descriptor and the
// payload signature replace the resident payload data.
void demoteWrittenRecord(StoredRecord& stored, bool committed) {
    stored.payloads = payloadsDescriptor(stored);
    // The replacement may be readable while the old manifest still references
    // the unmasked source in the same directory. Keep file actions gated until commit.
    if (committed)
        stored.migrationStem.clear();
    clearResidentPayload(&stored.record);
    stored.preparedSource.reset();
}

qint64 retainedAnimationBytes(const PinnedWindowRecord& record) {
    if (!record.animationSource)
        return 0;
    const auto& source = *record.animationSource;
    qint64 bytes = source.encoded.size();
    if (source.firstFrame.constBits() != record.image.constBits())
        bytes += source.firstFrame.sizeInBytes();
    if (source.firstDisplayFrame.constBits() != record.image.constBits() &&
        source.firstDisplayFrame.constBits() != source.firstFrame.constBits())
        bytes += source.firstDisplayFrame.sizeInBytes();
    return bytes;
}

qint64 residentPayloadBytes(const StoredRecord& stored) {
    const auto& record = stored.record;
    return record.image.sizeInBytes() + record.originalFileBytes.size() +
           2 * record.originalHtml.size() + 2 * record.originalText.size() +
           record.canvasSession.size() + record.recognitionResults.size() +
           record.textAnnotations.size() + retainedAnimationBytes(record) +
           (stored.preparedSource ? stored.preparedSource->bytes().size() : 0);
}

StorageResult pendingPayloadLimitReached() {
    qCWarning(storageLog) << "Pinned-window pending payload limit reached";
    return StorageResult::failure(QCoreApplication::translate(
        "snow_shot::storage::ApplicationStorage",
        "Storage is busy or unavailable. Try again when current operations finish"));
}

void clearResidentImmutableSource(PinnedWindowRecord* record) {
    record->image = {};
    record->animationSource.reset();
    record->originalFileBytes.clear();
    record->originalHtml.clear();
    record->originalText.clear();
}

QByteArray jsonBytes(const QJsonObject& object) {
    QByteArray bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
    if (!bytes.endsWith('\n')) {
        bytes.append('\n');
    }
    return bytes;
}

bool writeBytes(const QString& path, const QByteArray& bytes) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        file.cancelWriting();
        return false;
    }
    return true;
}

bool writePayload(const QString& root, const StoredRecord& stored, const QString& compression) {
    const PinnedWindowRecord& record = stored.record;
    const QString directory = payloadDirectory(root, record.id);
    if (!QDir().mkpath(directory)) {
        return false;
    }
    if (record.animationSource) {
        if (!validAnimationSource(record.animationSource))
            return false;
        const auto payloads = payloadsDescriptor(stored);
        const auto previewName = payloads.value(QStringLiteral("image")).toString();
        const auto animationName = payloads.value(QStringLiteral("animation")).toString();
        const auto preview = encodeImage(record.animationSource->firstFrame, compression);
        if (!safeFileName(previewName) || !safeFileName(animationName) || preview.isEmpty() ||
            preview.size() > kMaximumImageBytes ||
            !writeBytes(QDir(directory).filePath(previewName), preview) ||
            !writeBytes(QDir(directory).filePath(animationName), record.animationSource->encoded))
            return false;
    } else if (stored.payloads.contains(QStringLiteral("animation"))) {
        // Metadata and mutable-document updates retain the committed immutable
        // animation. They must never recopy the external file or encode a frame.
        for (const auto& key : {QStringLiteral("image"), QStringLiteral("animation")}) {
            const auto fileName = stored.payloads.value(key).toString();
            if (!safeFileName(fileName) || !QFileInfo(QDir(directory).filePath(fileName)).isFile())
                return false;
        }
    } else if (record.sourceKind == PinnedWindowSourceKind::ImageData) {
        const auto name = payloadsDescriptor(stored).value(QStringLiteral("image")).toString();
        if (!safeFileName(name))
            return false;
        const QString sourcePath = QDir(directory).filePath(name);
        QByteArray encoded;
        if (stored.preparedSource.has_value()) {
            encoded = stored.preparedSource->bytes();
        } else if (!record.image.isNull()) {
            encoded = encodeImage(record.image, compression);
            if (encoded.isEmpty())
                return false;
        }
        if ((!encoded.isEmpty() &&
             (encoded.size() > kMaximumImageBytes || !writeBytes(sourcePath, encoded))) ||
            (encoded.isEmpty() && !QFileInfo::exists(sourcePath))) {
            return false;
        }
    } else if (record.sourceKind == PinnedWindowSourceKind::ClipboardImageFile) {
        const QString fileName = record.originalFileName.isEmpty()
                                     ? QFileInfo(record.originalFilePath).fileName()
                                     : record.originalFileName;
        const QString committedFileName = stored.payloads.value(QStringLiteral("image")).toString();
        if (!record.originalFileBytes.isEmpty()) {
            if (!safeFileName(fileName) ||
                !writeBytes(QDir(directory).filePath(fileName), record.originalFileBytes))
                return false;
        } else if (!record.originalFilePath.isEmpty() || !safeFileName(committedFileName) ||
                   !QFileInfo(QDir(directory).filePath(committedFileName)).isFile()) {
            if (!safeFileName(fileName) || !QFileInfo(record.originalFilePath).isFile()) {
                return false;
            }
            const QString destination = QDir(directory).filePath(fileName);
            if (QDir::cleanPath(record.originalFilePath) != QDir::cleanPath(destination)) {
                // Replacements may retain the original filename. Atomically
                // overwrite its private copy instead of reusing stale bytes.
                QFile source(record.originalFilePath);
                QSaveFile target(destination);
                if (!source.open(QIODevice::ReadOnly) || !target.open(QIODevice::WriteOnly)) {
                    return false;
                }
                while (!source.atEnd()) {
                    const QByteArray bytes = source.read(1024 * 1024);
                    if (bytes.isEmpty() || target.write(bytes) != bytes.size()) {
                        return false;
                    }
                }
                if (!target.commit()) {
                    return false;
                }
            }
        }
    }
    if (!record.originalHtml.isEmpty() &&
        !writeBytes(QDir(directory).filePath(QStringLiteral("original.html")),
                    record.originalHtml.toUtf8())) {
        return false;
    }
    if (!record.originalText.isEmpty() &&
        !writeBytes(QDir(directory).filePath(QStringLiteral("original.txt")),
                    record.originalText.toUtf8())) {
        return false;
    }
    const std::pair<const char*, const QByteArray*> blobs[] = {
        {"canvas_session.bin", &record.canvasSession},
        {"recognition_results.bin", &record.recognitionResults},
        {"text_annotations.bin", &record.textAnnotations},
    };
    for (const auto& blob : blobs) {
        if (blob.second->size() > kMaximumPayloadBytes ||
            (!blob.second->isEmpty() &&
             !writeBytes(QDir(directory).filePath(QString::fromLatin1(blob.first)),
                         *blob.second))) {
            return false;
        }
    }
    return true;
}

void pruneObsoletePayloadFiles(const QString& root, const StoredRecord& stored) {
    const QString directory = payloadDirectory(root, stored.record.id);
    const QJsonObject payloads = payloadsDescriptor(stored);
    QSet<QString> retainedFiles;
    for (auto it = payloads.begin(); it != payloads.end(); ++it) {
        if (it.key() != QStringLiteral("directory") && safeFileName(it.value().toString())) {
            retainedFiles.insert(it.value().toString());
        }
    }
    const QFileInfoList files =
        QDir(directory).entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& file : files) {
        if (!retainedFiles.contains(file.fileName()) && !QFile::remove(file.absoluteFilePath())) {
            qCWarning(storageLog) << "Failed to prune obsolete pinned-window payload"
                                  << file.absoluteFilePath();
        }
    }
}

bool readBlob(const QString& path, QByteArray* result) {
    if (result == nullptr) {
        return false;
    }
    QFile file(path);
    if (!file.exists()) {
        result->clear();
        return true;
    }
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaximumPayloadBytes) {
        return false;
    }
    *result = file.readAll();
    return result->size() == file.size();
}

bool validatePayloads(const QJsonObject& payloads, const QString& root, const QString& id,
                      PinnedWindowSourceKind sourceKind) {
    if (payloads.value(QStringLiteral("directory")).toString() != id) {
        return false;
    }
    const QString directory = payloadDirectory(root, id);
    for (auto it = payloads.begin(); it != payloads.end(); ++it) {
        const auto key = it.key();
        if (key == u"directory")
            continue;
        // An unknown payload may be required to interpret the image safely.
        if (key != u"image" && key != u"animation" && key != u"html" && key != u"text" &&
            key != u"canvas_session" && key != u"recognition_results" &&
            key != u"text_annotations" && key != u"result_style")
            return false;
        const QString fileName = it.value().toString();
        if (!safeFileName(fileName) || ((key == u"image" || key == u"animation") &&
                                        !QFileInfo(QDir(directory).filePath(fileName)).isFile())) {
            return false;
        }
    }
    if ((sourceKind == PinnedWindowSourceKind::ImageData ||
         sourceKind == PinnedWindowSourceKind::ClipboardImageFile) &&
        !payloads.value(QStringLiteral("image")).isString()) {
        return false;
    }
    return true;
}

bool validatePreviewPayloads(const QJsonObject& payloads, const QString& root, const QString& id,
                             PinnedWindowSourceKind sourceKind) {
    if (payloads.value(QStringLiteral("directory")).toString() != id) {
        return false;
    }
    const QString directory = payloadDirectory(root, id);
    const auto validFile = [&payloads, &directory](const QString& key, bool required) {
        const QJsonValue value = payloads.value(key);
        if (value.isUndefined()) {
            return !required;
        }
        const QString fileName = value.toString();
        return value.isString() && safeFileName(fileName) &&
               (!required || QFileInfo(QDir(directory).filePath(fileName)).isFile());
    };
    if (sourceKind == PinnedWindowSourceKind::ClipboardText) {
        return validFile(QStringLiteral("html"), false) && validFile(QStringLiteral("text"), false);
    }
    return validFile(QStringLiteral("image"), true);
}

bool decodeOriginalFile(const QByteArray& encoded, PinnedWindowRecord& record, bool sourceOnly,
                        const std::function<bool(qint64)>& allocationCheck,
                        const std::function<bool()>& cancelled = {}, QSize targetSize = {},
                        QSize* naturalSize = nullptr) {
    // APNG may have a separate poster and an animation's first frame may cover
    // only part of its canvas. Compose the first playback frame in both cases.
    QString error;
    const auto alreadyRetained = record.image.sizeInBytes();
    const std::function<bool(qint64)> animationAdmission =
        allocationCheck ? std::function<bool(qint64)>([&](qint64 bytes) {
            return allocationCheck(alreadyRetained + bytes);
        })
                        : std::function<bool(qint64)>();
    if (sourceOnly) {
        record.image =
            image_codec::decodeAnimationFirstFrame(encoded, &error, cancelled, animationAdmission);
    } else if (auto animation = image_codec::decodeAnimationSource(encoded, &error, cancelled,
                                                                   animationAdmission)) {
        record.image = animation->firstFrame;
        if (animation->isAnimated())
            record.animationSource = std::move(animation);
    }
    if (!error.isEmpty())
        return false;
    if (record.image.isNull()) {
        // The bytes determine the codec, including when the suffix is misleading.
        record.image = decodeImageBytes(encoded, snow::image::Format::unknown, allocationCheck,
                                        cancelled, sourceOnly, targetSize, naturalSize);
    }
    return !record.image.isNull() && record.image.sizeInBytes() <= kMaximumImageBytes;
}

std::optional<ScreenshotResultStyle> legacyStyle(const QString& directory,
                                                 const QJsonObject& payloads) {
    const auto name = payloads.value(QStringLiteral("result_style")).toString();
    QByteArray bytes;
    if (!safeFileName(name) || !readBlob(QDir(directory).filePath(name), &bytes))
        return std::nullopt;
    return pinned_window_storage::decodeLegacyPinnedStyle(bytes);
}

bool composeLegacyPin(PinnedWindowRecord& record, const ScreenshotResultStyle& style,
                      bool hasAnimationPayload, const std::function<bool(qint64)>& allocationCheck,
                      const std::function<bool()>& cancelled) {
    if (record.image.isNull())
        return false;
    // Explicit animation payloads already apply their stored crop in the decoder
    // and preview. Older file-only sources and text retain the full original.
    QRect crop;
    if (!hasAnimationPayload && record.sourceKind != PinnedWindowSourceKind::ImageData &&
        record.image.size() != record.canvasSourceRect.size().toSize()) {
        crop = record.canvasSourceRect.toAlignedRect();
        if (crop.isEmpty() || !record.image.rect().contains(crop))
            return false;
    }
    // The legacy mask and effects are in canvas units. The crop and raster are
    // in source pixels, even when the window has since been zoomed or rotated.
    const auto contentSize = crop.isEmpty() ? record.image.size() : crop.size();
    const qreal scale = contentSize.width() / record.canvasSourceRect.width();
    if (!std::isfinite(scale) || scale <= 0 || scale > 256)
        return false;
    const auto pixelStyle = ScreenshotResultCompositor::scaledStyle(style, scale);
    const auto layout = ScreenshotResultCompositor::layoutForContent(contentSize, pixelStyle);
    const auto size = layout.outputRect.size();
    if (!layout.isValid() || size.width() > kMaximumImageBytes / 4 / size.height() ||
        (allocationCheck &&
         !allocationCheck(record.image.sizeInBytes() + 12LL * size.width() * size.height())))
        return false;
    const auto compose = [&](const QImage& frame) {
        if (frame.isNull() || (cancelled && cancelled()))
            return QImage{};
        return ScreenshotResultCompositor::composeOnce(
            crop.isEmpty() ? frame : snowCanvasCopyImage(frame, crop), pixelStyle);
    };
    if (record.animationSource) {
        const auto retained = record.image.sizeInBytes() + retainedAnimationBytes(record);
        auto animation = image_codec::transformAnimationToApng(
            record.animationSource, size, compose, kMaximumImageBytes,
            [&](qint64 bytes) { return !allocationCheck || allocationCheck(retained + bytes); },
            cancelled);
        if (!validAnimationSource(animation))
            return false;
        record.animationSource = std::move(animation);
        record.animationCropRect = {};
        record.image = record.animationSource->firstFrame;
    } else {
        record.image = compose(record.image);
    }
    if (record.image.isNull() || record.image.size() != size)
        return false;
    record.sourceKind = PinnedWindowSourceKind::ImageData;
    record.originalFilePath.clear();
    record.originalFileName.clear();
    record.originalHtml.clear();
    record.originalText.clear();
    record.textStyle.reset();
    record.textFormat = PinnedTextFormat::PlainText;
    record.canvasSourceRect = record.canvasSourceRect.marginsAdded(
        screenshotSelectionEffectInsets(style.effectWidth(), style.effectOffset()));
    record.contentCanvasRect = record.surfaceCanvasRect;
    if (record.cropRect)
        record.cropRect->translate(layout.contentRect.topLeft());
    record.imageTransform = QImage::trueMatrix(record.imageTransform, size.width(), size.height());
    return true;
}

bool loadPayloads(const QString& root, QJsonObject& payloads, PinnedWindowRecord* record,
                  PinnedWindowRepository::LegacyTextRenderer renderText, bool sourceOnly,
                  const std::function<bool(qint64)>& allocationCheck,
                  const std::function<bool()>& cancelled = {}, QSize targetSize = {},
                  QSize* naturalSize = nullptr) {
    if ((cancelled && cancelled()) || record == nullptr ||
        !(sourceOnly ? validatePreviewPayloads(payloads, root, record->id, record->sourceKind)
                     : validatePayloads(payloads, root, record->id, record->sourceKind))) {
        return false;
    }
    const QString directory = payloadDirectory(root, record->id);
    std::optional<ScreenshotResultStyle> style;
    // Apply legacy masks at source resolution, before even a thumbnail can see the pixels.
    if (payloads.contains(QStringLiteral("result_style"))) {
        style = legacyStyle(directory, payloads);
        if (!style)
            return false;
        if (style->requiresComposition()) {
            targetSize = {};
        } else {
            // The file may have been unavailable when the manifest was parsed.
            // A verified plain source still uses its original decoder and file.
            payloads.remove(QStringLiteral("result_style"));
            style.reset();
        }
    }
    if ((!sourceOnly || record->sourceKind != PinnedWindowSourceKind::ClipboardText) &&
        payloads.contains(QStringLiteral("animation"))) {
        if (sourceOnly) {
            const auto previewName = payloads.value(QStringLiteral("image")).toString();
            if (record->image.isNull())
                record->image = decodeImage(QDir(directory).filePath(previewName), allocationCheck,
                                            cancelled, true, targetSize, naturalSize);
            if (record->image.isNull() || record->image.sizeInBytes() > kMaximumImageBytes)
                return false;
        }
        const auto sourceName = payloads.value(QStringLiteral("animation")).toString();
        const auto sourcePath = QDir(directory).filePath(sourceName);
        if (record->sourceKind == PinnedWindowSourceKind::ClipboardImageFile) {
            record->originalFileName = sourceName;
            record->originalFilePath = sourcePath;
        }
        if (!sourceOnly && !record->animationSource) {
            QFile file(sourcePath);
            const auto bytes = file.size();
            if (bytes <= 0 || bytes > kMaximumImageBytes ||
                (allocationCheck && !allocationCheck(bytes)) || (cancelled && cancelled()) ||
                !file.open(QIODevice::ReadOnly))
                return false;
            const auto encoded = file.read(bytes + 1);
            if (encoded.size() != bytes || (cancelled && cancelled()))
                return false;
            record->animationSource =
                image_codec::decodeAnimationSource(encoded, nullptr, cancelled, allocationCheck);
            if (!validAnimationSource(record->animationSource))
                return false;
            if (!record->animationCropRect.isEmpty() &&
                !QRect(QPoint(), record->animationSource->canvasSize)
                     .contains(record->animationCropRect))
                record->animationCropRect = {};
            if (!record->animationCropRect.isEmpty()) {
                const auto region = record->animationCropRect;
                auto cropped =
                    std::make_shared<ScreenshotAnimationSource>(*record->animationSource);
                cropped->sourceCropRect = region;
                cropped->canvasSize = region.size();
                cropped->firstFrame = cropped->firstFrame.copy(region);
                cropped->firstDisplayFrame =
                    record->animationSource->firstFrame.constBits() ==
                            record->animationSource->firstDisplayFrame.constBits()
                        ? cropped->firstFrame
                        : cropped->firstDisplayFrame.copy(region);
                record->animationSource = std::move(cropped);
                if (!validAnimationSource(record->animationSource))
                    return false;
            }
            record->image = record->animationSource->firstFrame;
        }
    } else if (record->sourceKind == PinnedWindowSourceKind::ImageData) {
        const QString fileName = payloads.value(QStringLiteral("image")).toString();
        if (record->image.isNull())
            record->image = decodeImage(QDir(directory).filePath(fileName), allocationCheck,
                                        cancelled, sourceOnly, targetSize, naturalSize);
        if (record->image.isNull() || record->image.sizeInBytes() > kMaximumImageBytes) {
            return false;
        }
    } else if (record->sourceKind == PinnedWindowSourceKind::ClipboardImageFile) {
        const QString fileName = payloads.value(QStringLiteral("image")).toString();
        const QString imagePath = QDir(directory).filePath(fileName);
        record->originalFileName = fileName;
        record->originalFilePath = imagePath;
        if ((!sourceOnly || record->image.isNull()) && !record->animationSource) {
            QFile file(imagePath);
            const auto bytes = file.size();
            if (bytes <= 0 || bytes > kMaximumImageBytes ||
                (allocationCheck && !allocationCheck(bytes + record->image.sizeInBytes())) ||
                (cancelled && cancelled()) || !file.open(QIODevice::ReadOnly))
                return false;
            const auto encoded = file.read(bytes + 1);
            if (encoded.size() != bytes || (cancelled && cancelled()))
                return false;
            if (!decodeOriginalFile(encoded, *record, sourceOnly, allocationCheck, cancelled,
                                    targetSize, naturalSize))
                return false;
        }
        if (record->image.isNull() || record->image.sizeInBytes() > kMaximumImageBytes)
            return false;
    }
    const auto readText = [&directory, &payloads, &cancelled](const QString& key, QString* target) {
        if (cancelled && cancelled())
            return false;
        if (!payloads.contains(key) || target == nullptr || !target->isEmpty()) {
            return true;
        }
        QFile file(QDir(directory).filePath(payloads.value(key).toString()));
        if (!file.exists()) {
            target->clear();
            return true;
        }
        if (!file.open(QIODevice::ReadOnly) || file.size() > kMaximumPayloadBytes) {
            return false;
        }
        const QByteArray bytes = file.readAll();
        if (bytes.size() != file.size() || (cancelled && cancelled())) {
            return false;
        }
        *target = QString::fromUtf8(bytes);
        return !cancelled || !cancelled();
    };
    if ((!sourceOnly || record->sourceKind == PinnedWindowSourceKind::ClipboardText) &&
        (!readText(QStringLiteral("html"), &record->originalHtml) ||
         !readText(QStringLiteral("text"), &record->originalText))) {
        return false;
    }
    if (style) {
        if (cancelled && cancelled())
            return false;
        if (record->sourceKind == PinnedWindowSourceKind::ClipboardText && renderText)
            record->image = renderText(*record, allocationCheck, cancelled);
        if (!composeLegacyPin(*record, *style, payloads.contains(QStringLiteral("animation")),
                              allocationCheck, cancelled))
            return false;
        if (naturalSize)
            *naturalSize = record->image.size();
    }
    if (sourceOnly) {
        return true;
    }
    const std::pair<const char*, QByteArray*> blobs[] = {
        {"canvas_session", &record->canvasSession},
        {"recognition_results", &record->recognitionResults},
        {"text_annotations", &record->textAnnotations},
    };
    for (const auto& blob : blobs) {
        const QString key = QString::fromLatin1(blob.first);
        if (blob.second->isEmpty() && payloads.contains(key) &&
            !readBlob(QDir(directory).filePath(payloads.value(key).toString()), blob.second)) {
            return false;
        }
    }
    return true;
}

bool parseRecord(const QJsonObject& object, const QString& root, PinnedWindowRecord* result,
                 QJsonObject* payloadsResult) {
    if (result == nullptr || !safeId(object.value(QStringLiteral("id")).toString())) {
        return false;
    }
    PinnedWindowRecord record;
    const auto textFormat = object.value(QStringLiteral("text_format"));
    if (!textFormat.isUndefined() && !textFormat.isString())
        return false;
    const auto formatName = textFormat.toString(QStringLiteral("plain_text"));
    if (formatName == QStringLiteral("markdown"))
        record.textFormat = PinnedTextFormat::Markdown;
    else if (formatName != QStringLiteral("plain_text"))
        return false;
    QRectF exactWindow;
    if (rectFFromJson(object.value(QStringLiteral("exact_initial_window_rect")), &exactWindow))
        record.exactInitialWindowSize = exactWindow.size();
    QRectF crop;
    if (rectFFromJson(object.value(QStringLiteral("crop_rect")), &crop) && !crop.isEmpty())
        record.cropRect = crop;
    static_cast<void>(rectFromJson(object.value(QStringLiteral("animation_crop_rect")),
                                   &record.animationCropRect));
    record.id = object.value(QStringLiteral("id")).toString();
    record.groupId = object.value(QStringLiteral("group_id")).toString();
    if (!textStyleFromJson(object.value(QStringLiteral("text_style")), &record.textStyle))
        return false;
    if (!placementFromJson(object.value(QStringLiteral("placement")), &record.placement) ||
        !placementFromJson(object.value(QStringLiteral("pre_thumbnail_placement")),
                           &record.preThumbnailPlacement, true) ||
        !placementFromJson(object.value(QStringLiteral("hide_to_top_placement")),
                           &record.hideToTopPlacement, true) ||
        !safeGroupId(record.groupId) ||
        !sourceKindFromString(object.value(QStringLiteral("source_kind")).toString(),
                              &record.sourceKind) ||
        !rectFFromJson(object.value(QStringLiteral("canvas_source_rect")),
                       &record.canvasSourceRect) ||
        !rectFFromJson(object.value(QStringLiteral("content_canvas_rect")),
                       &record.contentCanvasRect) ||
        !rectFFromJson(object.value(QStringLiteral("surface_canvas_rect")),
                       &record.surfaceCanvasRect) ||
        !rectFromJson(object.value(QStringLiteral("native_geometry")), &record.nativeGeometry) ||
        !sizeFromJson(object.value(QStringLiteral("initial_window_size")),
                      &record.initialWindowSize)) {
        return false;
    }
    double number = 0.0;
    if (!finiteNumber(object.value(QStringLiteral("first_creation_text_dpi")), 0.1, 20.0,
                      &record.firstCreationTextDpi) ||
        !finiteNumber(object.value(QStringLiteral("screen_dpi")), 0.1, 20.0, &record.screenDpi) ||
        !finiteNumber(object.value(QStringLiteral("scale_percent")), 1.0, 1000.0,
                      &record.scalePercent) ||
        !finiteNumber(object.value(QStringLiteral("opacity_percent")), 1.0, 100.0, &number)) {
        return false;
    }
    record.opacityPercent = qRound(number);
    const auto clickThroughOpacity = object.value(QStringLiteral("click_through_opacity_percent"));
    const int clickThroughPercent = clickThroughOpacity.toInt(-1);
    record.clickThroughOpacityPercent =
        clickThroughPercent >= 0 && clickThroughPercent <= 100 &&
                clickThroughOpacity.toDouble(-1) == clickThroughPercent
            ? clickThroughPercent
            : 50;
    record.quarterTurns = object.value(QStringLiteral("quarter_turns")).toInt(-1);
    if (record.quarterTurns < 0 || record.quarterTurns > 3 ||
        !transformFromJson(object.value(QStringLiteral("image_transform")),
                           &record.imageTransform)) {
        return false;
    }
    record.thumbnailMode = object.value(QStringLiteral("thumbnail_mode")).toBool();
    const auto animationSpeed = object.value(QStringLiteral("animation_speed_percent"));
    const int speedPercent = animationSpeed.toInt(100);
    record.animationSpeedPercent = speedPercent >= 10 && speedPercent <= 400 &&
                                           speedPercent % 10 == 0 &&
                                           animationSpeed.toDouble(100) == speedPercent
                                       ? speedPercent
                                       : 100;
    record.animationPlaying = object.value(QStringLiteral("animation_playing")).toBool(true);
    record.clickThroughMode = object.value(QStringLiteral("click_through_mode")).toBool(false);
    record.lockedMode = object.value(QStringLiteral("locked_mode")).toBool(false);
    // Pins saved before the preference existed must keep floating above
    // everything, which was their only behavior.
    record.alwaysOnTop = object.value(QStringLiteral("always_on_top")).toBool(true);
    // Pins saved before the preference existed always drew their rim, so a
    // missing key must restore with the border visible.
    record.showBorder = object.value(QStringLiteral("show_border")).toBool(true);
    // Older pins had no presentation shadow, independently of current defaults.
    record.showShadow = object.value(QStringLiteral("show_shadow")).toBool(false);
    record.transparentLayerMode = transparentLayerModeFromString(
        object.value(QStringLiteral("transparent_layer_mode")).toString());
    record.borderAppearance =
        borderAppearanceFromJson(object.value(QStringLiteral("border_appearance")));
    const QJsonValue checkerboard = object.value(QStringLiteral("checkerboard_enabled"));
    if (checkerboard.isBool()) {
        record.checkerboardEnabled = checkerboard.toBool();
    } else if (!checkerboard.isNull() && !checkerboard.isUndefined()) {
        return false;
    }
    if (object.value(QStringLiteral("border_appearance"))
            .toObject()
            .contains(QStringLiteral("geometry")) &&
        !record.borderAppearance)
        return false;
    const auto accentValue = object.value(QStringLiteral("hide_to_top_accent_index"));
    const int accent = accentValue.toInt(-1);
    record.hideToTopAccentIndex =
        accent >= 0 && accent < 13 && accentValue.toDouble(-1) == accent ? accent : -1;
    record.hideToTopMode = object.value(QStringLiteral("hide_to_top_mode")).toBool(false);
    if (!optionalRectFromJson(object.value(QStringLiteral("hide_to_top_handle_geometry")),
                              &record.hideToTopHandleNativeGeometry) ||
        record.hideToTopHandleNativeGeometry.isEmpty() || record.hideToTopAccentIndex < 0 ||
        record.thumbnailMode) {
        record.hideToTopMode = false;
        record.hideToTopHandleNativeGeometry = {};
    }
    if (record.thumbnailMode || record.hideToTopMode) {
        record.clickThroughMode = false;
        record.lockedMode = false;
    }
    const QJsonValue quickTextSelection = object.value(QStringLiteral("quick_text_selection"));
    if (quickTextSelection.isBool())
        record.quickTextSelection = quickTextSelection.toBool();
    record.recognitionVisible = object.value(QStringLiteral("recognition_visible")).toBool(false);
    record.translationVisible = object.value(QStringLiteral("translation_visible")).toBool(false);
    const QJsonValue textType = object.value(QStringLiteral("text_type"));
    record.textType = textType == QJsonValue(QStringLiteral("translation")) ||
                              (textType.isUndefined() && record.translationVisible)
                          ? PinnedTextType::TranslationResults
                          : PinnedTextType::RecognitionResults;
    if (record.thumbnailMode &&
        !rectFromJson(object.value(QStringLiteral("pre_thumbnail_geometry")),
                      &record.preThumbnailNativeGeometry)) {
        return false;
    }
    record.screenName = object.value(QStringLiteral("screen_name")).toString();
    record.screenSerial = object.value(QStringLiteral("screen_serial")).toString();
    if (!object.value(QStringLiteral("screen_logical_geometry")).isUndefined() &&
        !optionalRectFromJson(object.value(QStringLiteral("screen_logical_geometry")),
                              &record.screenLogicalGeometry)) {
        return false;
    }
    if (!object.value(QStringLiteral("screen_window_geometry")).isUndefined() &&
        !optionalRectFromJson(object.value(QStringLiteral("screen_window_geometry")),
                              &record.screenWindowGeometry)) {
        return false;
    }
    record.originalFileName = object.value(QStringLiteral("original_file_name")).toString();
    record.sourceIdentity.key = object.value(QStringLiteral("pin_source_identity")).toString();
    record.updatedUtc = QDateTime::fromString(
        object.value(QStringLiteral("updated_utc")).toString(), Qt::ISODateWithMs);
    if (!record.updatedUtc.isValid() || !object.value(QStringLiteral("payloads")).isObject()) {
        return false;
    }
    record.createdUtc = QDateTime::fromString(
        object.value(QStringLiteral("created_utc")).toString(), Qt::ISODateWithMs);
    if (!record.createdUtc.isValid())
        record.createdUtc = record.updatedUtc;
    record.lastClosedUtc = QDateTime::fromString(
        object.value(QStringLiteral("last_closed_utc")).toString(), Qt::ISODateWithMs);
    record.ignored = object.value(QStringLiteral("ignored")).toBool(false);
    record.hidden = !record.ignored && object.value(QStringLiteral("hidden")).toBool(false);
    if (record.ignored && !record.lastClosedUtc.isValid())
        record.lastClosedUtc = record.updatedUtc;
    record.activitySequence =
        object.value(QStringLiteral("activity_sequence")).toString().toULongLong();
    const int source = object.value(QStringLiteral("creation_source")).toInt(0);
    if (source >= 0 && source <= static_cast<int>(PinnedWindowCreationSource::SelectedFiles))
        record.creationSource = static_cast<PinnedWindowCreationSource>(source);
    QJsonObject payloads = object.value(QStringLiteral("payloads")).toObject();
    // Older editable pins saved full capture images for sampling outside the crop.
    // The cropped image is now the only background and sampling source.
    payloads.remove(QStringLiteral("canvas_sampling"));
    if (!validatePayloads(payloads, root, record.id, record.sourceKind)) {
        return false;
    }
    const QString directory = payloadDirectory(root, record.id);
    if (payloads.contains(QStringLiteral("result_style"))) {
        const auto style = legacyStyle(directory, payloads);
        // Only a verified empty style can be discarded. Keep unresolved descriptors
        // across index rewrites so a later read can retry without exposing raw pixels.
        if (style && !style->requiresComposition())
            payloads.remove(QStringLiteral("result_style"));
    }
    for (auto it = payloads.begin(); it != payloads.end();) {
        if (it.key() != QStringLiteral("directory") && it.key() != QStringLiteral("image") &&
            it.key() != QStringLiteral("result_style") &&
            !QFileInfo(QDir(directory).filePath(it.value().toString())).isFile()) {
            it = payloads.erase(it);
        } else {
            ++it;
        }
    }
    if (record.sourceKind == PinnedWindowSourceKind::ClipboardImageFile) {
        record.originalFileName =
            payloads
                .value(payloads.contains(QStringLiteral("animation")) ? QStringLiteral("animation")
                                                                      : QStringLiteral("image"))
                .toString();
    }
    if (payloadsResult != nullptr) {
        *payloadsResult = payloads;
    }
    *result = std::move(record);
    return true;
}

bool snapshotToDisk(const QString& root, const Snapshot& snapshot,
                    QHash<QString, quint64>* committedPayloadRevisions,
                    QHash<QString, quint64>* writtenPayloadRevisions,
                    QSet<QString>* changedPayloadIds,
                    const std::function<void(PinnedWindowOperation)>& observed) {
    if (committedPayloadRevisions == nullptr || writtenPayloadRevisions == nullptr ||
        changedPayloadIds == nullptr ||
        !QDir().mkpath(QDir(root).filePath(QStringLiteral("pins")))) {
        return false;
    }
    for (const StoredRecord& stored : snapshot.records) {
        if (committedPayloadRevisions->value(stored.record.id, 0) != stored.payloadRevision) {
            changedPayloadIds->insert(stored.record.id);
        }
        if (writtenPayloadRevisions->value(stored.record.id, 0) != stored.payloadRevision) {
            // Remember partially written directories so a later successful
            // manifest removal also reclaims their files.
            if (!writtenPayloadRevisions->contains(stored.record.id))
                writtenPayloadRevisions->insert(stored.record.id, 0);
            if (!writePayload(root, stored, snapshot.compressionLevel))
                return false;
            // Every payload file for this revision is available for lazy reload.
            // The manifest can fail independently without requiring resident copies.
            writtenPayloadRevisions->insert(stored.record.id, stored.payloadRevision);
        }
    }
    QJsonArray groups;
    for (const auto& group : snapshot.groups) {
        groups.push_back(groupToJson(group));
    }
    QJsonArray records;
    for (const auto& stored : snapshot.records) {
        records.push_back(
            recordToJson(stored.record, payloadsDescriptor(stored), stored.previewSourceRevision));
    }
    QJsonObject stackingOrders;
    for (auto it = snapshot.stackingOrders.cbegin(); it != snapshot.stackingOrders.cend(); ++it)
        stackingOrders.insert(it.key(), QJsonArray::fromStringList(it.value()));
    const QByteArray bytes = jsonBytes(QJsonObject{
        {QStringLiteral("format_version"), kFormatVersion},
        {QStringLiteral("active_group_id"), snapshot.activeGroupId},
        {QStringLiteral("next_hide_to_top_accent"), snapshot.nextHideToTopAccent},
        {QStringLiteral("next_preview_source_revision"),
         QString::number(snapshot.nextPreviewSourceRevision)},
        {QStringLiteral("groups"), groups},
        {QStringLiteral("stacking_order"), stackingOrders},
        {QStringLiteral("records"), records},
    });
    if (!writeBytes(QDir(root).filePath(QString::fromLatin1(kManifestName)), bytes)) {
        return false;
    }
    if (observed)
        observed(PinnedWindowOperation::ManifestWrite);
    for (const StoredRecord& stored : snapshot.records) {
        if (changedPayloadIds->contains(stored.record.id)) {
            pruneObsoletePayloadFiles(root, stored);
        }
    }
    QSet<QString> retainedIds;
    for (const auto& stored : snapshot.records) {
        retainedIds.insert(stored.record.id);
        committedPayloadRevisions->insert(stored.record.id, stored.payloadRevision);
    }
    for (auto it = writtenPayloadRevisions->begin(); it != writtenPayloadRevisions->end();) {
        if (retainedIds.contains(it.key())) {
            ++it;
            continue;
        }
        const QString obsoleteDirectory = payloadDirectory(root, it.key());
        if (QDir(obsoleteDirectory).removeRecursively() || !QFileInfo::exists(obsoleteDirectory)) {
            committedPayloadRevisions->remove(it.key());
            it = writtenPayloadRevisions->erase(it);
        } else {
            ++it;
        }
    }
    return true;
}

} // namespace

struct PinnedWindowRepository::Impl final {
    struct CachedPayloadBytes {
        quint64 revision = 0;
        qint64 bytes = 0;
    };
    QString root;
    PinnedWindowPolicy policy;
    QString compressionLevel = QStringLiteral("medium");
    std::function<void()> changed;
    QSet<QString> restoringIds;
    QHash<QString, QPair<QDateTime, quint64>> pendingCloses;
    struct PendingCreation final {
        QDateTime createdUtc;
        quint64 activitySequence = 0;
        QString groupId = QStringLiteral("default");
        bool desiredHidden = false;
        bool membershipPresented = false;
    };
    QHash<QString, PendingCreation> pendingCreations;
    quint64 nextActivitySequence = 0;

    PinnedWindowSummary summarizePendingLocked(const QString& id,
                                               const PendingCreation& pending) const {
        const auto closed = pendingCloses.value(id);
        const bool ignored = closed.first.isValid();
        return {id,
                pending.groupId,
                pending.createdUtc,
                PinnedWindowCreationSource::Other,
                pending.createdUtc,
                closed.first,
                ignored,
                ignored ? closed.second : pending.activitySequence,
                !ignored && pending.desiredHidden,
                true};
    }

    void initializeLifecycleLocked(PinnedWindowRecord& record) {
        const auto creation = pendingCreations.take(record.id);
        if (creation.createdUtc.isValid()) {
            record.createdUtc = creation.createdUtc;
            record.activitySequence = creation.activitySequence;
            record.groupId = creation.groupId;
            record.hidden = creation.desiredHidden;
        } else {
            if (!record.createdUtc.isValid())
                record.createdUtc = record.updatedUtc;
            record.activitySequence = ++nextActivitySequence;
        }
        const auto closed = pendingCloses.take(record.id);
        if (closed.first.isValid()) {
            record.ignored = true;
            record.hidden = false;
            record.lastClosedUtc = closed.first;
            record.activitySequence = closed.second;
        }
    }

    bool writeAvailable = false;
    int debounceMilliseconds = 1000;
    mutable std::mutex mutex;
    // File revisions and deletion are serialized with payload reads, independently
    // of metadata updates on the UI thread. Acquire this before mutex when both
    // are needed; the writer releases mutex before waiting for this lease.
    mutable std::shared_mutex payloadMutex;
    std::function<void(PinnedWindowOperation)> operationObserved;

    void observe(PinnedWindowOperation operation) const {
        if (operationObserved)
            operationObserved(operation);
    }
    PayloadSignature sourceSignature(const PinnedWindowRecord& record,
                                     bool reuseExistingAnimation = false) const {
        std::optional<size_t> animationHash;
        if (reuseExistingAnimation && record.animationSource) {
            std::lock_guard locker(mutex);
            const auto existing = records.constFind(record.id);
            if (existing != records.cend() &&
                existing->animationOwner.lock() == record.animationSource)
                animationHash = existing->signature.animationHash;
        }
        // Full source inspection only occurs for a newly admitted immutable
        // owner. Keep diagnostics outside the metadata lock, as with reads.
        if (record.animationSource && !animationHash)
            observe(PinnedWindowOperation::AnimationSourceHash);
        return payloadSignature(record, animationHash);
    }
    QString error;
    QHash<QString, StoredRecord> records;
    PinnedWindowStackingOrder stacking;
    quint64 stackingRevisionBase = 0;
    bool notifyWriteCompletion = false;
    QVector<PinnedWindowGroup> groups{defaultGroup()};
    QString activeGroupId = QString::fromLatin1(kDefaultGroupId);
    int nextHideToTopAccent = 0;
    quint64 revision = 0;
    quint64 attemptCount = 0;
    // Group counts do not depend on geometry, opacity, or mutable source payloads.
    quint64 membershipRevision = 0;
    quint64 visibilityRevision = 0;
    bool dirty = false;
    snow_shot::runtime::RuntimeActivityLease writeActivity;
    std::chrono::steady_clock::time_point dirtySince;
    bool flushRequested = false;
    bool stopping = false;
    bool activeWrite = false;
    std::condition_variable condition;
    std::thread writer;
    QHash<QString, quint64> committedPayloadRevisions;
    QHash<QString, quint64> writtenPayloadRevisions;
    qint64 pendingPayloadBytes = 0;
    QCache<QString, CachedPayloadBytes> payloadSizeCache{512};
    quint64 nextPayloadRevision = 1;
    quint64 nextPreviewSourceRevision = 1;

    bool canRetainPayloadLocked(const StoredRecord& stored) const {
        const auto existing = records.constFind(stored.record.id);
        const qint64 previous = existing == records.cend() ? 0 : residentPayloadBytes(*existing);
        const qint64 incoming = residentPayloadBytes(stored);
        const qint64 other = pendingPayloadBytes - previous;
        // Admit a single large record and always allow an update that reduces the backlog.
        return incoming <= previous || other == 0 ||
               incoming <= kMaximumPendingPayloadBytes - other;
    }

    void insertRecordLocked(const QString& id, StoredRecord stored) {
        stacking.add(id, stored.record.groupId);
        if (stored.record.animationSource)
            stored.animationOwner = stored.record.animationSource;
        const auto existing = records.constFind(id);
        if (existing != records.cend())
            pendingPayloadBytes -= residentPayloadBytes(*existing);
        pendingPayloadBytes += residentPayloadBytes(stored);
        records.insert(id, std::move(stored));
        if (pendingPayloadBytes >= kResidentPayloadWriteThreshold)
            flushRequested = true;
    }

    QHash<QString, StoredRecord>::iterator
    removeRecordLocked(QHash<QString, StoredRecord>::iterator record) {
        stacking.remove(record.key());
        pendingPayloadBytes -= residentPayloadBytes(*record);
        return records.erase(record);
    }

    bool removeRecordLocked(const QString& id) {
        stacking.remove(id);
        const auto record = records.find(id);
        if (record == records.end())
            return false;
        removeRecordLocked(record);
        return true;
    }

    std::optional<PinnedWindowSummary> summaryLocked(const QString& id) const {
        const auto record = records.constFind(id);
        if (record != records.cend())
            return summarizeRecord(record->record);
        const auto pending = pendingCreations.constFind(id);
        if (pending != pendingCreations.cend())
            return summarizePendingLocked(id, pending.value());
        return std::nullopt;
    }

    bool markClosedLocked(const QString& id, const QDateTime& closedUtc) {
        bool membershipChanged = false;
        if (!policy.enabled) {
            membershipChanged = true;
            pendingCloses.remove(id);
            pendingCreations.remove(id);
            removeRecordLocked(id);
        } else {
            const quint64 sequence = ++nextActivitySequence;
            auto it = records.find(id);
            if (it == records.end() && pendingCreations.contains(id)) {
                membershipChanged = !pendingCloses.contains(id);
                pendingCloses.insert(id, {closedUtc, sequence});
                auto& creation = pendingCreations[id];
                if (creation.desiredHidden) {
                    creation.desiredHidden = false;
                    ++visibilityRevision;
                }
            } else if (it != records.end()) {
                membershipChanged = !it->record.ignored;
                it->record.ignored = true;
                if (it->record.hidden) {
                    it->record.hidden = false;
                    ++visibilityRevision;
                }
                it->record.lastClosedUtc = closedUtc;
                it->record.activitySequence = sequence;
            }
        }
        return membershipChanged;
    }

    bool revealHiddenGroupsLocked(const QSet<QString>& affectedGroups) {
        bool changedVisibility = false;
        for (auto& stored : records) {
            auto& record = stored.record;
            if (!record.ignored && record.hidden && affectedGroups.contains(record.groupId)) {
                record.hidden = false;
                changedVisibility = true;
            }
        }
        for (auto it = pendingCreations.begin(); it != pendingCreations.end(); ++it) {
            if (!pendingCloses.contains(it.key()) && it->desiredHidden &&
                affectedGroups.contains(it->groupId)) {
                it->desiredHidden = false;
                changedVisibility = true;
            }
        }
        if (changedVisibility)
            ++visibilityRevision;
        return changedVisibility;
    }

    // The access lock keeps UI mutations serialized during preparation. Hold the
    // metadata lock only to identify deferred migrations, never to hash an animation.
    using MigrationSignatures = QHash<QString, PayloadSignature>;
    MigrationSignatures prepareMigrations(std::span<const PinnedWindowRecord> updates) const {
        QVector<const PinnedWindowRecord*> deferred;
        {
            std::lock_guard lock(mutex);
            for (const auto& record : updates) {
                const auto existing = records.constFind(record.id);
                if (existing != records.cend() &&
                    existing->payloads.contains(QStringLiteral("result_style")))
                    deferred.append(&record);
            }
        }
        MigrationSignatures signatures;
        for (const auto* record : std::as_const(deferred))
            signatures.insert(record->id, payloadSignature(*record));
        return signatures;
    }

    // A composed image replaces the old pixels and mask together. The caller
    // publishes only after all other metadata in its operation is consistent.
    StorageResult admitComposedSourceLocked(const StoredRecord& current, PinnedWindowRecord record,
                                            const PayloadSignature& signature) {
        if (record.sourceKind != PinnedWindowSourceKind::ImageData || record.image.isNull() ||
            (record.animationSource && !validAnimationSource(record.animationSource)))
            return StorageResult::failure(
                QStringLiteral("Pinned-window composed source is invalid"));
        record.groupId = current.record.groupId;
        preserveLifecycle(record, current.record);
        const QString id = record.id;
        StoredRecord migrated{std::move(record), 0, {}, signature};
        migrated.migrationStem = current.replacementStem();
        migrated.previewSourceRevision = current.previewSourceRevision;
        if (!canRetainPayloadLocked(migrated))
            return pendingPayloadLimitReached();
        migrated.payloadRevision = ++nextPayloadRevision;
        insertRecordLocked(id, std::move(migrated));
        return StorageResult::ok();
    }

    StorageResult updateStateLocked(PinnedWindowRecord record,
                                    const MigrationSignatures& migrations);

    Snapshot snapshotLocked() const {
        Snapshot snapshot;
        snapshot.notifyCompletion = notifyWriteCompletion;
        snapshot.stackingOrders = stacking.orders();
        snapshot.groups = groups;
        snapshot.activeGroupId = activeGroupId;
        snapshot.nextHideToTopAccent = nextHideToTopAccent;
        snapshot.records.reserve(records.size());
        for (const auto& stored : records) {
            snapshot.records.push_back(stored);
        }
        snapshot.revision = revision;
        snapshot.nextPreviewSourceRevision = nextPreviewSourceRevision;
        snapshot.compressionLevel = compressionLevel;
        return snapshot;
    }

    void markDirtyLocked(bool membershipChanged = false, bool notifyChanged = true) {
        notifyWriteCompletion |= notifyChanged;
        ++revision;
        if (membershipChanged)
            ++membershipRevision;
        if (!dirty) {
            writeActivity = snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
            dirtySince = std::chrono::steady_clock::now();
        }
        dirty = true;
        condition.notify_one();
        if (changed && notifyChanged)
            changed();
    }
};

PinnedWindowRepository::PinnedWindowRepository(
    QString configurationDirectory, bool writeAvailable, int debounceMilliseconds,
    std::function<void(PinnedWindowOperation)> operationObserved)
    : m_impl(std::make_shared<Impl>()) {
    m_impl->operationObserved = std::move(operationObserved);
    m_impl->root = QDir(configurationDirectory)
                       .filePath(QString::fromLatin1(pinned_window_storage::kDirectoryName));
    m_impl->writeAvailable = writeAvailable && !configurationDirectory.isEmpty();
    m_impl->debounceMilliseconds = std::clamp(debounceMilliseconds, 0, 30000);
    if (!configurationDirectory.isEmpty()) {
        QDir().mkpath(m_impl->root);
    }

    const QString manifestPath = QDir(m_impl->root).filePath(QString::fromLatin1(kManifestName));
    QFile manifest(manifestPath);
    if (!configurationDirectory.isEmpty() && manifest.exists()) {
        QJsonParseError parseError;
        if (!manifest.open(QIODevice::ReadOnly)) {
            m_impl->error = QStringLiteral("Pinned-window index could not be read");
        } else {
            const QJsonDocument document = QJsonDocument::fromJson(manifest.readAll(), &parseError);
            const QJsonObject object = document.object();
            if (parseError.error != QJsonParseError::NoError || !document.isObject() ||
                object.value(QStringLiteral("format_version")).toInt() != kFormatVersion) {
                m_impl->error = QStringLiteral("Pinned-window index is malformed or unsupported");
                preserveInvalidIndex(manifestPath);
            } else {
                bool validNextPreviewRevision = false;
                const quint64 nextPreviewRevision =
                    object.value(QStringLiteral("next_preview_source_revision"))
                        .toString()
                        .toULongLong(&validNextPreviewRevision);
                if (validNextPreviewRevision)
                    m_impl->nextPreviewSourceRevision =
                        std::max(m_impl->nextPreviewSourceRevision, nextPreviewRevision);
                const QJsonArray groups = object.value(QStringLiteral("groups")).toArray();
                for (const QJsonValue& value : groups) {
                    if (!value.isObject() || m_impl->groups.size() >= kMaximumGroups) {
                        continue;
                    }
                    const QJsonObject groupObject = value.toObject();
                    PinnedWindowGroup group;
                    group.id = groupObject.value(QStringLiteral("id")).toString().trimmed();
                    group.name = groupObject.value(QStringLiteral("name")).toString().trimmed();
                    if (!safeGroupId(group.id) ||
                        group.id == QString::fromLatin1(kDefaultGroupId) || group.name.isEmpty() ||
                        group.name.size() > 16 || groupNameInUse(m_impl->groups, group.name) ||
                        std::any_of(
                            m_impl->groups.cbegin(), m_impl->groups.cend(),
                            [&group](const auto& existing) { return existing.id == group.id; })) {
                        continue;
                    }
                    group.builtIn = false;
                    m_impl->groups.push_back(std::move(group));
                }
                const int nextAccent =
                    object.value(QStringLiteral("next_hide_to_top_accent")).toInt(0);
                m_impl->nextHideToTopAccent = nextAccent >= 0 && nextAccent < 13 ? nextAccent : 0;
                const QString active = object.value(QStringLiteral("active_group_id")).toString();
                if (std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                                [&active](const auto& group) { return group.id == active; })) {
                    m_impl->activeGroupId = active;
                }
                const QJsonArray records = object.value(QStringLiteral("records")).toArray();
                for (const QJsonValue& value : records) {
                    if (!value.isObject()) {
                        continue;
                    }
                    PinnedWindowRecord record;
                    QJsonObject payloads;
                    const QJsonObject recordObject = value.toObject();
                    if (!parseRecord(recordObject, m_impl->root, &record, &payloads) ||
                        !std::any_of(
                            m_impl->groups.cbegin(), m_impl->groups.cend(),
                            [&record](const auto& group) { return group.id == record.groupId; })) {
                        continue;
                    }
                    m_impl->nextActivitySequence =
                        std::max(m_impl->nextActivitySequence, record.activitySequence);
                    const QString id = record.id;
                    const PayloadSignature signature = payloadSignature(record);
                    bool validPreviewRevision = false;
                    quint64 previewRevision =
                        recordObject.value(QStringLiteral("preview_source_revision"))
                            .toString()
                            .toULongLong(&validPreviewRevision);
                    const bool needsComposition = payloads.contains(QStringLiteral("result_style"));
                    const bool removedStyle =
                        !needsComposition && recordObject.value(QStringLiteral("payloads"))
                                                 .toObject()
                                                 .contains(QStringLiteral("result_style"));
                    if (!validPreviewRevision || previewRevision == 0 || needsComposition)
                        previewRevision = ++m_impl->nextPreviewSourceRevision;
                    m_impl->nextPreviewSourceRevision =
                        std::max(m_impl->nextPreviewSourceRevision, previewRevision);
                    m_impl->insertRecordLocked(id, StoredRecord{std::move(record),
                                                                1,
                                                                std::move(payloads),
                                                                signature,
                                                                {},
                                                                previewRevision});
                    // The plain image already exists. Only commit its cleaned descriptor
                    // and let the normal post-commit pruning remove the obsolete style.
                    m_impl->committedPayloadRevisions.insert(id, removedStyle ? 0 : 1);
                    m_impl->writtenPayloadRevisions.insert(id, 1);
                    if (removedStyle && m_impl->writeAvailable)
                        m_impl->markDirtyLocked(false, false);
                }
                // Old manifests restored oldest saves first and raised each window. Keep
                // that deterministic fallback, independently of all future state saves.
                QVector<PinnedWindowSummary> legacy;
                legacy.reserve(m_impl->records.size());
                for (const auto& stored : m_impl->records)
                    legacy.append(summarizeRecord(stored.record));
                std::sort(legacy.begin(), legacy.end(), [](const auto& a, const auto& b) {
                    return a.updatedUtc == b.updatedUtc ? a.id > b.id : a.updatedUtc > b.updatedUtc;
                });
                const auto savedOrders = object.value(QStringLiteral("stacking_order")).toObject();
                QHash<QString, QStringList> orders;
                for (auto it = savedOrders.begin(); it != savedOrders.end(); ++it)
                    for (const auto& value : it.value().toArray())
                        if (value.isString())
                            orders[it.key()].append(value.toString());
                for (const auto& summary : legacy)
                    orders[summary.groupId].append(summary.id);
                for (auto it = orders.cbegin(); it != orders.cend(); ++it)
                    static_cast<void>(m_impl->stacking.observe(it.key(), it.value()));
            }
        }
    }

    if (m_impl->writeAvailable) {
        m_impl->writer = std::thread([impl = m_impl.get()]() {
            snow_shot::platform::applyApplicationQoSToCurrentThread();
            std::unique_lock lock(impl->mutex);
            int retryMilliseconds = 0;
            for (;;) {
                if (impl->stopping && !impl->dirty && !impl->activeWrite) {
                    break;
                }
                if (!impl->dirty) {
                    impl->condition.wait(lock, [impl]() { return impl->stopping || impl->dirty; });
                    continue;
                }
                if (!impl->flushRequested && impl->debounceMilliseconds > 0) {
                    // A batch has a fixed deadline. New state changes must not keep
                    // an earlier image payload resident indefinitely.
                    const auto deadline =
                        impl->dirtySince + std::chrono::milliseconds(impl->debounceMilliseconds);
                    if (impl->condition.wait_until(lock, deadline, [impl]() {
                            return impl->stopping || impl->flushRequested || !impl->dirty;
                        })) {
                        continue;
                    }
                }
                Snapshot snapshot = impl->snapshotLocked();
                impl->notifyWriteCompletion = false;
                impl->activeWrite = true;
                lock.unlock();
                std::sort(snapshot.records.begin(), snapshot.records.end(),
                          [](const auto& first, const auto& second) {
                              return first.record.id < second.record.id;
                          });
                std::unique_lock payloadLease(impl->payloadMutex);
                impl->observe(PinnedWindowOperation::PayloadWrite);
                QSet<QString> changedPayloadIds;
                const bool success = snapshotToDisk(
                    impl->root, snapshot, &impl->committedPayloadRevisions,
                    &impl->writtenPayloadRevisions, &changedPayloadIds, impl->operationObserved);
                lock.lock();
                for (const QString& id : std::as_const(changedPayloadIds))
                    impl->payloadSizeCache.remove(id);
                // Reclaim complete payload revisions even when a later payload or
                // the manifest fails. Never demote a newer in-memory revision.
                for (auto it = impl->records.begin(); it != impl->records.end(); ++it) {
                    if (impl->writtenPayloadRevisions.value(it.key(), 0) == it->payloadRevision) {
                        impl->pendingPayloadBytes -= residentPayloadBytes(*it);
                        demoteWrittenRecord(*it, success);
                    }
                }
                // Snapshots share the original buffers. Release those references
                // before a failed write enters its retry backoff.
                lock.unlock();
                snapshot.records.clear();
                lock.lock();
                impl->activeWrite = false;
                ++impl->attemptCount;
                payloadLease.unlock();
                const QString previousError = impl->error;
                if (success) {
                    retryMilliseconds = 0;
                    impl->error.clear();
                    if (impl->revision == snapshot.revision) {
                        impl->dirty = false;
                        impl->flushRequested = false;
                        impl->writeActivity = {};
                    } else {
                        impl->dirtySince = std::chrono::steady_clock::now();
                    }
                } else {
                    impl->error = QStringLiteral("Pinned-window index could not be saved");
                    if (impl->error != previousError)
                        qCWarning(storageLog) << impl->error << "root:" << impl->root;
                    if (impl->stopping) {
                        impl->dirty = false;
                        impl->flushRequested = false;
                        impl->writeActivity = {};
                        impl->condition.notify_all();
                        break;
                    }
                    retryMilliseconds =
                        retryMilliseconds == 0 ? 100 : std::min(retryMilliseconds * 5, 30000);
                    impl->flushRequested = false;
                    impl->condition.wait_for(
                        lock, std::chrono::milliseconds(retryMilliseconds),
                        [impl]() { return impl->stopping || impl->flushRequested; });
                }
                if (impl->changed && (snapshot.notifyCompletion || impl->error != previousError))
                    impl->changed();
                impl->condition.notify_all();
            }
            impl->condition.notify_all();
        });
    }
}

PinnedWindowRepository::~PinnedWindowRepository() {
    if (m_impl == nullptr) {
        return;
    }
    static_cast<void>(flush());
    {
        std::lock_guard lock(m_impl->mutex);
        m_impl->stopping = true;
        m_impl->flushRequested = true;
        m_impl->condition.notify_all();
    }
    if (m_impl->writer.joinable()) {
        m_impl->writer.join();
    }
}

void PinnedWindowRepository::setLegacyTextRenderer(LegacyTextRenderer renderer) {
    std::lock_guard access(m_accessMutex);
    m_legacyTextRenderer = renderer;
}

std::optional<PinnedWindowRecord>
PinnedWindowRepository::loadRecord(const QString& id, std::function<bool(qint64)> allocationCheck,
                                   std::function<bool()> cancelled) const {
    if (cancelled && cancelled())
        return std::nullopt;
    std::shared_ptr<Impl> impl;
    {
        std::lock_guard access(m_accessMutex);
        if (m_suspended)
            return std::nullopt;
        impl = m_impl;
    }
    if (impl == nullptr || !safeId(id)) {
        return std::nullopt;
    }
    impl->observe(PinnedWindowOperation::PayloadReadAdmission);
    std::shared_lock payloadLease(impl->payloadMutex);
    StoredRecord stored;
    LegacyTextRenderer renderText;
    {
        std::lock_guard access(m_accessMutex);
        if (m_suspended || m_impl != impl)
            return std::nullopt;
        renderText = m_legacyTextRenderer;
        std::lock_guard locker(impl->mutex);
        const auto found = impl->records.constFind(id);
        if (found == impl->records.cend()) {
            return std::nullopt;
        }
        stored = found.value();
    }
    impl->observe(PinnedWindowOperation::PayloadRead);
    if (cancelled && cancelled())
        return std::nullopt;
    qint64 payloadBytes =
        8LL * (stored.record.canvasSession.size() + stored.record.recognitionResults.size() +
               stored.record.textAnnotations.size() + stored.record.originalHtml.size() +
               stored.record.originalText.size());
    if (allocationCheck) {
        const QString directory = payloadDirectory(impl->root, id);
        for (auto it = stored.payloads.begin(); it != stored.payloads.end(); ++it) {
            if (it.key() == QStringLiteral("directory") || it.key() == QStringLiteral("image") ||
                it.key() == QStringLiteral("animation"))
                continue;
            const auto name = it.value().toString();
            if (!safeFileName(name))
                return std::nullopt;
            const auto bytes = QFileInfo(QDir(directory).filePath(name)).size();
            if (bytes < 0 || bytes > kMaximumPayloadBytes)
                return std::nullopt;
            // Retain room for UTF-16 text and decoded recognition structures.
            payloadBytes += 8 * bytes;
        }
        if (!allocationCheck(payloadBytes + 2 * stored.record.image.sizeInBytes() +
                             2 * retainedAnimationBytes(stored.record)))
            return std::nullopt;
    }
    const std::function<bool(qint64)> imageBudget =
        allocationCheck
            ? std::function<bool(qint64)>([allocationCheck, payloadBytes](qint64 bytes) {
                  return allocationCheck(payloadBytes + bytes);
              })
            : std::function<bool(qint64)>();
    const bool hadLegacyStyle = stored.payloads.contains(QStringLiteral("result_style"));
    if (!stored.payloads.isEmpty() && !loadPayloads(impl->root, stored.payloads, &stored.record,
                                                    renderText, false, imageBudget, cancelled)) {
        return std::nullopt;
    }
    if (stored.preparedSource) {
        stored.record.image =
            decodeImageBytes(stored.preparedSource->bytes(), snow::image::Format::png, imageBudget,
                             cancelled, false);
        if (stored.record.image.isNull() || stored.record.image.sizeInBytes() > kMaximumImageBytes)
            return std::nullopt;
    } else if (!stored.record.originalFileBytes.isEmpty()) {
        if (!decodeOriginalFile(stored.record.originalFileBytes, stored.record, false, imageBudget,
                                cancelled))
            return std::nullopt;
        stored.record.originalFileBytes.clear();
    }
    if (cancelled && cancelled())
        return std::nullopt;
    if (hadLegacyStyle) {
        // Only a composed source needs admission through the bounded payload writer.
        const bool composed = stored.payloads.contains(QStringLiteral("result_style"));
        const auto signature =
            composed && impl->writeAvailable ? payloadSignature(stored.record) : PayloadSignature{};
        std::lock_guard access(m_accessMutex);
        if (m_suspended || m_impl != impl)
            return std::nullopt;
        std::lock_guard locker(impl->mutex);
        auto current = impl->records.find(id);
        if (current != impl->records.end() && current->payloadRevision == stored.payloadRevision) {
            if (!composed) {
                // Retain the original lazy files. A new revision lets the writer prune
                // just the obsolete style after the cleaned index has committed.
                current->payloads.remove(QStringLiteral("result_style"));
                if (impl->writeAvailable) {
                    current->payloadRevision = ++impl->nextPayloadRevision;
                    impl->markDirtyLocked(false, false);
                }
            } else if (impl->writeAvailable &&
                       impl->admitComposedSourceLocked(*current, stored.record, signature)
                           .success) {
                impl->markDirtyLocked(false, false);
            }
        }
    }
    return std::move(stored.record);
}

std::optional<PinnedWindowPreviewSource>
PinnedWindowRepository::loadPreviewSource(const QString& id,
                                          std::function<bool(qint64)> allocationCheck,
                                          std::function<bool()> cancelled) const {
    return loadPreviewSourceImpl(id, std::move(allocationCheck), std::move(cancelled), {});
}

std::optional<PinnedWindowPreviewSource>
PinnedWindowRepository::loadThumbnailSource(const QString& id, QSize targetSize,
                                            std::function<bool()> cancelled) const {
    if (targetSize.isEmpty())
        return std::nullopt;
    return loadPreviewSourceImpl(id, {}, std::move(cancelled), targetSize);
}

std::optional<PinnedWindowPreviewSource> PinnedWindowRepository::loadPreviewSourceImpl(
    const QString& id, std::function<bool(qint64)> allocationCheck, std::function<bool()> cancelled,
    QSize targetSize) const {
    if (cancelled && cancelled())
        return std::nullopt;
    std::shared_ptr<Impl> impl;
    {
        std::lock_guard access(m_accessMutex);
        if (m_suspended)
            return std::nullopt;
        impl = m_impl;
    }
    if (impl == nullptr || !safeId(id)) {
        return std::nullopt;
    }
    impl->observe(PinnedWindowOperation::PayloadReadAdmission);
    std::shared_lock payloadLease(impl->payloadMutex);
    StoredRecord stored;
    LegacyTextRenderer renderText;
    {
        std::lock_guard access(m_accessMutex);
        if (m_suspended || m_impl != impl)
            return std::nullopt;
        renderText = m_legacyTextRenderer;
        std::lock_guard locker(impl->mutex);
        const auto found = impl->records.constFind(id);
        if (found == impl->records.cend()) {
            return std::nullopt;
        }
        const auto& source = found->record;
        stored.payloads = found->payloads;
        stored.preparedSource = found->preparedSource;
        stored.record.id = source.id;
        stored.record.sourceKind = source.sourceKind;
        stored.record.canvasSourceRect = source.canvasSourceRect;
        stored.record.firstCreationTextDpi = source.firstCreationTextDpi;
        stored.record.originalFileName = source.originalFileName;
        stored.record.createdUtc = source.createdUtc;
        stored.record.textStyle = source.textStyle;
        stored.record.textFormat = source.textFormat;
        if (source.sourceKind == PinnedWindowSourceKind::ClipboardText) {
            stored.record.originalHtml = source.originalHtml;
            stored.record.originalText = source.originalText;
        } else {
            stored.record.image = source.image;
            stored.record.originalFileBytes = source.originalFileBytes;
        }
    }
    impl->observe(PinnedWindowOperation::PayloadRead);
    if (cancelled && cancelled())
        return std::nullopt;
    qint64 payloadBytes =
        8LL * (stored.record.originalHtml.size() + stored.record.originalText.size());
    if (allocationCheck && stored.record.sourceKind == PinnedWindowSourceKind::ClipboardText) {
        const QString directory = payloadDirectory(impl->root, id);
        for (const auto& key : {QStringLiteral("html"), QStringLiteral("text")}) {
            if (!stored.payloads.contains(key))
                continue;
            const auto name = stored.payloads.value(key).toString();
            if (!safeFileName(name))
                return std::nullopt;
            const auto bytes = QFileInfo(QDir(directory).filePath(name)).size();
            if (bytes < 0 || bytes > kMaximumPayloadBytes)
                return std::nullopt;
            payloadBytes += 8 * bytes;
        }
    }
    if ((allocationCheck &&
         !allocationCheck(payloadBytes + 2 * stored.record.image.sizeInBytes())) ||
        (cancelled && cancelled()))
        return std::nullopt;
    const std::function<bool(qint64)> imageBudget =
        allocationCheck
            ? std::function<bool(qint64)>([allocationCheck, payloadBytes, cancelled](qint64 bytes) {
                  return (!cancelled || !cancelled()) && allocationCheck(payloadBytes + bytes);
              })
            : std::function<bool(qint64)>();
    QSize naturalSize = stored.record.image.size();
    if (!stored.payloads.isEmpty() &&
        !loadPayloads(impl->root, stored.payloads, &stored.record, renderText, true, imageBudget,
                      cancelled, targetSize, &naturalSize)) {
        return std::nullopt;
    }
    if (stored.preparedSource) {
        naturalSize = stored.preparedSource->pixelSize();
        stored.record.image =
            decodeImageBytes(stored.preparedSource->bytes(), snow::image::Format::png, imageBudget,
                             cancelled, true, targetSize);
        if (stored.record.image.isNull())
            return std::nullopt;
    } else if (!stored.record.originalFileBytes.isEmpty()) {
        if (!decodeOriginalFile(stored.record.originalFileBytes, stored.record, true, imageBudget,
                                cancelled, targetSize, &naturalSize))
            return std::nullopt;
    }
    if (cancelled && cancelled())
        return std::nullopt;
    if (naturalSize.isEmpty())
        naturalSize = stored.record.image.size();
    if (!targetSize.isEmpty() && !stored.record.image.isNull() &&
        (stored.record.image.width() > targetSize.width() ||
         stored.record.image.height() > targetSize.height()))
        stored.record.image = snowCanvasScaleImage(stored.record.image, targetSize,
                                                   Qt::KeepAspectRatio, Qt::SmoothTransformation);
    if (cancelled && cancelled())
        return std::nullopt;
    return PinnedWindowPreviewSource{stored.record.sourceKind,
                                     std::move(stored.record.image),
                                     std::move(stored.record.originalHtml),
                                     std::move(stored.record.originalText),
                                     stored.record.firstCreationTextDpi,
                                     std::move(stored.record.originalFileName),
                                     stored.record.createdUtc,
                                     stored.record.textStyle,
                                     stored.record.textFormat,
                                     naturalSize};
}

std::optional<quint64> PinnedWindowRepository::previewSourceRevision(const QString& id,
                                                                     bool* colorSwatch) const {
    if (colorSwatch)
        *colorSwatch = false;
    std::lock_guard access(m_accessMutex);
    if (m_impl == nullptr || !safeId(id)) {
        return std::nullopt;
    }
    std::lock_guard locker(m_impl->mutex);
    const auto found = m_impl->records.constFind(id);
    if (colorSwatch && found != m_impl->records.cend())
        *colorSwatch = found->record.textStyle && found->record.textStyle->colorSwatch;
    return found == m_impl->records.cend() ? std::nullopt
                                           : std::optional<quint64>(found->previewSourceRevision);
}

bool PinnedWindowRepository::needsFileMigration(const QString& id) const {
    std::lock_guard access(m_accessMutex);
    if (m_suspended || !m_impl || !m_impl->writeAvailable || !safeId(id))
        return false;
    std::lock_guard locker(m_impl->mutex);
    const auto found = m_impl->records.constFind(id);
    return found != m_impl->records.cend() && found->needsFileMigration();
}

std::optional<QString> PinnedWindowRepository::revealPath(const QString& id) const {
    std::lock_guard access(m_accessMutex);
    if (m_suspended || !m_impl || !safeId(id))
        return std::nullopt;
    std::lock_guard locker(m_impl->mutex);
    const auto found = m_impl->records.constFind(id);
    if (found == m_impl->records.cend())
        return std::nullopt;
    const QDir directory(payloadDirectory(m_impl->root, id));
    if (!directory.exists())
        return std::nullopt;
    const auto& payloads = found->payloads;
    if (found->needsFileMigration())
        return std::nullopt;
    QStringList keys;
    if (payloads.contains(QStringLiteral("animation")))
        keys = {QStringLiteral("animation")};
    else if (found->record.sourceKind == PinnedWindowSourceKind::ClipboardText)
        keys = {QStringLiteral("text"), QStringLiteral("html")};
    else
        keys = {QStringLiteral("image")};
    for (const auto& key : keys) {
        const QString name = payloads.value(key).toString();
        if (safeFileName(name)) {
            const QString path = directory.filePath(name);
            if (QFileInfo(path).isFile())
                return path;
        }
    }
    return directory.absolutePath();
}

std::optional<QString> PinnedWindowRepository::imagePath(const QString& id) const {
    std::lock_guard access(m_accessMutex);
    if (m_suspended || !m_impl || !safeId(id))
        return std::nullopt;
    std::lock_guard locker(m_impl->mutex);
    const auto found = m_impl->records.constFind(id);
    if (found == m_impl->records.cend())
        return std::nullopt;
    const auto& payloads = found->payloads;
    if (found->needsFileMigration())
        return std::nullopt;
    const QString name =
        payloads
            .value(payloads.contains(QStringLiteral("animation")) ? QStringLiteral("animation")
                                                                  : QStringLiteral("image"))
            .toString();
    if (!safeFileName(name))
        return std::nullopt;
    const QFileInfo file(QDir(payloadDirectory(m_impl->root, id)).filePath(name));
    return file.isFile() ? std::optional<QString>(file.absoluteFilePath()) : std::nullopt;
}

PinnedSourceIdentity PinnedWindowRepository::sourceIdentity(const QString& id) const {
    std::lock_guard access(m_accessMutex);
    if (!m_impl)
        return {};
    std::lock_guard locker(m_impl->mutex);
    const auto found = m_impl->records.constFind(id);
    return found == m_impl->records.cend() ? PinnedSourceIdentity{} : found->record.sourceIdentity;
}

QVector<PinnedWindowSummary> PinnedWindowRepository::summaries() const {
    return summariesImpl(false);
}

quint64 PinnedWindowRepository::stackingRevision() const {
    std::lock_guard access(m_accessMutex);
    if (!m_impl)
        return 0;
    std::lock_guard lock(m_impl->mutex);
    return m_impl->stackingRevisionBase + m_impl->stacking.revision();
}

QStringList PinnedWindowRepository::stackingOrder(const QString& groupId) const {
    std::lock_guard access(m_accessMutex);
    if (!m_impl)
        return {};
    std::lock_guard lock(m_impl->mutex);
    return m_impl->stacking.order(groupId);
}

StorageResult PinnedWindowRepository::updateStackingOrder(const QString& groupId,
                                                          const QStringList& frontToBack) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended || !m_impl || !m_impl->writeAvailable)
        return StorageResult::failure(
            QStringLiteral("Pinned-window stacking storage is unavailable"));
    std::lock_guard lock(m_impl->mutex);
    if (m_impl->stacking.observe(groupId, frontToBack))
        m_impl->markDirtyLocked(false, false);
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::promoteStackingWindow(const QString& id) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended || !m_impl || !m_impl->writeAvailable)
        return StorageResult::failure(
            QStringLiteral("Pinned-window stacking storage is unavailable"));
    std::lock_guard lock(m_impl->mutex);
    if (m_impl->stacking.promote(id))
        m_impl->markDirtyLocked(false, false);
    return StorageResult::ok();
}

QVector<PinnedWindowSummary> PinnedWindowRepository::summariesIncludingPending() const {
    return summariesImpl(true);
}

QVector<PinnedWindowSummary> PinnedWindowRepository::unorderedSummaries() const {
    return summariesImpl(false, false);
}

QVector<PinnedWindowSummary> PinnedWindowRepository::summariesImpl(bool includePending,
                                                                   bool sorted) const {
    QVector<PinnedWindowSummary> result;
    {
        std::lock_guard access(m_accessMutex);
        if (m_impl == nullptr)
            return result;
        std::lock_guard locker(m_impl->mutex);
        result.reserve(m_impl->records.size() +
                       (includePending ? m_impl->pendingCreations.size() : 0));
        for (const auto& stored : m_impl->records)
            result.append(summarizeRecord(stored.record));
        if (includePending) {
            for (auto it = m_impl->pendingCreations.cbegin(); it != m_impl->pendingCreations.cend();
                 ++it) {
                if (!m_impl->records.contains(it.key()))
                    result.append(m_impl->summarizePendingLocked(it.key(), it.value()));
            }
        }
    }
    if (!sorted)
        return result;
    std::sort(result.begin(), result.end(), [](const auto& first, const auto& second) {
        if (first.updatedUtc == second.updatedUtc) {
            return first.id < second.id;
        }
        return first.updatedUtc < second.updatedUtc;
    });
    return result;
}

UnpresentedPins
PinnedWindowRepository::unpresentedGroupPins(const QString& groupId,
                                             const QSet<QString>& presentedIds) const {
    std::lock_guard access(m_accessMutex);
    UnpresentedPins pins;
    if (!m_impl)
        return pins;
    std::lock_guard lock(m_impl->mutex);
    for (const auto& stored : std::as_const(m_impl->records)) {
        const auto& record = stored.record;
        if (record.groupId == groupId && !presentedIds.contains(record.id) &&
            (!record.ignored || m_impl->restoringIds.contains(record.id)))
            pins.insert(record.id, record.hidden ? UnpresentedPinState::Hidden
                                                 : UnpresentedPinState::AwaitingPresentation);
    }
    for (auto it = m_impl->pendingCreations.cbegin(); it != m_impl->pendingCreations.cend(); ++it) {
        if (it->groupId == groupId && !presentedIds.contains(it.key()) &&
            !m_impl->pendingCloses.contains(it.key()))
            pins.insert(it.key(), it->desiredHidden ? UnpresentedPinState::Hidden
                                                    : UnpresentedPinState::AwaitingPresentation);
    }
    return pins;
}

std::optional<PinnedWindowSummary> PinnedWindowRepository::summary(const QString& id) const {
    std::lock_guard access(m_accessMutex);
    if (m_impl == nullptr || !safeId(id))
        return std::nullopt;
    std::lock_guard locker(m_impl->mutex);
    return m_impl->summaryLocked(id);
}

QVector<PinnedWindowSummary> PinnedWindowRepository::pendingSummaries() const {
    std::lock_guard access(m_accessMutex);
    QVector<PinnedWindowSummary> result;
    if (m_impl == nullptr)
        return result;
    std::lock_guard locker(m_impl->mutex);
    result.reserve(m_impl->pendingCreations.size());
    for (auto it = m_impl->pendingCreations.cbegin(); it != m_impl->pendingCreations.cend(); ++it) {
        result.append(m_impl->summarizePendingLocked(it.key(), it.value()));
    }
    return result;
}

int PinnedWindowRepository::allocateHideToTopAccent() {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return 0;
    std::lock_guard locker(m_impl->mutex);
    const int index = m_impl->nextHideToTopAccent;
    m_impl->nextHideToTopAccent = (index + 1) % 13;
    if (m_impl->writeAvailable) {
        m_impl->markDirtyLocked();
    }
    return index;
}

quint64 PinnedWindowRepository::revision() const {
    std::lock_guard access(m_accessMutex);
    if (m_impl == nullptr) {
        return 0;
    }
    std::lock_guard locker(m_impl->mutex);
    return m_impl->revision;
}

quint64 PinnedWindowRepository::membershipRevision() const {
    std::lock_guard access(m_accessMutex);
    if (m_impl == nullptr)
        return 0;
    std::lock_guard locker(m_impl->mutex);
    return m_impl->membershipRevision;
}

quint64 PinnedWindowRepository::visibilityRevision() const {
    std::lock_guard access(m_accessMutex);
    if (m_impl == nullptr)
        return 0;
    std::lock_guard locker(m_impl->mutex);
    return m_impl->visibilityRevision;
}

StorageResult PinnedWindowRepository::setRecordsHidden(const QVector<QString>& ids, bool hidden) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable)
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    if (std::any_of(ids.cbegin(), ids.cend(), [](const QString& id) { return !safeId(id); }))
        return StorageResult::failure(QStringLiteral("Pinned-window id is invalid"));
    std::lock_guard locker(m_impl->mutex);
    bool changed = false;
    for (const QString& id : ids) {
        auto record = m_impl->records.find(id);
        if (record != m_impl->records.end() && !record->record.ignored &&
            record->record.hidden != hidden) {
            record->record.hidden = hidden;
            changed = true;
        }
        auto pending = m_impl->pendingCreations.find(id);
        if (pending != m_impl->pendingCreations.end() && !m_impl->pendingCloses.contains(id) &&
            pending->desiredHidden != hidden) {
            pending->desiredHidden = hidden;
            changed = true;
        }
    }
    if (changed) {
        ++m_impl->visibilityRevision;
        m_impl->markDirtyLocked();
    }
    return StorageResult::ok();
}

QVector<PinnedWindowGroup> PinnedWindowRepository::groups() const {
    std::lock_guard access(m_accessMutex);
    if (m_impl == nullptr) {
        return {};
    }
    std::lock_guard locker(m_impl->mutex);
    return m_impl->groups;
}

QString PinnedWindowRepository::activeGroupId() const {
    std::lock_guard access(m_accessMutex);
    if (m_impl == nullptr) {
        return QString::fromLatin1(kDefaultGroupId);
    }
    std::lock_guard locker(m_impl->mutex);
    return m_impl->activeGroupId;
}

StorageResult PinnedWindowRepository::setActiveGroup(const QString& groupId) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    std::lock_guard locker(m_impl->mutex);
    if (!std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                     [&groupId](const auto& group) { return group.id == groupId; })) {
        return StorageResult::failure(QStringLiteral("Pinned-window active group is invalid"));
    }
    if (m_impl->activeGroupId != groupId) {
        m_impl->activeGroupId = groupId;
        m_impl->markDirtyLocked();
    }
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::setGroups(QVector<PinnedWindowGroup> groups,
                                                const QString& activeGroupId) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    QVector<PinnedWindowGroup> normalized{defaultGroup()};
    for (PinnedWindowGroup group : groups) {
        group.id = group.id.trimmed();
        group.name = group.name.trimmed();
        if (group.id.isEmpty() || group.id == QString::fromLatin1(kDefaultGroupId)) {
            continue;
        }
        if (!safeGroupId(group.id) || group.name.isEmpty() || group.name.size() > 16 ||
            groupNameInUse(normalized, group.name) ||
            std::any_of(normalized.cbegin(), normalized.cend(),
                        [&group](const auto& existing) { return existing.id == group.id; })) {
            return StorageResult::failure(
                QStringLiteral("Pinned-window group definition is invalid"));
        }
        if (normalized.size() >= kMaximumGroups) {
            return StorageResult::failure(QStringLiteral("Pinned-window group limit reached"));
        }
        group.builtIn = false;
        normalized.push_back(std::move(group));
    }
    std::lock_guard locker(m_impl->mutex);
    m_impl->groups = std::move(normalized);
    m_impl->activeGroupId =
        std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                    [&activeGroupId](const auto& group) { return group.id == activeGroupId; })
            ? activeGroupId
            : QString::fromLatin1(kDefaultGroupId);
    QSet<QString> affectedGroups;
    for (auto it = m_impl->records.begin(); it != m_impl->records.end(); ++it) {
        if (!std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                         [&it](const auto& group) { return group.id == it->record.groupId; })) {
            affectedGroups.insert(it->record.groupId);
            it->record.groupId = QString::fromLatin1(kDefaultGroupId);
            affectedGroups.insert(it->record.groupId);
        }
    }
    for (auto& pending : m_impl->pendingCreations) {
        if (!std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                         [&pending](const auto& group) { return group.id == pending.groupId; })) {
            affectedGroups.insert(pending.groupId);
            pending.groupId = QString::fromLatin1(kDefaultGroupId);
            affectedGroups.insert(pending.groupId);
        }
    }
    QSet<QString> reassigned;
    for (const auto& group : std::as_const(affectedGroups))
        if (group != QString::fromLatin1(kDefaultGroupId)) {
            const auto ids = m_impl->stacking.order(group);
            reassigned.unite(QSet<QString>(ids.cbegin(), ids.cend()));
        }
    m_impl->stacking.move(reassigned, QString::fromLatin1(kDefaultGroupId));
    static_cast<void>(m_impl->revealHiddenGroupsLocked(affectedGroups));
    m_impl->markDirtyLocked(true);
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::setRecordGroup(const QString& recordId,
                                                     const QString& groupId) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    std::lock_guard locker(m_impl->mutex);
    auto record = m_impl->records.find(recordId);
    if (record == m_impl->records.end() ||
        !std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                     [&groupId](const auto& group) { return group.id == groupId; })) {
        return StorageResult::failure(QStringLiteral("Pinned-window group assignment is invalid"));
    }
    if (record->record.groupId != groupId) {
        const QSet<QString> affectedGroups{record->record.groupId, groupId};
        record->record.groupId = groupId;
        m_impl->stacking.move({recordId}, groupId);
        static_cast<void>(m_impl->revealHiddenGroupsLocked(affectedGroups));
        m_impl->markDirtyLocked(true);
    }
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::setRecordsGroup(const QVector<QString>& recordIds,
                                                      const QString& groupId) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    if (std::any_of(recordIds.cbegin(), recordIds.cend(),
                    [](const QString& id) { return !safeId(id); })) {
        return StorageResult::failure(QStringLiteral("Pinned-window id is invalid"));
    }
    std::lock_guard locker(m_impl->mutex);
    if (!std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                     [&groupId](const auto& group) { return group.id == groupId; })) {
        return StorageResult::failure(QStringLiteral("Pinned-window group assignment is invalid"));
    }
    bool changed = false;
    QSet<QString> affectedGroups;
    for (const QString& id : recordIds) {
        auto record = m_impl->records.find(id);
        if (record != m_impl->records.end() && record->record.groupId != groupId) {
            affectedGroups.insert(record->record.groupId);
            record->record.groupId = groupId;
            changed = true;
        }
        auto pending = m_impl->pendingCreations.find(id);
        if (pending != m_impl->pendingCreations.end() && pending->groupId != groupId) {
            affectedGroups.insert(pending->groupId);
            pending->groupId = groupId;
            changed = true;
        }
    }
    if (changed) {
        affectedGroups.insert(groupId);
        m_impl->stacking.move(QSet<QString>(recordIds.cbegin(), recordIds.cend()), groupId);
        static_cast<void>(m_impl->revealHiddenGroupsLocked(affectedGroups));
        m_impl->markDirtyLocked(true);
    }
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::removeEmptyGroup(const QString& groupId) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable)
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    if (!safeGroupId(groupId) || groupId == QString::fromLatin1(kDefaultGroupId))
        return StorageResult::failure(QStringLiteral("Pinned-window group cannot be removed"));

    std::lock_guard locker(m_impl->mutex);
    const auto group =
        std::find_if(m_impl->groups.cbegin(), m_impl->groups.cend(),
                     [&groupId](const auto& candidate) { return candidate.id == groupId; });
    if (group == m_impl->groups.cend() ||
        std::any_of(m_impl->records.cbegin(), m_impl->records.cend(),
                    [&groupId](const auto& stored) { return stored.record.groupId == groupId; }) ||
        std::any_of(m_impl->pendingCreations.cbegin(), m_impl->pendingCreations.cend(),
                    [&groupId](const auto& pending) { return pending.groupId == groupId; }))
        return StorageResult::failure(QStringLiteral("Pinned-window group is not empty"));

    m_impl->groups.erase(group);
    if (m_impl->activeGroupId == groupId)
        m_impl->activeGroupId = QString::fromLatin1(kDefaultGroupId);
    m_impl->markDirtyLocked(true);
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::removeGroupAndRecords(const QString& groupId) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    if (!safeGroupId(groupId)) {
        return StorageResult::failure(QStringLiteral("Pinned-window group id is invalid"));
    }

    std::lock_guard locker(m_impl->mutex);
    const auto group =
        std::find_if(m_impl->groups.cbegin(), m_impl->groups.cend(),
                     [&groupId](const auto& candidate) { return candidate.id == groupId; });
    if (group == m_impl->groups.cend()) {
        return StorageResult::failure(QStringLiteral("Pinned-window group does not exist"));
    }

    bool changed = false;
    for (auto it = m_impl->records.begin(); it != m_impl->records.end();) {
        if (it->record.groupId == groupId) {
            it = m_impl->removeRecordLocked(it);
            changed = true;
        } else {
            ++it;
        }
    }
    for (auto it = m_impl->pendingCreations.begin(); it != m_impl->pendingCreations.end();) {
        if (it->groupId == groupId) {
            m_impl->pendingCloses.remove(it.key());
            m_impl->stacking.remove(it.key());
            it = m_impl->pendingCreations.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    if (groupId != QString::fromLatin1(kDefaultGroupId)) {
        m_impl->groups.erase(group);
        if (m_impl->activeGroupId == groupId) {
            m_impl->activeGroupId = QString::fromLatin1(kDefaultGroupId);
        }
        changed = true;
    }
    if (changed) {
        m_impl->markDirtyLocked(true);
    }
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::create(PinnedWindowRecord record,
                                             PreparedPngImage sourceImage) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    return createImpl(std::move(record), std::move(sourceImage), false);
}

StorageResult PinnedWindowRepository::createReserved(PinnedWindowRecord record,
                                                     PreparedPngImage sourceImage) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    return createImpl(std::move(record), std::move(sourceImage), true);
}

StorageResult PinnedWindowRepository::createImpl(PinnedWindowRecord record,
                                                 PreparedPngImage sourceImage,
                                                 bool requireReservation) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    normalizePlacement(record);
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    if (record.id.isEmpty()) {
        record.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    if (!sourceImage.isValid() || sourceImage.bytes().size() > kMaximumImageBytes ||
        !safeId(record.id) || !record.nativeGeometry.isValid() || record.nativeGeometry.isEmpty() ||
        !record.canvasSourceRect.isValid() || record.canvasSourceRect.isEmpty() ||
        !record.contentCanvasRect.isValid() || record.contentCanvasRect.isEmpty() ||
        !record.surfaceCanvasRect.isValid() || record.surfaceCanvasRect.isEmpty() ||
        !record.initialWindowSize.isValid() || record.initialWindowSize.isEmpty() ||
        record.sourceKind != PinnedWindowSourceKind::ImageData || record.animationSource ||
        record.image.isNull() || record.image.size() != sourceImage.pixelSize()) {
        return StorageResult::failure(QStringLiteral("Pinned-window source is invalid"));
    }
    if ((record.textStyle && !record.textStyle->isValid()) ||
        !isValidPinnedTextFormat(record.textFormat) ||
        record.originalHtml.toUtf8().size() > kMaximumPayloadBytes ||
        record.originalText.toUtf8().size() > kMaximumPayloadBytes ||
        record.canvasSession.size() > kMaximumPayloadBytes ||
        record.recognitionResults.size() > kMaximumPayloadBytes ||
        record.textAnnotations.size() > kMaximumPayloadBytes) {
        return StorageResult::failure(QStringLiteral("Pinned-window payload is too large"));
    }
    if (record.updatedUtc.isNull()) {
        record.updatedUtc = QDateTime::currentDateTimeUtc();
    }

    const PayloadSignature signature = m_impl->sourceSignature(record);
    std::lock_guard locker(m_impl->mutex);
    if (requireReservation && !m_impl->pendingCreations.contains(record.id)) {
        return StorageResult::failure(QStringLiteral("Pinned-window creation was canceled"));
    }
    if (m_impl->records.contains(record.id)) {
        return StorageResult::failure(QStringLiteral("Pinned-window record already exists"));
    }
    // The prepared PNG owns the source until the writer can commit it. The live pin
    // already owns the decoded image, so the repository can release its reference now.
    record.image = {};
    record.originalFileBytes.clear();
    StoredRecord stored{std::move(record), 0, {}, signature, std::move(sourceImage)};
    if (!m_impl->canRetainPayloadLocked(stored))
        return pendingPayloadLimitReached();
    const QString id = stored.record.id;
    const bool reservedCreation = m_impl->pendingCreations.contains(id);
    m_impl->initializeLifecycleLocked(stored.record);
    if (!std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                     [&stored](const auto& group) { return group.id == stored.record.groupId; })) {
        stored.record.groupId = QString::fromLatin1(kDefaultGroupId);
    }
    stored.payloadRevision = ++m_impl->nextPayloadRevision;
    stored.previewSourceRevision = ++m_impl->nextPreviewSourceRevision;
    m_impl->insertRecordLocked(id, std::move(stored));
    if (!reservedCreation)
        static_cast<void>(
            m_impl->revealHiddenGroupsLocked({m_impl->records.constFind(id)->record.groupId}));
    m_impl->markDirtyLocked(true);
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::create(PinnedWindowRecord record) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    return createImpl(std::move(record), false);
}

StorageResult PinnedWindowRepository::createReserved(PinnedWindowRecord record) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    return createImpl(std::move(record), true);
}

StorageResult PinnedWindowRepository::createImpl(PinnedWindowRecord record,
                                                 bool requireReservation) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    normalizePlacement(record);
    if (record.animationSource) {
        if (!validAnimationSource(record.animationSource) ||
            record.sourceKind == PinnedWindowSourceKind::ClipboardText)
            return StorageResult::failure(QStringLiteral("Pinned-window animation is invalid"));
        record.image = record.animationSource->firstFrame;
    }
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    if (record.id.isEmpty()) {
        record.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    if (!safeId(record.id) ||
        (record.sourceKind == PinnedWindowSourceKind::ImageData && !record.animationSource) ||
        !record.nativeGeometry.isValid() || record.nativeGeometry.isEmpty() ||
        !record.canvasSourceRect.isValid() || record.canvasSourceRect.isEmpty() ||
        !record.contentCanvasRect.isValid() || record.contentCanvasRect.isEmpty() ||
        !record.surfaceCanvasRect.isValid() || record.surfaceCanvasRect.isEmpty() ||
        !record.initialWindowSize.isValid() || record.initialWindowSize.isEmpty()) {
        return StorageResult::failure(QStringLiteral("Pinned-window source is invalid"));
    }
    if (record.sourceKind == PinnedWindowSourceKind::ClipboardImageFile &&
        record.originalFileName.isEmpty()) {
        record.originalFileName = QFileInfo(record.originalFilePath).fileName();
    }
    if (record.sourceKind != PinnedWindowSourceKind::ClipboardImageFile || record.animationSource)
        record.originalFileBytes.clear();
    if ((record.sourceKind == PinnedWindowSourceKind::ClipboardImageFile &&
         (!safeFileName(record.originalFileName) ||
          (!record.animationSource && record.originalFileBytes.isEmpty() &&
           !QFileInfo(record.originalFilePath).isFile()))) ||
        (record.textStyle && !record.textStyle->isValid()) ||
        !isValidPinnedTextFormat(record.textFormat) ||
        record.originalFileBytes.size() > kMaximumImageBytes ||
        record.originalHtml.toUtf8().size() > kMaximumPayloadBytes ||
        record.originalText.toUtf8().size() > kMaximumPayloadBytes ||
        record.canvasSession.size() > kMaximumPayloadBytes ||
        record.recognitionResults.size() > kMaximumPayloadBytes ||
        record.textAnnotations.size() > kMaximumPayloadBytes) {
        return StorageResult::failure(QStringLiteral("Pinned-window source payload is invalid"));
    }
    if (record.updatedUtc.isNull()) {
        record.updatedUtc = QDateTime::currentDateTimeUtc();
    }

    const PayloadSignature signature = m_impl->sourceSignature(record);
    std::lock_guard locker(m_impl->mutex);
    if (requireReservation && !m_impl->pendingCreations.contains(record.id)) {
        return StorageResult::failure(QStringLiteral("Pinned-window creation was canceled"));
    }
    if (m_impl->records.contains(record.id)) {
        return StorageResult::failure(QStringLiteral("Pinned-window record already exists"));
    }
    if (!record.originalFileBytes.isEmpty())
        record.image = {};
    StoredRecord stored{std::move(record), 0, {}, signature, {}};
    if (!m_impl->canRetainPayloadLocked(stored))
        return pendingPayloadLimitReached();
    const QString id = stored.record.id;
    const bool reservedCreation = m_impl->pendingCreations.contains(id);
    m_impl->initializeLifecycleLocked(stored.record);
    if (!std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                     [&stored](const auto& group) { return group.id == stored.record.groupId; })) {
        stored.record.groupId = QString::fromLatin1(kDefaultGroupId);
    }
    stored.payloadRevision = ++m_impl->nextPayloadRevision;
    stored.previewSourceRevision = ++m_impl->nextPreviewSourceRevision;
    m_impl->insertRecordLocked(id, std::move(stored));
    if (!reservedCreation)
        static_cast<void>(
            m_impl->revealHiddenGroupsLocked({m_impl->records.constFind(id)->record.groupId}));
    m_impl->markDirtyLocked(true);
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::updateState(PinnedWindowRecord record) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    const auto migrations = m_impl->prepareMigrations({&record, 1});
    std::lock_guard locker(m_impl->mutex);
    auto result = m_impl->updateStateLocked(std::move(record), migrations);
    if (result.success)
        m_impl->markDirtyLocked();
    return result;
}

StorageResult
PinnedWindowRepository::Impl::updateStateLocked(PinnedWindowRecord record,
                                                const MigrationSignatures& migrations) {
    normalizePlacement(record);
    if (!safeId(record.id) || !record.nativeGeometry.isValid() || record.nativeGeometry.isEmpty() ||
        !record.canvasSourceRect.isValid() || record.canvasSourceRect.isEmpty() ||
        !record.contentCanvasRect.isValid() || record.contentCanvasRect.isEmpty() ||
        !record.surfaceCanvasRect.isValid() || record.surfaceCanvasRect.isEmpty() ||
        !record.initialWindowSize.isValid() || record.initialWindowSize.isEmpty() ||
        record.canvasSession.size() > kMaximumPayloadBytes ||
        record.recognitionResults.size() > kMaximumPayloadBytes ||
        record.textAnnotations.size() > kMaximumPayloadBytes) {
        return StorageResult::failure(QStringLiteral("Pinned-window state is invalid"));
    }
    if (record.updatedUtc.isNull()) {
        record.updatedUtc = QDateTime::currentDateTimeUtc();
    }

    auto existing = records.find(record.id);
    if (existing == records.end()) {
        return StorageResult::failure(QStringLiteral("Pinned-window record does not exist"));
    }
    if (existing->payloads.contains(QStringLiteral("result_style"))) {
        const auto signature = migrations.constFind(record.id);
        if (signature == migrations.cend())
            return StorageResult::failure(
                QStringLiteral("Pinned-window migration was not prepared"));
        return admitComposedSourceLocked(*existing, std::move(record), *signature);
    }
    record.groupId = existing->record.groupId;
    preserveLifecycle(record, existing->record);

    // A committed record may have its mutable payloads demoted from memory
    // while their descriptors remain in the manifest. Compare both the
    // resident bytes and descriptor presence so clearing a lazy payload
    // removes its on-disk file instead of treating it as unchanged.
    const bool existingHasCanvasSession =
        !existing->record.canvasSession.isEmpty() ||
        existing->payloads.contains(QStringLiteral("canvas_session"));
    const bool incomingHasCanvasSession = !record.canvasSession.isEmpty();
    const bool existingHasRecognitionResults =
        !existing->record.recognitionResults.isEmpty() ||
        existing->payloads.contains(QStringLiteral("recognition_results"));
    const bool incomingHasRecognitionResults = !record.recognitionResults.isEmpty();
    const bool existingHasTextAnnotations =
        !existing->record.textAnnotations.isEmpty() ||
        existing->payloads.contains(QStringLiteral("text_annotations"));
    const bool incomingHasTextAnnotations = !record.textAnnotations.isEmpty();
    const size_t canvasSessionHash = payloadHash(record.canvasSession);
    const size_t recognitionResultsHash = payloadHash(record.recognitionResults);
    const size_t textAnnotationsHash = payloadHash(record.textAnnotations);
    const bool statePayloadChanged =
        (existingHasCanvasSession != incomingHasCanvasSession) ||
        (existingHasRecognitionResults != incomingHasRecognitionResults) ||
        (existingHasTextAnnotations != incomingHasTextAnnotations) ||
        (incomingHasCanvasSession && existing->signature.canvasSessionHash != canvasSessionHash) ||
        (incomingHasRecognitionResults &&
         existing->signature.recognitionResultsHash != recognitionResultsHash) ||
        (incomingHasTextAnnotations &&
         existing->signature.textAnnotationsHash != textAnnotationsHash);
    record.sourceKind = existing->record.sourceKind;
    record.image = existing->record.image;
    record.animationSource = existing->record.animationSource;
    record.originalFilePath = existing->record.originalFilePath;
    record.originalFileName = existing->record.originalFileName;
    record.originalFileBytes = existing->record.originalFileBytes;
    record.originalHtml = existing->record.originalHtml;
    record.originalText = existing->record.originalText;
    record.textStyle = existing->record.textStyle;
    record.textFormat = existing->record.textFormat;
    if (!record.checkerboardEnabled) {
        record.checkerboardEnabled = existing->record.checkerboardEnabled;
    }

    QJsonObject payloads = existing->payloads;
    // An empty descriptor denotes a resident source awaiting its first commit.
    // Keep it empty until snapshot serialization can describe every payload;
    // a partial state-only descriptor would also discard the resident source below.
    if (statePayloadChanged && !payloads.isEmpty()) {
        if (record.canvasSession.isEmpty()) {
            payloads.remove(QStringLiteral("canvas_session"));
        } else {
            payloads.insert(QStringLiteral("canvas_session"), QStringLiteral("canvas_session.bin"));
        }
        if (record.recognitionResults.isEmpty()) {
            payloads.remove(QStringLiteral("recognition_results"));
        } else {
            payloads.insert(QStringLiteral("recognition_results"),
                            QStringLiteral("recognition_results.bin"));
        }
        if (record.textAnnotations.isEmpty()) {
            payloads.remove(QStringLiteral("text_annotations"));
        } else {
            payloads.insert(QStringLiteral("text_annotations"),
                            QStringLiteral("text_annotations.bin"));
        }
    }
    StoredRecord updated{std::move(record),
                         existing->payloadRevision,
                         std::move(payloads),
                         {},
                         existing->preparedSource};
    updated.previewSourceRevision = existing->previewSourceRevision;
    updated.migrationStem = existing->migrationStem;
    updated.animationOwner = existing->animationOwner;
    updated.signature = existing->signature;
    updated.signature.canvasSessionHash = canvasSessionHash;
    updated.signature.recognitionResultsHash = recognitionResultsHash;
    updated.signature.textAnnotationsHash = textAnnotationsHash;
    if (!updated.payloads.isEmpty()) {
        clearResidentImmutableSource(&updated.record);
        if (!statePayloadChanged) {
            updated.record.canvasSession = existing->record.canvasSession;
            updated.record.recognitionResults = existing->record.recognitionResults;
            updated.record.textAnnotations = existing->record.textAnnotations;
        }
    }
    if (!canRetainPayloadLocked(updated))
        return pendingPayloadLimitReached();
    if (statePayloadChanged)
        updated.payloadRevision = ++nextPayloadRevision;
    const QString id = updated.record.id;
    insertRecordLocked(id, std::move(updated));
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::upsert(PinnedWindowRecord record) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    return upsertImpl(std::move(record), false);
}

StorageResult PinnedWindowRepository::upsertExisting(PinnedWindowRecord record) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    return upsertImpl(std::move(record), true);
}

StorageResult PinnedWindowRepository::upsertImpl(PinnedWindowRecord record, bool requireExisting) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    normalizePlacement(record);
    if (record.animationSource) {
        if (!validAnimationSource(record.animationSource) ||
            record.sourceKind == PinnedWindowSourceKind::ClipboardText)
            return StorageResult::failure(QStringLiteral("Pinned-window animation is invalid"));
        record.image = record.animationSource->firstFrame;
    }
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    if (record.id.isEmpty()) {
        record.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    if (!safeId(record.id) || !record.nativeGeometry.isValid() || record.nativeGeometry.isEmpty() ||
        !record.canvasSourceRect.isValid() || record.canvasSourceRect.isEmpty() ||
        !record.contentCanvasRect.isValid() || record.contentCanvasRect.isEmpty() ||
        !record.surfaceCanvasRect.isValid() || record.surfaceCanvasRect.isEmpty() ||
        !record.initialWindowSize.isValid() || record.initialWindowSize.isEmpty()) {
        return StorageResult::failure(QStringLiteral("Pinned-window record is invalid"));
    }
    if (record.updatedUtc.isNull()) {
        record.updatedUtc = QDateTime::currentDateTimeUtc();
    }
    if (record.sourceKind == PinnedWindowSourceKind::ClipboardImageFile &&
        record.originalFileName.isEmpty()) {
        record.originalFileName = QFileInfo(record.originalFilePath).fileName();
    }
    if (record.sourceKind != PinnedWindowSourceKind::ClipboardImageFile || record.animationSource)
        record.originalFileBytes.clear();
    if (record.sourceKind == PinnedWindowSourceKind::ClipboardImageFile &&
        !safeFileName(record.originalFileName)) {
        return StorageResult::failure(QStringLiteral("Pinned-window source filename is invalid"));
    }
    if (record.sourceKind == PinnedWindowSourceKind::ImageData && record.image.isNull()) {
        return StorageResult::failure(QStringLiteral("Pinned-window image is missing"));
    }
    if ((record.textStyle && !record.textStyle->isValid()) ||
        !isValidPinnedTextFormat(record.textFormat) ||
        record.originalFileBytes.size() > kMaximumImageBytes ||
        record.originalHtml.toUtf8().size() > kMaximumPayloadBytes ||
        record.originalText.toUtf8().size() > kMaximumPayloadBytes ||
        record.canvasSession.size() > kMaximumPayloadBytes ||
        record.recognitionResults.size() > kMaximumPayloadBytes ||
        record.textAnnotations.size() > kMaximumPayloadBytes) {
        return StorageResult::failure(QStringLiteral("Pinned-window payload is too large"));
    }
    const PayloadSignature signature = m_impl->sourceSignature(record, true);
    std::lock_guard locker(m_impl->mutex);
    if (!std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                     [&record](const auto& group) { return group.id == record.groupId; })) {
        record.groupId = QString::fromLatin1(kDefaultGroupId);
    }
    auto existing = m_impl->records.find(record.id);
    const bool isNew = existing == m_impl->records.end();
    if (requireExisting && isNew) {
        return StorageResult::failure(QStringLiteral("Pinned-window record does not exist"));
    }
    if (requireExisting)
        record.groupId = existing->record.groupId;
    const bool groupChanged = !isNew && record.groupId != existing->record.groupId;
    const QString previousGroup = isNew ? QString() : existing->record.groupId;
    const bool reservedCreation = isNew && m_impl->pendingCreations.contains(record.id);
    if (!isNew)
        preserveLifecycle(record, existing->record);
    const bool payloadChanged = isNew || !samePayload(*existing, record, signature) ||
                                (!record.originalFileBytes.isEmpty() &&
                                 record.originalFileBytes != existing->record.originalFileBytes);
    const bool previewChanged = isNew || !samePreviewSource(*existing, record, signature);
    const QString id = record.id;
    StoredRecord stored{std::move(record), 0, {}, signature};
    if (!isNew && stored.record.sourceKind == PinnedWindowSourceKind::ImageData) {
        stored.migrationStem = existing->replacementStem();
    }
    if (!payloadChanged && !existing->payloads.isEmpty()) {
        // Keep the current lazy source and any uncommitted state update.
        stored.payloads = existing->payloads;
        stored.animationOwner = stored.record.animationSource;
        clearResidentImmutableSource(&stored.record);
        stored.record.canvasSession = existing->record.canvasSession;
        stored.record.recognitionResults = existing->record.recognitionResults;
        stored.record.textAnnotations = existing->record.textAnnotations;
    } else if (!isNew && existing->preparedSource &&
               stored.record.sourceKind == PinnedWindowSourceKind::ImageData &&
               !stored.record.animationSource &&
               signature.imageCacheKey == existing->signature.imageCacheKey &&
               signature.imageSize == existing->signature.imageSize) {
        stored.preparedSource = existing->preparedSource;
        stored.record.image = {};
    }
    if (stored.record.sourceKind == PinnedWindowSourceKind::ClipboardImageFile &&
        !stored.record.animationSource && stored.payloads.isEmpty()) {
        if (stored.record.originalFileBytes.isEmpty() && !isNew &&
            stored.record.originalFilePath == existing->record.originalFilePath &&
            signature.imageCacheKey == existing->signature.imageCacheKey) {
            stored.record.originalFileBytes = existing->record.originalFileBytes;
        }
        if (!stored.record.originalFileBytes.isEmpty())
            stored.record.image = {};
        else if (!QFileInfo(stored.record.originalFilePath).isFile())
            return StorageResult::failure(QStringLiteral("Pinned-window source file is invalid"));
    }
    if (!m_impl->canRetainPayloadLocked(stored))
        return pendingPayloadLimitReached();
    if (isNew)
        m_impl->initializeLifecycleLocked(stored.record);
    stored.payloadRevision =
        payloadChanged ? ++m_impl->nextPayloadRevision : existing->payloadRevision;
    stored.previewSourceRevision =
        previewChanged ? ++m_impl->nextPreviewSourceRevision : existing->previewSourceRevision;
    m_impl->insertRecordLocked(id, std::move(stored));
    if ((isNew && !reservedCreation) || groupChanged) {
        QSet<QString> affectedGroups{m_impl->records.constFind(id)->record.groupId};
        if (groupChanged)
            affectedGroups.insert(previousGroup);
        static_cast<void>(m_impl->revealHiddenGroupsLocked(affectedGroups));
    }
    m_impl->markDirtyLocked(isNew || groupChanged);
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::remove(const QString& id) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    return removeMany({id});
}

StorageResult PinnedWindowRepository::removeMany(const QVector<QString>& ids) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    for (const auto& id : ids) {
        if (!safeId(id)) {
            return StorageResult::failure(QStringLiteral("Pinned-window id is invalid"));
        }
    }
    {
        std::lock_guard locker(m_impl->mutex);
        bool changed = false;
        QSet<QString> affectedGroups;
        for (const auto& id : ids) {
            const auto record = m_impl->records.constFind(id);
            if (record != m_impl->records.cend())
                affectedGroups.insert(record->record.groupId);
            const auto pending = m_impl->pendingCreations.constFind(id);
            if (pending != m_impl->pendingCreations.cend()) {
                affectedGroups.insert(pending->groupId);
                changed = true;
            }
            m_impl->pendingCloses.remove(id);
            m_impl->pendingCreations.remove(id);
            m_impl->restoringIds.remove(id);
            changed |= m_impl->removeRecordLocked(id);
        }
        if (changed) {
            static_cast<void>(m_impl->revealHiddenGroupsLocked(affectedGroups));
            m_impl->markDirtyLocked(true);
        }
    }
    return StorageResult::ok();
}

void PinnedWindowRepository::setChangedCallback(std::function<void()> callback) {
    std::lock_guard access(m_accessMutex);
    std::lock_guard lock(m_impl->mutex);
    m_impl->changed = std::move(callback);
}

void PinnedWindowRepository::reserveCreation(const QString& id, QDateTime when,
                                             const QString& groupId) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return;
    std::lock_guard lock(m_impl->mutex);
    if (m_impl->writeAvailable && safeId(id) && when.isValid() && !m_impl->records.contains(id) &&
        !m_impl->pendingCreations.contains(id) &&
        std::any_of(m_impl->groups.cbegin(), m_impl->groups.cend(),
                    [&groupId](const auto& group) { return group.id == groupId; })) {
        m_impl->pendingCreations.insert(id,
                                        {when.toUTC(), ++m_impl->nextActivitySequence, groupId});
        m_impl->stacking.add(id, groupId);
        m_impl->markDirtyLocked(true);
    }
}

StorageResult PinnedWindowRepository::markCreationPresented(const QString& id) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (m_impl == nullptr || !m_impl->writeAvailable || !safeId(id))
        return StorageResult::failure(QStringLiteral("Pinned-window presentation is unavailable"));
    std::lock_guard lock(m_impl->mutex);
    auto pending = m_impl->pendingCreations.find(id);
    if (pending == m_impl->pendingCreations.end() || pending->membershipPresented ||
        pending->desiredHidden || m_impl->pendingCloses.contains(id))
        return StorageResult::ok();
    pending->membershipPresented = true;
    if (m_impl->revealHiddenGroupsLocked({pending->groupId}))
        m_impl->markDirtyLocked();
    return StorageResult::ok();
}

void PinnedWindowRepository::cancelCreation(const QString& id) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return;
    std::lock_guard lock(m_impl->mutex);
    const bool changed = m_impl->pendingCreations.remove(id) != 0;
    m_impl->pendingCloses.remove(id);
    if (changed) {
        m_impl->stacking.remove(id);
        m_impl->markDirtyLocked(true);
    }
}

StorageResult PinnedWindowRepository::markClosed(const QString& id, QDateTime when) {
    return markClosedImpl(id, when, true);
}

StorageResult PinnedWindowRepository::markClosedDeferred(const QString& id, QDateTime when) {
    return markClosedImpl(id, when, false);
}

StorageResult PinnedWindowRepository::markClosedImpl(const QString& id, QDateTime when,
                                                     bool enforceImmediately) {
    {
        std::lock_guard access(m_accessMutex);
        if (m_suspended)
            return StorageResult::failure(QCoreApplication::translate(
                "StorageDirectoryChange", "Storage migration is in progress"));
        if (!m_impl->writeAvailable || !safeId(id) || !when.isValid())
            return StorageResult::failure(QStringLiteral("Pinned-window close could not be saved"));
        std::lock_guard lock(m_impl->mutex);
        if (!m_impl->records.contains(id) && !m_impl->pendingCreations.contains(id))
            return StorageResult::ok();
        QSet<QString> affectedGroups;
        const auto existing = m_impl->records.constFind(id);
        if (existing != m_impl->records.cend())
            affectedGroups.insert(existing->record.groupId);
        const auto pending = m_impl->pendingCreations.constFind(id);
        if (pending != m_impl->pendingCreations.cend())
            affectedGroups.insert(pending->groupId);
        const bool membershipChanged = m_impl->markClosedLocked(id, when.toUTC());
        if (membershipChanged)
            static_cast<void>(m_impl->revealHiddenGroupsLocked(affectedGroups));
        m_impl->markDirtyLocked(membershipChanged);
    }
    return enforceImmediately ? enforcePolicy(when) : StorageResult::ok();
}

StorageResult
PinnedWindowRepository::closeWindowsDeferred(const QVector<PinnedWindowRecord>& records) {
    if (records.isEmpty())
        return StorageResult::ok();
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (!m_impl || !m_impl->writeAvailable)
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));

    const auto when = QDateTime::currentDateTimeUtc();
    auto result = StorageResult::ok();
    QSet<QString> affectedGroups;
    bool changed = false;
    const auto migrations = m_impl->prepareMigrations(records);
    std::lock_guard lock(m_impl->mutex);
    for (const auto& record : records) {
        QString group;
        const auto existing = m_impl->records.constFind(record.id);
        if (existing != m_impl->records.cend()) {
            group = existing->record.groupId;
            if (m_impl->policy.enabled) {
                // A failed state update must not reopen a window that has already
                // disappeared. Keep its last good snapshot and report the failure.
                auto saved = m_impl->updateStateLocked(record, migrations);
                if (!saved.success && result.success)
                    result = std::move(saved);
            }
        } else {
            const auto pending = m_impl->pendingCreations.constFind(record.id);
            if (pending == m_impl->pendingCreations.cend())
                continue;
            group = pending->groupId;
        }
        changed = true;
        if (m_impl->markClosedLocked(record.id, when))
            affectedGroups.insert(group);
    }
    if (!affectedGroups.isEmpty())
        static_cast<void>(m_impl->revealHiddenGroupsLocked(affectedGroups));
    if (changed)
        m_impl->markDirtyLocked(!affectedGroups.isEmpty());
    return result;
}

StorageResult PinnedWindowRepository::closeUnpresentedDeferred(const QString& groupId,
                                                               const UnpresentedPins& pins) {
    if (pins.isEmpty())
        return StorageResult::ok();
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (!m_impl || !m_impl->writeAvailable)
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    std::lock_guard lock(m_impl->mutex);
    for (auto it = pins.cbegin(); it != pins.cend(); ++it) {
        const auto record = m_impl->summaryLocked(it.key());
        if (!record || record->groupId != groupId ||
            record->hidden != (it.value() == UnpresentedPinState::Hidden) ||
            (record->ignored && !m_impl->restoringIds.contains(it.key())))
            return StorageResult::failure(QStringLiteral("Pinned-window close targets changed"));
    }
    const auto closedUtc = QDateTime::currentDateTimeUtc();
    bool membershipChanged = false;
    for (auto it = pins.keyBegin(); it != pins.keyEnd(); ++it) {
        membershipChanged |= m_impl->markClosedLocked(*it, closedUtc);
        m_impl->restoringIds.remove(*it);
    }
    if (membershipChanged)
        static_cast<void>(m_impl->revealHiddenGroupsLocked({groupId}));
    m_impl->markDirtyLocked(membershipChanged);
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::beginRestore(const QString& id) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    std::lock_guard lock(m_impl->mutex);
    if (!m_impl->writeAvailable || !m_impl->records.contains(id) ||
        m_impl->restoringIds.contains(id))
        return StorageResult::failure(QStringLiteral("Pinned-window restoration is unavailable"));
    m_impl->restoringIds.insert(id);
    return StorageResult::ok();
}
void PinnedWindowRepository::cancelRestore(const QString& id) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return;
    std::lock_guard lock(m_impl->mutex);
    m_impl->restoringIds.remove(id);
}

StorageResult PinnedWindowRepository::markRestored(const QString& id) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    std::lock_guard lock(m_impl->mutex);
    m_impl->restoringIds.remove(id);
    auto it = m_impl->records.find(id);
    if (!m_impl->writeAvailable || it == m_impl->records.end())
        return StorageResult::failure(QStringLiteral("Pinned-window record could not be restored"));
    const bool membershipChanged = it->record.ignored;
    it->record.ignored = false;
    if (it->record.hidden) {
        it->record.hidden = false;
        ++m_impl->visibilityRevision;
    }
    if (membershipChanged)
        static_cast<void>(m_impl->revealHiddenGroupsLocked({it->record.groupId}));
    m_impl->markDirtyLocked(membershipChanged);
    return StorageResult::ok();
}

PinnedWindowPolicy PinnedWindowRepository::policy() const {
    std::lock_guard access(m_accessMutex);
    std::lock_guard lock(m_impl->mutex);
    return m_impl->policy;
}

void PinnedWindowRepository::setCompressionLevel(const QString& level) {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return;
    std::lock_guard lock(m_impl->mutex);
    m_impl->compressionLevel = level;
}

StorageResult PinnedWindowRepository::setPolicy(PinnedWindowPolicy policy,
                                                bool enforceImmediately) {
    {
        std::lock_guard access(m_accessMutex);
        if (m_suspended)
            return StorageResult::failure(QCoreApplication::translate(
                "StorageDirectoryChange", "Storage migration is in progress"));
        if (!m_impl->writeAvailable || !policy.isValid())
            return StorageResult::failure(QStringLiteral(
                "Pinned-window retention policy is invalid or storage is read-only"));
        std::lock_guard lock(m_impl->mutex);
        m_impl->policy = policy;
    }
    return enforceImmediately ? enforcePolicy() : StorageResult::ok();
}

StorageResult PinnedWindowRepository::enforcePolicy(QDateTime now) {
    std::shared_ptr<Impl> impl;
    {
        std::lock_guard access(m_accessMutex);
        if (m_suspended)
            return StorageResult::failure(QCoreApplication::translate(
                "StorageDirectoryChange", "Storage migration is in progress"));
        impl = m_impl;
    }
    struct Candidate {
        QString id;
        QDateTime closed;
        quint64 sequence;
        StoredRecord stored;
        qint64 bytes = 0;
        qint64 fileBytes = 0;
        bool cached = false;
        bool cacheAfterScan = false;
    };
    for (;;) {
        QVector<Candidate> candidates;
        PinnedWindowPolicy policy;
        QSet<QString> restoringIds;
        quint64 revision = 0;
        quint64 attemptCount = 0;
        {
            std::unique_lock lock(impl->mutex);
            policy = impl->policy;
            if (!impl->writeAvailable || !policy.enabled || policy.keepPermanently)
                return StorageResult::ok();
            if (impl->activeWrite) {
                lock.unlock();
                impl->observe(PinnedWindowOperation::RetentionWait);
                lock.lock();
                impl->condition.wait(lock, [&impl]() { return !impl->activeWrite; });
            }
        }
        // A writer may start between the wait and lease acquisition. Never wait
        // for it while holding its payload lease or the repository access gate.
        std::shared_lock payloadLease(impl->payloadMutex);
        {
            std::lock_guard access(m_accessMutex);
            if (m_suspended || m_impl != impl)
                return StorageResult::ok();
            std::lock_guard lock(impl->mutex);
            if (impl->activeWrite)
                continue;
            policy = impl->policy;
            if (!impl->writeAvailable || !policy.enabled || policy.keepPermanently)
                return StorageResult::ok();
            revision = impl->revision;
            attemptCount = impl->attemptCount;
            restoringIds = impl->restoringIds;
            candidates.reserve(impl->records.size());
            for (auto it = impl->records.cbegin(); it != impl->records.cend(); ++it) {
                if (!it->record.ignored || restoringIds.contains(it.key()))
                    continue;
                Candidate candidate{it.key(), it->record.lastClosedUtc, it->record.activitySequence,
                                    *it};
                const auto* cached = impl->payloadSizeCache.object(it.key());
                if (cached != nullptr && cached->revision == it->payloadRevision) {
                    candidate.bytes = cached->bytes;
                    candidate.cached = true;
                }
                candidates.push_back(std::move(candidate));
            }
        }
        impl->observe(PinnedWindowOperation::RetentionScan);
        qint64 bytes = 0;
        for (auto& candidate : candidates) {
            const StoredRecord& stored = candidate.stored;
            bool hasCommittedFiles = candidate.cached;
            if (!hasCommittedFiles) {
                const auto files =
                    QDir(payloadDirectory(impl->root, candidate.id)).entryInfoList(QDir::Files);
                hasCommittedFiles = !files.isEmpty();
                for (const auto& file : files)
                    candidate.bytes += file.size();
                candidate.cacheAfterScan = hasCommittedFiles;
            }
            if (hasCommittedFiles)
                candidate.fileBytes = candidate.bytes;
            // Pending payloads are accounted for before their first disk commit as well.
            if (!hasCommittedFiles) {
                candidate.bytes = stored.record.canvasSession.size() +
                                  stored.record.recognitionResults.size() +
                                  stored.record.textAnnotations.size() +
                                  stored.record.originalHtml.toUtf8().size() +
                                  stored.record.originalText.toUtf8().size();
                if (stored.preparedSource.has_value())
                    candidate.bytes += stored.preparedSource->bytes().size();
                else if (stored.record.sourceKind == PinnedWindowSourceKind::ClipboardImageFile)
                    candidate.bytes += stored.record.originalFileBytes.isEmpty()
                                           ? QFileInfo(stored.record.originalFilePath).size()
                                           : stored.record.originalFileBytes.size();
                else
                    candidate.bytes += stored.record.image.sizeInBytes();
            }
            candidate.bytes += QJsonDocument(recordToJson(stored.record, payloadsDescriptor(stored),
                                                          stored.previewSourceRevision))
                                   .toJson(QJsonDocument::Compact)
                                   .size();
            bytes += candidate.bytes;
        }
        payloadLease.unlock();
        std::sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
            if (a.sequence != b.sequence)
                return a.sequence < b.sequence;
            return a.closed != b.closed ? a.closed < b.closed : a.id < b.id;
        });
        std::lock_guard access(m_accessMutex);
        if (m_suspended || m_impl != impl)
            return StorageResult::ok();
        std::lock_guard lock(impl->mutex);
        if (impl->activeWrite || impl->revision != revision || impl->attemptCount != attemptCount ||
            impl->restoringIds != restoringIds || impl->policy != policy)
            continue;
        for (const auto& candidate : candidates) {
            if (candidate.cacheAfterScan) {
                impl->payloadSizeCache.insert(
                    candidate.id, new Impl::CachedPayloadBytes{candidate.stored.payloadRevision,
                                                               candidate.fileBytes});
            }
        }
        qsizetype remaining = candidates.size();
        const auto removeCandidate = [&](const Candidate& candidate) {
            impl->removeRecordLocked(candidate.id);
            bytes -= candidate.bytes;
            --remaining;
        };
        const auto cutoff = now.addDays(-policy.retentionDays);
        // Expiration precedes quotas even when the wall clock moved between closures.
        for (const auto& candidate : candidates) {
            if (candidate.closed < cutoff)
                removeCandidate(candidate);
        }
        for (const auto& candidate : candidates) {
            if (remaining <= policy.maxEntries &&
                bytes <= static_cast<qint64>(policy.maxDiskMiB) * 1024 * 1024)
                break;
            if (impl->records.contains(candidate.id))
                removeCandidate(candidate);
        }
        // Pruning closed history changes group totals without changing open pin visibility.
        if (remaining < candidates.size())
            impl->markDirtyLocked(true);
        return StorageResult::ok();
    }
}

StorageResult PinnedWindowRepository::clearClosed() {
    std::lock_guard access(m_accessMutex);
    if (m_suspended)
        return StorageResult::failure(QCoreApplication::translate(
            "StorageDirectoryChange", "Storage migration is in progress"));
    if (!m_impl->writeAvailable)
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    std::lock_guard lock(m_impl->mutex);
    QSet<QString> affectedGroups;
    bool changed = false;
    for (auto it = m_impl->records.begin(); it != m_impl->records.end();) {
        if (it->record.ignored) {
            affectedGroups.insert(it->record.groupId);
            it = m_impl->removeRecordLocked(it);
            changed = true;
        } else
            ++it;
    }
    for (auto it = m_impl->pendingCloses.cbegin(); it != m_impl->pendingCloses.cend(); ++it) {
        const auto pending = m_impl->pendingCreations.constFind(it.key());
        if (pending != m_impl->pendingCreations.cend()) {
            affectedGroups.insert(pending->groupId);
            changed = true;
        }
        m_impl->pendingCreations.remove(it.key());
        m_impl->stacking.remove(it.key());
    }
    m_impl->pendingCloses.clear();
    if (changed) {
        static_cast<void>(m_impl->revealHiddenGroupsLocked(affectedGroups));
        m_impl->markDirtyLocked(true);
    }
    return StorageResult::ok();
}

StorageResult PinnedWindowRepository::flush() {
    std::shared_ptr<Impl> impl;
    {
        std::lock_guard access(m_accessMutex);
        impl = m_impl;
    }
    if (impl == nullptr || !impl->writeAvailable) {
        return StorageResult::failure(QStringLiteral("Pinned-window storage is not writable"));
    }
    std::unique_lock lock(impl->mutex);
    if (!impl->dirty) {
        return StorageResult::ok();
    }
    const quint64 initialAttemptCount = impl->attemptCount;
    impl->flushRequested = true;
    impl->condition.notify_one();
    impl->condition.wait(lock, [&impl, initialAttemptCount]() {
        return (!impl->dirty && !impl->activeWrite) ||
               (impl->attemptCount > initialAttemptCount && !impl->error.isEmpty());
    });
    return impl->error.isEmpty() ? StorageResult::ok() : StorageResult::failure(impl->error);
}

QString PinnedWindowRepository::lastError() const {
    std::lock_guard access(m_accessMutex);
    if (m_impl == nullptr) {
        return QStringLiteral("Pinned-window storage unavailable");
    }
    std::lock_guard locker(m_impl->mutex);
    return m_impl->error;
}

void PinnedWindowRepository::suspendWrites(bool suspended) {
    std::shared_ptr<Impl> impl;
    {
        std::lock_guard access(m_accessMutex);
        m_suspended = suspended;
        impl = m_impl;
    }
    if (suspended && impl) {
        // The admission fence is visible before draining; an earlier capture
        // that has not leased the files yet will fail its generation recheck.
        impl->observe(PinnedWindowOperation::StorageReadDrain);
        std::unique_lock payloadLease(impl->payloadMutex);
    }
}

void PinnedWindowRepository::exchangeStorage(PinnedWindowRepository& prepared) {
    std::scoped_lock access(m_accessMutex, prepared.m_accessMutex);
    std::scoped_lock state(m_impl->mutex, prepared.m_impl->mutex);
    std::swap(m_impl->changed, prepared.m_impl->changed);
    prepared.m_impl->policy = m_impl->policy;
    prepared.m_impl->compressionLevel = m_impl->compressionLevel;
    prepared.m_impl->revision = m_impl->revision + 1;
    prepared.m_impl->membershipRevision = m_impl->membershipRevision + 1;
    prepared.m_impl->visibilityRevision = m_impl->visibilityRevision + 1;
    prepared.m_impl->stackingRevisionBase =
        m_impl->stackingRevisionBase + m_impl->stacking.revision() + 1;
    std::swap(m_impl, prepared.m_impl);
}

} // namespace snow_shot::storage
