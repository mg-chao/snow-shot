#include "snow_shot/presentation/settings/settingsformfield.h"
#include "settingsnumericpresets_p.h"

#include "snow_shot/app/edition.h"
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
#include "snow_shot/network/snowshotapiclient.h"
#endif
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/timevariables.h"
#include "snow_shot/storage/screenshotexportvariables.h"
#include "theme/theme.h"
#include "widgets/descriptions.h"
#include "widgets/radio.h"
#include "widgets/modal.h"
#include "widgets/scroll_area.h"

#include <QEvent>
#include <QFileDialog>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStyle>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <type_traits>

namespace snow_shot::presentation::settings {
namespace fields = components::form_fields;

namespace {
using adqt::widgets::AdDescriptions;

AdDescriptions* addVariableSection(QVBoxLayout* layout) {
    auto* section = new AdDescriptions(layout->parentWidget());
    section->setBordered(true);
    section->setDescriptionSize(AdDescriptions::Size::Small);
    section->setColumn(1);
    AdDescriptions::ComponentTokens tokens;
    tokens.metrics.titleMarginBottom = 8;
    section->setComponentTokens(tokens);
    section->setSemanticStyleResolver([section](const AdDescriptions::ComponentTokenContext&) {
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(section);
        AdDescriptions::SemanticStyles styles;
        QFont code = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        code.setStyleHint(QFont::Monospace);
        code.setPixelSize(qRound(theme.fontSize));
        styles.label.font = code;
        styles.label.textColor = theme.colorText;
        styles.root.backgroundColor = theme.colorBgElevated;
        QFont heading = theme.appFont;
        heading.setPixelSize(qRound(theme.fontSize));
        heading.setWeight(QFont::DemiBold);
        styles.title.font = heading;
        styles.extra.textColor = theme.colorTextSecondary;
        return styles;
    });
    layout->addWidget(section);
    return section;
}

class VariableHelpContent final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(SettingsVariableHelp)

  public:
    VariableHelpContent(adqt::widgets::AdScrollArea* scroll, bool directory)
        : QWidget(scroll->viewport()), m_scroll(scroll) {
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 4, 0, 4);
        layout->setSpacing(20);
        auto* capture = addVariableSection(layout);
        capture->addItem(QStringLiteral("{YYYY-MM-DD}"), tr("Date and time"));
        capture->addItem(QStringLiteral("{AN}"), tr("Application name"));
        capture->addItem(QStringLiteral("{WN}"), tr("Window name"));
        capture->addItem(QStringLiteral("{SCREEN}"),
                         tr("Source display (Display-1, Display-2, or Multi)"));
        if (directory) {
            capture->setTitle(tr("Time and source"));
            auto* folders = addVariableSection(layout);
            folders->setColumn(2);
            folders->setTitle(tr("System folders"));
            folders->setExtra(tr("Path prefix only"));
            folders->addItem(QStringLiteral("{HOME}"), tr("Home"));
            folders->addItem(QStringLiteral("{DESKTOP}"), tr("Desktop"));
            folders->addItem(QStringLiteral("{PICTURES}"), tr("Pictures"));
            folders->addItem(QStringLiteral("{DOCUMENTS}"), tr("Documents"));
            folders->addItem(QStringLiteral("{VIDEOS}"), tr("Videos"));
            folders->addItem(QStringLiteral("{DOWNLOADS}"), tr("Downloads"));
            const int twoColumnWidth = folders->minimumSizeHint().width();
            folders->setResponsiveColumns({{0, 1}, {twoColumnWidth, 2}});
        }
    }

  protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        // AdScrollArea fits its content to the viewport width. Cap the viewport at that
        // natural height so short references do not leave empty space above the footer.
        m_scroll->setMaximumHeight(event->size().height());
    }

  private:
    adqt::widgets::AdScrollArea* m_scroll;
};
} // namespace

