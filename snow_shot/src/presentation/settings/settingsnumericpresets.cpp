// SPDX-License-Identifier: GPL-3.0-or-later
#include "settingsnumericpresets_p.h"

#include "snow_shot/presentation/components/drawingpreseticons.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "theme/theme_manager.h"
#include "widgets/button.h"
#include "widgets/popover.h"
#include "widgets/slider.h"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPointer>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <optional>
#include <utility>

namespace snow_shot::presentation::settings {
namespace {
namespace fields = components::form_fields;
using adqt::widgets::AdButton;
using adqt::widgets::AdPopover;
using adqt::widgets::AdSlider;
using storage::drawing_presets::Group;

class NumericPresetButton final : public AdButton {
  public:
    NumericPresetButton(const SettingsNumericPresetsDefinition& definition, int index,
                        bool popupInModal, QWidget* parent)
        : AdButton(parent), m_definition(definition), m_index(index),
          m_value(storage::drawing_presets::definition(definition.binding)
                      .defaults[static_cast<std::size_t>(index)]),
          m_popup(new AdPopover(this)) {
        setButtonStyle(ButtonStyle::Outline);
        setAccentRole(AccentRole::Neutral);
        setFocusPolicy(Qt::StrongFocus);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        if (!isStroke())
            setIconRef(drawing_preset_icons::sizeGlyph(index).icon);
        m_popup->setSourceWidget(this);
        // Use the button activation signal so mouse, keyboard and accessibility actions agree.
        m_popup->setTriggers({});
        m_popup->setVisibilityPolicy(AdPopover::VisibilityPolicy::Manual);
        connect(this, &AdButton::clicked, this, [this] { setOpen(!m_popup->isVisible()); });
        connect(m_popup, &AdPopover::visibilityRequested, this, &NumericPresetButton::setOpen);
        m_popup->setPlacement(AdPopover::Placement::Top);
        if (popupInModal)
            m_popup->setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
        m_popup->setContentFactory([this] { return createSlider(); });
        connect(m_popup, &AdPopover::visibleChanged, this, [this](bool open) {
            setAccentRole(open ? AccentRole::Primary : AccentRole::Neutral);
            if (open && m_slider) {
                if (m_slider->window() != window())
                    m_slider->window()->activateWindow();
                m_slider->setFocus(Qt::PopupFocusReason);
            } else if (!open && m_slider) {
                // Accessible value changes have no matching editingFinished signal.
                finishEdit();
            }
        });
        refreshText();
    }

    QSize sizeHint() const override {
        const int edge = AdButton::sizeHint().height();
        return {edge, edge};
    }

    QSize minimumSizeHint() const override {
        return sizeHint();
    }

    void bind(fields::FormField* field, SettingsRuntimeSession& session) {
        m_field = field;
        m_session = &session;
    }

    int value() const {
        return m_value;
    }

    void setValue(int value) {
        // Synchronizing a sibling must preserve this slot's preview and pointer capture.
        if (value == m_value)
            return;
        m_value = value;
        cancelPreview();
    }

    void cancelPreview() {
        m_acceptedAtStart.reset();
        if (m_slider) {
            const QSignalBlocker blocker(m_slider);
            m_slider->cancelPointerDrag();
            m_slider->setValue(m_value);
        }
        refreshValue();
    }

    void refreshText() {
        const auto position = isStroke() ? QString::number(m_index + 1)
                                         : drawing_preset_icons::sizeGlyph(m_index).label;
        const QString name = m_definition.buttonLabel.translated().arg(position);
        setAccessibleName(name);
        if (m_slider) {
            m_slider->setAccessibleName(name);
            m_label->setText(name);
        }
        refreshValue();
    }

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == m_slider && event->type() == QEvent::KeyPress) {
            const auto* key = static_cast<QKeyEvent*>(event);
            if ((key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) &&
                (key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::ShiftModifier)) {
                // The popup has its own focus chain. Resume traversal from the trigger.
                const bool forward =
                    key->key() == Qt::Key_Tab && key->modifiers() == Qt::NoModifier;
                setOpen(false);
                focusNextPrevChild(forward);
                return true;
            }
        }
        return AdButton::eventFilter(watched, event);
    }

    void paintEvent(QPaintEvent* event) override {
        AdButton::paintEvent(event);
        if (!isStroke())
            return;
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
        QPainter painter(this);
        const auto color = !isEnabled()                           ? theme.colorTextDisabled
                           : m_popup->isVisible() || underMouse() ? theme.colorPrimary
                                                                  : theme.colorText;
        drawing_preset_icons::paintStroke(painter, size(), m_index, height() / 32.0, color);
    }

  private:
    bool isStroke() const {
        return m_definition.binding == Group::StrokeWidth;
    }

    void setOpen(bool open) {
        if (!open && m_slider && m_slider->hasFocus() && isVisible() && isEnabled())
            setFocus(Qt::PopupFocusReason);
        m_popup->setVisible(open);
    }

    QVector<int> acceptedValues() const {
        return m_session->state(m_field->metadata().id).acceptedValue.value<QVector<int>>();
    }

    void previewValue() {
        // The displayed draft can differ from storage after a rejected write.
        if (!m_acceptedAtStart && m_field && m_session) {
            const auto accepted = acceptedValues();
            if (m_index < accepted.size())
                m_acceptedAtStart = accepted.at(m_index);
        }
        refreshValue();
    }

