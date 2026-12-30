#include "snow_shot/storage/configurationarchive.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/exporttasks.h"
#include "snow_shot/platform/minizippath.h"
#include "snow_shot/customaimodelconfiguration.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QTemporaryDir>

#include <mz.h>
#include <mz_strm.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

#include <iostream>

namespace storage = snow_shot::storage;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void writeZip(const QString& path, const QMap<QString, QByteArray>& entries) {
    void* writer = mz_zip_writer_create();
    require(writer != nullptr, "test zip writer could not be created");
    require(mz_zip_writer_open_file(writer, snow_shot::platform::minizipPath(path).constData(), 0,
                                    0) == MZ_OK,
            "test zip could not be opened");
    for (auto it = entries.cbegin(); it != entries.cend(); ++it) {
        const QByteArray name = it.key().toUtf8();
        mz_zip_file info{};
        info.filename = name.constData();
        info.compression_method = MZ_COMPRESS_METHOD_DEFLATE;
        require(mz_zip_writer_add_buffer(writer, const_cast<char*>(it.value().constData()),
                                         static_cast<int32_t>(it.value().size()), &info) == MZ_OK,
                "test zip entry could not be written");
    }
    require(mz_zip_writer_close(writer) == MZ_OK, "test zip must finalize successfully");
    mz_zip_writer_delete(&writer);
}

QJsonObject readZipConfiguration(const QString& path) {
    void* reader = mz_zip_reader_create();
    require(reader != nullptr, "test zip reader could not be created");
    require(mz_zip_reader_open_file(reader, snow_shot::platform::minizipPath(path).constData()) ==
                    MZ_OK &&
                mz_zip_reader_locate_entry(reader, "config.json", 0) == MZ_OK,
            "the exported configuration entry must be readable");
    const int32_t length = mz_zip_reader_entry_save_buffer_length(reader);
    require(length > 0, "the exported configuration entry must not be empty");
    QByteArray payload(length, '\0');
    require(mz_zip_reader_entry_save_buffer(reader, payload.data(), length) == MZ_OK,
            "the exported configuration bytes must be readable");
    mz_zip_reader_delete(&reader);
    const QJsonDocument document = QJsonDocument::fromJson(payload);
    require(document.isObject(), "the exported configuration must be a JSON object");
    return document.object();
}

QByteArray manifestBytes(int schemaVersion, const QByteArray& format = "snow-shot-configuration",
                         int formatVersion = 1) {
    return QJsonDocument(QJsonObject{{QStringLiteral("format"), QString::fromUtf8(format)},
                                     {QStringLiteral("format_version"), formatVersion},
                                     {QStringLiteral("schema_version"), schemaVersion}})
        .toJson(QJsonDocument::Compact);
}

QByteArray configurationBytes(const QJsonObject& configuration) {
    return QJsonDocument(configuration).toJson(QJsonDocument::Compact);
}

QJsonObject sampleConfiguration() {
    QJsonObject configuration;
    const auto& entries = storage::ConfigurationSchema::entries();
    int added = 0;
    for (const storage::ConfigurationSchemaEntry& entry : entries) {
        if (added >= 12) {
            break;
        }
        configuration.insert(entry.key, entry.defaultValue);
        ++added;
    }
    return configuration;
}

void roundTripPreservesValuesAndSchemaVersion(const QTemporaryDir& temporary) {
    const QJsonObject configuration = sampleConfiguration();
    QMap<QString, QJsonValue> values;
    for (auto it = configuration.begin(); it != configuration.end(); ++it) {
        values.insert(it.key(), it.value());
    }
    values.insert(QStringLiteral("storage/schema_version"),
                  storage::ConfigurationStore::currentSchemaVersion());

    const QString path = temporary.filePath(QStringLiteral("config-export.zip"));
    require(storage::ConfigurationArchive::write(
                path, values, storage::ConfigurationStore::currentSchemaVersion())
                .isEmpty(),
            "writing a configuration archive must succeed");

    const storage::ConfigurationArchiveReadResult read = storage::ConfigurationArchive::read(path);
    require(read.isValid(), "reading a just-written archive must succeed");
    require(read.schemaVersion == storage::ConfigurationStore::currentSchemaVersion(),
            "the schema version must round trip");
    require(!read.values.contains(QStringLiteral("storage/schema_version")),
            "the store-managed schema version must not be importable");
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (it.key() == QStringLiteral("storage/schema_version")) {
            continue;
        }
        require(read.values.value(it.key()) == it.value(),
                "exported values must survive the round trip");
    }
}

void exportsOmitLocalDirectories(const QTemporaryDir& temporary) {
    const QStringList directoryKeys{QStringLiteral("screenshot/image_save_directory"),
                                    QStringLiteral("screen_recording/video_save_directory"),
                                    QStringLiteral("screenshot/last_manual_save_directory")};
    const QMap<QString, QJsonValue> portableValues{
        {QStringLiteral("drawing/remember_last_used_tool"), true},
        {QStringLiteral("interface/skin_path"), QStringLiteral("D:/shared/skin.json")},
        {QStringLiteral("screenshot/save_path_shortcuts"),
         QJsonArray{QJsonObject{{QStringLiteral("name"), QStringLiteral("Shared")},
                                {QStringLiteral("path"), QStringLiteral("D:/shared/images")}}}}};
    for (int variant = 0; variant < 3; ++variant) {
        auto values = portableValues;
        for (const auto& key : directoryKeys) {
            values.insert(key, variant == 0
                                   ? storage::ConfigurationSchema::defaultValue(key)
                                   : QJsonValue(variant == 1 ? QStringLiteral("D:/custom/output")
                                                             : QString()));
        }
        for (const bool redactCredentials : {false, true}) {
            const QString path = temporary.filePath(
                QStringLiteral("local-directories-%1-%2.zip").arg(variant).arg(redactCredentials));
            require(storage::ConfigurationArchive::write(
                        path, values, storage::ConfigurationStore::currentSchemaVersion(),
                        redactCredentials)
                        .isEmpty(),
                    "directory fixtures must export with either credential policy");
            const QJsonObject configuration = readZipConfiguration(path);
            for (const auto& key : directoryKeys) {
                require(!configuration.contains(key),
                        "raw exported JSON must omit default, custom, and empty directories");
            }
            for (auto it = portableValues.cbegin(); it != portableValues.cend(); ++it) {
                require(configuration.value(it.key()) == it.value(),
                        "exports must retain ordinary settings, skin paths, and path shortcuts");
            }
            require(storage::ConfigurationArchive::read(path).isValid(),
                    "an archive without local directories must remain readable");
        }
    }
}

