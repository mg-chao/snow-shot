#include "recordingrenderdialog.h"
#include "icon_renderer.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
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
QString renderText(const char* source) {
    return QCoreApplication::translate("RecordingRenderDialog", source);
}
} // namespace

RecordingRenderDialog::RecordingRenderDialog(QObject* parent, QScreen* screen,
                                             const QRect& anchorGeometry)
    : QObject(parent) {
    using namespace adqt::widgets;
    modal = snow_shot::presentation::modal_window::create(this, nullptr,
                                                          {.windowModality = Qt::NonModal});
    modal->setWindowAlwaysOnTop(true);
    modal->setWindowTaskbarVisible(true);
    modal->setWindowMinimizeButtonVisible(true);
    modal->setWindowIcon(
        adqt::icons::makeIcon(snow_shot::presentation::icons::custom::app::ApplicationIcon()));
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
    connect(cancelButton, &AdButton::clicked, this, [this] {
        if (cancel)
            cancel();
    });
    connect(retryButton, &AdButton::clicked, this, [this] {
        if (retry)
            retry();
    });
    connect(keepButton, &AdButton::clicked, this, [this] {
        const auto action = originalAvailable ? useOriginal : keep;
        if (action)
            action();
    });
    connect(discardButton, &AdButton::clicked, this, [this] {
        if (discard)
            discard();
    });
    connect(modal, &AdModal::closeRequested, this, [this, minimize](AdModal::CloseReason) {
        if (retained) {
            if (keep)
                keep();
        } else {
            minimize();
        }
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

void RecordingRenderDialog::refresh() {
    using adqt::widgets::AdProgress;
    const QString error = errorTranslation ? renderText(errorTranslation) : lastError;
    modal->setWindowTitle(
        renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering recording")));
    progress->setAccessibleName(
        renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering progress")));
    progress->setPercent(std::floor(percent));
    progress->setStatus(retained && !error.isEmpty() ? AdProgress::Status::Exception
                        : terminalSucceeded          ? AdProgress::Status::Success
                                                     : AdProgress::Status::Active);
    const char* text =
        retained
            ? (error.isEmpty() ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering canceled")
                               : QT_TRANSLATE_NOOP("RecordingRenderDialog", "Rendering failed"))
        : cancelRequested ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Canceling rendering...")
        : stage == SNOW_RECORDING_RENDER_STAGE_PREPARE
            ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Preparing recording for export...")
        : stage == SNOW_RECORDING_RENDER_STAGE_FINALIZE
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
            .arg(path));
    minimizeButton->setText(renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Minimize")));
    minimizeButton->setVisible(!retained);
    cancelButton->setText(renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Cancel")));
    retryButton->setText(renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Retry")));
    keepButton->setText(renderText(
        originalAvailable ? QT_TRANSLATE_NOOP("RecordingRenderDialog", "Use original recording")
                          : QT_TRANSLATE_NOOP("RecordingRenderDialog", "Keep source files")));
    discardButton->setText(renderText(QT_TRANSLATE_NOOP("RecordingRenderDialog", "Discard")));
    cancelButton->setVisible(!retained);
    cancelButton->setEnabled(!cancelRequested && !busy);
    for (auto* button : {retryButton, keepButton, discardButton}) {
        button->setVisible(retained &&
                           (button != discardButton || (!originalAvailable && discardAvailable)));
        button->setEnabled(!busy);
    }
    modal->setInitialFocusWidget(retained ? retryButton : minimizeButton);
}

bool RecordingRenderDialog::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::LanguageChange) {
        refresh();
    }
    return QObject::eventFilter(watched, event);
}
