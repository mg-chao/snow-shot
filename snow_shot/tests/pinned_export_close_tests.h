// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace pinned_export_close_tests {
using Access = ScreenshotPinnedWindowTestAccess;
using adqt::widgets::AdModal;
using snow_shot::storage::ExportTask;
using snow_shot::storage::ExportTrigger;
using translation_tests::waitUntil;

void closeAfterSave() {
    QTemporaryDir directory;
    const snow_shot::storage::ScreenshotSettings settings;
    require(directory.isValid() && settings.setImageSaveDirectory(QString()) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("quick")) &&
                settings.setExportTasks(ExportTrigger::PinnedSave, ExportTask::Close),
            "configure a pinned save with Close selected");

    PinnedSelectionFixture fixture;
    auto& quick = fixture.add({40, 60});
    Access::quickSave(quick);
    require(Access::quickSavePending(quick), "the failing quick save starts");
    waitUntil([&] { return !Access::quickSavePending(quick); }, "the failing quick save settles");
    translation_tests::flushEvents();
    require(quick.isVisible(), "a failed quick save keeps the pin open");

    require(settings.setImageSaveDirectory(directory.path()), "configure a valid quick save path");
    Access::quickSave(quick);
    waitUntil([&] { return !quick.isVisible(); }, "a successful quick save closes the pin");
    require(QFileInfo::exists(directory.filePath(QStringLiteral("quick.png"))),
            "the quick save file exists before the pin closes");

    require(settings.setSaveAsFileDialog(QStringLiteral("snow_shot")) &&
                settings.setLastManualSaveDirectory(directory.path()) &&
                settings.setLastManualSaveFormat(QStringLiteral("png")) &&
                settings.setShowSaveResult(true),
            "configure the Snow Shot Save as file dialog");
    auto& manual = fixture.add({40, 60});
    const auto saveDialog = [&] {
        return manual.findChild<AdModal*>(QStringLiteral("screenshotSaveAsFileModal"));
    };
    Access::saveAsFile(manual);
    waitUntil([&] { return saveDialog() && saveDialog()->isOpen(); }, "open Save as file");
    saveDialog()->reject();
    waitUntil([&] { return !saveDialog(); }, "dismiss the cancelled save dialog");
    require(manual.isVisible(), "cancelling Save as file keeps the pin open");

    const snow_shot::storage::PinToScreenSettings pinSettings;
    const auto restore = qScopeGuard([&] { pinSettings.setConfirmBeforeClosingWindow(false); });
    require(pinSettings.setConfirmBeforeClosingWindow(true) &&
                settings.setExportTasks(ExportTrigger::PinnedSave,
                                        ExportTask::Close | ExportTask::CopyFile),
            "require confirmation and copy the successful Save as file output");
    Access::saveAsFile(manual);
    waitUntil([&] { return saveDialog() && saveDialog()->acceptButton()->isEnabled(); },
              "Save as file is ready to write");
    auto* name = saveDialog()->contentWidget()->findChild<adqt::widgets::AdLineEdit*>(
        QStringLiteral("saveFilenameInput"));
    require(name, "Save as file exposes its filename field");
    name->setText(QStringLiteral("manual.png"));
    saveDialog()->acceptButton()->click();
    const auto closeConfirmation = [&] {
        return manual.findChild<AdModal*>(QStringLiteral("screenshotPinnedCloseConfirmation"));
    };
    waitUntil([&] { return closeConfirmation() && closeConfirmation()->isOpen(); },
              "successful Save as file requests confirmation while showing the result");
    const auto path = directory.filePath(QStringLiteral("manual.png"));
    require(QFileInfo::exists(path) && manual.isVisible() && saveDialog() && saveDialog()->isOpen(),
            "the saved file and its result are available before confirming Close");
    require(!adqt::widgets::detail::blockingModalWindow(
                closeConfirmation()->acceptButton()->window()->windowHandle()),
            "the save result lets the newer confirmation receive input");
    closeConfirmation()->accept();
    waitUntil([&] { return !manual.isVisible(); }, "confirmation closes the saved pin");
    waitUntil(
        [&] {
            const auto* mime = QApplication::clipboard()->mimeData();
            return mime && mime->urls() == QList{QUrl::fromLocalFile(path)};
        },
        "the Save as file clipboard follow-up publishes the saved path");
}

