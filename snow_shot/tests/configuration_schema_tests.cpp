#include "snow_shot/storage/cloudsyncconfiguration.h"
#include "snow_shot/storage/configurationarchive.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/shortcutmigration.h"
#include "snow_shot/shortcuts/localshortcutcatalog.h"
#include "snow_shot/shortcuts/screenshotshortcut.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/floatingtoolbarsettings.h"
#include "snow_shot/storage/radialmenusettings.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/exporttasks.h"
#include "snow_shot/storage/screenshottoolbarlayout.h"
#include "snow_shot/app/edition.h"
#include "snow_shot/shortcuts/shortcutbinding.h"

#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <utility>

namespace {
using snow_shot::storage::ConfigurationSchema;
using snow_shot::storage::ConfigurationSchemaEntry;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

QString outputDirectory(QStandardPaths::StandardLocation location) {
    const QString directory = QStandardPaths::writableLocation(location);
    return directory.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)
                               : directory;
}

QJsonArray metadata() {
    constexpr const char* kinds[] = {"Boolean",    "Integer",      "String",
                                     "StringList", "ShortcutList", "Structured"};
    QJsonArray result;
    for (const auto& entry : ConfigurationSchema::entries()) {
        QJsonArray allowed;
        for (const auto& item : entry.allowedStringValues)
            allowed.append(item);
        QJsonValue range;
        if (entry.integerRange)
            range = QJsonArray{entry.integerRange->minimum, entry.integerRange->maximum,
                               entry.integerRange->step};
        QJsonValue value = entry.defaultValue;
        // The reference captures all actual factory results. Only these two
        // environment-dependent values use markers; they are checked separately.
        if (entry.key == QStringLiteral("screen_recording/video_save_directory"))
            value = QStringLiteral("$movies-directory");
        else if (entry.key == QStringLiteral("screenshot/image_save_directory"))
            value = QStringLiteral("$pictures-directory");
        result.append(QJsonObject{
            {QStringLiteral("key"), entry.key},
            {QStringLiteral("defaultValue"), value},
            {QStringLiteral("defaultJsonType"), static_cast<int>(entry.defaultValue.type())},
            {QStringLiteral("defaultStringIsNull"),
             entry.defaultValue.isString() && entry.defaultValue.toString().isNull()},
            {QStringLiteral("valueKind"),
             QString::fromLatin1(kinds[static_cast<int>(entry.valueKind)])},
            {QStringLiteral("integerRange"), range},
            {QStringLiteral("allowedStringValues"), allowed},
            {QStringLiteral("maximumListItems"), entry.maximumListItems},
        });
    }
    return result;
}

const QStringList& selectionOffsetKeys() {
    static const QStringList keys{QStringLiteral("screenshot_selection/shadow_offset_x"),
                                  QStringLiteral("screenshot_selection/shadow_offset_y"),
                                  QStringLiteral("screenshot_selection/border_offset_x"),
                                  QStringLiteral("screenshot_selection/border_offset_y")};
    return keys;
}

void selectionOffsetsAreSignedIntegers() {
    for (const auto& key : selectionOffsetKeys()) {
        require(ConfigurationSchema::defaultValue(key) == 0 &&
                    ConfigurationSchema::normalize(key, -64).valid &&
                    ConfigurationSchema::normalize(key, 64).valid &&
                    !ConfigurationSchema::normalize(key, -65).valid &&
                    !ConfigurationSchema::normalize(key, 65).valid &&
                    !ConfigurationSchema::normalize(key, 1.5).valid,
                "offsets default to zero and require signed integers in range");
    }
}

const QStringList& historyViewModeKeys() {
    static const QStringList keys{QStringLiteral("interface/screenshot_history_view_mode"),
                                  QStringLiteral("interface/pinned_window_management_view_mode")};
    return keys;
}

const QStringList& alwaysOnTopKeys() {
    static const QStringList keys{
        QStringLiteral("interface/image_editing_window_always_on_top"),
        QStringLiteral("interface/image_stitching_window_always_on_top"),
        QStringLiteral("interface/image_splitting_window_always_on_top"),
        QStringLiteral("interface/image_compression_window_always_on_top"),
        QStringLiteral("interface/translation_window_always_on_top")};
    return keys;
}

void alwaysOnTopPreferencesSurviveReload() {
    using namespace snow_shot::storage;
    QTemporaryDir directory;
    require(directory.isValid(), "isolate window preferences");
    const QString file = directory.filePath(QStringLiteral("config.json"));
    ConfigurationStore store(file, true, true);
    const auto translation = QStringLiteral("interface/translation_window_always_on_top");
    for (const auto& key : alwaysOnTopKeys()) {
        if (key == translation && !snow_shot::app::edition::textTranslation) {
            require(!ConfigurationSchema::contains(key), "Mini omits standalone Translation");
            continue;
        }
        const auto* entry = ConfigurationSchema::entry(key);
        require(entry && entry->valueKind == ConfigurationValueKind::Boolean &&
                    entry->defaultValue == (key != translation) &&
                    !ConfigurationSchema::normalize(key, QStringLiteral("true")).valid,
                "only the four image windows start on top");
        require(store.setValue(key, key == translation), "toggle the window preference");
    }
    require(store.flushNow().success, "flush window preferences");
    ConfigurationStore reopened(file, true, false);
    for (const auto& key : alwaysOnTopKeys()) {
        if (ConfigurationSchema::contains(key))
            require(reopened.value(key) == (key == translation),
                    "each window preference survives a settings reload");
    }
}

void customLayoutSettingsAreValidated() {
    const auto style = QStringLiteral("collage/custom_style");
    const auto direction = QStringLiteral("collage/custom_direction");
    const auto count = QStringLiteral("collage/custom_count");
    require(ConfigurationSchema::defaultValue(style) == QStringLiteral("grid") &&
                ConfigurationSchema::defaultValue(direction) == QStringLiteral("vertical") &&
                ConfigurationSchema::defaultValue(count).toInt(-1) == 0,
            "Custom defaults to a vertical grid with a pending count");
    require(ConfigurationSchema::normalize(style, QStringLiteral("masonry")).valid &&
                ConfigurationSchema::normalize(direction, QStringLiteral("horizontal")).valid &&
                !ConfigurationSchema::normalize(style, QStringLiteral("horizontal")).valid &&
                !ConfigurationSchema::normalize(direction, QStringLiteral("free")).valid &&
                ConfigurationSchema::normalize(count, 1).valid &&
                ConfigurationSchema::normalize(count, std::numeric_limits<int>::max()).valid &&
                !ConfigurationSchema::normalize(count, -1).valid &&
                !ConfigurationSchema::normalize(count, 1.5).valid,
            "Custom layout has separate style, direction and integral count domains");
    for (const auto* field : {"rows", "columns", "custom_grid_initialized"})
        require(
            !ConfigurationSchema::contains(QStringLiteral("collage/") + QString::fromLatin1(field)),
            "obsolete independent grid dimensions are no longer stored");
}

void quickTextSelectionMigratesLegacyModes() {
    using namespace snow_shot::storage;
    const auto key = QStringLiteral("pin_to_screen/text_selection_on_recognition_results");
    const auto* entry = ConfigurationSchema::entry(key);
    require(entry && entry->valueKind == ConfigurationValueKind::Boolean &&
                entry->defaultValue == true && entry->allowedStringValues.isEmpty() &&
                !ConfigurationSchema::normalize(key, QStringLiteral("invalid")).valid,
            "quick text selection is an enabled switch and rejects unknown modes");
    for (const bool enabled : {false, true}) {
        const auto mode =
            enabled ? QStringLiteral("always") : QStringLiteral("only_when_displayed");
        const auto migrated = ConfigurationSchema::normalize(key, mode);
        const auto current = ConfigurationSchema::normalize(key, enabled);
        require(migrated.valid && migrated.changed && migrated.value == enabled && current.valid &&
                    !current.changed && current.value == enabled,
                "both legacy modes migrate once to matching Boolean preferences");
        QTemporaryDir directory;
        const auto path = directory.filePath(QStringLiteral("config.json"));
        QFile file(path);
        const QJsonObject pin{{QStringLiteral("text_selection_on_recognition_results"), mode}};
        const QJsonObject storage{
            {QStringLiteral("schema_version"), ConfigurationSchema::currentVersion()}};
        const QJsonDocument document(QJsonObject{{QStringLiteral("storage"), storage},
                                                 {QStringLiteral("pin_to_screen"), pin}});
        require(directory.isValid() && file.open(QIODevice::WriteOnly) &&
                    file.write(document.toJson()) > 0,
                "write the legacy text selection preference");
        file.close();
        ConfigurationStore store(path, true, true);
        require(store.value(key) == enabled && store.flushNow().success &&
                    ConfigurationStore(path, true, false).value(key) == enabled,
                "the migrated preference survives a configuration reload");

        const auto archive = directory.filePath(QStringLiteral("pins.zip"));
        require(ConfigurationArchive::write(archive, {{key, mode}},
                                            ConfigurationSchema::currentVersion())
                    .isEmpty(),
                "write an archive containing the legacy preference");
        const auto imported = ConfigurationArchive::read(archive);
        require(imported.isValid() && imported.explicitlyImported.contains(key) &&
                    imported.values.value(key) == enabled,
                "importing a legacy archive preserves the quick selection preference");
        if constexpr (!snow_shot::app::edition::isMini) {
            require(cloudSettingLocalValue(key, mode, !enabled) == enabled &&
                        cloudSettingValue(key, enabled) == enabled,
                    "sync reads legacy modes and publishes a Boolean preference");
        }
    }
}

