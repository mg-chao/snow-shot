// SPDX-License-Identifier: GPL-3.0-only
#include "snow_shot/presentation/collagedocument.h"
#include "snow_shot/presentation/collagesettingsstore.h"
#include "snow_shot/presentation/components/collageeditorwidget.h"
#include "snow_shot/presentation/components/collagepdfpagegrid.h"
#include "snow_shot/presentation/components/collagepdfsettingswidget.h"
#include "snow_shot/presentation/screenshotexportcoordinator.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "widgets/button.h"
#include "widgets/form.h"
#include "widgets/input.h"
#include "widgets/input_number.h"
#include "widgets/segmented.h"
#include "widgets/select.h"
#include "widgets/slider.h"

#include <QApplication>
#include <QColorSpace>
#include <QElapsedTimer>
#include <QEvent>
#include <QEventLoop>
#include <QLabel>
#include <QLinearGradient>
#include <QPainter>
#include <QPixmap>
#include <QTemporaryDir>
#include <QThread>
#include <QTranslator>

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace snow_shot::presentation;
using namespace snow_shot::presentation::components;
using adqt::widgets::AdButton;
using adqt::widgets::AdForm;
using adqt::widgets::AdFormItem;
using adqt::widgets::AdLineEdit;
using adqt::widgets::AdSegmented;
using adqt::widgets::AdSelect;
using adqt::widgets::AdSlider;
namespace storage = snow_shot::storage;

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

class TemporaryApplicationStorage final {
  public:
    explicit TemporaryApplicationStorage(QApplication& application) {
        require(m_directory.isValid() &&
                    storage::ApplicationStorage::instance()
                        .initialize({m_directory.path(), m_directory.path(), 60000})
                        .success,
                "initialize temporary application storage without touching user settings");
        snow_shot::presentation::styles::ThemeManager::instance().initialize(application);
    }
    ~TemporaryApplicationStorage() {
        ScreenshotExportCoordinator::shared().shutdown();
        storage::ApplicationStorage::instance().shutdown();
    }

  private:
    QTemporaryDir m_directory;
};

template <class T> T* control(QWidget& owner, const char* name) {
    auto* result = owner.findChild<T*>(QString::fromLatin1(name));
    require(result != nullptr, "the expected PDF settings control exists");
    return result;
}

AdFormItem* fieldFor(QWidget* controlWidget) {
    for (QWidget* parent = controlWidget->parentWidget(); parent; parent = parent->parentWidget()) {
        if (auto* field = qobject_cast<AdFormItem*>(parent))
            return field;
    }
    throw std::runtime_error("the PDF numeric control belongs to a form field");
}

QImage image() {
    QImage source({12, 8}, QImage::Format_RGBA8888);
    source.fill(Qt::red);
    source.setColorSpace(QColorSpace::SRgb);
    return source;
}

void refresh() {
    QApplication::processEvents();
}

void settleLayout() {
    // Nested form hosts post layout requests to their parents on successive event turns.
    for (int pass = 0; pass < 4; ++pass)
        refresh();
}

bool uniformMargins(const ImageStitchingPdfSettings& settings, qreal value) {
    const auto equal = [value](qreal margin) {
        return margin == value || (std::isnan(margin) && std::isnan(value));
    };
    return equal(settings.page.margins.top()) && equal(settings.page.margins.bottom()) &&
           equal(settings.page.margins.left()) && equal(settings.page.margins.right());
}

