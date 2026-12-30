// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonValue>
#include <QMap>
#include <QSet>
#include <QStringList>

namespace snow_shot::shortcuts {
class LocalShortcutIndex;
struct ShortcutBinding;
} // namespace snow_shot::shortcuts

namespace snow_shot::storage {

// An explicit edit is atomic. Check both acquired and released chords.
struct LocalShortcutValidation {
    enum class Failure { None, Invalid, AlreadyInUse };
    Failure failure = Failure::None;
    QStringList conflictKeys;

    [[nodiscard]] bool valid() const {
        return failure == Failure::None;
    }
};

// A recorded candidate can be an additional alias. Only a complete edit
// supplies enough information to decide which old chords are being released.
[[nodiscard]] LocalShortcutValidation
validateLocalShortcutCandidate(const shortcuts::LocalShortcutIndex& current, const QString& key,
                               const shortcuts::ShortcutBinding& binding);

[[nodiscard]] LocalShortcutValidation
validateLocalShortcutChanges(const shortcuts::LocalShortcutIndex& current,
                             const QMap<QString, QJsonValue>& changes);
[[nodiscard]] LocalShortcutValidation
validateLocalShortcutChanges(const QMap<QString, QJsonValue>& current,
                             const QMap<QString, QJsonValue>& changes);

// Atomic constraints for a batch of application shortcuts, including transfers
// across settings categories. A command can participate through multiple aliases.
[[nodiscard]] QMap<QString, QSet<QString>>
localShortcutDependencies(const QMap<QString, QJsonValue>& current,
                          const QMap<QString, QJsonValue>& changes);

// Ownership is computed from the public snapshot. Only edits eligible for upload
// replace their confirmed assignments. Unsupported lists are opaque to repairs.
struct CloudShortcutAssignments {
    QMap<QString, QJsonValue> confirmed;
    QMap<QString, QJsonValue> pending;
    QSet<QString> availableDefaults;
    QMap<QString, QJsonValue> unsupported;
};

// Pending transfers may require a factory owner or retire obsolete pin aliases.
// Ordinary conflicts go through atomic edit validation.
[[nodiscard]] QMap<QString, QJsonValue>
cloudShortcutRepairs(const CloudShortcutAssignments& assignments);

// Restore compatible factory aliases for omitted keys and defaults already
// filled by the caller. Only return changes to keys in the input, so a sparse
// archive never imports an inferred assignment as an explicit edit.
[[nodiscard]] QMap<QString, QJsonValue>
snapshotShortcutRepairs(const QMap<QString, QJsonValue>& values,
                        const QSet<QString>& defaultedKeys = {});

} // namespace snow_shot::storage
