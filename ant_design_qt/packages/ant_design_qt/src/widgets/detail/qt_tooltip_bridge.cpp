#include "qt_tooltip_bridge.h"
#include "pointer_region.h"

#include "popup_geometry.h"

#include "overlay_popup_surface.h"

#include "../tooltip.h"

#include <QAbstractItemView>
#include <QActionEvent>
#include <QApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QFocusEvent>
#include <QHash>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMetaObject>
#include <QModelIndex>
#include <QMouseEvent>
#include <QPointer>
#include <QStyle>
#include <QTextDocument>
#include <QTimer>
#include <QToolTip>
#include <QVariant>
#include <QVector>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <optional>
#include <utility>

namespace adqt::widgets::detail {

namespace {

constexpr int kLeaveHideDelayMs = 300;

int tooltipWakeUpDelay(const QWidget* widget) {
  QStyle* style = widget ? widget->style() : QApplication::style();
  if (!style) {
    return 700;
  }
  return std::max(0, style->styleHint(QStyle::SH_ToolTip_WakeUpDelay, nullptr, widget));
}

int tooltipDisplayTime(int configuredDuration, const QString& text) {
  if (configuredDuration > 0) {
    return configuredDuration;
  }
  qsizetype textLength = text.size();
  if (Qt::mightBeRichText(text)) {
    QTextDocument document;
    document.setHtml(text);
    textLength = document.toPlainText().size();
  }
  const qsizetype extraCharacters = std::max<qsizetype>(0, textLength - 100);
  return 10000 + 40 * static_cast<int>(extraCharacters);
}

struct PopupTooltipRoute {
  QPointer<QObject> owner;
  QPointer<QWidget> triggerRoot;
  QPointer<QWidget> popupSurface;
  bool operator==(const PopupTooltipRoute&) const = default;
};

bool routeAllowsTriggerTooltip(const PopupTooltipRoute& route) {
  if (!route.triggerRoot || !route.popupSurface ||
      !route.triggerRoot->property(kPopupTriggerTooltipEnabledProperty).toBool()) {
    return false;
  }
  QRect popupBody = route.popupSurface->rect();
  if (const auto* surface = dynamic_cast<const OverlayPopupSurface*>(route.popupSurface.data())) {
    popupBody = popupBody.marginsRemoved(surface->shadowMargins());
  }
  return PopupWidgetRect{route.popupSurface, popupBody}.mappedTo(route.triggerRoot).bottom() < 0;
}

QString menuActionHelp(const QMenu* menu, const QAction* action) {
  if (!menu->toolTipsVisible() || !action || !action->isVisible() || action->isSeparator())
    return {};
  // QAction falls back to the mnemonic-stripped label when no help was supplied.
  const QString text = action->toolTip();
  return text == action->iconText() || text == action->text() ? QString{} : text;
}

struct TooltipRequest {
  // Only QWidget::toolTip follows ToolTipChange, even when the other sources
  // have the same text and cover the same rectangle.
  enum class Source { Widget, Item, MenuAction, Explicit };

  QPointer<QWidget> target;
  Source source = Source::Widget;
  QString text;
  QRect activeRect;
  int duration = -1;
  std::optional<PopupTooltipRoute> route;
  QPointer<QAction> menuAction = nullptr;

  QWidget* anchor() const { return route ? route->popupSurface.data() : target.data(); }

  bool tracksMenu(const QWidget* widget) const {
    return source == Source::MenuAction && target == widget;
  }

  AdTooltip::Content content() const {
    if ((source == Source::Widget || source == Source::Explicit) && text == target->toolTip())
      return AdTooltip::widgetContent(target);
    return {text, {}};
  }

  bool contains(QWidget* widget, const QPoint& localPosition) const {
    return target == widget && (activeRect.isNull() || activeRect.contains(localPosition));
  }

  bool matches(const TooltipRequest& other) const {
    return target == other.target && source == other.source && text == other.text &&
           activeRect == other.activeRect && route == other.route && menuAction == other.menuAction;
  }
};

struct HoverGroup {
  AdTooltip::HoverDelay delay = AdTooltip::HoverDelay::Normal;
  bool shown = false;

