#include "snow_shot/presentation/screenshotcolorpickerwindow.h"
#include "widgets/detail/top_level_popup_window.h"

#include "snow_shot/presentation/screenshotcapturepixels.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/platform/screenshotnative.h"
#include "snow_shot/presentation/screenshotguidelinerendering.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QBackingStore>
#include <QFont>
#include <QFontMetrics>
#include <QEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWindow>
#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace {
constexpr int kPreviewScale = 12;
constexpr int kPreviewPickerSize = 11;
constexpr int kPreviewCanvasSize = kPreviewScale * kPreviewPickerSize;
constexpr int kPanelPadding = 4;
constexpr int kPanelRadius = 6;
constexpr int kContentGap = 4;
constexpr int kTextVerticalOffset = 1;
// Keep the compact single-line layout; long coordinates are elided when painted.
constexpr int kTextHeight = 20;
constexpr int kTextPixelSize = 13;
constexpr int kColorTextHeight = 24;
constexpr int kCenterPixelBorderWidth = 1;
constexpr int kShadowMargin = 10;
constexpr int kShadowBlurRadius = 8;
constexpr int kCursorGap = 16;

const QColor kFallbackPanelBackground(255, 255, 255);
const QColor kFallbackPanelTextColor(38, 38, 38);
const QColor kShadowColor(0, 0, 0, 28);

Qt::WindowFlags colorPickerWindowFlags() {
    // The panel paints its own shadow. Cocoa otherwise builds a native shadow from
    // every non-transparent pixel and outlines that painted shadow with a hard
    // border, the same failure Message had on the recognition surface.
    return Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
           Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput |
           Qt::NoDropShadowWindowHint;
}

QColor panelBackgroundForTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme) {
    if (scheme.alias.surfaceBg.isValid()) {
        return scheme.alias.surfaceBg;
    }
    if (scheme.map.colorBgContainer.isValid()) {
        return scheme.map.colorBgContainer;
    }
    return kFallbackPanelBackground;
}

QColor panelTextColorForTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme) {
    if (scheme.alias.textPrimary.isValid()) {
        return scheme.alias.textPrimary;
    }
    if (scheme.map.colorText.isValid()) {
        return scheme.map.colorText;
    }
    return kFallbackPanelTextColor;
}

int normalizedHue(qreal hue) {
    if (std::isnan(hue) || hue < 0.0) {
        return 0;
    }
    return qRound(hue);
}

QColor readableTextColor(const QColor& color) {
    if (!color.isValid()) {
        return QColor(255, 255, 255, 217);
    }

    return color.red() > 128 || color.green() > 128 || color.blue() > 128
               ? QColor(0, 0, 0, 224)
               : QColor(255, 255, 255, 217);
}

QString fitText(const QFont& font, const QString& text, int width) {
    QFontMetrics metrics(font);
    if (metrics.horizontalAdvance(text) <= width) {
        return text;
    }
    return metrics.elidedText(text, Qt::ElideRight, width);
}

int premultipliedComponent(int value, int alpha) {
    return (value * alpha + 127) / 255;
}

QRgb premultipliedArgb(const ScreenshotCapturePixel& pixel) {
    return qRgba(premultipliedComponent(pixel.red, pixel.alpha),
                 premultipliedComponent(pixel.green, pixel.alpha),
                 premultipliedComponent(pixel.blue, pixel.alpha), pixel.alpha);
}

QPainterPath bottomRoundedRectPath(const QRectF& rect, qreal radius) {
    const qreal cornerRadius = std::min<qreal>(radius, std::min(rect.width(), rect.height()) / 2.0);

    QPainterPath path;
    path.moveTo(rect.topLeft());
    path.lineTo(rect.topRight());
    path.lineTo(rect.right(), rect.bottom() - cornerRadius);
    path.quadTo(rect.bottomRight(), QPointF(rect.right() - cornerRadius, rect.bottom()));
    path.lineTo(rect.left() + cornerRadius, rect.bottom());
    path.quadTo(rect.bottomLeft(), QPointF(rect.left(), rect.bottom() - cornerRadius));
    path.lineTo(rect.topLeft());
    path.closeSubpath();
    return path;
}

