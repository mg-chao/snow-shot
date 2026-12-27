#include "screenshottoolpalettestylecontrols.h"
#include "snow_shot/presentation/components/windowconfirmation.h"
#include "screenshottoolbarperfinstrumentation.h"

#include "screenshottoolpalettestylepresets.h"

#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/screenshotdefaultstyles.h"
#include "snow_shot/presentation/screenshottoolpalette.h"

#include "antd_icons.h"
#include "widgets/color_picker.h"
#include "widgets/alert.h"
#include "widgets/button.h"
#include "widgets/form.h"
#include "widgets/input_line_edit.h"
#include "widgets/input_number.h"
#include "widgets/input_text_edit.h"
#include "widgets/radio.h"
#include "widgets/modal.h"
#include "widgets/popover.h"
#include "widgets/select.h"
#include "widgets/slider.h"
#include "widgets/radio_button_group.h"
#include "theme/theme_manager.h"

#include <QAbstractItemDelegate>
#include <QAbstractButton>
#include <QApplication>
#include <QBoxLayout>
#include <QCoreApplication>
#include <QDate>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListView>
#include <QMouseEvent>
#include <QObject>
#include <QPainter>
#include <QPointer>
#include <QRegularExpressionValidator>
#include <QSignalBlocker>
#include <QSpacerItem>
#include <QStandardItem>
#include <QStandardItemModel>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTextDocument>
#include <QTime>
#include <QVBoxLayout>
#include <QWidget>

#include <utility>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <type_traits>

namespace {
[[maybe_unused]] quint64 propertyGroupCount(quint32 groups, quint32 allGroups) {
    quint64 count = 0;
    for (quint32 remaining = groups & allGroups; remaining != 0; remaining &= remaining - 1) {
        ++count;
    }
    return count;
}

namespace outlined_icons = adqt::icons::antd::outlined;
namespace custom_outlined_icons = snow_shot::presentation::icons::custom::outlined;
namespace style_presets = snow_shot::presentation::style_presets;
constexpr int kCornerRadiusLeadingSpacing = 4;
constexpr int kTextStrokeColorTrailingSpacing = 4;
constexpr int kSequenceNumberTrailingSpacing = 4;
constexpr int kSequenceNumberInputWidth = 64;
constexpr int kWatermarkTextWidth = 135;
constexpr int kWatermarkEditorWidth = 320;
constexpr int kWatermarkTemplateActionWidth = 32;
constexpr int kWatermarkTemplateActionIconSize = 16;
constexpr int kOpacitySliderWidth = 96;
constexpr int kCompactSliderIconSize = 16;
constexpr int kCompactSliderWidth = 96;
constexpr double kFontSizeSliderMaximum = 83.0;
constexpr double kMinWatermarkFontSize = snow_canvas_style_limits::minimumFontSize;
constexpr double kMaxWatermarkFontSize = snow_canvas_style_limits::maximumWatermarkFontSize;

bool shouldEnableSolidFill(const QColor& color, const QColor& currentColor,
                           SnowCanvasFillStyle style, bool colorMixed, bool styleMixed) {
    return !styleMixed && style == SnowCanvasFillStyle::Border && color.isValid() &&
           (colorMixed || color != currentColor);
}

QString encodeWatermarkToolbarText(const QString& value) {
    QString summary;
    summary.reserve(value.size());
    qsizetype backslashes = 0;
    for (QChar character : snowCanvasNormalizeWatermarkLineBreaks(value)) {
        // Double literal backslashes only before 'n' or a newline so other paths stay readable.
        if (backslashes > 0 && (character == u'n' || character == u'\n')) {
            summary.append(QString(backslashes, u'\\'));
        }
        if (character == u'\n') {
            summary.append(QStringLiteral("\\n"));
        } else {
            summary.append(character);
        }
        backslashes = character == u'\\' ? backslashes + 1 : 0;
    }
    return summary;
}

QString decodeWatermarkToolbarText(const QString& summary) {
    QString value;
    value.reserve(summary.size());
    qsizetype backslashes = 0;
    for (QChar character : snowCanvasNormalizeWatermarkLineBreaks(summary)) {
        if (character == u'n' && backslashes > 0) {
            // Each pair is one literal backslash. An unpaired backslash starts the newline.
            value.chop((backslashes + 1) / 2);
            if (backslashes % 2 != 0) {
                character = u'\n';
            }
        }
        value.append(character);
        backslashes = character == u'\\' ? backslashes + 1 : 0;
    }
    return value;
}

class WatermarkTextPopupFocus final : public QObject {
  public:
    explicit WatermarkTextPopupFocus(adqt::widgets::AdPopover* popup)
        : QObject(popup), m_popup(popup) {
        connect(popup, &adqt::widgets::AdPopover::popupOpening, this,
                [this] { m_previousWindow = QApplication::activeWindow(); });
        connect(popup, &adqt::widgets::AdPopover::visibleChanged, this, [this](bool visible) {
            if (visible) {
                qApp->installEventFilter(this);
                const QPointer<WatermarkTextPopupFocus> lifetime(this);
                focusEditor();
                if (lifetime)
                    QMetaObject::invokeMethod(this, &WatermarkTextPopupFocus::focusEditor,
                                              Qt::QueuedConnection);
                return;
            }
            qApp->removeEventFilter(this);
            if (m_previousWindow != nullptr) {
                const QPointer<QWidget> previous = m_previousWindow;
                const QPointer<QWidget> surface = m_popup->surfaceWidget();
                const QPointer<adqt::widgets::AdPopover> popup(m_popup);
                QMetaObject::invokeMethod(
                    previous,
                    [previous, surface, popup] {
                        QWidget* active = QApplication::activeWindow();
                        if (previous && previous->isVisible() && (!popup || !popup->isVisible()) &&
                            (active == nullptr || active == surface)) {
                            previous->activateWindow();
                        }
                    },
                    Qt::QueuedConnection);
            }
        });
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        auto* widget = qobject_cast<QWidget*>(watched);
        if (!widget || !m_popup->isVisible()) {
            return false;
        }
        for (QWidget* current = widget; current != nullptr; current = current->parentWidget()) {
            if (current == m_popup->sourceWidget()) {
                return false;
            }
            if (current == m_popup->surfaceWidget()) {
                if (event->type() == QEvent::ShortcutOverride) {
                    const int key = static_cast<QKeyEvent*>(event)->key();
                    if (key == Qt::Key_Escape || key == Qt::Key_Return || key == Qt::Key_Enter) {
                        event->accept();
                        return true;
                    }
                } else if (event->type() == QEvent::KeyPress &&
                           static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
                    event->accept();
                    m_popup->hide();
                    return true;
                }
                return false;
            }
        }
        // The capture canvas and floating toolbar can belong to different Qt windows.
        if (event->type() == QEvent::MouseButtonPress ||
            event->type() == QEvent::MouseButtonDblClick || event->type() == QEvent::TouchBegin) {
            const QPointer<QWidget> target(widget);
            m_popup->hide();
            return target.isNull();
        }
        return false;
    }

  private:
    void focusEditor() {
        QWidget* surface = m_popup->surfaceWidget();
        QWidget* content = m_popup->contentWidget();
        if (!m_popup->isVisible() || !surface || !surface->isVisible() || !content)
            return;
        const QPointer<adqt::widgets::AdTextEdit> editor(
            content->findChild<adqt::widgets::AdTextEdit*>());
        if (!editor || editor->hasFocus())
            return;
        surface->activateWindow();
        if (editor)
            editor->setFocus(Qt::PopupFocusReason);
    }

    adqt::widgets::AdPopover* m_popup;
    QPointer<QWidget> m_previousWindow;
};

void loadWatermarkTextEditor(adqt::widgets::AdTextEdit* editor, const QString& text) {
    editor->QTextEdit::setPlainText(text);
    editor->moveCursor(QTextCursor::End);
}

constexpr char kRoleOutlineStroke[] = "outline-stroke";
constexpr char kRoleOutlineWidth[] = "outline-width";
constexpr char kRoleShapeFill[] = "shape-fill";
constexpr char kRoleHighlightMode[] = "highlight-mode";
constexpr char kRoleHighlightColor[] = "highlight-color";
constexpr char kRoleHighlightBorder[] = "highlight-border";
constexpr char kRoleBrushWidth[] = "brush-width";
constexpr char kRoleMaskColor[] = "mask-color";
constexpr char kRoleOpacity[] = "opacity";
constexpr char kRoleForegroundColor[] = "foreground-color";
constexpr char kRoleTextFont[] = "text-font";
constexpr char kRoleTextFill[] = "text-fill";
constexpr char kRoleCornerRadius[] = "corner-radius";
constexpr char kRoleMagnifierRadius[] = "magnifier-corner-radius";
constexpr char kRoleShapeKind[] = "shape-kind";
constexpr char kRoleArrowType[] = "arrow-type";
constexpr char kRoleLineType[] = "line-type";
constexpr char kRoleBrushMode[] = "brush-mode";
constexpr char kSignatureBrushMode[] = "icon-options:brush-mode";
constexpr char kRoleArrowOutline[] = "arrow-outline";
constexpr char kSignatureArrowOutline[] = "width-color:arrow-outline";
constexpr char kRoleArrowRatio[] = "arrow-ratio";
constexpr char kSignatureArrowRatio[] = "numeric:arrow-ratio";
constexpr char kRoleArrowShaft[] = "arrow-shaft-type";
constexpr char kSignatureArrowShaft[] = "icon-options:arrow-shaft-type";
constexpr char kRoleStartArrowhead[] = "start-arrowhead";
constexpr char kRoleEndArrowhead[] = "end-arrowhead";
constexpr char kRoleTextEmphasis[] = "text-emphasis";
constexpr char kSignatureTextEmphasis[] = "toggle:bold-italic";
constexpr char kRoleTextAlignment[] = "text-alignment";
constexpr char kRoleTextStroke[] = "text-stroke";
constexpr char kRoleSerialValue[] = "serial-value";
constexpr char kRoleSerialType[] = "serial-type";
constexpr char kRoleSerialNumericType[] = "serial-numeric-type";
constexpr char kRoleFilterMode[] = "filter-mode";
constexpr char kRoleEraserMode[] = "eraser-mode";
[[maybe_unused]] constexpr const char* kEraserTranslations[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush eraser width %1 (%2px)"),
};
[[maybe_unused]] constexpr const char* kBrushTranslations[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Regular brush"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Pressure-sensitive brush"),
};
constexpr char kRoleFilterType[] = "filter-type";
constexpr char kRoleFilterRegions[] = "filter-regions";
constexpr char kRoleFilterColor[] = "filter-color";
constexpr char kRoleFilterIntensity[] = "filter-intensity";
constexpr char kRoleWatermarkText[] = "watermark-text";
constexpr char kRoleWatermarkFont[] = "watermark-font";
constexpr char kRoleWatermarkTemplate[] = "watermark-template";
constexpr char kRoleAngle[] = "angle";
constexpr char kRoleGap[] = "gap";

constexpr char kSignatureStroke[] = "stroke:colors:styles";
constexpr char kSignatureStrokeWidth[] = "numeric:stroke-widths-2-4-8";
constexpr char kSignatureShapeFill[] = "fill:shape-colors";
constexpr char kSignatureHighlightMode[] = "radio:highlight-mode";
constexpr char kSignatureHighlightColor[] = "color:text-colors";
constexpr char kSignatureHighlightBorder[] = "width-color:highlight";
constexpr char kSignatureBrushWidth[] = "numeric:size-presets";
constexpr char kSignatureMaskColor[] = "color:text-colors:mask";
constexpr char kSignatureOpacity[] = "slider:opacity-0-100";
constexpr char kSignatureForegroundColor[] = "color:text-colors:foreground";
constexpr char kSignatureTextFont[] = "font:text-size-presets";
constexpr char kSignatureTextFill[] = "fill:text-colors";
constexpr char kSignatureCornerRadius[] = "numeric:corner-radius";
constexpr char kSignatureShapeKind[] = "radio:shape-kind";
constexpr char kSignatureBubbleShapeKind[] = "radio:speech-bubble-shape-kind";
constexpr char kSignatureArrowType[] = "radio:arrow-type";
constexpr char kSignatureLineType[] = "radio:line-type";
constexpr char kSignatureArrowhead[] = "icon-options:arrowhead";
constexpr char kSignatureTextAlignment[] = "icon-options:text-align";
constexpr char kSignatureTextStroke[] = "width-color:text-stroke";
constexpr char kSignatureSerialValue[] = "serial-value";
constexpr char kSignatureSerialType[] = "radio:serial-type";
constexpr char kSignatureSerialNumericType[] = "radio:serial-numeric-type";
constexpr char kSignatureFilterMode[] = "radio:filter-mode";
constexpr char kSignatureEraserMode[] = "radio:eraser-mode";
constexpr char kSignatureFilterType[] = "select:filter-types";
constexpr char kSignatureAutoFilterType[] = "select:auto-filter-types";
constexpr char kSignatureFilterRegions[] = "select:filter-regions";
constexpr char kSignatureFilterIntensity[] = "slider:filter-intensity";
constexpr char kSignatureWatermarkText[] = "line-edit:watermark";
constexpr char kSignatureWatermarkFont[] = "font:watermark-presets";
constexpr char kSignatureWatermarkTemplate[] = "select:watermark-template";
constexpr char kSignatureAngle[] = "numeric:angle";
constexpr char kSignatureGap[] = "numeric:gap";

[[maybe_unused]] constexpr const char* kDistanceTranslationSources[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Distance annotation"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Distance stroke color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Distance stroke color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Distance stroke width %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Actual distance value"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Decimal places"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Integers"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "1 decimal place"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "2 decimal places"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "3 decimal places"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Endpoint style"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "cm"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "mm"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "m"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "km"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "px"),
};

constexpr char kRoleDistanceColor[] = "distance-color";
constexpr char kRoleDistanceValue[] = "distance-value";
constexpr char kRoleDistanceUnit[] = "distance-unit";
constexpr char kRoleDistanceDecimals[] = "distance-decimals";
constexpr char kRoleDistanceScale[] = "distance-scale";
constexpr char kRoleDistanceEndpoint[] = "distance-endpoint";
constexpr char kSignatureDistanceValue[] = "input:distance-value";
constexpr char kSignatureDistanceUnit[] = "editor:distance-unit";
constexpr char kSignatureDistanceDecimals[] = "select:distance-decimals";
constexpr char kRoleMagnifierColor[] = "magnifier-color";
constexpr char kRoleMagnifierWidth[] = "magnifier-width";
constexpr char kRoleMagnifierShape[] = "magnifier-shape";
constexpr char kRoleMagnifierSharp[] = "magnifier-sharp";
constexpr char kRoleMagnifierFactor[] = "magnifier-factor";
constexpr char kRoleMagnifierConnection[] = "magnifier-connection";
constexpr char kRoleMagnifierSourceOutline[] = "magnifier-source-outline";
constexpr char kRoleMagnifierArrowhead[] = "magnifier-arrowhead";
constexpr char kRoleMagnifierArrowRatio[] = "magnifier-arrow-ratio";
constexpr char kSignatureMagnifierSharp[] = "toggle:magnifier-sharp";
constexpr char kSignatureMagnifierFactor[] = "numeric:magnifier-factor";
constexpr char kSignatureMagnifierConnection[] = "radio:magnifier-connection";
constexpr char kSignatureMagnifierSourceOutline[] = "toggle:magnifier-source-outline";
[[maybe_unused]] constexpr const char* kMagnifierTranslationSources[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Magnifier"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Magnifier shape"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Magnifier stroke color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Magnifier stroke color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Magnifier stroke width %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Connection type"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "None"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Leader line"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Gradient"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Source region outline"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Leader line arrowhead"),
};
constexpr char kRoleAngleColor[] = "angle-color";
constexpr char kRoleSymbolType[] = "symbol-type";
constexpr char kSignatureSymbolType[] = "radio:symbol-type";
constexpr char kRoleSymbolSize[] = "symbol-size";
constexpr char kRoleBracketColor[] = "bracket-color";
constexpr char kRoleAngleType[] = "angle-type";
constexpr char kSignatureAngleType[] = "radio:angle-type";
constexpr char kRoleAngleUnit[] = "angle-unit";
constexpr char kRoleAngleDecimals[] = "angle-decimals";
constexpr char kSignatureAngleUnit[] = "radio:angle-unit";
constexpr char kSignatureAngleDecimals[] = "select:angle-decimals";

constexpr quint32 angleProperty(SnowCanvasAngleStyleProperty property) {
    return static_cast<quint32>(property);
}

constexpr quint32 bracketProperty(SnowCanvasBracketStyleProperty property) {
    return static_cast<quint32>(property);
}

[[maybe_unused]] constexpr const char* kAngleTranslationSources[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Symbol annotation"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Symbol type"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Bracket"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Check Mark"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Cross"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Symbol stroke color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Symbol stroke color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Symbol stroke width %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Angle annotation"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Angle stroke color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Angle stroke color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Angle stroke width %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Angle type"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "360° angle"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "180° angle"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Angle unit"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Degrees"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Radians"),
};

class DistanceValueTextPolicy final : public adqt::widgets::AdInputNumberTextPolicy {
  public:
    explicit DistanceValueTextPolicy(QObject* parent) : AdInputNumberTextPolicy(parent) {}

    QString formatText(const QString& canonicalText, bool editing, const QString&) const override {
        return editing ? QString() : canonicalText;
    }
};

QVector<QByteArray> styleEditorRoles(ScreenshotToolPalette::Tool tool) {
    using Tool = ScreenshotToolPalette::Tool;
    switch (tool) {
    case Tool::SpeechBubble:
    case Tool::Shape:
        return {"shape-kind", kRoleOutlineStroke, kRoleOutlineWidth, kRoleShapeFill,
                kRoleCornerRadius};
    case Tool::Line:
        return {kRoleOutlineStroke, kRoleOutlineWidth, kRoleLineType, kRoleShapeFill};
    case Tool::Brush:
        return {kRoleOutlineStroke, kRoleOutlineWidth, kRoleBrushMode, kRoleShapeFill};
    case Tool::Distance:
        return {kRoleDistanceColor,    kRoleOutlineWidth,  kRoleDistanceValue,   kRoleDistanceUnit,
                kRoleDistanceDecimals, kRoleDistanceScale, kRoleDistanceEndpoint};
    case Tool::Magnifier:
        return {kRoleMagnifierShape,      kRoleMagnifierColor,         kRoleMagnifierWidth,
                kRoleMagnifierRadius,     kRoleMagnifierSharp,         kRoleMagnifierFactor,
                kRoleMagnifierConnection, kRoleMagnifierSourceOutline, kRoleMagnifierArrowRatio,
                kRoleMagnifierArrowhead};
    case Tool::Angle:
        return {kRoleAngleColor, kRoleOutlineWidth, kRoleAngleType, kRoleAngleUnit,
                kRoleAngleDecimals};
    case Tool::Bracket:
        return {kRoleSymbolType, kRoleBracketColor, kRoleOutlineWidth, kRoleSymbolSize};
    case Tool::Arrow:
        return {kRoleOutlineStroke, kRoleOutlineWidth, "arrow-type",   kRoleArrowRatio,
                "start-arrowhead",  kRoleArrowShaft,   "end-arrowhead"};
    case Tool::RectangleHighlight:
    case Tool::BrushHighlight:
        return {kRoleHighlightMode, kRoleHighlightColor, kRoleHighlightBorder, kRoleBrushWidth};
    case Tool::Spotlight:
        return {kRoleShapeKind, kRoleMaskColor, kRoleOpacity, kRoleCornerRadius};
    case Tool::Text:
        return {kRoleForegroundColor, kRoleTextFont, kRoleTextEmphasis, "text-alignment",
                "text-stroke",        kRoleTextFill, kRoleCornerRadius};
    case Tool::SequenceNumber:
        return {kRoleForegroundColor, kRoleSerialType, kRoleSerialNumericType,
                "serial-value",       kRoleTextFont,   kRoleTextFill};
    case Tool::AutoFilter:
    case Tool::RectangleFilter:
    case Tool::BrushFilter:
        return {kRoleFilterMode,      kRoleFilterType,  kRoleBrushWidth,
                kRoleFilterIntensity, kRoleFilterColor, kRoleFilterRegions};
    case Tool::Eraser:
    case Tool::RectangleEraser:
    case Tool::BrushEraser:
    case Tool::SmartEraser:
        return {kRoleEraserMode, kRoleBrushWidth};
    case Tool::Watermark:
        return {kRoleForegroundColor, "watermark-text",       "watermark-font", kRoleTextEmphasis,
                kRoleTextAlignment,   kRoleWatermarkTemplate, "angle",          "gap",
                kRoleOpacity};
    default:
        return {};
    }
}

QString watermarkTemplateText(const char* source) {
    return QCoreApplication::translate("ScreenshotToolPalette", source);
}

QString watermarkFieldTooltip(const QString& label, const QString& summary) {
    if (summary.isEmpty()) {
        return label;
    }
    return QStringLiteral("<p>%1</p><div style=\"white-space: pre-wrap\">%2</div>")
        .arg(label.toHtmlEscaped(), summary.toHtmlEscaped());
}

bool isWatermarkTemplateKey(const QString& key) {
    return key.startsWith(QStringLiteral("watermark-template:"));
}

int watermarkTemplateIndex(const QString& key) {
    if (!isWatermarkTemplateKey(key)) {
        return -1;
    }
    bool ok = false;
    const int index = key.sliced(QStringLiteral("watermark-template:").size()).toInt(&ok);
    return ok ? index : -1;
}

QRect watermarkTemplateActionRect(const QRect& optionRect) {
    return QRect(optionRect.right() - kWatermarkTemplateActionWidth + 1, optionRect.top(),
                 kWatermarkTemplateActionWidth, optionRect.height());
}

class WatermarkTemplateOptionActionDelegate final : public QAbstractItemDelegate {
  public:
    using DeleteRequested = std::function<void(const QString&)>;

    WatermarkTemplateOptionActionDelegate(adqt::widgets::AdSelect* select, QListView* view,
                                          QAbstractItemDelegate* baseDelegate,
                                          DeleteRequested deleteRequested)
        : QAbstractItemDelegate(select), m_select(select), m_view(view),
          m_baseDelegate(baseDelegate), m_deleteRequested(std::move(deleteRequested)) {
        if (m_view != nullptr && m_view->viewport() != nullptr) {
            m_view->viewport()->installEventFilter(this);
        }
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        return m_baseDelegate != nullptr ? m_baseDelegate->sizeHint(option, index) : QSize();
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        if (m_baseDelegate != nullptr) {
            m_baseDelegate->paint(painter, option, index);
        }
        if (painter == nullptr || m_select == nullptr || m_view == nullptr ||
            (option.state & QStyle::State_MouseOver) == 0) {
            return;
        }
        const QString key = index.data(Qt::UserRole).toString();
        if (!isWatermarkTemplateKey(key)) {
            return;
        }

        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(m_view);
        const bool actionHovered = m_hoveredActionKey == key;
        const QRect actionRect = watermarkTemplateActionRect(option.rect);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        painter->fillRect(actionRect.adjusted(-4, 0, 0, 0), theme.colorBgElevated);
        painter->fillRect(actionRect.adjusted(-4, 0, 0, 0), theme.colorFillTertiary);
        if (actionHovered) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(theme.colorErrorBgHover);
            painter->drawRoundedRect(actionRect.adjusted(-4, 2, -2, -2), 4, 4);
        }
        const auto colors = adqt::icons::IconColors::primary(actionHovered ? theme.colorErrorHover
                                                                           : theme.colorError);
        const QPixmap icon = adqt::icons::renderIconPixmap(
            outlined_icons::IconDelete(colors),
            {QSize(kWatermarkTemplateActionIconSize, kWatermarkTemplateActionIconSize),
             m_view->devicePixelRatioF()});
        if (!icon.isNull()) {
            painter->drawPixmap(
                QPoint(actionRect.center().x() - kWatermarkTemplateActionIconSize / 2,
                       actionRect.center().y() - kWatermarkTemplateActionIconSize / 2),
                icon);
        }
        painter->restore();
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        QWidget* viewport = m_view != nullptr ? m_view->viewport() : nullptr;
        if (watched != viewport || event == nullptr) {
            return QAbstractItemDelegate::eventFilter(watched, event);
        }
        if (event->type() == QEvent::Leave) {
            setHoveredActionKey(QString());
            m_pressedActionKey.clear();
            return false;
        }
        if (event->type() != QEvent::MouseMove && event->type() != QEvent::MouseButtonPress &&
            event->type() != QEvent::MouseButtonRelease &&
            event->type() != QEvent::MouseButtonDblClick) {
            return false;
        }

        auto* mouseEvent = static_cast<QMouseEvent*>(event);
        const QModelIndex index = m_view->indexAt(mouseEvent->position().toPoint());
        const QString key = index.data(Qt::UserRole).toString();
        const bool overAction = index.isValid() && isWatermarkTemplateKey(key) &&
                                watermarkTemplateActionRect(m_view->visualRect(index))
                                    .contains(mouseEvent->position().toPoint());
        setHoveredActionKey(overAction ? key : QString());
        if (event->type() == QEvent::MouseMove || mouseEvent->button() != Qt::LeftButton) {
            return false;
        }
        if (event->type() == QEvent::MouseButtonPress ||
            event->type() == QEvent::MouseButtonDblClick) {
            if (!overAction) {
                m_pressedActionKey.clear();
                return false;
            }
            m_pressedActionKey = key;
            return true;
        }
        if (event->type() == QEvent::MouseButtonRelease && !m_pressedActionKey.isEmpty()) {
            const QString pressedKey = m_pressedActionKey;
            m_pressedActionKey.clear();
            if (overAction && key == pressedKey && m_deleteRequested) {
                m_deleteRequested(key);
            }
            return true;
        }
        return false;
    }

  private:
    void setHoveredActionKey(const QString& key) {
        if (m_hoveredActionKey == key) {
            return;
        }
        m_hoveredActionKey = key;
        if (m_view != nullptr && m_view->viewport() != nullptr) {
            m_view->viewport()->update();
        }
    }

    QPointer<adqt::widgets::AdSelect> m_select;
    QPointer<QListView> m_view;
    QPointer<QAbstractItemDelegate> m_baseDelegate;
    DeleteRequested m_deleteRequested;
    QString m_hoveredActionKey;
    QString m_pressedActionKey;
};

QWidget* createRawEditorRoot(QBoxLayout* layout, QWidget* parent, const char* role,
                             const char* signature) {
    if (layout == nullptr || parent == nullptr) {
        return nullptr;
    }
    auto* root = new QWidget(parent);
    root->setProperty("screenshotStyleEditorRoot", true);
    root->setProperty("screenshotStyleEditorRole", role);
    root->setProperty("screenshotStyleEditorSignature", signature);
    root->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto* rootLayout = new QHBoxLayout(root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(4);
    layout->addWidget(root);
    return root;
}

void finalizeRawEditorRoot(QWidget* root) {
    if (root == nullptr || root->layout() == nullptr) {
        return;
    }
    int referenceWidth = 0;
    int widgetCount = 0;
    for (int index = 0; index < root->layout()->count(); ++index) {
        QWidget* widget = root->layout()->itemAt(index)->widget();
        if (widget == nullptr) {
            continue;
        }
        const int childWidth = screenshotToolbarReferenceWidth(widget);
        referenceWidth += childWidth > 0 ? childWidth : widget->sizeHint().width();
        ++widgetCount;
    }
    referenceWidth += std::max(0, widgetCount - 1) * 4;
    stampScreenshotToolbarReferenceWidth(root, referenceWidth);
}

[[maybe_unused]] constexpr const char* kStyleControlTranslations[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Rectangle"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Ellipse"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Diamond"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Thought bubble"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Stroke color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Stroke color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Stroke width %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Fill color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Fill color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Fill color transparent"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Straight line"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Curved line"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Highlight color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Highlight color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Highlight outline width"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Highlight outline width %1px"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Highlight outline color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush highlight color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush highlight color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow width %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text font size %1 (%2px)"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text font family"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Font family"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Default font"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mixed"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text alignment"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow outline color transparent"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow outline color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text outline color transparent"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text outline color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text background color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text background color transparent"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text background color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark text"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark font family"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Template"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "No templates yet"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Add"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Add template"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Template name"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Template value"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Template %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Please enter a template name"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Please enter a template value"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette",
                      "{text} represents the current watermark text; timestamp formats such as "
                      "{YYYY-MM-DD_HH-mm-ss} are supported"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Cancel"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Delete"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Delete template"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette",
                      "Delete template \"%1\"? This action cannot be undone"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number font size %1px"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number font family"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number background color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number background color transparent"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number background color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mask color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mask color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush mosaic width %1 (%2px)"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Dashed stroke"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Dotted stroke"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Solid stroke"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Architect"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Artist"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Cartoonist"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Crosshatched fill"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Hatched fill"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Solid fill"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "No fill"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Pick color from canvas"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush highlight width %1 (%2px)"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Dashed arrow line"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Dotted arrow line"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Solid arrow line"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Align text left"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Align text center"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Align text right"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Crosshatched text background"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Hatched text background"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Solid text background"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark font size %1 (%2px)"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark angle"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Crosshatched sequence number background"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Hatched sequence number background"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Solid sequence number background"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "%1 (unavailable)"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Opacity"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Adjust opacity"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mosaic type"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mosaic"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Gaussian blur"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Grayscale"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Inversion"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Emboss"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brightness"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Smart erase"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Solid fill color"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Solid fill color %1"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Mosaic intensity"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Adjust mosaic intensity"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush mosaic"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Rectangle mosaic"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush highlight"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Rectangle highlight"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number (scroll to adjust)"),
};

[[maybe_unused]] constexpr const char* kArrowShaftTranslations[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow shaft type"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Plain shaft"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Tapered shaft"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette",
                      "Tapered shafts support standard, triangle, triangle outline, and indented "
                      "triangle arrowheads"),
};

[[maybe_unused]] constexpr const char* kStartArrowheadOptionTranslations[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead none"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead standard"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead bar"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead dot"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead circle"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead circle outline"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead triangle"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead triangle outline"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead diamond"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead diamond outline"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead crowfoot one"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead crowfoot many"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead crowfoot one or many"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Start arrowhead indented triangle"),
};

[[maybe_unused]] constexpr const char* kEndArrowheadOptionTranslations[] = {
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead none"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead standard"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead bar"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead dot"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead circle"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead circle outline"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead triangle"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead triangle outline"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead diamond"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead diamond outline"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead crowfoot one"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead crowfoot many"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead crowfoot one or many"),
    QT_TRANSLATE_NOOP("ScreenshotToolPalette", "End arrowhead indented triangle"),
};

int defaultCornerRadius() {
    return qRound(
        snow_shot::presentation::screenshotCanvasStyleDefaults().rectangle.cornerRadii.topLeft);
}

SnowCanvasShapeStyle shapeStyleFromArrowStyle(const SnowCanvasArrowStyle& arrowStyle) {
    SnowCanvasShapeStyle style;
    style.stroke = arrowStyle.stroke;
    style.strokeWidth = arrowStyle.strokeWidth;
    style.startArrowhead = arrowStyle.startArrowhead;
    style.endArrowhead = arrowStyle.endArrowhead;
    style.strokeStyle = arrowStyle.strokeStyle;
    style.strokeRenderingStyle = arrowStyle.strokeRenderingStyle;
    style.arrowType = arrowStyle.arrowType;
    style.arrowShaftType = arrowStyle.arrowShaftType;
    style.arrowRatio = arrowStyle.arrowRatio;
    style.arrowOutlineColor = arrowStyle.arrowOutlineColor;
    style.arrowOutlineWidth = arrowStyle.arrowOutlineWidth;
    return style;
}

SnowCanvasArrowStyle arrowStyleFromShapeStyle(const SnowCanvasShapeStyle& shapeStyle) {
    SnowCanvasArrowStyle style;
    style.stroke = shapeStyle.stroke;
    style.strokeWidth = shapeStyle.strokeWidth;
    style.startArrowhead = shapeStyle.startArrowhead;
    style.endArrowhead = shapeStyle.endArrowhead;
    style.strokeStyle = shapeStyle.strokeStyle;
    style.strokeRenderingStyle = shapeStyle.strokeRenderingStyle;
    style.arrowType = shapeStyle.arrowType;
    style.arrowShaftType = shapeStyle.arrowShaftType;
    style.arrowRatio = shapeStyle.arrowRatio;
    style.arrowOutlineColor = shapeStyle.arrowOutlineColor;
    style.arrowOutlineWidth = shapeStyle.arrowOutlineWidth;
    return style;
}

adqt::icons::IconRef arrowTypeIcon(SnowCanvasArrowType arrowType) {
    switch (arrowType) {
    case SnowCanvasArrowType::Straight:
        return custom_outlined_icons::ArrowTypeStraight();
    case SnowCanvasArrowType::Curve:
        return custom_outlined_icons::ArrowTypeCurved();
    case SnowCanvasArrowType::Elbow:
        return custom_outlined_icons::ArrowTypeElbow();
    }
    return custom_outlined_icons::ArrowTypeStraight();
}

adqt::icons::IconRef textAlignmentIcon(SnowCanvasTextHorizontalAlign alignment) {
    switch (alignment) {
    case SnowCanvasTextHorizontalAlign::Left:
        return outlined_icons::AlignLeft();
    case SnowCanvasTextHorizontalAlign::Center:
        return outlined_icons::AlignCenter();
    case SnowCanvasTextHorizontalAlign::Right:
        return outlined_icons::AlignRight();
    }
    return outlined_icons::AlignLeft();
}

ScreenshotToolPaletteIconOptionEditorConfig textAlignmentEditorConfig() {
    ScreenshotToolPaletteIconOptionEditorConfig config;
    config.accessibleName = QStringLiteral("Text alignment");
    config.triggerTooltip = QStringLiteral("Text alignment");
    config.minimizeTitleWidth = true;
    config.observePopup = true;
    const struct AlignmentOption {
        SnowCanvasTextHorizontalAlign value;
        const char* tooltip;
    } options[] = {
        {SnowCanvasTextHorizontalAlign::Left, "Align text left"},
        {SnowCanvasTextHorizontalAlign::Center, "Align text center"},
        {SnowCanvasTextHorizontalAlign::Right, "Align text right"},
    };
    for (const AlignmentOption& option : options) {
        config.options.push_back({static_cast<int>(option.value),
                                  ScreenshotToolPaletteTranslationText(option.tooltip),
                                  textAlignmentIcon(option.value)});
    }
    return config;
}

adqt::icons::IconRef arrowheadIcon(SnowCanvasArrowhead arrowhead, bool start) {
    switch (arrowhead) {
    case SnowCanvasArrowhead::None:
        return start ? custom_outlined_icons::ArrowheadNoneStart()
                     : custom_outlined_icons::ArrowheadNone();
    case SnowCanvasArrowhead::Arrow:
        return start ? custom_outlined_icons::ArrowheadStandardStart()
                     : custom_outlined_icons::ArrowheadStandard();
    case SnowCanvasArrowhead::Bar:
        return start ? custom_outlined_icons::ArrowheadBarStart()
                     : custom_outlined_icons::ArrowheadBar();
    case SnowCanvasArrowhead::Dot:
        return start ? custom_outlined_icons::ArrowheadDotStart()
                     : custom_outlined_icons::ArrowheadDot();
    case SnowCanvasArrowhead::Circle:
        return start ? custom_outlined_icons::ArrowheadCircleStart()
                     : custom_outlined_icons::ArrowheadCircle();
    case SnowCanvasArrowhead::CircleOutline:
        return start ? custom_outlined_icons::ArrowheadCircleOutlineStart()
                     : custom_outlined_icons::ArrowheadCircleOutline();
    case SnowCanvasArrowhead::IndentedTriangle:
        return start ? custom_outlined_icons::ArrowheadIndentedTriangleStart()
                     : custom_outlined_icons::ArrowheadIndentedTriangle();
    case SnowCanvasArrowhead::Triangle:
        return start ? custom_outlined_icons::ArrowheadTriangleStart()
                     : custom_outlined_icons::ArrowheadTriangle();
    case SnowCanvasArrowhead::TriangleOutline:
        return start ? custom_outlined_icons::ArrowheadTriangleOutlineStart()
                     : custom_outlined_icons::ArrowheadTriangleOutline();
    case SnowCanvasArrowhead::Diamond:
        return start ? custom_outlined_icons::ArrowheadDiamondStart()
                     : custom_outlined_icons::ArrowheadDiamond();
    case SnowCanvasArrowhead::DiamondOutline:
        return start ? custom_outlined_icons::ArrowheadDiamondOutlineStart()
                     : custom_outlined_icons::ArrowheadDiamondOutline();
    case SnowCanvasArrowhead::CrowfootOne:
        return start ? custom_outlined_icons::ArrowheadCrowfootOneStart()
                     : custom_outlined_icons::ArrowheadCrowfootOne();
    case SnowCanvasArrowhead::CrowfootMany:
        return start ? custom_outlined_icons::ArrowheadCrowfootManyStart()
                     : custom_outlined_icons::ArrowheadCrowfootMany();
    case SnowCanvasArrowhead::CrowfootOneOrMany:
        return start ? custom_outlined_icons::ArrowheadCrowfootOneOrManyStart()
                     : custom_outlined_icons::ArrowheadCrowfootOneOrMany();
    }
    return start ? custom_outlined_icons::ArrowheadNoneStart()
                 : custom_outlined_icons::ArrowheadNone();
}

const char* arrowheadOptionTooltipSource(bool start, SnowCanvasArrowhead arrowhead) {
    const auto* options =
        start ? kStartArrowheadOptionTranslations : kEndArrowheadOptionTranslations;
    const int index = static_cast<int>(arrowhead);
    const int optionCount = start ? static_cast<int>(std::size(kStartArrowheadOptionTranslations))
                                  : static_cast<int>(std::size(kEndArrowheadOptionTranslations));
    if (index >= 0 && index < optionCount) {
        return options[index];
    }
    return options[0];
}
} // namespace

bool ScreenshotToolPaletteWheelPosition::isOver(const QWidget* widget) const {
    if (widget == nullptr || !widget->isVisible() || widget->window() != &window)
        return false;
    const QPointF local = widget->mapFrom(&window, position);
    return local.x() >= 0 && local.y() >= 0 && local.x() < widget->width() &&
           local.y() < widget->height();
}

ScreenshotToolPaletteStyleControls::ScreenshotToolPaletteStyleControls(
    ScreenshotToolPaletteStyleControlCallbacks callbacks, const SnowCanvasStyleDefaults& defaults,
    std::function<QDateTime()> watermarkTemplateClock)
    : m_state(defaults), m_callbacks(std::move(callbacks)), m_defaults(defaults),
      m_watermarkTemplateClock(std::move(watermarkTemplateClock)) {}

ScreenshotToolPaletteStyleControls::~ScreenshotToolPaletteStyleControls() {
    releaseControlCallbacksExcept(nullptr);
    releaseWatermarkTemplateBindings();
}

QObject* ScreenshotToolPaletteStyleControls::controlCallbackContext(QWidget* owner) {
    for (const auto& context : m_controlCallbackContexts) {
        if (context != nullptr && context->parent() == owner) {
            return context;
        }
    }
    auto* context = new QObject(owner);
    m_controlCallbackContexts.push_back(context);
    return context;
}

void ScreenshotToolPaletteStyleControls::releaseControlCallbacksExcept(QWidget* retainedControls) {
    m_controlCallbackContexts.erase(
        std::remove_if(m_controlCallbackContexts.begin(), m_controlCallbackContexts.end(),
                       [retainedControls](const QPointer<QObject>& context) {
                           if (context == nullptr) {
                               return true;
                           }
                           auto* owner = qobject_cast<QWidget*>(context->parent());
                           if (retainedControls != nullptr && owner != nullptr &&
                               (owner == retainedControls ||
                                retainedControls->isAncestorOf(owner))) {
                               return false;
                           }
                           delete context.data();
                           return true;
                       }),
        m_controlCallbackContexts.end());
}

ScreenshotToolPaletteStyleState& ScreenshotToolPaletteStyleControls::styleState() {
    return m_state;
}

const ScreenshotToolPaletteStyleState& ScreenshotToolPaletteStyleControls::styleState() const {
    return m_state;
}

void ScreenshotToolPaletteStyleControls::tagEditor(
    ScreenshotToolPaletteStyleEditorComponent* component, const char* role, const char* signature) {
    if (component == nullptr || component->rootWidget() == nullptr) {
        return;
    }
    component->rootWidget()->setProperty("screenshotStyleEditorRole", role);
    component->rootWidget()->setProperty("screenshotStyleEditorSignature", signature);
}

void ScreenshotToolPaletteStyleControls::stageReusableEditor(
    const char* role, const char* signature,
    std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent> editor) {
    if (editor == nullptr || editor->rootWidget() == nullptr) {
        return;
    }
    m_registeredComponents.removeAll(editor.get());
    QWidget* root = editor->rootWidget();
    root->hide();
    if (QWidget* oldParent = root->parentWidget()) {
        if (oldParent->layout() != nullptr) {
            oldParent->layout()->removeWidget(root);
        }
        root->setParent(oldParent->parentWidget());
    }
    m_reusableEditors.push_back({QByteArray(role), QByteArray(signature), std::move(editor), root});
}

void ScreenshotToolPaletteStyleControls::stageReusableWidget(const char* role,
                                                             const char* signature,
                                                             QWidget* widget) {
    if (widget == nullptr) {
        return;
    }
    widget->setProperty("screenshotStyleEditorRoot", true);
    widget->setProperty("screenshotStyleEditorRole", role);
    widget->setProperty("screenshotStyleEditorSignature", signature);
    widget->hide();
    if (QWidget* oldParent = widget->parentWidget()) {
        if (oldParent->layout() != nullptr) {
            oldParent->layout()->removeWidget(widget);
        }
        widget->setParent(oldParent->parentWidget());
    }
    m_reusableEditors.push_back({QByteArray(role), QByteArray(signature), nullptr, widget});
}

void ScreenshotToolPaletteStyleControls::stageExternalStyleEditorWidget(QWidget* widget) {
    if (widget == nullptr) {
        return;
    }
    const QByteArray role = widget->property("screenshotStyleEditorRole").toByteArray();
    const QByteArray signature = widget->property("screenshotStyleEditorSignature").toByteArray();
    Q_ASSERT(!role.isEmpty());
    Q_ASSERT(!signature.isEmpty());
    if (role.isEmpty() || signature.isEmpty()) {
        return;
    }
    stageReusableWidget(role.constData(), signature.constData(), widget);
}

bool ScreenshotToolPaletteStyleControls::reusableRoleStaged(const char* role) const {
    return std::any_of(m_reusableEditors.cbegin(), m_reusableEditors.cend(),
                       [role](const ReusableEditor& editor) { return editor.role == role; });
}

QWidget* ScreenshotToolPaletteStyleControls::editorRootForRole(QWidget* controls,
                                                               const char* role) const {
    if (controls == nullptr) {
        return nullptr;
    }
    const QList<QWidget*> widgets = controls->findChildren<QWidget*>();
    const auto found = std::find_if(widgets.cbegin(), widgets.cend(), [role](QWidget* widget) {
        return widget->property("screenshotStyleEditorRoot").toBool() &&
               widget->property("screenshotStyleEditorRole").toByteArray() == role;
    });
    return found == widgets.cend() ? nullptr : *found;
}

void ScreenshotToolPaletteStyleControls::rebuildRegisteredComponents() {
    m_registeredComponents.clear();
    const auto append = [this](const auto& editor) {
        if (editor != nullptr) {
            m_registeredComponents.push_back(editor.get());
        }
    };
    append(m_shapeStrokeWidthEditor);
    append(m_shapeStrokeEditor);
    append(m_shapeFillEditor);
    append(m_highlightColorEditor);
    append(m_spotlightColorEditor);
    append(m_cropColor);
    append(m_highlightStrokeEditor);
    append(m_brushHighlightColorEditor);
    append(m_brushHighlightStrokeWidthEditor);
    append(m_brushFilterStrokeWidthEditor);
    append(m_filterColorEditor);
    append(m_brushEraserStrokeWidthEditor);
    append(m_distanceColorEditor);
    append(m_distanceWidthEditor);
    append(m_distanceEndpointEditor);
    append(m_distanceUnitEditor);
    append(m_magnifierColorEditor);
    append(m_magnifierWidthEditor);
    append(m_magnifierLeaderEditor);
    append(m_angleColorEditor);
    append(m_bracketColorEditor);
    append(m_angleWidthEditor);
    append(m_bracketWidthEditor);
    append(m_symbolSizeEditor);
    append(m_arrowStrokeWidthEditor);
    append(m_arrowStrokeEditor);
    append(m_arrowOutlineEditor);
    append(m_startArrowheadEditor);
    append(m_arrowShaftEditor);
    append(m_endArrowheadEditor);
    append(m_textColorEditor);
    append(m_textFontEditor);
    append(m_textEmphasisEditor);
    append(m_textStrokeEditor);
    append(m_textFillEditor);
    append(m_textAlignmentEditor);
    append(m_sequenceNumberColorEditor);
    append(m_sequenceNumberFillEditor);
    append(m_sequenceNumberFontEditor);
    append(m_watermarkColorEditor);
    append(m_watermarkFontEditor);
    append(m_watermarkEmphasisEditor);
    append(m_watermarkAlignmentEditor);
}

void ScreenshotToolPaletteStyleControls::parkStyleEditors(int tool, QWidget* controls) {
    if (controls == nullptr) {
        return;
    }
    const auto park = [this, tool, controls](const char* role, const char* signature,
                                             auto& editor) {
        if (editor == nullptr || editor->rootWidget() == nullptr ||
            !controls->isAncestorOf(editor->rootWidget())) {
            return;
        }
        m_registeredComponents.removeAll(editor.get());
        QWidget* root = editor->rootWidget();
        std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent> base(editor.release());
        m_parkedEditors.push_back(
            {tool, QByteArray(role), QByteArray(signature), std::move(base), root});
    };

    using Tool = ScreenshotToolPalette::Tool;
    switch (static_cast<Tool>(tool)) {
    case Tool::SpeechBubble:
    case Tool::Shape:
    case Tool::Line:
    case Tool::Brush:
        park(kRoleOutlineStroke, kSignatureStroke, m_shapeStrokeEditor);
        park(kRoleOutlineWidth, kSignatureStrokeWidth, m_shapeStrokeWidthEditor);
        park(kRoleShapeFill, kSignatureShapeFill, m_shapeFillEditor);
        break;
    case Tool::Distance:
        park(kRoleDistanceColor, kSignatureForegroundColor, m_distanceColorEditor);
        park(kRoleOutlineWidth, kSignatureStrokeWidth, m_distanceWidthEditor);
        park(kRoleDistanceEndpoint, kSignatureArrowhead, m_distanceEndpointEditor);
        park(kRoleDistanceUnit, kSignatureDistanceUnit, m_distanceUnitEditor);
        break;
    case Tool::Magnifier:
        park(kRoleMagnifierColor, kSignatureForegroundColor, m_magnifierColorEditor);
        park(kRoleMagnifierWidth, kSignatureStrokeWidth, m_magnifierWidthEditor);
        park(kRoleMagnifierArrowhead, kSignatureArrowhead, m_magnifierLeaderEditor);
        break;
    case Tool::Angle:
        park(kRoleAngleColor, kSignatureForegroundColor, m_angleColorEditor);
        park(kRoleOutlineWidth, kSignatureStrokeWidth, m_angleWidthEditor);
        break;
    case Tool::Bracket:
        park(kRoleBracketColor, kSignatureForegroundColor, m_bracketColorEditor);
        park(kRoleOutlineWidth, kSignatureStrokeWidth, m_bracketWidthEditor);
        park(kRoleSymbolSize, kRoleSymbolSize, m_symbolSizeEditor);
        break;
    case Tool::Arrow:
        park(kRoleOutlineStroke, kSignatureStroke, m_arrowStrokeEditor);
        park(kRoleOutlineWidth, kSignatureStrokeWidth, m_arrowStrokeWidthEditor);
        park(kRoleArrowOutline, kSignatureArrowOutline, m_arrowOutlineEditor);
        park(kRoleStartArrowhead, kSignatureArrowhead, m_startArrowheadEditor);
        park(kRoleArrowShaft, kSignatureArrowShaft, m_arrowShaftEditor);
        park(kRoleEndArrowhead, kSignatureArrowhead, m_endArrowheadEditor);
        break;
    case Tool::RectangleHighlight:
    case Tool::BrushHighlight:
        park(kRoleHighlightColor, kSignatureHighlightColor,
             static_cast<Tool>(tool) == Tool::BrushHighlight ? m_brushHighlightColorEditor
                                                             : m_highlightColorEditor);
        park(kRoleHighlightBorder, kSignatureHighlightBorder, m_highlightStrokeEditor);
        park(kRoleBrushWidth, kSignatureBrushWidth, m_brushHighlightStrokeWidthEditor);
        break;
    case Tool::Spotlight:
        park(kRoleMaskColor, kSignatureMaskColor, m_spotlightColorEditor);
        break;
    case Tool::Text:
        park(kRoleForegroundColor, kSignatureForegroundColor, m_textColorEditor);
        park(kRoleTextFont, kSignatureTextFont, m_textFontEditor);
        park(kRoleTextEmphasis, kSignatureTextEmphasis, m_textEmphasisEditor);
        park(kRoleTextAlignment, kSignatureTextAlignment, m_textAlignmentEditor);
        park(kRoleTextStroke, kSignatureTextStroke, m_textStrokeEditor);
        park(kRoleTextFill, kSignatureTextFill, m_textFillEditor);
        break;
    case Tool::SequenceNumber:
        park(kRoleForegroundColor, kSignatureForegroundColor, m_sequenceNumberColorEditor);
        park(kRoleTextFont, kSignatureTextFont, m_sequenceNumberFontEditor);
        park(kRoleTextFill, kSignatureTextFill, m_sequenceNumberFillEditor);
        break;
    case Tool::AutoFilter:
    case Tool::RectangleFilter:
    case Tool::BrushFilter:
        park(kRoleBrushWidth, kSignatureBrushWidth, m_brushFilterStrokeWidthEditor);
        park(kRoleFilterColor, kSignatureForegroundColor, m_filterColorEditor);
        break;
    case Tool::Eraser:
    case Tool::RectangleEraser:
    case Tool::BrushEraser:
    case Tool::SmartEraser:
        park(kRoleBrushWidth, kSignatureBrushWidth, m_brushEraserStrokeWidthEditor);
        break;
    case Tool::Watermark:
        park(kRoleForegroundColor, kSignatureForegroundColor, m_watermarkColorEditor);
        park(kRoleWatermarkFont, kSignatureWatermarkFont, m_watermarkFontEditor);
        park(kRoleTextEmphasis, kSignatureTextEmphasis, m_watermarkEmphasisEditor);
        park(kRoleTextAlignment, kSignatureTextAlignment, m_watermarkAlignmentEditor);
        break;
    default:
        break;
    }
}

void ScreenshotToolPaletteStyleControls::restoreStyleEditors(int tool, QWidget* controls) {
    if (controls == nullptr) {
        return;
    }
    const auto restore = [this, tool, controls](const char* role, auto& editor) {
        const auto found = std::find_if(m_parkedEditors.begin(), m_parkedEditors.end(),
                                        [tool, role, controls](const ParkedEditor& parked) {
                                            return parked.tool == tool && parked.role == role &&
                                                   parked.widget != nullptr &&
                                                   controls->isAncestorOf(parked.widget);
                                        });
        if (found == m_parkedEditors.end()) {
            return;
        }
        using Editor = typename std::remove_reference_t<decltype(editor)>::element_type;
        editor.reset(static_cast<Editor*>(found->component.release()));
        m_parkedEditors.erase(found);
    };

    using Tool = ScreenshotToolPalette::Tool;
    switch (static_cast<Tool>(tool)) {
    case Tool::SpeechBubble:
    case Tool::Shape:
    case Tool::Line:
    case Tool::Brush:
        restore(kRoleOutlineStroke, m_shapeStrokeEditor);
        restore(kRoleOutlineWidth, m_shapeStrokeWidthEditor);
        restore(kRoleShapeFill, m_shapeFillEditor);
        break;
    case Tool::Distance:
        restore(kRoleDistanceColor, m_distanceColorEditor);
        restore(kRoleOutlineWidth, m_distanceWidthEditor);
        restore(kRoleDistanceEndpoint, m_distanceEndpointEditor);
        restore(kRoleDistanceUnit, m_distanceUnitEditor);
        break;
    case Tool::Magnifier:
        restore(kRoleMagnifierColor, m_magnifierColorEditor);
        restore(kRoleMagnifierWidth, m_magnifierWidthEditor);
        restore(kRoleMagnifierArrowhead, m_magnifierLeaderEditor);
        break;
    case Tool::Angle:
        restore(kRoleAngleColor, m_angleColorEditor);
        restore(kRoleOutlineWidth, m_angleWidthEditor);
        break;
    case Tool::Bracket:
        if (auto* root = editorRootForRole(controls, kRoleSymbolType))
            m_symbolTypeGroup = root->findChild<adqt::widgets::AdRadioButtonGroup*>();
        restore(kRoleBracketColor, m_bracketColorEditor);
        restore(kRoleOutlineWidth, m_bracketWidthEditor);
        restore(kRoleSymbolSize, m_symbolSizeEditor);
        break;
    case Tool::Arrow:
        restore(kRoleOutlineStroke, m_arrowStrokeEditor);
        restore(kRoleOutlineWidth, m_arrowStrokeWidthEditor);
        restore(kRoleArrowOutline, m_arrowOutlineEditor);
        restore(kRoleStartArrowhead, m_startArrowheadEditor);
        restore(kRoleArrowShaft, m_arrowShaftEditor);
        restore(kRoleEndArrowhead, m_endArrowheadEditor);
        break;
    case Tool::RectangleHighlight:
    case Tool::BrushHighlight:
        restore(kRoleHighlightColor, static_cast<Tool>(tool) == Tool::BrushHighlight
                                         ? m_brushHighlightColorEditor
                                         : m_highlightColorEditor);
        restore(kRoleHighlightBorder, m_highlightStrokeEditor);
        restore(kRoleBrushWidth, m_brushHighlightStrokeWidthEditor);
        break;
    case Tool::Spotlight:
        restore(kRoleMaskColor, m_spotlightColorEditor);
        break;
    case Tool::Text:
        restore(kRoleForegroundColor, m_textColorEditor);
        restore(kRoleTextFont, m_textFontEditor);
        restore(kRoleTextEmphasis, m_textEmphasisEditor);
        restore(kRoleTextAlignment, m_textAlignmentEditor);
        restore(kRoleTextStroke, m_textStrokeEditor);
        restore(kRoleTextFill, m_textFillEditor);
        break;
    case Tool::SequenceNumber:
        restore(kRoleForegroundColor, m_sequenceNumberColorEditor);
        restore(kRoleTextFont, m_sequenceNumberFontEditor);
        restore(kRoleTextFill, m_sequenceNumberFillEditor);
        break;
    case Tool::AutoFilter:
    case Tool::RectangleFilter:
    case Tool::BrushFilter:
        restore(kRoleBrushWidth, m_brushFilterStrokeWidthEditor);
        restore(kRoleFilterColor, m_filterColorEditor);
        break;
    case Tool::Eraser:
    case Tool::RectangleEraser:
    case Tool::BrushEraser:
    case Tool::SmartEraser:
        restore(kRoleBrushWidth, m_brushEraserStrokeWidthEditor);
        break;
    case Tool::Watermark:
        restore(kRoleForegroundColor, m_watermarkColorEditor);
        restore(kRoleWatermarkFont, m_watermarkFontEditor);
        restore(kRoleTextEmphasis, m_watermarkEmphasisEditor);
        restore(kRoleTextAlignment, m_watermarkAlignmentEditor);
        break;
    default:
        break;
    }
    rebuildRegisteredComponents();
}

std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent>
ScreenshotToolPaletteStyleControls::takeReusableEditor(const char* role, const char* signature,
                                                       QBoxLayout* destinationLayout,
                                                       QWidget* destinationParent) {
    const auto found = std::find_if(m_reusableEditors.begin(), m_reusableEditors.end(),
                                    [role, signature](const ReusableEditor& editor) {
                                        return editor.component != nullptr && editor.role == role &&
                                               editor.signature == signature;
                                    });
    if (found == m_reusableEditors.end()) {
        return nullptr;
    }
    QWidget* root = found->widget;
    std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent> component =
        std::move(found->component);
    m_reusableEditors.erase(found);
    root->setParent(destinationParent);
    destinationLayout->addWidget(root);
    root->show();
    return component;
}

QWidget* ScreenshotToolPaletteStyleControls::takeReusableWidget(const char* role,
                                                                const char* signature,
                                                                QBoxLayout* destinationLayout,
                                                                QWidget* destinationParent) {
    const auto found = std::find_if(m_reusableEditors.begin(), m_reusableEditors.end(),
                                    [role, signature](const ReusableEditor& editor) {
                                        return editor.component == nullptr && editor.role == role &&
                                               editor.signature == signature;
                                    });
    if (found == m_reusableEditors.end()) {
        return nullptr;
    }
    QWidget* widget = found->widget;
    m_reusableEditors.erase(found);
    widget->setParent(destinationParent);
    destinationLayout->addWidget(widget);
    widget->show();
    return widget;
}

void ScreenshotToolPaletteStyleControls::prepareStyleReconcile(int sourceTool, int destinationTool,
                                                               QWidget* sourceControls) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("style.reconcile.prepare");
    clearTextStylePopupInteractions();
    finishStyleReconcile(destinationTool);
    m_reconcileSourceTool = sourceTool;
    m_reconcileDestinationTool = destinationTool;

    const auto source = static_cast<ScreenshotToolPalette::Tool>(sourceTool);
    const auto destination = static_cast<ScreenshotToolPalette::Tool>(destinationTool);
    const QVector<QByteArray> sourceRoles = styleEditorRoles(source);
    const QVector<QByteArray> destinationRoles = styleEditorRoles(destination);
    QVector<QByteArray> sharedRoles;
    for (const QByteArray& role : sourceRoles) {
        if (destinationRoles.contains(role)) {
            sharedRoles.push_back(role);
        }
    }
    m_lastReconcileStats.retained = static_cast<int>(sharedRoles.size());
    m_lastReconcileStats.destroyed = static_cast<int>(sourceRoles.size() - sharedRoles.size());
    m_lastReconcileStats.created = static_cast<int>(destinationRoles.size() - sharedRoles.size());
    for (int index = 0; index < m_lastReconcileStats.retained; ++index) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.editor_retained");
    }
    for (int index = 0; index < m_lastReconcileStats.created; ++index) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.editor_created");
    }
    for (int index = 0; index < m_lastReconcileStats.destroyed; ++index) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.editor_destroyed");
    }

    const auto stageComponent = [this, sourceControls](const char* role, const char* signature,
                                                       auto& editor) {
        if (editor == nullptr || editor->rootWidget() == nullptr || sourceControls == nullptr ||
            !sourceControls->isAncestorOf(editor->rootWidget())) {
            return;
        }
        std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent> base(editor.release());
        stageReusableEditor(role, signature, std::move(base));
    };
    const auto shared = [&sharedRoles](const char* role) {
        return sharedRoles.contains(QByteArray(role));
    };

    if (shared(kRoleOutlineStroke)) {
        if (source == ScreenshotToolPalette::Tool::Arrow) {
            stageComponent(kRoleOutlineStroke, kSignatureStroke, m_arrowStrokeEditor);
        } else {
            stageComponent(kRoleOutlineStroke, kSignatureStroke, m_shapeStrokeEditor);
        }
    }
    if (shared(kRoleOutlineWidth)) {
        if (source == ScreenshotToolPalette::Tool::Distance) {
            stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_distanceWidthEditor);
        } else if (source == ScreenshotToolPalette::Tool::Bracket) {
            stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_bracketWidthEditor);
        } else if (source == ScreenshotToolPalette::Tool::Angle) {
            stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_angleWidthEditor);
        } else if (source == ScreenshotToolPalette::Tool::Arrow) {
            stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_arrowStrokeWidthEditor);
        } else {
            stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_shapeStrokeWidthEditor);
        }
    }
    if (shared(kRoleShapeKind)) {
        auto*& container = source == ScreenshotToolPalette::Tool::Spotlight
                               ? m_spotlightShapeControlsContainer
                               : m_shapeControlsContainer;
        auto*& group = source == ScreenshotToolPalette::Tool::Spotlight
                           ? m_spotlightShapeButtonGroup
                           : m_shapeButtonGroup;
        stageReusableWidget(kRoleShapeKind,
                            source == ScreenshotToolPalette::Tool::SpeechBubble
                                ? kSignatureBubbleShapeKind
                                : kSignatureShapeKind,
                            container);
        container = nullptr;
        group = nullptr;
    }
    if (shared(kRoleShapeFill)) {
        stageComponent(kRoleShapeFill, kSignatureShapeFill, m_shapeFillEditor);
    }
    if (shared(kRoleHighlightColor)) {
        if (source == ScreenshotToolPalette::Tool::BrushHighlight) {
            stageComponent(kRoleHighlightColor, kSignatureHighlightColor,
                           m_brushHighlightColorEditor);
        } else {
            stageComponent(kRoleHighlightColor, kSignatureHighlightColor, m_highlightColorEditor);
        }
    }
    if (shared(kRoleHighlightBorder)) {
        stageComponent(kRoleHighlightBorder, kSignatureHighlightBorder, m_highlightStrokeEditor);
    }
    if (shared(kRoleFilterColor)) {
        stageComponent(kRoleFilterColor, kSignatureForegroundColor, m_filterColorEditor);
    }
    if (shared(kRoleBrushWidth)) {
        using Tool = ScreenshotToolPalette::Tool;
        if (ScreenshotToolPalette::isEraserVariant(source)) {
            stageComponent(kRoleBrushWidth, kSignatureBrushWidth, m_brushEraserStrokeWidthEditor);
        } else if (source == Tool::RectangleFilter || source == Tool::AutoFilter ||
                   source == Tool::BrushFilter) {
            stageComponent(kRoleBrushWidth, kSignatureBrushWidth, m_brushFilterStrokeWidthEditor);
        } else {
            stageComponent(kRoleBrushWidth, kSignatureBrushWidth,
                           m_brushHighlightStrokeWidthEditor);
        }
    }
    if (shared(kRoleForegroundColor)) {
        if (source == ScreenshotToolPalette::Tool::Text) {
            stageComponent(kRoleForegroundColor, kSignatureForegroundColor, m_textColorEditor);
        } else if (source == ScreenshotToolPalette::Tool::SequenceNumber) {
            stageComponent(kRoleForegroundColor, kSignatureForegroundColor,
                           m_sequenceNumberColorEditor);
        } else {
            stageComponent(kRoleForegroundColor, kSignatureForegroundColor, m_watermarkColorEditor);
        }
    }
    if (shared(kRoleTextFont)) {
        if (source == ScreenshotToolPalette::Tool::Text) {
            stageComponent(kRoleTextFont, kSignatureTextFont, m_textFontEditor);
        } else {
            stageComponent(kRoleTextFont, kSignatureTextFont, m_sequenceNumberFontEditor);
        }
    }
    if (shared(kRoleTextEmphasis)) {
        stageComponent(kRoleTextEmphasis, kSignatureTextEmphasis,
                       source == ScreenshotToolPalette::Tool::Watermark ? m_watermarkEmphasisEditor
                                                                        : m_textEmphasisEditor);
    }
    if (shared(kRoleTextAlignment)) {
        stageComponent(kRoleTextAlignment, kSignatureTextAlignment,
                       source == ScreenshotToolPalette::Tool::Watermark ? m_watermarkAlignmentEditor
                                                                        : m_textAlignmentEditor);
    }
    if (shared(kRoleTextFill)) {
        if (source == ScreenshotToolPalette::Tool::Text) {
            stageComponent(kRoleTextFill, kSignatureTextFill, m_textFillEditor);
        } else {
            stageComponent(kRoleTextFill, kSignatureTextFill, m_sequenceNumberFillEditor);
        }
    }
    if (shared(kRoleCornerRadius)) {
        if (source == ScreenshotToolPalette::Tool::Text) {
            stageReusableWidget(kRoleCornerRadius, kSignatureCornerRadius,
                                m_textCornerRadiusEditor);
            m_textCornerRadiusEditor = nullptr;
        } else {
            stageReusableWidget(kRoleCornerRadius, kSignatureCornerRadius, m_cornerRadiusEditor);
            m_cornerRadiusEditor = nullptr;
        }
    }
    if (shared(kRoleOpacity)) {
        QWidget* opacityRoot = nullptr;
        if (source == ScreenshotToolPalette::Tool::Spotlight &&
            m_spotlightOpacityEditor.slider != nullptr) {
            opacityRoot = m_spotlightOpacityEditor.slider->parentWidget();
            m_spotlightOpacityEditor = {};
        } else if (source == ScreenshotToolPalette::Tool::Watermark &&
                   m_watermarkOpacityEditor.slider != nullptr) {
            opacityRoot = m_watermarkOpacityEditor.slider->parentWidget();
            m_watermarkOpacityEditor = {};
        }
        stageReusableWidget(kRoleOpacity, kSignatureOpacity, opacityRoot);
    }
}

void ScreenshotToolPaletteStyleControls::stageDestinationStyleEditors(
    int destinationTool, QWidget* destinationControls) {
    if (destinationControls == nullptr) {
        return;
    }
    const auto destination = static_cast<ScreenshotToolPalette::Tool>(destinationTool);
    const QVector<QByteArray> sourceRoles =
        styleEditorRoles(static_cast<ScreenshotToolPalette::Tool>(m_reconcileSourceTool));
    const auto destinationOnly = [&sourceRoles](const char* role) {
        return !sourceRoles.contains(QByteArray(role));
    };
    const auto stageComponent = [this, destinationTool, destinationControls, &destinationOnly](
                                    const char* role, const char* signature, auto& editor) {
        if (!destinationOnly(role) || reusableRoleStaged(role)) {
            return;
        }
        const auto parked = std::find_if(
            m_parkedEditors.begin(), m_parkedEditors.end(),
            [destinationTool, role, destinationControls](const ParkedEditor& candidate) {
                return candidate.tool == destinationTool && candidate.role == role &&
                       candidate.widget != nullptr &&
                       destinationControls->isAncestorOf(candidate.widget);
            });
        if (parked != m_parkedEditors.end()) {
            auto component = std::move(parked->component);
            m_parkedEditors.erase(parked);
            stageReusableEditor(role, signature, std::move(component));
            return;
        }
        if (editor == nullptr || editor->rootWidget() == nullptr ||
            !destinationControls->isAncestorOf(editor->rootWidget())) {
            return;
        }
        std::unique_ptr<ScreenshotToolPaletteStyleEditorComponent> base(editor.release());
        stageReusableEditor(role, signature, std::move(base));
    };
    const auto stageWidget = [this, destinationControls, &destinationOnly](const char* role) {
        if (!destinationOnly(role) || reusableRoleStaged(role)) {
            return;
        }
        QWidget* root = editorRootForRole(destinationControls, role);
        if (root == nullptr) {
            return;
        }
        const QByteArray signature = root->property("screenshotStyleEditorSignature").toByteArray();
        Q_ASSERT(!signature.isEmpty());
        if (signature.isEmpty()) {
            return;
        }
        stageReusableWidget(role, signature.constData(), root);
    };

    using Tool = ScreenshotToolPalette::Tool;
    switch (destination) {
    case Tool::SpeechBubble:
    case Tool::Shape:
    case Tool::Line:
    case Tool::Brush:
        stageComponent(kRoleOutlineStroke, kSignatureStroke, m_shapeStrokeEditor);
        stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_shapeStrokeWidthEditor);
        stageComponent(kRoleShapeFill, kSignatureShapeFill, m_shapeFillEditor);
        if (destination == Tool::Shape || destination == Tool::SpeechBubble) {
            stageWidget(kRoleShapeKind);
            stageWidget(kRoleCornerRadius);
        } else if (destination == Tool::Line) {
            stageWidget(kRoleLineType);
        } else if (destination == Tool::Brush) {
            stageWidget(kRoleBrushMode);
        }
        break;
    case Tool::Distance:
        stageComponent(kRoleDistanceColor, kSignatureForegroundColor, m_distanceColorEditor);
        stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_distanceWidthEditor);
        stageComponent(kRoleDistanceEndpoint, kSignatureArrowhead, m_distanceEndpointEditor);
        stageComponent(kRoleDistanceUnit, kSignatureDistanceUnit, m_distanceUnitEditor);
        stageWidget(kRoleDistanceValue);
        stageWidget(kRoleDistanceDecimals);
        stageWidget(kRoleDistanceScale);
        break;
    case Tool::Magnifier:
        stageComponent(kRoleMagnifierColor, kSignatureForegroundColor, m_magnifierColorEditor);
        stageComponent(kRoleMagnifierWidth, kSignatureStrokeWidth, m_magnifierWidthEditor);
        stageComponent(kRoleMagnifierArrowhead, kSignatureArrowhead, m_magnifierLeaderEditor);
        stageWidget(kRoleMagnifierShape);
        stageWidget(kRoleMagnifierRadius);
        stageWidget(kRoleMagnifierSharp);
        stageWidget(kRoleMagnifierFactor);
        stageWidget(kRoleMagnifierConnection);
        stageWidget(kRoleMagnifierSourceOutline);
        stageWidget(kRoleMagnifierArrowRatio);
        break;
    case Tool::Angle:
        stageComponent(kRoleAngleColor, kSignatureForegroundColor, m_angleColorEditor);
        stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_angleWidthEditor);
        stageWidget(kRoleAngleType);
        stageWidget(kRoleAngleUnit);
        stageWidget(kRoleAngleDecimals);
        break;
    case Tool::Bracket:
        stageWidget(kRoleSymbolType);
        stageComponent(kRoleSymbolSize, kRoleSymbolSize, m_symbolSizeEditor);
        stageComponent(kRoleBracketColor, kSignatureForegroundColor, m_bracketColorEditor);
        stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_bracketWidthEditor);
        break;
    case Tool::Arrow:
        stageComponent(kRoleOutlineStroke, kSignatureStroke, m_arrowStrokeEditor);
        stageComponent(kRoleOutlineWidth, kSignatureStrokeWidth, m_arrowStrokeWidthEditor);
        stageComponent(kRoleArrowOutline, kSignatureArrowOutline, m_arrowOutlineEditor);
        stageWidget(kRoleArrowType);
        stageWidget(kRoleArrowRatio);
        stageComponent(kRoleStartArrowhead, kSignatureArrowhead, m_startArrowheadEditor);
        stageComponent(kRoleArrowShaft, kSignatureArrowShaft, m_arrowShaftEditor);
        stageComponent(kRoleEndArrowhead, kSignatureArrowhead, m_endArrowheadEditor);
        break;
    case Tool::RectangleHighlight:
    case Tool::BrushHighlight:
        stageWidget(kRoleHighlightMode);
        stageComponent(kRoleHighlightColor, kSignatureHighlightColor,
                       destination == Tool::BrushHighlight ? m_brushHighlightColorEditor
                                                           : m_highlightColorEditor);
        stageComponent(kRoleHighlightBorder, kSignatureHighlightBorder, m_highlightStrokeEditor);
        stageComponent(kRoleBrushWidth, kSignatureBrushWidth, m_brushHighlightStrokeWidthEditor);
        break;
    case Tool::Spotlight:
        stageWidget(kRoleShapeKind);
        stageComponent(kRoleMaskColor, kSignatureMaskColor, m_spotlightColorEditor);
        stageWidget(kRoleOpacity);
        stageWidget(kRoleCornerRadius);
        break;
    case Tool::Text:
        stageComponent(kRoleForegroundColor, kSignatureForegroundColor, m_textColorEditor);
        stageComponent(kRoleTextFont, kSignatureTextFont, m_textFontEditor);
        stageComponent(kRoleTextEmphasis, kSignatureTextEmphasis, m_textEmphasisEditor);
        stageComponent(kRoleTextAlignment, kSignatureTextAlignment, m_textAlignmentEditor);
        stageComponent(kRoleTextStroke, kSignatureTextStroke, m_textStrokeEditor);
        stageComponent(kRoleTextFill, kSignatureTextFill, m_textFillEditor);
        stageWidget(kRoleCornerRadius);
        break;
    case Tool::SequenceNumber:
        stageComponent(kRoleForegroundColor, kSignatureForegroundColor,
                       m_sequenceNumberColorEditor);
        stageWidget(kRoleSerialType);
        stageWidget(kRoleSerialNumericType);
        stageWidget(kRoleSerialValue);
        stageComponent(kRoleTextFont, kSignatureTextFont, m_sequenceNumberFontEditor);
        stageComponent(kRoleTextFill, kSignatureTextFill, m_sequenceNumberFillEditor);
        break;
    case Tool::AutoFilter:
    case Tool::RectangleFilter:
    case Tool::BrushFilter:
        stageWidget(kRoleFilterMode);
        stageWidget(kRoleFilterType);
        stageComponent(kRoleBrushWidth, kSignatureBrushWidth, m_brushFilterStrokeWidthEditor);
        stageWidget(kRoleFilterIntensity);
        stageComponent(kRoleFilterColor, kSignatureForegroundColor, m_filterColorEditor);
        stageWidget(kRoleFilterRegions);
        break;
    case Tool::Eraser:
    case Tool::RectangleEraser:
    case Tool::BrushEraser:
    case Tool::SmartEraser:
        stageWidget(kRoleEraserMode);
        stageComponent(kRoleBrushWidth, kSignatureBrushWidth, m_brushEraserStrokeWidthEditor);
        break;
    case Tool::Watermark:
        stageComponent(kRoleForegroundColor, kSignatureForegroundColor, m_watermarkColorEditor);
        stageComponent(kRoleWatermarkFont, kSignatureWatermarkFont, m_watermarkFontEditor);
        stageComponent(kRoleTextEmphasis, kSignatureTextEmphasis, m_watermarkEmphasisEditor);
        stageComponent(kRoleTextAlignment, kSignatureTextAlignment, m_watermarkAlignmentEditor);
        stageWidget(kRoleWatermarkTemplate);
        stageWidget(kRoleAngle);
        stageWidget(kRoleGap);
        stageWidget(kRoleOpacity);
        break;
    default:
        break;
    }
}

void ScreenshotToolPaletteStyleControls::finishStyleReconcile(int destinationTool) {
    static_cast<void>(destinationTool);
    for (ReusableEditor& editor : m_reusableEditors) {
        delete editor.widget;
        editor.widget = nullptr;
        editor.component.reset();
    }
    m_reusableEditors.clear();
    m_reconcileSourceTool = -1;
    m_reconcileDestinationTool = -1;
}

ScreenshotToolPaletteStyleReconcileStats
ScreenshotToolPaletteStyleControls::lastReconcileStats() const {
    return m_lastReconcileStats;
}

QWidget* ScreenshotToolPaletteStyleControls::createRowWidget(
    QWidget* panel, const QString& objectName,
    const ScreenshotToolPaletteStyleFamilyHost& host) const {
    auto* controls = new QWidget(panel);
    controls->setObjectName(objectName);
    auto* layout = new QHBoxLayout(controls);
    if (host.registerRowLayout) {
        host.registerRowLayout(layout);
    }
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(host.rowItemSpacing);
    return controls;
}

void ScreenshotToolPaletteStyleControls::registerEditor(
    ScreenshotToolPaletteStyleEditorComponent* component) {
    if (component != nullptr) {
        m_registeredComponents.push_back(component);
    }
}

void ScreenshotToolPaletteStyleControls::addToolbarSpacing(
    QBoxLayout* layout, int baseSpacing, const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (layout == nullptr) {
        return;
    }

    auto* spacer = new QSpacerItem(qMax(1, qRound(baseSpacing * metrics.physicalScale)), 0,
                                   QSizePolicy::Fixed, QSizePolicy::Minimum);
    layout->addSpacerItem(spacer);
    m_toolbarSpacingItems.push_back(
        ToolbarSpacingItem{spacer, layout->parentWidget(), baseSpacing});
}

ScreenshotToolPaletteShapeFamilyResult ScreenshotToolPaletteStyleControls::buildShapeSelector(
    QWidget* controls, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics, bool spotlight, bool speechBubble) {
    ScreenshotToolPaletteShapeFamilyResult result;
    result.controls = controls;
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    auto*& container = spotlight ? m_spotlightShapeControlsContainer : m_shapeControlsContainer;
    auto*& group = spotlight ? m_spotlightShapeButtonGroup : m_shapeButtonGroup;
    ScreenshotToolPaletteRadioEditorConfig shapeConfig;
    shapeConfig.cycleWithAnnotationShortcut = true;
    shapeConfig.objectName = spotlight ? QStringLiteral("screenshotSpotlightShapeButtonGroup")
                                       : QStringLiteral("screenshotShapeButtonGroup");
    shapeConfig.options = {
        {0, QStringLiteral("Rectangle"), custom_outlined_icons::ShapeRectangle()},
        {1, QStringLiteral("Ellipse"), custom_outlined_icons::ShapeEllipse()},
        {2, QStringLiteral("Diamond"), custom_outlined_icons::ShapeDiamond()},
    };
    if (speechBubble) {
        shapeConfig.options.push_back(
            {3, QStringLiteral("Thought bubble"), custom_outlined_icons::ShapeThoughtBubble()});
    }
    const char* signature = speechBubble ? kSignatureBubbleShapeKind : kSignatureShapeKind;
    shapeConfig.initialId = 0;
    container = takeReusableWidget(kRoleShapeKind, signature, layout, controls);
    if (container == nullptr) {
        const ScreenshotToolPaletteRadioEditor shapeEditor =
            createScreenshotToolPaletteRadioEditor(controls, shapeConfig, metrics);
        container = shapeEditor.container;
        group = shapeEditor.group;
        layout->addWidget(container);
    } else {
        group = container->findChild<adqt::widgets::AdRadioButtonGroup*>();
    }
    container->setObjectName(shapeConfig.objectName);
    container->setProperty("screenshotStyleEditorRoot", true);
    container->setProperty("screenshotStyleEditorRole", kRoleShapeKind);
    container->setProperty("screenshotStyleEditorSignature", signature);
    QObject::disconnect(group, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged, nullptr,
                        nullptr);
    QObject::connect(group, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                     controlCallbackContext(controls), [this, spotlight, speechBubble](int id) {
                         if (id < 0 || id > (speechBubble ? 3 : 2))
                             return;
                         const auto shape = id == 1   ? SnowCanvasRectangleShape::Ellipse
                                            : id == 2 ? SnowCanvasRectangleShape::Diamond
                                            : id == 3 ? SnowCanvasRectangleShape::ThoughtBubble
                                                      : SnowCanvasRectangleShape::Rectangle;
                         if (spotlight)
                             setSpotlightShape(shape);
                         else
                             setShape(shape);
                     });

    if (host.addGroupSpacing) {
        result.shapeGroupSeparatorLeadingSpacing = host.addGroupSpacing(layout);
    }
    if (host.createSeparator) {
        result.shapeGroupSeparator = host.createSeparator(
            controls, spotlight ? QStringLiteral("screenshotSpotlightShapeStyleGroupSeparator")
                                : QStringLiteral("screenshotShapeStyleGroupSeparator"));
        layout->addWidget(result.shapeGroupSeparator);
    }
    if (host.addGroupSpacing) {
        result.shapeGroupSeparatorTrailingSpacing = host.addGroupSpacing(layout);
    }
    return result;
}

ScreenshotToolPaletteShapeFamilyResult ScreenshotToolPaletteStyleControls::buildShapeFamily(
    int tool, QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.shape");
    ScreenshotToolPaletteShapeFamilyResult result;
    if (panel == nullptr) {
        return result;
    }
    const auto styleTool = static_cast<ScreenshotToolPalette::Tool>(tool);
    const bool includeShapeOnlyEditors = styleTool == ScreenshotToolPalette::Tool::Shape ||
                                         styleTool == ScreenshotToolPalette::Tool::SpeechBubble;
    const auto& buildingStyle = styleTool == ScreenshotToolPalette::Tool::SpeechBubble
                                    ? m_state.m_speechBubbleStyle
                                    : m_state.m_rectangleStyle;
    const bool includeLineTypeEditor = styleTool == ScreenshotToolPalette::Tool::Line;
    const QString controlsObjectName = styleTool == ScreenshotToolPalette::Tool::Line
                                           ? QStringLiteral("screenshotLineStyleControls")
                                       : styleTool == ScreenshotToolPalette::Tool::Brush
                                           ? QStringLiteral("screenshotFreeDrawStyleControls")
                                       : styleTool == ScreenshotToolPalette::Tool::SpeechBubble
                                           ? QStringLiteral("screenshotSpeechBubbleStyleControls")
                                           : QStringLiteral("screenshotRectangleStyleControls");
    QWidget* controls = createRowWidget(panel, controlsObjectName, host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());

    if (includeShapeOnlyEditors) {
        result = buildShapeSelector(controls, host, metrics, false,
                                    styleTool == ScreenshotToolPalette::Tool::SpeechBubble);
    }

    ScreenshotToolPaletteStrokeEditorConfig strokeConfig;
    strokeConfig.accessibleName = QStringLiteral("Stroke color");
    strokeConfig.popupObjectName = QStringLiteral("screenshotStrokeOptions");
    strokeConfig.styleRowObjectName = QStringLiteral("screenshotStrokeStyles");
    strokeConfig.renderingStylesEnabled = styleTool == ScreenshotToolPalette::Tool::Shape ||
                                          styleTool == ScreenshotToolPalette::Tool::SpeechBubble ||
                                          styleTool == ScreenshotToolPalette::Tool::Line;
    strokeConfig.initialRenderingStyle = buildingStyle.strokeRenderingStyle();
    strokeConfig.setRenderingStyle = [this](SnowCanvasStrokeRenderingStyle style) {
        setStrokeRenderingStyle(style);
    };
    strokeConfig.colorValues = buildingStyle.strokeColorValues();
    strokeConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    strokeConfig.colorTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Stroke color %1").arg(color.name());
    };
    strokeConfig.styleTooltip = [](SnowCanvasStrokeStyle style) {
        return style == SnowCanvasStrokeStyle::Dashed
                   ? ScreenshotToolPaletteTranslationText("Dashed stroke")
               : style == SnowCanvasStrokeStyle::Dotted
                   ? ScreenshotToolPaletteTranslationText("Dotted stroke")
                   : ScreenshotToolPaletteTranslationText("Solid stroke");
    };
    if (auto reused = takeReusableEditor(kRoleOutlineStroke, kSignatureStroke, layout, controls)) {
        m_shapeStrokeEditor.reset(
            static_cast<ScreenshotToolPaletteStrokeEditor*>(reused.release()));
        m_shapeStrokeEditor->rebind(
            strokeConfig, [this](const QColor& color) { setStrokeColor(color); },
            [this](SnowCanvasStrokeStyle style) { setStrokeStyle(style); });
    } else {
        m_shapeStrokeEditor = std::make_unique<ScreenshotToolPaletteStrokeEditor>();
        m_shapeStrokeEditor->build(
            layout, controls, controls, strokeConfig, buildingStyle.strokeColor(),
            buildingStyle.strokeStyle(), [this](const QColor& color) { setStrokeColor(color); },
            [this](SnowCanvasStrokeStyle style) { setStrokeStyle(style); }, editorServices(),
            metrics);
    }
    tagEditor(m_shapeStrokeEditor.get(), kRoleOutlineStroke, kSignatureStroke);
    registerEditor(m_shapeStrokeEditor.get());

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    ScreenshotToolPaletteNumericPresetEditorConfig strokeWidthConfig;
    strokeWidthConfig.slider =
        numericSlider(NumericProperty::ShapeWidth,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Stroke width"), 1, 72);
    strokeWidthConfig.values = style_presets::strokePresetWidths();
    strokeWidthConfig.strokePreview = true;
    strokeWidthConfig.presetTooltip = [](int, double value) {
        return ScreenshotToolPaletteTranslationText("Stroke width %1").arg(value, 0, 'g', 2);
    };
    if (auto reused =
            takeReusableEditor(kRoleOutlineWidth, kSignatureStrokeWidth, layout, controls)) {
        m_shapeStrokeWidthEditor.reset(
            static_cast<ScreenshotToolPaletteNumericPresetEditor*>(reused.release()));
        m_shapeStrokeWidthEditor->rebind(
            strokeWidthConfig, [this]() { cycleStrokeWidth(); },
            [this](double value) { setStrokeWidth(value); });
    } else {
        m_shapeStrokeWidthEditor = std::make_unique<ScreenshotToolPaletteNumericPresetEditor>();
        m_shapeStrokeWidthEditor->build(
            layout, controls, controls, strokeWidthConfig, buildingStyle.strokeWidth(),
            [this]() { cycleStrokeWidth(); }, [this](double value) { setStrokeWidth(value); },
            metrics);
    }
    tagEditor(m_shapeStrokeWidthEditor.get(), kRoleOutlineWidth, kSignatureStrokeWidth);
    registerEditor(m_shapeStrokeWidthEditor.get());

    if (styleTool == ScreenshotToolPalette::Tool::Brush) {
        if (host.addGroupSeparator) {
            host.addGroupSeparator(layout);
        }
        ScreenshotToolPaletteRadioEditorConfig brushModeConfig;
        brushModeConfig.cycleWithAnnotationShortcut = true;
        brushModeConfig.objectName = QStringLiteral("screenshotBrushModeButtonGroup");
        brushModeConfig.options = {
            {0, QStringLiteral("Regular brush"), custom_outlined_icons::BrushRegular()},
            {1, QStringLiteral("Pressure-sensitive brush"),
             custom_outlined_icons::BrushPressureSensitive()},
        };
        brushModeConfig.initialId = 0;
        QWidget* brushControls =
            takeReusableWidget(kRoleBrushMode, kSignatureBrushMode, layout, controls);
        if (brushControls == nullptr) {
            const auto editor =
                createScreenshotToolPaletteRadioEditor(controls, brushModeConfig, metrics);
            brushControls = editor.container;
            m_brushModeButtonGroup = editor.group;
            layout->addWidget(brushControls);
        } else {
            m_brushModeButtonGroup = brushControls->findChild<adqt::widgets::AdRadioButtonGroup*>();
        }
        brushControls->setObjectName(brushModeConfig.objectName);
        brushControls->setProperty("screenshotStyleEditorRoot", true);
        brushControls->setProperty("screenshotStyleEditorRole", kRoleBrushMode);
        brushControls->setProperty("screenshotStyleEditorSignature", kSignatureBrushMode);
        QObject::connect(m_brushModeButtonGroup,
                         &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                         controlCallbackContext(controls), [this](int id) {
                             if (id >= 0) {
                                 setBrushMode(id == 1 ? SnowCanvasBrushMode::PressureSensitive
                                                      : SnowCanvasBrushMode::Regular);
                             }
                         });
    }

    if (includeLineTypeEditor) {
        if (host.addGroupSeparator) {
            host.addGroupSeparator(layout);
        }

        ScreenshotToolPaletteRadioEditorConfig lineTypeConfig;
        lineTypeConfig.cycleWithAnnotationShortcut = true;
        lineTypeConfig.objectName = QStringLiteral("screenshotLineTypeButtonGroup");
        lineTypeConfig.options = {
            {0, QStringLiteral("Straight line"), custom_outlined_icons::LineTypeStraight()},
            {1, QStringLiteral("Curved line"), custom_outlined_icons::LineTypeCurved()},
        };
        lineTypeConfig.initialId = 1;
        QWidget* lineTypeControlsContainer =
            takeReusableWidget(kRoleLineType, kSignatureLineType, layout, controls);
        if (lineTypeControlsContainer == nullptr) {
            const ScreenshotToolPaletteRadioEditor lineTypeEditor =
                createScreenshotToolPaletteRadioEditor(controls, lineTypeConfig, metrics);
            lineTypeControlsContainer = lineTypeEditor.container;
            m_lineTypeButtonGroup = lineTypeEditor.group;
            layout->addWidget(lineTypeControlsContainer);
        } else {
            m_lineTypeButtonGroup =
                lineTypeControlsContainer->findChild<adqt::widgets::AdRadioButtonGroup*>();
        }
        lineTypeControlsContainer->setObjectName(lineTypeConfig.objectName);
        lineTypeControlsContainer->setProperty("screenshotStyleEditorRoot", true);
        lineTypeControlsContainer->setProperty("screenshotStyleEditorRole", kRoleLineType);
        lineTypeControlsContainer->setProperty("screenshotStyleEditorSignature",
                                               kSignatureLineType);
        QObject::connect(
            m_lineTypeButtonGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
            controlCallbackContext(controls), [this](int id) {
                setLineType(id == 0 ? SnowCanvasArrowType::Straight : SnowCanvasArrowType::Curve);
            });
    }

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    ScreenshotToolPaletteFillEditorConfig fillConfig;
    fillConfig.accessibleName = QStringLiteral("Fill color");
    fillConfig.popupObjectName = QStringLiteral("screenshotFillOptions");
    fillConfig.presetRowObjectName = QStringLiteral("screenshotFillColorPresets");
    fillConfig.colorValues = buildingStyle.fillColorValues();
    fillConfig.presetSource = snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Fill;
    fillConfig.colorTooltip = [](const QColor& color) {
        return color.alpha() == 0
                   ? ScreenshotToolPaletteTranslationText("Fill color transparent")
                   : ScreenshotToolPaletteTranslationText("Fill color %1").arg(color.name());
    };
    fillConfig.styleTooltip = [](SnowCanvasFillStyle style) {
        return style == SnowCanvasFillStyle::Border
                   ? ScreenshotToolPaletteTranslationText("No fill")
               : style == SnowCanvasFillStyle::CrossLine
                   ? ScreenshotToolPaletteTranslationText("Crosshatched fill")
               : style == SnowCanvasFillStyle::Line
                   ? ScreenshotToolPaletteTranslationText("Hatched fill")
                   : ScreenshotToolPaletteTranslationText("Solid fill");
    };
    if (auto reused = takeReusableEditor(kRoleShapeFill, kSignatureShapeFill, layout, controls)) {
        m_shapeFillEditor.reset(static_cast<ScreenshotToolPaletteFillEditor*>(reused.release()));
        m_shapeFillEditor->rebind(
            fillConfig, [this](const QColor& color) { setFillColor(color); },
            [this](SnowCanvasFillStyle style) { setFillStyle(style); });
    } else {
        m_shapeFillEditor = std::make_unique<ScreenshotToolPaletteFillEditor>();
        m_shapeFillEditor->build(
            layout, controls, controls, fillConfig, buildingStyle.fillColor(),
            buildingStyle.fillStyle(), [this](const QColor& color) { setFillColor(color); },
            [this](SnowCanvasFillStyle style) { setFillStyle(style); }, editorServices(), metrics);
    }
    tagEditor(m_shapeFillEditor.get(), kRoleShapeFill, kSignatureShapeFill);
    registerEditor(m_shapeFillEditor.get());

    if (includeShapeOnlyEditors) {
        buildCornerRadiusEditor(controls, buildingStyle.cornerRadius(), host, metrics);
    }

    registerShapeEntries();
    updateRectangleStyleControls();
    result.controls = controls;
    return result;
}

void ScreenshotToolPaletteStyleControls::buildCornerRadiusEditor(
    QWidget* controls, int radius, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    if (host.addItemSpacing) {
        host.addItemSpacing(layout);
    }
    m_cornerRadiusEditor = dynamic_cast<CornerRadiusEditorButton*>(
        takeReusableWidget(kRoleCornerRadius, kSignatureCornerRadius, layout, controls));
    if (m_cornerRadiusEditor == nullptr) {
        m_cornerRadiusEditor = createScreenshotToolPaletteCornerRadiusEditor(
            controls, nullptr, outlined_icons::RadiusSetting(), radius, metrics);
        layout->addWidget(m_cornerRadiusEditor);
    } else {
        m_cornerRadiusEditor->setEnabled(true);
        configureScreenshotToolPaletteCornerRadiusEditor(m_cornerRadiusEditor, metrics);
    }
    m_cornerRadiusEditor->setProperty("screenshotStyleEditorRoot", true);
    m_cornerRadiusEditor->setProperty("screenshotStyleEditorRole", kRoleCornerRadius);
    m_cornerRadiusEditor->setProperty("screenshotStyleEditorSignature", kSignatureCornerRadius);
    m_cornerRadiusEditor->setObjectName(QStringLiteral("screenshotSelectionCornerRadiusButton"));
    bindScreenshotToolPaletteNumericSlider(
        m_cornerRadiusEditor,
        numericSlider(NumericProperty::ShapeRadius,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Corner radius"), 0, 83, 1,
                      [this](double value) { setCornerRadius(qRound(value)); }));
    QObject::connect(m_cornerRadiusEditor, &adqt::widgets::AdButton::clicked,
                     controlCallbackContext(controls),
                     [this]() { setCornerRadius(defaultCornerRadius()); });
}

QWidget* ScreenshotToolPaletteStyleControls::buildArrowFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.arrow");
    if (panel == nullptr) {
        return nullptr;
    }
    QWidget* controls =
        createRowWidget(panel, QStringLiteral("screenshotArrowStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());

    ScreenshotToolPaletteStrokeEditorConfig arrowStrokeConfig;
    arrowStrokeConfig.accessibleName = QStringLiteral("Arrow color");
    arrowStrokeConfig.renderingStylesEnabled = true;
    arrowStrokeConfig.initialRenderingStyle = m_state.m_arrowStyle.strokeRenderingStyle;
    arrowStrokeConfig.setRenderingStyle = [this](SnowCanvasStrokeRenderingStyle style) {
        setArrowStrokeRenderingStyle(style);
    };
    arrowStrokeConfig.colorValues = style_presets::strokeColors();
    arrowStrokeConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    arrowStrokeConfig.colorTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Arrow color %1").arg(color.name());
    };
    arrowStrokeConfig.styleTooltip = [](SnowCanvasStrokeStyle style) {
        return style == SnowCanvasStrokeStyle::Dashed
                   ? ScreenshotToolPaletteTranslationText("Dashed arrow line")
               : style == SnowCanvasStrokeStyle::Dotted
                   ? ScreenshotToolPaletteTranslationText("Dotted arrow line")
                   : ScreenshotToolPaletteTranslationText("Solid arrow line");
    };
    if (auto reused = takeReusableEditor(kRoleOutlineStroke, kSignatureStroke, layout, controls)) {
        m_arrowStrokeEditor.reset(
            static_cast<ScreenshotToolPaletteStrokeEditor*>(reused.release()));
        m_arrowStrokeEditor->rebind(
            arrowStrokeConfig, [this](const QColor& color) { setArrowStrokeColor(color); },
            [this](SnowCanvasStrokeStyle style) { setArrowStrokeStyle(style); });
    } else {
        m_arrowStrokeEditor = std::make_unique<ScreenshotToolPaletteStrokeEditor>();
        m_arrowStrokeEditor->build(
            layout, controls, controls, arrowStrokeConfig, m_state.m_arrowStyle.stroke,
            m_state.m_arrowStyle.strokeStyle,
            [this](const QColor& color) { setArrowStrokeColor(color); },
            [this](SnowCanvasStrokeStyle style) { setArrowStrokeStyle(style); }, editorServices(),
            metrics);
    }
    tagEditor(m_arrowStrokeEditor.get(), kRoleOutlineStroke, kSignatureStroke);
    registerEditor(m_arrowStrokeEditor.get());

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    ScreenshotToolPaletteNumericPresetEditorConfig arrowStrokeWidthConfig;
    arrowStrokeWidthConfig.slider =
        numericSlider(NumericProperty::ArrowWidth,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow stroke width"), 1, 72);
    arrowStrokeWidthConfig.values = style_presets::strokePresetWidths();
    arrowStrokeWidthConfig.strokePreview = true;
    arrowStrokeWidthConfig.presetTooltip = [](int, double value) {
        return ScreenshotToolPaletteTranslationText("Arrow width %1").arg(value, 0, 'g', 2);
    };
    if (auto reused =
            takeReusableEditor(kRoleOutlineWidth, kSignatureStrokeWidth, layout, controls)) {
        m_arrowStrokeWidthEditor.reset(
            static_cast<ScreenshotToolPaletteNumericPresetEditor*>(reused.release()));
        m_arrowStrokeWidthEditor->rebind(
            arrowStrokeWidthConfig, [this]() { cycleArrowStrokeWidth(); },
            [this](double value) { setArrowStrokeWidth(value); });
    } else {
        m_arrowStrokeWidthEditor = std::make_unique<ScreenshotToolPaletteNumericPresetEditor>();
        m_arrowStrokeWidthEditor->build(
            layout, controls, controls, arrowStrokeWidthConfig, m_state.m_arrowStyle.strokeWidth,
            [this]() { cycleArrowStrokeWidth(); },
            [this](double value) { setArrowStrokeWidth(value); }, metrics);
    }
    tagEditor(m_arrowStrokeWidthEditor.get(), kRoleOutlineWidth, kSignatureStrokeWidth);
    registerEditor(m_arrowStrokeWidthEditor.get());

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    ScreenshotToolPaletteRadioEditorConfig arrowTypeConfig;
    arrowTypeConfig.cycleWithAnnotationShortcut = true;
    arrowTypeConfig.objectName = QStringLiteral("screenshotArrowTypeButtonGroup");
    arrowTypeConfig.options = {
        {0, QStringLiteral("Straight arrow"), arrowTypeIcon(SnowCanvasArrowType::Straight)},
        {1, QStringLiteral("Curved arrow"), arrowTypeIcon(SnowCanvasArrowType::Curve)},
        {2, QStringLiteral("Elbow arrow"), arrowTypeIcon(SnowCanvasArrowType::Elbow)},
    };
    arrowTypeConfig.initialId = 0;
    QWidget* arrowTypeControlsContainer =
        takeReusableWidget(kRoleArrowType, kSignatureArrowType, layout, controls);
    if (arrowTypeControlsContainer == nullptr) {
        const ScreenshotToolPaletteRadioEditor arrowTypeEditor =
            createScreenshotToolPaletteRadioEditor(controls, arrowTypeConfig, metrics);
        arrowTypeControlsContainer = arrowTypeEditor.container;
        m_arrowTypeButtonGroup = arrowTypeEditor.group;
        layout->addWidget(arrowTypeControlsContainer);
    } else {
        m_arrowTypeButtonGroup =
            arrowTypeControlsContainer->findChild<adqt::widgets::AdRadioButtonGroup*>();
    }
    arrowTypeControlsContainer->setObjectName(arrowTypeConfig.objectName);
    arrowTypeControlsContainer->setProperty("screenshotStyleEditorRoot", true);
    arrowTypeControlsContainer->setProperty("screenshotStyleEditorRole", kRoleArrowType);
    arrowTypeControlsContainer->setProperty("screenshotStyleEditorSignature", kSignatureArrowType);
    QObject::connect(m_arrowTypeButtonGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                     controlCallbackContext(controls), [this](int id) {
                         setArrowType(id == 1   ? SnowCanvasArrowType::Curve
                                      : id == 2 ? SnowCanvasArrowType::Elbow
                                                : SnowCanvasArrowType::Straight);
                     });

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }
    ScreenshotToolPaletteWidthColorEditorConfig arrowOutlineConfig;
    arrowOutlineConfig.popupObjectName = QStringLiteral("screenshotArrowOutlineWidthOptions");
    arrowOutlineConfig.widthRowObjectName = QStringLiteral("screenshotArrowOutlineWidthPresets");
    arrowOutlineConfig.colorRowObjectName = QStringLiteral("screenshotArrowOutlineColorPresets");
    arrowOutlineConfig.accessibleName =
        QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow outline width");
    arrowOutlineConfig.widthPresetTooltip =
        QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrow outline width %1px");
    arrowOutlineConfig.widthValues = style_presets::strokePresetWidths();
    arrowOutlineConfig.colorValues = style_presets::textFillColors();
    arrowOutlineConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Fill;
    arrowOutlineConfig.observePopup = true;
    arrowOutlineConfig.colorTooltip = [](const QColor& color) {
        return color.alpha() == 0
                   ? ScreenshotToolPaletteTranslationText("Arrow outline color transparent")
                   : ScreenshotToolPaletteTranslationText("Arrow outline color %1")
                         .arg(color.name());
    };
    if (auto reused =
            takeReusableEditor(kRoleArrowOutline, kSignatureArrowOutline, layout, controls)) {
        m_arrowOutlineEditor.reset(
            static_cast<ScreenshotToolPaletteWidthColorEditor*>(reused.release()));
        m_arrowOutlineEditor->rebind(
            arrowOutlineConfig, [this](double width) { setArrowOutlineWidth(width); },
            [this](const QColor& color) { setArrowOutlineColor(color); });
    } else {
        m_arrowOutlineEditor = std::make_unique<ScreenshotToolPaletteWidthColorEditor>();
        m_arrowOutlineEditor->build(
            layout, controls, controls, arrowOutlineConfig, m_state.m_arrowStyle.arrowOutlineWidth,
            m_state.m_arrowStyle.arrowOutlineColor,
            [this](double width) { setArrowOutlineWidth(width); },
            [this](const QColor& color) { setArrowOutlineColor(color); }, editorServices(),
            metrics);
    }
    registerEditor(m_arrowOutlineEditor.get());
    tagEditor(m_arrowOutlineEditor.get(), kRoleArrowOutline, kSignatureArrowOutline);
    addToolbarSpacing(layout, kTextStrokeColorTrailingSpacing, metrics);

    m_arrowRatioEditor = dynamic_cast<IconNumericValuePreviewButton*>(
        takeReusableWidget(kRoleArrowRatio, kSignatureArrowRatio, layout, controls));
    if (m_arrowRatioEditor == nullptr) {
        m_arrowRatioEditor = createScreenshotToolPaletteIconNumericValueButton(
            controls, nullptr, custom_outlined_icons::ArrowRatio(), 1, QStringLiteral("3.0"),
            metrics);
        layout->addWidget(m_arrowRatioEditor);
    } else {
        configureScreenshotToolPaletteIconNumericValueButton(m_arrowRatioEditor, metrics);
    }
    m_arrowRatioEditor->setDecimalPlaces(1);
    m_arrowRatioEditor->setValue(m_state.m_arrowStyle.arrowRatio);
    m_arrowRatioEditor->setObjectName(QStringLiteral("screenshotArrowRatioButton"));
    m_arrowRatioEditor->setProperty("screenshotStyleEditorRoot", true);
    m_arrowRatioEditor->setProperty("screenshotStyleEditorRole", kRoleArrowRatio);
    m_arrowRatioEditor->setProperty("screenshotStyleEditorSignature", kSignatureArrowRatio);
    bindScreenshotToolPaletteNumericSlider(
        m_arrowRatioEditor,
        numericSlider(NumericProperty::ArrowScale,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrowhead scale"), 0.5, 3.0, 0.1,
                      [this](double value) { setArrowRatio(value); }));
    QObject::connect(m_arrowRatioEditor, &adqt::widgets::AdButton::clicked,
                     controlCallbackContext(controls), [this]() { setArrowRatio(1.0); });

    const QVector<SnowCanvasArrowhead> arrowheads{
        SnowCanvasArrowhead::None,
        SnowCanvasArrowhead::Arrow,
        SnowCanvasArrowhead::Bar,
        SnowCanvasArrowhead::Dot,
        SnowCanvasArrowhead::Circle,
        SnowCanvasArrowhead::CircleOutline,
        SnowCanvasArrowhead::IndentedTriangle,
        SnowCanvasArrowhead::Triangle,
        SnowCanvasArrowhead::TriangleOutline,
        SnowCanvasArrowhead::Diamond,
        SnowCanvasArrowhead::DiamondOutline,
        SnowCanvasArrowhead::CrowfootOne,
        SnowCanvasArrowhead::CrowfootMany,
        SnowCanvasArrowhead::CrowfootOneOrMany,
    };
    const auto addArrowheadEditor = [this, layout, controls, metrics,
                                     &arrowheads](bool start, const char* role,
                                                  const QString& accessibleName) {
        ScreenshotToolPaletteIconOptionEditorConfig config;
        config.accessibleName = accessibleName;
        config.triggerTooltip = accessibleName;
        config.gridColumnCount = 4;
        for (SnowCanvasArrowhead arrowhead : arrowheads) {
            config.options.push_back({
                static_cast<int>(arrowhead),
                arrowheadOptionTooltipSource(start, arrowhead),
                arrowheadIcon(arrowhead, start),
            });
        }
        const SnowCanvasArrowhead currentArrowhead =
            start ? m_state.m_arrowStyle.startArrowhead : m_state.m_arrowStyle.endArrowhead;
        auto reused = takeReusableEditor(role, kSignatureArrowhead, layout, controls);
        std::unique_ptr<ScreenshotToolPaletteIconOptionEditor> editor;
        if (reused != nullptr) {
            editor.reset(static_cast<ScreenshotToolPaletteIconOptionEditor*>(reused.release()));
            editor->rebind(config, [this, start](int value) {
                setArrowhead(start, static_cast<SnowCanvasArrowhead>(value));
            });
        } else {
            editor = std::make_unique<ScreenshotToolPaletteIconOptionEditor>();
            editor->build(
                layout, controls, controls, config, static_cast<int>(currentArrowhead),
                [this, start](int value) {
                    setArrowhead(start, static_cast<SnowCanvasArrowhead>(value));
                },
                editorServices(), metrics);
        }
        registerEditor(editor.get());
        return editor;
    };
    m_startArrowheadEditor =
        addArrowheadEditor(true, kRoleStartArrowhead, QStringLiteral("Start arrowhead"));
    ScreenshotToolPaletteIconOptionEditorConfig shaftConfig;
    shaftConfig.accessibleName = QStringLiteral("Arrow shaft type");
    shaftConfig.triggerTooltip =
        QStringLiteral("Tapered shafts support standard, triangle, triangle outline, and indented "
                       "triangle arrowheads");
    shaftConfig.gridColumnCount = 2;
    shaftConfig.options = {
        {0, QStringLiteral("Plain shaft"), custom_outlined_icons::ArrowShaftPlain()},
        {1, QStringLiteral("Tapered shaft"), custom_outlined_icons::ArrowShaftTapered()},
    };
    auto reusedShaft = takeReusableEditor(kRoleArrowShaft, kSignatureArrowShaft, layout, controls);
    const auto changeShaft = [this](int value) {
        setArrowShaftType(static_cast<SnowCanvasArrowShaftType>(value));
    };
    if (reusedShaft != nullptr) {
        m_arrowShaftEditor.reset(
            static_cast<ScreenshotToolPaletteIconOptionEditor*>(reusedShaft.release()));
        m_arrowShaftEditor->rebind(shaftConfig, changeShaft);
    } else {
        m_arrowShaftEditor = std::make_unique<ScreenshotToolPaletteIconOptionEditor>();
        m_arrowShaftEditor->build(layout, controls, controls, shaftConfig,
                                  static_cast<int>(m_state.m_arrowStyle.arrowShaftType),
                                  changeShaft, editorServices(), metrics);
    }
    registerEditor(m_arrowShaftEditor.get());
    m_endArrowheadEditor =
        addArrowheadEditor(false, kRoleEndArrowhead, QStringLiteral("End arrowhead"));
    tagEditor(m_startArrowheadEditor.get(), kRoleStartArrowhead, kSignatureArrowhead);
    tagEditor(m_arrowShaftEditor.get(), kRoleArrowShaft, kSignatureArrowShaft);
    tagEditor(m_endArrowheadEditor.get(), kRoleEndArrowhead, kSignatureArrowhead);

    registerArrowEntries();
    updateArrowStyleControls();
    return controls;
}

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitMagnifierProperty(quint32 property, Apply apply) {
    const auto previous = m_state.magnifierStyle;
    apply(m_state.magnifierStyle);
    const bool mixed =
        m_state.showingSelectedMagnifier && (m_state.magnifierStyleMixed & property) != 0;
    if (previous == m_state.magnifierStyle && !mixed)
        return;
    m_state.magnifierStyleMixed &= ~property;
    updateMagnifierStyleControls();
    if (m_callbacks.magnifierStyleChanged)
        m_callbacks.magnifierStyleChanged(m_state.magnifierStyle, property);
}

void ScreenshotToolPaletteStyleControls::setMagnifierFactor(double factor) {
    if (!std::isfinite(factor))
        return;
    factor = std::clamp(std::round(factor * 10.0) / 10.0, 1.0, 10.0);
    commitMagnifierProperty(SnowCanvasMagnifierStylePropertyFactor,
                            [factor](SnowCanvasMagnifierStyle& style) { style.factor = factor; });
}

void ScreenshotToolPaletteStyleControls::setMagnifierStrokeWidth(double width) {
    if (!std::isfinite(width))
        return;
    width = std::clamp(width, 1.0, 72.0);
    commitMagnifierProperty(
        SnowCanvasMagnifierStylePropertyStrokeWidth,
        [width](SnowCanvasMagnifierStyle& style) { style.strokeWidth = width; });
}

void ScreenshotToolPaletteStyleControls::setMagnifierCornerRadius(int radius) {
    ScreenshotToolPaletteRectangleStyleModel model;
    static_cast<void>(model.setCornerRadius(radius));
    const auto radii = model.rectangleStyle().cornerRadii;
    commitMagnifierProperty(
        SnowCanvasMagnifierStylePropertyCornerRadius,
        [radii](SnowCanvasMagnifierStyle& style) { style.cornerRadii = radii; });
}

void ScreenshotToolPaletteStyleControls::setMagnifierArrowRatio(double ratio) {
    ratio = std::clamp(snowCanvasNormalizeArrowRatio(ratio), 0.5, 3.0);
    commitMagnifierProperty(SnowCanvasMagnifierStylePropertyArrowRatio,
                            [ratio](SnowCanvasMagnifierStyle& style) { style.arrowRatio = ratio; });
}

void ScreenshotToolPaletteStyleControls::updateMagnifierStyleControls() {
    const auto mixed = [this](quint32 property) {
        return m_state.showingSelectedMagnifier && (m_state.magnifierStyleMixed & property) != 0;
    };
    const auto& style = m_state.magnifierStyle;
    if (m_magnifierCornerRadiusEditor != nullptr) {
        m_magnifierCornerRadiusEditor->setCornerRadius(qRound(style.cornerRadii.topLeft));
        m_magnifierCornerRadiusEditor->setMixed(
            mixed(SnowCanvasMagnifierStylePropertyCornerRadius));
        m_magnifierCornerRadiusEditor->setEnabled(mixed(SnowCanvasMagnifierStylePropertyShape) ||
                                                  style.shape != SnowCanvasRectangleShape::Ellipse);
    }
    if (m_magnifierShapeGroup != nullptr) {
        const QSignalBlocker blocker(m_magnifierShapeGroup);
        m_magnifierShapeGroup->setCheckedId(
            mixed(SnowCanvasMagnifierStylePropertyShape) ? -1 : static_cast<int>(style.shape));
    }
    if (m_magnifierColorEditor != nullptr)
        m_magnifierColorEditor->update(style.stroke,
                                       mixed(SnowCanvasMagnifierStylePropertyStrokeColor));
    if (m_magnifierWidthEditor != nullptr)
        m_magnifierWidthEditor->update(style.strokeWidth,
                                       mixed(SnowCanvasMagnifierStylePropertyStrokeWidth));
    if (m_magnifierFactorEditor != nullptr) {
        m_magnifierFactorEditor->setValue(style.factor);
        m_magnifierFactorEditor->setMixed(mixed(SnowCanvasMagnifierStylePropertyFactor));
    }
    if (m_magnifierArrowRatioEditor != nullptr) {
        m_magnifierArrowRatioEditor->setValue(style.arrowRatio);
        m_magnifierArrowRatioEditor->setMixed(mixed(SnowCanvasMagnifierStylePropertyArrowRatio));
        m_magnifierArrowRatioEditor->setEnabled(
            style.connectionType == SnowCanvasMagnifierConnectionType::LeaderLine &&
            !mixed(SnowCanvasMagnifierStylePropertyConnectionType));
    }
    if (m_magnifierConnectionGroup != nullptr) {
        const QSignalBlocker blocker(m_magnifierConnectionGroup);
        m_magnifierConnectionGroup->setCheckedId(
            mixed(SnowCanvasMagnifierStylePropertyConnectionType)
                ? -1
                : static_cast<int>(style.connectionType));
    }
    const auto updateToggle = [&](adqt::widgets::AdButton* button, bool enabled, quint32 property) {
        if (!button)
            return;
        const QSignalBlocker blocker(button);
        const bool isMixed = mixed(property);
        const bool active = enabled && !isMixed;
        button->setChecked(active);
        setScreenshotToolPaletteButtonActive(button, active);
        if (isMixed)
            button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Dashed);
        button->setProperty("mixed", isMixed);
    };
    updateToggle(m_magnifierSharpToggle, style.sharpMagnification,
                 SnowCanvasMagnifierStylePropertySharpMagnification);
    updateToggle(m_magnifierSourceOutlineToggle, style.sourceOutline,
                 SnowCanvasMagnifierStylePropertySourceOutline);
    retranslateMagnifierUi();
    if (m_magnifierLeaderEditor != nullptr) {
        m_magnifierLeaderEditor->update(static_cast<int>(style.leaderArrowhead),
                                        mixed(SnowCanvasMagnifierStylePropertyLeaderArrowhead));
        m_magnifierLeaderEditor->rootWidget()->setEnabled(
            style.connectionType == SnowCanvasMagnifierConnectionType::LeaderLine &&
            !mixed(SnowCanvasMagnifierStylePropertyConnectionType));
    }
}

QWidget* ScreenshotToolPaletteStyleControls::buildMagnifierFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (panel == nullptr)
        return nullptr;
    QWidget* controls =
        createRowWidget(panel, QStringLiteral("screenshotMagnifierStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    const auto tagWidget = [](QWidget* widget, const char* role, const char* signature) {
        widget->setProperty("screenshotStyleEditorRoot", true);
        widget->setProperty("screenshotStyleEditorRole", role);
        widget->setProperty("screenshotStyleEditorSignature", signature);
    };
    QWidget* shapes =
        takeReusableWidget(kRoleMagnifierShape, kSignatureShapeKind, layout, controls);
    if (shapes == nullptr) {
        ScreenshotToolPaletteRadioEditorConfig config;
        config.objectName = QStringLiteral("screenshotMagnifierShapeButtonGroup");
        config.cycleWithAnnotationShortcut = true;
        config.options = {
            {static_cast<int>(SnowCanvasRectangleShape::Rectangle), "Rectangle",
             custom_outlined_icons::ShapeRectangle()},
            {static_cast<int>(SnowCanvasRectangleShape::Ellipse), "Ellipse",
             custom_outlined_icons::ShapeEllipse()},
            {static_cast<int>(SnowCanvasRectangleShape::Diamond), "Diamond",
             custom_outlined_icons::ShapeDiamond()},
        };
        auto editor = createScreenshotToolPaletteRadioEditor(controls, config, metrics);
        shapes = editor.container;
        m_magnifierShapeGroup = editor.group;
        layout->addWidget(shapes);
    } else {
        m_magnifierShapeGroup = shapes->findChild<adqt::widgets::AdRadioButtonGroup*>();
    }
    tagWidget(shapes, kRoleMagnifierShape, kSignatureShapeKind);
    configureScreenshotToolPaletteTooltip(shapes, "Magnifier shape");
    setScreenshotToolPaletteAccessibleNameSource(shapes, "Magnifier shape");
    shapes->setAccessibleName(ScreenshotToolPaletteTranslationText("Magnifier shape").translated());
    QObject::disconnect(m_magnifierShapeGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                        nullptr, nullptr);
    QObject::connect(m_magnifierShapeGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                     controlCallbackContext(controls), [this](int id) {
                         if (id < 0 || id > static_cast<int>(SnowCanvasRectangleShape::Diamond))
                             return;
                         commitMagnifierProperty(SnowCanvasMagnifierStylePropertyShape,
                                                 [id](SnowCanvasMagnifierStyle& style) {
                                                     style.shape =
                                                         static_cast<SnowCanvasRectangleShape>(id);
                                                 });
                     });
    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);

    ScreenshotToolPaletteColorEditorConfig colorConfig;
    colorConfig.accessibleName = QStringLiteral("Magnifier stroke color");
    colorConfig.pickerObjectName = QStringLiteral("screenshotMagnifierColorPicker");
    colorConfig.triggerObjectName = QStringLiteral("screenshotMagnifierColorTrigger");
    colorConfig.presetValues = style_presets::strokeColors();
    colorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    colorConfig.presetTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Magnifier stroke color %1").arg(color.name());
    };
    const auto setColor = [this](const QColor& color) {
        if (color.isValid())
            commitMagnifierProperty(
                SnowCanvasMagnifierStylePropertyStrokeColor,
                [color](SnowCanvasMagnifierStyle& style) { style.stroke = color; });
    };
    if (auto reused =
            takeReusableEditor(kRoleMagnifierColor, kSignatureForegroundColor, layout, controls)) {
        m_magnifierColorEditor.reset(
            static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        m_magnifierColorEditor->rebind(colorConfig, setColor, {});
    } else {
        m_magnifierColorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        m_magnifierColorEditor->build(layout, controls, controls, colorConfig,
                                      m_state.magnifierStyle.stroke, setColor, {}, editorServices(),
                                      metrics);
    }
    tagEditor(m_magnifierColorEditor.get(), kRoleMagnifierColor, kSignatureForegroundColor);
    registerEditor(m_magnifierColorEditor.get());
    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);

    ScreenshotToolPaletteNumericPresetEditorConfig widthConfig;
    widthConfig.slider =
        numericSlider(NumericProperty::MagnifierWidth,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Magnifier stroke width"), 1, 72);
    widthConfig.summaryObjectName = QStringLiteral("screenshotMagnifierStrokeWidthButton");
    widthConfig.values = style_presets::strokePresetWidths();
    widthConfig.strokePreview = true;
    widthConfig.presetTooltip = [](int, double width) {
        return ScreenshotToolPaletteTranslationText("Magnifier stroke width %1")
            .arg(width, 0, 'g', 2);
    };
    const auto cycleWidth = [this]() {
        const auto widths = style_presets::strokePresetWidths();
        for (double width : widths) {
            if (width > m_state.magnifierStyle.strokeWidth) {
                setMagnifierStrokeWidth(width);
                return;
            }
        }
        if (!widths.isEmpty())
            setMagnifierStrokeWidth(widths.first());
    };
    const auto setWidth = [this](double width) { setMagnifierStrokeWidth(width); };
    if (auto reused =
            takeReusableEditor(kRoleMagnifierWidth, kSignatureStrokeWidth, layout, controls)) {
        m_magnifierWidthEditor.reset(
            static_cast<ScreenshotToolPaletteNumericPresetEditor*>(reused.release()));
        m_magnifierWidthEditor->rebind(widthConfig, cycleWidth, setWidth);
    } else {
        m_magnifierWidthEditor = std::make_unique<ScreenshotToolPaletteNumericPresetEditor>();
        m_magnifierWidthEditor->build(layout, controls, controls, widthConfig,
                                      m_state.magnifierStyle.strokeWidth, cycleWidth, setWidth,
                                      metrics);
    }
    tagEditor(m_magnifierWidthEditor.get(), kRoleMagnifierWidth, kSignatureStrokeWidth);
    registerEditor(m_magnifierWidthEditor.get());
    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);

    const auto addToggle = [&](const char* role, const char* signature, const QString& objectName,
                               const char* label, const adqt::icons::IconRef& icon,
                               quint32 property, bool SnowCanvasMagnifierStyle::* field) {
        auto* button = qobject_cast<adqt::widgets::AdButton*>(
            takeReusableWidget(role, signature, layout, controls));
        if (!button) {
            button = createScreenshotToolPaletteStyleActionButton(controls, label, icon, metrics);
            button->setCheckable(true);
            button->setCheckedUsesActiveStyle(false);
            layout->addWidget(button);
        }
        button->setObjectName(objectName);
        tagWidget(button, role, signature);
        QObject::disconnect(button, &adqt::widgets::AdButton::clicked, nullptr, nullptr);
        QObject::connect(button, &adqt::widgets::AdButton::clicked,
                         controlCallbackContext(controls), [this, property, field](bool checked) {
                             const bool enabled =
                                 checked || (m_state.magnifierStyleMixed & property) != 0;
                             commitMagnifierProperty(
                                 property, [field, enabled](SnowCanvasMagnifierStyle& style) {
                                     style.*field = enabled;
                                 });
                         });
        return button;
    };
    m_magnifierSharpToggle = addToggle(
        kRoleMagnifierSharp, kSignatureMagnifierSharp,
        QStringLiteral("screenshotMagnifierSharpButton"),
        QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sharp magnification"),
        custom_outlined_icons::MagnifierSharp(), SnowCanvasMagnifierStylePropertySharpMagnification,
        &SnowCanvasMagnifierStyle::sharpMagnification);

    m_magnifierFactorEditor = dynamic_cast<IconNumericValuePreviewButton*>(
        takeReusableWidget(kRoleMagnifierFactor, kSignatureMagnifierFactor, layout, controls));
    if (m_magnifierFactorEditor == nullptr) {
        m_magnifierFactorEditor = createScreenshotToolPaletteIconNumericValueButton(
            controls, nullptr, custom_outlined_icons::MagnificationFactor(), 2,
            QStringLiteral("10.0"), metrics);
        layout->addWidget(m_magnifierFactorEditor);
    }
    m_magnifierFactorEditor->setObjectName(QStringLiteral("screenshotMagnifierFactorButton"));
    m_magnifierFactorEditor->setDecimalPlaces(1);
    tagWidget(m_magnifierFactorEditor, kRoleMagnifierFactor, kSignatureMagnifierFactor);
    QObject::disconnect(m_magnifierFactorEditor, &adqt::widgets::AdButton::clicked, nullptr,
                        nullptr);
    bindScreenshotToolPaletteNumericSlider(
        m_magnifierFactorEditor,
        numericSlider(NumericProperty::MagnifierFactor,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Magnification factor"), 1, 10,
                      0.1, [this](double value) { setMagnifierFactor(value); }));
    QObject::connect(m_magnifierFactorEditor, &adqt::widgets::AdButton::clicked,
                     controlCallbackContext(controls), [this]() { setMagnifierFactor(2.0); });

    QWidget* connections = takeReusableWidget(kRoleMagnifierConnection,
                                              kSignatureMagnifierConnection, layout, controls);
    if (connections == nullptr) {
        ScreenshotToolPaletteRadioEditorConfig config;
        config.objectName = QStringLiteral("screenshotMagnifierConnectionButtonGroup");
        config.options = {
            {static_cast<int>(SnowCanvasMagnifierConnectionType::None), "None",
             custom_outlined_icons::MagnifierConnectionNone()},
            {static_cast<int>(SnowCanvasMagnifierConnectionType::LeaderLine), "Leader line",
             custom_outlined_icons::ShowLeaderLine()},
            {static_cast<int>(SnowCanvasMagnifierConnectionType::Gradient), "Gradient",
             custom_outlined_icons::MagnifierGradient()},
        };
        auto editor = createScreenshotToolPaletteRadioEditor(controls, config, metrics);
        connections = editor.container;
        m_magnifierConnectionGroup = editor.group;
        layout->addWidget(connections);
    } else {
        m_magnifierConnectionGroup = connections->findChild<adqt::widgets::AdRadioButtonGroup*>();
    }
    tagWidget(connections, kRoleMagnifierConnection, kSignatureMagnifierConnection);
    configureScreenshotToolPaletteTooltip(connections, "Connection type");
    setScreenshotToolPaletteAccessibleNameSource(connections, "Connection type");
    connections->setAccessibleName(
        ScreenshotToolPaletteTranslationText("Connection type").translated());
    for (auto* radio : m_magnifierConnectionGroup->buttons()) {
        const char* source = m_magnifierConnectionGroup->id(radio) == 0   ? "None"
                             : m_magnifierConnectionGroup->id(radio) == 1 ? "Leader line"
                                                                          : "Gradient";
        setScreenshotToolPaletteAccessibleNameSource(radio, source);
        radio->setAccessibleName(ScreenshotToolPaletteTranslationText(source).translated());
    }
    QObject::disconnect(m_magnifierConnectionGroup,
                        &adqt::widgets::AdRadioButtonGroup::checkedIdChanged, nullptr, nullptr);
    QObject::connect(
        m_magnifierConnectionGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
        controlCallbackContext(controls), [this](int id) {
            if (id < 0 || id > static_cast<int>(SnowCanvasMagnifierConnectionType::Gradient))
                return;
            commitMagnifierProperty(SnowCanvasMagnifierStylePropertyConnectionType,
                                    [id](SnowCanvasMagnifierStyle& style) {
                                        style.connectionType =
                                            static_cast<SnowCanvasMagnifierConnectionType>(id);
                                    });
        });

    m_magnifierSourceOutlineToggle = addToggle(
        kRoleMagnifierSourceOutline, kSignatureMagnifierSourceOutline,
        QStringLiteral("screenshotMagnifierSourceOutlineButton"), "Source region outline",
        custom_outlined_icons::SourceRegionOutline(), SnowCanvasMagnifierStylePropertySourceOutline,
        &SnowCanvasMagnifierStyle::sourceOutline);

    m_magnifierArrowRatioEditor = dynamic_cast<IconNumericValuePreviewButton*>(
        takeReusableWidget(kRoleMagnifierArrowRatio, kSignatureArrowRatio, layout, controls));
    if (m_magnifierArrowRatioEditor == nullptr) {
        m_magnifierArrowRatioEditor = createScreenshotToolPaletteIconNumericValueButton(
            controls, nullptr, custom_outlined_icons::ArrowRatio(), 1, QStringLiteral("3.0"),
            metrics);
        layout->addWidget(m_magnifierArrowRatioEditor);
    } else {
        configureScreenshotToolPaletteIconNumericValueButton(m_magnifierArrowRatioEditor, metrics);
    }
    m_magnifierArrowRatioEditor->setObjectName(
        QStringLiteral("screenshotMagnifierArrowRatioButton"));
    m_magnifierArrowRatioEditor->setDecimalPlaces(1);
    tagWidget(m_magnifierArrowRatioEditor, kRoleMagnifierArrowRatio, kSignatureArrowRatio);
    QObject::disconnect(m_magnifierArrowRatioEditor, &adqt::widgets::AdButton::clicked, nullptr,
                        nullptr);
    bindScreenshotToolPaletteNumericSlider(
        m_magnifierArrowRatioEditor,
        numericSlider(NumericProperty::MagnifierArrowScale,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arrowhead scale"), 0.5, 3.0, 0.1,
                      [this](double value) { setMagnifierArrowRatio(value); }));
    QObject::connect(m_magnifierArrowRatioEditor, &adqt::widgets::AdButton::clicked,
                     controlCallbackContext(controls), [this]() { setMagnifierArrowRatio(1.0); });

    ScreenshotToolPaletteIconOptionEditorConfig leaderConfig;
    leaderConfig.accessibleName = QStringLiteral("Leader line arrowhead");
    leaderConfig.triggerTooltip = QStringLiteral("Leader line arrowhead");
    leaderConfig.gridColumnCount = 4;
    const QVector<SnowCanvasArrowhead> arrowheads{
        SnowCanvasArrowhead::None,
        SnowCanvasArrowhead::Arrow,
        SnowCanvasArrowhead::Bar,
        SnowCanvasArrowhead::Dot,
        SnowCanvasArrowhead::Circle,
        SnowCanvasArrowhead::CircleOutline,
        SnowCanvasArrowhead::IndentedTriangle,
        SnowCanvasArrowhead::Triangle,
        SnowCanvasArrowhead::TriangleOutline,
        SnowCanvasArrowhead::Diamond,
        SnowCanvasArrowhead::DiamondOutline,
        SnowCanvasArrowhead::CrowfootOne,
        SnowCanvasArrowhead::CrowfootMany,
        SnowCanvasArrowhead::CrowfootOneOrMany,
    };
    for (auto arrowhead : arrowheads)
        leaderConfig.options.push_back({static_cast<int>(arrowhead),
                                        arrowheadOptionTooltipSource(false, arrowhead),
                                        arrowheadIcon(arrowhead, false)});
    const auto setArrowhead = [this](int value) {
        commitMagnifierProperty(SnowCanvasMagnifierStylePropertyLeaderArrowhead,
                                [value](SnowCanvasMagnifierStyle& style) {
                                    style.leaderArrowhead = static_cast<SnowCanvasArrowhead>(value);
                                });
    };
    if (auto reused =
            takeReusableEditor(kRoleMagnifierArrowhead, kSignatureArrowhead, layout, controls)) {
        m_magnifierLeaderEditor.reset(
            static_cast<ScreenshotToolPaletteIconOptionEditor*>(reused.release()));
        m_magnifierLeaderEditor->rebind(leaderConfig, setArrowhead);
    } else {
        m_magnifierLeaderEditor = std::make_unique<ScreenshotToolPaletteIconOptionEditor>();
        m_magnifierLeaderEditor->build(layout, controls, controls, leaderConfig,
                                       static_cast<int>(m_state.magnifierStyle.leaderArrowhead),
                                       setArrowhead, editorServices(), metrics);
    }
    tagEditor(m_magnifierLeaderEditor.get(), kRoleMagnifierArrowhead, kSignatureArrowhead);
    m_magnifierLeaderEditor->rootWidget()->setObjectName(
        QStringLiteral("screenshotMagnifierLeaderTypeButton"));
    registerEditor(m_magnifierLeaderEditor.get());
    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);

    m_magnifierCornerRadiusEditor = dynamic_cast<CornerRadiusEditorButton*>(
        takeReusableWidget(kRoleMagnifierRadius, kSignatureCornerRadius, layout, controls));
    if (m_magnifierCornerRadiusEditor == nullptr) {
        m_magnifierCornerRadiusEditor = createScreenshotToolPaletteCornerRadiusEditor(
            controls, nullptr, outlined_icons::RadiusSetting(),
            qRound(m_state.magnifierStyle.cornerRadii.topLeft), metrics);
        layout->addWidget(m_magnifierCornerRadiusEditor);
    } else {
        configureScreenshotToolPaletteCornerRadiusEditor(m_magnifierCornerRadiusEditor, metrics);
    }
    m_magnifierCornerRadiusEditor->setObjectName(
        QStringLiteral("screenshotMagnifierCornerRadiusButton"));
    tagWidget(m_magnifierCornerRadiusEditor, kRoleMagnifierRadius, kSignatureCornerRadius);
    QObject::disconnect(m_magnifierCornerRadiusEditor, &adqt::widgets::AdButton::clicked, nullptr,
                        nullptr);
    bindScreenshotToolPaletteNumericSlider(
        m_magnifierCornerRadiusEditor,
        numericSlider(NumericProperty::MagnifierRadius,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Corner radius"), 0, 83, 1,
                      [this](double value) { setMagnifierCornerRadius(qRound(value)); }));
    QObject::connect(m_magnifierCornerRadiusEditor, &adqt::widgets::AdButton::clicked,
                     controlCallbackContext(controls),
                     [this]() { setMagnifierCornerRadius(defaultCornerRadius()); });

    updateMagnifierStyleControls();
    return controls;
}

bool ScreenshotToolPaletteStyleControls::stepMagnifierFactor(int direction) {
    if (direction == 0)
        return false;
    setMagnifierFactor(m_state.magnifierStyle.factor + (direction > 0 ? 0.1 : -0.1));
    return true;
}

bool ScreenshotToolPaletteStyleControls::handleMagnifierWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0)
        return false;
    if (position.isOver(m_magnifierArrowRatioEditor) && m_magnifierArrowRatioEditor->isEnabled()) {
        const int tenths = qRound(m_state.magnifierStyle.arrowRatio * 10.0);
        setMagnifierArrowRatio(std::clamp(tenths + (direction > 0 ? 1 : -1), 5, 30) / 10.0);
        return true;
    }
    if (position.isOver(m_magnifierCornerRadiusEditor) &&
        m_magnifierCornerRadiusEditor->isEnabled()) {
        setMagnifierCornerRadius(qRound(m_state.magnifierStyle.cornerRadii.topLeft) +
                                 (direction > 0 ? 1 : -1));
        return true;
    }
    if (position.isOver(m_magnifierFactorEditor))
        return stepMagnifierFactor(direction);
    if (m_magnifierWidthEditor != nullptr &&
        position.isOver(m_magnifierWidthEditor->rootWidget())) {
        setMagnifierStrokeWidth(m_state.magnifierStyle.strokeWidth + (direction > 0 ? 1.0 : -1.0));
        return true;
    }
    return false;
}

QWidget* ScreenshotToolPaletteStyleControls::buildBracketFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (panel == nullptr)
        return nullptr;
    QWidget* controls =
        createRowWidget(panel, QStringLiteral("screenshotBracketStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    QWidget* selector = takeReusableWidget(kRoleSymbolType, kSignatureSymbolType, layout, controls);
    if (!selector) {
        ScreenshotToolPaletteRadioEditorConfig config;
        config.objectName = QStringLiteral("screenshotSymbolTypeButtonGroup");
        config.cycleWithAnnotationShortcut = true;
        config.options = {
            {static_cast<int>(SnowCanvasSymbolType::Bracket), QStringLiteral("Bracket"),
             custom_outlined_icons::BracketAnnotation()},
            {static_cast<int>(SnowCanvasSymbolType::CheckMark), QStringLiteral("Check Mark"),
             custom_outlined_icons::ToolCheckMark()},
            {static_cast<int>(SnowCanvasSymbolType::Cross), QStringLiteral("Cross"),
             custom_outlined_icons::ToolCrossMark()},
        };
        auto editor = createScreenshotToolPaletteRadioEditor(controls, config, metrics);
        selector = editor.container;
        m_symbolTypeGroup = editor.group;
        selector->setProperty("screenshotStyleEditorRoot", true);
        selector->setProperty("screenshotStyleEditorRole", kRoleSymbolType);
        selector->setProperty("screenshotStyleEditorSignature", kSignatureSymbolType);
        layout->addWidget(selector);
    } else {
        m_symbolTypeGroup = selector->findChild<adqt::widgets::AdRadioButtonGroup*>();
    }
    setScreenshotToolPaletteAccessibleNameSource(selector, "Symbol type");
    selector->setAccessibleName(ScreenshotToolPaletteTranslationText("Symbol type").translated());
    QObject::disconnect(m_symbolTypeGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                        nullptr, nullptr);
    QObject::connect(m_symbolTypeGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                     controlCallbackContext(controls), [this](int id) {
                         if (id < 0 || id > static_cast<int>(SnowCanvasSymbolType::Cross))
                             return;
                         commitBracketProperty(
                             bracketProperty(SnowCanvasBracketStyleProperty::Type),
                             [id](SnowCanvasBracketStyle& style) {
                                 style.symbolType = static_cast<SnowCanvasSymbolType>(id);
                             });
                     });
    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);

    ScreenshotToolPaletteColorEditorConfig colorConfig;
    colorConfig.accessibleName = QStringLiteral("Symbol stroke color");
    colorConfig.pickerObjectName = QStringLiteral("screenshotBracketColorPicker");
    colorConfig.presetValues = style_presets::strokeColors();
    colorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    colorConfig.presetTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Symbol stroke color %1").arg(color.name());
    };
    const auto setColor = [this](const QColor& color) {
        if (!color.isValid())
            return;
        commitBracketProperty(bracketProperty(SnowCanvasBracketStyleProperty::Stroke),
                              [color](SnowCanvasBracketStyle& style) { style.stroke = color; });
    };
    if (auto reused =
            takeReusableEditor(kRoleBracketColor, kSignatureForegroundColor, layout, controls)) {
        m_bracketColorEditor.reset(
            static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        m_bracketColorEditor->rebind(colorConfig, setColor, {});
    } else {
        m_bracketColorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        m_bracketColorEditor->build(layout, controls, controls, colorConfig,
                                    m_state.bracketStyle.stroke, setColor, {}, editorServices(),
                                    metrics);
    }
    tagEditor(m_bracketColorEditor.get(), kRoleBracketColor, kSignatureForegroundColor);
    registerEditor(m_bracketColorEditor.get());

    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);
    ScreenshotToolPaletteNumericPresetEditorConfig widthConfig;
    widthConfig.slider =
        numericSlider(NumericProperty::BracketWidth,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Symbol stroke width"), 1, 72);
    widthConfig.values = style_presets::strokePresetWidths();
    widthConfig.strokePreview = true;
    widthConfig.presetTooltip = [](int, double value) {
        return ScreenshotToolPaletteTranslationText("Symbol stroke width %1").arg(value, 0, 'g', 2);
    };
    const auto cycleWidth = [this]() {
        const auto values = style_presets::strokePresetWidths();
        for (double value : values) {
            if (value > m_state.bracketStyle.strokeWidth) {
                setBracketStrokeWidth(value);
                return;
            }
        }
        if (!values.isEmpty())
            setBracketStrokeWidth(values.first());
    };
    const auto setWidth = [this](double width) { setBracketStrokeWidth(width); };
    if (auto reused =
            takeReusableEditor(kRoleOutlineWidth, kSignatureStrokeWidth, layout, controls)) {
        m_bracketWidthEditor.reset(
            static_cast<ScreenshotToolPaletteNumericPresetEditor*>(reused.release()));
        m_bracketWidthEditor->rebind(widthConfig, cycleWidth, setWidth);
    } else {
        m_bracketWidthEditor = std::make_unique<ScreenshotToolPaletteNumericPresetEditor>();
        m_bracketWidthEditor->build(layout, controls, controls, widthConfig,
                                    m_state.bracketStyle.strokeWidth, cycleWidth, setWidth,
                                    metrics);
    }
    tagEditor(m_bracketWidthEditor.get(), kRoleOutlineWidth, kSignatureStrokeWidth);
    registerEditor(m_bracketWidthEditor.get());

    if (host.addGroupSeparator) {
        if (auto* separator = host.addGroupSeparator(layout))
            separator->setObjectName(QStringLiteral("screenshotSymbolSizeSeparator"));
    }
    auto sizeConfig = snow_shot::presentation::screenshotToolPaletteSizePresetEditorConfig(
        QStringLiteral("screenshotSymbolSize"),
        QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Symbol width %1 (%2px)"));
    sizeConfig.slider = numericSlider(
        NumericProperty::SymbolWidth, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Symbol width"),
        snow_canvas_style_limits::minimumSymbolWidth, kFontSizeSliderMaximum);
    const auto setSize = [this](double value) { setSymbolWidth(value); };
    const auto cycleSize = [this] {
        const auto& values = style_presets::fontSizes();
        const auto it =
            std::upper_bound(values.cbegin(), values.cend(), m_state.bracketStyle.symbolWidth);
        setSymbolWidth(it == values.cend() ? values.first() : *it);
    };
    if (auto reused = takeReusableEditor(kRoleSymbolSize, kRoleSymbolSize, layout, controls)) {
        m_symbolSizeEditor.reset(
            static_cast<ScreenshotToolPaletteNumericPresetEditor*>(reused.release()));
        m_symbolSizeEditor->rebind(sizeConfig, cycleSize, setSize);
    } else {
        m_symbolSizeEditor = std::make_unique<ScreenshotToolPaletteNumericPresetEditor>();
        m_symbolSizeEditor->build(layout, controls, controls, sizeConfig,
                                  m_state.bracketStyle.symbolWidth, cycleSize, setSize, metrics);
    }
    tagEditor(m_symbolSizeEditor.get(), kRoleSymbolSize, kRoleSymbolSize);
    registerEditor(m_symbolSizeEditor.get());

    registerBracketEntries();
    updateBracketStyleControls();
    return controls;
}

QWidget* ScreenshotToolPaletteStyleControls::buildAngleFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (panel == nullptr)
        return nullptr;
    QWidget* controls =
        createRowWidget(panel, QStringLiteral("screenshotAngleStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    const auto tagWidget = [](QWidget* widget, const char* role, const char* signature) {
        widget->setProperty("screenshotStyleEditorRoot", true);
        widget->setProperty("screenshotStyleEditorRole", role);
        widget->setProperty("screenshotStyleEditorSignature", signature);
    };

    ScreenshotToolPaletteColorEditorConfig colorConfig;
    colorConfig.accessibleName = QStringLiteral("Angle stroke color");
    colorConfig.pickerObjectName = QStringLiteral("screenshotAngleColorPicker");
    colorConfig.presetValues = style_presets::strokeColors();
    colorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    colorConfig.presetTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Angle stroke color %1").arg(color.name());
    };
    const auto setColor = [this](const QColor& color) {
        if (!color.isValid())
            return;
        commitAngleProperty(angleProperty(SnowCanvasAngleStyleProperty::Stroke),
                            [color](SnowCanvasAngleStyle& style) { style.stroke = color; });
    };
    if (auto reused =
            takeReusableEditor(kRoleAngleColor, kSignatureForegroundColor, layout, controls)) {
        m_angleColorEditor.reset(static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        m_angleColorEditor->rebind(colorConfig, setColor, {});
    } else {
        m_angleColorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        m_angleColorEditor->build(layout, controls, controls, colorConfig,
                                  m_state.angleStyle.stroke, setColor, {}, editorServices(),
                                  metrics);
    }
    tagEditor(m_angleColorEditor.get(), kRoleAngleColor, kSignatureForegroundColor);
    registerEditor(m_angleColorEditor.get());

    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);
    ScreenshotToolPaletteNumericPresetEditorConfig widthConfig;
    widthConfig.slider =
        numericSlider(NumericProperty::AngleWidth,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Angle stroke width"), 1, 72);
    widthConfig.values = style_presets::strokePresetWidths();
    widthConfig.strokePreview = true;
    widthConfig.presetTooltip = [](int, double value) {
        return ScreenshotToolPaletteTranslationText("Angle stroke width %1").arg(value, 0, 'g', 2);
    };
    const auto cycleWidth = [this]() {
        const auto values = style_presets::strokePresetWidths();
        for (double value : values) {
            if (value > m_state.angleStyle.strokeWidth) {
                setAngleStrokeWidth(value);
                return;
            }
        }
        if (!values.isEmpty())
            setAngleStrokeWidth(values.first());
    };
    const auto setWidth = [this](double width) { setAngleStrokeWidth(width); };
    if (auto reused =
            takeReusableEditor(kRoleOutlineWidth, kSignatureStrokeWidth, layout, controls)) {
        m_angleWidthEditor.reset(
            static_cast<ScreenshotToolPaletteNumericPresetEditor*>(reused.release()));
        m_angleWidthEditor->rebind(widthConfig, cycleWidth, setWidth);
    } else {
        m_angleWidthEditor = std::make_unique<ScreenshotToolPaletteNumericPresetEditor>();
        m_angleWidthEditor->build(layout, controls, controls, widthConfig,
                                  m_state.angleStyle.strokeWidth, cycleWidth, setWidth, metrics);
    }
    tagEditor(m_angleWidthEditor.get(), kRoleOutlineWidth, kSignatureStrokeWidth);
    registerEditor(m_angleWidthEditor.get());

    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);
    QWidget* types = takeReusableWidget(kRoleAngleType, kSignatureAngleType, layout, controls);
    if (types == nullptr) {
        ScreenshotToolPaletteRadioEditorConfig config;
        config.objectName = QStringLiteral("screenshotAngleTypeButtonGroup");
        config.cycleWithAnnotationShortcut = true;
        config.useButtonMetrics = true;
        config.options = {
            {static_cast<int>(SnowCanvasAngleType::Directed), "360° angle",
             custom_outlined_icons::AngleType360()},
            {static_cast<int>(SnowCanvasAngleType::Interior), "180° angle",
             custom_outlined_icons::AngleType180()},
        };
        auto editor = createScreenshotToolPaletteRadioEditor(controls, config, metrics);
        types = editor.container;
        m_angleTypeGroup = editor.group;
        layout->addWidget(types);
    } else {
        m_angleTypeGroup = types->findChild<adqt::widgets::AdRadioButtonGroup*>();
    }
    tagWidget(types, kRoleAngleType, kSignatureAngleType);
    configureScreenshotToolPaletteTooltip(types, "Angle type");
    setScreenshotToolPaletteAccessibleNameSource(types, "Angle type");
    types->setAccessibleName(ScreenshotToolPaletteTranslationText("Angle type").translated());
    QObject::disconnect(m_angleTypeGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                        nullptr, nullptr);
    QObject::connect(m_angleTypeGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                     controlCallbackContext(controls), [this](int id) {
                         if (id < static_cast<int>(SnowCanvasAngleType::Directed) ||
                             id > static_cast<int>(SnowCanvasAngleType::Interior))
                             return;
                         commitAngleProperty(angleProperty(SnowCanvasAngleStyleProperty::Type),
                                             [id](SnowCanvasAngleStyle& style) {
                                                 style.angleType =
                                                     static_cast<SnowCanvasAngleType>(id);
                                             });
                     });

    QWidget* units = takeReusableWidget(kRoleAngleUnit, kSignatureAngleUnit, layout, controls);
    if (units == nullptr) {
        ScreenshotToolPaletteRadioEditorConfig config;
        config.objectName = QStringLiteral("screenshotAngleUnitButtonGroup");
        config.useButtonMetrics = true;
        config.options = {
            {static_cast<int>(SnowCanvasAngleUnit::Degrees), "Degrees",
             custom_outlined_icons::AngleUnitDegrees()},
            {static_cast<int>(SnowCanvasAngleUnit::Radians), "Radians",
             custom_outlined_icons::AngleUnitRadians()},
        };
        auto editor = createScreenshotToolPaletteRadioEditor(controls, config, metrics);
        units = editor.container;
        m_angleUnitGroup = editor.group;
        layout->addWidget(units);
    } else {
        m_angleUnitGroup = units->findChild<adqt::widgets::AdRadioButtonGroup*>();
    }
    tagWidget(units, kRoleAngleUnit, kSignatureAngleUnit);
    configureScreenshotToolPaletteTooltip(units, "Angle unit");
    setScreenshotToolPaletteAccessibleNameSource(units, "Angle unit");
    units->setAccessibleName(ScreenshotToolPaletteTranslationText("Angle unit").translated());
    QObject::disconnect(m_angleUnitGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                        nullptr, nullptr);
    QObject::connect(m_angleUnitGroup, &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                     controlCallbackContext(controls), [this](int id) {
                         if (id < static_cast<int>(SnowCanvasAngleUnit::Degrees) ||
                             id > static_cast<int>(SnowCanvasAngleUnit::Radians))
                             return;
                         commitAngleProperty(angleProperty(SnowCanvasAngleStyleProperty::Unit),
                                             [id](SnowCanvasAngleStyle& style) {
                                                 style.unit = static_cast<SnowCanvasAngleUnit>(id);
                                             });
                     });

    m_angleDecimalsEditor.select = qobject_cast<adqt::widgets::AdSelect*>(
        takeReusableWidget(kRoleAngleDecimals, kSignatureAngleDecimals, layout, controls));
    if (m_angleDecimalsEditor.select == nullptr) {
        ScreenshotToolPaletteSelectEditorConfig config;
        config.objectName = QStringLiteral("screenshotAngleDecimalsSelect");
        config.accessibleName = QStringLiteral("Decimal places");
        config.baseWidth = 128;
        m_angleDecimalsEditor = createScreenshotToolPaletteSelectEditor(controls, config, metrics);
        auto* model = new QStandardItemModel(m_angleDecimalsEditor.select);
        const char* labels[] = {"Integers", "1 decimal place", "2 decimal places",
                                "3 decimal places"};
        for (int i = 0; i < 4; ++i) {
            auto* item = new QStandardItem;
            item->setData(i, adqt::widgets::AdSelect::DefaultValueRole);
            setScreenshotToolPaletteItemTranslationSource(item, labels[i]);
            model->appendRow(item);
        }
        m_angleDecimalsEditor.select->setModel(model);
        layout->addWidget(m_angleDecimalsEditor.select);
    }
    tagWidget(m_angleDecimalsEditor.select, kRoleAngleDecimals, kSignatureAngleDecimals);
    QObject::disconnect(m_angleDecimalsEditor.select, &adqt::widgets::AdSelect::currentValueChanged,
                        nullptr, nullptr);
    QObject::connect(m_angleDecimalsEditor.select, &adqt::widgets::AdSelect::currentValueChanged,
                     controlCallbackContext(controls), [this](const QVariant& value) {
                         if (!value.isValid())
                             return;
                         const int places = value.toInt();
                         if (places < 0 || places > 3)
                             return;
                         commitAngleProperty(
                             angleProperty(SnowCanvasAngleStyleProperty::DecimalPlaces),
                             [places](SnowCanvasAngleStyle& style) {
                                 style.decimalPlaces = static_cast<quint32>(places);
                             });
                     });

    registerAngleEntries();
    updateAngleStyleControls();
    refreshToolbarMetrics(metrics);
    return controls;
}

QWidget* ScreenshotToolPaletteStyleControls::buildDistanceFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    if (panel == nullptr)
        return nullptr;
    QWidget* controls =
        createRowWidget(panel, QStringLiteral("screenshotDistanceStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    const auto tagWidget = [](QWidget* widget, const char* role, const char* signature) {
        widget->setProperty("screenshotStyleEditorRoot", true);
        widget->setProperty("screenshotStyleEditorRole", role);
        widget->setProperty("screenshotStyleEditorSignature", signature);
    };

    ScreenshotToolPaletteColorEditorConfig colorConfig;
    colorConfig.accessibleName = QStringLiteral("Distance stroke color");
    colorConfig.pickerObjectName = QStringLiteral("screenshotDistanceColorPicker");
    colorConfig.presetValues = style_presets::strokeColors();
    colorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    colorConfig.presetTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Distance stroke color %1").arg(color.name());
    };
    const auto setColor = [this](const QColor& color) {
        if (!color.isValid())
            return;
        commitDistanceProperty(SnowCanvasDistanceStylePropertyStrokeColor,
                               [color](SnowCanvasDistanceStyle& style) { style.stroke = color; });
    };
    if (auto reused =
            takeReusableEditor(kRoleDistanceColor, kSignatureForegroundColor, layout, controls)) {
        m_distanceColorEditor.reset(
            static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        m_distanceColorEditor->rebind(colorConfig, setColor, {});
    } else {
        m_distanceColorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        m_distanceColorEditor->build(layout, controls, controls, colorConfig,
                                     m_state.distanceStyle.stroke, setColor, {}, editorServices(),
                                     metrics);
    }
    tagEditor(m_distanceColorEditor.get(), kRoleDistanceColor, kSignatureForegroundColor);
    registerEditor(m_distanceColorEditor.get());

    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);
    ScreenshotToolPaletteNumericPresetEditorConfig widthConfig;
    widthConfig.slider =
        numericSlider(NumericProperty::DistanceWidth,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Distance stroke width"), 1, 72);
    widthConfig.values = style_presets::strokePresetWidths();
    widthConfig.strokePreview = true;
    widthConfig.presetTooltip = [](int, double value) {
        return ScreenshotToolPaletteTranslationText("Distance stroke width %1")
            .arg(value, 0, 'g', 2);
    };
    const auto cycleWidth = [this]() {
        const auto values = style_presets::strokePresetWidths();
        for (double value : values) {
            if (value > m_state.distanceStyle.strokeWidth) {
                setDistanceStrokeWidth(value);
                return;
            }
        }
        if (!values.isEmpty())
            setDistanceStrokeWidth(values.first());
    };
    const auto setWidth = [this](double width) { setDistanceStrokeWidth(width); };
    if (auto reused =
            takeReusableEditor(kRoleOutlineWidth, kSignatureStrokeWidth, layout, controls)) {
        m_distanceWidthEditor.reset(
            static_cast<ScreenshotToolPaletteNumericPresetEditor*>(reused.release()));
        m_distanceWidthEditor->rebind(widthConfig, cycleWidth, setWidth);
    } else {
        m_distanceWidthEditor = std::make_unique<ScreenshotToolPaletteNumericPresetEditor>();
        m_distanceWidthEditor->build(layout, controls, controls, widthConfig,
                                     m_state.distanceStyle.strokeWidth, cycleWidth, setWidth,
                                     metrics);
    }
    tagEditor(m_distanceWidthEditor.get(), kRoleOutlineWidth, kSignatureStrokeWidth);
    registerEditor(m_distanceWidthEditor.get());

    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);
    m_distanceValueInput = qobject_cast<adqt::widgets::AdInputNumber*>(
        takeReusableWidget(kRoleDistanceValue, kSignatureDistanceValue, layout, controls));
    if (m_distanceValueInput == nullptr) {
        m_distanceValueInput = new adqt::widgets::AdInputNumber(controls);
        m_distanceValueInput->setTextPolicy(new DistanceValueTextPolicy(m_distanceValueInput));
        layout->addWidget(m_distanceValueInput);
    }
    m_distanceValueInput->setObjectName(QStringLiteral("screenshotDistanceValueInput"));
    m_distanceValueInput->setPrefixIconRef(custom_outlined_icons::DistanceValueScale());
    m_distanceValueInput->setVariant(adqt::widgets::AdInputNumber::Variant::Borderless);
    m_distanceValueInput->setValueMode(adqt::widgets::AdInputNumber::ValueMode::ExactDecimal);
    m_distanceValueInput->setDecimals(3);
    m_distanceValueInput->setExactSingleStep(QStringLiteral("0.1"));
    m_distanceValueInput->setWheelStepEnabled(true);
    m_distanceValueInput->setControlSize(adqt::widgets::AdInputNumber::ControlSize::Small);
    m_distanceValueInput->setStepButtonLayout(
        adqt::widgets::AdInputNumber::StepButtonLayout::Compact);
    configureScreenshotToolPaletteTooltip(m_distanceValueInput, "Actual distance value");
    setScreenshotToolPaletteAccessibleNameSource(m_distanceValueInput, "Actual distance value");
    m_distanceValueInput->setAccessibleName(
        ScreenshotToolPaletteTranslationText("Actual distance value").translated());
    tagWidget(m_distanceValueInput, kRoleDistanceValue, kSignatureDistanceValue);
    QObject::disconnect(m_distanceValueInput, &adqt::widgets::AdInputNumber::exactValueChanged,
                        nullptr, nullptr);
    QObject::connect(m_distanceValueInput, &adqt::widgets::AdInputNumber::exactValueChanged,
                     controlCallbackContext(controls), [this](const QString& text) {
                         bool ok = false;
                         const double value = text.toDouble(&ok);
                         if (ok)
                             setDistanceValue(value);
                     });

    const auto setUnit = [this](SnowCanvasDistanceUnit unit) {
        commitDistanceProperty(SnowCanvasDistanceStylePropertyUnit,
                               [unit](SnowCanvasDistanceStyle& style) { style.unit = unit; });
    };
    if (auto reused =
            takeReusableEditor(kRoleDistanceUnit, kSignatureDistanceUnit, layout, controls)) {
        m_distanceUnitEditor.reset(
            static_cast<ScreenshotToolPaletteDistanceUnitEditor*>(reused.release()));
        m_distanceUnitEditor->rebind(setUnit);
    } else {
        m_distanceUnitEditor = std::make_unique<ScreenshotToolPaletteDistanceUnitEditor>();
        m_distanceUnitEditor->build(layout, controls, setUnit, editorServices(), metrics);
    }
    tagEditor(m_distanceUnitEditor.get(), kRoleDistanceUnit, kSignatureDistanceUnit);
    registerEditor(m_distanceUnitEditor.get());

    m_distanceDecimalsEditor.select = qobject_cast<adqt::widgets::AdSelect*>(
        takeReusableWidget(kRoleDistanceDecimals, kSignatureDistanceDecimals, layout, controls));
    if (m_distanceDecimalsEditor.select == nullptr) {
        ScreenshotToolPaletteSelectEditorConfig config;
        config.objectName = QStringLiteral("screenshotDistanceDecimalsSelect");
        config.accessibleName = QStringLiteral("Decimal places");
        config.baseWidth = 128;
        m_distanceDecimalsEditor =
            createScreenshotToolPaletteSelectEditor(controls, config, metrics);
        auto* model = new QStandardItemModel(m_distanceDecimalsEditor.select);
        const char* labels[] = {"Integers", "1 decimal place", "2 decimal places",
                                "3 decimal places"};
        for (int i = 0; i < 4; ++i) {
            auto* item = new QStandardItem;
            item->setData(i, adqt::widgets::AdSelect::DefaultValueRole);
            setScreenshotToolPaletteItemTranslationSource(item, labels[i]);
            model->appendRow(item);
        }
        m_distanceDecimalsEditor.select->setModel(model);
        layout->addWidget(m_distanceDecimalsEditor.select);
    }
    tagWidget(m_distanceDecimalsEditor.select, kRoleDistanceDecimals, kSignatureDistanceDecimals);
    QObject::disconnect(m_distanceDecimalsEditor.select,
                        &adqt::widgets::AdSelect::currentValueChanged, nullptr, nullptr);
    QObject::connect(m_distanceDecimalsEditor.select, &adqt::widgets::AdSelect::currentValueChanged,
                     controlCallbackContext(controls), [this](const QVariant& value) {
                         if (!value.isValid())
                             return;
                         const int places = value.toInt();
                         if (places < 0 || places > 3)
                             return;
                         commitDistanceProperty(SnowCanvasDistanceStylePropertyDecimalPlaces,
                                                [places](SnowCanvasDistanceStyle& style) {
                                                    style.decimalPlaces = places;
                                                });
                     });

    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);
    m_distanceScaleEditor = dynamic_cast<IconNumericValuePreviewButton*>(
        takeReusableWidget(kRoleDistanceScale, kSignatureArrowRatio, layout, controls));
    if (m_distanceScaleEditor == nullptr) {
        m_distanceScaleEditor = createScreenshotToolPaletteIconNumericValueButton(
            controls, nullptr, custom_outlined_icons::ArrowRatio(), 1, QStringLiteral("3.0"),
            metrics);
        layout->addWidget(m_distanceScaleEditor);
    }
    m_distanceScaleEditor->setObjectName(QStringLiteral("screenshotDistanceEndpointScaleButton"));
    m_distanceScaleEditor->setDecimalPlaces(1);
    tagWidget(m_distanceScaleEditor, kRoleDistanceScale, kSignatureArrowRatio);
    QObject::disconnect(m_distanceScaleEditor, &adqt::widgets::AdButton::clicked, nullptr, nullptr);
    const auto scaleSlider =
        numericSlider(NumericProperty::DistanceScale,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Endpoint scale"), 0.5, 3.0, 0.1,
                      [this](double value) { setDistanceEndpointScale(value); });
    bindScreenshotToolPaletteNumericSlider(m_distanceScaleEditor, scaleSlider);
    QObject::connect(m_distanceScaleEditor, &adqt::widgets::AdButton::clicked,
                     controlCallbackContext(controls), [this]() { setDistanceEndpointScale(1.0); });

    ScreenshotToolPaletteIconOptionEditorConfig endpointConfig;
    endpointConfig.accessibleName = QStringLiteral("Endpoint style");
    endpointConfig.triggerTooltip = QStringLiteral("Endpoint style");
    endpointConfig.gridColumnCount = 4;
    const QVector<SnowCanvasArrowhead> arrowheads{
        SnowCanvasArrowhead::None,
        SnowCanvasArrowhead::Arrow,
        SnowCanvasArrowhead::Bar,
        SnowCanvasArrowhead::Dot,
        SnowCanvasArrowhead::Circle,
        SnowCanvasArrowhead::CircleOutline,
        SnowCanvasArrowhead::IndentedTriangle,
        SnowCanvasArrowhead::Triangle,
        SnowCanvasArrowhead::TriangleOutline,
        SnowCanvasArrowhead::Diamond,
        SnowCanvasArrowhead::DiamondOutline,
        SnowCanvasArrowhead::CrowfootOne,
        SnowCanvasArrowhead::CrowfootMany,
        SnowCanvasArrowhead::CrowfootOneOrMany,
    };
    for (SnowCanvasArrowhead arrowhead : arrowheads) {
        endpointConfig.options.push_back({static_cast<int>(arrowhead),
                                          arrowheadOptionTooltipSource(false, arrowhead),
                                          arrowheadIcon(arrowhead, false)});
    }
    const auto setEndpoint = [this](int value) {
        commitDistanceProperty(SnowCanvasDistanceStylePropertyEndpointStyle,
                               [value](SnowCanvasDistanceStyle& style) {
                                   style.endpointStyle = static_cast<SnowCanvasArrowhead>(value);
                               });
    };
    if (auto reused =
            takeReusableEditor(kRoleDistanceEndpoint, kSignatureArrowhead, layout, controls)) {
        m_distanceEndpointEditor.reset(
            static_cast<ScreenshotToolPaletteIconOptionEditor*>(reused.release()));
        m_distanceEndpointEditor->rebind(endpointConfig, setEndpoint);
    } else {
        m_distanceEndpointEditor = std::make_unique<ScreenshotToolPaletteIconOptionEditor>();
        m_distanceEndpointEditor->build(layout, controls, controls, endpointConfig,
                                        static_cast<int>(m_state.distanceStyle.endpointStyle),
                                        setEndpoint, editorServices(), metrics);
    }
    tagEditor(m_distanceEndpointEditor.get(), kRoleDistanceEndpoint, kSignatureArrowhead);
    registerEditor(m_distanceEndpointEditor.get());
    registerDistanceEntries();
    updateDistanceStyleControls();
    refreshToolbarMetrics(metrics);
    return controls;
}

void ScreenshotToolPaletteStyleControls::buildBrushWidthEditor(
    std::unique_ptr<ScreenshotToolPaletteNumericPresetEditor>& editor, QWidget* controls,
    const ScreenshotToolPaletteNumericPresetEditorConfig& config, double width, bool enabled,
    const std::function<void()>& cycleWidth, const std::function<void(double)>& setWidth,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    auto* layout = static_cast<QBoxLayout*>(controls->layout());
    if (auto reused = takeReusableEditor(kRoleBrushWidth, kSignatureBrushWidth, layout, controls)) {
        editor.reset(static_cast<ScreenshotToolPaletteNumericPresetEditor*>(reused.release()));
        editor->rebind(config, cycleWidth, setWidth);
        editor->update(width, false);
    } else {
        editor = std::make_unique<ScreenshotToolPaletteNumericPresetEditor>();
        editor->build(layout, controls, controls, config, width, cycleWidth, setWidth, metrics);
    }
    tagEditor(editor.get(), kRoleBrushWidth, kSignatureBrushWidth);
    registerEditor(editor.get());
    editor->rootWidget()->setEnabled(enabled);
}

QWidget* ScreenshotToolPaletteStyleControls::buildHighlightFamily(
    int tool, QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.highlight");
    if (panel == nullptr)
        return nullptr;
    using Tool = ScreenshotToolPalette::Tool;
    const bool brush = static_cast<Tool>(tool) == Tool::BrushHighlight;
    QWidget* controls =
        createRowWidget(panel,
                        brush ? QStringLiteral("screenshotPenHighlightStyleControls")
                              : QStringLiteral("screenshotHighlightStyleControls"),
                        host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    const QVector<ScreenshotToolPaletteStyleModeSelectorOption> modes{
        {static_cast<int>(Tool::BrushHighlight), QStringLiteral("Brush highlight"),
         outlined_icons::Highlight()},
        {static_cast<int>(Tool::RectangleHighlight), QStringLiteral("Rectangle highlight"),
         custom_outlined_icons::ShapeRectangle()},
    };
    QWidget* selector =
        takeReusableWidget(kRoleHighlightMode, kSignatureHighlightMode, layout, controls);
    if (selector == nullptr && host.createModeSelector) {
        selector = host.createModeSelector(
            controls, QStringLiteral("screenshotHighlightModeSelector"), tool, modes);
        if (selector != nullptr) {
            selector->setProperty("screenshotStyleEditorRoot", true);
            selector->setProperty("screenshotStyleEditorRole", kRoleHighlightMode);
            selector->setProperty("screenshotStyleEditorSignature", kSignatureHighlightMode);
            layout->addWidget(selector);
        }
    }
    if (host.addGroupSpacing)
        host.addGroupSpacing(layout);

    auto& colorEditor = brush ? m_brushHighlightColorEditor : m_highlightColorEditor;
    ScreenshotToolPaletteColorEditorConfig colorConfig;
    colorConfig.accessibleName =
        brush ? QStringLiteral("Brush highlight color") : QStringLiteral("Highlight color");
    colorConfig.presetValues = style_presets::highlightColors();
    colorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Highlight;
    colorConfig.presetTooltip = [brush](const QColor& color) {
        return ScreenshotToolPaletteTranslationText(brush ? "Brush highlight color %1"
                                                          : "Highlight color %1")
            .arg(color.name());
    };
    const auto setHighlightColor = [this, brush](const QColor& color) {
        if (brush)
            setBrushHighlightColor(color);
        else
            setFillColor(color);
    };
    if (auto reused =
            takeReusableEditor(kRoleHighlightColor, kSignatureHighlightColor, layout, controls)) {
        colorEditor.reset(static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        colorEditor->rebind(colorConfig, setHighlightColor, {});
    } else {
        colorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        colorEditor->build(layout, controls, controls, colorConfig,
                           brush ? m_state.m_brushHighlightStyle.stroke
                                 : m_state.m_highlightStyle.fillColor(),
                           setHighlightColor, {}, editorServices(), metrics);
    }
    tagEditor(colorEditor.get(), kRoleHighlightColor, kSignatureHighlightColor);
    registerEditor(colorEditor.get());
    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);

    ScreenshotToolPaletteWidthColorEditorConfig highlightStrokeConfig;
    highlightStrokeConfig.popupObjectName = QStringLiteral("screenshotHighlightStrokeOptions");
    highlightStrokeConfig.widthRowObjectName =
        QStringLiteral("screenshotHighlightStrokeWidthPresets");
    highlightStrokeConfig.colorRowObjectName =
        QStringLiteral("screenshotHighlightStrokeColorPresets");
    highlightStrokeConfig.accessibleName =
        QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Highlight outline width");
    highlightStrokeConfig.widthPresetTooltip =
        QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Highlight outline width %1px");
    highlightStrokeConfig.widthValues = m_state.m_highlightStyle.strokeWidthValues();
    highlightStrokeConfig.colorValues = m_state.m_highlightStyle.strokeColorValues();
    highlightStrokeConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    highlightStrokeConfig.colorTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Highlight outline color %1").arg(color.name());
    };
    const auto setWidth = [this, brush](double width) {
        if (!brush)
            setStrokeWidth(width);
    };
    const auto setColor = [this, brush](const QColor& color) {
        if (!brush)
            setStrokeColor(color);
    };
    if (auto reused =
            takeReusableEditor(kRoleHighlightBorder, kSignatureHighlightBorder, layout, controls)) {
        m_highlightStrokeEditor.reset(
            static_cast<ScreenshotToolPaletteWidthColorEditor*>(reused.release()));
        m_highlightStrokeEditor->rebind(highlightStrokeConfig, setWidth, setColor);
    } else {
        m_highlightStrokeEditor = std::make_unique<ScreenshotToolPaletteWidthColorEditor>();
        m_highlightStrokeEditor->build(layout, controls, controls, highlightStrokeConfig,
                                       m_state.m_highlightStyle.strokeWidth(),
                                       m_state.m_highlightStyle.strokeColor(), setWidth, setColor,
                                       editorServices(), metrics);
    }
    registerEditor(m_highlightStrokeEditor.get());
    tagEditor(m_highlightStrokeEditor.get(), kRoleHighlightBorder, kSignatureHighlightBorder);
    m_highlightStrokeEditor->rootWidget()->setEnabled(!brush);

    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);
    auto widthConfig = snow_shot::presentation::screenshotToolPaletteSizePresetEditorConfig(
        QString(), "Brush highlight width %1 (%2px)");
    widthConfig.slider =
        numericSlider(NumericProperty::BrushHighlightWidth,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush highlight width"), 1, 72);
    buildBrushWidthEditor(
        m_brushHighlightStrokeWidthEditor, controls, widthConfig,
        m_state.m_brushHighlightStyle.strokeWidth, brush, {},
        [this, brush](double value) {
            if (brush)
                setBrushHighlightStrokeWidth(value);
        },
        metrics);

    registerHighlightEntries();
    registerBrushHighlightEntries();
    updateHighlightStyleControls();
    updateBrushHighlightStyleControls();
    return controls;
}

QWidget* ScreenshotToolPaletteStyleControls::buildCropFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const std::function<void(const snow_shot::presentation::ImageCropEffect&)>& changed,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    using Effect = snow_shot::presentation::ImageCropEffect;
    using Style = Effect::Style;
    auto* controls = createRowWidget(panel, QStringLiteral("imageEditingCropStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    auto* context = controlCallbackContext(controls);

    ScreenshotToolPaletteSelectEditorConfig select;
    select.objectName = QStringLiteral("imageEditingCropStyle");
    select.baseWidth = 132;
    select.accessibleName =
        QString::fromLatin1(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Crop style"));
    select.placeholder = select.accessibleName;
    m_cropStyle = createScreenshotToolPaletteSelectEditor(controls, select, metrics);
    m_cropStyle.select->setFocusPolicy(Qt::StrongFocus);
    auto* model = new QStandardItemModel(m_cropStyle.select);
    const auto addStyle = [model](Style style, const char* label) {
        auto* item = new QStandardItem;
        item->setData(static_cast<int>(style), adqt::widgets::AdSelect::DefaultValueRole);
        setScreenshotToolPaletteItemTranslationSource(item, label);
        model->appendRow(item);
    };
    addStyle(Style::None, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "No effect"));
    addStyle(Style::Sawtooth, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sawtooth"));
    addStyle(Style::TornPaper, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Torn Paper"));
    addStyle(Style::Wave, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Wave"));
    m_cropStyle.select->setModel(model);
    m_cropStyle.select->setCurrentValue(static_cast<int>(m_cropEffect.style));
    layout->addWidget(m_cropStyle.select);
    QObject::connect(m_cropStyle.select, &adqt::widgets::AdSelect::currentValueChanged, context,
                     [this, changed](const QVariant& value) {
                         if (!value.isValid())
                             return;
                         m_cropEffect.style = static_cast<Style>(value.toInt());
                         changed(m_cropEffect);
                     });

    host.addGroupSeparator(layout);
    ScreenshotToolPaletteSliderEditorConfig size;
    size.iconObjectName = QStringLiteral("imageEditingCropSizeIcon");
    size.sliderObjectName = QStringLiteral("imageEditingCropSizeSlider");
    size.accessibleName =
        QString::fromLatin1(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Effect size"));
    size.sliderTooltip = size.accessibleName;
    size.iconRef = custom_outlined_icons::CropEffectSize();
    size.initialValue = m_cropEffect.size;
    size.baseIconSize = kCompactSliderIconSize;
    m_cropSize = createScreenshotToolPaletteSliderEditor(layout, controls, size, metrics);
    m_cropSize.slider->setRange(Effect::minimumSize, Effect::maximumSize);
    m_cropSize.slider->setFocusPolicy(Qt::StrongFocus);
    m_cropSize.slider->setTooltipFormatter([](double value) {
        return QCoreApplication::translate("ScreenshotToolPalette", "%1 px").arg(qRound(value));
    });
    retranslateCropUi();
    QObject::connect(m_cropSize.slider, &adqt::widgets::AdSlider::valueChanged, context,
                     [this, changed](double value) {
                         m_cropEffect.size = qRound(value);
                         retranslateCropUi();
                         changed(m_cropEffect);
                     });

    host.addGroupSeparator(layout);
    ScreenshotToolPaletteColorEditorConfig color;
    color.accessibleName =
        QString::fromLatin1(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Gap color"));
    color.pickerObjectName = QStringLiteral("imageEditingCropGapColorPicker");
    color.triggerObjectName = QStringLiteral("imageEditingCropGapColorTrigger");
    color.presetValues = style_presets::strokeColors();
    color.presetSource = snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    color.presetTooltip = [](const QColor& swatch) {
        return ScreenshotToolPaletteTranslationText(
                   QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Gap color %1"))
            .arg(swatch.name());
    };
    const auto setGapColor = [this, changed](const QColor& value) {
        if (!value.isValid())
            return;
        m_cropEffect.gapColor = value;
        m_cropColor->update(value, false);
        changed(m_cropEffect);
    };
    m_cropColor = std::make_unique<ScreenshotToolPaletteColorEditor>();
    m_cropColor->build(layout, controls, controls, color, m_cropEffect.gapColor, setGapColor, {},
                       editorServices(), metrics);
    auto* picker = m_cropColor->picker();
    picker->setAllowClear(true);
    QObject::connect(picker, &adqt::widgets::AdColorPicker::cleared, context,
                     [setGapColor] { setGapColor(Qt::transparent); });
    registerEditor(m_cropColor.get());
    return controls;
}

void ScreenshotToolPaletteStyleControls::setCropEffect(
    const snow_shot::presentation::ImageCropEffect& effect) {
    m_cropEffect = effect;
    if (m_cropStyle.select) {
        const QSignalBlocker block(m_cropStyle.select);
        m_cropStyle.select->setCurrentValue(static_cast<int>(effect.style));
    }
    if (m_cropSize.slider) {
        const QSignalBlocker block(m_cropSize.slider);
        m_cropSize.slider->setValue(effect.size);
        retranslateCropUi();
    }
    if (m_cropColor)
        m_cropColor->update(effect.gapColor, false);
}

void ScreenshotToolPaletteStyleControls::retranslateCropUi() {
    if (m_cropSize.slider)
        m_cropSize.slider->setAccessibleDescription(
            m_cropSize.slider->tooltipFormatter()(m_cropEffect.size));
}

QWidget* ScreenshotToolPaletteStyleControls::buildSpotlightFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteSpotlightCallbacks& spotlightCallbacks,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.spotlight");
    if (panel == nullptr) {
        return nullptr;
    }
    QWidget* controls =
        createRowWidget(panel, QStringLiteral("screenshotSpotlightStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());

    static_cast<void>(buildShapeSelector(controls, host, metrics, true));
    updateSpotlightShapeControls();

    ScreenshotToolPaletteColorEditorConfig spotlightColorConfig;
    spotlightColorConfig.accessibleName = QStringLiteral("Mask color");
    spotlightColorConfig.pickerObjectName = QStringLiteral("screenshotSpotlightColorPicker");
    spotlightColorConfig.triggerObjectName = QStringLiteral("screenshotSpotlightColorTrigger");
    spotlightColorConfig.presetValues = style_presets::textColors();
    spotlightColorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    spotlightColorConfig.presetTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Mask color %1").arg(color.name());
    };
    if (auto reused = takeReusableEditor(kRoleMaskColor, kSignatureMaskColor, layout, controls)) {
        m_spotlightColorEditor.reset(
            static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        m_spotlightColorEditor->rebind(spotlightColorConfig, spotlightCallbacks.commitColor,
                                       spotlightCallbacks.previewColor);
    } else {
        m_spotlightColorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        m_spotlightColorEditor->build(layout, controls, controls, spotlightColorConfig,
                                      m_state.spotlightConfig.color, spotlightCallbacks.commitColor,
                                      spotlightCallbacks.previewColor, editorServices(), metrics);
    }
    registerEditor(m_spotlightColorEditor.get());
    tagEditor(m_spotlightColorEditor.get(), kRoleMaskColor, kSignatureMaskColor);

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    ScreenshotToolPaletteSliderEditorConfig opacityConfig;
    opacityConfig.iconObjectName = QStringLiteral("screenshotSpotlightOpacityIcon");
    opacityConfig.sliderObjectName = QStringLiteral("screenshotSpotlightOpacitySlider");
    opacityConfig.accessibleName = QStringLiteral("Opacity");
    opacityConfig.sliderTooltip = QStringLiteral("Adjust opacity");
    opacityConfig.iconRef = custom_outlined_icons::Opacity();
    opacityConfig.initialValue =
        qRound(std::clamp(m_state.spotlightConfig.opacity, 0.0, 1.0) * 100.0);
    opacityConfig.baseIconSize = kCompactSliderIconSize;
    opacityConfig.baseSliderWidth = kCompactSliderWidth;
    QWidget* opacityRoot = takeReusableWidget(kRoleOpacity, kSignatureOpacity, layout, controls);
    if (opacityRoot == nullptr) {
        opacityRoot = createRawEditorRoot(layout, controls, kRoleOpacity, kSignatureOpacity);
        m_spotlightOpacityEditor = createScreenshotToolPaletteSliderEditor(
            static_cast<QBoxLayout*>(opacityRoot->layout()), opacityRoot, opacityConfig, metrics);
        finalizeRawEditorRoot(opacityRoot);
    } else {
        const QList<QLabel*> labels = opacityRoot->findChildren<QLabel*>();
        const QList<adqt::widgets::AdSlider*> sliders =
            opacityRoot->findChildren<adqt::widgets::AdSlider*>();
        m_spotlightOpacityEditor.icon = labels.isEmpty() ? nullptr : labels.constFirst();
        m_spotlightOpacityEditor.slider = sliders.isEmpty() ? nullptr : sliders.constFirst();
        m_spotlightOpacityEditor.iconRef = opacityConfig.iconRef;
        m_spotlightOpacityEditor.baseIconSize = opacityConfig.baseIconSize;
        m_spotlightOpacityEditor.baseSliderWidth = opacityConfig.baseSliderWidth;
        m_spotlightOpacityEditor.icon->setObjectName(opacityConfig.iconObjectName);
        m_spotlightOpacityEditor.slider->setObjectName(opacityConfig.sliderObjectName);
        m_spotlightOpacityEditor.slider->setAccessibleName(opacityConfig.accessibleName);
        m_spotlightOpacityEditor.slider->setToolTip(opacityConfig.sliderTooltip);
        configureScreenshotToolPaletteSliderEditor(m_spotlightOpacityEditor, metrics);
    }
    QObject::disconnect(m_spotlightOpacityEditor.slider, nullptr,
                        controlCallbackContext(opacityRoot), nullptr);
    QObject::connect(m_spotlightOpacityEditor.slider, &adqt::widgets::AdSlider::valueChanged,
                     controlCallbackContext(opacityRoot), [this, spotlightCallbacks](double value) {
                         m_spotlightOpacityEditor.slider->setAccessibleDescription(
                             QStringLiteral("%1%").arg(qRound(value)));
                         if (spotlightCallbacks.setOpacity) {
                             spotlightCallbacks.setOpacity(std::clamp(value / 100.0, 0.0, 1.0));
                         }
                     });
    {
        const QSignalBlocker blocker(m_spotlightOpacityEditor.slider);
        m_spotlightOpacityEditor.slider->setValue(opacityConfig.initialValue);
        m_spotlightOpacityEditor.slider->setAccessibleDescription(
            QStringLiteral("%1%").arg(opacityConfig.initialValue));
    }
    buildCornerRadiusEditor(controls, qRound(m_state.spotlightCornerRadii.topLeft), host, metrics);
    updateSpotlightShapeControls();
    return controls;
}

QWidget* ScreenshotToolPaletteStyleControls::buildTextFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.text");
    if (panel == nullptr) {
        return nullptr;
    }
    QWidget* controls = createRowWidget(panel, QStringLiteral("screenshotTextStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    const SnowCanvasTextStyle& style = m_state.m_textStyle.textStyle();

    ScreenshotToolPaletteColorEditorConfig textColorConfig;
    textColorConfig.accessibleName = QStringLiteral("Text color");
    textColorConfig.presetValues = m_state.m_textStyle.colorValues();
    textColorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    textColorConfig.observePopup = true;
    textColorConfig.presetTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Text color %1").arg(color.name());
    };
    if (auto reused =
            takeReusableEditor(kRoleForegroundColor, kSignatureForegroundColor, layout, controls)) {
        m_textColorEditor.reset(static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        m_textColorEditor->rebind(textColorConfig,
                                  [this](const QColor& color) { setTextColor(color); }, {});
    } else {
        m_textColorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        m_textColorEditor->build(
            layout, controls, controls, textColorConfig, style.color,
            [this](const QColor& color) { setTextColor(color); }, {}, editorServices(), metrics);
    }
    tagEditor(m_textColorEditor.get(), kRoleForegroundColor, kSignatureForegroundColor);
    registerEditor(m_textColorEditor.get());

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }
    ScreenshotToolPaletteFontEditorConfig textFontConfig;
    textFontConfig.accessibleName = QStringLiteral("Text font family");
    textFontConfig.slider = numericSlider(
        NumericProperty::TextFontSize, QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text font size"),
        snow_canvas_style_limits::minimumFontSize, kFontSizeSliderMaximum);
    textFontConfig.sizeValues = m_state.m_textStyle.fontSizeValues();
    textFontConfig.observePopup = true;
    textFontConfig.presetTooltip = [](int index, double value) {
        return style_presets::sizePresetTooltip("Text font size %1 (%2px)", index, value);
    };
    if (auto reused = takeReusableEditor(kRoleTextFont, kSignatureTextFont, layout, controls)) {
        m_textFontEditor.reset(static_cast<ScreenshotToolPaletteFontEditor*>(reused.release()));
        m_textFontEditor->rebind(
            textFontConfig, [this]() { cycleTextFontSize(); },
            [this](double value) { setTextFontSize(value); },
            [this](const QString& value) { setTextFontFamily(value); });
    } else {
        m_textFontEditor = std::make_unique<ScreenshotToolPaletteFontEditor>();
        m_textFontEditor->build(
            layout, controls, controls, textFontConfig, style.fontSize, style.fontFamily,
            [this]() { cycleTextFontSize(); }, [this](double value) { setTextFontSize(value); },
            [this](const QString& value) { setTextFontFamily(value); }, editorServices(), metrics);
    }
    tagEditor(m_textFontEditor.get(), kRoleTextFont, kSignatureTextFont);
    registerEditor(m_textFontEditor.get());

    const auto commitEmphasis = [this](quint32 property, bool enabled) {
        setTextEmphasis(property, enabled);
    };
    if (auto reused =
            takeReusableEditor(kRoleTextEmphasis, kSignatureTextEmphasis, layout, controls)) {
        m_textEmphasisEditor.reset(
            static_cast<ScreenshotToolPaletteTextEmphasisEditor*>(reused.release()));
        m_textEmphasisEditor->rebind(commitEmphasis);
    } else {
        m_textEmphasisEditor = std::make_unique<ScreenshotToolPaletteTextEmphasisEditor>();
        m_textEmphasisEditor->build(layout, controls, controls, commitEmphasis, metrics);
    }
    tagEditor(m_textEmphasisEditor.get(), kRoleTextEmphasis, kSignatureTextEmphasis);
    registerEditor(m_textEmphasisEditor.get());

    const auto alignmentConfig = textAlignmentEditorConfig();
    if (auto reused =
            takeReusableEditor(kRoleTextAlignment, kSignatureTextAlignment, layout, controls)) {
        m_textAlignmentEditor.reset(
            static_cast<ScreenshotToolPaletteIconOptionEditor*>(reused.release()));
        m_textAlignmentEditor->rebind(alignmentConfig, [this](int value) {
            setTextHorizontalAlign(static_cast<SnowCanvasTextHorizontalAlign>(value));
        });
    } else {
        m_textAlignmentEditor = std::make_unique<ScreenshotToolPaletteIconOptionEditor>();
        m_textAlignmentEditor->build(
            layout, controls, controls, alignmentConfig, static_cast<int>(style.horizontalAlign),
            [this](int value) {
                setTextHorizontalAlign(static_cast<SnowCanvasTextHorizontalAlign>(value));
            },
            editorServices(), metrics);
    }
    registerEditor(m_textAlignmentEditor.get());
    tagEditor(m_textAlignmentEditor.get(), kRoleTextAlignment, kSignatureTextAlignment);

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }
    ScreenshotToolPaletteWidthColorEditorConfig textStrokeConfig;
    textStrokeConfig.popupObjectName = QStringLiteral("screenshotTextStrokeWidthOptions");
    textStrokeConfig.widthRowObjectName = QStringLiteral("screenshotTextStrokeWidthPresets");
    textStrokeConfig.colorRowObjectName = QStringLiteral("screenshotTextStrokeColorPresets");
    textStrokeConfig.accessibleName =
        QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text outline width");
    textStrokeConfig.widthPresetTooltip =
        QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text outline width %1px");
    textStrokeConfig.widthValues = style_presets::strokePresetWidths();
    textStrokeConfig.colorValues = m_state.m_textStyle.fillColorValues();
    textStrokeConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Fill;
    textStrokeConfig.observePopup = true;
    textStrokeConfig.colorTooltip = [](const QColor& color) {
        return color.alpha() == 0
                   ? ScreenshotToolPaletteTranslationText("Text outline color transparent")
                   : ScreenshotToolPaletteTranslationText("Text outline color %1")
                         .arg(color.name());
    };
    if (auto reused = takeReusableEditor(kRoleTextStroke, kSignatureTextStroke, layout, controls)) {
        m_textStrokeEditor.reset(
            static_cast<ScreenshotToolPaletteWidthColorEditor*>(reused.release()));
        m_textStrokeEditor->rebind(
            textStrokeConfig, [this](double width) { setTextStrokeWidth(width); },
            [this](const QColor& color) { setTextStrokeColor(color); });
    } else {
        m_textStrokeEditor = std::make_unique<ScreenshotToolPaletteWidthColorEditor>();
        m_textStrokeEditor->build(
            layout, controls, controls, textStrokeConfig, style.strokeWidth, style.stroke,
            [this](double width) { setTextStrokeWidth(width); },
            [this](const QColor& color) { setTextStrokeColor(color); }, editorServices(), metrics);
    }
    registerEditor(m_textStrokeEditor.get());
    tagEditor(m_textStrokeEditor.get(), kRoleTextStroke, kSignatureTextStroke);
    addToolbarSpacing(layout, kTextStrokeColorTrailingSpacing, metrics);

    ScreenshotToolPaletteFillEditorConfig textFillConfig;
    textFillConfig.accessibleName = QStringLiteral("Text background color");
    textFillConfig.popupObjectName = QStringLiteral("screenshotTextFillOptions");
    textFillConfig.presetRowObjectName = QStringLiteral("screenshotTextFillColorPresets");
    textFillConfig.colorValues = m_state.m_textStyle.fillColorValues();
    textFillConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Fill;
    textFillConfig.observePopup = true;
    textFillConfig.colorTooltip = [](const QColor& color) {
        return color.alpha() == 0
                   ? ScreenshotToolPaletteTranslationText("Text background color transparent")
                   : ScreenshotToolPaletteTranslationText("Text background color %1")
                         .arg(color.name());
    };
    textFillConfig.styleTooltip = [](SnowCanvasFillStyle style) {
        return style == SnowCanvasFillStyle::Border
                   ? ScreenshotToolPaletteTranslationText("No fill")
               : style == SnowCanvasFillStyle::CrossLine
                   ? ScreenshotToolPaletteTranslationText("Crosshatched text background")
               : style == SnowCanvasFillStyle::Line
                   ? ScreenshotToolPaletteTranslationText("Hatched text background")
                   : ScreenshotToolPaletteTranslationText("Solid text background");
    };
    if (auto reused = takeReusableEditor(kRoleTextFill, kSignatureTextFill, layout, controls)) {
        m_textFillEditor.reset(static_cast<ScreenshotToolPaletteFillEditor*>(reused.release()));
        // Solid sequence numbers disable this shared editor. Text always supports a background.
        m_textFillEditor->rootWidget()->setEnabled(true);
        m_textFillEditor->rebind(
            textFillConfig, [this](const QColor& color) { setTextFillColor(color); },
            [this](SnowCanvasFillStyle fillStyle) { setTextFillStyle(fillStyle); });
    } else {
        m_textFillEditor = std::make_unique<ScreenshotToolPaletteFillEditor>();
        m_textFillEditor->build(
            layout, controls, controls, textFillConfig, style.fill, style.fillStyle,
            [this](const QColor& color) { setTextFillColor(color); },
            [this](SnowCanvasFillStyle fillStyle) { setTextFillStyle(fillStyle); },
            editorServices(), metrics);
    }
    tagEditor(m_textFillEditor.get(), kRoleTextFill, kSignatureTextFill);
    registerEditor(m_textFillEditor.get());
    addToolbarSpacing(layout, kCornerRadiusLeadingSpacing, metrics);
    m_textCornerRadiusEditor = dynamic_cast<CornerRadiusEditorButton*>(
        takeReusableWidget(kRoleCornerRadius, kSignatureCornerRadius, layout, controls));
    if (m_textCornerRadiusEditor == nullptr) {
        m_textCornerRadiusEditor = createScreenshotToolPaletteCornerRadiusEditor(
            controls, nullptr, outlined_icons::RadiusSetting(), qRound(style.cornerRadii.topLeft),
            metrics);
        layout->addWidget(m_textCornerRadiusEditor);
    } else {
        m_textCornerRadiusEditor->setEnabled(true);
        configureScreenshotToolPaletteCornerRadiusEditor(m_textCornerRadiusEditor, metrics);
    }
    m_textCornerRadiusEditor->setObjectName(QString());
    m_textCornerRadiusEditor->setProperty("screenshotStyleEditorRoot", true);
    m_textCornerRadiusEditor->setProperty("screenshotStyleEditorRole", kRoleCornerRadius);
    m_textCornerRadiusEditor->setProperty("screenshotStyleEditorSignature", kSignatureCornerRadius);
    const auto radiusSlider =
        numericSlider(NumericProperty::TextRadius,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text background corner radius"),
                      0, 83, 1, [this](double value) { setTextCornerRadius(qRound(value)); });
    bindScreenshotToolPaletteNumericSlider(m_textCornerRadiusEditor, radiusSlider);
    QObject::connect(m_textCornerRadiusEditor, &adqt::widgets::AdButton::clicked,
                     controlCallbackContext(controls),
                     [this]() { setTextCornerRadius(defaultCornerRadius()); });

    registerTextEntries();
    updateTextStyleControls();
    return controls;
}

QWidget* ScreenshotToolPaletteStyleControls::buildSequenceNumberFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.serial_number");
    if (panel == nullptr) {
        return nullptr;
    }
    QWidget* controls =
        createRowWidget(panel, QStringLiteral("screenshotSerialNumberStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());

    ScreenshotToolPaletteColorEditorConfig sequenceNumberColorConfig;
    sequenceNumberColorConfig.accessibleName = QStringLiteral("Sequence number color");
    sequenceNumberColorConfig.presetValues = m_state.m_textStyle.colorValues();
    sequenceNumberColorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    sequenceNumberColorConfig.observePopup = true;
    sequenceNumberColorConfig.setRenderingStyle = [this](SnowCanvasStrokeRenderingStyle style) {
        setSequenceNumberStrokeRenderingStyle(style);
    };
    sequenceNumberColorConfig.presetTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Sequence number color %1").arg(color.name());
    };
    if (auto reused =
            takeReusableEditor(kRoleForegroundColor, kSignatureForegroundColor, layout, controls)) {
        m_sequenceNumberColorEditor.reset(
            static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        m_sequenceNumberColorEditor->rebind(
            sequenceNumberColorConfig,
            [this](const QColor& color) { setSequenceNumberColor(color); }, {});
    } else {
        m_sequenceNumberColorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        m_sequenceNumberColorEditor->build(
            layout, controls, controls, sequenceNumberColorConfig,
            m_state.m_sequenceNumberStyle.color,
            [this](const QColor& color) { setSequenceNumberColor(color); }, {}, editorServices(),
            metrics);
    }
    tagEditor(m_sequenceNumberColorEditor.get(), kRoleForegroundColor, kSignatureForegroundColor);
    registerEditor(m_sequenceNumberColorEditor.get());

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    ScreenshotToolPaletteRadioEditorConfig sequenceNumberTypeConfig;
    sequenceNumberTypeConfig.cycleWithAnnotationShortcut = true;
    sequenceNumberTypeConfig.objectName = QStringLiteral("screenshotSerialNumberTypeButtonGroup");
    sequenceNumberTypeConfig.options = {
        {static_cast<int>(SnowCanvasSerialNumberType::OutlinedCircle),
         ScreenshotToolPaletteTranslationText(
             QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Outlined circle")),
         custom_outlined_icons::SequenceNumberOutlinedCircle()},
        {static_cast<int>(SnowCanvasSerialNumberType::SolidCircle),
         ScreenshotToolPaletteTranslationText(
             QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Solid circle")),
         custom_outlined_icons::SequenceNumberSolidCircle()},
        {static_cast<int>(SnowCanvasSerialNumberType::OutlinedSquare),
         ScreenshotToolPaletteTranslationText(
             QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Outlined square")),
         custom_outlined_icons::SequenceNumberOutlinedSquare()},
        {static_cast<int>(SnowCanvasSerialNumberType::SolidSquare),
         ScreenshotToolPaletteTranslationText(
             QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Solid square")),
         custom_outlined_icons::SequenceNumberSolidSquare()},
        {static_cast<int>(SnowCanvasSerialNumberType::Circle),
         ScreenshotToolPaletteTranslationText(QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Circle")),
         custom_outlined_icons::SequenceNumberCircle()},
    };
    sequenceNumberTypeConfig.initialId = static_cast<int>(m_state.m_sequenceNumberStyle.type);
    m_sequenceNumberTypeControlsContainer =
        takeReusableWidget(kRoleSerialType, kSignatureSerialType, layout, controls);
    if (m_sequenceNumberTypeControlsContainer == nullptr) {
        const ScreenshotToolPaletteRadioEditor typeEditor =
            createScreenshotToolPaletteRadioEditor(controls, sequenceNumberTypeConfig, metrics);
        m_sequenceNumberTypeControlsContainer = typeEditor.container;
        m_sequenceNumberTypeButtonGroup = typeEditor.group;
        layout->addWidget(m_sequenceNumberTypeControlsContainer);
    } else {
        m_sequenceNumberTypeButtonGroup =
            m_sequenceNumberTypeControlsContainer->findChild<adqt::widgets::AdRadioButtonGroup*>();
    }
    m_sequenceNumberTypeControlsContainer->setObjectName(sequenceNumberTypeConfig.objectName);
    m_sequenceNumberTypeControlsContainer->setProperty("screenshotStyleEditorRoot", true);
    m_sequenceNumberTypeControlsContainer->setProperty("screenshotStyleEditorRole",
                                                       kRoleSerialType);
    m_sequenceNumberTypeControlsContainer->setProperty("screenshotStyleEditorSignature",
                                                       kSignatureSerialType);
    configureScreenshotToolPaletteTooltip(m_sequenceNumberTypeControlsContainer,
                                          ScreenshotToolPaletteTranslationText(QT_TRANSLATE_NOOP(
                                              "ScreenshotToolPalette", "Sequence number type")));
    QObject::connect(m_sequenceNumberTypeButtonGroup,
                     &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                     controlCallbackContext(controls), [this](int id) {
                         if (id >= static_cast<int>(SnowCanvasSerialNumberType::OutlinedCircle) &&
                             id <= static_cast<int>(SnowCanvasSerialNumberType::Circle)) {
                             setSequenceNumberType(static_cast<SnowCanvasSerialNumberType>(id));
                         }
                     });

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    ScreenshotToolPaletteRadioEditorConfig sequenceNumberNumericTypeConfig;
    sequenceNumberNumericTypeConfig.objectName =
        QStringLiteral("screenshotSerialNumberNumericTypeButtonGroup");
    sequenceNumberNumericTypeConfig.options = {
        {static_cast<int>(SnowCanvasSerialNumberNumericType::Arabic),
         ScreenshotToolPaletteTranslationText(
             QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Arabic numerals")),
         custom_outlined_icons::SequenceNumberNumericArabic()},
        {static_cast<int>(SnowCanvasSerialNumberNumericType::Roman),
         ScreenshotToolPaletteTranslationText(
             QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Roman numerals")),
         custom_outlined_icons::SequenceNumberNumericRoman()},
        {static_cast<int>(SnowCanvasSerialNumberNumericType::LowercaseLetters),
         ScreenshotToolPaletteTranslationText(
             QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Lowercase letters")),
         custom_outlined_icons::SequenceNumberNumericLowercaseLetters()},
        {static_cast<int>(SnowCanvasSerialNumberNumericType::UppercaseLetters),
         ScreenshotToolPaletteTranslationText(
             QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Uppercase letters")),
         custom_outlined_icons::SequenceNumberNumericUppercaseLetters()},
        {static_cast<int>(SnowCanvasSerialNumberNumericType::Chinese),
         ScreenshotToolPaletteTranslationText(
             QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Chinese numerals")),
         custom_outlined_icons::SequenceNumberNumericChinese()},
    };
    sequenceNumberNumericTypeConfig.initialId =
        static_cast<int>(m_state.m_sequenceNumberStyle.numericType);
    m_sequenceNumberNumericTypeControlsContainer =
        takeReusableWidget(kRoleSerialNumericType, kSignatureSerialNumericType, layout, controls);
    if (m_sequenceNumberNumericTypeControlsContainer == nullptr) {
        const ScreenshotToolPaletteRadioEditor typeEditor = createScreenshotToolPaletteRadioEditor(
            controls, sequenceNumberNumericTypeConfig, metrics);
        m_sequenceNumberNumericTypeControlsContainer = typeEditor.container;
        m_sequenceNumberNumericTypeButtonGroup = typeEditor.group;
        layout->addWidget(m_sequenceNumberNumericTypeControlsContainer);
    } else {
        m_sequenceNumberNumericTypeButtonGroup =
            m_sequenceNumberNumericTypeControlsContainer
                ->findChild<adqt::widgets::AdRadioButtonGroup*>();
    }
    m_sequenceNumberNumericTypeControlsContainer->setObjectName(
        sequenceNumberNumericTypeConfig.objectName);
    m_sequenceNumberNumericTypeControlsContainer->setProperty("screenshotStyleEditorRoot", true);
    m_sequenceNumberNumericTypeControlsContainer->setProperty("screenshotStyleEditorRole",
                                                              kRoleSerialNumericType);
    m_sequenceNumberNumericTypeControlsContainer->setProperty("screenshotStyleEditorSignature",
                                                              kSignatureSerialNumericType);
    configureScreenshotToolPaletteTooltip(
        m_sequenceNumberNumericTypeControlsContainer,
        ScreenshotToolPaletteTranslationText(
            QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number numeric type")));
    QObject::connect(m_sequenceNumberNumericTypeButtonGroup,
                     &adqt::widgets::AdRadioButtonGroup::checkedIdChanged,
                     controlCallbackContext(controls), [this](int id) {
                         if (id >= static_cast<int>(SnowCanvasSerialNumberNumericType::Arabic) &&
                             id <= static_cast<int>(SnowCanvasSerialNumberNumericType::Chinese)) {
                             setSequenceNumberNumericType(
                                 static_cast<SnowCanvasSerialNumberNumericType>(id));
                         }
                     });

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    m_sequenceNumberEditor = qobject_cast<adqt::widgets::AdLineEdit*>(
        takeReusableWidget(kRoleSerialValue, kSignatureSerialValue, layout, controls));
    if (m_sequenceNumberEditor == nullptr) {
        m_sequenceNumberEditor = new adqt::widgets::AdLineEdit(controls);
        m_sequenceNumberEditor->setValidator(new QRegularExpressionValidator(
            QRegularExpression(QStringLiteral("[0-9]*")), m_sequenceNumberEditor));
        layout->addWidget(m_sequenceNumberEditor);
    }
    configureScreenshotToolPaletteTooltip(
        m_sequenceNumberEditor,
        ScreenshotToolPaletteTranslationText("Sequence number (scroll to adjust)"));
    setScreenshotToolPaletteAccessibleNameSource(m_sequenceNumberEditor,
                                                 "Sequence number (scroll to adjust)");
    m_sequenceNumberEditor->setAccessibleName(
        QCoreApplication::translate("ScreenshotToolPalette", "Sequence number (scroll to adjust)"));
    setScreenshotToolPalettePlaceholderSource(m_sequenceNumberEditor, "Mixed");
    m_sequenceNumberEditor->setPlaceholderText(
        QCoreApplication::translate("ScreenshotToolPalette", "Mixed"));
    m_sequenceNumberEditor->setControlSize(adqt::widgets::AdLineEdit::ControlSize::Small);
    m_sequenceNumberEditor->setFocusPolicy(Qt::ClickFocus);
    m_sequenceNumberEditor->setVariant(adqt::widgets::AdLineEdit::Variant::Underlined);
    m_sequenceNumberEditor->setPrefixIconRef(outlined_icons::Number());
    m_sequenceNumberEditor->setFixedSize(
        qMax(1, qRound(kSequenceNumberInputWidth * metrics.physicalScale)),
        qMax(1, qRound(metrics.buttonSize * metrics.physicalScale)));
    stampScreenshotToolbarReferenceWidth(m_sequenceNumberEditor, kSequenceNumberInputWidth);
    QObject::connect(m_sequenceNumberEditor, &QLineEdit::editingFinished,
                     controlCallbackContext(controls), [this]() {
                         if (m_sequenceNumberEditor == nullptr) {
                             return;
                         }
                         bool valid = false;
                         const qint64 number = m_sequenceNumberEditor->text().toLongLong(&valid);
                         if (valid && number >= 0) {
                             setSequenceNumber(number);
                         }
                         updateSequenceNumberStyleControls(SequenceNumberValueRefresh);
                     });
    m_sequenceNumberEditor->setProperty("screenshotStyleEditorRoot", true);
    m_sequenceNumberEditor->setProperty("screenshotStyleEditorRole", kRoleSerialValue);
    m_sequenceNumberEditor->setProperty("screenshotStyleEditorSignature", kSignatureSerialValue);
    addToolbarSpacing(layout, kSequenceNumberTrailingSpacing, metrics);

    ScreenshotToolPaletteFontEditorConfig sequenceNumberFontConfig;
    sequenceNumberFontConfig.accessibleName = QStringLiteral("Sequence number font family");
    sequenceNumberFontConfig.slider =
        numericSlider(NumericProperty::SequenceFontSize,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Sequence number font size"),
                      snow_canvas_style_limits::minimumFontSize, kFontSizeSliderMaximum);
    sequenceNumberFontConfig.sizeValues = m_state.m_textStyle.fontSizeValues();
    sequenceNumberFontConfig.observePopup = true;
    sequenceNumberFontConfig.presetTooltip = [](int, double value) {
        return ScreenshotToolPaletteTranslationText("Sequence number font size %1px")
            .arg(value, 0, 'g', 3);
    };
    if (auto reused = takeReusableEditor(kRoleTextFont, kSignatureTextFont, layout, controls)) {
        m_sequenceNumberFontEditor.reset(
            static_cast<ScreenshotToolPaletteFontEditor*>(reused.release()));
        m_sequenceNumberFontEditor->rebind(
            sequenceNumberFontConfig, [this]() { cycleSequenceNumberFontSize(); },
            [this](double value) { setSequenceNumberFontSize(value); },
            [this](const QString& value) { setSequenceNumberFontFamily(value); });
    } else {
        m_sequenceNumberFontEditor = std::make_unique<ScreenshotToolPaletteFontEditor>();
        m_sequenceNumberFontEditor->build(
            layout, controls, controls, sequenceNumberFontConfig,
            m_state.m_sequenceNumberStyle.fontSize, m_state.m_sequenceNumberStyle.fontFamily,
            [this]() { cycleSequenceNumberFontSize(); },
            [this](double value) { setSequenceNumberFontSize(value); },
            [this](const QString& value) { setSequenceNumberFontFamily(value); }, editorServices(),
            metrics);
    }
    tagEditor(m_sequenceNumberFontEditor.get(), kRoleTextFont, kSignatureTextFont);
    registerEditor(m_sequenceNumberFontEditor.get());

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }
    ScreenshotToolPaletteFillEditorConfig sequenceNumberFillConfig;
    sequenceNumberFillConfig.accessibleName = QStringLiteral("Sequence number background color");
    sequenceNumberFillConfig.popupObjectName = QStringLiteral("screenshotSerialNumberFillOptions");
    sequenceNumberFillConfig.presetRowObjectName =
        QStringLiteral("screenshotSerialNumberFillColorPresets");
    sequenceNumberFillConfig.colorValues = m_state.m_textStyle.fillColorValues();
    sequenceNumberFillConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Fill;
    sequenceNumberFillConfig.observePopup = true;
    sequenceNumberFillConfig.colorTooltip = [](const QColor& color) {
        return color.alpha() == 0
                   ? ScreenshotToolPaletteTranslationText(
                         "Sequence number background color transparent")
                   : ScreenshotToolPaletteTranslationText("Sequence number background color %1")
                         .arg(color.name());
    };
    sequenceNumberFillConfig.styleTooltip = [](SnowCanvasFillStyle style) {
        return style == SnowCanvasFillStyle::Border
                   ? ScreenshotToolPaletteTranslationText("No fill")
               : style == SnowCanvasFillStyle::CrossLine
                   ? ScreenshotToolPaletteTranslationText("Crosshatched sequence number background")
               : style == SnowCanvasFillStyle::Line
                   ? ScreenshotToolPaletteTranslationText("Hatched sequence number background")
                   : ScreenshotToolPaletteTranslationText("Solid sequence number background");
    };
    if (auto reused = takeReusableEditor(kRoleTextFill, kSignatureTextFill, layout, controls)) {
        m_sequenceNumberFillEditor.reset(
            static_cast<ScreenshotToolPaletteFillEditor*>(reused.release()));
        m_sequenceNumberFillEditor->rebind(
            sequenceNumberFillConfig,
            [this](const QColor& color) { setSequenceNumberFillColor(color); },
            [this](SnowCanvasFillStyle fillStyle) { setSequenceNumberFillStyle(fillStyle); });
    } else {
        m_sequenceNumberFillEditor = std::make_unique<ScreenshotToolPaletteFillEditor>();
        m_sequenceNumberFillEditor->build(
            layout, controls, controls, sequenceNumberFillConfig,
            m_state.m_sequenceNumberStyle.fill, m_state.m_sequenceNumberStyle.fillStyle,
            [this](const QColor& color) { setSequenceNumberFillColor(color); },
            [this](SnowCanvasFillStyle fillStyle) { setSequenceNumberFillStyle(fillStyle); },
            editorServices(), metrics);
    }
    tagEditor(m_sequenceNumberFillEditor.get(), kRoleTextFill, kSignatureTextFill);
    registerEditor(m_sequenceNumberFillEditor.get());

    registerSequenceNumberEntries();
    updateSequenceNumberStyleControls();
    return controls;
}

void ScreenshotToolPaletteStyleControls::buildWatermarkTextPopover(QWidget* controls) {
    auto* popup = new adqt::widgets::AdPopover(m_watermarkTextEdit);
    popup->setObjectName(QStringLiteral("screenshotWatermarkTextPopover"));
    popup->setSourceWidget(m_watermarkTextEdit);
    popup->setTriggers(adqt::widgets::AdPopover::Trigger::Click);
    popup->setPlacement(adqt::widgets::AdPopover::Placement::BottomLeft);
    popup->setPopupLayerMode(adqt::widgets::AdPopover::PopupLayerMode::QtTool);
    popup->setArrowVisible(false);

    m_watermarkTextPopover = popup;
    new WatermarkTextPopupFocus(popup);
    const QPointer<QObject> context = controlCallbackContext(controls);
    popup->setContentFactory([this, context]() -> QWidget* {
        return context ? createWatermarkTextPopoverContent(context) : nullptr;
    });
    QObject::connect(popup, &adqt::widgets::AdPopover::popupOpening, context, [this, popup]() {
        m_watermarkTextDraft.reset();
        const QString text = snowCanvasNormalizeWatermarkLineBreaks(m_state.m_watermarkConfig.text);
        if (popup->contentWidget() && m_watermarkTextEditor) {
            loadWatermarkTextEditor(m_watermarkTextEditor, text);
        }
        m_watermarkTextDraft = WatermarkTextDraft{snowCanvasNormalizeWatermarkText(text), text};
        beginTextStylePopupInteraction(popup);
    });
    QObject::connect(popup, &adqt::widgets::AdPopover::visibleChanged, context,
                     [this, popup, context](bool visible) {
                         if (!visible) {
                             finishWatermarkTextDraft(true);
                             if (context) {
                                 endTextStylePopupInteraction(popup);
                             }
                         }
                     });
}

QWidget* ScreenshotToolPaletteStyleControls::createWatermarkTextPopoverContent(QObject* context) {
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* editor = new adqt::widgets::AdTextEdit(content);
    editor->setObjectName(QStringLiteral("screenshotWatermarkMultilineTextEdit"));
    editor->setMinimumVisibleRows(3);
    editor->setFixedWidth(kWatermarkEditorWidth);
    const QString label = watermarkTemplateText("Watermark text");
    editor->setAccessibleName(label);
    editor->setPlaceholderText(label);
    const QString text =
        m_watermarkTextDraft
            ? m_watermarkTextDraft->text
            : snowCanvasNormalizeWatermarkLineBreaks(m_state.m_watermarkConfig.text);
    loadWatermarkTextEditor(editor, text);
    layout->addWidget(editor);

    m_watermarkTextEditor = editor;
    QObject::connect(
        editor->document(), &QTextDocument::contentsChanged, context, [this, editor]() {
            if (!m_watermarkTextDraft || m_watermarkTextEditor != editor) {
                return;
            }
            QString text = snowCanvasNormalizeWatermarkLineBreaks(editor->document()->toRawText());
            if (m_watermarkTextDraft->text == text) {
                return;
            }
            m_watermarkTextDraft->text = std::move(text);
            m_watermarkTextDraft->previewed = true;
            updateWatermarkTextSummary();
            refreshWatermarkTextPreview();
        });
    return content;
}

void ScreenshotToolPaletteStyleControls::refreshWatermarkTextPreview() {
    if (!m_watermarkTextDraft || !m_watermarkTextDraft->previewed ||
        !m_callbacks.watermarkPreviewChanged) {
        return;
    }
    auto preview = m_state.m_watermarkConfig;
    preview.text = m_watermarkTextDraft->text;
    m_callbacks.watermarkPreviewChanged(preview);
}

void ScreenshotToolPaletteStyleControls::updateWatermarkTextSummary() {
    if (m_watermarkTextEdit == nullptr) {
        return;
    }
    const QString summary = encodeWatermarkToolbarText(
        m_watermarkTextDraft ? m_watermarkTextDraft->text : m_state.m_watermarkConfig.text);
    const QSignalBlocker blocker(m_watermarkTextEdit);
    m_watermarkTextEdit->setText(summary);
    m_watermarkTextEdit->setCursorPosition(0);
    m_watermarkTextEdit->setToolTip(
        watermarkFieldTooltip(watermarkTemplateText("Watermark text"), summary));
}

void ScreenshotToolPaletteStyleControls::finishWatermarkTextDraft(bool commit) {
    const auto draft = std::exchange(m_watermarkTextDraft, std::nullopt);
    if (!draft) {
        return;
    }
    const QString text = snowCanvasNormalizeWatermarkText(draft->text);
    auto& config = m_state.m_watermarkConfig;
    if (commit && text != draft->openingText && text != config.text) {
        const QString previous = std::exchange(config.text, text);
        updateWatermarkTextSummary();
        const QPointer<adqt::widgets::AdLineEdit> trigger(m_watermarkTextEdit);
        const auto apply = m_callbacks.watermarkConfigChanged;
        if (!apply || apply(SnowCanvasWatermarkEdit{config, SnowCanvasWatermarkText, true}) ||
            !trigger) {
            return;
        }
        config.text = previous;
    }
    updateWatermarkTextSummary();
    if (draft->previewed && m_callbacks.watermarkPreviewChanged) {
        m_callbacks.watermarkPreviewChanged(config);
    }
}

void ScreenshotToolPaletteStyleControls::closeWatermarkTextEditor(bool commit) {
    const auto popup = m_watermarkTextPopover;
    if (!commit) {
        finishWatermarkTextDraft(false);
    }
    if (popup) {
        popup->hide();
    }
}

QWidget* ScreenshotToolPaletteStyleControls::buildWatermarkFamily(
    QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    SNOW_SHOT_TOOLBAR_PERF_SCOPE("palette.create_style_family.watermark");
    if (panel == nullptr) {
        return nullptr;
    }
    QWidget* controls =
        createRowWidget(panel, QStringLiteral("screenshotWatermarkStyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    const SnowCanvasWatermarkConfig& config = m_state.m_watermarkConfig;

    ScreenshotToolPaletteColorEditorConfig watermarkColorConfig;
    watermarkColorConfig.accessibleName = QStringLiteral("Watermark color");
    watermarkColorConfig.pickerObjectName = QStringLiteral("screenshotWatermarkColorPicker");
    watermarkColorConfig.triggerObjectName = QStringLiteral("screenshotWatermarkColorTrigger");
    watermarkColorConfig.presetValues = m_state.m_textStyle.colorValues();
    watermarkColorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    watermarkColorConfig.observePopup = true;
    watermarkColorConfig.presetTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Watermark color %1").arg(color.name());
    };
    const auto previewWatermarkColor = [this](const QColor& color) {
        if (m_state.m_watermarkConfig.color == color && !m_watermarkColorPreviewPending) {
            return;
        }
        m_watermarkColorPreviewPending = true;
        if (m_callbacks.watermarkPreviewChanged) {
            auto preview = m_state.m_watermarkConfig;
            preview.color = color;
            m_callbacks.watermarkPreviewChanged(preview);
        }
    };
    if (auto reused =
            takeReusableEditor(kRoleForegroundColor, kSignatureForegroundColor, layout, controls)) {
        m_watermarkColorEditor.reset(
            static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        m_watermarkColorEditor->rebind(
            watermarkColorConfig, [this](const QColor& color) { setWatermarkColor(color); },
            previewWatermarkColor);
    } else {
        m_watermarkColorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        m_watermarkColorEditor->build(
            layout, controls, controls, watermarkColorConfig, config.color,
            [this](const QColor& color) { setWatermarkColor(color); }, previewWatermarkColor,
            editorServices(), metrics);
    }
    tagEditor(m_watermarkColorEditor.get(), kRoleForegroundColor, kSignatureForegroundColor);
    registerEditor(m_watermarkColorEditor.get());

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    m_watermarkTextEdit = new adqt::widgets::AdLineEdit(controls);
    layout->addWidget(m_watermarkTextEdit);
    m_watermarkTextEdit->setReadOnly(true);
    m_watermarkTextEdit->setMaxLength(std::numeric_limits<int>::max());
    m_watermarkTextEdit->setFocusPolicy(Qt::ClickFocus);
    m_watermarkTextEdit->setObjectName(QStringLiteral("screenshotWatermarkTextEdit"));
    m_watermarkTextEdit->setProperty("screenshotStyleEditorRoot", true);
    m_watermarkTextEdit->setProperty("screenshotStyleEditorRole", kRoleWatermarkText);
    m_watermarkTextEdit->setProperty("screenshotStyleEditorSignature", kSignatureWatermarkText);
    setScreenshotToolPalettePlaceholderSource(m_watermarkTextEdit, "Watermark text");
    setScreenshotToolPaletteAccessibleNameSource(m_watermarkTextEdit, "Watermark text");
    const QString watermarkTextLabel =
        QCoreApplication::translate("ScreenshotToolPalette", "Watermark text");
    m_watermarkTextEdit->setPlaceholderText(watermarkTextLabel);
    m_watermarkTextEdit->setAccessibleName(watermarkTextLabel);
    m_watermarkTextEdit->setControlSize(adqt::widgets::AdLineEdit::ControlSize::Small);
    m_watermarkTextEdit->setVariant(adqt::widgets::AdLineEdit::Variant::Borderless);
    m_watermarkTextEdit->setFixedSize(
        qMax(1, qRound(static_cast<qreal>(kWatermarkTextWidth) * metrics.physicalScale)),
        qMax(1, qRound(metrics.buttonSize * metrics.physicalScale)));
    stampScreenshotToolbarReferenceWidth(m_watermarkTextEdit, kWatermarkTextWidth);
    buildWatermarkTextPopover(controls);

    ScreenshotToolPaletteFontEditorConfig watermarkFontConfig;
    watermarkFontConfig.accessibleName = QStringLiteral("Watermark font family");
    watermarkFontConfig.slider =
        numericSlider(NumericProperty::WatermarkFontSize,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark font size"),
                      kMinWatermarkFontSize, kFontSizeSliderMaximum);
    watermarkFontConfig.summaryObjectName =
        QStringLiteral("screenshotWatermarkFontSizeSummaryButton");
    watermarkFontConfig.sizeValues = style_presets::watermarkFontSizes();
    watermarkFontConfig.observePopup = true;
    watermarkFontConfig.presetTooltip = [](int index, double value) {
        return style_presets::sizePresetTooltip("Watermark font size %1 (%2px)", index, value);
    };
    if (auto reused =
            takeReusableEditor(kRoleWatermarkFont, kSignatureWatermarkFont, layout, controls)) {
        m_watermarkFontEditor.reset(
            static_cast<ScreenshotToolPaletteFontEditor*>(reused.release()));
        m_watermarkFontEditor->rebind(
            watermarkFontConfig, [this]() { cycleWatermarkFontSize(); },
            [this](double value) { setWatermarkFontSize(value); },
            [this](const QString& value) { setWatermarkFontFamily(value); });
    } else {
        m_watermarkFontEditor = std::make_unique<ScreenshotToolPaletteFontEditor>();
        m_watermarkFontEditor->build(
            layout, controls, controls, watermarkFontConfig, config.fontSize, config.fontFamily,
            [this]() { cycleWatermarkFontSize(); },
            [this](double value) { setWatermarkFontSize(value); },
            [this](const QString& value) { setWatermarkFontFamily(value); }, editorServices(),
            metrics);
    }
    registerEditor(m_watermarkFontEditor.get());
    tagEditor(m_watermarkFontEditor.get(), kRoleWatermarkFont, kSignatureWatermarkFont);

    const auto commitEmphasis = [this](quint32 property, bool enabled) {
        const bool bold = property == SnowCanvasTextStyleMixedBold;
        commitWatermarkField(bold ? SnowCanvasWatermarkBold : SnowCanvasWatermarkItalic,
                             [bold, enabled](SnowCanvasWatermarkConfig& value) {
                                 return std::exchange(bold ? value.bold : value.italic, enabled) !=
                                        enabled;
                             });
    };
    if (auto reused =
            takeReusableEditor(kRoleTextEmphasis, kSignatureTextEmphasis, layout, controls)) {
        m_watermarkEmphasisEditor.reset(
            static_cast<ScreenshotToolPaletteTextEmphasisEditor*>(reused.release()));
        m_watermarkEmphasisEditor->rebind(commitEmphasis);
    } else {
        m_watermarkEmphasisEditor = std::make_unique<ScreenshotToolPaletteTextEmphasisEditor>();
        m_watermarkEmphasisEditor->build(layout, controls, controls, commitEmphasis, metrics);
    }
    tagEditor(m_watermarkEmphasisEditor.get(), kRoleTextEmphasis, kSignatureTextEmphasis);
    registerEditor(m_watermarkEmphasisEditor.get());

    const auto alignmentConfig = textAlignmentEditorConfig();
    const auto commitAlignment = [this](int alignment) {
        const auto align = static_cast<SnowCanvasTextHorizontalAlign>(alignment);
        commitWatermarkField(SnowCanvasWatermarkHorizontalAlign,
                             [align](SnowCanvasWatermarkConfig& value) {
                                 return std::exchange(value.horizontalAlign, align) != align;
                             });
    };
    if (auto reused =
            takeReusableEditor(kRoleTextAlignment, kSignatureTextAlignment, layout, controls)) {
        m_watermarkAlignmentEditor.reset(
            static_cast<ScreenshotToolPaletteIconOptionEditor*>(reused.release()));
        m_watermarkAlignmentEditor->rebind(alignmentConfig, commitAlignment);
    } else {
        m_watermarkAlignmentEditor = std::make_unique<ScreenshotToolPaletteIconOptionEditor>();
        m_watermarkAlignmentEditor->build(layout, controls, controls, alignmentConfig,
                                          static_cast<int>(config.horizontalAlign), commitAlignment,
                                          editorServices(), metrics);
    }
    tagEditor(m_watermarkAlignmentEditor.get(), kRoleTextAlignment, kSignatureTextAlignment);
    registerEditor(m_watermarkAlignmentEditor.get());

    m_watermarkTemplateSelect = dynamic_cast<adqt::widgets::AdSelect*>(
        takeReusableWidget(kRoleWatermarkTemplate, kSignatureWatermarkTemplate, layout, controls));
    if (m_watermarkTemplateSelect == nullptr) {
        m_watermarkTemplateSelect = new adqt::widgets::AdSelect(controls);
        m_watermarkTemplateSelect->setSelectionTooltipEnabled(false);
        m_watermarkTemplateCallbackContext = controlCallbackContext(m_watermarkTemplateSelect);
        layout->addWidget(m_watermarkTemplateSelect);
        m_watermarkTemplateSelect->setMode(adqt::widgets::AdSelect::Mode::Single);
        m_watermarkTemplateSelect->setSearchEnabled(true);
        m_watermarkTemplateSelect->setSearchPolicy(adqt::widgets::AdSelect::SearchPolicy::External);
        m_watermarkTemplateSelect->setAutoClearSearchValue(false);
        m_watermarkTemplateSelect->setPopupLayerMode(
            adqt::widgets::AdSelect::PopupLayerMode::QtTool);
        m_watermarkTemplateSelect->setPopupMatchSelectWidth(true);

        m_watermarkTemplateEmptyLabel = new QLabel(m_watermarkTemplateSelect);
        m_watermarkTemplateEmptyLabel->setObjectName(
            QStringLiteral("screenshotWatermarkTemplateEmptyLabel"));
        m_watermarkTemplateEmptyLabel->setAlignment(Qt::AlignCenter);
        m_watermarkTemplateEmptyLabel->setContentsMargins(12, 8, 12, 8);
        m_watermarkTemplateSelect->setNotFoundContentWidget(m_watermarkTemplateEmptyLabel);

        m_watermarkTemplateSelect->setPopupExtraContentFactory(
            [this, context = m_watermarkTemplateCallbackContext](QWidget* parent) -> QWidget* {
                if (context == nullptr) {
                    return nullptr;
                }
                auto* addButton = new adqt::widgets::AdButton(parent);
                addButton->setObjectName(QStringLiteral("screenshotWatermarkTemplateAddButton"));
                addButton->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
                addButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
                addButton->setIconRef(outlined_icons::Plus());
                addButton->setIconPosition(adqt::widgets::AdButton::IconPosition::Leading);
                addButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
                addButton->setText(watermarkTemplateText("Add"));
                addButton->setToolTip(watermarkTemplateText("Add template"));
                addButton->setAccessibleName(watermarkTemplateText("Add template"));
                m_watermarkTemplateAddButton = addButton;
                QObject::connect(addButton, &QAbstractButton::clicked, context, [this]() {
                    if (m_watermarkTemplateSelect != nullptr) {
                        m_watermarkTemplateSelect->hidePopup();
                    }
                    openCreateWatermarkTemplateModal();
                });
                QObject::connect(addButton, &QObject::destroyed, context, [this, addButton]() {
                    if (m_watermarkTemplateAddButton == addButton) {
                        m_watermarkTemplateAddButton = nullptr;
                    }
                });
                return addButton;
            });

    } else {
        m_watermarkTemplateEmptyLabel = m_watermarkTemplateSelect->findChild<QLabel*>(
            QStringLiteral("screenshotWatermarkTemplateEmptyLabel"));
    }
    m_watermarkTemplateSelect->setObjectName(QStringLiteral("screenshotWatermarkTemplateSelect"));
    m_watermarkTemplateSelect->setProperty("screenshotStyleEditorRoot", true);
    m_watermarkTemplateSelect->setProperty("screenshotStyleEditorRole", kRoleWatermarkTemplate);
    m_watermarkTemplateSelect->setProperty("screenshotStyleEditorSignature",
                                           kSignatureWatermarkTemplate);
    m_watermarkTemplateSelect->setFocusPolicy(Qt::ClickFocus);
    m_watermarkTemplateSelect->setControlSize(adqt::widgets::AdSelect::ControlSize::Small);
    m_watermarkTemplateSelect->setVariant(adqt::widgets::AdSelect::Variant::Borderless);
    m_watermarkTemplateSelect->setFixedWidth(qMax(
        1, qRound(static_cast<qreal>(kScreenshotToolPaletteSelectWidth) * metrics.physicalScale)));
    auto selectTokens = m_watermarkTemplateSelect->componentTokens();
    selectTokens.metrics.controlHeight = metrics.buttonSize;
    m_watermarkTemplateSelect->setComponentTokens(selectTokens);
    stampScreenshotToolbarReferenceWidth(m_watermarkTemplateSelect,
                                         kScreenshotToolPaletteSelectWidth);
    setScreenshotToolPalettePlaceholderSource(m_watermarkTemplateSelect, "Template");
    setScreenshotToolPaletteAccessibleNameSource(m_watermarkTemplateSelect, "Template");
    QObject::connect(
        m_watermarkTemplateSelect, &adqt::widgets::AdSelect::popupOpening,
        m_watermarkTemplateCallbackContext, [this, context = m_watermarkTemplateCallbackContext]() {
            if (m_watermarkTemplateSelect == nullptr) {
                return;
            }
            QListView* view = m_watermarkTemplateSelect->view();
            m_watermarkTemplateView = view;
            if (view != nullptr && dynamic_cast<WatermarkTemplateOptionActionDelegate*>(
                                       view->itemDelegate()) == nullptr) {
                auto* delegate = new WatermarkTemplateOptionActionDelegate(
                    m_watermarkTemplateSelect, view, view->itemDelegate(),
                    [this, context](const QString& key) {
                        if (context == nullptr) {
                            return;
                        }
                        if (m_watermarkTemplateSelect != nullptr) {
                            m_watermarkTemplateSelect->hidePopup();
                        }
                        openDeleteWatermarkTemplateModal(key);
                    });
                m_watermarkTemplateSelect->setItemDelegate(delegate);
            }
            refreshWatermarkTemplateOptions();
        });
    QObject::connect(m_watermarkTemplateSelect, &adqt::widgets::AdSelect::selected,
                     m_watermarkTemplateCallbackContext,
                     [this](const QVariant& selected, const QString&) {
                         const int index = watermarkTemplateIndex(selected.toString());
                         if (index < 0 || index >= m_watermarkTemplates.size() ||
                             m_watermarkTemplateSelect == nullptr) {
                             return;
                         }
                         const QString templateValue = m_watermarkTemplates.at(index).value;
                         syncWatermarkTemplateEditorValue(templateValue);
                         setWatermarkTemplateValue(templateValue);
                     });
    if (auto* editor = m_watermarkTemplateSelect->lineEdit()) {
        editor->setMaxLength(std::numeric_limits<int>::max());
        m_watermarkTemplateEditCursor.reset();
        // AdSelect may open its popup and select all before our textEdited handler runs.
        QObject::connect(m_watermarkTemplateSelect, &adqt::widgets::AdSelect::searchTextChanged,
                         m_watermarkTemplateCallbackContext, [this, editor]() {
                             m_watermarkTemplateEditCursor = editor->cursorPosition();
                         });
        QObject::connect(
            editor, &QLineEdit::textEdited, m_watermarkTemplateCallbackContext,
            [this, editor](const QString& summary) {
                const QString value = decodeWatermarkToolbarText(summary);
                int cursor = m_watermarkTemplateEditCursor.value_or(editor->cursorPosition());
                m_watermarkTemplateEditCursor.reset();
                syncWatermarkTemplateEditorValue(value);
                const QString displayed = editor->text();
                if (displayed != summary) {
                    // A multiline paste can expand the text before the caret.
                    const QString prefix = decodeWatermarkToolbarText(summary.left(cursor));
                    cursor = static_cast<int>(
                        std::min(encodeWatermarkToolbarText(prefix).size(), displayed.size()));
                }
                editor->setCursorPosition(cursor);
                setWatermarkTemplateValue(value);
            });
    }
    QObject::connect(m_watermarkTemplateSelect, &adqt::widgets::AdSelect::popupVisibleChanged,
                     m_watermarkTemplateCallbackContext, [this](bool visible) {
                         if (!visible) {
                             syncWatermarkTemplateEditorValue(
                                 m_state.m_watermarkConfig.templateValue);
                         }
                     });
    refreshWatermarkTemplateOptions();
    retranslateWatermarkTemplateUi();

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    m_watermarkAngleEditor = dynamic_cast<IconNumericValuePreviewButton*>(
        takeReusableWidget(kRoleAngle, kSignatureAngle, layout, controls));
    if (m_watermarkAngleEditor == nullptr) {
        m_watermarkAngleEditor = createScreenshotToolPaletteIconNumericValueButton(
            controls, nullptr, custom_outlined_icons::Angle(),
            qBound(-90, qRound(config.angle), 90), QStringLiteral("-90"), metrics);
        layout->addWidget(m_watermarkAngleEditor);
    }
    m_watermarkAngleEditor->setObjectName(QStringLiteral("screenshotWatermarkAngleEditor"));
    m_watermarkAngleEditor->setProperty("screenshotStyleEditorRoot", true);
    m_watermarkAngleEditor->setProperty("screenshotStyleEditorRole", kRoleAngle);
    m_watermarkAngleEditor->setProperty("screenshotStyleEditorSignature", kSignatureAngle);
    bindScreenshotToolPaletteNumericSlider(
        m_watermarkAngleEditor,
        numericSlider(NumericProperty::WatermarkAngle,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark angle"), -90, 90, 1,
                      [this](double value) { setWatermarkAngle(value); }));
    QObject::connect(m_watermarkAngleEditor, &adqt::widgets::AdButton::clicked,
                     controlCallbackContext(controls), [this]() { setWatermarkAngle(30.0); });

    m_watermarkGapEditor = dynamic_cast<IconNumericValuePreviewButton*>(
        takeReusableWidget(kRoleGap, kSignatureGap, layout, controls));
    if (m_watermarkGapEditor == nullptr) {
        m_watermarkGapEditor = createScreenshotToolPaletteIconNumericValueButton(
            controls, nullptr, custom_outlined_icons::WatermarkGap(),
            qBound(10, qRound(config.gap), 200), QStringLiteral("200"), metrics);
        layout->addWidget(m_watermarkGapEditor);
    }
    m_watermarkGapEditor->setObjectName(QStringLiteral("screenshotWatermarkGapEditor"));
    m_watermarkGapEditor->setProperty("screenshotStyleEditorRoot", true);
    m_watermarkGapEditor->setProperty("screenshotStyleEditorRole", kRoleGap);
    m_watermarkGapEditor->setProperty("screenshotStyleEditorSignature", kSignatureGap);
    bindScreenshotToolPaletteNumericSlider(
        m_watermarkGapEditor,
        numericSlider(NumericProperty::WatermarkSpacing,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Watermark spacing"), 10, 200, 1,
                      [this](double value) { setWatermarkGap(value); }));
    QObject::connect(m_watermarkGapEditor, &adqt::widgets::AdButton::clicked,
                     controlCallbackContext(controls), [this]() { setWatermarkGap(56.0); });

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    ScreenshotToolPaletteSliderEditorConfig opacityConfig;
    opacityConfig.iconObjectName = QStringLiteral("screenshotWatermarkOpacityIcon");
    opacityConfig.sliderObjectName = QStringLiteral("screenshotWatermarkOpacitySlider");
    opacityConfig.accessibleName = QStringLiteral("Opacity");
    opacityConfig.sliderTooltip = QStringLiteral("Adjust opacity");
    opacityConfig.iconRef = custom_outlined_icons::Opacity();
    opacityConfig.initialValue = qRound(std::clamp(config.opacity, 0.0, 1.0) * 100.0);
    opacityConfig.baseIconSize = metrics.iconSize;
    opacityConfig.baseSliderWidth = kOpacitySliderWidth;
    QWidget* opacityRoot = takeReusableWidget(kRoleOpacity, kSignatureOpacity, layout, controls);
    if (opacityRoot == nullptr) {
        opacityRoot = createRawEditorRoot(layout, controls, kRoleOpacity, kSignatureOpacity);
        m_watermarkOpacityEditor = createScreenshotToolPaletteSliderEditor(
            static_cast<QBoxLayout*>(opacityRoot->layout()), opacityRoot, opacityConfig, metrics);
        finalizeRawEditorRoot(opacityRoot);
    } else {
        const QList<QLabel*> labels = opacityRoot->findChildren<QLabel*>();
        const QList<adqt::widgets::AdSlider*> sliders =
            opacityRoot->findChildren<adqt::widgets::AdSlider*>();
        m_watermarkOpacityEditor.icon = labels.isEmpty() ? nullptr : labels.constFirst();
        m_watermarkOpacityEditor.slider = sliders.isEmpty() ? nullptr : sliders.constFirst();
        m_watermarkOpacityEditor.iconRef = opacityConfig.iconRef;
        m_watermarkOpacityEditor.baseIconSize = opacityConfig.baseIconSize;
        m_watermarkOpacityEditor.baseSliderWidth = opacityConfig.baseSliderWidth;
        m_watermarkOpacityEditor.icon->setObjectName(opacityConfig.iconObjectName);
        m_watermarkOpacityEditor.slider->setObjectName(opacityConfig.sliderObjectName);
        m_watermarkOpacityEditor.slider->setAccessibleName(opacityConfig.accessibleName);
        m_watermarkOpacityEditor.slider->setToolTip(opacityConfig.sliderTooltip);
        configureScreenshotToolPaletteSliderEditor(m_watermarkOpacityEditor, metrics);
    }
    QObject::disconnect(m_watermarkOpacityEditor.slider, nullptr,
                        controlCallbackContext(opacityRoot), nullptr);
    QObject::connect(m_watermarkOpacityEditor.slider, &adqt::widgets::AdSlider::valueChanged,
                     controlCallbackContext(opacityRoot),
                     [this](double value) { setWatermarkOpacity(value / 100.0); });
    refreshWatermarkOpacityMetrics(metrics);

    registerWatermarkEntries();
    updateWatermarkControls();
    return controls;
}

QWidget* ScreenshotToolPaletteStyleControls::buildEraserFamily(
    int tool, QWidget* panel, const ScreenshotToolPaletteStyleFamilyHost& host,
    const std::function<void(double)>& setWidth, const std::function<void()>& cycleWidth,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    using Tool = ScreenshotToolPalette::Tool;
    if (panel == nullptr)
        return nullptr;
    const bool brush = static_cast<Tool>(tool) == Tool::BrushEraser;
    QWidget* controls = createRowWidget(panel,
                                        brush ? QStringLiteral("screenshotBrushEraserStyleControls")
                                              : QStringLiteral("screenshotEraserStyleControls"),
                                        host);
    auto* layout = static_cast<QHBoxLayout*>(controls->layout());
    const QVector<ScreenshotToolPaletteStyleModeSelectorOption> modes{
        {static_cast<int>(Tool::Eraser), QStringLiteral("Element eraser"),
         custom_outlined_icons::ToolEraser()},
        {static_cast<int>(Tool::RectangleEraser), QStringLiteral("Rectangle eraser"),
         custom_outlined_icons::EraserTypeRectangle()},
        {static_cast<int>(Tool::BrushEraser), QStringLiteral("Brush eraser"),
         custom_outlined_icons::EraserTypeBrush()},
        {static_cast<int>(Tool::SmartEraser), QStringLiteral("Smart erase"),
         custom_outlined_icons::EraserTypeSmart()},
    };
    QWidget* selector = takeReusableWidget(kRoleEraserMode, kSignatureEraserMode, layout, controls);
    if (selector == nullptr && host.createModeSelector)
        selector = host.createModeSelector(controls, QStringLiteral("screenshotEraserModeSelector"),
                                           tool, modes);
    if (selector != nullptr) {
        selector->setObjectName(QStringLiteral("screenshotEraserModeSelector"));
        selector->setProperty("screenshotStyleEditorRoot", true);
        selector->setProperty("screenshotStyleEditorRole", kRoleEraserMode);
        selector->setProperty("screenshotStyleEditorSignature", kSignatureEraserMode);
        layout->addWidget(selector);
    }
    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);
    auto config = snow_shot::presentation::screenshotToolPaletteSizePresetEditorConfig(
        QStringLiteral("screenshotBrushEraserStrokeWidthSummary"), "Brush eraser width %1 (%2px)");
    config.slider =
        numericSlider(NumericProperty::BrushEraserWidth,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush eraser width"), 1, 72);
    config.presetObjectName = [](double width) {
        return QStringLiteral("screenshotBrushEraserStrokeWidth%1").arg(qRound(width));
    };
    buildBrushWidthEditor(m_brushEraserStrokeWidthEditor, controls, config,
                          m_state.brushEraserStyle.strokeWidth, brush, cycleWidth, setWidth,
                          metrics);
    return controls;
}

void ScreenshotToolPaletteStyleControls::updateBrushEraserStrokeWidthControls(double width) {
    if (m_brushEraserStrokeWidthEditor != nullptr)
        m_brushEraserStrokeWidthEditor->update(width, false);
}

ScreenshotToolPaletteFilterFamilyResult ScreenshotToolPaletteStyleControls::buildFilterFamily(
    int tool, const ScreenshotToolPaletteFilterCallbacks& callbacks, QWidget* panel,
    const ScreenshotToolPaletteStyleFamilyHost& host,
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    using Tool = ScreenshotToolPalette::Tool;
    const bool automatic = static_cast<Tool>(tool) == Tool::AutoFilter;
    const bool brush = static_cast<Tool>(tool) == Tool::BrushFilter;
    const QString prefix = automatic ? QStringLiteral("screenshotAutoFilter")
                           : brush   ? QStringLiteral("screenshotPenFilter")
                                     : QStringLiteral("screenshotFilter");
    const char* typeSignature = automatic ? kSignatureAutoFilterType : kSignatureFilterType;
    ScreenshotToolPaletteFilterFamilyResult result;
    if (panel == nullptr) {
        return result;
    }
    result.controls = createRowWidget(panel, prefix + QStringLiteral("StyleControls"), host);
    auto* layout = static_cast<QHBoxLayout*>(result.controls->layout());

    const QVector<ScreenshotToolPaletteStyleModeSelectorOption> modes{
        {static_cast<int>(Tool::BrushFilter), QStringLiteral("Brush mosaic"),
         outlined_icons::Highlight()},
        {static_cast<int>(Tool::RectangleFilter), QStringLiteral("Rectangle mosaic"),
         custom_outlined_icons::ShapeRectangle()},
        {static_cast<int>(Tool::AutoFilter), QStringLiteral("Auto mosaic"),
         custom_outlined_icons::MagicWand()},
    };
    QWidget* modeSelector =
        takeReusableWidget(kRoleFilterMode, kSignatureFilterMode, layout, result.controls);
    if (modeSelector == nullptr && host.createModeSelector) {
        modeSelector =
            host.createModeSelector(result.controls, QStringLiteral("screenshotFilterModeSelector"),
                                    static_cast<int>(Tool::BrushFilter), modes);
    }
    if (modeSelector != nullptr) {
        modeSelector->setObjectName(QStringLiteral("screenshotFilterModeSelector"));
        modeSelector->setProperty("screenshotStyleEditorRoot", true);
        modeSelector->setProperty("screenshotStyleEditorRole", kRoleFilterMode);
        modeSelector->setProperty("screenshotStyleEditorSignature", kSignatureFilterMode);
        layout->addWidget(modeSelector);
    }
    if (host.addGroupSpacing) {
        host.addGroupSpacing(layout);
    }

    ScreenshotToolPaletteSelectEditorConfig typeSelectConfig;
    typeSelectConfig.objectName = prefix + QStringLiteral("TypeSelect");
    typeSelectConfig.accessibleName = QStringLiteral("Mosaic type");
    typeSelectConfig.placeholder = QStringLiteral("Mosaic type");
    result.typeSelect = dynamic_cast<adqt::widgets::AdSelect*>(
        takeReusableWidget(kRoleFilterType, typeSignature, layout, result.controls));
    if (result.typeSelect == nullptr) {
        const ScreenshotToolPaletteSelectEditor typeSelectEditor =
            createScreenshotToolPaletteSelectEditor(result.controls, typeSelectConfig, metrics);
        result.typeSelect = typeSelectEditor.select;
        auto* typeModel = new QStandardItemModel(result.typeSelect);
        const auto appendFilterType = [typeModel](const char* source, const QVariant& value) {
            const ScreenshotToolPaletteTranslationText text(source);
            auto* item = new QStandardItem(text.translated());
            setScreenshotToolPaletteItemTranslationSource(item, text);
            item->setData(value, adqt::widgets::AdSelect::DefaultValueRole);
            typeModel->appendRow(item);
        };
        const auto appendEffect = [&](const char* source, SnowCanvasFilterType type) {
            appendFilterType(source, static_cast<int>(type));
        };
        appendEffect("Mosaic", SnowCanvasFilterType::Mosaic);
        appendEffect("Gaussian blur", SnowCanvasFilterType::GaussianBlur);
        if (!automatic)
            appendEffect("Smart erase", SnowCanvasFilterType::SmartErase);
        appendFilterType("Solid fill", kSolidFillMosaicValue);
        appendEffect("Grayscale", SnowCanvasFilterType::Grayscale);
        appendEffect("Inversion", SnowCanvasFilterType::Inversion);
        appendEffect("Emboss", SnowCanvasFilterType::Emboss);
        appendEffect("Brightness", SnowCanvasFilterType::Brightness);
        result.typeSelect->setModel(typeModel);
        layout->addWidget(result.typeSelect);
    } else {
        ScreenshotToolPaletteSelectEditor typeSelectEditor;
        typeSelectEditor.select = result.typeSelect;
        configureScreenshotToolPaletteSelectEditor(typeSelectEditor, metrics);
    }
    result.typeSelect->setObjectName(typeSelectConfig.objectName);
    result.typeSelect->setProperty("screenshotStyleEditorRoot", true);
    result.typeSelect->setProperty("screenshotStyleEditorRole", kRoleFilterType);
    result.typeSelect->setProperty("screenshotStyleEditorSignature", typeSignature);

    if (host.addGroupSeparator) {
        host.addGroupSeparator(layout);
    }

    ScreenshotToolPaletteNumericPresetEditorConfig brushFilterWidthConfig =
        snow_shot::presentation::screenshotToolPaletteSizePresetEditorConfig(
            QStringLiteral("screenshotPenFilterStrokeWidthSummary"),
            "Brush mosaic width %1 (%2px)");
    brushFilterWidthConfig.slider =
        numericSlider(NumericProperty::BrushFilterWidth,
                      QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Brush mosaic width"), 1, 72);
    brushFilterWidthConfig.presetObjectName = [](double value) {
        return QStringLiteral("screenshotPenFilterStrokeWidth%1").arg(qRound(value));
    };
    buildBrushWidthEditor(m_brushFilterStrokeWidthEditor, result.controls, brushFilterWidthConfig,
                          m_state.brushFilterStyle.strokeWidth, brush, callbacks.cycleStrokeWidth,
                          callbacks.setStrokeWidth, metrics);
    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);

    ScreenshotToolPaletteSliderEditorConfig intensityConfig;
    intensityConfig.iconObjectName = prefix + QStringLiteral("IntensityIcon");
    intensityConfig.sliderObjectName = prefix + QStringLiteral("IntensitySlider");
    intensityConfig.accessibleName = QStringLiteral("Mosaic intensity");
    intensityConfig.sliderTooltip = QStringLiteral("Adjust mosaic intensity");
    intensityConfig.iconRef = custom_outlined_icons::Blur();
    intensityConfig.initialValue = 50;
    intensityConfig.baseIconSize = kCompactSliderIconSize;
    intensityConfig.baseSliderWidth = kCompactSliderWidth;
    QWidget* intensityRoot = takeReusableWidget(kRoleFilterIntensity, kSignatureFilterIntensity,
                                                layout, result.controls);
    ScreenshotToolPaletteSliderEditor intensityEditor;
    if (intensityRoot == nullptr) {
        intensityRoot = createRawEditorRoot(layout, result.controls, kRoleFilterIntensity,
                                            kSignatureFilterIntensity);
        intensityEditor = createScreenshotToolPaletteSliderEditor(
            static_cast<QBoxLayout*>(intensityRoot->layout()), intensityRoot, intensityConfig,
            metrics);
        finalizeRawEditorRoot(intensityRoot);
    } else {
        const QList<QLabel*> labels = intensityRoot->findChildren<QLabel*>();
        const QList<adqt::widgets::AdSlider*> sliders =
            intensityRoot->findChildren<adqt::widgets::AdSlider*>();
        intensityEditor.icon = labels.isEmpty() ? nullptr : labels.constFirst();
        intensityEditor.slider = sliders.isEmpty() ? nullptr : sliders.constFirst();
        intensityEditor.iconRef = intensityConfig.iconRef;
        intensityEditor.baseIconSize = intensityConfig.baseIconSize;
        intensityEditor.baseSliderWidth = intensityConfig.baseSliderWidth;
        configureScreenshotToolPaletteSliderEditor(intensityEditor, metrics);
    }
    ScreenshotToolPaletteColorEditorConfig colorConfig;
    colorConfig.accessibleName = QStringLiteral("Solid fill color");
    colorConfig.pickerObjectName = prefix + QStringLiteral("ColorPicker");
    colorConfig.triggerObjectName = prefix + QStringLiteral("ColorTrigger");
    colorConfig.presetValues = style_presets::strokeColors();
    colorConfig.presetSource =
        snow_shot::presentation::ScreenshotToolPaletteColorPresetSource::Stroke;
    colorConfig.presetTooltip = [](const QColor& color) {
        return ScreenshotToolPaletteTranslationText("Solid fill color %1").arg(color.name());
    };
    if (auto reused = takeReusableEditor(kRoleFilterColor, kSignatureForegroundColor, layout,
                                         result.controls)) {
        m_filterColorEditor.reset(static_cast<ScreenshotToolPaletteColorEditor*>(reused.release()));
        m_filterColorEditor->rebind(colorConfig, callbacks.setColor, callbacks.previewColor);
    } else {
        m_filterColorEditor = std::make_unique<ScreenshotToolPaletteColorEditor>();
        m_filterColorEditor->build(layout, result.controls, result.controls, colorConfig,
                                   m_state.rectangleFilterStyle.solidFillColor, callbacks.setColor,
                                   callbacks.previewColor, editorServices(), metrics);
    }
    tagEditor(m_filterColorEditor.get(), kRoleFilterColor, kSignatureForegroundColor);
    registerEditor(m_filterColorEditor.get());
    result.colorEditor = m_filterColorEditor.get();
    result.intensityIcon = intensityEditor.icon;
    result.intensitySlider = intensityEditor.slider;
    result.intensityIcon->setObjectName(intensityConfig.iconObjectName);
    result.intensitySlider->setObjectName(intensityConfig.sliderObjectName);
    QObject::disconnect(result.intensitySlider, nullptr, controlCallbackContext(intensityRoot),
                        nullptr);

    QObject::connect(result.typeSelect, &adqt::widgets::AdSelect::currentValueChanged,
                     controlCallbackContext(result.controls), [callbacks](const QVariant& value) {
                         if (!callbacks.setType)
                             return;
                         if (value.metaType().id() == QMetaType::Int)
                             callbacks.setType(static_cast<SnowCanvasFilterType>(value.toInt()));
                         else if (value == kSolidFillMosaicValue)
                             callbacks.setType(std::nullopt);
                     });
    QObject::connect(result.intensitySlider, &adqt::widgets::AdSlider::valueChanged,
                     controlCallbackContext(intensityRoot), [callbacks](double value) {
                         if (callbacks.setStrength) {
                             callbacks.setStrength(qBound(0.0, value / 100.0, 1.0));
                         }
                     });

    if (host.addGroupSeparator)
        host.addGroupSeparator(layout);
    result.fillRegionsSelect = qobject_cast<adqt::widgets::AdSelect*>(
        takeReusableWidget(kRoleFilterRegions, kSignatureFilterRegions, layout, result.controls));
    if (!result.fillRegionsSelect) {
        ScreenshotToolPaletteSelectEditorConfig regionsConfig;
        regionsConfig.objectName = QStringLiteral("screenshotFillRegionsSelect");
        regionsConfig.placeholder = QStringLiteral("Fill regions");
        regionsConfig.accessibleName = QStringLiteral("Fill regions");
        result.fillRegionsSelect =
            createScreenshotToolPaletteSelectEditor(result.controls, regionsConfig, metrics).select;
        auto* model = new QStandardItemModel(result.fillRegionsSelect);
        const char* keys[] = {"text", "text_in_box", "image",     "avatar",
                              "icon", "message_box", "text_block"};
        const char* labels[] = {QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text in box"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Image"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Avatar"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Icon"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Message box"),
                                QT_TRANSLATE_NOOP("ScreenshotToolPalette", "Text block")};
        for (int i = 0; i < 7; ++i) {
            const ScreenshotToolPaletteTranslationText text(labels[i]);
            auto* item = new QStandardItem(text.translated());
            setScreenshotToolPaletteItemTranslationSource(item, text);
            item->setData(QString::fromLatin1(keys[i]), adqt::widgets::AdSelect::DefaultValueRole);
            model->appendRow(item);
        }
        result.fillRegionsSelect->setModel(model);
        result.fillRegionsSelect->setProperty("screenshotStyleEditorRoot", true);
        result.fillRegionsSelect->setProperty("screenshotStyleEditorRole", kRoleFilterRegions);
        result.fillRegionsSelect->setProperty("screenshotStyleEditorSignature",
                                              kSignatureFilterRegions);
        layout->addWidget(result.fillRegionsSelect);
    }
    return result;
}

ScreenshotToolPaletteEditorServices ScreenshotToolPaletteStyleControls::editorServices() {
    ScreenshotToolPaletteEditorServices services;
    services.canvasColorSamplingRequested = m_callbacks.canvasColorSamplingRequested;
    services.popupInteractionBegan = [this](QObject* popup) {
        beginTextStylePopupInteraction(popup);
    };
    services.popupInteractionEnded = [this](QObject* popup) {
        endTextStylePopupInteraction(popup);
    };
    return services;
}

void ScreenshotToolPaletteStyleControls::applyEditorEntries(
    const QVector<StyleEditorEntry>& entries, quint32 groups) {
    for (const StyleEditorEntry& entry : entries) {
        if ((groups & entry.groupMask) != 0 && entry.applyState) {
            entry.applyState();
        }
    }
}

void ScreenshotToolPaletteStyleControls::refreshEditorEntries(QVector<StyleEditorEntry>& entries,
                                                              quint32 groups, quint32 allGroups) {
#if defined(SNOW_SHOT_TEST_HOOKS)
    m_propertyGroupRefreshCount += propertyGroupCount(groups, allGroups);
#else
    static_cast<void>(allGroups);
#endif
    applyEditorEntries(entries, groups);
}

void ScreenshotToolPaletteStyleControls::registerShapeEntries() {
    const auto mixed = [this](quint32 property) { return hasMixedProperty(property); };
    m_shapeEntries = {
        {ShapeModeRefresh,
         [this]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.shape.mode_refresh");
             if (m_shapeButtonGroup == nullptr) {
                 return;
             }
             const QSignalBlocker blocker(m_shapeButtonGroup);
             const auto shape = activeShapeStyle().shape();
             m_shapeButtonGroup->setCheckedId(static_cast<int>(shape));
             updateRectangleOnlyControlsVisibility();
         }},
        {ShapeStrokeWidthRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.shape.stroke_width_refresh");
             if (m_shapeStrokeWidthEditor != nullptr) {
                 m_shapeStrokeWidthEditor->update(activeShapeStyle().strokeWidth(),
                                                  mixed(SnowCanvasShapeStylePropertyStrokeWidth));
             }
         }},
        {ShapeBrushModeRefresh,
         [this, mixed]() {
             if (m_brushModeButtonGroup == nullptr) {
                 return;
             }
             const QSignalBlocker blocker(m_brushModeButtonGroup);
             m_brushModeButtonGroup->setCheckedId(
                 mixed(SnowCanvasShapeStylePropertyBrushMode)                               ? -1
                 : activeShapeStyle().brushMode() == SnowCanvasBrushMode::PressureSensitive ? 1
                                                                                            : 0);
         }},
        {ShapeStrokeRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.shape.stroke_refresh");
             if (m_shapeStrokeEditor != nullptr) {
                 const auto& style = activeShapeStyle();
                 m_shapeStrokeEditor->update(style.strokeColor(), style.strokeStyle(),
                                             mixed(SnowCanvasShapeStylePropertyStrokeColor),
                                             mixed(SnowCanvasShapeStylePropertyStrokeStyle));
                 m_shapeStrokeEditor->updateRenderingStyle(
                     style.strokeRenderingStyle(),
                     mixed(SnowCanvasShapeStylePropertyStrokeRenderingStyle));
             }
         }},
        {ShapeFillRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.shape.fill_refresh");
             if (m_shapeFillEditor != nullptr) {
                 const auto& style = activeShapeStyle();
                 m_shapeFillEditor->update(style.fillColor(), style.fillStyle(),
                                           mixed(SnowCanvasShapeStylePropertyFillColor),
                                           mixed(SnowCanvasShapeStylePropertyFillStyle));
             }
         }},
        {ShapeArrowTypeRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.line.type_refresh");
             if (m_lineTypeButtonGroup == nullptr) {
                 return;
             }
             const QSignalBlocker blocker(m_lineTypeButtonGroup);
             m_lineTypeButtonGroup->setCheckedId(
                 mixed(SnowCanvasShapeStylePropertyArrowType)                      ? -1
                 : activeShapeStyle().arrowType() == SnowCanvasArrowType::Straight ? 0
                                                                                   : 1);
         }},
        {ShapeCornerRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.shape.corner_refresh");
             if (m_cornerRadiusEditor != nullptr && m_spotlightShapeButtonGroup == nullptr) {
                 m_cornerRadiusEditor->setCornerRadius(activeShapeStyle().cornerRadius());
                 m_cornerRadiusEditor->setMixed(mixed(SnowCanvasShapeStylePropertyCornerRadius));
             }
         }},
    };
}

void ScreenshotToolPaletteStyleControls::registerHighlightEntries() {
    const auto mixed = [this](quint32 property) { return hasMixedProperty(property); };
    m_highlightEntries = {
        {ShapeFillRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.highlight.fill_refresh");
             const QColor color = m_state.m_highlightStyle.fillColor();
             const bool colorMixed = mixed(SnowCanvasShapeStylePropertyFillColor);
             if (m_highlightColorEditor != nullptr) {
                 m_highlightColorEditor->update(color, colorMixed);
             }
             if (m_highlightStrokeEditor != nullptr) {
                 m_highlightStrokeEditor->updatePreviewFill(color, colorMixed);
             }
         }},
        {ShapeStrokeRefresh | ShapeStrokeWidthRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.highlight.stroke_refresh");
             if (m_highlightStrokeEditor != nullptr) {
                 m_highlightStrokeEditor->update(m_state.m_highlightStyle.strokeWidth(),
                                                 m_state.m_highlightStyle.strokeColor(),
                                                 mixed(SnowCanvasShapeStylePropertyStrokeWidth),
                                                 mixed(SnowCanvasShapeStylePropertyStrokeColor));
             }
         }},
    };
}

void ScreenshotToolPaletteStyleControls::registerBrushHighlightEntries() {
    const auto mixed = [this](quint32 property) { return hasMixedProperty(property); };
    m_brushHighlightEntries = {
        {ShapeStrokeRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.pen_highlight.color_refresh");
             if (m_brushHighlightColorEditor != nullptr) {
                 m_brushHighlightColorEditor->update(
                     m_state.m_brushHighlightStyle.stroke,
                     mixed(SnowCanvasShapeStylePropertyStrokeColor));
             }
         }},
        {ShapeStrokeWidthRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.pen_highlight.width_refresh");
             if (m_brushHighlightStrokeWidthEditor != nullptr) {
                 m_brushHighlightStrokeWidthEditor->update(
                     m_state.m_brushHighlightStyle.strokeWidth,
                     mixed(SnowCanvasShapeStylePropertyStrokeWidth));
             }
         }},
    };
}

void ScreenshotToolPaletteStyleControls::registerDistanceEntries() {
    m_distanceEntries = {
        {SnowCanvasDistanceStyleAllProperties, [this]() {
             const auto mixed = [this](quint32 property) {
                 return m_state.showingSelectedDistance &&
                        (m_state.distanceStyleMixed & property) != 0;
             };
             const auto& style = m_state.distanceStyle;
             if (m_distanceColorEditor != nullptr)
                 m_distanceColorEditor->update(style.stroke,
                                               mixed(SnowCanvasDistanceStylePropertyStrokeColor));
             if (m_distanceWidthEditor != nullptr)
                 m_distanceWidthEditor->update(style.strokeWidth,
                                               mixed(SnowCanvasDistanceStylePropertyStrokeWidth));
             if (m_distanceValueInput != nullptr) {
                 const QSignalBlocker blocker(m_distanceValueInput);
                 const double length = m_state.distanceMeasuredLength;
                 const bool available = std::isfinite(length) && length > 0.0;
                 m_distanceValueInput->setEnabled(available);
                 m_distanceValueInput->setPlaceholderText(QStringLiteral("-"));
                 if (available) {
                     m_distanceValueInput->setExactRange(QString::number(length * 0.01, 'g', 15),
                                                         QString::number(length * 1000.0, 'g', 15));
                     m_distanceValueInput->setExactValue(
                         QString::number(length * style.factor, 'g', 15));
                 } else {
                     m_distanceValueInput->clear();
                 }
             }
             if (m_distanceUnitEditor != nullptr)
                 m_distanceUnitEditor->update(style.unit,
                                              mixed(SnowCanvasDistanceStylePropertyUnit));
             if (m_distanceDecimalsEditor.select != nullptr) {
                 const QSignalBlocker blocker(m_distanceDecimalsEditor.select);
                 m_distanceDecimalsEditor.select->setCurrentValue(
                     mixed(SnowCanvasDistanceStylePropertyDecimalPlaces)
                         ? QVariant()
                         : QVariant(style.decimalPlaces));
             }
             if (m_distanceScaleEditor != nullptr) {
                 m_distanceScaleEditor->setValue(style.endpointScale);
                 m_distanceScaleEditor->setMixed(
                     mixed(SnowCanvasDistanceStylePropertyEndpointScale));
             }
             if (m_distanceEndpointEditor != nullptr)
                 m_distanceEndpointEditor->update(
                     static_cast<int>(style.endpointStyle),
                     mixed(SnowCanvasDistanceStylePropertyEndpointStyle));
         }}};
}

void ScreenshotToolPaletteStyleControls::updateDistanceStyleControls() {
    applyEditorEntries(m_distanceEntries, kAllRefreshGroups);
}

void ScreenshotToolPaletteStyleControls::registerBracketEntries() {
    const auto mixed = [this](SnowCanvasBracketStyleProperty property) {
        return m_state.showingSelectedBracket &&
               (m_state.bracketStyleMixed & bracketProperty(property)) != 0;
    };
    m_bracketEntries = {
        {bracketProperty(SnowCanvasBracketStyleProperty::Type),
         [this, mixed]() {
             if (m_symbolSizeEditor) {
                 m_symbolSizeEditor->rootWidget()->setEnabled(m_state.bracketStyle.symbolType !=
                                                              SnowCanvasSymbolType::Bracket);
             }
             if (m_symbolTypeGroup) {
                 const QSignalBlocker blocker(m_symbolTypeGroup);
                 m_symbolTypeGroup->setCheckedId(
                     mixed(SnowCanvasBracketStyleProperty::Type)
                         ? -1
                         : static_cast<int>(m_state.bracketStyle.symbolType));
             }
         }},
        {bracketProperty(SnowCanvasBracketStyleProperty::Stroke),
         [this, mixed]() {
             if (m_bracketColorEditor != nullptr)
                 m_bracketColorEditor->update(m_state.bracketStyle.stroke,
                                              mixed(SnowCanvasBracketStyleProperty::Stroke));
         }},
        {bracketProperty(SnowCanvasBracketStyleProperty::Width),
         [this, mixed] {
             if (m_symbolSizeEditor)
                 m_symbolSizeEditor->update(m_state.bracketStyle.symbolWidth,
                                            mixed(SnowCanvasBracketStyleProperty::Width));
         }},
        {bracketProperty(SnowCanvasBracketStyleProperty::StrokeWidth),
         [this, mixed]() {
             if (m_bracketWidthEditor != nullptr)
                 m_bracketWidthEditor->update(m_state.bracketStyle.strokeWidth,
                                              mixed(SnowCanvasBracketStyleProperty::StrokeWidth));
         }},
    };
}

void ScreenshotToolPaletteStyleControls::registerAngleEntries() {
    const auto mixed = [this](SnowCanvasAngleStyleProperty property) {
        return m_state.showingSelectedAngle &&
               (m_state.angleStyleMixed & angleProperty(property)) != 0;
    };
    m_angleEntries = {
        {angleProperty(SnowCanvasAngleStyleProperty::Stroke),
         [this, mixed]() {
             if (m_angleColorEditor != nullptr)
                 m_angleColorEditor->update(m_state.angleStyle.stroke,
                                            mixed(SnowCanvasAngleStyleProperty::Stroke));
         }},
        {angleProperty(SnowCanvasAngleStyleProperty::StrokeWidth),
         [this, mixed]() {
             if (m_angleWidthEditor != nullptr)
                 m_angleWidthEditor->update(m_state.angleStyle.strokeWidth,
                                            mixed(SnowCanvasAngleStyleProperty::StrokeWidth));
         }},
        {angleProperty(SnowCanvasAngleStyleProperty::Type),
         [this, mixed]() {
             if (m_angleTypeGroup != nullptr) {
                 const QSignalBlocker blocker(m_angleTypeGroup);
                 m_angleTypeGroup->setCheckedId(
                     mixed(SnowCanvasAngleStyleProperty::Type)
                         ? -1
                         : static_cast<int>(m_state.angleStyle.angleType));
             }
         }},
        {angleProperty(SnowCanvasAngleStyleProperty::Unit),
         [this, mixed]() {
             if (m_angleUnitGroup != nullptr) {
                 const QSignalBlocker blocker(m_angleUnitGroup);
                 m_angleUnitGroup->setCheckedId(mixed(SnowCanvasAngleStyleProperty::Unit)
                                                    ? -1
                                                    : static_cast<int>(m_state.angleStyle.unit));
             }
         }},
        {angleProperty(SnowCanvasAngleStyleProperty::DecimalPlaces),
         [this, mixed]() {
             if (m_angleDecimalsEditor.select != nullptr) {
                 const QSignalBlocker blocker(m_angleDecimalsEditor.select);
                 m_angleDecimalsEditor.select->setCurrentValue(
                     mixed(SnowCanvasAngleStyleProperty::DecimalPlaces)
                         ? QVariant()
                         : QVariant(static_cast<int>(m_state.angleStyle.decimalPlaces)));
             }
         }},
    };
}

void ScreenshotToolPaletteStyleControls::updateAngleStyleControls(quint32 properties) {
    refreshEditorEntries(m_angleEntries, properties,
                         angleProperty(SnowCanvasAngleStyleProperty::All));
}

void ScreenshotToolPaletteStyleControls::updateBracketStyleControls(quint32 properties) {
    refreshEditorEntries(m_bracketEntries, properties,
                         bracketProperty(SnowCanvasBracketStyleProperty::All));
}

void ScreenshotToolPaletteStyleControls::registerArrowEntries() {
    const auto mixed = [this](quint32 property) { return hasMixedProperty(property); };
    m_arrowEntries = {
        {ShapeStrokeWidthRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.arrow.stroke_width_refresh");
             if (m_arrowStrokeWidthEditor != nullptr) {
                 m_arrowStrokeWidthEditor->update(m_state.m_arrowStyle.strokeWidth,
                                                  mixed(SnowCanvasShapeStylePropertyStrokeWidth));
             }
         }},
        {ShapeStrokeRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.arrow.stroke_refresh");
             const bool colorMixed = mixed(SnowCanvasShapeStylePropertyStrokeColor);
             if (m_arrowStrokeEditor != nullptr) {
                 m_arrowStrokeEditor->update(m_state.m_arrowStyle.stroke,
                                             m_state.m_arrowStyle.strokeStyle, colorMixed,
                                             mixed(SnowCanvasShapeStylePropertyStrokeStyle));
                 m_arrowStrokeEditor->updateRenderingStyle(
                     m_state.m_arrowStyle.strokeRenderingStyle,
                     mixed(SnowCanvasShapeStylePropertyStrokeRenderingStyle));
             }
             if (m_arrowOutlineEditor != nullptr) {
                 m_arrowOutlineEditor->updatePreviewFill(m_state.m_arrowStyle.stroke, colorMixed);
             }
         }},
        {ShapeArrowTypeRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.arrow.type_refresh");
             if (m_arrowTypeButtonGroup == nullptr) {
                 return;
             }
             const QSignalBlocker blocker(m_arrowTypeButtonGroup);
             m_arrowTypeButtonGroup->setCheckedId(
                 mixed(SnowCanvasShapeStylePropertyArrowType)                   ? -1
                 : m_state.m_arrowStyle.arrowType == SnowCanvasArrowType::Curve ? 1
                 : m_state.m_arrowStyle.arrowType == SnowCanvasArrowType::Elbow ? 2
                                                                                : 0);
         }},
        {ShapeArrowOutlineRefresh,
         [this, mixed]() {
             if (m_arrowOutlineEditor != nullptr) {
                 m_arrowOutlineEditor->update(m_state.m_arrowStyle.arrowOutlineWidth,
                                              m_state.m_arrowStyle.arrowOutlineColor,
                                              mixed(SnowCanvasShapeStylePropertyArrowOutlineWidth),
                                              mixed(SnowCanvasShapeStylePropertyArrowOutlineColor));
             }
         }},
        {ShapeArrowheadsRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.arrow.arrowheads_refresh");
             if (m_arrowRatioEditor != nullptr) {
                 m_arrowRatioEditor->setValue(m_state.m_arrowStyle.arrowRatio);
                 m_arrowRatioEditor->setMixed(mixed(SnowCanvasShapeStylePropertyArrowRatio));
             }
             if (m_arrowShaftEditor != nullptr) {
                 m_arrowShaftEditor->update(static_cast<int>(m_state.m_arrowStyle.arrowShaftType),
                                            mixed(SnowCanvasShapeStylePropertyArrowShaftType));
             }
             if (m_startArrowheadEditor != nullptr) {
                 m_startArrowheadEditor->update(
                     static_cast<int>(m_state.m_arrowStyle.startArrowhead),
                     mixed(SnowCanvasShapeStylePropertyStartArrowhead));
             }
             if (m_endArrowheadEditor != nullptr) {
                 m_endArrowheadEditor->update(static_cast<int>(m_state.m_arrowStyle.endArrowhead),
                                              mixed(SnowCanvasShapeStylePropertyEndArrowhead));
             }
         }},
    };
}

void ScreenshotToolPaletteStyleControls::registerTextEntries() {
    const auto mixed = [this](quint32 property) {
        return m_state.m_showingSelectedTextStyle && (m_state.m_textStyleMixed & property) != 0;
    };
    m_textEntries = {
        {TextColorRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.text.color_refresh");
             const QColor color = m_state.m_textStyle.textStyle().color;
             const bool colorMixed = mixed(SnowCanvasTextStyleMixedColor);
             if (m_textColorEditor != nullptr) {
                 m_textColorEditor->update(color, colorMixed);
             }
             if (m_textStrokeEditor != nullptr) {
                 m_textStrokeEditor->updatePreviewFill(color, colorMixed);
             }
         }},
        {TextFontSizeRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.text.font_size_refresh");
             if (m_textFontEditor != nullptr) {
                 const SnowCanvasTextStyle& style = m_state.m_textStyle.textStyle();
                 m_textFontEditor->update(
                     style.fontSize, style.fontFamily, mixed(SnowCanvasTextStyleMixedFontSize),
                     mixed(SnowCanvasTextStyleMixedFontFamily), TextFontSizeRefresh,
                     TextFontSizeRefresh, TextFontFamilyRefresh);
             }
         }},
        {TextFontFamilyRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.text.font_family_refresh");
             if (m_textFontEditor != nullptr) {
                 const SnowCanvasTextStyle& style = m_state.m_textStyle.textStyle();
                 m_textFontEditor->update(
                     style.fontSize, style.fontFamily, mixed(SnowCanvasTextStyleMixedFontSize),
                     mixed(SnowCanvasTextStyleMixedFontFamily), TextFontFamilyRefresh,
                     TextFontSizeRefresh, TextFontFamilyRefresh);
             }
         }},
        {TextEmphasisRefresh,
         [this]() {
             if (m_textEmphasisEditor != nullptr)
                 m_textEmphasisEditor->update(
                     m_state.m_textStyle.textStyle(),
                     m_state.m_showingSelectedTextStyle ? m_state.m_textStyleMixed : 0);
         }},
        {TextStrokeRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.text.stroke_refresh");
             if (m_textStrokeEditor != nullptr) {
                 const SnowCanvasTextStyle& style = m_state.m_textStyle.textStyle();
                 m_textStrokeEditor->update(style.strokeWidth, style.stroke,
                                            mixed(SnowCanvasTextStyleMixedStrokeWidth),
                                            mixed(SnowCanvasTextStyleMixedStroke));
             }
         }},
        {TextFillRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.text.fill_refresh");
             if (m_textFillEditor != nullptr) {
                 const SnowCanvasTextStyle& style = m_state.m_textStyle.textStyle();
                 m_textFillEditor->update(style.fill, style.fillStyle,
                                          mixed(SnowCanvasTextStyleMixedFill),
                                          mixed(SnowCanvasTextStyleMixedFillStyle));
             }
         }},
        {TextCornerRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.text.corner_refresh");
             if (m_textCornerRadiusEditor == nullptr) {
                 return;
             }
             const SnowCanvasTextStyle& style = m_state.m_textStyle.textStyle();
             const bool uniform = style.cornerRadii.topLeft == style.cornerRadii.topRight &&
                                  style.cornerRadii.topLeft == style.cornerRadii.bottomRight &&
                                  style.cornerRadii.topLeft == style.cornerRadii.bottomLeft;
             m_textCornerRadiusEditor->setCornerRadius(qRound(style.cornerRadii.topLeft));
             m_textCornerRadiusEditor->setMixed(mixed(SnowCanvasTextStyleMixedCornerRadii) ||
                                                !uniform);
         }},
        {TextAlignmentRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.text.alignment_refresh");
             if (m_textAlignmentEditor != nullptr) {
                 m_textAlignmentEditor->update(
                     static_cast<int>(m_state.m_textStyle.textStyle().horizontalAlign),
                     mixed(SnowCanvasTextStyleMixedHorizontalAlign));
             }
         }},
    };
}

void ScreenshotToolPaletteStyleControls::registerSequenceNumberEntries() {
    const auto mixed = [this](quint32 property) {
        return (m_state.m_sequenceNumberStyleMixed & property) != 0;
    };
    m_sequenceNumberEntries = {
        {SequenceNumberColorRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.serial_number.color_refresh");
             if (m_sequenceNumberColorEditor != nullptr) {
                 m_sequenceNumberColorEditor->update(m_state.m_sequenceNumberStyle.color,
                                                     mixed(SnowCanvasSerialNumberStyleMixedColor));
             }
         }},
        {SequenceNumberStrokeRenderingRefresh | SequenceNumberTypeRefresh,
         [this, mixed]() {
             if (m_sequenceNumberColorEditor != nullptr) {
                 const auto type = m_state.m_sequenceNumberStyle.type;
                 m_sequenceNumberColorEditor->updateRenderingStyle(
                     m_state.m_sequenceNumberStyle.strokeRenderingStyle,
                     mixed(SnowCanvasSerialNumberStyleMixedStrokeRenderingStyle),
                     mixed(SnowCanvasSerialNumberStyleMixedType) ||
                         type == SnowCanvasSerialNumberType::OutlinedCircle ||
                         type == SnowCanvasSerialNumberType::OutlinedSquare);
             }
         }},
        {SequenceNumberNumericTypeRefresh,
         [this, mixed]() {
             if (m_sequenceNumberNumericTypeButtonGroup != nullptr) {
                 const QSignalBlocker blocker(m_sequenceNumberNumericTypeButtonGroup);
                 m_sequenceNumberNumericTypeButtonGroup->setCheckedId(
                     mixed(SnowCanvasSerialNumberStyleMixedNumericType)
                         ? -1
                         : static_cast<int>(m_state.m_sequenceNumberStyle.numericType));
             }
         }},
        {SequenceNumberTypeRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.serial_number.type_refresh");
             const bool typeMixed = mixed(SnowCanvasSerialNumberStyleMixedType);
             const bool supportsNumber = typeMixed || m_state.m_sequenceNumberStyle.type !=
                                                          SnowCanvasSerialNumberType::Circle;
             if (m_sequenceNumberNumericTypeControlsContainer != nullptr) {
                 m_sequenceNumberNumericTypeControlsContainer->setEnabled(supportsNumber);
             }
             if (m_sequenceNumberEditor != nullptr) {
                 m_sequenceNumberEditor->setEnabled(supportsNumber);
             }
             if (m_sequenceNumberFontEditor != nullptr &&
                 m_sequenceNumberFontEditor->familySelect() != nullptr) {
                 m_sequenceNumberFontEditor->familySelect()->setEnabled(supportsNumber);
             }
             if (m_sequenceNumberTypeButtonGroup != nullptr) {
                 const QSignalBlocker blocker(m_sequenceNumberTypeButtonGroup);
                 m_sequenceNumberTypeButtonGroup->setCheckedId(
                     typeMixed ? -1 : static_cast<int>(m_state.m_sequenceNumberStyle.type));
             }
             if (m_sequenceNumberFillEditor != nullptr &&
                 m_sequenceNumberFillEditor->rootWidget() != nullptr) {
                 const bool solid =
                     m_state.m_sequenceNumberStyle.type ==
                         SnowCanvasSerialNumberType::SolidCircle ||
                     m_state.m_sequenceNumberStyle.type == SnowCanvasSerialNumberType::SolidSquare;
                 m_sequenceNumberFillEditor->rootWidget()->setEnabled(typeMixed || !solid);
             }
         }},
        {SequenceNumberFillRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.serial_number.fill_refresh");
             if (m_sequenceNumberFillEditor != nullptr) {
                 m_sequenceNumberFillEditor->update(
                     m_state.m_sequenceNumberStyle.fill, m_state.m_sequenceNumberStyle.fillStyle,
                     mixed(SnowCanvasSerialNumberStyleMixedFill),
                     mixed(SnowCanvasSerialNumberStyleMixedFillStyle));
             }
         }},
        {SequenceNumberValueRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.serial_number.value_refresh");
             if (m_sequenceNumberEditor != nullptr) {
                 const QSignalBlocker blocker(m_sequenceNumberEditor);
                 m_sequenceNumberEditor->setText(
                     mixed(SnowCanvasSerialNumberStyleMixedNumber)
                         ? QString()
                         : QString::number(m_state.m_sequenceNumberStyle.number));
             }
         }},
        {SequenceNumberFontSizeRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.serial_number.font_size_refresh");
             if (m_sequenceNumberFontEditor != nullptr) {
                 m_sequenceNumberFontEditor->update(
                     m_state.m_sequenceNumberStyle.fontSize,
                     m_state.m_sequenceNumberStyle.fontFamily,
                     mixed(SnowCanvasSerialNumberStyleMixedFontSize),
                     mixed(SnowCanvasSerialNumberStyleMixedFontFamily),
                     SequenceNumberFontSizeRefresh, SequenceNumberFontSizeRefresh,
                     SequenceNumberFontFamilyRefresh);
             }
         }},
        {SequenceNumberFontFamilyRefresh,
         [this, mixed]() {
             SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.serial_number.font_family_refresh");
             if (m_sequenceNumberFontEditor != nullptr) {
                 m_sequenceNumberFontEditor->update(
                     m_state.m_sequenceNumberStyle.fontSize,
                     m_state.m_sequenceNumberStyle.fontFamily,
                     mixed(SnowCanvasSerialNumberStyleMixedFontSize),
                     mixed(SnowCanvasSerialNumberStyleMixedFontFamily),
                     SequenceNumberFontFamilyRefresh, SequenceNumberFontSizeRefresh,
                     SequenceNumberFontFamilyRefresh);
             }
         }},
    };
}

void ScreenshotToolPaletteStyleControls::registerWatermarkEntries() {
    // The watermark family has no differential refresh groups; the single
    // entry mirrors the previous full-refresh behavior.
    m_watermarkEntries = {
        {kAllRefreshGroups,
         [this]() {
             const SnowCanvasWatermarkConfig& config = m_state.m_watermarkConfig;
             if (m_watermarkColorEditor != nullptr) {
                 m_watermarkColorEditor->update(config.color, false);
             }
             updateWatermarkTextSummary();
             if (m_watermarkFontEditor != nullptr) {
                 m_watermarkFontEditor->update(config.fontSize, config.fontFamily.trimmed(), false,
                                               false, 0x3u, 0x1u, 0x2u);
             }
             if (m_watermarkEmphasisEditor != nullptr) {
                 SnowCanvasTextStyle style;
                 style.bold = config.bold;
                 style.italic = config.italic;
                 m_watermarkEmphasisEditor->update(style, 0);
             }
             if (m_watermarkAlignmentEditor != nullptr) {
                 m_watermarkAlignmentEditor->update(static_cast<int>(config.horizontalAlign),
                                                    false);
             }
             if (m_watermarkTemplateSelect != nullptr &&
                 m_watermarkTemplateSelect->lineEdit() != nullptr) {
                 syncWatermarkTemplateEditorValue(config.templateValue);
             }
             if (m_watermarkAngleEditor != nullptr) {
                 m_watermarkAngleEditor->setValue(qBound(-90, qRound(config.angle), 90));
             }
             if (m_watermarkGapEditor != nullptr) {
                 m_watermarkGapEditor->setValue(qBound(10, qRound(config.gap), 200));
             }
             if (m_watermarkOpacityEditor.slider != nullptr) {
                 const QSignalBlocker blocker(m_watermarkOpacityEditor.slider);
                 m_watermarkOpacityEditor.slider->setValue(
                     qRound(std::clamp(config.opacity, 0.0, 1.0) * 100.0));
                 m_watermarkOpacityEditor.slider->setAccessibleDescription(
                     QStringLiteral("%1%").arg(qRound(m_watermarkOpacityEditor.slider->value())));
             }
         }},
    };
}

void ScreenshotToolPaletteStyleControls::updateArrowStyleControls(quint32 groups) {
    if (groups == 0xffffffffu) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.arrow.property_group_refresh");
    }
    refreshEditorEntries(m_arrowEntries, groups, AllShapeRefreshes);
}

void ScreenshotToolPaletteStyleControls::updateRectangleStyleControls(quint32 groups) {
    if (groups == 0xffffffffu) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.shape.property_group_refresh");
    }
    refreshEditorEntries(m_shapeEntries, groups, AllShapeRefreshes);
    // The rectangle-highlight row shares the shape refresh groups but is not
    // itself counted: masked refreshes only reach it while it is active.
    if (groups == 0xffffffffu || m_state.m_highlightControlsActive) {
        updateHighlightStyleControls(groups);
    }
}

void ScreenshotToolPaletteStyleControls::updateHighlightStyleControls(quint32 groups) {
    applyEditorEntries(m_highlightEntries, groups);
}

void ScreenshotToolPaletteStyleControls::updateBrushHighlightStyleControls(quint32 groups) {
    if (groups == 0xffffffffu) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.pen_highlight.property_group_refresh");
    }
    refreshEditorEntries(m_brushHighlightEntries, groups, AllShapeRefreshes);
}

void ScreenshotToolPaletteStyleControls::updateTextStyleControls(quint32 groups) {
    if (groups == 0xffffffffu) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.text.property_group_refresh");
    }
    refreshEditorEntries(m_textEntries, groups, AllTextRefreshes);
}

void ScreenshotToolPaletteStyleControls::updateSequenceNumberStyleControls(quint32 groups) {
    if (groups == 0xffffffffu) {
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.serial_number.property_group_refresh");
    }
    refreshEditorEntries(m_sequenceNumberEntries, groups, AllSequenceNumberRefreshes);
}

void ScreenshotToolPaletteStyleControls::updateWatermarkControls() {
    applyEditorEntries(m_watermarkEntries, kAllRefreshGroups);
}

void ScreenshotToolPaletteStyleControls::updateRectangleOnlyControlsVisibility() {
    const bool visible = !m_state.m_lineControlsActive && !m_state.m_brushControlsActive;
    if (m_shapeControlsContainer != nullptr) {
        m_shapeControlsContainer->setVisible(visible);
    }
    if (m_cornerRadiusEditor != nullptr) {
        m_cornerRadiusEditor->setVisible(visible);
        m_cornerRadiusEditor->setEnabled(!m_state.m_speechBubbleControlsActive ||
                                         hasMixedProperty(SnowCanvasShapeStyleMixedShape) ||
                                         activeShapeStyle().shape() !=
                                             SnowCanvasRectangleShape::ThoughtBubble);
    }
}

void ScreenshotToolPaletteStyleControls::reset() {
    clearTextStylePopupInteractions();
    auto defaults = m_defaults;
    if (m_sharedCreationColor)
        snowCanvasSetCreationColor(defaults, *m_sharedCreationColor);
    m_state.reset(defaults);
    updateSpotlightShapeControls();
    updateRectangleStyleControls();
    updateArrowStyleControls();
    updateDistanceStyleControls();
    updateAngleStyleControls();
    updateBracketStyleControls();
    updateTextStyleControls();
    updateWatermarkControls();
    updateSequenceNumberStyleControls();
}

void ScreenshotToolPaletteStyleControls::cancelWatermarkEdits() {
    closeWatermarkTextEditor(false);
    if (std::exchange(m_watermarkColorPreviewPending, false) && m_watermarkColorEditor) {
        m_watermarkColorEditor->update(m_state.m_watermarkConfig.color, false);
    }
    const auto dialogs = {m_createWatermarkTemplateModal, m_deleteWatermarkTemplateModal};
    for (const auto& dialog : dialogs) {
        if (dialog) {
            dialog->reject();
        }
    }
}

void ScreenshotToolPaletteStyleControls::releaseControlBindings() {
    clearTextStylePopupInteractions();
    releaseControlCallbacksExcept(nullptr);
    finishStyleReconcile(-1);
    m_parkedEditors.clear();

    m_state.m_arrowControlsActive = false;
    m_state.distanceControlsActive = false;
    m_state.angleControlsActive = false;
    m_state.bracketControlsActive = false;
    m_state.m_lineControlsActive = false;
    m_state.m_speechBubbleControlsActive = false;
    m_state.m_brushControlsActive = false;
    m_state.m_highlightControlsActive = false;
    m_state.m_brushHighlightControlsActive = false;
    m_state.m_textControlsActive = false;

    m_shapeStrokeWidthEditor.reset();
    m_shapeStrokeEditor.reset();
    m_shapeFillEditor.reset();
    m_cornerRadiusEditor = nullptr;
    m_shapeControlsContainer = nullptr;
    m_highlightColorEditor.reset();
    m_spotlightColorEditor.reset();
    m_cropColor.reset();
    m_cropStyle = {};
    m_cropSize = {};
    m_shapeButtonGroup = nullptr;
    m_spotlightShapeControlsContainer = nullptr;
    m_spotlightShapeButtonGroup = nullptr;
    m_lineTypeButtonGroup = nullptr;
    m_highlightStrokeEditor.reset();
    m_brushHighlightColorEditor.reset();
    m_brushHighlightStrokeWidthEditor.reset();
    m_brushFilterStrokeWidthEditor.reset();
    m_filterColorEditor.reset();
    m_brushEraserStrokeWidthEditor.reset();
    m_distanceColorEditor.reset();
    m_distanceWidthEditor.reset();
    m_distanceEndpointEditor.reset();
    m_distanceUnitEditor.reset();
    m_distanceValueInput = nullptr;
    m_distanceDecimalsEditor = {};
    m_distanceScaleEditor = nullptr;
    m_magnifierColorEditor.reset();
    m_magnifierWidthEditor.reset();
    m_magnifierLeaderEditor.reset();
    m_magnifierShapeGroup = nullptr;
    m_magnifierFactorEditor = nullptr;
    m_magnifierArrowRatioEditor = nullptr;
    m_magnifierCornerRadiusEditor = nullptr;
    m_magnifierConnectionGroup = nullptr;
    m_magnifierSharpToggle = nullptr;
    m_magnifierSourceOutlineToggle = nullptr;
    m_angleColorEditor.reset();
    m_symbolTypeGroup = nullptr;
    m_bracketColorEditor.reset();
    m_angleWidthEditor.reset();
    m_bracketWidthEditor.reset();
    m_symbolSizeEditor.reset();
    m_angleTypeGroup = nullptr;
    m_angleUnitGroup = nullptr;
    m_angleDecimalsEditor = {};
    m_arrowStrokeWidthEditor.reset();
    m_arrowStrokeEditor.reset();
    m_arrowOutlineEditor.reset();
    m_arrowTypeButtonGroup = nullptr;
    m_brushModeButtonGroup = nullptr;
    m_arrowRatioEditor = nullptr;
    m_startArrowheadEditor.reset();
    m_arrowShaftEditor.reset();
    m_endArrowheadEditor.reset();
    m_textColorEditor.reset();
    m_textFontEditor.reset();
    m_textEmphasisEditor.reset();
    m_textStrokeEditor.reset();
    m_textFillEditor.reset();
    m_textCornerRadiusEditor = nullptr;
    m_textAlignmentEditor.reset();
    m_sequenceNumberColorEditor.reset();
    m_sequenceNumberTypeControlsContainer = nullptr;
    m_sequenceNumberTypeButtonGroup = nullptr;
    m_sequenceNumberNumericTypeControlsContainer = nullptr;
    m_sequenceNumberNumericTypeButtonGroup = nullptr;
    m_sequenceNumberFillEditor.reset();
    m_sequenceNumberEditor = nullptr;
    m_sequenceNumberFontEditor.reset();
    m_watermarkColorPreviewPending = false;
    m_watermarkColorEditor.reset();
    m_watermarkTextEdit = nullptr;
    m_watermarkTextPopover.clear();
    m_watermarkTextEditor.clear();
    m_watermarkFontEditor.reset();
    m_watermarkEmphasisEditor.reset();
    m_watermarkAlignmentEditor.reset();
    m_watermarkTemplateSelect = nullptr;
    m_watermarkTemplateView = nullptr;
    m_watermarkTemplateEmptyLabel = nullptr;
    m_watermarkTemplateAddButton = nullptr;
    releaseWatermarkTemplateBindings();
    m_watermarkTemplates.clear();
    m_watermarkAngleEditor = nullptr;
    m_watermarkGapEditor = nullptr;
    m_watermarkOpacityEditor = {};
    m_spotlightOpacityEditor = {};

    m_registeredComponents.clear();
    m_shapeEntries.clear();
    m_highlightEntries.clear();
    m_brushHighlightEntries.clear();
    m_arrowEntries.clear();
    m_distanceEntries.clear();
    m_angleEntries.clear();
    m_bracketEntries.clear();
    m_textEntries.clear();
    m_sequenceNumberEntries.clear();
    m_watermarkEntries.clear();
    m_toolbarSpacingItems.clear();
}

void ScreenshotToolPaletteStyleControls::discardBindingsExcept(int destinationTool,
                                                               QWidget* destinationControls) {
    releaseControlCallbacksExcept(destinationControls);
    using Tool = ScreenshotToolPalette::Tool;
    const Tool destination = static_cast<Tool>(destinationTool);
    const bool keepShape = destination == Tool::Shape || destination == Tool::SpeechBubble ||
                           destination == Tool::Line || destination == Tool::Brush;
    const bool keepArrow = destination == Tool::Arrow;
    const bool keepDistance = destination == Tool::Distance;
    const bool keepAngle = destination == Tool::Angle;
    const bool keepBracket = destination == Tool::Bracket;
    const bool keepMagnifier = destination == Tool::Magnifier;
    const bool keepRectangleHighlight = destination == Tool::RectangleHighlight;
    const bool keepBrushHighlight = destination == Tool::BrushHighlight;
    const bool keepSpotlight = destination == Tool::Spotlight;
    const bool keepText = destination == Tool::Text;
    const bool keepSequenceNumber = destination == Tool::SequenceNumber;
    const bool keepFilter = destination == Tool::RectangleFilter ||
                            destination == Tool::AutoFilter || destination == Tool::BrushFilter;
    const bool keepEraser = ScreenshotToolPalette::isEraserVariant(destination);
    const bool keepWatermark = destination == Tool::Watermark;

    const auto resetUnless = [](bool keep, auto& editor) {
        if (!keep) {
            editor.reset();
        }
    };
    resetUnless(keepShape, m_shapeStrokeWidthEditor);
    resetUnless(keepShape, m_shapeStrokeEditor);
    resetUnless(keepShape, m_shapeFillEditor);
    resetUnless(keepRectangleHighlight, m_highlightColorEditor);
    resetUnless(keepSpotlight, m_spotlightColorEditor);
    if (destination != Tool::ImageCrop) {
        m_cropColor.reset();
        m_cropStyle = {};
        m_cropSize = {};
    }
    resetUnless(keepRectangleHighlight || keepBrushHighlight, m_highlightStrokeEditor);
    resetUnless(keepBrushHighlight, m_brushHighlightColorEditor);
    resetUnless(keepRectangleHighlight || keepBrushHighlight, m_brushHighlightStrokeWidthEditor);
    resetUnless(keepFilter, m_brushFilterStrokeWidthEditor);
    resetUnless(keepFilter, m_filterColorEditor);
    resetUnless(keepEraser, m_brushEraserStrokeWidthEditor);
    resetUnless(keepDistance, m_distanceColorEditor);
    resetUnless(keepDistance, m_distanceWidthEditor);
    resetUnless(keepDistance, m_distanceEndpointEditor);
    resetUnless(keepDistance, m_distanceUnitEditor);
    resetUnless(keepMagnifier, m_magnifierColorEditor);
    resetUnless(keepMagnifier, m_magnifierWidthEditor);
    resetUnless(keepMagnifier, m_magnifierLeaderEditor);
    if (!keepMagnifier) {
        m_magnifierShapeGroup = nullptr;
        m_magnifierFactorEditor = nullptr;
        m_magnifierArrowRatioEditor = nullptr;
        m_magnifierCornerRadiusEditor = nullptr;
        m_magnifierConnectionGroup = nullptr;
        m_magnifierSharpToggle = nullptr;
        m_magnifierSourceOutlineToggle = nullptr;
    }
    resetUnless(keepAngle, m_angleColorEditor);
    if (!keepBracket)
        m_symbolTypeGroup = nullptr;
    resetUnless(keepBracket, m_bracketColorEditor);
    resetUnless(keepAngle, m_angleWidthEditor);
    resetUnless(keepBracket, m_bracketWidthEditor);
    resetUnless(keepBracket, m_symbolSizeEditor);
    resetUnless(keepArrow, m_arrowStrokeWidthEditor);
    resetUnless(keepArrow, m_arrowStrokeEditor);
    resetUnless(keepArrow, m_arrowOutlineEditor);
    resetUnless(keepArrow, m_startArrowheadEditor);
    resetUnless(keepArrow, m_arrowShaftEditor);
    resetUnless(keepArrow, m_endArrowheadEditor);
    resetUnless(keepText, m_textColorEditor);
    resetUnless(keepText, m_textFontEditor);
    resetUnless(keepText, m_textEmphasisEditor);
    resetUnless(keepText, m_textStrokeEditor);
    resetUnless(keepText, m_textFillEditor);
    resetUnless(keepText, m_textAlignmentEditor);
    resetUnless(keepSequenceNumber, m_sequenceNumberColorEditor);
    resetUnless(keepSequenceNumber, m_sequenceNumberFillEditor);
    resetUnless(keepSequenceNumber, m_sequenceNumberFontEditor);
    resetUnless(keepWatermark, m_watermarkColorEditor);
    resetUnless(keepWatermark, m_watermarkFontEditor);
    resetUnless(keepWatermark, m_watermarkEmphasisEditor);
    resetUnless(keepWatermark, m_watermarkAlignmentEditor);
    m_parkedEditors.clear();

    if (destination != Tool::Shape && destination != Tool::SpeechBubble) {
        m_shapeControlsContainer = nullptr;
        m_shapeButtonGroup = nullptr;
    }
    if (destination != Tool::Shape && destination != Tool::SpeechBubble && !keepSpotlight) {
        m_cornerRadiusEditor = nullptr;
    }
    if (!keepSpotlight) {
        m_spotlightShapeControlsContainer = nullptr;
        m_spotlightShapeButtonGroup = nullptr;
    }
    if (destination != Tool::Line) {
        m_lineTypeButtonGroup = nullptr;
    }
    if (destination != Tool::Brush) {
        m_brushModeButtonGroup = nullptr;
    }
    if (!keepDistance) {
        m_distanceValueInput = nullptr;
        m_distanceDecimalsEditor = {};
        m_distanceScaleEditor = nullptr;
    }
    if (!keepAngle) {
        m_angleTypeGroup = nullptr;
        m_angleUnitGroup = nullptr;
        m_angleDecimalsEditor = {};
    }
    if (!keepArrow) {
        m_arrowRatioEditor = nullptr;
        m_arrowTypeButtonGroup = nullptr;
    }
    if (!keepText) {
        m_textCornerRadiusEditor = nullptr;
    }
    if (!keepSequenceNumber) {
        m_sequenceNumberTypeControlsContainer = nullptr;
        m_sequenceNumberTypeButtonGroup = nullptr;
        m_sequenceNumberNumericTypeControlsContainer = nullptr;
        m_sequenceNumberNumericTypeButtonGroup = nullptr;
        m_sequenceNumberEditor = nullptr;
    }
    if (!keepWatermark) {
        releaseWatermarkTemplateBindings();
        m_watermarkColorPreviewPending = false;
        m_watermarkTextEdit = nullptr;
        m_watermarkTextPopover.clear();
        m_watermarkTextEditor.clear();
        m_watermarkTemplateSelect = nullptr;
        m_watermarkTemplateView = nullptr;
        m_watermarkTemplateEmptyLabel = nullptr;
        m_watermarkTemplateAddButton = nullptr;
        m_watermarkAngleEditor = nullptr;
        m_watermarkGapEditor = nullptr;
        m_watermarkOpacityEditor = {};
    }
    if (!keepSpotlight) {
        m_spotlightOpacityEditor = {};
    }

    rebuildRegisteredComponents();

    m_toolbarSpacingItems.erase(
        std::remove_if(m_toolbarSpacingItems.begin(), m_toolbarSpacingItems.end(),
                       [destinationControls](const ToolbarSpacingItem& item) {
                           return destinationControls == nullptr || item.owner == nullptr ||
                                  (item.owner != destinationControls &&
                                   !destinationControls->isAncestorOf(item.owner));
                       }),
        m_toolbarSpacingItems.end());
}

void ScreenshotToolPaletteStyleControls::releaseWatermarkTemplateBindings() {
    delete m_watermarkTemplateCallbackContext.data();
    m_watermarkTemplateCallbackContext.clear();
    m_createWatermarkTemplateModal = nullptr;
    m_createWatermarkTemplateNameItem = nullptr;
    m_createWatermarkTemplateValueItem = nullptr;
    m_createWatermarkTemplateAlert = nullptr;
    m_deleteWatermarkTemplateModal = nullptr;
    m_deleteWatermarkTemplateName.clear();
}

int ScreenshotToolPaletteStyleControls::spacerReferenceWidth(const QSpacerItem* spacer) const {
    if (spacer == nullptr) {
        return 0;
    }
    for (const ToolbarSpacingItem& item : m_toolbarSpacingItems) {
        if (item.item == spacer) {
            return item.baseSpacing;
        }
    }
    return 0;
}

void ScreenshotToolPaletteStyleControls::setCreationStyleDefaults(
    const SnowCanvasStyleDefaults& defaults) {
    const SnowCanvasWatermarkConfig watermark = m_state.m_watermarkConfig;
    const SnowCanvasSpotlightConfig spotlight = m_state.spotlightConfig;
    auto effective = defaults;
    if (m_sharedCreationColor)
        snowCanvasSetCreationColor(effective, *m_sharedCreationColor);
    m_state.reset(effective);
    m_state.m_watermarkConfig = watermark;
    m_state.spotlightConfig = spotlight;
    updateSpotlightShapeControls();
    updateRectangleStyleControls();
    updateArrowStyleControls();
    updateDistanceStyleControls();
    updateAngleStyleControls();
    updateBracketStyleControls();
    updateHighlightStyleControls();
    updateBrushHighlightStyleControls();
    updateBrushEraserStrokeWidthControls(m_state.brushEraserStyle.strokeWidth);
    updateTextStyleControls();
    updateSequenceNumberStyleControls();
}

void ScreenshotToolPaletteStyleControls::setDistanceControlsActive(bool active) {
    m_state.distanceControlsActive = active;
}

void ScreenshotToolPaletteStyleControls::setAngleControlsActive(bool active) {
    m_state.angleControlsActive = active;
}

void ScreenshotToolPaletteStyleControls::setBracketControlsActive(bool active) {
    m_state.bracketControlsActive = active;
}

bool ScreenshotToolPaletteStyleControls::canCycleDistanceUnit() const {
    return m_distanceUnitEditor && m_distanceUnitEditor->canCycleUnit();
}

bool ScreenshotToolPaletteStyleControls::cycleDistanceUnit() {
    return m_distanceUnitEditor && m_distanceUnitEditor->cycleUnit();
}

bool ScreenshotToolPaletteStyleControls::handleDistanceWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0)
        return false;
    if (position.isOver(m_distanceValueInput)) {
        if (m_distanceValueInput->isEnabled()) {
            if (direction > 0)
                m_distanceValueInput->stepUp();
            else
                m_distanceValueInput->stepDown();
        }
        return true;
    }
    if (position.isOver(m_distanceScaleEditor) && m_distanceScaleEditor->isEnabled()) {
        setDistanceEndpointScale(m_state.distanceStyle.endpointScale +
                                 (direction > 0 ? 0.1 : -0.1));
        return true;
    }
    return false;
}

void ScreenshotToolPaletteStyleControls::setArrowControlsActive(bool active) {
    if (m_state.m_arrowControlsActive == active) {
        return;
    }
    m_state.m_arrowControlsActive = active;
}

void ScreenshotToolPaletteStyleControls::setSpeechBubbleControlsActive(bool active) {
    if (m_state.m_speechBubbleControlsActive == active)
        return;
    m_state.m_speechBubbleControlsActive = active;
    updateRectangleStyleControls();
}

void ScreenshotToolPaletteStyleControls::setLineControlsActive(bool active) {
    if (m_state.m_lineControlsActive == active) {
        return;
    }
    m_state.m_lineControlsActive = active;
    updateRectangleOnlyControlsVisibility();
    if (active) {
        updateRectangleStyleControls();
    }
}

void ScreenshotToolPaletteStyleControls::setBrushControlsActive(bool active) {
    if (m_state.m_brushControlsActive == active) {
        return;
    }
    m_state.m_brushControlsActive = active;
    updateRectangleOnlyControlsVisibility();
    if (active) {
        updateRectangleStyleControls();
    }
}

void ScreenshotToolPaletteStyleControls::setHighlightControlsActive(bool active) {
    if (m_state.m_highlightControlsActive == active) {
        return;
    }
    m_state.m_highlightControlsActive = active;
    updateHighlightStyleControls();
}

void ScreenshotToolPaletteStyleControls::setBrushHighlightControlsActive(bool active) {
    if (m_state.m_brushHighlightControlsActive == active) {
        return;
    }
    m_state.m_brushHighlightControlsActive = active;
    updateBrushHighlightStyleControls();
}

void ScreenshotToolPaletteStyleControls::setTextControlsActive(bool active) {
    if (m_state.m_textControlsActive == active) {
        return;
    }
    if (!active) {
        clearTextStylePopupInteractions();
    }
    m_state.m_textControlsActive = active;
}

void ScreenshotToolPaletteStyleControls::beginTextStylePopupInteraction(QObject* popup) {
    if (popup == nullptr || m_openTextStylePopups.contains(popup)) {
        return;
    }
    const bool wasEmpty = m_openTextStylePopups.isEmpty();
    m_openTextStylePopups.insert(popup);
    if (wasEmpty && m_callbacks.textStylePopupInteractionBegan) {
        m_callbacks.textStylePopupInteractionBegan();
    }
}

void ScreenshotToolPaletteStyleControls::endTextStylePopupInteraction(QObject* popup) {
    if (popup == nullptr || !m_openTextStylePopups.remove(popup)) {
        return;
    }
    if (m_openTextStylePopups.isEmpty() && m_callbacks.textStylePopupInteractionEnded) {
        m_callbacks.textStylePopupInteractionEnded();
    }
}

void ScreenshotToolPaletteStyleControls::clearTextStylePopupInteractions() {
    if (m_openTextStylePopups.isEmpty()) {
        return;
    }
    const QSet<QObject*> openPopups = m_openTextStylePopups;
    for (QObject* popup : openPopups) {
        if (auto* picker = qobject_cast<adqt::widgets::AdColorPicker*>(popup)) {
            picker->setPopupVisible(false);
        } else if (auto* select = qobject_cast<adqt::widgets::AdSelect*>(popup)) {
            select->setPopupVisible(false);
        } else if (auto* popover = qobject_cast<adqt::widgets::AdPopover*>(popup)) {
            popover->hide();
        }
    }
    if (m_openTextStylePopups.isEmpty()) {
        return;
    }
    m_openTextStylePopups.clear();
    if (m_callbacks.textStylePopupInteractionEnded) {
        m_callbacks.textStylePopupInteractionEnded();
    }
}

ScreenshotToolPaletteNumericSliderConfig
ScreenshotToolPaletteStyleControls::numericSlider(NumericProperty property, const char* label,
                                                  double minimum, double maximum, double step,
                                                  std::function<void(double)> commit) {
    ScreenshotToolPaletteNumericSliderConfig config;
    config.label = label;
    config.minimum = minimum;
    config.maximum = maximum;
    config.step = step;
    config.preview = [this, property](double value) {
        return !m_callbacks.previewStyleEdit ||
               m_callbacks.previewStyleEdit(numericStyleEdit(property, value));
    };
    config.finishPreview = m_callbacks.finishStylePreview;
    config.cancelPreview = m_callbacks.cancelStylePreview;
    config.commit = std::move(commit);
    config.wheel = m_callbacks.numericSliderWheel;
    if (property == NumericProperty::TextFontSize || property == NumericProperty::TextRadius ||
        property == NumericProperty::DistanceWidth || property == NumericProperty::DistanceScale) {
        config.popupInteractionChanged = [this](adqt::widgets::AdPopover* popup, bool opening) {
            if (opening)
                beginTextStylePopupInteraction(popup);
            else
                endTextStylePopupInteraction(popup);
        };
    }
    return config;
}

SnowCanvasStyleEdit ScreenshotToolPaletteStyleControls::numericStyleEdit(NumericProperty property,
                                                                         double value) {
    const auto target = [](bool selected) {
        return selected ? SnowCanvasStyleEditTarget::Selection
                        : SnowCanvasStyleEditTarget::Creation;
    };
    const SnowCanvasCornerRadii radii{value, value, value, value};
    switch (property) {
    case NumericProperty::ShapeWidth:
    case NumericProperty::BrushHighlightWidth: {
        const auto kind = property == NumericProperty::ShapeWidth
                              ? activeShapeKind()
                              : SnowCanvasShapeKind::PenHighlight;
        auto style = property == NumericProperty::ShapeWidth ? activeShapeStyle().rectangleStyle()
                                                             : m_state.m_brushHighlightStyle;
        style.strokeWidth = value;
        return SnowCanvasShapeEdit{style, SnowCanvasShapeStylePropertyStrokeWidth, kind};
    }
    case NumericProperty::ShapeRadius: {
        const bool spotlight = m_spotlightShapeButtonGroup != nullptr;
        auto style = activeShapeStyle().rectangleStyle();
        style.cornerRadii = radii;
        return SnowCanvasShapeEdit{style, SnowCanvasShapeStylePropertyCornerRadius,
                                   spotlight ? SnowCanvasShapeKind::Spotlight : activeShapeKind()};
    }
    case NumericProperty::ArrowWidth:
    case NumericProperty::ArrowScale: {
        auto style = shapeStyleFromArrowStyle(m_state.m_arrowStyle);
        if (property == NumericProperty::ArrowScale) {
            style.arrowRatio = value;
            return SnowCanvasShapeEdit{style, SnowCanvasShapeStylePropertyArrowRatio,
                                       SnowCanvasShapeKind::Arrow};
        }
        style.strokeWidth = value;
        return SnowCanvasShapeEdit{style, SnowCanvasShapeStylePropertyStrokeWidth,
                                   SnowCanvasShapeKind::Arrow};
    }
    case NumericProperty::MagnifierWidth:
    case NumericProperty::MagnifierRadius:
    case NumericProperty::MagnifierFactor:
    case NumericProperty::MagnifierArrowScale: {
        auto style = m_state.magnifierStyle;
        quint32 field = SnowCanvasMagnifierStylePropertyStrokeWidth;
        if (property == NumericProperty::MagnifierRadius) {
            style.cornerRadii = radii;
            field = SnowCanvasMagnifierStylePropertyCornerRadius;
        } else if (property == NumericProperty::MagnifierFactor) {
            style.factor = value;
            field = SnowCanvasMagnifierStylePropertyFactor;
        } else if (property == NumericProperty::MagnifierArrowScale) {
            style.arrowRatio = value;
            field = SnowCanvasMagnifierStylePropertyArrowRatio;
        } else {
            style.strokeWidth = value;
        }
        return SnowCanvasMagnifierEdit{style, field, target(m_state.showingSelectedMagnifier)};
    }
    case NumericProperty::SymbolWidth: {
        auto style = m_state.bracketStyle;
        style.symbolWidth = value;
        return SnowCanvasBracketStyleEdit{style,
                                          bracketProperty(SnowCanvasBracketStyleProperty::Width),
                                          target(m_state.showingSelectedBracket)};
    }
    case NumericProperty::BracketWidth: {
        auto style = m_state.bracketStyle;
        style.strokeWidth = value;
        return SnowCanvasBracketStyleEdit{
            style, bracketProperty(SnowCanvasBracketStyleProperty::StrokeWidth),
            target(m_state.showingSelectedBracket)};
    }
    case NumericProperty::AngleWidth: {
        auto style = m_state.angleStyle;
        style.strokeWidth = value;
        return SnowCanvasAngleStyleEdit{style,
                                        angleProperty(SnowCanvasAngleStyleProperty::StrokeWidth),
                                        target(m_state.showingSelectedAngle)};
    }
    case NumericProperty::DistanceWidth:
    case NumericProperty::DistanceScale: {
        auto style = m_state.distanceStyle;
        if (property == NumericProperty::DistanceScale) {
            style.endpointScale = value;
            return SnowCanvasDistanceEdit{style, SnowCanvasDistanceStylePropertyEndpointScale};
        }
        style.strokeWidth = value;
        return SnowCanvasDistanceEdit{style, SnowCanvasDistanceStylePropertyStrokeWidth};
    }
    case NumericProperty::TextFontSize:
    case NumericProperty::TextRadius: {
        auto style = m_state.m_textStyle.textStyle();
        if (property == NumericProperty::TextRadius) {
            style.cornerRadii = radii;
            return SnowCanvasTextEdit{style, SnowCanvasTextStyleMixedCornerRadii};
        }
        style.fontSize = value;
        return SnowCanvasTextEdit{style, SnowCanvasTextStyleMixedFontSize};
    }
    case NumericProperty::SequenceFontSize: {
        auto style = m_state.m_sequenceNumberStyle;
        style.fontSize = value;
        return SnowCanvasSerialNumberEdit{style, SnowCanvasSerialNumberStyleMixedFontSize};
    }
    case NumericProperty::BrushFilterWidth: {
        auto style = m_state.brushFilterStyle;
        style.strokeWidth = value;
        return SnowCanvasFilterEdit{style, SnowCanvasFilterStylePropertyStrokeWidth, true};
    }
    case NumericProperty::BrushEraserWidth:
        return SnowCanvasBrushEraserEdit{SnowCanvasBrushEraserStyle{value}};
    case NumericProperty::WatermarkFontSize:
    case NumericProperty::WatermarkAngle:
    case NumericProperty::WatermarkSpacing: {
        auto style = m_state.m_watermarkConfig;
        quint32 field = SnowCanvasWatermarkFontSize;
        if (property == NumericProperty::WatermarkAngle) {
            style.angle = value;
            field = SnowCanvasWatermarkAngle;
        } else if (property == NumericProperty::WatermarkSpacing) {
            style.gap = value;
            field = SnowCanvasWatermarkGap;
        } else {
            style.fontSize = value;
        }
        return SnowCanvasWatermarkEdit{style, field};
    }
    }
    Q_UNREACHABLE();
}

bool ScreenshotToolPaletteStyleControls::handleSymbolSizeWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (!m_state.bracketControlsActive || !m_symbolSizeEditor ||
        !m_symbolSizeEditor->rootWidget()->isEnabled() ||
        !position.isOver(m_symbolSizeEditor->summary()))
        return false;
    if (const auto next = snowCanvasSteppedSymbolWidth(m_state.bracketStyle.symbolWidth, direction))
        setSymbolWidth(*next);
    return true;
}

bool ScreenshotToolPaletteStyleControls::handleAngleStrokeWidthWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0 || !m_angleWidthEditor || !position.isOver(m_angleWidthEditor->summary()))
        return false;
    setAngleStrokeWidth(m_state.angleStyle.strokeWidth + (direction > 0 ? 1.0 : -1.0));
    return true;
}

bool ScreenshotToolPaletteStyleControls::stepStrokeWidth(int direction) {
    if (m_state.bracketControlsActive) {
        if (direction == 0)
            return false;
        setBracketStrokeWidth(m_state.bracketStyle.strokeWidth + (direction > 0 ? 1.0 : -1.0));
        return true;
    }
    if (m_state.angleControlsActive)
        return false;
    if (m_state.m_brushHighlightControlsActive) {
        if (direction == 0) {
            return false;
        }
        setBrushHighlightStrokeWidth(m_state.m_brushHighlightStyle.strokeWidth +
                                     (direction > 0 ? 1.0 : -1.0));
        return true;
    }

    if (m_state.distanceControlsActive) {
        if (direction == 0)
            return false;
        setDistanceStrokeWidth(m_state.distanceStyle.strokeWidth + (direction > 0 ? 1.0 : -1.0));
        return true;
    }
    if (m_state.m_arrowControlsActive) {
        if (direction == 0) {
            return false;
        }

        const double strokeWidth =
            std::clamp(m_state.m_arrowStyle.strokeWidth + (direction > 0 ? 1.0 : -1.0), 1.0, 72.0);
        if (qFuzzyCompare(strokeWidth + 1.0, m_state.m_arrowStyle.strokeWidth + 1.0) &&
            !hasMixedProperty(SnowCanvasShapeStylePropertyStrokeWidth)) {
            return true;
        }

        setArrowStrokeWidth(strokeWidth);
        return true;
    }

    if (direction == 0)
        return false;
    setStrokeWidth(activeShapeStyle().strokeWidth() + (direction > 0 ? 1.0 : -1.0));
    return true;
}

bool ScreenshotToolPaletteStyleControls::stepTextFontSize(int direction) {
    if (direction == 0)
        return false;
    setTextFontSize(m_state.m_textStyle.textStyle().fontSize + (direction > 0 ? 1.0 : -1.0));
    return true;
}

bool ScreenshotToolPaletteStyleControls::handleArrowRatioWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0 || !position.isOver(m_arrowRatioEditor)) {
        return false;
    }
    const int tenths = qRound(m_state.m_arrowStyle.arrowRatio * 10.0);
    setArrowRatio(std::clamp(tenths + (direction > 0 ? 1 : -1), 5, 30) / 10.0);
    return true;
}

bool ScreenshotToolPaletteStyleControls::handleCornerRadiusWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0 || !position.isOver(m_cornerRadiusEditor)) {
        return false;
    }
    // Consume the wheel here so it cannot fall through to the stroke width.
    if (!m_cornerRadiusEditor->isEnabled())
        return true;

    const int current = m_spotlightShapeButtonGroup != nullptr
                            ? qRound(m_state.spotlightCornerRadii.topLeft)
                            : activeShapeStyle().cornerRadius();
    setCornerRadius(current + (direction > 0 ? 1 : -1));
    return true;
}

bool ScreenshotToolPaletteStyleControls::handleArrowOutlineWidthWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0 || m_arrowOutlineEditor == nullptr ||
        !position.isOver(m_arrowOutlineEditor->picker())) {
        return false;
    }
    setArrowOutlineWidth(m_state.m_arrowStyle.arrowOutlineWidth + (direction > 0 ? 1.0 : -1.0));
    return true;
}

bool ScreenshotToolPaletteStyleControls::handleTextStrokeWidthWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0 || m_textStrokeEditor == nullptr ||
        !position.isOver(m_textStrokeEditor->picker())) {
        return false;
    }
    setTextStrokeWidth(m_state.m_textStyle.textStyle().strokeWidth + (direction > 0 ? 1.0 : -1.0));
    return true;
}

bool ScreenshotToolPaletteStyleControls::handleTextCornerRadiusWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0 || !position.isOver(m_textCornerRadiusEditor)) {
        return false;
    }

    setTextCornerRadius(qRound(m_state.m_textStyle.textStyle().cornerRadii.topLeft) +
                        (direction > 0 ? 1 : -1));
    return true;
}

bool ScreenshotToolPaletteStyleControls::handleSequenceNumberWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0) {
        return false;
    }
    if (position.isOver(m_sequenceNumberEditor) && m_sequenceNumberEditor->isEnabled()) {
        bool valid = false;
        const qint64 editedNumber = m_sequenceNumberEditor->text().toLongLong(&valid);
        const qint64 number =
            valid && editedNumber >= 0 ? editedNumber : m_state.m_sequenceNumberStyle.number;
        const qint64 nextNumber =
            direction > 0 ? (number < std::numeric_limits<qint64>::max() ? number + 1 : number)
                          : std::max<qint64>(0, number - 1);
        setSequenceNumber(nextNumber);
        updateSequenceNumberStyleControls(SequenceNumberValueRefresh);
        return true;
    }
    if (m_sequenceNumberFontEditor != nullptr &&
        position.isOver(m_sequenceNumberFontEditor->sizeSummary())) {
        setSequenceNumberFontSize(m_state.m_sequenceNumberStyle.fontSize +
                                  (direction > 0 ? 1.0 : -1.0));
        return true;
    }
    return false;
}

bool ScreenshotToolPaletteStyleControls::handleWatermarkWheel(
    const ScreenshotToolPaletteWheelPosition& position, int direction) {
    if (direction == 0) {
        return false;
    }
    if (position.isOver(m_watermarkAngleEditor)) {
        setWatermarkAngle(qBound(-90.0,
                                 static_cast<double>(qRound(m_state.m_watermarkConfig.angle)) +
                                     (direction > 0 ? 1.0 : -1.0),
                                 90.0));
        return true;
    }
    if (position.isOver(m_watermarkGapEditor)) {
        setWatermarkGap(qBound(10.0,
                               static_cast<double>(qRound(m_state.m_watermarkConfig.gap)) +
                                   (direction > 0 ? 1.0 : -1.0),
                               200.0));
        return true;
    }
    if (m_watermarkOpacityEditor.slider != nullptr &&
        (position.isOver(m_watermarkOpacityEditor.icon) ||
         position.isOver(m_watermarkOpacityEditor.slider))) {
        const int current = qRound(m_watermarkOpacityEditor.slider->value());
        m_watermarkOpacityEditor.slider->setValue(
            std::clamp(current + (direction > 0 ? 5 : -5), 0, 100));
        return true;
    }
    return stepWatermarkFontSize(direction);
}

bool ScreenshotToolPaletteStyleControls::stepWatermarkFontSize(int direction) {
    if (direction == 0 || !std::isfinite(m_state.m_watermarkConfig.fontSize)) {
        return false;
    }

    setWatermarkFontSize(
        std::clamp(m_state.m_watermarkConfig.fontSize + (direction > 0 ? 1.0 : -1.0),
                   kMinWatermarkFontSize, kMaxWatermarkFontSize));
    return true;
}

SnowCanvasShapeStyle ScreenshotToolPaletteStyleControls::rectangleStyle() const {
    return m_state.m_rectangleStyle.rectangleStyle();
}

ScreenshotToolPaletteRectangleStyleModel& ScreenshotToolPaletteStyleControls::activeShapeStyle() {
    return m_state.m_highlightControlsActive      ? m_state.m_highlightStyle
           : m_state.m_brushControlsActive        ? m_state.m_brushStyle
           : m_state.m_lineControlsActive         ? m_state.m_lineStyle
           : m_state.m_speechBubbleControlsActive ? m_state.m_speechBubbleStyle
                                                  : m_state.m_rectangleStyle;
}

const ScreenshotToolPaletteRectangleStyleModel&
ScreenshotToolPaletteStyleControls::activeShapeStyle() const {
    return m_state.m_highlightControlsActive      ? m_state.m_highlightStyle
           : m_state.m_brushControlsActive        ? m_state.m_brushStyle
           : m_state.m_lineControlsActive         ? m_state.m_lineStyle
           : m_state.m_speechBubbleControlsActive ? m_state.m_speechBubbleStyle
                                                  : m_state.m_rectangleStyle;
}

ScreenshotToolPaletteRectangleStyleModel&
ScreenshotToolPaletteStyleControls::activeCreationShapeStyle() {
    return m_state.m_highlightControlsActive      ? m_state.m_creationHighlightStyle
           : m_state.m_brushControlsActive        ? m_state.m_creationBrushStyle
           : m_state.m_lineControlsActive         ? m_state.m_creationLineStyle
           : m_state.m_speechBubbleControlsActive ? m_state.m_creationSpeechBubbleStyle
                                                  : m_state.m_creationRectangleStyle;
}

SnowCanvasShapeKind ScreenshotToolPaletteStyleControls::activeShapeKind() const {
    return m_state.m_highlightControlsActive      ? SnowCanvasShapeKind::RectangleHighlight
           : m_state.m_brushControlsActive        ? SnowCanvasShapeKind::FreeDraw
           : m_state.m_lineControlsActive         ? SnowCanvasShapeKind::Line
           : m_state.m_speechBubbleControlsActive ? SnowCanvasShapeKind::SpeechBubble
                                                  : SnowCanvasShapeKind::Rectangle;
}

SnowCanvasStyleDefaults ScreenshotToolPaletteStyleControls::creationStyleDefaults() const {
    SnowCanvasStyleDefaults defaults = m_defaults;
    defaults.rectangle = m_state.m_creationRectangleStyle.rectangleStyle();
    defaults.speechBubble = m_state.m_creationSpeechBubbleStyle.rectangleStyle();
    defaults.line = m_state.m_creationLineStyle.rectangleStyle();
    defaults.freeDraw = m_state.m_creationBrushStyle.rectangleStyle();
    defaults.rectangleHighlight = m_state.m_creationHighlightStyle.rectangleStyle();
    defaults.penHighlight = m_state.m_creationBrushHighlightStyle;
    defaults.arrow.stroke = m_state.m_creationArrowStyle.stroke;
    defaults.arrow.strokeWidth = m_state.m_creationArrowStyle.strokeWidth;
    defaults.arrow.startArrowhead = m_state.m_creationArrowStyle.startArrowhead;
    defaults.arrow.endArrowhead = m_state.m_creationArrowStyle.endArrowhead;
    defaults.arrow.strokeStyle = m_state.m_creationArrowStyle.strokeStyle;
    defaults.arrow.strokeRenderingStyle = m_state.m_creationArrowStyle.strokeRenderingStyle;
    defaults.arrow.arrowType = m_state.m_creationArrowStyle.arrowType;
    defaults.arrow.arrowShaftType = m_state.m_creationArrowStyle.arrowShaftType;
    defaults.arrow.arrowRatio = m_state.m_creationArrowStyle.arrowRatio;
    defaults.arrow.arrowOutlineColor = m_state.m_creationArrowStyle.arrowOutlineColor;
    defaults.arrow.arrowOutlineWidth = m_state.m_creationArrowStyle.arrowOutlineWidth;
    defaults.distance = m_state.creationDistanceStyle;
    defaults.angle = m_state.creationAngleStyle;
    defaults.bracket = m_state.creationBracketStyle;
    defaults.magnifier = m_state.creationMagnifierStyle;
    defaults.bound = m_state.boundCreationStyles;
    defaults.text = m_state.m_creationTextStyle.textStyle();
    defaults.serialNumber = m_state.m_creationSequenceNumberStyle;
    defaults.rectangleFilter = m_state.creationRectangleFilterStyle;
    defaults.penFilter = m_state.creationBrushFilterStyle;
    defaults.brushEraser = m_state.creationBrushEraserStyle;
    defaults.watermark = m_state.creationWatermarkConfig;
    defaults.spotlight = m_state.creationSpotlightConfig;
    defaults.spotlightShape = m_state.creationSpotlightShape;
    defaults.spotlightCornerRadii = m_state.creationSpotlightCornerRadii;
    if (m_sharedCreationColor)
        snowCanvasSetCreationColor(defaults, *m_sharedCreationColor);
    return defaults;
}

void ScreenshotToolPaletteStyleControls::rememberStyleEdit(const SnowCanvasStyleEdit& edit) {
    auto defaults = creationStyleDefaults();
    snowCanvasMergeStyleEdit(defaults, edit);
    if (const auto* serial = std::get_if<SnowCanvasSerialNumberEdit>(&edit);
        serial != nullptr && (serial->properties & SnowCanvasSerialNumberStyleMixedNumber) != 0 &&
        m_state.m_styleSource != SnowCanvasStyleToolbarSource::SelectedSerialNumber) {
        // Standalone palettes retain their current sequence value. Bound palettes
        // receive the selected number's successor from the runtime on deselection.
        defaults.serialNumber.number = serial->style.number;
    }
    rememberCreationStyleDefaults(defaults);
    if (m_sharedCreationColor) {
        const auto color = snowCanvasCreationColorEdit(edit);
        setSharedCreationColor(color && color->isValid() ? color : m_sharedCreationColor);
    }
}

void ScreenshotToolPaletteStyleControls::rememberTextAndArrowCreationStyles(
    const SnowCanvasStyleDefaults& defaults) {
    const ScreenshotToolPaletteStyleState remembered(defaults);
    m_state.boundCreationStyles = remembered.boundCreationStyles;
    m_state.m_creationTextStyle = remembered.m_creationTextStyle;
    m_state.m_creationArrowStyle = remembered.m_creationArrowStyle;
}

void ScreenshotToolPaletteStyleControls::rememberCreationStyleDefaults(
    const SnowCanvasStyleDefaults& defaults) {
    const ScreenshotToolPaletteStyleState remembered(defaults);
    m_state.m_creationRectangleStyle = remembered.m_creationRectangleStyle;
    m_state.m_creationSpeechBubbleStyle = remembered.m_creationSpeechBubbleStyle;
    m_state.m_creationLineStyle = remembered.m_creationLineStyle;
    m_state.m_creationBrushStyle = remembered.m_creationBrushStyle;
    m_state.m_creationHighlightStyle = remembered.m_creationHighlightStyle;
    m_state.m_creationBrushHighlightStyle = remembered.m_creationBrushHighlightStyle;
    m_state.m_creationArrowStyle = remembered.m_creationArrowStyle;
    m_state.creationDistanceStyle = remembered.creationDistanceStyle;
    m_state.creationAngleStyle = remembered.creationAngleStyle;
    m_state.creationBracketStyle = remembered.creationBracketStyle;
    m_state.creationMagnifierStyle = remembered.creationMagnifierStyle;
    m_state.boundCreationStyles = remembered.boundCreationStyles;
    m_state.m_creationTextStyle = remembered.m_creationTextStyle;
    m_state.m_creationSequenceNumberStyle = remembered.m_creationSequenceNumberStyle;
    m_state.creationRectangleFilterStyle = remembered.creationRectangleFilterStyle;
    m_state.creationBrushFilterStyle = remembered.creationBrushFilterStyle;
    m_state.creationBrushEraserStyle = remembered.creationBrushEraserStyle;
    m_state.creationWatermarkConfig = defaults.watermark;
    m_state.creationSpotlightConfig = defaults.spotlight;
    m_state.creationSpotlightShape = defaults.spotlightShape;
    m_state.creationSpotlightCornerRadii = defaults.spotlightCornerRadii;
}

void ScreenshotToolPaletteStyleControls::setSharedCreationColor(
    const std::optional<QColor>& color) {
    if (color && !color->isValid())
        return;
    if (!color && m_sharedCreationColor)
        rememberCreationStyleDefaults(creationStyleDefaults());
    m_sharedCreationColor = color;
    if (!color)
        return;
    const auto defaults = creationStyleDefaults();
    rememberCreationStyleDefaults(defaults);
    using Source = SnowCanvasStyleToolbarSource;
    const auto refresh = [this](auto& displayed, const auto& creation, Source selected) {
        if (m_state.m_styleSource != selected)
            displayed = creation;
    };
    refresh(m_state.m_rectangleStyle, m_state.m_creationRectangleStyle, Source::SelectedRectangle);
    refresh(m_state.m_speechBubbleStyle, m_state.m_creationSpeechBubbleStyle,
            Source::SelectedSpeechBubble);
    refresh(m_state.m_lineStyle, m_state.m_creationLineStyle, Source::SelectedLine);
    refresh(m_state.m_brushStyle, m_state.m_creationBrushStyle, Source::SelectedFreeDraw);
    refresh(m_state.m_highlightStyle, m_state.m_creationHighlightStyle,
            Source::SelectedRectangleHighlight);
    refresh(m_state.m_brushHighlightStyle, m_state.m_creationBrushHighlightStyle,
            Source::SelectedPenHighlight);
    refresh(m_state.m_arrowStyle, m_state.m_creationArrowStyle, Source::SelectedArrow);
    refresh(m_state.distanceStyle, m_state.creationDistanceStyle, Source::SelectedDistance);
    refresh(m_state.angleStyle, m_state.creationAngleStyle, Source::SelectedAngle);
    refresh(m_state.bracketStyle, m_state.creationBracketStyle, Source::SelectedBracket);
    refresh(m_state.magnifierStyle, m_state.creationMagnifierStyle, Source::SelectedMagnifier);
    refresh(m_state.m_textStyle, m_state.m_creationTextStyle, Source::SelectedText);
    refresh(m_state.m_sequenceNumberStyle, m_state.m_creationSequenceNumberStyle,
            Source::SelectedSerialNumber);
    updateRectangleStyleControls();
    updateArrowStyleControls();
    updateDistanceStyleControls();
    updateAngleStyleControls();
    updateBracketStyleControls();
    updateMagnifierStyleControls();
    updateHighlightStyleControls();
    updateBrushHighlightStyleControls();
    updateTextStyleControls();
    updateSequenceNumberStyleControls();
}

void ScreenshotToolPaletteStyleControls::setRectangleStyle(const SnowCanvasShapeStyle& style) {
    m_state.m_creationRectangleStyle.setRectangleStyle(style);
    m_state.m_rectangleStyle = m_state.m_creationRectangleStyle;
    m_state.m_showingSelectedStyle = false;
    m_state.m_selectedStyleMixed = 0;
    updateRectangleStyleControls();
}

void ScreenshotToolPaletteStyleControls::setWatermarkConfig(const SnowCanvasWatermarkConfig& config,
                                                            bool refreshEditors) {
    m_watermarkColorPreviewPending = false;
    if (m_state.m_watermarkConfig == config && !refreshEditors) {
        return;
    }
    m_state.m_watermarkConfig = config;
    updateWatermarkControls();
    refreshWatermarkTextPreview();
}

void ScreenshotToolPaletteStyleControls::setSpotlightConfig(
    const SnowCanvasSpotlightConfig& config) {
    m_state.spotlightConfig = config;
    updateSpotlightColorControls(config.color);
    if (m_spotlightOpacityEditor.slider != nullptr) {
        const QSignalBlocker blocker(m_spotlightOpacityEditor.slider);
        m_spotlightOpacityEditor.slider->setValue(
            qRound(std::clamp(config.opacity, 0.0, 1.0) * 100.0));
        m_spotlightOpacityEditor.slider->setAccessibleDescription(
            QStringLiteral("%1%").arg(qRound(m_spotlightOpacityEditor.slider->value())));
    }
}

void ScreenshotToolPaletteStyleControls::updateSpotlightColorControls(const QColor& color) {
    if (m_spotlightColorEditor != nullptr) {
        m_spotlightColorEditor->update(color, false);
    }
}

adqt::widgets::AdSlider* ScreenshotToolPaletteStyleControls::spotlightOpacitySlider() const {
    return m_spotlightOpacityEditor.slider;
}

QLabel* ScreenshotToolPaletteStyleControls::spotlightOpacityIcon() const {
    return m_spotlightOpacityEditor.icon;
}

void ScreenshotToolPaletteStyleControls::updateBrushFilterStrokeWidthControls(double width,
                                                                              bool mixed) {
    if (m_brushFilterStrokeWidthEditor != nullptr) {
        m_brushFilterStrokeWidthEditor->update(width, mixed);
    }
}

void ScreenshotToolPaletteStyleControls::refreshToolbarMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    const auto applies = [&metrics](const QWidget* widget) {
        return screenshotToolPaletteMetricsApplyTo(metrics, widget);
    };
    for (const ToolbarSpacingItem& item : m_toolbarSpacingItems) {
        if (item.item == nullptr || !screenshotToolPaletteMetricsApplyTo(metrics, item.owner)) {
            continue;
        }
        item.item->changeSize(qMax(1, qRound(item.baseSpacing * metrics.physicalScale)), 0,
                              QSizePolicy::Fixed, QSizePolicy::Minimum);
    }

    configureScreenshotToolPaletteStyleRadioButtonGroup(m_shapeButtonGroup, metrics);
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_spotlightShapeButtonGroup, metrics);
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_lineTypeButtonGroup, metrics);
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_brushModeButtonGroup, metrics);
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_arrowTypeButtonGroup, metrics);
    configureScreenshotToolPaletteIconNumericValueButton(m_distanceScaleEditor, metrics);
    configureScreenshotToolPaletteSelectEditor(m_distanceDecimalsEditor, metrics);
    configureScreenshotToolPaletteSelectEditor(m_cropStyle, metrics);
    configureScreenshotToolPaletteSliderEditor(m_cropSize, metrics);
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_angleTypeGroup, metrics, true);
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_angleUnitGroup, metrics, true);
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_symbolTypeGroup, metrics);
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_magnifierShapeGroup, metrics);
    configureScreenshotToolPaletteStyleRadioButtonGroup(m_magnifierConnectionGroup, metrics);
    configureScreenshotToolPaletteSelectEditor(m_angleDecimalsEditor, metrics);
    if (applies(m_distanceValueInput)) {
        m_distanceValueInput->setFixedSize(
            qMax(1, qRound(100 * metrics.physicalScale)),
            qMax(1, qRound(metrics.buttonSize * metrics.physicalScale)));
        stampScreenshotToolbarReferenceWidth(m_distanceValueInput, 100);
    }

    for (ScreenshotToolPaletteStyleEditorComponent* component : m_registeredComponents) {
        component->refreshMetrics(metrics);
    }

    if (applies(m_watermarkTextEdit)) {
        m_watermarkTextEdit->setFixedSize(
            qMax(1, qRound(static_cast<qreal>(kWatermarkTextWidth) * metrics.physicalScale)),
            qMax(1, qRound(metrics.buttonSize * metrics.physicalScale)));
        stampScreenshotToolbarReferenceWidth(m_watermarkTextEdit, kWatermarkTextWidth);
    }
    if (applies(m_watermarkTemplateSelect)) {
        m_watermarkTemplateSelect->setFixedWidth(qMax(
            1,
            qRound(static_cast<qreal>(kScreenshotToolPaletteSelectWidth) * metrics.physicalScale)));
        auto selectTokens = m_watermarkTemplateSelect->componentTokens();
        selectTokens.metrics.controlHeight = metrics.buttonSize;
        m_watermarkTemplateSelect->setComponentTokens(selectTokens);
        stampScreenshotToolbarReferenceWidth(m_watermarkTemplateSelect,
                                             kScreenshotToolPaletteSelectWidth);
    }
    configureScreenshotToolPaletteCornerRadiusEditor(m_cornerRadiusEditor, metrics);
    configureScreenshotToolPaletteIconNumericValueButton(m_arrowRatioEditor, metrics);
    configureScreenshotToolPaletteIconNumericValueButton(m_magnifierFactorEditor, metrics);
    configureScreenshotToolPaletteIconNumericValueButton(m_magnifierArrowRatioEditor, metrics);
    configureScreenshotToolPaletteCornerRadiusEditor(m_magnifierCornerRadiusEditor, metrics);
    if (m_magnifierSharpToggle != nullptr)
        configureScreenshotToolPaletteStyleButton(m_magnifierSharpToggle, "Sharp magnification",
                                                  metrics);
    if (m_magnifierSourceOutlineToggle != nullptr)
        configureScreenshotToolPaletteStyleButton(m_magnifierSourceOutlineToggle,
                                                  "Source region outline", metrics);
    configureScreenshotToolPaletteCornerRadiusEditor(m_textCornerRadiusEditor, metrics);
    if (applies(m_sequenceNumberEditor)) {
        m_sequenceNumberEditor->setFixedSize(
            qMax(1, qRound(kSequenceNumberInputWidth * metrics.physicalScale)),
            qMax(1, qRound(metrics.buttonSize * metrics.physicalScale)));
        stampScreenshotToolbarReferenceWidth(m_sequenceNumberEditor, kSequenceNumberInputWidth);
    }
    configureScreenshotToolPaletteIconNumericValueButton(m_watermarkAngleEditor, metrics);
    configureScreenshotToolPaletteIconNumericValueButton(m_watermarkGapEditor, metrics);
    refreshWatermarkOpacityMetrics(metrics);
    refreshSpotlightOpacityMetrics(metrics);

    for (ScreenshotToolPaletteStyleEditorComponent* component : m_registeredComponents) {
        component->resetPopupMetrics(metrics);
    }
}

void ScreenshotToolPaletteStyleControls::refreshThemeIcons(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    configureScreenshotToolPaletteSliderEditor(m_cropSize, metrics);
    refreshWatermarkOpacityMetrics(metrics);
    refreshSpotlightOpacityMetrics(metrics);
}

void ScreenshotToolPaletteStyleControls::refreshWatermarkOpacityMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    configureScreenshotToolPaletteSliderEditor(m_watermarkOpacityEditor, metrics);
}

void ScreenshotToolPaletteStyleControls::refreshSpotlightOpacityMetrics(
    const ScreenshotToolPaletteButtonMetrics& metrics) {
    configureScreenshotToolPaletteSliderEditor(m_spotlightOpacityEditor, metrics);
}

void ScreenshotToolPaletteStyleControls::notifyWatermarkConfigChanged(quint32 properties) const {
    if (m_callbacks.watermarkConfigChanged) {
        static_cast<void>(m_callbacks.watermarkConfigChanged(
            SnowCanvasWatermarkEdit{m_state.m_watermarkConfig, properties}));
    }
}

void ScreenshotToolPaletteStyleControls::notifyTextStyleChanged(quint32 properties) const {
    if (m_callbacks.textStyleChanged) {
        m_callbacks.textStyleChanged(m_state.m_textStyle.textStyle(), properties);
    }
}

void ScreenshotToolPaletteStyleControls::notifySequenceNumberStyleChanged(
    quint32 properties) const {
    if (m_callbacks.sequenceNumberStyleChanged) {
        m_callbacks.sequenceNumberStyleChanged(m_state.m_sequenceNumberStyle, properties);
    }
}

bool ScreenshotToolPaletteStyleControls::hasMixedProperty(quint32 property) const {
    return m_state.m_showingSelectedStyle && (m_state.m_selectedStyleMixed & property) != 0;
}

void ScreenshotToolPaletteStyleControls::clearMixedProperties(quint32 properties) {
    if (m_state.m_showingSelectedStyle) {
        m_state.m_selectedStyleMixed &= ~properties;
    }
}

void ScreenshotToolPaletteStyleControls::notifyShapeStyleChanged(const SnowCanvasShapeStyle& style,
                                                                 quint32 properties,
                                                                 SnowCanvasShapeKind kind) const {
    if (m_callbacks.shapeStyleChanged) {
        m_callbacks.shapeStyleChanged(style, properties, kind);
    }
}

#if defined(SNOW_SHOT_TEST_HOOKS)
quint64 ScreenshotToolPaletteStyleControls::styleStateNoopCount() const {
    return m_styleStateNoopCount;
}

quint64 ScreenshotToolPaletteStyleControls::propertyGroupRefreshCount() const {
    return m_propertyGroupRefreshCount;
}
#endif

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitShapeProperty(quint32 property, Apply apply) {
    const bool wasMixed = hasMixedProperty(property);
    auto& style = activeShapeStyle();
    if (!apply(style) && !wasMixed) {
        return;
    }

    clearMixedProperties(property);
    updateRectangleStyleControls();
    notifyShapeStyleChanged(style.rectangleStyle(), property, activeShapeKind());
}

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitDistanceProperty(quint32 property, Apply apply) {
    const auto previous = m_state.distanceStyle;
    apply(m_state.distanceStyle);
    const bool wasMixed =
        m_state.showingSelectedDistance && (m_state.distanceStyleMixed & property) != 0;
    if (previous == m_state.distanceStyle && !wasMixed)
        return;
    m_state.distanceStyleMixed &= ~property;
    updateDistanceStyleControls();
    if (m_callbacks.distanceStyleChanged)
        m_callbacks.distanceStyleChanged(m_state.distanceStyle, property);
}

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitAngleProperty(quint32 property, Apply apply) {
    const auto previous = m_state.angleStyle;
    apply(m_state.angleStyle);
    const bool wasMixed = m_state.showingSelectedAngle && (m_state.angleStyleMixed & property) != 0;
    if (previous == m_state.angleStyle && !wasMixed)
        return;
    m_state.angleStyleMixed &= ~property;
    updateAngleStyleControls(property);
    if (m_callbacks.angleStyleChanged)
        m_callbacks.angleStyleChanged(m_state.angleStyle, property);
}

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitBracketProperty(quint32 property, Apply apply) {
    const auto previous = m_state.bracketStyle;
    apply(m_state.bracketStyle);
    const bool wasMixed =
        m_state.showingSelectedBracket && (m_state.bracketStyleMixed & property) != 0;
    if (previous == m_state.bracketStyle && !wasMixed)
        return;
    m_state.bracketStyleMixed &= ~property;
    updateBracketStyleControls(property);
    if (m_callbacks.bracketStyleChanged &&
        !m_callbacks.bracketStyleChanged(m_state.bracketStyle, property)) {
        m_state.bracketStyle = previous;
        if (wasMixed)
            m_state.bracketStyleMixed |= property;
        updateBracketStyleControls(property);
    }
}

void ScreenshotToolPaletteStyleControls::setAngleStrokeWidth(double width) {
    if (!std::isfinite(width))
        return;
    width = std::clamp(width, 1.0, 72.0);
    commitAngleProperty(angleProperty(SnowCanvasAngleStyleProperty::StrokeWidth),
                        [width](SnowCanvasAngleStyle& style) { style.strokeWidth = width; });
}

void ScreenshotToolPaletteStyleControls::setSymbolWidth(double width) {
    if (!std::isfinite(width))
        return;
    width = std::clamp(width, snow_canvas_style_limits::minimumSymbolWidth,
                       snow_canvas_style_limits::maximumSymbolWidth);
    commitBracketProperty(bracketProperty(SnowCanvasBracketStyleProperty::Width),
                          [width](SnowCanvasBracketStyle& style) { style.symbolWidth = width; });
}

void ScreenshotToolPaletteStyleControls::setBracketStrokeWidth(double width) {
    if (!std::isfinite(width))
        return;
    width = std::clamp(width, 1.0, 72.0);
    commitBracketProperty(bracketProperty(SnowCanvasBracketStyleProperty::StrokeWidth),
                          [width](SnowCanvasBracketStyle& style) { style.strokeWidth = width; });
}

void ScreenshotToolPaletteStyleControls::setDistanceValue(double value) {
    const double length = m_state.distanceMeasuredLength;
    if (!std::isfinite(value) || !std::isfinite(length) || length <= 0.0)
        return;
    const double factor = std::clamp(value / length, 0.01, 1000.0);
    commitDistanceProperty(SnowCanvasDistanceStylePropertyFactor,
                           [factor](SnowCanvasDistanceStyle& style) { style.factor = factor; });
}

void ScreenshotToolPaletteStyleControls::setDistanceStrokeWidth(double width) {
    if (!std::isfinite(width))
        return;
    width = std::clamp(width, 1.0, 72.0);
    commitDistanceProperty(SnowCanvasDistanceStylePropertyStrokeWidth,
                           [width](SnowCanvasDistanceStyle& style) { style.strokeWidth = width; });
}

void ScreenshotToolPaletteStyleControls::setDistanceEndpointScale(double scale) {
    if (!std::isfinite(scale))
        return;
    scale = std::clamp(std::round(scale * 10.0) / 10.0, 0.5, 3.0);
    commitDistanceProperty(
        SnowCanvasDistanceStylePropertyEndpointScale,
        [scale](SnowCanvasDistanceStyle& style) { style.endpointScale = scale; });
}

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitArrowProperty(quint32 property, Apply apply) {
    const bool wasMixed = hasMixedProperty(property);
    if (!apply(m_state.m_arrowStyle) && !wasMixed) {
        return;
    }
    clearMixedProperties(property);
    updateArrowStyleControls();
    notifyShapeStyleChanged(shapeStyleFromArrowStyle(m_state.m_arrowStyle), property,
                            SnowCanvasShapeKind::Arrow);
}

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitBrushHighlightProperty(quint32 property,
                                                                      Apply apply) {
    const bool wasMixed = hasMixedProperty(property);
    if (!apply(m_state.m_brushHighlightStyle) && !wasMixed) {
        return;
    }
    clearMixedProperties(property);
    updateBrushHighlightStyleControls();
    notifyShapeStyleChanged(m_state.m_brushHighlightStyle, property,
                            SnowCanvasShapeKind::PenHighlight);
}

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitTextProperty(quint32 mixedFlag, Apply apply) {
    const bool wasMixed =
        m_state.m_showingSelectedTextStyle && (m_state.m_textStyleMixed & mixedFlag) != 0;
    if (!apply(m_state.m_textStyle) && !wasMixed) {
        return;
    }
    m_state.m_textStyleMixed &= ~mixedFlag;
    updateTextStyleControls();
    notifyTextStyleChanged(mixedFlag);
}

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitSequenceNumberProperty(quint32 mixedFlag,
                                                                      Apply apply) {
    const bool wasMixed = (m_state.m_sequenceNumberStyleMixed & mixedFlag) != 0;
    if (!apply(m_state.m_sequenceNumberStyle) && !wasMixed) {
        return;
    }
    m_state.m_sequenceNumberStyleMixed &= ~mixedFlag;
    updateSequenceNumberStyleControls();
    notifySequenceNumberStyleChanged(mixedFlag);
}

template <typename Apply>
void ScreenshotToolPaletteStyleControls::commitWatermarkField(quint32 properties, Apply apply) {
    if (!apply(m_state.m_watermarkConfig)) {
        return;
    }
    updateWatermarkControls();
    notifyWatermarkConfigChanged(properties);
}

void ScreenshotToolPaletteStyleControls::setStrokeWidth(double strokeWidth) {
    commitShapeProperty(SnowCanvasShapeStylePropertyStrokeWidth,
                        [strokeWidth](ScreenshotToolPaletteRectangleStyleModel& style) {
                            return style.setStrokeWidth(strokeWidth);
                        });
}

void ScreenshotToolPaletteStyleControls::cycleStrokeWidth() {
    commitShapeProperty(
        SnowCanvasShapeStylePropertyStrokeWidth,
        [](ScreenshotToolPaletteRectangleStyleModel& style) { return style.cycleStrokeWidth(); });
}

void ScreenshotToolPaletteStyleControls::setStrokeColor(const QColor& color) {
    commitShapeProperty(SnowCanvasShapeStylePropertyStrokeColor,
                        [color](ScreenshotToolPaletteRectangleStyleModel& style) {
                            return style.setStrokeColor(color);
                        });
}

void ScreenshotToolPaletteStyleControls::setStrokeStyle(SnowCanvasStrokeStyle strokeStyle) {
    commitShapeProperty(SnowCanvasShapeStylePropertyStrokeStyle,
                        [strokeStyle](ScreenshotToolPaletteRectangleStyleModel& style) {
                            return style.setStrokeStyle(strokeStyle);
                        });
}

void ScreenshotToolPaletteStyleControls::setStrokeRenderingStyle(
    SnowCanvasStrokeRenderingStyle style) {
    commitShapeProperty(SnowCanvasShapeStylePropertyStrokeRenderingStyle,
                        [style](ScreenshotToolPaletteRectangleStyleModel& model) {
                            return model.setStrokeRenderingStyle(style);
                        });
}

void ScreenshotToolPaletteStyleControls::setFillColor(const QColor& color) {
    const auto& current = activeShapeStyle();
    const bool enableFill =
        !m_state.m_highlightControlsActive &&
        shouldEnableSolidFill(color, current.fillColor(), current.fillStyle(),
                              hasMixedProperty(SnowCanvasShapeStylePropertyFillColor),
                              hasMixedProperty(SnowCanvasShapeStylePropertyFillStyle));
    quint32 properties = SnowCanvasShapeStylePropertyFillColor;
    if (enableFill)
        properties |= SnowCanvasShapeStylePropertyFillStyle;
    commitShapeProperty(
        properties, [color, enableFill](ScreenshotToolPaletteRectangleStyleModel& style) {
            const bool changed = style.setFillColor(color);
            return enableFill ? style.setFillStyle(SnowCanvasFillStyle::Solid) : changed;
        });
}

void ScreenshotToolPaletteStyleControls::setFillStyle(SnowCanvasFillStyle fillStyle) {
    commitShapeProperty(SnowCanvasShapeStylePropertyFillStyle,
                        [fillStyle](ScreenshotToolPaletteRectangleStyleModel& style) {
                            return style.setFillStyle(fillStyle);
                        });
}

void ScreenshotToolPaletteStyleControls::setCornerRadius(int cornerRadius) {
    if (m_spotlightShapeButtonGroup != nullptr) {
        SnowCanvasShapeStyle style;
        style.cornerRadii = m_state.spotlightCornerRadii;
        ScreenshotToolPaletteRectangleStyleModel model;
        model.setRectangleStyle(style);
        const bool mixed =
            (m_state.spotlightShapeMixed & SnowCanvasShapeStyleMixedCornerRadii) != 0;
        if (!model.setCornerRadius(cornerRadius) && !mixed)
            return;
        style.cornerRadii = model.rectangleStyle().cornerRadii;
        m_state.spotlightCornerRadii = style.cornerRadii;
        m_state.spotlightShapeMixed &= ~SnowCanvasShapeStyleMixedCornerRadii;
        updateSpotlightShapeControls();
        notifyShapeStyleChanged(style, SnowCanvasShapeStylePropertyCornerRadius,
                                SnowCanvasShapeKind::Spotlight);
        return;
    }
    const bool wasMixed = hasMixedProperty(SnowCanvasShapeStylePropertyCornerRadius);
    if (!activeShapeStyle().setCornerRadius(cornerRadius) && !wasMixed) {
        return;
    }

    clearMixedProperties(SnowCanvasShapeStylePropertyCornerRadius);
    updateRectangleStyleControls();
    notifyShapeStyleChanged(activeShapeStyle().rectangleStyle(),
                            SnowCanvasShapeStylePropertyCornerRadius, activeShapeKind());
}

void ScreenshotToolPaletteStyleControls::setShape(SnowCanvasRectangleShape shape) {
    const bool wasMixed = hasMixedProperty(SnowCanvasShapeStylePropertyShape);
    if (!activeShapeStyle().setShape(shape) && !wasMixed) {
        return;
    }
    clearMixedProperties(SnowCanvasShapeStylePropertyShape);
    updateRectangleStyleControls();
    notifyShapeStyleChanged(activeShapeStyle().rectangleStyle(), SnowCanvasShapeStylePropertyShape,
                            activeShapeKind());
}

void ScreenshotToolPaletteStyleControls::setBrushMode(SnowCanvasBrushMode brushMode) {
    commitShapeProperty(SnowCanvasShapeStylePropertyBrushMode,
                        [brushMode](ScreenshotToolPaletteRectangleStyleModel& style) {
                            return style.setBrushMode(brushMode);
                        });
}

void ScreenshotToolPaletteStyleControls::updateSpotlightShapeControls() {
    if (m_spotlightShapeButtonGroup == nullptr)
        return;
    if (m_cornerRadiusEditor != nullptr) {
        m_cornerRadiusEditor->setCornerRadius(qRound(m_state.spotlightCornerRadii.topLeft));
        m_cornerRadiusEditor->setMixed(
            (m_state.spotlightShapeMixed & SnowCanvasShapeStyleMixedCornerRadii) != 0);
    }
    const QSignalBlocker blocker(m_spotlightShapeButtonGroup);
    const auto shape = m_state.spotlightShape;
    m_spotlightShapeButtonGroup->setCheckedId(
        (m_state.spotlightShapeMixed & SnowCanvasShapeStyleMixedShape) != 0 ? -1
        : shape == SnowCanvasRectangleShape::Ellipse                        ? 1
        : shape == SnowCanvasRectangleShape::Diamond                        ? 2
                                                                            : 0);
}

void ScreenshotToolPaletteStyleControls::setSpotlightShape(SnowCanvasRectangleShape shape) {
    if (m_state.spotlightShape == shape &&
        (m_state.spotlightShapeMixed & SnowCanvasShapeStyleMixedShape) == 0)
        return;
    m_state.spotlightShape = shape;
    m_state.spotlightShapeMixed &= ~SnowCanvasShapeStyleMixedShape;
    updateSpotlightShapeControls();
    SnowCanvasShapeStyle style;
    style.shape = shape;
    notifyShapeStyleChanged(style, SnowCanvasShapeStylePropertyShape,
                            SnowCanvasShapeKind::Spotlight);
}

void ScreenshotToolPaletteStyleControls::setBrushHighlightColor(const QColor& color) {
    commitBrushHighlightProperty(SnowCanvasShapeStylePropertyStrokeColor,
                                 [color](SnowCanvasShapeStyle& style) {
                                     if (!color.isValid() || style.stroke == color) {
                                         return false;
                                     }
                                     style.stroke = color;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::setBrushHighlightStrokeWidth(double strokeWidth) {
    const double clampedStrokeWidth = std::clamp(strokeWidth, 1.0, 72.0);
    commitBrushHighlightProperty(
        SnowCanvasShapeStylePropertyStrokeWidth, [clampedStrokeWidth](SnowCanvasShapeStyle& style) {
            if (qFuzzyCompare(style.strokeWidth + 1.0, clampedStrokeWidth + 1.0)) {
                return false;
            }
            style.strokeWidth = clampedStrokeWidth;
            return true;
        });
}

void ScreenshotToolPaletteStyleControls::setArrowStrokeWidth(double strokeWidth) {
    const double clampedStrokeWidth = std::clamp(strokeWidth, 1.0, 72.0);
    commitArrowProperty(SnowCanvasShapeStylePropertyStrokeWidth,
                        [clampedStrokeWidth](SnowCanvasArrowStyle& style) {
                            if (qFuzzyCompare(style.strokeWidth + 1.0, clampedStrokeWidth + 1.0)) {
                                return false;
                            }
                            style.strokeWidth = clampedStrokeWidth;
                            return true;
                        });
}

void ScreenshotToolPaletteStyleControls::cycleArrowStrokeWidth() {
    const QVector<double>& values = style_presets::strokePresetWidths();
    for (double value : values) {
        if (value > m_state.m_arrowStyle.strokeWidth) {
            setArrowStrokeWidth(value);
            return;
        }
    }

    if (!values.isEmpty()) {
        setArrowStrokeWidth(values.first());
    }
}

void ScreenshotToolPaletteStyleControls::setArrowStrokeColor(const QColor& color) {
    commitArrowProperty(SnowCanvasShapeStylePropertyStrokeColor,
                        [color](SnowCanvasArrowStyle& style) {
                            if (!color.isValid() || style.stroke == color) {
                                return false;
                            }
                            style.stroke = color;
                            return true;
                        });
}

void ScreenshotToolPaletteStyleControls::setArrowStrokeStyle(SnowCanvasStrokeStyle strokeStyle) {
    commitArrowProperty(SnowCanvasShapeStylePropertyStrokeStyle,
                        [strokeStyle](SnowCanvasArrowStyle& style) {
                            if (style.strokeStyle == strokeStyle) {
                                return false;
                            }
                            style.strokeStyle = strokeStyle;
                            return true;
                        });
}

void ScreenshotToolPaletteStyleControls::setArrowStrokeRenderingStyle(
    SnowCanvasStrokeRenderingStyle style) {
    commitArrowProperty(SnowCanvasShapeStylePropertyStrokeRenderingStyle,
                        [style](SnowCanvasArrowStyle& arrow) {
                            if (arrow.strokeRenderingStyle == style) {
                                return false;
                            }
                            arrow.strokeRenderingStyle = style;
                            return true;
                        });
}

void ScreenshotToolPaletteStyleControls::setArrowOutlineWidth(double width) {
    width = std::isfinite(width) ? std::clamp(width, 0.0, 72.0) : 0.0;
    commitArrowProperty(SnowCanvasShapeStylePropertyArrowOutlineWidth,
                        [width](SnowCanvasArrowStyle& style) {
                            if (style.arrowOutlineWidth == width)
                                return false;
                            style.arrowOutlineWidth = width;
                            return true;
                        });
}

void ScreenshotToolPaletteStyleControls::setArrowOutlineColor(const QColor& color) {
    commitArrowProperty(SnowCanvasShapeStylePropertyArrowOutlineColor,
                        [color](SnowCanvasArrowStyle& style) {
                            if (!color.isValid() || style.arrowOutlineColor == color)
                                return false;
                            style.arrowOutlineColor = color;
                            return true;
                        });
}

void ScreenshotToolPaletteStyleControls::setArrowRatio(double ratio) {
    ratio = std::clamp(snowCanvasNormalizeArrowRatio(ratio), 0.5, 3.0);
    commitArrowProperty(SnowCanvasShapeStylePropertyArrowRatio,
                        [ratio](SnowCanvasArrowStyle& style) {
                            if (style.arrowRatio == ratio)
                                return false;
                            style.arrowRatio = ratio;
                            return true;
                        });
}

void ScreenshotToolPaletteStyleControls::setArrowShaftType(SnowCanvasArrowShaftType shaftType) {
    commitArrowProperty(SnowCanvasShapeStylePropertyArrowShaftType,
                        [shaftType](SnowCanvasArrowStyle& style) {
                            if (style.arrowShaftType == shaftType)
                                return false;
                            style.arrowShaftType = shaftType;
                            return true;
                        });
}

void ScreenshotToolPaletteStyleControls::setArrowType(SnowCanvasArrowType arrowType) {
    commitArrowProperty(SnowCanvasShapeStylePropertyArrowType,
                        [arrowType](SnowCanvasArrowStyle& style) {
                            if (style.arrowType == arrowType) {
                                return false;
                            }
                            style.arrowType = arrowType;
                            return true;
                        });
}

void ScreenshotToolPaletteStyleControls::setLineType(SnowCanvasArrowType arrowType) {
    arrowType = arrowType == SnowCanvasArrowType::Straight ? SnowCanvasArrowType::Straight
                                                           : SnowCanvasArrowType::Curve;
    commitShapeProperty(SnowCanvasShapeStylePropertyArrowType,
                        [arrowType](ScreenshotToolPaletteRectangleStyleModel& style) {
                            return style.setArrowType(arrowType);
                        });
}

void ScreenshotToolPaletteStyleControls::setArrowhead(bool start, SnowCanvasArrowhead arrowhead) {
    const quint32 property = start ? SnowCanvasShapeStylePropertyStartArrowhead
                                   : SnowCanvasShapeStylePropertyEndArrowhead;
    commitArrowProperty(property, [start, arrowhead](SnowCanvasArrowStyle& style) {
        SnowCanvasArrowhead& currentArrowhead = start ? style.startArrowhead : style.endArrowhead;
        if (currentArrowhead == arrowhead) {
            return false;
        }
        currentArrowhead = arrowhead;
        return true;
    });
}

void ScreenshotToolPaletteStyleControls::setTextColor(const QColor& color) {
    commitTextProperty(
        SnowCanvasTextStyleMixedColor,
        [color](ScreenshotToolPaletteTextStyleModel& style) { return style.setColor(color); });
}

void ScreenshotToolPaletteStyleControls::setTextFontSize(double fontSize) {
    commitTextProperty(SnowCanvasTextStyleMixedFontSize,
                       [fontSize](ScreenshotToolPaletteTextStyleModel& style) {
                           return style.setFontSize(fontSize);
                       });
}

void ScreenshotToolPaletteStyleControls::cycleTextFontSize() {
    auto next = m_state.m_textStyle;
    if (next.cycleFontSize())
        setTextFontSize(next.textStyle().fontSize);
}

void ScreenshotToolPaletteStyleControls::setTextFontFamily(const QString& fontFamily) {
    commitTextProperty(SnowCanvasTextStyleMixedFontFamily,
                       [fontFamily](ScreenshotToolPaletteTextStyleModel& style) {
                           return style.setFontFamily(fontFamily);
                       });
}

void ScreenshotToolPaletteStyleControls::setTextEmphasis(quint32 property, bool enabled) {
    commitTextProperty(property, [property, enabled](ScreenshotToolPaletteTextStyleModel& style) {
        return property == SnowCanvasTextStyleMixedBold ? style.setBold(enabled)
                                                        : style.setItalic(enabled);
    });
}

void ScreenshotToolPaletteStyleControls::retranslateTextEmphasisUi() {
    if (m_textEmphasisEditor != nullptr)
        m_textEmphasisEditor->retranslate();
    if (m_watermarkEmphasisEditor != nullptr)
        m_watermarkEmphasisEditor->retranslate();
}

void ScreenshotToolPaletteStyleControls::retranslateMagnifierUi() {
    for (auto* button : {m_magnifierSharpToggle.data(), m_magnifierSourceOutlineToggle.data()}) {
        if (button)
            button->setAccessibleDescription(
                button->property("mixed").toBool()
                    ? ScreenshotToolPaletteTranslationText("Mixed").translated()
                    : QString());
    }
}

void ScreenshotToolPaletteStyleControls::setTextStrokeColor(const QColor& color) {
    commitTextProperty(SnowCanvasTextStyleMixedStroke,
                       [color](ScreenshotToolPaletteTextStyleModel& style) {
                           return style.setStrokeColor(color);
                       });
}

void ScreenshotToolPaletteStyleControls::setTextStrokeWidth(double strokeWidth) {
    commitTextProperty(SnowCanvasTextStyleMixedStrokeWidth,
                       [strokeWidth](ScreenshotToolPaletteTextStyleModel& style) {
                           return style.setStrokeWidth(strokeWidth);
                       });
}

void ScreenshotToolPaletteStyleControls::setTextFillColor(const QColor& color) {
    const auto& current = m_state.m_textStyle.textStyle();
    const quint32 mixed = m_state.m_textStyleMixed;
    const bool enableFill = shouldEnableSolidFill(color, current.fill, current.fillStyle,
                                                  (mixed & SnowCanvasTextStyleMixedFill) != 0,
                                                  (mixed & SnowCanvasTextStyleMixedFillStyle) != 0);
    quint32 properties = SnowCanvasTextStyleMixedFill;
    if (enableFill)
        properties |= SnowCanvasTextStyleMixedFillStyle;
    commitTextProperty(properties, [color, enableFill](ScreenshotToolPaletteTextStyleModel& style) {
        const bool changed = style.setFillColor(color);
        return enableFill ? style.setFillStyle(SnowCanvasFillStyle::Solid) : changed;
    });
}

void ScreenshotToolPaletteStyleControls::setTextFillStyle(SnowCanvasFillStyle fillStyle) {
    commitTextProperty(SnowCanvasTextStyleMixedFillStyle,
                       [fillStyle](ScreenshotToolPaletteTextStyleModel& style) {
                           return style.setFillStyle(fillStyle);
                       });
}

void ScreenshotToolPaletteStyleControls::setTextCornerRadius(int cornerRadius) {
    commitTextProperty(SnowCanvasTextStyleMixedCornerRadii,
                       [cornerRadius](ScreenshotToolPaletteTextStyleModel& style) {
                           return style.setCornerRadius(cornerRadius);
                       });
}

void ScreenshotToolPaletteStyleControls::setTextHorizontalAlign(
    SnowCanvasTextHorizontalAlign alignment) {
    commitTextProperty(SnowCanvasTextStyleMixedHorizontalAlign,
                       [alignment](ScreenshotToolPaletteTextStyleModel& style) {
                           return style.setHorizontalAlign(alignment);
                       });
}

void ScreenshotToolPaletteStyleControls::setWatermarkColor(const QColor& color) {
    if (!color.isValid() ||
        (m_state.m_watermarkConfig.color == color && !m_watermarkColorPreviewPending)) {
        return;
    }
    m_state.m_watermarkConfig.color = color;
    m_watermarkColorPreviewPending = false;
    updateWatermarkControls();
    notifyWatermarkConfigChanged(SnowCanvasWatermarkColor);
}

void ScreenshotToolPaletteStyleControls::setWatermarkFontSize(double fontSize) {
    if (!std::isfinite(fontSize)) {
        return;
    }
    commitWatermarkField(SnowCanvasWatermarkFontSize,
                         [fontSize](SnowCanvasWatermarkConfig& config) {
                             const double clamped =
                                 std::clamp(fontSize, kMinWatermarkFontSize, kMaxWatermarkFontSize);
                             if (qFuzzyCompare(config.fontSize + 1.0, clamped + 1.0)) {
                                 return false;
                             }
                             config.fontSize = clamped;
                             return true;
                         });
}

void ScreenshotToolPaletteStyleControls::cycleWatermarkFontSize() {
    const QVector<double>& values = style_presets::watermarkFontSizes();
    for (double value : values) {
        if (value > m_state.m_watermarkConfig.fontSize + 0.001) {
            setWatermarkFontSize(value);
            return;
        }
    }
    if (!values.isEmpty()) {
        setWatermarkFontSize(values.first());
    }
}

void ScreenshotToolPaletteStyleControls::setWatermarkFontFamily(const QString& fontFamily) {
    const QString normalized = fontFamily.trimmed();
    commitWatermarkField(SnowCanvasWatermarkFontFamily,
                         [&normalized](SnowCanvasWatermarkConfig& config) {
                             if (config.fontFamily == normalized) {
                                 return false;
                             }
                             config.fontFamily = normalized;
                             return true;
                         });
}

void ScreenshotToolPaletteStyleControls::syncWatermarkTemplateEditorValue(
    const QString& templateValue) {
    if (m_watermarkTemplateSelect == nullptr) {
        return;
    }
    const QString summary = encodeWatermarkToolbarText(templateValue);
    const QSignalBlocker blocker(m_watermarkTemplateSelect);
    m_watermarkTemplateSelect->setCurrentValue(summary);
    m_watermarkTemplateSelect->setSearchText(summary);
    if (QLineEdit* editor = m_watermarkTemplateSelect->lineEdit()) {
        if (editor->text() != summary) {
            const QSignalBlocker editorBlocker(editor);
            editor->setText(summary);
        }
    }
}

std::optional<SnowCanvasWatermarkTemplateApplicationTime>
ScreenshotToolPaletteStyleControls::watermarkTemplateApplicationTime() const {
    const QDateTime current =
        m_watermarkTemplateClock ? m_watermarkTemplateClock() : QDateTime::currentDateTime();
    if (!current.isValid()) {
        return std::nullopt;
    }
    const QDateTime local = current.toLocalTime();
    const QDate date = local.date();
    const QTime time = local.time();
    if (!date.isValid() || !time.isValid()) {
        return std::nullopt;
    }
    return SnowCanvasWatermarkTemplateApplicationTime{
        date.year(), date.month(), date.day(), time.hour(), time.minute(), time.second(),
    };
}

void ScreenshotToolPaletteStyleControls::setWatermarkTemplateValue(const QString& templateValue) {
    m_state.m_watermarkConfig.templateValue = snowCanvasNormalizeWatermarkLineBreaks(templateValue);
    m_state.m_watermarkConfig.templateApplicationTime = watermarkTemplateApplicationTime();
    notifyWatermarkConfigChanged(SnowCanvasWatermarkTemplate);
}

void ScreenshotToolPaletteStyleControls::refreshWatermarkTemplateOptions() {
    if (m_watermarkTemplateSelect == nullptr) {
        return;
    }
    const snow_shot::storage::WatermarkTemplateSettings settings;
    m_watermarkTemplates = settings.templates();
    QVector<adqt::widgets::AdSelect::Option> options;
    options.reserve(m_watermarkTemplates.size());
    for (int index = 0; index < m_watermarkTemplates.size(); ++index) {
        const snow_shot::storage::WatermarkTemplate& watermarkTemplate =
            m_watermarkTemplates.at(index);
        adqt::widgets::AdSelect::Option option;
        option.value = QStringLiteral("watermark-template:") + QString::number(index);
        option.label = watermarkTemplate.name;
        option.group = watermarkTemplateText("Template");
        option.metadata.insert(QStringLiteral("__selectedText"),
                               encodeWatermarkToolbarText(watermarkTemplate.value));
        options.push_back(option);
    }

    const QString currentValue = m_state.m_watermarkConfig.templateValue;
    const QSignalBlocker blocker(m_watermarkTemplateSelect);
    m_watermarkTemplateSelect->setOptions(options);
    syncWatermarkTemplateEditorValue(currentValue);
    if (m_watermarkTemplateEmptyLabel != nullptr) {
        m_watermarkTemplateEmptyLabel->setText(watermarkTemplateText("No templates yet"));
    }
}

void ScreenshotToolPaletteStyleControls::openCreateWatermarkTemplateModal() {
    if (m_watermarkTemplateSelect == nullptr || m_createWatermarkTemplateModal != nullptr) {
        return;
    }
    const snow_shot::storage::WatermarkTemplateSettings settings;
    m_watermarkTemplates = settings.templates();

    auto* form = new adqt::widgets::AdForm();
    form->setObjectName(QStringLiteral("screenshotWatermarkTemplateCreateForm"));
    form->setFixedWidth(352);
    form->setFormLayout(adqt::widgets::AdForm::FormLayout::Vertical);
    form->setLabelAlign(adqt::widgets::AdForm::LabelAlign::Left);
    form->setRequiredMark(adqt::widgets::AdForm::RequiredMark::Visible);
    form->setControlSize(adqt::widgets::AdForm::ControlSize::Medium);
    form->setVariant(adqt::widgets::AdForm::Variant::Outlined);
    form->setColon(false);
    form->setScrollToFirstError(true);

    auto* nameInput = new adqt::widgets::AdLineEdit(form);
    nameInput->setObjectName(QStringLiteral("screenshotWatermarkTemplateNameInput"));
    nameInput->setAllowClear(true);
    nameInput->setMaxLength(80);
    nameInput->setText(watermarkTemplateText("Template %1").arg(m_watermarkTemplates.size() + 1));
    auto* nameItem = form->addField(watermarkTemplateText("Template name"), nameInput,
                                    QStringLiteral("templateName"));
    nameItem->setItemLayout(adqt::widgets::AdFormItem::ItemLayout::Vertical);
    nameItem->setRequired(true);
    nameItem->setRequiredMessage(watermarkTemplateText("Please enter a template name"));
    nameItem->setFormValidator([](const QVariant& value, adqt::widgets::AdFormItem*) {
        adqt::widgets::AdFormItem::ValidationResult result;
        if (value.toString().trimmed().isEmpty()) {
            result.status = adqt::widgets::AdFormItem::ValidateStatus::Error;
            result.errors.push_back(watermarkTemplateText("Please enter a template name"));
        }
        return result;
    });

    auto* valueInput = new adqt::widgets::AdTextEdit(form);
    valueInput->setObjectName(QStringLiteral("screenshotWatermarkTemplateValueInput"));
    valueInput->setAllowClear(true);
    valueInput->setMinimumVisibleRows(3);
    valueInput->setPlainText(QStringLiteral("{text}"));
    auto* valueItem = form->addField(watermarkTemplateText("Template value"), valueInput,
                                     QStringLiteral("templateValue"));
    valueItem->setItemLayout(adqt::widgets::AdFormItem::ItemLayout::Vertical);
    valueItem->setRequired(true);
    valueItem->setRequiredMessage(watermarkTemplateText("Please enter a template value"));
    valueItem->setFormValidator([](const QVariant& value, adqt::widgets::AdFormItem*) {
        adqt::widgets::AdFormItem::ValidationResult result;
        if (value.toString().trimmed().isEmpty()) {
            result.status = adqt::widgets::AdFormItem::ValidateStatus::Error;
            result.errors.push_back(watermarkTemplateText("Please enter a template value"));
        }
        return result;
    });

    auto* alert = new adqt::widgets::AdAlert(form);
    alert->setObjectName(QStringLiteral("screenshotWatermarkTemplateInfoAlert"));
    alert->setSeverity(adqt::widgets::AdAlert::Severity::Info);
    alert->setIconMode(adqt::widgets::AdAlert::IconMode::Visible);
    alert->setClosable(false);
    if (auto* formLayout = qobject_cast<QBoxLayout*>(form->layout())) {
        formLayout->insertWidget(formLayout->indexOf(valueItem) + 1, alert);
    }

    adqt::widgets::AdModalService::Request modalOptions{};
    modalOptions.windowModality = m_callbacks.dialogModality;
    auto* modal = snow_shot::presentation::modal_window::create(
        m_watermarkTemplateSelect,
        m_callbacks.watermarkTemplateModalOwnerWindow
            ? m_callbacks.watermarkTemplateModalOwnerWindow()
            : m_watermarkTemplateSelect->window(),
        std::move(modalOptions));
    modal->setObjectName(QStringLiteral("screenshotWatermarkTemplateCreateModal"));
    modal->setPreferredWidth(400);
    modal->setClosePolicy(adqt::widgets::AdModal::ClosePolicy::Manual);
    modal->setStandardButtons(adqt::widgets::AdModal::StandardButton::Ok |
                              adqt::widgets::AdModal::StandardButton::Cancel);
    modal->setContentWidget(form);
    modal->setInitialFocusWidget(nameInput);

    m_createWatermarkTemplateModal = modal;
    m_createWatermarkTemplateNameItem = nameItem;
    m_createWatermarkTemplateValueItem = valueItem;
    m_createWatermarkTemplateAlert = alert;
    retranslateWatermarkTemplateUi();

    const QPointer<adqt::widgets::AdForm> formGuard(form);
    const QPointer<adqt::widgets::AdLineEdit> nameGuard(nameInput);
    const QPointer<adqt::widgets::AdTextEdit> valueGuard(valueInput);
    QObject::connect(
        modal, &adqt::widgets::AdModal::closeRequested, m_watermarkTemplateCallbackContext,
        [this, modal = QPointer<adqt::widgets::AdModal>(modal),
         context = m_watermarkTemplateCallbackContext, formGuard, nameGuard,
         valueGuard](adqt::widgets::AdModal::CloseReason reason) {
            if (reason != adqt::widgets::AdModal::CloseReason::OkAction) {
                modal->reject();
                return;
            }
            if (formGuard == nullptr || nameGuard == nullptr || valueGuard == nullptr ||
                !formGuard->submit()) {
                return;
            }
            if (context == nullptr || modal == nullptr || nameGuard == nullptr ||
                valueGuard == nullptr) {
                return;
            }
            const snow_shot::storage::WatermarkTemplateSettings settings;
            QVector<snow_shot::storage::WatermarkTemplate> templates = settings.templates();
            const QString templateValue =
                snowCanvasNormalizeWatermarkLineBreaks(valueGuard->document()->toRawText());
            templates.push_back({nameGuard->text().trimmed(), templateValue});
            if (!settings.setTemplates(templates)) {
                return;
            }
            if (context == nullptr || modal == nullptr) {
                return;
            }
            m_watermarkTemplates = templates;
            syncWatermarkTemplateEditorValue(templateValue);
            setWatermarkTemplateValue(templateValue);
            if (context == nullptr || modal == nullptr) {
                return;
            }
            refreshWatermarkTemplateOptions();
            modal->accept();
        });
    QObject::connect(modal, &adqt::widgets::AdModal::finished, m_watermarkTemplateCallbackContext,
                     [this, modal](adqt::widgets::AdModal::DialogCode) {
                         if (m_createWatermarkTemplateModal == modal) {
                             m_createWatermarkTemplateModal = nullptr;
                             m_createWatermarkTemplateNameItem = nullptr;
                             m_createWatermarkTemplateValueItem = nullptr;
                             m_createWatermarkTemplateAlert = nullptr;
                         }
                         modal->deleteLater();
                     });
    modal->open();
    nameInput->focusEditor(adqt::widgets::AdLineEdit::FocusSelection::SelectAll);
}

void ScreenshotToolPaletteStyleControls::openDeleteWatermarkTemplateModal(
    const QString& templateKey) {
    const int index = watermarkTemplateIndex(templateKey);
    if (m_watermarkTemplateSelect == nullptr || m_deleteWatermarkTemplateModal != nullptr ||
        index < 0 || index >= m_watermarkTemplates.size()) {
        return;
    }
    const auto target = m_watermarkTemplates.at(index);
    adqt::widgets::AdModalService::Request modalOptions{};
    modalOptions.windowModality = m_callbacks.dialogModality;
    auto* modal = snow_shot::presentation::modal_window::createConfirmation(
        m_watermarkTemplateSelect,
        m_callbacks.watermarkTemplateModalOwnerWindow
            ? m_callbacks.watermarkTemplateModalOwnerWindow()
            : m_watermarkTemplateSelect->window(),
        std::move(modalOptions));
    modal->setObjectName(QStringLiteral("screenshotWatermarkTemplateDeleteModal"));
    modal->setPreferredWidth(400);
    modal->setClosePolicy(adqt::widgets::AdModal::ClosePolicy::Manual);

    modal->setAcceptAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
    m_deleteWatermarkTemplateModal = modal;
    m_deleteWatermarkTemplateName = target.name;
    retranslateWatermarkTemplateUi();

    QObject::connect(modal, &adqt::widgets::AdModal::closeRequested,
                     m_watermarkTemplateCallbackContext,
                     [this, modal = QPointer<adqt::widgets::AdModal>(modal), index,
                      target](adqt::widgets::AdModal::CloseReason reason) {
                         if (reason == adqt::widgets::AdModal::CloseReason::OkAction) {
                             if (deleteWatermarkTemplate(index, target) && modal != nullptr) {
                                 modal->accept();
                             }
                             return;
                         }
                         modal->reject();
                     });
    QObject::connect(modal, &adqt::widgets::AdModal::finished, m_watermarkTemplateCallbackContext,
                     [this, modal](adqt::widgets::AdModal::DialogCode) {
                         if (m_deleteWatermarkTemplateModal == modal) {
                             m_deleteWatermarkTemplateModal = nullptr;
                             m_deleteWatermarkTemplateName.clear();
                         }
                     });
    modal->open();
    if (modal->rejectButton() != nullptr) {
        modal->rejectButton()->setFocus(Qt::OtherFocusReason);
    }
}

bool ScreenshotToolPaletteStyleControls::deleteWatermarkTemplate(
    int index, const snow_shot::storage::WatermarkTemplate& target) {
    const snow_shot::storage::WatermarkTemplateSettings settings;
    auto templates = settings.templates();
    // Keep the selected position for identical rows when it still matches.
    const auto match = index < templates.size() && templates.at(index) == target
                           ? templates.cbegin() + index
                           : std::find(templates.cbegin(), templates.cend(), target);
    const QPointer<QObject> context = m_watermarkTemplateCallbackContext;
    if (match != templates.cend()) {
        templates.erase(match);
        if (!settings.setTemplates(templates))
            return false;
    }
    if (context)
        refreshWatermarkTemplateOptions();
    return true;
}

void ScreenshotToolPaletteStyleControls::retranslateWatermarkTemplateUi() {
    updateWatermarkTextSummary();
    if (m_watermarkTextEditor != nullptr) {
        const QString label = watermarkTemplateText("Watermark text");
        m_watermarkTextEditor->setAccessibleName(label);
        m_watermarkTextEditor->setPlaceholderText(label);
    }
    if (m_watermarkTemplateSelect != nullptr) {
        const QString label = watermarkTemplateText("Template");
        m_watermarkTemplateSelect->setPlaceholder(label);
        m_watermarkTemplateSelect->setAccessibleName(label);
        refreshWatermarkTemplateOptions();
    }
    if (m_watermarkTemplateEmptyLabel != nullptr) {
        m_watermarkTemplateEmptyLabel->setText(watermarkTemplateText("No templates yet"));
    }
    if (m_watermarkTemplateAddButton != nullptr) {
        m_watermarkTemplateAddButton->setText(watermarkTemplateText("Add"));
        m_watermarkTemplateAddButton->setToolTip(watermarkTemplateText("Add template"));
        m_watermarkTemplateAddButton->setAccessibleName(watermarkTemplateText("Add template"));
    }
    QListView* templateView = m_watermarkTemplateView;
    QWidget* templatePopup = templateView != nullptr ? templateView->window() : nullptr;
    if (templatePopup != nullptr) {
        const auto addButtons = templatePopup->findChildren<adqt::widgets::AdButton*>(
            QStringLiteral("screenshotWatermarkTemplateAddButton"));
        for (adqt::widgets::AdButton* addButton : addButtons) {
            addButton->setText(watermarkTemplateText("Add"));
            addButton->setToolTip(watermarkTemplateText("Add template"));
            addButton->setAccessibleName(watermarkTemplateText("Add template"));
            if (addButton->isVisible()) {
                m_watermarkTemplateAddButton = addButton;
            }
        }
    }
    if (m_createWatermarkTemplateModal != nullptr) {
        m_createWatermarkTemplateModal->setWindowTitle(watermarkTemplateText("Add template"));
        m_createWatermarkTemplateModal->setAcceptText(watermarkTemplateText("Add"));
        m_createWatermarkTemplateModal->setRejectText(watermarkTemplateText("Cancel"));
    }
    if (m_createWatermarkTemplateNameItem != nullptr) {
        m_createWatermarkTemplateNameItem->setLabel(watermarkTemplateText("Template name"));
        m_createWatermarkTemplateNameItem->setRequiredMessage(
            watermarkTemplateText("Please enter a template name"));
        if (m_createWatermarkTemplateNameItem->validateStatus() ==
            adqt::widgets::AdFormItem::ValidateStatus::Error) {
            m_createWatermarkTemplateNameItem->validate();
        }
    }
    if (m_createWatermarkTemplateValueItem != nullptr) {
        m_createWatermarkTemplateValueItem->setLabel(watermarkTemplateText("Template value"));
        m_createWatermarkTemplateValueItem->setRequiredMessage(
            watermarkTemplateText("Please enter a template value"));
        if (m_createWatermarkTemplateValueItem->validateStatus() ==
            adqt::widgets::AdFormItem::ValidateStatus::Error) {
            m_createWatermarkTemplateValueItem->validate();
        }
    }
    if (m_createWatermarkTemplateAlert != nullptr) {
        m_createWatermarkTemplateAlert->setText(watermarkTemplateText(
            "{text} represents the current watermark text; timestamp formats such as "
            "{YYYY-MM-DD_HH-mm-ss} are supported"));
    }
    if (m_deleteWatermarkTemplateModal != nullptr) {
        m_deleteWatermarkTemplateModal->setWindowTitle(watermarkTemplateText("Delete template"));
        m_deleteWatermarkTemplateModal->setText(
            watermarkTemplateText("Delete template \"%1\"? This action cannot be undone")
                .arg(m_deleteWatermarkTemplateName));
        m_deleteWatermarkTemplateModal->setAcceptText(watermarkTemplateText("Delete"));
        m_deleteWatermarkTemplateModal->setRejectText(watermarkTemplateText("Cancel"));
    }
}

void ScreenshotToolPaletteStyleControls::setWatermarkAngle(double angle) {
    if (!std::isfinite(angle)) {
        return;
    }
    commitWatermarkField(SnowCanvasWatermarkAngle, [angle](SnowCanvasWatermarkConfig& config) {
        const double clamped = std::clamp(angle, -90.0, 90.0);
        if (qFuzzyCompare(config.angle + 1.0, clamped + 1.0)) {
            return false;
        }
        config.angle = clamped;
        return true;
    });
}

void ScreenshotToolPaletteStyleControls::setWatermarkGap(double gap) {
    if (!std::isfinite(gap)) {
        return;
    }
    commitWatermarkField(SnowCanvasWatermarkGap, [gap](SnowCanvasWatermarkConfig& config) {
        const double clamped = std::clamp(gap, 10.0, 200.0);
        if (qFuzzyCompare(config.gap + 1.0, clamped + 1.0)) {
            return false;
        }
        config.gap = clamped;
        return true;
    });
}

void ScreenshotToolPaletteStyleControls::setWatermarkOpacity(double opacity) {
    if (!std::isfinite(opacity)) {
        return;
    }
    commitWatermarkField(SnowCanvasWatermarkOpacity, [opacity](SnowCanvasWatermarkConfig& config) {
        const double clamped = std::clamp(opacity, 0.0, 1.0);
        if (qFuzzyCompare(config.opacity + 1.0, clamped + 1.0)) {
            return false;
        }
        config.opacity = clamped;
        return true;
    });
}

void ScreenshotToolPaletteStyleControls::setSequenceNumberColor(const QColor& color) {
    commitSequenceNumberProperty(SnowCanvasSerialNumberStyleMixedColor,
                                 [color](SnowCanvasSerialNumberStyle& style) {
                                     if (!color.isValid() || style.color == color) {
                                         return false;
                                     }
                                     style.color = color;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::setSequenceNumberStrokeRenderingStyle(
    SnowCanvasStrokeRenderingStyle renderingStyle) {
    commitSequenceNumberProperty(SnowCanvasSerialNumberStyleMixedStrokeRenderingStyle,
                                 [renderingStyle](SnowCanvasSerialNumberStyle& style) {
                                     if (style.strokeRenderingStyle == renderingStyle)
                                         return false;
                                     style.strokeRenderingStyle = renderingStyle;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::setSequenceNumberNumericType(
    SnowCanvasSerialNumberNumericType type) {
    commitSequenceNumberProperty(SnowCanvasSerialNumberStyleMixedNumericType,
                                 [type](SnowCanvasSerialNumberStyle& style) {
                                     if (style.numericType == type) {
                                         return false;
                                     }
                                     style.numericType = type;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::setSequenceNumberType(SnowCanvasSerialNumberType type) {
    commitSequenceNumberProperty(SnowCanvasSerialNumberStyleMixedType,
                                 [type](SnowCanvasSerialNumberStyle& style) {
                                     if (style.type == type) {
                                         return false;
                                     }
                                     style.type = type;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::setSequenceNumberFillColor(const QColor& color) {
    const auto& current = m_state.m_sequenceNumberStyle;
    const quint32 mixed = m_state.m_sequenceNumberStyleMixed;
    const bool enableFill = shouldEnableSolidFill(
        color, current.fill, current.fillStyle, (mixed & SnowCanvasSerialNumberStyleMixedFill) != 0,
        (mixed & SnowCanvasSerialNumberStyleMixedFillStyle) != 0);
    quint32 properties = SnowCanvasSerialNumberStyleMixedFill;
    if (enableFill)
        properties |= SnowCanvasSerialNumberStyleMixedFillStyle;
    commitSequenceNumberProperty(properties,
                                 [color, enableFill](SnowCanvasSerialNumberStyle& style) {
                                     if (!color.isValid() || (style.fill == color && !enableFill)) {
                                         return false;
                                     }
                                     style.fill = color;
                                     if (enableFill)
                                         style.fillStyle = SnowCanvasFillStyle::Solid;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::setSequenceNumberFillStyle(SnowCanvasFillStyle fillStyle) {
    commitSequenceNumberProperty(SnowCanvasSerialNumberStyleMixedFillStyle,
                                 [fillStyle](SnowCanvasSerialNumberStyle& style) {
                                     if (style.fillStyle == fillStyle) {
                                         return false;
                                     }
                                     style.fillStyle = fillStyle;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::setSequenceNumber(qint64 number) {
    if (m_state.m_sequenceNumberStyle.type == SnowCanvasSerialNumberType::Circle &&
        (m_state.m_sequenceNumberStyleMixed & SnowCanvasSerialNumberStyleMixedType) == 0) {
        return;
    }
    number = std::max<qint64>(0, number);
    commitSequenceNumberProperty(SnowCanvasSerialNumberStyleMixedNumber,
                                 [number](SnowCanvasSerialNumberStyle& style) {
                                     if (style.number == number) {
                                         return false;
                                     }
                                     style.number = number;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::setSequenceNumberFontSize(double fontSize) {
    if (!std::isfinite(fontSize))
        return;
    const double clamped = std::clamp(fontSize, snow_canvas_style_limits::minimumFontSize,
                                      snow_canvas_style_limits::maximumBadgeFontSize);
    commitSequenceNumberProperty(SnowCanvasSerialNumberStyleMixedFontSize,
                                 [clamped](SnowCanvasSerialNumberStyle& style) {
                                     if (qFuzzyCompare(style.fontSize + 1.0, clamped + 1.0)) {
                                         return false;
                                     }
                                     style.fontSize = clamped;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::cycleSequenceNumberFontSize() {
    const QVector<double>& values = m_state.m_textStyle.fontSizeValues();
    for (double value : values) {
        if (value > m_state.m_sequenceNumberStyle.fontSize) {
            setSequenceNumberFontSize(value);
            return;
        }
    }
    if (!values.isEmpty()) {
        setSequenceNumberFontSize(values.first());
    }
}

void ScreenshotToolPaletteStyleControls::setSequenceNumberFontFamily(const QString& fontFamily) {
    if (m_state.m_sequenceNumberStyle.type == SnowCanvasSerialNumberType::Circle &&
        (m_state.m_sequenceNumberStyleMixed & SnowCanvasSerialNumberStyleMixedType) == 0) {
        return;
    }
    const QString normalized = fontFamily.trimmed();
    commitSequenceNumberProperty(SnowCanvasSerialNumberStyleMixedFontFamily,
                                 [&normalized](SnowCanvasSerialNumberStyle& style) {
                                     if (style.fontFamily == normalized) {
                                         return false;
                                     }
                                     style.fontFamily = normalized;
                                     return true;
                                 });
}

void ScreenshotToolPaletteStyleControls::setStyleToolbarState(
    const SnowCanvasStyleToolbarState& state) {
    const auto editorInteracting = [](const auto& editor) {
        return editor != nullptr && editor->isInteracting();
    };
    if (state.source == SnowCanvasStyleToolbarSource::DefaultMagnifier ||
        state.source == SnowCanvasStyleToolbarSource::SelectedMagnifier) {
        const bool selected = state.source == SnowCanvasStyleToolbarSource::SelectedMagnifier;
        auto displayed = state.magnifierStyle;
        if (editorInteracting(m_magnifierColorEditor))
            displayed.stroke = m_state.magnifierStyle.stroke;
        const quint32 mixed = selected ? state.magnifierStyleMixed : 0;
        if (m_state.m_styleSource == state.source && m_state.magnifierStyle == displayed &&
            m_state.magnifierStyleMixed == mixed)
            return;
        m_state.m_styleSource = state.source;
        m_state.showingSelectedMagnifier = selected;
        m_state.magnifierStyle = displayed;
        m_state.magnifierStyleMixed = mixed;
        if (!selected)
            m_state.creationMagnifierStyle = displayed;
        updateMagnifierStyleControls();
        return;
    }
    if (state.source == SnowCanvasStyleToolbarSource::DefaultBracket ||
        state.source == SnowCanvasStyleToolbarSource::SelectedBracket) {
        const bool selected = state.source == SnowCanvasStyleToolbarSource::SelectedBracket;
        auto displayed = state.bracketStyle;
        if (editorInteracting(m_bracketColorEditor))
            displayed.stroke = m_state.bracketStyle.stroke;
        const quint32 mixed = selected ? state.bracketStyleMixed : 0;
        if (m_state.m_styleSource == state.source && m_state.bracketStyle == displayed &&
            m_state.bracketStyleMixed == mixed) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_styleStateNoopCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.state.noop");
            return;
        }
        quint32 changed = m_state.bracketStyleMixed ^ mixed;
        if (m_state.m_styleSource != state.source)
            changed = bracketProperty(SnowCanvasBracketStyleProperty::All);
        if (m_state.bracketStyle.symbolType != displayed.symbolType)
            changed |= bracketProperty(SnowCanvasBracketStyleProperty::Type);
        if (m_state.bracketStyle.stroke != displayed.stroke)
            changed |= bracketProperty(SnowCanvasBracketStyleProperty::Stroke);
        if (m_state.bracketStyle.symbolWidth != displayed.symbolWidth)
            changed |= bracketProperty(SnowCanvasBracketStyleProperty::Width);
        if (m_state.bracketStyle.strokeWidth != displayed.strokeWidth)
            changed |= bracketProperty(SnowCanvasBracketStyleProperty::StrokeWidth);
        m_state.m_styleSource = state.source;
        m_state.showingSelectedBracket = selected;
        m_state.bracketStyle = displayed;
        m_state.bracketStyleMixed = mixed;
        if (!selected)
            m_state.creationBracketStyle = displayed;
        updateBracketStyleControls(changed);
        return;
    }
    if (state.source == SnowCanvasStyleToolbarSource::DefaultAngle ||
        state.source == SnowCanvasStyleToolbarSource::SelectedAngle) {
        const bool selected = state.source == SnowCanvasStyleToolbarSource::SelectedAngle;
        auto displayed = state.angleStyle;
        if (editorInteracting(m_angleColorEditor))
            displayed.stroke = m_state.angleStyle.stroke;
        const quint32 mixed = selected ? state.angleStyleMixed : 0;
        if (m_state.m_styleSource == state.source && m_state.angleStyle == displayed &&
            m_state.angleStyleMixed == mixed) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_styleStateNoopCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.state.noop");
            return;
        }
        quint32 changed = m_state.angleStyleMixed ^ mixed;
        if (m_state.m_styleSource != state.source)
            changed = angleProperty(SnowCanvasAngleStyleProperty::All);
        if (m_state.angleStyle.stroke != displayed.stroke)
            changed |= angleProperty(SnowCanvasAngleStyleProperty::Stroke);
        if (m_state.angleStyle.strokeWidth != displayed.strokeWidth)
            changed |= angleProperty(SnowCanvasAngleStyleProperty::StrokeWidth);
        if (m_state.angleStyle.angleType != displayed.angleType)
            changed |= angleProperty(SnowCanvasAngleStyleProperty::Type);
        if (m_state.angleStyle.unit != displayed.unit)
            changed |= angleProperty(SnowCanvasAngleStyleProperty::Unit);
        if (m_state.angleStyle.decimalPlaces != displayed.decimalPlaces)
            changed |= angleProperty(SnowCanvasAngleStyleProperty::DecimalPlaces);
        m_state.m_styleSource = state.source;
        m_state.showingSelectedAngle = selected;
        m_state.angleStyle = displayed;
        m_state.angleStyleMixed = mixed;
        if (!selected)
            m_state.creationAngleStyle = displayed;
        updateAngleStyleControls(changed);
        return;
    }
    if (state.source == SnowCanvasStyleToolbarSource::DefaultDistance ||
        state.source == SnowCanvasStyleToolbarSource::SelectedDistance) {
        const bool selected = state.source == SnowCanvasStyleToolbarSource::SelectedDistance;
        auto displayed = state.distanceStyle;
        if (editorInteracting(m_distanceColorEditor))
            displayed.stroke = m_state.distanceStyle.stroke;
        const quint32 mixed = selected ? state.distanceStyleMixed : 0;
        if (m_state.m_styleSource == state.source && m_state.distanceStyle == displayed &&
            m_state.distanceStyleMixed == mixed &&
            m_state.distanceMeasuredLength == state.distanceMeasuredLength)
            return;
        m_state.m_styleSource = state.source;
        m_state.showingSelectedDistance = selected;
        m_state.distanceStyle = displayed;
        m_state.distanceStyleMixed = mixed;
        m_state.distanceMeasuredLength = state.distanceMeasuredLength;
        if (!selected)
            m_state.creationDistanceStyle = displayed;
        updateDistanceStyleControls();
        return;
    }

    if (state.source == SnowCanvasStyleToolbarSource::DefaultSpotlight ||
        state.source == SnowCanvasStyleToolbarSource::SelectedSpotlight) {
        m_state.showingSelectedSpotlight =
            state.source == SnowCanvasStyleToolbarSource::SelectedSpotlight;
        m_state.spotlightShape = state.shapeStyle.shape;
        m_state.spotlightCornerRadii = state.shapeStyle.cornerRadii;
        m_state.spotlightShapeMixed =
            m_state.showingSelectedSpotlight
                ? state.shapeStyleMixed &
                      (SnowCanvasShapeStyleMixedShape | SnowCanvasShapeStyleMixedCornerRadii)
                : 0;
        if (!m_state.showingSelectedSpotlight) {
            m_state.creationSpotlightShape = state.shapeStyle.shape;
            m_state.creationSpotlightCornerRadii = state.shapeStyle.cornerRadii;
        }
        updateSpotlightShapeControls();
        return;
    }
    const bool sequenceNumberStyleSource =
        state.source == SnowCanvasStyleToolbarSource::DefaultSerialNumber ||
        state.source == SnowCanvasStyleToolbarSource::SelectedSerialNumber;
    if (sequenceNumberStyleSource) {
        const bool selectedSequenceNumber =
            state.source == SnowCanvasStyleToolbarSource::SelectedSerialNumber;
        SnowCanvasSerialNumberStyle displayedStyle = state.serialNumberStyle;
        if (editorInteracting(m_sequenceNumberColorEditor)) {
            displayedStyle.color = m_state.m_sequenceNumberStyle.color;
        }
        if (editorInteracting(m_sequenceNumberFillEditor)) {
            displayedStyle.fill = m_state.m_sequenceNumberStyle.fill;
        }
        const quint32 mixed = selectedSequenceNumber ? state.serialNumberStyleMixed : 0;
        if (m_state.m_styleSource == state.source &&
            m_state.m_sequenceNumberStyle == displayedStyle &&
            m_state.m_sequenceNumberStyleMixed == mixed) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_styleStateNoopCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.state_noop");
            return;
        }
        const quint32 mixedChanged = m_state.m_sequenceNumberStyleMixed ^ mixed;
        quint32 groups = 0;
        if (m_state.m_styleSource != state.source) {
            groups = AllSequenceNumberRefreshes;
        } else {
            if (m_state.m_sequenceNumberStyle.number != displayedStyle.number ||
                (mixedChanged & SnowCanvasSerialNumberStyleMixedNumber) != 0)
                groups |= SequenceNumberValueRefresh;
            if (m_state.m_sequenceNumberStyle.color != displayedStyle.color ||
                (mixedChanged & SnowCanvasSerialNumberStyleMixedColor) != 0)
                groups |= SequenceNumberColorRefresh;
            if (m_state.m_sequenceNumberStyle.strokeRenderingStyle !=
                    displayedStyle.strokeRenderingStyle ||
                (mixedChanged & SnowCanvasSerialNumberStyleMixedStrokeRenderingStyle) != 0)
                groups |= SequenceNumberStrokeRenderingRefresh;
            if (m_state.m_sequenceNumberStyle.numericType != displayedStyle.numericType ||
                (mixedChanged & SnowCanvasSerialNumberStyleMixedNumericType) != 0)
                groups |= SequenceNumberNumericTypeRefresh;
            if (m_state.m_sequenceNumberStyle.type != displayedStyle.type ||
                (mixedChanged & SnowCanvasSerialNumberStyleMixedType) != 0)
                groups |= SequenceNumberTypeRefresh;
            if (m_state.m_sequenceNumberStyle.fill != displayedStyle.fill ||
                m_state.m_sequenceNumberStyle.fillStyle != displayedStyle.fillStyle ||
                (mixedChanged & (SnowCanvasSerialNumberStyleMixedFill |
                                 SnowCanvasSerialNumberStyleMixedFillStyle)) != 0)
                groups |= SequenceNumberFillRefresh;
            if (m_state.m_sequenceNumberStyle.fontSize != displayedStyle.fontSize ||
                (mixedChanged & SnowCanvasSerialNumberStyleMixedFontSize) != 0)
                groups |= SequenceNumberFontSizeRefresh;
            if (m_state.m_sequenceNumberStyle.fontFamily != displayedStyle.fontFamily ||
                (mixedChanged & SnowCanvasSerialNumberStyleMixedFontFamily) != 0)
                groups |= SequenceNumberFontFamilyRefresh;
        }
        m_state.m_styleSource = state.source;
        m_state.m_sequenceNumberStyleMixed = mixed;
        m_state.m_sequenceNumberStyle = displayedStyle;
        if (!selectedSequenceNumber) {
            m_state.m_creationSequenceNumberStyle = displayedStyle;
        }
        updateSequenceNumberStyleControls(groups);
        return;
    }

    const bool textStyleSource = state.source == SnowCanvasStyleToolbarSource::DefaultText ||
                                 state.source == SnowCanvasStyleToolbarSource::SelectedText;
    if (textStyleSource) {
        const bool selectedText = state.source == SnowCanvasStyleToolbarSource::SelectedText;
        SnowCanvasTextStyle displayedStyle = state.textStyle;
        if (editorInteracting(m_textColorEditor)) {
            displayedStyle.color = m_state.m_textStyle.textStyle().color;
        }
        if (editorInteracting(m_textStrokeEditor)) {
            displayedStyle.stroke = m_state.m_textStyle.textStyle().stroke;
        }
        if (editorInteracting(m_textFillEditor)) {
            displayedStyle.fill = m_state.m_textStyle.textStyle().fill;
        }
        const quint32 mixed = selectedText ? state.textStyleMixed : 0;
        const SnowCanvasTextStyle previous = m_state.m_textStyle.textStyle();
        m_state.m_textStyle.setTextStyle(displayedStyle);
        const SnowCanvasTextStyle normalized = m_state.m_textStyle.textStyle();
        if (m_state.m_styleSource == state.source && previous == normalized &&
            m_state.m_textStyleMixed == mixed) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_styleStateNoopCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.state_noop");
            return;
        }
        const quint32 mixedChanged = m_state.m_textStyleMixed ^ mixed;
        quint32 groups = 0;
        if (m_state.m_styleSource != state.source) {
            groups = AllTextRefreshes;
        } else {
            if (previous.color != normalized.color ||
                (mixedChanged & SnowCanvasTextStyleMixedColor) != 0)
                groups |= TextColorRefresh;
            if (previous.fontSize != normalized.fontSize ||
                (mixedChanged & SnowCanvasTextStyleMixedFontSize) != 0)
                groups |= TextFontSizeRefresh;
            if (previous.bold != normalized.bold || previous.italic != normalized.italic ||
                (mixedChanged & (SnowCanvasTextStyleMixedBold | SnowCanvasTextStyleMixedItalic)) !=
                    0)
                groups |= TextEmphasisRefresh;
            if (previous.fontFamily != normalized.fontFamily ||
                (mixedChanged & SnowCanvasTextStyleMixedFontFamily) != 0)
                groups |= TextFontFamilyRefresh;
            if (previous.stroke != normalized.stroke ||
                previous.strokeWidth != normalized.strokeWidth ||
                (mixedChanged &
                 (SnowCanvasTextStyleMixedStroke | SnowCanvasTextStyleMixedStrokeWidth)) != 0)
                groups |= TextStrokeRefresh;
            if (previous.fill != normalized.fill || previous.fillStyle != normalized.fillStyle ||
                (mixedChanged &
                 (SnowCanvasTextStyleMixedFill | SnowCanvasTextStyleMixedFillStyle)) != 0)
                groups |= TextFillRefresh;
            if (previous.cornerRadii != normalized.cornerRadii ||
                (mixedChanged & SnowCanvasTextStyleMixedCornerRadii) != 0)
                groups |= TextCornerRefresh;
            if (previous.horizontalAlign != normalized.horizontalAlign ||
                previous.verticalAlign != normalized.verticalAlign ||
                (mixedChanged & (SnowCanvasTextStyleMixedHorizontalAlign |
                                 SnowCanvasTextStyleMixedVerticalAlign)) != 0)
                groups |= TextAlignmentRefresh;
        }
        m_state.m_styleSource = state.source;
        m_state.m_showingSelectedTextStyle = selectedText;
        m_state.m_textStyleMixed = mixed;
        updateTextStyleControls(groups);
        return;
    }

    const bool arrowStyleSource = state.source == SnowCanvasStyleToolbarSource::DefaultArrow ||
                                  state.source == SnowCanvasStyleToolbarSource::SelectedArrow;
    if (arrowStyleSource) {
        const bool selectedArrow = state.source == SnowCanvasStyleToolbarSource::SelectedArrow;
        SnowCanvasArrowStyle displayedStyle = arrowStyleFromShapeStyle(state.shapeStyle);
        if (editorInteracting(m_arrowOutlineEditor)) {
            displayedStyle.arrowOutlineColor = m_state.m_arrowStyle.arrowOutlineColor;
        }
        if (editorInteracting(m_arrowStrokeEditor)) {
            displayedStyle.stroke = m_state.m_arrowStyle.stroke;
        }
        const quint32 mixed = selectedArrow ? state.shapeStyleMixed : 0;
        if (m_state.m_styleSource == state.source && m_state.m_arrowStyle == displayedStyle &&
            m_state.m_selectedStyleMixed == mixed) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_styleStateNoopCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.state_noop");
            return;
        }
        const quint32 mixedChanged = m_state.m_selectedStyleMixed ^ mixed;
        quint32 groups = 0;
        if (m_state.m_styleSource != state.source) {
            groups = AllShapeRefreshes;
        } else {
            if (m_state.m_arrowStyle.strokeWidth != displayedStyle.strokeWidth ||
                (mixedChanged & SnowCanvasShapeStyleMixedStrokeWidth) != 0)
                groups |= ShapeStrokeWidthRefresh;
            if (m_state.m_arrowStyle.stroke != displayedStyle.stroke ||
                m_state.m_arrowStyle.strokeStyle != displayedStyle.strokeStyle ||
                m_state.m_arrowStyle.strokeRenderingStyle != displayedStyle.strokeRenderingStyle ||
                (mixedChanged &
                 (SnowCanvasShapeStyleMixedStroke | SnowCanvasShapeStyleMixedStrokeStyle |
                  SnowCanvasShapeStyleMixedStrokeRenderingStyle)) != 0)
                groups |= ShapeStrokeRefresh;
            if (m_state.m_arrowStyle.arrowOutlineWidth != displayedStyle.arrowOutlineWidth ||
                m_state.m_arrowStyle.arrowOutlineColor != displayedStyle.arrowOutlineColor ||
                (mixedChanged & (SnowCanvasShapeStyleMixedArrowOutlineWidth |
                                 SnowCanvasShapeStyleMixedArrowOutlineColor)) != 0)
                groups |= ShapeArrowOutlineRefresh;
            if (m_state.m_arrowStyle.arrowRatio != displayedStyle.arrowRatio ||
                (mixedChanged & SnowCanvasShapeStyleMixedArrowRatio) != 0)
                groups |= ShapeArrowheadsRefresh;
            if (m_state.m_arrowStyle.arrowShaftType != displayedStyle.arrowShaftType ||
                (mixedChanged & SnowCanvasShapeStyleMixedArrowShaftType) != 0)
                groups |= ShapeArrowheadsRefresh;
            if (m_state.m_arrowStyle.arrowType != displayedStyle.arrowType ||
                (mixedChanged & SnowCanvasShapeStyleMixedArrowType) != 0)
                groups |= ShapeArrowTypeRefresh;
            if (m_state.m_arrowStyle.startArrowhead != displayedStyle.startArrowhead ||
                m_state.m_arrowStyle.endArrowhead != displayedStyle.endArrowhead ||
                (mixedChanged & (SnowCanvasShapeStyleMixedStartArrowhead |
                                 SnowCanvasShapeStyleMixedEndArrowhead)) != 0)
                groups |= ShapeArrowheadsRefresh;
        }
        m_state.m_styleSource = state.source;
        m_state.m_showingSelectedStyle = selectedArrow;
        m_state.m_selectedStyleMixed = mixed;
        m_state.m_arrowStyle = displayedStyle;
        updateArrowStyleControls(groups);
        return;
    }

    const bool brushHighlightStyleSource =
        state.source == SnowCanvasStyleToolbarSource::DefaultPenHighlight ||
        state.source == SnowCanvasStyleToolbarSource::SelectedPenHighlight;
    if (brushHighlightStyleSource) {
        const bool selectedBrushHighlight =
            state.source == SnowCanvasStyleToolbarSource::SelectedPenHighlight;
        SnowCanvasShapeStyle displayedStyle = state.shapeStyle;
        if (editorInteracting(m_brushHighlightColorEditor)) {
            displayedStyle.stroke = m_state.m_brushHighlightStyle.stroke;
        }
        const quint32 mixed = selectedBrushHighlight ? state.shapeStyleMixed : 0;
        if (m_state.m_styleSource == state.source &&
            m_state.m_brushHighlightStyle == displayedStyle &&
            m_state.m_selectedStyleMixed == mixed) {
#if defined(SNOW_SHOT_TEST_HOOKS)
            ++m_styleStateNoopCount;
#endif
            SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.state_noop");
            return;
        }
        const quint32 mixedChanged = m_state.m_selectedStyleMixed ^ mixed;
        quint32 groups = 0;
        if (m_state.m_styleSource != state.source)
            groups = AllShapeRefreshes;
        else {
            if (m_state.m_brushHighlightStyle.stroke != displayedStyle.stroke ||
                (mixedChanged & SnowCanvasShapeStyleMixedStroke) != 0)
                groups |= ShapeStrokeRefresh;
            if (m_state.m_brushHighlightStyle.strokeWidth != displayedStyle.strokeWidth ||
                (mixedChanged & SnowCanvasShapeStyleMixedStrokeWidth) != 0)
                groups |= ShapeStrokeWidthRefresh;
        }
        m_state.m_styleSource = state.source;
        m_state.m_showingSelectedStyle = selectedBrushHighlight;
        m_state.m_selectedStyleMixed = mixed;
        m_state.m_brushHighlightStyle = displayedStyle;
        if (!selectedBrushHighlight) {
            m_state.m_creationBrushHighlightStyle = displayedStyle;
        }
        updateBrushHighlightStyleControls(groups);
        return;
    }

    const bool lineStyleSource = state.source == SnowCanvasStyleToolbarSource::DefaultLine ||
                                 state.source == SnowCanvasStyleToolbarSource::SelectedLine;
    const bool brushStyleSource = state.source == SnowCanvasStyleToolbarSource::DefaultFreeDraw ||
                                  state.source == SnowCanvasStyleToolbarSource::SelectedFreeDraw;
    const bool highlightStyleSource =
        state.source == SnowCanvasStyleToolbarSource::DefaultRectangleHighlight ||
        state.source == SnowCanvasStyleToolbarSource::SelectedRectangleHighlight;
    const bool speechBubbleStyleSource =
        state.source == SnowCanvasStyleToolbarSource::DefaultSpeechBubble ||
        state.source == SnowCanvasStyleToolbarSource::SelectedSpeechBubble;
    const bool rectangleStyleSource =
        state.source == SnowCanvasStyleToolbarSource::DefaultRectangle ||
        state.source == SnowCanvasStyleToolbarSource::SelectedRectangle;
    if (!rectangleStyleSource && !speechBubbleStyleSource && !lineStyleSource &&
        !brushStyleSource && !highlightStyleSource) {
        return;
    }
    const bool selectedShape =
        state.source == SnowCanvasStyleToolbarSource::SelectedSpeechBubble ||
        state.source == SnowCanvasStyleToolbarSource::SelectedRectangle ||
        state.source == SnowCanvasStyleToolbarSource::SelectedLine ||
        state.source == SnowCanvasStyleToolbarSource::SelectedFreeDraw ||
        state.source == SnowCanvasStyleToolbarSource::SelectedRectangleHighlight;
    auto& displayedModel = highlightStyleSource      ? m_state.m_highlightStyle
                           : brushStyleSource        ? m_state.m_brushStyle
                           : lineStyleSource         ? m_state.m_lineStyle
                           : speechBubbleStyleSource ? m_state.m_speechBubbleStyle
                                                     : m_state.m_rectangleStyle;
    auto& creationModel = highlightStyleSource      ? m_state.m_creationHighlightStyle
                          : brushStyleSource        ? m_state.m_creationBrushStyle
                          : lineStyleSource         ? m_state.m_creationLineStyle
                          : speechBubbleStyleSource ? m_state.m_creationSpeechBubbleStyle
                                                    : m_state.m_creationRectangleStyle;
    SnowCanvasShapeStyle displayedStyle = state.shapeStyle;
    if (lineStyleSource && displayedStyle.arrowType != SnowCanvasArrowType::Straight &&
        displayedStyle.arrowType != SnowCanvasArrowType::Curve) {
        displayedStyle.arrowType = SnowCanvasArrowType::Curve;
    }
    if (editorInteracting(m_shapeStrokeEditor)) {
        displayedStyle.stroke = displayedModel.strokeColor();
    }
    if (highlightStyleSource && editorInteracting(m_highlightColorEditor)) {
        displayedStyle.fill = displayedModel.fillColor();
    }
    if (highlightStyleSource && editorInteracting(m_highlightStrokeEditor)) {
        displayedStyle.stroke = displayedModel.strokeColor();
    }
    const quint32 mixed = selectedShape ? state.shapeStyleMixed : 0;
    if (m_state.m_styleSource == state.source &&
        displayedModel.rectangleStyle() == displayedStyle &&
        m_state.m_selectedStyleMixed == mixed) {
#if defined(SNOW_SHOT_TEST_HOOKS)
        ++m_styleStateNoopCount;
#endif
        SNOW_SHOT_TOOLBAR_PERF_COUNTER("style.state_noop");
        return;
    }
    m_state.m_lineControlsActive = lineStyleSource;
    m_state.m_speechBubbleControlsActive = speechBubbleStyleSource;
    m_state.m_brushControlsActive = brushStyleSource;
    m_state.m_highlightControlsActive = highlightStyleSource;
    m_state.m_showingSelectedStyle = selectedShape;
    updateRectangleOnlyControlsVisibility();
    const SnowCanvasShapeStyle previous = displayedModel.rectangleStyle();
    const quint32 mixedChanged = m_state.m_selectedStyleMixed ^ mixed;
    quint32 groups = 0;
    if (m_state.m_styleSource != state.source)
        groups = AllShapeRefreshes;
    else {
        if (previous.shape != displayedStyle.shape ||
            previous.highlightShape != displayedStyle.highlightShape ||
            (mixedChanged &
             (SnowCanvasShapeStyleMixedShape | SnowCanvasShapeStyleMixedHighlightShape)) != 0)
            groups |= ShapeModeRefresh;
        if (previous.strokeWidth != displayedStyle.strokeWidth ||
            (mixedChanged & SnowCanvasShapeStyleMixedStrokeWidth) != 0)
            groups |= ShapeStrokeWidthRefresh;
        if (previous.brushMode != displayedStyle.brushMode ||
            (mixedChanged & SnowCanvasShapeStyleMixedBrushMode) != 0)
            groups |= ShapeBrushModeRefresh;
        if (previous.stroke != displayedStyle.stroke ||
            previous.strokeStyle != displayedStyle.strokeStyle ||
            previous.strokeRenderingStyle != displayedStyle.strokeRenderingStyle ||
            (mixedChanged &
             (SnowCanvasShapeStyleMixedStroke | SnowCanvasShapeStyleMixedStrokeStyle |
              SnowCanvasShapeStyleMixedStrokeRenderingStyle)) != 0)
            groups |= ShapeStrokeRefresh;
        if (previous.fill != displayedStyle.fill ||
            previous.fillStyle != displayedStyle.fillStyle ||
            (mixedChanged & (SnowCanvasShapeStyleMixedFill | SnowCanvasShapeStyleMixedFillStyle)) !=
                0)
            groups |= ShapeFillRefresh;
        if (previous.cornerRadii != displayedStyle.cornerRadii ||
            (mixedChanged & SnowCanvasShapeStyleMixedCornerRadii) != 0)
            groups |= ShapeCornerRefresh;
        if (lineStyleSource && (previous.arrowType != displayedStyle.arrowType ||
                                (mixedChanged & SnowCanvasShapeStyleMixedArrowType) != 0))
            groups |= ShapeArrowTypeRefresh;
    }
    m_state.m_styleSource = state.source;
    if (m_state.m_showingSelectedStyle) {
        displayedModel.setRectangleStyle(displayedStyle);
        m_state.m_selectedStyleMixed = mixed;
    } else {
        creationModel.setRectangleStyle(displayedStyle);
        displayedModel.setRectangleStyle(displayedStyle);
        m_state.m_selectedStyleMixed = 0;
    }
    updateRectangleStyleControls(groups);
}
