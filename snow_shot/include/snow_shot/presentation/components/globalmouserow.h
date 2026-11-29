#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_GLOBALMOUSEROW_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_GLOBALMOUSEROW_H

#include "snow_shot/presentation/components/shortcutconfigurationbutton.h"
#include "snow_shot/presentation/components/actionrow.h"
#include "snow_shot/presentation/settings/settingscatalog.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"

#include <QPointer>
#include <QWidget>

class QLabel;
class QEvent;
class QMouseEvent;
namespace snow_shot::presentation::components::form_fields {
class FormField;
}
namespace adqt::widgets {
class AdFormItem;
class AdModal;
class AdSelect;
} // namespace adqt::widgets
namespace snow_shot::presentation::settings {
class SettingsRuntimeSession;
struct SettingsFieldDescriptor;
}

class GlobalMouseRow final : public ActionRow {
    Q_OBJECT

  public:
    GlobalMouseRow(const QString& title,
                   snow_shot::presentation::settings::SettingsGlobalMouseAction action,
                   snow_shot::presentation::settings::SettingsRuntimeSession& runtimeSession,
                   const snow_shot::presentation::styles::ThemeColorScheme& colorScheme,
                   QWidget* parent = nullptr);

    void setTitle(const QString& title);
    void setCombination(
        const snow_shot::presentation::settings::SettingsGlobalMouseCombination& combination);
    [[nodiscard]] ShortcutConfigurationButton* configurationButton() const;
    void applyTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme) override;
    void retranslateUi();

  signals:
    void dragRequested(snow_shot::presentation::settings::SettingsGlobalMouseAction action);

  protected:
    void changeEvent(QEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

  private:
    void openConfigurationDialog();
    void syncButton();
    void syncModalText();
    void syncModalValidation(bool unregisterFailed = false);
    [[nodiscard]] snow_shot::presentation::settings::SettingsGlobalMouseCombination
    modalCombination() const;

    QString m_title;
    snow_shot::presentation::settings::SettingsGlobalMouseAction m_action;
    snow_shot::presentation::settings::SettingsRuntimeSession& m_runtimeSession;
    snow_shot::presentation::settings::SettingsGlobalMouseCombination m_combination;
    ShortcutConfigurationButton* m_button = nullptr;
    QPointer<adqt::widgets::AdModal> m_modal;
    QPointer<adqt::widgets::AdFormItem> m_activationField;
    QPointer<snow_shot::presentation::components::form_fields::FormField> m_activationController;
    QPointer<adqt::widgets::AdFormItem> m_mouseButtonField;
    QPointer<snow_shot::presentation::components::form_fields::FormField> m_mouseButtonController;
    QPointer<QLabel> m_validationLabel;
    const snow_shot::presentation::settings::SettingsFieldDescriptor* m_conflictOwner = nullptr;
    QPointer<adqt::widgets::AdSelect> m_activationSelect;
    QPointer<adqt::widgets::AdSelect> m_mouseButtonSelect;
};

#endif // SNOW_SHOT_PRESENTATION_COMPONENTS_GLOBALMOUSEROW_H
