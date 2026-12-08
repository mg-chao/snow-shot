#include "snow_shot/presentation/components/historyentrylayout.h"

#include <QWidget>

#include <algorithm>
#include <cmath>
#include <limits>

namespace snow_shot::presentation::components {

HistoryEntryLayout HistoryEntryLayout::list(int count, int width, int rowHeight, int spacing) {
    HistoryEntryLayout layout;
    for (int i = 0; i < count; ++i) {
        layout.entries.emplaceBack(0, i * (rowHeight + spacing), width, rowHeight);
        layout.rowStarts.push_back(i);
    }
    return layout;
}

HistoryEntryLayout HistoryEntryLayout::grid(const QVector<qreal>& ratios, int width, int spacing) {
    constexpr int kMinimumGridTileExtent = 48;
    constexpr qreal kTargetGridRowHeight = 176;
    HistoryEntryLayout layout;
    const int count = static_cast<int>(ratios.size());
    if (count == 0)
        return layout;
    width = std::max(1, width);
    const int minWidth = std::min(kMinimumGridTileExtent, width);
    const int maxHeight = std::max(1, QWIDGETSIZE_MAX / count - spacing);
    const int minHeight = std::min(kMinimumGridTileExtent, maxHeight);
    // Choose row breaks over the entire page so a short final row can share images
    // with its neighbors. The target guides grouping; every row is then justified.
    QVector<qreal> costs(count + 1, std::numeric_limits<qreal>::infinity());
    QVector<int> rowEnds(count);
    costs[count] = 0;
    for (int first = count - 1; first >= 0; --first) {
        qreal ratioSum = 0;
        qreal minimumRowWidth = 0;
        for (int end = first + 1; end <= count; ++end) {
            const int items = end - first;
            const int available = width - (items - 1) * spacing;
            const qreal ratio = ratios[end - 1];
            minimumRowWidth += std::max(qreal(minWidth), ratio * minHeight);
            // A panorama can use a row on its own when it needs more space.
            if (items > 1 && minimumRowWidth > available)
                break;
            ratioSum += ratio;
            const qreal deviation = std::log(available / ratioSum / kTargetGridRowHeight);
            const qreal cost = deviation * deviation + costs[end];
            if (cost < costs[first]) {
                costs[first] = cost;
                rowEnds[first] = end;
            }
        }
    }

    int top = 0;
    for (int first = 0; first < count; first = rowEnds[first]) {
        const int end = rowEnds[first];
        const int available = width - (end - first - 1) * spacing;
        qreal ratioSum = 0;
        for (int index = first; index < end; ++index)
            ratioSum += ratios[index];
        const qreal exactHeight = available / ratioSum;
        const int height = qRound(std::clamp(exactHeight, qreal(minHeight), qreal(maxHeight)));
        layout.rowStarts.push_back(first);
        int assigned = 0;
        qreal exactBoundary = 0;
        for (int index = first; index < end; ++index) {
            exactBoundary += exactHeight * ratios[index];
            // Keep each tile selectable and reserve room for the remaining tiles.
            const int boundary = index == end - 1
                                     ? available
                                     : std::clamp(qRound(exactBoundary), assigned + minWidth,
                                                  available - (end - index - 1) * minWidth);
            layout.entries.emplaceBack(assigned + (index - first) * spacing, top,
                                       boundary - assigned, height);
            assigned = boundary;
        }
        top += height + spacing;
    }
    return layout;
}

int HistoryEntryLayout::height() const {
    return entries.isEmpty() ? 0 : entries.back().bottom() + 1;
}

int HistoryEntryLayout::rowAt(int y) const {
    const auto it =
        std::upper_bound(rowStarts.cbegin(), rowStarts.cend(), y,
                         [&](int position, int start) { return position < entries[start].top(); });
    return std::max(0, static_cast<int>(it - rowStarts.cbegin()) - 1);
}

int HistoryEntryLayout::firstVisibleEntry(int top) const {
    if (entries.isEmpty() || top >= height())
        return -1;
    const int row = rowAt(top);
    const int first = rowStarts[row];
    return top <= entries[first].bottom() ? first : rowStarts[row + 1];
}

QVector<int> HistoryEntryLayout::visibleEntries(int top, int bottom, int focused,
                                                int forced) const {
    QVector<int> result;
    if (rowStarts.isEmpty())
        return result;
    // Overscan one row on each side. Also retain any row needed for keyboard focus.
    const int firstVisible = rowAt(top) - 1;
    const int lastVisible = rowAt(bottom) + 1;
    for (int row = 0; row < rowStarts.size(); ++row) {
        const int first = rowStarts[row];
        const int end =
            row + 1 < rowStarts.size() ? rowStarts[row + 1] : static_cast<int>(entries.size());
        if ((row < firstVisible || row > lastVisible) && !(first <= focused && focused < end) &&
            !(first <= forced && forced < end))
            continue;
        for (int index = first; index < end; ++index)
            result.push_back(index);
    }
    return result;
}

} // namespace snow_shot::presentation::components
