#include "recordingrenderdialog.h"
#include "snow_shot/presentation/components/modalwindow.h"
#ifdef Q_OS_MACOS
#include "snow_shot/platform/screenshotnative.h"
#endif
#include "widgets/button.h"
#include "widgets/progress.h"
#include <QCoreApplication>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>
#include <cmath>

namespace {
using Phase = RecordingExportState::Phase;
using Action = RecordingExportState::Action;
constexpr auto renderWindowProperty = "snowRecordingRenderWindow";

QString renderText(const char* source) {
    return QCoreApplication::translate("RecordingRenderDialog", source);
}
} // namespace

RecordingRenderDialog::RecordingRenderDialog(RecordingExportTask& task, QScreen* screen,
                                             const QRect& anchorGeometry)
    : QObject(&task), m_task(task) {
    using namespace adqt::widgets;
    modal = snow_shot::presentation::modal_window::create(this, nullptr,
                                                          {.windowModality = Qt::NonModal});
    connect(modal, &AdModal::openChanged, this, [this](bool open) {
        if (open)
            modal->contentWidget()->window()->setProperty(renderWindowProperty, true);
    });
    modal->setWindowAlwaysOnTop(true);
    modal->setWindowTaskbarVisible(true);
    modal->setWindowMinimizeButtonVisible(true);
#ifdef Q_OS_MACOS
    connect(modal, &AdModal::openChanged, this, [this](bool open) {
        if (open)
            snow_shot::platform::configureScreenRecordingRenderWindow(
                modal->contentWidget()->window());
    });
#endif
    modal->setObjectName(QStringLiteral("screenRecordingRenderModal"));
    modal->setWindowScreen(screen);
    modal->setWindowAnchorGeometry(anchorGeometry);
    modal->setPreferredWidth(500);
    modal->setClosePolicy(AdModal::ClosePolicy::Manual);
    modal->setStandardButtons(AdModal::StandardButton::NoButton);
    auto* body = new QWidget;
    body->installEventFilter(this);
    auto* layout = new QVBoxLayout(body);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    status = new QLabel(body);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);
    progress = new AdProgress(body);
    progress->setObjectName(QStringLiteral("screenRecordingRenderProgress"));
    progress->setType(AdProgress::Type::Line);
    progress->setAnimationEnabled(false);
    layout->addWidget(progress);
    details = new QLabel(body);
    details->setTextFormat(Qt::PlainText);
    details->setWordWrap(true);
    details->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(details);
    modal->setContentWidget(body);
    auto* footer = new QWidget;
    auto* actions = new QHBoxLayout(footer);
    actions->setContentsMargins(0, 0, 0, 0);
    actions->addStretch();
    minimizeButton = new AdButton(footer);
    minimizeButton->setObjectName(QStringLiteral("screenRecordingRenderMinimize"));
    minimizeButton->setButtonStyle(AdButton::ButtonStyle::Solid);
    minimizeButton->setAccentRole(AdButton::AccentRole::Primary);
    cancelButton = new AdButton(footer);
    retryButton = new AdButton(footer);
    keepButton = new AdButton(footer);
    discardButton = new AdButton(footer);
    discardButton->setAccentRole(AdButton::AccentRole::Danger);
    cancelButton->setObjectName(QStringLiteral("screenRecordingRenderCancel"));
    retryButton->setObjectName(QStringLiteral("screenRecordingRenderRetry"));
    keepButton->setObjectName(QStringLiteral("screenRecordingRenderKeepSource"));
    discardButton->setObjectName(QStringLiteral("screenRecordingRenderDiscard"));
    retryButton->setButtonStyle(AdButton::ButtonStyle::Solid);
    retryButton->setAccentRole(AdButton::AccentRole::Primary);
    for (auto* button : {cancelButton, minimizeButton, retryButton, keepButton, discardButton})
        actions->addWidget(button);
    modal->setFooterWidget(footer);

    const auto minimize = [this] { modal->contentWidget()->window()->showMinimized(); };
    connect(minimizeButton, &AdButton::clicked, this, minimize);
    connect(cancelButton, &AdButton::clicked, this, [this] { m_task.control(Action::Cancel); });
    connect(retryButton, &AdButton::clicked, this, [this] { m_task.control(Action::Retry); });
    connect(keepButton, &AdButton::clicked, this, [this] {
        m_task.control(m_task.state().actions.testFlag(Action::Original) ? Action::Original
                                                                         : Action::Keep);
    });
    connect(discardButton, &AdButton::clicked, this, [this] { m_task.control(Action::Discard); });
    connect(modal, &AdModal::closeRequested, this, [this, minimize](AdModal::CloseReason) {
        if (m_task.state().phase == Phase::Retained)
            m_task.control(Action::Keep);
        else
            minimize();
    });
    refresh();
}

