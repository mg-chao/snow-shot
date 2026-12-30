#include "snow_shot/presentation/components/globalmouserow.h"
#include "snow_shot/mouseoperations.h"
#include "snow_shot/presentation/components/formfields.h"

#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/components/infotooltipicon.h"
#include "snow_shot/presentation/components/shortcutconfigurationbutton.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/presentation/styles/mainwindowcomponenttoken.h"

#include "antd_icons.h"
#include "widgets/form.h"
#include "widgets/modal.h"
#include "widgets/select.h"

#include <QAbstractButton>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPalette>
#include <QPointer>
#include <QSizePolicy>
#include <QVBoxLayout>

namespace {
namespace custom_outlined_icons = snow_shot::presentation::icons::custom::outlined;
namespace settings = snow_shot::presentation::settings;
namespace mouse = snow_shot::mouse;
namespace fields = snow_shot::presentation::components::form_fields;

constexpr int CONFIGURATION_MODAL_WIDTH = 520;
constexpr int COMBINATION_TEXT_MAX_WIDTH = 260;

adqt::icons::IconRef actionIcon(settings::SettingsGlobalMouseAction action) {
    switch (action) {
    case settings::SettingsGlobalMouseAction::Screenshot:
        return snow_shot::presentation::icons::custom::twotone::ScreenshotFeature();
    case settings::SettingsGlobalMouseAction::ScreenshotCopy:
        return custom_outlined_icons::ScreenshotCopy();
    case settings::SettingsGlobalMouseAction::ScreenshotPinToScreen:
        return custom_outlined_icons::PinToScreen();
    case settings::SettingsGlobalMouseAction::ScreenshotOcr:
    case settings::SettingsGlobalMouseAction::ScreenshotOcrCopy:
        return custom_outlined_icons::TextRecognition();
    case settings::SettingsGlobalMouseAction::ScreenshotTranslation:
        return adqt::icons::antd::outlined::Translation();
    case settings::SettingsGlobalMouseAction::ScreenshotSave:
        return custom_outlined_icons::Save();
    case settings::SettingsGlobalMouseAction::ScreenshotQuickSave:
        return custom_outlined_icons::QuickSave();
    case settings::SettingsGlobalMouseAction::RadialMenu:
        return custom_outlined_icons::WheelMenu();
    case settings::SettingsGlobalMouseAction::ScreenRecording:
        return custom_outlined_icons::RecordScreen();
    }
    return {};
}

struct GlobalMouseChoice {
    QString id;
    mouse::Binding binding;
};
const GlobalMouseChoice mouseChoices[] = {
    {QStringLiteral("left_drag"), {mouse::Kind::Drag, Qt::LeftButton}},
    {QStringLiteral("right_drag"), {mouse::Kind::Drag, Qt::RightButton}},
    {QStringLiteral("wheel_drag"), {mouse::Kind::Drag, Qt::MiddleButton}},
    {QStringLiteral("side_button_1_drag"), {mouse::Kind::Drag, Qt::BackButton}},
    {QStringLiteral("side_button_2_drag"), {mouse::Kind::Drag, Qt::ForwardButton}},
    {QStringLiteral("none"), {}},
};

QString combinationLabel(const settings::SettingsGlobalMouseCombination& combination) {
    if (combination.isUnset())
        return mouse::bindingLabel({});
    for (const auto& choice : mouseChoices) {
        if (combination.mouseButton == choice.id) {
            auto binding = choice.binding;
            for (const auto& key : combination.activationKeys)
                binding.modifiers |= mouse::modifierFlag(key);
            return mouse::bindingLabel(binding);
        }
    }
    return combination.mouseButton;
}

adqt::widgets::AdSelect::Option option(const QString& value, const QString& label) {
    adqt::widgets::AdSelect::Option result;
    result.value = value;
    result.label = label;
    return result;
}
} // namespace

