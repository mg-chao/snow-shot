// SPDX-License-Identifier: GPL-3.0-only
#include "snow_shot/presentation/components/collagepdfsettingswidget.h"

#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/presentation/components/pdfpageeditor.h"
#include "theme/theme_manager.h"
#include "widgets/button.h"
#include "widgets/form.h"
#include "widgets/input.h"
#include "widgets/segmented.h"
#include "widgets/slider.h"

#include <QCoreApplication>
#include <QEvent>
#include <QGridLayout>
#include <QLocale>
#include <QPainter>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <algorithm>
#include <array>
#include <cmath>

namespace snow_shot::presentation::components {
namespace {
using adqt::widgets::AdButton;
using adqt::widgets::AdForm;
using adqt::widgets::AdFormItem;
using adqt::widgets::AdLineEdit;
using adqt::widgets::AdSegmented;
using adqt::widgets::AdSlider;

QString text(const char* source) {
    return QCoreApplication::translate("ImageStitchingPdfSettingsWidget", source);
}

[[maybe_unused]] constexpr const char* labels[] = {
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Stitching method"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Page-based stitching"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Template-based stitching"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Template"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Two images"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "ID card"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Three images"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Four images"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Five images"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Six images"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Seven images"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Eight images"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Nine images"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Image spacing"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Export mode"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Combined export"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "Per-page export"),
    QT_TRANSLATE_NOOP("ImageStitchingPdfSettingsWidget", "mm"),
};

class TemplateButton final : public AdButton {
  public:
    TemplateButton(ImageStitchingPdfTemplateType type, QWidget* parent)
        : AdButton(parent), m_type(type) {
        setCheckable(true);
        setCheckedUsesActiveStyle(false);
        setMinimumSize(42, 48);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFocusPolicy(Qt::StrongFocus);
    }

    void setSelected(bool selected, bool landscape) {
        setChecked(selected);
        setButtonStyle(selected ? ButtonStyle::Tonal : ButtonStyle::Outline);
        setAccentRole(selected ? AccentRole::Primary : AccentRole::Neutral);
        m_landscape = landscape;
        update();
    }

  protected:
    void paintEvent(QPaintEvent* event) override {
        AdButton::paintEvent(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
        const QColor color = isChecked() ? theme.colorPrimary : theme.colorTextSecondary;
        painter.setPen(QPen(color, 1));
        painter.setBrush(Qt::NoBrush);
        if (!isEnabled())
            painter.setOpacity(.4);
        const QSizeF size = m_landscape ? QSizeF(30, 22) : QSizeF(22, 30);
        const QRectF paper(QRectF(rect()).center() - QPointF(size.width(), size.height()) / 2,
                           size);
        painter.drawRoundedRect(paper, 1, 1);
        const QRectF content = paper.adjusted(3, 3, -3, -3);
        if (m_type == ImageStitchingPdfTemplateType::IdCard) {
            constexpr qreal ratio = 85.6 / 53.98;
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            for (int index = 0; index < 2; ++index) {
                const QRectF section =
                    m_landscape ? QRectF(content.x() + index * content.width() / 2, content.y(),
                                         content.width() / 2, content.height())
                                : QRectF(content.x(), content.y() + index * content.height() / 2,
                                         content.width(), content.height() / 2);
                const qreal width = std::min({.41 * std::min(paper.width(), paper.height()),
                                              section.width(), section.height() * ratio});
                const QSizeF card(width, width / ratio);
                painter.drawRect(
                    QRectF(section.center() - QPointF(card.width(), card.height()) / 2, card));
            }
            return;
        }
        QVector<QRectF> cells;
        const auto column = [&cells](int index, int columns, int rows) {
            constexpr qreal gap = .065;
            const qreal width = (1 - gap * (columns - 1)) / columns;
            const qreal height = (1 - gap * (rows - 1)) / rows;
            for (int row = 0; row < rows; ++row)
                cells.append(QRectF(index * (width + gap), row * (height + gap), width, height));
        };
        switch (m_type) {
        case ImageStitchingPdfTemplateType::IdCard:
            break;
        case ImageStitchingPdfTemplateType::TwoImages:
            column(0, 1, 2);
            break;
        case ImageStitchingPdfTemplateType::ThreeImages:
            column(0, 1, 3);
            break;
        case ImageStitchingPdfTemplateType::FourImages:
            column(0, 2, 2);
            column(1, 2, 2);
            break;
        case ImageStitchingPdfTemplateType::FiveImages:
            column(0, 2, 2);
            column(1, 2, 3);
            break;
        case ImageStitchingPdfTemplateType::SixImages:
            column(0, 2, 3);
            column(1, 2, 3);
            break;
        case ImageStitchingPdfTemplateType::SevenImages:
            column(0, 2, 3);
            column(1, 2, 4);
            break;
        case ImageStitchingPdfTemplateType::EightImages:
            column(0, 2, 4);
            column(1, 2, 4);
            break;
        case ImageStitchingPdfTemplateType::NineImages:
            for (int index = 0; index < 3; ++index)
                column(index, 3, 3);
            break;
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        for (auto cell : cells) {
            if (m_landscape)
                cell = QRectF(cell.y(), cell.x(), cell.height(), cell.width());
            painter.drawRect(QRectF(
                content.x() + cell.x() * content.width(), content.y() + cell.y() * content.height(),
                cell.width() * content.width(), cell.height() * content.height()));
        }
    }

  private:
    ImageStitchingPdfTemplateType m_type;
    bool m_landscape = false;
};
} // namespace

struct ImageStitchingPdfSettingsWidget::Impl final {
    ImageStitchingPdfSettingsWidget* owner;
    ImageStitchingDocument* document;
    AdForm* form;
    AdSegmented* method;
    AdFormItem* methodField;
    AdFormItem* templateField;
    std::array<TemplateButton*, 9> templates{};
    AdFormItem* spacingField;
    AdLineEdit* spacing;
    PdfPageEditor* page;
    AdSegmented* exportMode;
    AdSlider* imageQuality;
    AdFormItem* exportField;
    AdFormItem* imageQualityField;
    bool syncing = false;