void specificAppsStayOnThisDevice(const QTemporaryDir& temporary) {
    const QString apps = QStringLiteral("global_shortcuts/specific_apps");
    const QString filter = QStringLiteral("global_shortcuts/fullscreen_window_filter");
    const QString none = QStringLiteral("none");
#ifdef Q_OS_WIN
    const QJsonArray local{QStringLiteral("C:/Tools/Editor.exe")};
    const QJsonArray foreign{QStringLiteral("D:/Tools/Editor.exe")};
#else
    const QJsonArray local{QStringLiteral("/Applications/Editor.app")};
    const QJsonArray foreign{QStringLiteral("/Users/test/Applications/Editor.app")};
#endif
    const int schema = storage::ConfigurationSchema::currentVersion();
    const auto archive = temporary.filePath(QStringLiteral("specific-apps.zip"));
    for (const bool redact : {false, true}) {
        require(storage::ConfigurationArchive::write(archive, {{apps, local}, {filter, none}},
                                                     schema, redact)
                    .isEmpty(),
                "export automatic disabling settings");
        const auto json = readZipConfiguration(archive);
        require(!json.contains(apps) && json.value(filter) == none,
                "both UI and automation exports retain None and omit app paths");
    }

    storage::ConfigurationStore store(temporary.filePath(QStringLiteral("specific-apps.json")),
                                      true, true, 60000);
    require(store.setValue(apps, local), "save apps on the receiving device");
    for (const bool includePaths : {false, true}) {
        if (includePaths) {
            writeZip(archive, {{QStringLiteral("manifest.json"), manifestBytes(schema)},
                               {QStringLiteral("config.json"),
                                configurationBytes({{apps, foreign}, {filter, none}})}});
        }
        auto imported = storage::ConfigurationArchive::read(archive);
        require(imported.isValid() && !imported.values.contains(apps) &&
                    !imported.explicitlyImported.contains(apps),
                "archives cannot supply app paths even when a list was explicitly inserted");
        imported.preserveLocalPaths(store.snapshot());
        require(store.applySnapshot(imported.values, imported.schemaVersion,
                                    &imported.explicitlyImported) &&
                    store.value(apps) == local && store.value(filter) == none,
                "imports preserve the receiving device's app list and apply the portable filter");
    }
}

void importsPreserveOmittedDirectories(const QTemporaryDir& temporary) {
    const QString imageKey = QStringLiteral("screenshot/image_save_directory");
    const QString videoKey = QStringLiteral("screen_recording/video_save_directory");
    const QString manualKey = QStringLiteral("screenshot/last_manual_save_directory");
    const QString archivedKey = QStringLiteral("drawing/remember_last_used_tool");
    const QString replacedKey = QStringLiteral("screenshot/show_save_result");
    const QMap<QString, QJsonValue> receivingDirectories{
        {imageKey, QStringLiteral("D:/receiving/images")},
        {videoKey, QStringLiteral("D:/receiving/videos")},
        {manualKey, QString()}};
    const QString file = temporary.filePath(QStringLiteral("receiving-directories.json"));
    storage::ConfigurationStore store(file, true, true, 60000);
    require(store.setValues(receivingDirectories) &&
                store.setValue(replacedKey, !store.defaultValue(replacedKey).toBool()),
            "the receiving configuration must accept directory and ordinary fixtures");
    const QString path = temporary.filePath(QStringLiteral("omitted-directories.zip"));
    require(storage::ConfigurationArchive::write(
                path, {{archivedKey, true}}, storage::ConfigurationStore::currentSchemaVersion())
                .isEmpty(),
            "an archive omitting local directories must be writable");
    auto imported = storage::ConfigurationArchive::read(path);
    require(imported.isValid(), "the directory import fixture must be readable");
    imported.preserveLocalPaths(store.snapshot());
    require(store.applySnapshot(imported.values, imported.schemaVersion) &&
                store.flushNow().success,
            "an archive preserving directories must apply and persist successfully");
    storage::ConfigurationStore restored(file, true, true, 60000);
    for (auto it = receivingDirectories.cbegin(); it != receivingDirectories.cend(); ++it) {
        require(
            store.value(it.key()) == it.value() && restored.value(it.key()) == it.value(),
            "omitted local directories, including empty values, must survive import and reload");
    }
    require(store.value(archivedKey).toBool() &&
                store.value(replacedKey) == store.defaultValue(replacedKey),
            "directory preservation must not preserve other missing settings");

    for (const bool empty : {false, true}) {
        require(store.setValues(receivingDirectories), "legacy import directories must be seeded");
        const QJsonObject configuration{
            {archivedKey, true},
            {imageKey, empty ? QString() : QStringLiteral("D:/legacy/images")},
            {manualKey, empty ? QString() : QStringLiteral("D:/legacy/manual")}};
        const QString legacyPath =
            temporary.filePath(QStringLiteral("explicit-directories-%1.zip").arg(empty));
        writeZip(legacyPath, {{QStringLiteral("manifest.json"),
                               manifestBytes(storage::ConfigurationStore::currentSchemaVersion())},
                              {QStringLiteral("config.json"), configurationBytes(configuration)}});
        auto legacy = storage::ConfigurationArchive::read(legacyPath);
        require(legacy.isValid(), "older archives with explicit directories must remain readable");
        legacy.preserveLocalPaths(store.snapshot());
        require(store.applySnapshot(legacy.values, legacy.schemaVersion) &&
                    store.flushNow().success,
                "older archives with explicit directories must apply and persist");
        storage::ConfigurationStore reloaded(file, true, true, 60000);
        for (auto it = receivingDirectories.cbegin(); it != receivingDirectories.cend(); ++it) {
            const auto expected =
                configuration.contains(it.key()) ? configuration.value(it.key()) : it.value();
            require(
                store.value(it.key()) == expected && reloaded.value(it.key()) == expected,
                "explicit legacy directories, including empty values, must override local ones");
        }
    }
}

void autoSaveAfterExecutionArchivesMigrateAndRoundTrip(const QTemporaryDir& temporary) {
    const QString old = QStringLiteral("screenshot/auto_save_after_execution_actions");
    const QString key = QStringLiteral("export_tasks/screenshot_copy");
    const QJsonArray save{QStringLiteral("auto_save")};
    const QJsonObject preferences{
        {old,
         QJsonArray{QStringLiteral("copy_scrolling_screenshot"), QStringLiteral("pin_to_screen")}},
        {QStringLiteral("screenshot/copy_after_pinning_to_screen"), true},
        {QStringLiteral("export_tasks/pinned_copy"), QJsonArray{QStringLiteral("upload_to_cloud")}},
        {QStringLiteral("export_tasks/pinned_print"),
         QJsonArray{QStringLiteral("unsupported-task")}},
        {QStringLiteral("export_tasks/pinned_save"), QJsonArray{}}};
    const QString archive = temporary.filePath(QStringLiteral("legacy-tasks.zip"));
    writeZip(archive, {{QStringLiteral("manifest.json"), manifestBytes(7)},
                       {QStringLiteral("config.json"), configurationBytes(preferences)}});
    const auto imported = storage::ConfigurationArchive::read(archive);
    require(imported.isValid() && !imported.values.contains(old) &&
                imported.values.value(key) == save &&
                imported.values.value(QStringLiteral("export_tasks/screenshot_pin")) ==
                    QJsonArray{QStringLiteral("copy_to_clipboard"), QStringLiteral("auto_save")},
            "archives migrate both legacy sources before filtering unknown keys");
    require(imported.explicitlyImported ==
                    QSet<QString>{QStringLiteral("export_tasks/pinned_copy"),
                                  QStringLiteral("export_tasks/pinned_save")} &&
                imported.values.value(QStringLiteral("export_tasks/pinned_print")) == QJsonArray{},
            "explicit empty lists import, while repaired malformed and migrated values stay local");
    storage::ConfigurationStore store(temporary.filePath(QStringLiteral("tasks.json")), true, true,
                                      60000);
    require(store.applySnapshot(imported.values, imported.schemaVersion) &&
                store.value(QStringLiteral("export_tasks/pinned_copy")) ==
                    QJsonArray{QStringLiteral("upload_to_cloud")},
            "snapshot replacement preserves the independent pinned rows");
    const auto scopedKey = storage::exportTaskScopedKey(storage::ExportTrigger::ScreenshotCopy);
    const QJsonArray selected{QStringLiteral("auto_save.normal"),
                              QStringLiteral("upload_to_cloud.current_monitor")};
    require(store.setValues({{key, save}, {scopedKey, selected}}),
            "select all-types and scoped options together");
    const QString exported = temporary.filePath(QStringLiteral("tasks-round-trip.zip"));
    require(storage::ConfigurationArchive::write(exported, store.snapshot(),
                                                 storage::ConfigurationSchema::currentVersion())
                .isEmpty(),
            "export both task records");
    const auto roundTrip = storage::ConfigurationArchive::read(exported);
    require(roundTrip.isValid() && roundTrip.values.value(key) == save &&
                roundTrip.values.value(scopedKey) == selected,
            "export task selections survive archive round trip");
}

