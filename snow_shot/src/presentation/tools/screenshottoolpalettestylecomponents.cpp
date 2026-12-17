#include "screenshottoolpalettestylecomponents.h"

#include "screenshottoolbarperfinstrumentation.h"
#include "screenshottoolpalettestylepresets.h"
#include "snow_shot/presentation/screenshotwheelinput.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"

#include "widgets/color_picker.h"
#include "widgets/control_scale.h"
#include "widgets/popover.h"
#include "widgets/radio_button_group.h"
#include "widgets/select.h"
#include "antd_icons.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"

#include <QAbstractButton>
#include <QBoxLayout>
#include <QCoreApplication>
#include <QFont>
#include "snow_shot/presentation/fontfamilies.h"
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QObject>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWidget>

#include <algorithm>
#include <iterator>

namespace snow_shot::presentation {
namespace {
QVector<QColor> colorPresetsForSource(ScreenshotToolPaletteColorPresetSource source,
                                      const QVector<QColor>& fixedColors = {}) {
    switch (source) {
    case ScreenshotToolPaletteColorPresetSource::Fixed:
        return fixedColors;
    case ScreenshotToolPaletteColorPresetSource::Stroke:
        return style_presets::strokeColors();
    case ScreenshotToolPaletteColorPresetSource::Fill:
        return style_presets::shapeFillColors();
    case ScreenshotToolPaletteColorPresetSource::Highlight:
        return style_presets::highlightColors();
    }
    return {};
}

QString colorPresetSettingsKey(ScreenshotToolPaletteColorPresetSource source) {
    switch (source) {
    case ScreenshotToolPaletteColorPresetSource::Fixed:
        return {};
    case ScreenshotToolPaletteColorPresetSource::Stroke:
        return QStringLiteral("screenshot/stroke_color_presets");
    case ScreenshotToolPaletteColorPresetSource::Fill:
        return QStringLiteral("screenshot/fill_color_presets");
    case ScreenshotToolPaletteColorPresetSource::Highlight:
        return QStringLiteral("screenshot/highlight_color_presets");
    }
    return {};
}
} // namespace

void ScreenshotToolPaletteTextEmphasisEditor::build(
    QBoxLayout* layout, QWidget* parent, QObject* receiver, const Commit& commit,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (layout == nullptr || parent == nullptr || receiver == nullptr)
        return;
    auto* rootLayout = createRoot(layout, parent);
    receiver = callbackContext();
    rebind(commit);
    m_boldButton = createScreenshotToolPaletteStyleActionButton(
        rootWidget(), QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Bold"),
        adqt::icons::antd::outlined::Bold(), metrics);
    m_italicButton = createScreenshotToolPaletteStyleActionButton(
        rootWidget(), QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Italic"),
        adqt::icons::antd::outlined::Italic(), metrics);
    m_boldButton->setObjectName(QStringLiteral("screenshotTextBoldButton"));
    m_italicButton->setObjectName(QStringLiteral("screenshotTextItalicButton"));
    for (auto* button : {m_boldButton, m_italicButton}) {
        button->setCheckable(true);
        button->setCheckedUsesActiveStyle(false);
        rootLayout->addWidget(button);
    }
    QObject::connect(m_boldButton, &adqt::widgets::AdButton::clicked, receiver,
                     [callback = m_commit](bool checked) {
                         if (callback != nullptr && *callback)
                             (*callback)(SnowCanvasTextStyleMixedBold, checked);
                     });
    QObject::connect(m_italicButton, &adqt::widgets::AdButton::clicked, receiver,
                     [callback = m_commit](bool checked) {
                         if (callback != nullptr && *callback)
                             (*callback)(SnowCanvasTextStyleMixedItalic, checked);
                     });
    finalizeRoot();
}

void ScreenshotToolPaletteTextEmphasisEditor::rebind(const Commit& commit) {
    if (m_commit == nullptr)
        m_commit = std::make_shared<Commit>();
    *m_commit = commit;
}

void ScreenshotToolPaletteTextEmphasisEditor::update(const SnowCanvasTextStyle& style,
                                                     quint32 mixed) {
    m_mixed = mixed;
    const auto updateButton = [mixed](adqt::widgets::AdButton* button, bool value, quint32 flag) {
        if (button == nullptr)
            return;
        const QSignalBlocker blocker(button);
        const bool active = value && (mixed & flag) == 0;
        button->setChecked(active);
        setScreenshotToolPaletteButtonActive(button, active);
    };
    updateButton(m_boldButton, style.bold, SnowCanvasTextStyleMixedBold);
    updateButton(m_italicButton, style.italic, SnowCanvasTextStyleMixedItalic);
    retranslate();
}

void ScreenshotToolPaletteTextEmphasisEditor::retranslate() {
    if (m_boldButton != nullptr)
        m_boldButton->setAccessibleDescription(
            (m_mixed & SnowCanvasTextStyleMixedBold) != 0
                ? ScreenshotToolPaletteTranslationText("Mixed").translated()
                : QString());
    if (m_italicButton != nullptr)
        m_italicButton->setAccessibleDescription(
            (m_mixed & SnowCanvasTextStyleMixedItalic) != 0
                ? ScreenshotToolPaletteTranslationText("Mixed").translated()
                : QString());
}

void ScreenshotToolPaletteTextEmphasisEditor::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    configureScreenshotToolPaletteStyleButton(m_boldButton, "Bold", metrics);
    configureScreenshotToolPaletteStyleButton(m_italicButton, "Italic", metrics);
    refreshRootMetrics(metrics);
}

void ScreenshotToolPaletteTextEmphasisEditor::release() {
    if (m_commit != nullptr)
        *m_commit = {};
    m_commit.reset();
    m_boldButton = nullptr;
    m_italicButton = nullptr;
    releaseRoot();
}

void setScreenshotToolPaletteStyleButtonActive(adqt::widgets::AdButton* button, bool active) {
    setScreenshotToolPaletteButtonActive(button, active,
                                         adqt::widgets::AdButton::ButtonStyle::Tonal);
}

namespace {

constexpr int kColorPickerOptionSpacing = 4;
constexpr int kEditorItemSpacing = 4;

class OutlineWidthWheelFilter final : public QObject {
  public:
    OutlineWidthWheelFilter(QObject* context, std::function<void(int)> stepWidth)
        : QObject(context), m_stepWidth(std::move(stepWidth)) {}

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        const auto type = event->type();
        if (type == QEvent::Hide || type == QEvent::EnabledChange)
            m_wheelSteps.reset();
        if (type != QEvent::Wheel || !static_cast<QWidget*>(watched)->isEnabled())
            return false;

        const auto& wheel = *static_cast<QWheelEvent*>(event);
        const int steps = m_wheelSteps.consume(wheel);
        const int delta =
            usesPreciseWheelDelta(wheel) ? wheel.pixelDelta().y() : wheel.angleDelta().y();
        if (delta == 0)
            return false;

        event->accept();
        if (steps != 0) {
            const auto stepWidth = m_stepWidth;
            stepWidth(steps);
        }
        return true;
    }

  private:
    WheelStepAccumulator m_wheelSteps;
    std::function<void(int)> m_stepWidth;
};

void configureStylePopupTrigger(QWidget* trigger, const QString& source) {
    if (trigger == nullptr) {
        return;
    }

    const QByteArray sourceUtf8 = source.toUtf8();
    setScreenshotToolPaletteAccessibleNameSource(trigger, sourceUtf8.constData());
    trigger->setToolTip(QString());
    trigger->setAccessibleName(ScreenshotToolPaletteTranslationText(source).translated());
}

void activateLayoutTree(QLayout* layout);

void activateWidgetLayoutTree(QWidget* widget) {
    if (widget != nullptr && widget->layout() != nullptr) {
        activateLayoutTree(widget->layout());
    }
}

void activateLayoutTree(QLayout* layout) {
    if (layout == nullptr) {
        return;
    }

    // Color-picker triggers use nested host layouts; update their size hints
    // before the picker root layout positions the host after a DPI commit.
    for (int index = 0; index < layout->count(); ++index) {
        QLayoutItem* item = layout->itemAt(index);
        if (item == nullptr) {
            continue;
        }
        if (QWidget* childWidget = item->widget()) {
            activateWidgetLayoutTree(childWidget);
        } else if (QLayout* childLayout = item->layout()) {
            activateLayoutTree(childLayout);
        }
    }
    layout->invalidate();
    layout->activate();
}

void configureColorPickerMetrics(adqt::widgets::AdColorPicker* picker,
                                 const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (!screenshotToolPaletteMetricsApplyTo(metrics, picker)) {
        return;
    }

    const int buttonSize = qMax(1, qRound(metrics.buttonSize * metrics.physicalScale));
    picker->setFixedSize(buttonSize, buttonSize);
    stampScreenshotToolbarReferenceWidth(picker, metrics.buttonSize);
    activateWidgetLayoutTree(picker);
}

int colorPickerOptionSpacing(const ScreenshotToolPaletteButtonMetrics& metrics) {
    return qMax(0, qRound(kColorPickerOptionSpacing * metrics.physicalScale));
}

ScreenshotToolPaletteButtonMetrics
popupButtonMetrics(const ScreenshotToolPaletteButtonMetrics& toolbarMetrics) {
    ScreenshotToolPaletteButtonMetrics metrics = toolbarMetrics;
    // QtTool windows follow their monitor's DPR independently. Reusing the
    // toolbar counter-scale would leave popup content at the source DPI.
    metrics.physicalScale = 1.0;
    return metrics;
}

void ensurePopupControlScope(QWidget* content) {
    if (content == nullptr)
        return;
    auto* scope = content->findChild<adqt::widgets::AdControlScaleScope*>(
        QString(), Qt::FindDirectChildrenOnly);
    if (scope == nullptr) {
        scope = new adqt::widgets::AdControlScaleScope(content, content);
        scope->applyCurrentScaleToSubtree(content);
    }
}

void observePopupLifecycle(QObject* popup, const ScreenshotToolPaletteEditorServices& services,
                           QObject* callbackContext) {
    if (popup == nullptr) {
        return;
    }
    if (auto* picker = qobject_cast<adqt::widgets::AdColorPicker*>(popup)) {
        QObject::connect(picker, &adqt::widgets::AdColorPicker::popupOpening, callbackContext,
                         [services, picker]() {
                             if (services.popupInteractionBegan) {
                                 services.popupInteractionBegan(picker);
                             }
                         });
        QObject::connect(picker, &adqt::widgets::AdColorPicker::popupVisibleChanged,
                         callbackContext, [services, picker](bool visible) {
                             if (!visible && services.popupInteractionEnded) {
                                 services.popupInteractionEnded(picker);
                             }
                         });
        return;
    }
    if (auto* select = qobject_cast<adqt::widgets::AdSelect*>(popup)) {
        QObject::connect(select, &adqt::widgets::AdSelect::popupOpening, callbackContext,
                         [services, select]() {
                             if (services.popupInteractionBegan) {
                                 services.popupInteractionBegan(select);
                             }
                         });
        QObject::connect(select, &adqt::widgets::AdSelect::popupVisibleChanged, callbackContext,
                         [services, select](bool visible) {
                             if (!visible && services.popupInteractionEnded) {
                                 services.popupInteractionEnded(select);
                             }
                         });
        return;
    }
    if (auto* popover = qobject_cast<adqt::widgets::AdPopover*>(popup)) {
        QObject::connect(popover, &adqt::widgets::AdPopover::popupOpening, callbackContext,
                         [services, popover]() {
                             if (services.popupInteractionBegan) {
                                 services.popupInteractionBegan(popover);
                             }
                         });
        QObject::connect(popover, &adqt::widgets::AdPopover::visibleChanged, callbackContext,
                         [services, popover](bool visible) {
                             if (!visible && services.popupInteractionEnded) {
                                 services.popupInteractionEnded(popover);
                             }
                         });
    }
}

