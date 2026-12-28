#include "snow_shot/presentation/components/shortcutkeyrow.h"
#include "snow_shot/presentation/components/formfields.h"
#include "widgets/detail/pointer_region.h"
#include "snow_shot/presentation/shortcutdisplaytext.h"
#include "snow_shot/presentation/wheeladjustmentcursor.h"
#include "snow_shot/presentation/windowcloseshortcut.h"

#include "snow_shot/shortcuts/shortcutrecorder.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/components/infotooltipicon.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/components/shortcutconfigurationbutton.h"
#include "snow_shot/presentation/styles/mainwindowcomponenttoken.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"

#include "antd_icons.h"
#include "theme/theme.h"
#include "widgets/alert.h"
#include "widgets/button.h"
#include "widgets/button_style.h"
#include "widgets/detail/button_rendering.h"
#include "widgets/input_line_edit.h"
#include "widgets/modal.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <QAbstractButton>
#include <QCoreApplication>
#include <QEvent>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLayoutItem>
#include <QPainter>
#include <QPaintEvent>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPixmap>
#include <QPointer>
#include <QRect>
#include <QObject>
#include <QSize>
#include <QSizePolicy>
#include <QString>
#include <QStringList>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QVector>
#include <QVBoxLayout>
#include <QWheelEvent>

namespace {
namespace outlined_icons = adqt::icons::antd::outlined;
namespace fields = snow_shot::presentation::components::form_fields;
using snow_shot::presentation::GlobalShortcutFailureReason;
using snow_shot::presentation::ShortcutConflictOwner;

QString cssColor(const QColor& color) {
    if (color.alpha() == 255) {
        return color.name(QColor::HexRgb);
    }

    return QStringLiteral("rgba(%1, %2, %3, %4)")
        .arg(color.red())
        .arg(color.green())
        .arg(color.blue())
        .arg(color.alpha());
}

QColor shortcutStatusColor(snow_shot::presentation::GlobalShortcutStatus status,
                           const snow_shot::presentation::styles::ThemeMapColorToken& map) {
    switch (status) {
    case snow_shot::presentation::GlobalShortcutStatus::Registered:
        return map.presetColorHover.value(QStringLiteral("green"), map.colorSuccess);
    case snow_shot::presentation::GlobalShortcutStatus::PartiallyRegistered:
        return map.presetColorHover.value(QStringLiteral("orange"), map.colorWarning);
    case snow_shot::presentation::GlobalShortcutStatus::Failed:
        return map.colorError;
    case snow_shot::presentation::GlobalShortcutStatus::Unset:
    case snow_shot::presentation::GlobalShortcutStatus::Disabled:
        return map.colorTextTertiary;
    }
    return map.colorError;
}

QColor registrationStatusColor(snow_shot::presentation::GlobalShortcutStatus status,
                               const snow_shot::presentation::styles::ThemeMapColorToken& map) {
    return shortcutStatusColor(status, map);
}

constexpr int SHORTCUT_CONFIG_MODAL_WIDTH = 520;

class ShortcutRegistrationSuspensionGuard final : public QObject {
  public:
    ShortcutRegistrationSuspensionGuard(std::optional<quint64> token,
                                        std::function<void(quint64)> resume, QObject* parent)
        : QObject(parent), m_token(token), m_resume(std::move(resume)) {}

    ~ShortcutRegistrationSuspensionGuard() override {
        resume();
    }

    void resume() {
        if (!m_token.has_value() || !m_resume) {
            return;
        }
        m_resume(*m_token);
        m_token.reset();
    }

  private:
    std::optional<quint64> m_token;
    std::function<void(quint64)> m_resume;
};

bool isModifierOnlyKey(int key) {
    return key == Qt::Key_Control || key == Qt::Key_Alt || key == Qt::Key_Meta ||
           key == Qt::Key_AltGr || key == Qt::Key_Super_L || key == Qt::Key_Super_R;
}

snow_shot::shortcuts::ShortcutPolicy shortcutPolicy(ShortcutKeyRowConfig::ValidationScope scope) {
    using Scope = ShortcutKeyRowConfig::ValidationScope;
    return scope == Scope::GlobalShortcut || scope == Scope::WindowsContextMenu
               ? snow_shot::shortcuts::ShortcutPolicy::Native
               : snow_shot::shortcuts::ShortcutPolicy::Application;
}

QString
shortcutValidationMessage(const snow_shot::presentation::GlobalShortcutValidationResult& validation,
                          const snow_shot::shortcuts::ShortcutBinding& attemptedShortcut,
                          ShortcutKeyRowConfig::ValidationScope validationScope) {
    const QString displayShortcut = snow_shot::shortcuts::formatShortcutDisplayText(
        attemptedShortcut, shortcutPolicy(validationScope));
    const bool accessKey =
        validationScope == ShortcutKeyRowConfig::ValidationScope::WindowsContextMenu;
    if (validation.failureReason == GlobalShortcutFailureReason::AlreadyInUse) {
        if (accessKey)
            return QObject::tr("This context menu access key is already assigned");
        return displayShortcut.isEmpty()
                   ? QObject::tr("This shortcut is already assigned")
                   : QObject::tr("%1 is already assigned").arg(displayShortcut);
    }
    if (accessKey) {
        return QObject::tr("Use one letter (A–Z) or digit (0–9) without modifier keys");
    }
    if (validationScope == ShortcutKeyRowConfig::ValidationScope::SharedShortcut) {
        return displayShortcut.isEmpty()
                   ? QObject::tr("This key cannot be used as a shared shortcut, try another key")
                   : QObject::tr("%1 cannot be used as a shared shortcut, try another key")
                         .arg(displayShortcut);
    }
    if (validationScope == ShortcutKeyRowConfig::ValidationScope::ScreenshotShortcut) {
        return displayShortcut.isEmpty()
                   ? QObject::tr(
                         "This key cannot be used as a screenshot shortcut, try another key")
                   : QObject::tr("%1 cannot be used as a screenshot shortcut, try another key")
                         .arg(displayShortcut);
    }
    if (validationScope == ShortcutKeyRowConfig::ValidationScope::DrawingShortcut) {
        return displayShortcut.isEmpty()
                   ? QObject::tr(
                         "This key cannot be used as an annotation shortcut, try another key")
                   : QObject::tr("%1 cannot be used as an annotation shortcut, try another key")
                         .arg(displayShortcut);
    }
    if (validationScope == ShortcutKeyRowConfig::ValidationScope::PinnedWindowShortcut) {
        return displayShortcut.isEmpty()
                   ? QObject::tr(
                         "This key cannot be used as a pinned window shortcut, try another key")
                   : QObject::tr("%1 cannot be used as a pinned window shortcut, try another key")
                         .arg(displayShortcut);
    }
    if (validationScope == ShortcutKeyRowConfig::ValidationScope::RecordingShortcut) {
        return displayShortcut.isEmpty()
                   ? QObject::tr("This key cannot be used as a recording shortcut, try another key")
                   : QObject::tr("%1 cannot be used as a recording shortcut, try another key")
                         .arg(displayShortcut);
    }

    if (validation.failureReason ==
        snow_shot::presentation::GlobalShortcutFailureReason::UnsupportedPlatform) {
        return QObject::tr("Global shortcuts are not supported on this platform");
    }

    if (!displayShortcut.isEmpty()) {
        return QObject::tr("%1 cannot be registered as a global shortcut, try another key")
            .arg(displayShortcut);
    }
    return QObject::tr("This key cannot be registered as a global shortcut, try another key");
}

class ShortcutConfigInfoButton final : public adqt::widgets::AdButton {
  public:
    explicit ShortcutConfigInfoButton(
        const snow_shot::presentation::styles::ThemeAliasMetricToken& metric,
        ShortcutKeyRowConfig::ValidationScope validationScope, QWidget* parent = nullptr)
        : adqt::widgets::AdButton(parent), m_infoGap(metric.marginXS),
          m_info(new InfoTooltipIcon(metric.fontSize, this)) {
        m_info->setObjectName(QStringLiteral("shortcutConfigValidationTooltipTrigger"));
        m_info->setProperty("inlineGap", m_infoGap);
        if (validationScope == ShortcutKeyRowConfig::ValidationScope::SharedShortcut) {
            m_info->setAccessibleName(QObject::tr("Invalid shared shortcut"));
        } else if (validationScope == ShortcutKeyRowConfig::ValidationScope::ScreenshotShortcut) {
            m_info->setAccessibleName(QObject::tr("Invalid screenshot shortcut"));
        } else if (validationScope == ShortcutKeyRowConfig::ValidationScope::DrawingShortcut) {
            m_info->setAccessibleName(QObject::tr("Invalid annotation shortcut"));
        } else if (validationScope == ShortcutKeyRowConfig::ValidationScope::PinnedWindowShortcut) {
            m_info->setAccessibleName(QObject::tr("Invalid pinned window shortcut"));
        } else if (validationScope == ShortcutKeyRowConfig::ValidationScope::RecordingShortcut) {
            m_info->setAccessibleName(QObject::tr("Invalid recording shortcut"));
        } else if (validationScope == ShortcutKeyRowConfig::ValidationScope::WindowsContextMenu) {
            m_info->setAccessibleName(QObject::tr("Invalid context menu access key"));
        } else {
            m_info->setAccessibleName(QObject::tr("Invalid global shortcut"));
        }
    }

