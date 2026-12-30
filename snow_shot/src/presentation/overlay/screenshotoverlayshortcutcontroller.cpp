#include "snow_shot/presentation/shortcutupdates.h"
#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/presentation/canvasshortcuts.h"
#include "snow_shot/presentation/cursormovementshortcuts.h"
#include "snow_shot/shortcuts/annotationoptionshortcut.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "snow_shot/presentation/screenshotoverlayshortcutcontroller.h"

#include "snow_shot/presentation/globalshortcuttypes.h"
#include "snow_shot/presentation/globalmousedragkeys.h"
#include "snow_shot/shortcuts/screenshotshortcut.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/windowcloseshortcut.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QGuiApplication>
#include <QKeyEvent>
#include <QMap>

#include <utility>

namespace {
using ShortcutManager = snow_shot::presentation::WindowShortcutManager;
using BindingHandle = ShortcutManager::BindingHandle;

std::optional<QPoint> cursorMovementDirection(const QString& id) {
    if (id == QStringLiteral("move_cursor_up"))
        return QPoint(0, -1);
    if (id == QStringLiteral("move_cursor_down"))
        return QPoint(0, 1);
    if (id == QStringLiteral("move_cursor_left"))
        return QPoint(-1, 0);
    if (id == QStringLiteral("move_cursor_right"))
        return QPoint(1, 0);
    return std::nullopt;
}

bool recognitionTool(ScreenshotActiveTool tool) {
    return isScreenshotRecognitionTool(tool);
}

ShortcutManager::Binding fixedBinding(QString id,
                                      snow_shot::shortcuts::ResolvedShortcutList shortcuts,
                                      int priority, std::function<bool()> canActivate,
                                      std::function<bool()> activate) {
    ShortcutManager::Binding binding;
    binding.id = std::move(id);
    binding.shortcuts = std::move(shortcuts);
    binding.priority = priority;
    binding.canActivate = [canActivate = std::move(canActivate)](const auto&) {
        return !canActivate || canActivate();
    };
    binding.activate = [activate = std::move(activate)](const auto&) {
        return activate && activate();
    };
    return binding;
}

QString shortcutForGlobalAction(snow_shot::presentation::GlobalShortcutAction action) {
    using Action = snow_shot::presentation::GlobalShortcutAction;
    switch (action) {
    case Action::ScreenshotPinToScreen:
        return QStringLiteral("pin_to_screen");
    case Action::ScreenshotPinWindowToScreen:
        return QStringLiteral("pin_window_to_screen");
    case Action::ScreenshotOcr:
        return QStringLiteral("text_recognition");
    case Action::ScreenshotOcrCopy:
        return QStringLiteral("text_recognition_copy");
    case Action::ScreenshotTranslation:
        return QStringLiteral("text_translation");
    case Action::ScreenshotScrolling:
        return QStringLiteral("scrolling_screenshot");
    case Action::ScreenshotCopy:
        return QStringLiteral("copy_to_clipboard");
    case Action::ScreenshotSave:
        return QStringLiteral("save_as_file");
    case Action::ScreenshotQuickSave:
        return QStringLiteral("quick_save");
    case Action::ScreenRecord:
    case Action::ScreenRecordCopy:
        return QStringLiteral("video_recording");
    default:
        return {};
    }
}

} // namespace