    void finishEdit() {
        const int value = qRound(m_slider->value());
        m_slider->cancelPointerDrag();
        const auto baseline = std::exchange(m_acceptedAtStart, std::nullopt);
        if (m_value == value || !m_field || !m_session)
            return;

        // Pick up queued backend changes before publishing the row. A concurrent change
        // to this slot wins, while edits to sibling slots are carried forward.
        m_session->refreshField(m_field->metadata().id);
        auto latest = acceptedValues();
        if (!baseline || m_index >= latest.size() || latest.at(m_index) != *baseline) {
            cancelPreview();
            return;
        }
        latest[m_index] = value;
        m_field->syncValue(QVariant::fromValue(latest));
        m_field->notifyEdited();
    }

    void refreshValue() {
        // Only the slider holds the preview. Form values stay stable until editing finishes.
        const int displayed = m_slider ? qRound(m_slider->value()) : m_value;
        const QString pixels =
            QCoreApplication::translate("SettingsCatalog", "%1 px").arg(displayed);
        setAccessibleDescription(pixels);
        setToolTip(QCoreApplication::translate("SettingsCatalog", "%1 (%2)")
                       .arg(accessibleName(), pixels));
        if (m_slider)
            m_readout->setText(pixels);
    }

    QWidget* createSlider() {
        auto* panel = new QWidget;
        auto* layout = new QVBoxLayout(panel);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(4);
        auto* header = new QHBoxLayout;
        m_label = new QLabel(panel);
        m_readout = new QLabel(panel);
        m_readout->setObjectName(QStringLiteral("form-field-value"));
        header->addWidget(m_label, 1);
        header->addWidget(m_readout);
        layout->addLayout(header);
        const auto& spec = storage::drawing_presets::definition(m_definition.binding);
        m_slider = new AdSlider(panel);
        m_slider->installEventFilter(this);
        m_slider->setRange(spec.minimum, spec.maximum);
        m_slider->setSingleStep(1);
        m_slider->setPageStep(10);
        m_slider->setMinimumWidth(220);
        m_slider->setTooltipEnabled(false);
        m_slider->setValue(m_value);
        m_label->setBuddy(m_slider);
        layout->addWidget(m_slider);
        refreshText();
        connect(m_slider, &AdSlider::valueChanged, this, &NumericPresetButton::previewValue);
        connect(m_slider, &AdSlider::editingFinished, this, &NumericPresetButton::finishEdit);
        return panel;
    }

    const SettingsNumericPresetsDefinition m_definition;
    const int m_index;
    int m_value;
    std::optional<int> m_acceptedAtStart;
    AdPopover* const m_popup;
    QPointer<fields::FormField> m_field;
    QPointer<SettingsRuntimeSession> m_session;
    QPointer<AdSlider> m_slider;
    QLabel* m_label = nullptr;
    QLabel* m_readout = nullptr;
};
} // namespace

fields::Handle<QWidget> numericPresetsField(const fields::Metadata& metadata,
                                            const SettingsNumericPresetsDefinition& definition,
                                            fields::Options options,
                                            SettingsRuntimeSession& session) {
    auto* host = new QWidget;
    host->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* layout = new QHBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->setAlignment(options.presentation == fields::Presentation::SettingsRow
                             ? Qt::AlignRight | Qt::AlignVCenter
                             : Qt::AlignLeft | Qt::AlignVCenter);
    const auto& spec = storage::drawing_presets::definition(definition.binding);
    QVector<NumericPresetButton*> buttons;
    buttons.reserve(std::ssize(spec.defaults));
    for (int i = 0; i < std::ssize(spec.defaults); ++i) {
        auto* button = new NumericPresetButton(definition, i, options.popupInModal, host);
        button->setObjectName(
            generatedObjectName(QStringLiteral("settings-numeric-preset"),
                                metadata.id + QLatin1Char('.') + QString::number(i + 1)));
        layout->addWidget(button);
        buttons.append(button);
    }

    // Keep field-level help on the group and each button's own value on the button.
    host->setFocusProxy(buttons.first());
    // Each slider already emits one edit per completed interaction.
    options.commitPolicy = fields::CommitPolicy::Immediate;
    fields::CustomBinding binding;
    binding.control = host;
    binding.focusWidget = host;
    binding.readValue = [buttons] {
        QVector<int> result;
        result.reserve(buttons.size());
        for (auto* button : buttons)
            result.append(button->value());
        return QVariant::fromValue(result);
    };
    binding.writeValue = [buttons](const QVariant& value) {
        const auto values = value.value<QVector<int>>();
        if (values.size() != buttons.size())
            return;
        for (int i = 0; i < buttons.size(); ++i)
            buttons.at(i)->setValue(values.at(i));
    };
    binding.retranslate = [buttons] {
        for (auto* button : buttons)
            button->refreshText();
    };
    const auto handle = fields::custom(metadata, std::move(binding), options);
    for (auto* button : buttons)
        button->bind(handle.field, session);
    QObject::connect(&session, &SettingsRuntimeSession::fieldReset, host,
                     [id = metadata.id, buttons](const QString& fieldId) {
                         if (fieldId == id) {
                             for (auto* button : buttons)
                                 button->cancelPreview();
                         }
                     });
    return handle;
}

} // namespace snow_shot::presentation::settings
