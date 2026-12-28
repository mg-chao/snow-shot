// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotopenwith.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QCoreApplication>
#include <QFutureWatcher>
#include <QPointer>

namespace {
using NativeResult = snow_shot::platform::OpenWithResult;
using Status = ScreenshotOpenWith::Status;

Status launchStatus(NativeResult result) {
    switch (result) {
    case NativeResult::Accepted:
        return Status::Accepted;
    case NativeResult::Dismissed:
        return Status::Dismissed;
    case NativeResult::Failed:
        return Status::LaunchFailed;
    }
    Q_UNREACHABLE();
}

void observeLaunch(const QPointer<QObject>& receiver, QFuture<NativeResult> outcome,
                   std::shared_ptr<snow_shot::storage::ExportFileCache::ExportDirectory> directory,
                   ScreenshotOpenWith::Completion complete) {
    // File ownership follows the native operation, even if the receiver disappears.
    // Only this continuation may run on a platform thread. It owns no Qt UI objects.
    auto finalize = [directory = std::move(directory)](QFuture<NativeResult> native) mutable {
        const auto status = native.isCanceled() || native.resultCount() == 0
                                ? Status::LaunchFailed
                                : launchStatus(native.result());
        if (status == Status::Accepted)
            directory->retain();
        directory.reset();
        return status;
    };
    auto finished = outcome.then(QtFuture::Launch::Sync, std::move(finalize));
    if (!receiver)
        return;
    auto* watcher = new QFutureWatcher<Status>(receiver);
    QObject::connect(
        watcher, &QFutureWatcher<Status>::finished, receiver,
        [watcher, complete = std::move(complete)] {
            watcher->deleteLater();
            complete({watcher->isCanceled() ? Status::LaunchFailed : watcher->result()});
        },
        Qt::SingleShotConnection);
    watcher->setFuture(finished);
}
} // namespace

QString ScreenshotOpenWith::launchFailureMessage() {
    return QCoreApplication::translate("ScreenshotOpenWith",
                                       "The image could not be opened in another app");
}

QString ScreenshotOpenWith::Result::errorString() const {
    return status == Status::LaunchFailed ? launchFailureMessage() : detail;
}

ScreenshotOpenWith::ScreenshotOpenWith(snow_shot::platform::OpenWithLauncher launcher)
    : m_launch(launcher ? std::move(launcher) : snow_shot::platform::showOpenWith),
      m_filenameFormat(snow_shot::storage::ScreenshotSettings().autoSaveFilenameFormat()),
      m_requestedAt(QDateTime::currentDateTime()) {}

bool ScreenshotOpenWith::start(QObject* receiver,
                               std::shared_ptr<ScreenshotExportArtifact> artifact,
                               Completion complete, Prepared prepared) const {
    if (!artifact || !receiver || !complete)
        return false;
    return artifact->requestStagedPng(
        receiver, m_filenameFormat, m_requestedAt,
        [target = QPointer(receiver), artifact, prepared = std::move(prepared),
         complete = std::move(complete), launch = m_launch](
            ScreenshotExportTaskResult result, ScreenshotExportArtifact::StagedPng png) {
            if ((prepared && !prepared(std::move(png.original))) || !target ||
                artifact->isCancelled())
                return;
            if (!result.succeeded()) {
                complete({Status::PreparationFailed, std::move(result.error)});
                return;
            }
            auto outcome = launch(result.savedPath);
            observeLaunch(target, std::move(outcome), std::move(png.directory),
                          std::move(complete));
        });
}
