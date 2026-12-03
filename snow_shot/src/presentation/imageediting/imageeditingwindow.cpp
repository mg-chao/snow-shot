// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/imageeditingwindow.h"
#include "snow_shot/presentation/components/windowconfirmation.h"
#include "snow_shot/shortcuts/annotationoptionshortcut.h"
#include "snow_shot/presentation/screenshotpinnedrenderpreparation.h"
#include "snow_shot/presentation/canvasdrawingpreferences.h"
#include "imageeditingexportcontroller.h"
#include "snow_draw_engine_qt/snow_canvas_image.h"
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
#include "snow_shot/presentation/pinnedgeometry.h"
#include "snow_shot/presentation/screenshottoolpalettehost.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "snow_shot/presentation/screenshotmessageservice.h"
#include "snow_shot/presentation/screenshotautofiltercontroller.h"
#include "snow_shot/presentation/canvashistoryshortcuts.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "widgets/modal.h"
#include "widgets/message.h"
#include "icon_renderer.h"
#include "widgets/button.h"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QCursor>
#include <QMimeData>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QPainter>
#include <QScreen>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QThread>
#include <QStackedLayout>
#include <QTextDocument>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QDataStream>
#include <QCryptographicHash>
#include <algorithm>
#include <limits>
#include <utility>

namespace snow_shot::presentation {
using adqt::widgets::AdButton;
using adqt::widgets::AdMessage;
using adqt::widgets::AdMessageHandle;
using adqt::widgets::AdMessageService;
using adqt::widgets::AdModal;
using Session = ScreenshotRecognitionSessionController;
using Tool = ScreenshotToolPalette::Tool;
using ExportOperation = ImageEditingExportController::Operation;
namespace {
const char* selectedFileErrorSource(platform::SelectedFileError error) {
    switch (error) {
    case platform::SelectedFileError::PermissionDenied:
        return QT_TRANSLATE_NOOP("ImageEditingWindow",
                                 "Allow Snow Shot to access Finder in System Settings > Privacy & "
                                 "Security > Automation, then try again");
    case platform::SelectedFileError::Timeout:
        return QT_TRANSLATE_NOOP("ImageEditingWindow",
                                 "The file manager took too long to return the selected files. "
                                 "Please try again");
    case platform::SelectedFileError::Unavailable:
        return QT_TRANSLATE_NOOP("ImageEditingWindow",
                                 "The file manager is unavailable. Open it and try again");
    case platform::SelectedFileError::QueryFailed:
    case platform::SelectedFileError::None:
        return QT_TRANSLATE_NOOP("ImageEditingWindow",
                                 "Could not read the selected image files. Please try again");
    }
    return nullptr;
}

QStringList imageFilePaths(const QStringList& paths,
                           const ScreenshotClipboardContentReader::CancellationCheck& cancelled) {
    QStringList images;
    const auto extensions = ScreenshotClipboardContentReader::supportedImageFileExtensions();
    for (const auto& path : paths) {
        if (extensions.contains(QFileInfo(path).suffix().toLower()))
            images.append(path);
    }
    QStringList result;
    for (const auto& file : ScreenshotClipboardContentReader::snapshotLocalFiles(
             images, cancelled, ScreenshotClipboardContentReader::FilePurpose::ImageImport))
        result.append(file.absolutePath);
    return result;
}

QString imageFileFilter() {
    QStringList patterns;
    for (const auto& suffix : ScreenshotClipboardContentReader::supportedImageFileExtensions())
        patterns.append(QStringLiteral("*.") + suffix);
    return ImageEditingWindow::tr("Images") + QStringLiteral(" (%1)").arg(patterns.join(u' '));
}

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
    auto options = screenshotDrawingToolbarOptions();
    options.moveToolPresentation = ScreenshotToolPalette::MoveToolPresentation::Pan;
    options.showImageEditingStripTools = true;
    options.showAirDropButton = true;
    options.actions = ScreenshotToolPalette::CopyAction | ScreenshotToolPalette::PinAction;
    options.copyButtonWithNeutralIcon = false;
    options.separatorBeforeConfirm = false;
    options.showDrawingModeShortcutOnConfirm = false;
    return options;
}
struct EditingFileImport {
    ImageEditingSource source;
    std::shared_ptr<ImageStitchingImportReservation> reservation;
    bool rejected = false;
};

ScreenshotExportCoordinator::Work readEditingFile(QString path,
                                                  const std::shared_ptr<EditingFileImport>& file) {
    return [path = std::move(path), file](const auto& cancellation) {
        const auto cancelled = [&cancellation] { return cancellation.isCancellationRequested(); };
        file->source.originalFileName = QFileInfo(path).fileName();
        file->reservation = reserveImageStitchingImport(0);
        file->rejected = !file->reservation;
        const auto files = ScreenshotClipboardContentReader::snapshotLocalFiles(
            {path}, cancelled, ScreenshotClipboardContentReader::FilePurpose::ImageImport);
        if (!file->rejected && !files.isEmpty()) {
            file->source.image = ScreenshotClipboardContentReader::decodeImageFile(
                files.first(), cancelled, [file](qint64 bytes) {
                    if (!file->reservation->resize(bytes)) {
                        file->rejected = true;
                        return false;
                    }
                    return true;
                });
            if (!file->source.image.isNull()) {
                const auto bytes = imageStitchingImageImportBytes(file->source.image.size());
                file->rejected =
                    bytes == 0 ||
                    !file->reservation->resize(std::max(bytes, file->source.image.sizeInBytes()));
                if (file->rejected)
                    file->source.image = {};
            }
        }
        file->source.pixelSize = file->source.image.size();
        file->source.canvasRect = QRectF(QPointF(), QSizeF(file->source.pixelSize));
        file->source.flattened = true;
        return ScreenshotExportTaskResult{};
    };
}
} // namespace

struct ImageEditingWindow::Impl {
    ImageEditingWindow& q;
    ImageEditingServices services;
    ImageEditingDocument document;
    AdModal* modal;
    PreviewSurface* surface;
    ImageEditingCanvas* canvas;
    components::CanvasActionToolbar* zoomToolbar;
    QStackedLayout* stack;
    components::ImageDropSurface* emptyState;
    components::ImageDropSurface* dropHint;
    AdButton* addImages;
    QPointer<QFileDialog> fileDialog;
    bool choosingFiles = false;
    ScreenshotFloatingToolPaletteWindow* floating;
    QPointer<QWidget> editorWindow;
    ScreenshotToolPaletteHost* host;
    ScreenshotToolPalette* palette;
    AdButton *fit, *actual;
    QPointer<AdMessageHandle> statusMessage;
    WindowShortcutManager shortcuts;
    QVector<WindowShortcutManager::BindingHandle> commandBindings;
    ScreenshotAutoFilterController* autoFilter;
    ScreenshotRecognitionWindow* recognitionView = nullptr;
    bool recognitionVisible = false;
    QPointer<Session> session;
    struct RecognitionState {
        QPointer<Session> controller;
        QHash<QString, QByteArray> saved;
    };
    QHash<quint64, RecognitionState> sessions;
    QPointer<AdModal> confirmation;
    ScreenshotExportJobHandle loadJob, stripJob;
    std::shared_ptr<ScreenshotExportArtifact> loadArtifact;
    ImageEditingExportController exporter;
    WheelStepAccumulator angleWheelSteps;
    QPoint toolbarOffset;
    bool manuallyPlaced = false;
    bool placingToolbar = false, draggingToolbar = false;
    bool windowInteractionActive = false;
    bool loading = false, stripBusy = false, closing = false;
    bool translateWhenReady = false;
    ScreenshotRecognitionResults initialRecognition;
    std::unique_ptr<ScreenshotCanvasColorSamplingSession> colorSampling;
    std::shared_ptr<ScreenshotExportArtifact> colorArtifact;
    QImage colorImage;
    quint64 colorGeneration = 0;
    quint64 loadGeneration = 0;
    quint64 stripJobGeneration = 0;
    enum class Notice { None, Loading, LoadError, Exporting, Exported };
    Notice notice = Notice::None;
    const char* errorSource = nullptr;

