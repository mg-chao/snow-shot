// SPDX-License-Identifier: GPL-3.0-or-later
#include "openwith_p.h"

#include <QDir>
#include <QPromise>
#include <shlwapi.h>
#include <memory>
#include <string>

namespace snow_shot::platform {
namespace {
struct OpenWithTask {
    std::wstring path;
    decltype(&SHOpenWithDialog) dialog;
    QPromise<OpenWithResult> promise;
};

OpenWithResult dialogResult(HRESULT result) {
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED))
        return OpenWithResult::Dismissed;
    return SUCCEEDED(result) ? OpenWithResult::Accepted : OpenWithResult::Failed;
}

DWORD WINAPI chooseApplication(void* data) {
    const std::unique_ptr<OpenWithTask> task(static_cast<OpenWithTask*>(data));
    const OPENASINFO info{task->path.c_str(), nullptr, OAIF_EXEC};
    task->promise.addResult(dialogResult(task->dialog(nullptr, &info)));
    task->promise.finish();
    return 0;
}
} // namespace

QFuture<OpenWithResult> detail::launchOpenWithDialog(const QString& path,
                                                     decltype(&SHOpenWithDialog) dialog) {
    // The shell can block until dismissal. Only the copied path and promise
    // cross into the STA, so the UI and export workers never wait for the user.
    auto task = std::make_unique<OpenWithTask>();
    task->path = QDir::toNativeSeparators(path).toStdWString();
    task->dialog = dialog;
    task->promise.start();
    auto future = task->promise.future();
    auto* pending = task.release();
    if (!SHCreateThread(chooseApplication, pending, CTF_COINIT_STA, nullptr)) {
        task.reset(pending);
        task->promise.addResult(OpenWithResult::Failed);
        task->promise.finish();
    }
    return future;
}

QFuture<OpenWithResult> showOpenWith(const QString& path) {
    return detail::launchOpenWithDialog(path, &SHOpenWithDialog);
}
} // namespace snow_shot::platform
