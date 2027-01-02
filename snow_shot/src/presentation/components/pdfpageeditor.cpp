// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/components/pdfpageeditor.h"
#include "snow_shot/presentation/pdfpaperlabels.h"

#include "widgets/form.h"
#include "widgets/input.h"
#include "widgets/segmented.h"
#include "widgets/select.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QLocale>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <limits>

using namespace snow_shot::pdf;
using adqt::widgets::AdFormItem;
using adqt::widgets::AdLineEdit;
using adqt::widgets::AdSegmented;
using adqt::widgets::AdSelect;

qreal PdfPageEditor::readMillimeters(const AdLineEdit* field) {
    bool ok = false;
    const auto text = field->text().trimmed();
    auto value = field->locale().toDouble(text, &ok);
    if (!ok)
        value = QLocale::c().toDouble(text, &ok);
    return ok && std::isfinite(value) ? value : std::numeric_limits<qreal>::quiet_NaN();
}

void PdfPageEditor::setMillimeters(AdLineEdit* field, qreal value) {
    // Do not replace partially typed numbers, move the cursor or round a saved dimension.
    if (sameNumber(readMillimeters(field), value))
        return;
    const QSignalBlocker blocker(field);
    field->setText(std::isfinite(value)
                       ? field->locale().toString(value, 'g', QLocale::FloatingPointShortest)
                       : QString{});
}

PdfPageEditor::PdfPageEditor(QWidget* parent) : QWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    const auto row = [this](QWidget* control) {
        auto* field = new AdFormItem(this);
        field->setItemLayout(AdFormItem::ItemLayout::Vertical);
        field->setValidateOnChange(false);
        field->setControlWidget(control);
        return field;
    };
    m_paper = new AdSelect(this);
    m_paper->setObjectName(QStringLiteral("pdfPaperSize"));
    m_paperField = row(m_paper);
    layout->addWidget(m_paperField);
    m_orientation = new AdSegmented(this);
    m_orientation->setObjectName(QStringLiteral("pdfOrientation"));
    m_orientation->setDistribution(AdSegmented::Distribution::Fill);
    m_orientationField = row(m_orientation);
    layout->addWidget(m_orientationField);

    const auto number = [this](const QString& name, const QString& key, auto apply) {
        auto* input = new AdLineEdit(this);
        input->setObjectName(name);
        input->setInputMethodHints(Qt::ImhFormattedNumbersOnly);
        input->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(input, &QLineEdit::textChanged, this, [this, input, key, apply] {
            apply(readMillimeters(input));
            refresh();
            emit pageEdited(key);
        });
        return input;
    };
    m_width = number(QStringLiteral("pdfWidthMm"), QStringLiteral("custom_width_mm"),
                     [this](qreal value) { m_page.customMillimeters.setWidth(value); });
    m_height = number(QStringLiteral("pdfHeightMm"), QStringLiteral("custom_height_mm"),
                      [this](qreal value) { m_page.customMillimeters.setHeight(value); });
    m_margin = number(QStringLiteral("pdfMarginMm"), QStringLiteral("margin_mm"),
                      [this](qreal value) { m_page.margins = uniformMargins(value); });
    const auto columns = [layout](QWidget* parent) {
        auto* fields = new QHBoxLayout(parent);
        fields->setContentsMargins(0, 0, 0, 0);
        fields->setSpacing(12);
        layout->addWidget(parent);
        return fields;
    };
    m_dimensions = new QWidget(this);
    m_dimensions->setObjectName(QStringLiteral("pdfCustomPaper"));
    auto* dimensions = columns(m_dimensions);
    m_widthField = row(m_width);
    m_heightField = row(m_height);
    dimensions->addWidget(m_widthField, 1);
    dimensions->addWidget(m_heightField, 1);
    m_spacing = new QWidget(this);
    m_marginRow = columns(m_spacing);
    m_marginField = row(m_margin);
    m_marginRow->addWidget(m_marginField, 1);

    connect(m_paper, &AdSelect::currentValueChanged, this, [this](const QVariant& value) {
        const auto paper = paperForKey(value.toString());
        if (!paper || (!m_allowImageSize && *paper == PaperSize::ImageSize))
            return;
        m_page.paperSize = *paper;
        refresh();
        emit pageEdited(QStringLiteral("paper_size"));
    });
    connect(m_orientation, &AdSegmented::currentValueChanged, this, [this](const QVariant& value) {
        const auto orientation = static_cast<Orientation>(value.toInt());
        const bool custom = m_page.paperSize == PaperSize::Custom;
        if (custom) {
            m_page.customMillimeters = oriented(m_page.customMillimeters, orientation);
            setMillimeters(m_width, m_page.customMillimeters.width());
            setMillimeters(m_height, m_page.customMillimeters.height());
        } else {
            m_page.orientation = orientation;
        }
        refresh();
        emit pageEdited(custom ? QStringLiteral("custom_size") : QStringLiteral("orientation"));
    });
    retranslateUi();
    setPage({});
}

