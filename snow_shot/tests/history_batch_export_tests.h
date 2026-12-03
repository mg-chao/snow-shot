// SPDX-License-Identifier: GPL-3.0-or-later
// Included with the shared pin fixtures in screenshot_pinned_window_tests.cpp.
namespace history_batch_export_test {
namespace storage = snow_shot::storage;
using Action = snow_shot::presentation::HistoryBatchExportAction;
using Request = snow_shot::presentation::HistoryBatchExportRequest;
using adqt::widgets::AdMessage;
using adqt::widgets::AdMessageHandle;
using adqt::widgets::AdMessageService;
using adqt::widgets::AdNotification;
using adqt::widgets::AdNotificationService;
using pinned_batch_test::read;
using pinned_batch_test::write;

void waitUntil(const std::function<bool()>& ready, const char* failure) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!ready() && elapsed.elapsed() < 5000) {
        waitForUi(2);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    require(ready(), failure);
}

struct ExportUi {
    ExportUi() {
        owner.show();
        QObject::connect(AdMessageService::instance(&owner), &AdMessage::messageOpened, &owner,
                         [this](AdMessageHandle* handle) {
                             require(handle->type() == AdMessage::Type::Loading,
                                     "batch progress uses a loading Message");
                             ++loadings;
                             loading = handle;
                         });
        QObject::connect(
            AdNotificationService::instance(&owner), &AdNotification::notificationOpened, &owner,
            [this](auto* handle) { results.append({handle->type(), handle->description()}); });
    }

    void start(Request request, ScreenshotPinnedImageSnapshotRequest requestPinned = {}) {
        require(!session, "the previous batch must have finished");
        session = snow_shot::presentation::startHistoryBatchExport(&owner, std::move(request),
                                                                   std::move(requestPinned));
        require(session, "start a history batch export session");
    }

    void wait(const char* failure) {
        waitUntil([this] { return session.isNull(); }, failure);
        require(!loading || !loading->isOpen(), "loading Message closes when the batch finishes");
    }

    void expectResult(AdNotification::Type type, int succeeded, int failed) const {
        const QString summary =
            QStringLiteral("Succeeded %1. Failed %2.").arg(succeeded).arg(failed);
        require(!results.isEmpty() && results.last().first == type &&
                    results.last().second.startsWith(summary),
                "Notification reports both batch counts with the correct severity");
    }

    void chooseDirectory(Request request, const QString& folder,
                         std::function<void()> duringDialog = {}) {
        const auto previousResults = results.size();
        const int previousLoadings = loadings;
        QTimer picker;
        int prompts = 0;
        QObject::connect(&picker, &QTimer::timeout, &owner, [&] {
            auto* dialog = owner.findChild<QFileDialog*>();
            if (!dialog)
                return;
            ++prompts;
            require(dialog->fileMode() == QFileDialog::Directory, "save prompts for a folder");
            picker.stop();
            if (duringDialog)
                duringDialog();
            if (folder.isEmpty()) {
                dialog->reject();
            } else {
                dialog->selectFile(folder);
                static_cast<QDialog*>(dialog)->accept();
            }
        });
        start(std::move(request));
        picker.start(1);
        wait(folder.isEmpty() ? "cancel the batch folder picker" : "finish the batch save");
        const int completed = folder.isEmpty() ? 0 : 1;
        require(prompts == 1 && results.size() == previousResults + completed &&
                    loadings == previousLoadings + completed,
                "one folder prompt precedes one loading Message and Notification on confirmation");
    }

    QPointer<QObject> session;
    QPointer<AdMessageHandle> loading;
    QList<std::pair<AdNotification::Type, QString>> results;
    int loadings = 0;
    QWidget owner;
};

storage::CaptureHistoryRecord publishHistoryImage(QSize size, QColor color) {
    storage::CaptureHistoryDraft draft;
    draft.contentKind = storage::CaptureHistoryContentKind::ResultOnly;
    draft.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    draft.createdUtc = QDateTime::currentDateTimeUtc();
    draft.canvasBounds = QRect(QPoint(), size);
    draft.selection.rectangle = draft.canvasBounds;
    draft.selection.shadowColor = Qt::black;
    draft.desktopGeometry = storage::CaptureHistoryDesktopGeometry{};
    draft.resultImage = QImage(size, QImage::Format_RGBA8888);
    draft.resultImage->fill(color);
    draft.resultImage->setPixelColor(0, 0, Qt::cyan);
    draft.pngCompressionLevel = 9;
    auto result =
        storage::ApplicationStorage::instance().captureHistory().publish(std::move(draft)).get();
    require(result.storage.success, "seed a final screenshot in history");
    return std::move(result.record);
}