void validSettingsUpdateAndValidation() {
    ImageStitchingDocument document;
    ImageStitchingPdfSettingsWidget widget(&document);
    widget.resize(360, 850);
    widget.show();
    refresh();
    auto* paper = control<AdSelect>(widget, "pdfPaperSize");
    auto* orientation = control<AdSegmented>(widget, "pdfOrientation");
    auto* exportMode = control<AdSegmented>(widget, "collagePdfExportMode");
    auto* quality = control<AdSlider>(widget, "collagePdfImageQuality");
    auto* width = control<AdLineEdit>(widget, "pdfWidthMm");
    auto* height = control<AdLineEdit>(widget, "pdfHeightMm");
    auto* margin = control<AdLineEdit>(widget, "pdfMarginMm");
    auto* custom = control<QWidget>(widget, "pdfCustomPaper");
    int marginInputs = 0;
    for (const auto* input : widget.findChildren<AdLineEdit*>()) {
        if (input->objectName().startsWith(QStringLiteral("pdfMarginMm")))
            ++marginInputs;
    }
    require(marginInputs == 1 &&
                margin->accessibleName() ==
                    QCoreApplication::translate("PdfPageEditor", "Page margin") &&
                fieldFor(margin)->label() ==
                    QCoreApplication::translate("PdfPageEditor", "Page margin"),
            "one singular, accessible Page margin field replaces the four directional inputs");
    require(!custom->isVisible() &&
                paper->currentValue().toString() ==
                    snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::A4) &&
                uniformMargins(document.pdfSettings(), 10),
            "A4 with one ten-millimeter margin is selected by default and custom dimensions stay "
            "hidden");
    require(quality->isVisible() && quality->value() == 100 && quality->minimum() == 0 &&
                quality->maximum() == 100 && quality->singleStep() == 1 && !quality->tracking() &&
                document.pdfSettings().imageQuality == 100,
            "the PDF quality slider defaults to lossless and matches the save dialog range");
    QStringList fields;
    QObject::connect(&widget, &ImageStitchingPdfSettingsWidget::settingsEdited, &widget,
                     [&](const QString& field) { fields.append(field); });
    paper->setCurrentValue(snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::Custom));
    width->setText(QStringLiteral("123.75"));
    height->setText(QStringLiteral("234.5"));
    orientation->setCurrentValue(static_cast<int>(snow_shot::pdf::Orientation::Landscape));
    int marginChanges = 0;
    const auto changed =
        QObject::connect(&document, &ImageStitchingDocument::changed, &document, [&] {
            ++marginChanges;
            require(uniformMargins(document.pdfSettings(), 4.125),
                    "all four margins become visible in one atomic document update");
        });
    margin->setText(QStringLiteral("4.125"));
    QObject::disconnect(changed);
    require(marginChanges == 1, "one margin edit emits one document change");
    exportMode->setCurrentValue(static_cast<int>(ImageStitchingPdfExportMode::PerPage));
    quality->setValue(0);
    const auto settings = document.pdfSettings();
    require(
        custom->isVisible() && settings.page.customMillimeters.width() == 234.5 &&
            settings.page.customMillimeters.height() == 123.75 && uniformMargins(settings, 4.125) &&
            settings.activePage().paperOrientation() == snow_shot::pdf::Orientation::Landscape &&
            settings.exportMode == ImageStitchingPdfExportMode::PerPage &&
            settings.imageQuality == 0 && quality->value() == 0 &&
            document.lastValidPdfSettings() == settings,
        "valid decimal fields promptly update custom paper and one margin on every side");
    const auto layout = settings.activePage().layout({12, 8});
    require(layout.pageMillimeters == QSizeF(234.5, 123.75) &&
                layout.contentMillimeters == QRectF(4.125, 4.125, 226.25, 115.5) &&
                layout.imageMillimeters.center() == layout.contentMillimeters.center(),
            "landscape custom paper keeps the same margin and centers within its equal-sided "
            "content area");
    require(fields.contains(QStringLiteral("paper_size")) &&
                fields.contains(QStringLiteral("custom_width_mm")) &&
                fields.contains(QStringLiteral("custom_height_mm")) &&
                fields.count(QStringLiteral("margin_mm")) == 1 &&
                !fields.contains(QStringLiteral("margin_top_mm")) &&
                !fields.contains(QStringLiteral("margin_bottom_mm")) &&
                !fields.contains(QStringLiteral("margin_left_mm")) &&
                !fields.contains(QStringLiteral("margin_right_mm")) &&
                fields.contains(QStringLiteral("custom_size")) &&
                fields.contains(QStringLiteral("export_mode")) &&
                fields.count(QStringLiteral("image_quality")) == 1,
            "a uniform margin emits one persistence alias while other fields remain independent");

    width->setText(QStringLiteral("0"));
    require(width->text() == QStringLiteral("0") &&
                document.pdfSettings().page.customMillimeters.width() == 0 &&
                width->status() == AdLineEdit::Status::Error &&
                fieldFor(width)->validateStatus() == AdFormItem::ValidateStatus::Error &&
                !fieldFor(width)->helpText().isEmpty() &&
                !width->accessibleDescription().isEmpty() &&
                document.lastValidPdfSettings() == settings,
            "invalid dimensions retain raw input with visible and accessible field validation");
    width->setText(QStringLiteral("234.5"));
    require(width->status() == AdLineEdit::Status::None && fieldFor(width)->helpText().isEmpty() &&
                width->accessibleDescription().isEmpty(),
            "correcting a field clears its validation feedback");
    for (const auto& draft :
         {QStringLiteral(""), QStringLiteral("-0.25"), QStringLiteral("not-a-number")}) {
        margin->setText(draft);
        const auto value =
            draft == QStringLiteral("-0.25") ? -0.25 : std::numeric_limits<qreal>::quiet_NaN();
        require(margin->text() == draft && uniformMargins(document.pdfSettings(), value) &&
                    margin->status() == AdLineEdit::Status::Error &&
                    fieldFor(margin)->validateStatus() == AdFormItem::ValidateStatus::Error &&
                    !fieldFor(margin)->helpText().isEmpty() &&
                    !margin->accessibleDescription().isEmpty() &&
                    document.lastValidPdfSettings() == settings,
                "empty, negative and nonnumeric margin drafts stay visible and retain the last "
                "valid page");
    }
    margin->setText(QStringLiteral("61.875"));
    require(margin->status() == AdLineEdit::Status::Error &&
                !fieldFor(margin)->helpText().isEmpty() &&
                validateImageStitchingPdfSettings(document.pdfSettings())
                    .contains(QStringLiteral("margin_top_mm")) &&
                document.lastValidPdfSettings() == settings,
            "the single margin identifies an unusable content height at the exact boundary");
    margin->setText(QStringLiteral("118"));
    require(margin->status() == AdLineEdit::Status::Error &&
                validateImageStitchingPdfSettings(document.pdfSettings())
                    .contains(QStringLiteral("margin_left_mm")),
            "the single margin also identifies an unusable content width");
    margin->setText(QStringLiteral("0"));
    const auto borderless = document.pdfSettings().activePage().layout({12, 8});
    require(
        uniformMargins(document.pdfSettings(), 0) && margin->status() == AdLineEdit::Status::None &&
            fieldFor(margin)->helpText().isEmpty() && margin->accessibleDescription().isEmpty() &&
            borderless.contentMillimeters == QRectF(QPointF{}, borderless.pageMillimeters),
        "zero margin clears errors and exposes the complete page content area");
    margin->setLocale(QLocale(QStringLiteral("de_DE")));
    margin->setText(QStringLiteral("12,5"));
    require(uniformMargins(document.pdfSettings(), 12.5) &&
                margin->text() == QStringLiteral("12,5"),
            "locale decimal separators update all margins without rewriting the user's text");
}