void pinnedOcrShortcutArchiveMigrates(const QTemporaryDir& temporary) {
    const auto legacy = QStringLiteral("pin_to_screen_shortcuts/show_text_recognition_results");
    const auto shared = QStringLiteral("screenshot_shortcuts/text_recognition");
    const QJsonArray custom{QStringLiteral("F8")};
    const auto expected = storage::ConfigurationSchema::normalize(shared, custom).value;
    const auto version = storage::ConfigurationSchema::currentVersion();
    const auto archive = temporary.filePath(QStringLiteral("legacy-pinned-ocr.zip"));
    writeZip(
        archive,
        {{QStringLiteral("manifest.json"), manifestBytes(version)},
         {QStringLiteral("config.json"),
          configurationBytes(
              {{legacy, custom}, {shared, storage::ConfigurationSchema::defaultValue(shared)}})}});
    const auto imported = storage::ConfigurationArchive::read(archive);
    require(imported.isValid() && imported.values.value(shared) == expected &&
                !imported.values.contains(legacy),
            "older archives preserve a custom pin OCR shortcut in the shared setting");
}

void sparseArchivePreservesShortcutsThatDependOnDefaults(const QTemporaryDir& temporary) {
    const auto move = QStringLiteral("screenshot_shortcuts/move_tool");
    const auto recognition = QStringLiteral("screenshot_shortcuts/text_recognition");
    const auto translation = QStringLiteral("screenshot_shortcuts/text_translation");
    const auto toggle = QStringLiteral("screenshot_shortcuts/toggle_cursor_visibility");
    const auto moveDefaults = storage::ConfigurationSchema::defaultValue(move).toArray();
    const QJsonArray ctrlE{moveDefaults.last()};
    QMap<QString, QJsonValue> saved{{recognition, ctrlE}, {translation, ctrlE}};
    const auto archive = temporary.filePath(QStringLiteral("sparse-shortcuts.zip"));
    storage::ConfigurationStore store(temporary.filePath(QStringLiteral("sparse-shortcuts.json")),
                                      true, true);
    for (const bool occupyFirstAlias : {false, true}) {
        if (occupyFirstAlias)
            saved.insert(toggle, QJsonArray{moveDefaults.first()});
        require(storage::ConfigurationArchive::write(archive, saved, 14).isEmpty(),
                "export an archive without an explicit Edit selection command");
        const auto imported = storage::ConfigurationArchive::read(archive);
        require(imported.isValid() && imported.values == saved &&
                    imported.explicitlyImported == QSet<QString>(saved.keyBegin(), saved.keyEnd()),
                "the implicit owner protects both saved aliases and stays out of the journal");
        require(store.applySnapshot(imported.values, imported.schemaVersion,
                                    &imported.explicitlyImported) &&
                    store.value(move) == (occupyFirstAlias ? ctrlE : moveDefaults) &&
                    store.value(recognition) == ctrlE && store.value(translation) == ctrlE,
                "import restores only compatible factory aliases without losing saved commands");
    }
}

