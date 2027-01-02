// SPDX-License-Identifier: GPL-3.0-only
#ifndef SNOW_SHOT_PRESENTATION_COLLAGESETTINGSSTORE_H
#define SNOW_SHOT_PRESENTATION_COLLAGESETTINGSSTORE_H

#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QStringList>

namespace snow_shot::presentation {

// Read once when a window opens. Persist only the edited field so an older window
// cannot overwrite more recent choices made in another independent window.
class ImageStitchingSettingsStore final {
  public:
    explicit ImageStitchingSettingsStore(storage::ConfigurationStore& configuration)
        : m_configuration(configuration) {}

    [[nodiscard]] ImageStitchingSettings read() const {
        ImageStitchingSettings result;
        const QString layoutType =
            m_configuration.value(QStringLiteral("collage/direction")).toString();
        result.layoutType = imageStitchingLayoutTypeFromKey(layoutType);
        result.sizing = m_configuration.value(QStringLiteral("collage/sizing_mode")).toString() ==
                                QStringLiteral("original")
                            ? ImageStitchingSizing::Original
                            : ImageStitchingSizing::Uniform;
        result.border = m_configuration.value(QStringLiteral("collage/border_px")).toInt();
        result.spacing = m_configuration.value(QStringLiteral("collage/spacing_px")).toInt();
        if (m_configuration.value(QStringLiteral("collage/custom_style")).toString() ==
            QStringLiteral("masonry"))
            result.custom.style = ImageStitchingLayoutStyle::Masonry;
        if (m_configuration.value(QStringLiteral("collage/custom_direction")).toString() ==
            QStringLiteral("horizontal"))
            result.custom.direction = ImageStitchingLayoutDirection::Horizontal;
        const int count = m_configuration.value(QStringLiteral("collage/custom_count")).toInt();
        if (count > 0)
            result.custom.count = count;
        result.background = storage::colorFromRgbaString(
            m_configuration.value(QStringLiteral("collage/background_color")).toString());
        if (!result.background.isValid())
            result.background = Qt::white;
        return result;
    }

    bool write(const QString& field, const ImageStitchingSettings& settings) const {
        return write(QStringList{field}, settings);
    }

    bool write(const QStringList& fields, const ImageStitchingSettings& settings) const {
        QMap<QString, QJsonValue> values;
        for (const QString& field : fields) {
            QJsonValue value;
            if (field == QStringLiteral("direction")) {
                value = imageStitchingLayoutTypeKey(settings.layoutType);
            } else if (field == QStringLiteral("sizing_mode"))
                value = settings.sizing == ImageStitchingSizing::Uniform
                            ? QStringLiteral("uniform")
                            : QStringLiteral("original");
            else if (field == QStringLiteral("border_px"))
                value = settings.border;
            else if (field == QStringLiteral("spacing_px"))
                value = settings.spacing;
            else if (field == QStringLiteral("custom_style"))
                value = settings.custom.style == ImageStitchingLayoutStyle::Masonry
                            ? QStringLiteral("masonry")
                            : QStringLiteral("grid");
            else if (field == QStringLiteral("custom_direction"))
                value = settings.custom.direction == ImageStitchingLayoutDirection::Horizontal
                            ? QStringLiteral("horizontal")
                            : QStringLiteral("vertical");
            else if (field == QStringLiteral("custom_count"))
                value = settings.custom.count.value_or(0);
            else if (field == QStringLiteral("background_color"))
                value = storage::colorToRgbaString(settings.background);
            else
                return false;
            values.insert(QStringLiteral("collage/") + field, value);
        }
        return m_configuration.setValues(values);
    }