struct SettingsFormField::Impl {
    Impl(SettingsFormField& owner, const SettingsFieldDescriptor& fieldDescriptor,
         SettingsRuntimeSession& runtime, fields::Options options)
        : q(owner), descriptor(fieldDescriptor), session(runtime) {
        const auto& definition = *descriptor.definition;
        fields::Metadata metadata{descriptor.id, definition.title, definition.description};
        const auto* text = std::get_if<SettingsTextDefinition>(&definition.payload);
        const auto* directory = std::get_if<SettingsDirectoryPathDefinition>(&definition.payload);
        if ((directory != nullptr &&
             (directory->binding == SettingsDirectoryPathBinding::ScreenshotImageDirectory ||
              directory->binding == SettingsDirectoryPathBinding::ScreenRecordingVideoDirectory)) ||
            (text != nullptr &&
             (text->binding == SettingsTextBinding::ScreenshotManualFilenameFormat ||
              text->binding == SettingsTextBinding::ScreenshotAutoFilenameFormat ||
              text->binding == SettingsTextBinding::ScreenRecordingVideoFilenameFormat))) {
            metadata.descriptionAction = {
                "SettingsVariableHelp",
                QT_TRANSLATE_NOOP("SettingsVariableHelp", "Variable description")};
        }
        options.allowClear = descriptor.kind == SettingsFieldKind::FilePath ||
                             descriptor.kind == SettingsFieldKind::DirectoryPath;
        std::visit(
            [&](const auto& payload) {
                using Payload = std::decay_t<decltype(payload)>;
                if constexpr (std::is_same_v<Payload, SettingsSelectDefinition>) {
                    if (payload.control == SettingsSelectDefinition::Control::Segmented) {
                        const auto handle = fields::segmented(metadata, {}, options);
                        field = handle.field;
                        editor = handle.editor;
                        return;
                    }
                    metadata.dangerAfterFirstSentence =
                        payload.binding == SettingsSelectBinding::ScreenshotHiDpiImageScaling;
                    metadata.placeholder = payload.placeholder;
                    const auto key = payload.source == SettingsSelectSource::LocalDevices
                                         ? fields::SelectKey::ExactString
                                         : fields::SelectKey::Standard;
                    const auto handle = fields::select(metadata, {}, options, key);
                    if (payload.fitPopupToContents)
                        handle.editor->setPopupMatchSelectWidth(false);
                    field = handle.field;
                    editor = handle.editor;
                    if (payload.refreshOnOpen()) {
                        QTimer::singleShot(0, &q, [this, binding = payload.binding] {
                            session.requestSelectOptions(binding);
                        });
                        QObject::connect(handle.editor, &adqt::widgets::AdSelect::popupOpening, &q,
                                         [this, binding = payload.binding] {
                                             session.requestSelectOptions(binding);
                                         });
                    }
                    if (payload.source == SettingsSelectSource::FontFamilies) {
                        field->setChoiceUpdater(
                            [this](const auto& choices) { updateFontModel(choices); });
                        QObject::connect(handle.editor, &adqt::widgets::AdSelect::popupOpening, &q,
                                         [this] {
                                             if (fontOptionsLoaded)
                                                 return;
                                             fontOptionsLoaded = true;
                                             session.requestFontOptions();
                                             syncChoices();
                                         });
                    }
                } else if constexpr (std::is_same_v<Payload, SettingsMultiSelectDefinition>) {
                    metadata.placeholder = payload.placeholder;
                    const auto handle = fields::multiSelect(metadata, {}, options);
                    if (payload.fitPopupToContents)
                        handle.editor->setPopupMatchSelectWidth(false);
                    field = handle.field;
                    editor = handle.editor;
                } else if constexpr (std::is_same_v<Payload, SettingsSwitchDefinition>) {
                    metadata.dangerAfterFirstSentence =
                        payload.binding == SettingsSwitchBinding::OcrHardwareAcceleration;
                    const auto handle = fields::switchField(metadata, options);
                    field = handle.field;
                    editor = handle.editor;
                } else if constexpr (std::is_same_v<Payload, SettingsIntegerDefinition> ||
                                     std::is_same_v<Payload, SettingsSliderDefinition>) {
                    metadata.suffix = payload.suffix;
                    fields::NumberOptions numberOptions;
                    const auto* schema =
                        storage::ConfigurationSchema::entry(descriptor.configurationKey);
                    Q_ASSERT(schema != nullptr && schema->integerRange.has_value());
                    if (schema != nullptr && schema->integerRange.has_value()) {
                        numberOptions.minimum = schema->integerRange->minimum;
                        numberOptions.maximum = schema->integerRange->maximum;
                        numberOptions.step = schema->integerRange->step;
                    }
                    if constexpr (std::is_same_v<Payload, SettingsIntegerDefinition>) {
                        const auto handle = fields::number(metadata, numberOptions, options);
                        field = handle.field;
                        editor = handle.editor;
                    } else {
                        options.commitPolicy =
                            payload.binding == SettingsSliderBinding::PinBorderWidth
                                ? fields::CommitPolicy::Immediate
                                : fields::CommitPolicy::OnFinish;
                        const auto handle = fields::slider(metadata, numberOptions, options);
                        field = handle.field;
                        editor = handle.editor;
                        handle.editor->setPageStep(std::max(numberOptions.step, 10.0));
                        handle.editor->setTooltipEnabled(true);
                    }
                } else if constexpr (std::is_same_v<Payload, SettingsColorDefinition>) {
                    options.commitPolicy = fields::CommitPolicy::OnFinish;
                    const auto handle = fields::color(metadata, options);
                    field = handle.field;
                    editor = handle.editor;
                    handle.editor->setAlphaChannelEnabled(payload.alphaChannelEnabled);
                    handle.editor->setAllowClear(false);
                    handle.editor->setTriggerTextVisible(true);
                } else if constexpr (std::is_same_v<Payload, SettingsNumericPresetsDefinition>) {
                    const auto handle = numericPresetsField(metadata, payload, options, session);
                    field = handle.field;
                    editor = handle.editor;
                } else if constexpr (std::is_same_v<Payload, SettingsColorPaletteDefinition>) {
                    options.commitPolicy = fields::CommitPolicy::OnFinish;
                    auto* host = new QWidget;
                    host->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
                    auto* layout = new QHBoxLayout(host);
                    layout->setContentsMargins(0, 0, 0, 0);
                    layout->setSpacing(8);
                    layout->setAlignment(options.presentation == fields::Presentation::SettingsRow
                                             ? Qt::AlignRight | Qt::AlignVCenter
                                             : Qt::AlignLeft | Qt::AlignVCenter);
                    QVector<adqt::widgets::AdColorPicker*> pickers;
                    pickers.reserve(payload.colorCount);
                    for (int index = 0; index < payload.colorCount; ++index) {
                        auto* picker = new adqt::widgets::AdColorPicker(host);
                        picker->setObjectName(generatedObjectName(
                            QStringLiteral("settings-color-preset"),
                            descriptor.id + QLatin1Char('.') + QString::number(index + 1)));
                        picker->setPopupPrewarmEnabled(false);
                        picker->setSize(adqt::widgets::AdColorPicker::Size::Middle);
                        picker->setModeOptions({adqt::widgets::AdColorPicker::Mode::Solid});
                        picker->setMode(adqt::widgets::AdColorPicker::Mode::Solid);
                        picker->setFormat(adqt::widgets::AdColorPicker::Format::Hex);
                        picker->setAllowClear(false);
                        picker->setAlphaChannelEnabled(true);
                        picker->setTriggerTextVisible(false);
                        picker->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
                        if (options.popupInModal) {
                            picker->setPopupLayerMode(
                                adqt::widgets::AdColorPicker::PopupLayerMode::QtTool);
                        }
                        layout->addWidget(picker);
                        pickers.push_back(picker);
                    }
                    const auto handle = fields::custom(
                        metadata,
                        {host, pickers.isEmpty() ? host : pickers.first(),
                         [pickers] {
                             QVector<QColor> colors;
                             colors.reserve(pickers.size());
                             for (const auto* picker : pickers)
                                 colors.push_back(picker->value().solidColor);
                             return QVariant::fromValue(colors);
                         },
                         [pickers](const QVariant& value) {
                             const auto colors = value.value<QVector<QColor>>();
                             for (int index = 0; index < pickers.size() && index < colors.size();
                                  ++index) {
                                 pickers.at(index)->setValue(
                                     adqt::widgets::AdColorValue::solid(colors.at(index)));
                             }
                         },
                         [pickers, label = payload.buttonLabel] {
                             for (int index = 0; index < pickers.size(); ++index) {
                                 const QString text = label.translated().arg(index + 1);
                                 pickers.at(index)->setAccessibleName(text);
                                 pickers.at(index)->setToolTip(text);
                             }
                         }},
                        options);
                    field = handle.field;
                    editor = handle.editor;
                    for (auto* picker : pickers) {
                        QObject::connect(picker, &adqt::widgets::AdColorPicker::valueChanged, field,
                                         [control = field] { control->notifyEdited(); });
                        QObject::connect(picker, &adqt::widgets::AdColorPicker::editingFinished,
                                         field, [control = field] { control->notifyCommitted(); });
                    }
                } else if constexpr (std::is_same_v<Payload, SettingsRadioDefinition>) {
                    QVector<fields::Choice> choices;
                    for (const auto& option : payload.options)
                        choices.push_back({option.value, option.label});
                    const auto handle = fields::radio(metadata, choices, options);
                    field = handle.field;
                    editor = field->controlWidget();
                    radioGroup = handle.editor;
                    radioGroup->setControlSize(adqt::widgets::AdRadio::ControlSize::Small);
                    for (int index = 0; index < payload.options.size(); ++index) {
                        if (auto* radio =
                                qobject_cast<adqt::widgets::AdRadio*>(radioGroup->button(index))) {
                            radio->setIcon(QIcon(payload.options.at(index).iconResource));
                            radio->setIconSize(QSize(24, 24));
                        }
                    }
                } else if constexpr (std::is_same_v<Payload, SettingsFilePathDefinition>) {
                    options.commitPolicy = fields::CommitPolicy::OnFinish;
                    const auto handle = fields::filePath(metadata, options);
                    field = handle.field;
                    editor = handle.editor;
                    QObject::connect(handle.editor, &DirectoryPathInput::browseRequested, &q,
                                     [this, payload](const QString& current) {
                                         const QString path = QFileDialog::getOpenFileName(
                                             field->viewWidget()->window(),
                                             payload.dialogTitle.translated(), current,
                                             payload.fileFilter.translated());
                                         commitBrowsedPath(path);
                                     });
                } else if constexpr (std::is_same_v<Payload, SettingsDirectoryPathDefinition>) {
                    options.commitPolicy = fields::CommitPolicy::OnFinish;
                    const auto handle = fields::directoryPath(metadata, options);
                    field = handle.field;
                    editor = handle.editor;
                    QObject::connect(
                        handle.editor, &DirectoryPathInput::browseRequested, &q,
                        [this, payload](const QString& current) {
                            const QString path = QFileDialog::getExistingDirectory(
                                field->viewWidget()->window(), payload.dialogTitle.translated(),
                                (payload.binding == SettingsDirectoryPathBinding::
                                                        ScreenshotImageDirectory ||
                                         payload.binding == SettingsDirectoryPathBinding::
                                                                ScreenRecordingVideoDirectory
                                     ? storage::expandScreenshotExportDirectory(
                                           current, QDateTime::currentDateTime())
                                     : storage::expandTimeVariables(current,
                                                                    QDateTime::currentDateTime())));
                            commitBrowsedPath(path);
                        });
                } else if constexpr (std::is_same_v<Payload, SettingsTextDefinition>) {
                    options.commitPolicy = fields::CommitPolicy::OnFinish;
                    options.allowClear = payload.binding == SettingsTextBinding::ServerUrl ||
                                         payload.binding == SettingsTextBinding::HttpProxy;
                    const auto handle = fields::text(metadata, options);
                    field = handle.field;
                    editor = handle.editor;
                    if (payload.binding == SettingsTextBinding::HttpProxy)
                        handle.editor->setPlaceholderText(QStringLiteral("http://127.0.0.1:7890"));
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
                    if (payload.binding == SettingsTextBinding::ServerUrl)
                        handle.editor->setPlaceholderText(SnowShotApiClient::configuredBaseUrl());
#endif
                }
            },
            definition.payload);
        Q_ASSERT(field != nullptr && editor != nullptr);
        QObject::connect(field, &fields::FormField::descriptionActionRequested, &q,
                         [this] { showVariableDescription(); });
        q.setParent(field->viewWidget());
        field->viewWidget()->setObjectName(
            generatedObjectName(QStringLiteral("settings-item"), descriptor.id));
        editor->setObjectName(
            generatedObjectName(QStringLiteral("settings-control"), descriptor.id));
        if (radioGroup != nullptr && field->focusWidget() != editor) {
            editor->setObjectName(descriptor.id);
            field->focusWidget()->setObjectName(
                generatedObjectName(QStringLiteral("settings-control"), descriptor.id));
        }
        QObject::connect(
            field, &fields::FormField::valueCommitted, &q, [this](const QVariant& value) {
                const QVariant draft = descriptor.kind == SettingsFieldKind::Integer ||
                                               descriptor.kind == SettingsFieldKind::Slider
                                           ? QVariant(value.toInt())
                                           : value;
                if (const auto* file =
                        std::get_if<SettingsFilePathDefinition>(&descriptor.definition->payload)) {
                    static_cast<void>(session.applyFilePathValue(file->binding, draft.toString()));
                } else {
                    static_cast<void>(session.submitDraft(descriptor.id, draft));
                }
                sync();
            });
        QObject::connect(&session, &SettingsRuntimeSession::fieldChanged, &q,
                         [this](const QString& id, const SettingsFieldState& state) {
                             if (id == descriptor.id)
                                 sync(&state);
                         });
        QObject::connect(&session, &SettingsRuntimeSession::filePathStatusChanged, &q,
                         [this](SettingsFilePathBinding binding) {
                             const auto* file = std::get_if<SettingsFilePathDefinition>(
                                 &descriptor.definition->payload);
                             if (file != nullptr && file->binding == binding)
                                 sync();
                         });
        QObject::connect(&session, &SettingsRuntimeSession::optionsChanged, &q,
                         [this](const QString& id, const SettingsOptions& optionsState) {
                             if (id != descriptor.id)
                                 return;
                             syncChoices(&optionsState);
                             sync();
                         });
        retranslateUi();
    }