    void setTooltipText(const QString& text) {
        m_info->setTooltipText(text);
    }

    QSize sizeHint() const override {
        const adqt::widgets::detail::ButtonVisualStyle style = buttonVisualStyle();
        const QFontMetricsF fontMetrics(style.metrics.font);
        const int textWidth = static_cast<int>(std::ceil(fontMetrics.horizontalAdvance(text())));
        const int horizontalFrameWidth =
            (style.metrics.horizontalPadding + style.metrics.borderWidth) * 2;
        return QSize(horizontalFrameWidth + busyIndicatorSlotWidth(style.metrics) + textWidth +
                         m_infoGap + m_info->width(),
                     style.metrics.height);
    }

  protected:
    bool event(QEvent* event) override {
        const bool handled = adqt::widgets::AdButton::event(event);
        const QEvent::Type type = event->type();
        if (type == QEvent::Enter || type == QEvent::Leave || type == QEvent::MouseButtonPress ||
            type == QEvent::MouseButtonRelease || type == QEvent::EnabledChange) {
            syncInfoColor();
        }
        return handled;
    }

    void resizeEvent(QResizeEvent* event) override {
        adqt::widgets::AdButton::resizeEvent(event);
        syncInfoGeometry();
    }

    void paintEvent(QPaintEvent* event) override {
        (void)event;

        const adqt::widgets::detail::ButtonVisualStyle style = buttonVisualStyle();
        const adqt::widgets::detail::ButtonStateStyle& state = buttonState(style);
        const auto& metrics = style.metrics;

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);

        const bool joinedLeft = false;
        const bool joinedRight = false;
        const QRectF rawBorderRect = adqt::widgets::detail::joinedButtonBorderRect(
            rect(), metrics.borderWidth, joinedLeft, joinedRight);
        const QRectF shapeRect =
            adqt::widgets::detail::resolveButtonShapeRect(rawBorderRect, shape());
        const adqt::widgets::detail::ButtonCornerRadii corners =
            adqt::widgets::detail::resolveButtonCorners(shape(), shapeRect, metrics.borderRadius,
                                                        joinedLeft, joinedRight);
        const QPainterPath buttonPath = adqt::widgets::detail::roundedButtonPath(
            shapeRect, corners.topLeft, corners.topRight, corners.bottomRight, corners.bottomLeft);
        painter.fillPath(buttonPath, state.background);

        if (metrics.borderWidth > 0 && state.border.alpha() > 0) {
            painter.setPen(QPen(state.border, metrics.borderWidth, state.borderStyle));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(buttonPath);
        }

        const ContentLayout layout = contentLayout(metrics);
        painter.setFont(metrics.font);

        QColor contentColor = state.text;
        if (busy()) {
            contentColor.setAlphaF(contentColor.alphaF() * 0.72F);
        }

        if (busy()) {
            drawSpinner(painter, layout.spinnerRect, contentColor);
        }

        painter.setPen(contentColor);
        painter.drawText(layout.textRect, Qt::AlignLeft | Qt::AlignVCenter, layout.displayText);

        m_info->setGeometry(layout.infoRect);
        m_info->setIconColor(contentColor);
        m_info->raise();
    }

  private:
    adqt::widgets::detail::ButtonVisualStyle buttonVisualStyle() const {
        adqt::widgets::detail::ButtonStyleInput input;
        input.buttonStyle = buttonStyle();
        input.accentRole = accentRole();
        input.sizeClass = sizeClass();
        input.flat = isFlat();
        input.defaultButton = isDefault();
        input.hasMenu = menu() != nullptr;
        input.baseFont = font();
        return adqt::widgets::detail::resolveButtonVisualStyle(
            input, adqt::theme::ThemeManager::instance().resolve(this));
    }

    const adqt::widgets::detail::ButtonStateStyle&
    buttonState(const adqt::widgets::detail::ButtonVisualStyle& style) const {
        if (!isEnabled()) {
            return style.disabled;
        }
        if (isDown()) {
            return style.active;
        }
        if (isChecked()) {
            return style.checked;
        }
        return adqt::widgets::detail::widgetHovered(this) ? style.hover : style.normal;
    }

    void syncInfoColor() {
        const adqt::widgets::detail::ButtonVisualStyle style = buttonVisualStyle();
        QColor infoColor = buttonState(style).text;
        if (busy()) {
            infoColor.setAlphaF(infoColor.alphaF() * 0.72F);
        }
        m_info->setIconColor(infoColor);
    }

    struct ContentLayout {
        QString displayText;
        QRect spinnerRect;
        QRect textRect;
        QRect infoRect;
    };

    ContentLayout contentLayout(const adqt::widgets::detail::ButtonMetrics& metrics) const {
        const int contentInset = metrics.horizontalPadding + metrics.borderWidth;
        const QRect contentRect =
            rect().adjusted(contentInset, metrics.borderWidth, -contentInset, -metrics.borderWidth);
        const int busySlotWidth = busyIndicatorSlotWidth(metrics);
        const int availableTextWidth =
            std::max(0, contentRect.width() - busySlotWidth - m_infoGap - m_info->width());
        const QFontMetricsF fontMetrics(metrics.font);
        const QString displayText =
            fontMetrics.elidedText(text(), Qt::ElideRight, availableTextWidth);
        // Elision compares fractional advances, so round up both the requested
        // width and the painted text slot to keep a fully fitting label intact.
        const int textWidth =
            static_cast<int>(std::ceil(fontMetrics.horizontalAdvance(displayText)));
        const int contentWidth = busySlotWidth + textWidth + m_infoGap + m_info->width();
        const int startX =
            contentRect.left() + std::max(0, (contentRect.width() - contentWidth) / 2);
        const int textX = startX + busySlotWidth;
        const int indicatorSide = busyIndicatorSide(metrics);
        return {
            displayText,
            QRect(startX, (height() - indicatorSide) / 2, indicatorSide, indicatorSide),
            QRect(textX, contentRect.top(), textWidth, contentRect.height()),
            QRect(textX + textWidth + m_infoGap, (height() - m_info->height()) / 2, m_info->width(),
                  m_info->height()),
        };
    }

    void syncInfoGeometry() {
        m_info->setGeometry(contentLayout(buttonVisualStyle().metrics).infoRect);
        m_info->raise();
    }

    static int busyIndicatorSide(const adqt::widgets::detail::ButtonMetrics& metrics) {
        return std::max(10, metrics.font.pixelSize());
    }

    int busyIndicatorSlotWidth(const adqt::widgets::detail::ButtonMetrics& metrics) const {
        return busy() ? busyIndicatorSide(metrics) + metrics.iconGap : 0;
    }

    int m_infoGap = 6;
    InfoTooltipIcon* m_info = nullptr;
};

class GlobalShortcutInfoLabel final : public QLabel {
  public:
    GlobalShortcutInfoLabel(const snow_shot::presentation::styles::ThemeColorScheme& scheme,
                            QWidget* parent)
        : QLabel(parent) {
        setTextFormat(Qt::RichText);
        setWordWrap(true);
        setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
        setFocusPolicy(Qt::StrongFocus);
        QPalette palette = this->palette();
        palette.setColor(QPalette::WindowText, scheme.map.colorText);
        palette.setColor(QPalette::Link, scheme.map.colorLink);
        palette.setColor(QPalette::LinkVisited, scheme.map.colorLink);
        setPalette(palette);
        retranslateUi();
    }