    [[nodiscard]] ImageStitchingPdfSettings readPdf() const {
        ImageStitchingPdfSettings result;
        const auto value = [&](const QString& field) {
            return m_configuration.value(QStringLiteral("collage/pdf_") + field);
        };
        result.stitchingMethod =
            value(QStringLiteral("stitching_method")).toString() == QStringLiteral("template_based")
                ? ImageStitchingPdfStitchingMethod::TemplateBased
                : ImageStitchingPdfStitchingMethod::PageBased;
        const QString selectedTemplate = value(QStringLiteral("template_type")).toString();
        const QStringList templates{QStringLiteral("two_images"),   QStringLiteral("id_card"),
                                    QStringLiteral("three_images"), QStringLiteral("four_images"),
                                    QStringLiteral("five_images"),  QStringLiteral("six_images"),
                                    QStringLiteral("seven_images"), QStringLiteral("eight_images"),
                                    QStringLiteral("nine_images")};
        const auto templateIndex = templates.indexOf(selectedTemplate);
        if (templateIndex >= 0)
            result.templateType = static_cast<ImageStitchingPdfTemplateType>(templateIndex);
        result.imageSpacingMm = value(QStringLiteral("image_spacing_mm")).toDouble(5);
        result.page.paperSize = pdf::paperForKey(value(QStringLiteral("paper_size")).toString())
                                    .value_or(pdf::PaperSize::A4);
        result.templatePaperSize =
            pdf::paperForKey(value(QStringLiteral("template_paper_size")).toString())
                .value_or(pdf::PaperSize::A4);
        result.page.orientation =
            pdf::orientationForKey(value(QStringLiteral("orientation")).toString())
                .value_or(pdf::Orientation::Portrait);
        result.page.customMillimeters = {value(QStringLiteral("custom_width_mm")).toDouble(210),
                                         value(QStringLiteral("custom_height_mm")).toDouble(297)};
        // A single margin field uses the previous top margin for all sides.
        result.page.margins =
            pdf::uniformMargins(value(QStringLiteral("margin_top_mm")).toDouble(10));
        result.exportMode =
            value(QStringLiteral("export_mode")).toString() == QStringLiteral("per_page")
                ? ImageStitchingPdfExportMode::PerPage
                : ImageStitchingPdfExportMode::Combined;
        result.imageQuality = value(QStringLiteral("image_quality")).toInt(result.imageQuality);
        // Individual values can be valid while a hand-edited configuration or edits from
        // independent windows produce an unusable combination. Start with a usable form.
        return validateImageStitchingPdfSettings(result).isEmpty() ? result
                                                                   : ImageStitchingPdfSettings{};
    }

    bool writePdf(const QString& field, const ImageStitchingPdfSettings& settings) const {
        return writePdf(QStringList{field}, settings);
    }

    // Active page validation may ignore hidden drafts. Keep their edits pending until their
    // values can be stored, without blocking independent preferences that are ready to persist.
    [[nodiscard]] static QStringList
    persistablePdfFields(const QStringList& fields, const ImageStitchingPdfSettings& settings) {
        QStringList result;
        for (const auto& field : fields)
            if (!pdfFieldValues(field, settings).isEmpty())
                result.append(field);
        return result;
    }

    bool writePdf(const QStringList& fields, const ImageStitchingPdfSettings& settings) const {
        if (!validateImageStitchingPdfSettings(settings).isEmpty())
            return false;
        QMap<QString, QJsonValue> values;
        for (const QString& field : fields) {
            const auto next = pdfFieldValues(field, settings);
            if (next.isEmpty())
                return false;
            values.insert(next);
        }
        return m_configuration.setValues(values);
    }

