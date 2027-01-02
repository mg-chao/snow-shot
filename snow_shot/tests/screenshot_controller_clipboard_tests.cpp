// SPDX-License-Identifier: GPL-3.0-or-later
#include "cloud_upload_test_support.h"
#include "physical_key_test_support.h"
#include "recognition_attachment_test_access.h"
#include "saturated_export_queue.h"
#include "screenshot_clipboard_test_output.h"
#include "translation_test_support.h"
#include "translation_image_copy_test_support.h"
#include "snow_draw_qt/snow_canvas_custom_renderer.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "snow_shot/presentation/screenshotclouduploadservice.h"
#include "canvas_automatic_selection_test_support.h"
#include "screenshot_controller_test_access.h"
#include "snow_shot/app/applicationcontroller.h"
#include "snow_shot/app/edition.h"
#include "snow_shot/app/mcp/screenshotmcpsession.h"
#include "snow_shot/network/snowshotapiclient.h"
#include "snow_shot/presentation/directcapturecontroller.h"
#include "snow_shot/presentation/directcapturehistory.h"
#include "snow_shot/presentation/directcaptureworkflow.h"
#include "snow_shot/presentation/globalmousedragkeys.h"
#include "snow_shot/presentation/globalshortcuttypes.h"
#include "snow_shot/presentation/languagemanager.h"
#include "snow_shot/presentation/mainwindow.h"
#include "snow_shot/presentation/pinnedgeometry.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/screenshotcaptureworkflow.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/screenshotcontroller.h"
#include "snow_shot/presentation/screenshotcopytracker.h"
#include "snow_shot/presentation/screenshotexporttasks.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshothistoryservice.h"
#include "snow_shot/presentation/screenshotocrcontroller.h"
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotqrcontroller.h"
#include "snow_shot/presentation/screenshotrecognitionfileexport.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/screenshotopenwith.h"
#include "snow_shot/presentation/screenshotexportcoordinator.h"
#include "snow_shot/presentation/screenshotselectionparams.h"
#include "snow_shot/presentation/screenshotselectionsettingsstore.h"
#include "snow_shot/presentation/screenshotselectionexportuiservices.h"
#include "snow_shot/presentation/screenshotpinnedrecognition.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/systemtraycontroller.h"
#include "snow_shot/presentation/collagewindow.h"
#include "snow_shot/presentation/collagewindowcoordinator.h"
#include "snow_shot/presentation/imagesplitwindow.h"
#include "snow_shot/presentation/imageeditingwindow.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/presentation/screenshottoolbarcommands.h"
#include "snow_shot/presentation/screenshottoolbarlayoutmodel.h"
#include "snow_shot/presentation/screenshottoolbarwindow.h"
#include "snow_shot/presentation/screenshotoverlayinputhandler.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "widgets/button.h"
#include "widgets/checkbox.h"
#include "widgets/modal.h"
#include "widgets/message.h"
#include "widgets/popover.h"
#include "widgets/select.h"
#include "snow_shot/presentation/screenshotsilentexecution.h"
#include "snow_shot/presentation/screenshotsavepreviewcanvas.h"
#include "snow_shot/presentation/screenshotscrollingcapturecontroller.h"
#include "snow_shot/presentation/screenshotscrollingsnapshot.h"
#include "snow_shot/presentation/screenshotairdropservice.h"
#include "snow_shot/presentation/screenshotautofiltercontroller.h"
#include "snow_shot/presentation/screenshotprintservice.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_stitch_images.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "snow_shot/storage/settingsadapters.h"
#include "../src/presentation/pinned/screenshotclipboardplacementgeometry.h"
#include "../src/presentation/ocr/screenshotrecognitioncopyjob_p.h"
#include "snowimageqtcodec.h"

#include "widgets/platform_compatibility.h"

#include <QApplication>
#include <QClipboard>
#include <QColorSpace>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QImageReader>
#include <QLineEdit>
#include <QMimeData>
#include <QMouseEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QInputMethodEvent>
#include <QPainter>
#include <QPromise>
#include <QPushButton>
#include <QScopeGuard>
#include <QSemaphore>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTextBrowser>
#include <QTextEdit>
#include <QThread>
#include <QTimer>
#include <QTranslator>
#include <QUrl>
#include <QUuid>
#include <QWheelEvent>

#ifdef Q_OS_WIN
#include <QTextStream>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#undef CopyFile // Keep ExportTask::CopyFile visible below.
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <thread>
#endif
#include <vector>

struct ScreenshotRecognitionCopyTestAccess {
    // Dispatch the queued start and the deadline independently of provider and worker callbacks.
    static void start(ScreenshotRecognitionSessionController& session) {
        QCoreApplication::sendPostedEvents(session.m_copyJob.get(), QEvent::MetaCall);
    }
    static void expireDelay(ScreenshotRecognitionSessionController& session) {
        session.m_copyJob->showBackgroundMessage();
    }
    static void pollModelReadiness(ScreenshotRecognitionSessionController& session) {
        session.pollTextModelDownload(session.m_textGeneration);
        // Deliver only the queued state change. The real deadline must not mask a missed wakeup.
        QCoreApplication::sendPostedEvents(session.m_copyJob.get(), QEvent::MetaCall);
    }
    static auto backgroundMessage(const ScreenshotRecognitionSessionController& session) {
        return session.m_copyJob->backgroundMessage;
    }
    static QString targetKey(const ScreenshotRecognitionSessionController& session) {
        return session.m_target.key;
    }
};

namespace {
using snow_shot::storage::ExportTask;
using snow_shot::storage::ExportTasks;
using snow_shot::storage::ExportTrigger;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void waitUntil(const std::function<bool()>& ready, const char* message) {
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 10000) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    require(ready(), message);
}

QList<ScreenshotPinnedWindow*> visiblePins() {
    QList<ScreenshotPinnedWindow*> result;
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* pin = qobject_cast<ScreenshotPinnedWindow*>(widget);
        if (pin && pin->isVisible() &&
            pin->automationState().value(QStringLiteral("ready")).toBool())
            result.append(pin);
    }
    return result;
}

void closePins() {
    for (auto* pin : visiblePins())
        pin->close();
    waitUntil([] { return visiblePins().isEmpty(); }, "clipboard pins must close");
}

[[nodiscard]] auto enableExportShutterSound() {
    const snow_shot::storage::ScreenshotSettings settings;
    const auto previousTargets = settings.shutterSoundTargets();
    const bool previousOnExport = settings.playShutterSoundOnExport();
    require(settings.setShutterSoundTargets({QStringLiteral("normal_screenshot")}) &&
                settings.setPlayShutterSoundOnExport(true),
            "enable the screenshot export shutter sound");
    return qScopeGuard([settings, previousTargets, previousOnExport] {
        settings.setShutterSoundTargets(previousTargets);
        settings.setPlayShutterSoundOnExport(previousOnExport);
    });
}

QImage fixture() {
    QImage image(120, 80, QImage::Format_RGBA8888);
    image.fill(QColor(23, 117, 209, 127));
    image.setPixelColor(0, 0, QColor(201, 19, 79, 43));
    image.setColorSpace(QColorSpace::SRgb);
    return image;
}

adqt::widgets::AdButton* actionStack(ScreenshotController& controller, const QString& item) {
    auto* palette = ScreenshotControllerTestAccess::toolbar(controller)->palette();
    for (auto* button : palette->mainPanel()->findChildren<adqt::widgets::AdButton*>()) {
        const auto items = button->property("screenshotToolbarPositionItems").toStringList();
        if (!button->isHidden() && items.size() > 1 && items.contains(item))
            return button;
    }
    require(false, "find the configured screenshot action stack");
    return nullptr;
}

#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
void documentQuickSaveSubmissionAndShutdown(const QString& directory) {
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setImageSaveDirectory(directory), "configure document output directory");
    require(settings.setAutoSaveFilenameFormat(QStringLiteral("document-shutdown")),
            "configure document output filename");
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "document test server listens");
    SnowShotApiClient client(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    auto controller = std::make_unique<ScreenshotController>(nullptr, nullptr, nullptr, &client);
    ScreenshotSelectionParams selection;
    selection.selection = QRect(0, 0, 120, 80);
    ScreenshotControllerTestAccess::prepareSelection(*controller, fixture(), selection);
    ScreenshotControllerTestAccess::presentSelection(*controller);
    auto& commands = ScreenshotControllerTestAccess::commands(*controller);
    commands.setDocumentTool();
    auto* session = controller->findChild<ScreenshotRecognitionSessionController*>();
    require(session && session->active() &&
                session->busy(ScreenshotRecognitionSessionController::Mode::Document),
            "document fixture has an active pending request");
    require(settings.setImageFormat(QStringLiteral("png")) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("document-pending")),
            "configure image fallback for the pending document");
    commands.quickSaveSelection();
    const QString pendingImage = QDir(directory).filePath(QStringLiteral("document-pending.png"));
    waitUntil([&] { return !ScreenshotControllerTestAccess::exportActive(*controller); },
              "pending document saves an image without waiting for recognition");
    require(QImage(pendingImage).size() == QSize(120, 80) && QFile::remove(pendingImage),
            "pending document produced a standard PNG");
    require(settings.setAutoSaveFilenameFormat(QStringLiteral("document-shutdown")),
            "restore the document result filename");
    ScreenshotControllerTestAccess::prepareSelection(*controller, fixture(), selection);
    ScreenshotControllerTestAccess::presentSelection(*controller);
    commands.setDocumentTool();
    session = controller->findChild<ScreenshotRecognitionSessionController*>();
    require(session && session->active(), "document fixture has an active session");
    session->cancelWorkflow();
    auto results = session->cachedRecognitionResults();
    auto document = std::make_shared<ScreenshotRecognizedDocument>();
    document->html = QStringLiteral("<p>Document shutdown fixture</p>");
    results.document = document;
    session->seedRecognitionResults(std::move(results));
    session->activate(ScreenshotRecognitionSessionController::Mode::Document);
    require(session->fileExportSnapshot().has_value(), "document export is ready");

    const auto quick = QStringLiteral("quick-save");
    const auto save = QStringLiteral("save-as-file");
    auto* toolbar = ScreenshotControllerTestAccess::toolbar(*controller);
    toolbar->setActionToolsLayout({{{quick, save}}, {}});
    const auto selected = [&] {
        return actionStack(*controller, quick)->property("screenshotToolbarItemId").toString();
    };
    const auto quickSave = [&] {
        return commands.invoke(&ScreenshotToolbarCommandSink::quickSaveSelection);
    };
    require(selected() == save, "the document export stack starts on Save As");
    auto& coordinator = ScreenshotExportCoordinator::shared();
    {
        SaturatedExportQueue full(*controller);
        const auto pending = coordinator.pendingJobCount();
        const bool consumed = quickSave() && coordinator.pendingJobCount() == pending;
        full.release();
        waitUntil([&] { return coordinator.pendingJobCount() == 0; },
                  "drain the full export queue");
        require(consumed && selected() == save,
                "a full queue consumes document Quick Save without changing the stack");
    }

    auto entered = std::make_shared<QSemaphore>();
    auto release = std::make_shared<QSemaphore>();
    const auto blocker = coordinator.submit(
        controller.get(), ScreenshotExportCoordinator::Priority::Foreground,
        [entered, release](const ScreenshotExportCancellation&) {
            entered->release();
            release->acquire();
            return ScreenshotExportTaskResult{};
        },
        [](const ScreenshotExportTaskResult&) {}, std::numeric_limits<qint64>::max());
    require(blocker.isValid() && entered->tryAcquire(1, 5000), "export worker is occupied");
    const auto expectedPending = coordinator.pendingJobCount() + 1;
    const bool queued =
        quickSave() && coordinator.pendingJobCount() == expectedPending && selected() == quick;
    toolbar->palette()->rememberToolbarAction(save);
    const bool duplicateIgnored = selected() == save && quickSave() &&
                                  coordinator.pendingJobCount() == expectedPending &&
                                  selected() == save;
    controller.reset();
    release->release();
    waitUntil([&] { return coordinator.pendingJobCount() == 0; }, "export workers settle");
    require(queued, "an accepted document Quick Save selects its entry while the job is queued");
    require(duplicateIgnored,
            "a duplicate document Quick Save preserves the newer choice and the original job");
    require(!QFileInfo::exists(QDir(directory).filePath(QStringLiteral("document-shutdown.docx"))),
            "shutdown cancels the queued save before publication");
}
#endif

void mcpSelectionPreservesLiveInputTransactions() {
    using namespace snow_shot::app::mcp;
    const auto requireAdmission = [](bool condition, const char* message) {
        if (!condition)
            throw std::runtime_error(message);
    };
    enum class Gesture { Resize, Effect, Polyline, Curve, Freehand, Region, SmartPress, External };
    for (const auto gesture :
         {Gesture::Resize, Gesture::Effect, Gesture::Polyline, Gesture::Curve, Gesture::Freehand,
          Gesture::Region, Gesture::SmartPress, Gesture::External}) {
        ScreenshotController controller;
        ScreenshotSelectionParams initial;
        initial.selection = QRect(10, 12, 80, 50);
        ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), initial);
        auto& input = ScreenshotControllerTestAccess::overlayInput(controller);
        auto& selection = ScreenshotControllerTestAccess::selection(controller);
        selection.setRegionType(ScreenshotRegionType::Rectangle);
        auto& interaction = ScreenshotControllerTestAccess::interaction(controller);
        auto& intelligent = ScreenshotControllerTestAccess::intelligentSelection(controller);

        bool started = false;
        int selectionCalls = 0;
        int operationCancellations = 0;
        ScreenshotMcpSession::Ports::CommandCompletion completeOperation;
        ScreenshotMcpSession::Ports ports;
        ports.state = [&] {
            return started ? controller.mcpState()
                           : QJsonObject{{QStringLiteral("capture_phase"), QStringLiteral("idle")}};
        };
        ports.begin = [&](const QJsonObject&, QString*) {
            started = true;
            return true;
        };
        ports.cancel = [] {};
        ports.selection = [&](const QJsonObject& params, QString* error) {
            ++selectionCalls;
            return controller.mcpSetSelection(params, error);
        };
        ports.command = [&](const QString&, const QJsonObject&, auto completion) {
            completeOperation = std::move(completion);
        };
        ports.cancelCommand = [&] { ++operationCancellations; };
        ScreenshotMcpSession session(std::move(ports));
        quint64 sequence = 0;
        const auto call = [&](const QString& method, QJsonObject params,
                              std::optional<quint64> revision = {}) {
            ScreenshotMcpRequest request;
            request.connectionId = 1;
            request.requestId = request.idempotencyKey = QString::number(++sequence);
            request.sessionId = session.state().value(QStringLiteral("session_id")).toString();
            request.method = method;
            request.params = std::move(params);
            request.expectedRevision = revision.value_or(static_cast<quint64>(
                session.state().value(QStringLiteral("revision")).toInteger()));
            std::optional<ScreenshotMcpResponse> response;
            session.request(request, [&](auto value) { response = std::move(value); });
            if (method == QStringLiteral("snow_shot_screenshot_begin") && !response)
                session.capturePresented();
            requireAdmission(response.has_value(), "selection admission completes synchronously");
            return *response;
        };
        requireAdmission(call(QStringLiteral("snow_shot_screenshot_begin"), {}).ok,
                         "selection admission owns a ready editor session");
        requireAdmission(call(QStringLiteral("snow_shot_screenshot_recognize"),
                              {{QStringLiteral("kind"), QStringLiteral("text")}})
                             .ok,
                         "background recognition can coexist with local input");
        if (gesture == Gesture::Resize) {
            requireAdmission(input.beginSelectionResizeAtCanvasPosition(QPointF(90, 32)),
                             "selection fixture starts a real border resize");
            input.updateSelectionResizeAtCanvasPosition(QPointF(95, 32));
        } else if (gesture == Gesture::Effect) {
            ScreenshotInteractionState::EffectGesture effect;
            effect.handle = ScreenshotSelectionEffectHandle::TopLeft;
            effect.originalValue = selection.cornerRadius();
            effect.rollback = [&, original = effect.originalValue] {
                static_cast<void>(selection.setCornerRadius(original));
            };
            requireAdmission(interaction.beginEffectDrag(std::move(effect)),
                             "effect transaction starts");
            static_cast<void>(selection.setCornerRadius(5));
        } else if (gesture == Gesture::Polyline || gesture == Gesture::Curve ||
                   gesture == Gesture::Freehand) {
            interaction.returnToSelectionMode(false);
            input.setRegionType(gesture == Gesture::Polyline ? ScreenshotRegionType::Polyline
                                : gesture == Gesture::Curve  ? ScreenshotRegionType::Curve
                                                             : ScreenshotRegionType::Freehand);
            input.handleMousePress(nullptr, QPointF(15, 15));
            if (gesture != Gesture::Freehand) {
                input.handleMouseRelease(nullptr, QPointF(15, 15));
                input.handleMousePress(nullptr, QPointF(70, 15));
                input.handleMouseRelease(nullptr, QPointF(70, 15));
            }
            requireAdmission(selection.constructionActive(), "custom region transaction starts");
        } else if (gesture == Gesture::Region) {
            input.beginRegionOperation(true);
            requireAdmission(selection.regionOperationActive(),
                             "region operand transaction starts");
        } else if (gesture == Gesture::SmartPress) {
            interaction.enterOverlayVisible(true);
            intelligent.beginPress(QPointF(30, 30), initial.selection);
        } else {
            input.setExternalDragActive(true);
        }

        session.observe();
        const auto revision =
            static_cast<quint64>(session.state().value(QStringLiteral("revision")).toInteger());
        const auto before = controller.mcpState();
        const auto sessionBefore = session.state();
        const auto modelRevision = selection.changeRevision();
        ScreenshotControllerTestAccess::commands(controller).startScrollingScreenshot();
        requireAdmission(input.selectionTransactionActive() && controller.mcpState() == before &&
                             selection.changeRevision() == modelRevision,
                         "scrolling cannot take ownership of an unfinished editor gesture");
        const QJsonObject replacement{{QStringLiteral("bounds"), QJsonArray{20, 20, 25, 20}}};
        requireAdmission(
            call(QStringLiteral("snow_shot_screenshot_set_selection"), replacement, revision - 1)
                        .errorCode == QStringLiteral("stale_revision") &&
                selectionCalls == 0,
            "stale revision is rejected before consulting input transaction admission");
        requireAdmission(
            call(QStringLiteral("snow_shot_screenshot_set_selection"), replacement, revision)
                        .errorCode == QStringLiteral("busy") &&
                selectionCalls == 1 && controller.mcpState() == before &&
                selection.changeRevision() == modelRevision && operationCancellations == 0 &&
                session.state() == sessionBefore,
            "busy selection preserves the live input, recognition operation and protocol revision");

        if (gesture == Gesture::Resize) {
            input.finishSelectionResizeAtCanvasPosition(QPointF(100, 32));
            requireAdmission(
                !interaction.dragging() && selection.pixelSelection().left() == 10 &&
                    selection.pixelSelection().right() >= 98,
                "denied API replacement preserves resize originals through pointer release");
        } else if (gesture == Gesture::Effect) {
            requireAdmission(input.cancelEffectDrag() && selection.cornerRadius() == initial.radius,
                             "denied API replacement preserves effect rollback ownership");
            input.handleMouseRelease(nullptr, QPointF(30, 30));
        } else if (gesture == Gesture::Polyline || gesture == Gesture::Curve) {
            input.handleMousePress(nullptr, QPointF(40, 55));
            input.handleMouseRelease(nullptr, QPointF(40, 55));
            requireAdmission(input.handleRegionDoubleClick(nullptr, QPointF(40, 55)),
                             "denied API replacement leaves a finishable custom draft");
            input.handleMouseRelease(nullptr, QPointF(40, 55));
            requireAdmission(!selection.constructionActive() &&
                                 selection.selectionRegion().contains(QPointF(40, 30)),
                             "custom draft commits its original vertices after API rejection");
        } else if (gesture == Gesture::Freehand) {
            input.handleMouseMove(nullptr, QPointF(70, 15));
            input.handleMouseMove(nullptr, QPointF(70, 55));
            input.handleMouseMove(nullptr, QPointF(15, 55));
            input.handleMouseRelease(nullptr, QPointF(15, 15));
            requireAdmission(
                !selection.constructionActive() && selection.hasPixelSelection(),
                "freehand release completes the same admitted stroke after API rejection");
        } else if (gesture == Gesture::Region) {
            requireAdmission(input.cancelRegionOperation() &&
                                 selection.pixelSelection() == initial.selection,
                             "denied API replacement leaves the operand rollback intact");
        } else if (gesture == Gesture::SmartPress) {
            input.handleMouseRelease(nullptr, QPointF(30, 30));
            requireAdmission(!intelligent.pressActive() &&
                                 selection.pixelSelection() == initial.selection,
                             "smart release confirms the original frozen press candidate");
        } else {
            input.setExternalDragActive(false);
        }
        session.observe();
        requireAdmission(
            call(QStringLiteral("snow_shot_screenshot_set_selection"), replacement).ok &&
                selection.pixelSelection() == QRect(20, 20, 25, 20) &&
                operationCancellations == 1 &&
                session.state().value(QStringLiteral("operations")).toArray().isEmpty(),
            "the current API request succeeds after the input owner completes or cancels");
        const auto committed = session.state();
        completeOperation({{QStringLiteral("text"), QStringLiteral("obsolete")}}, {});
        requireAdmission(
            session.state() == committed,
            "late recognition cannot restore operations discarded by an accepted selection");
        const auto added = call(QStringLiteral("snow_shot_screenshot_set_selection"),
                                {{QStringLiteral("operation"), QStringLiteral("add")},
                                 {QStringLiteral("bounds"), QJsonArray{24, 24, 8, 8}}});
        requireAdmission(
            added.ok && selection.createdRegionCount() == 2 &&
                session.state().value(QStringLiteral("selection")) ==
                    committed.value(QStringLiteral("selection")) &&
                session.state().value(QStringLiteral("revision")).toInteger() >
                    committed.value(QStringLiteral("revision")).toInteger(),
            "adding a contained target advances the session revision even with the same outline");
        session.shutdown();
    }
}

ScreenshotOcrRecognitionService::Options isolatedRecognitionOptions(const QString& directory) {
    ScreenshotOcrRecognitionService::Options options;
    // Explicit local paths keep an unexpected recognition request away from downloads.
    options.processPath = QDir(directory).filePath(QStringLiteral("missing-ocr-worker.exe"));
    options.detectorModelPath = QDir(directory).filePath(QStringLiteral("missing-detector.onnx"));
    options.recognizerModelPath =
        QDir(directory).filePath(QStringLiteral("missing-recognizer.onnx"));
    options.dictionaryPath = QDir(directory).filePath(QStringLiteral("missing-dictionary.txt"));
    return options;
}

void captureActionsChooseToolBeforeFirstPresentation(const QString& directory) {
    const snow_shot::storage::ScreenshotToolbarSettings toolbarSettings;
    const snow_shot::storage::DrawingSettings drawingSettings;
    const auto originalTool = toolbarSettings.lastDrawingTool();
    const bool originalRemember = drawingSettings.rememberLastUsedTool();
    const auto restoreSettings = qScopeGuard([&] {
        static_cast<void>(toolbarSettings.setLastDrawingTool(originalTool));
        static_cast<void>(drawingSettings.setRememberLastUsedTool(originalRemember));
    });
    require(drawingSettings.setRememberLastUsedTool(true), "enable remembered drawing tools");
    using Action = ScreenshotController::CaptureAction;
    // Direct OCR copy closes the capture without presenting an editor.
    for (const auto action :
         {Action::None, Action::RecognizeText, Action::RecognizeTextTranslation}) {
        require(toolbarSettings.setLastDrawingTool(QStringLiteral("shape")),
                "seed a competing remembered tool for every capture action");
        ScreenshotOcrRecognitionService recognition(isolatedRecognitionOptions(directory));
        ScreenshotController controller(nullptr, nullptr, &recognition);
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 10, 60, 40);
        ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
        ScreenshotControllerTestAccess::presentSelection(controller);
        const QString expected = action == Action::None ? QStringLiteral("rectangle")
                                 : action == Action::RecognizeTextTranslation
                                     ? QStringLiteral("text_translation")
                                     : QStringLiteral("ocr");
        struct ToolbarObserver final : QObject {
            ScreenshotController& controller;
            QString expected;
            int presentations = 0;
            ToolbarObserver(ScreenshotController& capture, QString tool)
                : controller(capture), expected(std::move(tool)) {}
            bool eventFilter(QObject* watched, QEvent* event) override {
                if (event->type() == QEvent::Show &&
                    qobject_cast<ScreenshotToolbarWindow*>(watched)) {
                    ++presentations;
                    require(controller.mcpState().value(QStringLiteral("active_tool")).toString() ==
                                expected,
                            "the first toolbar presentation must already use the capture tool");
                }
                return false;
            }
        } observer(controller, expected);
        qApp->installEventFilter(&observer);
        ScreenshotControllerTestAccess::confirmCaptureSelection(controller, action);
        qApp->removeEventFilter(&observer);
        require(observer.presentations == 1 &&
                    controller.mcpState().value(QStringLiteral("active_tool")).toString() ==
                        expected,
                "capture actions and remembered tools must activate synchronously exactly once");
        controller.mcpCancelCapture();
    }
}

QPointer<ScreenshotRecognitionWindow> visibleRecognitionWindow() {
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        if (auto* window = qobject_cast<ScreenshotRecognitionWindow*>(widget);
            window != nullptr && window->isVisible()) {
            return window;
        }
    }
    return {};
}

void silentExecutionPolicy() {
    using Action = ScreenshotController::CaptureAction;
    using Origin = ScreenshotController::CaptureOrigin;
    using namespace snow_shot::presentation;
    const QStringList all{QStringLiteral("global_shortcuts"), QStringLiteral("global_mouse")};
    const auto silent = [](Action action, Origin origin, const QStringList& scenarios,
                           const QStringList& exclusions) {
        const auto* command = captureCommandForPendingAction(action);
        return command &&
               shouldExecuteScreenshotCommandSilently(*command, origin, scenarios, exclusions);
    };
    struct Direct {
        Action action;
        QString exclusion;
    };
    for (const auto& item : {Direct{Action::Copy, QStringLiteral("copy_to_clipboard")},
                             Direct{Action::Pin, QStringLiteral("pin_to_screen")},
                             Direct{Action::QuickSave, QStringLiteral("quick_save")}}) {
        for (const auto origin : {Origin::GlobalShortcut, Origin::GlobalMouse}) {
            const int index = origin == Origin::GlobalShortcut ? 0 : 1;
            require(silent(item.action, origin, {all[index]}, {}) &&
                        !silent(item.action, origin, {all[1 - index]}, {}) &&
                        !silent(item.action, origin, {}, {}) &&
                        !silent(item.action, origin, all, {item.exclusion}) &&
                        !silent(item.action, Origin::Other, all, {}),
                    "direct actions need their own scenario and respect their own exclusion");
        }
    }
    for (const auto followUp :
         {u"no_action", u"copy_text", u"quick_copy_text", u"enable_edit_mode",
          u"copy_text_and_end_screenshot", u"quick_copy_text_and_end_screenshot"}) {
        for (bool quick : {false, true}) {
            const bool ends =
                QStringView(followUp) == u"copy_text_and_end_screenshot" ||
                (quick && QStringView(followUp) == u"quick_copy_text_and_end_screenshot");
            require(captureCommandExportsSelection(Action::RecognizeText, followUp, quick) == ends,
                    "only the matching OCR copy-and-end follow-up qualifies");
        }
    }
    for (auto action :
         {Action::Save, Action::StartScrolling, Action::PinWindow, Action::RecognizeTextTranslation,
          Action::RecognizeQr, Action::RecognizeText, Action::RecognizeTextAndCopy})
        require(!silent(action, Origin::GlobalShortcut, all, {}),
                "other actions do not switch to silent export feedback");
}

void silentOcrCapturePresentation() {
    using Action = ScreenshotController::CaptureAction;
    using Origin = ScreenshotController::CaptureOrigin;
    const snow_shot::storage::SilentExecutionSettings silent;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto followUp = settings.autoExecuteAfterTextRecognition();
    const auto restore = qScopeGuard([&] {
        settings.setAutoExecuteAfterTextRecognition(followUp);
        silent.setScenarios({});
        silent.setExcludedActions({});
        silent.setMinimalMode(true);
    });
    ScreenshotController controller;
    const auto minimal = [&](Action action, Origin origin) {
        return ScreenshotControllerTestAccess::startsInMinimalMode(controller, action, origin);
    };
    const auto shortcut = QStringLiteral("global_shortcuts");
    const auto mouse = QStringLiteral("global_mouse");
    for (const auto& copyAndEnd : {QStringLiteral("copy_text_and_end_screenshot"),
                                   QStringLiteral("quick_copy_text_and_end_screenshot")}) {
        require(settings.setAutoExecuteAfterTextRecognition(copyAndEnd),
                "configure automatic OCR copy and end");
        for (const auto action : {Action::RecognizeText, Action::RecognizeTextAndCopy}) {
            require(silent.setScenarios({shortcut}) && minimal(action, Origin::GlobalShortcut) &&
                        !minimal(action, Origin::GlobalMouse) && silent.setScenarios({mouse}) &&
                        minimal(action, Origin::GlobalMouse) &&
                        !minimal(action, Origin::GlobalShortcut),
                    "direct and automatic OCR copy follow the selected input source");
            require(silent.setScenarios({shortcut, mouse}) && !minimal(action, Origin::Other),
                    "other OCR entry points never start in Minimal mode");
        }
    }
    for (const auto action : {Action::RecognizeText, Action::RecognizeTextAndCopy}) {
        require(silent.setExcludedActions({QStringLiteral("text_recognition_copy")}) &&
                    !minimal(action, Origin::GlobalShortcut) &&
                    !minimal(action, Origin::GlobalMouse) &&
                    minimal(Action::Copy, Origin::GlobalShortcut),
                "the OCR copy exclusion covers both inputs without affecting image copy");
        require(silent.setExcludedActions({QStringLiteral("copy_to_clipboard")}) &&
                    minimal(action, Origin::GlobalShortcut) && silent.setMinimalMode(false) &&
                    !minimal(action, Origin::GlobalShortcut) && silent.setMinimalMode(true),
                "only Minimal mode and the OCR exclusion affect matching OCR captures");
    }
    require(settings.setAutoExecuteAfterTextRecognition(QStringLiteral("copy_text")) &&
                !minimal(Action::RecognizeText, Origin::GlobalShortcut) &&
                !minimal(Action::RecognizeText, Origin::GlobalMouse),
            "OCR that keeps the capture open retains the standard interface");
}

QStringList desktopMessages(adqt::widgets::AdMessage::Type type) {
    QStringList messages;
    for (const auto* handle : qApp->findChildren<adqt::widgets::AdMessageHandle*>()) {
        auto* notice = handle->noticeWidget();
        if (handle->isOpen() && handle->type() == type && notice &&
            notice->window()->objectName() == u"ad-message-host")
            messages.append(handle->content());
    }
    return messages;
}

void ocrGpuCrashWarning() {
    using Type = adqt::widgets::AdMessage::Type;
    ScreenshotController controller;
    // Create the lazy OCR service without an overlay or an actual recognition request.
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), params);
    ScreenshotControllerTestAccess::commands(controller).setOcrTool();
    auto* service = controller.findChild<ScreenshotOcrRecognitionService*>();
    require(service != nullptr, "the standalone controller must own its OCR service");
    adqt::widgets::AdMessageService::destroyAll();
    emit service->switchedToCpuAfterGpuCrash();
    waitUntil([] { return !desktopMessages(Type::Warning).isEmpty(); },
              "GPU recovery must show a desktop warning even without a capture window");
    require(desktopMessages(Type::Warning) ==
                QStringList{QStringLiteral("Hardware acceleration failed. Text recognition will "
                                           "use the CPU until Snow Shot restarts")},
            "GPU recovery must display one CPU switch warning");
    adqt::widgets::AdMessageService::destroyAll();
}

void shortcutReportsAcquisitionFailure() {
    using Action = ScreenshotController::CaptureAction;
    using Origin = ScreenshotController::CaptureOrigin;
    using Type = adqt::widgets::AdMessage::Type;
    using Access = ScreenshotControllerTestAccess;
    adqt::widgets::AdMessageService::destroyAll();
    const auto restore = qScopeGuard([] { adqt::widgets::AdMessageService::destroyAll(); });
    ScreenshotController controller;
    Access::failCaptureDuringStartup(controller, Action::None, Origin::GlobalShortcut,
                                     ScreenshotCaptureFailureReason::Acquisition);
    waitUntil([] { return !desktopMessages(Type::Error).isEmpty(); },
              "a failed screenshot shortcut must show an error without an overlay");
    require(Access::interaction(controller).inactive() &&
                desktopMessages(Type::Error) ==
                    QStringList{QStringLiteral("The screen could not be captured")},
            "a failed shortcut reports one localized message after closing capture");
}

void ocrCopyReportsStartupFailure() {
    using Action = ScreenshotController::CaptureAction;
    using Origin = ScreenshotController::CaptureOrigin;
    using Type = adqt::widgets::AdMessage::Type;
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    const snow_shot::storage::SilentExecutionSettings silent;
    const auto followUp = settings.autoExecuteAfterTextRecognition();
    const auto scenarios = silent.scenarios();
    const auto restore = qScopeGuard([&] {
        settings.setAutoExecuteAfterTextRecognition(followUp);
        silent.setScenarios(scenarios);
        adqt::widgets::AdMessageService::destroyAll();
    });
    require(silent.setScenarios({QStringLiteral("global_shortcuts")}) &&
                settings.setAutoExecuteAfterTextRecognition(
                    QStringLiteral("copy_text_and_end_screenshot")),
            "enable minimal mode for both OCR copy paths");
    for (const auto action : {Action::RecognizeTextAndCopy, Action::RecognizeText}) {
        adqt::widgets::AdMessageService::destroyAll();
        ScreenshotController controller;
        require(Access::startsInMinimalMode(controller, action, Origin::GlobalShortcut),
                "the pending OCR command starts in minimal mode");
        Access::failCaptureDuringStartup(controller, action, Origin::GlobalShortcut,
                                         ScreenshotCaptureFailureReason::DisplayChange);
        waitUntil([] { return !desktopMessages(Type::Error).isEmpty(); },
                  "report an OCR acquisition failure after closing capture");
        require(
            Access::interaction(controller).inactive() &&
                desktopMessages(Type::Error) ==
                    QStringList{QStringLiteral("The display configuration changed during capture")},
            "a failed capture reports the display error exactly once before OCR starts");
    }
    adqt::widgets::AdMessageService::destroyAll();
    require(settings.setAutoExecuteAfterTextRecognition(QStringLiteral("copy_text")),
            "keep interactive OCR open");
    ScreenshotController controller;
    Access::failCaptureDuringStartup(controller, Action::RecognizeText, Origin::GlobalShortcut,
                                     ScreenshotCaptureFailureReason::DisplayChange);
    QCoreApplication::processEvents();
    require(desktopMessages(Type::Error).isEmpty(),
            "interactive recognition retains its existing capture feedback policy");
}

class PendingRecognition final : public ScreenshotOcrRecognitionPort {
  public:
    bool modelFilesReady() const override {
        return modelsReady;
    }
    ScreenshotOcrAssetStatus assetStatus() const override {
        return {modelsReady ? ScreenshotOcrAssetPhase::ReadyCached
                            : ScreenshotOcrAssetPhase::Downloading};
    }
    RequestToken recognize(ScreenshotOcrRequest request, QObject* receiver,
                           Completion done) override {
        ++requests;
        rendering = request.rendering;
        image = std::move(request.image);
        target = receiver;
        complete = std::move(done);
        recognitionToken = ++nextToken;
        return recognitionToken;
    }
    bool setRendering(RequestToken token, ScreenshotOcrRendering mode, const QColor&,
                      bool) override {
        if (token != recognitionToken)
            return false;
        rendering = mode;
        return true;
    }
    RequestToken groupParagraphs(ScreenshotOcrParagraphRequest, QObject*,
                                 ParagraphCompletion done) override {
        paragraphs = std::move(done);
        return ++nextToken;
    }
    void cancel(RequestToken) override {}
    bool reprioritize(RequestToken, ScreenshotOcrRequestPriority) override {
        return true;
    }
    static ScreenshotOcrRecognitionResult textResult(const QRect& selection, const QString& text) {
        auto result = std::make_shared<ScreenshotOcrPresentation>();
        result->selection = selection;
        result->lines.push_back(
            {text, 1.0,
             QPolygonF{QPointF(12, 12), QPointF(46, 12), QPointF(46, 28), QPointF(12, 28)}});
        result->prepareForRendering();
        return {result};
    }
    void completeText(const QRect& selection, const QString& text) {
        complete(textResult(selection, text));
    }
    void completeSplitWord(const QRect& selection) {
        auto result = std::make_shared<ScreenshotOcrPresentation>();
        result->selection = selection;
        result->lines = {
            {QStringLiteral("trans-"), 1.0, {{12, 12}, {60, 12}, {60, 24}, {12, 24}}},
            {QStringLiteral("lation!"), 1.0, {{12, 26}, {60, 26}, {60, 38}, {12, 38}}}};
        complete({result});
    }

    bool modelsReady = true;
    RequestToken requests = 0;
    ScreenshotOcrRendering rendering = ScreenshotOcrRendering::Text;
    QImage image;
    QPointer<QObject> target;
    Completion complete;
    ParagraphCompletion paragraphs;

  private:
    RequestToken nextToken = 0;
    RequestToken recognitionToken = 0;
};

void checkBackgroundMessageLanguage(const ScreenshotRecognitionSessionController& session) {
    using Type = adqt::widgets::AdMessage::Type;
    const auto handle = ScreenshotRecognitionCopyTestAccess::backgroundMessage(session);
    require(handle && handle->noticeWidget(), "the job owns a visible desktop message");
    const QPointer<QWidget> notice = handle->noticeWidget();
    const auto original = handle->content();
    QTranslator translator;
    require(translator.load(QStringLiteral(":/i18n/snow_shot_zh_CN.qm")) &&
                QCoreApplication::installTranslator(&translator),
            "install a different language during background OCR");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LanguageChange);
    const auto translated = ScreenshotRecognitionSessionController::tr("Recognizing text");
    require(translated != original && handle && handle->isOpen() && notice &&
                handle->noticeWidget() == notice &&
                desktopMessages(Type::Loading) == QStringList{translated},
            "retranslate the existing notice without replacing or duplicating it");
    require(QCoreApplication::removeTranslator(&translator), "restore the original language");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LanguageChange);
    require(handle && handle->isOpen() && desktopMessages(Type::Loading) == QStringList{original},
            "the same loading message follows subsequent language changes");
}

void backgroundRecognitionMessages() {
    using Session = ScreenshotRecognitionSessionController;
    using Access = ScreenshotRecognitionCopyTestAccess;
    using Type = adqt::widgets::AdMessage::Type;
    const snow_shot::storage::TextRecognitionSettings settings;
    const auto formatting = settings.defaultFormatting();
    const auto restore = qScopeGuard([&] { settings.setDefaultFormatting(formatting); });
    require(settings.setDefaultFormatting(QStringLiteral("smart")), "hold paragraph formatting");
    enum class Case { Fast, Slow, DelayedModel, Cached, Failure, Cancelled, Superseded, Shutdown };
    for (const auto test : {Case::Fast, Case::Slow, Case::DelayedModel, Case::Cached, Case::Failure,
                            Case::Cancelled, Case::Superseded, Case::Shutdown}) {
        PendingRecognition provider;
        provider.modelsReady = test != Case::DelayedModel;
        auto session = std::make_unique<Session>(&provider, nullptr, nullptr,
                                                 ScreenshotRecognitionSessionActions{});
        const auto image = fixture();
        session->setTarget({QStringLiteral("loading"), image, image.rect()});
        session->activate(Session::Mode::Text);
        require(provider.requests == 1, "start foreground text recognition");
        if (test == Case::Cached)
            provider.completeSplitWord(image.rect());
        const auto publication =
            ScreenshotClipboardService::reservePublication(QApplication::clipboard());
        session->detachForCopy(ScreenshotRecognitionCopy::SourceText, false, publication);
        bool finished = false;
        session->prepareBackgroundCopy([&](auto, const QString&) {
            require(desktopMessages(Type::Loading).isEmpty(), "dismiss Loading before delivery");
            finished = true;
        });
        Access::start(*session);
        require(desktopMessages(Type::Loading).isEmpty(), "no Loading before the deadline");
        if (test == Case::Fast)
            provider.completeSplitWord(image.rect());
        Access::expireDelay(*session);
        if (test == Case::DelayedModel) {
            require(desktopMessages(Type::Loading).isEmpty(),
                    "model preparation alone stays quiet after the deadline");
            provider.modelsReady = true;
            Access::pollModelReadiness(*session);
            require(provider.requests == 1 && session->busy(Session::Mode::Text) && !finished,
                    "model readiness resumes the original pending OCR request");
        }
        if (test == Case::Cached || test == Case::Fast) {
            require(provider.paragraphs && !finished && desktopMessages(Type::Loading).isEmpty(),
                    "slow formatting cannot trigger Loading for cached or fast recognition");
            session->cancelFullTextCopy();
            continue;
        }
        require(desktopMessages(Type::Loading) == QStringList{QStringLiteral("Recognizing text")},
                "show one desktop Loading message once both the deadline and model are ready");
        if (test == Case::Slow)
            checkBackgroundMessageLanguage(*session);
        if (test == Case::Slow || test == Case::DelayedModel) {
            provider.completeSplitWord(image.rect());
            require(provider.paragraphs && !finished && desktopMessages(Type::Loading).isEmpty(),
                    "dismiss Loading as soon as OCR hands off to formatting");
            session->cancelFullTextCopy();
        } else if (test == Case::Failure) {
            provider.complete({nullptr, QStringLiteral("Failed")});
        } else if (test == Case::Cancelled) {
            session->cancelFullTextCopy();
        } else if (test == Case::Superseded) {
            static_cast<void>(
                ScreenshotClipboardService::reservePublication(QApplication::clipboard()));
            waitUntil([&] { return finished; }, "retire superseded OCR without a provider reply");
        } else {
            session.reset();
        }
        require(finished == (test != Case::Shutdown) && desktopMessages(Type::Loading).isEmpty(),
                "all terminal paths retire the message, including silent teardown");
    }
}

#if !SNOW_SHOT_EDITION_MINI
void backgroundToolMessages() {
    using Session = ScreenshotRecognitionSessionController;
    using Mode = Session::Mode;
    using Access = ScreenshotRecognitionCopyTestAccess;
    using Type = adqt::widgets::AdMessage::Type;
    class PendingBarcode final : public ScreenshotQrRecognitionPort {
      public:
        RequestToken recognize(QImage, QObject*, Completion, ScreenshotQrRecognitionMode) override {
            return 1;
        }
        void cancel(RequestToken) override {}
    } barcode;
    const snow_shot::storage::ScreenshotRecognitionModelSettings models;
    const auto table = models.tableModel();
    const auto latex = models.latexModel();
    const auto restore = qScopeGuard([&] {
        models.setTableModel(table);
        models.setLatexModel(latex);
    });
    require(models.setTableModel(screenshotDedicatedRecognitionModelId()) &&
                models.setLatexModel(screenshotDedicatedRecognitionModelId()),
            "use dedicated providers without waiting for model discovery");
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "hold recognition requests locally");
    SnowShotApiClient api(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    const QList<QPair<Mode, QString>> cases{
        {Mode::Table, QStringLiteral("Recognizing table")},
        {Mode::Document, QStringLiteral("Recognizing document")},
        {Mode::Latex, QStringLiteral("Recognizing LaTeX formula")},
        {Mode::Qr, QStringLiteral("Recognizing barcode")}};
    for (const auto& [mode, label] : cases) {
        Session session(nullptr, &barcode, &api, {});
        const auto image = fixture();
        session.setTarget({QStringLiteral("pending-tool"), image, image.rect()});
        session.activate(mode);
        require(session.busy(mode), "hold the active tool request");
        const auto publication =
            ScreenshotClipboardService::reservePublication(QApplication::clipboard());
        session.detachForCopy(ScreenshotRecognitionCopy::Result, false, publication);
        session.prepareBackgroundCopy([](auto, const QString&) {});
        Access::start(session);
        Access::expireDelay(session);
        require(desktopMessages(Type::Loading) == QStringList{label},
                "the desktop message names the background tool");
        session.cancelFullTextCopy();
        require(desktopMessages(Type::Loading).isEmpty(), "cancel only the current tool message");
    }
}
#endif

void silentOcrPreservesOversizedSelection() {
    using Access = ScreenshotControllerTestAccess;
    using Action = ScreenshotController::CaptureAction;
    using Origin = ScreenshotController::CaptureOrigin;
    using Shortcut = snow_shot::presentation::GlobalShortcutAction;
    const snow_shot::storage::SilentExecutionSettings silent;
    const snow_shot::storage::ScreenshotToolbarSettings toolbar;
    constexpr auto kind = snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools;
    const auto original = toolbar.layout(kind);
    const auto restore = qScopeGuard([&] { toolbar.setLayout(kind, original); });
    const auto ocr = QStringLiteral("text-recognition");
    const auto copy = QStringLiteral("copy");
    require(toolbar.setLayout(kind, {{{ocr, copy}}, {}}) &&
                silent.setScenarios({QStringLiteral("global_shortcuts")}),
            "enable silent global shortcuts with OCR behind Copy");
    for (const bool launching : {true, false}) {
        PendingRecognition provider;
        ScreenshotController controller(nullptr, nullptr, &provider);
        QImage image(3840, 2161, QImage::Format_RGB32);
        image.fill(Qt::white);
        ScreenshotSelectionParams params;
        params.selection = image.rect();
        Access::prepareSelection(controller, std::move(image), params);
        const QPointer<ScreenshotOverlayWindow> overlay = Access::presentSelection(controller);
        Access::confirmCaptureSelection(controller,
                                        launching ? Action::RecognizeTextAndCopy : Action::None,
                                        Origin::GlobalShortcut);
        if (!launching)
            require(controller.handleActiveScreenshotShortcut(Shortcut::ScreenshotOcrCopy),
                    "the disabled shortcut is consumed by the active capture");
        require(overlay && overlay->isVisible() &&
                    Access::interaction(controller).movingSelection() &&
                    Access::selection(controller).pixelSelection() == params.selection &&
                    !visibleRecognitionWindow() && provider.requests == 0,
                "silent OCR obeys the pixel limit and leaves the selection editable");
        require(actionStack(controller, ocr)->property("screenshotToolbarItemId") == copy,
                "an oversized selection cannot change the stack through either OCR shortcut");
    }
}

adqt::widgets::AdButton* textRecognitionButton(ScreenshotToolPalette& palette) {
    for (auto* button : palette.findChildren<adqt::widgets::AdButton*>()) {
        if (button->isVisible() &&
            button->property("screenshotToolbarItemId") == QStringLiteral("text-recognition"))
            return button;
    }
    return nullptr;
}

void silentOcrToolbarAcrossCaptures() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::SilentExecutionSettings silent;
    const snow_shot::storage::ScreenshotSettings settings;
    require(silent.setScenarios({}) && settings.setAutoExecuteAfterTextRecognition(
                                           QStringLiteral("copy_text_and_end_screenshot")),
            "enable silent copy and end after text recognition");

    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    for (const auto& text : {QStringLiteral("First"), QStringLiteral("Second")}) {
        Access::prepareSelection(controller, fixture(), params);
        Access::presentSelection(controller);
        // Reuse the toolbar reset by capture teardown. confirmCaptureSelection resets it again.
        Access::overlayInput(controller).confirmSelection();
        QPointer<ScreenshotToolPalette> palette = Access::toolbar(controller)->palette();
        require(palette->activeTool() == ScreenshotToolPalette::Tool::Move,
                "a new capture must not inherit the previous silent OCR selection");
        auto* ocr = textRecognitionButton(*palette);
        require(ocr && ocr->isEnabled(), "find the visible Text recognition button");
        const auto requests = provider.requests;
        ocr->click();
        require(Access::interaction(controller).inactive() && !visibleRecognitionWindow() &&
                    palette && palette->activeTool() == ScreenshotToolPalette::Tool::Move,
                "silent OCR must leave the capture inactive and its toolbar reset");
        waitUntil([&] { return provider.requests == requests + 1 && provider.target; },
                  "one click must start a new recognition request");
        provider.completeText(params.selection, text);
        waitUntil([&] { return QApplication::clipboard()->text() == text; },
                  "each silent toolbar request must copy its own result");
    }
}

void rejectedOcrClosesCapture() {
    using Access = ScreenshotControllerTestAccess;
    using Tool = ScreenshotToolPalette::Tool;
    require(snow_shot::storage::ScreenshotSettings().setAutoExecuteAfterTextRecognition(
                QStringLiteral("copy_text_and_end_screenshot")),
            "enable silent OCR for the queue rejection test");
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
    auto* palette = Access::toolbar(controller)->palette();
    require(palette->activateToolShortcut(Tool::Shape) &&
                Access::interaction(controller).activeTool() == ScreenshotActiveTool::Shape,
            "start with a drawing tool selected");
    auto* ocr = textRecognitionButton(*palette);
    require(ocr && ocr->isEnabled(), "find Text recognition while drawing");

    auto& coordinator = ScreenshotExportCoordinator::shared();
    waitUntil([&] { return coordinator.pendingJobCount() == 0; }, "start with an empty queue");
    auto* clipboard = QApplication::clipboard();
    clipboard->setText(QStringLiteral("Before rejection"));
    {
        SaturatedExportQueue busy(controller);
        ocr->click();
        // The detached copy submits its render on the next event loop turn.
        waitUntil(
            [] {
                return desktopMessages(adqt::widgets::AdMessage::Type::Error)
                    .contains(QStringLiteral("The screenshot export queue is full"));
            },
            "queue rejection reports a desktop error");
    }
    waitUntil([&] { return coordinator.pendingJobCount() == 0; }, "release the export queue");
    require(provider.requests == 0 && Access::interaction(controller).inactive() &&
                clipboard->text() == u"Before rejection",
            "queue rejection closes capture and leaves the clipboard intact");
}

void recognitionUsesRectangularSelection() {
    using Access = ScreenshotControllerTestAccess;
    using Tool = ScreenshotToolPalette::Tool;
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider);
    auto image = fixture();
    image.fill(Qt::white);
    const QRect first(10, 10, 30, 60);
    const QRect second(80, 10, 30, 60);
    const QRect bounds = first.united(second);
    image.setPixelColor(bounds.topLeft(), Qt::red);
    image.setPixelColor(bounds.center(), Qt::blue);
    ScreenshotSelectionParams params;
    params.selection = first;
    params.radius = 12;
    Access::prepareSelection(controller, image, params);
    Access::setCursorPatch(controller, image.copy(0, 0, 3, 3), {20, 20});
    auto& selection = Access::selection(controller);
    selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
    selection.setSelectionRect(second);
    selection.commitRegionOperation();
    selection.setLayoutCompaction({true, 3});
    const auto revision = selection.changeRevision();
    const auto firstId = selection.regionAt(first.center());
    const auto secondId = selection.regionAt(second.center());
    auto* overlay = Access::presentSelection(controller);
    const QColor borderColor(184, 28, 136);
    overlay->setScreenshotSelectionBorderColor(borderColor);
    auto* palette = Access::toolbar(controller)->palette();
    const auto mask = [&] {
        QImage pixels(image.size(), QImage::Format_ARGB32_Premultiplied);
        pixels.fill(Qt::transparent);
        QPainter painter(&pixels);
        overlay->canvas()->customRenderer()->renderAfterCanvas(
            painter, {pixels.rect(), pixels.rect(), {}, 1.0});
        painter.end();
        return pixels;
    };
    const auto original = mask();
    require(firstId && secondId && firstId != secondId && selection.cornerRadius() == 12 &&
                original.pixelColor(bounds.topLeft()).alpha() > 0 &&
                original.pixelColor(bounds.center()).alpha() > 0,
            "the original selection has two editable regions separated by a masked gap");
    require(palette->activateToolShortcut(Tool::Ocr) && visibleRecognitionWindow(),
            "open recognition for a rounded multi-region selection");
    require(provider.requests == 1 && provider.image == image.copy(bounds),
            "recognition reads the full rectangle including corners and the gap");
    auto& commands = Access::commands(controller);
    commands.addScreenshotRegion();
    commands.subtractScreenshotRegion();
    commands.setScreenshotRegionType(int(ScreenshotRegionType::Freehand));
    commands.setLayoutCompaction(false, 0);
    commands.setSelectionBackgroundOpacityPercent(70);
    const auto checkViewport = [&] {
        const auto active = mask();
        require(overlay->screenshotSelection() == bounds &&
                    overlay->screenshotSelectionBorderVisible() &&
                    !overlay->screenshotSelectionHandlesVisible() &&
                    active.pixelColor(bounds.topLeft() - QPoint(1, 1)) == borderColor &&
                    active.pixelColor(bounds.topLeft() - QPoint(2, 2)) == active.pixelColor(1, 1) &&
                    active.pixelColor(bounds.topLeft()).alpha() == 0 &&
                    active.pixelColor(bounds.center()).alpha() == 0 &&
                    active.pixelColor(1, 1).alpha() > 0 && selection.changeRevision() == revision,
                "recognition exposes only the bounding rectangle without editing the selection");
    };
    checkViewport();
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    require(palette->activateToolShortcut(Tool::TextTranslation), "switch to translation");
    checkViewport();
#endif
    const auto active = palette->activeTool();
    require(active && palette->activateToolShortcut(*active) &&
                Access::interaction(controller).moveToolActive() && mask() == original &&
                selection.changeRevision() == revision &&
                selection.regionAt(first.center()) == firstId &&
                selection.regionAt(second.center()) == secondId,
            "toggling recognition off restores the rounded mask and both edit targets");

    require(palette->activateToolShortcut(Tool::Ocr), "reopen recognition");
    provider.completeText(bounds, QStringLiteral("Cached text"));
    auto* ocr = controller.findChild<ScreenshotOcrController*>();
    waitUntil([&] { return ocr && ocr->hasTextResult(); }, "cache the completed recognition");
    const auto requests = provider.requests;
    const auto source = ocr->imageSnapshot();
    require(source && source->image.constBits() == provider.image.constBits(),
            "recognition and export share the source image");
    require(commands.setScreenshotCursorVisible(!commands.screenshotCursorVisible()) &&
                !ocr->active() && !visibleRecognitionWindow() &&
                Access::interaction(controller).moveToolActive() &&
                overlay->screenshotSelectionBorderVisible() && mask() == original,
            "changing capture pixels exits recognition and restores the editable mask");
    commands.setOcrTool();
    require(provider.requests == requests + 1, "cursor changes invalidate recognition");
    provider.completeText(bounds, QStringLiteral("Updated text"));
    waitUntil([&] { return ocr->hasTextResult(); }, "cache the updated recognition");
    commands.setMoveTool();
    selection.setSelectionRect(bounds);
    commands.setOcrTool();
    const auto reopened = ocr->imageSnapshot();
    require(ocr->hasTextResult() && provider.requests == requests + 1 && reopened &&
                reopened->image.constBits() == provider.image.constBits(),
            "changing only the mask at identical bounds reuses recognition and its pixels");
}

void pinsOnlyReuseMatchingRecognition() {
    using Access = ScreenshotControllerTestAccess;
    enum class Case { Rectangle, Gap, GapAfterMove, Rounded, Moved };
    for (auto scenario :
         {Case::Rectangle, Case::Gap, Case::GapAfterMove, Case::Rounded, Case::Moved}) {
        PendingRecognition provider;
        ScreenshotController controller(nullptr, nullptr, &provider);
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 100, 60);
        if (scenario == Case::Gap || scenario == Case::GapAfterMove)
            params.region = QRegion(QRect(10, 10, 30, 60)).united(QRect(80, 10, 30, 60));
        if (scenario == Case::Rounded)
            params.radius = 12;
        Access::prepareSelection(controller, fixture(), params);
        Access::presentSelection(controller);
        auto& commands = Access::commands(controller);
        commands.setOcrTool();
        require(provider.requests == 1, "start OCR before pinning");
        auto result = std::make_shared<ScreenshotOcrPresentation>();
        result->selection = params.selection;
        result->lines.push_back(
            {QStringLiteral("Gap"), 1.0, {{43, 16}, {76, 16}, {76, 29}, {43, 29}}});
        result->prepareForRendering();
        provider.complete({result});
        auto* ocr = controller.findChild<ScreenshotOcrController*>();
        waitUntil([&] { return ocr && ocr->hasTextResult(); }, "finish OCR before pinning");
        if (scenario == Case::GapAfterMove || scenario == Case::Moved)
            commands.setMoveTool();
        if (scenario == Case::Moved)
            Access::selection(controller).setSelectionRect(params.selection.translated(4, 0));
        commands.pinSelectionToScreen();
        waitUntil([&] { return visiblePins().size() == 1 && !Access::exportActive(controller); },
                  "the direct pin is ready");
        const auto pin = visiblePins().first()->persistenceSnapshot();
        const auto cached =
            decodeScreenshotPinnedRecognition(pin.recognitionResults, QApplication::font());
        const bool reusable = scenario == Case::Rectangle;
        require(cached.text.has_value() == reusable && pin.recognitionVisible == reusable,
                "only matching, unmasked pins inherit the recognition cache and visibility");
        if (params.region)
            require(pin.image.pixelColor(50, 10).alpha() == 0, "the pinned gap stays masked");
        closePins();
    }
}

void recognitionWindowShowCanSupersedeActivation() {
    using Access = ScreenshotControllerTestAccess;
    using Tool = ScreenshotToolPalette::Tool;
    struct OnShow final : QObject {
        std::function<void()> action;
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (action && event->type() == QEvent::Show &&
                qobject_cast<ScreenshotRecognitionWindow*>(watched)) {
                auto run = std::exchange(action, {});
                run();
            }
            return false;
        }
    };

    enum class Scenario { Cancel, SwitchTool, CancelReusedWindow };
    for (auto scenario : {Scenario::Cancel, Scenario::SwitchTool, Scenario::CancelReusedWindow}) {
        const bool cancel = scenario != Scenario::SwitchTool;
        PendingRecognition provider;
        ScreenshotController controller(nullptr, nullptr, &provider);
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 60, 40);
        Access::prepareSelection(controller, fixture(), params);
        Access::presentSelection(controller);
        Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
        QPointer<ScreenshotToolPalette> palette = Access::toolbar(controller)->palette();
        if (cancel)
            require(palette->activateToolShortcut(Tool::Shape), "select Shape before OCR");
        if (scenario == Scenario::CancelReusedWindow) {
            require(palette->activateToolShortcut(Tool::Ocr) && visibleRecognitionWindow(),
                    "open the initial recognition surface");
            visibleRecognitionWindow()->hide();
        }
        const auto requests = provider.requests;
        OnShow observer;
        observer.action = [&] {
            if (cancel)
                controller.mcpCancelCapture();
            else
                require(palette->activateToolShortcut(Tool::Shape), "switch tools during Show");
        };
        qApp->installEventFilter(&observer);
        // A direct OCR request reuses the surface instead of toggling the toolbar off.
        if (scenario == Scenario::CancelReusedWindow)
            controller.findChild<ScreenshotOcrController*>()->activate();
        else
            require(palette->activateToolShortcut(Tool::Ocr), "request interactive OCR");
        qApp->removeEventFilter(&observer);
        require(!observer.action && provider.requests == requests && !visibleRecognitionWindow(),
                "superseded OCR must discard its window without starting recognition");
        if (cancel) {
            require(Access::interaction(controller).inactive() && controller.captureAvailable() &&
                        (!palette || palette->activeTool() == Tool::Move),
                    "a cancelled capture must stay inactive and ready for the next capture");
        } else {
            require(Access::interaction(controller).activeTool() == ScreenshotActiveTool::Shape &&
                        palette && palette->activeTool() == Tool::Shape,
                    "the newer tool selection must survive OCR window presentation");
        }
    }
}

void cancellationDuringRecognitionTeardownWins() {
    using Access = ScreenshotControllerTestAccess;
    using Tool = ScreenshotToolPalette::Tool;
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
    QPointer<ScreenshotToolPalette> palette = Access::toolbar(controller)->palette();
    require(palette->activateToolShortcut(Tool::Ocr) && visibleRecognitionWindow(),
            "activate OCR before switching to a drawing tool");
    QObject::connect(visibleRecognitionWindow(), &QObject::destroyed, &controller,
                     [&] { controller.mcpCancelCapture(); });
    require(palette->activateToolShortcut(Tool::Shape), "dispatch Shape while leaving OCR");
    require(Access::interaction(controller).inactive() && controller.captureAvailable() &&
                (!palette || palette->activeTool() == Tool::Move),
            "a drawing command cannot resume a capture cancelled while leaving OCR");
    auto* ocr = controller.findChild<ScreenshotOcrController*>();
    require(ocr, "the capture retains the recognition controller for reuse");
    ocr->activate();
    require(!ocr->active() && !visibleRecognitionWindow() && provider.requests == 1,
            "a retired capture cannot launch a new recognition surface");
    QString error;
    require(!controller.mcpSetTool(QStringLiteral("rectangle"), &error) &&
                Access::interaction(controller).inactive(),
            "a stale tool request cannot reactivate an ended capture");
}

void queuedRecognitionDuringTeardownRestartsOcr() {
    using Access = ScreenshotControllerTestAccess;
    using Tool = ScreenshotToolPalette::Tool;
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
    auto* palette = Access::toolbar(controller)->palette();
    require(palette->activateToolShortcut(Tool::Ocr) && visibleRecognitionWindow(),
            "activate OCR before switching to Move");
    QObject::connect(visibleRecognitionWindow(), &QObject::destroyed, &controller, [&] {
        QString error;
        require(controller.mcpSetTool(QStringLiteral("text_translation"), &error) &&
                    controller.mcpSetTool(QStringLiteral("ocr"), &error),
                "replace a queued translation with OCR during window teardown");
    });
    require(palette->activateToolShortcut(Tool::Move) &&
                Access::interaction(controller).moveToolActive() &&
                palette->activeTool() == Tool::Move && !visibleRecognitionWindow(),
            "the current Move transition finishes before the queued request runs");
    waitUntil([&] { return provider.requests == 2 && visibleRecognitionWindow(); },
              "the queued command starts a new recognition session");
    require(Access::interaction(controller).activeTool() == ScreenshotActiveTool::Ocr &&
                palette->activeTool() == Tool::Ocr,
            "the replacement recognition window owns the active tool");
}

void failedRecognitionRestoresToolbar() {
    using Access = ScreenshotControllerTestAccess;
    using Tool = ScreenshotToolPalette::Tool;
    using Mode = ScreenshotOcrController::Mode;
    namespace edition = snow_shot::app::edition;
    struct Request {
        Tool tool;
        Mode mode;
        bool enabled;
    };
    constexpr Request requests[] = {
        {Tool::Ocr, Mode::Text, true},
        {Tool::TextTranslation, Mode::Text, edition::textTranslation},
        {Tool::Document, Mode::Document, edition::documentRecognition},
        {Tool::Table, Mode::Table, edition::tableRecognition},
        {Tool::Qr, Mode::Qr, edition::qrRecognition},
        {Tool::Latex, Mode::Latex, edition::latexRecognition},
        {Tool::Markdown, Mode::Markdown, edition::imageConversion},
        {Tool::Html, Mode::Html, edition::imageConversion},
    };
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_QR_RECOGNITION
    const snow_shot::storage::ScreenshotToolbarSettings settings;
    const auto previousTableQrTool = settings.tableQrTool();
#endif
    for (const auto& [tool, mode, enabled] : requests) {
        if (!enabled)
            continue;
        PendingRecognition provider;
        ScreenshotController controller(nullptr, nullptr, &provider);
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 60, 40);
        // A valid selection without its overlay cannot present a recognition window.
        Access::prepareSelection(controller, fixture(), params);
        auto* toolbar = Access::toolbar(controller);
        toolbar->setRecognitionEnabled(true);
        auto* palette = toolbar->palette();
        const auto ocr = QStringLiteral("text-recognition");
        if (tool == Tool::Ocr)
            toolbar->setActionToolsLayout({{{ocr, QStringLiteral("copy")}}, {}});
        for (const auto previous : {Tool::Move, Tool::SpeechBubble}) {
            if (previous != Tool::Move)
                require(palette->activateToolShortcut(previous), "select a drawing tool");
            const auto previousInteraction = Access::interaction(controller).activeTool();
            require(palette->activateToolShortcut(tool), "dispatch the recognition request");
            const auto* recognition = controller.findChild<ScreenshotOcrController*>();
            require(recognition && recognition->mode() == mode && !recognition->active(),
                    "the requested recognition mode must reach the controller and fail");
            require(!visibleRecognitionWindow() && provider.requests == 0 &&
                        Access::interaction(controller).activeTool() == previousInteraction &&
                        palette->activeTool() == previous,
                    "failed recognition must preserve the current tool");
            if (tool == Tool::Ocr)
                require(actionStack(controller, ocr)->property("screenshotToolbarItemId") ==
                            QStringLiteral("copy"),
                        "failed OCR leaves the stack on Copy");
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION || SNOW_SHOT_ENABLE_QR_RECOGNITION
            require(settings.tableQrTool() == previousTableQrTool,
                    "failed recognition must preserve the remembered group entry");
#endif
        }
        if (tool == Tool::Ocr || tool == Tool::TextTranslation) {
            Access::presentSelection(controller);
            require(palette->activateToolShortcut(tool) && provider.requests == 1 &&
                        visibleRecognitionWindow() && palette->activeTool() == tool,
                    "the first retry with an overlay must activate the requested tool");
            if (tool == Tool::Ocr)
                require(actionStack(controller, ocr)->property("screenshotToolbarItemId") == ocr,
                        "successful interactive OCR selects its stack entry");
            require(palette->activateToolShortcut(tool) && !visibleRecognitionWindow() &&
                        Access::interaction(controller).moveToolActive() &&
                        palette->activeTool() == Tool::Move,
                    "repeating a committed recognition tool must still toggle it off");
        }
    }
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
void stackedOcrAcrossCaptures() {
    using Access = ScreenshotControllerTestAccess;
    using Tool = ScreenshotToolPalette::Tool;
    using Shortcut = snow_shot::presentation::GlobalShortcutAction;
    namespace layout = snow_shot::presentation::toolbar_layout;
    const snow_shot::storage::ScreenshotSettings settings;
    const snow_shot::storage::ScreenshotToolbarSettings toolbar;
    const snow_shot::storage::DrawingSettings drawing;
    constexpr auto kind = snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools;
    const auto original = toolbar.layout(kind);
    const auto previousFollowUp = settings.autoExecuteAfterTextRecognition();
    const bool alwaysFirst = drawing.alwaysShowFirstToolbarGroupButton();
    const auto restore = qScopeGuard([&] {
        toolbar.setLayout(kind, original);
        settings.setAutoExecuteAfterTextRecognition(previousFollowUp);
        drawing.setAlwaysShowFirstToolbarGroupButton(alwaysFirst);
    });
    const auto ocr = QStringLiteral("text-recognition");
    const auto translation = QStringLiteral("text-translation");
    const auto clickOption = [](adqt::widgets::AdButton* trigger, const QString& item) {
        if (trigger->property("screenshotToolbarItemId") == item) {
            trigger->click();
            return;
        }
        auto* popover = trigger->findChild<adqt::widgets::AdPopover*>();
        require(popover, "the text stack has a popover");
        popover->show();
        auto* content = popover->contentWidget();
        auto* option = content ? content->findChild<adqt::widgets::AdButton*>(
                                     QStringLiteral("screenshotActionToolGroupOption-") + item)
                               : nullptr;
        require(option && option->isVisible() && option->isEnabled(), "text option is available");
        option->click();
    };
    const auto copyAndEnd = QStringLiteral("copy_text_and_end_screenshot");
    struct Scenario {
        QStringList order;
        QString followUp;
        std::optional<Shortcut> shortcut;
        bool fixed = false;
    };
    for (const auto& [order, followUp, shortcut, fixed] :
         {Scenario{{translation, ocr}, copyAndEnd, {}},
          Scenario{{ocr, translation}, copyAndEnd, {}},
          Scenario{{ocr, translation}, QStringLiteral("no_action"), Shortcut::ScreenshotOcrCopy},
          Scenario{{ocr, translation},
                   QStringLiteral("quick_copy_text_and_end_screenshot"),
                   Shortcut::ScreenshotOcr},
          Scenario{{ocr, translation}, copyAndEnd, {}, true}}) {
        require(toolbar.setLayout(kind, {{order}, {}}) &&
                    drawing.setAlwaysShowFirstToolbarGroupButton(fixed) &&
                    settings.setAutoExecuteAfterTextRecognition(followUp),
                "configure stacked translation and OCR");
        PendingRecognition provider;
        ScreenshotController controller(nullptr, nullptr, &provider);
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 60, 40);
        const auto capture = [&] {
            Access::prepareSelection(controller, fixture(), params);
            Access::presentSelection(controller);
            Access::overlayInput(controller).confirmSelection();
            QCoreApplication::processEvents();
            return actionStack(controller, ocr);
        };
        auto* trigger = capture();
        clickOption(trigger, translation);
        require(Access::toolbar(controller)->palette()->activeTool() == Tool::TextTranslation,
                "first capture activates translation");
        controller.mcpCancelCapture();
        trigger = capture();
        require(trigger->property("screenshotToolbarItemId") == translation,
                "second capture starts on translation");
        const auto before = provider.requests;
        QApplication::clipboard()->clear();
        if (shortcut) {
            require(controller.handleActiveScreenshotShortcut(*shortcut),
                    "request background OCR through a shortcut");
        } else {
            clickOption(trigger, ocr);
        }
        require(Access::interaction(controller).inactive() && !visibleRecognitionWindow(),
                "background OCR closes without opening an editor");
        waitUntil([&] { return provider.requests == before + 1 && provider.target; },
                  "one detached OCR request starts");
        provider.completeText(params.selection, QStringLiteral("Second capture"));
        waitUntil([] { return QApplication::clipboard()->text() == u"Second capture"; },
                  "the second capture publishes its own result");
        trigger = capture();
        const auto icon = fixed ? layout::Icon::TextTranslation : layout::Icon::TextRecognition;
        require(trigger->property("screenshotToolbarItemId") == (fixed ? translation : ocr) &&
                    trigger->iconRef().descriptor() == layout::icon(icon).descriptor() &&
                    !trigger->busy() &&
                    Access::toolbar(controller)->palette()->activeTool() == Tool::Move,
                "third capture shows the last OCR command unless the first button is fixed");
        controller.mcpCancelCapture();
    }
}
#endif

void directOcrDoesNotPrepareEditingUi() {
    using Access = ScreenshotControllerTestAccess;
    using Action = ScreenshotController::CaptureAction;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto saved = settings.autoExecuteAfterTextRecognition();
    const snow_shot::storage::ScreenshotToolbarSettings toolbar;
    constexpr auto kind = snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools;
    const auto original = toolbar.layout(kind);
    const auto ocr = QStringLiteral("text-recognition");
    const auto restore = qScopeGuard([&] {
        settings.setAutoExecuteAfterTextRecognition(saved);
        toolbar.setLayout(kind, original);
    });
    struct Case {
        Action action;
        bool replaceStack;
    };
    for (const auto& [action, replaceStack] :
         {Case{Action::RecognizeText, false}, Case{Action::RecognizeTextAndCopy, false},
          Case{Action::RecognizeTextAndCopy, true}}) {
        require(toolbar.setLayout(kind, {{{ocr, QStringLiteral("copy")}}, {}}),
                "start with Copy as the text stack's main button");
        require(settings.setAutoExecuteAfterTextRecognition(
                    action == Action::RecognizeText
                        ? QStringLiteral("quick_copy_text_and_end_screenshot")
                        : QStringLiteral("no_action")),
                "configure a direct OCR command");
        PendingRecognition provider;
        ScreenshotController controller(nullptr, nullptr, &provider);
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 60, 40);
        Access::prepareSelection(controller, fixture(), params);
        Access::presentSelection(controller);
        require(!Access::hasToolbar(controller), "begin selection without a toolbar");
        Access::confirmCaptureSelection(controller, action,
                                        ScreenshotController::CaptureOrigin::GlobalShortcut);
        require(Access::interaction(controller).inactive() && !Access::hasToolbar(controller),
                "direct OCR dispatch closes the capture without creating an editing toolbar");
        waitUntil([&] { return provider.requests == 1; }, "start detached recognition");
        static_cast<void>(
            ScreenshotClipboardService::reservePublication(QApplication::clipboard()));
        waitUntil([&] { return !controller.blocksMemoryTrimming(); },
                  "a newer reservation releases detached recognition without waiting on OCR");
        if (replaceStack)
            require(toolbar.setLayout(kind, {{{ocr, QStringLiteral("cancel")}}, {}}),
                    "replace the stack before the toolbar is created");
        require(actionStack(controller, ocr)->property("screenshotToolbarItemId") ==
                    (replaceStack ? QStringLiteral("cancel") : ocr),
                "the first toolbar remembers direct OCR only in the original stack");
    }
}

void silentRecognition() {
    using Access = ScreenshotControllerTestAccess;
    using Action = ScreenshotController::CaptureAction;
    using Origin = ScreenshotController::CaptureOrigin;
    using Type = adqt::widgets::AdMessage::Type;
    const snow_shot::storage::SilentExecutionSettings silent;
    const snow_shot::storage::ScreenshotSettings settings;
    require(
        silent.setScenarios({QStringLiteral("global_shortcuts"), QStringLiteral("global_mouse")}) &&
            snow_shot::storage::TextRecognitionSettings().setDefaultFormatting(
                QStringLiteral("keep")),
        "enable silent capture scenarios and deterministic recognition formatting");
    enum class Case {
        Shortcut,
        ShortcutWithoutMinimalMode,
        Mouse,
        Automatic,
        QuickAutomatic,
        InFlight,
        Empty,
        Failure,
        Superseded,
        NewCopy,
        SupersededFailure
    };
    for (auto test : {Case::Shortcut, Case::ShortcutWithoutMinimalMode, Case::Mouse,
                      Case::Automatic, Case::QuickAutomatic, Case::InFlight, Case::Empty,
                      Case::Failure, Case::Superseded, Case::NewCopy, Case::SupersededFailure}) {
        adqt::widgets::AdMessageService::destroyAll();
        auto* clipboard = QApplication::clipboard();
        clipboard->setText(QStringLiteral("Before OCR"));
        require(silent.setMinimalMode(test != Case::ShortcutWithoutMinimalMode),
                "exercise the same background copy with either capture interface");
        require(settings.setAutoExecuteAfterTextRecognition(
                    test == Case::Automatic ? QStringLiteral("copy_text_and_end_screenshot")
                    : test == Case::QuickAutomatic
                        ? QStringLiteral("quick_copy_text_and_end_screenshot")
                        : QStringLiteral("no_action")),
                "configure the OCR follow-up");
        PendingRecognition provider;
        ScreenshotController controller(nullptr, nullptr, &provider);
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 60, 40);
        if (test == Case::Shortcut) {
            params.region = QRegion(QRect(10, 10, 20, 40)).united(QRect(50, 10, 20, 40));
            params.radius = 8;
        }
        Access::prepareSelection(controller, fixture(), params);
        const QPointer<ScreenshotOverlayWindow> overlay = Access::presentSelection(controller);
        require(overlay && overlay->isVisible(), "region selection is visible before silent OCR");
        QElapsedTimer backgroundTime;
        if (test == Case::Automatic || test == Case::InFlight) {
            Access::confirmCaptureSelection(controller, Action::None);
            Access::commands(controller).setOcrTool();
            if (test == Case::InFlight) {
                require(visibleRecognitionWindow() && provider.requests == 1,
                        "interactive OCR owns a pending job");
                backgroundTime.start();
                require(controller.handleActiveScreenshotShortcut(
                            snow_shot::presentation::GlobalShortcutAction::ScreenshotOcrCopy),
                        "a global copy-after-OCR shortcut claims the in-flight selection");
            }
        } else if (test == Case::Mouse) {
            QObject::connect(
                &controller, &ScreenshotController::globalMouseSampleRequested, &controller,
                [&](quint64 id, bool terminal) {
                    require(terminal, "initial selection samples include an early gesture release");
                    controller.finishGlobalMouseCapture(id, params.selection.bottomRight());
                });
            Access::prepareGlobalMouseSelection(controller, Action::RecognizeTextAndCopy, 7,
                                                params.selection.topLeft());
        } else {
            Access::confirmCaptureSelection(
                controller,
                test == Case::QuickAutomatic ? Action::RecognizeText : Action::RecognizeTextAndCopy,
                Origin::GlobalShortcut);
        }
        require(Access::interaction(controller).inactive() && (!overlay || !overlay->isVisible()) &&
                    !visibleRecognitionWindow() && clipboard->text() == u"Before OCR" &&
                    desktopMessages(Type::Success).isEmpty() && controller.blocksMemoryTrimming(),
                "the interface closes before the detached job publishes");
        if (test == Case::Shortcut) {
            QImage nextCapture = fixture();
            nextCapture.fill(Qt::blue);
            Access::prepareSelection(controller, std::move(nextCapture), params);
            Access::presentSelection(controller);
        }
        waitUntil([&] { return provider.requests == 1 && provider.target; },
                  "the detached job delivers its frozen pixels to recognition");
        require(provider.rendering == ScreenshotOcrRendering::None,
                "detached OCR skips text and background rendering even for a reused request");
        require(provider.image == fixture().copy(params.selection),
                "detached OCR reads the full rectangle from the original capture");
        if (test == Case::InFlight) {
            waitUntil([] { return !desktopMessages(Type::Loading).isEmpty(); },
                      "the background deadline fires while the request is held");
            require(backgroundTime.elapsed() >= 200 &&
                        desktopMessages(Type::Loading) ==
                            QStringList{QStringLiteral("Recognizing text")},
                    "a transferred OCR request gets a full 200 ms background delay");
        }
        const bool superseded = test == Case::Superseded || test == Case::SupersededFailure;
        if (superseded)
            clipboard->setText(QStringLiteral("Newer clipboard"));
        if (test == Case::NewCopy)
            static_cast<void>(ScreenshotClipboardService::reservePublication(clipboard));
        auto presentation = std::make_shared<ScreenshotOcrPresentation>();
        presentation->selection = params.selection;
        if (test != Case::Empty)
            presentation->lines.push_back(
                {QStringLiteral("Recognized text"), 1.0,
                 QPolygonF{QPointF(12, 12), QPointF(46, 12), QPointF(46, 28), QPointF(12, 28)}});
        presentation->prepareForRendering();
        provider.complete(
            test == Case::Failure || test == Case::SupersededFailure
                ? ScreenshotOcrRecognitionResult{nullptr,
                                                 QStringLiteral("Recognition provider failed")}
                : ScreenshotOcrRecognitionResult{presentation});
        require(desktopMessages(Type::Loading).isEmpty(), "OCR completion retires Loading");
        if (test == Case::Empty) {
            waitUntil(
                [] {
                    return desktopMessages(Type::Error)
                        .contains(QStringLiteral("No text recognized"));
                },
                "empty OCR explains the missing result");
            require(clipboard->text() == u"Before OCR" && desktopMessages(Type::Success).isEmpty(),
                    "empty recognition preserves the previous clipboard");
        } else if (test == Case::Failure) {
            waitUntil(
                [] {
                    return desktopMessages(Type::Error)
                        .contains(QStringLiteral("Recognition provider failed"));
                },
                "desktop message includes the provider failure");
            require(clipboard->text() == u"Before OCR", "failed OCR preserves the clipboard");
        } else if (superseded || test == Case::NewCopy) {
            waitUntil([&] { return !controller.blocksMemoryTrimming(); },
                      "superseded OCR releases its job");
            require(clipboard->text() == (superseded ? QStringLiteral("Newer clipboard")
                                                     : QStringLiteral("Before OCR")) &&
                        desktopMessages(Type::Success).isEmpty() &&
                        desktopMessages(Type::Error).isEmpty(),
                    "a superseded OCR result does not publish clipboard data or feedback");
        } else {
            waitUntil(
                [] {
                    return desktopMessages(Type::Success)
                        .contains(QStringLiteral("Text copied to clipboard"));
                },
                "silent OCR reports a successful publication");
            require(clipboard->mimeData()->hasText() &&
                        clipboard->text() == QStringLiteral("Recognized text"),
                    "the success message corresponds to published text");
        }
        require(test == Case::Shortcut ? !Access::interaction(controller).inactive()
                                       : Access::interaction(controller).inactive(),
                "the detached result leaves the current capture alone");
    }
}

void recognitionCopyIgnoresSilentSettings() {
    using Access = ScreenshotControllerTestAccess;
    using Action = ScreenshotController::CaptureAction;
    const snow_shot::storage::SilentExecutionSettings silent;
    const snow_shot::storage::ScreenshotSettings settings;
    require(silent.setScenarios({}) &&
                silent.setExcludedActions({QStringLiteral("copy_to_clipboard")}) &&
                settings.setAutoExecuteAfterTextRecognition(
                    QStringLiteral("quick_copy_text_and_end_screenshot")),
            "exclude ordinary Copy and limit automatic copying to Quick OCR");
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    Access::confirmCaptureSelection(controller, Action::None);
    Access::commands(controller).setOcrTool();
    QPointer<adqt::widgets::AdButton> button =
        textRecognitionButton(*Access::toolbar(controller)->palette());
    require(button && button->busy(), "interactive OCR shows pending work");
    const QPointer<ScreenshotRecognitionWindow> recognitionWindow = visibleRecognitionWindow();
    require(recognitionWindow && provider.requests == 1 && provider.target &&
                controller.handleActiveScreenshotShortcut(
                    snow_shot::presentation::GlobalShortcutAction::ScreenshotCopy),
            "copy encounters the active OCR request before its result is ready");
    require(Access::interaction(controller).inactive() &&
                (!recognitionWindow || !recognitionWindow->isVisible()) && provider.target &&
                provider.requests == 1,
            "the manual shortcut detaches and reuses the interactive OCR request");
    require(!button || !button->busy(), "background OCR releases the toolbar before completion");
    auto finishDetached = std::move(provider.complete);
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    Access::overlayInput(controller).confirmSelection();
    button = textRecognitionButton(*Access::toolbar(controller)->palette());
    require(button && button->isEnabled() && !button->busy(),
            "the next screenshot must not inherit the detached OCR spinner");
    button->click();
    require(provider.requests == 2 && visibleRecognitionWindow() && button && button->busy(),
            "the next screenshot starts its own OCR request");
    finishDetached(
        PendingRecognition::textResult(params.selection, QStringLiteral("Selected text")));
    waitUntil(
        [] {
            return QApplication::clipboard()->text() == u"Selected text" &&
                   desktopMessages(adqt::widgets::AdMessage::Type::Success)
                       .contains(QStringLiteral("Text copied to clipboard"));
        },
        "manual copy preserves the payload of the current recognition tool");
    require(button && button->busy(), "the old completion cannot clear the new OCR request");
    provider.completeText(params.selection, QStringLiteral("Next screenshot"));
    const auto* ocr = controller.findChild<ScreenshotOcrController*>();
    require(button && !button->busy() && ocr && ocr->sourceTextDraft() == u"Next screenshot",
            "the next screenshot finishes its own OCR request");
    require(
        silent.setScenarios({QStringLiteral("global_shortcuts"), QStringLiteral("global_mouse")}) &&
            silent.setExcludedActions({}) &&
            settings.setAutoExecuteAfterTextRecognition(QStringLiteral("no_action")),
        "restore the silent export test settings");
}

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
void silentRecognitionQuickSave(const QString& directory) {
    using Access = ScreenshotControllerTestAccess;
    using Shortcut = snow_shot::presentation::GlobalShortcutAction;
    using Kind = ScreenshotRecognitionFileKind;
    using Type = adqt::widgets::AdMessage::Type;
    const QString text = QStringLiteral("QR result");
    for (const auto kind : {Kind::Qr, Kind::Latex, Kind::Markdown, Kind::Html}) {
        const auto bytes = ScreenshotRecognitionFileExport::estimatedWorkingBytes({kind, text});
        require(bytes >= text.toUtf8().size() && bytes < 1024,
                "small text saves reserve their UTF-8 buffer size");
    }
    for (const auto kind : {Kind::Table, Kind::DocumentWord})
        require(ScreenshotRecognitionFileExport::estimatedWorkingBytes({kind, {}}) ==
                    std::numeric_limits<qint64>::max(),
                "workbooks and documents retain exclusive export admission");
    class Decoder final : public ScreenshotQrRecognitionPort {
      public:
        RequestToken recognize(QImage, QObject*, Completion finished,
                               ScreenshotQrRecognitionMode) override {
            completion = std::move(finished);
            return 1;
        }
        void cancel(RequestToken) override {}
        Completion completion;
    };
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setAutoRecognizeQrCode(false), "use the explicit QR tool");
    ScreenshotController controller;
    auto decoder = std::make_unique<Decoder>();
    auto* scans = decoder.get();
    Access::setQrRecognition(controller, std::move(decoder));
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    const auto recognize = [&] {
        scans->completion = {};
        Access::prepareSelection(controller, fixture(), params);
        Access::presentSelection(controller);
        Access::confirmCaptureSelection(controller,
                                        ScreenshotController::CaptureAction::RecognizeQr);
        require(bool(scans->completion), "the QR tool requests the selected image");
        scans->completion({{text}, {}, {}});
    };

    const auto invalidDirectory = QDir(directory).filePath(QStringLiteral("invalid-qr"));
    const QByteArray previousContent("existing export");
    QFile sibling(invalidDirectory + QStringLiteral(".txt"));
    require(sibling.open(QIODevice::WriteOnly) &&
                sibling.write(previousContent) == previousContent.size(),
            "prepare a sibling file where manual save would write");
    sibling.close();
    require(settings.setImageSaveDirectory(invalidDirectory) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("{'}")),
            "configure a filename template that expands to an empty name");
    adqt::widgets::AdMessageService::destroyAll();
    recognize();
    require(controller.handleActiveScreenshotShortcut(Shortcut::ScreenshotQuickSave),
            "submit silent Quick Save with the empty expanded name");
    waitUntil([&] { return !controller.blocksMemoryTrimming(); },
              "invalid recognition Quick Save completes");
    require(desktopMessages(Type::Error)
                    .contains(QStringLiteral("The screenshot filename format is invalid")) &&
                desktopMessages(Type::Success).isEmpty() && sibling.open(QIODevice::ReadOnly) &&
                sibling.readAll() == previousContent && !QFileInfo::exists(invalidDirectory),
            "invalid Quick Save reports a filename error and leaves the sibling file intact");
    sibling.close();

    if (QThread::idealThreadCount() < 2)
        return;
    require(settings.setImageSaveDirectory(directory) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("silent-qr")),
            "configure a recognizable export path");
    adqt::widgets::AdMessageService::destroyAll();
    recognize();

    auto entered = std::make_shared<QSemaphore>();
    auto release = std::make_shared<QSemaphore>();
    auto& coordinator = ScreenshotExportCoordinator::shared();
    const auto blocker = coordinator.submit(
        &controller, ScreenshotExportCoordinator::Priority::Foreground,
        [entered, release](const auto&) {
            entered->release();
            release->acquire();
            return ScreenshotExportTaskResult{};
        },
        [](const auto&) {}, 64 * 1024 * 1024);
    const auto unblock = qScopeGuard([&] { release->release(); });
    require(blocker.isValid() && entered->tryAcquire(1, 5000), "an export worker is busy");
    require(controller.handleActiveScreenshotShortcut(Shortcut::ScreenshotQuickSave) &&
                Access::interaction(controller).inactive(),
            "accepted silent Quick Save closes the capture");
    const auto path = QDir(directory).filePath(QStringLiteral("silent-qr.txt"));
    waitUntil([&] { return QFileInfo::exists(path) && !desktopMessages(Type::Success).isEmpty(); },
              "lightweight recognition save completes while another export is running");
    QFile saved(path);
    require(saved.open(QIODevice::ReadOnly) && saved.readAll() == text.toUtf8() &&
                !controller.blocksMemoryTrimming(),
            "the recognized output is written and its completed job is retired");
}
#endif

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
void silentTranslationFailureReportsProviderError() {
    using Access = ScreenshotControllerTestAccess;
    using Type = adqt::widgets::AdMessage::Type;
    const snow_shot::storage::SilentExecutionSettings silent;
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    require(silent.setScenarios({QStringLiteral("global_shortcuts")}) &&
                settings.setOriginalImageTranslationEnabled(true) &&
                settings.setConfiguration({QStringLiteral("en"), QStringLiteral("zh-Hans"),
                                           QStringLiteral("general"), QStringLiteral("original")}),
            "configure silent shortcut copy and on-image translation");
    adqt::widgets::AdMessageService::destroyAll();
    auto* clipboard = QApplication::clipboard();
    const QString previous = QStringLiteral("Before translation");
    clipboard->setText(previous);

    translation_tests::Server server;
    SnowShotApiClient api(server.url());
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider, &api);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    Access::prepareSelection(controller, fixture(), params);
    const QPointer<ScreenshotOverlayWindow> overlay = Access::presentSelection(controller);
    Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
    Access::commands(controller).setTextTranslationTool();
    require(provider.requests == 1 && provider.complete, "translation starts with OCR");
    auto source = std::make_shared<ScreenshotOcrPresentation>();
    source->selection = params.selection;
    source->lines.push_back(
        {QStringLiteral("Source text"), 1.0,
         QPolygonF{QPointF(12, 12), QPointF(46, 12), QPointF(46, 28), QPointF(12, 28)}});
    source->prepareForRendering();
    provider.complete({source});
    waitUntil([&] { return server.streams.size() == 1; }, "translation is in flight");

    require(controller.handleActiveScreenshotShortcut(
                snow_shot::presentation::GlobalShortcutAction::ScreenshotOcrCopy) &&
                Access::interaction(controller).inactive() && (!overlay || !overlay->isVisible()) &&
                !visibleRecognitionWindow(),
            "silent OCR copy closes the capture while translation is in flight");
    server.fail(0);
    waitUntil(
        [] {
            return std::ranges::any_of(desktopMessages(Type::Error), [](const QString& message) {
                return message.contains(u"test failure");
            });
        },
        "the detached translation reports the provider error");
    require(clipboard->text() == previous && desktopMessages(Type::Success).isEmpty(),
            "failed translation leaves the clipboard untouched");
}
#endif

void cancelShortcutSelectsStackOnlyAfterConfirmation() {
    using Access = ScreenshotControllerTestAccess;
    const auto cancel = QStringLiteral("cancel");
    const auto copy = QStringLiteral("copy");
    const auto shortcut = QStringLiteral("cancel_screenshot");
    const snow_shot::storage::ScreenshotSettings settings;
    const snow_shot::storage::ScreenshotShortcutSettings bindings;
    const auto previousConfirmation = settings.confirmBeforeExitingViaShortcut();
    const auto previousBindings = bindings.shortcuts(shortcut);
    const auto restore = qScopeGuard([&] {
        settings.setConfirmBeforeExitingViaShortcut(previousConfirmation);
        bindings.setShortcuts(shortcut, previousBindings);
    });
    require(bindings.setShortcuts(shortcut, {QStringLiteral("F8")}), "configure Cancel");
    for (bool confirm : {true, false}) {
        require(settings.setConfirmBeforeExitingViaShortcut(confirm), "set exit confirmation");
        ScreenshotController controller;
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 80, 50);
        Access::prepareSelection(controller, fixture(), selection);
        const QPointer<ScreenshotOverlayWindow> overlay = Access::presentSelection(controller);
        Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
        Access::toolbar(controller)->setActionToolsLayout({{{cancel, copy}}, {}});
        QCoreApplication::processEvents();
        const auto entry = [&] {
            return actionStack(controller, cancel)->property("screenshotToolbarItemId").toString();
        };
        const auto press = [&] {
            for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
                if (!overlay)
                    break;
                PhysicalKeyEvent event(type, Qt::Key_F8, Qt::NoModifier);
                QApplication::sendEvent(overlay, &event);
            }
        };
        require(entry() == copy, "the Cancel stack starts on Copy");
        press();
        if (confirm) {
            const auto dialog = [&] {
                auto* modal = overlay->findChild<adqt::widgets::AdModal*>(
                    QStringLiteral("screenshotShortcutExitConfirmation"));
                require(modal && modal->isOpen() && entry() == copy,
                        "asking for confirmation leaves the selection unchanged");
                return modal;
            };
            dialog()->rejectButton()->click();
            QCoreApplication::processEvents();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            require(!Access::interaction(controller).inactive() && entry() == copy,
                    "declining exit keeps both the capture and the stack selection");
            press();
            dialog()->acceptButton()->click();
        }
        require(Access::interaction(controller).inactive() && entry() == cancel,
                "an accepted keyboard exit selects Cancel before closing the capture");
    }
}

void saveLaunchSelectsStackEntry() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto previousDialog = settings.saveAsFileDialog();
    const auto restore = qScopeGuard([&] { settings.setSaveAsFileDialog(previousDialog); });
    require(settings.setSaveAsFileDialog(QStringLiteral("system")), "use the test save dialog");
    ScreenshotController controller;
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    const auto save = QStringLiteral("save-as-file");
    Access::toolbar(controller)->setActionToolsLayout({{{save, QStringLiteral("copy")}}, {}});
    bool opened = false;
    Access::setManualSaveDialog(controller, [&](const QString&, QString*) {
        opened = true;
        return QString{};
    });
    Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::Save);
    waitUntil([&] { return opened; }, "the Save launch action opens the dialog");
    require(actionStack(controller, save)->property("screenshotToolbarItemId") == save,
            "launching Save selects the same entry as clicking Save");
    controller.mcpCancelCapture();
}

void silentImageExports(const QString& directory) {
    using Access = ScreenshotControllerTestAccess;
    using Action = ScreenshotController::CaptureAction;
    using Origin = ScreenshotController::CaptureOrigin;
    using Type = adqt::widgets::AdMessage::Type;
    const snow_shot::storage::ScreenshotSettings settings;
    const snow_shot::storage::ScreenshotToolbarSettings toolbar;
    constexpr auto kind = snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools;
    const auto original = toolbar.layout(kind);
    const auto restore = qScopeGuard([&] { toolbar.setLayout(kind, original); });
    require(toolbar.setLayout(kind, {{{QStringLiteral("copy"), QStringLiteral("pin-to-screen"),
                                       QStringLiteral("quick-save"), QStringLiteral("cancel")}},
                                     {}}),
            "group the direct exports behind Cancel");
    require(settings.setImageSaveDirectory(directory) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPin, ExportTask::CopyImage) &&
                settings.setExportTasks(ExportTrigger::ScreenshotSave, {}),
            "configure a pin with a follow-up clipboard export");
    struct Export {
        Action action;
        bool expectFailure;
    };
    for (const auto& [action, expectFailure] :
         {Export{Action::Copy, false}, Export{Action::Pin, false}, Export{Action::QuickSave, false},
          Export{Action::QuickSave, true}}) {
        adqt::widgets::AdMessageService::destroyAll();
        ScreenshotController controller;
        if (action == Action::Pin) {
            QImage sentinel(2, 2, QImage::Format_RGB32);
            sentinel.fill(Qt::red);
            require(ScreenshotClipboardService::publishImage(QApplication::clipboard(), sentinel),
                    "seed a distinct clipboard image before pinning");
        }
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 60, 40);
        Access::prepareSelection(controller, fixture(), params);
        const QPointer<ScreenshotOverlayWindow> overlay = Access::presentSelection(controller);
        // Exercise an unwritable destination without depending on filesystem permissions.
        if (expectFailure) {
            QFile blocker(QDir(directory).filePath(QStringLiteral("file-not-directory")));
            require(blocker.open(QIODevice::WriteOnly) &&
                        settings.setImageSaveDirectory(blocker.fileName()),
                    "configure a failing save path");
        }
        Access::confirmCaptureSelection(controller, action,
                                        action == Action::Pin ? Origin::GlobalMouse
                                                              : Origin::GlobalShortcut);
        require(!overlay || !overlay->isVisible(),
                "the screenshot interface closes on selection confirmation");
        if (expectFailure) {
            waitUntil([] { return !desktopMessages(Type::Error).isEmpty(); },
                      "save failures give a desktop reason");
            require(desktopMessages(Type::Success).isEmpty(), "a failed save cannot claim success");
        } else {
            const auto item = action == Action::Copy  ? QStringLiteral("copy")
                              : action == Action::Pin ? QStringLiteral("pin-to-screen")
                                                      : QStringLiteral("quick-save");
            require(actionStack(controller, item)->property("screenshotToolbarItemId") == item,
                    "the next toolbar remembers the accepted direct export");
            const auto message =
                action == Action::Copy  ? QStringLiteral("Screenshot copied to clipboard")
                : action == Action::Pin ? QStringLiteral("Screenshot pinned to screen")
                                        : QStringLiteral("Screenshot saved");
            waitUntil([&] { return desktopMessages(Type::Success).contains(message); },
                      "primary image export reports success");
            if (action == Action::Copy)
                require(readScreenshotClipboardOutput().image.size() == params.selection.size(),
                        "clipboard contains the copied image");
            if (action == Action::Pin) {
                require(visiblePins().size() == 1,
                        "a real pinned first frame backs the success message");
                waitUntil(
                    [&] {
                        return readScreenshotClipboardOutput().image.size() ==
                                   params.selection.size() &&
                               desktopMessages(Type::Success).contains(message);
                    },
                    "pin success precedes the optional clipboard export");
                closePins();
            }
            if (action == Action::QuickSave)
                require(
                    !QDir(directory).entryList({QStringLiteral("*.png")}, QDir::Files).isEmpty(),
                    "the saved image exists");
        }
    }
}

void copyReusesOcrAfterReturningToSelection() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::TextRecognitionSettings text;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto action = settings.autoExecuteAfterTextRecognition();
    const auto formatting = text.defaultFormatting();
    const auto punctuation = text.defaultPunctuation();
    const auto restore = qScopeGuard([&] {
        settings.setAutoExecuteAfterTextRecognition(action);
        text.setDefaultFormatting(formatting);
        text.setDefaultPunctuation(punctuation);
    });
    require(settings.setAutoExecuteAfterTextRecognition(QStringLiteral("no_action")) &&
                text.setDefaultFormatting(QStringLiteral("smart")) &&
                text.setDefaultPunctuation(QStringLiteral("none")),
            "enable paragraph grouping for a returned selection");
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    const auto other = params.selection.translated(5, 0);
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
    auto& commands = Access::commands(controller);
    commands.setOcrTool();
    provider.completeSplitWord(params.selection);
    commands.setMoveTool();
    Access::selection(controller).setSelectionRect(other);
    commands.setOcrTool();
    require(provider.requests == 2, "a different selection needs its own result");
    provider.completeText(other, QStringLiteral("Other selection"));
    commands.setMoveTool();
    Access::selection(controller).setSelectionRect(params.selection);
    auto* clipboard = QApplication::clipboard();
    clipboard->setText(QStringLiteral("Previous clipboard"));
    commands.recognizeTextAndCopy();
    require(Access::interaction(controller).inactive(), "close before copying the cached result");
    waitUntil([&] { return provider.requests > 2 || provider.paragraphs; },
              "prepare the first selection for copying");
    require(provider.requests == 2 && provider.paragraphs,
            "reuse the previous OCR lines without submitting another recognition request");
    provider.paragraphs({{{0, 1}}, {}});
    waitUntil([&] { return clipboard->text() == u"translation!"; },
              "copy the original selection with the requested formatting");
}

void localOcrCopyShortcut() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotShortcutSettings shortcuts;
    require(
        shortcuts.setShortcuts(QStringLiteral("text_recognition_copy"), {QStringLiteral("F8")}) &&
            snow_shot::storage::ScreenshotSettings().setAutoExecuteAfterTextRecognition(
                QStringLiteral("enable_edit_mode")),
        "configure explicit OCR copy");
    enum class Selection { Confirmed, Smart, Cached, Cleared, Superseded, ReplacedDuringCopy };
    for (auto selection :
         {Selection::Confirmed, Selection::Smart, Selection::Cached, Selection::Cleared,
          Selection::Superseded, Selection::ReplacedDuringCopy}) {
        const bool smart = selection == Selection::Smart;
        const bool cached = selection == Selection::Cached || selection == Selection::Cleared;
        const bool superseded =
            selection == Selection::Superseded || selection == Selection::ReplacedDuringCopy;
        PendingRecognition recognition;
        ScreenshotController controller(nullptr, nullptr, &recognition);
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 60, 40);
        Access::prepareSelection(controller, fixture(), params);
        const QPointer<ScreenshotOverlayWindow> overlay = Access::presentSelection(controller);
        const auto press = [&] {
            for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
                if (!overlay)
                    break;
                PhysicalKeyEvent event(type, Qt::Key_F8, Qt::NoModifier);
                QApplication::sendEvent(overlay, &event);
            }
        };
        auto* clipboard = QApplication::clipboard();
        adqt::widgets::AdMessageService::destroyAll();
        clipboard->setText(QStringLiteral("Previous clipboard"));
        if (smart) {
            Access::interaction(controller).enterOverlayVisible(true);
            Access::selection(controller).clearSelection();
            press();
            require(Access::interaction(controller).intelligentSelecting() &&
                        !controller.findChild<ScreenshotRecognitionSessionController*>(),
                    "an empty preview cannot trigger OCR");
            Access::selection(controller).setSelectionRect(params.selection);
        } else {
            Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
        }
        if (cached) {
            Access::commands(controller).setOcrTool();
            recognition.completeText(params.selection, QStringLiteral("Selected area"));
            auto* session = controller.findChild<ScreenshotRecognitionSessionController*>();
            require(session && session->active(), "activate cached OCR");
            session->beginTextEditing();
            session->setTextDraft(selection == Selection::Cleared ? QString{}
                                                                  : QStringLiteral("Edited text"));
            overlay->activateWindow();
            overlay->setFocus();
        }
        if (selection == Selection::ReplacedDuringCopy) {
            QObject::connect(
                clipboard, &QClipboard::dataChanged, &controller,
                [&] {
                    require(Access::interaction(controller).inactive(),
                            "publication happens after the screenshot closes");
                    clipboard->setText(QStringLiteral("Newer clipboard"));
                },
                Qt::SingleShotConnection);
        }
        press();
        require(Access::interaction(controller).inactive() && !visibleRecognitionWindow() &&
                    clipboard->text() == u"Previous clipboard",
                "local shortcut closes before processing any result");
        if (!cached) {
            waitUntil([&] { return recognition.requests == 1 && recognition.target; },
                      "start local OCR");
            if (selection == Selection::Superseded)
                clipboard->setText(QStringLiteral("Newer clipboard"));
            recognition.completeText(params.selection, QStringLiteral("Selected area"));
        }
        waitUntil([&] { return !controller.blocksMemoryTrimming(); }, "finish the detached copy");
        const auto expected = superseded ? QStringLiteral("Newer clipboard")
                              : selection == Selection::Cleared
                                  ? QStringLiteral("Previous clipboard")
                              : cached ? QStringLiteral("Edited text")
                                       : QStringLiteral("Selected area");
        require(clipboard->text() == expected && recognition.requests == 1,
                "respect draft edits, including clearing text, and avoid repeated OCR");
        if (superseded)
            require(desktopMessages(adqt::widgets::AdMessage::Type::Success).isEmpty() &&
                        desktopMessages(adqt::widgets::AdMessage::Type::Error).isEmpty(),
                    "a superseded shortcut never shows a Message");
    }
}

void clickCaptureCopy() {
    QAbstractButton* copy = nullptr;
    for (QWidget* widget : QApplication::topLevelWidgets()) {
        auto* toolbar = qobject_cast<ScreenshotToolbarWindow*>(widget);
        if (!toolbar || !toolbar->isVisible())
            continue;
        for (auto* button : toolbar->findChildren<QAbstractButton*>()) {
            if (button->property("screenshotToolbarItemId").toString() == QStringLiteral("copy") &&
                button->isVisible()) {
                copy = button;
                break;
            }
        }
        if (copy)
            break;
    }
    require(copy && copy->isEnabled(), "find the visible capture Copy button");
    copy->click();
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
enum class TranslationCopyScenario {
    ClipboardChange,
    PreviewSelection,
    PreviewThenMove,
    KeyboardSelection,
    ToolbarSelection,
    Streaming
};

void copyDuringOverlayTranslation(TranslationCopyScenario scenario) {
    const bool pinPending = scenario == TranslationCopyScenario::ToolbarSelection;
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto previous = settings.configuration();
    const bool previousOverlay = settings.originalImageTranslationEnabled();
    const bool previousImageCopy = settings.copyTranslationResultsAsImage();
    const auto restore = qScopeGuard([&] {
        settings.setConfiguration(previous);
        settings.setOriginalImageTranslationEnabled(previousOverlay);
        settings.setCopyTranslationResultsAsImage(previousImageCopy);
    });
    require(
        settings.setOriginalImageTranslationEnabled(true) &&
            settings.setCopyTranslationResultsAsImage(true) &&
            settings.setConfiguration({QStringLiteral("en"), QStringLiteral("zh-Hans"),
                                       QStringLiteral("general"), QStringLiteral("smart_merge")}),
        "configure on-image translation with smart merge");
    translation_tests::Server server;
    SnowShotApiClient api(server.url());
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider, &api);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 120, 80);
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
    Access::commands(controller).setTextTranslationTool();
    auto* session = controller.findChild<ScreenshotRecognitionSessionController*>();
    require(session && provider.complete, "translation starts with OCR");
    provider.completeSplitWord(params.selection);
    waitUntil([&] { return bool(provider.paragraphs); }, "translation waits for grouping");
    const auto view = visibleRecognitionWindow();
    const auto previewText = [&] {
        const auto preview = view ? view->previewClipboardMimeData() : nullptr;
        return preview ? preview->text() : QString{};
    };
    const auto original = previewText();
    require(!original.isEmpty(), "the source is visible before grouping");
    auto* clipboard = QApplication::clipboard();
    clipboard->setText(QStringLiteral("Previous clipboard"));
    const bool streaming = scenario == TranslationCopyScenario::Streaming;
    const bool switchToMove = scenario == TranslationCopyScenario::PreviewThenMove;
    const bool preview = scenario == TranslationCopyScenario::PreviewSelection || switchToMove;
    const bool superseded = scenario == TranslationCopyScenario::ClipboardChange;
    const auto translationButton = [&] {
        return Access::toolbar(controller)
            ->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("screenshotTextTranslationButton"));
    };
    if (superseded)
        Access::commands(controller).recognizeTextAndCopy();
    provider.paragraphs({{{0, 1}}, {}});
    waitUntil([&] { return server.streams.size() == 1; }, "translate the merged paragraph");
    const auto translated = QStringLiteral("The train");
    server.delta(0, translated);
    waitUntil([&] { return session->textDraft() == translated; }, "receive the translation");
    require(session->flushTranslationUpdates(), "flush the first translation update");
    if (superseded) {
        clipboard->setText(QStringLiteral("Newer clipboard"));
    } else {
        require(previewText() == translated, "the translation is visible before copying");
        require(translationButton() && translationButton()->busy(),
                "the toolbar reflects the streaming translation");
        if (streaming) {
            Access::commands(controller).recognizeTextAndCopy();
        } else {
            auto* presentation = ScreenshotRecognitionWindowTestAccess::ocrPresentation(*view);
            require(presentation && presentation->lines.size() == 1, "show the translated line");
            presentation->beginTextSelection(ScreenshotOcrTextPosition{0, 4});
            presentation->updateTextSelection(ScreenshotOcrTextPosition{0, 9});
            presentation->finishTextSelection();
            view->updateOcrSelection();
            require(previewText() == u"train", "highlight part of a streaming translation");
            if (preview) {
                require(view->copyVisibleContentToClipboard() && session->active(),
                        "preview copy keeps the screenshot open");
            } else if (scenario == TranslationCopyScenario::ToolbarSelection) {
                clickCaptureCopy();
            } else {
                view->activateWindow();
                view->setFocus();
                PhysicalKeyEvent event(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
                QApplication::sendEvent(view, &event);
            }
        }
    }
    require(Access::interaction(controller).inactive() == !preview,
            "only a preview copy keeps the capture open");
    if (switchToMove)
        Access::commands(controller).setMoveTool();
    if (!preview && !superseded)
        require(clipboard->text() == u"Previous clipboard", "do not copy a partial translation");
    if (pinPending)
        controller.pinClipboardContentToScreen();
    const auto suffix = QStringLiteral(" leaves at six.");
    server.delta(0, suffix);
    server.finish(0);
    const auto expected = superseded  ? QStringLiteral("Newer clipboard")
                          : streaming ? translated + suffix
                                      : QStringLiteral("train");
    waitUntil(
        [&] {
            return clipboard->text() == expected &&
                   (preview ? session->cachedCompletedTranslationText() == translated + suffix
                            : !controller.blocksMemoryTrimming());
        },
        "preserve the selection and wait for stream completion");
    require(server.streams.size() == 1 && provider.requests == 1,
            "handoff reuses the existing translation and OCR");
    if (pinPending) {
        waitUntil([] { return visiblePins().size() == 1; },
                  "a selected text copy must not swallow the pin shortcut");
        require(visiblePins().first()->persistenceSnapshot().originalText == expected,
                "pin the selected translation, not the previous clipboard");
        closePins();
    }
    if (preview)
        controller.mcpCancelCapture();
    if (!switchToMove && !streaming)
        return;
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    Access::overlayInput(controller).confirmSelection();
    require(translationButton() && !translationButton()->busy(),
            "a new capture must not inherit the previous translation's progress");
}

void localTranslationCopyShortcut() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotShortcutSettings shortcuts;
    require(shortcuts.setShortcuts(QStringLiteral("text_recognition_copy"),
                                   {QStringLiteral("Ctrl+Shift+Y"), QStringLiteral("Shift+D")}),
            "configure both chord and typing-key recognition shortcuts");
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto previous = settings.configuration();
    const bool previousOverlay = settings.originalImageTranslationEnabled();
    const bool previousImageCopy = settings.copyTranslationResultsAsImage();
    const auto restore = qScopeGuard([&] {
        settings.setConfiguration(previous);
        settings.setOriginalImageTranslationEnabled(previousOverlay);
        settings.setCopyTranslationResultsAsImage(previousImageCopy);
    });
    require(settings.setConfiguration({QStringLiteral("en"), QStringLiteral("zh-Hans"),
                                       QStringLiteral("general"), QStringLiteral("original")}) &&
                settings.setCopyTranslationResultsAsImage(true),
            "configure local streamed translation and ordinary image copying");

    const snow_shot::storage::TextRecognitionSettings recognitionSettings;
    const auto previousModel = recognitionSettings.modelType();
    const auto restoreModel = qScopeGuard([&] { recognitionSettings.setModelType(previousModel); });
    enum class Scenario { AwaitingOcr, ModelChange, Streaming, Cached, Empty };
    for (bool showOnImage : {false, true}) {
        require(settings.setOriginalImageTranslationEnabled(showOnImage),
                "choose the screenshot translation presentation");
        for (const auto scenario : {Scenario::AwaitingOcr, Scenario::ModelChange,
                                    Scenario::Streaming, Scenario::Cached, Scenario::Empty}) {
            translation_tests::Server server;
            SnowShotApiClient api(server.url());
            PendingRecognition recognition;
            ScreenshotController controller(nullptr, nullptr, &recognition, &api);
            ScreenshotSelectionParams params;
            params.selection = QRect(10, 10, 120, 80);
            Access::prepareSelection(controller, fixture(), params);
            auto* overlay = Access::presentSelection(controller);
            Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
            Access::commands(controller).setTextTranslationTool();
            auto* session = controller.findChild<ScreenshotRecognitionSessionController*>();
            auto* ocr = controller.findChild<ScreenshotOcrController*>();
            require(ocr && session && session->active(),
                    "the screenshot starts a text translation");
            auto* clipboard = QApplication::clipboard();
            const QString previousClipboard = QStringLiteral("Previous clipboard");
            const QString translated = QStringLiteral("Full translation");
            clipboard->setText(previousClipboard);
            const auto press = [](QPointer<QWidget> receiver, Qt::Key key = Qt::Key_Y,
                                  Qt::KeyboardModifiers modifiers =
                                      Qt::ControlModifier | Qt::ShiftModifier,
                                  const QString& text = {}) {
                receiver->window()->activateWindow();
                receiver->setFocus();
                for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
                    if (!receiver)
                        break;
                    PhysicalKeyEvent event(type, key, modifiers, text);
                    QApplication::sendEvent(receiver, &event);
                }
            };
            const bool empty = scenario == Scenario::Empty;
            const bool pending =
                scenario == Scenario::AwaitingOcr || scenario == Scenario::ModelChange;
            if (scenario == Scenario::ModelChange) {
                const auto nextModel = recognitionSettings.modelType() == u"small"
                                           ? QStringLiteral("medium")
                                           : QStringLiteral("small");
                Access::commands(controller).applyTextRecognitionModel(nextModel, true);
            }
            if (pending || empty)
                press(overlay);
            if (scenario == Scenario::ModelChange)
                waitUntil([&] { return recognition.requests == 2 && recognition.target; },
                          "Copy starts the replacement OCR request with translation pending");

            recognition.completeText(params.selection,
                                     empty ? QString{} : QStringLiteral("Source text"));
            if (!empty) {
                waitUntil([&] { return server.streams.size() == 1; },
                          "translation uses one job for the screenshot selection");
                server.delta(0, QStringLiteral("Full "));
                if (!pending)
                    waitUntil(
                        [&] { return session->textDraft().startsWith(QStringLiteral("Full")); },
                        "wait for the first streamed translation text");
                if (scenario == Scenario::Streaming)
                    press(overlay);
                require(session->active() == (scenario == Scenario::Cached) &&
                            clipboard->text() == previousClipboard,
                        "the copy closes immediately and waits for the complete translation");
                server.delta(0, QStringLiteral("translation"));
                server.finish(0);
                if (scenario == Scenario::Cached) {
                    waitUntil(
                        [&] { return session->cachedCompletedTranslationText() == translated; },
                        "wait for the cached translation");
                    QWidget* receiver = overlay;
                    if (!showOnImage) {
                        auto view = visibleRecognitionWindow();
                        auto* editor =
                            view
                                ? view->findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"))
                                : nullptr;
                        require(editor && !editor->isReadOnly(),
                                "the cached translation has a writable result editor");
                        view->activateWindow();
                        editor->setFocus();
                        QCoreApplication::processEvents();
                        require(QApplication::focusWidget() == editor,
                                "deliver the shortcut with the translation editor focused");
                        editor->moveCursor(QTextCursor::End);
                        press(editor, Qt::Key_D, Qt::ShiftModifier, QStringLiteral("D"));
                        require(editor->toPlainText() == translated + u'D' && session->active() &&
                                    clipboard->text() == previousClipboard,
                                "a configured typing key still edits the translation");
                        QTextCursor cursor(editor->document());
                        cursor.setPosition(4, QTextCursor::KeepAnchor);
                        editor->setTextCursor(cursor);
                        receiver = editor;
                    } else {
                        session->toggleTextEditing();
                        session->setTextDraft(QStringLiteral("Hidden translation draft"));
                        require(session->textDraft() == u"Hidden translation draft",
                                "edit the translation before returning to the overlay");
                        session->endTextEditing();
                        require(session->originalImageTranslationActive(),
                                "restore the translation overlay");
                    }
                    press(receiver);
                    require(Access::interaction(controller).inactive(),
                            "cached translation copy ends the screenshot immediately");
                }
            }
            waitUntil([&] { return !controller.blocksMemoryTrimming(); },
                      "translation copy releases the detached session");
            const auto expected =
                empty ? previousClipboard
                      : (scenario == Scenario::Cached && !showOnImage ? translated + u'D'
                                                                      : translated);
            require(clipboard->mimeData()->hasText() && !clipboard->mimeData()->hasImage() &&
                        clipboard->text() == expected && server.streams.size() == (empty ? 0 : 1),
                    "the shortcut copies the full edited translation in plain text or preserves "
                    "the clipboard");
        }
    }
}
#endif

void oversizedQuickOcrReportsPixelLimit(const QString& directory) {
    using Access = ScreenshotControllerTestAccess;
    using Action = ScreenshotController::CaptureAction;
    ScreenshotOcrRecognitionService recognition(isolatedRecognitionOptions(directory));
    ScreenshotController controller(nullptr, nullptr, &recognition);
    QImage image(3840, 2161, QImage::Format_RGB32);
    image.fill(Qt::white);
    ScreenshotSelectionParams params;
    params.selection = image.rect();
    Access::prepareSelection(controller, std::move(image), params);
    auto* overlay = Access::presentSelection(controller);
    require(overlay, "present the oversized capture");
    Access::confirmCaptureSelection(controller, Action::RecognizeText);
    require(Access::interaction(controller).movingSelection() &&
                Access::selection(controller).pixelSelection() == params.selection &&
                Access::pendingCaptureAction(controller) == Action::None &&
                !controller.findChild<ScreenshotRecognitionSessionController*>(),
            "Quick OCR keeps the oversized selection editable without starting recognition");
    auto* messages = adqt::widgets::AdMessageService::instance(overlay);
    require(messages, "the capture overlay owns a message service");
    const auto expected =
        QStringLiteral("Text recognition is unavailable for screenshots larger than 4K");
    waitUntil(
        [&] {
            for (auto* message : messages->findChildren<adqt::widgets::AdMessageHandle*>()) {
                if (message->isOpen() && message->content() == expected)
                    return true;
            }
            return false;
        },
        "Quick OCR explains why the oversized selection cannot be recognized");
}

void copyAfterRecognitionCheckbox() {
    using Access = ScreenshotControllerTestAccess;
    using adqt::widgets::AdModal;
    using snow_shot::storage::ConfigurationWriteOrigin;
    const snow_shot::storage::ScreenshotSettings settings;
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto shownKey = QStringLiteral("screenshot/copy_after_recognition_prompt_shown");
    const auto promptName = QStringLiteral("screenshotCopyAfterRecognitionPrompt");
    const auto previous = settings.autoExecuteAfterTextRecognition();
    const bool previouslyShown = settings.copyAfterRecognitionPromptShown();
    const auto restore = qScopeGuard([&] {
        settings.setAutoExecuteAfterTextRecognition(previous);
        configuration.setValue(shownKey, previouslyShown);
    });
    const auto noAction = QStringLiteral("no_action");
    const auto copyAndEnd = QStringLiteral("copy_text_and_end_screenshot");
    const auto globalCopyAndEnd = QStringLiteral("quick_copy_text_and_end_screenshot");
    auto* clipboard = QApplication::clipboard();
    enum class Scenario { Ready, DuringPrompt, Pending, Dismiss, EndCapture, Synced };
    for (const auto& initial : {noAction, globalCopyAndEnd}) {
        for (const auto scenario : {Scenario::Ready, Scenario::DuringPrompt, Scenario::Pending,
                                    Scenario::Dismiss, Scenario::EndCapture, Scenario::Synced}) {
            require(settings.setAutoExecuteAfterTextRecognition(initial) &&
                        configuration.setValue(shownKey, false),
                    "configure the initial OCR follow-up and prompt history");
            PendingRecognition recognition;
            int copies = 0;
            ScreenshotController controller(nullptr, nullptr, &recognition);
            ScreenshotSelectionParams params;
            params.selection = QRect(10, 10, 60, 40);
            Access::prepareSelection(controller, fixture(), params);
            Access::presentSelection(controller);
            Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
            clipboard->setText(QStringLiteral("Before OCR"));
            QObject::connect(clipboard, &QClipboard::dataChanged, &controller, [&] { ++copies; });
            Access::commands(controller).setOcrTool();
            waitUntil([&] { return recognition.requests == 1 && recognition.target; },
                      "start interactive text recognition");
            auto* checkbox = Access::toolbar(controller)
                                 ->palette()
                                 ->findChild<adqt::widgets::AdCheckbox*>(
                                     QStringLiteral("screenshotOcrCopyAfterRecognition"));
            require(checkbox && !checkbox->isHidden() && checkbox->isEnabled() &&
                        checkbox->checkState() ==
                            (initial == noAction ? Qt::Unchecked : Qt::PartiallyChecked),
                    "the checkbox reflects the saved action before text is ready");
            if (initial == noAction && scenario == Scenario::Pending) {
                for (const auto& action :
                     {QStringLiteral("copy_text"), QStringLiteral("quick_copy_text"),
                      QStringLiteral("enable_edit_mode")}) {
                    require(settings.setAutoExecuteAfterTextRecognition(action) &&
                                checkbox->checkState() == Qt::Unchecked &&
                                settings.autoExecuteAfterTextRecognition() == action,
                            "other follow-ups stay unchecked and retain their settings");
                }
                require(settings.setAutoExecuteAfterTextRecognition(globalCopyAndEnd) &&
                            checkbox->isIndeterminate() &&
                            settings.setAutoExecuteAfterTextRecognition(copyAndEnd) &&
                            checkbox->checkState() == Qt::Checked &&
                            !Access::interaction(controller).inactive(),
                        "a settings change updates the checkbox without ending the screenshot");
                checkbox->click();
                require(settings.autoExecuteAfterTextRecognition() == noAction &&
                            checkbox->checkState() == Qt::Unchecked &&
                            !settings.copyAfterRecognitionPromptShown() &&
                            !controller.findChild<AdModal*>(promptName) &&
                            !Access::interaction(controller).inactive() &&
                            clipboard->text() == u"Before OCR",
                        "unchecking disables the action without copying or ending the session");
            }
            if (scenario == Scenario::Synced)
                require(configuration.setValue(shownKey, true, ConfigurationWriteOrigin::Remote) &&
                            !Access::interaction(controller).inactive(),
                        "syncing prompt history leaves recognition active");
            if (scenario == Scenario::Ready)
                recognition.completeText(params.selection, QStringLiteral("Recognized text"));
            const auto originalState = checkbox->checkState();
            checkbox->click();
            QPointer<AdModal> prompt = controller.findChild<AdModal*>(promptName);
            if (scenario == Scenario::Synced) {
                require(!prompt, "a synced prompt history skips confirmation");
            } else {
                require(prompt && prompt->isOpen() && prompt->ownerWindow() &&
                            prompt->windowModality() == Qt::ApplicationModal &&
                            prompt->windowTitle() ==
                                QStringLiteral("Copy recognized text and end screenshot") &&
                            prompt->text().contains(
                                QStringLiteral("Auto execute after text recognition")) &&
                            prompt->rejectButton()->text() == QStringLiteral("Cancel") &&
                            prompt->acceptButton()->text() ==
                                QStringLiteral("Copy and end screenshot"),
                        "the first attempt explains copy and end on the screenshot overlay");
                require(settings.copyAfterRecognitionPromptShown() &&
                            settings.autoExecuteAfterTextRecognition() == initial &&
                            checkbox->checkState() == originalState &&
                            !Access::interaction(controller).inactive() && copies == 0,
                        "opening the prompt records only its history");
                if (scenario == Scenario::EndCapture) {
                    Access::commands(controller).cancelCapture();
                    require((!prompt || !prompt->isOpen()) &&
                                settings.autoExecuteAfterTextRecognition() == initial &&
                                copies == 0,
                            "ending a capture dismisses its prompt without enabling copy");
                    continue;
                }
                if (scenario == Scenario::DuringPrompt) {
                    recognition.completeText(params.selection, QStringLiteral("Recognized text"));
                    require(prompt->isOpen() && !Access::interaction(controller).inactive() &&
                                copies == 0,
                            "recognition can finish while the prompt awaits a decision");
                }
                if (scenario == Scenario::Dismiss) {
                    if (initial == noAction)
                        prompt->rejectButton()->click();
                    else
                        prompt->close();
                    require((!prompt || !prompt->isOpen()) &&
                                settings.autoExecuteAfterTextRecognition() == initial &&
                                checkbox->checkState() == originalState &&
                                !Access::interaction(controller).inactive() && copies == 0,
                            "dismissal preserves the screenshot and saved checkbox state");
                    checkbox->click();
                } else {
                    prompt->acceptButton()->click();
                }
            }
            require(settings.autoExecuteAfterTextRecognition() == copyAndEnd &&
                        Access::interaction(controller).inactive() && !visibleRecognitionWindow(),
                    "confirmation or a subsequent click enables copy and closes immediately");
            if (scenario != Scenario::Ready && scenario != Scenario::DuringPrompt) {
                require(clipboard->text() == u"Before OCR" && recognition.target,
                        "the original recognition request continues after closing");
                recognition.completeText(params.selection, QStringLiteral("Recognized text"));
            }
            waitUntil([&] { return clipboard->text() == u"Recognized text"; },
                      "the checkbox copies the current recognition result");
            require(recognition.requests == 1 && copies == 1,
                    "the checkbox reuses the recognition request and copies once");
        }
    }
}

void copyAndEndWorkflowsSkipTextDisplay(const QString& directory) {
    enum class Workflow { Ordinary, Quick, Translation, ExplicitCopy };
    using Action = ScreenshotController::CaptureAction;
    const snow_shot::storage::ScreenshotSettings settings;
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto previousFill = configuration.value(QStringLiteral("text_recognition/fill_style"));
    const auto previousFollowUp = settings.autoExecuteAfterTextRecognition();
    const auto previousTasks = settings.exportTasks(ExportTrigger::ScreenshotCopy);
    const auto previousDirectory = settings.imageSaveDirectory();
    QTemporaryDir exports;
    require(exports.isValid() && settings.setImageSaveDirectory(exports.path()) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, ExportTask::AutoSave),
            "configure an observable follow-up for image copies");
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    const bool previousAutomaticQr = settings.autoRecognizeQrCode();
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    const snow_shot::storage::ScreenshotTranslationSettings translationSettings;
    const auto previousTranslation = translationSettings.configuration();
#endif
    const auto restore = qScopeGuard([&] {
        static_cast<void>(
            configuration.setValue(QStringLiteral("text_recognition/fill_style"), previousFill));
        static_cast<void>(settings.setAutoExecuteAfterTextRecognition(previousFollowUp));
        settings.setExportTasks(ExportTrigger::ScreenshotCopy, previousTasks);
        settings.setImageSaveDirectory(previousDirectory);
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        static_cast<void>(settings.setAutoRecognizeQrCode(previousAutomaticQr));
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        static_cast<void>(translationSettings.setConfiguration(previousTranslation));
#endif
    });
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    require(settings.setAutoRecognizeQrCode(false),
            "background policy coverage must not run automatic QR recognition");
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    require(
        translationSettings.setConfiguration(
            {QStringLiteral("en"), QStringLiteral("zh-Hans"),
             QStringLiteral("missing-background-policy-test-model"), QStringLiteral("original")}),
        "translation workflow coverage must not use an external model");
#endif
    require(configuration.setValue(QStringLiteral("text_recognition/fill_style"),
                                   QStringLiteral("background_fill")),
            "use deterministic solid-fill preparation for workflow coverage");
    ScreenshotOcrRecognitionService recognition(isolatedRecognitionOptions(directory));
    for (const auto& followUp :
         {QStringLiteral("no_action"), QStringLiteral("copy_text"),
          QStringLiteral("quick_copy_text"), QStringLiteral("enable_edit_mode"),
          QStringLiteral("copy_text_and_end_screenshot"),
          QStringLiteral("quick_copy_text_and_end_screenshot")}) {
        require(settings.setAutoExecuteAfterTextRecognition(followUp),
                "select the workflow fixture follow-up");
        for (const auto workflow :
             {Workflow::Ordinary, Workflow::Quick, Workflow::Translation, Workflow::ExplicitCopy}) {
            if (workflow == Workflow::Translation && !snow_shot::app::edition::textTranslation)
                continue;
            const bool endCapture =
                workflow == Workflow::ExplicitCopy ||
                (workflow != Workflow::Translation &&
                 (followUp == QStringLiteral("copy_text_and_end_screenshot") ||
                  (workflow == Workflow::Quick &&
                   followUp == QStringLiteral("quick_copy_text_and_end_screenshot"))));
            PendingRecognition pending;
            ScreenshotController controller(
                nullptr, nullptr,
                endCapture ? static_cast<ScreenshotOcrRecognitionPort*>(&pending) : &recognition);
            ScreenshotSelectionParams selection;
            selection.selection = QRect(10, 10, 60, 40);
            ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
            ScreenshotControllerTestAccess::presentSelection(controller);
            QApplication::clipboard()->setText(QStringLiteral("Previous clipboard"));
            if (workflow == Workflow::Ordinary) {
                ScreenshotControllerTestAccess::commands(controller).setOcrTool();
            } else {
                ScreenshotControllerTestAccess::confirmCaptureSelection(
                    controller, workflow == Workflow::Quick ? Action::RecognizeText
                                : workflow == Workflow::Translation
                                    ? Action::RecognizeTextTranslation
                                    : Action::RecognizeTextAndCopy);
            }
            if (endCapture) {
                require(ScreenshotControllerTestAccess::interaction(controller).inactive() &&
                            !visibleRecognitionWindow(),
                        "copy-and-end skips the recognition window");
                waitUntil([&] { return pending.requests == 1; }, "start detached OCR");
                require(pending.rendering == ScreenshotOcrRendering::None,
                        "copy-and-end skips background fill");
                pending.completeText(selection.selection, QStringLiteral("Recognized text"));
                waitUntil([] { return QApplication::clipboard()->text() == u"Recognized text"; },
                          "copy-and-end publishes the source after capture closes");
                continue;
            }
            QPointer<ScreenshotRecognitionSessionController> session =
                controller.findChild<ScreenshotRecognitionSessionController*>();
            require(session && session->active(), "workflow activates its recognition session");
            // An empty cache has no key when the edition has no model selections to retain.
            ScreenshotRecognitionResults results;
            results.key = ScreenshotRecognitionCopyTestAccess::targetKey(*session);
            auto presentation = std::make_shared<ScreenshotOcrPresentation>();
            presentation->selection = selection.selection;
            presentation->lines.push_back(
                {QStringLiteral("Recognized text"), 1.0,
                 QPolygonF{QPointF(15, 15), QPointF(60, 15), QPointF(60, 35), QPointF(15, 35)}});
            presentation->prepareForRendering();
            results.text = ScreenshotOcrRecognitionResult{presentation};
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
            const bool switchToCachedOcr =
                workflow == Workflow::Translation &&
                followUp == QStringLiteral("copy_text_and_end_screenshot");
            if (switchToCachedOcr) {
                results.translatedText = std::make_shared<ScreenshotOcrPresentation>(*presentation);
                results.translatedText->lines[0].text = QStringLiteral("Translated text");
                results.translatedTextComplete = true;
            }
#endif
            session->seedRecognitionResults(std::move(results));
            const auto view = visibleRecognitionWindow();
            if (workflow != Workflow::Translation)
                require(view && view->previewClipboardMimeData(),
                        "interactive recognition shows the text preview");
            QCoreApplication::processEvents();
            if (workflow != Workflow::Translation && !session->editing()) {
                waitUntil([&] { return presentation->lines[0].backgroundFillColor.isValid(); },
                          "the visible OCR presentation receives its prepared background");
            }
            require(session->active(),
                    "copy-and-end workflows preserve their session termination behavior");
            const bool copied =
                (workflow != Workflow::Translation &&
                 (followUp == QStringLiteral("copy_text") ||
                  (workflow == Workflow::Quick && followUp == QStringLiteral("quick_copy_text"))));
            require(QApplication::clipboard()->text() ==
                        (copied ? QStringLiteral("Recognized text")
                                : QStringLiteral("Previous clipboard")),
                    "workflow background policy preserves automatic clipboard behavior");
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
            if (switchToCachedOcr) {
                ScreenshotToolbarWindow* toolbar = nullptr;
                for (auto* widget : QApplication::topLevelWidgets()) {
                    auto* candidate = qobject_cast<ScreenshotToolbarWindow*>(widget);
                    if (candidate && candidate->isVisible()) {
                        toolbar = candidate;
                        break;
                    }
                }
                require(session->translating() && toolbar &&
                            toolbar->palette()->activeTool() ==
                                ScreenshotToolPalette::Tool::TextTranslation,
                        "translation must be active before switching to cached OCR");
                require(toolbar->palette()->activateToolShortcut(ScreenshotToolPalette::Tool::Ocr),
                        "switch to OCR through the screenshot toolbar");
                require((!session || !session->active()) && !visibleRecognitionWindow() &&
                            QApplication::clipboard()->text() == u"Previous clipboard",
                        "cached copy-and-end closes before publication");
                waitUntil(
                    [&] {
                        return (!session || !session->active()) &&
                               QApplication::clipboard()->text() ==
                                   QStringLiteral("Recognized text");
                    },
                    "switching to OCR copies the source text after capture closes");
            }
#endif
            if (workflow == Workflow::Ordinary && followUp == QStringLiteral("no_action")) {
                ScreenshotControllerTestAccess::commands(controller).copySelectionToClipboard();
                waitUntil(
                    [] {
                        return QApplication::clipboard()->text() ==
                               QStringLiteral("Recognized text");
                    },
                    "the primary copy exports the recognized text");
                require(!session || !session->active(), "the primary copy closes capture");
            }
            controller.mcpCancelCapture();
        }
    }
    require(QDir(exports.path()).entryList(QDir::Files).isEmpty(),
            "recognized text never runs image export tasks");
}

void automaticCopyWaitsForFormattingWithoutShowingText() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    const snow_shot::storage::TextRecognitionSettings text;
    const auto previousAction = settings.autoExecuteAfterTextRecognition();
    const auto previousFormatting = text.defaultFormatting();
    const auto previousPunctuation = text.defaultPunctuation();
    const auto previousModel = text.modelType();
    const auto restore = qScopeGuard([&] {
        settings.setAutoExecuteAfterTextRecognition(previousAction);
        text.setDefaultFormatting(previousFormatting);
        text.setDefaultPunctuation(previousPunctuation);
        text.setModelType(previousModel);
    });
    require(settings.setAutoExecuteAfterTextRecognition(
                QStringLiteral("copy_text_and_end_screenshot")) &&
                text.setDefaultFormatting(QStringLiteral("smart")) &&
                text.setDefaultPunctuation(QStringLiteral("full")),
            "configure automatic smart copy with punctuation conversion");
    for (const bool manual : {false, true}) {
        for (const bool superseded : {false, true}) {
            PendingRecognition provider;
            ScreenshotController controller(nullptr, nullptr, &provider);
            auto* clipboard = QApplication::clipboard();
            clipboard->setText(QStringLiteral("Previous clipboard"));
            ScreenshotSelectionParams params;
            params.selection = QRect(10, 10, 60, 40);
            require(settings.setAutoExecuteAfterTextRecognition(
                        manual ? QStringLiteral("no_action")
                               : QStringLiteral("copy_text_and_end_screenshot")) &&
                        text.setDefaultPunctuation(QStringLiteral("full")),
                    "configure smart copy");
            Access::prepareSelection(controller, fixture(), params);
            Access::presentSelection(controller);
            Access::confirmCaptureSelection(controller,
                                            ScreenshotController::CaptureAction::RecognizeText);
            if (manual) {
                provider.completeSplitWord(params.selection);
                Access::commands(controller).copySelectionToClipboard();
            }
            require(Access::interaction(controller).inactive() && !visibleRecognitionWindow(),
                    "close before formatting a pending or completed result");
            waitUntil([&] { return provider.requests == 1; }, "one OCR request");
            if (!manual)
                provider.completeSplitWord(params.selection);
            waitUntil([&] { return bool(provider.paragraphs); }, "wait for smart grouping");
            require(clipboard->text() == u"Previous clipboard",
                    "no clipboard write before formatting");
            text.setDefaultPunctuation(QStringLiteral("half"));
            if (superseded)
                clipboard->setText(QStringLiteral("Newer clipboard"));
            provider.paragraphs({{{0, 1}}, {}});
            const auto expected = superseded ? QStringLiteral("Newer clipboard")
                                             : QStringLiteral("translation") + QChar(0xFF01);
            waitUntil([&] { return !controller.blocksMemoryTrimming(); }, "finish formatting");
            require(clipboard->text() == expected && provider.requests == 1,
                    "honor punctuation at copy time and preserve a newer clipboard");
        }
    }
}

void queuedRecognitionDoesNotOverrideReselection(const QString& directory) {
    ScreenshotOcrRecognitionService recognition(isolatedRecognitionOptions(directory));
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 10, 60, 40);

    enum class Scenario { Reselect, Restart, Move, ReplaceTool, ReplaceBounds };
    for (auto scenario : {Scenario::Reselect, Scenario::Restart, Scenario::Move,
                          Scenario::ReplaceTool, Scenario::ReplaceBounds}) {
        ScreenshotController controller(nullptr, nullptr, &recognition);
        ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
        auto* palette = ScreenshotControllerTestAccess::toolbar(controller)->palette();
        QString error;
        require(controller.mcpSetTool(QStringLiteral("ocr"), &error),
                "queue recognition activation after selection confirmation");
        require(palette->activeTool() == ScreenshotToolPalette::Tool::Move &&
                    controller.mcpState().value(QStringLiteral("active_tool")).toString() ==
                        QStringLiteral("move"),
                "recognition restoration waits until the input event finishes");
        if (scenario == Scenario::Reselect) {
            ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
        } else if (scenario == Scenario::Restart) {
            controller.mcpCancelCapture();
            ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
        } else if (scenario == Scenario::ReplaceBounds) {
            ScreenshotControllerTestAccess::presentSelection(controller);
            require(controller.mcpSetSelection(
                        {{QStringLiteral("bounds"), QJsonArray{20, 20, 25, 20}}}, &error),
                    "replace the queued request's region before dispatch");
        } else {
            if (scenario == Scenario::ReplaceTool) {
                require(controller.mcpSetTool(QStringLiteral("table"), &error),
                        "a later recognition command replaces the queued tool");
            }
            require(controller.mcpSetTool(QStringLiteral("move"), &error),
                    "an explicit Edit selection command supersedes queued recognition");
        }
        bool dispatched = false;
        QTimer::singleShot(0, &controller, [&] { dispatched = true; });
        waitUntil([&] { return dispatched; }, "dispatch queued recognition restoration");
        require(palette->activeTool() == ScreenshotToolPalette::Tool::Move &&
                    controller.mcpState().value(QStringLiteral("active_tool")).toString() ==
                        QStringLiteral("move"),
                "stale recognition restoration cannot override selection or explicit tool changes");
        require(!recognition.storageBusy() && recognition.liveWorkerCount() == 0,
                "discarded recognition restoration must not request model work");
    }
}

#if SNOW_SHOT_ENABLE_QR_RECOGNITION
void automaticQrWaitsForStableConfirmation() {
    class Decoder final : public ScreenshotQrRecognitionPort {
      public:
        RequestToken recognize(QImage image, QObject*, Completion finished,
                               ScreenshotQrRecognitionMode mode) override {
            require(mode == ScreenshotQrRecognitionMode::QrOnly,
                    "the deferred confirmation requests only QR recognition");
            inspections.append(image.size());
            completion = std::move(finished);
            return static_cast<RequestToken>(inspections.size());
        }
        void cancel(RequestToken) override {}

        QList<QSize> inspections;
        Completion completion;
    };

    const snow_shot::storage::ScreenshotSettings settings;
    const bool previous = settings.autoRecognizeQrCode();
    const auto restore = qScopeGuard([&] { settings.setAutoRecognizeQrCode(previous); });
    require(settings.setAutoRecognizeQrCode(true), "enable the automatic QR fixture");

    ScreenshotController controller;
    const auto qrController = [&] { return controller.findChild<ScreenshotQrController*>(); };
    auto decoder = std::make_unique<Decoder>();
    auto* const scans = decoder.get();
    ScreenshotControllerTestAccess::setQrRecognition(controller, std::move(decoder));
    ScreenshotSelectionParams initial;
    initial.selection = QRect(10, 10, 60, 45);
    const auto confirm = [&] {
        ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), initial);
        ScreenshotControllerTestAccess::confirmCaptureSelection(
            controller, ScreenshotController::CaptureAction::None);
    };
    confirm();
    require(!qrController(), "confirmation defers automatic recognition to the event loop");
    controller.mcpCancelCapture();
    QCoreApplication::processEvents();
    require(!qrController(), "cancelling before dispatch avoids starting automatic recognition");

    confirm();
    ScreenshotControllerTestAccess::interaction(controller).enterScrollingCapture();
    QCoreApplication::processEvents();
    require(!qrController() && scans->inspections.isEmpty(),
            "automatic recognition waits while the scrolling viewport is active");
    controller.mcpCancelCapture();

    confirm();
    auto& input = ScreenshotControllerTestAccess::overlayInput(controller);
    QString error;
    const QJsonObject replacement{{QStringLiteral("type"), QStringLiteral("rectangle")},
                                  {QStringLiteral("bounds"), QJsonArray{20, 20, 25, 20}}};
    require(controller.mcpSetSelection(replacement, &error),
            "replace a pending native confirmation through MCP");
    ScreenshotControllerTestAccess::commands(controller).setMoveTool();
    QWheelEvent resize(QPointF(25, 25), QPointF(25, 25), {}, QPoint(0, 120), Qt::NoButton,
                       Qt::NoModifier, Qt::NoScrollPhase, false);
    require(input.handleWheel(nullptr, resize) &&
                ScreenshotControllerTestAccess::selection(controller).pixelSelection().size() ==
                    QSize(27, 22),
            "wheel input resizes the confirmed selection before the first scan");
    input.beginRegionOperation(true);
    require(input.selectionTransactionActive(), "begin a region edit before automatic recognition");
    QCoreApplication::processEvents();
    require(!qrController(), "automatic recognition must wait for the active region edit");

    require(input.cancelRegionOperation(), "roll back the region edit without a new confirmation");
    QCoreApplication::processEvents();
    auto* const qr = qrController();
    require(qr && qr->busy(), "automatic recognition starts as soon as the selection is stable");
    waitUntil([&] { return !scans->inspections.isEmpty(); },
              "the resized selection must reach the automatic decoder");
    require(scans->inspections == QList<QSize>{QSize(27, 22)},
            "automatic QR renders the latest stable geometry once");
    scans->completion({{QStringLiteral("fixture")},
                       {},
                       {{QStringLiteral("fixture"), QPolygonF{QPointF(2, 2), QPointF(12, 2),
                                                              QPointF(12, 12), QPointF(2, 12)}}}});
    require(qr->available(), "a detection from the final confirmation reaches the editor");

    require(controller.mcpSetSelection(replacement, &error),
            "adjust the confirmation after automatic recognition");
    QCoreApplication::processEvents();
    require(scans->inspections.size() == 1 && qr->available(),
            "later confirmations reuse the current automatic result during the same capture");
    controller.mcpCancelCapture();
    require(!qr->available(), "ending the capture clears the automatic result");
}
#endif

void failedWriteAfterClipboardClearReportsError() {
    using Type = adqt::widgets::AdMessage::Type;
    // Simulate a backend that clears the clipboard, then fails during the queued write.
    class FailingMimeData final : public QMimeData {
      public:
        QStringList formats() const override {
            if (!writing)
                return QMimeData::formats();
            QApplication::clipboard()->clear();
            return {};
        }
        bool writing = false;
    };
    ScreenshotController controller;
    adqt::widgets::AdMessageService::destroyAll();
    auto* clipboard = QApplication::clipboard();
    clipboard->setText(QStringLiteral("Before failed write"));
    auto mime = std::make_unique<FailingMimeData>();
    mime->setText(QStringLiteral("Recognition result"));
    const QPointer<FailingMimeData> pending(mime.get());
    ScreenshotControllerTestAccess::publishRecognitionPayload(controller, std::move(mime));
    require(pending, "the write is queued after the recognition payload is prepared");
    pending->writing = true;
    waitUntil([] { return !desktopMessages(Type::Error).isEmpty(); },
              "a failed write can change the clipboard revision and still report an error");
    require(clipboard->text().isEmpty() &&
                desktopMessages(Type::Error)
                    .contains(QStringLiteral("Failed to write to the clipboard")) &&
                desktopMessages(Type::Success).isEmpty(),
            "only the clipboard write error is shown after a failed publication");
}

void captureResultCopyEntryPoints() {
    using Access = ScreenshotControllerTestAccess;
    const auto shutter = enableExportShutterSound();
    require(snow_shot::storage::ScreenshotSettings().setAutoExecuteAfterTextRecognition(
                QStringLiteral("no_action")),
            "defer copying until the user requests it");
    enum class Entry {
        Pending,
        FailureOnClose,
        RetryAfterFailure,
        RetryWhileActive,
        Toolbar,
        Keyboard,
        SupersededOnClose
    };
    for (const auto entry :
         {Entry::Pending, Entry::FailureOnClose, Entry::RetryAfterFailure, Entry::RetryWhileActive,
          Entry::Toolbar, Entry::Keyboard, Entry::SupersededOnClose}) {
        int sounds = 0;
        PendingRecognition recognition;
        ScreenshotController controller(nullptr, nullptr, &recognition);
        Access::setShutterSoundPlayer(controller, [&] { ++sounds; });
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 60, 40);
        Access::prepareSelection(controller, fixture(), params);
        const QPointer<ScreenshotOverlayWindow> overlay = Access::presentSelection(controller);
        require(overlay && overlay->isVisible(), "present the capture copy overlay");
        Access::confirmCaptureSelection(controller,
                                        ScreenshotController::CaptureAction::RecognizeText);
        const QPointer<ScreenshotRecognitionSessionController> session =
            controller.findChild<ScreenshotRecognitionSessionController*>();
        require(session && session->active(), "start the capture recognition session");
        auto* clipboard = QApplication::clipboard();
        clipboard->setText(QStringLiteral("Before result copy"));
        if (entry == Entry::FailureOnClose) {
            adqt::widgets::AdMessageService::destroyAll();
            QObject::connect(
                &controller, &ScreenshotController::mcpCaptureTerminated, &controller,
                [&] { recognition.complete({nullptr, QStringLiteral("Failure during close")}); },
                Qt::SingleShotConnection);
            Access::commands(controller).copySelectionToClipboard();
            waitUntil([&] { return !controller.blocksMemoryTrimming(); },
                      "retire a failed request during capture teardown");
            require(clipboard->text() == u"Before result copy" && recognition.requests == 1 &&
                        desktopMessages(adqt::widgets::AdMessage::Type::Error)
                            .contains(QStringLiteral("Failure during close")),
                    "a failure during teardown must not restart recognition");
            continue;
        }
        const bool retry = entry == Entry::RetryAfterFailure || entry == Entry::RetryWhileActive;
        if (retry) {
            recognition.complete({nullptr, QStringLiteral("Previous OCR failed")});
            if (entry == Entry::RetryAfterFailure)
                Access::commands(controller).setMoveTool();
            require(session->active() == (entry == Entry::RetryWhileActive),
                    "retry from both the failed OCR tool and the original selection");
            Access::commands(controller).recognizeTextAndCopy();
            waitUntil([&] { return recognition.requests == 2 && recognition.target; },
                      "a new command retries failed OCR on the same selection");
        } else if (entry == Entry::Pending) {
            require(!session->hasTextResult(), "recognition has not produced a result yet");
            Access::commands(controller).copySelectionToClipboard();
            require((!session || !session->active()) && !visibleRecognitionWindow() &&
                        clipboard->text() == u"Before result copy",
                    "early Copy ends capture while retaining the pending session");
        }
        recognition.completeText(params.selection, QStringLiteral("Capture result"));
        if (entry == Entry::Pending || retry) {
            waitUntil([&] { return clipboard->text() == u"Capture result"; },
                      "pending recognition copies the final result");
            continue;
        }
        waitUntil([] { return bool(visibleRecognitionWindow()); }, "show the OCR result");
        if (entry == Entry::Toolbar || entry == Entry::Keyboard) {
            session->beginTextEditing();
            session->setTextDraft(entry == Entry::Keyboard ? QString{}
                                                           : QStringLiteral("Hidden draft"));
            session->endTextEditing();
        }
        const auto confirmClosed = [session, overlay] {
            require((!session || !session->active()) && !visibleRecognitionWindow() &&
                        (!overlay || !overlay->isVisible()),
                    "the recognition window is already closed during publication");
        };
        const auto published =
            QObject::connect(clipboard, &QClipboard::dataChanged, &controller, confirmClosed);
        if (entry == Entry::SupersededOnClose) {
            QObject::connect(
                &controller, &ScreenshotController::mcpCaptureTerminated, &controller,
                [clipboard] { clipboard->setText(QStringLiteral("Newer clipboard")); },
                Qt::SingleShotConnection);
        }
        if (entry == Entry::Keyboard) {
            auto view = visibleRecognitionWindow();
            view->activateWindow();
            view->setFocus();
            QApplication::processEvents();
            auto* presentation = ScreenshotRecognitionWindowTestAccess::ocrPresentation(*view);
            require(presentation, "restore the source overlay after clearing the editor");
            presentation->beginTextSelection(ScreenshotOcrTextPosition{0, 8});
            presentation->updateTextSelection(ScreenshotOcrTextPosition{0, 14});
            presentation->finishTextSelection();
            view->updateOcrSelection();
            require(presentation->selectedText() == u"result",
                    "select part of the restored overlay");
            for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
                if (!view)
                    break;
                PhysicalKeyEvent event(type, Qt::Key_C, Qt::ControlModifier);
                QApplication::sendEvent(view, &event);
            }
        } else {
            clickCaptureCopy();
        }
        const auto expected = entry == Entry::SupersededOnClose ? QStringLiteral("Newer clipboard")
                              : entry == Entry::Keyboard        ? QStringLiteral("result")
                                                                : QStringLiteral("Capture result");
        waitUntil([&] { return clipboard->text() == expected; },
                  "copy the visible overlay or selection unless a newer write wins");
        QCoreApplication::processEvents();
        require(clipboard->text() == expected, "a detached copy preserves a newer clipboard");
        require(sounds == 0, "copying recognized text remains silent");
        confirmClosed();
        QObject::disconnect(published);
    }
}

#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
void delayedMarkdownConversionMessage() {
    using Type = adqt::widgets::AdMessage::Type;
    using Access = ScreenshotRecognitionCopyTestAccess;
    using Session = ScreenshotRecognitionSessionController;
    translation_tests::Server server;
    server.holdModels = true;
    SnowShotApiClient api(server.url());
    Session session(nullptr, nullptr, &api, {});
    const auto image = fixture();
    session.setTarget({QStringLiteral("delayed-markdown"), image, image.rect()});
    session.activate(Session::Mode::Markdown);
    const auto publication =
        ScreenshotClipboardService::reservePublication(QApplication::clipboard());
    session.detachForCopy(ScreenshotRecognitionCopy::Result, false, publication);
    session.prepareBackgroundCopy([](auto, const QString&) {});
    Access::start(session);
    Access::expireDelay(session);
    waitUntil([&] { return !server.pendingModels.isEmpty(); }, "hold model discovery");
    require(desktopMessages(Type::Loading).isEmpty(), "model lookup alone stays quiet");
    server.respondModels();
    waitUntil(
        [&] { return !server.streams.isEmpty() && !desktopMessages(Type::Loading).isEmpty(); },
        "display Loading when conversion starts after the deadline");
    require(desktopMessages(Type::Loading) == QStringList{QStringLiteral("Converting to Markdown")},
            "name the late conversion once");
    session.cancelFullTextCopy();
    require(desktopMessages(Type::Loading).isEmpty(), "cancel a late conversion message");
}

void streamingConversionCopies() {
    using Access = ScreenshotControllerTestAccess;
    using Type = adqt::widgets::AdMessage::Type;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const auto previous = settings.visionModel();
    const auto restore = qScopeGuard([&] { settings.setVisionModel(previous); });
    require(settings.setVisionModel(QStringLiteral("vision")),
            "choose the fixture conversion model");
    for (const bool fail : {false, true}) {
        adqt::widgets::AdMessageService::destroyAll();
        translation_tests::Server server;
        SnowShotApiClient api(server.url());
        ScreenshotController controller(nullptr, nullptr, nullptr, &api);
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 100, 60);
        Access::prepareSelection(controller, fixture(), params);
        Access::presentSelection(controller);
        auto& commands = Access::commands(controller);
        commands.setHtmlTool();
        waitUntil([&] { return server.streams.size() == 1; }, "start HTML conversion");
        server.delta(0, QStringLiteral("<p>First"));
        waitUntil(
            [] {
                const auto window = visibleRecognitionWindow();
                const auto mime = window ? window->previewClipboardMimeData() : nullptr;
                return mime && mime->text().contains(u"First");
            },
            "render the first conversion fragment");
        auto* clipboard = QApplication::clipboard();
        clipboard->setText(QStringLiteral("Previous"));
        commands.copySelectionToClipboard();
        QCoreApplication::processEvents();
        require(Access::interaction(controller).inactive() && !visibleRecognitionWindow() &&
                    clipboard->text() == u"Previous" && desktopMessages(Type::Success).isEmpty(),
                "a partial conversion closes the capture without publishing its preview");
        auto* session = controller.findChild<ScreenshotRecognitionSessionController*>(
            QString(), Qt::FindDirectChildrenOnly);
        require(session, "the controller owns the detached conversion");
        ScreenshotRecognitionCopyTestAccess::expireDelay(*session);
        require(desktopMessages(Type::Loading) == QStringList{QStringLiteral("Converting to HTML")},
                "a partial conversion still needs a Loading message");
        if (fail)
            server.fail(0);
        else {
            server.delta(0, QStringLiteral(" and last</p>"));
            server.finish(0);
        }
        waitUntil([&] { return !controller.blocksMemoryTrimming(); }, "finish the conversion");
        require(desktopMessages(Type::Loading).isEmpty(), "success and failure close Loading");
        require(server.streams.size() == 1, "never repeat a conversion on copy");
        if (fail) {
            require(clipboard->text() == u"Previous" && desktopMessages(Type::Success).isEmpty() &&
                        desktopMessages(Type::Error).join(u' ').contains(u"test failure"),
                    "a failed stream preserves the clipboard and reports the provider error");
        } else {
            require(clipboard->text() == u"<p>First and last</p>" &&
                        clipboard->mimeData()->html() == clipboard->text() &&
                        desktopMessages(Type::Success)
                            .contains(QStringLiteral("HTML copied to clipboard")),
                    "only complete HTML is published");
        }
    }
}
#endif

#if !SNOW_SHOT_EDITION_MINI
void cachedRecognitionCopies() {
    using Access = ScreenshotControllerTestAccess;
    using Mode = ScreenshotRecognitionSessionController::Mode;
    using Type = adqt::widgets::AdMessage::Type;
    using Format = SnowShotImageConversionFormat;
    const snow_shot::storage::ScreenshotImageConversionSettings settings;
    const auto previous = settings.visionModel();
    const auto restore = qScopeGuard([&] { settings.setVisionModel(previous); });
    const auto model = QStringLiteral("vision-test");
    settings.setVisionModel(model);
    const auto html = QStringLiteral("<p><strong>Converted</strong></p>");
    const auto markdown = QStringLiteral("# Converted");
    struct Case {
        Mode mode;
        QString text;
        QString success;
    };
    const QList<Case> cases{
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
        {Mode::Table, QStringLiteral("Name\tValue"), QStringLiteral("Table copied to clipboard")},
#endif
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        {Mode::Qr, QStringLiteral("First\nSecond"),
         QStringLiteral("Barcode content copied to clipboard")},
#endif
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
        {Mode::Latex, QStringLiteral("x^3"), QStringLiteral("LaTeX formula copied to clipboard")},
#endif
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
        {Mode::Markdown, markdown, QStringLiteral("Markdown copied to clipboard")},
        {Mode::Html, html, QStringLiteral("HTML copied to clipboard")},
#endif
    };
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "isolate model discovery");
    SnowShotApiClient client(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    for (const auto& test : cases) {
        adqt::widgets::AdMessageService::destroyAll();
        PendingRecognition provider;
        ScreenshotController controller(nullptr, nullptr, &provider, &client);
        ScreenshotSelectionParams params;
        params.selection = QRect(10, 10, 100, 60);
        Access::prepareSelection(controller, fixture(), params);
        Access::presentSelection(controller);
        auto& commands = Access::commands(controller);
        commands.setOcrTool();
        auto* session = controller.findChild<ScreenshotRecognitionSessionController*>();
        require(session && session->active(), "prepare the current selection cache");
        auto results = session->cachedRecognitionResults();
        results.tableModelSelection.clear();
        results.latexModelSelection.clear();
        // Exceed the synchronous import limit so the cached table is still being parsed.
        results.table.emplace().html =
            QStringLiteral("<table><tr><td>Name</td><td>Value</td></tr></table>") +
            QString(20000, u' ');
        results.latex.emplace().latex = QStringLiteral("x^2");
        results.latexDraft = QStringLiteral("x^3");
        results.qr.emplace().contents = {QStringLiteral("First"), QStringLiteral("Second")};
        results.conversions = {{Format::Markdown, model, markdown}, {Format::Html, model, html}};
        for (auto& conversion : results.conversions)
            conversion.modelFingerprint = client.modelFingerprint(model);
        session->seedRecognitionResults(std::move(results));
        switch (test.mode) {
        case Mode::Table:
            commands.setTableTool();
            break;
        case Mode::Latex:
            commands.setLatexTool();
            break;
        case Mode::Qr:
            commands.setQrTool();
            break;
        case Mode::Markdown:
            commands.setMarkdownTool();
            break;
        case Mode::Html:
            commands.setHtmlTool();
            break;
        default:
            require(false, "unexpected cached recognition tool");
        }
        require(session->mode() == test.mode, "activate the requested cached recognition tool");
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
        if (test.mode == Mode::Markdown || test.mode == Mode::Html) {
            const auto window = visibleRecognitionWindow();
            require(window, "display the cached conversion preview");
            auto* preview = window->findChild<QTextBrowser*>(
                QStringLiteral("screenshotImageConversionPreview"));
            require(preview, "find the rendered conversion");
            waitUntil([&] { return preview->toPlainText().contains(u"Converted"); },
                      "render the cached conversion");
            preview->setTextCursor(preview->document()->find(QStringLiteral("vert")));
            const auto selection = window->previewClipboardMimeData();
            require(selection && selection->text() == u"vert",
                    "preview Copy offers only the selected rendered text");
        }
#endif
        auto* clipboard = QApplication::clipboard();
        clipboard->setText(QStringLiteral("Previous"));
        commands.copySelectionToClipboard();
        require(Access::interaction(controller).inactive() && clipboard->text() == u"Previous",
                "close immediately even if the cached result still needs parsing");
        ScreenshotRecognitionCopyTestAccess::start(*session);
        ScreenshotRecognitionCopyTestAccess::expireDelay(*session);
        require(desktopMessages(Type::Loading).isEmpty(), "copying cached results stays quiet");
        waitUntil([&] { return !controller.blocksMemoryTrimming(); },
                  "complete cached result copy");
        const auto* mime = clipboard->mimeData();
        if (!mime || mime->text() != test.text ||
            !desktopMessages(Type::Success).contains(test.success)) {
            std::cerr << "Expected " << test.success.toStdString() << ", received "
                      << desktopMessages(Type::Success).join(u' ').toStdString() << " "
                      << desktopMessages(Type::Error).join(u' ').toStdString() << "\n";
            require(false, "copy the complete result and show the matching success Message");
        }
        if (test.mode == Mode::Table)
            require(mime->hasHtml() && mime->formats().size() >= 3,
                    "preserve spreadsheet and editor formats");
        if (test.mode == Mode::Html)
            require(mime->html() == html, "preserve exact HTML source and text fallback");
        if (test.mode == Mode::Markdown)
            require(!mime->hasHtml(), "Markdown remains source text");
    }
}
#endif

#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
void captureDocumentCopyDetaches() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    const bool previousCopyAsFile = settings.copyImageFileToClipboard();
    const auto restore =
        qScopeGuard([&] { settings.setCopyImageFileToClipboard(previousCopyAsFile); });
    QTcpServer server;
    require(server.listen(QHostAddress::LocalHost), "document copy test server listens");
    SnowShotApiClient client(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
    enum class Output { Html, File, EmptyFile };
    for (const auto output : {Output::Html, Output::File, Output::EmptyFile}) {
        const bool asFile = output != Output::Html;
        require(settings.setCopyImageFileToClipboard(asFile), "configure document copy format");
        ScreenshotController controller(nullptr, nullptr, nullptr, &client);
        ScreenshotSelectionParams selection;
        selection.selection = QRect(0, 0, 120, 80);
        Access::prepareSelection(controller, fixture(), selection);
        Access::presentSelection(controller);
        auto& commands = Access::commands(controller);
        commands.setDocumentTool();
        const QPointer<ScreenshotRecognitionSessionController> session =
            controller.findChild<ScreenshotRecognitionSessionController*>();
        require(session && session->active(), "activate the capture document session");
        session->cancelWorkflow();
        auto results = session->cachedRecognitionResults();
        auto document = std::make_shared<ScreenshotRecognizedDocument>();
        if (output != Output::EmptyFile)
            document->html = QStringLiteral("<p>Detached document copy</p>") + QString(34000, u' ');
        results.document = std::move(document);
        session->seedRecognitionResults(std::move(results));
        session->activate(ScreenshotRecognitionSessionController::Mode::Document);

        auto* clipboard = QApplication::clipboard();
        clipboard->setText(QStringLiteral("Before document copy"));
        const auto published =
            QObject::connect(clipboard, &QClipboard::dataChanged, &controller, [session] {
                require((!session || !session->active()) && !visibleRecognitionWindow(),
                        "document copy closes capture before publishing");
            });
        commands.copySelectionToClipboard();
        require(!session->active() && !visibleRecognitionWindow() &&
                    clipboard->text() == QStringLiteral("Before document copy"),
                "document copy closes before asynchronous preparation");
        ScreenshotRecognitionCopyTestAccess::start(*session);
        ScreenshotRecognitionCopyTestAccess::expireDelay(*session);
        require(desktopMessages(adqt::widgets::AdMessage::Type::Loading).isEmpty(),
                "cached document previews and file exports stay quiet");
        if (output == Output::EmptyFile) {
            waitUntil(
                [] {
                    return desktopMessages(adqt::widgets::AdMessage::Type::Error)
                        .contains(QStringLiteral("No document recognized"));
                },
                "empty document displays a desktop message");
            require(Access::interaction(controller).inactive() &&
                        clipboard->text() == u"Before document copy",
                    "a failed document export leaves the screenshot closed and clipboard intact");
            QObject::disconnect(published);
            continue;
        }
        waitUntil(
            [&] {
                const auto* mime = clipboard->mimeData();
                if (!asFile)
                    return mime->html().contains(QStringLiteral("Detached document copy"));
                if (!mime->hasUrls())
                    return false;
                QFile file(mime->urls().constFirst().toLocalFile());
                return file.open(QIODevice::ReadOnly) &&
                       file.readAll().contains("Detached document copy");
            },
            "the prepared document remains copyable after capture ends");
        QObject::disconnect(published);
    }
}
#endif

void sendMouse(QWidget& target, QEvent::Type type, const QPointF& point, Qt::MouseButton button,
               Qt::MouseButtons buttons) {
    QMouseEvent event(type, point, target.mapToGlobal(point), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&target, &event);
}

void recognitionWindowsFollowSelectionTransitions(const QString& directory) {
    const snow_shot::storage::ScreenshotSettings settings;
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    require(settings.setAutoRecognizeQrCode(false),
            "recognition transition tests must not run automatic QR recognition");
#endif
    require(settings.setAutoExecuteAfterTextRecognition(QStringLiteral("no_action")),
            "recognition transition tests must not run automatic follow-up commands");
    for (const QString& tool : {QStringLiteral("ocr"), QStringLiteral("text_translation")}) {
        for (const bool resize : {false, true}) {
            ScreenshotOcrRecognitionService recognition(isolatedRecognitionOptions(directory));
            ScreenshotController controller(nullptr, nullptr, &recognition);
            QImage image(240, 180, QImage::Format_RGB32);
            image.fill(Qt::white);
            ScreenshotSelectionParams params;
            params.selection = QRect(40, 40, 120, 100);
            ScreenshotControllerTestAccess::prepareSelection(controller, image, params);
            auto* overlay = ScreenshotControllerTestAccess::presentSelection(controller);
            require(overlay != nullptr && overlay->isVisible(), "present the capture overlay");
            QString error;
            const auto activeTool = [&] {
                return controller.mcpState().value(QStringLiteral("active_tool")).toString();
            };
            require(controller.mcpSetTool(tool, &error), "activate recognition for selection");
            waitUntil([&] { return activeTool() == tool && visibleRecognitionWindow(); },
                      "recognition must present an input-bearing window");
            const QPointer<ScreenshotRecognitionWindow> original = visibleRecognitionWindow();
            if (resize) {
                const QPointF edge(original->width() - 1, original->height() / 2);
                sendMouse(*original, QEvent::MouseButtonPress, edge, Qt::LeftButton,
                          Qt::LeftButton);
                require(original && original->isVisible() && activeTool() == QStringLiteral("move"),
                        "a resize must retain its recognition event receiver until release");
                sendMouse(*original, QEvent::MouseMove, edge + QPointF(20, 0), Qt::NoButton,
                          Qt::LeftButton);
                require(original && original->isVisible(),
                        "the recognition resize receiver must survive pointer movement");
                sendMouse(*original, QEvent::MouseButtonRelease, edge + QPointF(20, 0),
                          Qt::LeftButton, Qt::NoButton);
            } else {
                auto* canvas = overlay->canvas();
                sendMouse(*canvas, QEvent::MouseButtonPress, {200, 160}, Qt::RightButton,
                          Qt::RightButton);
                sendMouse(*canvas, QEvent::MouseButtonRelease, {200, 160}, Qt::RightButton,
                          Qt::NoButton);
                require(!original || !original->isVisible(),
                        "reselection must retire the old recognition input surface");
                require(activeTool() == QStringLiteral("move") &&
                            controller.mcpState()
                                    .value(QStringLiteral("selection"))
                                    .toObject()
                                    .value(QStringLiteral("bounds"))
                                    .toArray() == QJsonArray{0, 0, 0, 0},
                        "outside right click must enter empty selection mode");
                QCoreApplication::processEvents();
                QWidget* receiver = QApplication::widgetAt(canvas->mapToGlobal(QPoint(60, 60)));
                require(receiver != nullptr && receiver->window() == overlay,
                        "the previous capture area must receive reselection input");
                sendMouse(*canvas, QEvent::MouseButtonPress, {60, 60}, Qt::LeftButton,
                          Qt::LeftButton);
                sendMouse(*canvas, QEvent::MouseMove, {99, 89}, Qt::NoButton, Qt::LeftButton);
                sendMouse(*canvas, QEvent::MouseButtonRelease, {99, 89}, Qt::LeftButton,
                          Qt::NoButton);
            }
            require(activeTool() == tool && visibleRecognitionWindow(),
                    "selection completion must restore recognition before returning to the event "
                    "loop");
            const auto bounds = controller.mcpState()
                                    .value(QStringLiteral("selection"))
                                    .toObject()
                                    .value(QStringLiteral("bounds"))
                                    .toArray();
            require(resize ? bounds.at(2).toInt() > 120 : bounds == QJsonArray{60, 60, 40, 30},
                    "the replacement selection must keep the completed gesture geometry");
            const QPointer<ScreenshotRecognitionWindow> restored = visibleRecognitionWindow();
            const bool retired =
                resize ? controller.mcpSetTool(QStringLiteral("move"), &error)
                       : controller.mcpSetSelection(
                             {{QStringLiteral("bounds"), QJsonArray{20, 20, 25, 20}}}, &error);
            require(
                retired && (!restored || !restored->isVisible()) && !visibleRecognitionWindow() &&
                    activeTool() == QStringLiteral("move") &&
                    ScreenshotControllerTestAccess::toolbar(controller)->palette()->activeTool() ==
                        ScreenshotToolPalette::Tool::Move,
                "Move and explicit selection replacement must both retire recognition");
            controller.mcpCancelCapture();
        }
    }
}

#if defined(Q_OS_WIN) || defined(_WIN32)
void clipboardBitmapKeepsPendingGroupAndVisibility() {
    auto& repository = snow_shot::storage::ApplicationStorage::instance().pinnedWindows();
    snow_shot::presentation::PinnedWindowGroupManager groups(&repository);
    ScreenshotController controller(nullptr, &groups);
    QObject::connect(
        &groups,
        &snow_shot::presentation::PinnedWindowGroupManager::restoreActiveGroupWindowsRequested,
        &controller, &ScreenshotController::restorePinnedWindows);
    const QString originalGroup = groups.activeGroupId();
    const auto otherGroup = groups.createGroup(QStringLiteral("Clipboard test"));
    require(otherGroup.has_value(), "create another pin group");

    const QImage source = fixture();
    const auto startPin = [&] {
        const auto before = repository.summariesIncludingPending();
        QApplication::clipboard()->setImage(source);
        controller.pinClipboardContentToScreen();
        for (const auto& record : repository.summariesIncludingPending()) {
            if (record.pending &&
                std::none_of(before.cbegin(), before.cend(),
                             [&](const auto& prior) { return prior.id == record.id; })) {
                require(record.groupId == groups.activeGroupId(),
                        "the pending bitmap must belong to the initiating group");
                return record.id;
            }
        }
        require(false, "the bitmap must have a reservation before the decode result is delivered");
        return QString{};
    };
    const auto waitForSave = [&](const QString& id, bool hidden) {
        waitUntil([&] { return repository.loadRecord(id).has_value(); },
                  "the clipboard bitmap must persist");
        const auto record = repository.loadRecord(id);
        require(record && record->groupId == originalGroup && record->hidden == hidden &&
                    record->image.convertToFormat(source.format()) == source,
                "the saved bitmap must retain its original group, visibility, and pixels");
        require(visiblePins().isEmpty(), "a hidden or inactive bitmap must stay off screen");
    };

    // Both commands run before the worker's queued GUI completion can be delivered.
    const QString inactiveId = startPin();
    require(groups.setActiveGroup(*otherGroup), "switch away while the bitmap is pending");
    waitForSave(inactiveId, false);
    require(groups.setActiveGroup(originalGroup), "switch back to the bitmap's original group");
    waitUntil([&] { return groups.hasWindow(inactiveId); }, "restore the original group's pin");
    closePins();
    require(repository.remove(inactiveId).success, "clear the group switch fixture");

    const QString hiddenId = startPin();
    controller.togglePinnedWindowsVisibility();
    const auto hidden = repository.summary(hiddenId);
    require(hidden && hidden->pending && hidden->hidden, "Hide All must include the pending pin");
    waitForSave(hiddenId, true);
    controller.togglePinnedWindowsVisibility();
    waitUntil([&] { return groups.hasWindow(hiddenId); }, "Show All must restore the bitmap");
    closePins();
    require(repository.remove(hiddenId).success, "clear the visibility fixture");

    require(groups.setActiveGroup(*otherGroup), "activate the group to delete");
    const QString deletedId = startPin();
    require(groups.deleteSpecifiedGroup(*otherGroup),
            "delete the group while its bitmap is pending");
    waitUntil([] { return ScreenshotExportCoordinator::shared().pendingJobCount() == 0; },
              "the deleted group's clipboard job must settle");
    QCoreApplication::processEvents();
    require(!repository.summary(deletedId) && visiblePins().isEmpty(),
            "deleting the initiating group must not recreate the pin");
}

void directCapturePinsReadyPixels(ScreenshotController& controller) {
    const QImage source = fixture();
    const auto* screen = QGuiApplication::primaryScreen();
    require(screen != nullptr, "direct capture pin needs a screen");
    const auto fit = snow_shot::presentation::fitPinnedImageOnScreen(
        *screen, source.size(), snow_shot::storage::PinToScreenSettings().autoResizeWindow());
    require(fit.valid && fit.initialWindowSize == source.size(),
            "direct capture fixture must fit at its native size");

    ScreenshotClipboardContent content;
    content.image = source;
    require(controller.pinDirectCapture(content, screen->geometry()), "accept direct capture pin");
    const auto topLevels = QApplication::topLevelWidgets();
    require(std::any_of(topLevels.cbegin(), topLevels.cend(),
                        [](const QWidget* widget) {
                            const auto* pin = qobject_cast<const ScreenshotPinnedWindow*>(widget);
                            return pin && pin->isVisible() &&
                                   !pin->persistenceSnapshot().image.isNull();
                        }),
            "direct capture must attach the raster before showing the pin");
    waitUntil([] { return visiblePins().size() == 1; }, "the direct capture pin must be ready");
    const auto record = visiblePins().constFirst()->persistenceSnapshot();
    require(record.image.convertToFormat(source.format()) == source &&
                record.nativeGeometry == fit.nativeGeometry &&
                record.initialWindowSize == fit.initialWindowSize &&
                record.creationSource == snow_shot::storage::PinnedWindowCreationSource::Screenshot,
            "the ready capture pin must preserve pixels, native placement and capture origin");
    closePins();
}
#endif

void clipboardPinPrefersActiveScreenshotSelection() {
    using snow_shot::storage::PinnedWindowCreationSource;

    auto tracker =
        std::make_shared<snow_shot::presentation::ScreenshotCopyTracker>(QApplication::clipboard());
    ScreenshotController controller(nullptr, nullptr, nullptr, nullptr, tracker);
    const QImage screenshot = fixture();
    QImage clipboardImage(40, 24, QImage::Format_RGB32);
    clipboardImage.fill(Qt::green);
    QApplication::clipboard()->setImage(clipboardImage);
    const auto pending = tracker->begin();

    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 60, 42);
    ScreenshotControllerTestAccess::prepareSelection(controller, screenshot, selection);
    const auto* overlay = ScreenshotControllerTestAccess::presentSelection(controller);
    require(overlay && overlay->isVisible(),
            "present the screenshot overlay for clipboard pinning");
    ScreenshotControllerTestAccess::confirmCaptureSelection(
        controller, ScreenshotController::CaptureAction::None);
    controller.pinClipboardContentToScreen();
    require(pending && !tracker->finish(pending, ScreenshotClipboardService::clipboardRevision(
                                                     QApplication::clipboard())),
            "the active selection consumes Pin before a pending copy can claim it");
    waitUntil([] { return visiblePins().size() == 1; }, "clipboard action must create a pin");
    const auto screenshotPin = visiblePins().constFirst()->persistenceSnapshot();
    require(screenshotPin.creationSource == PinnedWindowCreationSource::Screenshot &&
                screenshotPin.image.size() == selection.selection.size(),
            "clipboard action must pin the current screenshot selection");
    closePins();

    controller.pinClipboardContentToScreen();
#if defined(Q_OS_WIN) || defined(_WIN32)
    const auto topLevels = QApplication::topLevelWidgets();
    require(std::none_of(topLevels.cbegin(), topLevels.cend(),
                         [](const QWidget* widget) {
                             return widget->isVisible() &&
                                    qobject_cast<const ScreenshotPinnedWindow*>(widget);
                         }),
            "the clipboard pin must wait for its pixels before showing a window");
#endif
    waitUntil([] { return visiblePins().size() == 1; },
              "clipboard action must still pin when idle");
    const auto clipboardPin = visiblePins().constFirst()->persistenceSnapshot();
    require(clipboardPin.creationSource == PinnedWindowCreationSource::Clipboard &&
                clipboardPin.image.convertToFormat(QImage::Format_RGB32) == clipboardImage,
            "clipboard action must pin the clipboard image after the capture closes");
    closePins();

    ScreenshotControllerTestAccess::prepareSelection(controller, screenshot, selection);
    ScreenshotControllerTestAccess::presentSelection(controller);
    ScreenshotControllerTestAccess::confirmCaptureSelection(
        controller, ScreenshotController::CaptureAction::None);
    auto& input = ScreenshotControllerTestAccess::overlayInput(controller);
    input.beginRegionOperation(true);
    require(input.regionOperationActive(), "a region operation blocks selection shortcuts");
    controller.pinClipboardContentToScreen();
    waitUntil([] { return visiblePins().size() == 1; },
              "clipboard action must fall back when the selection shortcut is blocked");
    const auto fallbackPin = visiblePins().constFirst()->persistenceSnapshot();
    require(fallbackPin.creationSource == PinnedWindowCreationSource::Clipboard &&
                fallbackPin.image.convertToFormat(QImage::Format_RGB32) == clipboardImage,
            "the blocked overlay shortcut must leave the clipboard action available");
    closePins();
    controller.mcpCancelCapture();
}

void combinedCopiesPreserveImagePlacementAndAppearance(ScreenshotController& controller) {
    const QImage image = fixture();
    const QRect geometry(40, 60, image.width(), image.height());
    const auto placement = screenshotClipboardSelectionPlacement(geometry, image.size(),
                                                                 QGuiApplication::primaryScreen());
    require(placement.has_value(), "clipboard placement fixture must be valid");
    ScreenshotClipboardAppearance appearance;
    appearance.rasterSize = image.size();
    appearance.checkerboardEnabled = true;
    appearance.showBorder = false;
    appearance.showShadow = true;
    appearance.borderAppearance = snow_shot::ImageFrame{
        image.size(), QRectF(4, 4, image.width() - 8, image.height() - 8), 6, true, {}};
    QObject receiver;
    for (const auto format : {ScreenshotImageFileFormat::Png, ScreenshotImageFileFormat::Jpeg,
                              ScreenshotImageFileFormat::Pdf}) {
        for (bool removeFile : {false, true}) {
            ScreenshotExportArtifact artifact(
                ScreenshotExportSource::fromImage(image, placement, appearance));
            std::optional<ScreenshotExportClipboardResult> prepared;
            require(artifact.requestClipboardFile(&receiver, format,
                                                  QStringLiteral("clipboard-pin"), {},
                                                  [&](ScreenshotExportClipboardResult result) {
                                                      prepared.emplace(std::move(result));
                                                  }),
                    "combined clipboard export must start");
            waitUntil([&] { return prepared.has_value(); }, "combined export must complete");
            require(prepared->succeeded(), "combined clipboard export must succeed");
            const QString path = prepared->payload.filePath();
            const auto cleanup = qScopeGuard(
                [&] { static_cast<void>(QDir(QFileInfo(path).path()).removeRecursively()); });
            if (removeFile)
                require(QFile::remove(path), "exported clipboard file must be removable");

            // Publish the same representations through Qt so this exercises the real controller
            // without requiring the native desktop clipboard in offscreen Windows tests.
            auto* mime = new QMimeData;
            mime->setData(QStringLiteral("image/png"), prepared->payload.pngBytes());
            mime->setData(screenshotClipboardPlacementNativeMimeType(),
                          prepared->payload.placementBytes());
            mime->setData(screenshotClipboardAppearanceNativeMimeType(),
                          prepared->payload.appearanceBytes());
            mime->setUrls({QUrl::fromLocalFile(path)});
            QApplication::clipboard()->setMimeData(mime);
            controller.pinClipboardContentToScreen();
            const auto scenario = QStringLiteral("combined copy must create a pin (format=%1, "
                                                 "removed=%2)")
                                      .arg(static_cast<int>(format))
                                      .arg(removeFile)
                                      .toUtf8();
            waitUntil([] { return visiblePins().size() == 1; }, scenario.constData());
            const auto record = visiblePins().constFirst()->persistenceSnapshot();
            require(record.nativeGeometry == geometry && record.initialWindowSize == image.size(),
                    "combined clipboard pin must restore its image placement");
            require(record.image.convertToFormat(QImage::Format_RGBA8888) == image &&
                        record.sourceKind ==
                            snow_shot::storage::PinnedWindowSourceKind::ImageData &&
                        record.originalFilePath.isEmpty(),
                    "combined clipboard pin must use the lossless image independently of its file");
            require(record.borderAppearance == appearance.borderAppearance &&
                        record.checkerboardEnabled == appearance.checkerboardEnabled &&
                        !record.showBorder && record.showShadow,
                    "combined clipboard pin must restore all image appearance settings");
            closePins();
        }
    }
}

void fileOnlyClipboardStillPinsEveryFile(ScreenshotController& controller) {
    QTemporaryDir directory;
    require(directory.isValid(), "file-only clipboard fixtures need temporary storage");
    const QString first = directory.filePath(QStringLiteral("first.png"));
    const QString second = directory.filePath(QStringLiteral("second.png"));
    require(fixture().save(first, "PNG") && fixture().save(second, "PNG"),
            "file-only clipboard fixtures must be saved");
    auto* mime = new QMimeData;
    mime->setUrls({QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)});
    QApplication::clipboard()->setMimeData(mime);
    controller.pinClipboardContentToScreen();
    waitUntil([] { return visiblePins().size() == 2; }, "file-only clipboard must pin both files");
    QStringList paths;
    for (auto* pin : visiblePins()) {
        const auto record = pin->persistenceSnapshot();
        require(record.sourceKind == snow_shot::storage::PinnedWindowSourceKind::ClipboardImageFile,
                "file-only clipboard must retain file provenance");
        paths.append(record.originalFilePath);
    }
    require(paths.contains(first) && paths.contains(second),
            "batch import must preserve both paths");
    closePins();
}

#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
void clipboardFormulasPinAsImages(ScreenshotController& controller) {
    const auto samePixels = [](const QImage& first, const QImage& second) {
        if (first.isNull() || second.isNull() || first.size() != second.size())
            return false;
        // PNG decoding adds an explicit sRGB tag. Assert the pixel contents independently
        // of color metadata, as in the pinned-window repository's round-trip fixtures.
        const auto firstArgb = first.convertToFormat(QImage::Format_ARGB32);
        const auto secondArgb = second.convertToFormat(QImage::Format_ARGB32);
        const auto rowBytes = static_cast<std::size_t>(first.width()) * sizeof(QRgb);
        for (int row = 0; row < first.height(); ++row) {
            if (std::memcmp(firstArgb.constScanLine(row), secondArgb.constScanLine(row),
                            rowBytes) != 0)
                return false;
        }
        return true;
    };
    const snow_shot::storage::PinToScreenSettings settings;
    const auto previousAction = settings.duplicateContentAction();
    const auto restore =
        qScopeGuard([&] { static_cast<void>(settings.setDuplicateContentAction(previousAction)); });
    require(settings.setDuplicateContentAction(QStringLiteral("none")),
            "formula pin duplicate policy must be deterministic");
    auto* clipboard = QApplication::clipboard();
    struct BeforeFormulaCompletion final : QObject {
        ScreenshotController& controller;
        std::function<void()> action;
        bool fired = false;
        explicit BeforeFormulaCompletion(ScreenshotController& owner) : controller(owner) {}
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (watched == qApp && event->type() == QEvent::MetaCall && !fired &&
                ScreenshotControllerTestAccess::clipboardFormulaPending(controller)) {
                fired = true;
                action();
            }
            return false;
        }
    } observer(controller);
    observer.action = [&] {
        require(controller.blocksApplicationUpdate() && controller.blocksMemoryTrimming(),
                "pending formula rendering participates in application busy state");
        const auto generation = ScreenshotControllerTestAccess::clipboardPinGeneration(controller);
        controller.pinClipboardContentToScreen();
        require(ScreenshotControllerTestAccess::clipboardPinGeneration(controller) == generation,
                "a duplicate action must not cancel or replace the in-flight formula request");
    };
    qApp->installEventFilter(&observer);
    clipboard->setText(QStringLiteral("\\[\\frac{x^2}{\\sqrt{y}}\\]"));
    controller.pinClipboardContentToScreen();
    waitUntil([] { return visiblePins().size() == 1; },
              "clipboard formula must create an image pin");
    qApp->removeEventFilter(&observer);
    require(observer.fired, "duplicate pin action must be exercised during formula rendering");
    const auto record = visiblePins().first()->persistenceSnapshot();
    require(record.sourceKind == snow_shot::storage::PinnedWindowSourceKind::ImageData &&
                record.originalText.isEmpty() && record.originalHtml.isEmpty() &&
                record.image.pixelColor(0, 0) == QColor(Qt::white),
            "formula pins must persist as opaque images without a text source");
    QTemporaryDir directory;
    require(directory.isValid(), "formula image persistence needs isolated storage");
    {
        snow_shot::storage::PinnedWindowRepository repository(directory.path());
        require(repository.upsert(record).success && repository.flush().success,
                "formula image must save through the normal image repository");
    }
    {
        snow_shot::storage::PinnedWindowRepository repository(directory.path());
        const auto restored = repository.loadRecord(record.id);
        require(restored && restored->sourceKind == record.sourceKind &&
                    samePixels(restored->image, record.image),
                "formula image pixels must survive repository restart");
    }
    const auto exported = directory.filePath(QStringLiteral("formula.png"));
    require(record.image.save(exported, "PNG") && samePixels(QImage(exported), record.image),
            "formula images must export without losing their rendered pixels");
    closePins();

    clipboard->setText(QStringLiteral("$x") + QString(32000, QLatin1Char('\n')) +
                       QStringLiteral("$"));
    controller.pinClipboardContentToScreen();
    waitUntil([] { return visiblePins().size() == 1; },
              "formula pins must not depend on rendering an oversized text fallback");
    require(visiblePins().first()->persistenceSnapshot().sourceKind ==
                    snow_shot::storage::PinnedWindowSourceKind::ImageData &&
                visiblePins().first()->persistenceSnapshot().originalText.isEmpty(),
            "the controller must attempt a compact formula before laying out its source text");
    closePins();

    // Replace the clipboard while the old formula result is waiting on the GUI queue.
    observer.fired = false;
    observer.action = [&] {
        clipboard->setImage(fixture());
        controller.pinClipboardContentToScreen();
    };
    qApp->installEventFilter(&observer);
    clipboard->setText(QStringLiteral("$\\alpha+\\beta$"));
    controller.pinClipboardContentToScreen();
    waitUntil([] { return visiblePins().size() == 1; },
              "superseding clipboard image must be pinned");
    qApp->removeEventFilter(&observer);
    require(observer.fired && visiblePins().first()->persistenceSnapshot().image.convertToFormat(
                                  QImage::Format_RGBA8888) == fixture(),
            "a superseded formula must never publish over a newer clipboard request");
    closePins();

    auto* mime = new QMimeData;
    mime->setImageData(fixture());
    mime->setText(QStringLiteral("$x^2$"));
    clipboard->setMimeData(mime);
    controller.pinClipboardContentToScreen();
    waitUntil([] { return visiblePins().size() == 1; },
              "clipboard image must outrank formula text");
    require(visiblePins().first()->persistenceSnapshot().image.convertToFormat(
                QImage::Format_RGBA8888) == fixture(),
            "formula recognition must preserve inline image precedence");
    closePins();

    clipboard->setText(QStringLiteral("$\\snowUndefined$"));
    controller.pinClipboardContentToScreen();
    QPointer<ScreenshotPinnedWindow> fallback;
    waitUntil(
        [&] {
            for (auto* widget : QApplication::topLevelWidgets()) {
                if (auto* pin = qobject_cast<ScreenshotPinnedWindow*>(widget);
                    pin && pin->isVisible()) {
                    if (pin->persistenceSnapshot().originalText ==
                        QStringLiteral("$\\snowUndefined$")) {
                        fallback = pin;
                        return true;
                    }
                }
            }
            return false;
        },
        "unsupported LaTeX must fall back to the original text pin");
    require(fallback->persistenceSnapshot().sourceKind ==
                snow_shot::storage::PinnedWindowSourceKind::ClipboardText,
            "invalid formula source must preserve ordinary text persistence");
    fallback->close();
}
#endif

void imageToolsPreferInlineClipboardPixels() {
    const QImage image = fixture();
    QImage fileImage(image.size(), image.format());
    fileImage.fill(Qt::red);
    QTemporaryDir directory;
    require(directory.isValid(), "image tool clipboard fixture needs temporary storage");
    const QString path = directory.filePath(QStringLiteral("export.png"));
    require(fileImage.save(path, "PNG"), "image tool file fixture must be saved");
    auto payload = ScreenshotClipboardService::prepareImage(image);
    require(payload.isValid(), "image tool clipboard fixture must encode");
    auto* mime = new QMimeData;
    mime->setData(QStringLiteral("image/png"), payload.pngBytes());
    mime->setUrls({QUrl::fromLocalFile(path)});
    QApplication::clipboard()->setMimeData(mime);
    const auto samePixels = [&image](const QImage& actual) {
        return actual.convertToFormat(QImage::Format_ARGB32_Premultiplied) ==
               image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    };
    {
        snow_shot::presentation::ImageStitchingWindow imageStitching;
        imageStitching.present();
        imageStitching.paste();
        waitUntil(
            [&] {
                return !imageStitching.loading() && imageStitching.document()->items().size() == 1;
            },
            "collage must import the combined clipboard");
        require(samePixels(imageStitching.document()->items().constFirst().image),
                "collage must use inline pixels instead of the exported file");
        imageStitching.shutdown();
    }
    {
        snow_shot::presentation::ImageSplitWindowServices services;
        services.confirm = [](QWidget*, bool, auto complete) { complete(true); };
        snow_shot::presentation::ImageSplitWindow split(nullptr, services);
        split.presentImage(fileImage);
        waitUntil([&] { return !split.loading() && !split.document()->image().isNull(); },
                  "image splitting must load its initial fixture");
        split.paste();
        waitUntil([&] { return !split.loading(); },
                  "image splitting must finish its clipboard replacement");
        require(samePixels(split.document()->image()),
                "image splitting must use inline pixels instead of the exported file");
        split.shutdown();
    }
}

QByteArray editablePinRectangle(int x, int y, const QColor& color) {
    return QStringLiteral(
               R"({"version":1,"operations":[{"type":"rectangle","bounds":[%1,%2,18,14],"style":{"fill":[%3,%4,%5,255],"stroke":[0,0,0,0]}}]})")
        .arg(x)
        .arg(y)
        .arg(color.red())
        .arg(color.green())
        .arg(color.blue())
        .toUtf8();
}

void historicalScreenshotSupportsManualReselection() {
    using Access = ScreenshotControllerTestAccess;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    const auto originalPolicy = storage.captureHistoryPolicy();
    auto policy = originalPolicy;
    policy.mode = snow_shot::storage::CaptureHistoryMode::Full;
    require(storage.requestCaptureHistoryPolicyAsync(policy).get().success,
            "enable full history for manual reselection");
    const auto restorePolicy = qScopeGuard([&] {
        require(storage.requestCaptureHistoryPolicyAsync(originalPolicy).get().success,
                "restore the capture history policy");
    });

    QImage recorded(240, 180, QImage::Format_RGB32);
    recorded.fill(Qt::red);
    QImage live(recorded.size(), recorded.format());
    live.fill(Qt::blue);
    ScreenshotSelectionParams historicalSelection;
    historicalSelection.selection = QRect(40, 40, 120, 100);
    ScreenshotSelectionParams liveSelection;
    liveSelection.selection = QRect(20, 30, 90, 60);
    QString entryId;
    {
        ScreenshotController source;
        Access::prepareSelection(source, recorded, historicalSelection);
        require(
            source.mcpApplyAnnotations(editablePinRectangle(60, 60, Qt::green), nullptr, nullptr),
            "annotate the historical screenshot");
        auto& history = Access::history(source);
        auto entry = history.snapshotCurrent(true);
        require(entry.has_value(), "snapshot the annotated historical screenshot");
        entryId = entry->id;
        history.commit(std::move(*entry));
        history.drainPendingWrites();
    }

    enum class Outcome { Drag, Close, CloseRapidly, NavigateLive };
    for (const auto outcome :
         {Outcome::Drag, Outcome::Close, Outcome::CloseRapidly, Outcome::NavigateLive}) {
        ScreenshotController controller;
        Access::prepareSelection(controller, live, liveSelection);
        const QPointer<ScreenshotOverlayWindow> overlay(Access::presentSelection(controller));
        require(overlay && overlay->isVisible(), "present the live capture overlay");
        auto& intelligent = Access::intelligentSelection(controller);
        intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
        auto& history = Access::history(controller);
        require(history.navigateToRecord(entryId), "open the historical screenshot");
        waitUntil([&] { return !history.navigationInProgress(); }, "finish loading history");
        auto& selection = Access::selection(controller);
        auto& interaction = Access::interaction(controller);
        auto& runtime = Access::runtime(controller);
        auto* canvas = overlay->canvas();
        const auto annotations = runtime.serializeDocumentHistory();
        require(selection.pixelSelection() == historicalSelection.selection && runtime.canUndo(),
                "restore the historical selection and its annotation");

        const QPointF point(85, 80);
        sendMouse(*canvas, QEvent::MouseButtonPress, point, Qt::RightButton, Qt::RightButton);
        require(selection.hasPixelSelection(), "the first right press must await release");
        sendMouse(*canvas, QEvent::MouseButtonRelease, point, Qt::RightButton, Qt::NoButton);
        require(
            overlay->isVisible() && history.viewingHistoricalScreenshot() &&
                interaction.manualSelecting() && !selection.hasPixelSelection() &&
                !intelligent.smartSelectionEnabled() &&
                runtime.serializeDocumentHistory() == annotations,
            "the first right click must clear only the selection and enter manual history mode");

        if (outcome == Outcome::Drag) {
            sendMouse(*canvas, QEvent::MouseButtonPress, {60, 60}, Qt::LeftButton, Qt::LeftButton);
            sendMouse(*canvas, QEvent::MouseMove, {99, 89}, Qt::NoButton, Qt::LeftButton);
            sendMouse(*canvas, QEvent::MouseButtonRelease, {99, 89}, Qt::LeftButton, Qt::NoButton);
            const auto replacement = history.snapshotCurrent(false);
            require(overlay->isVisible() && interaction.movingSelection() &&
                        selection.pixelSelection() == QRect(60, 60, 40, 30) && replacement &&
                        replacement->displays.front().image.pixelColor(0, 0) == QColor(Qt::red) &&
                        runtime.serializeDocumentHistory() == annotations,
                    "dragging must confirm a new selection on the same annotated screenshot");
        } else if (outcome == Outcome::NavigateLive) {
            require(history.navigateNext(), "navigate forward from an empty historical selection");
            const auto restored = history.snapshotCurrent(false);
            require(!history.viewingHistoricalScreenshot() && interaction.movingSelection() &&
                        intelligent.smartSelectionMode() ==
                            snow_shot::SmartSelectionMode::WindowSubElement &&
                        selection.pixelSelection() == liveSelection.selection && restored &&
                        restored->displays.front().image.pixelColor(0, 0) == QColor(Qt::blue),
                    "forward navigation must restore the live screenshot and its selection state");
        } else {
            const auto press = outcome == Outcome::CloseRapidly ? QEvent::MouseButtonDblClick
                                                                : QEvent::MouseButtonPress;
            sendMouse(*canvas, press, point, Qt::RightButton, Qt::RightButton);
            require(overlay->isVisible(), "the second right press must await release");
            sendMouse(*canvas, QEvent::MouseButtonRelease, point, Qt::RightButton, Qt::NoButton);
            waitUntil([&] { return !overlay || !overlay->isVisible(); },
                      "the second right click must close the empty capture overlay");
            continue;
        }
        controller.mcpCancelCapture();
    }
}

QImage editablePinImage(ScreenshotPinnedWindow& pin) {
    QImage image;
    bool done = false;
    const auto artifact = pin.automationArtifact();
    require(artifact &&
                artifact->requestImage(&pin,
                                       [&](ScreenshotExportImageResult result) {
                                           require(result.succeeded(),
                                                   "editable pin composite export succeeds");
                                           image = std::move(result.image);
                                           done = true;
                                       }),
            "editable pin composite export starts");
    waitUntil([&] { return done; }, "editable pin composite export finishes");
    return image;
}

bool samePixels(const QImage& a, const QImage& b) {
    return a.convertToFormat(QImage::Format_ARGB32_Premultiplied) ==
           b.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

void earlyGlobalReleaseUsesCapturedPixelsBeforeShowing() {
    using Action = ScreenshotController::CaptureAction;
    using Access = ScreenshotControllerTestAccess;
    const auto shutter = enableExportShutterSound();
    QTemporaryDir output;
    const snow_shot::storage::ScreenshotSettings settings;
    require(output.isValid() && settings.setImageSaveDirectory(output.path()) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("fast-release")) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                settings.setHiDpiImageScaling(QStringLiteral("disabled")) &&
                settings.setExportTasks(snow_shot::storage::ExportTrigger::ScreenshotPin, {}) &&
                settings.setExportTasks(snow_shot::storage::ExportTrigger::ScreenshotSave, {}),
            "fast release tests need isolated lossless image output");
    struct OverlayShows final : QObject {
        int count = 0;
        bool eventFilter(QObject* object, QEvent* event) override {
            if (event->type() == QEvent::Show && qobject_cast<ScreenshotOverlayWindow*>(object))
                ++count;
            return false;
        }
    } shows;
    qApp->installEventFilter(&shows);
    for (auto action :
         {Action::Copy, Action::Pin, Action::QuickSave, Action::None, Action::StartVideo}) {
        int sounds = 0;
        ScreenshotController controller;
        Access::setShutterSoundPlayer(controller, [&] { ++sounds; });
        QImage image(48, 48, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::green);
        image.setPixelColor(3, 4, Qt::red);
        image.setPixelColor(20, 15, Qt::blue);
        image.setColorSpace(QColorSpace::SRgb);
        const QImage expected = image.copy(QRect(3, 4, 18, 12));
        Access::prepareSelection(controller, std::move(image), {});
        int sampled = 0;
        int finished = 0;
        QObject observer;
        QObject::connect(&controller, &ScreenshotController::globalMouseSampleRequested, &observer,
                         [&](quint64 id, bool includeTerminal) {
                             require(includeTerminal, "reveal must include the buffered release");
                             ++sampled;
                             controller.finishGlobalMouseCapture(id, {20, 15});
                             controller.updateGlobalMouseCapture(id, {44, 44});
                         });
        QObject::connect(&controller, &ScreenshotController::globalMouseCaptureEnded, &observer,
                         [&](quint64 id) {
                             require(id == 7 && Access::selection(controller).pixelSelection() ==
                                                    QRect(3, 4, 18, 12),
                                     "fast release must commit the exact native rectangle");
                             ++finished;
                         });
        Access::prepareGlobalMouseSelection(controller, action, 7, {3, 4});
        const bool exports =
            action == Action::Copy || action == Action::Pin || action == Action::QuickSave;
        require(sampled == 1 && finished == int(exports) &&
                    Access::interaction(controller).inactive() == exports,
                "direct exports must retire capture before reveal while interactive actions wait");
        require(sounds == int(exports), "a completed mouse gesture plays once per export");
        if (action == Action::Pin) {
            waitUntil([] { return visiblePins().size() == 1; },
                      "fast release must present the pin");
            require(samePixels(visiblePins().first()->persistenceSnapshot().image, expected),
                    "the pin must contain the exact released rectangle");
            closePins();
        } else if (action == Action::QuickSave) {
            const auto file = output.filePath(QStringLiteral("fast-release.png"));
            waitUntil([&] { return samePixels(QImage(file), expected); },
                      "quick save must write the released pixels");
        } else if (action == Action::Copy) {
            require(Access::exportActive(controller),
                    "copy must schedule publication while hidden");
        }
        require(shows.count == 0, "buffered input must be resolved before any overlay is shown");
    }
}

void globalDragAdoptsHeldKeypadShortcutOnFocus() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotShortcutSettings settings;
    const auto action = QStringLiteral("keep_selection_width_and_height_consistent");
    const auto previous = settings.shortcuts(action);
    const auto restore =
        qScopeGuard([&] { static_cast<void>(settings.setShortcuts(action, previous)); });
    require(settings.setShortcuts(action, {QStringLiteral("Num+8")}),
            "configure a keypad position for the selection aspect ratio");
    const auto keypad =
        snow_shot::shortcuts::resolveShortcut(QKeyCombination(Qt::KeypadModifier, Qt::Key_8));
    ScreenshotController controller;
    controller.setGlobalMouseDragKeys({{}, [keypad](auto key) { return key == keypad.key; }});
    QImage image(48, 48, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::green);
    Access::prepareSelection(controller, std::move(image), {});
    QObject::connect(&controller, &ScreenshotController::globalMouseSampleRequested,
                     [&](quint64 id, bool) { controller.updateGlobalMouseCapture(id, {20, 15}); });
    Access::prepareGlobalMouseSelection(controller, ScreenshotController::CaptureAction::None, 9,
                                        {3, 4});
    auto* overlay = Access::presentSelection(controller);
    overlay->activateWindow();
    overlay->canvas()->setFocus();
    QApplication::processEvents();
    require(overlay->canvas()->hasFocus(), "the external drag transfers focus to the canvas");
    PhysicalKeyEvent release(QEvent::KeyRelease, Qt::Key_Up, Qt::NoModifier);
    QApplication::sendEvent(overlay->canvas(), &release);
    controller.finishGlobalMouseCapture(9, {20, 15});
    require(Access::selection(controller).pixelSelection() == QRect(3, 4, 18, 18),
            "a held keypad 8 constrains the drag across focus handoff and an unrelated Up release");
}

void globalReleaseUsesModifiersPressedSinceTheLastMovement() {
    ScreenshotController controller;
    QImage image(48, 48, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::green);
    ScreenshotControllerTestAccess::prepareSelection(controller, std::move(image), {});
    QObject::connect(&controller, &ScreenshotController::globalMouseSampleRequested,
                     [&](quint64 id, bool) { controller.updateGlobalMouseCapture(id, {20, 15}); });
    ScreenshotControllerTestAccess::prepareGlobalMouseSelection(
        controller, ScreenshotController::CaptureAction::None, 9, {3, 4});
    require(ScreenshotControllerTestAccess::overlayInput(controller)
                .activateKeepSelectionAspectRatioShortcut(false),
            "the active global marquee must accept its aspect shortcut");
    controller.finishGlobalMouseCapture(9, {20, 15});
    require(ScreenshotControllerTestAccess::selection(controller).pixelSelection() ==
                QRect(3, 4, 18, 18),
            "releasing at the last sampled pixel must include a newly held aspect shortcut");
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
void copyOriginalLayoutBeforeOcrCompletes(bool deadlineDuringOcr, bool failTranslation = false) {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const auto previous = settings.configuration();
    const bool previousOverlay = settings.originalImageTranslationEnabled();
    const bool previousImageCopy = settings.copyTranslationResultsAsImage();
    const auto restore = qScopeGuard([&] {
        settings.setConfiguration(previous);
        settings.setOriginalImageTranslationEnabled(previousOverlay);
        settings.setCopyTranslationResultsAsImage(previousImageCopy);
    });
    require(settings.setOriginalImageTranslationEnabled(true) &&
                settings.setCopyTranslationResultsAsImage(true) &&
                settings.setConfiguration({QStringLiteral("en"), QStringLiteral("zh-Hans"),
                                           QStringLiteral("general"), QStringLiteral("original")}),
            "copy original-layout translations as images");
    translation_tests::Server server;
    SnowShotApiClient api(server.url());
    PendingRecognition recognition;
    ScreenshotController controller(nullptr, nullptr, &recognition, &api);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    QImage image(120, 80, QImage::Format_RGB32);
    image.fill(Qt::white);
    // A source stroke near the right edge of the OCR quad is outside the short translation.
    QPainter(&image).fillRect(QRect(40, 16, 3, 9), Qt::black);
    Access::prepareSelection(controller, std::move(image), params);
    Access::presentSelection(controller);
    auto& commands = Access::commands(controller);
    commands.setTextTranslationTool();
    require(recognition.complete && recognition.image.pixelColor(31, 10) == Qt::black,
            "OCR receives the original lettering");
    auto* session = controller.findChild<ScreenshotRecognitionSessionController*>();
    require(session, "the translation has an OCR session");
    commands.copySelectionToClipboard();
    require(Access::interaction(controller).inactive() &&
                recognition.rendering == ScreenshotOcrRendering::None,
            "Copy detaches before a live background can be rendered");
    controller.pinClipboardContentToScreen();
    using Type = adqt::widgets::AdMessage::Type;
    ScreenshotRecognitionCopyTestAccess::start(*session);
    const QStringList translating{QStringLiteral("Translating text")};
    if (deadlineDuringOcr) {
        ScreenshotRecognitionCopyTestAccess::expireDelay(*session);
        require(desktopMessages(Type::Loading) == translating,
                "name the requested translation during initial OCR");
    }
    recognition.completeText(params.selection, QStringLiteral("Source"));
    waitUntil([&] { return server.streams.size() == 1; }, "translate the detached OCR result");
    if (!deadlineDuringOcr)
        ScreenshotRecognitionCopyTestAccess::expireDelay(*session);
    require(desktopMessages(Type::Loading) == translating,
            "show one translation message during streaming regardless of when OCR finished");
    if (failTranslation) {
        server.fail(0);
        waitUntil([&] { return !controller.blocksMemoryTrimming(); },
                  "retire the failed translation");
        require(visiblePins().isEmpty(),
                "a failed translation must not pin the previous clipboard");
        adqt::widgets::AdMessageService::destroyAll();
        return;
    }
    server.delta(0, QStringLiteral("I"));
    server.finish(0);
    waitUntil([&] { return !controller.blocksMemoryTrimming(); }, "publish the translation image");
    require(desktopMessages(Type::Loading).isEmpty(), "translation completion dismisses Loading");
    const auto copied = readScreenshotClipboardOutput().image;
    require(copied.size() == params.selection.size() && copied.pixelColor(31, 10) == Qt::white,
            "original-layout copies remove the source lettering before painting the translation");
    waitUntil([] { return visiblePins().size() == 1; },
              "pin the image requested before OCR finished");
    require(samePixels(visiblePins().first()->persistenceSnapshot().image, copied),
            "manual translation pins match the copied translation");
    closePins();
}

void captureTranslationImageCopyDetaches(bool clipboardBusy = false) {
#ifdef Q_OS_MACOS
    // Give the UI and export worker the same installed font in the offscreen platform.
    const QFont previousFont = QApplication::font();
    const auto restoreFont = qScopeGuard([&] { QApplication::setFont(previousFont); });
    QApplication::setFont(QFont(QStringLiteral("Menlo"), 12));
#endif
    using Access = ScreenshotControllerTestAccess;
    const auto shutter = enableExportShutterSound();
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const bool previousCopyAsImage = settings.copyTranslationResultsAsImage();
    const snow_shot::storage::ScreenshotSettings captureSettings;
    const auto previousTasks = captureSettings.exportTasks(ExportTrigger::ScreenshotCopy);
    const auto restore = qScopeGuard([&] {
        settings.setCopyTranslationResultsAsImage(previousCopyAsImage);
        captureSettings.setExportTasks(ExportTrigger::ScreenshotCopy, previousTasks);
    });
    if (!clipboardBusy)
        require(captureSettings.setExportTasks(ExportTrigger::ScreenshotCopy, ExportTask::Pin),
                "pin the copied translation image");
    require(settings.setCopyTranslationResultsAsImage(true), "enable translation image copy");
    int sounds = 0;
    PendingRecognition recognition;
    ScreenshotController controller(nullptr, nullptr, &recognition);
    Access::setShutterSoundPlayer(controller, [&] { ++sounds; });
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    params.region = QRegion(QRect(10, 10, 20, 40)).united(QRect(50, 10, 20, 40));
    params.layoutCompaction = {true, 3};
    params.radius = 8;
    params.shadowWidth = 4;
    Access::prepareSelection(controller, fixture(), params);
    Access::presentSelection(controller);
    auto& commands = Access::commands(controller);
    commands.setOcrTool();
    auto* session = controller.findChild<ScreenshotRecognitionSessionController*>();
    require(session && session->active(), "activate the capture translation session");
    auto results = session->cachedRecognitionResults();
    auto source = std::make_shared<ScreenshotOcrPresentation>();
    source->selection = params.selection;
    // Leave the corner and gap samples outside the background filter's erase margin.
    source->lines.push_back(
        {QStringLiteral("Source"), 1.0,
         QPolygonF{QPointF(20, 18), QPointF(54, 18), QPointF(54, 34), QPointF(20, 34)}});
    source->prepareForRendering();
    results.text = ScreenshotOcrRecognitionResult{source};
    auto translated = std::make_shared<ScreenshotOcrPresentation>(*source);
    translated->lines[0].text = QStringLiteral("Translated");
    results.translatedText = std::move(translated);
    results.translatedTextComplete = true;
    session->seedRecognitionResults(std::move(results));
    require(session->activateCachedTextTranslation(), "show the translated overlay");
    const auto expected = translation_tests::prepareClipboardImage(*session);
    require(expected.size() == params.selection.size() &&
                expected.pixelColor(0, 0).alpha() == 127 &&
                expected.pixelColor(20, 15).alpha() == 255 &&
                expected.pixelColor(30, 35).alpha() == 127,
            "translation fills the text background and retains the source gap and corners");
    QImage sentinel(2, 2, QImage::Format_RGB32);
    sentinel.fill(Qt::red);
    require(ScreenshotClipboardService::publishImage(QApplication::clipboard(), sentinel),
            "seed distinct clipboard pixels before translation image copy");
    const auto previous = readScreenshotClipboardOutput();
#ifdef Q_OS_WIN
    if (clipboardBusy) {
        QSemaphore ready;
        QSemaphore release;
        bool locked = false;
        std::thread locker([&] {
            QDeadlineTimer deadline(2000);
            while (!(locked = OpenClipboard(nullptr) != FALSE) && !deadline.hasExpired())
                QThread::msleep(1);
            ready.release();
            release.acquire();
            if (locked)
                CloseClipboard();
        });
        const auto unlock = qScopeGuard([&] {
            release.release();
            locker.join();
        });
        ready.acquire();
        require(locked, "hold the native clipboard throughout the detached copy");
        int notifications = 0;
        QObject::connect(&controller, &ScreenshotController::exportTaskFailed, &controller,
                         [&] { ++notifications; });

        adqt::widgets::AdMessageService::destroyAll();
        commands.copySelectionToClipboard();
        require(!session->active() && controller.blocksMemoryTrimming(),
                "the detached translation image copy is pending");
        controller.pinClipboardContentToScreen();
        waitUntil([&] { return Access::exportActive(controller); },
                  "start translation image export");
        waitUntil([&] { return !Access::exportActive(controller); },
                  "retry exhaustion completes the detached translation image copy");
        require(notifications == 0 && visiblePins().isEmpty(),
                "clipboard retry exhaustion sends no system notification and creates no pin");
        using Type = adqt::widgets::AdMessage::Type;
        require(desktopMessages(Type::Error)
                        .contains(QStringLiteral("Failed to write to the clipboard")) &&
                    desktopMessages(Type::Success).isEmpty(),
                "a failed detached image write shows a desktop clipboard error");
        require(sounds == 1, "clipboard retries do not replay the shutter");
        return;
    }
#endif
    commands.copySelectionToClipboard();
    require(!session->active() && !visibleRecognitionWindow() &&
                readScreenshotClipboardOutput() == previous,
            "translation image copy closes capture before publishing the image");
    controller.pinClipboardContentToScreen();
    ScreenshotRecognitionCopyTestAccess::start(*session);
    ScreenshotRecognitionCopyTestAccess::expireDelay(*session);
    require(desktopMessages(adqt::widgets::AdMessage::Type::Loading).isEmpty(),
            "rendering an existing translation image stays quiet");
    waitUntil([&] { return sounds == 1; }, "a translated image export plays the shutter once");
    waitUntil([&] { return samePixels(readScreenshotClipboardOutput().image, expected); },
              "the prepared translation image survives capture teardown");
    waitUntil([] { return visiblePins().size() == 1; }, "pin the copied translation");
    const auto pin = visiblePins().first()->persistenceSnapshot();
    require(pin.initialWindowSize == expected.size() && pin.canvasSourceRect == params.selection &&
                samePixels(pin.image, expected),
            "translation follow-up pins use the native clipboard pixels and geometry");
    closePins();
}
#endif

void capturePinKeepsEditableAnnotations() {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    const snow_shot::storage::ScreenshotSettings settings;
    require(!settings.keepAnnotationsEditableAfterPinningToScreen(), "editable pins default off");
    require(snow_shot::storage::PinToScreenSettings().setExitAnnotationModeBeforeClosing(false),
            "close annotation fixtures directly");
    // One controller exercises fresh and reused pin shells across both setting values.
    ScreenshotController controller;
    for (int scenario = 0; scenario < 4; ++scenario) {
        const bool editable = scenario != 0;
        const bool redoOnly = scenario == 2;
        const bool compact = scenario == 3;
        const bool save = scenario == 1 || scenario == 4;
        const bool copy = scenario != 4;
        QTemporaryDir directory;
        require(directory.isValid() &&
                    settings.setKeepAnnotationsEditableAfterPinningToScreen(editable) &&
                    settings.setExportTasks(ExportTrigger::ScreenshotPin,
                                            ExportTasks{}
                                                .setFlag(ExportTask::CopyImage, copy)
                                                .setFlag(ExportTask::AutoSave, save)) &&
                    settings.setCopyImageFileToClipboard(save) &&
                    settings.setImageSaveDirectory(directory.path()) &&
                    settings.setExportTasks(ExportTrigger::ScreenshotCopy,
                                            save ? ExportTask::AutoSave : ExportTasks{}),
                "configure editable pin and associated outputs");
        // The offscreen Qt clipboard and native image publication are separate on Windows.
        // Seed the same boundary we read so an earlier pin cannot satisfy the wait.
        QImage sentinel(3, 2, QImage::Format_ARGB32);
        sentinel.fill(Qt::magenta);
        require(ScreenshotClipboardService::publishImage(QApplication::clipboard(), sentinel),
                "seed the editable pin clipboard");
        auto policy = storage.captureHistory().policy();
        policy.mode = redoOnly ? snow_shot::storage::CaptureHistoryMode::Disabled
                               : snow_shot::storage::CaptureHistoryMode::Full;
        require(storage.requestCaptureHistoryPolicy(policy),
                "configure screenshot history independently");
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 90, 55);
        selection.radius = compact ? 0 : 7;
        selection.shadowWidth = 4;
        if (compact) {
            selection.region =
                ScreenshotRegionGeometry(QRegion(10, 12, 30, 55) + QRect(70, 12, 30, 55));
            selection.layoutCompaction = {true, 2};
        }
        ScreenshotSelectionSettingsStore selectionSettings;
        selectionSettings.setLayoutCompaction(selection.layoutCompaction);
        const auto base = fixture();
        const auto styledBase = ScreenshotResultCompositor::compose(base.copy(selection.selection),
                                                                    selection.resultStyle());
        ScreenshotControllerTestAccess::prepareSelection(controller, base, selection);
        auto& source = ScreenshotControllerTestAccess::runtime(controller);
        require(source.clearDocumentPreservingViewports(),
                "each capture starts with a fresh canvas");
        require(
            !source.applyAnnotationTransaction(editablePinRectangle(20, 22, Qt::red)).isEmpty() &&
                !source.applyAnnotationTransaction(editablePinRectangle(75, 42, Qt::blue))
                     .isEmpty() &&
                source.undo() && (!redoOnly || source.undo()),
            "capture annotations have undo and redo history before pinning");
        const QByteArray expectedCheckpoint = source.documentCheckpoint();
        SnowCanvasRuntime expected;
        require(expected.restoreDocumentSession(source.serializeDocumentSession()),
                "snapshot the source history");
        const auto historyCount = storage.captureHistory().records().size();
        ScreenshotControllerTestAccess::commands(controller).pinSelectionToScreen();
        waitUntil(
            [&] {
                return visiblePins().size() == 1 &&
                       !ScreenshotControllerTestAccess::exportActive(controller) &&
                       !controller.blocksApplicationUpdate();
            },
            "editable pin and optional outputs finish");
        auto* pin = visiblePins().first();
        const auto state = pin->automationState();
        require(!state.value(QStringLiteral("editing")).toBool(),
                "editable pin keeps the normal initial mode");
        auto snapshot = pin->persistenceSnapshot();
        auto* canvas = pin->findChild<SnowCanvasWidget*>();
        require(canvas != nullptr, "pin owns an editable canvas");
        SnowCanvasRuntime imported;
        require(imported.restoreDocumentSession(snapshot.canvasSession),
                "pin session is restorable");
        const QImage composite = editablePinImage(*pin);
        if (save)
            waitUntil([&] { return !QDir(directory.path()).entryList(QDir::Files).isEmpty(); },
                      "pin automatic save finishes");
        if (copy) {
            waitUntil(
                [&] {
                    const auto image = readScreenshotClipboardOutput().image;
                    return !image.isNull() && image.size() != sentinel.size();
                },
                "pin clipboard task publishes");
            const auto [copied, copyFile] = readScreenshotClipboardOutput();
            require(samePixels(copied, composite), "copy after pin uses the annotated composite");
            require(!copyFile.isEmpty() == save, "copy after pin honors file copying");
        } else {
            require(samePixels(readScreenshotClipboardOutput().image, sentinel),
                    "automatic saving without copy leaves the clipboard unchanged");
        }
        require(selectionSettings.layoutCompaction() == selection.layoutCompaction,
                "editable pin leaves the stored layout compaction preference unchanged");
        require(QDir(directory.path()).entryList(QDir::Files).size() == (save ? 1 : 0),
                "overlapping pin and copy auto-save scenarios write once");
        if (save) {
            const auto files = QDir(directory.path()).entryList(QDir::Files);
            require(samePixels(QImage(QDir(directory.path()).filePath(files.first())), composite),
                    "automatic save includes transferred annotations");
        }
        if (!redoOnly) {
            waitUntil([&] { return storage.captureHistory().records().size() > historyCount; },
                      "pin history preview is published");
            const auto record = storage.captureHistory().records().first();
            const auto preview = storage.captureHistory().loadResultImage(record);
            require(preview && samePixels(*preview, composite),
                    "history preview includes annotations and retains the original layout");
            if (compact)
                require(
                    record.result && !record.result->layout.compaction.enabled &&
                        record.selection.layoutCompaction == selection.layoutCompaction,
                    "editable pin history stores its uncompressed layout and toolbar preference");
        }
        if (!editable) {
            require(!imported.hasDocumentContent() && !imported.canUndo() && !imported.canRedo() &&
                        samePixels(snapshot.image, composite),
                    "disabled pins still flatten annotations and start without inherited history");
            closePins();
            continue;
        }
        require(imported.documentCheckpoint() == expectedCheckpoint,
                "editable pin keeps the exact source document");
        require(imported.canUndo() == !redoOnly && imported.canRedo(),
                "editable pin keeps both history stacks");
        require(samePixels(snapshot.image, styledBase),
                "editable pin bakes selection effects into the background without annotations");
        require(snapshot.canvasSourceRect == QRectF(selection.selection).adjusted(-4, -4, 4, 4) &&
                    snapshot.contentCanvasRect == snapshot.canvasSourceRect &&
                    snapshot.surfaceCanvasRect == snapshot.canvasSourceRect,
                "editable pin uses the same styled surface coordinates as a flattened pin");
        require(composite.size() == QSize(98, 63),
                "editable pin keeps original dimensions and applies shadow once");
        require(canvas->redo() && expected.redo(),
                "transferred redo restores an undone annotation");
        require(imported.restoreDocumentSession(pin->persistenceSnapshot().canvasSession) &&
                    imported.documentCheckpoint() == expected.documentCheckpoint(),
                "redo reaches exactly the source document state");
        if (!redoOnly) {
            require(canvas->undo() && expected.undo() && canvas->undo() && expected.undo(),
                    "undo reaches through all inherited edits");
            require(imported.restoreDocumentSession(pin->persistenceSnapshot().canvasSession) &&
                        !imported.hasDocumentContent() && imported.canRedo(),
                    "undo removes inherited annotations from the visible base");
            const auto clean = editablePinImage(*pin);
            require(samePixels(clean, styledBase),
                    "undo leaves exactly the styled background without baked annotations");
            require(canvas->redo() && expected.redo(), "restore first annotation for editing");
        }
        // Hit testing and a style mutation prove this is a selectable canvas object.
        QString error;
        static_cast<void>(pin->automationEdit(
            QStringLiteral("tool"), {{QStringLiteral("tool"), QStringLiteral("select")}}, &error));
        require(error.isEmpty(), "activate selection on imported annotations");
        const QPointF point = canvas->canvasToViewTransform().map(QPointF(28, 29));
        for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent event(type, point, canvas->mapToGlobal(point.toPoint()), Qt::LeftButton,
                              type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                              Qt::NoModifier);
            QCoreApplication::sendEvent(canvas, &event);
        }
        require(canvas->canvasStyleToolbarState().selectedElementCount == 1 &&
                    canvas->setSelectedOpacity(0.5),
                "imported annotation is selectable and editable");
        require(canvas->undo() &&
                    imported.restoreDocumentSession(pin->persistenceSnapshot().canvasSession) &&
                    imported.documentCheckpoint() == expected.documentCheckpoint(),
                "new edits append to the inherited history and undo independently");
        // Store a state with both undo and redo; source pixels must remain clean on disk.
        snapshot = pin->persistenceSnapshot();
        const QString id = snapshot.id;
        pin->checkpointStorage();
        waitUntil([&] { return storage.pinnedWindows().pendingSummaries().isEmpty(); },
                  "editable pin source persistence completes");
        closePins();
        require(storage.pinnedWindows().flush().success, "editable pin state flush succeeds");
        const auto stored = storage.pinnedWindows().loadRecord(id);
        require(stored && samePixels(stored->image, styledBase) &&
                    imported.restoreDocumentSession(stored->canvasSession) && imported.canUndo() &&
                    imported.canRedo(),
                "persisted pin keeps clean pixels and complete undo/redo history");
        controller.showPinnedRecord(id);
        waitUntil([&] { return visiblePins().size() == 1; }, "editable pin restores from storage");
        pin = visiblePins().first();
        canvas = pin->findChild<SnowCanvasWidget*>();
        require(canvas && canvas->redo() && canvas->undo() && canvas->undo(),
                "restored pin supports new-edit redo and inherited annotation undo");
        require(imported.restoreDocumentSession(pin->persistenceSnapshot().canvasSession) &&
                    !imported.hasDocumentContent(),
                "restored undo removes the final inherited annotation");
        if (redoOnly)
            require(storage.captureHistory().records().size() == historyCount,
                    "editable pin transfer does not require screenshot history storage");
        closePins();
    }
    require(settings.setKeepAnnotationsEditableAfterPinningToScreen(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPin, {}) &&
                settings.setCopyImageFileToClipboard(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}),
            "reset editable pin test settings");
}

void capturePinCommitsPendingText() {
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setKeepAnnotationsEditableAfterPinningToScreen(true),
            "enable pending text transfer");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    auto policy = storage.captureHistory().policy();
    policy.mode = snow_shot::storage::CaptureHistoryMode::Disabled;
    require(storage.requestCaptureHistoryPolicy(policy),
            "disable screenshot history for pending text transfer");
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(0, 0, 120, 80);
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    auto* overlay = ScreenshotControllerTestAccess::presentSelection(controller);
    auto* canvas = overlay ? overlay->canvas() : nullptr;
    QString error;
    require(canvas && controller.mcpSetTool(QStringLiteral("text"), &error),
            "activate text on the screenshot canvas");
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    canvas->setInteractionEnabled(true);
    const QPointF point = canvas->canvasToViewTransform().map(QPointF(20, 20));
    for (const auto type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
        QMouseEvent event(type, point, canvas->mapToGlobal(point.toPoint()), Qt::LeftButton,
                          type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(canvas, &event);
    }
    QInputMethodEvent input;
    input.setCommitString(QStringLiteral("Pending annotation"));
    QCoreApplication::sendEvent(canvas, &input);
    require(canvas->hasActiveTextEditing(), "screenshot text is still an uncommitted draft");
    ScreenshotControllerTestAccess::commands(controller).pinSelectionToScreen();
    waitUntil(
        [&] {
            return visiblePins().size() == 1 &&
                   !ScreenshotControllerTestAccess::exportActive(controller);
        },
        "pending text pin finishes without screenshot history");
    auto* pin = visiblePins().first();
    SnowCanvasRuntime imported;
    require(imported.restoreDocumentSession(pin->persistenceSnapshot().canvasSession) &&
                imported.canUndo() &&
                imported.documentCheckpoint().contains("Pending annotation") && imported.undo() &&
                !imported.hasDocumentContent(),
            "pending text is committed once and remains undoable after pinning");
    closePins();
    require(settings.setKeepAnnotationsEditableAfterPinningToScreen(false),
            "reset pending text transfer setting");
}

void capturePinSamplesOnlyCroppedImage() {
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setKeepAnnotationsEditableAfterPinningToScreen(true) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPin, ExportTask::CopyImage),
            "enable sampling annotation transfer");
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    auto policy = storage.captureHistory().policy();
    policy.mode = snow_shot::storage::CaptureHistoryMode::Disabled;
    require(storage.requestCaptureHistoryPolicy(policy),
            "disable capture history to verify pin source ownership");
    const auto normalize = [](const QImage& value) {
        auto pixels = value.convertToFormat(QImage::Format_ARGB32);
        pixels.setColorSpace(QColorSpace::SRgb);
        pixels.setDevicePixelRatio(1);
        return pixels;
    };
    for (const bool magnifier : {false, true}) {
        ScreenshotController controller;
        QImage image(200, 140, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::blue);
        image.setColorSpace(QColorSpace::SRgb);
        {
            QPainter painter(&image);
            painter.fillRect(QRect(0, 0, 100, 140), Qt::green);
        }
        ScreenshotSelectionParams selection;
        selection.selection = QRect(100, 0, 100, 140);
        ScreenshotControllerTestAccess::prepareSelection(controller, image, selection);
        auto& runtime = ScreenshotControllerTestAccess::runtime(controller);
        SnowCanvasWidget editor(runtime);
        editor.resize(200, 140);
        editor.show();
        QCoreApplication::processEvents();
        require(editor.setViewportCamera(100, 70, 1) &&
                    editor.setCanvasTool(magnifier ? SnowCanvasTool::Magnifier
                                                   : SnowCanvasTool::RectangleFilter),
                "create a sampling annotation in the source canvas");
        const auto drag = [&](QPointF from, QPointF to) {
            for (const auto type :
                 {QEvent::MouseButtonPress, QEvent::MouseMove, QEvent::MouseButtonRelease}) {
                const auto point = type == QEvent::MouseButtonPress ? from : to;
                QMouseEvent event(type, point, editor.mapToGlobal(point.toPoint()),
                                  type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                                  type == QEvent::MouseButtonRelease ? Qt::NoButton
                                                                     : Qt::LeftButton,
                                  Qt::NoModifier);
                QCoreApplication::sendEvent(&editor, &event);
            }
        };
        if (magnifier) {
            drag({20, 50}, {40, 70});
            drag({30, 60}, {30, 60});
            drag({30, 104}, {160, 104});
        } else {
            SnowCanvasFilterStyle style;
            style.type = SnowCanvasFilterType::GaussianBlur;
            style.strength = 0.7;
            require(editor.setCanvasFilterStyle(style, SnowCanvasFilterStylePropertyType |
                                                           SnowCanvasFilterStylePropertyStrength),
                    "configure blur sampling");
            drag({90, 20}, {130, 100});
        }
        require(editor.resetEditingState() && runtime.canUndo(), "commit sampling annotation");
        const auto expected = runtime.renderToImage(selection.selection, selection.selection.size(),
                                                    {{image, QRectF(0, 0, 200, 140)}});
        require(!expected.isNull(), "source sampling export succeeds");
        if (magnifier)
            require(expected.pixelColor(60, 60) == QColor(Qt::green),
                    "magnifier samples pixels outside the crop");
        const auto cropped = image.copy(selection.selection);
        const auto expectedPin = runtime.renderToImage(
            selection.selection, selection.selection.size(), {{cropped, selection.selection}});
        require(!expectedPin.isNull(), "cropped sampling export succeeds");
        if (magnifier)
            require(normalize(expectedPin) != normalize(expected),
                    "magnifier sampling outside the crop loses access to the full capture");
        ScreenshotControllerTestAccess::commands(controller).pinSelectionToScreen();
        waitUntil(
            [&] {
                return visiblePins().size() == 1 &&
                       !ScreenshotControllerTestAccess::exportActive(controller) &&
                       !controller.blocksApplicationUpdate();
            },
            "sampling annotation pin finishes");
        auto* pin = visiblePins().first();
        waitUntil(
            [&] {
                return normalize(readScreenshotClipboardOutput().image) == normalize(expectedPin);
            },
            "automatic copying uses the pin's cropped sampling and transferred annotations");
        require(normalize(editablePinImage(*pin)) == normalize(expectedPin),
                "pinned filters and magnifiers sample only the cropped image");
        require(normalize(pin->persistenceSnapshot().image) == normalize(cropped),
                "pin retains only the clean cropped background");
        waitUntil([&] { return image.isDetached(); },
                  "pin releases the full capture after producing its cropped background");
        auto* canvas = pin->findChild<SnowCanvasWidget*>();
        require(canvas && canvas->undo() && canvas->redo() &&
                    normalize(editablePinImage(*pin)) == normalize(expectedPin),
                "sampling stays within the crop through undo and redo");
        const auto transform = [&](const QJsonObject& properties) {
            QString error;
            require(pin->automationUpdate(properties, &error) && error.isEmpty(),
                    "change sampling pin orientation");
        };
        const auto resetAndVerify = [&] {
            transform({{QStringLiteral("rotation"), QStringLiteral("reset")}});
            require(canvas->undo() && canvas->redo() &&
                        normalize(editablePinImage(*pin)) == normalize(expectedPin),
                    "reset and undo/redo continue to sample only the cropped background");
        };
        for (const auto& properties :
             {QJsonObject{{QStringLiteral("flip"), QStringLiteral("horizontal")}},
              QJsonObject{{QStringLiteral("flip"), QStringLiteral("vertical")}},
              QJsonObject{{QStringLiteral("rotation"), QStringLiteral("clockwise")}}}) {
            transform(properties);
            if (magnifier) {
                const auto center = pin->persistenceSnapshot().imageTransform.map(QPoint(60, 60));
                require(canvas->undo() && canvas->redo() &&
                            editablePinImage(*pin).pixelColor(center) == QColor(Qt::blue),
                        "transformed magnifiers sample the oriented background");
            }
            resetAndVerify();
        }
        for (int turn = 0; turn < 4; ++turn)
            transform({{QStringLiteral("rotation"), QStringLiteral("clockwise")}});
        require(pin->persistenceSnapshot().imageTransform.isIdentity() && canvas->undo() &&
                    canvas->redo() && normalize(editablePinImage(*pin)) == normalize(expectedPin),
                "a full rotation preserves crop-limited sampling");
        // Restore a transformed pin and check that reset still uses only the cropped image.
        transform({{QStringLiteral("flip"), QStringLiteral("horizontal")}});
        auto& repository = snow_shot::storage::ApplicationStorage::instance().pinnedWindows();
        const auto id = pin->persistenceSnapshot().id;
        pin->checkpointStorage();
        waitUntil([&] { return repository.pendingSummaries().isEmpty(); },
                  "cropped pin persistence completes");
        closePins();
        require(repository.flush().success, "cropped pin flushes to disk");
        const auto stored = repository.loadRecord(id);
        require(stored && !stored->imageTransform.isIdentity() &&
                    normalize(stored->image) == normalize(cropped),
                "transformed pins persist only their cropped background");
        controller.showPinnedRecord(id);
        waitUntil([&] { return visiblePins().size() == 1; }, "sampling pin restores from disk");
        pin = visiblePins().first();
        canvas = pin->findChild<SnowCanvasWidget*>();
        require(canvas && !pin->persistenceSnapshot().imageTransform.isIdentity(),
                "sampling pin restores its transformed orientation");
        resetAndVerify();
        closePins();
    }
    require(settings.setKeepAnnotationsEditableAfterPinningToScreen(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPin, {}),
            "reset sampling transfer settings");
}

ScreenshotPinnedSelectionRequest invalidEditablePinRequest() {
    ScreenshotPinnedSelectionRequest request;
    request.selection = QRect(0, 0, 120, 80);
    request.contentCanvasRect = request.surfaceCanvasRect = QRectF(request.selection);
    request.initialWindowSize = request.selection.size();
    request.geometry.nativeGeometry = QRect(40, 40, 120, 80);
    request.geometry.canvasSourceRect = request.contentCanvasRect;
    request.geometry.initialWindowSize = request.initialWindowSize;
    request.screen = QGuiApplication::primaryScreen();
    request.canvasSession = QByteArrayLiteral("invalid canvas session");
    return request;
}

void editablePinRejectsInvalidDocument() {
    ScreenshotSelectionExportUiServices services;
    auto request = invalidEditablePinRequest();
    auto artifact =
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImage(fixture()));
    int completions = 0;
    require(request.isPrepared() &&
                !services.presentPinnedArtifact(
                    request, artifact,
                    [&](bool ok, auto) {
                        require(!ok, "invalid canvas import must fail instead of flattening");
                        ++completions;
                    }),
            "invalid canvas import rejects pin presentation");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(completions == 1 && visiblePins().isEmpty() &&
                snow_shot::storage::ApplicationStorage::instance()
                    .pinnedWindows()
                    .pendingSummaries()
                    .isEmpty(),
            "failed editable handoff completes once and releases its persistence reservation");
    request.canvasSession = SnowCanvasRuntime().serializeDocumentSession();
    artifact =
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImage(fixture()));
    bool ready = false;
    require(services.presentPinnedArtifact(request, artifact,
                                           [&](bool ok, auto) {
                                               require(ok,
                                                       "valid pin succeeds after a failed import");
                                               ready = true;
                                           }),
            "reuse pin services after a rejected handoff");
    waitUntil([&] { return ready && visiblePins().size() == 1; },
              "valid pin after failed import finishes");
    closePins();
}

void capturePinCopiesOnlyWhenEnabled() {
    const snow_shot::storage::ScreenshotSettings settings;
    require(!settings.exportTasks(ExportTrigger::ScreenshotPin).testFlag(ExportTask::CopyImage),
            "copy after pinning defaults off");
    for (const bool enabled : {false, true}) {
        for (const bool copyFile : {false, true}) {
            QTemporaryDir directory;
            require(directory.isValid() &&
                        settings.setExportTasks(ExportTrigger::ScreenshotPin,
                                                enabled ? ExportTask::CopyImage : ExportTasks{}) &&
                        settings.setCopyImageFileToClipboard(copyFile) &&
                        settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}) &&
                        settings.setImageSaveDirectory(directory.path()),
                    "configure capture pin copy independently of automatic saving");
            QImage sentinel(3, 2, QImage::Format_ARGB32);
            sentinel.fill(Qt::magenta);
            sentinel.setColorSpace(QColorSpace::SRgb);
            require(ScreenshotClipboardService::publishImage(QApplication::clipboard(), sentinel),
                    "publish a sentinel through the production clipboard boundary");
            ScreenshotController controller;
            auto& history = snow_shot::storage::ApplicationStorage::instance().captureHistory();
            const qsizetype historyCount = history.records().size();
            const QImage image = fixture();
            ScreenshotSelectionParams selection;
            selection.selection = QRect(10, 12, 80, 50);
            selection.radius = 8;
            selection.shadowWidth = 4;
            ScreenshotControllerTestAccess::prepareSelection(controller, image, selection);
            ScreenshotControllerTestAccess::commands(controller).pinSelectionToScreen();
            waitUntil(
                [&] {
                    return visiblePins().size() == 1 &&
                           !ScreenshotControllerTestAccess::exportActive(controller);
                },
                "capture pin and optional copy must finish offscreen");
            const QImage pinned = visiblePins().constFirst()->persistenceSnapshot().image;
            require(!pinned.isNull(), "copy mode must preserve successful pinning");
            if (enabled)
                waitUntil(
                    [&] { return readScreenshotClipboardOutput().image.size() == pinned.size(); },
                    "post-pin clipboard write finishes");
            const auto [copied, copiedFile] = readScreenshotClipboardOutput();
            if (enabled) {
                require(!copied.isNull() &&
                            copied.convertToFormat(QImage::Format_ARGB32_Premultiplied) ==
                                pinned.convertToFormat(QImage::Format_ARGB32_Premultiplied),
                        "clipboard must match the pin including crop, rounded corners and shadow");
                require(!copiedFile.isEmpty() == copyFile,
                        "copy after pinning must honor image-file clipboard preferences");
                if (copyFile)
                    require(QFileInfo::exists(copiedFile),
                            "combined copy must retain its temporary file");
            } else {
                require(copied.convertToFormat(QImage::Format_ARGB32_Premultiplied) ==
                                sentinel.convertToFormat(QImage::Format_ARGB32_Premultiplied) &&
                            copiedFile.isEmpty(),
                        "disabled copy after pinning must leave the clipboard untouched");
            }
            require(QDir(directory.path()).entryList(QDir::Files).isEmpty(),
                    "clipboard-only pinning must not create an automatic save");
            waitUntil([&] { return history.records().size() == historyCount + 1; },
                      "pinning must create one history record regardless of optional copying");
            require(history.records().constFirst().source ==
                        snow_shot::storage::CaptureHistorySource::PinnedToScreen,
                    "the shared pin and copy export must retain the pin history source");
            closePins();
        }
    }
    // Both execution scenarios select the same output; they must create only one file.
    QTemporaryDir directory;
    require(directory.isValid() && settings.setCopyImageFileToClipboard(true) &&
                settings.setImageSaveDirectory(directory.path()) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPin,
                                        ExportTask::AutoSave | ExportTask::CopyImage) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, ExportTask::AutoSave),
            "configure overlapping pin and copy automatic saves");
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(0, 0, 120, 80);
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    ScreenshotControllerTestAccess::commands(controller).pinSelectionToScreen();
    waitUntil(
        [&] {
            return visiblePins().size() == 1 &&
                   !ScreenshotControllerTestAccess::exportActive(controller) &&
                   !controller.blocksApplicationUpdate();
        },
        "combined pin, clipboard and automatic save must finish");
    waitUntil(
        [&] {
            return !readScreenshotClipboardOutput().filePath.isEmpty() &&
                   QDir(directory.path()).entryList(QDir::Files).size() == 1;
        },
        "pin and copy must share one automatic save");
    closePins();
    const auto clipboardBeforeFailure = readScreenshotClipboardOutput();
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), {});
    ScreenshotControllerTestAccess::commands(controller).pinSelectionToScreen();
    waitUntil([&] { return !ScreenshotControllerTestAccess::exportActive(controller); },
              "a rejected pin must finish its export");
    require(visiblePins().isEmpty() && readScreenshotClipboardOutput() == clipboardBeforeFailure &&
                QDir(directory.path()).entryList(QDir::Files).size() == 1,
            "a rejected pin must not copy or save anything");
    require(settings.setExportTasks(ExportTrigger::ScreenshotPin, {}) &&
                settings.setCopyImageFileToClipboard(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}),
            "restore screenshot copy settings");
}

void historyPinAccountsForDecodeBeforeDelivery() {
    auto& history = snow_shot::storage::ApplicationStorage::instance().captureHistory();
    auto& coordinator = ScreenshotExportCoordinator::shared();
    qint64 previousWorkingBytes = 0;
    for (const QSize size : {QSize(24, 16), QSize(120, 80)}) {
        require(coordinator.pendingJobCount() == 0 && coordinator.activeWorkingBytes() == 0,
                "history admission starts without unrelated export work");
        QImage image(size, QImage::Format_RGBA8888);
        image.fill(QColor(23, 117, 209, 127));
        image.setColorSpace(QColorSpace::SRgb);
        snow_shot::storage::CaptureHistoryDraft draft;
        draft.contentKind = snow_shot::storage::CaptureHistoryContentKind::Image;
        draft.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        draft.createdUtc = QDateTime::currentDateTimeUtc();
        draft.canvasBounds = QRect(QPoint(), size);
        draft.selection.rectangle = draft.canvasBounds;
        draft.selection.shadowColor = Qt::black;
        draft.canvasHistory = QByteArrayLiteral("{}");
        draft.displays.append(
            {QStringLiteral("history-admission"), QStringLiteral("Display"), image});
        draft.resultImage = image;
        const auto published = history.publish(std::move(draft)).get();
        require(published.storage.success && published.record.result,
                "publish a real isolated history image for decode admission");
        ScreenshotController controller;
        controller.pinHistoryRecord(published.record.id);
        // Submission accounts for bytes immediately, and completion releases them only on
        // GUI delivery. No timing assumption about the worker is needed for this observation.
        const qint64 workingBytes = coordinator.activeWorkingBytes();
        require(workingBytes >= image.sizeInBytes() + published.record.result->encodedBytes &&
                    workingBytes > previousWorkingBytes,
                "history pin reserves encoded input, decoded pixels and size-dependent scratch");
        previousWorkingBytes = workingBytes;
        waitUntil(
            [&] {
                return visiblePins().size() == 1 && coordinator.pendingJobCount() == 0 &&
                       coordinator.activeWorkingBytes() == 0;
            },
            "history decode releases its working reservation after completing presentation");
        require(samePixels(visiblePins().first()->persistenceSnapshot().image, image),
                "accounted history decode preserves the requested image pixels");
        closePins();
    }
}

ScreenshotScrollingSnapshot scrollingSnapshot(
    QImage image,
    ScreenshotScrollingRecognitionMode mode = ScreenshotScrollingRecognitionMode::Vertical) {
    SnowStitchConfig config{};
    require(snow_stitch_config_default(&config) != 0, "initialize scrolling fixture config");
    const bool horizontal = mode == ScreenshotScrollingRecognitionMode::Horizontal;
    if (horizontal)
        config.axis = SNOW_STITCH_AXIS_HORIZONTAL;
    auto* session = snow_stitch_session_create(&config);
    require(session != nullptr, "create scrolling fixture session");
    auto* owner = new QImage(std::move(image));
    const QSize size = owner->size();
    SnowStitchFrameOutcome outcome{};
    require(snow_stitch_session_push_external_rgba_with_viewport(
                session, uint32_t(size.width()), uint32_t(size.height()), owner->constBits(),
                size_t(owner->sizeInBytes()),
                [](void* context) { delete static_cast<QImage*>(context); }, owner, &outcome,
                nullptr) != 0,
            "seed scrolling fixture pixels");
    auto* snapshot = snow_stitch_session_snapshot_axis(
        session, 0, uint32_t(horizontal ? size.width() : size.height()));
    snow_stitch_session_destroy(session);
    require(snapshot != nullptr, "create immutable scrolling fixture snapshot");
    return ScreenshotScrollingSnapshot::adoptNative(snapshot, size);
}

void failedRecognitionAfterScrollingRestoresMove() {
    using Access = ScreenshotControllerTestAccess;
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    Access::prepareSelection(controller, fixture(), params);
    Access::prepareScrollingSnapshot(controller, scrollingSnapshot(fixture()));
    auto& interaction = Access::interaction(controller);
    interaction.enterScrollingCapture();
    auto* toolbar = Access::toolbar(controller);
    toolbar->setScrollingScreenshotMode(true);
    // Force source composition to fail after the scrolling controller has stopped.
    Access::selection(controller).setSelectionRect(QRectF(200, 200, 60, 40));
    Access::commands(controller).setOcrTool();
    require(provider.requests == 0 && !visibleRecognitionWindow() &&
                interaction.mode() == ScreenshotCaptureMode::MovingSelection &&
                toolbar->palette()->activeTool() == ScreenshotToolPalette::Tool::Move,
            "failed recognition leaves scrolling capture in normal Move mode");
    QString error;
    require(controller.mcpSetSelection({{QStringLiteral("bounds"), QJsonArray{20, 20, 25, 20}}},
                                       &error),
            "selection changes are accepted after leaving scrolling capture");
}

ScreenshotOverlayWindow* prepareFailingScrollingExport(ScreenshotController& controller) {
    using Access = ScreenshotControllerTestAccess;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    Access::prepareSelection(controller, fixture(), selection, true);
    auto* overlay = Access::presentSelection(controller);
    Access::toolbar(controller)->setScrollingScreenshotMode(true);
    const auto snapshot = scrollingSnapshot(fixture());
    Access::prepareScrollingSnapshot(controller, snapshot);
    // Only the full snapshot is cached. A different trim reaches the real worker, which
    // has no stitch session in this fixture and asynchronously returns an empty snapshot.
    auto* capture = controller.findChild<ScreenshotScrollingCaptureController*>();
    require(overlay && capture && capture->setTrimRange(1, snapshot.pixelSize().height()),
            "prepare an exportable trim with no backing stitch session");
    return overlay;
}

void scrollingSnapshotFailuresDuringCapture() {
    using Access = ScreenshotControllerTestAccess;
    using Sink = ScreenshotToolbarCommandSink;
    using adqt::widgets::AdMessage;
    using adqt::widgets::AdMessageService;
    const snow_shot::storage::ScreenshotSettings settings;
    cloud_upload_tests::S3Server server;
    const auto profile = cloud_upload_tests::configuration(server.url());
    require(
        snow_shot::storage::CloudUploadConfigurationSettings().setSettings({{profile}, profile.id}),
        "configure scrolling upload");
    const QString error = QStringLiteral("The scrolling screenshot could not be prepared");
    enum class Destination { InApp, System, Cloud };
    for (const auto destination : {Destination::InApp, Destination::System, Destination::Cloud}) {
        QStringList errors;
        bool opened = false;
        ScreenshotController controller;
        const QPointer<ScreenshotOverlayWindow> overlay = prepareFailingScrollingExport(controller);
        Access::setManualSaveDialog(controller, [&](const QString&, QString*) {
            opened = true;
            return QString{};
        });
        auto* messages = AdMessageService::instance(overlay);
        require(messages, "the scrolling capture owns its error messages");
        QObject::connect(messages, &AdMessage::messageOpened, &controller, [&](auto* message) {
            if (message->type() == AdMessage::Type::Error)
                errors.append(message->content());
            require(message->type() != AdMessage::Type::Loading,
                    "an invalid snapshot must not start an upload");
        });
        auto& commands = Access::commands(controller);
        auto* palette = Access::toolbar(controller)->palette();
        auto* upload = palette->findChild<adqt::widgets::AdButton*>(
            QStringLiteral("screenshotCloudUploadButton"));
        require(settings.setSaveAsFileDialog(destination == Destination::System
                                                 ? QStringLiteral("system")
                                                 : QStringLiteral("snow_shot")) &&
                    upload,
                "prepare the save and upload actions");
        if (destination == Destination::Cloud) {
            require(commands.invoke(&Sink::uploadSelectionToCloud) && upload->busy(),
                    "cloud upload waits for the snapshot");
        } else {
            commands.saveSelectionToFile();
            if (destination == Destination::InApp)
                require(controller.property("saveDialogOpen").toBool() &&
                            Access::scrollingCapturePausedForExport(controller),
                        "in-app save pauses scrolling while acquiring the snapshot");
        }
        require(errors.isEmpty() && !opened, "the worker accepts the snapshot request");
        waitUntil([&] { return !errors.isEmpty() || opened; }, "report the snapshot failure");
        require(errors == QStringList{error} && !opened && server.count == 0,
                "report one preparation error before any save dialog or upload starts");
        require(!Access::exportActive(controller) && overlay && overlay->isVisible() &&
                    upload->isEnabled() && !upload->busy() &&
                    !controller.property("saveDialogOpen").toBool() &&
                    !controller.findChild<adqt::widgets::AdModal*>(
                        QStringLiteral("screenshotSaveAsFileModal")) &&
                    !Access::scrollingCapturePausedForExport(controller),
                "the scrolling capture is ready to retry");

        Access::prepareScrollingSnapshot(controller, scrollingSnapshot(fixture()));
        if (destination == Destination::System) {
            commands.saveSelectionToFile();
            waitUntil([&] { return opened; }, "a valid snapshot can be saved after the failure");
        } else {
            const bool cloud = destination == Destination::Cloud;
            require(commands.invoke(cloud ? &Sink::uploadSelectionToCloud
                                          : &Sink::saveSelectionToFile) &&
                        (cloud ? upload->busy() : Access::exportActive(controller)),
                    "the same action can start a new request");
            controller.mcpCancelCapture();
            QCoreApplication::processEvents();
            require(errors == QStringList{error} && !Access::exportActive(controller) &&
                        !controller.property("saveDialogOpen").toBool() && server.count == 0,
                    "cancellation retires the retry without reporting another error");
        }
    }
}

void rejectedQuickSavePreservesStack(const QString& directory) {
    using Access = ScreenshotControllerTestAccess;
    using Shortcut = snow_shot::presentation::GlobalShortcutAction;
    const auto quick = QStringLiteral("quick-save");
    const auto save = QStringLiteral("save-as-file");
    const snow_shot::storage::SilentExecutionSettings silent;
    const auto scenarios = silent.scenarios();
    const auto restore = qScopeGuard([&] { silent.setScenarios(scenarios); });
    require(snow_shot::storage::ScreenshotSettings().setImageSaveDirectory(directory),
            "configure a valid quick save directory");
    for (bool desktop : {false, true}) {
        adqt::widgets::AdMessageService::destroyAll();
        require(silent.setScenarios(desktop ? QStringList{QStringLiteral("global_shortcuts")}
                                            : QStringList{}),
                "select Quick Save feedback");
        bool delivered = false;
        ScreenshotController controller;
        prepareFailingScrollingExport(controller);
        auto* toolbar = Access::toolbar(controller);
        toolbar->setActionToolsLayout({{{quick, save}}, {}});
        toolbar->show();
        QCoreApplication::processEvents();
        auto* capture = controller.findChild<ScreenshotScrollingCaptureController*>();
        require(capture && capture->requestTrimmedSnapshot([&](auto) { delivered = true; }),
                "occupy the snapshot request slot");
        auto* group = actionStack(controller, quick);
        require(group->property("screenshotToolbarItemId") == save &&
                    toolbar->palette()->canActivateScreenshotShortcut(QStringLiteral("quick_save")),
                "Quick Save passes the toolbar checks while Save is displayed");
        require(controller.handleActiveScreenshotShortcut(Shortcut::ScreenshotQuickSave) &&
                    !Access::exportActive(controller) &&
                    !Access::interaction(controller).inactive() &&
                    group->property("screenshotToolbarItemId") == save,
                "a rejected Quick Save keeps Save selected with either feedback mode");
        waitUntil([&] { return delivered; }, "the original snapshot still completes");
    }
}

void rejectedScrollingSavePreservesPendingSnapshot() {
    using Access = ScreenshotControllerTestAccess;
    using adqt::widgets::AdMessage;
    require(
        snow_shot::storage::ScreenshotSettings().setSaveAsFileDialog(QStringLiteral("snow_shot")),
        "use the in-app save dialog");
    bool delivered = false;
    QStringList errors;
    ScreenshotController controller;
    auto* overlay = prepareFailingScrollingExport(controller);
    auto* messages = adqt::widgets::AdMessageService::instance(overlay);
    QObject::connect(messages, &AdMessage::messageOpened, &controller, [&](auto* message) {
        if (message->type() == AdMessage::Type::Error)
            errors.append(message->content());
    });
    auto* capture = controller.findChild<ScreenshotScrollingCaptureController*>();
    require(capture && capture->requestTrimmedSnapshot([&](auto) { delivered = true; }),
            "occupy the snapshot request slot");
    Access::commands(controller).saveSelectionToFile();
    require(!delivered && !Access::exportActive(controller) &&
                !controller.property("saveDialogOpen").toBool() &&
                !Access::scrollingCapturePausedForExport(controller) &&
                errors ==
                    QStringList{QStringLiteral("The scrolling screenshot could not be prepared")},
            "a rejected request immediately releases the save dialog and reports its failure");
    waitUntil([&] { return delivered; }, "the original snapshot request still completes");
    require(errors.size() == 1, "a rejected save reports its failure only once");
}

void scrollingSnapshotFailuresAfterCapture(const QString& directory) {
    using Access = ScreenshotControllerTestAccess;
    using Sink = ScreenshotToolbarCommandSink;
    using adqt::widgets::AdMessage;
    using adqt::widgets::AdMessageService;
    require(snow_shot::storage::ScreenshotSettings().setImageSaveDirectory(directory),
            "configure a valid quick save directory");
    const QString error = QStringLiteral("The scrolling screenshot could not be prepared");
    for (const auto action : {&Sink::quickSaveSelection, &Sink::copySelectionToClipboard,
                              &Sink::splitScrollingScreenshot}) {
        AdMessageService::destroyAll();
        ScreenshotController controller;
        prepareFailingScrollingExport(controller);
        QObject::connect(&controller, &ScreenshotController::imageSplittingRequested, &controller,
                         [](const auto&) { require(false, "never split an invalid snapshot"); });
        (Access::commands(controller).*action)();
        require(controller.captureAvailable() && Access::exportActive(controller),
                "the accepted snapshot request survives capture teardown");
        if (action == &Sink::copySelectionToClipboard)
            controller.pinClipboardContentToScreen();
        waitUntil([&] { return !Access::exportActive(controller); },
                  "a failed detached snapshot retires the export");
        require(desktopMessages(AdMessage::Type::Error) == QStringList{error} &&
                    desktopMessages(AdMessage::Type::Success).isEmpty() && visiblePins().isEmpty(),
                "after capture closes, report the snapshot failure once on the desktop");
    }
    AdMessageService::destroyAll();
    ScreenshotController controller;
    prepareFailingScrollingExport(controller);
    Access::commands(controller).copySelectionToClipboard();
    const auto newer = ScreenshotClipboardService::reservePublication();
    waitUntil([&] { return !Access::exportActive(controller); },
              "a superseded copy releases its pending export");
    require(ScreenshotClipboardService::publicationCurrent(newer) &&
                desktopMessages(AdMessage::Type::Error).isEmpty(),
            "a stale snapshot failure leaves the newer clipboard request alone");
}

void largeScrollingCaptureOnlyOffersSaveAsFile() {
    using Access = ScreenshotControllerTestAccess;
    using Mode = ScreenshotScrollingRecognitionMode;
    using adqt::widgets::AdButton;
    using adqt::widgets::AdModal;
    static_assert(!isScrollingScreenshotFileOnly(QSize(20480, 5)));
    static_assert(!isScrollingScreenshotFileOnly(QSize(7680, 8640)));
    static_assert(isScrollingScreenshotFileOnly(QSize(7680, 8641)));
    static_assert(isScrollingScreenshotFileOnly(QSize(1, 66'355'201)));
    static_assert(isScrollingScreenshotFileOnly(QSize(65536, 65536)));
    const snow_shot::storage::ScreenshotSettings settings;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    const auto previousPolicy = storage.captureHistoryPolicy();
    auto policy = previousPolicy;
    policy.mode = snow_shot::storage::CaptureHistoryMode::Full;
    const auto previousTasks = settings.exportTasks(ExportTrigger::ScreenshotSave);
    const auto previousDialog = settings.saveAsFileDialog();
    const auto previousFormat = settings.lastManualSaveFormat();
    const auto previousScale = settings.hiDpiImageScaling();
    const bool previousResult = settings.showSaveResult();
    const auto restore = qScopeGuard([&] {
        require(storage.requestCaptureHistoryPolicyAsync(previousPolicy).get().success,
                "restore the capture history policy");
        settings.setExportTasks(ExportTrigger::ScreenshotSave, previousTasks);
        settings.setSaveAsFileDialog(previousDialog);
        settings.setLastManualSaveFormat(previousFormat);
        settings.setHiDpiImageScaling(previousScale);
        settings.setShowSaveResult(previousResult);
    });
    require(storage.requestCaptureHistoryPolicyAsync(policy).get().success &&
                settings.setExportTasks(ExportTrigger::ScreenshotSave,
                                        ExportTask::CopyFile | ExportTask::Pin) &&
                settings.setSaveAsFileDialog(QStringLiteral("snow_shot")) &&
                settings.setHiDpiImageScaling(QStringLiteral("auto")) &&
                settings.setShowSaveResult(true),
            "configure scrolling export actions and history");
    QTemporaryDir output;
    require(output.isValid(), "large scrolling export needs an output directory");
    auto* clipboard = QApplication::clipboard();
    const QString sentinel = QStringLiteral("large scrolling clipboard sentinel");
    const auto historyRevision = storage.captureHistory().recordsSnapshot().revision;
    const auto pinCount = visiblePins().size();
    constexpr int crossExtent = 3840;
    constexpr int fileOnlyExtent = 8 * 2160 + 1;
    for (const Mode mode : {Mode::Vertical, Mode::Horizontal}) {
        const bool horizontal = mode == Mode::Horizontal;
        const QSize size =
            horizontal ? QSize(fileOnlyExtent, crossExtent) : QSize(crossExtent, fileOnlyExtent);
        const QString name =
            horizontal ? QStringLiteral("large-wide") : QStringLiteral("large-tall");
        require(settings.setLastManualSaveFormat(QStringLiteral("webp")),
                "use an incompatible remembered format");
        clipboard->setText(sentinel);
        ScreenshotController controller;
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 80, 50);
        Access::prepareSelection(controller, fixture(), selection, true);
        auto* toolbar = Access::toolbar(controller);
        toolbar->setScrollingScreenshotMode(true);
        auto* palette = toolbar->palette();
        QImage image(size, QImage::Format_RGBA8888);
        require(!image.isNull(), "allocate a scrolling image above the pixel limit");
        image.fill(Qt::red);
        image.setPixelColor(size.width() - 1, size.height() - 1, Qt::blue);
        Access::prepareScrollingSnapshot(controller, scrollingSnapshot(std::move(image), mode),
                                         mode);

        auto* split = palette->findChild<AdButton*>(
            QStringLiteral("screenshotScrollingImageSplittingButton"));
        auto* edit =
            palette->findChild<AdButton*>(QStringLiteral("screenshotScrollingImageEditingButton"));
        require(split && edit && !split->isEnabled() && !edit->isEnabled(),
                "both scrolling image tools must be disabled above the pixel limit");
        const auto requireFileOnly = [&] {
            require(!palette->canActivateScreenshotShortcut(QStringLiteral("copy_to_clipboard")) &&
                        !palette->canActivateScreenshotShortcut(QStringLiteral("pin_to_screen")) &&
                        !palette->canActivateScreenshotShortcut(QStringLiteral("image_editing")) &&
                        !palette->canActivateScreenshotShortcut(QStringLiteral("quick_save")) &&
                        palette->canActivateScreenshotShortcut(QStringLiteral("save_as_file")),
                    "only Save as file must be available on the scrolling toolbar");
        };
        requireFileOnly();
        auto& commands = Access::commands(controller);
        require(!commands.invoke(&ScreenshotToolbarCommandSink::copySelectionToClipboard) &&
                    !commands.invoke(&ScreenshotToolbarCommandSink::pinSelectionToScreen) &&
                    !commands.invoke(&ScreenshotToolbarCommandSink::openSelectionInImageEditor) &&
                    !commands.invoke(&ScreenshotToolbarCommandSink::quickSaveSelection),
                "capture command dispatch must enforce the same boundary");
        controller.mcpCopySelectionToClipboard();
        controller.mcpPinSelectionToScreen();
        require(!Access::exportActive(controller), "direct copy and pin must not start exports");

        const auto trim = [&](int start) {
            bool success = false;
            controller.mcpCommand(QStringLiteral("snow_shot_screenshot_scrolling"),
                                  {{QStringLiteral("action"), QStringLiteral("trim")},
                                   {QStringLiteral("start"), start},
                                   {QStringLiteral("end"), fileOnlyExtent}},
                                  [&](QJsonObject, QString error) { success = error.isEmpty(); });
            require(success, "set the trim boundary in native pixels");
        };
        trim(1);
        require(split->isEnabled() && edit->isEnabled() &&
                    palette->canActivateScreenshotShortcut(QStringLiteral("copy_to_clipboard")) &&
                    palette->canActivateScreenshotShortcut(QStringLiteral("pin_to_screen")),
                "trimming to the pixel limit must restore the scrolling export actions");
        trim(0);
        require(settings.setSaveAsFileDialog(QStringLiteral("system")) &&
                    settings.setLastManualSaveFormat(QStringLiteral("jpeg")),
                "select the system save dialog");
        const QString incompatible = output.filePath(name + QStringLiteral(".webp"));
        bool nativeDialogCalled = false;
        Access::setManualSaveDialog(controller, [&](const QString& initialPath, QString*) {
            nativeDialogCalled = true;
            require(QFileInfo(initialPath).suffix() == QStringLiteral("jpg"),
                    "the system dialog must keep the compatible remembered format");
            return incompatible;
        });
        require(commands.invoke(&ScreenshotToolbarCommandSink::saveSelectionToFile),
                "open the system save dialog for the same capture");
        waitUntil([&] { return nativeDialogCalled; }, "run the native save selection");
        require(!Access::exportActive(controller) && !QFileInfo::exists(incompatible) &&
                    settings.lastManualSaveFormat() == QStringLiteral("jpeg"),
                "the chosen suffix must be validated before saving or updating preferences");
        // A successful trim still requires the original capture to be attached.
        trim(0);
        require(settings.setSaveAsFileDialog(QStringLiteral("snow_shot")) &&
                    settings.setLastManualSaveFormat(QStringLiteral("webp")),
                "restore the Snow Shot save dialog");
        auto layout = snow_shot::storage::ScreenshotToolbarSettings().layout(
            snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools);
        const QString saveId = QStringLiteral("save-as-file");
        for (auto& position : layout.positions)
            position.removeAll(saveId);
        layout.hidden.append(saveId);
        palette->setActionToolsLayout(layout);
        requireFileOnly();
        auto* save = palette->findChild<AdButton*>(QStringLiteral("screenshotSaveAsFileButton"));
        require(save && !save->isHidden() && save->isEnabled(),
                "Save as file must be visible even with a custom toolbar that hides it");
        require(commands.invoke(&ScreenshotToolbarCommandSink::saveSelectionToFile),
                "large scrolling capture must open Save as file");
        AdModal* modal = nullptr;
        waitUntil(
            [&] {
                modal = controller.findChild<AdModal*>(QStringLiteral("screenshotSaveAsFileModal"));
                return modal && modal->acceptButton()->isEnabled();
            },
            "a compatible save format must be selectable after loading the scrolling result");
        auto* content = modal->contentWidget();
        require(content->findChild<adqt::widgets::AdSelect*>(QStringLiteral("saveFormatSelect"))
                        ->currentValue()
                        .toString() == QStringLiteral("png"),
                "a long screenshot must default to PNG when WebP cannot represent it");
        content->findChild<QLineEdit*>(QStringLiteral("saveDirectoryInput"))
            ->setText(output.path());
        content->findChild<QLineEdit*>(QStringLiteral("saveFilenameInput"))->setText(name);
        modal->acceptButton()->click();
        auto* footer = modal->footerWidget();
        auto* copyFile = footer->findChild<AdButton*>(QStringLiteral("saveCopyImageFileButton"));
        auto* copyPath = footer->findChild<AdButton*>(QStringLiteral("saveCopyImagePathButton"));
        auto* openFolder = footer->findChild<AdButton*>(QStringLiteral("saveOpenFolderButton"));
        require(copyFile && copyPath && openFolder, "the save footer must provide result actions");
        waitUntil([&] { return copyPath->isVisible() && copyPath->isEnabled(); },
                  "the file-only save result must show path actions");
        require(!copyFile->isEnabled() && openFolder->isEnabled(),
                "the save result must disallow image copying and allow opening the folder");
        modal->accept();
        waitUntil(
            [&] {
                return !Access::exportActive(controller) &&
                       ScreenshotExportCoordinator::shared().activeWorkingBytes() == 0;
            },
            "complete the scrolling file export");
        const QImage saved(output.filePath(name + QStringLiteral(".png")));
        require(saved.size() == size && saved.pixelColor(0, 0) == QColor(Qt::red) &&
                    saved.pixelColor(size.width() - 1, size.height() - 1) == QColor(Qt::blue),
                "Save as file must preserve the full scrolling dimensions and corner pixels");
        storage.captureHistory().drain();
        require(clipboard->text() == sentinel && visiblePins().size() == pinCount &&
                    storage.captureHistory().recordsSnapshot().revision == historyRevision,
                "saving a large scrolling result must skip clipboard, pin and history tasks");
    }
}

void historyRejectsOversizedResultBeforeEncoding() {
    using Access = ScreenshotControllerTestAccess;
    ScreenshotController controller;
    constexpr QSize size(3840, 17'000);
    static_assert(!isScrollingScreenshotFileOnly(size));
    std::atomic_int reads = 0;
    auto artifact = std::make_shared<ScreenshotExportArtifact>(
        ScreenshotExportSource::fromProducer({}, [&](std::function<bool()> cancelled) {
            ScreenshotImageRowSource rows;
            rows.size = size;
            rows.cancellationRequested = std::move(cancelled);
            rows.readRows = [&](int, int, qsizetype, uchar*, qsizetype) {
                ++reads;
                return false;
            };
            return rows;
        }));
    Access::publishSaveHistory(controller, artifact);
    bool ready = false;
    require(artifact->requestRowSource(&controller, [&](ScreenshotImageRowSource rows,
                                                        QString) { ready = rows.isValid(); }),
            "observe the row source used to preflight history");
    waitUntil([&] { return ready && ScreenshotExportCoordinator::shared().pendingJobCount() == 0; },
              "finish history size admission");
    require(reads.load() == 0,
            "history admission must reject the result before reading any pixels");
}

void screenshotShutterSoundTiming() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    for (const bool normalSelected : {false, true}) {
        for (const bool onExport : {false, true}) {
            QStringList targets{QStringLiteral("current_monitor"),
                                QStringLiteral("focused_window")};
            if (normalSelected)
                targets.append(QStringLiteral("normal_screenshot"));
            require(settings.setShutterSoundTargets(targets) &&
                        settings.setPlayShutterSoundOnExport(onExport),
                    "set both shutter sound preferences");
            int sounds = 0;
            ScreenshotController controller;
            Access::setShutterSoundPlayer(controller, [&] { ++sounds; });
            require(controller.captureForAction(ScreenshotController::CaptureAction::None),
                    "start a normal capture");
            require(sounds == int(normalSelected && !onExport),
                    "only the selected capture-start preference plays on capture");
            controller.mcpCancelCapture();

            sounds = 0;
            Access::prepareSelection(controller, fixture(), selection);
            Access::commands(controller).copySelectionToClipboard();
            require(sounds == int(normalSelected && onExport) && Access::exportActive(controller),
                    "only the selected export preference plays at the start of copying");
            waitUntil([&] { return !Access::exportActive(controller); },
                      "finish the clipboard copy");
            require(sounds == int(normalSelected && onExport),
                    "clipboard completion must not play the shutter sound");
        }
    }
}

void immediateScreenshotExportShutterSound(const QString& directory) {
    using Access = ScreenshotControllerTestAccess;
    using Sink = ScreenshotToolbarCommandSink;
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setImageSaveDirectory(directory) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("shutter")) &&
                settings.setImageFormat(QStringLiteral("png")),
            "set up isolated quick-save output");
    for (const bool scrolling : {false, true}) {
        for (const auto action : {&Sink::quickSaveSelection, &Sink::copySelectionToClipboard,
                                  &Sink::pinSelectionToScreen}) {
            int sounds = 0;
            ScreenshotController controller;
            Access::setShutterSoundPlayer(controller, [&] { ++sounds; });
            ScreenshotSelectionParams selection;
            selection.selection = QRect(10, 12, 80, 50);
            Access::prepareSelection(controller, fixture(), selection);
            if (action == &Sink::copySelectionToClipboard) {
                Access::presentSelection(controller);
                Access::confirmCaptureSelection(controller,
                                                ScreenshotController::CaptureAction::None);
            }
            if (scrolling)
                Access::prepareScrollingSnapshot(controller, scrollingSnapshot(fixture()));
            auto& commands = Access::commands(controller);
            const bool accepted =
                action == &Sink::copySelectionToClipboard
                    ? controller.handleActiveScreenshotShortcut(
                          snow_shot::presentation::GlobalShortcutAction::ScreenshotCopy)
                    : commands.invoke(action);
            require(accepted && sounds == 1 && Access::exportActive(controller),
                    "a confirmed screenshot export must play once before output completes");
            waitUntil([&] { return !Access::exportActive(controller); },
                      "finish screenshot export");
            require(sounds == 1, "finishing screenshot output must remain silent");
            closePins();
        }
    }
    int sounds = 0;
    ScreenshotController controller;
    Access::setShutterSoundPlayer(controller, [&] { ++sounds; });
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    Access::prepareSelection(controller, fixture(), selection);
    controller.mcpCopySelectionToClipboard();
    waitUntil([&] { return !Access::exportActive(controller); }, "finish automation copy");
    Access::prepareSelection(controller, fixture(), selection);
    controller.mcpPinSelectionToScreen();
    waitUntil([&] { return !Access::exportActive(controller); }, "finish automation pin");
    require(sounds == 0, "automation-only image exports must remain silent");
    closePins();

    using snow_shot::storage::ExportTask;
    using snow_shot::storage::ExportTrigger;
    const QString autoSaveName = QStringLiteral("shutter-follow-up");
    require(settings.setAutoSaveFilenameFormat(autoSaveName) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy,
                                        ExportTask::AutoSave | ExportTask::Pin),
            "enable automatic saving and pinning after screenshot copy");
    Access::prepareSelection(controller, fixture(), selection);
    Access::commands(controller).copySelectionToClipboard();
    require(sounds == 1, "the explicit copy plays as soon as it starts");
    waitUntil(
        [&] {
            return !Access::exportActive(controller) && visiblePins().size() == 1 &&
                   QFileInfo::exists(
                       QDir(directory).filePath(autoSaveName + QStringLiteral(".png")));
        },
        "both automatic follow-up tasks complete");
    require(sounds == 1, "automatic saving and pinning after copy remain silent");
    closePins();
    require(settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}),
            "clear the copy follow-up tasks");
}

void saveAsShutterSound(const QString& directory) {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setShowSaveResult(false) &&
                settings.setLastManualSaveFormat(QStringLiteral("png")),
            "use PNG and close the in-app dialog after a successful save");
    for (const bool scrolling : {false, true}) {
        const QString name = scrolling ? QStringLiteral("scrolling") : QStringLiteral("normal");
        const QDir output(directory);
        int sounds = 0;
        qint64 sizeAtSound = -1;
        QString destination;
        ScreenshotController controller;
        Access::setShutterSoundPlayer(controller, [&] {
            ++sounds;
            sizeAtSound = QFileInfo(destination).size();
        });
        const auto prepare = [&] {
            ScreenshotSelectionParams selection;
            selection.selection = QRect(10, 12, 80, 50);
            Access::prepareSelection(controller, fixture(), selection);
            Access::presentSelection(controller);
            if (scrolling)
                Access::prepareScrollingSnapshot(controller, scrollingSnapshot(fixture()));
        };
        auto& commands = Access::commands(controller);
        require(settings.setSaveAsFileDialog(QStringLiteral("system")), "select system Save");
        destination = output.filePath(name + QStringLiteral("-system.png"));
        prepare();
        for (const bool accept : {false, true}) {
            bool interacted = false;
            QTimer dialogTimer;
            QObject::connect(&dialogTimer, &QTimer::timeout, &controller, [&] {
                auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
                if (!dialog)
                    return;
                dialogTimer.stop();
                interacted = true;
                require(sounds == 0, "opening the system Save dialog is silent");
                if (accept) {
                    dialog->selectFile(destination);
                    QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
                } else {
                    dialog->reject();
                }
            });
            dialogTimer.start(5);
            commands.saveSelectionToFile();
            waitUntil([&] { return interacted && !controller.property("saveDialogOpen").toBool(); },
                      "close the system Save dialog");
            require(sounds == int(accept), "only confirming the system Save dialog plays");
        }
        require(sizeAtSound == 0, "system Save plays before writing its destination");
        waitUntil(
            [&] { return !Access::exportActive(controller) && QFileInfo::exists(destination); },
            "finish writing the system-dialog save");
        require(sounds == 1, "completing the system Save must remain silent");

        require(settings.setSaveAsFileDialog(QStringLiteral("snow_shot")), "select in-app Save");
        destination = output.filePath(name + QStringLiteral("-in-app.png"));
        QFile existing(destination);
        require(existing.open(QIODevice::WriteOnly) && existing.write("existing") == 8,
                "seed the in-app Save overwrite destination");
        existing.close();
        sounds = 0;
        prepare();
        const auto openSave = [&] {
            commands.saveSelectionToFile();
            adqt::widgets::AdModal* modal = nullptr;
            waitUntil(
                [&] {
                    modal = controller.findChild<adqt::widgets::AdModal*>(
                        QStringLiteral("screenshotSaveAsFileModal"));
                    return modal && modal->isOpen() && modal->acceptButton()->isEnabled();
                },
                "open the in-app Save dialog with a ready source");
            require(sounds == 0, "opening the in-app Save dialog is silent");
            return modal;
        };
        openSave()->reject();
        waitUntil([&] { return !Access::exportActive(controller); },
                  "cancel the in-app Save dialog");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        require(sounds == 0, "canceling the in-app Save dialog is silent");
        auto* modal = openSave();
        auto* content = modal->contentWidget();
        auto* filename = content->findChild<QLineEdit*>(QStringLiteral("saveFilenameInput"));
        auto* folder = content->findChild<QLineEdit*>(QStringLiteral("saveDirectoryInput"));
        require(filename && folder, "find the in-app Save destination fields");
        filename->setText(QFileInfo(destination).fileName());
        folder->setText(directory);
        for (const bool replace : {false, true}) {
            modal->acceptButton()->click();
            auto* overwrite =
                content->findChild<adqt::widgets::AdModal*>(QStringLiteral("saveOverwriteModal"));
            require(overwrite && overwrite->isOpen() && sounds == 0,
                    "opening overwrite confirmation is silent");
            if (replace)
                overwrite->acceptButton()->click();
            else
                overwrite->rejectButton()->click();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            require(sounds == int(replace), "only confirming the overwrite plays");
        }
        require(sizeAtSound == 8, "in-app Save plays before writing over the original file");
        waitUntil(
            [&] { return !Access::exportActive(controller) && !QImage(destination).isNull(); },
            "finish writing the in-app Save");
        require(sounds == 1, "completing in-app Save must remain silent");
    }
}

void screenshotImageEditingHandoffPreservesNewerCaptureActions() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto previousDialog = settings.saveAsFileDialog();
    const auto restore = qScopeGuard([&] { settings.setSaveAsFileDialog(previousDialog); });
    require(settings.setSaveAsFileDialog(QStringLiteral("snow_shot")),
            "configure the in-app screenshot save dialog");

    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    Access::prepareSelection(controller, fixture(), selection);
    QImage cursor(QSize(6, 6), QImage::Format_RGBA8888);
    cursor.fill(Qt::magenta);
    Access::setCursorPatch(controller, std::move(cursor), QPoint(40, 30));
    Access::presentSelection(controller);
    auto& commands = Access::commands(controller);

    std::function<void(bool)> loaded;
    controller.setImageEditingPresenter(
        [&](ScreenshotExportImageResult, std::function<void(bool)> completion) {
            loaded = std::move(completion);
            return true;
        });
    const auto invoke = [&] {
        return commands.invoke(&ScreenshotToolbarCommandSink::openSelectionInImageEditor);
    };
    const auto openSave = [&] {
        require(commands.invoke(&ScreenshotToolbarCommandSink::saveSelectionToFile),
                "start Save as file during the editor handoff");
        auto* modal = controller.findChild<adqt::widgets::AdModal*>(
            QStringLiteral("screenshotSaveAsFileModal"));
        require(modal && modal->isOpen(), "the screenshot save dialog is open");
        return modal;
    };
    const auto requireSuppressed = [&] {
        waitUntil([&] { return loaded || !Access::imageEditingHandoffPending(controller); },
                  "the editor handoff reaches its presentation decision");
        require(!loaded && !Access::interaction(controller).inactive() &&
                    Access::selection(controller).pixelSelection() == selection.selection,
                "an outdated raster must leave the original capture active");
    };

    require(invoke(), "start rendering before opening Save as file");
    auto* save = openSave();
    requireSuppressed();
    require(save->isOpen(), "an editor request leaves the save dialog open");
    save->reject();
    waitUntil([&] { return !Access::exportActive(controller); }, "retire the canceled save");

    require(invoke(), "retry until the editor is loading");
    waitUntil([&] { return bool(loaded); }, "capture reaches the editor");
    save = openSave();
    std::exchange(loaded, {})(true);
    require(save->isOpen() && !Access::interaction(controller).inactive() &&
                !Access::imageEditingHandoffPending(controller),
            "editor completion keeps the capture and its open save dialog");
    save->reject();
    waitUntil([&] { return !Access::exportActive(controller); }, "retire the second save");

    require(commands.setScreenshotCursorVisible(false) && invoke() &&
                commands.setScreenshotCursorVisible(true),
            "toggle the cursor after freezing the editor raster");
    requireSuppressed();
    require(commands.screenshotCursorVisible(), "the updated cursor visibility is preserved");

    require(invoke(), "retry with the visible cursor");
    waitUntil([&] { return bool(loaded); }, "capture with the cursor reaches the editor");
    require(commands.setScreenshotCursorVisible(false), "hide the cursor during editor load");
    std::exchange(loaded, {})(true);
    require(!Access::interaction(controller).inactive() && !commands.screenshotCursorVisible() &&
                !Access::exportActive(controller),
            "editor completion preserves the newer cursor state and retires the request");
}

void openWithOutlivesItsSource() {
    using Result = snow_shot::platform::OpenWithResult;
    for (const auto outcome : {Result::Accepted, Result::Dismissed, Result::Failed}) {
        auto receiver = std::make_unique<QObject>();
        auto artifact = std::make_shared<ScreenshotExportArtifact>(
            ScreenshotExportSource::fromImage(fixture()));
        const std::weak_ptr<ScreenshotExportArtifact> lifetime = artifact;
        QString path;
        QPromise<Result> chooser;
        chooser.start();
        ScreenshotOpenWith request([&](const QString& file) {
            path = file;
            return chooser.future();
        });
        bool notified = false;
        require(request.start(receiver.get(), std::move(artifact),
                              [&](ScreenshotOpenWith::Result) { notified = true; }),
                "start a detached native chooser");
        waitUntil([&] { return !path.isEmpty() && lifetime.expired(); },
                  "the chooser must release the export artifact before a decision");
        receiver.reset();
        require(!QImage(path).isNull(), "the chooser leases its PNG after receiver destruction");
        chooser.addResult(outcome);
        chooser.finish();
        require(!notified && QFileInfo::exists(path) == (outcome == Result::Accepted),
                "only a late acceptance retains the PNG and no result needs a live receiver");
    }
}

void screenshotOpenInAnotherApp() {
    using Access = ScreenshotControllerTestAccess;
    using Result = snow_shot::platform::OpenWithResult;
    using namespace snow_shot::storage;
    auto& storage = ApplicationStorage::instance();
    auto policy = storage.captureHistoryPolicy();
    const ScreenshotSettings settings;
    require(ScreenshotShortcutSettings().setShortcuts(QStringLiteral("open_in_another_app"),
                                                      {QStringLiteral("F9")}) &&
                settings.setHiDpiImageScaling(QStringLiteral("200")) &&
                settings.setImageFormat(QStringLiteral("jpeg")) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("Capture-{SCREEN}")) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, ExportTask::Pin),
            "configure Open in another app, a different file format and a Copy follow-up");
    const QString clipboard = QStringLiteral("preserve the clipboard");
    QApplication::clipboard()->setText(clipboard);
    QStringList files;
    struct Scenario {
        CaptureHistoryMode mode;
        bool scrolling;
        Result outcome;
    };
    constexpr Scenario scenarios[] = {
        {CaptureHistoryMode::Full, false, Result::Accepted},
        {CaptureHistoryMode::ResultsOnly, false, Result::Accepted},
        {CaptureHistoryMode::ResultsOnly, false, Result::Dismissed},
        {CaptureHistoryMode::Disabled, true, Result::Accepted},
        {CaptureHistoryMode::Full, false, Result::Failed},
    };
    for (const auto& [mode, scrolling, outcome] : scenarios) {
        policy.mode = mode;
        require(storage.requestCaptureHistoryPolicyAsync(policy).get().success, "set history mode");
        const auto historyCount = storage.captureHistory().records().size();
        ScreenshotController controller;
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 80, 50);
        selection.radius = 6;
        Access::prepareSelection(controller, fixture(), selection);
        QPointer<ScreenshotOverlayWindow> overlay;
        if (scrolling) {
            Access::prepareScrollingSnapshot(controller, scrollingSnapshot(fixture()));
        } else {
            overlay = Access::presentSelection(controller);
            require(overlay, "show the annotated capture");
            Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
            require(!Access::runtime(controller)
                         .applyAnnotationTransaction(editablePinRectangle(25, 24, Qt::red))
                         .isEmpty(),
                    "annotate the selected region");
        }
        int launches = 0;
        QPromise<Result> chooser;
        chooser.start();
        controller.setOpenWithLauncher([&](const QString& path) {
            require(Access::interaction(controller).inactive() &&
                        QFileInfo(path).fileName() == QStringLiteral("Capture-Display-1.png") &&
                        !files.contains(path),
                    "each PNG retains its source display after capture teardown");
            files.append(path);
            ++launches;
            return chooser.future();
        });
        if (mode == CaptureHistoryMode::ResultsOnly) {
            for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
                PhysicalKeyEvent event(type, Qt::Key_F9, Qt::NoModifier);
                if (overlay)
                    QApplication::sendEvent(overlay, &event);
            }
        } else {
            require(Access::commands(controller)
                        .invoke(&ScreenshotToolbarCommandSink::openSelectionInAnotherApp),
                    "invoke Open in another app from the toolbar");
        }
        require(Access::interaction(controller).inactive() && launches == 0,
                "Open in another app ends capture before the export worker returns");
        if (scrolling)
            require(settings.setAutoSaveFilenameFormat(QStringLiteral("Changed")),
                    "change the filename format while the scrolling snapshot is pending");
        waitUntil(
            [&] {
                return launches == 1 && controller.captureAvailable() &&
                       ScreenshotExportCoordinator::shared().pendingJobCount() == 0;
            },
            "deliver the temporary file and release the capture and export workers");
        if (scrolling)
            require(settings.setAutoSaveFilenameFormat(QStringLiteral("Capture-{SCREEN}")),
                    "restore the filename format for the next capture");
        require(!Access::exportActive(controller) && Access::openWithPending(controller) &&
                    storage.captureHistory().records().size() == historyCount,
                "the chooser waits independently of export work and history publication");
        require(controller.blocksApplicationUpdate() && controller.blocksApplicationUpdate(false) &&
                    controller.blocksMemoryTrimming() && controller.blocksMemoryTrimming(false),
                "a pending chooser blocks relocation and updates through the final recheck");
        const QImage png(files.last());
        require(launches == 1 &&
                    (scrolling ? png.size() == QSize(60, 40)
                               : png.size() == QSize(40, 25) &&
                                     png.pixelColor(11, 9) == QColor(Qt::red) &&
                                     png.pixelColor(0, 0).alpha() < png.pixelColor(2, 12).alpha()),
                "chooser receives the scaled image with the selection style and annotations");
        require(QApplication::clipboard()->text() == clipboard && visiblePins().isEmpty(),
                "opening externally leaves the clipboard and Copy follow-ups alone");
        if (outcome == Result::Accepted && mode != CaptureHistoryMode::Disabled) {
            QImage edited = png;
            edited.fill(Qt::green);
            require(edited.save(files.last()), "the receiving app can edit the exported image");
        }
        chooser.addResult(outcome);
        chooser.finish();
        waitUntil([&] { return !Access::openWithPending(controller); },
                  "retire the chooser after the native result");
        require(!controller.blocksApplicationUpdate() && !controller.blocksMemoryTrimming(),
                "each chooser outcome releases the relocation and update blockers");
        require(QFileInfo::exists(files.last()) == (outcome == Result::Accepted),
                "only an accepted request retains the file");
        if (mode == CaptureHistoryMode::Disabled || outcome != Result::Accepted) {
            storage.captureHistory().drain();
            require(storage.captureHistory().records().size() == historyCount,
                    "disabled history and rejected launches create no entry");
        } else {
            waitUntil([&] { return storage.captureHistory().records().size() == historyCount + 1; },
                      "an accepted launch records the capture");
            const auto record = storage.captureHistory().records().first();
            const auto image = storage.captureHistory().loadResultImage(record);
            require(record.source == CaptureHistorySource::OpenedInAnotherApp &&
                        (record.contentKind == CaptureHistoryContentKind::ResultOnly) ==
                            (mode == CaptureHistoryMode::ResultsOnly) &&
                        image && samePixels(*image, png),
                    "history keeps the matching source, retention mode and rendered image");
        }
    }
    require(!QImage(files.first()).isNull(),
            "the receiving app can read the PNG after capture teardown");
}

void screenshotImageEditingHandoff() {
    using Access = ScreenshotControllerTestAccess;
    using namespace snow_shot::presentation;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    auto policy = storage.captureHistoryPolicy();
    policy.mode = snow_shot::storage::CaptureHistoryMode::Full;
    require(
        storage.requestCaptureHistoryPolicyAsync(policy).get().success &&
            snow_shot::storage::ScreenshotSettings().setHiDpiImageScaling(QStringLiteral("200")) &&
            snow_shot::storage::ScreenshotShortcutSettings().setShortcuts(
                QStringLiteral("image_editing"), {QStringLiteral("F9")}),
        "configure screenshot Image editing, 200% display scaling and full history");
    const auto historyCount = storage.captureHistory().records().size();
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    selection.radius = 6;
    Access::prepareSelection(controller, fixture(), selection);
    auto* overlay = Access::presentSelection(controller);
    Access::confirmCaptureSelection(controller, ScreenshotController::CaptureAction::None);
    auto& runtime = Access::runtime(controller);
    require(
        overlay &&
            !runtime.applyAnnotationTransaction(editablePinRectangle(25, 24, Qt::red)).isEmpty(),
        "prepare an annotated selection");
    const auto checkpoint = runtime.documentCheckpoint();
    const auto originalSelection = Access::selection(controller).pixelSelection();

    std::function<void(bool)> loaded;
    QImage firstExport;
    int presentations = 0;
    std::optional<ScreenshotClipboardAppearance> frame;
    const auto deferLoad = [&](ScreenshotExportImageResult result,
                               std::function<void(bool)> completion) {
        firstExport = std::move(result.image);
        frame = std::move(result.appearance);
        loaded = std::move(completion);
        ++presentations;
        return true;
    };
    controller.setImageEditingPresenter(deferLoad);
    const auto invoke = [&] {
        return Access::commands(controller)
            .invoke(&ScreenshotToolbarCommandSink::openSelectionInImageEditor);
    };
    require(invoke() && !invoke(), "only one Image editing handoff can wait on a capture");
    waitUntil([&] { return bool(loaded); }, "render the capture before opening the editor");
    require(firstExport.size() == QSize(40, 25) && frame &&
                frame->rasterSize == firstExport.size() && frame->borderAppearance &&
                frame->borderAppearance->sourceSize == QSize(80, 50) &&
                frame->borderAppearance->cornerRadius == 6 &&
                firstExport.pixelColor(11, 9) == QColor(Qt::red) &&
                firstExport.pixelColor(0, 0).alpha() < firstExport.pixelColor(2, 12).alpha() &&
                !controller.captureAvailable(),
            "the editor receives the scaled selection, styling and flattened annotations");
    std::exchange(loaded, {})(false);
    require(!Access::exportActive(controller) && !controller.captureAvailable() &&
                Access::selection(controller).pixelSelection() == originalSelection &&
                runtime.documentCheckpoint() == checkpoint &&
                storage.captureHistory().records().size() == historyCount,
            "editor load failure keeps the capture available for retry");

    require(invoke(), "retry editor handoff after failure");
    waitUntil([&] { return bool(loaded); }, "retry renders the same selection");
    const QRect nextSelection(12, 14, 78, 48);
    Access::selection(controller).setSelectionRect(nextSelection);
    std::exchange(loaded, {})(true);
    require(!Access::exportActive(controller) && !controller.captureAvailable() &&
                Access::selection(controller).pixelSelection() == nextSelection &&
                storage.captureHistory().records().size() == historyCount,
            "a stale editor completion leaves the newer selection active");
    Access::selection(controller).setSelectionRect(originalSelection);

    ImageEditingWindowCoordinator editors({});
    const auto presentDocument = [&](ScreenshotExportImageResult result,
                                     std::function<void(bool)> completion) {
        return editors.presentDocument(completeImageEditingComposite({}, std::move(result)),
                                       std::move(completion));
    };
    controller.setImageEditingPresenter(presentDocument);
    for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
        PhysicalKeyEvent event(type, Qt::Key_F9, Qt::NoModifier);
        QApplication::sendEvent(overlay, &event);
    }
    waitUntil([&] { return controller.captureAvailable() && editors.windows().size() == 1; },
              "the assigned Screenshot shortcut loads the editor and ends the capture");
    auto* editor = editors.windows().constFirst().data();
    require(editor && editor->modal()->isOpen() &&
                samePixels(editor->document()->image(), firstExport) &&
                !editor->document()->runtime().hasDocumentContent() && presentations == 2,
            "a successful handoff loads the flattened raster in a new editor");
    waitUntil([&] { return storage.captureHistory().records().size() == historyCount + 1; },
              "publish one history entry for the successful handoff");
    const auto record = storage.captureHistory().records().constFirst();
    const auto result = storage.captureHistory().loadResultImage(record);
    require(record.source == snow_shot::storage::CaptureHistorySource::OpenedInImageEditing &&
                result && samePixels(*result, editor->document()->image()),
            "the history entry keeps the same raster and identifies Image editing as its source");

    policy.mode = snow_shot::storage::CaptureHistoryMode::Disabled;
    require(storage.requestCaptureHistoryPolicyAsync(policy).get().success,
            "apply disabled retention before exporting a scrolling image");
    const auto retainedRecords = storage.captureHistory().records().size();
    Access::prepareSelection(controller, fixture(), selection);
    Access::prepareScrollingSnapshot(controller, scrollingSnapshot(fixture()));
    controller.setImageEditingPresenter(deferLoad);
    require(invoke(), "start an editor handoff from a scrolling capture");
    waitUntil([&] { return bool(loaded); }, "the scrolling raster is ready for the editor");
    require(!frame || !frame->borderAppearance, "scrolling does not inherit the selection outline");
    require(Access::scrollingCapturePausedForExport(controller),
            "scrolling stays paused past snapshot acquisition until editor completion");
    bool trimChanged = false;
    controller.mcpCommand(QStringLiteral("snow_shot_screenshot_scrolling"),
                          {{QStringLiteral("action"), QStringLiteral("trim")},
                           {QStringLiteral("start"), 1},
                           {QStringLiteral("end"), 79}},
                          [&](QJsonObject, QString error) { trimChanged = error.isEmpty(); });
    require(trimChanged, "scrolling trim can change while the editor loads");
    std::exchange(loaded, {})(true);
    require(!controller.captureAvailable() && !Access::exportActive(controller) &&
                !Access::scrollingCapturePausedForExport(controller),
            "a stale completion preserves the adjusted scrolling capture and releases the pause");
    Access::prepareScrollingSnapshot(controller, scrollingSnapshot(fixture()));
    const auto revision = Access::selection(controller).changeRevision();
    require(invoke(), "start a handoff before moving the viewport");
    waitUntil([&] { return bool(loaded); }, "the next scrolling raster reaches the editor");
    bool moved = false;
    controller.mcpCommand(QStringLiteral("snow_shot_screenshot_scrolling"),
                          {{QStringLiteral("action"), QStringLiteral("move")},
                           {QStringLiteral("offset"), QJsonArray{0, 8}}},
                          [&](QJsonObject, QString error) { moved = error.isEmpty(); });
    std::exchange(loaded, {})(true);
    require(moved && Access::selection(controller).changeRevision() == revision &&
                !controller.captureAvailable() && !Access::exportActive(controller) &&
                !Access::scrollingCapturePausedForExport(controller),
            "a moved viewport invalidates a pending handoff independently of editor revisions");
    require(invoke() && Access::scrollingCapturePausedForExport(controller),
            "pause scrolling while another snapshot is pending");
    controller.mcpCancelCapture();
    require(controller.captureAvailable() && !Access::scrollingCapturePausedForExport(controller),
            "cancelling capture releases the pause and retires the handoff");
    Access::prepareSelection(controller, fixture(), selection);
    Access::prepareScrollingSnapshot(controller, scrollingSnapshot(fixture()));
    controller.setImageEditingPresenter(presentDocument);
    require(invoke(), "open the scrolling screenshot in Image editing");
    waitUntil([&] { return controller.captureAvailable() && editors.windows().size() == 2; },
              "scrolling handoff loads and ends the capture");
    require(editors.windows().constLast()->document()->image().size() == QSize(60, 40) &&
                storage.captureHistory().records().size() == retainedRecords,
            "scrolling handoff uses the scaled snapshot and respects disabled retention");
    editors.shutdown();
}

void scrollingMcpExportCompletesWhenMaterializationIsRejected() {
    auto& coordinator = ScreenshotExportCoordinator::shared();
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    const auto snapshot = scrollingSnapshot(fixture());
    ScreenshotControllerTestAccess::prepareScrollingSnapshot(controller, snapshot);
    const auto rejected = controller.mcpExportArtifact(1.0);
    require(rejected && rejected->isValid(), "create an accepted scrolling MCP source");
    require(coordinator.pendingJobCount() == 0, "scrolling admission starts without export work");

    QObject receiver;
    const auto gate = std::make_shared<QSemaphore>();
    std::vector<ScreenshotExportJobHandle> blockers;
    const auto unblock = qScopeGuard([&] { gate->release(int(blockers.size())); });
    // Keep both active workers and every pending slot occupied. None can retire before
    // release, so rejection is independent of worker speed and owner-thread timer ordering.
    for (int index = 0; index < 16; ++index) {
        auto blocker = coordinator.submit(
            &receiver, ScreenshotExportCoordinator::Priority::Foreground,
            [gate](const auto&) {
                gate->acquire();
                return ScreenshotExportTaskResult{};
            },
            [](auto) {});
        require(blocker.isValid(), "fill the bounded export coordinator");
        blockers.push_back(std::move(blocker));
    }
    require(!coordinator
                 .submit(
                     &receiver, ScreenshotExportCoordinator::Priority::Foreground,
                     [](const auto&) { return ScreenshotExportTaskResult{}; }, [](auto) {})
                 .isValid(),
            "the scrolling materialization will encounter a full coordinator");

    int completions = 0;
    require(rejected->requestImage(&receiver,
                                   [&](ScreenshotExportImageResult result) {
                                       require(
                                           !result.succeeded() && result.image.isNull(),
                                           "rejected scrolling materialization reports failure");
                                       ++completions;
                                   }),
            "scrolling snapshot acquisition accepts the artifact request");
    waitUntil([&] { return completions == 1; },
              "queue rejection must terminalize the accepted scrolling MCP loader");
    QCoreApplication::processEvents();
    require(completions == 1 && coordinator.pendingJobCount() == int(blockers.size()),
            "rejection completes once without adding work or waiting for unrelated exports");

    int editorRequests = 0;
    controller.setImageEditingPresenter(
        [&](ScreenshotExportImageResult, std::function<void(bool)>) {
            ++editorRequests;
            return false;
        });
    require(ScreenshotControllerTestAccess::commands(controller)
                .invoke(&ScreenshotToolbarCommandSink::openSelectionInImageEditor),
            "the scrolling handoff can start before materialization is rejected");
    waitUntil([&] { return !ScreenshotControllerTestAccess::exportActive(controller); },
              "rejected scrolling handoff clears the pending request");
    require(editorRequests == 0 && !controller.captureAvailable() &&
                !ScreenshotControllerTestAccess::scrollingCapturePausedForExport(controller) &&
                ScreenshotControllerTestAccess::selection(controller).pixelSelection() ==
                    selection.selection,
            "a render failure retains the capture so it can be exported again");

    gate->release(int(blockers.size()));
    waitUntil([&] { return coordinator.pendingJobCount() == 0; },
              "release every saturated export slot");
    const auto retry = controller.mcpExportArtifact(1.0);
    bool recovered = false;
    require(retry && retry->requestImage(&receiver,
                                         [&](ScreenshotExportImageResult result) {
                                             require(result.succeeded() &&
                                                         samePixels(result.image, fixture()),
                                                     "a later scrolling export keeps its pixels");
                                             recovered = true;
                                         }),
            "accept a new scrolling export after capacity returns");
    waitUntil([&] { return recovered; }, "scrolling capture remains usable after queue rejection");
}

void scrollingMcpExportCompletesWhenSnapshotIsCancelled() {
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    ScreenshotControllerTestAccess::prepareScrollingSnapshot(controller,
                                                             scrollingSnapshot(fixture()));
    const auto artifact = controller.mcpExportArtifact(1.0);
    QObject receiver;
    int completions = 0;
    require(artifact &&
                artifact->requestImage(&receiver,
                                       [&](ScreenshotExportImageResult result) {
                                           require(!result.succeeded(),
                                                   "cancelled snapshot fails its live export");
                                           ++completions;
                                       }),
            "accept the scrolling snapshot before capture cancellation");
    require(completions == 0,
            "cached scrolling snapshot completion is queued before capture cancellation");
    controller.mcpCancelCapture();
    waitUntil([&] { return completions == 1; },
              "snapshot cancellation terminalizes the live artifact without an MCP timeout");
    QCoreApplication::processEvents();
    require(completions == 1 && !artifact->isCancelled() &&
                !controller.mcpState()
                     .value(QStringLiteral("scrolling"))
                     .toObject()
                     .value(QStringLiteral("active"))
                     .toBool(),
            "late cached snapshot cannot revive cancelled acquisition or finish it twice");
}

void scrollingMcpSavesLargeSnapshotsFromRows() {
    using namespace snow_shot::app::mcp;
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    constexpr QSize size(3840, 8 * 2160 + 1);
    static_assert(isScrollingScreenshotFileOnly(size));
    QImage image(size, QImage::Format_RGBA8888);
    require(!image.isNull(), "allocate the large scrolling MCP fixture");
    image.fill(Qt::red);
    ScreenshotControllerTestAccess::prepareScrollingSnapshot(controller,
                                                             scrollingSnapshot(std::move(image)));
    bool started = false;
    std::shared_ptr<ScreenshotExportArtifact> artifact;
    ScreenshotMcpSession::Ports ports;
    ports.state = [&] {
        return started ? controller.mcpState()
                       : QJsonObject{{QStringLiteral("capture_phase"), QStringLiteral("idle")}};
    };
    ports.begin = [&](const QJsonObject&, QString*) {
        started = true;
        return true;
    };
    ports.cancel = [] {};
    ports.artifact = [&](qreal scale) {
        artifact = controller.mcpExportArtifact(scale);
        return artifact;
    };
    ScreenshotMcpSession session(std::move(ports));
    quint64 sequence = 0;
    const auto call = [&](const QString& method, QJsonObject params = {}) {
        const auto state = session.state();
        ScreenshotMcpRequest request;
        request.connectionId = 1;
        request.requestId = request.idempotencyKey = QString::number(++sequence);
        request.sessionId = state.value(QStringLiteral("session_id")).toString();
        request.expectedRevision =
            static_cast<quint64>(state.value(QStringLiteral("revision")).toInteger());
        request.method = method;
        request.params = std::move(params);
        std::optional<ScreenshotMcpResponse> response;
        session.request(request, [&](auto value) { response = std::move(value); });
        if (method == QStringLiteral("snow_shot_screenshot_begin") && !response)
            session.capturePresented();
        waitUntil([&] { return response.has_value(); }, "finish the scrolling MCP request");
        return *response;
    };
    require(call(QStringLiteral("snow_shot_screenshot_begin")).ok, "start the MCP session");
    const auto rendered = call(QStringLiteral("snow_shot_screenshot_render"));
    require(!rendered.ok && rendered.errorCode == QStringLiteral("output_failed") && artifact,
            "MCP render rejects a file-only scrolling image");

    QTemporaryDir output(QDir(QDir::tempPath()).canonicalPath() +
                         QStringLiteral("/mcp-scrolling-XXXXXX"));
    require(output.isValid(), "create a scrolling MCP save directory");
    const QString path = output.filePath(QStringLiteral("scrolling.png"));
    const auto saved = call(QStringLiteral("snow_shot_screenshot_save"),
                            {{QStringLiteral("path"), path},
                             {QStringLiteral("compression_level"), QStringLiteral("low")}});
    require(saved.ok && saved.result.value(QStringLiteral("width")).toInt() == size.width() &&
                saved.result.value(QStringLiteral("height")).toInt() == size.height() &&
                QImageReader(path).size() == size,
            "MCP save writes the complete scrolling PNG after render is rejected");

    std::optional<ScreenshotImageRowSource> rows;
    require(artifact->requestRowSource(&session, [&](ScreenshotImageRowSource source,
                                                     QString) { rows = std::move(source); }),
            "inspect the MCP save source");
    waitUntil([&] { return rows.has_value(); }, "receive the same source used for MCP save");
    require(rows->isValid() && rows->size == size && rows->backingImage.isNull(),
            "a full-size MCP save must reuse snapshot rows without a backing image");
}

snow_shot::storage::PinnedWindowRecord
pinScrollingArtifact(ScreenshotController& controller,
                     const std::shared_ptr<ScreenshotExportArtifact>& artifact) {
    std::optional<bool> pinned;
    require(artifact && controller.mcpPinArtifact(artifact, [&](bool ok) { pinned = ok; }),
            "MCP pin accepts the scrolling artifact");
    waitUntil([&] { return pinned.has_value(); }, "MCP scrolling pin completes");
    require(*pinned && visiblePins().size() == 1, "MCP scrolling pin presents one window");
    const auto record = visiblePins().first()->persistenceSnapshot();
    closePins();
    return record;
}

void scrollingMcpPinsTheStitchedImage() {
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    selection.region = QRegion(QRect(10, 12, 25, 50)).united(QRect(65, 12, 25, 50));
    selection.layoutCompaction = {true, 2};
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    const auto image = fixture();
    ScreenshotControllerTestAccess::prepareScrollingSnapshot(controller, scrollingSnapshot(image));
    const auto record = pinScrollingArtifact(controller, controller.mcpExportArtifact(1.0));
    require(samePixels(record.image, image),
            "MCP pin keeps the complete stitched image without the editor mask or compaction");
}

void scrollingMcpPinKeepsSnapshotGeometry() {
    using Access = ScreenshotControllerTestAccess;
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    const auto image = fixture();
    Access::prepareSelection(controller, image, selection, true);
    Access::prepareScrollingSnapshot(controller, scrollingSnapshot(image));
    const auto artifact = controller.mcpExportArtifact(0.5);
    std::optional<ScreenshotExportImageResult> output;
    require(artifact && artifact->requestImage(&controller,
                                               [&](auto result) { output = std::move(result); }),
            "request a scaled scrolling image before pinning");
    waitUntil([&] { return output.has_value(); }, "materialize the scrolling snapshot");
    require(output->succeeded() && output->image.size() == image.size() * 0.5,
            "the artifact contains the scaled snapshot");

    // The session encodes the image asynchronously before publishing the pin.
    const auto deferred = controller.mcpExportArtifact(1.0);
    bool trimmed = false;
    controller.mcpCommand(QStringLiteral("snow_shot_screenshot_scrolling"),
                          {{QStringLiteral("action"), QStringLiteral("trim")},
                           {QStringLiteral("start"), 0},
                           {QStringLiteral("end"), 40}},
                          [&](QJsonObject, QString error) { trimmed = error.isEmpty(); });
    require(trimmed, "change the live trim after snapshot acquisition");
    const auto record = pinScrollingArtifact(controller, artifact);
    require(record.initialWindowSize == image.size() && samePixels(record.image, output->image),
            "pin geometry uses the original unscaled snapshot despite a later trim");

    std::optional<bool> loaded;
    require(deferred && deferred->requestImage(&controller,
                                               [&](auto result) { loaded = result.succeeded(); }),
            "request the artifact that had not acquired its rows before trimming");
    waitUntil([&] { return loaded.has_value(); }, "finish the deferred scrolling request");
    require(!*loaded && !Access::scrollingCapturePausedForExport(controller),
            "a stale request cannot pair new rows with the original pin geometry");

    Access::commands(controller).setMoveTool();
    const auto derived =
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromArtifact(artifact));
    const auto afterStop = pinScrollingArtifact(controller, derived);
    require(afterStop.initialWindowSize == image.size() &&
                samePixels(afterStop.image, output->image),
            "a derived snapshot keeps its placement after returning to the editor");
}

void scrollingMcpPinFallsBackWhenViewportCenterIsBetweenDisplays() {
    using Access = ScreenshotControllerTestAccess;
    ScreenshotController controller;
    const auto image = fixture();
    Access::prepareSelection(controller, image, {}, true);
    CapturedDisplayModel second;
    second.stableId = QStringLiteral("offset-display");
    second.logicalRect = QRect(QPoint(image.width(), 60), image.size());
    second.physicalRect = second.logicalRect;
    second.image = image;
    second.logicalToPhysicalScale = 1.0;
    second.geometryResolved = true;
    second.active = true;
    Access::addDisplay(controller, std::move(second));
    // The left edge is on the first display and the center is above the second.
    Access::selection(controller).setSelectionRect(QRect(image.width() - 20, 10, 80, 40));
    Access::prepareScrollingSnapshot(controller, scrollingSnapshot(image));
    const auto record = pinScrollingArtifact(controller, controller.mcpExportArtifact(1.0));
    require(record.initialWindowSize == image.size() && samePixels(record.image, image),
            "a viewport centered in a display gap can still pin on its overlapping display");
}

void scrollingMcpPreservesExplicitOutputScale() {
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    const auto input = fixture();
    ScreenshotControllerTestAccess::prepareScrollingSnapshot(controller, scrollingSnapshot(input));
    for (const qreal scale : {0.5, 1.5}) {
        const auto artifact = controller.mcpExportArtifact(scale);
        const auto expected = input.size() * scale;
        std::optional<ScreenshotImageRowSource> rows;
        std::optional<ScreenshotExportImageResult> image;
        require(artifact &&
                    artifact->requestRowSource(&controller,
                                               [&](ScreenshotImageRowSource source, QString) {
                                                   rows = std::move(source);
                                               }) &&
                    artifact->requestImage(&controller,
                                           [&](auto result) { image = std::move(result); }),
                "request scaled rows and image from the same MCP artifact");
        waitUntil([&] { return rows && image; }, "complete the scaled MCP requests");
        require(rows->isValid() && rows->size == expected && image->succeeded() &&
                    image->image.size() == expected,
                "MCP output honors explicit downscaling and upscaling");
    }
}

void scrollingImageToolsShareHiDpiOutput() {
    using Access = ScreenshotControllerTestAccess;
    using Mode = ScreenshotScrollingRecognitionMode;
    using namespace snow_shot::presentation;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto previousScale = settings.hiDpiImageScaling();
    const auto restoreScale = qScopeGuard([&] { settings.setHiDpiImageScaling(previousScale); });
    const auto check = [&](Mode mode, const QString& scaling, QSize expectedSize) {
        require(settings.setHiDpiImageScaling(scaling), "configure scrolling image export scale");
        ScreenshotController controller;
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 80, 50);
        Access::prepareSelection(controller, fixture(), selection, true);
        Access::setDisplayScale(controller, 2.0);
        auto* toolbar = Access::toolbar(controller);
        toolbar->setScrollingScreenshotMode(true);
        const auto snapshot = scrollingSnapshot(fixture().copy(0, 0, 117, 77), mode);
        Access::prepareScrollingSnapshot(controller, snapshot, mode);
        auto* edit = toolbar->palette()->findChild<adqt::widgets::AdButton*>(
            QStringLiteral("screenshotScrollingImageEditingButton"));
        auto* split = toolbar->palette()->findChild<adqt::widgets::AdButton*>(
            QStringLiteral("screenshotScrollingImageSplittingButton"));
        require(edit && edit->isEnabled() && split && split->isEnabled(),
                "a ready scrolling image enables both tools");

        QImage editorImage;
        std::function<void(bool)> loaded;
        controller.setImageEditingPresenter(
            [&](ScreenshotExportImageResult result, std::function<void(bool)> done) {
                editorImage = std::move(result.image);
                loaded = std::move(done);
                return true;
            });
        edit->click();
        require(Access::imageEditingHandoffPending(controller) &&
                    !Access::commands(controller)
                         .invoke(&ScreenshotToolbarCommandSink::openSelectionInImageEditor),
                "both editor entry points share one pending handoff");
        waitUntil([&] { return bool(loaded); }, "the secondary toolbar reaches the editor");
        require(editorImage.size() == expectedSize &&
                    Access::scrollingCapturePausedForExport(controller),
                "Image editing scales the stitched pixels once and waits for the editor");
        std::exchange(loaded, {})(false);
        require(!controller.captureAvailable() && !Access::exportActive(controller) &&
                    !Access::scrollingCapturePausedForExport(controller),
                "a failed editor load leaves the scrolling capture ready to split");

        ImageSplitWindow window;
        int requests = 0;
        QObject::connect(&controller, &ScreenshotController::imageSplittingRequested, &window,
                         [&](const ImageSplitSource& source) {
                             ++requests;
                             require(source.outputSize == expectedSize &&
                                         source.createdUtc.isValid(),
                                     "split import reserves the scaled output size");
                             window.presentSource(source);
                         });
        split->click();
        require(controller.captureAvailable() &&
                    settings.setHiDpiImageScaling(scaling == u"disabled"
                                                      ? QStringLiteral("200")
                                                      : QStringLiteral("disabled")),
                "split detaches capture and freezes its scale before asynchronous delivery");
        waitUntil([&] { return requests && !window.loading(); }, "load the split image");
        const auto direction = mode == Mode::Vertical ? ImageSplitDirection::Horizontal
                                                      : ImageSplitDirection::Vertical;
        require(requests == 1 && !Access::exportActive(controller) &&
                    window.lastError().isEmpty() &&
                    samePixels(window.document()->image(), editorImage) &&
                    window.document()->settings().direction == direction &&
                    snapshot.rowSource().size == QSize(117, 77),
                "splitting receives the editor pixels and perpendicular guides without changing "
                "the snapshot");
        window.shutdown();
    };
    check(Mode::Vertical, QStringLiteral("150"), {78, 51});
    check(Mode::Horizontal, QStringLiteral("auto"), {59, 39});
    check(Mode::Vertical, QStringLiteral("disabled"), {117, 77});
}

void scrollingCopyUsesHiDpiScalingWithEveryFileOption() {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    const auto originalPolicy = storage.captureHistoryPolicy();
    auto policy = originalPolicy;
    policy.mode = snow_shot::storage::CaptureHistoryMode::ResultsOnly;
    require(storage.requestCaptureHistoryPolicyAsync(policy).get().success,
            "select results-only history");

    const snow_shot::storage::ScreenshotSettings settings;
    QTemporaryDir output;
    require(output.isValid() && settings.setImageSaveDirectory(output.path()) &&
                settings.setImageFormat(QStringLiteral("png")) && settings.setShowSaveResult(false),
            "configure scrolling copy outputs");
    for (const int flags : {0, 1, 2, 3}) {
        require(settings.setHiDpiImageScaling(flags == 3 ? QStringLiteral("auto")
                                                         : QStringLiteral("200")) &&
                    settings.setAutoSaveFilenameFormat(QStringLiteral("scrolling_%1").arg(flags)) &&
                    settings.setCopyImageFileToClipboard((flags & 2) != 0) &&
                    settings.setExportTasks(ExportTrigger::ScreenshotCopy,
                                            (flags & 1) ? ExportTask::AutoSave : ExportTasks{}),
                "configure scrolling copy scenario");
        ScreenshotController controller;
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 80, 50);
        selection.region = QRegion(QRect(10, 12, 25, 50)).united(QRect(65, 12, 25, 50));
        selection.layoutCompaction = {true, 2};
        ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
        ScreenshotControllerTestAccess::setDisplayScale(controller, 2.0);
        const auto snapshot = scrollingSnapshot(fixture());
        const auto before = storage.captureHistory().recordsSnapshot().revision;
        ScreenshotControllerTestAccess::prepareScrollingSnapshot(controller, snapshot);
        bool moved = false;
        controller.mcpCommand(
            QStringLiteral("snow_shot_screenshot_scrolling"),
            {{QStringLiteral("action"), QStringLiteral("move")},
             {QStringLiteral("offset"), QJsonArray{5, 8}}},
            [&](const QJsonObject&, const QString& error) { moved = error.isEmpty(); });
        require(moved && ScreenshotControllerTestAccess::selection(controller).selectionRegion() ==
                             *selection.region,
                "moving the scrolling viewport must preserve the compound editor mask");
        ScreenshotControllerTestAccess::commands(controller).copySelectionToClipboard();
        require(settings.setHiDpiImageScaling(QStringLiteral("disabled")),
                "queued scrolling export must retain its accepted scale");
        waitUntil([&] { return !ScreenshotControllerTestAccess::exportActive(controller); },
                  "scaled scrolling copy completes");
        const auto [copied, path] = readScreenshotClipboardOutput();
        require(copied.size() == QSize(60, 40) && snapshot.rowSource().size == QSize(120, 80),
                "plain and file scrolling copies scale once without changing the source");
        waitUntil([&] { return storage.captureHistory().recordsSnapshot().revision > before; },
                  "scrolling copy publishes its results-only record");
        const auto record = storage.captureHistory().records().front();
        require(record.contentKind == snow_shot::storage::CaptureHistoryContentKind::ResultOnly &&
                    record.scrolling == true && record.result &&
                    record.result->imageSize == copied.size() &&
                    record.selection.rectangle == selection.selection.translated(0, 8) &&
                    !record.selection.region && !record.selection.layoutCompaction.enabled &&
                    record.displays.isEmpty() && record.canvasBytes == 0,
                "the flat scrolling result stores the moved viewport without editor masking or "
                "compaction");
        if (flags & 2)
            require(!path.isEmpty() && QImage(path).size() == QSize(60, 40),
                    "scrolling clipboard file uses the same scale");
        if (flags & 1) {
            const QString savedPath =
                QDir(output.path()).filePath(QStringLiteral("scrolling_%1.png").arg(flags));
            waitUntil([&] { return QImage(savedPath).size() == QSize(60, 40); },
                      "scrolling auto-save uses the same scale");
        }
    }
    require(settings.setCopyImageFileToClipboard(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}),
            "reset scrolling copy settings");
    require(storage.requestCaptureHistoryPolicyAsync(originalPolicy).get().success,
            "restore history policy");
}

void hiDpiScalingAffectsOnlyCopiedAndSavedOutputs() {
    const snow_shot::storage::ScreenshotSettings settings;
    QTemporaryDir output;
    require(output.isValid() && settings.setImageSaveDirectory(output.path()) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("hidpi_{HH-mm-ss-zzz}")) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPin, {}) &&
                settings.setShowSaveResult(false),
            "configure deterministic HiDPI output settings");
    const QImage image = fixture();
    for (const int scenario : {0, 1, 2, 3, 4}) {
        const QString mode = scenario == 0   ? QStringLiteral("disabled")
                             : scenario == 1 ? QStringLiteral("150")
                             : scenario == 2 ? QStringLiteral("225")
                             : scenario == 3 ? QStringLiteral("auto")
                                             : QStringLiteral("350");
        require(settings.setHiDpiImageScaling(mode) &&
                    settings.setCopyImageFileToClipboard(scenario == 2) &&
                    settings.setExportTasks(ExportTrigger::ScreenshotCopy,
                                            scenario == 2 ? ExportTask::AutoSave : ExportTasks{}),
                "configure HiDPI copy/save scenario");
        ScreenshotController controller;
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 81, 51);
        ScreenshotControllerTestAccess::prepareSelection(controller, image, selection);
        ScreenshotControllerTestAccess::setDisplayScale(controller, 1.5);
        auto& commands = ScreenshotControllerTestAccess::commands(controller);
        const QSize expected = scenario == 0   ? QSize(81, 51)
                               : scenario == 1 ? QSize(54, 34)
                               : scenario == 2 ? QSize(36, 23)
                               : scenario == 3 ? QSize(54, 34)
                                               : QSize(23, 15);
        auto& history = snow_shot::storage::ApplicationStorage::instance().captureHistory();
        const qsizetype before = history.records().size();
        if (scenario == 4) {
            const auto explicitArtifact = controller.mcpExportArtifact(1.0);
            QImage explicitImage;
            require(explicitArtifact &&
                        explicitArtifact->requestImage(
                            &controller, [&](auto result) { explicitImage = result.image; }),
                    "explicit MCP output must prepare");
            waitUntil([&] { return !explicitImage.isNull(); }, "explicit MCP output completes");
            require(explicitImage.size() == selection.selection.size(),
                    "explicit MCP scale must remain independent of the setting");
        }
        if (scenario >= 3) {
            commands.quickSaveSelection();
        } else {
            commands.copySelectionToClipboard();
            // Changing the setting after acceptance must not change this export.
            require(settings.setHiDpiImageScaling(QStringLiteral("disabled")),
                    "mutate settings while output is queued");
        }
        waitUntil([&] { return !ScreenshotControllerTestAccess::exportActive(controller); },
                  "HiDPI output completes");
        if (scenario < 3) {
            const auto [copied, path] = readScreenshotClipboardOutput();
            require(copied.size() == expected, "clipboard dimensions must use the captured ratio");
            if (scenario == 2)
                require(!path.isEmpty() && QImage(path).size() == expected,
                        "clipboard files and auto-save must use the same scaled image");
        }
        waitUntil([&] { return history.records().size() == before + 1; },
                  "HiDPI output commits one history result");
        const auto record = history.records().first();
        const auto result = history.loadResultImage(record);
        require(result && result->size() == expected && !record.displays.isEmpty() &&
                    record.displays.first().imageSize == image.size(),
                "history output must match export dimensions while source displays stay full size");
        if (scenario >= 2) {
            waitUntil(
                [&] {
                    for (const auto& name :
                         QDir(output.path()).entryList({QStringLiteral("*.png")}, QDir::Files)) {
                        if (QImage(QDir(output.path()).filePath(name)).size() == expected)
                            return true;
                    }
                    return false;
                },
                "automatic and quick saves must write the scaled dimensions");
        }
    }
    {
        require(settings.setHiDpiImageScaling(QStringLiteral("200")) &&
                    settings.setSaveAsFileDialog(QStringLiteral("snow_shot")),
                "configure scaled save-dialog dimensions");
        ScreenshotController dialogController;
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 80, 50);
        ScreenshotControllerTestAccess::prepareSelection(dialogController, image, selection);
        ScreenshotControllerTestAccess::presentSelection(dialogController);
        ScreenshotControllerTestAccess::commands(dialogController).saveSelectionToFile();
        require(settings.setHiDpiImageScaling(QStringLiteral("disabled")),
                "change the setting after the save dialog snapshots its output");
        QPointer<adqt::widgets::AdModal> modal;
        waitUntil(
            [&] {
                modal = dialogController.findChild<adqt::widgets::AdModal*>(
                    QStringLiteral("screenshotSaveAsFileModal"));
                const auto* preview =
                    modal && modal->contentWidget()
                        ? modal->contentWidget()->findChild<ScreenshotSavePreviewCanvas*>()
                        : nullptr;
                return preview && preview->outputImage().size() == QSize(40, 25);
            },
            "save dialog starts from the scaled screenshot dimensions");
        modal->reject();
        waitUntil([&] { return !ScreenshotControllerTestAccess::exportActive(dialogController); },
                  "cancelling the scaled dialog retires its output job");
    }
    require(settings.setHiDpiImageScaling(QStringLiteral("200")) &&
                settings.setCopyImageFileToClipboard(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}),
            "configure an unscaled pin");
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    ScreenshotControllerTestAccess::prepareSelection(controller, image, selection);
    ScreenshotControllerTestAccess::commands(controller).pinSelectionToScreen();
    waitUntil(
        [&] {
            return visiblePins().size() == 1 &&
                   !ScreenshotControllerTestAccess::exportActive(controller);
        },
        "full-resolution pin completes with HiDPI scaling enabled");
    require(visiblePins().first()->persistenceSnapshot().image.size() == QSize(80, 50),
            "pinning must preserve the full-resolution selection");
    closePins();
    require(settings.setHiDpiImageScaling(QStringLiteral("disabled")), "reset HiDPI test setting");
}

void pinOutputsUseHiDpiScaling() {
    const snow_shot::storage::ScreenshotSettings settings;
    auto& history = snow_shot::storage::ApplicationStorage::instance().captureHistory();
    for (int sourceKind = 0; sourceKind < 3; ++sourceKind) {
        const bool editable = sourceKind == 1;
        const bool scrolling = sourceKind == 2;
        for (int outputKind = 0; outputKind < 5; ++outputKind) {
            const bool copy = outputKind < 3;
            const bool copyFile = outputKind == 1 || outputKind == 2;
            const bool save = outputKind == 2 || outputKind == 3;
            QTemporaryDir directory;
            require(directory.isValid() &&
                        settings.setHiDpiImageScaling(outputKind == 2 ? QStringLiteral("auto")
                                                                      : QStringLiteral("200")) &&
                        settings.setKeepAnnotationsEditableAfterPinningToScreen(editable) &&
                        settings.setExportTasks(ExportTrigger::ScreenshotPin,
                                                ExportTasks{}
                                                    .setFlag(ExportTask::CopyImage, copy)
                                                    .setFlag(ExportTask::AutoSave, save)) &&
                        settings.setCopyImageFileToClipboard(copyFile) &&
                        settings.setExportTasks(ExportTrigger::ScreenshotCopy,
                                                outputKind >= 2 ? ExportTask::AutoSave
                                                                : ExportTasks{}) &&
                        settings.setImageSaveDirectory(directory.path()) &&
                        settings.setAutoSaveFilenameFormat(QStringLiteral("scaled-pin")) &&
                        settings.setImageFormat(QStringLiteral("png")) &&
                        settings.setShowSaveResult(false),
                    "configure scaled pin outputs");
            QApplication::clipboard()->setText(QStringLiteral("scaled pin clipboard sentinel"));
#ifdef Q_OS_WIN
            // The offscreen Qt sentinel leaves the previous image on the native clipboard.
            const auto clipboardRevision = screenshotClipboardRevision();
#endif
            const qsizetype before = history.records().size();
            ScreenshotController controller;
            ScreenshotSelectionParams selection;
            selection.selection = QRect(10, 12, 80, 50);
            selection.radius = 6;
            selection.shadowWidth = 4;
            ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
            ScreenshotControllerTestAccess::setDisplayScale(controller, 2.0);
            if (scrolling) {
                ScreenshotControllerTestAccess::prepareScrollingSnapshot(
                    controller, scrollingSnapshot(fixture()));
            } else {
                auto& runtime = ScreenshotControllerTestAccess::runtime(controller);
                require(
                    runtime.clearDocumentPreservingViewports() &&
                        !runtime.applyAnnotationTransaction(editablePinRectangle(20, 22, Qt::red))
                             .isEmpty(),
                    "pin output includes the captured annotations");
            }
            ScreenshotControllerTestAccess::commands(controller).pinSelectionToScreen();
            require(settings.setHiDpiImageScaling(QStringLiteral("disabled")),
                    "pin outputs retain the scale accepted before the first frame");
            waitUntil(
                [&] {
                    return visiblePins().size() == 1 &&
                           !ScreenshotControllerTestAccess::exportActive(controller) &&
                           !controller.blocksApplicationUpdate() &&
                           history.records().size() == before + 1;
                },
                "pin, optional outputs and native history finish");
            auto* pin = visiblePins().first();
            const QImage native = editablePinImage(*pin);
            const QSize nativeSize =
                scrolling ? fixture().size()
                          : ScreenshotResultCompositor::layoutForContent(selection.selection.size(),
                                                                         selection.resultStyle())
                                .outputRect.size();
            require(native.size() == nativeSize &&
                        pin->persistenceSnapshot().image.size() == nativeSize,
                    "scaled exports preserve native pin pixels");
            const auto record = history.records().first();
            const auto historyImage = history.loadResultImage(record);
            require(record.source == snow_shot::storage::CaptureHistorySource::PinnedToScreen &&
                        historyImage && samePixels(*historyImage, native),
                    "optional scaled outputs preserve one native pin history result");
            const QSize scaledSize(qRound(nativeSize.width() * 0.5),
                                   qRound(nativeSize.height() * 0.5));
            QImage expected(scaledSize, QImage::Format_RGBA8888);
            expected.setColorSpace(QColorSpace::SRgb);
            // Use the native export rows retained in history as the resampling reference.
            require(snow_shot::image_codec::resizeToRgba8(
                        snow_shot::image_codec::srgbRowSource(*historyImage), scaledSize,
                        expected.bits(), expected.bytesPerLine(), expected.sizeInBytes()),
                    "prepare the expected downscaled composite");
            if (save)
                waitUntil([&] { return !QDir(directory.path()).entryList(QDir::Files).isEmpty(); },
                          "scaled pin automatic save finishes");
            if (copy) {
#ifdef Q_OS_WIN
                waitUntil([&] { return screenshotClipboardRevision() != clipboardRevision; },
                          "wait for this pin to update the native clipboard");
#endif
                waitUntil([&] { return !readScreenshotClipboardOutput().image.isNull(); },
                          "scaled pin copy finishes");
                const auto [copied, path] = readScreenshotClipboardOutput();
                if (!samePixels(copied, expected) || !path.isEmpty() != copyFile)
                    std::cerr << "pin output mismatch: source=" << sourceKind
                              << " output=" << outputKind << " copied=" << copied.width() << 'x'
                              << copied.height() << " expected=" << expected.width() << 'x'
                              << expected.height() << " file=" << !path.isEmpty() << '\n';
                require(samePixels(copied, expected) && !path.isEmpty() == copyFile,
                        "copy after pin scales the composite once and honors file copying");
                if (copyFile)
                    require(samePixels(QImage(path), expected),
                            "clipboard files share the downscaled pixels");
            } else {
                require(QApplication::clipboard()->text() ==
                            QStringLiteral("scaled pin clipboard sentinel"),
                        "pin auto-save without copying leaves the clipboard untouched");
            }
            const auto files = QDir(directory.path()).entryList(QDir::Files);
            require(files.size() == (save ? 1 : 0),
                    "overlapping pin and copy actions produce at most one automatic save");
            if (save)
                require(
                    samePixels(QImage(QDir(directory.path()).filePath(files.first())), expected),
                    "pin auto-save shares the downscaled pixels even without copying");
            closePins();
        }
    }
    require(settings.setHiDpiImageScaling(QStringLiteral("disabled")) &&
                settings.setKeepAnnotationsEditableAfterPinningToScreen(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPin, {}) &&
                settings.setCopyImageFileToClipboard(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}),
            "restore pin output settings");
}

void cloudUploadEndsCaptureOnlyOnSuccess() {
    using Access = ScreenshotControllerTestAccess;
    using adqt::widgets::AdMessage;
    cloud_upload_tests::S3Server server;
    auto profile = cloud_upload_tests::configuration(server.url());
    profile.publicBaseUrl = QStringLiteral("https://cdn.test/");
    require(
        snow_shot::storage::CloudUploadConfigurationSettings().setSettings({{profile}, profile.id}),
        "configure cloud upload");

    QList<AdMessage::Type> uploadMessages;
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    Access::prepareSelection(controller, fixture(), selection);
    const QPointer<ScreenshotOverlayWindow> overlay = Access::presentSelection(controller);
    require(overlay && overlay->isVisible(), "show the capture before cloud upload");
    auto* messages = adqt::widgets::AdMessageService::instance(overlay);
    require(messages, "the capture overlay owns a message service");
    QObject::connect(messages, &AdMessage::messageOpened, &controller, [&](auto* message) {
        if (message->key() == QStringLiteral("cloud-upload"))
            uploadMessages.append(message->type());
    });

    auto* clipboard = QApplication::clipboard();
    const auto originalText = QStringLiteral("before-upload");
    clipboard->setText(originalText);
    auto& commands = Access::commands(controller);
    server.status = 403;
    commands.uploadSelectionToCloud();
    waitUntil([&] { return uploadMessages.contains(AdMessage::Type::Error); },
              "a failed cloud upload reports an error");
    require(server.count == 1 && overlay && overlay->isVisible() &&
                clipboard->text() == originalText,
            "a failed upload leaves the capture and clipboard intact");

    server.status = 200;
    commands.uploadSelectionToCloud();
    waitUntil([&] { return !overlay || !overlay->isVisible(); },
              "a successful cloud upload ends the capture");
    require(server.count == 2 && clipboard->text().startsWith(profile.publicBaseUrl) &&
                !uploadMessages.contains(AdMessage::Type::Success),
            "a successful upload copies the cloud link without a success message");
}

void recognitionImageOutputsMatch(const QString& directory) {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto previousTasks = settings.exportTasks(ExportTrigger::ScreenshotSave);
    const auto previousEditable = settings.keepAnnotationsEditableAfterPinningToScreen();
    const auto restore = qScopeGuard([&] {
        settings.setExportTasks(ExportTrigger::ScreenshotSave, previousTasks);
        settings.setKeepAnnotationsEditableAfterPinningToScreen(previousEditable);
    });
    const snow_shot::storage::TextRecognitionSettings textSettings;
    cloud_upload_tests::S3Server server;
    const auto profile = cloud_upload_tests::configuration(server.url());
    require(settings.setImageSaveDirectory(directory) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                settings.setHiDpiImageScaling(QStringLiteral("200")) &&
                settings.setAutoExecuteAfterTextRecognition(QStringLiteral("no_action")) &&
                snow_shot::storage::CloudUploadConfigurationSettings().setSettings(
                    {{profile}, profile.id}),
            "configure screenshot recognition image outputs");
    for (bool includeRecognition : {false, true}) {
        const QString name = includeRecognition ? QStringLiteral("recognized-capture")
                                                : QStringLiteral("standard-capture");
        require(settings.setAutoSaveFilenameFormat(name) &&
                    settings.setExportTasks(ExportTrigger::ScreenshotSave, ExportTask::Pin) &&
                    settings.setKeepAnnotationsEditableAfterPinningToScreen(includeRecognition) &&
                    textSettings.setSaveRecognitionResultAsImage(includeRecognition),
                "configure the image output branch for this capture");
        QImage printed, shared;
        ScreenshotPrintService print([&](QWidget*, QImage image, auto completion) {
            printed = std::move(image);
            completion({ScreenshotPrintService::Status::Cancelled, {}});
        });
        ScreenshotAirDropService share([&](QWidget*, QString path, auto completion) {
            shared = QImage(path);
            completion({ScreenshotAirDropService::Status::Cancelled, {}});
        });
        ScreenshotOcrRecognitionService recognition(isolatedRecognitionOptions(directory));
        ScreenshotController controller(nullptr, nullptr, &recognition);
        controller.setPrintService(&print);
        controller.setAirDropService(&share);
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 80, 50);
        selection.radius = 8;
        if (includeRecognition) {
            selection.region = QRegion(QRect(10, 12, 25, 50)).united(QRect(65, 12, 25, 50));
            selection.layoutCompaction = {true, 2};
            selection.shadowWidth = 4;
        }
        auto& commands = Access::commands(controller);
        const auto presentRecognizedCapture = [&] {
            Access::prepareSelection(controller, fixture(), selection);
            Access::presentSelection(controller);
            require(
                !Access::runtime(controller)
                     .applyAnnotationTransaction(QByteArrayLiteral(
                         R"({"version":1,"operations":[{"type":"rectangle","bounds":[24,43,12,8]}]})"))
                     .isEmpty(),
                "add drawing content before OCR");
            commands.setOcrTool();
            waitUntil([] { return bool(visibleRecognitionWindow()); },
                      "show the on-image OCR view");
            auto displayed = std::make_shared<ScreenshotOcrPresentation>();
            displayed->selection = selection.selection;
            ScreenshotOcrLine line;
            line.text = QStringLiteral("Partial OCR");
            line.quad = {QPointF(15, 20), QPointF(75, 20), QPointF(75, 35), QPointF(15, 35)};
            displayed->lines.append(line);
            visibleRecognitionWindow()->setOcrPresentation(std::move(displayed));
        };

        presentRecognizedCapture();
        commands.printSelection();
        waitUntil([&] { return !printed.isNull() && !print.busy(); }, "print the capture snapshot");
        commands.airDropSelection();
        waitUntil([&] { return !shared.isNull() && !share.busy(); }, "share the capture snapshot");
        commands.quickSaveSelection();
        waitUntil([&] { return !Access::exportActive(controller); }, "save the capture snapshot");
        waitUntil([] { return visiblePins().size() == 1; }, "pin the saved capture");
        const auto pin = visiblePins().first()->persistenceSnapshot();
        require(pin.initialWindowSize == selection.selection.size() &&
                    pin.canvasSourceRect == selection.selection &&
                    pin.image.size() == selection.selection.size(),
                "follow-up placement uses the exported image's native bounds");
        closePins();
        require(settings.setExportTasks(ExportTrigger::ScreenshotSave, {}), "clear save pin");

        presentRecognizedCapture();
        const auto previousUploads = server.count;
        commands.uploadSelectionToCloud();
        waitUntil(
            [&] {
                return server.count > previousUploads &&
                       !controller.findChild<ScreenshotCloudUploadJob*>();
            },
            "upload the capture snapshot");
        const QImage saved(QDir(directory).filePath(name + QStringLiteral(".png")));
        require(saved.size() == (includeRecognition ? QSize(80, 50) : QSize(40, 25)) &&
                    samePixels(saved, QImage::fromData(server.body)) && samePixels(saved, shared) &&
                    printed == ScreenshotPrintService::opaqueImage(saved),
                "all capture outputs use the same image and configured output dimensions");
        if (includeRecognition) {
            SnowCanvasRuntime imported;
            require(imported.restoreDocumentSession(pin.canvasSession) &&
                        !imported.hasDocumentContent(),
                    "recognition pins do not reintroduce hidden drawing annotations");
            require(samePixels(pin.image, saved) && saved.pixelColor(0, 0).alpha() == 127 &&
                        saved.pixelColor(40, 40).alpha() == 127,
                    "saved recognition includes the original corner and inter-region pixels");
        } else {
            require(pin.image.pixelColor(0, 0).alpha() == 0,
                    "standard follow-up pins retain the rounded screenshot mask");
        }
    }
}

void systemSaveFreezesCaptureAndHistory(const QString& directory) {
    using Access = ScreenshotControllerTestAccess;
    namespace storage = snow_shot::storage;
    const storage::ScreenshotSettings settings;
    auto& applicationStorage = storage::ApplicationStorage::instance();
    const auto previousPolicy = applicationStorage.captureHistoryPolicy();
    auto policy = previousPolicy;
    policy.mode = storage::CaptureHistoryMode::Full;
    require(applicationStorage.requestCaptureHistoryPolicyAsync(policy).get().success &&
                settings.setHiDpiImageScaling(QStringLiteral("disabled")) &&
                settings.setSaveAsFileDialog(QStringLiteral("system")) &&
                settings.setLastManualSaveFormat(QStringLiteral("png")) &&
                settings.setShowSaveResult(false),
            "configure system Save with full capture history");
    const bool nativeDialogsDisabled = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    const auto restore = qScopeGuard([&] {
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDialogsDisabled);
        require(applicationStorage.requestCaptureHistoryPolicyAsync(previousPolicy).get().success,
                "restore capture history policy after system Save");
    });
    auto& history = applicationStorage.captureHistory();
    for (const bool scrolling : {false, true}) {
        PendingRecognition recognition;
        ScreenshotController controller(nullptr, nullptr, &recognition);
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 80, 50);
        if (!scrolling) {
            selection.region = QRegion(QRect(10, 12, 25, 50)).united(QRect(65, 12, 25, 50));
            selection.radius = 8;
        }
        auto image = fixture();
        image.fill(Qt::blue);
        Access::prepareSelection(controller, image, selection);
        if (scrolling) {
            Access::prepareScrollingSnapshot(controller, scrollingSnapshot(image));
        } else {
            Access::presentSelection(controller);
            Access::commands(controller).setOcrTool();
            require(recognition.requests == 1, "open recognition before saving the selection");
            Access::commands(controller).setMoveTool();
        }
        const auto canvasHistory = Access::runtime(controller).serializeDocumentHistory();
        const auto revision = history.recordsSnapshot().revision;
        const QString path = QDir(directory).filePath(
            scrolling ? QStringLiteral("frozen-scrolling.png") : QStringLiteral("frozen-save.png"));
        bool changedDuringDialog = false;
        QTimer editAndSave;
        editAndSave.setInterval(5);
        QObject::connect(&editAndSave, &QTimer::timeout, &controller, [&] {
            auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            editAndSave.stop();
            if (scrolling) {
                auto next = image;
                next.fill(Qt::red);
                Access::prepareScrollingSnapshot(controller, scrollingSnapshot(next));
                changedDuringDialog = true;
            } else {
                changedDuringDialog =
                    controller.mcpApplyAnnotations(editablePinRectangle(20, 22, Qt::red), nullptr,
                                                   nullptr) &&
                    Access::runtime(controller).serializeDocumentHistory() != canvasHistory;
            }
            auto* filename = dialog->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
            require(filename, "system Save shows a filename editor");
            filename->setText(path);
            QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
        });
        editAndSave.start();
        Access::commands(controller).saveSelectionToFile();
        waitUntil([&] { return history.recordsSnapshot().revision > revision; },
                  "system Save publishes capture history");
        require(changedDuringDialog, "the capture changed during the system Save dialog");
        const auto record = history.records().front();
        require(record.scrolling == scrolling && record.selection.rectangle == selection.selection,
                "history retains the original capture selection and mode");
        const QImage saved(path);
        const auto resultImage = history.loadResultImage(record);
        const auto payload = history.load(record);
        require(payload && payload->canvasHistory == canvasHistory,
                "the restorable canvas history predates the dialog-time edit");
        require(saved.size() == (scrolling ? image.size() : selection.selection.size()),
                "system Save writes the original capture dimensions");
        require(saved.pixelColor(10, 10) == QColor(Qt::blue),
                "system Save writes the pixels before the dialog-time edit");
        if (!scrolling) {
            require(record.selection.region == selection.region &&
                        record.selection.cornerRadius == selection.radius &&
                        saved.pixelColor(0, 0).alpha() == 0 &&
                        saved.pixelColor(40, 40).alpha() == 0,
                    "saving after recognition restores the original regions and rounded corners");
        }
        require(resultImage && samePixels(saved, *resultImage),
                "the history result and saved file contain the same pixels");
    }
}

void followUpPinsUseNativeImageResolution() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    cloud_upload_tests::S3Server server;
    const auto profile = cloud_upload_tests::configuration(server.url());
    require(settings.setKeepAnnotationsEditableAfterPinningToScreen(false) &&
                settings.setHiDpiImageScaling(QStringLiteral("200")) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                snow_shot::storage::CloudUploadConfigurationSettings().setSettings(
                    {{profile}, profile.id}),
            "configure scaled output and flattened follow-up pins");
    for (auto trigger : {ExportTrigger::ScreenshotPrint, ExportTrigger::ScreenshotAirDrop,
                         ExportTrigger::ScreenshotUpload}) {
        require(settings.setExportTasks(trigger, ExportTask::Pin), "enable the follow-up pin");
        for (const bool scrolling : {false, true}) {
            QSize exportedSize;
            ScreenshotPrintService print([&](QWidget*, QImage image, auto completion) {
                exportedSize = image.size();
                completion({ScreenshotPrintService::Status::Submitted, {}});
            });
            ScreenshotAirDropService share([&](QWidget*, QString path, auto completion) {
                exportedSize = QImage(path).size();
                completion({ScreenshotAirDropService::Status::Shared, {}});
            });
            ScreenshotController controller;
            controller.setPrintService(&print);
            controller.setAirDropService(&share);
            ScreenshotSelectionParams selection;
            selection.selection = QRect(10, 12, 80, 50);
            const auto image = fixture();
            Access::prepareSelection(controller, image, selection);
            if (scrolling)
                Access::prepareScrollingSnapshot(controller, scrollingSnapshot(image));
            else
                Access::presentSelection(controller);
            auto& commands = Access::commands(controller);
            if (trigger == ExportTrigger::ScreenshotPrint)
                commands.printSelection();
            else if (trigger == ExportTrigger::ScreenshotAirDrop)
                commands.airDropSelection();
            else
                commands.uploadSelectionToCloud();
            waitUntil([] { return visiblePins().size() == 1; }, "follow-up pin becomes ready");
            if (trigger == ExportTrigger::ScreenshotUpload)
                exportedSize = QImage::fromData(server.body).size();
            const auto nativeSize = scrolling ? image.size() : selection.selection.size();
            require(exportedSize == nativeSize / 2 &&
                        visiblePins().first()->persistenceSnapshot().image.size() == nativeSize,
                    "primary output is scaled and the follow-up pin is at source resolution");
            closePins();
        }
        require(settings.setExportTasks(trigger, {}), "clear the follow-up pin");
    }
}

auto blockExportWorker(QObject& receiver) {
    const auto gate = std::make_shared<QSemaphore>();
    const auto blocker = ScreenshotExportCoordinator::shared().submit(
        &receiver, ScreenshotExportCoordinator::Priority::Foreground,
        [gate](const auto&) {
            gate->acquire();
            return ScreenshotExportTaskResult{};
        },
        [](auto) {}, std::numeric_limits<qint64>::max());
    require(blocker.isValid(), "reserve coordinator memory ahead of export");
    return qScopeGuard([gate] { gate->release(); });
}

void pendingPinFollowsOnePublication() {
    using Tracker = snow_shot::presentation::ScreenshotCopyTracker;
    auto* clipboard = QApplication::clipboard();
    Tracker tracker(clipboard);
    const auto first = tracker.begin();
    first->requestPin(std::make_shared<ScreenshotClipboardPin>());
    const auto second = tracker.begin();
    require(tracker.pending() == second, "track only the newest write");
    const auto pin = std::make_shared<ScreenshotClipboardPin>();
    second->requestPin(pin);
    second->requestPin(std::make_shared<ScreenshotClipboardPin>());
    const auto identity = tracker.clipboardIdentity();
    const auto revision = ScreenshotClipboardService::clipboardRevision(clipboard);
    require(!tracker.finish(first, revision) && second->pinRequested(),
            "a late first completion must leave the second request untouched");
    clipboard->setImage(fixture());
    const auto dispatch = tracker.finish(second, revision);
    require(dispatch == pin && dispatch->target.sourceIdentity == identity &&
                !tracker.finish(second, revision) && !tracker.pending(),
            "detach exactly once with the published revision even after a clipboard change");

    const auto replaced = tracker.begin();
    auto waiting = std::make_shared<ScreenshotClipboardPin>();
    int releases = 0;
    waiting->reserve(
        QStringLiteral("waiting"), [](const auto&) { return true; },
        [&](const auto&) { ++releases; });
    replaced->requestPin(std::move(waiting));
    clipboard->setImage(fixture());
    waitUntil([&] { return releases == 1; }, "release obsolete pin reservations during rendering");
    require(!tracker.pending() && !replaced->pinRequested(),
            "an outside clipboard change returns the shortcut to ordinary clipboard pinning");

    const auto failed = tracker.begin();
    failed->requestPin(std::make_shared<ScreenshotClipboardPin>());
    require(!tracker.finish(failed, std::nullopt) && !tracker.pending(),
            "a failed copy retires its request");
    auto abandoned = tracker.begin();
    abandoned->requestPin(std::make_shared<ScreenshotClipboardPin>());
    abandoned.reset();
    require(!tracker.track(0) && !tracker.pending(),
            "a rejected or abandoned copy cannot intercept the next shortcut");
}

void copyTasksResolveOnePin() {
    QObject owner;
    const auto copied =
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImage(fixture()));
    ScreenshotExportTasks tasks;
    tasks.selected = ExportTask::Pin;
    tasks.pinSource =
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImage(fixture()));
    int automatic = 0;
    int manual = 0;
    int errors = 0;
    tasks.reportError = [&](QString) { ++errors; };
    bool accept = true;
    tasks.pin = [&](auto source, const ScreenshotPinTarget& target) {
        require((automatic < 2) == target.sourceIdentity.isValid(),
                "pass the manual identity only to a combined pin");
        require(source == tasks.pinSource, "automatic pins receive the prepared source");
        ++automatic;
        return accept;
    };
    const auto run = [&] {
        const auto fallback = std::make_shared<ScreenshotClipboardPin>();
        fallback->target.sourceIdentity.key = QStringLiteral("test");
        fallback->present = [&](auto source) {
            require(source == copied, "manual pins receive the published image");
            ++manual;
        };
        tasks.run(&owner, copied, {}, {}, fallback);
    };
    run();
    require(automatic == 1 && manual == 0 && errors == 0, "an accepted automatic pin wins");
    accept = false;
    run();
    require(automatic == 2 && manual == 1 && errors == 0, "fallback after rejection is silent");
    tasks.run(&owner, copied);
    require(automatic == 3 && manual == 1 && errors == 1, "report an unhandled failure once");
}

void pinPersistenceSharesCopyEncoding() {
    using namespace snow_shot::presentation;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    const auto level = ScreenshotImageFileService::compressionLevelForKey(
        storage.configuration()
            .value(QStringLiteral("pinned_history/compression_level"))
            .toString());
    const auto other = level == ScreenshotCompressionLevel::Low ? ScreenshotCompressionLevel::High
                                                                : ScreenshotCompressionLevel::Low;
    auto tracker = std::make_shared<ScreenshotCopyTracker>(QApplication::clipboard());
    ScreenshotController controller(nullptr, nullptr, nullptr, nullptr, tracker);
    ScreenshotClipboardCommitScope scope;
    for (const auto compression : {level, other}) {
        std::atomic_int encodings = 0;
        ScreenshotExportArtifact::PngCachePolicy policy;
        policy.encodingStarted = [&] { ++encodings; };
        const auto image = std::make_shared<ScreenshotExportArtifact>(
            ScreenshotExportSource::fromImage(fixture()), compression, std::move(policy));
        const auto copy = tracker->begin();
        controller.pinClipboardContentToScreen();
        QString id;
        require(copy->publish(
                    &controller, scope, image, {}, {},
                    [&](ScreenshotCopyTracker::Result result) {
                        auto pin = tracker->finish(copy, result.publishedRevision);
                        require(result.action.succeeded() && pin, "commit a tracked image");
                        id = pin->target.reservationId;
                        ScreenshotExportTasks{}.run(&controller, image, {}, {}, std::move(pin));
                    }),
                "queue a tracked clipboard copy");
        waitUntil(
            [&] { return !id.isEmpty() && storage.pinnedWindows().loadRecord(id).has_value(); },
            "save the clipboard pin under the reserved id");
        require(image->cachedPng(level).isValid() && encodings == (compression == level ? 1 : 2),
                "reuse a matching PNG and encode once per distinct compression");
        closePins();
    }
}

void rejectedAutomaticPinKeepsReservation() {
    ScreenshotSelectionExportUiServices services;
    auto& repository = snow_shot::storage::ApplicationStorage::instance().pinnedWindows();
    ScreenshotClipboardPin pin;
    pin.group = repository.activeGroupId();
    pin.target.sourceIdentity.key = QStringLiteral("rejected-editable");
    services.reservePendingImagePin(pin);
    const auto id = pin.target.reservationId;
    const auto image = fixture();
    auto artifact =
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImage(image));
    const auto request = invalidEditablePinRequest();
    require(!services.presentPinnedArtifact(request, artifact, {}, {}, pin.target),
            "reject the invalid automatic pin");
    const auto reservation = repository.summary(id);
    require(
        reservation && reservation->pending && !artifact->isCancelled(),
        "rejection must leave the reservation and published artifact available to the shortcut");
    ScreenshotClipboardContent content;
    content.image = image;
    const ScreenshotPinnedImageFit fit{request.geometry.nativeGeometry, image.size(), 100.0, true};
    require(
        services.presentDecodedContent(content, request.screen, fit,
                                       snow_shot::storage::PinnedWindowCreationSource::Clipboard,
                                       {}, pin.target, artifact),
        "retry with the published raster");
    pin.transferReservation();
    waitUntil([&] { return visiblePins().size() == 1 && repository.loadRecord(id).has_value(); },
              "save the manual fallback once");
    closePins();
}

enum class DeferredPinResult {
    Accepted,
    Rejected,
    InlineRejection,
    LoadRejected,
    LoadFailed,
    Deleted,
    ShortcutCancelled
};

void hiddenAutomaticPinDuringLoad(DeferredPinResult result) {
    using namespace snow_shot::presentation;
    namespace storage = snow_shot::storage;
    auto& repository = storage::ApplicationStorage::instance().pinnedWindows();
    ScreenshotSelectionExportUiServices services;
    auto* clipboard = QApplication::clipboard();
    clipboard->setImage(fixture());
    ScreenshotCopyTracker tracker(clipboard);
    const auto copy = tracker.begin();
    auto pin = std::make_shared<ScreenshotClipboardPin>();
    pin->group = repository.activeGroupId();
    copy->requestPin(pin);
    services.reservePendingImagePin(*pin);
    const auto id = pin->target.reservationId;
    require(!id.isEmpty() && repository.setRecordsHidden({id}, true).success,
            "hide the shortcut's reservation before publication");
    const auto identity = tracker.clipboardIdentity();
    pin = tracker.finish(copy, ScreenshotClipboardService::clipboardRevision(clipboard));
    require(pin && pin->target.sourceIdentity == identity, "confirm the clipboard revision");

    auto request = invalidEditablePinRequest();
    if (result != DeferredPinResult::Rejected && result != DeferredPinResult::InlineRejection)
        request.canvasSession = {};
    const auto image = fixture();
    auto copied =
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImage(image));
    const std::weak_ptr published(copied);
    int retries = 0;
    pin->present = [&, weak = std::weak_ptr(pin)](auto artifact) {
        ++retries;
        const auto shortcut = weak.lock();
        const auto reservation = repository.summary(id);
        require(shortcut && shortcut->pending() && artifact == published.lock() &&
                    shortcut->target.reservationId == id && reservation && reservation->pending,
                "retry with the original copy and the live reservation");
        ScreenshotClipboardContent content;
        content.image = image;
        const ScreenshotPinnedImageFit fit{request.geometry.nativeGeometry, image.size(), 100.0,
                                           true};
        require(services.presentDecodedContent(std::move(content), request.screen, fit,
                                               storage::PinnedWindowCreationSource::Clipboard, {},
                                               shortcut->target, std::move(artifact)),
                "accept the hidden fallback");
        shortcut->transferReservation();
    };
    std::function<void(QImage)> load;
    ScreenshotExportTasks tasks;
    tasks.selected = ExportTask::Pin;
    if (result != DeferredPinResult::InlineRejection) {
        tasks.pinSource = std::make_shared<ScreenshotExportArtifact>(
            ScreenshotExportSource::fromImageLoader([&](QObject*, auto callback) {
                load = std::move(callback);
                return true;
            }));
        if (result == DeferredPinResult::LoadRejected)
            tasks.pinSource->cancel();
    }
    tasks.pin = [&](auto source, const ScreenshotPinTarget& target) {
        return services.presentPinnedArtifact(request, std::move(source), {}, {}, target);
    };
    QObject owner;
    const std::weak_ptr shortcut(pin);
    tasks.run(&owner, std::move(copied), {}, {}, std::move(pin));
    if (result == DeferredPinResult::LoadRejected) {
        require(!load, "a cancelled source must reject the load before subscribing");
    } else if (result != DeferredPinResult::InlineRejection) {
        const std::weak_ptr automatic(tasks.pinSource);
        tasks.pinSource.reset();
        require(load && !retries && !automatic.expired() && !published.expired(),
                "retain both sources until the automatic image is ready");
        bool restored = false;
        require(services.handleDuplicatePin(identity, QStringLiteral("none"), restored) &&
                    services.duplicateSourceKeys().contains(identity.key),
                "a hidden pin still loading must suppress another pin of the same revision");
        if (result == DeferredPinResult::Deleted) {
            services.destroyRecords({id});
            require(automatic.expired() && published.expired(),
                    "deletion must release both sources without waiting for the loader");
        } else if (result == DeferredPinResult::ShortcutCancelled) {
            const auto waiting = shortcut.lock();
            require(waiting != nullptr, "the fallback keeps the shortcut alive");
            waiting->cancel();
            require(repository.summary(id).has_value(),
                    "a later shortcut must leave the automatic pin intact");
        }
        std::move(load)(result == DeferredPinResult::LoadFailed ? QImage{} : image);
        if (result == DeferredPinResult::Deleted) {
            require(!retries && !repository.summary(id), "never resurrect a deleted reservation");
            return;
        }
    }
    const bool fallback =
        result != DeferredPinResult::Accepted && result != DeferredPinResult::ShortcutCancelled;
    require(retries == (fallback ? 1 : 0), "retry exactly once on deferred rejection");
    waitUntil([&] { return repository.loadRecord(id).has_value(); }, "save the hidden pin");
    const auto saved = repository.loadRecord(id);
    require(
        saved && saved->hidden && saved->sourceIdentity == identity && visiblePins().isEmpty() &&
            saved->creationSource == (fallback ? storage::PinnedWindowCreationSource::Clipboard
                                               : storage::PinnedWindowCreationSource::Screenshot),
        "preserve the hidden destination and clipboard identity across presentation");
    services.destroyRecords({id});
}

void pinDuringScreenshotCopy(bool scrolling) {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    const snow_shot::storage::PinToScreenSettings pinSettings;
    QTemporaryDir saved;
    require(saved.isValid() && settings.setImageSaveDirectory(saved.path()) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                settings.setCopyImageFileToClipboard(scrolling) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy,
                                        scrolling ? ExportTask::AutoSave : ExportTasks{}) &&
                settings.setHiDpiImageScaling(scrolling ? QStringLiteral("200")
                                                        : QStringLiteral("disabled")) &&
                pinSettings.setDuplicateContentAction(QStringLiteral("repeat_action")),
            "configure a plain selection or scaled scrolling image and file");
    ScreenshotController controller;
    auto oldImage = fixture();
    oldImage.fill(Qt::green);
    QApplication::clipboard()->setImage(oldImage);
    auto screenshot = fixture();
    screenshot.fill(Qt::red);
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    Access::prepareSelection(controller, screenshot, selection);
    QPointer<ScreenshotOverlayWindow> overlay;
    if (scrolling) {
        Access::prepareScrollingSnapshot(controller, scrollingSnapshot(screenshot));
    } else {
        overlay = Access::presentSelection(controller);
        Access::interaction(controller).enterOverlayVisible(true);
        require(overlay && Access::interaction(controller).selecting(),
                "start with an unconfirmed screenshot preview");
    }
    {
        const auto block = blockExportWorker(controller);
        if (scrolling) {
            Access::commands(controller).copySelectionToClipboard();
        } else {
            PhysicalKeyEvent press(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
            QApplication::sendEvent(overlay, &press);
        }
        require(controller.captureAvailable() && Access::exportActive(controller),
                "one Copy command must release the overlay and start publishing");
        controller.pinClipboardContentToScreen();
        controller.pinClipboardContentToScreen();
        require(visiblePins().isEmpty(), "wait for the pending screenshot before presenting");
    }
    waitUntil([&] { return !Access::exportActive(controller) && !visiblePins().isEmpty(); },
              "the copied screenshot must be pinned");
    const auto pins = visiblePins();
    const auto [copied, path] = readScreenshotClipboardOutput();
    const auto expected =
        scrolling ? screenshot.scaled(60, 40) : screenshot.copy(selection.selection);
    require(pins.size() == 1 && samePixels(copied, expected) &&
                samePixels(pins.first()->persistenceSnapshot().image, copied) &&
                pins.first()->persistenceSnapshot().creationSource ==
                    snow_shot::storage::PinnedWindowCreationSource::Clipboard,
            "repeated pin requests must show only the newly published screenshot");
    if (scrolling) {
        waitUntil([&] { return !QDir(saved.path()).entryList(QDir::Files).isEmpty(); },
                  "automatic saving still runs");
        require(samePixels(QImage(path), copied) &&
                    QDir(saved.path()).entryList(QDir::Files).size() == 1,
                "an image and file copy saves once at the output scale");
    }
    require(pinSettings.setDuplicateContentAction(QStringLiteral("none")),
            "ignore a later request for the same clipboard content");
    const auto generation = Access::clipboardPinGeneration(controller);
    controller.pinClipboardContentToScreen();
    require(Access::clipboardPinGeneration(controller) == generation && visiblePins().size() == 1,
            "the pending pin has the published clipboard identity");
    closePins();
}

enum class PendingPinEvent {
    SwitchGroup,
    DeleteGroup,
    PinAfterGroupDeletion,
    HideAll,
    Drop,
    ClipboardNotification,
    Duplicate
};

void pinWhileCopyIsBlocked(PendingPinEvent event, bool automatic = false) {
    using Access = ScreenshotControllerTestAccess;
    namespace storage = snow_shot::storage;
    auto& repository = storage::ApplicationStorage::instance().pinnedWindows();
    snow_shot::presentation::PinnedWindowGroupManager groups(&repository);
    ScreenshotController controller(nullptr, &groups);
    const storage::ScreenshotSettings settings;
    require(settings.setHiDpiImageScaling(QStringLiteral("disabled")) &&
                settings.setCopyImageFileToClipboard(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy,
                                        automatic ? ExportTask::Pin : ExportTasks{}) &&
                storage::PinToScreenSettings().setDuplicateContentAction(QStringLiteral("none")),
            "configure ordinary image output and suppress duplicate pins");
    const auto original = groups.activeGroupId();
    const auto group = groups.createGroup(QStringLiteral("Temporary"));
    require(group && groups.setActiveGroup(*group), "select a temporary group");
    const QString initialGroup = *group;
    const bool deleteGroup =
        event == PendingPinEvent::DeleteGroup || event == PendingPinEvent::PinAfterGroupDeletion;
    const auto cleanup = qScopeGuard([&] {
        if (!deleteGroup)
            require(groups.deleteSpecifiedGroup(initialGroup), "remove the test group");
        require(groups.setActiveGroup(original), "return to the original group");
    });
    const auto records = [&] {
        auto pins = repository.summariesIncludingPending();
        pins.removeIf([&](const auto& record) { return record.groupId != initialGroup; });
        return pins;
    };
    auto oldImage = fixture();
    oldImage.fill(Qt::green);
    QApplication::clipboard()->setImage(oldImage);
    if (event == PendingPinEvent::HideAll) {
        controller.pinClipboardContentToScreen();
        waitUntil(
            [&] {
                return visiblePins().size() == 1 && !records().isEmpty() &&
                       !records().first().pending;
            },
            "persist a pin before Hide All");
    }

    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    auto image = fixture();
    image.fill(Qt::red);
    Access::prepareSelection(controller, image, selection);
    Access::presentSelection(controller);
    QString pendingId;
    {
        const auto block = blockExportWorker(controller);
        Access::commands(controller).copySelectionToClipboard();
        require(Access::exportActive(controller), "copy is still pending");
        controller.pinClipboardContentToScreen();
        for (const auto& record : records()) {
            if (record.pending)
                pendingId = record.id;
        }
        require(!pendingId.isEmpty(), "accept the shortcut in the initiating group immediately");
        const auto pending = repository.summary(pendingId);
        require(pending && pending->pending && pending->groupId == initialGroup,
                "reserve the current group");
        if (event == PendingPinEvent::SwitchGroup) {
            require(groups.setActiveGroup(original), "switch groups during copy");
        } else if (deleteGroup) {
            require(groups.deleteSpecifiedGroup(initialGroup), "delete the initiating group");
            if (event == PendingPinEvent::PinAfterGroupDeletion) {
                controller.pinClipboardContentToScreen();
                const auto pins = repository.pendingSummaries();
                require(pins.size() == 1 && pins.front().id != pendingId &&
                            pins.front().groupId == groups.activeGroupId(),
                        "a fresh shortcut must reserve the new group while the copy is pending");
                pendingId = pins.front().id;
            }
        } else if (event == PendingPinEvent::HideAll) {
            controller.togglePinnedWindowsVisibility();
        } else if (event == PendingPinEvent::Drop) {
            ScreenshotClipboardContentSnapshot dropped;
            dropped.detachedImage = fixture();
            dropped.detachedImage.fill(Qt::blue);
            controller.pinDroppedContent(std::move(dropped), {});
        } else if (event == PendingPinEvent::ClipboardNotification) {
            QObject::connect(
                QApplication::clipboard(), &QClipboard::dataChanged, &controller,
                [&] { controller.pinClipboardContentToScreen(); }, Qt::SingleShotConnection);
        } else {
            controller.pinClipboardContentToScreen();
        }
    }
    waitUntil(
        [&] {
            return !Access::exportActive(controller) &&
                   ScreenshotExportCoordinator::shared().pendingJobCount() == 0;
        },
        "settle the screenshot export and image loads");
    require(samePixels(readScreenshotClipboardOutput().image, image.copy(selection.selection)),
            "the new screenshot must reach the clipboard");
    if (event == PendingPinEvent::Duplicate) {
        waitUntil([] { return visiblePins().size() == 1; }, "show the combined pin");
        const auto generation = Access::clipboardPinGeneration(controller);
        controller.pinClipboardContentToScreen();
        require(Access::clipboardPinGeneration(controller) == generation,
                "one pin must satisfy another request for the same clipboard revision");
    } else if (event == PendingPinEvent::DeleteGroup) {
        require(!repository.summary(pendingId) && visiblePins().isEmpty(),
                "deleting the target group must discard its pending pin");
    } else if (event == PendingPinEvent::PinAfterGroupDeletion) {
        waitUntil([&] { return repository.loadRecord(pendingId).has_value(); },
                  "persist the replacement shortcut");
        require(visiblePins().size() == 1 && visiblePins().first()->persistenceId() == pendingId,
                "the fresh shortcut must show exactly one pin in the new group");
    } else if (event == PendingPinEvent::HideAll || event == PendingPinEvent::SwitchGroup) {
        waitUntil([&] { return repository.loadRecord(pendingId).has_value(); },
                  "the pin must be saved in the initiating group");
        const auto saved = repository.loadRecord(pendingId);
        require(saved && saved->groupId == initialGroup && saved->sourceIdentity.isValid() &&
                    saved->hidden == (event == PendingPinEvent::HideAll),
                "a pending pin must retain its target, identity and visibility");
        require(visiblePins().isEmpty(), "hidden or inactive pins must stay off screen");
    } else {
        waitUntil([] { return !visiblePins().isEmpty(); }, "show the current pin");
        require(records().size() == 1,
                "a cancelled or duplicate request must not create a second pin");
        if (event == PendingPinEvent::Drop)
            require(visiblePins().first()->persistenceSnapshot().image.pixelColor(0, 0) == Qt::blue,
                    "a later drop replaces a pending clipboard pin");
    }
    closePins();
}

void supersededCopyDiscardsPin() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}) &&
                settings.setHiDpiImageScaling(QStringLiteral("disabled")) &&
                settings.setCopyImageFileToClipboard(false),
            "configure plain copies");
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    auto newer = fixture();
    newer.fill(Qt::blue);
    for (const bool external : {false, true}) {
        Access::prepareSelection(controller, fixture(), selection);
        {
            const auto block = blockExportWorker(controller);
            Access::commands(controller).copySelectionToClipboard();
            controller.pinClipboardContentToScreen();
            if (external) {
                QApplication::clipboard()->setImage(newer);
            } else {
                Access::prepareSelection(controller, newer, selection);
                Access::commands(controller).copySelectionToClipboard();
            }
        }
        waitUntil(
            [&] {
                return !Access::exportActive(controller) &&
                       ScreenshotExportCoordinator::shared().pendingJobCount() == 0;
            },
            "settle superseded and replacement work");
        require(visiblePins().isEmpty(), "a replacement write must not inherit the pending pin");
        if (!external)
            require(
                samePixels(readScreenshotClipboardOutput().image, newer.copy(selection.selection)),
                "the replacement screenshot publishes normally");
    }
    // The last write used Qt, including on Windows where offscreen and native clips differ.
    controller.pinClipboardContentToScreen();
    waitUntil([] { return visiblePins().size() == 1; }, "idle clipboard pinning resumes");
    require(samePixels(visiblePins().first()->persistenceSnapshot().image, newer),
            "a fresh pin request reads the current clipboard");
    closePins();
}

void abandonedSelectionCopiesReleasePin() {
    using Access = ScreenshotControllerTestAccess;
    using Tracker = snow_shot::presentation::ScreenshotCopyTracker;
    auto tracker = std::make_shared<Tracker>(QApplication::clipboard());
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    const auto idle = [&] { return !tracker->pending(); };
    QObject receiver;
    {
        const auto block = blockExportWorker(receiver);
        {
            ScreenshotController controller(nullptr, nullptr, nullptr, nullptr, tracker);
            Access::prepareSelection(controller, fixture(), selection);
            Access::commands(controller).copySelectionToClipboard();
            controller.pinClipboardContentToScreen();
        }
        require(idle(),
                "destroying a producer releases its pending request before the worker returns");
    }
    const auto drained = [] {
        return ScreenshotExportCoordinator::shared().pendingJobCount() == 0;
    };
    waitUntil(drained, "drain the abandoned copy");
    {
        ScreenshotController controller(nullptr, nullptr, nullptr, nullptr, tracker);
        Access::prepareSelection(controller, fixture(), selection);
        SaturatedExportQueue busy(receiver);
        Access::commands(controller).copySelectionToClipboard();
        if (Access::exportActive(controller))
            controller.pinClipboardContentToScreen();
        waitUntil([&] { return !Access::exportActive(controller); }, "reject the copy at capacity");
        require(idle(), "queue rejection must not leave a pending request");
    }
    waitUntil(drained, "drain the full export queue");
    require(visiblePins().isEmpty(), "abandoned copies must not show a pin");
}

void pinDuringDirectCopy() {
    using namespace snow_shot::presentation;
    namespace storage = snow_shot::storage;
    auto& app = storage::ApplicationStorage::instance();
    auto policy = app.captureHistoryPolicy();
    policy.mode = storage::CaptureHistoryMode::Disabled;
    const storage::ScreenshotSettings settings;
    require(app.requestCaptureHistoryPolicyAsync(policy).get().success &&
                settings.setHiDpiImageScaling(QStringLiteral("200")) &&
                settings.setCopyImageFileToClipboard(false) &&
                settings.setCursorScenarios({QStringLiteral("current_monitor")}) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, {}) &&
                storage::PinToScreenSettings().setDuplicateContentAction(
                    QStringLiteral("repeat_action")),
            "configure scaled direct captures without follow-up tasks or history");
    auto tracker = std::make_shared<ScreenshotCopyTracker>(QApplication::clipboard());
    ScreenshotController pins(nullptr, nullptr, nullptr, nullptr, tracker);
    int acquired = 0;
    DirectCaptureController direct(nullptr, tracker);
    DirectCaptureControllerTestAccess::setShutterSoundPlayer(direct, [] {});
    DirectCaptureControllerTestAccess::setFrameAcquirer(
        direct, [](const DirectCaptureRequest& request) {
            DirectCaptureFrame frame;
            frame.image = fixture();
            frame.image.fill(request.target == DirectCaptureTarget::FocusedWindow    ? Qt::red
                             : request.target == DirectCaptureTarget::CurrentMonitor ? Qt::blue
                                                                                     : Qt::cyan);
            frame.physicalBounds = frame.logicalBounds = QRect(QPoint(), frame.image.size());
            if (request.cursorVisible) {
                frame.cursor = {QImage(16, 16, frame.image.format()), QRect(0, 0, 16, 16)};
                frame.cursor.image.fill(Qt::yellow);
            }
            return frame;
        });
    int automatic = 0;
    direct.setPinPresenter([&](const ScreenshotClipboardContent& content, const QRect& bounds,
                               const ScreenshotPinTarget& target) {
        ++automatic;
        require(direct.pendingHistoryRecord().has_value(),
                "the confirmed copy already owns its history");
        return pins.pinDirectCapture(content, bounds, target);
    });
    QObject::connect(&direct, &DirectCaptureController::captureActivityChanged, &pins,
                     [&](const QString& source, bool active) {
                         if (source == u"direct" && !active)
                             ++acquired;
                     });
    const auto requestPin = [&](auto start) {
        const auto block = blockExportWorker(pins);
        const auto previous = acquired;
        start();
        waitUntil([&] { return acquired > previous && tracker->pending(); },
                  "the acquired frame keeps its clipboard write while the encoder is blocked");
        pins.pinClipboardContentToScreen();
        pins.pinClipboardContentToScreen();
        require(visiblePins().isEmpty(), "wait for direct capture publication");
    };
    const auto verify = [&](QColor color, bool cursor, bool autoPin) {
        waitUntil([&] { return !direct.blocksApplicationUpdate() && !visiblePins().isEmpty(); },
                  "the direct capture finishes and presents a pin");
        const auto copied = readScreenshotClipboardOutput().image;
        const auto shown = visiblePins().first()->persistenceSnapshot().image;
        require(visiblePins().size() == 1 && copied.size() == QSize(60, 40) &&
                    copied.pixelColor(30, 20) == color &&
                    copied.pixelColor(0, 0) == (cursor ? QColor(Qt::yellow) : color) &&
                    (autoPin ? shown.size() == QSize(120, 80) : samePixels(shown, copied)),
                "manual pins match the published raster and automatic pins keep native resolution");
        require(visiblePins().first()->persistenceSnapshot().sourceIdentity ==
                    tracker->clipboardIdentity(),
                "the direct pin belongs to the published revision");
        closePins();
    };
    // The acquired frame can only reach the GUI through a queued callback.
    auto previousImage = fixture();
    previousImage.fill(Qt::green);
    QApplication::clipboard()->setImage(previousImage);
    direct.captureFocusedWindow();
    pins.pinClipboardContentToScreen();
    verify(Qt::red, false, false);
    requestPin([&] { direct.captureCurrentMonitor(); });
    verify(Qt::blue, true, false);
    requestPin([&] { direct.repeatLastCapture(std::nullopt); });
    verify(Qt::cyan, false, false);
    direct.captureFocusedWindow();
    const auto activeCopy = tracker->pending();
    direct.captureCurrentMonitor();
    require(activeCopy && tracker->pending() == activeCopy,
            "a queued capture must not supersede the active frame");
    pins.pinClipboardContentToScreen();
    waitUntil([&] { return !direct.blocksApplicationUpdate() && !visiblePins().isEmpty(); },
              "publish both queued captures");
    require(visiblePins().size() == 1 &&
                visiblePins().first()->persistenceSnapshot().image.pixelColor(30, 20) == Qt::red &&
                readScreenshotClipboardOutput().image.pixelColor(30, 20) == Qt::blue,
            "the pin follows the active frame while the last capture owns the clipboard");
    closePins();
    policy.mode = storage::CaptureHistoryMode::ResultsOnly;
    require(app.requestCaptureHistoryPolicyAsync(policy).get().success &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, ExportTask::Pin),
            "enable automatic pinning and direct capture history");
    requestPin([&] { direct.captureCurrentMonitor(); });
    verify(Qt::blue, true, true);
    require(automatic == 1, "manual and automatic direct requests present one window");

    {
        const auto block = blockExportWorker(pins);
        const auto previous = acquired;
        direct.captureFocusedWindow();
        waitUntil([&] { return acquired > previous && tracker->pending(); },
                  "a direct capture is pending before shutdown");
        pins.pinClipboardContentToScreen();
        direct.shutdown();
        require(!tracker->pending(),
                "shutdown drops the request even without a completion callback");
    }
    waitUntil([] { return ScreenshotExportCoordinator::shared().pendingJobCount() == 0; },
              "retire pending direct export work");
    require(visiblePins().isEmpty(), "no pins after direct capture shutdown");
}

void recognitionHidesPendingAutoFilter() {
    using Access = ScreenshotControllerTestAccess;
    PendingRecognition provider;
    ScreenshotController controller(nullptr, nullptr, &provider);
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 10, 60, 40);
    Access::prepareSelection(controller, fixture(), params);
    auto* overlay = Access::presentSelection(controller);
    require(overlay && overlay->canvas(), "show the canvas before running Auto Filter");
    auto* canvas = overlay->canvas();
    auto& commands = Access::commands(controller);
    ScreenshotAutoFilterController* filter = nullptr;
    {
        const auto blocker = blockExportWorker(controller);
        commands.setCanvasTool(SnowCanvasTool::AutoFilter);
        filter = controller.findChild<ScreenshotAutoFilterController*>();
        require(filter && filter->detecting() && canvas->canvasTool() == SnowCanvasTool::AutoFilter,
                "Auto Filter is scanning before recognition");
        commands.setOcrTool();
        require(visibleRecognitionWindow() && canvas->canvasTool() != SnowCanvasTool::AutoFilter,
                "committing OCR switches off the Auto Filter overlay");
    }
    waitUntil([&] { return !filter->detecting(); }, "finish background detection during OCR");
    require(canvas->autoFilterRegions().has_value() && !filter->flashing(),
            "OCR retains the detection result without flashing it");

    Access::selection(controller).setSelectionRect(QRectF(200, 200, 60, 40));
    commands.setOcrTool();
    require(!visibleRecognitionWindow() && canvas->canvasTool() == SnowCanvasTool::AutoFilter &&
                Access::interaction(controller).activeTool() == ScreenshotActiveTool::AutoFilter,
            "a failed replacement restores Auto Filter on the canvas and in the controller");
}

void captureExportCancelsQueuedAutoFilter() {
    using Access = ScreenshotControllerTestAccess;
    QTemporaryDir directory;
    const snow_shot::storage::ScreenshotSettings settings;
    const QString oldDirectory = settings.imageSaveDirectory();
    const QString oldFileName = settings.autoSaveFilenameFormat();
    const auto oldTasks = settings.exportTasks(ExportTrigger::ScreenshotSave);
    const auto restore = qScopeGuard([&] {
        settings.setImageSaveDirectory(oldDirectory);
        settings.setAutoSaveFilenameFormat(oldFileName);
        settings.setExportTasks(ExportTrigger::ScreenshotSave, oldTasks);
    });
    require(directory.isValid() && settings.setImageSaveDirectory(directory.path()) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("auto-filter-cancel")) &&
                settings.setExportTasks(ExportTrigger::ScreenshotSave, {}),
            "isolate the Quick Save output");

    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    Access::prepareSelection(controller, fixture(), selection);
    require(Access::presentSelection(controller), "show the capture before running Auto Filter");
    auto& commands = Access::commands(controller);
    {
        const auto blocker = blockExportWorker(controller);
        commands.setCanvasTool(SnowCanvasTool::AutoFilter);
        auto* filter = controller.findChild<ScreenshotAutoFilterController*>();
        require(filter && filter->detecting(), "Auto Filter is queued while admission is blocked");
        commands.quickSaveSelection();
        require(!filter->detecting(),
                "capture export cancels the pending detector before teardown");
    }
    waitUntil([&] { return !Access::exportActive(controller); }, "Quick Save completes");
    require(QFileInfo::exists(directory.filePath(QStringLiteral("auto-filter-cancel.png"))),
            "detector cancellation preserves the frozen output");
}

void cancelSaveAsFilePreservesAnnotationTool() {
    using Access = ScreenshotControllerTestAccess;
    using Tool = ScreenshotToolPalette::Tool;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto previousDialog = settings.saveAsFileDialog();
    const auto restore = qScopeGuard([&] { settings.setSaveAsFileDialog(previousDialog); });
    for (const bool system : {false, true}) {
        require(settings.setSaveAsFileDialog(system ? QStringLiteral("system")
                                                    : QStringLiteral("snow_shot")),
                "choose the Save as file dialog");
        ScreenshotController controller;
        ScreenshotSelectionParams selection;
        selection.selection = QRect(10, 12, 80, 50);
        Access::prepareSelection(controller, fixture(), selection);
        auto* overlay = Access::presentSelection(controller);
        auto* palette = Access::toolbar(controller)->palette();
        require(overlay && overlay->canvas() && palette->activateToolShortcut(Tool::Arrow) &&
                    overlay->canvas()->canvasTool() == SnowCanvasTool::Arrow,
                "activate Arrow on the screenshot canvas");

        bool systemOpened = false;
        Access::setManualSaveDialog(controller, [&](const QString&, QString*) {
            systemOpened = true;
            return QString{};
        });
        auto* save = palette->findChild<adqt::widgets::AdButton*>(
            QStringLiteral("screenshotSaveAsFileButton"));
        require(save && save->isEnabled(), "Save as file is available while annotating");
        save->click();
        if (system) {
            require(systemOpened, "cancel the system Save as file dialog");
        } else {
            auto* modal = controller.findChild<adqt::widgets::AdModal*>(
                QStringLiteral("screenshotSaveAsFileModal"));
            require(modal && modal->isOpen(), "open the in-app Save as file dialog");
            modal->reject();
        }
        waitUntil([&] { return !controller.property("saveDialogOpen").toBool(); },
                  "return to the screenshot after canceling Save as file");
        require(palette->activeTool() == Tool::Arrow &&
                    Access::interaction(controller).activeTool() == ScreenshotActiveTool::Arrow &&
                    overlay->canvas()->canvasTool() == SnowCanvasTool::Arrow,
                "canceling Save as file must preserve Arrow on the toolbar and canvas");
    }
}

void captureCancellationReleasesNativeDialogs() {
    using Access = ScreenshotControllerTestAccess;
    ScreenshotPrintService::Completion nativePrint;
    ScreenshotAirDropService::Completion nativeShare;
    int nativeCancels = 0;
    ScreenshotPrintService printing(
        [&](QWidget*, QImage, auto done, ScreenshotPrintService::CancelNative& cancelNative) {
            nativePrint = std::move(done);
            cancelNative = [&] { ++nativeCancels; };
        },
        {}, nullptr);
    ScreenshotAirDropService sharing(
        [&](QWidget*, QString, auto done, ScreenshotAirDropService::CancelNative& cancelNative) {
            nativeShare = std::move(done);
            cancelNative = [&] { ++nativeCancels; };
        },
        nullptr);
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    for (const bool print : {true, false}) {
        for (const bool finishSnapshot : {false, true}) {
            // prepareSelection bypasses startCapture's reset of the session teardown guard.
            ScreenshotController controller;
            controller.setPrintService(&printing);
            controller.setAirDropService(&sharing);
            auto& commands = Access::commands(controller);
            Access::prepareSelection(controller, fixture(), selection);
            require(Access::presentSelection(controller), "show the capture before native export");
            if (print)
                commands.printSelection();
            else
                commands.airDropSelection();
            require(controller.property("saveDialogOpen").toBool(), "native output blocks input");
            if (finishSnapshot)
                waitUntil([&] { return nativePrint || nativeShare; }, "native backend starts");
            const auto expectedCancels = nativeCancels + (finishSnapshot ? 1 : 0);
            controller.mcpCancelCapture();
            require(!controller.property("saveDialogOpen").toBool() &&
                        printing.busy() == (print && finishSnapshot) && !sharing.busy() &&
                        nativeCancels == expectedCancels,
                    "capture cancellation releases input while an active print drains");
            if (nativePrint)
                std::exchange(nativePrint, {})({ScreenshotPrintService::Status::Submitted, {}});
            if (nativeShare)
                std::exchange(nativeShare, {})({ScreenshotAirDropService::Status::Shared, {}});
            waitUntil(
                [&] {
                    const auto activity =
                        snow_shot::runtime::RuntimeActivityTracker::shared().snapshot();
                    return !printing.busy() && activity.activeCount == 0;
                },
                "retired native output drains its snapshot work");
            require(!nativePrint && !nativeShare && !controller.property("saveDialogOpen").toBool(),
                    "retired snapshot and late callbacks do not reopen the native output");
        }
    }
}

void exportTaskClipboardOrder() {
    using Clipboard = ScreenshotClipboardService;
    auto* clipboard = QApplication::clipboard();
    QObject receiver;
    const auto earlier = Clipboard::reservePublication();
    static_cast<void>(Clipboard::deferPublication());
    auto* mime = new QMimeData;
    mime->setText(QStringLiteral("pending copy"));
    bool committed = false;
    require(Clipboard::commitMimeData(clipboard, &receiver, mime, earlier,
                                      [&](ScreenshotClipboardCommitResult result) {
                                          require(result.succeeded() && !result.superseded,
                                                  "a deferred task must not block an earlier copy");
                                          committed = true;
                                      })
                .isValid(),
            "queue a pending explicit copy");
    waitUntil([&] { return committed; }, "an abandoned follow-up leaves the pending copy eligible");

    QTemporaryDir directory;
    const snow_shot::storage::ScreenshotSettings settings;
    require(directory.isValid() && settings.setImageSaveDirectory(directory.path()) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("clipboard-order")) &&
                settings.setExportTasks(ExportTrigger::ScreenshotSave, ExportTask::CopyFile) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPrint, ExportTask::CopyImage),
            "configure copy follow-ups for saves and prints");
    const auto restore = qScopeGuard([&] {
        settings.setExportTasks(ExportTrigger::ScreenshotSave, {});
        settings.setExportTasks(ExportTrigger::ScreenshotPrint, {});
    });

    ScreenshotPrintService::Completion submitPrint;
    ScreenshotPrintService printService(
        [&](QWidget*, QImage, auto completion) { submitPrint = std::move(completion); });
    ScreenshotController controller;
    controller.setPrintService(&printService);
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    auto& commands = ScreenshotControllerTestAccess::commands(controller);
    QImage newerCopy(3, 2, QImage::Format_RGBA8888);
    newerCopy.fill(Qt::magenta);
    newerCopy.setColorSpace(QColorSpace::SRgb);
    const auto copyNewerImage = [clipboard, &newerCopy] {
        require(Clipboard::publishImage(clipboard, newerCopy), "publish a newer explicit copy");
    };
    const auto hasNewerCopy = [&] {
        const auto [image, path] = readScreenshotClipboardOutput();
        return samePixels(image, newerCopy) && path.isEmpty();
    };
    const auto idle = [&] {
        return !ScreenshotControllerTestAccess::exportActive(controller) &&
               snow_shot::runtime::RuntimeActivityTracker::shared().snapshot().activeCount == 0;
    };

    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    commands.quickSaveSelection();
    require(ScreenshotControllerTestAccess::exportActive(controller),
            "the earlier Quick Save is still in progress");
    copyNewerImage();
    waitUntil(idle, "Quick Save and its clipboard follow-up settle");
    require(QFileInfo::exists(directory.filePath(QStringLiteral("clipboard-order.png"))) &&
                hasNewerCopy(),
            "a late Quick Save writes the file and preserves the newer copy");

    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    ScreenshotControllerTestAccess::presentSelection(controller);
    QWidget source;
    source.show();
    QWidget modal(&source, Qt::Dialog);
    modal.setWindowModality(Qt::WindowModal);
    modal.show();
    commands.printSelection();
    waitUntil([&] { return bool(submitPrint); },
              "an unrelated dialog allows the selection to print");
    copyNewerImage();
    std::exchange(submitPrint, {})({ScreenshotPrintService::Status::Submitted, {}});
    waitUntil([&] { return !printService.busy() && idle(); },
              "print and its clipboard follow-up settle");
    require(hasNewerCopy(), "a late print preserves the newer copy");
}

void exportTaskPinsKeepEditableAnnotations() {
    using Access = ScreenshotControllerTestAccess;
    const snow_shot::storage::ScreenshotSettings settings;
    QTemporaryDir directory;
    require(directory.isValid() && settings.setImageSaveDirectory(directory.path()) &&
                settings.setKeepAnnotationsEditableAfterPinningToScreen(true) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, ExportTask::Pin) &&
                settings.setExportTasks(ExportTrigger::ScreenshotSave, ExportTask::Pin),
            "configure editable follow-up pins");
    const auto restore = qScopeGuard([&] {
        settings.setKeepAnnotationsEditableAfterPinningToScreen(false);
        settings.setExportTasks(ExportTrigger::ScreenshotCopy, {});
        settings.setExportTasks(ExportTrigger::ScreenshotSave, {});
    });

    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 90, 55);
    selection.radius = 7;
    selection.shadowWidth = 4;
    const auto image = fixture();
    const auto cropped = ScreenshotResultCompositor::compose(image.copy(selection.selection),
                                                             selection.resultStyle());
    for (bool save : {false, true}) {
        Access::prepareSelection(controller, image, selection);
        auto& runtime = Access::runtime(controller);
        require(runtime.clearDocumentPreservingViewports() &&
                    !runtime.applyAnnotationTransaction(editablePinRectangle(20, 22, Qt::red))
                         .isEmpty() &&
                    !runtime.applyAnnotationTransaction(editablePinRectangle(75, 42, Qt::blue))
                         .isEmpty() &&
                    runtime.undo(),
                "capture has editable annotations with undo and redo history");
        const auto checkpoint = runtime.documentCheckpoint();
        if (save)
            Access::commands(controller).quickSaveSelection();
        else {
            Access::commands(controller).copySelectionToClipboard();
            controller.pinClipboardContentToScreen();
            controller.pinClipboardContentToScreen();
        }
        // Replace the capture before the follow-up can request its background.
        QImage next = image;
        next.fill(Qt::yellow);
        Access::prepareSelection(controller, next, selection);
        require(runtime.clearDocumentPreservingViewports(), "replace the live canvas contents");
        waitUntil(
            [&] {
                const auto pins = visiblePins();
                return pins.size() == 1 && !Access::exportActive(controller) &&
                       !pins.first()->persistenceSnapshot().image.isNull();
            },
            "follow-up pin settles after capture replacement");
        const auto pin = visiblePins().first()->persistenceSnapshot();
        SnowCanvasRuntime imported;
        require(imported.restoreDocumentSession(pin.canvasSession) &&
                    imported.documentCheckpoint() == checkpoint && imported.canUndo() &&
                    imported.canRedo() && samePixels(pin.image, cropped),
                "follow-up pins retain the original clean background and both history stacks");
        closePins();
    }
}

void exportTaskErrorsSurviveCaptureTeardown() {
    using Access = ScreenshotControllerTestAccess;
    auto& language = snow_shot::presentation::LanguageManager::instance();
    language.initialize();
    const auto restoreLanguage =
        qScopeGuard([&] { static_cast<void>(language.setLanguage(QStringLiteral("en_US"))); });
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setExportTasks(ExportTrigger::ScreenshotAirDrop, ExportTask::AutoSave) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("{'}")),
            "force the automatic save to fail after a successful AirDrop");
    const auto restore =
        qScopeGuard([&] { settings.setExportTasks(ExportTrigger::ScreenshotAirDrop, {}); });
    QStringList errors;
    ScreenshotAirDropService airDrop([](QWidget*, QString, auto completion) {
        completion({ScreenshotAirDropService::Status::Shared, {}});
    });
    ScreenshotController controller;
    controller.setAirDropService(&airDrop);
    QObject::connect(&controller, &ScreenshotController::exportTaskFailed, &controller,
                     [&](const QString& error) { errors.append(error); });
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    const auto* detailText = "The screenshot filename format is invalid";
    const auto* summaryText = "Automatic screenshot saving failed: %1";
    QWidget source;
    source.show();
    QWidget modal(&source, Qt::Dialog);
    modal.setWindowModality(Qt::WindowModal);
    modal.show();
    for (const auto& locale : {QStringLiteral("zh_CN"), QStringLiteral("zh_TW")}) {
        require(language.setLanguage(locale), "load the follow-up error locale");
        const auto detail = QCoreApplication::translate("ScreenshotImageFileService", detailText);
        const auto summary = QCoreApplication::translate("ScreenshotExportArtifact", summaryText);
        require(detail != QString::fromLatin1(detailText) &&
                    summary != QString::fromLatin1(summaryText),
                "both the summary and the automatic save detail are translated");
        Access::prepareSelection(controller, fixture(), selection);
        const QPointer<ScreenshotOverlayWindow> overlay = Access::presentSelection(controller);
        require(overlay && overlay->isVisible(), "show the capture before AirDrop");
        Access::commands(controller).airDropSelection();
        waitUntil([&] { return !errors.isEmpty(); }, "report the failed auto-save after AirDrop");
        require((!overlay || !overlay->isVisible()) && errors == QStringList{summary.arg(detail)},
                "a closed capture reports the localized failure once");
        errors.clear();
    }
}

void selectionBackgroundBlurUsesCommittedCapturePreferences() {
    using Access = ScreenshotControllerTestAccess;
    ScreenshotController controller;
    ScreenshotSelectionSettingsStore settings;
    ScreenshotSelectionParams params;
    params.selection = QRect(10, 12, 80, 50);
    Access::prepareSelection(controller, fixture(), params);
    auto& commands = Access::commands(controller);
    auto& interaction = Access::interaction(controller);
    auto& selection = Access::selection(controller);
    commands.previewSelectionBackgroundOpacity(37);
    commands.previewSelectionBackgroundBlur(61);
    commands.setSelectionBackgroundPreviewVisible(true);
    commands.adjustSelectionBackgroundOpacityFromWheel(1);
    commands.setSelectionBackgroundBlurPercent(50);
    require(!interaction.selectionBackgroundPreviewOpacity() &&
                !interaction.selectionBackgroundPreviewBlur() &&
                !interaction.selectionBackgroundPreviewVisible() &&
                selection.backgroundOpacityPercent() == 0 &&
                selection.backgroundBlurPercent() == 0 &&
                settings.backgroundOpacityPercent() == 0 && settings.backgroundBlurPercent() == 0,
            "disabled background commands must ignore previews, wheel input and commits");
    selection.setEffectWidth(2);
    commands.previewSelectionBackgroundBlur(61);
    require(interaction.selectionBackgroundPreviewBlur() == 61 &&
                selection.backgroundBlurPercent() == 0 && settings.backgroundBlurPercent() == 0,
            "a blur preview changes only transient interaction state");
    commands.setSelectionBackgroundBlurPercent(61);
    require(!interaction.selectionBackgroundPreviewBlur() &&
                selection.resultStyle().backgroundBlurPercent == 61 &&
                settings.backgroundBlurPercent() == 61 && selection.backgroundOpacityPercent() == 0,
            "a blur commit updates the result style and preferences at zero opacity");

    commands.adjustSelectionBackgroundBlurFromWheel(2);
    commands.adjustSelectionBackgroundOpacityFromWheel(1);
    require(selection.backgroundBlurPercent() == 80 && settings.backgroundBlurPercent() == 80 &&
                selection.backgroundOpacityPercent() == 10 &&
                settings.backgroundOpacityPercent() == 10,
            "background wheels snap the live selection and store both changes before presentation");
    commands.adjustSelectionBackgroundBlurFromWheel(-1);
    commands.adjustSelectionBackgroundOpacityFromWheel(-1);
    require(selection.backgroundBlurPercent() == 70 && selection.backgroundOpacityPercent() == 0,
            "a second wheel uses the latest selection before the toolbar refreshes");
    commands.previewSelectionBackgroundBlur(84);
    selection.reset();
    interaction.beginCapture();
    Access::restoreSelectionPreferences(controller);
    require(!interaction.selectionBackgroundPreviewBlur() &&
                selection.backgroundBlurPercent() == 70 &&
                selection.backgroundOpacityPercent() == 0,
            "capture initialization restores the committed blur and clears the abandoned preview");
}

void scopedCopyTasksFollowTheCurrentExport() {
    using Access = ScreenshotControllerTestAccess;
    namespace storage = snow_shot::storage;
    auto& appStorage = storage::ApplicationStorage::instance();
    const auto previousPolicy = appStorage.captureHistoryPolicy();
    auto policy = previousPolicy;
    policy.mode = storage::CaptureHistoryMode::Full;
    const storage::ScreenshotSettings settings;
    QTemporaryDir output;
    const auto trigger = ExportTrigger::ScreenshotCopy;
    require(
        output.isValid() && appStorage.requestCaptureHistoryPolicyAsync(policy).get().success &&
            settings.setImageSaveDirectory(output.path()) &&
            settings.setAutoSaveFilenameFormat(QStringLiteral("scrolling")) &&
            settings.setImageFormat(QStringLiteral("png")) &&
            settings.setSelectedExportTaskIds(trigger, {QStringLiteral("auto_save.scrolling"),
                                                        QStringLiteral("pin_to_screen.normal")}),
        "configure distinct scrolling and normal copy tasks");
    const auto restore = qScopeGuard([&] {
        settings.setExportTasks(trigger, {});
        require(appStorage.requestCaptureHistoryPolicyAsync(previousPolicy).get().success,
                "restore the capture history policy after testing scoped copy tasks");
    });

    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    QString recordId;
    {
        ScreenshotController controller;
        Access::prepareSelection(controller, fixture(), selection);
        Access::prepareScrollingSnapshot(controller, scrollingSnapshot(fixture()));
        const auto revision = appStorage.captureHistory().recordsSnapshot().revision;
        Access::commands(controller).copySelectionToClipboard();
        waitUntil(
            [&] {
                return !Access::exportActive(controller) &&
                       appStorage.captureHistory().recordsSnapshot().revision > revision &&
                       QFileInfo::exists(output.filePath(QStringLiteral("scrolling.png")));
            },
            "scrolling copy saves its file and history entry");
        const auto record = appStorage.captureHistory().records().front();
        require(record.scrolling == true && visiblePins().isEmpty(),
                "live scrolling copy skips the normal pin");
        recordId = record.id;
    }

    ScreenshotController editor;
    ScreenshotSelectionParams live;
    live.selection = QRect(1, 1, 10, 10);
    Access::prepareSelection(editor, fixture(), live);
    auto& history = Access::history(editor);
    require(history.navigateToRecord(recordId),
            "open the scrolling record in the screenshot editor");
    waitUntil([&] { return !history.navigationInProgress(); }, "history editor finishes loading");
    require(Access::selection(editor).pixelSelection() == selection.selection,
            "the editor restored the saved selection");
    Access::commands(editor).copySelectionToClipboard();
    waitUntil([&] { return !Access::exportActive(editor) && !visiblePins().isEmpty(); },
              "copying the history entry pins it");
    require(visiblePins().size() == 1 && QDir(output.path()).entryList(QDir::Files).size() == 1,
            "a history editor copy runs the normal pin and skips scrolling auto-save");
    closePins();
}

void directHistoryCursorCanBeToggled() {
    using namespace snow_shot::presentation;
    using Access = ScreenshotControllerTestAccess;
    namespace storage = snow_shot::storage;
    auto& storageService = storage::ApplicationStorage::instance();
    const auto previousPolicy = storageService.captureHistoryPolicy();
    auto policy = previousPolicy;
    policy.mode = storage::CaptureHistoryMode::Full;
    require(storageService.requestCaptureHistoryPolicyAsync(policy).get().success,
            "enable editable direct capture history");
    const auto restore = qScopeGuard([&] {
        require(storageService.requestCaptureHistoryPolicyAsync(previousPolicy).get().success,
                "restore history after the cursor editor test");
    });
    const auto defaults = storage::ScreenshotSettings().cursorScenarios();
    for (const auto target :
         {DirectCaptureTarget::FocusedWindow, DirectCaptureTarget::CurrentMonitor}) {
        DirectCaptureRequest request;
        request.target = target;
        request.requestedAt = QDateTime::currentDateTimeUtc();
        request.historyMode = policy.mode;
        request.cursorVisible = target == DirectCaptureTarget::FocusedWindow;
        DirectCaptureDisplay display;
        display.stableId = QStringLiteral("pin-copy-fixture");
        display.name = display.stableId;
        display.image = fixture();
        display.image.fill(Qt::red);
        display.physicalBounds = display.image.rect();
        display.cursor.pixelRect = QRect(25, 25, 5, 5);
        display.cursor.image = QImage(5, 5, QImage::Format_RGB32);
        display.cursor.image.fill(Qt::blue);
        DirectCaptureFrame frame;
        frame.displays.append(display);
        frame.physicalBounds = target == DirectCaptureTarget::FocusedWindow
                                   ? QRect(10, 10, 60, 50)
                                   : display.physicalBounds;
        frame.image = display.image.copy(frame.physicalBounds);
        const QPoint localCursor =
            display.cursor.pixelRect.center() - frame.physicalBounds.topLeft();
        frame.cursor = display.cursor;
        frame.cursor.pixelRect.translate(-frame.physicalBounds.topLeft());
        const auto saved = storageService.captureHistory()
                               .publish(directCaptureHistoryDraft({request, frame}))
                               .get();
        require(saved.storage.success, "save editable direct capture");
        const auto original = storageService.captureHistory().loadResultImage(saved.record);
        require(original && original->pixelColor(localCursor) ==
                                QColor(request.cursorVisible ? Qt::blue : Qt::red),
                "the standalone history result respects the initial visibility");
        ScreenshotController editor;
        ScreenshotSelectionParams live;
        live.selection = QRect(1, 1, 10, 10);
        Access::prepareSelection(editor, fixture(), live);
        auto& history = Access::history(editor);
        require(history.navigateToRecord(saved.record.id),
                "open a direct screenshot in the editor");
        waitUntil([&] { return !history.navigationInProgress(); }, "restore the direct capture");
        auto& commands = Access::commands(editor);
        require(commands.screenshotCursorAvailable() &&
                    commands.screenshotCursorVisible() == request.cursorVisible &&
                    commands.setScreenshotCursorVisible(!request.cursorVisible) &&
                    commands.screenshotCursorVisible() != request.cursorVisible,
                "the editor can reverse the original direct capture visibility");
        commands.copySelectionToClipboard();
        waitUntil([&] { return !Access::exportActive(editor); }, "copy the edited direct capture");
        const auto copied = readScreenshotClipboardOutput().image;
        require(copied.size() == frame.image.size() &&
                    copied.pixelColor(localCursor) ==
                        QColor(request.cursorVisible ? Qt::red : Qt::blue) &&
                    copied.pixelColor(1, 1) == QColor(Qt::red) &&
                    storage::ScreenshotSettings().cursorScenarios() == defaults,
                "the exported cursor follows the editor toggle without changing defaults");
    }
}

void directCursorScenarios() {
    using namespace snow_shot::presentation;
    const snow_shot::storage::ScreenshotSettings settings;
    const auto previous = settings.cursorScenarios();
    const auto restore = qScopeGuard([&] { settings.setCursorScenarios(previous); });
    DirectCaptureController controller;
    DirectCaptureControllerTestAccess::setFrameAcquirer(
        controller, [](const DirectCaptureRequest& request) {
            DirectCaptureFrame frame;
            frame.image = QImage(12, 10, QImage::Format_RGB32);
            frame.image.fill(Qt::red);
            frame.image.setPixelColor(5, 3, Qt::white);
            frame.physicalBounds = frame.image.rect();
            if (request.targetCursor() == CursorHandling::Composite) {
                frame.image.setPixelColor(5, 3, Qt::blue);
            } else if (request.targetCursor() == CursorHandling::Retain) {
                frame.cursor.pixelRect = QRect(5, 3, 1, 1);
                frame.cursor.image = QImage(1, 1, QImage::Format_ARGB32_Premultiplied);
                frame.cursor.image.fill(Qt::blue);
            }
            return frame;
        });
    for (const auto& selected :
         {QStringLiteral("normal_screenshot"), QStringLiteral("current_monitor"),
          QStringLiteral("focused_window")}) {
        for (const auto& target : {QStringLiteral("current_monitor"), QStringLiteral("monitor"),
                                   QStringLiteral("focused_window")}) {
            for (auto output :
                 {DirectCaptureOutput::Image, DirectCaptureOutput::EditableDocument}) {
                if (target == u"monitor" && output == DirectCaptureOutput::Image)
                    continue;
                require(settings.setCursorScenarios({selected}), "set independent cursor scenario");
                const bool visible =
                    selected == (target == u"monitor" ? QStringLiteral("current_monitor") : target);
                std::optional<ScreenshotCaptureImage> result;
                require(controller.mcpCapture(
                            {{QStringLiteral("target"), target},
                             {QStringLiteral("monitor_id"), QStringLiteral("test")},
                             {QStringLiteral("scale"), 0.5}},
                            output,
                            [&](ScreenshotCaptureImage image, const QJsonObject&,
                                const QString& error) {
                                require(error.isEmpty(), "MCP cursor fixture capture must succeed");
                                result = std::move(image);
                            }),
                        "MCP capture must be admitted");
                require(settings.setCursorScenarios({}),
                        "changing defaults must not alter a pending request");
                waitUntil([&] { return result.has_value(); }, "MCP cursor capture completes");
                require(result->cursorVisible == visible,
                        "the request must freeze the scenario default");
                QImage reference(12, 10, QImage::Format_RGB32);
                reference.fill(Qt::red);
                reference.setPixelColor(5, 3, Qt::white);
                if (output == DirectCaptureOutput::EditableDocument) {
                    require(result->image == reference &&
                                result->cursor.pixelRect == QRect(5, 3, 1, 1) &&
                                result->cursor.image.pixelColor(0, 0) == QColor(Qt::blue),
                            "an editable document keeps the clean source and native patch");
                } else {
                    if (visible)
                        reference.setPixelColor(5, 3, Qt::blue);
                    require(result->cursor.image.isNull() &&
                                result->image == reference.scaled(6, 5, Qt::IgnoreAspectRatio,
                                                                  Qt::SmoothTransformation),
                            "flat output must composite the visible cursor before scaling");
                }
            }
        }
    }
    ScreenshotController editor;
    const auto state = editor.mcpState();
    require(state.contains(QStringLiteral("show_cursor")) &&
                state.contains(QStringLiteral("cursor_available")),
            "screenshot state exposes only current visibility and availability");
}

void repeatCaptureOnlyNeedsNeighboringPixelsForVisibleBackgrounds() {
    using namespace snow_shot::presentation;
    DirectCaptureRequest request;
    request.target = DirectCaptureTarget::PreviousSelection;
    auto& params = request.previousSelection.emplace();
    params.selection = QRect(20, 30, 80, 50);
    params.backgroundOpacityPercent = 80;
    params.backgroundBlurPercent = 70;
    params.borderType = ScreenshotSelectionBorderType::Border;
    params.shadowWidth = 10;
    require(request.canCaptureSelectionOnOneMonitor(),
            "a plain rectangle covers its background even with stored opacity and shadow settings");
    params.borderWidth = 3;
    require(!request.canCaptureSelectionOnOneMonitor(),
            "a visible background behind a border can sample adjacent displays");
    params.backgroundOpacityPercent = 0;
    require(request.canCaptureSelectionOnOneMonitor(),
            "a border alone does not need neighboring pixels");
    request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
    require(!request.canCaptureSelectionOnOneMonitor(), "full history always needs the desktop");
}

void repeatLastCaptureCopiesFreshPixels() {
    using namespace snow_shot::presentation;
    using Access = ScreenshotControllerTestAccess;
    namespace storage = snow_shot::storage;
    auto& app = storage::ApplicationStorage::instance();
    const storage::ScreenshotSettings settings;
    const auto defaultShutterTargets = settings.shutterSoundTargets();
    auto policy = app.captureHistoryPolicy();
    policy.mode = storage::CaptureHistoryMode::Disabled;
    require(app.requestCaptureHistoryPolicyAsync(policy).get().success &&
                settings.setHiDpiImageScaling(QStringLiteral("disabled")) &&
                settings.setCopyImageFileToClipboard(false) &&
                settings.setShutterSoundTargets({QStringLiteral("focused_window")}) &&
                settings.setCursorScenarios({QStringLiteral("focused_window")}) &&
                settings.setSelectedExportTaskIds(
                    ExportTrigger::ScreenshotCopy,
                    {QStringLiteral("pin_to_screen.repeat_last_capture")}),
            "prepare independent repeat capture settings");

    const QPoint origin(-13, -11);
    auto pixels = fixture();
    // Nonuniform samples expose any shift in the downsampled background blur grid.
    for (int y = 0; y < pixels.height(); ++y)
        for (int x = 0; x < pixels.width(); ++x)
            pixels.setPixelColor(x, y, QColor(x % 17 * 15, y % 13 * 19, (x + y) % 29 * 8));
    ScreenshotSelectionParams params;
    params.selection = QRect(30, 22, 60, 40);
    params.region = QRegion(QRect(30, 22, 20, 40)).united(QRect(70, 22, 20, 40));
    params.layoutCompaction = {true, 3};
    params.radius = 4;
    params.shadowWidth = 3;
    params.backgroundOpacityPercent = 85;
    params.backgroundBlurPercent = 80;
    ScreenshotController editor;
    Access::prepareSelection(editor, pixels, params, true);
    Access::commands(editor).copySelectionToClipboard();
    waitUntil([&] { return !Access::exportActive(editor); }, "copy a manual reference selection");
    const auto readCopy = [] {
        ScreenshotTestClipboardMetadata metadata;
        auto image = readScreenshotClipboardOutput(&metadata).image;
        return std::pair{std::move(image), std::move(metadata)};
    };
    const auto [reference, manual] = readCopy();
    require(!reference.isNull() && reference.size() != params.selection.size() &&
                manual.placement && manual.appearance && manual.appearance->borderAppearance &&
                manual.appearance->borderAppearance->hasShadow &&
                manual.appearance->checkerboardEnabled,
            "the manual copy must include placement, compaction, shadow and checkerboard");
    const auto expectedWindow = manual.placement->windowRect.translated(origin);
    const auto checkMetadata = [&](const QImage& image,
                                   const ScreenshotTestClipboardMetadata& metadata) {
        const auto& [placement, appearance] = metadata;
        require(placement && placement->windowRect == expectedWindow &&
                    placement->rasterSize == image.size() && appearance &&
                    appearance->rasterSize == image.size() && appearance->checkerboardEnabled &&
                    appearance->borderAppearance == manual.appearance->borderAppearance,
                "repeat clipboard data must preserve native placement and the compacted outline");
    };

    int sounds = 0;
    DirectCaptureController controller;
    DirectCaptureControllerTestAccess::setShutterSoundPlayer(controller, [&] { ++sounds; });
    QList<ScreenshotClipboardContent> pins;
    QStringList errors;
    controller.setPinPresenter(
        [&](const ScreenshotClipboardContent& content, const QRect&, const ScreenshotPinTarget&) {
            pins.append(content);
            return true;
        });
    QObject::connect(&controller, &DirectCaptureController::operationFailed, &controller,
                     [&](const QString& error, bool) { errors.append(error); });
    const auto repeat = [&](std::optional<ScreenshotSelectionParams> selection) {
        const auto pinCount = pins.size();
        controller.repeatLastCapture(std::move(selection));
        waitUntil([&] { return !controller.blocksApplicationUpdate(); }, "repeat capture finishes");
        require(errors.isEmpty() && pins.size() == pinCount + 1,
                "each repeat must complete without errors and request exactly one pin");
        return readCopy();
    };
    DirectCaptureControllerTestAccess::setFrameAcquirer(
        controller, [pixels, origin](const DirectCaptureRequest& request) {
            require(!QThread::isMainThread() && !request.shutterSoundNotification &&
                        !request.cursorVisible &&
                        request.screenshotType() == storage::ScreenshotType::RepeatLastCapture,
                    "the worker must use repeat settings even for the focused-window fallback");
            DirectCaptureFrame frame;
            if (request.capturesFocusedWindow()) {
                frame.image = QImage(16, 12, QImage::Format_RGB32);
                frame.image.fill(Qt::red);
                frame.physicalBounds = frame.image.rect();
            } else {
                frame.displays.append({pixels, QRect(origin, pixels.size()),
                                       QStringLiteral("fixture"), QStringLiteral("fixture")});
            }
            return frame;
        });
    const auto [fallback, windowMetadata] = repeat(std::nullopt);
    require(fallback.pixelColor(0, 0) == QColor(Qt::red) && !windowMetadata.placement &&
                !windowMetadata.appearance && pins.front().image.size() == QSize(16, 12) &&
                !pins.front().placement && !pins.front().appearance,
            "the window fallback must copy and run the repeat-only pin task");

    params.translate(origin);
    for (const auto mode :
         {storage::CaptureHistoryMode::ResultsOnly, storage::CaptureHistoryMode::Full}) {
        policy.mode = mode;
        require(app.requestCaptureHistoryPolicyAsync(policy).get().success,
                "enable repeat capture history");
        const auto [copied, metadata] = repeat(params);
        require(samePixels(copied, reference) && samePixels(pins.last().image, reference),
                "blurred repeat crops and pins must match the editor at negative origins");
        checkMetadata(copied, metadata);
        const auto records = app.captureHistory().records();
        require(!records.isEmpty() &&
                    records.front().source == storage::CaptureHistorySource::RepeatLastCapture &&
                    records.front().desktopGeometry &&
                    records.front().displays.size() ==
                        (mode == storage::CaptureHistoryMode::Full ? 1 : 0),
                "repeat history must respect retention and keep its own source");
        auto saved = Access::history(editor).latestSelectionParams({pixels.rect(), origin, false});
        require(saved.has_value(), "the next repeat must find the stored source selection");
        saved->translate(origin);
        require(*saved == params, "history must retain the original geometry and effects");
    }

    policy.mode = storage::CaptureHistoryMode::Disabled;
    require(app.requestCaptureHistoryPolicyAsync(policy).get().success &&
                settings.setHiDpiImageScaling(QStringLiteral("200")),
            "scale clipboard output independently of the follow-up pin");
    const auto [scaled, scaledMetadata] = repeat(params);
    checkMetadata(scaled, scaledMetadata);
    require(scaled.size() == screenshotHiDpiImageSize(reference.size(), 0.5),
            "clipboard scaling must change only the exported raster size");
    const auto openLastPin = [&] {
        require(editor.pinDirectCapture(pins.last(), {}), "accept repeat capture pin");
        waitUntil([] { return visiblePins().size() == 1; }, "repeat follow-up pin must open");
        const auto snapshot = visiblePins().first()->persistenceSnapshot();
        closePins();
        return snapshot;
    };
    const auto pin = openLastPin();
    require(samePixels(pin.image, reference) && pin.nativeGeometry == expectedWindow &&
                pin.initialWindowSize == expectedWindow.size() &&
                pin.borderAppearance == manual.appearance->borderAppearance &&
                pin.checkerboardEnabled == true &&
                pin.creationSource == storage::PinnedWindowCreationSource::Screenshot,
            "repeat pins must keep the original raster, placement and composited effects");

    ScreenshotSelectionParams bordered;
    bordered.selection = params.selection;
    bordered.borderType = ScreenshotSelectionBorderType::Border;
    bordered.borderWidth = 3;
    const auto [borderedImage, borderedMetadata] = repeat(bordered);
    const auto borderedPin = openLastPin();
    require(borderedMetadata.appearance &&
                borderedMetadata.appearance->rasterSize == borderedImage.size() &&
                borderedPin.borderAppearance && borderedPin.borderAppearance->hasBorder &&
                borderedPin.borderAppearance == borderedMetadata.appearance->borderAppearance &&
                !borderedPin.showBorder && borderedPin.checkerboardEnabled == false,
            "an already bordered rectangle must suppress the default pin border");

    require(sounds == 0, "selecting only focused window keeps repeat and its fallback silent");
    require(settings.setShutterSoundTargets(defaultShutterTargets) &&
                settings.setHiDpiImageScaling(QStringLiteral("disabled")) &&
                settings.setCursorScenarios({QStringLiteral("repeat_last_capture")}),
            "restore default shutter sounds and enable the repeat cursor independently");
    DirectCaptureControllerTestAccess::setFrameAcquirer(
        controller, [](const DirectCaptureRequest& request) {
            require(request.cursorVisible && request.targetCursor() == CursorHandling::Retain,
                    "the renderer needs clean displays and native cursor patches");
            DirectCaptureFrame frame;
            for (const int x : {-20, 0}) {
                DirectCaptureDisplay display;
                display.logicalBounds = QRect(x, 0, 20, 20);
                display.backingScale = x == 0 ? 2.0 : 1.0;
                display.image = QImage(display.logicalBounds.size() * display.backingScale,
                                       QImage::Format_RGB32);
                display.physicalBounds = QRect(QPoint(x, 0), display.image.size());
                display.image.fill(x == 0 ? Qt::blue : Qt::red);
                if (x == 0) {
                    display.cursor = {QImage(4, 4, QImage::Format_RGB32), QRect(4, 4, 4, 4)};
                    display.cursor.image.fill(Qt::yellow);
                }
                frame.displays.append(display);
            }
            return frame;
        });
    ScreenshotSelectionParams spanning;
    spanning.selection = QRect(-10, 0, 20, 10);
    const auto [mixed, mixedMetadata] = repeat(spanning);
    require(sounds == 1, "repeating the previous selection plays one shutter sound by default");
    require(mixedMetadata.appearance && mixedMetadata.appearance->rasterSize == mixed.size(),
            "the appearance must describe the mixed-DPI output raster");
    require(mixed.size() == QSize(40, 20) && mixed.pixelColor(2, 4) == QColor(Qt::red) &&
                mixed.pixelColor(25, 5) == QColor(Qt::yellow) &&
                mixed.pixelColor(35, 5) == QColor(Qt::blue) && samePixels(mixed, pins.last().image),
            "repeat must capture fresh pixels across display scales and apply the cursor once");
}

void repeatDuringDirectHistoryPublication() {
    using namespace snow_shot::presentation;
    namespace storage = snow_shot::storage;
    auto& app = storage::ApplicationStorage::instance();
    const storage::ScreenshotSettings settings;
    require(
        settings.setHiDpiImageScaling(QStringLiteral("disabled")) &&
            settings.setCopyImageFileToClipboard(false) &&
            settings.setSelectedExportTaskIds(ExportTrigger::ScreenshotCopy,
                                              {QStringLiteral("pin_to_screen.current_monitor")}),
        "run a follow-up task immediately after the monitor copy");

    const QRect monitor(-80, -20, 160, 100);
    const QRect window(-60, 10, 30, 40);
    CapturedDisplayModel screen;
    screen.active = true;
    screen.stableId = QStringLiteral("monitor");
    screen.physicalRect = screen.logicalRect = monitor;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(std::move(screen));
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotController editor;
    auto& history = ScreenshotControllerTestAccess::history(editor);
    DirectCaptureController controller;
    DirectCaptureControllerTestAccess::setShutterSoundPlayer(controller, [] {});
    const auto capture = [monitor, window](const DirectCaptureRequest& request) {
        DirectCaptureFrame frame;
        QImage pixels(monitor.size(), QImage::Format_RGB32);
        pixels.fill(request.previousSelection ? Qt::blue : Qt::green);
        frame.displays.append(
            {pixels, monitor, QStringLiteral("monitor"), QStringLiteral("Monitor")});
        frame.physicalBounds = request.capturesFocusedWindow() ? window : monitor;
        frame.image = pixels.copy(frame.physicalBounds.translated(-monitor.topLeft()));
        return frame;
    };
    DirectCaptureControllerTestAccess::setFrameAcquirer(controller, capture);
    const auto repeatSelection = [&] {
        return history.selectionForRepeatCapture(displays, geometry,
                                                 controller.pendingHistoryRecord());
    };
    QString pendingId;
    controller.setPinPresenter(
        [&](const ScreenshotClipboardContent&, const QRect&, const ScreenshotPinTarget&) {
            // Pin runs after clipboard success and before the history write starts.
            // Dispatch Repeat here so this test never depends on worker speed.
            const auto pending = controller.pendingHistoryRecord();
            require(pending && pendingId.isEmpty() && app.captureHistory().records().size() == 1,
                    "the confirmed monitor copy must still be pending");
            pendingId = pending->id;
            controller.repeatLastCapture(repeatSelection());
            return true;
        });
    for (const auto mode :
         {storage::CaptureHistoryMode::Full, storage::CaptureHistoryMode::ResultsOnly}) {
        auto policy = app.captureHistoryPolicy();
        policy.mode = mode;
        require(app.requestCaptureHistoryPolicyAsync(policy).get().success &&
                    app.captureHistory().requestClear().get().success,
                "isolate direct capture history");
        DirectCaptureRequest older;
        older.target = DirectCaptureTarget::FocusedWindow;
        older.historyMode = mode;
        older.requestedAt = QDateTime::currentDateTimeUtc().addSecs(-60);
        auto draft = directCaptureHistoryDraft({older, capture(older)});
        require(app.captureHistory().publish(std::move(draft)).get().storage.success,
                "seed a smaller, older focused window");
        const auto before = repeatSelection();
        require(before && before->selection == window, "repeat must initially target the window");
        pendingId.clear();
        controller.captureCurrentMonitor();
        waitUntil([&] { return !controller.blocksApplicationUpdate(); },
                  "finish monitor and queued repeat");
        const auto copied = readScreenshotClipboardOutput().image;
        require(copied.size() == monitor.size() && copied.pixelColor(0, 0) == QColor(Qt::blue),
                "Repeat must capture fresh monitor pixels while the monitor write is pending");
        const auto records = app.captureHistory().records();
        const auto after = repeatSelection();
        const auto published = [&](const auto& record) {
            return record.id == pendingId &&
                   record.source == storage::CaptureHistorySource::CurrentMonitor;
        };
        require(after && after->selection == monitor && !controller.pendingHistoryRecord() &&
                    records.size() == 3 && std::any_of(records.cbegin(), records.cend(), published),
                "the saved monitor record must replace the pending copy on publication");
    }
}

void scopedDirectCopyTasksFollowTheTarget() {
    using namespace snow_shot::presentation;
    namespace storage = snow_shot::storage;
    auto& appStorage = storage::ApplicationStorage::instance();
    const auto previousPolicy = appStorage.captureHistoryPolicy();
    auto policy = previousPolicy;
    policy.mode = storage::CaptureHistoryMode::Disabled;
    const storage::ScreenshotSettings settings;
    const auto trigger = ExportTrigger::ScreenshotCopy;
    const auto previousTasks = settings.selectedExportTaskIds(trigger);
    const auto previousDirectory = settings.imageSaveDirectory();
    const auto previousFilename = settings.autoSaveFilenameFormat();
    const auto previousFormat = settings.imageFormat();
    const auto previousCopyFile = settings.copyImageFileToClipboard();
    const auto previousShutter = settings.shutterSoundTargets();
    const auto previousCursor = settings.cursorScenarios();
    const auto restore = qScopeGuard([&] {
        settings.setCursorScenarios(previousCursor);
        settings.setSelectedExportTaskIds(trigger, previousTasks);
        settings.setImageSaveDirectory(previousDirectory);
        settings.setAutoSaveFilenameFormat(previousFilename);
        settings.setImageFormat(previousFormat);
        settings.setCopyImageFileToClipboard(previousCopyFile);
        settings.setShutterSoundTargets(previousShutter);
        require(appStorage.requestCaptureHistoryPolicyAsync(previousPolicy).get().success,
                "restore the capture history policy after testing scoped direct copy tasks");
    });
    QTemporaryDir output;
    require(output.isValid() && appStorage.requestCaptureHistoryPolicyAsync(policy).get().success &&
                settings.setImageSaveDirectory(output.path()) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("direct-monitor")) &&
                settings.setCursorScenarios({QStringLiteral("focused_window")}) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                settings.setCopyImageFileToClipboard(false) &&
                settings.setShutterSoundTargets({QStringLiteral("focused_window")}) &&
                settings.setSelectedExportTaskIds(trigger,
                                                  {QStringLiteral("pin_to_screen.focused_window"),
                                                   QStringLiteral("auto_save.current_monitor")}),
            "configure independent direct capture tasks");

    int sounds = 0;
    DirectCaptureController controller;
    DirectCaptureControllerTestAccess::setShutterSoundPlayer(controller, [&] { ++sounds; });
    DirectCaptureControllerTestAccess::setFrameAcquirer(
        controller, [](const DirectCaptureRequest& request) {
            require(!QThread::isMainThread() && request.apiMode == capture::ScreenshotApiMode::Auto,
                    "the default API preference must reach acquisition unresolved on its worker");
            DirectCaptureFrame frame;
            require(request.cursorVisible == (request.fullHistory() ||
                                              request.target == DirectCaptureTarget::FocusedWindow),
                    "manual direct captures must use their own scenario");
            frame.image = QImage(9, 7, QImage::Format_RGBA8888);
            frame.image.fill(request.cursorVisible ? Qt::red : Qt::blue);
            frame.physicalBounds = QRect(QPoint(), frame.image.size());
            frame.logicalBounds = frame.physicalBounds;
            if (request.fullHistory()) {
                frame.cursor = {QImage(1, 1, frame.image.format()), QRect(0, 0, 1, 1)};
                // Native replacement of red by a half-opacity blue cursor.
                frame.cursor.image.fill(QColor(127, 0, 128));
                DirectCaptureDisplay display;
                display.stableId = display.name = QStringLiteral("monitor");
                display.image = frame.image;
                display.physicalBounds = display.logicalBounds = frame.physicalBounds;
                display.cursor = frame.cursor;
                frame.displays.append(display);
            }
            return frame;
        });
    QList<QColor> pins;
    QStringList errors;
    controller.setPinPresenter(
        [&](const ScreenshotClipboardContent& content, const QRect&, const ScreenshotPinTarget&) {
            pins.append(content.image.pixelColor(0, 0));
            return true;
        });
    QObject::connect(&controller, &DirectCaptureController::operationFailed, &controller,
                     [&](const QString& error, bool) { errors.append(error); });

    controller.captureFocusedWindow();
    require(sounds == 1, "focused window capture plays its selected shutter sound immediately");
    waitUntil([&] { return !controller.blocksApplicationUpdate(); },
              "focused window copy finishes");
    require(errors.isEmpty() && pins == QList<QColor>{Qt::red} &&
                readScreenshotClipboardOutput().image.pixelColor(0, 0) == QColor(Qt::red),
            "focused window capture copies and pins the red frame");

    const auto path = output.filePath(QStringLiteral("direct-monitor.png"));
    controller.captureCurrentMonitor();
    require(sounds == 1,
            "current monitor capture stays silent when only focused window is selected");
    waitUntil([&] { return !controller.blocksApplicationUpdate() && QFileInfo::exists(path); },
              "current monitor copy finishes and auto-saves");
    require(errors.isEmpty() && pins == QList<QColor>{Qt::red} &&
                readScreenshotClipboardOutput().image.pixelColor(0, 0) == QColor(Qt::blue) &&
                QImage(path).pixelColor(0, 0) == QColor(Qt::blue) &&
                QDir(output.path()).entryList(QDir::Files).size() == 1,
            "current monitor capture copies and saves the blue frame");

    policy.mode = storage::CaptureHistoryMode::Full;
    require(appStorage.requestCaptureHistoryPolicyAsync(policy).get().success &&
                settings.setShutterSoundTargets({QStringLiteral("current_monitor")}) &&
                settings.setCursorScenarios({QStringLiteral("current_monitor")}),
            "enable full history, a visible monitor cursor and monitor shutter sound");
    const QColor blended(127, 0, 128);
    for (const bool pin : {false, true}) {
        require(settings.setSelectedExportTaskIds(
                    trigger, pin ? QStringList{QStringLiteral("pin_to_screen.current_monitor")}
                                 : QStringList{}),
                "configure monitor pinning");
        const int previousSounds = sounds;
        controller.captureCurrentMonitor();
        require(sounds == previousSounds + 1,
                "selecting current monitor enables its shutter sound");
        waitUntil([&] { return !controller.blocksApplicationUpdate(); },
                  "monitor history finishes");
        auto& history = appStorage.captureHistory();
        const auto records = history.records();
        require(!records.isEmpty(), "monitor history must be published");
        const auto result = history.loadResultImage(records.front());
        const auto clean = history.load(records.front());
        require(result && result->pixelColor(0, 0) == blended && clean &&
                    clean->displayImages.size() == 1 &&
                    clean->displayImages.front().pixelColor(0, 0) == QColor(Qt::red),
                "the stored PNG includes the cursor and the editable display stays clean");
        require(
            errors.isEmpty() && readScreenshotClipboardOutput().image.pixelColor(0, 0) == blended &&
                pins.size() == (pin ? 2 : 1) && (!pin || pins.last() == blended),
            "row export, pinned images and history must apply a translucent cursor exactly once");
    }
}

void userExportTasks() {
    namespace storage = snow_shot::storage;
    QTemporaryDir directory;
    cloud_upload_tests::S3Server server;
    server.hold = true;
    const auto profile = cloud_upload_tests::configuration(server.url());
    const storage::ScreenshotSettings settings;
    require(directory.isValid() &&
                storage::CloudUploadConfigurationSettings().setSettings({{profile}, profile.id}) &&
                settings.setSelectedExportTaskIds(ExportTrigger::ScreenshotSave,
                                                  {QStringLiteral("copy_file.normal"),
                                                   QStringLiteral("pin_to_screen"),
                                                   QStringLiteral("pin_to_screen.normal"),
                                                   QStringLiteral("upload_to_cloud.normal")}) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPin, ExportTask::AutoSave) &&
                settings.setExportTasks(ExportTrigger::ScreenshotCopy, ExportTask::AutoSave) &&
                settings.setExportTasks(ExportTrigger::ScreenshotUpload, ExportTask::AutoSave) &&
                settings.setImageSaveDirectory(directory.path()) &&
                settings.setHiDpiImageScaling(QStringLiteral("200")) &&
                settings.setImageFormat(QStringLiteral("jpeg")) && settings.setImageQuality(38) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("saved-view")) &&
                settings.setCopyImageFileToClipboard(true),
            "configure three independent post-save tasks");
    auto& appStorage = storage::ApplicationStorage::instance();
    auto policy = appStorage.captureHistory().policy();
    policy.mode = snow_shot::storage::CaptureHistoryMode::Disabled;
    require(appStorage.requestCaptureHistoryPolicy(policy), "isolate disk outputs");
    ScreenshotController controller;
    ScreenshotSelectionParams selection;
    selection.selection = QRect(10, 12, 80, 50);
    const auto image = fixture();
    ScreenshotControllerTestAccess::prepareSelection(controller, image, selection);
    ScreenshotControllerTestAccess::commands(controller).quickSaveSelection();
    waitUntil([&] { return !ScreenshotControllerTestAccess::exportActive(controller); },
              "primary save completes");
    ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
    const auto copiedFilePath = [] {
        // File-only copies use the Qt clipboard with the offscreen platform plugin.
        const auto* mime = QApplication::clipboard()->mimeData();
        return mime && !mime->hasImage() && mime->urls().size() == 1
                   ? mime->urls().front().toLocalFile()
                   : QString{};
    };
    waitUntil(
        [&] {
            return server.count == 1 && visiblePins().size() == 1 && !copiedFilePath().isEmpty();
        },
        "all selected follow-up tasks complete across a new capture");
    const auto path = copiedFilePath();
    QFile saved(path);
    require(
        saved.open(QIODevice::ReadOnly) && saved.readAll() == server.body &&
            QFileInfo(path).absolutePath() == directory.path() &&
            QImage(path).size() == QSize(40, 25) &&
            server.headers.toLower().contains("content-type: image/jpeg"),
        "Copy file publishes only the new export and the server receives its exact resized JPEG");
    require(editablePinImage(*visiblePins().first()).size() == selection.selection.size(),
            "the post-save pin keeps native resolution");
    for (auto* socket : server.server.findChildren<QTcpSocket*>()) {
        require(socket->state() == QAbstractSocket::ConnectedState,
                "new capture preserves pending background upload");
        socket->write("HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        socket->disconnectFromHost();
    }
    waitUntil([&] { return !controller.findChild<ScreenshotCloudUploadJob*>(); },
              "background upload completes");
    require(copiedFilePath() == path && QDir(directory.path()).entryList(QDir::Files).size() == 1,
            "background uploads preserve the clipboard and follow-up pins and uploads never run "
            "another row");
    closePins();
    controller.mcpCopySelectionToClipboard();
    waitUntil([&] { return !ScreenshotControllerTestAccess::exportActive(controller); },
              "automation copy completes");
    require(QDir(directory.path()).entryList(QDir::Files).size() == 1,
            "automation exports skip user-defined follow-ups");
}

} // namespace

#ifdef Q_OS_MACOS
namespace {
void screenshotSessionFocusRouting() {
    using namespace snow_shot::platform::macos;
    struct Background final : ScreenshotBackgroundWindow {
        Background(ScreenshotController& controller, int& suppressions, int& restorations)
            : controller(controller), suppressions(suppressions), restorations(restorations) {}
        void suppress() override {
            ++suppressions;
        }
        void restoreBehind() override {
            require(controller.captureAvailable(), "background must follow presentation teardown");
            ++restorations;
        }
        ScreenshotController& controller;
        int& suppressions;
        int& restorations;
    };
    struct Target final : ScreenshotFocusTarget {
        Target(ScreenshotController& controller, int& restores, int& live)
            : controller(controller), restores(restores), live(live) {
            ++this->live;
        }
        ~Target() override {
            --live;
        }
        bool canRestore() const override {
            return true;
        }
        bool isExternalApplication() const override {
            return true;
        }
        void restore() override {
            require(controller.captureAvailable(), "focus must return only after session teardown");
            ++restores;
        }
        ScreenshotController& controller;
        int& restores;
        int& live;
    };
    QTemporaryDir output;
    require(output.isValid(), "focus routing needs isolated output storage");
    const snow_shot::storage::ScreenshotSettings settings;
    require(settings.setImageSaveDirectory(output.path()) &&
                settings.setLastManualSaveDirectory(output.path()) &&
                settings.setSaveAsFileDialog(QStringLiteral("system")) &&
                settings.setShowSaveResult(false) &&
                settings.setExportTasks(ExportTrigger::ScreenshotPin, {}),
            "focus routing must isolate save and pin settings");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    for (int action = 0; action < 8; ++action) {
        int restores = 0;
        int live = 0;
        int suppressions = 0;
        int backgroundRestores = 0;
        {
            ScreenshotController controller;
            ScreenshotSelectionParams selection;
            selection.selection = QRect(0, 0, 100, 60);
            ScreenshotControllerTestAccess::prepareSelection(controller, fixture(), selection);
            ScreenshotControllerTestAccess::installSessionFocus(
                controller, [&] { return std::make_unique<Target>(controller, restores, live); },
                std::make_unique<ScreenshotBackgroundWindowGuard>(
                    ScreenshotBackgroundWindowGuard::Ports{[&] {
                                                               return std::make_unique<Background>(
                                                                   controller, suppressions,
                                                                   backgroundRestores);
                                                           },
                                                           [] { return true; }}));
            auto* overlay = ScreenshotControllerTestAccess::presentSelection(controller);
            // Exercise the actual overlay's frozen/live-desktop transitions without
            // acquiring frames or requiring Screen Recording permission offscreen.
            for (bool scrolling : {true, false, true, false}) {
                overlay->setScrollingCaptureMode(scrolling);
                QCoreApplication::processEvents();
                require(suppressions == 1 && backgroundRestores == 0,
                        "scrolling and return to editing must retain background suppression");
            }
            auto& commands = ScreenshotControllerTestAccess::commands(controller);
            if (action == 0) {
                ScreenshotControllerTestAccess::prepareScrollingSnapshot(
                    controller, scrollingSnapshot(fixture()));
                commands.setScrollingScreenshotAutoScroll(false);
                commands.setMoveTool();
                QCoreApplication::processEvents();
                require(suppressions == 1 && backgroundRestores == 0 &&
                            !controller.captureAvailable(),
                        "stopping the scrolling controller must retain the capture's lease");
            }
            switch (action) {
            case 0:
                controller.mcpCancelCapture();
                controller.mcpCancelCapture();
                break;
            case 1:
                ScreenshotControllerTestAccess::commands(controller).copySelectionToClipboard();
                break;
            case 2:
                commands.quickSaveSelection();
                break;
            case 3:
            case 4: {
                bool dialogHandled = false;
                QTimer closeDialog;
                closeDialog.setInterval(10);
                QObject::connect(&closeDialog, &QTimer::timeout, &controller, [&] {
                    for (auto* widget : QApplication::topLevelWidgets()) {
                        auto* dialog = qobject_cast<QFileDialog*>(widget);
                        if (!dialog || !dialog->isVisible())
                            continue;
                        closeDialog.stop();
                        dialogHandled = true;
                        if (action == 3) {
                            dialog->selectFile(output.filePath(QStringLiteral("manual.png")));
                            QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
                        } else {
                            dialog->reject();
                        }
                        return;
                    }
                });
                closeDialog.start();
                commands.saveSelectionToFile();
                require(dialogHandled, "manual save must exercise the real file dialog");
                if (action == 4) {
                    QCoreApplication::processEvents();
                    require(restores == 0 && live == 1 && !controller.captureAvailable(),
                            "cancelling Save must retain the session and its original target");
                    controller.mcpCancelCapture();
                }
                break;
            }
            case 5:
                ScreenshotControllerTestAccess::commands(controller).pinSelectionToScreen();
                break;
            case 6:
                commands.startScreenRecording();
                break;
            case 7:
                break; // Destruction of an active session must not reactivate another app.
            }
            if (action < 7) {
                waitUntil([&] { return live == 0; },
                          "terminal action must release its focus target");
                require(restores == (action < 5 ? 1 : 0),
                        "copy/save/cancel restore focus; pin/recording preserve destination focus");
                waitUntil([&] { return !ScreenshotControllerTestAccess::exportActive(controller); },
                          "focus fixture export must settle");
                QCoreApplication::processEvents();
                require(restores == (action < 5 ? 1 : 0),
                        "late export completion must not restore focus again");
                require(backgroundRestores == 1,
                        "all terminal actions must restore background visibility once");
            }
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
        require(live == 0 && (action != 7 || restores == 0),
                "shutdown must discard the target and pending restoration");
        require(action != 7 || backgroundRestores == 0,
                "shutdown must release the lease without showing the main window");
        closePins();
    }
}
} // namespace
#endif

int runScreenshotControllerClipboardTests(int argc, char** argv) {
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    QApplication::setQuitOnLastWindowClosed(false);
    adqt::widgets::initializePlatformCompatibility(application);
    QTemporaryDir directory;
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    snow_shot::storage::StorageInitializationOptions options{directory.path(), directory.path(),
                                                             60000};
    options.isolateAuxiliaryStorage = true;
    require(directory.isValid() && storage.initialize(options).success,
            "clipboard controller tests need isolated storage");
    const snow_shot::storage::PinToScreenSettings settings;
    require(settings.setAutomaticTextRecognition(false) &&
                settings.setDuplicateContentAction(QStringLiteral("repeat_action")) &&
                settings.setShowBorderByDefault(true) && settings.setShowShadowByDefault(false),
            "clipboard controller settings must be isolated and deterministic");
    static_cast<void>(snow_shot::presentation::styles::ThemeManager::instance());
    if (application.arguments().contains(QStringLiteral("--repeat-last-capture-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        repeatCaptureOnlyNeedsNeighboringPixelsForVisibleBackgrounds();
        repeatLastCaptureCopiesFreshPixels();
        repeatDuringDirectHistoryPublication();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--direct-cursor-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        directCursorScenarios();
        directHistoryCursorCanBeToggled();
        scopedDirectCopyTasksFollowTheTarget();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--shutter-sound-export-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        screenshotShutterSoundTiming();
        const auto shutter = enableExportShutterSound();
        immediateScreenshotExportShutterSound(directory.path());
        saveAsShutterSound(directory.path());
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--open-with-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        openWithOutlivesItsSource();
        screenshotOpenInAnotherApp();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--image-editing-handoff-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        scrollingMcpExportCompletesWhenMaterializationIsRejected();
        screenshotImageEditingHandoffPreservesNewerCaptureActions();
        screenshotImageEditingHandoff();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--scrolling-snapshot-failure-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        scrollingSnapshotFailuresDuringCapture();
        rejectedScrollingSavePreservesPendingSnapshot();
        rejectedQuickSavePreservesStack(directory.path());
        scrollingSnapshotFailuresAfterCapture(directory.path());
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--large-scrolling-export-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        historyRejectsOversizedResultBeforeEncoding();
        largeScrollingCaptureOnlyOffersSaveAsFile();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(
            QStringLiteral("--selection-background-preferences-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        selectionBackgroundBlurUsesCommittedCapturePreferences();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--global-mouse-release-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        earlyGlobalReleaseUsesCapturedPixelsBeforeShowing();
        globalReleaseUsesModifiersPressedSinceTheLastMovement();
        globalDragAdoptsHeldKeypadShortcutOnFocus();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--pending-copy-pin-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        pendingPinFollowsOnePublication();
        copyTasksResolveOnePin();
        pinPersistenceSharesCopyEncoding();
        rejectedAutomaticPinKeepsReservation();
        for (const auto result : {DeferredPinResult::Accepted, DeferredPinResult::Rejected,
                                  DeferredPinResult::InlineRejection,
                                  DeferredPinResult::LoadRejected, DeferredPinResult::LoadFailed,
                                  DeferredPinResult::Deleted, DeferredPinResult::ShortcutCancelled})
            hiddenAutomaticPinDuringLoad(result);
        for (const auto event : {PendingPinEvent::SwitchGroup, PendingPinEvent::DeleteGroup,
                                 PendingPinEvent::PinAfterGroupDeletion, PendingPinEvent::HideAll,
                                 PendingPinEvent::Drop, PendingPinEvent::ClipboardNotification,
                                 PendingPinEvent::Duplicate})
            pinWhileCopyIsBlocked(event);
        for (const auto event : {PendingPinEvent::SwitchGroup, PendingPinEvent::DeleteGroup,
                                 PendingPinEvent::PinAfterGroupDeletion, PendingPinEvent::HideAll,
                                 PendingPinEvent::Duplicate})
            pinWhileCopyIsBlocked(event, /*automatic=*/true);
        pinDuringScreenshotCopy(false);
        pinDuringScreenshotCopy(true);
        supersededCopyDiscardsPin();
        abandonedSelectionCopiesReleasePin();
        pinDuringDirectCopy();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--export-tasks"))) {
        captureExportCancelsQueuedAutoFilter();
        cancelSaveAsFilePreservesAnnotationTool();
        captureCancellationReleasesNativeDialogs();
        exportTaskClipboardOrder();
        exportTaskPinsKeepEditableAnnotations();
        exportTaskErrorsSurviveCaptureTeardown();
        scopedCopyTasksFollowTheCurrentExport();
        scopedDirectCopyTasksFollowTheTarget();
        userExportTasks();
        storage.shutdown();
        return EXIT_SUCCESS;
    }
    const bool resultCopy =
        application.arguments().contains(QStringLiteral("--recognition-result-copy-only"));
    if (resultCopy ||
        application.arguments().contains(QStringLiteral("--ocr-copy-shortcut-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        require(snow_shot::storage::ScreenshotSettings().setAutoRecognizeQrCode(false),
                "OCR copy coverage uses only the seeded text recognition result");
#endif
        if (resultCopy) {
            failedWriteAfterClipboardClearReportsError();
            captureResultCopyEntryPoints();
            ocrGpuCrashWarning();
            backgroundRecognitionMessages();
#if !SNOW_SHOT_EDITION_MINI
            backgroundToolMessages();
            cachedRecognitionCopies();
#endif
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
            delayedMarkdownConversionMessage();
            streamingConversionCopies();
#endif
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
            captureDocumentCopyDetaches();
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
            copyOriginalLayoutBeforeOcrCompletes(/*deadlineDuringOcr=*/true);
            copyOriginalLayoutBeforeOcrCompletes(/*deadlineDuringOcr=*/false);
            copyOriginalLayoutBeforeOcrCompletes(/*deadlineDuringOcr=*/true,
                                                 /*failTranslation=*/true);
            captureTranslationImageCopyDetaches();
#ifdef Q_OS_WIN
            captureTranslationImageCopyDetaches(/*clipboardBusy=*/true);
#endif
#endif
        } else {
            copyReusesOcrAfterReturningToSelection();
            localOcrCopyShortcut();
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
            localTranslationCopyShortcut();
            for (const auto scenario :
                 {TranslationCopyScenario::ClipboardChange,
                  TranslationCopyScenario::PreviewSelection,
                  TranslationCopyScenario::PreviewThenMove,
                  TranslationCopyScenario::KeyboardSelection,
                  TranslationCopyScenario::ToolbarSelection, TranslationCopyScenario::Streaming})
                copyDuringOverlayTranslation(scenario);
#endif
        }
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--silent-execution-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        const snow_shot::storage::SilentExecutionSettings silent;
        require(silent.scenarios().isEmpty() && silent.minimalMode() &&
                    silent.excludedActions().isEmpty(),
                "silent execution defaults to no scenarios or exclusions and minimal mode on");
        silentExecutionPolicy();
        silentOcrCapturePresentation();
        shortcutReportsAcquisitionFailure();
        ocrCopyReportsStartupFailure();
        silentOcrPreservesOversizedSelection();
        if constexpr (snow_shot::app::edition::isMini) {
            const snow_shot::storage::ScreenshotToolbarSettings toolbar;
            constexpr auto kind = snow_shot::storage::ScreenshotToolbarLayoutKind::ActionTools;
            const auto layout = snow_shot::presentation::toolbar_layout::moveItemToPosition(
                toolbar.layout(kind), kind, QStringLiteral("text-recognition"), 0);
            require(toolbar.setLayout(kind, layout), "enable Mini's optional OCR toolbar button");
        }
        silentOcrToolbarAcrossCaptures();
        rejectedOcrClosesCapture();
        silentRecognition();
        recognitionCopyIgnoresSilentSettings();
        QTemporaryDir output;
        require(output.isValid(), "create the quick-save directory");
        saveLaunchSelectsStackEntry();
        cancelShortcutSelectsStackOnlyAfterConfirmation();
        silentImageExports(output.path());
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        silentRecognitionQuickSave(output.path());
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        silentTranslationFailureReportsProviderError();
#endif
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--ocr-copy-workflows-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        require(snow_shot::storage::ScreenshotSettings().setAutoRecognizeQrCode(false),
                "Quick OCR coverage isolates the text recognition command");
#endif
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        stackedOcrAcrossCaptures();
#endif
        directOcrDoesNotPrepareEditingUi();
        recognitionUsesRectangularSelection();
        pinsOnlyReuseMatchingRecognition();
        recognitionWindowShowCanSupersedeActivation();
        cancellationDuringRecognitionTeardownWins();
        queuedRecognitionDuringTeardownRestartsOcr();
        recognitionHidesPendingAutoFilter();
        failedRecognitionAfterScrollingRestoresMove();
        failedRecognitionRestoresToolbar();
        oversizedQuickOcrReportsPixelLimit(directory.path());
        copyAfterRecognitionCheckbox();
        copyAndEndWorkflowsSkipTextDisplay(directory.path());
        automaticCopyWaitsForFormattingWithoutShowingText();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--selection-priority-only"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        clipboardPinPrefersActiveScreenshotSelection();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--system-notification-window-tests"))) {
        using namespace snow_shot::presentation;
        using Status = snow_shot::platform::SystemNotificationResult::Status;
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        LanguageManager::instance().initialize();
        styles::ThemeManager::instance().initialize(application);
        snow_shot::app::ApplicationController controller(application);
        auto* tray = controller.findChild<SystemTrayController*>();
        require(tray, "the application owns a tray notification controller");

        const auto findMainWindow = []() -> MainWindow* {
            for (auto* widget : QApplication::topLevelWidgets()) {
                if (auto* window = qobject_cast<MainWindow*>(widget))
                    return window;
            }
            return nullptr;
        };
        const auto reportDelivery = [&] {
            const snow_shot::platform::SystemNotificationRequest request{
                QStringLiteral("Recording export completed"), QStringLiteral("fixture.mp4")};
            for (auto status : {Status::Unavailable, Status::Denied, Status::Failed})
                emit tray->notificationDeliveryFinished(request, {status, {}});
            QCoreApplication::processEvents();
        };

        reportDelivery();
        require(!findMainWindow(), "rejected notifications must not create the main window");
        controller.showMainWindow();
        auto* window = findMainWindow();
        require(window && window->isVisible(), "the main window opens on request");
        window->hide();
        reportDelivery();
        require(!window->isVisible(), "rejected notifications must not show the hidden window");

        controller.showMainWindow();
        int activations = 0;
        QObject::connect(window, &MainWindow::aboutToShowAndActivate, &controller,
                         [&] { ++activations; });
        const auto messages = window->findChildren<adqt::widgets::AdMessageHandle*>().size();
        reportDelivery();
        require(activations == 0, "rejected notifications must not activate the visible window");
        require(window->findChildren<adqt::widgets::AdMessageHandle*>().size() == messages,
                "rejected notifications must not show messages in the visible window");
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--stitching-image-editing-only"))) {
        using namespace snow_shot::presentation;
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        require(storage.configuration().setValues({{QStringLiteral("mcp/enabled"), false},
                                                   {QStringLiteral("tray/enabled"), false}}),
                "isolate the application stitching smoke test");
        LanguageManager::instance().initialize();
        styles::ThemeManager::instance().initialize(application);
        snow_shot::app::ApplicationController controller(application);
        controller.showMainWindow();
        MainWindow* mainWindow = nullptr;
        for (auto* widget : QApplication::topLevelWidgets()) {
            if (auto* window = qobject_cast<MainWindow*>(widget))
                mainWindow = window;
        }
        require(mainWindow, "the app exposes the history stitching entry point");
        mainWindow->screenshotHistoryStitchImagesRequested({});
        auto* stitching = controller.findChild<ImageStitchingWindowCoordinator*>();
        require(stitching && stitching->window(), "the app presents the stitching window");
        auto* window = stitching->window();
        auto stitchingSettings = window->document()->settings();
        stitchingSettings.background = Qt::transparent;
        window->document()->setSettings(stitchingSettings);
        const auto source = fixture();
        const auto id = window->document()->append(source, QStringLiteral("fixture"));
        auto* edit = window->modal()->footerWidget()->findChild<QPushButton*>(
            QStringLiteral("collageImageEditing"));
        require(id && edit && edit->isEnabled(), "a static result enables the editing action");
        edit->click();

        auto* editing = controller.findChild<ImageEditingWindowCoordinator*>();
        require(editing && editing->windows().size() == 1 && editing->windows().first(),
                "the app creates an independent editor on click");
        auto* editor = editing->windows().first().data();
        waitUntil([&] { return !editor->loading(); }, "the app editor loads the stitching result");
        require(editor->modal()->isOpen() && editor->document()->image() == source,
                "the result is loaded as the visible editor document");
        require(window->modal()->isOpen() && window->document()->rotate(id, true) &&
                    editor->document()->image() == source,
                "the original stitching window stays open and independently editable");
        std::cout << "Stitching image editing app smoke test passed\n";
        return EXIT_SUCCESS;
    }
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    if (application.arguments().contains(QStringLiteral("--document-save-shutdown-tests"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        documentQuickSaveSubmissionAndShutdown(directory.path());
        return EXIT_SUCCESS;
    }
#endif
    if (application.arguments().contains(QStringLiteral("--history-pin-admission-tests"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        historyPinAccountsForDecodeBeforeDelivery();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--mcp-scrolling-admission-tests"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        scrollingMcpExportCompletesWhenMaterializationIsRejected();
        scrollingMcpExportCompletesWhenSnapshotIsCancelled();
        scrollingMcpSavesLargeSnapshotsFromRows();
        scrollingMcpPreservesExplicitOutputScale();
        scrollingMcpPinsTheStitchedImage();
        scrollingMcpPinKeepsSnapshotGeometry();
        scrollingMcpPinFallsBackWhenViewportCenterIsBetweenDisplays();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--mcp-selection-admission-tests"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        try {
            mcpSelectionPreservesLiveInputTransactions();
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return EXIT_FAILURE;
        }
        return EXIT_SUCCESS;
    }
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (application.arguments().contains(QStringLiteral("--formula-only"))) {
        {
            ScreenshotController controller;
            clipboardFormulasPinAsImages(controller);
        }
        QApplication::clipboard()->clear();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        storage.shutdown();
        return EXIT_SUCCESS;
    }
#endif
    if (application.arguments().contains(QStringLiteral("--hidpi-scaling-tests"))) {
        scrollingImageToolsShareHiDpiOutput();
        scrollingCopyUsesHiDpiScalingWithEveryFileOption();
        hiDpiScalingAffectsOnlyCopiedAndSavedOutputs();
        pinOutputsUseHiDpiScaling();
        QApplication::clipboard()->clear();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        storage.shutdown();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--recognition-image-outputs-tests"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        cloudUploadEndsCaptureOnlyOnSuccess();
        recognitionImageOutputsMatch(directory.path());
        systemSaveFreezesCaptureAndHistory(directory.path());
        followUpPinsUseNativeImageResolution();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--controller-reselection-tests"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        historicalScreenshotSupportsManualReselection();
        captureActionsChooseToolBeforeFirstPresentation(directory.path());
        queuedRecognitionDoesNotOverrideReselection(directory.path());
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
        automaticQrWaitsForStableConfirmation();
#endif
        recognitionWindowsFollowSelectionTransitions(directory.path());
        return EXIT_SUCCESS;
    }
#ifdef Q_OS_MACOS
    if (application.arguments().contains(QStringLiteral("--session-focus-tests"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        screenshotSessionFocusRouting();
        return 0;
    }
#endif
    if (application.arguments().contains(QStringLiteral("--shell-file-startup-tests"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        auto& configuration = storage.configuration();
        QMap<QString, QJsonValue> isolated{
            {QStringLiteral("tray/enabled"), false},
            {QStringLiteral("mcp/enabled"), false},
            {QStringLiteral("updates/mode"), QStringLiteral("manual")}};
        const auto snapshot = configuration.snapshot();
        for (auto it = snapshot.cbegin(); it != snapshot.cend(); ++it) {
            if (it.key().startsWith(QStringLiteral("global_shortcuts/")) && it.value().isArray())
                isolated.insert(it.key(), QJsonArray{});
            if (it.key().startsWith(QStringLiteral("global_mouse/")) && it.value().isObject())
                isolated.insert(it.key(), QJsonObject{});
        }
        require(configuration.setValues(isolated),
                "startup fixture disables global input and updates");
        snow_shot::presentation::LanguageManager::instance().initialize();
        snow_shot::presentation::styles::ThemeManager::instance().initialize(application);
        const auto path = directory.filePath(QStringLiteral("startup.png"));
        const auto source = fixture();
        require(source.save(path, "PNG"), "write shell startup fixture");
        for (const auto& selected : {path, directory.filePath(QStringLiteral("missing.png")),
                                     QStringLiteral("relative.png")}) {
            snow_shot::app::ApplicationController controller(
                application, snow_shot::app::ShellLaunchCoordinator::parse(
                                 {QStringLiteral("--edit-with-snow-shot"), selected}));
            int deliveries = 0;
            int maintenance = 0;
            const auto maintain = [&] {
                ++maintenance;
                require(deliveries == 1, "launch delivery must be enabled before maintenance");
                if (selected == path) {
                    const auto pins = visiblePins();
                    require(pins.size() == 1 &&
                                pins.first()
                                    ->automationState()
                                    .value(QStringLiteral("ready"))
                                    .toBool() &&
                                pins.first()->persistenceSnapshot().image == source,
                            "startup maintenance runs only after the requested content frame");
                }
            };
            controller.start(
                {.startLaunchDelivery = [&] { ++deliveries; }, .maintenance = maintain});
            require(deliveries == 0 && maintenance == 0,
                    "deferred work does not run in the launch stack");
            // Deliver only the controller's posted calls, without driving the file loader.
            QCoreApplication::sendPostedEvents(&controller, QEvent::MetaCall);
            require(deliveries == 1 && maintenance == 0,
                    "launch delivery starts independently of the first file frame");
            waitUntil([&] { return maintenance == 1; },
                      "startup resumes after presentation or failure");
            controller.start({.maintenance = [&] { ++maintenance; }});
            require(maintenance == 1, "startup maintenance runs only once");
            closePins();
        }
        {
            ScreenshotController controller;
            int completed = 0;
            controller.pinFilesToScreen({path}, [&] { ++completed; });
            waitUntil([&] { return completed == 1; }, "first shell pin finishes");
            require(settings.setDuplicateContentAction(QStringLiteral("none")),
                    "consume duplicates");
            controller.pinFilesToScreen({path}, [&] { ++completed; });
            waitUntil([&] { return completed == 2; }, "duplicate also finishes the launch");
            require(visiblePins().size() == 1, "duplicate completion creates no second window");
            controller.pinFilesToScreen({}, [&] { ++completed; });
            require(completed == 3, "empty launches also finish");
            closePins();
        }
#ifdef Q_OS_WIN
        {
            const auto previousLocal = qgetenv("LOCALAPPDATA");
            qputenv("LOCALAPPDATA", directory.path().toUtf8());
            const auto restoreLocal = qScopeGuard([&] { qputenv("LOCALAPPDATA", previousLocal); });
            const QDir batches(directory.filePath(snow_shot::app::edition::registryName() +
                                                  QStringLiteral("/ExplorerSelections")));
            require(batches.mkpath(QStringLiteral(".")), "create an isolated Explorer inbox");
            const auto stitch = QStringLiteral("--explorer-file=stitch_images");
            const auto first = directory.filePath(QStringLiteral("first 图片.png"));
            const auto second = directory.filePath(QStringLiteral("second image.png"));
            auto firstImage = fixture();
            auto secondImage = fixture();
            firstImage.fill(Qt::red);
            secondImage.fill(Qt::blue);
            require(firstImage.save(first, "PNG") && secondImage.save(second, "PNG"),
                    "write distinct classic Stitch images fixtures");
            snow_shot::app::ApplicationController controller(
                application, snow_shot::app::ShellLaunchCoordinator::parse({stitch, first}));
            controller.start();
            auto* stitching =
                controller.findChild<snow_shot::presentation::ImageStitchingWindowCoordinator*>();
            require(stitching && stitching->window(), "classic Stitch opens a stitching session");
            auto* window = stitching->window();
            controller.handleLaunchRequest(
                snow_shot::app::ShellLaunchCoordinator::parse({stitch, second}));
            controller.handleLaunchRequest(snow_shot::app::ShellLaunchCoordinator::parse(
                {stitch, directory.filePath(QStringLiteral("notes.md"))}));
            waitUntil([&] { return window->document()->items().size() == 2; },
                      "separate classic invocations finish in one document");
            const auto& items = window->document()->items();
            require(stitching->window() == window &&
                        items[0].image.pixelColor(0, 0) == firstImage.pixelColor(0, 0) &&
                        items[1].image.pixelColor(0, 0) == secondImage.pixelColor(0, 0),
                    "cold and forwarded launches append to the same window in arrival order");

            const auto submitStitchBatch = [&](const QStringList& paths) {
                const auto token = QUuid::createUuid().toString();
                QFile batch(batches.filePath(token));
                require(batch.open(QIODevice::WriteOnly), "write Explorer selection");
                QTextStream stream(&batch);
                stream.setEncoding(QStringConverter::Utf16LE);
                stream << "2\n";
                for (const auto& item : paths)
                    stream << item << '\n';
                stream.flush();
                batch.close();
                controller.handleLaunchRequest(snow_shot::app::ShellLaunchCoordinator::parse(
                    {QStringLiteral("--explorer-selection"), token}));
                require(!batch.exists(), "consume the batch exactly once");
            };
            submitStitchBatch({path, directory.filePath(QStringLiteral("notes.md")),
                               directory.filePath(QStringLiteral("missing.png")), path});
            waitUntil([&] { return window->document()->items().size() == 4; },
                      "a legacy selection token adds its readable images");
            controller.handleLaunchRequest(
                snow_shot::app::ShellLaunchCoordinator::parse({stitch, path}));
            waitUntil([&] { return window->document()->items().size() == 5; },
                      "another classic invocation appends to the open document");
            closePins();
        }
#endif
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--image-editor-pin-tests"))) {
        const auto shutdown = qScopeGuard([&] { storage.shutdown(); });
        ScreenshotController controller;
        snow_shot::presentation::ImageEditingServices services;
        services.pin = [&controller](ScreenshotExportImageResult rendered, auto completion) {
            ScreenshotClipboardContent content;
            content.image = std::move(rendered.image);
            content.appearance = std::move(rendered.appearance);
            return controller.mcpPinContent(std::move(content), std::move(completion));
        };
        snow_shot::presentation::ImageEditingWindow editor(std::move(services));
        snow_shot::presentation::ImageEditingSource source;
        source.image = fixture();
        source.canvasRect = QRectF(QPointF(), QSizeF(source.image.size()));
        editor.present(source);
        require(editor.document()->crop(
                    snow_shot::presentation::ImageEditingDocument::CropAxis::Rows, 4, 12),
                "editor controller fixture contains a cropped image");
        const auto expected = editor.document()->image();
        int exports = 0;
        QObject::connect(&editor, &snow_shot::presentation::ImageEditingWindow::exportFinished,
                         &editor, [&](bool success) {
                             require(success, "editor image pins through the controller");
                             ++exports;
                         });
        editor.palette()->pinRequested();
        waitUntil([&] { return exports == 1 && visiblePins().size() == 1; },
                  "edited image creates its own pinned window");
        const auto first = visiblePins().first()->persistenceSnapshot();
        require(first.image == expected && editor.modal()->isOpen() && !editor.dirty() &&
                    source.image == fixture(),
                "controller pins edited pixels without closing the editor or changing its source");
        editor.palette()->pinRequested();
        waitUntil([&] { return exports == 2 && visiblePins().size() == 2; },
                  "a second editor activation creates a separate pin");
        require(visiblePins()[0]->persistenceSnapshot().id !=
                    visiblePins()[1]->persistenceSnapshot().id,
                "successive editor pins have independent persistent identities");
        source.borderAppearance = snow_shot::ImageFrame{
            source.image.size(), source.canvasRect.adjusted(1, 1, -1, -1), 3, true, {}};
        editor.present(source);
        editor.palette()->pinRequested();
        waitUntil([&] { return exports == 3 && visiblePins().size() == 3; },
                  "pin an unchanged screenshot through the controller");
        require(std::ranges::any_of(visiblePins(),
                                    [&](auto* pin) {
                                        return pin->persistenceSnapshot().borderAppearance ==
                                               source.borderAppearance;
                                    }),
                "editor pinning keeps the original frame for the next edit");
        editor.shutdown();
        closePins();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--automatic-selection-tests"))) {
        canvas_automatic_selection_test::exercise([](auto verify) {
            ScreenshotController controller;
            controller.prewarmResources();
            SnowCanvasWidget* canvas = nullptr;
            waitUntil(
                [&] {
                    for (auto* widget : QApplication::topLevelWidgets()) {
                        if (auto* overlay = qobject_cast<ScreenshotOverlayWindow*>(widget)) {
                            canvas = overlay->canvas();
                            if (canvas)
                                return true;
                        }
                    }
                    return false;
                },
                "prewarmed screenshot controller owns a canvas");
            verify(*canvas);
        });
        storage.shutdown();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--editable-pin-tests"))) {
        capturePinKeepsEditableAnnotations();
        capturePinCommitsPendingText();
        capturePinSamplesOnlyCroppedImage();
        editablePinRejectsInvalidDocument();
        QApplication::clipboard()->clear();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        storage.shutdown();
        return EXIT_SUCCESS;
    }
    if (application.arguments().contains(QStringLiteral("--copy-after-pin-tests"))) {
        capturePinCopiesOnlyWhenEnabled();
        QApplication::clipboard()->clear();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        storage.shutdown();
        return EXIT_SUCCESS;
    }
#if defined(Q_OS_WIN) || defined(_WIN32)
    clipboardBitmapKeepsPendingGroupAndVisibility();
#endif
    {
        ScreenshotController controller;
        combinedCopiesPreserveImagePlacementAndAppearance(controller);
        fileOnlyClipboardStillPinsEveryFile(controller);
#if defined(Q_OS_WIN) || defined(_WIN32)
        directCapturePinsReadyPixels(controller);
#endif
    }
    imageToolsPreferInlineClipboardPixels();
    QApplication::clipboard()->clear();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    storage.shutdown();
    return EXIT_SUCCESS;
}