void publicMetadataMatchesOriginal(const QJsonArray& metadata,
                                   [[maybe_unused]] bool exportTasksOnly = false) {
#ifdef Q_OS_MACOS
    require(
        !ConfigurationSchema::defaultValue(QStringLiteral("system/auto_start_at_boot")).toBool(),
        "macOS login registration defaults off in both editions");
#else
    require(ConfigurationSchema::defaultValue(QStringLiteral("system/auto_start_at_boot")).toBool(),
            "other platforms retain the enabled startup default");
#endif

#ifdef Q_OS_WIN
    const auto includeEntry = [exportTasksOnly](QStringView key) {
        if (snow_shot::storage::shortcutMigration::retiredPinKey(key) ||
            key == u"screenshot_shortcuts/copy_to_clipboard" || key == u"storage/schema_version")
            return false;
        // PDF size and orientation are independent choices. See pdfPagePreferences below.
        if (key == u"screenshot/pdf_page_size" || key == u"screenshot/pdf_orientation" ||
            key == u"collage/pdf_template_paper_size")
            return false;
        // The frozen schema predates the switch. Both editions test the migration separately.
        if (key == u"pin_to_screen/text_selection_on_recognition_results")
            return false;
        // The frozen schema has two grid dimensions and a flag. Their replacements
        // are covered by customLayoutSettingsAreValidated in both editions.
        if (key == u"collage/rows" || key == u"collage/columns" ||
            key == u"collage/custom_grid_initialized" || key == u"collage/custom_style" ||
            key == u"collage/custom_direction" || key == u"collage/custom_count")
            return false;
        return !exportTasksOnly || key.startsWith(u"export_tasks/");
    };
    QJsonArray actual;
    for (const auto& entry : metadata) {
        const auto key = entry.toObject().value(QStringLiteral("key")).toString();
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        if (key == snow_shot::storage::TranslationPageSettings::textFontSizeKey) {
            continue;
        }
#endif
        if (includeEntry(key) && key != snow_shot::storage::radialMenuButtonSizeKey() &&
            key != u"screenshot/stroke_width_presets" && key != u"screenshot/size_presets" &&
            key != u"screenshot/watermark_font_size_presets" &&
            key != u"drawing/crosshair_cursor_type" &&
            key != u"screenshot/precise_scrolling_crop" &&
            key != u"screenshot_ui/toolbar_tooltip_delay" &&
            key != u"screen_recording/merge_consecutive_text" &&
            key != u"screen_recording/microphone_noise_reduction" &&
            !historyViewModeKeys().contains(key) && !selectionOffsetKeys().contains(key) &&
            !alwaysOnTopKeys().contains(key) && !key.startsWith(u"silent_execution/") &&
            key != u"image_editing/crop_effect" &&
            key != u"screenshot_shortcuts/open_in_another_app")
            actual.append(entry);
    }
    QFile file(QString::fromUtf8(SNOW_SCHEMA_BASELINE_JSON));
    require(file.open(QIODevice::ReadOnly), "the original schema metadata fixture must open");
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(file.readAll(), &error);
    require(error.error == QJsonParseError::NoError && document.isObject(),
            "the original schema metadata fixture must be valid JSON");
    const auto fixture = document.object();
    require(fixture.value(QStringLiteral("originalSourceSha256")).toString() ==
                QStringLiteral("8ceb23d8125a6c950b33f3a486629fdcb5844939b2f1f1bdff5376ac77c1ca8f"),
            "the reference must come from the frozen original initializer");
    require(fixture.value(QStringLiteral("edition")).toString() ==
                (snow_shot::app::edition::isMini ? QStringLiteral("mini") : QStringLiteral("full")),
            "the reference must match the linked storage edition");
    QJsonArray expected;
    for (const auto& entry : fixture.value(QStringLiteral("entries")).toArray()) {
        if (includeEntry(entry.toObject().value(QStringLiteral("key")).toString()))
            expected.append(entry);
    }
    if (actual.size() != expected.size()) {
        std::cerr << "schema entries: actual=" << actual.size() << " expected=" << expected.size()
                  << '\n';
        const auto keys = [](const QJsonArray& entries) {
            QSet<QString> result;
            for (const auto& entry : entries)
                result.insert(entry.toObject().value(QStringLiteral("key")).toString());
            return result;
        };
        const auto actualKeys = keys(actual);
        const auto expectedKeys = keys(expected);
        for (const auto& key : actualKeys - expectedKeys)
            std::cerr << "missing fixture key: " << key.toStdString() << '\n';
        for (const auto& key : expectedKeys - actualKeys)
            std::cerr << "unexpected fixture key: " << key.toStdString() << '\n';
    }
    require(actual.size() == expected.size(), "schema entry counts must match the original");
    for (qsizetype i = 0; i < expected.size(); ++i) {
        if (actual.at(i) != expected.at(i)) {
            std::cerr
                << "schema metadata changed at entry " << i << ": "
                << actual.at(i).toObject().value(QStringLiteral("key")).toString().toStdString()
                << "\nactual: " << QJsonDocument(actual.at(i).toObject()).toJson().constData()
                << "expected: " << QJsonDocument(expected.at(i).toObject()).toJson().constData();
            std::exit(1);
        }
    }
#else
    // The frozen field-by-field references are native Windows Full/Mini runs.
    // Other hosts still exercise the common contracts and native defaults below.
    require(metadata.size() == ConfigurationSchema::entries().size(),
            "every native entry must expose complete metadata");
#endif
}

void toolbarLayoutsNormalizeOnce() {
    using Kind = snow_shot::storage::ScreenshotToolbarLayoutKind;
    namespace toolbar = snow_shot::storage::toolbar;
    for (const auto kind :
         {Kind::DrawingTools, Kind::ActionTools, Kind::PinnedActionTools,
          Kind::ImageEditingActionTools, Kind::FloatingTools, Kind::RecordingActionTools}) {
        const auto key = toolbar::key(kind);
        const auto& defaults = toolbar::defaultLayout(kind);
        require(toolbar::kindForKey(key) == kind &&
                    ConfigurationSchema::defaultValue(key) == toolbar::toJson(defaults),
                "the schema and toolbar must have the same defaults");
        auto ids = toolbar::itemIds(kind);
        auto input = defaults;
        input.positions[0].append(QStringLiteral("obsolete-tool"));
        input.positions[0].append(input.positions.last().first());
        input.hidden.append(input.positions.first().first());
        const auto first = ConfigurationSchema::normalize(key, toolbar::toJson(input));
        const auto second = ConfigurationSchema::normalize(key, first.value);
        require(first.valid && second.valid && second.value == first.value,
                "normalizing a customized toolbar twice must preserve the first result");
        const auto layout = toolbar::fromJson(first.value.toObject());
        auto actual = layout.hidden;
        for (const auto& position : layout.positions) {
            for (const auto& id : position)
                require(!toolbar::requiresOwnPosition(id, kind) || position.size() == 1,
                        "separators and duration must stay standalone");
            actual.append(position);
        }
        actual.sort();
        ids.sort();
        require(actual == ids && actual.removeDuplicates() == 0,
                "each supported control must appear exactly once in positions or hidden");
    }
}

