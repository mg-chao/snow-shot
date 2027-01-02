// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/presentation/imageeditingwindow.h"
#include "snow_shot/shortcuts/screenshotshortcut.h"
#include "snow_shot/presentation/components/windowconfirmation.h"
#include "snow_shot/presentation/components/toolwindow.h"
#include "snow_shot/presentation/canvasdrawingpreferences.h"
#include "imageeditingexportcontroller.h"
#include "imageeditcontroller.h"
#include "imageeditinganglecontrol.h"
#include "../tools/screenshottoolpalettebuttons.h"
#include "snow_shot/storage/imageeditingsettings.h"
#include "../services/imageimportsourcereader_p.h"
#include "../services/screenshotclipboardappearance_p.h"
#include "../services/screenshotclipboardcontentsnapshot.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/presentation/imageeditingcanvas.h"
#include "snow_shot/presentation/components/canvasactiontoolbar.h"
#include "snow_shot/presentation/components/imagedropsurface.h"
#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/screenshotdrawingtoolbaroptions.h"
#include "snow_shot/presentation/screenshotcanvascolorsampler.h"
#include "snow_shot/presentation/screenshotcanvascolorsamplerwindow.h"
#include "widgets/color_picker.h"
#include "widgets/select.h"
#include <QKeyEvent>
#include <QKeySequence>
#include <QtMath>
#include <QMouseEvent>
#include "snow_shot/presentation/screenshotcanvasoperations.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshotcanvastools.h"
#include "snow_shot/presentation/screenshotstylebinding.h"
#include "snow_shot/presentation/screenshotfloatingtoolpalettewindow.h"
#ifdef Q_OS_MACOS
#include "../../platform/macos/windowcursorcoordinator.h"
#endif
#include "snow_shot/presentation/pinnedgeometry.h"
#include "snow_shot/presentation/screenshottoolpalettehost.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "../ocr/screenshotrecognitiontoolbaractions.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "snow_shot/presentation/screenshotmessageservice.h"
#include "snow_shot/presentation/screenshotautofiltercontroller.h"
#include "snow_shot/presentation/canvasshortcuts.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/configurationstore.h"
#include "widgets/modal.h"
#include "widgets/message.h"
#include "antd_icons.h"
#include "widgets/button.h"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QMap>
#include <QMimeData>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QPainter>
#include <QScreen>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QThread>
#include <QStackedLayout>
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QDataStream>
#include <QCryptographicHash>
#include <algorithm>
#include <chrono>
#include <optional>
#include <utility>
#include <variant>

namespace snow_shot::presentation {
using adqt::widgets::AdButton;
using adqt::widgets::AdMessage;
using adqt::widgets::AdMessageHandle;
using adqt::widgets::AdMessageService;
using adqt::widgets::AdModal;
using components::CanvasActionToolbar;
using Session = ScreenshotRecognitionSessionController;
using Tool = ScreenshotToolPalette::Tool;
using ExportOperation = ImageEditingExportController::Operation;
namespace {
ImageEditingError selectedFileError(platform::SelectedFileError error) {
    switch (error) {
    case platform::SelectedFileError::PermissionDenied:
        return ImageEditingError::FinderAccessDenied;
    case platform::SelectedFileError::Timeout:
        return ImageEditingError::FileManagerTimeout;
    case platform::SelectedFileError::Unavailable:
        return ImageEditingError::FileManagerUnavailable;
    case platform::SelectedFileError::QueryFailed:
    case platform::SelectedFileError::None:
        return ImageEditingError::FileSelectionFailed;
    }
    Q_UNREACHABLE();
}

QList<ScreenshotClipboardLocalImage>
imageFiles(const QStringList& paths,
           const ScreenshotClipboardContentReader::CancellationCheck& cancelled) {
    QStringList images;
    const auto extensions = ScreenshotClipboardContentReader::supportedImageFileExtensions();
    for (const auto& path : paths) {
        if (extensions.contains(QFileInfo(path).suffix().toLower()))
            images.append(path);
    }
    return ScreenshotClipboardContentReader::snapshotLocalFiles(
        images, cancelled, ScreenshotClipboardContentReader::FilePurpose::ImageImport);
}

QString imageFileFilter() {
    QStringList patterns;
    for (const auto& suffix : ScreenshotClipboardContentReader::supportedImageFileExtensions())
        patterns.append(QStringLiteral("*.") + suffix);
    return ImageEditingWindow::tr("Images") + QStringLiteral(" (%1)").arg(patterns.join(u' '));
}

// Disabling either root also dims all its buttons. Intercept input only for this editor's
// widget trees, including dynamically created palette controls, while pixels are changing.
class ImageEditInputGuard final : public QObject {
  public:
    ImageEditInputGuard(ImageEditingCanvas* canvas, CanvasActionToolbar* toolbar,
                        ScreenshotFloatingToolPaletteWindow* floating,
                        ScreenshotToolPalette* palette)
        : m_canvas(canvas), m_toolbar(toolbar), m_floating(floating), m_paletteSignals(palette) {
        qApp->installEventFilter(this);
    }
    ~ImageEditInputGuard() override {
        qApp->removeEventFilter(this);
    }

  private:
    bool eventFilter(QObject* target, QEvent* event) override {
        if (!event->isInputEvent() && event->type() != QEvent::Shortcut &&
            event->type() != QEvent::InputMethod)
            return false;
        for (auto* object = target; object; object = object->parent()) {
            if (object == m_toolbar)
                return false;
            if (object == m_canvas || object == m_floating) {
                event->accept();
                return true;
            }
        }
        return false;
    }

    ImageEditingCanvas* m_canvas;
    CanvasActionToolbar* m_toolbar;
    ScreenshotFloatingToolPaletteWindow* m_floating;
    // Direct palette requests (including selection operations) can bypass widget input.
    QSignalBlocker m_paletteSignals;
};

class PreviewSurface final : public QWidget {
  public:
    explicit PreviewSurface(ImageEditingDocument& document, QWidget* parent = nullptr)
        : QWidget(parent), m_document(document) {
        connect(&styles::ThemeManager::instance(), &styles::ThemeManager::themeChanged, this,
                [this] { update(); });
        connect(&document, &ImageEditingDocument::baseImageChanged, this, [this] { update(); });
    }
    void paintEvent(QPaintEvent*) override {
        if (m_document.image().isNull())
            return;
        QPainter painter(this);
        const auto theme = styles::ThemeManager::instance().themeColorScheme().map;
        constexpr int tile = 10;
        if (m_background != theme.colorBgContainer || m_foreground != theme.colorFillSecondary ||
            m_checkerboard.style() == Qt::NoBrush) {
            m_background = theme.colorBgContainer;
            m_foreground = theme.colorFillSecondary;
            QPixmap pattern(tile * 2, tile * 2);
            pattern.fill(m_background);
            QPainter patternPainter(&pattern);
            patternPainter.fillRect(QRect(tile, 0, tile, tile), m_foreground);
            patternPainter.fillRect(QRect(0, tile, tile, tile), m_foreground);
            patternPainter.end();
            m_checkerboard = QBrush(pattern);
        }
        painter.fillRect(rect(), m_checkerboard);
    }

  private:
    const ImageEditingDocument& m_document;
    QBrush m_checkerboard;
    QColor m_background;
    QColor m_foreground;
};
ScreenshotToolPalette::Options editorOptions() {
    auto options = screenshotDrawingToolbarOptions(
        storage::ScreenshotToolbarLayoutKind::ImageEditingActionTools);
    options.moveToolPresentation = ScreenshotToolPalette::MoveToolPresentation::Pan;
    options.showAirDropButton = true;
    options.showOpenInAnotherAppAction = true;
    options.actions = ScreenshotToolPalette::CopyAction | ScreenshotToolPalette::PinAction;
    options.copyButtonWithNeutralIcon = false;
    options.separatorBeforeConfirm = false;
    options.showDrawingModeShortcutOnConfirm = false;
    return options;
}
struct EditingImageImport {
    ImageEditingDocument::Load load;
    ImageEditingError error;
    std::shared_ptr<ImageStitchingImportReservation> reservation;
    QStringList additionalFiles;
    std::optional<ScreenshotClipboardAppearance> additionalAppearance;

    bool allocate(qint64 bytes) {
        if (!error.isEmpty())
            return false;
        if (reservation && reservation->resize(bytes))
            return true;
        error = ImageEditingError::ImageTooLarge;
        return false;
    }

    // The decoder has already admitted the outline with its input. Give it an
    // independent lease before the next resize, including when another file
    // in this drop owns the outline or the editor later replaces its raster.
    bool retainOutline(std::optional<ScreenshotClipboardAppearance>& appearance) {
        if (!appearance || !appearance->borderAppearance)
            return true;
        auto& region = appearance->borderAppearance->region;
        if (!region || region->hasStorageLease())
            return true;
        auto operands = reservation->splitOff(region->operandBytesEstimate());
        const auto contourBytes = region->contourBytesEstimate();
        auto contours = contourBytes ? reservation->splitOff(contourBytes) : nullptr;
        if (!operands || (contourBytes && !contours)) {
            error = ImageEditingError::ImageTooLarge;
            return false;
        }
        region->retainStorage(std::move(operands), std::move(contours));
        return true;
    }

    void finishDecode(QImage image, QString name,
                      const ScreenshotClipboardContentReader::CancellationCheck& cancelled,
                      std::optional<ScreenshotClipboardAppearance> appearance = {}) {
        if (!error.isEmpty() || cancelled())
            return;
        if (image.isNull()) {
            error = ImageEditingError::LoadFailed;
            return;
        }
        ImageEditingSource source;
        source.originalFileName = std::move(name);
        if (appearance && appearance->rasterSize == image.size()) {
            if (!retainOutline(appearance))
                return;
            source.borderAppearance = std::move(appearance->borderAppearance);
        }
        appearance.reset();
        // Normalize on the decode worker before attaching the lease. A metadata change
        // or mono conversion after retention would detach the pixels from their budget.
        const auto bytes = imageStitchingImageImportBytes(image.size());
        if (!bytes || !allocate(std::max(bytes, image.sizeInBytes()))) {
            error = ImageEditingError::ImageTooLarge;
            return;
        }
        if (image.depth() < 8)
            image = image.convertToFormat(QImage::Format_ARGB32);
        if (image.devicePixelRatio() != 1)
            image.setDevicePixelRatio(1);
        if (!image.isNull() && allocate(image.sizeInBytes()))
            source.image = snowCanvasRetainImage(image, std::move(reservation));
        if (source.image.isNull()) {
            error = ImageEditingError::ImageTooLarge;
            return;
        }
        source.pixelSize = source.image.size();
        source.canvasRect = QRectF(QPointF(), QSizeF(source.pixelSize));
        source.flattened = true;
        load = ImageEditingDocument::prepareLoad(std::move(source), cancelled);
        error = load.source().error;
    }

    void readFile(const QString& path,
                  const ScreenshotClipboardContentReader::CancellationCheck& cancelled) {
        if (!reservation) {
            error = ImageEditingError::ImageTooLarge;
            return;
        }
        finishDecode(readImageImportFile(path, std::nullopt, cancelled,
                                         [this](qint64 bytes) { return allocate(bytes); }),
                     QFileInfo(path).fileName(), cancelled);
    }
};

ScreenshotExportCoordinator::Work readEditingFile(QString path,
                                                  const std::shared_ptr<EditingImageImport>& file) {
    return [path = std::move(path), file](const auto& cancellation) {
        file->reservation = reserveImageStitchingImport(0);
        file->readFile(path, [&cancellation] { return cancellation.isCancellationRequested(); });
        return ScreenshotExportTaskResult{};
    };
}
} // namespace

struct ImageEditingWindow::Impl {
    ImageEditingWindow& q;
    ImageEditingServices services;
    ImageEditingDocument document;
    ImageEditController imageEdits{document};
    AdModal* modal;
    PreviewSurface* surface;
    ImageEditingCanvas* canvas;
    CanvasActionToolbar* canvasToolbar;
    QStackedLayout* stack;
    components::ImageDropSurface* emptyState;
    components::ImageDropSurface* dropHint;
    AdButton* addImages;
    QPointer<QFileDialog> fileDialog;
    bool choosingFiles = false;
    ScreenshotFloatingToolPaletteWindow* floating;
    QPointer<QWidget> editorWindow;
    QTimer cacheReleaseTimer{&q};
    ScreenshotToolPaletteHost* host;
    ScreenshotToolPalette* palette;
    using Transform = ImageEditingDocument::Transform;
    struct TransformAction {
        AdButton* button;
        Transform operation;
    };
    QList<TransformAction> transformActions;
    std::optional<ImageEditingAngleControl> rotation;
    AdButton* rasterize;
    std::optional<ImageEditInputGuard> inputGuard;
    std::optional<quint64> resumeDetectionForLoad;
    AdButton *fit, *actual;
    QPointer<AdMessageHandle> statusMessage;
    WindowShortcutManager shortcuts;
    QMap<QString, WindowShortcutManager::BindingHandle> commandBindings;
    ScreenshotAutoFilterController* autoFilter;
    ScreenshotRecognitionWindow* recognitionView = nullptr;
    bool recognitionVisible = false;
    QPointer<Session> session;
    std::shared_ptr<ScreenshotExportArtifact> pendingRecognition;
    QImage recognitionRaster;
    struct RecognitionState {
        QPointer<Session> controller;
        QHash<QString, QByteArray> saved;
    };
    QHash<QString, RecognitionState> sessions;
    QPointer<AdModal> confirmation;
    ScreenshotExportJobHandle loadJob;
    std::shared_ptr<ScreenshotExportArtifact> loadArtifact;
    std::function<void(bool)> documentCompletion;
    ImageEditingExportController exporter;
    WheelStepAccumulator angleWheelSteps;
    QPoint toolbarOffset;
    bool manuallyPlaced = false;
    bool placingToolbar = false, draggingToolbar = false;
    bool windowInteractionActive = false;
    bool loading = false, closing = false;
    bool translateWhenReady = false;
    ScreenshotRecognitionResults initialRecognition;
    std::unique_ptr<ScreenshotCanvasColorSamplingSession> colorSampling;
    std::shared_ptr<ScreenshotExportArtifact> colorArtifact;
    QImage colorImage;
    quint64 colorGeneration = 0;
    quint64 loadGeneration = 0;
    enum class Notice { None, Loading, Exporting, Exported };
    using Status = std::variant<Notice, ImageEditingError>;
    Status status = Notice::None;