    void retranslateVariableDescription() {
        if (!variableModal)
            return;
        variableModal->setWindowTitle(
            QCoreApplication::translate("SettingsVariableHelp", "Variable description"));
        variableModal->setAcceptText(QCoreApplication::translate("SettingsVariableHelp", "OK"));
        auto* scroll = new adqt::widgets::AdScrollArea;
        auto* body =
            new VariableHelpContent(scroll, std::holds_alternative<SettingsDirectoryPathDefinition>(
                                                descriptor.definition->payload));
        scroll->setContentWidget(body);
        scroll->viewport()->setAutoFillBackground(false);
        body->setAutoFillBackground(false);
        variableModal->setContentWidget(scroll);
    }

    void showVariableDescription() {
        if (variableModal)
            return;
        auto* modal = new adqt::widgets::AdModal(field->viewWidget());
        variableModal = modal;
        modal->setObjectName(QStringLiteral("settingsVariableDescriptionModal"));
        modal->setMode(adqt::widgets::AdModal::Mode::Overlay);
        modal->setOwnerWindow(field->viewWidget()->window());
        modal->setCentered(true);
        modal->setPreferredWidth(520);
        modal->setPreset(adqt::widgets::AdModal::Preset::Plain);
        modal->setStandardButtons(adqt::widgets::AdModal::StandardButton::Ok);
        QObject::connect(modal, &adqt::widgets::AdModal::finished, &q,
                         [this, modal](adqt::widgets::AdModal::DialogCode) {
                             variableModal = nullptr;
                             modal->deleteLater();
                         });
        retranslateVariableDescription();
        modal->setOpen(true);
    }