void imageSizeSelection() {
    ImageStitchingDocument document;
    auto settings = document.pdfSettings();
    settings.page.orientation = snow_shot::pdf::Orientation::Landscape;
    settings.page.margins = snow_shot::pdf::uniformMargins(12.5);
    document.setPdfSettings(settings);
    ImageStitchingPdfSettingsWidget widget(&document);
    widget.resize(360, 850);
    widget.show();
    refresh();
    auto* paper = control<AdSelect>(widget, "pdfPaperSize");
    auto* orientation = control<AdSegmented>(widget, "pdfOrientation");
    auto* margin = control<AdLineEdit>(widget, "pdfMarginMm");
    auto* custom = control<QWidget>(widget, "pdfCustomPaper");
    paper->setCurrentValue(snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::ImageSize));
    settings.page.paperSize = snow_shot::pdf::PaperSize::ImageSize;
    require(paper->currentText() == QStringLiteral("Image size") &&
                document.pdfSettings() == settings && !custom->isVisible() &&
                !orientation->isVisible() && !margin->isVisible(),
            "image size is selectable and hides inactive paper controls without changing values");
    const std::array<const char*, 3> locales{"en_US", "zh_CN", "zh_TW"};
    const std::array expected{QStringLiteral("Image size"), QStringLiteral("图像大小"),
                              QStringLiteral("影像大小")};
    for (std::size_t index = 0; index < locales.size(); ++index) {
        QTranslator translator;
        require(
            translator.load(
                QStringLiteral(":/i18n/snow_shot_%1.qm").arg(QString::fromLatin1(locales[index]))),
            "load the image-size option translation");
        QApplication::installTranslator(&translator);
        QEvent languageChange(QEvent::LanguageChange);
        QApplication::sendEvent(&widget, &languageChange);
        refresh();
        if (paper->currentText() != expected[index])
            throw std::runtime_error(
                QStringLiteral("Image size label for %1: expected '%2', got '%3'")
                    .arg(QString::fromLatin1(locales[index]), expected[index], paper->currentText())
                    .toStdString());
        require(document.pdfSettings() == settings,
                "retranslating image size keeps its selection and inactive control values");
        require(!orientation->isVisible(),
                "retranslating image size keeps paper orientation hidden");
        require(!margin->isVisible(), "retranslating image size keeps the paper margin hidden");
        QApplication::removeTranslator(&translator);
    }
    paper->setCurrentValue(snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::A4));
    settings.page.paperSize = snow_shot::pdf::PaperSize::A4;
    require(document.pdfSettings() == settings && orientation->isVisible() && margin->isVisible() &&
                orientation->currentValue().toInt() ==
                    static_cast<int>(snow_shot::pdf::Orientation::Landscape) &&
                margin->text() == QStringLiteral("12.5"),
            "returning to a paper size restores the saved orientation and margin controls");
}

void customPaperSpacing() {
    ImageStitchingDocument document;
    auto settings = document.pdfSettings();
    settings.page.paperSize = snow_shot::pdf::PaperSize::Custom;
    settings.templatePaperSize = snow_shot::pdf::PaperSize::Custom;
    document.setPdfSettings(settings);
    ImageStitchingPdfSettingsWidget widget(&document);
    widget.resize(360, widget.sizeHint().height());
    widget.show();
    refresh();
    auto* width = control<AdLineEdit>(widget, "pdfWidthMm");
    auto* height = control<AdLineEdit>(widget, "pdfHeightMm");
    auto* margin = control<AdLineEdit>(widget, "pdfMarginMm");
    auto* exportMode = control<AdSegmented>(widget, "collagePdfExportMode");
    const auto top = [&widget](QWidget* controlWidget) {
        return controlWidget->mapTo(&widget, QPoint{}).y();
    };
    const auto checkSpacing = [&] {
        settleLayout();
        const int dimensionBottom =
            std::max(top(width) + width->height(), top(height) + height->height());
        const int customGap = top(fieldFor(margin)) - dimensionBottom;
        const int standardGap = top(fieldFor(exportMode)) - top(margin) - margin->height();
        if (customGap <= 0 || customGap != standardGap)
            std::cerr << "custom gap=" << customGap << ", standard gap=" << standardGap
                      << ", method=" << static_cast<int>(document.pdfSettings().stitchingMethod)
                      << '\n';
        require(customGap > 0 && customGap == standardGap,
                "custom paper dimensions have the same bottom spacing as other form rows");
    };
    for (const auto method : {ImageStitchingPdfStitchingMethod::PageBased,
                              ImageStitchingPdfStitchingMethod::TemplateBased}) {
        settings.stitchingMethod = method;
        document.setPdfSettings(settings);
        checkSpacing();
        const int validHeight = widget.sizeHint().height();
        width->setText(QStringLiteral("0"));
        settleLayout();
        auto* feedback =
            fieldFor(width)->findChild<QLabel*>(QStringLiteral("ad-form-item-explain"));
        require(feedback && feedback->isVisible() && !feedback->text().isEmpty() &&
                    top(fieldFor(margin)) >= top(feedback) + feedback->height(),
                "custom dimension errors stay visible without overlapping page margin");
        width->setText(QStringLiteral("210"));
        checkSpacing();
        require(widget.sizeHint().height() == validHeight,
                "correcting custom dimensions removes the validation space");
        QEvent languageChange(QEvent::LanguageChange);
        QCoreApplication::sendEvent(&widget, &languageChange);
        checkSpacing();
    }
}

