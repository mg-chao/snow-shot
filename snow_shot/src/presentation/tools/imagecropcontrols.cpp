// SPDX-License-Identifier: GPL-3.0-or-later
#include "imagecropcontrols.h"
#include "screenshottoolpalettestylepresets.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "widgets/color_picker.h"
#include "widgets/select.h"
#include "widgets/slider.h"
#include <QCoreApplication>
#include <QHBoxLayout>
#include <QStandardItemModel>

namespace snow_shot::presentation {

ImageCropControls::ImageCropControls(QWidget* parent, const ImageCropEffect& effect,
                                     const ScreenshotToolPaletteButtonMetrics& metrics,
                                     const std::function<void(QBoxLayout*)>& addSeparator)
    : QWidget(parent), m_effect(effect) {
    using Style = ImageCropEffect::Style;
    setObjectName(QStringLiteral("imageEditingCropStyleControls"));
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    ScreenshotToolPaletteSelectEditorConfig select;
    select.objectName = QStringLiteral("imageEditingCropStyle");
    select.baseWidth = 132;
    select.accessibleName =
        QString::fromLatin1(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Crop style"));
    select.placeholder = select.accessibleName;
    m_style = createScreenshotToolPaletteSelectEditor(this, select, metrics);
    m_style.select->setFocusPolicy(Qt::StrongFocus);
    auto* model = new QStandardItemModel(m_style.select);
    const auto addStyle = [model](Style style, const char* label) {
        auto* item = new QStandardItem;
        item->setData(static_cast<int>(style), adqt::widgets::AdSelect::DefaultValueRole);
        setScreenshotToolPaletteItemTranslationSource(item, label);
        model->appendRow(item);
    };
    addStyle(Style::None, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "No effect"));
    addStyle(Style::Sawtooth, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sawtooth"));
    addStyle(Style::TornPaper, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Torn Paper"));
    addStyle(Style::Wave, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Wave"));
    m_style.select->setModel(model);
    m_style.select->setCurrentValue(static_cast<int>(m_effect.style));
    layout->addWidget(m_style.select);
    QObject::connect(m_style.select, &adqt::widgets::AdSelect::currentValueChanged, this,
                     [this](const QVariant& value) {
                         if (!value.isValid())
                             return;
                         m_effect.style = static_cast<Style>(value.toInt());
                         emit effectChanged(m_effect);
                     });

    addSeparator(layout);
    ScreenshotToolPaletteSliderEditorConfig size;
    size.iconObjectName = QStringLiteral("imageEditingCropSizeIcon");
    size.sliderObjectName = QStringLiteral("imageEditingCropSizeSlider");
    size.accessibleName =
        QString::fromLatin1(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Effect size"));
    size.sliderTooltip = size.accessibleName;
    size.iconRef = icons::custom::outlined::CropEffectSize();
    size.initialValue = m_effect.size;
    size.baseIconSize = 16;
    m_size = createScreenshotToolPaletteSliderEditor(layout, this, size, metrics);
    m_size.slider->setRange(ImageCropEffect::minimumSize, ImageCropEffect::maximumSize);
    m_size.slider->setFocusPolicy(Qt::StrongFocus);
    m_size.slider->setTooltipFormatter([](double value) {
        return QCoreApplication::translate("ScreenshotToolPalette", "%1 px").arg(qRound(value));
    });
    retranslateUi();
    QObject::connect(m_size.slider, &adqt::widgets::AdSlider::valueChanged, this,
                     [this](double value) {
                         m_effect.size = qRound(value);
                         retranslateUi();
                         emit effectChanged(m_effect);
                     });

    addSeparator(layout);
    ScreenshotToolPaletteColorEditorConfig color;
    color.accessibleName =
        QString::fromLatin1(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Gap color"));
    color.pickerObjectName = QStringLiteral("imageEditingCropGapColorPicker");
    color.triggerObjectName = QStringLiteral("imageEditingCropGapColorTrigger");
    color.presetValues = style_presets::strokeColors();
    color.presetSource = snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    color.presetTooltip = [](const QColor& swatch) {
        return ScreenshotToolPaletteTranslationText(
                   QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Gap color %1"))
            .arg(swatch.name());
    };
    const auto setGapColor = [this](const QColor& value) {
        if (!value.isValid())
            return;
        m_effect.gapColor = value;
        m_color.update(value, false);
        emit effectChanged(m_effect);
    };
    ScreenshotToolPaletteEditorServices services;
    services.canvasColorSamplingRequested = [this](adqt::widgets::AdColorPicker* picker) {
        emit canvasColorSamplingRequested(picker);
    };
    m_color.build(layout, this, this, color, m_effect.gapColor, setGapColor, {}, services, metrics);
    auto* picker = m_color.picker();
    picker->setAllowClear(true);
    QObject::connect(picker, &adqt::widgets::AdColorPicker::cleared, this,
                     [setGapColor] { setGapColor(Qt::transparent); });
}

void ImageCropControls::refreshMetrics(const ScreenshotToolPaletteButtonMetrics& metrics) {
    configureScreenshotToolPaletteSelectEditor(m_style, metrics);
    configureScreenshotToolPaletteSliderEditor(m_size, metrics);
    m_color.refreshMetrics(metrics);
    m_color.resetPopupMetrics(metrics);
}

void ImageCropControls::refreshThemeIcons(const ScreenshotToolPaletteButtonMetrics& metrics) {
    configureScreenshotToolPaletteSliderEditor(m_size, metrics);
}

void ImageCropControls::retranslateUi() {
    m_size.slider->setAccessibleDescription(m_size.slider->tooltipFormatter()(m_effect.size));
}

} // namespace snow_shot::presentation
