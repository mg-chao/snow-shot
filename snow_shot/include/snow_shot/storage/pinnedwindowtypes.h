#ifndef SNOW_SHOT_STORAGE_PINNEDWINDOWTYPES_H
#define SNOW_SHOT_STORAGE_PINNEDWINDOWTYPES_H

#include "pinnedwindowplacement.h"
#include "pinnedsourceidentity.h"
#include "pinnedtextstyle.h"
#include "capturehistorytypes.h"
#include "snow_shot/image/screenshotanimationsource.h"
#include <QByteArray>
#include <QDateTime>
#include <QImage>
#include <QMap>
#include <QRect>
#include "snow_shot/image/screenshotregiongeometry.h"
#include <QRectF>
#include <QSize>
#include <QString>
#include <QTransform>
#include <optional>

namespace snow_shot::storage {

// Outline in a reference screenshot raster of sourceSize pixels. The displayed
// image may have a higher backing resolution (for example, a Retina capture).
// Effects are baked into the source image. Retain the outline for window decoration
// and the source's transparency policy independently of subsequent canvas edits.
struct PinnedBorderAppearance final {
    QSize sourceSize;
    QRectF contentRect;
    qreal cornerRadius = 0.0;
    bool hasShadow = false;
    std::optional<ScreenshotRegionGeometry> region;
    bool hasBorder = false;

    friend bool operator==(const PinnedBorderAppearance&, const PinnedBorderAppearance&) = default;
};

struct PinnedWindowGroup final {
    QString id;
    QString name;
    bool builtIn = false;
};

enum class PinnedWindowSourceKind {
    ImageData,
    ClipboardText,
    ClipboardImageFile,
};

enum class PinnedWindowCreationSource {
    Other,
    Screenshot,
    ScreenshotHistory,
    Clipboard,
    SelectedFiles
};
enum class PinnedWindowCloseIntent { Preserve, Hide, Close, Destroy };

// Persisted and reserved group members without a presented window when Close was invoked.
enum class UnpresentedPinState { Hidden, AwaitingPresentation };
using UnpresentedPins = QMap<QString, UnpresentedPinState>;

enum class PinnedTextType { RecognitionResults, TranslationResults };
enum class PinnedTransparentLayerMode { ClickThrough, KeepTransparent, Checkerboard };

// These limits govern ignored records only.
struct PinnedWindowPolicy : HistoryRetentionLimits {
    bool enabled = true;
    friend bool operator==(const PinnedWindowPolicy&, const PinnedWindowPolicy&) = default;
};

struct PinnedWindowRecord final {
    PinnedSourceIdentity sourceIdentity;
    PinnedWindowCreationSource creationSource = PinnedWindowCreationSource::Other;
    QDateTime createdUtc;
    QDateTime lastClosedUtc;
    bool ignored = false;
    bool hidden = false;
    quint64 activitySequence = 0;
    QString id;
    QString groupId = QStringLiteral("default");
    PinnedWindowSourceKind sourceKind = PinnedWindowSourceKind::ImageData;
    // Selection masks and effects are baked into the image. Drawings stay in canvasSession.
    QImage image;
    std::shared_ptr<const ScreenshotAnimationSource> animationSource;
    int animationSpeedPercent = 100;
    bool animationPlaying = true;
    QString originalFilePath;
    QString originalFileName;
    // A pending imported file can be written or restored without its decoded raster.
    QByteArray originalFileBytes{};
    QString originalHtml;
    QString originalText;
    PinnedTextFormat textFormat = PinnedTextFormat::PlainText;
    std::optional<PinnedTextStyle> textStyle;
    double firstCreationTextDpi = 1.0;
    QRectF canvasSourceRect;
    QRectF contentCanvasRect;
    QRectF surfaceCanvasRect;
    QSize initialWindowSize;
    QSizeF exactInitialWindowSize;
    PinnedWindowPlacement placement;
    PinnedWindowPlacement preThumbnailPlacement;
    PinnedWindowPlacement hideToTopPlacement;
    // Window geometry snapshots in placement.units; image dimensions stay in image.
    QRect nativeGeometry;
    QString screenName;
    QString screenSerial;
    QRect screenLogicalGeometry;
    QRect screenWindowGeometry;
    // Informational backing scale. Restore preserves window units, independently
    // of the destination display backing scale.
    qreal screenDpi = 1.0;
    // Informational snapshot of the derived scale value at save time; restore
    // re-derives it from initialWindowSize and nativeGeometry instead.
    double scalePercent = 100.0;
    int opacityPercent = 100;
    int clickThroughOpacityPercent = 50;
    std::optional<QRectF> cropRect;
    QRect animationCropRect;
    QTransform imageTransform;
    int quarterTurns = 0;
    bool hideToTopMode = false;
    QRect hideToTopHandleNativeGeometry;
    int hideToTopAccentIndex = -1;
    bool thumbnailMode = false;
    bool clickThroughMode = false;
    bool lockedMode = false;
    bool alwaysOnTop = true;
    bool showBorder = true;
    bool showShadow = false;
    std::optional<PinnedTransparentLayerMode> transparentLayerMode;
    std::optional<PinnedBorderAppearance> borderAppearance;
    std::optional<bool> checkerboardEnabled;
    QRect preThumbnailNativeGeometry;
    QByteArray canvasSession;
    QByteArray recognitionResults;
    QByteArray textAnnotations;
    PinnedTextType textType = PinnedTextType::RecognitionResults;
    bool recognitionVisible = false;
    bool translationVisible = false;
    QDateTime updatedUtc;
};

} // namespace snow_shot::storage

#endif // SNOW_SHOT_STORAGE_PINNEDWINDOWTYPES_H
