#include "snow_shot/presentation/settings/settingssearchindex.h"

#include "snow_shot/presentation/languagemanager.h"

#include <QCoreApplication>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

namespace snow_shot::presentation::settings {
namespace {
constexpr const char* PAGES_SOURCE = QT_TRANSLATE_NOOP("SettingsCatalog", "Pages");

QString normalized(QString value) {
    static const QRegularExpression whitespace(QStringLiteral("\\s+"));
    value = value.normalized(QString::NormalizationForm_KC).toCaseFolded().trimmed();
    value.replace(whitespace, QStringLiteral(" "));
    return value;
}

int fieldScore(const QString& token, const QString& field, int exact, int prefix, int contains) {
    const qsizetype position = field.indexOf(token);
    if (position < 0)
        return 0;
    if (position > 0)
        return contains;
    return field.size() == token.size() ? exact : prefix;
}

QStringList normalizedList(const QStringList& values) {
    QStringList result;
    result.reserve(values.size());
    for (const QString& value : values) {
        result.push_back(normalized(value));
    }
    return result;
}

QStringList translatedAliases(const QVector<TranslatableText>& aliases) {
    QStringList result;
    result.reserve(aliases.size());
    for (const TranslatableText& alias : aliases) {
        if (alias.isValid()) {
            result.push_back(alias.translated());
        }
    }
    return result;
}

SettingsSearchEntry pageEntry(const SettingsPageDefinition& page, const QString& category) {
    return {
        QStringLiteral("page:%1").arg(page.id),
        SettingsSearchNodeKind::Page,
        {page.id, {}, {}},
        page.title.translated(),
        page.description.translated(),
        category,
        translatedAliases(page.aliases),
        {},
    };
}

QStringList selectOptionLabels(const SettingsSelectDefinition& select) {
    QStringList result;
    result.reserve(select.options.size());
    for (const SettingsOptionDefinition& option : select.options) {
        result.push_back(option.label.translated());
    }
    if (select.source == SettingsSelectSource::LanguageCatalog) {
        for (const LanguageCatalog& catalog : LanguageManager::instance().availableLanguages()) {
            result.push_back(catalog.nativeName);
        }
    }
    return result;
}

QStringList radioOptionLabels(const SettingsRadioDefinition& radio) {
    QStringList result;
    result.reserve(radio.options.size());
    for (const SettingsRadioOptionDefinition& option : radio.options) {
        result.push_back(option.label.translated());
    }
    return result;
}

QString itemTitle(const SettingsItemDefinition& item,
                  const SettingsSearchRuntimeValues& runtimeValues) {
    QString title = item.title.translated();
    const auto* shortcut = std::get_if<SettingsShortcutActionDefinition>(&item.payload);
    if (shortcut != nullptr &&
        shortcut->adjustment == SettingsShortcutAdjustment::ScreenshotDelaySeconds) {
        title = title.arg(runtimeValues.screenshotDelaySeconds);
    }
    return title;
}
} // namespace

int SettingsSearchIndex::NormalizedFields::scoreToken(const QString& token) const {
    // A title match outranks every other field. Aliases and options compete
    // with each other, and even their weakest match is worth as much as a path.
    if (const int match = fieldScore(token, title, 1000, 800, 600))
        return match;

    int best = 0;
    for (const QString& alias : aliases)
        best = std::max(best, fieldScore(token, alias, 550, 500, 450));
    for (const QString& label : optionLabels)
        best = std::max(best, fieldScore(token, label, 500, 450, 400));
    if (best > 0)
        return best;

    if (const int match = fieldScore(token, path, 400, 350, 300))
        return match;
    return fieldScore(token, description, 150, 125, 100);
}

int SettingsSearchIndex::NormalizedFields::score(const QStringList& tokens,
                                                 const QString& query) const {
    int total = title == query ? 2000 : 0;
    for (const QString& token : tokens) {
        const int best = scoreToken(token);
        if (best == 0) {
            return -1;
        }
        total += best;
    }
    return total;
}

QVector<SettingsSearchEntry> SettingsSearchIndex::pageEntries(const SettingsRegistry& registry) {
    QVector<SettingsSearchEntry> entries;
    entries.reserve(registry.pages().size());
    const QString pages = QCoreApplication::translate("SettingsCatalog", PAGES_SOURCE);
    for (const auto& page : registry.pages())
        entries.push_back(pageEntry(page, pages));
    return entries;
}

SettingsSearchIndex::SettingsSearchIndex(const SettingsRegistry& registry,
                                         SettingsSearchRuntimeValues runtimeValues) {
    const QString pages = QCoreApplication::translate("SettingsCatalog", PAGES_SOURCE);
    for (const SettingsPageDefinition& page : registry.pages()) {
        m_entries.push_back(pageEntry(page, pages));
        const QString pageTitle = m_entries.constLast().title;

        for (const SettingsSectionDefinition& section : page.sections) {
            const QString sectionTitle = section.title.translated();
            m_entries.push_back({
                QStringLiteral("section:%1/%2").arg(page.id, section.id),
                SettingsSearchNodeKind::Section,
                {page.id, section.id, {}},
                sectionTitle,
                section.searchDescription.translated(),
                pageTitle,
                {},
                {},
            });

            const QString itemPath = QStringLiteral("%1 / %2").arg(pageTitle, sectionTitle);
            for (const SettingsItemDefinition& item : section.items) {
                QStringList optionLabels;
                if (const auto* select = std::get_if<SettingsSelectDefinition>(&item.payload)) {
                    optionLabels = selectOptionLabels(*select);
                } else if (const auto* radio =
                               std::get_if<SettingsRadioDefinition>(&item.payload)) {
                    optionLabels = radioOptionLabels(*radio);
                }
                m_entries.push_back({
                    QStringLiteral("item:%1").arg(item.id),
                    SettingsSearchNodeKind::Item,
                    {page.id, section.id, item.id},
                    itemTitle(item, runtimeValues),
                    item.description.translated(),
                    itemPath,
                    translatedAliases(item.aliases),
                    optionLabels,
                });
            }
        }
    }
    m_normalizedEntries.reserve(m_entries.size());
    for (const SettingsSearchEntry& entry : std::as_const(m_entries)) {
        m_normalizedEntries.push_back({
            normalized(entry.title),
            normalized(entry.description),
            normalized(entry.path),
            normalizedList(entry.aliases),
            normalizedList(entry.optionLabels),
        });
    }
}

const QVector<SettingsSearchEntry>& SettingsSearchIndex::entries() const {
    return m_entries;
}

QVector<SettingsSearchEntry> SettingsSearchIndex::search(const QString& query) const {
    const QString normalizedQuery = normalized(query);
    const QStringList queryTokens = normalizedQuery.split(u' ', Qt::SkipEmptyParts);
    if (queryTokens.isEmpty()) {
        return m_entries;
    }

    struct Match {
        qsizetype index;
        int score;
        SettingsSearchNodeKind kind;
    };
    // Score the small catalog directly, including short and interior matches.
    // Sort only references to matches and copy each result once.
    QVector<Match> matches;
    for (qsizetype index = 0; index < m_normalizedEntries.size(); ++index) {
        const int score = m_normalizedEntries.at(index).score(queryTokens, normalizedQuery);
        if (score >= 0)
            matches.push_back({index, score, m_entries.at(index).kind});
    }
    std::sort(matches.begin(), matches.end(), [](const Match& a, const Match& b) {
        if (a.score != b.score)
            return a.score > b.score;
        // Prefer the more specific destination, then preserve catalog order.
        if (a.kind != b.kind)
            return a.kind > b.kind;
        return a.index < b.index;
    });

    QVector<SettingsSearchEntry> result;
    result.reserve(matches.size());
    for (const Match& match : std::as_const(matches))
        result.push_back(m_entries.at(match.index));
    return result;
}

} // namespace snow_shot::presentation::settings
