#include "snow_shot/presentation/components/historyentryviewport.h"

#include "snow_shot/presentation/components/historyentrycard.h"

#include <QApplication>
#include <QKeyEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QScopedValueRollback>

#include <algorithm>
#include <utility>

namespace snow_shot::presentation::components {
namespace {
bool containsFocus(QWidget* row, QWidget* focus) {
    return row && focus && (row == focus || row->isAncestorOf(focus));
}

QList<QWidget*> focusControls(QWidget* row) {
    QList<QWidget*> result;
    for (auto* child : row->findChildren<QWidget*>()) {
        if (child->isVisibleTo(row) && child->isEnabled() &&
            (child->focusPolicy() & Qt::TabFocus)) {
            result.push_back(child);
        }
    }
    return result;
}
} // namespace

HistoryEntryViewport::HistoryEntryViewport(QScrollArea* area, QWidget* host, QVBoxLayout* layout,
                                           std::function<void()> rebuild, QObject* parent)
    : QObject(parent), m_area(area), m_host(host), m_layout(layout), m_rebuild(std::move(rebuild)),
      m_spacing(std::max(0, layout->spacing())) {
    area->viewport()->installEventFilter(this);
    host->installEventFilter(this);
    connect(area->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] { queueUpdate(); });
    connect(qApp, &QApplication::focusChanged, this, [this] { queueUpdate(); });
}

void HistoryEntryViewport::setEmptyState(QWidget* icon, QWidget* title, QWidget* description) {
    m_emptyIcon = icon;
    m_emptyTitle = title;
    m_emptyDescription = description;
    updateExtent();
}

void HistoryEntryViewport::updateExtent() {
    const bool empty = m_ids.isEmpty();
    if (m_extent && !empty) {
        if (m_extent->sizeHint().height() != m_geometry.height()) {
            m_extent->changeSize(0, m_geometry.height(), QSizePolicy::Minimum, QSizePolicy::Fixed);
            m_layout->invalidate();
        }
        return;
    }
    if (empty && !m_extent && m_layout->count() > 0)
        return;
    while (auto* item = m_layout->takeAt(0))
        delete item;
    m_extent = nullptr;
    m_emptyIcon->setVisible(empty);
    m_emptyTitle->setVisible(empty);
    m_emptyDescription->setVisible(empty);
    m_layout->setSpacing(empty ? m_spacing : 0);
    if (empty) {
        m_layout->addSpacing(48);
        m_layout->addStretch(1);
        m_layout->addWidget(m_emptyIcon, 0, Qt::AlignHCenter);
        m_layout->addSpacing(18);
        m_layout->addWidget(m_emptyTitle);
        m_layout->addSpacing(8);
        m_layout->addWidget(m_emptyDescription);
        m_layout->addStretch(1);
        m_layout->addSpacing(48);
    } else {
        m_extent =
            new QSpacerItem(0, m_geometry.height(), QSizePolicy::Minimum, QSizePolicy::Fixed);
        m_layout->addSpacerItem(m_extent);
        m_layout->addStretch(1);
    }
}

int HistoryEntryViewport::listRowHeight() const {
    int height = HistoryEntryCard::minimumHeightForWidth(m_host->width());
    for (auto* widget : m_widgets) {
        if (widget->layout())
            height = std::max(height, widget->layout()->sizeHint().height());
    }
    return height;
}

QString HistoryEntryViewport::idForControl(QWidget* control) const {
    for (auto it = m_widgets.cbegin(); it != m_widgets.cend(); ++it)
        if (containsFocus(it.value(), control))
            return it.key();
    return {};
}

QVector<int> HistoryEntryViewport::wantedEntries() const {
    const int top = -m_host->mapTo(m_area->viewport(), QPoint()).y();
    const auto focusId = idForControl(QApplication::focusWidget());
    return m_geometry.visibleEntries(top, top + m_area->viewport()->height(),
                                     static_cast<int>(m_ids.indexOf(focusId)), m_forcedEntry);
}

bool HistoryEntryViewport::bindWidgets(const QVector<int>& wanted, const BindEntry& bind,
                                       bool updateRetained) {
    QHash<QString, QWidget*> next;
    bool created = false;
    for (int index : wanted) {
        const auto& id = m_ids[index];
        auto* retained = m_widgets.value(id);
        auto* widget = retained && !updateRetained ? retained : bind(index, retained);
        next.insert(id, widget);
        if (widget != retained) {
            for (auto* child : widget->findChildren<QWidget*>())
                child->installEventFilter(this);
            created = true;
        }
    }
    const auto previousWidgets = std::exchange(m_widgets, std::move(next));
    for (auto it = previousWidgets.cbegin(); it != previousWidgets.cend(); ++it) {
        if (m_widgets.value(it.key()) != it.value())
            delete it.value();
    }
    return created;
}

