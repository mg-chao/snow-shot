// SPDX-License-Identifier: GPL-3.0-or-later
#include "radialmenurenderer.h"
#include "radialmenutools.h"

#include "antd_icons.h"
#include "snow_shot/presentation/components/icons/iconrenderutils.h"

#include <QCoreApplication>
#include <QPainter>
#include <QRegion>
#include <utility>

namespace snow_shot::presentation::radial {
namespace {
constexpr qreal borderWidth = 1.0;
constexpr qreal captionGapRatio = 0.2;

QPen borderPen(const QColor& color) {
    return {color, borderWidth, Qt::SolidLine, Qt::FlatCap, Qt::RoundJoin};
}

void drawIcon(QPainter& painter, const QRectF& rect, const QPixmap& icon) {
    if (!icon.isNull())
        painter.drawPixmap(rect, icon, QRectF(icon.rect()));
}

void addCircleBorder(QPainterPath& path, const QRectF& bounds, int excludedSector) {
    if (isSector(excludedSector)) {
        const qreal endAngle = Layout::sectorStartAngle(excludedSector) - sectorDegrees;
        path.arcMoveTo(bounds, endAngle);
        path.arcTo(bounds, endAngle, sectorDegrees - 360);
    } else {
        path.addEllipse(bounds);
    }
}

QPainterPath ringBorders(const Layout& layout, int ring, int excludedSector = outside) {
    QPainterPath borders;
    const QRectF inner = layout.circle(layout.ringBoundary(ring));
    const QRectF outer = layout.circle(layout.ringBoundary(ring + 1));
    const int first = isSector(excludedSector) ? excludedSector % sectorsPerRing : -1;
    const int last = first < 0 ? -1 : (first + 1) % sectorsPerRing;
    QPainterPath endpoint;
    for (int sector = 0; sector < sectorsPerRing; ++sector) {
        if (sector == first || sector == last)
            continue;
        const qreal angle = Layout::sectorStartAngle(sector);
        // Use the same points as the sector arcs to join the rim without a seam.
        endpoint.arcMoveTo(inner, angle);
        borders.moveTo(endpoint.currentPosition());
        endpoint.arcMoveTo(outer, angle);
        borders.lineTo(endpoint.currentPosition());
    }
    if (ring == layout.ringCount() - 1)
        addCircleBorder(borders, outer, excludedSector);
    return borders;
}

QPainterPath sharedBorders(const Layout& layout, int highlight) {
    QPainterPath borders;
    const int activeRing = Layout::ringOf(highlight);
    for (int boundary = 0; boundary < layout.ringCount(); ++boundary) {
        if (boundary == 0 && highlight == cancel)
            continue;
        const bool adjacent = activeRing == boundary || activeRing + 1 == boundary;
        addCircleBorder(borders, layout.circle(layout.ringBoundary(boundary)),
                        adjacent ? highlight : outside);
    }
    return borders;
}
} // namespace

void Renderer::BorderImage::draw(QPainter& painter) const {
    painter.drawPixmap(QPointF(pixelBounds.topLeft()) / image.devicePixelRatio(), image);
}

void Renderer::BorderImage::drawReplacing(QPainter& painter, const BorderImage& patch) const {
    const qreal dpr = image.devicePixelRatio();
    // Split at physical pixel boundaries so the replacement has no clipped or doubled pixels.
    const QRegion remaining = QRegion(pixelBounds).subtracted(patch.pixelBounds);
    for (const QRect& part : remaining) {
        const QRectF target(QPointF(part.topLeft()) / dpr, QSizeF(part.size()) / dpr);
        painter.drawPixmap(target, image, part.translated(-pixelBounds.topLeft()));
    }
    patch.draw(painter);
}

Renderer::BorderImage Renderer::rasterizeBorders(qreal dpr, const QPainterPath& gray,
                                                 const QPainterPath& active) const {
    const auto bounds = (active.isEmpty() ? gray : active).boundingRect().adjusted(-2, -2, 2, 2);
    const QRect pixelBounds = QRectF(bounds.topLeft() * dpr, bounds.size() * dpr).toAlignedRect();
    QPixmap image(pixelBounds.size());
    image.setDevicePixelRatio(dpr);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        painter.translate(-QPointF(pixelBounds.topLeft()) / dpr);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(borderPen(m_colors.colorBorder));
        painter.drawPath(gray);
        if (!active.isEmpty()) {
            painter.setPen(borderPen(m_colors.colorPrimary));
            painter.drawPath(active);
        }
    }
    return {pixelBounds, std::move(image)};
}