    void commitBrowsedPath(const QString& path) {
        if (path.isEmpty())
            return;
        field->synchronize(
            [this, &path] { qobject_cast<DirectoryPathInput*>(editor)->setText(path); });
        field->notifyEdited();
        field->notifyCommitted();
    }

    QVector<fields::Choice> selectChoices(const SettingsSelectDefinition& definition,
                                          const SettingsOptions& snapshot) const {
        QVector<fields::Choice> choices;
        const bool font = definition.source == SettingsSelectSource::FontFamilies;
        if (font && !fontOptionsLoaded) {
            // Another editor may have loaded the catalog. Keep this model lazy until opened.
            for (const auto& option : definition.options)
                choices.push_back({option.value, option.label});
        } else {
            choices.reserve(snapshot.values.size());
            for (const auto& option : snapshot.values)
                choices.push_back({option.value, {}, option.label});
        }
        if (font) {
            const QString current = session.state(descriptor.id).draftValue.toString();
            if (!current.isEmpty() &&
                std::none_of(choices.cbegin(), choices.cend(), [&current](const auto& choice) {
                    return choice.value.toString() == current;
                }))
                choices.push_back({current, {}, current});
            std::sort(choices.begin(), choices.end(), [](const auto& first, const auto& second) {
                if (first.value.toString().isEmpty() != second.value.toString().isEmpty())
                    return first.value.toString().isEmpty();
                const QString a = first.label.isValid() ? first.label.translated() : first.text;
                const QString b = second.label.isValid() ? second.label.translated() : second.text;
                return QString::compare(a, b, Qt::CaseInsensitive) < 0;
            });
        }
        return choices;
    }

