// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/components/settingscustomwidget.h"

#include <QPointer>
#include <functional>

class QLabel;
namespace adqt::widgets {
class AdButton;
}

class SpecificAppsSettingsWidget final : public SettingsCustomWidget {
    Q_OBJECT

  public:
    using Picker = std::function<void(QWidget*, std::function<void(QString)>)>;

    SpecificAppsSettingsWidget(
        const snow_shot::presentation::settings::SettingsItemDefinition& definition,
        snow_shot::presentation::settings::SettingsRuntimeSession& session,
        QWidget* parent = nullptr, Picker picker = {});
    void applyTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme) override;
    void retranslateUi() override;

  protected:
    void changeEvent(QEvent* event) override;

  private:
    class Editor;
    void updateButton();
    void openEditor();

    const snow_shot::presentation::settings::SettingsItemDefinition& m_definition;
    snow_shot::presentation::settings::SettingsRuntimeSession& m_session;
    Picker m_picker;
    QLabel* m_title = nullptr;
    QLabel* m_description = nullptr;
    adqt::widgets::AdButton* m_manage = nullptr;
    QPointer<Editor> m_editor;
};