void drawingPresetsAreValidatedAndPersisted() {
    using snow_shot::storage::ConfigurationStore;
    struct Row {
        QString key;
        QJsonArray defaults;
        QJsonArray edited;
        int minimum;
        int maximum;
    };
    const Row rows[] = {
        {QStringLiteral("screenshot/stroke_width_presets"), {2, 4, 8}, {72, 1, 1}, 1, 72},
        {QStringLiteral("screenshot/size_presets"), {24, 30, 42, 54}, {72, 6, 24, 6}, 6, 72},
        {QStringLiteral("screenshot/watermark_font_size_presets"),
         {12, 16, 24, 30},
         {83, 6, 6, 20},
         6,
         83},
    };
    QTemporaryDir directory;
    require(directory.isValid(), "drawing presets require an isolated directory");
    const auto path = directory.filePath(QStringLiteral("settings.json"));
    {
        ConfigurationStore store(path, true, true);
        for (const auto& row : rows) {
            require(store.value(row.key) == row.defaults &&
                        !snow_shot::storage::cloudSettingSupported(row.key),
                    "numeric presets preserve their local defaults");
            require(store.setValue(row.key, row.edited), "accept repeated and unordered values");
            auto invalid = row.edited;
            for (const auto& value : QJsonArray{row.minimum - 1, row.maximum + 1, 6.5, false,
                                                QStringLiteral("12"), QJsonValue::Null}) {
                invalid[1] = value;
                require(!ConfigurationSchema::normalize(row.key, invalid).valid,
                        "every preset must be an integer in the correct range");
            }
            invalid = row.edited;
            invalid.removeLast();
            require(!store.setValue(row.key, invalid) && store.value(row.key) == row.edited,
                    "reject partial lists without changing saved presets");
            invalid = row.edited;
            invalid.append(12);
            require(!ConfigurationSchema::normalize(row.key, invalid).valid &&
                        !ConfigurationSchema::normalize(row.key, 12).valid,
                    "reject extra values and non-array presets");
        }
        require(store.flushNow().success, "flush drawing presets");
    }
    const ConfigurationStore restored(path, true, false);
    for (const auto& row : rows)
        require(restored.value(row.key) == row.edited, "restart preserves every preset position");

    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "read saved drawing settings");
    auto document = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    auto screenshot = document.value(QStringLiteral("screenshot")).toObject();
    screenshot.insert(QStringLiteral("size_presets"), QJsonArray{10, 12, 14});
    document.insert(QStringLiteral("screenshot"), screenshot);
    require(file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(document).toJson()) > 0,
            "simulate a malformed preset row on disk");
    file.close();
    const ConfigurationStore repaired(path, true, false);
    require(repaired.value(rows[0].key) == rows[0].edited &&
                repaired.value(rows[1].key) == rows[1].defaults &&
                repaired.value(rows[2].key) == rows[2].edited,
            "loading a damaged preset row resets only that row");
}

void toolbarTooltipDelayIsValidatedAndPersisted() {
    using snow_shot::storage::ConfigurationStore;
    const auto key = QStringLiteral("screenshot_ui/toolbar_tooltip_delay");
    const auto normal = QStringLiteral("normal");
    const auto immediate = QStringLiteral("immediate");
    require(ConfigurationSchema::defaultValue(key) == normal &&
                ConfigurationSchema::normalize(key, normal).valid &&
                ConfigurationSchema::normalize(key, immediate).valid &&
                !ConfigurationSchema::normalize(key, QStringLiteral("slow")).valid &&
                !ConfigurationSchema::normalize(key, 0).valid,
            "toolbar tooltip delay defaults to Normal and accepts just the two modes");
    QTemporaryDir directory;
    require(directory.isValid(), "tooltip delay requires an isolated configuration directory");
    const QString file = directory.filePath(QStringLiteral("settings.json"));
    {
        ConfigurationStore store(file, true, true);
        require(store.value(key) == normal && store.setValue(key, immediate) &&
                    store.flushNow().success,
                "save the immediate tooltip preference");
    }
    require(ConfigurationStore(file, true, false).value(key) == immediate,
            "restore the saved toolbar tooltip delay");
}

void historyViewModesAreValidatedAndPersisted() {
    using snow_shot::storage::ConfigurationStore;
    const auto& keys = historyViewModeKeys();
    const auto list = QStringLiteral("list");
    const auto grid = QStringLiteral("grid");
    for (const auto& key : keys) {
        require(ConfigurationSchema::defaultValue(key) == list &&
                    ConfigurationSchema::normalize(key, list).valid &&
                    ConfigurationSchema::normalize(key, grid).valid &&
                    !ConfigurationSchema::normalize(key, QStringLiteral("unknown")).valid &&
                    !ConfigurationSchema::normalize(key, 1).valid,
                "view settings default to List and accept only supported view names");
    }
    QTemporaryDir directory;
    require(directory.isValid(), "view settings require an isolated configuration directory");
    const QString file = directory.filePath(QStringLiteral("settings.json"));
    ConfigurationStore store(file, true, true);
    require(store.setValue(keys[0], grid) && store.flushNow().success,
            "save the screenshot grid preference");
    ConfigurationStore reopened(file, true, false);
    require(reopened.value(keys[0]) == grid && reopened.value(keys[1]) == list,
            "a saved screenshot view is restored independently of the pinned view");
}

#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
void translationTextSizeIsValidatedAndPersisted() {
    using snow_shot::storage::ConfigurationStore;
    using snow_shot::storage::TranslationPageSettings;
    const auto& key = TranslationPageSettings::textFontSizeKey;
    require(ConfigurationSchema::defaultValue(key) == 0 &&
                ConfigurationSchema::normalize(key, 0).valid &&
                !ConfigurationSchema::normalize(key, 11).valid &&
                ConfigurationSchema::normalize(key, 12).valid &&
                ConfigurationSchema::normalize(key, 48).valid &&
                !ConfigurationSchema::normalize(key, 49).valid,
            "translation size supports theme sizing and bounded logical pixels");
    QTemporaryDir directory;
    require(directory.isValid(), "translation size requires isolated storage");
    const QString file = directory.filePath(QStringLiteral("settings.json"));
    {
        ConfigurationStore store(file, true, true);
        require(store.value(key) == 0 && store.setValue(key, 26) && store.flushNow().success,
                "persist the chosen translation size");
    }
    ConfigurationStore reopened(file, true, false);
    require(reopened.value(key) == 26, "restore the chosen size from disk");
}
#endif

void entryReferencesAndCopiesRemainIndependent() {
    const auto& entries = ConfigurationSchema::entries();
    require(!entries.isEmpty(), "the schema must contain entries");
    const auto* storage = entries.constData();
    QSet<QString> keys;
    bool checkedAllowedValues = false;
    bool checkedObject = false;
    bool checkedArray = false;
    for (const auto& entry : entries) {
        require(!entry.key.isEmpty() && !keys.contains(entry.key),
                "schema keys must remain nonempty and unique");
        keys.insert(entry.key);
        require(ConfigurationSchema::entry(entry.key) == &entry &&
                    ConfigurationSchema::contains(entry.key) &&
                    ConfigurationSchema::defaultValue(entry.key) == entry.defaultValue,
                "indexed lookups must return the canonical entry and default");
        ConfigurationSchemaEntry copy = entry;
        copy.key[0] = QChar(u'#');
        require(copy.key != entry.key && ConfigurationSchema::entry(entry.key) == &entry,
                "copied keys must detach from immutable schema text");
        if (!entry.allowedStringValues.isEmpty() && !entry.allowedStringValues.front().isEmpty()) {
            copy.allowedStringValues[0][0] =
                entry.allowedStringValues.front().front() == QChar(u'#') ? QChar(u'?')
                                                                         : QChar(u'#');
            require(copy.allowedStringValues != entry.allowedStringValues,
                    "copied allowed values must detach from immutable schema text");
            checkedAllowedValues = true;
        }
        if (entry.defaultValue.isObject()) {
            auto object = copy.defaultValue.toObject();
            object.insert(QStringLiteral("schema-test-copy"), true);
            copy.defaultValue = object;
            require(copy.defaultValue != entry.defaultValue,
                    "copied JSON object defaults must remain independent");
            checkedObject = true;
        } else if (entry.defaultValue.isArray()) {
            auto array = copy.defaultValue.toArray();
            array.append(QStringLiteral("schema-test-copy"));
            copy.defaultValue = array;
            require(copy.defaultValue != entry.defaultValue,
                    "copied JSON array defaults must remain independent");
            checkedArray = true;
        }
    }
    auto detachedEntries = entries;
    detachedEntries[0].key = QStringLiteral("schema-test-replacement");
    require(entries.constData() == storage && &ConfigurationSchema::entries() == &entries &&
                ConfigurationSchema::entry(entries.front().key) == &entries.front(),
            "lookups and detached vector copies must preserve canonical entry addresses");
    require(checkedAllowedValues && checkedObject && checkedArray,
            "copy independence must cover option strings and structured defaults");
}