    Impl(ImageEditingWindow& owner, ImageEditingServices service)
        : q(owner), services(std::move(service)), document(&q),
          modal(createToolWindow(&q, storage::ToolWindowKind::ImageEditing)),
          surface(new PreviewSurface(document)), canvas(new ImageEditingCanvas(document, surface)),
          canvasToolbar(new CanvasActionToolbar(CanvasActionToolbar::Role::Preview, canvas)),
          stack(new QStackedLayout(surface)),
          floating(new ScreenshotFloatingToolPaletteWindow(editorOptions())),
          host(floating->paletteHost()), palette(host->palette()), shortcuts(&q),
          autoFilter(new ScreenshotAutoFilterController(
              [this] { return document.bounds(); }, [this](auto done) { done(document.image()); },
              &q)),
          exporter(services.printing, &q, services.pin, services.airDrop, services.openWith) {
        // Window flag changes and short minimize/restore cycles can hide the
        // modal transiently. Only evict expensive, reproducible data after idle.
        cacheReleaseTimer.setObjectName(QStringLiteral("imageEditingCacheReleaseTimer"));
        cacheReleaseTimer.setSingleShot(true);
        cacheReleaseTimer.setInterval(std::chrono::seconds(5));
        QObject::connect(&cacheReleaseTimer, &QTimer::timeout, &q, [this] {
            if (closing || !editorWindow ||
                (editorWindow->isVisible() && !editorWindow->isMinimized()))
                return;
            document.releaseDerivedCaches();
            if (floating->isHidden())
                floating->releasePresentationBuffers();
        });
        surface->setObjectName(QStringLiteral("imageEditingPreview"));
        surface->installEventFilter(&q);
        canvas->installEventFilter(&q);
        surface->setAcceptDrops(true);
        stack->setContentsMargins(0, 0, 0, 0);
        stack->addWidget(canvas);
        emptyState = new components::ImageDropSurface(false, surface);
        emptyState->setObjectName(QStringLiteral("imageEditingEmptyState"));
        addImages = emptyState->addImageButton();
        addImages->setObjectName(QStringLiteral("imageEditingAddImages"));
        stack->addWidget(emptyState);
        stack->setCurrentWidget(emptyState);
        dropHint = new components::ImageDropSurface(true, surface);
        dropHint->setObjectName(QStringLiteral("imageEditingDropHint"));
        dropHint->hide();
        QObject::connect(addImages, &AdButton::clicked, &q, [this] { chooseImages(); });
        QObject::connect(&styles::ThemeManager::instance(), &styles::ThemeManager::themeChanged, &q,
                         [this] {
                             emptyState->refreshTheme();
                             dropHint->refreshTheme();
                         });
        canvasToolbar->setObjectName(QStringLiteral("imageEditingCanvasToolbar"));
        const auto addTransform = [this](const adqt::icons::IconRef& icon, const char* name,
                                         Transform operation) {
            auto* button = canvasToolbar->addAction(icon, name);
            transformActions.append({button, operation});
            QObject::connect(button, &AdButton::clicked, &q,
                             [this, operation] { transformImage(operation); });
        };
        addTransform(adqt::icons::antd::outlined::RotateRight(), "imageEditingRotateClockwise",
                     Transform::RotateClockwise);
        addTransform(adqt::icons::antd::outlined::RotateLeft(),
                     "imageEditingRotateCounterclockwise", Transform::RotateCounterclockwise);
        auto* angle = canvasToolbar->addAction<IconNumericValuePreviewButton>(
            icons::custom::outlined::Angle(), "imageEditingAngle");
        angle->setAccentRole(AdButton::AccentRole::Neutral);
        rotation.emplace(*angle, *canvas, document, imageEdits,
                         [this] { return prepareTransform() && !imageEdits.busy(); });
        addTransform(icons::custom::outlined::FlipHorizontal(), "imageEditingFlipHorizontal",
                     Transform::FlipHorizontal);
        addTransform(icons::custom::outlined::FlipVertical(), "imageEditingFlipVertical",
                     Transform::FlipVertical);
        addTransform(adqt::icons::antd::outlined::Reload(), "imageEditingResetTransform",
                     Transform::Reset);
        canvasToolbar->addSeparator();
        rasterize = canvasToolbar->addAction(adqt::icons::antd::outlined::Appstore(),
                                             "imageEditingRasterize");
        QObject::connect(rasterize, &AdButton::clicked, &q, [this] {
            rotation->finishWheel();
            if (imageEdits.busy() || !prepareTransform())
                return;
            const QPointer<ImageEditingWindow> lifetime(&q);
            if (document.runtime().prepareForImageExport() && lifetime && !closing && !loading)
                imageEdits.rasterize();
        });
        canvasToolbar->addSeparator();
        fit = canvasToolbar->addAction(icons::custom::outlined::FitToWindow(), "imageEditingFit");
        actual = canvasToolbar->addAction(icons::custom::outlined::ActualSize(),
                                          "imageEditingActualSize");
        syncTransformActions();
        auto* overlay = new QVBoxLayout(canvas);
        overlay->setContentsMargins(16, 16, 16, 16);
        overlay->addStretch(1);
        overlay->addWidget(canvasToolbar, 0, Qt::AlignHCenter);
        floating->setObjectName(QStringLiteral("imageEditingToolbar"));
        floating->installEventFilter(&q);
        modal->setObjectName(QStringLiteral("imageEditingModal"));
        modal->setFooterVisible(false);
        modal->setCloseOnEscape(false);
        modal->setContentWidget(surface);
        floating->setAlwaysOnTop(modal->windowAlwaysOnTop());
        QObject::connect(modal, &AdModal::windowAlwaysOnTopChanged, floating,
                         &ScreenshotFloatingToolPaletteWindow::setAlwaysOnTop);
        QObject::connect(modal, &AdModal::closeRequested, &q, [this](auto) { q.requestClose(); });
        QObject::connect(modal, &AdModal::windowInteractionStarted, &q,
                         [this] { beginWindowInteraction(); });
        QObject::connect(modal, &AdModal::windowInteractionFinished, &q,
                         [this] { endWindowInteraction(); });
        QObject::connect(host, &ScreenshotToolPaletteHost::visibleContentChanged, &q, [this] {
            // The shared window preserves a dragged main row as its settings change.
            if (!manuallyPlaced)
                placeToolbar();
        });
        QObject::connect(floating, &ScreenshotFloatingToolPaletteWindow::dpiScaleCommitCompleted,
                         &q, [this] { placeToolbar(); });
        QObject::connect(host, &ScreenshotToolPaletteHost::dragStarted, &q, [this] {
            manuallyPlaced = true;
            draggingToolbar = true;
            rememberToolbarOffset();
        });
        QObject::connect(floating, &ScreenshotFloatingToolPaletteWindow::dragFinished, &q, [this] {
            manuallyPlaced = true;
            draggingToolbar = false;
            rememberToolbarOffset();
        });
        QObject::connect(palette, &ScreenshotToolPalette::imageEditingStripToolRequested, &q,
                         [this](ImageEditingMode mode) { drawing(mode); });
        QObject::connect(
            palette, &ScreenshotToolPalette::imageCropEffectChanged, &q,
            [this](const ImageCropEffect& effect) {
                const auto previous = canvas->cropEffect();
                canvas->setCropEffect(effect);
                if (!storage::ImageEditingSettings{}.updateCropEffect(previous, effect))
                    qWarning("Could not save image crop settings");
            });
        QObject::connect(fit, &AdButton::clicked, canvas, [this] { canvas->fit(true); });
        QObject::connect(actual, &AdButton::clicked, canvas, &ImageEditingCanvas::actualSize);
        QObject::connect(palette, &ScreenshotToolPalette::moveRequested, &q,
                         [this] { drawing(ImageEditingCanvas::Mode::Pan); });
        new ScreenshotStyleBinding(*palette, *canvas, &q);
        bindScreenshotCanvasOperations(palette, *canvas, &q);
        bindScreenshotCanvasToolRequests(*palette, q, [this](SnowCanvasTool tool) {
            drawing(ImageEditingCanvas::Mode::Draw);
            canvas->setCanvasTool(tool);
            if (tool == SnowCanvasTool::AutoFilter)
                autoFilter->validate();
        });
        palette->setDrawTemplateCallbacks(
            [this] { return canvas->serializeSelectedDrawTemplate(); },
            [this](const QByteArray& data) {
                if (!imageEdits.busy())
                    canvas->insertDrawTemplate(data, canvas->center());
            });
        QObject::connect(palette, &ScreenshotToolPalette::watermarkPreviewChanged, canvas,
                         &SnowCanvasWidget::previewCanvasWatermarkConfig);
        QObject::connect(palette, &ScreenshotToolPalette::spotlightPreviewChanged, canvas,
                         &SnowCanvasWidget::previewCanvasSpotlightConfig);
        QObject::connect(palette, &ScreenshotToolPalette::textStylePopupInteractionBegan, canvas,
                         &SnowCanvasWidget::beginTextStylePopupInteraction);
        QObject::connect(palette, &ScreenshotToolPalette::textStylePopupInteractionEnded, &q,
                         [this] { canvas->endTextStylePopupInteraction(surface); });
        QObject::connect(canvas, &SnowCanvasWidget::activeToolChanged, &q, [this] {
            angleWheelSteps.reset();
            if (canvas->mode() == ImageEditingCanvas::Mode::Draw)
                if (auto tool = paletteToolForCanvasTool(canvas->canvasTool()))
                    host->setActiveTool(*tool);
        });
        QObject::connect(canvas, &SnowCanvasWidget::styleToolbarStateChanged, &q,
                         [this] { syncPalette(); });
        QObject::connect(canvas, &SnowCanvasWidget::historyStateChanged, &q,
                         [this] { syncPalette(); });
        QObject::connect(&imageEdits, &ImageEditController::stateChanged, &q,
                         [this] { syncImageEditState(); });
        QObject::connect(&imageEdits, &ImageEditController::failed, &q,
                         [this](auto result) { showImageEditError(result); });
        QObject::connect(&document, &ImageEditingDocument::changed, &q, [this] {
            pruneRecognitionSessions();
            syncPalette();
        });
        QObject::connect(&document, &ImageEditingDocument::baseImageChanged, &q,
                         [this](const auto& change) { onBaseImageChanged(change); });
        autoFilter->attachCanvas(canvas);
        QObject::connect(autoFilter, &ScreenshotAutoFilterController::availabilityChanged, palette,
                         &ScreenshotToolPalette::setAutoFilterAvailable);
        QObject::connect(palette, &ScreenshotToolPalette::autoFilterCategoryRequested, autoFilter,
                         &ScreenshotAutoFilterController::fillCategory);
        QObject::connect(autoFilter, &ScreenshotAutoFilterController::detectionFailed, &q,
                         [this](const QString& error) { showStatus(ImageEditingError(error)); });
        QObject::connect(canvas, &SnowCanvasWidget::angleAdjustmentTargetChanged, &q,
                         [this] { angleWheelSteps.reset(); });
        canvas->styleWheel = [this](const QWheelEvent& event) {
            return handleScreenshotStyleWheel(*palette, *canvas, event, angleWheelSteps);
        };
        canvas->historyRequested = [this](bool redo) { return undo(redo); };
        canvas->stripRequested = [this](auto strip, QPoint sample) {
            if (!loading && !closing)
                imageEdits.editStrip(strip, sample);
        };
        canvas->viewportChanged = [this] { syncRecognitionGeometry(); };
        QObject::connect(palette, &ScreenshotToolPalette::undoRequested, &q,
                         [this] { undo(false); });
        QObject::connect(palette, &ScreenshotToolPalette::redoRequested, &q,
                         [this] { undo(true); });
        new CanvasShortcuts(
            shortcuts, &q,
            {.enabled = [this](const auto&) { return canvasCommandsEnabled(); },
             .history =
                 [this](const QString& action) {
                     undo(action == QStringLiteral("redo"));
                     return true;
                 },
             .toolEnabled =
                 [this](const QString& id) { return palette->canActivateDrawingShortcut(id); },
             .tool = [this](const QString& id) { return palette->activateDrawingShortcut(id); }});
        WindowShortcutManager::Binding cancelStrip;
        cancelStrip.id = QStringLiteral("image-editing.cancel-strip");
        cancelStrip.shortcuts = {
            snow_shot::shortcuts::resolveShortcut(QKeyCombination(Qt::Key_Escape))};
        cancelStrip.priority = WindowShortcutManager::StandardPriority::WindowCommand;
        cancelStrip.canActivate = [this](const auto&) { return canvas->stripDragActive(); };
        cancelStrip.activate = [this](const auto&) { return canvas->cancelDrag(); };
        static_cast<void>(shortcuts.addBinding(&q, std::move(cancelStrip)));
        bindCanvasDrawingPreferences(document.runtime(), q);
        registerShortcuts();
        auto& storage = storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            QObject::connect(
                &storage.configuration(), &storage::ConfigurationStore::valueChanged, &q,
                [this](const QString& key, const QJsonValue&) {
                    if (key == QStringLiteral("image_editing/action_tools_layout")) {
                        palette->setActionToolsLayout(storage::ScreenshotToolbarSettings().layout(
                            storage::ScreenshotToolbarLayoutKind::ImageEditingActionTools));
                        placeToolbar();
                    } else if (key == QStringLiteral("screenshot_toolbar/layout")) {
                        palette->setToolbarLayout(storage::ScreenshotToolbarSettings().layout(
                            storage::ScreenshotToolbarLayoutKind::DrawingTools));
                        placeToolbar();
                    } else if (key == QStringLiteral("screenshot_ui/toolbar_size")) {
                        // The floating window commits its scale before this owner callback.
                        // Reanchor after that commit, rather than its intermediate host layout.
                        placeToolbar();
                    } else if (const auto* action = snow_shot::shortcuts::localShortcut(key);
                               action && action->targetsWindow(
                                             snow_shot::shortcuts::ShortcutTarget::ImageEditor)) {
                        const auto id = action->id.toString();
                        const auto handle = commandBindings.constFind(id);
                        if (handle != commandBindings.cend())
                            static_cast<void>(shortcuts.setShortcuts(
                                *handle, storage::ScreenshotShortcutSettings().shortcuts(id),
                                WindowShortcutManager::Update::Refresh));
                    }
                });
        }
        QObject::connect(
            palette, &ScreenshotToolPalette::canvasColorSamplingRequested, &q,
            [this](adqt::widgets::AdColorPicker* picker) { beginColorSampling(picker); });
        bindRecognition();
        QObject::connect(palette, &ScreenshotToolPalette::copyRequested, &q,
                         [this] { exportContent(ExportOperation::Copy); });
        QObject::connect(palette, &ScreenshotToolPalette::pinRequested, &q,
                         [this] { exportContent(ExportOperation::Pin); });
        QObject::connect(palette, &ScreenshotToolPalette::saveRequested, &q,
                         [this] { exportContent(ExportOperation::Save); });
        QObject::connect(palette, &ScreenshotToolPalette::quickSaveRequested, &q,
                         [this] { exportContent(ExportOperation::QuickSave); });
        QObject::connect(palette, &ScreenshotToolPalette::printRequested, &q,
                         [this] { exportContent(ExportOperation::Print); });
        QObject::connect(palette, &ScreenshotToolPalette::cloudUploadRequested, &q,
                         [this] { exportContent(ExportOperation::Upload); });
        QObject::connect(palette, &ScreenshotToolPalette::openInAnotherAppRequested, &q,
                         [this] { exportContent(ExportOperation::OpenInAnotherApp); });
#ifdef Q_OS_MACOS
        QObject::connect(palette, &ScreenshotToolPalette::airDropRequested, &q,
                         [this] { exportContent(ExportOperation::AirDrop); });
#endif
        WindowShortcutManager::Binding paste;
        paste.id = QStringLiteral("imageEditingPaste");
        paste.shortcuts = snow_shot::shortcuts::pasteShortcuts();
        paste.priority = WindowShortcutManager::StandardPriority::WindowCommand;
        paste.canActivate = [this](const auto& context) {
            const auto* receiver = qobject_cast<QWidget*>(context.receiver);
            return canPaste() && receiver &&
                   (receiver->window() == editorWindow || receiver->window() == floating) &&
                   !WindowShortcutManager::focusAcceptsTextInput(context.focusWidget) &&
                   !canvas->hasActiveTextEditing();
        };
        paste.activate = [this](const auto&) {
            q.paste();
            return true;
        };
        static_cast<void>(shortcuts.addBinding(&q, std::move(paste)));
        retranslate();
    }
    bool canPaste() const {
        return modal->isOpen() && !closing && !loading && !choosingFiles && !imageEdits.busy() &&
               !exporter.busy() && !confirmation && !shortcuts.inputSuspended() &&
               !(colorSampling && colorSampling->active());
    }
    bool canImport() const {
        return !closing && !loading && !choosingFiles && document.image().isNull();
    }
    void chooseImages() {
        if (!canImport())
            return;
        choosingFiles = true;
        const QPointer<ImageEditingWindow> guard(&q);
        auto complete = [guard](QStringList paths) {
            if (!guard || guard->m_impl->closing)
                return;
            guard->m_impl->choosingFiles = false;
            guard->openFiles(paths);
        };
        if (services.chooseFiles) {
            services.chooseFiles(surface->window(), std::move(complete));
            return;
        }
        auto* dialog = new QFileDialog(surface->window());
        fileDialog = dialog;
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle(ImageEditingWindow::tr("Add images"));
        dialog->setFileMode(QFileDialog::ExistingFiles);
        dialog->setNameFilter(imageFileFilter());
        QObject::connect(dialog, &QFileDialog::finished, &q,
                         [this, dialog, complete = std::move(complete)](int result) mutable {
                             fileDialog.clear();
                             complete(result == QDialog::Accepted ? dialog->selectedFiles()
                                                                  : QStringList{});
                         });
        dialog->open();
    }
    ~Impl() {
        if (editorWindow)
            editorWindow->removeEventFilter(&q);
        floating->removeEventFilter(&q);
        surface->removeEventFilter(&q);
        canvas->removeEventFilter(&q);
        for (const auto& state : sessions)
            if (state.controller)
                delete state.controller;
        delete autoFilter;
        QObject::disconnect(canvas, nullptr, &q, nullptr);
        floating->setTransientOwnerWindow(nullptr);
        delete floating;
        QObject::disconnect(modal, nullptr, &q, nullptr);
        delete modal;
    }
    bool canvasCommandsEnabled() const {
        return !document.image().isNull() && !loading && !imageEdits.busy() && !closing &&
               !(colorSampling && colorSampling->active()) && !canvas->hasActiveTextEditing();
    }
    void registerShortcuts() {
        shortcuts.setLocalShortcutContext(&q, [this] {
            using Context = snow_shot::shortcuts::LocalShortcutContext;
            return Context{Context::ImageEditing, palette->toolOptionsShortcutContext()};
        });
        const storage::ScreenshotShortcutSettings settings;
        for (const auto& action : snow_shot::shortcuts::screenshotShortcuts()) {
            if (!action.targetsWindow(snow_shot::shortcuts::ShortcutTarget::ImageEditor))
                continue;
            const auto id = action.id.toString();
            WindowShortcutManager::Binding binding;
            binding.id = QStringLiteral("image-editing.action.") + id;
            binding.shortcuts = snow_shot::shortcuts::resolveShortcuts(settings.shortcuts(id));
            binding.canActivate = [this, id](const auto& context) {
                return canvasCommandsEnabled() &&
                       !WindowShortcutManager::focusAcceptsTextInput(context.focusWidget) &&
                       palette->canActivateScreenshotShortcut(id);
            };
            binding.activate = [this, id](const auto&) {
                if (id == QStringLiteral("text_recognition_copy")) {
                    activate(
                        Session::Mode::Text, false,
                        ScreenshotClipboardService::reservePublication(QApplication::clipboard()));
                    return true;
                }
                return palette->activateScreenshotShortcut(id);
            };
            commandBindings.insert(id, shortcuts.addLocalBinding(&q, &action, std::move(binding)));
        }
    }
    void cancelColorSampling() {
        ++colorGeneration;
        if (colorArtifact)
            colorArtifact->cancel();
        colorArtifact.reset();
        colorImage = {};
        if (colorSampling)
            colorSampling->end();
        canvas->restoreModeCursor();
    }
    void beginColorSampling(adqt::widgets::AdColorPicker* picker) {
        if (!picker || loading || imageEdits.busy())
            return;
        cancelColorSampling();
        if (!colorSampling)
            colorSampling = std::make_unique<ScreenshotCanvasColorSamplingSession>(q);
        colorSampling->begin(picker, [this] { cancelColorSampling(); });
        canvas->setCursorForLayer(SnowCanvasCursorLayer::Host,
                                  ScreenshotCanvasColorSamplerWindow::samplingCursor());
        canvas->setFocus();
        const auto source = document.exportSource();
        if (!source.isValid()) {
            cancelColorSampling();
            return;
        }
        colorArtifact = std::make_shared<ScreenshotExportArtifact>(source);
        const auto generation = colorGeneration;
        if (!colorArtifact->requestImage(&q, [this, generation](auto result) {
                if (generation != colorGeneration || closing)
                    return;
                colorImage = std::move(result.image);
                if (colorImage.isNull())
                    cancelColorSampling();
            }))
            cancelColorSampling();
    }
    bool colorEvent(QEvent* event) {
        if (!colorSampling || !colorSampling->active())
            return false;
        if (event->type() == QEvent::KeyPress) {
            if (static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape)
                cancelColorSampling();
            return true;
        }
        if (event->type() != QEvent::MouseMove && event->type() != QEvent::MouseButtonPress &&
            event->type() != QEvent::MouseButtonRelease)
            return event->type() == QEvent::Wheel || event->type() == QEvent::TabletPress ||
                   event->type() == QEvent::TabletMove || event->type() == QEvent::TabletRelease;
        const auto* mouse = static_cast<QMouseEvent*>(event);
        if (mouse->button() == Qt::RightButton) {
            cancelColorSampling();
            return true;
        }
        const auto point = canvas->outputPixelAt(mouse->position());
        const auto preview = ScreenshotCanvasColorSampler::previewFromPhysicalRaster(
            colorImage, colorImage.rect(), QPoint(qFloor(point.x()), qFloor(point.y())));
        if (!preview.isNull())
            colorSampling->updatePreview(preview, mouse->globalPosition().toPoint());
        else
            colorSampling->hidePreview();
        if (event->type() == QEvent::MouseButtonRelease && mouse->button() == Qt::LeftButton &&
            !preview.isNull())
            static_cast<void>(colorSampling->commit(preview, [this] { cancelColorSampling(); }));
        return true;
    }
    static QString transformLabel(Transform operation) {
        switch (operation) {
        case Transform::RotateClockwise:
            return ImageEditingWindow::tr("Rotate clockwise to the next multiple of 90°");
        case Transform::RotateCounterclockwise:
            return ImageEditingWindow::tr("Rotate counterclockwise to the next multiple of 90°");
        case Transform::FlipHorizontal:
            return ImageEditingWindow::tr("Flip horizontally");
        case Transform::FlipVertical:
            return ImageEditingWindow::tr("Flip vertically");
        case Transform::Reset:
            return ImageEditingWindow::tr("Reset transform");
        }
        Q_UNREACHABLE();
    }
    void retranslate() {
        modal->setWindowTitle(ImageEditingWindow::tr("Image editing"));
        floating->setWindowTitle(modal->windowTitle());
        const auto setLabel = [](AdButton* button, const QString& label) {
            button->setToolTip(label);
            button->setAccessibleName(label);
        };
        for (const auto& action : transformActions)
            setLabel(action.button, transformLabel(action.operation));
        setLabel(rasterize, ImageEditingWindow::tr("Rasterize"));
        setLabel(fit, ImageEditingWindow::tr("Fit image to window"));
        setLabel(actual, ImageEditingWindow::tr("View at actual size (100%)"));
        emptyState->title->setText(ImageEditingWindow::tr("Add images to start image editing"));
        emptyState->description->setText(
            ImageEditingWindow::tr("Drag image files here, or choose add images"));
        emptyState->setAccessibleName(emptyState->title->text());
        emptyState->setAccessibleDescription(emptyState->description->text());
        addImages->setText(ImageEditingWindow::tr("Add images"));
        addImages->setAccessibleName(addImages->text());
        dropHint->title->setText(ImageEditingWindow::tr("Drop images to edit"));
        dropHint->description->setText(ImageEditingWindow::tr("Open each image in its own window"));
        dropHint->setAccessibleName(dropHint->title->text());
        dropHint->setAccessibleDescription(dropHint->description->text());
        if (fileDialog) {
            fileDialog->setWindowTitle(ImageEditingWindow::tr("Add images"));
            fileDialog->setNameFilter(imageFileFilter());
        }
        if (confirmation)
            translateConfirmation();
        placeToolbar();
        // Retranslation must not reopen a dismissed message or restart its timeout.
        if (statusMessage && statusMessage->isOpen())
            statusMessage->setContent(statusContent().text);
    }
    struct StatusContent {
        AdMessage::Type type;
        QString text;
    };
    StatusContent statusContent() const {
        if (const auto* error = std::get_if<ImageEditingError>(&status))
            return {AdMessage::Type::Error, error->text()};
        switch (std::get<Notice>(status)) {
        case Notice::None:
            return {};
        case Notice::Loading:
            return {AdMessage::Type::Loading, ImageEditingWindow::tr("Loading image…")};
        case Notice::Exporting:
            return {AdMessage::Type::Loading, ImageEditingWindow::tr("Exporting…")};
        case Notice::Exported:
            return {AdMessage::Type::Success, ImageEditingWindow::tr("Export completed")};
        }
        Q_UNREACHABLE();
    }
    void showStatus(Status value) {
        status = std::move(value);
        auto [type, text] = statusContent();
        if (text.isEmpty()) {
            if (statusMessage)
                statusMessage->close();
            statusMessage.clear();
            return;
        }
        AdMessage::Request request;
        request.key = QStringLiteral("imageEditingStatus");
        request.type = type;
        request.content = std::move(text);
        if (type == AdMessage::Type::Loading)
            request.durationMs = 0;
        statusMessage = AdMessageService::instance(surface->window())->open(std::move(request));
    }
    [[nodiscard]] bool beginLoad() {
        if (closing)
            return false;
        const QPointer guard(&q);
        const auto generation = ++loadGeneration;
        cancelLoading();
        // The previous client can close this window or start another load.
        return guard && !closing && generation == loadGeneration;
    }
    void cancelLoading() {
        auto completion = std::exchange(documentCompletion, {});
        loadJob.cancel();
        if (auto artifact = std::exchange(loadArtifact, {}))
            artifact->cancel();
        if (completion)
            completion(false);
    }
    void finishLoad(bool success) {
        auto completion = std::exchange(documentCompletion, {});
        emit q.loaded(success);
        if (completion)
            completion(success);
    }
    void setLoading(bool value) {
        loading = value;
        if (loading) {
            rotation->cancel();
            cancelRecognitionProjection();
            imageEdits.cancel();
            canvas->cancelDrag();
        }
        dropHint->hide();
        syncTransformActions();
        surface->setEnabled(!loading);
        floating->setEnabled(!loading);
        // Keep the preview in the modal layout so loading never changes its geometry.
        if (loading) {
            show();
            showStatus(Notice::Loading);
        } else {
            showStatus(Notice::None);
        }
    }
    void beginWindowInteraction() {
        if (closing || windowInteractionActive)
            return;
        windowInteractionActive = true;
        cancelColorSampling();
        floating->cancelDrag();
        for (auto* picker : palette->findChildren<adqt::widgets::AdColorPicker*>())
            picker->setPopupVisible(false);
        for (auto* select : palette->findChildren<adqt::widgets::AdSelect*>())
            select->setPopupVisible(false);
        floating->hide();
        for (auto* child : floating->findChildren<QWidget*>())
            if (child->isWindow())
                child->hide();
    }
    void endWindowInteraction() {
        if (!windowInteractionActive)
            return;
        windowInteractionActive = false;
        // Match pin windows: settle at the default anchor after a move or resize.
        manuallyPlaced = false;
        placeToolbar();
    }
    void placeToolbar() {
        if (!editorWindow || closing || placingToolbar || windowInteractionActive)
            return;
        const QScopedValueRollback<bool> placing(placingToolbar, true);
        if (!editorWindow->isVisible() || editorWindow->isMinimized() ||
            document.image().isNull()) {
            floating->cancelDrag();
            floating->hide();
            return;
        }
        if (draggingToolbar)
            return;
        auto* screen = editorWindow->screen();
        const auto frame = editorWindow->frameGeometry();
        const auto logicalBounds = screen ? screen->geometry() : frame;
        floating->restoreNativeSurface();
        floating->setPlacementContext(screen, logicalBounds,
                                      screen ? pinnedScreenGeometry(*screen) : frame);
        floating->prepareForDisplay();
        const auto geometry = floating->placementSnapshot();
        if (!geometry.bottom.isValid())
            return;
        if (manuallyPlaced) {
            // Keep the user's main row fixed when secondary rows grow or change direction.
            const auto position =
                frame.topLeft() + toolbarOffset - host->mainToolbarContentRect().topLeft();
            floating->moveContentTo(floating->constrainedContentPosition(position));
        } else {
            const auto placementBounds = screen ? screen->availableGeometry() : frame;
            const auto placement = ScreenshotGeometryMapper::anchoredToolbarPlacement(
                QPoint(frame.right() + 1, frame.bottom() + 1),
                QPoint(frame.right() + 1, frame.top()), geometry.bottom, geometry.top,
                placementBounds, 4);
            floating->setStyleToolbarAboveMain(placement.usesTopRightPlacement);
            floating->resetPhysicalSizeInvariant();
            floating->moveContentTo(placement.contentPosition);
        }
        floating->show();
    }
    void rememberToolbarOffset() {
        if (editorWindow)
            toolbarOffset = floating->contentPosition() + host->mainToolbarContentRect().topLeft() -
                            editorWindow->frameGeometry().topLeft();
    }
    void show() {
        modal->present();
        if (editorWindow != surface->window()) {
            if (editorWindow)
                editorWindow->removeEventFilter(&q);
            editorWindow = surface->window();
#ifdef Q_OS_MACOS
            // The non-key toolbar inherits cursor updates from its current transient owner.
            platform::macos::configureWindowCursorUpdates(editorWindow);
#endif
            // Keep the toolbar native surface independent of the modal's content tree.
            // Reparenting that tree can destroy child HWNDs without hiding their QWidgets.
            floating->setTransientOwnerWindow(editorWindow);
            editorWindow->installEventFilter(&q);
            shortcuts.addScopeWindow(editorWindow);
            shortcuts.addScopeWindow(floating);
        }
        floating->prepareForDisplay();
        placeToolbar();
    }
    void onBaseImageChanged(const ImageEditingDocument::BaseImageChange& change) {
        const QPointer<ImageEditingWindow> lifetime(&q);
        // Every projection changes the OCR target, even when the working pixels are shared.
        cancelRecognitionProjection();
        recognitionRaster = {};
        const auto previous = session;
        if (previous) {
            previous->deactivate();
            if (!lifetime)
                return;
            if (previous)
                previous->cancelWorkflow();
            if (!lifetime)
                return;
            if (previous)
                previous->releaseTargetImage();
            if (!lifetime)
                return;
            if (session == previous)
                session = nullptr;
        }
        // Auto Mosaic samples the working image. Keep its scan unless the input changed
        // or publishing a result would discard the user's redo branch.
        if (!change.viewportOnly || document.runtime().canRedo())
            autoFilter->resetSession();
        if (lifetime)
            syncAvailability();
    }
    void syncImageEditState() {
        if (!closing)
            syncTransformActions();
        if (imageEdits.busy()) {
            if (inputGuard)
                return;
            // A release may arrive while input is blocked. End the gesture first.
            canvas->cancelDrag();
            inputGuard.emplace(canvas, canvasToolbar, floating, palette);
            // Detection writes an undoable record. Keep it out of the entire edit sequence,
            // including the intervals between consecutive transforms.
            if (autoFilter->detecting())
                resumeDetectionForLoad = loadGeneration;
            autoFilter->setSuspended(true);
            return;
        }
        inputGuard.reset();
        autoFilter->setSuspended(false);
        const auto interrupted = std::exchange(resumeDetectionForLoad, std::nullopt);
        // A new detection record would discard the user's redo branch.
        if (interrupted == loadGeneration && !closing && !loading &&
            canvas->mode() == ImageEditingCanvas::Mode::Draw && !document.runtime().canRedo())
            autoFilter->validate();
    }
    void syncTransformActions() {
        const bool enabled =
            !loading && !closing && !recognitionVisible && !document.image().isNull();
        rotation->sync(enabled);
        rasterize->setEnabled(enabled && !imageEdits.busy() &&
                              (document.canRasterize() || canvas->hasActiveTextEditing()));
        for (const auto& action : transformActions)
            action.button->setEnabled(canTransform(action.operation));
    }
    void syncAvailability() {
        syncTransformActions();
        const auto providers =
            services.providers ? services.providers() : ScreenshotPinnedRecognitionProviders{};
        const auto current = sessions.value(document.rasterKey()).controller;
        const auto cached = current                       ? current->cachedRecognitionResults()
                            : document.isOriginalRaster() ? initialRecognition
                                                          : ScreenshotRecognitionResults{};
        const bool sized = screenshotOcrImageWithinPixelLimit(document.projection().size);
        palette->setOcrEnabled((sized && providers.recognition) || cached.text.has_value() ||
                               (current && current->hasTextResult()));
        palette->setTableEnabled((sized && providers.tableRecognition) ||
                                 !cached.tableEntries.isEmpty() || cached.table.has_value());
        palette->setQrEnabled((sized && providers.qrRecognition) || cached.qr.has_value());
        palette->setLatexEnabled((sized && providers.tableRecognition) ||
                                 !cached.latexEntries.isEmpty() || cached.latex.has_value());
        palette->setImageConversionEnabled((sized && providers.tableRecognition) ||
                                           !cached.conversions.isEmpty());
    }
    void syncPalette() {
        syncTransformActions();
        if (session && session->active())
            return;
        palette->setHistoryState({document.runtime().canUndo(), document.runtime().canRedo()});
        palette->setStyleToolbarState(canvas->canvasStyleToolbarState());
        palette->setWatermarkConfig(canvas->canvasWatermarkConfig());
        palette->setSpotlightConfig(canvas->canvasSpotlightConfig());
    }
    void drawing(ImageEditingCanvas::Mode mode) {
        if (loading || imageEdits.busy() || document.image().isNull())
            return;
        angleWheelSteps.reset();
        cancelRecognitionProjection();
        cancelColorSampling();
        if (session)
            session->deactivate();
        translateWhenReady = false;
        stack->setCurrentWidget(canvas);
        static_cast<void>(canvas->resetEditingStatePreservingTool());
        canvas->setMode(mode);
        palette->setImageEditingMode(mode, canvas->cropEffect());
        fit->setEnabled(true);
        actual->setEnabled(true);
        if (mode == ImageEditingCanvas::Mode::Pan)
            host->setActiveTool(Tool::Move);
        canvas->setFocus();
        syncAvailability();
        syncPalette();
        placeToolbar();
    }
    void showImageEditError(SnowCanvasImageEditResult result = SnowCanvasImageEditResult::Failed) {
        showStatus(result == SnowCanvasImageEditResult::IntersectsFilter
                       ? ImageEditingError::StripIntersectsFilter
                       : ImageEditingError::EditFailed);
    }
    bool canTransform(Transform operation) const {
        return !closing && !loading && !recognitionVisible && imageEdits.canTransform(operation);
    }
    bool prepareTransform() {
        const QPointer<ImageEditingWindow> lifetime(&q);
        const auto generation = loadGeneration;
        canvas->cancelDrag();
        cancelColorSampling();
        return lifetime && q.preparePendingEdits(true) && lifetime &&
               generation == loadGeneration && !loading && !closing && !recognitionVisible;
    }
    void transformImage(Transform transform) {
        rotation->finishWheel();
        if (!canTransform(transform) || (!imageEdits.busy() && !prepareTransform()))
            return;
        imageEdits.transform(transform);
    }
    bool undo(bool redo) {
        rotation->finishWheel();
        if (imageEdits.busy() || loading || closing)
            return false;
        canvas->cancelDrag();
        if (session && session->active()) {
            if (session->tableModeActive()) {
                if (redo)
                    session->redoTableEdit();
                else
                    session->undoTableEdit();
            } else if (redo) {
                session->redoTextEdit();
            } else {
                session->undoTextEdit();
            }
            return true;
        }
        const QPointer<ImageEditingWindow> lifetime(&q);
        static_cast<void>(canvas->resetEditingStatePreservingTool());
        if (!lifetime || closing)
            return false;
        const bool applied = imageEdits.travelHistory(redo);
        if (lifetime)
            syncPalette();
        return applied;
    }
    void bindRecognition();
    void activate(Session::Mode mode, bool translate = false,
                  ScreenshotClipboardService::PublicationId copySourceOnReady = 0);
    void cancelRecognitionProjection() {
        if (auto artifact = std::exchange(pendingRecognition, {}))
            artifact->cancel();
    }
    Session* ensureSession();
    void pruneRecognitionSessions(bool replaceDocument = false) {
        for (auto it = sessions.begin(); it != sessions.end();) {
            if (!replaceDocument && it->controller && document.retainsRaster(it.key())) {
                ++it;
                continue;
            }
            const auto retired = it->controller;
            if (retired)
                retired->retireContentAttachment();
            it = sessions.erase(it);
            if (retired) {
                if (session == retired)
                    session = nullptr;
                QObject::disconnect(retired, nullptr, &q, nullptr);
                // A history mutation can arrive through a session callback. Retire its
                // ownership now, then let destruction cancel work off that callback stack.
                retired->deleteLater();
            }
        }
    }
    ScreenshotRecognitionWindow* ensureRecognitionView();
    void syncRecognitionGeometry();
    void syncRecognitionDisplay();
    [[nodiscard]] bool showsRecognitionImage() const;
    bool routeRecognitionViewportEvent(QObject* watched, QEvent* event);
    QByteArray recognitionCheckpoint(Session* target) const {
        if (!target)
            return {};
        return target->contentCheckpoints().value(target->activeContentKey());
    }
    bool exportContent(ExportOperation operation,
                       ScreenshotRecognitionCopy intent = ScreenshotRecognitionCopy::Result);
    void translateConfirmation() {
        confirmation->setWindowTitle(ImageEditingWindow::tr("Discard changes?"));
        confirmation->setText(ImageEditingWindow::tr("This editing window has unsaved changes"));
        confirmation->setAcceptText(ImageEditingWindow::tr("Discard changes"));
        confirmation->setRejectText(ImageEditingWindow::tr("Continue editing"));
    }
};

