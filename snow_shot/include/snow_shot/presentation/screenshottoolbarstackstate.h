// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/storage/screenshottoolbarlayout.h"

#include <QHash>
#include <algorithm>

namespace snow_shot::presentation::toolbar_layout {

// One instance per toolbar section. A normalized layout places an item at most once.
// Position order identifies a stack even when the current edition hides some members.
class ToolbarStackState {
  public:
    void setLayout(const storage::ScreenshotToolbarLayout& layout, const QString& active = {}) {
        QHash<QStringList, QString> next;
        for (const auto& position : layout.positions) {
            if (position.size() < 2)
                continue;
            // Only a newly formed stack inherits an already active tool. A command
            // such as Undo can be the last choice while Shape is still active.
            const auto initial = position.contains(active) ? active : QString{};
            next.insert(position, m_entries.value(position, initial));
        }
        m_entries.swap(next);
    }

    bool remember(const QString& item) {
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
            if (!it.key().contains(item))
                continue;
            if (it.value() == item)
                return false;
            it.value() = item;
            return true;
        }
        return false;
    }

    [[nodiscard]] QString rememberedEntry(const QStringList& position) const {
        return position.size() > 1 ? m_entries.value(position) : QString{};
    }

  private:
    QHash<QStringList, QString> m_entries;
};

struct StackPresentation {
    QStringList position;
    QStringList itemIds;
    QStringList popoverItemIds;

    [[nodiscard]] QString entryItemId() const {
        return popoverItemIds.value(0);
    }

    [[nodiscard]] QString selectedItemId(const ToolbarStackState& state) const {
        if (itemIds.size() < 2)
            return entryItemId();
        const auto selected = state.rememberedEntry(position);
        return itemIds.contains(selected) ? selected : entryItemId();
    }

    [[nodiscard]] QString displayedItemId(const ToolbarStackState& state, const QString& active,
                                          bool alwaysShowFirst) const {
        if (alwaysShowFirst)
            return itemIds.contains(active) ? active : entryItemId();
        return selectedItemId(state);
    }
};

template <typename IsAvailable>
[[nodiscard]] StackPresentation stackPresentation(const QStringList& position,
                                                  IsAvailable isAvailable) {
    StackPresentation result;
    result.position = position;
    for (const QString& itemId : position) {
        if (isAvailable(itemId))
            result.itemIds.push_back(itemId);
    }
    // Settings store a vertical stack from top to bottom. The bottom available tool is
    // the initial trigger and the leftmost option in the horizontal popover.
    result.popoverItemIds = result.itemIds;
    std::reverse(result.popoverItemIds.begin(), result.popoverItemIds.end());
    return result;
}

} // namespace snow_shot::presentation::toolbar_layout
