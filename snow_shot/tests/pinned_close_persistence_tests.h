// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

namespace pinned_close_persistence_tests {
using namespace snow_shot;
using Access = ScreenshotPinnedWindowTestAccess;
using Intent = storage::PinnedWindowCloseIntent;

void pendingImageSave(Intent intent, bool keepHistory) {
    IsolatedPinnedStorage isolated;
    auto& store = storage::ApplicationStorage::instance();
    auto& repository = store.pinnedWindows();
    auto policy = repository.policy();
    policy.enabled = keepHistory;
    policy.keepPermanently = false;
    policy.maxEntries = 1;
    const storage::PinToScreenSettings settings;
    require(repository.setPolicy(policy).success && settings.setAutomaticTextRecognition(false) &&
                settings.setConfirmBeforeClosingWindow(false),
            "configure pending close persistence");
    auto* screen = QGuiApplication::primaryScreen();
    const auto seed = savedPinnedRecord(*screen, 1.0, {160, 120}, 100.0, {50, 50});
    if (intent == Intent::Close && keepHistory)
        require(repository.upsert(seed).success && repository.markClosed(seed.id).success &&
                    repository.flush().success,
                "fill the one-entry history before closing a new pin");
    presentation::PinnedWindowGroupManager groups(&repository);
    ScreenshotSelectionExportUiServices services(nullptr, nullptr, nullptr, {}, {}, &groups);
    const auto other = groups.createGroup(QStringLiteral("Other"));
    require(other.has_value(), "create a second group");

    // Block encoding, but let the first frame and the close command run normally.
    auto& coordinator = ScreenshotExportCoordinator::shared();
    QObject receiver;
    const auto started = std::make_shared<QSemaphore>();
    const auto gate = std::make_shared<QSemaphore>();
    auto unblock = qScopeGuard([gate] { gate->release(); });
    // An estimate above the queue budget admits this job alone, independently
    // of the thread count. Pump earlier completions until it has the lease.
    require(coordinator
                .submit(
                    &receiver, ScreenshotExportCoordinator::Priority::Foreground,
                    [started, gate](const ScreenshotExportCancellation&) {
                        started->release();
                        gate->acquire();
                        return ScreenshotExportTaskResult{};
                    },
                    [](ScreenshotExportTaskResult) {}, std::numeric_limits<qint64>::max())
                .isValid(),
            "hold export admission until close");
    translation_tests::waitUntil([&] { return started->available() > 0; },
                                 "pause PNG encoding before presentation");
    bool presented = false;
    require(services.presentPinnedImage(seed.image, screen, seed.nativeGeometry, seed.image.size(),
                                        {}, {}, 1.0, {}, {},
                                        [&](bool success, QImage) { presented = success; }),
            "present the pending image");
    translation_tests::waitUntil([&] { return presented; }, "publish the first frame");
    require(groups.liveWindows().size() == 1, "one pending pin is open");
    QPointer<ScreenshotPinnedWindow> pin = groups.liveWindows().front();
    const auto id = pin->persistenceId();
    require(
        repository.summary(id) && repository.summary(id)->pending &&
            !Access::applyAnnotationTransaction(
                 *pin, R"({"version":1,"operations":[{"type":"rectangle","bounds":[5,10,17,15]}]})")
                 .isEmpty(),
        "annotate before the first PNG is saved");
    const auto drawing = pin->persistenceSnapshot().canvasSession;
    const bool retain = intent == Intent::Preserve || keepHistory;
    int signalsReceived = 0;
    QObject::connect(pin, &ScreenshotPinnedWindow::closingForPersistence, &receiver,
                     [&](const auto& state, Intent actual) {
                         ++signalsReceived;
                         require(actual == intent && state.id == id,
                                 "publish the closing pin's identity and intent");
                         if (retain)
                             require(state.canvasSession == drawing, "finalize the last edit");
                         else
                             require(state.canvasSession.isEmpty() && state.image.isNull() &&
                                         state.nativeGeometry.isNull() && !repository.summary(id),
                                     "discard a pending pin before publishing only its identity");
                     });

    if (intent == Intent::Preserve)
        require(groups.setActiveGroup(*other), "switch groups with a pending save");
    else
        require(pin->automationAction(QStringLiteral("close")), "close before first save");
    require(pin && !pin->isVisible() && signalsReceived == 1,
            "publish the final state synchronously before returning to Qt");
    require(bool(pin->findChild<SnowCanvasWidget*>()) == (intent == Intent::Close),
            "group switching has released the canvas, user Close still awaits its Qt event");
    const auto closedRevision = repository.revision();
    gate->release();
    unblock.dismiss();

    // Deliver just the export callbacks. This keeps the shell alive and leaves
    // the queued user close untouched, even on a very fast machine.
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < 5000) {
        QCoreApplication::sendPostedEvents(&coordinator, QEvent::MetaCall);
        const auto summary = repository.summary(id);
        if ((!summary || !summary->pending) && coordinator.pendingJobCount() == 0)
            break;
        QThread::yieldCurrentThread();
    }
    require(pin && signalsReceived == 1, "only the source save has been delivered");
    if (retain) {
        require(repository.flush().success, "flush the late source save");
        storage::PinnedWindowRepository reader(store.configurationDirectory(), false);
        const auto saved = reader.loadRecord(id);
        require(saved && !drawing.isEmpty() && saved->canvasSession == drawing &&
                    saved->ignored == (intent == Intent::Close),
                "the late PNG preserves the final drawing and lifecycle on disk");
        if (intent == Intent::Close)
            translation_tests::waitUntil([&] { return !repository.summary(seed.id); },
                                         "enforce retention after the pending pin commits");
    } else {
        require(!repository.summary(id) && !Access::persistenceEnabled(*pin) &&
                    repository.revision() == closedRevision,
                "late encoding cannot write to a discarded reservation");
    }
    require(processUntilDeleted(pin, 2000) && signalsReceived == 1,
            "Qt teardown must not publish the close again");
}

