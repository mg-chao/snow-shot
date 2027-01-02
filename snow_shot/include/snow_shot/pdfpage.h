// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QMarginsF>
#include <QRectF>
#include <QString>
#include <array>
#include <cmath>
#include <optional>

namespace snow_shot::pdf {
enum class PaperSize { A3, A4, A5, B5, Letter, Legal, Custom, ImageSize };
enum class Orientation { Portrait, Landscape };

struct Paper {
    PaperSize size;
    QStringView key;
    QSizeF millimeters;
};
inline constexpr std::array papers{
    Paper{PaperSize::A3, u"a3", {297, 420}},
    Paper{PaperSize::A4, u"a4", {210, 297}},
    Paper{PaperSize::A5, u"a5", {148, 210}},
    Paper{PaperSize::B5, u"b5", {176, 250}},
    Paper{PaperSize::Letter, u"letter", {215.9, 279.4}},
    Paper{PaperSize::Legal, u"legal", {215.9, 355.6}},
    Paper{PaperSize::Custom, u"custom", {}},
    Paper{PaperSize::ImageSize, u"image_size", {}},
};
inline constexpr qreal pointsPerMillimeter = 72.0 / 25.4;
inline constexpr qreal millimetersPerPixel = 25.4 / 96.0;
// PDF 1.7 supports 14,400 default units per side and a UserUnit up to 75,000.
inline constexpr qreal maximumDimensionMm = 381'000'000;

[[nodiscard]] inline std::optional<PaperSize> paperForKey(QStringView key) {
    for (const auto& paper : papers)
        if (paper.key == key)
            return paper.size;
    return std::nullopt;
}
[[nodiscard]] inline QString paperKey(PaperSize size) {
    for (const auto& paper : papers)
        if (paper.size == size)
            return paper.key.toString();
    return {};
}
[[nodiscard]] inline std::optional<Orientation> orientationForKey(QStringView key) {
    if (key == u"portrait")
        return Orientation::Portrait;
    if (key == u"landscape")
        return Orientation::Landscape;
    return std::nullopt;
}
// Used by the original MCP presets and by configuration upgrades.
[[nodiscard]] inline QString a4PresetOrientation(QStringView key) {
    if (key == u"a4_landscape")
        return QStringLiteral("landscape");
    if (key == u"a4_portrait")
        return QStringLiteral("portrait");
    return {};
}
[[nodiscard]] inline Orientation direction(QSizeF size) {
    return size.width() > size.height() ? Orientation::Landscape : Orientation::Portrait;
}
[[nodiscard]] inline QSizeF oriented(QSizeF size, Orientation orientation) {
    return direction(size) == orientation ? size : size.transposed();
}
[[nodiscard]] inline bool validDimension(qreal value) {
    return value > 0 && value <= maximumDimensionMm;
}

[[nodiscard]] inline QRectF fitImage(QSize pixels, const QRectF& content) {
    if (pixels.isEmpty() || content.isEmpty())
        return {};
    const auto scale = qMin(content.width() / pixels.width(), content.height() / pixels.height());
    const QSizeF image = QSizeF(pixels) * scale;
    return {content.center() - QPointF(image.width(), image.height()) / 2, image};
}

struct PageLayout {
    QSizeF pageMillimeters;
    QRectF contentMillimeters;
    QRectF imageMillimeters;

    [[nodiscard]] bool isValid() const {
        return !pageMillimeters.isEmpty() && !contentMillimeters.isEmpty() &&
               !imageMillimeters.isEmpty();
    }
};

enum class PageIssue {
    Paper = 1 << 0,
    Orientation = 1 << 1,
    Width = 1 << 2,
    Height = 1 << 3,
    Left = 1 << 4,
    Right = 1 << 5,
    Top = 1 << 6,
    Bottom = 1 << 7,
    NoContentWidth = 1 << 8,
    NoContentHeight = 1 << 9
};
Q_DECLARE_FLAGS(PageIssues, PageIssue)

[[nodiscard]] inline QMarginsF uniformMargins(qreal value) {
    return {value, value, value, value};
}

// An editor can temporarily hold an incomplete numeric field. Repeated refreshes of
// that draft must compare equal, and inactive fields never affect the output.
[[nodiscard]] inline bool sameNumber(qreal a, qreal b) {
    return a == b || (std::isnan(a) && std::isnan(b));
}

struct PageSettings {
    PaperSize paperSize = PaperSize::A4;
    Orientation orientation = Orientation::Portrait;
    QSizeF customMillimeters{210, 297};
    QMarginsF margins{};

