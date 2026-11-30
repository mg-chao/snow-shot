#include "overlay_popup_controller.h"

#include "overlay_popup_surface.h"
#include "pointer_region.h"
#include "qt_tooltip_bridge.h"
#include "timing_hub.h"
#include "top_level_popup_window.h"
#include "../popup_surface_guard.h"

#include <QAbstractScrollArea>
#include <QApplication>
#include <QChildEvent>
#include <QContextMenuEvent>
#include <QCursor>
#include <QEvent>
#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScreen>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSet>
#include <QWidget>

#include <algorithm>
#include <atomic>
#include <utility>

namespace adqt::widgets::detail {

namespace {

constexpr char kHoverTransitionTaskKey[] = "OverlayPopup.HoverTransition";
constexpr char kHoverReconcileTaskKey[] = "OverlayPopup.HoverReconcile";
constexpr char kFocusRecheckTaskKey[] = "OverlayPopup.FocusRecheck";
constexpr char kPopupRelayoutTaskKey[] = "OverlayPopup.Relayout";
constexpr char kScopePopupRelayoutTaskKey[] = "OverlayPopup.ScopeRelayout";
constexpr char kGeometryFrameSyncTaskKey[] = "OverlayPopup.GeometryFrameSync";
constexpr qint64 kGeometryFrameSyncTailMs = 140;
constexpr qint64 kAnchorScrollWatchersRefreshIntervalMs = 280;

std::atomic<qint64> gSyncPopupGeometryCallCount{0};
std::atomic<qint64> gSyncPopupGeometryShortCircuitCount{0};
std::atomic<bool> gSyncPopupGeometryCountersEnabled{false};

inline void recordSyncPopupGeometryCallForTesting() {
  if (!gSyncPopupGeometryCountersEnabled.load(std::memory_order_relaxed)) {
    return;
  }
  gSyncPopupGeometryCallCount.fetch_add(1, std::memory_order_relaxed);
}

inline void recordSyncPopupGeometryShortCircuitForTesting() {
  if (!gSyncPopupGeometryCountersEnabled.load(std::memory_order_relaxed)) {
    return;
  }
  gSyncPopupGeometryShortCircuitCount.fetch_add(1, std::memory_order_relaxed);
}

using PendingRelayoutList = QVector<QPointer<OverlayPopupController>>;

bool pendingRelayoutListContains(const PendingRelayoutList& controllers,
                                 const OverlayPopupController* target) {
  if (!target) {
    return false;
  }
  return std::any_of(controllers.cbegin(), controllers.cend(),
                     [target](const QPointer<OverlayPopupController>& controller) {
                       return controller.data() == target;
                     });
}

void pruneDeadPendingRelayouts(PendingRelayoutList* controllers) {
  if (!controllers) {
    return;
  }
  controllers->erase(std::remove_if(controllers->begin(), controllers->end(),
                                    [](const QPointer<OverlayPopupController>& controller) {
                                      return controller.isNull();
                                    }),
                     controllers->end());
}

QHash<QWidget*, PendingRelayoutList>& pendingScopeRelayouts() {
  static QHash<QWidget*, PendingRelayoutList> pending;
  return pending;
}

QHash<QWidget*, QMetaObject::Connection>& scopeRelayoutDestroyedConnections() {
  static QHash<QWidget*, QMetaObject::Connection> connections;
  return connections;
}

void clearScopeRelayoutDestroyedWatcherIfUnused(QWidget* scope) {
  if (!scope || pendingScopeRelayouts().contains(scope)) {
    return;
  }
  auto& connections = scopeRelayoutDestroyedConnections();
  auto it = connections.find(scope);
  if (it == connections.end()) {
    return;
  }
  QObject::disconnect(it.value());
  connections.erase(it);
}

void ensureScopeRelayoutDestroyedWatcher(QWidget* scope) {
  if (!scope) {
    return;
  }
  auto& connections = scopeRelayoutDestroyedConnections();
  if (connections.contains(scope)) {
    return;
  }
  connections.insert(scope, QObject::connect(scope, &QObject::destroyed, [](QObject* destroyed) {
                       QWidget* scopeWidget = qobject_cast<QWidget*>(destroyed);
                       if (!scopeWidget) {
                         return;
                       }
                       pendingScopeRelayouts().remove(scopeWidget);
                       auto& watchers = scopeRelayoutDestroyedConnections();
                       auto it = watchers.find(scopeWidget);
                       if (it == watchers.end()) {
                         return;
                       }
                       QObject::disconnect(it.value());
                       watchers.erase(it);
                     }));
}

void removeControllerFromPendingScopeRelayouts(OverlayPopupController* controller,
                                               QWidget* scopeHint = nullptr) {
  if (!controller) {
    return;
  }
  auto& pending = pendingScopeRelayouts();
  auto removeFromScope = [&](QWidget* scope) -> bool {
    auto it = pending.find(scope);
    if (it == pending.end()) {
      return false;
    }
    pruneDeadPendingRelayouts(&it.value());
    it.value().erase(std::remove_if(it.value().begin(), it.value().end(),
                                    [controller](const QPointer<OverlayPopupController>& queued) {
                                      return queued.data() == controller;
                                    }),
                     it.value().end());
    if (it.value().isEmpty()) {
      pending.erase(it);
      clearScopeRelayoutDestroyedWatcherIfUnused(scope);
    }
    return true;
  };
  if (scopeHint && removeFromScope(scopeHint)) {
    return;
  }
  for (auto it = pending.begin(); it != pending.end();) {
    pruneDeadPendingRelayouts(&it.value());
    it.value().erase(std::remove_if(it.value().begin(), it.value().end(),
                                    [controller](const QPointer<OverlayPopupController>& queued) {
                                      return queued.data() == controller;
                                    }),
                     it.value().end());
    if (it.value().isEmpty()) {
      QWidget* scope = it.key();
      it = pending.erase(it);
      clearScopeRelayoutDestroyedWatcherIfUnused(scope);
      continue;
    }
    ++it;
  }
}

bool popupInteractiveContainsGlobalPos(const QWidget* popup, const QPoint& globalPos) {
  if (!popup || !popup->isVisible()) {
    return false;
  }
  if (const auto* surface = dynamic_cast<const OverlayPopupSurface*>(popup)) {
    return surface->containsInteractiveGlobalPos(globalPos);
  }
  return widgetContainsGlobalPos(popup, globalPos);
}

bool widgetInTree(const QWidget* candidate, const QWidget* root) {
  if (!candidate || !root) {
    return false;
  }
  return candidate == root || root->isAncestorOf(const_cast<QWidget*>(candidate));
}

void applyPopupVisibility(QWidget* popup, bool shouldShow, bool raiseWhenShowing) {
  if (!popup) {
    return;
  }

  if (!shouldShow) {
    if (popup->isVisible()) {
      qCDebug(popupLog) << "surface.hide" << popup->objectName();
      popup->hide();
    }
    return;
  }

  const QPointer<QWidget> lifetime(popup);
  const bool wasVisible = popup->isVisible();
  if (!wasVisible) {
    qCDebug(popupLog) << "surface.show" << popup->objectName() << popup->geometry();
    popup->show();
  }
  if (lifetime && popup->isVisible() && raiseWhenShowing && !wasVisible) {
    popup->raise();
  }
}

QMargins popupShadowMarginsForGeometry(const QWidget* popup) {
  const auto* surface = dynamic_cast<const OverlayPopupSurface*>(popup);
  return surface ? surface->shadowMargins() : QMargins();
}

QSize popupVisualSizeHintForGeometry(const QWidget* popup) {
  const auto* surface = dynamic_cast<const OverlayPopupSurface*>(popup);
  if (surface) {
    return surface->visualSizeHint();
  }
  return popup ? popup->sizeHint() : QSize(1, 1);
}

QSize popupFrameSizeForVisualSize(const QSize& visualSize, const QMargins& margins) {
  return QSize(std::max(1, visualSize.width() + margins.left() + margins.right()),
               std::max(1, visualSize.height() + margins.top() + margins.bottom()));
}

QPoint popupFrameTopLeftForVisualTopLeft(const QPoint& visualTopLeft, const QMargins& margins) {
  return QPoint(visualTopLeft.x() - margins.left(), visualTopLeft.y() - margins.top());
}

}  // namespace

OverlayPopupController::OverlayPopupController(OverlayPopupControllerDelegate* delegate,
                                               QObject* parent,
                                               CursorPositionProvider cursorPositionProvider,
                                               PointerTargetProvider pointerTargetProvider)
    : QObject(parent),
      delegate_(delegate),
      cursorPositionProvider_(std::move(cursorPositionProvider)),
      pointerTargetProvider_(std::move(pointerTargetProvider)) {
  AdPopupSurfaceGuard::registerController(this);
  if (!cursorPositionProvider_) {
    cursorPositionProvider_ = []() { return QCursor::pos(); };
  }
  if (!pointerTargetProvider_) {
    pointerTargetProvider_ = [](const QPoint& pos) { return QApplication::widgetAt(pos); };
  }
}

OverlayPopupController::~OverlayPopupController() {
  if (qApp) qApp->removeEventFilter(this);
  syncTopLevelPopupTooltipRoute(this, nullptr, nullptr, false);
  resetHoverInteraction();
  cancelPopupRelayout();
  clearFrameSubscription(this, QString::fromLatin1(kGeometryFrameSyncTaskKey));
  clearAnchorScrollBarWatchers();
  delegate_ = nullptr;
  setPopupInteractionHostOpen(this, false);
  clearTriggerWatchers();
}

void OverlayPopupController::resetSyncPopupGeometryCountersForTesting() {
  gSyncPopupGeometryCountersEnabled.store(true, std::memory_order_relaxed);
  gSyncPopupGeometryCallCount.store(0);
  gSyncPopupGeometryShortCircuitCount.store(0);
}

qint64 OverlayPopupController::syncPopupGeometryCallCountForTesting() {
  return gSyncPopupGeometryCallCount.load();
}

qint64 OverlayPopupController::syncPopupGeometryShortCircuitCountForTesting() {
  return gSyncPopupGeometryShortCircuitCount.load();
}

void OverlayPopupController::setTriggerModes(Triggers value) {
  if (triggerModes_ == value) {
    return;
  }
  triggerModes_ = value;

  if (!hasTrigger(Trigger::Hover)) {
    setReasonOpen(InternalOpenReason::Hover, false);
    resetHoverInteraction();
  }
  if (!hasTrigger(Trigger::Focus)) {
    setReasonOpen(InternalOpenReason::Focus, false);
    focusTriggerActive_ = false;
    focusPopupActive_ = false;
  }
  if (!hasTrigger(Trigger::Click)) {
    setReasonOpen(InternalOpenReason::Click, false);
    triggerPressActive_ = false;
    triggerKeyPressActive_ = false;
  }
  if (!hasTrigger(Trigger::ContextMenu)) {
    setReasonOpen(InternalOpenReason::ContextMenu, false);
    contextMenuGlobalPos_.reset();
  }

  updatePopupVisibility(true, VisibilityUpdateSource::InternalState);
}

void OverlayPopupController::setVisibilityMode(VisibilityMode value) {
  if (visibilityMode_ == value) {
    return;
  }

  visibilityMode_ = value;
  resetHoverInteraction();
  if (visibilityMode_ == VisibilityMode::External) {
    clearAllOpenReasons();
    return;
  }

  clearAllOpenReasons();
  if (popupVisible_) {
    setReasonOpen(InternalOpenReason::Programmatic, true);
  }
}

void OverlayPopupController::tracePopup(const char* event, int detail) const {
  if (!popupLog().isDebugEnabled() || !delegate_) {
    return;
  }
  const auto* anchor = delegate_->popupAnchorWidget();
  const auto* scope = delegate_->popupScopeWindow();
  const auto* surface = delegate_->popupSurfaceWidget();
  qCDebug(popupLog) << event << "detail" << detail << "anchor"
                    << (anchor ? anchor->objectName() : QString()) << "anchor_local_rect"
                    << PopupWidgetRect::whole(anchor).visible().rect << "scope"
                    << (scope ? scope->objectName() : QString()) << "scope_local_rect"
                    << PopupWidgetRect::whole(scope).rect << "requested" << popupVisible_
                    << "actual" << (surface && surface->isVisible()) << "disabled" << disabled_
                    << "has_content" << delegate_->popupHasContent() << "hover_inside"
                    << static_cast<int>(hoverState_) << "hover_open" << openByHover_ << "cursor"
                    << QCursor::pos() << "buttons" << QApplication::mouseButtons() << "grabber"
                    << QWidget::mouseGrabber() << "active_popup"
                    << QApplication::activePopupWidget() << "modal"
                    << QApplication::activeModalWidget();
}

void OverlayPopupController::setPopupVisible(bool value) {
  const QPointer<OverlayPopupController> lifetime(this);
  tracePopup("visibility.request", value);
  if (!value) {
    cancelPopupRelayout();
    cancelTimingTask(this, QString::fromLatin1(kFocusRecheckTaskKey));
  }
  if (visibilityMode_ == VisibilityMode::External) {
    clearAllOpenReasons();
    if (!value) {
      resetHoverInteraction();
    }
    setPopupVisibleInternal(value, true);
  } else {
    if (value) {
      setReasonOpen(InternalOpenReason::Programmatic, true);
    } else {
      resetHoverInteraction();
      clearAllOpenReasons();
    }
    updatePopupVisibility(true, VisibilityUpdateSource::InternalState);
  }
  if (lifetime && value && popupVisible_ && pendingPopupVisible_ != false) {
    reconcileHoverFromCursor();
  }
}

void OverlayPopupController::showForHover() {
  if (visibilityMode_ != VisibilityMode::Automatic || !hasTrigger(Trigger::Hover) || disabled_ ||
      !delegate_) {
    return;
  }
  const QPointer<OverlayPopupController> lifetime(this);
  cancelTimingTask(this, QString::fromLatin1(kHoverTransitionTaskKey));
  ++hoverGeneration_;
  setReasonOpen(InternalOpenReason::Programmatic, false);
  finishHoverOpen(false);
  if (lifetime) {
    reconcileHoverFromCursor();
  }
}

void OverlayPopupController::setDisabled(bool value) {
  if (disabled_ == value) {
    return;
  }
  disabled_ = value;
  if (disabled_) {
    resetHoverInteraction();
    clearAllOpenReasons();
  }
  updatePopupVisibility(true, VisibilityUpdateSource::InternalState);
}

void OverlayPopupController::setMouseEnterDelayMs(int value) {
  mouseEnterDelayMs_ = std::max(0, value);
}

void OverlayPopupController::setMouseLeaveDelayMs(int value) {
  mouseLeaveDelayMs_ = std::max(0, value);
}

void OverlayPopupController::setHoverCloseHeld(bool held) {
  if (hoverCloseHeld_ == held) return;
  hoverCloseHeld_ = held;
  if (held) {
    cancelTimingTask(this, QString::fromLatin1(kHoverTransitionTaskKey));
    ++hoverGeneration_;
    hoverState_ = HoverState::Inside;
    setReasonOpen(InternalOpenReason::Hover, true);
  } else if (popupVisible_) {
    scheduleHoverReconcile();
  }
}

void OverlayPopupController::anchorWidgetChanged() {
  resetHoverInteraction();
  clearTriggerWatchers();
  markAnchorScrollWatchersDirty();
  refreshTriggerWatchers();
  if (popupVisible_) {
    schedulePopupRelayout(true);
  }
  syncPopupTooltipRoute();
  updatePopupVisibility(true, VisibilityUpdateSource::InternalState);
}

void OverlayPopupController::popupSurfaceChanged() {
  invalidatePopupGeometry();
  setPopupInteractionHostOpen(this, popupVisible_);
  if (!delegate_ || !delegate_->popupSurfaceWidget()) {
    focusPopupActive_ = false;
  }
  if (popupVisible_) {
    schedulePopupRelayout(true);
  }
  syncPopupTooltipRoute();
}

void OverlayPopupController::popupContentChanged(bool emitSignal) {
  invalidatePopupGeometry();
  updatePopupVisibility(emitSignal, VisibilityUpdateSource::InternalState);
}

void OverlayPopupController::refreshVisiblePopup() {
  invalidatePopupGeometry();
  if (!popupVisible_ || pendingPopupVisible_ == false || !delegate_) {
    return;
  }
  noteGeometryActivity();
  if (!preparePopupSurface()) {
    return;
  }
  syncPreparedPopupVisibility();
}

void OverlayPopupController::invalidatePopupGeometry() { resetGeometrySyncSnapshot(); }

void OverlayPopupController::nativeSurfaceChanged() {
  resetGeometrySyncSnapshot();
  if (!popupVisible_ || !delegate_ || !hasSurfaceShowGuard()) {
    return;
  }
  const QPointer<OverlayPopupController> lifetime(this);
  applySurfaceVisibility(delegate_->popupSurfaceWidget(), false, false);
  if (!lifetime) {
    return;
  }
  schedulePopupRelayout(true);
}
bool OverlayPopupController::eventFilter(QObject* watched, QEvent* event) {
  if (!watched || !event) {
    return QObject::eventFilter(watched, event);
  }
  if (event->type() == QEvent::WinIdChange && delegate_ &&
      watched == delegate_->popupSurfaceWidget() && hasSurfaceShowGuard()) {
    nativeSurfaceChanged();
    return false;
  }
  // Application observation is for input and lifecycle transitions only. Avoid
  // walking widget ancestry for paints, timers, animation ticks and meta calls.
  switch (event->type()) {
    case QEvent::Enter:
    case QEvent::Leave:
    case QEvent::HoverEnter:
    case QEvent::HoverLeave:
    case QEvent::HoverMove:
    case QEvent::MouseMove:
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonRelease:
    case QEvent::MouseButtonDblClick:
    // The shadow handler forwards wheel input to widgets behind embedded popups.
    case QEvent::Wheel:
    case QEvent::FocusIn:
    case QEvent::FocusOut:
    case QEvent::KeyPress:
    case QEvent::KeyRelease:
    case QEvent::ContextMenu:
    case QEvent::Show:
    case QEvent::Hide:
    case QEvent::Destroy:
    case QEvent::EnabledChange:
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::ParentChange:
    case QEvent::ParentAboutToChange:
    case QEvent::ZOrderChange:
    case QEvent::LayoutRequest:
    case QEvent::UngrabMouse:
    case QEvent::WindowActivate:
    case QEvent::ApplicationDeactivate:
    case QEvent::ApplicationStateChange:
      break;
    default:
      return false;
  }

  const QPointer<OverlayPopupController> lifetime(this);
  const QPointer<QObject> receiver(watched);
  handleHoverEvent(watched, event);
  // A hover exit may release factory content while Qt is dispatching to it.
  // Consuming that event is required before Qt resumes delivery to its receiver.
  if (!receiver) return true;
  if (!lifetime) return false;
  const QEvent::Type eventType = event->type();
  if (watchedByTrigger(watched)) {
    const bool watchedIsAnchor = watched == popupAnchorWidget();
    switch (eventType) {
      case QEvent::FocusIn:
        focusTriggerActive_ = true;
        if (hasTrigger(Trigger::Focus)) {
          setReasonOpen(InternalOpenReason::Focus, true);
          updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
        }
        break;
      case QEvent::FocusOut:
        handleTriggerFocusOutDeferred();
        break;
      case QEvent::MouseButtonPress:
        handleTriggerPress(watched, event);
        break;
      case QEvent::MouseButtonRelease:
        handleTriggerRelease(watched, event);
        break;
      case QEvent::KeyPress:
        handleTriggerKeyPress(event);
        break;
      case QEvent::KeyRelease:
        handleTriggerKeyRelease(event);
        break;
      case QEvent::ContextMenu:
        handleTriggerContextMenu(event);
        break;
      case QEvent::Move:
      case QEvent::Resize:
      case QEvent::Show:
        if (popupVisible_ && watchedIsAnchor) {
          if (QApplication::mouseButtons() == Qt::NoButton) {
            schedulePopupRelayout(true);
          }
        }
        break;
      case QEvent::ParentChange:
      case QEvent::ParentAboutToChange:
        if (watchedIsAnchor) {
          markAnchorScrollWatchersDirty();
        }
        if (popupVisible_ && watchedIsAnchor) {
          if (QApplication::mouseButtons() == Qt::NoButton) {
            schedulePopupRelayout(true);
          }
        }
        break;
      case QEvent::Hide:
        if (watchedIsAnchor) {
          triggerPressActive_ = false;
          triggerKeyPressActive_ = false;
          if (popupVisible_) {
            clearAllOpenReasons();
            updatePopupVisibility(true, VisibilityUpdateSource::InternalState);
          }
        }
        break;
      default:
        break;
    }
  } else if (watchedByPopup(watched)) {
    if (handlePopupShadowPointerEvent(event)) {
      return true;
    }
    switch (eventType) {
      case QEvent::LayoutRequest:
        if (popupVisible_ && watched == (delegate_ ? delegate_->popupSurfaceWidget() : nullptr)) {
          schedulePopupRelayout(false);
        }
        break;
      case QEvent::FocusIn:
        focusPopupActive_ = true;
        if (hasTrigger(Trigger::Focus)) {
          setReasonOpen(InternalOpenReason::Focus, true);
          updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
        }
        break;
      case QEvent::FocusOut:
        handleTriggerFocusOutDeferred();
        break;
      case QEvent::KeyPress: {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (keyEvent->key() == Qt::Key_Escape &&
            (popupVisible_ || hoverState_ != HoverState::Outside)) {
          clearAllOpenReasons();
          updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
          keyEvent->accept();
        }
        break;
      }
      case QEvent::Hide:
        if (popupVisible_ && delegate_ && (!applyingSurfaceVisibility_ || !hasSurfaceShowGuard()) &&
            watched == delegate_->popupSurfaceWidget()) {
          clearAllOpenReasons();
          setPopupVisibleInternal(false, true);
        }
        break;
      default:
        break;
    }
  }

  return !receiver;
}

void OverlayPopupController::setReasonOpen(InternalOpenReason reason, bool enabled) {
  switch (reason) {
    case InternalOpenReason::Hover:
      openByHover_ = enabled;
      break;
    case InternalOpenReason::Focus:
      openByFocus_ = enabled;
      break;
    case InternalOpenReason::Click:
      openByClick_ = enabled;
      break;
    case InternalOpenReason::ContextMenu:
      openByContextMenu_ = enabled;
      if (!enabled) {
        contextMenuGlobalPos_.reset();
      }
      break;
    case InternalOpenReason::Programmatic:
      openByProgrammatic_ = enabled;
      break;
  }
}

bool OverlayPopupController::reasonOpen(InternalOpenReason reason) const {
  switch (reason) {
    case InternalOpenReason::Hover:
      return openByHover_;
    case InternalOpenReason::Focus:
      return openByFocus_;
    case InternalOpenReason::Click:
      return openByClick_;
    case InternalOpenReason::ContextMenu:
      return openByContextMenu_;
    case InternalOpenReason::Programmatic:
      return openByProgrammatic_;
  }
  return false;
}

void OverlayPopupController::clearAllOpenReasons() {
  resetHoverInteraction();
  openByFocus_ = false;
  openByClick_ = false;
  openByContextMenu_ = false;
  openByProgrammatic_ = false;
  triggerPressActive_ = false;
  triggerKeyPressActive_ = false;
  contextMenuGlobalPos_.reset();
}

bool OverlayPopupController::hasTrigger(Trigger trigger) const {
  return triggerModes_.testFlag(trigger);
}

bool OverlayPopupController::shouldBeOpen() const {
  if (!delegate_ || disabled_ || !delegate_->popupHasContent()) {
    return false;
  }
  return openByHover_ || openByFocus_ || openByClick_ || openByContextMenu_ || openByProgrammatic_;
}

QPoint OverlayPopupController::cursorGlobalPos() const {
  return cursorPositionProvider_ ? cursorPositionProvider_() : QCursor::pos();
}

QRect OverlayPopupController::resolvedAnchorRect(QWidget* coordinateWidget,
                                                 QScreen** screen) const {
  QWidget* anchor = popupAnchorWidget();
  if (contextMenuGlobalPos_.has_value() && reasonOpen(InternalOpenReason::ContextMenu)) {
    const QPoint point = contextMenuGlobalPos_.value();
    if (screen) {
      *screen = popupScreenForGlobalPos(anchor, point);
    }
    return QRect(coordinateWidget ? coordinateWidget->mapFromGlobal(point) : point, QSize(1, 1));
  }
  if (!delegate_ || !anchor) {
    return {};
  }
  const auto local =
      PopupWidgetRect{anchor, delegate_->popupAnchorLocalRect().value_or(anchor->rect())}.visible();
  if (!local.rect.isValid()) {
    return {};
  }
  if (coordinateWidget) {
    return local.mappedTo(coordinateWidget);
  }
  // Transient tooltips deliberately retain their captured placement until the
  // next explicit anchor update. Visibility is still checked in local space.
  const auto snapshot = delegate_->popupAnchorScreenSnapshot().value_or(local.onScreen());
  if (screen) {
    *screen = snapshot.screen;
  }
  return snapshot.screen ? snapshot.rect : QRect();
}

bool OverlayPopupController::triggerContainsGlobalPos(const QPoint& globalPos) const {
  if (!delegate_) {
    return false;
  }

  QWidget* trigger = popupTriggerWidget();
  if (!trigger) {
    return false;
  }
  return PopupWidgetRect{trigger, delegate_->popupTriggerLocalRect().value_or(trigger->rect())}
      .visible()
      .containsGlobalPos(globalPos);
}

bool OverlayPopupController::hoverRegionContainsGlobalPos(const QPoint& globalPos,
                                                          const QWidget* target) const {
  QWidget* trigger = popupTriggerWidget();
  QWidget* popup = delegate_ ? delegate_->popupSurfaceWidget() : nullptr;
  const bool inPopup = pointerTargetEligible(target, popup);
  const bool inPopupBody = popupInteractiveContainsGlobalPos(popup, globalPos);
  const bool inTrigger = trigger && trigger->isEnabled() && triggerContainsGlobalPos(globalPos);
  if (inTrigger && inPopup && !inPopupBody) {
    // widgetAt() sees the rectangular popup window, not its native transparent
    // shadow hit test. Resolve the underlying scope child just as shadow clicks
    // do: opening our own surface must not invalidate hover on the trigger.
    // Exclude an embedded surface too, while retaining sibling occlusion checks.
    // childAt already excludes tool windows; do not change their native flags.
    const bool excludeEmbeddedSurface = !popup->isWindow();
    if (excludeEmbeddedSurface) popup->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    target = pointerTargetWithin(trigger->window(), globalPos);
    if (excludeEmbeddedSurface) popup->setAttribute(Qt::WA_TransparentForMouseEvents, false);
  }
  return (inTrigger && pointerTargetEligible(target, trigger)) || (inPopup && inPopupBody) ||
         popupDescendantContainsPointer(this, target, globalPos);
}

const QWidget* OverlayPopupController::resolvedHoverTarget(const QPoint& globalPos,
                                                           const QWidget* target) const {
  // The event receiver is the input target Qt actually delivered to. A later
  // widgetAt() can return a tooltip or a sibling popup's rectangular shadow,
  // even though native hit testing delivered input to the button underneath.
  // Reuse that delivered target only while the pointer remains unchanged and
  // the queried window does not accept input at this position.
  const QWidget* targetWindow = target ? target->window() : nullptr;
  const auto* surface = dynamic_cast<const OverlayPopupSurface*>(targetWindow);
  const bool transparentTarget =
      targetWindow && (targetWindow->windowFlags().testFlag(Qt::WindowTransparentForInput) ||
                       (surface && !surface->containsInteractiveGlobalPos(globalPos)));
  if ((target && !transparentTarget) || QWidget::mouseGrabber() || !lastHoverEventWindow_ ||
      lastHoverEventPosition_ != globalPos) {
    return target;
  }
  QWidget* scope = lastHoverEventWindow_;
  if (!scope || !pointerRegionContains(scope, scope->rect(), globalPos)) return target;
  return pointerTargetWithin(scope, globalPos);
}

void OverlayPopupController::handleHoverEvent(QObject* watched, QEvent* event) {
  if (!hasTrigger(Trigger::Hover) || disabled_ || !delegate_) return;
  auto* widget = qobject_cast<QWidget*>(watched);
  QWidget* trigger = popupTriggerWidget();
  QWidget* popup = delegate_->popupSurfaceWidget();
  const bool active = hoverState_ != HoverState::Outside;
  if (event->type() == QEvent::ApplicationDeactivate ||
      (event->type() == QEvent::ApplicationStateChange &&
       QGuiApplication::applicationState() != Qt::ApplicationActive)) {
    resetHoverInteraction();
    updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
    return;
  }
  if (!widget || !trigger) return;
  const bool inTrigger = pointerInWidgetTree(widget, trigger);
  const bool inPopup = pointerInWidgetTree(widget, popup);
  switch (event->type()) {
    case QEvent::Enter:
    case QEvent::HoverEnter:
    case QEvent::MouseMove:
    case QEvent::HoverMove:
      if (active || inTrigger || inPopup) {
        if (const auto position = pointerEventGlobalPosition(widget, event)) {
          QWidget* target = QWidget::mouseGrabber() ? pointerTargetProvider_(*position)
                                                    : pointerTargetWithin(widget, *position);
          if (pointerInWidgetTree(target, trigger) || pointerInWidgetTree(target, popup)) {
            lastHoverEventWindow_ = target->window();
            lastHoverEventPosition_ = *position;
          } else if (target &&
                     !target->window()->windowFlags().testFlag(Qt::WindowTransparentForInput)) {
            lastHoverEventWindow_.clear();
          }
          transitionHover(
              hoverRegionContainsGlobalPos(*position, resolvedHoverTarget(*position, target)));
        }
      }
      break;
    case QEvent::Leave:
    case QEvent::HoverLeave:
      // Child boundaries do not end a trigger or popup hover session.
      if (widget == trigger || widget == popup) scheduleHoverReconcile();
      break;
    case QEvent::Hide:
    case QEvent::EnabledChange:
    case QEvent::Destroy:
      if (widget == trigger &&
          (!trigger->isVisible() || !trigger->isEnabled() || event->type() == QEvent::Destroy)) {
        resetHoverInteraction();
        updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
        break;
      }
      [[fallthrough]];
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::Show:
    case QEvent::ParentChange:
    case QEvent::ZOrderChange:
    case QEvent::UngrabMouse:
    case QEvent::WindowActivate:
      if (inTrigger || inPopup || pointerInWidgetTree(trigger, widget) ||
          (active && widget->window() == trigger->window()))
        scheduleHoverReconcile();
      break;
    default:
      break;
  }
}

void OverlayPopupController::scheduleHoverReconcile() {
  // Keep the first queued check. Relayout can raise the popup while an earlier
  // timing-hub batch is dispatching; replacing this task would starve it.
  if (hoverReconcileQueued_) return;
  hoverReconcileQueued_ = true;
  deferTimingTask(this, QString::fromLatin1(kHoverReconcileTaskKey), [this]() {
    hoverReconcileQueued_ = false;
    reconcileHoverFromCursor();
  });
}

void OverlayPopupController::reconcileHoverFromCursor() {
  if (!hasTrigger(Trigger::Hover) || disabled_ || !delegate_) return;
  const QPoint position = cursorGlobalPos();
  transitionHover(hoverRegionContainsGlobalPos(
      position, resolvedHoverTarget(position, pointerTargetProvider_(position))));
}

void OverlayPopupController::transitionHover(bool inside) {
  if (hoverCloseHeld_) return;
  if (inside) {
    if (hoverState_ == HoverState::Inside || hoverState_ == HoverState::WaitingToOpen) return;
    if (openByHover_) {
      cancelTimingTask(this, QString::fromLatin1(kHoverTransitionTaskKey));
      ++hoverGeneration_;
      hoverState_ = HoverState::Inside;
    } else {
      scheduleHoverOpen();
    }
  } else if (hoverState_ != HoverState::Outside && hoverState_ != HoverState::WaitingToClose) {
    scheduleHoverClose();
  }
}

void OverlayPopupController::scheduleHoverOpen() {
  cancelTimingTask(this, QString::fromLatin1(kHoverTransitionTaskKey));
  hoverState_ = HoverState::WaitingToOpen;
  const quint64 generation = ++hoverGeneration_;
  if (mouseEnterDelayMs_ == 0) {
    finishHoverOpen(false);
  } else {
    scheduleTimingTask(this, QString::fromLatin1(kHoverTransitionTaskKey), mouseEnterDelayMs_,
                       [this, generation]() {
                         if (generation == hoverGeneration_) finishHoverOpen();
                       });
  }
}

void OverlayPopupController::scheduleHoverClose() {
  cancelTimingTask(this, QString::fromLatin1(kHoverTransitionTaskKey));
  hoverState_ = HoverState::WaitingToClose;
  const quint64 generation = ++hoverGeneration_;
  if (mouseLeaveDelayMs_ == 0) {
    finishHoverClose(false);
  } else {
    scheduleTimingTask(this, QString::fromLatin1(kHoverTransitionTaskKey), mouseLeaveDelayMs_,
                       [this, generation]() {
                         if (generation == hoverGeneration_) finishHoverClose();
                       });
  }
}

void OverlayPopupController::finishHoverOpen(bool recheck) {
  if (!hasTrigger(Trigger::Hover) || disabled_ || !delegate_) {
    resetHoverInteraction();
    return;
  }
  if (recheck) {
    const QPoint position = cursorGlobalPos();
    if (!hoverRegionContainsGlobalPos(
            position, resolvedHoverTarget(position, pointerTargetProvider_(position)))) {
      hoverState_ = HoverState::Outside;
      return;
    }
  }
  hoverState_ = HoverState::Inside;
  setReasonOpen(InternalOpenReason::Hover, true);
  updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
}

void OverlayPopupController::finishHoverClose(bool recheck) {
  if (!hasTrigger(Trigger::Hover) || disabled_ || !delegate_) {
    resetHoverInteraction();
    return;
  }
  if (recheck) {
    const QPoint position = cursorGlobalPos();
    if (hoverRegionContainsGlobalPos(
            position, resolvedHoverTarget(position, pointerTargetProvider_(position)))) {
      transitionHover(true);
      return;
    }
  }
  hoverState_ = HoverState::Outside;
  setReasonOpen(InternalOpenReason::Hover, false);
  updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
}

void OverlayPopupController::resetHoverInteraction() {
  hoverCloseHeld_ = false;
  ++hoverGeneration_;
  hoverReconcileQueued_ = false;
  cancelTimingTask(this, QString::fromLatin1(kHoverTransitionTaskKey));
  cancelTimingTask(this, QString::fromLatin1(kHoverReconcileTaskKey));
  hoverState_ = HoverState::Outside;
  lastHoverEventWindow_.clear();
  setReasonOpen(InternalOpenReason::Hover, false);
}

void OverlayPopupController::noteGeometryActivity() {
  if (!popupVisible_) {
    return;
  }
  const qint64 now = timingNowMs();
  const qint64 nextDeadline = now + kGeometryFrameSyncTailMs;
  if (nextDeadline <= geometryFrameSyncDeadlineMs_) {
    return;
  }
  geometryFrameSyncDeadlineMs_ = nextDeadline;
  if (!geometryFrameSyncSubscribed_) {
    refreshGeometryFrameSync();
  }
}

void OverlayPopupController::schedulePopupRelayout(bool extendFrameTail) {
  if (!popupVisible_) {
    return;
  }
  if (popupRelayoutQueued_) {
    return;
  }
  if (extendFrameTail) {
    noteGeometryActivity();
  }
  popupRelayoutQueued_ = true;
  QWidget* scope = popupScopeWindow();
  if (!scope) {
    popupRelayoutQueuedScope_.clear();
    deferTimingTask(this, QString::fromLatin1(kPopupRelayoutTaskKey), [this]() {
      popupRelayoutQueued_ = false;
      popupRelayoutFromHost();
    });
    return;
  }

  auto& pending = pendingScopeRelayouts();
  ensureScopeRelayoutDestroyedWatcher(scope);
  popupRelayoutQueuedScope_ = scope;
  PendingRelayoutList& queuedSet = pending[scope];
  pruneDeadPendingRelayouts(&queuedSet);
  const bool shouldScheduleScopeTask = queuedSet.isEmpty();
  if (!pendingRelayoutListContains(queuedSet, this)) {
    queuedSet.append(this);
  }
  if (!shouldScheduleScopeTask) {
    return;
  }
  deferTimingTask(scope, QString::fromLatin1(kScopePopupRelayoutTaskKey), [scope]() {
    auto& pendingMap = pendingScopeRelayouts();
    PendingRelayoutList queued = pendingMap.take(scope);
    pruneDeadPendingRelayouts(&queued);
    clearScopeRelayoutDestroyedWatcherIfUnused(scope);
    if (queued.isEmpty()) {
      return;
    }
    for (const QPointer<OverlayPopupController>& controller : queued) {
      if (!controller) {
        continue;
      }
      controller->popupRelayoutQueued_ = false;
      controller->popupRelayoutQueuedScope_.clear();
      if (!controller->popupVisible_) {
        continue;
      }
      controller->popupRelayoutFromHost();
    }
  });
}

void OverlayPopupController::cancelPopupRelayout() {
  popupRelayoutQueued_ = false;
  QWidget* queuedScope = popupRelayoutQueuedScope_.data();
  popupRelayoutQueuedScope_.clear();
  if (queuedScope) {
    removeControllerFromPendingScopeRelayouts(this, queuedScope);
  }
  cancelTimingTask(this, QString::fromLatin1(kPopupRelayoutTaskKey));
}

void OverlayPopupController::refreshGeometryFrameSync() {
  if (!popupVisible_ || timingNowMs() >= geometryFrameSyncDeadlineMs_) {
    geometryFrameSyncDeadlineMs_ = -1;
    geometryFrameSyncSubscribed_ = false;
    clearFrameSubscription(this, QString::fromLatin1(kGeometryFrameSyncTaskKey));
    return;
  }
  if (geometryFrameSyncSubscribed_) {
    return;
  }

  geometryFrameSyncSubscribed_ = true;
  setFrameSubscription(this, QString::fromLatin1(kGeometryFrameSyncTaskKey), true,
                       [this](qint64 nowMs, qint64) {
                         if (!popupVisible_) {
                           geometryFrameSyncDeadlineMs_ = -1;
                           refreshGeometryFrameSync();
                           return;
                         }
                         schedulePopupRelayout(false);
                         if (nowMs >= geometryFrameSyncDeadlineMs_) {
                           geometryFrameSyncDeadlineMs_ = -1;
                           refreshGeometryFrameSync();
                         }
                       });
}
void OverlayPopupController::resetGeometrySyncSnapshot() {
  geometrySyncParent_.clear();
  geometrySyncAnchorRect_ = QRect();
  geometrySyncBounds_ = QRect();
  geometrySyncPopupSize_ = QSize();
  geometrySyncPlacement_ = OverlayPopupPlacement::Top;
  geometrySyncLayerMode_ = AdPopupLayerMode::InWindow;
  geometrySyncAutoAdjustOverflow_ = true;
  geometrySyncPopupOffset_ = 0;
  geometrySyncArrowPointAtCenter_ = false;
  geometrySyncArrowOffsetHorizontal_ = 0;
  geometrySyncArrowOffsetVertical_ = 0;
  geometrySyncSnapshotValid_ = false;
}

void OverlayPopupController::markAnchorScrollWatchersDirty() {
  anchorScrollWatchersDirty_ = true;
  nextAnchorScrollWatchersRefreshMs_ = 0;
}

void OverlayPopupController::refreshAnchorScrollBarWatchers() {
  if (!popupVisible_) {
    clearAnchorScrollBarWatchers();
    return;
  }

  QWidget* anchor = popupAnchorWidget();
  if (!anchor) {
    clearAnchorScrollBarWatchers();
    return;
  }
  QWidget* scope = popupScopeWindow();

  const qint64 now = timingNowMs();
  if (!anchorScrollWatchersDirty_ && watchedScrollAnchor_ == anchor &&
      watchedScrollScope_ == scope && now < nextAnchorScrollWatchersRefreshMs_) {
    return;
  }
  watchedScrollAnchor_ = anchor;
  watchedScrollScope_ = scope;

  QSet<QScrollBar*> nextScrollBars;
  QWidget* cursor = anchor;
  while (cursor) {
    if (auto* scrollArea = qobject_cast<QAbstractScrollArea*>(cursor)) {
      if (QScrollBar* verticalBar = scrollArea->verticalScrollBar()) {
        nextScrollBars.insert(verticalBar);
      }
      if (QScrollBar* horizontalBar = scrollArea->horizontalScrollBar()) {
        nextScrollBars.insert(horizontalBar);
      }
    }
    if (scope && cursor == scope) {
      break;
    }
    cursor = cursor->parentWidget();
  }

  for (auto it = watchedAnchorScrollBars_.begin(); it != watchedAnchorScrollBars_.end();) {
    QScrollBar* bar = it.key();
    if (!bar || !nextScrollBars.contains(bar)) {
      QObject::disconnect(it.value().valueChanged);
      QObject::disconnect(it.value().destroyed);
      it = watchedAnchorScrollBars_.erase(it);
      continue;
    }
    ++it;
  }

  for (QScrollBar* bar : nextScrollBars) {
    if (!bar || watchedAnchorScrollBars_.contains(bar)) {
      continue;
    }

    ScrollBarWatch watch;
    watch.valueChanged = QObject::connect(bar, &QScrollBar::valueChanged, this,
                                          [this](int) { schedulePopupRelayout(true); });
    watch.destroyed = QObject::connect(bar, &QObject::destroyed, this, [this, bar]() {
      auto it = watchedAnchorScrollBars_.find(bar);
      if (it == watchedAnchorScrollBars_.end()) {
        return;
      }
      QObject::disconnect(it.value().valueChanged);
      QObject::disconnect(it.value().destroyed);
      watchedAnchorScrollBars_.erase(it);
    });
    watchedAnchorScrollBars_.insert(bar, watch);
  }

  anchorScrollWatchersDirty_ = false;
  nextAnchorScrollWatchersRefreshMs_ = now + kAnchorScrollWatchersRefreshIntervalMs;
}

void OverlayPopupController::clearAnchorScrollBarWatchers() {
  for (auto it = watchedAnchorScrollBars_.begin(); it != watchedAnchorScrollBars_.end(); ++it) {
    QObject::disconnect(it.value().valueChanged);
    QObject::disconnect(it.value().destroyed);
  }
  watchedAnchorScrollBars_.clear();
  watchedScrollAnchor_.clear();
  watchedScrollScope_.clear();
  markAnchorScrollWatchersDirty();
}

void OverlayPopupController::emitVisibilityRequest(bool requestedVisible) {
  if (visibilityMode_ != VisibilityMode::External || !delegate_) {
    return;
  }
  if (requestedVisible && (disabled_ || !delegate_->popupHasContent())) {
    return;
  }
  if (requestedVisible == popupVisible_) {
    return;
  }
  emit popupVisibilityRequested(requestedVisible);
}

void OverlayPopupController::updatePopupVisibility(bool emitSignal, VisibilityUpdateSource source) {
  const bool shouldOpen = shouldBeOpen();
  if (visibilityMode_ == VisibilityMode::External) {
    if (!emitSignal || source != VisibilityUpdateSource::UserInteraction) {
      return;
    }
    emitVisibilityRequest(shouldOpen);
    return;
  }
  setPopupVisibleInternal(shouldOpen, emitSignal);
}

void OverlayPopupController::setPopupVisibleInternal(bool visible, bool emitSignal) {
  if (!delegate_) {
    return;
  }
  if (updatingPopupVisible_) {
    // QWidget show/hide events are synchronous and can request the opposite
    // state before the current surface transition has finished.
    if (pendingPopupVisible_.has_value() && pendingPopupVisible_.value() == visible) {
      pendingPopupVisibleEmitSignal_ = pendingPopupVisibleEmitSignal_ || emitSignal;
    } else {
      pendingPopupVisible_ = visible;
      pendingPopupVisibleEmitSignal_ = emitSignal;
    }
    return;
  }
  updatingPopupVisible_ = true;
  const QPointer<OverlayPopupController> lifetime(this);

  if (popupVisible_ == visible) {
    if (popupVisible_) {
      setPopupInteractionHostOpen(this, true);
      refreshAnchorScrollBarWatchers();
      noteGeometryActivity();
      if (!preparePopupSurface()) {
        return;
      }
      syncPreparedPopupVisibility();
      if (!lifetime) {
        return;
      }
    }
    syncPopupTooltipRoute();
    finishPopupVisibilityUpdate();
    return;
  }

  tracePopup("visibility.transition", visible);
  popupVisible_ = visible;
  setPopupInteractionHostOpen(this, popupVisible_);
  refreshAnchorScrollBarWatchers();
  noteGeometryActivity();
  if (popupVisible_) {
    // Owners must retain their editing session before preparing or showing a
    // native popup can transfer focus. Visibility observers run after the show.
    emit popupOpening();
    if (!lifetime) {
      return;
    }
    if (pendingPopupVisible_ == false) {
      finishPopupVisibilityUpdate();
      return;
    }
    if (!preparePopupSurface()) {
      return;
    }
    if (pendingPopupVisible_ == false) {
      finishPopupVisibilityUpdate();
      return;
    }
    if (auto* guard = AdPopupSurfaceGuard::forScope(popupScopeWindow())) {
      emit guard->surfaceRequested(delegate_->popupSurfaceWidget());
      if (!lifetime) {
        return;
      }
    }
    syncPreparedPopupVisibility();
    if (!lifetime) {
      return;
    }
    if (pendingPopupVisible_ == false) {
      finishPopupVisibilityUpdate();
      return;
    }
  } else {
    cancelPopupRelayout();
    geometryFrameSyncDeadlineMs_ = -1;
    refreshGeometryFrameSync();
    resetGeometrySyncSnapshot();
    clearAnchorScrollBarWatchers();
    resetHoverInteraction();
    applySurfaceVisibility(delegate_->popupSurfaceWidget(), false, false);
    if (!lifetime) {
      return;
    }
    if (delegate_->popupReleaseOnHide()) {
      delegate_->popupReleaseSurface();
      if (!lifetime) {
        return;
      }
    } else if (popupUsesTopLevelToolLayer()) {
      releaseTopLevelToolResourcesOnHide(delegate_->popupSurfaceWidget());
    }
  }

  if (emitSignal) {
    emit popupVisibleChanged(popupVisible_);
    if (!lifetime) {
      return;
    }
  }
  tracePopup("visibility.applied");
  syncPopupTooltipRoute();
  finishPopupVisibilityUpdate();
}

void OverlayPopupController::finishPopupVisibilityUpdate() {
  updatingPopupVisible_ = false;
  if (!pendingPopupVisible_.has_value()) {
    return;
  }

  const bool pendingVisible = pendingPopupVisible_.value();
  const bool pendingEmitSignal = pendingPopupVisibleEmitSignal_;
  pendingPopupVisible_.reset();
  pendingPopupVisibleEmitSignal_ = false;
  setPopupVisibleInternal(pendingVisible, pendingEmitSignal);
}

bool OverlayPopupController::preparePopupSurface() {
  if (pendingPopupVisible_ == false) {
    return true;
  }
  const QPointer<OverlayPopupController> lifetime(this);
  delegate_->popupEnsureSurface();
  if (!lifetime) {
    return false;
  }
  if (pendingPopupVisible_ != false) {
    delegate_->popupPrepareToShow();
  }
  return !lifetime.isNull();
}

void OverlayPopupController::syncPreparedPopupVisibility() {
  const QPointer<OverlayPopupController> lifetime(this);
  const QPointer<QWidget> popup = delegate_ ? delegate_->popupSurfaceWidget() : nullptr;
  if (!delegate_ || !popupVisible_ || pendingPopupVisible_ == false || !popup) {
    return;
  }

  // popupPrepareToShow() has already polished and activated the popup's
  // content chain. Repeating a recursive polish/layout pass here makes every
  // open pay for the same tree twice.
  const bool canShowPopup = syncPopupGeometry();
  if (!lifetime || !popup) {
    return;
  }
  applySurfaceVisibility(popup, canShowPopup, true);
  if (!lifetime || !popup || !canShowPopup || !popup->isVisible()) {
    return;
  }

  // Showing can change the size hint, but the tree was fully prepared by the first pass.
  const bool updatedCanShowPopup = syncPopupGeometry();
  if (!lifetime || !popup) {
    return;
  }
  applySurfaceVisibility(popup, updatedCanShowPopup, true);
  if (!lifetime || !popup) {
    return;
  }
  if (updatedCanShowPopup && popup->isVisible()) {
    if (popupUsesInWindowLayer()) {
      popup->update();
    } else {
      popup->repaint();
    }
  }
}

void OverlayPopupController::applySurfaceVisibility(QWidget* popup, bool shouldShow,
                                                    bool raiseWhenShowing) {
  const QPointer<OverlayPopupController> lifetime(this);
  const QPointer<QWidget> guardedPopup(popup);
  if (shouldShow) {
    const auto surfaceCanStillOpen = [&]() {
      return lifetime && guardedPopup && popupVisible_ && pendingPopupVisible_ != false &&
             delegate_ && delegate_->popupSurfaceWidget() == guardedPopup;
    };
    if (!surfaceCanStillOpen()) return;
    shouldShow = delegate_->popupSurfaceCanShow();
    if (!surfaceCanStillOpen()) return;
    if (shouldShow && popupUsesTopLevelToolLayer()) {
      if (auto* guard = AdPopupSurfaceGuard::forScope(popupScopeWindow())) {
        shouldShow = guard->canShow(popup);
        if (!surfaceCanStillOpen()) return;
      }
    }
  }
  const bool wasApplying = applyingSurfaceVisibility_;
  applyingSurfaceVisibility_ = true;
  const auto restoreApplying = qScopeGuard([lifetime, wasApplying]() {
    if (lifetime) {
      lifetime->applyingSurfaceVisibility_ = wasApplying;
    }
  });
  applyPopupVisibility(guardedPopup, shouldShow, raiseWhenShowing);
}

bool OverlayPopupController::hasSurfaceShowGuard() const {
  return delegate_ &&
         (delegate_->popupHasSurfaceShowGuard() ||
          (popupUsesTopLevelToolLayer() && AdPopupSurfaceGuard::forScope(popupScopeWindow())));
}

bool OverlayPopupController::syncPopupGeometry() {
  recordSyncPopupGeometryCallForTesting();
  const QPointer<OverlayPopupController> lifetime(this);
  const QPointer<QWidget> popup = delegate_ ? delegate_->popupSurfaceWidget() : nullptr;
  if (!popupVisible_ || !popup || !delegate_) {
    return false;
  }

  // Layout preparation belongs to opening/content changes. Invalidating child
  // geometry here would post another LayoutRequest and perpetuate this relayout.

  refreshAnchorScrollBarWatchers();

  const bool useTopLevelToolLayer = popupUsesTopLevelToolLayer();
  QWidget* popupParent = popup->parentWidget();
  QWidget* expectedPopupParent = useTopLevelToolLayer ? nullptr : popupScopeWindow();
  if (useTopLevelToolLayer && popupParent) {
    const bool wasVisible = popup->isVisible();
    popup->setParent(nullptr, popup->windowFlags());
    if (!lifetime || !popup) {
      return false;
    }
    popupParent = nullptr;
    setPopupInteractionHostOpen(this, true);
    applySurfaceVisibility(popup, wasVisible && !hasSurfaceShowGuard(), true);
    if (!lifetime || !popup) {
      return false;
    }
  }
  if (!useTopLevelToolLayer && expectedPopupParent && popupParent != expectedPopupParent) {
    const bool wasVisible = popup->isVisible();
    popup->setParent(expectedPopupParent, popup->windowFlags());
    if (!lifetime || !popup) {
      return false;
    }
    popupParent = expectedPopupParent;
    setPopupInteractionHostOpen(this, true);
    applySurfaceVisibility(popup, wasVisible && !hasSurfaceShowGuard(), true);
    if (!lifetime || !popup) {
      return false;
    }
  }
  const auto rejectGeometry = [this](int reason) {
    if (geometryRejection_ != reason) {
      tracePopup("geometry.rejected", reason);
    }
    geometryRejection_ = reason;
  };
  if (!useTopLevelToolLayer && !popupParent) {
    rejectGeometry(1);  // Missing in-window parent.
    applySurfaceVisibility(popup, false, false);
    if (!lifetime) {
      return false;
    }
    resetGeometrySyncSnapshot();
    return false;
  }
  QWidget* anchorVisibilityScope = popupScopeWindow();
  QWidget* geometrySnapshotParent = useTopLevelToolLayer ? anchorVisibilityScope : popupParent;

  QScreen* toolScreen = nullptr;
  const QRect anchorRect =
      resolvedAnchorRect(useTopLevelToolLayer ? nullptr : popupParent, &toolScreen);
  if (!anchorRect.isValid()) {
    rejectGeometry(2);  // Anchor is hidden or clipped out.
    applySurfaceVisibility(popup, false, false);
    if (!lifetime) {
      return false;
    }
    resetGeometrySyncSnapshot();
    return false;
  }

  const QMargins popupShadowMargins = popupShadowMarginsForGeometry(popup);
  QSize popupSize = popupVisualSizeHintForGeometry(popup);
  popupSize.setWidth(std::max(1, popupSize.width()));
  popupSize.setHeight(std::max(1, popupSize.height()));
  const QSize popupFrameSize = popupFrameSizeForVisualSize(popupSize, popupShadowMargins);

  if (useTopLevelToolLayer) {
    if (toolScreen && popup->isWindow() && popup->screen() != toolScreen) {
      if (hasSurfaceShowGuard()) {
        applySurfaceVisibility(popup, false, false);
        if (!lifetime || !popup) {
          return false;
        }
      }
      popup->setScreen(toolScreen);
      if (!lifetime || !popup) {
        return false;
      }
    }
    if (hasSurfaceShowGuard() && anchorVisibilityScope &&
        popup->windowFlags().testFlag(Qt::WindowStaysOnTopHint) !=
            anchorVisibilityScope->windowFlags().testFlag(Qt::WindowStaysOnTopHint)) {
      applySurfaceVisibility(popup, false, false);
      if (!lifetime || !popup) {
        return false;
      }
    }
    syncTopLevelToolTransientParent(popup, anchorVisibilityScope);
    if (!lifetime || !popup) {
      return false;
    }
  }
  const QRect bounds = useTopLevelToolLayer ? (toolScreen ? toolScreen->availableGeometry()
                                                          : popupScreenBoundsInGlobal(anchorRect))
                                            : QRect(QPoint(0, 0), popupParent->size());
  const int popupOffset = std::max(0, delegate_->popupOffset());
  const int arrowOffsetHorizontal = delegate_->popupArrowOffsetHorizontal();
  const int arrowOffsetVertical = delegate_->popupArrowOffsetVertical();

  const bool acceptsGeometry = delegate_->popupAcceptsGeometry(anchorRect, popupSize, bounds);
  if (!lifetime || !popup) {
    return false;
  }
  if (!acceptsGeometry) {
    rejectGeometry(3);  // Component-specific bounds policy.
    applySurfaceVisibility(popup, false, false);
    if (!lifetime) {
      return false;
    }
    resetGeometrySyncSnapshot();
    return false;
  }

  if (geometryRejection_ != 0) {
    tracePopup("geometry.recovered");
  }
  geometryRejection_ = 0;

  QRect avoidRect = delegate_->popupAvoidRectGlobal();
  if (avoidRect.isValid() && !useTopLevelToolLayer) {
    avoidRect.moveTopLeft(popupParent->mapFromGlobal(avoidRect.topLeft()));
  }
  const bool inputsUnchanged =
      geometrySyncSnapshotValid_ && geometrySyncParent_ == geometrySnapshotParent &&
      geometrySyncAnchorRect_ == anchorRect && geometrySyncBounds_ == bounds &&
      geometrySyncAvoidRect_ == avoidRect && geometrySyncPopupSize_ == popupSize &&
      geometrySyncPlacement_ == delegate_->popupPlacement() &&
      geometrySyncLayerMode_ == delegate_->popupLayerMode() &&
      geometrySyncAutoAdjustOverflow_ == delegate_->popupAutoAdjustOverflow() &&
      geometrySyncPopupOffset_ == popupOffset &&
      geometrySyncArrowPointAtCenter_ == delegate_->popupArrowPointAtCenter() &&
      geometrySyncArrowOffsetHorizontal_ == arrowOffsetHorizontal &&
      geometrySyncArrowOffsetVertical_ == arrowOffsetVertical;
  if (inputsUnchanged) {
    recordSyncPopupGeometryShortCircuitForTesting();
    return true;
  }

  if (popup->size() != popupFrameSize) {
    popup->resize(popupFrameSize);
    if (!lifetime || !popup) {
      return false;
    }
  }

  OverlayPopupPlacementInput placementInput;
  placementInput.anchorRect = anchorRect;
  placementInput.popupSize = popupSize;
  placementInput.bounds = bounds;
  placementInput.avoidRect = avoidRect;
  placementInput.preferredPlacement = delegate_->popupPlacement();
  placementInput.popupOffset = popupOffset;
  placementInput.allowFallback = delegate_->popupAutoAdjustOverflow();
  placementInput.pointAtCenter = delegate_->popupArrowPointAtCenter();
  placementInput.arrowOffsetHorizontal = arrowOffsetHorizontal;
  placementInput.arrowOffsetVertical = arrowOffsetVertical;
  const OverlayPopupPlacementOutput placementResult = resolveOverlayPopupPlacement(placementInput);

  const QPoint popupTopLeft =
      popupFrameTopLeftForVisualTopLeft(placementResult.topLeft, popupShadowMargins);
  if (popup->pos() != popupTopLeft) {
    popup->move(popupTopLeft);
    if (!lifetime || !popup) {
      return false;
    }
  }
  delegate_->popupApplyResolvedPlacement(placementResult.placement,
                                         placementResult.arrowCenterCoord);
  if (!lifetime || !popup) {
    return false;
  }

  geometrySyncParent_ = geometrySnapshotParent;
  geometrySyncAnchorRect_ = anchorRect;
  geometrySyncBounds_ = bounds;
  geometrySyncAvoidRect_ = avoidRect;
  geometrySyncPopupSize_ = popupSize;
  geometrySyncPlacement_ = delegate_->popupPlacement();
  geometrySyncLayerMode_ = delegate_->popupLayerMode();
  geometrySyncAutoAdjustOverflow_ = delegate_->popupAutoAdjustOverflow();
  geometrySyncPopupOffset_ = popupOffset;
  geometrySyncArrowPointAtCenter_ = delegate_->popupArrowPointAtCenter();
  geometrySyncArrowOffsetHorizontal_ = arrowOffsetHorizontal;
  geometrySyncArrowOffsetVertical_ = arrowOffsetVertical;
  geometrySyncSnapshotValid_ = true;
  return true;
}

bool OverlayPopupController::popupUsesInWindowLayer() const {
  return delegate_ && delegate_->popupLayerMode() == AdPopupLayerMode::InWindow;
}

bool OverlayPopupController::popupUsesTopLevelToolLayer() const {
  return delegate_ && delegate_->popupLayerMode() == AdPopupLayerMode::QtTool;
}

void OverlayPopupController::syncPopupTooltipRoute() {
  QWidget* popup = delegate_ ? delegate_->popupSurfaceWidget() : nullptr;
  const bool active = popupVisible_ && popupUsesTopLevelToolLayer() && popup && popup->isWindow();
  syncTopLevelPopupTooltipRoute(this, delegate_ ? delegate_->popupTriggerWidget() : nullptr, popup,
                                active);
}

void OverlayPopupController::refreshTriggerWatchers() {
  clearTriggerWatchers();
  if (popupTriggerWidget()) qApp->installEventFilter(this);
}

void OverlayPopupController::clearTriggerWatchers() {
  if (qApp) qApp->removeEventFilter(this);
}

bool OverlayPopupController::watchedByTrigger(QObject* watched) const {
  auto* widget = qobject_cast<QWidget*>(watched);
  return pointerInWidgetTree(widget, popupTriggerWidget());
}

bool OverlayPopupController::watchedByPopup(QObject* watched) const {
  auto* widget = qobject_cast<QWidget*>(watched);
  return pointerInWidgetTree(widget, delegate_ ? delegate_->popupSurfaceWidget() : nullptr);
}

void OverlayPopupController::handleTriggerPress(QObject* watched, QEvent* event) {
  Q_UNUSED(watched)
  if (!event || disabled_ || !hasTrigger(Trigger::Click)) {
    return;
  }
  if (event->type() != QEvent::MouseButtonPress) {
    return;
  }

  auto* mouseEvent = static_cast<QMouseEvent*>(event);
  if (mouseEvent->button() != Qt::LeftButton || triggerPressActive_) {
    return;
  }
  if (!triggerContainsGlobalPos(mouseEvent->globalPosition().toPoint())) {
    return;
  }
  triggerPressActive_ = true;
}

void OverlayPopupController::handleTriggerRelease(QObject* watched, QEvent* event) {
  if (!event || event->type() != QEvent::MouseButtonRelease) {
    return;
  }
  auto* mouseEvent = static_cast<QMouseEvent*>(event);
  if (mouseEvent->button() != Qt::LeftButton || !triggerPressActive_) {
    return;
  }

  triggerPressActive_ = false;
  QWidget* releaseTarget = qobject_cast<QWidget*>(watched);
  const bool releaseOnTriggerTree = widgetInTree(releaseTarget, popupTriggerWidget());
  if (!releaseOnTriggerTree) {
    if (!triggerContainsGlobalPos(mouseEvent->globalPosition().toPoint())) {
      return;
    }
  } else if (!triggerContainsGlobalPos(mouseEvent->globalPosition().toPoint())) {
    return;
  }

  if (disabled_ || !hasTrigger(Trigger::Click)) {
    return;
  }
  if (visibilityMode_ == VisibilityMode::External) {
    emitVisibilityRequest(!popupVisible_);
    return;
  }

  setReasonOpen(InternalOpenReason::Click, !reasonOpen(InternalOpenReason::Click));
  if (!reasonOpen(InternalOpenReason::Click)) {
    contextMenuGlobalPos_.reset();
  }
  updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
}

void OverlayPopupController::handleTriggerKeyPress(QEvent* event) {
  if (!event || event->type() != QEvent::KeyPress) {
    return;
  }

  auto* keyEvent = static_cast<QKeyEvent*>(event);
  if (keyEvent->key() == Qt::Key_Escape && (popupVisible_ || hoverState_ != HoverState::Outside)) {
    clearAllOpenReasons();
    updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
    keyEvent->accept();
    return;
  }
  if (disabled_ || !hasTrigger(Trigger::Click) || keyEvent->isAutoRepeat()) {
    return;
  }
  if (keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter ||
      keyEvent->key() == Qt::Key_Space) {
    triggerKeyPressActive_ = true;
  }
}

void OverlayPopupController::handleTriggerKeyRelease(QEvent* event) {
  if (!event || event->type() != QEvent::KeyRelease) {
    return;
  }

  auto* keyEvent = static_cast<QKeyEvent*>(event);
  if (keyEvent->isAutoRepeat()) {
    return;
  }
  const bool activationKey = keyEvent->key() == Qt::Key_Return ||
                             keyEvent->key() == Qt::Key_Enter || keyEvent->key() == Qt::Key_Space;
  if (!activationKey || !triggerKeyPressActive_) {
    return;
  }
  triggerKeyPressActive_ = false;

  if (disabled_ || !hasTrigger(Trigger::Click) ||
      !widgetInTree(QApplication::focusWidget(), popupTriggerWidget())) {
    return;
  }
  if (visibilityMode_ == VisibilityMode::External) {
    emitVisibilityRequest(!popupVisible_);
    keyEvent->accept();
    return;
  }

  setReasonOpen(InternalOpenReason::Click, !reasonOpen(InternalOpenReason::Click));
  if (!reasonOpen(InternalOpenReason::Click)) {
    contextMenuGlobalPos_.reset();
  }
  updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
  keyEvent->accept();
}

void OverlayPopupController::handleTriggerContextMenu(QEvent* event) {
  if (!event || disabled_ || !hasTrigger(Trigger::ContextMenu) ||
      event->type() != QEvent::ContextMenu) {
    return;
  }

  auto* contextEvent = static_cast<QContextMenuEvent*>(event);
  if (!triggerContainsGlobalPos(contextEvent->globalPos())) {
    return;
  }
  contextMenuGlobalPos_ = contextEvent->globalPos();
  if (visibilityMode_ == VisibilityMode::External) {
    emitVisibilityRequest(true);
    contextEvent->accept();
    return;
  }

  setReasonOpen(InternalOpenReason::ContextMenu, true);
  updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
  contextEvent->accept();
}

void OverlayPopupController::handleTriggerFocusOutDeferred() {
  deferTimingTask(this, QString::fromLatin1(kFocusRecheckTaskKey), [this]() {
    QWidget* focused = QApplication::focusWidget();
    focusTriggerActive_ = widgetInTree(focused, popupTriggerWidget());
    focusPopupActive_ =
        widgetInTree(focused, delegate_ ? delegate_->popupSurfaceWidget() : nullptr);
    if (!hasTrigger(Trigger::Focus)) {
      return;
    }
    if (visibilityMode_ == VisibilityMode::External) {
      emitVisibilityRequest(focusTriggerActive_ || focusPopupActive_);
      return;
    }
    setReasonOpen(InternalOpenReason::Focus, focusTriggerActive_ || focusPopupActive_);
    updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
  });
}

bool OverlayPopupController::handlePopupShadowPointerEvent(QEvent* event) {
  if (!event) {
    return false;
  }

  auto* surface =
      dynamic_cast<OverlayPopupSurface*>(delegate_ ? delegate_->popupSurfaceWidget() : nullptr);
  if (!surface) {
    return false;
  }

  const QEvent::Type eventType = event->type();
  QPoint globalPos;
  switch (eventType) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
      globalPos = static_cast<QMouseEvent*>(event)->globalPosition().toPoint();
      break;
    case QEvent::Wheel:
      if (surface->isWindow()) {
        return false;
      }
      globalPos = static_cast<QWheelEvent*>(event)->globalPosition().toPoint();
      break;
    case QEvent::ContextMenu:
      globalPos = static_cast<QContextMenuEvent*>(event)->globalPos();
      break;
    default:
      return false;
  }