void closeDuringSelectionMove() {
    const storage::PinToScreenSettings settings;
    const bool previous = settings.confirmBeforeClosingWindow();
    const auto restore =
        qScopeGuard([&] { static_cast<void>(settings.setConfirmBeforeClosingWindow(previous)); });
    require(settings.setConfirmBeforeClosingWindow(false), "close selection without a modal");

    PinnedSelectionFixture fixture;
    auto& first = fixture.add({40, 60});
    auto& second = fixture.add({250, 180});
    fixture.selection.selectAll({&first, &second});
    const auto a = first.persistenceSnapshot();
    const auto b = second.persistenceSnapshot();
    const auto original = first.currentNativeGeometry();
    const QPointF press = first.mapToGlobal(first.rect().center());
    require(fixture.selection.beginGeometry(&first, press), "start a shared move");
    fixture.selection.updateGeometry(press + QPointF(25, 17));
    require(first.currentNativeGeometry() != original, "move the selection before closing");
    Access::confirmClose(first);
    const auto savedA = fixture.repository.loadRecord(a.id);
    const auto savedB = fixture.repository.loadRecord(b.id);
    require(!fixture.selection.geometryActive() && savedA && savedB && savedA->ignored &&
                savedB->ignored && savedA->nativeGeometry == a.nativeGeometry &&
                savedB->nativeGeometry == b.nativeGeometry,
            "the entire selection closes with its last settled placement");
}

void destroyAcrossOwners() {
    const storage::PinToScreenSettings settings;
    const bool previous = settings.confirmBeforeDestroyingWindow();
    const auto restore = qScopeGuard(
        [&] { static_cast<void>(settings.setConfirmBeforeDestroyingWindow(previous)); });
    require(settings.setConfirmBeforeDestroyingWindow(false), "destroy displayed pins directly");
    PinnedSelectionFixture first;
    PinnedSelectionFixture second;
    PinnedSelectionFixture rejected;
    auto& a = first.add({40, 60});
    auto& b = second.add({200, 60});
    auto& c = second.add({360, 60});
    auto& d = rejected.add({520, 60});
    first.selection.selectAll({&a});
    second.selection.selectAll({&b, &c});
    rejected.selection.selectAll({&d});
    rejected.rejectRemoval = true;
    const auto revision = second.selection.selectionRevision();
    first.selection.destroyDisplayedWindows(&a, {&a, &b, &c, &d});
    require(first.removalAttempts == 1 && second.removalAttempts == 1 &&
                rejected.removalAttempts == 1 && !a.isVisible() && !b.isVisible() &&
                !c.isVisible() && d.isVisible() && rejected.selection.isSelected(&d) &&
                second.selection.selectionRevision() == revision + 1 &&
                second.selection.selectedCount() == 0,
            "each owner removes and deselects its accepted pins once");
    require(!d.automationAction(QStringLiteral("destroy")) && d.isVisible(),
            "a direct destroy reports a rejected repository operation");
}

