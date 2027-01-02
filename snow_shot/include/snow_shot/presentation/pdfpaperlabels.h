// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/pdfpage.h"
#include "snow_shot/presentation/translatabletext.h"
#include <QCoreApplication>
#include <QMap>

namespace snow_shot::presentation {
[[nodiscard]] constexpr settings::TranslatableText pdfPaperLabel(pdf::PaperSize size) {
    switch (size) {
    case pdf::PaperSize::A3:
        return {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "A3")};
    case pdf::PaperSize::A4:
        return {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "A4")};
    case pdf::PaperSize::A5:
        return {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "A5")};
    case pdf::PaperSize::B5:
        return {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "B5")};
    case pdf::PaperSize::Letter:
        return {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "Letter")};
    case pdf::PaperSize::Legal:
        return {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "Legal")};
    case pdf::PaperSize::Custom:
        return {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "Custom")};
    case pdf::PaperSize::ImageSize:
        return {"PdfPageEditor", QT_TRANSLATE_NOOP("PdfPageEditor", "Image size")};
    }
    return {};
}

[[nodiscard]] inline QMap<QString, QString> pdfPageErrors(const pdf::PageSettings& page,
                                                          bool allowImageSize) {
    QMap<QString, QString> errors;
    const auto issues = page.issues();
    if (!issues && (allowImageSize || page.paperSize != pdf::PaperSize::ImageSize))
        return errors;
    using pdf::PageIssue;
    if (issues.testFlag(PageIssue::Paper) ||
        (!allowImageSize && page.paperSize == pdf::PaperSize::ImageSize))
        errors.insert(QStringLiteral("paper_size"),
                      QCoreApplication::translate("PdfPageEditor", "Select a paper size"));
    if (issues.testFlag(PageIssue::Orientation))
        errors.insert(QStringLiteral("orientation"),
                      QCoreApplication::translate("PdfPageEditor", "Select a paper orientation"));
    const auto dimensionError = [&](PageIssue issue, const QString& key, qreal value) {
        if (issues.testFlag(issue))
            errors.insert(
                key, std::isfinite(value) && value > pdf::maximumDimensionMm
                         ? QCoreApplication::translate(
                               "PdfPageEditor", "The paper dimension exceeds the PDF size limit")
                         : QCoreApplication::translate("PdfPageEditor",
                                                       "Enter a positive paper dimension"));
    };
    dimensionError(PageIssue::Width, QStringLiteral("custom_width_mm"),
                   page.customMillimeters.width());
    dimensionError(PageIssue::Height, QStringLiteral("custom_height_mm"),
                   page.customMillimeters.height());
    const auto marginError = [&](PageIssue edge, PageIssue empty, const QString& key) {
        if (issues.testFlag(edge))
            errors.insert(key, QCoreApplication::translate("PdfPageEditor",
                                                           "Enter a nonnegative page margin"));
        else if (issues.testFlag(empty))
            errors.insert(
                key, QCoreApplication::translate("PdfPageEditor",
                                                 "The margins must leave a usable content area"));
    };
    marginError(PageIssue::Left, PageIssue::NoContentWidth, QStringLiteral("margin_left_mm"));
    marginError(PageIssue::Right, PageIssue::NoContentWidth, QStringLiteral("margin_right_mm"));
    marginError(PageIssue::Top, PageIssue::NoContentHeight, QStringLiteral("margin_top_mm"));
    marginError(PageIssue::Bottom, PageIssue::NoContentHeight, QStringLiteral("margin_bottom_mm"));
    return errors;
}

} // namespace snow_shot::presentation
