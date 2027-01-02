#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshotstylebinding.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "test_require.h"
#include "widgets/button.h"
#include "widgets/color_picker.h"
#include "widgets/slider.h"
#include "widgets/select.h"

#include <QApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QScopeGuard>

namespace {
using namespace snow_shot::presentation;

using snow_shot::tests::require;

void mouse(SnowCanvasWidget& canvas, QEvent::Type type, QPointF point,
           Qt::MouseButton button = Qt::LeftButton,
           Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
    QMouseEvent event(type, point, canvas.mapToGlobal(point.toPoint()),
                      type == QEvent::MouseMove ? Qt::NoButton : button,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : button, modifiers);
    QApplication::sendEvent(&canvas, &event);
}

void drag(SnowCanvasWidget& canvas, QPointF from, QPointF to) {
    mouse(canvas, QEvent::MouseButtonPress, from);
    mouse(canvas, QEvent::MouseMove, to);
    mouse(canvas, QEvent::MouseButtonRelease, to);
}

QJsonObject lastElementData(const SnowCanvasRuntime& runtime, const QString& kind) {
    return QJsonDocument::fromJson(runtime.serializeDocumentSession())
        .object()
        .value(QStringLiteral("document"))
        .toObject()
        .value(QStringLiteral("slots"))
        .toArray()
        .last()
        .toObject()
        .value(QStringLiteral("data"))
        .toObject()
        .value(kind)
        .toObject();
}

void solidFillKeepsMaskGeometryAcrossPaintChanges(bool pen) {
    const auto original = screenshotCanvasToolStyleDefaults();
    const auto restore =
        qScopeGuard([&] { static_cast<void>(persistScreenshotCanvasToolStyles(original)); });
    auto defaults = original;
    defaults.rectangleFilter = {SnowCanvasFilterType::GaussianBlur, 0.37, 1, 2};
    defaults.penFilter = {SnowCanvasFilterType::GaussianBlur, 0.37, 1, 18};
    require(persistScreenshotCanvasToolStyles(defaults), "save initial Mosaic settings");
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    ScreenshotToolPalette::Options options;
    options.showFilterTool = true;
    options.styleDefaults = defaults;
    ScreenshotToolPalette palette(options);
    ScreenshotStyleBinding binding(palette, canvas, &palette);
    QObject::connect(&canvas, &SnowCanvasWidget::styleToolbarStateChanged, &palette,
                     [&] { palette.setStyleToolbarState(canvas.canvasStyleToolbarState()); });
    applyScreenshotCanvasToolStyles(canvas, defaults);
    canvas.resize(400, 300);
    canvas.show();
    require(
        runtime.setAutomaticallySelectNewlyCreatedElements(true) &&
            runtime.setAutomaticSelectionExcludedTools({}) &&
            canvas.setViewportCamera(200, 150, 1) &&
            canvas.setCanvasTool(pen ? SnowCanvasTool::PenFilter : SnowCanvasTool::RectangleFilter),
        "prepare Solid fill canvas");
    palette.setActiveTool(pen ? ScreenshotToolPalette::Tool::BrushFilter
                              : ScreenshotToolPalette::Tool::RectangleFilter);
    palette.setStyleToolbarState(canvas.canvasStyleToolbarState());
    palette.show();
    QApplication::processEvents();
    const QString prefix =
        pen ? QStringLiteral("screenshotPenFilter") : QStringLiteral("screenshotFilter");
    auto* types =
        palette.findChild<adqt::widgets::AdSelect*>(prefix + QStringLiteral("TypeSelect"));
    auto* picker =
        palette.findChild<adqt::widgets::AdColorPicker*>(prefix + QStringLiteral("ColorPicker"));
    auto* intensity =
        palette.findChild<adqt::widgets::AdSlider*>(prefix + QStringLiteral("IntensitySlider"));
    require(types && picker && intensity && !picker->isVisible() && intensity->isVisible(),
            "ordinary effects expose intensity");
    types->setCurrentIndex(3);
    require(picker->isVisible() && !intensity->isVisible() && !intensity->isEnabled() &&
                picker->value().solidColor == QColor(Qt::black) && !palette.stepFilterIntensity(1),
            "Solid fill replaces intensity with opaque black and ignores intensity wheel steps");
    const QColor chosen(74, 11, 55, 120);
    picker->setValue(adqt::widgets::AdColorValue::solid(Qt::green));
    require(screenshotCanvasToolStyleDefaults().penFilter.solidFillColor == QColor(Qt::black),
            "picker samples leave creation settings unchanged");
    picker->commitValue(adqt::widgets::AdColorValue::solid(chosen));
    const auto saved = screenshotCanvasToolStyleDefaults();
    require(saved.rectangleFilter.solidFillColor == chosen &&
                saved.penFilter.solidFillColor == chosen &&
                (pen ? saved.penFilter : saved.rectangleFilter).solidFill &&
                saved.rectangleFilter.strength == 0.37 && saved.freeDraw == defaults.freeDraw &&
                saved.rectangle == defaults.rectangle,
            "Solid fill remembers one independent RGBA color");
    drag(canvas, {80, 100}, {180, 160});
    const auto selected = canvas.canvasStyleToolbarState();
    require(selected.source == (pen ? SnowCanvasStyleToolbarSource::SelectedPenFilter
                                    : SnowCanvasStyleToolbarSource::SelectedRectangleFilter) &&
                selected.filterStyle.solidFill && selected.filterStyle.solidFillColor == chosen,
            "a solid mask keeps its Mosaic editing controls");
    const QString kind = pen ? QStringLiteral("PenFilter") : QStringLiteral("Filter");
    const auto solid = [&] {
        return lastElementData(runtime, kind).contains(QStringLiteral("solid_fill_color"));
    };
    const auto blurred = [&] {
        return lastElementData(runtime, kind).value(QStringLiteral("filter_type")).toString() ==
               QStringLiteral("GaussianBlur");
    };
    require(solid(), "Solid fill persists as paint on the Mosaic mask");
    const auto initialMask = lastElementData(runtime, kind);
    int commits = 0;
    QObject::connect(&canvas, &SnowCanvasWidget::styleEditCommitted, &palette,
                     [&](const SnowCanvasStyleEdit& edit) {
                         if (std::holds_alternative<SnowCanvasFilterEdit>(edit))
                             ++commits;
                     });
    const auto maskPixel = [&] { return canvas.grab(QRect(130, 130, 1, 1)).toImage(); };
    const auto initialPixel = maskPixel();
    picker->setPopupVisible(true);
    picker->commitValue(adqt::widgets::AdColorValue::solid(Qt::green));
    require(picker->popupVisible() && commits == 0 && maskPixel() != initialPixel,
            "an open picker previews the selected mask on the canvas");
    picker->closePopupWithoutCommit();
    require(commits == 0 && picker->value().solidColor == chosen && maskPixel() == initialPixel,
            "canceling the picker restores the swatch and the canvas");
    picker->setPopupVisible(true);
    picker->setValue(adqt::widgets::AdColorValue::solid(Qt::green));
    picker->setValue(adqt::widgets::AdColorValue::solid(Qt::red));
    require(commits == 0 && lastElementData(runtime, kind) == initialMask &&
                screenshotCanvasToolStyleDefaults().penFilter.solidFillColor == chosen,
            "picker samples only preview the selected mask");
    const QColor second(1, 99, 200, 78);
    picker->commitValue(adqt::widgets::AdColorValue::solid(second));
    picker->setPopupVisible(false);
    require(commits == 1 && canvas.canvasStyleToolbarState().filterStyle.solidFillColor == second,
            "finishing the picker commits one recolor");
    require(canvas.undo() && lastElementData(runtime, kind) == initialMask && canvas.redo() &&
                canvas.canvasStyleToolbarState().filterStyle.solidFillColor == second,
            "one undo reverts the entire color edit and redo restores it");
    types->setCurrentValue(static_cast<int>(SnowCanvasFilterType::GaussianBlur));
    require(intensity->isVisible() && !picker->isVisible() && intensity->value() == 37 && blurred(),
            "switching to blur restores intensity on the same mask");
    types->setCurrentIndex(3);
    require(solid() && picker->value().solidColor == second,
            "switching back restores the remembered color");
    require(canvas.undo() && blurred() && canvas.redo() && solid(),
            "paint changes undo and redo in place");
}

void selectedFiltersRememberOnlyTheirCreationFamily(bool pen) {
    const auto original = screenshotCanvasToolStyleDefaults();
    const auto restore =
        qScopeGuard([&] { static_cast<void>(persistScreenshotCanvasToolStyles(original)); });
    auto expected = original;
    expected.rectangleFilter = {SnowCanvasFilterType::Mosaic, 0.5, 0.8, 4};
    expected.penFilter = {SnowCanvasFilterType::GaussianBlur, 0.5, 0.6, 12};
    require(persistScreenshotCanvasToolStyles(expected), "save distinct filter family defaults");

    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    ScreenshotToolPalette::Options options;
    options.showFilterTool = true;
    options.styleDefaults = expected;
    ScreenshotToolPalette palette(options);
    ScreenshotStyleBinding binding(palette, canvas, &palette);
    QObject::connect(&canvas, &SnowCanvasWidget::styleToolbarStateChanged, &palette,
                     [&] { palette.setStyleToolbarState(canvas.canvasStyleToolbarState()); });
    applyScreenshotCanvasToolStyles(canvas, expected);
    canvas.resize(400, 300);
    canvas.show();
    require(canvas.setViewportCamera(200, 150, 1), "prepare filter fixture viewport");
    const auto tool = pen ? SnowCanvasTool::PenFilter : SnowCanvasTool::RectangleFilter;
    require(canvas.setCanvasTool(tool), "activate filter creation fixture");
    drag(canvas, {80, 100}, {180, 160});
    palette.setActiveTool(pen ? ScreenshotToolPalette::Tool::BrushFilter
                              : ScreenshotToolPalette::Tool::RectangleFilter);
    mouse(canvas, QEvent::MouseButtonPress, {130, 130}, Qt::RightButton);
    mouse(canvas, QEvent::MouseButtonRelease, {130, 130}, Qt::RightButton);
    const auto selectedSource = pen ? SnowCanvasStyleToolbarSource::SelectedPenFilter
                                    : SnowCanvasStyleToolbarSource::SelectedRectangleFilter;
    require(canvas.canvasStyleToolbarState().source == selectedSource,
            "filter quick selection exposes its corresponding style toolbar");
    palette.setStyleToolbarState(canvas.canvasStyleToolbarState());
    palette.show();
    QApplication::processEvents();

    auto& edited = pen ? expected.penFilter : expected.rectangleFilter;
    const auto verify = [&] {
        const auto state = canvas.canvasStyleToolbarState();
        require(state.source == selectedSource && state.filterStyle.type == edited.type &&
                    state.filterStyle.opacity == edited.opacity &&
                    (!pen || state.filterStyle.strokeWidth == edited.strokeWidth),
                "selected filter receives the requested appearance patch");
        require(palette.creationStyleDefaults() == expected,
                "selected filter edits remember only the corresponding palette defaults");
        require(screenshotCanvasToolStyleDefaults() == expected,
                "selected filter edits persist only the corresponding filter family");
    };

    if (pen) {
        auto* width = palette.findChild<adqt::widgets::AdButton*>(
            QStringLiteral("screenshotPenFilterStrokeWidthPreset4"));
        require(width != nullptr, "selected pen filter exposes the stroke width preset");
        width->click();
        edited.strokeWidth = 54;
        verify();
    }
    auto* type = palette.findChild<adqt::widgets::AdSelect*>(
        pen ? QStringLiteral("screenshotPenFilterTypeSelect")
            : QStringLiteral("screenshotFilterTypeSelect"));
    require(type != nullptr, "selected filter exposes its type editor");
    type->setCurrentData(static_cast<int>(SnowCanvasFilterType::Inversion),
                         adqt::widgets::AdSelect::DefaultValueRole);
    edited.type = SnowCanvasFilterType::Inversion;
    verify();

    require(canvas.setCanvasTool(SnowCanvasTool::Select),
            "switch to Select for direct appearance-edit context resolution");
    palette.setActiveTool(ScreenshotToolPalette::Tool::Select);
    mouse(canvas, QEvent::MouseButtonPress, {130, 130});
    mouse(canvas, QEvent::MouseButtonRelease, {130, 130});
    auto style = canvas.canvasStyleToolbarState().filterStyle;
    style.opacity = 0.35;
    require(canvas.commitStyleEdit(
                SnowCanvasFilterEdit{style, SnowCanvasFilterStylePropertyOpacity, !pen}),
            "selected filter opacity patches resolve their family from current selection");
    edited.opacity = style.opacity;
    verify();

    require(canvas.resetEditingState() && canvas.setCanvasTool(tool),
            "leave filter selection and inspect subsequent creation defaults");
    require(canvas.canvasStyleToolbarState().filterStyle == edited,
            "subsequent filter creation uses every selected appearance change");
    drag(canvas, {250, 200}, {340, 250});
    const auto created =
        lastElementData(runtime, pen ? QStringLiteral("PenFilter") : QStringLiteral("Filter"));
    require(created.value(QStringLiteral("filter_type")).toString() ==
                    QStringLiteral("Inversion") &&
                created.value(QStringLiteral("opacity")).toDouble() == edited.opacity &&
                (!pen ||
                 created.value(QStringLiteral("stroke_width")).toDouble() == edited.strokeWidth),
            "new filter elements inherit the edited type, opacity and pen stroke width");
    require(canvas.resetEditingState() && canvas.setCanvasTool(pen ? SnowCanvasTool::RectangleFilter
                                                                   : SnowCanvasTool::PenFilter),
            "inspect the other filter creation family");
    require(canvas.canvasStyleToolbarState().filterStyle ==
                (pen ? expected.rectangleFilter : expected.penFilter),
            "selected filter patches preserve the other family's session defaults");
}

void mixedFilterSelectionRemembersEveryAffectedFamily(bool penPrimary) {
    const auto original = screenshotCanvasToolStyleDefaults();
    const auto restore =
        qScopeGuard([&] { static_cast<void>(persistScreenshotCanvasToolStyles(original)); });
    auto expected = original;
    expected.rectangleFilter = {SnowCanvasFilterType::Mosaic, 0.5, 0.8, 4};
    expected.penFilter = {SnowCanvasFilterType::GaussianBlur, 0.5, 0.6, 12};
    require(persistScreenshotCanvasToolStyles(expected), "save mixed filter fixture defaults");
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    ScreenshotToolPalette::Options options;
    options.showFilterTool = true;
    options.styleDefaults = expected;
    ScreenshotToolPalette palette(options);
    ScreenshotStyleBinding binding(palette, canvas, &palette);
    QObject::connect(&canvas, &SnowCanvasWidget::styleToolbarStateChanged, &palette,
                     [&] { palette.setStyleToolbarState(canvas.canvasStyleToolbarState()); });
    applyScreenshotCanvasToolStyles(canvas, expected);
    canvas.resize(400, 300);
    canvas.show();
    require(canvas.setViewportCamera(200, 150, 1) &&
                canvas.setCanvasTool(SnowCanvasTool::RectangleFilter),
            "prepare mixed filter rectangle fixture");
    drag(canvas, {70, 70}, {130, 130});
    require(canvas.setCanvasTool(SnowCanvasTool::PenFilter), "prepare mixed pen filter fixture");
    drag(canvas, {250, 80}, {330, 140});
    require(canvas.setCanvasTool(SnowCanvasTool::Select), "select both filter families");
    palette.setActiveTool(ScreenshotToolPalette::Tool::Select);
    const QPointF first = penPrimary ? QPointF(100, 100) : QPointF(290, 110);
    const QPointF second = penPrimary ? QPointF(290, 110) : QPointF(100, 100);
    mouse(canvas, QEvent::MouseButtonPress, first);
    mouse(canvas, QEvent::MouseButtonRelease, first);
    mouse(canvas, QEvent::MouseButtonPress, second, Qt::LeftButton, Qt::ShiftModifier);
    mouse(canvas, QEvent::MouseButtonRelease, second, Qt::LeftButton, Qt::ShiftModifier);
    const auto selected = canvas.canvasStyleToolbarState();
    require(selected.selectedElementCount == 2 &&
                selected.source == (penPrimary
                                        ? SnowCanvasStyleToolbarSource::SelectedPenFilter
                                        : SnowCanvasStyleToolbarSource::SelectedRectangleFilter) &&
                (selected.filterStyleMixed & SnowCanvasFilterStyleMixedContainsBothFamilies) != 0,
            "mixed filter selection reports both creation families to the toolbar");
    palette.setStyleToolbarState(selected);
    palette.show();
    QApplication::processEvents();

    const auto verify = [&] {
        require(palette.creationStyleDefaults() == expected &&
                    screenshotCanvasToolStyleDefaults() == expected,
                "mixed filter edits remember and persist only properties of affected families");
    };
    auto style = canvas.canvasStyleToolbarState().filterStyle;
    style.strokeWidth = 54;
    require(canvas.commitStyleEdit(
                SnowCanvasFilterEdit{style, SnowCanvasFilterStylePropertyStrokeWidth, !penPrimary}),
            "mixed selected filter stroke edits resolve pen width regardless of the primary");
    expected.penFilter.strokeWidth = 54;
    verify();
    style = canvas.canvasStyleToolbarState().filterStyle;
    style.type = SnowCanvasFilterType::Inversion;
    require(canvas.commitStyleEdit(
                SnowCanvasFilterEdit{style, SnowCanvasFilterStylePropertyType, !penPrimary}),
            "mixed selected filter type edits resolve every selected family");
    expected.rectangleFilter.type = SnowCanvasFilterType::Inversion;
    expected.penFilter.type = SnowCanvasFilterType::Inversion;
    verify();
    style = canvas.canvasStyleToolbarState().filterStyle;
    style.opacity = 0.35;
    require(
        canvas.commitStyleEdit(SnowCanvasFilterEdit{style, SnowCanvasFilterStylePropertyOpacity}),
        "mixed selected filter opacity edits resolve every selected family");
    expected.rectangleFilter.opacity = style.opacity;
    expected.penFilter.opacity = style.opacity;
    verify();

    require(canvas.resetEditingState() && canvas.setCanvasTool(SnowCanvasTool::RectangleFilter) &&
                canvas.canvasStyleToolbarState().filterStyle == expected.rectangleFilter,
            "mixed edits update rectangle defaults without changing its unused pen width");
    drag(canvas, {70, 210}, {130, 270});
    const auto rectangle = lastElementData(runtime, QStringLiteral("Filter"));
    require(rectangle.value(QStringLiteral("filter_type")).toString() ==
                    QStringLiteral("Inversion") &&
                rectangle.value(QStringLiteral("opacity")).toDouble() == 0.35,
            "new rectangle filters inherit mixed selection appearance edits");
    require(canvas.resetEditingState() && canvas.setCanvasTool(SnowCanvasTool::PenFilter) &&
                canvas.canvasStyleToolbarState().filterStyle == expected.penFilter,
            "mixed edits update pen filter session defaults");
    drag(canvas, {250, 210}, {330, 270});
    const auto pen = lastElementData(runtime, QStringLiteral("PenFilter"));
    require(pen.value(QStringLiteral("filter_type")).toString() == QStringLiteral("Inversion") &&
                pen.value(QStringLiteral("opacity")).toDouble() == 0.35 &&
                pen.value(QStringLiteral("stroke_width")).toDouble() == 54,
            "new pen filters inherit mixed selection style and their own stroke width");
}
} // namespace

void runScreenshotSelectedFilterStyleTests() {
    solidFillKeepsMaskGeometryAcrossPaintChanges(false);
    solidFillKeepsMaskGeometryAcrossPaintChanges(true);
    selectedFiltersRememberOnlyTheirCreationFamily(true);
    selectedFiltersRememberOnlyTheirCreationFamily(false);
    mixedFilterSelectionRemembersEveryAffectedFamily(true);
    mixedFilterSelectionRemembersEveryAffectedFamily(false);
}
