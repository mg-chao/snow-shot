// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/storage/configurationstore.h"

#include <utility>

namespace snow_shot::presentation {

// Swaps and resets commit several bindings together. Refresh a consumer once per
// transaction, before valueChanged notifications, and ignore identical writes.
template <typename Matches, typename Refresh>
void observeShortcutChanges(storage::ConfigurationStore& store, QObject* owner, Matches matches,
                            Refresh refresh) {
    QObject::connect(&store, &storage::ConfigurationStore::valuesCommitted, owner,
                     [matches = std::move(matches), refresh = std::move(refresh)](
                         storage::ConfigurationWriteOrigin, const auto& before, const auto& after) {
                         for (auto it = after.cbegin(); it != after.cend(); ++it) {
                             if (matches(it.key()) && before.value(it.key()) != it.value()) {
                                 refresh();
                                 return;
                             }
                         }
                     });
}

} // namespace snow_shot::presentation