void sharedShortcutArchiveMigrates(const QTemporaryDir& temporary) {
    const QString copy = QStringLiteral("screenshot_shortcuts/copy_to_clipboard");
    const QString retired = QStringLiteral("pin_to_screen_shortcuts/copy_to_clipboard");
    const QString print = QStringLiteral("screenshot_shortcuts/print");
    const QString pin = QStringLiteral("pin_to_screen_shortcuts/previous_frame");
    const auto archive = temporary.filePath(QStringLiteral("legacy-shared.zip"));
    const QJsonArray f8{QStringLiteral("F8")};
    const QJsonArray f9{QStringLiteral("F9")};
    writeZip(archive,
             {{QStringLiteral("manifest.json"), manifestBytes(13)},
              {QStringLiteral("config.json"),
               configurationBytes({{QStringLiteral("screenshot_shortcuts/copy_to_clipboard"),
                                    QJsonArray{QStringLiteral("Num+Enter")}},
                                   {retired, f9},
                                   {QStringLiteral("screenshot_shortcuts/print"), f8},
                                   {pin, QJsonArray{f8.first(), f9.first()}}})}});
    const auto imported = storage::ConfigurationArchive::read(archive);
    require(imported.isValid() && imported.values.value(copy) == QJsonArray{} &&
                imported.explicitlyImported.contains(copy) && !imported.values.contains(retired) &&
                imported.values.value(print) ==
                    storage::ConfigurationSchema::normalize(print, f8).value &&
                imported.values.value(pin) ==
                    storage::ConfigurationSchema::normalize(pin, f9).value,
            "archive migration removes Enter and only the overlapping dedicated binding");
    require(imported.explicitlyImported.contains(print) &&
                imported.explicitlyImported.contains(pin),
            "the import journal must include both the shared key and the pin releasing it");
    const auto save = QStringLiteral("screenshot_shortcuts/save_as_file");
    const auto oldSave = QStringLiteral("pin_to_screen_shortcuts/save_as_file");
    const auto second = temporary.filePath(QStringLiteral("legacy-mixed.zip"));
    writeZip(second,
             {{QStringLiteral("manifest.json"), manifestBytes(13)},
              {QStringLiteral("config.json"),
               configurationBytes({{QStringLiteral("screenshot_shortcuts/save_as_file"),
                                    storage::ConfigurationSchema::defaultValue(save)},
                                   {oldSave, QJsonArray{QStringLiteral("Return"), f9.first()}},
                                   {QStringLiteral("screenshot_shortcuts/print"), f8},
                                   {pin, QJsonArray{f8.first(), 7}}})}});
    const auto mixed = storage::ConfigurationArchive::read(second);
    require(mixed.isValid() && mixed.explicitlyImported.contains(save) &&
                mixed.values.value(save) == storage::ConfigurationSchema::defaultValue(save) &&
                !mixed.explicitlyImported.contains(pin) && !mixed.values.contains(oldSave),
            "the screenshot default wins over old pin overrides and corrupt lists stay local");
    const auto output = temporary.filePath(QStringLiteral("shared.zip"));
    require(storage::ConfigurationArchive::write(output, imported.values,
                                                 storage::ConfigurationSchema::currentVersion())
                .isEmpty(),
            "write the migrated shortcut archive");
    const auto roundTrip = storage::ConfigurationArchive::read(output);
    require(roundTrip.isValid() && !roundTrip.values.contains(retired) &&
                roundTrip.values.value(copy) == QJsonArray{} &&
                roundTrip.values.value(pin) == imported.values.value(pin),
            "re-exporting a migrated archive never revives legacy shortcuts");

    const auto current = temporary.filePath(QStringLiteral("explicit-enter.zip"));
    const auto explicitCopy = storage::ConfigurationSchema::normalize(
        copy, QJsonArray{QStringLiteral("Ctrl+C"), QStringLiteral("Enter")});
    require(explicitCopy.valid &&
                storage::ConfigurationArchive::write(current, {{copy, explicitCopy.value}},
                                                     storage::ConfigurationSchema::currentVersion())
                    .isEmpty(),
            "export the former default as an explicit Copy assignment");
    const auto restored = storage::ConfigurationArchive::read(current);
    require(restored.isValid() && restored.values.value(copy) == explicitCopy.value &&
                restored.explicitlyImported.contains(copy),
            "a current archive preserves an explicitly assigned Enter alongside Ctrl+C");

    const auto combined = temporary.filePath(QStringLiteral("mixed-shortcut-categories.zip"));
    const auto undo = QStringLiteral("screenshot_shortcuts/undo");
    const auto arrow = QStringLiteral("drawing_shortcuts/arrow");
    const auto recognition = QStringLiteral("screenshot_shortcuts/text_recognition");
    writeZip(combined,
             {{QStringLiteral("manifest.json"), manifestBytes(14)},
              {QStringLiteral("config.json"),
               configurationBytes(
                   {{QStringLiteral("screenshot_shortcuts/copy_to_clipboard"), explicitCopy.value},
                    {QStringLiteral("screenshot_shortcuts/undo"), f8},
                    {QStringLiteral("drawing_shortcuts/arrow"), QJsonArray{f8.first(), f9.first()}},
                    {recognition, QJsonArray{}}})}});
    const auto migrated = storage::ConfigurationArchive::read(combined);
    require(
        migrated.isValid() && migrated.values.value(copy) == explicitCopy.value &&
            migrated.values.value(recognition) == QJsonArray{} &&
            migrated.values.value(arrow) ==
                storage::ConfigurationSchema::normalize(arrow, f9).value &&
            migrated.explicitlyImported.contains(copy) &&
            migrated.explicitlyImported.contains(undo) &&
            migrated.explicitlyImported.contains(arrow) &&
            migrated.explicitlyImported.contains(recognition),
        "v14 import journals the same keys, honors a current clear and retains the usable alias");
}

void recognitionModelPreferencesSurviveRestart(const QTemporaryDir& temporary) {
    const QString tableKey = QStringLiteral("screenshot_table/model");
    const QString latexKey = QStringLiteral("screenshot_latex/model");
    const QString path = temporary.filePath(QStringLiteral("recognition-models.json"));
    const QString custom = QStringLiteral("custom:11111111-1111-4111-8111-111111111111");
    const QString fast = QStringLiteral("snow-shot:vision");
    const QString dedicated = QStringLiteral("dedicated");
    {
        storage::ConfigurationStore store(path, true, true);
        require(store.value(tableKey).toString() == fast &&
                    store.value(latexKey).toString() == fast,
                "Table and LaTeX both default to the fast vision model");
        require(store.setValue(tableKey, custom) && store.value(latexKey).toString() == fast,
                "saving a table model must preserve the LaTeX model preference");
        require(store.setValue(latexKey, dedicated),
                "LaTeX supports an independently saved dedicated model");
        for (const QString& invalid :
             {QString(), QStringLiteral("bad\nmodel"), QStringLiteral("model with spaces"),
              QString(257, u'x'), QString(QChar(0))}) {
            require(!store.setValue(tableKey, invalid) &&
                        store.value(tableKey).toString() == custom,
                    "invalid recognition identities must not overwrite a saved selection");
        }
        require(store.flushNow().success, "recognition preferences flush to storage");
    }
    storage::ConfigurationStore restored(path, true, true);
    require(restored.value(tableKey).toString() == custom &&
                restored.value(latexKey).toString() == dedicated,
            "both recognition preferences survive a fresh configuration store");
    const QString archive = temporary.filePath(QStringLiteral("recognition-models.zip"));
    require(storage::ConfigurationArchive::write(
                archive, restored.snapshot(), storage::ConfigurationStore::currentSchemaVersion())
                .isEmpty(),
            "recognition preferences export through configuration archives");
    const auto imported = storage::ConfigurationArchive::read(archive);
    require(imported.isValid() && imported.values.value(tableKey).toString() == custom &&
                imported.values.value(latexKey).toString() == dedicated,
            "configuration archives retain both model identities");
}

void legacyRecognitionModelPreferencesMigrateOnce(const QTemporaryDir& temporary) {
    const auto tableKey = QStringLiteral("screenshot_table/model");
    const auto latexKey = QStringLiteral("screenshot_latex/model");
    const auto fast = QStringLiteral("snow-shot:vision");
    const auto dedicated = QStringLiteral("dedicated");
    const auto expert = QStringLiteral("expert-model");
    const auto custom = QStringLiteral("custom:11111111-1111-4111-8111-111111111111");
    const auto conversionKey = QStringLiteral("screenshot_conversion/vision_model");
    const auto conversionModel = QStringLiteral("vision-custom");
    const QString path = temporary.filePath(QStringLiteral("legacy-recognition-models.json"));
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "open the version 5 settings fixture");
    const auto legacySettings =
        QByteArrayLiteral(R"({"storage":{"schema_version":5},)"
                          R"("screenshot_table":{"model":"dedicated"},)"
                          R"("screenshot_latex":{"model":"expert-model"},)"
                          R"("screenshot_conversion":{"vision_model":"vision-custom"}})");
    require(file.write(legacySettings) == legacySettings.size(), "write legacy model preferences");
    file.close();

    const auto requireModels = [&](const storage::ConfigurationStore& store, const QString& table,
                                   const QString& latex) {
        require(store.value(tableKey).toString() == table &&
                    store.value(latexKey).toString() == latex &&
                    store.value(conversionKey).toString() == conversionModel,
                "migration replaces the old default and preserves explicit model choices");
    };
    {
        storage::ConfigurationStore store(path, true, true);
        requireModels(store, fast, expert);
        require(store.flushNow().success, "persist migrated settings");
    }
    storage::ConfigurationStore restored(path, true, true);
    requireModels(restored, fast, expert);
    require(restored.value(QStringLiteral("storage/schema_version")).toInt() ==
                    storage::ConfigurationStore::currentSchemaVersion() &&
                restored.setValue(tableKey, dedicated) && restored.flushNow().success,
            "the upgraded schema permits a new dedicated model selection");
    storage::ConfigurationStore reopened(path, true, true);
    requireModels(reopened, dedicated, expert);

    const QString archive = temporary.filePath(QStringLiteral("legacy-recognition-models.zip"));
    require(storage::ConfigurationArchive::write(
                archive,
                {{tableKey, custom}, {latexKey, dedicated}, {conversionKey, conversionModel}}, 5)
                .isEmpty(),
            "write a version 5 settings archive");
    const auto imported = storage::ConfigurationArchive::read(archive);
    require(imported.isValid() && reopened.applySnapshot(imported.values, imported.schemaVersion),
            "import the version 5 settings archive");
    requireModels(reopened, custom, fast);
}