    void syncDraftValue(const QVariant& draft, const SettingsOptions* updated = nullptr) {
        QVariant displayed = draft;
        const auto* select = std::get_if<SettingsSelectDefinition>(&descriptor.definition->payload);
        if (select && select->source == SettingsSelectSource::LocalDevices) {
            // AdSelect displays unlisted values as custom text. Keep an unavailable ID in
            // the draft, leaving the editor empty so the explicit default stays selectable.
            const auto snapshot = updated ? *updated : session.options(descriptor.id);
            if (std::none_of(snapshot.values.cbegin(), snapshot.values.cend(),
                             [&draft](const auto& option) { return option.value == draft; }))
                displayed.clear();
        }
        field->syncValue(displayed);
        lastDraft = draft;
        hasState = true;
    }

    void syncChoices(const SettingsOptions* updated = nullptr) {
        const auto& payload = descriptor.definition->payload;
        if (const auto* select = std::get_if<SettingsSelectDefinition>(&payload)) {
            const auto snapshot = updated ? *updated : session.options(descriptor.id);
            optionsError = snapshot.error;
            field->setChoices(selectChoices(*select, snapshot));
            // Refreshed choices can resolve a previously missing value without a draft change.
            if (select->refreshOnOpen())
                syncDraftValue(session.state(descriptor.id).draftValue, &snapshot);
            if (auto* control = qobject_cast<adqt::widgets::AdSelect*>(editor))
                control->setLoading(snapshot.loading);
        } else if (const auto* multi = std::get_if<SettingsMultiSelectDefinition>(&payload)) {
            QVector<fields::Choice> choices;
            for (const auto& option : multi->options)
                choices.push_back({option.value, option.label});
            field->setChoices(choices);
        }
    }