void nativeDefaultsRemainIntact(const QString& movies, const QString& pictures) {
    require(ConfigurationSchema::defaultValue(
                QStringLiteral("screen_recording/video_save_directory")) == movies &&
                ConfigurationSchema::defaultValue(
                    QStringLiteral("screenshot/image_save_directory")) == pictures,
            "directory factories must preserve eager native defaults before application/test-mode "
            "changes");
    require(
        ConfigurationSchema::defaultValue(QStringLiteral("text_recognition/resident_process")) ==
                QJsonValue(!snow_shot::app::edition::isMini) &&
            ConfigurationSchema::defaultValue(
                QStringLiteral("pin_to_screen/automatic_text_recognition")) ==
                QJsonValue(!snow_shot::app::edition::isMini),
        "edition-specific default booleans must remain intact");
#ifdef Q_OS_MACOS
    require(ConfigurationSchema::defaultValue(QStringLiteral("updates/mode")) ==
                    QStringLiteral("next_launch") &&
                ConfigurationSchema::defaultValue(QStringLiteral(
                    "screenshot_ui/selection_display_unit")) == QStringLiteral("logical_pixels"),
            "native macOS update and coordinate defaults must remain intact");
    for (const auto& binding : {std::pair{"global_shortcuts/screenshot", 18u},
                                std::pair{"global_shortcuts/screenshot_copy", 19u},
                                std::pair{"global_shortcuts/pin_clipboard_content", 20u},
                                std::pair{"global_shortcuts/restore_last_closed_windows", 20u}}) {
        const auto values = snow_shot::shortcuts::shortcutBindingsFromJson(
            ConfigurationSchema::defaultValue(QString::fromLatin1(binding.first)), true);
        require(values.size() == 1 &&
                    values.front().physicalKeys.value(
                        snow_shot::shortcuts::ShortcutPlatform::MacOS) == binding.second,
                "macOS physical shortcut bindings must remain attached to their defaults");
    }
#endif
}

void shortcutDefaultsRespectBindingRules() {
    for (const auto& entry : ConfigurationSchema::entries()) {
        if (entry.valueKind != snow_shot::storage::ConfigurationValueKind::ShortcutList)
            continue;
        bool valid = false;
        bool changed = false;
        const auto bindings =
            ConfigurationSchema::shortcutBindings(entry.key, entry.defaultValue, &valid, &changed);
        require(valid && !changed &&
                    snow_shot::shortcuts::shortcutBindingsToJson(bindings) == entry.defaultValue,
                "factory shortcuts must load without dropping or rewriting bindings");
    }
    const auto constrain =
        QStringLiteral("screenshot_shortcuts/keep_selection_width_and_height_consistent");
    const QJsonArray shift{QStringLiteral("Shift")};
    const auto defaults = ConfigurationSchema::shortcutBindings(
        constrain, ConfigurationSchema::defaultValue(constrain));
    require(defaults.size() == 1 && defaults.first().portableText == QStringLiteral("Shift") &&
                defaults == ConfigurationSchema::shortcutBindings(constrain, shift) &&
                ConfigurationSchema::shortcutBindings(QStringLiteral("global_shortcuts/screenshot"),
                                                      shift)
                    .isEmpty(),
            "standalone Shift is a selection default and cannot be a global shortcut");
}

void pdfPagePreferences() {
    const auto key = QStringLiteral("screenshot/pdf_page_size");
    const auto orientation = QStringLiteral("screenshot/pdf_orientation");
    require(ConfigurationSchema::defaultValue(key) == QStringLiteral("a4") &&
                ConfigurationSchema::defaultValue(orientation) == QStringLiteral("portrait"),
            "default PDF settings use portrait A4");
    for (const auto& value : {QStringLiteral("image_size"), QStringLiteral("a3"),
                              QStringLiteral("a4"), QStringLiteral("a5"), QStringLiteral("b5"),
                              QStringLiteral("letter"), QStringLiteral("legal")}) {
        const auto result = ConfigurationSchema::normalize(key, value);
        require(result.valid && !result.changed && result.value == value,
                "standard paper sizes and image size are valid defaults");
    }
    for (const auto& value : {QStringLiteral("portrait"), QStringLiteral("landscape")})
        require(ConfigurationSchema::normalize(orientation, value).valid,
                "PDF orientation is selectable");
    require(!ConfigurationSchema::normalize(key, QStringLiteral("custom")).valid &&
                !ConfigurationSchema::normalize(key, QStringLiteral("a4_landscape")).valid &&
                !ConfigurationSchema::normalize(
                     key, QJsonObject{{QStringLiteral("paper"), QStringLiteral("a3")}})
                     .valid &&
                !ConfigurationSchema::normalize(orientation, QStringLiteral("auto")).valid &&
                !ConfigurationSchema::normalize(orientation, QStringLiteral("invalid")).valid,
            "default PDF settings reject custom paper, compound values and unknown orientations");
    for (const auto& direction : {QStringLiteral("landscape"), QStringLiteral("portrait")}) {
        QSet<QString> changed;
        const auto legacy = QStringLiteral("a4_") + direction;
        const auto result =
            ConfigurationSchema::migrateLegacyValues({{key, legacy}}, 14, {}, &changed);
        require(
            result.value(key) == QStringLiteral("a4") && result.value(orientation) == direction &&
                changed == QSet<QString>{key, orientation} &&
                ConfigurationSchema::migrateLegacyValues(result, 14) == result &&
                ConfigurationSchema::migrateLegacyValues({{key, legacy}}, 15).value(key) == legacy,
            "upgrade both parts of the A4 preset once, including explicit archive keys");
    }
    require(
        ConfigurationSchema::migrateLegacyValues(
            {{key, QStringLiteral("a4_landscape")}, {orientation, QStringLiteral("portrait")}}, 14)
                .value(orientation) == QStringLiteral("portrait"),
        "an explicit orientation wins over a legacy preset");
    const auto paper = QStringLiteral("collage/pdf_paper_size");
    const auto separate = QStringLiteral("collage/pdf_template_paper_size");
    const auto width = QStringLiteral("collage/pdf_custom_width_mm");
    const auto height = QStringLiteral("collage/pdf_custom_height_mm");
    const auto migrated = ConfigurationSchema::migrateLegacyValues(
        {{paper, QStringLiteral("custom")},
         {width, 120.5},
         {height, 169},
         {QStringLiteral("collage/pdf_orientation"), QStringLiteral("landscape")}},
        14);
    require(migrated.value(separate).toString() == u"custom" && migrated.value(width) == 169 &&
                migrated.value(height) == 120.5 &&
                ConfigurationSchema::migrateLegacyValues(migrated, 14) == migrated &&
                ConfigurationSchema::migrateLegacyValues(migrated, 15) == migrated &&
                !ConfigurationSchema::normalize(separate, QStringLiteral("image_size")).valid,
            "legacy collage dimensions rotate exactly once and templates require fixed paper");
    const auto imageSize = ConfigurationSchema::migrateLegacyValues(
        {{paper, QStringLiteral("image_size")},
         {QStringLiteral("collage/pdf_orientation"), QStringLiteral("landscape")}},
        14);
    require(imageSize.value(separate).toString() == u"a4" &&
                ConfigurationSchema::migrateLegacyValues(imageSize, 14) == imageSize,
            "legacy image-sized pages keep the previous template paper without rotating twice");

    QTemporaryDir directory;
    require(directory.isValid(), "create temporary PDF settings");
    const auto path = directory.filePath(QStringLiteral("legacy.json"));
    {
        QFile file(path);
        const QJsonObject document{
            {QStringLiteral("storage"), QJsonObject{{QStringLiteral("schema_version"), 14}}},
            {QStringLiteral("screenshot"),
             QJsonObject{{QStringLiteral("pdf_page_size"), QStringLiteral("a4_landscape")}}},
            {QStringLiteral("collage"),
             QJsonObject{{QStringLiteral("pdf_paper_size"), QStringLiteral("custom")},
                         {QStringLiteral("pdf_orientation"), QStringLiteral("landscape")},
                         {QStringLiteral("pdf_custom_width_mm"), 120.5},
                         {QStringLiteral("pdf_custom_height_mm"), 169}}}};
        require(file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(document).toJson()) > 0,
                "write previous PDF preferences");
    }
    {
        snow_shot::storage::ConfigurationStore store(path, true, true);
        require(store.value(width) == 169 && store.value(height) == 120.5 &&
                    store.value(separate).toString() == u"custom" && store.flushNow().success,
                "disk migration keeps previous collage paper sizes");
    }
    snow_shot::storage::ConfigurationStore reopened(path, true, true);
    require(reopened.value(key) == QStringLiteral("a4") &&
                reopened.value(orientation) == QStringLiteral("landscape") &&
                reopened.value(width) == 169 && reopened.value(height) == 120.5 &&
                reopened.applySnapshot(migrated, 14) && reopened.value(width) == 169 &&
                reopened.value(height) == 120.5,
            "restart and archive application cannot reapply the legacy rotation");
}