void templateSettingsAndImageSize() {
    ImageStitchingDocument document;
    document.append(image(), QStringLiteral("original"));
    ImageStitchingPdfSettingsWidget widget(&document);
    widget.resize(360, 1000);
    widget.show();
    refresh();
    auto* method = control<AdSegmented>(widget, "collagePdfStitchingMethod");
    auto* templates = control<QWidget>(widget, "collagePdfTemplates");
    auto* margin = control<AdLineEdit>(widget, "pdfMarginMm");
    auto* spacing = control<AdLineEdit>(widget, "collagePdfImageSpacing");
    auto* orientation = control<AdSegmented>(widget, "pdfOrientation");
    auto* paper = control<AdSelect>(widget, "pdfPaperSize");
    require(document.pdfSettings().stitchingMethod == ImageStitchingPdfStitchingMethod::PageBased &&
                document.pdfSettings().templateType == ImageStitchingPdfTemplateType::TwoImages &&
                document.pdfSettings().imageSpacingMm == 5 && !templates->isVisible() &&
                !spacing->isVisible(),
            "first use defaults to page stitching and remembers inactive template defaults");
    QStringList edits;
    QObject::connect(&widget, &ImageStitchingPdfSettingsWidget::settingsEdited, &widget,
                     [&](const QString& field) { edits.append(field); });
    paper->setCurrentValue(snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::ImageSize));
    method->setCurrentValue(static_cast<int>(ImageStitchingPdfStitchingMethod::TemplateBased));
    control<AdButton>(widget, "collagePdfTemplateFiveImages")->click();
    spacing->setText(QStringLiteral("6.125"));
    settleLayout();
    // Centering within the shared row can round differently for the two fields.
    require(
        templates->isVisible() && templates->findChildren<AdButton*>().size() == 9 &&
            spacing->isVisible() &&
            document.pdfSettings().templateType == ImageStitchingPdfTemplateType::FiveImages &&
            control<AdButton>(widget, "collagePdfTemplateFiveImages")->isChecked() &&
            !control<AdButton>(widget, "collagePdfTemplateTwoImages")->isChecked() &&
            document.pdfSettings().imageSpacingMm == 6.125 &&
            spacing->mapTo(&widget, QPoint{}).x() > margin->mapTo(&widget, QPoint{}).x() &&
            std::abs(spacing->mapTo(&widget, QPoint{}).y() -
                     margin->mapTo(&widget, QPoint{}).y()) <= 1 &&
            edits.contains(QStringLiteral("stitching_method")) &&
            edits.contains(QStringLiteral("template_type")) &&
            edits.contains(QStringLiteral("image_spacing_mm")),
        "all nine templates are accessible and fractional millimeter spacing sits beside margin");
    require(paper->options().size() == 7 &&
                paper->currentValue().toString() ==
                    snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::A4),
            "template mode shows its real paper and omits image size");
    paper->setCurrentValue(snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::A3));
    orientation->setCurrentValue(static_cast<int>(snow_shot::pdf::Orientation::Landscape));
    refresh();
    const auto layout =
        calculateImageStitchingPdfComposedPage(document.items(), document.pdfSettings(), 0);
    require(document.pdfSettings().page.paperSize == snow_shot::pdf::PaperSize::ImageSize &&
                document.pdfSettings().templatePaperSize == snow_shot::pdf::PaperSize::A3 &&
                orientation->isVisible() && margin->isVisible() && spacing->isVisible() &&
                layout.isValid() && layout.pageMillimeters == QSizeF(420, 297),
            "template paper and page-based image size are remembered independently");
    const auto valid = document.lastValidPdfSettings();
    spacing->setText(QStringLiteral("unfinished"));
    require(spacing->text() == QStringLiteral("unfinished") &&
                spacing->status() == AdLineEdit::Status::Error &&
                document.lastValidPdfSettings() == valid,
            "invalid spacing retains its draft and the last valid composed layout");
    spacing->setText(QStringLiteral("6.125"));
    method->setCurrentValue(static_cast<int>(ImageStitchingPdfStitchingMethod::PageBased));
    refresh();
    require(!templates->isVisible() && !spacing->isVisible() && !orientation->isVisible() &&
                !margin->isVisible() &&
                document.pdfSettings().templateType == ImageStitchingPdfTemplateType::FiveImages &&
                document.pdfSettings().imageSpacingMm == 6.125,
            "page stitching hides inactive template controls without discarding their choices");
}