    void updateFontModel(const QVector<fields::Choice>& choices) {
        QVector<adqt::widgets::AdSelect::Option> options;
        for (const auto& choice : choices) {
            adqt::widgets::AdSelect::Option option;
            option.value = choice.value;
            option.label = choice.label.isValid() ? choice.label.translated() : choice.text;
            options.push_back(option);
        }
        const auto same = [](const auto& first, const auto& second) {
            return first.value == second.value && first.label == second.label;
        };
        if (fontModelInitialized && options.size() == presentedFontOptions.size() &&
            std::equal(options.cbegin(), options.cend(), presentedFontOptions.cbegin(), same))
            return;
        fontModelInitialized = true;
        presentedFontOptions = options;
        auto* control = qobject_cast<adqt::widgets::AdSelect*>(editor);
        const QSignalBlocker blocker(control);
        auto* model = new QStandardItemModel(control);
        for (const auto& option : options) {
            auto* row = new QStandardItem(option.label);
            row->setData(option.label, adqt::widgets::AdSelect::DefaultLabelRole);
            row->setData(option.value, adqt::widgets::AdSelect::DefaultValueRole);
            if (!option.value.toString().isEmpty())
                row->setData(QFont(option.value.toString()), Qt::FontRole);
            model->appendRow(row);
        }
        auto* previousModel = control->model();
        control->setModel(model);
        control->setCurrentValue(session.state(descriptor.id).draftValue);
        if (previousModel != nullptr)
            previousModel->deleteLater();
    }

