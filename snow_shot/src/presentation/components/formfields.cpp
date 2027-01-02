#include "snow_shot/presentation/components/formfields.h"

#include "snow_shot/presentation/components/settingspageutils.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "widgets/radio.h"

#include <QAbstractButton>
#include <QAbstractSpinBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QGridLayout>
#include <QLabel>
#include <QKeyEvent>
#include <QLineEdit>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QStringDecoder>
#include <QTextBoundaryFinder>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace snow_shot::presentation::components::form_fields {
namespace {
using namespace adqt::widgets;

QString choiceText(const Choice& choice) {
    return choice.label.isValid() ? choice.label.translated() : choice.text;
}

// AdSelect normalizes text values with trimmed(). Keep its binary key private
// to the widget so storage, settings, and form observers all see the same QString.
QVariant editorKey(const QVariant& value, SelectKey key) {
    if (key != SelectKey::ExactString || !value.isValid())
        return value;
    const auto text = value.toString();
    return text.isEmpty() ? QByteArrayLiteral("") : text.toUtf8();
}

QVariant fieldKey(const QVariant& value, SelectKey key) {
    if (key != SelectKey::ExactString || !value.isValid())
        return value;
    QStringDecoder decode(QStringDecoder::Utf8, QStringDecoder::Flag::ConvertInitialBom);
    const QString text = decode(value.toByteArray());
    return text;
}

QVector<AdSelect::Option> nativeChoices(const QVector<Choice>& choices, SelectKey key) {
    QVector<AdSelect::Option> result;
    result.reserve(choices.size());
    for (const auto& choice : choices) {
        result.append({editorKey(choice.value, key), choiceText(choice), !choice.enabled});
    }
    return result;
}

bool sameChoices(const QVector<AdSelect::Option>& first, const QVector<AdSelect::Option>& second) {
    if (first.size() != second.size()) {
        return false;
    }
    for (int index = 0; index < first.size(); ++index) {
        const auto& left = first.at(index);
        const auto& right = second.at(index);
        // Native options include synthetic model-role metadata which Choice does not own.
        if (left.value != right.value || left.label != right.label ||
            left.disabled != right.disabled || left.group != right.group) {
            return false;
        }
    }
    return true;
}

void configureLineEdit(AdLineEdit* editor, const Options& options) {
    editor->setControlSize(AdLineEdit::ControlSize::Medium);
    editor->setVariant(AdLineEdit::Variant::Outlined);
    editor->setAllowClear(options.allowClear);
    editor->setReadOnly(options.readOnly);
    editor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

auto commitOnFinish(FormField* field, CommitPolicy policy) {
    return [field = QPointer<FormField>(field), policy] {
        if (field != nullptr && policy == CommitPolicy::OnFinish) {
            field->notifyCommitted();
        }
    };
}

template <typename Editor>
Handle<Editor> makeLineField(Editor* editor, const Metadata& metadata, const Options& options) {
    configureLineEdit(editor, options);
    auto* field =
        new FormField(metadata, options,
                      {editor,
                       editor,
                       [editor] { return QVariant(editor->text()); },
                       [editor](const QVariant& value) { editor->setText(value.toString()); },
                       {}},
                      false);
    QObject::connect(editor, &QLineEdit::textChanged, field, [field] { field->notifyEdited(); });
    const auto finish = commitOnFinish(field, options.commitPolicy);
    QObject::connect(editor, &QLineEdit::editingFinished, field, finish);
    QObject::connect(editor, &AdLineEdit::cleared, field, finish);
    return {field, editor};
}

template <typename Editor>
Handle<Editor> makePathField(Editor* editor, const Metadata& metadata, const Options& options) {
    editor->setControlSize(AdLineEdit::ControlSize::Medium);
    editor->setVariant(AdLineEdit::Variant::Outlined);
    editor->setAllowClear(options.allowClear);
    editor->setReadOnly(options.readOnly);
    editor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* field =
        new FormField(metadata, options,
                      {editor,
                       editor->lineEdit(),
                       [editor] { return QVariant(editor->text()); },
                       [editor](const QVariant& value) { editor->setText(value.toString()); },
                       {}},
                      true);
    QObject::connect(editor, &DirectoryPathInput::textChanged, field,
                     [field] { field->notifyEdited(); });
    const auto finish = commitOnFinish(field, options.commitPolicy);
    QObject::connect(editor, &DirectoryPathInput::editingFinished, field, finish);
    QObject::connect(editor, &DirectoryPathInput::cleared, field, finish);
    return {field, editor};
}

QWidget* compactHost(QWidget* editor, Presentation presentation) {
    auto* host = new QWidget;
    host->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* layout = new QHBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    if (presentation == Presentation::SettingsRow) {
        layout->addStretch();
        layout->addWidget(editor, 0, Qt::AlignRight | Qt::AlignVCenter);
    } else {
        layout->addWidget(editor, 0, Qt::AlignLeft | Qt::AlignVCenter);
        layout->addStretch();
    }
    host->setFocusProxy(editor);
    return host;
}
} // namespace

struct FormField::Impl {
    Metadata metadata;
    Options options;
    CustomBinding binding;
    QPointer<QWidget> view;
    QPointer<QWidget> control;
    QPointer<QWidget> focus;
    QPointer<adqt::widgets::AdFormItem> item;
    QPointer<QLabel> title;
    QPointer<QLabel> description;
    QPointer<QLabel> feedback;
    QPointer<QWidget> additional;
    QVector<Choice> choices;
    std::function<void(const QVector<Choice>&)> choiceUpdater;
    bool managesChoices = false;
    bool bridgeControlChanges = true;
    bool awaitingOwner = false;
    bool clearingDescriptionOverride = false;
    bool synchronizing = false;
    bool pendingCommit = false;
    int reservedFeedbackHeight = 0;
    int unreservedItemMinimumHeight = 0;
    QStringList errors;
    QStringList warnings;
    QString descriptionOverride;
    QString feedbackAction;
    bool descriptionError = false;