struct ColorPickerPopupLayout {
    QWidget* widget = nullptr;
    QBoxLayout* layout = nullptr;
};

ColorPickerPopupLayout
createColorPickerPopupContent(adqt::widgets::AdColorPicker* picker, const QString& objectName,
                              const ScreenshotToolPaletteButtonMetrics& popupMetrics) {
    ColorPickerPopupLayout content;
    if (picker == nullptr) {
        return content;
    }
    content.widget = new QWidget(picker);
    content.widget->setObjectName(objectName);
    content.layout = new QVBoxLayout(content.widget);
    content.layout->setContentsMargins(0, 0, 0, 0);
    content.layout->setSpacing(colorPickerOptionSpacing(popupMetrics));
    return content;
}

ColorPickerPopupLayout
addColorPickerPopupRow(ColorPickerPopupLayout& content, const QString& objectName,
                       const ScreenshotToolPaletteButtonMetrics& popupMetrics) {
    ColorPickerPopupLayout row;
    if (content.widget == nullptr || content.layout == nullptr) {
        return row;
    }
    row.widget = new QWidget(content.widget);
    row.widget->setObjectName(objectName);
    row.layout = new QHBoxLayout(row.widget);
    row.layout->setContentsMargins(0, 0, 0, 0);
    row.layout->setSpacing(colorPickerOptionSpacing(popupMetrics));
    content.layout->addWidget(row.widget);
    return row;
}

void dispatchColorChange(const std::shared_ptr<bool>& handlingChange,
                         const std::function<void(const QColor&)>& callback,
                         const adqt::widgets::AdColorValue& value) {
    if (!callback || !value.isSolid() || !value.solidColor.isValid()) {
        return;
    }
    if (handlingChange != nullptr) {
        const QScopedValueRollback<bool> guard(*handlingChange, true);
        callback(value.solidColor);
        return;
    }
    callback(value.solidColor);
}

void connectColorPickerChanges(adqt::widgets::AdColorPicker* picker, QObject* receiver,
                               const std::shared_ptr<bool>& handlingChange,
                               const std::function<void(const QColor&)>& commitColor,
                               const std::function<void(const QColor&)>& previewColor = {},
                               const std::function<void(const QColor&)>& valueChanged = {}) {
    if (picker == nullptr || receiver == nullptr) {
        return;
    }
    QObject::connect(picker, &adqt::widgets::AdColorPicker::valueChanged, receiver,
                     [handlingChange, valueChanged, commitColor,
                      previewColor](const adqt::widgets::AdColorValue& value) {
                         if (valueChanged && value.isSolid() && value.solidColor.isValid()) {
                             valueChanged(value.solidColor);
                         }
                         dispatchColorChange(handlingChange,
                                             previewColor ? previewColor : commitColor, value);
                     });
    if (previewColor) {
        QObject::connect(picker, &adqt::widgets::AdColorPicker::editingFinished, receiver,
                         [handlingChange, commitColor](const adqt::widgets::AdColorValue& value) {
                             dispatchColorChange(handlingChange, commitColor, value);
                         });
    }
}

void ensurePickerPopupScope(adqt::widgets::AdColorPicker* picker,
                            const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (picker == nullptr) {
        return;
    }
    if (QWidget* content = picker->popupContent()) {
        ensurePopupControlScope(content);
    }
    if (screenshotToolPaletteMetricsApplyTo(metrics, picker)) {
        activateWidgetLayoutTree(picker);
    }
}

} // namespace

adqt::widgets::AdColorPicker* createScreenshotToolPaletteColorPicker(
    QWidget* parent, const QString& accessibleName, const QColor& initialColor, bool alphaEnabled,
    bool observePopup, const ScreenshotToolPaletteEditorServices& services,
    QObject* callbackContext) {
    if (parent == nullptr) {
        return nullptr;
    }
    auto* picker = new adqt::widgets::AdColorPicker(parent);
    if (callbackContext == nullptr) {
        callbackContext = picker;
    }
    picker->setPopupPrewarmEnabled(false);
    if (observePopup) {
        observePopupLifecycle(picker, services, callbackContext);
    }
    configureStylePopupTrigger(picker, accessibleName);
    picker->setFocusPolicy(Qt::NoFocus);
    picker->setSize(adqt::widgets::AdColorPicker::Size::Small);
    picker->setModeOptions({adqt::widgets::AdColorPicker::Mode::Solid});
    picker->setMode(adqt::widgets::AdColorPicker::Mode::Solid);
    picker->setTrigger(adqt::widgets::AdColorPicker::Trigger::Hover);
    picker->setTriggerTextVisible(false);
    picker->setAlphaChannelEnabled(alphaEnabled);
    picker->setAllowClear(false);
    picker->setPlacement(adqt::widgets::AdColorPicker::Placement::Bottom);
    picker->setPopupLayerMode(adqt::widgets::AdColorPicker::PopupLayerMode::QtTool);
    picker->setPopupContentPlacement(adqt::widgets::AdColorPicker::PopupContentPlacement::Top);
    picker->setValue(adqt::widgets::AdColorValue::solid(initialColor));
    if (services.canvasColorSamplingRequested) {
        QObject::connect(
            picker, &adqt::widgets::AdColorPicker::popupOpening, callbackContext,
            [services, picker, callbackContext]() {
                if (picker->previewContent() != nullptr) {
                    return;
                }
                const auto value = picker->value();
                const QColor color = value.isSolid() && value.solidColor.isValid()
                                         ? value.solidColor
                                         : QColor(Qt::transparent);
                auto* sampler = createScreenshotToolPaletteColorPickerSamplerButton(picker, color);
                sampler->setObjectName(QStringLiteral("screenshot-color-picker-sampler"));
                configureScreenshotToolPaletteTooltip(
                    sampler, ScreenshotToolPaletteTranslationText("Pick color from canvas"));
                picker->setPreviewContent(sampler);
                QObject::connect(picker, &adqt::widgets::AdColorPicker::valueChanged, sampler,
                                 [sampler](const adqt::widgets::AdColorValue& next) {
                                     if (next.isSolid() && next.solidColor.isValid()) {
                                         sampler->setSwatchColor(next.solidColor);
                                     }
                                 });
                QObject::connect(sampler, &QAbstractButton::clicked, callbackContext,
                                 [services, picker = QPointer<adqt::widgets::AdColorPicker>(picker),
                                  context = QPointer<QObject>(callbackContext)]() {
                                     picker->setPopupVisible(false);
                                     if (picker != nullptr && context != nullptr &&
                                         services.canvasColorSamplingRequested) {
                                         services.canvasColorSamplingRequested(picker);
                                     }
                                 });
            });
    }
    return picker;
}

ColorPickerTrigger* createScreenshotToolPaletteColorPickerTrigger(
    adqt::widgets::AdColorPicker* picker, const QString& accessibleName, const QColor& color,
    const ScreenshotToolPaletteButtonMetrics& metrics, ColorPickerTrigger::Preview preview) {
    auto* trigger = new ColorPickerTrigger(preview, picker);
    configureScreenshotToolPaletteStyleButton(trigger, nullptr, metrics);
    trigger->setSwatchColor(color);
    configureStylePopupTrigger(trigger, accessibleName);
    picker->setTriggerContent(trigger);
    refreshScreenshotToolPaletteColorPickerMetrics(picker, metrics);
    return trigger;
}

void refreshScreenshotToolPaletteColorPickerMetrics(
    adqt::widgets::AdColorPicker* picker, const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (picker == nullptr) {
        return;
    }
    auto* trigger = dynamic_cast<ColorPickerTrigger*>(picker->triggerContent());
    if (trigger != nullptr && screenshotToolPaletteMetricsApplyTo(metrics, trigger)) {
        configureScreenshotToolPaletteStyleButton(trigger, nullptr, metrics);
    }
    configureColorPickerMetrics(picker, metrics);
}

ScreenshotToolPaletteColorPresets::~ScreenshotToolPaletteColorPresets() {
    clear();
}

void ScreenshotToolPaletteColorPresets::build(QBoxLayout* layout, QWidget* parent,
                                              QObject* receiver, const QVector<QColor>& colors,
                                              const Tooltip& tooltip, const QColor& initialColor,
                                              const std::function<void(const QColor&)>& commit,
                                              const ScreenshotToolPaletteButtonMetrics& metrics,
                                              ScreenshotToolPaletteColorPresetSource source) {
    m_receiver = receiver;
    m_colors = colorPresetsForSource(source, colors);
    for (const QColor& color : m_colors) {
        auto* button =
            createScreenshotToolPaletteColorButton(parent, nullptr, color, false, true, metrics);
        m_buttons.push_back(button);
        layout->addWidget(button);
        QObject::connect(button, &adqt::widgets::AdButton::clicked, receiver, [commit, button]() {
            if (commit) {
                commit(button->swatchColor());
            }
        });
    }
    retranslate(tooltip);
    update(initialColor, false);
    rebind(m_colors, tooltip, source);
}

void ScreenshotToolPaletteColorPresets::rebind(const QVector<QColor>& colors,
                                               const Tooltip& tooltip,
                                               ScreenshotToolPaletteColorPresetSource source) {
    QObject::disconnect(m_settingsConnection);
    m_settingsConnection = {};
    retranslate(tooltip);
    if (source == ScreenshotToolPaletteColorPresetSource::Fixed) {
        replaceColors(colors);
        return;
    }
    replaceColors(colorPresetsForSource(source));
    if (m_receiver == nullptr) {
        return;
    }
    const QString settingsKey = colorPresetSettingsKey(source);
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    m_settingsConnection = QObject::connect(
        &configuration, &snow_shot::storage::ConfigurationStore::valueChanged, m_receiver,
        [this, settingsKey, source](const QString& key, const QJsonValue&) {
            if (key == settingsKey) {
                replaceColors(colorPresetsForSource(source));
            }
        });
}

void ScreenshotToolPaletteColorPresets::replaceColors(const QVector<QColor>& colors) {
    if (colors.size() != m_buttons.size()) {
        return;
    }
    m_colors = colors;
    for (int index = 0; index < m_buttons.size(); ++index) {
        m_buttons.at(index)->setSwatchColor(m_colors.at(index));
    }
    retranslate(m_tooltip);
    update(m_currentColor, m_mixed);
}

void ScreenshotToolPaletteColorPresets::update(const QColor& color, bool mixed) {
    m_currentColor = color;
    m_mixed = mixed;
    for (int index = 0; index < m_buttons.size(); ++index) {
        setScreenshotToolPaletteStyleButtonActive(m_buttons.at(index),
                                                  !mixed && m_colors.at(index) == color);
    }
}

