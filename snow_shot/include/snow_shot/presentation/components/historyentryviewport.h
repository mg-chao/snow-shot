#pragma once

#include "snow_shot/presentation/components/historyentrylayout.h"

#include <QHash>
#include <QWidget>

#include <functional>

class QScrollArea;
class QSpacerItem;
class QVBoxLayout;

namespace snow_shot::presentation::components {

class HistoryEntryViewport final : public QObject {
  public:
    // Return the retained widget, or a new widget parented to the host. The viewport
    // retires replaced widgets and widgets leaving the visible range.
    using BindEntry = std::function<QWidget*(int index, QWidget* retained)>;

    HistoryEntryViewport(QScrollArea* area, QWidget* host, QVBoxLayout* layout,
                         std::function<void()> rebuild, QObject* parent);
    void setEmptyState(QWidget* icon, QWidget* title, QWidget* description);
    void clear() {
        updateEntries({}, {}, false);
    }
    void updateEntries(const QVector<QString>& ids, const BindEntry& bind, bool updateRetained,
                       const QVector<qreal>& gridRatios = {});
    void invalidateGridLayout();
    void resetScroll();

    [[nodiscard]] const QHash<QString, QWidget*>& widgets() const {
        return m_widgets;
    }
    [[nodiscard]] QString idForControl(QWidget* control) const;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    [[nodiscard]] int listRowHeight() const;
    [[nodiscard]] QVector<int> wantedEntries() const;
    bool bindWidgets(const QVector<int>& wanted, const BindEntry& bind, bool updateRetained);
    void updateExtent();
    void queueUpdate();
    bool moveFocus(QWidget* current, bool forward);

    QScrollArea* m_area;
    QWidget* m_host;
    QVBoxLayout* m_layout;
    std::function<void()> m_rebuild;
    int m_spacing;
    QWidget* m_emptyIcon = nullptr;
    QWidget* m_emptyTitle = nullptr;
    QWidget* m_emptyDescription = nullptr;
    QSpacerItem* m_extent = nullptr;
    QVector<QString> m_ids;
    QHash<QString, QWidget*> m_widgets;
    QVector<int> m_visible;
    HistoryEntryLayout m_geometry;
    QVector<qreal> m_gridRatios;
    int m_width = 0;
    int m_rowHeight = 0;
    int m_forcedEntry = -1;
    bool m_gridLayoutInvalidated = false;
    bool m_queued = false;
};

} // namespace snow_shot::presentation::components
