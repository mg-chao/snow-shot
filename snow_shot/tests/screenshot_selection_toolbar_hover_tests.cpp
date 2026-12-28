#include "antd_icons.h"
#include "physical_key_test_support.h"
#include "screenshotselectiontoolbarwidgets.h"
#include "snow_draw_qt/snow_canvas_cursor.h"
#include "snow_shot/presentation/components/overlayslider.h"
#include "snow_shot/presentation/screenshotselectionlimits.h"
#include "snow_shot/presentation/screenshotselectiontoolbarwidget.h"
#include "snow_shot/presentation/screenshottoolbarcommands.h"
#include "snow_shot/presentation/wheeladjustmentcursor.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "theme/theme_manager.h"
#include "widgets/popover.h"
#include "widgets/select.h"
#include "widgets/slider.h"
#include "widgets/tooltip.h"

#include <QApplication>
#include <QAbstractEventDispatcher>
#include <QCoreApplication>
#include <QDir>
#include <QEnterEvent>
#include <QEvent>
#include <QEventLoop>
#include <QHideEvent>
#include <QHoverEvent>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QMouseEvent>
#include <QPainter>
#include <QPointF>
#include <QScreen>
#include <QTimer>
#include <QTranslator>
#include <QWidget>
#include <QWheelEvent>

#include <cmath>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <vector>

namespace {
class NoOpSelectionToolbarCommands final : public ScreenshotSelectionToolbarCommandSink {
  public:
    void toggleSelectionAspectRatioLockFromToolbar() override {
        ++lockToggleCount;
        ++interactionCount;
    }
    void
    setSelectionAspectRatioPresetFromToolbar(ScreenshotSelectionAspectRatioPreset preset) override {
        selectedPresets.push_back(preset);
        ++interactionCount;
        if (presetSelectionObserver) {
            presetSelectionObserver(preset);
        }
    }
    ScreenshotSelectionToolbarQuickSets selectionQuickSetsForToolbar() const override {
        return quickSets;
    }
    void applySelectionParamsFromToolbar(const ScreenshotSelectionParams& params) override {
        appliedParams.push_back(params);
        if (selectionParamsObserver) {
            selectionParamsObserver(params);
        }
    }
    void openSelectionResizeModalFromToolbar() override {
        ++resizeModalCount;
        ++interactionCount;
    }
    void hideColorPickersForScreenshotUi() override {
        ++interactionCount;
    }
    void adjustSelectionFromToolbar(int minDx, int minDy, int maxDx, int maxDy) override {
        lastAdjustment = {minDx, minDy, maxDx, maxDy};
        ++interactionCount;
    }
    void adjustSelectionEffectsFromWheel(int radius, int width) override {
        effectWheelEdits.emplace_back(radius, width);
        ++interactionCount;
    }
    void setSelectionCornerRadiusFromToolbar(int value) override {
        radiusEdits.push_back(value);
        ++interactionCount;
    }
    void setSelectionEffectWidthFromToolbar(int value) override {
        widthEdits.push_back(value);
        ++interactionCount;
    }
    void setSelectionToolbarHovered(bool hovered) override {
        toolbarHovered = hovered;
        ++interactionCount;
    }
    void setSelectionToolbarPopupVisible(bool visible) override {
        popupVisibility.push_back(visible);
        if (popupVisibilityObserver) {
            popupVisibilityObserver(visible);
        }
    }

    std::vector<int> lastAdjustment;
    std::vector<int> radiusEdits;
    std::vector<int> widthEdits;
    std::vector<QPoint> effectWheelEdits;
    int interactionCount = 0;
    int lockToggleCount = 0;
    int resizeModalCount = 0;
    std::vector<ScreenshotSelectionAspectRatioPreset> selectedPresets;
    ScreenshotSelectionToolbarQuickSets quickSets;
    std::vector<ScreenshotSelectionParams> appliedParams;
    std::function<void(const ScreenshotSelectionParams&)> selectionParamsObserver;
    std::function<void(ScreenshotSelectionAspectRatioPreset)> presetSelectionObserver;
    std::vector<bool> popupVisibility;
    std::function<void(bool)> popupVisibilityObserver;
    bool toolbarHovered = false;
};

class PixelUnitTranslator final : public QTranslator {
  public:
    bool isEmpty() const override {
        return false;
    }

    QString translate(const char*, const char* sourceText, const char*, int) const override {
        const QByteArray source(sourceText);
        if (source == "Pixels" || source == "Logical pixels") {
            return QStringLiteral("translated-unit");
        }
        return {};
    }
};

class AspectRatioTranslator final : public QTranslator {
  public:
    bool isEmpty() const override {
        return false;
    }
    QString translate(const char* context, const char* source, const char*, int) const override {
        if (QByteArray(context) != "ScreenshotSelectionToolbarWidget") {
            return {};
        }
        if (QByteArray(source) == "Free") {
            return QStringLiteral("Unconstrained selection");
        }
        if (QByteArray(source) == "Selection aspect ratio") {
            return QStringLiteral("Translated aspect ratio");
        }
        if (QByteArray(source) == "Selection presets") {
            return QStringLiteral("Translated selection presets");
        }
        if (QByteArray(source) == "Aspect ratio presets") {
            return QStringLiteral("Translated ratio presets");
        }
        if (QByteArray(source) == "Last selection") {
            return QStringLiteral("Translated last selection");
        }
        return {};
    }
};

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void sendEnter(QWidget* widget) {
    require(widget != nullptr, "enter-event target should exist");
    const QPointF localPosition(widget->rect().center());
    const QPointF globalPosition(widget->mapToGlobal(localPosition.toPoint()));
    QEnterEvent event(localPosition, localPosition, globalPosition);
    QCoreApplication::sendEvent(widget, &event);
}

void sendLeave(QWidget* widget) {
    require(widget != nullptr, "leave-event target should exist");
    QEvent event(QEvent::Leave);
    QCoreApplication::sendEvent(widget, &event);
}

void sendHide(QWidget* widget) {
    require(widget != nullptr, "hide-event target should exist");
    QHideEvent event;
    QCoreApplication::sendEvent(widget, &event);
}

QImage renderWidget(QWidget* widget,
                    QWidget::RenderFlags flags = QWidget::DrawWindowBackground |
                                                 QWidget::DrawChildren,
                    qreal dpr = 1.0) {
    require(widget != nullptr, "render target should exist");
    QImage image(widget->size() * dpr, QImage::Format_ARGB32_Premultiplied);
    image.setDevicePixelRatio(dpr);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    widget->render(&painter, QPoint(), QRegion(), flags);
    return image;
}

QImage textInk(const QImage& image) {
    QRect bounds;
    for (int y = 0; y < image.height(); ++y) {
        for (int x = 0; x < image.width(); ++x) {
            if (image.pixelColor(x, y).alpha() > 0) {
                bounds = bounds.united(QRect(x, y, 1, 1));
            }
        }
    }
    require(!bounds.isEmpty(), "ratio labels must render visible text");
    return image.copy(bounds);
}

void requireUnclippedRatioText(QLineEdit* input) {
    QLineEdit reference;
    reference.setFrame(false);
    reference.setReadOnly(true);
    reference.setFont(input->font());
    reference.setPalette(input->palette());
    reference.setText(input->text());
    reference.resize(input->width() + 100, input->height());
    require(
        textInk(renderWidget(input, QWidget::DrawChildren)) ==
            textInk(renderWidget(&reference, QWidget::DrawChildren)),
        "compact ratio labels must render every glyph without horizontal scrolling or clipping");
}

void panelBoundaryExclusivelyOwnsToolbarHoverState() {
    SelectionToolbarPanel panel;
    panel.resize(180, screenshot_selection_toolbar::PanelHeight);
    QLabel child(&panel);
    child.setGeometry(20, 2, 60, panel.height() - 4);

    std::vector<bool> hoverTransitions;
    QObject::connect(&panel, &SelectionToolbarPanel::hoverChanged, &panel,
                     [&hoverTransitions](bool hovered) { hoverTransitions.push_back(hovered); });

    require(!panel.hasMouseTracking() && !panel.testAttribute(Qt::WA_Hover),
            "panel boundary tracking should rely on QWidget enter/leave events");

    sendEnter(&child);
    sendLeave(&child);
    require(hoverTransitions.empty(),
            "descendant hover events must not control panel boundary state");

    sendEnter(&panel);
    require(hoverTransitions == std::vector<bool>({true}),
            "entering the panel should begin one hover session");

    sendEnter(&panel);
    require(hoverTransitions == std::vector<bool>({true}),
            "repeated panel enter events must not duplicate the hover transition");

    sendEnter(&child);
    sendLeave(&child);
    require(hoverTransitions == std::vector<bool>({true}),
            "moving across panel descendants must preserve the hover session");

    sendLeave(&panel);
    require(hoverTransitions == std::vector<bool>({true, false}),
            "leaving the panel should end the hover session");

    panel.setPointerInteractionEnabled(false);
    sendEnter(&panel);
    require(hoverTransitions == std::vector<bool>({true, false}),
            "a transparent panel must ignore a stale or synthetic enter event");

    panel.setPointerInteractionEnabled(true);
    sendEnter(&panel);
    require(hoverTransitions == std::vector<bool>({true, false, true}),
            "re-enabling the panel must restore its next hover session");

    sendHide(&panel);
    require(hoverTransitions == std::vector<bool>({true, false, true, false}),
            "hiding the panel must clear its hover state");

    sendEnter(&panel);
    require(hoverTransitions == std::vector<bool>({true, false, true, false, true}),
            "showing the panel must allow a fresh hover session");

    sendLeave(&panel);
    panel.setPointerInteractionEnabled(false);
    require(hoverTransitions == std::vector<bool>({true, false, true, false, true, false}),
            "disabling a hovered panel must synchronously clear its hover state");
    panel.setPointerInteractionEnabled(true);
    sendEnter(&panel);
    require(panel.pointerHovered(), "the panel must expose its authoritative hover state");
    panel.setEnabled(false);
    require(!panel.pointerHovered(), "QWidget disabling must synchronously end panel hover");
    sendEnter(&panel);
    require(!panel.pointerHovered(), "disabled panels must reject stale enter events");
}

void valueLabelPaintsFromQtHoverState() {
    SelectionToolbarValueLabel label;
    label.setText(QStringLiteral("640"));
    label.setFixedSize(label.sizeHint());
    require(label.testAttribute(Qt::WA_Hover) && !label.hasMouseTracking(),
            "value labels should use Qt hover state without mouse move tracking");

    const QImage idleImage = renderWidget(&label);
    sendEnter(&label);
    const QImage hoveredImage = renderWidget(&label);
    label.setPointerInteractionEnabled(false);
    sendEnter(&label);
    const QImage transparentImage = renderWidget(&label);
    label.setPointerInteractionEnabled(true);
    const QImage restoredImage = renderWidget(&label);

    require(hoveredImage != idleImage,
            "value-label enter events should enable the hover visual without cursor polling");
    require(transparentImage == idleImage && restoredImage == idleImage,
            "disabled value labels should clear hover and ignore stale enter events");

    sendEnter(&label);
    sendHide(&label);
    require(renderWidget(&label) == idleImage,
            "hiding a value label should clear its hover visual");

    sendEnter(&label);
    sendLeave(&label);
    require(renderWidget(&label) == idleImage,
            "value-label leave events should restore the idle visual");

    sendEnter(&label);
    label.setEnabled(false);
    SelectionToolbarValueLabel disabledReference;
    disabledReference.setText(label.text());
    disabledReference.setFixedSize(label.size());
    disabledReference.setEnabled(false);
    require(renderWidget(&label) == renderWidget(&disabledReference),
            "disabling a hovered value label must clear its hover visual");
    label.setEnabled(true);
    require(renderWidget(&label) == idleImage,
            "re-enabling a value label must wait for a fresh hover event");
}

void valueLabelCentersIconsAtEveryRenderScale() {
    const QColor iconColor(255, 0, 255);
    const int contentHeight = screenshot_selection_toolbar::PanelHeight -
                              screenshot_selection_toolbar::PanelVerticalPadding * 2;
    for (const qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0}) {
        QPixmap icon(QSize(qRound(screenshot_selection_toolbar::IconSize * dpr),
                           qRound(screenshot_selection_toolbar::IconSize * dpr)));
        icon.setDevicePixelRatio(dpr);
        icon.fill(iconColor);
        for (const bool iconOnly : {false, true}) {
            SelectionToolbarValueLabel label;
            label.setAttribute(Qt::WA_TranslucentBackground);
            label.setText(QStringLiteral("123"));
            if (iconOnly) {
                label.setIconOnlyPixmap(icon);
            } else {
                label.setLeadingIcon(icon);
            }
            for (const int height : {contentHeight, contentHeight + 1}) {
                label.setFixedSize(label.sizeHint().width(), height);
                QImage image(QSize(qRound(label.width() * dpr), qRound(height * dpr)),
                             QImage::Format_ARGB32_Premultiplied);
                image.setDevicePixelRatio(dpr);
                image.fill(Qt::transparent);
                QPainter painter(&image);
                label.render(&painter, QPoint(), QRegion(), QWidget::DrawChildren);
                painter.end();
                QRect iconBounds;
                for (int y = 0; y < image.height(); ++y) {
                    for (int x = 0; x < image.width(); ++x) {
                        const QColor pixel = image.pixelColor(x, y);
                        if (pixel.alpha() > 0 && pixel.red() == 255 && pixel.green() == 0 &&
                            pixel.blue() == 255) {
                            iconBounds = iconBounds.united(QRect(x, y, 1, 1));
                        }
                    }
                }
                require(!iconBounds.isEmpty(), "toolbar labels must paint the supplied icon");
                const qreal iconCenter = (iconBounds.top() + iconBounds.bottom() + 1) / 2.0;
                const qreal labelCenter = height * dpr / 2.0;
                if (std::abs(iconCenter - labelCenter) > 0.5) {
                    std::cerr << "iconOnly=" << iconOnly << ", height=" << height << ", dpr=" << dpr
                              << ", iconCenter=" << iconCenter << ", labelCenter=" << labelCenter
                              << '\n';
                }
                require(std::abs(iconCenter - labelCenter) <= 0.5,
                        "toolbar icons must be vertically centered within half a physical pixel");
            }
        }
    }
}