void ScreenshotToolPaletteColorPresets::retranslate(const Tooltip& tooltip) {
    m_tooltip = tooltip;
    for (int index = 0; index < m_buttons.size(); ++index) {
        const QColor& color = m_colors.at(index);
        configureScreenshotToolPaletteTooltip(
            m_buttons.at(index),
            tooltip ? tooltip(color) : ScreenshotToolPaletteTranslationText(color.name()));
    }
}

void ScreenshotToolPaletteColorPresets::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    for (ColorSwatchButton* button : m_buttons) {
        if (screenshotToolPaletteMetricsApplyTo(metrics, button)) {
            configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
        }
    }
}

void ScreenshotToolPaletteColorPresets::clear() {
    QObject::disconnect(m_settingsConnection);
    m_settingsConnection = {};
    m_receiver.clear();
    m_tooltip = {};
    m_buttons.clear();
    m_colors.clear();
}

QBoxLayout* ScreenshotToolPaletteStyleEditorComponent::createRoot(QBoxLayout* layout,
                                                                  QWidget* parent) {
    if (layout == nullptr || parent == nullptr) {
        return nullptr;
    }
    m_rootWidget = new QWidget(parent);
    m_callbackContext = new QObject(m_rootWidget);
    m_rootWidget->setProperty("screenshotStyleEditorRoot", true);
    m_rootWidget->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto* rootLayout = new QHBoxLayout(m_rootWidget);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(kEditorItemSpacing);
    layout->addWidget(m_rootWidget);
    return rootLayout;
}

void ScreenshotToolPaletteStyleEditorComponent::finalizeRoot() {
    if (m_rootWidget == nullptr || m_rootWidget->layout() == nullptr) {
        return;
    }
    auto* layout = static_cast<QBoxLayout*>(m_rootWidget->layout());
    int referenceWidth = 0;
    int visibleItems = 0;
    for (int index = 0; index < layout->count(); ++index) {
        QLayoutItem* item = layout->itemAt(index);
        if (item == nullptr || item->widget() == nullptr) {
            continue;
        }
        const int itemWidth = screenshotToolbarReferenceWidth(item->widget());
        referenceWidth += itemWidth > 0 ? itemWidth : item->widget()->sizeHint().width();
        ++visibleItems;
    }
    referenceWidth += std::max(0, visibleItems - 1) * kEditorItemSpacing;
    stampScreenshotToolbarReferenceWidth(m_rootWidget, referenceWidth);
}

void ScreenshotToolPaletteStyleEditorComponent::refreshRootMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (!screenshotToolPaletteMetricsApplyTo(metrics, m_rootWidget) ||
        m_rootWidget->layout() == nullptr) {
        return;
    }
    m_rootWidget->layout()->setSpacing(qMax(0, qRound(kEditorItemSpacing * metrics.physicalScale)));
    m_rootWidget->layout()->invalidate();
}

void ScreenshotToolPaletteStyleEditorComponent::releaseRoot() {
    delete m_callbackContext.data();
    m_callbackContext.clear();
    m_rootWidget = nullptr;
}

ScreenshotToolPaletteStyleEditorComponent::~ScreenshotToolPaletteStyleEditorComponent() {
    releaseRoot();
}

void ScreenshotToolPaletteColorEditor::build(QBoxLayout* layout, QWidget* parent, QObject* receiver,
                                             const ScreenshotToolPaletteColorEditorConfig& config,
                                             const QColor& initialColor,
                                             const std::function<void(const QColor&)>& commitColor,
                                             const std::function<void(const QColor&)>& previewColor,
                                             const ScreenshotToolPaletteEditorServices& services,
                                             const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("style.add_color_editor");
    if (layout == nullptr || parent == nullptr || receiver == nullptr) {
        return;
    }

    layout = createRoot(layout, parent);
    parent = rootWidget();
    receiver = callbackContext();
    if (layout == nullptr) {
        return;
    }

    m_commitColor = std::make_shared<std::function<void(const QColor&)>>(commitColor);
    m_previewColor = std::make_shared<std::function<void(const QColor&)>>(previewColor);
    m_handlingChange = std::make_shared<bool>(false);
    m_setRenderingStyle = config.setRenderingStyle;

    m_picker = createScreenshotToolPaletteColorPicker(parent, config.accessibleName, initialColor,
                                                      config.alphaEnabled, config.observePopup,
                                                      services, receiver);
    if (!config.pickerObjectName.isEmpty()) {
        m_picker->setObjectName(config.pickerObjectName);
    }
    m_trigger = createScreenshotToolPaletteColorPickerTrigger(m_picker, config.accessibleName,
                                                              initialColor, metrics);
    if (!config.triggerObjectName.isEmpty()) {
        m_trigger->setObjectName(config.triggerObjectName);
    }
    layout->addWidget(m_picker);

    QObject::connect(
        m_picker, &adqt::widgets::AdColorPicker::popupOpening, receiver,
        [this, metrics = popupButtonMetrics(metrics)]() { ensureRenderingStyleContent(metrics); });

    QObject::connect(m_picker, &adqt::widgets::AdColorPicker::valueChanged, receiver,
                     [handlingChange = m_handlingChange, commit = m_commitColor,
                      preview = m_previewColor,
                      trigger = m_trigger](const adqt::widgets::AdColorValue& value) {
                         const auto updateTrigger = [trigger](const QColor& color) {
                             if (trigger != nullptr) {
                                 trigger->setSwatchColor(color);
                             }
                         };
                         if (value.isSolid() && value.solidColor.isValid()) {
                             updateTrigger(value.solidColor);
                         }
                         if (preview != nullptr && *preview) {
                             dispatchColorChange(handlingChange, *preview, value);
                         } else if (commit != nullptr) {
                             dispatchColorChange(handlingChange, *commit, value);
                         }
                     });
    QObject::connect(m_picker, &adqt::widgets::AdColorPicker::editingFinished, receiver,
                     [handlingChange = m_handlingChange, commit = m_commitColor,
                      preview = m_previewColor](const adqt::widgets::AdColorValue& value) {
                         if (preview != nullptr && *preview && commit != nullptr) {
                             dispatchColorChange(handlingChange, *commit, value);
                         }
                     });

    m_presets.build(
        layout, parent, receiver, config.presetValues, config.presetTooltip, initialColor,
        [callback = m_commitColor](const QColor& color) {
            if (callback != nullptr && *callback) {
                (*callback)(color);
            }
        },
        metrics, config.presetSource);
    finalizeRoot();
}

void ScreenshotToolPaletteColorEditor::update(const QColor& color, bool mixed) {
    if (m_picker != nullptr) {
        const auto current = m_picker->value();
        if (!current.isSolid() || current.solidColor != color) {
            const QSignalBlocker blocker(m_picker);
            m_picker->setValue(adqt::widgets::AdColorValue::solid(color));
        }
    }
    if (m_trigger != nullptr) {
        m_trigger->setSwatchColor(color);
    }
    m_presets.update(color, mixed);
}

void ScreenshotToolPaletteColorEditor::rebind(
    const ScreenshotToolPaletteColorEditorConfig& config,
    const std::function<void(const QColor&)>& commitColor,
    const std::function<void(const QColor&)>& previewColor) {
    m_setRenderingStyle = config.setRenderingStyle;
    updateRenderingStyle(SnowCanvasStrokeRenderingStyle::Architect, false, false);
    if (m_commitColor != nullptr) {
        *m_commitColor = commitColor;
    }
    if (m_previewColor != nullptr) {
        *m_previewColor = previewColor;
    }
    if (m_picker != nullptr) {
        configureStylePopupTrigger(m_picker, config.accessibleName);
        m_picker->setObjectName(config.pickerObjectName);
    }
    if (m_trigger != nullptr) {
        configureStylePopupTrigger(m_trigger, config.accessibleName);
        m_trigger->setObjectName(config.triggerObjectName);
    }
    m_presets.rebind(config.presetValues, config.presetTooltip, config.presetSource);
}

void ScreenshotToolPaletteColorEditor::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    refreshRootMetrics(metrics);
    refreshScreenshotToolPaletteColorPickerMetrics(m_picker, metrics);
    m_presets.refreshMetrics(metrics);
}

void ScreenshotToolPaletteColorEditor::resetPopupMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    ensurePickerPopupScope(m_picker, metrics);
}

void ScreenshotToolPaletteColorEditor::release() {
    m_picker = nullptr;
    m_trigger = nullptr;
    m_presets.clear();
    m_setRenderingStyle = {};
    m_renderingStyleRow = nullptr;
    m_renderingStyleButtons.clear();
    m_commitColor.reset();
    m_previewColor.reset();
    m_handlingChange.reset();
    releaseRoot();
}

void ScreenshotToolPaletteColorEditor::ensureRenderingStyleContent(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (!m_setRenderingStyle || m_renderingStyleRow != nullptr)
        return;
    auto popup = createColorPickerPopupContent(
        m_picker, QStringLiteral("screenshotSerialNumberColorPopup"), metrics);
    auto row =
        addColorPickerPopupRow(popup, QStringLiteral("screenshotStrokeRenderingStyles"), metrics);
    m_renderingStyleRow = row.widget;
    for (auto style :
         {SnowCanvasStrokeRenderingStyle::Architect, SnowCanvasStrokeRenderingStyle::Artist,
          SnowCanvasStrokeRenderingStyle::Cartoonist}) {
        auto* button = new StrokeRenderingStylePreviewButton(style, row.widget);
        configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
        button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
        button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
        configureScreenshotToolPaletteTooltip(
            button, style == SnowCanvasStrokeRenderingStyle::Artist       ? "Artist"
                    : style == SnowCanvasStrokeRenderingStyle::Cartoonist ? "Cartoonist"
                                                                          : "Architect");
        row.layout->addWidget(button);
        m_renderingStyleButtons.push_back(button);
        QObject::connect(button, &adqt::widgets::AdButton::clicked, callbackContext(),
                         [this, style]() {
                             if (m_renderingStyleEnabled && m_setRenderingStyle)
                                 m_setRenderingStyle(style);
                         });
    }
    row.layout->addStretch(1);
    updateRenderingStyle(m_renderingStyle, m_renderingStyleMixed, m_renderingStyleEnabled);
    m_picker->setPopupContent(popup.widget);
}

void ScreenshotToolPaletteColorEditor::updateRenderingStyle(SnowCanvasStrokeRenderingStyle style,
                                                            bool mixed, bool enabled) {
    m_renderingStyle = style;
    m_renderingStyleMixed = mixed;
    m_renderingStyleEnabled = enabled && bool(m_setRenderingStyle);
    if (m_renderingStyleRow != nullptr)
        m_renderingStyleRow->setVisible(m_renderingStyleEnabled);
    for (int index = 0; index < m_renderingStyleButtons.size(); ++index)
        setScreenshotToolPaletteStyleButtonActive(m_renderingStyleButtons.at(index),
                                                  !mixed && index == static_cast<int>(style));
}