    void retranslateUi() {
        //: %1 is a link to the Application shortcuts settings page.
        const QString message = ShortcutKeyRow::tr(
            "<p>Global shortcuts let you trigger configured actions at any time, from any "
            "application. If you only want to trigger an action within the screenshot window, "
            "configure it under %1 instead.</p>");
        const QString title =
            QCoreApplication::translate("SettingsCatalog", "Application shortcuts");
        const QString link = QStringLiteral("<a href=\"application-shortcuts\"><b>%1</b></a>")
                                 .arg(title.toHtmlEscaped());
        const QString html = message.arg(link);
        setText(html);
        setAccessibleName(QTextDocumentFragment::fromHtml(html).toPlainText());
    }

  protected:
    void focusInEvent(QFocusEvent* event) override {
        QLabel::focusInEvent(event);
        // Enter activates the focused anchor. Select it on the first Tab into the label.
        if (event->reason() == Qt::TabFocusReason || event->reason() == Qt::BacktabFocusReason) {
            focusNextPrevChild(event->reason() == Qt::TabFocusReason);
        }
    }
};

class ShortcutKeyConfigContent final : public QWidget {
  public:
    struct KeyConfig {
        snow_shot::shortcuts::ShortcutBinding binding;
        int index = 0;
    };

    explicit ShortcutKeyConfigContent(
        const snow_shot::shortcuts::ShortcutBindingList& currentShortcuts,
        const snow_shot::presentation::styles::ThemeColorScheme& colorScheme, int maxShortcutCount,
        std::function<snow_shot::presentation::GlobalShortcutValidationResult(
            const snow_shot::shortcuts::ShortcutBinding&)>
            shortcutValidator,
        const std::function<QString(const ShortcutConflictOwner&)>& conflictTitle,
        const ShortcutKeyRowConfig::ConflictClearer& clearConflict,
        ShortcutKeyRowConfig::ValidationScope validationScope, bool allowModifierOnlyAlt,
        QWidget* parent = nullptr)
        : QWidget(parent), m_colorScheme(colorScheme),
          m_maxShortcutCount(std::max(1, maxShortcutCount)),
          m_shortcutValidator(std::move(shortcutValidator)), m_conflictTitle(conflictTitle),
          m_clearConflict(clearConflict), m_validationScope(validationScope),
          m_allowModifierOnlyAlt(allowModifierOnlyAlt) {
        setObjectName(QStringLiteral("shortcutConfigContent"));
        setFocusPolicy(Qt::StrongFocus);

        const auto& metric = m_colorScheme.metricAlias;
        auto* rootLayout = new QVBoxLayout(this);
        rootLayout->setContentsMargins(0, 0, 0, 0);
        rootLayout->setSpacing(metric.margin);

        if (m_validationScope == ShortcutKeyRowConfig::ValidationScope::GlobalShortcut &&
            !snow_shot::storage::GlobalShortcutSettings().infoAlertDismissed()) {
            rootLayout->addWidget(createGlobalShortcutAlert());
        }

        m_keyListLayout = new QVBoxLayout;
        m_keyListLayout->setContentsMargins(0, 0, 0, 0);
        m_keyListLayout->setSpacing(metric.margin);
        rootLayout->addLayout(m_keyListLayout);

        m_addButton = new adqt::widgets::AdButton(QObject::tr("Add shortcut"), this);
        m_addButton->setObjectName(QStringLiteral("shortcutConfigAddButton"));
        m_addButton->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Dashed);
        m_addButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
        m_addButton->setShape(adqt::widgets::AdButton::Shape::Rounded);
        m_addButton->setIconRef(outlined_icons::Plus());
        m_addButton->setCursor(Qt::PointingHandCursor);
        m_addButton->setFixedHeight(metric.controlHeight);
        m_addButton->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        rootLayout->addWidget(m_addButton);

        connect(m_addButton, &QAbstractButton::clicked, this, [this]() { addKeyConfig(); });

        for (const snow_shot::shortcuts::ShortcutBinding& binding : currentShortcuts) {
            if (m_keyConfigs.size() >= m_maxShortcutCount) {
                break;
            }

            if (!binding.portableText.isEmpty()) {
                m_keyConfigs.push_back({binding, m_nextConfigIndex++});
            }
        }
        if (m_keyConfigs.isEmpty()) {
            m_keyConfigs.push_back({{}, m_nextConfigIndex++});
        }

        if (m_keyConfigs.size() == 1 && m_keyConfigs.first().binding.portableText.isEmpty()) {
            m_recordingConfigIndex = m_keyConfigs.first().index;
        }

        connect(&snow_shot::shortcuts::ShortcutDisplayService::instance(),
                &snow_shot::shortcuts::ShortcutDisplayService::displayChanged, this,
                [this]() { rebuildKeyConfigRows(); });