struct ScreenshotOverlayShortcutController::Impl {
    Impl(ScreenshotOverlayShortcutController& owner, ShortcutManager& manager,
         ScreenshotOverlayInputHandler& handler, ScreenshotInteractionState& interactionState,
         ScreenshotIntelligentSelectionModel& intelligent,
         ScreenshotOverlayInputActions inputActions)
        : q(owner), shortcutManager(manager), inputHandler(handler), interaction(interactionState),
          intelligentSelection(intelligent), actions(std::move(inputActions)) {
        shortcutManager.setLocalShortcutContext(&q, [this] {
            return interaction.shortcutContext(inputHandler.multiRegionEditing(),
                                               actions.toolOptionsShortcutContext());
        });
        registerFixedBindings();
        registerConfiguredBindings();
        new snow_shot::presentation::CanvasShortcuts(
            shortcutManager, &q,
            {.enabled = [this](const auto&) { return canActivateToolbarShortcut(); },
             .history = [this](const QString& id) { return activateToolbarShortcut(id, false); },
             .toolEnabled =
                 [this](const QString& id) {
                     return id != snow_shot::shortcuts::kCycleAnnotationToolOptions ||
                            (interaction.editing() && !inputHandler.canvasColorSamplingActive() &&
                             actions.canActivateDrawingShortcut(id));
                 },
             .tool = [this](const QString& id) { return activateToolbarShortcut(id, true); }});
        reloadConfiguredShortcuts();

        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            snow_shot::presentation::observeShortcutChanges(
                storage.configuration(), &q,
                snow_shot::storage::ScreenshotShortcutSettings::affectsActiveShortcuts,
                [this] { reloadConfiguredShortcuts(); });
        }
    }

    [[nodiscard]] bool canActivateToolbarShortcut(const QString& actionId = {},
                                                  const QKeyEvent* event = nullptr) const {
        const bool copyFromRecognition = actionId == QStringLiteral("text_recognition_copy") &&
                                         recognitionTool(interaction.activeTool());
        return !shortcutManager.inputSuspended() && !interaction.inactive() &&
               !inputHandler.effectDragActive() && !inputHandler.externalDragActive() &&
               !inputHandler.regionOperationActive() &&
               (copyFromRecognition && event && actions.recognitionCopyInputAllowed
                    ? actions.recognitionCopyInputAllowed(*event)
                    : actions.localShortcutInputAllowed()) &&
               (interaction.selecting() ? inputHandler.canPrepareSelectionForToolbarShortcut()
                                        : actions.mainToolbarVisible() || copyFromRecognition);
    }

    bool activateToolbarShortcut(const QString& id, bool drawing, const QKeyEvent* event = nullptr,
                                 const std::function<bool(const QString&)>& dispatch = {}) {
        if (!canActivateToolbarShortcut(id, event) || !inputHandler.acceptInput()) {
            return false;
        }
        const auto activate = [&] {
            if (dispatch)
                return dispatch(id);
            return drawing ? actions.activateDrawingShortcut(id)
                           : actions.activateScreenshotShortcut(id);
        };
        if (interaction.selecting()) {
            const bool available = drawing ? actions.canActivateDrawingShortcut(id)
                                           : actions.canActivateScreenshotShortcut(id);
            return available && inputHandler.activateToolbarShortcutForSelection(activate);
        }
        return activate();
    }

    [[nodiscard]] bool cursorMovementShortcutState() const {
        if (!actions.physicalCursorMovementAvailable()) {
            return false;
        }
        if (inputHandler.canvasColorSamplingActive()) {
            return true;
        }
        return interaction.cursorMovementEnabled() && actions.localShortcutInputAllowed();
    }

    bool navigateHistory(bool previous) {
        if (previous && !actions.canNavigateHistoryPrevious())
            return false;
        if (interaction.manualSelecting()) {
            if (interaction.dragging()) {
                interaction.cancelDrag();
            }
            inputHandler.confirmSelection();
        }
        inputHandler.resetTransientShortcuts();
        actions.pauseIntelligentSelection();
        intelligentSelection.clearPress();
        return previous ? actions.navigateHistoryPrevious() : actions.navigateHistoryNext();
    }

    void registerFixedBindings() {
        static_cast<void>(shortcutManager.addBinding(
            &q, fixedBinding(
                    QStringLiteral("screenshot.select_current_screen"),
                    snow_shot::shortcuts::selectCurrentScreenShortcuts(),
                    ShortcutManager::StandardPriority::WindowCommand,
                    [this] { return inputHandler.canSelectCurrentScreen(); },
                    [this] { return inputHandler.selectCurrentScreen(); })));
#ifdef Q_OS_MACOS
        auto close =
            snow_shot::presentation::standardCloseBinding(QStringLiteral("screenshot.close"));
        close.activate = [this](const auto&) { return actions.cancelCaptureViaShortcut(); };
        // Retire the complete capture, including every display and the toolbar, after
        // key release. Text editing must not suppress this standard window command.
        close.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Release;
        static_cast<void>(shortcutManager.addBinding(&q, std::move(close)));
#endif
        static_cast<void>(shortcutManager.addBinding(
            &q, fixedBinding(
                    QStringLiteral("screenshot.region_remove_vertex"),
                    {snow_shot::shortcuts::resolveShortcut(QKeyCombination(Qt::Key_Backspace))},
                    ShortcutManager::StandardPriority::WindowCommand,
                    [this] {
                        return actions.localShortcutInputAllowed() &&
                               inputHandler.customRegionInputActive();
                    },
                    [this] { return inputHandler.removeRegionVertex(); })));
        auto colorFormat = fixedBinding(
            QStringLiteral("screenshot.cycle_color_format"),
            {snow_shot::shortcuts::resolveShortcut(
                QKeyCombination(Qt::ShiftModifier, Qt::Key_Shift))},
            ShortcutManager::StandardPriority::ContextualFallback,
            [this]() {
                return !inputHandler.externalDragActive() && interaction.moveToolActive() &&
                       !interaction.dragging() && actions.localShortcutInputAllowed();
            },
            [this]() { return inputHandler.acceptInput() && actions.cycleColorPickerFormat(); });
        colorFormat.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Press;
        static_cast<void>(shortcutManager.addBinding(&q, std::move(colorFormat)));
    }

    void registerConfiguredBindings() {
        for (bool reverse : {false, true}) {
            const QString actionId = reverse ? QStringLiteral("previous_selection_type")
                                             : QStringLiteral("next_selection_type");
            auto binding = fixedBinding(
                QStringLiteral("screenshot.configured.") + actionId, {},
                ShortcutManager::StandardPriority::LocalCommand,
                [this] {
                    return actions.localShortcutInputAllowed() &&
                           (interaction.selecting() || interaction.movingSelection());
                },
                [this, reverse] { return inputHandler.cycleRegionType(reverse); });
            const auto* action = snow_shot::shortcuts::screenshotShortcut(actionId);
            screenshotBindings.insert(
                actionId, shortcutManager.addLocalBinding(&q, action, std::move(binding)));
        }
        for (bool subtract : {false, true}) {
            const QString actionId = subtract ? QStringLiteral("subtract_screenshot_region")
                                              : QStringLiteral("add_screenshot_region");
            auto binding = fixedBinding(
                QStringLiteral("screenshot.configured.") + actionId, {},
                ShortcutManager::StandardPriority::LocalCommand,
                [this] { return inputHandler.canActivateRegionOperationShortcut(); },
                [this, subtract] {
                    if (!inputHandler.acceptInput())
                        return false;
                    inputHandler.beginRegionOperation(subtract);
                    return true;
                });
            const auto* action = snow_shot::shortcuts::screenshotShortcut(actionId);
            screenshotBindings.insert(
                actionId, shortcutManager.addLocalBinding(&q, action, std::move(binding)));
        }
        snow_shot::presentation::CursorMovementShortcuts cursorMovement;
        for (const auto& command : snow_shot::shortcuts::screenshotShortcuts()) {
            if (!command.targetsWindow(snow_shot::shortcuts::ShortcutTarget::Screenshot))
                continue;
            const auto actionId = command.id.toString();
            if (screenshotBindings.contains(actionId))
                continue; // Selection type and region operations were registered above.
            ShortcutManager::Binding binding;
            binding.id = QStringLiteral("screenshot.configured.") + actionId;
            if (actionId == QStringLiteral("cancel_screenshot")) {
                binding.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Release;
            } else if (actionId == QStringLiteral("toggle_guides")) {
                binding.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Tap;
            }
            binding.autoRepeat = actionId.startsWith(QStringLiteral("move_cursor_"));
            binding.canActivate = [this, actionId](const auto& context) {
                if (actionId == QStringLiteral("duplicate_latest_region"))
                    return inputHandler.canDuplicateLatestRegion();
                if (inputHandler.effectDragActive() &&
                    actionId != QStringLiteral("cancel_screenshot"))
                    return false;
                if (actionId == QStringLiteral("selection_aspect_ratio_snap")) {
                    return inputHandler.canActivateSelectionAspectRatioSnapShortcut();
                }
                if (actionId == QStringLiteral("toggle_guides")) {
                    return interaction.guidesAvailable() &&
                           !inputHandler.selectionPointerActive() &&
                           actions.localShortcutInputAllowed();
                }
                if (inputHandler.externalDragActive() &&
                    actionId != QStringLiteral("move_entire_selection") &&
                    actionId != QStringLiteral("keep_selection_width_and_height_consistent") &&
                    actionId != QStringLiteral("cancel_screenshot")) {
                    return false;
                }
                if (inputHandler.regionOperationActive() &&
                    actionId != QStringLiteral("cancel_screenshot") &&
                    !actionId.startsWith(QStringLiteral("move_cursor_")))
                    return false;
                if (actionId == QStringLiteral("cancel_screenshot")) {
                    return actions.localShortcutInputAllowed();
                }
                if (actionId == QStringLiteral("previous_screenshot_history") ||
                    actionId == QStringLiteral("next_screenshot_history")) {
                    return historyEnabled && !recognitionTool(interaction.activeTool()) &&
                           (interaction.selecting() || interaction.movingSelection()) &&
                           !interaction.modifyingSelection() && actions.localShortcutInputAllowed();
                }
                if (actionId ==
                    QStringLiteral("switch_selection_between_window_and_window_sub_element")) {
                    return interaction.intelligentSelecting() &&
                           intelligentSelection.smartSelectionEnabled() &&
                           actions.localShortcutInputAllowed();
                }
                if (actionId == QStringLiteral("move_entire_selection")) {
                    return (interaction.movingSelection() || interaction.modifyingSelection() ||
                            interaction.manualSelecting()) &&
                           actions.localShortcutInputAllowed();
                }
                if (actionId == QStringLiteral("keep_selection_width_and_height_consistent")) {
                    // Includes intelligent selection so the key can be held in
                    // advance, before the pointer drag creates a selection.
                    return (interaction.movingSelection() || interaction.modifyingSelection() ||
                            interaction.manualSelecting() || interaction.editing() ||
                            interaction.intelligentSelecting()) &&
                           !recognitionTool(interaction.activeTool()) &&
                           actions.localShortcutInputAllowed();
                }
                if (actionId == QStringLiteral("select_previously_selected_area") ||
                    actionId == QStringLiteral("select_next_previously_selected_area")) {
                    return !inputHandler.multiRegionEditing() && interaction.moveToolActive() &&
                           !interaction.dragging() && !interaction.scrollingCapture() &&
                           actions.localShortcutInputAllowed();
                }
                if (actionId == QStringLiteral("toggle_cursor_visibility")) {
                    return !inputHandler.externalDragActive() && !interaction.dragging() &&
                           !interaction.scrollingCapture() && actions.localShortcutInputAllowed() &&
                           actions.cursorVisibilityAvailable();
                }
                if (actionId == QStringLiteral("recapture")) {
                    return interaction.moveToolActive() && !interaction.dragging() &&
                           !interaction.scrollingCapture() && actions.localShortcutInputAllowed() &&
                           actions.recaptureAvailable();
                }
                if (actionId == QStringLiteral("copy_color") ||
                    actionId == QStringLiteral("toggle_coordinate_mode")) {
                    return interaction.moveToolActive() && actions.localShortcutInputAllowed();
                }
                if (actionId.startsWith(QStringLiteral("move_cursor_"))) {
                    return cursorMovementShortcutState();
                }
                return canActivateToolbarShortcut(actionId, context.event);
            };
            if (actionId.startsWith(QStringLiteral("move_cursor_"))) {
                binding.canActivateOutsideScope = [this](const auto&) {
                    return inputHandler.canvasColorSamplingActive();
                };
            }
            binding.activate = [this, actionId](const auto& context) {
                if (actionId != QStringLiteral("cancel_screenshot") && !inputHandler.acceptInput())
                    return false;
                if (actionId == QStringLiteral("duplicate_latest_region"))
                    return inputHandler.duplicateLatestRegion();
                if (actionId == QStringLiteral("selection_aspect_ratio_snap")) {
                    return inputHandler.activateSelectionAspectRatioSnapShortcut();
                }
                if (actionId == QStringLiteral("toggle_cursor_visibility"))
                    return actions.toggleCursorVisibility();
                if (actionId == QStringLiteral("move_entire_selection")) {
                    return inputHandler.activateMoveEntireSelectionShortcut();
                }
                if (actionId == QStringLiteral("keep_selection_width_and_height_consistent")) {
                    const Qt::KeyboardModifiers eventModifiers =
                        context.event != nullptr ? context.event->modifiers() : Qt::NoModifier;
                    const bool plainShiftColorFormatFallback =
                        context.event != nullptr &&
                        snow_shot::shortcuts::commandKey(*context.event) == Qt::Key_Shift &&
                        (eventModifiers == Qt::NoModifier || eventModifiers == Qt::ShiftModifier) &&
                        interaction.moveToolActive();
                    return inputHandler.activateKeepSelectionAspectRatioShortcut(
                        plainShiftColorFormatFallback);
                }
                if (actionId ==
                    QStringLiteral("switch_selection_between_window_and_window_sub_element")) {
                    return inputHandler.toggleIntelligentSelectionTargetShortcut();
                }
                if (actionId == QStringLiteral("previous_screenshot_history")) {
                    return navigateHistory(true);
                }
                if (actionId == QStringLiteral("next_screenshot_history")) {
                    return navigateHistory(false);
                }
                if (actionId == QStringLiteral("select_previously_selected_area") ||
                    actionId == QStringLiteral("select_next_previously_selected_area")) {
                    // A physical Shift press also arms the contextual aspect hold. This chord
                    // consumes that intent even at a history endpoint, so its later release
                    // must not be interpreted as a standalone color-format tap.
                    inputHandler.cancelKeepSelectionAspectRatioShortcut();
                    const bool selected =
                        actionId == QStringLiteral("select_previously_selected_area")
                            ? actions.selectPreviousSelection()
                            : actions.selectNextPreviousSelection();
                    if (selected) {
                        actions.pauseIntelligentSelection();
                        intelligentSelection.clearPress();
                    }
                    return selected;
                }
                if (actionId == QStringLiteral("toggle_coordinate_mode")) {
                    return actions.toggleColorPickerCoordinateMode();
                }
                if (actionId == QStringLiteral("toggle_guides")) {
                    return actions.toggleGuidesForCurrentSession();
                }
                if (actionId == QStringLiteral("copy_color")) {
                    if (!actions.copyColorPickerColorToClipboard()) {
                        return false;
                    }
                    actions.cancelCapture();
                    return true;
                }
                if (actionId == QStringLiteral("cancel_screenshot")) {
                    return inputHandler.cancelEffectDrag() ||
                           inputHandler.cancelRegionOperation() ||
                           actions.cancelCaptureViaShortcut();
                }
                return activateToolbarShortcut(actionId, false, context.event);
            };
            const bool move = actionId == QStringLiteral("move_entire_selection");
            const bool lockRatio =
                actionId == QStringLiteral("keep_selection_width_and_height_consistent");
            if (const auto direction = cursorMovementDirection(actionId)) {
                cursorMovement.configureBinding(binding, *direction, [this](const auto& combined) {
                    return inputHandler.acceptInput() && actions.moveCursorOnePixel(combined);
                });
            } else if (move) {
                binding.allowedAdditionalModifiers = Qt::ShiftModifier;
                binding.cancel = [this] {
                    static_cast<void>(inputHandler.releaseMoveEntireSelectionShortcut());
                };
                binding.release = [this](const auto&) {
                    return inputHandler.releaseMoveEntireSelectionShortcut();
                };
            } else if (lockRatio) {
                binding.cancel = [this] { inputHandler.cancelKeepSelectionAspectRatioShortcut(); };
                binding.release = [this](const auto&) {
                    return inputHandler.releaseKeepSelectionAspectRatioShortcut();
                };
            } else if (actionId == QStringLiteral("selection_aspect_ratio_snap")) {
                binding.allowedAdditionalModifiers = Qt::ShiftModifier;
                binding.cancel = [this] { inputHandler.cancelSelectionAspectRatioSnapShortcut(); };
                binding.release = [this](const auto&) {
                    return inputHandler.releaseSelectionAspectRatioSnapShortcut();
                };
            }
            if (move || lockRatio) {
                // The initiating mouse shortcut can still be held during an external
                // drag. Ordinary moves tolerate Ctrl only while editing regions.
                binding.gestureModifiers = [this, move]() -> Qt::KeyboardModifiers {
                    if (inputHandler.externalDragActive())
                        return Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier |
                               Qt::MetaModifier;
                    return move && inputHandler.multiRegionEditing() ? Qt::ControlModifier
                                                                     : Qt::NoModifier;
                };
            }
            const auto handle = shortcutManager.addLocalBinding(&q, &command, std::move(binding));
            screenshotBindings.insert(actionId, handle);
            if (move || lockRatio)
                externalDragHolds.append(handle);
        }
    }

    void reloadConfiguredShortcuts() {
        historyEnabled =
            snow_shot::storage::ApplicationStorage::instance().captureHistoryPolicy().mode ==
            snow_shot::storage::CaptureHistoryMode::Full;
        const auto screenshotSettings =
            snow_shot::storage::ScreenshotShortcutSettings().activeShortcuts();
        for (auto binding = screenshotBindings.cbegin(); binding != screenshotBindings.cend();
             ++binding) {
            static_cast<void>(shortcutManager.setShortcuts(binding.value(),
                                                           screenshotSettings.value(binding.key()),
                                                           ShortcutManager::Update::Refresh));
        }
    }

    ScreenshotOverlayShortcutController& q;
    ShortcutManager& shortcutManager;
    ScreenshotOverlayInputHandler& inputHandler;
    ScreenshotInteractionState& interaction;
    ScreenshotIntelligentSelectionModel& intelligentSelection;
    ScreenshotOverlayInputActions actions;
    QMap<QString, BindingHandle> screenshotBindings;
    QList<BindingHandle> externalDragHolds;
    bool historyEnabled = false;
};

