// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <QFrame>

class QHBoxLayout;
class QIcon;
class QLabel;
class QToolButton;

namespace adqt::widgets {

// On Cocoa, AppKit draws the window title and owns the standard buttons.
class WindowCaption : public QFrame {
  Q_OBJECT
 public:
  explicit WindowCaption(QWidget* parent);
  QLabel* titleLabel() const { return title_; }
  QToolButton* pinButton() const { return pin_; }
  QToolButton* minimizeButton() const { return minimize_; }
  QToolButton* maximizeButton() const { return maximize_; }
  QToolButton* closeButton() const { return close_; }
  void setControlsVisible(bool pin, bool minimize, bool maximize, bool close);
  void setMaximized(bool maximized);
  void setCaptionColors(const QColor& text, const QColor& inactiveText, const QColor& background);
#ifdef Q_OS_WIN
  void setIcon(const QIcon& icon);
#endif
#ifdef Q_OS_MACOS
  void syncNativeTitleBar();
#endif

 private:
#ifdef Q_OS_WIN
  class CaptionIcon;
  CaptionIcon* icon_;
  QHBoxLayout* titleLayout_;
#endif
  QLabel* title_;
  QToolButton* pin_;
  QToolButton* minimize_;
  QToolButton* maximize_;
  QToolButton* close_;
};

}  // namespace adqt::widgets