void historyExports(ExportUi& ui) {
    const storage::ScreenshotSettings settings;
    require(settings.setAutoSaveFilenameFormat(QStringLiteral("HistoryCopy")) &&
                settings.setManualSaveFilenameFormat(QStringLiteral("HistorySave")) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                settings.setLastManualSaveFormat(QStringLiteral("png")) &&
                settings.setCompressionLevel(QStringLiteral("low")) &&
                settings.setCopyImageFileToClipboard(false),
            "set distinct copy/save naming and PNG settings");
    auto& history = storage::ApplicationStorage::instance().captureHistory();
    const auto first = publishHistoryImage({40, 35}, QColor(54, 110, 183));
    const auto broken = publishHistoryImage({50, 20}, QColor(72, 95, 123));
    const auto last = publishHistoryImage({22, 30}, QColor(188, 106, 125));
    const auto firstPath = history.revealPath(first.id);
    const auto brokenPath = history.revealPath(broken.id);
    const auto lastPath = history.revealPath(last.id);
    require(firstPath && brokenPath && lastPath, "the history fixture has managed PNG files");
    const QByteArray firstPng = read(*firstPath);
    const QByteArray lastPng = read(*lastPath);
    auto brokenPng = read(*brokenPath);
    const auto idat = brokenPng.indexOf("IDAT");
    require(idat >= 0 && idat + 4 < brokenPng.size(), "the history PNG contains image data");
    // Damage the zlib header inside IDAT while preserving the PNG header and file size.
    brokenPng[idat + 4] = '\0';
    write(*brokenPath, brokenPng);
    const QVector<storage::CaptureHistoryRecord> records{first, broken, last};

    auto* clipboard = QApplication::clipboard();
    clipboard->setText(QStringLiteral("Previous clipboard"));
    int clipboardUpdates = 0;
    const auto changed = QObject::connect(clipboard, &QClipboard::dataChanged, &ui.owner,
                                          [&] { ++clipboardUpdates; });
    const auto disconnect = qScopeGuard([&] { QObject::disconnect(changed); });
    ui.start({Action::CopyFiles, records});
    ui.wait("publish the history batch to the clipboard");
    ui.expectResult(AdNotification::Type::Warning, 2, 1);
    const auto urls = clipboard->mimeData()->urls();
    require(clipboardUpdates == 1 && urls.size() == 2 && urls[0].isLocalFile() &&
                urls[1].isLocalFile() &&
                urls[0].fileName() == QStringLiteral("HistoryCopy_1.png") &&
                urls[1].fileName() == QStringLiteral("HistoryCopy_2.png") &&
                read(urls[0].toLocalFile()) == firstPng && read(urls[1].toLocalFile()) == lastPng,
            "publish the successful PNG files once, in order, with their exact bytes");
    const auto removeCache = qScopeGuard(
        [&] { QDir(QFileInfo(urls.first().toLocalFile()).absolutePath()).removeRecursively(); });

    clipboard->setText(QStringLiteral("Keep this clipboard"));
    clipboardUpdates = 0;
    ui.start({Action::CopyFiles, QVector<storage::CaptureHistoryRecord>{broken}});
    ui.wait("finish the batch with no readable history items");
    ui.expectResult(AdNotification::Type::Error, 0, 1);
    require(clipboardUpdates == 0 && clipboard->text() == QStringLiteral("Keep this clipboard") &&
                QFileInfo::exists(urls.first().toLocalFile()),
            "zero successful files preserves the clipboard and earlier pasted file paths");
    ui.start({Action::CopyFiles, QVector<storage::CaptureHistoryRecord>{first}});
    clipboard->setText(QStringLiteral("Newer clipboard contents"));
    ui.wait("finish the superseded history copy");
    ui.expectResult(AdNotification::Type::Error, 0, 1);
    require(clipboard->text() == QStringLiteral("Newer clipboard contents"),
            "a newer clipboard action takes precedence over a delayed batch");

    QTemporaryDir destination;
    require(destination.isValid(), "allocate a batch save destination");
    const QString collision = destination.filePath(QStringLiteral("HistorySave_1.png"));
    write(collision, QByteArrayLiteral("existing"));
    require(QDir().mkpath(destination.filePath(QStringLiteral("HistorySave_2.png"))),
            "seed a directory collision too");
    ui.chooseDirectory({Action::SaveAsFile, records}, {});
    require(QDir(destination.path()).entryList(QDir::Files).size() == 1,
            "canceling folder selection leaves files alone");
    ui.chooseDirectory({Action::SaveAsFile, records}, destination.path());
    ui.expectResult(AdNotification::Type::Warning, 2, 1);
    const auto saved = destination.filePath(QStringLiteral("HistorySave_3.png"));
    require(read(collision) == QByteArrayLiteral("existing") && read(saved) == firstPng &&
                read(destination.filePath(QStringLiteral("HistorySave_4.png"))) == lastPng &&
                settings.lastManualSaveDirectory() == destination.path(),
            "save uses collision-safe pinned batch naming and remembers the destination");
    write(saved, QByteArrayLiteral("edited"));
    history.drain();
    require(read(*firstPath) == firstPng && history.records().size() == records.size(),
            "published files are independent and export failures preserve the history index");

    QTemporaryDir converted;
    require(settings.setLastManualSaveFormat(QStringLiteral("jpeg")) &&
                settings.setImageQuality(72),
            "configure a different manual output format and quality");
    ui.chooseDirectory({Action::SaveAsFile, QVector<storage::CaptureHistoryRecord>{first}},
                       converted.path(), [&] {
                           require(settings.setLastManualSaveFormat(QStringLiteral("bmp")) &&
                                       settings.setImageQuality(100),
                                   "change future exports while the folder picker is open");
                       });
    ui.expectResult(AdNotification::Type::Success, 1, 0);
    const QString jpeg = converted.filePath(QStringLiteral("HistorySave_1.jpg"));
    const auto originalImage = history.loadResultImagePreservingRecord(first);
    require(originalImage.has_value(), "read the reference final screenshot");
    const QString reference = converted.filePath(QStringLiteral("reference.jpg"));
    require(ScreenshotImageFileService::write(
                *originalImage, reference, ScreenshotImageFileFormat::Jpeg, {},
                [] { return false; }, {72, ScreenshotCompressionLevel::Low})
                    .succeeded() &&
                read(jpeg) == read(reference) && QImage(jpeg).size() == first.result->imageSize,
            "history conversion uses the format and quality captured before the dialog");
}