void selectionToolbarInputSurfaceMatchesInteractivePanel() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(640, 360);

    QWidget canvas(&host);
    canvas.setGeometry(host.rect());
    canvas.setCursor(Qt::CrossCursor);

    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(80, 120, 320, 180), false, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::Full);
    toolbar.move(120, 60);
    host.show();
    toolbar.show();
    toolbar.raise();
    QCoreApplication::processEvents();

    QWidget* panel = toolbar.findChild<QWidget*>(QStringLiteral("screenshotSelectionToolbarPanel"));
    require(panel != nullptr, "selection toolbar panel should be findable");
    const QRect panelRect(panel->mapTo(&host, QPoint(0, 0)), panel->size());

    QWidget* panelHit = host.childAt(panelRect.center());
    require(panelHit != nullptr && toolbar.isAncestorOf(panelHit) && panelHit != &toolbar,
            "points over the panel should hit the interactive toolbar content");
    require(commands.interactionCount == 0,
            "hit testing alone must not trigger selection toolbar commands");

    const QPoint belowPanel(panelRect.center().x(), toolbar.y() + toolbar.height() - 2);
    const QPoint leftOfPanel(toolbar.x() + 2, panelRect.center().y());
    const QPoint abovePanel(panelRect.center().x(), toolbar.y() + 2);
    const QPoint cornerMargin(toolbar.x() + 2, toolbar.y() + toolbar.height() - 2);
    for (const QPoint& marginPoint : {belowPanel, leftOfPanel, abovePanel, cornerMargin}) {
        QWidget* hit = host.childAt(marginPoint);
        require(hit == &canvas,
                "idle toolbar margin points must fall through to the underlying canvas");
        require(hit->cursor().shape() == Qt::CrossCursor,
                "toolbar margin hit testing must preserve the canvas cursor");
    }

    sendEnter(panel);
    QWidget* glowHit = host.childAt(QPoint(panelRect.center().x(), panelRect.bottom() + 2));
    require(glowHit == &toolbar,
            "hovering should route the visible glow halo through the toolbar surface");
    QWidget* beyondGlowHit = host.childAt(QPoint(panelRect.center().x(), panelRect.bottom() + 7));
    require(beyondGlowHit == &canvas,
            "margin pixels beyond the glow outset must keep falling through while hovered");
    sendLeave(panel);
    require(host.childAt(QPoint(panelRect.center().x(), panelRect.bottom() + 2)) == &canvas,
            "leaving the toolbar must shrink the input surface back to the panel");
}

void selectionDragCannotActivateToolbarPreview() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(1000, 400);
    QWidget canvas(&host);
    canvas.setGeometry(host.rect());
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(40, 0, 100, 20), false, 0, 0);
    toolbar.moveContentTo(QPoint(144, 0));
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* panel = toolbar.findChild<SelectionToolbarPanel*>();
    require(panel != nullptr, "selection toolbar panel must exist");
    sendEnter(panel);
    require(commands.toolbarHovered, "idle toolbar hover must activate the result preview");
    toolbar.setPointerInteractionEnabled(false);
    require(!commands.toolbarHovered && !panel->pointerHovered(),
            "starting a selection drag must clear the border-hiding toolbar preview");
    const int before = commands.interactionCount;
    sendEnter(panel);
    toolbar.setSelectionState(QRect(40, 0, 200, 60), false, 0, 0);
    toolbar.moveContentTo(QPoint(244, 0));
    QCoreApplication::processEvents();
    require(!commands.toolbarHovered && commands.interactionCount == before,
            "a moving toolbar must not activate hover preview during a selection drag");
    require(host.childAt(panel->mapTo(&host, panel->rect().center())) == &canvas,
            "toolbar content must pass through pointer input while drawing a top-edge selection");
    toolbar.setPointerInteractionEnabled(true);
    sendEnter(panel);
    require(commands.toolbarHovered, "ending a selection drag must restore toolbar hover");
    toolbar.setPointerInteractionEnabled(false);
    toolbar.hide();
    toolbar.resetForNewCapture();
    require(!toolbar.testAttribute(Qt::WA_TransparentForMouseEvents),
            "capture reset must restore the toolbar interaction policy");
}

void smartSelectionToolbarIsClickThroughAcrossCaptureLifecycles() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(640, 360);

    QWidget canvas(&host);
    canvas.setGeometry(host.rect());
    canvas.setCursor(Qt::CrossCursor);

    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(80, 70, 320, 180), false, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::Full);
    toolbar.move(120, 120);
    host.show();
    toolbar.show();
    toolbar.raise();
    QCoreApplication::processEvents();

    require(!toolbar.testAttribute(Qt::WA_TransparentForMouseEvents),
            "full selection toolbar should remain interactive");

    toolbar.setSelectionState(QRect(80, 70, 320, 180), false, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::SizeOnly);
    QCoreApplication::processEvents();

    require(toolbar.testAttribute(Qt::WA_TransparentForMouseEvents),
            "smart-selection toolbar root must be transparent for mouse events");
    for (QWidget* child : toolbar.findChildren<QWidget*>()) {
        require(child->testAttribute(Qt::WA_TransparentForMouseEvents),
                "smart-selection toolbar descendants must be transparent for mouse events");
    }

    const QPoint toolbarCenter = toolbar.pos() + QPoint(toolbar.width() / 2, toolbar.height() / 2);
    QWidget* hitWidget = host.childAt(toolbarCenter);
    require(hitWidget == &canvas,
            "smart-selection toolbar must leave the underlying canvas as the hit target");
    require(hitWidget->cursor().shape() == Qt::CrossCursor,
            "smart-selection hit testing must preserve the canvas crosshair cursor");
    require(commands.interactionCount == 0,
            "smart-selection toolbar must not trigger commands while click-through");

    toolbar.hide();
    toolbar.resetForNewCapture();
    require(!toolbar.testAttribute(Qt::WA_TransparentForMouseEvents),
            "resetting a pooled toolbar must restore its canonical interactive state");

    toolbar.setSelectionState(QRect(80, 70, 320, 180), false, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::SizeOnly);
    toolbar.show();
    toolbar.raise();
    QCoreApplication::processEvents();
    require(toolbar.testAttribute(Qt::WA_TransparentForMouseEvents),
            "a subsequent smart-selection capture must reapply click-through state");
    require(host.childAt(toolbarCenter) == &canvas,
            "a subsequent smart-selection capture must not retain toolbar hit testing");
    require(commands.interactionCount == 0,
            "a subsequent smart-selection capture must not trigger stale toolbar commands");
}

void smartSelectionToolbarShedsNativeWindowForcedByNativeSiblingEmbed() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(640, 360);

    QWidget canvas(&host);
    canvas.setGeometry(host.rect());
    canvas.setCursor(Qt::CrossCursor);

    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(80, 70, 320, 180), false, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::Full);
    toolbar.move(120, 120);
    host.show();
    toolbar.show();
    toolbar.raise();
    QCoreApplication::processEvents();

    // Replicate ScreenshotFloatingToolPaletteWindow::setOwnerWindow(): a native,
    // window-type child is reparented into the overlay. Qt's native-sibling rule
    // (enforceNativeChildren) then force-nativizes every alien sibling of the
    // overlay, including the selection toolbar.
    QWidget palette(nullptr, Qt::Tool | Qt::FramelessWindowHint);
    static_cast<void>(palette.winId());
    palette.setParent(&host, Qt::Tool | Qt::FramelessWindowHint);
    palette.move(10, 300);
    palette.resize(120, 32);
    palette.show();
    QCoreApplication::processEvents();

    require(toolbar.testAttribute(Qt::WA_NativeWindow) || toolbar.internalWinId() != 0,
            "embedding a native window-type sibling should nativize the selection toolbar "
            "(the causal chain this test guards against)");

    // Even after that external nativization, entering the smart-selection
    // click-through phase must release the native window: a native child HWND
    // intercepts OS-level hit testing, which WA_TransparentForMouseEvents cannot
    // redirect, leaving an arrow cursor and freezing the overlay color picker.
    toolbar.setSelectionState(QRect(80, 70, 320, 180), false, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::SizeOnly);
    QCoreApplication::processEvents();

    require(toolbar.testAttribute(Qt::WA_TransparentForMouseEvents),
            "smart-selection toolbar must apply click-through after a native embed");
    require(!toolbar.testAttribute(Qt::WA_NativeWindow),
            "smart-selection toolbar must not stay flagged native while click-through");
    require(toolbar.internalWinId() == 0,
            "smart-selection toolbar must release its native window handle so OS hit "
            "testing falls through to the overlay canvas");
    require(toolbar.isVisible(), "shedding the native surface must keep the toolbar visible");

    const QPoint toolbarCenter = toolbar.pos() + QPoint(toolbar.width() / 2, toolbar.height() / 2);
    require(host.childAt(toolbarCenter) == &canvas,
            "post-embed smart-selection toolbar must leave the canvas as the hit target");
    require(commands.interactionCount == 0,
            "post-embed smart-selection toolbar must not trigger commands");

    // The pooled widget must keep shedding the native surface on later cycles:
    // the palette remains embedded and re-asserts nativization on every attach.
    toolbar.hide();
    toolbar.resetForNewCapture();
    toolbar.setParent(nullptr);
    palette.setParent(nullptr);
    QCoreApplication::processEvents();

    toolbar.setParent(&host, Qt::Widget);
    toolbar.move(120, 120);
    QWidget paletteAgain(&host, Qt::Tool | Qt::FramelessWindowHint);
    static_cast<void>(paletteAgain.winId());
    paletteAgain.show();
    QCoreApplication::processEvents();
    require(toolbar.testAttribute(Qt::WA_NativeWindow) || toolbar.internalWinId() != 0,
            "a pooled re-attach under a native sibling should nativize the toolbar again");

    toolbar.setSelectionState(QRect(80, 70, 320, 180), false, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::SizeOnly);
    toolbar.show();
    toolbar.raise();
    QCoreApplication::processEvents();
    require(toolbar.internalWinId() == 0,
            "a subsequent capture must shed the native surface again before smart selection");
    require(host.childAt(toolbarCenter) == &canvas,
            "a subsequent capture must keep the canvas as the hit target after shedding");
    require(toolbar.isVisible(),
            "shedding the native surface on a later cycle must keep the toolbar visible");
}

void selectionToolbarLabelsFollowApplicationFontFamily() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(640, 360);

    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(80, 120, 320, 180), false, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::Full);
    QCoreApplication::processEvents();

    const QList<QLabel*> labels = toolbar.findChildren<QLabel*>();
    require(!labels.isEmpty(), "selection toolbar should expose its labels for font checks");
    for (const QLabel* label : labels) {
        require(label->font().family() == QApplication::font().family(),
                "selection toolbar labels must follow the application font family");
    }
}