ScreenshotOverlayShortcutController::ScreenshotOverlayShortcutController(
    ShortcutManager& shortcutManager, ScreenshotOverlayInputHandler& inputHandler,
    ScreenshotInteractionState& interaction,
    ScreenshotIntelligentSelectionModel& intelligentSelection,
    ScreenshotOverlayInputActions actions, QObject* parent)
    : QObject(parent),
      m_impl(std::make_unique<Impl>(*this, shortcutManager, inputHandler, interaction,
                                    intelligentSelection, std::move(actions))) {}

ScreenshotOverlayShortcutController::~ScreenshotOverlayShortcutController() = default;

void ScreenshotOverlayShortcutController::reconcileExternalDragHolds(
    QWidget* canvas, const snow_shot::presentation::GlobalMouseDragKeys& keys) {
    if (!m_impl->inputHandler.externalDragActive())
        return;
    const auto modifiers = QGuiApplication::queryKeyboardModifiers();
    const auto activationModifiers =
        keys.activationModifiers ? keys.activationModifiers() : Qt::NoModifier;
    for (auto handle : std::as_const(m_impl->externalDragHolds))
        m_impl->shortcutManager.reconcileHeldBinding(handle, canvas, modifiers, activationModifiers,
                                                     keys.keyDown);
}

void ScreenshotOverlayShortcutController::reloadConfiguredShortcuts() {
    m_impl->reloadConfiguredShortcuts();
}

bool ScreenshotOverlayShortcutController::handleGlobalScreenshotShortcut(
    snow_shot::presentation::GlobalShortcutAction action, bool captureReady, bool requireActivation,
    const std::function<bool(const QString&)>& dispatch) {
    const QString id = shortcutForGlobalAction(action);
    if (id.isEmpty())
        return false;
    const bool activated =
        captureReady && m_impl->activateToolbarShortcut(id, false, nullptr, dispatch);
    return activated || !requireActivation;
}
