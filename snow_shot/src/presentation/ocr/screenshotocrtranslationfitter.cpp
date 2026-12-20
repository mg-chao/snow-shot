// SPDX-License-Identifier: GPL-3.0-or-later
#include "screenshotocrtranslationspace_p.h"
#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include "screenshotocrluminance.h"
#include "screenshotocrquadgeometry_p.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace snow_shot::presentation {

QRectF TranslationSpace::Area::readableRect(QRectF available, double ink) const {
    QRectF result = rect.intersected(available);
    for (const auto& limit : limits) {
        if (limit.light.readable(ink))
            continue;
        switch (limit.edge) {
        case Qt::LeftEdge:
            result.setLeft(std::max(result.left(), -limit.amount));
            break;
        case Qt::RightEdge:
            result.setRight(std::min(result.right(), 1 + limit.amount));
            break;
        case Qt::TopEdge:
            result.setTop(std::max(result.top(), -limit.amount));
            break;
        case Qt::BottomEdge:
            result.setBottom(std::min(result.bottom(), 1 + limit.amount));
            break;
        }
    }
    return result | unit;
}

namespace {
using Block = TranslationSpace::Block;
constexpr auto unit = TranslationSpace::unit;
constexpr auto clearance = TranslationSpace::clearance;
constexpr qreal sizeTolerance = 0.001;

struct Fit {
    QRectF rect = unit;
    qreal size = 0;
    qreal cap = 0;
};

// Split each shared strip on the axis separating the two source boxes. The same
// separating axis is used by both owners, including for diagonal neighbors.
QRectF available(const TranslationSpace& space, int index, const QVector<Fit>* placed) {
    const auto& block = space.blocks.at(index);
    auto bounds = block.reach;
    const auto& a = block.source;
    for (const int other : block.neighbors) {
        const auto& neighbor = space.blocks.at(other);
        const auto& b = neighbor.source;
        const qreal dx = std::max(b.left() - a.right(), a.left() - b.right());
        const qreal dy = std::max(b.top() - a.bottom(), a.top() - b.bottom());
        if (std::max(dx, dy) < 0)
            return unit;
        const auto occupied = placed && placed->at(other).rect != unit
                                  ? neighbor.toPixels.mapRect(placed->at(other).rect)
                                  : b;
        const qreal gap = placed ? clearance : (std::max(dx, dy) + clearance) / 2;
        if (dx >= dy) {
            if (b.left() >= a.right())
                bounds.setRight(std::min(bounds.right(), occupied.left() - gap));
            else
                bounds.setLeft(std::max(bounds.left(), occupied.right() + gap));
        } else if (b.top() >= a.bottom()) {
            bounds.setBottom(std::min(bounds.bottom(), occupied.top() - gap));
        } else {
            bounds.setTop(std::max(bounds.top(), occupied.bottom() + gap));
        }
    }
    bounds |= a;
    if (block.toPixels.type() <= QTransform::TxScale)
        return block.toPixels.inverted().mapRect(bounds) | unit;
    // For rotated boxes the inverse bounding rectangle is not safe. Shrink each
    // extension until all four projected corners are inside the reserved space.
    const auto limit = block.toPixels.inverted().mapRect(bounds) | unit;
    QRectF result = unit;
    for (int step = 0; step < 4; ++step) {
        QRectF trial = result;
        if (step == 0)
            trial.setRight(limit.right());
        if (step == 1)
            trial.setBottom(limit.bottom());
        if (step == 2)
            trial.setLeft(limit.left());
        if (step == 3)
            trial.setTop(limit.top());
        for (int k = 0; k < 12 && !bounds.contains(block.toPixels.mapRect(trial)); ++k)
            trial = QRectF((trial.topLeft() + result.topLeft()) / 2,
                           (trial.bottomRight() + result.bottomRight()) / 2);
        if (bounds.contains(block.toPixels.mapRect(trial)))
            result = trial;
    }
    return result;
}

Fit fitBlock(const Block& block, ScreenshotOcrLine line, const QFont& font, const QRectF& limit,
             double ink, Fit best = {}) {
    const auto source = ocr::quadSize(line.quad);
    const qreal width = source.width();
    const qreal height = source.height();
    const bool vertical = line.direction == ScreenshotOcrTextDirection::Vertical;
    best.cap = *line.fontSizeCapRatio * (vertical ? width : height);
    ScreenshotOcrTextLayout layout;
    const auto measure = [&](const QRectF& rect) {
        line.translationRect = rect == unit ? QRectF{} : rect;
        QTransform transform;
        qreal size = 0;
        return configureScreenshotOcrTextLayout(layout, line, {}, font, Qt::black, {}, &transform,
                                                &size)
                   ? size
                   : 0;
    };
    if (best.size == 0)
        best.size = measure(unit);
    if (best.size <= 0 || best.size >= best.cap - sizeTolerance || limit == unit)
        return best;
    const auto distance = [&](const QRectF& r) {
        return std::abs((vertical ? r.right() - 1 : r.left()) * width) + std::abs(r.top() * height);
    };
    QVector<QRectF> tried;
    for (const auto& area : block.areas) {
        QRectF rect = area.readableRect(limit, ink);
        if (rect == unit || tried.contains(rect))
            continue;
        tried.append(rect);
        qreal size = measure(rect);
        if (size < best.size - sizeTolerance || size <= 0)
            continue;
        // Rewrapping can leave a shorter longest line even at the same font size.
        // Keep trimming the measured layout, with a bound on shaping work per area.
        const auto bounds = rect;
        const qreal minimumSize = size - sizeTolerance;
        for (int pass = 0; pass < 4; ++pass) {
            const auto used = layout.translationExtent() * (size / layout.fontPixelSize());
            const qreal w = std::clamp((used.width() + 0.25) / width, 1.0, rect.width());
            const qreal h = std::clamp((used.height() + 0.25) / height, 1.0, rect.height());
            const auto alignment = layout.translationAlignment();
            const qreal anchor = vertical || alignment == Qt::AlignRight ? 1
                                 : alignment == Qt::AlignHCenter         ? 0.5
                                                                         : 0;
            const qreal x = std::clamp((1 - w) * anchor, bounds.left(),
                                       std::max(bounds.left(), bounds.right() - w));
            const qreal y = std::min<qreal>(0, bounds.bottom() - h);
            const QRectF trimmed(x, y, w, h);
            if (trimmed == rect)
                break;
            const qreal fitted = measure(trimmed);
            if (fitted < minimumSize || fitted <= 0)
                break;
            rect = trimmed;
            size = fitted;
        }
        if (size > best.size + sizeTolerance ||
            (size >= best.size &&
             (distance(rect) < distance(best.rect) ||
              (distance(rect) == distance(best.rect) &&
               rect.width() * rect.height() < best.rect.width() * best.rect.height()))))
            best = {rect, size, best.cap};
        if (best.size >= best.cap - sizeTolerance && distance(best.rect) < sizeTolerance)
            break;
    }
    return best;
}

} // namespace

