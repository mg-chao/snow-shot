// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/shortcuts/pinnedshortcutcontext.h"
#include "snow_shot/shortcuts/screenshotshortcutcontext.h"
#include "snow_shot/shortcuts/screenshotshortcut.h"

#include <QGuiApplication>

#include <utility>

namespace snow_shot::shortcuts {
namespace {
template <Qt::Key Key> PhysicalKey position() {
    static const auto key = resolveShortcut(QKeyCombination(Key)).key;
    return key;
}

bool selectAll(ResolvedShortcut shortcut) {
    // Configuration migration also runs under QCoreApplication, without a platform theme.
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance()))
        return shortcut == ResolvedShortcut{position<Qt::Key_A>(), Qt::ControlModifier};
    return standardShortcuts(QKeySequence::SelectAll).contains(shortcut);
}
} // namespace

bool canvasShortcutAllowed(QStringView key, ResolvedShortcut shortcut) {
    const auto [positionKey, modifiers] = shortcut;
    if (positionKey == position<Qt::Key_Escape>())
        return key == u"screenshot_shortcuts/cancel_screenshot";
    if (positionKey == position<Qt::Key_Backspace>() || positionKey == position<Qt::Key_Delete>())
        return false;
    if (positionKey == position<Qt::Key_F4>())
        return isExclusiveCanvasShortcut(shortcut);
    if (modifiers == Qt::NoModifier &&
        (positionKey == position<Qt::Key_Comma>() || positionKey == position<Qt::Key_Period>()))
        return key == u"screenshot_shortcuts/previous_screenshot_history" ||
               key == u"screenshot_shortcuts/next_screenshot_history";
    if (modifiers == Qt::ControlModifier) {
        if (positionKey == position<Qt::Key_C>())
            return key == u"screenshot_shortcuts/copy_to_clipboard";
        if (positionKey == position<Qt::Key_Z>())
            return key == u"screenshot_shortcuts/undo";
    }
    return key != u"screenshot_shortcuts/text_recognition_copy" || !selectAll(shortcut);
}

bool isExclusiveCanvasShortcut(ResolvedShortcut shortcut) {
    const auto [key, modifiers] = shortcut;
    if (key == position<Qt::Key_F4>())
        return modifiers != Qt::NoModifier && modifiers != Qt::AltModifier;
    if (key == position<Qt::Key_Z>())
        return modifiers.testFlag(Qt::ControlModifier) && modifiers != Qt::ControlModifier;
    return key == position<Qt::Key_C>() && modifiers == (Qt::ControlModifier | Qt::ShiftModifier);
}

ShortcutOverlap localShortcutOverlap(QStringView first, QStringView second) {
    using Overlap = ShortcutOverlap;
    const auto split = first.indexOf(u'/');
    const auto otherSplit = second.indexOf(u'/');
    const auto scope = first.left(split);
    auto otherScope = second.left(otherSplit);
    if (scope == otherScope) {
        const auto id = first.sliced(split + 1);
        const auto otherId = second.sliced(otherSplit + 1);
        if (scope == u"screenshot_shortcuts" && !screenshotShortcutActionsMayConflict(id, otherId))
            return Overlap::None;
        if (scope == u"pin_to_screen_shortcuts" && !pinnedShortcutActionsMayConflict(id, otherId))
            return Overlap::None;
        return Overlap::Always;
    }

    // Resize window is only available in the editor, so it cannot yield an exclusive
    // chord while editing and use it in view mode like the other pin commands.
    if ((first == pinnedResizeKey && isPinnedEditorShortcut(second)) ||
        (second == pinnedResizeKey && isPinnedEditorShortcut(first)))
        return Overlap::ExclusiveOnly;

    if (otherScope == u"screenshot_shortcuts") {
        std::swap(first, second);
        otherScope = scope;
    } else if (scope != u"screenshot_shortcuts") {
        return Overlap::None;
    }
    if (otherScope == u"drawing_shortcuts") {
        // An unavailable history command must never fall through to Reset canvas.
        if (isCanvasHistoryShortcut(first) && second == u"drawing_shortcuts/reset_canvas")
            return Overlap::Always;
        return Overlap::ExclusiveOnly;
    }
    if (otherScope == u"pin_to_screen_shortcuts") {
        const auto* action = screenshotShortcutForKey(first);
        const auto target = isPinnedPlaybackShortcut(second.sliced(otherScope.size() + 1))
                                ? ShortcutTarget::PinnedPlayback
                                : ShortcutTarget::PinnedWindow;
        if (action && action->targetsWindow(target))
            return Overlap::Always;
    }
    return Overlap::None;
}

bool conflictsOn(ShortcutOverlap overlap, ResolvedShortcut shortcut) {
    return overlap == ShortcutOverlap::Always ||
           (overlap == ShortcutOverlap::ExclusiveOnly && isExclusiveCanvasShortcut(shortcut));
}

void LocalShortcutOwners::add(const QString& key, ResolvedShortcut shortcut) {
    if (shortcut.valid())
        m_owners.insert(shortcut, key);
}

bool LocalShortcutOwners::conflicts(QStringView key, ResolvedShortcut shortcut) const {
    const auto [begin, end] = m_owners.equal_range(shortcut);
    for (auto it = begin; it != end; ++it) {
        if (conflictsOn(localShortcutOverlap(key, *it), shortcut))
            return true;
    }
    return false;
}

void LocalShortcutOwners::removeConflicts(QStringView key, ShortcutBindingList& bindings) const {
    bindings.removeIf(
        [&](const auto& binding) { return conflicts(key, resolveShortcut(binding)); });
}
} // namespace snow_shot::shortcuts
