#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_SHORTCUTKEYROW_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_SHORTCUTKEYROW_H

#include "icon_core.h"
#include "snow_shot/presentation/globalshortcuttypes.h"
#include "snow_shot/presentation/shortcutremovalconflict.h"
#include "snow_shot/presentation/components/actionrow.h"
#include "snow_shot/shortcuts/shortcutbinding.h"
#include "snow_shot/shortcuts/localshortcutcatalog.h"

#include <QString>
#include <QStringList>

#include <functional>
#include <optional>

#include "snow_shot/presentation/styles/themecolorscheme.h"

class QWidget;
class InfoTooltipIcon;
class QLabel;
class QColor;
class QEvent;
class QPaintEvent;
class QObject;
namespace snow_shot::presentation::styles {
struct MainWindowComponentMetricToken;
struct ThemeAliasMetricToken;
} // namespace snow_shot::presentation::styles
struct ShortcutKeyRowConfig {
    using CommitEdit = std::function<bool(const snow_shot::presentation::ShortcutEdit&)>;
    using ConflictClearer =
        std::function<bool(const snow_shot::presentation::ShortcutConflictOwner&,
                           const snow_shot::shortcuts::ShortcutBinding&)>;

    enum class Presentation {
        ActionCard,
        CompactFormField,
    };

    using RemovalValidator =
        std::function<std::optional<snow_shot::presentation::ShortcutRemovalConflict>(
            const snow_shot::shortcuts::ShortcutBindingList&)>;

    QString title;
    adqt::icons::IconRef iconRef;
    snow_shot::shortcuts::ShortcutBindingList shortcuts;
    snow_shot::presentation::GlobalShortcutRegistrationState registrationState;
    QString rowState;
    bool useStableBorder = false;
    int maxShortcutCount = 2;
    std::function<snow_shot::presentation::GlobalShortcutValidationResult(
        const snow_shot::shortcuts::ShortcutBinding&)>
        shortcutValidator;
    std::function<QString(const snow_shot::presentation::ShortcutConflictOwner&)> conflictTitle;
    CommitEdit commitEdit;
    // The status popup edits a saved registration without a configuration dialog.
    ConflictClearer clearConflict;
    std::function<quint64()> suspendGlobalShortcuts;
    std::function<void(quint64)> resumeGlobalShortcuts;
    std::function<void()> showDefaultAppSetting;
    bool adjustableDelay = false;
    int delaySeconds = 3;
    std::function<bool(int)> delaySetter;
    bool showRegistrationStatus = true;
    std::optional<snow_shot::shortcuts::LocalShortcutCategory> localCategory;
    RemovalValidator removalValidator;
    bool allowModifierOnlyShift = false;
    bool allowModifierOnlyAlt = false;
    Presentation presentation = Presentation::ActionCard;
};

class ShortcutKeyRow : public ActionRow {
    Q_OBJECT

  public:
    explicit ShortcutKeyRow(
        const ShortcutKeyRowConfig& config,
        const snow_shot::presentation::styles::ThemeAliasMetricToken& metric,
        const snow_shot::presentation::styles::MainWindowComponentMetricToken& mainWindowMetric,
        QWidget* parent = nullptr);
    void applyTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme) override;
    void setTitle(const QString& title);
    void retranslateUi();
    void
    setRegistrationState(const snow_shot::presentation::GlobalShortcutRegistrationState& state);
    void setDelaySeconds(int seconds);
    [[nodiscard]] int delaySeconds() const;

  signals:
    void applicationShortcutsRequested();
    void shortcutsChanged(const snow_shot::shortcuts::ShortcutBindingList& shortcuts);
    void delaySecondsChanged(int seconds);

  protected:
    bool event(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    void openShortcutConfigDialog();
    [[nodiscard]] QString delayDisplayTitle() const;
    bool adjustDelayFromWheel(QEvent* event);
    void syncDelayUnderline();
    void syncRegistrationStatus();
    [[nodiscard]] QString registrationTooltipText(bool withLinks = false) const;
    void syncRegistrationConflictActions(InfoTooltipIcon& trigger);

    QWidget* m_delayUnderline = nullptr;
    adqt::widgets::AdButton* m_shortcutButton = nullptr;
    QString m_baseTitle;
    snow_shot::presentation::GlobalShortcutRegistrationState m_registrationState;
    bool m_showRegistrationStatus = true;
    std::optional<snow_shot::shortcuts::LocalShortcutCategory> m_localCategory;
    ShortcutKeyRowConfig::RemovalValidator m_removalValidator;
    bool m_allowModifierOnlyShift = false;
    bool m_allowModifierOnlyAlt = false;
    int m_maxShortcutCount = 2;
    bool m_adjustableDelay = false;
    int m_delaySeconds = 3;
    std::function<bool(int)> m_delaySetter;
    std::function<snow_shot::presentation::GlobalShortcutValidationResult(
        const snow_shot::shortcuts::ShortcutBinding&)>
        m_shortcutValidator;
    std::function<QString(const snow_shot::presentation::ShortcutConflictOwner&)> m_conflictTitle;
    ShortcutKeyRowConfig::CommitEdit m_commitEdit;
    ShortcutKeyRowConfig::ConflictClearer m_clearConflict;
    std::function<quint64()> m_suspendGlobalShortcuts;
    std::function<void(quint64)> m_resumeGlobalShortcuts;
    std::function<void()> m_showDefaultAppSetting;
};

#endif // SNOW_SHOT_PRESENTATION_COMPONENTS_SHORTCUTKEYROW_H
