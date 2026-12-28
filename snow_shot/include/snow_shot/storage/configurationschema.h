#ifndef SNOW_SHOT_STORAGE_CONFIGURATIONSCHEMA_H
#define SNOW_SHOT_STORAGE_CONFIGURATIONSCHEMA_H

#include "snow_shot/shortcuts/shortcutbinding.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include <optional>

namespace snow_shot::storage {
enum class ConfigurationValueKind {
    Boolean,
    Integer,
    String,
    StringList,
    ShortcutList,
    Structured,
};

struct ConfigurationIntegerRange {
    int minimum = 0;
    int maximum = 0;
    int step = 1;
};

struct ConfigurationSchemaEntry {
    QString key;
    QJsonValue defaultValue;
    ConfigurationValueKind valueKind = ConfigurationValueKind::Structured;
    std::optional<ConfigurationIntegerRange> integerRange = std::nullopt;
    QStringList allowedStringValues{};
    int maximumListItems = -1;
};

struct ConfigurationNormalization {
    QJsonValue value;
    bool valid = false;
    bool changed = false;
};

class ConfigurationSchema final {
  public:
    [[nodiscard]] static const QVector<ConfigurationSchemaEntry>& entries();
    [[nodiscard]] static const ConfigurationSchemaEntry* entry(const QString& key);
    [[nodiscard]] static bool contains(const QString& key);
    [[nodiscard]] static bool allowsModifierOnlyShift(const QString& key);
    [[nodiscard]] static shortcuts::ShortcutBindingList shortcutBindings(const QString& key,
                                                                         const QJsonValue& value,
                                                                         bool* valid = nullptr,
                                                                         bool* changed = nullptr);
    [[nodiscard]] static QJsonValue defaultValue(const QString& key);
    // File and archive restores reconcile legacy shortcut names after all assignments are known.
    enum class UnmappedShortcuts { Reject, PreserveForMigration };
    [[nodiscard]] static ConfigurationNormalization
    normalize(const QString& key, const QJsonValue& value,
              UnmappedShortcuts unmapped = UnmappedShortcuts::Reject);
    [[nodiscard]] static QMap<QString, QJsonValue>
    migrateLegacyValues(QMap<QString, QJsonValue> values, int version = 0,
                        const QString& defaultScope = QStringLiteral("image_files"),
                        QSet<QString>* explicitlyMigrated = nullptr);
    // Accepts a JSON number that is a finite integer in [1, INT_MAX].
    [[nodiscard]] static bool parseIntegerVersion(const QJsonValue& value, int* version);
    [[nodiscard]] static int currentVersion();
    [[nodiscard]] static QJsonObject completeDefaultDocument();
};
} // namespace snow_shot::storage

#endif // SNOW_SHOT_STORAGE_CONFIGURATIONSCHEMA_H
