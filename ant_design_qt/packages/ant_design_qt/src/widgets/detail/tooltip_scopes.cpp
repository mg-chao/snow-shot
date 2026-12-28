#include "tooltip_scopes.h"

#include <QApplicationStatic>
#include <QEvent>
#include <QWidget>

#include <utility>

namespace adqt::widgets::detail {

Q_APPLICATION_STATIC(TooltipScopes, tooltipScopes)

TooltipScopes& TooltipScopes::instance() { return *tooltipScopes; }

void TooltipScopes::addToolbar(QWidget* root) { setScope(root, {true, nullptr}); }

void TooltipScopes::setPopupTrigger(QWidget* surface, QWidget* trigger) {
  setScope(surface, {false, trigger});
}

void TooltipScopes::setScope(QWidget* widget, Scope scope) {
  auto [it, inserted] = scopes_.tryEmplace(widget, scope);
  if (inserted) {
    connect(widget, &QObject::destroyed, this, [this, widget] { scopes_.remove(widget); });
  } else {
    // An explicitly styled root takes precedence over an inherited popup style.
    if (it->toolbar || (!scope.toolbar && it->trigger == scope.trigger)) return;
    it.value() = scope;
  }
  emit changed(widget);
}

bool TooltipScopes::isPopup(const QWidget* widget) const {
  const auto it = scopes_.constFind(widget);
  return it != scopes_.cend() && !it->toolbar;
}

TooltipScopes::Path TooltipScopes::resolve(QWidget* widget) const {
  Path path;
  // Popup links can cycle. A hidden surface ends the path until it is shown again.
  while (widget && !path.widgets.contains(widget)) {
    path.widgets.append(widget);
    const auto it = scopes_.constFind(widget);
    if (it == scopes_.cend()) {
      if (widget->isWindow()) break;
      widget = widget->parentWidget();
      continue;
    }
    path.inToolbar = it->toolbar;
    if (it->toolbar || !widget->isVisible()) break;
    widget = it->trigger;
  }
  return path;
}

TooltipScopeObserver::TooltipScopeObserver() {
  connect(&TooltipScopes::instance(), &TooltipScopes::changed, this,
          [this](const QPointer<QWidget>& widget) {
            if (widget && path_.widgets.contains(widget)) refresh();
          });
}

void TooltipScopeObserver::setTrigger(QWidget* trigger) {
  auto next = TooltipScopes::instance().resolve(trigger);
  for (const auto& widget : std::as_const(path_.widgets)) {
    if (widget && !next.widgets.contains(widget)) widget->removeEventFilter(this);
  }
  for (const auto& widget : std::as_const(next.widgets)) {
    if (!path_.widgets.contains(widget)) widget->installEventFilter(this);
  }
  path_ = std::move(next);
}

bool TooltipScopeObserver::eventFilter(QObject* watched, QEvent* event) {
  const auto type = event->type();
  const bool popupVisibilityChanged =
      (type == QEvent::Show || type == QEvent::Hide) &&
      TooltipScopes::instance().isPopup(static_cast<QWidget*>(watched));
  if (type != QEvent::ParentChange && !popupVisibilityChanged) return false;
  const QPointer<QObject> receiver(watched);
  refresh();
  return !receiver;
}

void TooltipScopeObserver::refresh() {
  const bool previous = inToolbar();
  setTrigger(path_.widgets.value(0));
  if (inToolbar() != previous) emit toolbarChanged();
}

}  // namespace adqt::widgets::detail