void historyPngExportsAboveQtAllocationLimit(ExportUi& ui) {
    const storage::ScreenshotSettings settings;
    require(settings.setImageFormat(QStringLiteral("png")) &&
                settings.setLastManualSaveFormat(QStringLiteral("png")),
            "use PNG for both history export actions");
    const auto record = publishHistoryImage({1025, 513}, QColor(45, 125, 173));
    const auto& history = storage::ApplicationStorage::instance().captureHistory();
    const auto stored = history.revealPath(record.id);
    require(stored.has_value(), "the large PNG fixture has a managed path");
    const QByteArray expected = read(*stored);
    const int oldLimit = QImageReader::allocationLimit();
    const auto restoreLimit =
        qScopeGuard([oldLimit] { QImageReader::setAllocationLimit(oldLimit); });
    QImageReader::setAllocationLimit(1);
    QImageReader reader(*stored, QByteArrayLiteral("png"));
    require(reader.size() == record.result->imageSize && reader.read().isNull(),
            "the stored PNG exceeds the Qt image allocation limit");

    const QVector<storage::CaptureHistoryRecord> records{record};
    ui.start({Action::CopyFiles, records});
    ui.wait("copy the PNG above Qt's allocation limit");
    ui.expectResult(AdNotification::Type::Success, 1, 0);
    auto* clipboard = QApplication::clipboard();
    const auto urls = clipboard->mimeData()->urls();
    require(urls.size() == 1 && read(urls.first().toLocalFile()) == expected,
            "clipboard export preserves the original PNG bytes");
    const auto removeCache = qScopeGuard(
        [&] { QDir(QFileInfo(urls.first().toLocalFile()).absolutePath()).removeRecursively(); });

    QTemporaryDir destination;
    require(destination.isValid(), "create a destination for the large PNG");
    ui.chooseDirectory({Action::SaveAsFile, records}, destination.path());
    ui.expectResult(AdNotification::Type::Success, 1, 0);
    const QDir output(destination.path());
    const auto files = output.entryList({QStringLiteral("*.png")}, QDir::Files);
    require(files.size() == 1 && read(output.filePath(files.first())) == expected,
            "folder export preserves the original PNG bytes");
}