  bool immediate() const { return shown || delay == AdTooltip::HoverDelay::Immediate; }
};

}  // namespace

class QtTooltipBridge final : public QObject {
 public:
  explicit QtTooltipBridge(QObject* parent) : QObject(parent) {
    createTooltip();

    expireTimer_.setSingleShot(true);
    connect(&expireTimer_, &QTimer::timeout, this, &QtTooltipBridge::hideImmediately);
    hideTimer_.setSingleShot(true);
    connect(&hideTimer_, &QTimer::timeout, this, &QtTooltipBridge::hideActiveTooltip);
    wakeTimer_.setSingleShot(true);
    wakeTimer_.setTimerType(Qt::PreciseTimer);
    connect(&wakeTimer_, &QTimer::timeout, this, &QtTooltipBridge::showPendingTooltip);

    if (qApp) {
      qApp->installEventFilter(this);
    }
  }

  ~QtTooltipBridge() override {
    if (qApp) {
      qApp->removeEventFilter(this);
    }
  }

  void enableApplicationTooltips() { applicationTooltipsEnabled_ = true; }

  void setGroupDelay(QWidget* root, AdTooltip::HoverDelay delay) {
    if (!groups_.contains(root)) {
      connect(root, &QObject::destroyed, this, [this, root] { groups_.remove(root); });
    }
    groups_[root].delay = delay;
    if (wakeTimer_.isActive() && groupFor(hover_.target) == &groups_[root]) {
      scheduleWake();
    }
  }

  void resetGroup(QWidget* root) {
    auto group = groups_.find(root);
    if (group == groups_.end()) return;
    group->shown = false;
    dismissWithin(root);
  }

  void showText(QWidget* widget, const QString& text, int displayTimeMs) {
    pruneRoutes();
    QToolTip::hideText();
    if (text.isEmpty()) {
      clearHover();
      scheduleHide();
      return;
    }
    if (!canPresent(widget)) return;
    const TooltipRequest request{
        widget, TooltipRequest::Source::Explicit, text, {}, displayTimeMs, popupRouteFor(widget)};
    if (tooltip_->hasActivePresentation() && active_.matches(request)) return;
    clearHover();
    showTooltip(request);
  }