QPainterPath topRoundedRectPath(const QRectF& rect, qreal radius) {
    const qreal cornerRadius = std::min<qreal>(radius, std::min(rect.width(), rect.height()) / 2.0);

    QPainterPath path;
    path.moveTo(rect.left(), rect.top() + cornerRadius);
    path.quadTo(rect.topLeft(), QPointF(rect.left() + cornerRadius, rect.top()));
    path.lineTo(rect.right() - cornerRadius, rect.top());
    path.quadTo(rect.topRight(), QPointF(rect.right(), rect.top() + cornerRadius));
    path.lineTo(rect.bottomRight());
    path.lineTo(rect.bottomLeft());
    path.lineTo(rect.left(), rect.top() + cornerRadius);
    path.closeSubpath();
    return path;
}
} // namespace

ScreenshotColorPickerWindow::ScreenshotColorPickerWindow(QWidget* parent)
    : QWidget(parent, colorPickerWindowFlags()) {
    if (snow_shot::storage::ApplicationStorage::instance().isInitialized()) {
        m_relativeCoordinates =
            snow_shot::storage::ScreenshotUiSettings().colorPickerCoordinateMode() ==
            QStringLiteral("relative");
        const QString format = snow_shot::storage::ScreenshotUiSettings().colorPickerFormat();
        if (format == QStringLiteral("hex_without_hash")) {
            m_colorFormat = ColorFormat::HexWithoutHash;
        } else if (format == QStringLiteral("rgb")) {
            m_colorFormat = ColorFormat::Rgb;
        } else if (format == QStringLiteral("hsl")) {
            m_colorFormat = ColorFormat::Hsl;
        }
    }
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAutoFillBackground(false);
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setFixedSize(sizeHint());

    const auto& themeManager = snow_shot::presentation::styles::ThemeManager::instance();
    const auto applyTheme =
        [this](const snow_shot::presentation::styles::ThemeColorScheme& scheme) {
            const QColor panelBackground = panelBackgroundForTheme(scheme);
            const QColor panelTextColor = panelTextColorForTheme(scheme);
            if (m_panelBackground == panelBackground && m_panelTextColor == panelTextColor) {
                return;
            }
            m_panelBackground = panelBackground;
            m_panelTextColor = panelTextColor;
            m_panelImage = {};
            update();
        };
    applyTheme(themeManager.themeColorScheme());
    connect(&themeManager, &snow_shot::presentation::styles::ThemeManager::themeChanged, this,
            applyTheme);

    hide();
}

void ScreenshotColorPickerWindow::setOwnerWindow(QWidget* owner) {
    if (parentWidget() == owner && isWindow()) {
        return;
    }
#if defined(SNOW_SHOT_BENCH_INTERNALS)
    ++m_workCounters.ownerChanges;
#endif

    hidePicker();
    m_preparedSurfaceDevicePixelRatio = 0.0;
    setParent(owner, colorPickerWindowFlags());
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_ShowWithoutActivating, true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    setFocusPolicy(Qt::NoFocus);

    if (owner == nullptr) {
        return;
    }

    setScreen(owner->screen());
    // The initial native geometry must also belong to the owner's monitor.
    // Leaving it at (0, 0) can select another monitor's DPI before first reveal.
    move(owner->mapToGlobal(owner->rect().center()) - rect().center());
    if (owner->windowHandle() == nullptr) {
        static_cast<void>(owner->winId());
    }
    // winId() sets WA_NativeWindow and forces the picker's canvas siblings to
    // become native too. Cocoa can then lose their hover events beneath this
    // input-transparent tool. Create only this top-level surface instead.
    create();
    adqt::widgets::detail::setTopLevelToolTransientParent(this, owner);
}

void ScreenshotColorPickerWindow::prepareNativeSurface() {
    if (isVisible()) {
        return;
    }

    ensurePolished();
    create();
    QBackingStore* store = backingStore();
    const qreal dpr = devicePixelRatioF();
    if (store == nullptr ||
        (store->size() == size() && qFuzzyCompare(m_preparedSurfaceDevicePixelRatio, dpr))) {
        return;
    }

    // create() creates the platform window, but does not allocate its pixels.
    // Allocate and initialize the backing store while capture is in flight.
    // Do not show or flush the window: it must remain absent from the desktop.
    store->resize(size());
    store->beginPaint(rect());
    {
        QPainter painter(store->paintDevice());
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(rect(), Qt::transparent);
    }
    store->endPaint();
    m_preparedSurfaceDevicePixelRatio = dpr;
}

