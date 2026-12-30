#ifndef SNOW_SHOT_PRESENTATION_GLOBALSHORTCUTTYPES_H
#define SNOW_SHOT_PRESENTATION_GLOBALSHORTCUTTYPES_H

#include "snow_shot/shortcuts/globalactioncatalog.h"
#include "snow_shot/shortcuts/shortcutbinding.h"

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>
#include <variant>

namespace snow_shot::presentation {
[[nodiscard]] constexpr bool controlsGlobalShortcutGates(GlobalShortcutAction action) {
    return action == GlobalShortcutAction::ToggleGlobalShortcuts ||
           action == GlobalShortcutAction::ToggleFocusedWindowRules;
}

enum class GlobalShortcutStatus {
    Unset,
    Registered,
    PartiallyRegistered,
    Failed,
    Disabled,
};

enum class GlobalShortcutFailureReason {
    None,
    InvalidShortcut,
    AlreadyInUse,
    UnsupportedPlatform,
    SystemError,
};

struct GlobalShortcutBindingResult {
    QString shortcut;
    bool registered = false;
    GlobalShortcutFailureReason failureReason = GlobalShortcutFailureReason::None;
    qint64 nativeErrorCode = 0;
    snow_shot::shortcuts::ShortcutBinding binding;
    std::optional<GlobalShortcutAction> conflictingAction = std::nullopt;
};

struct GlobalShortcutRegistrationState {
    GlobalShortcutAction action = GlobalShortcutAction::Screenshot;
    snow_shot::shortcuts::ShortcutBindingList shortcuts;
    GlobalShortcutStatus status = GlobalShortcutStatus::Unset;
    QVector<GlobalShortcutBindingResult> bindings;
};

// A missing value means the native input state cannot be observed safely.
struct GlobalShortcutInputState {
    bool anyShortcutKeyDown = false;
    bool escapeDown = false;
    bool escapeIsShortcutKey = false;
};

struct GlobalShortcutBackendResult {
    bool registered = false;
    GlobalShortcutFailureReason failureReason = GlobalShortcutFailureReason::None;
    qint64 nativeErrorCode = 0;
};

using ShortcutConflictOwner = std::variant<GlobalShortcutAction, QString>;
using ShortcutConflictOwners = QList<ShortcutConflictOwner>;

// Dialog-local intent. Each approval applies to one specific owner and alias.
// The storage transaction checks the original list and every release again.
struct ShortcutReassignment {
    ShortcutConflictOwner owner;
    shortcuts::ShortcutBinding binding;
};

struct ShortcutEdit {
    shortcuts::ShortcutBindingList original;
    shortcuts::ShortcutBindingList bindings;
    QList<ShortcutReassignment> reassignments;
};

struct GlobalShortcutValidationResult {
    QString shortcut;
    bool supported = false;
    GlobalShortcutFailureReason failureReason = GlobalShortcutFailureReason::InvalidShortcut;
    snow_shot::shortcuts::ShortcutBinding binding;
    // The complete proposed release list, with the native winner first for
    // global shortcuts. Empty on failure if no reassignment can be offered.
    ShortcutConflictOwners conflictOwners = {};
};
} // namespace snow_shot::presentation

Q_DECLARE_METATYPE(snow_shot::presentation::GlobalShortcutAction)
Q_DECLARE_METATYPE(snow_shot::presentation::GlobalShortcutRegistrationState)

#endif // SNOW_SHOT_PRESENTATION_GLOBALSHORTCUTTYPES_H
