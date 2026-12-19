// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_COLORSWATCHBUTTON_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_COLORSWATCHBUTTON_H

#include "widgets/button.h"

#include <functional>

namespace adqt::widgets {
class AdColorPicker;
}

class ColorSwatchButton : public adqt::widgets::AdButton {
  public:
    explicit ColorSwatchButton(QWidget* parent = nullptr);

    static constexpr int SwatchSize = 18;
    static void drawSwatch(QPainter& painter, const QRectF& swatchRect, qreal physicalScale,
                           const QColor& color, const QColor& border, bool borderVisible,
                           bool showSlash = false);

    void setSwatchColor(const QColor& color);
    void setSwatchBorderVisible(bool visible);
    void setPhysicalScale(qreal scale);
    void commitControlScale(const adqt::widgets::AdControlScaleContext& context) override;
    [[nodiscard]] QColor swatchColor() const;

  protected:
    void paintEvent(QPaintEvent* event) override;

    void paintSwatch(QPaintEvent* event, bool showSlash);
    [[nodiscard]] qreal swatchPhysicalScale() const;

  private:
    QColor m_color;
    qreal m_physicalScale = 1.0;
    bool m_swatchBorderVisible = true;
};

class ColorPickerSamplerButton final : public ColorSwatchButton {
  public:
    static ColorPickerSamplerButton*
    install(adqt::widgets::AdColorPicker* picker, QObject* context,
            std::function<void(adqt::widgets::AdColorPicker*)> requestSampling);

  protected:
    void paintEvent(QPaintEvent* event) override;

  private:
    explicit ColorPickerSamplerButton(QWidget* parent);
};

#endif