  if (surface->containsInteractiveGlobalPos(globalPos)) {
    return false;
  }

  QWidget* target = nullptr;
  if (surface->isWindow()) {
    QWidget* scope = popupAnchorWidget() ? popupAnchorWidget()->window() : popupScopeWindow();
    if (scope) {
      const QPoint scopePos = scope->mapFromGlobal(globalPos);
      if (scope->rect().contains(scopePos)) {
        target = scope->childAt(scopePos);
        if (!target) {
          target = scope;
        }
      }
    }
  }
  if (!target) {
    target = QApplication::widgetAt(globalPos);
  }
  if (!target || widgetInTree(target, surface)) {
    const bool wasTransparent = surface->testAttribute(Qt::WA_TransparentForMouseEvents);
    surface->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    target = QApplication::widgetAt(globalPos);
    surface->setAttribute(Qt::WA_TransparentForMouseEvents, wasTransparent);
  }
  // Closing can synchronously release a recreate-on-open surface and its
  // children. Resolve ownership before closing and keep only a guarded target
  // for the forwarded event.
  const bool targetOutsideSurface = target && !widgetInTree(target, surface);
  const bool targetOnTrigger = widgetInTree(target, popupTriggerWidget());
  const QPointer<QWidget> forwardTarget(target);
  if (!targetOnTrigger) {
    popupCloseFromHost(PopupCloseReason::OutsidePressInScope);
  }
  if (!targetOutsideSurface || !forwardTarget) {
    return true;
  }
  target = forwardTarget.data();

