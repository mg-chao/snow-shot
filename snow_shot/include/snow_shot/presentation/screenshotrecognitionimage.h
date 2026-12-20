#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTRECOGNITIONIMAGE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTRECOGNITIONIMAGE_H

#include "snow_shot/presentation/screenshotocrtranslationspace.h"
#include "snow_shot/presentation/screenshottextannotationrenderer.h"
#include <QFont>
#include <QImage>
#include <functional>
#include <optional>

// Value snapshot: images and line containers use Qt copy-on-write; no session or widget references.
struct ScreenshotRecognitionImageSnapshot final {
    struct TranslationBackground {
        bool solidFill = false;
        QColor tint;
    };

    QImage image;
    QRectF canvasRect;
    QImage filteredImage;
    QRectF filteredCanvasRect;
    QVector<ScreenshotOcrLine> lines;
    QFont font;
    QColor textColor;
    qreal outputOpacity = 1.0;
    std::optional<QRectF> visibleCanvasRect = std::nullopt;
    ScreenshotTextAnnotationRenderSnapshot textAnnotations;
    bool displayedBackgroundOnly = false;
    QTransform filteredToCanvas = {};
    ScreenshotOcrColorCache colorCache{};
    std::shared_ptr<const snow_shot::presentation::TranslationSpace> translationSpace{};
    // A clipboard copy can contain newer text than the last displayed placement.
    std::optional<snow_shot::presentation::TranslationLayoutInput> translationPlacement{};
    std::optional<TranslationBackground> translationBackground = std::nullopt;

    // Worker only. Fit in the source canvas using the final ink of the displayed lines.
    [[nodiscard]] bool fitTranslation(const snow_shot::presentation::TranslationLayoutInput& source,
                                      const std::function<bool()>& cancelled);
};

// Paints filtered pixels, recognized text and persistent marks, in that order, over an
// existing backdrop. The caller owns clipping, output opacity and result appearance.
// canvasToPainter maps into the painter's current logical coordinates (before its transform).
// An omitted upscaling mode inherits the painter's sampling hint.
[[nodiscard]] bool paintScreenshotRecognitionOverlay(
    QPainter& painter, const ScreenshotRecognitionImageSnapshot& snapshot,
    const QTransform& canvasToPainter, const std::function<bool()>& cancelled = {},
    std::optional<Qt::TransformationMode> upscalingMode = std::nullopt);

[[nodiscard]] QImage
renderScreenshotRecognitionImage(const ScreenshotRecognitionImageSnapshot& snapshot,
                                 const std::function<bool()>& cancelled = {});

#endif