void cloudSyncConfiguration() {
    using namespace snow_shot::storage;
    const auto& keys = cloudSettingKeys();
    const QSet<QString> unique(keys.cbegin(), keys.cend());
    const auto copy = QStringLiteral("screenshot_shortcuts/copy_to_clipboard");
    require(
        ConfigurationSchema::currentVersion() == 15 &&
            ConfigurationSchema::defaultValue(copy) ==
                ConfigurationSchema::normalize(copy, QJsonArray{QStringLiteral("Ctrl+C")}).value,
        "the implicit screenshot Enter must stay out of the shared Copy default");
    QMap<snow_shot::shortcuts::LocalShortcutCategory, int> counts;
    for (const auto& action : snow_shot::shortcuts::localShortcuts()) {
        const auto key = action.key();
        if (const auto* entry = ConfigurationSchema::entry(key)) {
            if (action.category == snow_shot::shortcuts::LocalShortcutCategory::WindowsContextMenu)
                continue;
            require(unique.contains(key) && cloudSettingPlatformSpecific(key) &&
                        entry->valueKind == ConfigurationValueKind::ShortcutList,
                    "all application shortcuts retain platform-specific cloud keys");
            ++counts[action.category];
        }
    }
    using Category = snow_shot::shortcuts::LocalShortcutCategory;
    require(counts.value(Category::General) == 12 && counts.value(Category::Annotation) == 21 &&
                counts.value(Category::ImageRecognition) ==
                    (snow_shot::app::edition::isMini ? 2 : 5),
            "Full and Mini expose every shortcut in the appropriate settings category");
    QSet<QString> registered;
    for (const auto& action : snow_shot::shortcuts::screenshotShortcuts()) {
        require(!registered.contains(action.key()) &&
                    action.targets != snow_shot::shortcuts::ShortcutTargets{},
                "each shortcut has one registration descriptor with at least one target");
        registered.insert(action.key());
        if (action.category != snow_shot::shortcuts::LocalShortcutCategory::General)
            continue;
        const auto id = action.id;
        const auto key = action.key();
        const auto old = QStringLiteral("pin_to_screen_shortcuts/") + id;
        require(unique.contains(key) && cloudSettingPlatformSpecific(key) &&
                    ConfigurationSchema::contains(key) && !unique.contains(old) &&
                    !ConfigurationSchema::contains(old),
                "shared actions must have only one schema and cloud setting");
    }
    for (const auto& entry : ConfigurationSchema::entries()) {
        if (entry.key.startsWith(u"screenshot_shortcuts/"))
            require(registered.contains(entry.key),
                    "the shortcut catalog covers every screenshot setting");
    }
    const auto cropKey = QStringLiteral("image_editing/crop_effect");
    require(ConfigurationSchema::defaultValue(cropKey) == QJsonObject{} &&
                ConfigurationSchema::normalize(cropKey, QJsonObject{{QStringLiteral("size"), 12}})
                    .valid &&
                !unique.contains(cropKey),
            "crop preferences are stored as a local object in both editions");
    const auto appsKey = QStringLiteral("global_shortcuts/specific_apps");
    require(ConfigurationSchema::defaultValue(appsKey) == QJsonArray{} &&
                !unique.contains(appsKey) && !cloudSettingSupported(appsKey) &&
                cloudSettingValue(appsKey, QJsonArray{}).isUndefined() &&
                cloudSettingLocalValue(appsKey, QJsonArray{}, QJsonArray{}).isUndefined(),
            "specific app paths are never uploaded or overwritten by sync");
    const auto shutterOnExportKey = QStringLiteral("screenshot/play_shutter_sound_on_export");
    const auto ignoredPinExportKey =
        QStringLiteral("pin_to_screen/ignore_image_processing_on_export");
    const auto mouseRateKey = QStringLiteral("screen_recording/mouse_effects_frame_rate");
    const auto microphoneKey = QStringLiteral("screen_recording/microphone_device_id");
    const auto reductionKey = QStringLiteral("screen_recording/microphone_noise_reduction");
    require(ConfigurationSchema::defaultValue(reductionKey) == QStringLiteral("low") &&
                !ConfigurationSchema::normalize(reductionKey, QStringLiteral("max")).valid &&
                !ConfigurationSchema::normalize(reductionKey, 1).valid &&
                !unique.contains(reductionKey),
            "microphone noise reduction is local and defaults to Low in both editions");
    for (const auto& level : {QStringLiteral("disabled"), QStringLiteral("low"),
                              QStringLiteral("medium"), QStringLiteral("high")}) {
        const auto normalized = ConfigurationSchema::normalize(reductionKey, level);
        require(normalized.valid && normalized.value == level,
                "each microphone noise reduction level has a stable value");
    }
    const auto deviceId = QStringLiteral(" USB 01 ");
    require(ConfigurationSchema::defaultValue(microphoneKey) == QStringLiteral("") &&
                ConfigurationSchema::normalize(microphoneKey, deviceId).value == deviceId &&
                !ConfigurationSchema::normalize(microphoneKey, QStringLiteral("a\0b")).valid &&
                !ConfigurationSchema::normalize(microphoneKey, 1).valid,
            "microphone IDs default to empty and preserve opaque device identifiers");
    const auto exportPresetKey = QStringLiteral("screen_recording/export_encoding_preset");
    require(
        keys.size() == 371 && unique.contains(QStringLiteral("screenshot/pdf_page_size")) &&
            unique.contains(QStringLiteral("screenshot/pdf_orientation")) &&
            unique.contains(QStringLiteral("screenshot_ui/toolbar_tooltip_delay")) &&
            unique.contains(QStringLiteral("global_shortcuts/screenshot_repeat_last_capture")) &&
            unique.contains(QStringLiteral("screen_recording/audio_quality")) &&
            unique.contains(QStringLiteral("system/context_menu_merge")) &&
            unique.contains(QStringLiteral("pin_to_screen/border_width")) &&
            unique.contains(QStringLiteral("global_shortcuts/radial_menu")) &&
            unique.contains(QStringLiteral("global_mouse/radial_menu")) &&
            unique.size() == keys.size() &&
            std::count_if(keys.cbegin(), keys.cend(), cloudSettingPlatformSpecific) == 199,
        "cloud allowlist requires all 371 unique schema keys and 199 platform records");
    const auto cursorType = QStringLiteral("drawing/crosshair_cursor_type");
    require(
        ConfigurationSchema::defaultValue(cursorType) == QStringLiteral("stroke_preview") &&
            ConfigurationSchema::normalize(cursorType, QStringLiteral("plain")).valid &&
            ConfigurationSchema::normalize(cursorType, QStringLiteral("brush_tip_preview")).valid &&
            !ConfigurationSchema::normalize(cursorType, false).valid &&
            !ConfigurationSchema::normalize(cursorType, QStringLiteral("unknown")).valid &&
            unique.contains(cursorType) && !cloudSettingPlatformSpecific(cursorType) &&
            cloudSettingSupported(cursorType) == !snow_shot::app::edition::isMini,
        "crosshair type defaults to stroke preview in both editions and syncs only in Full");
    for (const auto& key :
         {QStringLiteral("pin_to_screen/text_selection_on_recognition_results"),
          QStringLiteral("pin_to_screen/rectangular_text_selection_when_displayed"),
          QStringLiteral("pin_to_screen/rectangular_text_selection_prompt_shown"),
          QStringLiteral("screenshot/auto_execute_after_text_recognition"),
          QStringLiteral("screenshot/copy_after_recognition_prompt_shown")})
        require(unique.contains(key) && !cloudSettingPlatformSpecific(key) &&
                    cloudSettingSupported(key) == !snow_shot::app::edition::isMini,
                "selection and OCR preferences and prompt history sync across platforms in Full");
    for (const auto& key : {radialMenuLayoutKey(), radialMenuButtonSizeKey(),
                            QStringLiteral("image_editing/action_tools_layout")}) {
        require(
            unique.contains(key) && !cloudSettingPlatformSpecific(key) &&
                cloudSettingSupported(key) == !snow_shot::app::edition::isMini,
            "radial menu preferences and the image editor toolbar sync across platforms in Full");
    }
    for (const auto* name :
         {"pin_to_screen_shortcuts/copy_to_clipboard_and_close",
          "pin_to_screen_shortcuts/copy_text_to_clipboard", "pin_to_screen_shortcuts/apply_crop",
          "pin_to_screen_shortcuts/cancel_crop", "pin_to_screen_mouse/apply_crop",
          "pin_to_screen_mouse/cancel_crop"}) {
        const auto key = QString::fromLatin1(name);
        require(unique.contains(key) && cloudSettingPlatformSpecific(key) &&
                    cloudSettingSupported(key) == !snow_shot::app::edition::isMini,
                "pinned clipboard and crop bindings sync per platform in Full");
    }
    require(unique.contains(exportPresetKey) && !cloudSettingPlatformSpecific(exportPresetKey) &&
                cloudSettingSupported(exportPresetKey) == !snow_shot::app::edition::isMini,
            "the export encoding preset syncs across platforms in Full");
    require(unique.contains(mouseRateKey) && !cloudSettingPlatformSpecific(mouseRateKey) &&
                cloudSettingSupported(mouseRateKey) == !snow_shot::app::edition::isMini,
            "mouse effects frame rate syncs across platforms in Full");
    for (const int rate : {30, 60, 120}) {
        require(ConfigurationSchema::normalize(mouseRateKey, rate).valid,
                "the mouse effects range includes both endpoints");
    }
    for (const double rate : {29.0, 60.5, 121.0}) {
        require(!ConfigurationSchema::normalize(mouseRateKey, rate).valid,
                "the mouse effects preference rejects fractional and out of range values");
    }
    for (const auto* name : {"applies_to", "minimal_mode", "excluded_actions"}) {
        const auto key = QStringLiteral("silent_execution/") + QString::fromLatin1(name);
        require(unique.contains(key) && !cloudSettingPlatformSpecific(key) &&
                    cloudSettingSupported(key) == !snow_shot::app::edition::isMini,
                "silent execution preferences sync across platforms in Full");
    }
    require(unique.contains(ignoredPinExportKey) &&
                !cloudSettingPlatformSpecific(ignoredPinExportKey) &&
                cloudSettingSupported(ignoredPinExportKey) == !snow_shot::app::edition::isMini,
            "pinned export processing preferences sync across platforms in Full");
    require(unique.contains(shutterOnExportKey) &&
                !cloudSettingPlatformSpecific(shutterOnExportKey) &&
                cloudSettingSupported(shutterOnExportKey) == !snow_shot::app::edition::isMini,
            "shutter sound export timing syncs across platforms in Full");
    for (const auto& key : {QStringLiteral("screenshot_shortcuts/add_screenshot_region"),
                            QStringLiteral("screenshot_shortcuts/subtract_screenshot_region"),
                            QStringLiteral("screenshot_shortcuts/image_editing"),
                            QStringLiteral("screenshot_shortcuts/open_in_another_app")}) {
        const auto* entry = ConfigurationSchema::entry(key);
        require(entry && entry->valueKind == ConfigurationValueKind::ShortcutList &&
                    entry->maximumListItems == 2 && entry->defaultValue == QJsonArray{} &&
                    unique.contains(key) && cloudSettingPlatformSpecific(key) &&
                    cloudSettingSupported(key) == !snow_shot::app::edition::isMini,
                "these actions default to unbound shortcuts and sync per platform in Full");
    }
    const QString gridGuideKey = QStringLiteral("screenshot_ui/selection_grid_guide_line_color");
    require(unique.contains(gridGuideKey) && !cloudSettingPlatformSpecific(gridGuideKey) &&
                cloudSettingSupported(gridGuideKey) == !snow_shot::app::edition::isMini &&
                ConfigurationSchema::defaultValue(gridGuideKey) == QStringLiteral("#4096FF00"),
            "the transparent grid default applies in both editions and syncs in Full");
    const QString themeKey = QStringLiteral("interface/theme_mode");
    const QString fontKey = QStringLiteral("interface/app_font_size");
    const QString tasksKey = QStringLiteral("export_tasks/screenshot_copy");
    const auto scopedTasksKey = exportTaskScopedKey(ExportTrigger::ScreenshotCopy);
    const auto autoUpload = QJsonArray{QStringLiteral("upload_to_cloud")};
    const auto eligibleTask = QJsonArray{QStringLiteral("auto_save")};
    const QString layoutKey = QStringLiteral("tray/menu_options");
    const auto futureLayout =
        QJsonArray{QStringLiteral("quick.screenshot"), QStringLiteral("future.item")};
    require(!cloudSettingSupported(QStringLiteral("interface/skin_path")) &&
                !cloudSettingSupported(QStringLiteral("api_configuration/server_url")) &&
                !cloudSettingSupported(QStringLiteral("screenshot/unknown_value")),
            "cloud rejects unlisted settings even with a listed prefix");
    if constexpr (snow_shot::app::edition::isMini) {
        require(!cloudSettingSupported(themeKey), "Mini has no settings sync");
    } else {
        const auto filter = QStringLiteral("global_shortcuts/fullscreen_window_filter");
        const auto none = QStringLiteral("none");
        require(cloudSettingValue(filter, none) == none &&
                    cloudSettingLocalValue(filter, none, QStringLiteral("game_windows")) == none &&
                    cloudSettingLocalValue(filter, QStringLiteral("unknown"), none).isUndefined(),
                "the None filter can sync while unknown filters leave the local choice intact");
        require(cloudSettingValue(gridGuideKey, QStringLiteral("#12345678")) ==
                    QStringLiteral("#12345678"),
                "cloud sync must preserve the selection grid RGBA");
        const QJsonArray scopedUpload{QStringLiteral("upload_to_cloud.focused_window")};
        const QJsonArray scopedSave{QStringLiteral("auto_save.scrolling")};
        require(cloudSettingSupported(scopedTasksKey) &&
                    cloudSettingValue(tasksKey, scopedSave) == QJsonArray{} &&
                    cloudSettingValue(scopedTasksKey, eligibleTask) == QJsonArray{} &&
                    cloudSettingValue(scopedTasksKey, scopedSave) == scopedSave &&
                    cloudSettingValue(scopedTasksKey, scopedUpload) == QJsonArray{} &&
                    cloudSettingLocalValue(scopedTasksKey, QJsonArray{}, scopedUpload) ==
                        scopedUpload,
                "scoped settings sync independently and keep automatic upload local");
        require(cloudSettingSupported(themeKey) &&
                    cloudSettingValue(tasksKey, autoUpload) == QJsonArray{} &&
                    cloudSettingLocalValue(tasksKey, QJsonArray{}, autoUpload) == autoUpload &&
                    cloudSettingLocalValue(tasksKey, eligibleTask, autoUpload) ==
                        QJsonArray{QStringLiteral("auto_save"), QStringLiteral("upload_to_cloud")},
                "export task projection always preserves local automatic upload");
        require(!cloudSettingLayoutComplete(layoutKey, futureLayout) &&
                    cloudSettingLocalValue(layoutKey, futureLayout, {}) ==
                        QJsonArray{QStringLiteral("quick.screenshot")},
                "layout display drops unknown commands without losing the incomplete status");
        const QString languageKey = QStringLiteral("interface/language");
        require(cloudSettingValue(languageKey, QStringLiteral("system")) ==
                        QStringLiteral("system") &&
                    cloudSettingLocalValue(languageKey, QStringLiteral("es_ES"),
                                           QStringLiteral("en_US"))
                        .isUndefined(),
                "locale preferences require a translation catalog on the receiving device");
        const QString regularTrayIcon = QStringLiteral("tray/icon");
        const QString darkTrayIcon = QStringLiteral("tray/dark_icon");
        const QString localIconPath = QStringLiteral("icons/device-specific.png");
        const QString dedicatedIcon = QStringLiteral("snow-dark");
        const QString inheritedIcon = QStringLiteral("inherit");
        require(cloudSettingLocalValue(darkTrayIcon, dedicatedIcon, inheritedIcon, localIconPath)
                        .isUndefined() &&
                    cloudSettingLocalValue(darkTrayIcon, dedicatedIcon, inheritedIcon) ==
                        dedicatedIcon &&
                    cloudSettingLocalValue(regularTrayIcon, dedicatedIcon,
                                           QStringLiteral("default"),
                                           localIconPath) == dedicatedIcon,
                "dark mode keeps inherited custom artwork while built-in choices still sync");
        const QString modelKey = QStringLiteral("screenshot_translation/model");
        if (cloudSettingSupported(modelKey)) {
            const QString custom = QStringLiteral("translation:local-account-only");
            const QString builtIn = QStringLiteral("free-translation");
            require(cloudSettingValue(modelKey, custom).isUndefined() &&
                        cloudSettingLocalValue(modelKey, builtIn, custom).isUndefined(),
                    "custom translation services remain local in both directions");
        }
    }

    QTemporaryDir directory;
    require(directory.isValid(), "configuration test directory should be available");
    const auto path = directory.filePath(QStringLiteral("config.json"));
    ConfigurationStore store(path, true, true);
    QList<ConfigurationWriteOrigin> origins;
    QList<QMap<QString, QJsonValue>> operations;
    QList<QStringList> applied;
    QList<QStringList> reapplied;
    const auto runtime =
        QObject::connect(&store, &ConfigurationStore::valuesApplied, &store,
                         [&](const QStringList& changes, const QStringList& retries) {
                             applied.append(changes);
                             reapplied.append(retries);
                         });
    QObject::connect(&store, &ConfigurationStore::valuesCommitted, &store,
                     [&origins, &operations](auto origin, const auto&, const auto& values) {
                         origins.append(origin);
                         operations.append(values);
                     });
    const auto unchanged = store.value(themeKey);
    const auto revision = store.revision();
    require(store.setValue(themeKey, unchanged, ConfigurationWriteOrigin::Reset) &&
                origins == QList{ConfigurationWriteOrigin::Reset} &&
                operations.front().value(themeKey) == unchanged && store.revision() == revision &&
                applied.isEmpty(),
            "same-value resets still record the explicit reset operation");

    const QJsonObject syncState{{QStringLiteral("pending"), true}};
    require(store.setCloudSyncState(syncState, {{themeKey, QStringLiteral("dark")}}) &&
                origins.back() == ConfigurationWriteOrigin::Remote && store.flushNow().success &&
                applied.size() == 1 && applied.first() == QStringList{themeKey} &&
                reapplied.first().isEmpty(),
            "remote settings and their sync state share a durable transaction");
    const ConfigurationStore reloaded(path, true, false);
    require(reloaded.cloudSyncState() == syncState &&
                reloaded.value(themeKey) == QStringLiteral("dark") &&
                !reloaded.snapshot().contains(QStringLiteral("_cloud_settings_sync")),
            "only the live configuration document carries private sync state");

    origins.clear();
    operations.clear();
    const QSet explicitlyImported{fontKey};
    require(store.applySnapshot({{fontKey, store.value(fontKey)}}, 9, &explicitlyImported) &&
                origins == QList{ConfigurationWriteOrigin::Import,
                                 ConfigurationWriteOrigin::ImportDefaults} &&
                operations.front().size() == 1 && operations.front().contains(fontKey) &&
                operations.back().contains(themeKey) && store.cloudSyncState() == syncState,
            "import reports a supplied preference separately from omitted replacement defaults");
    require(applied.size() == 2 && !applied.last().contains(fontKey) &&
                applied.last().contains(themeKey) && reapplied.last().isEmpty(),
            "runtime observers receive only effective changes from an import");
    require(store.setValues({{fontKey, 16}, {themeKey, store.value(themeKey)}}) &&
                applied.size() == 3 && applied.last() == QStringList{fontKey} &&
                reapplied.last() == QStringList{themeKey},
            "a mixed explicit edit distinguishes changed values from same-value retries");
    QObject::disconnect(runtime);

    const QString syncColorKey = QStringLiteral("drawing/sync_tool_colors");
    const QString shapeKey = QStringLiteral("drawing/shape_style");
    const QString sharedColorKey = QStringLiteral("drawing/shared_tool_color");
    const QString stroke = QStringLiteral("stroke");
    const QString localColor = QStringLiteral("#112233FF");
    require(store.setValue(shapeKey, QJsonObject{{stroke, localColor}}),
            "the test device chooses its own color");
    QMap<QString, QJsonValue> enable{{syncColorKey, true}};
    require(applyDrawingColorPolicy(store, enable) && enable.value(sharedColorKey) == localColor &&
                store.setCloudSyncState(syncState, enable) &&
                !store.value(shapeKey).toObject().contains(stroke),
            "a downloaded color toggle keeps the device's effective local color");
    QMap<QString, QJsonValue> disable{{syncColorKey, false}};
    require(applyDrawingColorPolicy(store, disable) &&
                disable.value(shapeKey).toObject().value(stroke) == localColor,
            "turning off shared color on another device preserves local tool appearance");
}
void boundStylesMigrateOnceAndSurviveRestart() {
    using namespace snow_shot::storage;
    QTemporaryDir directory;
    require(directory.isValid(), "create temporary style settings");
    const auto path = directory.filePath(QStringLiteral("snow-shot.json"));
    const auto textKey = QStringLiteral("drawing/text_style");
    const auto arrowKey = QStringLiteral("drawing/arrow_style");
    const auto serial = QStringLiteral("drawing/serial_number_text_style");
    const auto bubble = QStringLiteral("drawing/speech_bubble_text_style");
    const auto shape = QStringLiteral("drawing/shape_text_style");
    const auto label = QStringLiteral("drawing/arrow_text_style");
    const auto boundArrow = QStringLiteral("drawing/serial_number_arrow_style");
    const QJsonObject text{{QStringLiteral("font_size"), 29},
                           {QStringLiteral("horizontal_align"), 2},
                           {QStringLiteral("vertical_align"), 2},
                           {QStringLiteral("bold"), true}};
    const QJsonObject arrow{{QStringLiteral("stroke_width"), 7}, {QStringLiteral("arrow_type"), 1}};
    const QJsonObject priorShape{{QStringLiteral("font_size"), 17}};
    auto centered = text;
    centered.remove(QStringLiteral("horizontal_align"));
    centered.remove(QStringLiteral("vertical_align"));
    // Exercise opening an actual previous-version preferences file as well as importing it.
    const auto legacyPath = directory.filePath(QStringLiteral("legacy.json"));
    {
        QFile file(legacyPath);
        const QJsonObject document{
            {QStringLiteral("storage"), QJsonObject{{QStringLiteral("schema_version"), 12}}},
            {QStringLiteral("drawing"), QJsonObject{{QStringLiteral("text_style"), text},
                                                    {QStringLiteral("arrow_style"), arrow}}}};
        require(file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(document).toJson()) > 0,
                "write previous-version preferences");
    }
    {
        ConfigurationStore legacy(legacyPath, true, true);
        require(legacy.value(shape) == text && legacy.value(serial) == text &&
                    legacy.value(boundArrow) == arrow && legacy.value(bubble) == centered &&
                    legacy.value(label) == centered && legacy.flushNow().success,
                "opening existing settings seeds all five profiles from saved standalone styles");
    }
    require(ConfigurationStore(legacyPath, true, false).value(shape) == text,
            "the migrated preferences remain after a second launch");
    ConfigurationStore store(path, true, true);
    require(store.applySnapshot({{textKey, text}, {arrowKey, arrow}, {shape, priorShape}}, 12),
            "import the previous schema with custom standalone styles");
    require(store.value(serial) == text && store.value(shape) == priorShape &&
                store.value(label) == centered && store.value(bubble) == centered &&
                store.value(boundArrow) == arrow,
            "migration seeds missing styles, centers the two inside labels and retains existing "
            "settings");
    require(store.setValue(textKey, QJsonObject{}) && store.setValue(arrowKey, QJsonObject{}) &&
                store.setValue(label, priorShape) && store.flushNow().success,
            "persist independent edits before reopening");
    const ConfigurationStore reopened(path, true, false);
    require(reopened.value(textKey).toObject().isEmpty() &&
                reopened.value(arrowKey).toObject().isEmpty() &&
                reopened.value(label) == priorShape && reopened.value(serial) == text &&
                reopened.value(bubble) == centered && reopened.value(boundArrow) == arrow,
            "a restart preserves the migrated profiles independently of later edits");
}