bool ImageEditingWindow::Impl::showsRecognitionImage() const {
    return recognitionVisible && recognitionView && session && session->active() &&
           session->mode() == Session::Mode::Text &&
           (session->showOriginalImage() || recognitionView->showsOcrLayer());
}

void ImageEditingWindow::Impl::syncRecognitionGeometry() {
    if (!recognitionVisible || !recognitionView)
        return;
    const QRect viewport = canvas->rect();
    const auto bounds = canvas->recognitionToView().inverted().mapRect(QRectF(viewport));
    static_cast<void>(recognitionView->updateSelectionGeometry(viewport, bounds));
}

void ImageEditingWindow::Impl::syncRecognitionDisplay() {
    syncTransformActions();
    const bool showImage = showsRecognitionImage();
    const bool showFiltered = showImage && !session->showOriginalImage();
    canvas->setRecognitionDisplay(recognitionVisible ? recognitionRaster : QImage{},
                                  !recognitionVisible || showImage, showFiltered);
    canvasToolbar->setVisible(!recognitionVisible || showImage);
    if (showImage)
        canvasToolbar->raise();
    fit->setEnabled(!recognitionVisible || showImage);
    actual->setEnabled(!recognitionVisible || showImage);
}

bool ImageEditingWindow::Impl::routeRecognitionViewportEvent(QObject* watched, QEvent* event) {
    const auto* widget = qobject_cast<QWidget*>(watched);
    if (!showsRecognitionImage() || !widget ||
        (widget != recognitionView && !recognitionView->isAncestorOf(widget)))
        return false;
    if (event->type() == QEvent::Wheel) {
        const auto* wheelEvent = static_cast<QWheelEvent*>(event);
        const QPointF position = canvas->mapFromGlobal(wheelEvent->globalPosition());
        QWheelEvent forwarded(position, wheelEvent->globalPosition(), wheelEvent->pixelDelta(),
                              wheelEvent->angleDelta(), wheelEvent->buttons(),
                              wheelEvent->modifiers(), wheelEvent->phase(), wheelEvent->inverted(),
                              wheelEvent->source(), wheelEvent->pointingDevice());
        QCoreApplication::sendEvent(canvas, &forwarded);
    } else if (event->type() == QEvent::MouseButtonPress ||
               event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::MouseMove) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        const bool middle = event->type() == QEvent::MouseMove
                                ? mouse->buttons().testFlag(Qt::MiddleButton)
                                : mouse->button() == Qt::MiddleButton;
        if (!middle)
            return false;
        const QPointF position = canvas->mapFromGlobal(mouse->globalPosition());
        QMouseEvent forwarded(mouse->type(), position, canvas->mapTo(canvas->window(), position),
                              mouse->globalPosition(), mouse->button(), mouse->buttons(),
                              mouse->modifiers(), mouse->pointingDevice());
        QCoreApplication::sendEvent(canvas, &forwarded);
    } else {
        return false;
    }
    event->accept();
    return true;
}

