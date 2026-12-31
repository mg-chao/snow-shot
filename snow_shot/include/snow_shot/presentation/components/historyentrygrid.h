#pragma once

#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "widgets/image.h"

#include <QCache>
#include <QObject>
#include <QSet>
#include <QSize>
#include <QString>
#include <QVector>

#include <functional>
#include <optional>

class QWidget;

namespace adqt::widgets {
class AdContextMenu;
class AdImageLoader;
} // namespace adqt::widgets

namespace snow_shot::presentation::components {
class HistoryEntryViewport;

class HistoryEntryGrid final : public QObject {
    Q_OBJECT

  public:
    struct Cover {
        adqt::widgets::AdImageItem image;
        QString timestamp;
        std::optional<quint64> revision;
        QSize estimatedSize = {};
        std::optional<bool> favorite = {};
    };

    using MenuFactory = std::function<adqt::widgets::AdContextMenu*(QWidget*, const QString&)>;
    using SelectionChanged = std::function<void(const QString&, bool)>;

    HistoryEntryGrid(QWidget* host, HistoryEntryViewport* viewport,
                     adqt::widgets::AdImageLoader* loader, QString namePrefix,
                     MenuFactory createMenu, SelectionChanged selectionChanged);

    void setPage(const QVector<QString>& ids, quint64 generation,
                 const std::function<Cover(int)>& coverAt);
    void updateVisibleEntries(const QSet<QString>& selected, bool updateRetained);
    void cancelPendingLoads();
    void applyTheme(const styles::ThemeColorScheme& scheme);
    void setSelection(const QSet<QString>& selected);
    [[nodiscard]] adqt::widgets::AdContextMenu* menu(const QString& id) const;

  signals:
    void imageDragRequested(QObject* gesture, const QString& recordId);
    void favoriteToggleRequested(const QString& recordId);

  private:
    void recordCoverSize(const QString& id, const QSize& size);

    QWidget* m_host;
    HistoryEntryViewport* m_viewport;
    adqt::widgets::AdImageLoader* m_loader;
    QString m_namePrefix;
    MenuFactory m_createMenu;
    SelectionChanged m_selectionChanged;
    struct MeasuredCover {
        QSize size;
        std::optional<quint64> revision;
        quint64 generation;
    };
    QVector<QString> m_ids;
    QVector<Cover> m_covers;
    QVector<qreal> m_ratios;
    quint64 m_generation = 0;
    QCache<QString, MeasuredCover> m_coverSizes{1024};
    styles::ThemeColorScheme m_scheme;
};

} // namespace snow_shot::presentation::components