struct TranslationFitter::Cache {
    // Geometry is fixed by the analysis. Selection, streaming state and paint-only
    // changes are irrelevant once the effective ink and output text are known.
    struct Input {
        QString text;
        std::optional<qreal> cap;
        std::optional<ScreenshotOcrSourceTextMetrics> metrics;
        ScreenshotOcrTextDirection direction;
        bool paragraph;
        double ink;
        bool operator==(const Input&) const = default;
    };
    struct Row {
        std::optional<Input> input;
        Fit shared;
        QRectF sharedLimit;
        Fit borrowed;
        QRectF borrowedLimit;
    };
    QFont font;
    QVector<Row> rows;
};

TranslationFitter::TranslationFitter(std::shared_ptr<const TranslationSpace> space)
    : m_space(std::move(space)), m_cache(std::make_unique<Cache>()) {}

TranslationFitter::~TranslationFitter() = default;

QVector<QRectF> TranslationFitter::fit(const QVector<ScreenshotOcrLine>& lines, const QFont& font,
                                       const QColor& defaultInk, const QSet<int>& pending,
                                       const std::function<bool()>& cancelled) {
    if (!m_space || !m_space->matches(lines))
        return {};
    auto& rows = m_cache->rows;
    if (m_cache->font != font) {
        m_cache->font = font;
        rows.clear();
    }
    rows.resize(lines.size());
    QVector<Fit> placed(lines.size());
    QVector<int> borrowers;

    // First reserve equal shares. An unfinished label and its direct neighbors must
    // stay in their shares, even if another request on the page has already finished.
    for (int i = 0; i < lines.size(); ++i) {
        if (cancelled && cancelled())
            return {};
        const auto& block = m_space->blocks.at(i);
        const auto& line = lines[i];
        if (!line.hasTranslationOutput() || !line.fontSizeCapRatio || line.text.isEmpty() ||
            block.areas.isEmpty())
            continue;
        const double ink = relativeLuminance(line.readableInk(line.sourceTextColor, defaultInk));
        Cache::Input input{line.text,      line.fontSizeCapRatio, line.sourceTextMetrics,
                           line.direction, line.paragraph,        ink};
        auto& row = rows[i];
        if (row.input != input) {
            row = {};
            row.input = std::move(input);
            row.sharedLimit = available(*m_space, i, nullptr);
            row.shared = fitBlock(block, line, font, row.sharedLimit, ink);
        }
        placed[i] = row.shared;
        if (row.shared.size > 0 && row.shared.size < row.shared.cap - sizeTolerance &&
            !block.neighbors.isEmpty() && !pending.contains(i) &&
            std::ranges::none_of(block.neighbors, [&](int j) { return pending.contains(j); }))
            borrowers.append(i);
    }

    // Give the most compressed labels first access to unused room. Reading order
    // breaks ties. Only measure the space that is actually available at this turn.
    std::stable_sort(borrowers.begin(), borrowers.end(), [&](int a, int b) {
        return placed.at(a).size / placed.at(a).cap < placed.at(b).size / placed.at(b).cap;
    });
    for (int i : std::as_const(borrowers)) {
        if (cancelled && cancelled())
            return {};
        auto& row = rows[i];
        const auto limit = available(*m_space, i, &placed);
        if (limit == row.sharedLimit)
            continue;
        if (limit != row.borrowedLimit) {
            row.borrowedLimit = limit;
            row.borrowed =
                fitBlock(m_space->blocks.at(i), lines[i], font, limit, row.input->ink, row.shared);
        }
        if (row.borrowed.size > row.shared.size + sizeTolerance)
            placed[i] = row.borrowed;
    }

    QVector<QRectF> result(lines.size());
    for (int i = 0; i < placed.size(); ++i)
        if (placed.at(i).rect != unit)
            result[i] = placed.at(i).rect;
    return result;
}

} // namespace snow_shot::presentation