void Renderer::invalidate() {
    m_rings = {};
    m_items = {};
    m_sharedBorders = {};
    m_highlightedHub = {};
    m_closeIcon = {};
    m_cancelCaption = {};
}

bool Renderer::prepare(const Layout& layout, const storage::RadialMenuLayout& tools,
                       const styles::ThemeColorScheme& theme, const QFont& font, qreal dpr,
                       int delaySeconds) {
    if (layout.radius <= 0 || (!m_rings.front().faces.isNull() &&
                               qFuzzyCompare(m_rings.front().faces.devicePixelRatio(), dpr)))
        return false;

    m_layout = layout;
    m_colors = theme.map;
    m_items = {};
    const auto shared = sharedBorders(layout, outside);
    m_sharedBorders = rasterizeBorders(dpr, shared);
    QPainterPath hub;
    hub.addEllipse(layout.circle(layout.hub()));
    m_highlightedHub = rasterizeBorders(dpr, sharedBorders(layout, cancel), hub);
    QFont preferred = font;
    preferred.setPixelSize(
        std::max(1, std::min(theme.metricAlias.fontSize, qRound(layout.hub() * 0.36))));
    preferred.setWeight(QFont::Medium);
    const int closeSize = std::max(1, qRound(layout.hub() * 0.30));
    m_closeIcon =
        icons::renderTintedIconPixmap(adqt::icons::antd::outlined::Close(), {closeSize, closeSize},
                                      dpr, m_colors.colorTextSecondary);
    const qreal iconHeight = m_closeIcon.deviceIndependentSize().height();
    const qreal gap = iconHeight * captionGapRatio;
    m_hubContent = layout.hubContentBounds(iconHeight, gap);
    const QSizeF captionBounds(m_hubContent.width(),
                               std::max(1.0, m_hubContent.height() - iconHeight - gap));
    m_cancelCaption = Caption::fit(
        QCoreApplication::translate("snow_shot::presentation::RadialMenuPopup", "Cancel"),
        preferred, captionBounds);

    const int extent = std::max(1, qRound(layout.ringDepth() * 0.48));
    const int physicalSize = qCeil(layout.diameter() * dpr);
    for (int ring = 0; ring < layout.ringCount(); ++ring) {
        auto& layer = m_rings[static_cast<std::size_t>(ring)];
        const auto localBorders = ringBorders(layout, ring);
        auto borders = shared;
        borders.addPath(localBorders);
        layer.sharedAndRingBorders = rasterizeBorders(dpr, borders);
        layer.faces = QPixmap(physicalSize, physicalSize);
        layer.faces.setDevicePixelRatio(dpr);
        layer.faces.fill(Qt::transparent);
        {
            QPainter painter(&layer.faces);
            painter.setRenderHint(QPainter::Antialiasing);
            for (int sector = 0; sector < sectorsPerRing; ++sector) {
                const int slot = ring * sectorsPerRing + sector;
                const auto index = static_cast<std::size_t>(slot);
                auto& item = m_items[index];
                item.shape = layout.itemShape(slot);
                item.assigned = !tools[index].isEmpty();
                if (const auto* tool = toolPresentation(tools[index])) {
                    item.caption =
                        Caption::fit(tool->title(delaySeconds), preferred, captionBounds);
                    const auto iconRef = tool->iconFactory();
                    item.icon = icons::renderTintedIconPixmap(iconRef, {extent, extent}, dpr,
                                                              m_colors.colorText);
                    item.highlightedIcon = icons::renderTintedIconPixmap(
                        iconRef, {extent, extent}, dpr, m_colors.colorPrimaryText);
                    item.iconRect = QRectF(QPointF(), QSizeF(extent, extent));
                    item.iconRect.moveCenter(layout.itemCenter(slot));
                }
                drawSector(painter, item, false, false);
                // Omit all gray edges that the active perimeter replaces.
                auto neighboringBorders = sharedBorders(layout, slot);
                neighboringBorders.addPath(ringBorders(layout, ring, slot));
                item.highlightedBorder = rasterizeBorders(dpr, neighboringBorders, item.shape);
            }
        }
        // Fading the painted ring as a unit keeps its borders and icons at the same opacity.
        layer.withBorders = layer.faces;
        QPainter painter(&layer.withBorders);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(borderPen(m_colors.colorBorder));
        painter.drawPath(localBorders);
    }
    return true;
}