void PdfPageEditor::addMarginRowField(AdFormItem* field) {
    m_marginRow->addWidget(field, 1);
}

void PdfPageEditor::setPage(const PageSettings& settings, bool allowImageSize) {
    const QSignalBlocker blocker(m_paper);
    m_page = settings;
    if (m_allowImageSize != allowImageSize) {
        m_allowImageSize = allowImageSize;
        updatePapers();
    }
    m_paper->setCurrentValue(paperKey(settings.paperSize));
    setMillimeters(m_width, settings.customMillimeters.width());
    setMillimeters(m_height, settings.customMillimeters.height());
    setMillimeters(m_margin, settings.margins.top());
    refresh();
}

void PdfPageEditor::refresh() {
    const auto errors = snow_shot::presentation::pdfPageErrors(m_page, m_allowImageSize);
    const bool custom = m_page.paperSize == PaperSize::Custom;
    const bool image = m_allowImageSize && m_page.paperSize == PaperSize::ImageSize;
    const QSignalBlocker blocker(m_orientation);
    m_orientationField->setItemHidden(image);
    m_spacing->setVisible(!image);
    m_dimensions->setVisible(custom);
    m_orientation->setEnabled(
        !custom || (validDimension(m_page.customMillimeters.width()) &&
                    validDimension(m_page.customMillimeters.height()) &&
                    m_page.customMillimeters.width() != m_page.customMillimeters.height()));
    m_orientation->setCurrentValue(static_cast<int>(m_page.paperOrientation()));

    const auto error = [](AdFormItem* field, const QString& message, AdLineEdit* input = nullptr) {
        field->setValidateStatus(message.isEmpty() ? AdFormItem::ValidateStatus::None
                                                   : AdFormItem::ValidateStatus::Error);
        field->setHelpText(message);
        if (input) {
            input->setStatus(message.isEmpty() ? AdLineEdit::Status::None
                                               : AdLineEdit::Status::Error);
            input->setAccessibleDescription(message);
        }
    };
    m_paper->setStatus(errors.contains(QStringLiteral("paper_size")) ? AdSelect::Status::Error
                                                                     : AdSelect::Status::None);
    error(m_paperField, errors.value(QStringLiteral("paper_size")));
    error(m_orientationField, errors.value(QStringLiteral("orientation")));
    error(m_widthField, errors.value(QStringLiteral("custom_width_mm")), m_width);
    error(m_heightField, errors.value(QStringLiteral("custom_height_mm")), m_height);
    QStringList margins;
    for (auto it = errors.cbegin(); it != errors.cend(); ++it)
        if (it.key().startsWith(u"margin_") && !margins.contains(it.value()))
            margins.append(it.value());
    error(m_marginField, margins.join(QLatin1Char('\n')), m_margin);
    setAccessibleDescription(errors.isEmpty() ? QString{} : errors.first());
}

void PdfPageEditor::updatePapers() {
    const QSignalBlocker blocker(m_paper);
    QVector<AdSelect::Option> options;
    for (const auto& paper : papers) {
        if (!m_allowImageSize && paper.size == PaperSize::ImageSize)
            continue;
        options.append({paper.key.toString(),
                        snow_shot::presentation::pdfPaperLabel(paper.size).translated()});
    }
    m_paper->setOptions(options);
    m_paper->setCurrentValue(paperKey(m_page.paperSize));
}

void PdfPageEditor::retranslateUi() {
    updatePapers();
    m_paper->setAccessibleName(tr("Paper size"));
    m_orientation->setAccessibleName(tr("Paper orientation"));
    m_widthField->setLabel(tr("Width"));
    m_heightField->setLabel(tr("Height"));
    m_width->setAccessibleName(tr("Custom paper width"));
    m_height->setAccessibleName(tr("Custom paper height"));
    m_width->setPlaceholderText(tr("Width"));
    m_height->setPlaceholderText(tr("Height"));
    m_margin->setAccessibleName(tr("Page margin"));
    m_paperField->setLabel(m_paper->accessibleName());
    m_orientationField->setLabel(m_orientation->accessibleName());
    m_marginField->setLabel(m_margin->accessibleName());
    for (auto* field : {m_width, m_height, m_margin}) {
        field->setSuffixText(tr("mm"));
        field->setToolTip(field->accessibleName());
    }
    const QSignalBlocker orientationBlocker(m_orientation);
    m_orientation->setOptions(
        {{static_cast<int>(Orientation::Portrait), tr("Portrait"), {}, {}, true, {}},
         {static_cast<int>(Orientation::Landscape), tr("Landscape"), {}, {}, true, {}}});
    refresh();
}

void PdfPageEditor::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
}