void ScreenshotColorPickerWindow::resetForNewCapture() {
    m_captureImage = QImage();
    m_cursorPatch = {};
    m_physicalRect = QRect();
    m_previewImage = QImage();
    m_currentPhysicalPoint = QPoint();
    m_displayValues = {};
    m_positionText.reset();
    m_currentColor = QColor();
    m_hasCurrentColor = false;
    m_previewDirty = true;
    hidePicker();
}

void ScreenshotColorPickerWindow::setCaptureImage(const QImage& image, const QRect& physicalRect,
                                                  const ScreenshotCursorPatch& cursor) {
    const auto patch = cursor.fits(image) ? cursor : ScreenshotCursorPatch{};
    if (m_captureImage.cacheKey() == image.cacheKey() && m_physicalRect == physicalRect &&
        m_cursorPatch.image.cacheKey() == patch.image.cacheKey() &&
        m_cursorPatch.pixelRect == patch.pixelRect)
        return;
    m_captureImage = image;
    m_cursorPatch = patch;
    m_physicalRect = physicalRect;
    m_hasCurrentColor = false;
    m_previewDirty = true;
}

void ScreenshotColorPickerWindow::updatePicker(
    const QPoint& physicalPoint, const QPointF& overlayLocalPosition, bool visible,
    std::optional<ScreenshotCoordinateDisplayValues> displayValues) {
    if (m_captureImage.isNull() || m_physicalRect.isNull()) {
        hidePicker();
        return;
    }

    const bool previewChanged =
        visible ? updatePreview(physicalPoint) : updateColorSample(physicalPoint);
    setDisplayValues(displayValues.value_or(ScreenshotCoordinateDisplayValues{
        QPointF(m_currentPhysicalPoint), ScreenshotSelectionDisplayUnit::PhysicalPixels, false}));
    if (!visible) {
        hidePicker();
        return;
    }
    static_cast<void>(updatePosition(overlayLocalPosition));

    const bool wasVisible = isVisible();
    if (!wasVisible) {
        show();
        raise();
    }
    if (previewChanged) {
        update();
    }
}

QPointF ScreenshotColorPickerWindow::displayPosition() const {
    return m_relativeCoordinates && m_displayValues.relativePosition
               ? *m_displayValues.relativePosition
               : m_displayValues.position;
}

void ScreenshotColorPickerWindow::setDisplayValues(ScreenshotCoordinateDisplayValues values) {
    // The readout uses whole pixels. Keep both modes current, but only repaint the active one.
    values.position = QPointF(std::round(values.position.x()), std::round(values.position.y()));
    if (values.relativePosition) {
        values.relativePosition = QPointF(std::round(values.relativePosition->x()),
                                          std::round(values.relativePosition->y()));
    }
    const QPointF previous = displayPosition();
    m_displayValues = values;
    if (previous != displayPosition()) {
        m_positionText.reset();
        if (isVisible())
            update();
    }
}

QString ScreenshotColorPickerWindow::currentPositionText() const {
    if (m_positionText)
        return *m_positionText;
    const QPointF position = displayPosition();
    const QString x = QStringLiteral("X: %1").arg(screenshotSelectionDisplayValue(position.x()));
    const QString y = QStringLiteral("Y: %1").arg(screenshotSelectionDisplayValue(position.y()));
    m_positionText = x + QLatin1Char(' ') + y;
    return *m_positionText;
}

void ScreenshotColorPickerWindow::hidePicker() {
    if (!isHidden())
        hide();
}

bool ScreenshotColorPickerWindow::event(QEvent* event) {
#ifdef Q_OS_MACOS
    if ((event->type() == QEvent::WinIdChange || event->type() == QEvent::Show) &&
        internalWinId() != 0) {
        snow_shot::platform::configureScreenshotColorPickerWindow(this);
    }
#endif
    return QWidget::event(event);
}

bool ScreenshotColorPickerWindow::nativeEvent(const QByteArray& eventType, void* message,
                                              qintptr* result) {
    adqt::widgets::detail::constrainTopLevelToolStackingToOwner(this, message);
    return QWidget::nativeEvent(eventType, message, result);
}