void invalidSelectionsHaveFieldErrors() {
    ImageStitchingDocument document;
    ImageStitchingPdfSettingsWidget widget(&document);
    widget.show();
    const auto invalid = [&](const char* name,
                             const std::function<void(ImageStitchingPdfSettings&)>& edit) {
        auto settings = ImageStitchingPdfSettings{};
        edit(settings);
        document.setPdfSettings(settings);
        refresh();
        auto* field = fieldFor(control<QWidget>(widget, name));
        require(field->validateStatus() == AdFormItem::ValidateStatus::Error &&
                    !field->helpText().isEmpty(),
                "an invalid selection has a visible error on its own form field");
        document.setPdfSettings({});
        refresh();
        require(field->validateStatus() == AdFormItem::ValidateStatus::None &&
                    field->helpText().isEmpty(),
                "correcting a selection clears its field error");
    };
    invalid("pdfPaperSize", [](ImageStitchingPdfSettings& settings) {
        settings.page.paperSize = static_cast<snow_shot::pdf::PaperSize>(-1);
    });
    invalid("pdfOrientation", [](ImageStitchingPdfSettings& settings) {
        settings.page.orientation = static_cast<snow_shot::pdf::Orientation>(-1);
    });
    invalid("collagePdfExportMode", [](ImageStitchingPdfSettings& settings) {
        settings.exportMode = static_cast<ImageStitchingPdfExportMode>(-1);
    });
}

void rawInvalidDraftSurvivesRefresh() {
    ImageStitchingDocument document;
    ImageStitchingEditorWidget editor(&document);
    editor.resize(1200, 800);
    editor.show();
    auto* output = control<AdSegmented>(editor, "collageImageType");
    auto* paper = control<AdSelect>(editor, "pdfPaperSize");
    auto* width = control<AdLineEdit>(editor, "pdfWidthMm");
    auto* margin = control<AdLineEdit>(editor, "pdfMarginMm");
    output->setCurrentValue(QStringLiteral("pdf"));
    paper->setCurrentValue(snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::Custom));
    document.append(image(), QStringLiteral("original"));
    width->setText(QStringLiteral("not-a-number"));
    const auto valid = document.lastValidPdfSettings();
    for (const auto& draft :
         {QStringLiteral("-4.5"), QStringLiteral(""), QStringLiteral("unfinished")}) {
        margin->setText(draft);
        const auto value =
            draft == QStringLiteral("-4.5") ? -4.5 : std::numeric_limits<qreal>::quiet_NaN();
        output->setCurrentValue(QStringLiteral("static"));
        output->setCurrentValue(QStringLiteral("pdf"));
        QEvent languageChange(QEvent::LanguageChange);
        QApplication::sendEvent(&editor, &languageChange);
        require(width->text() == QStringLiteral("not-a-number") && margin->text() == draft &&
                    std::isnan(document.pdfSettings().page.customMillimeters.width()) &&
                    uniformMargins(document.pdfSettings(), value) &&
                    document.lastValidPdfSettings() == valid,
                "mode and language refreshes preserve the exact shared margin draft and last valid "
                "layout");
        document.clear();
        require(width->text() == QStringLiteral("not-a-number") && margin->text() == draft,
                "clearing images preserves incomplete paper input and the shared margin draft");
    }
    width->clear();
    require(width->text().isEmpty() &&
                std::isnan(document.pdfSettings().page.customMillimeters.width()),
            "empty dimensions remain incomplete instead of clamping to a minimum");
    paper->setCurrentValue(snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::A4));
    require(width->text().isEmpty(),
            "switching to a standard paper retains the hidden custom draft");
    paper->setCurrentValue(snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::Custom));
    require(width->text().isEmpty() && width->status() == AdLineEdit::Status::Error,
            "returning to custom paper restores validation of the incomplete custom draft");
    width->setText(QStringLiteral("100.25"));
    margin->setText(QStringLiteral("0"));
    require(document.lastValidPdfSettings() == document.pdfSettings() &&
                uniformMargins(document.pdfSettings(), 0),
            "corrected settings resume the live preview without losing independent fields");
}