ScreenshotRecognitionWindow* ImageEditingWindow::Impl::ensureRecognitionView() {
    if (!recognitionView) {
        ScreenshotRecognitionWindowActions actions;
        actions.handleCancel = [this] { drawing(ImageEditingCanvas::Mode::Pan); };
        actions.handleTextEdited = [this](const QString& text) {
            if (session && session->ownsContentAttachment())
                session->setTextDraft(text);
        };
        actions.handleUndoTextEdit = [this] { undo(false); };
        actions.handleRedoTextEdit = [this] { undo(true); };
        actions.handleTableCommandStateChanged = [this](const auto& state) {
            if (session && session->ownsContentAttachment())
                session->handleTableCommandState(state);
        };
        recognitionView = new ScreenshotRecognitionWindow(
            actions, canvas, ScreenshotRecognitionWindow::PresentationMode::EmbeddedChild,
            &shortcuts);
        recognitionView->setObjectName(QStringLiteral("imageEditingRecognition"));
        recognitionView->setOriginalImagePreviewSuppressed(true);
        recognitionView->setEmbeddedPointerEventHandler([this](QObject* watched, QEvent* event) {
            return routeRecognitionViewportEvent(watched, event);
        });
        recognitionView->setTextSelectionFocusPreserver([this](QWidget* widget) {
            return widget && (widget->window() == floating || widget == canvasToolbar ||
                              canvasToolbar->isAncestorOf(widget));
        });
        QObject::connect(recognitionView, &ScreenshotRecognitionWindow::resultPageChanged, &q,
                         [this] { syncRecognitionDisplay(); });
        QObject::connect(
            recognitionView, &ScreenshotRecognitionWindow::embeddedContextMenuRequested, &q,
            [this](const QPoint& global) {
                if (!recognitionView->boxSelectionEnabled())
                    return;
                QContextMenuEvent event(QContextMenuEvent::Other,
                                        recognitionView->mapFromGlobal(global), global);
                QCoreApplication::sendEvent(recognitionView, &event);
            });
    }
    ScreenshotRecognitionWindow::Config config;
    config.presentationMode = ScreenshotRecognitionWindow::PresentationMode::EmbeddedChild;
    config.screen = surface->screen();
    config.geometry = canvas->rect();
    config.canvasSelection =
        canvas->recognitionToView().inverted().mapRect(QRectF(config.geometry));
    config.transientOwner = surface->window();
    static_cast<void>(recognitionView->present(config));
    return recognitionView;
}

