#ifndef SNOW_SHOT_STORAGE_CAPTUREHISTORYTYPES_H
#define SNOW_SHOT_STORAGE_CAPTUREHISTORYTYPES_H

#include "snow_shot/storage/capturehistorymode.h"
#include "snow_shot/storage/storageresult.h"
#include "snow_shot/image/screenshotlayoutcompaction.h"
#include "snow_shot/storage/preparedpngimage.h"

#include <QByteArray>
#include "snow_shot/image/screenshotselectionbordertype.h"
#include "snow_shot/image/screenshotselectioneffect.h"

#include <QColor>
#include <QDateTime>
#include <QImage>
#include <QRect>
#include "snow_shot/image/screenshotregiongeometry.h"
#include <QString>
#include <QUrl>
#include <QVector>

#include <optional>

namespace snow_shot::storage {
enum class CaptureHistoryContentKind { ScreenshotSession, Image, ResultOnly };
enum class CaptureHistorySource {
    CopiedToClipboard,
    SavedToFile,
    PinnedToScreen,
    CurrentMonitor,
    FocusedWindow,
    RepeatLastCapture,
    OpenedInImageEditing,
    OpenedInAnotherApp,
};

struct PersistedSelection {
    QRect rectangle;
    int cornerRadius = 0;
    int shadowWidth = 0;
    QColor shadowColor;
    bool lockAspectRatio = false;
    bool lockDragAspectRatio = false;
    std::optional<ScreenshotRegionGeometry> region;
    ScreenshotLayoutCompaction layoutCompaction = {};
    int backgroundOpacityPercent = 0;
    ScreenshotSelectionBorderType borderType = ScreenshotSelectionBorderType::Shadow;
    int borderWidth = 0;
    QColor borderColor = QColor(Qt::white);
    int backgroundBlurPercent = 0;
    QPoint shadowOffset = {};
    QPoint borderOffset = {};

    [[nodiscard]] QPoint effectOffset() const {
        return borderType == ScreenshotSelectionBorderType::Border ? borderOffset : shadowOffset;
    }

    [[nodiscard]] int effectWidth() const {
        return borderType == ScreenshotSelectionBorderType::Border ? borderWidth : shadowWidth;
    }
    [[nodiscard]] QColor effectColor() const {
        return borderType == ScreenshotSelectionBorderType::Border ? borderColor : shadowColor;
    }

    bool operator==(const PersistedSelection&) const = default;
};

struct CaptureHistoryDisplayDraft {
    QString stableId;
    QString name;
    QImage image;
    // Missing origins follow the matched display; explicit origins anchor captured pixels.
    std::optional<QPoint> sourceCanvasOrigin{};
    std::optional<QRect> sourceCanvasRect{};
    bool canvasUsesPoints = false;
    qreal backingScale = 0.0;
    quint32 nativeDisplayId = 0;
    QImage cursorPatch{};
    QRect cursorPixelRect{};
};

// The grid and layout used to render the result before any final resizing.
// The selection keeps the user's preferences for restoring the capture session.
struct CaptureHistoryResultLayout {
    qreal renderScale = 1.0;
    ScreenshotLayoutCompaction compaction = {};

    friend bool operator==(const CaptureHistoryResultLayout&,
                           const CaptureHistoryResultLayout&) = default;
};

struct CaptureHistoryResultRecord {
    QSize imageSize;
    qint64 encodedBytes = 0;
    CaptureHistoryResultLayout layout = {};

    friend bool operator==(const CaptureHistoryResultRecord&,
                           const CaptureHistoryResultRecord&) = default;
};

struct CaptureHistoryResultAsset {
    QString recordId;
    QSize imageSize;
    QUrl localFileUrl;

    friend bool operator==(const CaptureHistoryResultAsset& first,
                           const CaptureHistoryResultAsset& second) {
        return first.recordId == second.recordId && first.imageSize == second.imageSize &&
               first.localFileUrl == second.localFileUrl;
    }
};

// Maps selection canvas coordinates to the desktop at capture time. Windows uses physical
// pixels; macOS uses points. Missing on older records, whose absolute position is unknown.
struct CaptureHistoryDesktopGeometry {
    QPoint canvasOrigin;
    bool canvasUsesPoints = false;