    void refreshDescriptionLabel(const QString& text,
                                 const styles::ThemeColorScheme& scheme) const {
        QPalette palette = description->palette();
        palette.setColor(QPalette::WindowText, descriptionError ? scheme.map.colorErrorText
                                                                : scheme.map.colorTextSecondary);
        palette.setColor(QPalette::Link, scheme.map.colorLink);
        palette.setColor(QPalette::LinkVisited, scheme.map.colorLink);
        description->setPalette(palette);

        const bool hasAction = metadata.descriptionAction.isValid();
        const bool hasDanger = metadata.dangerAfterFirstSentence && descriptionOverride.isEmpty();
        if (!hasAction && !hasDanger) {
            description->setTextFormat(Qt::PlainText);
            description->setText(text);
            return;
        }
        QString html = text.toHtmlEscaped();
        if (hasDanger) {
            QTextBoundaryFinder sentences(QTextBoundaryFinder::Sentence, text);
            const auto start = sentences.toNextBoundary();
            if (start > 0 && start < text.size()) {
                html = QStringLiteral("%1<span style=\"color: %2\">%3</span>")
                           .arg(text.left(start).toHtmlEscaped(), scheme.map.colorError.name(),
                                text.mid(start).toHtmlEscaped());
            }
        }
        html.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
        if (hasAction) {
            html += QStringLiteral(" <a href=\"description-action\">%1</a>")
                        .arg(metadata.descriptionAction.translated().toHtmlEscaped());
        }
        description->setTextFormat(Qt::RichText);
        description->setText(html);
    }

    [[nodiscard]] QString descriptionText() const {
        return !descriptionOverride.isEmpty() ? descriptionOverride
                                              : metadata.description.translated();
    }

    void refreshAccessibility() const {
        QStringList descriptions;
        if (metadata.description.isValid() || !descriptionOverride.isEmpty()) {
            descriptions.append(descriptionText());
        }
        if (item->required()) {
            // refresh() owns the translated required marker and its accompanying messages.
            item->refresh();
            descriptions.append(control->accessibleDescription());
        } else {
            if (!item->helpText().isEmpty()) {
                descriptions.append(item->helpText());
            }
            descriptions.append(item->errorMessages());
            descriptions.append(item->warningMessages());
            if (!item->extraText().isEmpty()) {
                descriptions.append(item->extraText());
            }
        }
        control->setAccessibleDescription(descriptions.join(QLatin1Char(' ')).trimmed());
        if (focus && focus != control) {
            focus->setAccessibleDescription(control->accessibleDescription());
        }
    }