    [[nodiscard]] Orientation paperOrientation() const {
        return paperSize == PaperSize::Custom ? direction(customMillimeters) : orientation;
    }
    [[nodiscard]] QSizeF dimensions(QSize pixels = {}) const {
        if (paperSize == PaperSize::ImageSize)
            return pixels.isEmpty() ? QSizeF{} : QSizeF(pixels) * millimetersPerPixel;
        // Custom dimensions are the final physical width and height. Only standard paper rotates.
        if (paperSize == PaperSize::Custom)
            return customMillimeters;
        for (const auto& paper : papers)
            if (paper.size == paperSize)
                return oriented(paper.millimeters, orientation);
        return {};
    }
    [[nodiscard]] QRectF content(QSize pixels = {}) const {
        return contentRect(dimensions(pixels));
    }
    [[nodiscard]] PageIssues issues() const {
        return issuesFor(dimensions());
    }
    [[nodiscard]] bool isValid() const {
        return !issues();
    }
    [[nodiscard]] PageLayout layout(QSize pixels) const {
        const auto size = dimensions(pixels);
        if (pixels.isEmpty() || !validDimension(size.width()) || !validDimension(size.height()) ||
            issuesFor(size))
            return {};
        const auto area = contentRect(size);
        return {size, area, paperSize == PaperSize::ImageSize ? area : fitImage(pixels, area)};
    }

  private:
    [[nodiscard]] QRectF contentRect(QSizeF size) const {
        const QRectF page(QPointF{}, size);
        return paperSize == PaperSize::ImageSize ? page : page.marginsRemoved(margins);
    }
    [[nodiscard]] PageIssues issuesFor(QSizeF size) const {
        PageIssues result;
        if (paperSize == PaperSize::ImageSize)
            return result;
        if (paperSize == PaperSize::Custom) {
            if (!validDimension(customMillimeters.width()))
                result |= PageIssue::Width;
            if (!validDimension(customMillimeters.height()))
                result |= PageIssue::Height;
        } else {
            if (size.isEmpty())
                result |= PageIssue::Paper;
            if (orientation != Orientation::Portrait && orientation != Orientation::Landscape)
                result |= PageIssue::Orientation;
        }
        const auto checkAxis = [&](qreal length, qreal before, qreal after, PageIssue first,
                                   PageIssue last, PageIssue empty) {
            if (!std::isfinite(before) || before < 0)
                result |= first;
            if (!std::isfinite(after) || after < 0)
                result |= last;
            if (validDimension(length) && !result.testFlag(first) && !result.testFlag(last) &&
                length - before - after <= 0)
                result |= empty;
        };
        checkAxis(size.width(), margins.left(), margins.right(), PageIssue::Left, PageIssue::Right,
                  PageIssue::NoContentWidth);
        checkAxis(size.height(), margins.top(), margins.bottom(), PageIssue::Top, PageIssue::Bottom,
                  PageIssue::NoContentHeight);
        return result;
    }

    friend bool operator==(const PageSettings& a, const PageSettings& b) {
        return a.paperSize == b.paperSize && a.orientation == b.orientation &&
               sameNumber(a.customMillimeters.width(), b.customMillimeters.width()) &&
               sameNumber(a.customMillimeters.height(), b.customMillimeters.height()) &&
               sameNumber(a.margins.left(), b.margins.left()) &&
               sameNumber(a.margins.top(), b.margins.top()) &&
               sameNumber(a.margins.right(), b.margins.right()) &&
               sameNumber(a.margins.bottom(), b.margins.bottom());
    }
};
} // namespace snow_shot::pdf