  void syncRoute(QObject* owner, QWidget* triggerRoot, QWidget* popupSurface, bool active) {
    pruneRoutes();
    auto existing =
        std::find_if(routes_.begin(), routes_.end(),
                     [owner](const PopupTooltipRoute& route) { return route.owner == owner; });

    if (!active || !owner || !triggerRoot || !popupSurface || !popupSurface->isVisible() ||
        !popupSurface->isWindow() || popupSurface->windowType() == Qt::ToolTip) {
      if (existing != routes_.end()) {
        const bool removeActive = active_.route && active_.route->owner == existing->owner;
        const bool removeHover = hover_.route && hover_.route->owner == existing->owner;
        routes_.erase(existing);
        if (removeHover) clearHover();
        if (removeActive) hideActiveTooltip();
      }
      return;
    }

    if (existing != routes_.end() && existing->triggerRoot == triggerRoot &&
        existing->popupSurface == popupSurface) {
      if (!routeAllowsTriggerTooltip(*existing)) dismissWithin(triggerRoot);
      return;
    }

    // A widget in nested popups uses the most recently activated route.
    const PopupTooltipRoute route{owner, triggerRoot, popupSurface};
    if (existing != routes_.end()) routes_.erase(existing);
    routes_.append(route);

    QToolTip::hideText();
    // A group tip belongs to its button, not to the popover opening above it.
    // Preserve both a warm tip and an in-flight hover request across that opening.
    if (routeAllowsTriggerTooltip(route) && (pointerInWidgetTree(active_.target, triggerRoot) ||
                                             pointerInWidgetTree(hover_.target, triggerRoot))) {
      if (!pointerInWidgetTree(active_.target, triggerRoot)) {
        hideActiveTooltip();
      }
      return;
    }
    hideImmediately();
  }

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    // Only pointer input and popup lifecycle events need route validation.
    auto* widget = watched->isWidgetType() ? static_cast<QWidget*>(watched) : nullptr;
    switch (event->type()) {
      case QEvent::ToolTip:
        if (!widget) return false;
        pruneRoutes();
        return handleHelp(widget, static_cast<QHelpEvent*>(event));
      case QEvent::Enter:
        if (widget && !groups_.isEmpty() && QApplication::mouseButtons() == Qt::NoButton &&
            groupFor(widget)) {
          if (const auto* enter = dynamic_cast<const QEnterEvent*>(event)) {
            const QPoint pos = enter->globalPosition().toPoint();
            trackHoverCandidate(pointerTargetWithin(widget, pos), pos);
          }
        }
        break;
      case QEvent::MouseMove: {
        if (!widget) break;
        const auto* mouse = static_cast<QMouseEvent*>(event);
        if (widget == active_.target && !active_.contains(widget, mouse->position().toPoint()))
          scheduleHide();
        if (mouse->buttons() == Qt::NoButton && widget->window()->windowType() != Qt::ToolTip) {
          const QPoint pos = mouse->globalPosition().toPoint();
          auto* target = QWidget::mouseGrabber() ? QApplication::widgetAt(pos)
                                                 : pointerTargetWithin(widget, pos);
          if (target) trackHoverCandidate(target, pos);
        }
        break;
      }
      case QEvent::Move:
      case QEvent::Resize:
      case QEvent::EnabledChange:
      case QEvent::ScreenChangeInternal:
      case QEvent::StyleChange:
      case QEvent::FontChange:
        if (rejected_ && pointerInWidgetTree(hover_.target, widget)) clearHover();
        break;
      case QEvent::ToolTipChange:
        if (widget && (widget == active_.target || widget == hover_.target))
          updateContent(widget, widget->toolTip());
        break;
      case QEvent::ActionAdded:
      case QEvent::ActionChanged:
      case QEvent::ActionRemoved:
        if (widget && (active_.tracksMenu(widget) || hover_.tracksMenu(widget))) {
          if (auto* menu = qobject_cast<QMenu*>(widget)) {
            const QPointer<QMenu> receiver(menu);
            menuActionsChanged(menu, static_cast<QActionEvent*>(event));
            return !receiver;
          }
        }
        break;
#ifdef Q_OS_MACOS
      case QEvent::KeyPress:
      case QEvent::KeyRelease: {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key < Qt::Key_Shift || key > Qt::Key_ScrollLock) hideImmediately();
        break;
      }
#endif
      case QEvent::Leave:
        if (pointerInWidgetTree(hover_.target, widget)) clearHover();
        if (pointerInWidgetTree(active_.target, widget)) scheduleHide();
        break;
      case QEvent::Hide:
        if (widget && !groups_.isEmpty()) resetGroup(widget);
        [[fallthrough]];
      case QEvent::Destroy:
      case QEvent::ParentAboutToChange:
        pruneRoutes();
        dismissWithin(widget);
        break;
      case QEvent::FocusIn:
      case QEvent::FocusOut: {
        const auto reason = static_cast<QFocusEvent*>(event)->reason();
        if ((reason == Qt::PopupFocusReason || reason == Qt::ActiveWindowFocusReason) &&
            isTriggerPopupFocusChange(watched, widget))
          break;
        hideImmediately();
        break;
      }
      case QEvent::WindowDeactivate:
        // Reanchoring can synchronously dismiss the previous button's menu.
        if (widget && isSiblingPopup(widget->window())) break;
        [[fallthrough]];
      case QEvent::WindowActivate:
        if (isTriggerPopupFocusChange(watched, widget)) break;
        [[fallthrough]];
      case QEvent::ApplicationDeactivate:
      case QEvent::MouseButtonPress:
      case QEvent::MouseButtonRelease:
      case QEvent::MouseButtonDblClick:
      case QEvent::Wheel:
        hideImmediately();
        break;
      default:
        break;
    }
    return false;
  }

 private:
  bool isSiblingPopup(QWidget* window) {
    if (routes_.isEmpty()) return false;
    const auto* group = groupFor(hover_.target);
    if (!group) return false;
    return std::any_of(routes_.cbegin(), routes_.cend(), [&](const PopupTooltipRoute& route) {
      return route.popupSurface == window && groupFor(route.triggerRoot) == group;
    });
  }

  bool isTriggerPopupFocusChange(QObject* watched, QWidget* widget) {
    if (routes_.isEmpty() || !groupFor(hover_.target)) return false;
    for (const auto& route : std::as_const(routes_)) {
      if (!pointerInWidgetTree(hover_.target, route.triggerRoot) ||
          !routeAllowsTriggerTooltip(route))
        continue;
      auto* host = route.triggerRoot->window();
      if (watched == host->windowHandle() || watched == route.popupSurface->windowHandle() ||
          (widget && (widget->window() == host || widget->window() == route.popupSurface)))
        return true;
    }
    return false;
  }

  HoverGroup* groupFor(QWidget* widget) {
    if (groups_.isEmpty()) return nullptr;
    // A separate tool or popup window can still have the group as its QObject parent.
    for (auto* current = widget; current; current = current->parentWidget()) {
      auto group = groups_.find(current);
      if (group != groups_.end()) return &group.value();
      if (current->isWindow()) break;
    }
    return nullptr;
  }

  int wakeDelay(QWidget* widget) {
    const auto* group = groupFor(widget);
    return group && group->immediate() ? 0 : tooltipWakeUpDelay(widget);
  }

  void createTooltip() {
    tooltip_ = new AdTooltip(this);
    tooltip_->setActivationMode(AdTooltip::ActivationMode::Manual);
    tooltip_->setTriggers({});
    tooltip_->setLayerMode(AdTooltip::LayerMode::TopLevelTransient);
    tooltip_->setPopupLifetime(AdTooltip::PopupLifetime::RecreateOnOpen);
    tooltip_->setPlacement(AdTooltip::Placement::Bottom);
    tooltip_->setArrowPointAtCenter(true);
    connect(tooltip_, &AdTooltip::presentationRejected, this,
            &QtTooltipBridge::rejectActiveTooltip);
    connect(tooltip_, &AdTooltip::visibleChanged, this, [this](bool visible) {
      if (visible)
        startDisplayTimer();
      else
        expireTimer_.stop();
    });
    connect(tooltip_, &AdTooltip::targetWidgetChanged, this, [this](QWidget* target) {
      // A guard can end a pending presentation without a visibility change.
      if (!target && active_.target) hideImmediately();
    });
  }

  static TooltipRequest resolveRequest(QWidget* widget, const QPoint& globalPosition,
                                       const std::optional<PopupTooltipRoute>& route) {
    if (auto* menu = qobject_cast<QMenu*>(widget); menu && menu->toolTipsVisible()) {
      auto* action = menu->actionAt(menu->mapFromGlobal(globalPosition));
      const QString text = menuActionHelp(menu, action);
      if (!text.isEmpty())
        return {menu,  TooltipRequest::Source::MenuAction,
                text,  menu->actionGeometry(action),
                -1,    route,
                action};
    }
    auto* view = qobject_cast<QAbstractItemView*>(widget->parentWidget());
    if (view && view->viewport() == widget) {
      const auto index = view->indexAt(widget->mapFromGlobal(globalPosition));
      const QString text = index.data(Qt::ToolTipRole).toString();
      if (!text.isEmpty()) {
        const QRect rect = view->visualRect(index);
        return {widget, TooltipRequest::Source::Item, text, rect.isValid() ? rect : QRect(), -1,
                route};
      }
    }
    return {widget, TooltipRequest::Source::Widget, widget->toolTip(),
            {},     widget->toolTipDuration(),      route};
  }

  void clearHover() {
    wakeTimer_.stop();
    hoverElapsed_.invalidate();
    hover_ = {};
    rejected_ = false;
  }

  bool hasOtherManager(QWidget* widget) const {
    auto* manager = widget->property(kTooltipManagerProperty).value<QObject*>();
    return manager && manager != tooltip_;
  }

  bool canPresent(QWidget* widget) const {
    return widget && widget->isVisible() && !hasOtherManager(widget) &&
           !suppressedTriggerFor(widget);
  }

  void trackHoverCandidate(QWidget* widget, const QPoint& globalPosition) {
    if (!widget || (!applicationTooltipsEnabled_ && routes_.isEmpty())) return;
    pruneRoutes();
    const auto route = popupRouteFor(widget);
    if (!route && !applicationTooltipsEnabled_) return;
    const bool grouped = !route && groupFor(widget);
    auto request = resolveRequest(widget, globalPosition, route);
    if (grouped) {
      // Help events normally propagate through decorative children.
      while (request.text.isEmpty() && !groups_.contains(widget)) {
        widget = widget->parentWidget();
        request = resolveRequest(widget, globalPosition, route);
      }
      if (!pointerTargetEligible(widget, widget) ||
          !pointerRegionContains(widget, widget->rect(), globalPosition))
        return;
    }
    if (request.text.isEmpty()) {
      clearHover();
      return;
    }
    if (!canPresent(widget)) {
      clearHover();
      if (widget == active_.target) hideActiveTooltip();
      return;
    }
    if (grouped) {
      // One wake-up per hovered control. Propagated moves must neither defer
      // the timer nor repeatedly construct a tip that cannot fit on screen.
      const bool alreadyRequested = active_.matches(request) && tooltip_->hasActivePresentation();
      if (hover_.matches(request) && (wakeTimer_.isActive() || rejected_ || alreadyRequested))
        return;
      hover_ = request;
      rejected_ = false;
      if (alreadyRequested) {
        hideTimer_.stop();
        return;
      }
      if (active_.target &&
          (!tooltip_->isVisible() || groupFor(active_.target) != groupFor(widget)))
        hideActiveTooltip();
      hoverElapsed_.start();
      scheduleWake();
      return;
    }
    // Ungrouped controls retain Qt's wake-up semantics. A help event can arrive
    // early after the pointer moved, so remember the most recent movement.
    clearHover();
    hover_ = request;
    hoverElapsed_.start();
  }

  void pruneRoutes() {
    routes_.removeIf([](const PopupTooltipRoute& route) {
      return !route.owner || !route.triggerRoot || !route.popupSurface;
    });
    if (!hover_.text.isEmpty() && !validRequest(hover_)) clearHover();
    if (!active_.text.isEmpty() && !validRequest(active_)) hideActiveTooltip();
  }

  bool validRequest(const TooltipRequest& request) const {
    if (!request.target) return false;
    if (request.source == TooltipRequest::Source::MenuAction) {
      const auto* menu = qobject_cast<QMenu*>(request.target.data());
      if (!menu || !request.menuAction || !menu->toolTipsVisible() ||
          menu->actionGeometry(request.menuAction) != request.activeRect)
        return false;
    }
    if (!request.route) return true;
    const auto& route = *request.route;
    return route.owner && route.popupSurface && route.popupSurface->isVisible() &&
           pointerInWidgetTree(request.target, route.popupSurface) && routes_.contains(route);
  }

  std::optional<PopupTooltipRoute> popupRouteFor(QWidget* widget) const {
    for (auto it = routes_.crbegin(); it != routes_.crend(); ++it) {
      if (it->popupSurface && it->popupSurface->isVisible() &&
          pointerInWidgetTree(widget, it->popupSurface))
        return *it;
    }
    return std::nullopt;
  }

  QWidget* suppressedTriggerFor(QWidget* widget) const {
    for (const auto& route : routes_) {
      if (route.popupSurface && route.popupSurface->isVisible() &&
          pointerInWidgetTree(widget, route.triggerRoot) && !routeAllowsTriggerTooltip(route))
        return route.triggerRoot;
    }
    return nullptr;
  }

  bool handleHelp(QWidget* widget, QHelpEvent* event) {
    const bool managed = hasOtherManager(widget);
    if (auto* trigger = suppressedTriggerFor(widget); trigger || managed) {
      // A delayed event from the trigger can arrive after a popup option shows its own tip.
      dismissWithin(trigger ? trigger : widget);
      QToolTip::hideText();
      event->setAccepted(managed);
      return true;
    }
    const auto route = popupRouteFor(widget);
    // Grouped controls already scheduled their wake-up on Enter or MouseMove.
    // Qt may deliver its own delayed ToolTip event even after a group reset.
    if (!route && applicationTooltipsEnabled_ && groupFor(widget)) {
      event->setAccepted(pointerInWidgetTree(widget, hover_.target) && !rejected_);
      return true;
    }
    if (!route && !applicationTooltipsEnabled_) return false;
    QToolTip::hideText();
    const auto request = resolveRequest(widget, event->globalPos(), route);
    if (request.text.isEmpty()) {
      clearHover();
      scheduleHide();
      event->ignore();
      return true;
    }
    if (tooltip_->hasActivePresentation()) {
      if (!active_.matches(request)) {
        clearHover();
        showTooltip(request);
      }
      event->setAccepted(tooltip_->hasActivePresentation());
      return true;
    }
    if (hover_.target && hoverElapsed_.isValid()) {
      if (!hover_.contains(widget, event->pos())) {
        event->ignore();
        return true;
      }
      if (!hover_.matches(request)) hoverElapsed_.start();
      hover_ = request;
      scheduleWake();
    } else {
      showTooltip(request);
    }
    event->accept();
    return true;
  }

  void scheduleWake() {
    if (!hover_.target) return;
    const int remaining = wakeDelay(hover_.target) - static_cast<int>(hoverElapsed_.elapsed());
    if (remaining > 0)
      wakeTimer_.start(remaining);
    else
      showPendingTooltip();
  }

  void showPendingTooltip() {
    wakeTimer_.stop();
    showTooltip(hover_);
  }

  void menuActionsChanged(QMenu* menu, const QActionEvent* event) {
    // The event filter runs before QMenu recomputes row geometry. Recheck both
    // requests after layout, including when a different row moves the anchor.
    if (!menuCheckPending_) {
      menuCheckPending_ = true;
      QMetaObject::invokeMethod(
          this,
          [this] {
            menuCheckPending_ = false;
            pruneRoutes();
          },
          Qt::QueuedConnection);
    }
    if (event->type() == QEvent::ActionChanged)
      updateContent(menu, menuActionHelp(menu, event->action()), event->action());
    else if (event->type() == QEvent::ActionRemoved)
      updateContent(menu, {}, event->action());
  }

  void updateContent(QWidget* widget, const QString& text, const QAction* action = nullptr) {
    const auto source =
        action ? TooltipRequest::Source::MenuAction : TooltipRequest::Source::Widget;
    const auto tracks = [&](const TooltipRequest& request) {
      return request.target == widget && request.source == source && request.menuAction == action;
    };
    const bool hovering = tracks(hover_);
    const bool presenting = tracks(active_);
    if (hovering) {
      if (text.isEmpty()) {
        clearHover();
      } else {
        hover_.text = text;
        rejected_ = false;
      }
    }
    if (!presenting) return;
    if (text.isEmpty()) {
      hideActiveTooltip();
      return;
    }
    // Update an open or waiting tip without extending expiry or cancelling a leave.
    active_.text = text;
    tooltip_->setContent(active_.content());
    if (tracks(active_) && !tooltip_->hasActivePresentation()) rejectActiveTooltip();
  }

  void rejectActiveTooltip() {
    rejected_ = hover_.matches(active_);
    hideActiveTooltip();
  }

  void showTooltip(TooltipRequest request) {
    if (!tooltip_ || request.text.isEmpty() || !validRequest(request) ||
        !canPresent(request.target))
      return;

    QWidget* anchor = request.anchor();
    const QRect region = request.activeRect.isValid() ? request.activeRect : request.target->rect();
    const QRect rect = PopupWidgetRect{request.target, region}.mappedTo(anchor);
    if (!rect.isValid()) return;

    const auto content = request.content();
    hideTimer_.stop();
    expireTimer_.stop();
    active_ = request;
    tooltip_->present(request.target, anchor, rect, content);
    // Presentation can dispatch synchronous window, focus and lifecycle events.
    if (!active_.target || !active_.matches(request)) return;
    // Reusing an already visible surface doesn't emit visibleChanged.
    if (tooltip_->isVisible())
      startDisplayTimer();
    else if (!tooltip_->hasActivePresentation())
      rejectActiveTooltip();
  }

  void startDisplayTimer() {
    // A guard can hold the surface until a later refresh. Only actual display
    // starts the expiry clock and makes subsequent group hovers immediate.
    if (!active_.target || expireTimer_.isActive()) return;
    if (!active_.route) {
      if (auto* group = groupFor(active_.target)) group->shown = true;
    }
    expireTimer_.start(tooltipDisplayTime(active_.duration, active_.text));
  }

  void scheduleHide() {
    if (!tooltip_->isVisible()) {
      // A late approval must never show a tip the pointer already left.
      hideActiveTooltip();
    } else if (!hideTimer_.isActive()) {
      hideTimer_.start(kLeaveHideDelayMs);
    }
  }

  void hideActiveTooltip() {
    expireTimer_.stop();
    hideTimer_.stop();
    active_ = {};
    if (tooltip_ && (tooltip_->targetWidget() || tooltip_->hasActivePresentation()))
      tooltip_->clearPresentation();
  }

  void dismissWithin(QWidget* root) {
    if (pointerInWidgetTree(hover_.target, root)) clearHover();
    if (pointerInWidgetTree(active_.target, root)) hideActiveTooltip();
  }

  void hideImmediately() {
    if (hover_.text.isEmpty() && active_.text.isEmpty()) return;
    clearHover();
    hideActiveTooltip();
  }

  QHash<QWidget*, HoverGroup> groups_;
  QVector<PopupTooltipRoute> routes_;
  QPointer<AdTooltip> tooltip_;
  QTimer expireTimer_;
  QTimer hideTimer_;
  QTimer wakeTimer_;
  TooltipRequest active_;
  TooltipRequest hover_;
  QElapsedTimer hoverElapsed_;
  bool rejected_ = false;
  bool menuCheckPending_ = false;
  bool applicationTooltipsEnabled_ = false;
};