void closeAcrossRetentionPolicies() {
    const storage::PinToScreenSettings settings;
    const bool previous = settings.confirmBeforeClosingWindow();
    const auto restore =
        qScopeGuard([&] { static_cast<void>(settings.setConfirmBeforeClosingWindow(previous)); });
    require(settings.setConfirmBeforeClosingWindow(true), "confirm the displayed Close command");

    PinnedSelectionFixture retained;
    PinnedSelectionFixture discarded;
    PinnedSelectionFixture rejected;
    auto& a = retained.add({40, 60});
    auto& b = discarded.add({200, 60});
    auto& c = discarded.add({360, 60});
    auto& d = rejected.add({520, 60});
    discarded.selection.selectAll({&b, &c});
    rejected.selection.selectAll({&d});
    pinned_batch_test::action(a, "CloseAction").trigger();
    auto* modal =
        a.findChild<adqt::widgets::AdModal*>(QStringLiteral("screenshotPinnedCloseConfirmation"));
    require(modal && modal->isOpen(), "wait for confirmation before resolving retention");

    auto policy = discarded.repository.policy();
    policy.enabled = false;
    require(discarded.repository.setPolicy(policy).success &&
                rejected.repository.setPolicy(policy).success,
            "disable retention in two stores before accepting Close");
    rejected.rejectRemoval = true;
    modal->accept();
    const auto saved = retained.repository.summary(a.persistenceId());
    require(!a.isVisible() && retained.closeBatches == 1 && saved && saved->ignored,
            "the retaining store saves the closed window");
    require(!b.isVisible() && !c.isVisible() && discarded.closeBatches == 0 &&
                discarded.removalAttempts == 1 && discarded.selection.selectedCount() == 0 &&
                !discarded.repository.summary(b.persistenceId()) &&
                !discarded.repository.summary(c.persistenceId()),
            "the other store removes both selected windows in one operation");
    require(d.isVisible() && !Access::closing(d) && Access::persistenceEnabled(d) &&
                rejected.removalAttempts == 1 && rejected.selection.isSelected(&d) &&
                rejected.repository.summary(d.persistenceId()) && rejected.closeBatches == 0,
            "a rejected removal leaves the window and selection intact");
    const auto* messages = adqt::widgets::AdMessageService::instance(&d);
    require(messages && messages->count() == 1, "report the rejection on the remaining pin");
    const auto* error = messages->findChild<adqt::widgets::AdMessageHandle*>();
    require(error && error->content() == ScreenshotPinnedWindow::tr(
                                             "Could not close %n pinned window(s)", nullptr, 1),
            "report the failed Close with the affected store's count");
}