void sidebarModesAndSelectedTransforms() {
    ImageStitchingDocument document;
    const auto id = document.append(image(), QStringLiteral("original"));
    const qint64 originalKey = document.items().first().image.cacheKey();
    ImageStitchingEditorWidget editor(&document);
    editor.resize(1200, 800);
    editor.show();
    refresh();
    auto* form = control<AdForm>(editor, "collageSettingsForm");
    auto* output = control<AdSegmented>(editor, "collageImageType");
    auto* pdf = control<ImageStitchingPdfSettingsWidget>(editor, "collagePdfSettings");
    const auto formItems = form->items();
    require(formItems.indexOf(form->field(QStringLiteral("output_type"))) <
                formItems.indexOf(form->field(QStringLiteral("collageLayoutType"))),
            "Image type is placed before Layout type");
    require(document.outputType() == ImageStitchingOutputType::StaticImage &&
                editor.canvas()->isVisible() && !editor.pdfGrid()->isVisible() && !pdf->isVisible(),
            "new editor windows retain the static canvas and default image output");
    auto* border = control<adqt::widgets::AdInputNumber>(editor, "collageOuterBorder");
    border->setValue(17);
    const auto rasterSettings = document.settings();
    output->setCurrentValue(QStringLiteral("pdf"));
    refresh();
    require(document.outputType() == ImageStitchingOutputType::PdfDocument &&
                !editor.canvas()->isVisible() && editor.pdfGrid()->isVisible() &&
                pdf->isVisible() && !control<QWidget>(editor, "collageThumbnailRow")->isVisible(),
            "PDF mode displays the grid and PDF form and hides static canvas and thumbnails");
    for (const auto* name :
         {"collageLayoutType", "collageLayoutStyle", "collageLayoutDirection", "collageLayoutCount",
          "collageSizing", "collageOuterBorder", "collageImageSpacing", "collageBackgroundColor"})
        require(!control<QWidget>(editor, name)->isVisible(),
                "PDF mode hides every static-only layout field");
    auto* toolbar = control<QWidget>(editor, "collagePdfImageToolbar");
    require(toolbar->parentWidget() == editor.pdfGrid() && toolbar->isVisible() &&
                pdf->findChildren<AdButton*>().size() == 9 &&
                !pdf->findChild<AdForm*>()->field(QStringLiteral("transforms")),
            "selected-page actions float over the PDF grid and leave the settings sidebar");
    const std::array<const char*, 6> pdfActions{
        "collagePdfRotateRight",  "collagePdfRotateLeft",     "collagePdfFlipHorizontal",
        "collagePdfFlipVertical", "collagePdfResetTransform", "collagePdfDeleteSelected"};
    const std::array<const char*, 6> staticActions{
        "collageRotateClockwise", "collageRotateCounterclockwise", "collageFlipHorizontal",
        "collageFlipVertical",    "collageResetTransform",         "collageDeleteSelected"};
    for (std::size_t index = 0; index < pdfActions.size(); ++index) {
        auto* pdfAction = control<AdButton>(editor, pdfActions[index]);
        auto* staticAction = control<AdButton>(editor, staticActions[index]);
        require(pdfAction->parentWidget() == toolbar && pdfAction->size() == staticAction->size() &&
                    pdfAction->buttonStyle() == staticAction->buttonStyle() &&
                    pdfAction->accentRole() == staticAction->accentRole() &&
                    pdfAction->toolTip() == staticAction->toolTip(),
                "PDF selection uses the same actions and button styling as the static toolbar");
    }
    const std::array<const char*, 4> transforms{"collagePdfRotateLeft", "collagePdfRotateRight",
                                                "collagePdfFlipHorizontal",
                                                "collagePdfFlipVertical"};
    for (const auto* name : transforms) {
        auto* button = control<AdButton>(editor, name);
        require(button->isEnabled() && !button->accessibleName().isEmpty() &&
                    !button->toolTip().isEmpty(),
                "selected-page transform controls are enabled and accessible");
        button->click();
    }
    require(document.items().first().id == id &&
                document.items().first().image.cacheKey() == originalKey &&
                document.items().first().revision == 5 &&
                document.items().first().transform == QTransform(-1, 0, 0, -1, 0, 0) &&
                document.settings() == rasterSettings,
            "PDF transform controls edit shared transformations without replacing originals or "
            "static settings");
    editor.setExportBusy(true);
    require(toolbar->isVisible() &&
                control<AdButton>(editor, "collagePdfPreviewImage")->isEnabled(),
            "export keeps the selected-page toolbar available for original-image preview");
    for (const auto* name : transforms)
        require(!control<AdButton>(editor, name)->isEnabled(),
                "export locks selected-page transformations");
    require(!output->isEnabled() && !control<AdLineEdit>(editor, "pdfMarginMm")->isEnabled(),
            "export locks both output mode and PDF form edits");
    editor.setExportBusy(false);
    require(toolbar->isVisible(), "the selected-page toolbar remains available after export");
    document.select(0);
    require(!toolbar->isVisible(), "the selected-page toolbar hides when selection is cleared");
    for (const auto* name : transforms)
        require(!control<AdButton>(editor, name)->isEnabled(),
                "transform controls are disabled when no page is selected");
    output->setCurrentValue(QStringLiteral("static"));
    require(document.settings() == rasterSettings && border->value() == 17 &&
                document.items().first().transform == QTransform(-1, 0, 0, -1, 0, 0) &&
                editor.canvas()->isVisible() && !editor.pdfGrid()->isVisible(),
            "returning to static output restores its form settings and shares edited image "
            "transformations");
}

