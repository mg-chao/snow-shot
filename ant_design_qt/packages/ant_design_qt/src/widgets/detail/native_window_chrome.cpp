#include "native_window_chrome.h"

#include <QGuiApplication>
#include <QVariant>
#include <QWidget>
#include <QWindow>

#ifdef Q_OS_MACOS
#include "window_surface_mac_p.h"
#endif
#ifdef Q_OS_WIN
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 28301)
#endif
#include <qt_windows.h>
#include <dwmapi.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
#endif

namespace adqt::widgets::detail {

Qt::WindowFlags nativeWindowChromeFlags() {
#ifdef Q_OS_MACOS
  // AppKit supplies corner clipping and shadow around the expanded content area.
  return Qt::CustomizeWindowHint | Qt::WindowTitleHint | Qt::ExpandedClientAreaHint |
         Qt::NoTitleBarBackgroundHint;
#else
  return Qt::FramelessWindowHint;
#endif
}

bool setWindowStaysOnTop(QWidget* surface, bool enabled) {
  auto flags = surface->windowFlags();
  if (flags.testFlag(Qt::WindowStaysOnTopHint) == enabled) return true;
  flags.setFlag(Qt::WindowStaysOnTopHint, enabled);
#ifdef Q_OS_WIN
  if (surface->internalWinId() && QGuiApplication::platformName() == QStringLiteral("windows")) {
    // Reapplying all window flags would replace the native frame and DWM styles.
    const HWND hwnd =
        reinterpret_cast<HWND>(surface->internalWinId());  // NOLINT(performance-no-int-to-ptr)
    if (!SetWindowPos(hwnd, enabled ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                      SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE)) {
      qWarning("Unable to update window stacking order");
      return false;
    }
    surface->overrideWindowFlags(flags);
    return true;
  }
#endif
  if (auto* handle = surface->windowHandle()) {
    handle->setFlag(Qt::WindowStaysOnTopHint, enabled);
  }
  surface->overrideWindowFlags(flags);
  return true;
}

void applyNativeWindowChrome(QWidget* surface, bool minimizeEnabled, bool maximizeEnabled) {
  if (!surface) return;
#ifdef Q_OS_MACOS
  if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
    applyMacWindowSurfaceChrome(surface, minimizeEnabled, maximizeEnabled);
  }
#endif
#ifdef Q_OS_WIN
  if (QGuiApplication::platformName() != QStringLiteral("windows")) return;
  // Qt transports the native HWND through its integer-valued WId type.
  const HWND hwnd = reinterpret_cast<HWND>(surface->winId());  // NOLINT(performance-no-int-to-ptr)
  if (!hwnd) return;

  LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
  style |= WS_CAPTION | WS_SYSMENU | WS_THICKFRAME;
  style &= ~(WS_MAXIMIZEBOX | WS_MINIMIZEBOX);
  if (minimizeEnabled) style |= WS_MINIMIZEBOX;
  if (maximizeEnabled) style |= WS_MAXIMIZEBOX;
  SetWindowLongPtr(hwnd, GWL_STYLE, style);

  LONG_PTR exStyle = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
  exStyle &= ~WS_EX_LAYERED;
  SetWindowLongPtr(hwnd, GWL_EXSTYLE, exStyle);

  const DWMNCRENDERINGPOLICY renderingPolicy = DWMNCRP_ENABLED;
  DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &renderingPolicy, sizeof(renderingPolicy));
  const MARGINS margins = {1, 1, 1, 1};
  DwmExtendFrameIntoClientArea(hwnd, &margins);
  SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
               SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
#endif
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
  Q_UNUSED(minimizeEnabled)
  Q_UNUSED(maximizeEnabled)
#endif
}

void showWindowWithoutActivating(QWidget* surface) {
#ifdef Q_OS_MACOS
  if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
    showMacWindowWithoutActivating(surface);
    return;
  }
#elif defined(Q_OS_WIN)
  if (QGuiApplication::platformName() == QStringLiteral("windows")) {
    const HWND hwnd =
        reinterpret_cast<HWND>(surface->winId());  // NOLINT(performance-no-int-to-ptr)
    auto* window = surface->windowHandle();
    // Qt copies WA_ShowWithoutActivating when creating a QWidgetWindow. This surface can
    // already exist, so set and restore the property read by the Windows platform plugin.
    constexpr auto kShowWithoutActivating = "_q_showWithoutActivating";
    const QVariant previous = window->property(kShowWithoutActivating);
    window->setProperty(kShowWithoutActivating, true);
    if (surface->isMinimized()) {
      // Qt normally restores a visible minimized window with an activating ShowWindow command.
      if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
      }
      surface->setWindowState(Qt::WindowNoState);
    }
    surface->show();
    const bool topmost = (GetWindowLongPtr(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    SetWindowPos(hwnd, topmost ? HWND_TOPMOST : HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    window->setProperty(kShowWithoutActivating, previous);
    return;
  }
#endif

  const bool previous = surface->testAttribute(Qt::WA_ShowWithoutActivating);
  surface->setAttribute(Qt::WA_ShowWithoutActivating, true);
  if (surface->isMinimized()) {
    surface->setWindowState(surface->windowState() & ~(Qt::WindowMinimized | Qt::WindowActive));
  }
  surface->show();
  surface->setAttribute(Qt::WA_ShowWithoutActivating, previous);
}

}  // namespace adqt::widgets::detail