  const QPointF localPos = target->mapFromGlobal(globalPos);
  if (eventType == QEvent::Wheel) {
    const auto* wheelEvent = static_cast<QWheelEvent*>(event);
    QWheelEvent forwardedEvent(localPos, globalPos, wheelEvent->pixelDelta(),
                               wheelEvent->angleDelta(), wheelEvent->buttons(),
                               wheelEvent->modifiers(), wheelEvent->phase(), wheelEvent->inverted(),
                               wheelEvent->source(), wheelEvent->pointingDevice());
    QApplication::sendEvent(target, &forwardedEvent);
  } else if (eventType == QEvent::ContextMenu) {
    const auto* contextEvent = static_cast<QContextMenuEvent*>(event);
    QContextMenuEvent forwardedEvent(contextEvent->reason(), localPos.toPoint(), globalPos,
                                     contextEvent->modifiers());
    QApplication::sendEvent(target, &forwardedEvent);
  } else {
    const auto* mouseEvent = static_cast<QMouseEvent*>(event);
    QWidget* targetWindow = target->window();
    const QPointF scenePos = targetWindow ? targetWindow->mapFromGlobal(globalPos) : localPos;
    QMouseEvent forwardedEvent(eventType, localPos, scenePos, globalPos, mouseEvent->button(),
                               mouseEvent->buttons(), mouseEvent->modifiers(),
                               mouseEvent->pointingDevice());
    QApplication::sendEvent(target, &forwardedEvent);
  }
  return true;
}

