#pragma once

#include "snow_shot/presentation/screenshotimagefileservice.h"
#include "snow_shot/pdfpage.h"
#include <QJsonObject>

namespace snow_shot::app::mcp {
[[nodiscard]] inline std::optional<pdf::PageSettings> pdfPageFromJson(const QJsonValue& value) {
    pdf::PageSettings page;
    if (value.isString()) {
        const auto key = value.toString();
        if (key == u"image_size")
            page.paperSize = pdf::PaperSize::ImageSize;
        else if (const auto orientation = pdf::orientationForKey(pdf::a4PresetOrientation(key)))
            page.orientation = *orientation;
        else
            return std::nullopt;
        return page;
    }
    auto object = value.toObject();
    const auto paper = pdf::paperForKey(object.take(QStringLiteral("paper")).toString());
    if (!paper)
        return std::nullopt;
    page.paperSize = *paper;
    if (*paper == pdf::PaperSize::Custom) {
        page.customMillimeters = {object.take(QStringLiteral("width_mm")).toDouble(),
                                  object.take(QStringLiteral("height_mm")).toDouble()};
    } else if (*paper != pdf::PaperSize::ImageSize &&
               object.contains(QStringLiteral("orientation"))) {
        const auto orientation =
            pdf::orientationForKey(object.take(QStringLiteral("orientation")).toString());
        if (!orientation)
            return std::nullopt;
        page.orientation = *orientation;
    }
    if (*paper != pdf::PaperSize::ImageSize && object.contains(QStringLiteral("margin_mm")))
        page.margins = pdf::uniformMargins(object.take(QStringLiteral("margin_mm")).toDouble(-1));
    // Unknown and inapplicable properties are both errors, even if null or zero.
    if (!object.isEmpty())
        return std::nullopt;
    return page.isValid() ? std::optional{page} : std::nullopt;
}

inline bool imageExportOptions(const QJsonObject& params, ScreenshotImageEncodingOptions& encoding,
                               ScreenshotPdfOptions& pdf) {
    const auto quality = params.value(QStringLiteral("quality"));
    encoding.quality = quality.toInt(100);
    if ((!quality.isUndefined() &&
         (!quality.isDouble() || quality.toDouble() != encoding.quality)) ||
        encoding.quality < 1 || encoding.quality > 100)
        return false;
    const auto compression =
        params.value(QStringLiteral("compression_level")).toString(QStringLiteral("medium"));
    const auto page = params.value(QStringLiteral("pdf_page_size"));
    const auto parsed =
        page.isUndefined() ? std::optional{snow_shot::pdf::PageSettings{}} : pdfPageFromJson(page);
    if (!parsed ||
        !QStringList{QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")}
             .contains(compression))
        return false;
    encoding.compressionLevel = ScreenshotImageFileService::compressionLevelForKey(compression);
    pdf.page = *parsed;
    const auto title = params.value(QStringLiteral("pdf_title"));
    if (!title.isUndefined() && !title.isString())
        return false;
    pdf.metadata.title = title.toString();
    return pdf.metadata.title.size() <= 1024;
}
} // namespace snow_shot::app::mcp