bool Renderer::hasTool(int slot) const {
    return isSector(slot) && m_items[static_cast<std::size_t>(slot)].assigned;
}

const Caption& Renderer::currentCaption(int slot) const {
    return hasTool(slot) ? m_items[static_cast<std::size_t>(slot)].caption : m_cancelCaption;
}

QString Renderer::caption(int slot) const {
    return currentCaption(slot).text.text();
}

const QPixmap& Renderer::icon(int slot) const {
    if (slot == cancel)
        return m_closeIcon;
    return m_items.at(static_cast<std::size_t>(slot)).icon;
}

QRect Renderer::highlightBounds(int slot) const {
    if (slot == cancel)
        return m_layout.circle(m_layout.hub() + 2).toAlignedRect();
    if (isSector(slot)) {
        const auto& shape = m_items[static_cast<std::size_t>(slot)].shape;
        return shape.boundingRect().adjusted(-2, -2, 2, 2).toAlignedRect();
    }
    return {};
}

void Renderer::drawSector(QPainter& painter, const Item& item, bool highlighted,
                          bool pressed) const {
    const QColor fill = pressed         ? m_colors.colorPrimaryBgHover
                        : highlighted   ? m_colors.colorPrimaryBg
                        : item.assigned ? m_colors.colorBgElevated
                                        : m_colors.colorBgLayout;
    painter.fillPath(item.shape, fill);
    drawIcon(painter, item.iconRect, highlighted ? item.highlightedIcon : item.icon);
}

void Renderer::drawHub(QPainter& painter, Highlight highlight) const {
    const bool hovered = highlight.hovered == cancel;
    painter.setPen(Qt::NoPen);
    painter.setBrush(hovered && highlight.pressed ? m_colors.colorPrimaryBgHover
                     : hovered                    ? m_colors.colorPrimaryBg
                                                  : m_colors.colorBgContainer);
    painter.drawEllipse(m_layout.circle(m_layout.hub()));

    const auto& label = currentCaption(highlight.hovered);
    const qreal iconSize = m_closeIcon.deviceIndependentSize().height();
    const qreal gap = iconSize * captionGapRatio;
    const auto center = m_layout.center();
    const qreal stackHeight = iconSize + gap + label.text.size().height();
    const qreal top = std::min(center.y() - stackHeight * 0.5, m_hubContent.bottom() - stackHeight);
    drawIcon(painter, {center.x() - iconSize * 0.5, top, iconSize, iconSize}, m_closeIcon);
    painter.setFont(label.font);
    painter.setPen(hasTool(highlight.hovered) ? m_colors.colorPrimaryText
                                              : m_colors.colorTextSecondary);
    painter.drawStaticText(QPointF(m_hubContent.left(), top + iconSize + gap), label.text);
}

void Renderer::paint(QPainter& painter, Highlight highlight) const {
    if (m_rings.front().faces.isNull())
        return;
    const int hoveredRing = Layout::ringOf(highlight.hovered);
    const bool sectorHighlighted = isSector(highlight.hovered) &&
                                   hoveredRing < m_layout.ringCount() &&
                                   (highlight.allowEmpty || hasTool(highlight.hovered));
    const bool hubHighlighted = highlight.hovered == cancel;

    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    for (int ring = 0; ring < m_layout.ringCount(); ++ring) {
        const auto& layer = m_rings[static_cast<std::size_t>(ring)];
        painter.setOpacity(hoveredRing < 0 || hoveredRing == ring ? 1.0 : 0.5);
        painter.drawPixmap(
            0, 0, sectorHighlighted && hoveredRing == ring ? layer.faces : layer.withBorders);
    }
    painter.setOpacity(1.0);
    drawHub(painter, highlight);

    if (sectorHighlighted) {
        const auto& item = m_items[static_cast<std::size_t>(highlight.hovered)];
        drawSector(painter, item, true, highlight.pressed);
        m_rings[static_cast<std::size_t>(hoveredRing)].sharedAndRingBorders.drawReplacing(
            painter, item.highlightedBorder);
    } else if (hubHighlighted) {
        m_sharedBorders.drawReplacing(painter, m_highlightedHub);
    } else {
        m_sharedBorders.draw(painter);
    }
    painter.restore();
}
} // namespace snow_shot::presentation::radial
