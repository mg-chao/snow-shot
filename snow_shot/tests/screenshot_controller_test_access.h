// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/app/edition.h"
#include "snow_shot/presentation/screenshotcontroller.h"
#include "snow_shot/presentation/screenshotscrollingtypes.h"
#include <QImage>
#include <functional>
#include <memory>
#ifdef Q_OS_MACOS
#include "snow_shot/platform/macos/screenshotsessionfocus.h"
#endif

class QMimeData;
class ScreenshotOverlayWindow;
class ScreenshotOverlayInputHandler;
class ScreenshotSelectionModel;
class ScreenshotInteractionState;
class ScreenshotIntelligentSelectionModel;
enum class ScreenshotCaptureFailureReason;
class SnowCanvasRuntime;
class ScreenshotToolbarCommandSink;
class ScreenshotToolbarWindow;
class ScreenshotScrollingCaptureController;
class ScreenshotScrollingSnapshot;
class ScreenshotHistoryService;
class ScreenshotQrRecognitionPort;
struct ScreenshotSelectionParams;
struct CapturedDisplayModel;

namespace snow_shot::capture_detail {
class ScrollingFrameSource;
}

namespace snow_shot::presentation {
class DirectCaptureController;
struct DirectCaptureFrame;
struct DirectCaptureRequest;

class DirectCaptureControllerTestAccess {
  public:
    static void
    setFrameAcquirer(DirectCaptureController& controller,
                     std::function<DirectCaptureFrame(const DirectCaptureRequest&)> acquire);
    static void setShutterSoundPlayer(DirectCaptureController& controller,
                                      std::function<void()> play);
};
} // namespace snow_shot::presentation

// Implemented only in test builds, where the controller's private implementation is complete.
class ScreenshotExportArtifact;

class ScreenshotControllerTestAccess {
  public:
    static void setManualSaveDialog(ScreenshotController& controller,
                                    std::function<QString(const QString&, QString*)> choose);
    static void publishSaveHistory(ScreenshotController& controller,
                                   std::shared_ptr<ScreenshotExportArtifact> artifact);
    static void publishRecognitionPayload(ScreenshotController& controller,
                                          std::unique_ptr<QMimeData> mime);
    static void setShutterSoundPlayer(ScreenshotController& controller, std::function<void()> play);
    static void prepareSelection(ScreenshotController& controller, QImage image,
                                 const ScreenshotSelectionParams& selection,
                                 bool useFixtureGeometry = false);
    static SnowCanvasRuntime& runtime(ScreenshotController& controller);
    static ScreenshotOverlayInputHandler& overlayInput(ScreenshotController& controller);
    static ScreenshotSelectionModel& selection(ScreenshotController& controller);
    static ScreenshotInteractionState& interaction(ScreenshotController& controller);
    static void restoreSelectionPreferences(ScreenshotController& controller);
    static ScreenshotIntelligentSelectionModel&
    intelligentSelection(ScreenshotController& controller);
    static ScreenshotOverlayWindow* presentSelection(ScreenshotController& controller);
    static void prepareGlobalMouseSelection(ScreenshotController& controller,
                                            ScreenshotController::CaptureAction action, quint64 id,
                                            const QPointF& start);
    static void confirmCaptureSelection(
        ScreenshotController& controller, ScreenshotController::CaptureAction action,
        ScreenshotController::CaptureOrigin origin = ScreenshotController::CaptureOrigin::Other);
    [[nodiscard]] static ScreenshotController::CaptureAction
    pendingCaptureAction(const ScreenshotController& controller);
    [[nodiscard]] static bool startsInMinimalMode(ScreenshotController& controller,
                                                  ScreenshotController::CaptureAction action,
                                                  ScreenshotController::CaptureOrigin origin);
    static void failCaptureDuringStartup(ScreenshotController& controller,
                                         ScreenshotController::CaptureAction action,
                                         ScreenshotController::CaptureOrigin origin,
                                         ScreenshotCaptureFailureReason reason);
    [[nodiscard]] static bool exportActive(const ScreenshotController& controller);
    [[nodiscard]] static bool openWithPending(const ScreenshotController& controller);
    [[nodiscard]] static bool imageEditingHandoffPending(const ScreenshotController& controller);
    [[nodiscard]] static bool clipboardFormulaPending(const ScreenshotController& controller);
    [[nodiscard]] static quint64 clipboardPinGeneration(const ScreenshotController& controller);
    static void setDisplayScale(ScreenshotController& controller, qreal scale);
    static void setCursorPatch(ScreenshotController& controller, QImage patch, QPoint position);
    static void prepareRecaptureInput(ScreenshotController& controller, QWidget& hiddenWindow,
                                      bool& inputTransparent);
    static void prepareScrollingSnapshot(
        ScreenshotController& controller, ScreenshotScrollingSnapshot snapshot,
        ScreenshotScrollingRecognitionMode mode = ScreenshotScrollingRecognitionMode::Vertical);
    static void prepareScrollingSnapshot(ScreenshotScrollingCaptureController& controller,
                                         ScreenshotScrollingSnapshot snapshot, QRect selection,
                                         ScreenshotOverlayWindow* overlay,
                                         ScreenshotScrollingRecognitionMode mode);
    [[nodiscard]] static bool hasToolbar(const ScreenshotController& controller);
    static ScreenshotToolbarWindow* toolbar(ScreenshotController& controller);
    using ScrollingSource =
        std::function<std::unique_ptr<snow_shot::capture_detail::ScrollingFrameSource>(QRect)>;
    static void setScrollingSource(ScreenshotController& controller, ScrollingSource source);
    static void setScrollingSource(ScreenshotScrollingCaptureController& controller,
                                   ScrollingSource source);
    static void addDisplay(ScreenshotController& controller, CapturedDisplayModel display);
    [[nodiscard]] static bool
    scrollingCapturePausedForExport(const ScreenshotController& controller);
    [[nodiscard]] static bool
    scrollingCapturePausedForExport(const ScreenshotScrollingCaptureController& controller);
    static ScreenshotHistoryService& history(ScreenshotController& controller);
    static ScreenshotToolbarCommandSink& commands(ScreenshotController& controller);
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
    static void setQrRecognition(ScreenshotController& controller,
                                 std::unique_ptr<ScreenshotQrRecognitionPort> recognition);
#endif
#ifdef Q_OS_MACOS
    static void
    installSessionFocus(ScreenshotController& controller,
                        snow_shot::platform::macos::ScreenshotSessionFocus::Capture capture,
                        std::unique_ptr<snow_shot::platform::macos::ScreenshotBackgroundWindowGuard>
                            background = {});
#endif
};
