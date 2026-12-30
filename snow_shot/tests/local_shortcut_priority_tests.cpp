// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/app/edition.h"
#include "snow_shot/shortcuts/localshortcutcontext.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/localshortcutconfiguration.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QCoreApplication>
#include <QJsonArray>
#include <QSet>
#include <algorithm>

namespace {
using namespace snow_shot;
using namespace shortcuts;
using namespace storage;
using Context = LocalShortcutContext;
using Category = LocalShortcutCategory;

void require(bool condition, const char* message) {
    if (!condition)
        qFatal("%s", message);
}

QStringList actionKeys(const LocalShortcutActions& actions) {
    QStringList keys;
    for (const auto* action : actions)
        keys.append(action->key());
    return keys;
}

void verifyFactoryBindings() {
    LocalShortcutIndex::Assignments assignments;
    QSet<QString> keys;
    QMap<QString, QJsonValue> defaults;
    QHash<ResolvedShortcut, LocalShortcutActions> owners;
    for (const auto& action : localShortcuts()) {
        const auto key = action.key();
        require(!keys.contains(key) && localShortcut(key) == &action, "duplicate action key");
        keys.insert(key);
        if (!ConfigurationSchema::contains(key)) {
            require((app::edition::isMini && action.category == Category::ImageRecognition) ||
                        action.category == Category::WindowsContextMenu,
                    qPrintable(key));
            continue;
        }
        require(localShortcutIds(action.category).contains(action.id.toString()), qPrintable(key));
        const auto value = ConfigurationSchema::defaultValue(key);
        defaults.insert(key, value);
        const auto aliases = ConfigurationSchema::shortcutBindings(key, value);
        assignments.insert(&action, aliases);
        for (const auto& chord : resolveShortcuts(aliases))
            owners[chord].append(&action);
    }
    for (const auto& entry : ConfigurationSchema::entries()) {
        if (entry.valueKind == ConfigurationValueKind::ShortcutList &&
            !entry.key.startsWith(u"global_shortcuts/"))
            require(keys.contains(entry.key), qPrintable(entry.key));
    }

    const LocalShortcutIndex index(assignments);
    for (const auto context : localShortcutContexts()) {
        const auto visible = index.visible(context);
        QSet<QString> ids;
        for (const auto* action : assignments.keys()) {
            if (!action->priority(context))
                continue;
            const auto id = action->id.toString();
            require(!ids.contains(id), "active command IDs must be unique in a host");
            ids.insert(id);
        }
        for (auto it = owners.cbegin(); it != owners.cend(); ++it) {
            const auto result = resolveLocalShortcutOwners(it.key(), *it);
            require(result.valid(), qPrintable(actionKeys(*it).join(u' ')));
            QList<LocalShortcutMatch> candidates;
            for (const auto* action : *it)
                candidates.prepend(LocalShortcutMatch{action});
            const auto* dispatched = resolveLocalShortcut(context, it.key(), candidates).owner();
            const auto winner = result.winners.value(context);
            require(dispatched == winner, "registration order cannot change the configured winner");
            for (const auto& match : std::as_const(candidates)) {
                if (!match.action->priority(context))
                    continue;
                const auto aliases = visible.value(match.action->id.toString());
                require(resolveShortcuts(aliases).contains(it.key()) ==
                            (match.action == dispatched),
                        "the shortcut shown in this host must invoke the advertised command");
            }
        }
    }
    require(cloudShortcutRepairs({.confirmed = defaults}).isEmpty() &&
                snapshotShortcutRepairs(defaults).isEmpty(),
            "factory assignments are stable in local and cloud profiles");
    const auto validation = validateLocalShortcutChanges({}, defaults);
    require(validation.valid(), qPrintable(QStringLiteral("factory conflict ") +
                                           validation.conflictKeys.join(QStringLiteral(", "))));
    const auto winner = [&](Qt::Key key, Context context) {
        const auto chord = resolveShortcut(QKeyCombination(key));
        const auto* action =
            resolveLocalShortcutOwners(chord, owners.value(chord)).winners.value(context);
        return action ? action->key() : QString{};
    };
    for (const auto key : {Qt::Key_H, Qt::Key_T, Qt::Key_1, Qt::Key_2, Qt::Key_3, Qt::Key_4}) {
        require(localShortcutCategory(winner(key, Context::PinnedView)) == Category::PinToScreen &&
                    localShortcutCategory(winner(key, Context::PinnedEditing)) ==
                        Category::Annotation,
                "pinned view and editor must have different owners");
    }
    require(winner(Qt::Key_H, Context::PinnedView) == u"pin_to_screen_shortcuts/hide_to_top" &&
                winner(Qt::Key_H, Context::PinnedEditing) == u"drawing_shortcuts/highlight",
            "H");
    require(
        winner(Qt::Key_Tab, Context::ScreenshotSelection) ==
                u"screenshot_shortcuts/switch_selection_between_window_and_window_sub_element" &&
            winner(Qt::Key_Tab, Context{Context::ScreenshotEditing, true}) ==
                u"drawing_shortcuts/cycle_annotation_tool_options",
        "Tab");
    require(winner(Qt::Key_R, Context::ScreenshotMultiRegion) ==
                    u"screenshot_shortcuts/duplicate_latest_region" &&
                winner(Qt::Key_R, Context::ScreenshotSelection) ==
                    u"screenshot_shortcuts/select_previously_selected_area",
            "R");
    require(winner(Qt::Key_Space, Context::PinnedView) == u"pin_to_screen_shortcuts/drawing_mode" &&
                winner(Qt::Key_Space, Context::PinnedPlayback) ==
                    u"pin_to_screen_shortcuts/toggle_playback",
            "Space");
}

void verifyRecovery() {
    const auto reset = QStringLiteral("drawing_shortcuts/reset_canvas");
    const auto stop = QStringLiteral("screen_recording_shortcuts/export");
    const QJsonArray chord{QStringLiteral("Ctrl+Alt+Z")};
    const QJsonArray f8{QStringLiteral("F8")};
    const QMap<QString, QJsonValue> v14{{reset, chord}, {stop, chord}};
    require(validateLocalShortcutChanges({}, v14).valid() && snapshotShortcutRepairs(v14).isEmpty(),
            "recording controls can preempt annotation while recording");
    for (const auto& key : {QStringLiteral("drawing_shortcuts/arrow"),
                            QStringLiteral("screen_recording_shortcuts/toggle_recording")}) {
        require(validateLocalShortcutChanges(v14, {{key, f8}}).valid(),
                "an existing recording assignment cannot block unrelated edits");
    }
    const auto check = [](QMap<QString, QJsonValue> profile) {
        require(!validateLocalShortcutChanges({}, profile).valid(), "invalid profile fixture");
        profile.insert(snapshotShortcutRepairs(profile));
        require(validateLocalShortcutChanges({}, profile).valid() &&
                    snapshotShortcutRepairs(profile).isEmpty(),
                "one recovery pass produces a valid, stable assignment");
    };
    check({{reset, chord}, {QStringLiteral("screenshot_shortcuts/print"), chord}});
    const auto undo = QStringLiteral("screenshot_shortcuts/undo");
    const auto redo = QStringLiteral("screenshot_shortcuts/redo");
    const auto ctrlZ = QStringLiteral("Ctrl+Z");
    const QMap<QString, QJsonValue> history{{undo, ConfigurationSchema::defaultValue(undo)},
                                            {redo, QJsonArray{ctrlZ, f8.first()}}};
    const QMap<QString, QJsonValue> expected{{redo, f8}};
    require(cloudShortcutRepairs({.confirmed = history}) == expected &&
                snapshotShortcutRepairs(history, {undo}) == expected,
            "an illegal Redo alias cannot displace an explicit or default Undo shortcut");
    check(history);
    check({{redo, QJsonArray{ctrlZ}}});
    const auto ocr = QStringLiteral("screenshot_shortcuts/text_recognition");
    const auto translation = QStringLiteral("screenshot_shortcuts/text_translation");
    if (ConfigurationSchema::contains(translation)) {
        check({{ocr, f8}, {translation, f8}});
        check({{ocr, f8}, {translation, f8}, {QStringLiteral("screenshot_shortcuts/print"), f8}});

        const auto move = QStringLiteral("screenshot_shortcuts/move_tool");
        const auto toggle = QStringLiteral("screenshot_shortcuts/toggle_cursor_visibility");
        const auto moveDefaults = ConfigurationSchema::defaultValue(move);
        const QJsonArray ctrlE{moveDefaults.toArray().last()};
        QMap<QString, QJsonValue> saved{{ocr, ctrlE}, {translation, ctrlE}};
        require(cloudShortcutRepairs({.confirmed = saved, .availableDefaults = {move}}) ==
                    QMap<QString, QJsonValue>{{move, moveDefaults}},
                "a sparse profile needs the factory owner to keep both recognition commands");
        const QMap<QString, QJsonValue> partial{{move, ctrlE}};
        const QJsonValue m = moveDefaults.toArray().first();
        const QJsonArray extended{QStringLiteral("F8"), QStringLiteral("F9"), m};
        require(cloudShortcutRepairs({.confirmed = saved,
                                      .availableDefaults = {move},
                                      .unsupported = {{toggle, extended}}}) == partial,
                "a future third alias prevents a factory reset from claiming M");
        saved.insert(toggle, QJsonArray{m});
        require(cloudShortcutRepairs({.confirmed = saved, .availableDefaults = {move}}) == partial,
                "restore the needed cloud alias without taking M from Toggle");
        auto repaired = saved;
        repaired.insert(partial);
        require(validateLocalShortcutChanges({}, repaired).valid() &&
                    cloudShortcutRepairs({.confirmed = repaired}).isEmpty(),
                "a partial default resolves the tie in one pass");
        require(snapshotShortcutRepairs(saved).isEmpty(),
                "an omitted command can supply a single alias without expanding the snapshot");
        saved.insert(move, moveDefaults);
        require(snapshotShortcutRepairs(saved, {move}) == QMap<QString, QJsonValue>{{move, ctrlE}},
                "local recovery can restore only the needed alias without displacing Toggle");
    }
}

void verifyOwners() {
    const auto arrow = QStringLiteral("drawing_shortcuts/arrow");
    const auto shape = QStringLiteral("drawing_shortcuts/shape");
    const auto undo = QStringLiteral("screenshot_shortcuts/undo");
    const auto rotate = QStringLiteral("pin_to_screen_shortcuts/rotate_clockwise");
    const auto stop = QStringLiteral("screen_recording_shortcuts/export");
    const auto print = QStringLiteral("screenshot_shortcuts/print");
    const auto cycle = QStringLiteral("drawing_shortcuts/cycle_annotation_tool_options");
    const auto up = QStringLiteral("screenshot_shortcuts/move_cursor_up");
    const auto resolve = [](Qt::Key key, const QStringList& owners) {
        LocalShortcutActions actions;
        for (const auto& owner : owners)
            actions.append(localShortcut(owner));
        return resolveLocalShortcutOwners(resolveShortcut(QKeyCombination(key)),
                                          std::move(actions));
    };
    QStringList three{rotate, shape, stop};
    const auto result = resolve(Qt::Key_1, three);
    std::ranges::reverse(three);
    require(result.valid() && result.winners == resolve(Qt::Key_1, three).winners &&
                result.winners.value(Context::PinnedView) == localShortcut(rotate) &&
                result.winners.value(Context::PinnedEditing) == localShortcut(shape) &&
                result.winners.value(Context::RecordingActive) == localShortcut(stop),
            "three owners of 1");
    const auto* printAction = localShortcut(print);
    const auto* shapeAction = localShortcut(shape);
    const auto* arrowAction = localShortcut(arrow);
    const auto selectScreen = resolveShortcut(Qt::CTRL | Qt::Key_A);
    const auto history = QStringLiteral("screen_recording_shortcuts/previous_recording_area");
    const auto selection = QStringLiteral("screenshot_shortcuts/select_previously_selected_area");
    const auto moveSelection = QStringLiteral("screenshot_shortcuts/move_entire_selection");
    const QJsonArray selectAll{QStringLiteral("Ctrl+A")};
    for (const auto& key : {history, selection, moveSelection}) {
        require(!validateLocalShortcutChanges({}, {{key, selectAll}}).valid() &&
                    resolveLocalShortcutOwners(selectScreen, {localShortcut(key)})
                        .ineffective.contains(localShortcut(key)),
                "a fixed command blocks aliases with no winning context");
    }
    const auto moveAndPrint = resolve(Qt::Key_F8, {moveSelection, print});
    require(moveAndPrint.valid() &&
                moveAndPrint.winners.value(Context::ScreenshotMoving) ==
                    localShortcut(moveSelection) &&
                moveAndPrint.winners.value(Context::ScreenshotEditing) == printAction,
            "Move entire selection must yield to Print once annotation starts");
    const auto assignment = resolveLocalShortcutOwners(selectScreen, {shapeAction});
    require(assignment.valid() && !assignment.winners.contains(Context::RecordingArea) &&
                !assignment.winners.contains(Context::ScreenshotMoving) &&
                assignment.winners.value(Context::RecordingDrawing) == localShortcut(shape) &&
                assignment.winners.value(Context::ScreenshotEditing) == localShortcut(shape),
            "Select current screen only reserves its chord while choosing an area");
    const LocalShortcutIndex index({{shapeAction, {QStringLiteral("Ctrl+A")}}});
    require(
        index.visible(Context::RecordingArea).value(shapeAction->id.toString()).isEmpty() &&
            !index.visible(Context::RecordingDrawing).value(shapeAction->id.toString()).isEmpty(),
        "a fixed command also filters a shortcut with only one configurable owner");
    const LocalShortcutMatch gestures[]{{shapeAction, false}, {printAction}, {printAction}};
    require(resolveLocalShortcut(Context::ScreenshotEditing, resolveShortcut(Qt::Key_1), gestures)
                    .owner() == printAction,
            "exact aliases outrank modifier-tolerant gestures and repeated handlers do not tie");
    const LocalShortcutMatch tiedActions[]{{shapeAction}, {arrowAction}, {arrowAction}};
    require(
        !resolveLocalShortcut(Context::ScreenshotEditing, resolveShortcut(Qt::Key_1), tiedActions)
             .owner(),
        "another handler for a tied action cannot restore a winner");
    const QJsonArray one{QStringLiteral("1")};
    const QMap<QString, QJsonValue> shared{{shape, one}, {stop, one}, {rotate, one}};
    require(validateLocalShortcutChanges({}, shared).valid() &&
                !validateLocalShortcutChanges(shared, {{undo, one}}).valid(),
            "undo displaces shape");
    const auto f11 = resolve(Qt::Key_F11, {arrow, stop});
    require(f11.winners.value(Context::RecordingArea) == localShortcut(arrow) &&
                f11.winners.value(Context::RecordingActive) == localShortcut(stop) &&
                f11.winners.value(Context::RecordingPaused) == localShortcut(stop) &&
                !f11.winners.contains(Context::RecordingTrim),
            "F11 recording");
    const auto f6 = resolve(Qt::Key_F6, {print, cycle});
    require(f6.winners.value(Context{Context::ScreenshotEditing, true}) == localShortcut(cycle) &&
                f6.winners.value(Context::ScreenshotEditing) == localShortcut(print),
            "F6 tool options");
    require(resolve(Qt::Key_W, {up, shape}).winners.value(Context::ScreenshotEditing) ==
                localShortcut(up),
            "W cursor movement");
    const QJsonArray key{QStringLiteral("F11")};
    const QJsonArray alias{QStringLiteral("2"), QStringLiteral("F11")};
    require(!validateLocalShortcutChanges({{arrow, alias}}, {{undo, key}}).valid() &&
                !validateLocalShortcutChanges({{undo, key}}, {{arrow, alias}}).valid(),
            "both edit orders");
    require(cloudShortcutRepairs({.confirmed = {{undo, key}, {arrow, alias}}}).value(arrow) ==
                    QJsonArray{QStringLiteral("2")} &&
                cloudShortcutRepairs({.confirmed = {{undo, key}, {arrow, key}}}).value(arrow) ==
                    QJsonArray{},
            "preserve surviving aliases and intentional clears");
    const auto tied = resolve(Qt::Key_F11, {shape, arrow});
    require(tied.conflict && tied.winners.isEmpty() &&
                tied.conflict->second == resolve(Qt::Key_F11, {arrow, shape}).conflict->second &&
                tied.ineffective.size() == 2 &&
                !validateLocalShortcutChanges({{shape, key}}, {{arrow, key}}).valid(),
            "reject new ties and repair old ties deterministically without advertising a winner");
    const auto snap = QStringLiteral("screenshot_shortcuts/selection_aspect_ratio_snap");
    const auto color = QStringLiteral("screenshot_shortcuts/copy_color");
    require(resolve(Qt::Key_F11, {snap, color}).conflict &&
                !validateLocalShortcutChanges({{snap, key}}, {{color, key}}).valid(),
            "selection controls cannot share a key when both apply to the same selection");
}

void verifyReassignmentPlans() {
    const auto* move = localShortcut(u"screenshot_shortcuts/move_tool");
    const auto* ocr = localShortcut(u"screenshot_shortcuts/text_recognition");
    const auto* translate = localShortcut(u"screenshot_shortcuts/text_translation");
    const auto* stop = localShortcut(u"screen_recording_shortcuts/export");
    const auto* toggle = localShortcut(u"screenshot_shortcuts/toggle_cursor_visibility");
    const auto chord = resolveShortcut(QKeyCombination(Qt::Key_F8));
    require(shortcutReleasesFor(chord, {move, ocr, stop}, *toggle) == LocalShortcutActions{move},
            "release only the direct conflict when the other owners can coexist");

    // Move masks an OCR/translation tie in the image editor. Toggle can
    // replace Move in screenshots but cannot mask that same tie elsewhere.
    LocalShortcutActions owners{move, ocr, translate, stop};
    require(resolveLocalShortcutOwners(chord, owners).valid() &&
                !resolveLocalShortcutOwners(chord, {toggle, ocr, translate, stop}).valid(),
            "the first release exposes a second conflict");
    const auto plan = shortcutReleasesFor(chord, owners, *toggle);
    std::ranges::reverse(owners);
    require(plan == LocalShortcutActions{move, ocr} &&
                plan == shortcutReleasesFor(chord, owners, *toggle) &&
                resolveLocalShortcutOwners(chord, {toggle, translate, stop}).valid(),
            "choose a minimal, deterministic transfer even when a release exposes another tie");
}

void verifyTransfers() {
    const auto arrow = QStringLiteral("drawing_shortcuts/arrow");
    const auto shape = QStringLiteral("drawing_shortcuts/shape");
    const auto stop = QStringLiteral("screen_recording_shortcuts/export");
    const auto toggle = QStringLiteral("screen_recording_shortcuts/toggle_recording");
    const auto undo = QStringLiteral("screenshot_shortcuts/undo");
    const QJsonArray f8{QStringLiteral("F8")};
    const QJsonArray f9{QStringLiteral("F9")};
    using Values = QMap<QString, QJsonValue>;
    const Values before{{arrow, f8}, {shape, f9}, {stop, f8}, {toggle, f9}};
    const Values after{{arrow, f9}, {shape, f8}, {stop, f9}, {toggle, f8}};
    const auto groups = localShortcutDependencies(before, after);
    require(validateLocalShortcutChanges({}, before).valid() &&
                validateLocalShortcutChanges(before, after).valid() &&
                groups.value(arrow) == QSet<QString>{arrow, shape} &&
                groups.value(stop) == QSet<QString>{stop, toggle},
            "independent drawing and recording swaps can use the same two chords");

    const Values confirmed{{arrow, f8}, {shape, f9}};
    require(
        cloudShortcutRepairs({.confirmed = confirmed, .pending = {{arrow, f9}}}).isEmpty() &&
            cloudShortcutRepairs({.confirmed = confirmed, .pending = {{shape, f8}}}).isEmpty() &&
            cloudShortcutRepairs({.confirmed = confirmed, .pending = {{undo, f8}}}).isEmpty(),
        "neither key order nor higher priority permits a pending edit to rewrite a shortcut");
    const Values invalid{{arrow, f8}, {shape, f8}};
    require(cloudShortcutRepairs({.confirmed = invalid, .pending = {{stop, f8}}}) ==
                Values{{shape, QJsonArray{}}},
            "a compatible pending shortcut still allows repair of a pre-existing tie");
}

// The server can accept any subset of the groups in any order.
void verifyPartialTransfers() {
    const auto* arrow = localShortcut(u"drawing_shortcuts/arrow");
    const auto* shape = localShortcut(u"drawing_shortcuts/shape");
    const auto* stop = localShortcut(u"screen_recording_shortcuts/export");
    const auto* toggle = localShortcut(u"screen_recording_shortcuts/toggle_recording");
    const auto* undo = localShortcut(u"screenshot_shortcuts/undo");
    const auto* move = localShortcut(u"screenshot_shortcuts/move_tool");
    const auto* ocr = localShortcut(u"screenshot_shortcuts/text_recognition");
    const auto* translation = localShortcut(u"screenshot_shortcuts/text_translation");
    const auto* pin = localShortcut(u"screenshot_shortcuts/pin_to_screen");
    const auto* cursor = localShortcut(u"screenshot_shortcuts/toggle_cursor_visibility");
    const QList<LocalShortcutActions> snapshots{{},
                                                {arrow, stop},
                                                {shape, toggle},
                                                {move, ocr, translation, stop},
                                                {ocr, toggle},
                                                {pin, cursor},
                                                {pin, arrow},
                                                {undo, stop}};
    const auto chord = resolveShortcut(QKeyCombination(Qt::Key_F8));
    for (const auto& from : snapshots) {
        require(resolveLocalShortcutOwners(chord, from).valid(), "invalid transfer fixture");
        for (const auto& to : snapshots) {
            LocalShortcutTransfer transfer;
            for (const auto& key : from)
                (to.contains(key) ? transfer.retained : transfer.released).append(key);
            for (const auto& key : to)
                if (!from.contains(key))
                    transfer.acquired.append(key);
            const auto constraints = transfer.dependencies(chord);
            const auto edits = transfer.released + transfer.acquired;
            for (int mask = 0; mask < (1 << edits.size()); ++mask) {
                LocalShortcutActions owners = from;
                QSet<const LocalShortcut*> applied;
                for (qsizetype i = 0; i < edits.size(); ++i) {
                    if (!(mask & (1 << i)))
                        continue;
                    applied.insert(edits[i]);
                    if (to.contains(edits[i]))
                        owners.append(edits[i]);
                    else
                        owners.removeAll(edits[i]);
                }
                const bool split = std::ranges::any_of(constraints, [&](const auto& group) {
                    const auto count = std::ranges::count_if(
                        group, [&](const auto* action) { return applied.contains(action); });
                    return count != 0 && count != group.size();
                });
                if (!split)
                    require(resolveLocalShortcutOwners(chord, owners).valid(),
                            qPrintable(QStringLiteral("unsafe partial transfer: ") +
                                       actionKeys(owners).join(u' ')));
            }
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    verifyFactoryBindings();
    verifyRecovery();
    verifyOwners();
    verifyReassignmentPlans();
    verifyTransfers();
    verifyPartialTransfers();
    return 0;
}
