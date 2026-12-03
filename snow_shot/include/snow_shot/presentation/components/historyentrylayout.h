#pragma once

#include <QRect>
#include <QVector>

namespace snow_shot::presentation::components {

// Geometry is indexed by the flat page order used for selection and keyboard navigation.
struct HistoryEntryLayout {
    QVector<QRect> entries;
    QVector<int> rowStarts;

    [[nodiscard]] static HistoryEntryLayout list(int count, int width, int rowHeight, int spacing);
    // Each aspect ratio is a positive image width divided by its height.
    [[nodiscard]] static HistoryEntryLayout grid(const QVector<qreal>& ratios, int width,
                                                 int spacing);
    [[nodiscard]] int firstVisibleEntry(int top) const;
    [[nodiscard]] QVector<int> visibleEntries(int top, int bottom, int focused, int forced) const;
    [[nodiscard]] int height() const;

  private:
    [[nodiscard]] int rowAt(int y) const;
};

} // namespace snow_shot::presentation::components
