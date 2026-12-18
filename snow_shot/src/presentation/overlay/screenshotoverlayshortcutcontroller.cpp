#include "snow_shot/presentation/canvashistoryshortcuts.h"
#include "snow_shot/presentation/cursormovementshortcuts.h"
#include "snow_shot/shortcuts/annotationoptionshortcut.h"
#include "snow_shot/shortcuts/shortcutbinding.h"
#include "snow_shot/presentation/screenshotoverlayshortcutcontroller.h"

#include "snow_shot/presentation/globalshortcuttypes.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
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

QList<QKeyCombination> anyModifierCombinations(Qt::Key key) {
    QList<QKeyCombination> combinations;
    constexpr Qt::KeyboardModifier modifiers[] = {
        Qt::ShiftModifier, Qt::ControlModifier, Qt::AltModifier,
        Qt::MetaModifier,  Qt::KeypadModifier,
    };
    constexpr int combinationCount = 1 << 5;
    combinations.reserve(combinationCount);
    for (int mask = 0; mask < combinationCount; ++mask) {
        Qt::KeyboardModifiers combination;
        for (int index = 0; index < 5; ++index) {
            if ((mask & (1 << index)) != 0) {
                combination |= modifiers[index];
            }
        }
        combinations.push_back(QKeyCombination(combination, key));
    }
    return combinations;
}