void oversizedDrawing() {
    QTemporaryDir directory;
    storage::PinnedWindowRepository repository(directory.path(), true, 30000);
    auto config = cachedOcrPinConfig(nullptr);
    config.persistenceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    config.closePersistence = std::make_shared<ScreenshotPinnedWindow::ClosePersistence>();
    config.closePersistence->retainClosedWindows = [&] { return repository.policy().enabled; };
    config.closePersistence->remove = [&](const auto& ids) {
        return repository.removeMany(ids).success;
    };
    config.closePersistence->close = [&](const auto& records) {
        require(repository.closeWindowsDeferred(records).success, "save the final drawing");
    };
    config.persistenceWriter = [&](const auto& record) {
        require(repository.upsert(record).success, "save the current drawing");
    };
    QJsonArray shapes;
    for (int i = 0; i < 256; ++i) {
        shapes.append(QJsonObject{{"type", "rectangle"},
                                  {"bounds", QJsonArray{(i * 13) % 132, (i * 67) % 90, 10, 10}}});
    }
    const auto edit = QJsonDocument(QJsonObject{{"version", 1}, {"operations", shapes}})
                          .toJson(QJsonDocument::Compact);
    const auto draw = [&](SnowCanvasRuntime& runtime, int batches) {
        for (int i = 0; i < batches; ++i)
            require(!runtime.applyAnnotationTransaction(edit).isEmpty(), "extend the drawing");
    };

    ScreenshotPinnedWindow window;
    window.setAttribute(Qt::WA_DeleteOnClose, false);
    require(window.present(config), "present a pin for a large drawing");
    auto& runtime = Access::drawingRuntime(window);
    draw(runtime, 1);
    Access::persistNow(window);
    require(repository.flush().success && repository.loadRecord(config.persistenceId),
            "the original drawing is saved");
    draw(runtime, 59);
    const auto committed = runtime.serializeDocumentSnapshot();
    require(runtime.serializeDocumentSession().isEmpty() && !committed.isEmpty(),
            "history exceeds the session limit while the current drawing still fits");
    Access::confirmClose(window);
    require(!window.isVisible() && repository.flush().success, "close with oversize history");
    QCoreApplication::sendPostedEvents(&window, QEvent::MetaCall);
    storage::PinnedWindowRepository reader(directory.path(), false);
    const auto saved = reader.loadRecord(config.persistenceId);
    require(saved && saved->ignored && saved->canvasSession == committed,
            "reopen the committed drawing without oversized undo history");

    ScreenshotPinnedWindow restored;
    restored.setAttribute(Qt::WA_DeleteOnClose, false);
    config.initialCanvasSession = saved->canvasSession;
    require(repository.markRestored(config.persistenceId).success && restored.present(config),
            "restore a large drawing to continue editing");
    auto& larger = Access::drawingRuntime(restored);
    draw(larger, 60);
    require(larger.serializeDocumentSnapshot().isEmpty(),
            "even the committed drawing exceeds the size limit");
    const auto revision = repository.revision();
    Access::persistNow(restored);
    require(!restored.requestHide(), "reject Hide when the drawing cannot be saved");
    Access::confirmClose(restored);
    require(restored.isVisible() && !Access::closing(restored) &&
                repository.revision() == revision &&
                repository.loadRecord(config.persistenceId)->canvasSession == committed,
            "autosave and Close keep the pin usable and preserve the last good drawing");

    ScreenshotPinnedWindow discard;
    discard.setAttribute(Qt::WA_DeleteOnClose, false);
    auto copy = config;
    copy.persistenceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    copy.initialCanvasSession.clear();
    require(discard.present(copy) &&
                Access::drawingRuntime(discard).cloneDocumentSessionFrom(larger) &&
                discard.requestDestroy(),
            "explicit discard does not serialize an oversized drawing");

    auto policy = repository.policy();
    policy.enabled = false;
    require(repository.setPolicy(policy).success && repository.summary(config.persistenceId),
            "disable retention while the oversized drawing is open");
    require(!restored.requestHide(), "Hide still needs a restorable drawing without history");
    Access::confirmClose(restored);
    const auto identity = restored.persistenceSnapshot();
    require(!restored.isVisible() && Access::closing(restored) &&
                identity.id == config.persistenceId && identity.canvasSession.isEmpty() &&
                identity.image.isNull() && !repository.summary(config.persistenceId) &&
                repository.flush().success,
            "Close without history removes the oversized pin using only its identity");
    storage::PinnedWindowRepository afterClose(directory.path(), false);
    require(!afterClose.summary(config.persistenceId),
            "the discarded drawing stays removed on disk");
}

void run() {
    pendingImageSave(Intent::Preserve, true);
    pendingImageSave(Intent::Preserve, false);
    pendingImageSave(Intent::Close, true);
    pendingImageSave(Intent::Close, false);
    closeDuringSelectionMove();
    destroyAcrossOwners();
    closeAcrossRetentionPolicies();
    oversizedDrawing();
}
} // namespace pinned_close_persistence_tests