void pinExports(ExportUi& ui) {
    const storage::ScreenshotSettings settings;
    const storage::PinToScreenSettings processing;
    const auto previous = processing.ignoredExportImageProcessing();
    const auto restoreProcessing =
        qScopeGuard([&] { processing.setIgnoredExportImageProcessing(previous); });
    require(settings.setAutoSaveFilenameFormat(QStringLiteral("PinExport")) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                processing.setIgnoredExportImageProcessing({}),
            "configure batch copy for pins");
    PinnedSelectionFixture fixture;
    auto& live = fixture.add({40, 60}, {159, 91});
    ScreenshotPinnedWindowTestAccess::scaleBorderFixture(live, 50);
    ScreenshotPinnedWindowTestAccess::transformForHideTest(live, false);
    const auto liveExpected = pinnedRenderedEditingSource(live).image;
    require(liveExpected.size() == QSize(91, 159), "the open pin uses rotated source dimensions");

    auto& toClose = fixture.add({300, 60}, {73, 55});
    ScreenshotPinnedWindowTestAccess::transformForHideTest(toClose, false);
    auto savedRecord = toClose.persistenceSnapshot();
    savedRecord.image.fill(QColor(191, 102, 35));
    const auto savedExpected = snow_shot::presentation::readImageEditingPinned(
        savedRecord, captureScreenshotPinnedRenderPreparation());
    auto& repository = storage::ApplicationStorage::instance().pinnedWindows();
    require(repository.upsert(savedRecord).success && repository.flush().success,
            "persist a transformed pin to reconstruct");
    toClose.close();
    fixture.windows.pop_back();
    require(!fixture.groups.liveWindow(savedRecord.id),
            "the saved pin is absent from the live window lookup");

    const QString missing = QStringLiteral("missing");
    const QStringList ids{live.persistenceId(), missing, savedRecord.id};
    QStringList visited;
    std::function<void()> releaseLive;
    const auto requestPinned = [&](const QString& id, storage::PinnedImageExportOptions options,
                                   auto complete) {
        visited.append(id);
        if (auto* pin = fixture.groups.liveWindow(id)) {
            pin->requestRenderedImageSnapshot(
                [&,
                 complete = std::move(complete)](ScreenshotPinnedImageSnapshot snapshot) mutable {
                    releaseLive = [complete = std::move(complete),
                                   snapshot = std::move(snapshot)]() mutable {
                        complete(std::move(snapshot));
                    };
                },
                ScreenshotPinnedRenderMode::SourceResolution, options);
        } else {
            complete(std::nullopt);
        }
    };
    ui.start({Action::CopyFiles, ids}, requestPinned);
    waitUntil([&] { return static_cast<bool>(releaseLive); }, "request the open pin snapshot");
    require(visited == QStringList{live.persistenceId()} && ui.loading && ui.loading->isOpen(),
            "later pins wait for the current snapshot while the loading Message stays visible");
    std::exchange(releaseLive, {})();
    ui.wait("finish the open and saved pin batch");
    ui.expectResult(AdNotification::Type::Warning, 2, 1);
    const auto urls = QApplication::clipboard()->mimeData()->urls();
    require(visited == ids && urls.size() == 2, "one failed pin does not interrupt the batch");
    const auto removeCache = qScopeGuard(
        [&] { QDir(QFileInfo(urls.first().toLocalFile()).absolutePath()).removeRecursively(); });
    const QImage liveImage(urls[0].toLocalFile());
    const QImage savedImage(urls[1].toLocalFile());
    require(liveImage.size() == liveExpected.size() &&
                liveImage.pixelColor(20, 20) == liveExpected.pixelColor(20, 20) &&
                savedImage.size() == savedExpected.image.size() &&
                savedImage.pixelColor(20, 20) == savedExpected.image.pixelColor(20, 20),
            "batch export matches Image editing pixels for the open and saved pins");

    visited.clear();
    require(processing.setIgnoredExportImageProcessing({QStringLiteral("transform")}),
            "configure history batch export to ignore pin transforms");
    ui.start({Action::CopyFiles, ids}, requestPinned);
    require(processing.setIgnoredExportImageProcessing({}),
            "change the export setting before the batch begins processing images");
    waitUntil([&] { return static_cast<bool>(releaseLive); }, "prepare the open pin again");
    std::exchange(releaseLive, {})();
    ui.wait("finish the untransformed pin batch");
    ui.expectResult(AdNotification::Type::Warning, 2, 1);
    const auto untransformed = QApplication::clipboard()->mimeData()->urls();
    require(untransformed.size() == 2, "publish both pin files with transforms ignored");
    const auto removeUntransformedCache = qScopeGuard([&] {
        QDir(QFileInfo(untransformed.first().toLocalFile()).absolutePath()).removeRecursively();
    });
    require(QImage(untransformed[0].toLocalFile()).size() == QSize(159, 91) &&
                QImage(untransformed[1].toLocalFile()).size() == savedRecord.image.size(),
            "open and saved pins both use the processing options captured at invocation");

    visited.clear();
    ui.start({Action::CopyFiles, ids},
             [&](const QString& id, storage::PinnedImageExportOptions, auto complete) {
                 visited.append(id);
                 if (visited.size() == 1)
                     releaseLive = [complete = std::move(complete)] { complete(std::nullopt); };
                 else
                     complete(std::nullopt);
             });
    waitUntil([&] { return static_cast<bool>(releaseLive); }, "pause the first pin in a new copy");
    auto* clipboard = QApplication::clipboard();
    clipboard->setText(QStringLiteral("A newer copy"));
    std::exchange(releaseLive, {})();
    ui.wait("retire the superseded batch");
    ui.expectResult(AdNotification::Type::Error, 0, int(ids.size()));
    require(visited == QStringList{live.persistenceId()} &&
                clipboard->text() == QStringLiteral("A newer copy") &&
                ui.results.last().second.endsWith(
                    QStringLiteral("The clipboard changed before the files could be copied")),
            "supersession stops the remaining items and reports why the files were not copied");
}