        rebuildKeyConfigRows();
        applyTheme(m_colorScheme);
    }

    ~ShortcutKeyConfigContent() override {
        stopRecording();
    }

    snow_shot::shortcuts::ShortcutBindingList selectedShortcuts() const {
        return collectShortcuts(false);
    }

    snow_shot::shortcuts::ShortcutBindingList draftShortcuts() const {
        return collectShortcuts(true);
    }

    void setDraftShortcuts(const snow_shot::shortcuts::ShortcutBindingList& shortcuts) {
        if (draftShortcuts() == shortcuts) {
            return;
        }
        stopRecording();
        m_keyConfigs.clear();
        for (const auto& shortcut : shortcuts) {
            if (m_keyConfigs.size() >= m_maxShortcutCount) {
                break;
            }
            if (!shortcut.portableText.isEmpty()) {
                m_keyConfigs.push_back({shortcut, m_nextConfigIndex++});
            }
        }
        if (m_keyConfigs.isEmpty()) {
            m_keyConfigs.push_back({{}, m_nextConfigIndex++});
            m_recordingConfigIndex = m_keyConfigs.first().index;
        }
        rebuildKeyConfigRows();
    }

    bool canAcceptDialog() const {
        return m_recordingConfigIndex < 0 || !m_pendingShortcut.portableText.isEmpty();
    }

    void commitPendingShortcut() {
        if (m_recordingConfigIndex >= 0 && !m_pendingShortcut.portableText.isEmpty()) {
            applyPendingShortcut();
        }
    }

    void focusInitialControl() {
        setFocus(Qt::OtherFocusReason);
        ensureKeyboardGrabbed();
    }

    QLabel* applicationShortcutsLink() const {
        return m_globalShortcutMessage;
    }

    void retranslateUi() {
        if (m_globalShortcutMessage) {
            m_globalShortcutMessage->retranslateUi();
        }
        m_addButton->setText(QObject::tr("Add shortcut"));
        if (!m_validationMessage.isEmpty()) {
            updateValidationMessage();
        }
        rebuildKeyConfigRows();
    }

    void unregisterConflict() {
        if (!canUnregisterConflict() || !m_shortcutValidator) {
            return;
        }
        const auto shortcut = m_rejectedShortcut;
        const auto expectedOwner = m_rejectedValidation.conflictOwner;
        const auto current = m_shortcutValidator(shortcut);
        const bool failed = !current.supported && current.conflictOwner == expectedOwner &&
                            !m_clearConflict(expectedOwner, current.binding);
        validateRecordedShortcut(shortcut);
        const bool hasConflict = canUnregisterConflict();
        m_unregisterFailed = failed && hasConflict;
        if (!hasConflict) {
            setFocus(Qt::OtherFocusReason);
        }
        ensureKeyboardGrabbed();
        rebuildKeyConfigRows();
    }

    std::function<void(bool)> acceptanceAvailabilityChanged;
    std::function<void(const QStringList&, bool)> validationFeedbackChanged;
    std::function<void()> draftValueChanged;

  private:
    adqt::widgets::AdAlert* createGlobalShortcutAlert() {
        using adqt::widgets::AdAlert;
        auto* alert = new AdAlert(this);
        alert->setObjectName(QStringLiteral("globalShortcutInfoAlert"));
        alert->setSeverity(AdAlert::Severity::Info);
        alert->setIconMode(AdAlert::IconMode::Visible);
        alert->setClosable(true);
        alert->setAnimated(false);
        m_globalShortcutMessage = new GlobalShortcutInfoLabel(m_colorScheme, alert);
        alert->setTextWidget(m_globalShortcutMessage);
        connect(alert, &AdAlert::closeRequested, this, [](AdAlert::CloseReason reason) {
            if (reason == AdAlert::CloseReason::CloseButton &&
                !snow_shot::storage::GlobalShortcutSettings().dismissInfoAlert()) {
                qWarning("Could not persist dismissal of the global shortcut info alert");
            }
        });
        return alert;
    }

    snow_shot::shortcuts::ShortcutBindingList collectShortcuts(bool includePending) const {
        snow_shot::shortcuts::ShortcutBindingList bindings;
        for (const KeyConfig& keyConfig : m_keyConfigs) {
            const auto& shortcut = includePending && keyConfig.index == m_recordingConfigIndex
                                       ? m_pendingShortcut
                                       : keyConfig.binding;
            if (shortcut.portableText.isEmpty()) {
                continue;
            }
            const bool duplicate = std::any_of(
                bindings.cbegin(), bindings.cend(), [this, &shortcut](const auto& existing) {
                    return snow_shot::shortcuts::bindingsConflict(
                        existing, shortcut, shortcutPolicy(m_validationScope));
                });
            if (!duplicate) {
                bindings.push_back(shortcut);
            }
        }
        return bindings;
    }

  protected:
    void hideEvent(QHideEvent* event) override {
        // Closing the modal hides its content before deferred deletion. A hidden
        // recorder must no longer own input intended for the next window.
        releaseInputCapture();
        QWidget::hideEvent(event);
    }

    bool event(QEvent* event) override {
        if (m_recordingConfigIndex >= 0) {
            // QWidget::event handles focus traversal before keyPressEvent. While recording,
            // all key input belongs to this editor, including navigation and modal shortcuts.
            switch (event->type()) {
            case QEvent::ShortcutOverride:
                event->accept();
                return true;
            case QEvent::KeyPress:
                keyPressEvent(static_cast<QKeyEvent*>(event));
                return true;
            case QEvent::KeyRelease:
                keyReleaseEvent(static_cast<QKeyEvent*>(event));
                return true;
            default:
                break;
            }
        }
        return QWidget::event(event);
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (m_recordingConfigIndex < 0) {
            QWidget::keyPressEvent(event);
            return;
        }

        if (m_allowModifierOnlyAlt && event->key() == Qt::Key_Alt && event->isAutoRepeat()) {
            event->accept();
            return;
        }

        m_altTapPending =
            m_allowModifierOnlyAlt && event->key() == Qt::Key_Alt &&
            (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::AltModifier) &&
            !event->isAutoRepeat();
        if (m_printScreenRecorder == nullptr || !m_printScreenRecorder->handleKeyEvent(*event)) {
            recordKeyEvent(*event);
            rebuildKeyConfigRows();
        }
        event->accept();
    }

    void keyReleaseEvent(QKeyEvent* event) override {
        if (m_recordingConfigIndex >= 0) {
            if (m_printScreenRecorder != nullptr) {
                m_printScreenRecorder->handleKeyEvent(*event);
            }
            if (m_allowModifierOnlyAlt && m_altTapPending && event->key() == Qt::Key_Alt &&
                !event->isAutoRepeat()) {
                m_altTapPending = false;
                recordKeyEvent(*event, true);
                rebuildKeyConfigRows();
            }
            event->accept();
            return;
        }

        QWidget::keyReleaseEvent(event);
    }

  private:
    void rebuildKeyConfigRows() {
#ifdef Q_OS_MACOS
        // A conflict link temporarily releases the keyboard grab while the editor
        // still accepts replacement shortcuts, including the window's Close keys.
        setProperty(snow_shot::presentation::kRecordingShortcutProperty,
                    m_recordingConfigIndex >= 0);
#endif
        clearLayout(m_keyListLayout);

        const auto& metric = m_colorScheme.metricAlias;
        const int rowHeight = metric.controlHeight;
        const int actionButtonWidth = metric.controlHeight;

        for (const KeyConfig& keyConfig : m_keyConfigs) {
            auto* rowWidget = new QWidget(this);
            rowWidget->setObjectName(QStringLiteral("shortcutConfigRow"));
            auto* rowLayout = new QHBoxLayout(rowWidget);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->setSpacing(metric.marginSM);

            const bool isRecording = keyConfig.index == m_recordingConfigIndex;
            const bool hasValidationError = isRecording && !m_validationMessage.isEmpty();

            ShortcutConfigInfoButton* validationButton = nullptr;
            adqt::widgets::AdButton* keyButton = nullptr;
            if (hasValidationError) {
                validationButton =
                    new ShortcutConfigInfoButton(metric, m_validationScope, rowWidget);
                keyButton = validationButton;
            } else {
                keyButton = new adqt::widgets::AdButton(rowWidget);
            }
            keyButton->setObjectName(QStringLiteral("shortcutConfigKeyButton"));
            keyButton->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Outline);
            keyButton->setAccentRole(
                hasValidationError ? adqt::widgets::AdButton::AccentRole::Danger
                                   : (isRecording ? adqt::widgets::AdButton::AccentRole::Primary
                                                  : adqt::widgets::AdButton::AccentRole::Neutral));
            keyButton->setShape(adqt::widgets::AdButton::Shape::Rounded);
            keyButton->setIconRef(isRecording ? adqt::icons::IconRef()
                                              : outlined_icons::MacCommand());
            keyButton->setCursor(Qt::PointingHandCursor);
            keyButton->setFixedHeight(rowHeight);
            keyButton->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

            if (isRecording) {
                keyButton->setProperty("shortcutValidationState",
                                       hasValidationError
                                           ? QStringLiteral("invalid")
                                           : (m_pendingShortcut.portableText.isEmpty()
                                                  ? QStringLiteral("waiting")
                                                  : QStringLiteral("valid")));
                keyButton->setProperty("shortcutValidationMessage", m_validationMessage);
                keyButton->setAccessibleDescription(m_validationMessage);
                // Recording continues after a rejected key, so the busy state
                // must stay on in the invalid state as well; the row still
                // owns the keyboard and waits for the next key press.
                keyButton->setBusy(true);
                if (hasValidationError) {
                    keyButton->setText(
                        m_rejectedShortcut.portableText.isEmpty()
                            ? QObject::tr("Unsupported key")
                            : snow_shot::shortcuts::formatShortcutDisplayText(
                                  m_rejectedShortcut, shortcutPolicy(m_validationScope)));
                    validationButton->setTooltipText(m_validationMessage);
                } else {
                    keyButton->setText(
                        m_pendingShortcut.portableText.isEmpty()
                            ? (m_validationScope ==
                                       ShortcutKeyRowConfig::ValidationScope::WindowsContextMenu
                                   ? QObject::tr("Press a letter or digit")
                                   : QObject::tr("Press a shortcut"))
                            : snow_shot::shortcuts::formatShortcutDisplayText(
                                  m_pendingShortcut, shortcutPolicy(m_validationScope)));
                }
            } else {
                using Display = snow_shot::shortcuts::ShortcutDisplayService;
                keyButton->setText(Display::instance().text(keyConfig.binding,
                                                            shortcutPolicy(m_validationScope),
                                                            Display::Purpose::Settings));
            }

            connect(keyButton, &QAbstractButton::clicked, this,
                    [this, configIndex = keyConfig.index]() { startRecording(configIndex); });
            rowLayout->addWidget(keyButton, 0);
            rowLayout->addStretch(1);

            auto* actionButton = new adqt::widgets::AdButton(rowWidget);
            actionButton->setObjectName(QStringLiteral("shortcutConfigActionButton"));
            actionButton->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Outline);
            actionButton->setShape(adqt::widgets::AdButton::Shape::Rounded);
            actionButton->setCursor(Qt::PointingHandCursor);
            actionButton->setFixedSize(actionButtonWidth, rowHeight);

            if (isRecording) {
                actionButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Green);
                actionButton->setIconRef(outlined_icons::Check());
                actionButton->setEnabled(!m_pendingShortcut.portableText.isEmpty());
                connect(actionButton, &QAbstractButton::clicked, this,
                        [this]() { applyPendingShortcut(); });
            } else {
                actionButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
                actionButton->setIconRef(outlined_icons::IconDelete());
                connect(actionButton, &QAbstractButton::clicked, this,
                        [this, configIndex = keyConfig.index]() { deleteKeyConfig(configIndex); });
            }

            rowLayout->addWidget(actionButton, 0, Qt::AlignRight);
            m_keyListLayout->addWidget(rowWidget);
        }

        syncAddButtonState();
        notifyShortcutAvailabilityChanged();
    }

    void startRecording(int configIndex) {
        m_printScreenRecorder.reset();
        m_unregisterFailed = false;
        for (KeyConfig& keyConfig : m_keyConfigs) {
            if (keyConfig.index == configIndex) {
                keyConfig.binding = {};
                break;
            }
        }

        m_recordingConfigIndex = configIndex;
        m_altTapPending = false;
        m_pendingShortcut = {};
        m_rejectedShortcut = {};
        m_validationMessage.clear();
        ensureKeyboardGrabbed();
        setFocus(Qt::OtherFocusReason);
        rebuildKeyConfigRows();
    }

    void applyPendingShortcut() {
        if (m_recordingConfigIndex < 0 || m_pendingShortcut.portableText.isEmpty()) {
            return;
        }

        for (KeyConfig& keyConfig : m_keyConfigs) {
            if (keyConfig.index == m_recordingConfigIndex) {
                keyConfig.binding = m_pendingShortcut;
                break;
            }
        }

        stopRecording();
        rebuildKeyConfigRows();
    }

    void releaseInputCapture() {
        m_printScreenRecorder.reset();
        if (m_keyboardGrabbed) {
            releaseKeyboard();
            m_keyboardGrabbed = false;
        }
    }

    void stopRecording() {
        releaseInputCapture();
        m_unregisterFailed = false;
        m_recordingConfigIndex = -1;
        m_altTapPending = false;
        m_pendingShortcut = {};
        m_rejectedShortcut = {};
        m_validationMessage.clear();
    }

    void ensureKeyboardGrabbed() {
        if (m_recordingConfigIndex < 0 || !isVisible()) {
            return;
        }

        if (m_validationScope == ShortcutKeyRowConfig::ValidationScope::GlobalShortcut &&
            m_printScreenRecorder == nullptr) {
            m_printScreenRecorder = std::make_unique<snow_shot::shortcuts::ShortcutRecorder>(
                *this, [this](Qt::KeyboardModifiers modifiers) {
                    const QKeyEvent event(QEvent::KeyPress, Qt::Key_Print, modifiers);
                    recordKeyEvent(event);
                    rebuildKeyConfigRows();
                });
        }
        if (canUnregisterConflict()) {
            if (m_keyboardGrabbed) {
                releaseKeyboard();
                m_keyboardGrabbed = false;
            }
            return;
        }
        if (!m_keyboardGrabbed) {
            grabKeyboard();
            m_keyboardGrabbed = true;
        }
    }

    void recordKeyEvent(const QKeyEvent& event, bool modifierOnlyAltRelease = false) {
        if (m_printScreenRecorder != nullptr) {
            m_printScreenRecorder->cancelPendingCapture();
        }
        m_unregisterFailed = false;
        if (isModifierOnlyKey(event.key()) && !modifierOnlyAltRelease) {
            if (canUnregisterConflict()) {
                // Keep the conflict visible while starting a replacement shortcut.
                return;
            }
            m_pendingShortcut = {};
            m_rejectedShortcut = {};
            m_validationMessage.clear();
            return;
        }

        const bool allowModifierOnlyShift =
            m_validationScope == ShortcutKeyRowConfig::ValidationScope::SharedShortcut ||
            m_validationScope == ShortcutKeyRowConfig::ValidationScope::ScreenshotShortcut ||
            m_validationScope == ShortcutKeyRowConfig::ValidationScope::RecordingShortcut;
        const auto shortcut =
            shortcutPolicy(m_validationScope) == snow_shot::shortcuts::ShortcutPolicy::Native
                ? snow_shot::shortcuts::recordNativeShortcut(event)
                : snow_shot::shortcuts::recordApplicationShortcut(event, allowModifierOnlyShift,
                                                                  m_allowModifierOnlyAlt);
        validateRecordedShortcut(shortcut);
        ensureKeyboardGrabbed();
    }

    void validateRecordedShortcut(const snow_shot::shortcuts::ShortcutBinding& shortcut) {
        snow_shot::presentation::GlobalShortcutValidationResult validation{
            shortcut.portableText,
            !shortcut.portableText.isEmpty(),
            shortcut.portableText.isEmpty()
                ? snow_shot::presentation::GlobalShortcutFailureReason::InvalidShortcut
                : snow_shot::presentation::GlobalShortcutFailureReason::None,
            shortcut,
        };
        const bool duplicate = std::any_of(
            m_keyConfigs.cbegin(), m_keyConfigs.cend(), [this, &shortcut](const KeyConfig& config) {
                return config.index != m_recordingConfigIndex &&
                       !config.binding.portableText.isEmpty() &&
                       snow_shot::shortcuts::bindingsConflict(config.binding, shortcut,
                                                              shortcutPolicy(m_validationScope));
            });
        if (duplicate) {
            validation.supported = false;
            validation.failureReason =
                snow_shot::presentation::GlobalShortcutFailureReason::AlreadyInUse;
        } else if (!shortcut.portableText.isEmpty() && m_shortcutValidator) {
            validation = m_shortcutValidator(shortcut);
        }

        if (validation.supported) {
            m_pendingShortcut =
                validation.binding.portableText.isEmpty() ? shortcut : validation.binding;
            m_rejectedShortcut = {};
            m_validationMessage.clear();
            return;
        }

        m_pendingShortcut = {};
        m_rejectedShortcut = shortcut;
        m_rejectedValidation = validation;
        updateValidationMessage();
    }

    [[nodiscard]] QString conflictTitle() const {
        return m_rejectedValidation.failureReason == GlobalShortcutFailureReason::AlreadyInUse &&
                       m_conflictTitle
                   ? m_conflictTitle(m_rejectedValidation.conflictOwner)
                   : QString();
    }

    [[nodiscard]] bool canUnregisterConflict() const {
        return !m_validationMessage.isEmpty() && m_clearConflict && !conflictTitle().isEmpty();
    }

    void updateValidationMessage() {
        const QString title = conflictTitle();
        m_validationMessage =
            title.isEmpty() ? shortcutValidationMessage(m_rejectedValidation, m_rejectedShortcut,
                                                        m_validationScope)
                            : QObject::tr("%1 is assigned to %2")
                                  .arg(snow_shot::shortcuts::formatShortcutDisplayText(
                                           m_rejectedShortcut, shortcutPolicy(m_validationScope)),
                                       title);
    }

    void deleteKeyConfig(int configIndex) {
        if (m_recordingConfigIndex == configIndex) {
            stopRecording();
        }

        m_keyConfigs.erase(std::remove_if(m_keyConfigs.begin(), m_keyConfigs.end(),
                                          [configIndex](const KeyConfig& keyConfig) {
                                              return keyConfig.index == configIndex;
                                          }),
                           m_keyConfigs.end());
        rebuildKeyConfigRows();
    }

    void addKeyConfig() {
        if (m_recordingConfigIndex >= 0 || m_keyConfigs.size() >= m_maxShortcutCount) {
            return;
        }

        const int configIndex = m_nextConfigIndex++;
        m_keyConfigs.push_back({QString(), configIndex});
        startRecording(configIndex);
    }

    void syncAddButtonState() {
        if (m_addButton == nullptr) {
            return;
        }

        const bool canAddMore = m_keyConfigs.size() < m_maxShortcutCount;
        m_addButton->setVisible(canAddMore);
        m_addButton->setEnabled(canAddMore && m_recordingConfigIndex < 0);
    }

    void notifyShortcutAvailabilityChanged() {
        const auto draft = draftShortcuts();
        if (m_lastReportedDraft != draft) {
            m_lastReportedDraft = draft;
            if (draftValueChanged) {
                draftValueChanged();
            }
        }
        if (validationFeedbackChanged) {
            QStringList messages;
            if (m_unregisterFailed) {
                messages.push_back(fields::unregisterFailureText());
            }
            if (!m_validationMessage.isEmpty()) {
                messages.push_back(m_validationMessage);
            }
            validationFeedbackChanged(messages, canUnregisterConflict());
        }
        if (acceptanceAvailabilityChanged) {
            acceptanceAvailabilityChanged(canAcceptDialog());
        }
    }

    static void clearLayout(QLayout* layout) {
        if (layout == nullptr) {
            return;
        }

        while (QLayoutItem* item = layout->takeAt(0)) {
            if (QWidget* widget = item->widget(); widget != nullptr) {
                widget->deleteLater();
            }
            delete item;
        }
    }

    void applyTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme) {
        m_colorScheme = scheme;
        const auto& metric = m_colorScheme.metricAlias;

        setStyleSheet(QStringLiteral("QWidget#shortcutConfigContent {"
                                     "  background-color: transparent;"
                                     "}"
                                     "QWidget#shortcutConfigRow {"
                                     "  background-color: transparent;"
                                     "}"));

        if (m_addButton != nullptr) {
            m_addButton->setFixedHeight(metric.controlHeight);
        }
    }

    snow_shot::presentation::styles::ThemeColorScheme m_colorScheme;
    GlobalShortcutInfoLabel* m_globalShortcutMessage = nullptr;
    QVBoxLayout* m_keyListLayout = nullptr;
    adqt::widgets::AdButton* m_addButton = nullptr;
    std::unique_ptr<snow_shot::shortcuts::ShortcutRecorder> m_printScreenRecorder;
    QVector<KeyConfig> m_keyConfigs;
    snow_shot::shortcuts::ShortcutBindingList m_lastReportedDraft;
    snow_shot::shortcuts::ShortcutBinding m_pendingShortcut;
    snow_shot::shortcuts::ShortcutBinding m_rejectedShortcut;
    snow_shot::presentation::GlobalShortcutValidationResult m_rejectedValidation;
    QString m_validationMessage;
    int m_maxShortcutCount = 2;
    int m_recordingConfigIndex = -1;
    int m_nextConfigIndex = 0;
    bool m_keyboardGrabbed = false;
    std::function<snow_shot::presentation::GlobalShortcutValidationResult(
        const snow_shot::shortcuts::ShortcutBinding&)>
        m_shortcutValidator;
    std::function<QString(const ShortcutConflictOwner&)> m_conflictTitle;
    ShortcutKeyRowConfig::ConflictClearer m_clearConflict;
    bool m_unregisterFailed = false;
    ShortcutKeyRowConfig::ValidationScope m_validationScope =
        ShortcutKeyRowConfig::ValidationScope::GlobalShortcut;
    bool m_allowModifierOnlyAlt = false;
    bool m_altTapPending = false;
};

} // namespace