template <typename Service, typename Start, typename Pending>
void closeAfterNativeExport(ExportTrigger trigger, typename Service::Status success, Start start,
                            Pending pending) {
    using Status = typename Service::Status;
    require(snow_shot::storage::ScreenshotSettings().setExportTasks(trigger, ExportTask::Close),
            "configure Close for a native export");

    typename Service::Completion native;
    Service service([&](QWidget*, const auto&, typename Service::Completion completion) {
        native = std::move(completion);
    });
    PinnedSelectionFixture fixture;
    auto& window = fixture.add({40, 60});
    const auto begin = [&] {
        start(window, &service);
        waitUntil([&] { return static_cast<bool>(native); }, "the native export starts");
        require(window.isVisible() && pending(window), "the pending native export keeps its pin");
    };
    const auto finish = [&](Status status) {
        auto completion = std::exchange(native, {});
        completion({status, {}});
        waitUntil([&] { return !pending(window); }, "the native export settles");
        translation_tests::flushEvents();
    };
    for (const auto status : {Status::Cancelled, Status::Failed, Status::HandedOff}) {
        begin();
        finish(status);
        require(window.isVisible(), "only a confirmed native export closes the pin");
    }
    begin();
    Access::replaceDuringPrint(window);
    finish(success);
    require(window.isVisible(), "success on a replaced snapshot cannot close the current pin");
    begin();
    finish(success);
    waitUntil([&] { return !window.isVisible(); }, "the confirmed native export closes the pin");
}

void closeAfterUpload() {
    cloud_upload_tests::S3Server server;
    server.status = 403;
    const auto profile = cloud_upload_tests::configuration(server.url());
    const snow_shot::storage::CloudUploadConfigurationSettings cloudSettings;
    const snow_shot::storage::ScreenshotSettings settings;
    QTemporaryDir directory;
    require(directory.isValid() && cloudSettings.setSettings({{profile}, profile.id}) &&
                settings.setImageSaveDirectory(directory.path()) &&
                settings.setAutoSaveFilenameFormat(QStringLiteral("uploaded")) &&
                settings.setExportTasks(ExportTrigger::PinnedUpload,
                                        ExportTask::Close | ExportTask::AutoSave),
            "configure Close and Auto-save after manual upload");

    QPointer<ScreenshotPinnedWindow> pin = new ScreenshotPinnedWindow;
    const auto destroy = qScopeGuard([&] { delete pin.data(); });
    auto config = cachedOcrPinConfig(nullptr);
    config.recognitionResults = {};
    Access::prepareReplacement(*pin, config);
    pin->setAttribute(Qt::WA_DeleteOnClose);
    pin->show();

    const auto marker = QStringLiteral("before upload");
    QApplication::clipboard()->setText(marker);
    Access::uploadToCloud(*pin);
    waitUntil(
        [&] { return server.count == 1 && (!pin || !pin->findChild<ScreenshotCloudUploadJob*>()); },
        "the rejected upload settles");
    require(pin && pin->isVisible() && QApplication::clipboard()->text() == marker &&
                QDir(directory.path()).entryList(QDir::Files).isEmpty(),
            "an HTTP error keeps the pin open and skips upload follow-ups");

    server.hold = true;
    Access::uploadToCloud(*pin);
    waitUntil([&] { return server.count == 2; }, "the retry reaches the server");
    require(pin && pin->isVisible() && QApplication::clipboard()->text() == marker,
            "an upload still awaiting confirmation keeps its pin open");
    for (auto* socket : server.server.findChildren<QTcpSocket*>()) {
        socket->write("HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        socket->disconnectFromHost();
    }
    waitUntil([&] { return pin.isNull(); }, "a successful manual upload closes the pin");
    require(QApplication::clipboard()->text().startsWith(server.url()),
            "successful upload copies its link before closing");
    QFile saved(directory.filePath(QStringLiteral("uploaded.png")));
    waitUntil([&] { return saved.exists(); }, "upload Auto-save survives closing the source pin");
    require(saved.open(QIODevice::ReadOnly) && saved.readAll() == server.body,
            "the surviving follow-up writes the uploaded image bytes");
}

void run() {
    const snow_shot::storage::PinToScreenSettings pinSettings;
    require(pinSettings.setConfirmBeforeClosingWindow(false) &&
                pinSettings.setExitAnnotationModeBeforeClosing(false),
            "configure immediate close for export fixtures");
    closeAfterSave();
    closeAfterNativeExport<ScreenshotPrintService>(ExportTrigger::PinnedPrint,
                                                   ScreenshotPrintService::Status::Submitted,
                                                   Access::print, Access::printPending);
    closeAfterNativeExport<ScreenshotAirDropService>(ExportTrigger::PinnedAirDrop,
                                                     ScreenshotAirDropService::Status::Shared,
                                                     Access::airDrop, Access::airDropPending);
    closeAfterUpload();
}
} // namespace pinned_export_close_tests