void readRejectsInvalidArchives(const QTemporaryDir& temporary) {
    const QString garbage = temporary.filePath(QStringLiteral("garbage.zip"));
    {
        QFile file(garbage);
        require(file.open(QIODevice::WriteOnly), "garbage fixture could not be written");
        file.write("this is not a zip archive");
    }
    require(!storage::ConfigurationArchive::read(garbage).isValid(),
            "random bytes must not read as a configuration archive");
    require(!storage::ConfigurationArchive::read(temporary.filePath(QStringLiteral("missing.zip")))
                 .isValid(),
            "a missing file must not read as a configuration archive");

    const QJsonObject configuration = sampleConfiguration();
    const QString withoutManifest = temporary.filePath(QStringLiteral("no-manifest.zip"));
    writeZip(withoutManifest, {{QStringLiteral("config.json"), configurationBytes(configuration)}});
    require(!storage::ConfigurationArchive::read(withoutManifest).isValid(),
            "an archive without a manifest must be rejected");

    const QString withoutConfiguration = temporary.filePath(QStringLiteral("no-config.zip"));
    writeZip(withoutConfiguration,
             {{QStringLiteral("manifest.json"),
               manifestBytes(storage::ConfigurationStore::currentSchemaVersion())}});
    require(!storage::ConfigurationArchive::read(withoutConfiguration).isValid(),
            "an archive without configuration values must be rejected");

    const QString foreignFormat = temporary.filePath(QStringLiteral("foreign.zip"));
    writeZip(foreignFormat, {{QStringLiteral("manifest.json"),
                              manifestBytes(storage::ConfigurationStore::currentSchemaVersion(),
                                            "some-other-format")},
                             {QStringLiteral("config.json"), configurationBytes(configuration)}});
    require(!storage::ConfigurationArchive::read(foreignFormat).isValid(),
            "an archive with a foreign format marker must be rejected");

    const QString futureFormat = temporary.filePath(QStringLiteral("future-format.zip"));
    writeZip(futureFormat, {{QStringLiteral("manifest.json"),
                             manifestBytes(storage::ConfigurationStore::currentSchemaVersion(),
                                           "snow-shot-configuration", 2)},
                            {QStringLiteral("config.json"), configurationBytes(configuration)}});
    require(!storage::ConfigurationArchive::read(futureFormat).isValid(),
            "an archive with a newer archive format must be rejected");

    const QString fractionalFormat = temporary.filePath(QStringLiteral("fractional-format.zip"));
    writeZip(fractionalFormat,
             {{QStringLiteral("manifest.json"),
               QJsonDocument(QJsonObject{{QStringLiteral("format"),
                                          QStringLiteral("snow-shot-configuration")},
                                         {QStringLiteral("format_version"), 1.5},
                                         {QStringLiteral("schema_version"),
                                          storage::ConfigurationStore::currentSchemaVersion()}})
                   .toJson(QJsonDocument::Compact)},
              {QStringLiteral("config.json"), configurationBytes(configuration)}});
    require(!storage::ConfigurationArchive::read(fractionalFormat).isValid(),
            "a non-integer archive format version must be rejected");

    const QString missingFormat = temporary.filePath(QStringLiteral("missing-format.zip"));
    writeZip(missingFormat,
             {{QStringLiteral("manifest.json"),
               QJsonDocument(QJsonObject{{QStringLiteral("format"),
                                          QStringLiteral("snow-shot-configuration")},
                                         {QStringLiteral("schema_version"),
                                          storage::ConfigurationStore::currentSchemaVersion()}})
                   .toJson(QJsonDocument::Compact)},
              {QStringLiteral("config.json"), configurationBytes(configuration)}});
    require(!storage::ConfigurationArchive::read(missingFormat).isValid(),
            "a manifest without a format version must be rejected");

    const QString futureSchema = temporary.filePath(QStringLiteral("future-schema.zip"));
    writeZip(futureSchema,
             {{QStringLiteral("manifest.json"),
               manifestBytes(storage::ConfigurationStore::currentSchemaVersion() + 1)},
              {QStringLiteral("config.json"), configurationBytes(configuration)}});
    require(!storage::ConfigurationArchive::read(futureSchema).isValid(),
            "an archive from a newer application version must be rejected");

    const QString invalidJson = temporary.filePath(QStringLiteral("invalid-json.zip"));
    writeZip(invalidJson, {{QStringLiteral("manifest.json"),
                            manifestBytes(storage::ConfigurationStore::currentSchemaVersion())},
                           {QStringLiteral("config.json"), QByteArray("{ not json")}});
    require(!storage::ConfigurationArchive::read(invalidJson).isValid(),
            "malformed configuration JSON must be rejected");

    const QString unknownKeys = temporary.filePath(QStringLiteral("unknown-keys.zip"));
    writeZip(unknownKeys,
             {{QStringLiteral("manifest.json"),
               manifestBytes(storage::ConfigurationStore::currentSchemaVersion())},
              {QStringLiteral("config.json"),
               configurationBytes(QJsonObject{{QStringLiteral("not/a_key"), 1},
                                              {QStringLiteral("also/unknown"), true}})}});
    require(!storage::ConfigurationArchive::read(unknownKeys).isValid(),
            "an archive without any compatible settings must be rejected");

    const auto legacyMode = QStringLiteral("system/context_menu_mode");
    const auto legacyAnnotation = QStringLiteral("system/annotation_mode_when_opening_for_editing");
    const auto legacyShortcut = QStringLiteral("context_menu_shortcuts/edit_with_snow_shot");
    const auto menuOptions = QStringLiteral("system/context_menu_options");
    const auto readLegacy = [&](const QJsonObject& values) {
        writeZip(unknownKeys, {{QStringLiteral("manifest.json"), manifestBytes(11)},
                               {QStringLiteral("config.json"), configurationBytes(values)}});
        return storage::ConfigurationArchive::read(unknownKeys);
    };
    for (const auto& invalid :
         {QJsonObject{{QStringLiteral("not/a_key"), 1}}, QJsonObject{{legacyMode, 42}},
          QJsonObject{{legacyAnnotation, QStringLiteral("false")}},
          QJsonObject{{legacyShortcut, QJsonArray{QStringLiteral("Ctrl+E")}}}})
        require(!readLegacy(invalid).isValid(),
                "an inferred menu default cannot make invalid legacy settings importable");
    const auto validShortcut = readLegacy({{legacyShortcut, QJsonArray{QStringLiteral("E")}}});
    require(validShortcut.isValid() && !validShortcut.explicitlyImported.contains(menuOptions) &&
                validShortcut.explicitlyImported.contains(
                    QStringLiteral("context_menu_shortcuts/pin_to_screen_and_annotate")),
            "a valid legacy shortcut remains importable on its own");
    const auto mixed =
        readLegacy({{legacyMode, 42},
                    {legacyAnnotation, QStringLiteral("false")},
                    {QStringLiteral("interface/theme_mode"), QStringLiteral("dark")}});
    require(
        mixed.isValid() && !mixed.explicitlyImported.contains(menuOptions),
        "invalid legacy menu fields cannot publish inferred options during a compatible import");

    const QString oversized = temporary.filePath(QStringLiteral("oversized.zip"));
    writeZip(oversized, {{QStringLiteral("manifest.json"),
                          manifestBytes(storage::ConfigurationStore::currentSchemaVersion())},
                         {QStringLiteral("config.json"), QByteArray(9 * 1024 * 1024, ' ')}});
    require(!storage::ConfigurationArchive::read(oversized).isValid(),
            "an oversized configuration entry must be rejected");

    QMap<QString, QByteArray> manyEntries;
    manyEntries.insert(QStringLiteral("manifest.json"),
                       manifestBytes(storage::ConfigurationStore::currentSchemaVersion()));
    for (int index = 0; index < 20; ++index) {
        manyEntries.insert(QStringLiteral("extra-%1.bin").arg(index), QByteArray("x"));
    }
    const QString tooManyEntries = temporary.filePath(QStringLiteral("too-many-entries.zip"));
    writeZip(tooManyEntries, manyEntries);
    require(!storage::ConfigurationArchive::read(tooManyEntries).isValid(),
            "archives with unexpected entries must be rejected");
}