ShortcutKeyRow::ShortcutKeyRow(
    const ShortcutKeyRowConfig& config,
    const snow_shot::presentation::styles::ThemeAliasMetricToken& metric,
    const snow_shot::presentation::styles::MainWindowComponentMetricToken& mainWindowMetric,
    QWidget* parent)
    : ActionRow({config.title, config.iconRef, config.rowState, config.useStableBorder,
                 config.presentation == ShortcutKeyRowConfig::Presentation::CompactFormField,
                 config.adjustableDelay},
                metric, mainWindowMetric,
                snow_shot::presentation::styles::ThemeManager::instance().themeColorScheme(),
                parent),
      m_baseTitle(config.title), m_registrationState(config.registrationState),
      m_maxShortcutCount(std::max(1, config.maxShortcutCount)),
      m_adjustableDelay(config.adjustableDelay),
      m_delaySeconds(std::clamp(config.delaySeconds, 1, 10)), m_delaySetter(config.delaySetter),
      m_shortcutValidator(config.shortcutValidator), m_conflictTitle(config.conflictTitle),
      m_clearConflict(config.clearConflict),
      m_suspendGlobalShortcuts(config.suspendGlobalShortcuts),
      m_resumeGlobalShortcuts(config.resumeGlobalShortcuts) {
    m_showRegistrationStatus = config.showRegistrationStatus;
    m_validationScope = config.validationScope;
    m_allowModifierOnlyAlt = config.allowModifierOnlyAlt;
    if (m_registrationState.shortcuts.isEmpty() && !config.shortcuts.isEmpty()) {
        m_registrationState.shortcuts = config.shortcuts;
    }

    if (m_adjustableDelay) {
        setToolTip(tr("Delay: %1 seconds").arg(m_delaySeconds));
    }

    setRowTitle(delayDisplayTitle());
    m_titleLabel->setObjectName(m_adjustableDelay ? QStringLiteral("delayTitleLabel")
                                                  : QStringLiteral("shortcutTitleLabel"));
    m_titleLabel->setAttribute(Qt::WA_TransparentForMouseEvents, !m_adjustableDelay);
    if (m_adjustableDelay) {
        snow_shot::presentation::installWheelAdjustmentCursor(m_titleLabel);
        m_titleLabel->installEventFilter(this);
        m_delayUnderline = new QWidget(m_titleLabel);
        m_delayUnderline->setObjectName(QStringLiteral("delaySecondsHoverUnderline"));
        m_delayUnderline->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_delayUnderline->hide();
    }
    auto* shortcutButton = createConfigurationButton(
        metric, snow_shot::presentation::icons::custom::outlined::Keyboard());
    shortcutButton->setObjectName(QStringLiteral("shortcutKeyButton"));
    connect(shortcutButton, &QAbstractButton::clicked, this,
            &ShortcutKeyRow::openShortcutConfigDialog);
    m_shortcutButton = shortcutButton;

    connect(&snow_shot::shortcuts::ShortcutDisplayService::instance(),
            &snow_shot::shortcuts::ShortcutDisplayService::displayChanged, this,
            &ShortcutKeyRow::syncRegistrationStatus);

    applyTheme(m_colorScheme);
}