void HistoryEntryViewport::updateEntries(const QVector<QString>& ids, const BindEntry& bind,
                                         bool updateRetained, const QVector<qreal>& gridRatios) {
    const bool grid = !gridRatios.isEmpty();
    const bool wasGrid = !m_gridRatios.isEmpty();
    if (grid != wasGrid) {
        qDeleteAll(std::exchange(m_widgets, {}));
        m_visible.clear();
    }
    const int width = std::max(1, m_host->width());
    const int height = grid ? 0 : listRowHeight();
    const bool layoutChanged = width != m_width || height != m_rowHeight ||
                               ids.size() != m_ids.size() || gridRatios != m_gridRatios;
    const bool orderChanged = ids != m_ids;
    const int top = m_host->mapFrom(m_area->viewport(), QPoint()).y();
    const int anchor = layoutChanged && grid && wasGrid && !orderChanged && top >= 0
                           ? m_geometry.firstVisibleEntry(top)
                           : -1;
    const int anchorInset = anchor >= 0 ? top - m_geometry.entries[anchor].top() : 0;
    m_ids = ids;
    m_gridLayoutInvalidated = false;
    if (layoutChanged) {
        m_width = width;
        m_rowHeight = height;
        m_gridRatios = gridRatios;
        m_geometry =
            grid ? HistoryEntryLayout::grid(gridRatios, width, m_spacing)
                 : HistoryEntryLayout::list(static_cast<int>(ids.size()), width, height, m_spacing);
    }
    updateExtent();
    if (anchor >= 0) {
        const auto& bounds = m_geometry.entries[anchor];
        const int targetTop = bounds.top() + std::min(anchorInset, bounds.height() - 1);
        if (targetTop != top) {
            // Update the scroll range before restoring the anchor and choosing which tiles to bind.
            m_layout->activate();
            auto* content = m_area->widget();
            QEvent layoutRequest(QEvent::LayoutRequest);
            QApplication::sendEvent(content, &layoutRequest);
            m_area->verticalScrollBar()->setValue(m_host->mapTo(content, QPoint()).y() + targetTop);
        }
    }

    const auto wanted = wantedEntries();
    const bool created = bindWidgets(wanted, bind, updateRetained);
    const bool controlsChanged = created || orderChanged || wanted != m_visible;
    if (!grid && !ids.isEmpty()) {
        const int measured = listRowHeight();
        if (measured != m_rowHeight) {
            m_rowHeight = measured;
            m_geometry =
                HistoryEntryLayout::list(static_cast<int>(ids.size()), width, measured, m_spacing);
            updateExtent();
        }
    }
    QWidget* previous = nullptr;
    for (int index : wanted) {
        auto* widget = m_widgets.value(ids[index]);
        widget->setGeometry(m_geometry.entries[index]);
        widget->show();
        if (controlsChanged) {
            for (auto* control : focusControls(widget)) {
                if (previous)
                    QWidget::setTabOrder(previous, control);
                previous = control;
            }
        }
    }
    m_visible = wanted;
    queueUpdate();
}

void HistoryEntryViewport::invalidateGridLayout() {
    m_gridLayoutInvalidated = true;
    queueUpdate();
}

void HistoryEntryViewport::resetScroll() {
    m_area->verticalScrollBar()->setValue(0);
}

void HistoryEntryViewport::queueUpdate() {
    if (m_queued)
        return;
    m_queued = true;
    QTimer::singleShot(0, this, [this] {
        m_queued = false;
        if (m_ids.isEmpty())
            return;
        if (m_gridLayoutInvalidated || m_width != std::max(1, m_host->width()) ||
            (m_gridRatios.isEmpty() && listRowHeight() != m_rowHeight) ||
            wantedEntries() != m_visible)
            m_rebuild();
    });
}

bool HistoryEntryViewport::moveFocus(QWidget* current, bool forward) {
    const QString id = idForControl(current);
    if (id.isEmpty())
        return false;
    const auto controls = focusControls(m_widgets.value(id));
    if (controls.isEmpty() || current != (forward ? controls.back() : controls.front()))
        return false;
    const int next = static_cast<int>(m_ids.indexOf(id)) + (forward ? 1 : -1);
    if (next < 0 || next >= m_ids.size())
        return false;
    const QScopedValueRollback forced(m_forcedEntry, next);
    if (!m_widgets.contains(m_ids[next])) {
        m_area->verticalScrollBar()->setValue(m_host->mapTo(m_area->widget(), QPoint()).y() +
                                              m_geometry.entries[next].top());
        m_rebuild();
    }
    const auto nextControls = focusControls(m_widgets.value(m_ids[next]));
    if (nextControls.isEmpty())
        return false;
    auto* control = forward ? nextControls.front() : nextControls.back();
    control->setFocus(forward ? Qt::TabFocusReason : Qt::BacktabFocusReason);
    m_area->ensureWidgetVisible(control, 0, m_spacing);
    return true;
}

bool HistoryEntryViewport::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_host || watched == m_area->viewport()) {
        if (event->type() == QEvent::Resize || event->type() == QEvent::Move ||
            event->type() == QEvent::LayoutRequest || event->type() == QEvent::Show)
            queueUpdate();
    } else if (event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if ((key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) &&
            !(key->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
            const bool forward =
                key->key() == Qt::Key_Tab && !(key->modifiers() & Qt::ShiftModifier);
            if (moveFocus(qobject_cast<QWidget*>(watched), forward))
                return true;
        }
    }
    return QObject::eventFilter(watched, event);
}

} // namespace snow_shot::presentation::components
