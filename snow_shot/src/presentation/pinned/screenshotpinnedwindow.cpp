#include "snow_shot/presentation/imageeditingdocument.h"
#include "widgets/detail/window_modality.h"
#include "snow_shot/presentation/screenshotmanualsave.h"
#include "snow_shot/presentation/crosshaircursor.h"
#include "snow_shot/presentation/canvastexteditingpreferences.h"
#include "snow_shot/presentation/canvasdrawingpreferences.h"
#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/presentation/screenshotmessageservice.h"
#include "snow_shot/presentation/components/windowconfirmation.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/presentation/screenshotcontentdrop.h"
#include "snow_shot/shortcuts/shortcutbinding.h"
#include "snow_shot/presentation/windowcloseshortcut.h"
#include "snow_shot/presentation/cursormovementshortcuts.h"
#include "snow_shot/presentation/screenshotencodingsettings.h"
#include "widgets/detail/pointer_region.h"
#include "snow_shot/presentation/pinnedgeometry.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "screenshotpinnedaccessibility.h"
#include "screenshotpinnedcropgeometry.h"
#include "snow_shot/presentation/screenshotquicktextannotationtoolbar.h"
#include "screenshotpinnedexportgeometry.h"
#include "snow_shot/presentation/livewindowsource.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#ifdef Q_OS_WIN
#include "../../platform/windows/localwindowsurfaceowner.h"
#include <qt_windows.h>
#endif
#include "snow_shot/presentation/screenshotprintservice.h"
#include "snow_shot/presentation/screenshotairdropservice.h"
#include "../services/screenshotprintinteractionguard.h"
#include "snow_shot/presentation/automationrevision.h"
#include "snow_shot/app/mcp/mcpstylepatch.h"
#include "screenshotpinnedhidetotopcontroller.h"
#include "screenshotpinnedopacity.h"
#include "screenshotpinnedshakegesture.h"
#include "screenshotpinneddragexport.h"
#include "screenshotpinnedclickthroughgeometry.h"
#include "snow_shot/presentation/components/overlaycontrolbutton.h"
#include "snow_shot/presentation/components/overlayslider.h"
#include "screenshotpinnedcontrolspresence.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "snow_shot/presentation/shortcutdisplaytext.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
#include "snow_shot/presentation/pinnedwindowstackingcoordinator.h"
#include "snow_shot/presentation/pinnedwindowselectioncontroller.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/pinnedwindowrepository.h"

#include "snow_shot/app/editionfeatures.h"

#include "screenshotpinnednativegeometrycontroller.h"
#include "screenshotpinnedgeometrymapping.h"
#include "screenshotpinneddecorationrenderer.h"
#include <QScopedValueRollback>
#include <QFontMetrics>
#include <QAbstractButton>
#include <QPainterPath>
#include "screenshotpinnedresizegeometry.h"
#include "screenshotclipboardplacementgeometry.h"
#include "pinnedwindowplatform.h"
#include "screenshotpintoperfinstrumentation.h"
#include "snow_shot/platform/physicalcursor.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/screenshotcanvasrenderer.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshotdefaultstyles.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotimagefileservice.h"
#include "snow_shot/presentation/screenshotrecognitionfileexport.h"
#include "snow_shot/presentation/screenshotsaveasfiledialog.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotocrtexttransform.h"
#include "snow_shot/presentation/screenshotocrlayout.h"
#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"
#include "snow_shot/presentation/screenshotmessageservice.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/screenshotpinnedrenderpreparation.h"
#include "snow_shot/presentation/screenshotpinnedrecognition.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "snow_shot/presentation/screenshotoriginalimagepreviewwindow.h"
#include "snow_shot/presentation/screenshotimageconversionpersistence.h"
#include "snow_shot/presentation/screenshotrecognitionmodelpersistence.h"
#include "snow_shot/presentation/screenshottableeditor.h"
#include "snow_shot/presentation/screenshotpinnededitcontroller.h"
#include "snow_shot/presentation/screenshotfloatingtoolpalettewindow.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/presentation/screenshottoolpalettehost.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/presentation/screenshotanimationplayback.h"
#include "snow_shot/storage/settingsadapters.h"

#include "snow_draw_qt/snow_canvas_widget.h"

#include "antd_icons.h"
#include "theme/theme_manager.h"
#include "widgets/button.h"
#include "widgets/context_menu.h"
#include "widgets/message.h"
#include "widgets/modal.h"
#include "widgets/slider.h"
#include "../tools/screenshottoolpalettebuttons.h"
#include "snow_shot/presentation/components/icons/iconrenderutils.h"

#include <QActionGroup>
#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QChildEvent>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDragLeaveEvent>
#include <QDropEvent>
#include <QCloseEvent>
#include <QDataStream>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QCursor>
#include <QEnterEvent>
#include <QFrame>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineF>
#include <QMouseEvent>
#include <QMimeData>
#include <QMessageBox>
#include <QMoveEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QRegion>
#include <QSet>
#include <QSignalBlocker>
#include <QShowEvent>
#include <QSizePolicy>
#include <QTimer>
#include <QTextBrowser>
#include <QTextDocument>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWindow>
#include <QUrl>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <QJsonArray>
#include <QJsonDocument>
#include <cstdint>
#include <optional>
#include <utility>
#include <limits>

namespace {
QRectF contentViewport(const QRect& nativeContent, qreal scale) {
    if (!nativeContent.isValid())
        return {};
    const qreal inset = snow_shot::presentation::pinnedShadowMargin() / scale;
    return QRectF(QPointF(inset, inset), QSizeF(nativeContent.size()) / scale);
}

snow_shot::storage::PinnedWindowPlacement
decorationPlacement(snow_shot::storage::PinnedWindowPlacement placement, QScreen* fallback,
                    bool outward) {
    if (!placement.isValid())
        return placement;
    const QScreen* target = snow_shot::presentation::pinnedDisplay(placement, fallback);
    const qreal scale = snow_shot::storage::pinnedGeometryScale(
        target ? target->devicePixelRatio() : 1.0, placement.units);
    const int margin = snow_shot::presentation::pinnedShadowMargin(placement.units);
    const QSize size =
        outward ? snow_shot::presentation::pinnedOuterSize(placement.windowSize, placement.units)
                : snow_shot::presentation::pinnedContentRect(QRect(QPoint(), placement.windowSize),
                                                             placement.units)
                      .size();
    if (!size.isValid() || size.isEmpty())
        return {};
    const qreal offset = margin / scale;
    placement.position += QPointF(outward ? -offset : offset, outward ? -offset : offset);
    placement.windowSize = size;
    return placement;
}

QTransform imagePixelsToCanvasTransform(const QTransform& imageTransform,
                                        const QSize& transformedPixels, const QRectF& contentRect) {
    QTransform pixelsToCanvas;
    pixelsToCanvas.translate(contentRect.left(), contentRect.top());
    pixelsToCanvas.scale(
        transformedPixels.width() > 0 ? contentRect.width() / transformedPixels.width() : 1,
        transformedPixels.height() > 0 ? contentRect.height() / transformedPixels.height() : 1);
    return imageTransform * pixelsToCanvas;
}

QList<QKeyCombination> standardKeyCombinations(QKeySequence::StandardKey standardKey) {
    QList<QKeyCombination> combinations;
    for (const QKeySequence& sequence : QKeySequence::keyBindings(standardKey)) {
        if (sequence.count() == 1 && !combinations.contains(sequence[0])) {
            combinations.push_back(sequence[0]);
        }
    }
    return combinations;
}

QByteArray serializeRecognitionResults(const ScreenshotRecognitionResults& source) {
    auto results = source;
    sanitizeEditionRecognitionResults(results);
    snow_shot::presentation::promoteLegacyRecognitionModels(results);
    if (results.isEmpty()) {
        return {};
    }
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    // Pinned records do not store a Qt stream version alongside their recognition payload.
    // Preserve the existing wire format independently of the Qt version compiling this code.
    stream.setVersion(QDataStream::Qt_6_11);
    stream << results.key << quint8(results.text.has_value() ? 1 : 0)
           << quint8(results.table.has_value() ? 1 : 0) << quint8(results.qr.has_value() ? 1 : 0);
    if (results.text.has_value() && results.text->presentation != nullptr) {
        // Keep the count 64-bit to match existing payloads written with Qt 6's qsizetype.
        stream << results.text->error << results.text->presentation->selection
               << qint64(results.text->presentation->lines.size());
        for (const ScreenshotOcrLine& line : results.text->presentation->lines) {
            stream << line.text << line.confidence << line.quad
                   << quint8(line.direction == ScreenshotOcrTextDirection::Vertical ? 1 : 0);
        }
    } else if (results.text.has_value()) {
        stream << QString() << QRect() << qint64(0);
    }
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (results.table.has_value()) {
        // JSON model entries preserve empty text, but not QString's null representation.
        // Canonicalize empty legacy fields so binary snapshots remain stable after restoration.
        stream << results.table->html
               << (results.table->error.isEmpty() ? QStringLiteral("") : results.table->error)
               << (results.table->code.isEmpty() ? QStringLiteral("") : results.table->code)
               << results.table->httpStatus;
    }
#endif
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (results.qr.has_value()) {
        stream << results.qr->contents << results.qr->error;
    }
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (results.translatedText != nullptr && results.text.has_value() &&
        results.text->presentation != nullptr) {
        // Merged translations own their geometry and paragraph rendering metadata.
        stream << snow_shot::presentation::kTextTranslationPayloadMarker
               << snow_shot::presentation::kTextTranslationPayloadVersion
               << results.translatedTextComplete << results.translatedText->selection
               << qint64(results.translatedText->lines.size());
        for (const auto& line : results.translatedText->lines) {
            stream << line.text << line.confidence << line.quad
                   << quint8(line.direction == ScreenshotOcrTextDirection::Vertical ? 1 : 0)
                   << line.paragraph << line.sourceLineQuads << line.sourceLineIndices
                   << line.hasTranslationOutput();
        }
    }
#endif
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
    const QByteArray conversion = snow_shot::presentation::encodeImageConversions(results);
    if (!conversion.isEmpty()) {
        stream << snow_shot::presentation::kImageConversionPayloadMarker
               << snow_shot::presentation::kImageConversionPayloadVersion
               << quint32(conversion.size());
        stream.writeRawData(conversion.constData(), static_cast<int>(conversion.size()));
    }
#endif
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (results.latex && results.latex->succeeded()) {
        stream << quint32(0x4C415458) << quint8(2) << results.latex->latex << results.visibleLatex
               << results.latexDraft.has_value();
        if (results.latexDraft)
            stream << (results.latexDraft->isEmpty() ? QStringLiteral("") : *results.latexDraft);
    }
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    const QByteArray models = snow_shot::presentation::encodeRecognitionModels(results);
    if (!models.isEmpty()) {
        stream << snow_shot::presentation::kRecognitionModelPayloadMarker
               << snow_shot::presentation::kRecognitionModelPayloadVersion
               << quint32(models.size());
        stream.writeRawData(models.constData(), static_cast<int>(models.size()));
    }
#endif
    return bytes;
}

namespace pinned_platform = snow_shot::presentation;
namespace resize_geometry = screenshot_pinned_resize_geometry;
namespace outlined_icons = adqt::icons::antd::outlined;
namespace custom_outlined_icons = snow_shot::presentation::icons::custom::outlined;
using snow_shot::storage::PinnedTransparentLayerMode;

constexpr int kControlsInset = 16;
constexpr int kControlButtonSpacing = 8;
constexpr int kResizeHitWidth = 6;
constexpr int kThumbnailSize = 83;
constexpr int kThumbnailAnimationDurationMs = 150;
constexpr int kMinimumScalePercent = 10;
constexpr int kMaximumScalePercent = 500;
using screenshot_pinned_opacity::kMaximumOpacityPercent;
using screenshot_pinned_opacity::kMinimumOpacityPercent;
const QColor kDefaultPinnedBorderColor(219, 219, 219, 255);
const QColor kDefaultPinnedLockedBorderColor(250, 173, 20, 255);
const QColor kDefaultPinnedBorderActiveColor(105, 177, 255, 255);
const QColor kDefaultPinnedShadowColor(0xbf, 0xbf, 0xbf, 255);
const QColor kDefaultPinnedShadowActiveColor(105, 177, 255, 255);
const QColor kDefaultPinnedLockedShadowColor(250, 173, 20, 255);
constexpr auto kPinnedBorderColorProperty = "borderColor";
constexpr auto kPinnedShadowColorProperty = "shadowColor";

bool primaryDragForcesMove(const snow_shot::storage::ConfigurationStore& store) {
    using namespace snow_shot::mouse;
    // Force Move owns the press even when rectangular selection is enabled.
    return store.mouseAction(Category::Pinned, {Kind::Drag, Qt::LeftButton}) == Action::ForceMove;
}

bool textSelectionInProgress(const ScreenshotRecognitionWindow& content) {
    return content.textSelectionActive() || content.lineBoxSelectionActive();
}

QRect pinnedOuterResizeBounds(const QRect& content, qreal dpr) {
    if (!content.isValid())
        return {};
    const int width =
        std::min(qRound(kResizeHitWidth * dpr), pinned_platform::pinnedShadowMargin());
    return content.adjusted(-width, -width, width, width);
}

QColor pinnedTransparentInputFill(int opacityPercent) {
#ifdef Q_OS_WIN
    // QWidget truncates opacity to 8 bits when creating the native window.
    // Reach the layered blend's 128/255 round-up threshold even at that value.
    const int nativeOpacity = 255 * opacityPercent / 100;
    return QColor(0, 0, 0, qCeil(128.0 / nativeOpacity));
#else
    Q_UNUSED(opacityPercent);
    return QColor(0, 0, 0, 1);
#endif
}

constexpr auto kTranslationSourceProperty = "screenshotPinnedTranslationSource";
constexpr auto kShortcutDisplayProperty = "screenshotPinnedShortcutDisplay";
constexpr auto kRecognitionMessageKey = "screenshot-pinned-recognition-status";
constexpr auto kModelDownloadMessageKey = "screenshot-pinned-model-download-status";
constexpr auto kFullTextCopyMessageKey = "screenshot-pinned-ocr-copy";
constexpr auto kOcrTooLargeDescription = "Image size is too large";

void reprojectPinnedRecognitionImage(ScreenshotRecognitionImageSnapshot& snapshot,
                                     const QTransform& displayedToExportCanvas) {
    if (displayedToExportCanvas.isIdentity())
        return;
    for (auto& line : snapshot.lines) {
        line.quad = displayedToExportCanvas.map(line.quad);
        for (auto& quad : line.sourceLineQuads)
            quad = displayedToExportCanvas.map(quad);
    }
    if (!snapshot.filteredImage.isNull())
        snapshot.filteredToCanvas = displayedToExportCanvas;
}

enum class PinPaintMode {
    Control,
    Single,
};

PinPaintMode configuredPinPaintMode() {
#if defined(SNOW_SHOT_PIN_PERF_INSTRUMENTATION)
    static const PinPaintMode mode = [] {
        const QString configured = qEnvironmentVariable("SNOW_SHOT_PIN_PERF_PAINT_MODE");
        if (configured.compare(QStringLiteral("control"), Qt::CaseInsensitive) == 0) {
            return PinPaintMode::Control;
        }
        return PinPaintMode::Single;
    }();
    return mode;
#else
    return PinPaintMode::Single;
#endif
}

bool paintFirstFrameSynchronously() {
    return configuredPinPaintMode() == PinPaintMode::Single;
}

[[maybe_unused]] constexpr const char* kPinnedTranslations[] = {
    QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Enable annotation mode"),
    QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Move window"),
    QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Exit click-through mode"),
    QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Close"),
    QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Save as file"),
    QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Image size is too large"),
    QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "The pinned image could not be prepared"),
    QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "The pinned image copy could not be started"),
    QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "The pinned image save could not be started"),
};

QString translatePinnedText(const char* source) {
    return QCoreApplication::translate("ScreenshotPinnedWindow", source);
}

void showPinnedRecognitionMessage(QWidget* owner, const QString& message, bool error) {
    if (owner == nullptr || message.isEmpty()) {
        return;
    }
    adqt::widgets::AdMessage::Request request;
    request.key = QStringLiteral("screenshot-pinned-recognition-status");
    request.content = message;
    if (error) {
        adqt::widgets::AdMessageService::error(std::move(request), owner);
    } else {
        adqt::widgets::AdMessageService::warning(std::move(request), owner);
    }
}

void setActionTranslationSource(QAction* action, const char* source) {
    if (action != nullptr && source != nullptr && source[0] != '\0') {
        action->setProperty(kTranslationSourceProperty, QString::fromUtf8(source));
    }
}

void setWidgetTranslationSource(QWidget* widget, const char* source) {
    if (widget != nullptr && source != nullptr && source[0] != '\0') {
        widget->setProperty(kTranslationSourceProperty, QString::fromUtf8(source));
    }
}

// Moves a top-level surface into or out of the always-on-top band without
// recreating its native window when the platform backend supports it. The
// recorded Qt flags follow so a later platform update cannot resurrect the band.
void applyStaysOnTopFlag(QWidget* window, bool staysOnTop,
                         pinned_platform::PinnedWindowPlatform* platform = nullptr) {
    if (window == nullptr) {
        return;
    }
    const Qt::WindowFlags flags = staysOnTop ? window->windowFlags() | Qt::WindowStaysOnTopHint
                                             : window->windowFlags() & ~Qt::WindowStaysOnTopHint;
    if (flags == window->windowFlags()) {
        return;
    }
    if (platform == nullptr || !platform->setStaysOnTop(staysOnTop)) {
        if (QWindow* handle = window->windowHandle()) {
            handle->setFlags(flags);
        }
    }
    window->overrideWindowFlags(flags);
}

QList<QPointer<ScreenshotPinnedWindow>>& livePinnedWindows() {
    static QList<QPointer<ScreenshotPinnedWindow>> windows;
    return windows;
}

int& configuredPinnedBorderWidth() {
    static int width = 1;
    return width;
}

QColor& configuredPinnedBorderColor() {
    static QColor color = kDefaultPinnedBorderColor;
    return color;
}

QColor& configuredPinnedBorderActiveColor() {
    static QColor color = kDefaultPinnedBorderActiveColor;
    return color;
}

QColor& configuredPinnedLockedBorderColor() {
    static QColor color = kDefaultPinnedLockedBorderColor;
    return color;
}

QColor& configuredPinnedShadowColor() {
    static QColor color = kDefaultPinnedShadowColor;
    return color;
}

QColor& configuredPinnedShadowActiveColor() {
    static QColor color = kDefaultPinnedShadowActiveColor;
    return color;
}

QColor& configuredPinnedLockedShadowColor() {
    static QColor color = kDefaultPinnedLockedShadowColor;
    return color;
}

bool& configuredTrayEnabled() {
    static bool enabled = true;
    return enabled;
}

void setActionDisplayText(QAction* action, const QString& text) {
    if (action == nullptr) {
        return;
    }
    const QString shortcut = action->property(kShortcutDisplayProperty).toString();
    action->setText(shortcut.isEmpty() ? text : text + QLatin1Char('\t') + shortcut);
}

void setActionShortcutDisplay(QAction* action, const QString& shortcut) {
    if (action == nullptr) {
        return;
    }
    const QString label = action->text().section(QLatin1Char('\t'), 0, 0);
    action->setProperty(kShortcutDisplayProperty, shortcut);
    setActionDisplayText(action, label);
}

QTextBrowser* readOnlyRecognitionBrowserForFocus(QWidget* focusWidget) {
    for (QWidget* current = focusWidget; current != nullptr; current = current->parentWidget()) {
        if (auto* browser = qobject_cast<QTextBrowser*>(current)) {
            return browser->isReadOnly() ? browser : nullptr;
        }
    }
    return nullptr;
}

bool trayMenuShowsMainInterface() {
    if (!snow_shot::storage::ApplicationStorage::instance().isInitialized()) {
        return true;
    }
    return snow_shot::storage::TraySettings().menuOptions().contains(
        QStringLiteral("tray.show-main-window"));
}

QTransform normalizedImageTransform(const QTransform& transform, const QSize& sourceSize) {
    const QRectF bounds = transform.mapRect(QRectF(QPointF(), QSizeF(sourceSize)));
    QTransform normalized;
    normalized.setMatrix(transform.m11(), transform.m12(), transform.m13(), transform.m21(),
                         transform.m22(), transform.m23(), transform.dx() - bounds.left(),
                         transform.dy() - bounds.top(), transform.m33());
    return normalized;
}

// Let Qt route the entire embedded surface to a single drop target. In particular,
// text editors must not consume file URLs. Watch polish and subsequent changes so
// lazily created recognition editors participate too; separate tool windows do not.
class PinnedFileDropRouting final : public QObject {
  public:
    explicit PinnedFileDropRouting(QWidget* owner) : QObject(owner), m_owner(owner) {
        watch(owner);
    }

  private:
    void watch(QWidget* widget) {
        if (widget != m_owner && widget->window() != m_owner) {
            return;
        }
        widget->installEventFilter(this);
        if (widget != m_owner) {
            widget->setAcceptDrops(false);
        }
        const auto children = widget->findChildren<QWidget*>(Qt::FindDirectChildrenOnly);
        for (QWidget* child : children) {
            watch(child);
        }
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::ChildPolished) {
            auto* child = static_cast<QChildEvent*>(event)->child();
            if (auto* widget = qobject_cast<QWidget*>(child)) {
                watch(widget);
            }
        } else if (event->type() == QEvent::AcceptDropsChange && watched != m_owner) {
            auto* widget = qobject_cast<QWidget*>(watched);
            if (widget != nullptr && widget->window() == m_owner && widget->acceptDrops()) {
                widget->setAcceptDrops(false);
            }
        }
        return QObject::eventFilter(watched, event);
    }

    QWidget* m_owner;
};

// Keep the rim in physical pixels and above the canvas, independent of image rendering.
class PinnedDecorationFrame final : public QFrame {
  public:
    explicit PinnedDecorationFrame(QWidget* parent = nullptr) : QFrame(parent) {}

    void clearShadowCache() {
        m_shadowCache.clear();
    }

    void updateDecoration(const QRectF& outline, const QSizeF& radii, bool showBorder,
                          bool showShadow, const QColor& resizeFill) {
        QTransform toDevice;
        toDevice.scale(devicePixelRatioF(), devicePixelRatioF());
        const auto next =
            deviceGeometry(toDevice, outline, radii, showBorder, showShadow, resizeFill);
        if (m_stateValid && next == m_state && property("borderOutline").toRectF() == outline &&
            property("cornerRadii").toSizeF() == radii && !isHidden())
            return;
        const QRegion previousDamage = m_damage;
        m_state = next;
        m_stateValid = true;
        m_damage = decorationDamage(next);
        setProperty("borderOutline", outline);
        setProperty("cornerRadii", radii);
        setProperty("showBorder", showBorder);
        setProperty("showShadow", showShadow);
        // Changing only flags avoids QWidget show/hide invalidating the whole canvas.
        // The transparent layer remains present, even when both effects are disabled.
        setVisible(true);
        requestDamage(previousDamage.united(m_damage));
    }

    void updateBorderWidth() {
        if (!m_stateValid || !m_state.showBorder)
            return;
        const int width = m_state.configuredBorderWidth();
        if (width == m_state.borderWidth)
            return;
        const int damageWidth = std::max(width, m_state.borderWidth);
        m_state.borderWidth = width;
        m_damage = decorationDamage(m_state);
        requestDamage(
            logicalDamage(ScreenshotPinnedDecorationRenderer::damageRegion(
                              m_state.outline, m_state.radii, damageWidth, 0, m_state.outer),
                          m_state.dpr));
    }

    void updateColors(const QColor& border, const QColor& shadow) {
        const bool borderChanged = property(kPinnedBorderColorProperty).value<QColor>() != border;
        const bool shadowChanged = property(kPinnedShadowColorProperty).value<QColor>() != shadow;
        if (borderChanged)
            setProperty(kPinnedBorderColorProperty, border);
        if (shadowChanged)
            setProperty(kPinnedShadowColorProperty, shadow);
        if ((borderChanged && m_state.showBorder) || (shadowChanged && m_state.showShadow))
            requestDamage(m_damage);
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        if (!property("showBorder").toBool() && !property("showShadow").toBool())
            return;
        QColor color = property(kPinnedBorderColorProperty).value<QColor>();
        if (!color.isValid()) {
            color = kDefaultPinnedBorderColor;
        }

        QPainter painter(this);
        const QTransform surfaceTransform = painter.combinedTransform();
        const QRectF borderOutline = property("borderOutline").toRectF();
        const auto geometry = deviceGeometry(
            surfaceTransform, borderOutline, property("cornerRadii").toSizeF(),
            property("showBorder").toBool(), property("showShadow").toBool(), m_state.resizeFill);
        if (geometry.content.isEmpty() || (!geometry.showBorder && !geometry.showShadow))
            return;

        // Neutralize the whole combined transform (world transform plus the
        // paint device's scale, e.g. a backing store or QImage device pixel
        // ratio) so painter units become physical pixels of the paint device
        // and the integer fills below align exactly to the device grid.
        bool invertible = false;
        const QTransform toSurface = surfaceTransform.inverted(&invertible);
        if (!invertible) {
            return;
        }
        painter.setTransform(painter.transform() * toSurface);
        // A layered window only receives mouse input where its backing pixels have alpha.
        for (const QRect& band : geometry.resizeMargin())
            painter.fillRect(band, geometry.resizeFill);

        ScreenshotPinnedDecorationStyle style;
        style.borderWidth = geometry.showBorder ? geometry.borderWidth : 0;
        style.borderColor = color;
        style.shadowWidth = geometry.showShadow ? geometry.shadowWidth : 0;
        style.shadowColor = property(kPinnedShadowColorProperty).value<QColor>();
        if (property("cropped").toBool()) {
            style.cropMarkerExtent = qCeil(30 * devicePixelRatioF());
            const QColor marker = property("cropMarkerColor").value<QColor>();
            style.cropMarkerColor = marker.isValid() ? marker : QColor(128, 128, 128);
        }
        ScreenshotPinnedDecorationRenderer::render(painter, geometry.outline, geometry.radii, style,
                                                   geometry.outer, m_shadowCache);
    }

  private:
    struct DecorationState {
        QRect outer;
        QRect content;
        QRect outline;
        QSizeF radii = QSizeF(0, 0);
        int borderWidth = 1;
        int shadowWidth = 0;
        bool showBorder = false;
        bool showShadow = false;
        QColor resizeFill;
        qreal dpr = 1.0;
        bool operator==(const DecorationState&) const = default;

        int configuredBorderWidth() const {
            return ScreenshotPinnedGeometryMapping::physicalBorderWidth(
                configuredPinnedBorderWidth(), dpr, shadowWidth);
        }

        QRegion resizeMargin() const {
            if (!resizeFill.isValid())
                return {};
            return QRegion(pinnedOuterResizeBounds(content, dpr)) - QRegion(content);
        }
    };

    DecorationState deviceGeometry(const QTransform& transform, const QRectF& borderOutline,
                                   const QSizeF& cornerRadii, bool showBorder, bool showShadow,
                                   const QColor& resizeFill) const {
        DecorationState state;
        state.dpr = devicePixelRatioF();
        state.showBorder = showBorder;
        state.showShadow = showShadow;
        state.resizeFill = resizeFill;
        state.shadowWidth = pinned_platform::kPinnedGeometryUnits ==
                                    pinned_platform::PinnedGeometryUnits::LogicalPixels
                                ? qRound(snow_shot::presentation::pinnedShadowMargin() * state.dpr)
                                : snow_shot::presentation::pinnedShadowMargin();
        state.borderWidth = state.configuredBorderWidth();
        // Qt's integer dp backing store can overshoot the native client at fractional DPI.
        // Paint and damage use the same independently rounded device edges and native clip.
        const QRectF mappedExtent = transform.mapRect(QRectF(rect()));
        state.outer = ScreenshotPinnedGeometryMapping::roundedDeviceRect(mappedExtent);
        if (const auto* root = qobject_cast<ScreenshotPinnedWindow*>(window());
            root != nullptr && root->internalWinId() != 0) {
            QRect client = root->currentNativeGeometry();
            if (pinned_platform::kPinnedGeometryUnits ==
                pinned_platform::PinnedGeometryUnits::LogicalPixels)
                client.setSize(
                    QSize(qRound(client.width() * state.dpr), qRound(client.height() * state.dpr)));
            if (client.isValid() && !client.isEmpty()) {
                const ScreenshotPinnedGeometryMapping mapping(client, size(), state.dpr);
                state.outer = mapping.clippedDeviceRect(mappedExtent);
            }
        }
        state.content = state.outer.adjusted(state.shadowWidth, state.shadowWidth,
                                             -state.shadowWidth, -state.shadowWidth);
        state.outline = state.content;
        if (borderOutline.isValid()) {
            state.outline =
                ScreenshotPinnedGeometryMapping::roundedDeviceRect(transform.mapRect(borderOutline))
                    .intersected(state.content);
            if (state.outline.isEmpty())
                return state;
            const QSizeF normalizedRadii(
                std::isfinite(cornerRadii.width()) ? std::max(0.0, cornerRadii.width()) : 0.0,
                std::isfinite(cornerRadii.height()) ? std::max(0.0, cornerRadii.height()) : 0.0);
            const QSizeF mappedRadii = transform.mapRect(QRectF(QPointF(), normalizedRadii)).size();
            state.radii =
                QSizeF(std::clamp(mappedRadii.width(), 0.0, state.outline.width() / 2.0),
                       std::clamp(mappedRadii.height(), 0.0, state.outline.height() / 2.0));
        }
        return state;
    }

    QRegion decorationDamage(const DecorationState& state) const {
        QRegion deviceDamage = ScreenshotPinnedDecorationRenderer::damageRegion(
            state.outline, state.radii, state.showBorder ? state.borderWidth : 0,
            state.showShadow ? state.shadowWidth : 0, state.outer);
        deviceDamage += state.resizeMargin();
        return logicalDamage(deviceDamage, state.dpr);
    }

    QRegion logicalDamage(const QRegion& deviceDamage, qreal dpr) const {
        QRegion damage;
        for (const QRect& band : deviceDamage) {
            damage +=
                QRectF(band.x() / dpr, band.y() / dpr, band.width() / dpr, band.height() / dpr)
                    .toAlignedRect();
        }
        return damage.intersected(rect());
    }

    void requestDamage(const QRegion& damage) {
        if (damage.isEmpty())
            return;
        // Repaint the underlay before translucent decoration. This also erases old alpha when
        // the shadow disappears, changes color, or moves; never Source-clear over image pixels.
        if (parentWidget() != nullptr)
            parentWidget()->update(damage.translated(pos()));
        else
            update(damage);
    }

    DecorationState m_state;
    bool m_stateValid = false;
    QRegion m_damage;
    ScreenshotPinnedShadowCache m_shadowCache;
};

using snow_shot::presentation::components::OverlaySlider;

class PinnedOpacityEditor final : public OverlaySlider {
  public:
    explicit PinnedOpacityEditor(int value) : OverlaySlider(custom_outlined_icons::Opacity()) {
        setObjectName(QStringLiteral("screenshotPinnedClickThroughOpacityEditor"));
        iconLabel()->setObjectName(QStringLiteral("screenshotPinnedClickThroughOpacityIcon"));
        slider()->setObjectName(QStringLiteral("screenshotPinnedClickThroughOpacitySlider"));
        slider()->setRange(0, 100);
        slider()->setValue(value);
        slider()->setTooltipFormatter(
            [](double percent) { return QStringLiteral("%1%").arg(qRound(percent)); });
        slider()->setAccessibleDescription(QStringLiteral("%1%").arg(value));
        const char* name = QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Opacity");
        configureScreenshotToolPaletteTooltip(iconLabel(), name);
        configureScreenshotToolPaletteTooltip(
            slider(), QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Adjust opacity"));
        setScreenshotToolPaletteAccessibleNameSource(slider(), name);
        slider()->setAccessibleName(iconLabel()->accessibleName());
        connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged,
                this, [this] { update(); });
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(capsuleColor(this));
        painter.drawRoundedRect(rect(), height() / 2.0, height() / 2.0);
    }

    void changeEvent(QEvent* event) override {
        OverlaySlider::changeEvent(event);
        if (event->type() == QEvent::LanguageChange) {
            retranslateScreenshotToolPalette(this);
        }
    }
};

using snow_shot::presentation::components::OverlayControlButton;

class ScreenshotPinnedCanvasWidget final : public SnowCanvasWidget {
  public:
    ScreenshotPinnedCanvasWidget(SnowCanvasRuntime& runtime, QWidget* parent,
                                 std::function<void()> afterPaint,
                                 std::function<void()> afterResize,
                                 std::function<bool(QPaintEvent*)> animationPaint)
        : SnowCanvasWidget(runtime, parent), m_afterPaint(std::move(afterPaint)),
          m_afterResize(std::move(afterResize)), m_animationPaint(std::move(animationPaint)) {
#ifdef Q_OS_MACOS
        setCommandKeyResolver(
            [](const QKeyEvent& event) { return snow_shot::shortcuts::commandKey(event); });
#endif
    }

  protected:
    void resizeEvent(QResizeEvent* event) override {
        // The engine consumes event->size(). Reconcile the pin's covering extent only after
        // that write, so an outer resize cannot overwrite a nested resize's settled viewport.
        SnowCanvasWidget::resizeEvent(event);
        if (m_afterResize) {
            m_afterResize();
        }
    }

    void paintEvent(QPaintEvent* event) override {
        SNOW_SHOT_PIN_PERF_SCOPE("paint.event");
        SNOW_SHOT_PIN_PERF_MILESTONE("paint.event.enter");
        if (!m_animationPaint || !m_animationPaint(event))
            SnowCanvasWidget::paintEvent(event);
        SNOW_SHOT_PIN_PERF_MILESTONE("paint.event.exit");
        if (m_afterPaint) {
            m_afterPaint();
        }
    }

  private:
    std::function<void()> m_afterPaint;
    std::function<void()> m_afterResize;
    std::function<bool(QPaintEvent*)> m_animationPaint;
};

adqt::widgets::AdButton* createControlButton(QWidget* parent, const char* tooltip,
                                             const adqt::icons::IconRef& iconRef,
                                             OverlayControlButton::Intent intent) {
    auto* button = new OverlayControlButton(intent, iconRef, parent);
    setWidgetTranslationSource(button, tooltip);
    const QString translated = translatePinnedText(tooltip);
    button->setToolTip(translated);
    button->setAccessibleName(translated);
    return button;
}

QColor opaquePinnedBackground(const QWidget* widget) {
    QColor background = adqt::theme::ThemeManager::instance().resolveTheme(widget).colorBgContainer;
    if (!background.isValid() && widget != nullptr) {
        background = widget->palette().color(QPalette::Window);
    }
    background.setAlpha(255);
    return background;
}

class NativePinnedClipboard final : public ScreenshotPinnedClipboard {
  public:
    const QMimeData* mimeData() const override {
        return QApplication::clipboard()->mimeData();
    }
    std::optional<ScreenshotClipboardContentSnapshot> snapshot(qreal devicePixelRatio) override {
        return ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(),
                                                          devicePixelRatio);
    }
    ScreenshotClipboardCommitHandle
    publish(QObject* receiver, std::unique_ptr<QMimeData> data,
            ScreenshotClipboardService::PublicationId id,
            ScreenshotClipboardService::CommitCompletion completion) override {
        return ScreenshotClipboardService::publishMimeData(
            QApplication::clipboard(), receiver, std::move(data), id, std::move(completion));
    }
};
} // namespace

using ExportTrigger = snow_shot::storage::ExportTrigger;
using ExportTask = snow_shot::storage::ExportTask;

ScreenshotExportTasks ScreenshotPinnedWindow::tasksFor(ExportTrigger trigger) {
    const auto excluded = isLiveWindow() ? ExportTask::Upload : snow_shot::storage::ExportTasks{};
    auto tasks = ScreenshotExportTasks::capture(trigger, excluded);
    if (tasks.selected)
        tasks.reportError = [guard = QPointer<ScreenshotPinnedWindow>(this)](QString error) {
            if (guard && !guard->m_closing)
                showPinnedRecognitionMessage(guard, std::move(error), true);
        };
    return tasks;
}

void ScreenshotPinnedWindow::runTasks(const ScreenshotExportTasks& tasks,
                                      std::shared_ptr<ScreenshotExportArtifact> image,
                                      ScreenshotEncodedExport file, QImage printed,
                                      ScreenshotClipboardService::PublicationId copyPublication) {
    if (m_closing)
        return;
    const bool closeTask = tasks.selected.testFlag(ExportTask::Close);
    const bool closeRequested =
        copyPublication ? scheduleCloseAfterPublication(copyPublication, closeTask) : closeTask;
    if (!copyPublication && closeRequested)
        scheduleCloseAfterExport();
    if (!tasks.selected || tasks.selected == ExportTask::Close)
        return;
    if (!closeRequested && !m_exportTaskOwner)
        m_exportTaskOwner = std::make_unique<QObject>(this);
    // A completed export's follow-up jobs must survive closing its source pin.
    tasks.run(closeRequested ? qApp : m_exportTaskOwner.get(), std::move(image), std::move(file),
              std::move(printed));
}

struct ScreenshotPinnedWindow::PinnedRenderCache final {
    struct Entry {
        QByteArray key;
        std::weak_ptr<ScreenshotExportArtifact> pixels;
        ScreenshotPinnedViewportRenderPlan plan;
    };
    QByteArray revision;
    std::vector<Entry> entries;
};

ScreenshotPinnedWindow::ScreenshotPinnedWindow(QWidget* parent)
    : QWidget(parent), m_surface(this, pinned_platform::PinnedSurface::Role::Image),
      m_clipboard(std::make_unique<NativePinnedClipboard>()),
      m_runtime(
          SnowCanvasRuntimeConfig{snow_shot::presentation::screenshotCanvasToolStyleDefaults()}),
      m_shortcutManager(std::make_unique<snow_shot::presentation::WindowShortcutManager>()),
      m_physicalCursor(std::make_unique<snow_shot::platform::PhysicalCursor>()),
      m_exportArtifact() {
#ifdef Q_OS_MACOS
    snow_shot::mouse::initializeNativeButtonInput();
#endif
    m_accessibility = std::make_unique<ScreenshotPinnedAccessibility>(*this);
    snow_shot::presentation::installWindowCloseShortcut(this, [this] { requestUserClose(); });
    m_surface.platform()->setResizeInteractionState(&m_systemSizingActive);
    m_surface.platform()->stackingChanged = [this] {
        if (m_stackingCoordinator)
            m_stackingCoordinator->nativeOrderChanged(this);
    };
    m_surface.platform()->stackingActivated = [this] {
        if (m_stackingCoordinator)
            m_stackingCoordinator->promote(this);
    };
    m_surface.platform()->environmentChanged = [this](bool layoutChanged) {
        reconcilePlatformEnvironment(layoutChanged);
    };
    livePinnedWindows().push_back(QPointer<ScreenshotPinnedWindow>(this));
    setWindowFlags(Qt::FramelessWindowHint | Qt::Tool | Qt::WindowStaysOnTopHint);
    // Pins may overlap the macOS menu bar and notch band. Keep the layout-managed
    // canvas aligned with the full-window border and image coordinates there.
    setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
    setAttribute(Qt::WA_DeleteOnClose, true);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setAttribute(Qt::WA_NoSystemBackground, true);
    setAttribute(Qt::WA_OpaquePaintEvent, false);
    // Pinned tool windows are often inactive while their controls are hovered.
    setAttribute(Qt::WA_AlwaysShowToolTips, true);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    m_pointerPresence =
        std::make_unique<ScreenshotPinnedControlsPresence>(this, [this](bool visible) {
            if (m_controlsPanel == nullptr)
                return;
            m_controlsPanel->setVisible(visible);
            if (visible)
                updateChildStackingOrder();
        });
    m_persistenceTimer = new QTimer(this);
    m_persistenceTimer->setSingleShot(true);
    m_persistenceTimer->setInterval(250);
    connect(m_persistenceTimer, &QTimer::timeout, this, &ScreenshotPinnedWindow::persistNow);

    auto& themeManager = adqt::theme::ThemeManager::instance();
    connect(&themeManager, &adqt::theme::ThemeManager::themeChanged, this, [this]() {
        if (m_closing)
            return;
        refreshColorSwatch();
        updateThumbnailPresentation();
        scheduleLivePresentation();
        m_canvas->update();
        update();
    });
    connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this](QScreen*) {
        if (!m_clickThroughActive) {
            return;
        }
        QTimer::singleShot(0, this, [this]() {
            if (m_clickThroughActive && !updateClickThroughExitButtonGeometry()) {
                static_cast<void>(setClickThroughMode(false));
            }
        });
    });

    auto& applicationStorage = snow_shot::storage::ApplicationStorage::instance();
    snow_shot::presentation::bindCanvasDrawingPreferences(m_runtime, *this);

    createUi();
    setAcceptDrops(true);
    new PinnedFileDropRouting(this);
    m_hideToTop = std::make_unique<ScreenshotPinnedHideToTopController>(
        this, ScreenshotPinnedHideToTopController::Hooks{
                  [this] { return authoritativeContentNativeGeometry(); },
                  [this] {
                      const QRect frame = m_surface.platform()->frameGeometry();
                      return frame.isValid() ? snow_shot::presentation::pinnedContentRect(frame)
                                             : currentContentNativeGeometry();
                  },
                  [this](const QRect& geometry) {
                      return applyWindowGeometry(snow_shot::presentation::pinnedOuterRect(geometry),
                                                 GeometryMutation::HideToTop);
                  },
                  [this] { return m_opacityPercent; },
                  [] {
                      auto& storage = snow_shot::storage::ApplicationStorage::instance();
                      if (storage.isInitialized()) {
                          return storage.pinnedWindows().allocateHideToTopAccent();
                      }
                      static int next = 0;
                      const int index = next;
                      next = (next + 1) % 13;
                      return index;
                  },
                  [this] {
                      if (m_surface.platform()->usesControlledInteraction())
                          return;
                      static_cast<void>(m_surface.platform()->activate());
                      activateWindow();
                      if (m_canvas != nullptr) {
                          m_canvas->setFocus(Qt::OtherFocusReason);
                      }
                      refreshControlsPointerPresence();
                      updateControlsGeometry();
                  },
                  [this] {
                      if (m_selectionController)
                          m_selectionController->windowStateChanged(this);
                      notifyBatchClipboardTextChanged();
                      updateAnimationSuspension();
                      updateColorSwatchControls();
                      refreshContextMenu();
                      schedulePersistence();
                  },
                  [this]() -> std::optional<QPoint> {
                      if (!m_surface.platform()->usesControlledInteraction())
                          return physicalCursorPosition();
                      const auto pointer = m_surface.platform()->pointerPosition();
                      if (!pointer || !screen())
                          return std::nullopt;
                      return screen()->geometry().topLeft() +
                             ((*pointer - QPointF(screen()->geometry().topLeft())) *
                              pinned_platform::pinnedGeometryScale(screen()->devicePixelRatio()))
                                 .toPoint();
                  },
                  [this](const QPoint& position) { showContextMenu(position); },
                  [this](QObject* handle, QEvent* event) {
                      return handleMouseOperation(handle, event, false, true);
                  }});
    m_shortcutManager->addScopeWindow(this);
    registerWindowShortcuts();
    reloadPinnedWindowShortcuts();
    connect(&snow_shot::shortcuts::ShortcutDisplayService::instance(),
            &snow_shot::shortcuts::ShortcutDisplayService::displayChanged, this,
            &ScreenshotPinnedWindow::reloadPinnedWindowShortcuts);
    if (applicationStorage.isInitialized()) {
        connect(&applicationStorage.configuration(),
                &snow_shot::storage::ConfigurationStore::writesResumed, this,
                &ScreenshotPinnedWindow::scheduleRectangularSelectionPrompt);
        connect(&applicationStorage.configuration(),
                &snow_shot::storage::ConfigurationStore::valueChanged, this,
                [this](const QString& key, const QJsonValue& value) {
                    if (key == QStringLiteral("pin_to_screen/mouse_wheel_zoom_mode"))
                        m_mouseWheelZoomMode = value.toString();
                    if (key == QStringLiteral("pin_to_screen/image_scaling_effect"))
                        updateImageUpscalingMode();
                    if (key ==
                        QStringLiteral("pin_to_screen/text_selection_on_recognition_results")) {
                        synchronizeHiddenTextSelection();
                    }
                    if (key ==
                        QStringLiteral("pin_to_screen/rectangular_text_selection_when_displayed"))
                        synchronizeRectangularTextSelection();
                    if (m_selectionPrompt && snow_shot::mouse::isKey(key))
                        refreshRectangularSelectionPrompt();
                    if (key == QStringLiteral("pin_to_screen/quick_annotation_for_selected_text"))
                        synchronizeQuickTextAnnotationToolbar();
                    if (key.startsWith(QStringLiteral("pin_to_screen_shortcuts/")) ||
                        key == QStringLiteral("screenshot_shortcuts/text_recognition") ||
                        key == QStringLiteral("screenshot_shortcuts/text_recognition_copy")) {
                        reloadPinnedWindowShortcuts();
                    }
                    if (key == QStringLiteral("pin_to_screen/show_window_buttons")) {
                        updateControlsVisibility();
                    }
                    if (key == QStringLiteral("pin_to_screen/shake_window_to_hide_others")) {
                        endWindowShake(true);
                    }
                });
    }
}

void ScreenshotPinnedWindow::registerWindowShortcuts() {
    using ShortcutManager = snow_shot::presentation::WindowShortcutManager;

    const auto localCommandsAllowed = [this](const ShortcutManager::ActivationContext& context,
                                             bool allowRecognitionEditor = false) {
        // Qt can omit a tool window from its dialog's native transient-parent chain.
        for (auto* owner = QApplication::activeModalWidget(); owner; owner = owner->parentWidget())
            if (owner == this)
                return false;
        if (context.event && context.event->modifiers() == Qt::NoModifier &&
            (context.event->key() == Qt::Key_Space || context.event->key() == Qt::Key_Return ||
             context.event->key() == Qt::Key_Enter)) {
            for (auto* button : m_colorSwatchButtons)
                if (button && (context.receiver == button || context.focusWidget == button))
                    return false;
        }
        const bool recognitionEditor =
            allowRecognitionEditor && m_ocrMode && m_recognitionSession &&
            m_recognitionSession->editing() && m_recognitionContent && context.focusWidget &&
            m_recognitionContent->isAncestorOf(context.focusWidget) && context.event &&
            ShortcutManager::shortcutPreservesTextEditing(*context.event);
        return !m_closing && !m_printPending && !property("saveDialogOpen").toBool() &&
               (recognitionEditor ||
                !ShortcutManager::focusAcceptsTextInput(context.focusWidget)) &&
               (m_canvas == nullptr || !m_canvas->hasActiveTextEditing());
    };
    const auto ocrCommandsAllowed = [this](const ShortcutManager::ActivationContext& context) {
        // OCR replaces the canvas interaction surface. Let its read-only result layer handle
        // Select All/Copy even if the hidden canvas still has an unfinished drawing edit, while
        // preserving native shortcuts for an actual text input that owns keyboard focus.
        return !m_closing &&
               (m_ocrMode || (m_hiddenTextSelection && m_recognitionContent->hasFocus())) &&
               (m_displayOcrPresentation != nullptr ||
                readOnlyRecognitionBrowserForFocus(context.focusWidget) != nullptr) &&
               !ShortcutManager::focusAcceptsTextInput(context.focusWidget);
    };
    ShortcutManager::Binding recognition;
    recognition.id = QStringLiteral("pinned.text_recognition");
    recognition.priority = ShortcutManager::StandardPriority::WindowCommand;
    recognition.canActivate = [this, localCommandsAllowed](const auto& context) {
        return localCommandsAllowed(context) &&
               recognitionModeAvailable(
                   static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text));
    };
    recognition.activate = [this](const auto&) {
        toggleTextRecognitionResults();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("text_recognition"),
                                    m_shortcutManager->addBinding(this, std::move(recognition)));

    ShortcutManager::Binding copyRecognition;
    copyRecognition.id = QStringLiteral("pinned.text_recognition_copy");
    copyRecognition.priority = ShortcutManager::StandardPriority::ScreenshotShortcut;
    copyRecognition.canActivate = [this, localCommandsAllowed](const auto& context) {
        return m_firstContentFramePublished && localCommandsAllowed(context, true) &&
               recognitionModeAvailable(
                   static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text));
    };
    copyRecognition.activate = [this](const auto&) {
        copyRecognizedText();
        return true;
    };
    m_pinnedShortcutBindings.insert(
        QStringLiteral("text_recognition_copy"),
        m_shortcutManager->addBinding(this, std::move(copyRecognition)));

    for (const QString& id :
         {QStringLiteral("toggle_playback"), QStringLiteral("next_frame"),
          QStringLiteral("previous_frame"), QStringLiteral("decrease_playback_speed"),
          QStringLiteral("increase_playback_speed"), QStringLiteral("reset_playback_speed")}) {
        ShortcutManager::Binding binding;
        binding.id = QStringLiteral("pinned.") + id;
        binding.priority = ShortcutManager::StandardPriority::WindowCommand;
        binding.canActivate = [this, localCommandsAllowed](const auto& context) {
            return animatedImage() && m_firstContentFramePublished &&
                   (context.event == nullptr || !context.event->isAutoRepeat()) &&
                   localCommandsAllowed(context);
        };
        binding.activate = [this, id](const auto&) {
            executeAnimationCommand(id);
            return true;
        };
        m_pinnedShortcutBindings.insert(id,
                                        m_shortcutManager->addBinding(this, std::move(binding)));
    }

    ShortcutManager::Binding copyCurrent;
    copyCurrent.id = QStringLiteral("pinned.copy_current");
    copyCurrent.priority = ShortcutManager::StandardPriority::WindowCommand;
    copyCurrent.canActivate = localCommandsAllowed;
    copyCurrent.activate = [this](const auto&) {
        copyCurrentViewport();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("copy_to_clipboard"),
                                    m_shortcutManager->addBinding(this, std::move(copyCurrent)));

    ShortcutManager::Binding copyOriginal;
    copyOriginal.id = QStringLiteral("pinned.copy_original");
    copyOriginal.priority = ShortcutManager::StandardPriority::WindowCommand;
    copyOriginal.canActivate = localCommandsAllowed;
    copyOriginal.activate = [this](const auto&) {
        copyOriginalContent();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("copy_original_content"),
                                    m_shortcutManager->addBinding(this, std::move(copyOriginal)));

    ShortcutManager::Binding paste;
    paste.id = QStringLiteral("pinned.paste");
    paste.keyCombinations = standardKeyCombinations(QKeySequence::Paste);
    paste.priority = ShortcutManager::StandardPriority::WindowCommand;
    paste.canActivate = [this, localCommandsAllowed](const auto& context) {
        return !isLiveWindow() && m_firstContentFramePublished && !m_originalImage.isNull() &&
               (context.event == nullptr || !context.event->isAutoRepeat()) &&
               localCommandsAllowed(context);
    };
    paste.activate = [this](const auto&) {
        loadClipboardContent();
        return true;
    };
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(paste)));

    ShortcutManager::Binding print;
    print.id = QStringLiteral("pinned.print");
    print.priority = ShortcutManager::StandardPriority::WindowCommand;
    print.canActivate = localCommandsAllowed;
    print.activate = [this](const auto&) {
        printContent();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("print"),
                                    m_shortcutManager->addBinding(this, std::move(print)));

    ShortcutManager::Binding upload;
    upload.id = QStringLiteral("pinned.upload_to_cloud");
    upload.priority = ShortcutManager::StandardPriority::WindowCommand;
    upload.canActivate = [this, localCommandsAllowed](const auto& context) {
        return localCommandsAllowed(context) && !m_closing && !m_cloudUploadPreparing &&
               !m_cloudUploadJob && !m_printPending && !property("saveDialogOpen").toBool() &&
               ScreenshotCloudUploadService::configuration().has_value();
    };
    upload.activate = [this](const auto&) {
        uploadToCloud();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("upload_to_cloud"),
                                    m_shortcutManager->addBinding(this, std::move(upload)));

    ShortcutManager::Binding save;
    save.id = QStringLiteral("pinned.save_as_file");
    save.priority = ShortcutManager::StandardPriority::WindowCommand;
    save.canActivate = localCommandsAllowed;
    save.activate = [this](const auto&) {
        saveAsFile();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("save_as_file"),
                                    m_shortcutManager->addBinding(this, std::move(save)));

    const auto bindDisplayedAction = [this, localCommandsAllowed](const QString& id,
                                                                  DisplayedAction action) {
        ShortcutManager::Binding binding;
        binding.id = QStringLiteral("pinned.") + id;
        binding.priority = ShortcutManager::StandardPriority::WindowCommand;
        binding.canActivate = [this, action, localCommandsAllowed](const auto& context) {
            return localCommandsAllowed(context) &&
                   (context.event == nullptr || !context.event->isAutoRepeat()) &&
                   displayedActionAvailable(action, displayedPinnedWindows());
        };
        binding.activate = [this, action](const auto&) { return runDisplayedAction(action); };
        m_pinnedShortcutBindings.insert(id,
                                        m_shortcutManager->addBinding(this, std::move(binding)));
    };
    bindDisplayedAction(QStringLiteral("batch_select_all"), DisplayedAction::SelectAll);
    bindDisplayedAction(QStringLiteral("batch_image_stitching"), DisplayedAction::Stitch);
    bindDisplayedAction(QStringLiteral("batch_copy_files_to_clipboard"),
                        DisplayedAction::CopyFiles);
    bindDisplayedAction(QStringLiteral("batch_save_as_file"), DisplayedAction::Save);

    ShortcutManager::Binding drawing;
    drawing.id = QStringLiteral("pinned.drawing_mode");
    drawing.priority = ShortcutManager::StandardPriority::WindowCommand;
    drawing.canActivate = [this, localCommandsAllowed](const auto& context) {
        return localCommandsAllowed(context) && canEnterEditMode();
    };
    drawing.activate = [this](const auto&) { return toggleEditMode(); };
    m_pinnedShortcutBindings.insert(QStringLiteral("drawing_mode"),
                                    m_shortcutManager->addBinding(this, std::move(drawing)));

    ShortcutManager::Binding resizeWindow;
    resizeWindow.id = QStringLiteral("pinned.resize_window");
    resizeWindow.priority = ShortcutManager::StandardPriority::ScreenshotShortcut;
    resizeWindow.canActivate = [this, localCommandsAllowed](const auto& context) {
        return localCommandsAllowed(context) && m_editController != nullptr &&
               m_editController->editMode() && m_editController->toolbarWindow() != nullptr &&
               m_editController->toolbarWindow()->palette() != nullptr;
    };
    resizeWindow.activate = [this](const auto&) {
        return m_editController != nullptr && m_editController->toolbarWindow() != nullptr &&
               m_editController->toolbarWindow()->palette() != nullptr &&
               m_editController->toolbarWindow()->palette()->activateToolShortcut(
                   ScreenshotToolPalette::Tool::Move);
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("resize_window"),
                                    m_shortcutManager->addBinding(this, std::move(resizeWindow)));

    ShortcutManager::Binding thumbnail;
    thumbnail.id = QStringLiteral("pinned.thumbnail_mode");
    thumbnail.priority = ShortcutManager::StandardPriority::WindowCommand;
    thumbnail.canActivate = localCommandsAllowed;
    thumbnail.activate = [this](const auto&) { return setThumbnailMode(!m_thumbnailMode); };
    m_pinnedShortcutBindings.insert(QStringLiteral("thumbnail_mode"),
                                    m_shortcutManager->addBinding(this, std::move(thumbnail)));

    ShortcutManager::Binding hideToTop;
    hideToTop.id = QStringLiteral("pinned.hide_to_top");
    hideToTop.priority = ShortcutManager::StandardPriority::WindowCommand;
    hideToTop.canActivate = localCommandsAllowed;
    hideToTop.activate = [this](const auto&) {
        toggleHideToTop();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("hide_to_top"),
                                    m_shortcutManager->addBinding(this, std::move(hideToTop)));

    ShortcutManager::Binding clickThrough;
    clickThrough.id = QStringLiteral("pinned.toggle_click_through");
    clickThrough.priority = ShortcutManager::StandardPriority::WindowCommand;
    clickThrough.canActivate = localCommandsAllowed;
    clickThrough.activate = [this](const auto&) {
        toggleClickThrough();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("toggle_click_through"),
                                    m_shortcutManager->addBinding(this, std::move(clickThrough)));

    ShortcutManager::Binding lock;
    lock.id = QStringLiteral("pinned.toggle_lock");
    lock.priority = ShortcutManager::StandardPriority::WindowCommand;
    lock.canActivate = [this, localCommandsAllowed](const auto& context) {
        return localCommandsAllowed(context) &&
               (m_recognitionSession == nullptr || !m_recognitionSession->editing());
    };
    lock.activate = [this](const auto&) {
        toggleLockMode();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("toggle_lock"),
                                    m_shortcutManager->addBinding(this, std::move(lock)));

    ShortcutManager::Binding alwaysOnTop;
    alwaysOnTop.id = QStringLiteral("pinned.always_on_top");
    alwaysOnTop.priority = ShortcutManager::StandardPriority::ContextualFallback;
    alwaysOnTop.canActivate = localCommandsAllowed;
    alwaysOnTop.activate = [this](const auto&) {
        toggleAlwaysOnTop();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("always_on_top"),
                                    m_shortcutManager->addBinding(this, std::move(alwaysOnTop)));

    ShortcutManager::Binding showBorder;
    showBorder.id = QStringLiteral("pinned.show_border");
    showBorder.priority = ShortcutManager::StandardPriority::ContextualFallback;
    showBorder.canActivate = localCommandsAllowed;
    showBorder.activate = [this](const auto&) {
        toggleShowBorder();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("show_border"),
                                    m_shortcutManager->addBinding(this, std::move(showBorder)));

    ShortcutManager::Binding showShadow;
    showShadow.id = QStringLiteral("pinned.show_shadow");
    showShadow.priority = ShortcutManager::StandardPriority::ContextualFallback;
    showShadow.canActivate = localCommandsAllowed;
    showShadow.activate = [this](const auto&) {
        toggleShowShadow();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("show_shadow"),
                                    m_shortcutManager->addBinding(this, std::move(showShadow)));

    ShortcutManager::Binding closeWindow;
    closeWindow.id = QStringLiteral("pinned.close");
    closeWindow.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Release;
    closeWindow.priority = ShortcutManager::StandardPriority::WindowCommand + 1;
    closeWindow.canActivate = localCommandsAllowed;
    closeWindow.activate = [this](const auto&) {
        requestUserClose();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("close_window"),
                                    m_shortcutManager->addBinding(this, std::move(closeWindow)));

    ShortcutManager::Binding destroyWindow;
    destroyWindow.id = QStringLiteral("pinned.destroy");
    destroyWindow.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Release;
    destroyWindow.priority = ShortcutManager::StandardPriority::WindowCommand + 1;
    destroyWindow.canActivate = localCommandsAllowed;
    destroyWindow.activate = [this](const auto&) {
        confirmDestroy();
        return true;
    };
    m_pinnedShortcutBindings.insert(QStringLiteral("destroy_window"),
                                    m_shortcutManager->addBinding(this, std::move(destroyWindow)));

    const struct {
        const char* id;
        MenuCommand command;
    } menuCommands[] = {
        {"split_image", MenuCommand::SplitImage},
        {"image_editing", MenuCommand::ImageEditing},
        {"image_compression", MenuCommand::ImageCompression},
        {"apply_crop", MenuCommand::ApplyCrop},
        {"cancel_crop", MenuCommand::CancelCrop},
        {"show_all_windows", MenuCommand::ShowAllWindows},
        {"hide_other_windows", MenuCommand::HideOtherWindows},
        {"close_other_windows", MenuCommand::CloseOtherWindows},
        {"close_all_windows", MenuCommand::CloseAllWindows},
    };
    for (const auto& [id, command] : menuCommands) {
        const QString actionId = QString::fromLatin1(id);
        ShortcutManager::Binding binding;
        binding.id = QStringLiteral("pinned.") + actionId;
        binding.priority = ShortcutManager::StandardPriority::ContextualFallback;
        if (command == MenuCommand::CloseOtherWindows || command == MenuCommand::CloseAllWindows)
            binding.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Release;
        binding.canActivate = [this, command, localCommandsAllowed](const auto& context) {
            const bool useToolbar = command == MenuCommand::ImageEditing && m_editController &&
                                    m_editController->editMode();
            return localCommandsAllowed(context) &&
                   (context.event == nullptr || !context.event->isAutoRepeat()) &&
                   (useToolbar ? imageEditingOutputAvailable() : menuCommandAvailable(command));
        };
        binding.activate = [this, command](const auto&) {
            if (command == MenuCommand::ImageEditing && m_editController &&
                m_editController->editMode())
                return openImageOutputInEditor();
            return executeMenuCommand(command);
        };
        m_pinnedShortcutBindings.insert(actionId,
                                        m_shortcutManager->addBinding(this, std::move(binding)));
    }

    const char* imageCommands[] = {
        "increase_opacity", "decrease_opacity", "increase_scale",
        "decrease_scale",   "rotate_clockwise", "rotate_counterclockwise",
        "flip_horizontal",  "flip_vertical",    "reset_transform"};
    for (const auto* command : imageCommands) {
        const QString actionId = QString::fromLatin1(command);
        ShortcutManager::Binding binding;
        binding.id = QStringLiteral("pinned.") + actionId;
        // Drawing tools keep their configured keys while the editor is active.
        binding.priority = ShortcutManager::StandardPriority::ContextualFallback;
        binding.canActivate = [this, localCommandsAllowed, actionId](const auto& context) {
            return localCommandsAllowed(context) && imageCommandAvailable(actionId);
        };
        binding.activate = [this, actionId](const auto&) { return executeImageCommand(actionId); };
        m_pinnedShortcutBindings.insert(actionId,
                                        m_shortcutManager->addBinding(this, std::move(binding)));
    }

    snow_shot::presentation::CursorMovementShortcuts cursorMovement;
    const struct {
        const char* id;
        QPoint delta;
    } cursorMovements[] = {
        {"move_cursor_up", QPoint(0, -1)},
        {"move_cursor_down", QPoint(0, 1)},
        {"move_cursor_left", QPoint(-1, 0)},
        {"move_cursor_right", QPoint(1, 0)},
    };
    for (const auto& movement : cursorMovements) {
        const QString actionId = QString::fromLatin1(movement.id);
        ShortcutManager::Binding binding;
        cursorMovement.configureBinding(binding, movement.delta, [this](const auto& combined) {
            return moveCursorOnePixel(combined);
        });
        binding.id = QStringLiteral("pinned.") + actionId;
        binding.priority = ShortcutManager::StandardPriority::ScreenshotShortcut;
        binding.canActivate = [this, localCommandsAllowed](const auto& context) {
            const bool canvasColorSampling =
                m_editController != nullptr && m_editController->canvasColorSamplingActive();
            return cursorMovementEnabled() &&
                   (m_windowDragActive || canvasColorSampling || localCommandsAllowed(context));
        };
        binding.canActivateOutsideScope = [this](const auto&) {
            return m_editController != nullptr && m_editController->canvasColorSamplingActive();
        };
        m_pinnedShortcutBindings.insert(actionId,
                                        m_shortcutManager->addBinding(this, std::move(binding)));
    }

    ShortcutManager::Binding selectAll;
    selectAll.id = QStringLiteral("pinned.ocr.select_all");
    selectAll.keyCombinations = standardKeyCombinations(QKeySequence::SelectAll);
    selectAll.priority = ShortcutManager::StandardPriority::WindowCommand;
    selectAll.canActivate = ocrCommandsAllowed;
    selectAll.activate = [this](const auto& context) {
        if (QTextBrowser* browser = readOnlyRecognitionBrowserForFocus(context.focusWidget)) {
            browser->selectAll();
            return true;
        }
        if (m_displayOcrPresentation == nullptr) {
            return false;
        }
        if (m_recognitionContent != nullptr) {
            m_recognitionContent->cancelLineBoxSelection();
        }
        m_displayOcrPresentation->selectAll();
        if (m_recognitionContent != nullptr) {
            m_recognitionContent->updateOcrSelection();
        }
        m_screenshotRenderer->updateOcrSelection();
        return true;
    };
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(selectAll)));

    ShortcutManager::Binding copy;
    copy.id = QStringLiteral("pinned.ocr.copy");
    copy.keyCombinations = standardKeyCombinations(QKeySequence::Copy);
    copy.priority = ShortcutManager::StandardPriority::WindowCommand;
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    copy.canActivate = [this, ocrCommandsAllowed](const auto& context) {
        // LaTeX Copy must use the session's exact source; QTextEdit's native Copy
        // normalizes whitespace in its display document.
        if (!m_closing && m_ocrMode && m_recognitionSession && m_recognitionSession->active() &&
            m_recognitionSession->mode() == ScreenshotRecognitionSessionController::Mode::Latex &&
            m_recognitionContent && context.focusWidget &&
            (context.focusWidget == m_recognitionContent ||
             m_recognitionContent->isAncestorOf(context.focusWidget))) {
            return true;
        }
        return ocrCommandsAllowed(context);
    };
#else
    copy.canActivate = ocrCommandsAllowed;
#endif
    copy.activate = [this](const auto&) {
        copyEditToolbarContent();
        return true;
    };
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(copy)));
}

void ScreenshotPinnedWindow::reloadPinnedWindowShortcuts() {
    using ShortcutManager = snow_shot::presentation::WindowShortcutManager;
    const snow_shot::storage::PinToScreenShortcutSettings settings;
    QList<QKeyCombination> movementCombinations;
    const struct {
        const char* id;
        const char* actionObjectName;
        const char* selectionActionObjectName = nullptr;
    } actions[] = {
        {"copy_to_clipboard", "screenshotPinnedCopyAction"},
        {"copy_original_content", "screenshotPinnedCopyOriginalAction"},
        {"save_as_file", "screenshotPinnedSaveAsFileAction"},
        {"split_image", "screenshotPinnedSplitImageAction"},
        {"image_editing", "screenshotPinnedImageEditingAction"},
        {"image_compression", "screenshotPinnedImageCompressionAction"},
        {"apply_crop", "screenshotPinnedApplyCropAction"},
        {"cancel_crop", "screenshotPinnedCancelCropAction"},
        {"show_all_windows", "screenshotPinnedShowAllWindowsAction"},
        {"hide_other_windows", "screenshotPinnedHideOtherWindowsAction"},
        {"close_other_windows", "screenshotPinnedCloseOtherWindowsAction",
         "screenshotPinnedSelectionCloseOthers"},
        {"close_all_windows", "screenshotPinnedCloseAllWindowsAction"},
        {"batch_select_all", "screenshotPinnedBatchSelectAllAction"},
        {"batch_image_stitching", "screenshotPinnedBatchImageStitchingAction"},
        {"batch_copy_files_to_clipboard", "screenshotPinnedBatchCopyFilesToClipboardAction"},
        {"batch_save_as_file", "screenshotPinnedBatchSaveAsFileAction"},
        {"upload_to_cloud", nullptr},
        {"print", nullptr},
        {"drawing_mode", "screenshotPinnedDrawingAction"},
        {"toggle_playback", "screenshotPinnedTogglePlaybackAction"},
        {"next_frame", "screenshotPinnedNextFrameAction"},
        {"previous_frame", "screenshotPinnedPreviousFrameAction"},
        {"decrease_playback_speed", "screenshotPinnedDecreasePlaybackSpeedAction"},
        {"increase_playback_speed", "screenshotPinnedIncreasePlaybackSpeedAction"},
        {"reset_playback_speed", "screenshotPinnedResetPlaybackSpeedAction"},
        {"resize_window", nullptr},
        {"thumbnail_mode", "screenshotPinnedThumbnailAction"},
        {"hide_to_top", "screenshotPinnedHideToTopAction"},
        {"toggle_click_through", "screenshotPinnedClickThroughAction"},
        {"toggle_lock", "screenshotPinnedLockAction", "screenshotPinnedSelectionLock"},
        {"always_on_top", "screenshotPinnedAlwaysOnTopAction"},
        {"show_border", "screenshotPinnedShowBorderAction"},
        {"show_shadow", "screenshotPinnedShowShadowAction"},
        {"close_window", "screenshotPinnedCloseAction", "screenshotPinnedSelectionClose"},
        {"destroy_window", "screenshotPinnedDestroyAction", "screenshotPinnedSelectionDestroy"},
        {"increase_opacity", "screenshotPinnedIncreaseOpacityAction"},
        {"decrease_opacity", "screenshotPinnedDecreaseOpacityAction"},
        {"increase_scale", "screenshotPinnedIncreaseScaleAction"},
        {"decrease_scale", "screenshotPinnedDecreaseScaleAction"},
        {"rotate_clockwise", "screenshotPinnedRotateClockwiseAction"},
        {"rotate_counterclockwise", "screenshotPinnedRotateCounterClockwiseAction"},
        {"flip_horizontal", "screenshotPinnedFlipHorizontalAction"},
        {"flip_vertical", "screenshotPinnedFlipVerticalAction"},
        {"reset_transform", "screenshotPinnedResetTransformAction"},
        {"move_cursor_up", nullptr},
        {"move_cursor_down", nullptr},
        {"move_cursor_left", nullptr},
        {"move_cursor_right", nullptr},
    };
    for (const auto& action : actions) {
        const QString actionId = QString::fromLatin1(action.id);
        // A live pin can gain or lose a crop without reloading shortcuts. Check it on activation.
        const bool cropCommand = actionId == u"apply_crop" || actionId == u"cancel_crop";
        const snow_shot::shortcuts::ShortcutBindingList shortcuts =
            cropCommand || liveCommandAllowed(actionId)
                ? settings.shortcuts(actionId)
                : snow_shot::shortcuts::ShortcutBindingList{};
        const auto combinations = ShortcutManager::keyCombinationsFromBindings(shortcuts);
        if (actionId.startsWith(QStringLiteral("move_cursor_"))) {
            movementCombinations.append(combinations);
        }
        const auto binding = m_pinnedShortcutBindings.constFind(actionId);
        if (binding != m_pinnedShortcutBindings.cend()) {
            static_cast<void>(m_shortcutManager->setShortcuts(binding.value(), shortcuts));
        }
        if (action.actionObjectName != nullptr) {
            const QString legend =
                snow_shot::presentation::formatShortcutListDisplayText(shortcuts);
            m_pinnedShortcutDisplays.insert(QString::fromLatin1(action.actionObjectName), legend);
            if (action.selectionActionObjectName)
                m_pinnedShortcutDisplays.insert(
                    QString::fromLatin1(action.selectionActionObjectName), legend);
        }
    }
    const QString recognitionId = QStringLiteral("text_recognition");
    const auto recognition = settings.screenshotShortcuts(recognitionId);
    static_cast<void>(m_shortcutManager->setShortcuts(m_pinnedShortcutBindings.value(recognitionId),
                                                      recognition));
    m_pinnedShortcutDisplays.insert(
        QStringLiteral("screenshotPinnedOcrAction"),
        snow_shot::presentation::formatShortcutListDisplayText(recognition));
    const auto copyRecognitionId = QStringLiteral("text_recognition_copy");
    static_cast<void>(
        m_shortcutManager->setShortcuts(m_pinnedShortcutBindings.value(copyRecognitionId),
                                        settings.screenshotShortcuts(copyRecognitionId)));
    m_surface.platform()->setMoveKeyCombinations(movementCombinations);
    refreshMenuShortcutDisplays();
    emit menuShortcutDisplaysChanged();
}

void ScreenshotPinnedWindow::refreshMenuShortcutDisplays() {
    if (!m_contextMenu || m_contextMenu->isRetiring())
        return;
    for (auto* action : m_contextMenu->findChildren<QAction*>()) {
        const auto legend = m_pinnedShortcutDisplays.constFind(action->objectName());
        if (legend != m_pinnedShortcutDisplays.cend())
            setActionShortcutDisplay(action, legend.value());
    }
}

void ScreenshotPinnedWindow::refreshSelectionMenuShortcutDisplays(
    adqt::widgets::AdContextMenu* menu) const {
    // Cocoa interprets a tab suffix as one native key equivalent. A badge can show every binding.
    for (auto* action : menu->actions()) {
        const auto legend = m_pinnedShortcutDisplays.constFind(action->objectName());
        if (legend != m_pinnedShortcutDisplays.cend())
            menu->setActionBadge(action, legend.value());
    }
}

bool ScreenshotPinnedWindow::prewarm(QScreen* screen) {
    if (m_presented || isVisible() || m_closing || m_canvas == nullptr) {
        return false;
    }
    if (screen != nullptr) {
        setScreen(screen);
    }
    ensurePolished();
    if (layout() != nullptr) {
        layout()->activate();
    }
    const WId nativeWindowId = winId();
    Q_UNUSED(nativeWindowId);
    return m_surface.platform()->attach();
}

ScreenshotPinnedWindow::~ScreenshotPinnedWindow() {
    if (m_stackingCoordinator)
        m_stackingCoordinator->retiring(this);
    m_surface.platform()->stackingChanged = {};
    m_surface.platform()->stackingActivated = {};
    stopLiveSource();
    m_destroying = true;
    if (auto cancel = std::exchange(m_cancelNativeImageRequest, {}))
        cancel();
    m_accessibility.reset();
    destroyQuickTextAnnotationToolbar();
    endWindowShake(true);
    if (m_scaleLabel)
        m_scaleLabel->dismiss();
    m_animationPlayback.reset();
    if (m_selectionController)
        m_selectionController->unregisterWindow(this);
    m_pointerPresence->setActive(false);
    m_surface.platform()->environmentChanged = {};
    endControlledInteraction(true);
    shutdownClickThrough();
    if (m_groupManager != nullptr) {
        // The manager observes QObject::destroyed to remove runtime tracking.
        // Disconnect its menu-refresh signals before QWidget/QObject teardown,
        // while this object is still a valid ScreenshotPinnedWindow receiver.
        QObject::disconnect(m_groupManager, nullptr, this, nullptr);
    }
    if (!m_persistenceRemovalRequested && m_presented && !m_closing) {
        if (m_persistenceTimer != nullptr) {
            m_persistenceTimer->stop();
        }
        persistNow();
    }
    m_hideToTop->shutdown();
    cancelContentReplacement();
    invalidatePendingCopy();
    m_materializationJob.cancel();
    m_materializationJob = {};
    m_fileSaveJob.cancel();
    m_fileSaveJob = {};
    m_recognitionSaveJob.cancel();
    m_recognitionSaveJob = {};
    ++m_recognitionSaveGeneration;
    m_recognitionSavePending = false;
    if (m_quickSaveArtifact) {
        m_quickSaveArtifact->cancel();
        m_quickSaveArtifact.reset();
    }
    m_quickSavePending = false;
    emit renderedImageSnapshotInvalidated();
    m_materializationCallbacks.clear();
    m_closing = true;
    finishWindowMove();
    endAuxiliaryWindowInteraction();
    clearWindowDragCursor();
    livePinnedWindows().removeAll(QPointer<ScreenshotPinnedWindow>(this));
    stopRecognition();
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->invalidate();
        m_recognitionSession.reset();
    }
    if (m_recognitionContent != nullptr) {
        delete m_recognitionContent;
        m_recognitionContent = nullptr;
    }
    if (m_geometryAnimation != nullptr) {
        m_geometryAnimation->stop();
    }
    m_geometryAnimating = false;
    delete m_editController;
    m_editController = nullptr;
    destroyCanvas();
}

void ScreenshotPinnedWindow::setGroupId(const QString& id) {
    stopAttentionShake();
    const QString normalized = id.trimmed();
    if (normalized.isEmpty() ||
        (m_groupManager != nullptr && !m_groupManager->contains(normalized)) ||
        normalized == m_groupId) {
        return;
    }
    if (isLiveWindow()) {
        closeLiveWindow();
        return;
    }
    endWindowShake(true);
    m_groupId = normalized;
    notifyBatchClipboardTextChanged();
    if (!property("snowPinnedWindowGroupManagerMutation").toBool()) {
        schedulePersistence();
    }
    refreshContextMenu();
}

void ScreenshotPinnedWindow::closeForInactiveGroup() {
    if (isLiveWindow()) {
        closeLiveWindow();
        return;
    }
    if (m_selectionController)
        m_selectionController->deselectWindow(this);
    if (m_closing) {
        return;
    }
    cancelPendingEdit();
    m_inactiveGroupClosing = true;
    m_hideToTop->setSuppressed(true);
    if (m_originalImage.isNull() || !m_firstContentFramePublished) {
        m_deferredInactiveGroupClose = true;
        return;
    }
    close();
}

void ScreenshotPinnedWindow::cancelDeferredInactiveGroupClose() {
    if (!m_closing) {
        m_deferredInactiveGroupClose = false;
        m_inactiveGroupClosing = false;
        m_hideToTop->setSuppressed(false);
    }
}

void ScreenshotPinnedWindow::schedulePersistence() {
    if (m_interactionCropRect) {
        m_selectionPersistenceDirty = true;
        return;
    }
    if (m_selectionGeometryActive) {
        if (!m_surface.isApplying())
            m_selectionPersistenceDirty = true;
        return;
    }
    if (m_storageWritesSuspended)
        return;
    m_automationRevision = snow_shot::presentation::nextAutomationRevision();
    if (!m_persistenceEnabled || (!m_persistenceWriter && !m_replacementPersistenceWriter) ||
        m_persistenceId.isEmpty() || !m_presented || m_closing || m_persistenceTimer == nullptr) {
        return;
    }
    m_persistenceTimer->start();
}

void ScreenshotPinnedWindow::persistNow() {
    if (m_interactionCropRect) {
        m_selectionPersistenceDirty = true;
        return;
    }
    if (m_selectionGeometryActive) {
        m_selectionPersistenceDirty = true;
        return;
    }
    if (m_storageWritesSuspended)
        return;
    if (!m_persistenceEnabled || (!m_persistenceWriter && !m_replacementPersistenceWriter) ||
        m_persistenceId.isEmpty() || !m_presented || m_closing ||
        (m_originalImage.isNull() && m_originalClipboardContent.isEmpty())) {
        return;
    }
    const auto revision = m_automationRevision;
    const bool replacingSource = hasPendingPersistenceSource();
    const auto snapshot = persistenceRecord();
    // This snapshot fulfills the deferred request. A reentrant writer may request
    // another save, so clear the flag before writing and preserve any newer timer.
    m_selectionPersistenceDirty = false;
    const auto result = writePersistenceRecord(snapshot);
    if (!replacingSource)
        return;
    if (result == ReplacementPersistenceResult::Accepted && revision == m_automationRevision)
        m_persistenceTimer->stop();
    else if (result == ReplacementPersistenceResult::Failed &&
             (m_destroying || !m_persistenceTimer->isActive()))
        showPersistenceFailure(isVisible() && !m_destroying ? this : nullptr);
}

ScreenshotPinnedWindow::ReplacementPersistenceResult ScreenshotPinnedWindow::writePersistenceRecord(
    const snow_shot::storage::PinnedWindowRecord& snapshot) {
    if (hasPendingPersistenceSource()) {
        const auto revision = m_persistenceSourceRevision;
        const auto result = m_replacementPersistenceWriter(snapshot);
        if (result == ReplacementPersistenceResult::Accepted &&
            revision == m_persistenceSourceRevision) {
            m_originalClipboardContent.localFileBytes.clear();
            m_savedPersistenceSourceRevision = revision;
        }
        return result;
    }
    if (m_persistenceWriter)
        m_persistenceWriter(snapshot);
    return ReplacementPersistenceResult::Accepted;
}

void ScreenshotPinnedWindow::acknowledgePersistedFile(
    const snow_shot::storage::PinnedWindowRecord& snapshot) {
    if (!snapshot.originalFileBytes.isEmpty() && snapshot.id == m_persistenceId &&
        snapshot.originalFilePath == m_originalClipboardContent.localFilePath &&
        snapshot.image.cacheKey() == m_originalImage.cacheKey() &&
        snapshot.originalFileBytes == m_originalClipboardContent.localFileBytes) {
        m_originalClipboardContent.localFileBytes.clear();
        m_savedPersistenceSourceRevision = m_persistenceSourceRevision;
    }
}

bool ScreenshotPinnedWindow::persistPendingReplacementBeforeClose() {
    if (!m_persistenceEnabled || !hasPendingPersistenceSource())
        return true;
    if (!m_storageWritesSuspended) {
        const auto result = writePersistenceRecord(persistenceRecord());
        if (result == ReplacementPersistenceResult::PendingCreation ||
            (result == ReplacementPersistenceResult::Accepted && !hasPendingPersistenceSource()))
            return true;
    }
    showPersistenceFailure(isVisible() ? this : nullptr);
    return false;
}

void ScreenshotPinnedWindow::initialPersistenceFailed() {
    m_persistenceEnabled = false;
    m_persistenceTimer->stop();
    m_originalClipboardContent.localFileBytes.clear();
    showPersistenceFailure(isVisible() ? this : nullptr);
}

void ScreenshotPinnedWindow::showPersistenceFailure(QWidget* owner) {
    if (QCoreApplication::closingDown())
        return;
    adqt::widgets::AdMessage::Request message;
    message.key = QStringLiteral("screenshot-pinned-persistence");
    const QString content = tr("The pinned window could not be saved to history");
    message.content = content;
    if (adqt::widgets::AdMessageService::error(std::move(message), owner))
        return;

    // A pending creation can fail after its only window has already closed.
    static QPointer<QMessageBox> notice;
    if (!notice) {
        notice = new QMessageBox(QMessageBox::Warning, QApplication::applicationDisplayName(),
                                 content, QMessageBox::Ok);
        notice->setAttribute(Qt::WA_DeleteOnClose);
        notice->setWindowModality(Qt::NonModal);
        notice->show();
    }
}

void ScreenshotPinnedWindow::removePersistence() {
    if (m_persistenceRemover != nullptr && !m_persistenceId.isEmpty()) {
        m_persistenceRemover(m_persistenceId);
    }
    m_persistenceEnabled = false;
}

snow_shot::storage::PinnedWindowRecord ScreenshotPinnedWindow::persistenceRecord() const {
    snow_shot::storage::PinnedWindowRecord record;
    if (isLiveWindow())
        return record;
    record.id = m_persistenceId;
    record.sourceIdentity = m_sourceIdentity;
    record.creationSource = m_creationSource;
    record.createdUtc = m_createdUtc;
    record.groupId = m_groupId;
    record.sourceKind = !m_originalClipboardContent.localFilePath.isEmpty()
                            ? snow_shot::storage::PinnedWindowSourceKind::ClipboardImageFile
                            : (!m_originalClipboardContent.isEmpty()
                                   ? snow_shot::storage::PinnedWindowSourceKind::ClipboardText
                                   : snow_shot::storage::PinnedWindowSourceKind::ImageData);
    // File pins also carry the decoded image's identity so reloading changed
    // bytes from the same path advances the repository's payload revision.
    record.image = record.sourceKind == snow_shot::storage::PinnedWindowSourceKind::ClipboardText
                       ? QImage()
                       : (animatedImage() ? m_animationSource->firstFrame : m_originalImage);
    record.animationSource = m_animationSource;
    if (m_animationSource)
        record.animationCropRect = m_animationSource->sourceCropRect;
    record.animationSpeedPercent = m_animationSpeedPercent;
    record.animationPlaying = m_animationPlaying;
    record.originalFilePath = m_originalClipboardContent.localFilePath;
    record.originalFileName = QFileInfo(record.originalFilePath).fileName();
    record.originalFileBytes = m_originalClipboardContent.localFileBytes;
    record.originalHtml = m_originalClipboardContent.html;
    record.originalText = m_originalClipboardContent.text;
    record.textStyle = m_originalClipboardContent.textStyle;
    record.textFormat = m_originalClipboardContent.textFormat;
    record.checkerboardEnabled = m_checkerboardEnabled;
    record.firstCreationTextDpi = m_firstCreationTextDpi;
    record.canvasSourceRect = m_canvasSourceRect;
    record.contentCanvasRect = m_backgroundCanvasRect;
    record.surfaceCanvasRect = m_backgroundCanvasRect;
    record.initialWindowSize = m_initialWindowSize;
    record.exactInitialWindowSize = m_exactInitialWindowSize;
    record.nativeGeometry =
        hideToTopActive() ? m_hideToTop->shownGeometry()
                          : snow_shot::presentation::pinnedContentRect(intendedNativeGeometry());
    record.hideToTopMode = hideToTopActive();
    record.hideToTopHandleNativeGeometry = m_hideToTop->handleGeometry();
    record.hideToTopAccentIndex = m_hideToTop->accentIndex();
    if (QScreen* current = screen()) {
        record.screenName = current->name();
        record.screenSerial = current->serialNumber();
        record.screenLogicalGeometry = current->geometry();
        record.screenWindowGeometry = snow_shot::presentation::pinnedScreenGeometry(*current);
        record.screenDpi = current->devicePixelRatio();
        record.placement =
            (!m_surface.platform()->usesControlledInteraction() || hideToTopActive() ||
             m_geometryAnimating || m_attentionOrigin.isValid())
                ? pinned_platform::pinnedPlacement(record.nativeGeometry, *current)
                : decorationPlacement(
                      m_surface.platform()->placement().value_or(
                          pinned_platform::pinnedPlacement(intendedNativeGeometry(), *current)),
                      current, false);
        record.preThumbnailPlacement =
            m_preThumbnailPlacement.isValid()
                ? decorationPlacement(m_preThumbnailPlacement, current, false)
                : pinned_platform::pinnedPlacement(
                      snow_shot::presentation::pinnedContentRect(m_preThumbnailNativeGeometry),
                      *current);
        record.hideToTopPlacement =
            pinned_platform::pinnedPlacement(record.hideToTopHandleNativeGeometry, *current);
    }
    record.scalePercent = m_scalePercent;
    if (m_attentionOrigin.isValid() && m_attentionPlacement)
        record.placement = decorationPlacement(*m_attentionPlacement, screen(), false);
    record.opacityPercent = m_opacityPercent;
    record.clickThroughOpacityPercent = m_clickThroughOpacityPercent;
    record.cropRect = m_cropRect;
    record.imageTransform = m_imageTransform;
    record.quarterTurns = m_quarterTurns;
    record.thumbnailMode = m_thumbnailMode;
    record.clickThroughMode = m_clickThroughActive;
    record.lockedMode = m_lockedMode;
    record.alwaysOnTop = m_alwaysOnTop;
    record.showBorder = m_showBorder;
    record.showShadow = m_showShadow;
    record.transparentLayerMode = m_transparentLayerMode;
    record.preThumbnailNativeGeometry =
        snow_shot::presentation::pinnedContentRect(m_preThumbnailNativeGeometry);
    record.borderAppearance = m_borderAppearance;
    record.canvasSession = m_runtime.serializeDocumentSession();
    record.textAnnotations = m_textAnnotations.serialize();
    record.recognitionResults =
        m_recognitionTargetReady && m_recognitionSession != nullptr
            ? serializeRecognitionResults(m_recognitionSession->recognitionResultsSnapshot())
            : serializeRecognitionResults(m_recognitionResults);
    record.textType = m_textType;
    record.recognitionVisible =
        m_initialTextDisplay ||
        (m_ocrMode && m_recognitionSession != nullptr &&
         m_recognitionSession->mode() == ScreenshotRecognitionSessionController::Mode::Text &&
         m_recognitionSession->originalImageVisible() && m_displayOcrPresentation != nullptr);
    record.translationVisible =
        record.recognitionVisible &&
        ((m_initialTextDisplay &&
          m_textType == snow_shot::storage::PinnedTextType::TranslationResults) ||
         (m_recognitionSession != nullptr && m_recognitionSession->translating()));
    record.updatedUtc = QDateTime::currentDateTimeUtc();
    return record;
}

snow_shot::storage::PinnedWindowRecord ScreenshotPinnedWindow::persistenceSnapshot() const {
    return persistenceRecord();
}

void ScreenshotPinnedWindow::suspendStorageWrites() {
    if (isLiveWindow())
        return;
    checkpointStorage();
    m_storageWritesSuspended = true;
}

void ScreenshotPinnedWindow::checkpointStorage() {
    if (m_persistenceTimer)
        m_persistenceTimer->stop();
    persistNow();
}

void ScreenshotPinnedWindow::resumeStorageWrites(const QString& oldRoot, const QString& newRoot) {
    if (isLiveWindow())
        return;
    const auto path = QDir::cleanPath(m_originalClipboardContent.localFilePath);
    if (path.startsWith(QDir::cleanPath(oldRoot) + u'/', Qt::CaseInsensitive))
        m_originalClipboardContent.localFilePath =
            QDir(newRoot).filePath(QDir(oldRoot).relativeFilePath(path));
    m_storageWritesSuspended = false;
    schedulePersistence();
}

void ScreenshotPinnedWindow::restorePersistentState(const Config& config) {
    m_hiddenTextSelectionSource = nullptr;
    m_quickTextAnnotationModelRevision = ~quint64(0);
    m_textAnnotations = {};
    m_textAnnotationRenderer.clear();
    if (config.restorePersistentState)
        static_cast<void>(m_textAnnotations.restore(config.persistedTextAnnotations));
    m_textAnnotationSnapshot = {};
    if (m_screenshotRenderer)
        m_screenshotRenderer->setTextAnnotations({});
    m_textAnnotationSourceOcr = nullptr;
    m_textAnnotationSourceDocument = nullptr;
    m_textAnnotationRenderedRevision = ~quint64(0);
    m_exactInitialWindowSize = config.restorePersistentState &&
                                       config.persistedExactInitialWindowSize.isValid() &&
                                       !config.persistedExactInitialWindowSize.isEmpty()
                                   ? config.persistedExactInitialWindowSize
                                   : QSizeF();
    m_cropRect = config.restorePersistentState ? config.persistedCropRect : std::nullopt;
    if (m_cropRect && (!screenshot_pinned_crop_geometry::valid(*m_cropRect) ||
                       !QRectF(QPointF(), m_originalPixelSize).contains(*m_cropRect)))
        m_cropRect.reset();
    m_recognitionEmptyViewportVisibility.reset();
    if (m_borderFrame != nullptr)
        static_cast<PinnedDecorationFrame*>(m_borderFrame)->clearShadowCache();
    m_lockedMode = config.restorePersistentState && config.persistedLockedMode &&
                   !config.persistedThumbnailMode && !config.persistedHideToTopMode;
    if (m_scaleLabel) {
        m_scaleLabel->setMessage(CanvasStatusReadout::Message::Scale, qRound(m_scalePercent));
        m_scaleLabel->dismiss();
    }
    applyRuntimeBorderColor();
    if (m_lockAction) {
        const QSignalBlocker blocker(m_lockAction);
        m_lockAction->setChecked(m_lockedMode);
    }
    const int clickThroughPercent = config.persistedClickThroughOpacityPercent;
    m_clickThroughOpacityPercent =
        config.restorePersistentState && clickThroughPercent >= 0 && clickThroughPercent <= 100
            ? clickThroughPercent
            : 50;
    m_borderAppearance = config.borderAppearance;
    m_checkerboardEnabled = config.checkerboardEnabled;
    m_transparentLayerMode =
        config.restorePersistentState ? config.persistedTransparentLayerMode : std::nullopt;
    if (!m_checkerboardEnabled && !m_originalImage.isNull()) {
        m_checkerboardEnabled = m_originalImage.hasAlphaChannel();
    }
    const bool compoundSelection =
        m_borderAppearance && m_borderAppearance->region &&
        (m_borderAppearance->region->custom() || m_borderAppearance->region->rectCount() != 1);
    const bool allowsDefaultDecoration =
        compoundSelection || !m_borderAppearance ||
        (!m_borderAppearance->hasShadow && !m_borderAppearance->hasBorder);
    const snow_shot::storage::PinToScreenSettings settings;
    m_showBorder = config.initialBorderVisible.value_or(settings.showBorderByDefault() &&
                                                        allowsDefaultDecoration);
    m_showShadow = config.initialShadowVisible.value_or(settings.showShadowByDefault() &&
                                                        allowsDefaultDecoration);
    updateBorderOutline();
    if (!config.restorePersistentState) {
        m_thumbnailMode = false;
        m_preThumbnailNativeGeometry = {};
        m_preThumbnailPlacement = {};
        return;
    }
    // Applied before the native window exists: the cleared hint then shapes
    // the window flags the platform window is created with.
    m_alwaysOnTop = config.persistedAlwaysOnTop;
    applyStaysOnTopFlag(this, m_alwaysOnTop, m_surface.platform());
    m_showBorder = config.persistedShowBorder;
    m_showShadow = config.persistedShowShadow;
    // The scale value is not restored state: it derives from the restored
    // physical geometry alone, so the monitor DPI never influences it.
    m_hideToTop->setAccentIndex(config.persistedHideToTopAccentIndex);
    m_opacityPercent = qBound(config.persistedHideToTopMode ? kMinimumOpacityPercent : 1,
                              config.persistedOpacityPercent, kMaximumOpacityPercent);
    updateBorderOutline();
    applyEffectiveOpacity();
    m_imageTransform = config.persistedImageTransform;
    m_quarterTurns = qBound(0, config.persistedQuarterTurns, 3);
    m_thumbnailMode = config.persistedThumbnailMode;
    m_preThumbnailNativeGeometry =
        snow_shot::presentation::pinnedOuterRect(config.persistedPreThumbnailNativeGeometry);
    if (screen())
        m_preThumbnailPlacement =
            config.persistedPreThumbnailPlacement.isValid()
                ? decorationPlacement(config.persistedPreThumbnailPlacement, screen(), true)
                : pinned_platform::pinnedPlacement(m_preThumbnailNativeGeometry, *screen());
    m_firstCreationTextDpi =
        config.persistedFirstCreationTextDpi > 0.0
            ? config.persistedFirstCreationTextDpi
            : (config.formattedTextDocument != nullptr ? config.formattedTextDevicePixelRatio
                                                       : 1.0);
    if (!config.persistedCanvasSession.isEmpty()) {
        static_cast<void>(m_runtime.restoreDocumentSession(config.persistedCanvasSession));
    }
    updateThumbnailPresentation();
}

bool ScreenshotPinnedWindow::event(QEvent* event) {
    if (event &&
        (event->type() == QEvent::Show || event->type() == QEvent::Hide ||
         event->type() == QEvent::WinIdChange || event->type() == QEvent::WindowStateChange ||
         event->type() == QEvent::DevicePixelRatioChange))
        scheduleLivePresentation();
    // Member QObjects emit child events while C++ member destruction is in progress.
    // Their callbacks must not access controllers or guarded pointers already destroyed.
    if (m_destroying)
        return QWidget::event(event);
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (event && event->type() == QEvent::WinIdChange)
        m_windowsNativeDpi = 0;
#endif
    if (event && (event->type() == QEvent::Show || event->type() == QEvent::Hide ||
                  event->type() == QEvent::Move || event->type() == QEvent::Resize ||
                  event->type() == QEvent::Close))
        m_automationRevision = snow_shot::presentation::nextAutomationRevision();
    // QObject deletes this window while handling DeferredDelete. Never inspect
    // member state after forwarding that event to the base implementation.
    if (event != nullptr && event->type() == QEvent::DeferredDelete) {
        return QWidget::event(event);
    }
    if (handleMouseOperation(this, event))
        return true;
    if (handleExportDrag(this, event))
        return true;

    const bool pointerPresenceChanged =
        event != nullptr &&
        (event->type() == QEvent::Enter || event->type() == QEvent::Leave ||
         event->type() == QEvent::MouseMove || event->type() == QEvent::DragEnter ||
         event->type() == QEvent::DragMove || event->type() == QEvent::DragLeave);
    if (pointerPresenceChanged && !(event->type() == QEvent::Leave && m_nonClientPointerInside))
        setControlsPointerInside(event->type() != QEvent::Leave &&
                                 event->type() != QEvent::DragLeave);
    // Qt can send a child leave against the old frame after a move. Only the
    // top-level leave means the pointer has left the pin.
    if (event && event->type() == QEvent::Leave && !m_windowDragActive && !m_systemSizingActive)
        clearWindowDragCursor();
    if (m_surface.platform() && m_surface.platform()->usesControlledInteraction() && m_presented &&
        !m_closing) {
        if (handlePinnedGesture(this, event))
            return true;
    }
    if (event != nullptr && event->type() == QEvent::Hide) {
        if (m_selectionController)
            m_selectionController->deselectWindow(this);
        setFileDragActive(false);
        m_nonClientPointerInside = false;
        m_pointerPresence->setActive(false);
        if (m_clickThroughExitButton != nullptr) {
            m_clickThroughExitButton->hide();
            if (m_clickThroughMoveButton != nullptr) {
                m_clickThroughMoveButton->hide();
            }
            if (m_clickThroughOpacityEditor != nullptr) {
                m_clickThroughOpacityEditor->hide();
            }
        }
    }
    const bool windowActivationChanged =
        event != nullptr &&
        (event->type() == QEvent::WindowActivate || event->type() == QEvent::WindowDeactivate);
    if (windowActivationChanged) {
        m_windowActive = event->type() == QEvent::WindowActivate;
    }
    const bool scaleMayHaveChanged =
        event != nullptr && event->type() == QEvent::DevicePixelRatioChange;
    const bool assignedScreenMayHaveChanged =
        event != nullptr && event->type() == QEvent::ScreenChangeInternal;
    const bool nativeGeometryMayHaveSettled =
        event != nullptr &&
        (event->type() == QEvent::UpdateRequest || event->type() == QEvent::LayoutRequest ||
         event->type() == QEvent::Move || event->type() == QEvent::Resize ||
         event->type() == QEvent::WindowActivate || event->type() == QEvent::WindowDeactivate ||
         event->type() == QEvent::WindowStateChange || scaleMayHaveChanged ||
         assignedScreenMayHaveChanged);
    const bool handled = QWidget::event(event);
    if (event && event->type() == QEvent::UpdateRequest && !m_closing)
        m_surface.platform()->updateTransparentPixelInput();
    if (event && (event->type() == QEvent::Show || event->type() == QEvent::Hide ||
                  event->type() == QEvent::WindowStateChange || assignedScreenMayHaveChanged))
        updateAnimationSuspension();
    if (event && event->type() == QEvent::WindowStateChange && !m_surface.platform()->isMinimized())
        updateCanvasViewport();
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (event != nullptr && event->type() == QEvent::WinIdChange &&
        m_surface.platform() != nullptr && !m_surface.platform()->usesControlledInteraction()) {
        if (QWindow* handle = windowHandle()) {
            handle->installEventFilter(this);
        }
    }
#endif
    if (m_hideToTop != nullptr && (pointerPresenceChanged || nativeGeometryMayHaveSettled)) {
        m_hideToTop->refreshPointer();
    }
    if (windowActivationChanged) {
        applyRuntimeBorderColor();
    }
    if (scaleMayHaveChanged && !m_surface.platform()->usesControlledInteraction()) {
        m_preserveScaleForSettledGeometry = false;
        scheduleNativeScaleAdoption();
        updateBorderOutline();
        updateControlsVisibility();
    }
    if (nativeGeometryMayHaveSettled) {
        if (m_surface.geometry() != nullptr && m_surface.geometry()->hasInteractiveTransaction() &&
            !m_windowDragActive && !controlsInteractiveGeometry() &&
            m_surface.platform()->systemInteractionReleased()) {
            static_cast<void>(finishNativeGeometryInteraction());
        }

        static_cast<void>(reconcilePassiveNativeGeometry());
        if (m_clickThroughActive && isVisible() && !updateClickThroughExitButtonGeometry()) {
            static_cast<void>(setClickThroughMode(false));
        }
    }
    if (m_accessibility && event &&
        (event->type() == QEvent::Show || event->type() == QEvent::Hide ||
         event->type() == QEvent::Move || event->type() == QEvent::Resize ||
         event->type() == QEvent::WindowStateChange ||
         event->type() == QEvent::DevicePixelRatioChange ||
         event->type() == QEvent::LanguageChange))
        m_accessibility->update(event->type() == QEvent::LanguageChange);
    return handled;
}

bool ScreenshotPinnedWindow::nativeEvent(const QByteArray& eventType, void* message,
                                         qintptr* result) {
#ifdef Q_OS_WIN
    if (message) {
        const auto* native = static_cast<const MSG*>(message);
        if (native->message == WM_ENTERSIZEMOVE || native->message == WM_EXITSIZEMOVE ||
            native->message == WM_MOVING || native->message == WM_SIZING)
            snow_shot::runtime::RuntimeActivityTracker::shared().markActivity();
    }
    if (!m_closing && pinned_platform::PinnedSurface::usesPhysicalDesktop() &&
        PinnedWindowWindowsEvents::handle(*this, eventType, message, result))
        return true;
#endif
    return QWidget::nativeEvent(eventType, message, result);
}

void ScreenshotPinnedWindow::changeEvent(QEvent* event) {
    if (event != nullptr && event->type() == QEvent::LanguageChange) {
        retranslateUi();
        refreshColorSwatch();
        if (m_liveSource) {
            QEvent languageChange(QEvent::LanguageChange);
            QCoreApplication::sendEvent(m_liveSource.get(), &languageChange);
        }
        updateLiveState();
    }
    QWidget::changeEvent(event);
}

void ScreenshotPinnedWindow::retranslateUi() {
    if (m_shakeMessage && m_shakeMessage->isOpen())
        showShakeMessage(false);
    retranslateCloseConfirmations();
    refreshRectangularSelectionPrompt();
    const auto updateWidget = [](QWidget* widget) {
        if (widget == nullptr) {
            return;
        }
        const QString source = widget->property(kTranslationSourceProperty).toString();
        if (source.isEmpty()) {
            return;
        }
        const QByteArray sourceUtf8 = source.toUtf8();
        const QString translated = translatePinnedText(sourceUtf8.constData());
        widget->setToolTip(translated);
        widget->setAccessibleName(translated);
    };

    updateWidget(m_editButton);
    updateWidget(m_closeButton);
    updateWidget(m_selectionIndicator);
    updateWidget(m_clickThroughMoveButton.get());
    updateWidget(m_clickThroughExitButton.get());
    retranslateScreenshotToolPalette(m_clickThroughOpacityEditor.get());

    if (m_contextMenu != nullptr) {
        for (QAction* action : m_contextMenu->findChildren<QAction*>()) {
            if (action == nullptr) {
                continue;
            }
            const QString source = action->property(kTranslationSourceProperty).toString();
            if (!source.isEmpty()) {
                const QByteArray sourceUtf8 = source.toUtf8();
                setActionDisplayText(action, translatePinnedText(sourceUtf8.constData()));
            }
        }
        if (m_opacityActions != nullptr) {
            for (QAction* action : m_opacityActions->actions()) {
                if (action != nullptr) {
                    action->setText(translatePinnedText("%1%").arg(action->data().toInt()));
                }
            }
        }
        if (m_scaleActions != nullptr) {
            for (QAction* action : m_scaleActions->actions()) {
                if (action != nullptr) {
                    action->setText(translatePinnedText("%1%").arg(action->data().toInt()));
                }
            }
        }
        refreshContextMenu();
    }
}

bool ScreenshotPinnedWindow::present(const Config& requestedConfig,
                                     std::function<void(bool, QImage)> completion) {
    Config config = requestedConfig;
    if (config.placement.isValid()) {
        config.screen = pinned_platform::pinnedDisplay(config.placement, config.screen);
        if (config.screen)
            config.nativeGeometry =
                pinned_platform::pinnedWindowRect(config.placement, *config.screen);
    }

    SNOW_SHOT_PIN_PERF_SCOPE("window.present");
    SNOW_SHOT_PIN_PERF_MILESTONE("window.present_enter");
    const QRectF contentCanvasRect = config.canvasSourceRect.normalized();
    ScreenshotImageSource imageSource = config.imageSource;
    if (m_presented || isVisible() || config.screen == nullptr ||
        !config.nativeGeometry.isValid() || config.nativeGeometry.isEmpty() ||
        !contentCanvasRect.isValid() || contentCanvasRect.isEmpty() ||
        (!imageSource.isValid() && !config.imageLoader && !config.liveSource) ||
        (config.formattedTextDocument != nullptr &&
         (!std::isfinite(config.formattedTextDevicePixelRatio) ||
          config.formattedTextDevicePixelRatio <= 0.0)) ||
        m_canvas == nullptr) {
        qWarning("Pinned window presentation failed: stage=config_validation");
        return false;
    }
    invalidatePendingCopy();
    m_liveSource = config.liveSource;
    updateImageUpscalingMode();
    m_persistenceEnabled = !isLiveWindow();
    m_selectionPersistenceDirty = false;
    m_persistenceRemovalRequested = false;
    m_closeIntent = snow_shot::storage::PinnedWindowCloseIntent::Preserve;
    m_closeSnapshot.reset();
    m_closeStatePersisted = false;
    m_deferredInactiveGroupClose = false;
    m_inactiveGroupClosing = false;
    applyRuntimeBorderColor();
    updateShowMainInterfaceAction();

#if defined(Q_OS_WIN) || defined(_WIN32)
    const qreal screenScale = std::max<qreal>(1.0, config.screen->devicePixelRatio());
    const QRect outerGeometry = snow_shot::presentation::pinnedOuterRect(config.nativeGeometry);
    const QSize logicalSize(std::max(1, qRound(outerGeometry.width() / screenScale)),
                            std::max(1, qRound(outerGeometry.height() / screenScale)));
    if (!logicalSize.isValid() || logicalSize.isEmpty()) {
        qWarning("Pinned window presentation failed: stage=logical_geometry");
        return false;
    }
#else
    const QRect outerGeometry = snow_shot::presentation::pinnedOuterRect(config.nativeGeometry);
    const QRect logicalGeometry =
        snow_shot::presentation::pinnedLogicalRect(outerGeometry, config.screen);
    if (!logicalGeometry.isValid() || logicalGeometry.isEmpty()) {
        qWarning("Pinned window presentation failed: stage=logical_geometry");
        return false;
    }
#endif

    // Qt may recreate an existing native window when its screen changes. Set
    // the screen before winId() so every native operation uses the final HWND.
    m_auxiliaryWindowInteractionActive = false;
    m_forwardingNativeExposeEvent = false;
    setScreen(config.screen);
    m_canvasSourceRect = contentCanvasRect;
    m_backgroundCanvasRect = m_canvasSourceRect;
    m_imageSource = std::move(imageSource);
    m_animationSource = config.animationSource;
    m_presentationCompletion = std::move(completion);
    m_imageLoader = config.imageLoader;
    m_printService = config.printService;
    m_airDropService = config.airDropService;
    m_exportTaskOwner.reset();
    cancelCloudUpload();
    ++m_presentationGeneration;
    m_pinnedRenderCache.reset();
    endWindowShake(true);
    if (m_shakeMessage)
        m_shakeMessage->close();
    m_deferredPresentationSetupScheduled = false;
    cancelPendingEdit();
    m_recognitionTargetReady = false;
    m_firstContentFramePublished = false;
    m_firstFramePaintPending = false;
    m_firstFramePaintSucceeded = true;
    m_deferFirstFrameNativeFlush = false;
    m_completePresentationAfterFirstFrame = false;
    // A materialized source may only be a geometry placeholder when a loader
    // is present. Do not expose it to OCR or editing as the final image.
    m_originalImage = !m_imageLoader && m_imageSource.isMaterialized()
                          ? m_imageSource.materializedImage
                          : QImage();
    if (!m_originalImage.isNull() && m_originalImage.devicePixelRatio() != 1.0) {
        if (!snowCanvasDetachImage(m_originalImage))
            m_originalImage = {};
        m_originalImage.setDevicePixelRatio(1.0);
    }
    const QImage& preparedDisplay = config.preparedDisplayImage;
    const bool displayPrepared = !m_originalImage.isNull() &&
                                 preparedDisplay.size() == m_originalImage.size() &&
                                 preparedDisplay.format() == QImage::Format_ARGB32_Premultiplied &&
                                 preparedDisplay.devicePixelRatio() == 1.0 &&
                                 (!preparedDisplay.colorSpace().isValid() ||
                                  preparedDisplay.colorSpace() == QColorSpace(QColorSpace::SRgb));
    m_transformedImage = animatedImage() ? m_animationSource->firstDisplayFrame
                         : displayPrepared
                             ? preparedDisplay
                             : ScreenshotResultCompositor::normalizeImage(m_originalImage);
    if (!m_transformedImage.isNull()) {
        m_imageSource.materializedImage = m_transformedImage;
    }
    m_originalPixelSize = !m_originalImage.isNull()
                              ? m_originalImage.size()
                              : QSize(std::max(1, qRound(m_canvasSourceRect.width())),
                                      std::max(1, qRound(m_canvasSourceRect.height())));
    m_ocrSupported = !animatedImage() && screenshotOcrImageWithinPixelLimit(m_originalPixelSize);
    m_ocrReady = false;
    m_ocrMode = false;
    m_hiddenTextSelection = false;
    initializeTextType(config);
    m_formattedTextDocument = config.formattedTextDocument;
    m_formattedPlainText = config.formattedPlainText;
    m_formattedTextDevicePixelRatio =
        config.formattedTextDocument != nullptr ? config.formattedTextDevicePixelRatio : 1.0;
    m_firstCreationTextDpi = config.restorePersistentState ? config.persistedFirstCreationTextDpi
                                                           : m_formattedTextDevicePixelRatio;
    m_originalClipboardContent = config.originalClipboardContent;
    if (m_formattedTextDocument != nullptr && m_formattedPlainText.isEmpty()) {
        m_formattedPlainText = m_formattedTextDocument->toPlainText();
    }
    m_formattedTextAvailable = m_formattedTextDocument != nullptr;
    m_staticAutomaticTextRecognition = config.automaticTextRecognition;
    m_staticEditingEnabled = config.enableEditing;
    m_automaticTextRecognition =
        !isLiveWindow() && !animatedImage() && m_staticAutomaticTextRecognition;
    m_mouseWheelZoomMode = config.mouseWheelZoomMode;
    m_imageTransform.reset();
    m_recognition = config.recognition;
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    m_qrRecognition = config.qrRecognition;
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    m_tableRecognition = config.tableRecognition;
#endif
    m_recognitionProvider = config.recognitionProvider;
    m_recognitionResults = config.recognitionResults;
    if (!config.persistedRecognitionResults.isEmpty()) {
        const ScreenshotRecognitionResults restored = decodeScreenshotPinnedRecognition(
            config.persistedRecognitionResults, QApplication::font());
        if (!restored.isEmpty()) {
            m_recognitionResults = restored;
        }
    }
    sanitizeEditionRecognitionResults(m_recognitionResults);
    m_persistenceWriter = config.persistenceWriter;
    m_replacementPersistenceWriter = config.replacementPersistenceWriter;
    m_savedPersistenceSourceRevision = m_persistenceSourceRevision;
    m_persistenceRemover = config.persistenceRemover;
    m_persistenceCloser = config.persistenceCloser;
    m_persistenceHider = config.persistenceHider;
    m_showAllWindowsRequested = config.showAllWindowsRequested;
    m_hideOtherWindowsRequested = config.hideOtherWindowsRequested;
    m_unpresentedGroupPins = config.unpresentedGroupPins;
    m_closeUnpresentedPins = config.closeUnpresentedPins;
    m_shakeToggleOtherWindowsRequested = config.shakeToggleOtherWindowsRequested;
    m_creationSource = config.creationSource;
    m_sourceIdentity = config.sourceIdentity;
    m_sourcePinAvailable = true;
    m_createdUtc = config.sourceCreatedUtc.isValid() ? config.sourceCreatedUtc
                                                     : QDateTime::currentDateTimeUtc();
    if (m_selectionController)
        m_selectionController->unregisterWindow(this);
    m_selectionController = config.selectionController;
    m_groupManager = config.groupManager;
    m_stackingCoordinator = config.stackingCoordinator ? config.stackingCoordinator.data()
                            : m_groupManager           ? m_groupManager->stackingCoordinator()
                                                       : nullptr;
    m_groupId = config.groupId.trimmed();
    if (m_groupId.isEmpty()) {
        m_groupId =
            m_groupManager != nullptr ? m_groupManager->activeGroupId() : QStringLiteral("default");
    }
    if (m_groupManager != nullptr && !m_groupManager->contains(m_groupId)) {
        m_groupId = m_groupManager->activeGroupId();
    }
    if (!config.persistenceId.isEmpty()) {
        m_persistenceId = config.persistenceId;
    } else if (m_persistenceId.isEmpty()) {
        m_persistenceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    }
    if (m_stackingCoordinator && !isLiveWindow())
        m_stackingCoordinator->track(this, m_persistenceId, m_groupId);
    if (m_groupManager != nullptr) {
        m_groupManager->registerWindow(this, m_groupId);
        connect(m_groupManager, &snow_shot::presentation::PinnedWindowGroupManager::groupsChanged,
                this, &ScreenshotPinnedWindow::refreshContextMenuIfVisible, Qt::UniqueConnection);
        connect(m_groupManager,
                &snow_shot::presentation::PinnedWindowGroupManager::activeGroupChanged, this,
                &ScreenshotPinnedWindow::refreshContextMenuForGroup, Qt::UniqueConnection);
        connect(m_groupManager,
                &snow_shot::presentation::PinnedWindowGroupManager::groupDeletionRequested, this,
                &ScreenshotPinnedWindow::deleteIfInGroup, Qt::UniqueConnection);
    }
    if (m_recognitionResults.text.has_value()) {
        m_recognitionResults.text->filteredImage = {};
    }
    m_initialWindowSize = config.initialWindowSize.isValid() && !config.initialWindowSize.isEmpty()
                              ? config.initialWindowSize
                              : config.nativeGeometry.size();
    restorePersistentState(config);
    if (!config.initialCanvasSession.isEmpty() &&
        !m_runtime.restoreDocumentSession(config.initialCanvasSession)) {
        finishPresentation(false);
        return false;
    }
    if (!config.initialCanvasTool.isEmpty()) {
        const auto& tools = snow_shot::app::mcp::mcpCanvasTools();
        const auto tool = tools.constFind(config.initialCanvasTool);
        if (tool == tools.cend() || !m_canvas->setCanvasTool(*tool)) {
            finishPresentation(false);
            return false;
        }
    }
    // The scale value is the exact ratio encoded by window geometry. Whole
    // percent rounding belongs only to UI display and wheel-level navigation.
    // A window restored in thumbnail mode reports the scale of the geometry it
    // will return to, which the thumbnail rectangle itself does not encode.
    const QSizeF scaleBaseline = scaleReferenceSize();
    const QSize encodedSize =
        m_thumbnailMode && m_preThumbnailNativeGeometry.isValid()
            ? snow_shot::presentation::pinnedContentRect(m_preThumbnailNativeGeometry).size()
            : config.nativeGeometry.size();
    m_scalePercent = screenshotPinnedRestoredScalePercent(
        scaleBaseline, encodedSize, config.persistedScalePercent,
        config.restorePersistentState && (m_cropRect || !m_exactInitialWindowSize.isEmpty()));
    SNOW_SHOT_PIN_PERF_MILESTONE("window.state_initialized");
    if (m_surface.geometry() == nullptr || !m_surface.geometry()->initialize(outerGeometry)) {
        qWarning("Pinned window presentation failed: stage=native_geometry_initialization");
        finishPresentation(false);
        return false;
    }
    if (m_editButton != nullptr) {
        m_editButton->hide();
    }
    // Canvas input is enabled only after the edit controller selects an
    // interactive drawing tool. This also resets reused presentation state.
    m_canvas->setInteractionEnabled(false);

    m_screenshotRenderer->setImageSource(m_imageSource);
    if (config.restorePersistentState && !m_originalImage.isNull() &&
        (!m_imageTransform.isIdentity() ||
         (config.persistedContentCanvasRect.isValid() &&
          config.persistedContentCanvasRect != m_canvasSourceRect))) {
        // Older pins can have different pixel densities on the two canvas axes.
        // Their persisted drawing coordinates belong to this exact displayed frame.
        const QRectF displayedCanvas =
            screenshot_pinned_export::geometry(m_originalImage.size(), m_canvasSourceRect,
                                               config.persistedContentCanvasRect, m_imageTransform,
                                               {}, false)
                .canvas;
        if (animatedImage() && !m_imageTransform.isIdentity()) {
            if (config.initialPreparedAnimationFrame.isNull() ||
                config.initialPreparedAnimationTransform != m_imageTransform) {
                finishPresentation(false);
                return false;
            }
            m_transformedImage = config.initialPreparedAnimationFrame;
            m_backgroundCanvasRect = displayedCanvas;
        } else {
            rebuildTransformedImage(displayedCanvas);
        }
        m_imageSource =
            ScreenshotImageSource::fromImage(m_transformedImage, m_backgroundCanvasRect);
        m_screenshotRenderer->setImageSource(m_imageSource);
    }
    m_screenshotRenderer->setImageViewportPhysicalSize({});
    m_screenshotRenderer->setPinnedResultSurface(m_backgroundCanvasRect);
    const bool deferContent = static_cast<bool>(m_imageLoader) || !m_imageSource.isMaterialized();
    m_canvas->setCanvasContentVisible(!deferContent);
    // The pinned renderer paints its image in renderBeforeCanvas, even when the
    // canvas scene content is suppressed. Keep the deferred shell transparent
    // by withholding the source until materialization completes.
    if (deferContent) {
        m_screenshotRenderer->setImageSource({});
    }
    SNOW_SHOT_PIN_PERF_MILESTONE("window.canvas_configured");
    if (config.presentationPolicy == PresentationPolicy::PersistOnly) {
        const bool ready = !deferContent && !m_originalImage.isNull();
        finishPresentation(ready, m_originalImage);
        return ready;
    }
#if defined(Q_OS_WIN) || defined(_WIN32)
    // Only local dimensions belong to QWidget. The screen position is a
    // physical-pixel property of the HWND and is applied after creation.
    resize(logicalSize);
#else
    setGeometry(logicalGeometry);
#endif
    ensurePolished();
    if (layout() != nullptr) {
        layout()->activate();
    }

    const WId nativeWindowId = winId();
    SNOW_SHOT_PIN_PERF_MILESTONE("window.hwnd_created");
    SNOW_SHOT_PIN_PERF_COUNTER("window.hwnd", static_cast<qint64>(nativeWindowId));
    if (QWindow* handle = windowHandle()) {
        handle->setMinimumSize(QSize(1, 1));
        connect(handle, &QWindow::screenChanged, this, [this]() {
            if (m_surface.platform()->usesControlledInteraction())
                reconcilePlatformEnvironment();
            else
                scheduleNativeScaleAdoption();
            QTimer::singleShot(0, this, [this]() {
                if (m_clickThroughActive && !updateClickThroughExitButtonGeometry()) {
                    static_cast<void>(setClickThroughMode(false));
                }
            });
        });
    }
    const auto applyInitialGeometry = [this, &config, outerGeometry] {
        if (!m_surface.platform()->usesControlledInteraction())
            return applyAndVerifyNativeGeometry(outerGeometry);
        return m_surface.platform()->applyStablePlacement(
            config.placement.isValid()
                ? decorationPlacement(config.placement, config.screen, true)
                : pinned_platform::pinnedPlacement(outerGeometry, *config.screen),
            config.screen);
    };
    updateCanvasViewport();
    if (!m_surface.platform()->attach() || !applyInitialGeometry()) {
        finishPresentation(false);
        return false;
    }
    m_platformPlacement = m_surface.platform()->placement();
    SNOW_SHOT_PIN_PERF_MILESTONE("window.geometry_updated");
    SNOW_SHOT_PIN_PERF_MILESTONE("window.edit_controller_deferred");

    if (!animatedImage())
        configureRecognitionSession();
    SNOW_SHOT_PIN_PERF_MILESTONE("window.recognition_session_ready");
    SNOW_SHOT_PIN_PERF_MILESTONE("window.pinned_toolbar_deferred");
    // Recognition availability is derived from the recognition pointers, and the
    // lazily constructed feature is only reachable through the provider, so it
    // must be resolved here — before anything can ask whether recognition is
    // possible, not only once a recognition action has been triggered.
    if (!animatedImage())
        ensureRecognitionProviders();
    // Cached recognition results arrive with the config, while the deferred
    // setup pass only refreshes the menu after the first frame publishes on a
    // later loop iteration. Reflect the cached availability immediately so the
    // recognition actions are consistent as soon as the pin is presented.
    refreshContextMenu();

    if (config.restorePersistentState && config.persistedHideToTopMode && !m_thumbnailMode) {
        if (m_hideToTop->prepareRestore(
                screenshot_pinned_hide_to_top::screenGeometry(config.screen),
                config.persistedHideToTopHandleNativeGeometry)) {
            m_initialTextDisplay.reset();
            m_recognitionResults.visibleConversion.reset();
            m_recognitionResults.visibleLatex = false;
        }
    }
    const bool restoreClickThrough =
        config.restorePersistentState && config.persistedClickThroughMode &&
        !config.persistedHideToTopMode && !config.persistedThumbnailMode;
    setShowWithoutActivating(restoreClickThrough || hideToTopActive() ||
                             config.presentationPolicy == PresentationPolicy::PreserveFocus);
    configureAnimationPlayback(config.restorePersistentState ? config.persistedAnimationSpeedPercent
                                                             : 100,
                               !config.restorePersistentState || config.persistedAnimationPlaying);
    SNOW_SHOT_PIN_PERF_MILESTONE("window.before_show");
    show();
    SNOW_SHOT_PIN_PERF_MILESTONE("window.show_returned");
    SNOW_SHOT_PIN_PERF_MILESTONE("window.shell_visible");
    if (!applyInitialGeometry()) {
        hide();
        finishPresentation(false);
        return false;
    }
    m_platformPlacement = m_surface.platform()->placement();
    if (!m_surface.geometry()->beginProgrammatic(
            m_surface.platform()->usesControlledInteraction() ? observedNativeGeometry()
                                                              : authoritativeNativeGeometry(),
            ScreenshotPinnedNativeGeometryController::Origin::InitialPlacement)) {
        hide();
        finishPresentation(false);
        return false;
    }
    static_cast<void>(m_surface.geometry()->commitTarget());
    SNOW_SHOT_PIN_PERF_MILESTONE("window.post_show_geometry");
    m_presented = true;
    m_accessibility->update();
    refreshColorSwatch();
    if (m_selectionController && !isLiveWindow())
        m_selectionController->registerWindow(this);
    if (restoreClickThrough && !setClickThroughMode(true)) {
        qWarning("Pinned window click-through restoration failed");
    }
    if (config.initialAnnotationMode && canEnterEditMode())
        m_pendingEdit = PendingEdit::FirstFrame;
    if (m_stackingCoordinator && !isLiveWindow())
        m_stackingCoordinator->presented(this, config.presentationPolicy ==
                                                   PresentationPolicy::PreserveFocus);
    SNOW_SHOT_PIN_PERF_MILESTONE("window.post_show_stacking");
#if defined(Q_OS_WIN) || defined(_WIN32)
    // A materialized live pin attaches its presenter during its first paint.
    const bool paintBeforeActivation =
        !deferContent && !isLiveWindow() && paintFirstFrameSynchronously();
#else
    constexpr bool paintBeforeActivation = false;
#endif
    if (paintBeforeActivation) {
        // A ready image can reach the backing store before the native activation
        // handshake, which can wait on the foreground process's input queue.
        const QPointer<ScreenshotPinnedWindow> window(this);
        requestFirstContentFramePaint();
        if (!window || m_closing)
            return true;
    }

    const bool liveWithoutRaster = isLiveWindow() && !m_imageSource.isValid() && !m_imageLoader;
    if (liveWithoutRaster) {
        m_completePresentationAfterFirstFrame = true;
        const QPointer<ScreenshotPinnedWindow> window(this);
        const bool initialized = initializeLivePresentation();
        if (!window || m_closing)
            return true;
        if (!initialized) {
            finishPresentation(false);
            return true;
        }
    }
    if (config.presentationPolicy == PresentationPolicy::Activate && !hideToTopActive() &&
        !m_clickThroughActive) {
        raise();
        static_cast<void>(m_surface.platform()->activate());
        activateWindow();
        if (QWindow* handle = windowHandle()) {
            handle->requestActivate();
        }
        if (m_canvas != nullptr) {
            m_canvas->setFocus(Qt::OtherFocusReason);
        } else {
            setFocus(Qt::OtherFocusReason);
        }
    }
    SNOW_SHOT_PIN_PERF_MILESTONE("window.activation_complete");
    if (liveWithoutRaster)
        return true;
    if (deferContent) {
        m_completePresentationAfterFirstFrame = true;
        requestMaterializedImage([this](bool succeeded) {
            if (!succeeded || m_closing) {
                finishPresentation(false);
                if (!m_closing)
                    close();
                return;
            }
            if (m_canvas != nullptr) {
                m_canvas->setCanvasContentVisible(!m_ocrMode);
            }
            requestFirstContentFramePaint();
        });
    } else if (paintBeforeActivation && m_firstContentFramePublished) {
        // The presentation callback still observes the completed activation.
        finishPresentation(true, m_originalImage);
    } else {
        m_completePresentationAfterFirstFrame = true;
        if (!paintBeforeActivation)
            requestFirstContentFramePaint();
    }
    return true;
}

QRect ScreenshotPinnedWindow::currentNativeGeometry() const {
    const QRect actual = observedNativeGeometry();
    if (actual.isValid())
        return actual;
    return authoritativeNativeGeometry();
}

QRect ScreenshotPinnedWindow::currentContentNativeGeometry() const {
    return snow_shot::presentation::pinnedContentRect(currentNativeGeometry());
}

QRect ScreenshotPinnedWindow::authoritativeContentNativeGeometry() const {
    return snow_shot::presentation::pinnedContentRect(authoritativeNativeGeometry());
}

QRectF ScreenshotPinnedWindow::contentViewRect() const {
    return contentViewport(currentContentNativeGeometry(),
                           pinned_platform::pinnedGeometryScale(devicePixelRatioF()));
}

bool ScreenshotPinnedWindow::containsContentPosition(const QPointF& position) const {
    // The right and bottom edges belong to the frame. At fractional DPI the same
    // edge can differ by round-off between the pointer and the viewport.
    const auto inside = [](qreal value, qreal start, qreal end) {
        return (value >= start || qFuzzyCompare(value, start)) && value < end &&
               !qFuzzyCompare(value, end);
    };
    const QRectF viewport = contentViewRect();
    return inside(position.x(), viewport.left(), viewport.right()) &&
           inside(position.y(), viewport.top(), viewport.bottom());
}

std::optional<QTransform> ScreenshotPinnedWindow::appearanceToCanvasTransform() const {
    if (!m_borderAppearance || m_borderAppearance->sourceSize.isEmpty() ||
        !m_backgroundCanvasRect.isValid())
        return std::nullopt;

    return screenshot_pinned_crop_geometry::sourceToCanvas(
        m_borderAppearance->sourceSize, m_imageTransform, m_backgroundCanvasRect);
}

std::optional<QRectF> ScreenshotPinnedWindow::imageCanvasRect() const {
    if (m_borderAppearance && m_borderAppearance->hasShadow &&
        m_borderAppearance->contentRect.isValid()) {
        if (const auto mapping = appearanceToCanvasTransform())
            return mapping->mapRect(m_borderAppearance->contentRect);
    }
    return std::nullopt;
}

QRectF ScreenshotPinnedWindow::imageViewRect(const QRectF& viewport) const {
    if (!m_canvas || m_thumbnailMode || viewport.isEmpty())
        return viewport;
    const auto image = imageCanvasRect();
    if (!image)
        return viewport;
    const QRectF bounds = m_canvas->canvasToViewTransform().mapRect(*image).translated(
        m_canvas->mapTo(this, QPoint()));
    return bounds.isValid() ? viewport.intersected(bounds) : viewport;
}

QRect ScreenshotPinnedWindow::toolbarAnchorNativeGeometry() const {
    const QRect outer = currentNativeGeometry();
    const QRect content = snow_shot::presentation::pinnedContentRect(outer);
    const qreal scale = pinned_platform::pinnedGeometryScale(devicePixelRatioF());
    const QRectF viewport = contentViewport(content, scale);
    const QRectF image = imageViewRect(viewport);
    if (image.isEmpty() || image == viewport)
        return content;
    const QRect anchor = ScreenshotPinnedGeometryMapping::roundedDeviceRect(
        QTransform::fromScale(scale, scale).mapRect(image));
    return anchor.isValid() ? anchor.translated(outer.topLeft()) : content;
}

bool ScreenshotPinnedWindow::borderResizeMarginEnabled() const {
#ifdef Q_OS_WIN
    return m_showBorder && !m_showShadow && !m_cropRect && !m_lockedMode && !m_thumbnailMode &&
           !recognitionBlocksResizing();
#else
    return false;
#endif
}

std::optional<int> ScreenshotPinnedWindow::resizeHandleAt(const QPointF& position) const {
    if (recognitionBlocksResizing() || isControlsPanelPosition(position.toPoint()))
        return std::nullopt;
    const QRect outer = currentNativeGeometry();
    const ScreenshotPinnedGeometryMapping mapping(outer, size(), devicePixelRatioF());
    const QRect content = pinned_platform::pinnedContentRect(outer);
    const QPointF nativePosition = mapping.nativePosition(position);
    const bool useBorderResizeMargin = borderResizeMarginEnabled();
    // An integer native hit can round-trip through fractional widget coordinates.
    // Test the same physical pixel that the layered backing store publishes.
    const QPointF hitPosition =
        useBorderResizeMargin ? QPointF(nativePosition.toPoint()) : nativePosition;
    const QRect resizeBounds =
        useBorderResizeMargin ? pinnedOuterResizeBounds(content, devicePixelRatioF()) : outer;
    const auto handle = resize_geometry::hitHandle(hitPosition, resizeBounds, content,
                                                   mapping.nativeHitSize(kResizeHitWidth));
    return handle ? std::optional<int>(static_cast<int>(*handle)) : std::nullopt;
}

QRect ScreenshotPinnedWindow::observedNativeGeometry() const {
    return m_surface.observedGeometry();
}

QRect ScreenshotPinnedWindow::authoritativeNativeGeometry() const {
    if (m_attentionOrigin.isValid())
        return m_attentionOrigin;
    return m_surface.geometry() ? m_surface.geometry()->authoritativeGeometry() : QRect();
}

bool ScreenshotPinnedWindow::eventFilter(QObject* watched, QEvent* event) {
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (m_presented && !m_closing && watched == windowHandle() && event != nullptr &&
        event->type() == QEvent::Expose && pinned_platform::PinnedSurface::usesPhysicalDesktop() &&
        !m_surface.platform()->usesControlledInteraction() &&
        (!m_auxiliaryWindowInteractionActive || controlsInteractiveGeometry()) &&
        !m_forwardingNativeExposeEvent) {
        // QWidgetWindow flushes its layered backing store directly on exposure, bypassing
        // UpdateRequest. Restore the physical rectangle after that dispatch, including
        // during a drag whose geometry is controlled by the application.
        const QPointer<ScreenshotPinnedWindow> alive(this);
        m_forwardingNativeExposeEvent = true;
        QCoreApplication::sendEvent(watched, event);
        if (alive) {
            static_cast<void>(reconcilePassiveNativeGeometry());
        }
        if (alive) {
            if (!m_closing && !m_auxiliaryWindowInteractionActive &&
                m_recognitionContent != nullptr) {
                m_recognitionContent->refreshOriginalImagePreview();
            }
            m_forwardingNativeExposeEvent = false;
        }
        return true;
    }
#endif
    // Controlled moves/resizes install this filter on QApplication. Let QWindow
    // translate native input before handling the resulting QWidget events: eating
    // its release would leave Qt's implicit press target on the pinned canvas,
    // redirecting later hover events even after our explicit mouse grab ends.
    if (watched == nullptr || !watched->isWidgetType() || event == nullptr || m_closing) {
        return QWidget::eventFilter(watched, event);
    }
    if (m_editController != nullptr && watched == m_editController->toolbarWindow()) {
        if (event->type() == QEvent::Show || event->type() == QEvent::Hide) {
            updateOriginalImagePreviewVisibility();
        }
        return QWidget::eventFilter(watched, event);
    }
    if (handleMouseOperation(watched, event))
        return true;
    // The host has first refusal for frame resizing. Only a press inside the viewport
    // can start a canvas gesture. Captured strokes may still cross the frame.
    if (watched == m_canvas &&
        (event->type() == QEvent::MouseButtonPress ||
         event->type() == QEvent::MouseButtonDblClick) &&
        !containsContentPosition(
            windowPositionForEvent(watched, static_cast<QMouseEvent*>(event)->position()))) {
        event->accept();
        return true;
    }
    if (handleExportDrag(watched, event))
        return true;
    if (event->type() == QEvent::Enter || event->type() == QEvent::MouseMove ||
        event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove)
        setControlsPointerInside(true);
    if (m_surface.platform()->usesControlledInteraction() && handlePinnedGesture(watched, event))
        return true;
    if (event->type() == QEvent::Wheel &&
        (handleOpacityWheel(watched, static_cast<QWheelEvent*>(event)) ||
         handleScaleWheel(watched, static_cast<QWheelEvent*>(event)))) {
        return true;
    }
    if (watched == m_clickThroughMoveButton.get()) {
        if (event->type() == QEvent::Hide || event->type() == QEvent::UngrabMouse) {
            m_clickThroughDragOrigin.reset();
        }
        if (m_clickThroughActive &&
            (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseMove ||
             event->type() == QEvent::MouseButtonRelease)) {
            auto* mouse = static_cast<QMouseEvent*>(event);
            if (m_surface.platform()->usesControlledInteraction() &&
                event->type() == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton)
                return beginControlledInteraction(mouse->globalPosition(), {});
            const QPoint physicalPosition =
                (mouse->spontaneous() ? physicalCursorPosition() : std::nullopt)
                    .value_or(nativePositionForWindowPosition(
                                  mapFromGlobal(mouse->globalPosition().toPoint()))
                                  .toPoint());
            if (event->type() == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton) {
                m_clickThroughDragOrigin = physicalPosition;
                m_clickThroughDragGeometry = authoritativeNativeGeometry();
                return true;
            }
            if (m_clickThroughDragOrigin.has_value() &&
                (event->type() == QEvent::MouseMove || mouse->button() == Qt::LeftButton)) {
                if (mouse->buttons().testFlag(Qt::LeftButton) ||
                    event->type() == QEvent::MouseButtonRelease) {
                    const QRect target = m_clickThroughDragGeometry.translated(
                        physicalPosition - *m_clickThroughDragOrigin);
                    if (applyWindowGeometry(target, GeometryMutation::Move)) {
                        static_cast<void>(updateClickThroughExitButtonGeometry());
                        schedulePersistence();
                    }
                }
                if (event->type() == QEvent::MouseButtonRelease ||
                    !mouse->buttons().testFlag(Qt::LeftButton)) {
                    m_clickThroughDragOrigin.reset();
                }
                return true;
            }
        }
    }
    const bool watchedControls =
        watched == m_controlsPanel || watched == m_editButton || watched == m_closeButton;
    if (watchedControls && event->type() == QEvent::Enter) {
        if (!m_windowDragActive) {
            clearWindowDragCursor();
        }
        return QWidget::eventFilter(watched, event);
    }
    if (watched != m_canvas) {
        return QWidget::eventFilter(watched, event);
    }
    // A drawing tool owns its own hover cursor when the canvas is interactive.
    if (event->type() == QEvent::Leave && !m_windowDragActive && !m_systemSizingActive &&
        editModeActive() && m_canvas->interactionEnabled())
        clearWindowDragCursor();
    if (!m_ocrMode || m_displayOcrPresentation == nullptr) {
        return QWidget::eventFilter(watched, event);
    }

    if (event->type() == QEvent::MouseButtonPress) {
        auto* mouseEvent = static_cast<QMouseEvent*>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
            m_displayOcrPresentation->beginTextSelection(
                canvasPositionForViewPosition(mouseEvent->position()));
            m_screenshotRenderer->updateOcrSelection();
            mouseEvent->accept();
            return true;
        }
    } else if (event->type() == QEvent::MouseMove) {
        auto* mouseEvent = static_cast<QMouseEvent*>(event);
        const QPointF canvasPosition = canvasPositionForViewPosition(mouseEvent->position());
        if (m_displayOcrPresentation->textSelectionActive()) {
            m_displayOcrPresentation->updateTextSelection(
                m_displayOcrPresentation->textPositionAt(canvasPosition, true));
            m_screenshotRenderer->updateOcrSelection();
        }
        m_canvas->setCursorForLayer(SnowCanvasCursorLayer::Host,
                                    QCursor(m_displayOcrPresentation->lineAt(canvasPosition) >= 0
                                                ? Qt::IBeamCursor
                                                : Qt::ArrowCursor));
        mouseEvent->accept();
        return true;
    } else if (event->type() == QEvent::MouseButtonRelease) {
        auto* mouseEvent = static_cast<QMouseEvent*>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
            const QPointF canvasPosition = canvasPositionForViewPosition(mouseEvent->position());
            m_displayOcrPresentation->updateTextSelection(
                m_displayOcrPresentation->textPositionAt(canvasPosition, true));
            m_displayOcrPresentation->finishTextSelection();
            m_screenshotRenderer->updateOcrSelection();
            mouseEvent->accept();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void ScreenshotPinnedWindow::contextMenuEvent(QContextMenuEvent* event) {
    if (event == nullptr) {
        return;
    }
    if (event->reason() != QContextMenuEvent::Mouse)
        showContextMenu(event->globalPos());
    event->accept();
}

void ScreenshotPinnedWindow::closeEvent(QCloseEvent* event) {
    endWindowShake(true);
    if (event->spontaneous() && !m_closing && !m_inactiveGroupClosing) {
        event->ignore();
        requestUserClose();
        return;
    }
    if (m_selectionController)
        m_selectionController->unregisterWindow(this);
    stopAttentionShake();
    m_sourcePinAvailable = false;
    if (event->spontaneous() && !m_inactiveGroupClosing &&
        m_closeIntent == snow_shot::storage::PinnedWindowCloseIntent::Preserve) {
        m_closeIntent = snow_shot::storage::PinnedWindowCloseIntent::Close;
        if (m_groupManager)
            m_groupManager->markWindowClosing(this);
    }
    // Freeze the final document before recognition and render state are torn down.
    // User-close entry points have already captured this snapshot before hiding.
    const auto snapshot = m_closeSnapshot ? *m_closeSnapshot : persistenceRecord();
    hideForClosing();
    m_pinnedRenderCache.reset();
    stopLiveSource();
    if (!isLiveWindow() && !m_closeStatePersisted &&
        m_closeIntent == snow_shot::storage::PinnedWindowCloseIntent::Close &&
        m_persistenceCloser) {
        m_closeStatePersisted = true;
        m_persistenceCloser(snapshot);
    }
    setFileDragActive(false);
    if (!isLiveWindow())
        emit closingForPersistence(snapshot, m_closeIntent);
    if (m_persistenceRemovalRequested) {
        removePersistence();
    }
    if (!m_persistenceRemovalRequested && m_presented && m_persistenceTimer != nullptr &&
        !m_closeStatePersisted) {
        m_persistenceTimer->stop();
        if (!m_storageWritesSuspended && m_persistenceEnabled &&
            (m_persistenceWriter || m_replacementPersistenceWriter) && !m_persistenceId.isEmpty() &&
            (!m_originalImage.isNull() || !m_originalClipboardContent.isEmpty())) {
            m_closeStatePersisted = true;
            if (writePersistenceRecord(snapshot) == ReplacementPersistenceResult::Failed)
                showPersistenceFailure();
        }
    }
    shutdownClickThrough();
    m_nonClientPointerInside = false;
    m_deferredInactiveGroupClose = false;
    m_firstContentFramePublished = false;
    m_firstFramePaintPending = false;
    m_firstFramePaintSucceeded = false;
    m_deferFirstFrameNativeFlush = false;
    m_completePresentationAfterFirstFrame = false;
    setAttribute(Qt::WA_TransparentForMouseEvents, false);
    invalidatePendingCopy();
    finishPresentation(false);
    cancelContentReplacement();
    m_materializationJob.cancel();
    m_materializationJob = {};
    m_materializationLoading = false;
    m_imageLoader = {};
    emit renderedImageSnapshotInvalidated();
    m_materializationCallbacks.clear();
    m_fileSaveJob.cancel();
    m_fileSaveJob = {};
    m_recognitionSaveJob.cancel();
    m_recognitionSaveJob = {};
    ++m_recognitionSaveGeneration;
    m_recognitionSavePending = false;
    if (m_quickSaveArtifact) {
        m_quickSaveArtifact->cancel();
        m_quickSaveArtifact.reset();
    }
    m_quickSavePending = false;
    finishWindowMove();
    endAuxiliaryWindowInteraction();
    clearWindowDragCursor();
    m_systemSizingActive = false;
    // Recognition callbacks still target the renderer and canvas. Finish their
    // teardown before those backing objects are destroyed below.
    if (m_recognitionSession != nullptr) {
        m_recognitionSession.reset();
    }
    if (m_recognitionContent != nullptr) {
        delete m_recognitionContent;
        m_recognitionContent = nullptr;
    }
    if (m_geometryAnimation != nullptr) {
        m_geometryAnimation->stop();
    }
    m_geometryAnimating = false;
    if (m_surface.geometry() != nullptr) {
        m_surface.geometry()->beginClosing();
    }
    delete m_editController;
    m_editController = nullptr;
    destroyCanvas();
    m_runtime.destroyAsync();
    m_closeSnapshot.reset();
    QWidget::closeEvent(event);
}

void ScreenshotPinnedWindow::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_closing) {
        return;
    }
    if (!isLiveWindow())
        invalidatePendingCopy();
    if (m_borderFrame != nullptr) {
        m_borderFrame->setGeometry(rect());
    }
    updateBorderOutline();
    updateCanvasViewport();
    updateRecognitionContentGeometry();
    updateControlsGeometry();
    if (m_clickThroughActive && !updateClickThroughExitButtonGeometry()) {
        static_cast<void>(setClickThroughMode(false));
    }
    if (m_editController != nullptr) {
        m_editController->updatePlacement();
    }
    schedulePersistence();
}

void ScreenshotPinnedWindow::hideEvent(QHideEvent* event) {
    if (m_pendingEdit == PendingEdit::Expansion || m_pendingEdit == PendingEdit::FirstFrame)
        cancelPendingEdit();
    endWindowShake(true);
    synchronizeQuickTextAnnotationToolbar();
    QWidget::hideEvent(event);
    notifyBatchClipboardTextChanged();
}

void ScreenshotPinnedWindow::moveEvent(QMoveEvent* event) {
    if (m_closing) {
        QWidget::moveEvent(event);
        return;
    }

    const QPoint logicalDelta = event != nullptr ? event->pos() - event->oldPos() : QPoint();

    QWidget::moveEvent(event);
    const bool passiveMismatch = shouldReconcileNativeGeometry() &&
                                 currentNativeGeometry() != m_surface.geometry()->targetGeometry();
    if (m_editController != nullptr && !m_passiveGeometryReconciliationActive && !passiveMismatch) {
        m_editController->updateAfterPinnedWindowMove(logicalDelta);
    }
    if (m_recognitionContent != nullptr && !m_passiveGeometryReconciliationActive &&
        !passiveMismatch) {
        m_recognitionContent->refreshOriginalImagePreview();
    }
    synchronizeQuickTextAnnotationToolbar();
    if (m_clickThroughActive && !updateClickThroughExitButtonGeometry()) {
        static_cast<void>(setClickThroughMode(false));
    }
}

void ScreenshotPinnedWindow::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    notifyBatchClipboardTextChanged();
    if (!m_closing) {
        m_pointerPresence->setActive(true);
        refreshControlsPointerPresence();
    }
    if (layout() != nullptr) {
        layout()->activate();
    }
    updateCanvasViewport();
    updateControlsGeometry();
    if (m_clickThroughActive && !updateClickThroughExitButtonGeometry()) {
        static_cast<void>(setClickThroughMode(false));
    }
    if (m_editController != nullptr) {
        m_editController->updatePlacement();
        m_editController->raiseToolbar();
    }
    updateWindowDragCursor(mapFromGlobal(QCursor::pos()));
    synchronizeQuickTextAnnotationToolbar();
}

void ScreenshotPinnedWindow::mouseReleaseEvent(QMouseEvent* event) {
    if (event != nullptr && event->button() == Qt::LeftButton && !controlsInteractiveGeometry()) {
        static_cast<void>(finishNativeGeometryInteraction());
        if (m_windowDragActive) {
            finishWindowMove(false, event->modifiers());
            event->accept();
            return;
        }
    }
    QWidget::mouseReleaseEvent(event);
}

void ScreenshotPinnedWindow::wheelEvent(QWheelEvent* event) {
    if (!handleOpacityWheel(this, event) && !handleScaleWheel(this, event)) {
        QWidget::wheelEvent(event);
    }
}

void ScreenshotPinnedWindow::paintEvent(QPaintEvent* event) {
    QPainter painter(this);
    if (event)
        painter.setClipRegion(event->region());
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), Qt::transparent);
    if (!m_liveNativePresentation)
        painter.fillRect(contentViewRect(), opaquePinnedBackground(this));
    else {
        // Native live content is behind the transparent shell; its canvas is hidden.
        painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
        paintCropSelection(painter, this);
    }
}

void ScreenshotPinnedWindow::setWindowSelected(bool selected) {
    m_windowSelected = selected;
    if (!selected)
        setSelectionResizeBlocked(false);
    updateSelectionIndicator();
    updateChildStackingOrder();
}

void ScreenshotPinnedWindow::setSelectionResizeBlocked(bool blocked) {
    if (m_selectionResizeBlocked == blocked)
        return;
    m_selectionResizeBlocked = blocked;
    if (blocked && m_mouseStroke && m_mouseStroke->resizeHandle)
        cancelMouseOperation();
    updateBorderOutline();
    updateWindowDragCursor(localCursorPosition());
}

void ScreenshotPinnedWindow::updateSelectionIndicator() {
    if (!m_selectionIndicator)
        return;
    const QRect bounds = contentViewRect().toAlignedRect().intersected(rect());
    const int insetX = bounds.x() + std::min(4, std::max(0, bounds.width() - 1));
    const int insetY = bounds.y() + std::min(4, std::max(0, bounds.height() - 1));
    m_selectionIndicator->setGeometry(insetX, insetY,
                                      std::min(24, bounds.x() + bounds.width() - insetX),
                                      std::min(24, bounds.y() + bounds.height() - insetY));
    m_selectionIndicator->setVisible(m_windowSelected && !m_closing);
}

void ScreenshotPinnedWindow::createUi() {
    setMinimumSize(1, 1);
    m_nativeScaleSettleTimer = new QTimer(this);
    m_nativeScaleSettleTimer->setSingleShot(true);
    m_nativeScaleSettleTimer->setInterval(0);
    connect(m_nativeScaleSettleTimer, &QTimer::timeout, this,
            &ScreenshotPinnedWindow::adoptSettledNativeScale);
    auto* layout = new QVBoxLayout(this);
    layout->setSizeConstraint(QLayout::SetNoConstraint);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_canvas = new ScreenshotPinnedCanvasWidget(
        m_runtime, this,
        [this]() {
            if (m_cropSelectionOrigin && !m_liveNativePresentation) {
                QPainter painter(m_canvas);
                paintCropSelection(painter, m_canvas);
            }
            acknowledgeAnimationPaint();
            handleFirstContentFramePainted();
        },
        [this]() {
            if (!m_closing) {
                updateCanvasViewport();
            }
        },
        [this](QPaintEvent* event) {
            if (!animatedImage() || !m_screenshotRenderer || !m_canvas)
                return false;
            QPainter painter(m_canvas);
            painter.setClipRegion(event->region());
            const SnowCanvasRenderContext context{m_canvas->rect(), event->region(),
                                                  m_canvas->canvasToViewTransform(),
                                                  m_canvas->devicePixelRatioF()};
            painter.save();
            m_screenshotRenderer->renderBeforeCanvas(painter, context);
            painter.restore();
            painter.save();
            m_screenshotRenderer->renderAfterCanvas(painter, context);
            painter.restore();
            return true;
        });
    snow_shot::presentation::configureCanvasCrosshairCursor(*m_canvas);
    snow_shot::presentation::bindCanvasTextEditingPreferences(*m_canvas);
    m_canvas->setAttribute(Qt::WA_NativeWindow, false);
    m_canvas->setAttribute(Qt::WA_OpaquePaintEvent, false);
    m_canvas->setMinimumSize(1, 1);
    m_screenshotRenderer = std::make_unique<ScreenshotCanvasRenderer>(*m_canvas);
    m_canvas->setCustomRenderer(m_screenshotRenderer.get());
    // Child widgets participate in the translucent top-level backing store;
    // WA_TranslucentBackground is a top-level contract on Windows and makes
    // an alien child disappear from layered-window screen captures.
    m_canvas->setAttribute(Qt::WA_TranslucentBackground, false);
    m_canvas->setAttribute(Qt::WA_NoSystemBackground, true);
    m_canvas->setAutoFillBackground(false);
    // The screenshot renderer owns the full backdrop, including transparent shadow pixels.
    // Filter/reference surfaces must use the same transparent baseline as direct painting.
    m_canvas->setClearBackgroundEnabled(false);
    m_canvas->setMouseTracking(true);
    m_canvas->setFocusPolicy(Qt::StrongFocus);
    m_canvas->installEventFilter(this);
    m_canvas->setUnhandledMouseHandler(
        [this](QMouseEvent* event) { return handleMouseOperation(m_canvas, event, true); });
    connect(m_canvas, &SnowCanvasWidget::historyStateChanged, this, [this]() {
        if (!isLiveWindow())
            invalidatePendingCopy();
        schedulePersistence();
    });
    connect(m_canvas, &SnowCanvasWidget::styleToolbarStateChanged, this,
            &ScreenshotPinnedWindow::schedulePersistence);
    const auto invalidateEditedCopy = [this] {
        if (!isLiveWindow())
            invalidatePendingCopy();
    };
    connect(m_canvas, &SnowCanvasWidget::watermarkPreviewApplied, this, invalidateEditedCopy);
    connect(m_canvas, &SnowCanvasWidget::spotlightPreviewApplied, this, invalidateEditedCopy);
    layout->addWidget(m_canvas);

    m_borderFrame = new PinnedDecorationFrame(this);
    m_borderFrame->setObjectName(QStringLiteral("screenshotPinnedBorder"));
    m_borderFrame->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_borderFrame->setGeometry(rect());
    m_borderFrame->setVisible(true);
    updateBorderOutline();

    m_scaleLabel = new CanvasStatusReadout(this);
    m_scaleLabel->setObjectName(QStringLiteral("screenshotPinnedScaleLabel"));

    m_controlsPanel = new QFrame(this);
    m_controlsPanel->hide();
    m_controlsPanel->setAttribute(Qt::WA_NativeWindow, false);
    m_controlsPanel->setObjectName(QStringLiteral("screenshotPinnedControlsPanel"));
    m_controlsPanel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto* controlsLayout = new QHBoxLayout(m_controlsPanel);
    controlsLayout->setContentsMargins(0, 0, 0, 0);
    controlsLayout->setSpacing(kControlButtonSpacing);
    m_editButton =
        createControlButton(m_controlsPanel, "Enable annotation mode", outlined_icons::Edit(),
                            OverlayControlButton::Intent::Primary);
    m_editButton->setAttribute(Qt::WA_NativeWindow, false);
    m_editButton->setObjectName(QStringLiteral("screenshotPinnedEditButton"));
    m_closeButton = createControlButton(m_controlsPanel, "Close", outlined_icons::Close(),
                                        OverlayControlButton::Intent::Destructive);
    m_closeButton->setAttribute(Qt::WA_NativeWindow, false);
    m_closeButton->setObjectName(QStringLiteral("screenshotPinnedCloseButton"));
    m_controlsPanel->installEventFilter(this);
    m_editButton->installEventFilter(this);
    m_closeButton->installEventFilter(this);
    controlsLayout->addWidget(m_editButton);
    controlsLayout->addWidget(m_closeButton);
    m_controlsPanel->adjustSize();
    updateChildStackingOrder();

    connect(m_editButton, &adqt::widgets::AdButton::clicked, this, [this]() { setEditMode(true); });
    connect(m_closeButton, &adqt::widgets::AdButton::clicked, this,
            [this]() { requestUserClose(); });
    m_selectionIndicator = new adqt::widgets::AdButton(this);
    m_selectionIndicator->setObjectName(QStringLiteral("screenshotPinnedSelectionIndicator"));
    m_selectionIndicator->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Solid);
    m_selectionIndicator->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
    m_selectionIndicator->setShape(adqt::widgets::AdButton::Shape::Circle);
    m_selectionIndicator->setIconRef(
        outlined_icons::Check().withColors(adqt::icons::IconColors::primary(QColor(Qt::white))));
    m_selectionIndicator->setIconSize(QSize(14, 14));
    m_selectionIndicator->setFocusPolicy(Qt::StrongFocus);
    setWidgetTranslationSource(m_selectionIndicator, "Deselect window");
    m_selectionIndicator->setToolTip(tr("Deselect window"));
    m_selectionIndicator->setAccessibleName(tr("Deselect window"));
    m_selectionIndicator->hide();
    connect(m_selectionIndicator, &adqt::widgets::AdButton::clicked, this, [this] {
        if (m_selectionController)
            m_selectionController->deselectWindow(this);
    });
}

bool ScreenshotPinnedWindow::menuCommandAvailable(MenuCommand command) const {
    if (m_closing || (isLiveWindow() && !liveFrameAvailable()))
        return false;
    switch (command) {
    case MenuCommand::SplitImage:
        return m_firstContentFramePublished && (isLiveWindow() || !m_transformedImage.isNull());
    case MenuCommand::ImageEditing:
    case MenuCommand::ImageCompression:
        return m_firstContentFramePublished &&
               (isLiveWindow() || !m_transformedImage.isNull() || m_imageSource.isValid());
    case MenuCommand::ApplyCrop:
    case MenuCommand::CancelCrop:
        return cropActionsAllowed();
    case MenuCommand::ShowAllWindows:
    case MenuCommand::HideOtherWindows:
    case MenuCommand::CloseOtherWindows:
    case MenuCommand::CloseAllWindows:
        return !isLiveWindow();
    }
    return false;
}

bool ScreenshotPinnedWindow::executeMenuCommand(MenuCommand command) {
    if (!menuCommandAvailable(command))
        return false;
    switch (command) {
    case MenuCommand::SplitImage:
        if (isLiveWindow()) {
            splitLiveImage();
            return true;
        }
        [[fallthrough]];
    case MenuCommand::ImageCompression:
        requestRenderedImageSnapshot(
            [receiver = QPointer(this), command](ScreenshotPinnedImageSnapshot snapshot) {
                if (!receiver || receiver->m_closing)
                    return;
                if (command == MenuCommand::SplitImage)
                    emit receiver->splitRequested(snapshot);
                else
                    emit receiver->imageCompressionRequested(snapshot);
            },
            ScreenshotPinnedRenderMode::SourceResolution);
        return true;
    case MenuCommand::ImageEditing:
        if (isLiveWindow())
            editLiveImage();
        else
            emit imageEditingRequested(m_persistenceId);
        return true;
    case MenuCommand::ApplyCrop:
        applyCrop();
        return true;
    case MenuCommand::CancelCrop:
        cancelCrop();
        return true;
    case MenuCommand::ShowAllWindows:
        showAllPinnedWindows();
        return true;
    case MenuCommand::HideOtherWindows:
        hideOtherPinnedWindows();
        return true;
    case MenuCommand::CloseOtherWindows:
        requestCloseCommand(CloseCommand::CloseOthers);
        return true;
    case MenuCommand::CloseAllWindows:
        requestCloseCommand(CloseCommand::CloseAll);
        return true;
    }
    return false;
}

bool ScreenshotPinnedWindow::imageCommandAvailable(const QString& id) const {
    return !m_closing && liveCommandAllowed(id) &&
           (!id.endsWith(QStringLiteral("_scale")) || !m_ocrMode ||
            (m_recognitionSession && m_recognitionSession->originalImageTranslationActive()));
}

bool ScreenshotPinnedWindow::executeImageCommand(const QString& id) {
    if (!imageCommandAvailable(id))
        return false;
    if (id == QStringLiteral("increase_opacity") || id == QStringLiteral("decrease_opacity")) {
        setOpacityPercent(
            qBound(kMinimumOpacityPercent,
                   m_opacityPercent + (id == QStringLiteral("increase_opacity") ? 10 : -10),
                   kMaximumOpacityPercent));
    } else if (id == QStringLiteral("increase_scale") || id == QStringLiteral("decrease_scale")) {
        return applyScale(
            qBound(kMinimumScalePercent,
                   qRound(m_scalePercent) + (id == QStringLiteral("increase_scale") ? 10 : -10),
                   kMaximumScalePercent));
    } else if (id == QStringLiteral("reset_transform")) {
        return resetImageTransform();
    } else {
        QTransform operation;
        int quarterTurns = 0;
        if (id == QStringLiteral("rotate_clockwise") ||
            id == QStringLiteral("rotate_counterclockwise")) {
            quarterTurns = id == QStringLiteral("rotate_clockwise") ? 1 : -1;
            operation.rotate(90.0 * quarterTurns);
        } else if (id == QStringLiteral("flip_horizontal")) {
            operation.scale(-1.0, 1.0);
        } else if (id == QStringLiteral("flip_vertical")) {
            operation.scale(1.0, -1.0);
        } else {
            return false;
        }
        return applyImageOperation(operation, quarterTurns);
    }
    return true;
}

bool ScreenshotPinnedWindow::animatedImage() const {
    return m_animationSource && m_animationSource->isAnimated();
}

void ScreenshotPinnedWindow::configureAnimationPlayback(int speedPercent, bool playing) {
    m_animationPlayback.reset();
    m_pendingAnimationOriginal = {};
    m_pendingAnimationTransformed = {};
    m_pendingAnimationToken = 0;
    m_animationSpeedPercent = std::clamp(speedPercent, 10, 400);
    m_animationPlaying = playing;
    if (!animatedImage())
        return;
    ScreenshotAnimationPlayback::Hooks hooks;
    hooks.frameReady = [this](QImage original, QImage transformed, int, quint64 token) {
        if (m_closing || !animatedImage() || !m_screenshotRenderer || original.isNull() ||
            transformed.isNull())
            return;
        m_pendingAnimationOriginal = std::move(original);
        m_pendingAnimationTransformed = std::move(transformed);
        m_pendingAnimationToken = token;
        m_screenshotRenderer->setPinnedAnimationFrame(m_pendingAnimationTransformed,
                                                      m_backgroundCanvasRect);
    };
    hooks.stateChanged = [this] {
        if (!m_animationPlayback || m_closing)
            return;
        const bool playing = m_animationPlayback->requestedPlaying();
        const int speed = m_animationPlayback->speedPercent();
        const bool changed = playing != m_animationPlaying || speed != m_animationSpeedPercent;
        m_animationPlaying = playing;
        m_animationSpeedPercent = speed;
        refreshContextMenu();
        if (changed)
            schedulePersistence();
    };
    hooks.frameDiscarded = [this](quint64 token) {
        if (token != m_pendingAnimationToken)
            return;
        m_pendingAnimationToken = 0;
        m_pendingAnimationOriginal = {};
        m_pendingAnimationTransformed = {};
        if (!m_closing && m_screenshotRenderer) {
            restorePaintedAnimationTransform();
            if (m_closing)
                return;
            m_screenshotRenderer->setPinnedAnimationFrame(m_transformedImage,
                                                          m_backgroundCanvasRect);
        }
    };
    hooks.error = [this](const QString&) {
        if (!m_closing)
            showPinnedRecognitionMessage(this, tr("The animation could not be played"), true);
    };
    m_animationPlayback = std::make_unique<ScreenshotAnimationPlayback>(std::move(hooks), this);
    m_animationPlayback->setSuspended(true);
    m_animationPlayback->setTransform(m_imageTransform);
    m_animationPlayback->setSource(m_animationSource, playing, m_animationSpeedPercent,
                                   m_transformedImage);
    updateAnimationSuspension();
}

void ScreenshotPinnedWindow::updateAnimationSuspension() {
    if (!m_animationPlayback)
        return;
    if (m_animationScreen != screen()) {
        disconnect(m_animationRefreshRateConnection);
        m_animationScreen = screen();
        if (m_animationScreen)
            m_animationRefreshRateConnection =
                connect(m_animationScreen, &QScreen::refreshRateChanged, this, [this](qreal rate) {
                    if (m_animationPlayback)
                        m_animationPlayback->setRefreshRate(rate);
                });
    }
    const bool hiddenAtTop =
        m_hideToTop && m_hideToTop->state() == ScreenshotPinnedHideToTopController::State::Hidden;
    m_animationPlayback->setSuspended(
        m_closing || m_cropJob.isValid() || !m_firstContentFramePublished || !isVisible() ||
        m_surface.platform()->isMinimized() || m_thumbnailMode || hiddenAtTop);
    m_animationPlayback->setRefreshRate(screen() ? screen()->refreshRate() : 60.0);
}

void ScreenshotPinnedWindow::acknowledgeAnimationPaint() {
    if (!m_animationPlayback || !m_pendingAnimationToken || m_closing)
        return;
    m_originalImage = std::move(m_pendingAnimationOriginal);
    m_transformedImage = std::move(m_pendingAnimationTransformed);
    m_animationTransformSnapshot.reset();
    m_imageSource = ScreenshotImageSource::fromImage(m_transformedImage, m_backgroundCanvasRect);
    const quint64 token = std::exchange(m_pendingAnimationToken, 0);
    m_animationPlayback->framePainted(token);
}

void ScreenshotPinnedWindow::restorePaintedAnimationTransform() {
    if (!m_animationTransformSnapshot || m_closing)
        return;
    const auto snapshot = *m_animationTransformSnapshot;
    // Reverting an unpainted transaction restores the accepted content. A lock
    // applied meanwhile must not prevent that internal geometry rollback.
    QScopedValueRollback<int> orientation(m_quarterTurns, snapshot.quarterTurns);
    QScopedValueRollback<bool> preserveScale(m_preserveScaleForSettledGeometry, true);
    QRect target = imageTransformGeometry(snapshot.quarterTurns);
    if (m_thumbnailMode) {
        target.moveCenter(m_preThumbnailNativeGeometry.center());
        m_preThumbnailNativeGeometry = target;
        if (screen())
            m_preThumbnailPlacement = pinned_platform::pinnedPlacement(target, *screen());
    } else {
        if (m_geometryAnimating) {
            m_geometryAnimation->stop();
            m_geometryAnimating = false;
            target.moveCenter(m_preThumbnailNativeGeometry.center());
        }
        if (!applyWindowGeometry(target, GeometryMutation::ImageTransformRollback)) {
            // The platform may have restored the preceding native target instead.
            // Keep its mapping and raster until close; never paint the old raster
            // into geometry whose rollback could not be verified.
            hideForClosing();
            QTimer::singleShot(0, this, &QWidget::close);
            return;
        }
    }
    orientation.commit();
    preserveScale.commit();
    m_animationTransformSnapshot.reset();
    m_imageTransform = snapshot.transform;
    m_backgroundCanvasRect = snapshot.backgroundRect;
    m_screenshotRenderer->setPinnedResultSurface(m_backgroundCanvasRect);
    updateCanvasViewport();
    updateControlsGeometry();
    schedulePersistence();
}

void ScreenshotPinnedWindow::executeAnimationCommand(const QString& id) {
    if (!m_animationPlayback || m_closing)
        return;
    if (id == QStringLiteral("toggle_playback")) {
        if (m_thumbnailMode) {
            if (setThumbnailMode(false, Transition::Immediate))
                m_animationPlayback->play();
        } else {
            m_animationPlayback->toggle();
        }
    } else if (id == QStringLiteral("next_frame")) {
        m_animationPlayback->nextFrame();
    } else if (id == QStringLiteral("previous_frame")) {
        m_animationPlayback->previousFrame();
    } else if (id == QStringLiteral("decrease_playback_speed")) {
        m_animationPlayback->decreaseSpeed();
    } else if (id == QStringLiteral("increase_playback_speed")) {
        m_animationPlayback->increaseSpeed();
    } else if (id == QStringLiteral("reset_playback_speed")) {
        m_animationPlayback->resetSpeed();
    }
    refreshContextMenu();
}

void ScreenshotPinnedWindow::resetContextMenuActions() {
    // A retiring popup may still own its actions until deferred deletion. References below
    // belong exclusively to the current popup, including lazily constructed submenus.
    m_groupMenu = nullptr;
    m_groupMenuAction = nullptr;
    m_batchActionsMenu = nullptr;
    m_ocrAction = nullptr;
    m_textTypeAction = nullptr;
    m_textTypeActions = nullptr;
    m_applyCropAction = nullptr;
    m_cancelCropAction = nullptr;
    m_drawingAction = nullptr;
    m_animationToggleAction = nullptr;
    m_animationSpeedAction = nullptr;
    m_animationDecreaseAction = nullptr;
    m_animationIncreaseAction = nullptr;
    m_thumbnailAction = nullptr;
    m_hideToTopAction = nullptr;
    m_clickThroughAction = nullptr;
    m_lockAction = nullptr;
    m_alwaysOnTopAction = nullptr;
    m_showBorderAction = nullptr;
    m_showShadowAction = nullptr;
    m_transparentLayerActions = nullptr;
    m_showMainInterfaceAction = nullptr;
    m_closeAction = nullptr;
    m_loadContentAction = nullptr;
    m_splitImageAction = nullptr;
    m_imageEditingAction = nullptr;
    m_imageCompressionAction = nullptr;
    m_opacityActions = nullptr;
    m_scaleActions = nullptr;
    m_scaleMenuAction = nullptr;
    m_opacityReadoutAction = nullptr;
    m_scaleReadoutAction = nullptr;
}

void ScreenshotPinnedWindow::createContextMenu() {
    resetContextMenuActions();
    m_contextMenu = new adqt::widgets::AdContextMenu(this);
    m_contextMenu->setDeleteOnHide();
    m_contextMenu->setObjectName(QStringLiteral("screenshotPinnedContextMenu"));
    m_contextMenu->setFixedWidth(300);

    QAction* copyAction = m_contextMenu->addItem(tr("Copy to clipboard"), outlined_icons::Copy());
    setActionTranslationSource(copyAction, "Copy to clipboard");
    copyAction->setObjectName(QStringLiteral("screenshotPinnedCopyAction"));
    copyAction->setProperty("liveCommand", QStringLiteral("copy_to_clipboard"));
    connect(copyAction, &QAction::triggered, this, &ScreenshotPinnedWindow::copyCurrentViewport);

    if (!isLiveWindow()) {
        QAction* copyOriginalAction =
            m_contextMenu->addItem(tr("Copy original content"), outlined_icons::FileImage());
        setActionTranslationSource(copyOriginalAction, "Copy original content");
        copyOriginalAction->setObjectName(QStringLiteral("screenshotPinnedCopyOriginalAction"));
        connect(copyOriginalAction, &QAction::triggered, this,
                &ScreenshotPinnedWindow::copyOriginalContent);
    }

    QAction* saveAction = m_contextMenu->addItem(tr("Save as file"), custom_outlined_icons::Save());
    setActionTranslationSource(saveAction, "Save as file");
    saveAction->setObjectName(QStringLiteral("screenshotPinnedSaveAsFileAction"));
    saveAction->setProperty("liveCommand", QStringLiteral("save_as_file"));
    connect(saveAction, &QAction::triggered, this, &ScreenshotPinnedWindow::saveAsFile);

    if (isLiveWindow()) {
        auto* convert = m_contextMenu->addItem(tr("Convert to image"), outlined_icons::FileImage());
        setActionTranslationSource(convert, "Convert to image");
        convert->setObjectName(QStringLiteral("screenshotPinnedConvertToImageAction"));
        convert->setProperty("liveCommand", QStringLiteral("convert_to_image"));
        connect(convert, &QAction::triggered, this, &ScreenshotPinnedWindow::convertLiveToImage);
    }

#ifdef Q_OS_MACOS
    if (!isLiveWindow()) {
        // Animated pins have no editing toolbar; retain sharing in their menu.
        QAction* airDropAction =
            m_contextMenu->addItem(tr("AirDrop"), custom_outlined_icons::AirDrop());
        setActionTranslationSource(airDropAction, "AirDrop");
        airDropAction->setObjectName(QStringLiteral("screenshotPinnedAirDropAction"));
        connect(airDropAction, &QAction::triggered, this, &ScreenshotPinnedWindow::airDropContent);
    }
#endif

    if (!isLiveWindow() && !animatedImage()) {
        m_ocrAction = m_contextMenu->addItem(tr("Recognizing text"),
                                             custom_outlined_icons::TextRecognition());
        setActionTranslationSource(m_ocrAction, "Recognizing text");
        m_ocrAction->setObjectName(QStringLiteral("screenshotPinnedOcrAction"));
        m_ocrAction->setCheckable(true);
        m_ocrAction->setEnabled(false);
        connect(m_ocrAction, &QAction::toggled, this, [this](bool enabled) {
            if (enabled) {
                activateSelectedTextResults();
            } else {
                deactivateRecognition();
            }
        });
        m_textTypeAction = m_contextMenu->addLazySubMenu(
            tr("Text type: %1").arg(tr("Recognition results")),
            [this](auto* menu) {
                menu->setObjectName(QStringLiteral("screenshotPinnedTextTypeMenu"));
                m_textTypeActions = new QActionGroup(menu);
                m_textTypeActions->setExclusive(true);
                const auto addType = [&](const char* source, const QString& name,
                                         snow_shot::storage::PinnedTextType type) {
                    auto* action = menu->addItem(translatePinnedText(source));
                    setActionTranslationSource(action, source);
                    action->setObjectName(name);
                    action->setCheckable(true);
                    action->setData(static_cast<int>(type));
                    m_textTypeActions->addAction(action);
                    connect(action, &QAction::triggered, this, [this, type] { setTextType(type); });
                };
                addType(QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Recognition results"),
                        QStringLiteral("screenshotPinnedRecognitionResultsAction"),
                        snow_shot::storage::PinnedTextType::RecognitionResults);
                addType(QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Translation results"),
                        QStringLiteral("screenshotPinnedTranslationResultsAction"),
                        snow_shot::storage::PinnedTextType::TranslationResults);
                refreshContextMenu();
            },
            custom_outlined_icons::TextType());
        m_textTypeAction->setObjectName(QStringLiteral("screenshotPinnedTextTypeAction"));
    }

    m_contextMenu->addSeparator();

    if (!isLiveWindow() && !animatedImage()) {
        m_drawingAction = m_contextMenu->addItem(tr("Annotation mode"), outlined_icons::Edit());
        setActionTranslationSource(m_drawingAction, "Annotation mode");
        m_drawingAction->setObjectName(QStringLiteral("screenshotPinnedDrawingAction"));
        m_drawingAction->setCheckable(true);
        connect(m_drawingAction, &QAction::toggled, this,
                [this](bool enabled) { setEditMode(enabled); });
    } else if (animatedImage()) {
        m_animationToggleAction = m_contextMenu->addItem(tr("Pause"));
        m_animationToggleAction->setObjectName(
            QStringLiteral("screenshotPinnedTogglePlaybackAction"));
        connect(m_animationToggleAction, &QAction::triggered, this,
                [this] { executeAnimationCommand(QStringLiteral("toggle_playback")); });
        auto* next = m_contextMenu->addItem(tr("Next frame"));
        setActionTranslationSource(next, "Next frame");
        next->setObjectName(QStringLiteral("screenshotPinnedNextFrameAction"));
        connect(next, &QAction::triggered, this,
                [this] { executeAnimationCommand(QStringLiteral("next_frame")); });
        auto* previous = m_contextMenu->addItem(tr("Previous frame"));
        setActionTranslationSource(previous, "Previous frame");
        previous->setObjectName(QStringLiteral("screenshotPinnedPreviousFrameAction"));
        connect(previous, &QAction::triggered, this,
                [this] { executeAnimationCommand(QStringLiteral("previous_frame")); });
        m_animationSpeedAction = m_contextMenu->addLazySubMenu(
            tr("Playback speed: %1%").arg(m_animationSpeedPercent), [this](auto* speedMenu) {
                m_animationDecreaseAction = speedMenu->addItem(tr("Decrease speed"));
                setActionTranslationSource(m_animationDecreaseAction, "Decrease speed");
                m_animationDecreaseAction->setObjectName(
                    QStringLiteral("screenshotPinnedDecreasePlaybackSpeedAction"));
                connect(m_animationDecreaseAction, &QAction::triggered, this, [this] {
                    executeAnimationCommand(QStringLiteral("decrease_playback_speed"));
                });
                m_animationIncreaseAction = speedMenu->addItem(tr("Increase speed"));
                setActionTranslationSource(m_animationIncreaseAction, "Increase speed");
                m_animationIncreaseAction->setObjectName(
                    QStringLiteral("screenshotPinnedIncreasePlaybackSpeedAction"));
                connect(m_animationIncreaseAction, &QAction::triggered, this, [this] {
                    executeAnimationCommand(QStringLiteral("increase_playback_speed"));
                });
                auto* reset = speedMenu->addItem(tr("Reset speed"));
                setActionTranslationSource(reset, "Reset speed");
                reset->setObjectName(QStringLiteral("screenshotPinnedResetPlaybackSpeedAction"));
                connect(reset, &QAction::triggered, this, [this] {
                    executeAnimationCommand(QStringLiteral("reset_playback_speed"));
                });
                refreshMenuShortcutDisplays();
                refreshContextMenu();
            });
        m_animationSpeedAction->setObjectName(
            QStringLiteral("screenshotPinnedPlaybackSpeedAction"));
    }

    auto* processAction = m_contextMenu->addLazySubMenu(
        tr("Process image"),
        [this](auto* processMenu) {
            processMenu->setObjectName(QStringLiteral("screenshotPinnedProcessImageMenu"));
            auto* opacityAction = processMenu->addLazySubMenu(
                tr("Opacity"),
                [this](auto* opacityMenu) {
                    opacityMenu->setObjectName(QStringLiteral("screenshotPinnedOpacityMenu"));
                    QAction* increaseOpacity = opacityMenu->addItem(tr("Increase 10%"));
                    setActionTranslationSource(increaseOpacity, "Increase 10%");
                    increaseOpacity->setObjectName(
                        QStringLiteral("screenshotPinnedIncreaseOpacityAction"));
                    connect(increaseOpacity, &QAction::triggered, this,
                            [this]() { executeImageCommand(QStringLiteral("increase_opacity")); });
                    QAction* decreaseOpacity = opacityMenu->addItem(tr("Decrease 10%"));
                    setActionTranslationSource(decreaseOpacity, "Decrease 10%");
                    decreaseOpacity->setObjectName(
                        QStringLiteral("screenshotPinnedDecreaseOpacityAction"));
                    connect(decreaseOpacity, &QAction::triggered, this,
                            [this]() { executeImageCommand(QStringLiteral("decrease_opacity")); });
                    opacityMenu->addSeparator();
                    m_opacityActions = new QActionGroup(opacityMenu);
                    m_opacityActions->setExclusive(true);
                    for (int percent : {25, 50, 75, 100}) {
                        QAction* action = opacityMenu->addItem(tr("%1%").arg(percent));
                        action->setCheckable(true);
                        action->setData(percent);
                        m_opacityActions->addAction(action);
                    }
                    connect(m_opacityActions, &QActionGroup::triggered, this,
                            [this](QAction* action) {
                                if (action != nullptr) {
                                    setOpacityPercent(action->data().toInt());
                                }
                            });
                    opacityMenu->addSeparator();
                    m_opacityReadoutAction =
                        opacityMenu->addItem(tr("Current: %1%").arg(m_opacityPercent));
                    m_opacityReadoutAction->setObjectName(
                        QStringLiteral("screenshotPinnedOpacityReadoutAction"));
                    m_opacityReadoutAction->setEnabled(false);

                    refreshMenuShortcutDisplays();
                    refreshContextMenu();
                },
                outlined_icons::BgColors());
            setActionTranslationSource(opacityAction, "Opacity");

            m_scaleMenuAction = processMenu->addLazySubMenu(
                tr("Scale"),
                [this](auto* scaleMenu) {
                    scaleMenu->setObjectName(QStringLiteral("screenshotPinnedScaleMenu"));
                    QAction* increaseScale = scaleMenu->addItem(tr("Increase 10%"));
                    setActionTranslationSource(increaseScale, "Increase 10%");
                    increaseScale->setObjectName(
                        QStringLiteral("screenshotPinnedIncreaseScaleAction"));
                    connect(increaseScale, &QAction::triggered, this,
                            [this]() { executeImageCommand(QStringLiteral("increase_scale")); });
                    QAction* decreaseScale = scaleMenu->addItem(tr("Decrease 10%"));
                    setActionTranslationSource(decreaseScale, "Decrease 10%");
                    decreaseScale->setObjectName(
                        QStringLiteral("screenshotPinnedDecreaseScaleAction"));
                    connect(decreaseScale, &QAction::triggered, this,
                            [this]() { executeImageCommand(QStringLiteral("decrease_scale")); });
                    scaleMenu->addSeparator();
                    m_scaleActions = new QActionGroup(scaleMenu);
                    m_scaleActions->setExclusive(true);
                    for (int percent : {25, 50, 75, 100}) {
                        QAction* action = scaleMenu->addItem(tr("%1%").arg(percent));
                        action->setCheckable(true);
                        action->setData(percent);
                        m_scaleActions->addAction(action);
                    }
                    connect(m_scaleActions, &QActionGroup::triggered, this,
                            [this](QAction* action) {
                                if (action != nullptr) {
                                    applyScale(action->data().toInt());
                                }
                            });
                    scaleMenu->addSeparator();
                    m_scaleReadoutAction =
                        scaleMenu->addItem(tr("Current: %1%").arg(qRound(m_scalePercent)));
                    m_scaleReadoutAction->setObjectName(
                        QStringLiteral("screenshotPinnedScaleReadoutAction"));
                    m_scaleReadoutAction->setEnabled(false);

                    refreshMenuShortcutDisplays();
                    refreshContextMenu();
                },
                outlined_icons::Percentage());
            setActionTranslationSource(m_scaleMenuAction, "Scale");
            refreshContextMenu();

            processMenu->addSeparator();
            QAction* rotateClockwise =
                processMenu->addItem(tr("Rotate clockwise"), outlined_icons::RotateRight());
            setActionTranslationSource(rotateClockwise, "Rotate clockwise");
            rotateClockwise->setObjectName(QStringLiteral("screenshotPinnedRotateClockwiseAction"));
            connect(rotateClockwise, &QAction::triggered, this,
                    [this]() { executeImageCommand(QStringLiteral("rotate_clockwise")); });
            QAction* rotateCounterClockwise =
                processMenu->addItem(tr("Rotate counterclockwise"), outlined_icons::RotateLeft());
            setActionTranslationSource(rotateCounterClockwise, "Rotate counterclockwise");
            rotateCounterClockwise->setObjectName(
                QStringLiteral("screenshotPinnedRotateCounterClockwiseAction"));
            connect(rotateCounterClockwise, &QAction::triggered, this,
                    [this]() { executeImageCommand(QStringLiteral("rotate_counterclockwise")); });
            QAction* flipHorizontal = processMenu->addItem(tr("Flip horizontally"),
                                                           custom_outlined_icons::FlipHorizontal());
            setActionTranslationSource(flipHorizontal, "Flip horizontally");
            flipHorizontal->setObjectName(QStringLiteral("screenshotPinnedFlipHorizontalAction"));
            connect(flipHorizontal, &QAction::triggered, this,
                    [this]() { executeImageCommand(QStringLiteral("flip_horizontal")); });
            QAction* flipVertical =
                processMenu->addItem(tr("Flip vertically"), custom_outlined_icons::FlipVertical());
            setActionTranslationSource(flipVertical, "Flip vertically");
            flipVertical->setObjectName(QStringLiteral("screenshotPinnedFlipVerticalAction"));
            connect(flipVertical, &QAction::triggered, this,
                    [this]() { executeImageCommand(QStringLiteral("flip_vertical")); });
            QAction* resetTransform =
                processMenu->addItem(tr("Reset transform"), outlined_icons::Reload());
            setActionTranslationSource(resetTransform, "Reset transform");
            resetTransform->setObjectName(QStringLiteral("screenshotPinnedResetTransformAction"));
            connect(resetTransform, &QAction::triggered, this,
                    [this] { executeImageCommand(QStringLiteral("reset_transform")); });
            processMenu->addSeparator();
            m_splitImageAction = processMenu->addItem(
                QCoreApplication::translate(
                    "ImageSplitWindow", QT_TRANSLATE_NOOP("ImageSplitWindow", "Image splitting")),
                custom_outlined_icons::ImageSplitting());
            m_splitImageAction->setObjectName(QStringLiteral("screenshotPinnedSplitImageAction"));
            m_splitImageAction->setProperty("liveCommand", QStringLiteral("split_image"));
            connect(m_splitImageAction, &QAction::triggered, this,
                    [this] { executeMenuCommand(MenuCommand::SplitImage); });
            m_imageEditingAction =
                processMenu->addItem(tr("Image editing"), custom_outlined_icons::ImageEditing());
            setActionTranslationSource(m_imageEditingAction, "Image editing");
            m_imageEditingAction->setObjectName(
                QStringLiteral("screenshotPinnedImageEditingAction"));
            m_imageEditingAction->setProperty("liveCommand", QStringLiteral("image_editing"));
            connect(m_imageEditingAction, &QAction::triggered, this,
                    [this] { executeMenuCommand(MenuCommand::ImageEditing); });
            m_imageCompressionAction = processMenu->addItem(
                tr("Image compression"), custom_outlined_icons::ImageCompression());
            setActionTranslationSource(m_imageCompressionAction, "Image compression");
            m_imageCompressionAction->setObjectName(
                QStringLiteral("screenshotPinnedImageCompressionAction"));
            m_imageCompressionAction->setProperty("liveCommand",
                                                  QStringLiteral("image_compression"));
            connect(m_imageCompressionAction, &QAction::triggered, this,
                    [this] { executeMenuCommand(MenuCommand::ImageCompression); });
            refreshContextMenu();
            refreshMenuShortcutDisplays();
        },
        outlined_icons::Picture());
    setActionTranslationSource(processAction, "Process image");
    m_applyCropAction =
        m_contextMenu->addItem(tr("Apply crop"), custom_outlined_icons::ApplyCrop());
    setActionTranslationSource(m_applyCropAction, "Apply crop");
    m_applyCropAction->setObjectName(QStringLiteral("screenshotPinnedApplyCropAction"));
    m_applyCropAction->setProperty("liveCommand", QStringLiteral("apply_crop"));
    connect(m_applyCropAction, &QAction::triggered, this, &ScreenshotPinnedWindow::applyCrop);
    m_cancelCropAction =
        m_contextMenu->addItem(tr("Cancel crop"), custom_outlined_icons::CancelCrop());
    setActionTranslationSource(m_cancelCropAction, "Cancel crop");
    m_cancelCropAction->setObjectName(QStringLiteral("screenshotPinnedCancelCropAction"));
    m_cancelCropAction->setProperty("liveCommand", QStringLiteral("cancel_crop"));
    connect(m_cancelCropAction, &QAction::triggered, this, &ScreenshotPinnedWindow::cancelCrop);
    processAction->setObjectName(QStringLiteral("screenshotPinnedProcessImageMenu"));

    m_contextMenu->addSeparator();

    if (!isLiveWindow()) {
        m_groupMenuAction = m_contextMenu->addLazySubMenu(
            QString(),
            [this](auto* menu) {
                m_groupMenu = menu;
                menu->setObjectName(QStringLiteral("screenshotPinnedGroupMenu"));
                menu->setMinimumWidth(300);
                rebuildGroupMenu();
            },
            custom_outlined_icons::Group());
        m_groupMenuAction->setObjectName(QStringLiteral("screenshotPinnedGroupAction"));

        m_thumbnailAction =
            m_contextMenu->addItem(tr("Thumbnail mode"), outlined_icons::Compress());
        setActionTranslationSource(m_thumbnailAction, "Thumbnail mode");
        m_thumbnailAction->setObjectName(QStringLiteral("screenshotPinnedThumbnailAction"));
        m_thumbnailAction->setCheckable(true);
        connect(m_thumbnailAction, &QAction::toggled, this, [this](bool enabled) {
            if (!setThumbnailMode(enabled))
                updateThumbnailPresentation();
        });

        m_hideToTopAction = m_contextMenu->addItem(tr("Hide at top"), outlined_icons::ArrowUp());
        setActionTranslationSource(m_hideToTopAction, "Hide at top");
        m_hideToTopAction->setObjectName(QStringLiteral("screenshotPinnedHideToTopAction"));
        m_hideToTopAction->setCheckable(true);
        connect(m_hideToTopAction, &QAction::triggered, this, [this](bool enabled) {
            setHideToTop(enabled);
            refreshContextMenu();
        });
    }

    m_clickThroughAction =
        m_contextMenu->addItem(tr("Click-through"), custom_outlined_icons::Mouse());
    setActionTranslationSource(m_clickThroughAction, "Click-through");
    m_clickThroughAction->setObjectName(QStringLiteral("screenshotPinnedClickThroughAction"));
    m_clickThroughAction->setCheckable(true);
    connect(m_clickThroughAction, &QAction::triggered, this,
            &ScreenshotPinnedWindow::toggleClickThrough);

    m_lockAction = m_contextMenu->addItem(tr("Lock mode"), outlined_icons::Lock());
    setActionTranslationSource(m_lockAction, "Lock mode");
    m_lockAction->setObjectName(QStringLiteral("screenshotPinnedLockAction"));
    m_lockAction->setCheckable(true);
    connect(m_lockAction, &QAction::triggered, this, &ScreenshotPinnedWindow::toggleLockMode);

    auto* managementAction = m_contextMenu->addLazySubMenu(
        tr("Window management"),
        [this](auto* windowManagementMenu) {
            windowManagementMenu->setObjectName(
                QStringLiteral("screenshotPinnedWindowManagementMenu"));
            m_alwaysOnTopAction =
                windowManagementMenu->addItem(tr("Always on top"), outlined_icons::ToTop());
            setActionTranslationSource(m_alwaysOnTopAction, "Always on top");
            m_alwaysOnTopAction->setObjectName(QStringLiteral("screenshotPinnedAlwaysOnTopAction"));
            m_alwaysOnTopAction->setCheckable(true);
            connect(m_alwaysOnTopAction, &QAction::triggered, this,
                    &ScreenshotPinnedWindow::toggleAlwaysOnTop);
            m_showBorderAction = windowManagementMenu->addItem(
                tr("Show border"), custom_outlined_icons::PinnedWindowBorder());
            setActionTranslationSource(m_showBorderAction, "Show border");
            m_showBorderAction->setObjectName(QStringLiteral("screenshotPinnedShowBorderAction"));
            m_showBorderAction->setCheckable(true);
            connect(m_showBorderAction, &QAction::triggered, this,
                    &ScreenshotPinnedWindow::toggleShowBorder);
            m_showShadowAction = windowManagementMenu->addItem(
                tr("Show shadow"), custom_outlined_icons::PinnedWindowShadow());
            setActionTranslationSource(m_showShadowAction, "Show shadow");
            m_showShadowAction->setObjectName(QStringLiteral("screenshotPinnedShowShadowAction"));
            m_showShadowAction->setCheckable(true);
            connect(m_showShadowAction, &QAction::triggered, this,
                    &ScreenshotPinnedWindow::toggleShowShadow);
            auto* transparentLayer = windowManagementMenu->addLazySubMenu(
                tr("Transparent layer"),
                [this](auto* menu) {
                    menu->setObjectName(QStringLiteral("screenshotPinnedTransparentLayerMenu"));
                    m_transparentLayerActions = new QActionGroup(menu);
                    const auto addMode = [&](const char* source, PinnedTransparentLayerMode mode) {
                        auto* action = menu->addItem(translatePinnedText(source));
                        setActionTranslationSource(action, source);
                        action->setCheckable(true);
                        action->setData(static_cast<int>(mode));
                        m_transparentLayerActions->addAction(action);
                        connect(action, &QAction::triggered, this,
                                [this, mode] { setTransparentLayerMode(mode); });
                    };
                    addMode(QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Click-through"),
                            PinnedTransparentLayerMode::ClickThrough);
                    addMode(QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Keep transparent"),
                            PinnedTransparentLayerMode::KeepTransparent);
                    addMode(QT_TRANSLATE_NOOP("ScreenshotPinnedWindow", "Checkerboard"),
                            PinnedTransparentLayerMode::Checkerboard);
                    refreshContextMenu();
                },
                custom_outlined_icons::TransparentLayer());
            setActionTranslationSource(transparentLayer, "Transparent layer");
            if (!isLiveWindow()) {
                windowManagementMenu->addSeparator();
                auto* batch = windowManagementMenu->addLazySubMenu(
                    tr("Batch actions"), [this](auto* menu) { createBatchActionsMenu(menu); },
                    outlined_icons::Appstore());
                setActionTranslationSource(batch, "Batch actions");
                batch->setObjectName(QStringLiteral("screenshotPinnedBatchActionsAction"));
                m_loadContentAction = windowManagementMenu->addLazySubMenu(
                    tr("Load new content"),
                    [this](auto* loadMenu) {
                        loadMenu->setObjectName(QStringLiteral("screenshotPinnedLoadContentMenu"));
                        QAction* loadFile =
                            loadMenu->addItem(tr("Image file"), outlined_icons::FileImage());
                        setActionTranslationSource(loadFile, "Image file");
                        loadFile->setObjectName(
                            QStringLiteral("screenshotPinnedLoadImageFileAction"));
                        connect(loadFile, &QAction::triggered, this,
                                &ScreenshotPinnedWindow::loadImageFile);
                        QAction* loadClipboard = loadMenu->addItem(
                            tr("Clipboard"), custom_outlined_icons::PinClipboard());
                        setActionTranslationSource(loadClipboard, "Clipboard");
                        loadClipboard->setObjectName(
                            QStringLiteral("screenshotPinnedLoadClipboardAction"));
                        connect(loadClipboard, &QAction::triggered, this,
                                &ScreenshotPinnedWindow::loadClipboardContent);
                    },
                    outlined_icons::Reload());
                setActionTranslationSource(m_loadContentAction, "Load new content");
                m_loadContentAction->setObjectName(
                    QStringLiteral("screenshotPinnedLoadContentAction"));

                windowManagementMenu->addSeparator();
                QAction* showAllWindows =
                    windowManagementMenu->addItem(tr("Show all windows"), outlined_icons::Expand());
                setActionTranslationSource(showAllWindows, "Show all windows");
                showAllWindows->setObjectName(
                    QStringLiteral("screenshotPinnedShowAllWindowsAction"));
                connect(showAllWindows, &QAction::triggered, this,
                        [this] { executeMenuCommand(MenuCommand::ShowAllWindows); });
                QAction* hideOtherWindows = windowManagementMenu->addItem(
                    tr("Hide other windows"), outlined_icons::EyeInvisible());
                setActionTranslationSource(hideOtherWindows, "Hide other windows");
                hideOtherWindows->setObjectName(
                    QStringLiteral("screenshotPinnedHideOtherWindowsAction"));
                connect(hideOtherWindows, &QAction::triggered, this,
                        [this] { executeMenuCommand(MenuCommand::HideOtherWindows); });
                QAction* closeOtherWindows = windowManagementMenu->addItem(
                    tr("Close other windows"), outlined_icons::Close());
                setActionTranslationSource(closeOtherWindows, "Close other windows");
                closeOtherWindows->setObjectName(
                    QStringLiteral("screenshotPinnedCloseOtherWindowsAction"));
                connect(closeOtherWindows, &QAction::triggered, this,
                        [this] { executeMenuCommand(MenuCommand::CloseOtherWindows); });
                QAction* closeAll = windowManagementMenu->addItem(tr("Close all windows"),
                                                                  outlined_icons::CloseCircle());
                setActionTranslationSource(closeAll, "Close all windows");
                closeAll->setObjectName(QStringLiteral("screenshotPinnedCloseAllWindowsAction"));
                windowManagementMenu->setActionDanger(closeAll);
                connect(closeAll, &QAction::triggered, this,
                        [this] { executeMenuCommand(MenuCommand::CloseAllWindows); });
            }

            refreshMenuShortcutDisplays();
            refreshContextMenu();
        },
        outlined_icons::Apartment());
    setActionTranslationSource(managementAction, "Window management");
    managementAction->setObjectName(QStringLiteral("screenshotPinnedWindowManagementAction"));

    m_contextMenu->addSeparator();
    if (!isLiveWindow()) {
        m_showMainInterfaceAction =
            m_contextMenu->addItem(tr("Show main interface"), custom_outlined_icons::Window());
        setActionTranslationSource(m_showMainInterfaceAction, "Show main interface");
        m_showMainInterfaceAction->setObjectName(
            QStringLiteral("screenshotPinnedShowMainInterfaceAction"));
        connect(m_showMainInterfaceAction, &QAction::triggered, this,
                &ScreenshotPinnedWindow::showMainWindowRequested);
    }

    m_closeAction = m_contextMenu->addItem(tr("Close"), outlined_icons::Close());
    setActionTranslationSource(m_closeAction, "Close");
    m_closeAction->setObjectName(QStringLiteral("screenshotPinnedCloseAction"));
    connect(m_closeAction, &QAction::triggered, this, &ScreenshotPinnedWindow::requestUserClose);
    if (!isLiveWindow()) {
        QAction* destroyAction =
            m_contextMenu->addItem(tr("Destroy"), custom_outlined_icons::DestroyPinnedWindow());
        setActionTranslationSource(destroyAction, "Destroy");
        destroyAction->setObjectName(QStringLiteral("screenshotPinnedDestroyAction"));
        m_contextMenu->setActionDanger(destroyAction);
        connect(destroyAction, &QAction::triggered, this, &ScreenshotPinnedWindow::confirmDestroy);
    }

    refreshMenuShortcutDisplays();
    updateShowMainInterfaceAction();
    connect(m_contextMenu, &QMenu::aboutToShow, this, [this] {
        exitHideToTop();
        refreshContextMenu();
    });
    refreshContextMenu();
}

void ScreenshotPinnedWindow::applyRuntimeBorderColor() {
    if (m_borderFrame == nullptr)
        return;
    const QColor marker = m_lockedMode     ? configuredPinnedLockedBorderColor()
                          : m_windowActive ? configuredPinnedBorderActiveColor()
                                           : QColor();
    const bool markerChanged =
        m_borderFrame->property("cropMarkerColor").value<QColor>() != marker ||
        m_borderFrame->property("cropped").toBool() != m_cropRect.has_value();
    m_borderFrame->setProperty("cropMarkerColor", marker);
    m_borderFrame->setProperty("cropped", m_cropRect.has_value());
    if (markerChanged)
        m_borderFrame->update();
    const QColor color = m_cropRect     ? configuredPinnedBorderColor()
                         : m_lockedMode ? configuredPinnedLockedBorderColor()
                         : (m_windowActive || m_fileDragActive)
                             ? configuredPinnedBorderActiveColor()
                             : configuredPinnedBorderColor();
    const QColor shadow = m_lockedMode ? configuredPinnedLockedShadowColor()
                          : (m_windowActive || m_fileDragActive)
                              ? configuredPinnedShadowActiveColor()
                              : configuredPinnedShadowColor();
    static_cast<PinnedDecorationFrame*>(m_borderFrame)->updateColors(color, shadow);
}

void ScreenshotPinnedWindow::updateShowMainInterfaceAction() {
    if (isLiveWindow())
        return;
    if (m_contextMenu == nullptr || m_showMainInterfaceAction == nullptr ||
        m_closeAction == nullptr) {
        return;
    }
    const bool containsAction = m_contextMenu->actions().contains(m_showMainInterfaceAction);
    const bool shouldShowFallback = !configuredTrayEnabled() || !trayMenuShowsMainInterface();
    if (shouldShowFallback && !containsAction) {
        m_contextMenu->insertAction(m_closeAction, m_showMainInterfaceAction);
    } else if (!shouldShowFallback && containsAction) {
        m_contextMenu->removeAction(m_showMainInterfaceAction);
    }
}

void ScreenshotPinnedWindow::refreshContextMenu() {
    if (m_contextMenu == nullptr || m_contextMenu->isRetiring())
        return;
    for (const auto& action : {m_applyCropAction, m_cancelCropAction}) {
        if (action) {
            action->setVisible(m_cropRect.has_value());
            action->setEnabled(cropActionsAllowed());
        }
    }
    if (isLiveWindow()) {
        for (auto* action : m_contextMenu->findChildren<QAction*>()) {
            const QString command = action->property("liveCommand").toString();
            if (!command.isEmpty())
                action->setEnabled(liveCommandAllowed(command));
        }
    }
    refreshBatchActionsMenu();
    if (m_animationToggleAction)
        setActionDisplayText(m_animationToggleAction,
                             m_thumbnailMode || !m_animationPlaying ? tr("Play") : tr("Pause"));
    if (m_animationSpeedAction)
        m_animationSpeedAction->setText(tr("Playback speed: %1%").arg(m_animationSpeedPercent));
    if (m_animationDecreaseAction)
        m_animationDecreaseAction->setEnabled(m_animationSpeedPercent > 10);
    if (m_animationIncreaseAction)
        m_animationIncreaseAction->setEnabled(m_animationSpeedPercent < 400);
    if (m_groupMenuAction != nullptr) {
        m_groupMenuAction->setText(tr("Group: %1")
                                       .arg(m_groupManager != nullptr
                                                ? m_groupManager->displayName(m_groupId)
                                                : tr("Default")));
    }
    if (m_splitImageAction != nullptr) {
        const QString label = QCoreApplication::translate("ImageSplitWindow", "Image splitting");
        setActionDisplayText(m_splitImageAction, label);
        m_splitImageAction->setToolTip(label);
        m_splitImageAction->setEnabled(menuCommandAvailable(MenuCommand::SplitImage));
    }
    if (m_loadContentAction != nullptr) {
        m_loadContentAction->setEnabled(m_firstContentFramePublished && !m_originalImage.isNull() &&
                                        !m_closing);
    }
    if (m_imageEditingAction != nullptr) {
        const QString label = tr("Image editing");
        setActionDisplayText(m_imageEditingAction, label);
        m_imageEditingAction->setToolTip(label);
        m_imageEditingAction->setEnabled(menuCommandAvailable(MenuCommand::ImageEditing));
    }
    if (m_imageCompressionAction != nullptr) {
        const QString label = tr("Image compression");
        setActionDisplayText(m_imageCompressionAction, label);
        m_imageCompressionAction->setToolTip(label);
        m_imageCompressionAction->setEnabled(menuCommandAvailable(MenuCommand::ImageCompression));
    }
    if (m_groupMenu && m_groupMenu->isPopupVisible() && !m_groupMenu->isRetiring())
        rebuildGroupMenu();
    updateShowMainInterfaceAction();
    if (m_ocrAction != nullptr) {
        const bool textAvailable = recognitionModeAvailable(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text));
        const bool activeText =
            m_recognitionSession != nullptr && m_recognitionSession->active() &&
            m_recognitionSession->mode() == ScreenshotRecognitionSessionController::Mode::Text;
        setActionDisplayText(m_ocrAction,
                             !m_ocrSupported && !textAvailable
                                 ? tr(kOcrTooLargeDescription)
                                 : (m_recognitionSession != nullptr &&
                                            m_recognitionSession->busy(
                                                ScreenshotRecognitionSessionController::Mode::Text)
                                        ? tr("Recognizing text")
                                        : tr("Show text")));
        m_ocrAction->setEnabled(textAvailable);
        const QSignalBlocker blocker(m_ocrAction);
        m_ocrAction->setChecked(activeText);
        if (m_textTypeAction != nullptr) {
            m_textTypeAction->setText(
                tr("Text type: %1")
                    .arg(m_textType == snow_shot::storage::PinnedTextType::TranslationResults
                             ? tr("Translation results")
                             : tr("Recognition results")));
            m_textTypeAction->setEnabled(textAvailable);
        }
        if (m_textTypeActions != nullptr) {
            for (auto* action : m_textTypeActions->actions()) {
                const auto type =
                    static_cast<snow_shot::storage::PinnedTextType>(action->data().toInt());
                action->setEnabled(
                    textAvailable &&
                    (type == snow_shot::storage::PinnedTextType::RecognitionResults ||
                     snow_shot::app::edition::textTranslation));
                const QSignalBlocker actionBlocker(action);
                action->setChecked(type == m_textType);
            }
        }
    }
    updateDrawingAction();
    if (m_hideToTopAction != nullptr) {
        const QSignalBlocker blocker(m_hideToTopAction);
        m_hideToTopAction->setChecked(hideToTopActive());
    }
    if (m_clickThroughAction != nullptr) {
        const QSignalBlocker blocker(m_clickThroughAction);
        m_clickThroughAction->setChecked(m_clickThroughActive);
    }
    if (m_lockAction != nullptr) {
        const QSignalBlocker blocker(m_lockAction);
        m_lockAction->setChecked(m_lockedMode);
    }
    if (m_alwaysOnTopAction != nullptr) {
        const QSignalBlocker blocker(m_alwaysOnTopAction);
        m_alwaysOnTopAction->setChecked(m_alwaysOnTop);
    }
    if (m_showBorderAction != nullptr) {
        const QSignalBlocker blocker(m_showBorderAction);
        m_showBorderAction->setChecked(m_showBorder);
    }
    if (m_showShadowAction != nullptr) {
        const QSignalBlocker blocker(m_showShadowAction);
        m_showShadowAction->setChecked(m_showShadow);
    }
    if (m_transparentLayerActions != nullptr) {
        for (QAction* action : m_transparentLayerActions->actions()) {
            if (action->data().toInt() == static_cast<int>(transparentLayerMode())) {
                action->setChecked(true);
                break;
            }
        }
    }
    if (m_thumbnailAction != nullptr) {
        const QSignalBlocker blocker(m_thumbnailAction);
        m_thumbnailAction->setChecked(m_thumbnailMode);
    }
    if (m_opacityActions != nullptr) {
        for (QAction* action : m_opacityActions->actions()) {
            action->setChecked(action->data().toInt() == m_opacityPercent);
        }
    }
    if (m_opacityReadoutAction != nullptr) {
        m_opacityReadoutAction->setText(tr("Current: %1%").arg(m_opacityPercent));
    }
    if (m_scaleActions != nullptr) {
        for (QAction* action : m_scaleActions->actions()) {
            // The stored percent derives from integer window widths, so a
            // displayed level can differ from it by pixel rounding.
            action->setChecked(qAbs(action->data().toDouble() - m_scalePercent) < 0.5);
        }
    }
    if (m_scaleMenuAction != nullptr) {
        m_scaleMenuAction->setEnabled(canScaleContent());
    }
    if (m_scaleReadoutAction != nullptr) {
        m_scaleReadoutAction->setText(tr("Current: %1%").arg(qRound(m_scalePercent)));
    }
}

void ScreenshotPinnedWindow::refreshContextMenuForGroup(const QString& groupId) {
    Q_UNUSED(groupId);
    refreshContextMenuIfVisible();
}

void ScreenshotPinnedWindow::refreshContextMenuIfVisible() {
    if (m_contextMenu != nullptr && m_contextMenu->isPopupVisible())
        refreshContextMenu();
}

void ScreenshotPinnedWindow::deleteIfInGroup(const QString& groupId) {
    if (m_groupId == groupId) {
        requestDestroy();
    }
}

void ScreenshotPinnedWindow::rebuildGroupMenu() {
    if (m_groupMenu == nullptr) {
        return;
    }
    m_groupMenu->clear();
    snow_shot::presentation::PinnedWindowGroupManager* manager = m_groupManager;
    if (manager == nullptr) {
        m_groupMenu->menuAction()->setText(tr("Group: default"));
        QAction* current = m_groupMenu->addItem(tr("Default"));
        current->setCheckable(true);
        current->setChecked(true);
        return;
    }
    m_groupMenu->menuAction()->setText(tr("Group: %1").arg(manager->displayName(m_groupId)));
    const QVector<snow_shot::storage::PinnedWindowGroup> groups = manager->groupsSortedForDisplay();
    bool hasDeletableEmptyGroups = false;
    for (const auto& group : groups) {
        const auto counts = manager->windowCounts(group.id);
        hasDeletableEmptyGroups =
            hasDeletableEmptyGroups || (!group.builtIn && counts.nonIgnored == 0);
        QAction* action = m_groupMenu->addItem(manager->displayName(group.id));
        m_groupMenu->setActionBadge(
            action, QStringLiteral("%1/%2").arg(counts.nonIgnored).arg(counts.total));
        action->setObjectName(QStringLiteral("screenshotPinnedGroupAction-%1").arg(group.id));
        action->setData(group.id);
        action->setCheckable(true);
        action->setChecked(group.id == m_groupId);
        connect(action, &QAction::triggered, this,
                [this, manager, groupId = group.id]() { manager->moveWindow(this, groupId); });
    }
    m_groupMenu->addSeparator();
    QAction* newGroup = m_groupMenu->addItem(tr("New group"), outlined_icons::FolderAdd());
    newGroup->setObjectName(QStringLiteral("screenshotPinnedNewGroupAction"));
    connect(newGroup, &QAction::triggered, this,
            [this, manager]() { manager->openCreateGroupModal(this, this); });
    QAction* deleteEmpty = m_groupMenu->addItem(tr("Delete empty groups"), outlined_icons::Clear());
    deleteEmpty->setObjectName(QStringLiteral("screenshotPinnedDeleteEmptyGroupsAction"));
    deleteEmpty->setEnabled(hasDeletableEmptyGroups);
    connect(deleteEmpty, &QAction::triggered, this,
            [this, manager]() { manager->openDeleteEmptyGroupsConfirmation(this); });

    auto* deleteSpecified = m_groupMenu->addLazySubMenu(
        tr("Delete specified group"),
        [this, manager](auto* menu) {
            menu->setObjectName(QStringLiteral("screenshotPinnedDeleteSpecifiedGroupMenu"));
            menu->setMinimumWidth(300);
            for (const auto& group : manager->groupsSortedForDisplay()) {
                const auto counts = manager->windowCounts(group.id);
                QAction* action = menu->addItem(manager->displayName(group.id));
                menu->setActionBadge(
                    action, QStringLiteral("%1/%2").arg(counts.nonIgnored).arg(counts.total));
                action->setObjectName(
                    QStringLiteral("screenshotPinnedDeleteSpecifiedGroupAction-%1").arg(group.id));
                action->setData(group.id);
                connect(action, &QAction::triggered, this, [this, manager, groupId = group.id]() {
                    manager->openDeleteSpecifiedGroupConfirmation(groupId, this);
                });
            }
        },
        custom_outlined_icons::Delete());
    deleteSpecified->setObjectName(QStringLiteral("screenshotPinnedDeleteSpecifiedGroupAction"));
}

void ScreenshotPinnedWindow::setRuntimeBorderWidth(int logicalWidth) {
    const int width = std::clamp(logicalWidth, 1, 6);
    if (configuredPinnedBorderWidth() == width)
        return;
    configuredPinnedBorderWidth() = width;
    for (const auto& window : livePinnedWindows()) {
        if (window && window->m_borderFrame)
            static_cast<PinnedDecorationFrame*>(window->m_borderFrame)->updateBorderWidth();
    }
}

void ScreenshotPinnedWindow::setRuntimeBorderColor(const QColor& color) {
    configuredPinnedBorderColor() = color.isValid() ? color : kDefaultPinnedBorderColor;
    const auto windows = livePinnedWindows();
    for (const QPointer<ScreenshotPinnedWindow>& window : windows) {
        if (window != nullptr) {
            window->applyRuntimeBorderColor();
        }
    }
}

void ScreenshotPinnedWindow::setRuntimeBorderActiveColor(const QColor& color) {
    configuredPinnedBorderActiveColor() = color.isValid() ? color : kDefaultPinnedBorderActiveColor;
    const auto windows = livePinnedWindows();
    for (const QPointer<ScreenshotPinnedWindow>& window : windows) {
        if (window != nullptr) {
            window->applyRuntimeBorderColor();
        }
    }
}

void ScreenshotPinnedWindow::setRuntimeLockedBorderColor(const QColor& color) {
    configuredPinnedLockedBorderColor() = color.isValid() ? color : kDefaultPinnedLockedBorderColor;
    for (const QPointer<ScreenshotPinnedWindow>& window : livePinnedWindows()) {
        if (window)
            window->applyRuntimeBorderColor();
    }
}

void ScreenshotPinnedWindow::setRuntimeShadowColor(const QColor& color) {
    configuredPinnedShadowColor() = color.isValid() ? color : kDefaultPinnedShadowColor;
    for (const auto& window : livePinnedWindows()) {
        if (window)
            window->applyRuntimeBorderColor();
    }
}

void ScreenshotPinnedWindow::setRuntimeShadowActiveColor(const QColor& color) {
    configuredPinnedShadowActiveColor() = color.isValid() ? color : kDefaultPinnedShadowActiveColor;
    for (const auto& window : livePinnedWindows()) {
        if (window)
            window->applyRuntimeBorderColor();
    }
}

void ScreenshotPinnedWindow::setRuntimeLockedShadowColor(const QColor& color) {
    configuredPinnedLockedShadowColor() = color.isValid() ? color : kDefaultPinnedLockedShadowColor;
    for (const auto& window : livePinnedWindows()) {
        if (window)
            window->applyRuntimeBorderColor();
    }
}

void ScreenshotPinnedWindow::setRuntimeTrayEnabled(bool enabled) {
    configuredTrayEnabled() = enabled;
    const auto windows = livePinnedWindows();
    for (const QPointer<ScreenshotPinnedWindow>& window : windows) {
        if (window != nullptr) {
            window->updateShowMainInterfaceAction();
        }
    }
}

void ScreenshotPinnedWindow::showContextMenu(const QPoint& globalPosition) {
    if (m_selectionController && m_selectionController->showContextMenu(this, globalPosition))
        return;
    exitHideToTop();
    if (m_closing)
        return;
    if (m_contextMenu && m_contextMenu->isPopupVisible())
        return;
    createContextMenu();
    refreshContextMenu();
    m_contextMenu->popupAt(globalPosition);
}

void ScreenshotPinnedWindow::updateChildStackingOrder() {
    updateColorSwatchControls();
    // Recognition surfaces receive input even when they paint only transparent
    // text selection. Keep the complete layer order independent of which layer
    // was created, updated or shown last; hover must not repair input routing.
    QWidget* const layers[] = {m_selectionIndicator, m_scaleLabel,         m_controlsPanel,
                               m_borderFrame,        m_recognitionContent, m_canvas};
    QWidget* above = nullptr;
    for (QWidget* layer : layers) {
        if (layer == nullptr)
            continue;
        // Order only the pinned content layers relative to one another. Raising
        // the first layer would also move the canvas above transient feedback
        // whenever dragging, recognition or hover controls refresh the stack.
        if (above != nullptr)
            layer->stackUnder(above);
        above = layer;
    }
    for (auto* button : m_colorSwatchButtons) {
        if (button)
            button->stackUnder(m_controlsPanel);
    }
}

void ScreenshotPinnedWindow::updateBorderOutline() {
    if (m_canvas == nullptr || m_screenshotRenderer == nullptr || m_borderFrame == nullptr)
        return;

    if (m_borderFrame->geometry() != rect())
        m_borderFrame->setGeometry(rect());
    updateChildStackingOrder();

    QRectF borderOutline;
    QSizeF cornerRadii(0, 0);
    // Thumbnails and crops use the whole viewport, including any letterboxing.
    if (!m_thumbnailMode && !m_cropRect) {
        if (const auto sourceToCanvas = appearanceToCanvasTransform()) {
            const auto& appearance = *m_borderAppearance;
            const QTransform mapping = *sourceToCanvas * m_canvas->canvasToViewTransform();
            const bool singleRectangle =
                !appearance.region ||
                (!appearance.region->custom() && appearance.region->rectCount() == 1);
            const QRectF borderSourceRect = singleRectangle
                                                ? appearance.contentRect
                                                : QRectF(QPointF(), QSizeF(appearance.sourceSize));
            borderOutline = mapping.mapRect(borderSourceRect);
            borderOutline.translate(m_canvas->mapTo(this, QPoint()) - m_borderFrame->pos());
            if (singleRectangle) {
                const qreal radius =
                    std::min(appearance.cornerRadius, std::min(appearance.contentRect.width(),
                                                               appearance.contentRect.height()) /
                                                          2.0);
                cornerRadii = mapping.mapRect(QRectF(0, 0, radius, radius)).size();
            }
        }
    }
    static_cast<PinnedDecorationFrame*>(m_borderFrame)
        ->updateDecoration(
            borderOutline, cornerRadii, m_showBorder || m_cropRect.has_value(),
            m_showShadow && !m_cropRect,
            borderResizeMarginEnabled() ? pinnedTransparentInputFill(m_opacityPercent) : QColor());

    updateTransparentLayer();
}

void ScreenshotPinnedWindow::updateTransparentLayer() {
    if (!m_screenshotRenderer)
        return;
    const bool showCheckerboard =
        m_thumbnailMode || !m_transparentLayerMode
            ? m_checkerboardEnabled.value_or(false)
            : m_transparentLayerMode == PinnedTransparentLayerMode::Checkerboard;
    m_screenshotRenderer->setPinnedCheckerboardEnabled(showCheckerboard &&
                                                       !m_originalImage.isNull());
    QColor background;
    if (m_thumbnailMode)
        background = opaquePinnedBackground(this);
    else if (m_transparentLayerMode == PinnedTransparentLayerMode::KeepTransparent)
        background = pinnedTransparentInputFill(m_opacityPercent);
    m_screenshotRenderer->setPinnedBackgroundColor(background);
    m_surface.platform()->setTransparentPixelInput(!m_thumbnailMode && !m_liveNativePresentation &&
                                                   m_transparentLayerMode ==
                                                       PinnedTransparentLayerMode::ClickThrough);
}

void ScreenshotPinnedWindow::updateImageUpscalingMode() {
    if (!m_closing && m_screenshotRenderer)
        m_screenshotRenderer->setPinnedImageUpscalingMode(
            isLiveWindow() ? Qt::SmoothTransformation
                           : snow_shot::storage::PinToScreenSettings().imageUpscalingMode());
}

void ScreenshotPinnedWindow::updateCanvasViewport() {
    // Applying a group resize synchronously resizes both shell and canvas. Their resize
    // events still see the old group scale. The controller refreshes once placement is known.
    if (m_selectionGeometryActive && m_systemSizingActive && m_surface.isApplying())
        return;
    if (m_liveStatusView)
        m_liveStatusView->setGeometry(contentViewRect().toAlignedRect());
    if (m_canvas == nullptr || m_surface.platform()->isMinimized()) {
        return;
    }
    if (!m_backgroundCanvasRect.isValid() || m_backgroundCanvasRect.isEmpty() ||
        m_canvas->width() <= 0 || m_canvas->height() <= 0) {
        m_canvas->setTextEditingBounds(std::nullopt);
        return;
    }

    const QRect nativeGeometry = currentNativeGeometry();
    const qreal devicePixelRatio = pinned_platform::pinnedGeometryScale(
        m_canvas->devicePixelRatioF() > 0.0 ? m_canvas->devicePixelRatioF() : 1.0);
    if (!m_surface.platform()->usesControlledInteraction() && nativeGeometry.isValid() &&
        nativeGeometry == authoritativeNativeGeometry() && !m_synchronizingViewportGeometry) {
        const ScreenshotPinnedGeometryMapping clientMapping(nativeGeometry, size(),
                                                            devicePixelRatio);
        const QSize coveringSize = clientMapping.coveringLogicalSize();
        if (coveringSize.isValid() && size() != coveringSize) {
            // Choose the smallest integer-DIP widget whose backing store covers
            // the native client after Qt rounding. Its logical boundary can be
            // slightly inside the content; painting must retain that content.
            // WM_WINDOWPOSCHANGING keeps the exact controller-owned rectangle.
            const QScopedValueRollback<bool> guard(m_synchronizingViewportGeometry, true);
            resize(coveringSize);
            if (layout())
                layout()->activate();
        }
        if (coveringSize.isValid() && (m_canvas->width() < coveringSize.width() ||
                                       m_canvas->height() < coveringSize.height())) {
            // Windows can clamp the top-level logical size back to the exact
            // native client. Keep the alien canvas one DIP larger where needed
            // so its backing store still paints every client pixel.
            const QScopedValueRollback<bool> guard(m_synchronizingViewportGeometry, true);
            m_canvas->resize(m_canvas->size().expandedTo(coveringSize));
        }
    }
    // A native resize can deliver a nested Qt resize while projecting the
    // covering extent. Refresh the rim from the final layout, not that event's
    // intermediate dimensions.
    updateBorderOutline();
    const QRect contentNative = snow_shot::presentation::pinnedContentRect(nativeGeometry);
    const QSize windowViewport = contentNative.isValid() && !contentNative.isEmpty()
                                     ? contentNative.size()
                                     : QSize(qRound(m_canvas->width() * devicePixelRatio),
                                             qRound(m_canvas->height() * devicePixelRatio));
    m_screenshotRenderer->setImageViewportPhysicalSize({});
    const ScreenshotPinnedGeometryMapping mapping(QRect(QPoint(), windowViewport), m_canvas->size(),
                                                  devicePixelRatio);
    if (!mapping.isValid()) {
        m_canvas->setTextEditingBounds(std::nullopt);
        return;
    }
    const QRectF visible = visibleCanvasRect();
    m_viewportZoom = m_cropRect && !m_thumbnailMode
                         ? m_scalePercent / 100.0 * scaleReferenceSize().width() / visible.width() /
                               devicePixelRatio
                         : mapping.viewportZoom(visible.size());
    m_viewportCenter = m_cropRect && !m_thumbnailMode
                           ? visible.topLeft() + QPointF(mapping.logicalViewportSize().width(),
                                                         mapping.logicalViewportSize().height()) /
                                                     (2 * m_viewportZoom)
                           : visible.center();
    m_screenshotRenderer->setPinnedContentClip(m_cropRect ? std::optional<QRectF>(visible)
                                                          : std::nullopt);
    m_canvas->setContentClip(m_cropRect ? std::optional<QRectF>(visible) : std::nullopt);
    // The camera centers on the integer QWidget extent. Offset it to the
    // physical viewport so rounding cannot translate the screenshot content.
    const qreal inset = snow_shot::presentation::pinnedShadowMargin() / devicePixelRatio;
    m_viewportCenter +=
        mapping.viewportCenterOffset(m_viewportZoom) - QPointF(inset, inset) / m_viewportZoom;
    const QRectF contentViewport(QPointF(inset, inset), mapping.logicalViewportSize());
    m_screenshotRenderer->setPinnedViewportRect(contentViewport);
    const bool cameraUpdated =
        m_canvas->setViewportCamera(m_viewportCenter.x(), m_viewportCenter.y(), m_viewportZoom);
    // The canvas can cover surplus backing-store pixels at fractional DPRs.
    // Constrain text to the observed client extent, rather than that covering widget.
    bool invertible = false;
    const QTransform viewToCanvas = m_canvas->canvasToViewTransform().inverted(&invertible);
    m_canvas->setTextEditingBounds(
        cameraUpdated && invertible ? std::optional<QRectF>(viewToCanvas.mapRect(contentViewport))
                                    : std::nullopt);
    updateBorderOutline();
    updateRecognitionContentGeometry();
    synchronizeTextAnnotations();
    synchronizeQuickTextAnnotationToolbar();
}

void ScreenshotPinnedWindow::refreshControlsPointerPresence() {
    if (!m_closing)
        setControlsPointerInside(underMouse());
}

void ScreenshotPinnedWindow::setControlsPointerInside(bool inside) {
    if (m_closing || m_pointerPresence == nullptr)
        return;
    if (inside)
        m_pointerPresence->enter();
    else
        m_pointerPresence->leave();
}

void ScreenshotPinnedWindow::updateControlsVisibility() {
    updateControlsVisibility(imageViewRect(contentViewRect()).size());
}

void ScreenshotPinnedWindow::updateControlsVisibility(const QSizeF& imageSize) {
    if (m_closing)
        return;
    m_pointerPresence->setPresentation(
        {isVisible(), m_thumbnailMode, m_editController != nullptr && m_editController->editMode(),
         m_clickThroughActive, imageSize,
         snow_shot::storage::PinToScreenSettings().showWindowButtons()});
}

void ScreenshotPinnedWindow::updateControlsGeometry() {
    updateSelectionIndicator();
    if (m_closing) {
        return;
    }
    const QRectF viewport = contentViewRect();
    if (m_scaleLabel != nullptr) {
        m_scaleLabel->layoutIn(viewport);
    }
    if (m_controlsPanel == nullptr) {
        return;
    }
    m_controlsPanel->adjustSize();
    const QSize panelSize = m_controlsPanel->sizeHint();
    m_controlsPanel->resize(panelSize);
    const QRectF image = imageViewRect(viewport);
    const QRect bounds = ScreenshotPinnedGeometryMapping::innerWidgetRect(image);
    m_controlsPanel->move(
        std::max(bounds.x(), bounds.x() + bounds.width() - panelSize.width() - kControlsInset),
        bounds.y() + kControlsInset);
    updateControlsVisibility(image.size());
    updateChildStackingOrder();
}

void ScreenshotPinnedWindow::destroyCanvas() {
    if (m_canvas == nullptr) {
        return;
    }

    SnowCanvasWidget* canvas = m_canvas;
    m_canvas = nullptr;
    canvas->removeEventFilter(this);
    if (canvas->customRenderer() == m_screenshotRenderer.get()) {
        canvas->setCustomRenderer(nullptr);
    }
    QObject::disconnect(canvas, nullptr, this, nullptr);
    canvas->setParent(nullptr);
    delete canvas;
    m_screenshotRenderer.reset();
}

void ScreenshotPinnedWindow::requestMaterializedImage(MaterializationCallback callback) {
    if (!callback) {
        return;
    }
    if (m_imageLoader) {
        m_materializationCallbacks.push_back(std::move(callback));
        if (m_materializationLoading) {
            SNOW_SHOT_PIN_PERF_COUNTER("materialization.coalesced", 1);
            return;
        }
        m_materializationLoading = true;
        const QPointer<ScreenshotPinnedWindow> receiver(this);
        const quint64 generation = m_presentationGeneration;
        const auto loader = m_imageLoader;
        loader(this, [receiver, generation](QImage image) {
            if (receiver.isNull() || generation != receiver->m_presentationGeneration ||
                !receiver->m_materializationLoading) {
                return;
            }
            ScreenshotExportTaskResult result;
            if (image.isNull()) {
                result = ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Render,
                    QStringLiteral("The pinned image could not be materialized"));
            } else {
                result.image = std::move(image);
            }
            receiver->finishMaterializedImage(std::move(result));
        });
        return;
    }
    if (!m_originalImage.isNull()) {
        QTimer::singleShot(0, this, [callback = std::move(callback)]() mutable { callback(true); });
        return;
    }
    if (!m_imageSource.isValid() || !m_originalPixelSize.isValid() ||
        m_originalPixelSize.isEmpty()) {
        SNOW_SHOT_PIN_PERF_COUNTER("materialization.failure", 1);
        QTimer::singleShot(0, this,
                           [callback = std::move(callback)]() mutable { callback(false); });
        return;
    }

    m_materializationCallbacks.push_back(std::move(callback));
    if (m_materializationJob.isValid()) {
        SNOW_SHOT_PIN_PERF_COUNTER("materialization.coalesced", 1);
        return;
    }

    const ScreenshotImageSource source = m_imageSource;
    const QRectF canvasRect = m_canvasSourceRect;
    const QSize pixelSize = m_originalPixelSize;
    const QPointer<ScreenshotPinnedWindow> receiver(this);
    m_materializationJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [source, canvasRect, pixelSize](const ScreenshotExportCancellation& cancellation) mutable {
            if (cancellation.isCancellationRequested()) {
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Cancelled,
                    QStringLiteral("The pinned image materialization was cancelled"));
            }
            QImage image = materializeScreenshotImageSource(source, canvasRect, pixelSize);
            if (image.isNull()) {
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Render,
                    QStringLiteral("The pinned image could not be materialized"));
            }
            ScreenshotExportTaskResult result;
            result.image = std::move(image);
            return result;
        },
        [receiver](ScreenshotExportTaskResult result) mutable {
            if (!receiver.isNull()) {
                receiver->finishMaterializedImage(std::move(result));
            }
        });
    if (!m_materializationJob.isValid()) {
        finishMaterializedImage(ScreenshotExportTaskResult::failure(
            ScreenshotExportFailureStage::Queue,
            QStringLiteral("The image processing queue is full")));
    }
}

void ScreenshotPinnedWindow::finishMaterializedImage(ScreenshotExportTaskResult result) {
    SNOW_SHOT_PIN_PERF_SCOPE("window.finish_materialized_image");
    m_materializationJob = {};
    m_materializationLoading = false;
    if (m_closing) {
        m_imageLoader = {};
        emit renderedImageSnapshotInvalidated();
        m_materializationCallbacks.clear();
        return;
    }
    bool succeeded = result.succeeded() && !result.image.isNull();
    if (succeeded) {
        SNOW_SHOT_PIN_PERF_SCOPE("window.materialize_image");
        succeeded = installMaterializedImage(std::move(result.image));
        if (!succeeded) {
            SNOW_SHOT_PIN_PERF_COUNTER("materialization.failure", 1);
        }
        if (succeeded) {
            SNOW_SHOT_PIN_PERF_COUNTER("materialization.count", 1);
            SNOW_SHOT_PIN_PERF_COUNTER("materialization.bytes", m_originalImage.sizeInBytes());
        }
    } else {
        SNOW_SHOT_PIN_PERF_COUNTER("materialization.failure", 1);
    }

    if (succeeded && m_canvas != nullptr && !m_firstContentFramePublished) {
        m_canvas->setCanvasContentVisible(!m_ocrMode);
        m_firstFramePaintSucceeded = true;
        requestFirstContentFramePaint();
        return;
    }
    finishMaterializationCallbacks(succeeded);
    if (!succeeded && m_presented && !m_closing) {
        close();
    }
}

bool ScreenshotPinnedWindow::installMaterializedImage(QImage image) {
    SNOW_SHOT_PIN_PERF_SCOPE("window.install_image");
    if (image.isNull() || image.size().isEmpty() || m_closing) {
        return false;
    }

    m_imageLoader = {};
    if (!m_checkerboardEnabled) {
        m_checkerboardEnabled = image.hasAlphaChannel();
    }
    m_originalImage = std::move(image);
    if (m_originalImage.devicePixelRatio() != 1.0) {
        if (!snowCanvasDetachImage(m_originalImage))
            return false;
        m_originalImage.setDevicePixelRatio(1.0);
    }
    m_originalPixelSize = m_originalImage.size();
    m_ocrSupported = !animatedImage() && screenshotOcrImageWithinPixelLimit(m_originalPixelSize);
    {
        SNOW_SHOT_PIN_PERF_SCOPE("window.install_normalize");
        m_transformedImage = ScreenshotResultCompositor::normalizeImage(m_originalImage);
    }
    {
        SNOW_SHOT_PIN_PERF_SCOPE("window.install_renderer_source");
        m_imageSource =
            ScreenshotImageSource::fromImage(m_transformedImage, m_backgroundCanvasRect);
    }
    if (m_screenshotRenderer != nullptr) {
        SNOW_SHOT_PIN_PERF_SCOPE("window.install_renderer");
        m_screenshotRenderer->setImageSource(m_imageSource);
    }
    m_recognitionTargetReady = false;
    updateBorderOutline();
    return true;
}

void ScreenshotPinnedWindow::requestFirstContentFramePaint() {
    if (m_closing || m_canvas == nullptr || m_firstContentFramePublished) {
        return;
    }
    if (m_firstFramePaintPending) {
        return;
    }
    m_firstFramePaintPending = true;
    m_firstFramePaintSucceeded = true;
    const bool synchronous = paintFirstFrameSynchronously();
    SNOW_SHOT_PIN_PERF_COUNTER(synchronous ? "paint.mode.single" : "paint.mode.control", 1);
    if (synchronous) {
        SNOW_SHOT_PIN_PERF_MILESTONE("window.first_frame.repaint");
        SNOW_SHOT_PIN_PERF_COUNTER("paint.repaint_calls", 1);
        {
            SNOW_SHOT_PIN_PERF_SCOPE("window.first_frame.repaint");
            // Alien child widgets on a layered top-level only dirty the backing
            // store; paintEvent waits for the next native expose. Show just
            // returned without flushing that expose, so paint the native window
            // itself. Skip the in-paint RedrawWindow flush and do it after
            // paintEvent returns to avoid re-entering WM_PAINT.
            m_canvas->update();
            m_deferFirstFrameNativeFlush = true;
            repaint();
            m_deferFirstFrameNativeFlush = false;
#if defined(Q_OS_WIN) || defined(_WIN32)
            if (!m_firstContentFramePublished) {
                m_deferFirstFrameNativeFlush = true;
                static_cast<void>(m_surface.platform()->synchronizePaint(true));
                m_deferFirstFrameNativeFlush = false;
            }
            if (m_firstContentFramePublished) {
                SNOW_SHOT_PIN_PERF_SCOPE("window.first_frame.native_sync");
                SNOW_SHOT_PIN_PERF_COUNTER("paint.native_sync_calls", 1);
                if (!m_surface.platform()->synchronizePaint(false)) {
                    m_firstFramePaintSucceeded = false;
                }
            }
#endif
        }
        SNOW_SHOT_PIN_PERF_MILESTONE("window.first_frame.repaint_finished");
        return;
    }
    SNOW_SHOT_PIN_PERF_MILESTONE("window.first_frame.update");
    SNOW_SHOT_PIN_PERF_COUNTER("paint.update_calls", 1);
    m_canvas->update();
    SNOW_SHOT_PIN_PERF_MILESTONE("window.first_frame.update_finished");
}

void ScreenshotPinnedWindow::handleFirstContentFramePainted() {
    if (!m_firstFramePaintPending || m_closing || !m_presented) {
        return;
    }
    m_firstFramePaintPending = false;
    SNOW_SHOT_PIN_PERF_MILESTONE("paint.first_frame.accepted");
#if defined(Q_OS_WIN) || defined(_WIN32)
    if (!m_deferFirstFrameNativeFlush) {
        SNOW_SHOT_PIN_PERF_SCOPE("window.first_frame.native_sync");
        SNOW_SHOT_PIN_PERF_COUNTER("paint.native_sync_calls", 1);
        if (!m_surface.platform()->synchronizePaint(false)) {
            m_firstFramePaintSucceeded = false;
        }
    }
#endif
    if (!m_firstFramePaintSucceeded) {
        finishMaterializationCallbacks(false);
        finishPresentation(false);
        if (!m_closing) {
            close();
        }
        return;
    }
    m_firstContentFramePublished = true;
    m_hideToTop->finishRestore();
    notifyBatchClipboardTextChanged();
    updateAnimationSuspension();
    SNOW_SHOT_PIN_PERF_MILESTONE("window.first_content_frame");
    scheduleDeferredPresentationSetup();
    finishMaterializationCallbacks(true);
    if (m_completePresentationAfterFirstFrame) {
        m_completePresentationAfterFirstFrame = false;
        finishPresentation(true, m_originalImage);
    }
    if (m_deferredInactiveGroupClose && !m_closing) {
        // An inactive window is about to be destroyed as a shell. Its
        // materialized state must still reach the asynchronous store before
        // the close event tears the view down.
        persistNow();
        QTimer::singleShot(0, this, [this]() {
            if (m_deferredInactiveGroupClose && !m_closing) {
                m_deferredInactiveGroupClose = false;
                close();
            }
        });
    }
}

void ScreenshotPinnedWindow::finishMaterializationCallbacks(bool succeeded) {
    std::vector<MaterializationCallback> callbacks = std::move(m_materializationCallbacks);
    m_materializationCallbacks.clear();
    for (MaterializationCallback& callback : callbacks) {
        if (callback) {
            callback(succeeded);
        }
    }
}

void ScreenshotPinnedWindow::configureRecognitionTarget() {
    if (isLiveWindow() || animatedImage() || m_recognitionTargetReady ||
        m_recognitionSession == nullptr || m_originalImage.isNull() || m_closing) {
        return;
    }
    SNOW_SHOT_PIN_PERF_SCOPE("window.install_recognition");
    m_recognitionSession->setTarget(ScreenshotRecognitionTarget{
        !m_recognitionResults.isEmpty() ? m_recognitionResults.key
                                        : QStringLiteral("pinned:%1:%2")
                                              .arg(reinterpret_cast<quintptr>(this))
                                              .arg(m_persistenceSourceRevision),
        m_originalImage, m_canvasSourceRect, m_formattedTextDocument, m_formattedPlainText});
    m_recognitionSession->seedRecognitionResults(m_recognitionResults);
    m_ocrReady = m_recognitionSession->hasTextResult();
    m_recognitionTargetReady = true;
    notifyBatchClipboardTextChanged();
    synchronizeHiddenTextSelection();
}

void ScreenshotPinnedWindow::scheduleDeferredPresentationSetup() {
    if (isLiveWindow() || m_deferredPresentationSetupScheduled || m_closing) {
        return;
    }
    m_deferredPresentationSetupScheduled = true;
    const quint64 generation = m_presentationGeneration;
    QTimer::singleShot(0, this,
                       [this, generation]() { finishDeferredPresentationSetup(generation); });
}

void ScreenshotPinnedWindow::finishDeferredPresentationSetup(quint64 generation) {
    if (m_closing || generation != m_presentationGeneration || !m_firstContentFramePublished) {
        return;
    }
    m_deferredPresentationSetupScheduled = false;
    if (isLiveWindow())
        return;
    configureRecognitionTarget();
    updateRecognitionContentGeometry();
    if (m_canvas != nullptr) {
        if (m_editController != nullptr) {
            m_editController->syncCanvasInteractionState();
        } else {
            m_canvas->setInteractionEnabled(false);
        }
    }
    if (canEnterEditMode() && m_editButton != nullptr) {
        m_editButton->show();
    }
    updateControlsGeometry();
    if (m_pendingEdit == PendingEdit::FirstFrame)
        setEditMode(true);
    refreshContextMenuIfVisible();
    SNOW_SHOT_PIN_PERF_MILESTONE("window.recognition_target_ready");
    SNOW_SHOT_PIN_PERF_MILESTONE("window.context_menu_ready");
    SNOW_SHOT_PIN_PERF_MILESTONE("window.controls_ready");
    if (const auto source = std::exchange(m_initialTextDisplay, std::nullopt)) {
        if (m_recognitionSession != nullptr &&
            (m_recognitionSession->hasTextResult() ||
             m_textType == snow_shot::storage::PinnedTextType::TranslationResults))
            activateSelectedTextResults(*source);
        schedulePersistence();
    }
    scheduleAutomaticTextRecognition();
}

void ScreenshotPinnedWindow::scheduleAutomaticTextRecognition() {
    const auto eligible = [this, generation = m_presentationGeneration,
                           sourceRevision = m_persistenceSourceRevision] {
        return generation == m_presentationGeneration &&
               sourceRevision == m_persistenceSourceRevision && !m_closing &&
               m_automaticTextRecognition && !m_formattedTextAvailable && m_ocrSupported &&
               m_recognitionSession && m_recognition && !m_recognitionSession->hasTextResult() &&
               !m_recognitionSession->conversionModeActive();
    };
    if (!eligible())
        return;
    QTimer::singleShot(0, this, [this, eligible] {
        if (!eligible())
            return;
        requestMaterializedImage([this, eligible](bool succeeded) {
            if (succeeded && eligible()) {
                configureRecognitionTarget();
                if (eligible())
                    m_recognitionSession->prefetchText();
            }
        });
    });
}

void ScreenshotPinnedWindow::finishPresentation(bool succeeded, QImage image) {
    if (succeeded && isLiveWindow() && !m_livePresentationConnected) {
        QString error;
        succeeded = initializeLivePresentation(&error);
    }
    if (succeeded && isLiveWindow())
        updateLiveState();
    if (!succeeded) {
        cancelPendingEdit();
        m_sourcePinAvailable = false;
        m_attentionPending = false;
    } else if (m_attentionPending) {
        m_attentionPending = false;
        QTimer::singleShot(0, this, &ScreenshotPinnedWindow::shakeForAttention);
    }
    if (!succeeded && m_clickThroughActive) {
        shutdownClickThrough();
    }
    if (m_presentationCompletion) {
        auto completion = std::exchange(m_presentationCompletion, {});
        const QPointer<ScreenshotPinnedWindow> window(this);
        completion(succeeded, image);
        if (!window)
            return;
    }
    if (!succeeded && isLiveWindow() && !m_closing)
        QTimer::singleShot(0, this, &ScreenshotPinnedWindow::closeLiveWindow);
    if (succeeded) {
        persistNow();
    }
}

void ScreenshotPinnedWindow::ensureEditController() {
    // Headless auto-filtering also uses this controller without entering annotation.
    if (isLiveWindow() || animatedImage() || m_editController != nullptr || m_canvas == nullptr ||
        m_closing) {
        return;
    }

    m_editController =
        new ScreenshotPinnedEditController(*this, *m_canvas, *m_shortcutManager, this);
    connect(m_editController, &ScreenshotPinnedEditController::editModeChanged, this,
            [this](bool enabled) {
                if (enabled)
                    m_selectionPromptPending = false;
                if (m_recognitionContent != nullptr)
                    m_recognitionContent->setTextEditorEditingEnabled(enabled);
                synchronizeRectangularTextSelection();
                updateDrawingAction();
                m_automationRevision = snow_shot::presentation::nextAutomationRevision();
                synchronizeHiddenTextSelection();
                synchronizeTextAnnotations();
                synchronizeQuickTextAnnotationToolbar();
                updateControlsGeometry();
                updateOriginalImagePreviewVisibility();
            });
    connect(m_editController, &ScreenshotPinnedEditController::toolbarCreated, this,
            &ScreenshotPinnedWindow::configureEditToolbar);
    connect(m_editController, &ScreenshotPinnedEditController::automationAutoFilterStateChanged,
            this, &ScreenshotPinnedWindow::automationWorkflowStateChanged);

    if (m_recognitionSession != nullptr) {
        connect(m_editController, &ScreenshotPinnedEditController::textRecognitionRequested, this,
                [this]() {
                    updateTextType(snow_shot::storage::PinnedTextType::RecognitionResults);
                    m_translateAfterRecognition = false;
                    activateRecognitionMode(
                        static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text));
                });
        connect(m_editController, &ScreenshotPinnedEditController::tableRecognitionRequested, this,
                [this]() {
                    m_translateAfterRecognition = false;
                    activateRecognitionMode(
                        static_cast<int>(ScreenshotRecognitionSessionController::Mode::Table));
                });
        connect(m_editController, &ScreenshotPinnedEditController::qrRecognitionRequested, this,
                [this]() {
                    m_translateAfterRecognition = false;
                    activateRecognitionMode(
                        static_cast<int>(ScreenshotRecognitionSessionController::Mode::Qr));
                });
        connect(m_editController, &ScreenshotPinnedEditController::textTranslationRequested, this,
                [this] { activateTextTranslation(); });
    }

    updateRecognitionToolbarState();
    SNOW_SHOT_PIN_PERF_MILESTONE("window.edit_controller_created");
}

void ScreenshotPinnedWindow::configureEditToolbar(
    ScreenshotFloatingToolPaletteWindow* toolbarWindow) {
    pinned_platform::configurePinnedAuxiliary(toolbarWindow);
    if (toolbarWindow == nullptr || toolbarWindow->palette() == nullptr) {
        return;
    }
    toolbarWindow->installEventFilter(this);

    ScreenshotToolPalette* toolbar = toolbarWindow->palette();
    connect(toolbar, &ScreenshotToolPalette::quickSaveRequested, this,
            &ScreenshotPinnedWindow::quickSave);
    connect(toolbar, &ScreenshotToolPalette::airDropRequested, this,
            &ScreenshotPinnedWindow::airDropContent);
    connect(toolbar, &ScreenshotToolPalette::printRequested, this,
            &ScreenshotPinnedWindow::printContent);
    toolbar->setCloudUploadBusy(m_cloudUploadPreparing || m_cloudUploadJob);
    connect(toolbar, &ScreenshotToolPalette::cloudUploadRequested, this,
            &ScreenshotPinnedWindow::uploadToCloud);
    connect(toolbar, &ScreenshotToolPalette::saveRequested, this,
            &ScreenshotPinnedWindow::saveAsFile);
    connect(toolbar, &ScreenshotToolPalette::imageEditingRequested, this,
            &ScreenshotPinnedWindow::openImageOutputInEditor);
    connect(toolbar, &ScreenshotToolPalette::copyRequested, this,
            [this] { copyEditToolbarContent(); });

    connect(toolbar, &ScreenshotToolPalette::confirmRequested, this,
            &ScreenshotPinnedWindow::confirmEdit);

    if (m_recognitionSession == nullptr) {
        return;
    }

    connect(toolbar, &ScreenshotToolPalette::markdownRequested, this, [this]() {
        m_translateAfterRecognition = false;
        activateRecognitionMode(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Markdown));
    });
    connect(toolbar, &ScreenshotToolPalette::latexRequested, this, [this]() {
        m_translateAfterRecognition = false;
        activateRecognitionMode(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Latex));
    });
    connect(toolbar, &ScreenshotToolPalette::htmlRequested, this, [this]() {
        m_translateAfterRecognition = false;
        activateRecognitionMode(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Html));
    });
    connect(toolbar, &ScreenshotToolPalette::recognitionModelChanged, this,
            [this](const QString& selection) {
                if (m_recognitionSession != nullptr)
                    m_recognitionSession->setRecognitionModel(selection);
            });

    connect(toolbar, &ScreenshotToolPalette::showOriginalImageRequested, this, [this](bool show) {
        if (m_recognitionSession != nullptr) {
            m_recognitionSession->setShowOriginalImage(show);
        }
    });
    connect(toolbar, &ScreenshotToolPalette::textEditRequested, this,
            &ScreenshotPinnedWindow::handleTextEditingRequested);
    connect(toolbar, &ScreenshotToolPalette::textTranslateRequested, this,
            &ScreenshotPinnedWindow::handleTextTranslationRequested);
    connect(toolbar, &ScreenshotToolPalette::textResetRequested, this,
            &ScreenshotPinnedWindow::handleTextResetRequested);
    connect(toolbar, &ScreenshotToolPalette::textSettingsRequested, this,
            &ScreenshotPinnedWindow::handleTextSettingsRequested);
    connect(toolbar, &ScreenshotToolPalette::textFormattingRequested, this,
            &ScreenshotPinnedWindow::handleTextFormattingRequested);
    connect(toolbar, &ScreenshotToolPalette::textPunctuationRequested, this,
            &ScreenshotPinnedWindow::handleTextPunctuationRequested);
    connect(toolbar, &ScreenshotToolPalette::textRecognitionModelRequested, this,
            [this](const QString& value, bool translate) {
                if (m_recognitionSession)
                    m_recognitionSession->applyTextRecognitionModel(value, translate);
            });
    connect(toolbar, &ScreenshotToolPalette::textTargetLanguageRequested, this,
            [this](const QString& language) {
                if (m_recognitionSession != nullptr)
                    m_recognitionSession->applyTextTargetLanguage(language);
            });
    connect(toolbar, &ScreenshotToolPalette::textTranslationServicesRequested, this, [this] {
        if (m_recognitionSession != nullptr)
            m_recognitionSession->requestTextTranslationServices();
    });
    connect(toolbar, &ScreenshotToolPalette::textTranslationServiceRequested, this,
            [this](const QString& service) {
                if (m_recognitionSession != nullptr)
                    m_recognitionSession->applyTextTranslationService(service);
            });
    connect(toolbar, &ScreenshotToolPalette::tableMergeRequested, this,
            &ScreenshotPinnedWindow::handleTableMergeRequested);
    connect(toolbar, &ScreenshotToolPalette::tableSplitRequested, this,
            &ScreenshotPinnedWindow::handleTableSplitRequested);
    connect(toolbar, &ScreenshotToolPalette::tableResetRequested, this,
            &ScreenshotPinnedWindow::handleTableResetRequested);
    connect(toolbar, &ScreenshotToolPalette::documentRequested, this, [this] {
        m_translateAfterRecognition = false;
        activateRecognitionMode(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Document));
    });
    connect(toolbar, &ScreenshotToolPalette::openDocumentFileRequested, this, [this] {
        const QPointer<ScreenshotPinnedWindow> lifetime(this);
        if (m_recognitionSession)
            static_cast<void>(m_recognitionSession->openDocumentFile([this, lifetime] {
                if (lifetime)
                    deactivateRecognition();
            }));
    });
    connect(toolbar, &ScreenshotToolPalette::openSpreadsheetFileRequested, this, [this] {
        const QPointer<ScreenshotPinnedWindow> lifetime(this);
        if (m_recognitionSession && m_recognitionSession->openSpreadsheetFile() && lifetime)
            deactivateRecognition();
    });

    updateRecognitionToolbarState();
}

bool ScreenshotPinnedWindow::restoreWindowInput() {
    if (m_clickThroughActive && !setClickThroughMode(false))
        return false;
    exitHideToTop();
    return !m_closing;
}

bool ScreenshotPinnedWindow::canEnterEditMode() const {
    return m_staticEditingEnabled && m_presented && !m_closing && !isLiveWindow() &&
           !animatedImage() && m_canvas;
}

void ScreenshotPinnedWindow::exitEditingForDisplayMode(bool* deferredExit) {
    if (deferredExit) {
        *deferredExit = true;
        return;
    }
    deactivateRecognition();
    setEditMode(false);
}

bool ScreenshotPinnedWindow::editModeActive() const {
    return m_editController && m_editController->editMode();
}

bool ScreenshotPinnedWindow::editModeRequested() const {
    if (m_pendingEdit == PendingEdit::Confirm)
        return false;
    return m_pendingEdit != PendingEdit::None || editModeActive();
}

void ScreenshotPinnedWindow::updateDrawingAction() {
    if (!m_drawingAction)
        return;
    const QSignalBlocker blocker(m_drawingAction);
    m_drawingAction->setEnabled(canEnterEditMode());
    m_drawingAction->setChecked(editModeRequested());
}

void ScreenshotPinnedWindow::cancelPendingEdit() {
    ++m_editRequestRevision;
    m_afterEditExpansion = {};
    m_pendingEdit = PendingEdit::None;
    updateDrawingAction();
}

bool ScreenshotPinnedWindow::toggleEditMode() {
    return setEditMode(!editModeRequested()) != EditResult::Unavailable;
}

void ScreenshotPinnedWindow::confirmEdit() {
    // The palette owns the button currently delivering this click. Retire it after dispatch.
    m_pendingEdit = PendingEdit::Confirm;
    const auto revision = ++m_editRequestRevision;
    updateDrawingAction();
    QTimer::singleShot(0, this, [this, revision] {
        if (revision == m_editRequestRevision && m_pendingEdit == PendingEdit::Confirm)
            setEditMode(false);
    });
    deactivateRecognition();
}

ScreenshotPinnedWindow::EditResult ScreenshotPinnedWindow::setEditMode(bool enabled,
                                                                       Transition transition) {
    if (enabled && !canEnterEditMode()) {
        cancelPendingEdit();
        return EditResult::Unavailable;
    }
    std::function<void()> afterExpansion;
    if (enabled && m_pendingEdit == PendingEdit::Expansion) {
        if (m_geometryAnimating && transition == Transition::Animated)
            return EditResult::PendingExpansion;
        afterExpansion = std::move(m_afterEditExpansion);
    }
    if (m_pendingEdit != PendingEdit::None || enabled != editModeActive())
        cancelPendingEdit();
    if (enabled && m_selectionGeometryActive && m_selectionController)
        m_selectionController->endGeometry(false);
    if (enabled == editModeActive())
        return EditResult::Applied;

    resetPinnedGestures();
    if (enabled) {
        cancelCropInteraction();
        if (!restoreWindowInput())
            return EditResult::Unavailable;
        static_cast<void>(finishNativeGeometryInteraction());
        finishWindowMove();
        clearWindowDragCursor();
        if (m_thumbnailMode || m_geometryAnimating) {
            if (!setThumbnailMode(false, transition))
                return EditResult::Unavailable;
            if (m_geometryAnimating) {
                m_pendingEdit = PendingEdit::Expansion;
                updateDrawingAction();
                return EditResult::PendingExpansion;
            }
        }
        ensureEditController();
    }
    if (m_closing || !m_editController)
        return EditResult::Unavailable;
    const QPointer<ScreenshotPinnedWindow> lifetime(this);
    m_editController->applyEditMode(enabled);
    if (!lifetime || m_closing)
        return EditResult::Unavailable;
    if (enabled && m_ocrMode && editModeActive()) {
        m_editController->syncCanvasInteractionState();
        if (m_recognitionContent)
            m_recognitionContent->setFocus(Qt::OtherFocusReason);
        updateRecognitionToolbarState();
    }
    updateControlsGeometry();
    refreshContextMenu();
    if (!enabled)
        updateWindowDragCursor(mapFromGlobal(QCursor::pos()));
    if (afterExpansion && editModeActive())
        afterExpansion();
    return lifetime && enabled == editModeActive() ? EditResult::Applied : EditResult::Unavailable;
}

void ScreenshotPinnedWindow::updateRecognitionContentGeometry() {
    updateColorSwatchControls();
    if (m_recognitionContent == nullptr || m_canvas == nullptr) {
        return;
    }
    const QRect viewportRect = ScreenshotPinnedGeometryMapping::innerWidgetRect(contentViewRect());
    if (viewportRect.isEmpty()) {
        m_recognitionEmptyViewportVisibility =
            m_recognitionEmptyViewportVisibility.value_or(false) ||
            !m_recognitionContent->isHidden();
        m_recognitionContent->hide();
        return;
    }
    // Recognition's integer child viewport stays inside the exact fractional content bounds.
    // Project its own rectangle through the full-origin camera to retain image/text alignment.
    const QRectF viewport =
        m_canvas->canvasToViewTransform().inverted().mapRect(QRectF(viewportRect));
    static_cast<void>(m_recognitionContent->updateSelectionGeometry(viewportRect, viewport));
    if (m_recognitionEmptyViewportVisibility) {
        if (*m_recognitionEmptyViewportVisibility &&
            (m_ocrMode || m_hiddenTextSelection ||
             (m_recognitionSession != nullptr && m_recognitionSession->active())))
            m_recognitionContent->show();
        m_recognitionEmptyViewportVisibility.reset();
    }
    m_recognitionContent->refreshOriginalImagePreview();
    // Changing the crop can expose output without another translation update.
    scheduleRectangularSelectionPrompt();
    updateBorderOutline();
}

void ScreenshotPinnedWindow::updateOriginalImagePreviewVisibility() {
    if (m_recognitionContent != nullptr) {
        const auto* toolbar =
            m_editController != nullptr ? m_editController->toolbarWindow() : nullptr;
        m_recognitionContent->setOriginalImagePreviewSuppressed(
            m_auxiliaryWindowInteractionActive || m_printPending || m_airDropPending ||
            toolbar == nullptr || !toolbar->isVisible());
    }
}

void ScreenshotPinnedWindow::beginAuxiliaryWindowInteraction() {
    m_auxiliaryWindowInteractionActive = true;
    updateOriginalImagePreviewVisibility();
    if (m_editController != nullptr) {
        m_editController->beginNativeWindowInteraction();
    }
}

void ScreenshotPinnedWindow::endAuxiliaryWindowInteraction() {
    if (!m_auxiliaryWindowInteractionActive) {
        return;
    }
    m_auxiliaryWindowInteractionActive = false;
    if (!m_closing) {
        updateCanvasViewport();
    }
    if (m_editController != nullptr) {
        m_editController->endNativeWindowInteraction();
    }
    if (m_recognitionContent != nullptr) {
        updateOriginalImagePreviewVisibility();
        m_recognitionContent->refreshOriginalImagePreview();
    }
}

bool ScreenshotPinnedWindow::activateRecognitionMode(int mode,
                                                     std::optional<Transition> openToolbar) {
    if (m_closing || isLiveWindow() || animatedImage() ||
        !snow_shot::app::editionRecognitionModeAvailable(mode))
        return false;
    cancelCropInteraction();
    // An explicit OCR interaction restores the pin even when its provider is unavailable.
    if (!restoreWindowInput() || !m_recognitionSession)
        return false;
    ensureRecognitionProviders();
    if (!recognitionModeAvailable(mode))
        return false;
    m_automationRecognition = false;
    if (openToolbar) {
        const auto edit = setEditMode(true, *openToolbar);
        if (edit == EditResult::Unavailable)
            return false;
        if (edit == EditResult::PendingExpansion) {
            m_afterEditExpansion = [this, mode] {
                activateRecognitionMode(mode, Transition::Animated);
            };
            return true;
        }
    }
    if (m_originalImage.isNull()) {
        const QPointer<ScreenshotRecognitionSessionController> session(m_recognitionSession.get());
        requestMaterializedImage([this, mode, openToolbar, session,
                                  editRevision = m_editRequestRevision](bool succeeded) {
            if (!session || session != m_recognitionSession.get() || m_closing ||
                (openToolbar && editRevision != m_editRequestRevision))
                return;
            if (succeeded) {
                activateRecognitionMode(mode, openToolbar);
            } else {
                showPinnedRecognitionMessage(
                    this, translatePinnedText("The pinned image could not be prepared"), true);
            }
        });
        return true;
    }
    configureRecognitionTarget();
    if (m_editController != nullptr && m_editController->editMode()) {
        m_editController->prepareRecognitionToolActivation();
    }
    const QPointer<ScreenshotPinnedWindow> lifetime(this);
    m_recognitionSession->activate(static_cast<ScreenshotRecognitionSessionController::Mode>(mode));
    if (!lifetime || m_closing)
        return false;
    refreshContextMenu();
    schedulePersistence();
    return true;
}

void ScreenshotPinnedWindow::initializeTextType(const Config& config) {
    using snow_shot::storage::PinnedTextType;
    m_initialTextDisplay.reset();
    if (config.restorePersistentState ? config.persistedRecognitionVisible
                                      : config.recognitionVisible)
        m_initialTextDisplay =
            config.restorePersistentState ? TextDisplaySource::Restore : TextDisplaySource::Capture;
    const bool translated = config.restorePersistentState ? config.persistedTranslationVisible
                                                          : config.translationVisible;
    m_textType = config.restorePersistentState && config.persistedTextType
                     ? *config.persistedTextType
                     : (translated ? PinnedTextType::TranslationResults
                                   : PinnedTextType::RecognitionResults);
    if (!snow_shot::app::edition::textTranslation)
        m_textType = PinnedTextType::RecognitionResults;
    m_translateAfterRecognition = false;
    m_preferCachedTranslation = false;
}

void ScreenshotPinnedWindow::updateTextType(snow_shot::storage::PinnedTextType type) {
    if (m_textType != type) {
        m_textType = type;
        notifyBatchClipboardTextChanged();
    }
}

void ScreenshotPinnedWindow::setTextType(snow_shot::storage::PinnedTextType type) {
    if (type == snow_shot::storage::PinnedTextType::TranslationResults &&
        !snow_shot::app::edition::textTranslation)
        return;
    updateTextType(type);
    m_translateAfterRecognition = false;
    activateSelectedTextResults();
}

void ScreenshotPinnedWindow::activateSelectedTextResults(TextDisplaySource source) {
    m_initialTextDisplay.reset();
    const snow_shot::storage::PinToScreenSettings settings;
    m_selectionPromptPending =
        (source == TextDisplaySource::User || source == TextDisplaySource::Capture) &&
        !editModeActive() && settings.rectangularTextSelectionWhenDisplayed() &&
        !settings.rectangularTextSelectionPromptShown();
    m_translateAfterRecognition =
        m_textType == snow_shot::storage::PinnedTextType::TranslationResults;
    m_preferCachedTranslation =
        m_translateAfterRecognition &&
        (source == TextDisplaySource::Capture || source == TextDisplaySource::Restore);
    if (!activateRecognitionMode(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text), std::nullopt))
        m_selectionPromptPending = false;
    completePendingTextTranslation();
    refreshContextMenu();
    schedulePersistence();
}

void ScreenshotPinnedWindow::completePendingTextTranslation() {
    if (!m_translateAfterRecognition || m_recognitionSession == nullptr ||
        !m_recognitionSession->active() ||
        m_recognitionSession->mode() != ScreenshotRecognitionSessionController::Mode::Text ||
        !m_recognitionSession->hasTextResult())
        return;
    m_translateAfterRecognition = false;
    if (!m_preferCachedTranslation || !m_recognitionSession->activateCachedTextTranslation())
        m_recognitionSession->beginTextTranslation();
}

void ScreenshotPinnedWindow::scheduleRectangularSelectionPrompt() {
    // Let the text layer finish updating and the pointer handler release its grab.
    if (m_selectionPromptPending && m_recognitionContent &&
        !textSelectionInProgress(*m_recognitionContent))
        QTimer::singleShot(0, this, &ScreenshotPinnedWindow::showRectangularSelectionPrompt);
}

void ScreenshotPinnedWindow::showRectangularSelectionPrompt() {
    using adqt::widgets::AdModal;
    using snow_shot::storage::ConfigurationStore;
    using snow_shot::storage::PinToScreenSettings;
    if (!m_selectionPromptPending || m_closing || !m_presented || !isVisible() ||
        m_surface.platform()->isMinimized() || editModeActive() || !m_ocrMode ||
        !m_recognitionSession || !m_recognitionContent)
        return;
    // A drag may have started since scheduling. Opening the modal would cancel it.
    if (textSelectionInProgress(*m_recognitionContent))
        return;
    const PinToScreenSettings settings;
    auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    if (settings.rectangularTextSelectionPromptShown() ||
        !settings.rectangularTextSelectionWhenDisplayed() || !store.isWritable()) {
        m_selectionPromptPending = false;
        return;
    }
    const bool translated = m_textType == snow_shot::storage::PinnedTextType::TranslationResults;
    if ((translated && !m_recognitionSession->originalImageTranslationActive()) ||
        !m_recognitionContent->hasBoxSelectableText(translated))
        return;
    if (primaryDragForcesMove(store)) {
        m_selectionPromptPending = false;
        return;
    }
    // Claim first use before a native modal can dispatch another pin's queued callback.
    if (store.writesSuspended() || !settings.markRectangularTextSelectionPromptShown())
        return;
    m_selectionPromptPending = false;
    auto* modal = snow_shot::presentation::modal_window::createConfirmation(this, this);
    m_selectionPrompt = modal;
    modal->setObjectName(QStringLiteral("screenshotPinnedRectangularSelectionPrompt"));
    modal->setClosePolicy(AdModal::ClosePolicy::Manual);
    refreshRectangularSelectionPrompt();
    const auto disableSelection = [modal, &store] {
        if (!modal->isOpen())
            return;
        if (primaryDragForcesMove(store)) {
            modal->close();
            return;
        }
        // The settings change closes the prompt for both local and synced updates.
        if (!store.writesSuspended() &&
            PinToScreenSettings().setRectangularTextSelectionWhenDisplayed(false))
            return;
        // Only temporary suspension guarantees a retry through writesResumed.
        modal->setAcceptButtonBusy(store.writesSuspended());
    };
    connect(modal, &AdModal::closeRequested, modal,
            [modal, disableSelection](AdModal::CloseReason reason) {
                if (reason == AdModal::CloseReason::OkAction)
                    disableSelection();
                else
                    modal->reject();
            });
    connect(&store, &ConfigurationStore::writesResumed, modal, [modal, disableSelection] {
        if (modal->acceptButtonBusy())
            disableSelection();
    });
    modal->open();
}

void ScreenshotPinnedWindow::refreshRectangularSelectionPrompt() {
    if (!m_selectionPrompt)
        return;
    using namespace snow_shot::mouse;
    const auto& store = snow_shot::storage::ApplicationStorage::instance().configuration();
    if (primaryDragForcesMove(store)) {
        m_selectionPrompt->close();
        return;
    }
    const auto bindings = store.mouseBindings();
    const bool movesWindow =
        bindings.match(Category::Pinned, {Kind::Drag, Qt::LeftButton}) == Action::Move;
    const auto binding = bindings.get(Action::ForceMove);
    QString description;
    if (!movesWindow) {
        description = tr("“Show text” is active. Turn off rectangular text selection to use your "
                         "configured mouse actions in blank areas?");
        if (binding.kind != Kind::None)
            description +=
                QStringLiteral("\n\n") +
                tr("You can use %1 to force the window to move").arg(bindingLabel(binding));
    } else if (binding.kind == Kind::None) {
        description = tr("“Show text” is currently active. By default, dragging from a blank area "
                         "selects text within a rectangle. Would you prefer to move the window by "
                         "dragging from a blank area instead?");
    } else {
        description = tr("“Show text” is currently active. By default, dragging from a blank area "
                         "selects text within a rectangle. You can use %1 to force the window to "
                         "move. Would you prefer to move the window by dragging from a blank area "
                         "instead?")
                          .arg(bindingLabel(binding));
    }
    const QString disable =
        movesWindow ? tr("Drag to move the window") : tr("Disable rectangular text selection");
    const QString select = movesWindow ? tr("Drag to select text in a rectangle")
                                       : tr("Keep rectangular text selection");
    m_selectionPrompt->setWindowTitle(tr("Disable dragging to select text in a rectangle"));
    m_selectionPrompt->setText(description);
    m_selectionPrompt->setAcceptText(disable);
    m_selectionPrompt->setRejectText(select);
    m_selectionPrompt->setPreferredWidth(
        std::max(520, fontMetrics().horizontalAdvance(disable + select) + 136));
}

void ScreenshotPinnedWindow::copyRecognizedText() {
    if (!m_recognitionSession)
        return;
    using Result = ScreenshotRecognitionSessionController::FullTextResult;
    const auto result = m_textType == snow_shot::storage::PinnedTextType::TranslationResults
                            ? Result::Translation
                            : Result::Recognition;
    const QPointer<ScreenshotPinnedWindow> self(this);
    const auto sourceRevision = m_persistenceSourceRevision;
    const auto publication = beginCopyRequest();
    if (!self || m_closing || !m_recognitionSession)
        return;
    configureRecognitionTarget();
    if (self && !m_closing && m_recognitionSession &&
        sourceRevision == m_persistenceSourceRevision && m_copyPublicationId == publication)
        m_recognitionSession->copyFullTextToClipboard(result, publication);
}

void ScreenshotPinnedWindow::toggleTextRecognitionResults() {
    if (!recognitionModeAvailable(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text))) {
        return;
    }
    if (m_recognitionSession != nullptr && m_recognitionSession->active() &&
        m_recognitionSession->mode() == ScreenshotRecognitionSessionController::Mode::Text) {
        deactivateRecognition();
    } else {
        activateSelectedTextResults();
    }
}

void ScreenshotPinnedWindow::ensureRecognitionProviders() {
    if (isLiveWindow() || !m_recognitionProvider ||
        (m_recognition != nullptr
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
         && m_qrRecognition != nullptr
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
         && m_tableRecognition != nullptr
#endif
         )) {
        return;
    }
    const ScreenshotPinnedRecognitionProviders providers = m_recognitionProvider();
    if (m_recognition == nullptr) {
        m_recognition = providers.recognition;
    }
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    if (m_qrRecognition == nullptr) {
        m_qrRecognition = providers.qrRecognition;
    }
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (m_tableRecognition == nullptr) {
        m_tableRecognition = providers.tableRecognition;
    }
#endif
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->setProviders(m_recognition,
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
                                           m_qrRecognition,
#else
                                           nullptr,
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
                                           m_tableRecognition
#else
                                           nullptr
#endif
        );
    }
    updateRecognitionToolbarState();
}

void ScreenshotPinnedWindow::deactivateRecognition() {
    m_initialTextDisplay.reset();
    m_selectionPromptPending = false;
    m_translateAfterRecognition = false;
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->deactivate();
    }
    m_ocrMode = false;
    refreshContextMenu();
    schedulePersistence();
}

bool ScreenshotPinnedWindow::recognitionModeAvailable(int mode) const {
    if (isLiveWindow())
        return false;
    if (animatedImage())
        return false;
    if (!snow_shot::app::editionRecognitionModeAvailable(mode))
        return false;
    const auto results = m_recognitionTargetReady && m_recognitionSession != nullptr
                             ? m_recognitionSession->cachedRecognitionResults()
                             : m_recognitionResults;
    const bool hasCacheKey = !results.key.isEmpty();
    switch (static_cast<ScreenshotRecognitionSessionController::Mode>(mode)) {
    case ScreenshotRecognitionSessionController::Mode::Latex:
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
        return !results.latexEntries.isEmpty() || (results.latex && results.latex->succeeded()) ||
               (m_ocrSupported && m_tableRecognition != nullptr);
#else
        return false;
#endif
    case ScreenshotRecognitionSessionController::Mode::Markdown:
    case ScreenshotRecognitionSessionController::Mode::Html:
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
        return !results.conversions.isEmpty() || (m_ocrSupported && m_tableRecognition != nullptr);
#else
        return false;
#endif
    case ScreenshotRecognitionSessionController::Mode::Text:
        return m_formattedTextAvailable ||
               (hasCacheKey && results.text.has_value() && results.text->error.isEmpty() &&
                results.text->presentation != nullptr) ||
               (m_ocrSupported && m_recognition != nullptr);
    case ScreenshotRecognitionSessionController::Mode::Document:
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
        return (hasCacheKey && results.document) || (m_ocrSupported && m_tableRecognition);
#else
        return false;
#endif
    case ScreenshotRecognitionSessionController::Mode::Table:
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
        return (hasCacheKey && (!results.tableEntries.isEmpty() ||
                                (results.table.has_value() && results.table->succeeded()))) ||
               (m_ocrSupported && m_tableRecognition != nullptr);
#else
        return false;
#endif
    case ScreenshotRecognitionSessionController::Mode::Qr:
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        return (hasCacheKey && results.qr.has_value() && results.qr->error.isEmpty() &&
                !results.qr->contents.isEmpty()) ||
               (m_ocrSupported && m_qrRecognition != nullptr);
#else
        return false;
#endif
    }
    return false;
}

void ScreenshotPinnedWindow::updateRecognitionToolbarState() {
    if (m_recognitionSession == nullptr || m_editController == nullptr ||
        m_editController->toolbarWindow() == nullptr) {
        return;
    }
    if (ScreenshotToolPalette* toolbar = m_editController->toolbarWindow()->palette()) {
        toolbar->setOcrEnabled(recognitionModeAvailable(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text)));
        toolbar->setTableEnabled(recognitionModeAvailable(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Table)));
        toolbar->setQrEnabled(recognitionModeAvailable(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Qr)));
        toolbar->setLatexState(
            recognitionModeAvailable(
                static_cast<int>(ScreenshotRecognitionSessionController::Mode::Latex)),
            m_recognitionSession->busy(ScreenshotRecognitionSessionController::Mode::Latex));
        toolbar->setImageConversionEnabled(recognitionModeAvailable(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Markdown)));
        toolbar->setImageConversionBusy(
            m_recognitionSession->busy(ScreenshotRecognitionSessionController::Mode::Markdown),
            m_recognitionSession->busy(ScreenshotRecognitionSessionController::Mode::Html));
        toolbar->setOcrBusy(
            m_recognitionSession->busy(ScreenshotRecognitionSessionController::Mode::Text));
        toolbar->setTableBusy(
            m_recognitionSession->busy(ScreenshotRecognitionSessionController::Mode::Table));
        toolbar->setQrBusy(
            m_recognitionSession->busy(ScreenshotRecognitionSessionController::Mode::Qr));
        m_recognitionSession->synchronizeUiState();
    }
}

void ScreenshotPinnedWindow::handleTextEditingRequested() {
    const QPointer<ScreenshotPinnedWindow> lifetime(this);
    if (m_recognitionSession == nullptr || !m_recognitionSession->translating() ||
        m_formattedTextAvailable) {
        m_translateAfterRecognition = false;
        updateTextType(snow_shot::storage::PinnedTextType::RecognitionResults);
    }
    if (lifetime && m_recognitionSession != nullptr)
        m_recognitionSession->toggleTextEditing();
}

void ScreenshotPinnedWindow::handleTextTranslationRequested() {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (m_recognitionSession != nullptr) {
        if (m_recognitionSession->translating()) {
            updateTextType(snow_shot::storage::PinnedTextType::RecognitionResults);
            m_translateAfterRecognition = false;
            m_recognitionSession->endTextTranslation();
        } else {
            updateTextType(snow_shot::storage::PinnedTextType::TranslationResults);
            m_recognitionSession->beginTextTranslation();
        }
    }
#endif
}

void ScreenshotPinnedWindow::handleTextResetRequested() {
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->resetTextEditing();
    }
}

void ScreenshotPinnedWindow::handleTextSettingsRequested() {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->openTranslationSettings();
    }
#endif
}

void ScreenshotPinnedWindow::handleTextFormattingRequested(const QString& value) {
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->applyTextFormatting(value);
    }
}

void ScreenshotPinnedWindow::handleTextPunctuationRequested(const QString& value) {
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->applyTextPunctuation(value);
    }
}

void ScreenshotPinnedWindow::handleTableMergeRequested() {
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->mergeTableSelection();
    }
}

void ScreenshotPinnedWindow::handleTableSplitRequested() {
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->splitTableSelection();
    }
}

void ScreenshotPinnedWindow::handleTableResetRequested() {
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->resetTable();
    }
}

void ScreenshotPinnedWindow::stopRecognition() {
    m_selectionPromptPending = false;
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->invalidate();
    }
}

void ScreenshotPinnedWindow::configureRecognitionSession() {
    if (m_recognitionSession != nullptr) {
        m_recognitionSession->invalidate();
        m_recognitionSession.reset();
    }
    if (m_recognitionContent != nullptr) {
        delete m_recognitionContent;
        m_recognitionContent = nullptr;
    }
    if (isLiveWindow() || animatedImage())
        return;
    m_recognitionSession = std::make_unique<ScreenshotRecognitionSessionController>(
        m_recognition,
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        m_qrRecognition,
#else
        nullptr,
#endif
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                    \
    SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        m_tableRecognition,
#else
        nullptr,
#endif
        ScreenshotRecognitionSessionActions{
            [this]() { return ensureRecognitionContent(); },
            [this](std::shared_ptr<ScreenshotOcrPresentation> presentation) {
                m_ocrReady = presentation != nullptr;
                m_originalOcrPresentation = std::move(presentation);
                updateOcrPresentation();
            },
            [](std::shared_ptr<ScreenshotOcrPresentation> presentation) { Q_UNUSED(presentation); },
            [this](std::shared_ptr<QTextDocument> document) {
                if (m_recognitionContent != nullptr) {
                    m_recognitionContent->showFormattedText(std::move(document));
                }
            },
            [this]() {
                if (m_screenshotRenderer != nullptr) {
                    m_screenshotRenderer->clearOcrPresentation();
                }
                m_originalOcrPresentation.reset();
            },
            [this](bool active) {
                const bool wasHiddenSelection = m_hiddenTextSelection;
                m_ocrMode = active;
                if (active &&
                    (m_interactionResizeHandle || (m_mouseStroke && m_mouseStroke->resizeHandle)))
                    cancelMouseOperation();
                if (!active || m_recognitionSession->mode() !=
                                   ScreenshotRecognitionSessionController::Mode::Text)
                    m_selectionPromptPending = false;
                if (m_windowSelected && m_selectionController)
                    m_selectionController->refreshResizeAvailability();
                if (active) {
                    m_hiddenTextSelection = false;
                    if (m_recognitionSession->mode() !=
                            ScreenshotRecognitionSessionController::Mode::Text &&
                        m_displayOcrPresentation != nullptr) {
                        m_displayOcrPresentation->clearTextSelection();
                    }
                }
                if (m_canvas != nullptr) {
                    m_canvas->setCanvasContentVisible(!active);
                    if (m_editController != nullptr) {
                        m_editController->syncCanvasInteractionState();
                    } else {
                        m_canvas->setInteractionEnabled(false);
                    }
                    if (active && !wasHiddenSelection) {
                        m_canvas->setFocus(Qt::OtherFocusReason);
                    } else {
                        m_canvas->clearCursorForLayer(SnowCanvasCursorLayer::Host);
                    }
                }
                if (m_recognitionContent != nullptr) {
                    if (active) {
                        m_recognitionContent->show();
                        updateRecognitionContentGeometry();
                        m_recognitionContent->setFocus(Qt::OtherFocusReason);
                    }
                }
                updateBorderOutline();
                synchronizeHiddenTextSelection();
                updateWindowDragCursor(localCursorPosition());
                updateControlsGeometry();
                schedulePersistence();
            },
            [this](int mode) {
                if (ScreenshotPinnedEditController* controller = m_editController) {
                    if (ScreenshotToolPaletteHost* host = controller->toolbarHost()) {
                        if (mode ==
                            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text)) {
                            host->setActiveTool(m_translateAfterRecognition ||
                                                        m_recognitionSession->translating()
                                                    ? ScreenshotToolPalette::Tool::TextTranslation
                                                    : ScreenshotToolPalette::Tool::Ocr);
                        } else if (mode == 6) {
                            host->setActiveTool(ScreenshotToolPalette::Tool::Document);
                        } else if (mode ==
                                   static_cast<int>(
                                       ScreenshotRecognitionSessionController::Mode::Table)) {
                            host->setActiveTool(ScreenshotToolPalette::Tool::Table);
                        } else if (mode == static_cast<int>(
                                               ScreenshotRecognitionSessionController::Mode::Qr)) {
                            host->setActiveTool(ScreenshotToolPalette::Tool::Qr);
                        } else if (mode ==
                                   static_cast<int>(
                                       ScreenshotRecognitionSessionController::Mode::Markdown)) {
                            host->setActiveTool(ScreenshotToolPalette::Tool::Markdown);
                        } else if (mode ==
                                   static_cast<int>(
                                       ScreenshotRecognitionSessionController::Mode::Html)) {
                            host->setActiveTool(ScreenshotToolPalette::Tool::Html);
                        } else if (mode ==
                                   static_cast<int>(
                                       ScreenshotRecognitionSessionController::Mode::Latex)) {
                            host->setActiveTool(ScreenshotToolPalette::Tool::Latex);
                        } else if (controller->editMode()) {
                            controller->recognitionDeactivated();
                        } else {
                            host->clearActiveTool();
                        }
                    }
                }
            },
            [this](bool available, bool editing, bool canUndo, bool canRedo) {
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (ScreenshotToolPalette* toolbar =
                            m_editController->toolbarWindow()->palette()) {
                        toolbar->setTextEditingState(available, editing, canUndo, canRedo);
                    }
                }
            },
            [this](bool available, bool translating, bool streaming, bool canUndo, bool canRedo,
                   bool canReset, bool originalImage) {
                if (available && translating &&
                    m_textType != snow_shot::storage::PinnedTextType::TranslationResults) {
                    updateTextType(snow_shot::storage::PinnedTextType::TranslationResults);
                    refreshContextMenu();
                    schedulePersistence();
                }
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (ScreenshotToolPalette* toolbar =
                            m_editController->toolbarWindow()->palette()) {
                        toolbar->setTextTranslationState(available, translating, streaming, canUndo,
                                                         canRedo, canReset, originalImage);
                    }
                }
            },
            [this](bool available, bool canUndo, bool canRedo, bool canMerge, bool canSplit,
                   bool canReset) {
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (ScreenshotToolPalette* toolbar =
                            m_editController->toolbarWindow()->palette()) {
                        toolbar->setTableEditingState(available, canUndo, canRedo, canMerge,
                                                      canSplit, canReset);
                    }
                }
            },
            [this](bool textBusy, bool tableBusy, bool qrBusy) {
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (ScreenshotToolPalette* toolbar =
                            m_editController->toolbarWindow()->palette()) {
                        toolbar->setOcrBusy(textBusy);
                        toolbar->setTableBusy(tableBusy);
                        toolbar->setQrBusy(qrBusy);
                        toolbar->setLatexState(
                            recognitionModeAvailable(static_cast<int>(
                                ScreenshotRecognitionSessionController::Mode::Latex)),
                            m_recognitionSession &&
                                m_recognitionSession->busy(
                                    ScreenshotRecognitionSessionController::Mode::Latex));
                    }
                }
                refreshContextMenu();
            },
            [this]() {
                ScreenshotMessageService::destroyFor(this,
                                                     QString::fromLatin1(kRecognitionMessageKey));
            },
            [this](const QString& message, bool error) {
                // A failed unit can leave other translated lines visible and selectable.
                if (error && m_selectionPromptPending &&
                    (!m_recognitionContent || !m_recognitionContent->hasBoxSelectableText(true)))
                    m_selectionPromptPending = false;
                showPinnedRecognitionMessage(this, message, error);
            },
            [this]() -> QWidget* { return this; },
            [this](const QString& formatting, const QString& punctuation) {
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (ScreenshotToolPalette* toolbar =
                            m_editController->toolbarWindow()->palette()) {
                        toolbar->setTextTransformSelections(formatting, punctuation);
                    }
                }
            },
            [this](const QString& message) {
                ScreenshotMessageService::loadingFor(
                    this, QString::fromLatin1(kModelDownloadMessageKey), message);
            },
            [this](const QString& message) {
                ScreenshotMessageService::loadingFor(
                    this, QString::fromLatin1(kRecognitionMessageKey), message);
            },
            [this]() {
                ScreenshotMessageService::destroyFor(this,
                                                     QString::fromLatin1(kModelDownloadMessageKey));
            },
            [this]() {
                const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
                return theme.colorBgContainer.isValid() ? theme.colorBgContainer
                                                        : QColor(Qt::white);
            },
            [this](ScreenshotOcrRequest& request) {
                if (!m_transformedImage.isNull() && !m_backgroundCanvasRect.isEmpty()) {
                    request.image = m_transformedImage;
                    request.canvasRect = m_backgroundCanvasRect;
                }
                if (m_displayOcrPresentation != nullptr) {
                    request.presentation = m_displayOcrPresentation;
                }
            },
            []() { return false; },
            [this](std::shared_ptr<ScreenshotOcrPresentation> presentation, QImage filteredImage,
                   QRectF filteredImageCanvasRect) {
                Q_UNUSED(presentation);
                if (m_screenshotRenderer != nullptr && !filteredImage.isNull()) {
                    const QRectF canvasRect =
                        filteredImageCanvasRect.isValid() && !filteredImageCanvasRect.isEmpty()
                            ? filteredImageCanvasRect.normalized()
                            : m_backgroundCanvasRect;
                    m_screenshotRenderer->setOcrFilteredImage(std::move(filteredImage), canvasRect);
                }
            },
            [this](const QVector<ScreenshotOcrTextUpdate>& updates) {
                const bool changed =
                    m_displayOcrPresentation &&
                    std::any_of(updates.cbegin(), updates.cend(), [this](const auto& update) {
                        return update.index >= 0 &&
                               update.index < m_displayOcrPresentation->lines.size() &&
                               m_displayOcrPresentation->lines.at(update.index).text != update.text;
                    });
                if (m_recognitionContent != nullptr) {
                    m_recognitionContent->updateOcrTexts(updates);
                } else if (m_displayOcrPresentation != nullptr) {
                    for (const auto& update : updates) {
                        m_displayOcrPresentation->setLineText(update.index, update.text,
                                                              update.state);
                    }
                }
                if (changed)
                    clearTextAnnotations();
                schedulePersistence();
            },
            [this](bool, bool busy, SnowShotImageConversionFormat format) {
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (auto* palette = m_editController->toolbarWindow()->palette()) {
                        palette->setImageConversionBusy(
                            busy && format == SnowShotImageConversionFormat::Markdown,
                            busy && format == SnowShotImageConversionFormat::Html);
                    }
                }
            },
            [this](bool show) {
                if (m_screenshotRenderer != nullptr) {
                    m_screenshotRenderer->setOcrVisible(!show);
                }
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (auto* palette = m_editController->toolbarWindow()->palette()) {
                        palette->setShowOriginalImage(show);
                    }
                }
            },
            [this](const QString& language) {
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (auto* palette = m_editController->toolbarWindow()->palette())
                        palette->setTextTargetLanguage(language);
                }
            },
            [this](bool available, bool canUndo, bool canRedo) {
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (auto* palette = m_editController->toolbarWindow()->palette())
                        palette->setLatexEditingState(available, canUndo, canRedo);
                }
            },
            [this](int mode, const ScreenshotRecognitionModelState& state) {
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (auto* palette = m_editController->toolbarWindow()->palette()) {
                        using Mode = ScreenshotRecognitionSessionController::Mode;
                        using Tool = ScreenshotToolPalette::Tool;
                        const auto tool = mode == int(Mode::Document) ? Tool::Document
                                          : mode == int(Mode::Table)  ? Tool::Table
                                          : mode == int(Mode::Latex)  ? Tool::Latex
                                          : mode == int(Mode::Html)   ? Tool::Html
                                                                      : Tool::Markdown;
                        palette->setRecognitionModelState(tool, state);
                    }
                }
            },
            [this]() -> QImage {
                if (!m_recognitionContent || !m_screenshotRenderer || m_transformedImage.isNull() ||
                    m_backgroundCanvasRect.isEmpty())
                    return {};
                const auto options = snow_shot::storage::pinnedImageExportOptions();
                const auto background = exportBackground(options.ignoreTransform);
                auto snapshot = m_recognitionContent->imageSnapshot(
                    background.image, background.canvasRect,
                    m_screenshotRenderer->ocrFilteredImage(),
                    m_screenshotRenderer->ocrFilteredCanvasRect(), true);
                if (!snapshot)
                    return {};
                reprojectPinnedRecognitionImage(*snapshot, background.displayedToExportCanvas);
                snapshot->outputOpacity = options.ignoreOpacity ? 1.0 : m_opacityPercent / 100.0;
                snapshot->textAnnotations =
                    textAnnotationSnapshot(background.displayedToExportCanvas);
                snapshot->visibleCanvasRect = background.crop;
                return renderScreenshotRecognitionImage(*snapshot);
            },
            {},
            [this](const QVector<SnowShotChatModel>& models, const QString& selection,
                   bool loading) {
                if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr) {
                    if (auto* palette = m_editController->toolbarWindow()->palette())
                        palette->setTextTranslationServices(models, selection, loading);
                }
            },
            {},
            {},
            [this](const ScreenshotOcrPresentation& presentation) {
                QVector<int> changedLines;
                if (m_displayOcrPresentation &&
                    m_displayOcrPresentation->applyPreparedColors(presentation, &changedLines) &&
                    m_recognitionContent)
                    m_recognitionContent->updateOcrColors(changedLines);
            },
            Qt::WindowModal,
            [this](ScreenshotRecognitionCopy intent) {
                return copyEditToolbarContent(false, intent);
            },
            [this](const QString& message) {
                const auto key = QString::fromLatin1(kFullTextCopyMessageKey);
                if (message.isEmpty())
                    ScreenshotMessageService::destroyFor(this, key);
                else
                    ScreenshotMessageService::loadingFor(this, key, message);
            },
            [this](bool available) {
                if (m_editController && m_editController->toolbarWindow()) {
                    if (auto* palette = m_editController->toolbarWindow()->palette())
                        palette->setTextRecognitionModelAvailable(available);
                }
            },
        },
        this);
    connect(m_recognitionSession.get(),
            &ScreenshotRecognitionSessionController::workflowStateChanged, this,
            &ScreenshotPinnedWindow::automationWorkflowStateChanged);
    connect(m_recognitionSession.get(), &ScreenshotRecognitionSessionController::textResultChanged,
            this, [this](bool available) {
                m_ocrReady = available;
                notifyBatchClipboardTextChanged();
                synchronizeHiddenTextSelection();
                refreshContextMenu();
                updateRecognitionToolbarState();
                if (available)
                    completePendingTextTranslation();
                schedulePersistence();
            });
    connect(m_recognitionSession.get(), &ScreenshotRecognitionSessionController::textDraftChanged,
            this, [this](const QString&) {
                // Draft edits do not change the original OCR/formatted source. After the first
                // edit removes its marks, keep the source binding instead of hashing it again.
                if (!m_textAnnotations.empty()) {
                    clearTextAnnotations();
                } else {
                    invalidatePendingCopy();
                    schedulePersistence();
                }
            });
    connect(m_recognitionSession.get(),
            &ScreenshotRecognitionSessionController::translationCompleted, this, [this] {
                scheduleRectangularSelectionPrompt();
                notifyBatchClipboardTextChanged();
                schedulePersistence();
            });
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    connect(m_recognitionSession.get(),
            &ScreenshotRecognitionSessionController::translationTypographyChanged, this, [this] {
                if (!m_originalOcrPresentation || !m_displayOcrPresentation ||
                    m_originalOcrPresentation->lines.size() !=
                        m_displayOcrPresentation->lines.size())
                    return;
                // The text layer and image exporter share this copy with pin-local coordinates.
                for (qsizetype i = 0; i < m_displayOcrPresentation->lines.size(); ++i) {
                    const auto& original = m_originalOcrPresentation->lines.at(i);
                    auto& displayed = m_displayOcrPresentation->lines[i];
                    displayed.fontSizeCapRatio = original.fontSizeCapRatio;
                    displayed.sourceTextMetrics = original.sourceTextMetrics;
                }
            });
#endif
    connect(m_recognitionSession.get(), &ScreenshotRecognitionSessionController::textEditingChanged,
            this, [this](bool) {
                notifyBatchClipboardTextChanged();
                updateRecognitionToolbarState();
                refreshContextMenu();
                schedulePersistence();
            });
    connect(m_recognitionSession.get(),
            &ScreenshotRecognitionSessionController::recognitionResultsChanged, this, [this]() {
                notifyBatchClipboardTextChanged();
                synchronizeHiddenTextSelection();
                refreshContextMenu();
                updateRecognitionToolbarState();
                schedulePersistence();
            });
}

ScreenshotRecognitionWindow* ScreenshotPinnedWindow::ensureRecognitionContent() {
    if (animatedImage())
        return nullptr;
    if (m_recognitionContent == nullptr) {
        auto* content = new ScreenshotRecognitionWindow(
            ScreenshotRecognitionWindowActions{
                [this]() {
                    if (m_recognitionSession != nullptr) {
                        m_recognitionSession->deactivate();
                    }
                },
                [this](const QString& text) {
                    if (m_recognitionSession != nullptr) {
                        m_recognitionSession->setTextDraft(text);
                    }
                },
                [this](const ScreenshotTableCommandState& state) {
                    if (m_recognitionSession != nullptr) {
                        m_recognitionSession->handleTableCommandState(state);
                    }
                },
                [this](const QString& message) {
                    showPinnedRecognitionMessage(this, message, false);
                },
                [this](const QUrl& url) {
                    if (m_recognitionSession != nullptr &&
                        (m_recognitionSession->qrModeActive() ||
                         (m_recognitionSession->active() &&
                          m_recognitionSession->mode() ==
                              ScreenshotRecognitionSessionController::Mode::Latex))) {
                        if (url.isValid()) {
                            QDesktopServices::openUrl(url);
                        }
                    }
                },
                [this]() {
                    if (m_recognitionSession != nullptr) {
                        m_recognitionSession->undoTextEdit();
                    }
                },
                [this]() {
                    if (m_recognitionSession != nullptr) {
                        m_recognitionSession->redoTextEdit();
                    }
                },
            },
            this, ScreenshotRecognitionWindow::PresentationMode::EmbeddedChild,
            m_shortcutManager.get());
        content->setObjectName(QStringLiteral("screenshotPinnedRecognitionContent"));
        content->setTextEditorEditingEnabled(m_editController != nullptr &&
                                             m_editController->editMode());
        content->setOriginalImagePreviewProvider(
            [this]() -> std::optional<ScreenshotOriginalImagePreviewState> {
                if (m_closing || m_canvas == nullptr || m_screenshotRenderer == nullptr) {
                    return std::nullopt;
                }
                const ScreenshotImageSource source = m_screenshotRenderer->imageSourceSnapshot();
                if (!source.isMaterialized()) {
                    return std::nullopt;
                }
                const bool physical = pinned_platform::PinnedSurface::usesPhysicalDesktop();
                const QRectF viewport = contentViewRect();
                bool invertible = false;
                const auto viewToCanvas = m_canvas->canvasToViewTransform().inverted(&invertible);
                const QRectF visible =
                    viewToCanvas.mapRect(viewport).intersected(visibleCanvasRect());
                ScreenshotOriginalImagePreviewState state;
                state.resultRect = physical
                                       ? currentContentNativeGeometry()
                                       : QRectF(QPointF(mapToGlobal(QPoint())) + viewport.topLeft(),
                                                viewport.size())
                                             .toRect();
                state.transientOwner = this;
                state.pinned = true;
                state.staysOnTop = m_alwaysOnTop;
                state.image = source.materializedImage;
                if (!invertible ||
                    !state.setSourceRegion(
                        source.materializedCanvasRect, visible,
                        snow_shot::storage::PinToScreenSettings().imageUpscalingMode()))
                    return std::nullopt;
                state.mouseWheelZoomMode = m_mouseWheelZoomMode;
                return state;
            },
            this);
        content->setOriginalImagePreviewAboveSiblingProvider([this]() -> QWidget* {
            return m_editController != nullptr ? m_editController->toolbarWindow() : nullptr;
        });
        content->syncOriginalImagePreviewStacking(m_alwaysOnTop);
        content->installEventFilter(this);
        content->setEmbeddedPointerEventHandler([this](QObject* watched, QEvent* event) {
            return handleMouseOperation(watched, event);
        });
        connect(content, &ScreenshotRecognitionWindow::embeddedContextMenuRequested, this,
                &ScreenshotPinnedWindow::showContextMenu);
        QScreen* contentScreen =
            windowHandle() != nullptr ? windowHandle()->screen() : QGuiApplication::primaryScreen();
        if (contentScreen == nullptr || m_canvas == nullptr ||
            !content->present(ScreenshotRecognitionWindow::Config{
                contentScreen, this, m_canvas->geometry(), m_canvasSourceRect,
                ScreenshotRecognitionWindow::PresentationMode::EmbeddedChild,
                m_formattedTextDevicePixelRatio, false})) {
            delete content;
            return nullptr;
        }
        content->hide();
        m_recognitionContent = content;
        synchronizeRectangularTextSelection();
        m_hiddenTextSelectionSource = nullptr;
        content->setTextSelectionFocusPreserver([this](QWidget* widget) {
            // Qt can clear focus before it assigns the new active window to the modal.
            return (m_selectionPrompt && m_selectionPrompt->isOpen()) ||
                   (m_quickTextAnnotationToolbar &&
                    m_quickTextAnnotationToolbar->ownsWindow(widget));
        });
        connect(content, &ScreenshotRecognitionWindow::textSelectionChanged, this,
                &ScreenshotPinnedWindow::synchronizeQuickTextAnnotationToolbar);
        // Emitted for a new OCR layer, translation deltas and completed or canceled gestures.
        connect(content, &ScreenshotRecognitionWindow::textSelectionChanged, this,
                &ScreenshotPinnedWindow::scheduleRectangularSelectionPrompt);
        connect(content, &ScreenshotRecognitionWindow::textSelectionGeometryChanged, this,
                &ScreenshotPinnedWindow::synchronizeQuickTextAnnotationToolbar);
        m_recognitionEmptyViewportVisibility.reset();
        updateOriginalImagePreviewVisibility();
        updateRecognitionContentGeometry();
    }
    return m_recognitionContent;
}

void ScreenshotPinnedWindow::synchronizeRectangularTextSelection() {
    const bool enabled =
        snow_shot::storage::PinToScreenSettings().rectangularTextSelectionWhenDisplayed();
    if (!enabled) {
        m_selectionPromptPending = false;
        if (m_selectionPrompt && m_selectionPrompt->isOpen())
            m_selectionPrompt->accept();
    }
    if (!m_recognitionContent)
        return;
    m_recognitionContent->setBoxSelectionAllowed(editModeActive() || enabled);
    if (m_ocrMode)
        updateWindowDragCursor(localCursorPosition());
}

bool ScreenshotPinnedWindow::backgroundMouseOperationsAllowed(std::optional<QPointF> press) const {
    if (!m_ocrMode)
        return true;
    if (!m_recognitionContent || !m_recognitionContent->ocrTextVisible() ||
        m_recognitionContent->boxSelectionEnabled())
        return false;
    // Check the starting point only. A crop can cross text after the press.
    return !press ||
           m_recognitionContent->isOcrBackgroundAt(m_recognitionContent->mapFrom(this, *press));
}

void ScreenshotPinnedWindow::synchronizeHiddenTextSelection() {
    synchronizeTextAnnotations();
    if (m_ocrMode) {
        m_hiddenTextSelectionSource = nullptr;
        synchronizeQuickTextAnnotationToolbar();
        return;
    }
    const bool enabled =
        !m_closing && m_recognitionTargetReady && !m_thumbnailMode &&
        m_recognitionSession != nullptr && !m_recognitionSession->active() &&
        (m_editController == nullptr || !m_editController->editMode()) &&
        snow_shot::storage::PinToScreenSettings().textSelectionOnRecognitionResults() ==
            QStringLiteral("always");
    const bool formatted = enabled && m_formattedTextAvailable && m_formattedTextDocument &&
                           !m_formattedTextDocument->isEmpty();
    const auto text =
        enabled && !formatted ? m_recognitionSession->cachedTextRecognitionResult() : std::nullopt;
    const auto presentation = text ? text->presentation : nullptr;
    const bool usable = presentation != nullptr && !presentation->empty() &&
                        std::any_of(presentation->lines.cbegin(), presentation->lines.cend(),
                                    [](const ScreenshotOcrLine& line) {
                                        return !line.text.isEmpty() && line.quad.size() == 4 &&
                                               !line.quad.boundingRect().isEmpty();
                                    });
    if ((!formatted && !usable) || ensureRecognitionContent() == nullptr) {
        if (m_recognitionContent != nullptr) {
            m_recognitionContent->clearTextSelection();
            m_recognitionContent->clearOcrPresentation();
            m_recognitionContent->clearFormattedText();
            m_recognitionContent->hide();
        }
        if (m_displayOcrPresentation != nullptr) {
            m_displayOcrPresentation->clearTextSelection();
        }
        m_hiddenTextSelection = false;
        m_hiddenTextSelectionSource = nullptr;
        synchronizeQuickTextAnnotationToolbar();
        clearWindowDragCursor();
        return;
    }
    const void* sourceIdentity = formatted ? static_cast<const void*>(m_formattedTextDocument.get())
                                           : static_cast<const void*>(presentation.get());
    QTransform sourceToPixels;
    if (formatted) {
        sourceToPixels =
            QTransform::fromScale(m_formattedTextDevicePixelRatio, m_formattedTextDevicePixelRatio);
    } else if (!m_canvasSourceRect.isEmpty()) {
        const qreal sx = m_originalImage.width() / m_canvasSourceRect.width();
        const qreal sy = m_originalImage.height() / m_canvasSourceRect.height();
        sourceToPixels =
            QTransform(sx, 0, 0, sy, -m_canvasSourceRect.x() * sx, -m_canvasSourceRect.y() * sy);
    }
    const QTransform sourceTransform =
        sourceToPixels * imagePixelsToCanvasTransform(m_imageTransform, m_transformedImage.size(),
                                                      m_backgroundCanvasRect);
    const bool reuse = m_hiddenTextSelection && m_hiddenTextSelectionSource == sourceIdentity &&
                       m_hiddenTextSelectionFormatted == formatted &&
                       m_hiddenTextSelectionSourceTransform == sourceTransform;
    m_hiddenTextSelection = true;
    m_hiddenTextSelectionSource = sourceIdentity;
    m_hiddenTextSelectionFormatted = formatted;
    m_hiddenTextSelectionSourceTransform = sourceTransform;
    if (reuse) {
        // Theme/visibility synchronization must preserve an in-progress selection gesture.
        m_recognitionContent->show();
        updateRecognitionContentGeometry();
        synchronizeQuickTextAnnotationToolbar();
        return;
    }
    if (formatted) {
        // The source document already supplies precise text geometry. Selection availability
        // must not depend on an OCR cache entry or activating the recognition session.
        // Document coordinates are logical text units; the raster's DPR converts them to
        // source pixels. Canvas scaling belongs only in the shared image mapping below.
        m_recognitionContent->showFormattedText(
            m_formattedTextDocument, ScreenshotOcrTextLayer::RenderingMode::SelectionOnly, false,
            sourceTransform);
    } else {
        m_originalOcrPresentation = presentation;
        m_ocrReady = true;
        updateOcrPresentation();
    }
    m_recognitionContent->show();
    updateRecognitionContentGeometry();
    updateBorderOutline();
    synchronizeQuickTextAnnotationToolbar();
}

void ScreenshotPinnedWindow::updateOcrPresentation() {
    if (!m_ocrReady || m_originalOcrPresentation == nullptr || m_screenshotRenderer == nullptr) {
        return;
    }
    auto presentation = transformScreenshotPinnedOcrPresentation(
        *m_originalOcrPresentation, m_canvasSourceRect, m_originalImage.size(), m_imageTransform,
        m_transformedImage.size(), m_backgroundCanvasRect);
    if (m_displayOcrPresentation != nullptr &&
        m_displayOcrPresentation->selection == presentation->selection &&
        m_displayOcrPresentation->lines.size() == presentation->lines.size()) {
        const bool sameTextGeometry =
            std::equal(presentation->lines.cbegin(), presentation->lines.cend(),
                       m_displayOcrPresentation->lines.cbegin(),
                       [](const ScreenshotOcrLine& left, const ScreenshotOcrLine& right) {
                           return left.text == right.text && left.quad == right.quad &&
                                  left.direction == right.direction &&
                                  left.sourceLineQuads == right.sourceLineQuads &&
                                  left.paragraph == right.paragraph;
                       });
        if (sameTextGeometry && m_displayOcrPresentation->hasTextSelection()) {
            presentation->copyCommittedSelectionFrom(*m_displayOcrPresentation);
        }
    }
    m_displayOcrPresentation = std::move(presentation);
    if (m_hiddenTextSelection && m_recognitionContent != nullptr) {
        m_recognitionContent->setOcrPresentation(
            m_displayOcrPresentation, ScreenshotOcrTextLayer::RenderingMode::SelectionOnly, false);
    } else if (m_ocrMode) {
        if (m_recognitionContent != nullptr) {
            m_recognitionContent->setOcrCopyDefaultsEnabled(
                m_recognitionSession == nullptr ||
                !m_recognitionSession->originalImageTranslationActive());
        }
        // The embedded recognition window owns the translucent OCR text layer
        // for pinned windows. Keep the canvas responsible for the immutable
        // screenshot and recognition fill only; installing another translucent
        // graphics-view child on the pinned canvas breaks the layered-window
        // backing surface on Windows and makes the fill disappear.
        m_screenshotRenderer->setOcrPresentation(
            m_displayOcrPresentation,
            ScreenshotCanvasRenderer::OcrPresentationMode::BackgroundOnly);
        if (m_recognitionContent != nullptr) {
            m_recognitionContent->setOcrPresentation(m_displayOcrPresentation);
            updateBorderOutline();
        }
    }
}

QPointF ScreenshotPinnedWindow::canvasPositionForViewPosition(const QPointF& position) const {
    if (m_canvas == nullptr || m_canvas->width() <= 0 || m_canvas->height() <= 0 ||
        m_viewportZoom <= 0.0) {
        return {};
    }
    return m_viewportCenter + QPointF((position.x() - m_canvas->width() / 2.0) / m_viewportZoom,
                                      (position.y() - m_canvas->height() / 2.0) / m_viewportZoom);
}

bool ScreenshotPinnedWindow::copyEditToolbarContent(bool closeAfter,
                                                    ScreenshotRecognitionCopy intent) {
    if (!m_recognitionSession || !m_recognitionSession->active()) {
        copyCurrentAndMaybeClose(closeAfter);
        return true;
    }
    const auto id = beginCopyRequest(closeAfter);
    const QPointer<ScreenshotPinnedWindow> self(this);
    const bool accepted = m_recognitionSession->prepareClipboardCopy(
        intent, m_displayOcrPresentation.get(), id, [self, id](auto mime, QString error) {
            if (!self || self->m_closing || self->m_copyPublicationId != id ||
                !ScreenshotClipboardService::publicationCurrent(id))
                return;
            if (!mime) {
                showPinnedRecognitionMessage(self, error, true);
                return;
            }
            if (mime->hasImage()) {
                auto image = qvariant_cast<QImage>(mime->imageData());
                self->copyRenderedImage(std::make_shared<ScreenshotExportArtifact>(
                                            ScreenshotExportSource::fromImage(std::move(image))),
                                        self->tasksFor(ExportTrigger::PinnedCopy), id);
            } else {
                self->publishCopyMime(std::move(mime), id);
            }
        });
    if (!accepted && self && self->m_recognitionSession)
        showPinnedRecognitionMessage(
            self, self->m_recognitionSession->clipboardUnavailableMessage(), true);
    return accepted;
}

bool ScreenshotPinnedWindow::scheduleCloseAfterPublication(
    ScreenshotClipboardService::PublicationId id, bool closeTask) {
    if (m_copyPublicationId != id || (!closeTask && m_closeAfterPublication != id))
        return false;
    m_closeAfterPublication = 0;
    scheduleCloseAfterExport(id);
    return true;
}

void ScreenshotPinnedWindow::scheduleCloseAfterExport(
    ScreenshotClipboardService::PublicationId id) {
    const auto generation = m_presentationGeneration;
    const auto replacement = m_contentReplacementGeneration;
    QTimer::singleShot(0, this, [this, id, generation, replacement] {
        if (m_closing || m_presentationGeneration != generation ||
            m_contentReplacementGeneration != replacement)
            return;
        if (id &&
            (m_copyPublicationId != id || !ScreenshotClipboardService::publicationCurrent(id)))
            return;
        requestCloseCommand(CloseCommand::Close, false);
    });
}

void ScreenshotPinnedWindow::publishCopyMime(std::unique_ptr<QMimeData> mime,
                                             ScreenshotClipboardService::PublicationId id,
                                             bool selectedText) {
    if (m_closing || m_copyPublicationId != id || !mime)
        return;
    const QPointer<ScreenshotPinnedWindow> guard(this);
    const auto published = [this, guard, id, selectedText](const auto& result) {
        if (!guard || m_copyPublicationId != id || m_closing)
            return;
        if (!result.succeeded()) {
            if (result.failure != ScreenshotClipboardCommitFailure::Cancelled)
                showPinnedRecognitionMessage(this, result.errorString(), true);
            return;
        }
        if (result.superseded)
            return;
        if (selectedText) {
            m_quickTextAnnotationSelectionSuperseded = true;
            destroyQuickTextAnnotationToolbar();
        }
        scheduleCloseAfterPublication(id);
    };
    auto handle = m_clipboard->publish(this, std::move(mime), id, published);
    // A synchronous clipboard listener may close the window or start a newer copy.
    if (guard && m_copyPublicationId == id && !handle.isFinished())
        m_clipboardCommit = std::move(handle);
}

bool ScreenshotPinnedWindow::copyHiddenTextSelection(bool closeAfter) {
    if (!m_hiddenTextSelection || !m_recognitionContent) {
        return false;
    }
    auto mime = m_recognitionContent->textSelectionClipboardMimeData();
    if (!mime) {
        return false;
    }
    publishCopyMime(std::move(mime), beginCopyRequest(closeAfter), true);
    return true;
}

std::optional<QByteArray> ScreenshotPinnedWindow::exportDocumentSnapshot() const {
    if (animatedImage() || !m_runtime.hasDocumentContent())
        return QByteArray{};
    // Pixel exports need committed content only. Restoring undo/redo history can fail
    // independently of that content, and accumulated edits can exceed the session limit.
    auto document = m_runtime.serializeDocumentSnapshot();
    if (document.isEmpty()) {
        qWarning("Pinned image export preparation failed: stage=document_snapshot");
        return std::nullopt;
    }
    return document;
}

ScreenshotExportSource
ScreenshotPinnedWindow::cachedPinnedExportSource(ScreenshotPinnedViewportExportSource request,
                                                 ScreenshotPinnedImageSnapshot& snapshot,
                                                 bool recognitionImage) {
    const auto applyPlan = [&](const ScreenshotPinnedViewportRenderPlan& plan) {
        snapshot.outputSize = plan.outputSize();
        snapshot.renderingBytes = plan.workingBytes;
        if (request.clipboardAppearance)
            request.clipboardAppearance->rasterSize = snapshot.outputSize;
    };
    if (recognitionImage || request.recognitionOverlay || !request.presentationImage.isNull()) {
        if (!recognitionImage) {
            m_pinnedRenderCache.reset();
            auto document = exportDocumentSnapshot();
            if (!document)
                return {};
            request.documentSession = std::move(*document);
        }
        const auto plan = screenshotPinnedViewportRenderPlan(request);
        if (!plan)
            return {};
        applyPlan(*plan);
        // Recognition text, filters and widget drafts do not share the canvas revision.
        // The immutable source still caches its own pixels for all consumers of this command.
        return ScreenshotExportSource::fromPinnedViewport(std::move(request));
    }
    QByteArray revision;
    QDataStream revisionStream(&revision, QIODevice::WriteOnly);
    revisionStream.setVersion(QDataStream::Qt_6_11);
    revisionStream << m_presentationGeneration << m_runtime.documentRevision()
                   << m_textAnnotations.revision() << request.backgroundImage.cacheKey()
                   << request.smartErase.cacheKey();
    if (m_pinnedRenderCache && m_pinnedRenderCache->revision != revision)
        m_pinnedRenderCache.reset();
    QByteArray key;
    QDataStream stream(&key, QIODevice::WriteOnly);
    stream.setVersion(QDataStream::Qt_6_11);
    stream << request.visibleCanvasRect.has_value() << request.visibleCanvasRect.value_or(QRectF());
    stream << !request.textAnnotations.empty();
    stream << revision << request.backgroundCanvasRect << request.contentPixelSize
           << request.outputOpacity << request.documentToCanvas
           << static_cast<qint32>(request.upscalingMode);
    if (!m_pinnedRenderCache) {
        m_pinnedRenderCache = std::make_unique<PinnedRenderCache>();
        m_pinnedRenderCache->revision = revision;
    }
    std::shared_ptr<ScreenshotExportArtifact> pixels;
    auto& entries = m_pinnedRenderCache->entries;
    std::erase_if(entries, [](const auto& entry) { return entry.pixels.expired(); });
    const auto found = std::find_if(entries.begin(), entries.end(),
                                    [&](const auto& entry) { return entry.key == key; });
    if (found != entries.end()) {
        pixels = found->pixels.lock();
        applyPlan(found->plan);
        auto entry = std::move(*found);
        entries.erase(found);
        entries.push_back(std::move(entry));
    } else {
        auto document = exportDocumentSnapshot();
        if (!document)
            return {};
        request.documentSession = std::move(*document);
        const auto plan = screenshotPinnedViewportRenderPlan(request);
        if (!plan)
            return {};
        applyPlan(*plan);
        auto renderRequest = request;
        renderRequest.clipboardPlacement.reset();
        renderRequest.clipboardAppearance.reset();
        pixels = std::make_shared<ScreenshotExportArtifact>(
            ScreenshotExportSource::fromPinnedViewport(std::move(renderRequest)));
        // Command sources own the snapshot. The window indexes it only while it has an owner.
        if (entries.size() >= 2)
            entries.erase(entries.begin());
        entries.push_back({key, pixels, *plan});
    }
    // Each command owns its cancellation and current clipboard placement. Pixel
    // preparation is shared independently, so cancelling a copy cannot poison it.
    auto source = ScreenshotExportSource::fromImageLoader(
        [pixels = std::move(pixels), key, owner = QPointer<ScreenshotPinnedWindow>(this)](
            QObject* receiver, std::function<void(QImage)> callback) {
            return pixels->requestImage(receiver, [callback = std::move(callback), key, owner,
                                                   weakPixels = std::weak_ptr(pixels)](
                                                      ScreenshotExportImageResult result) mutable {
                if (owner && !result.succeeded()) {
                    static_cast<void>(QMetaObject::invokeMethod(owner, [key, owner, weakPixels] {
                        if (!owner || !owner->m_pinnedRenderCache)
                            return;
                        auto& cache = owner->m_pinnedRenderCache->entries;
                        const auto pixels = weakPixels.lock();
                        std::erase_if(cache, [&](const auto& entry) {
                            return entry.key == key && entry.pixels.lock() == pixels;
                        });
                    }));
                }
                callback(std::move(result.image));
            });
        },
        std::move(request.clipboardPlacement), std::move(request.clipboardAppearance));
    source.setEncodingCacheKey(m_persistenceId.toUtf8() + key);
    return source;
}

std::shared_ptr<ScreenshotExportArtifact>
ScreenshotPinnedWindow::viewportArtifact(ViewportExportMode mode) {
    return viewportArtifact(mode, snow_shot::storage::pinnedImageExportOptions());
}

std::shared_ptr<ScreenshotExportArtifact>
ScreenshotPinnedWindow::viewportArtifact(ViewportExportMode mode, ExportOptions options) {
    auto snapshot = renderedImageSnapshot(mode, options);
    return snapshot.source.isValid()
               ? std::make_shared<ScreenshotExportArtifact>(std::move(snapshot.source))
               : nullptr;
}

ScreenshotPinnedWindow::ExportBackground
ScreenshotPinnedWindow::exportBackground(bool ignoreTransform) const {
    const auto displayed = m_animationTransformSnapshot
                               ? m_animationTransformSnapshot->backgroundRect
                               : m_backgroundCanvasRect;
    const auto transform =
        m_animationTransformSnapshot ? m_animationTransformSnapshot->transform : m_imageTransform;
    const auto geometry = screenshot_pinned_export::geometry(
        m_originalPixelSize, m_canvasSourceRect, displayed, transform, m_cropRect, ignoreTransform);
    return {ignoreTransform && !transform.isIdentity() ? m_originalImage : m_transformedImage,
            geometry.canvas, geometry.orientation, geometry.displayedToCanvas, geometry.crop};
}

ScreenshotPinnedImageSnapshot ScreenshotPinnedWindow::renderedImageSnapshot(ViewportExportMode mode,
                                                                            ExportOptions options) {
    ScreenshotPinnedImageSnapshot snapshot;
    snapshot.label = m_persistenceId;
    snapshot.originalFileName = QFileInfo(m_originalClipboardContent.localFilePath).fileName();
    snapshot.createdUtc = m_createdUtc;
    const auto fail = [&]() {
        if (snapshot.error.isEmpty())
            snapshot.error = translatePinnedText("The pinned image could not be prepared");
        return snapshot;
    };
    if (m_closing || m_destroying)
        return fail();
    options.ignoreScale |= mode == ViewportExportMode::SourceResolution;
    options.ignoreOpacity |= mode == ViewportExportMode::SourceResolution ||
                             mode == ViewportExportMode::RecognitionBackground;
    if (isLiveWindow()) {
        snapshot.source = liveExportSource(options, snapshot.outputSize);
        return snapshot.source.isValid() ? snapshot : fail();
    }
    if (!m_firstContentFramePublished || m_transformedImage.isNull()) {
        return fail();
    }
    const QPointer<ScreenshotPinnedWindow> lifetime(this);
    const auto generation = m_presentationGeneration;
    const auto replacement = m_contentReplacementGeneration;
    if (!animatedImage() && m_canvas != nullptr &&
        (!m_runtime.prepareForImageExport() || !lifetime || !m_canvas ||
         !m_canvas->resetEditingStatePreservingTool()))
        return fail();
    if (!lifetime || m_closing || m_presentationGeneration != generation ||
        m_contentReplacementGeneration != replacement)
        return fail();
    const bool includeViewportRecognition =
        mode == ViewportExportMode::Complete || mode == ViewportExportMode::SourceResolution;
    if (includeViewportRecognition && m_recognitionSession && m_recognitionSession->active() &&
        m_recognitionSession->originalImageTranslationActive() &&
        !m_recognitionSession->showOriginalImage()) {
        if (!m_recognitionSession->flushTranslationUpdates() || !lifetime || m_closing ||
            m_presentationGeneration != generation || m_contentReplacementGeneration != replacement)
            return fail();
    }
    const auto displayed = exportBackground(false);
    const bool recognitionVisible = includeViewportRecognition && m_recognitionSession &&
                                    m_recognitionContent && m_recognitionSession->active() &&
                                    !m_recognitionSession->showOriginalImage() &&
                                    !m_hiddenTextSelection;
    auto viewportOverlay =
        recognitionVisible
            ? m_recognitionContent->imageSnapshot(displayed.image, displayed.canvasRect,
                                                  m_screenshotRenderer->ocrFilteredImage(),
                                                  m_screenshotRenderer->ocrFilteredCanvasRect())
            : std::nullopt;
    // Tables and text editors paint their own viewport independently of image orientation.
    const bool widgetPresentation = recognitionVisible && !viewportOverlay;
    const auto background =
        options.ignoreTransform && !widgetPresentation ? exportBackground(true) : displayed;
    const auto& backgroundRect = background.canvasRect;
    if (backgroundRect.isEmpty() || background.image.isNull()) {
        return fail();
    }
    // m_scalePercent retains the expanded geometry while a pin is a thumbnail.
    const auto appearance = screenshot_pinned_export::appearance(
        background.image.size(), backgroundRect, m_scalePercent, m_opacityPercent, options);
    if (!appearance)
        return fail();
    const auto surfaceScale = appearance->scale;
    const QSize contentPixelSize = appearance->pixels;
    const auto captureRecognitionImage =
        [&]() -> std::optional<ScreenshotRecognitionImageSnapshot> {
        if (mode != ViewportExportMode::ImageOutput || !m_recognitionSession ||
            !m_screenshotRenderer)
            return std::nullopt;
        return m_recognitionSession->imageExportSnapshot(
            background.image, backgroundRect, m_screenshotRenderer->ocrFilteredImage(),
            m_screenshotRenderer->ocrFilteredCanvasRect());
    };
    auto recognitionImage = captureRecognitionImage();
    ScreenshotPinnedViewportExportSource request{
        {},
        background.image,
        backgroundRect,
        contentPixelSize,
        {},
        animatedImage() || recognitionImage ? decltype(m_runtime.smartEraseSnapshot()){}
                                            : m_runtime.smartEraseSnapshot(),
        appearance->opacity,
    };
    if (!options.ignoreScale)
        request.upscalingMode = snow_shot::storage::PinToScreenSettings().imageUpscalingMode();
    request.visibleCanvasRect = background.crop;
    request.documentToCanvas = background.displayedToExportCanvas;
    if (!request.documentToCanvas.isIdentity() && !animatedImage() && !recognitionImage &&
        m_runtime.usesImageSampling()) {
        request.samplingSources.append({displayed.image, displayed.canvasRect});
    }
    QRect geometry = m_animationTransformSnapshot
                         ? m_animationTransformSnapshot->contentGeometry
                         : (hideToTopActive() ? m_hideToTop->shownGeometry()
                                              : authoritativeContentNativeGeometry());
    const int quarterTurns =
        m_animationTransformSnapshot ? m_animationTransformSnapshot->quarterTurns : m_quarterTurns;
    if (!request.documentToCanvas.isIdentity() && quarterTurns % 2 != 0)
        geometry.setSize(geometry.size().transposed());
    request.clipboardPlacement =
        screenshotClipboardSelectionPlacement(geometry, geometry.size(), screen());
    ScreenshotClipboardAppearance clipboardAppearance;
    clipboardAppearance.rasterSize = contentPixelSize;
    clipboardAppearance.checkerboardEnabled = m_checkerboardEnabled.value_or(false);
    clipboardAppearance.showBorder = m_showBorder;
    clipboardAppearance.showShadow = m_showShadow;
    if (m_borderAppearance && !m_originalPixelSize.isEmpty()) {
        auto border = *m_borderAppearance;
        QTransform sourceScale;
        sourceScale.scale(qreal(m_originalPixelSize.width()) / border.sourceSize.width(),
                          qreal(m_originalPixelSize.height()) / border.sourceSize.height());
        const auto rotation = QImage::trueMatrix(
            background.imageTransform, m_originalPixelSize.width(), m_originalPixelSize.height());
        const auto transformed = rotation.mapRect(QRectF(QPointF(), QSizeF(m_originalPixelSize)));
        QTransform outputScale;
        outputScale.scale(contentPixelSize.width() / transformed.width(),
                          contentPixelSize.height() / transformed.height());
        const auto mapping = sourceScale * rotation * outputScale;
        const auto contentRect = mapping.mapRect(border.contentRect);
        const qreal scale = std::max(std::hypot(mapping.m11(), mapping.m12()),
                                     std::hypot(mapping.m21(), mapping.m22()));
        if (border.region && (border.region->custom() || border.region->rectCount() != 1)) {
            auto outline = border.region->custom()
                               ? border.region->path(scale)
                               : screenshotRegionPath(*border.region, border.cornerRadius);
            outline.translate(border.contentRect.topLeft());
            outline = mapping.map(outline);
            outline.translate(-contentRect.topLeft());
            border.region =
                ScreenshotRegionGeometry::fromPath(outline, ScreenshotRegionType::Curve);
            border.cornerRadius = 0;
        } else {
            // A rectangular outline remains rectangular after the pin's quarter-turn rotation.
            border.region.reset();
            border.cornerRadius *= scale;
        }
        border.sourceSize = contentPixelSize;
        border.contentRect = contentRect;
        clipboardAppearance.borderAppearance = std::move(border);
    }
    if (background.crop) {
        clipboardAppearance.borderAppearance.reset();
    }
    request.clipboardAppearance = std::move(clipboardAppearance);
    if (recognitionImage) {
        if (!recognitionImage->lines.isEmpty() || !recognitionImage->filteredImage.isNull()) {
            reprojectPinnedRecognitionImage(*recognitionImage, background.displayedToExportCanvas);
            request.recognitionOverlay = std::move(*recognitionImage);
        }
    } else if (mode != ViewportExportMode::RecognitionBackground) {
        request.textAnnotations = textAnnotationSnapshot(background.displayedToExportCanvas);
        if (recognitionVisible) {
            if (viewportOverlay) {
                viewportOverlay->image = background.image;
                viewportOverlay->canvasRect = backgroundRect;
                // Text marks have their own shared layer and must be painted only once.
                viewportOverlay->textAnnotations = {};
                reprojectPinnedRecognitionImage(*viewportOverlay,
                                                background.displayedToExportCanvas);
                request.recognitionOverlay = std::move(*viewportOverlay);
                if (request.recognitionOverlay->filteredImage.isNull() &&
                    m_originalOcrPresentation) {
                    const auto preparation =
                        captureScreenshotPinnedRenderPreparation(this, options);
                    const auto image = m_originalImage;
                    const auto bounds = m_canvasSourceRect;
                    const auto originalLines = m_originalOcrPresentation->lines;
                    const auto colorCache = m_originalOcrPresentation->colorCache;
                    request.prepareRecognitionOverlay =
                        [preparation, image, bounds, originalLines, colorCache](
                            ScreenshotRecognitionImageSnapshot& output, const QImage& displayImage,
                            const std::function<bool()>& cancelled) {
                            ScreenshotOcrPresentation original;
                            original.lines = originalLines;
                            original.colorCache = colorCache;
                            prepareScreenshotOcrTextColors(original, image, bounds);
                            if (cancelled && cancelled())
                                return false;
                            prepareScreenshotOcrFillColors(original, image, bounds,
                                                           preparation.backgroundFill);
                            if (cancelled && cancelled())
                                return false;
                            ScreenshotOcrPresentation display;
                            display.lines = output.lines;
                            display.applyPreparedColors(original);
                            auto rendered =
                                renderScreenshotOcrBackground(displayImage, output.canvasRect,
                                                              display, preparation.backgroundColor);
                            if (!rendered.applyContrast(display))
                                return false;
                            output.filteredImage = std::move(rendered.image);
                            output.filteredCanvasRect = rendered.canvasRect;
                            output.lines = std::move(display.lines);
                            return true;
                        };
                }
            } else {
                // Widget-only presentations are frozen before a worker can observe edits.
                const QRectF rect = background.crop.value_or(backgroundRect);
                const QSize size(std::max(1, qRound(rect.width() * surfaceScale)),
                                 std::max(1, qRound(rect.height() * surfaceScale)));
                QImage image = snow_shot::presentation::captureImageStitchingImage(
                    size,
                    [&] {
                        return m_recognitionContent->printViewportSnapshot(
                            background.image, backgroundRect,
                            m_screenshotRenderer->ocrFilteredImage(),
                            m_screenshotRenderer->ocrFilteredCanvasRect(), 1.0, size,
                            request.textAnnotations);
                    },
                    &snapshot.error);
                if (!lifetime || m_closing || m_presentationGeneration != generation ||
                    m_contentReplacementGeneration != replacement)
                    return fail();
                if (image.isNull())
                    return fail();
                request.presentationImage = std::move(image);
                request.presentationCanvasRect = rect;
                request.textAnnotations = {};
            }
        }
    }
    snapshot.source =
        cachedPinnedExportSource(std::move(request), snapshot, recognitionImage.has_value());
    return snapshot.source.isValid() ? snapshot : fail();
}

void ScreenshotPinnedWindow::beginExportDrag(ExportOptions options) {
    if (!m_exportDragOrigin || m_closing)
        return;
    if (!isLiveWindow() && m_originalImage.isNull()) {
        m_exportDragPreparing = true;
        const auto generation = m_exportDragGeneration;
        requestMaterializedImage([this, generation, options](bool succeeded) {
            if (generation != m_exportDragGeneration)
                return;
            m_exportDragPreparing = false;
            if (succeeded && !m_exportDragAborted)
                beginExportDrag(options);
            else
                cancelExportDrag();
        });
        return;
    }
    // Committing a pending edit can invalidate exports. Establish the new gesture
    // only after viewportArtifact has committed and captured that edit.
    const auto origin = m_exportDragOrigin;
    const QPointer<ScreenshotPinnedWindow> lifetime(this);
    const QPointer<QWidget> previousFocus(QApplication::focusWidget());
    auto artifact = viewportArtifact(ViewportExportMode::Complete, options);
    // Resetting the canvas for export can take focus from the selectable document.
    // Keep its keyboard shortcuts working if the drag is cancelled.
    if (lifetime && m_hiddenTextSelection && m_hiddenTextSelectionFormatted && previousFocus &&
        m_recognitionContent && m_recognitionContent->isAncestorOf(previousFocus) && m_canvas &&
        m_canvas->hasFocus())
        previousFocus->setFocus(Qt::OtherFocusReason);
    if (!lifetime)
        return;
    if (!artifact) {
        cancelExportDrag();
        return;
    }
    m_exportDragOrigin = origin;
    qApp->installEventFilter(this);
    if (!m_dragExport)
        m_dragExport = std::make_unique<ScreenshotPinnedDragExport>();
    m_dragExport->start(
        std::move(artifact),
        [this](QString error) {
            cancelExportDrag();
            if (!error.isEmpty() && !m_closing)
                showPinnedRecognitionMessage(
                    this,
                    QCoreApplication::translate("ScreenshotController",
                                                "The screenshot could not be saved: %1")
                        .arg(error),
                    true);
        },
        [this] {
            return m_exportDragOrigin && !m_closing &&
                   (!m_exportDragSpontaneous ||
                    QApplication::mouseButtons().testFlag(m_exportButton));
        });
}

void ScreenshotPinnedWindow::copyCurrentViewport() {
    copyCurrentAndMaybeClose(false);
}

void ScreenshotPinnedWindow::copyCurrentAndMaybeClose(bool closeAfter) {
    if (m_closing || !liveCommandAllowed(QStringLiteral("copy_to_clipboard")))
        return;
    if (copyHiddenTextSelection(closeAfter)) {
        return;
    }
    if (m_ocrMode && m_recognitionSession != nullptr && m_recognitionSession->active()) {
        copyEditToolbarContent(closeAfter);
        return;
    }
    copyCurrentViewportWithOptions(tasksFor(ExportTrigger::PinnedCopy), closeAfter);
}

void ScreenshotPinnedWindow::copyCurrentViewportWithOptions(CopyOutputOptions output,
                                                            bool closeAfter) {
    if (m_closing)
        return;
    const auto publicationId = beginCopyRequest(closeAfter);
    const QPointer<ScreenshotPinnedWindow> receiver(this);
    requestRenderedImageSnapshot(
        [receiver, output, publicationId](ScreenshotPinnedImageSnapshot snapshot) {
            if (!receiver || receiver->m_closing || receiver->m_copyPublicationId != publicationId)
                return;
            if (!snapshot.source.isValid() || !snapshot.error.isEmpty()) {
                showPinnedRecognitionMessage(
                    receiver, translatePinnedText("The pinned image could not be prepared"), true);
                return;
            }
            receiver->copyRenderedImage(
                std::make_shared<ScreenshotExportArtifact>(std::move(snapshot.source)), output,
                publicationId);
        });
}

void ScreenshotPinnedWindow::copyRenderedImage(std::shared_ptr<ScreenshotExportArtifact> artifact) {
    if (m_closing || !artifact)
        return;
    const auto output = tasksFor(ExportTrigger::PinnedCopy);
    const auto publicationId = beginCopyRequest();
    copyRenderedImage(std::move(artifact), output, publicationId);
}

void ScreenshotPinnedWindow::copyRenderedImage(
    std::shared_ptr<ScreenshotExportArtifact> artifact, const CopyOutputOptions& output,
    ScreenshotClipboardService::PublicationId publicationId) {
    if (m_closing || !artifact || m_copyPublicationId != publicationId)
        return;
    m_exportArtifact = artifact;
    const auto current = [this, artifact] { return !m_closing && m_exportArtifact == artifact; };
    const auto finish = [this, current] {
        if (current())
            m_exportArtifact.reset();
    };
    const auto copyError = [this](const QString& error) {
        showPinnedRecognitionMessage(
            this,
            QCoreApplication::translate("ScreenshotPinnedWindow",
                                        "The pinned image could not be copied: %1")
                .arg(error),
            true);
    };
    const auto committed = [this, artifact, output, current, finish, publicationId,
                            copyError](ScreenshotClipboardCommitResult result,
                                       ScreenshotEncodedExport file) {
        if (!current())
            return;
        finish();
        if (result.published())
            runTasks(output, artifact, std::move(file), {}, publicationId);
        else if (!result.succeeded() &&
                 result.failure != ScreenshotClipboardCommitFailure::Cancelled)
            copyError(result.errorString());
    };
    const auto& options = output.options;
    const auto prepared =
        [this, current, finish, copyError, committed, format = options.format,
         reusePng = (output.selected.testFlag(ExportTask::AutoSave) || output.cloud) &&
                    artifact->clipboardMatchesFileEncoding(options.format, options.encoding),
         publicationId](ScreenshotExportClipboardResult result) {
            if (!current())
                return;
            if (!result.succeeded()) {
                copyError(result.error);
                finish();
                return;
            }
            const auto file = ScreenshotEncodedExport::fromClipboard(result, format, reusePng);
            m_clipboardCommit = ScreenshotClipboardService::commit(
                QApplication::clipboard(), this, std::move(result.payload), publicationId,
                [committed, file](auto commit) { committed(commit, file); });
            if (!m_clipboardCommit.isValid()) {
                copyError(translatePinnedText("The pinned image copy could not be started"));
                finish();
            }
        };
    const bool started = output.clipboardFile
                             ? artifact->requestClipboardFile(
                                   this, options.format, options.filenameFormat, options.encoding,
                                   prepared, options.pdf, output.requestedAt)
                             : artifact->requestClipboard(this, prepared);
    if (!started) {
        copyError(translatePinnedText("The pinned image copy could not be started"));
        finish();
    }
}

bool ScreenshotPinnedWindow::activateTextTranslation(Transition transition) {
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    updateTextType(snow_shot::storage::PinnedTextType::TranslationResults);
    m_preferCachedTranslation = false;
    m_automationRecognition = false;
    if (m_closing || m_recognitionSession == nullptr ||
        (!m_ocrSupported && !m_formattedTextAvailable)) {
        m_translateAfterRecognition = false;
        return false;
    }
    m_translateAfterRecognition = true;
    if (!activateRecognitionMode(
            static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text), transition)) {
        m_translateAfterRecognition = false;
        return false;
    }
    if (m_editController != nullptr && m_editController->toolbarHost() != nullptr) {
        m_editController->toolbarHost()->setActiveTool(
            ScreenshotToolPalette::Tool::TextTranslation);
    }
    completePendingTextTranslation();
    return true;
#else
    Q_UNUSED(transition);
    return false;
#endif
}

void ScreenshotPinnedWindow::copyOriginalContent() {
    if (isLiveWindow() || m_closing)
        return;
    const auto publicationId = beginCopyRequest();
    if (!m_originalClipboardContent.isEmpty()) {
        auto mimeData = std::make_unique<QMimeData>();
        if (!m_originalClipboardContent.html.isEmpty()) {
            mimeData->setHtml(m_originalClipboardContent.html);
        }
        if (!m_originalClipboardContent.text.isEmpty()) {
            mimeData->setText(m_originalClipboardContent.text);
        }
        if (!m_originalClipboardContent.localFilePath.isEmpty()) {
            mimeData->setUrls({QUrl::fromLocalFile(m_originalClipboardContent.localFilePath)});
        }
        publishCopyMime(std::move(mimeData), publicationId);
        return;
    }
    copyOriginalImage(publicationId);
}

void ScreenshotPinnedWindow::copyOriginalImage(
    ScreenshotClipboardService::PublicationId publicationId) {
    if (m_closing || m_copyPublicationId != publicationId)
        return;
    if (m_originalImage.isNull()) {
        const QPointer<ScreenshotPinnedWindow> receiver(this);
        const auto generation = m_presentationGeneration;
        const auto replacement = m_contentReplacementGeneration;
        requestMaterializedImage([receiver, generation, replacement,
                                  publicationId](bool succeeded) {
            if (!receiver || receiver->m_closing ||
                receiver->m_presentationGeneration != generation ||
                receiver->m_contentReplacementGeneration != replacement ||
                receiver->m_copyPublicationId != publicationId)
                return;
            if (succeeded) {
                receiver->copyOriginalImage(publicationId);
            } else {
                showPinnedRecognitionMessage(
                    receiver, translatePinnedText("The pinned image could not be prepared"), true);
            }
        });
        return;
    }
    auto artifact = std::make_shared<ScreenshotExportArtifact>(
        ScreenshotExportSource::fromImage(m_originalImage));
    m_exportArtifact = artifact;
    if (!artifact->requestClipboard(
            this, [this, artifact, publicationId](ScreenshotExportClipboardResult result) mutable {
                if (m_exportArtifact == artifact && !m_closing) {
                    commitClipboardPayload(std::move(result.payload), publicationId);
                    m_exportArtifact.reset();
                }
            })) {
        if (m_exportArtifact == artifact) {
            m_exportArtifact.reset();
        }
        showPinnedRecognitionMessage(
            this, translatePinnedText("The pinned image copy could not be started"), true);
    }
}

void ScreenshotPinnedWindow::requestRenderedImageSnapshot(
    std::function<void(ScreenshotPinnedImageSnapshot)> ready, ScreenshotPinnedRenderMode mode) {
    requestRenderedImageSnapshot(std::move(ready), mode,
                                 snow_shot::storage::pinnedImageExportOptions());
}

void ScreenshotPinnedWindow::requestRenderedImageSnapshot(
    std::function<void(ScreenshotPinnedImageSnapshot)> ready, ScreenshotPinnedRenderMode mode,
    ExportOptions options) {
    requestViewportSnapshot(mode == ScreenshotPinnedRenderMode::SourceResolution
                                ? ViewportExportMode::SourceResolution
                                : ViewportExportMode::Complete,
                            std::move(ready), options);
}

void ScreenshotPinnedWindow::requestViewportSnapshot(
    ViewportExportMode mode, std::function<void(ScreenshotPinnedImageSnapshot)> ready,
    ExportOptions options) {
    if (!ready)
        return;
    struct Pending final {
        std::function<void(ScreenshotPinnedImageSnapshot)> ready;
        QMetaObject::Connection invalidated;
        QMetaObject::Connection destroyed;
    };
    auto pending = std::make_shared<Pending>();
    pending->ready = std::move(ready);
    const auto finish = [pending](ScreenshotPinnedImageSnapshot snapshot) {
        // Disconnecting can release the slot that owns this closure. Keep the state alive and
        // clear its completion before disconnecting or invoking code that can reenter us.
        const auto state = pending;
        auto callback = std::exchange(state->ready, {});
        if (!callback)
            return;
        QObject::disconnect(state->invalidated);
        QObject::disconnect(state->destroyed);
        callback(std::move(snapshot));
    };
    const auto fail = [finish] {
        ScreenshotPinnedImageSnapshot snapshot;
        snapshot.error = translatePinnedText("The pinned image could not be prepared");
        finish(std::move(snapshot));
    };
    if (m_closing || m_destroying) {
        fail();
        return;
    }
    // Ready pins, including animations, freeze their published frame immediately.
    if (isLiveWindow() ||
        (!m_imageLoader && !m_originalImage.isNull() && m_firstContentFramePublished)) {
        finish(renderedImageSnapshot(mode, options));
        return;
    }
    // A pin that needs materialization has no displayed recognition pixels to freeze.
    const auto exportMode =
        mode == ViewportExportMode::ImageOutput ? ViewportExportMode::StandardComposite : mode;
    pending->invalidated =
        connect(this, &ScreenshotPinnedWindow::renderedImageSnapshotInvalidated, qApp, fail);
    pending->destroyed = connect(this, &QObject::destroyed, qApp, fail);
    const auto generation = m_presentationGeneration;
    const auto replacement = m_contentReplacementGeneration;
    const QPointer<ScreenshotPinnedWindow> receiver(this);
    auto materialized = [receiver, pending, generation, replacement, exportMode, options, finish,
                         fail](bool success) {
        if (!pending->ready)
            return;
        if (!success || !receiver || receiver->m_closing || receiver->m_destroying ||
            receiver->m_presentationGeneration != generation ||
            receiver->m_contentReplacementGeneration != replacement) {
            fail();
            return;
        }
        finish(receiver->renderedImageSnapshot(exportMode, options));
    };
    if (!m_imageLoader && !m_originalImage.isNull() && m_firstFramePaintPending) {
        m_materializationCallbacks.push_back(std::move(materialized));
    } else {
        requestMaterializedImage(std::move(materialized));
    }
}

ScreenshotPinnedImageSnapshot ScreenshotPinnedWindow::stitchingSnapshot() {
    if (isLiveWindow())
        return {};
    return renderedImageSnapshot(ViewportExportMode::Complete,
                                 snow_shot::storage::pinnedImageExportOptions());
}

ScreenshotPinnedImageSnapshot ScreenshotPinnedWindow::splittingSnapshot() {
    auto snapshot = renderedImageSnapshot(ViewportExportMode::SourceResolution,
                                          snow_shot::storage::pinnedImageExportOptions());
    if (!snapshot.error.isEmpty())
        snapshot.error = QCoreApplication::translate(
            "ImageSplitWindow",
            QT_TRANSLATE_NOOP("ImageSplitWindow",
                              "The image is too large or there is not enough memory to load it"));
    return snapshot;
}

std::shared_ptr<ScreenshotExportArtifact> ScreenshotPinnedWindow::fileSaveArtifact() {
    return viewportArtifact();
}

void ScreenshotPinnedWindow::requestImageOutputArtifact(
    std::function<void(std::shared_ptr<ScreenshotExportArtifact>)> ready) {
    requestImageOutputArtifact(std::move(ready), snow_shot::storage::pinnedImageExportOptions());
}

void ScreenshotPinnedWindow::requestImageOutputArtifact(
    std::function<void(std::shared_ptr<ScreenshotExportArtifact>)> ready, ExportOptions options) {
    requestViewportSnapshot(
        ViewportExportMode::ImageOutput,
        [ready = std::move(ready)](auto snapshot) {
            ready(snapshot.source.isValid()
                      ? std::make_shared<ScreenshotExportArtifact>(std::move(snapshot.source))
                      : nullptr);
        },
        options);
}

bool ScreenshotPinnedWindow::imageEditingOutputAvailable() const {
    return m_editController && m_editController->editMode() && !m_printPending &&
           !m_recognitionSavePending && !property("saveDialogOpen").toBool() &&
           menuCommandAvailable(MenuCommand::ImageEditing);
}

bool ScreenshotPinnedWindow::openImageOutputInEditor() {
    if (!imageEditingOutputAvailable())
        return false;
    requestImageOutputArtifact([receiver = QPointer(this), presentation = m_presentationGeneration,
                                replacement = m_contentReplacementGeneration](auto artifact) {
        if (!receiver || receiver->m_closing ||
            receiver->m_presentationGeneration != presentation ||
            receiver->m_contentReplacementGeneration != replacement)
            return;
        const auto source = ScreenshotExportSource::fromArtifact(std::move(artifact));
        if (source.isValid()) {
            emit receiver->imageEditingOutputRequested(source);
        } else {
            showPinnedRecognitionMessage(
                receiver, translatePinnedText("The pinned image could not be prepared"), true);
        }
    });
    return true;
}

void ScreenshotPinnedWindow::quickSave() {
    if (isLiveWindow())
        return;
    if (m_closing || m_printPending || m_quickSavePending || m_recognitionSavePending ||
        property("saveDialogOpen").toBool())
        return;
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                     \
    SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    const QPointer<ScreenshotPinnedWindow> snapshotLifetime(this);
    const auto fileSnapshot =
        m_recognitionSession != nullptr ? m_recognitionSession->fileExportSnapshot() : std::nullopt;
    if (!snapshotLifetime)
        return;
    if (fileSnapshot) {
        if (fileSnapshot->isMissingTableResult()) {
            showPinnedRecognitionMessage(this, ScreenshotRecognitionFileExport::noResultMessage(),
                                         true);
            return;
        }
        const snow_shot::storage::ScreenshotSettings settings;
        const QDateTime timestamp = QDateTime::currentDateTime();
        saveRecognitionSnapshot(*fileSnapshot,
                                snow_shot::storage::expandScreenshotExportDirectory(
                                    settings.imageSaveDirectory(), timestamp),
                                ScreenshotImageFileService::suggestedBaseName(
                                    settings.autoSaveFilenameFormat(), timestamp),
                                true);
        return;
    }
#endif
    const auto tasks = tasksFor(ExportTrigger::PinnedSave);
    m_quickSavePending = true;
    requestImageOutputArtifact([receiver = QPointer(this), tasks](auto artifact) {
        if (receiver)
            receiver->quickSavePreparedImage(std::move(artifact), tasks);
    });
}

void ScreenshotPinnedWindow::quickSavePreparedImage(
    std::shared_ptr<ScreenshotExportArtifact> artifact, const ScreenshotExportTasks& tasks) {
    if (m_closing || m_printPending || m_recognitionSavePending ||
        property("saveDialogOpen").toBool()) {
        m_quickSavePending = false;
        return;
    }
    if (!artifact) {
        m_quickSavePending = false;
        showPinnedRecognitionMessage(
            this, translatePinnedText("The pinned image could not be prepared"), true);
        return;
    }
    m_quickSaveArtifact = artifact;
    const auto complete = [this, artifact, tasks](ScreenshotExportTaskResult result) {
        if (m_closing || m_quickSaveArtifact != artifact)
            return;
        m_quickSaveArtifact.reset();
        m_quickSavePending = false;
        if (result.succeeded())
            runTasks(tasks, {},
                     ScreenshotEncodedExport::fromSave(
                         result, ScreenshotImageFileService::formatForPath(result.savedPath)
                                     .value_or(tasks.options.format)));
        if (!result.succeeded() && result.failureStage != ScreenshotExportFailureStage::Cancelled) {
            showPinnedRecognitionMessage(
                this,
                QCoreApplication::translate("ScreenshotController",
                                            "The screenshot could not be saved: %1")
                    .arg(result.error),
                true);
        }
    };
    if (!artifact->requestQuickSave(this, complete, {}, tasks.cloud.has_value())) {
        complete(ScreenshotExportTaskResult::failure(
            ScreenshotExportFailureStage::Queue,
            QCoreApplication::translate("ScreenshotController",
                                        "The screenshot export queue is full")));
    }
}

#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                     \
    SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_TABLE_RECOGNITION
void ScreenshotPinnedWindow::saveRecognitionSnapshot(ScreenshotRecognitionFileSnapshot snapshot,
                                                     QString path, QString baseName,
                                                     bool automatic) {
    m_recognitionSaveJob.cancel();
    const auto generation = ++m_recognitionSaveGeneration;
    m_recognitionSavePending = true;
    auto complete = [this, generation, automatic](ScreenshotExportTaskResult result) {
        if (m_closing || generation != m_recognitionSaveGeneration)
            return;
        m_recognitionSaveJob = {};
        m_recognitionSavePending = false;
        if (result.succeeded()) {
            if (!automatic)
                static_cast<void>(
                    snow_shot::storage::ScreenshotSettings().setLastManualSaveDirectory(
                        QFileInfo(result.savedPath).absolutePath()));
        } else if (result.failureStage != ScreenshotExportFailureStage::Cancelled) {
            showPinnedRecognitionMessage(
                this,
                QCoreApplication::translate("ScreenshotController",
                                            "The recognition result could not be saved: %1")
                    .arg(result.error),
                true);
        }
    };
    // Table ZIP/XML expansion varies with cell text. Admit it exclusively until streaming
    // workbook serialization provides a tighter bound; text exports have bounded UTF-8 copies.
    const qint64 workingBytes =
        snapshot.kind == ScreenshotRecognitionFileKind::Table
            ? std::numeric_limits<qint64>::max()
            : std::min(qint64((std::numeric_limits<qint64>::max() - 2 * 1024 * 1024) / 12),
                       qint64(snapshot.source.size())) *
                      12 +
                  2 * 1024 * 1024;
    m_recognitionSaveJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [snapshot = std::move(snapshot), path = std::move(path), baseName = std::move(baseName),
         automatic](const ScreenshotExportCancellation& cancellation) {
            auto cancelled = [&] { return cancellation.isCancellationRequested(); };
            const auto saved =
                automatic
                    ? ScreenshotRecognitionFileExport::quickSave(snapshot, path, baseName,
                                                                 cancelled)
                    : ScreenshotRecognitionFileExport::saveToPath(snapshot, path, true, cancelled);
            if (!saved.succeeded())
                return ScreenshotExportTaskResult::failure(
                    saved.wasCancelled ? ScreenshotExportFailureStage::Cancelled
                                       : ScreenshotExportFailureStage::File,
                    saved.error);
            ScreenshotExportTaskResult result;
            result.savedPath = saved.path;
            return result;
        },
        complete, workingBytes);
    if (!m_recognitionSaveJob.isValid())
        complete(ScreenshotExportTaskResult::failure(
            ScreenshotExportFailureStage::Queue,
            QCoreApplication::translate("ScreenshotController",
                                        "The screenshot export queue is full")));
}
#endif

void ScreenshotPinnedWindow::cancelContentReplacement() {
    cancelCropPreparation();
    m_exportTaskOwner.reset();
    cancelCloudUpload();
    ++m_contentReplacementGeneration;
    m_contentReplacementJob.cancel();
    m_contentReplacementJob = {};
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    m_clipboardFormulaRenderer.cancel();
#endif
    m_queuedAnimationReplacement.reset();
}

bool ScreenshotPinnedWindow::blocksMemoryTrimming() const {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (m_clipboardFormulaRenderer.active())
        return true;
#endif
    if (m_animationPlayback &&
        (m_animationPlayback->effectivePlaying() || m_animationPlayback->busy()))
        return true;
    if (m_closing || !m_firstContentFramePublished || m_materializationLoading ||
        m_deferredPresentationSetupScheduled || m_firstFramePaintPending ||
        (m_editController && m_editController->editMode()) || m_hiddenTextSelection ||
        m_systemSizingActive || m_windowDragActive || m_auxiliaryWindowInteractionActive ||
        m_selectionGeometryActive || m_interactionPlacement || m_pinchActive || m_fileDragActive ||
        m_cropJob.isValid() || m_exportDragPreparing ||
        (m_dragExport && m_dragExport->dragging()) ||
        (m_surface.geometry() && m_surface.geometry()->hasInteractiveTransaction()) ||
        m_geometryAnimating || m_attentionPending || m_printPending || m_quickSavePending ||
        m_recognitionSavePending || m_cloudUploadPreparing || m_cloudUploadJob)
        return true;
    if (m_hideToTop && m_hideToTop->animation().state() != QAbstractAnimation::Stopped)
        return true;
    for (const auto* animation : findChildren<QAbstractAnimation*>()) {
        if (animation->state() != QAbstractAnimation::Stopped)
            return true;
    }
    return false;
}

bool ScreenshotPinnedWindow::acceptsDrop(const QDropEvent& event) const {
    if (isLiveWindow())
        return false;
    return !(m_dragExport && m_dragExport->dragging()) && m_firstContentFramePublished &&
           !m_originalImage.isNull() && isVisible() && !m_closing && !m_clickThroughActive &&
           event.possibleActions().testFlag(Qt::CopyAction) &&
           acceptsScreenshotDrop(event.mimeData());
}

void ScreenshotPinnedWindow::setFileDragActive(bool active) {
    if (m_fileDragActive == active) {
        return;
    }
    m_fileDragActive = active;
    applyRuntimeBorderColor();
}

void ScreenshotPinnedWindow::dragEnterEvent(QDragEnterEvent* event) {
    const bool accepted = acceptsDrop(*event);
    setFileDragActive(accepted);
    if (accepted) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    } else {
        event->ignore();
    }
}

void ScreenshotPinnedWindow::dragMoveEvent(QDragMoveEvent* event) {
    const bool accepted = acceptsDrop(*event);
    setFileDragActive(accepted);
    if (accepted) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
    } else {
        event->ignore();
    }
}

void ScreenshotPinnedWindow::dragLeaveEvent(QDragLeaveEvent* event) {
    setFileDragActive(false);
    event->accept();
}

void ScreenshotPinnedWindow::dropEvent(QDropEvent* event) {
    const bool accepted = acceptsDrop(*event);
    setFileDragActive(false);
    if (!accepted) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    auto paths = screenshotDropFilePaths(event->mimeData());
    if (!paths.isEmpty()) {
        requestContentReplacement(std::move(paths));
    } else {
        requestContentReplacement(
            {}, ScreenshotClipboardContentReader::snapshotMimeData(
                    event->mimeData(), devicePixelRatioF(), palette().color(QPalette::Base)));
    }
}

void ScreenshotPinnedWindow::loadImageFile() {
    if (isLiveWindow())
        return;
    if (!m_firstContentFramePublished || m_closing) {
        return;
    }
    QStringList patterns = ScreenshotClipboardContentReader::supportedFileExtensions();
    for (QString& pattern : patterns) {
        pattern.prepend(QStringLiteral("*."));
    }
    auto* dialog = new QFileDialog(this, tr("Load new content"), QString(),
                                   tr("Supported files (%1)").arg(patterns.join(QLatin1Char(' '))));
    dialog->setObjectName(QStringLiteral("screenshotPinnedLoadImageDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setFileMode(QFileDialog::ExistingFile);
    dialog->setAcceptMode(QFileDialog::AcceptOpen);
    dialog->setWindowModality(Qt::WindowModal);
    connect(dialog, &QFileDialog::fileSelected, this,
            [this](const QString& path) { requestContentReplacement({path}); });
    dialog->open();
}

void ScreenshotPinnedWindow::loadClipboardContent() {
    if (isLiveWindow())
        return;
    if (!m_firstContentFramePublished || m_closing) {
        return;
    }
    const QStringList paths =
        ScreenshotClipboardContentReader::filePathsForImport(m_clipboard->mimeData());
    if (!paths.isEmpty()) {
        requestContentReplacement(paths);
    } else {
        requestContentReplacement({}, m_clipboard->snapshot(devicePixelRatioF()), true);
    }
}

void ScreenshotPinnedWindow::requestContentReplacement(
    QStringList paths, std::optional<ScreenshotClipboardContentSnapshot> snapshot,
    bool clipboardFormula) {
    if (!m_firstContentFramePublished || m_originalImage.isNull() || m_closing) {
        return;
    }
    cancelContentReplacement();
    const auto textStyle = ScreenshotClipboardContentReader::capturePinnedTextStyle();
    const auto colorSwatchStyle = capturePinnedColorSwatchStyle();
    if (snapshot) {
        snapshot->textStyle = textStyle;
        snapshot->colorSwatchStyle = colorSwatchStyle;
    }
    const quint64 generation = m_contentReplacementGeneration;
    const QTransform imageTransform = m_imageTransform;
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    auto content =
        std::make_shared<std::optional<ScreenshotClipboardFormulaRenderer::PreparedContent>>();
#else
    auto content = std::make_shared<std::optional<ScreenshotClipboardContent>>();
#endif
    m_contentReplacementJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [paths = std::move(paths), snapshot = std::move(snapshot), content, imageTransform,
         clipboardFormula, textStyle,
         colorSwatchStyle](const ScreenshotExportCancellation& token) mutable {
            const auto cancelled = [&token]() { return token.isCancellationRequested(); };
            if (!paths.isEmpty()) {
                const auto files =
                    ScreenshotClipboardContentReader::snapshotLocalFiles(paths, cancelled);
                for (const auto& file : files) {
                    if (cancelled()) {
                        break;
                    }
                    ScreenshotClipboardContentSnapshot fileSnapshot;
                    fileSnapshot.localImage = file;
                    fileSnapshot.textStyle = textStyle;
                    fileSnapshot.colorSwatchStyle = colorSwatchStyle;
                    *content = ScreenshotClipboardContentReader::decode(std::move(fileSnapshot),
                                                                        cancelled);
                    if (content->has_value()) {
                        break;
                    }
                }
            } else if (snapshot.has_value()) {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
                if (clipboardFormula)
                    *content = ScreenshotClipboardFormulaRenderer::prepare(std::move(*snapshot),
                                                                           cancelled);
                else
#else
                Q_UNUSED(clipboardFormula);
#endif
                    *content =
                        ScreenshotClipboardContentReader::decode(std::move(*snapshot), cancelled);
            }
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
            auto* decoded = content->has_value()
                                ? std::get_if<ScreenshotClipboardContent>(&content->value())
                                : nullptr;
#else
            auto* decoded = content->has_value() ? &content->value() : nullptr;
#endif
            if (decoded && !ScreenshotClipboardContentReader::prepareAnimationDisplay(
                               *decoded, imageTransform, cancelled))
                content->reset();
            return ScreenshotExportTaskResult{};
        },
        [this, generation, content, clipboardFormula](const ScreenshotExportTaskResult& result) {
            if (m_closing || generation != m_contentReplacementGeneration) {
                return;
            }
            m_contentReplacementJob = {};
            if (!result.succeeded() || !content->has_value()) {
                showPinnedRecognitionMessage(this, tr("The new content could not be loaded"), true);
                return;
            }
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
            if (clipboardFormula) {
                m_clipboardFormulaRenderer.convert(
                    std::move(**content), devicePixelRatioF(),
                    [this, generation](std::optional<ScreenshotClipboardContent> decoded) {
                        if (m_closing || generation != m_contentReplacementGeneration)
                            return;
                        if (decoded)
                            finishContentReplacement(std::move(*decoded), generation);
                        else
                            showPinnedRecognitionMessage(
                                this, tr("The new content could not be loaded"), true);
                    });
                return;
            }
            finishContentReplacement(std::get<ScreenshotClipboardContent>(std::move(**content)),
                                     generation);
#else
            Q_UNUSED(clipboardFormula);
            finishContentReplacement(std::move(**content), generation);
#endif
        });
    if (!m_contentReplacementJob.isValid()) {
        showPinnedRecognitionMessage(this, tr("The new content could not be loaded"), true);
    }
}

void ScreenshotPinnedWindow::finishContentReplacement(ScreenshotClipboardContent content,
                                                      quint64 generation) {
    if (m_closing || generation != m_contentReplacementGeneration)
        return;
    if (animationTransformPending()) {
        m_queuedAnimationReplacement = std::move(content);
        return;
    }
    const QTransform transform = normalizedImageTransform(m_imageTransform, content.image.size());
    if (content.animationSource && content.animationSource->isAnimated() &&
        !transform.isIdentity() &&
        (content.preparedDisplayImage.isNull() || content.preparedImageTransform != transform)) {
        auto prepared = std::make_shared<ScreenshotClipboardContent>(std::move(content));
        const QTransform activeTransform = m_imageTransform;
        m_contentReplacementJob = ScreenshotExportCoordinator::shared().submit(
            this, ScreenshotExportCoordinator::Priority::Foreground,
            [prepared, activeTransform](const ScreenshotExportCancellation& token) {
                if (!ScreenshotClipboardContentReader::prepareAnimationDisplay(
                        *prepared, activeTransform,
                        [&token] { return token.isCancellationRequested(); }))
                    prepared->image = {};
                return ScreenshotExportTaskResult{};
            },
            [this, prepared, generation](const ScreenshotExportTaskResult& result) {
                if (m_closing || generation != m_contentReplacementGeneration)
                    return;
                m_contentReplacementJob = {};
                if (!result.succeeded() || !prepared->isValid()) {
                    showPinnedRecognitionMessage(this, tr("The new content could not be loaded"),
                                                 true);
                    return;
                }
                finishContentReplacement(std::move(*prepared), generation);
            });
        if (m_contentReplacementJob.isValid())
            return;
    } else {
        bool rejectedByLock = false;
        if (replaceContent(std::move(content), &rejectedByLock) || rejectedByLock)
            return;
    }
    showPinnedRecognitionMessage(this, tr("The new content could not be loaded"), true);
}

void ScreenshotPinnedWindow::finishQueuedContentReplacement() {
    if (!m_queuedAnimationReplacement || animationTransformPending())
        return;
    auto content =
        std::make_shared<ScreenshotClipboardContent>(std::move(*m_queuedAnimationReplacement));
    m_queuedAnimationReplacement.reset();
    const quint64 generation = m_contentReplacementGeneration;
    // Finish outside the transform's scoped geometry rollback, including failure.
    static_cast<void>(QMetaObject::invokeMethod(
        this,
        [this, content, generation] { finishContentReplacement(std::move(*content), generation); },
        Qt::QueuedConnection));
}

bool ScreenshotPinnedWindow::replaceContent(ScreenshotClipboardContent content,
                                            bool* rejectedByLock) {
    if (isLiveWindow())
        return false;
    if (rejectedByLock)
        *rejectedByLock = false;
    if (!content.isValid() || m_originalImage.isNull() || m_closing || m_cropJob.isValid() ||
        animationTransformPending() || !m_firstContentFramePublished) {
        return false;
    }
    const QSize replacementWindowSize = pinned_platform::pinnedImageWindowSize(
        content.image,
        content.isFormattedText() ? content.formattedTextDevicePixelRatio : devicePixelRatioF());
    if (content.image.devicePixelRatio() != 1.0 && !snowCanvasDetachImage(content.image))
        return false;
    content.image.setDevicePixelRatio(1.0);
    const QTransform transform = normalizedImageTransform(m_imageTransform, content.image.size());
    QImage transformed;
    if (content.animationSource && content.animationSource->isAnimated()) {
        if (!content.preparedDisplayImage.isNull() && content.preparedImageTransform == transform)
            transformed = content.preparedDisplayImage;
        else if (transform.isIdentity())
            transformed = content.animationSource->firstDisplayFrame;
    } else {
        transformed = ScreenshotResultCompositor::normalizeImage(
            snowCanvasTransformImage(content.image, transform, Qt::SmoothTransformation));
    }
    if (transformed.isNull()) {
        return false;
    }

    QRectF sourceRect = m_canvasSourceRect;
    QRectF backgroundRect = m_backgroundCanvasRect;
    QSize initialSize = m_initialWindowSize;
    QRect expandedGeometry =
        m_thumbnailMode ? m_preThumbnailNativeGeometry : authoritativeNativeGeometry();
    const bool logicalGeometry = pinned_platform::kPinnedGeometryUnits ==
                                 pinned_platform::PinnedGeometryUnits::LogicalPixels;
    const bool sizeChanged = m_cropRect || content.image.size() != m_originalImage.size() ||
                             (logicalGeometry && replacementWindowSize != initialSize);
    if (sizeChanged) {
        const qreal scaleX = logicalGeometry ? sourceRect.width() * replacementWindowSize.width() /
                                                   initialSize.width() / content.image.width()
                                             : sourceRect.width() / m_originalImage.width();
        const qreal scaleY = logicalGeometry
                                 ? sourceRect.height() * replacementWindowSize.height() /
                                       initialSize.height() / content.image.height()
                                 : sourceRect.height() / m_originalImage.height();
        sourceRect.setSize(QSizeF(content.image.width() * scaleX, content.image.height() * scaleY));
        backgroundRect.setSize(QSizeF(transformed.width() * scaleX, transformed.height() * scaleY));
        const QSize oldOriented =
            m_quarterTurns % 2 ? m_initialWindowSize.transposed() : m_initialWindowSize;
        QSize orientedSize(std::max(1, qRound(oldOriented.width() * backgroundRect.width() /
                                              m_backgroundCanvasRect.width())),
                           std::max(1, qRound(oldOriented.height() * backgroundRect.height() /
                                              m_backgroundCanvasRect.height())));
        initialSize = (m_quarterTurns % 2) != 0 ? orientedSize.transposed() : orientedSize;
        expandedGeometry.setSize(snow_shot::presentation::pinnedOuterSize(
            QSize(std::max(1, qRound(orientedSize.width() * m_scalePercent / 100.0)),
                  std::max(1, qRound(orientedSize.height() * m_scalePercent / 100.0)))));
        if (rejectLockedGeometryChange(expandedGeometry)) {
            if (rejectedByLock)
                *rejectedByLock = true;
            return false;
        }
        if (!m_thumbnailMode && expandedGeometry != authoritativeNativeGeometry() &&
            !applyWindowGeometry(expandedGeometry, GeometryMutation::ContentReplacement)) {
            return false;
        }
    }

    // No fallible work follows the geometry transaction. Keep the live drawing
    // document: its coordinates, selection, and undo history belong to this pin.
    m_cropRect.reset();
    m_exactInitialWindowSize = {};
    const bool wasAnimated = animatedImage();
    if (!wasAnimated)
        m_staticAutomaticTextRecognition = m_automaticTextRecognition;
    m_requestedAnimationTransform.reset();
    m_animationTransformSnapshot.reset();
    // The replacement has accepted the current orientation and geometry. Old
    // playback retirement must not roll back its unpainted transform snapshot.
    if (m_animationPlayback)
        m_animationPlayback->clear();
    m_animationSource = std::move(content.animationSource);
    m_automaticTextRecognition = !animatedImage() && m_staticAutomaticTextRecognition;
    if (animatedImage()) {
        setEditMode(false);
        delete m_editController;
        m_editController = nullptr;
        m_canvas->setInteractionEnabled(false);
        m_editButton->hide();
    }
    if (wasAnimated != animatedImage() && m_contextMenu)
        m_contextMenu->dismissPopup();
    if (m_geometryAnimation != nullptr) {
        m_geometryAnimation->stop();
    }
    m_geometryAnimating = false;
    invalidatePendingCopy();
    m_fileSaveJob.cancel();
    m_fileSaveJob = {};
    m_recognitionSaveJob.cancel();
    m_recognitionSaveJob = {};
    ++m_recognitionSaveGeneration;
    m_recognitionSavePending = false;
    if (m_quickSaveArtifact != nullptr) {
        m_quickSaveArtifact->cancel();
        m_quickSaveArtifact.reset();
    }
    m_quickSavePending = false;
    m_exportTaskOwner.reset();
    cancelCloudUpload();
    ++m_presentationGeneration;
    m_pinnedRenderCache.reset();
    cancelPendingEdit();
    m_deferredPresentationSetupScheduled = false;
    clearTextAnnotations();
    stopRecognition();
    m_recognitionResults = {};
    m_originalOcrPresentation.reset();
    m_displayOcrPresentation.reset();
    m_ocrReady = false;
    m_ocrMode = false;
    m_hiddenTextSelection = false;
    m_initialTextDisplay.reset();
    m_translateAfterRecognition = false;
    m_recognitionTargetReady = false;
    m_checkerboardEnabled = !content.isFormattedText() && content.image.hasAlphaChannel();
    m_originalImage = std::move(content.image);
    m_originalPixelSize = m_originalImage.size();
    m_transformedImage = std::move(transformed);
    m_imageTransform = transform;
    m_formattedTextDocument = std::move(content.formattedDocument);
    m_formattedPlainText = std::move(content.plainText);
    m_formattedTextAvailable = m_formattedTextDocument != nullptr;
    m_formattedTextDevicePixelRatio =
        m_formattedTextAvailable ? content.formattedTextDevicePixelRatio : 1.0;
    m_firstCreationTextDpi = m_formattedTextDevicePixelRatio;
    m_originalClipboardContent = std::move(content.originalContent);
    if (!m_persistenceEnabled || !m_replacementPersistenceWriter)
        m_originalClipboardContent.localFileBytes.clear();
    m_ocrSupported = !animatedImage() && screenshotOcrImageWithinPixelLimit(m_originalPixelSize);
    m_canvasSourceRect = sourceRect;
    m_backgroundCanvasRect = backgroundRect;
    m_initialWindowSize = initialSize;
    if (sizeChanged) {
        m_preserveScaleForSettledGeometry = true;
        if (m_thumbnailMode) {
            m_preThumbnailNativeGeometry = expandedGeometry;
            if (m_preThumbnailPlacement.isValid())
                m_preThumbnailPlacement.windowSize = expandedGeometry.size();
            else if (screen() != nullptr)
                m_preThumbnailPlacement =
                    pinned_platform::pinnedPlacement(expandedGeometry, *screen());
        }
    }
    m_imageSource = ScreenshotImageSource::fromImage(m_transformedImage, backgroundRect);
    m_borderAppearance.reset();
    ++m_persistenceSourceRevision;
    // The renderer revision invalidates the canvas's retained filter sources,
    // including replacements with identical geometry and unchanged annotations.
    m_screenshotRenderer->setImageSource(m_imageSource);
    m_screenshotRenderer->setPinnedResultSurface(backgroundRect);
    refreshColorSwatch();
    m_canvas->setCanvasContentVisible(true);
    updateCanvasViewport();
    updateControlsGeometry();
    if (m_editController != nullptr) {
        m_editController->updatePlacement();
    }
    if (animatedImage()) {
        m_recognitionSession.reset();
        if (m_recognitionContent) {
            delete m_recognitionContent;
            m_recognitionContent = nullptr;
        }
        m_screenshotRenderer->clearOcrPresentation();
    } else if (!m_recognitionSession) {
        configureRecognitionSession();
        ensureRecognitionProviders();
    }
    configureAnimationPlayback();
    configureRecognitionTarget();
    notifyBatchClipboardTextChanged();
    scheduleDeferredPresentationSetup();
    refreshContextMenu();
    schedulePersistence();
    if (!m_originalClipboardContent.localFileBytes.isEmpty() && m_persistenceTimer &&
        m_persistenceTimer->isActive())
        persistNow();
    return true;
}

void ScreenshotPinnedWindow::printContent() {
    if (isLiveWindow())
        return;
    auto& service = m_printService ? *m_printService : ScreenshotPrintService::shared();
    if (m_closing || m_printPending || property("saveDialogOpen").toBool() || service.busy() ||
        adqt::widgets::detail::blockingModalWindow(windowHandle()))
        return;
    m_printPending = true;
    setProperty("saveDialogOpen", true);
    const auto suspension = m_shortcutManager->suspendInput();
    const quint64 generation = m_presentationGeneration;
    const quint64 replacement = m_contentReplacementGeneration;
    snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.print"),
                                     QStringLiteral("print.snapshot_requested"),
                                     {{QStringLiteral("request_kind"), QStringLiteral("pinned")},
                                      {QStringLiteral("operation"), QString::number(replacement)}});
    const QPointer<ScreenshotPinnedWindow> receiver(this);
    const QPointer<ScreenshotPrintService> printer(&service);
    const QPointer shortcuts(m_shortcutManager.get());
    const auto completed = std::make_shared<bool>(false);
    const auto tasks = tasksFor(ExportTrigger::PinnedPrint);
    const auto original =
        tasks.selected.testFlag(ExportTask::CopyImage) ? std::make_shared<QImage>() : nullptr;
    const QPointer<QWidget> previousFocus(QApplication::focusWidget());
    const auto interactionGuard = std::make_shared<ScreenshotPrintInteractionGuard>(
        QList<QWidget*>{this, m_editController ? m_editController->toolbarWindow() : nullptr});
    // Printing blocks input without the move/resize lifecycle that hides and re-anchors the
    // toolbar.
    updateOriginalImagePreviewVisibility();
    const auto finished = [receiver, shortcuts, tasks, original, previousFocus, suspension,
                           generation, replacement, completed,
                           interactionGuard](ScreenshotPrintService::Result result) {
        if (std::exchange(*completed, true))
            return;
        if (result.status == ScreenshotPrintService::Status::Failed)
            snow_shot::diagnostics::logEvent(
                QStringLiteral("snow_shot.print"), QStringLiteral("print.pinned_failed"),
                {{QStringLiteral("request_kind"), QStringLiteral("pinned")}}, QtWarningMsg);
        interactionGuard->release();
        if (!receiver || !shortcuts || receiver->m_destroying)
            return;
        receiver->m_printPending = false;
        receiver->setProperty("saveDialogOpen", false);
        shortcuts->resumeInput(suspension);
        receiver->updateOriginalImagePreviewVisibility();
        if (receiver->m_closing || receiver->m_presentationGeneration != generation ||
            receiver->m_contentReplacementGeneration != replacement)
            return;
        if (result.status == ScreenshotPrintService::Status::Submitted) {
            const auto source = original ? std::make_shared<ScreenshotExportArtifact>(
                                               ScreenshotExportSource::fromImage(*original))
                                         : nullptr;
            receiver->runTasks(tasks, source, {}, std::move(result.submittedImage));
        }
        if (!receiver || !receiver->isVisible())
            return;
        receiver->activateWindow();
        if (previousFocus && previousFocus->isVisible())
            previousFocus->setFocus(Qt::OtherFocusReason);
        else
            receiver->setFocus(Qt::OtherFocusReason);
        if (result.status == ScreenshotPrintService::Status::Failed)
            showPinnedRecognitionMessage(
                receiver,
                QCoreApplication::translate("ScreenshotPrintService",
                                            "The image could not be printed: %1")
                    .arg(result.error),
                true);
    };
    const auto ready = [receiver, generation, replacement, original, printer, completed,
                        finished](ScreenshotExportImageResult result) {
        if (*completed || !receiver)
            return;
        if (receiver->m_destroying || receiver->m_closing ||
            receiver->m_presentationGeneration != generation ||
            receiver->m_contentReplacementGeneration != replacement) {
            finished({ScreenshotPrintService::Status::Cancelled, {}});
            return;
        }
        if (original)
            *original = result.image;
        const bool snapshotSucceeded = result.succeeded();
        if (!snapshotSucceeded || !printer ||
            !printer->printImage(receiver, receiver, std::move(result.image), finished)) {
            snow_shot::diagnostics::logEvent(
                QStringLiteral("snow_shot.print"), QStringLiteral("print.snapshot_failed"),
                {{QStringLiteral("request_kind"), QStringLiteral("pinned")},
                 {QStringLiteral("operation"), QString::number(replacement)},
                 {QStringLiteral("stage"), !snapshotSucceeded ? QStringLiteral("export_image")
                                           : !printer         ? QStringLiteral("service_destroyed")
                                                      : QStringLiteral("service_rejected")}},
                QtWarningMsg);
            finished({ScreenshotPrintService::Status::Failed,
                      result.error.isEmpty() ? QCoreApplication::translate(
                                                   "ScreenshotPrintService",
                                                   "The image could not be prepared for printing")
                                             : result.error});
        }
    };
    requestNativeExportImage(ready);
}

void ScreenshotPinnedWindow::requestNativeExportImage(
    std::function<void(ScreenshotExportImageResult)> ready) {
    const QPointer<ScreenshotPinnedWindow> receiver(this);
    const auto generation = m_presentationGeneration;
    const auto replacement = m_contentReplacementGeneration;
    requestImageOutputArtifact([receiver, generation, replacement,
                                ready = std::move(ready)](auto artifact) {
        if (!receiver)
            return;
        // Freeze the pixels during the command and start native preparation after the input
        // event. Even a cached raster can become obsolete before the event returns.
        QMetaObject::invokeMethod(
            receiver,
            [receiver, generation, replacement, ready, artifact = std::move(artifact)] {
                if (!receiver)
                    return;
                if (receiver->m_closing || receiver->m_presentationGeneration != generation ||
                    receiver->m_contentReplacementGeneration != replacement) {
                    ready({});
                    return;
                }
                const auto rendered = [receiver, ready](ScreenshotExportImageResult result) {
                    if (!receiver)
                        return;
                    [[maybe_unused]] const auto keepAlive =
                        std::exchange(receiver->m_cancelNativeImageRequest, {});
                    ready(std::move(result));
                };
                if (artifact) {
                    receiver->m_cancelNativeImageRequest = [artifact, ready] {
                        artifact->cancel();
                        ready({});
                    };
                    if (artifact->requestImage(receiver, rendered))
                        return;
                }
                rendered({{},
                          QCoreApplication::translate("ScreenshotPinnedWindow",
                                                      "The pinned image could not be prepared")});
            },
            Qt::QueuedConnection);
    });
}

void ScreenshotPinnedWindow::airDropContent() {
    if (isLiveWindow())
        return;
    using Service = ScreenshotAirDropService;
    auto& service = m_airDropService ? *m_airDropService : Service::shared();
    if (m_closing || m_airDropPending || m_quickSavePending ||
        property("saveDialogOpen").toBool() || service.busy() ||
        adqt::widgets::detail::blockingModalWindow(windowHandle()))
        return;
    m_airDropPending = true;
    setProperty("saveDialogOpen", true);
    const auto suspension = m_shortcutManager->suspendInput();
    const quint64 generation = m_presentationGeneration;
    const quint64 replacement = m_contentReplacementGeneration;
    const QPointer<ScreenshotPinnedWindow> receiver(this);
    const QPointer<Service> sharing(&service);
    const QPointer shortcuts(m_shortcutManager.get());
    const QPointer<QWidget> previousFocus(QApplication::focusWidget());
    const auto interaction = std::make_shared<ScreenshotPrintInteractionGuard>(
        QList<QWidget*>{this, m_editController ? m_editController->toolbarWindow() : nullptr});
    const auto completed = std::make_shared<bool>(false);
    const auto tasks = tasksFor(ExportTrigger::PinnedAirDrop);
    const auto original = (tasks.selected.testFlag(ExportTask::CopyImage) ||
                           tasks.selected.testFlag(ExportTask::AutoSave))
                              ? std::make_shared<QImage>()
                              : nullptr;
    updateOriginalImagePreviewVisibility();
    const auto finished = [receiver, shortcuts, tasks, original, previousFocus, generation,
                           replacement, suspension, interaction,
                           completed](Service::Result result) {
        if (std::exchange(*completed, true))
            return;
        interaction->release();
        if (!receiver || !shortcuts || receiver->m_destroying)
            return;
        receiver->m_airDropPending = false;
        receiver->setProperty("saveDialogOpen", false);
        shortcuts->resumeInput(suspension);
        receiver->updateOriginalImagePreviewVisibility();
        if (receiver->m_closing || receiver->m_presentationGeneration != generation ||
            receiver->m_contentReplacementGeneration != replacement)
            return;
        if (result.status == Service::Status::Shared) {
            const auto source = original ? std::make_shared<ScreenshotExportArtifact>(
                                               ScreenshotExportSource::fromImage(*original))
                                         : nullptr;
            receiver->runTasks(
                tasks, source,
                {result.sharedPath, ScreenshotImageFileFormat::Png, {}, -1, result.fileLifetime});
        }
        if (!receiver || !receiver->isVisible())
            return;
        receiver->activateWindow();
        if (previousFocus && previousFocus->isVisible())
            previousFocus->setFocus(Qt::OtherFocusReason);
        else
            receiver->setFocus(Qt::OtherFocusReason);
        if (result.status == Service::Status::Failed ||
            result.status == Service::Status::Unavailable)
            showPinnedRecognitionMessage(
                receiver,
                QCoreApplication::translate("ScreenshotAirDropService",
                                            "The image could not be shared with AirDrop: %1")
                    .arg(result.error),
                true);
    };
    requestNativeExportImage([receiver, original, sharing, generation, replacement, finished,
                              completed](ScreenshotExportImageResult result) {
        if (*completed || !receiver)
            return;
        if (receiver->m_destroying || receiver->m_closing ||
            receiver->m_presentationGeneration != generation ||
            receiver->m_contentReplacementGeneration != replacement) {
            finished({Service::Status::Cancelled, {}});
            return;
        }
        if (original)
            *original = result.image;
        const QString filename =
            ScreenshotImageFileService::suggestedBaseName(
                snow_shot::storage::ScreenshotSettings().manualSaveFilenameFormat()) +
            QStringLiteral(".png");
        if (!result.succeeded() || !sharing ||
            !sharing->shareImage(receiver, receiver, std::move(result.image), filename, finished))
            finished({Service::Status::Failed,
                      result.error.isEmpty() ? QCoreApplication::translate(
                                                   "ScreenshotAirDropService",
                                                   "The image could not be prepared for AirDrop")
                                             : result.error});
    });
}

void ScreenshotPinnedWindow::cancelCloudUpload() {
    m_cloudUploadPreparing = false;
    if (m_cloudUploadJob)
        m_cloudUploadJob->cancel();
    m_cloudUploadJob.clear();
    ScreenshotMessageService::destroyFor(this, QStringLiteral("cloud-upload"));
    if (m_editController && m_editController->toolbarWindow())
        m_editController->toolbarWindow()->palette()->setCloudUploadBusy(false);
}
void ScreenshotPinnedWindow::uploadToCloud() {
    if (isLiveWindow())
        return;
    if (m_closing || m_cloudUploadPreparing || m_cloudUploadJob || m_printPending ||
        property("saveDialogOpen").toBool())
        return;
    const auto config = ScreenshotCloudUploadService::configuration();
    if (!config)
        return;
    m_cloudUploadPreparing = true;
    if (m_editController && m_editController->toolbarWindow())
        m_editController->toolbarWindow()->palette()->setCloudUploadBusy(true);
    const auto replacement = m_contentReplacementGeneration;
    const auto generation = m_presentationGeneration;
    const auto options = ScreenshotCloudUploadService::currentOptions();
    requestImageOutputArtifact([this, lifetime = QPointer(this), replacement, generation,
                                config = *config, options,
                                tasks = tasksFor(ExportTrigger::PinnedUpload)](auto artifact) {
        if (!lifetime || m_closing || m_contentReplacementGeneration != replacement ||
            m_presentationGeneration != generation)
            return;
        m_cloudUploadPreparing = false;
        if (!artifact) {
            cancelCloudUpload();
            showPinnedRecognitionMessage(this, tr("The pinned image could not be prepared"), true);
            return;
        }
        m_cloudUploadJob =
            ScreenshotCloudUploadService::upload(std::move(artifact), config, options, this);
        ScreenshotMessageService::loadingFor(this, QStringLiteral("cloud-upload"),
                                             tr("Preparing cloud upload..."));
        connect(m_cloudUploadJob, &ScreenshotCloudUploadJob::progress, this, [this](int percent) {
            if (!m_closing)
                ScreenshotMessageService::loadingFor(this, QStringLiteral("cloud-upload"),
                                                     tr("Uploading to cloud... %1%").arg(percent));
        });
        connect(m_cloudUploadJob, &ScreenshotCloudUploadJob::finished, this,
                [this, replacement, generation, tasks](const ScreenshotCloudUploadResult& result) {
                    m_cloudUploadJob.clear();
                    if (m_closing || replacement != m_contentReplacementGeneration ||
                        generation != m_presentationGeneration)
                        return;
                    ScreenshotMessageService::destroyFor(this, QStringLiteral("cloud-upload"));
                    if (m_editController && m_editController->toolbarWindow())
                        m_editController->toolbarWindow()->palette()->setCloudUploadBusy(false);
                    if (result.status == ScreenshotCloudUploadResult::Status::Succeeded) {
                        const QPointer<ScreenshotPinnedWindow> lifetime(this);
                        static_cast<void>(ScreenshotClipboardService::reservePublication());
                        QApplication::clipboard()->setText(result.url.toString(QUrl::FullyEncoded));
                        if (!lifetime || m_closing ||
                            replacement != m_contentReplacementGeneration ||
                            generation != m_presentationGeneration)
                            return;
                        runTasks(tasks, {}, result.file);
                        if (!lifetime)
                            return;
                        adqt::widgets::AdMessage::Request message;
                        message.key = QStringLiteral("cloud-upload");
                        message.content = tr("Uploaded to cloud. Link copied to clipboard");
                        adqt::widgets::AdMessageService::success(std::move(message), this);
                    } else if (result.status == ScreenshotCloudUploadResult::Status::Failed)
                        showPinnedRecognitionMessage(this, result.error, true);
                });
    });
}

void ScreenshotPinnedWindow::saveAsFile() {
    if (!liveCommandAllowed(QStringLiteral("save_as_file")))
        return;
    if (m_closing || m_printPending || m_recognitionSavePending ||
        property("saveDialogOpen").toBool())
        return;
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION ||                     \
    SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    const QPointer<ScreenshotPinnedWindow> snapshotLifetime(this);
    const auto fileSnapshot =
        m_recognitionSession != nullptr ? m_recognitionSession->fileExportSnapshot() : std::nullopt;
    if (!snapshotLifetime)
        return;
    if (fileSnapshot) {
        if (!fileSnapshot->hasContent()) {
            showPinnedRecognitionMessage(this, ScreenshotRecognitionFileExport::noResultMessage(),
                                         true);
            return;
        }
        const snow_shot::storage::ScreenshotSettings settings;
        const QDateTime timestamp = QDateTime::currentDateTime();
        const QString directory = ScreenshotImageFileService::saveDialogDirectory(
            settings.lastManualSaveDirectory(), settings.imageSaveDirectory(), timestamp);
        static_cast<void>(QDir().mkpath(directory));
        const QString initialPath =
            QDir(directory).filePath(snow_shot::storage::composeExportFileName(
                ScreenshotImageFileService::suggestedBaseName(settings.manualSaveFilenameFormat(),
                                                              timestamp),
                QLatin1Char('.') + ScreenshotRecognitionFileExport::extension(fileSnapshot->kind)));
        const QPointer<ScreenshotPinnedWindow> lifetime(this);
        setProperty("saveDialogOpen", true);
        QString selectedFilter;
        QString selectedPath = QFileDialog::getSaveFileName(
            this, translatePinnedText("Save as file"), initialPath,
            ScreenshotRecognitionFileExport::dialogFilter(fileSnapshot->kind), &selectedFilter,
            QFileDialog::DontConfirmOverwrite);
        if (!lifetime)
            return;
        setProperty("saveDialogOpen", false);
        if (m_closing || selectedPath.isEmpty())
            return;
        if (fileSnapshot->document)
            selectedPath = ScreenshotRecognitionFileExport::pathForSelectedFilter(selectedPath,
                                                                                  selectedFilter);
        const QString primaryPath =
            ScreenshotRecognitionFileExport::normalizedPath(selectedPath, fileSnapshot->kind);
        if (!ScreenshotRecognitionFileExport::confirmOverwrite(
                this, ScreenshotRecognitionFileExport::outputPaths(primaryPath, *fileSnapshot)))
            return;
        saveRecognitionSnapshot(*fileSnapshot, primaryPath);
        return;
    }
#endif
    requestImageOutputArtifact([receiver = QPointer(this)](auto artifact) {
        if (receiver)
            receiver->saveImageAsFile(std::move(artifact));
    });
}

void ScreenshotPinnedWindow::saveImageAsFile(std::shared_ptr<ScreenshotExportArtifact> artifact) {
    if (m_closing || m_printPending || m_recognitionSavePending ||
        property("saveDialogOpen").toBool())
        return;
    if (!artifact) {
        showPinnedRecognitionMessage(
            this, translatePinnedText("The pinned image could not be prepared"), true);
        return;
    }
    const snow_shot::storage::ScreenshotSettings outputSettings;
    const auto encoding = snow_shot::presentation::screenshotEncodingOptions(outputSettings);
    auto tasks = tasksFor(ExportTrigger::PinnedSave);
    if (outputSettings.saveAsFileDialog() == QStringLiteral("snow_shot")) {
        setProperty("saveDialogOpen", true);
        if (!ScreenshotSaveAsFileDialog::open(
                this, this, artifact, {},
                [this](bool) {
                    setProperty("saveDialogOpen", false);
                    if (!m_closing) {
                        activateWindow();
                        setFocus();
                    }
                },
                m_editController ? m_editController->toolbarWindow() : nullptr, Qt::WindowModal,
                [this, tasks] {
                    auto writeTasks = tasks;
                    writeTasks.deferClipboardPublication();
                    return [this, tasks = std::move(writeTasks)](
                               const ScreenshotImageFileSaveResult& saved,
                               ScreenshotImageFileFormat format) {
                        runTasks(tasks, {}, ScreenshotEncodedExport::fromSave(saved, format));
                    };
                },
                tasks.cloud.has_value()))
            setProperty("saveDialogOpen", false);
        return;
    }
    const ScreenshotPdfOptions pdf{screenshot_pdf::pageSizeForKey(outputSettings.pdfPageSize())};
    const auto defaults = screenshotManualSaveDefaults();
    QString selectedFilter = defaults.selectedFilter;
    const QPointer<ScreenshotPinnedWindow> dialogLifetime(this);
    setProperty("saveDialogOpen", true);
    const QString selectedPath = QFileDialog::getSaveFileName(
        this, translatePinnedText("Save as file"), defaults.initialPath,
        ScreenshotImageFileService::saveDialogFilter(), &selectedFilter);
    if (!dialogLifetime)
        return;
    setProperty("saveDialogOpen", false);
    if (m_closing)
        return;
    if (selectedPath.isEmpty()) {
        return;
    }
    tasks.deferClipboardPublication();

    const ScreenshotImageFileFormat format =
        ScreenshotImageFileService::formatForDialogSelection(selectedPath, selectedFilter);
    static_cast<void>(
        outputSettings.setLastManualSaveFormat(ScreenshotImageFileService::formatKey(format)));
    const QString outputPath = ScreenshotImageFileService::normalizedPath(selectedPath, format);
    invalidatePendingCopy();
    m_fileSaveJob.cancel();
    m_fileSaveJob = {};
    m_exportArtifact = artifact;
    if (!artifact->requestSaveToPath(
            this, outputPath, format, encoding,
            [this, artifact, tasks, format](ScreenshotExportTaskResult result) {
                if (m_closing || m_exportArtifact != artifact)
                    return;
                m_exportArtifact.reset();
                if (result.succeeded()) {
                    static_cast<void>(
                        snow_shot::storage::ScreenshotSettings().setLastManualSaveDirectory(
                            QFileInfo(result.savedPath).absolutePath()));
                    runTasks(tasks, {}, ScreenshotEncodedExport::fromSave(result, format));
                } else if (result.failureStage != ScreenshotExportFailureStage::Cancelled) {
                    showPinnedRecognitionMessage(
                        this,
                        QCoreApplication::translate("ScreenshotController",
                                                    "The screenshot could not be saved: %1")
                            .arg(result.error),
                        true);
                }
            },
            pdf, {}, tasks.cloud.has_value())) {
        if (m_exportArtifact == artifact) {
            m_exportArtifact.reset();
        }
        showPinnedRecognitionMessage(
            this, translatePinnedText("The pinned image save could not be started"), true);
    }
}

void ScreenshotPinnedWindow::commitClipboardPayload(
    ScreenshotClipboardPayload payload, ScreenshotClipboardService::PublicationId publicationId) {
    m_clipboardCommit.cancel();
    m_clipboardCommit = ScreenshotClipboardService::commit(
        QApplication::clipboard(), this, std::move(payload), publicationId,
        [this](ScreenshotClipboardCommitResult result) {
            if (!result.succeeded()) {
                showPinnedRecognitionMessage(
                    this,
                    QCoreApplication::translate("ScreenshotPinnedWindow",
                                                "The pinned image could not be copied: %1")
                        .arg(result.errorString()),
                    true);
            }
        });
    if (!m_clipboardCommit.isValid()) {
        showPinnedRecognitionMessage(
            this, translatePinnedText("The pinned image copy could not be started"), true);
    }
}

void ScreenshotPinnedWindow::invalidatePendingCopy() {
    cancelExportDrag();
    if (m_exportArtifact != nullptr) {
        m_exportArtifact->cancel();
        m_exportArtifact.reset();
    }
    m_clipboardCommit.cancel();
    m_clipboardCommit = {};
}

ScreenshotClipboardService::PublicationId
ScreenshotPinnedWindow::beginCopyRequest(bool closeAfter) {
    // Export invalidation also runs while committing canvas edits for a snapshot. Only a new
    // clipboard request supersedes older preparation, including requests owned by other pins.
    invalidatePendingCopy();
    if (m_recognitionSession)
        m_recognitionSession->cancelFullTextCopy();
    m_copyPublicationId = ScreenshotClipboardService::reservePublication(QApplication::clipboard());
    m_closeAfterPublication = closeAfter ? m_copyPublicationId : 0;
    return m_copyPublicationId;
}

bool ScreenshotPinnedWindow::applyImageOperation(const QTransform& operation,
                                                 int quarterTurnDelta) {
    if (m_originalImage.isNull() && !isLiveWindow()) {
        requestMaterializedImage([this, operation, quarterTurnDelta](bool succeeded) {
            if (succeeded && !m_closing) {
                applyImageOperation(operation, quarterTurnDelta);
            }
        });
        return true;
    }
    if (!restoreFromThumbnailImmediately())
        return false;
    const QTransform combined = contentReplacementTransform() * operation;
    const int priorQuarterTurns = m_pendingLiveTransform          ? m_pendingLiveQuarterTurns
                                  : m_requestedAnimationTransform ? m_requestedAnimationQuarterTurns
                                                                  : m_quarterTurns;
    const int quarterTurns = ((priorQuarterTurns + quarterTurnDelta) % 4 + 4) % 4;
    return applyImageTransform(normalizedImageTransform(combined, m_originalPixelSize),
                               quarterTurns);
}

bool ScreenshotPinnedWindow::resetImageTransform() {
    if (m_pendingLiveTransform) {
        m_pendingLiveTransform.reset();
        ++m_liveFrameGeneration;
    }
    if (contentReplacementTransform().isIdentity() &&
        (m_requestedAnimationTransform ? m_requestedAnimationQuarterTurns : m_quarterTurns) == 0) {
        return true;
    }
    if (m_originalImage.isNull() && !isLiveWindow()) {
        requestMaterializedImage([this](bool succeeded) {
            if (succeeded && !m_closing) {
                resetImageTransform();
            }
        });
        return true;
    }
    if (!restoreFromThumbnailImmediately())
        return false;
    return applyImageTransform(QTransform(), 0);
}

bool ScreenshotPinnedWindow::applyImageTransform(const QTransform& transform, int quarterTurns,
                                                 const QImage* preparedLiveFrame) {
    cancelCropInteraction();
    if (m_interactionCropRect)
        endControlledInteraction(true);
    if (m_cropJob.isValid())
        return false;
    if (isLiveWindow() && m_liveSource->requiresFrameForTransform(transform) &&
        (!preparedLiveFrame || preparedLiveFrame->isNull())) {
        // An automation transaction can only use the result it already prepared.
        if (preparedLiveFrame)
            return false;
        const bool pending = m_pendingLiveTransform.has_value();
        m_pendingLiveTransform = transform;
        m_pendingLiveQuarterTurns = quarterTurns;
        if (!pending)
            requestLiveTransformFrame();
        return true;
    }
    if (m_pendingLiveTransform) {
        m_pendingLiveTransform.reset();
        ++m_liveFrameGeneration;
    }
    if (isLiveWindow()) {
        if (preparedLiveFrame && !preparedLiveFrame->isNull())
            queueLiveFrame(*preparedLiveFrame);
        return commitLiveTransform(transform, quarterTurns);
    }
    if (m_animationPlayback) {
        m_requestedAnimationTransform = transform;
        m_requestedAnimationQuarterTurns = quarterTurns;
        // Invalidate in-flight replacement fingerprints immediately, while the
        // committed geometry and exportable raster remain the last painted pair.
        m_automationRevision = snow_shot::presentation::nextAutomationRevision();
        const auto source = m_animationSource;
        m_animationPlayback->prepareTransform(
            transform,
            [this, source, quarterTurns](ScreenshotAnimationPlayback::PreparedTransform prepared,
                                         const QString& error) {
                if (m_closing || source != m_animationSource || !m_animationPlayback)
                    return;
                if (!error.isEmpty() || prepared.transformed.isNull()) {
                    m_requestedAnimationTransform.reset();
                    m_animationPlayback->cancelTransformPreparation();
                    m_animationPlayback->pause();
                    showPinnedRecognitionMessage(this, tr("The animation could not be played"),
                                                 true);
                    finishQueuedContentReplacement();
                    return;
                }
                commitPreparedAnimationTransform(
                    prepared.transform, quarterTurns, std::move(prepared.original),
                    std::move(prepared.transformed), prepared.frameIndex, prepared.token);
            });
        return true;
    }
    if (m_canvas && !m_canvas->resetEditingStatePreservingTool())
        return false;
    // Change the drawing axes only on an actual image operation. Restored documents
    // already use the display orientation persisted with their pin.
    const auto linear = [](const QTransform& t) {
        return QTransform(t.m11(), t.m12(), t.m21(), t.m22(), 0, 0);
    };
    const QTransform axes = linear(m_imageTransform).inverted() * linear(transform);
    const QPointF offset =
        m_backgroundCanvasRect.topLeft() - axes.mapRect(m_backgroundCanvasRect).topLeft();
    const auto reorient = axes * QTransform::fromTranslate(offset.x(), offset.y());
    const QRectF displayedCanvas = reorient.mapRect(m_backgroundCanvasRect);
    if (!m_runtime.reorientDocument(
            reorient, [&] { return commitImageTransformGeometry(transform, quarterTurns); }))
        return false;
    rebuildTransformedImage(displayedCanvas);
    updateCanvasViewport();
    updateControlsGeometry();
    if (m_editController != nullptr) {
        m_editController->updatePlacement();
    }
    schedulePersistence();
    return true;
}

bool ScreenshotPinnedWindow::commitImageTransformGeometry(const QTransform& transform,
                                                          int quarterTurns) {
    const bool dimensionsChange = (m_quarterTurns % 2) != (quarterTurns % 2);
    // Native size constraints need the proposed orientation during SetWindowPos.
    // Keep the rendered image unchanged until that geometry transaction succeeds.
    QScopedValueRollback<int> orientation(m_quarterTurns, quarterTurns);
    QScopedValueRollback<bool> preserveScale(m_preserveScaleForSettledGeometry);
    if (dimensionsChange) {
        const QRect nativeTarget = imageTransformGeometry(quarterTurns);
        m_preserveScaleForSettledGeometry = true;
        if (!applyWindowGeometry(nativeTarget, GeometryMutation::ImageTransform)) {
            return false;
        }
    }
    orientation.commit();
    preserveScale.commit();
    m_imageTransform = transform;
    return true;
}

QTransform ScreenshotPinnedWindow::contentReplacementTransform() const {
    return m_pendingLiveTransform.value_or(
        m_requestedAnimationTransform.value_or(m_imageTransform));
}

bool ScreenshotPinnedWindow::animationTransformPending() const {
    return m_requestedAnimationTransform.has_value();
}

void ScreenshotPinnedWindow::commitPreparedAnimationTransform(const QTransform& transform,
                                                              int quarterTurns, QImage original,
                                                              QImage transformed, int frameIndex,
                                                              quint64 token) {
    if (!m_animationPlayback || !m_requestedAnimationTransform ||
        *m_requestedAnimationTransform != transform)
        return;
    const auto source = m_animationSource;
    if (!m_thumbnailMode && m_geometryAnimating) {
        // The user may start expanding a thumbnail while this worker is busy.
        // Finish that accepted expansion before adopting another orientation,
        // so its remaining animation ticks cannot overwrite the new geometry.
        m_geometryAnimation->stop();
        m_geometryAnimating = false;
        QScopedValueRollback<bool> expansionScale(m_preserveScaleForSettledGeometry, true);
        if (!applyWindowGeometry(m_preThumbnailNativeGeometry, GeometryMutation::Thumbnail)) {
            hideForClosing();
            QTimer::singleShot(0, this, &QWidget::close);
            return;
        }
        expansionScale.commit();
    }
    const QRect previousGeometry = authoritativeNativeGeometry();
    const QRect previousExpandedGeometry = m_preThumbnailNativeGeometry;
    const auto previousExpandedPlacement = m_preThumbnailPlacement;
    const int previousQuarterTurns = m_quarterTurns;
    const bool dimensionsChange = (m_quarterTurns % 2) != (quarterTurns % 2);
    const bool hadSnapshot = m_animationTransformSnapshot.has_value();
    if (!hadSnapshot)
        m_animationTransformSnapshot =
            AnimationTransformSnapshot{m_backgroundCanvasRect, m_imageTransform,
                                       authoritativeContentNativeGeometry(), m_quarterTurns};
    QScopedValueRollback<int> orientation(m_quarterTurns, quarterTurns);
    QScopedValueRollback<bool> preserveScale(m_preserveScaleForSettledGeometry);
    if (m_thumbnailMode) {
        // Rotation changes the saved expansion extent, not the live thumbnail
        // or an in-progress animation that is shrinking it to the square.
        QRect target = imageTransformGeometry(quarterTurns);
        target.moveCenter(m_preThumbnailNativeGeometry.center());
        m_preThumbnailNativeGeometry = target;
        if (screen())
            m_preThumbnailPlacement = pinned_platform::pinnedPlacement(target, *screen());
    } else if (dimensionsChange) {
        m_preserveScaleForSettledGeometry = true;
        if (!applyWindowGeometry(imageTransformGeometry(quarterTurns),
                                 GeometryMutation::ImageTransform)) {
            if (!hadSnapshot)
                m_animationTransformSnapshot.reset();
            m_requestedAnimationTransform.reset();
            if (m_animationPlayback)
                m_animationPlayback->cancelTransformPreparation();
            finishQueuedContentReplacement();
            return;
        }
    }
    if (m_closing || !m_animationPlayback || source != m_animationSource)
        return;
    const QRectF previousBackground = m_backgroundCanvasRect;
    const QTransform previousTransform = m_imageTransform;
    const qreal scaleX = m_canvasSourceRect.width() / m_originalImage.width();
    const qreal scaleY = m_canvasSourceRect.height() / m_originalImage.height();
    m_backgroundCanvasRect.setSize(
        QSizeF(transformed.width() * scaleX, transformed.height() * scaleY));
    m_imageTransform = transform;
    if (!m_animationPlayback->adoptPreparedTransform(
            {std::move(original), std::move(transformed), transform, frameIndex, token})) {
        m_backgroundCanvasRect = previousBackground;
        m_imageTransform = previousTransform;
        // Native sizing and its rollback must use the restored orientation.
        m_quarterTurns = previousQuarterTurns;
        if (m_thumbnailMode) {
            m_preThumbnailNativeGeometry = previousExpandedGeometry;
            m_preThumbnailPlacement = previousExpandedPlacement;
        } else if (!applyWindowGeometry(previousGeometry,
                                        GeometryMutation::ImageTransformRollback)) {
            hideForClosing();
            QTimer::singleShot(0, this, &QWidget::close);
            return;
        }
        if (!hadSnapshot)
            m_animationTransformSnapshot.reset();
        m_requestedAnimationTransform.reset();
        m_animationPlayback->cancelTransformPreparation();
        finishQueuedContentReplacement();
        return;
    }
    orientation.commit();
    preserveScale.commit();
    m_requestedAnimationTransform.reset();
    m_screenshotRenderer->setPinnedResultSurface(m_backgroundCanvasRect);
    updateCanvasViewport();
    updateControlsGeometry();
    schedulePersistence();
    finishQueuedContentReplacement();
}

QRect ScreenshotPinnedWindow::imageTransformGeometry(int quarterTurns) const {
    QSizeF baseline = scaleReferenceSize();
    if ((quarterTurns % 2) != (m_quarterTurns % 2))
        baseline.transpose();
    const QSize nativeSize(std::max(1, qRound(baseline.width() * m_scalePercent / 100.0)),
                           std::max(1, qRound(baseline.height() * m_scalePercent / 100.0)));
    const QRect currentGeometry = authoritativeContentNativeGeometry();
    QRect target(QPoint(), nativeSize);
    if (hideToTopActive())
        target.moveTopLeft(currentGeometry.topLeft());
    else
        target.moveCenter(currentGeometry.center());
    return snow_shot::presentation::pinnedOuterRect(target);
}

void ScreenshotPinnedWindow::rebuildTransformedImage(QRectF displayedCanvas) {
    if (isLiveWindow()) {
        installLiveFrame(m_originalImage);
        return;
    }
    if (m_originalImage.isNull()) {
        requestMaterializedImage([this, displayedCanvas](bool succeeded) {
            if (succeeded && !m_closing) {
                rebuildTransformedImage(displayedCanvas);
            }
        });
        return;
    }
    if (!isLiveWindow())
        invalidatePendingCopy();
    m_transformedImage =
        snowCanvasTransformImage(m_originalImage, m_imageTransform, Qt::SmoothTransformation);
    m_transformedImage = ScreenshotResultCompositor::normalizeImage(m_transformedImage);
    m_backgroundCanvasRect = displayedCanvas;
    m_imageSource = ScreenshotImageSource::fromImage(m_transformedImage, m_backgroundCanvasRect);
    m_screenshotRenderer->setImageSource(m_imageSource);
    m_screenshotRenderer->setPinnedResultSurface(m_backgroundCanvasRect);
    if (m_hiddenTextSelection && m_formattedTextAvailable) {
        synchronizeHiddenTextSelection();
    } else if (m_ocrReady) {
        updateOcrPresentation();
        if (m_ocrMode && m_recognitionSession != nullptr && m_recognitionSession->active() &&
            m_recognitionSession->mode() == ScreenshotRecognitionSessionController::Mode::Text) {
            m_recognitionSession->renderTextBackground();
        }
    }
}

bool ScreenshotPinnedWindow::canScaleContent() const {
    return !m_ocrMode ||
           (m_recognitionSession && m_recognitionSession->originalImageTranslationActive());
}

bool ScreenshotPinnedWindow::applyScale(double percent, std::optional<QPointF> nativeCursor,
                                        bool exitingRecognition) {
    if (m_lockedMode) {
        showLockedReadout();
        return false;
    }
    if ((!exitingRecognition && !canScaleContent()) || !std::isfinite(percent) ||
        percent < kMinimumScalePercent || percent > kMaximumScalePercent ||
        !restoreFromThumbnailImmediately())
        return false;
    const QSizeF baseline = scaleReferenceSize();
    const QSize size(std::max(1, qRound(baseline.width() * percent / 100.0)),
                     std::max(1, qRound(baseline.height() * percent / 100.0)));
    const auto anchor = nativeCursor && !hideToTopActive()
                            ? resize_geometry::scaleAnchorFromSetting(m_mouseWheelZoomMode)
                            : resize_geometry::ScaleAnchor::TopLeft;
    const QRect target =
        snow_shot::presentation::pinnedOuterRect(resize_geometry::anchoredScaleRect(
            authoritativeContentNativeGeometry(), size, anchor, nativeCursor.value_or(QPointF{})));
    // Integer native sizes need not encode the requested percentage exactly.
    QScopedValueRollback preserveScale(m_preserveScaleForSettledGeometry);
    if (target != authoritativeNativeGeometry())
        m_preserveScaleForSettledGeometry = true;
    if (!applyWindowGeometry(target, GeometryMutation::Scale))
        return false;
    preserveScale.commit();
    setEffectiveScale(percent, true);
    updateCanvasViewport();
    updateControlsGeometry();
    if (m_editController)
        m_editController->updatePlacement();
    return true;
}

void ScreenshotPinnedWindow::applyPointerScale(double percent, const QPointF& nativeCursor) {
    if (m_selectionController && m_selectionController->usesSharedGeometry(this))
        m_selectionController->scaleBy(this, percent);
    else
        applyScale(percent, nativeCursor);
}

void ScreenshotPinnedWindow::applyWheelScaleSteps(int steps, const QPointF& nativeCursor,
                                                  int step) {
    if (steps == 0) {
        return;
    }

    const int displayedScalePercent = qRound(m_scalePercent);
    if (step == 0)
        step = snow_shot::storage::PinToScreenSettings().mouseWheelZoomStep();
    const int targetPercent =
        pinned_platform::PinnedSurface::wheelScalePercent(m_scalePercent, steps, step);
    if (targetPercent != displayedScalePercent) {
        applyPointerScale(targetPercent, nativeCursor);
    }
}

std::optional<snow_shot::mouse::Action>
ScreenshotPinnedWindow::wheelAction(const QWheelEvent& event) {
    namespace mouse = snow_shot::mouse;
    const auto action =
        mouse::match(mouse::Category::Pinned,
                     {mouse::Kind::Wheel, Qt::NoButton, mouse::modifiers(event.modifiers())});
    if (action != m_wheelAction) {
        m_wheelAction = action;
        m_scrollWheelSteps.reset();
        m_scrollOpacity = 0;
        m_wheelAngleRemainder = 0;
        m_opacityWheelAngleRemainder = 0;
    }
    return action;
}

bool ScreenshotPinnedWindow::handleOpacityWheel(QObject* watched, QWheelEvent* event) {
    Q_UNUSED(watched);
    const auto action = event ? wheelAction(*event) : std::nullopt;
    if ((action != snow_shot::mouse::Action::Opacity &&
         action != snow_shot::mouse::Action::FineOpacity) ||
        m_closing || (!m_ocrMode && m_editController != nullptr && m_editController->editMode())) {
        return false;
    }

    int steps = 0;
    if (event->pixelDelta().y() != 0) {
        steps = event->pixelDelta().y() > 0 ? 1 : -1;
    } else if (const int angle = pinned_platform::pinnedWheelAngleDelta(*event); angle != 0) {
        m_opacityWheelAngleRemainder += angle;
        steps = m_opacityWheelAngleRemainder / 120;
        m_opacityWheelAngleRemainder -= steps * 120;
    } else {
        return false;
    }

    event->accept();
    if (steps == 0) {
        return true;
    }

    const int targetPercent = qBound(
        kMinimumOpacityPercent,
        m_opacityPercent +
            steps * (action == snow_shot::mouse::Action::FineOpacity
                         ? 1
                         : snow_shot::storage::PinToScreenSettings().mouseWheelOpacityStep()),
        kMaximumOpacityPercent);
    if (targetPercent != m_opacityPercent) {
        setOpacityPercent(targetPercent);
    }
    return true;
}

bool ScreenshotPinnedWindow::handleScaleWheel(QObject* watched, QWheelEvent* event) {
    const auto action = event ? wheelAction(*event) : std::nullopt;
    if ((action != snow_shot::mouse::Action::Zoom &&
         action != snow_shot::mouse::Action::FineZoom) ||
        m_closing) {
        return false;
    }
    if (!canScaleContent()) {
        event->accept();
        return true;
    }
    if (!m_ocrMode && m_editController != nullptr && m_editController->editMode()) {
        return false;
    }

    int steps = 0;
    if (event->pixelDelta().y() != 0) {
        steps = event->pixelDelta().y() > 0 ? 1 : -1;
    } else if (const int angle = pinned_platform::pinnedWheelAngleDelta(*event); angle != 0) {
        m_wheelAngleRemainder += angle;
        steps = m_wheelAngleRemainder / 120;
        m_wheelAngleRemainder -= steps * 120;
    } else {
        return false;
    }

    event->accept();
    if (steps == 0) {
        return true;
    }

    const QPointF windowPosition = windowPositionForEvent(watched, event->position());
    const QPointF nativeCursor = nativePositionForWindowPosition(windowPosition);
    applyWheelScaleSteps(steps, nativeCursor, action == snow_shot::mouse::Action::FineZoom ? 1 : 0);
    return true;
}

QSize ScreenshotPinnedWindow::orientedInitialWindowSize() const {
    return scaleReferenceSize().toSize().expandedTo(QSize(1, 1));
}

QRect ScreenshotPinnedWindow::logicalRectForNativeRect(const QRect& nativeRect) const {
    QScreen* targetScreen = screen();
    if (targetScreen == nullptr) {
        targetScreen = QGuiApplication::screenAt(frameGeometry().center());
    }
    const QRect logical = snow_shot::presentation::pinnedLogicalRect(nativeRect, targetScreen);
    return logical.isValid() && !logical.isEmpty() ? logical : nativeRect;
}

void ScreenshotPinnedWindow::setEffectiveScale(double percent, bool showReadout) {
    percent = qBound(static_cast<double>(kMinimumScalePercent), percent,
                     static_cast<double>(kMaximumScalePercent));
    const bool changed = qAbs(percent - m_scalePercent) > 0.001;
    if (changed && !isLiveWindow()) {
        invalidatePendingCopy();
    }
    m_scalePercent = percent;
    schedulePersistence();
    refreshContextMenu();
    if (changed && showReadout) {
        showScaleReadout();
    }
}

void ScreenshotPinnedWindow::showScaleReadout() {
    if (m_scaleLabel == nullptr) {
        return;
    }
    m_scaleLabel->setMessage(CanvasStatusReadout::Message::Scale, qRound(m_scalePercent));
    m_scaleLabel->layoutIn(contentViewRect());
    updateControlsGeometry();
    m_scaleLabel->showTransient();
    updateChildStackingOrder();
}

void ScreenshotPinnedWindow::showOpacityReadout() {
    if (m_scaleLabel == nullptr) {
        return;
    }
    m_scaleLabel->setMessage(CanvasStatusReadout::Message::Opacity, m_opacityPercent);
    m_scaleLabel->layoutIn(contentViewRect());
    updateControlsGeometry();
    m_scaleLabel->showTransient();
    updateChildStackingOrder();
}

void ScreenshotPinnedWindow::showLockedReadout() {
    if (!m_scaleLabel || m_closing)
        return;
    m_scaleLabel->setMessage(CanvasStatusReadout::Message::Locked);
    m_scaleLabel->layoutIn(contentViewRect());
    updateControlsGeometry();
    m_scaleLabel->showTransient();
    updateChildStackingOrder();
}

QList<QPointer<ScreenshotPinnedWindow>> ScreenshotPinnedWindow::commandWindows() {
    if (m_selectionController && m_selectionController->isSelected(this) &&
        m_selectionController->selectedCount() >= 2)
        return m_selectionController->selectedWindows();
    return {this};
}

bool ScreenshotPinnedWindow::allWindowsLocked(
    const QList<QPointer<ScreenshotPinnedWindow>>& targets) {
    return std::all_of(targets.cbegin(), targets.cend(),
                       [](const auto& window) { return window && window->m_lockedMode; });
}

void ScreenshotPinnedWindow::toggleLockMode() {
    if (m_closing)
        return;
    const auto targets = commandWindows();
    const bool enabled = !allWindowsLocked(targets);
    for (const auto& target : targets)
        if (target && target->m_lockedMode != enabled)
            target->setLockedMode(enabled);
}

void ScreenshotPinnedWindow::setLockedMode(bool enabled) {
    if (enabled)
        cancelCropInteraction();
    if (m_selectionController && m_selectionGeometryActive && enabled != m_lockedMode)
        m_selectionController->cancelGeometry();
    if (m_closing || !m_presented || m_lockedMode == enabled) {
        if (m_lockAction) {
            const QSignalBlocker blocker(m_lockAction);
            m_lockAction->setChecked(m_lockedMode);
        }
        return;
    }
    if (enabled) {
        stopAttentionShake();
        if (m_interactionPlacement)
            endControlledInteraction(false);
        static_cast<void>(finishNativeGeometryInteraction());
        finishWindowMove();
        m_systemSizingActive = false;
        m_clickThroughDragOrigin.reset();
        resetPinnedGestures();
        if (m_editController)
            m_editController->endTemporaryResizeWindowTool();
        endAuxiliaryWindowInteraction();
        m_hideToTop->exit(true);
        if (!restoreFromThumbnailImmediately() || m_closing) {
            refreshContextMenu();
            return;
        }
    }
    const bool hadResizeMargin = borderResizeMarginEnabled();
    m_lockedMode = enabled;
    if (hadResizeMargin != borderResizeMarginEnabled())
        updateBorderOutline();
    if (!enabled && m_scaleLabel && m_scaleLabel->message() == CanvasStatusReadout::Message::Locked)
        m_scaleLabel->dismiss();
    clearWindowDragCursor();
    if (m_clickThroughMoveButton)
        m_clickThroughMoveButton->setCursor(enabled ? Qt::ArrowCursor : Qt::SizeAllCursor);
    applyRuntimeBorderColor();
    refreshContextMenu();
    schedulePersistence();
    emit lockModeChanged();
}

bool ScreenshotPinnedWindow::rejectLockedGeometryChange(const QRect& target) {
    if (!m_lockedMode || target == authoritativeNativeGeometry())
        return false;
    showLockedReadout();
    return true;
}

void ScreenshotPinnedWindow::scheduleNativeScaleAdoption() {
    if (m_nativeScaleSettleTimer != nullptr && !m_closing && m_presented) {
        m_nativeScaleSettleTimer->start();
    }
}

void ScreenshotPinnedWindow::adoptSettledNativeScale() {
    if (!m_presented || m_closing || m_geometryAnimating || m_systemSizingActive) {
        return;
    }
    if (m_thumbnailMode) {
        // Qt can deliver the DPR change after the native resize notification.
        // Refresh the camera using the final DPR even if no further resize
        // occurs. The thumbnail's scale readout still describes its saved
        // expansion rectangle, which this DPI transition must not change.
        updateCanvasViewport();
        updateControlsGeometry();
        schedulePersistence();
        return;
    }
    const QRect nativeGeometry = authoritativeNativeGeometry();
    const QSizeF baseline = scaleReferenceSize();
    if (!nativeGeometry.isValid() || nativeGeometry.isEmpty() || baseline.width() <= 0) {
        return;
    }
    if (m_preserveScaleForSettledGeometry) {
        constexpr int platformRoundingTolerance = 2;
        const QSize requestedSize = m_surface.geometry() != nullptr
                                        ? m_surface.geometry()->committedGeometry().size()
                                        : QSize();
        if (qAbs(nativeGeometry.width() - requestedSize.width()) <= platformRoundingTolerance &&
            qAbs(nativeGeometry.height() - requestedSize.height()) <= platformRoundingTolerance) {
            updateCanvasViewport();
            updateControlsGeometry();
            if (m_editController != nullptr) {
                m_editController->updatePlacement();
            }
            return;
        }
        m_preserveScaleForSettledGeometry = false;
    }
    const double percent = 100.0 *
                           snow_shot::presentation::pinnedContentRect(nativeGeometry).width() /
                           baseline.width();
    setEffectiveScale(percent, true);
    updateCanvasViewport();
    updateControlsGeometry();
    if (m_editController != nullptr) {
        m_editController->updatePlacement();
    }
}

void ScreenshotPinnedWindow::setOpacityPercent(int percent) {
    if (percent < kMinimumOpacityPercent || percent > kMaximumOpacityPercent) {
        return;
    }
    const bool changed = percent != m_opacityPercent;
    const bool inputFillChanged =
        pinnedTransparentInputFill(percent) != pinnedTransparentInputFill(m_opacityPercent);
    m_opacityPercent = percent;
    applyEffectiveOpacity();
    if (inputFillChanged)
        updateBorderOutline();
    schedulePersistence();
    refreshContextMenu();
    if (changed) {
        showOpacityReadout();
    }
}

void ScreenshotPinnedWindow::applyEffectiveOpacity() {
    scheduleLivePresentation();
    if (hideToTopActive()) {
        m_hideToTop->refreshOpacity();
    } else {
        setWindowOpacity((m_clickThroughActive ? m_clickThroughOpacityPercent : m_opacityPercent) /
                         100.0);
    }
}

void ScreenshotPinnedWindow::setClickThroughOpacityPercent(int percent) {
    if (percent < 0 || percent > 100 || percent == m_clickThroughOpacityPercent) {
        return;
    }
    m_clickThroughOpacityPercent = percent;
    if (m_clickThroughOpacitySlider != nullptr) {
        const QSignalBlocker blocker(m_clickThroughOpacitySlider);
        m_clickThroughOpacitySlider->setValue(percent);
        m_clickThroughOpacitySlider->setAccessibleDescription(QStringLiteral("%1%").arg(percent));
    }
    applyEffectiveOpacity();
    schedulePersistence();
}

QRect ScreenshotPinnedWindow::intendedNativeGeometry() const {
    // The mode flag changes before the animation starts. State that outlives
    // an animation frame must use its destination, including close snapshots
    // and the expansion rectangle captured when a transition is interrupted.
    return m_geometryAnimating && m_geometryAnimation != nullptr
               ? m_geometryAnimation->endValue().toRect()
               : authoritativeNativeGeometry();
}

bool ScreenshotPinnedWindow::hideToTopActive() const {
    return m_hideToTop != nullptr && m_hideToTop->active();
}

void ScreenshotPinnedWindow::exitHideToTop() {
    if (m_hideToTop != nullptr) {
        m_hideToTop->exit();
    }
}

void ScreenshotPinnedWindow::toggleHideToTop() {
    setHideToTop(!hideToTopActive());
}

bool ScreenshotPinnedWindow::setHideToTop(bool enabled, bool* deferredEditExit) {
    if (isLiveWindow() || m_closing || !m_presented)
        return false;
    if (enabled == hideToTopActive())
        return true;
    if (m_selectionController)
        m_selectionController->deselectWindow(this);
    if (!enabled) {
        m_hideToTop->exit(true);
        return true;
    }
    if (m_clickThroughActive && !setClickThroughMode(false)) {
        return false;
    }
    setLockedMode(false);
    if (!restoreFromThumbnailImmediately())
        return false;
    exitEditingForDisplayMode(deferredEditExit);
    static_cast<void>(finishNativeGeometryInteraction());
    finishWindowMove();
    return m_hideToTop->enter(screenshot_pinned_hide_to_top::screenGeometry(screen()));
}

bool ScreenshotPinnedWindow::ensureClickThroughExitButton() {
    if (m_clickThroughExitButton != nullptr) {
        return true;
    }

    auto button = std::unique_ptr<adqt::widgets::AdButton>(
        createControlButton(nullptr, "Exit click-through mode", custom_outlined_icons::Mouse(),
                            OverlayControlButton::Intent::Primary));
    button->setObjectName(QStringLiteral("screenshotPinnedClickThroughExitButton"));
    Qt::WindowFlags controlFlags =
        Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus;
    if (m_alwaysOnTop) {
        controlFlags |= Qt::WindowStaysOnTopHint;
    }
    button->setWindowFlags(controlFlags);
    button->setAttribute(Qt::WA_TranslucentBackground, true);
    button->setAttribute(Qt::WA_NoSystemBackground, true);
    button->setAttribute(Qt::WA_ShowWithoutActivating, true);
    button->setAttribute(Qt::WA_AlwaysShowToolTips, true);
    button->setFocusPolicy(Qt::NoFocus);
    connect(button.get(), &adqt::widgets::AdButton::clicked, this,
            [this]() { static_cast<void>(setClickThroughMode(false)); });
    pinned_platform::configurePinnedAuxiliary(button.get());
    button->winId();
    if (!button->isWindow() || button->parentWidget() != nullptr ||
        button->windowHandle() == nullptr || windowHandle() == nullptr) {
        return false;
    }
    button->windowHandle()->setTransientParent(windowHandle());
    auto moveButton = std::unique_ptr<adqt::widgets::AdButton>(
        createControlButton(nullptr, "Move window", custom_outlined_icons::ToolMove(),
                            OverlayControlButton::Intent::Primary));
    moveButton->setObjectName(QStringLiteral("screenshotPinnedClickThroughMoveButton"));
    moveButton->setWindowFlags(button->windowFlags());
    moveButton->setAttribute(Qt::WA_TranslucentBackground, true);
    moveButton->setAttribute(Qt::WA_NoSystemBackground, true);
    moveButton->setAttribute(Qt::WA_ShowWithoutActivating, true);
    moveButton->setAttribute(Qt::WA_AlwaysShowToolTips, true);
    moveButton->setFocusPolicy(Qt::NoFocus);
    moveButton->setCursor(m_lockedMode ? Qt::ArrowCursor : Qt::SizeAllCursor);
    moveButton->installEventFilter(this);
    pinned_platform::configurePinnedAuxiliary(moveButton.get());
    moveButton->winId();
    if (moveButton->windowHandle() == nullptr) {
        return false;
    }
    moveButton->windowHandle()->setTransientParent(windowHandle());
    auto editor = std::make_unique<PinnedOpacityEditor>(m_clickThroughOpacityPercent);
    editor->setWindowFlags(button->windowFlags());
    editor->setAttribute(Qt::WA_TranslucentBackground, true);
    editor->setAttribute(Qt::WA_NoSystemBackground, true);
    editor->setAttribute(Qt::WA_ShowWithoutActivating, true);
    editor->setAttribute(Qt::WA_AlwaysShowToolTips, true);
    editor->setFocusPolicy(Qt::NoFocus);
    pinned_platform::configurePinnedAuxiliary(editor.get());
    editor->winId();
    if (editor->windowHandle() == nullptr) {
        return false;
    }
    editor->windowHandle()->setTransientParent(windowHandle());
    m_clickThroughOpacitySlider = editor->slider();
    connect(m_clickThroughOpacitySlider, &adqt::widgets::AdSlider::valueChanged, this,
            [this](double value) { setClickThroughOpacityPercent(qRound(value)); });
    m_clickThroughOpacityEditor = std::move(editor);
    m_clickThroughMoveButton = std::move(moveButton);
    m_clickThroughExitButton = std::move(button);
    return true;
}

void ScreenshotPinnedWindow::setClickThroughScreen(QScreen* screen) {
    if (m_clickThroughScreen == screen) {
        return;
    }
    QObject::disconnect(m_clickThroughScreenGeometryConnection);
    QObject::disconnect(m_clickThroughScreenDpiConnection);
    m_clickThroughScreenGeometryConnection = {};
    m_clickThroughScreenDpiConnection = {};
    m_clickThroughScreen = screen;
    if (screen == nullptr) {
        return;
    }
    const auto updatePlacement = [this]() {
        if (m_clickThroughActive && !updateClickThroughExitButtonGeometry()) {
            static_cast<void>(setClickThroughMode(false));
        }
    };
    m_clickThroughScreenGeometryConnection =
        connect(screen, &QScreen::geometryChanged, this,
                [updatePlacement](const QRect&) { updatePlacement(); });
    m_clickThroughScreenDpiConnection = connect(screen, &QScreen::physicalDotsPerInchChanged, this,
                                                [updatePlacement](qreal) { updatePlacement(); });
}

bool ScreenshotPinnedWindow::updateClickThroughExitButtonGeometry() {
    if (m_clickThroughExitButton == nullptr || !isVisible()) {
        return false;
    }
    const QRect contentGeometry = currentContentNativeGeometry();
    QScreen* screen = windowHandle() != nullptr ? windowHandle()->screen() : nullptr;
    if (screen == nullptr) {
        screen = QGuiApplication::screenAt(geometry().center());
    }
    if (screen == nullptr) {
        return false;
    }
    const QRect physicalBounds = screenshot_pinned_hide_to_top::screenGeometry(screen).workArea;
    const auto geometry = screenshot_pinned_click_through::controlsGeometry(
        contentGeometry, physicalBounds,
        pinned_platform::pinnedGeometryScale(screen->devicePixelRatio()));
    if (geometry.exitButton.isEmpty() || geometry.opacityEditor.isEmpty() ||
        m_clickThroughOpacityEditor == nullptr || m_clickThroughMoveButton == nullptr) {
        return false;
    }

    setClickThroughScreen(screen);
    const auto placeControl = [this, screen](QWidget* control, const QRect& physicalGeometry) {
        const QRect logicalGeometry =
            snow_shot::presentation::pinnedLogicalRect(physicalGeometry, screen);
        if (!logicalGeometry.isValid() || logicalGeometry.isEmpty()) {
            return false;
        }
        QWindow* controlHandle = control->windowHandle();
        if (controlHandle == nullptr) {
            return false;
        }
        const QRect bounds = pinned_platform::pinnedDisplayGeometry(*screen).usableBounds.toRect();
        if (bounds.width() < control->width() || bounds.height() < control->height()) {
            return false;
        }
        const QPoint position(
            qBound(bounds.left(), logicalGeometry.left(), bounds.right() - control->width() + 1),
            qBound(bounds.top(), logicalGeometry.top(), bounds.bottom() - control->height() + 1));
        // UpdateRequest also reconciles placement. Repositioning and raising an
        // unchanged tool can invalidate the image beneath it when screen-edge
        // clamping makes them overlap, feeding more repaints into this path.
        if (control->isVisible() && controlHandle->screen() == screen &&
            controlHandle->transientParent() == windowHandle() && control->pos() == position) {
            return true;
        }
        control->setScreen(screen);
        // Qt's layered backing store republishes the native position from its
        // logical geometry on every paint. A separate SetWindowPos correction
        // would fight that rounding at fractional DPI (for example, 150%).
        control->move(position);
        if (!control->isVisible()) {
            control->show();
        }
        if (QWindow* handle = control->windowHandle()) {
            handle->setTransientParent(windowHandle());
        } else {
            return false;
        }
        control->raise();
        auto* backend = pinned_platform::configurePinnedAuxiliary(control);
        return control->isVisible() && backend && backend->attach();
    };
    return placeControl(m_clickThroughOpacityEditor.get(), geometry.opacityEditor) &&
           placeControl(m_clickThroughMoveButton.get(), geometry.moveButton) &&
           placeControl(m_clickThroughExitButton.get(), geometry.exitButton);
}

bool ScreenshotPinnedWindow::setClickThroughMode(bool enabled, bool* deferredEditExit) {
    if (enabled)
        cancelCropInteraction();
    if (enabled && m_selectionController)
        m_selectionController->deselectWindow(this);
    if (enabled) {
        setFileDragActive(false);
    }
    resetPinnedGestures();
    if (enabled == m_clickThroughActive) {
        refreshContextMenu();
        return true;
    }
    if (!enabled) {
        if (internalWinId() != 0 && !m_surface.platform()->setInputTransparent(false) &&
            !m_closing) {
            return false;
        }
        setAttribute(Qt::WA_TransparentForMouseEvents, false);
        setShowWithoutActivating(false);
        m_clickThroughActive = false;
        applyEffectiveOpacity();
        if (m_clickThroughExitButton != nullptr) {
            m_clickThroughExitButton->hide();
            if (m_clickThroughMoveButton != nullptr) {
                m_clickThroughMoveButton->hide();
            }
            if (m_clickThroughOpacityEditor != nullptr) {
                m_clickThroughOpacityEditor->hide();
            }
        }
        setClickThroughScreen(nullptr);
        refreshContextMenu();
        refreshControlsPointerPresence();
        updateControlsGeometry();
        updateWindowDragCursor(mapFromGlobal(QCursor::pos()));
        schedulePersistence();
        return true;
    }

    if (m_closing || !m_presented || windowHandle() == nullptr) {
        refreshContextMenu();
        return false;
    }

    exitHideToTop();
    if (!restoreFromThumbnailImmediately())
        return false;
    exitEditingForDisplayMode(deferredEditExit);
    static_cast<void>(finishNativeGeometryInteraction());
    finishWindowMove();
    clearWindowDragCursor();
    m_clickThroughActive = true;
    applyEffectiveOpacity();
    updateControlsGeometry();

    const auto rollback = [this](bool nativeTransitionAttempted) {
        if (nativeTransitionAttempted && !m_surface.platform()->setInputTransparent(false)) {
            // Native failure may happen after input was disabled. Keep the
            // independently interactive recovery controls until exit succeeds.
            setAttribute(Qt::WA_TransparentForMouseEvents, true);
            setShowWithoutActivating(true);
            refreshContextMenu();
            return;
        }
        setAttribute(Qt::WA_TransparentForMouseEvents, false);
        setShowWithoutActivating(false);
        m_clickThroughActive = false;
        applyEffectiveOpacity();
        if (m_clickThroughExitButton != nullptr) {
            m_clickThroughExitButton->hide();
            if (m_clickThroughMoveButton != nullptr) {
                m_clickThroughMoveButton->hide();
            }
            if (m_clickThroughOpacityEditor != nullptr) {
                m_clickThroughOpacityEditor->hide();
            }
        }
        setClickThroughScreen(nullptr);
        refreshContextMenu();
        refreshControlsPointerPresence();
        updateControlsGeometry();
    };
    if (!ensureClickThroughExitButton() || !updateClickThroughExitButtonGeometry()) {
        rollback(false);
        return false;
    }
    if (!m_surface.platform()->setInputTransparent(true)) {
        rollback(true);
        return false;
    }
    setShowWithoutActivating(true);
    setAttribute(Qt::WA_TransparentForMouseEvents, true);
    refreshContextMenu();
    schedulePersistence();
    return true;
}

void ScreenshotPinnedWindow::toggleClickThrough() {
    static_cast<void>(setClickThroughMode(!m_clickThroughActive));
}

std::optional<bool> ScreenshotPinnedWindow::toggleAlwaysOnTopForSurface(WId id) {
    QWidget* widget = nullptr;
    bool ownedNativeSurface = false;
#ifdef Q_OS_WIN
    if (const auto owner =
            snow_shot::presentation::LocalWindowSurfaceOwnerBinding::ownerForSurface(id)) {
        ownedNativeSurface = true;
        widget = owner->data();
        if (!widget)
            return false;
    }
#endif
    if (!ownedNativeSurface)
        widget = QWidget::find(id);
    if (widget == nullptr)
        return std::nullopt;

    // Auxiliary tools are separate native top-level windows with a transient
    // owner, not QWidget children. Follow that chain before changing any HWND.
    QSet<QWindow*> visited;
    for (auto* surface = widget->window()->windowHandle();
         surface != nullptr && !visited.contains(surface); surface = surface->transientParent()) {
        visited.insert(surface);
        if (auto* pin = qobject_cast<ScreenshotPinnedWindow*>(QWidget::find(surface->winId()))) {
            if (pin->m_closing)
                return false;
            pin->toggleAlwaysOnTop();
            return true;
        }
    }
    return ownedNativeSurface ? std::optional<bool>(false) : std::nullopt;
}

void ScreenshotPinnedWindow::setAlwaysOnTop(bool enabled) {
    scheduleLivePresentation();
    if (enabled == m_alwaysOnTop) {
        refreshContextMenu();
        return;
    }
    m_alwaysOnTop = enabled;
    applyStaysOnTopFlag(this, enabled, m_surface.platform());
    if (m_recognitionContent != nullptr) {
        m_recognitionContent->syncOriginalImagePreviewStacking(enabled);
    }
    // The click-through overlay controls are separate top-level surfaces of
    // this pin; they must stay in the same stacking band as the pin itself.
    if (m_clickThroughExitButton != nullptr) {
        const auto applyAuxiliary = [enabled](QWidget* window) {
            applyStaysOnTopFlag(window, enabled, pinned_platform::configurePinnedAuxiliary(window));
        };
        applyAuxiliary(m_clickThroughExitButton.get());
        applyAuxiliary(m_clickThroughMoveButton.get());
        applyAuxiliary(m_clickThroughOpacityEditor.get());
    }
    refreshContextMenu();
    schedulePersistence();
}

void ScreenshotPinnedWindow::toggleAlwaysOnTop() {
    setAlwaysOnTop(!m_alwaysOnTop);
}

void ScreenshotPinnedWindow::setShowBorder(bool enabled) {
    if (enabled == m_showBorder) {
        refreshContextMenu();
        return;
    }
    m_showBorder = enabled;
    updateBorderOutline();
    refreshContextMenu();
    schedulePersistence();
}

void ScreenshotPinnedWindow::toggleShowBorder() {
    setShowBorder(!m_showBorder);
}

void ScreenshotPinnedWindow::setShowShadow(bool enabled) {
    if (m_showShadow == enabled) {
        refreshContextMenu();
        return;
    }
    m_showShadow = enabled;
    updateBorderOutline();
    refreshContextMenu();
    schedulePersistence();
}

void ScreenshotPinnedWindow::toggleShowShadow() {
    setShowShadow(!m_showShadow);
}

void ScreenshotPinnedWindow::setTransparentLayerMode(PinnedTransparentLayerMode mode) {
    if (m_closing || m_transparentLayerMode == mode)
        return;
    m_transparentLayerMode = mode;
    updateTransparentLayer();
    refreshContextMenu();
    schedulePersistence();
}

void ScreenshotPinnedWindow::shutdownClickThrough() {
    if (internalWinId() != 0) {
        static_cast<void>(m_surface.platform()->setInputTransparent(false));
    }
    setAttribute(Qt::WA_TransparentForMouseEvents, false);
    setShowWithoutActivating(false);
    m_clickThroughActive = false;
    applyEffectiveOpacity();
    setClickThroughScreen(nullptr);
    if (m_clickThroughExitButton != nullptr) {
        m_clickThroughExitButton->hide();
        if (m_clickThroughExitButton->windowHandle() != nullptr) {
            m_clickThroughExitButton->windowHandle()->setTransientParent(nullptr);
        }
        m_clickThroughExitButton.reset();
    }
    m_clickThroughMoveButton.reset();
    m_clickThroughDragOrigin.reset();
    m_clickThroughOpacitySlider = nullptr;
    if (m_clickThroughOpacityEditor != nullptr) {
        m_clickThroughOpacityEditor->hide();
        if (m_clickThroughOpacityEditor->windowHandle() != nullptr) {
            m_clickThroughOpacityEditor->windowHandle()->setTransientParent(nullptr);
        }
        m_clickThroughOpacityEditor.reset();
    }
    if (m_clickThroughAction != nullptr) {
        const QSignalBlocker blocker(m_clickThroughAction);
        m_clickThroughAction->setChecked(false);
    }
}

void ScreenshotPinnedWindow::updateThumbnailPresentation() {
    updateAnimationSuspension();
    synchronizeHiddenTextSelection();
    updateBorderOutline();
    if (m_thumbnailAction != nullptr) {
        const QSignalBlocker blocker(m_thumbnailAction);
        m_thumbnailAction->setChecked(m_thumbnailMode);
    }
    updateControlsGeometry();
}

bool ScreenshotPinnedWindow::setThumbnailMode(bool enabled, Transition transition,
                                              bool* deferredEditExit) {
    if (m_closing || isLiveWindow())
        return false;
    const bool settling = m_geometryAnimating && transition == Transition::Immediate;
    if (enabled == m_thumbnailMode && !settling)
        return true;

    if (m_selectionController)
        m_selectionController->cancelPointerInteraction(this);
    if (enabled) {
        cancelCropInteraction();
        if (m_clickThroughActive && !setClickThroughMode(false))
            return false;
        setLockedMode(false);
        exitHideToTop();
        exitEditingForDisplayMode(deferredEditExit);
    }
    if (m_closing)
        return false;
    invalidatePendingCopy();
    static_cast<void>(finishNativeGeometryInteraction());
    finishWindowMove();
    clearWindowDragCursor();

    // A reversal starts between the stable rectangles for the two modes. Keep
    // the previous destination for expansion and failure recovery.
    const QRect oldDestination = intendedNativeGeometry();
    QRect target = oldDestination;
    if (enabled != m_thumbnailMode) {
        m_thumbnailTransitionOrigin = oldDestination;
        if (enabled) {
            m_preThumbnailNativeGeometry = oldDestination;
            if (screen())
                m_preThumbnailPlacement =
                    pinned_platform::pinnedPlacement(oldDestination, *screen());
            const qreal dpr =
                screen() ? pinned_platform::pinnedGeometryScale(screen()->devicePixelRatio()) : 1.0;
            const int size = std::max(1, qRound(kThumbnailSize * dpr));
            const QPointF cursor = physicalCursorPosition().value_or(
                nativePositionForWindowPosition(mapFromGlobal(QCursor::pos())).toPoint());
            target = snow_shot::presentation::pinnedOuterRect(resize_geometry::anchoredScaleRect(
                snow_shot::presentation::pinnedContentRect(oldDestination), QSize(size, size),
                resize_geometry::ScaleAnchor::MousePosition, cursor));
        } else {
            target = m_preThumbnailNativeGeometry;
        }
    }
    if (m_geometryAnimating) {
        m_geometryAnimation->stop();
        m_geometryAnimating = false;
        if (m_pendingEdit == PendingEdit::Expansion)
            cancelPendingEdit();
    }
    if (!target.isValid())
        return false;
    m_thumbnailMode = enabled;
    updateThumbnailPresentation();
    if (transition == Transition::Animated) {
        animateThumbnailTo(target);
    } else if (!applyWindowGeometry(target, GeometryMutation::Thumbnail)) {
        rollBackThumbnail(!enabled, m_thumbnailTransitionOrigin);
        return false;
    }
    refreshContextMenu();
    updateWindowDragCursor(mapFromGlobal(QCursor::pos()));
    schedulePersistence();
    return true;
}

bool ScreenshotPinnedWindow::restoreFromThumbnailImmediately() {
    return (!m_thumbnailMode && !m_geometryAnimating) ||
           setThumbnailMode(false, Transition::Immediate);
}

void ScreenshotPinnedWindow::rollBackThumbnail(bool previousMode, const QRect& previousGeometry) {
    cancelPendingEdit();
    m_geometryAnimating = false;
    m_thumbnailMode = previousMode;
    if (m_closing)
        return;
    if (previousGeometry != authoritativeNativeGeometry() &&
        !applyWindowGeometry(previousGeometry, GeometryMutation::Thumbnail)) {
        hideForClosing();
        QTimer::singleShot(0, this, &QWidget::close);
        return;
    }
    updateThumbnailPresentation();
    refreshContextMenu();
    schedulePersistence();
}

void ScreenshotPinnedWindow::animateThumbnailTo(const QRect& nativeTarget) {
    stopAttentionShake();
    delete m_geometryAnimation;
    m_geometryAnimation = new QVariantAnimation(this);
    m_geometryAnimating = true;
    m_geometryAnimation->setObjectName(QStringLiteral("screenshotPinnedGeometryAnimation"));
    m_geometryAnimation->setDuration(kThumbnailAnimationDurationMs);
    m_geometryAnimation->setEasingCurve(QEasingCurve::InOutCubic);
    m_geometryAnimation->setStartValue(authoritativeNativeGeometry());
    m_geometryAnimation->setEndValue(nativeTarget);
    connect(m_geometryAnimation, &QVariantAnimation::valueChanged, this,
            [this, nativeTarget](const QVariant& value) {
                const auto frame = value.toRect();
                if (frame != nativeTarget &&
                    !applyWindowGeometry(frame, GeometryMutation::Animation)) {
                    m_geometryAnimation->stop();
                    rollBackThumbnail(!m_thumbnailMode, m_thumbnailTransitionOrigin);
                }
            });
    connect(m_geometryAnimation, &QVariantAnimation::finished, this, [this, nativeTarget] {
        m_geometryAnimating = false;
        if (!applyWindowGeometry(nativeTarget, GeometryMutation::Animation)) {
            rollBackThumbnail(!m_thumbnailMode, m_thumbnailTransitionOrigin);
            return;
        }
        scheduleNativeScaleAdoption();
        updateCanvasViewport();
        updateControlsGeometry();
        if (m_editController)
            m_editController->updatePlacement();
        updateWindowDragCursor(mapFromGlobal(QCursor::pos()));
        if (m_pendingEdit == PendingEdit::Expansion)
            setEditMode(true);
    });
    m_geometryAnimation->start();
}

bool ScreenshotPinnedWindow::applyWindowGeometry(const QRect& nativeGeometry,
                                                 GeometryMutation mutation) {
    if ((mutation == GeometryMutation::Move || mutation == GeometryMutation::Scale ||
         mutation == GeometryMutation::ImageTransform ||
         mutation == GeometryMutation::ContentReplacement) &&
        rejectLockedGeometryChange(nativeGeometry))
        return false;
    if (mutation != GeometryMutation::Attention)
        stopAttentionShake();
    if (!snow_shot::presentation::pinnedContentRect(nativeGeometry).isValid() ||
        m_surface.geometry() == nullptr) {
        return false;
    }

    ScreenshotPinnedNativeGeometryController::Origin origin =
        ScreenshotPinnedNativeGeometryController::Origin::Scale;
    switch (mutation) {
    case GeometryMutation::Move:
        origin = ScreenshotPinnedNativeGeometryController::Origin::UserMove;
        break;
    case GeometryMutation::Scale:
        origin = ScreenshotPinnedNativeGeometryController::Origin::Scale;
        break;
    case GeometryMutation::ImageTransform:
    case GeometryMutation::ImageTransformRollback:
    case GeometryMutation::ContentReplacement:
        origin = ScreenshotPinnedNativeGeometryController::Origin::ImageTransform;
        break;
    case GeometryMutation::Thumbnail:
        origin = ScreenshotPinnedNativeGeometryController::Origin::Thumbnail;
        break;
    case GeometryMutation::HideToTop:
        origin = ScreenshotPinnedNativeGeometryController::Origin::HideToTop;
        break;
    case GeometryMutation::Animation:
    case GeometryMutation::Attention:
        origin = ScreenshotPinnedNativeGeometryController::Origin::Animation;
        break;
    }

    if (mutation == GeometryMutation::Move) {
        exitHideToTop();
    }
    if (!m_surface.geometry()->beginProgrammatic(nativeGeometry, origin)) {
        return false;
    }

    if (!m_surface.applyTarget(screen())) {
        static_cast<void>(
            restoreCommittedNativeGeometry(mutation != GeometryMutation::HideToTop &&
                                           mutation != GeometryMutation::ContentReplacement));
        return false;
    }
    commitNativeGeometry();
    return true;
}

bool ScreenshotPinnedWindow::applyAndVerifyNativeGeometry(const QRect& target) {
    return m_surface.applyAndVerify(target, screen());
}

void ScreenshotPinnedWindow::commitNativeGeometry(bool adoptScale) {
    m_platformPlacement = m_surface.platform()->placement();
    const auto change = m_surface.geometry()->commitTarget();
    if (m_accessibility)
        m_accessibility->update();
    if (change.sizeChanged || change.dpiChanged) {
        if (adoptScale)
            m_preserveScaleForSettledGeometry = false;
        scheduleNativeScaleAdoption();
    }
    // Attention offsets are transient geometry. Other state changes must still
    // schedule saves while shaking; persistenceRecord() keeps the stable placement.
    if (!m_attentionOrigin.isValid() &&
        (change.positionChanged || change.sizeChanged || change.dpiChanged))
        schedulePersistence();
}

void ScreenshotPinnedWindow::handleNativeGeometryObservation() {
    if (!m_presented || m_closing || !m_surface.geometry() || m_surface.isApplying() ||
        m_nativeRestoreInFlight || m_surface.platform()->isMinimized())
        return;
    using Phase = ScreenshotPinnedNativeGeometryController::Phase;
    if (m_surface.geometry()->phase() == Phase::DpiChanging) {
        const QRect target = m_surface.geometry()->targetGeometry();
        if (observedNativeGeometry() != target && !applyAndVerifyNativeGeometry(target)) {
            static_cast<void>(restoreCommittedNativeGeometry());
            return;
        }
        if (m_surface.geometry()->acceptAppliedGeometry(observedNativeGeometry()))
            commitNativeGeometry(true);
        else
            static_cast<void>(restoreCommittedNativeGeometry());
    } else if (m_surface.geometry()->phase() == Phase::Stable &&
               observedNativeGeometry() != m_surface.geometry()->authoritativeGeometry()) {
        static_cast<void>(restoreCommittedNativeGeometry());
    }
}

bool ScreenshotPinnedWindow::controlsInteractiveGeometry() const {
    return m_interactionPlacement.has_value() || m_selectionGeometryActive;
}

bool ScreenshotPinnedWindow::finishNativeGeometryInteraction() {
    if (controlsInteractiveGeometry() || m_surface.geometry() == nullptr ||
        !m_surface.geometry()->hasInteractiveTransaction()) {
        return false;
    }

    const QRect target = m_surface.geometry()->finishInteractiveTarget();
    if (!target.isValid() || target.isEmpty()) {
        m_surface.geometry()->cancelPendingInteraction();
        return false;
    }

    if (observedNativeGeometry() != target && !applyAndVerifyNativeGeometry(target)) {
        static_cast<void>(restoreCommittedNativeGeometry());
        return false;
    }
    commitNativeGeometry(true);
    return true;
}

bool ScreenshotPinnedWindow::shouldReconcileNativeGeometry() const {
    if (!m_surface.geometry())
        return false;
    using Phase = ScreenshotPinnedNativeGeometryController::Phase;
    const auto phase = m_surface.geometry()->phase();
    if (phase == Phase::Stable)
        return true;
    if (!m_surface.geometry()->hasInteractiveTransaction())
        return false;
    // A layered repaint can round the position between two key presses. The
    // accepted target remains authoritative for application-driven drags.
    // A system drag owns its own updates once USER32 starts moving the window.
    return controlsInteractiveGeometry() ||
           ((phase == Phase::MovePending || phase == Phase::ResizePending) &&
            !m_surface.geometry()->hasAcceptedInteractiveGeometry());
}

bool ScreenshotPinnedWindow::reconcilePassiveNativeGeometry() {
    // Minimized rectangles describe the system's icon, not the pinned content.
    // Keep the committed content geometry until the native surface is restored.
    if (m_surface.platform()->isMinimized())
        return false;
    if (m_surface.platform()->usesControlledInteraction()) {
        if (!m_presented || m_closing || m_surface.isApplying() || m_interactionPlacement ||
            !m_platformPlacement || !screen() || m_platformReconciliationPending)
            return false;
        const auto actual = m_surface.platform()->placement();
        if (actual && actual->windowSize == m_platformPlacement->windowSize &&
            QLineF(actual->position, m_platformPlacement->position).length() < .01)
            return false;
        const bool restored = m_surface.applyStablePlacement(*m_platformPlacement, screen());
        if (restored) {
            m_platformPlacement = m_surface.platform()->placement();
            if (m_surface.geometry()->beginProgrammatic(
                    m_surface.platform()->windowGeometry(),
                    ScreenshotPinnedNativeGeometryController::Origin::Restoration))
                static_cast<void>(m_surface.geometry()->commitTarget());
        }
        return restored;
    }
    if (!m_presented || m_closing || internalWinId() == 0 || m_surface.isApplying() ||
        m_nativeRestoreInFlight || !shouldReconcileNativeGeometry())
        return false;
    const QRect target = m_surface.geometry()->targetGeometry();
    if (!target.isValid() || target.isEmpty() || m_surface.platform()->windowGeometry() == target) {
        return false;
    }

    // Layered-window publication rounds Qt's integer-DIP geometry. Restoring the
    // physical rectangle must preserve that freshly painted surface: discarding
    // it queues another expose, whose publication repeats the same rounding.
    {
        const QScopedValueRollback<bool> guard(m_passiveGeometryReconciliationActive, true);
        if (applyAndVerifyNativeGeometry(target))
            return true;
    }

    // An active drag can still restore its press-time geometry. A failure on
    // any selected pin must roll back the entire selection.
    if (m_selectionGeometryActive && m_selectionController) {
        m_selectionController->cancelGeometry();
    } else if (m_interactionPlacement) {
        endControlledInteraction(true);
    } else {
        qCritical("Pinned window passive native geometry could not be reconciled");
        QTimer::singleShot(0, this, &QWidget::close);
    }
    return false;
}

bool ScreenshotPinnedWindow::restoreCommittedNativeGeometry(bool closeOnFailure) {
    // The Windows platform implementation drives SetWindowPos, which delivers
    // WM_WINDOWPOSCHANGED synchronously; that handler re-enters this restore
    // while the geometry still does not match. Bail out of the nested call so
    // the controller state is never mutated re-entrantly and the outer call
    // finishes (and schedules its close-on-failure) instead of recursing.
    if (m_surface.geometry() == nullptr || m_nativeRestoreInFlight) {
        return false;
    }
    m_nativeRestoreInFlight = true;
    const auto restoreGuard = qScopeGuard([this]() { m_nativeRestoreInFlight = false; });

    m_surface.geometry()->prepareRollback();
    const QRect committed = m_surface.geometry()->targetGeometry();
    bool restored = committed.isValid() && !committed.isEmpty();
    restored = restored && applyAndVerifyNativeGeometry(committed);
    if (restored)
        m_platformPlacement = m_surface.platform()->placement();
    if (restored) {
        static_cast<void>(m_surface.geometry()->finishRollback());
        return true;
    }

    const QRect observed = observedNativeGeometry();
    const QRect frame = m_surface.platform()->frameGeometry();
    qCritical("Pinned window native geometry could not be restored: target=(%d,%d %dx%d) "
              "observed=(%d,%d %dx%d) frame=(%d,%d %dx%d)",
              committed.x(), committed.y(), committed.width(), committed.height(), observed.x(),
              observed.y(), observed.width(), observed.height(), frame.x(), frame.y(),
              frame.width(), frame.height());
    if (closeOnFailure) {
        QTimer::singleShot(0, this, &QWidget::close);
    }
    return false;
}

QList<QPointer<ScreenshotPinnedWindow>> ScreenshotPinnedWindow::displayedPinnedWindows() const {
    QList<QPointer<ScreenshotPinnedWindow>> result;
    for (const auto& window : livePinnedWindows()) {
        if (!window || window->isLiveWindow() || !window->m_presented ||
            !window->m_firstContentFramePublished || window->m_closing || window->isMinimized() ||
            (window->m_groupManager &&
             window->groupId() != window->m_groupManager->activeGroupId()))
            continue;
        const auto* handle = window->m_hideToTop->handleWidget();
        if (window->isVisible() || (window->hideToTopActive() && handle && handle->isVisible()))
            result.append(window);
    }
    return result;
}

bool ScreenshotPinnedWindow::displayedActionAvailable(
    DisplayedAction action, const QList<QPointer<ScreenshotPinnedWindow>>& targets) const {
    if (m_closing || !m_firstContentFramePublished || isLiveWindow() || targets.isEmpty())
        return false;
    switch (action) {
    case DisplayedAction::SelectAll:
        return m_selectionController &&
               std::any_of(targets.cbegin(), targets.cend(), [this](const auto& pin) {
                   return m_selectionController->isSelectable(pin);
               });
    case DisplayedAction::Stitch:
    case DisplayedAction::Destroy:
        return m_selectionController;
    case DisplayedAction::CopyFiles:
    case DisplayedAction::Save:
        return canStartBatchExport();
    case DisplayedAction::CopyText:
        return hasBatchClipboardText(targets);
    default:
        return true;
    }
}

bool ScreenshotPinnedWindow::runDisplayedAction(DisplayedAction action) {
    const auto targets = displayedPinnedWindows();
    if (!displayedActionAvailable(action, targets))
        return false;
    const auto apply = [&targets](auto operation) {
        for (const auto& window : targets)
            if (window && !window->m_closing)
                operation(*window);
    };
    switch (action) {
    case DisplayedAction::SelectAll:
        m_selectionController->selectAll(targets);
        break;
    case DisplayedAction::Stitch:
        m_selectionController->stitchWindows(targets);
        break;
    case DisplayedAction::CopyFiles:
        copyPinnedWindowFiles(targets);
        break;
    case DisplayedAction::CopyText:
        copyPinnedWindowText(targets);
        break;
    case DisplayedAction::Save:
        savePinnedWindows(targets, snow_shot::presentation::PinnedBatchScope::Displayed);
        break;
    case DisplayedAction::EnableThumbnail:
    case DisplayedAction::DisableThumbnail:
        apply([action](auto& pin) {
            pin.setThumbnailMode(action == DisplayedAction::EnableThumbnail);
        });
        break;
    case DisplayedAction::EnableHideToTop:
    case DisplayedAction::DisableHideToTop:
        apply(
            [action](auto& pin) { pin.setHideToTop(action == DisplayedAction::EnableHideToTop); });
        break;
    case DisplayedAction::Lock:
    case DisplayedAction::Unlock:
        apply([action](auto& pin) { pin.setLockedMode(action == DisplayedAction::Lock); });
        break;
    case DisplayedAction::Close:
        runCloseBatch(CloseCommand::CloseDisplayed, {targets});
        break;
    case DisplayedAction::Destroy:
        m_selectionController->destroyDisplayedWindows(this, targets);
        break;
    }
    return true;
}

void ScreenshotPinnedWindow::createBatchActionsMenu(adqt::widgets::AdContextMenu* menu) {
    m_batchActionsMenu = menu;
    menu->setObjectName(QStringLiteral("screenshotPinnedBatchActionsMenu"));
    const auto add = [this, menu](DisplayedAction command, const QString& text, const char* source,
                                  const char* name) {
        auto* action = menu->addItem(text);
        setActionTranslationSource(action, source);
        action->setObjectName(QString::fromLatin1(name));
        action->setData(static_cast<int>(command));
        connect(action, &QAction::triggered, this,
                [this, command] { runDisplayedAction(command); });
        return action;
    };
    add(DisplayedAction::SelectAll, tr("Select all"), "Select all",
        "screenshotPinnedBatchSelectAllAction");
    add(DisplayedAction::Stitch, tr("Image stitching"), "Image stitching",
        "screenshotPinnedBatchImageStitchingAction");
    add(DisplayedAction::CopyFiles, tr("Copy files to clipboard"), "Copy files to clipboard",
        "screenshotPinnedBatchCopyFilesToClipboardAction");
    add(DisplayedAction::CopyText, tr("Copy text to clipboard"), "Copy text to clipboard",
        "screenshotPinnedBatchCopyTextToClipboardAction");
    add(DisplayedAction::Save, tr("Save as file"), "Save as file",
        "screenshotPinnedBatchSaveAsFileAction");
    menu->addSeparator();
    add(DisplayedAction::EnableThumbnail, tr("Enable thumbnail mode"), "Enable thumbnail mode",
        "screenshotPinnedBatchEnableThumbnailAction");
    add(DisplayedAction::DisableThumbnail, tr("Disable thumbnail mode"), "Disable thumbnail mode",
        "screenshotPinnedBatchDisableThumbnailAction");
    add(DisplayedAction::EnableHideToTop, tr("Enable hide at top"), "Enable hide at top",
        "screenshotPinnedBatchEnableHideToTopAction");
    add(DisplayedAction::DisableHideToTop, tr("Disable hide at top"), "Disable hide at top",
        "screenshotPinnedBatchDisableHideToTopAction");
    add(DisplayedAction::Lock, tr("Enable lock mode"), "Enable lock mode",
        "screenshotPinnedBatchEnableLockAction");
    add(DisplayedAction::Unlock, tr("Disable lock mode"), "Disable lock mode",
        "screenshotPinnedBatchDisableLockAction");
    menu->addSeparator();
    add(DisplayedAction::Close, tr("Close"), "Close", "screenshotPinnedBatchCloseAction");
    menu->setActionDanger(add(DisplayedAction::Destroy, tr("Destroy"), "Destroy",
                              "screenshotPinnedBatchDestroyAction"));
    menu->addSeparator();
    auto* count = menu->addItem(QString());
    count->setObjectName(QStringLiteral("screenshotPinnedBatchDisplayedCount"));
    count->setEnabled(false);
    connect(menu, &QMenu::aboutToShow, this, &ScreenshotPinnedWindow::refreshBatchActionsMenu);
    refreshMenuShortcutDisplays();
    refreshBatchActionsMenu();
}

void ScreenshotPinnedWindow::refreshBatchActionsMenu() {
    if (!m_batchActionsMenu || m_batchActionsMenu->isRetiring())
        return;
    const auto targets = displayedPinnedWindows();
    for (auto* action : m_batchActionsMenu->actions()) {
        if (action->isSeparator())
            continue;
        if (action->data().isValid()) {
            action->setEnabled(displayedActionAvailable(
                static_cast<DisplayedAction>(action->data().toInt()), targets));
        } else {
            action->setText(tr("%n window(s) displayed", nullptr, int(targets.size())));
            action->setEnabled(false);
        }
    }
}

void ScreenshotPinnedWindow::notifyBatchClipboardTextChanged() {
    if (!m_firstContentFramePublished || isLiveWindow())
        return;
    emit batchClipboardTextChanged();
    for (const auto& window : livePinnedWindows()) {
        if (window && window->m_batchActionsMenu &&
            (window->m_batchActionsMenu->isPopupVisible() ||
             (window->m_contextMenu && window->m_contextMenu->isPopupVisible())))
            QMetaObject::invokeMethod(window.data(),
                                      &ScreenshotPinnedWindow::refreshBatchActionsMenu,
                                      Qt::QueuedConnection);
    }
}

void ScreenshotPinnedWindow::showAllPinnedWindows() {
    if (m_showAllWindowsRequested) {
        m_showAllWindowsRequested();
        return;
    }
    if (m_groupManager) {
        m_groupManager->requestShowAllWindows();
        return;
    }
    const auto windows = livePinnedWindows();
    for (const QPointer<ScreenshotPinnedWindow>& window : windows) {
        if (window != nullptr && window->m_presented && !window->m_closing &&
            (window->m_groupManager == nullptr ||
             window->groupId() == window->m_groupManager->activeGroupId())) {
            if (window->hideToTopActive()) {
                window->m_hideToTop->setSuppressed(false);
            } else {
                window->show();
                window->raise();
            }
        }
    }
}

void ScreenshotPinnedWindow::hideOtherPinnedWindows() {
    if (m_hideOtherWindowsRequested) {
        m_hideOtherWindowsRequested(m_persistenceId);
        return;
    }
    if (m_groupManager) {
        m_groupManager->requestHideOtherWindows(m_persistenceId);
        return;
    }
    const auto windows = livePinnedWindows();
    for (const QPointer<ScreenshotPinnedWindow>& window : windows) {
        if (window != nullptr && window != this && window->m_presented && !window->m_closing &&
            (window->m_groupManager == nullptr ||
             window->groupId() == window->m_groupManager->activeGroupId())) {
            static_cast<void>(window->requestHide());
        }
    }
    show();
    raise();
}

ScreenshotPinnedWindow::OtherWindowsVisibilityResult
ScreenshotPinnedWindow::toggleOtherWindowsForShake() {
    if (m_shakeToggleOtherWindowsRequested)
        return m_shakeToggleOtherWindowsRequested(m_persistenceId);
    OtherWindowsVisibilityResult result{true, false};
    const auto windows = livePinnedWindows();
    const auto eligible = [this](const auto& window) {
        return window && window != this && !window->isLiveWindow() && window->m_presented &&
               window->sourcePinAvailable() && window->m_groupId == m_groupId;
    };
    const auto isHidden = [](const auto& window) {
        const auto* handle = window->m_hideToTop->handleWidget();
        return !window->isVisible() &&
               !(window->hideToTopActive() && handle && handle->isVisible());
    };
    const bool showHidden = std::any_of(windows.cbegin(), windows.cend(), [&](const auto& window) {
        return eligible(window) && isHidden(window);
    });
    if (showHidden)
        result.action = OtherWindowsVisibilityResult::Action::Show;
    for (const auto& window : windows) {
        if (!eligible(window))
            continue;
        if (showHidden) {
            if (isHidden(window)) {
                window->showPreservingStacking();
                result.changed |= window && !isHidden(window);
            }
            continue;
        }
        const bool hidden = window->requestHide();
        result.success &= hidden;
        result.changed |= hidden;
    }
    if (!result.success)
        showPinnedRecognitionMessage(this, tr("Other windows could not be hidden"), true);
    return result;
}

void ScreenshotPinnedWindow::showShakeMessage(bool restart) {
    if (restart)
        m_shakeMessageDeadline.setRemainingTime(3000);
    const qint64 remaining = m_shakeMessageDeadline.remainingTime();
    if (remaining <= 0)
        return;
    adqt::widgets::AdMessage::Request message;
    message.key = QStringLiteral("pinned-shake-hide-others");
    message.content = m_shakeMessageAction == OtherWindowsVisibilityResult::Action::Show
                          ? tr("Other windows shown")
                          : tr("Other windows hidden");
    message.durationMs = static_cast<int>(remaining);
    message.pauseOnHover = false;
    m_shakeMessage = adqt::widgets::AdMessageService::success(std::move(message), this);
}

ScreenshotPinnedWindow::CloseTargets ScreenshotPinnedWindow::groupCloseTargets(
    const QList<QPointer<ScreenshotPinnedWindow>>& keep) const {
    CloseTargets targets;
    targets.groupId = m_groupManager ? m_groupManager->activeGroupId() : groupId();
    QSet<QString> liveIds;
    for (const auto& window : livePinnedWindows()) {
        if (!window || !window->m_presented || window->m_closing ||
            window->m_groupManager != m_groupManager)
            continue;
        liveIds.insert(window->persistenceId());
        if (window->groupId() == targets.groupId && !keep.contains(window))
            targets.windows.append(window);
    }
    if (m_unpresentedGroupPins)
        targets.unpresented = m_unpresentedGroupPins(targets.groupId, liveIds);
    return targets;
}

void ScreenshotPinnedWindow::hideForClosing() {
    cancelPendingEdit();
    if (m_stackingCoordinator)
        m_stackingCoordinator->retiring(this);
    endWindowShake(true);
    const bool firstClose = !m_closing;
    m_closing = true;
    cancelCropPreparation();
    if (m_scaleLabel)
        m_scaleLabel->dismiss();
    if (m_animationPlayback)
        m_animationPlayback->clear();
    m_pointerPresence->setActive(false);
    m_hideToTop->shutdown();
    if (m_editController != nullptr && m_editController->toolbarWindow() != nullptr)
        m_editController->toolbarWindow()->hide();
    if (m_clickThroughExitButton != nullptr)
        m_clickThroughExitButton->hide();
    if (m_clickThroughOpacityEditor != nullptr)
        m_clickThroughOpacityEditor->hide();
    hide();
    if (firstClose)
        stopRecognition();
}

void ScreenshotPinnedWindow::requestUserClose() {
    requestCloseCommand(CloseCommand::Close);
}

bool ScreenshotPinnedWindow::requestHide() {
    if (isLiveWindow())
        return false;
    if (m_closing)
        return false;
    if (!persistPendingReplacementBeforeClose())
        return false;
    auto snapshot = persistenceRecord();
    snapshot.hidden = true;
    if (m_persistenceHider && !m_persistenceHider(snapshot))
        return false;
    if (m_selectionController)
        m_selectionController->unregisterWindow(this);
    stopAttentionShake();
    if (m_groupManager)
        m_groupManager->markWindowClosing(this);
    m_inactiveGroupClosing = false;
    m_deferredInactiveGroupClose = false;
    m_closeIntent = snow_shot::storage::PinnedWindowCloseIntent::Hide;
    if (m_persistenceTimer)
        m_persistenceTimer->stop();
    m_closeSnapshot = std::move(snapshot);
    m_closeStatePersisted = static_cast<bool>(m_persistenceHider);
    m_sourcePinAvailable = false;
    return close();
}

void ScreenshotPinnedWindow::closeAfterConfirmation() {
    if (m_closing) {
        return;
    }
    if (m_pendingEdit == PendingEdit::Expansion || m_pendingEdit == PendingEdit::FirstFrame)
        cancelPendingEdit();
    if (m_editController != nullptr && m_editController->editMode()) {
        setEditMode(false);
    }
    if (!persistPendingReplacementBeforeClose())
        return;
    if (m_selectionController)
        m_selectionController->unregisterWindow(this);
    m_inactiveGroupClosing = false;
    stopAttentionShake();
    if (m_groupManager)
        m_groupManager->markWindowClosing(this);
    m_closeIntent = snow_shot::storage::PinnedWindowCloseIntent::Close;
    if (m_persistenceTimer)
        m_persistenceTimer->stop();
    m_closeSnapshot = persistenceRecord();
    m_sourcePinAvailable = false;
    hideForClosing();
    if (!isLiveWindow() && m_persistenceCloser) {
        m_closeStatePersisted = true;
        m_persistenceCloser(*m_closeSnapshot);
    }
    QTimer::singleShot(0, this, [this]() { close(); });
}

void ScreenshotPinnedWindow::stopAttentionShake() {
    m_attentionPending = false;
    if (!m_attentionOrigin.isValid())
        return;
    if (m_attentionAnimation)
        m_attentionAnimation->stop();
    const QRect origin = m_attentionOrigin;
    static_cast<void>(applyWindowGeometry(origin, GeometryMutation::Attention));
    if (m_attentionPlacement && m_surface.platform()->usesControlledInteraction()) {
        // Keep subpixel desktop placement on platforms whose stable placement
        // has more precision than the integer geometry used by the animation.
        if (m_surface.applyStablePlacement(*m_attentionPlacement, screen()))
            m_platformPlacement = m_surface.platform()->placement();
    }
    m_attentionOrigin = {};
    m_attentionPlacement.reset();
}

void ScreenshotPinnedWindow::shakeForAttention() {
    if (!sourcePinAvailable() || m_attentionOrigin.isValid())
        return;
    if (!m_firstContentFramePublished) {
        m_attentionPending = true;
        return;
    }
    if (m_systemSizingActive || m_interactionPlacement ||
        (m_surface.geometry() && m_surface.geometry()->hasInteractiveTransaction()))
        return;
    showFromManagement();
    if (m_lockedMode)
        return;
    exitHideToTop();
    if (!restoreFromThumbnailImmediately())
        return;
    m_attentionOrigin = authoritativeNativeGeometry();
    if (!m_attentionOrigin.isValid())
        return;
    m_attentionPlacement = m_surface.platform()->placement();
    if (!m_attentionAnimation) {
        m_attentionAnimation = new QVariantAnimation(this);
        m_attentionAnimation->setObjectName(QStringLiteral("screenshotPinnedShakeAnimation"));
        m_attentionAnimation->setDuration(300);
        m_attentionAnimation->setStartValue(0.0);
        m_attentionAnimation->setKeyValueAt(1.0 / 6.0, -1.0);
        m_attentionAnimation->setKeyValueAt(2.0 / 6.0, 1.0);
        m_attentionAnimation->setKeyValueAt(3.0 / 6.0, -0.75);
        m_attentionAnimation->setKeyValueAt(4.0 / 6.0, 0.5);
        m_attentionAnimation->setKeyValueAt(5.0 / 6.0, -0.25);
        m_attentionAnimation->setEndValue(0.0);
        connect(m_attentionAnimation, &QVariantAnimation::valueChanged, this,
                [this](const QVariant& value) {
                    if (!m_attentionOrigin.isValid())
                        return;
                    const qreal scale =
                        screen() && !m_surface.platform()->usesControlledInteraction()
                            ? screen()->devicePixelRatio()
                            : 1.0;
                    const QRect target =
                        m_attentionOrigin.translated(qRound(6.0 * scale * value.toDouble()), 0);
                    if (!applyWindowGeometry(target, GeometryMutation::Attention))
                        stopAttentionShake();
                });
        connect(m_attentionAnimation, &QVariantAnimation::finished, this,
                &ScreenshotPinnedWindow::stopAttentionShake);
    }
    m_attentionAnimation->start();
}

void ScreenshotPinnedWindow::showFromManagement() {
    if (m_closing)
        return;
    if (hideToTopActive())
        m_hideToTop->setSuppressed(false);
    else {
        setShowWithoutActivating(m_clickThroughActive);
        if (m_stackingCoordinator)
            m_stackingCoordinator->promote(this);
        show();
        raise();
        if (!m_clickThroughActive)
            activateWindow();
    }
}

void ScreenshotPinnedWindow::setShowWithoutActivating(bool enabled) {
    setAttribute(Qt::WA_ShowWithoutActivating, enabled);
    // Qt copies this hint when creating the native window. Pooled shells already
    // have a handle, so changing only the widget attribute leaves a stale hint.
    if (auto* handle = windowHandle())
        handle->setProperty("_q_showWithoutActivating", enabled);
}

void ScreenshotPinnedWindow::showPreservingStacking() {
    if (m_closing)
        return;
    if (hideToTopActive()) {
        m_hideToTop->setSuppressed(false);
        return;
    }
    setShowWithoutActivating(true);
    show();
    if (m_stackingCoordinator)
        m_stackingCoordinator->presented(this, true);
}

void ScreenshotPinnedWindow::requestDestroy() {
    if (isLiveWindow()) {
        closeLiveWindow();
        return;
    }
    if (m_selectionController)
        m_selectionController->unregisterWindow(this);
    stopAttentionShake();
    if (m_groupManager)
        m_groupManager->markWindowClosing(this);
    m_closeIntent = snow_shot::storage::PinnedWindowCloseIntent::Destroy;
    m_persistenceRemovalRequested = true;
    if (m_persistenceTimer)
        m_persistenceTimer->stop();
    removePersistence();
    m_inactiveGroupClosing = false;
    m_closing = true;
    if (m_scaleLabel)
        m_scaleLabel->dismiss();
    stopRecognition();
    QTimer::singleShot(0, this, [this]() { close(); });
}

void ScreenshotPinnedWindow::confirmDestroy() {
    requestCloseCommand(CloseCommand::Destroy);
}

struct ScreenshotPinnedWindow::CloseBatch {
    struct Target {
        QPointer<ScreenshotPinnedWindow> window;
        QString id;
        quint64 generation;
        bool exitAnnotation;

        bool operator==(const Target&) const = default;
        bool current() const {
            return window && !window->m_closing && window->persistenceId() == id &&
                   window->m_presentationGeneration == generation;
        }
    };
    CloseCommand command;
    QList<Target> targets;
    QString groupId;
    snow_shot::storage::UnpresentedPins unpresented;
    int count = 0;
    std::optional<quint64> selectionRevision;
    quint64 ownerGeneration;
    QPointer<adqt::widgets::AdModal> modal;
    QMetaObject::Connection selectionChanged;

    bool destroy() const {
        return command == CloseCommand::Destroy || command == CloseCommand::DestroyDisplayed;
    }
    bool shared() const {
        return selectionRevision || command == CloseCommand::DestroyDisplayed ||
               command == CloseCommand::CloseDisplayed || command == CloseCommand::CloseAll;
    }
};

bool ScreenshotPinnedWindow::reuseOrDismissCloseConfirmation(const CloseBatch& next, bool confirm) {
    const auto pending = m_pendingCloseBatch;
    if (!pending || !pending->modal || !pending->modal->isOpen())
        return false;
    if (confirm && !m_closing && m_presentationGeneration == pending->ownerGeneration &&
        pending->command == next.command && pending->selectionRevision == next.selectionRevision &&
        pending->targets == next.targets && pending->groupId == next.groupId &&
        pending->unpresented == next.unpresented) {
        pending->modal->present();
        return true;
    }
    pending->modal->reject();
    return false;
}

void ScreenshotPinnedWindow::requestCloseCommand(CloseCommand command, bool useSelection) {
    if (m_closing)
        return;
    if (command == CloseCommand::CloseAll) {
        runCloseBatch(command, groupCloseTargets({}));
        return;
    }
    const auto members =
        useSelection ? commandWindows() : QList<QPointer<ScreenshotPinnedWindow>>{this};
    const bool selected = members.size() > 1;
    if (command == CloseCommand::CloseOthers)
        runCloseBatch(command, groupCloseTargets(members), selected);
    else
        runCloseBatch(command, {members}, selected);
}

void ScreenshotPinnedWindow::runCloseBatch(CloseCommand command, const CloseTargets& targets,
                                           bool selectionDependent) {
    using adqt::widgets::AdModal;
    if (m_closing || targets.isEmpty())
        return;
    const snow_shot::storage::PinToScreenSettings settings;
    auto batch = std::make_shared<CloseBatch>();
    batch->command = command;
    batch->groupId = targets.groupId;
    batch->unpresented = targets.unpresented;
    batch->count = static_cast<int>(batch->unpresented.size());
    batch->ownerGeneration = m_presentationGeneration;
    if (selectionDependent)
        batch->selectionRevision = m_selectionController->selectionRevision();
    const bool exitFirst = !batch->destroy() && settings.exitAnnotationModeBeforeClosing();
    QSet<ScreenshotPinnedWindow*> seen;
    for (const auto& window : targets.windows) {
        if (!window || window->m_closing || seen.contains(window))
            continue;
        seen.insert(window);
        const bool exitAnnotation = exitFirst && window->editModeRequested();
        batch->targets.append(
            {window, window->persistenceId(), window->m_presentationGeneration, exitAnnotation});
        if (!exitAnnotation)
            ++batch->count;
    }
    if (batch->targets.isEmpty() && batch->unpresented.isEmpty())
        return;
    const bool confirm =
        batch->count > 0 && (batch->destroy() ? settings.confirmBeforeDestroyingWindow()
                                              : settings.confirmBeforeClosingWindow());
    const QPointer<ScreenshotPinnedWindow> guard(this);
    if (batch->shared() && m_selectionController) {
        auto* owner = m_selectionController->batchConfirmationOwner();
        if (owner && owner != this && owner->reuseOrDismissCloseConfirmation(*batch, confirm))
            return;
    }
    if (!guard || reuseOrDismissCloseConfirmation(*batch, confirm))
        return;
    if (!guard || m_closing ||
        (batch->selectionRevision &&
         (!m_selectionController ||
          *batch->selectionRevision != m_selectionController->selectionRevision())))
        return;
    if (!confirm) {
        applyCloseBatch(*batch);
        return;
    }

    auto* modal = snow_shot::presentation::modal_window::createConfirmation(
        this, this, {}, [destroy = batch->destroy()] {
            const snow_shot::storage::PinToScreenSettings settings;
            return destroy ? settings.setConfirmBeforeDestroyingWindow(false)
                           : settings.setConfirmBeforeClosingWindow(false);
        });
    batch->modal = modal;
    m_pendingCloseBatch = batch;
    if (batch->shared() && m_selectionController)
        m_selectionController->trackBatchConfirmation(modal);
    if (batch->destroy() && batch->shared()) {
        modal->setObjectName(QStringLiteral("screenshotPinnedSelectionDestroyConfirmation"));
    } else {
        modal->setObjectName(batch->destroy()
                                 ? QStringLiteral("screenshotPinnedDestroyConfirmation")
                                 : QStringLiteral("screenshotPinnedCloseConfirmation"));
    }
    modal->setProperty("pinnedSelectionCount", batch->count);
    modal->setProperty("pinnedDisplayedBatch", command == CloseCommand::DestroyDisplayed ||
                                                   command == CloseCommand::CloseDisplayed);
    if (batch->destroy())
        modal->setAcceptAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
    retranslateCloseConfirmations();
    if (selectionDependent) {
        batch->selectionChanged =
            connect(m_selectionController,
                    &snow_shot::presentation::PinnedWindowSelectionController::selectionChanged,
                    modal, &AdModal::reject);
    }
    if (m_selectionController)
        connect(m_selectionController, &QObject::destroyed, modal, &AdModal::reject);
    connect(modal, &AdModal::accepted, this, [this, batch] {
        if (m_pendingCloseBatch != batch)
            return;
        disconnect(batch->selectionChanged);
        m_pendingCloseBatch.reset();
        applyCloseBatch(*batch);
    });
    connect(modal, &AdModal::finished, this, [this, batch] {
        if (m_pendingCloseBatch == batch)
            m_pendingCloseBatch.reset();
    });
    modal->open();
}

void ScreenshotPinnedWindow::applyCloseBatch(const CloseBatch& batch) {
    const bool exitFirst =
        !batch.destroy() &&
        snow_shot::storage::PinToScreenSettings().exitAnnotationModeBeforeClosing();
    auto targets = batch.targets;
    auto unpresented = batch.unpresented;
    if (!unpresented.isEmpty()) {
        // A restore can publish its window while the confirmation is open.
        for (const auto& window : livePinnedWindows()) {
            if (!window || !window->m_presented || window->m_closing ||
                window->m_groupManager != m_groupManager)
                continue;
            auto it = unpresented.find(window->persistenceId());
            if (it == unpresented.end())
                continue;
            if (window->groupId() != batch.groupId ||
                it.value() == snow_shot::storage::UnpresentedPinState::Hidden)
                return;
            targets.append({window, it.key(), window->m_presentationGeneration, false});
            unpresented.erase(it);
        }
    }
    if (m_closing || m_presentationGeneration != batch.ownerGeneration ||
        (batch.selectionRevision &&
         (!m_selectionController ||
          *batch.selectionRevision != m_selectionController->selectionRevision())) ||
        !std::all_of(targets.cbegin(), targets.cend(), [exitFirst](const auto& target) {
            return target.current() &&
                   target.exitAnnotation == (exitFirst && target.window->editModeRequested());
        }))
        return;

    auto stacking = m_stackingCoordinator;
    if (stacking)
        stacking->beginMutation();
    const auto mutation = qScopeGuard([stacking] {
        if (stacking)
            stacking->endMutation();
    });
    if (!unpresented.isEmpty() &&
        (!m_closeUnpresentedPins || !m_closeUnpresentedPins(batch.groupId, unpresented)))
        return;
    if (batch.destroy() && m_selectionController) {
        QVector<QString> ids;
        for (const auto& target : targets)
            ids.append(target.id);
        if (!m_selectionController->destroyWindowRecords(this, ids))
            return;
    }
    for (const auto& target : targets) {
        if (!target.current())
            continue;
        if (batch.destroy())
            target.window->requestDestroy();
        else if (target.exitAnnotation)
            target.window->setEditMode(false);
        else
            target.window->closeAfterConfirmation();
    }
}

void ScreenshotPinnedWindow::retranslateCloseConfirmations() {
    if (!m_pendingCloseBatch || !m_pendingCloseBatch->modal)
        return;
    const auto& batch = *m_pendingCloseBatch;
    auto* modal = batch.modal.data();
    const bool singleWindow =
        (batch.command == CloseCommand::Close || batch.command == CloseCommand::Destroy) &&
        !batch.selectionRevision;
    if (batch.destroy()) {
        if (batch.command == CloseCommand::DestroyDisplayed)
            modal->setWindowTitle(tr("Destroy displayed windows"));
        else if (batch.selectionRevision)
            modal->setWindowTitle(tr("Destroy selected windows"));
        else
            modal->setWindowTitle(tr("Destroy pinned window"));
        modal->setText(singleWindow
                           ? tr("Destroy this pinned window? This action cannot be undone")
                           : tr("Destroy %n pinned window(s)? This action cannot be undone",
                                nullptr, batch.count));
        modal->setAcceptText(tr("Destroy"));
    } else {
        if (batch.command == CloseCommand::CloseOthers)
            modal->setWindowTitle(tr("Close other windows"));
        else
            modal->setWindowTitle(batch.count == 1 ? tr("Close pinned window")
                                                   : tr("Close pinned windows"));
        modal->setText(singleWindow ? tr("Close this pinned window?")
                                    : tr("Close %n pinned window(s)?", nullptr, batch.count));
        modal->setAcceptText(tr("Close"));
    }
    modal->setRejectText(tr("Cancel"));
}

std::optional<QPoint> ScreenshotPinnedWindow::physicalCursorPosition() const {
    if (m_surface.platform()->usesControlledInteraction() && screen()) {
        const auto desktop = m_surface.platform()->pointerPosition();
        if (!desktop)
            return std::nullopt;
        return screen()->geometry().topLeft() +
               ((*desktop - QPointF(screen()->geometry().topLeft())) *
                pinned_platform::pinnedGeometryScale(screen()->devicePixelRatio()))
                   .toPoint();
    }
    return m_physicalCursor != nullptr ? m_physicalCursor->position() : std::nullopt;
}

bool ScreenshotPinnedWindow::cursorMovementEnabled() const {
    return !m_closing && (m_windowDragActive || !m_ocrMode) && m_physicalCursor &&
           m_physicalCursor->isSupported();
}

bool ScreenshotPinnedWindow::moveCursorOnePixel(const QPoint& direction) {
    if (!cursorMovementEnabled()) {
        return false;
    }
    int physicalStep = 1;
    const bool logical = pinned_platform::kPinnedGeometryUnits ==
                         pinned_platform::PinnedGeometryUnits::LogicalPixels;
    if (logical) {
        const auto desktop = m_surface.platform()->pointerPosition();
        QScreen* pointerScreen = desktop ? pinned_platform::pinnedDisplayAt(*desktop) : screen();
        if (pointerScreen)
            physicalStep = std::max(1, qRound(pointerScreen->devicePixelRatio()));
    }
    endWindowShake(true);
    const auto result = m_physicalCursor->movePixels(direction, physicalStep,
                                                     [this] { confirmPendingMouseDrag(); });
    if (!result.commandApplied()) {
        return false;
    }
    const auto position = logical ? physicalCursorPosition() : result.position;
    if (!position) {
        return true;
    }

    // A system move already owns its press. For an application-owned drag the
    // verified position supersedes any queued mouse sample, however the drag began.
    if (m_mouseStroke && m_mouseStroke->physicalOrigin && m_mouseStroke->press.dragConfirmed() &&
        m_mouseStroke->press.drag) {
        if (m_mouseStroke->started || startPendingMouseDrag(nullptr))
            updatePhysicalDrag(*position, true);
    } else if (m_interactionPlacement && m_surface.platform()->usesControlledInteraction() &&
               !result.mouseMoveDispatched) {
        if (const auto desktop = m_surface.platform()->pointerPosition())
            updateControlledInteraction(*desktop);
    }
    // During a native drag, USER32 moves the window in response to the cursor.
    if (!m_windowDragActive && m_editController != nullptr &&
        m_editController->canvasColorSamplingActive()) {
        m_editController->updateCanvasColorSamplingAfterCursorMove(*position);
    }
    return true;
}

bool ScreenshotPinnedWindow::startWindowMove(std::optional<QPoint> nativePress) {
    if (m_lockedMode) {
        showLockedReadout();
        return false;
    }
    stopAttentionShake();
    if (m_surface.platform()->usesControlledInteraction()) {
        return beginControlledInteraction(
            m_surface.platform()->pointerPosition().value_or(QPointF(QCursor::pos())), {});
    }
    QWindow* handle = windowHandle();
    if (!windowDragEnabled() || m_surface.geometry() == nullptr || handle == nullptr) {
        return false;
    }
    if (m_recognitionContent != nullptr && (m_ocrMode || m_hiddenTextSelection)) {
        m_recognitionContent->clearTextSelection();
    }
    const auto nativeCursor = physicalCursorPosition();
    if (!nativeCursor || !m_surface.geometry()->beginMove(nativePress.value_or(*nativeCursor)))
        return false;
    // USER32 anchors its move at the current pointer. Apply the first drag delta inside
    // the same geometry transaction before the system takes over.
    const bool moved = nativePress && *nativePress != *nativeCursor;
    if (moved) {
        const QRect target = m_surface.geometry()->updateMove({}, *nativeCursor);
        // Crossing displays in the first move can synchronously adopt a new DPI target.
        if (!applyAndVerifyNativeGeometry(target) &&
            observedNativeGeometry() != m_surface.geometry()->targetGeometry()) {
            static_cast<void>(restoreCommittedNativeGeometry());
            return false;
        }
        exitHideToTop();
    }
    // The system move loop owns the drag. It tracks the pointer itself and,
    // on a cross-monitor transition, switches the window's DPI at the same
    // moment and with the same pointer-relative anchoring as every other
    // top-level window; the WM_DPICHANGED suggestion it produces is adopted
    // verbatim and the scale value re-derives from the settled physical
    // size. Driving the move with per-message SetWindowPos calls instead
    // would make USER32 apply the destination DPI around the requested
    // top-left once the window body crosses, which native drags never do.
    static_cast<void>(m_surface.platform()->activate());
    const bool pauseHideEntry =
        hideToTopActive() && m_hideToTop->animation().state() == QAbstractAnimation::Running;
    if (pauseHideEntry) {
        m_hideToTop->animation().pause();
    }
    if (m_surface.platform()->startSystemMove()) {
        // Qt releases its mouse capture before posting SC_DRAGMOVE. Mark the
        // drag active after that handoff so WM_CAPTURECHANGED cannot cancel it.
        m_windowDragActive = true;
        setWindowDragCursor(Qt::ClosedHandCursor);
        m_surface.platform()->setSystemMoveActive(true);
        beginWindowShake(QPointF(*nativeCursor), true);
        return true;
    }
    finishWindowMove();
    if (moved)
        static_cast<void>(restoreCommittedNativeGeometry());
    else
        m_surface.geometry()->cancelPendingInteraction();
    if (pauseHideEntry && hideToTopActive()) {
        m_hideToTop->animation().resume();
    }
    return false;
}

QPointF ScreenshotPinnedWindow::localCursorPosition() const {
    // Use the same physical client coordinates as native hit testing.
    if (const auto pointer = physicalCursorPosition()) {
        const ScreenshotPinnedGeometryMapping mapping(currentNativeGeometry(), size(),
                                                      devicePixelRatioF());
        if (mapping.isValid())
            return mapping.localPosition(*pointer);
    }
    return mapFromGlobal(QCursor::pos());
}

void ScreenshotPinnedWindow::finishWindowMove(bool cancel, Qt::KeyboardModifiers modifiers) {
    if (m_interactionPlacement)
        endControlledInteraction(cancel);
    endWindowShake(cancel);
    m_surface.platform()->setSystemMoveActive(false);
    const bool wasActive = m_windowDragActive;
    m_windowDragActive = false;
    if (wasActive) {
        if (hideToTopActive() &&
            m_hideToTop->state() == ScreenshotPinnedHideToTopController::State::Entering &&
            m_hideToTop->animation().state() == QAbstractAnimation::Paused) {
            m_hideToTop->animation().resume();
        }
        endAuxiliaryWindowInteraction();
        updateWindowDragCursor(localCursorPosition(), modifiers);
    }
}

bool ScreenshotPinnedWindow::windowDragEnabled() const {
    return !m_lockedMode && windowDragEligible();
}

bool ScreenshotPinnedWindow::windowDragEligible() const {
    if (m_closing || m_geometryAnimating || windowHandle() == nullptr) {
        return false;
    }
    if (m_ocrMode || m_hiddenTextSelection) {
        return m_recognitionSession != nullptr && !m_recognitionSession->editing() &&
               (m_displayOcrPresentation != nullptr ||
                (m_hiddenTextSelection && m_formattedTextAvailable)) &&
               m_recognitionContent != nullptr && !textSelectionInProgress(*m_recognitionContent);
    }
    return m_editController == nullptr || !m_editController->editMode() ||
           m_editController->resizeWindowToolActive();
}

bool ScreenshotPinnedWindow::windowDragEnabledAt(const QPoint& position,
                                                 Qt::KeyboardModifiers modifiers) const {
    return !m_lockedMode && windowDragEligibleAt(position, modifiers);
}

bool ScreenshotPinnedWindow::windowDragEligibleAt(const QPoint& position,
                                                  Qt::KeyboardModifiers modifiers) const {
    if (!windowDragEligible() || !rect().contains(position) || isControlsPanelPosition(position)) {
        return false;
    }
    if (!containsContentPosition(position))
        return true;
    // Alt reserves the press for moving the pin, including over selectable text.
    return modifiers.testFlag(Qt::AltModifier) || !(m_ocrMode || m_hiddenTextSelection) ||
           (m_recognitionContent != nullptr && m_recognitionContent->isVisible() &&
            m_recognitionContent->isOcrBackgroundAt(m_recognitionContent->mapFrom(this, position)));
}

bool ScreenshotPinnedWindow::windowMoveEligibleForPointer(const QPoint& position,
                                                          Qt::KeyboardModifiers modifiers) const {
    if (!windowDragEligibleAt(position, modifiers)) {
        return false;
    }
    if (m_recognitionContent != nullptr && m_recognitionContent->isVisible() &&
        m_recognitionContent->boxSelectionEnabled() && containsContentPosition(position) &&
        !modifiers.testFlag(Qt::ControlModifier)) {
        return modifiers.testFlag(Qt::AltModifier);
    }
    return true;
}

bool ScreenshotPinnedWindow::windowMoveEnabledForPointer(const QPoint& position,
                                                         Qt::KeyboardModifiers modifiers) const {
    return !m_lockedMode && windowMoveEligibleForPointer(position, modifiers);
}

void ScreenshotPinnedWindow::setWindowDragCursor(Qt::CursorShape shape) {
    // An embedded widget can change the effective cursor independently. Repair
    // only the affected surfaces so ordinary hover does not republish the cursor.
    if (m_canvas && (!m_windowDragCursorSet || m_canvas->cursor().shape() != shape))
        m_canvas->setCursorForLayer(SnowCanvasCursorLayer::Host, QCursor(shape));
    if (!m_windowDragCursorSet || cursor().shape() != shape)
        setCursor(shape);
    if (m_recognitionContent && m_recognitionContent->cursor().shape() != shape)
        m_recognitionContent->setCursor(shape);
    if (auto* handle = windowHandle(); handle && handle->cursor().shape() != shape)
        handle->setCursor(QCursor(shape));
    m_windowDragCursorSet = true;
}

void ScreenshotPinnedWindow::clearWindowDragCursor(std::optional<QPointF> hover) {
    if (!m_windowDragCursorSet || m_deferCursorUpdate) {
        return;
    }
    // The pin consumed the release. Text must get its cursor back even when the
    // pointer remains stationary and no hover is delivered to the child.
    const bool overText =
        hover && m_recognitionContent && m_recognitionContent->isVisible() &&
        !isControlsPanelPosition(hover->toPoint()) &&
        m_recognitionContent->textHitAt(m_recognitionContent->mapFrom(this, *hover)) ==
            ScreenshotRecognitionWindow::TextHit::Text;
    if (m_canvas != nullptr) {
        m_canvas->clearCursorForLayer(SnowCanvasCursorLayer::Host);
    }
    unsetCursor();
    if (m_recognitionContent != nullptr) {
        if (overText)
            m_recognitionContent->setCursor(Qt::IBeamCursor);
        else
            m_recognitionContent->unsetCursor();
    }
    if (QWindow* handle = windowHandle()) {
        if (overText)
            handle->setCursor(Qt::IBeamCursor);
        else
            handle->unsetCursor();
    }
    m_windowDragCursorSet = false;
}

bool ScreenshotPinnedWindow::nativeTrackSizeConstraintsEnabled() const {
    // Keep native limits even when interactive resizing is disabled. Otherwise
    // Windows clamps enlarged animation frames to the work area, and both the
    // requested geometry and its rollback fail. The limits include both ends
    // of each mutation so a thumbnail can also be smaller than the scale minimum.
    return !m_closing && m_surface.geometry() != nullptr;
}

bool ScreenshotPinnedWindow::recognitionBlocksResizing() const {
    return m_ocrMode || m_selectionResizeBlocked;
}

bool ScreenshotPinnedWindow::interactiveResizingEnabled() const {
    return !recognitionBlocksResizing() && !m_lockedMode && !m_closing && !m_thumbnailMode &&
           !m_geometryAnimating && !m_cropJob.isValid();
}

QPointF ScreenshotPinnedWindow::windowPositionForEvent(QObject* watched,
                                                       const QPointF& position) const {
    const auto* widget = qobject_cast<const QWidget*>(watched);
    if (widget == nullptr || widget == this) {
        return position;
    }
    return QPointF(widget->mapTo(this, QPoint())) + position;
}

QPointF ScreenshotPinnedWindow::nativePositionForWindowPosition(const QPointF& position) const {
    const ScreenshotPinnedGeometryMapping mapping(currentNativeGeometry(), size(),
                                                  devicePixelRatioF());
    return mapping.isValid() ? mapping.nativePosition(position) : position;
}

namespace {
class ColorSwatchCopyButton final : public QAbstractButton {
  public:
    explicit ColorSwatchCopyButton(QWidget* parent) : QAbstractButton(parent) {
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_NoSystemBackground);
        setAutoFillBackground(false);
    }
    void setTarget(const QPolygonF& polygon, const QColor& color) {
        const QRect bounds = polygon.boundingRect().toAlignedRect();
        m_shape = polygon.translated(-bounds.topLeft());
        m_color = color;
        setGeometry(bounds);
        setMask(QRegion(m_shape.toPolygon()));
        update();
    }
    bool contains(const QPoint& point) const {
        return m_shape.containsPoint(point, Qt::OddEvenFill);
    }

  protected:
    bool hitButton(const QPoint& point) const override {
        return contains(point);
    }
    void paintEvent(QPaintEvent*) override {
        if (!hasFocus() && !isDown())
            return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(m_color, 1, Qt::DotLine));
        painter.setBrush(Qt::NoBrush);
        painter.drawPolygon(m_shape);
    }
    void keyPressEvent(QKeyEvent* event) override {
        if (event->modifiers() == Qt::NoModifier &&
            (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)) {
            if (!event->isAutoRepeat())
                setDown(true);
            event->accept();
            return;
        }
        QAbstractButton::keyPressEvent(event);
    }
    void keyReleaseEvent(QKeyEvent* event) override {
        if (event->modifiers() == Qt::NoModifier &&
            (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)) {
            if (!event->isAutoRepeat() && isDown()) {
                setDown(false);
                click();
            }
            event->accept();
            return;
        }
        QAbstractButton::keyReleaseEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            QAbstractButton::mousePressEvent(event);
            event->accept();
            return;
        }
        QAbstractButton::mouseDoubleClickEvent(event);
    }

  private:
    QPolygonF m_shape;
    QColor m_color;
};
} // namespace

void ScreenshotPinnedWindow::refreshColorSwatch() {
    const auto& sourceStyle = m_originalClipboardContent.textStyle;
    const auto values = sourceStyle && sourceStyle->colorSwatch
                            ? parsePinnedColorSwatch(m_originalClipboardContent.text)
                            : std::nullopt;
    if (!values || !m_canvas || !m_screenshotRenderer || m_closing) {
        for (auto*& button : m_colorSwatchButtons) {
            delete button;
            button = nullptr;
        }
        return;
    }
    auto style = capturePinnedColorSwatchStyle();
    style.font.setFamily(sourceStyle->fontFamily);
    auto rendered = renderPinnedColorSwatch(*values, style, m_formattedTextDevicePixelRatio,
                                            sourceStyle->colorSwatchSize);
    if (rendered.image.isNull())
        return;
    m_colorSwatchCopyRects = rendered.copyRects;
    m_formattedTextDocument = std::move(rendered.document);
    m_formattedPlainText = m_formattedTextDocument->toPlainText();
    m_originalImage = std::move(rendered.image);
    m_originalImage.setDevicePixelRatio(1);
    m_imageSource = ScreenshotImageSource::fromImage(m_originalImage, m_canvasSourceRect);
    m_originalClipboardContent.textStyle->backgroundColor = style.background;
    m_originalClipboardContent.textStyle->textColor = style.foreground;
    rebuildTransformedImage(m_backgroundCanvasRect);
    if (m_recognitionTargetReady && m_recognitionSession) {
        const QPointer<ScreenshotPinnedWindow> lifetime(this);
        m_recognitionSession->refreshFormattedTarget(m_originalImage, m_formattedTextDocument);
        if (!lifetime)
            return;
    }
    for (std::size_t row = 0; row < m_colorSwatchButtons.size(); ++row) {
        if (!m_colorSwatchButtons[row]) {
            auto* button = new ColorSwatchCopyButton(this);
            button->setObjectName(QStringLiteral("pinnedColorCopy%1").arg(row));
            connect(button, &QAbstractButton::clicked, this, [this, row]() {
                const auto& currentStyle = m_originalClipboardContent.textStyle;
                if (!currentStyle || !currentStyle->colorSwatch || m_closing)
                    return;
                const auto current = parsePinnedColorSwatch(m_originalClipboardContent.text);
                if (!current)
                    return;
                auto mime = std::make_unique<QMimeData>();
                mime->setText(current->clipboard[row]);
                publishCopyMime(std::move(mime), beginCopyRequest());
            });
            m_colorSwatchButtons[row] = button;
        }
        m_colorSwatchButtons[row]->setToolTip(style.copyLabels[row]);
        m_colorSwatchButtons[row]->setAccessibleName(style.copyLabels[row]);
    }
    updateColorSwatchControls();
    m_canvas->update();
}

void ScreenshotPinnedWindow::updateColorSwatchControls() {
    if (!m_canvas)
        return;
    const bool enabled = m_presented && !m_closing && !m_thumbnailMode && !m_clickThroughActive &&
                         !hideToTopActive() && !m_ocrMode &&
                         (!m_recognitionSession || !m_recognitionSession->active()) &&
                         (!m_editController || !m_editController->editMode());
    QTransform toWindow;
    toWindow.translate(m_canvas->x(), m_canvas->y());
    const QTransform transform =
        QTransform::fromScale(m_formattedTextDevicePixelRatio, m_formattedTextDevicePixelRatio) *
        imagePixelsToCanvasTransform(m_imageTransform, m_transformedImage.size(),
                                     m_backgroundCanvasRect) *
        m_canvas->canvasToViewTransform() * toWindow;
    for (std::size_t row = 0; row < m_colorSwatchButtons.size(); ++row) {
        auto* button = static_cast<ColorSwatchCopyButton*>(m_colorSwatchButtons[row]);
        if (!button)
            continue;
        button->setTarget(transform.map(QPolygonF(m_colorSwatchCopyRects[row])),
                          palette().color(QPalette::Highlight));
        button->setVisible(enabled);
        button->setEnabled(enabled);
        if (m_controlsPanel)
            button->stackUnder(m_controlsPanel);
    }
}

bool ScreenshotPinnedWindow::isControlsPanelPosition(const QPoint& position) const {
    for (auto* button : m_colorSwatchButtons) {
        if (button && button->isVisible() &&
            static_cast<ColorSwatchCopyButton*>(button)->contains(position - button->pos()))
            return true;
    }
    return m_controlsPanel != nullptr && m_controlsPanel->isVisible() &&
           m_controlsPanel->geometry().contains(position);
}

void ScreenshotPinnedWindow::requestAutoFilterSource(std::function<void(QImage)> completion) {
    requestMaterializedImage([this, completion = std::move(completion)](bool success) {
        QImage image = success
                           ? (m_transformedImage.isNull() ? m_originalImage : m_transformedImage)
                           : QImage();
        if (!image.isNull() && m_cropRect) {
            const QRectF full = m_backgroundCanvasRect;
            const QRectF visible = visibleCanvasRect();
            const auto color = image.colorSpace();
            image = SnowCanvasRuntime::renderImageSourcesToImage(
                visible,
                QSize(std::max(1, qRound(visible.width() * image.width() / full.width())),
                      std::max(1, qRound(visible.height() * image.height() / full.height()))),
                {{image, full}});
            image.setColorSpace(color);
        }
        completion(std::move(image));
    });
}

QJsonObject ScreenshotPinnedWindow::automationState() const {
    const QRect bounds = authoritativeContentNativeGeometry();
    QJsonObject result{
        {QStringLiteral("revision"), static_cast<qint64>(m_automationRevision)},
        {QStringLiteral("id"), m_persistenceId},
        {QStringLiteral("group_id"), m_groupId},
        {QStringLiteral("visible"), isVisible()},
        {QStringLiteral("editing"), editModeActive()},
        {QStringLiteral("active_tool"),
         m_canvas ? snow_shot::app::mcp::mcpCanvasTools().key(m_canvas->canvasTool()) : QString()},
        {QStringLiteral("ready"), m_firstContentFramePublished && !m_closing},
        {QStringLiteral("source_size"),
         QJsonArray{m_originalPixelSize.width(), m_originalPixelSize.height()}},
        {QStringLiteral("geometry"),
         QJsonArray{bounds.x(), bounds.y(), bounds.width(), bounds.height()}},
        {QStringLiteral("scale_percent"), m_scalePercent},
        {QStringLiteral("opacity_percent"), m_opacityPercent},
        {QStringLiteral("click_through_opacity_percent"), m_clickThroughOpacityPercent},
        {QStringLiteral("click_through"), m_clickThroughActive},
        {QStringLiteral("locked"), m_lockedMode},
        {QStringLiteral("always_on_top"), m_alwaysOnTop},
        {QStringLiteral("show_border"), m_showBorder},
        {QStringLiteral("show_shadow"), m_showShadow},
        {QStringLiteral("thumbnail"), m_thumbnailMode},
        {QStringLiteral("hide_to_top"), hideToTopActive()},
        {QStringLiteral("quarter_turns"), m_quarterTurns},
        {QStringLiteral("canvas_revision"), static_cast<qint64>(m_runtime.documentRevision())},
        {QStringLiteral("selected_element_ids"), m_runtime.selectedElementIds()},
        {QStringLiteral("can_undo"), m_runtime.canUndo()},
        {QStringLiteral("can_redo"), m_runtime.canRedo()}};
    if (m_recognitionSession) {
        result.insert(QStringLiteral("recognition"), m_recognitionSession->workflowState());
        result.insert(QStringLiteral("recognition_result"), m_recognitionSession->workflowResult());
    }
    if (m_editController)
        result.insert(QStringLiteral("auto_filter"), m_editController->automationAutoFilterState());
    return result;
}

namespace {
bool validPinnedUpdateProperties(const QJsonObject& properties) {
    const QStringList booleans{QStringLiteral("click_through"), QStringLiteral("always_on_top"),
                               QStringLiteral("show_border"),   QStringLiteral("show_shadow"),
                               QStringLiteral("thumbnail"),     QStringLiteral("hide_to_top")};
    for (auto it = properties.begin(); it != properties.end(); ++it) {
        if (booleans.contains(it.key())) {
            if (!it->isBool())
                return false;
        } else if (it.key() == QStringLiteral("opacity_percent") ||
                   it.key() == QStringLiteral("click_through_opacity_percent") ||
                   it.key() == QStringLiteral("scale_percent")) {
            const double value = it->toDouble(-1);
            const bool scale = it.key() == QStringLiteral("scale_percent");
            const int minimum = scale ? kMinimumScalePercent
                                : it.key() == QStringLiteral("opacity_percent")
                                    ? kMinimumOpacityPercent
                                    : 0;
            const int maximum = scale ? kMaximumScalePercent : kMaximumOpacityPercent;
            if (!it->isDouble() || !std::isfinite(value) || std::floor(value) != value ||
                value < minimum || value > maximum)
                return false;
        } else if (it.key() == QStringLiteral("geometry")) {
            const auto values = it->toArray();
            if (values.size() != 4)
                return false;
            for (int i = 0; i < 4; ++i) {
                const double value = values[i].toDouble(1e12);
                if (!values[i].isDouble() || !std::isfinite(value) || std::floor(value) != value ||
                    value < (i < 2 ? -1000000 : 1) || value > (i < 2 ? 1000000 : 32768))
                    return false;
            }
        } else if (it.key() == QStringLiteral("rotation")) {
            if (!QStringList{QStringLiteral("clockwise"), QStringLiteral("counterclockwise"),
                             QStringLiteral("reset")}
                     .contains(it->toString()))
                return false;
        } else if (it.key() == QStringLiteral("flip")) {
            if (!QStringList{QStringLiteral("horizontal"), QStringLiteral("vertical")}.contains(
                    it->toString()))
                return false;
        } else
            return false;
    }
    return true;
}

struct PinnedUpdateOrientation {
    QTransform transform;
    int quarterTurns;
};

std::optional<PinnedUpdateOrientation> pinnedUpdateOrientation(const QJsonObject& properties,
                                                               QTransform transform,
                                                               int quarterTurns,
                                                               const QSize& sourceSize) {
    const auto rotation = properties.value(QStringLiteral("rotation")).toString();
    const auto flip = properties.value(QStringLiteral("flip")).toString();
    if (rotation.isEmpty() && flip.isEmpty())
        return std::nullopt;

    if (rotation == QStringLiteral("reset")) {
        transform.reset();
        quarterTurns = 0;
    } else if (!rotation.isEmpty()) {
        const int delta = rotation == QStringLiteral("clockwise") ? 1 : -1;
        QTransform operation;
        operation.rotate(90.0 * delta);
        transform *= operation;
        quarterTurns = (quarterTurns + delta + 4) % 4;
    }
    if (!flip.isEmpty()) {
        QTransform operation;
        if (flip == QStringLiteral("horizontal"))
            operation.scale(-1.0, 1.0);
        else
            operation.scale(1.0, -1.0);
        transform *= operation;
    }
    return PinnedUpdateOrientation{normalizedImageTransform(transform, sourceSize), quarterTurns};
}
} // namespace

const char* ScreenshotPinnedWindow::validateAutomationUpdate(const QJsonObject& properties) {
    if (m_closing || !m_firstContentFramePublished)
        return "not_ready";
    if (isLiveWindow() && (properties.contains(QStringLiteral("thumbnail")) ||
                           properties.contains(QStringLiteral("hide_to_top"))))
        return "unsupported_action";
    if (!validPinnedUpdateProperties(properties))
        return "invalid_parameters";
    const auto rotation = properties.value(QStringLiteral("rotation")).toString();
    if (m_pendingLiveTransform && ((!rotation.isEmpty() && rotation != QStringLiteral("reset")) ||
                                   properties.contains(QStringLiteral("flip"))))
        return "busy";
    if (m_lockedMode) {
        if (properties.contains(QStringLiteral("geometry")) ||
            properties.contains(QStringLiteral("scale_percent"))) {
            showLockedReadout();
            return "locked";
        }
        const int quarterTurns =
            rotation == QStringLiteral("reset")              ? 0
            : rotation == QStringLiteral("clockwise")        ? (m_quarterTurns + 1) % 4
            : rotation == QStringLiteral("counterclockwise") ? (m_quarterTurns + 3) % 4
                                                             : m_quarterTurns;
        if ((quarterTurns % 2) != (m_quarterTurns % 2) &&
            rejectLockedGeometryChange(imageTransformGeometry(quarterTurns)))
            return "locked";
    }
    const bool enteringClickThrough =
        !m_clickThroughActive && properties.value(QStringLiteral("click_through")).toBool();
    if (properties.contains(QStringLiteral("scale_percent")) && !canScaleContent() &&
        !enteringClickThrough)
        return "action_unavailable";
    return nullptr;
}

void ScreenshotPinnedWindow::prepareAutomationUpdate(
    const QJsonObject& properties, std::function<void(QImage, QString)> completion) {
    if (const char* failure = validateAutomationUpdate(properties)) {
        completion({}, QString::fromLatin1(failure));
        return;
    }
    const auto orientation = isLiveWindow()
                                 ? pinnedUpdateOrientation(properties, m_imageTransform,
                                                           m_quarterTurns, m_originalPixelSize)
                                 : std::nullopt;
    if (!orientation || !m_liveSource->requiresFrameForTransform(orientation->transform)) {
        completion({}, {});
        return;
    }

    const QPointer<ScreenshotPinnedWindow> window(this);
    m_liveSource->requestFrame(
        [window, generation = m_liveFrameGeneration, completion = std::move(completion)](
            const QImage& frame, const snow_shot::CaptureFailure& failure) {
            if (!window || window->m_closing || !window->isLiveWindow())
                completion({}, QStringLiteral("window_closed"));
            else if (window->m_liveFrameGeneration != generation || window->m_pendingLiveTransform)
                completion({}, QStringLiteral("stale_revision"));
            else if (frame.isNull() || failure.failed())
                completion({}, QStringLiteral("capture_failed"));
            else
                completion(frame, {});
        });
}

bool ScreenshotPinnedWindow::automationUpdate(const QJsonObject& properties, QString* error,
                                              const QImage& liveFrame) {
    auto fail = [error](const char* code) {
        if (error)
            *error = QString::fromLatin1(code);
        return false;
    };
    if (const char* failure = validateAutomationUpdate(properties))
        return fail(failure);

    // A failed native operation must leave the previously accepted presentation usable.
    // During a thumbnail animation the stable rectangle is the transition's origin.
    const bool thumbnail = m_geometryAnimating ? !m_thumbnailMode : m_thumbnailMode;
    const QRect geometry =
        m_geometryAnimating ? m_thumbnailTransitionOrigin : authoritativeNativeGeometry();
    const QRect expanded = m_preThumbnailNativeGeometry;
    const auto expandedPlacement = m_preThumbnailPlacement;
    const bool clickThrough = m_clickThroughActive;
    const bool locked = m_lockedMode;
    const auto hideState = m_hideToTop->state();
    const auto handle = m_hideToTop->handleGeometry();
    const double scale = m_scalePercent;
    const bool preserveScale = m_preserveScaleForSettledGeometry;
    const QTransform transform = contentReplacementTransform();
    const int quarterTurns =
        m_requestedAnimationTransform ? m_requestedAnimationQuarterTurns : m_quarterTurns;
    const auto selection = m_selectionController && m_selectionController->isSelected(this)
                               ? m_selectionController->selectedWindows()
                               : QList<QPointer<ScreenshotPinnedWindow>>{};
    bool exitEditing = false;
    if (const char* failure = applyAutomationGeometry(properties, exitEditing, liveFrame)) {
        if (m_closing)
            return fail(failure);
        using HideState = ScreenshotPinnedHideToTopController::State;
        if (hideState == HideState::Normal && hideToTopActive())
            m_hideToTop->exit(true);
        if (!clickThrough && m_clickThroughActive && !setClickThroughMode(false))
            return fail("geometry_failed");
        if (contentReplacementTransform() != transform &&
            !applyImageTransform(transform, quarterTurns))
            return fail("geometry_failed");
        if (!m_geometryAnimating) {
            m_thumbnailMode = thumbnail;
            m_preThumbnailNativeGeometry = expanded;
            m_preThumbnailPlacement = expandedPlacement;
            m_preserveScaleForSettledGeometry = preserveScale;
            if (m_scalePercent != scale)
                setEffectiveScale(scale, true);
            updateThumbnailPresentation();
            if (authoritativeNativeGeometry() != geometry &&
                !applyWindowGeometry(geometry, GeometryMutation::Thumbnail)) {
                hideForClosing();
                QTimer::singleShot(0, this, &QWidget::close);
                return fail("geometry_failed");
            }
            updateCanvasViewport();
            if (m_editController)
                m_editController->updatePlacement();
        }
        if (clickThrough && !m_clickThroughActive && !setClickThroughMode(true, &exitEditing))
            return fail("geometry_failed");
        if (hideState != HideState::Normal && !hideToTopActive()) {
            if (hideState == HideState::Entering) {
                if (!setHideToTop(true, &exitEditing))
                    return fail("geometry_failed");
            } else {
                if (!m_hideToTop->prepareRestore(
                        screenshot_pinned_hide_to_top::screenGeometry(screen()), handle))
                    return fail("geometry_failed");
                m_hideToTop->finishRestore();
                if (hideState == HideState::Revealed)
                    m_hideToTop->updatePointer(m_hideToTop->handleGeometry().center());
                if (m_hideToTop->state() != hideState)
                    return fail("geometry_failed");
            }
        }
        if (m_lockedMode != locked)
            setLockedMode(locked);
        if (!selection.isEmpty() && !m_selectionController->isSelected(this))
            m_selectionController->selectAll(selection);
        refreshContextMenu();
        return fail(failure);
    }
    if (exitEditing)
        exitEditingForDisplayMode(nullptr);
    if (properties.contains(QStringLiteral("opacity_percent")))
        setOpacityPercent(properties.value(QStringLiteral("opacity_percent")).toInt());
    if (properties.contains(QStringLiteral("click_through_opacity_percent")))
        setClickThroughOpacityPercent(
            properties.value(QStringLiteral("click_through_opacity_percent")).toInt());
    if (properties.contains(QStringLiteral("always_on_top")))
        setAlwaysOnTop(properties.value(QStringLiteral("always_on_top")).toBool());
    if (properties.contains(QStringLiteral("show_border")))
        setShowBorder(properties.value(QStringLiteral("show_border")).toBool());
    if (properties.contains(QStringLiteral("show_shadow")))
        setShowShadow(properties.value(QStringLiteral("show_shadow")).toBool());
    schedulePersistence();
    return true;
}

const char* ScreenshotPinnedWindow::applyAutomationGeometry(const QJsonObject& properties,
                                                            bool& exitEditing,
                                                            const QImage& liveFrame) {
    if (properties.contains(QStringLiteral("geometry"))) {
        if (m_geometryAnimating &&
            !setThumbnailMode(m_thumbnailMode, Transition::Immediate, &exitEditing))
            return "geometry_failed";
        const auto b = properties.value(QStringLiteral("geometry")).toArray();
        if (!applyWindowGeometry(snow_shot::presentation::pinnedOuterRect(
                                     QRect(b[0].toInt(), b[1].toInt(), b[2].toInt(), b[3].toInt())),
                                 GeometryMutation::Move))
            return "geometry_failed";
    }
    if (properties.contains(QStringLiteral("click_through")) &&
        !setClickThroughMode(properties.value(QStringLiteral("click_through")).toBool(),
                             &exitEditing))
        return "geometry_failed";
    if (properties.contains(QStringLiteral("scale_percent")) &&
        !applyScale(properties.value(QStringLiteral("scale_percent")).toInt(), std::nullopt,
                    exitEditing))
        return "geometry_failed";
    if (properties.contains(QStringLiteral("thumbnail")) &&
        !setThumbnailMode(properties.value(QStringLiteral("thumbnail")).toBool(),
                          Transition::Immediate, &exitEditing))
        return "geometry_failed";
    if (properties.contains(QStringLiteral("hide_to_top")) &&
        !setHideToTop(properties.value(QStringLiteral("hide_to_top")).toBool(), &exitEditing))
        return "action_unavailable";
    if (isLiveWindow()) {
        const auto orientation = pinnedUpdateOrientation(properties, m_imageTransform,
                                                         m_quarterTurns, m_originalPixelSize);
        if (!orientation)
            return nullptr;
        if (orientation->transform == m_imageTransform &&
            orientation->quarterTurns == m_quarterTurns && !m_pendingLiveTransform)
            return nullptr;
        return applyImageTransform(orientation->transform, orientation->quarterTurns, &liveFrame)
                   ? nullptr
                   : "geometry_failed";
    }
    const auto rotation = properties.value(QStringLiteral("rotation")).toString();
    if (!rotation.isEmpty() && !executeImageCommand(rotation == QStringLiteral("reset")
                                                        ? QStringLiteral("reset_transform")
                                                        : QStringLiteral("rotate_") + rotation))
        return "geometry_failed";
    const auto flip = properties.value(QStringLiteral("flip")).toString();
    if (!flip.isEmpty() && !executeImageCommand(QStringLiteral("flip_") + flip))
        return "geometry_failed";
    return nullptr;
}

bool ScreenshotPinnedWindow::automationAction(const QString& action) {
    if (!liveCommandAllowed(action))
        return false;
    if (m_closing)
        return false;
    if (action == QStringLiteral("show"))
        showFromManagement();
    else if (action == QStringLiteral("hide"))
        return requestHide();
    else if (action == QStringLiteral("close"))
        requestCloseCommand(CloseCommand::Close, false);
    else if (action == QStringLiteral("destroy"))
        requestDestroy();
    else if (action == QStringLiteral("show_all"))
        return executeMenuCommand(MenuCommand::ShowAllWindows);
    else if (action == QStringLiteral("hide_others"))
        return executeMenuCommand(MenuCommand::HideOtherWindows);
    else if (action == QStringLiteral("close_others"))
        requestCloseCommand(CloseCommand::CloseOthers, false);
    else if (action == QStringLiteral("close_all"))
        return executeMenuCommand(MenuCommand::CloseAllWindows);
    else
        return false;
    return true;
}

QJsonObject ScreenshotPinnedWindow::automationEdit(const QString& action,
                                                   const QJsonObject& payload, QString* error) {
    if (isLiveWindow()) {
        if (error)
            *error = QStringLiteral("unsupported_action");
        return {};
    }
    auto fail = [error](const char* code) {
        if (error)
            *error = QString::fromLatin1(code);
        return QJsonObject{};
    };
    if (m_closing || !m_firstContentFramePublished || !m_canvas)
        return fail("not_ready");
    if (animatedImage())
        return fail("action_unavailable");
    if (action == QStringLiteral("tool") || action == QStringLiteral("tool_style")) {
        const auto& tools = snow_shot::app::mcp::mcpCanvasTools();
        const auto tool =
            tools.constFind(payload
                                .value(action == QStringLiteral("tool") ? QStringLiteral("tool")
                                                                        : QStringLiteral("target"))
                                .toString());
        if (tool == tools.cend())
            return fail("invalid_parameters");
        if (action == QStringLiteral("tool")) {
            if (setEditMode(true, Transition::Immediate) != EditResult::Applied ||
                !m_editController->automationSetTool(*tool))
                return fail("action_unavailable");
        } else {
            const auto recovery = m_runtime.serializeDocumentSession();
            bool ok;
            {
                SnowCanvasRuntimeEditor editor(m_runtime, *tool);
                ok = editor.isValid() &&
                     snow_shot::app::mcp::mcpStylePatch(editor, editor, payload) &&
                     editor.succeeded();
            }
            if (!ok) {
                static_cast<void>(m_runtime.restoreDocumentSession(recovery));
                return fail("invalid_parameters");
            }
        }
    } else if (action == QStringLiteral("editing")) {
        if (!payload.value(QStringLiteral("enabled")).isBool())
            return fail("invalid_parameters");
        const bool enabled = payload.value(QStringLiteral("enabled")).toBool();
        if (setEditMode(enabled, Transition::Immediate) != EditResult::Applied)
            return fail("action_unavailable");
    } else if (action == QStringLiteral("auto_filter")) {
        QStringList categories;
        for (const auto& category : payload.value(QStringLiteral("categories")).toArray())
            categories.append(category.toString());
        ensureEditController();
        if (!m_editController || !m_editController->automationAutoFilter(categories))
            return fail("action_unavailable");
    } else if (action == QStringLiteral("template_export")) {
        const auto serialized = m_runtime.serializeSelectedDrawTemplate();
        if (serialized.isEmpty())
            return fail("action_unavailable");
        return {{QStringLiteral("payload"), QString::fromUtf8(serialized)}};
    } else if (action == QStringLiteral("recognize")) {
        const QStringList kinds{QStringLiteral("text"),    QStringLiteral("table"),
                                QStringLiteral("qr"),      QStringLiteral("markdown"),
                                QStringLiteral("html"),    QStringLiteral("latex"),
                                QStringLiteral("document")};
        const qsizetype mode = kinds.indexOf(payload.value(QStringLiteral("kind")).toString());
        if (mode < 0)
            return fail("invalid_parameters");
        if (mode == static_cast<int>(ScreenshotRecognitionSessionController::Mode::Text))
            updateTextType(snow_shot::storage::PinnedTextType::RecognitionResults);
        m_translateAfterRecognition = false;
        if (!activateRecognitionMode(static_cast<int>(mode), std::nullopt))
            return fail("action_unavailable");
        m_automationRecognition = true;
    } else if (action == QStringLiteral("translate")) {
        if (!activateTextTranslation(Transition::Immediate))
            return fail("action_unavailable");
        m_automationRecognition = true;
    } else if (action == QStringLiteral("recognition_edit")) {
        if (!m_recognitionSession || !m_recognitionSession->editWorkflow(payload))
            return fail("action_unavailable");
    } else if (action == QStringLiteral("annotations")) {
        const auto annotated = snow_shot::app::mcp::mcpDistanceAnnotationsWithPixelScale(
            payload, snow_shot::app::mcp::mcpDistancePixelScale(
                         {{m_transformedImage, m_backgroundCanvasRect}}, m_backgroundCanvasRect));
        const auto result =
            QJsonDocument::fromJson(m_runtime.applyAnnotationTransaction(
                                        QJsonDocument(annotated).toJson(QJsonDocument::Compact)))
                .object();
        if (result.isEmpty())
            return fail("invalid_parameters");
        m_canvas->update();
        schedulePersistence();
        return result;
    } else {
        bool ok = false;
        if (action == QStringLiteral("undo"))
            ok = m_runtime.undo();
        else if (action == QStringLiteral("redo"))
            ok = m_runtime.redo();
        else if (action == QStringLiteral("reset"))
            ok = m_canvas->deleteAllElements();
        else if (action == QStringLiteral("duplicate")) {
            const auto offset = payload.value(QStringLiteral("offset")).toArray();
            if (!offset.isEmpty() &&
                (offset.size() != 2 || !offset[0].isDouble() || !offset[1].isDouble()))
                return fail("invalid_parameters");
            ok = m_canvas->duplicateSelected(
                offset.isEmpty() ? QPointF(12, 12)
                                 : QPointF(offset[0].toDouble(), offset[1].toDouble()));
        } else if (action == QStringLiteral("delete"))
            ok = m_canvas->deleteSelected();
        else if (action == QStringLiteral("serial_text"))
            ok = m_canvas->createSerialNumberText();
        else if (action == QStringLiteral("serial_adjust"))
            ok = m_canvas->adjustSelectedSerialNumbers(
                payload.value(QStringLiteral("delta")).toInteger());
        else if (action == QStringLiteral("opacity")) {
            const auto opacity = payload.value(QStringLiteral("opacity"));
            if (!opacity.isDouble() || opacity.toDouble() < 0 || opacity.toDouble() > 1)
                return fail("invalid_parameters");
            ok = m_canvas->setSelectedOpacity(opacity.toDouble());
        } else if (action == QStringLiteral("order")) {
            const QStringList orders{
                QStringLiteral("send_to_back"), QStringLiteral("send_backward"),
                QStringLiteral("bring_forward"), QStringLiteral("bring_to_front")};
            const qsizetype index =
                orders.indexOf(payload.value(QStringLiteral("order")).toString());
            if (index < 0)
                return fail("invalid_parameters");
            ok = m_canvas->reorderSelected(static_cast<SnowCanvasSelectionOrder>(index));
        } else if (action == QStringLiteral("align")) {
            const QStringList alignments{QStringLiteral("left"),
                                         QStringLiteral("center_horizontally"),
                                         QStringLiteral("right"),
                                         QStringLiteral("top"),
                                         QStringLiteral("center_vertically"),
                                         QStringLiteral("bottom"),
                                         QStringLiteral("distribute_horizontally"),
                                         QStringLiteral("distribute_vertically")};
            const qsizetype index =
                alignments.indexOf(payload.value(QStringLiteral("alignment")).toString());
            if (index < 0)
                return fail("invalid_parameters");
            ok = m_canvas->alignSelected(static_cast<SnowCanvasSelectionAlignment>(index));
        } else if (action == QStringLiteral("template_insert")) {
            const auto center = payload.value(QStringLiteral("center")).toArray();
            const auto serialized = payload.value(QStringLiteral("payload")).toString().toUtf8();
            if (center.size() != 2 || !center[0].isDouble() || !center[1].isDouble() ||
                serialized.size() > 1024 * 1024)
                return fail("invalid_parameters");
            ok = m_canvas->insertDrawTemplate(serialized,
                                              QPointF(center[0].toDouble(), center[1].toDouble()));
        } else
            return fail("invalid_parameters");
        if (!ok)
            return fail("action_unavailable");
        m_canvas->update();
    }
    schedulePersistence();
    return automationState();
}

bool ScreenshotPinnedWindow::automationReplaceContent(ScreenshotClipboardContent content) {
    return replaceContent(std::move(content));
}

std::shared_ptr<ScreenshotExportArtifact>
ScreenshotPinnedWindow::automationArtifact(bool original, bool viewport) {
    if (isLiveWindow())
        return original ? nullptr : liveViewportArtifact();
    if (original)
        return m_originalImage.isNull() ? nullptr
                                        : std::make_shared<ScreenshotExportArtifact>(
                                              ScreenshotExportSource::fromImage(m_originalImage));
    return viewport ? viewportArtifact() : fileSaveArtifact();
}

std::unique_ptr<QMimeData>
ScreenshotPinnedWindow::automationClipboardMimeData(bool original) const {
    auto mime = std::make_unique<QMimeData>();
    if (original) {
        if (m_originalClipboardContent.isEmpty())
            return {};
        if (!m_originalClipboardContent.html.isEmpty())
            mime->setHtml(m_originalClipboardContent.html);
        if (!m_originalClipboardContent.text.isEmpty())
            mime->setText(m_originalClipboardContent.text);
        if (!m_originalClipboardContent.localFilePath.isEmpty())
            mime->setUrls({QUrl::fromLocalFile(m_originalClipboardContent.localFilePath)});
    } else if (m_hiddenTextSelection && m_recognitionContent) {
        return m_recognitionContent->textSelectionClipboardMimeData();
    } else if (m_ocrMode && m_recognitionSession && m_recognitionSession->active()) {
        return m_recognitionSession->recognitionClipboardMimeData(m_displayOcrPresentation.get());
    } else
        return {};
    return mime;
}

bool ScreenshotPinnedWindow::prepareAutomationClipboard(
    bool original, ScreenshotClipboardService::PublicationId publication, QObject* receiver,
    std::function<void(std::unique_ptr<QMimeData>)> ready) {
    if (!original && !m_hiddenTextSelection && m_ocrMode && m_recognitionSession &&
        m_recognitionSession->active()) {
        connect(
            m_recognitionSession.get(),
            &ScreenshotRecognitionSessionController::clipboardCopyRetired, receiver,
            [ready, publication](quint64 retired) {
                if (retired == publication)
                    ready({});
            },
            Qt::QueuedConnection);
        if (!m_recognitionSession->prepareClipboardCopy(
                ScreenshotRecognitionCopy::Result, m_displayOcrPresentation.get(), publication,
                [ready](auto mime, const QString&) { ready(std::move(mime)); }))
            ready({});
        return true;
    }
    if (auto mime = automationClipboardMimeData(original)) {
        ready(std::move(mime));
        return true;
    }
    return false;
}

std::optional<ScreenshotRecognitionFileSnapshot>
ScreenshotPinnedWindow::automationFileSnapshot() const {
    return m_recognitionSession ? m_recognitionSession->fileExportSnapshot() : std::nullopt;
}

ScreenshotRecognitionResults ScreenshotPinnedWindow::recognitionSnapshot() const {
    auto results = m_recognitionTargetReady && m_recognitionSession
                       ? m_recognitionSession->recognitionResultsSnapshot()
                       : m_recognitionResults;
    if (results.text && results.text->presentation)
        results.text->presentation =
            std::make_shared<ScreenshotOcrPresentation>(*results.text->presentation);
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    if (results.translatedText)
        results.translatedText =
            std::make_shared<ScreenshotOcrPresentation>(*results.translatedText);
#endif
    return results;
}

ScreenshotRecognitionResults
ScreenshotPinnedWindow::decodeRecognitionSnapshot(const QByteArray& data) {
    return decodeScreenshotPinnedRecognition(data, QApplication::font());
}

ScreenshotRecognitionResults ScreenshotPinnedWindow::transformedRecognitionSnapshot(
    ScreenshotRecognitionResults results, const QRectF& sourceRect, const QSize& sourcePixels,
    const QTransform& imageTransform, const QSize& transformedPixels, const QRectF& contentRect) {
    return transformScreenshotPinnedRecognition(std::move(results), sourceRect, sourcePixels,
                                                imageTransform, transformedPixels, contentRect);
}

ScreenshotClipboardOriginalContent ScreenshotPinnedWindow::automationOriginalContent() const {
    return m_originalClipboardContent;
}

void ScreenshotPinnedWindow::cancelAutomationRecognition() {
    if (m_editController)
        m_editController->cancelAutomationAutoFilter();
    if (m_automationRecognition && m_recognitionSession)
        m_recognitionSession->cancelWorkflow();
    m_automationRecognition = false;
}

bool ScreenshotPinnedWindow::automationWorkflowBusy() const {
    return (m_recognitionSession &&
            (m_recognitionSession->busy() ||
             m_recognitionSession->workflowState().value(QStringLiteral("busy")).toBool())) ||
           (m_editController &&
            m_editController->automationAutoFilterState().value(QStringLiteral("busy")).toBool());
}
