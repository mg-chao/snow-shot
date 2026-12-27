// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "screenshottoolpalettestylecomponents.h"
#include "snow_shot/imagecropeffect.h"
#include <QWidget>

namespace snow_shot::presentation {

// One row shared by both crop axes. The editor owns the settings between activations.
class ImageCropControls final : public QWidget {
    Q_OBJECT
  public:
    ImageCropControls(QWidget* parent, const ImageCropEffect& effect,
                      const ScreenshotToolPaletteButtonMetrics& metrics,
                      const std::function<void(QBoxLayout*)>& addSeparator);
    void refreshMetrics(const ScreenshotToolPaletteButtonMetrics& metrics);
    void refreshThemeIcons(const ScreenshotToolPaletteButtonMetrics& metrics);
    void retranslateUi();

  signals:
    void effectChanged(const snow_shot::ImageCropEffect& effect);
    void canvasColorSamplingRequested(adqt::widgets::AdColorPicker* picker);

  private:
    ImageCropEffect m_effect;
    ScreenshotToolPaletteSelectEditor m_style;
    ScreenshotToolPaletteSliderEditor m_size;
    ScreenshotToolPaletteColorEditor m_color;
};

} // namespace snow_shot::presentation