void desktopToolLayouts() {
    using namespace snow_shot::storage;
    using snow_shot::app::edition::textTranslation;
    const auto& wheelIds = radialMenuToolIds();
    const auto floatingIds = floatingToolbarItemIds();
    const auto alwaysOnTop =
        QStringLiteral("global_shortcuts/toggle_window_under_cursor_always_on_top");
    const auto wheelTrigger = QStringLiteral("global_shortcuts/radial_menu");
    const auto openSettings = QStringLiteral("global_shortcuts/open_settings");
    const auto translation = QStringLiteral("global_shortcuts/translate_selected_text");
    const auto shortcutWithoutBinding = QStringLiteral("global_shortcuts/screenshot_quick_save");
    require(wheelIds.contains(shortcutWithoutBinding) &&
                floatingIds.contains(shortcutWithoutBinding) && !wheelIds.contains(wheelTrigger) &&
                !floatingIds.contains(wheelTrigger) && !wheelIds.contains(openSettings) &&
                !floatingIds.contains(openSettings),
            "current shortcut actions are assignable independently of bindings");
    require(wheelIds.contains(translation) == textTranslation &&
                floatingIds.contains(translation) == textTranslation,
            "the tool inventories reflect the linked edition");
    require(!floatingIds.contains(alwaysOnTop) && !floatingIds.contains(radialMenuMainWindowId()),
            "the desktop toolbar excludes wheel-specific tools");
#ifdef Q_OS_WIN
    require(wheelIds.contains(alwaysOnTop) &&
                !radialMenuLayoutToJson(defaultRadialMenuLayout()).contains(alwaysOnTop),
            "Windows Always on Top is assignable and hidden by default");
#else
    require(!wheelIds.contains(alwaysOnTop), "only Windows offers Always on Top");
#endif
    for (const auto& legacy :
         {QStringLiteral("latex-recognition"), QStringLiteral("barcode-recognition"),
          QStringLiteral("table-recognition"), QStringLiteral("convert-to-markdown"),
          QStringLiteral("convert-to-html")}) {
        require(floatingIds.contains(legacy) == snow_shot::app::editionActionToolAvailable(legacy),
                "each existing toolbar-only action keeps its edition support");
    }

    const auto sizeKey = radialMenuButtonSizeKey();
    require(ConfigurationSchema::defaultValue(sizeKey) == QStringLiteral("medium") &&
                ConfigurationSchema::normalize(sizeKey, QStringLiteral("small")).valid &&
                ConfigurationSchema::normalize(sizeKey, QStringLiteral("medium")).valid &&
                ConfigurationSchema::normalize(sizeKey, QStringLiteral("large")).valid &&
                !ConfigurationSchema::normalize(sizeKey, QStringLiteral("unknown")).valid &&
                !ConfigurationSchema::normalize(sizeKey, 1).valid,
            "wheel buttons default to medium and accept only the three named sizes");

    const auto key = radialMenuLayoutKey();
    const auto defaults = ConfigurationSchema::defaultValue(key).toArray();
    require(defaults.size() == 16 &&
                defaults.at(0) == QStringLiteral("global_shortcuts/screenshot") &&
                defaults.at(8) == radialMenuMainWindowId() && defaults.at(9).isNull(),
            "the wheel persists stable slots and explicit gaps");
    QJsonArray badLayout{shortcutWithoutBinding,
                         QJsonValue(),
                         shortcutWithoutBinding,
                         wheelTrigger,
                         42,
                         QStringLiteral("unknown-tool"),
                         radialMenuMainWindowId()};
    const auto normalized = ConfigurationSchema::normalize(key, badLayout);
    const auto repaired = normalized.value.toArray();
    require(normalized.valid && repaired.size() == 16 && repaired.at(0) == shortcutWithoutBinding &&
                repaired.at(1).isNull() && repaired.at(2).isNull() && repaired.at(3).isNull() &&
                repaired.at(4).isNull() && repaired.at(5).isNull() &&
                repaired.at(6) == radialMenuMainWindowId() && repaired.at(15).isNull(),
            "malformed and duplicate assignments clear in place");
    const auto empty = ConfigurationSchema::normalize(key, QJsonArray{});
    require(empty.valid && empty.value.toArray().size() == 16 &&
                empty.value.toArray().at(0).isNull() && empty.value.toArray().at(8).isNull() &&
                !ConfigurationSchema::normalize(key, QJsonObject{}).valid,
            "an empty wheel is stored distinctly from a missing or invalid setting");

    const auto floatingKey = QStringLiteral("floating_toolbar/layout");
    const QJsonArray legacyPositions{
        QJsonArray{QStringLiteral("pin-to-screen"), QStringLiteral("screenshot-delay")},
        QJsonArray{QStringLiteral("text-recognition")}};
    const QJsonArray legacyHidden{
        QStringLiteral("record-screen"),        QStringLiteral("screenshot"),
        QStringLiteral("scrolling-screenshot"), QStringLiteral("text-translation"),
        QStringLiteral("latex-recognition"),    QStringLiteral("barcode-recognition"),
        QStringLiteral("table-recognition")};
    const auto toolbar = ConfigurationSchema::normalize(
        floatingKey, QJsonObject{{QStringLiteral("positions"), legacyPositions},
                                 {QStringLiteral("hidden"), legacyHidden}});
    const auto toolbarLayout = toolbar.value.toObject();
    const auto hidden = toolbarLayout.value(QStringLiteral("hidden")).toArray();
    require(toolbar.valid && toolbarLayout.value(QStringLiteral("positions")) == legacyPositions &&
                hidden.at(0) == QStringLiteral("record-screen") &&
                hidden.at(1) == QStringLiteral("screenshot") &&
                hidden.contains(shortcutWithoutBinding),
            "older toolbar groups and hidden order survive expansion");
    const QJsonArray group{QStringLiteral("pin-to-screen"), shortcutWithoutBinding};
    const auto allVisible =
        QJsonObject{{QStringLiteral("positions"), QJsonArray{QJsonValue(group)}},
                    {QStringLiteral("hidden"), QJsonArray{}}};
    const auto customized =
        ConfigurationSchema::normalize(floatingKey, allVisible).value.toObject();
    require(
        customized.value(QStringLiteral("positions")).toArray().at(0) ==
                allVisible.value(QStringLiteral("positions")).toArray().at(0) &&
            !customized.value(QStringLiteral("hidden")).toArray().contains(shortcutWithoutBinding),
        "a newly assigned toolbar tool can stay visible in a saved group");
}