    void sync(const SettingsFieldState* providedState = nullptr) {
        const auto state = providedState != nullptr ? *providedState : session.state(descriptor.id);
        // Repeated refreshes and translation preserve a text draft that has not yet committed.
        if (!hasState || lastDraft != state.draftValue) {
            if (const auto* select =
                    std::get_if<SettingsSelectDefinition>(&descriptor.definition->payload);
                select != nullptr && select->source == SettingsSelectSource::FontFamilies)
                syncChoices();
            syncDraftValue(state.draftValue);
        }
        bool enabled = state.enabled;
        if (const auto* toggle =
                std::get_if<SettingsSwitchDefinition>(&descriptor.definition->payload)) {
            enabled = enabled && session.switchEnabled(toggle->binding);
            const QString hint = session.switchHint(toggle->binding);
            field->setDescriptionOverride(hint);
            editor->setToolTip(hint);
        }
        field->setFieldEnabled(enabled);
        field->setFieldVisible(state.visible);
        const QString error = !state.error.isEmpty() ? state.error : optionsError;
        field->setFeedback(error.isEmpty() ? QStringList() : QStringList{error}, {}, state.busy);
        if (const auto* file =
                std::get_if<SettingsFilePathDefinition>(&descriptor.definition->payload)) {
            const QString status = session.filePathStatus(file->binding);
            const bool statusError = session.filePathStatusError(file->binding);
            QString description;
            if (!status.isEmpty()) {
                description = descriptor.definition->description.translated();
                if (!description.isEmpty())
                    description += QLatin1Char('\n');
                description += status;
            }
            field->setDescriptionOverride(description, statusError);
            if (statusError)
                field->item()->setValidateStatus(adqt::widgets::AdFormItem::ValidateStatus::Error);
            qobject_cast<FilePathInput*>(editor)->lineEdit()->setStatus(
                statusError || !error.isEmpty() ? adqt::widgets::AdLineEdit::Status::Error
                                                : adqt::widgets::AdLineEdit::Status::None);
        }
        const auto applyProperties = [&state](QWidget* target) {
            bool changed = false;
            const auto setProperty = [target, &changed](const char* name, const QVariant& value) {
                if (target->property(name) != value) {
                    target->setProperty(name, value);
                    changed = true;
                }
            };
            setProperty("settingsDirty", state.dirty);
            setProperty("settingsPending", state.busy);
            setProperty("settingsConflicted", state.conflicted);
            setProperty("settingsError", state.error);
            if (changed && target->testAttribute(Qt::WA_WState_Polished)) {
                target->style()->unpolish(target);
                target->style()->polish(target);
                target->update();
            }
        };
        applyProperties(editor);
        if (field->focusWidget() != editor)
            applyProperties(field->focusWidget());
    }