void ScreenshotColorPickerWindow::setCenterGuideLineColor(const QColor& color, bool adaptive) {
    const QColor next = color.isValid() ? color : QColor(0, 0, 0, 0);
    if (m_centerGuideLineColor == next && m_adaptiveGuideColors == adaptive) {
        return;
    }
    const bool visible = isVisible();
    const QColor previous = visible ? effectiveCenterGuideLineColor() : QColor();
    m_centerGuideLineColor = next;
    m_adaptiveGuideColors = adaptive;
    if (visible && previous != effectiveCenterGuideLineColor()) {
        update();
    }
}

QColor ScreenshotColorPickerWindow::effectiveCenterGuideLineColor() const {
    return m_adaptiveGuideColors && m_hasCurrentColor
               ? adaptiveScreenshotGuideColor(m_centerGuideLineColor, m_currentColor)
               : m_centerGuideLineColor;
}

void ScreenshotColorPickerWindow::toggleCoordinateMode() {
    m_relativeCoordinates = !m_relativeCoordinates;
    m_positionText.reset();
    if (snow_shot::storage::ApplicationStorage::instance().isInitialized()) {
        static_cast<void>(snow_shot::storage::ScreenshotUiSettings().setColorPickerCoordinateMode(
            m_relativeCoordinates ? QStringLiteral("relative") : QStringLiteral("global")));
    }
    update();
}

void ScreenshotColorPickerWindow::cycleColorFormat() {
    QString format;
    switch (m_colorFormat) {
    case ColorFormat::Hex:
        m_colorFormat = ColorFormat::HexWithoutHash;
        format = QStringLiteral("hex_without_hash");
        break;
    case ColorFormat::HexWithoutHash:
        m_colorFormat = ColorFormat::Rgb;
        format = QStringLiteral("rgb");
        break;
    case ColorFormat::Rgb:
        m_colorFormat = ColorFormat::Hsl;
        format = QStringLiteral("hsl");
        break;
    case ColorFormat::Hsl:
    default:
        m_colorFormat = ColorFormat::Hex;
        format = QStringLiteral("hex");
        break;
    }
    if (snow_shot::storage::ApplicationStorage::instance().isInitialized()) {
        static_cast<void>(snow_shot::storage::ScreenshotUiSettings().setColorPickerFormat(format));
    }
    update();
}

QString ScreenshotColorPickerWindow::currentColorText() const {
    return m_hasCurrentColor ? formatColor(m_currentColor) : QString();
}

bool ScreenshotColorPickerWindow::hasCurrentColor() const {
    return m_hasCurrentColor;
}

QSize ScreenshotColorPickerWindow::sizeHint() const {
    const int panelWidth = kPanelPadding * 2 + kPreviewCanvasSize;
    const int panelHeight = kPanelPadding + kPreviewCanvasSize + kContentGap + kTextVerticalOffset +
                            kTextHeight + kContentGap + kTextVerticalOffset + kColorTextHeight +
                            kPanelPadding;
    return QSize(panelWidth + kShadowMargin * 2, panelHeight + kShadowMargin * 2);
}

void ScreenshotColorPickerWindow::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange || event->type() == QEvent::FontChange) {
        m_positionText.reset();
        update();
    }
}

const QImage& ScreenshotColorPickerWindow::panelImage() {
    // Only the preview, guides and readouts change with the pointer. Rasterize the
    // translucent panel and shadow once per theme and physical surface size.
    const qreal dpr = devicePixelRatioF();
    const QSize pixels = (QSizeF(size()) * dpr).toSize();
    if (m_panelImage.size() == pixels && m_panelImage.devicePixelRatio() == dpr)
        return m_panelImage;

    m_panelImage = QImage(pixels, QImage::Format_ARGB32_Premultiplied);
    m_panelImage.setDevicePixelRatio(dpr);
    m_panelImage.fill(Qt::transparent);
    QPainter painter(&m_panelImage);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QRectF panel = panelRect();
    for (int step = kShadowBlurRadius; step >= 1; --step) {
        const qreal progress = static_cast<qreal>(kShadowBlurRadius - step + 1) /
                               static_cast<qreal>(kShadowBlurRadius);
        QColor shadow = kShadowColor;
        shadow.setAlphaF(static_cast<float>(std::clamp<qreal>(
            static_cast<qreal>(kShadowColor.alpha()) / 255.0 * std::pow(progress, 1.45), 0.0,
            1.0)));
        painter.setPen(QPen(shadow, 1.0));
        painter.setBrush(Qt::NoBrush);
        const QRectF shadowRect = panel.adjusted(-step, -step, step, step);
        painter.drawRoundedRect(shadowRect, kPanelRadius + step, kPanelRadius + step);
    }

    QPainterPath panelPath;
    panelPath.addRoundedRect(panel, kPanelRadius, kPanelRadius);
    painter.fillPath(panelPath, m_panelBackground);
    return m_panelImage;
}