ShortcutManager::Binding fixedBinding(QString id, QList<QKeyCombination> combinations, int priority,
                                      std::function<bool()> canActivate,
                                      std::function<bool()> activate) {
    ShortcutManager::Binding binding;
    binding.id = std::move(id);
    binding.keyCombinations = std::move(combinations);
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
        registerFixedBindings();
        registerConfiguredBindings();
        new snow_shot::presentation::CanvasHistoryShortcuts(
            shortcutManager, &q, [this](const auto&) { return canActivateToolbarShortcut(); },
            [this](const QString& action) { return activateToolbarShortcut(action, false); });
        reloadConfiguredShortcuts();

        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            QObject::connect(&storage.configuration(),
                             &snow_shot::storage::ConfigurationStore::valueChanged, &q,
                             [this](const QString& key, const QJsonValue&) {
                                 if (key == QStringLiteral("capture_history/retention_mode") ||
                                     key.startsWith(QStringLiteral("screenshot_shortcuts/")) ||
                                     key.startsWith(QStringLiteral("drawing_shortcuts/"))) {
                                     reloadConfiguredShortcuts();
                                 }
                             });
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
        QList<QKeyCombination> selectAllKeys;
        for (const auto& sequence : QKeySequence::keyBindings(QKeySequence::SelectAll))
            selectAllKeys.append(sequence[0]);
        static_cast<void>(shortcutManager.addBinding(
            &q, fixedBinding(
                    QStringLiteral("screenshot.select_current_screen"), std::move(selectAllKeys),
                    ShortcutManager::StandardPriority::WindowCommand,
                    [this] { return inputHandler.canSelectCurrentScreen(); },
                    [this] { return inputHandler.selectCurrentScreen(); })));
#ifdef Q_OS_MACOS
        QList<QKeyCombination> closeKeys;
        for (const auto& sequence : QKeySequence::keyBindings(QKeySequence::Close))
            closeKeys.append(sequence[0]);
        auto close = fixedBinding(QStringLiteral("screenshot.close"), std::move(closeKeys),
                                  ShortcutManager::StandardPriority::WindowCommand, {},
                                  [this] { return actions.cancelCaptureViaShortcut(); });
        // Retire the complete capture, including every display and the toolbar, after
        // key release. Text editing must not suppress this standard window command.
        close.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Release;
        static_cast<void>(shortcutManager.addBinding(&q, std::move(close)));
#endif
        static_cast<void>(shortcutManager.addBinding(
            &q, fixedBinding(
                    QStringLiteral("screenshot.region_remove_vertex"),
                    {QKeyCombination(Qt::Key_Backspace)},
                    ShortcutManager::StandardPriority::WindowCommand,
                    [this] {
                        return actions.localShortcutInputAllowed() &&
                               inputHandler.customRegionInputActive();
                    },
                    [this] { return inputHandler.removeRegionVertex(); })));
        QList<QKeyCombination> confirmationKeys = anyModifierCombinations(Qt::Key_Return);
        confirmationKeys.append(anyModifierCombinations(Qt::Key_Enter));
        static_cast<void>(shortcutManager.addBinding(
            &q, fixedBinding(
                    QStringLiteral("screenshot.confirm_selection"), std::move(confirmationKeys),
                    ShortcutManager::StandardPriority::WindowCommand,
                    [this]() {
                        return !inputHandler.externalDragActive() &&
                               !recognitionTool(interaction.activeTool()) &&
                               interaction.selecting() && !interaction.dragging() &&
                               actions.localShortcutInputAllowed();
                    },
                    [this]() {
                        if (!inputHandler.acceptInput())
                            return false;
                        inputHandler.confirmSelection();
                        return true;
                    })));

        static_cast<void>(shortcutManager.addBinding(
            &q, fixedBinding(
                    QStringLiteral("screenshot.cycle_color_format"),
                    {QKeyCombination(Qt::ShiftModifier, Qt::Key_Shift)},
                    ShortcutManager::StandardPriority::ContextualFallback,
                    [this]() {
                        return !inputHandler.externalDragActive() && interaction.moveToolActive() &&
                               !interaction.dragging() && actions.localShortcutInputAllowed();
                    },
                    [this]() {
                        return inputHandler.acceptInput() && actions.cycleColorPickerFormat();
                    })));
    }

    void registerConfiguredBindings() {
        for (bool reverse : {false, true}) {
            const QString actionId = reverse ? QStringLiteral("previous_selection_type")
                                             : QStringLiteral("next_selection_type");
            auto binding = fixedBinding(
                QStringLiteral("screenshot.configured.") + actionId, {},
                ShortcutManager::StandardPriority::WindowCommand,
                [this] {
                    return actions.localShortcutInputAllowed() &&
                           (interaction.selecting() || interaction.movingSelection());
                },
                [this, reverse] { return inputHandler.cycleRegionType(reverse); });
            screenshotBindings.insert(actionId, shortcutManager.addBinding(&q, std::move(binding)));
        }
        for (bool subtract : {false, true}) {
            const QString actionId = subtract ? QStringLiteral("subtract_screenshot_region")
                                              : QStringLiteral("add_screenshot_region");
            auto binding = fixedBinding(
                QStringLiteral("screenshot.configured.") + actionId, {},
                ShortcutManager::StandardPriority::ScreenshotShortcut,
                [this] { return inputHandler.canActivateRegionOperationShortcut(); },
                [this, subtract] {
                    if (!inputHandler.acceptInput())
                        return false;
                    inputHandler.beginRegionOperation(subtract);
                    return true;
                });
            screenshotBindings.insert(actionId, shortcutManager.addBinding(&q, std::move(binding)));
        }
        const QStringList screenshotIds = {
            QStringLiteral("move_tool"),
            QStringLiteral("move_cursor_up"),
            QStringLiteral("move_cursor_down"),
            QStringLiteral("move_cursor_left"),
            QStringLiteral("move_cursor_right"),
            QStringLiteral("move_entire_selection"),
            QStringLiteral("keep_selection_width_and_height_consistent"),
            QStringLiteral("selection_aspect_ratio_snap"),
            QStringLiteral("switch_selection_between_window_and_window_sub_element"),
            QStringLiteral("previous_screenshot_history"),
            QStringLiteral("next_screenshot_history"),
            QStringLiteral("duplicate_latest_region"),
            QStringLiteral("select_previously_selected_area"),
            QStringLiteral("select_next_previously_selected_area"),
            QStringLiteral("recapture"),
            QStringLiteral("toggle_cursor_visibility"),
            QStringLiteral("copy_color"),
            QStringLiteral("toggle_coordinate_mode"),
            QStringLiteral("toggle_guides"),
            QStringLiteral("toggle_color_picker"),
            QStringLiteral("table_recognition"),
            QStringLiteral("qr_code_recognition"),
            QStringLiteral("video_recording"),
            QStringLiteral("text_recognition"),
            QStringLiteral("text_recognition_copy"),
            QStringLiteral("text_translation"),
            QStringLiteral("scrolling_screenshot"),
            QStringLiteral("quick_save"),
            QStringLiteral("print"),
            QStringLiteral("save_as_file"),
            QStringLiteral("image_editing"),
            QStringLiteral("upload_to_cloud"),
            QStringLiteral("pin_to_screen"),
            QStringLiteral("pin_window_to_screen"),
            QStringLiteral("cancel_screenshot"),
            QStringLiteral("copy_to_clipboard"),
        };
        snow_shot::presentation::CursorMovementShortcuts cursorMovement;
        for (const QString& actionId : screenshotIds) {
            ShortcutManager::Binding binding;
            binding.id = QStringLiteral("screenshot.configured.") + actionId;
            if (actionId == QStringLiteral("cancel_screenshot")) {
                binding.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Release;
            } else if (actionId == QStringLiteral("toggle_guides")) {
                binding.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Tap;
            }
            binding.priority = ShortcutManager::StandardPriority::ScreenshotShortcut;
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
                    return !interaction.inactive() && !inputHandler.selectionPointerActive() &&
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
                    return !recognitionTool(interaction.activeTool()) &&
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
                    actionId == QStringLiteral("toggle_coordinate_mode") ||
                    actionId == QStringLiteral("toggle_color_picker")) {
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
                if (actionId == QStringLiteral("toggle_color_picker")) {
                    return actions.toggleColorPickerVisibility();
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
            if (const auto direction = cursorMovementDirection(actionId)) {
                cursorMovement.configureBinding(binding, *direction, [this](const auto& combined) {
                    return inputHandler.acceptInput() && actions.moveCursorOnePixel(combined);
                });
            } else if (actionId == QStringLiteral("move_entire_selection")) {
                binding.allowedAdditionalModifiers = Qt::ShiftModifier;
                binding.cancel = [this] {
                    static_cast<void>(inputHandler.releaseMoveEntireSelectionShortcut());
                };
                binding.release = [this](const auto&) {
                    return inputHandler.releaseMoveEntireSelectionShortcut();
                };
                auto regionBinding = binding;
                regionBinding.id += QStringLiteral(".region_snap");
                regionBinding.allowedAdditionalModifiers = Qt::ShiftModifier | Qt::ControlModifier;
                regionBinding.canActivate = [this,
                                             eligible = binding.canActivate](const auto& context) {
                    return inputHandler.multiRegionEditing() &&
                           !inputHandler.externalDragActive() && eligible(context);
                };
                regionMoveBinding = shortcutManager.addBinding(&q, std::move(regionBinding));
            } else if (actionId == QStringLiteral("keep_selection_width_and_height_consistent")) {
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
            if (actionId == QStringLiteral("move_entire_selection") ||
                actionId == QStringLiteral("keep_selection_width_and_height_consistent")) {
                // The initiating global mouse modifiers may still be held. Only these
                // two held selection controls tolerate them, and only during that drag.
                auto externalBinding = binding;
                externalBinding.id += QStringLiteral(".external_drag");
                externalBinding.allowedAdditionalModifiers =
                    Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier;
                externalBinding.canActivate = [this, eligible =
                                                         binding.canActivate](const auto& context) {
                    return inputHandler.externalDragActive() && eligible(context);
                };
                externalBindings.insert(actionId,
                                        shortcutManager.addBinding(&q, std::move(externalBinding)));
            }
            screenshotBindings.insert(actionId, shortcutManager.addBinding(&q, std::move(binding)));
        }

        const auto drawingShortcuts = snow_shot::storage::DrawingShortcutSettings().allShortcuts();
        for (auto tool = drawingShortcuts.cbegin(); tool != drawingShortcuts.cend(); ++tool) {
            ShortcutManager::Binding binding;
            binding.id = QStringLiteral("drawing.configured.") + tool.key();
            binding.priority = ShortcutManager::StandardPriority::DrawingShortcut;
            binding.canActivate = [this, toolId = tool.key()](const auto& context) {
                if (!canActivateToolbarShortcut())
                    return false;
                if (toolId != snow_shot::shortcuts::kCycleAnnotationToolOptions)
                    return true;
                return interaction.editing() && !inputHandler.canvasColorSamplingActive() &&
                       !ShortcutManager::inputTargetsPopup(context) &&
                       actions.canActivateDrawingShortcut(toolId);
            };
            binding.activate = [this, toolId = tool.key()](const auto&) {
                return activateToolbarShortcut(toolId, true);
            };
            drawingBindings.insert(tool.key(), shortcutManager.addBinding(&q, std::move(binding)));
        }
    }

    void reloadConfiguredShortcuts() {
        const auto screenshotSettings =
            snow_shot::storage::ScreenshotShortcutSettings().activeShortcuts();
        static_cast<void>(shortcutManager.setShortcuts(
            regionMoveBinding, screenshotSettings.value(QStringLiteral("move_entire_selection"))));
        for (auto binding = screenshotBindings.cbegin(); binding != screenshotBindings.cend();
             ++binding) {
            static_cast<void>(shortcutManager.setShortcuts(
                binding.value(), screenshotSettings.value(binding.key())));
        }

        for (auto binding = externalBindings.cbegin(); binding != externalBindings.cend();
             ++binding) {
            static_cast<void>(shortcutManager.setShortcuts(
                binding.value(), screenshotSettings.value(binding.key())));
        }

        const snow_shot::storage::DrawingShortcutSettings drawingSettings;
        for (auto binding = drawingBindings.cbegin(); binding != drawingBindings.cend();
             ++binding) {
            static_cast<void>(shortcutManager.setShortcuts(
                binding.value(), drawingSettings.shortcuts(binding.key())));
        }
    }

    ScreenshotOverlayShortcutController& q;
    ShortcutManager& shortcutManager;
    ScreenshotOverlayInputHandler& inputHandler;
    ScreenshotInteractionState& interaction;
    ScreenshotIntelligentSelectionModel& intelligentSelection;
    ScreenshotOverlayInputActions actions;
    QMap<QString, BindingHandle> screenshotBindings;
    QMap<QString, BindingHandle> externalBindings;
    QMap<QString, BindingHandle> drawingBindings;
    BindingHandle regionMoveBinding = 0;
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
    QWidget* canvas, Qt::KeyboardModifiers activationModifiers) {
    if (!m_impl->inputHandler.externalDragActive())
        return;
    const auto modifiers = QGuiApplication::queryKeyboardModifiers();
    for (auto handle : std::as_const(m_impl->externalBindings))
        m_impl->shortcutManager.reconcileHeldBinding(handle, canvas, modifiers,
                                                     activationModifiers);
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