Session* ImageEditingWindow::Impl::ensureSession() {
    const auto providers =
        services.providers ? services.providers() : ScreenshotPinnedRecognitionProviders{};
    const auto state = document.rasterKey();
    const auto target = QStringLiteral("image-editing:%1:%2").arg(quintptr(&q)).arg(state);
    if (!session)
        session = sessions.value(state).controller;
    if (session) {
        session->setTarget({target, recognitionRaster, canvas->outputBounds()});
        session->setProviders(providers.recognition, providers.qrRecognition,
                              providers.tableRecognition);
        return session;
    }
    auto actions = makeScreenshotRecognitionToolbarActions([this] { return palette; });
    const auto owner = std::make_shared<QPointer<Session>>();
    actions.isCurrentSession = [this, owner] { return *owner && session == *owner; };
    actions.ensureContent = [this] { return ensureRecognitionView(); };
    actions.requestCopy = [this](ScreenshotRecognitionCopy intent) {
        return exportContent(ExportOperation::Copy, intent);
    };
    actions.applyOcrPresentation = [this](auto presentation) {
        canvas->setRecognitionBackground();
        recognitionView->setOcrPresentation(std::move(presentation));
    };
    actions.applyOcrBackgroundImage = [this](auto, QImage image, QRectF bounds) {
        canvas->setRecognitionBackground(std::move(image),
                                         bounds.isValid() ? bounds : canvas->outputBounds());
    };
    actions.ocrBackgroundColor = [this] { return surface->palette().window().color(); };
    actions.applyFormattedText = [this](auto doc) {
        if (recognitionView && session && session->ownsContentAttachment())
            recognitionView->showFormattedText(std::move(doc));
    };
    actions.clearOcrBackground = [this] { canvas->setRecognitionBackground(); };
    actions.setRecognitionVisualState = [this](bool active) {
        recognitionVisible = active;
        if (recognitionView) {
            recognitionView->setVisible(active);
            if (active)
                recognitionView->setFocus(Qt::OtherFocusReason);
        }
        syncRecognitionGeometry();
        syncRecognitionDisplay();
        placeToolbar();
    };
    actions.setRecognitionTextState = [this](const ScreenshotRecognitionTextState& text) {
        palette->setRecognitionTextState(text);
        palette->setOriginalImageToggleEnabled(text.available);
    };
    actions.setRecognitionProgress = [this](const auto& progress) {
        palette->setRecognitionProgress(progress);
    };
    actions.hideLoading = [this] {
        ScreenshotMessageService::destroyFor(surface->window(),
                                             QStringLiteral("imageEditingRecognition"));
    };
    actions.showStatus = [this](const QString& text, bool error) {
        if (text.isEmpty())
            return;
        AdMessage::Request request;
        request.key = QStringLiteral("imageEditingRecognitionStatus");
        request.type = error ? AdMessage::Type::Error : AdMessage::Type::Warning;
        request.content = text;
        AdMessageService::instance(surface->window())->open(std::move(request));
    };
    actions.showModelDownload = [this](const QString& text) {
        ScreenshotMessageService::loadingFor(surface->window(),
                                             QStringLiteral("imageEditingModelDownload"), text);
    };
    actions.showRecognition = [this](const QString& text) {
        ScreenshotMessageService::loadingFor(surface->window(),
                                             QStringLiteral("imageEditingRecognition"), text);
    };
    actions.hideModelDownload = [this] {
        ScreenshotMessageService::destroyFor(surface->window(),
                                             QStringLiteral("imageEditingModelDownload"));
    };
    actions.translationSettingsOwner = [this] { return surface->window(); };
    actions.setShowOriginalImage = [this](bool show) {
        palette->setShowOriginalImage(show);
        syncRecognitionDisplay();
    };
    actions.translationCopySnapshot =
        [this]() -> std::optional<ScreenshotRecognitionImageSnapshot> {
        if (!recognitionView)
            return {};
        return recognitionView->imageSnapshot(recognitionRaster, canvas->outputBounds(),
                                              canvas->recognitionBackground(),
                                              canvas->recognitionBackgroundRect(), true);
    };
    session = new Session(providers.recognition, providers.qrRecognition,
                          providers.tableRecognition, std::move(actions), &q);
    *owner = session;
    session->setIndependentEditing(true);
    session->setTarget({target, recognitionRaster, canvas->outputBounds()});
    if (document.isOriginalRaster()) {
        auto seed = initialRecognition;
        seed.key = target;
        session->seedRecognitionResults(std::move(seed));
    }
    auto* created = session.data();
    sessions.insert(state, {created, created->contentCheckpoints()});
    QObject::connect(created, &Session::recognitionResultsChanged, &q, [this, created] {
        if (session == created)
            syncAvailability();
    });
    QObject::connect(created, &Session::textResultChanged, &q, [this, created](bool ready) {
        if (ready && session == created) {
            if (translateWhenReady) {
                translateWhenReady = false;
                created->beginTextTranslation();
            }
        }
    });
    return session;
}
void ImageEditingWindow::Impl::activate(
    Session::Mode mode, bool translate,
    ScreenshotClipboardService::PublicationId copySourceOnReady) {
    if (loading || imageEdits.busy() || document.image().isNull())
        return;
    const QPointer<ImageEditingWindow> lifetime(&q);
    cancelColorSampling();
    if (!lifetime)
        return;
    static_cast<void>(canvas->resetEditingStatePreservingTool());
    if (!lifetime)
        return;
    cancelRecognitionProjection();
    // Recognition uses the base image in output coordinates. Keep annotations
    // editable, and let the export worker allocate and rotate large targets.
    if (document.transform().tilt() == 0)
        recognitionRaster = document.image();
    if (recognitionRaster.isNull()) {
        const auto source = document.snapshot(ImageEditingDocument::Layers::Base);
        pendingRecognition =
            std::make_shared<ScreenshotExportArtifact>(imageEditingExportSource(source));
        auto* request = pendingRecognition.get();
        if (!request->requestImage(
                &q, [this, request, mode, translate, copySourceOnReady](auto result) {
                    if (pendingRecognition.get() != request || closing || loading)
                        return;
                    pendingRecognition.reset();
                    if (!result.succeeded()) {
                        showImageEditError();
                        return;
                    }
                    recognitionRaster = std::move(result.image);
                    activate(mode, translate, copySourceOnReady);
                })) {
            pendingRecognition.reset();
            showImageEditError();
        }
        return;
    }
    canvas->setMode(ImageEditingCanvas::Mode::Pan);
    translateWhenReady = translate;
    const QPointer<Session> current = ensureSession();
    if (!lifetime || !current || current != session)
        return;
    current->setShowOriginalImage(false);
    if (!lifetime || !current || current != session)
        return;
    current->activate(mode, copySourceOnReady);
    if (!lifetime || !current || current != session)
        return;
    syncAvailability();
    palette->setImageEditingMode(ImageEditingMode::Pan, canvas->cropEffect());
    if (translate && translateWhenReady && session->hasTextResult()) {
        translateWhenReady = false;
        session->beginTextTranslation();
        if (!lifetime || !current || current != session)
            return;
    }
    const Tool tool = mode == Session::Mode::Text ? (translate ? Tool::TextTranslation : Tool::Ocr)
                      : mode == Session::Mode::Document ? Tool::Document
                      : mode == Session::Mode::Table    ? Tool::Table
                      : mode == Session::Mode::Qr       ? Tool::Qr
                      : mode == Session::Mode::Latex    ? Tool::Latex
                      : mode == Session::Mode::Html     ? Tool::Html
                                                        : Tool::Markdown;
    host->setActiveTool(tool);
    placeToolbar();
}
void ImageEditingWindow::Impl::bindRecognition() {
    QObject::connect(palette, &ScreenshotToolPalette::ocrRequested, &q,
                     [this] { activate(Session::Mode::Text); });
    QObject::connect(palette, &ScreenshotToolPalette::textTranslationRequested, &q,
                     [this] { activate(Session::Mode::Text, true); });
    QObject::connect(palette, &ScreenshotToolPalette::documentRequested, &q,
                     [this] { activate(Session::Mode::Document); });
    QObject::connect(palette, &ScreenshotToolPalette::tableRequested, &q,
                     [this] { activate(Session::Mode::Table); });
    QObject::connect(palette, &ScreenshotToolPalette::qrRequested, &q,
                     [this] { activate(Session::Mode::Qr); });
    QObject::connect(palette, &ScreenshotToolPalette::latexRequested, &q,
                     [this] { activate(Session::Mode::Latex); });
    QObject::connect(palette, &ScreenshotToolPalette::markdownRequested, &q,
                     [this] { activate(Session::Mode::Markdown); });
    QObject::connect(palette, &ScreenshotToolPalette::htmlRequested, &q,
                     [this] { activate(Session::Mode::Html); });
    QObject::connect(
        palette, &ScreenshotToolPalette::showOriginalImageRequested, &q, [this](bool show) {
            if (session && session->mode() == Session::Mode::Text && session->hasTextResult())
                session->setShowOriginalImage(show);
        });
    QObject::connect(palette, &ScreenshotToolPalette::textEditRequested, &q, [this] {
        const QPointer<ImageEditingWindow> lifetime(&q);
        const auto current = session;
        if (!current)
            return;
        current->setShowOriginalImage(false);
        if (!lifetime || !current || current != session)
            return;
        current->toggleTextEditing();
        if (lifetime && current && current == session && !current->translating())
            host->setActiveTool(Tool::Ocr);
    });
    QObject::connect(palette, &ScreenshotToolPalette::textTranslateRequested, &q, [this] {
        const QPointer<ImageEditingWindow> lifetime(&q);
        const auto current = session;
        if (!current)
            return;
        current->setShowOriginalImage(false);
        if (!lifetime || !current || current != session)
            return;
        if (current->translating()) {
            current->endTextTranslation();
            if (lifetime && current && current == session)
                host->setActiveTool(Tool::Ocr);
        } else {
            current->beginTextTranslation();
        }
    });
#define SESSION_ACTION(signal, method)                                                             \
    QObject::connect(palette, &ScreenshotToolPalette::signal, &q, [this] {                         \
        if (session)                                                                               \
            session->method();                                                                     \
    })
    SESSION_ACTION(tableMergeRequested, mergeTableSelection);
    SESSION_ACTION(tableSplitRequested, splitTableSelection);
    SESSION_ACTION(tableResetRequested, resetTable);
    QObject::connect(palette, &ScreenshotToolPalette::openDocumentFileRequested, &q, [this] {
        const QPointer<ImageEditingWindow> lifetime(&q);
        if (session)
            static_cast<void>(session->openDocumentFile([this, lifetime] {
                if (lifetime)
                    drawing(ImageEditingCanvas::Mode::Pan);
            }));
    });
    QObject::connect(palette, &ScreenshotToolPalette::openSpreadsheetFileRequested, &q, [this] {
        const QPointer<ImageEditingWindow> lifetime(&q);
        if (session && session->openSpreadsheetFile() && lifetime)
            drawing(ImageEditingCanvas::Mode::Pan);
    });
    SESSION_ACTION(textResetRequested, resetTextEditing);
    SESSION_ACTION(textSettingsRequested, openTranslationSettings);
    SESSION_ACTION(textTranslationServicesRequested, requestTextTranslationServices);
#undef SESSION_ACTION
    QObject::connect(palette, &ScreenshotToolPalette::textCaseConversionRequested, &q,
                     [this](snow_shot::OcrCaseConversion conversion) {
                         if (session)
                             session->convertTextCase(conversion);
                     });
#define SESSION_VALUE(signal, method)                                                              \
    QObject::connect(palette, &ScreenshotToolPalette::signal, &q, [this](const QString& value) {   \
        if (session)                                                                               \
            session->method(value);                                                                \
    })
    SESSION_VALUE(textFormattingRequested, applyTextFormatting);
    SESSION_VALUE(textPunctuationRequested, applyTextPunctuation);
    SESSION_VALUE(textTargetLanguageRequested, applyTextTargetLanguage);
    SESSION_VALUE(textTranslationServiceRequested, applyTextTranslationService);
    SESSION_VALUE(recognitionModelChanged, setRecognitionModel);
#undef SESSION_VALUE
    QObject::connect(palette, &ScreenshotToolPalette::textRecognitionModelRequested, &q,
                     [this](const QString& value, bool translate) {
                         if (session)
                             session->applyTextRecognitionModel(value, translate);
                     });
    palette->setOriginalImageToggleEnabled(false);
}