    friend bool operator==(const CaptureHistoryDesktopGeometry&,
                           const CaptureHistoryDesktopGeometry&) = default;
};

struct CaptureHistoryDraft {
    CaptureHistoryContentKind contentKind = CaptureHistoryContentKind::ScreenshotSession;
    QString id;
    QDateTime createdUtc;
    QRect canvasBounds;
    PersistedSelection selection;
    QByteArray canvasHistory;
    QVector<CaptureHistoryDisplayDraft> displays;
    std::optional<QImage> resultImage;
    std::optional<PreparedPngPayload> preparedResultImage;
    CaptureHistoryResultLayout resultLayout = {};
    int pngCompressionLevel = 0;
    int displayPngCompressionLevel = 6;
    CaptureHistorySource source = CaptureHistorySource::CopiedToClipboard;
    // Absent on records persisted before the scrolling marker existed.
    std::optional<bool> scrolling{};
    std::optional<CaptureHistoryDesktopGeometry> desktopGeometry{};
    bool cursorVisible = false;
    bool cursorAvailable = false;
};

struct CaptureHistoryCursorRecord {
    QRect pixelRect;
    qint64 encodedBytes = 0;
    friend bool operator==(const CaptureHistoryCursorRecord&,
                           const CaptureHistoryCursorRecord&) = default;
};

struct CaptureHistoryDisplayRecord {
    QString stableId;
    QString name;
    QSize imageSize;
    qint64 encodedBytes = 0;
    std::optional<QPoint> sourceCanvasOrigin{};
    std::optional<QRect> sourceCanvasRect{};
    bool canvasUsesPoints = false;
    qreal backingScale = 0.0;
    quint32 nativeDisplayId = 0;

    std::optional<CaptureHistoryCursorRecord> cursor{};

    friend bool operator==(const CaptureHistoryDisplayRecord& first,
                           const CaptureHistoryDisplayRecord& second) {
        return first.stableId == second.stableId && first.name == second.name &&
               first.imageSize == second.imageSize && first.encodedBytes == second.encodedBytes &&
               first.sourceCanvasOrigin == second.sourceCanvasOrigin &&
               first.sourceCanvasRect == second.sourceCanvasRect &&
               first.canvasUsesPoints == second.canvasUsesPoints &&
               first.backingScale == second.backingScale &&
               first.nativeDisplayId == second.nativeDisplayId && first.cursor == second.cursor;
    }
};

struct CaptureHistoryRecord {
    CaptureHistoryContentKind contentKind = CaptureHistoryContentKind::ScreenshotSession;
    QString id;
    QDateTime createdUtc;
    QRect canvasBounds;
    PersistedSelection selection;
    QVector<CaptureHistoryDisplayRecord> displays;
    std::optional<CaptureHistoryResultRecord> result;
    qint64 canvasBytes = 0;
    qint64 totalBytes = 0;
    CaptureHistorySource source = CaptureHistorySource::CopiedToClipboard;
    // Absent on records persisted before the scrolling marker existed.
    std::optional<bool> scrolling{};
    std::optional<CaptureHistoryDesktopGeometry> desktopGeometry{};
    bool cursorVisible = false;
    bool cursorAvailable = false;

    bool favorite = false;

    // Changing a favorite must not invalidate readers of the immutable capture.
    friend bool sameCapture(const CaptureHistoryRecord& first, const CaptureHistoryRecord& second) {
        return first.contentKind == second.contentKind && first.id == second.id &&
               first.createdUtc == second.createdUtc && first.canvasBounds == second.canvasBounds &&
               first.selection == second.selection && first.displays == second.displays &&
               first.result == second.result && first.canvasBytes == second.canvasBytes &&
               first.totalBytes == second.totalBytes && first.source == second.source &&
               first.scrolling == second.scrolling &&
               first.desktopGeometry == second.desktopGeometry &&
               first.cursorVisible == second.cursorVisible &&
               first.cursorAvailable == second.cursorAvailable;
    }