    void restoreFeedbackSpace() const {
        if (additional && reservedFeedbackHeight > 0) {
            if (item && item->layout()) {
                auto margins = item->layout()->contentsMargins();
                margins.setBottom(0);
                item->layout()->setContentsMargins(margins);
            }
            additional->setMinimumHeight(reservedFeedbackHeight);
            additional->show();
            if (item && item->layout()) {
                // Native feedback refreshes can temporarily hide/reset the additional host.
                // Anchor its reserved space outside that refresh transaction.
                item->setMinimumHeight(
                    std::max(unreservedItemMinimumHeight, item->layout()->minimumSize().height()));
            }
        }
    }
};

FormField::FormField(const Metadata& metadata, const Options& options, CustomBinding binding,
                     bool bridgeControlChanges)
    : m_impl(std::make_unique<Impl>()) {
    Q_ASSERT(binding.control != nullptr);
    auto& state = *m_impl;
    state.metadata = metadata;
    state.options = options;
    state.binding = std::move(binding);
    state.bridgeControlChanges = bridgeControlChanges;
    state.control = state.binding.control;
    state.focus = state.binding.focusWidget ? state.binding.focusWidget : state.control.data();
    state.control->setObjectName(metadata.id);
    QWidget* itemOwner = options.form ? static_cast<QWidget*>(options.form) : options.parent;
    if (options.presentation == Presentation::SettingsRow) {
        state.view = new QWidget(options.parent);
        itemOwner = state.view;
    }
    // AdFormItem refreshes show its contents. Keep standalone fields under a hidden owner
    // throughout initialization so those refreshes cannot show a temporary top-level window.
    std::unique_ptr<QWidget> stagingOwner;
    if (!itemOwner) {
        stagingOwner = std::make_unique<QWidget>();
        itemOwner = stagingOwner.get();
    }
    state.item = new AdFormItem(itemOwner);
    state.item->setObjectName(QStringLiteral("form-field-%1").arg(metadata.id));
    state.item->setFieldKey(metadata.id);
    // Settings sections own row spacing. Inherit their inline form layout so the item
    // does not also reserve a vertical form's trailing margin below the control.
    state.item->setItemLayout(options.presentation == Presentation::SettingsRow
                                  ? AdFormItem::ItemLayout::Inherit
                                  : AdFormItem::ItemLayout::Vertical);
    state.item->setRequired(options.required);
    state.item->setHasFeedback(options.hasFeedback);
    state.item->setValidateOnChange(false);
    if (state.binding.readValue) {
        state.item->setValueReader(
            [reader = state.binding.readValue](QWidget*) { return reader(); });
    }
    if (state.binding.writeValue) {
        state.item->setValueWriter(
            [this, writer = state.binding.writeValue](QWidget*, const QVariant& value) {
                m_impl->pendingCommit = false;
                synchronize([writer, value] { writer(value); });
            });
    }
    state.item->setControlWidget(state.control);
    if (options.presentation == Presentation::SettingsRow) {
        auto* row = state.view.data();
        row->setObjectName(QStringLiteral("settings-item-%1").arg(metadata.id));
        row->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        auto* layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(24);
        auto* copy = new QWidget(row);
        auto* copyLayout = new QVBoxLayout(copy);
        copyLayout->setContentsMargins(0, 0, 0, 0);
        copyLayout->setSpacing(4);
        state.title = new QLabel(copy);
        state.description = new QLabel(copy);
        state.description->setObjectName(QStringLiteral("formFieldDescription"));
        state.description->setOpenExternalLinks(false);
        state.description->installEventFilter(this);
        connect(state.description, &QLabel::linkActivated, this,
                [this] { emit descriptionActionRequested(); });
        state.title->setWordWrap(true);
        state.description->setWordWrap(true);
        copyLayout->addWidget(state.title);
        copyLayout->addWidget(state.description);
        layout->addWidget(copy, 1, Qt::AlignVCenter);
        auto* form = new AdForm(row);
        configureForm(form);
        form->setFormLayout(AdForm::FormLayout::Inline);
        const int width = std::max(1, options.controlWidth);
        form->setFixedWidth(width);
        state.item->setFixedWidth(width);
        form->addItem(state.item);
        layout->addWidget(form, 0, Qt::AlignVCenter);
        state.view = row;
    } else {
        state.view = state.item;
        if (options.form) {
            options.form->addItem(state.item);
        }
    }
    setParent(state.view);
    connect(state.view, &QObject::destroyed, this, [this] {
        auto& current = *m_impl;
        current.synchronizing = true;
        current.pendingCommit = false;
        if (!current.control) {
            return;
        }
        // Close owned popups before QWidget starts deleting the field's children.
        auto selectors = current.control->findChildren<AdSelect*>();
        if (auto* selector = qobject_cast<AdSelect*>(current.control)) {
            selectors.prepend(selector);
        }
        for (auto* selector : selectors) {
            selector->hidePopup();
        }
        auto colorPickers = current.control->findChildren<AdColorPicker*>();
        if (auto* picker = qobject_cast<AdColorPicker*>(current.control)) {
            colorPickers.prepend(picker);
        }
        for (auto* picker : colorPickers) {
            picker->setPopupVisible(false);
        }
    });
    state.view->setFocusProxy(state.focus);
    state.feedback = state.item->findChild<QLabel*>(QStringLiteral("ad-form-item-explain"));
    if (state.feedback) {
        state.feedback->installEventFilter(this);
    }
    connect(state.item, &AdFormItem::helpActionRequested, this,
            &FormField::feedbackActionRequested);
    state.additional = state.item->findChild<QWidget*>(QStringLiteral("ad-form-item-additional"));
    state.view->installEventFilter(this);
    if (state.view != state.item) {
        state.item->installEventFilter(this);
    }
    if (state.focus) {
        state.focus->installEventFilter(this);
    }
    connect(&styles::ThemeManager::instance(), &styles::ThemeManager::themeChanged, this,
            &FormField::applyTheme);
    retranslateUi();
    applyTheme(styles::ThemeManager::instance().themeColorScheme());
    if (stagingOwner) {
        state.awaitingOwner = true;
        state.item->setItemHidden(true);
        state.item->setParent(nullptr);
    }
}

FormField::~FormField() = default;

QWidget* FormField::viewWidget() const {
    return m_impl->view;
}
QWidget* FormField::controlWidget() const {
    return m_impl->control;
}
QWidget* FormField::focusWidget() const {
    QWidget* result = m_impl->focus;
    while (result && result->focusProxy() && result->focusProxy() != result) {
        result = result->focusProxy();
    }
    return result;
}
adqt::widgets::AdFormItem* FormField::item() const {
    return m_impl->item;
}
QVariant FormField::value() const {
    const auto reader = m_impl->binding.readValue;
    return reader ? reader() : (m_impl->item ? m_impl->item->value() : QVariant());
}
const Metadata& FormField::metadata() const {
    return m_impl->metadata;
}
bool FormField::isSynchronizing() const {
    return m_impl->synchronizing;
}

void FormField::synchronize(const std::function<void()>& update) {
    const QPointer<FormField> guard(this);
    const bool previous = m_impl->synchronizing;
    m_impl->synchronizing = true;
    const auto restore = qScopeGuard([guard, previous] {
        if (guard != nullptr) {
            guard->m_impl->synchronizing = previous;
        }
    });
    const auto callback = update;
    if (callback) {
        callback();
    }
    if (guard != nullptr) {
        m_impl->restoreFeedbackSpace();
    }
}

void FormField::syncValue(const QVariant& next) {
    const auto writer = m_impl->binding.writeValue;
    m_impl->pendingCommit = false;
    synchronize([writer, next] {
        if (writer) {
            writer(next);
        }
    });
}

void FormField::setMetadata(const Metadata& metadata) {
    m_impl->metadata = metadata;
    retranslateUi();
}

void FormField::setDescriptionOverride(const QString& description, bool error) {
    m_impl->clearingDescriptionOverride =
        !m_impl->descriptionOverride.isEmpty() && description.isEmpty();
    m_impl->descriptionOverride = description;
    m_impl->descriptionError = error;
    retranslateUi();
}

void FormField::setChoices(const QVector<Choice>& choices) {
    m_impl->choices = choices;
    m_impl->managesChoices = true;
    const auto updater = m_impl->choiceUpdater;
    synchronize([updater, choices] {
        if (updater) {
            updater(choices);
        }
    });
}

void FormField::setChoiceUpdater(std::function<void(const QVector<Choice>&)> updater) {
    m_impl->choiceUpdater = std::move(updater);
}

void FormField::setFeedback(const QStringList& errors, const QStringList& warnings, bool busy,
                            const QString& action) {
    auto& state = *m_impl;
    state.errors = errors;
    state.warnings = warnings;
    state.feedbackAction = action;
    state.item->setHelpAction(
        action, action.isEmpty()
                    ? QColor()
                    : styles::ThemeManager::instance().themeColorScheme().map.colorLink);
    state.item->setErrorMessages(errors);
    state.item->setWarningMessages(warnings);
    state.item->setValidateStatus(!errors.isEmpty()     ? AdFormItem::ValidateStatus::Error
                                  : !warnings.isEmpty() ? AdFormItem::ValidateStatus::Warning
                                  : busy                ? AdFormItem::ValidateStatus::Validating
                                                        : AdFormItem::ValidateStatus::None);
    state.refreshAccessibility();
    state.restoreFeedbackSpace();
}

void FormField::setFieldEnabled(bool enabled) {
    m_impl->view->setEnabled(enabled);
}
void FormField::setFieldVisible(bool visible) {
    m_impl->awaitingOwner = false;
    m_impl->view->setVisible(visible);
    if (m_impl->view == m_impl->item) {
        m_impl->item->setItemHidden(!visible);
    }
}
QLabel* FormField::feedbackLabel() const {
    return m_impl->feedback;
}
void FormField::reserveFeedbackHeight(int pixels) {
    auto& state = *m_impl;
    const int previous = state.reservedFeedbackHeight;
    state.reservedFeedbackHeight = std::max(0, pixels);
    if (previous == 0 && state.reservedFeedbackHeight > 0) {
        state.unreservedItemMinimumHeight = state.item->minimumHeight();
    } else if (previous > 0 && state.reservedFeedbackHeight == 0) {
        state.item->setMinimumHeight(state.unreservedItemMinimumHeight);
    }
    m_impl->item->refresh();
    m_impl->restoreFeedbackSpace();
}

void FormField::retranslateUi() {
    synchronize([this, guard = QPointer<FormField>(this)] {
        auto& state = *m_impl;
        const auto& copy = state.metadata;
        if (copy.label.isValid()) {
            const QString label = copy.label.translated();
            if (state.title) {
                state.title->setText(label);
            } else {
                state.item->setLabel(label);
            }
            state.control->setAccessibleName(label);
            if (state.focus && state.focus != state.control) {
                state.focus->setAccessibleName(label);
            }
        }
        if (copy.description.isValid() || copy.descriptionAction.isValid() ||
            !state.descriptionOverride.isEmpty() || state.clearingDescriptionOverride) {
            const QString description = state.descriptionText();
            if (state.description) {
                const bool hasAction = copy.descriptionAction.isValid();
                state.description->setTextInteractionFlags(
                    hasAction ? Qt::LinksAccessibleByMouse | Qt::LinksAccessibleByKeyboard
                              : Qt::NoTextInteraction);
                state.description->setFocusPolicy(hasAction ? Qt::StrongFocus : Qt::NoFocus);
                state.refreshDescriptionLabel(description,
                                              styles::ThemeManager::instance().themeColorScheme());
                state.description->setVisible(!description.isEmpty() || hasAction);
            }
            state.item->setTooltipText(description);
            state.control->setToolTip(description);
            if (state.focus && state.focus != state.control) {
                state.focus->setToolTip(description);
            }
            state.refreshAccessibility();
            state.clearingDescriptionOverride = false;
        } else if (state.description) {
            state.description->hide();
        }
        if (copy.placeholder.isValid()) {
            const QString placeholder = copy.placeholder.translated();
            if (auto* lineEditor = qobject_cast<AdLineEdit*>(state.control)) {
                lineEditor->setPlaceholderText(placeholder);
            } else if (auto* textEditor = qobject_cast<AdTextEdit*>(state.control)) {
                textEditor->setPlaceholderText(placeholder);
            } else if (auto* numberEditor = qobject_cast<AdInputNumber*>(state.control)) {
                numberEditor->setPlaceholderText(placeholder);
            } else if (auto* selectEditor = qobject_cast<AdSelect*>(state.control)) {
                selectEditor->setPlaceholder(placeholder);
            } else if (auto* pathEditor = qobject_cast<DirectoryPathInput*>(state.control)) {
                pathEditor->setPlaceholderText(placeholder);
            }
        }
        if (copy.suffix.isValid()) {
            const QString suffix = copy.suffix.translated();
            state.control->setProperty("formFieldSuffix", suffix);
            if (auto* editor = qobject_cast<AdInputNumber*>(state.control)) {
                editor->setSuffixText(suffix);
            }
        }
        const auto updater = state.choiceUpdater;
        const auto choices = state.choices;
        const auto retranslate = state.binding.retranslate;
        if (state.managesChoices && updater) {
            updater(choices);
        }
        if (guard != nullptr && retranslate) {
            retranslate();
        }
    });
}

void FormField::applyTheme(const styles::ThemeColorScheme& scheme) {
    if (m_impl->title && m_impl->description) {
        components::applySettingItemTheme(m_impl->title, m_impl->description, scheme);
        m_impl->refreshDescriptionLabel(m_impl->descriptionText(), scheme);
        if (auto* layout = qobject_cast<QHBoxLayout*>(m_impl->view->layout())) {
            layout->setSpacing(scheme.metricAlias.marginLG);
        }
        if (auto* copy = m_impl->title->parentWidget(); copy && copy->layout()) {
            copy->layout()->setSpacing(scheme.metricAlias.marginXXS);
        }
    }
    if (!m_impl->feedbackAction.isEmpty()) {
        m_impl->item->setHelpAction(m_impl->feedbackAction, scheme.map.colorLink);
    }
    m_impl->item->refresh();
    if (m_impl->metadata.description.isValid() || !m_impl->descriptionOverride.isEmpty() ||
        m_impl->item->required()) {
        m_impl->refreshAccessibility();
    }
    m_impl->restoreFeedbackSpace();
}

void FormField::notifyEdited() {
    const QPointer<FormField> guard(this);
    auto& state = *m_impl;
    if (state.synchronizing) {
        return;
    }
    if (state.bridgeControlChanges) {
        const QVariant draft = value();
        if (guard == nullptr) {
            return;
        }
        synchronize([this, draft] { m_impl->item->setValue(draft); });
    }
    if (guard == nullptr) {
        return;
    }
    state.pendingCommit = true;
    const QVariant next = value();
    if (guard == nullptr) {
        return;
    }
    emit valueEdited(next);
    if (guard == nullptr) {
        return;
    }
    if (state.options.commitPolicy == CommitPolicy::Immediate) {
        state.pendingCommit = false;
        emit valueCommitted(next);
    }
}

void FormField::notifyCommitted() {
    const QPointer<FormField> guard(this);
    auto& state = *m_impl;
    if (!state.synchronizing && state.pendingCommit &&
        state.options.commitPolicy != CommitPolicy::Immediate) {
        state.pendingCommit = false;
        const QVariant next = value();
        if (guard != nullptr) {
            emit valueCommitted(next);
        }
    }
}

bool FormField::eventFilter(QObject* watched, QEvent* event) {
    const QPointer<FormField> guard(this);
    const bool descriptionAction =
        watched == m_impl->description && m_impl->metadata.descriptionAction.isValid();
    const bool feedbackAction = watched == m_impl->feedback && !m_impl->feedbackAction.isEmpty();
    if ((descriptionAction || feedbackAction) && event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if ((key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) &&
            (key->modifiers() == Qt::NoModifier || key->modifiers() == Qt::KeypadModifier)) {
            event->accept();
            if (descriptionAction) {
                emit descriptionActionRequested();
            } else {
                emit feedbackActionRequested();
            }
            return true;
        }
    }
    if (m_impl->awaitingOwner && watched == m_impl->item &&
        ((event->type() == QEvent::ParentChange && m_impl->item->parentWidget()) ||
         event->type() == QEvent::Show)) {
        m_impl->awaitingOwner = false;
        m_impl->item->setItemHidden(false);
        if (guard == nullptr) {
            return true;
        }
    }
    if (event->type() == QEvent::LanguageChange && watched == m_impl->view) {
        retranslateUi();
    } else if (event->type() == QEvent::LayoutRequest && watched == m_impl->item) {
        m_impl->restoreFeedbackSpace();
    } else if (event->type() == QEvent::FocusOut && watched == m_impl->focus &&
               m_impl->options.commitPolicy == CommitPolicy::OnFinish &&
               qobject_cast<AdTextEdit*>(m_impl->control)) {
        notifyCommitted();
    }
    return guard == nullptr || QObject::eventFilter(watched, event);
}

QString unregisterActionText() {
    return QObject::tr("Unbind");
}

QString unregisterFailureText() {
    return QObject::tr("Could not remove this binding");
}

void configureForm(AdForm* form) {
    if (!form) {
        return;
    }
    form->setFormLayout(AdForm::FormLayout::Vertical);
    form->setLabelAlign(AdForm::LabelAlign::Left);
    form->setLabelWrap(true);
    form->setRequiredMark(AdForm::RequiredMark::Hidden);
    form->setColon(false);
    form->setControlSize(AdForm::ControlSize::Medium);
    form->setVariant(AdForm::Variant::Outlined);
}

void configureTwoColumnGrid(QGridLayout* grid) {
    if (!grid) {
        return;
    }
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(
        styles::ThemeManager::instance().themeColorScheme().metricAlias.marginLG);
    grid->setVerticalSpacing(0);
    grid->setColumnStretch(0, 1);
    grid->setColumnStretch(1, 1);
}

Handle<AdLineEdit> text(const Metadata& metadata, const Options& options) {
    return makeLineField(new AdLineEdit, metadata, options);
}
Handle<AdPasswordEdit> password(const Metadata& metadata, const Options& options) {
    return makeLineField(new AdPasswordEdit, metadata, options);
}
Handle<AdTextEdit> textArea(const Metadata& metadata, const Options& options) {
    auto* editor = new AdTextEdit;
    editor->setControlSize(AdTextEdit::ControlSize::Medium);
    editor->setVariant(AdTextEdit::Variant::Outlined);
    editor->setAllowClear(options.allowClear);
    editor->setReadOnly(options.readOnly);
    editor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* field =
        new FormField(metadata, options,
                      {editor,
                       editor,
                       [editor] { return QVariant(editor->plainText()); },
                       [editor](const QVariant& value) { editor->setPlainText(value.toString()); },
                       {}},
                      false);
    QObject::connect(editor, &AdTextEdit::plainTextChanged, field,
                     [field] { field->notifyEdited(); });
    return {field, editor};
}

namespace {

enum class SelectField { Single, ComboBox, Multiple };

Handle<AdSelect> makeSelectField(SelectField kind, const Metadata& metadata,
                                 const QVector<Choice>& choices, const Options& options,
                                 SelectKey key = SelectKey::Standard) {
    auto* editor = new AdSelect;
    if (kind == SelectField::Multiple) {
        editor->setMode(AdSelect::Mode::Multiple);
        editor->setResponsiveMaxTagCount(true);
    }
    if (kind == SelectField::ComboBox) {
        editor->setSearchEnabled(options.editable);
        if (options.readOnly) {
            editor->lineEdit()->setReadOnly(true);
        }
    } else {
        editor->setSearchEnabled(options.searchEnabled);
        editor->setSearchFilterFields({QStringLiteral("label")});
    }
    editor->setAllowClear(options.allowClear);
    editor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    if (options.popupInModal) {
        editor->setPopupLayerMode(AdSelect::PopupLayerMode::QtTool);
    }
    auto* field = new FormField(metadata, options,
                                {editor,
                                 editor,
                                 [editor, key] {
                                     return editor->mode() == AdSelect::Mode::Single
                                                ? fieldKey(editor->currentValue(), key)
                                                : QVariant(editor->currentValues());
                                 },
                                 [editor, key](const QVariant& value) {
                                     if (editor->mode() == AdSelect::Mode::Single) {
                                         editor->setCurrentValue(editorKey(value, key));
                                     } else {
                                         editor->setCurrentValues(value.toList());
                                     }
                                 },
                                 {}},
                                false);
    field->setChoiceUpdater([editor, key](const QVector<Choice>& next) {
        const auto nativeOptions = nativeChoices(next, key);
        if (sameChoices(editor->options(), nativeOptions)) {
            return;
        }
        const QVariantList values = editor->currentValues();
        editor->setOptions(nativeOptions);
        editor->setCurrentValues(values);
    });
    if (!choices.isEmpty()) {
        field->setChoices(choices);
    }
    const auto finish = commitOnFinish(field, options.commitPolicy);
    const auto typing =
        kind == SelectField::ComboBox && options.editable ? std::make_shared<bool>(false) : nullptr;
    QObject::connect(editor, &AdSelect::currentValueChanged, field,
                     [field, editor, typing, finish] {
                         if (editor->mode() == AdSelect::Mode::Single) {
                             field->notifyEdited();
                             if (!typing || !*typing) {
                                 finish();
                             }
                         }
                     });
    QObject::connect(editor, &AdSelect::currentValuesChanged, field, [field, editor, finish] {
        if (editor->mode() != AdSelect::Mode::Single) {
            field->notifyEdited();
            finish();
        }
    });
    if (typing) {
        QObject::connect(editor->lineEdit(), &QLineEdit::textEdited, field,
                         [editor, typing](const QString& value) {
                             const QScopedValueRollback<bool> guard(*typing, true);
                             editor->setCurrentValue(value);
                         });
        QObject::connect(editor->lineEdit(), &QLineEdit::editingFinished, field, finish);
    }
    return {field, editor};
}

} // namespace

Handle<AdSelect> select(const Metadata& metadata, const QVector<Choice>& choices,
                        const Options& options, SelectKey key) {
    return makeSelectField(SelectField::Single, metadata, choices, options, key);
}

Handle<AdSegmented> segmented(const Metadata& metadata, const QVector<Choice>& choices,
                              const Options& options) {
    auto* editor = new AdSegmented;
    editor->setDistribution(AdSegmented::Distribution::Fill);
    auto* field =
        new FormField(metadata, options,
                      {editor,
                       editor,
                       [editor] { return editor->currentValue(); },
                       [editor](const QVariant& value) { editor->setCurrentValue(value); },
                       {}},
                      false);
    field->setChoiceUpdater([editor](const QVector<Choice>& next) {
        QList<AdSegmented::Option> segments;
        segments.reserve(next.size());
        for (const auto& choice : next) {
            segments.append(
                {.value = choice.value, .label = choiceText(choice), .enabled = choice.enabled});
        }
        editor->setOptions(segments);
    });
    if (!choices.isEmpty())
        field->setChoices(choices);
    QObject::connect(editor, &AdSegmented::currentValueChanged, field,
                     [field, finish = commitOnFinish(field, options.commitPolicy)] {
                         field->notifyEdited();
                         finish();
                     });
    return {field, editor};
}

Handle<AdSelect> comboBox(const Metadata& metadata, const QVector<Choice>& choices,
                          const Options& options) {
    return makeSelectField(SelectField::ComboBox, metadata, choices, options);
}

Handle<AdSelect> multiSelect(const Metadata& metadata, const QVector<Choice>& choices,
                             const Options& options) {
    return makeSelectField(SelectField::Multiple, metadata, choices, options);
}

Handle<AdSwitch> switchField(const Metadata& metadata, const Options& options) {
    auto* editor = new AdSwitch;
    editor->setObjectName(metadata.id);
    editor->setControlSize(AdSwitch::ControlSize::Medium);
    auto* host = compactHost(editor, options.presentation);
    auto* field =
        new FormField(metadata, options,
                      {host,
                       editor,
                       [editor] { return QVariant(editor->isChecked()); },
                       [editor](const QVariant& value) { editor->setChecked(value.toBool()); },
                       {}},
                      true);
    QObject::connect(editor, &QAbstractButton::toggled, field,
                     [field, finish = commitOnFinish(field, options.commitPolicy)] {
                         field->notifyEdited();
                         finish();
                     });
    return {field, editor};
}

Handle<AdInputNumber> number(const Metadata& metadata, const NumberOptions& numberOptions,
                             const Options& options) {
    auto* editor = new AdInputNumber;
    editor->setControlSize(AdInputNumber::ControlSize::Medium);
    editor->setVariant(AdInputNumber::Variant::Outlined);
    editor->setStepButtonLayout(AdInputNumber::StepButtonLayout::Compact);
    editor->setRange(numberOptions.minimum, numberOptions.maximum);
    editor->setSingleStep(numberOptions.step);
    editor->setDecimals(numberOptions.decimals);
    editor->setWheelStepEnabled(numberOptions.wheelStepEnabled);
    editor->setReadOnly(options.readOnly);
    editor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* field = new FormField(
        metadata, options,
        {editor,
         editor,
         [editor] {
             if (!editor->hasValue()) {
                 return QVariant();
             }
             return editor->valueMode() == AdInputNumber::ValueMode::ExactDecimal
                        ? QVariant(editor->exactValue())
                        : QVariant(editor->value());
         },
         [editor](const QVariant& value) {
             if (!value.isValid() || value.isNull() || value.toString().isEmpty()) {
                 editor->clear();
             } else if (editor->valueMode() == AdInputNumber::ValueMode::ExactDecimal) {
                 editor->setExactValue(value.toString());
             } else {
                 editor->setValue(value.toDouble());
             }
         },
         {}},
        false);
    QObject::connect(editor, &AdInputNumber::valueChanged, field, [field, editor] {
        if (editor->valueMode() == AdInputNumber::ValueMode::Number) {
            field->notifyEdited();
        }
    });
    QObject::connect(editor, &AdInputNumber::exactValueChanged, field, [field, editor] {
        if (editor->valueMode() == AdInputNumber::ValueMode::ExactDecimal) {
            field->notifyEdited();
        }
    });
    QObject::connect(editor, &QAbstractSpinBox::editingFinished, field,
                     commitOnFinish(field, options.commitPolicy));
    return {field, editor};
}

Handle<AdSlider> slider(const Metadata& metadata, const NumberOptions& numberOptions,
                        const Options& options) {
    auto* host = new QWidget;
    host->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* layout = new QHBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto* editor = new AdSlider(host);
    editor->setObjectName(metadata.id);
    editor->setRange(numberOptions.minimum, numberOptions.maximum);
    editor->setSingleStep(numberOptions.step);
    editor->setPageStep(std::max(numberOptions.step, 10.0));
    editor->setTooltipEnabled(true);
    editor->setTooltipFormatter([host, decimals = numberOptions.decimals](double value) {
        return QStringLiteral("%1%2").arg(QString::number(value, 'f', std::max(0, decimals)),
                                          host->property("formFieldSuffix").toString());
    });
    auto* label = new QLabel(host);
    label->setObjectName(QStringLiteral("form-field-value"));
    label->setMinimumWidth(42);
    label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    layout->addWidget(editor, 1);
    layout->addWidget(label);
    host->setFocusProxy(editor);
    const auto refreshValue = [editor, label, host, decimals = numberOptions.decimals] {
        label->setText(
            QStringLiteral("%1%2").arg(QString::number(editor->value(), 'f', std::max(0, decimals)),
                                       host->property("formFieldSuffix").toString()));
    };
    auto* field = new FormField(
        metadata, options,
        {host, editor, [editor] { return QVariant(editor->value()); },
         [editor, refreshValue, guard = QPointer<QWidget>(host)](const QVariant& value) {
             editor->setValue(value.toDouble());
             if (guard != nullptr) {
                 refreshValue();
             }
         },
         refreshValue},
        true);
    QObject::connect(editor, &AdSlider::valueChanged, field, [field, refreshValue] {
        refreshValue();
        field->notifyEdited();
    });
    QObject::connect(editor, &AdSlider::editingFinished, field,
                     commitOnFinish(field, options.commitPolicy));
    return {field, editor};
}

Handle<AdColorPicker> color(const Metadata& metadata, const Options& options) {
    auto* editor = new AdColorPicker;
    editor->setPopupPrewarmEnabled(false);
    editor->setSize(AdColorPicker::Size::Middle);
    editor->setModeOptions({AdColorPicker::Mode::Solid});
    editor->setMode(AdColorPicker::Mode::Solid);
    editor->setFormat(AdColorPicker::Format::Hex);
    editor->setAllowClear(options.allowClear);
    editor->setTriggerTextVisible(true);
    if (options.popupInModal) {
        editor->setPopupLayerMode(AdColorPicker::PopupLayerMode::QtTool);
    }
    if (auto* layout = qobject_cast<QHBoxLayout*>(editor->layout());
        layout && layout->count() > 0 && layout->itemAt(0)->widget()) {
        layout->setAlignment(layout->itemAt(0)->widget(),
                             options.presentation == Presentation::SettingsRow
                                 ? Qt::AlignRight | Qt::AlignVCenter
                                 : Qt::AlignLeft | Qt::AlignVCenter);
    }
    editor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    Options colorOptions = options;
    if (colorOptions.commitPolicy == CommitPolicy::Immediate) {
        colorOptions.commitPolicy = CommitPolicy::OnFinish;
    }
    auto* field = new FormField(metadata, colorOptions,
                                {editor,
                                 editor,
                                 [editor] {
                                     return editor->value().isNone()
                                                ? QVariant()
                                                : QVariant::fromValue(editor->value().solidColor);
                                 },
                                 [editor](const QVariant& value) {
                                     if (!value.isValid() || value.isNull()) {
                                         editor->setValue(AdColorValue::none());
                                     } else if (value.canConvert<AdColorValue>()) {
                                         editor->setValue(value.value<AdColorValue>());
                                     } else {
                                         const QColor colorValue = value.canConvert<QColor>()
                                                                       ? value.value<QColor>()
                                                                       : QColor(value.toString());
                                         editor->setValue(AdColorValue::solid(colorValue));
                                     }
                                 },
                                 {}},
                                true);
    QObject::connect(editor, &AdColorPicker::valueChanged, field,
                     [field] { field->notifyEdited(); });
    QObject::connect(editor, &AdColorPicker::editingFinished, field,
                     commitOnFinish(field, colorOptions.commitPolicy));
    return {field, editor};
}

Handle<AdRadioButtonGroup> radio(const Metadata& metadata, const QVector<Choice>& choices,
                                 const Options& options) {
    auto* host = new QWidget;
    host->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* layout = new QVBoxLayout(host);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto* editor = new AdRadioButtonGroup(host);
    editor->setObjectName(metadata.id);
    editor->setControlSize(AdRadio::ControlSize::Medium);
    editor->setManagedLayout(layout);
    auto values = std::make_shared<QVector<QVariant>>();
    const auto read = [editor, values] {
        const int index = editor->checkedId();
        return index >= 0 && index < values->size() ? values->at(index) : QVariant();
    };
    const auto write = [editor, values](const QVariant& value) {
        const auto found = std::find(values->cbegin(), values->cend(), value);
        if (found != values->cend()) {
            editor->setCheckedId(static_cast<int>(std::distance(values->cbegin(), found)));
        } else {
            editor->setCheckedId(-1);
        }
    };
    const auto refreshFocus = [editor, host, values] {
        const auto enabled = [host](QWidget* widget) {
            return widget && widget->isEnabledTo(host);
        };
        QWidget* target = host->focusProxy();
        if (!enabled(target)) {
            target = editor->checkedButton();
        }
        if (!enabled(target)) {
            target = nullptr;
            for (int index = 0; index < values->size(); ++index) {
                if (auto* button = editor->button(index); enabled(button)) {
                    target = button;
                    break;
                }
            }
        }
        host->setFocusProxy(target);
    };
    auto* field = new FormField(metadata, options, {host, host, read, write, {}}, true);
    field->setChoiceUpdater([editor, host, layout, values, read, write, refreshFocus,
                             guard = QPointer<QWidget>(host),
                             presentation = options.presentation](const QVector<Choice>& next) {
        bool sameValues = values->size() == next.size();
        for (int index = 0; sameValues && index < next.size(); ++index) {
            sameValues = values->at(index) == next.at(index).value;
        }
        if (sameValues) {
            for (int index = 0; index < next.size(); ++index) {
                if (QPointer<QAbstractButton> button = editor->button(index)) {
                    button->setText(choiceText(next.at(index)));
                    if (guard == nullptr) {
                        return;
                    }
                    if (button == nullptr) {
                        continue;
                    }
                    button->setEnabled(next.at(index).enabled);
                    if (guard == nullptr) {
                        return;
                    }
                }
            }
            refreshFocus();
            return;
        }
        const QVariant previous = read();
        while (QLayoutItem* layoutItem = layout->takeAt(0)) {
            QPointer<QWidget> widget = layoutItem->widget();
            delete layoutItem;
            if (auto* button = qobject_cast<QAbstractButton*>(widget)) {
                editor->removeButton(button);
                if (guard == nullptr) {
                    return;
                }
            }
            delete widget.data();
            if (guard == nullptr) {
                return;
            }
        }
        values->clear();
        for (int index = 0; index < next.size(); ++index) {
            const auto& choice = next.at(index);
            QPointer<AdRadio> button = new AdRadio(host);
            button->setText(choiceText(choice));
            button->setEnabled(choice.enabled);
            editor->addButton(button, index);
            if (guard == nullptr) {
                return;
            }
            if (button == nullptr) {
                values->append(choice.value);
                continue;
            }
            layout->addWidget(button, 0,
                              presentation == Presentation::SettingsRow ? Qt::AlignRight
                                                                        : Qt::AlignLeft);
            values->append(choice.value);
        }
        write(previous);
        if (guard != nullptr) {
            refreshFocus();
        }
    });
    if (!choices.isEmpty()) {
        field->setChoices(choices);
    }
    QObject::connect(editor, &AdRadioButtonGroup::checkedIdChanged, field,
                     [field, finish = commitOnFinish(field, options.commitPolicy)] {
                         field->notifyEdited();
                         finish();
                     });
    return {field, editor};
}

Handle<FilePathInput> filePath(const Metadata& metadata, const Options& options) {
    return makePathField(new FilePathInput, metadata, options);
}
Handle<DirectoryPathInput> directoryPath(const Metadata& metadata, const Options& options) {
    return makePathField(new DirectoryPathInput, metadata, options);
}
Handle<QWidget> custom(const Metadata& metadata, CustomBinding binding, const Options& options) {
    QWidget* editor = binding.control;
    return {new FormField(metadata, options, std::move(binding), true), editor};
}

} // namespace snow_shot::presentation::components::form_fields