void ScreenshotToolPaletteStrokeEditor::build(
    QBoxLayout* layout, QWidget* parent, QObject* receiver,
    const ScreenshotToolPaletteStrokeEditorConfig& config, const QColor& initialColor,
    SnowCanvasStrokeStyle initialStyle, const std::function<void(const QColor&)>& setColor,
    const std::function<void(SnowCanvasStrokeStyle)>& setStyle,
    const ScreenshotToolPaletteEditorServices& services,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("style.add_stroke_editor");
    if (layout == nullptr || parent == nullptr || receiver == nullptr) {
        return;
    }

    layout = createRoot(layout, parent);
    parent = rootWidget();
    receiver = callbackContext();
    if (layout == nullptr) {
        return;
    }

    m_setColor = std::make_shared<std::function<void(const QColor&)>>(setColor);
    m_setStyle = std::make_shared<std::function<void(SnowCanvasStrokeStyle)>>(setStyle);
    m_handlingChange = std::make_shared<bool>(false);
    m_config = config;
    m_currentStyle = initialStyle;
    m_colorMixed = false;
    m_styleMixed = false;
    m_currentRenderingStyle = config.initialRenderingStyle;
    m_renderingStyleMixed = false;

    const ScreenshotToolPaletteButtonMetrics popupMetrics = popupButtonMetrics(metrics);
    m_styleValues = {
        SnowCanvasStrokeStyle::Solid,
        SnowCanvasStrokeStyle::Dashed,
        SnowCanvasStrokeStyle::Dotted,
    };
    m_picker = createScreenshotToolPaletteColorPicker(parent, config.accessibleName, initialColor,
                                                      true, false, services, receiver);
    m_trigger =
        createScreenshotToolPaletteColorPickerTrigger(m_picker, config.accessibleName, initialColor,
                                                      metrics, ColorPickerTrigger::Preview::Stroke);
    m_trigger->setStrokeStyle(initialStyle);

    QObject::connect(m_picker, &adqt::widgets::AdColorPicker::popupOpening, receiver,
                     [this, popupMetrics]() { ensurePopupContent(popupMetrics); });
    configureColorPickerMetrics(m_picker, metrics);
    layout->addWidget(m_picker);

    connectColorPickerChanges(m_picker, receiver, m_handlingChange,
                              [callback = m_setColor](const QColor& color) {
                                  if (callback != nullptr && *callback) {
                                      (*callback)(color);
                                  }
                              });

    m_colorPresets.build(
        layout, parent, receiver, config.colorValues, config.colorTooltip, initialColor,
        [callback = m_setColor](const QColor& color) {
            if (callback != nullptr && *callback) {
                (*callback)(color);
            }
        },
        metrics, config.presetSource);
    finalizeRoot();
}

void ScreenshotToolPaletteStrokeEditor::update(const QColor& color, SnowCanvasStrokeStyle style,
                                               bool colorMixed, bool styleMixed) {
    m_currentStyle = style;
    m_colorMixed = colorMixed;
    m_styleMixed = styleMixed;
    if (m_picker != nullptr) {
        const auto current = m_picker->value();
        if (!current.isSolid() || current.solidColor != color) {
            const QSignalBlocker blocker(m_picker);
            m_picker->setValue(adqt::widgets::AdColorValue::solid(color));
        }
    }
    if (m_trigger != nullptr) {
        m_trigger->setSwatchColor(color);
        m_trigger->setStrokeStyle(style);
        m_trigger->setMixed(colorMixed || styleMixed || m_renderingStyleMixed);
    }
    m_colorPresets.update(color, colorMixed);
    for (int index = 0; index < m_styleButtons.size() && index < m_styleValues.size(); ++index) {
        setScreenshotToolPaletteStyleButtonActive(m_styleButtons.at(index),
                                                  !styleMixed && m_styleValues.at(index) == style);
    }
}

void ScreenshotToolPaletteStrokeEditor::rebind(
    const ScreenshotToolPaletteStrokeEditorConfig& config,
    const std::function<void(const QColor&)>& setColor,
    const std::function<void(SnowCanvasStrokeStyle)>& setStyle) {
    if (m_setColor != nullptr) {
        *m_setColor = setColor;
    }
    if (m_setStyle != nullptr) {
        *m_setStyle = setStyle;
    }
    m_config = config;
    m_currentRenderingStyle = config.initialRenderingStyle;
    m_renderingStyleMixed = false;
    updateRenderingStyleRow();
    if (m_picker != nullptr) {
        configureStylePopupTrigger(m_picker, config.accessibleName);
        if (QWidget* popup = m_picker->popupContent()) {
            popup->setObjectName(config.popupObjectName);
            if (popup->layout() != nullptr && popup->layout()->count() > 0 &&
                popup->layout()->itemAt(0)->widget() != nullptr) {
                popup->layout()->itemAt(0)->widget()->setObjectName(config.styleRowObjectName);
            }
        }
    }
    if (m_trigger != nullptr) {
        configureStylePopupTrigger(m_trigger, config.accessibleName);
    }
    m_colorPresets.rebind(config.colorValues, config.colorTooltip, config.presetSource);
    for (int index = 0; index < m_styleButtons.size() && index < m_styleValues.size(); ++index) {
        const SnowCanvasStrokeStyle style = m_styleValues.at(index);
        configureScreenshotToolPaletteTooltip(
            m_styleButtons.at(index),
            config.styleTooltip
                ? config.styleTooltip(style)
                : ScreenshotToolPaletteTranslationText(QString::number(static_cast<int>(style))));
    }
}

void ScreenshotToolPaletteStrokeEditor::ensurePopupContent(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (m_picker == nullptr || m_picker->popupContent() != nullptr) {
        return;
    }
    ColorPickerPopupLayout popupContent =
        createColorPickerPopupContent(m_picker, m_config.popupObjectName, metrics);
    ColorPickerPopupLayout styleRow =
        addColorPickerPopupRow(popupContent, m_config.styleRowObjectName, metrics);
    for (SnowCanvasStrokeStyle style : std::as_const(m_styleValues)) {
        const ScreenshotToolPaletteTranslationText tooltip =
            m_config.styleTooltip
                ? m_config.styleTooltip(style)
                : ScreenshotToolPaletteTranslationText(QString::number(static_cast<int>(style)));
        auto* button =
            createScreenshotToolPaletteStrokeStyleButton(styleRow.widget, nullptr, style, metrics);
        configureScreenshotToolPaletteTooltip(button, tooltip);
        setScreenshotToolPaletteStyleButtonActive(button, !m_styleMixed && style == m_currentStyle);
        m_styleButtons.push_back(button);
        styleRow.layout->addWidget(button);
        QObject::connect(button, &adqt::widgets::AdButton::clicked, callbackContext(),
                         [callback = m_setStyle, style]() {
                             if (callback != nullptr && *callback) {
                                 (*callback)(style);
                             }
                         });
    }
    ColorPickerPopupLayout renderingRow = addColorPickerPopupRow(
        styleRow, QStringLiteral("screenshotStrokeRenderingStyles"), metrics);
    renderingRow.layout->setContentsMargins(colorPickerOptionSpacing(metrics), 0, 0, 0);
    m_renderingStyleRow = renderingRow.widget;
    const SnowCanvasStrokeRenderingStyle renderingStyles[] = {
        SnowCanvasStrokeRenderingStyle::Architect,
        SnowCanvasStrokeRenderingStyle::Artist,
        SnowCanvasStrokeRenderingStyle::Cartoonist,
    };
    for (const auto style : renderingStyles) {
        auto* button = new StrokeRenderingStylePreviewButton(style, renderingRow.widget);
        configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
        button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
        button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
        const char* source = style == SnowCanvasStrokeRenderingStyle::Artist       ? "Artist"
                             : style == SnowCanvasStrokeRenderingStyle::Cartoonist ? "Cartoonist"
                                                                                   : "Architect";
        configureScreenshotToolPaletteTooltip(button, source);
        m_renderingStyleButtons.push_back(button);
        renderingRow.layout->addWidget(button);
        QObject::connect(button, &adqt::widgets::AdButton::clicked, callbackContext(),
                         [this, style]() {
                             if (m_config.renderingStylesEnabled && m_config.setRenderingStyle) {
                                 m_config.setRenderingStyle(style);
                             }
                         });
    }
    styleRow.layout->addStretch(1);
    updateRenderingStyleRow();
    m_picker->setPopupContent(popupContent.widget);
}

void ScreenshotToolPaletteStrokeEditor::updateRenderingStyle(SnowCanvasStrokeRenderingStyle style,
                                                             bool mixed) {
    m_currentRenderingStyle = style;
    m_renderingStyleMixed = mixed;
    if (m_trigger != nullptr) {
        m_trigger->setMixed(m_colorMixed || m_styleMixed || mixed);
    }
    updateRenderingStyleRow();
}

void ScreenshotToolPaletteStrokeEditor::updateRenderingStyleRow() {
    if (m_renderingStyleRow == nullptr) {
        return;
    }
    m_renderingStyleRow->setVisible(m_config.renderingStylesEnabled);
    for (int index = 0; index < m_renderingStyleButtons.size(); ++index) {
        setScreenshotToolPaletteStyleButtonActive(
            m_renderingStyleButtons.at(index),
            !m_renderingStyleMixed && index == static_cast<int>(m_currentRenderingStyle));
    }
}

void ScreenshotToolPaletteStrokeEditor::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    refreshRootMetrics(metrics);
    refreshScreenshotToolPaletteColorPickerMetrics(m_picker, metrics);
    m_colorPresets.refreshMetrics(metrics);
}

void ScreenshotToolPaletteStrokeEditor::resetPopupMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    ensurePickerPopupScope(m_picker, metrics);
}

void ScreenshotToolPaletteStrokeEditor::release() {
    m_picker = nullptr;
    m_trigger = nullptr;
    m_colorPresets.clear();
    m_styleButtons.clear();
    m_styleValues.clear();
    m_renderingStyleRow = nullptr;
    m_renderingStyleButtons.clear();
    m_setColor.reset();
    m_setStyle.reset();
    m_handlingChange.reset();
    releaseRoot();
}