bool ImageEditingWindow::Impl::exportContent(ExportOperation operation,
                                             ScreenshotRecognitionCopy intent) {
    if (loading || imageEdits.busy() || !exporter.canStart(operation) || closing ||
        document.image().isNull())
        return false;

    const QPointer<ImageEditingWindow> lifetime(&q);
    const bool copying = operation == ExportOperation::Copy;
    ImageEditingExportController::CopyOptions copyOptions;
    if (copying) {
        copyOptions.publication =
            ScreenshotClipboardService::reservePublication(QApplication::clipboard());
        copyOptions.requestedAt = QDateTime::currentDateTime();
        if (storage::ScreenshotSettings().copyImageFileToClipboard())
            copyOptions.file = ScreenshotCloudUploadService::currentOptions();
        exporter.cancelCopy();
        if (!lifetime || closing)
            return false;
    }
    if (!document.runtime().prepareForImageExport() || !lifetime || !q.preparePendingEdits() ||
        (copying && !ScreenshotClipboardService::publicationCurrent(copyOptions.publication)))
        return false;

    const QPointer<Session> recognition =
        operation != ExportOperation::Pin && session && session->active() ? session : nullptr;
    const QString contentKey = recognition ? recognition->activeContentKey() : QString{};
    const auto state = document.rasterKey();
    const auto finish = [this, lifetime, operation, recognition, contentKey, state,
                         generation = loadGeneration](const QByteArray& checkpoint,
                                                      bool recognitionContent, bool success,
                                                      ImageEditingError error) {
        if (!lifetime || closing)
            return;
        if (operation == ExportOperation::OpenInAnotherApp && generation != loadGeneration)
            return;
        if (operation == ExportOperation::Upload)
            palette->setCloudUploadBusy(false);
        if (success && !checkpoint.isEmpty()) {
            if (recognitionContent) {
                const auto entry = sessions.find(state);
                if (recognition && entry != sessions.end() && entry->controller == recognition)
                    entry->saved.insert(contentKey, checkpoint);
            } else {
                document.markExported(checkpoint);
            }
        }
        if (!lifetime || closing)
            return;
        if (!exporter.busy()) {
            if (success)
                showStatus(Notice::Exported);
            else if (!error.isEmpty())
                showStatus(std::move(error));
            else if (status == Status{Notice::Exporting})
                showStatus(Notice::None);
        }
        if (lifetime && !closing)
            emit q.exportFinished(success);
    };
    const auto completion = [finish](QByteArray checkpoint, bool recognitionContent) {
        return [finish, checkpoint = std::move(checkpoint),
                recognitionContent](bool success, ImageEditingError error) {
            finish(checkpoint, recognitionContent, success, std::move(error));
        };
    };

    if (copying) {
        const auto publish = [this, lifetime,
                              copyOptions](ImageEditingExportController::CopyContent content,
                                           ImageEditingExportController::Completion done) {
            if (!lifetime || closing ||
                !ScreenshotClipboardService::publicationCurrent(copyOptions.publication))
                return false;
            if (!exporter.busy())
                showStatus(Notice::Exporting);
            if (!lifetime || closing ||
                !ScreenshotClipboardService::publicationCurrent(copyOptions.publication))
                return false;
            return exporter.startCopy(std::move(content), copyOptions, surface->window(),
                                      std::move(done));
        };
        if (!recognition) {
            ImageEditingError error;
            auto source = document.exportSource(&error);
            if (source.isValid())
                return publish(std::move(source), completion(document.checkpoint(), false));
            finish({}, false, false, error);
            return false;
        }
        // Copying a preview can publish just one selection of a larger editable result.
        auto checkpoint =
            std::make_shared<QByteArray>(intent == ScreenshotRecognitionCopy::Result &&
                                                 !recognition->originalImageTranslationActive()
                                             ? recognitionCheckpoint(recognition)
                                             : QByteArray{});
        const bool ocrOverlay =
            recognition->mode() == Session::Mode::Text && !recognition->editing();
        const auto draft = ocrOverlay ? recognition->textDraft() : QString{};
        ImageEditingExportController::PrepareCopy prepare =
            [recognition, intent, publication = copyOptions.publication, ocrOverlay, draft,
             checkpoint](QObject* request, ImageEditingExportController::CopyPrepared ready) {
                if (!recognition || !recognition->ownsContentAttachment())
                    return false;
                // Retiring an attachment may happen inside tool activation. Finish the export
                // after the transition, and let request destruction disconnect queued callbacks.
                QObject::connect(
                    recognition, &Session::clipboardCopyRetired, request,
                    [ready, publication](quint64 retired) {
                        if (retired == publication)
                            ready({}, {});
                    },
                    Qt::QueuedConnection);
                return recognition->prepareClipboardCopy(
                    intent, nullptr, publication,
                    [ready = std::move(ready), ocrOverlay, draft, checkpoint](auto mime,
                                                                              QString error) {
                        if (mime && (mime->hasImage() || (ocrOverlay && mime->text() != draft)))
                            checkpoint->clear();
                        ready(std::move(mime), std::move(error));
                    });
            };
        return publish(std::move(prepare),
                       [finish, checkpoint](bool success, ImageEditingError error) {
                           finish(*checkpoint, true, success, std::move(error));
                       });
    }

    ImageEditingExportController::Content content;
    QByteArray checkpoint;
    bool recognitionContent = false;
    if (recognition &&
        (operation == ExportOperation::Save || operation == ExportOperation::QuickSave)) {
        auto snapshot = recognition->fileExportSnapshot();
        if (!lifetime || !recognition || recognition != session)
            return false;
        if (snapshot) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
            if (snapshot->isMissingTableResult()) {
                finish({}, true, false,
                       ImageEditingError(ScreenshotRecognitionFileExport::noResultMessage()));
                return false;
            }
#endif
            checkpoint = recognitionCheckpoint(recognition);
            content = std::move(*snapshot);
            recognitionContent = true;
        }
    }
    if (!recognitionContent) {
        auto snapshot =
            recognition
                ? recognition->imageExportSnapshot(recognitionRaster, canvas->outputBounds(),
                                                   canvas->recognitionBackground(),
                                                   canvas->recognitionBackgroundRect())
                : std::nullopt;
        if (snapshot) {
            content = ScreenshotExportSource::fromRecognitionImage(std::move(*snapshot));
        } else {
            ImageEditingError error;
            auto source = document.exportSource(&error);
            if (!source.isValid()) {
                finish({}, false, false, error);
                return false;
            }
            checkpoint = document.checkpoint();
            content = std::move(source);
        }
    }
    showStatus(Notice::Exporting);
    if (!lifetime || closing)
        return false;
    palette->setCloudUploadBusy(operation == ExportOperation::Upload);
    exporter.start(operation, std::move(content), surface->window(), floating,
                   completion(std::move(checkpoint), recognitionContent));
    return true;
}

ImageEditingWindow::ImageEditingWindow(ImageEditingServices services, QObject* parent)
    : QObject(parent) {
    // Construction can deliver child events before Impl has finished installing the UI.
    m_impl = std::make_unique<Impl>(*this, std::move(services));
}
ImageEditingWindow::~ImageEditingWindow() {
    shutdown();
}
void ImageEditingWindow::presentEmpty() {
    auto& d = *m_impl;
    if (!d.document.image().isNull() || !d.beginLoad())
        return;
    d.setLoading(false);
    d.stack->setCurrentWidget(d.emptyState);
    d.show();
}
void ImageEditingWindow::openFiles(const QStringList& paths) {
    auto& d = *m_impl;
    if (!d.canImport() || paths.isEmpty() || !d.beginLoad())
        return;
    const auto generation = d.loadGeneration;
    d.setLoading(true);
    auto files = std::make_shared<QStringList>();
    d.loadJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Background,
        [paths, files](const auto& cancellation) {
            const auto snapshots = imageFiles(
                paths, [&cancellation] { return cancellation.isCancellationRequested(); });
            for (const auto& file : snapshots)
                files->append(file.absolutePath);
            return ScreenshotExportTaskResult{};
        },
        [this, files, generation](auto result) {
            auto& impl = *m_impl;
            if (impl.closing || impl.loadGeneration != generation)
                return;
            impl.setLoading(false);
            if (!result.succeeded()) {
                impl.showStatus(ImageEditingError::LoadFailed);
                return;
            }
            if (files->isEmpty())
                return;
            const QPointer<ImageEditingWindow> guard(this);
            presentFile(files->first());
            if (guard && !m_impl->closing && files->size() > 1)
                emit additionalFilesRequested(files->mid(1), {});
        });
    if (!d.loadJob.isValid()) {
        d.setLoading(false);
        d.showStatus(ImageEditingError::LoadFailed);
    }
}
void ImageEditingWindow::paste() {
    auto& d = *m_impl;
    if (!d.canPaste())
        return;
    auto* clipboard = QApplication::clipboard();
    const auto revision = screenshotClipboardRevision();
    auto paths = ScreenshotClipboardContentReader::localImageFilePaths(clipboard->mimeData());
    auto reservation = reserveImageStitchingImport(0);
    bool rejected = !reservation;
    const auto allocate = [&reservation, &rejected](qint64 bytes) {
        rejected = rejected || !reservation->resize(bytes);
        return !rejected;
    };
    std::optional<ScreenshotClipboardContentSnapshot> snapshot;
    if (paths.isEmpty()) {
        snapshot = ScreenshotClipboardContentReader::snapshotImage(
            clipboard, d.surface->devicePixelRatioF(), allocate,
            ScreenshotClipboardContentReader::ImageMetadata::PreserveFrame);
        if (!snapshot && !rejected)
            return;
    } else {
        auto bytes = detail::copyAppearanceBytes(clipboard, allocate);
        if (bytes && !bytes->isEmpty() && revision == screenshotClipboardRevision())
            snapshot.emplace().encodedAppearance = std::move(*bytes);
    }
    if (rejected)
        reservation.reset();
    loadImportedImage(std::move(paths), std::move(snapshot), std::move(reservation));
}