void journalSnapshotsCoalesce() {
    using namespace snow_shot::storage;
    QTemporaryDir directory;
    require(directory.isValid(), "journal checkpoint directory");
    const auto path = directory.filePath(QStringLiteral("config.json"));
    const auto font = QStringLiteral("interface/app_font_size");
    ConfigurationStore store(path, true, true);
    QJsonObject journal;
    int snapshots = 0;
    store.setCloudSyncJournal(
        [&](auto origin, const auto&, const auto& values) {
            journal.insert(font, values.value(font));
            journal.insert(QStringLiteral("reset"), origin == ConfigurationWriteOrigin::Reset);
            return true;
        },
        [&] {
            ++snapshots;
            return journal;
        });
    for (int size : {18, 20, 22})
        require(store.setValue(font, size), "edit a preference before the checkpoint");
    require(snapshots == 0 && store.isDirty(), "edits journal intent without building snapshots");
    require(store.flushNow().success && snapshots == 1, "one flush materializes one journal");
    const ConfigurationStore saved(path, true, false);
    require(saved.value(font).toInt() == 22 && saved.cloudSyncState() == journal,
            "the latest journal and preference share the checkpoint");

    require(store.setValue(font, 22, ConfigurationWriteOrigin::Reset) && store.isDirty(),
            "same-value intent can require a journal-only checkpoint");
    store.setCloudSyncJournal({}, {});
    require(snapshots == 2 && store.flushNow().success &&
                ConfigurationStore(path, true, false).cloudSyncState() == journal,
            "detaching the journal preserves pending intent for shutdown");
}
} // namespace

