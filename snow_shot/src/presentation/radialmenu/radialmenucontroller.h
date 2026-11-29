// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/globalmousegesture.h"
#include "snow_shot/presentation/globalshortcuttypes.h"
#include "snow_shot/storage/radialmenusettings.h"
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QTransform>
#include <QtGui/qwindowdefs.h>
#include <functional>
#include <memory>
#include <optional>

class QScreen;
namespace snow_shot::presentation {
class GlobalShortcutManager;
class RadialMenuPopup;

class RadialMenuController final : public QObject {
    Q_OBJECT
  public:
    explicit RadialMenuController(GlobalShortcutManager& shortcuts, QObject* parent = nullptr,
                                  std::function<QPointF()> pointer = {});
    ~RadialMenuController() override;
    void openPicker();
    void activateShortcut(int registrationId);
    void handleGesture(const GlobalMouseDragEvent& event);
    void cancel();
    void pollInput();

  signals:
    void actionRequested(snow_shot::presentation::GlobalShortcutAction action);
    void showMainWindowRequested();
#ifdef Q_OS_WIN
    void toggleWindowAlwaysOnTopRequested(QPoint physicalPosition, WId wheelWindow);
#endif
    void gestureEnded(quint64 id);

  private:
    enum class Mode { Closed, Click, Shortcut, Drag };
    void begin(Mode mode, QPointF position, QScreen* screen);
    void finish(int target, std::optional<QPoint> physicalPosition = std::nullopt);
    [[nodiscard]] QPointF pointerPosition() const;
    [[nodiscard]] storage::RadialMenuLayout availableTools(bool translationPageEnabled) const;

    GlobalShortcutManager& m_shortcuts;
    std::function<QPointF()> m_pointer;
    std::unique_ptr<RadialMenuPopup> m_popup;
    QTimer m_timer;
    QPointer<QScreen> m_screen;
    QSet<int> m_heldBindings;
    int m_trigger = 0;
    quint64 m_gesture = 0;
    QTransform m_toLogical;
    storage::RadialMenuLayout m_tools;
    Mode m_mode = Mode::Closed;
    bool m_escapeDown = false;
};
} // namespace snow_shot::presentation