void ImageEditingWindow::loadImportedImage(
    QStringList paths, std::optional<ScreenshotClipboardContentSnapshot> snapshot,
    std::shared_ptr<ImageStitchingImportReservation> reservation) {
    auto& d = *m_impl;
    auto pasted = std::make_shared<EditingImageImport>();
    pasted->reservation = std::move(reservation);
    if (!paths.isEmpty() && snapshot && !snapshot->encodedAppearance.isEmpty() &&
        !pasted->allocate(snapshot->encodedAppearance.size()))
        pasted->reservation.reset();
    if (!d.beginLoad())
        return;
    const auto generation = d.loadGeneration;
    d.setLoading(true);
    const auto finish = [this, pasted, generation](ScreenshotExportTaskResult result) {
        auto& impl = *m_impl;
        if (impl.closing || impl.loadGeneration != generation)
            return;
        const QPointer<ImageEditingWindow> guard(this);
        if (!result.succeeded() || !pasted->error.isEmpty() ||
            pasted->load.source().image.isNull()) {
            impl.setLoading(false);
            impl.showStatus(pasted->error.isEmpty() ? ImageEditingError::LoadFailed
                                                    : std::move(pasted->error));
            if (!guard)
                return;
            emit loaded(false);
            if (guard && !impl.closing && impl.loadGeneration == generation &&
                !pasted->additionalFiles.isEmpty())
                emit additionalFilesRequested(pasted->additionalFiles,
                                              pasted->additionalAppearance);
            return;
        }
        confirmDiscard([guard, pasted, generation](bool accepted) {
            if (!guard || guard->m_impl->closing || guard->m_impl->loadGeneration != generation)
                return;
            if (!accepted) {
                guard->m_impl->setLoading(false);
                return;
            }
            guard->publishLoad(pasted->load);
            if (!guard || guard->m_impl->closing || guard->m_impl->loadGeneration != generation)
                return;
            if (!pasted->additionalFiles.isEmpty())
                emit guard->additionalFilesRequested(pasted->additionalFiles,
                                                     pasted->additionalAppearance);
        });
    };
    if (!pasted->reservation) {
        pasted->error = ImageEditingError::ImageTooLarge;
        finish({});
        return;
    }
    d.loadJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [paths, snapshot = std::move(snapshot), pasted](const auto& cancellation) mutable {
            const auto cancelled = [&cancellation] {
                return cancellation.isCancellationRequested();
            };
            const auto allocate = [pasted](qint64 bytes) { return pasted->allocate(bytes); };
            if (paths.isEmpty() && snapshot) {
                auto imported = readImageImportClipboard(std::move(*snapshot), cancelled, allocate);
                pasted->finishDecode(std::move(imported.image), {}, cancelled,
                                     std::move(imported.appearance));
            } else {
                const auto files = imageFiles(paths, cancelled);
                if (!files.isEmpty()) {
                    if (snapshot &&
                        (!detail::decodeSnapshotAppearance(
                             *snapshot, detail::SnapshotMode::EditableImage, allocate) ||
                         !pasted->retainOutline(snapshot->appearance)))
                        return ScreenshotExportTaskResult{};
                    const auto& file = files.first();
                    std::optional<ScreenshotClipboardAppearance> appearance;
                    if (snapshot && snapshot->appearance) {
                        if (snapshot->appearance->matchesFile(
                                file.absolutePath, file.size,
                                file.lastModifiedUtc.toMSecsSinceEpoch()))
                            appearance = std::move(snapshot->appearance);
                        else
                            pasted->additionalAppearance = std::move(snapshot->appearance);
                    }
                    pasted->finishDecode(ScreenshotClipboardContentReader::decodeImageFile(
                                             file, cancelled, allocate),
                                         QFileInfo(file.absolutePath).fileName(), cancelled,
                                         std::move(appearance));
                    for (qsizetype i = 1; i < files.size(); ++i)
                        pasted->additionalFiles.append(files.at(i).absolutePath);
                }
            }
            return ScreenshotExportTaskResult{};
        },
        finish);
    if (!d.loadJob.isValid())
        finish({});
}
void ImageEditingWindow::presentFile(QString path) {
    auto& d = *m_impl;
    if (!d.beginLoad())
        return;
    const auto generation = d.loadGeneration;
    d.setLoading(true);
    auto file = std::make_shared<EditingImageImport>();
    d.loadJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        readEditingFile(std::move(path), file), [this, file, generation](auto result) {
            if (m_impl->closing || m_impl->loadGeneration != generation)
                return;
            if (result.succeeded() && file->error.isEmpty())
                publishLoad(file->load);
            else {
                ImageEditingSource failure;
                failure.error = file->error.isEmpty() ? ImageEditingError::LoadFailed : file->error;
                present(std::move(failure));
            }
        });
    if (!d.loadJob.isValid())
        present({});
}
void ImageEditingWindow::present(ImageEditingSource source, std::function<void(bool)> completion) {
    auto& d = *m_impl;
    if (!d.beginLoad()) {
        if (completion)
            completion(false);
        return;
    }
    d.documentCompletion = std::move(completion);
    d.imageEdits.cancel();
    continuePresentation(std::move(source));
}

// All preparation stages belong to one generation and one client completion.
void ImageEditingWindow::continuePresentation(ImageEditingSource source) {
    auto& d = *m_impl;
    const auto generation = d.loadGeneration;
    const bool renderLayers = source.image.isNull() && source.layeredImage.isValid();
    if (source.error.isEmpty() && (renderLayers || !source.textAnnotations.empty())) {
        d.setLoading(true);
        auto result = std::make_shared<ImageEditingSource>(std::move(source));
        d.loadJob = ScreenshotExportCoordinator::shared().submit(
            this, ScreenshotExportCoordinator::Priority::Foreground,
            [result, renderLayers](const auto& cancel) {
                if (renderLayers && !cancel.isCancellationRequested()) {
                    result->image = renderImageEditingBaseImage(
                        result->layeredImage, result->canvasRect, result->pixelSize);
                    result->layeredImage = {};
                }
                if (!result->textAnnotations.empty() && !cancel.isCancellationRequested()) {
                    result->image = renderScreenshotTextAnnotations(
                        result->image, result->canvasRect, result->textAnnotations);
                    result->textAnnotations = {};
                }
                return ScreenshotExportTaskResult{};
            },
            [this, result, generation](auto status) {
                if (m_impl->closing || m_impl->loadGeneration != generation)
                    return;
                if (status.succeeded() && !result->image.isNull())
                    continuePresentation(std::move(*result));
                else
                    publishLoad({});
            });
        if (!d.loadJob.isValid())
            publishLoad({});
        return;
    }
    if (source.resultStyle && source.error.isEmpty()) {
        d.setLoading(true);
        d.loadArtifact =
            std::make_shared<ScreenshotExportArtifact>(imageEditingCompositeSource(source));
        const auto retainedArtifact = d.loadArtifact;
        if (!retainedArtifact->requestImage(
                this, [this, source = std::move(source), generation](auto result) mutable {
                    if (m_impl->closing || m_impl->loadGeneration != generation)
                        return;
                    [[maybe_unused]] const auto artifact = std::move(m_impl->loadArtifact);
                    continuePresentation(
                        completeImageEditingComposite(std::move(source), std::move(result)));
                }))
            publishLoad({});
        return;
    }
    // Clipboard and file imports arrive prepared. Other sources, including
    // history and live pins, can also carry an arbitrary compound outline.
    if (source.error.isEmpty() && !source.image.isNull() && source.borderAppearance &&
        !source.borderAppearance->isRectangle()) {
        d.setLoading(true);
        auto load = std::make_shared<ImageEditingDocument::Load>();
        d.loadJob = ScreenshotExportCoordinator::shared().submit(
            this, ScreenshotExportCoordinator::Priority::Foreground,
            [load, source = std::move(source)](const auto& cancellation) mutable {
                *load = ImageEditingDocument::prepareLoad(
                    std::move(source), [&] { return cancellation.isCancellationRequested(); });
                return ScreenshotExportTaskResult{};
            },
            [this, generation, load](auto result) {
                if (m_impl->closing || m_impl->loadGeneration != generation)
                    return;
                if (result.succeeded())
                    publishLoad(*load);
                else
                    publishLoad({});
            });
        if (!d.loadJob.isValid())
            publishLoad({});
        return;
    }
    publishLoad(ImageEditingDocument::prepareLoad(std::move(source)));
}