int main(int argc, char** argv) {
    const QString movies = outputDirectory(QStandardPaths::MoviesLocation);
    const QString pictures = outputDirectory(QStandardPaths::PicturesLocation);
    QCoreApplication application(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    const auto before = metadata();
#ifdef Q_OS_WIN
    if (application.arguments().contains(QStringLiteral("--export-tasks-only"))) {
        publicMetadataMatchesOriginal(before, true);
        return 0;
    }
#endif
    publicMetadataMatchesOriginal(before);
    const auto preciseCrop = QStringLiteral("screenshot/precise_scrolling_crop");
    require(ConfigurationSchema::defaultValue(preciseCrop) == true &&
                ConfigurationSchema::normalize(preciseCrop, false).valid &&
                !ConfigurationSchema::normalize(preciseCrop, QStringLiteral("true")).valid,
            "precise scrolling crop is a default-on boolean in both editions");
    quickTextSelectionMigratesLegacyModes();
    const auto mergeText = QStringLiteral("screen_recording/merge_consecutive_text");
    require(ConfigurationSchema::defaultValue(mergeText) == false &&
                ConfigurationSchema::normalize(mergeText, true).valid &&
                !ConfigurationSchema::normalize(mergeText, QStringLiteral("true")).valid,
            "consecutive text grouping is an opt-in boolean in both editions");
    toolbarLayoutsNormalizeOnce();
    drawingPresetsAreValidatedAndPersisted();
    toolbarTooltipDelayIsValidatedAndPersisted();
    historyViewModesAreValidatedAndPersisted();
    alwaysOnTopPreferencesSurviveReload();
    customLayoutSettingsAreValidated();
    selectionOffsetsAreSignedIntegers();
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    translationTextSizeIsValidatedAndPersisted();
#endif
    nativeDefaultsRemainIntact(movies, pictures);
    shortcutDefaultsRespectBindingRules();
    entryReferencesAndCopiesRemainIndependent();
    desktopToolLayouts();
    pdfPagePreferences();
    cloudSyncConfiguration();
    journalSnapshotsCoalesce();
    boundStylesMigrateOnceAndSurviveRestart();
    require(metadata() == before, "copy mutation must not change any public schema field");
    return 0;
}
