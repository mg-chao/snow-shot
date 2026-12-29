#ifndef SNOW_SHOT_PRESENTATION_SETTINGS_SETTINGSSEARCHINDEX_H
#define SNOW_SHOT_PRESENTATION_SETTINGS_SETTINGSSEARCHINDEX_H

#include "snow_shot/presentation/settings/settingsregistry.h"

#include <QString>
#include <QStringList>
#include <QVector>

namespace snow_shot::presentation::settings {

enum class SettingsSearchNodeKind {
    Page,
    Section,
    Item,
};

struct SettingsSearchEntry {
    QString id;
    SettingsSearchNodeKind kind = SettingsSearchNodeKind::Item;
    SettingsLocation location;
    QString title;
    QString description;
    QString path;
    QStringList aliases;
    QStringList optionLabels;
};

struct SettingsSearchRuntimeValues {
    int screenshotDelaySeconds = 3;
};

// A snapshot of one catalog, locale and set of runtime labels.
class SettingsSearchIndex final {
  public:
    explicit SettingsSearchIndex(const SettingsRegistry& registry,
                                 SettingsSearchRuntimeValues runtimeValues = {});

    [[nodiscard]] static QVector<SettingsSearchEntry> pageEntries(const SettingsRegistry& registry);
    [[nodiscard]] const QVector<SettingsSearchEntry>& entries() const;
    [[nodiscard]] QVector<SettingsSearchEntry> search(const QString& query) const;

  private:
    struct NormalizedFields {
        QString title;
        QString description;
        QString path;
        QStringList aliases;
        QStringList optionLabels;

        [[nodiscard]] int scoreToken(const QString& token) const;
        [[nodiscard]] int score(const QStringList& tokens, const QString& query) const;
    };

    QVector<SettingsSearchEntry> m_entries;
    QVector<NormalizedFields> m_normalizedEntries;
};

} // namespace snow_shot::presentation::settings

#endif // SNOW_SHOT_PRESENTATION_SETTINGS_SETTINGSSEARCHINDEX_H
