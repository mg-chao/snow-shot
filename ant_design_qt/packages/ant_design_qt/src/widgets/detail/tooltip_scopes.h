#pragma once

#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>

class QWidget;

namespace adqt::widgets::detail {

// Styling is independent of hover groups and native popup input routing.
// A popup in either layer belongs to the control that opened it.
class TooltipScopes final : public QObject {
  Q_OBJECT

 public:
  static TooltipScopes& instance();

  void addToolbar(QWidget* root);
  void setPopupTrigger(QWidget* surface, QWidget* trigger);
  bool isPopup(const QWidget* widget) const;

  struct Path {
    QList<QPointer<QWidget>> widgets;
    bool inToolbar = false;
  };
  Path resolve(QWidget* widget) const;

 signals:
  void changed(const QPointer<QWidget>& widget);

 private:
  struct Scope {
    bool toolbar = false;
    QPointer<QWidget> trigger;
  };

  void setScope(QWidget* widget, Scope scope);
  QHash<const QWidget*, Scope> scopes_;
};

// Track the logical path independently of the popup's paint and input lifetimes.
class TooltipScopeObserver final : public QObject {
  Q_OBJECT

 public:
  TooltipScopeObserver();
  // A presentation sets its trigger and shortcut together. Only subsequent
  // changes to the widget tree or popup links emit toolbarChanged().
  void setTrigger(QWidget* trigger);
  bool inToolbar() const { return path_.inToolbar; }

 signals:
  void toolbarChanged();

 private:
  bool eventFilter(QObject* watched, QEvent* event) override;
  void refresh();

  TooltipScopes::Path path_;
};

}  // namespace adqt::widgets::detail
