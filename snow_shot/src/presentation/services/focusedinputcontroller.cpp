// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/focusedinputcontroller.h"

#include "snow_shot/platform/applicationpath.h"
#include "snow_shot/shortcuts/globalactioncatalog.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include <utility>

namespace snow_shot::presentation {
namespace {
using platform::FullscreenWindowFilter;
using platform::WindowMatch;
using Watch = platform::FocusedWindowWatch;

bool isFocusRule(const QString& key) {
    return key == QStringLiteral("global_shortcuts/disable_on_focused_fullscreen_window") ||
           key == QStringLiteral("global_shortcuts/fullscreen_disable_scope") ||
           key == QStringLiteral("global_shortcuts/fullscreen_window_filter") ||
           key == QStringLiteral("global_shortcuts/specific_apps");
}

void collectShortcut(GlobalInputUpdate& update, const QString& key) {
    if (!key.startsWith(QStringLiteral("global_shortcuts/")))
        return;
    for (const auto& traits : globalActionTraitsCatalog) {
        if (key == QLatin1StringView(traits.configurationKey)) {
            update.shortcutActions.append(traits.action);
            return;
        }
    }
}

template <typename Apply>
QMetaObject::Connection observeInputSettings(QObject* receiver, Apply apply) {
    return QObject::connect(
        &storage::ApplicationStorage::instance().configuration(),
        &storage::ConfigurationStore::valuesApplied, receiver,
        [apply = std::move(apply)](const QStringList& changed, const QStringList& reapplied) {
            GlobalInputUpdate update;
            bool rulesChanged = false;
            for (const auto& key : changed) {
                if (isFocusRule(key))
                    rulesChanged = true;
                else if (key.startsWith(QStringLiteral("global_mouse/")))
                    update.mouseBindingsChanged = true;
                else if (key == QStringLiteral("extended_features/translation_page_enabled"))
                    update.shortcutEligibilityChanged = true;
                else
                    collectShortcut(update, key);
            }
            // A user can explicitly retry a failed registration with the same binding.
            for (const auto& key : reapplied)
                collectShortcut(update, key);
            if (rulesChanged || !update.empty())
                apply(std::move(update), rulesChanged);
        });
}
} // namespace

QMetaObject::Connection observeGlobalInputs(FocusedInputController* focus, QObject* receiver,
                                            std::function<void(const GlobalInputUpdate&)> apply) {
    if (!focus)
        return observeInputSettings(
            receiver, [apply = std::move(apply)](const auto& update, bool) { apply(update); });
    focus->initialize();
    return QObject::connect(focus, &FocusedInputController::inputsChanged, receiver,
                            std::move(apply));
}

FocusedInputController::FocusedInputController(platform::FocusedWindowMonitor& monitor,
                                               platform::FocusedWindowMatcher matcher)
    : m_watch(monitor), m_matcher(std::move(matcher)) {
    m_watch.setParent(this);
    connect(&m_watch, &Watch::invalidated, this, [this] {
        if (m_scope.mouse)
            m_mouseBlocked->store(true);
    });
    connect(&m_watch, &Watch::refreshRequested, this, &FocusedInputController::refresh);
}

void FocusedInputController::initialize() {
    if (std::exchange(m_initialized, true))
        return;
    observeInputSettings(this, [this](GlobalInputUpdate update, bool rulesChanged) {
        if (rulesChanged) {
            loadRules();
            static_cast<void>(sample(std::move(update)));
        } else {
            emit inputsChanged(update);
        }
    });
    loadRules();
    refresh();
}

void FocusedInputController::loadRules() {
    const storage::GlobalShortcutSettings settings;
    const auto scope = settings.windowDisableScope();
    m_scope = {scope.contains(QStringLiteral("global_shortcuts")),
               scope.contains(QStringLiteral("global_mouse"))};
    m_rules = {};
    if (settings.focusedWindowRulesEnabled() && (m_scope.shortcuts || m_scope.mouse)) {
        const auto filter = settings.fullscreenWindowFilter();
        if (filter == QStringLiteral("all_windows"))
            m_rules.fullscreen = FullscreenWindowFilter::AllWindows;
        else if (filter == QStringLiteral("game_windows"))
            m_rules.fullscreen = FullscreenWindowFilter::GameWindows;

        const auto apps = settings.specificApps();
        m_rules.appPaths.reserve(apps.size());
        for (const auto& path : apps) {
            const auto key = platform::applicationPathKey(path);
            if (!key.isEmpty())
                m_rules.appPaths.insert(key);
        }
    }
    if (m_rules.fullscreen != FullscreenWindowFilter::None)
        m_watch.setMode(Watch::Mode::Geometry);
    else if (!m_rules.appPaths.isEmpty())
        m_watch.setMode(Watch::Mode::Foreground);
    else {
        m_scope = {};
        m_watch.setMode(Watch::Mode::Off);
    }
}

void FocusedInputController::publish(Scope next, GlobalInputUpdate update, bool pending) {
    const Scope previous = std::exchange(m_suppressed, next);
    m_mouseBlocked->store(next.mouse || (pending && m_scope.mouse));
    update.mouseSuppressionChanged = previous.mouse != next.mouse;
    if (previous.shortcuts != next.shortcuts)
        update.shortcutEligibilityChanged = true;
    if (!update.empty())
        emit inputsChanged(update);
    if (previous.mouse != next.mouse)
        emit mouseSuppressionChanged(next.mouse);
    if (previous.shortcuts != next.shortcuts)
        emit shortcutSuppressionChanged(next.shortcuts);
}

bool FocusedInputController::sample(GlobalInputUpdate update) {
    m_watch.consumePending();
    if (!m_watch.active()) {
        publish({}, std::move(update));
        return true;
    }
    auto result = m_matcher(m_rules);
    if (result == WindowMatch::Stale) {
        if (m_scope.mouse)
            m_mouseBlocked->store(true);
        result = m_matcher(m_rules);
    }
    if (result == WindowMatch::Stale) {
        // Keep existing registrations unchanged until focus stabilizes. A disabled
        // scope must still be released immediately, even during focus churn.
        publish({m_scope.shortcuts && m_suppressed.shortcuts, m_scope.mouse && m_suppressed.mouse},
                std::move(update), true);
        m_watch.scheduleRetry();
        return false;
    }
    publish(result == WindowMatch::Matched ? m_scope : Scope{}, std::move(update));
    return true;
}

void FocusedInputController::refresh() {
    static_cast<void>(sample());
}

bool FocusedInputController::refreshShortcutFocus() {
    return !m_scope.shortcuts || sample();
}

bool FocusedInputController::allowsMouseActivation() {
    return !m_scope.mouse || (sample() && !m_suppressed.mouse);
}

} // namespace snow_shot::presentation