void ScreenshotToolPaletteFillEditor::build(
    QBoxLayout* layout, QWidget* parent, QObject* receiver,
    const ScreenshotToolPaletteFillEditorConfig& config, const QColor& initialColor,
    SnowCanvasFillStyle initialStyle, const std::function<void(const QColor&)>& setColor,
    const std::function<void(SnowCanvasFillStyle)>& setStyle,
    const ScreenshotToolPaletteEditorServices& services,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("style.add_fill_editor");
    if (layout == nullptr || parent == nullptr || receiver == nullptr) {
        return;
    }

    layout = createRoot(layout, parent);
    parent = rootWidget();
    receiver = callbackContext();
    if (layout == nullptr) {
        return;
    }

    m_setColor = std::make_shared<std::function<void(const QColor&)>>(setColor);
    m_setStyle = std::make_shared<std::function<void(SnowCanvasFillStyle)>>(setStyle);
    m_handlingChange = std::make_shared<bool>(false);
    m_config = config;
    m_currentColor = initialColor;
    m_colorMixed = false;

    const ScreenshotToolPaletteButtonMetrics popupMetrics = popupButtonMetrics(metrics);
    m_styleValues = {
        SnowCanvasFillStyle::Border,
        SnowCanvasFillStyle::Solid,
        SnowCanvasFillStyle::CrossLine,
        SnowCanvasFillStyle::Line,
    };
    m_picker = createScreenshotToolPaletteColorPicker(
        parent, config.accessibleName, initialColor, true, config.observePopup, services, receiver);
    m_trigger = createScreenshotToolPaletteColorPickerTrigger(
        m_picker, config.accessibleName, initialColor, metrics, ColorPickerTrigger::Preview::Fill);
    m_trigger->setNoFill(initialStyle == SnowCanvasFillStyle::Border);

    QObject::connect(m_picker, &adqt::widgets::AdColorPicker::popupOpening, receiver,
                     [this, popupMetrics]() { ensurePopupContent(popupMetrics); });
    configureColorPickerMetrics(m_picker, metrics);
    layout->addWidget(m_picker);

    connectColorPickerChanges(m_picker, receiver, m_handlingChange,
                              [callback = m_setColor](const QColor& color) {
                                  if (callback != nullptr && *callback) {
                                      (*callback)(color);
                                  }
                              });

    for (SnowCanvasFillStyle style : m_styleValues) {
        const ScreenshotToolPaletteTranslationText tooltip =
            config.styleTooltip
                ? config.styleTooltip(style)
                : ScreenshotToolPaletteTranslationText(QString::number(static_cast<int>(style)));
        auto* button = createScreenshotToolPaletteFillStyleButton(parent, nullptr, QColor(), style,
                                                                  false, metrics);
        configureScreenshotToolPaletteTooltip(button, tooltip);
        setScreenshotToolPaletteStyleButtonActive(button, style == initialStyle);
        m_styleButtons.push_back(button);
        layout->addWidget(button);
        QObject::connect(button, &adqt::widgets::AdButton::clicked, receiver,
                         [callback = m_setStyle, style]() {
                             if (callback != nullptr && *callback) {
                                 (*callback)(style);
                             }
                         });
    }
    finalizeRoot();
}

void ScreenshotToolPaletteFillEditor::update(const QColor& color, SnowCanvasFillStyle style,
                                             bool colorMixed, bool styleMixed) {
    m_currentColor = color;
    m_colorMixed = colorMixed;
    if (m_picker != nullptr) {
        const QSignalBlocker blocker(m_picker);
        m_picker->setValue(adqt::widgets::AdColorValue::solid(color));
    }
    if (m_trigger != nullptr) {
        m_trigger->setSwatchColor(color);
        m_trigger->setNoFill(!styleMixed && style == SnowCanvasFillStyle::Border);
        m_trigger->setMixed(colorMixed);
    }
    m_colorPresets.update(color, colorMixed);
    for (int index = 0; index < m_styleButtons.size() && index < m_styleValues.size(); ++index) {
        setScreenshotToolPaletteStyleButtonActive(m_styleButtons.at(index),
                                                  !styleMixed && m_styleValues.at(index) == style);
    }
}

void ScreenshotToolPaletteFillEditor::rebind(
    const ScreenshotToolPaletteFillEditorConfig& config,
    const std::function<void(const QColor&)>& setColor,
    const std::function<void(SnowCanvasFillStyle)>& setStyle) {
    if (m_setColor != nullptr) {
        *m_setColor = setColor;
    }
    if (m_setStyle != nullptr) {
        *m_setStyle = setStyle;
    }
    m_config = config;
    if (m_picker != nullptr) {
        configureStylePopupTrigger(m_picker, config.accessibleName);
        if (QWidget* popup = m_picker->popupContent()) {
            popup->setObjectName(config.popupObjectName);
            if (popup->layout() != nullptr && popup->layout()->count() > 0 &&
                popup->layout()->itemAt(0)->widget() != nullptr) {
                popup->layout()->itemAt(0)->widget()->setObjectName(config.presetRowObjectName);
            }
        }
    }
    if (m_trigger != nullptr) {
        configureStylePopupTrigger(m_trigger, config.accessibleName);
    }
    m_colorPresets.rebind(config.colorValues, config.colorTooltip, config.presetSource);
    for (int index = 0; index < m_styleButtons.size() && index < m_styleValues.size(); ++index) {
        const SnowCanvasFillStyle style = m_styleValues.at(index);
        configureScreenshotToolPaletteTooltip(
            m_styleButtons.at(index),
            config.styleTooltip
                ? config.styleTooltip(style)
                : ScreenshotToolPaletteTranslationText(QString::number(static_cast<int>(style))));
    }
}

void ScreenshotToolPaletteFillEditor::ensurePopupContent(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (m_picker == nullptr || m_picker->popupContent() != nullptr) {
        return;
    }
    ColorPickerPopupLayout popupContent =
        createColorPickerPopupContent(m_picker, m_config.popupObjectName, metrics);
    ColorPickerPopupLayout presetRow =
        addColorPickerPopupRow(popupContent, m_config.presetRowObjectName, metrics);
    m_colorPresets.build(
        presetRow.layout, presetRow.widget, rootWidget(), m_config.colorValues,
        m_config.colorTooltip, m_currentColor,
        [callback = m_setColor](const QColor& color) {
            if (callback != nullptr && *callback) {
                (*callback)(color);
            }
        },
        metrics, m_config.presetSource);
    m_colorPresets.update(m_currentColor, m_colorMixed);
    presetRow.layout->addStretch(1);
    m_picker->setPopupContent(popupContent.widget);
}

void ScreenshotToolPaletteFillEditor::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    refreshRootMetrics(metrics);
    refreshScreenshotToolPaletteColorPickerMetrics(m_picker, metrics);
    for (FillStylePreviewButton* button : m_styleButtons) {
        if (!screenshotToolPaletteMetricsApplyTo(metrics, button)) {
            continue;
        }
        configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
    }
}

void ScreenshotToolPaletteFillEditor::resetPopupMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    ensurePickerPopupScope(m_picker, metrics);
}

void ScreenshotToolPaletteFillEditor::release() {
    m_picker = nullptr;
    m_trigger = nullptr;
    m_colorPresets.clear();
    m_styleButtons.clear();
    m_styleValues.clear();
    m_setColor.reset();
    m_setStyle.reset();
    m_handlingChange.reset();
    releaseRoot();
}

void ScreenshotToolPaletteWidthColorEditor::build(
    QBoxLayout* layout, QWidget* parent, QObject* receiver,
    const ScreenshotToolPaletteWidthColorEditorConfig& config, double initialWidth,
    const QColor& initialColor, const std::function<void(double)>& setWidth,
    const std::function<void(const QColor&)>& setColor,
    const ScreenshotToolPaletteEditorServices& services,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("style.add_width_color_editor");
    if (layout == nullptr || parent == nullptr || receiver == nullptr) {
        return;
    }

    layout = createRoot(layout, parent);
    parent = rootWidget();
    receiver = callbackContext();
    if (layout == nullptr) {
        return;
    }

    m_setWidth = setWidth;
    m_setColor = std::make_shared<std::function<void(const QColor&)>>(setColor);
    m_handlingChange = std::make_shared<bool>(false);
    m_config = config;
    const QString accessibleName = QString::fromUtf8(config.accessibleName);
    m_picker = createScreenshotToolPaletteColorPicker(parent, accessibleName, initialColor, true,
                                                      config.observePopup, services, receiver);

    m_trigger = createScreenshotToolPaletteColorPickerTrigger(
        m_picker, accessibleName, initialColor, metrics, ColorPickerTrigger::Preview::Outline);

    const ScreenshotToolPaletteButtonMetrics popupMetrics = popupButtonMetrics(metrics);
    QObject::connect(m_picker, &adqt::widgets::AdColorPicker::popupOpening, receiver,
                     [this, popupMetrics]() { ensurePopupContent(popupMetrics); });
    configureColorPickerMetrics(m_picker, metrics);
    layout->addWidget(m_picker);

    connectColorPickerChanges(m_picker, receiver, m_handlingChange,
                              [callback = m_setColor](const QColor& color) {
                                  if (callback != nullptr && *callback) {
                                      (*callback)(color);
                                  }
                              });
    update(initialWidth, initialColor, false, false);
    finalizeRoot();
}

void ScreenshotToolPaletteWidthColorEditor::update(double width, const QColor& color,
                                                   bool widthMixed, bool colorMixed) {
    const bool widthChanged = width != m_currentWidth || widthMixed != m_widthMixed;
    const bool colorChanged = color != m_currentColor || colorMixed != m_colorMixed;
    m_currentWidth = width;
    m_currentColor = color;
    m_widthMixed = widthMixed;
    m_colorMixed = colorMixed;
    if (colorChanged && m_picker != nullptr) {
        const QSignalBlocker blocker(m_picker);
        m_picker->setValue(adqt::widgets::AdColorValue::solid(color));
        m_picker->setProperty("mixed", colorMixed);
    }
    if (m_trigger != nullptr) {
        m_trigger->setSwatchColor(color);
        m_trigger->setStrokeWidth(width);
        m_trigger->setMixed(widthMixed || colorMixed);
    }
    if (widthChanged)
        m_widthEditor.update(width, widthMixed);
    if (colorChanged)
        m_colorButtons.update(color, colorMixed);
}

void ScreenshotToolPaletteWidthColorEditor::updatePreviewFill(const QColor& color, bool mixed) {
    if (m_trigger != nullptr) {
        m_trigger->setPreviewFillColor(mixed ? QColor{} : color);
    }
}

void ScreenshotToolPaletteWidthColorEditor::rebind(
    const ScreenshotToolPaletteWidthColorEditorConfig& config,
    const std::function<void(double)>& setWidth,
    const std::function<void(const QColor&)>& setColor) {
    m_setWidth = setWidth;
    if (m_setColor != nullptr) {
        *m_setColor = setColor;
    }
    m_config = config;
    const QString accessibleName = QString::fromUtf8(config.accessibleName);
    if (m_picker != nullptr) {
        configureStylePopupTrigger(m_picker, accessibleName);
        if (QWidget* popup = m_picker->popupContent()) {
            popup->setObjectName(config.popupObjectName);
            if (popup->layout() != nullptr && popup->layout()->count() >= 2) {
                if (popup->layout()->itemAt(0)->widget() != nullptr) {
                    popup->layout()->itemAt(0)->widget()->setObjectName(config.widthRowObjectName);
                }
                if (popup->layout()->itemAt(1)->widget() != nullptr) {
                    popup->layout()->itemAt(1)->widget()->setObjectName(config.colorRowObjectName);
                }
            }
        }
    }
    if (m_trigger != nullptr) {
        configureStylePopupTrigger(m_trigger, accessibleName);
    }
    if (m_widthEditor.summary()) {
        m_widthEditor.rebind(widthPresetConfig(), {}, m_setWidth);
        configureStylePopupTrigger(m_widthEditor.summary(), accessibleName);
    }
    m_colorButtons.rebind(config.colorValues, config.colorTooltip, config.presetSource);
}