void writeRejectsUnwritableTargets(const QTemporaryDir& temporary) {
    const QString blocker = temporary.filePath(QStringLiteral("blocker"));
    {
        QFile file(blocker);
        require(file.open(QIODevice::WriteOnly), "blocker fixture could not be written");
    }
    const QString nested = QDir(blocker).filePath(QStringLiteral("nested/export.zip"));
    require(!storage::ConfigurationArchive::write(nested, {}, 1).isEmpty(),
            "writing under a regular file must fail");
    require(!storage::ConfigurationArchive::write(QString(), {}, 1).isEmpty(),
            "writing without a target path must fail");

    const QString directoryTarget = temporary.filePath(QStringLiteral("directory.zip"));
    require(QDir().mkpath(directoryTarget), "a directory target must be available");
    require(!storage::ConfigurationArchive::write(directoryTarget, {}, 1).isEmpty(),
            "publishing an archive over a directory must fail");
    require(QFileInfo(directoryTarget).isDir(), "failed publication must preserve the directory");
    require(QDir(temporary.path())
                .entryList({QStringLiteral("*.part")}, QDir::Files | QDir::Hidden)
                .isEmpty(),
            "failed publication must remove temporary archives");
}

void unicodePathRoundTrip(const QString& name) {
    QTemporaryDir unicodeDirectory(QDir::tempPath() + QStringLiteral("/snow-%1-XXXXXX").arg(name));
    require(unicodeDirectory.isValid(), "a unicode temporary directory must be available");
    const QJsonObject configuration = sampleConfiguration();
    QMap<QString, QJsonValue> values;
    for (auto it = configuration.begin(); it != configuration.end(); ++it) {
        values.insert(it.key(), it.value());
    }

    const QString path = QDir(unicodeDirectory.path()).filePath(name + QStringLiteral(".zip"));
    require(storage::ConfigurationArchive::write(
                path, values, storage::ConfigurationStore::currentSchemaVersion())
                .isEmpty(),
            "writing a configuration archive under a unicode path must succeed");
    require(QFileInfo::exists(path), "the archive must exist at the exact requested Unicode path");
    const storage::ConfigurationArchiveReadResult read = storage::ConfigurationArchive::read(path);
    require(read.isValid(), "reading a configuration archive from a unicode path must succeed");
    require(read.schemaVersion == storage::ConfigurationStore::currentSchemaVersion(),
            "unicode-path archives must preserve the schema version");
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        if (it.key() == QStringLiteral("storage/schema_version")) {
            continue;
        }
        require(read.values.value(it.key()) == it.value(),
                "unicode-path archives must preserve values");
    }
}

void unicodePathsRoundTrip() {
    // Test both ANSI-representable characters whose bytes differ from UTF-8 and
    // characters outside legacy code pages, in both directory and archive names.
    unicodePathRoundTrip(QStringLiteral("caf\u00e9"));
    unicodePathRoundTrip(QStringLiteral("配置归档-\U0001F9CA"));
    unicodePathRoundTrip(QStringLiteral("cafe\u0301"));
}