    friend bool operator==(const CaptureHistoryRecord& first, const CaptureHistoryRecord& second) {
        return first.favorite == second.favorite && sameCapture(first, second);
    }
};

struct CaptureHistorySnapshot {
    quint64 revision = 0;
    QVector<CaptureHistoryRecord> records;
};

// Pending selections and persisted records share the same identity and desktop mapping.
[[nodiscard]] inline CaptureHistoryRecord captureHistoryMetadata(const CaptureHistoryDraft& draft) {
    CaptureHistoryRecord record;
    record.contentKind = draft.contentKind;
    record.id = draft.id;
    record.createdUtc = draft.createdUtc;
    record.canvasBounds = draft.canvasBounds;
    record.selection = draft.selection;
    record.source = draft.source;
    record.scrolling = draft.scrolling;
    record.desktopGeometry = draft.desktopGeometry;
    record.cursorVisible = draft.cursorVisible;
    record.cursorAvailable = draft.cursorAvailable;
    record.canvasBytes = draft.canvasHistory.size();
    return record;
}

[[nodiscard]] inline bool captureHistoryNewestFirst(const CaptureHistoryRecord& first,
                                                    const CaptureHistoryRecord& second) {
    return first.createdUtc != second.createdUtc ? first.createdUtc > second.createdUtc
                                                 : first.id < second.id;
}

struct CaptureHistoryDisplayAsset {
    QString recordId;
    QString stableId;
    QString name;
    QSize imageSize;
    QUrl localFileUrl;

    friend bool operator==(const CaptureHistoryDisplayAsset& first,
                           const CaptureHistoryDisplayAsset& second) {
        return first.recordId == second.recordId && first.stableId == second.stableId &&
               first.name == second.name && first.imageSize == second.imageSize &&
               first.localFileUrl == second.localFileUrl;
    }
};

struct CaptureHistoryAssetSet {
    QString recordId;
    std::optional<CaptureHistoryResultAsset> result;
    QVector<CaptureHistoryDisplayAsset> displays;

    friend bool operator==(const CaptureHistoryAssetSet& first,
                           const CaptureHistoryAssetSet& second) {
        return first.recordId == second.recordId && first.result == second.result &&
               first.displays == second.displays;
    }
};

struct CaptureHistoryPayload {
    QByteArray canvasHistory;
    QVector<QImage> displayImages;
    QVector<QImage> cursorPatches;
};

struct HistoryRetentionLimits {
    static constexpr int MinimumRetentionDays = 1;
    static constexpr int MaximumRetentionDays = 365;
    static constexpr int MinimumEntries = 1;
    static constexpr int MaximumEntries = 1000;
    static constexpr int MinimumDiskMiB = 128;
    static constexpr int MaximumDiskMiB = 10240;

    int retentionDays = 7;
    int maxEntries = 100;
    int maxDiskMiB = 1024;
    bool keepPermanently = false;

    [[nodiscard]] bool isValid() const {
        return retentionDays >= MinimumRetentionDays && retentionDays <= MaximumRetentionDays &&
               maxEntries >= MinimumEntries && maxEntries <= MaximumEntries &&
               maxDiskMiB >= MinimumDiskMiB && maxDiskMiB <= MaximumDiskMiB;
    }

    friend bool operator==(const HistoryRetentionLimits&, const HistoryRetentionLimits&) = default;
};

struct CaptureHistoryPolicy : HistoryRetentionLimits {
    CaptureHistoryMode mode = CaptureHistoryMode::Full;
    friend bool operator==(const CaptureHistoryPolicy&, const CaptureHistoryPolicy&) = default;
};

struct CaptureHistoryUsage {
    int entryCount = 0;
    qint64 recordBytes = 0;
    qint64 indexBytes = 0;
    qint64 pendingDeletionBytes = 0;
    qint64 totalBytes = 0;

    friend bool operator==(const CaptureHistoryUsage& first, const CaptureHistoryUsage& second) {
        return first.entryCount == second.entryCount && first.recordBytes == second.recordBytes &&
               first.indexBytes == second.indexBytes &&
               first.pendingDeletionBytes == second.pendingDeletionBytes &&
               first.totalBytes == second.totalBytes;
    }
};

struct CaptureHistoryPublishResult {
    StorageResult storage;
    CaptureHistoryRecord record;
};
} // namespace snow_shot::storage

#endif // SNOW_SHOT_STORAGE_CAPTUREHISTORYTYPES_H