namespace {

QtTooltipBridge* tooltipBridge(bool create) {
  static QPointer<QtTooltipBridge> bridge;
  if (!bridge && create && qApp) {
    bridge = new QtTooltipBridge(qApp);
  }
  return bridge;
}

}  // namespace

void installQtTooltipBridge() {
  if (QtTooltipBridge* bridge = tooltipBridge(true)) {
    bridge->enableApplicationTooltips();
  }
  QToolTip::hideText();
}

void showQtTooltip(QWidget* target, const QString& text, int displayTimeMs) {
  if (QtTooltipBridge* bridge = tooltipBridge(true)) {
    bridge->showText(target, text, displayTimeMs);
  }
}

void syncTopLevelPopupTooltipRoute(QObject* owner, QWidget* triggerRoot, QWidget* popupSurface,
                                   bool active) {
  if (QtTooltipBridge* bridge = tooltipBridge(active)) {
    bridge->syncRoute(owner, triggerRoot, popupSurface, active);
  }
}

}  // namespace adqt::widgets::detail

namespace adqt::widgets {

void AdTooltip::setHoverGroupDelay(QWidget* root, HoverDelay delay) {
  if (root) {
    if (auto* bridge = detail::tooltipBridge(true)) bridge->setGroupDelay(root, delay);
  }
}

void AdTooltip::resetHoverGroup(QWidget* root) {
  if (root) {
    if (auto* bridge = detail::tooltipBridge(false)) bridge->resetGroup(root);
  }
}

}  // namespace adqt::widgets