    void edit(const QString& field, const std::function<void(ImageStitchingPdfSettings&)>& change) {
        if (syncing || !owner->isEnabled())
            return;
        auto settings = document->pdfSettings();
        change(settings);
        document->setPdfSettings(settings);
        emit owner->settingsEdited(field);
    }

    void refresh() {
        syncing = true;
        const auto settings = document->pdfSettings();
        const bool templateBased =
            settings.stitchingMethod == ImageStitchingPdfStitchingMethod::TemplateBased;
        method->setCurrentValue(static_cast<int>(settings.stitchingMethod));
        templateField->setItemHidden(!templateBased);
        for (std::size_t index = 0; index < templates.size(); ++index)
            templates[index]->setSelected(
                static_cast<int>(settings.templateType) == static_cast<int>(index),
                settings.activePage().paperOrientation() == pdf::Orientation::Landscape);
        page->setPage(settings.activePage(), !templateBased);
        exportMode->setCurrentValue(static_cast<int>(settings.exportMode));
        if (imageQuality->value() != settings.imageQuality)
            imageQuality->setValue(settings.imageQuality);
        spacingField->setItemHidden(!templateBased);
        PdfPageEditor::setMillimeters(spacing, settings.imageSpacingMm);
        const auto errors = validateImageStitchingPdfSettings(settings);
        const auto showError = [&errors](AdFormItem* field, const QString& key) {
            const auto error = errors.value(key);
            field->setValidateStatus(error.isEmpty() ? AdFormItem::ValidateStatus::None
                                                     : AdFormItem::ValidateStatus::Error);
            field->setHelpText(error);
        };
        showError(methodField, QStringLiteral("stitching_method"));
        showError(templateField, QStringLiteral("template_type"));
        showError(exportField, QStringLiteral("export_mode"));
        showError(imageQualityField, QStringLiteral("image_quality"));
        showError(spacingField, QStringLiteral("image_spacing_mm"));
        const auto error = errors.value(QStringLiteral("image_spacing_mm"));
        spacing->setStatus(error.isEmpty() ? AdLineEdit::Status::None : AdLineEdit::Status::Error);
        spacing->setAccessibleDescription(error);
        syncing = false;
    }
};

ImageStitchingPdfSettingsWidget::ImageStitchingPdfSettingsWidget(ImageStitchingDocument* document,
                                                                 QWidget* parent)
    : QWidget(parent), m_impl(std::make_unique<Impl>()) {
    auto& d = *m_impl;
    d.owner = this;
    d.document = document;
    setObjectName(QStringLiteral("collagePdfSettings"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    d.form = new AdForm(this);
    d.form->setFormLayout(AdForm::FormLayout::Vertical);
    d.form->setRequiredMark(AdForm::RequiredMark::Hidden);
    d.form->setColon(false);
    layout->addWidget(d.form, 0, Qt::AlignTop);
    d.method = new AdSegmented(d.form);
    d.method->setObjectName(QStringLiteral("collagePdfStitchingMethod"));
    d.method->setDistribution(AdSegmented::Distribution::Fill);
    d.method->addOption({}, static_cast<int>(ImageStitchingPdfStitchingMethod::PageBased));
    d.method->addOption({}, static_cast<int>(ImageStitchingPdfStitchingMethod::TemplateBased));
    d.methodField = d.form->addField({}, d.method, QStringLiteral("stitching_method"));
    d.methodField->setValidateOnChange(false);
    auto* templateButtons = new QWidget(d.form);
    templateButtons->setObjectName(QStringLiteral("collagePdfTemplates"));
    auto* templateGrid = new QGridLayout(templateButtons);
    templateGrid->setContentsMargins(0, 0, 0, 0);
    templateGrid->setSpacing(6);
    constexpr std::array<const char*, 9> templateNames{"TwoImages",   "IdCard",      "ThreeImages",
                                                       "FourImages",  "FiveImages",  "SixImages",
                                                       "SevenImages", "EightImages", "NineImages"};
    for (std::size_t index = 0; index < d.templates.size(); ++index) {
        const auto type = static_cast<ImageStitchingPdfTemplateType>(index);
        auto* button = new TemplateButton(type, templateButtons);
        button->setObjectName(QStringLiteral("collagePdfTemplate") +
                              QString::fromLatin1(templateNames[index]));
        d.templates[index] = button;
        templateGrid->addWidget(button, static_cast<int>(index / 3), static_cast<int>(index % 3));
        connect(button, &AdButton::clicked, this, [this, type] {
            m_impl->edit(
                QStringLiteral("template_type"),
                [type](ImageStitchingPdfSettings& settings) { settings.templateType = type; });
            m_impl->refresh();
        });
    }
    d.templateField = d.form->addField({}, templateButtons, QStringLiteral("template_type"));
    d.templateField->setValidateOnChange(false);
    d.page = new PdfPageEditor(d.form);
    d.form->addField({}, d.page, QStringLiteral("pdf-page"))->setNoStyle(true);
    d.spacingField = new AdFormItem(d.page);
    d.spacingField->setItemLayout(AdFormItem::ItemLayout::Vertical);
    d.spacingField->setValidateOnChange(false);
    d.spacing = new AdLineEdit(d.spacingField);
    d.spacing->setObjectName(QStringLiteral("collagePdfImageSpacing"));
    d.spacing->setInputMethodHints(Qt::ImhFormattedNumbersOnly);
    d.spacingField->setControlWidget(d.spacing);
    d.page->addMarginRowField(d.spacingField);
    d.exportMode = new AdSegmented(d.form);
    d.exportMode->setObjectName(QStringLiteral("collagePdfExportMode"));
    d.exportMode->setDistribution(AdSegmented::Distribution::Fill);
    d.exportMode->addOption({}, 0);
    d.exportMode->addOption({}, 1);
    d.exportField = d.form->addField({}, d.exportMode, QStringLiteral("export_mode"));
    d.exportField->setValidateOnChange(false);
    d.imageQuality = new AdSlider(d.form);
    d.imageQuality->setObjectName(QStringLiteral("collagePdfImageQuality"));
    d.imageQuality->setRange(0, 100);
    d.imageQuality->setSingleStep(1);
    d.imageQuality->setTracking(false);
    d.imageQualityField = d.form->addField({}, d.imageQuality, QStringLiteral("image_quality"));
    d.imageQualityField->setValidateOnChange(false);
    connect(d.method, &AdSegmented::currentValueChanged, this, [this](const QVariant& value) {
        m_impl->edit(QStringLiteral("stitching_method"),
                     [&value](ImageStitchingPdfSettings& settings) {
                         settings.stitchingMethod =
                             static_cast<ImageStitchingPdfStitchingMethod>(value.toInt());
                     });
    });
    connect(d.page, &PdfPageEditor::pageEdited, this, [&d](const QString& field) {
        const bool templatePaper =
            field == u"paper_size" && d.document->pdfSettings().templateBased();
        d.edit(
            templatePaper ? QStringLiteral("template_paper_size") : field,
            [&d](ImageStitchingPdfSettings& settings) { settings.setActivePage(d.page->page()); });
    });
    connect(d.spacing, &QLineEdit::textChanged, this, [&d] {
        d.edit(QStringLiteral("image_spacing_mm"), [&d](ImageStitchingPdfSettings& settings) {
            settings.imageSpacingMm = PdfPageEditor::readMillimeters(d.spacing);
        });
    });
    connect(d.exportMode, &AdSegmented::currentValueChanged, this, [this](const QVariant& value) {
        m_impl->edit(QStringLiteral("export_mode"), [&value](ImageStitchingPdfSettings& settings) {
            settings.exportMode = static_cast<ImageStitchingPdfExportMode>(value.toInt());
        });
    });
    connect(d.imageQuality, &AdSlider::valueChanged, this, [&d](double value) {
        d.edit(QStringLiteral("image_quality"), [value](ImageStitchingPdfSettings& settings) {
            settings.imageQuality = qRound(value);
        });
    });
    connect(document, &ImageStitchingDocument::changed, this, [this] { m_impl->refresh(); });
    retranslateUi();
}

ImageStitchingPdfSettingsWidget::~ImageStitchingPdfSettingsWidget() = default;

void ImageStitchingPdfSettingsWidget::retranslateUi() {
    auto& d = *m_impl;
    d.syncing = true;
    d.method->setOptionLabel(0, text("Page-based stitching"));
    d.method->setOptionLabel(1, text("Template-based stitching"));
    d.methodField->setLabel(text("Stitching method"));
    d.method->setAccessibleName(text("Stitching method"));
    d.templateField->setLabel(text("Template"));
    constexpr std::array<const char*, 9> templates{"Two images",   "ID card",      "Three images",
                                                   "Four images",  "Five images",  "Six images",
                                                   "Seven images", "Eight images", "Nine images"};
    for (std::size_t index = 0; index < d.templates.size(); ++index) {
        d.templates[index]->setToolTip(text(templates[index]));
        d.templates[index]->setAccessibleName(text(templates[index]));
    }
    d.spacingField->setLabel(text("Image spacing"));
    d.spacing->setAccessibleName(text("Image spacing"));
    d.spacing->setSuffixText(text("mm"));
    d.exportField->setLabel(text("Export mode"));
    d.exportMode->setAccessibleName(text("Export mode"));
    d.exportMode->setOptionLabel(0, text("Combined export"));
    d.exportMode->setOptionLabel(1, text("Per-page export"));
    const auto qualityLabel = QCoreApplication::translate("ScreenshotSaveAsFileDialog", "Quality");
    d.imageQualityField->setLabel(qualityLabel);
    d.imageQuality->setAccessibleName(qualityLabel);
    AdSlider::Mark minimumMark;
    minimumMark.label = QCoreApplication::translate("ScreenshotSaveAsFileDialog", "0%");
    AdSlider::Mark maximumMark;
    maximumMark.label = QCoreApplication::translate("ScreenshotSaveAsFileDialog", "Lossless");
    d.imageQuality->setMarks(
        {{d.imageQuality->minimum(), minimumMark}, {d.imageQuality->maximum(), maximumMark}});
    d.syncing = false;
    d.refresh();
}

void ImageStitchingPdfSettingsWidget::changeEvent(QEvent* event) {
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QWidget::changeEvent(event);
}

} // namespace snow_shot::presentation::components