    Impl(ImageEditingWindow& owner, ImageEditingServices service)
        : q(owner), services(std::move(service)), document(&q), modal(new AdModal(&q)),
          surface(new PreviewSurface(document)), canvas(new ImageEditingCanvas(document, surface)),
          zoomToolbar(new components::CanvasActionToolbar(canvas)),
          stack(new QStackedLayout(surface)),
          floating(new ScreenshotFloatingToolPaletteWindow(editorOptions())),
          host(floating->paletteHost()), palette(host->palette()),
          fit(zoomToolbar->addAction(icons::custom::outlined::FitToWindow(), "imageEditingFit")),
          actual(zoomToolbar->addAction(icons::custom::outlined::ActualSize(),
                                        "imageEditingActualSize")),
          shortcuts(&q), autoFilter(new ScreenshotAutoFilterController(
                             [this] { return document.bounds(); },
                             [this](auto done) { done(document.image()); }, &q)),
          exporter(services.printing, &q, services.pin, services.airDrop) {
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
        zoomToolbar->setObjectName(QStringLiteral("imageEditingCanvasToolbar"));
        auto* overlay = new QVBoxLayout(canvas);
        overlay->setContentsMargins(16, 16, 16, 16);
        overlay->addStretch(1);
        overlay->addWidget(zoomToolbar, 0, Qt::AlignHCenter);
        floating->setObjectName(QStringLiteral("imageEditingToolbar"));
        floating->installEventFilter(&q);
        modal->setObjectName(QStringLiteral("imageEditingModal"));
        modal->setMode(AdModal::Mode::Window);
        modal->setCentered(true);
        modal->setWindowModeDetached(true);
        modal->setWindowModality(Qt::NonModal);
        modal->setWindowResizable(true);
        modal->setWindowTaskbarVisible(true);
        modal->setWindowMinimizeButtonVisible(true);
        modal->setWindowMaximizeButtonVisible(true);
        modal->setWindowAlwaysOnTopButtonVisible(true);
        modal->setWindowAlwaysOnTop(true);
        modal->setWindowIcon(adqt::icons::makeIcon(icons::custom::app::ApplicationIcon()));
        modal->setFooterVisible(false);
        modal->setCloseOnEscape(false);
        modal->setClosePolicy(AdModal::ClosePolicy::Manual);
        modal->setCloseOnMaskClick(false);
        modal->setContentWidget(surface);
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
            [this] { return document.runtime().serializeSelectedDrawTemplate(); },
            [this](const QByteArray& data) { canvas->insertDrawTemplate(data, canvas->center()); });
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
        QObject::connect(&document, &ImageEditingDocument::changed, &q, [this] {
            pruneRecognitionSessions();
            syncPalette();
        });
        QObject::connect(&document, &ImageEditingDocument::baseImageChanged, &q, [this] {
            const QPointer<ImageEditingWindow> lifetime(&q);
            if (stripJob.isValid())
                cancelStripJob();
            if (!lifetime)
                return;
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
                if (session == previous)
                    session = nullptr;
            }
            autoFilter->resetSession();
            if (!lifetime)
                return;
            syncAvailability();
        });
        autoFilter->attachCanvas(canvas);
        QObject::connect(autoFilter, &ScreenshotAutoFilterController::availabilityChanged, palette,
                         &ScreenshotToolPalette::setAutoFilterAvailable);
        QObject::connect(palette, &ScreenshotToolPalette::autoFilterCategoryRequested, autoFilter,
                         &ScreenshotAutoFilterController::fillCategory);
        QObject::connect(autoFilter, &ScreenshotAutoFilterController::detectionFailed, &q,
                         [this](const QString& error) { message(error); });
        QObject::connect(canvas, &SnowCanvasWidget::angleAdjustmentTargetChanged, &q,
                         [this] { angleWheelSteps.reset(); });
        canvas->styleWheel = [this](const QWheelEvent& event) {
            return handleScreenshotStyleWheel(*palette, *canvas, event, angleWheelSteps);
        };
        canvas->historyRequested = [this](bool redo) { return undo(redo); };
        canvas->stripRequested = [this](auto strip, QPoint sample) { editStrip(strip, sample); };
        canvas->viewportChanged = [this] { syncRecognitionGeometry(); };
        QObject::connect(palette, &ScreenshotToolPalette::undoRequested, &q,
                         [this] { undo(false); });
        QObject::connect(palette, &ScreenshotToolPalette::redoRequested, &q,
                         [this] { undo(true); });
        new CanvasHistoryShortcuts(
            shortcuts, &q,
            [this](const auto&) {
                return !document.image().isNull() && !loading && !stripBusy &&
                       !canvas->hasActiveTextEditing() &&
                       !(colorSampling && colorSampling->active());
            },
            [this](const QString& action) {
                undo(action == QStringLiteral("redo"));
                return true;
            });
        WindowShortcutManager::Binding cancelStrip;
        cancelStrip.id = QStringLiteral("image-editing.cancel-strip");
        cancelStrip.keyCombinations = {QKeyCombination(Qt::Key_Escape)};
        cancelStrip.priority = WindowShortcutManager::StandardPriority::WindowCommand;
        cancelStrip.canActivate = [this](const auto&) { return canvas->stripDragActive(); };
        cancelStrip.activate = [this](const auto&) { return canvas->cancelStripDrag(); };
        static_cast<void>(shortcuts.addBinding(&q, std::move(cancelStrip)));
        bindCanvasDrawingPreferences(document.runtime(), q);
        reloadShortcuts();
        auto& storage = storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            QObject::connect(
                &storage.configuration(), &storage::ConfigurationStore::valueChanged, &q,
                [this](const QString& key, const QJsonValue&) {
                    if (key == QStringLiteral("pin_to_screen/action_tools_layout")) {
                        palette->setActionToolsLayout(storage::ScreenshotToolbarSettings().layout(
                            storage::ScreenshotToolbarLayoutKind::PinnedActionTools));
                        placeToolbar();
                    } else if (key == QStringLiteral("screenshot_toolbar/layout")) {
                        palette->setToolbarLayout(storage::ScreenshotToolbarSettings().layout(
                            storage::ScreenshotToolbarLayoutKind::DrawingTools));
                        placeToolbar();
                    } else if (key == QStringLiteral("screenshot_ui/toolbar_size")) {
                        // The floating window commits its scale before this owner callback.
                        // Reanchor after that commit, rather than its intermediate host layout.
                        placeToolbar();
                    } else if (key.startsWith(QStringLiteral("drawing_shortcuts/")) ||
                               key.startsWith(QStringLiteral("screenshot_shortcuts/"))) {
                        reloadShortcuts();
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
#ifdef Q_OS_MACOS
        QObject::connect(palette, &ScreenshotToolPalette::airDropRequested, &q,
                         [this] { exportContent(ExportOperation::AirDrop); });
#endif
        WindowShortcutManager::Binding paste;
        paste.id = QStringLiteral("imageEditingPaste");
        for (const auto& sequence : QKeySequence::keyBindings(QKeySequence::Paste)) {
            if (sequence.count() == 1)
                paste.keyCombinations.append(sequence[0]);
        }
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
        return modal->isOpen() && !closing && !loading && !choosingFiles && !stripBusy &&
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
    void reloadShortcuts() {
        for (const auto handle : commandBindings)
            static_cast<void>(shortcuts.removeBinding(handle));
        commandBindings.clear();
        const auto registerBindings = [this](const auto& settings, bool drawing) {
            for (auto it = settings.cbegin(); it != settings.cend(); ++it) {
                if (!drawing &&
                    !QStringList{
                        QStringLiteral("table_recognition"), QStringLiteral("qr_code_recognition"),
                        QStringLiteral("text_recognition"), QStringLiteral("text_recognition_copy"),
                        QStringLiteral("text_translation"), QStringLiteral("copy_to_clipboard"),
                        QStringLiteral("save_as_file"), QStringLiteral("quick_save"),
                        QStringLiteral("print"), QStringLiteral("upload_to_cloud"),
                        QStringLiteral("move_tool"), QStringLiteral("pin_to_screen")}
                         .contains(it.key()))
                    continue;
                WindowShortcutManager::Binding binding;
                binding.id = (drawing ? QStringLiteral("image-editing.drawing.")
                                      : QStringLiteral("image-editing.action.")) +
                             it.key();
                binding.shortcutBindings = it.value();
                binding.priority =
                    drawing ? WindowShortcutManager::StandardPriority::DrawingShortcut
                            : WindowShortcutManager::StandardPriority::ScreenshotShortcut;
                binding.canActivate = [this, id = it.key(), drawing](const auto& context) {
                    if (document.image().isNull() || loading || stripBusy || closing ||
                        (colorSampling && colorSampling->active()) ||
                        WindowShortcutManager::focusAcceptsTextInput(context.focusWidget) ||
                        canvas->hasActiveTextEditing())
                        return false;
                    if (id == snow_shot::shortcuts::kCycleAnnotationToolOptions &&
                        WindowShortcutManager::inputTargetsPopup(context))
                        return false;
                    return drawing ? palette->canActivateDrawingShortcut(id)
                                   : palette->canActivateScreenshotShortcut(id);
                };
                binding.activate = [this, id = it.key(), drawing](const auto&) {
                    if (id == QStringLiteral("text_recognition_copy")) {
                        activate(Session::Mode::Text, false,
                                 ScreenshotClipboardService::reservePublication(
                                     QApplication::clipboard()));
                        return true;
                    }
                    return drawing ? palette->activateDrawingShortcut(id)
                                   : palette->activateScreenshotShortcut(id);
                };
                commandBindings.append(shortcuts.addBinding(&q, std::move(binding)));
            }
        };
        registerBindings(storage::DrawingShortcutSettings().allShortcuts(), true);
        registerBindings(storage::ScreenshotShortcutSettings().allShortcuts(), false);
    }
    void cancelColorSampling() {
        ++colorGeneration;
        if (colorArtifact)
            colorArtifact->cancel();
        colorArtifact.reset();
        colorImage = {};
        if (colorSampling)
            colorSampling->end();
        canvas->setCursor(canvas->mode() == ImageEditingCanvas::Mode::Pan ? Qt::OpenHandCursor
                                                                          : Qt::CrossCursor);
    }
    void beginColorSampling(adqt::widgets::AdColorPicker* picker) {
        if (!picker || loading || stripBusy)
            return;
        cancelColorSampling();
        if (!colorSampling)
            colorSampling = std::make_unique<ScreenshotCanvasColorSamplingSession>(q);
        colorSampling->begin(picker, [this] { cancelColorSampling(); });
        canvas->setCursor(ScreenshotCanvasColorSamplerWindow::samplingCursor());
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
        const QPointF point = document.imagePixelAt(
            canvas->canvasToViewTransform().inverted().map(mouse->position()));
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
    void showNotice(Notice value) {
        switch (value) {
        case Notice::Loading:
            message(ImageEditingWindow::tr("Loading image…"), AdMessage::Type::Loading);
            break;
        case Notice::LoadError:
            message(ImageEditingWindow::tr("The image could not be loaded"));
            break;
        case Notice::Exporting:
            message(ImageEditingWindow::tr("Exporting…"), AdMessage::Type::Loading);
            break;
        case Notice::Exported:
            message(ImageEditingWindow::tr("Export completed"), AdMessage::Type::Success);
            break;
        case Notice::None:
            message({});
            break;
        }
        notice = value;
    }
    void retranslate() {
        modal->setWindowTitle(ImageEditingWindow::tr("Image editing"));
        floating->setWindowTitle(modal->windowTitle());
        fit->setToolTip(ImageEditingWindow::tr("Fit image to window"));
        fit->setAccessibleName(fit->toolTip());
        actual->setToolTip(ImageEditingWindow::tr("View at actual size (100%)"));
        actual->setAccessibleName(actual->toolTip());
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
        if (notice != Notice::None)
            showNotice(notice);
        else if (errorSource)
            sourceError(errorSource);
        if (confirmation)
            translateConfirmation();
        placeToolbar();
    }
    void message(QString text, AdMessage::Type type = AdMessage::Type::Error) {
        notice = Notice::None;
        errorSource = nullptr;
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
    void sourceError(const char* source) {
        message(QCoreApplication::translate("ImageEditingWindow", source));
        errorSource = source;
    }
    void cancelLoading() {
        loadJob.cancel();
        if (loadArtifact)
            loadArtifact->cancel();
        loadArtifact.reset();
    }
    void setLoading(bool value) {
        loading = value;
        if (loading) {
            cancelStripJob();
            canvas->cancelStripDrag();
        }
        dropHint->hide();
        surface->setEnabled(!loading);
        floating->setEnabled(!loading && !stripBusy);
        // Keep the preview in the modal layout so loading never changes its geometry.
        if (loading) {
            show();
            showNotice(Notice::Loading);
        } else {
            showNotice(Notice::None);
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
        const auto bounds = screen ? screen->geometry() : frame;
        floating->setPlacementContext(screen, bounds,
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
            const auto placement = ScreenshotGeometryMapper::anchoredToolbarPlacement(
                QPoint(frame.right() + 1, frame.bottom() + 1),
                QPoint(frame.right() + 1, frame.top()), geometry.bottom, geometry.top, bounds, 4);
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
        if (!modal->isOpen()) {
            auto* screen = QGuiApplication::screenAt(QCursor::pos());
            if (!screen)
                screen = QGuiApplication::primaryScreen();
            if (screen) {
                modal->setWindowScreen(screen);
                const auto available = screen->availableGeometry().size() - QSize(40, 40);
                modal->setWindowPreferredSize(QSize(1200, 800).boundedTo(available));
                modal->setWindowMinimumSize(QSize(900, 600).boundedTo(available));
            }
        }
        modal->present();
        if (editorWindow != surface->window()) {
            if (editorWindow)
                editorWindow->removeEventFilter(&q);
            editorWindow = surface->window();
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
    void syncAvailability() {
        const auto providers =
            services.providers ? services.providers() : ScreenshotPinnedRecognitionProviders{};
        const auto cached = session                     ? session->cachedRecognitionResults()
                            : document.baseState() == 0 ? initialRecognition
                                                        : ScreenshotRecognitionResults{};
        const bool sized = screenshotOcrImageWithinPixelLimit(document.image().size());
        const auto textSession = sessions.value(document.baseState()).controller;
        palette->setOcrEnabled((sized && providers.recognition) || cached.text.has_value() ||
                               (textSession && textSession->hasTextResult()));
        palette->setTableEnabled((sized && providers.tableRecognition) ||
                                 !cached.tableEntries.isEmpty() || cached.table.has_value());
        palette->setQrEnabled((sized && providers.qrRecognition) || cached.qr.has_value());
        palette->setLatexState((sized && providers.tableRecognition) ||
                                   !cached.latexEntries.isEmpty() || cached.latex.has_value(),
                               session && session->busy(Session::Mode::Latex));
        palette->setImageConversionEnabled((sized && providers.tableRecognition) ||
                                           !cached.conversions.isEmpty());
    }
    void syncPalette() {
        if (session && session->active())
            return;
        palette->setHistoryState({document.runtime().canUndo(), document.runtime().canRedo()});
        palette->setStyleToolbarState(canvas->canvasStyleToolbarState());
        palette->setWatermarkConfig(canvas->canvasWatermarkConfig());
        palette->setSpotlightConfig(canvas->canvasSpotlightConfig());
    }
    void drawing(ImageEditingCanvas::Mode mode) {
        if (loading || stripBusy || document.image().isNull())
            return;
        angleWheelSteps.reset();
        cancelColorSampling();
        if (session)
            session->deactivate();
        translateWhenReady = false;
        stack->setCurrentWidget(canvas);
        static_cast<void>(canvas->resetEditingStatePreservingTool());
        canvas->setMode(mode);
        palette->setImageEditingMode(mode);
        fit->setEnabled(true);
        actual->setEnabled(true);
        if (mode == ImageEditingCanvas::Mode::Pan)
            host->setActiveTool(Tool::Move);
        else if (mode != ImageEditingCanvas::Mode::Draw)
            host->clearActiveTool();
        canvas->setFocus();
        syncAvailability();
        syncPalette();
        placeToolbar();
    }
    void setStripBusy(bool busy) {
        stripBusy = busy;
        canvas->setEnabled(!busy);
        floating->setEnabled(!busy && !loading);
    }
    void cancelStripJob() {
        ++stripJobGeneration;
        stripJob.cancel();
        stripJob = {};
        if (stripBusy && !closing)
            setStripBusy(false);
    }
    bool submitStripJob(ScreenshotExportCoordinator::Work work,
                        std::function<SnowCanvasStripResult()> apply, qint64 workingBytes) {
        const auto generation = ++stripJobGeneration;
        const QPointer<ImageEditingWindow> guard(&q);
        setStripBusy(true);
        if (!guard || closing || generation != stripJobGeneration)
            return false;
        stripJob = ScreenshotExportCoordinator::shared().submit(
            &q, ScreenshotExportCoordinator::Priority::Foreground, std::move(work),
            [this, generation, apply = std::move(apply)](const auto& result) {
                if (closing || generation != stripJobGeneration)
                    return;
                const QPointer<ImageEditingWindow> lifetime(&q);
                stripJob = {};
                const auto applied = result.succeeded() ? apply() : SnowCanvasStripResult::Failed;
                if (!lifetime || closing || generation != stripJobGeneration)
                    return;
                setStripBusy(false);
                if (lifetime && applied != SnowCanvasStripResult::Applied &&
                    result.failureStage != ScreenshotExportFailureStage::Cancelled)
                    showStripError(applied);
            },
            workingBytes);
        if (stripJob.isValid())
            return true;
        setStripBusy(false);
        if (guard)
            showStripError();
        return false;
    }
    void showStripError(SnowCanvasStripResult result = SnowCanvasStripResult::Failed) {
        if (result == SnowCanvasStripResult::IntersectsFilter) {
            sourceError(
                QT_TRANSLATE_NOOP("ImageEditingWindow",
                                  "Choose a strip that does not cross a pen or rotated filter"));
            return;
        }
        sourceError(QT_TRANSLATE_NOOP("ImageEditingWindow", "The strip edit could not be applied"));
    }
    void editStrip(ImageEditingStrip strip, QPoint sample) {
        if (stripBusy || loading || closing || !strip.canApply(document.image().size()))
            return;
        auto result = std::make_shared<ImageEditingDocument::PreparedStrip>();
        const qint64 bytes = document.image().sizeInBytes();
        const qint64 estimate =
            strip.expands() ? bytes + std::min(bytes, std::numeric_limits<qint64>::max() - bytes)
                            : bytes;
        submitStripJob(
            [request = document.stripRequest(strip, sample), result](const auto& cancel) {
                *result = ImageEditingDocument::prepareStrip(
                    request, [&cancel] { return cancel.isCancellationRequested(); });
                return ScreenshotExportTaskResult{};
            },
            [this, result] { return document.applyStrip(std::move(*result)); }, estimate);
    }
    bool undo(bool redo) {
        if (stripBusy || loading || closing)
            return false;
        canvas->cancelStripDrag();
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
        auto transition = document.historyTransition(redo);
        if (transition.state == transition.nextState) {
            const bool applied = document.applyHistoryTransition(std::move(transition));
            if (lifetime)
                syncPalette();
            return applied;
        }
        const qint64 bytes = transition.sourceImage.sizeInBytes();
        const qint64 extra = redo ? (transition.delta.strip.expands() ? bytes : 0)
                                  : transition.delta.removed.sizeInBytes();
        const qint64 estimate = bytes + std::min(extra, std::numeric_limits<qint64>::max() - bytes);
        auto result =
            std::make_shared<ImageEditingDocument::HistoryTransition>(std::move(transition));
        return submitStripJob(
            [result](const auto& cancel) {
                ImageEditingDocument::prepareHistoryTransition(
                    *result, [&cancel] { return cancel.isCancellationRequested(); });
                return ScreenshotExportTaskResult{};
            },
            [this, result] {
                return document.applyHistoryTransition(std::move(*result))
                           ? SnowCanvasStripResult::Applied
                           : SnowCanvasStripResult::Failed;
            },
            estimate);
    }
    void bindRecognition();
    void activate(Session::Mode mode, bool translate = false,
                  ScreenshotClipboardService::PublicationId copySourceOnReady = 0);
    Session* ensureSession();
    void pruneRecognitionSessions(bool replaceDocument = false) {
        for (auto it = sessions.begin(); it != sessions.end();) {
            if (!replaceDocument && it->controller && document.retainsBaseHistoryState(it.key())) {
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
    const auto bounds = canvas->canvasToViewTransform().inverted().mapRect(QRectF(viewport));
    static_cast<void>(recognitionView->updateSelectionGeometry(viewport, bounds));
}

void ImageEditingWindow::Impl::syncRecognitionDisplay() {
    const bool showImage = showsRecognitionImage();
    const bool showFiltered = showImage && !session->showOriginalImage();
    canvas->setRecognitionDisplay(recognitionVisible, !recognitionVisible || showImage,
                                  showFiltered);
    zoomToolbar->setVisible(!recognitionVisible || showImage);
    if (showImage)
        zoomToolbar->raise();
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
            return widget && (widget->window() == floating || widget == zoomToolbar ||
                              zoomToolbar->isAncestorOf(widget));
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
        canvas->canvasToViewTransform().inverted().mapRect(QRectF(config.geometry));
    config.transientOwner = surface->window();
    static_cast<void>(recognitionView->present(config));
    return recognitionView;
}

Session* ImageEditingWindow::Impl::ensureSession() {
    const auto providers =
        services.providers ? services.providers() : ScreenshotPinnedRecognitionProviders{};
    if (!session)
        session = sessions.value(document.baseState()).controller;
    if (session) {
        session->setTarget(
            {QStringLiteral("image-editing:%1:%2").arg(quintptr(&q)).arg(document.baseState()),
             document.image(), document.bounds()});
        session->setProviders(providers.recognition, providers.qrRecognition,
                              providers.tableRecognition);
        return session;
    }
    ScreenshotRecognitionSessionActions actions;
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
                                         bounds.isValid() ? bounds : document.bounds());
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
    actions.setTextEditingState = [this](bool available, bool editing, bool undo, bool redo) {
        palette->setTextEditingState(available, editing, undo, redo);
        palette->setOriginalImageToggleEnabled(available);
    };
    actions.setTextTranslationState = [this](bool a, bool b, bool c, bool d, bool e, bool f,
                                             bool g) {
        palette->setTextTranslationState(a, b, c, d, e, f, g);
    };
    actions.setTableEditingState = [this](bool a, bool b, bool c, bool d, bool e, bool f) {
        palette->setTableEditingState(a, b, c, d, e, f);
    };
    actions.setLatexEditingState = [this](bool a, bool b, bool c) {
        palette->setLatexEditingState(a, b, c);
    };
    actions.setBusyState = [this](bool a, bool b, bool c) {
        palette->setOcrBusy(a);
        palette->setTableBusy(b);
        palette->setQrBusy(c);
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
    actions.setTextTransformState = [this](const QString& a, const QString& b) {
        palette->setTextTransformSelections(a, b);
    };
    actions.setTextTargetLanguage = [this](const QString& text) {
        palette->setTextTargetLanguage(text);
    };
    actions.setTextTranslationServices = [this](const QVector<SnowShotChatModel>& models,
                                                const QString& selection, bool modelsLoading) {
        palette->setTextTranslationServices(models, selection, modelsLoading);
    };
    actions.setShowOriginalImage = [this](bool show) {
        palette->setShowOriginalImage(show);
        syncRecognitionDisplay();
    };
    actions.renderTranslationImage = [this] {
        if (!recognitionView)
            return QImage{};
        auto snapshot = recognitionView->imageSnapshot(
            document.image(), document.bounds(), canvas->recognitionBackground(),
            canvas->recognitionBackgroundRect(), ScreenshotResultStyle{}, true);
        return snapshot ? renderScreenshotRecognitionImage(*snapshot) : QImage{};
    };
    actions.setConversionState = [this](bool active, bool busy, auto format) {
        palette->setImageConversionBusy(
            active && busy && format == SnowShotImageConversionFormat::Markdown,
            active && busy && format == SnowShotImageConversionFormat::Html);
    };
    actions.setRecognitionModelState = [this](int mode, const auto& state) {
        const auto tool = mode == int(Session::Mode::Document) ? Tool::Document
                          : mode == int(Session::Mode::Table)  ? Tool::Table
                          : mode == int(Session::Mode::Latex)  ? Tool::Latex
                          : mode == int(Session::Mode::Html)   ? Tool::Html
                                                               : Tool::Markdown;
        palette->setRecognitionModelState(tool, state);
    };
    session = new Session(providers.recognition, providers.qrRecognition,
                          providers.tableRecognition, std::move(actions), &q);
    *owner = session;
    session->setIndependentEditing(true);
    session->setTarget(
        {QStringLiteral("image-editing:%1:%2").arg(quintptr(&q)).arg(document.baseState()),
         document.image(), document.bounds()});
    if (document.baseState() == 0) {
        auto seed = initialRecognition;
        seed.key =
            QStringLiteral("image-editing:%1:%2").arg(quintptr(&q)).arg(document.baseState());
        session->seedRecognitionResults(std::move(seed));
    }
    auto* created = session.data();
    sessions.insert(document.baseState(), {created, created->contentCheckpoints()});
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
    if (loading || stripBusy || document.image().isNull())
        return;
    const QPointer<ImageEditingWindow> lifetime(&q);
    cancelColorSampling();
    if (!lifetime)
        return;
    static_cast<void>(canvas->resetEditingStatePreservingTool());
    if (!lifetime)
        return;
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
    palette->setImageEditingMode(ImageEditingMode::Pan);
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
        const bool openEditor = !current->editing() || current->translating();
        if (current->editing() || current->translating())
            current->endTextEditing();
        if (lifetime && current && current == session && openEditor)
            current->beginTextEditing();
        if (lifetime && current && current == session)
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
            current->endTextEditing();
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
    palette->setOriginalImageToggleEnabled(false);
}

bool ImageEditingWindow::Impl::exportContent(ExportOperation operation,
                                             ScreenshotRecognitionCopy intent) {
    if (loading || stripBusy || !exporter.canStart(operation) || closing ||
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
    if (!q.preparePendingEdits() ||
        (copying && !ScreenshotClipboardService::publicationCurrent(copyOptions.publication)))
        return false;

    const QPointer<Session> recognition =
        operation != ExportOperation::Pin && session && session->active() ? session : nullptr;
    const QString contentKey = recognition ? recognition->activeContentKey() : QString{};
    const auto state = document.baseState();
    const auto finish = [this, lifetime, operation, recognition, contentKey,
                         state](const QByteArray& checkpoint, bool recognitionContent, bool success,
                                QString error) {
        if (!lifetime || closing)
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
                showNotice(Notice::Exported);
            else if (!error.isEmpty())
                message(std::move(error));
            else if (notice == Notice::Exporting)
                message({});
        }
        if (lifetime && !closing)
            emit q.exportFinished(success);
    };
    const auto completion = [finish](QByteArray checkpoint, bool recognitionContent) {
        return [finish, checkpoint = std::move(checkpoint), recognitionContent](bool success,
                                                                                QString error) {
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
                showNotice(Notice::Exporting);
            if (!lifetime || closing ||
                !ScreenshotClipboardService::publicationCurrent(copyOptions.publication))
                return false;
            return exporter.startCopy(std::move(content), copyOptions, surface->window(),
                                      std::move(done));
        };
        if (!recognition) {
            QString error;
            auto source = document.exportSource(&error);
            if (source.isValid())
                return publish(std::move(source), completion(document.checkpoint(), false));
            finish({}, false, false, error);
            return false;
        }
        // Copying a preview can publish just one selection of a larger editable result.
        auto checkpoint = std::make_shared<QByteArray>(intent == ScreenshotRecognitionCopy::Result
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
        return publish(std::move(prepare), [finish, checkpoint](bool success, QString error) {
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
                finish({}, true, false, ScreenshotRecognitionFileExport::noResultMessage());
                return false;
            }
#endif
            checkpoint = recognitionCheckpoint(recognition);
            content = std::move(*snapshot);
            recognitionContent = true;
        }
    }
    if (!recognitionContent) {
        auto snapshot = recognition
                            ? recognition->imageExportSnapshot(document.image(), document.bounds(),
                                                               canvas->recognitionBackground(),
                                                               canvas->recognitionBackgroundRect())
                            : std::nullopt;
        if (snapshot) {
            content = ScreenshotExportSource::fromRecognitionImage(std::move(*snapshot));
        } else {
            QString error;
            auto source = document.exportSource(&error);
            if (!source.isValid()) {
                finish({}, false, false, error);
                return false;
            }
            checkpoint = document.checkpoint();
            content = std::move(source);
        }
    }
    showNotice(Notice::Exporting);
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
    if (d.closing || !d.document.image().isNull())
        return;
    ++d.loadGeneration;
    d.cancelLoading();
    d.errorSource = nullptr;
    d.setLoading(false);
    d.stack->setCurrentWidget(d.emptyState);
    d.show();
}
void ImageEditingWindow::openFiles(const QStringList& paths) {
    auto& d = *m_impl;
    if (!d.canImport() || paths.isEmpty())
        return;
    const auto generation = ++d.loadGeneration;
    d.cancelLoading();
    d.errorSource = nullptr;
    d.setLoading(true);
    auto files = std::make_shared<QStringList>();
    d.loadJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Background,
        [paths, files](const auto& cancellation) {
            *files = imageFilePaths(
                paths, [&cancellation] { return cancellation.isCancellationRequested(); });
            return ScreenshotExportTaskResult{};
        },
        [this, files, generation](auto result) {
            auto& impl = *m_impl;
            if (impl.closing || impl.loadGeneration != generation)
                return;
            impl.setLoading(false);
            if (!result.succeeded()) {
                impl.showNotice(Impl::Notice::LoadError);
                return;
            }
            if (files->isEmpty())
                return;
            const QPointer<ImageEditingWindow> guard(this);
            presentFile(files->first());
            if (guard && !m_impl->closing && files->size() > 1)
                emit additionalFilesRequested(files->mid(1));
        });
    if (!d.loadJob.isValid()) {
        d.setLoading(false);
        d.showNotice(Impl::Notice::LoadError);
    }
}
void ImageEditingWindow::paste() {
    auto& d = *m_impl;
    if (!d.canPaste())
        return;
    auto* clipboard = QApplication::clipboard();
    auto paths = ScreenshotClipboardContentReader::localImageFilePaths(clipboard->mimeData());
    auto reservation = reserveImageStitchingImport(0);
    bool rejected = !reservation;
    std::optional<ScreenshotClipboardContentSnapshot> snapshot;
    if (paths.isEmpty()) {
        snapshot = ScreenshotClipboardContentReader::snapshotImage(
            clipboard, d.surface->devicePixelRatioF(), [&reservation, &rejected](qint64 bytes) {
                rejected = rejected || !reservation->resize(bytes);
                return !rejected;
            });
        if (!snapshot && !rejected)
            return;
    }
    loadImportedImage(std::move(paths), std::move(snapshot), std::move(reservation), rejected);
}

void ImageEditingWindow::loadImportedImage(
    QStringList paths, std::optional<ScreenshotClipboardContentSnapshot> snapshot,
    std::shared_ptr<ImageStitchingImportReservation> reservation, bool reservationRejected) {
    auto& d = *m_impl;
    struct PastedImage {
        ImageEditingSource source;
        QStringList additionalFiles;
        std::shared_ptr<ImageStitchingImportReservation> reservation;
        bool rejected = false;
    };
    auto pasted = std::make_shared<PastedImage>();
    pasted->reservation = std::move(reservation);
    pasted->rejected = reservationRejected || !pasted->reservation;
    const auto generation = ++d.loadGeneration;
    d.cancelLoading();
    d.errorSource = nullptr;
    d.setLoading(true);
    const auto finish = [this, pasted, generation](ScreenshotExportTaskResult result) {
        auto& impl = *m_impl;
        if (impl.closing || impl.loadGeneration != generation)
            return;
        const QPointer<ImageEditingWindow> guard(this);
        if (!result.succeeded() || pasted->source.image.isNull()) {
            impl.setLoading(false);
            impl.sourceError(
                pasted->rejected
                    ? QT_TRANSLATE_NOOP(
                          "ImageEditingWindow",
                          "The image is too large or there is not enough memory to load it")
                    : QT_TRANSLATE_NOOP("ImageEditingWindow", "The image could not be loaded"));
            if (!guard)
                return;
            emit loaded(false);
            if (guard && !impl.closing && impl.loadGeneration == generation &&
                !pasted->additionalFiles.isEmpty())
                emit additionalFilesRequested(pasted->additionalFiles);
            return;
        }
        confirmDiscard([guard, pasted, generation](bool accepted) {
            if (!guard || guard->m_impl->closing || guard->m_impl->loadGeneration != generation)
                return;
            if (!accepted) {
                guard->m_impl->setLoading(false);
                return;
            }
            guard->presentFileImage(std::move(pasted->source), std::move(pasted->reservation),
                                    false);
            if (!guard || guard->m_impl->closing || guard->m_impl->loadGeneration != generation + 1)
                return;
            if (!pasted->additionalFiles.isEmpty())
                emit guard->additionalFilesRequested(pasted->additionalFiles);
        });
    };
    if (pasted->rejected) {
        finish({});
        return;
    }
    d.loadJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [paths, snapshot = std::move(snapshot), pasted](const auto& cancellation) mutable {
            const auto cancelled = [&cancellation] {
                return cancellation.isCancellationRequested();
            };
            const auto allocate = [pasted](qint64 bytes) {
                pasted->rejected = pasted->rejected || !pasted->reservation->resize(bytes);
                return !pasted->rejected;
            };
            if (snapshot) {
                auto content = ScreenshotClipboardContentReader::decode(std::move(*snapshot),
                                                                        cancelled, allocate);
                if (content)
                    pasted->source.image = std::move(content->image);
            } else {
                const auto files = imageFilePaths(paths, cancelled);
                if (!files.isEmpty()) {
                    const auto captured = ScreenshotClipboardContentReader::snapshotLocalFiles(
                        {files.first()}, cancelled,
                        ScreenshotClipboardContentReader::FilePurpose::ImageImport);
                    if (!captured.isEmpty())
                        pasted->source.image = ScreenshotClipboardContentReader::decodeImageFile(
                            captured.first(), cancelled, allocate);
                    pasted->source.originalFileName = QFileInfo(files.first()).fileName();
                    pasted->additionalFiles = files.mid(1);
                }
            }
            if (!pasted->source.image.isNull()) {
                const auto bytes = imageStitchingImageImportBytes(pasted->source.image.size());
                pasted->rejected =
                    bytes == 0 || !allocate(std::max(bytes, pasted->source.image.sizeInBytes()));
                if (pasted->rejected)
                    pasted->source.image = {};
            }
            pasted->source.pixelSize = pasted->source.image.size();
            pasted->source.canvasRect = QRectF(QPointF(), QSizeF(pasted->source.pixelSize));
            pasted->source.flattened = true;
            return ScreenshotExportTaskResult{};
        },
        finish);
    if (!d.loadJob.isValid())
        finish({});
}
void ImageEditingWindow::presentFile(QString path) {
    auto& d = *m_impl;
    if (d.closing)
        return;
    const auto generation = ++d.loadGeneration;
    d.cancelLoading();
    d.errorSource = nullptr;
    d.setLoading(true);
    auto file = std::make_shared<EditingFileImport>();
    d.loadJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        readEditingFile(std::move(path), file), [this, file, generation](auto result) {
            if (m_impl->closing || m_impl->loadGeneration != generation)
                return;
            if (!result.succeeded() || file->source.image.isNull()) {
                file->source.error =
                    file->rejected
                        ? tr("The image is too large or there is not enough memory to load it")
                        : tr("The image could not be loaded");
            }
            presentFileImage(std::move(file->source), std::move(file->reservation), file->rejected);
        });
    if (!d.loadJob.isValid()) {
        ImageEditingSource failure;
        failure.error = tr("The image could not be loaded");
        present(std::move(failure));
    }
}
void ImageEditingWindow::presentFileImage(
    ImageEditingSource source, std::shared_ptr<ImageStitchingImportReservation> reservation,
    bool rejected) {
    const auto generation = m_impl->loadGeneration;
    if (source.error.isEmpty() && !source.image.isNull() && reservation) {
        // Normalize before attaching the lease so a metadata change or mono conversion
        // during load cannot detach the editor's pixels from their reservation.
        if (source.image.depth() < 8)
            source.image = source.image.convertToFormat(QImage::Format_ARGB32);
        if (source.image.devicePixelRatio() != 1)
            source.image.setDevicePixelRatio(1);
        source.image = reservation->resize(source.image.sizeInBytes())
                           ? snowCanvasRetainImage(source.image, std::move(reservation))
                           : QImage{};
        if (source.image.isNull()) {
            rejected = true;
            source.error = tr("The image is too large or there is not enough memory to load it");
        }
    }
    const QPointer<ImageEditingWindow> guard(this);
    present(std::move(source));
    if (!guard || m_impl->closing || m_impl->loadGeneration != generation + 1)
        return;
    if (rejected)
        m_impl->errorSource =
            QT_TRANSLATE_NOOP("ImageEditingWindow",
                              "The image is too large or there is not enough memory to load it");
}
void ImageEditingWindow::present(ImageEditingSource source) {
    auto& d = *m_impl;
    if (d.closing)
        return;
    d.errorSource = nullptr;
    const auto generation = ++d.loadGeneration;
    d.cancelLoading();
    d.cancelStripJob();
    if (source.image.isNull() && source.layeredImage.isValid()) {
        d.setLoading(true);
        auto result = std::make_shared<ImageEditingSource>(std::move(source));
        d.loadJob = ScreenshotExportCoordinator::shared().submit(
            this, ScreenshotExportCoordinator::Priority::Foreground,
            [result](const auto& cancel) {
                if (!cancel.isCancellationRequested())
                    result->image = renderImageEditingBaseImage(
                        result->layeredImage, result->canvasRect, result->pixelSize);
                result->layeredImage = {};
                return ScreenshotExportTaskResult{};
            },
            [this, result, generation](auto) {
                if (!m_impl->closing && m_impl->loadGeneration == generation)
                    present(std::move(*result));
            });
        if (d.loadJob.isValid())
            return;
    }
    if (!source.textAnnotations.empty() && source.error.isEmpty()) {
        d.setLoading(true);
        auto result = std::make_shared<ImageEditingSource>(std::move(source));
        d.loadJob = ScreenshotExportCoordinator::shared().submit(
            this, ScreenshotExportCoordinator::Priority::Foreground,
            [result](const auto& cancel) {
                if (!cancel.isCancellationRequested()) {
                    result->image = renderScreenshotTextAnnotations(
                        result->image, result->canvasRect, result->textAnnotations);
                    if (result->image.isNull())
                        result->error = ImageEditingWindow::tr("The image could not be loaded");
                    result->textAnnotations = {};
                }
                return ScreenshotExportTaskResult{};
            },
            [this, result, generation](auto) {
                if (!m_impl->closing && m_impl->loadGeneration == generation)
                    present(std::move(*result));
            });
        if (d.loadJob.isValid())
            return;
        source = std::move(*result);
        source.error = tr("The image could not be loaded");
    }
    if (source.resultStyle && source.error.isEmpty()) {
        d.setLoading(true);
        d.loadArtifact =
            std::make_shared<ScreenshotExportArtifact>(imageEditingCompositeSource(source));
        if (d.loadArtifact->requestImage(this, [this, source = std::move(source),
                                                generation](auto result) mutable {
                if (m_impl->closing || m_impl->loadGeneration != generation)
                    return;
                [[maybe_unused]] const auto artifact = std::move(m_impl->loadArtifact);
                present(completeImageEditingComposite(std::move(source), std::move(result.image)));
            }))
            return;
        source.error = tr("The image could not be loaded");
    }
    d.setLoading(false);
    d.show();
    if (!source.error.isEmpty() || !d.document.load(source)) {
        if (source.error.isEmpty() || source.error == tr("The image could not be loaded") ||
            source.error ==
                QCoreApplication::translate("ImageEditingWindow", "The image could not be loaded"))
            d.showNotice(Impl::Notice::LoadError);
        else
            d.message(source.error);
        emit loaded(false);
        return;
    }
    d.pruneRecognitionSessions(true);
    d.initialRecognition = source.recognition;
    // Loading can restore a session with older creation styles or reset a reused editor.
    const auto defaults = screenshotCanvasToolStyleDefaults();
    applyScreenshotCanvasToolStyles(*d.canvas, defaults);
    d.palette->setCreationStyleDefaults(defaults);
    d.syncAvailability();
    d.stack->setCurrentWidget(d.canvas);
    d.canvas->fit();
    d.drawing(ImageEditingCanvas::Mode::Pan);
    emit loaded(true);
}
void ImageEditingWindow::presentSource(ScreenshotExportSource source, QString originalFileName) {
    auto& d = *m_impl;
    if (d.closing)
        return;
    const auto generation = ++d.loadGeneration;
    d.cancelLoading();
    d.setLoading(true);
    d.loadArtifact = std::make_shared<ScreenshotExportArtifact>(std::move(source));
    if (!d.loadArtifact->requestImage(
            this, [this, generation, originalFileName = std::move(originalFileName)](
                      ScreenshotExportImageResult result) {
                if (m_impl->closing || m_impl->loadGeneration != generation)
                    return;
                // Keep the artifact alive until its delivery callback returns.
                [[maybe_unused]] const auto artifact = std::move(m_impl->loadArtifact);
                ImageEditingSource editingSource;
                editingSource.image = std::move(result.image);
                editingSource.pixelSize = editingSource.image.size();
                editingSource.canvasRect = QRectF(QPointF(), QSizeF(editingSource.pixelSize));
                editingSource.originalFileName = originalFileName;
                editingSource.flattened = true;
                if (editingSource.image.isNull())
                    editingSource.error = tr("The image could not be loaded");
                present(std::move(editingSource));
            })) {
        ImageEditingSource failure;
        failure.error = tr("The image could not be loaded");
        present(std::move(failure));
    }
}
void ImageEditingWindow::presentHistory(storage::CaptureHistoryRecord record) {
    auto& d = *m_impl;
    if (d.closing)
        return;
    const auto generation = ++d.loadGeneration;
    d.cancelLoading();
    d.setLoading(true);
    auto result = std::make_shared<ImageEditingSource>();
    d.loadJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [record = std::move(record), result](const auto& cancel) {
            if (!cancel.isCancellationRequested())
                *result = readImageEditingHistory(
                    storage::ApplicationStorage::instance().captureHistory(), record);
            return ScreenshotExportTaskResult{};
        },
        [this, result, generation](auto) {
            if (!m_impl->closing && m_impl->loadGeneration == generation)
                present(std::move(*result));
        });
    if (!d.loadJob.isValid()) {
        ImageEditingSource failure;
        failure.error = tr("The image could not be loaded");
        present(std::move(failure));
    }
}
void ImageEditingWindow::presentPinnedRecord(QString id) {
    auto& d = *m_impl;
    if (d.closing)
        return;
    const auto generation = ++d.loadGeneration;
    d.cancelLoading();
    d.setLoading(true);
    if (d.services.pins)
        if (auto* pin = d.services.pins->liveWindow(id)) {
            const QPointer<ImageEditingWindow> guard(this);
            pin->requestRenderedImageSnapshot(
                [guard, generation](ScreenshotPinnedImageSnapshot snapshot) {
                    if (!guard || guard->m_impl->closing ||
                        guard->m_impl->loadGeneration != generation)
                        return;
                    if (!snapshot.error.isEmpty() || !snapshot.source.isValid()) {
                        ImageEditingSource failure;
                        failure.error =
                            snapshot.error.isEmpty()
                                ? ImageEditingWindow::tr("The image could not be loaded")
                                : std::move(snapshot.error);
                        guard->present(std::move(failure));
                        return;
                    }
                    guard->presentSource(std::move(snapshot.source),
                                         std::move(snapshot.originalFileName));
                },
                ScreenshotPinnedRenderMode::SourceResolution);
            return;
        }
    const auto preparation = captureScreenshotPinnedRenderPreparation();
    auto result = std::make_shared<ImageEditingSource>();
    d.loadJob = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [id = std::move(id), result, preparation](const auto& cancel) {
            if (!cancel.isCancellationRequested()) {
                auto record =
                    storage::ApplicationStorage::instance().pinnedWindows().loadRecord(id);
                if (record)
                    *result = readImageEditingPinned(std::move(*record), preparation);
            }
            return ScreenshotExportTaskResult{};
        },
        [this, result, generation](auto) {
            if (!m_impl->closing && m_impl->loadGeneration == generation)
                present(std::move(*result));
        });
    if (!d.loadJob.isValid()) {
        ImageEditingSource failure;
        failure.error = tr("The image could not be loaded");
        present(std::move(failure));
    }
}
bool ImageEditingWindow::dirty() const {
    if (m_impl->stripBusy)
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
    stream << m_impl->document.checkpoint() << m_impl->stripBusy;
    auto states = m_impl->sessions.keys();
    std::sort(states.begin(), states.end());
    for (auto state : states) {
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
    if (dialog->acceptButton()) {
        dialog->acceptButton()->setAutoDefault(false);
        dialog->acceptButton()->setDefault(false);
    }
    if (dialog->rejectButton()) {
        dialog->rejectButton()->setAutoDefault(true);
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
    d.dropHint->hide();
    if (d.fileDialog) {
        d.fileDialog->reject();
        if (!lifetime)
            return;
    }
    d.showNotice(Impl::Notice::None);
    if (!lifetime)
        return;
    d.floating->cancelDrag();
    d.floating->hide();
    if (!lifetime)
        return;
    d.cancelColorSampling();
    if (!lifetime)
        return;
    d.autoFilter->resetSession();
    if (!lifetime)
        return;
    d.cancelLoading();
    d.cancelStripJob();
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
                openFiles(paths);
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
        } else if (event->type() == QEvent::Move || event->type() == QEvent::Resize ||
                   event->type() == QEvent::Show || event->type() == QEvent::WindowStateChange ||
                   event->type() == QEvent::ScreenChangeInternal ||
                   event->type() == QEvent::DevicePixelRatioChange) {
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
            [this](const QStringList& paths) {
                for (const auto& path : paths) {
                    if (auto* receiving = createWindow())
                        receiving->presentFile(path);
                }
            });
    return window;
}
void ImageEditingWindowCoordinator::presentFiles(const QStringList& paths, bool skipUnreadable) {
    if (skipUnreadable) {
        for (const auto& path : paths) {
            auto file = std::make_shared<EditingFileImport>();
            if (!m_fileImports.enqueue(ScreenshotExportCoordinator::Priority::Foreground,
                                       readEditingFile(path, file), [this, file](auto result) {
                                           if (result.succeeded() && !file->source.image.isNull())
                                               createWindow()->presentFileImage(
                                                   std::move(file->source),
                                                   std::move(file->reservation), false);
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
    std::shared_ptr<ImageStitchingImportReservation> reservation) {
    if (auto* window = createWindow()) {
        window->presentEmpty();
        window->loadImportedImage({}, std::move(snapshot), std::move(reservation), false);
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
    const auto generation = ++d.loadGeneration;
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
                impl.sourceError(selectedFileErrorSource(selection->error));
                return;
            }
            window->openFiles(selection->paths);
        });
    if (!d.loadJob.isValid()) {
        d.setLoading(false);
        d.showNotice(ImageEditingWindow::Impl::Notice::LoadError);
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
    connect(window, &ImageEditingWindow::loaded, window, std::move(completion),
            Qt::SingleShotConnection);
    window->present(std::move(source));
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
                const bool prepared = window->preparePendingEdits();
                if (!lifetime)
                    break;
                if (prepared && window && window->dirty() &&
                    approved->value(window) != window->contentCheckpoint()) {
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