void ShortcutKeyRow::applyTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme) {
    ActionRow::applyTheme(scheme);

    if (m_shortcutButton != nullptr) {
        auto* button = static_cast<ShortcutConfigurationButton*>(m_shortcutButton);
        button->setTheme(scheme);
    }

    syncDelayUnderline();
    syncRegistrationStatus();
    update();
}

void ShortcutKeyRow::setTitle(const QString& title) {
    m_baseTitle = title;
    setRowTitle(delayDisplayTitle());
    syncDelayUnderline();
}

void ShortcutKeyRow::retranslateUi() {
    if (m_adjustableDelay) {
        setToolTip(tr("Delay: %1 seconds").arg(m_delaySeconds));
    }
    syncRegistrationStatus();
    updateGeometry();
    update();
}

void ShortcutKeyRow::setRegistrationState(
    const snow_shot::presentation::GlobalShortcutRegistrationState& state) {
    m_registrationState = state;
    syncRegistrationStatus();
    updateGeometry();
    update();
}

void ShortcutKeyRow::setDelaySeconds(int seconds) {
    if (!m_adjustableDelay) {
        return;
    }
    const int clamped = std::clamp(seconds, 1, 10);
    if (m_delaySeconds == clamped) {
        return;
    }
    m_delaySeconds = clamped;
    setTitle(m_baseTitle);
    setToolTip(tr("Delay: %1 seconds").arg(m_delaySeconds));
    updateGeometry();
    update();
}

int ShortcutKeyRow::delaySeconds() const {
    return m_delaySeconds;
}

bool ShortcutKeyRow::event(QEvent* event) {
    const bool handled = ActionRow::event(event);

    const QEvent::Type type = event->type();
    if (type == QEvent::LanguageChange) {
        retranslateUi();
    }
    return handled;
}

bool ShortcutKeyRow::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_titleLabel && m_adjustableDelay) {
        const QEvent::Type type = event->type();
        if (type == QEvent::Wheel && m_titleLabel->isEnabled() && adjustDelayFromWheel(event)) {
            return true;
        }
        adqt::widgets::detail::resetWidgetHoverOnLifecycle(m_titleLabel, event);
        if (type == QEvent::Enter || type == QEvent::Leave || type == QEvent::Hide ||
            type == QEvent::EnabledChange) {
            syncDelayUnderline();
        } else if (type == QEvent::Resize || type == QEvent::FontChange) {
            syncDelayUnderline();
        }
    }

    return ActionRow::eventFilter(watched, event);
}

QString ShortcutKeyRow::delayDisplayTitle() const {
    if (!m_adjustableDelay) {
        return m_baseTitle;
    }
    return m_baseTitle.contains(QStringLiteral("%1"))
               ? m_baseTitle.arg(m_delaySeconds)
               : tr("%1 (%2 s)").arg(m_baseTitle).arg(m_delaySeconds);
}

bool ShortcutKeyRow::adjustDelayFromWheel(QEvent* event) {
    auto* wheel = static_cast<QWheelEvent*>(event);
    const int delta =
        wheel->angleDelta().y() != 0 ? wheel->angleDelta().y() : wheel->pixelDelta().y();
    if (delta == 0) {
        return false;
    }

    const int next = std::clamp(m_delaySeconds + (delta > 0 ? 1 : -1), 1, 10);
    if (next != m_delaySeconds && (!m_delaySetter || m_delaySetter(next))) {
        setDelaySeconds(next);
        emit delaySecondsChanged(next);
    }
    wheel->accept();
    return true;
}