void ScreenshotToolPaletteWidthColorEditor::ensurePopupContent(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (m_picker == nullptr || m_picker->popupContent() != nullptr) {
        return;
    }
    ColorPickerPopupLayout popupContent =
        createColorPickerPopupContent(m_picker, m_config.popupObjectName, metrics);
    ColorPickerPopupLayout widthRow =
        addColorPickerPopupRow(popupContent, m_config.widthRowObjectName, metrics);
    m_widthEditor.buildInRow(widthRow.layout, widthRow.widget, callbackContext(),
                             widthPresetConfig(), m_currentWidth, m_setWidth, metrics);
    auto* summary = m_widthEditor.summary();
    configureStylePopupTrigger(summary, QString::fromUtf8(m_config.accessibleName));
    summary->installEventFilter(new OutlineWidthWheelFilter(callbackContext(), [this](int steps) {
        const auto setWidth = m_setWidth;
        setWidth(m_currentWidth + steps);
    }));
    if (m_widthMixed)
        m_widthEditor.update(m_currentWidth, true);
    widthRow.layout->addStretch(1);

    ColorPickerPopupLayout colorRow =
        addColorPickerPopupRow(popupContent, m_config.colorRowObjectName, metrics);
    m_colorButtons.build(
        colorRow.layout, colorRow.widget, callbackContext(), m_config.colorValues,
        m_config.colorTooltip, m_currentColor,
        [callback = m_setColor](const QColor& color) {
            if (callback != nullptr && *callback) {
                (*callback)(color);
            }
        },
        metrics, m_config.presetSource);
    m_colorButtons.update(m_currentColor, m_colorMixed);
    colorRow.layout->addStretch(1);
    m_picker->setPopupContent(popupContent.widget);
}

ScreenshotToolPaletteNumericPresetEditorConfig
ScreenshotToolPaletteWidthColorEditor::widthPresetConfig() const {
    ScreenshotToolPaletteNumericPresetEditorConfig config;
    config.summaryObjectName = QStringLiteral("screenshotOutlineWidthSummary");
    config.values = m_config.widthValues;
    config.presetTooltip = [source = m_config.widthPresetTooltip](int, double width) {
        return ScreenshotToolPaletteTranslationText(source).arg(width, 0, 'g', 3);
    };
    config.strokePreview = true;
    return config;
}

void ScreenshotToolPaletteWidthColorEditor::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    refreshRootMetrics(metrics);
    refreshScreenshotToolPaletteColorPickerMetrics(m_picker, metrics);
}

void ScreenshotToolPaletteWidthColorEditor::resetPopupMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    ensurePickerPopupScope(m_picker, metrics);
}

void ScreenshotToolPaletteWidthColorEditor::release() {
    m_picker = nullptr;
    m_trigger = nullptr;
    m_widthEditor.release();
    m_colorButtons.clear();
    m_setWidth = {};
    m_setColor.reset();
    m_handlingChange.reset();
    releaseRoot();
}

void ScreenshotToolPaletteNumericPresetEditor::build(
    QBoxLayout* layout, QWidget* parent, QObject* receiver,
    const ScreenshotToolPaletteNumericPresetEditorConfig& config, double initialValue,
    const std::function<void()>& cycleValue, const std::function<void(double)>& setValue,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("style.add_numeric_preset_editor");
    if (layout == nullptr || parent == nullptr || receiver == nullptr) {
        return;
    }

    layout = createRoot(layout, parent);
    parent = rootWidget();
    receiver = callbackContext();
    if (layout == nullptr) {
        return;
    }

    buildInRow(layout, parent, receiver, config, initialValue, setValue, metrics);
    m_cycleValue = std::make_shared<std::function<void()>>(cycleValue);
    QObject::connect(m_summary, &adqt::widgets::AdButton::clicked, receiver,
                     [callback = m_cycleValue]() {
                         if (*callback)
                             (*callback)();
                     });
    finalizeRoot();
}

void ScreenshotToolPaletteNumericPresetEditor::buildInRow(
    QBoxLayout* layout, QWidget* parent, QObject* receiver,
    const ScreenshotToolPaletteNumericPresetEditorConfig& config, double initialValue,
    const std::function<void(double)>& setValue,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    m_setValue = std::make_shared<std::function<void(double)>>(setValue);

    m_values = config.values;
    m_summary =
        config.strokePreview
            ? static_cast<adqt::widgets::AdButton*>(createScreenshotToolPaletteStrokeWidthButton(
                  parent, nullptr, initialValue, true, metrics))
            : static_cast<adqt::widgets::AdButton*>(createScreenshotToolPaletteNumericValueButton(
                  parent, nullptr, initialValue, config.suffix, metrics));
    if (!config.summaryObjectName.isEmpty()) {
        m_summary->setObjectName(config.summaryObjectName);
    }
    auto slider = config.slider;
    slider.commit = setValue;
    bindScreenshotToolPaletteNumericSlider(m_summary, slider);
    layout->addWidget(m_summary);

    for (int index = 0; index < m_values.size(); ++index) {
        const double value = m_values.at(index);
        const ScreenshotToolPaletteTranslationText tooltip =
            config.presetTooltip ? config.presetTooltip(index, value)
                                 : ScreenshotToolPaletteTranslationText(QString::number(value));
        adqt::widgets::AdButton* button = nullptr;
        if (config.strokePreview) {
            button = createScreenshotToolPaletteStrokeWidthButton(parent, nullptr, value, false,
                                                                  metrics);
        } else {
            button = createScreenshotToolPaletteStyleActionButton(
                parent, nullptr,
                config.presetIcon ? config.presetIcon(index) : adqt::icons::IconRef(), metrics);
        }
        configureScreenshotToolPaletteTooltip(button, tooltip);
        if (config.presetObjectName) {
            button->setObjectName(config.presetObjectName(value));
        }
        m_presets.push_back(button);
        layout->addWidget(button);
        QObject::connect(button, &adqt::widgets::AdButton::clicked, receiver,
                         [callback = m_setValue, value]() {
                             if (callback != nullptr && *callback) {
                                 (*callback)(value);
                             }
                         });
    }
    update(initialValue, false);
}

void ScreenshotToolPaletteNumericPresetEditor::update(double value, bool mixed) {
    if (auto* strokeSummary = dynamic_cast<StrokeWidthPreviewButton*>(m_summary)) {
        strokeSummary->setStrokeWidth(value);
        strokeSummary->setActiveStrokeWidth(true);
        strokeSummary->setMixed(mixed);
    } else if (auto* numericSummary = dynamic_cast<NumericValuePreviewButton*>(m_summary)) {
        numericSummary->setValue(value);
        numericSummary->setMixed(mixed);
    }
    for (int index = 0; index < m_presets.size() && index < m_values.size(); ++index) {
        const bool active = !mixed && qFuzzyCompare(m_values.at(index) + 1.0, value + 1.0);
        setScreenshotToolPaletteStyleButtonActive(m_presets.at(index), active);
        if (auto* strokeButton = dynamic_cast<StrokeWidthPreviewButton*>(m_presets.at(index))) {
            strokeButton->setStrokeWidth(m_values.at(index));
            strokeButton->setActiveStrokeWidth(active);
        }
    }
}

void ScreenshotToolPaletteNumericPresetEditor::rebind(
    const ScreenshotToolPaletteNumericPresetEditorConfig& config,
    const std::function<void()>& cycleValue, const std::function<void(double)>& setValue) {
    if (m_cycleValue != nullptr) {
        *m_cycleValue = cycleValue;
    }
    if (m_setValue != nullptr) {
        *m_setValue = setValue;
    }
    if (m_summary != nullptr) {
        auto slider = config.slider;
        slider.commit = setValue;
        bindScreenshotToolPaletteNumericSlider(m_summary, slider);
        m_summary->setObjectName(config.summaryObjectName);
    }
    for (int index = 0; index < m_presets.size() && index < m_values.size(); ++index) {
        const double value = m_values.at(index);
        configureScreenshotToolPaletteTooltip(
            m_presets.at(index),
            config.presetTooltip ? config.presetTooltip(index, value)
                                 : ScreenshotToolPaletteTranslationText(QString::number(value)));
        m_presets.at(index)->setObjectName(config.presetObjectName ? config.presetObjectName(value)
                                                                   : QString());
    }
}

void ScreenshotToolPaletteNumericPresetEditor::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    refreshRootMetrics(metrics);
    if (screenshotToolPaletteMetricsApplyTo(metrics, m_summary)) {
        configureScreenshotToolPaletteStyleButton(m_summary, nullptr, metrics);
    }
    for (adqt::widgets::AdButton* button : m_presets) {
        if (!screenshotToolPaletteMetricsApplyTo(metrics, button)) {
            continue;
        }
        configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
    }
}

void ScreenshotToolPaletteNumericPresetEditor::release() {
    m_summary = nullptr;
    m_presets.clear();
    m_values.clear();
    m_cycleValue.reset();
    m_setValue.reset();
    releaseRoot();
}

namespace {
void ensureFontFamily(QStandardItemModel* model, const QString& family, bool loaded) {
    if (model == nullptr || family.isEmpty() || family == QStringLiteral("__mixed__")) {
        return;
    }
    for (int row = 0; row < model->rowCount(); ++row) {
        if (model->index(row, 0).data(adqt::widgets::AdSelect::DefaultValueRole).toString() ==
            family) {
            return;
        }
    }
    auto* item = new QStandardItem(family);
    item->setData(family, adqt::widgets::AdSelect::DefaultValueRole);
    if (loaded) {
        const ScreenshotToolPaletteTranslationText unavailableText =
            ScreenshotToolPaletteTranslationText("%1 (unavailable)").arg(family);
        item->setText(unavailableText.translated());
        setScreenshotToolPaletteItemTranslationSource(item, unavailableText);
        item->setEnabled(false);
    } else {
        item->setData(family, adqt::widgets::AdSelect::DefaultLabelRole);
        item->setData(QFont(family), Qt::FontRole);
    }
    model->appendRow(item);
}

QStandardItemModel* createFontFamilyModel(QObject* parent, const QString& current, bool loaded) {
    auto* model = new QStandardItemModel(parent);
    const auto appendFont = [model](const QString& label, const char* source, const QString& value,
                                    bool enabled, bool preview) {
        auto* item = new QStandardItem(label);
        if (source != nullptr) {
            setScreenshotToolPaletteItemTranslationSource(item, source);
        } else {
            item->setData(label, adqt::widgets::AdSelect::DefaultLabelRole);
        }
        item->setData(value, adqt::widgets::AdSelect::DefaultValueRole);
        item->setEnabled(enabled);
        if (preview && !value.isEmpty()) {
            item->setData(QFont(value), Qt::FontRole);
        }
        model->appendRow(item);
    };
    appendFont(QStringLiteral("Default"), "Default", QString(), true, false);
    appendFont(QStringLiteral("Mixed"), "Mixed", QStringLiteral("__mixed__"), false, false);
    if (loaded) {
        for (const QString& family : screenshotToolPaletteFontFamilies()) {
            appendFont(family, nullptr, family, true, true);
        }
    }
    ensureFontFamily(model, current, loaded);
    return model;
}
} // namespace