  private:
    [[nodiscard]] static QMap<QString, QJsonValue>
    pdfFieldValues(const QString& field, const ImageStitchingPdfSettings& settings) {
        QMap<QString, QJsonValue> values;
        if (field == QStringLiteral("margin_mm")) {
            const double margin = settings.page.margins.top();
            if (settings.page.margins.bottom() != margin ||
                settings.page.margins.left() != margin || settings.page.margins.right() != margin)
                return {};
            for (const auto* key :
                 {"margin_top_mm", "margin_bottom_mm", "margin_left_mm", "margin_right_mm"})
                values.insert(QStringLiteral("collage/pdf_") + QString::fromLatin1(key), margin);
        } else {
            QJsonValue value;
            if (field == QStringLiteral("stitching_method")) {
                if (settings.stitchingMethod != ImageStitchingPdfStitchingMethod::PageBased &&
                    settings.stitchingMethod != ImageStitchingPdfStitchingMethod::TemplateBased)
                    return {};
                value = settings.stitchingMethod == ImageStitchingPdfStitchingMethod::PageBased
                            ? QStringLiteral("page_based")
                            : QStringLiteral("template_based");
            } else if (field == QStringLiteral("template_type")) {
                const QStringList templates{
                    QStringLiteral("two_images"),   QStringLiteral("id_card"),
                    QStringLiteral("three_images"), QStringLiteral("four_images"),
                    QStringLiteral("five_images"),  QStringLiteral("six_images"),
                    QStringLiteral("seven_images"), QStringLiteral("eight_images"),
                    QStringLiteral("nine_images")};
                const auto index = static_cast<int>(settings.templateType);
                if (index < 0 || index >= templates.size())
                    return {};
                value = templates.at(index);
            } else if (field == QStringLiteral("image_spacing_mm"))
                value = settings.imageSpacingMm;
            else if (field == QStringLiteral("paper_size"))
                value = pdf::paperKey(settings.page.paperSize);
            else if (field == QStringLiteral("template_paper_size"))
                value = pdf::paperKey(settings.templatePaperSize);
            else if (field == QStringLiteral("custom_size")) {
                if (!pdf::validDimension(settings.page.customMillimeters.width()) ||
                    !pdf::validDimension(settings.page.customMillimeters.height()))
                    return {};
                return {{QStringLiteral("collage/pdf_custom_width_mm"),
                         settings.page.customMillimeters.width()},
                        {QStringLiteral("collage/pdf_custom_height_mm"),
                         settings.page.customMillimeters.height()}};
            } else if (field == QStringLiteral("orientation")) {
                if (settings.page.orientation != pdf::Orientation::Portrait &&
                    settings.page.orientation != pdf::Orientation::Landscape)
                    return {};
                value = settings.page.orientation == pdf::Orientation::Portrait
                            ? QStringLiteral("portrait")
                            : QStringLiteral("landscape");
            } else if (field == QStringLiteral("export_mode")) {
                if (settings.exportMode != ImageStitchingPdfExportMode::Combined &&
                    settings.exportMode != ImageStitchingPdfExportMode::PerPage)
                    return {};
                value = settings.exportMode == ImageStitchingPdfExportMode::Combined
                            ? QStringLiteral("combined")
                            : QStringLiteral("per_page");
            } else if (field == QStringLiteral("image_quality"))
                value = settings.imageQuality;
            else if (field == QStringLiteral("custom_width_mm"))
                value = settings.page.customMillimeters.width();
            else if (field == QStringLiteral("custom_height_mm"))
                value = settings.page.customMillimeters.height();
            else if (field == QStringLiteral("margin_top_mm"))
                value = settings.page.margins.top();
            else if (field == QStringLiteral("margin_bottom_mm"))
                value = settings.page.margins.bottom();
            else if (field == QStringLiteral("margin_left_mm"))
                value = settings.page.margins.left();
            else if (field == QStringLiteral("margin_right_mm"))
                value = settings.page.margins.right();
            else
                return {};
            values.insert(QStringLiteral("collage/pdf_") + field, value);
        }
        // Use the same serialization and schema admission for eligibility and atomic writes.
        // In particular, never publish a hidden NaN draft through JSON's conversion to null.
        for (auto it = values.cbegin(); it != values.cend(); ++it)
            if (!storage::ConfigurationSchema::normalize(it.key(), it.value()).valid)
                return {};
        return values;
    }

    storage::ConfigurationStore& m_configuration;
};

} // namespace snow_shot::presentation
#endif