void ShortcutKeyRow::syncDelayUnderline() {
    if (!m_adjustableDelay || m_titleLabel == nullptr || m_delayUnderline == nullptr) {
        return;
    }

    const QString secondsText = QString::number(m_delaySeconds);
    const QString displayTitle = m_titleLabel->text();
    const qsizetype delayTextStart = m_baseTitle.contains(QStringLiteral("%1"))
                                         ? m_baseTitle.indexOf(QStringLiteral("%1"))
                                         : displayTitle.lastIndexOf(secondsText);
    if (delayTextStart < 0 || secondsText.isEmpty()) {
        m_delayUnderline->hide();
        return;
    }

    const QFontMetrics metrics(m_titleLabel->font());
    const int underlineX = metrics.horizontalAdvance(displayTitle.left(delayTextStart));
    const int underlineWidth = std::max(1, metrics.horizontalAdvance(secondsText));
    m_delayUnderline->setGeometry(underlineX, m_titleLabel->height() - 2, underlineWidth, 2);

    const QColor highlightColor = m_colorScheme.map.presetColorHover.value(
        QStringLiteral("blue"), m_colorScheme.map.colorPrimaryHover);
    m_delayUnderline->setProperty("highlightColor", highlightColor);
    m_delayUnderline->setStyleSheet(
        QStringLiteral("background-color: %1;").arg(cssColor(highlightColor)));
    m_delayUnderline->setVisible(adqt::widgets::detail::widgetHovered(m_titleLabel));
}

void ShortcutKeyRow::openShortcutConfigDialog() {
    QWidget* const hostWindow = window();
    auto* modal = new adqt::widgets::AdModal(this);
    auto* content = new ShortcutKeyConfigContent(
        m_registrationState.shortcuts, m_colorScheme, m_maxShortcutCount, m_shortcutValidator,
        m_conflictTitle, m_clearConflict, m_validationScope, m_allowModifierOnlyAlt);
    const QPointer<ShortcutKeyConfigContent> contentGuard(content);
    const QPointer<ShortcutKeyRow> rowGuard(this);
    if (auto* link = content->applicationShortcutsLink()) {
        connect(link, &QLabel::linkActivated, this, [this, modal] {
            modal->reject();
            emit applicationShortcutsRequested();
        });
    }
    std::optional<quint64> suspension;
    if (m_validationScope == ShortcutKeyRowConfig::ValidationScope::GlobalShortcut &&
        m_suspendGlobalShortcuts) {
        suspension = m_suspendGlobalShortcuts();
    }
    auto* const suspensionGuard =
        new ShortcutRegistrationSuspensionGuard(suspension, m_resumeGlobalShortcuts, modal);
    // Logical modal closure owns the registration lifetime. Widget Hide
    // events are presentation details and can occur transiently while the
    // modal opens, so they must never resume native shortcuts.
    connect(modal, &adqt::widgets::AdModal::openChanged, suspensionGuard,
            [suspensionGuard](bool open) {
                if (!open) {
                    QMetaObject::invokeMethod(
                        suspensionGuard, [suspensionGuard] { suspensionGuard->resume(); },
                        Qt::QueuedConnection);
                }
            });

    modal->setOwnerWindow(hostWindow);
    const auto setDialogTitle = [rowGuard, modal] {
        if (!rowGuard)
            return;
        const auto title = rowGuard->m_titleLabel ? rowGuard->m_titleLabel->text() : QString();
        modal->setWindowTitle(rowGuard->m_validationScope ==
                                      ShortcutKeyRowConfig::ValidationScope::WindowsContextMenu
                                  ? tr("Set access key for \"%1\"").arg(title)
                                  : tr("Set shortcut for \"%1\"").arg(title));
    };
    setDialogTitle();
    modal->setCentered(true);
    modal->setPreferredWidth(SHORTCUT_CONFIG_MODAL_WIDTH);
    modal->setCloseOnMaskClick(false);
    modal->setClosePolicy(adqt::widgets::AdModal::ClosePolicy::Manual);
    modal->setAcceptText(tr("OK"));
    modal->setRejectText(tr("Cancel"));
    modal->setStandardButtons(adqt::widgets::AdModal::StandardButton::Ok |
                              adqt::widgets::AdModal::StandardButton::Cancel);
    fields::Metadata metadata;
    metadata.id = QStringLiteral("shortcutConfiguration");
    auto* form = new adqt::widgets::AdForm;
    fields::configureForm(form);
    fields::CustomBinding binding;
    binding.control = content;
    binding.focusWidget = content;
    binding.readValue = [contentGuard]() -> QVariant {
        return QVariant::fromValue(contentGuard ? contentGuard->draftShortcuts()
                                                : snow_shot::shortcuts::ShortcutBindingList());
    };
    binding.writeValue = [contentGuard](const QVariant& value) {
        if (contentGuard) {
            contentGuard->setDraftShortcuts(
                value.value<snow_shot::shortcuts::ShortcutBindingList>());
        }
    };
    binding.retranslate = [contentGuard, rowGuard, modal, setDialogTitle] {
        if (rowGuard) {
            setDialogTitle();
            modal->setAcceptText(tr("OK"));
            modal->setRejectText(tr("Cancel"));
        }
        if (contentGuard && !contentGuard->isVisible()) {
            contentGuard->retranslateUi();
        } else if (contentGuard) {
            // Rebuilding rows changes widget event filters. Wait for the current
            // LanguageChange event to finish traversing them.
            QMetaObject::invokeMethod(contentGuard, &ShortcutKeyConfigContent::retranslateUi,
                                      Qt::QueuedConnection);
        }
    };
    fields::Options fieldOptions;
    fieldOptions.parent = form;
    fieldOptions.form = form;
    fieldOptions.commitPolicy = fields::CommitPolicy::Explicit;
    const auto shortcutField = fields::custom(metadata, std::move(binding), fieldOptions);
    content->setObjectName(QStringLiteral("shortcutConfigContent"));
    const QPointer<fields::FormField> fieldGuard(shortcutField.field);
    form->setInitialValues(form->values());
    form->resetFields();
    content->draftValueChanged = [fieldGuard] {
        if (fieldGuard) {
            fieldGuard->notifyEdited();
        }
    };
    content->validationFeedbackChanged = [fieldGuard](const QStringList& messages,
                                                      bool canUnregister) {
        if (fieldGuard) {
            fieldGuard->setFeedback(messages, {}, false,
                                    canUnregister ? fields::unregisterActionText() : QString());
        }
    };
    connect(shortcutField.field, &fields::FormField::feedbackActionRequested, content,
            [content] { content->unregisterConflict(); });
    modal->setContentWidget(form);
    content->acceptanceAvailabilityChanged = [modal](bool available) {
        if (modal->acceptButton() != nullptr) {
            modal->acceptButton()->setEnabled(available);
        }
    };

    connect(modal, &adqt::widgets::AdModal::closeRequested, modal,
            [modal, contentGuard, fieldGuard](adqt::widgets::AdModal::CloseReason reason) {
                if (reason != adqt::widgets::AdModal::CloseReason::OkAction) {
                    modal->reject();
                    return;
                }

                if (auto* contentPtr = contentGuard.data(); contentPtr != nullptr) {
                    if (!contentPtr->canAcceptDialog()) {
                        return;
                    }
                    contentPtr->commitPendingShortcut();
                    if (fieldGuard) {
                        fieldGuard->notifyCommitted();
                    }
                    modal->accept();
                }
            });

    connect(modal, &adqt::widgets::AdModal::accepted, this, [this, contentGuard]() {
        auto* const contentPtr = contentGuard.data();
        if (contentPtr == nullptr) {
            return;
        }

        emit shortcutsChanged(contentPtr->selectedShortcuts());
    });
    connect(modal, &adqt::widgets::AdModal::finished, modal, [modal, suspensionGuard](auto) {
        suspensionGuard->resume();
        modal->deleteLater();
    });

    modal->open();
    if (modal->acceptButton() != nullptr) {
        modal->acceptButton()->setEnabled(content->canAcceptDialog());
    }

    QTimer::singleShot(0, content, [contentGuard]() {
        if (auto* contentPtr = contentGuard.data(); contentPtr != nullptr) {
            contentPtr->focusInitialControl();
        }
    });
}

