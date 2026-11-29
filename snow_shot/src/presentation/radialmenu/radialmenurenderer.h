// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "radialmenucaption.h"
#include "radialmenulayout.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"

#include <QPixmap>
#include <array>

class QPainter;

namespace snow_shot::presentation::radial {
struct Highlight {
    int hovered = outside;
    bool pressed = false;
    bool allowEmpty = false;

    bool operator==(const Highlight&) const = default;
};

class Renderer final {
  public:
    void invalidate();
    bool prepare(const Layout& layout, const storage::RadialMenuLayout& tools,
                 const styles::ThemeColorScheme& theme, const QFont& font, qreal dpr,
                 int delaySeconds);
    void paint(QPainter& painter, Highlight highlight = {}) const;
    [[nodiscard]] QString caption(int slot) const;
    [[nodiscard]] const QPixmap& icon(int slot) const;
    [[nodiscard]] QRect highlightBounds(int slot) const;

  private:
    struct BorderImage {
        QRect pixelBounds;
        QPixmap image;

        void draw(QPainter& painter) const;
        void drawReplacing(QPainter& painter, const BorderImage& patch) const;
    };

    struct Item {
        bool assigned = false;
        Caption caption;
        QPainterPath shape;
        BorderImage highlightedBorder;
        QRectF iconRect;
        QPixmap icon;
        QPixmap highlightedIcon;
    };

    struct Ring {
        QPixmap faces;
        QPixmap withBorders;
        BorderImage sharedAndRingBorders;
    };

    [[nodiscard]] bool hasTool(int slot) const;
    [[nodiscard]] const Caption& currentCaption(int slot) const;
    [[nodiscard]] BorderImage rasterizeBorders(qreal dpr, const QPainterPath& gray,
                                               const QPainterPath& active = {}) const;
    void drawSector(QPainter& painter, const Item& item, bool highlighted, bool pressed) const;
    void drawHub(QPainter& painter, Highlight highlight) const;

    Layout m_layout{0, false};
    styles::ThemeMapColorToken m_colors;
    std::array<Item, capacity> m_items;
    std::array<Ring, maxRings> m_rings;
    BorderImage m_sharedBorders;
    BorderImage m_highlightedHub;
    Caption m_cancelCaption;
    QPixmap m_closeIcon;
    QRectF m_hubContent;
};
} // namespace snow_shot::presentation::radial
