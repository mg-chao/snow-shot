#ifndef SNOW_SHOT_PRESENTATION_SCREENRECORDINGSHORTCUTCONTROLLER_H
#define SNOW_SHOT_PRESENTATION_SCREENRECORDINGSHORTCUTCONTROLLER_H

#include "snow_shot/presentation/windowshortcutmanager.h"

#include <QMap>
#include <QPointer>

class ScreenRecordingAreaWindow;
class ScreenRecordingToolbarWindow;

class ScreenRecordingShortcutController final : public QObject {
  public:
    ScreenRecordingShortcutController(ScreenRecordingAreaWindow& area,
                                      ScreenRecordingToolbarWindow& toolbar,
                                      QObject* parent = nullptr);
    void setAreaActions(std::function<bool()> canChange,
                        std::function<void(bool previous)> navigateHistory,
                        std::function<bool()> selectCurrentScreen);

  private:
    using ShortcutManager = snow_shot::presentation::WindowShortcutManager;
    bool canActivate(const ShortcutManager::ActivationContext& context) const;
    bool canChangeArea(const ShortcutManager::ActivationContext& context) const;
    void reloadConfiguredShortcuts();

    QPointer<ScreenRecordingAreaWindow> m_area;
    QPointer<ScreenRecordingToolbarWindow> m_toolbar;
    ShortcutManager m_shortcutManager;
    QMap<QString, ShortcutManager::BindingHandle> m_recordingBindings;
    QMap<QString, ShortcutManager::BindingHandle> m_recordingTapBindings;
    QMap<QString, ShortcutManager::BindingHandle> m_drawingBindings;
    std::function<bool()> m_canChangeArea;
    std::function<void(bool)> m_navigateAreaHistory;
    std::function<bool()> m_selectCurrentScreen;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENRECORDINGSHORTCUTCONTROLLER_H