void ScreenshotColorPickerWindow::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.drawImage(QPoint(), panelImage());
    const QRectF preview = previewRect();
    const QPainterPath previewPath = topRoundedRectPath(preview, kPanelRadius);
    painter.save();
    painter.setClipPath(previewPath);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    if (!m_previewImage.isNull()) {
        painter.drawImage(preview, m_previewImage);
    }
    painter.restore();

    constexpr int kPreviewCenterOffset = (kPreviewPickerSize / 2) * kPreviewScale;
    const qreal previewCenterOffset = static_cast<qreal>(kPreviewCenterOffset);
    const QRectF centerRect(preview.left() + previewCenterOffset,
                            preview.top() + previewCenterOffset, kPreviewScale, kPreviewScale);
    paintScreenshotColorPickerCenterGuideLines(painter, preview, centerRect,
                                               effectiveCenterGuideLineColor());
    const QColor markerColor = readableTextColor(m_currentColor);
    painter.setPen(QPen(markerColor, kCenterPixelBorderWidth));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(centerRect.adjusted(0.5, 0.5, -0.5, -0.5), 2.0, 2.0);

    QFont textFont = font();
    textFont.setPixelSize(kTextPixelSize);
    painter.setFont(textFont);
    painter.setPen(m_panelTextColor);
    const QString positionText = currentPositionText();
    painter.drawText(positionTextRect(), Qt::AlignCenter,
                     fitText(textFont, positionText, positionTextRect().toAlignedRect().width()));

    const QRectF colorRect = colorTextRect();
    QColor swatch = m_currentColor.isValid() ? m_currentColor : QColor(0, 0, 0);
    painter.setPen(Qt::NoPen);
    painter.setBrush(swatch);
    painter.fillPath(bottomRoundedRectPath(colorRect, kPanelRadius), swatch);

    painter.setPen(readableTextColor(swatch));
    const QString colorText = currentColorText();
    painter.drawText(colorRect.adjusted(4.0, 0.0, -4.0, 0.0), Qt::AlignCenter,
                     fitText(textFont, colorText, colorRect.toAlignedRect().width() - 8));
}

bool ScreenshotColorPickerWindow::updateColorSample(const QPoint& physicalPoint) {
    if (m_captureImage.isNull() || m_physicalRect.isNull()) {
        return false;
    }

    const QPoint imagePoint = screenshotClampedCaptureImagePoint(
        m_captureImage, physicalPoint - m_physicalRect.topLeft());
    const QPoint nextPhysicalPoint = m_physicalRect.topLeft() + imagePoint;
    if (m_hasCurrentColor && m_currentPhysicalPoint == nextPhysicalPoint) {
        return false;
    }
    m_currentPhysicalPoint = nextPhysicalPoint;
    // A same-point reveal must rebuild the neighborhood after hidden sampling.
    m_previewDirty = true;
    const auto centerPixel = m_cursorPatch.sample(m_captureImage, imagePoint);
    m_currentColor = QColor(centerPixel.red, centerPixel.green, centerPixel.blue, 255);
    m_hasCurrentColor = true;
#if defined(SNOW_SHOT_BENCH_INTERNALS)
    ++m_workCounters.samples;
#endif
    return true;
}