void ScreenshotToolPaletteFontEditor::build(QBoxLayout* layout, QWidget* parent, QObject* receiver,
                                            const ScreenshotToolPaletteFontEditorConfig& config,
                                            double initialSize, const QString& initialFamily,
                                            const std::function<void()>& cycleSize,
                                            const std::function<void(double)>& setSize,
                                            const std::function<void(const QString&)>& setFamily,
                                            const ScreenshotToolPaletteEditorServices& services,
                                            const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("style.add_font_editor");
    if (layout == nullptr || parent == nullptr || receiver == nullptr) {
        return;
    }

    layout = createRoot(layout, parent);
    parent = rootWidget();
    receiver = callbackContext();
    if (layout == nullptr) {
        return;
    }

    m_cycleSize = std::make_shared<std::function<void()>>(cycleSize);
    m_setSize = std::make_shared<std::function<void(double)>>(setSize);
    m_setFamily = std::make_shared<std::function<void(const QString&)>>(setFamily);

    m_sizeValues = config.sizeValues;
    m_sizeSummary = createScreenshotToolPaletteNumericValueButton(parent, nullptr, initialSize,
                                                                  QStringLiteral("px"), metrics);
    if (!config.summaryObjectName.isEmpty()) {
        m_sizeSummary->setObjectName(config.summaryObjectName);
    }
    auto slider = config.slider;
    slider.commit = setSize;
    bindScreenshotToolPaletteNumericSlider(m_sizeSummary, slider);
    layout->addWidget(m_sizeSummary);
    QObject::connect(m_sizeSummary, &adqt::widgets::AdButton::clicked, receiver,
                     [callback = m_cycleSize]() {
                         if (callback != nullptr && *callback) {
                             (*callback)();
                         }
                     });

    for (int index = 0; index < m_sizeValues.size(); ++index) {
        const double value = m_sizeValues.at(index);
        const ScreenshotToolPaletteTranslationText tooltip =
            config.presetTooltip ? config.presetTooltip(index, value)
                                 : ScreenshotToolPaletteTranslationText(QString::number(value));
        auto* button = createScreenshotToolPaletteStyleActionButton(
            parent, nullptr, style_presets::sizePresetIcon(index), metrics);
        configureScreenshotToolPaletteTooltip(button, tooltip);
        m_sizePresets.push_back(button);
        layout->addWidget(button);
        QObject::connect(button, &adqt::widgets::AdButton::clicked, receiver,
                         [callback = m_setSize, value]() {
                             if (callback != nullptr && *callback) {
                                 (*callback)(value);
                             }
                         });
    }

    ScreenshotToolPaletteSelectEditorConfig selectConfig;
    selectConfig.accessibleName = config.accessibleName;
    selectConfig.placeholder = QStringLiteral("Font family");
    selectConfig.searchEnabled = true;
    const ScreenshotToolPaletteSelectEditor selectEditor =
        createScreenshotToolPaletteSelectEditor(parent, selectConfig, metrics);
    m_familySelect = selectEditor.select;
    if (config.observePopup) {
        observePopupLifecycle(m_familySelect, services, receiver);
    }
    configureStylePopupTrigger(m_familySelect, config.accessibleName);
    m_familySelect->setSortComparator(
        [](const adqt::widgets::AdSelect::Option& lhs, const adqt::widgets::AdSelect::Option& rhs) {
            const bool lhsIsDefault = lhs.value.toString().isEmpty();
            const bool rhsIsDefault = rhs.value.toString().isEmpty();
            if (lhsIsDefault != rhsIsDefault) {
                return lhsIsDefault;
            }
            return QString::compare(lhs.label, rhs.label, Qt::CaseInsensitive) < 0;
        });

    m_fontFamiliesLoaded = std::make_shared<bool>(false);
    m_familySelect->setModel(createFontFamilyModel(m_familySelect, initialFamily, false));
    QObject::connect(m_familySelect, &adqt::widgets::AdSelect::popupOpening, receiver,
                     [select = m_familySelect, loaded = m_fontFamiliesLoaded]() {
                         if (*loaded) {
                             return;
                         }
                         *loaded = true;
                         const QSignalBlocker blocker(select);
                         const QVariant current =
                             select->currentData(adqt::widgets::AdSelect::DefaultValueRole);
                         // Populate before attaching: each live insertion resets and sorts the
                         // selector's proxy model, turning first-open loading into repeated
                         // full-list rebuilds.
                         auto* previousModel = select->model();
                         select->setModel(createFontFamilyModel(select, current.toString(), true));
                         select->setCurrentValue(current);
                         previousModel->deleteLater();
                     });
    m_familySelect->setCurrentData(initialFamily, adqt::widgets::AdSelect::DefaultValueRole);
    layout->addWidget(m_familySelect);
    QObject::connect(m_familySelect, &adqt::widgets::AdSelect::selected, receiver,
                     [callback = m_setFamily](const QVariant& value, const QString&) {
                         if (callback != nullptr && *callback &&
                             value.toString() != QStringLiteral("__mixed__")) {
                             (*callback)(value.toString());
                         }
                     });
    finalizeRoot();
}

void ScreenshotToolPaletteFontEditor::update(double size, const QString& family, bool sizeMixed,
                                             bool familyMixed, quint32 groups, quint32 sizeGroup,
                                             quint32 familyGroup) {
    if ((groups & sizeGroup) != 0) {
        if (m_sizeSummary != nullptr) {
            m_sizeSummary->setValue(size);
            m_sizeSummary->setMixed(sizeMixed);
        }
        for (int index = 0; index < m_sizePresets.size() && index < m_sizeValues.size(); ++index) {
            setScreenshotToolPaletteStyleButtonActive(
                m_sizePresets.at(index),
                !sizeMixed && qFuzzyCompare(m_sizeValues.at(index) + 1.0, size + 1.0));
        }
    }

    if ((groups & familyGroup) == 0 || m_familySelect == nullptr) {
        return;
    }

    const QSignalBlocker blocker(m_familySelect);
    auto* model = qobject_cast<QStandardItemModel*>(m_familySelect->model());
    if (model != nullptr && m_fontFamiliesLoaded != nullptr) {
        if (!*m_fontFamiliesLoaded) {
            model->removeRows(2, model->rowCount() - 2);
        }
        if (!familyMixed) {
            ensureFontFamily(model, family, *m_fontFamiliesLoaded);
        }
    }
    m_familySelect->setCurrentData(familyMixed ? QVariant(QStringLiteral("__mixed__"))
                                               : QVariant(family),
                                   adqt::widgets::AdSelect::DefaultValueRole);
}

void ScreenshotToolPaletteFontEditor::rebind(const ScreenshotToolPaletteFontEditorConfig& config,
                                             const std::function<void()>& cycleSize,
                                             const std::function<void(double)>& setSize,
                                             const std::function<void(const QString&)>& setFamily) {
    if (m_familySelect != nullptr) {
        m_familySelect->setEnabled(true);
    }
    if (m_cycleSize != nullptr) {
        *m_cycleSize = cycleSize;
    }
    if (m_setSize != nullptr) {
        *m_setSize = setSize;
    }
    if (m_setFamily != nullptr) {
        *m_setFamily = setFamily;
    }
    if (m_sizeSummary != nullptr) {
        auto slider = config.slider;
        slider.commit = setSize;
        bindScreenshotToolPaletteNumericSlider(m_sizeSummary, slider);
        m_sizeSummary->setObjectName(config.summaryObjectName);
    }
    for (int index = 0; index < m_sizePresets.size() && index < m_sizeValues.size(); ++index) {
        const double value = m_sizeValues.at(index);
        configureScreenshotToolPaletteTooltip(
            m_sizePresets.at(index),
            config.presetTooltip ? config.presetTooltip(index, value)
                                 : ScreenshotToolPaletteTranslationText(QString::number(value)));
    }
    configureStylePopupTrigger(m_familySelect, config.accessibleName);
}

void ScreenshotToolPaletteFontEditor::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    refreshRootMetrics(metrics);
    const auto applies = [&metrics](const QWidget* widget) {
        return screenshotToolPaletteMetricsApplyTo(metrics, widget);
    };
    if (applies(m_sizeSummary)) {
        configureScreenshotToolPaletteStyleButton(m_sizeSummary, nullptr, metrics);
    }
    for (adqt::widgets::AdButton* button : m_sizePresets) {
        if (applies(button)) {
            configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
        }
    }
    ScreenshotToolPaletteSelectEditor selectEditor;
    selectEditor.select = m_familySelect;
    configureScreenshotToolPaletteSelectEditor(selectEditor, metrics);
}

void ScreenshotToolPaletteFontEditor::release() {
    m_sizeSummary = nullptr;
    m_sizePresets.clear();
    m_sizeValues.clear();
    m_familySelect = nullptr;
    m_cycleSize.reset();
    m_setSize.reset();
    m_setFamily.reset();
    m_fontFamiliesLoaded.reset();
    releaseRoot();
}

namespace {
// Presentation-only ID: the More segment never represents a distance unit edit.
constexpr int kDistanceMoreId = 1000;
} // namespace

void ScreenshotToolPaletteDistanceUnitEditor::build(
    QBoxLayout* layout, QWidget* parent, const Commit& commit,
    const ScreenshotToolPaletteEditorServices& services,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (layout == nullptr || parent == nullptr)
        return;
    auto* rootLayout = createRoot(layout, parent);
    rebind(commit);
    namespace unitIcons = snow_shot::presentation::icons::custom::outlined;
    ScreenshotToolPaletteRadioEditorConfig config;
    config.objectName = QStringLiteral("screenshotDistanceUnitButtonGroup");
    config.useButtonMetrics = true;
    config.options = {
        {static_cast<int>(SnowCanvasDistanceUnit::Mm),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "mm"), unitIcons::DistanceUnitMm()},
        {static_cast<int>(SnowCanvasDistanceUnit::Cm),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "cm"), unitIcons::DistanceUnitCm()},
        {static_cast<int>(SnowCanvasDistanceUnit::M),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "m"), unitIcons::DistanceUnitM()},
        {static_cast<int>(SnowCanvasDistanceUnit::Km),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "km"), unitIcons::DistanceUnitKm()},
        {kDistanceMoreId, {}, adqt::icons::antd::outlined::More()},
    };
    const auto editor = createScreenshotToolPaletteRadioEditor(rootWidget(), config, metrics);
    rootLayout->addWidget(editor.container);
    m_group = editor.group;
    auto* more = m_group->button(kDistanceMoreId);
    more->setObjectName(QStringLiteral("screenshotDistanceMoreUnitsButton"));
    m_options = {
        {static_cast<int>(SnowCanvasDistanceUnit::Px),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "px"), unitIcons::DistanceUnitPx()},
        {static_cast<int>(SnowCanvasDistanceUnit::Pt),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "pt"), unitIcons::DistanceUnitPt()},
        {static_cast<int>(SnowCanvasDistanceUnit::In),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "in"), unitIcons::DistanceUnitIn()},
        {static_cast<int>(SnowCanvasDistanceUnit::Ft),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "ft"), unitIcons::DistanceUnitFt()},
        {static_cast<int>(SnowCanvasDistanceUnit::Um),
         QT_TRANSLATE_NOOP("ScreenshotToolPalette", "μm"), unitIcons::DistanceUnitUm()},
    };
    m_popover = new adqt::widgets::AdPopover(more);
    observePopupLifecycle(m_popover, services, callbackContext());
    m_popover->setSourceWidget(more);
    m_popover->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
    m_popover->setPlacement(adqt::widgets::AdPopover::Placement::Bottom);
    m_popover->setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    m_popover->setArrowVisible(true);
    m_popover->setContentMargins(QMargins(8, 8, 8, 8));
    const auto popupMetrics = popupButtonMetrics(metrics);
    m_popover->setContentFactory(
        [this, popupMetrics, context = QPointer<QObject>(callbackContext())]() -> QWidget* {
            return context != nullptr ? createPopupContent(popupMetrics) : nullptr;
        },
        adqt::widgets::AdPopover::FactoryContentLifetime::Retained);
    QObject::connect(m_group, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                     callbackContext(), [this](int id) {
                         if (id != kDistanceMoreId && id >= 0 && m_commit)
                             m_commit(static_cast<SnowCanvasDistanceUnit>(id));
                         // Restore authoritative selection even when More is clicked or an
                         // edit is rejected. Hovering/clicking More cannot select a unit.
                         update(m_unit, m_mixed);
                     });
    update(m_unit, m_mixed);
    finalizeRoot();
}