QObject* OverlayPopupController::popupOwnerObject() const {
  return const_cast<OverlayPopupController*>(this);
}

QWidget* OverlayPopupController::popupTriggerWidget() const {
  return delegate_ ? delegate_->popupTriggerWidget() : nullptr;
}

QWidget* OverlayPopupController::popupAnchorWidget() const {
  return delegate_ ? delegate_->popupAnchorWidget() : nullptr;
}

QWidget* OverlayPopupController::popupScopeWindow() const {
  return delegate_ ? delegate_->popupScopeWindow() : nullptr;
}

QWidget* OverlayPopupController::popupSurfaceWidget() const {
  return delegate_ ? delegate_->popupSurfaceWidget() : nullptr;
}

bool OverlayPopupController::popupIsVisible() const {
  QWidget* popup = delegate_ ? delegate_->popupSurfaceWidget() : nullptr;
  return popupVisible_ && popup && popup->isVisible();
}

bool OverlayPopupController::popupIsRequestedVisible() const { return popupVisible_; }

bool OverlayPopupController::popupWantsHostFrameRelayout() const { return false; }

bool OverlayPopupController::popupContainsGlobalPos(const QPoint& globalPos) const {
  return widgetContainsGlobalPos(popupTriggerWidget(), globalPos) ||
         widgetContainsGlobalPos(popupAnchorWidget(), globalPos) ||
         popupInteractiveContainsGlobalPos(delegate_ ? delegate_->popupSurfaceWidget() : nullptr,
                                           globalPos);
}

void OverlayPopupController::popupCloseFromHost(PopupCloseReason reason) {
  tracePopup("host.close", static_cast<int>(reason));
  if (closingFromHost_) {
    return;
  }
  closingFromHost_ = true;
  const QPointer<OverlayPopupController> lifetime(this);
  clearAllOpenReasons();
  updatePopupVisibility(true, VisibilityUpdateSource::UserInteraction);
  if (lifetime) {
    closingFromHost_ = false;
  }
}

void OverlayPopupController::popupRelayoutFromHost() {
  if (!popupVisible_ || !delegate_) {
    return;
  }
  const QPointer<OverlayPopupController> lifetime(this);
  const bool canShowPopup = syncPopupGeometry();
  if (!lifetime) {
    return;
  }
  applySurfaceVisibility(delegate_->popupSurfaceWidget(), canShowPopup, true);
}

}  // namespace adqt::widgets::detail