void wheelCursorPreservesArtworkAndHotspotAtEachScale() {
    using snow_shot::presentation::wheelAdjustmentCursor;
    for (const qreal dpr : {1.0, 1.25, 1.5, 1.75, 2.0}) {
        const QCursor cursor = wheelAdjustmentCursor(dpr);
        const QImage image = cursor.pixmap().toImage();
        const QCursor corner = snowCanvasCornerRadiusCursor(dpr);
        require(cursor.shape() == Qt::BitmapCursor && cursor.hotSpot() == corner.hotSpot() &&
                    image.devicePixelRatio() == dpr && image.size() == QSize(32, 32) * dpr,
                "wheel cursor must preserve its logical size and pointer tip across scales");
        const QRect pointer(QPoint(), QSize(16, 16) * dpr);
        require(image.copy(pointer) == corner.pixmap().toImage().copy(pointer),
                "wheel and corner adjustments must share the pointer artwork");
        const auto sample = [&](qreal x, qreal y) {
            return image.pixelColor(qFloor(x * dpr), qFloor(y * dpr));
        };
        // At 1x the rounded tread ends partially cover the adjacent wheel pixels.
        const auto wheel = sample(21, 20.5);
        const auto tread = sample(23, 20.5);
        require(sample(23, 13).alpha() > 200 && sample(23, 28).alpha() > 200 &&
                    wheel.alpha() > 200 && tread.value() > wheel.value() + 80 &&
                    sample(31, 31).alpha() == 0,
                "the wheel must have light tread, two direction marks and a transparent surround");
        require(cursor == wheelAdjustmentCursor(dpr),
                "wheel controls on the same display must reuse the cursor");
    }

    QWidget control;
    snow_shot::presentation::installWheelAdjustmentCursor(&control);
    const qreal dpr = control.devicePixelRatioF();
    control.setCursor(wheelAdjustmentCursor(dpr + 1));
    QEvent scaleChanged(QEvent::DevicePixelRatioChange);
    QApplication::sendEvent(&control, &scaleChanged);
    require(control.cursor() == wheelAdjustmentCursor(dpr),
            "the cursor must refresh when a control changes displays");
    control.setEnabled(false);
    require(control.cursor().shape() == Qt::ArrowCursor,
            "disabling a control must release its wheel cursor");
    control.setCursor(Qt::ForbiddenCursor);
    QApplication::sendEvent(&control, &scaleChanged);
    require(control.cursor().shape() == Qt::ForbiddenCursor,
            "changing displays must preserve a control's own disabled cursor");
    control.setEnabled(true);
    require(control.cursor() == wheelAdjustmentCursor(dpr),
            "enabling a control must restore the cursor for its current display");
}

void selectionToolbarCursorsFollowEditAvailability() {
    using Mode = ScreenshotSelectionToolbarWidget::DisplayMode;
    NoOpSelectionToolbarCommands commands;
    ScreenshotSelectionToolbarWidget toolbar(commands);
    const QRect selection(80, 70, 317, 181);
    toolbar.setSelectionState(selection, false, 0, 0);
    const auto field = [&](const char* name) -> QLabel* {
        for (QLabel* label : toolbar.findChildren<QLabel*>()) {
            if (label->accessibleName() == QLatin1String(name)) {
                return label;
            }
        }
        require(false, "selection toolbar field missing");
        return nullptr;
    };
    auto* x = field("X coordinate");
    auto* y = field("Y coordinate");
    auto* width = field("Width");
    auto* height = field("Height");
    auto* radius = field("Corner radius");
    auto* shadow = field("Shadow width");
    auto* lock = field("Lock selection aspect ratio");
    const QList<QLabel*> fields{x, y, width, height, radius, shadow};
    const auto wheel = snow_shot::presentation::wheelAdjustmentCursor(toolbar.devicePixelRatioF());
    const auto press = [](QWidget* target) {
        const QPoint local = target->rect().center();
        QMouseEvent event(QEvent::MouseButtonPress, local, target->mapToGlobal(local),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &event);
    };
    const auto checkState = [&](const QList<QLabel*>& adjustable) {
        for (auto* label : fields) {
            const bool editable = adjustable.contains(label);
            require(label->cursor() == (editable ? wheel : QCursor(Qt::ArrowCursor)),
                    "each field must advertise only available wheel adjustments");
            const int before = commands.interactionCount;
            const QPoint local = label->rect().center();
            QWheelEvent event(local, label->mapToGlobal(local), {}, QPoint(0, 120), Qt::NoButton,
                              Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(label, &event);
            require(commands.interactionCount == before + (editable ? 1 : 0),
                    "a field must dispatch one command exactly when its wheel cursor is shown");
        }
        const bool resizable = adjustable.contains(width);
        require(lock->cursor().shape() == (resizable ? Qt::PointingHandCursor : Qt::ArrowCursor),
                "only resizable selections must advertise the aspect ratio lock");
        const int toggles = commands.lockToggleCount;
        press(lock);
        require(commands.lockToggleCount == toggles + (resizable ? 1 : 0) &&
                    commands.resizeModalCount == 0,
                "a lock press must respect resize capability and never open the resize dialog");
    };

    checkState(fields);
    toolbar.setCornerRadiusApplicable(false);
    checkState({x, y, width, height, shadow});
    toolbar.setCornerRadiusApplicable(true);
    toolbar.setPointerInteractionEnabled(false);
    checkState({});
    toolbar.setPointerInteractionEnabled(true);
    checkState(fields);
    toolbar.setEnabled(false);
    checkState({});
    toolbar.setEnabled(true);
    checkState(fields);
    toolbar.setSelectionEditCapabilities(true, false);
    checkState({x, y, radius, shadow});
    QEvent scaleChanged(QEvent::DevicePixelRatioChange);
    QApplication::sendEvent(width, &scaleChanged);
    x->setCursor(snow_shot::presentation::wheelAdjustmentCursor(x->devicePixelRatioF() + 1));
    QApplication::sendEvent(x, &scaleChanged);
    checkState({x, y, radius, shadow});
    toolbar.setSelectionEditCapabilities(false, false);
    checkState({});
    press(width);
    require(commands.resizeModalCount == 0,
            "a read-only selection must not open the resize dialog");

    struct CursorChanges final : QObject {
        int count = 0;
        bool eventFilter(QObject*, QEvent* event) override {
            if (event->type() == QEvent::CursorChange) {
                ++count;
            }
            return false;
        }
    } changes;
    for (auto* label : fields) {
        label->installEventFilter(&changes);
    }
    lock->installEventFilter(&changes);
    toolbar.setSelectionState(selection, false, 0, 0, Mode::SizeOnly);
    toolbar.setSelectionEditCapabilities(true, true);
    require(changes.count == 0, "unchanged read-only cursors must not receive cursor changes");
    checkState({});
    toolbar.setSelectionState(selection, false, 0, 0, Mode::Full);
    checkState(fields);
    press(width);
    require(commands.resizeModalCount == 1, "editing must restore the resize dialog");
}

void selectionToolbarUsesCanvasUnitsForEditingAndSmartSelection() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    using Mode = ScreenshotSelectionToolbarWidget::DisplayMode;
    const QRect selection(80, 70, 317, 181);
    toolbar.setSelectionState(selection, false, 10, 5, Mode::SizeOnly, true);

    const auto labels = toolbar.findChildren<QLabel*>();
    const auto field = [&](const char* name) -> QLabel* {
        for (QLabel* label : labels) {
            if (label->accessibleName() == QString::fromLatin1(name)) {
                return label;
            }
        }
        require(false, "selection toolbar field missing");
        return nullptr;
    };
    QLabel* width = field("Width");
    QLabel* height = field("Height");
    const auto checkUnits = [&](int logicalPixels, int pixels) {
        int logicalPixelLabels = 0;
        int pixelLabels = 0;
        for (QLabel* label : labels) {
            if (label->text() == QStringLiteral("dp")) {
                ++logicalPixelLabels;
                require(label->toolTip() == QStringLiteral("Logical pixels") &&
                            label->accessibleName() == QStringLiteral("Logical pixels"),
                        "logical pixel units need descriptive accessibility text");
            } else if (label->text() == QStringLiteral("px")) {
                ++pixelLabels;
                require(label->toolTip() == QStringLiteral("Pixels") &&
                            label->accessibleName() == QStringLiteral("Pixels"),
                        "pixel units need descriptive accessibility text");
            }
        }
        require(logicalPixelLabels == logicalPixels && pixelLabels == pixels,
                "incorrect toolbar unit system");
    };
    require(width->text() == QStringLiteral("317") && height->text() == QStringLiteral("181"),
            "initial smart selection must show canvas dimensions");
    checkUnits(4, 0);
    toolbar.setSelectionState(selection, false, 10, 5, Mode::Full, true);
    require(width->text() == QStringLiteral("317") && height->text() == QStringLiteral("181") &&
                field("X coordinate")->text() == QStringLiteral("80") &&
                field("Corner radius")->text() == QStringLiteral("10") &&
                field("Shadow width")->text() == QStringLiteral("5"),
            "editable values must match the canvas and resize dialog units");
    checkUnits(4, 0);

    const QPointF local(width->rect().center());
    QWheelEvent wheel(local, width->mapToGlobal(local.toPoint()), QPoint(), QPoint(0, 120),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(width, &wheel);
    require(commands.lastAdjustment == std::vector<int>({0, 0, 1, 0}),
            "width wheel must request one displayed canvas unit");
    toolbar.setSelectionState(QRect(80, 70, 318, 181), false, 10, 5, Mode::Full, true);
    require(width->text() == QStringLiteral("318"),
            "one canvas-unit edit must advance the editable readout by one");

    toolbar.setSelectionState(selection, false, 10, 5, Mode::Full, true);
    toolbar.setSelectionState(selection, false, 10, 5, Mode::SizeOnly, true);
    require(width->text() == QStringLiteral("317") && height->text() == QStringLiteral("181"),
            "smart selection must show the same dimensions as manual selection");
    checkUnits(4, 0);
    commands.lastAdjustment.clear();
    QApplication::sendEvent(width, &wheel);
    require(commands.lastAdjustment.empty(), "smart selection must not dispatch canvas edits");
    toolbar.setSelectionState(selection, false, 10, 5, Mode::Full, true);
    require(width->text() == QStringLiteral("317"), "editing must restore canvas dimensions");
    checkUnits(4, 0);

    PixelUnitTranslator translator;
    require(QApplication::installTranslator(&translator), "pixel-unit translator unavailable");
    QCoreApplication::processEvents();
    for (QLabel* label : labels) {
        if (label->text() == QStringLiteral("dp")) {
            require(label->toolTip() == QStringLiteral("translated-unit") &&
                        label->accessibleName() == QStringLiteral("translated-unit"),
                    "unit descriptions must follow language changes");
        }
    }
    toolbar.setSelectionState(selection, false, 10, 5, Mode::SizeOnly, true);
    for (QLabel* label : labels) {
        if (label->text() == QStringLiteral("dp")) {
            require(label->accessibleName() == QStringLiteral("translated-unit"),
                    "smart-selection unit descriptions must follow language changes");
        }
    }
    QApplication::removeTranslator(&translator);
    QCoreApplication::processEvents();

    // Converted labels must never change geometry-edit commands or effect units.
    const ScreenshotSelectionDisplayValues logicalValues{
        QPointF(64, 56), QSizeF(253.6, 144.8), ScreenshotSelectionDisplayUnit::LogicalPixels,
        false};
    toolbar.setSelectionState(selection, false, 10, 5, Mode::Full, false, logicalValues);
    require(width->text() == QStringLiteral("254") && height->text() == QStringLiteral("145") &&
                field("X coordinate")->text() == QStringLiteral("64") &&
                field("Corner radius")->text() == QStringLiteral("10") &&
                field("Shadow width")->text() == QStringLiteral("5"),
            "unit toggles must update position and size while retaining effect values");
    const QSize stableSize = toolbar.contentSizeHint();
    auto fractionalChange = logicalValues;
    fractionalChange.position = QPointF(64.2, 56.3);
    fractionalChange.size = QSizeF(254.2, 145.1);
    toolbar.setSelectionState(selection, false, 10, 5, Mode::Full, false, fractionalChange);
    require(width->text() == QStringLiteral("254") && height->text() == QStringLiteral("145") &&
                field("X coordinate")->text() == QStringLiteral("64") &&
                toolbar.contentSizeHint() == stableSize,
            "fractional changes within the same rounded pixel must keep labels and layout stable");
    checkUnits(2, 2);
    int dpLabels = 0;
    for (auto* label : labels)
        dpLabels += label->text() == QStringLiteral("dp") ? 1 : 0;
    require(dpLabels == 2, "logical Windows mode must label only coordinates and dimensions as dp");
    commands.lastAdjustment.clear();
    QApplication::sendEvent(width, &wheel);
    require(commands.lastAdjustment == std::vector<int>({0, 0, 1, 0}),
            "logical unit display must retain one native geometry unit per wheel step");
    const ScreenshotSelectionDisplayValues physicalValues{
        QPointF(160, 140), QSizeF(634, 362), ScreenshotSelectionDisplayUnit::PhysicalPixels, true};
    toolbar.setSelectionState(selection, false, 10, 5, Mode::Full, true, physicalValues);
    require(width->text() == QStringLiteral("634") &&
                field("Corner radius")->text() == QStringLiteral("10"),
            "physical macOS readout must not scale editable effect values");
    checkUnits(2, 2);

    // A point-backed 1x display still uses points, even when values coincide.
    toolbar.setSelectionState(selection, false, 10, 5, Mode::Full, true);
    checkUnits(4, 0);
    toolbar.setSelectionState(selection, false, 10, 5, Mode::SizeOnly, false);
    checkUnits(0, 4);
    toolbar.setSelectionState(selection, false, 10, 5, Mode::Full);
    require(width->text() == QStringLiteral("317"), "pixel canvases must retain their dimensions");
    checkUnits(0, 4);
    toolbar.resetForNewCapture();
    checkUnits(0, 4);
}

void smartSelectionDefersHiddenFieldsUntilEditing() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    using Mode = ScreenshotSelectionToolbarWidget::DisplayMode;
    using Preset = ScreenshotSelectionAspectRatioPreset;
    const QRect initial(80, 70, 317, 181);
    toolbar.setSelectionState(initial, false, 4, 2);
    const auto field = [&](const char* name) -> QLabel* {
        for (QLabel* label : toolbar.findChildren<QLabel*>()) {
            if (label->accessibleName() == QString::fromLatin1(name)) {
                return label;
            }
        }
        require(false, "selection toolbar field missing");
        return nullptr;
    };
    const auto* x = field("X coordinate");
    const auto* y = field("Y coordinate");
    const auto* radius = field("Corner radius");
    const auto* shadow = field("Shadow width");
    toolbar.setSelectionState(initial, false, 4, 2, Mode::SizeOnly);
    const QSize sizeOnlySize = toolbar.contentSizeHint();
    const auto* select = toolbar.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("screenshotSelectionAspectRatioSelect"));
    require(select != nullptr, "selection toolbar must expose its ratio selector");
    for (int index = 0; index < 100; ++index) {
        toolbar.setSelectionState(QRect(10000 + index, -10000 - index, 317, 181), true, 12, 8,
                                  Mode::SizeOnly, false, std::nullopt, Preset::Square);
        require(toolbar.contentSizeHint() == sizeOnlySize,
                "smart-selection positions and hidden effects must not change the size readout");
    }
    require(x->text() == QStringLiteral("80") && y->text() == QStringLiteral("70") &&
                radius->text() == QStringLiteral("4") && shadow->text() == QStringLiteral("2") &&
                select->currentValue() == QStringLiteral("free"),
            "smart-selection frames must defer hidden field and ratio presentation");
    const QRect latest(10099, -10099, 1024, 576);
    toolbar.setSelectionState(latest, true, 12, 8, Mode::SizeOnly, false, std::nullopt,
                              Preset::Square);
    require(field("Width")->text() == QStringLiteral("1024") &&
                field("Height")->text() == QStringLiteral("576"),
            "smart-selection dimensions must continue to update immediately");
    toolbar.setSelectionState(latest, true, 12, 8, Mode::Full, false, std::nullopt, Preset::Square);
    require(x->text() == QStringLiteral("10099") && y->text() == QStringLiteral("-10099") &&
                radius->text() == QStringLiteral("12") && shadow->text() == QStringLiteral("8") &&
                select->currentValue() == QStringLiteral("1:1"),
            "entering editing must present the latest deferred values and ratio");
    require(commands.selectedPresets.empty(),
            "revealing a deferred ratio must not dispatch a selection edit");
}

adqt::widgets::AdSelect* ratioSelect(ScreenshotSelectionToolbarWidget& toolbar) {
    auto* select = toolbar.findChild<adqt::widgets::AdSelect*>(
        QStringLiteral("screenshotSelectionAspectRatioSelect"));
    require(select != nullptr, "selection toolbar must expose the aspect-ratio Select");
    return select;
}

QModelIndex optionIndex(adqt::widgets::AdSelect* select, const QString& value) {
    auto* model = select->view()->model();
    for (int row = 0; row < model->rowCount(); ++row) {
        const QModelIndex index = model->index(row, 0);
        if (index.data(adqt::widgets::AdSelect::DefaultValueRole) == value) {
            return index;
        }
    }
    return {};
}

void waitForFixtureCondition(const std::function<bool()>& ready, const char* message) {
    if (!ready()) {
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(QAbstractEventDispatcher::instance(),
                         &QAbstractEventDispatcher::aboutToBlock, &loop, [&] {
                             if (ready())
                                 loop.quit();
                         });
        timeout.start(5000);
        loop.exec();
    }
    require(ready(), message);
}

void prepareRatioPointerFixture(QWidget& host, adqt::widgets::AdSelect* select,
                                NoOpSelectionToolbarCommands& commands) {
    host.raise();
    host.activateWindow();
    waitForFixtureCondition(
        [select] {
            QWidget* hit = QApplication::widgetAt(select->mapToGlobal(select->rect().center()));
            return hit && hit->window() == select->window() &&
                   (hit == select || select->isAncestorOf(hit));
        },
        "the ratio trigger must own its hit target before synthetic pointer input");
    // Showing a native host can deliver real Enter events. Start the controlled pointer sequence
    // after exposure, with no popup session inherited from the desktop pointer's position.
    sendLeave(select);
    select->hidePopup();
    commands.popupVisibility.clear();
}

void requireSmoothSliderCapsule(adqt::widgets::AdPopover* popup) {
    QWidget* surface = popup->surfaceWidget();
    QWidget* editor = popup->contentWidget();
    auto* body = surface->findChild<QWidget*>(QStringLiteral("adpopover-popup"));
    require(body != nullptr, "the slider popover must have a content host");
    const QRegion contentMask = body->mask();
    const QPoint origin = editor->mapTo(surface, QPoint());
    for (const qreal dpr : {1.0, 1.25, 1.5, 2.0}) {
        const QImage actual = renderWidget(surface, QWidget::DrawChildren, dpr);
        body->clearMask();
        const QImage unclipped = renderWidget(surface, QWidget::DrawChildren, dpr);
        body->setMask(contentMask);
        require(actual == unclipped, "the content mask must preserve the antialiased capsule edge");

        const QColor fill = actual.pixelColor((origin + QPoint(editor->width() / 2, 2)) * dpr);
        require(fill.alpha() > 0 && fill.alpha() < 255 && fill.lightness() < 128,
                "the popup surface must preserve the slider's translucent dark background");
        const QPoint corner = origin * dpr;
        require(actual.pixelColor(corner).alpha() < fill.alpha() / 4,
                "the slider capsule must leave the outer corner clear");
        bool hasPartialCoverage = false;
        for (int y = corner.y(); y < corner.y() + qRound(editor->height() / 2.0 * dpr); ++y) {
            // The left padding is free of slider and icon pixels.
            for (int x = corner.x(); x < corner.x() + qRound(12 * dpr); ++x) {
                const int alpha = qAlpha(actual.pixel(x, y));
                hasPartialCoverage |= alpha > fill.alpha() / 4 && alpha < fill.alpha() * 3 / 4;
            }
        }
        require(hasPartialCoverage, "the rounded edge must contain partially covered pixels");
    }
}

void selectionEffectSliderPopoversFollowTheirControls() {
    using adqt::widgets::AdPopover;
    using adqt::widgets::AdSlider;
    using namespace snow_shot::presentation;
    NoOpSelectionToolbarCommands commands;
    QWidget host(nullptr, Qt::FramelessWindowHint);
    host.move(QApplication::primaryScreen()->availableGeometry().topLeft());
    host.resize(640, 300);
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    const QRect selection(50, 50, 320, 180);
    toolbar.prewarm();
    toolbar.setSelectionState(selection, false, 12, 7);
    toolbar.moveContentTo(QPoint(24, 120));
    const auto field = [&](const char* name) -> QLabel* {
        for (QLabel* label : toolbar.findChildren<QLabel*>()) {
            if (label->accessibleName() == QLatin1String(name))
                return label;
        }
        return nullptr;
    };
    auto* radius = field("Corner radius");
    auto* width = field("Shadow width");
    require(radius && width && !radius->findChild<AdPopover*>() && !width->findChild<AdPopover*>(),
            "prewarming and setting the selection must leave both effect popovers unallocated");
    toolbar.setSelectionEditCapabilities(false, false);
    toolbar.setCornerRadiusApplicable(false);
    host.show();
    host.raise();
    toolbar.show();
    QCoreApplication::processEvents();
    const auto click = [](QWidget* widget) {
        const QPoint local = widget->rect().center();
        const QPoint global = widget->mapToGlobal(local);
        QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton,
                          Qt::NoModifier);
        QApplication::sendEvent(widget, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier);
        QApplication::sendEvent(widget, &release);
    };
    toolbar.setSelectionEditCapabilities(true, true);
    sendEnter(radius);
    click(radius);
    require(!radius->findChild<AdPopover*>(), "a custom region must not create a radius slider");
    toolbar.setCornerRadiusApplicable(true);
    sendEnter(radius);
    QPointer<AdPopover> radiusPopup = radius->findChild<AdPopover*>();
    require(radiusPopup && radiusPopup->isVisible() && !width->findChild<AdPopover*>(),
            "hovering the radius must create only its own popover");
    const auto checkEditor = [&](AdPopover* popup, QLabel* trigger, int value, int maximum) {
        auto* editor = popup->contentWidget();
        auto* slider = editor ? editor->findChild<AdSlider*>() : nullptr;
        adqt::widgets::AdTooltip tip;
        tip.setAnchorWidget(slider);
        require(!tip.arrowVisible(),
                "the effect slider inherits the selection toolbar's arrowless tooltip");
        require(slider && slider->value() == value && slider->minimum() == 0 &&
                    slider->maximum() == maximum && slider->singleStep() == 1 &&
                    slider->accessibleName() == trigger->accessibleName(),
                "the slider must reflect the field's name, current value and integer limits");
        require(editor->size() == QSize(152, 32) && slider->size() == QSize(96, 24) &&
                    !popup->arrowVisible() && popup->placement() == AdPopover::Placement::Top &&
                    editor->mapToGlobal(editor->rect().bottomLeft()).y() <
                        trigger->mapToGlobal(QPoint()).y(),
                "the click-through slider capsule must open above the triggering field");
        requireSmoothSliderCapsule(popup);
        require(
            toolbar.containsInteractiveGlobalPoint(slider->mapToGlobal(slider->rect().center())) &&
                commands.toolbarHovered && !commands.popupVisibility.empty() &&
                commands.popupVisibility.back(),
            "the popover must count as toolbar input and retain the selection preview");
        return slider;
    };
    QPointer<AdSlider> radiusSlider =
        checkEditor(radiusPopup, radius, 12, kScreenshotSelectionCornerRadiusMax);
    const auto* radiusEditor = dynamic_cast<snow_shot::presentation::components::OverlaySlider*>(
        radiusPopup->contentWidget());
    const auto expectedIcon = snow_shot::presentation::icons::renderTintedIconPixmap(
        adqt::icons::antd::outlined::RadiusSetting(), QSize(18, 18),
        radiusPopup->contentWidget()->devicePixelRatioF(), Qt::white);
    require(radiusEditor && !expectedIcon.isNull() &&
                radiusEditor->iconLabel()->pixmap().toImage() == expectedIcon.toImage(),
            "the corner radius popover uses the Ant Design RadiusSetting icon");
    const auto wheel = [](QWidget* widget, const QPoint& pixels, const QPoint& angle) {
        const QPoint local = widget->rect().center();
        QWheelEvent event(local, widget->mapToGlobal(local), pixels, angle, Qt::NoButton,
                          Qt::NoModifier, Qt::ScrollUpdate, false);
        QApplication::sendEvent(widget, &event);
        require(event.isAccepted(), "the effect slider must consume vertical wheel input");
    };
    const auto radiusFeedback =
        QObject::connect(radiusSlider, &AdSlider::valueChanged, &toolbar, [&](double value) {
            toolbar.setSelectionState(selection, false, qRound(value), 7);
        });
    const int initialLabelWidth = radius->width();
    const QPoint trackOrigin = radiusSlider->mapToGlobal(QPoint());
    const QPoint trackCenter = radiusSlider->rect().center();
    const QPoint pressed = radiusSlider->mapToGlobal(trackCenter);
    QMouseEvent press(QEvent::MouseButtonPress, trackCenter, pressed, Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(radiusSlider, &press);
    const int pressedRadius = qRound(radiusSlider->value());
    require(radiusSlider->sliderDown() &&
                commands.radiusEdits == std::vector<int>({pressedRadius}) &&
                radius->width() > initialLabelWidth && commands.widthEdits.empty(),
            "pressing the track must apply the new radius and widen its label during the drag");
    radiusPopup->refreshPopupLayout();
    require(radiusSlider->mapToGlobal(QPoint()) == trackOrigin,
            "the slider track must stay in place when its trigger grows during a drag");
    const QPoint moved = pressed + QPoint(1, 0);
    QMouseEvent move(QEvent::MouseMove, radiusSlider->mapFromGlobal(moved), moved, Qt::NoButton,
                     Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(radiusSlider, &move);
    require(commands.radiusEdits.size() == 2 && commands.radiusEdits.back() > pressedRadius,
            "dragging right after the label grows must continue to increase the radius");
    QMouseEvent release(QEvent::MouseButtonRelease, radiusSlider->mapFromGlobal(moved), moved,
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(radiusSlider, &release);
    QObject::disconnect(radiusFeedback);
    require(!radiusSlider->sliderDown() && radiusSlider->mapToGlobal(QPoint()) != trackOrigin,
            "releasing the slider must align the popup with the resized trigger again");
    wheel(radiusSlider, QPoint(), QPoint(0, -120));
    toolbar.setSelectionState(selection, false, 25, 4);
    require(radiusSlider->value() == 25 && commands.radiusEdits.size() == 2,
            "external selection updates must move the thumb without sending another edit");
    click(width);
    QPointer<AdPopover> widthPopup = width->findChild<AdPopover*>();
    require(widthPopup && widthPopup->isVisible() && !radiusPopup->isVisible() &&
                commands.resizeModalCount == 0,
            "clicking width must switch directly from the radius popover to the width popover");
    QPointer<AdSlider> widthSlider =
        checkEditor(widthPopup, width, 4, kScreenshotSelectionShadowWidthMax);
    wheel(widthSlider, QPoint(0, 5), QPoint());
    require(commands.effectWheelEdits == std::vector<QPoint>({QPoint(-1, 0), QPoint(0, 1)}) &&
                commands.widthEdits.empty(),
            "angle and pixel wheel input must adjust only the effect under the pointer");
    widthSlider->setValue(31);
    require(commands.widthEdits == std::vector<int>({31}) && commands.radiusEdits.size() == 2,
            "the width slider must dispatch only the effect width");
    toolbar.setBorderType(ScreenshotSelectionBorderType::Border);
    toolbar.setSelectionState(selection, false, 25, 6);
    require(widthSlider->accessibleName() == QStringLiteral("Border width") &&
                widthPopup->surfaceWidget()->accessibleName() == widthSlider->accessibleName() &&
                widthSlider->value() == 6 && commands.widthEdits.size() == 1,
            "the open width slider must follow the active border type and its stored width");
    toolbar.setPointerInteractionEnabled(false);
    require(!widthPopup->isVisible() && !commands.toolbarHovered &&
                !commands.popupVisibility.back(),
            "a selection drag must immediately dismiss its width popover and release input");
    toolbar.setPointerInteractionEnabled(true);
    toolbar.setSelectionEditCapabilities(false, false);
    click(radius);
    require(!radiusPopup->isVisible(), "read-only selections must not open effect sliders");
    toolbar.setSelectionEditCapabilities(true, true);
    toolbar.moveContentTo(QPoint(24, 0));
    click(radius);
    require(radiusPopup->isVisible() && radiusPopup->contentWidget()->mapToGlobal(QPoint()).y() >
                                            radius->mapToGlobal(radius->rect().bottomLeft()).y(),
            "the popover must flip below its field when there is no room above the toolbar");
    const QPoint thumb = radiusSlider->rect().center();
    QMouseEvent drag(QEvent::MouseButtonPress, thumb, radiusSlider->mapToGlobal(thumb),
                     Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(radiusSlider, &drag);
    require(radiusSlider->sliderDown(), "the radius slider must accept a drag");
    QEvent ungrab(QEvent::UngrabMouse);
    QApplication::sendEvent(radiusSlider, &ungrab);
    require(!radiusSlider->sliderDown() && !radiusPopup->anchorGlobalRect(),
            "losing the mouse grab must end the drag and release the track");
    QApplication::sendEvent(radiusSlider, &drag);
    require(radiusSlider->sliderDown(), "the slider must accept a new drag after losing its grab");
    toolbar.setCornerRadiusApplicable(false);
    require(!radiusPopup->isVisible() && !radiusSlider->sliderDown() &&
                !radiusPopup->anchorGlobalRect(),
            "changing to a custom region must dismiss the radius popover and release its track");
    toolbar.setCornerRadiusApplicable(true);
    click(width);

    const auto editsBeforeTeardown = commands.widthEdits;
    QMetaObject::invokeMethod(
        widthSlider, [widthSlider] { widthSlider->setValue(20); }, Qt::QueuedConnection);
    toolbar.releaseCapturePopups();
    require(!radiusPopup && !widthPopup && !commands.popupVisibility.back(),
            "capture teardown must retire both popovers and release screenshot input");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!radiusSlider && !widthSlider && commands.widthEdits == editsBeforeTeardown,
            "capture teardown must destroy both sliders and discard queued edits");
    toolbar.resetForNewCapture();
    toolbar.setSelectionState(selection, false, 3, 0);
    click(radius);
    radiusPopup = radius->findChild<AdPopover*>();
    require(radiusPopup && radiusPopup->contentWidget()->findChild<AdSlider*>()->value() == 3 &&
                !width->findChild<AdPopover*>(),
            "the next capture must lazily open a fresh slider at its own value");
}

void prepareRatioKeyboardFixture(QWidget& host, adqt::widgets::AdSelect* select,
                                 bool useInWindowPopup = true) {
    if (useInWindowPopup && QApplication::platformName() == QStringLiteral("offscreen")) {
        // The unit case exercises Qt focus ownership inside one active window. The native full
        // host retains QtTool popups and separately verifies window-manager focus restoration.
        select->setPopupLayerMode(adqt::widgets::AdSelect::PopupLayerMode::InWindow);
    }
    host.activateWindow();
    host.setFocus();
    waitForFixtureCondition(
        [&host] { return host.isActiveWindow() && QApplication::focusWidget() == &host; },
        "the screenshot host must own keyboard focus before opening its ratio popup");
}

void aspectRatioPopupFollowsPointerHover() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(800, 400);
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(50, 50, 320, 180), false, 0, 0);
    toolbar.move(100, 40);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);
    prepareRatioPointerFixture(host, select, commands);

    sendEnter(select);
    require(select->popupVisible() && commands.popupVisibility == std::vector<bool>({true}) &&
                commands.selectedPresets.empty(),
            "hovering the ratio Select must open its popup without changing the selection");
    const QPointF triggerPosition(select->lineEdit()->rect().center());
    QMouseEvent triggerPress(QEvent::MouseButtonPress, triggerPosition, triggerPosition,
                             select->lineEdit()->mapToGlobal(triggerPosition.toPoint()),
                             Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(select->lineEdit(), &triggerPress);
    require(select->popupVisible(), "clicking a hovered ratio trigger must keep its popup open");
    QWidget* popup = select->view()->window();
    sendLeave(select);
    sendEnter(popup);
    QEventLoop transition;
    QTimer::singleShot(200, &transition, &QEventLoop::quit);
    transition.exec();
    require(select->popupVisible(),
            "the ratio popup must stay open while the pointer moves from its trigger to options");

    sendLeave(popup);
    QEventLoop dismissal;
    QTimer::singleShot(200, &dismissal, &QEventLoop::quit);
    dismissal.exec();
    require(!select->popupVisible() &&
                commands.popupVisibility == std::vector<bool>({true, false}) &&
                commands.selectedPresets.empty(),
            "leaving the ratio trigger and popup must dismiss without selecting an option");

    toolbar.setSelectionEditCapabilities(false, false);
    sendEnter(select);
    require(!select->popupVisible(), "a disabled ratio Select must not open on hover");
}

void aspectRatioPopupRecoversFromHoverMovement() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(800, 400);
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(50, 50, 320, 180), false, 0, 0);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);
    prepareRatioPointerFixture(host, select, commands);
    const auto hover = [](QWidget* receiver, QEvent::Type type, const QPoint& point) {
        QHoverEvent event(type, point, receiver->mapToGlobal(point), QPointF(-1, -1),
                          Qt::NoModifier);
        QApplication::sendEvent(receiver, &event);
    };
    const auto advanceDismissal = [] {
        QEventLoop loop;
        QTimer::singleShot(200, &loop, &QEventLoop::quit);
        loop.exec();
    };
    for (QWidget* trigger :
         {static_cast<QWidget*>(select), static_cast<QWidget*>(select->lineEdit())}) {
        hover(trigger, QEvent::HoverMove, QPoint(-1, -1));
        require(!select->popupVisible(), "hover outside the ratio trigger must not open its popup");
        hover(trigger, QEvent::HoverMove, trigger->rect().center());
        require(select->popupVisible(),
                "hover movement without Enter must open the ratio popup immediately");
        const auto transitions = commands.popupVisibility;
        hover(trigger, QEvent::HoverEnter, trigger->rect().center());
        hover(trigger, QEvent::HoverMove, trigger->rect().center());
        require(commands.popupVisibility == transitions,
                "continued ratio hover must preserve the existing popup session");
        QWidget* popup = select->view()->window();
        QEvent leave(QEvent::HoverLeave);
        QApplication::sendEvent(select, &leave);
        hover(popup, QEvent::HoverMove, popup->rect().center());
        advanceDismissal();
        require(select->popupVisible(),
                "hover movement into ratio options must cancel pending dismissal");
        QApplication::sendEvent(popup, &leave);
        advanceDismissal();
        require(!select->popupVisible() && commands.selectedPresets.empty(),
                "leaving ratio options must dismiss without changing the selection");
    }
    toolbar.setSelectionEditCapabilities(false, false);
    hover(select, QEvent::HoverMove, select->rect().center());
    require(!select->popupVisible(), "disabled ratio input must ignore hover movement");
}

void aspectRatioTriggerInputStaysWithSelect() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(800, 400);
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(50, 50, 320, 180), false, 0, 0);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);
    prepareRatioPointerFixture(host, select, commands);
    const auto click = [](QWidget* trigger) {
        const QPointF position(trigger->rect().center());
        const QPointF globalPosition(trigger->mapToGlobal(position.toPoint()));
        QMouseEvent press(QEvent::MouseButtonPress, position, position, globalPosition,
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(trigger, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, position, position, globalPosition,
                            Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(trigger, &release);
    };
    for (QWidget* trigger :
         {static_cast<QWidget*>(select), static_cast<QWidget*>(select->lineEdit())}) {
        sendEnter(select);
        click(trigger);
        require(select->popupVisible() && commands.resizeModalCount == 0,
                "clicking either hovered ratio trigger must retain the popup");
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(select->view(), &escape);
        require(!select->popupVisible(), "Escape must dismiss the hovered ratio popup");
        click(trigger);
        require(select->popupVisible() && commands.resizeModalCount == 0,
                "clicking either ratio trigger after Escape must reopen the dropdown");
        select->view()->setCurrentIndex(optionIndex(select, QStringLiteral("16:9")));
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(select->view(), &enter);
        require(!select->popupVisible(), "confirming a ratio must dismiss the popup");
        click(trigger);
        require(select->popupVisible() && commands.resizeModalCount == 0,
                "clicking either ratio trigger after selection must reopen the dropdown");
        toolbar.setSelectionEditCapabilities(false, false);
        require(!select->popupVisible() && commands.resizeModalCount == 0,
                "disabling ratio input must dismiss its popup without opening a resize modal");
        toolbar.setSelectionEditCapabilities(true, true);
    }
}

void selectionQuickSetRefreshReleasesPreviousOptionsModel() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(50, 50, 320, 180), false, 0, 0);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);
    for (int opening = 0; opening < 20; ++opening) {
        QPointer<QAbstractItemModel> previousModel(select->model());
        select->showPopup();
        select->hidePopup();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        require(previousModel.isNull(),
                "each popup refresh must release its previous options model");
        require(select->model() != nullptr && select->currentValue() == QStringLiteral("free"),
                "releasing stale models must preserve the active ratio");
    }
}

void selectionQuickSetsApplyFullParamsAndRefreshOnOpen() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(800, 400);
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(50, 50, 320, 180), true, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::Full, false,
                              std::nullopt, ScreenshotSelectionAspectRatioPreset::Landscape16x9);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);

    ScreenshotSelectionParams previous;
    previous.selection = QRect(8, 12, 140, 90);
    previous.region = QRegion(previous.selection).subtracted(QRect(20, 30, 15, 15));
    previous.radius = 5;
    previous.shadowWidth = 7;
    previous.lockAspectRatio = true;
    previous.lockDragAspectRatio = true;
    ScreenshotSelectionParams saved;
    saved.selection = QRect(20, 30, 640, 360);
    saved.radius = 10;
    saved.shadowWidth = 4;
    saved.shadowColor = QColor(12, 34, 56);
    saved.lockAspectRatio = true;
    saved.lockDragAspectRatio = true;
    commands.quickSets.previous = previous;
    commands.quickSets.presets = {{QStringLiteral("Saved 640 x 360"), saved}};

    select->showPopup();
    QCoreApplication::processEvents();
    const auto options = select->options();
    require(options.size() == 12 && options[0].value == QStringLiteral("selection:previous") &&
                !options[0].disabled && options[0].group == QStringLiteral("Selection presets") &&
                options[1].label == QStringLiteral("Saved 640 x 360") &&
                options[1].group == options[0].group &&
                options[2].value == QStringLiteral("free") &&
                options[2].group == QStringLiteral("Aspect ratio presets"),
            "the refreshed dropdown must put available selection presets above ratio presets");

    auto* view = select->view();
    view->setCurrentIndex(optionIndex(select, QStringLiteral("selection:preset:0")));
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(view, &enter);
    QCoreApplication::processEvents();
    require(!select->popupVisible() && commands.appliedParams.size() == 1 &&
                commands.appliedParams[0] == saved &&
                select->currentValue() == QStringLiteral("16:9") &&
                commands.selectedPresets.empty(),
            "Enter must apply all saved selection parameters and retain the active ratio label");

    select->showPopup();
    QCoreApplication::processEvents();
    const QModelIndex previousIndex = optionIndex(select, QStringLiteral("selection:previous"));
    require(previousIndex.isValid(), "Last selection must remain selectable");
    view->setCurrentIndex(previousIndex);
    const QPointF position(view->visualRect(previousIndex).center());
    QMouseEvent press(QEvent::MouseButtonPress, position, position,
                      view->viewport()->mapToGlobal(position.toPoint()), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &press);
    QMouseEvent release(QEvent::MouseButtonRelease, position, position,
                        view->viewport()->mapToGlobal(position.toPoint()), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view->viewport(), &release);
    QCoreApplication::processEvents();
    require(!select->popupVisible() && commands.appliedParams.size() == 2 &&
                commands.appliedParams[1] == previous &&
                commands.appliedParams[1].region == previous.region &&
                select->currentValue() == QStringLiteral("16:9"),
            "clicking Last selection must preserve compound geometry and all effects");

    commands.quickSets.previous.reset();
    commands.quickSets.presets = {{QStringLiteral("Replacement"), saved}};
    select->showPopup();
    QCoreApplication::processEvents();
    const auto refreshed = select->options();
    require(refreshed[0].disabled && refreshed[1].label == QStringLiteral("Replacement") &&
                refreshed[1].value == QStringLiteral("selection:preset:0") &&
                !optionIndex(select, QStringLiteral("selection:previous"))
                     .flags()
                     .testFlag(Qt::ItemIsEnabled),
            "each open must refresh the presets and disable an unavailable last selection");
    select->hidePopup();
}

void selectionQuickSetsKeepToolbarFittedToCurrentContent() {
    for (const bool keyboard : {false, true}) {
        for (const bool previous : {false, true}) {
            for (const bool locked : {false, true}) {
                NoOpSelectionToolbarCommands commands;
                QWidget host;
                host.resize(1000, 400);
                ScreenshotSelectionToolbarWidget toolbar(commands, &host);
                toolbar.setSelectionState(
                    QRect(50, 50, 320, 180), locked, 0, 0,
                    ScreenshotSelectionToolbarWidget::DisplayMode::Full, false, std::nullopt,
                    locked ? ScreenshotSelectionAspectRatioPreset::Landscape16x9
                           : ScreenshotSelectionAspectRatioPreset::Free);
                host.show();
                toolbar.show();
                QCoreApplication::processEvents();

                ScreenshotSelectionParams params;
                params.selection = QRect(8, 12, 140, 90);
                params.radius = 12;
                params.shadowWidth = 8;
                commands.quickSets.previous = params;
                commands.quickSets.presets = {
                    {QStringLiteral("Saved selection with a long descriptive name"), params}};
                commands.selectionParamsObserver = [&toolbar](const auto& applied) {
                    // Showing the toolbar presents the new selection synchronously.
                    toolbar.setSelectionState(applied.selection, applied.lockAspectRatio,
                                              applied.radius, applied.shadowWidth);
                };

                auto* select = ratioSelect(toolbar);
                select->showPopup();
                QCoreApplication::processEvents();
                auto* view = select->view();
                const QModelIndex index =
                    optionIndex(select, previous ? QStringLiteral("selection:previous")
                                                 : QStringLiteral("selection:preset:0"));
                require(index.isValid(), "selection size preset must be available");
                view->setCurrentIndex(index);
                if (keyboard) {
                    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                    QApplication::sendEvent(view, &enter);
                } else {
                    view->scrollTo(index);
                    const QPointF position(view->visualRect(index).center());
                    const QPointF globalPosition(view->viewport()->mapToGlobal(position.toPoint()));
                    QMouseEvent press(QEvent::MouseButtonPress, position, position, globalPosition,
                                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
                    QApplication::sendEvent(view->viewport(), &press);
                    QMouseEvent release(QEvent::MouseButtonRelease, position, position,
                                        globalPosition, Qt::LeftButton, Qt::NoButton,
                                        Qt::NoModifier);
                    QApplication::sendEvent(view->viewport(), &release);
                }
                QCoreApplication::processEvents();
                require(commands.appliedParams.size() == 1 &&
                            commands.appliedParams.front() == params &&
                            select->currentValue() == QStringLiteral("free") &&
                            !select->popupVisible(),
                        "size preset must apply once and show the resulting active ratio");

                NoOpSelectionToolbarCommands referenceCommands;
                ScreenshotSelectionToolbarWidget reference(referenceCommands, &host);
                reference.setSelectionState(params.selection, params.lockAspectRatio, params.radius,
                                            params.shadowWidth);
                reference.show();
                QCoreApplication::processEvents();
                require(toolbar.contentSizeHint() == reference.contentSizeHint() &&
                            toolbar.size() == reference.size() &&
                            select->geometry() == ratioSelect(reference)->geometry(),
                        "applying a size preset must fit the final controls without blank space");
            }
        }
    }
}

void aspectRatioSelectSynchronizesWithoutDispatchingCommands() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);
    using Preset = ScreenshotSelectionAspectRatioPreset;
    const QStringList expectedLabels = {QStringLiteral("Free"), QStringLiteral("1:1"),
                                        QStringLiteral("3:2"),  QStringLiteral("4:3"),
                                        QStringLiteral("16:9"), QStringLiteral("16:10"),
                                        QStringLiteral("2:3"),  QStringLiteral("3:4"),
                                        QStringLiteral("9:16"), QStringLiteral("10:16")};
    const auto options = select->options();
    require(options.size() == expectedLabels.size() + 1 &&
                options[0].label == QStringLiteral("Last selection") && options[0].disabled &&
                options[0].group == QStringLiteral("Selection presets"),
            "unavailable Last selection must lead the selection preset group");
    for (qsizetype index = 0; index < expectedLabels.size(); ++index) {
        require(options[index + 1].label == expectedLabels[index] &&
                    (index == 0 || options[index + 1].value == expectedLabels[index]) &&
                    options[index + 1].group == QStringLiteral("Aspect ratio presets"),
                "aspect-ratio option order, identifier or group changed");
    }
    require(select->currentValue() == QStringLiteral("free") && select->currentText() == "Free",
            "new captures must default to Free");
    require(!select->searchEnabled() && !select->allowClear() &&
                select->mode() == adqt::widgets::AdSelect::Mode::Single &&
                select->popupLayerMode() == adqt::widgets::AdSelect::PopupLayerMode::QtTool,
            "aspect-ratio control must use a compact single-selection popup");
    require(select->accessibleName() == "Selection aspect ratio" &&
                select->toolTip() == select->accessibleName(),
            "aspect-ratio Select must identify its purpose to accessibility and tooltips");

    const QRect selection(80, 70, 320, 180);
    toolbar.setSelectionState(selection, false, 4, 2);
    require(select->currentValue() == QStringLiteral("free"),
            "a naturally matching selection must retain Free until the user chooses a preset");
    int styleUpdates = 0;
    int optionUpdates = 0;
    QObject::connect(select, &adqt::widgets::AdSelect::semanticStylesChanged, &toolbar,
                     [&styleUpdates]() { ++styleUpdates; });
    QObject::connect(select, &adqt::widgets::AdSelect::optionsChanged, &toolbar,
                     [&optionUpdates]() { ++optionUpdates; });
    for (int index = 0; index < 100; ++index) {
        toolbar.setSelectionEditCapabilities(true, true);
        toolbar.setPointerInteractionEnabled(true);
        toolbar.setSelectionState(QRect(80, 70, 320 + index % 2, 180), false, 4, 2);
    }
    toolbar.setSelectionState(selection, false, 4, 2);
    require(styleUpdates == 0 && optionUpdates == 0,
            "selection frames must not rebuild ratio options or reapply identical Select styles");
    const QSize initialToolbarSize = toolbar.contentSizeHint();
    const int initialSelectWidth = select->width();
    const int initialTextWidth = select->lineEdit()->fontMetrics().horizontalAdvance("Free");
    requireUnclippedRatioText(select->lineEdit());
    QLabel* widthLabel = nullptr;
    QLabel* sizeUnitLabel = nullptr;
    QLabel* lockLabel = nullptr;
    for (QLabel* label : toolbar.findChildren<QLabel*>()) {
        if (label->accessibleName() == "Width") {
            widthLabel = label;
        }
        if (label->accessibleName() == "Lock selection aspect ratio") {
            lockLabel = label;
        }
        if (label->text() == "px" && label->geometry().right() < select->geometry().left() &&
            (sizeUnitLabel == nullptr ||
             label->geometry().right() > sizeUnitLabel->geometry().right())) {
            sizeUnitLabel = label;
        }
    }
    require(widthLabel != nullptr && sizeUnitLabel != nullptr && lockLabel != nullptr,
            "dimension and lock controls must remain present");
    require(select->geometry().left() > sizeUnitLabel->geometry().right() &&
                select->height() == screenshot_selection_toolbar::PanelHeight - 4,
            "aspect-ratio Select must follow the dimensions and fit the panel");
    const QImage unlockedIcon = renderWidget(lockLabel);
    for (qsizetype index = 2; index < options.size(); ++index) {
        const Preset preset =
            screenshotSelectionAspectRatioPresetFromId(options[index].value.toString());
        toolbar.setSelectionState(selection, true, 4, 2,
                                  ScreenshotSelectionToolbarWidget::DisplayMode::Full, false,
                                  std::nullopt, preset);
        const int textWidth =
            select->lineEdit()->fontMetrics().horizontalAdvance(options[index].label);
        const int widthDelta = textWidth - initialTextWidth;
        require(select->currentValue() == options[index].value &&
                    select->width() == initialSelectWidth + widthDelta &&
                    toolbar.contentSizeHint() == initialToolbarSize + QSize(widthDelta, 0),
                "preset synchronization must fit the selected text and resize the toolbar");
        require(select->lineEdit()->width() >= textWidth + 4,
                "compact ratio labels must fit without clipping the text or cursor inset");
        requireUnclippedRatioText(select->lineEdit());
    }
    require(renderWidget(lockLabel) != unlockedIcon,
            "a locked preset must highlight the existing lock icon");
    require(commands.selectedPresets.empty(),
            "state synchronization must not dispatch preset commands");
    toolbar.resetForNewCapture();
    require(select->currentValue() == QStringLiteral("free") &&
                select->width() == initialSelectWidth && renderWidget(lockLabel) == unlockedIcon,
            "capture reset must restore Free and the unhighlighted lock");

    AspectRatioTranslator translator;
    require(QApplication::installTranslator(&translator), "aspect-ratio translator unavailable");
    QCoreApplication::processEvents();
    require(select->currentText() == "Unconstrained selection" &&
                select->accessibleName() == "Translated aspect ratio" &&
                select->width() > initialSelectWidth,
            "language changes must retranslate Free, accessibility, and measured trigger width");
    require(select->options()[0].label == "Translated last selection" &&
                select->options()[0].group == "Translated selection presets" &&
                select->options()[1].group == "Translated ratio presets",
            "language changes must retranslate both popup groups and Last selection");
    require(select->options()[5].label == "16:9" && select->options()[1].value == "free",
            "language changes must preserve ratio labels and stable option identifiers");
    toolbar.setSelectionState(selection, true, 4, 2,
                              ScreenshotSelectionToolbarWidget::DisplayMode::Full, false,
                              std::nullopt, Preset::Square);
    require(select->width() == initialSelectWidth +
                                   select->lineEdit()->fontMetrics().horizontalAdvance("1:1") -
                                   initialTextWidth,
            "a short ratio must shrink even when another translated option is much longer");
    toolbar.setSelectionState(selection, false, 4, 2);
    QApplication::removeTranslator(&translator);
    QCoreApplication::processEvents();
    require(select->width() == initialSelectWidth && select->currentText() == "Free",
            "restoring language must restore the compact trigger width");
}

void disabledAspectRatioSelectPreservesItsTextColor() {
    auto& theme = adqt::theme::ThemeManager::instance();
    const auto originalConfig = theme.config();
    for (const auto scheme : {adqt::theme::ThemeScheme::Light, adqt::theme::ThemeScheme::Dark}) {
        theme.setColorScheme(scheme);
        NoOpSelectionToolbarCommands commands;
        ScreenshotSelectionToolbarWidget toolbar(commands);
        toolbar.setSelectionState(QRect(80, 70, 320, 180), true, 4, 2,
                                  ScreenshotSelectionToolbarWidget::DisplayMode::Full, false,
                                  std::nullopt,
                                  ScreenshotSelectionAspectRatioPreset::Landscape16x9);
        toolbar.show();
        QCoreApplication::processEvents();
        auto* select = ratioSelect(toolbar);
        auto* input = select->lineEdit();
        input->clearFocus();
        input->deselect();
        const QColor textColor = input->palette().color(QPalette::Active, QPalette::Text);
        const QString ratioText = input->text();
        const QImage textImage = renderWidget(input, QWidget::DrawChildren);
        const QSize toolbarSize = toolbar.contentSizeHint();
        for (const bool disablePointer : {true, false}) {
            if (disablePointer) {
                toolbar.setPointerInteractionEnabled(false);
            } else {
                toolbar.setSelectionEditCapabilities(false, false);
            }
            require(select->disabled() && !input->isEnabled(),
                    "selection modification must disable ratio input");
            require(input->palette().color(QPalette::Disabled, QPalette::Text) == textColor,
                    "temporarily disabled ratio text must keep its normal palette color");
            const QImage disabledTextImage = renderWidget(input, QWidget::DrawChildren);
            require(input->text() == ratioText,
                    "temporarily disabled ratio input must preserve its displayed ratio");
            require(disabledTextImage == textImage,
                    "temporarily disabled ratio text must keep its rendered appearance");
            require(toolbar.contentSizeHint() == toolbarSize,
                    "disabling the ratio selector must preserve its compact geometry");
            toolbar.setPointerInteractionEnabled(true);
            toolbar.setSelectionEditCapabilities(true, true);
            require(!select->disabled() && renderWidget(input, QWidget::DrawChildren) == textImage,
                    "reenabling ratio input must preserve its text appearance");
        }
    }
    theme.setConfig(originalConfig);
}

void aspectRatioPopupOwnsInputAndEndsWithToolbarLifecycle() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(800, 400);
    host.setFocusPolicy(Qt::StrongFocus);
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(50, 50, 320, 180), false, 0, 0);
    toolbar.move(100, 40);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);
    prepareRatioPointerFixture(host, select, commands);
    prepareRatioKeyboardFixture(host, select, false);
    auto* panel = toolbar.findChild<SelectionToolbarPanel*>();
    require(panel != nullptr, "aspect-ratio test needs the toolbar panel");

    const QPointF position(select->rect().center());
    QMouseEvent press(QEvent::MouseButtonPress, position, position,
                      select->mapToGlobal(position.toPoint()), Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QApplication::sendEvent(select, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, position, position,
                        select->mapToGlobal(position.toPoint()), Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(select, &release);
    QCoreApplication::processEvents();
    if (!select->popupVisible() || commands.resizeModalCount != 0 ||
        commands.lockToggleCount != 0) {
        std::cerr << "ratio popup visible=" << select->popupVisible()
                  << " resize modal=" << commands.resizeModalCount
                  << " lock toggles=" << commands.lockToggleCount << '\n';
    }
    require(select->popupVisible() && commands.resizeModalCount == 0 &&
                commands.lockToggleCount == 0,
            "clicking Select must open its popup without dispatching other toolbar actions");
    require(select->lineEdit()->palette().color(QPalette::Text) ==
                screenshot_selection_toolbar::panelTextColor(),
            "an open aspect-ratio trigger must retain white text against its blue highlight");
    sendLeave(panel);
    require(commands.toolbarHovered,
            "the dropdown must preserve the toolbar preview while its menu owns the pointer");
    auto* view = select->view();
    require(view != nullptr && view->window()->isVisible(), "ratio popup list must be visible");
    const QRect firstRow = view->visualRect(view->model()->index(0, 0));
    const QRect lastRatio = view->visualRect(optionIndex(select, QStringLiteral("10:16")));
    require(
        firstRow.isValid() && lastRatio.isValid() &&
            view->viewport()->visibleRegion().boundingRect().contains(firstRow.united(lastRatio)),
        "the default popup should show the entire preset list without scrolling");
    require(toolbar.containsInteractiveGlobalPoint(view->mapToGlobal(view->rect().center())),
            "ratio popup must count as screenshot UI for magnifier suppression");
    require(!toolbar.containsInteractiveGlobalPoint(host.mapToGlobal(QPoint(799, 399))),
            "popup hit testing must not capture unrelated canvas points");

    if (QApplication::platformName() == QStringLiteral("offscreen")) {
        // Geometry above exercises the production QtTool surface. The remaining focus and
        // toolbar lifecycle assertions use a window-manager-independent keyboard fixture.
        select->hidePopup();
        prepareRatioKeyboardFixture(host, select);
        select->showPopup();
        QCoreApplication::processEvents();
        view = select->view();
    }
    view->setCurrentIndex(optionIndex(select, QStringLiteral("10:16")));
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(view, &enter);
    QCoreApplication::processEvents();
    require(commands.selectedPresets ==
                    std::vector<ScreenshotSelectionAspectRatioPreset>{
                        ScreenshotSelectionAspectRatioPreset::Portrait10x16} &&
                !select->popupVisible(),
            "Enter must apply one selected preset and dismiss the dropdown");
    require(QApplication::focusWidget() == &host,
            "closing a ratio popup must restore the previous screenshot keyboard owner");
    require(select->lineEdit()->palette().color(QPalette::Text) ==
                screenshot_selection_toolbar::panelTextColor(),
            "the closed aspect-ratio trigger must retain the same white text");

    select->showPopup();
    QCoreApplication::processEvents();
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(select->view(), &escape);
    require(!select->popupVisible() && commands.selectedPresets.size() == 1,
            "Escape must dismiss the dropdown without changing its selection");
    select->showPopup();
    toolbar.setPointerInteractionEnabled(false);
    require(!select->popupVisible() && select->disabled() && !commands.toolbarHovered,
            "selection drags must dismiss and disable the dropdown synchronously");
    toolbar.setPointerInteractionEnabled(true);
    select->showPopup();
    toolbar.setSelectionEditCapabilities(false, false);
    require(!select->popupVisible() && select->disabled(),
            "an ineligible selection must not retain an interactive preset popup");
    toolbar.setSelectionEditCapabilities(true, true);
    select->showPopup();
    toolbar.setSelectionState(QRect(50, 50, 320, 180), false, 0, 0,
                              ScreenshotSelectionToolbarWidget::DisplayMode::SizeOnly);
    require(!select->popupVisible() && select->isHidden() && select->disabled(),
            "SizeOnly must hide the ratio control and dismiss its popup");
    toolbar.setSelectionState(QRect(50, 50, 320, 180), false, 0, 0);
    select->showPopup();
    toolbar.hide();
    require(!select->popupVisible() && !commands.toolbarHovered,
            "hiding the pooled toolbar must end dropdown hover and visibility");
    toolbar.show();
    select->showPopup();
    toolbar.resetForNewCapture();
    require(!select->popupVisible() && select->currentValue() == "free",
            "capture reset must dismiss any old ratio popup");
}

void aspectRatioPopupSuspendsScreenshotShortcutsThroughDismissal() {
    using snow_shot::presentation::WindowShortcutManager;
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(800, 400);
    host.setFocusPolicy(Qt::StrongFocus);
    WindowShortcutManager shortcutManager;
    shortcutManager.addScopeWindow(&host);
    WindowShortcutManager::InputSuspensionHandle suspension = 0;
    commands.popupVisibilityObserver = [&shortcutManager, &suspension](bool visible) {
        if (visible) {
            require(suspension == 0, "popup visibility must not double-suspend screenshot input");
            suspension = shortcutManager.suspendInput();
        } else {
            const auto previousSuspension = suspension;
            suspension = 0;
            QTimer::singleShot(0, &shortcutManager, [&shortcutManager, previousSuspension]() {
                shortcutManager.resumeInput(previousSuspension);
            });
        }
    };
    int cancellationCount = 0;
    WindowShortcutManager::Binding cancel;
    cancel.id = QStringLiteral("cancel_screenshot");
    cancel.shortcuts = {
        snow_shot::shortcuts::resolveShortcut(QKeyCombination(Qt::NoModifier, Qt::Key_Escape))};
    cancel.priority = WindowShortcutManager::StandardPriority::WindowCommand;
    cancel.activationTrigger = WindowShortcutManager::Binding::ActivationTrigger::Release;
    cancel.activate = [&cancellationCount](const auto&) {
        ++cancellationCount;
        return true;
    };
    const auto cancelHandle = shortcutManager.addBinding(&host, std::move(cancel));
    require(cancelHandle != 0, "screenshot cancellation shortcut must register");

    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(50, 50, 320, 180), false, 0, 0);
    toolbar.move(100, 40);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);
    prepareRatioKeyboardFixture(host, select);
    select->showPopup();
    QCoreApplication::processEvents();
    require(suspension != 0, "opening the ratio menu must suspend screenshot shortcuts");
    PhysicalKeyEvent press(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(select->view(), &press);
    require(!select->popupVisible() && cancellationCount == 0,
            "the opening Escape press must dismiss only the dropdown");
    QCoreApplication::processEvents();
    PhysicalKeyEvent release(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&host, &release);
    require(cancellationCount == 0 && commands.popupVisibility == std::vector<bool>({true, false}),
            "the dropdown dismissal release must not cancel the screenshot");
    PhysicalKeyEvent nextPress(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&host, &nextPress);
    PhysicalKeyEvent nextRelease(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&host, &nextRelease);
    require(cancellationCount == 1,
            "after dropdown dismissal the next screenshot shortcut must work normally");
}

void choosingFreeDispatchesExactlyOneExplicitCommand() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(800, 400);
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    const QRect selection(50, 50, 317, 181);
    toolbar.move(100, 40);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);
    const auto activateFreeWithMouse = [select]() {
        select->showPopup();
        QCoreApplication::processEvents();
        auto* view = select->view();
        view->setCurrentIndex(optionIndex(select, QStringLiteral("free")));
        const QPointF position(view->visualRect(view->currentIndex()).center());
        QMouseEvent press(QEvent::MouseButtonPress, position, position,
                          view->viewport()->mapToGlobal(position.toPoint()), Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &press);
        QMouseEvent release(QEvent::MouseButtonRelease, position, position,
                            view->viewport()->mapToGlobal(position.toPoint()), Qt::LeftButton,
                            Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(view->viewport(), &release);
    };
    const auto activateFreeWithKeyboard = [select]() {
        select->showPopup();
        QCoreApplication::processEvents();
        auto* view = select->view();
        view->setCurrentIndex(optionIndex(select, QStringLiteral("free")));
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(view, &enter);
    };
    for (const bool locked : {false, true}) {
        toolbar.setSelectionState(selection, locked, 0, 0);
        commands.selectedPresets.clear();
        activateFreeWithMouse();
        require(
            !select->popupVisible() && commands.selectedPresets ==
                                           std::vector<ScreenshotSelectionAspectRatioPreset>{
                                               ScreenshotSelectionAspectRatioPreset::Free},
            "clicking already-selected Free must dispatch one explicit command even when unlocked");
        activateFreeWithKeyboard();
        require(
            !select->popupVisible() && commands.selectedPresets.size() == 2 &&
                commands.selectedPresets.back() == ScreenshotSelectionAspectRatioPreset::Free,
            "Enter on already-selected Free must dispatch one explicit command even when unlocked");
    }
    commands.presetSelectionObserver = [&toolbar,
                                        selection](ScreenshotSelectionAspectRatioPreset preset) {
        toolbar.setSelectionState(selection, preset != ScreenshotSelectionAspectRatioPreset::Free,
                                  0, 0, ScreenshotSelectionToolbarWidget::DisplayMode::Full, false,
                                  std::nullopt, preset);
    };
    for (const bool keyboard : {false, true}) {
        toolbar.setSelectionState(
            selection, true, 0, 0, ScreenshotSelectionToolbarWidget::DisplayMode::Full, false,
            std::nullopt, ScreenshotSelectionAspectRatioPreset::Landscape16x9);
        commands.selectedPresets.clear();
        if (keyboard) {
            activateFreeWithKeyboard();
        } else {
            activateFreeWithMouse();
        }
        require(
            !select->popupVisible() && commands.selectedPresets ==
                                           std::vector<ScreenshotSelectionAspectRatioPreset>{
                                               ScreenshotSelectionAspectRatioPreset::Free},
            "changing another preset to Free must not duplicate the explicit selection command");
        require(select->currentValue() == QStringLiteral("free"),
                "successful Free activation must retain the authoritative synchronized value");
    }
}

void deletingOpenRatioToolbarBalancesPopupVisibility() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(800, 400);
    auto* toolbar = new ScreenshotSelectionToolbarWidget(commands, &host);
    toolbar->setSelectionState(QRect(50, 50, 320, 180), false, 0, 0);
    host.show();
    toolbar->show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(*toolbar);
    select->showPopup();
    QCoreApplication::processEvents();
    const QPointer<QWidget> popup = select->view()->window();
    require(commands.popupVisibility == std::vector<bool>({true}),
            "opening the dropdown must begin one popup visibility session");
    delete toolbar;
    require(commands.popupVisibility == std::vector<bool>({true, false}) &&
                !commands.toolbarHovered,
            "deleting an open toolbar must balance popup visibility and clear preview hover");
    require(popup == nullptr || !popup->isVisible(),
            "deleting a toolbar must synchronously hide its top-level ratio popup");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void closingRatioPopupPreservesNewKeyboardFocus() {
    NoOpSelectionToolbarCommands commands;
    QWidget host;
    host.resize(800, 400);
    host.setFocusPolicy(Qt::StrongFocus);
    QLineEdit externalEditor(&host);
    externalEditor.setGeometry(20, 320, 160, 24);
    ScreenshotSelectionToolbarWidget toolbar(commands, &host);
    toolbar.setSelectionState(QRect(50, 50, 320, 180), false, 0, 0);
    toolbar.move(100, 40);
    host.show();
    toolbar.show();
    QCoreApplication::processEvents();
    auto* select = ratioSelect(toolbar);
    prepareRatioKeyboardFixture(host, select, false);
    select->showPopup();
    QCoreApplication::processEvents();
    select->hidePopup();
    host.activateWindow();
    externalEditor.setFocus();
    QCoreApplication::processEvents();
    require(QApplication::focusWidget() == &externalEditor,
            "queued dropdown dismissal must preserve a newly focused external editor");

    // An in-window surface gives this fixture deterministic keyboard focus. Native tool windows
    // can remain nonactive, so their list's requested focus is not an established precondition.
    select->setPopupLayerMode(adqt::widgets::AdSelect::PopupLayerMode::InWindow);
    host.setFocus();
    select->showPopup();
    QCoreApplication::processEvents();
    require(QApplication::focusWidget() == select->view(),
            "reopening fixture must establish list focus before exercising queued restoration");
    select->hidePopup();
    select->showPopup();
    require(select->popupVisible() && QApplication::focusWidget() == select->view(),
            "the reopened dropdown must own keyboard focus before the old callback runs");
    QCoreApplication::processEvents();
    require(select->popupVisible() && QApplication::focusWidget() == select->view(),
            "an old dismissal callback must not steal keyboard focus from a reopened dropdown");
    select->hidePopup();
    QCoreApplication::processEvents();
}

void saveAspectRatioDiagnostics(const QString& directory) {
    require(QDir().mkpath(directory), "unable to create toolbar diagnostics directory");
    auto& theme = adqt::theme::ThemeManager::instance();
    const auto originalConfig = theme.config();
    const QRect screenBounds = QApplication::primaryScreen()->availableGeometry();
    for (const auto scheme : {adqt::theme::ThemeScheme::Light, adqt::theme::ThemeScheme::Dark}) {
        theme.setColorScheme(scheme);
        const QString schemeName = scheme == adqt::theme::ThemeScheme::Light
                                       ? QStringLiteral("light")
                                       : QStringLiteral("dark");
        NoOpSelectionToolbarCommands commands;
        QWidget host;
        host.setWindowFlags(Qt::Window | Qt::FramelessWindowHint);
        host.resize(std::min(800, screenBounds.width()), std::min(360, screenBounds.height()));
        host.setAutoFillBackground(true);
        QPalette palette = host.palette();
        palette.setColor(QPalette::Window, scheme == adqt::theme::ThemeScheme::Light
                                               ? QColor(244, 246, 249)
                                               : QColor(24, 29, 39));
        host.setPalette(palette);
        ScreenshotSelectionToolbarWidget toolbar(commands, &host);
        toolbar.setSelectionState(QRect(127, 94, 320, 180), true, 12, 8,
                                  ScreenshotSelectionToolbarWidget::DisplayMode::Full, false,
                                  std::nullopt,
                                  ScreenshotSelectionAspectRatioPreset::Landscape16x9);
        auto* select = ratioSelect(toolbar);
        host.show();
        toolbar.show();
        const auto saveCapture = [&](QWidget* popup, const QString& state) {
            const QRect hostRect(host.mapToGlobal(QPoint()), host.size());
            const QRect popupRect =
                popup != nullptr ? QRect(popup->mapToGlobal(QPoint()), popup->size()) : QRect();
            const QRect captureRect = popup != nullptr ? hostRect.united(popupRect) : hostRect;
            const qreal dpr = host.devicePixelRatioF();
            QImage capture(
                QSize(qRound(captureRect.width() * dpr), qRound(captureRect.height() * dpr)),
                QImage::Format_ARGB32_Premultiplied);
            capture.setDevicePixelRatio(dpr);
            capture.fill(palette.color(QPalette::Window));
            QPainter painter(&capture);
            host.render(&painter, hostRect.topLeft() - captureRect.topLeft());
            if (popup != nullptr) {
                popup->render(&painter, popupRect.topLeft() - captureRect.topLeft());
            }
            painter.end();
            const QString filename = QStringLiteral("ratio-toolbar-%1-%2-%3.png")
                                         .arg(schemeName)
                                         .arg(qRound(dpr * 100))
                                         .arg(state);
            require(capture.save(QDir(directory).filePath(filename)),
                    "unable to save toolbar diagnostic");
        };
        host.move(screenBounds.center() - QPoint(host.width() / 2, host.height() / 2));
        toolbar.moveContentTo(QPoint(24, host.height() / 2));
        toolbar.setSelectionState(QRect(127, 94, 320, 180), false, 12, 8);
        QCoreApplication::processEvents();
        saveCapture(nullptr, QStringLiteral("free-closed"));
        toolbar.setSelectionState(QRect(127, 94, 320, 180), true, 12, 8,
                                  ScreenshotSelectionToolbarWidget::DisplayMode::Full, false,
                                  std::nullopt,
                                  ScreenshotSelectionAspectRatioPreset::Landscape16x9);
        QCoreApplication::processEvents();
        saveCapture(nullptr, QStringLiteral("locked-closed"));
        for (const bool bottomEdge : {false, true}) {
            host.move(screenBounds.left() + 8,
                      bottomEdge ? screenBounds.bottom() - host.height() + 1 : screenBounds.top());
            toolbar.moveContentTo(QPoint(24, bottomEdge ? host.height() - 30 : 4));
            select->setPlacement(bottomEdge ? adqt::widgets::AdSelect::Placement::BottomLeft
                                            : adqt::widgets::AdSelect::Placement::TopLeft);
            QCoreApplication::processEvents();
            select->showPopup();
            QCoreApplication::processEvents();
            QWidget* popup = select->view()->window();
            const QRect triggerRect(select->mapToGlobal(QPoint()), select->size());
            const QRect listRect(select->view()->mapToGlobal(QPoint()), select->view()->size());
            require(!triggerRect.intersects(listRect),
                    "edge-flipped ratio popup must not cover its trigger");
            saveCapture(popup,
                        bottomEdge ? QStringLiteral("bottom-edge") : QStringLiteral("top-edge"));
            select->hidePopup();
        }
    }
    theme.setConfig(originalConfig);
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication application(argc, argv);
    const QStringList arguments = application.arguments();
    const qsizetype diagnosticIndex = arguments.indexOf(QStringLiteral("--render-diagnostics"));
    if (diagnosticIndex >= 0) {
        require(diagnosticIndex + 1 < arguments.size(),
                "--render-diagnostics requires an output directory");
        saveAspectRatioDiagnostics(arguments[diagnosticIndex + 1]);
        return 0;
    }
    if (arguments.contains(QStringLiteral("--compact-ratio-tests"))) {
        aspectRatioSelectSynchronizesWithoutDispatchingCommands();
        disabledAspectRatioSelectPreservesItsTextColor();
        return 0;
    }
    if (arguments.contains(QStringLiteral("--icon-centering-tests"))) {
        valueLabelCentersIconsAtEveryRenderScale();
        return 0;
    }
    if (arguments.contains(QStringLiteral("--popup-regression-tests"))) {
        selectionEffectSliderPopoversFollowTheirControls();
        aspectRatioPopupRecoversFromHoverMovement();
        aspectRatioTriggerInputStaysWithSelect();
        selectionQuickSetRefreshReleasesPreviousOptionsModel();
        selectionQuickSetsApplyFullParamsAndRefreshOnOpen();
        selectionQuickSetsKeepToolbarFittedToCurrentContent();
        choosingFreeDispatchesExactlyOneExplicitCommand();
        return 0;
    }
    selectionDragCannotActivateToolbarPreview();
    panelBoundaryExclusivelyOwnsToolbarHoverState();
    valueLabelPaintsFromQtHoverState();
    valueLabelCentersIconsAtEveryRenderScale();
    selectionToolbarInputSurfaceMatchesInteractivePanel();
    selectionToolbarLabelsFollowApplicationFontFamily();
    wheelCursorPreservesArtworkAndHotspotAtEachScale();
    selectionToolbarCursorsFollowEditAvailability();
    selectionToolbarUsesCanvasUnitsForEditingAndSmartSelection();
    smartSelectionDefersHiddenFieldsUntilEditing();
    smartSelectionToolbarIsClickThroughAcrossCaptureLifecycles();
    smartSelectionToolbarShedsNativeWindowForcedByNativeSiblingEmbed();
    selectionEffectSliderPopoversFollowTheirControls();
    aspectRatioSelectSynchronizesWithoutDispatchingCommands();
    aspectRatioPopupFollowsPointerHover();
    aspectRatioPopupRecoversFromHoverMovement();
    aspectRatioTriggerInputStaysWithSelect();
    selectionQuickSetRefreshReleasesPreviousOptionsModel();
    selectionQuickSetsApplyFullParamsAndRefreshOnOpen();
    selectionQuickSetsKeepToolbarFittedToCurrentContent();
    disabledAspectRatioSelectPreservesItsTextColor();
    aspectRatioPopupOwnsInputAndEndsWithToolbarLifecycle();
    aspectRatioPopupSuspendsScreenshotShortcutsThroughDismissal();
    choosingFreeDispatchesExactlyOneExplicitCommand();
    deletingOpenRatioToolbarBalancesPopupVisibility();
    closingRatioPopupPreservesNewKeyboardFocus();
    return 0;
}
