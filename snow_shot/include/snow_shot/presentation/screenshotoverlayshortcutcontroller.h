#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYSHORTCUTCONTROLLER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYSHORTCUTCONTROLLER_H

#include "snow_shot/presentation/screenshotoverlayinputhandler.h"

#include <QObject>

#include <memory>

class ScreenshotIntelligentSelectionModel;
class ScreenshotInteractionState;
class ScreenshotOverlayInputHandler;

namespace snow_shot::presentation {
struct GlobalMouseDragKeys;
class WindowShortcutManager;
enum class GlobalShortcutAction;
} // namespace snow_shot::presentation

class ScreenshotOverlayShortcutController final : public QObject {
  public:
    ScreenshotOverlayShortcutController(
        snow_shot::presentation::WindowShortcutManager& shortcutManager,
        ScreenshotOverlayInputHandler& inputHandler, ScreenshotInteractionState& interaction,
        ScreenshotIntelligentSelectionModel& intelligentSelection,
        ScreenshotOverlayInputActions actions, QObject* parent = nullptr);
    ~ScreenshotOverlayShortcutController() override;

    void reloadConfiguredShortcuts();
    void reconcileExternalDragHolds(QWidget* canvas,
                                    const snow_shot::presentation::GlobalMouseDragKeys& keys);
    // Mapped actions are consumed by default. Callers with a fallback can require activation.
    [[nodiscard]] bool
    handleGlobalScreenshotShortcut(snow_shot::presentation::GlobalShortcutAction action,
                                   bool captureReady, bool requireActivation = false,
                                   const std::function<bool(const QString&)>& dispatch = {});

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYSHORTCUTCONTROLLER_H
