#include "screenshottoolpalettebuttons.h"

#include "snow_shot/presentation/components/icons/iconrenderutils.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/components/pointerhoverevents.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "snow_shot/presentation/styles/thememanager.h"

#include "widgets/control_scale.h"
#include "widgets/radio.h"
#include "widgets/radio_button_group.h"
#include "widgets/popover.h"
#include "widgets/detail/qt_tooltip_bridge.h"
#include "widgets/select.h"
#include "widgets/slider.h"

#include <QAbstractButton>
#include <QApplication>
#include <QBoxLayout>
#include <QCoreApplication>
#include <QEvent>
#include <QFontMetrics>
#include <QGridLayout>
#include <QLabel>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QLineEdit>
#include <QPaintEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QSignalBlocker>
#include <QSize>
#include <QTimer>
#include <QWheelEvent>
#include <QSizePolicy>
#include <QStandardItemModel>
#include <QVariant>
#include <QWidget>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <utility>

ScreenshotToolPaletteTranslationText::ScreenshotToolPaletteTranslationText(const char* sourceText)
    : source(QString::fromUtf8(sourceText != nullptr ? sourceText : "")) {}

ScreenshotToolPaletteTranslationText::ScreenshotToolPaletteTranslationText(
    const QString& sourceText)
    : source(sourceText) {}

QString ScreenshotToolPaletteTranslationText::translated() const {
    if (source.isEmpty()) {
        return QString();
    }

    const QByteArray sourceUtf8 = source.toUtf8();
    QString translated =
        QCoreApplication::translate("ScreenshotToolPalette", sourceUtf8.constData());
    for (const QString& argument : arguments) {
        translated = translated.arg(argument);
    }
    return translated;
}

ScreenshotToolPaletteTranslationText
ScreenshotToolPaletteTranslationText::arg(const QString& value) const {
    ScreenshotToolPaletteTranslationText result(*this);
    result.arguments.push_back(value);
    return result;
}

ScreenshotToolPaletteTranslationText
ScreenshotToolPaletteTranslationText::arg(double value, int fieldWidth, char format,
                                          int precision) const {
    Q_UNUSED(fieldWidth);
    return arg(QString::number(value, format, precision));
}

namespace {
constexpr const char* kTooltipSourceProperty = "snowShotTranslationTooltipSource";
constexpr const char* kTooltipArgumentsProperty = "snowShotTranslationTooltipArguments";
constexpr const char* kAccessibleNameSourceProperty = "snowShotTranslationAccessibleNameSource";
constexpr const char* kAccessibleNameArgumentsProperty =
    "snowShotTranslationAccessibleNameArguments";
constexpr const char* kPlaceholderSourceProperty = "snowShotTranslationPlaceholderSource";
constexpr const char* kPlaceholderArgumentsProperty = "snowShotTranslationPlaceholderArguments";
constexpr int kItemTranslationSourceRole = Qt::UserRole + 1001;
constexpr int kItemTranslationContextRole = Qt::UserRole + 1002;
constexpr int kItemTranslationArgumentsRole = Qt::UserRole + 1003;
constexpr const char* kTranslationContext = "ScreenshotToolPalette";

class NumericSliderBinding final : public QObject {
  public:
    explicit NumericSliderBinding(QWidget* trigger) : QObject(trigger), m_trigger(trigger) {
        trigger->installEventFilter(this);
        auto* popup = new adqt::widgets::AdPopover(this);
        m_popup = popup;
        popup->setSourceWidget(trigger);
        popup->setPlacement(adqt::widgets::AdPopover::Placement::Bottom);
        popup->setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
        popup->setArrowVisible(false);
        popup->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
        popup->setContentFactory([this] { return createContent(); });
        connect(popup, &adqt::widgets::AdPopover::popupOpening, this, [this] { opening(); });
        connect(popup, &adqt::widgets::AdPopover::visibleChanged, this,
                [this](bool visible) { visibilityChanged(visible); });
    }

    void configure(const ScreenshotToolPaletteNumericSliderConfig& config) {
        const QPointer<NumericSliderBinding> guard(this);
        close();
        if (!guard)
            return;
        const bool rowCountChanged = m_config.bottomRow.has_value() != config.bottomRow.has_value();
        m_config = config;
        if (rowCountChanged && m_popup->contentWidget()) {
            m_popup->setContentFactory([this] { return createContent(); });
            if (!guard)
                return;
        }
        m_trigger->setProperty("screenshotNumericSliderTrigger", true);
        m_trigger->setProperty(kTooltipSourceProperty, QVariant());
        m_trigger->setProperty(kTooltipArgumentsProperty, QVariant());
        m_trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, false);
        m_trigger->setToolTip({});
        setScreenshotToolPaletteAccessibleNameSource(m_trigger, config.label);
        m_popup->setPlacementAvoidanceWidget(config.mainToolbar);
        refreshLabels();
        sync();
    }

    void sync() {
        if (m_dragRow || m_finishing)
            return;
        syncRow(m_primary);
        if (m_config.bottomRow)
            syncRow(m_bottom);
    }

    void cancel() {
        auto* row = std::exchange(m_dragRow, nullptr);
        if (!row)
            return;
        m_dragAccepted = false;
        m_finishing = true;
        const QPointer<NumericSliderBinding> guard(this);
        if (row->slider) {
            const QSignalBlocker blocker(row->slider);
            row->slider->cancelPointerDrag();
        }
        const bool changed = std::exchange(m_changed, false);
        if (changed)
            render(*row, m_start, m_startMixed);
        const auto& config = rowConfig(*row);
        if (changed && config.cancelPreview)
            config.cancelPreview();
        if (!guard)
            return;
        m_finishing = false;
        setHoverHeld(false);
        sync();
    }

    void close() {
        const QPointer<NumericSliderBinding> guard(this);
        cancel();
        if (!guard)
            return;
        if (m_popup)
            m_popup->hide();
        if (guard)
            setHover(false);
    }

  private:
    struct Row {
        QPointer<QLabel> label;
        QPointer<adqt::widgets::AdSlider> slider;
    };

    const ScreenshotToolPaletteNumericSliderRowConfig& rowConfig(const Row& row) const {
        if (&row == &m_primary)
            return m_config;
        return *m_config.bottomRow;
    }

    QWidget* createContent() {
        auto* content = new QWidget;
        content->setObjectName(QStringLiteral("screenshotNumericSliderRow"));
        auto* layout = new QGridLayout(content);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setHorizontalSpacing(12);
        layout->setVerticalSpacing(6);
        layout->setColumnStretch(0, 1);
        createRow(m_primary, 0, *layout, content);
        if (m_config.bottomRow)
            createRow(m_bottom, 1, *layout, content);
        refreshLabels();
        sync();
        auto* scope = new adqt::widgets::AdControlScaleScope(content, content);
        scope->applyCurrentScaleToSubtree(content);
        return content;
    }

    void createRow(Row& row, int index, QGridLayout& layout, QWidget* content) {
        const auto& config = rowConfig(row);
        row.label = new QLabel(content);
        row.label->setObjectName(QStringLiteral("screenshotNumericSliderLabel"));
        layout.addWidget(row.label, index, 0);
        auto* slider = new adqt::widgets::AdSlider(content);
        row.slider = slider;
        slider->setObjectName(config.objectName.isEmpty()
                                  ? QStringLiteral("screenshotNumericSlider")
                                  : config.objectName);
        slider->setFixedWidth(180);
        slider->setMinimumHeight(24);
        slider->setFocusPolicy(Qt::NoFocus);
        slider->setTracking(false);
        slider->setWheelEnabled(false);
        slider->setTooltipEnabled(bool(config.tooltipFormatter));
        if (config.tooltipFormatter)
            slider->setTooltipFormatter(config.tooltipFormatter);
        slider->installEventFilter(this);
        layout.addWidget(slider, index, 1);
        connect(slider, &adqt::widgets::AdSlider::sliderPressed, this, [this, &row] {
            if (m_dragRow == &row) {
                m_dragAccepted = true;
                const double position = row.slider->sliderPosition();
                if (!qFuzzyCompare(position + 1.0, m_thumbStart + 1.0))
                    preview(row, position);
            }
        });
        connect(slider, &adqt::widgets::AdSlider::sliderPositionChanged, this,
                [this, &row](double value) {
                    if (m_dragRow == &row && m_dragAccepted)
                        preview(row, value);
                });
        connect(slider, &adqt::widgets::AdSlider::sliderReleased, this, [this, &row] {
            if (m_dragRow == &row)
                release(row);
        });
        connect(slider, &adqt::widgets::AdSlider::valueChanged, this, [this, &row](double value) {
            const auto& settings = rowConfig(row);
            if (!m_dragRow && !m_finishing && visible() && settings.commit)
                settings.commit(normalize(settings, value));
        });
    }

    void syncRow(const Row& row) {
        if (!row.slider)
            return;
        const auto& config = rowConfig(row);
        const QSignalBlocker blocker(row.slider);
        row.slider->setRange(config.minimum, config.maximum);
        const double value = std::clamp(rowValue(row), config.minimum, config.maximum);
        // Off-grid values can come from existing annotations. Preserve the
        // starting thumb position and quantize only deliberate movement.
        row.slider->setSingleStep(
            qFuzzyCompare(value + 1.0, normalize(config, value) + 1.0) ? config.step : 0.0);
        row.slider->setValue(value);
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        const auto type = event->type();
        if (watched == m_trigger) {
            const QPointer<NumericSliderBinding> guard(this);
            if (type == QEvent::LanguageChange)
                refreshLabels();
            if (m_config.hoverChanged) {
                if (snow_shot::presentation::pointerHoverPositionWithin(m_trigger, event))
                    setHover(true);
                else if ((type == QEvent::Leave || type == QEvent::HoverLeave) && !visible())
                    setHover(false);
            }
            if (!guard)
                return true;
            if (type == QEvent::Hide ||
                (type == QEvent::EnabledChange && !m_trigger->isEnabled())) {
                close();
                return !guard;
            }
        }
        if (m_dragRow && (type == QEvent::KeyPress || type == QEvent::ShortcutOverride) &&
            static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
            if (type == QEvent::KeyPress)
                close();
            event->accept();
            return true;
        }
        Row* row = watched == m_primary.slider  ? &m_primary
                   : watched == m_bottom.slider ? &m_bottom
                                                : nullptr;
        if (!row)
            return false;
        if (type == QEvent::Wheel) {
            auto* wheel = static_cast<QWheelEvent*>(event);
            const auto& routeWheel = rowConfig(*row).wheel;
            if (m_dragRow || (routeWheel && routeWheel(m_trigger, wheel))) {
                wheel->accept();
                return true;
            }
        } else if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick) {
            if (static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton &&
                m_trigger->isEnabled() && !m_dragRow) {
                m_start = m_candidate = rowValue(*row);
                m_thumbStart = row->slider->sliderPosition();
                m_startMixed = row == &m_primary && triggerMixed();
                m_dragRow = row;
                setHoverHeld(true);
                qApp->installEventFilter(this);
            }
        } else if (type == QEvent::UngrabMouse || type == QEvent::Hide) {
            if (m_dragRow == row)
                QTimer::singleShot(0, this, [this, row] {
                    if (m_dragRow == row)
                        cancel();
                });
        }
        return false;
    }

    void opening() {
        sync();
        if (m_config.popupInteractionChanged)
            m_config.popupInteractionChanged(m_popup, true);
    }

    void visibilityChanged(bool visible) {
        const QPointer<NumericSliderBinding> guard(this);
        if (!visible)
            cancel();
        if (!guard)
            return;
        if (!visible && m_config.popupInteractionChanged)
            m_config.popupInteractionChanged(m_popup, false);
        if (guard)
            setHover(visible);
    }

    void setHover(bool hover) {
        if (m_hover != hover) {
            m_hover = hover;
            if (m_config.hoverChanged)
                m_config.hoverChanged(hover);
        }
    }

    void setHoverHeld(bool held) {
        if (!held)
            qApp->removeEventFilter(this);
        if (m_popup)
            m_popup->setHoverCloseHeld(held);
    }

    bool visible() const {
        return m_popup && m_popup->isVisible();
    }

    void refreshLabels() {
        const QString label = refreshLabel(m_primary);
        m_trigger->setAccessibleName(label);
        if (m_config.bottomRow)
            refreshLabel(m_bottom);
    }

    QString refreshLabel(const Row& row) const {
        const QString text =
            ScreenshotToolPaletteTranslationText(rowConfig(row).label).translated();
        if (row.label)
            row.label->setText(text);
        if (row.slider)
            row.slider->setAccessibleName(text);
        return text;
    }

    static double normalize(const ScreenshotToolPaletteNumericSliderRowConfig& config,
                            double value) {
        return std::clamp(config.minimum +
                              std::round((value - config.minimum) / config.step) * config.step,
                          config.minimum, config.maximum);
    }

    double rowValue(const Row& row) const {
        const auto& config = rowConfig(row);
        return config.readValue ? config.readValue() : triggerValue();
    }

    double triggerValue() const {
        if (auto* button = dynamic_cast<StrokeWidthPreviewButton*>(m_trigger))
            return button->strokeWidth();
        if (auto* button = dynamic_cast<NumericValuePreviewButton*>(m_trigger))
            return button->value();
        if (auto* button = dynamic_cast<IconNumericValuePreviewButton*>(m_trigger))
            return button->value();
        return m_config.minimum;
    }

    bool triggerMixed() const {
        if (auto* button = dynamic_cast<StrokeWidthPreviewButton*>(m_trigger))
            return button->mixed();
        if (auto* button = dynamic_cast<NumericValuePreviewButton*>(m_trigger))
            return button->mixed();
        if (auto* button = dynamic_cast<IconNumericValuePreviewButton*>(m_trigger))
            return button->mixed();
        return false;
    }

    void render(const Row& row, double value, bool mixed) {
        if (&row != &m_primary)
            return;
        if (auto* stroke = dynamic_cast<StrokeWidthPreviewButton*>(m_trigger)) {
            stroke->setStrokeWidth(value);
            stroke->setMixed(mixed);
        } else if (auto* numeric = dynamic_cast<NumericValuePreviewButton*>(m_trigger)) {
            numeric->setValue(value);
            numeric->setMixed(mixed);
        } else if (auto* icon = dynamic_cast<IconNumericValuePreviewButton*>(m_trigger)) {
            icon->setValue(value);
            icon->setMixed(mixed);
        }
    }

    void preview(Row& row, double raw) {
        const auto& config = rowConfig(row);
        const double value =
            qFuzzyCompare(raw + 1.0, m_start + 1.0) ? m_start : normalize(config, raw);
        if (qFuzzyCompare(value + 1.0, m_candidate + 1.0))
            return;
        m_candidate = value;
        m_changed = true;
        render(row, value, false);
        if (config.preview) {
            const QPointer<NumericSliderBinding> guard(this);
            if (!config.preview(value) && guard)
                cancel();
        }
    }

    void release(Row& row) {
        m_dragRow = nullptr;
        m_dragAccepted = false;
        m_finishing = true;
        const QPointer<NumericSliderBinding> guard(this);
        const bool changed = std::exchange(m_changed, false);
        const double value = m_candidate;
        const bool commit = changed && (m_startMixed || !qFuzzyCompare(value + 1.0, m_start + 1.0));
        const auto& config = rowConfig(row);
        if (changed)
            render(row, m_start, m_startMixed);
        bool current = true;
        if (commit && config.finishPreview)
            current = config.finishPreview();
        else if (changed && !commit && config.cancelPreview)
            config.cancelPreview();
        if (!guard)
            return;
        if (commit && current && config.commit)
            config.commit(value);
        if (!guard)
            return;
        m_finishing = false;
        setHoverHeld(false);
        sync();
    }

    QWidget* m_trigger;
    QPointer<adqt::widgets::AdPopover> m_popup;
    ScreenshotToolPaletteNumericSliderConfig m_config;
    Row m_primary;
    Row m_bottom;
    Row* m_dragRow = nullptr;
    double m_start = 0;
    double m_thumbStart = 0;
    double m_candidate = 0;
    bool m_startMixed = false;
    bool m_changed = false;
    bool m_dragAccepted = false;
    bool m_finishing = false;
    bool m_hover = false;
};

NumericSliderBinding* numericSliderBinding(const QWidget* trigger) {
    if (!trigger)
        return nullptr;
    for (QObject* child : trigger->children()) {
        if (auto* binding = dynamic_cast<NumericSliderBinding*>(child))
            return binding;
    }
    return nullptr;
}

QString translateSource(const QVariant& source, const QVariant& context,
                        const QVariant& arguments) {
    if (!source.isValid() || source.toString().isEmpty()) {
        return QString();
    }
    const QByteArray sourceUtf8 = source.toString().toUtf8();
    const QByteArray contextUtf8 = context.toString().isEmpty() ? QByteArray(kTranslationContext)
                                                                : context.toString().toUtf8();
    QString translated =
        QCoreApplication::translate(contextUtf8.constData(), sourceUtf8.constData());
    const QStringList formatArguments = arguments.toStringList();
    for (const QString& argument : formatArguments) {
        translated = translated.arg(argument);
    }
    return translated;
}

void setTranslationSource(QWidget* widget, const char* sourceProperty,
                          const char* argumentsProperty,
                          const ScreenshotToolPaletteTranslationText& text) {
    if (widget == nullptr || text.source.isEmpty()) {
        return;
    }
    widget->setProperty(sourceProperty, text.source);
    widget->setProperty(argumentsProperty, text.arguments);
}

constexpr int STYLE_ICON_SIZE = 18;
constexpr int STYLE_PREVIEW_ICON_SIZE = 22;
constexpr int CORNER_RADIUS_EDITOR_WIDTH = 56;
constexpr int WATERMARK_NUMERIC_EDITOR_WIDTH = 64;
constexpr int RECORDING_DELAY_EDITOR_WIDTH = 64;
constexpr int CORNER_RADIUS_ICON_TEXT_GAP = 6;
constexpr int STROKE_WIDTH_PREVIEW_HORIZONTAL_INSET = 6;
constexpr qreal STROKE_WIDTH_PREVIEW_VERTICAL_RESERVED = 16.0;
constexpr double DEFAULT_RECTANGLE_STROKE_WIDTH = 2.0;
constexpr double MIN_RECTANGLE_STROKE_WIDTH = 1.0;
constexpr double MAX_RECTANGLE_STROKE_WIDTH = 72.0;
constexpr const char* STYLE_RADIO_BASE_SIZE_PROPERTY = "snowShotStyleRadioBaseSize";
constexpr const char* STYLE_RADIO_BASE_ICON_SIZE_PROPERTY = "snowShotStyleRadioBaseIconSize";
constexpr const char* TOOLBAR_REFERENCE_WIDTH_PROPERTY = "snowShotToolbarReferenceWidth";

adqt::icons::IconStatePalette styleRadioIconPalette(const adqt::widgets::AdRadio* radio,
                                                    const adqt::icons::IconRef& iconRef) {
    adqt::icons::IconStatePalette palette;
    if (radio == nullptr || !adqt::icons::isValid(iconRef) || !iconRef.colors().isEmpty() ||
        adqt::icons::describeIcon(iconRef).colorModel != adqt::icons::IconColorModel::Monochrome) {
        return palette;
    }

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    const bool solid = radio->buttonStyle() == adqt::widgets::AdRadio::ButtonStyle::Solid;
    const QColor checkedNormal = solid ? scheme.map.colorWhite : scheme.map.colorPrimary;
    const QColor checkedActive = solid ? scheme.map.colorWhite : scheme.map.colorPrimaryHover;
    const QColor checkedSelected = solid ? scheme.map.colorWhite : scheme.map.colorPrimaryActive;
    palette.set(QIcon::Normal, QIcon::Off, adqt::icons::IconColors::primary(scheme.map.colorText));
    palette.set(QIcon::Active, QIcon::Off,
                adqt::icons::IconColors::primary(scheme.map.colorPrimary));
    palette.set(QIcon::Selected, QIcon::Off,
                adqt::icons::IconColors::primary(scheme.map.colorPrimary));
    palette.set(QIcon::Disabled, QIcon::Off,
                adqt::icons::IconColors::primary(scheme.map.colorTextQuaternary));
    palette.set(QIcon::Normal, QIcon::On, adqt::icons::IconColors::primary(checkedNormal));
    palette.set(QIcon::Active, QIcon::On, adqt::icons::IconColors::primary(checkedActive));
    palette.set(QIcon::Selected, QIcon::On, adqt::icons::IconColors::primary(checkedSelected));
    palette.set(QIcon::Disabled, QIcon::On,
                adqt::icons::IconColors::primary(scheme.map.colorTextQuaternary));
    return palette;
}

class StyleRadioIconBinding final : public QObject {
  public:
    StyleRadioIconBinding(adqt::widgets::AdRadio* radio, const adqt::icons::IconRef& iconRef)
        : QObject(radio), m_radio(radio), m_iconRef(iconRef) {
        const auto& themeManager = snow_shot::presentation::styles::ThemeManager::instance();
        connect(&themeManager, &snow_shot::presentation::styles::ThemeManager::themeChanged, this,
                [this](const snow_shot::presentation::styles::ThemeColorScheme&) { refresh(); });
        refresh();
    }

    void setIconRef(const adqt::icons::IconRef& iconRef) {
        m_iconRef = iconRef;
        refresh();
    }

  private:
    void refresh() {
        if (m_radio == nullptr) {
            return;
        }
        m_radio->setIcon(
            adqt::icons::makeIcon(m_iconRef, styleRadioIconPalette(m_radio, m_iconRef)));
    }

    QPointer<adqt::widgets::AdRadio> m_radio;
    adqt::icons::IconRef m_iconRef;
};

// Style-toolbar action buttons use the same theme-aware icon color as the
// rest of the toolbar.  Keeping the original ref here lets us reapply the
// color when the application theme changes.
class StyleButtonIconBinding final : public QObject {
  public:
    StyleButtonIconBinding(adqt::widgets::AdButton* button, const adqt::icons::IconRef& iconRef)
        : QObject(button), m_button(button), m_iconRef(iconRef) {
        const auto& themeManager = snow_shot::presentation::styles::ThemeManager::instance();
        connect(&themeManager, &snow_shot::presentation::styles::ThemeManager::themeChanged, this,
                [this](const snow_shot::presentation::styles::ThemeColorScheme&) { refresh(); });
        connect(m_button, &adqt::widgets::AdButton::buttonStyleChanged, this,
                [this](adqt::widgets::AdButton::ButtonStyle) { refresh(); });
        connect(m_button, &adqt::widgets::AdButton::accentRoleChanged, this,
                [this](adqt::widgets::AdButton::AccentRole) { refresh(); });
        m_button->installEventFilter(this);
        refresh();
    }

    void setIconRef(const adqt::icons::IconRef& iconRef) {
        m_iconRef = iconRef;
        refresh();
    }

    void setForcedDisabled(bool disabled) {
        if (m_forcedDisabled == disabled) {
            return;
        }
        m_forcedDisabled = disabled;
        refresh();
    }

  private:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == m_button && event != nullptr && event->type() == QEvent::EnabledChange) {
            refresh();
        }
        return QObject::eventFilter(watched, event);
    }

    void refresh() {
        if (m_button == nullptr) {
            return;
        }
        const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
        const bool solid = m_button->buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Solid;
        const bool primary = m_button->accentRole() == adqt::widgets::AdButton::AccentRole::Primary;
        const QColor disabled = scheme.map.colorTextQuaternary;
        const QColor normal =
            m_forcedDisabled
                ? disabled
                : (solid && primary ? scheme.map.colorWhite
                                    : (primary ? scheme.map.colorPrimary : scheme.map.colorText));
        const QColor active = m_forcedDisabled
                                  ? disabled
                                  : (solid && primary ? scheme.map.colorWhite
                                                      : (primary ? scheme.map.colorPrimaryHover
                                                                 : scheme.map.colorText));
        const QColor selected = m_forcedDisabled
                                    ? disabled
                                    : (solid && primary ? scheme.map.colorWhite
                                                        : (primary ? scheme.map.colorPrimaryActive
                                                                   : scheme.map.colorText));

        adqt::icons::IconStatePalette palette;
        palette.set(QIcon::Normal, QIcon::Off, adqt::icons::IconColors::primary(normal));
        palette.set(QIcon::Active, QIcon::Off, adqt::icons::IconColors::primary(active));
        palette.set(QIcon::Selected, QIcon::Off, adqt::icons::IconColors::primary(selected));
        palette.set(QIcon::Disabled, QIcon::Off, adqt::icons::IconColors::primary(disabled));
        const adqt::icons::IconRef displayedIcon =
            m_forcedDisabled ? snow_shot::presentation::icons::withPrimaryColor(m_iconRef, disabled)
                             : m_iconRef;
        m_button->setIconRef(displayedIcon);
        m_button->setIcon(adqt::icons::makeIcon(displayedIcon, palette));
    }

    QPointer<adqt::widgets::AdButton> m_button;
    adqt::icons::IconRef m_iconRef;
    bool m_forcedDisabled = false;
};

int scaledMetric(int value, qreal physicalScale) {
    return adqt::widgets::scaleControlMetric(value, physicalScale);
}

QColor strokeWidthPreviewColor(bool active) {
    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    QColor color = active ? scheme.map.colorPrimary : scheme.map.colorTextSecondary;
    if (!color.isValid()) {
        color = QColor(QStringLiteral("#262626"));
    }
    return color;
}

void drawCompactValueText(QPainter* painter, const QRect& rect, const QFont& baseFont,
                          const QString& text, const QColor& color, qreal physicalScale) {
    if (painter == nullptr) {
        return;
    }

    const int textInset = std::max(1, qRound(2.0 * physicalScale));
    const QRect textRect = rect.adjusted(textInset, 0, -textInset, 0);
    QFont textFont = baseFont;
    if (textFont.pointSizeF() > 0.0) {
        const qreal maxPointSize = std::max<qreal>(1.0, 9.0 * physicalScale);
        const qreal minPointSize = std::max<qreal>(1.0, 6.5 * physicalScale);
        textFont.setPointSizeF(std::min<qreal>(textFont.pointSizeF(), maxPointSize));
        while (textFont.pointSizeF() > minPointSize &&
               QFontMetrics(textFont).horizontalAdvance(text) > textRect.width()) {
            textFont.setPointSizeF(textFont.pointSizeF() - 0.5);
        }
    } else {
        int pixelSize = textFont.pixelSize();
        if (pixelSize <= 0) {
            pixelSize = 11;
        }
        const int maxPixelSize = std::max(1, qRound(11.0 * physicalScale));
        const int minPixelSize = std::max(1, qRound(8.0 * physicalScale));
        textFont.setPixelSize(std::min(pixelSize, maxPixelSize));
        while (textFont.pixelSize() > minPixelSize &&
               QFontMetrics(textFont).horizontalAdvance(text) > textRect.width()) {
            textFont.setPixelSize(textFont.pixelSize() - 1);
        }
    }

    painter->setFont(textFont);
    painter->setPen(color);
    painter->drawText(textRect, Qt::AlignCenter, text);
}

void drawFillStyleIcon(QPainter* painter, const QRectF& iconRect, SnowCanvasFillStyle fillStyle,
                       const QColor& color) {
    if (painter == nullptr || iconRect.isEmpty()) {
        return;
    }

    if (fillStyle == SnowCanvasFillStyle::Border) {
        const QPixmap icon = snow_shot::presentation::icons::renderTintedIconPixmap(
            snow_shot::presentation::icons::custom::outlined::FillBorder(),
            iconRect.size().toSize(), painter->device()->devicePixelRatioF(), color);
        painter->drawPixmap(iconRect.toRect(), icon);
        return;
    }

    painter->save();
    painter->translate(iconRect.topLeft());
    painter->scale(iconRect.width() / 20.0, iconRect.height() / 20.0);

    const QRectF shapeRect(2.625, 2.625, 14.75, 14.75);
    QPainterPath shape;
    shape.addRoundedRect(shapeRect, fillStyle == SnowCanvasFillStyle::Solid ? 2.284 : 3.254,
                         fillStyle == SnowCanvasFillStyle::Solid ? 2.284 : 3.254);

    QPen pen(color, 1.25);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter->setPen(pen);
    if (fillStyle == SnowCanvasFillStyle::Solid) {
        painter->fillPath(shape, color);
        painter->drawPath(shape);
        painter->restore();
        return;
    }

    painter->setBrush(Qt::NoBrush);
    painter->drawPath(shape);
    painter->save();
    painter->setClipPath(shape);
    if (fillStyle == SnowCanvasFillStyle::Line) {
        painter->drawLine(QPointF(2.258, 15.156), QPointF(15.156, 2.258));
        painter->drawLine(QPointF(7.324, 20.222), QPointF(20.222, 7.325));
        painter->drawLine(QPointF(-0.222, 12.675), QPointF(12.675, -0.222));
        painter->drawLine(QPointF(4.518, 18.118), QPointF(17.416, 5.220));
    } else {
        painter->drawLine(QPointF(2.426, 15.044), QPointF(15.044, 2.426));
        painter->drawLine(QPointF(7.383, 20.000), QPointF(20.000, 7.383));
        painter->drawLine(QPointF(0.000, 12.617), QPointF(12.617, 0.000));
        painter->drawLine(QPointF(4.637, 17.941), QPointF(17.256, 5.324));
        painter->drawLine(QPointF(15.045, 17.574), QPointF(2.426, 4.956));
        painter->drawLine(QPointF(20.000, 12.617), QPointF(7.383, 0.000));
        painter->drawLine(QPointF(12.617, 20.000), QPointF(0.000, 7.383));
        painter->drawLine(QPointF(17.941, 15.363), QPointF(5.324, 2.745));
    }
    painter->restore();
    painter->restore();
}

void drawColorSwatch(QPainter* painter, const QRectF& swatchRect, qreal physicalScale,
                     const QColor& color, const QColor& border, bool borderVisible) {
    if (painter == nullptr || swatchRect.isEmpty()) {
        return;
    }

    QPainterPath path;
    const qreal radius = std::max<qreal>(1.0, 3.0 * physicalScale);
    path.addRoundedRect(swatchRect, radius, radius);

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    const QColor baseColor =
        scheme.map.colorBgContainer.isValid() ? scheme.map.colorBgContainer : QColor(Qt::white);
    const QColor alternateColor = scheme.map.colorFillTertiary.isValid()
                                      ? scheme.map.colorFillTertiary
                                      : QColor(0xf0, 0xf0, 0xf0);
    const QColor errorColor =
        scheme.map.colorError.isValid() ? scheme.map.colorError : QColor(0xff, 0x4d, 0x4f);

    if (color.alpha() < 255) {
        painter->fillPath(path, baseColor);
        painter->save();
        painter->setClipPath(path);
        const int tileSize = std::max(1, qRound(4.0 * physicalScale));
        for (int y = static_cast<int>(swatchRect.top()); y < swatchRect.bottom(); y += tileSize) {
            for (int x = static_cast<int>(swatchRect.left()); x < swatchRect.right();
                 x += tileSize) {
                const bool alternate = ((x / tileSize) + (y / tileSize)) % 2 == 0;
                painter->fillRect(QRectF(x, y, tileSize, tileSize),
                                  alternate ? alternateColor : baseColor);
            }
        }
        painter->restore();
    }
    painter->fillPath(path, color);
    if (color.alpha() == 0) {
        painter->save();
        painter->setClipPath(path);
        painter->setPen(QPen(errorColor, std::max<qreal>(0.5, 1.5 * physicalScale)));
        painter->drawLine(swatchRect.bottomLeft(), swatchRect.topRight());
        painter->restore();
    }

    if (borderVisible) {
        painter->setPen(QPen(border, std::max<qreal>(0.5, 1.0 * physicalScale)));
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(path);
    }
}

void drawStrokeStyleIcon(QPainter* painter, const QRectF& iconRect,
                         SnowCanvasStrokeStyle strokeStyle, const QColor& color) {
    if (painter == nullptr || iconRect.isEmpty()) {
        return;
    }

    painter->save();
    painter->translate(iconRect.topLeft());

    if (strokeStyle == SnowCanvasStrokeStyle::Solid) {
        painter->scale(iconRect.width() / 20.0, iconRect.height() / 20.0);
        QPen pen(color, 1.25);
        pen.setCapStyle(Qt::RoundCap);
        pen.setJoinStyle(Qt::RoundJoin);
        painter->setPen(pen);
        painter->drawLine(QPointF(4.167, 10.0), QPointF(15.833, 10.0));
        painter->restore();
        return;
    }

    painter->scale(iconRect.width() / 24.0, iconRect.height() / 24.0);
    QPen pen(color, 2.0);
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::RoundJoin);
    painter->setPen(pen);
    if (strokeStyle == SnowCanvasStrokeStyle::Dashed) {
        painter->drawLine(QPointF(5.0, 12.0), QPointF(7.0, 12.0));
        painter->drawLine(QPointF(11.0, 12.0), QPointF(13.0, 12.0));
        painter->drawLine(QPointF(17.0, 12.0), QPointF(19.0, 12.0));
    } else {
        for (qreal x : {4.0, 8.0, 12.0, 16.0, 20.0}) {
            painter->drawLine(QPointF(x, 12.0), QPointF(x, 12.01));
        }
    }
    painter->restore();
}

void applySharedButtonAccessibility(adqt::widgets::AdButton* button, const char* tooltip) {
    if (button == nullptr) {
        return;
    }
    if (tooltip != nullptr && tooltip[0] != '\0') {
        configureScreenshotToolPaletteTooltip(button, tooltip);
    }
    button->setFocusPolicy(Qt::NoFocus);
    button->setShape(adqt::widgets::AdButton::Shape::Rounded);
    button->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
}

void drawNeutralButtonBorder(QPainter* painter, const QWidget* widget) {
    if (painter == nullptr || widget == nullptr) {
        return;
    }

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    QColor border = widget->isEnabled() ? scheme.map.colorBorder : scheme.map.colorBorderDisabled;
    if (!border.isValid()) {
        border = QColor(QStringLiteral("#d9d9d9"));
    }

    const qreal borderWidth = std::max<qreal>(1.0, scheme.metricMap.control.lineWidth);
    const qreal inset = borderWidth / 2.0;
    const qreal radius = std::max<qreal>(0.0, scheme.metricMap.radius.borderRadiusSM);
    const QRectF borderRect = QRectF(widget->rect()).adjusted(inset, inset, -inset, -inset);

    painter->save();
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(border, borderWidth));
    painter->drawRoundedRect(borderRect, radius, radius);
    painter->restore();
}

void drawMixedValueMark(QPainter* painter, const QRectF& bounds, const QColor& color,
                        qreal physicalScale) {
    if (painter == nullptr || bounds.isEmpty()) {
        return;
    }

    const qreal inset = std::max<qreal>(2.0, 6.0 * physicalScale);
    const QRectF markBounds = bounds.adjusted(inset, inset, -inset, -inset);
    QPen pen(color, std::max<qreal>(1.25, 1.75 * physicalScale));
    pen.setCapStyle(Qt::RoundCap);
    painter->save();
    painter->setPen(pen);
    painter->drawLine(markBounds.bottomLeft(), markBounds.topRight());
    painter->restore();
}

void drawStrokeStylePreview(QPainter* painter, const QWidget* widget, const QColor& color,
                            SnowCanvasStrokeStyle strokeStyle, qreal physicalScale,
                            bool highlighted, bool outerBorderVisible) {
    if (painter == nullptr || widget == nullptr) {
        return;
    }

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    QColor contentColor;
    if (color.isValid()) {
        contentColor = color;
    } else if (highlighted) {
        contentColor = scheme.map.colorPrimary;
    } else {
        contentColor = scheme.map.colorTextSecondary;
    }
    if (!contentColor.isValid()) {
        contentColor = QColor(QStringLiteral("#595959"));
    }
    if (!widget->isEnabled()) {
        contentColor.setAlphaF(static_cast<float>(contentColor.alphaF() * 0.45F));
    }

    const qreal inset = std::max<qreal>(1.0, 4.0 * physicalScale);
    const qreal iconSide = qMin<qreal>(STYLE_PREVIEW_ICON_SIZE * physicalScale,
                                       qMin(widget->width(), widget->height()) - inset);
    const QRectF iconRect(QRectF(widget->rect()).center().x() - iconSide / 2.0,
                          QRectF(widget->rect()).center().y() - iconSide / 2.0, iconSide, iconSide);

    if (outerBorderVisible) {
        drawNeutralButtonBorder(painter, widget);
    }
    drawStrokeStyleIcon(painter, iconRect, strokeStyle, contentColor);
}

void drawFillStylePreview(QPainter* painter, const QWidget* widget, const QColor& color,
                          SnowCanvasFillStyle fillStyle, qreal physicalScale, bool highlighted,
                          bool outerBorderVisible) {
    if (painter == nullptr || widget == nullptr) {
        return;
    }

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    const bool borderStyle = fillStyle == SnowCanvasFillStyle::Border;
    const bool showTransparentColor = !borderStyle && color.isValid() && color.alpha() == 0;
    QColor contentColor;
    if (!borderStyle && color.isValid() && !showTransparentColor) {
        contentColor = color;
    } else if (highlighted) {
        contentColor = scheme.map.colorPrimary;
    } else {
        contentColor = scheme.map.colorTextSecondary;
    }
    if (!contentColor.isValid()) {
        contentColor = QColor(QStringLiteral("#595959"));
    }
    if (!widget->isEnabled()) {
        contentColor.setAlphaF(static_cast<float>(contentColor.alphaF() * 0.45F));
    }

    const qreal inset = std::max<qreal>(1.0, 4.0 * physicalScale);
    const int iconSize = showTransparentColor ? STYLE_ICON_SIZE : STYLE_PREVIEW_ICON_SIZE;
    const qreal iconSide =
        qMin<qreal>(iconSize * physicalScale, qMin(widget->width(), widget->height()) - inset);
    const QRectF iconRect(QRectF(widget->rect()).center().x() - iconSide / 2.0,
                          QRectF(widget->rect()).center().y() - iconSide / 2.0, iconSide, iconSide);

    if (outerBorderVisible) {
        drawNeutralButtonBorder(painter, widget);
    }
    if (showTransparentColor) {
        QColor border = scheme.map.colorBorder;
        if (!border.isValid()) {
            border = QColor(QStringLiteral("#d9d9d9"));
        }
        drawColorSwatch(painter, iconRect, physicalScale, Qt::transparent, border, true);
    } else {
        drawFillStyleIcon(painter, iconRect, fillStyle, contentColor);
    }
}
QString strokeWidthText(double width) {
    const double rounded = std::round(width);
    if (qFuzzyCompare(rounded + 1.0, width + 1.0)) {
        return QStringLiteral("%1px").arg(static_cast<int>(rounded));
    }
    return QStringLiteral("%1px").arg(width, 0, 'g', 3);
}

void drawStrokeWidthPreview(QPainter* painter, const QWidget* widget, double width, qreal scale,
                            bool active, bool mixed, bool textFallback) {
    const QColor color = strokeWidthPreviewColor(active);
    painter->setRenderHint(QPainter::Antialiasing, true);
    if (mixed) {
        drawMixedValueMark(painter, QRectF(widget->rect()), color, scale);
        return;
    }
    const qreal minHeight = std::max<qreal>(0.5, MIN_RECTANGLE_STROKE_WIDTH * scale);
    const qreal maxHeight =
        qMax<qreal>(minHeight, widget->height() - STROKE_WIDTH_PREVIEW_VERTICAL_RESERVED * scale);
    if (textFallback && (width <= 0.0 || width > maxHeight)) {
        drawCompactValueText(painter, widget->rect(), widget->font(), strokeWidthText(width), color,
                             scale);
        return;
    }
    const qreal previewHeight = std::clamp<qreal>(width * scale, minHeight, maxHeight);
    const qreal inset = std::max<qreal>(1.0, STROKE_WIDTH_PREVIEW_HORIZONTAL_INSET * scale);
    const QRectF previewRect(inset, QRectF(widget->rect()).center().y() - previewHeight / 2.0,
                             qMax<qreal>(1.0, widget->width() - inset * 2.0), previewHeight);
    const qreal radius = std::min<qreal>(previewHeight / 2.0, 3.0 * scale);
    QPainterPath path;
    path.addRoundedRect(previewRect, radius, radius);
    painter->fillPath(path, color);
}
} // namespace

void setScreenshotToolPaletteButtonActive(adqt::widgets::AdButton* button, bool active,
                                          adqt::widgets::AdButton::ButtonStyle activeStyle) {
    if (button == nullptr) {
        return;
    }
    button->setButtonStyle(active ? activeStyle : adqt::widgets::AdButton::ButtonStyle::Text);
    button->setAccentRole(active ? adqt::widgets::AdButton::AccentRole::Primary
                                 : adqt::widgets::AdButton::AccentRole::Neutral);
}

StylePreviewButton::StylePreviewButton(QWidget* parent) : adqt::widgets::AdButton(parent) {
    setOutlined(true);
}

void StylePreviewButton::setOutlined(bool outlined) {
    setButtonStyle(outlined ? adqt::widgets::AdButton::ButtonStyle::Outline
                            : adqt::widgets::AdButton::ButtonStyle::Text);
    setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
}

StrokeWidthPreviewButton::StrokeWidthPreviewButton(QWidget* parent)
    : StylePreviewButton(parent), m_strokeWidth(DEFAULT_RECTANGLE_STROKE_WIDTH) {
    setAccessibleDescription(strokeWidthText(m_strokeWidth));
}

void StrokeWidthPreviewButton::setStrokeWidth(double strokeWidth) {
    strokeWidth = std::clamp(strokeWidth, 0.0, MAX_RECTANGLE_STROKE_WIDTH);
    if (qFuzzyCompare(m_strokeWidth + 1.0, strokeWidth + 1.0)) {
        return;
    }
    m_strokeWidth = strokeWidth;
    setAccessibleDescription(m_mixed ? QCoreApplication::translate("ScreenshotToolPalette", "Mixed")
                                     : strokeWidthText(m_strokeWidth));
    syncScreenshotToolPaletteNumericSliders(this);
    update();
}

void StrokeWidthPreviewButton::setActiveStrokeWidth(bool active) {
    if (m_active == active) {
        return;
    }
    m_active = active;
    update();
}

void StrokeWidthPreviewButton::setMixed(bool mixed) {
    if (m_mixed == mixed) {
        return;
    }
    m_mixed = mixed;
    setAccessibleDescription(m_mixed ? QCoreApplication::translate("ScreenshotToolPalette", "Mixed")
                                     : strokeWidthText(m_strokeWidth));
    update();
}

void StrokeWidthPreviewButton::setTextFallbackEnabled(bool enabled) {
    if (m_textFallbackEnabled == enabled) {
        return;
    }
    m_textFallbackEnabled = enabled;
    update();
}

void StrokeWidthPreviewButton::setPhysicalScale(qreal scale) {
    if (!std::isfinite(scale) || scale <= 0.0) {
        scale = 1.0;
    }
    scale = std::clamp<qreal>(scale, 0.25, 4.0);
    if (qFuzzyCompare(m_physicalScale + 1.0, scale + 1.0)) {
        return;
    }
    m_physicalScale = scale;
    update();
}

void StrokeWidthPreviewButton::paintEvent(QPaintEvent* event) {
    StylePreviewButton::paintEvent(event);
    QPainter painter(this);
    drawStrokeWidthPreview(&painter, this, m_strokeWidth, m_physicalScale, m_active, m_mixed,
                           m_textFallbackEnabled);
}

NumericValuePreviewButton::NumericValuePreviewButton(QWidget* parent)
    : StylePreviewButton(parent) {}

void NumericValuePreviewButton::setValue(double value) {
    if (!std::isfinite(value)) {
        value = 0.0;
    }
    if (qFuzzyCompare(m_value + 1.0, value + 1.0)) {
        return;
    }
    m_value = value;
    updateAccessibleValue();
    syncScreenshotToolPaletteNumericSliders(this);
    update();
}

void NumericValuePreviewButton::setSuffix(const QString& suffix) {
    if (m_suffix == suffix) {
        return;
    }
    m_suffix = suffix;
    updateAccessibleValue();
    update();
}

void NumericValuePreviewButton::setMixed(bool mixed) {
    if (m_mixed == mixed) {
        return;
    }
    m_mixed = mixed;
    updateAccessibleValue();
    update();
}

void NumericValuePreviewButton::setStrokeWidthPreviewEnabled(bool enabled) {
    if (m_strokeWidthPreviewEnabled == enabled) {
        return;
    }
    m_strokeWidthPreviewEnabled = enabled;
    update();
}

QString NumericValuePreviewButton::valueText() const {
    const double rounded = std::round(m_value);
    if (m_integerDisplay || qFuzzyCompare(rounded + 1.0, m_value + 1.0)) {
        return QString::number(static_cast<int>(rounded));
    }
    return QString::number(m_value, 'g', 3);
}

void NumericValuePreviewButton::updateAccessibleValue() {
    setAccessibleDescription(m_mixed ? QCoreApplication::translate("ScreenshotToolPalette", "Mixed")
                                     : valueText() + m_suffix);
}

void NumericValuePreviewButton::setPhysicalScale(qreal scale) {
    if (!std::isfinite(scale) || scale <= 0.0) {
        scale = 1.0;
    }
    scale = std::clamp<qreal>(scale, 0.25, 4.0);
    if (qFuzzyCompare(m_physicalScale + 1.0, scale + 1.0)) {
        return;
    }
    m_physicalScale = scale;
    update();
}

void NumericValuePreviewButton::paintEvent(QPaintEvent* event) {
    StylePreviewButton::paintEvent(event);

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    QColor textColor = isEnabled() ? scheme.map.colorPrimary : scheme.map.colorTextQuaternary;
    if (!textColor.isValid()) {
        textColor =
            isEnabled() ? QColor(QStringLiteral("#1677ff")) : QColor(QStringLiteral("#bfbfbf"));
    }
    QPainter painter(this);
    const qreal maxPreviewHeight =
        qMax<qreal>(0.5, height() - STROKE_WIDTH_PREVIEW_VERTICAL_RESERVED * m_physicalScale);
    if (m_strokeWidthPreviewEnabled && !m_mixed && m_value > 0.0 && m_value <= maxPreviewHeight) {
        const qreal previewHeight =
            std::clamp<qreal>(static_cast<qreal>(m_value) * m_physicalScale, 0.5, maxPreviewHeight);
        const qreal horizontalInset =
            std::max<qreal>(1.0, STROKE_WIDTH_PREVIEW_HORIZONTAL_INSET * m_physicalScale);
        const QRectF previewRect(horizontalInset, QRectF(rect()).center().y() - previewHeight / 2.0,
                                 qMax<qreal>(1.0, width() - horizontalInset * 2.0), previewHeight);
        const qreal radius = std::min<qreal>(previewHeight / 2.0, 3.0 * m_physicalScale);
        QPainterPath path;
        path.addRoundedRect(previewRect, radius, radius);
        painter.fillPath(path, textColor);
        return;
    }

    const QString text = m_mixed ? QStringLiteral("-") : valueText() + m_suffix;
    drawCompactValueText(&painter, rect(), font(), text, textColor, m_physicalScale);
}

ColorSwatchButton::ColorSwatchButton(QWidget* parent) : adqt::widgets::AdButton(parent) {}

IconValuePreviewTrigger::IconValuePreviewTrigger(QWidget* parent) : StylePreviewButton(parent) {}

void IconValuePreviewTrigger::setValueIconRef(const adqt::icons::IconRef& iconRef) {
    if (m_valueIconRef == iconRef) {
        return;
    }
    m_valueIconRef = iconRef;
    update();
}

void IconValuePreviewTrigger::setMixed(bool mixed) {
    if (m_mixed == mixed) {
        return;
    }

    m_mixed = mixed;
    update();
}

void IconValuePreviewTrigger::setPhysicalScale(qreal scale) {
    if (!std::isfinite(scale) || scale <= 0.0) {
        scale = 1.0;
    }
    scale = std::clamp<qreal>(scale, 0.25, 4.0);
    if (qFuzzyCompare(m_physicalScale + 1.0, scale + 1.0)) {
        return;
    }

    m_physicalScale = scale;
    update();
}

void IconValuePreviewTrigger::setIconSize(int size) {
    size = qMax(1, size);
    if (m_iconSize == size) {
        return;
    }

    m_iconSize = size;
    update();
}

void IconValuePreviewTrigger::paintEvent(QPaintEvent* event) {
    StylePreviewButton::paintEvent(event);

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    QColor color = scheme.map.colorText;
    if (!color.isValid()) {
        color = QColor(QStringLiteral("#141414"));
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    if (m_mixed) {
        drawMixedValueMark(&painter, QRectF(rect()), color, m_physicalScale);
        return;
    }

    const int iconSide = qMin(adqt::widgets::scaleControlMetric(m_iconSize, m_physicalScale),
                              qMin(width(), height()));
    const QRect iconRect((width() - iconSide) / 2, (height() - iconSide) / 2, iconSide, iconSide);
    const QPixmap icon = snow_shot::presentation::icons::renderTintedIconPixmap(
        m_valueIconRef, iconRect.size(), devicePixelRatioF(), color);
    if (!icon.isNull()) {
        painter.drawPixmap(iconRect, icon);
    }
}

void ColorSwatchButton::setSwatchColor(const QColor& color) {
    if (m_color == color) {
        return;
    }
    m_color = color;
    update();
}

void ColorSwatchButton::setSwatchBorderVisible(bool visible) {
    if (m_swatchBorderVisible == visible) {
        return;
    }
    m_swatchBorderVisible = visible;
    update();
}

void ColorSwatchButton::setPhysicalScale(qreal scale) {
    if (!std::isfinite(scale) || scale <= 0.0) {
        scale = 1.0;
    }
    scale = std::clamp<qreal>(scale, 0.25, 4.0);
    if (qFuzzyCompare(m_physicalScale + 1.0, scale + 1.0)) {
        return;
    }
    m_physicalScale = scale;
    update();
}

QColor ColorSwatchButton::swatchColor() const {
    return m_color;
}

qreal ColorSwatchButton::swatchPhysicalScale() const {
    return m_physicalScale;
}

void ColorSwatchButton::paintEvent(QPaintEvent* event) {
    adqt::widgets::AdButton::paintEvent(event);

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    QColor border = scheme.map.colorBorder;
    if (buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Solid) {
        border = scheme.map.colorWhite;
    }
    if (!border.isValid()) {
        border = QColor(QStringLiteral("#d9d9d9"));
    }

    const QColor swatch = m_color.isValid() ? m_color : QColor(Qt::transparent);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const qreal inset = std::max<qreal>(1.0, 4.0 * m_physicalScale);
    const qreal swatchSide =
        qMin<qreal>(STYLE_ICON_SIZE * m_physicalScale, qMin(width(), height()) - inset);
    const QRectF swatchRect(QRectF(rect()).center().x() - swatchSide / 2.0,
                            QRectF(rect()).center().y() - swatchSide / 2.0, swatchSide, swatchSide);
    drawColorSwatch(&painter, swatchRect, m_physicalScale, swatch, border, m_swatchBorderVisible);
}

ColorPickerSamplerButton::ColorPickerSamplerButton(QWidget* parent) : ColorSwatchButton(parent) {
    setSizeClass(adqt::widgets::AdButton::SizeClass::Small);
    setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Outline);
    setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    setCursor(Qt::PointingHandCursor);
}

void ColorPickerSamplerButton::paintEvent(QPaintEvent* event) {
    ColorSwatchButton::paintEvent(event);

    const QColor color = swatchColor();
    const int lightness = color.isValid() && color.alpha() > 0 ? qGray(color.rgb()) : 255;
    const QColor iconColor = lightness >= 136 ? QColor(Qt::black) : QColor(Qt::white);
    const int iconSide = qBound(10, qRound(14.0 * swatchPhysicalScale()), qMin(width(), height()));
    const QRect iconRect((width() - iconSide) / 2, (height() - iconSide) / 2, iconSide, iconSide);
    const QPixmap icon = snow_shot::presentation::icons::renderTintedIconPixmap(
        snow_shot::presentation::icons::custom::outlined::ColorPicker(), iconRect.size(),
        devicePixelRatioF(), iconColor);
    if (icon.isNull()) {
        return;
    }
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.drawPixmap(iconRect, icon);
}

ColorPickerTrigger::ColorPickerTrigger(Preview preview, QWidget* parent)
    : ColorSwatchButton(parent), m_preview(preview) {
    setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Outline);
    setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    if (preview == Preview::Width) {
        setCursor(Qt::SplitVCursor);
    }
    updateAccessibleValue();
}

void ColorPickerTrigger::setStrokeStyle(SnowCanvasStrokeStyle style) {
    if (m_strokeStyle != style) {
        m_strokeStyle = style;
        update();
    }
}

void ColorPickerTrigger::setStrokeWidth(double width) {
    width = std::clamp(width, 0.0, MAX_RECTANGLE_STROKE_WIDTH);
    if (!qFuzzyCompare(m_strokeWidth + 1.0, width + 1.0)) {
        m_strokeWidth = width;
        updateAccessibleValue();
        update();
    }
}

void ColorPickerTrigger::setMixed(bool mixed) {
    if (m_mixed != mixed) {
        m_mixed = mixed;
        updateAccessibleValue();
        update();
    }
}

void ColorPickerTrigger::updateAccessibleValue() {
    if (m_preview == Preview::Width) {
        setAccessibleDescription(m_mixed
                                     ? QCoreApplication::translate("ScreenshotToolPalette", "Mixed")
                                     : strokeWidthText(m_strokeWidth));
    }
}

void ColorPickerTrigger::paintEvent(QPaintEvent* event) {
    if ((m_preview == Preview::Swatch || m_preview == Preview::Fill) && !m_mixed) {
        ColorSwatchButton::paintEvent(event);
        return;
    }
    adqt::widgets::AdButton::paintEvent(event);
    QPainter painter(this);
    const qreal scale = swatchPhysicalScale();
    painter.setRenderHint(QPainter::Antialiasing, true);
    if (m_preview == Preview::Width) {
        drawStrokeWidthPreview(&painter, this, m_strokeWidth, scale, true, m_mixed, true);
        return;
    }
    if (m_mixed) {
        const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
        const QColor color = scheme.map.colorTextSecondary.isValid()
                                 ? scheme.map.colorTextSecondary
                                 : QColor(QStringLiteral("#595959"));
        drawMixedValueMark(&painter, QRectF(rect()), color, scale);
        return;
    }
    if (m_preview == Preview::Stroke) {
        drawStrokeStylePreview(&painter, this, swatchColor(), m_strokeStyle, scale, false, false);
    }
}

StrokeStylePreviewButton::StrokeStylePreviewButton(QWidget* parent)
    : adqt::widgets::AdButton(parent) {}

void StrokeStylePreviewButton::setStrokeStyle(SnowCanvasStrokeStyle strokeStyle) {
    if (m_strokeStyle == strokeStyle) {
        return;
    }
    m_strokeStyle = strokeStyle;
    update();
}

void StrokeStylePreviewButton::setPhysicalScale(qreal scale) {
    if (!std::isfinite(scale) || scale <= 0.0) {
        scale = 1.0;
    }
    scale = std::clamp<qreal>(scale, 0.25, 4.0);
    if (qFuzzyCompare(m_physicalScale + 1.0, scale + 1.0)) {
        return;
    }
    m_physicalScale = scale;
    update();
}

void StrokeStylePreviewButton::paintEvent(QPaintEvent* event) {
    adqt::widgets::AdButton::paintEvent(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    drawStrokeStylePreview(&painter, this, QColor(), m_strokeStyle, m_physicalScale,
                           buttonStyle() != adqt::widgets::AdButton::ButtonStyle::Text &&
                               accentRole() == adqt::widgets::AdButton::AccentRole::Primary,
                           false);
}

StrokeRenderingStylePreviewButton::StrokeRenderingStylePreviewButton(
    SnowCanvasStrokeRenderingStyle style, QWidget* parent)
    : adqt::widgets::AdButton(parent), m_style(style) {}

void StrokeRenderingStylePreviewButton::commitControlScale(
    const adqt::widgets::AdControlScaleContext& context) {
    adqt::widgets::AdButton::commitControlScale(context);
    m_physicalScale = context.logicalScale;
    update();
}

void StrokeRenderingStylePreviewButton::paintEvent(QPaintEvent* event) {
    adqt::widgets::AdButton::paintEvent(event);
    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    const bool active = buttonStyle() != adqt::widgets::AdButton::ButtonStyle::Text &&
                        accentRole() == adqt::widgets::AdButton::AccentRole::Primary;
    QColor color = active ? scheme.map.colorPrimary : scheme.map.colorTextSecondary;
    if (!isEnabled()) {
        color.setAlphaF(color.alphaF() * 0.45F);
    }
    const qreal side = std::min<qreal>(STYLE_PREVIEW_ICON_SIZE * m_physicalScale,
                                       std::min(width(), height()) - 4.0 * m_physicalScale);
    if (side <= 0.0) {
        return;
    }
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.translate((width() - side) / 2.0, (height() - side) / 2.0);
    painter.scale(side / 20.0, side / 20.0);
    painter.setPen(QPen(color, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    QPainterPath path;
    path.moveTo(2.5, 13.0);
    if (m_style == SnowCanvasStrokeRenderingStyle::Architect) {
        path.lineTo(10.7, 7.0);
        path.lineTo(10.7, 12.0);
        path.lineTo(17.5, 8.5);
    } else if (m_style == SnowCanvasStrokeRenderingStyle::Artist) {
        path.cubicTo(5.5, 11.3, 8.5, 7.3, 11.0, 7.2);
        path.cubicTo(12.0, 7.0, 9.5, 12.1, 11.0, 12.0);
        path.cubicTo(12.8, 12.0, 15.2, 9.9, 17.5, 8.5);
        path.moveTo(3.0, 12.3);
        path.cubicTo(6.0, 11.0, 8.8, 6.5, 10.5, 7.0);
        path.cubicTo(11.8, 7.3, 9.8, 11.3, 11.5, 11.6);
        path.cubicTo(13.0, 12.0, 15.5, 9.4, 17.0, 8.2);
    } else {
        path.cubicTo(6.0, 12.0, 10.1, 5.6, 12.0, 6.5);
        path.cubicTo(13.2, 7.1, 9.8, 13.0, 11.4, 12.8);
        path.cubicTo(13.5, 12.6, 15.4, 9.0, 17.5, 8.5);
        path.moveTo(2.8, 11.0);
        path.cubicTo(6.0, 9.7, 8.8, 5.8, 10.2, 6.8);
        path.cubicTo(11.5, 7.8, 9.4, 10.9, 11.7, 11.5);
        path.cubicTo(13.8, 12.1, 15.0, 8.3, 17.0, 7.8);
    }
    painter.drawPath(path);
}

FillStylePreviewButton::FillStylePreviewButton(QWidget* parent) : adqt::widgets::AdButton(parent) {}

void FillStylePreviewButton::setFillColor(const QColor& color) {
    if (m_color == color) {
        return;
    }
    m_color = color;
    update();
}

void FillStylePreviewButton::setFillStyle(SnowCanvasFillStyle fillStyle) {
    if (m_fillStyle == fillStyle) {
        return;
    }
    m_fillStyle = fillStyle;
    update();
}

void FillStylePreviewButton::setOuterBorderVisible(bool visible) {
    if (m_outerBorderVisible == visible) {
        return;
    }
    m_outerBorderVisible = visible;
    update();
}

void FillStylePreviewButton::setPhysicalScale(qreal scale) {
    if (!std::isfinite(scale) || scale <= 0.0) {
        scale = 1.0;
    }
    scale = std::clamp<qreal>(scale, 0.25, 4.0);
    if (qFuzzyCompare(m_physicalScale + 1.0, scale + 1.0)) {
        return;
    }
    m_physicalScale = scale;
    update();
}

void FillStylePreviewButton::paintEvent(QPaintEvent* event) {
    adqt::widgets::AdButton::paintEvent(event);

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    drawFillStylePreview(&painter, this, m_color, m_fillStyle, m_physicalScale,
                         buttonStyle() != adqt::widgets::AdButton::ButtonStyle::Text &&
                             accentRole() == adqt::widgets::AdButton::AccentRole::Primary,
                         m_outerBorderVisible);
}

IconNumericValuePreviewButton::IconNumericValuePreviewButton(QWidget* parent)
    : adqt::widgets::AdButton(parent) {}

void IconNumericValuePreviewButton::setValue(double value) {
    if (m_value == value) {
        return;
    }
    m_value = value;
    syncScreenshotToolPaletteNumericSliders(this);
    update();
}

double IconNumericValuePreviewButton::value() const {
    return m_value;
}

void IconNumericValuePreviewButton::setDecimalPlaces(int places) {
    places = std::clamp(places, 0, 6);
    if (m_decimalPlaces == places)
        return;
    m_decimalPlaces = places;
    update();
}

QString IconNumericValuePreviewButton::valueText() const {
    return (m_mixed ? QStringLiteral("-") : QString::number(m_value, 'f', m_decimalPlaces)) +
           m_valueSuffix;
}

void IconNumericValuePreviewButton::setCornerRadius(int cornerRadius) {
    setValue(std::max(0, cornerRadius));
}

void IconNumericValuePreviewButton::setMixed(bool mixed) {
    if (m_mixed == mixed) {
        return;
    }
    m_mixed = mixed;
    update();
}

void IconNumericValuePreviewButton::setIconRef(const adqt::icons::IconRef& iconRef) {
    if (m_iconRef == iconRef) {
        return;
    }
    m_iconRef = iconRef;
    update();
}

void IconNumericValuePreviewButton::setCornerIconRef(const adqt::icons::IconRef& iconRef) {
    setIconRef(iconRef);
}

void IconNumericValuePreviewButton::setValueWidthReference(const QString& value) {
    if (value.isEmpty() || m_valueWidthReference == value) {
        return;
    }
    m_valueWidthReference = value;
    update();
}

void IconNumericValuePreviewButton::setValueSuffix(const QString& suffix) {
    if (m_valueSuffix == suffix) {
        return;
    }
    m_valueSuffix = suffix;
    update();
}

void IconNumericValuePreviewButton::setPhysicalScale(qreal scale) {
    if (!std::isfinite(scale) || scale <= 0.0) {
        scale = 1.0;
    }
    scale = std::clamp<qreal>(scale, 0.25, 4.0);
    if (qFuzzyCompare(m_physicalScale + 1.0, scale + 1.0)) {
        return;
    }
    m_physicalScale = scale;

    update();
}

void IconNumericValuePreviewButton::paintEvent(QPaintEvent* event) {
    adqt::widgets::AdButton::paintEvent(event);

    const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme();
    QColor contentColor = scheme.map.colorText;
    if (!contentColor.isValid()) {
        contentColor = QColor(QStringLiteral("#262626"));
    }
    if (!isEnabled()) {
        contentColor.setAlphaF(static_cast<float>(contentColor.alphaF() * 0.45F));
    }

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    drawNeutralButtonBorder(&painter, this);
    painter.setFont(font());
    painter.setPen(contentColor);

    const QString valueText = this->valueText();
    const int valueWidth = QFontMetrics(font()).horizontalAdvance(m_mixed ? QStringLiteral("-")
                                                                          : m_valueWidthReference);
    const int gap = scaledMetric(CORNER_RADIUS_ICON_TEXT_GAP, m_physicalScale);
    const QSize resolvedIconSize = iconSize();
    const int contentWidth = resolvedIconSize.width() + gap + valueWidth;
    const int contentLeft = (width() - contentWidth) / 2;
    const QRect iconRect(contentLeft, (height() - resolvedIconSize.height()) / 2,
                         resolvedIconSize.width(), resolvedIconSize.height());
    const QPixmap icon = snow_shot::presentation::icons::renderTintedIconPixmap(
        m_iconRef, resolvedIconSize, devicePixelRatioF(), contentColor);
    if (!icon.isNull()) {
        painter.drawPixmap(iconRect, icon);
    }

    const QRect valueRect(iconRect.right() + 1 + gap, 0, valueWidth, height());
    painter.drawText(valueRect, Qt::AlignHCenter | Qt::AlignVCenter, valueText);
}

void bindScreenshotToolPaletteNumericSlider(
    QWidget* trigger, const ScreenshotToolPaletteNumericSliderConfig& config) {
    if (!trigger || !config.label)
        return;
    auto* binding = numericSliderBinding(trigger);
    if (!binding)
        binding = new NumericSliderBinding(trigger);
    binding->configure(config);
}

void syncScreenshotToolPaletteNumericSliders(QWidget* trigger) {
    if (auto* binding = numericSliderBinding(trigger))
        binding->sync();
}

void cancelScreenshotToolPaletteNumericSliders(QWidget* scope) {
    if (scope == nullptr) {
        return;
    }
    QList<QPointer<NumericSliderBinding>> bindings;
    for (auto* child : scope->findChildren<QWidget*>()) {
        if (auto* binding = numericSliderBinding(child))
            bindings.append(binding);
    }
    for (const auto& binding : bindings) {
        if (binding)
            binding->close();
    }
}

void configureScreenshotToolPaletteTooltip(QWidget* trigger, const char* source) {
    if (source == nullptr || source[0] == '\0') {
        return;
    }

    configureScreenshotToolPaletteTooltip(trigger, ScreenshotToolPaletteTranslationText(source));
}

void configureScreenshotToolPaletteTooltip(QWidget* trigger,
                                           const ScreenshotToolPaletteTranslationText& text) {
    if (trigger == nullptr || text.source.isEmpty()) {
        return;
    }

    setTranslationSource(trigger, kTooltipSourceProperty, kTooltipArgumentsProperty, text);
    setTranslationSource(trigger, kAccessibleNameSourceProperty, kAccessibleNameArgumentsProperty,
                         text);
    const QString translated = text.translated();
    trigger->setToolTip(translated);
    trigger->setAccessibleName(translated);
}

void setScreenshotToolPaletteTooltipSource(QWidget* widget, const char* source) {
    if (source == nullptr || source[0] == '\0') {
        return;
    }
    setTranslationSource(widget, kTooltipSourceProperty, kTooltipArgumentsProperty,
                         ScreenshotToolPaletteTranslationText(source));
}

void setScreenshotToolPaletteAccessibleNameSource(QWidget* widget, const char* source) {
    if (source == nullptr || source[0] == '\0') {
        return;
    }
    setTranslationSource(widget, kAccessibleNameSourceProperty, kAccessibleNameArgumentsProperty,
                         ScreenshotToolPaletteTranslationText(source));
}

void setScreenshotToolPalettePlaceholderSource(QWidget* widget, const char* source) {
    if (source == nullptr || source[0] == '\0') {
        return;
    }
    setTranslationSource(widget, kPlaceholderSourceProperty, kPlaceholderArgumentsProperty,
                         ScreenshotToolPaletteTranslationText(source));
}

void setScreenshotToolPaletteItemTranslationSource(QStandardItem* item, const char* source) {
    if (source == nullptr || source[0] == '\0') {
        return;
    }
    setScreenshotToolPaletteItemTranslationSource(item,
                                                  ScreenshotToolPaletteTranslationText(source));
}

void setScreenshotToolPaletteItemTranslationSource(
    QStandardItem* item, const ScreenshotToolPaletteTranslationText& text) {
    if (item == nullptr || text.source.isEmpty()) {
        return;
    }
    item->setData(text.source, kItemTranslationSourceRole);
    item->setData(text.arguments, kItemTranslationArgumentsRole);
    item->setData(QString::fromLatin1(kTranslationContext), kItemTranslationContextRole);
    item->setData(text.translated(), adqt::widgets::AdSelect::DefaultLabelRole);
}

void setScreenshotToolPaletteItemTranslationSource(QStandardItem* item, const char* source,
                                                   const char* context) {
    if (item == nullptr || source == nullptr || source[0] == '\0') {
        return;
    }
    item->setData(QString::fromUtf8(source), kItemTranslationSourceRole);
    item->setData(QStringList{}, kItemTranslationArgumentsRole);
    item->setData(QString::fromLatin1(context), kItemTranslationContextRole);
    item->setData(QCoreApplication::translate(context, source),
                  adqt::widgets::AdSelect::DefaultLabelRole);
}

void retranslateScreenshotToolPalette(QWidget* root) {
    if (root == nullptr) {
        return;
    }

    const auto retranslateWidget = [](QWidget* widget) {
        if (widget == nullptr) {
            return;
        }
        const QVariant context = widget->property("snowShotTranslationContext");
        const QVariant tooltipSource = widget->property(kTooltipSourceProperty);
        const QVariant tooltipArguments = widget->property(kTooltipArgumentsProperty);
        if (tooltipSource.isValid()) {
            widget->setToolTip(translateSource(tooltipSource, context, tooltipArguments));
        }
        const QVariant accessibleSource = widget->property(kAccessibleNameSourceProperty);
        const QVariant accessibleArguments = widget->property(kAccessibleNameArgumentsProperty);
        if (accessibleSource.isValid()) {
            widget->setAccessibleName(
                translateSource(accessibleSource, context, accessibleArguments));
        }
        const QVariant placeholderSource = widget->property(kPlaceholderSourceProperty);
        const QVariant placeholderArguments = widget->property(kPlaceholderArgumentsProperty);
        if (placeholderSource.isValid()) {
            const QString translated =
                translateSource(placeholderSource, context, placeholderArguments);
            if (auto* select = qobject_cast<adqt::widgets::AdSelect*>(widget)) {
                select->setPlaceholder(translated);
            } else if (auto* lineEdit = qobject_cast<QLineEdit*>(widget)) {
                lineEdit->setPlaceholderText(translated);
            }
        }
    };

    const auto retranslateSubtree = [&retranslateWidget](QWidget* subtree) {
        if (subtree == nullptr) {
            return;
        }

        retranslateWidget(subtree);
        for (QWidget* widget : subtree->findChildren<QWidget*>()) {
            retranslateWidget(widget);
        }

        for (QStandardItemModel* model : subtree->findChildren<QStandardItemModel*>()) {
            if (model == nullptr) {
                continue;
            }
            for (int row = 0; row < model->rowCount(); ++row) {
                for (int column = 0; column < model->columnCount(); ++column) {
                    QStandardItem* item = model->item(row, column);
                    if (item == nullptr) {
                        continue;
                    }
                    const QVariant source = item->data(kItemTranslationSourceRole);
                    if (!source.isValid()) {
                        continue;
                    }
                    const QVariant context = item->data(kItemTranslationContextRole);
                    const QVariant arguments = item->data(kItemTranslationArgumentsRole);
                    item->setData(translateSource(source, context, arguments),
                                  adqt::widgets::AdSelect::DefaultLabelRole);
                }
            }
        }
    };

    retranslateSubtree(root);
    for (adqt::widgets::AdPopover* popover : root->findChildren<adqt::widgets::AdPopover*>()) {
        retranslateSubtree(popover->contentWidget());
    }
}

bool screenshotToolPaletteMetricsApplyTo(const ScreenshotToolPaletteButtonMetrics& metrics,
                                         const QWidget* widget) {
    return widget != nullptr && (metrics.scope == nullptr || metrics.scope == widget ||
                                 metrics.scope->isAncestorOf(widget));
}

void stampScreenshotToolbarReferenceWidth(QWidget* widget, int referenceWidth) {
    if (widget == nullptr || referenceWidth <= 0) {
        return;
    }
    widget->setProperty(TOOLBAR_REFERENCE_WIDTH_PROPERTY, referenceWidth);
}

int screenshotToolbarReferenceWidth(const QWidget* widget) {
    if (widget == nullptr) {
        return 0;
    }
    const QVariant value = widget->property(TOOLBAR_REFERENCE_WIDTH_PROPERTY);
    return value.isValid() ? std::max(0, value.toInt()) : 0;
}

ScreenshotToolPaletteSliderEditor
createScreenshotToolPaletteSliderEditor(QBoxLayout* layout, QWidget* parent,
                                        const ScreenshotToolPaletteSliderEditorConfig& config,
                                        const ScreenshotToolPaletteButtonMetrics& metrics) {
    ScreenshotToolPaletteSliderEditor editor;
    if (layout == nullptr || parent == nullptr) {
        return editor;
    }

    editor.iconRef = config.iconRef;
    editor.baseIconSize = config.baseIconSize > 0 ? config.baseIconSize : metrics.iconSize;
    editor.baseSliderWidth = config.baseSliderWidth;
    editor.icon = new QLabel(parent);
    editor.icon->setObjectName(config.iconObjectName);
    editor.icon->setAlignment(Qt::AlignCenter);
    configureScreenshotToolPaletteTooltip(
        editor.icon, ScreenshotToolPaletteTranslationText(config.accessibleName));
    editor.icon->setAttribute(Qt::WA_TransparentForMouseEvents);
    layout->addWidget(editor.icon);

    editor.slider = new adqt::widgets::AdSlider(parent);
    editor.slider->setFocusPolicy(Qt::NoFocus);
    editor.slider->setObjectName(config.sliderObjectName);
    editor.slider->setRange(0, 100);
    editor.slider->setSingleStep(1);
    editor.slider->setPageStep(5);
    editor.slider->setValue(config.initialValue);
    editor.slider->setTooltipFormatter(
        [](double value) { return QStringLiteral("%1%").arg(qRound(value)); });
    configureScreenshotToolPaletteTooltip(
        editor.slider, ScreenshotToolPaletteTranslationText(config.sliderTooltip));
    setScreenshotToolPaletteAccessibleNameSource(editor.slider,
                                                 config.accessibleName.toUtf8().constData());
    editor.slider->setAccessibleName(
        ScreenshotToolPaletteTranslationText(config.accessibleName).translated());
    editor.slider->setAccessibleDescription(QStringLiteral("%1%").arg(config.initialValue));
    layout->addWidget(editor.slider);
    configureScreenshotToolPaletteSliderEditor(editor, metrics);
    return editor;
}

ScreenshotToolPaletteSelectEditor
createScreenshotToolPaletteSelectEditor(QWidget* parent,
                                        const ScreenshotToolPaletteSelectEditorConfig& config,
                                        const ScreenshotToolPaletteButtonMetrics& metrics) {
    ScreenshotToolPaletteSelectEditor editor;
    if (parent == nullptr) {
        return editor;
    }

    editor.baseWidth = config.baseWidth;
    editor.select = new adqt::widgets::AdSelect(parent);
    editor.select->setFocusPolicy(Qt::NoFocus);
    editor.select->setObjectName(config.objectName);
    setScreenshotToolPaletteTooltipSource(editor.select, config.tooltip.toUtf8().constData());
    setScreenshotToolPaletteAccessibleNameSource(editor.select,
                                                 config.accessibleName.toUtf8().constData());
    setScreenshotToolPalettePlaceholderSource(editor.select,
                                              config.placeholder.toUtf8().constData());
    editor.select->setToolTip(ScreenshotToolPaletteTranslationText(config.tooltip).translated());
    editor.select->setAccessibleName(
        ScreenshotToolPaletteTranslationText(config.accessibleName).translated());
    editor.select->setMode(adqt::widgets::AdSelect::Mode::Single);
    editor.select->setPlaceholder(
        ScreenshotToolPaletteTranslationText(config.placeholder).translated());
    editor.select->setControlSize(config.compact ? adqt::widgets::AdSelect::ControlSize::Small
                                                 : adqt::widgets::AdSelect::ControlSize::Middle);
    editor.select->setVariant(adqt::widgets::AdSelect::Variant::Borderless);
    editor.select->setPopupLayerMode(adqt::widgets::AdSelect::PopupLayerMode::QtTool);
    editor.select->setSearchEnabled(config.searchEnabled);
    editor.select->setPopupMatchSelectWidth(config.popupMatchSelectWidth);
    editor.select->setValueRole(adqt::widgets::AdSelect::DefaultValueRole);
    editor.select->setLabelRole(adqt::widgets::AdSelect::DefaultLabelRole);
    configureScreenshotToolPaletteSelectEditor(editor, metrics);
    return editor;
}

ScreenshotToolPaletteRadioEditor
createScreenshotToolPaletteRadioEditor(QWidget* parent,
                                       const ScreenshotToolPaletteRadioEditorConfig& config,
                                       const ScreenshotToolPaletteButtonMetrics& metrics) {
    ScreenshotToolPaletteRadioEditor editor;
    if (parent == nullptr) {
        return editor;
    }

    editor.container = new QWidget(parent);
    editor.container->setObjectName(config.objectName);
    if (config.useButtonMetrics) {
        // Fixed-width radios need a content-sized container so QHBoxLayout cannot
        // distribute surplus width between their shared borders.
        editor.container->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    }
    auto* layout = new QHBoxLayout(editor.container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    editor.group = new adqt::widgets::AdRadioButtonGroup(editor.container);
    if (config.cycleWithAnnotationShortcut)
        editor.group->setObjectName(QStringLiteral("screenshotAnnotationOptionGroup"));
    editor.group->setManagedLayout(layout);
    editor.group->setVariant(adqt::widgets::AdRadio::Variant::Button);
    editor.group->setControlSize(adqt::widgets::AdRadio::ControlSize::Small);
    for (const ScreenshotToolPaletteRadioOption& option : config.options) {
        auto* radio = new adqt::widgets::AdRadio(editor.container);
        radio->setFocusPolicy(Qt::NoFocus);
        configureScreenshotToolPaletteTooltip(radio, option.tooltip);
        setScreenshotToolPaletteStyleRadioIcon(radio, option.iconRef);
        radio->setIconSize(QSize(16, 16));
        editor.group->addButton(radio, option.id);
        layout->addWidget(radio);
        editor.buttons.push_back(radio);
    }
    configureScreenshotToolPaletteStyleRadioButtonGroup(editor.group, metrics,
                                                        config.useButtonMetrics);
    editor.group->setCheckedId(config.initialId);
    return editor;
}

QList<QAbstractButton*>
screenshotToolPaletteRadioOptions(const adqt::widgets::AdRadioButtonGroup* group) {
    QList<QAbstractButton*> options;
    const auto* container = group ? qobject_cast<QWidget*>(group->parent()) : nullptr;
    const auto* layout = container ? container->layout() : nullptr;
    if (layout == nullptr)
        return options;

    for (int index = 0; index < layout->count(); ++index) {
        auto* button = qobject_cast<QAbstractButton*>(layout->itemAt(index)->widget());
        if (button && group->id(button) != -1 && button->isEnabled() && !button->isHidden())
            options.append(button);
    }
    return options;
}

adqt::widgets::AdPopover*
createScreenshotToolPaletteOptionPopoverShell(adqt::widgets::AdButton* trigger, QObject* receiver,
                                              const std::function<void()>& materialize,
                                              const std::function<void()>& release) {
    if (trigger == nullptr) {
        return nullptr;
    }
    // Toolbar group triggers also execute the selected command. Keep its description
    // and shortcut below the toolbar while the hover menu shows choices above it.
    trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
    auto* popover = new adqt::widgets::AdPopover(trigger);
    popover->setSourceWidget(trigger);
    popover->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
    popover->setPlacement(adqt::widgets::AdPopover::Placement::Top);
    popover->setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    popover->setArrowVisible(true);
    const QPointer<QObject> guardedReceiver(receiver);
    popover->setContentFactory(
        [popover = QPointer<adqt::widgets::AdPopover>(popover), guardedReceiver,
         materialize]() -> QWidget* {
            if (!guardedReceiver || !materialize) {
                return nullptr;
            }
            materialize();
            return popover != nullptr ? popover->contentWidget() : nullptr;
        },
        adqt::widgets::AdPopover::FactoryContentLifetime::RecreateOnOpen);
    QObject::connect(popover, &adqt::widgets::AdPopover::contentWidgetChanged, receiver,
                     [guardedReceiver, release](QWidget* content) {
                         if (guardedReceiver && content == nullptr && release) {
                             release();
                         }
                     });
    return popover;
}

ScreenshotToolPaletteOptionPopoverEditor materializeScreenshotToolPaletteOptionPopoverEditor(
    adqt::widgets::AdPopover* popover, QObject* receiver,
    const ScreenshotToolPaletteOptionPopoverEditorConfig& config,
    const std::function<void(int)>& activateValue,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    ScreenshotToolPaletteOptionPopoverEditor editor;
    editor.popover = popover;
    if (popover == nullptr || receiver == nullptr || config.options.isEmpty()) {
        return editor;
    }
    if (popover->contentWidget() != nullptr) {
        return editor;
    }

    auto* content = new QWidget();
    content->setObjectName(config.contentObjectName);
    content->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    const int columns = config.maximumColumns;
    auto* grid =
        columns > 0 && config.options.size() > columns ? new QGridLayout(content) : nullptr;
    QLayout* layout = grid ? static_cast<QLayout*>(grid) : new QHBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(config.optionSpacing);
    for (const ScreenshotToolPaletteOptionPopoverOption& option : config.options) {
        auto* button =
            createScreenshotToolPaletteToolButton(content, nullptr, option.iconRef, metrics);
        configureScreenshotToolPaletteTooltip(button, option.tooltip);
        if (grid) {
            const int index = static_cast<int>(editor.buttons.size());
            grid->addWidget(button, index / columns, index % columns);
        } else {
            layout->addWidget(button);
        }
        editor.buttons.push_back(button);
        editor.values.push_back(option.value);
        QObject::connect(button, &adqt::widgets::AdButton::clicked, receiver,
                         [popover = QPointer<adqt::widgets::AdPopover>(popover), activateValue,
                          value = option.value]() {
                             if (activateValue) {
                                 activateValue(value);
                             }
                             if (popover != nullptr) {
                                 popover->hide();
                             }
                         });
    }
    popover->setContentWidget(content);
    configureScreenshotToolPaletteOptionPopoverEditor(popover, editor.buttons, config.optionSpacing,
                                                      metrics);
    return editor;
}

void configureScreenshotToolPaletteOptionPopoverEditor(
    adqt::widgets::AdPopover* popover, const QVector<adqt::widgets::AdButton*>& buttons,
    int optionSpacing, const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (popover == nullptr) {
        return;
    }
    for (adqt::widgets::AdButton* button : buttons) {
        configureScreenshotToolPaletteBaseButton(button, nullptr, metrics);
    }
    if (QWidget* content = popover->contentWidget()) {
        if (QLayout* layout = content->layout()) {
            layout->setSpacing(optionSpacing);
            layout->invalidate();
            layout->activate();
            content->adjustSize();
        }
    }
}

void updateScreenshotToolPaletteOptionPopoverEditor(
    const QVector<adqt::widgets::AdButton*>& buttons, const QVector<int>& values, int activeValue) {
    for (int index = 0; index < buttons.size(); ++index) {
        adqt::widgets::AdButton* button = buttons.at(index);
        if (button == nullptr) {
            continue;
        }
        const bool active = index < values.size() && values.at(index) == activeValue;
        setScreenshotToolPaletteButtonActive(button, active);
    }
}

void configureScreenshotToolPaletteSelectEditor(ScreenshotToolPaletteSelectEditor& editor,
                                                const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (editor.select == nullptr || !screenshotToolPaletteMetricsApplyTo(metrics, editor.select)) {
        return;
    }
    // Keep style refreshes consistent with the toolbar's reference control height.
    auto tokens = editor.select->componentTokens();
    if (tokens.metrics.controlHeight != metrics.buttonSize) {
        tokens.metrics.controlHeight = metrics.buttonSize;
        editor.select->setComponentTokens(tokens);
    }
    editor.select->setFixedSize(qMax(1, qRound(editor.baseWidth * metrics.physicalScale)),
                                qMax(1, qRound(metrics.buttonSize * metrics.physicalScale)));
    stampScreenshotToolbarReferenceWidth(editor.select, editor.baseWidth);
}

void configureScreenshotToolPaletteSliderEditor(ScreenshotToolPaletteSliderEditor& editor,
                                                const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (editor.icon != nullptr && screenshotToolPaletteMetricsApplyTo(metrics, editor.icon)) {
        const int controlSize = qMax(1, qRound(metrics.buttonSize * metrics.physicalScale));
        const int iconSize = qMax(1, qRound(editor.baseIconSize * metrics.physicalScale));
        editor.icon->setFixedSize(controlSize, controlSize);
        stampScreenshotToolbarReferenceWidth(editor.icon, metrics.buttonSize);
        editor.icon->setPixmap(snow_shot::presentation::icons::renderTintedIconPixmap(
            editor.iconRef, QSize(iconSize, iconSize), editor.icon->devicePixelRatioF(),
            snow_shot::presentation::styles::generateThemeColorScheme().map.colorText));
    }
    if (editor.slider != nullptr && screenshotToolPaletteMetricsApplyTo(metrics, editor.slider)) {
        editor.slider->setFixedSize(qMax(1, qRound(editor.baseSliderWidth * metrics.physicalScale)),
                                    qMax(1, qRound(metrics.buttonSize * metrics.physicalScale)));
        stampScreenshotToolbarReferenceWidth(editor.slider, editor.baseSliderWidth);
    }
}

namespace {
void configureToolbarButton(adqt::widgets::AdButton* button, const char* tooltip,
                            const ScreenshotToolPaletteButtonMetrics& metrics,
                            adqt::widgets::AdButton::SizeClass sizeClass) {
    if (!screenshotToolPaletteMetricsApplyTo(metrics, button)) {
        return;
    }

    applySharedButtonAccessibility(button, tooltip);
    button->setSizeClass(sizeClass);
    button->setReferenceIconSize(QSize(metrics.iconSize, metrics.iconSize));
    button->setFixedSize(scaledMetric(metrics.buttonSize, metrics.physicalScale),
                         scaledMetric(metrics.buttonSize, metrics.physicalScale));
    stampScreenshotToolbarReferenceWidth(button, metrics.buttonSize);
}

} // namespace

void configureScreenshotToolPaletteBaseButton(adqt::widgets::AdButton* button, const char* tooltip,
                                              const ScreenshotToolPaletteButtonMetrics& metrics) {
    configureToolbarButton(button, tooltip, metrics, adqt::widgets::AdButton::SizeClass::Medium);
}

void configureScreenshotToolPaletteStyleButton(adqt::widgets::AdButton* button, const char* tooltip,
                                               const ScreenshotToolPaletteButtonMetrics& metrics) {
    configureToolbarButton(button, tooltip, metrics, adqt::widgets::AdButton::SizeClass::Small);
}

void configureScreenshotToolPaletteStyleRadioButtonGroup(
    adqt::widgets::AdRadioButtonGroup* group, const ScreenshotToolPaletteButtonMetrics& metrics,
    bool useButtonMetrics) {
    if (group == nullptr) {
        return;
    }

    bool applied = false;
    for (QAbstractButton* button : group->buttons()) {
        auto* radio = qobject_cast<adqt::widgets::AdRadio*>(button);
        if (!screenshotToolPaletteMetricsApplyTo(metrics, radio)) {
            continue;
        }
        applied = true;

        QSize baseSize = radio->property(STYLE_RADIO_BASE_SIZE_PROPERTY).toSize();
        QSize baseIconSize = radio->property(STYLE_RADIO_BASE_ICON_SIZE_PROPERTY).toSize();
        if (!baseSize.isValid() || !baseIconSize.isValid()) {
            const QSize naturalSize = radio->sizeHint();
            const QSize naturalIconSize = radio->iconSize();
            // Match the action row height without changing the Shape radio's icon-to-button
            // ratio or the horizontal padding around its icon.
            const qreal sizeRatio =
                useButtonMetrics ? qreal(metrics.buttonSize) / qMax(1, naturalSize.height()) : 1.0;
            if (!baseSize.isValid()) {
                baseSize = QSize(qMax(1, qRound(naturalSize.width() * sizeRatio)),
                                 useButtonMetrics ? metrics.buttonSize : naturalSize.height());
                radio->setProperty(STYLE_RADIO_BASE_SIZE_PROPERTY, baseSize);
            }
            if (!baseIconSize.isValid()) {
                baseIconSize = QSize(qMax(1, qRound(naturalIconSize.width() * sizeRatio)),
                                     qMax(1, qRound(naturalIconSize.height() * sizeRatio)));
                radio->setProperty(STYLE_RADIO_BASE_ICON_SIZE_PROPERTY, baseIconSize);
            }
        }

        radio->setReferenceIconSize(baseIconSize);
        radio->setFixedSize(scaledMetric(baseSize.width(), metrics.physicalScale),
                            scaledMetric(baseSize.height(), metrics.physicalScale));
        stampScreenshotToolbarReferenceWidth(radio, baseSize.width());
    }

    if (QBoxLayout* layout = group->managedLayout()) {
        int referenceWidth = 0;
        for (QAbstractButton* button : group->buttons()) {
            if (auto* radio = qobject_cast<adqt::widgets::AdRadio*>(button)) {
                referenceWidth += screenshotToolbarReferenceWidth(radio);
            }
        }
        stampScreenshotToolbarReferenceWidth(layout->parentWidget(), referenceWidth);
        if (applied) {
            layout->invalidate();
        }
    }
}

void setScreenshotToolPaletteStyleRadioIcon(adqt::widgets::AdRadio* radio,
                                            const adqt::icons::IconRef& iconRef) {
    if (radio == nullptr) {
        return;
    }

    for (QObject* child : radio->children()) {
        if (auto* binding = dynamic_cast<StyleRadioIconBinding*>(child)) {
            binding->setIconRef(iconRef);
            return;
        }
    }
    new StyleRadioIconBinding(radio, iconRef);
}

void setScreenshotToolPaletteToolButtonIcon(adqt::widgets::AdButton* button,
                                            const adqt::icons::IconRef& iconRef) {
    if (button == nullptr) {
        return;
    }

    for (QObject* child : button->children()) {
        if (auto* binding = dynamic_cast<StyleButtonIconBinding*>(child)) {
            binding->setIconRef(iconRef);
            return;
        }
    }
    button->setIconRef(iconRef);
}

void setScreenshotToolPaletteToolButtonIconDisabled(adqt::widgets::AdButton* button,
                                                    bool disabled) {
    if (button == nullptr) {
        return;
    }

    for (QObject* child : button->children()) {
        if (auto* binding = dynamic_cast<StyleButtonIconBinding*>(child)) {
            binding->setForcedDisabled(disabled);
            return;
        }
    }
}

adqt::widgets::AdButton*
createScreenshotToolPaletteToolButton(QWidget* parent, const char* tooltip,
                                      const adqt::icons::IconRef& iconRef,
                                      const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new adqt::widgets::AdButton(parent);
    configureScreenshotToolPaletteBaseButton(button, tooltip, metrics);
    new StyleButtonIconBinding(button, iconRef);
    button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    return button;
}

adqt::widgets::AdButton* createScreenshotToolPaletteActionButton(
    QWidget* parent, const char* tooltip, const adqt::icons::IconRef& iconRef, bool danger,
    bool primary, const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new adqt::widgets::AdButton(parent);
    configureScreenshotToolPaletteBaseButton(button, tooltip, metrics);
    button->setIconRef(iconRef);
    button->setButtonStyle(primary ? adqt::widgets::AdButton::ButtonStyle::Solid
                                   : adqt::widgets::AdButton::ButtonStyle::Text);
    button->setAccentRole(primary ? adqt::widgets::AdButton::AccentRole::Primary
                                  : (danger ? adqt::widgets::AdButton::AccentRole::Danger
                                            : adqt::widgets::AdButton::AccentRole::Neutral));
    return button;
}

StrokeWidthPreviewButton*
createScreenshotToolPaletteStrokeWidthButton(QWidget* parent, const char* tooltip,
                                             double strokeWidth, bool summary,
                                             const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new StrokeWidthPreviewButton(parent);
    configureScreenshotToolPaletteStyleButton(button, tooltip, metrics);
    button->setOutlined(summary);
    button->setStrokeWidth(strokeWidth);
    button->setActiveStrokeWidth(summary);
    button->setTextFallbackEnabled(summary);
    if (summary) {
        button->setCursor(Qt::SplitVCursor);
    }
    return button;
}

NumericValuePreviewButton*
createScreenshotToolPaletteNumericValueButton(QWidget* parent, const char* tooltip, double value,
                                              const QString& suffix,
                                              const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new NumericValuePreviewButton(parent);
    configureScreenshotToolPaletteStyleButton(button, tooltip, metrics);
    button->setValue(value);
    button->setSuffix(suffix);
    button->setCursor(Qt::SplitVCursor);
    return button;
}

ColorSwatchButton*
createScreenshotToolPaletteColorButton(QWidget* parent, const char* tooltip, const QColor& color,
                                       bool summary, bool swatchBorderVisible,
                                       const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new ColorSwatchButton(parent);
    configureScreenshotToolPaletteStyleButton(button, tooltip, metrics);
    button->setButtonStyle(summary ? adqt::widgets::AdButton::ButtonStyle::Outline
                                   : adqt::widgets::AdButton::ButtonStyle::Text);
    button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    button->setSwatchColor(color);
    button->setSwatchBorderVisible(swatchBorderVisible);
    return button;
}

ColorPickerSamplerButton* createScreenshotToolPaletteColorPickerSamplerButton(QWidget* parent,
                                                                              const QColor& color) {
    auto* button = new ColorPickerSamplerButton(parent);
    button->setSwatchColor(color);
    button->setSwatchBorderVisible(true);
    button->setFocusPolicy(Qt::NoFocus);
    return button;
}

adqt::widgets::AdButton*
createScreenshotToolPaletteStyleActionButton(QWidget* parent, const char* tooltip,
                                             const adqt::icons::IconRef& iconRef,
                                             const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = createScreenshotToolPaletteToolButton(parent, tooltip, iconRef, metrics);
    button->setSizeClass(adqt::widgets::AdButton::SizeClass::Small);
    return button;
}

IconValuePreviewTrigger* createScreenshotToolPaletteIconValuePreviewTrigger(
    QWidget* parent, const char* tooltip, const adqt::icons::IconRef& iconRef,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* trigger = new IconValuePreviewTrigger(parent);
    trigger->setValueIconRef(iconRef);
    configureScreenshotToolPaletteStyleButton(trigger, tooltip, metrics);
    configureScreenshotToolPaletteIconValuePreviewTrigger(trigger, metrics);
    return trigger;
}

void configureScreenshotToolPaletteIconValuePreviewTrigger(
    IconValuePreviewTrigger* trigger, const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (!screenshotToolPaletteMetricsApplyTo(metrics, trigger)) {
        return;
    }

    configureScreenshotToolPaletteStyleButton(trigger, nullptr, metrics);
    trigger->setIconSize(metrics.iconSize);
}

StrokeStylePreviewButton*
createScreenshotToolPaletteStrokeStyleButton(QWidget* parent, const char* tooltip,
                                             SnowCanvasStrokeStyle strokeStyle,
                                             const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new StrokeStylePreviewButton(parent);
    configureScreenshotToolPaletteStyleButton(button, tooltip, metrics);
    button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    button->setStrokeStyle(strokeStyle);
    return button;
}

FillStylePreviewButton* createScreenshotToolPaletteFillStyleButton(
    QWidget* parent, const char* tooltip, const QColor& color, SnowCanvasFillStyle fillStyle,
    bool summary, const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new FillStylePreviewButton(parent);
    configureScreenshotToolPaletteStyleButton(button, tooltip, metrics);
    button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    button->setFillColor(color);
    button->setFillStyle(fillStyle);
    button->setOuterBorderVisible(summary);
    return button;
}

CornerRadiusEditorButton*
createScreenshotToolPaletteCornerRadiusEditor(QWidget* parent, const char* tooltip,
                                              const adqt::icons::IconRef& iconRef, int cornerRadius,
                                              const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new IconNumericValuePreviewButton(parent);
    configureScreenshotToolPaletteCornerRadiusEditor(button, metrics);
    applySharedButtonAccessibility(button, tooltip);
    button->setCornerIconRef(iconRef);
    button->setCornerRadius(cornerRadius);
    button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    button->setCursor(Qt::SplitVCursor);
    return button;
}

void configureScreenshotToolPaletteCornerRadiusEditor(
    CornerRadiusEditorButton* button, const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (!screenshotToolPaletteMetricsApplyTo(metrics, button)) {
        return;
    }
    configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
    button->setFixedWidth(scaledMetric(CORNER_RADIUS_EDITOR_WIDTH, metrics.physicalScale));
    stampScreenshotToolbarReferenceWidth(button, CORNER_RADIUS_EDITOR_WIDTH);
}

IconNumericValuePreviewButton* createScreenshotToolPaletteIconNumericValueButton(
    QWidget* parent, const char* tooltip, const adqt::icons::IconRef& iconRef, int value,
    const QString& valueWidthReference, const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new IconNumericValuePreviewButton(parent);
    button->setIconRef(iconRef);
    button->setValue(value);
    button->setValueWidthReference(valueWidthReference);
    configureScreenshotToolPaletteIconNumericValueButton(button, metrics);
    applySharedButtonAccessibility(button, tooltip);
    button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    button->setCursor(Qt::SplitVCursor);
    return button;
}

void configureScreenshotToolPaletteIconNumericValueButton(
    IconNumericValuePreviewButton* button, const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (!screenshotToolPaletteMetricsApplyTo(metrics, button)) {
        return;
    }
    configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
    button->setFixedWidth(scaledMetric(WATERMARK_NUMERIC_EDITOR_WIDTH, metrics.physicalScale));
    stampScreenshotToolbarReferenceWidth(button, WATERMARK_NUMERIC_EDITOR_WIDTH);
}

IconNumericValuePreviewButton*
createScreenshotToolPaletteRecordingDelayEditor(QWidget* parent, const char* tooltip,
                                                const adqt::icons::IconRef& iconRef, int seconds,
                                                const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* button = new IconNumericValuePreviewButton(parent);
    button->setIconRef(iconRef);
    button->setValue(seconds);
    button->setValueSuffix(QStringLiteral("s"));
    button->setValueWidthReference(QStringLiteral("10s"));
    configureScreenshotToolPaletteRecordingDelayEditor(button, metrics);
    applySharedButtonAccessibility(button, tooltip);
    button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
    button->setCursor(Qt::SplitVCursor);
    return button;
}

void configureScreenshotToolPaletteScrollingIntervalEditor(
    IconNumericValuePreviewButton* button, const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (!screenshotToolPaletteMetricsApplyTo(metrics, button)) {
        return;
    }
    configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
    // These editors use the taller action row and paint their own value labels.
    QFont valueFont = button->font();
    valueFont.setPixelSize(15);
    button->setReferenceFont(valueFont);
    constexpr int referenceWidth = 96;
    button->setFixedWidth(scaledMetric(referenceWidth, metrics.physicalScale));
    stampScreenshotToolbarReferenceWidth(button, referenceWidth);
}

void configureScreenshotToolPaletteRecordingDelayEditor(
    IconNumericValuePreviewButton* button, const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (!screenshotToolPaletteMetricsApplyTo(metrics, button)) {
        return;
    }
    configureScreenshotToolPaletteStyleButton(button, nullptr, metrics);
    button->setFixedWidth(scaledMetric(RECORDING_DELAY_EDITOR_WIDTH, metrics.physicalScale));
    stampScreenshotToolbarReferenceWidth(button, RECORDING_DELAY_EDITOR_WIDTH);
}

void StrokeWidthPreviewButton::commitControlScale(
    const adqt::widgets::AdControlScaleContext& context) {
    adqt::widgets::AdButton::commitControlScale(context);
    setPhysicalScale(context.logicalScale);
}

void NumericValuePreviewButton::commitControlScale(
    const adqt::widgets::AdControlScaleContext& context) {
    adqt::widgets::AdButton::commitControlScale(context);
    setPhysicalScale(context.logicalScale);
}

void ColorSwatchButton::commitControlScale(const adqt::widgets::AdControlScaleContext& context) {
    adqt::widgets::AdButton::commitControlScale(context);
    setPhysicalScale(context.logicalScale);
}

void IconValuePreviewTrigger::commitControlScale(
    const adqt::widgets::AdControlScaleContext& context) {
    adqt::widgets::AdButton::commitControlScale(context);
    setPhysicalScale(context.logicalScale);
}

void StrokeStylePreviewButton::commitControlScale(
    const adqt::widgets::AdControlScaleContext& context) {
    adqt::widgets::AdButton::commitControlScale(context);
    setPhysicalScale(context.logicalScale);
}

void FillStylePreviewButton::commitControlScale(
    const adqt::widgets::AdControlScaleContext& context) {
    adqt::widgets::AdButton::commitControlScale(context);
    setPhysicalScale(context.logicalScale);
}

void IconNumericValuePreviewButton::commitControlScale(
    const adqt::widgets::AdControlScaleContext& context) {
    adqt::widgets::AdButton::commitControlScale(context);
    setPhysicalScale(context.logicalScale);
}
