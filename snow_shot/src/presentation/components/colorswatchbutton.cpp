// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/components/colorswatchbutton.h"
#include "snow_shot/presentation/components/icons/iconrenderutils.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "widgets/color_picker.h"
#include "widgets/control_scale.h"

#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <algorithm>
#include <cmath>
#include <utility>

ColorSwatchButton::ColorSwatchButton(QWidget* parent) : adqt::widgets::AdButton(parent) {}

void ColorSwatchButton::drawSwatch(QPainter& painter, const QRectF& swatchRect, qreal physicalScale,
                                   const QColor& color, const QColor& border, bool borderVisible,
                                   bool showSlash) {
    if (swatchRect.isEmpty()) {
        return;
    }

    QPainterPath path;
    const qreal radius = std::max<qreal>(1.0, 3.0 * physicalScale);
    path.addRoundedRect(swatchRect, radius, radius);

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    const QColor baseColor =
        scheme.map.colorBgContainer.isValid() ? scheme.map.colorBgContainer : QColor(Qt::white);
    const QColor alternateColor = scheme.map.colorFillTertiary.isValid()
                                      ? scheme.map.colorFillTertiary
                                      : QColor(0xf0, 0xf0, 0xf0);
    const QColor errorColor =
        scheme.map.colorError.isValid() ? scheme.map.colorError : QColor(0xff, 0x4d, 0x4f);

    if (color.alpha() < 255) {
        painter.fillPath(path, baseColor);
        painter.save();
        painter.setClipPath(path);
        const int tileSize = std::max(1, qRound(4.0 * physicalScale));
        for (int y = static_cast<int>(swatchRect.top()); y < swatchRect.bottom(); y += tileSize) {
            for (int x = static_cast<int>(swatchRect.left()); x < swatchRect.right();
                 x += tileSize) {
                const bool alternate = ((x / tileSize) + (y / tileSize)) % 2 == 0;
                painter.fillRect(QRectF(x, y, tileSize, tileSize),
                                 alternate ? alternateColor : baseColor);
            }
        }
        painter.restore();
    }
    painter.fillPath(path, color);
    if (showSlash || color.alpha() == 0) {
        painter.save();
        painter.setClipPath(path);
        painter.setPen(QPen(errorColor, std::max<qreal>(0.5, 1.5 * physicalScale)));
        painter.drawLine(swatchRect.bottomLeft(), swatchRect.topRight());
        painter.restore();
    }

    if (borderVisible) {
        painter.setPen(QPen(border, std::max<qreal>(0.5, 1.0 * physicalScale)));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    }
}

void ColorSwatchButton::commitControlScale(const adqt::widgets::AdControlScaleContext& context) {
    adqt::widgets::AdButton::commitControlScale(context);
    setPhysicalScale(context.logicalScale);
}

void ColorSwatchButton::setSwatchColor(const QColor& color) {
    if (m_color == color) {
        return;
    }
    m_color = color;
    update();
}

void ColorSwatchButton::setSwatchBorderVisible(bool visible) {
    if (m_swatchBorderVisible == visible) {
        return;
    }
    m_swatchBorderVisible = visible;
    update();
}

void ColorSwatchButton::setPhysicalScale(qreal scale) {
    if (!std::isfinite(scale) || scale <= 0.0) {
        scale = 1.0;
    }
    scale = std::clamp<qreal>(scale, 0.25, 4.0);
    if (qFuzzyCompare(m_physicalScale + 1.0, scale + 1.0)) {
        return;
    }
    m_physicalScale = scale;
    update();
}

QColor ColorSwatchButton::swatchColor() const {
    return m_color;
}

qreal ColorSwatchButton::swatchPhysicalScale() const {
    return m_physicalScale;
}

void ColorSwatchButton::paintEvent(QPaintEvent* event) {
    paintSwatch(event, false);
}

void ColorSwatchButton::paintSwatch(QPaintEvent* event, bool showSlash) {
    adqt::widgets::AdButton::paintEvent(event);

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    QColor border = scheme.map.colorBorder;
    if (buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Solid) {
        border = scheme.map.colorWhite;
    }
    if (!border.isValid()) {
        border = QColor(QStringLiteral("#d9d9d9"));
    }

    const QColor swatch = m_color.isValid() ? m_color : QColor(Qt::transparent);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal inset = std::max<qreal>(1.0, 4.0 * m_physicalScale);
    const qreal swatchSide =
        qMin<qreal>(SwatchSize * m_physicalScale, qMin(width(), height()) - inset);
    const QRectF swatchRect(QRectF(rect()).center().x() - swatchSide / 2.0,
                            QRectF(rect()).center().y() - swatchSide / 2.0, swatchSide, swatchSide);
    drawSwatch(painter, swatchRect, m_physicalScale, swatch, border, m_swatchBorderVisible,
               showSlash);
}

ColorPickerSamplerButton::ColorPickerSamplerButton(QWidget* parent) : ColorSwatchButton(parent) {
    setSizeClass(adqt::widgets::AdButton::SizeClass::Small);
    setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Outline);
    setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
}

void ColorPickerSamplerButton::paintEvent(QPaintEvent* event) {
    ColorSwatchButton::paintEvent(event);

    const QColor color = swatchColor();
    const int lightness = color.isValid() && color.alpha() > 0 ? qGray(color.rgb()) : 255;
    const QColor iconColor = lightness >= 136 ? QColor(Qt::black) : QColor(Qt::white);
    const int iconSide = qBound(10, qRound(14.0 * swatchPhysicalScale()), qMin(width(), height()));
    const QRect iconRect((width() - iconSide) / 2, (height() - iconSide) / 2, iconSide, iconSide);
    const QPixmap icon = snow_shot::presentation::icons::renderTintedIconPixmap(
        snow_shot::presentation::icons::custom::outlined::ColorPicker(), iconRect.size(),
        devicePixelRatioF(), iconColor);
    if (icon.isNull()) {
        return;
    }
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.drawPixmap(iconRect, icon);
}

ColorPickerSamplerButton* ColorPickerSamplerButton::install(
    adqt::widgets::AdColorPicker* picker, QObject* context,
    std::function<void(adqt::widgets::AdColorPicker*)> requestSampling) {
    auto* sampler = new ColorPickerSamplerButton(picker);
    const auto syncColor = [sampler](const adqt::widgets::AdColorValue& value) {
        sampler->setSwatchColor(value.isSolid() && value.solidColor.isValid()
                                    ? value.solidColor
                                    : QColor(Qt::transparent));
    };
    // The toolbar blocks picker signals when applying presets and selection changes.
    auto* state = picker->state();
    syncColor(state->value());
    connect(state, &adqt::widgets::AdColorPickerState::valueChanged, sampler, syncColor);
    connect(sampler, &QAbstractButton::clicked, context,
            [picker = QPointer(picker), context = QPointer(context),
             requestSampling = std::move(requestSampling)] {
                if (!picker)
                    return;
                picker->setPopupVisible(false);
                if (picker && context)
                    requestSampling(picker);
            });
    picker->setPreviewContent(sampler);
    return sampler;
}