GlobalMouseRow::GlobalMouseRow(const QString& title, settings::SettingsGlobalMouseAction action,
                               settings::SettingsRuntimeSession& runtimeSession,
                               const snow_shot::presentation::styles::ThemeColorScheme& colorScheme,
                               QWidget* parent)
    : ActionRow({title, actionIcon(action), {}, true}, colorScheme.metricAlias,
                snow_shot::presentation::styles::buildMainWindowComponentMetricToken(colorScheme),
                colorScheme, parent),
      m_title(title), m_action(action), m_runtimeSession(runtimeSession) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_titleLabel->setObjectName(QStringLiteral("globalMouseActionLabel"));
    if (auto* icon = findChild<QLabel*>(QStringLiteral("actionRowTitleIcon"))) {
        icon->setObjectName(QStringLiteral("globalMouseActionIcon"));
    }

    m_button = createConfigurationButton(
        colorScheme.metricAlias, custom_outlined_icons::WheelMouse(), COMBINATION_TEXT_MAX_WIDTH);
    m_button->setObjectName(QStringLiteral("globalMouseConfigurationButton"));
    connect(m_button, &QAbstractButton::clicked, this, [this]() { openConfigurationDialog(); });

    connect(&m_runtimeSession, &settings::SettingsRuntimeSession::globalMousePermissionChanged,
            this, [this] { syncButton(); });
    // A peer can claim or release this row's gesture without changing its saved value.
    connect(&m_runtimeSession, &settings::SettingsRuntimeSession::fieldChanged, this,
            [this](const QString& id) {
                const auto* field = m_runtimeSession.registry().field(id);
                if (field && field->kind == settings::SettingsFieldKind::GlobalMouseAction)
                    syncButton();
            });
    retranslateUi();
    applyTheme(m_colorScheme);
}

void GlobalMouseRow::setTitle(const QString& title) {
    m_title = title;
    setAccessibleName(m_title);
    if (m_titleLabel != nullptr) {
        m_titleLabel->setText(m_title);
    }
    retranslateUi();
}

ShortcutConfigurationButton* GlobalMouseRow::configurationButton() const {
    return m_button;
}

void GlobalMouseRow::applyTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme) {
    ActionRow::applyTheme(scheme);
    if (m_validationLabel != nullptr) {
        QPalette palette = m_validationLabel->palette();
        palette.setColor(QPalette::WindowText, scheme.map.colorError);
        palette.setColor(QPalette::Link, scheme.map.colorLink);
        palette.setColor(QPalette::LinkVisited, scheme.map.colorLink);
        m_validationLabel->setPalette(palette);
    }
    if (m_button != nullptr) {
        m_button->setTheme(scheme);
    }
    update();
}

void GlobalMouseRow::retranslateUi() {
    if (m_titleLabel != nullptr) {
        m_titleLabel->setText(m_title);
    }
    if (m_button != nullptr) {
        const QString accessibleName = tr("Set mouse operation for \"%1\"").arg(m_title);
        m_button->setAccessibleName(accessibleName);
        m_button->setToolTip(accessibleName);
    }
    syncButton();
    syncModalText();
}

void GlobalMouseRow::changeEvent(QEvent* event) {
    ActionRow::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        retranslateUi();
    }
}

void GlobalMouseRow::mousePressEvent(QMouseEvent* event) {
    ActionRow::mousePressEvent(event);
    if (event->button() == Qt::LeftButton && isEnabled() && m_modal == nullptr &&
        rect().contains(event->position().toPoint())) {
        emit dragRequested(m_action);
    }
}