const char* RecordingRenderDialog::presetExportFailedMessage() {
    return QT_TRANSLATE_NOOP("RecordingRenderDialog",
                             "Unable to export the recording with the selected preset");
}

const char* RecordingRenderDialog::sourceChangedMessage() {
    return QT_TRANSLATE_NOOP("RecordingRenderDialog",
                             "The original recording changed or is no longer available");
}

bool RecordingRenderDialog::isRenderWindow(const QWidget* window) {
    return window && window->property(renderWindowProperty).toBool();
}

void RecordingRenderDialog::refresh() {
    using adqt::widgets::AdProgress;
    const auto state = m_task.state();
    const bool retained = state.phase == Phase::Retained;
    const bool originalAvailable = state.actions.testFlag(Action::Original);
    const auto& error = state.error;
    modal->setWindowTitle(
        renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering recording")));
    progress->setAccessibleName(
        renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering progress")));
    progress->setPercent(std::floor(state.percent));
    progress->setStatus(retained && !error.isEmpty()      ? AdProgress::Status::Exception
                        : state.phase == Phase::Succeeded ? AdProgress::Status::Success
                                                          : AdProgress::Status::Active);
    const char* text =
        retained
            ? (error.isEmpty() ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering canceled")
                               : QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering failed"))
        : state.phase == Phase::Queued
            ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Waiting to render...")
        : state.phase == Phase::Cancelling
            ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Canceling rendering...")
        : state.phase == Phase::Preparing
            ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Preparing recording for export...")
        : state.phase == Phase::Finalizing
            ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Finalizing recording...")
            : QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering video...");
    status->setText(renderText(text));
    details->setVisible(retained);
    details->setText(
        (error.isEmpty() ? QString() : error + QStringLiteral("\n\n")) +
        renderText(
            originalAvailable
                ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Original recording:\n%1")
                : QT_TRANSLATE_NOOP("RecordingRenderDialog", "Source files are preserved in:\n%1"))
            .arg(state.sourcePath));
    minimizeButton->setText(renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Minimize")));
    minimizeButton->setVisible(!retained);
    cancelButton->setText(renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Cancel")));
    retryButton->setText(renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Retry")));
    keepButton->setText(renderText(
        originalAvailable ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Use original recording")
                          : QT_TRANSLATE_NOOP("RecordingRenderDialog", "Keep source files")));
    discardButton->setText(renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Discard")));
    cancelButton->setVisible(!retained);
    cancelButton->setEnabled(state.actions.testFlag(Action::Cancel));
    retryButton->setVisible(retained);
    retryButton->setEnabled(state.actions.testFlag(Action::Retry));
    keepButton->setVisible(retained);
    keepButton->setEnabled(originalAvailable || state.actions.testFlag(Action::Keep));
    discardButton->setVisible(state.actions.testFlag(Action::Discard));
    modal->setInitialFocusWidget(retained ? retryButton : minimizeButton);
}

bool RecordingRenderDialog::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::LanguageChange) {
        refresh();
        if (m_task.changed)
            m_task.changed();
    }
    return QObject::eventFilter(watched, event);
}
