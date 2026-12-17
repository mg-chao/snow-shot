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
#ifdef Q_OS_WIN
    export_permissions_test::configureDirectory(destination.path());
#endif
    const QString collision = destination.filePath(QStringLiteral("HistorySave_1.png"));
    write(collision, QByteArrayLiteral("existing"));
    require(!history.copyResultPngPreservingRecord(first, collision, {}).success &&
                read(collision) == QByteArrayLiteral("existing"),
            "an exclusive history writer cannot claim or remove an existing file");
    const auto interrupted = destination.filePath(QStringLiteral("interrupted.tmp"));
    bool cancelledDuringWrite = false;
    const auto cancelledCopy = history.copyResultPngPreservingRecord(first, interrupted, [&] {
        cancelledDuringWrite = QFileInfo::exists(interrupted);
        return cancelledDuringWrite;
    });
    require(!cancelledCopy.success && cancelledDuringWrite && !QFileInfo::exists(interrupted),
            "cancelling an exclusive history write removes the claimed staging file");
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
    require(QDir(destination.path()).entryList(QDir::Files | QDir::Hidden).size() == 3,
            "a corrupt history item must not leave a staging file behind");
#ifdef Q_OS_WIN
    require(export_permissions_test::fileDacl(saved) ==
                export_permissions_test::fileDacl(collision),
            "history PNG export must inherit the destination's file permissions");