    void retranslateUi() {
        retranslateVariableDescription();
        syncChoices();
        field->retranslateUi();
        if (const auto* file =
                std::get_if<SettingsFilePathDefinition>(&descriptor.definition->payload)) {
            auto* control = qobject_cast<FilePathInput*>(editor);
            control->setBrowseButtonText(file->buttonText.translated());
            control->setPlaceholderText(
                file->fileFilter.translated().section(QStringLiteral(";;"), 0, 0));
        } else if (const auto* directory = std::get_if<SettingsDirectoryPathDefinition>(
                       &descriptor.definition->payload)) {
            qobject_cast<DirectoryPathInput*>(editor)->setBrowseButtonText(
                directory->buttonText.translated());
        }
#if SNOW_SHOT_ENABLE_API_CONFIGURATION
        else if (const auto* text =
                     std::get_if<SettingsTextDefinition>(&descriptor.definition->payload);
                 text != nullptr && text->binding == SettingsTextBinding::ServerUrl) {
            qobject_cast<adqt::widgets::AdLineEdit*>(editor)->setPlaceholderText(
                SnowShotApiClient::configuredBaseUrl());
        }
#endif
        sync();
    }

    SettingsFormField& q;
    const SettingsFieldDescriptor& descriptor;
    SettingsRuntimeSession& session;
    fields::FormField* field = nullptr;
    QPointer<adqt::widgets::AdModal> variableModal;
    QWidget* editor = nullptr;
    adqt::widgets::AdRadioButtonGroup* radioGroup = nullptr;
    QVariant lastDraft;
    bool hasState = false;
    bool fontOptionsLoaded = false;
    bool fontModelInitialized = false;
    QVector<adqt::widgets::AdSelect::Option> presentedFontOptions;
    QString optionsError;
};

bool SettingsFormField::supports(const SettingsFieldDescriptor& descriptor) {
    if (!descriptor.definition)
        return false;
    using Kind = SettingsFieldKind;
    switch (descriptor.kind) {
    case Kind::Select:
    case Kind::Switch:
    case Kind::Integer:
    case Kind::MultiSelect:
    case Kind::Slider:
    case Kind::Color:
    case Kind::ColorPalette:
    case Kind::NumericPresets:
    case Kind::Radio:
    case Kind::FilePath:
    case Kind::DirectoryPath:
    case Kind::Text:
        return true;
    case Kind::ShortcutAction:
    case Kind::LocalShortcut:
    case Kind::GlobalMouseAction:
    case Kind::MouseOperation:
    case Kind::Action:
    case Kind::Custom:
        return false;
    }
    Q_UNREACHABLE();
}

SettingsFormField* SettingsFormField::create(const SettingsFieldDescriptor& descriptor,
                                             SettingsRuntimeSession& session,
                                             fields::Options options) {
    if (!supports(descriptor))
        return nullptr;
    return new SettingsFormField(descriptor, session, options);
}

SettingsFormField::SettingsFormField(const SettingsFieldDescriptor& descriptor,
                                     SettingsRuntimeSession& session,
                                     const fields::Options& options)
    : m_impl(std::make_unique<Impl>(*this, descriptor, session, options)) {
    viewWidget()->installEventFilter(this);
}

SettingsFormField::~SettingsFormField() = default;

const SettingsFieldDescriptor& SettingsFormField::descriptor() const {
    return m_impl->descriptor;
}

QWidget* SettingsFormField::viewWidget() const {
    return m_impl->field->viewWidget();
}

QWidget* SettingsFormField::editor() const {
    return m_impl->editor;
}

QWidget* SettingsFormField::focusTarget() const {
    return m_impl->field->focusWidget();
}

fields::FormField* SettingsFormField::controller() const {
    return m_impl->field;
}

void SettingsFormField::sync(const SettingsFieldState* state) {
    m_impl->sync(state);
}

void SettingsFormField::retranslateUi() {
    m_impl->retranslateUi();
}

bool SettingsFormField::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::LanguageChange && m_impl && watched == viewWidget())
        retranslateUi();
    return QObject::eventFilter(watched, event);
}

} // namespace snow_shot::presentation::settings