void applySnapshotReplacesConfiguration(const QTemporaryDir& temporary) {
    const QString file = temporary.filePath(QStringLiteral("snapshot-config.json"));
    storage::ConfigurationStore store(file, true, true);
    require(store.isWritable(), "a writable store must accept snapshots");

    QString archivedKey;
    QJsonValue archivedValue;
    QString revertedKey;
    QJsonValue revertedValue;
    for (const storage::ConfigurationSchemaEntry& entry : storage::ConfigurationSchema::entries()) {
        if (entry.key == QStringLiteral("storage/schema_version") ||
            entry.valueKind != storage::ConfigurationValueKind::Boolean) {
            continue;
        }
        const QJsonValue flipped = !entry.defaultValue.toBool();
        if (archivedKey.isEmpty()) {
            archivedKey = entry.key;
            archivedValue = flipped;
        } else {
            revertedKey = entry.key;
            revertedValue = flipped;
            break;
        }
    }
    require(!archivedKey.isEmpty() && !revertedKey.isEmpty(),
            "the schema must expose at least two boolean settings");
    require(store.setValue(archivedKey, archivedValue) &&
                store.setValue(revertedKey, revertedValue),
            "seeding the store must succeed");

    QStringList changedKeys;
    QObject::connect(
        &store, &storage::ConfigurationStore::valueChanged,
        [&changedKeys](const QString& key, const QJsonValue&) { changedKeys.push_back(key); });

    require(store.applySnapshot({{archivedKey, archivedValue}}),
            "applying a snapshot must succeed");
    require(store.value(archivedKey) == archivedValue, "snapshot values must be applied");
    require(store.value(revertedKey) == storage::ConfigurationSchema::defaultValue(revertedKey),
            "keys absent from the snapshot must revert to schema defaults");
    require(changedKeys == QStringList{revertedKey},
            "only settings that actually differ must announce changes");

    require(store.applySnapshot({{archivedKey, QStringLiteral("not a boolean")}}),
            "invalid snapshot values must be tolerated");
    require(store.value(archivedKey) == storage::ConfigurationSchema::defaultValue(archivedKey),
            "invalid snapshot values must revert to schema defaults");

    require(store.applySnapshot(
                {{QStringLiteral("not/a_key"), 1}, {QStringLiteral("storage/schema_version"), 99}}),
            "unknown snapshot keys must be ignored");
    require(store.value(QStringLiteral("storage/schema_version")).toInt() ==
                storage::ConfigurationStore::currentSchemaVersion(),
            "the store-managed schema version must be preserved");

    require(!store.applySnapshot({{archivedKey, archivedValue}},
                                 storage::ConfigurationSchema::currentVersion() + 1),
            "snapshots from a newer schema must be rejected");
    require(store.value(archivedKey) == storage::ConfigurationSchema::defaultValue(archivedKey),
            "rejecting a future schema must leave the current configuration unchanged");

    require(store.setValue(archivedKey, archivedValue) &&
                store.setValue(revertedKey, revertedValue),
            "reseeding after a future-schema rejection must succeed");
    require(store.applySnapshot({{archivedKey, archivedValue}}, 1),
            "older schema snapshots must be accepted");
    require(store.value(archivedKey) == archivedValue, "older snapshots must apply carried values");
    require(store.value(revertedKey) == storage::ConfigurationSchema::defaultValue(revertedKey),
            "older snapshots must restore unspecified keys");
    require(store.value(QStringLiteral("storage/schema_version")).toInt() ==
                storage::ConfigurationStore::currentSchemaVersion(),
            "older snapshots must upgrade to the current schema version");

    require(store.flushNow().success, "flushing an applied snapshot must succeed");
    storage::ConfigurationStore reloaded(file, true, true);
    require(reloaded.value(archivedKey) == archivedValue &&
                reloaded.value(revertedKey) ==
                    storage::ConfigurationSchema::defaultValue(revertedKey) &&
                reloaded.value(QStringLiteral("storage/schema_version")).toInt() ==
                    storage::ConfigurationStore::currentSchemaVersion(),
            "applied snapshots must persist across reloads");

    storage::ConfigurationStore readOnly(
        temporary.filePath(QStringLiteral("snapshot-read-only.json")), true, false);
    require(!readOnly.applySnapshot({{archivedKey, archivedValue}}),
            "read-only stores must reject snapshots");
}

void pinnedShortcutDefaultsRespectExclusiveContexts(const QTemporaryDir& temporary) {
    const QString drawingKey = QStringLiteral("pin_to_screen_shortcuts/drawing_mode");
    const QString playbackKey = QStringLiteral("pin_to_screen_shortcuts/toggle_playback");
    const auto space = storage::ConfigurationSchema::defaultValue(drawingKey);
    require(!space.toArray().isEmpty() &&
                storage::ConfigurationSchema::defaultValue(playbackKey) == space,
            "static drawing and animation playback must share their contextual default");
    struct Case {
        QMap<QString, QJsonValue> values;
        bool drawing = true;
        bool playback = true;
    };
    const QList<Case> cases{
        {{}, true, true},
        {{{drawingKey, space}}, true, true},
        {{{playbackKey, space}}, true, true},
        {{{QStringLiteral("pin_to_screen_shortcuts/resize_window"), space}}, true, true},
        {{{QStringLiteral("pin_to_screen_shortcuts/next_frame"), space}}, true, false},
        {{{QStringLiteral("screenshot_shortcuts/print"), space}}, false, false},
        {{{QStringLiteral("screenshot_shortcuts/quick_save"), space}}, false, false},
        {{{QStringLiteral("pin_to_screen_shortcuts/print"), space}}, true, true},
    };
    for (qsizetype index = 0; index < cases.size(); ++index) {
        const auto& testCase = cases.at(index);
        storage::ConfigurationStore store(
            temporary.filePath(QStringLiteral("pinned-shortcut-snapshot-%1.json").arg(index)), true,
            true, 60000);
        require(store.applySnapshot(testCase.values) &&
                    store.value(drawingKey) == (testCase.drawing ? space : QJsonArray{}) &&
                    store.value(playbackKey) == (testCase.playback ? space : QJsonArray{}),
                "snapshot defaults must preserve exclusive contexts and yield to real conflicts");
    }

    auto document = storage::ConfigurationSchema::completeDefaultDocument();
    auto pinned = document.value(QStringLiteral("pin_to_screen_shortcuts")).toObject();
    pinned.remove(QStringLiteral("toggle_playback"));
    document.insert(QStringLiteral("pin_to_screen_shortcuts"), pinned);
    const QString path = temporary.filePath(QStringLiteral("pinned-playback-upgrade.json"));
    QFile file(path);
    require(file.open(QIODevice::WriteOnly), "open the legacy pinned shortcut fixture");
    const auto bytes = QJsonDocument(document).toJson();
    require(file.write(bytes) == bytes.size(), "write the legacy pinned shortcut fixture");
    file.close();
    {
        storage::ConfigurationStore upgraded(path, true, true, 60000);
        require(upgraded.value(drawingKey) == space && upgraded.value(playbackKey) == space &&
                    upgraded.flushNow().success,
                "adding animation shortcuts must preserve Space in the existing drawing context");
    }
    storage::ConfigurationStore reloaded(path, true, true, 60000);
    require(reloaded.value(drawingKey) == space && reloaded.value(playbackKey) == space &&
                !reloaded.isDirty(),
            "contextual shortcut migration must remain stable after reload");
}

void selectionAspectRatioArchivesPreservePreferences(const QTemporaryDir& temporary) {
    const QString ratioKey = QStringLiteral("screenshot_selection/aspect_ratio");
    const QString lockKey = QStringLiteral("screenshot_selection/lock_aspect_ratio");
    const QString archivePath = temporary.filePath(QStringLiteral("aspect-ratio.zip"));
    const QString configurationPath =
        temporary.filePath(QStringLiteral("aspect-ratio-import.json"));
    const QMap<QString, QJsonValue> preferences{{ratioKey, QStringLiteral("16:10")},
                                                {lockKey, true}};
    require(storage::ConfigurationArchive::write(
                archivePath, preferences, storage::ConfigurationStore::currentSchemaVersion())
                .isEmpty(),
            "aspect ratio preferences must export successfully");
    const auto imported = storage::ConfigurationArchive::read(archivePath);
    require(imported.isValid() && imported.values == preferences,
            "a nondefault aspect ratio and lock must round trip through configuration archives");
    storage::ConfigurationStore store(configurationPath, true, true, 60000);
    require(store.applySnapshot(imported.values, imported.schemaVersion) &&
                store.value(ratioKey) == QStringLiteral("16:10") && store.value(lockKey).toBool(),
            "importing a ratio archive must apply both preferences");
    require(
        store.applySnapshot({{lockKey, true}}, 1) &&
            store.value(ratioKey) == QStringLiteral("free") && store.value(lockKey).toBool(),
        "legacy archives must retain custom aspect locking while defaulting the preset to Free");
    require(store.applySnapshot({{ratioKey, QStringLiteral("21:9")}, {lockKey, true}}) &&
                store.value(ratioKey) == QStringLiteral("free") && store.value(lockKey).toBool(),
            "invalid archived presets must reset to Free without discarding a valid lock");
    require(store.applySnapshot({}) && store.value(ratioKey) == QStringLiteral("free") &&
                !store.value(lockKey).toBool(),
            "archives omitting selection preferences must restore both defaults");
}
} // namespace