void fieldEditsMergeAndRetranslate() {
    QTemporaryDir temporary;
    require(temporary.isValid(), "create a settings configuration fixture");
    storage::ConfigurationStore configuration(temporary.filePath(QStringLiteral("settings.json")),
                                              true, true, 60000);
    ImageStitchingSettingsStore store(configuration);
    ImageStitchingDocument first, second;
    ImageStitchingEditorWidget firstEditor(&first), secondEditor(&second);
    const auto connectStore = [&](ImageStitchingEditorWidget& editor,
                                  ImageStitchingDocument& document) {
        QObject::connect(&editor, &ImageStitchingEditorWidget::settingsEdited, &editor,
                         [&document, &store](const QString& field) {
                             if (field.startsWith(QStringLiteral("pdf/")))
                                 static_cast<void>(
                                     store.writePdf(field.mid(4), document.pdfSettings()));
                             else
                                 static_cast<void>(store.write(field, document.settings()));
                         });
    };
    connectStore(firstEditor, first);
    connectStore(secondEditor, second);
    control<AdSelect>(firstEditor, "pdfPaperSize")
        ->setCurrentValue(snow_shot::pdf::paperKey(snow_shot::pdf::PaperSize::Custom));
    control<AdLineEdit>(firstEditor, "pdfWidthMm")->setText(QStringLiteral("180.5"));
    control<AdLineEdit>(firstEditor, "pdfHeightMm")->setText(QStringLiteral("260.25"));
    control<AdLineEdit>(firstEditor, "pdfMarginMm")->setText(QStringLiteral("12.5"));
    control<AdLineEdit>(secondEditor, "pdfMarginMm")->setText(QStringLiteral("20.25"));
    const auto merged = store.readPdf();
    require(uniformMargins(first.pdfSettings(), 12.5) &&
                uniformMargins(second.pdfSettings(), 20.25) &&
                second.pdfSettings().page.paperSize == snow_shot::pdf::PaperSize::A4 &&
                merged.page.paperSize == snow_shot::pdf::PaperSize::Custom &&
                merged.page.customMillimeters.width() == 180.5 &&
                merged.page.customMillimeters.height() == 260.25 && uniformMargins(merged, 20.25),
            "one window's latest uniform margin merges without overwriting another window's paper "
            "dimensions");
    auto* margin = control<AdLineEdit>(firstEditor, "pdfMarginMm");
    auto* quality = control<AdSlider>(firstEditor, "collagePdfImageQuality");
    margin->setText(QStringLiteral("-2.25"));
    const auto persisted = store.readPdf();
    for (const auto* locale : {"en_US", "zh_CN", "zh_TW"}) {
        QTranslator translator;
        require(translator.load(
                    QStringLiteral(":/i18n/snow_shot_%1.qm").arg(QString::fromLatin1(locale))),
                "load every supported PDF settings translation catalog");
        QApplication::installTranslator(&translator);
        refresh();
        const auto label = QCoreApplication::translate("PdfPageEditor", "Page margin");
        const auto qualityLabel =
            QCoreApplication::translate("ScreenshotSaveAsFileDialog", "Quality");
        const auto marks = quality->marks();
        require(quality->accessibleName() == qualityLabel &&
                    fieldFor(quality)->label() == qualityLabel && marks.size() == 2 &&
                    marks.value(0).label ==
                        QCoreApplication::translate("ScreenshotSaveAsFileDialog", "0%") &&
                    marks.value(100).label ==
                        QCoreApplication::translate("ScreenshotSaveAsFileDialog", "Lossless"),
                "language changes restore the same quality label and marks as the save dialog");
        require(margin->text() == QStringLiteral("-2.25") &&
                    margin->status() == AdLineEdit::Status::Error &&
                    margin->accessibleName() == label && fieldFor(margin)->label() == label &&
                    fieldFor(margin)->helpText() ==
                        QCoreApplication::translate("PdfPageEditor",
                                                    "Enter a nonnegative page margin") &&
                    store.readPdf() == persisted,
                "language changes retranslate the singular margin and errors without losing drafts "
                "or persisting invalid input");
        QApplication::removeTranslator(&translator);
        refresh();
    }
}

void templateSettingsPersistIndependently() {
    QTemporaryDir temporary;
    require(temporary.isValid(), "create isolated template preferences");
    storage::ConfigurationStore configuration(temporary.filePath(QStringLiteral("settings.json")),
                                              true, true, 60000);
    ImageStitchingSettingsStore store(configuration);
    const auto defaults = store.readPdf();
    require(defaults.stitchingMethod == ImageStitchingPdfStitchingMethod::PageBased &&
                defaults.templateType == ImageStitchingPdfTemplateType::TwoImages &&
                defaults.imageSpacingMm == 5 && defaults.imageQuality == 100,
            "missing preferences retain the original layout and lossless image quality defaults");
    auto first = defaults;
    first.stitchingMethod = ImageStitchingPdfStitchingMethod::TemplateBased;
    first.templateType = ImageStitchingPdfTemplateType::SevenImages;
    first.imageSpacingMm = 7.25;
    require(store.writePdf({QStringLiteral("stitching_method"), QStringLiteral("template_type"),
                            QStringLiteral("image_spacing_mm")},
                           first),
            "template choices persist together");
    auto second = defaults;
    second.templateType = ImageStitchingPdfTemplateType::IdCard;
    require(store.writePdf(QStringLiteral("template_type"), second),
            "an older independent form can update only its edited template");
    const auto restored = store.readPdf();
    require(
        restored.stitchingMethod == ImageStitchingPdfStitchingMethod::TemplateBased &&
            restored.templateType == ImageStitchingPdfTemplateType::IdCard &&
            restored.imageSpacingMm == 7.25 &&
            configuration.value(QStringLiteral("collage/pdf_stitching_method")) ==
                QJsonValue(QStringLiteral("template_based")) &&
            configuration.value(QStringLiteral("collage/pdf_template_type")) ==
                QJsonValue(QStringLiteral("id_card")),
        "stable serialized values restore method, template and spacing without stale overwrites");
    require(!configuration.setValue(QStringLiteral("collage/pdf_image_spacing_mm"), -1) &&
                !configuration.setValue(QStringLiteral("collage/pdf_image_spacing_mm"),
                                        std::numeric_limits<double>::infinity()) &&
                !configuration.setValue(QStringLiteral("collage/pdf_template_type"),
                                        QStringLiteral("unsupported")) &&
                store.readPdf() == restored,
            "invalid spacing and template preferences are rejected without replacing remembered "
            "choices");
    const auto qualityKey = QStringLiteral("collage/pdf_image_quality");
    require(!configuration.setValue(qualityKey, -1) && !configuration.setValue(qualityKey, 101) &&
                !configuration.setValue(qualityKey, 75.5) && store.readPdf() == restored,
            "stored image quality must be an integer between 0 and 100");
}