#endif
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
                              [occupied](const QString& primary, const QString&, const auto&) {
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

void recordDrags() {
    using namespace snow_shot::presentation;
    IsolatedPinnedStorage isolated;
    const storage::ScreenshotSettings settings;
    const storage::PinToScreenSettings processing;
    require(settings.setAutoSaveFilenameFormat(QStringLiteral("record-drag")) &&
                settings.setImageFormat(QStringLiteral("png")) &&
                processing.setIgnoredExportImageProcessing({}),
            "configure record drags to expose the rendered pixels in PNG files");

    PinnedSelectionFixture fixture;
    auto& live = fixture.add({40, 60}, {73, 55});
    const QString liveId = live.persistenceId();
    auto& repository = storage::ApplicationStorage::instance().pinnedWindows();
    require(repository.upsert(live.persistenceSnapshot()).success,
            "save the unrotated version of the live pin in management storage");
    ScreenshotPinnedWindowTestAccess::transformForHideTest(live, false);
    auto& toClose = fixture.add({300, 60}, {105, 65});
    ScreenshotPinnedWindowTestAccess::transformForHideTest(toClose, false);
    auto saved = toClose.persistenceSnapshot();
    saved.image.fill(QColor(191, 102, 35));
    require(repository.upsert(saved).success && repository.flush().success,
            "save a different pin with a persisted transform");
    toClose.close();
    fixture.windows.pop_back();
    require(!fixture.groups.liveWindow(saved.id), "saved pin uses the repository fallback");

    ImageEditingWindow editor(ImageEditingServices{.pins = &fixture.groups});
    std::optional<bool> editorLoaded;
    QObject::connect(&editor, &ImageEditingWindow::loaded, &editor,
                     [&](bool success) { editorLoaded = success; });
    const auto editedPin = [&](const QString& id) {
        editorLoaded.reset();
        editor.presentPinnedRecord(id);
        waitUntil([&] { return editorLoaded.has_value(); }, "open the pin via Image editing");
        require(*editorLoaded, "Image editing loads the selected pin");
        return editor.document()->image();
    };
    const QImage liveImage = editedPin(liveId);
    const QImage savedImage = editedPin(saved.id);
    require(liveImage.size() == QSize(55, 73) && savedImage.size() == QSize(65, 105),
            "each pin has different source-resolution pixels from its stored preview raster");
    editor.shutdown();

    ScreenshotPinnedDragExport drag;
    int executions = 0;
    QList<QImage> expected;
    QStringList paths;
    drag.setExecutor([&](QDrag& native) {
        ++executions;
        const auto* mime = native.mimeData();
        const auto urls = mime->urls();
        require(urls.size() == expected.size() && mime->hasImage() == (expected.size() == 1) &&
                    !native.pixmap().isNull(),
                "one native drag supplies all URLs and offers image data for a single record");
        const auto samePixels = [](const QImage& actual, const QImage& reference) {
            if (actual.isNull() || actual.size() != reference.size())
                return false;
            for (int y = 0; y < actual.height(); ++y)
                for (int x = 0; x < actual.width(); ++x)
                    if (actual.pixel(x, y) != reference.pixel(x, y))
                        return false;
            return true;
        };
        if (mime->hasImage())
            require(samePixels(qvariant_cast<QImage>(mime->imageData()), expected.first()),
                    "the dragged image matches the Image editing input");
        paths.clear();
        for (qsizetype index = 0; index < urls.size(); ++index) {
            const auto path = urls[index].toLocalFile();
            auto reference = expected[index];
            if (reference.colorSpace().isValid())
                reference.convertToColorSpace(QColorSpace::SRgb);
            require(urls[index].isLocalFile() && samePixels(QImage(path), reference),
                    "staged files have the expected source pixels in selection order");
            paths.append(path);
        }
        return Qt::CopyAction;
    });
    std::optional<QString> result;
    const auto complete = [&](QString error) { result = std::move(error); };
    const auto verifyDrag = [&](HistoryExportEntries entries, QList<QImage> images) {
        result.reset();
        expected = std::move(images);
        const int before = executions;
        QObject gesture;
        startHistoryImageDrag(
            drag, std::move(entries), fixture.groups, complete, [] { return true; }, &gesture);
        waitUntil([&] { return result.has_value(); }, "finish exporting the selected records");
        require(result->isEmpty() && executions == before + 1 &&
                    QFileInfo(paths.first()).fileName() == QStringLiteral("record-drag.png"),
                "all records are exported together in one native operation");
        for (const auto& path : paths)
            require(QFileInfo::exists(path), "each dropped file survives native completion");
        if (paths.size() > 1)
            require(QFileInfo(paths[0]).dir() == QFileInfo(paths[1]).dir() &&
                        QFileInfo(paths[1]).fileName() == QStringLiteral("record-drag_1.png"),
                    "the second record gets a unique name in the same drag directory");
    };
    verifyDrag(QStringList{liveId}, {liveImage});
    verifyDrag(QStringList{saved.id}, {savedImage});
    verifyDrag(QStringList{saved.id, liveId}, {savedImage, liveImage});

    const auto first = publishHistoryImage({42, 36}, Qt::green);
    const auto second = publishHistoryImage({52, 38}, Qt::blue);
    auto& history = storage::ApplicationStorage::instance().captureHistory();
    const auto firstImage = history.loadResultImagePreservingRecord(first);
    const auto secondImage = history.loadResultImagePreservingRecord(second);
    require(firstImage && secondImage, "read the stored final history images");
    verifyDrag(QVector{second, first}, {*secondImage, *firstImage});

    const auto verifySourceBudget = [&](auto request) {
        auto& coordinator = ScreenshotExportCoordinator::shared();
        waitUntil(
            [&] {
                return coordinator.activeWorkingBytes() == 0 && coordinator.pendingJobCount() == 0;
            },
            "settle earlier exports before measuring a record load");
        QObject receiver;
        std::optional<ImageEditingRecordSource> loaded;
        const auto job =
            request(receiver, [&](ImageEditingRecordSource source) { loaded = std::move(source); });
        require(job.isValid(), "schedule the stored record load");
        // Wait for the worker without processing the GUI delivery that releases its reservation.
        QElapsedTimer elapsed;
        elapsed.start();
        while (coordinator.pendingJobCount() != 0 && elapsed.elapsed() < 5000)
            QThread::msleep(1);
        require(coordinator.pendingJobCount() == 0 && coordinator.activeWorkingBytes() > 0,
                "each stored source reserves working bytes until delivery");
        waitUntil([&] { return loaded.has_value(); }, "deliver the reserved record load");
        require(loaded->source.isValid() && loaded->error.isEmpty(),
                "the reserved record load still yields a usable image");
    };
    verifySourceBudget([&](QObject& receiver, ImageEditingRecordReady ready) {
        return requestImageEditingRecord(receiver, first, std::move(ready));
    });
    verifySourceBudget([&](QObject& receiver, ImageEditingRecordReady ready) {
        return requestImageEditingRecord(receiver, &fixture.groups, saved.id, std::move(ready));
    });

    const auto directories = [] {
        return QDir::temp().entryList({QStringLiteral("snow-shot-drag-*")}, QDir::Dirs);
    };
    {
        const auto previousDirectories = directories();
        QString collision;
        QObject gesture;
        expected = {*firstImage, *secondImage, *firstImage};
        result.reset();
        const int before = executions;
        drag.start(
            expected.size(),
            [&](QObject&, qsizetype index, ScreenshotPinnedDragExport::ItemReady ready) {
                if (index == 1) {
                    auto created = directories();
                    created.removeIf(
                        [&](const QString& name) { return previousDirectories.contains(name); });
                    require(created.size() == 1, "locate this drag's staging directory");
                    const QDir directory(QDir::temp().filePath(created.first()));
                    collision = directory.filePath(QStringLiteral("record-drag_1.png"));
                    write(collision, QByteArrayLiteral("existing file"));
                } else if (index == 2) {
                    require(read(collision) == "existing file" && QFile::remove(collision),
                            "the collision was preserved and its suffix is now free again");
                }
                ready(std::make_shared<ScreenshotExportArtifact>(
                          ScreenshotExportSource::fromImage(expected.at(index))),
                      {});
                return ScreenshotExportJobHandle{};
            },
            complete, [] { return true; }, &gesture);
        waitUntil([&] { return result.has_value(); }, "finish the drag after a filename collision");
        require(
            result->isEmpty() && executions == before + 1 && paths.size() == 3 &&
                QFileInfo(paths[1]).fileName() == QStringLiteral("record-drag_2.png") &&
                QFileInfo(paths[2]).fileName() == QStringLiteral("record-drag_3.png"),
            "the next file starts after the published suffix, even when an earlier one is free");
    }

    const auto secondPath = history.revealPath(second.id);
    require(secondPath && QFile::remove(*secondPath), "make the second final image unreadable");
    const auto retained = directories();
    const int before = executions;
    bool stagedFirst = false;
    result.reset();
    QObject gesture;
    startHistoryImageDrag(
        drag, QVector{first, second}, fixture.groups, complete,
        [&] {
            for (const auto& name : directories()) {
                if (!retained.contains(name)) {
                    stagedFirst = QFileInfo::exists(
                        QDir::temp().filePath(name + QStringLiteral("/record-drag.png")));
                }
            }
            return true;
        },
        &gesture);
    waitUntil([&] { return result.has_value(); }, "report a failure from the second drag item");
    require(stagedFirst && !result->isEmpty() && executions == before &&
                directories() == retained && history.records().contains(second),
            "a failed final image cancels the whole drag, cleans its files and preserves history");

    ScreenshotPinnedDragExport::ItemReady delayed;
    auto press = std::make_unique<QObject>();
    result.reset();
    drag.start(
        2,
        [&](QObject&, qsizetype index, ScreenshotPinnedDragExport::ItemReady ready) {
            if (index == 0)
                ready(std::make_shared<ScreenshotExportArtifact>(
                          ScreenshotExportSource::fromImage(*firstImage)),
                      {});
            else
                delayed = std::move(ready);
            return ScreenshotExportJobHandle{};
        },
        complete, [] { return true; }, press.get());
    waitUntil([&] { return bool(delayed); }, "wait for the second item after staging the first");
    press.reset();
    delayed(
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImage(*firstImage)),
        {});
    require(!drag.busy() && !result.has_value() && executions == before &&
                directories() == retained,
            "releasing the gesture discards the staged file and retires the late item");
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