void GlobalMouseRow::openConfigurationDialog() {
    if (m_modal != nullptr) {
        return;
    }

    auto* modal = new adqt::widgets::AdModal(this);
    m_modal = modal;
    modal->setObjectName(QStringLiteral("globalMouseConfigurationModal"));
    modal->setOwnerWindow(window());
    modal->setCentered(true);
    modal->setPreferredWidth(CONFIGURATION_MODAL_WIDTH);
    modal->setCloseOnMaskClick(false);
    modal->setClosePolicy(adqt::widgets::AdModal::ClosePolicy::Manual);
    modal->setStandardButtons(adqt::widgets::AdModal::StandardButton::Ok |
                              adqt::widgets::AdModal::StandardButton::Cancel);

    auto* content = new QWidget;
    content->setObjectName(QStringLiteral("globalMouseConfigurationContent"));
    auto* contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->setSpacing(m_colorScheme.metricAlias.margin);

    auto* form = new adqt::widgets::AdForm(content);
    form->setObjectName(QStringLiteral("globalMouseConfigurationForm"));
    fields::configureForm(form);
    contentLayout->addWidget(form);
    fields::Options fieldOptions;
    fieldOptions.form = form;
    fieldOptions.commitPolicy = fields::CommitPolicy::Explicit;
    fieldOptions.popupInModal = true;
    fields::Metadata activationMetadata;
    activationMetadata.id = QStringLiteral("activationKeys");
    activationMetadata.label = {"GlobalMouseRow",
                                QT_TRANSLATE_NOOP("GlobalMouseRow", "Activation keys")};
    const auto activationField = fields::select(activationMetadata, {}, fieldOptions);
    m_activationSelect = activationField.editor;
    m_activationSelect->setObjectName(QStringLiteral("globalMouseActivationKeySelect"));
    m_activationSelect->setMode(adqt::widgets::AdSelect::Mode::Multiple);
    m_activationField = activationField.item();
    m_activationController = activationField.field;
    fields::Metadata mouseMetadata;
    mouseMetadata.id = QStringLiteral("mouseButton");
    mouseMetadata.label = {"GlobalMouseRow",
                           QT_TRANSLATE_NOOP("GlobalMouseRow", "Mouse operation")};
    const auto mouseField = fields::select(mouseMetadata, {}, fieldOptions);
    m_mouseButtonSelect = mouseField.editor;
    m_mouseButtonSelect->setObjectName(QStringLiteral("globalMouseButtonSelect"));
    m_mouseButtonField = mouseField.item();
    m_mouseButtonController = mouseField.field;
    m_validationLabel = mouseField.field->feedbackLabel();
    m_validationLabel->setObjectName(QStringLiteral("globalMouseValidationMessage"));
    connect(m_mouseButtonController, &fields::FormField::feedbackActionRequested, modal, [this] {
        const auto* owner =
            m_runtimeSession.globalMouseCombinationOwner(m_action, modalCombination());
        const bool failed = owner != nullptr && owner == m_conflictOwner &&
                            !m_runtimeSession.clearBinding(owner->id);
        syncModalValidation(failed);
    });
    connect(&m_runtimeSession, &settings::SettingsRuntimeSession::fieldChanged, modal,
            [this](const QString&, const settings::SettingsFieldState&) { syncModalValidation(); });

    const auto combination = m_runtimeSession.globalMouseCombination(m_action);
    const settings::SettingsGlobalMouseCombination initial =
        combination.isUnset()
#ifdef Q_OS_MACOS
            ? settings::SettingsGlobalMouseCombination{{QStringLiteral("command")}, {}}
#else
            ? settings::SettingsGlobalMouseCombination{{QStringLiteral("windows")}, {}}
#endif
            : combination;
    modal->setContentWidget(content);
    syncModalText();
    QVariantList initialKeys;
    for (const QString& key : initial.activationKeys) {
        initialKeys.push_back(key);
    }
    // Measure native modifier tags at their eventual modal width before showing
    // the panel. The longer Command label otherwise wraps at the hidden widget's
    // default width and shrinks the visible editor on its first layout pass.
    m_activationSelect->resize(CONFIGURATION_MODAL_WIDTH - 2 * m_colorScheme.metricAlias.paddingLG,
                               m_activationSelect->sizeHint().height());
    m_activationSelect->layout()->setGeometry(m_activationSelect->rect());
    form->setInitialValues(
        {{QStringLiteral("activationKeys"), initialKeys},
         {QStringLiteral("mouseButton"),
          initial.mouseButton.isEmpty() ? QVariant() : QVariant(initial.mouseButton)}});
    form->resetFields();

    connect(m_activationSelect, &adqt::widgets::AdSelect::currentValuesChanged, this,
            [this](const QVariantList&) { syncModalValidation(); });
    connect(m_mouseButtonSelect, &adqt::widgets::AdSelect::currentValueChanged, this,
            [this](const QVariant&) { syncModalValidation(); });
    connect(
        modal, &adqt::widgets::AdModal::closeRequested, modal,
        [this, modal](adqt::widgets::AdModal::CloseReason reason) {
            if (reason == adqt::widgets::AdModal::CloseReason::OkAction &&
                (m_mouseButtonSelect->currentValue() == QStringLiteral("none") ||
                 !m_activationSelect->currentValues().isEmpty()) &&
                m_mouseButtonSelect->currentValue().isValid() &&
                m_runtimeSession.globalMouseCombinationAvailable(m_action, modalCombination())) {
                modal->accept();
            } else if (reason != adqt::widgets::AdModal::CloseReason::OkAction) {
                modal->reject();
            }
        });
    connect(modal, &adqt::widgets::AdModal::accepted, this, [this]() {
        if (m_runtimeSession.applyGlobalMouseCombination(m_action, modalCombination())) {
            m_activationController->notifyCommitted();
            m_mouseButtonController->notifyCommitted();
        }
    });
    connect(modal, &adqt::widgets::AdModal::finished, this,
            [this, modal](adqt::widgets::AdModal::DialogCode) {
                modal->deleteLater();
                m_modal = nullptr;
                m_activationField = nullptr;
                m_mouseButtonField = nullptr;
                m_mouseButtonController = nullptr;
                m_validationLabel = nullptr;
                m_conflictOwner = nullptr;
                m_activationSelect = nullptr;
                m_mouseButtonSelect = nullptr;
            });
    syncModalValidation();
    modal->open();
    syncModalValidation();
}