void renderPdfEditor(const QString& path) {
    ImageStitchingDocument document;
    document.setOutputType(ImageStitchingOutputType::PdfDocument);
    const std::array<QSize, 8> sizes{QSize(480, 650), QSize(180, 2500), QSize(960, 360),
                                     QSize(500, 500), QSize(600, 800),  QSize(400, 560),
                                     QSize(720, 400), QSize(380, 700)};
    const QStringList names{
        QStringLiteral("Travel journal cover.png"),
        QStringLiteral("Long scrolling capture.png"),
        QStringLiteral("Panoramic scene.jpg"),
        QStringLiteral("Transparent artwork.png"),
        QStringLiteral("An exceptionally long image name that should be elided while its complete "
                       "name remains available in a tooltip.png"),
        QStringLiteral("Invoice scan.png"),
        QStringLiteral("Wide illustration.webp"),
        QStringLiteral("Final page.png")};
    QVector<quint64> ids;
    for (std::size_t index = 0; index < sizes.size(); ++index) {
        const QSize size = sizes[index];
        QImage source(size, QImage::Format_ARGB32_Premultiplied);
        const bool transparent = index == 3;
        source.fill(transparent ? QColor(Qt::transparent) : QColor(Qt::white));
        QPainter painter(&source);
        painter.setRenderHint(QPainter::Antialiasing);
        const QColor color = QColor::fromHsv(static_cast<int>(index) * 37, 110, 220);
        QLinearGradient gradient(QPointF(0, 0), QPointF(size.width(), size.height()));
        gradient.setColorAt(0, color.lighter(125));
        gradient.setColorAt(1, color.darker(110));
        painter.setPen(Qt::NoPen);
        painter.setBrush(gradient);
        if (transparent)
            painter.drawEllipse(QRectF(35, 35, size.width() - 70, size.height() - 70));
        else
            painter.drawRect(source.rect());
        const int rows = index == 1 ? 28 : 7;
        for (int row = 0; row < rows; ++row) {
            const qreal top = qreal(size.height()) * (row + 1) / (rows + 2);
            painter.setBrush(QColor(255, 255, 255, row % 2 == 0 ? 210 : 120));
            painter.drawRoundedRect(QRectF(size.width() * 0.15, top, size.width() * 0.7,
                                           qreal(size.height()) / (rows + 2) * 0.4),
                                    8, 8);
        }
        painter.end();
        source.setColorSpace(QColorSpace::SRgb);
        const auto id = document.append(std::move(source), names[static_cast<qsizetype>(index)]);
        require(id != 0, "admit the PDF editor visual fixture");
        ids.append(id);
    }
    require(document.rotate(ids[2], true) && document.flip(ids[4], true),
            "visual fixture includes shared rotation and flip transformations");
    document.select(ids.first());
    ImageStitchingEditorWidget editor(&document);
    editor.resize(1200, 850);
    editor.show();
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 250) {
        QApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    if (auto* card = editor.pdfGrid()->findChild<QWidget*>(
            QStringLiteral("collagePdfPage_%1").arg(ids.first())))
        card->setFocus(Qt::OtherFocusReason);
    refresh();
    require(editor.grab().save(path), "save the PDF editor visual QA snapshot");
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    try {
        TemporaryApplicationStorage temporaryStorage(application);
        const QStringList arguments = application.arguments();
        const auto renderArgument = arguments.indexOf(QStringLiteral("--render-path"));
        if (renderArgument >= 0 && renderArgument + 1 < arguments.size()) {
            renderPdfEditor(arguments[renderArgument + 1]);
            return 0;
        }
        validSettingsUpdateAndValidation();
        imageSizeSelection();
        customPaperSpacing();
        templateSettingsAndImageSize();
        invalidSelectionsHaveFieldErrors();
        rawInvalidDraftSurvivesRefresh();
        sidebarModesAndSelectedTransforms();
        fieldEditsMergeAndRetranslate();
        templateSettingsPersistIndependently();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