void mcpCredentialRedactionAndRevision(const QTemporaryDir& temporary) {
    const QString key = QStringLiteral("api_configuration/custom_models");
    const snow_shot::CustomAiModelConfiguration model{
        QStringLiteral("11111111-1111-4111-8111-111111111111"),
        QStringLiteral("Example"),
        QStringLiteral("https://example.invalid/v1"),
        QStringLiteral("private-test-secret"),
        QStringLiteral("model"),
        false,
        false,
        4,
        QStringLiteral("doubao")};
    const QMap<QString, QJsonValue> original{{key, snow_shot::customAiModelsToJson({model})}};
    const auto path = temporary.filePath(QStringLiteral("mcp-redacted.zip"));
    require(storage::ConfigurationArchive::write(
                path, original, storage::ConfigurationStore::currentSchemaVersion(), true)
                .isEmpty(),
            "MCP archive export must succeed with redacted credentials");
    auto imported = storage::ConfigurationArchive::read(path);
    require(imported.isValid() && imported.redactedCredentialIds.contains(model.id),
            "redacted archives identify omitted credentials");
    require(snow_shot::customAiModelsFromJson(imported.values.value(key)).first().provider ==
                model.provider,
            "redacted archives retain the custom model provider");
    require(snow_shot::customAiModelsFromJson(imported.values.value(key)).first().apiKey.isEmpty(),
            "an MCP archive must not contain the stored credential");
    imported.preserveOmittedCredentials(original);
    require(snow_shot::customAiModelsFromJson(imported.values.value(key)).first().apiKey ==
                model.apiKey,
            "redacted import must preserve matching existing credentials");
    auto unrelated = model;
    unrelated.baseUrl = QStringLiteral("https://other.invalid/v1");
    imported = storage::ConfigurationArchive::read(path);
    imported.preserveOmittedCredentials({{key, snow_shot::customAiModelsToJson({unrelated})}});
    require(snow_shot::customAiModelsFromJson(imported.values.value(key)).first().apiKey.isEmpty(),
            "redacted imports must not copy credentials to a different provider URL");

    storage::ConfigurationStore store(temporary.filePath(QStringLiteral("mcp-cas.json")), true,
                                      true);
    const auto revision = store.revision();
    bool conflict = true;
    require(store.mutateIfRevision(
                revision, [&] { return store.setValue(QStringLiteral("mcp/enabled"), true); },
                &conflict) &&
                !conflict,
            "revision transaction permits nested runtime backend writes");
    require(store.revision() > revision, "semantic configuration writes advance the revision");
    bool called = false;
    require(!store.mutateIfRevision(
                revision,
                [&] {
                    called = true;
                    return true;
                },
                &conflict) &&
                conflict && !called,
            "stale revisions must reject before any runtime side effect");
    const auto current = store.revision();
    require(store.mutateIfRevision(
                current, [&] { return store.setValue(QStringLiteral("mcp/enabled"), true); }) &&
                store.revision() == current,
            "no-op writes preserve revision");
}

void smartSelectionArchivesMigrateAndRoundTrip(const QTemporaryDir& temporary) {
    const QString key = QStringLiteral("screenshot_selection/smart_selection");
    const QString targetKey = QStringLiteral("screenshot_selection/selection_target");
    const QString archive = temporary.filePath(QStringLiteral("smart-selection.zip"));
    for (const auto& value :
         {QJsonValue(false), QJsonValue(true), QJsonValue(QStringLiteral("disabled")),
          QJsonValue(QStringLiteral("window_sub_element"))}) {
        const QString expected = value.isBool() ? QStringLiteral("window") : value.toString();
        require(storage::ConfigurationArchive::write(
                    archive, {{key, value}, {targetKey, QStringLiteral("window")}},
                    storage::ConfigurationSchema::currentVersion())
                    .isEmpty(),
                "write smart-selection archive");
        const auto exported = storage::ConfigurationArchive::read(archive);
        require(exported.isValid() && exported.values.value(key) == expected &&
                    !exported.values.contains(targetKey),
                "exports must consolidate the smart-selection preference");
        // Construct the old wire document directly so reader migration is exercised too.
        writeZip(archive,
                 {{QStringLiteral("manifest.json"),
                   manifestBytes(storage::ConfigurationSchema::currentVersion())},
                  {QStringLiteral("config.json"),
                   configurationBytes({{key, value}, {targetKey, QStringLiteral("window")}})}});
        const auto imported = storage::ConfigurationArchive::read(archive);
        require(imported.isValid() && imported.values.value(key) == expected &&
                    !imported.values.contains(targetKey),
                "archives must migrate booleans and preserve new modes");
        storage::ConfigurationStore store(
            temporary.filePath(QStringLiteral("smart-selection.json")), true, true, 60000);
        require(store.applySnapshot(imported.values, imported.schemaVersion) &&
                    store.value(key) == expected,
                "import must apply the migrated smart selection mode");
    }
}

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("SnowShotTests"));
    QCoreApplication::setApplicationName(QStringLiteral("configuration-archive-tests"));

    require(storage::ConfigurationStore::currentSchemaVersion() >= 1,
            "the current schema version must be positive");

    QTemporaryDir temporary;
    require(temporary.isValid(), "temporary directory unavailable");
    if (application.arguments().contains(QStringLiteral("--auto-save-after-execution-only"))) {
        autoSaveAfterExecutionArchivesMigrateAndRoundTrip(temporary);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--selection-aspect-ratio-only"))) {
        selectionAspectRatioArchivesPreservePreferences(temporary);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--recognition-models-only"))) {
        recognitionModelPreferencesSurviveRestart(temporary);
        legacyRecognitionModelPreferencesMigrateOnce(temporary);
        return 0;
    }
    smartSelectionArchivesMigrateAndRoundTrip(temporary);
    roundTripPreservesValuesAndSchemaVersion(temporary);
    exportsOmitLocalDirectories(temporary);
    specificAppsStayOnThisDevice(temporary);
    importsPreserveOmittedDirectories(temporary);
    autoSaveAfterExecutionArchivesMigrateAndRoundTrip(temporary);
    pinnedOcrShortcutArchiveMigrates(temporary);
    sparseArchivePreservesShortcutsThatDependOnDefaults(temporary);
    sharedShortcutArchiveMigrates(temporary);
    readRejectsInvalidArchives(temporary);
    writeRejectsUnwritableTargets(temporary);
    unicodePathsRoundTrip();
    applySnapshotReplacesConfiguration(temporary);
    pinnedShortcutDefaultsRespectExclusiveContexts(temporary);
    selectionAspectRatioArchivesPreservePreferences(temporary);
    recognitionModelPreferencesSurviveRestart(temporary);
    legacyRecognitionModelPreferencesMigrateOnce(temporary);
    mcpCredentialRedactionAndRevision(temporary);
    return 0;
}