void GlobalMouseRow::syncButton() {
    if (m_button == nullptr) {
        return;
    }
    using Status = snow_shot::presentation::GlobalShortcutStatus;
    using Permission = snow_shot::presentation::GlobalMousePermissionState::Status;
    const auto combination = m_runtimeSession.globalMouseCombination(m_action);
    const auto* owner = m_runtimeSession.globalMouseCombinationOwner(m_action, combination);
    const auto conflict = owner ? tr("This mouse operation is assigned to %1")
                                      .arg(owner->definition->title.translated())
                                : QString();
    const bool ready = m_runtimeSession.globalMousePermissionState().status == Permission::Ready;
    m_button->setText(combinationLabel(combination));
    m_button->setRegistrationStatus(combination.isUnset() ? Status::Unset
                                    : ready && !owner     ? Status::Registered
                                                          : Status::Failed);
    m_button->setAccessibleDescription(conflict);
    m_button->registrationStatusTooltipTrigger()->setTooltipText(conflict);
    m_button->setRegistrationStatusTooltipVisible(owner != nullptr);
}

void GlobalMouseRow::syncModalText() {
    if (m_modal == nullptr || m_activationSelect == nullptr || m_mouseButtonSelect == nullptr) {
        return;
    }
    m_modal->setWindowTitle(tr("Set mouse operation for \"%1\"").arg(m_title));
    m_modal->setAcceptText(tr("OK"));
    m_modal->setRejectText(tr("Cancel"));
    if (m_activationField != nullptr) {
        m_activationField->setLabel(tr("Activation keys"));
        m_activationSelect->setAccessibleName(m_activationField->label());
    }
    if (m_mouseButtonField != nullptr) {
        m_mouseButtonField->setLabel(tr("Mouse operation"));
        m_mouseButtonSelect->setAccessibleName(m_mouseButtonField->label());
    }
    const QVariantList activation = m_activationSelect->currentValues();
    const QVariant mouseButton = m_mouseButtonSelect->currentValue();
    m_activationController->synchronize([this, &activation] {
        QList<adqt::widgets::AdSelect::Option> options;
        for (const QString& key : snow_shot::globalMouseActivationKeys())
            options.append(option(key, mouse::modifierLabel(mouse::modifierFlag(key))));
        m_activationSelect->setOptions(options);
        m_activationSelect->setCurrentValues(activation);
    });
    m_mouseButtonController->synchronize([this, &mouseButton] {
        QList<adqt::widgets::AdSelect::Option> options;
        for (const auto& choice : mouseChoices)
            options.append(option(choice.id, mouse::operationLabel(choice.binding)));
        m_mouseButtonSelect->setOptions(options);
        if (mouseButton.isValid()) {
            m_mouseButtonSelect->setCurrentValue(mouseButton);
        }
    });
    // Reserve the longest translated validation message before the modal is shown.
    const QFontMetrics metrics(m_validationLabel->font());
    const int messageWidth = CONFIGURATION_MODAL_WIDTH - 2 * m_colorScheme.metricAlias.paddingLG;
    int messageHeight = 0;
    const auto reserveMessage = [&](const QString& message) {
        messageHeight = qMax(
            messageHeight,
            metrics.boundingRect(QRect(0, 0, messageWidth, 0), Qt::TextWordWrap, message).height());
    };
    reserveMessage(tr("Select at least one activation key"));
    reserveMessage(tr("Select a mouse operation"));
    for (const auto& field : m_runtimeSession.registry().fields()) {
        if (field.definition &&
            std::holds_alternative<settings::SettingsGlobalMouseActionDefinition>(
                field.definition->payload)) {
            reserveMessage(fields::unregisterFailureText() + QLatin1Char('\n') +
                           tr("This mouse operation is assigned to %1")
                               .arg(field.definition->title.translated()) +
                           QLatin1Char(' ') + fields::unregisterActionText());
        }
    }
    m_mouseButtonController->reserveFeedbackHeight(messageHeight);
    syncModalValidation();
}