void ScreenshotToolPaletteDistanceUnitEditor::rebind(const Commit& commit) {
    m_commit = commit;
}

std::optional<SnowCanvasDistanceUnit> ScreenshotToolPaletteDistanceUnitEditor::nextUnit() const {
    if (!m_group || !m_commit)
        return std::nullopt;

    QList<int> units;
    for (auto* button : screenshotToolPaletteRadioOptions(m_group)) {
        const int id = m_group->id(button);
        if (id != kDistanceMoreId) {
            units.append(id);
        } else {
            for (const auto& option : m_options)
                units.append(option.value);
        }
    }
    if (units.size() < 2)
        return std::nullopt;

    const qsizetype current = m_mixed ? -1 : units.indexOf(static_cast<int>(m_unit));
    return static_cast<SnowCanvasDistanceUnit>(units.at((current + 1) % units.size()));
}

bool ScreenshotToolPaletteDistanceUnitEditor::canCycleUnit() const {
    return nextUnit().has_value();
}

bool ScreenshotToolPaletteDistanceUnitEditor::cycleUnit() {
    const auto unit = nextUnit();
    if (!unit)
        return false;
    const auto commit = m_commit;
    commit(*unit);
    return true;
}

QWidget* ScreenshotToolPaletteDistanceUnitEditor::createPopupContent(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("screenshotDistanceMoreUnitsContent"));
    auto* layout = new QHBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(colorPickerOptionSpacing(metrics));
    for (const auto& option : m_options) {
        auto* button =
            createScreenshotToolPaletteStyleActionButton(content, nullptr, option.icon, metrics);
        configureScreenshotToolPaletteTooltip(button, option.tooltip);
        layout->addWidget(button);
        m_buttons.push_back(button);
        QObject::connect(button, &adqt::widgets::AdButton::clicked, callbackContext(),
                         [this, unit = static_cast<SnowCanvasDistanceUnit>(option.value)]() {
                             if (m_commit)
                                 m_commit(unit);
                             m_popover->hide();
                         });
    }
    update(m_unit, m_mixed);
    return content;
}

void ScreenshotToolPaletteDistanceUnitEditor::update(SnowCanvasDistanceUnit unit, bool mixed) {
    m_unit = unit;
    m_mixed = mixed;
    const int value = static_cast<int>(unit);
    if (m_group != nullptr) {
        const QSignalBlocker blocker(m_group);
        m_group->setCheckedId(mixed                               ? -1
                              : m_group->button(value) != nullptr ? value
                                                                  : kDistanceMoreId);
    }
    for (int index = 0; index < m_buttons.size(); ++index)
        setScreenshotToolPaletteStyleButtonActive(m_buttons.at(index),
                                                  !mixed && m_options.at(index).value == value);
}

void ScreenshotToolPaletteDistanceUnitEditor::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_group, metrics, true);
    refreshRootMetrics(metrics);
    resetPopupMetrics(metrics);
}

void ScreenshotToolPaletteDistanceUnitEditor::resetPopupMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    static_cast<void>(metrics);
    for (auto* button : m_buttons)
        ensurePopupControlScope(button->parentWidget());
}

void ScreenshotToolPaletteDistanceUnitEditor::release() {
    m_commit = {};
    m_group = nullptr;
    m_popover = nullptr;
    m_options.clear();
    m_buttons.clear();
    releaseRoot();
}

void ScreenshotToolPaletteIconOptionEditor::build(
    QBoxLayout* layout, QWidget* parent, QObject* receiver,
    const ScreenshotToolPaletteIconOptionEditorConfig& config, int initialValue,
    const std::function<void(int)>& setValue, const ScreenshotToolPaletteEditorServices& services,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("style.add_icon_option_editor");
    if (layout == nullptr || parent == nullptr || receiver == nullptr || config.options.isEmpty()) {
        return;
    }

    layout = createRoot(layout, parent);
    parent = rootWidget();
    receiver = callbackContext();
    if (layout == nullptr) {
        return;
    }

    m_setValue = std::make_shared<std::function<void(int)>>(setValue);
    m_config = config;
    m_options = config.options;
    m_currentValue = initialValue;
    m_mixed = false;

    const auto initialOption =
        std::find_if(config.options.cbegin(), config.options.cend(),
                     [initialValue](const ScreenshotToolPaletteIconOption& option) {
                         return option.value == initialValue;
                     });
    const adqt::icons::IconRef initialIcon = initialOption != config.options.cend()
                                                 ? initialOption->icon
                                                 : config.options.constFirst().icon;
    const QByteArray triggerTooltip = config.triggerTooltip.toUtf8();
    m_trigger = createScreenshotToolPaletteIconValuePreviewTrigger(
        parent, triggerTooltip.constData(), initialIcon, metrics);
    configureStylePopupTrigger(m_trigger, config.accessibleName);
    layout->addWidget(m_trigger);

    m_popover = new adqt::widgets::AdPopover(m_trigger);
    if (config.observePopup) {
        observePopupLifecycle(m_popover, services, receiver);
    }
    m_popover->setSourceWidget(m_trigger);
    m_popover->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
    m_popover->setPlacement(adqt::widgets::AdPopover::Placement::Bottom);
    m_popover->setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    m_popover->setArrowVisible(true);
    m_popover->setContentMargins(QMargins(8, 8, 8, 8));
    if (config.minimizeTitleWidth) {
        m_popover->setTitleMinimumWidth(0);
    }
    const ScreenshotToolPaletteButtonMetrics popupMetrics = popupButtonMetrics(metrics);
    m_popover->setContentFactory(
        [this, popupMetrics, context = QPointer<QObject>(receiver)]() -> QWidget* {
            return context != nullptr ? createPopupContent(popupMetrics) : nullptr;
        },
        adqt::widgets::AdPopover::FactoryContentLifetime::Retained);
    finalizeRoot();
}

QWidget* ScreenshotToolPaletteIconOptionEditor::createPopupContent(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (m_popover == nullptr) {
        return nullptr;
    }
    auto* content = new QWidget();
    QLayout* optionLayout = nullptr;
    QGridLayout* gridLayout = nullptr;
    if (m_config.gridColumnCount > 0) {
        gridLayout = new QGridLayout(content);
        optionLayout = gridLayout;
    } else {
        optionLayout = new QHBoxLayout(content);
    }
    optionLayout->setContentsMargins(0, 0, 0, 0);
    optionLayout->setSpacing(colorPickerOptionSpacing(metrics));

    for (int index = 0; index < m_options.size(); ++index) {
        const ScreenshotToolPaletteIconOption& option = m_options.at(index);
        auto* button =
            createScreenshotToolPaletteStyleActionButton(content, nullptr, option.icon, metrics);
        configureScreenshotToolPaletteTooltip(button, option.tooltip);
        setScreenshotToolPaletteStyleButtonActive(button,
                                                  !m_mixed && option.value == m_currentValue);
        m_buttons.push_back(button);
        if (gridLayout != nullptr) {
            gridLayout->addWidget(button, index / m_config.gridColumnCount,
                                  index % m_config.gridColumnCount);
        } else {
            static_cast<QHBoxLayout*>(optionLayout)->addWidget(button);
        }
        QObject::connect(button, &adqt::widgets::AdButton::clicked, callbackContext(),
                         [popover = QPointer<adqt::widgets::AdPopover>(m_popover),
                          callback = m_setValue, value = option.value]() {
                             if (callback != nullptr && *callback) {
                                 (*callback)(value);
                             }
                             if (popover != nullptr) {
                                 popover->hide();
                             }
                         });
    }
    return content;
}

void ScreenshotToolPaletteIconOptionEditor::update(int value, bool mixed) {
    m_currentValue = value;
    m_mixed = mixed;
    const auto currentOption = std::find_if(
        m_options.cbegin(), m_options.cend(),
        [value](const ScreenshotToolPaletteIconOption& option) { return option.value == value; });
    if (m_trigger != nullptr) {
        if (currentOption != m_options.cend()) {
            m_trigger->setValueIconRef(currentOption->icon);
        }
        m_trigger->setMixed(mixed);
    }
    for (int index = 0; index < m_buttons.size() && index < m_options.size(); ++index) {
        setScreenshotToolPaletteStyleButtonActive(m_buttons.at(index),
                                                  !mixed && m_options.at(index).value == value);
    }
}

void ScreenshotToolPaletteIconOptionEditor::rebind(
    const ScreenshotToolPaletteIconOptionEditorConfig& config,
    const std::function<void(int)>& setValue) {
    if (m_setValue != nullptr) {
        *m_setValue = setValue;
    }
    m_config = config;
    m_options = config.options;
    configureStylePopupTrigger(m_trigger, config.accessibleName);
    for (int index = 0; index < m_buttons.size() && index < config.options.size(); ++index) {
        configureScreenshotToolPaletteTooltip(m_buttons.at(index),
                                              config.options.at(index).tooltip);
    }
}

void ScreenshotToolPaletteIconOptionEditor::refreshMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    refreshRootMetrics(metrics);
    if (screenshotToolPaletteMetricsApplyTo(metrics, m_trigger)) {
        configureScreenshotToolPaletteIconValuePreviewTrigger(m_trigger, metrics);
    }
    for (adqt::widgets::AdButton* button : m_buttons) {
        ensurePopupControlScope(button->parentWidget());
    }
}

void ScreenshotToolPaletteIconOptionEditor::resetPopupMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    static_cast<void>(metrics);
    for (adqt::widgets::AdButton* button : m_buttons) {
        ensurePopupControlScope(button->parentWidget());
    }
}

void ScreenshotToolPaletteIconOptionEditor::release() {
    m_trigger = nullptr;
    m_popover = nullptr;
    m_buttons.clear();
    m_options.clear();
    m_setValue.reset();
    releaseRoot();
}

ScreenshotToolPaletteNumericPresetEditorConfig
screenshotToolPaletteSizePresetEditorConfig(const QString& summaryObjectName,
                                            const char* presetTooltipPattern) {
    ScreenshotToolPaletteNumericPresetEditorConfig config;
    config.summaryObjectName = summaryObjectName;
    config.suffix = QStringLiteral("px");
    config.values = style_presets::sizePresetValues();
    config.presetTooltip = [presetTooltipPattern](int index, double value) {
        return style_presets::sizePresetTooltip(presetTooltipPattern, index, value);
    };
    config.presetIcon = [](int index) { return style_presets::sizePresetIcon(index); };
    return config;
}

const QStringList& screenshotToolPaletteFontFamilies() {
    return applicationFontFamilies();
}

} // namespace snow_shot::presentation