bool ScreenshotColorPickerWindow::updatePreview(const QPoint& physicalPoint) {
    static_cast<void>(updateColorSample(physicalPoint));
    if (!m_hasCurrentColor || !m_previewDirty) {
        return false;
    }
    const int maxImageX = std::max(0, m_captureImage.width() - 1);
    const int maxImageY = std::max(0, m_captureImage.height() - 1);
    const int imageX = m_currentPhysicalPoint.x() - m_physicalRect.left();
    const int imageY = m_currentPhysicalPoint.y() - m_physicalRect.top();

    if (m_previewImage.isNull()) {
        m_previewImage =
            QImage(kPreviewPickerSize, kPreviewPickerSize, QImage::Format_ARGB32_Premultiplied);
    }

    const int halfPicker = kPreviewPickerSize / 2;
    for (int y = 0; y < kPreviewPickerSize; ++y) {
        auto* previewLine = reinterpret_cast<QRgb*>(m_previewImage.scanLine(y));
        for (int x = 0; x < kPreviewPickerSize; ++x) {
            const int sourceX = std::clamp(imageX + x - halfPicker, 0, maxImageX);
            const int sourceY = std::clamp(imageY + y - halfPicker, 0, maxImageY);
            previewLine[x] =
                premultipliedArgb(m_cursorPatch.sample(m_captureImage, {sourceX, sourceY}));
        }
    }

    m_previewDirty = false;
#if defined(SNOW_SHOT_BENCH_INTERNALS)
    ++m_workCounters.previews;
#endif
    return true;
}

bool ScreenshotColorPickerWindow::updatePosition(const QPointF& overlayLocalPosition) {
    QWidget* owner = parentWidget();
    const QSize ownSize = size();
    const QSize panelSize(std::max(1, ownSize.width() - kShadowMargin * 2),
                          std::max(1, ownSize.height() - kShadowMargin * 2));
    QPoint cursorPosition = overlayLocalPosition.toPoint();
    QRect bounds;
    if (owner != nullptr) {
        const QPoint ownerOrigin = owner->mapToGlobal(QPoint());
        cursorPosition += ownerOrigin;
        bounds = QRect(ownerOrigin, owner->size());
    }
    const QPoint panelPosition = ScreenshotGeometryMapper::cursorPanelPosition(
        cursorPosition, panelSize, bounds, kCursorGap);
    const QPoint targetPosition = panelPosition - QPoint(kShadowMargin, kShadowMargin);
    if (pos() == targetPosition) {
        return false;
    }

#if defined(SNOW_SHOT_BENCH_INTERNALS)
    ++m_workCounters.moves;
#endif
    move(targetPosition);
    return true;
}

QString ScreenshotColorPickerWindow::formatColor(const QColor& color) const {
    const QColor rgbColor = color.toRgb();
    switch (m_colorFormat) {
    case ColorFormat::Rgb:
        return QStringLiteral("rgb(%1, %2, %3)")
            .arg(rgbColor.red())
            .arg(rgbColor.green())
            .arg(rgbColor.blue());
    case ColorFormat::Hsl: {
        const QColor hsl = rgbColor.toHsl();
        const qreal saturation = static_cast<qreal>(hsl.hslSaturationF()) * 100.0;
        const qreal lightness = static_cast<qreal>(hsl.lightnessF()) * 100.0;
        return QStringLiteral("hsl(%1, %2%, %3%)")
            .arg(normalizedHue(static_cast<qreal>(hsl.hslHueF()) * 360.0))
            .arg(QString::number(saturation, 'f', 1))
            .arg(QString::number(lightness, 'f', 1));
    }
    case ColorFormat::HexWithoutHash:
        return rgbColor.name(QColor::HexRgb).mid(1).toUpper();
    case ColorFormat::Hex:
    default:
        return rgbColor.name(QColor::HexRgb).toUpper();
    }
}

QRectF ScreenshotColorPickerWindow::panelRect() const {
    return QRectF(kShadowMargin + 0.5, kShadowMargin + 0.5, width() - kShadowMargin * 2,
                  height() - kShadowMargin * 2);
}

QRectF ScreenshotColorPickerWindow::previewRect() const {
    const QRectF panel = panelRect();
    return QRectF(panel.left() + kPanelPadding, panel.top() + kPanelPadding, kPreviewCanvasSize,
                  kPreviewCanvasSize);
}

QRectF ScreenshotColorPickerWindow::positionTextRect() const {
    const QRectF preview = previewRect();
    return QRectF(preview.left(), preview.bottom() + kContentGap + kTextVerticalOffset,
                  kPreviewCanvasSize, kTextHeight);
}

QRectF ScreenshotColorPickerWindow::colorTextRect() const {
    const QRectF position = positionTextRect();
    return QRectF(position.left(), position.bottom() + kContentGap + kTextVerticalOffset,
                  kPreviewCanvasSize, kColorTextHeight);
}
