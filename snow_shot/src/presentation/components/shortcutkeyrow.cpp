#include "snow_shot/presentation/components/shortcutkeyrow.h"
#include "snow_shot/presentation/components/formfields.h"
#include "widgets/detail/pointer_region.h"
#include "snow_shot/shortcuts/shortcutdisplayservice.h"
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
#include "theme/theme_manager.h"
#include "widgets/alert.h"
#include "widgets/button.h"
#include "widgets/input_line_edit.h"
#include "widgets/modal.h"

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <QAbstractButton>
#include <QCoreApplication>
#include <QEnterEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLocale>
#include <QPalette>
#include <QPointer>
#include <QObject>
#include <QSizePolicy>
#include <QString>
#include <QStringList>
#include <QTextDocumentFragment>
#include <QTimer>
#include <QVBoxLayout>
#include <QWheelEvent>

namespace {
namespace outlined_icons = adqt::icons::antd::outlined;
namespace fields = snow_shot::presentation::components::form_fields;
using snow_shot::presentation::GlobalShortcutFailureReason;
using snow_shot::presentation::ShortcutConflictOwner;
using snow_shot::presentation::ShortcutConflictOwners;
using snow_shot::shortcuts::LocalShortcutCategory;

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

snow_shot::shortcuts::ShortcutPolicy shortcutPolicy(std::optional<LocalShortcutCategory> scope) {
    return !scope || scope == LocalShortcutCategory::WindowsContextMenu
               ? snow_shot::shortcuts::ShortcutPolicy::Native
               : snow_shot::shortcuts::ShortcutPolicy::Application;
}

QString
shortcutValidationMessage(const snow_shot::presentation::GlobalShortcutValidationResult& validation,
                          const snow_shot::shortcuts::ShortcutBinding& attemptedShortcut,
                          std::optional<LocalShortcutCategory> localCategory) {
    const QString displayShortcut = snow_shot::shortcuts::formatShortcutDisplayText(
        attemptedShortcut, shortcutPolicy(localCategory));
    const bool accessKey = localCategory == LocalShortcutCategory::WindowsContextMenu;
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
    if (localCategory == LocalShortcutCategory::General) {
        return displayShortcut.isEmpty()
                   ? QObject::tr(
                         "This key cannot be used as a general action shortcut, try another key")
                   : QObject::tr("%1 cannot be used as a general action shortcut, try another key")
                         .arg(displayShortcut);
    }
    if (localCategory == LocalShortcutCategory::ImageRecognition) {
        return displayShortcut.isEmpty()
                   ? QObject::tr("This key cannot be used as an image recognition shortcut, try "
                                 "another key")
                   : QObject::tr(
                         "%1 cannot be used as an image recognition shortcut, try another key")
                         .arg(displayShortcut);
    }
    if (localCategory == LocalShortcutCategory::Screenshot) {
        return displayShortcut.isEmpty()
                   ? QObject::tr(
                         "This key cannot be used as a screenshot shortcut, try another key")
                   : QObject::tr("%1 cannot be used as a screenshot shortcut, try another key")
                         .arg(displayShortcut);
    }
    if (localCategory == LocalShortcutCategory::Annotation) {
        return displayShortcut.isEmpty()
                   ? QObject::tr(
                         "This key cannot be used as an annotation shortcut, try another key")
                   : QObject::tr("%1 cannot be used as an annotation shortcut, try another key")
                         .arg(displayShortcut);
    }
    if (localCategory == LocalShortcutCategory::PinToScreen) {
        return displayShortcut.isEmpty()
                   ? QObject::tr(
                         "This key cannot be used as a pinned window shortcut, try another key")
                   : QObject::tr("%1 cannot be used as a pinned window shortcut, try another key")
                         .arg(displayShortcut);
    }
    if (localCategory == LocalShortcutCategory::ScreenRecording) {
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

class ShortcutDeleteButton final : public adqt::widgets::AdButton {
  public:
    explicit ShortcutDeleteButton(QWidget* parent) : AdButton(parent) {
        setObjectName(QStringLiteral("shortcutConfigDeleteButton"));
        setButtonStyle(ButtonStyle::Text);
        setShape(Shape::Rounded);
        setCursor(Qt::PointingHandCursor);
        connect(this, &AdButton::accentRoleChanged, this, &ShortcutDeleteButton::syncIcon);
        connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged,
                this, &ShortcutDeleteButton::syncIcon);
        syncIcon();
    }

  protected:
    void enterEvent(QEnterEvent* event) override {
        AdButton::enterEvent(event);
        setAccentRole(AccentRole::Danger);
    }

    void leaveEvent(QEvent* event) override {
        AdButton::leaveEvent(event);
        setAccentRole(AccentRole::Neutral);
    }

  private:
    void syncIcon() {
        adqt::icons::IconColors colors;
        if (accentRole() == AccentRole::Neutral) {
            const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
            colors = adqt::icons::IconColors::primary(theme.colorTextSecondary);
        }
        setIconRef(outlined_icons::IconDelete(colors));
    }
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
            "<p>Global shortcuts work in any app. To use shortcuts only in Snow Shot, "
            "configure %1.</p>");
        const QString title =
            QCoreApplication::translate("SettingsCatalog", "Application shortcuts");
        const QString link = QStringLiteral("<a href=\"application-shortcuts\"><b>%1</b></a>")
                                 .arg(title.toHtmlEscaped());
        const QString html = message.arg(link);
        setText(html);
        setAccessibleName(
            QTextDocumentFragment::fromHtml(html).toPlainText().remove(QLatin1Char('\n')));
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
    explicit ShortcutKeyConfigContent(
        const snow_shot::shortcuts::ShortcutBindingList& currentShortcuts,
        const snow_shot::presentation::styles::ThemeColorScheme& colorScheme, int maxShortcutCount,
        std::function<snow_shot::presentation::GlobalShortcutValidationResult(
            const snow_shot::shortcuts::ShortcutBinding&)>
            shortcutValidator,
        const std::function<QString(const ShortcutConflictOwner&)>& conflictTitle,
        const ShortcutKeyRowConfig::CommitEdit& commitEdit,
        std::optional<LocalShortcutCategory> localCategory, bool allowModifierOnlyShift,
        bool allowModifierOnlyAlt, QWidget* parent = nullptr)
        : QWidget(parent), m_colorScheme(colorScheme),
          m_maxShortcutCount(std::max(1, maxShortcutCount)),
          m_shortcutValidator(std::move(shortcutValidator)), m_conflictTitle(conflictTitle),
          m_commitEdit(commitEdit), m_original(currentShortcuts), m_localCategory(localCategory),
          m_allowModifierOnlyShift(allowModifierOnlyShift),
          m_allowModifierOnlyAlt(allowModifierOnlyAlt) {
        setObjectName(QStringLiteral("shortcutConfigContent"));
        setFocusPolicy(Qt::StrongFocus);

        const auto& metric = m_colorScheme.metricAlias;
        auto* rootLayout = new QVBoxLayout(this);
        rootLayout->setContentsMargins(0, 0, 0, 0);
        rootLayout->setSpacing(metric.margin);

        if (!m_localCategory &&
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

        loadDraft(currentShortcuts);

        connect(&snow_shot::shortcuts::ShortcutDisplayService::instance(),
                &snow_shot::shortcuts::ShortcutDisplayService::displayChanged, this,
                [this]() { refreshRows(); });

        refreshRows();
        applyTheme(m_colorScheme);
    }

    ~ShortcutKeyConfigContent() override {
        stopRecording();
    }

    const snow_shot::shortcuts::ShortcutBindingList& draftShortcuts() const {
        return m_draft;
    }

    void setDraftShortcuts(const snow_shot::shortcuts::ShortcutBindingList& shortcuts) {
        if (m_draft == shortcuts) {
            return;
        }
        stopRecording();
        loadDraft(shortcuts);
        refreshRows();
    }

    bool canAcceptDialog() const {
        return m_recordingIndex < 0 || m_recordingValid;
    }

    [[nodiscard]] bool commitEdit(const ShortcutKeyRowConfig::RemovalValidator& validator) {
        if (!canAcceptDialog()) {
            return false;
        }
        m_saveFailed = false;
        if (validator) {
            m_removalConflict = validator(m_draft);
            if (m_removalConflict) {
                syncValidationFeedback({});
                return false;
            }
        }
        if (m_commitEdit && !m_commitEdit({m_original, m_draft, m_reassignments})) {
            m_saveFailed = true;
            syncValidationFeedback({});
            return false;
        }
        return true;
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
        refreshRows();
    }

    void reassignConflict() {
        if (!canReassign() || !m_shortcutValidator)
            return;
        // One approval covers exactly the owners named in the feedback.
        // The assignments can change while the link has focus.
        const auto rejected = *m_rejectedRecording;
        const auto current = m_shortcutValidator(rejected.shortcut);
        if (!current.supported &&
            current.failureReason == GlobalShortcutFailureReason::AlreadyInUse &&
            current.binding == rejected.validation.binding &&
            current.conflictOwners == rejected.validation.conflictOwners) {
            acceptBinding(current.binding, current.conflictOwners);
        } else {
            applyValidation(rejected.shortcut, current);
        }
        if (!canReassign())
            setFocus(Qt::OtherFocusReason);
        ensureKeyboardGrabbed();
        refreshRows();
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

    bool conflictsWithDraft(const snow_shot::shortcuts::ShortcutBinding& shortcut) const {
        for (qsizetype i = 0; i < m_draft.size(); ++i) {
            if (i != m_recordingIndex &&
                snow_shot::shortcuts::bindingsConflict(m_draft.at(i), shortcut,
                                                       shortcutPolicy(m_localCategory))) {
                return true;
            }
        }
        return false;
    }

    void loadDraft(const snow_shot::shortcuts::ShortcutBindingList& shortcuts) {
        m_reassignments.clear();
        m_draft.clear();
        for (const auto& shortcut : shortcuts) {
            if (m_draft.size() >= m_maxShortcutCount) {
                break;
            }
            if (!shortcut.portableText.isEmpty() && !conflictsWithDraft(shortcut)) {
                m_draft.append(shortcut);
            }
        }
        if (m_draft.isEmpty()) {
            m_recordingIndex = 0;
        }
    }

  protected:
    void hideEvent(QHideEvent* event) override {
        // Closing the modal hides its content before deferred deletion. A hidden
        // recorder must no longer own input intended for the next window.
        releaseInputCapture();
        QWidget::hideEvent(event);
    }

    bool event(QEvent* event) override {
        if (m_recordingIndex >= 0) {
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
        if (m_recordingIndex < 0) {
            QWidget::keyPressEvent(event);
            return;
        }

        if (event->isAutoRepeat()) {
            event->accept();
            return;
        }

        m_altTapPending =
            m_allowModifierOnlyAlt && event->key() == Qt::Key_Alt &&
            (event->modifiers() == Qt::NoModifier || event->modifiers() == Qt::AltModifier);
        if (m_printScreenRecorder == nullptr || !m_printScreenRecorder->handleKeyEvent(*event)) {
            recordKeyEvent(*event);
            refreshRows();
        }
        event->accept();
    }

    void keyReleaseEvent(QKeyEvent* event) override {
        if (m_recordingIndex >= 0) {
            if (m_printScreenRecorder != nullptr) {
                m_printScreenRecorder->handleKeyEvent(*event);
            }
            if (m_allowModifierOnlyAlt && m_altTapPending && event->key() == Qt::Key_Alt &&
                !event->isAutoRepeat()) {
                m_altTapPending = false;
                recordKeyEvent(*event, true);
                refreshRows();
            }
            event->accept();
            return;
        }

        QWidget::keyReleaseEvent(event);
    }

  private:
    struct KeyRow {
        QWidget* widget;
        adqt::widgets::AdButton* key;
        ShortcutDeleteButton* remove;
    };

    void resizeRows(qsizetype count) {
        while (m_rows.size() > count) {
            auto* widget = m_rows.takeLast().widget;
            m_keyListLayout->removeWidget(widget);
            widget->hide();
            widget->deleteLater();
        }
        while (m_rows.size() < count) {
            const auto index = m_rows.size();
            auto* widget = new QWidget(this);
            widget->setObjectName(QStringLiteral("shortcutConfigRow"));
            auto* layout = new QHBoxLayout(widget);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(m_colorScheme.metricAlias.marginSM);
            auto* key = new adqt::widgets::AdButton(widget);
            key->setObjectName(QStringLiteral("shortcutConfigKeyButton"));
            key->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Outline);
            key->setShape(adqt::widgets::AdButton::Shape::Rounded);
            key->setCursor(Qt::PointingHandCursor);
            key->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
            connect(key, &QAbstractButton::clicked, this, [this, index] { startRecording(index); });
            layout->addWidget(key);
            layout->addStretch(1);
            auto* remove = new ShortcutDeleteButton(widget);
            connect(remove, &QAbstractButton::clicked, this,
                    [this, index] { deleteKeyConfig(index); });
            layout->addWidget(remove, 0, Qt::AlignRight);
            m_keyListLayout->addWidget(widget);
            m_rows.append(KeyRow{widget, key, remove});
        }
    }

    void refreshRows() {
#ifdef Q_OS_MACOS
        // A conflict link temporarily releases the keyboard grab while the editor
        // still accepts replacement shortcuts, including the window's Close keys.
        setProperty(snow_shot::presentation::kRecordingShortcutProperty, m_recordingIndex >= 0);
#endif

        const auto& metric = m_colorScheme.metricAlias;
        const int rowHeight = metric.controlHeight;
        const QString recordingError = recordingErrorMessage();

        // A new row enters the draft only after the first valid key.
        const auto rowCount = std::max(m_draft.size(), m_recordingIndex + 1);
        resizeRows(rowCount);
        for (qsizetype index = 0; index < rowCount; ++index) {
            const auto& row = m_rows.at(index);
            const bool isRecording = index == m_recordingIndex;
            auto* keyButton = row.key;
            keyButton->setFixedHeight(rowHeight);
            keyButton->setIconRef(isRecording ? adqt::icons::IconRef()
                                              : outlined_icons::MacCommand());
            row.remove->setAccessibleName(QObject::tr("Delete shortcut"));
            row.remove->setFixedSize(rowHeight, rowHeight);
            row.remove->setVisible(!m_draft.isEmpty());
            if (isRecording) {
                using AccentRole = adqt::widgets::AdButton::AccentRole;
                keyButton->setAccessibleDescription(recordingError);
                // Recording continues after a rejected key, so the busy state
                // must stay on in the invalid state as well; the row still
                // owns the keyboard and waits for the next key press.
                keyButton->setBusy(true);
                if (m_rejectedRecording) {
                    keyButton->setAccentRole(AccentRole::Danger);
                    keyButton->setProperty("shortcutValidationState", QStringLiteral("invalid"));
                    keyButton->setText(
                        m_rejectedRecording->shortcut.portableText.isEmpty()
                            ? QObject::tr("Unsupported key")
                            : snow_shot::shortcuts::formatShortcutDisplayText(
                                  m_rejectedRecording->shortcut, shortcutPolicy(m_localCategory)));
                } else if (m_recordingValid) {
                    keyButton->setAccentRole(AccentRole::Success);
                    keyButton->setProperty("shortcutValidationState", QStringLiteral("valid"));
                    keyButton->setText(snow_shot::shortcuts::formatShortcutDisplayText(
                        m_draft.at(index), shortcutPolicy(m_localCategory)));
                } else {
                    keyButton->setAccentRole(AccentRole::Primary);
                    keyButton->setProperty("shortcutValidationState", QStringLiteral("waiting"));
                    keyButton->setText(m_localCategory == LocalShortcutCategory::WindowsContextMenu
                                           ? QObject::tr("Press a letter or digit")
                                           : QObject::tr("Press a shortcut"));
                }
            } else {
                keyButton->setBusy(false);
                keyButton->setAccessibleDescription({});
                keyButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Neutral);
                keyButton->setProperty("shortcutValidationState", {});
                using Display = snow_shot::shortcuts::ShortcutDisplayService;
                keyButton->setText(Display::instance().text(m_draft.at(index),
                                                            shortcutPolicy(m_localCategory),
                                                            Display::Purpose::Settings));
            }
        }

        const bool canAddMore = rowCount < m_maxShortcutCount;
        m_addButton->setVisible(canAddMore);
        m_addButton->setEnabled(canAddMore && canAcceptDialog());
        if (m_lastReportedDraft != m_draft) {
            m_saveFailed = false;
            m_removalConflict.reset();
            m_lastReportedDraft = m_draft;
            if (draftValueChanged) {
                draftValueChanged();
            }
        }
        syncValidationFeedback(recordingError);
        if (acceptanceAvailabilityChanged) {
            acceptanceAvailabilityChanged(canAcceptDialog());
        }
    }

    void startRecording(qsizetype index) {
        m_printScreenRecorder.reset();
        m_recordingIndex = index;
        m_saveFailed = false;
        m_recordingValid = false;
        m_altTapPending = false;
        m_rejectedRecording.reset();
        ensureKeyboardGrabbed();
        setFocus(Qt::OtherFocusReason);
        refreshRows();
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
        m_recordingIndex = -1;
        m_altTapPending = false;
        m_recordingValid = false;
        m_rejectedRecording.reset();
    }

    void ensureKeyboardGrabbed() {
        if (m_recordingIndex < 0 || !isVisible()) {
            return;
        }

        if (!m_localCategory && m_printScreenRecorder == nullptr) {
            m_printScreenRecorder = std::make_unique<snow_shot::shortcuts::ShortcutRecorder>(
                *this, [this](Qt::KeyboardModifiers modifiers) {
                    const QKeyEvent event(QEvent::KeyPress, Qt::Key_Print, modifiers);
                    recordKeyEvent(event);
                    refreshRows();
                });
        }
        if (canReassign()) {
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
        if (isModifierOnlyKey(event.key()) && !modifierOnlyAltRelease) {
            if (canReassign()) {
                // Keep the conflict visible while starting a replacement shortcut.
                return;
            }
            m_recordingValid = false;
            m_rejectedRecording.reset();
            return;
        }

        const auto shortcut =
            shortcutPolicy(m_localCategory) == snow_shot::shortcuts::ShortcutPolicy::Native
                ? snow_shot::shortcuts::recordNativeShortcut(event)
                : snow_shot::shortcuts::recordApplicationShortcut(event, m_allowModifierOnlyShift,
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
        if (conflictsWithDraft(shortcut)) {
            validation.supported = false;
            validation.failureReason =
                snow_shot::presentation::GlobalShortcutFailureReason::AlreadyInUse;
        } else if (!shortcut.portableText.isEmpty() && m_shortcutValidator) {
            validation = m_shortcutValidator(shortcut);
        }

        applyValidation(shortcut, validation);
    }

    void
    applyValidation(const snow_shot::shortcuts::ShortcutBinding& shortcut,
                    const snow_shot::presentation::GlobalShortcutValidationResult& validation) {
        if (validation.supported) {
            acceptBinding(validation.binding.portableText.isEmpty() ? shortcut
                                                                    : validation.binding);
            return;
        }
        if (validation.failureReason == GlobalShortcutFailureReason::AlreadyInUse &&
            !validation.conflictOwners.isEmpty()) {
            ShortcutConflictOwners approved;
            for (const auto& transfer : std::as_const(m_reassignments))
                if (transfer.binding == validation.binding)
                    approved.append(transfer.owner);
            if (approved == validation.conflictOwners) {
                acceptBinding(validation.binding, approved);
                return;
            }
        }
        m_recordingValid = false;
        m_rejectedRecording = RejectedRecording{shortcut, validation};
    }

    void withdrawApproval(qsizetype index) {
        const auto& previous = m_draft.at(index);
        m_reassignments.removeIf(
            [&](const auto& transfer) { return transfer.binding == previous; });
    }

    void acceptBinding(const snow_shot::shortcuts::ShortcutBinding& binding,
                       const ShortcutConflictOwners& owners = {}) {
        if (m_recordingIndex == m_draft.size()) {
            m_draft.append(binding);
        } else {
            // Even the same binding may now be free or belong to another command.
            withdrawApproval(m_recordingIndex);
            m_draft[m_recordingIndex] = binding;
        }
        for (const auto& owner : owners)
            m_reassignments.append({owner, binding});
        m_recordingValid = true;
        m_rejectedRecording.reset();
        m_saveFailed = false;
    }

    [[nodiscard]] QString conflictTitle() const {
        if (!m_rejectedRecording || !m_conflictTitle ||
            m_rejectedRecording->validation.failureReason !=
                GlobalShortcutFailureReason::AlreadyInUse) {
            return {};
        }
        QStringList titles;
        for (const auto& owner : m_rejectedRecording->validation.conflictOwners) {
            const auto title = m_conflictTitle(owner);
            if (title.isEmpty())
                return {};
            titles.append(title);
        }
        return QLocale().createSeparatedList(titles);
    }

    [[nodiscard]] bool canReassign() const {
        return m_commitEdit && !conflictTitle().isEmpty();
    }

    [[nodiscard]] QString recordingErrorMessage() const {
        if (!m_rejectedRecording) {
            return {};
        }
        const auto& rejected = *m_rejectedRecording;
        const QString title = conflictTitle();
        if (title.isEmpty()) {
            return shortcutValidationMessage(rejected.validation, rejected.shortcut,
                                             m_localCategory);
        }
        return QObject::tr("%1 is assigned to %2")
            .arg(snow_shot::shortcuts::formatShortcutDisplayText(rejected.shortcut,
                                                                 shortcutPolicy(m_localCategory)),
                 title);
    }

    void deleteKeyConfig(qsizetype index) {
        if (index == m_recordingIndex) {
            stopRecording();
        } else if (index < m_recordingIndex) {
            --m_recordingIndex;
        }
        if (index < m_draft.size()) {
            withdrawApproval(index);
            m_draft.removeAt(index);
        }
        refreshRows();
    }

    void addKeyConfig() {
        if (canAcceptDialog() && m_draft.size() < m_maxShortcutCount) {
            startRecording(m_draft.size());
        }
    }

    void syncValidationFeedback(const QString& recordingError) {
        if (!validationFeedbackChanged) {
            return;
        }
        QStringList messages;
        if (m_rejectedRecording) {
            messages.push_back(recordingError);
        } else if (m_saveFailed) {
            messages.push_back(ShortcutKeyRow::tr(
                "Could not save shortcuts. Check the assignments and try again"));
        } else if (m_removalConflict && canAcceptDialog()) {
            messages.push_back(m_removalConflict->message());
        }
        validationFeedbackChanged(messages, canReassign());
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
    QList<KeyRow> m_rows;
    adqt::widgets::AdButton* m_addButton = nullptr;
    std::unique_ptr<snow_shot::shortcuts::ShortcutRecorder> m_printScreenRecorder;
    snow_shot::shortcuts::ShortcutBindingList m_draft;
    snow_shot::shortcuts::ShortcutBindingList m_lastReportedDraft;
    struct RejectedRecording {
        snow_shot::shortcuts::ShortcutBinding shortcut;
        snow_shot::presentation::GlobalShortcutValidationResult validation;
    };
    std::optional<RejectedRecording> m_rejectedRecording;
    std::optional<snow_shot::presentation::ShortcutRemovalConflict> m_removalConflict;
    int m_maxShortcutCount = 2;
    qsizetype m_recordingIndex = -1;
    bool m_recordingValid = false;
    bool m_keyboardGrabbed = false;
    std::function<snow_shot::presentation::GlobalShortcutValidationResult(
        const snow_shot::shortcuts::ShortcutBinding&)>
        m_shortcutValidator;
    std::function<QString(const ShortcutConflictOwner&)> m_conflictTitle;
    ShortcutKeyRowConfig::CommitEdit m_commitEdit;
    const snow_shot::shortcuts::ShortcutBindingList m_original;
    QList<snow_shot::presentation::ShortcutReassignment> m_reassignments;
    bool m_saveFailed = false;
    std::optional<LocalShortcutCategory> m_localCategory;
    bool m_allowModifierOnlyShift = false;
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
      m_commitEdit(config.commitEdit), m_clearConflict(config.clearConflict),
      m_suspendGlobalShortcuts(config.suspendGlobalShortcuts),
      m_resumeGlobalShortcuts(config.resumeGlobalShortcuts),
      m_showDefaultAppSetting(config.showDefaultAppSetting) {
    m_showRegistrationStatus = config.showRegistrationStatus;
    m_localCategory = config.localCategory;
    m_removalValidator = config.removalValidator;
    m_allowModifierOnlyShift = config.allowModifierOnlyShift;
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
    auto* content = new ShortcutKeyConfigContent(m_registrationState.shortcuts, m_colorScheme,
                                                 m_maxShortcutCount, m_shortcutValidator,
                                                 m_conflictTitle, m_commitEdit, m_localCategory,
                                                 m_allowModifierOnlyShift, m_allowModifierOnlyAlt);
    const QPointer<ShortcutKeyConfigContent> contentGuard(content);
    const QPointer<ShortcutKeyRow> rowGuard(this);
    if (auto* link = content->applicationShortcutsLink()) {
        connect(link, &QLabel::linkActivated, this, [this, modal] {
            modal->reject();
            emit applicationShortcutsRequested();
        });
    }
    using adqt::widgets::AdButton;
    AdButton* defaultAppLink = nullptr;
    if (m_showDefaultAppSetting) {
        defaultAppLink = new AdButton(content);
        defaultAppLink->setObjectName(QStringLiteral("shortcutDefaultAppLink"));
        defaultAppLink->setButtonStyle(AdButton::ButtonStyle::Link);
        defaultAppLink->setAccentRole(AdButton::AccentRole::Primary);
        defaultAppLink->setContentPaddingEnabled(false);
        content->layout()->addWidget(defaultAppLink);
        content->layout()->setAlignment(defaultAppLink, Qt::AlignLeft);
        connect(defaultAppLink, &QAbstractButton::clicked, this, [modal, rowGuard] {
            modal->reject();
            if (rowGuard)
                rowGuard->m_showDefaultAppSetting();
        });
    }
    std::optional<quint64> suspension;
    if (!m_localCategory && m_suspendGlobalShortcuts) {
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
    const auto retranslateDialog = [rowGuard, modal, defaultAppLink] {
        if (!rowGuard)
            return;
        const auto title = rowGuard->delayDisplayTitle();
        modal->setWindowTitle(rowGuard->m_localCategory == LocalShortcutCategory::WindowsContextMenu
                                  ? tr("Set access key for \"%1\"").arg(title)
                                  : tr("%1 shortcut").arg(title));
        modal->setAcceptText(tr("OK"));
        modal->setRejectText(tr("Cancel"));
        if (defaultAppLink) {
            const auto label = tr("Use Win+Shift+S or Print Screen to take a screenshot");
            defaultAppLink->setText(label);
            defaultAppLink->setAccessibleName(label);
        }
    };
    retranslateDialog();
    modal->setCentered(true);
    modal->setPreferredWidth(SHORTCUT_CONFIG_MODAL_WIDTH);
    modal->setCloseOnMaskClick(false);
    modal->setClosePolicy(adqt::widgets::AdModal::ClosePolicy::Manual);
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
    binding.retranslate = [contentGuard, retranslateDialog] {
        retranslateDialog();
        if (contentGuard && !contentGuard->isVisible()) {
            contentGuard->retranslateUi();
        } else if (contentGuard) {
            // Finish delivering LanguageChange to the child controls first.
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
                                                      bool canReassign) {
        if (fieldGuard) {
            fieldGuard->setFeedback(messages, {}, false,
                                    canReassign ? ShortcutKeyRow::tr("Reassign") : QString());
        }
    };
    connect(shortcutField.field, &fields::FormField::feedbackActionRequested, content,
            [content] { content->reassignConflict(); });
    modal->setContentWidget(form);
    content->acceptanceAvailabilityChanged = [modal](bool available) {
        if (modal->acceptButton() != nullptr) {
            modal->acceptButton()->setEnabled(available);
        }
    };

    connect(
        modal, &adqt::widgets::AdModal::closeRequested, modal,
        [modal, contentGuard, fieldGuard, rowGuard](adqt::widgets::AdModal::CloseReason reason) {
            if (reason != adqt::widgets::AdModal::CloseReason::OkAction) {
                modal->reject();
                return;
            }

            if (!rowGuard || !contentGuard ||
                !contentGuard->commitEdit(rowGuard->m_removalValidator)) {
                return;
            }
            if (!rowGuard || !contentGuard)
                return;
            if (fieldGuard) {
                fieldGuard->notifyCommitted();
            }
            modal->accept();
        });

    connect(modal, &adqt::widgets::AdModal::accepted, this, [this, contentGuard]() {
        auto* const contentPtr = contentGuard.data();
        if (contentPtr == nullptr) {
            return;
        }

        emit shortcutsChanged(contentPtr->draftShortcuts());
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
    const QString shortcutText = Display::instance().text(
        m_registrationState.shortcuts, shortcutPolicy(m_localCategory), Display::Purpose::Settings);
    const auto status =
        m_showRegistrationStatus
            ? m_registrationState.status
            : (shortcutText.isEmpty() ? snow_shot::presentation::GlobalShortcutStatus::Unset
                                      : snow_shot::presentation::GlobalShortcutStatus::Registered);
    const QColor statusColor = shortcutStatusColor(status, m_colorScheme.map);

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
        error->setVisible(!latest.supported && !latest.conflictOwners.isEmpty() &&
                          latest.conflictOwners.first() == owner &&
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
            shortcutPolicy(m_localCategory));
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