void companionFilesRollBackAndRetryTogether() {
    using Batch = snow_shot::presentation::ScreenshotBatchFileExport;
    QTemporaryDir destination;
    require(destination.isValid(), "create a destination for a file with a companion");
    const auto occupied = destination.filePath(QStringLiteral("Group_1.md"));
    auto options = snow_shot::presentation::ScreenshotBatchFileOptions::fromSettings(false);
    options.baseName = QStringLiteral("Group");
    std::optional<Batch::Result> result;
    Batch batch(
        std::move(options), 1, 0,
        [occupied](qsizetype, Batch::ItemReady ready) {
            ready(Batch::File{{QStringLiteral(".md"), QStringLiteral(".txt")},
                              0,
                              [occupied](const QString& primary, const auto&) {
                                  const QFileInfo file(primary);
                                  const auto companion =
                                      file.completeBaseName() + QStringLiteral(".txt");
                                  write(primary, companion.toUtf8());
                                  write(file.dir().filePath(companion),
                                        QByteArrayLiteral("companion contents"));
                                  if (file.fileName() == QStringLiteral("Group_1.md"))
                                      write(occupied, QByteArrayLiteral("existing export"));
                                  return ScreenshotExportTaskResult{};
                              }});
        },
        [&](auto exported) { result = std::move(exported); });
    batch.start(destination.path());
    waitUntil([&] { return result.has_value(); }, "publish the file group after a collision");
    require(result->succeeded == 1 && result->failed == 0 && read(occupied) == "existing export" &&
                !QFileInfo::exists(destination.filePath(QStringLiteral("Group_1.txt"))) &&
                read(destination.filePath(QStringLiteral("Group_2.md"))) == "Group_2.txt" &&
                read(destination.filePath(QStringLiteral("Group_2.txt"))) == "companion contents",
            "a collision keeps the existing file and retries both members with consistent names");
}

void run() {
    const bool nativeDialogsDisabled = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, true);
    const auto restore = qScopeGuard([nativeDialogsDisabled] {
        QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDialogsDisabled);
    });
    ExportUi ui;
    historyExports(ui);
    historyPngExportsAboveQtAllocationLimit(ui);
    pinExports(ui);
    companionFilesRollBackAndRetryTogether();
}
} // namespace history_batch_export_test
