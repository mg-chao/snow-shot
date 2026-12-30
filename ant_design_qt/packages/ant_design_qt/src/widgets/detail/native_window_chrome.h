#pragma once

#include <Qt>

class QWidget;

namespace adqt::widgets::detail {

// Native frame decoration for windows that paint their own header and controls.
Qt::WindowFlags nativeWindowChromeFlags();
// Update stacking without hiding, activating or recreating a custom-framed window.
// On Windows the HWND and QWidget are updated directly to preserve DWM styles.
// A later QWindow::setFlags() must take WindowStaysOnTopHint from the QWidget.
bool setWindowStaysOnTop(QWidget* surface, bool enabled);
void applyNativeWindowChrome(QWidget* surface, bool minimizeEnabled = false,
                             bool maximizeEnabled = false);
#ifdef Q_OS_MACOS
void layoutMacWindowCaption(QWidget* surface, int height);
void syncMacModalCaption(QWidget* caption, QWidget* pin);
#endif
void showWindowWithoutActivating(QWidget* surface);

}  // namespace adqt::widgets::detail
