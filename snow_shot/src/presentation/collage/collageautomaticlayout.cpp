// SPDX-License-Identifier: GPL-3.0-or-later
#include "collageautomaticlayout_p.h"
#include "collageresourcebudget_p.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <queue>
#include <utility>
#include <vector>

namespace snow_shot::presentation::image_stitching_detail {
namespace {

// Work in columns throughout. Transpose both the inputs and output for horizontal layouts.
QSize oriented(QSize size, bool vertical) {
    return vertical ? size : size.transposed();
}

QRect oriented(QRect rect, bool vertical) {
    return vertical ? rect : QRect(rect.y(), rect.x(), rect.height(), rect.width());
}

qint64 scaledLength(int length, int target, int source) {
    return std::max<qint64>(1, (qint64(length) * target + source / 2) / source);
}

QSize fit(QSize size, QSize cell) {
    if (qint64(size.width()) * cell.height() >= qint64(size.height()) * cell.width())
        return {cell.width(),
                static_cast<int>(scaledLength(size.height(), cell.width(), size.width()))};
    return {static_cast<int>(scaledLength(size.width(), cell.height(), size.height())),
            cell.height()};
}

qint64 span(qint64 count, int extent, int spacing) {
    return count * extent + (count - 1) * spacing;
}

bool setOutputSize(ImageStitchingLayout& layout, qint64 width, qint64 height,
                   const ImageStitchingSettings& settings) {
    width += 2 * qint64(settings.border);
    height += 2 * qint64(settings.border);
    if (width > std::numeric_limits<int>::max() || height > std::numeric_limits<int>::max())
        return false;
    layout.size = oriented(QSize(static_cast<int>(width), static_cast<int>(height)),
                           settings.usesColumnWidth());
    qint64 bytes = 0;
    return outputBytes(layout.size, &bytes);
}

ImageStitchingLayout grid(const QVector<QSize>& sizes, const ImageStitchingSettings& settings,
                          QSize cell, int columns) {
    ImageStitchingLayout result;
    const bool vertical = settings.usesColumnWidth();
    const auto rows = 1 + (sizes.size() - 1) / columns;
    if (!setOutputSize(result, span(columns, cell.width(), settings.spacing),
                       span(rows, cell.height(), settings.spacing), settings))
        return {};
    result.rects.reserve(sizes.size());
    result.clipRects.reserve(sizes.size());
    for (qsizetype i = 0; i < sizes.size(); ++i) {
        const auto source = oriented(sizes[i], vertical);
        const QSize size =
            settings.sizing == ImageStitchingSizing::Uniform ? fit(source, cell) : source;
        const auto x = settings.border + (i % columns) * (qint64(cell.width()) + settings.spacing);
        const auto y = settings.border + (i / columns) * (qint64(cell.height()) + settings.spacing);
        const QPoint origin(static_cast<int>(x), static_cast<int>(y));
        const QPoint inset((cell.width() - size.width()) / 2, (cell.height() - size.height()) / 2);
        result.clipRects.append(oriented(QRect(origin, cell), vertical));
        result.rects.append(oriented(QRect(origin + inset, size), vertical));
    }
    return result;
}

// Vertical and Horizontal are single stacks. Masonry fills several stacks in parallel.
// Lexicographic ordering puts the leftmost (or topmost) stack first on equal lengths.
ImageStitchingLayout stacks(const QVector<QSize>& sizes, const ImageStitchingSettings& settings,
                            int width, int columns) {
    const bool vertical = settings.usesColumnWidth();
    const qint64 fullWidth = span(columns, width, settings.spacing);
    if (fullWidth + 2 * qint64(settings.border) > std::numeric_limits<int>::max())
        return {};

    const bool scale = settings.usesFirstImageSize();
    using Stack = std::pair<qint64, int>;
    std::priority_queue<Stack, std::vector<Stack>, std::greater<>> shortest;
    ImageStitchingLayout result;
    result.rects.reserve(sizes.size());
    result.clipRects.reserve(sizes.size());
    qint64 tallest = 0;
    for (qsizetype i = 0; i < sizes.size(); ++i) {
        // Every stack gets one image before any stack can be used twice.
        qint64 top = 0;
        int column = 0;
        if (i < columns) {
            column = static_cast<int>(i);
        } else if (columns == 1) {
            top = tallest + settings.spacing;
        } else {
            top = shortest.top().first + settings.spacing;
            column = shortest.top().second;
            shortest.pop();
        }
        const QSize source = oriented(sizes[i], vertical);
        const qint64 height =
            scale ? scaledLength(source.height(), width, source.width()) : source.height();
        const qint64 bottom = top + height;
        if (bottom + 2 * qint64(settings.border) > std::numeric_limits<int>::max())
            return {};
        tallest = std::max(tallest, bottom);
        if (columns > 1 && columns < sizes.size())
            shortest.emplace(bottom, column);

        const auto x = settings.border + column * (qint64(width) + settings.spacing);
        const QRect cell(static_cast<int>(x), static_cast<int>(settings.border + top), width,
                         static_cast<int>(height));
        const int imageWidth = scale ? width : source.width();
        const QRect image(cell.x() + (width - imageWidth) / 2, cell.y(), imageWidth, cell.height());
        result.clipRects.append(oriented(cell, vertical));
        result.rects.append(oriented(image, vertical));
    }
    if (!setOutputSize(result, fullWidth, tallest, settings))
        return {};
    return result;
}
} // namespace

ImageStitchingLayout calculateAutomaticLayout(const QVector<QSize>& sizes,
                                              const ImageStitchingSettings& settings) {
    if (sizes.isEmpty() || sizes.size() > std::numeric_limits<int>::max())
        return {};
    QSize reference = sizes.front();
    if (!settings.usesFirstImageSize())
        for (const auto size : sizes)
            reference = reference.expandedTo(size);
    reference = oriented(reference, settings.usesColumnWidth());
    int columns = 1;
    if (settings.layoutType == ImageStitchingLayoutType::Custom) {
        columns = std::min(settings.custom.count.value_or(1), static_cast<int>(sizes.size()));
        if (settings.custom.style == ImageStitchingLayoutStyle::Grid)
            return grid(sizes, settings, reference, columns);
    }
    return stacks(sizes, settings, reference.width(), columns);
}

} // namespace snow_shot::presentation::image_stitching_detail