void ImageEditingWindow::publishLoad(const ImageEditingDocument::Load& load) {
    auto& d = *m_impl;
    const auto& source = load.source();
    d.setLoading(false);
    d.show();
    if (!d.document.applyLoad(load)) {
        d.showStatus(source.error.isEmpty() ? ImageEditingError::LoadFailed : source.error);
        d.finishLoad(false);
        return;
    }
    d.pruneRecognitionSessions(true);
    d.initialRecognition = source.recognition;
    // Loading can restore a session with older creation styles or reset a reused editor.
    const auto defaults = screenshotCanvasToolStyleDefaults();
    applyScreenshotCanvasToolStyles(*d.canvas, defaults);
    d.palette->setCreationStyleDefaults(defaults);
    d.canvas->setCropEffect(storage::ImageEditingSettings{}.cropEffect());
    d.syncAvailability();
    d.stack->setCurrentWidget(d.canvas);
    d.canvas->fit();
    d.drawing(ImageEditingCanvas::Mode::Pan);
    d.finishLoad(true);
}
void ImageEditingWindow::presentSource(ScreenshotExportSource source, QString originalFileName) {
    auto& d = *m_impl;
    if (!d.beginLoad())
        return;
    const auto generation = d.loadGeneration;
    d.setLoading(true);
    d.loadArtifact = std::make_shared<ScreenshotExportArtifact>(std::move(source));
    const auto retainedArtifact = d.loadArtifact;
    if (!retainedArtifact->requestImage(
            this, [this, generation, originalFileName = std::move(originalFileName)](
                      ScreenshotExportImageResult result) {
                if (m_impl->closing || m_impl->loadGeneration != generation)
                    return;
                // Keep the artifact alive until its delivery callback returns.
                [[maybe_unused]] const auto artifact = std::move(m_impl->loadArtifact);
                ImageEditingSource editingSource;
                editingSource.originalFileName = originalFileName;
                present(completeImageEditingComposite(std::move(editingSource), std::move(result)));
            })) {
        present({});
    }
}
void ImageEditingWindow::presentHistory(storage::CaptureHistoryRecord record) {
    auto& d = *m_impl;
    if (!d.beginLoad())
        return;
    const auto generation = d.loadGeneration;
    d.setLoading(true);
    d.loadJob = requestImageEditingRecord(*this, std::move(record),
                                          [this, generation](ImageEditingRecordSource source) {
                                              presentRecordSource(std::move(source), generation);
                                          });
}
void ImageEditingWindow::presentPinnedRecord(QString id) {
    auto& d = *m_impl;
    if (!d.beginLoad())
        return;
    const auto generation = d.loadGeneration;
    d.setLoading(true);
    const QPointer guard(this);
    auto job = requestImageEditingRecord(*this, d.services.pins, id,
                                         [this, generation](ImageEditingRecordSource source) {
                                             presentRecordSource(std::move(source), generation);
                                         });
    if (guard && !m_impl->closing && m_impl->loadGeneration == generation)
        m_impl->loadJob = std::move(job);
    else
        job.cancel();
}
void ImageEditingWindow::presentRecordSource(ImageEditingRecordSource source, quint64 generation) {
    if (m_impl->closing || m_impl->loadGeneration != generation)
        return;
    if (source.error.isEmpty() && source.source.isValid()) {
        presentSource(std::move(source.source), std::move(source.originalFileName));
        return;
    }
    ImageEditingSource failure;
    failure.error = std::move(source.error);
    present(std::move(failure));
}
bool ImageEditingWindow::dirty() const {
    if (m_impl->imageEdits.busy())
        return true;
    if (m_impl->document.dirty())
        return true;
    for (const auto& state : m_impl->sessions)
        if (state.controller && state.controller->contentCheckpoints() != state.saved)
            return true;
    return false;
}
bool ImageEditingWindow::loading() const {
    return m_impl->loading;
}
QByteArray ImageEditingWindow::contentCheckpoint() const {
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream << m_impl->document.checkpoint() << m_impl->imageEdits.busy();
    auto states = m_impl->sessions.keys();
    std::sort(states.begin(), states.end());
    for (const auto& state : states) {
        const auto session = m_impl->sessions.value(state).controller;
        if (!session)
            continue;
        const auto contents = session->contentCheckpoints();
        auto keys = contents.keys();
        std::sort(keys.begin(), keys.end());
        for (const auto& key : keys)
            stream << state << key << contents.value(key);
    }
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}
bool ImageEditingWindow::preparePendingEdits(bool requireCanvasCommit) {
    if (m_impl->closing)
        return false;
    const QPointer<ImageEditingWindow> lifetime(this);
    m_impl->rotation->finishWheel();
    if (!lifetime || m_impl->imageEdits.busy())
        return false;
    const bool canvasPrepared = m_impl->canvas->resetEditingStatePreservingTool();
    if (!lifetime || m_impl->closing || (requireCanvasCommit && !canvasPrepared))
        return false;
    if (m_impl->session && m_impl->session->active() && m_impl->session->tableModeActive() &&
        m_impl->recognitionView)
        m_impl->recognitionView->commitActiveTableEdit();
    return lifetime && !m_impl->closing;
}
void ImageEditingWindow::confirmDiscard(std::function<void(bool)> done) {
    if (!preparePendingEdits()) {
        done(false);
        return;
    }
    auto& d = *m_impl;
    if (!dirty()) {
        done(true);
        return;
    }
    if (d.confirmation) {
        done(false);
        return;
    }
    auto* dialog = modal_window::createConfirmation(this, d.surface->window());
    d.confirmation = dialog;

    d.translateConfirmation();
    connect(dialog, &AdModal::finished, this, [this, done = std::move(done)](auto code) {
        m_impl->confirmation = nullptr;
        done(code == AdModal::DialogCode::Accepted);
    });
    dialog->setOpen(true);
    if (dialog->acceptButton())
        dialog->acceptButton()->setDefault(false);
    if (dialog->rejectButton()) {
        dialog->setInitialFocusWidget(dialog->rejectButton());
        dialog->rejectButton()->setDefault(true);
        dialog->rejectButton()->setFocus();
    }
}
void ImageEditingWindow::requestClose() {
    if (m_impl->closing)
        return;
    confirmDiscard([this](bool discard) {
        if (discard) {
            const QPointer<ImageEditingWindow> lifetime(this);
            shutdown();
            if (lifetime)
                emit closed();
        }
    });
}
void ImageEditingWindow::shutdown() {
    if (!m_impl || m_impl->closing)
        return;
    const QPointer<ImageEditingWindow> lifetime(this);
    auto& d = *m_impl;
    const QPointer<AdModal> confirmation = d.confirmation;
    d.closing = true;
    d.rotation->cancel();
    d.cancelRecognitionProjection();
    // Release the palette signal blocker before any close callback can destroy the editor.
    d.imageEdits.cancel();
    d.cancelLoading();
    if (!lifetime)
        return;
    d.dropHint->hide();
    if (d.fileDialog) {
        d.fileDialog->reject();
        if (!lifetime)
            return;
    }
    d.showStatus(Impl::Notice::None);
    if (!lifetime)
        return;
    d.floating->cancelDrag();
    d.floating->hideForSurfaceRelease();
    if (!lifetime)
        return;
    d.cancelColorSampling();
    if (!lifetime)
        return;
    d.autoFilter->resetSession();
    if (!lifetime)
        return;
    d.exporter.cancel();
    if (!lifetime)
        return;
    const auto sessions = d.sessions;
    for (const auto& state : sessions) {
        const auto session = state.controller;
        if (session)
            session->invalidate();
        if (!lifetime)
            return;
    }
    // Rejecting invokes client completion, which can destroy this editor and its owner.
    // Resolve it before hiding its owner can trigger the modal's owner-hide callback.
    if (confirmation)
        confirmation->reject();
    if (lifetime)
        d.modal->setOpen(false);
}
bool ImageEditingWindow::eventFilter(QObject* object, QEvent* event) {
    if (m_impl && object == m_impl->floating && event->type() == QEvent::Close) {
        event->ignore();
        requestClose();
        return true;
    }
    if (m_impl && object == m_impl->canvas && m_impl->colorEvent(event)) {
        event->accept();
        return true;
    }
    if (m_impl && object == m_impl->surface) {
        auto& d = *m_impl;
        if (event->type() == QEvent::DragLeave) {
            d.dropHint->hide();
            event->accept();
            return true;
        }
        if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove ||
            event->type() == QEvent::Drop) {
            auto* drop = static_cast<QDropEvent*>(event);
            const auto paths =
                ScreenshotClipboardContentReader::localImageFilePaths(drop->mimeData());
            if (!d.canImport() || !(drop->possibleActions() & Qt::CopyAction) || paths.isEmpty()) {
                d.dropHint->hide();
                event->ignore();
                return true;
            }
            drop->setDropAction(Qt::CopyAction);
            drop->accept();
            if (event->type() == QEvent::Drop) {
                d.dropHint->hide();
                auto reservation = reserveImageStitchingImport(0);
                auto bytes = detail::copyAppearanceBytes(drop->mimeData(), [&](qint64 size) {
                    return reservation && reservation->resize(size);
                });
                if (!bytes) {
                    d.showStatus(ImageEditingError::ImageTooLarge);
                } else if (!bytes->isEmpty()) {
                    ScreenshotClipboardContentSnapshot snapshot;
                    snapshot.encodedAppearance = std::move(*bytes);
                    loadImportedImage(paths, std::move(snapshot), std::move(reservation));
                } else {
                    openFiles(paths);
                }
            } else {
                d.dropHint->setGeometry(d.surface->rect());
                d.dropHint->raise();
                d.dropHint->show();
            }
            return true;
        }
        if (event->type() == QEvent::Resize) {
            d.dropHint->setGeometry(d.surface->rect());
            d.placeToolbar();
        }
        if (event->type() == QEvent::LanguageChange)
            m_impl->retranslate();
        if (event->type() == QEvent::FontChange || event->type() == QEvent::ApplicationFontChange ||
            event->type() == QEvent::DevicePixelRatioChange ||
            event->type() == QEvent::ScreenChangeInternal)
            QTimer::singleShot(0, this, [this] {
                if (!m_impl->closing)
                    m_impl->placeToolbar();
            });
    }
    if (m_impl && object == m_impl->editorWindow) {
        if (event->type() == QEvent::Hide ||
            (event->type() == QEvent::WindowStateChange && m_impl->editorWindow->isMinimized())) {
            m_impl->floating->cancelDrag();
            m_impl->floating->hide();
            m_impl->cacheReleaseTimer.start();
        } else if (event->type() == QEvent::Move || event->type() == QEvent::Resize ||
                   event->type() == QEvent::Show || event->type() == QEvent::WindowStateChange ||
                   event->type() == QEvent::ScreenChangeInternal ||
                   event->type() == QEvent::DevicePixelRatioChange) {
            if (m_impl->editorWindow->isVisible() && !m_impl->editorWindow->isMinimized())
                m_impl->cacheReleaseTimer.stop();
            m_impl->placeToolbar();
        }
    }
    return QObject::eventFilter(object, event);
}
ImageEditingDocument* ImageEditingWindow::document() const {
    return &m_impl->document;
}
ImageEditingCanvas* ImageEditingWindow::canvas() const {
    return m_impl->canvas;
}
ScreenshotToolPalette* ImageEditingWindow::palette() const {
    return m_impl->palette;
}
AdModal* ImageEditingWindow::modal() const {
    return m_impl->modal;
}
Session* ImageEditingWindow::recognition() const {
    return m_impl->session;
}
ImageEditingWindowCoordinator::ImageEditingWindowCoordinator(ImageEditingServices services,
                                                             QObject* parent)
    : QObject(parent), m_services(std::move(services)) {
    qApp->installEventFilter(this);
}
ImageEditingWindowCoordinator::~ImageEditingWindowCoordinator() {
    shutdown();
}
ImageEditingWindow* ImageEditingWindowCoordinator::createWindow() {
    auto* window = new ImageEditingWindow(m_services, this);
    m_windows.append(window);
    ++m_windowRevision;
    connect(window, &ImageEditingWindow::closed, this, [this, window] {
        if (m_windows.removeAll(window) != 0)
            ++m_windowRevision;
        window->deleteLater();
    });
    connect(window, &QObject::destroyed, this, [this, window] {
        if (m_windows.removeIf(
                [window](const auto& entry) { return !entry || entry.data() == window; }) != 0)
            ++m_windowRevision;
    });
    connect(window, &ImageEditingWindow::additionalFilesRequested, this,
            [this](const QStringList& paths,
                   const std::optional<ScreenshotClipboardAppearance>& appearance) {
                for (const auto& path : paths) {
                    auto* receiving = createWindow();
                    if (!receiving)
                        continue;
                    if (appearance && appearance->filePath == screenshotClipboardFilePath(path)) {
                        // Recheck size and mtime on the receiving decode worker. The
                        // matching file may be anywhere in a multi-file publication.
                        ScreenshotClipboardContentSnapshot snapshot;
                        snapshot.appearance = appearance;
                        receiving->loadImportedImage({path}, std::move(snapshot),
                                                     reserveImageStitchingImport(0));
                    } else {
                        receiving->presentFile(path);
                    }
                }
            });
    return window;
}
void ImageEditingWindowCoordinator::presentFiles(const QStringList& paths, bool skipUnreadable) {
    if (skipUnreadable) {
        for (const auto& path : paths) {
            auto file = std::make_shared<EditingImageImport>();
            if (!m_fileImports.enqueue(ScreenshotExportCoordinator::Priority::Foreground,
                                       readEditingFile(path, file), [this, file](auto result) {
                                           if (!result.succeeded() || !file->error.isEmpty() ||
                                               file->load.source().image.isNull())
                                               return;
                                           if (auto* window = createWindow())
                                               window->publishLoad(file->load);
                                       }))
                break;
        }
        return;
    }
    if (auto* window = createWindow()) {
        window->presentEmpty();
        window->openFiles(paths);
    }
}
void ImageEditingWindowCoordinator::presentDroppedImage(
    ScreenshotClipboardContentSnapshot snapshot,
    std::shared_ptr<ImageStitchingImportReservation> reservation, QStringList paths) {
    if (!paths.isEmpty() && !snapshot.appearance && snapshot.encodedAppearance.isEmpty()) {
        presentFiles(paths);
        return;
    }
    if (auto* window = createWindow()) {
        window->presentEmpty();
        if (!paths.isEmpty() && !reservation)
            reservation = reserveImageStitchingImport(0);
        window->loadImportedImage(std::move(paths), std::move(snapshot), std::move(reservation));
    }
}
void ImageEditingWindowCoordinator::presentSelectedFiles(
    std::shared_ptr<platform::SelectedFileBackend> backend, platform::SelectedFileTarget target) {
    auto* window = createWindow();
    if (!window)
        return;
    window->presentEmpty();
    if (!backend || !backend->isValidTarget(target))
        return;
    auto& d = *window->m_impl;
    if (!d.beginLoad())
        return;
    const auto generation = d.loadGeneration;
    d.setLoading(true);
    auto selection = std::make_shared<platform::SelectedFileResult>();
    d.loadJob = ScreenshotExportCoordinator::shared().submit(
        window, ScreenshotExportCoordinator::Priority::Background,
        [backend = std::move(backend), target, selection](const auto& cancellation) {
            *selection = backend->selectedFiles(
                target, [&cancellation] { return cancellation.isCancellationRequested(); });
            return ScreenshotExportTaskResult{};
        },
        [window, selection, generation](auto result) {
            auto& impl = *window->m_impl;
            if (impl.closing || impl.loadGeneration != generation)
                return;
            impl.setLoading(false);
            if (!result.succeeded() || selection->error != platform::SelectedFileError::None) {
                impl.showStatus(selectedFileError(selection->error));
                return;
            }
            window->openFiles(selection->paths);
        });
    if (!d.loadJob.isValid()) {
        d.setLoading(false);
        d.showStatus(ImageEditingError::LoadFailed);
    }
}
void ImageEditingWindowCoordinator::presentHistory(const storage::CaptureHistoryRecord& record) {
    if (auto* window = createWindow())
        window->presentHistory(record);
}
bool ImageEditingWindowCoordinator::presentDocument(ImageEditingSource source,
                                                    std::function<void(bool)> completion) {
    auto* window = createWindow();
    if (!window)
        return false;
    window->present(std::move(source), std::move(completion));
    return true;
}
void ImageEditingWindowCoordinator::presentSource(ScreenshotExportSource source) {
    if (auto* window = createWindow())
        window->presentSource(std::move(source));
}
void ImageEditingWindowCoordinator::presentPinnedRecord(const QString& id) {
    if (auto* window = createWindow())
        window->presentPinnedRecord(id);
}
void ImageEditingWindowCoordinator::confirmShutdown(std::function<void(bool)> done) {
    if (m_reviewPending) {
        done(false);
        return;
    }
    m_reviewPending = true;
    auto approved = std::make_shared<QHash<ImageEditingWindow*, QByteArray>>();
    const QPointer<ImageEditingWindowCoordinator> lifetime(this);
    auto advance = std::make_shared<std::function<void(bool)>>();
    const std::weak_ptr<std::function<void(bool)>> weakAdvance = advance;
    *advance = [lifetime, approved, weakAdvance, done = std::move(done)](bool accepted) {
        const auto continuation = weakAdvance.lock();
        if (!continuation)
            return;
        QPointer<ImageEditingWindow> pending;
        if (accepted && lifetime) {
            const auto windows = lifetime->m_windows;
            for (auto window : windows) {
                if (!window)
                    continue;
                // Finishing a gesture can start a worker. Until it publishes there
                // is no stable checkpoint to approve, even for a previously clean editor.
                if (!window->preparePendingEdits() || !lifetime || !window) {
                    accepted = false;
                    break;
                }
                if (window->dirty() && approved->value(window) != window->contentCheckpoint()) {
                    pending = window;
                    break;
                }
            }
        }
        if (!accepted || !lifetime || !pending) {
            if (lifetime)
                lifetime->m_reviewPending = false;
            auto complete = done;
            *continuation = {};
            complete(accepted && lifetime);
            return;
        }
        pending->confirmDiscard([pending, approved, continuation](bool accepted) {
            if (accepted && pending)
                approved->insert(pending, pending->contentCheckpoint());
            auto next = *continuation;
            next(accepted);
        });
    };
    auto first = *advance;
    first(true);
}
bool ImageEditingWindowCoordinator::hasUnsavedChanges() const {
    return std::any_of(m_windows.cbegin(), m_windows.cend(),
                       [](const auto& window) { return window && window->dirty(); });
}
bool ImageEditingWindowCoordinator::prepareForUpdateHandoff() {
    Q_ASSERT(QThread::currentThread() == thread());
    if (m_handoffPreparing || m_reviewPending || m_fileImports.active())
        return false;
    const QPointer<ImageEditingWindowCoordinator> lifetime(this);
    m_handoffPreparing = true;
    const auto preparing = qScopeGuard([lifetime] {
        if (lifetime)
            lifetime->m_handoffPreparing = false;
    });
    const auto revision = m_windowRevision;
    const auto windows = m_windows;
    for (auto window : windows) {
        if (!window)
            return false;
        const bool prepared = window->preparePendingEdits(true);
        if (!lifetime || !window || !prepared)
            return false;
        if (m_windowRevision != revision || m_reviewPending || window->dirty())
            return false;
    }
    return m_windowRevision == revision && !m_reviewPending && !m_fileImports.active() &&
           !hasUnsavedChanges();
}
void ImageEditingWindowCoordinator::shutdown() {
    m_fileImports.cancel();
    const auto windows = std::exchange(m_windows, {});
    if (!windows.isEmpty())
        ++m_windowRevision;
    for (auto window : windows) {
        if (!window)
            continue;
        window->shutdown();
        if (window)
            window->deleteLater();
    }
}
bool ImageEditingWindowCoordinator::eventFilter(QObject* object, QEvent* event) {
    if (object == qApp && event->type() == QEvent::Quit && !m_quitApproved) {
        if (!m_quitPending) {
            m_quitPending = true;
            QTimer::singleShot(0, this, [this] {
                const QPointer<ImageEditingWindowCoordinator> lifetime(this);
                confirmShutdown([lifetime](bool accepted) {
                    if (!lifetime)
                        return;
                    lifetime->m_quitPending = false;
                    if (accepted) {
                        lifetime->m_quitApproved = true;
                        QCoreApplication::quit();
                    }
                });
            });
        }
        return true;
    }
    return QObject::eventFilter(object, event);
}
} // namespace snow_shot::presentation