void ShortcutKeyRow::syncRegistrationStatus() {
    using Display = snow_shot::shortcuts::ShortcutDisplayService;
    const QString shortcutText =
        Display::instance().text(m_registrationState.shortcuts, shortcutPolicy(m_validationScope),
                                 Display::Purpose::Settings);
    const auto status =
        m_showRegistrationStatus
            ? m_registrationState.status
            : (shortcutText.isEmpty() ? snow_shot::presentation::GlobalShortcutStatus::Unset
                                      : snow_shot::presentation::GlobalShortcutStatus::Registered);
    const QColor statusColor = registrationStatusColor(status, m_colorScheme.map);

    if (m_shortcutButton != nullptr) {
        auto* const button = static_cast<ShortcutConfigurationButton*>(m_shortcutButton);
        button->setText(shortcutText.isEmpty() ? tr("Not set") : shortcutText);
        button->setRegistrationStatus(status);
        if (!m_showRegistrationStatus) {
            button->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
        }
        button->setTheme(m_colorScheme);
    }

    QString statusName;
    switch (status) {
    case snow_shot::presentation::GlobalShortcutStatus::Registered:
        statusName = tr("Registered");
        break;
    case snow_shot::presentation::GlobalShortcutStatus::PartiallyRegistered:
        statusName = tr("Partially registered");
        break;
    case snow_shot::presentation::GlobalShortcutStatus::Failed:
        statusName = tr("Registration failed");
        break;
    case snow_shot::presentation::GlobalShortcutStatus::Unset:
        statusName = tr("Not set");
        break;
    case snow_shot::presentation::GlobalShortcutStatus::Disabled:
        statusName = tr("Temporarily disabled");
        break;
    }

    const QString tooltipText = m_showRegistrationStatus ? registrationTooltipText() : QString();
    const bool showTooltip = !tooltipText.trimmed().isEmpty();
    if (m_shortcutButton != nullptr) {
        auto* const button = static_cast<ShortcutConfigurationButton*>(m_shortcutButton);
        button->setRegistrationStatusTooltipVisible(showTooltip);
        button->setAccessibleDescription(tooltipText);
        if (InfoTooltipIcon* const trigger = button->registrationStatusTooltipTrigger();
            trigger != nullptr) {
            trigger->setProperty("registrationStatus", static_cast<int>(status));
            trigger->setProperty("statusColor", statusColor);
            trigger->setAccessibleName(tr("Global shortcut status: %1").arg(statusName));
            trigger->setTooltipText(showTooltip ? tooltipText : QString());
            syncRegistrationConflictActions(*trigger);
        }
    }
}

void ShortcutKeyRow::syncRegistrationConflictActions(InfoTooltipIcon& trigger) {
    const auto& bindings = m_registrationState.bindings;
    if (!m_showRegistrationStatus || !m_conflictTitle || !m_clearConflict || !m_shortcutValidator ||
        std::none_of(bindings.cbegin(), bindings.cend(), [this](const auto& binding) {
            return binding.conflictingAction &&
                   !m_conflictTitle(*binding.conflictingAction).isEmpty();
        })) {
        trigger.setInteractiveContent(nullptr);
        return;
    }

    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* message = new QLabel(registrationTooltipText(true), content);
    message->setObjectName(QStringLiteral("shortcutRegistrationConflictMessage"));
    message->setTextFormat(Qt::RichText);
    message->setWordWrap(true);
    message->setMaximumWidth(350);
    message->setOpenExternalLinks(false);
    message->setTextInteractionFlags(Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard);
    message->setFocusPolicy(Qt::StrongFocus);
    message->setAccessibleName(registrationTooltipText());
    QPalette palette = message->palette();
    palette.setColor(QPalette::Link, m_colorScheme.map.colorLink);
    palette.setColor(QPalette::LinkVisited, m_colorScheme.map.colorLink);
    message->setPalette(palette);
    layout->addWidget(message);
    content->setFocusProxy(message);

    auto* error = new QLabel(fields::unregisterFailureText(), content);
    error->setWordWrap(true);
    error->hide();
    layout->addWidget(error);
    connect(message, &QLabel::linkActivated, this, [this, bindings, error](const QString& target) {
        bool valid = false;
        const int index = target.toInt(&valid);
        if (!valid || index < 0 || index >= bindings.size()) {
            return;
        }
        const auto& expected = bindings.at(index);
        if (!expected.conflictingAction) {
            return;
        }
        const auto latest = m_shortcutValidator(expected.binding);
        const ShortcutConflictOwner owner = *expected.conflictingAction;
        error->setVisible(!latest.supported && latest.conflictOwner == owner &&
                          !m_clearConflict(owner, latest.binding));
    });
    trigger.setInteractiveContent(content);
}

QString ShortcutKeyRow::registrationTooltipText(bool withLinks) const {
    if (m_registrationState.status == snow_shot::presentation::GlobalShortcutStatus::Disabled) {
        return tr("This shortcut is temporarily disabled and released for use by other "
                  "applications. It will be restored when global shortcuts are enabled and the "
                  "focused window allows them");
    }
    if (m_registrationState.status == snow_shot::presentation::GlobalShortcutStatus::Registered ||
        m_registrationState.status == snow_shot::presentation::GlobalShortcutStatus::Unset) {
        return {};
    }

    QStringList registeredShortcuts;
    QStringList failedShortcuts;
    for (qsizetype index = 0; index < m_registrationState.bindings.size(); ++index) {
        const auto& binding = m_registrationState.bindings.at(index);
        const QString displayShortcut = snow_shot::shortcuts::formatShortcutDisplayText(
            binding.binding.portableText.isEmpty()
                ? snow_shot::shortcuts::bindingFromPortableText(binding.shortcut)
                : binding.binding,
            shortcutPolicy(m_validationScope));
        if (binding.registered) {
            registeredShortcuts.push_back(withLinks ? displayShortcut.toHtmlEscaped()
                                                    : displayShortcut);
            continue;
        }

        QString reason;
        QString line;
        switch (binding.failureReason) {
        case snow_shot::presentation::GlobalShortcutFailureReason::AlreadyInUse: {
            const QString title = binding.conflictingAction && m_conflictTitle
                                      ? m_conflictTitle(*binding.conflictingAction)
                                      : QString();
            if (title.isEmpty())
                reason = tr("Already used by another application or action");
            else
                line = QObject::tr("%1 is assigned to %2").arg(displayShortcut, title);
            break;
        }
        case snow_shot::presentation::GlobalShortcutFailureReason::InvalidShortcut:
            reason = tr("Not supported as a global shortcut");
            break;
        case snow_shot::presentation::GlobalShortcutFailureReason::UnsupportedPlatform:
            reason = tr("Global shortcuts are not supported on this platform");
            break;
        case snow_shot::presentation::GlobalShortcutFailureReason::SystemError:
            reason = binding.nativeErrorCode == 0
                         ? tr("The system rejected this shortcut")
                         : tr("The system rejected this shortcut (error %1)")
                               .arg(binding.nativeErrorCode);
            break;
        case snow_shot::presentation::GlobalShortcutFailureReason::None:
            reason = tr("Registration did not complete");
            break;
        }
        if (line.isEmpty())
            line = tr("%1: %2").arg(displayShortcut, reason);
        if (withLinks) {
            line = line.toHtmlEscaped();
            if (binding.conflictingAction && m_conflictTitle &&
                !m_conflictTitle(*binding.conflictingAction).isEmpty()) {
                line += QStringLiteral(" <a href=\"%1\">%2</a>")
                            .arg(index)
                            .arg(fields::unregisterActionText().toHtmlEscaped());
            }
        }
        failedShortcuts.push_back(line);
    }

    const auto format = [withLinks](const QString& text) {
        return withLinks ? text.toHtmlEscaped().replace(QLatin1Char('\n'), QStringLiteral("<br>"))
                         : text;
    };
    const QString unavailable =
        failedShortcuts.join(withLinks ? QStringLiteral("<br>") : QStringLiteral("\n"));
    if (m_registrationState.status ==
        snow_shot::presentation::GlobalShortcutStatus::PartiallyRegistered) {
        return format(tr("Some shortcuts are unavailable\nAvailable: %1\nUnavailable: %2"))
            .arg(registeredShortcuts.join(QStringLiteral(", ")), unavailable);
    }

    return format(tr("No configured shortcut is available\n%1\nChange the shortcut and try again"))
        .arg(unavailable);
}
