#pragma once

#include <Qt>

class QWidget;

namespace adqt::widgets::detail {

// Native frame decoration for windows that paint their own header and controls.
Qt::WindowFlags nativeWindowChromeFlags();
void applyNativeWindowChrome(QWidget* surface, bool minimizeEnabled = false,
                             bool maximizeEnabled = false);
#ifdef Q_OS_MACOS
void layoutMacWindowCaption(QWidget* surface, int height);
void syncMacModalCaption(QWidget* caption, QWidget* pin);
#endif
void showWindowWithoutActivating(QWidget* surface);

}  // namespace adqt::widgets::detail