void GlobalMouseRow::syncModalValidation(bool unregisterFailed) {
    if (m_modal == nullptr || m_validationLabel == nullptr || m_activationSelect == nullptr ||
        m_mouseButtonSelect == nullptr) {
        return;
    }
    const bool hasKeys = !m_activationSelect->currentValues().isEmpty();
    const bool hasMouseButton = m_mouseButtonSelect->currentValue().isValid();
    const bool none = m_mouseButtonSelect->currentValue() == QStringLiteral("none");
    m_activationSelect->setEnabled(!none);
    const auto combination = modalCombination();
    m_conflictOwner = m_runtimeSession.globalMouseCombinationOwner(m_action, combination);
    const bool available = (none || hasKeys) && hasMouseButton && m_conflictOwner == nullptr &&
                           m_runtimeSession.globalMouseCombinationAvailable(m_action, combination);
    QString message;
    if (m_conflictOwner != nullptr) {
        message = tr("This mouse operation is assigned to %1")
                      .arg(m_conflictOwner->definition->title.translated());
    } else if (!available) {
        message =
            !hasKeys ? tr("Select at least one activation key") : tr("Select a mouse operation");
    }
    QStringList errors;
    if (unregisterFailed) {
        errors.append(fields::unregisterFailureText());
    }
    if (!message.isEmpty()) {
        errors.append(message);
    }
    m_mouseButtonController->setFeedback(
        errors, {}, false, m_conflictOwner ? fields::unregisterActionText() : QString());
    if (m_modal->acceptButton() != nullptr) {
        m_modal->acceptButton()->setEnabled(available);
    }
    applyTheme(m_colorScheme);
}

settings::SettingsGlobalMouseCombination GlobalMouseRow::modalCombination() const {
    if (m_mouseButtonSelect != nullptr &&
        m_mouseButtonSelect->currentValue() == QStringLiteral("none")) {
        return {};
    }
    QStringList keys;
    if (m_activationSelect != nullptr) {
        for (const QVariant& key : m_activationSelect->currentValues()) {
            keys.push_back(key.toString());
        }
    }
    keys.sort();
    return {keys, m_mouseButtonSelect != nullptr ? m_mouseButtonSelect->currentValue().toString()
                                                 : QString()};
}
