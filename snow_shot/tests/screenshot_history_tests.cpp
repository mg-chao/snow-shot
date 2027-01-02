#include "physical_key_test_support.h"
#include "widgets/detail/window_modality.h"
#include "../src/presentation/recording/screenshotrecordingworkflow.h"
#include <QLineEdit>
#include <QWheelEvent>
#include "snow_shot/image/screenshotregionpoints.h"
#include "snow_shot/presentation/screenshotselectorworkflow.h"
#include "snow_shot/presentation/screenshotregionpreferences.h"
#include "snow_shot/shortcuts/screenshotregiontypeshortcut.h"
#include "snow_shot/presentation/screenshothistoryservice.h"
#include "snow_shot/presentation/screenshotshortcuthints.h"
#include "snow_shot/shortcuts/annotationoptionshortcut.h"
#include "snow_shot/presentation/directcapturehistory.h"
#include "snowimageqtcodec.h"

#include "snow_shot/presentation/screenshotcapturestate.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotoverlayinputhandler.h"
#include "snow_shot/presentation/screenshotoverlayinteractionadapter.h"
#include "snow_shot/presentation/screenshotoverlayshortcutcontroller.h"
#include "snow_shot/presentation/globalshortcuttypes.h"
#include "snow_shot/presentation/screenshotselectionmodel.h"
#include "snow_shot/presentation/screenshotshortcutexitconfirmation.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/settingsadapters.h"

#include "snow_draw_qt/snow_canvas_runtime.h"
#include "snow_draw_qt/snow_canvas_path_geometry.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include "widgets/modal.h"

#include <QApplication>
#include <QMouseEvent>
#include <QUuid>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QPainterPath>
#include <QShortcut>
#include <QScopeGuard>
#include <QTabletEvent>
#include <QTranslator>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QVector>
#include <QWidget>
#include <QWindow>

#include <cstdlib>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <limits>
#include <mutex>
#include <optional>
#include <utility>

namespace storage = snow_shot::storage;

class ScreenshotHistoryServiceTestAccess {
  public:
    static const QVector<storage::CaptureHistoryRecord>&
    records(const ScreenshotHistoryService& history) {
        return history.m_entries;
    }

    static std::size_t pendingWrites(const ScreenshotHistoryService& history) {
        return history.m_pendingWrites.size();
    }

    static std::shared_future<storage::CaptureHistoryPublishResult>
    lastWrite(const ScreenshotHistoryService& history) {
        return history.m_pendingWrites.back().result;
    }
};

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

QWheelEvent wheelInput(QPoint angles, QPoint pixels = {}) {
    return QWheelEvent({}, {}, pixels, angles, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
                       false);
}

bool dispatchShortcut(QWidget& receiver, Qt::Key key,
                      Qt::KeyboardModifiers modifiers = Qt::NoModifier, bool autoRepeat = false) {
    PhysicalKeyEvent shortcutOverride(QEvent::ShortcutOverride, key, modifiers, QString(),
                                      autoRepeat);
    shortcutOverride.setAccepted(false);
    QCoreApplication::sendEvent(&receiver, &shortcutOverride);

    PhysicalKeyEvent keyPress(QEvent::KeyPress, key, modifiers, QString(), autoRepeat);
    keyPress.setAccepted(false);
    QCoreApplication::sendEvent(&receiver, &keyPress);
    return keyPress.isAccepted();
}

bool dispatchShortcutRelease(QWidget& receiver, Qt::Key key,
                             Qt::KeyboardModifiers modifiers = Qt::NoModifier,
                             bool autoRepeat = false) {
    PhysicalKeyEvent keyRelease(QEvent::KeyRelease, key, modifiers, QString(), autoRepeat);
    keyRelease.setAccepted(false);
    QCoreApplication::sendEvent(&receiver, &keyRelease);
    return keyRelease.isAccepted();
}

ScreenshotHistoryEntry takeSnapshot(std::optional<ScreenshotHistoryEntry> snapshot,
                                    const char* message) {
    if (!snapshot.has_value()) {
        std::cerr << message << '\n';
        std::exit(1);
    }
    return std::move(*snapshot);
}

bool equalPixels(const QImage& left, const QImage& right) {
    if (left.size() != right.size())
        return false;
    const auto a = left.convertToFormat(QImage::Format_RGBA8888);
    const auto b = right.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < a.height(); ++y) {
        if (std::memcmp(a.constScanLine(y), b.constScanLine(y),
                        static_cast<size_t>(a.width()) * 4) != 0)
            return false;
    }
    return true;
}

void waitForNavigation(ScreenshotHistoryService& history, const char* timeoutMessage) {
    QElapsedTimer timer;
    timer.start();
    while (history.navigationInProgress() && timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(1);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    require(!history.navigationInProgress(), timeoutMessage);
}

void validationWorkersRetireAndRestart() {
    struct Lifecycle {
        std::mutex mutex;
        std::condition_variable changed;
        int starts = 0;
        int exits = 0;
        int maximumLive = 0;
    };
    struct ExitNotice {
        std::shared_ptr<Lifecycle> lifecycle;
        ~ExitNotice() {
            {
                const std::lock_guard lock(lifecycle->mutex);
                ++lifecycle->exits;
            }
            lifecycle->changed.notify_all();
        }
    };
    class ObservedRepository final : public storage::CaptureHistoryRepository {
      public:
        explicit ObservedRepository(std::shared_ptr<Lifecycle> lifecycle)
            : m_lifecycle(std::move(lifecycle)) {}
        QVector<storage::CaptureHistoryRecord> records() const override {
            const std::lock_guard lock(m_mutex);
            return m_records;
        }
        storage::CaptureHistoryUsage usage() const override {
            return {};
        }
        storage::CaptureHistoryPolicy policy() const override {
            return {};
        }
        std::shared_future<storage::CaptureHistoryPublishResult>
        publish(storage::CaptureHistoryDraft draft) override {
            thread_local std::unique_ptr<ExitNotice> exitNotice;
            if (!exitNotice) {
                exitNotice = std::make_unique<ExitNotice>(m_lifecycle);
                const std::lock_guard lock(m_lifecycle->mutex);
                ++m_lifecycle->starts;
                m_lifecycle->maximumLive =
                    std::max(m_lifecycle->maximumLive, m_lifecycle->starts - m_lifecycle->exits);
            }
            storage::CaptureHistoryRecord record;
            record.id = draft.id;
            record.createdUtc = draft.createdUtc;
            record.canvasBounds = draft.canvasBounds;
            record.selection = draft.selection;
            {
                const std::lock_guard lock(m_mutex);
                m_records.push_back(record);
            }
            std::promise<storage::CaptureHistoryPublishResult> promise;
            promise.set_value({storage::StorageResult::ok(), record});
            return promise.get_future().share();
        }
        std::optional<storage::CaptureHistoryPayload>
        load(const storage::CaptureHistoryRecord&) const override {
            return {};
        }
        std::optional<storage::CaptureHistoryAssetSet>
        displayAssets(const storage::CaptureHistoryRecord&) const override {
            return {};
        }
        std::optional<QImage> loadResultImage(const storage::CaptureHistoryRecord&) const override {
            return {};
        }
        std::optional<storage::PreparedPngImage>
        loadResultPng(const storage::CaptureHistoryRecord&) const override {
            return {};
        }
        void reportReadFailure(const storage::CaptureHistoryRecord&, const QString&) override {}
        std::shared_future<storage::StorageResult> toggleFavorite(const QString&) override {
            return ready();
        }
        std::shared_future<storage::StorageResult> remove(const QString&) override {
            return ready();
        }
        std::shared_future<storage::StorageResult> removeMany(QVector<QString>) override {
            return ready();
        }
        std::shared_future<storage::StorageResult>
        updatePolicy(storage::CaptureHistoryPolicy) override {
            return ready();
        }
        std::shared_future<storage::StorageResult> requestClear(std::optional<quint64>) override {
            return ready();
        }
        void drain() override {}
        QString lastError() const override {
            return {};
        }

      private:
        static std::shared_future<storage::StorageResult> ready() {
            std::promise<storage::StorageResult> promise;
            promise.set_value(storage::StorageResult::ok());
            return promise.get_future().share();
        }
        std::shared_ptr<Lifecycle> m_lifecycle;
        mutable std::mutex m_mutex;
        QVector<storage::CaptureHistoryRecord> m_records;
    };

    const auto lifecycle = std::make_shared<Lifecycle>();
    ObservedRepository repository(lifecycle);
    ScreenshotDisplaySession displays;
    CapturedDisplayModel source;
    source.stableId = QStringLiteral("validation-worker");
    source.canvasRect = QRect(0, 0, 16, 16);
    source.imageSourceCanvasRect = source.canvasRect;
    source.logicalRect = QRect(0, 0, 16, 16);
    source.physicalRect = QRect(0, 0, 16, 16);
    source.image = QImage(16, 16, QImage::Format_RGBA8888);
    source.image.fill(Qt::blue);
    source.active = true;
    displays.appendDisplay(std::move(source));
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(0, 0, 16, 16));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;
    {
        ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent},
                                         repository);
        for (int cycle = 1; cycle <= 2; ++cycle) {
            history.commit(
                takeSnapshot(history.snapshotCurrent(true), "validation worker snapshot failed"));
            history.drainPendingWrites();
            require(repository.records().size() == cycle,
                    "validation worker restart lost an accepted publication");
            std::unique_lock lock(lifecycle->mutex);
            require(lifecycle->changed.wait_for(lock, std::chrono::seconds(7),
                                                [&]() { return lifecycle->exits == cycle; }),
                    "idle history validation worker did not actually terminate");
            require(lifecycle->starts == cycle && lifecycle->maximumLive == 1,
                    "history validation worker restart overlapped or duplicated workers");
        }
        history.commit(takeSnapshot(history.snapshotCurrent(true),
                                    "shutdown validation worker snapshot failed"));
    }
    require(repository.records().size() == 3,
            "shutdown abandoned an accepted validation job after idle restart");
    const std::lock_guard lock(lifecycle->mutex);
    require(lifecycle->starts == 3 && lifecycle->exits == 3 && lifecycle->maximumLive == 1,
            "shutdown did not finish the restarted validation worker");
}

QImage solidImage(const QSize& size, QRgb color) {
    QImage image(size, QImage::Format_RGBA8888);
    image.fill(color);
    return image;
}

QDir historyDirectory(const QString& configurationDirectory) {
    return QDir(QDir(configurationDirectory).filePath(QStringLiteral("capture_history/records")));
}

CapturedDisplayModel display(QString stableId, QString name, QRect canvasRect, QImage image) {
    CapturedDisplayModel result;
    result.stableId = std::move(stableId);
    result.name = std::move(name);
    result.physicalRect = canvasRect;
    result.canvasRect = canvasRect;
    result.imageSourceCanvasRect = canvasRect;
    result.logicalRect = canvasRect;
    result.image = std::move(image);
    result.active = true;
    return result;
}

struct HistoryMetadataFixture {
    ScreenshotDisplaySession displays;
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    ScreenshotInteractionState interaction;
    ScreenshotIntelligentSelectionModel intelligent;

    HistoryMetadataFixture() {
        displays.appendDisplay(display(QStringLiteral("metadata"), QStringLiteral("Metadata"),
                                       QRect(0, 0, 16, 16),
                                       solidImage(QSize(16, 16), qRgb(10, 20, 30))));
        selection.setSelectionRect(QRectF(0, 0, 16, 16));
        interaction.enterOverlayVisible(false);
    }

    ScreenshotHistoryServiceContext context() {
        return {displays, runtime, selection, interaction, intelligent};
    }
};

void waitForHistoryWrites(ScreenshotHistoryService& history, std::size_t expected,
                          const char* message) {
    QElapsedTimer timer;
    timer.start();
    while (ScreenshotHistoryServiceTestAccess::pendingWrites(history) != expected &&
           timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(1);
    }
    require(ScreenshotHistoryServiceTestAccess::pendingWrites(history) == expected, message);
}

void idlePublicationsReconcileRepositoryLimits(const QString& root) {
    storage::CaptureHistoryRepositoryOptions options;
    options.policy.maxEntries = 3;
    auto repository = storage::makeCaptureHistoryRepository(root, std::move(options));
    HistoryMetadataFixture fixture;
    ScreenshotHistoryService history(fixture.context(), *repository);
    const auto started = QDateTime::currentDateTimeUtc();
    for (int cycle = 0; cycle < 20; ++cycle) {
        auto entry = takeSnapshot(history.snapshotCurrent(true), "metadata snapshot failed");
        entry.createdUtc = started.addMSecs(cycle);
        history.commit(std::move(entry));
        history.resetCaptureNavigation();
        waitForHistoryWrites(history, 0, "idle history did not reap its completed publication");
        const auto persisted = repository->records();
        const auto& metadata = ScreenshotHistoryServiceTestAccess::records(history);
        require(persisted.size() == std::min(cycle + 1, 3),
                "repository did not enforce its history limit");
        require(metadata.size() == persisted.size(),
                "idle history retained metadata pruned by the repository");
        for (qsizetype index = 0; index < persisted.size(); ++index) {
            require(metadata[index].id == persisted[index].id,
                    "idle history metadata diverged from the repository");
        }
    }
}

void rejectedPublicationsPreservePendingMetadata(const QString& root) {
    std::mutex gateMutex;
    std::condition_variable gateChanged;
    bool entered = false;
    bool released = false;
    storage::CaptureHistoryRepositoryOptions options;
    options.policy.maxEntries = 1;
    options.operationObserved = [&](storage::CaptureHistoryOperation operation) {
        if (operation != storage::CaptureHistoryOperation::WorkerStarted)
            return;
        std::unique_lock lock(gateMutex);
        entered = true;
        gateChanged.notify_all();
        require(gateChanged.wait_for(lock, std::chrono::seconds(5), [&]() { return released; }),
                "history publication gate was not released");
    };
    auto repository = storage::makeCaptureHistoryRepository(root, std::move(options));
    HistoryMetadataFixture fixture;
    ScreenshotHistoryService history(fixture.context(), *repository);
    QVector<QString> accepted;
    auto commit = [&]() {
        auto entry =
            takeSnapshot(history.snapshotCurrent(true), "pending metadata snapshot failed");
        const auto id = entry.id;
        history.commit(std::move(entry));
        return id;
    };
    accepted.push_back(commit());
    {
        std::unique_lock lock(gateMutex);
        require(gateChanged.wait_for(lock, std::chrono::seconds(5), [&]() { return entered; }),
                "history publication did not reach its gate");
    }
    accepted.push_back(commit());
    accepted.push_back(commit());
    const QString rejected = commit();
    waitForHistoryWrites(history, 3, "rejected history placeholder survived while idle");
    const auto& metadata = ScreenshotHistoryServiceTestAccess::records(history);
    require(metadata.size() == 3, "refresh lost pending history metadata");
    for (const auto& record : metadata) {
        require(record.id != rejected && accepted.contains(record.id),
                "refresh retained a rejected record or discarded an accepted placeholder");
    }
    {
        const std::lock_guard lock(gateMutex);
        released = true;
    }
    gateChanged.notify_all();
    waitForHistoryWrites(history, 0, "accepted history publications did not settle");
    require(repository->records().size() == 1 &&
                ScreenshotHistoryServiceTestAccess::records(history).size() == 1,
            "completed history metadata did not follow repository pruning");
}

void failedPublicationsReleaseMetadata(const QString& root) {
    HistoryMetadataFixture fixture;
    {
        ScreenshotHistoryService history(fixture.context(),
                                         QDir(root).filePath(QStringLiteral("validation")));
        auto entry =
            takeSnapshot(history.snapshotCurrent(true), "invalid metadata snapshot failed");
        entry.canvasHistory = QByteArrayLiteral("invalid canvas history");
        history.commit(std::move(entry));
        waitForHistoryWrites(history, 0, "failed validation was not reaped while idle");
        require(ScreenshotHistoryServiceTestAccess::records(history).isEmpty(),
                "failed validation retained its history placeholder");
    }
    {
        storage::CaptureHistoryRepositoryOptions options;
        options.writeAvailable = false;
        auto repository = storage::makeCaptureHistoryRepository(
            QDir(root).filePath(QStringLiteral("publication")), std::move(options));
        ScreenshotHistoryService history(fixture.context(), *repository);
        history.commit(
            takeSnapshot(history.snapshotCurrent(true), "unavailable publication snapshot failed"));
        waitForHistoryWrites(history, 0, "failed publication was not reaped while idle");
        require(ScreenshotHistoryServiceTestAccess::records(history).isEmpty(),
                "failed publication retained its history placeholder");
    }
}

void historyDestructionDiscardsQueuedCompletion(const QString& root) {
    auto repository = storage::makeCaptureHistoryRepository(root);
    HistoryMetadataFixture fixture;
    {
        ScreenshotHistoryService history(fixture.context(), *repository);
        history.commit(takeSnapshot(history.snapshotCurrent(true), "shutdown snapshot failed"));
        require(ScreenshotHistoryServiceTestAccess::lastWrite(history).get().storage.success,
                "shutdown publication failed");
        // Do not deliver the queued completion until its receiver has been destroyed.
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    require(repository->records().size() == 1,
            "history destruction abandoned a completed publication");
}

void historyNavigationSurvivesIdlePublication(const QString& root, int maximumEntries) {
    storage::CaptureHistoryRepositoryOptions options;
    options.policy.maxEntries = maximumEntries;
    auto repository = storage::makeCaptureHistoryRepository(root, std::move(options));
    HistoryMetadataFixture fixture;
    ScreenshotHistoryService history(fixture.context(), *repository);
    const auto started = QDateTime::currentDateTimeUtc();
    const QImage originalImage = fixture.displays.displayAt(0).image;
    auto original =
        takeSnapshot(history.snapshotCurrent(true), "navigation metadata snapshot failed");
    original.createdUtc = started;
    const auto originalId = original.id;
    history.commit(std::move(original));
    waitForHistoryWrites(history, 0, "navigation metadata publication did not settle");

    const QImage liveImage = solidImage(QSize(16, 16), qRgb(40, 50, 60));
    fixture.displays.displayAt(0).image = liveImage;
    // A contained region leaves the outline unchanged, but is still a separate edit target.
    auto& selection = fixture.selection;
    selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
    selection.setSelectionRect(QRect(4, 4, 8, 8));
    selection.commitRegionOperation();
    fixture.interaction.confirmSelection();
    const auto inner = selection.regionAt(QPoint(8, 8));
    const auto outer = selection.regionAt(QPoint(1, 1));
    selection.setLayoutCompaction({true, 2});
    const auto revision = selection.changeRevision();
    const QRect viewport(2, 4, 10, 10);
    const auto scrolling =
        takeSnapshot(history.snapshotCurrent(true, viewport), "scrolling metadata snapshot failed");
    require(scrolling.scrolling && scrolling.selection.selection == viewport &&
                !scrolling.selection.region && !scrolling.selection.layoutCompaction.enabled &&
                selection.changeRevision() == revision,
            "full history records a plain scrolling viewport and preserves the live model");
    require(history.navigateToRecord(originalId), "could not browse original history record");
    waitForNavigation(history, "original history record navigation timed out");
    require(!selection.multiRegionEditing(), "a history record inherited the live regions");
    auto newer = takeSnapshot(history.snapshotCurrent(true), "newer navigation snapshot failed");
    newer.createdUtc = started.addMSecs(1);
    const QImage newerImage = solidImage(QSize(16, 16), qRgb(70, 80, 90));
    newer.displays.front().image = newerImage;
    history.commit(std::move(newer));
    waitForHistoryWrites(history, 0, "newer navigation publication did not settle");
    require(equalPixels(fixture.displays.displayAt(0).image, originalImage),
            "metadata reconciliation replaced the displayed history snapshot");
    require(repository->records().size() == std::min(maximumEntries, 2),
            "navigation repository did not enforce its history limit");
    require(!history.navigatePrevious(), "displayed oldest history moved past its boundary");
    require(history.navigateNext(), "displayed history skipped the retained newer record");
    waitForNavigation(history, "retained newer record navigation timed out");
    require(equalPixels(fixture.displays.displayAt(0).image, newerImage),
            "displayed history position referred to a different metadata row");
    require(history.navigateNext() && equalPixels(fixture.displays.displayAt(0).image, liveImage),
            "metadata reconciliation lost the original live endpoint");
    require(selection.multiRegionEditing() && selection.createdRegionCount() == 2 &&
                selection.regionAt(QPoint(8, 8)) == inner &&
                selection.regionAt(QPoint(1, 1)) == outer,
            "returning from history must restore individually editable live regions");
}

void explicitNavigationRetriesUnreadableFavorites(const QString& root) {
    auto repository = storage::makeCaptureHistoryRepository(root);
    HistoryMetadataFixture fixture;
    ScreenshotHistoryService history(fixture.context(), *repository);
    const QImage older = fixture.displays.displayAt(0).image;
    const QImage favorite = solidImage(older.size(), qRgb(40, 50, 60));
    const QImage live = solidImage(older.size(), qRgb(70, 80, 90));
    const auto save = [&](const QImage& image, const QDateTime& created) {
        fixture.displays.displayAt(0).image = image;
        auto entry = takeSnapshot(history.snapshotCurrent(true), "favorite snapshot failed");
        entry.createdUtc = created;
        const auto id = entry.id;
        history.commit(std::move(entry));
        return id;
    };
    const auto now = QDateTime::currentDateTimeUtc();
    save(older, now.addSecs(-1));
    const auto id = save(favorite, now);
    history.drainPendingWrites();
    require(repository->toggleFavorite(id).get().success, "could not favorite the newer record");
    fixture.displays.displayAt(0).image = live;

    const auto canvas =
        QDir(historyDirectory(root).filePath(id)).filePath(QStringLiteral("canvas_history.json"));
    const auto offline = canvas + QStringLiteral(".offline");
    require(QFile::rename(canvas, offline), "could not take the favorite canvas offline");
    require(history.navigateToRecord(id), "could not start loading the favorite");
    waitForNavigation(history, "unavailable favorite navigation timed out");
    repository->drain();
    require(repository->records().size() == 2 &&
                equalPixels(fixture.displays.displayAt(0).image, live),
            "a failed edit should retain the favorite and leave the live image intact");
    require(history.navigatePrevious(), "an unreadable favorite blocked the older record");
    waitForNavigation(history, "older record navigation timed out");
    require(equalPixels(fixture.displays.displayAt(0).image, older),
            "sequential navigation should skip the unreadable favorite");
    require(history.navigateNext() && equalPixels(fixture.displays.displayAt(0).image, live),
            "returning to the live image should skip the unreadable favorite");

    require(QFile::rename(offline, canvas), "could not restore the favorite canvas");
    require(history.navigateToRecord(id), "an explicit edit should retry the restored favorite");
    waitForNavigation(history, "restored favorite navigation timed out");
    require(equalPixels(fixture.displays.displayAt(0).image, favorite),
            "editing the restored favorite should load its original image");
    require(history.navigateNext() && history.navigatePrevious(),
            "the recovered favorite should rejoin sequential navigation");
    waitForNavigation(history, "recovered favorite navigation timed out");
    require(equalPixels(fixture.displays.displayAt(0).image, favorite),
            "sequential navigation skipped the recovered favorite");
}

void storageClearPreservesHistoryLiveEndpoint() {
    HistoryMetadataFixture fixture;
    auto& repository = storage::ApplicationStorage::instance().captureHistory();
    ScreenshotHistoryService history(fixture.context());
    history.commit(takeSnapshot(history.snapshotCurrent(true), "clear metadata snapshot failed"));
    waitForHistoryWrites(history, 0, "history publication before clear did not settle");
    require(!ScreenshotHistoryServiceTestAccess::records(history).isEmpty(),
            "history publication before clear did not retain metadata");
    const QImage liveImage = solidImage(QSize(16, 16), qRgb(40, 50, 60));
    fixture.displays.displayAt(0).image = liveImage;
    require(history.navigatePrevious(), "could not browse history before external clear");
    waitForNavigation(history, "history navigation before external clear timed out");
    require(repository.requestClear().get().success, "external history clear failed");
    QElapsedTimer timer;
    timer.start();
    while (!ScreenshotHistoryServiceTestAccess::records(history).isEmpty() &&
           timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(1);
    }
    require(ScreenshotHistoryServiceTestAccess::records(history).isEmpty(),
            "external storage clear retained idle history metadata");
    require(history.navigateNext() && equalPixels(fixture.displays.displayAt(0).image, liveImage),
            "external history clear lost the live endpoint");
}

void removedHistoryRecordRemainsADetachedSnapshot() {
    HistoryMetadataFixture fixture;
    auto& repository = storage::ApplicationStorage::instance().captureHistory();
    ScreenshotHistoryService history(fixture.context());
    const auto started = QDateTime::currentDateTimeUtc();
    QVector<QString> ids;
    QVector<QImage> images;
    for (int index = 0; index < 3; ++index) {
        images.push_back(solidImage(QSize(16, 16), qRgb(30 * index, 50, 60)));
        fixture.displays.displayAt(0).image = images.back();
        auto entry =
            takeSnapshot(history.snapshotCurrent(true), "removed metadata snapshot failed");
        entry.createdUtc = started.addMSecs(index);
        ids.push_back(entry.id);
        history.commit(std::move(entry));
        waitForHistoryWrites(history, 0, "history publication before removal did not settle");
    }
    const QImage liveImage = solidImage(QSize(16, 16), qRgb(90, 100, 110));
    fixture.displays.displayAt(0).image = liveImage;
    require(history.navigateToRecord(ids[1]), "could not browse middle history record");
    waitForNavigation(history, "middle history record navigation timed out");
    require(repository.remove(ids[1]).get().success, "external middle history removal failed");
    QElapsedTimer timer;
    timer.start();
    while (ScreenshotHistoryServiceTestAccess::records(history).size() != 2 &&
           timer.elapsed() < 5000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(1);
    }
    require(ScreenshotHistoryServiceTestAccess::records(history).size() == 2 &&
                history.viewingHistoricalScreenshot() &&
                equalPixels(fixture.displays.displayAt(0).image, images[1]),
            "external removal changed the displayed snapshot or retained its metadata");
    // A removed snapshot uses the existing virtual position beyond retained history.
    require(!history.navigatePrevious() && history.navigateNext(),
            "removed snapshot did not become a detached history endpoint");
    waitForNavigation(history, "oldest retained record navigation timed out");
    require(equalPixels(fixture.displays.displayAt(0).image, images[0]),
            "detached history skipped the retained oldest record");
    require(history.navigateNext(), "detached history could not traverse newer retained records");
    waitForNavigation(history, "newer retained record navigation timed out");
    require(equalPixels(fixture.displays.displayAt(0).image, images[2]),
            "detached history navigation applied a different retained record");
    require(history.navigateNext() && equalPixels(fixture.displays.displayAt(0).image, liveImage),
            "external history removal lost the live endpoint");
}

void requireCanvasHistoryPayload(const QByteArray& payload) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(payload, &error);
    require(error.error == QJsonParseError::NoError && document.isObject(),
            "canvas history payload is not valid JSON");
    const QJsonObject object = document.object();
    require(object.size() == 3 && object.value(QStringLiteral("schemaVersion")).isDouble() &&
                object.value(QStringLiteral("document")).isObject() &&
                object.value(QStringLiteral("history")).isObject(),
            "canvas history payload contains screenshot-local editor state");
}

void directImagesPersistWithoutTouchingTheEditor(
    const QString& root, snow_shot::presentation::DirectCaptureTarget target,
    const QRect& physicalBounds, bool legacy = false) {
    using namespace snow_shot::presentation;
    DirectCaptureRequest request;
    request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
    request.target = target;
    request.requestedAt = QDateTime::currentDateTimeUtc();
    request.copy.encoding = {35, ScreenshotCompressionLevel::High};
    QImage image = solidImage(physicalBounds.size(), qRgb(24, 50, 70));
    image.setPixel(5, 5, qRgb(210, 90, 30));
    DirectCaptureFrame frame{image, physicalBounds, QStringLiteral("target:123"), 2, {}};
    const QByteArray png = snow_shot::image_codec::encodePng(image, 9);
    frame.displays.push_back({image, physicalBounds, frame.identity, frame.identity});
    auto targetRequest = request;
    targetRequest.historyMode = storage::CaptureHistoryMode::ResultsOnly;
    auto targetFrame = frame;
    targetFrame.displays.clear();
    const auto resultOnly = directCaptureHistoryDraft({targetRequest, targetFrame});
    require(resultOnly.contentKind == storage::CaptureHistoryContentKind::ResultOnly &&
                resultOnly.displays.isEmpty() && resultOnly.canvasHistory.isEmpty() &&
                resultOnly.desktopGeometry &&
                resultOnly.desktopGeometry->canvasOrigin == physicalBounds.topLeft() &&
                resultOnly.selection.rectangle == image.rect() && resultOnly.resultImage == image,
            "target-only direct capture must retain its true desktop position without a session");
    QString id;
    {
        auto repository = storage::makeCaptureHistoryRepository(root);
        auto draft = directCaptureHistoryDraft(
            {request, frame}, storage::PreparedPngImage::fromBytes(image.size(), png));
        const QImage scaled = solidImage(QSize(20, 10), qRgb(24, 50, 70));
        const auto scaledDraft = directCaptureHistoryDraft(
            {request, frame}, storage::PreparedPngImage::fromBytes(
                                  scaled.size(), snow_shot::image_codec::encodePng(scaled, 9)));
        require(!scaledDraft.resultImage && scaledDraft.preparedResultImage &&
                    scaledDraft.preparedResultImage->pixelSize() == scaled.size() &&
                    scaledDraft.displays.front().image == image && frame.isValid(),
                "downscaled direct output must retain native capture geometry and source pixels");
        require(draft.desktopGeometry &&
                    draft.desktopGeometry->canvasOrigin == physicalBounds.topLeft() &&
                    !draft.desktopGeometry->canvasUsesPoints,
                "direct capture must retain its native desktop origin before canvas normalization");
        require(draft.pngCompressionLevel == 9 && draft.displayPngCompressionLevel == 6 &&
                    draft.preparedResultImage.has_value() &&
                    draft.preparedResultImage->memoryImage().bytes().constData() == png.constData(),
                "direct capture history did not separate display compression from prepared "
                "result encoding");
        for (const auto [setting, expected] : {std::pair{ScreenshotCompressionLevel::Low, 0},
                                               std::pair{ScreenshotCompressionLevel::Medium, 6},
                                               std::pair{ScreenshotCompressionLevel::High, 9}}) {
            request.historyDisplayCompressionLevel = setting;
            require(directCaptureHistoryDraft({request, frame}).displayPngCompressionLevel ==
                        expected,
                    "direct capture must map each history display compression setting");
        }
        // Preserve coverage for image-only records written before desktop retention was restored.
        draft.contentKind = storage::CaptureHistoryContentKind::Image;
        draft.canvasBounds = physicalBounds;
        draft.selection.rectangle = physicalBounds;
        draft.displays.front().sourceCanvasOrigin = physicalBounds.topLeft();
        require(draft.displays.size() == 1 && draft.displays.front().image == image &&
                    draft.resultImage == image &&
                    draft.selection.rectangle == frame.physicalBounds &&
                    draft.selection.cornerRadius == 0 && draft.selection.shadowWidth == 0,
                "direct history did not store exactly the raw target");
        requireCanvasHistoryPayload(draft.canvasHistory);
        if (legacy) {
            draft.canvasBounds = image.rect();
            draft.selection.rectangle = image.rect();
            draft.displays.front().sourceCanvasOrigin.reset();
        }
        const auto result = repository->publish(std::move(draft)).get();
        require(result.storage.success, "direct history publication failed");
        id = result.record.id;
    }
    auto repository = storage::makeCaptureHistoryRepository(root);
    const auto records = repository->records();
    require(records.size() == 1 &&
                records.front().contentKind == storage::CaptureHistoryContentKind::Image &&
                records.front().source == (target == DirectCaptureTarget::FocusedWindow
                                               ? storage::CaptureHistorySource::FocusedWindow
                                               : storage::CaptureHistorySource::CurrentMonitor),
            "direct history metadata did not survive restart");
    const auto restoredImage = repository->loadResultImage(records.front());
    require(restoredImage.has_value() && equalPixels(*restoredImage, image),
            "direct history pixels did not survive restart");
    ScreenshotDisplaySession displays;
    const QImage liveImage = solidImage(QSize(200, 120), qRgb(100, 120, 140));
    displays.appendDisplay(display(QStringLiteral("A"), QStringLiteral("Left"),
                                   QRect(-100, -50, 100, 180), liveImage));
    displays.appendDisplay(
        display(QStringLiteral("B"), QStringLiteral("Right"), QRect(0, -50, 100, 180), liveImage));
    displays.displayAt(1).logicalRect = QRect(0, -40, 80, 144);
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(-90, 20, 30, 40));
    const QRect liveSelection = selection.pixelSelection();
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent},
                                     *repository);
    require(!history.navigateToRecord(id) && !history.navigatePrevious() &&
                selection.pixelSelection() == liveSelection &&
                displays.displayAt(0).image == liveImage,
            "legacy target-only records must leave the screenshot window unchanged");
    require(repository->loadResultImagePreservingRecord(records.front()).has_value(),
            "the legacy result must remain available for Image editing");
}

void editorHistoryUsesConfiguredDisplayCompression(const QString& root) {
    using namespace snow_shot::presentation;
    auto repository = storage::makeCaptureHistoryRepository(root);
    QImage image = solidImage(QSize(48, 36), qRgb(24, 50, 70));
    image.setPixel(5, 5, qRgb(210, 90, 30));
    ScreenshotDisplaySession displays;
    displays.appendDisplay(
        display(QStringLiteral("primary"), QStringLiteral("Primary"), image.rect(), image));
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(image.rect());
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent},
                                     *repository);
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    for (const int level : {0, 6, 9}) {
        const QString setting = level == 0   ? QStringLiteral("low")
                                : level == 6 ? QStringLiteral("medium")
                                             : QStringLiteral("high");
        require(
            configuration.setValue(QStringLiteral("capture_history/compression_level"), setting),
            "failed to configure history display compression");
        auto entry = takeSnapshot(history.snapshotCurrent(true), "history snapshot failed");
        const QString id = entry.id;
        history.commit(std::move(entry));
        history.drainPendingWrites();
        QFile displayFile(
            QDir(historyDirectory(root).filePath(id)).filePath(QStringLiteral("display_0.png")));
        require(displayFile.open(QIODevice::ReadOnly) &&
                    displayFile.readAll() == snow_shot::image_codec::encodePng(image, level),
                "editor history did not use the selected display compression level");
    }
    require(configuration.setValue(QStringLiteral("capture_history/compression_level"),
                                   QStringLiteral("medium")),
            "failed to restore history display compression default");
}

void pointHistorySurvivesDisplayRemoval() {
    QTemporaryDir temporary;
    SnowCanvasRuntime runtime;
    auto repository = storage::makeCaptureHistoryRepository(temporary.path());
    storage::CaptureHistoryDraft draft;
    draft.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    draft.createdUtc = QDateTime::currentDateTimeUtc();
    draft.canvasBounds = QRect(0, 0, 64, 24);
    draft.selection.rectangle = draft.canvasBounds;
    draft.selection.shadowColor = Qt::black;
    draft.canvasHistory = runtime.serializeDocumentHistory();
    draft.displays.push_back({QStringLiteral("retina"), QStringLiteral("Retina"),
                              solidImage(QSize(64, 48), qRgb(255, 0, 0)), QPoint(),
                              QRect(0, 0, 32, 24), true});
    draft.displays.push_back({QStringLiteral("external"), QStringLiteral("External"),
                              solidImage(QSize(32, 24), qRgb(0, 0, 255)), QPoint(32, 0),
                              QRect(32, 0, 32, 24), true});
    require(repository->publish(draft).get().storage.success, "point history fixture publication");
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("new"), QStringLiteral("New"),
                                   QRect(0, 0, 32, 24), solidImage(QSize(32, 24), Qt::black)));
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(0, 0, 10, 10));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent},
                                     *repository);
    require(history.navigateToRecord(draft.id), "point history navigation");
    waitForNavigation(history, "point history navigation timed out");
    require(selection.pixelSelection() == draft.canvasBounds,
            "display removal cropped saved selection");
    const auto spec = screenshotSelectionRenderSpec(displays, selection.pixelSelection());
    require(spec.pixelSize == QSize(128, 48), "display removal changed saved output resolution");
    QList<CanvasExportSource> sources;
    displays.forEachImageSource([&](qsizetype, const CapturedDisplayModel& source) {
        sources.push_back(
            {source.image, ScreenshotGeometryMapper::displayImageSourceCanvasRect(source)});
    });
    require(sources.size() == 2, "history lost a disconnected display source");
    const auto image = runtime.renderToImage(selection.pixelSelection(), spec.pixelSize, sources);
    require(image.pixelColor(63, 10) == draft.displays[0].image.pixelColor(0, 0) &&
                image.pixelColor(64, 10) == draft.displays[1].image.pixelColor(0, 0),
            "restored source geometry is wrong");
}

void directCaptureHistoryPreservesSelectionRegions(const QString& root) {
    using snow_shot::presentation::DirectCaptureTarget;
    directImagesPersistWithoutTouchingTheEditor(QDir(root).filePath(QStringLiteral("window")),
                                                DirectCaptureTarget::FocusedWindow,
                                                QRect(-60, -25, 137, 91));
    directImagesPersistWithoutTouchingTheEditor(QDir(root).filePath(QStringLiteral("left-monitor")),
                                                DirectCaptureTarget::CurrentMonitor,
                                                QRect(-100, -50, 100, 180));
    directImagesPersistWithoutTouchingTheEditor(
        QDir(root).filePath(QStringLiteral("right-monitor")), DirectCaptureTarget::CurrentMonitor,
        QRect(0, -50, 100, 180));
    directImagesPersistWithoutTouchingTheEditor(QDir(root).filePath(QStringLiteral("legacy")),
                                                DirectCaptureTarget::FocusedWindow,
                                                QRect(-1500, -300, 137, 91), true);
}

void snapshotsRetainTheLiveDesktopGeometry() {
    for (const bool points : {false, true}) {
        QTemporaryDir directory;
        auto repository = storage::makeCaptureHistoryRepository(directory.path());
        ScreenshotDisplaySession displays;
        auto source = display(QStringLiteral("A"), QStringLiteral("Display A"),
                              QRect(0, 0, 200, 120), solidImage(QSize(200, 120), qRgb(10, 20, 30)));
        source.physicalRect.translate(-1920, -1080);
        source.canvasUsesPoints = points;
        displays.appendDisplay(std::move(source));
        SnowCanvasRuntime runtime;
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRectF(20, 30, 80, 60));
        ScreenshotInteractionState interaction;
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent},
                                         *repository);
        auto entry = takeSnapshot(history.snapshotCurrent(true), "desktop snapshot failed");
        const storage::CaptureHistoryDesktopGeometry expected{QPoint(-1920, -1080), points};
        snow_shot::presentation::DirectCaptureRequest request;
        request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
        request.requestedAt = QDateTime::currentDateTimeUtc();
        snow_shot::presentation::DirectCaptureFrame frame;
        frame.image = solidImage(QSize(200, 120), qRgb(10, 20, 30));
        frame.physicalBounds = QRect(QPoint(-1920, -1080), frame.image.size());
        frame.logicalBounds = points ? QRect(-1920, -1080, 100, 60) : QRect();
        frame.displays.push_back({frame.image, frame.physicalBounds, QStringLiteral("A"),
                                  QStringLiteral("Display A"), frame.logicalBounds});
        frame.displays.front().backingScale = points ? 2.0 : 1.0;
        const auto draft = snow_shot::presentation::directCaptureHistoryDraft({request, frame});
        require(draft.desktopGeometry == expected && draft.selection.rectangle.topLeft().isNull() &&
                    draft.selection.rectangle.size() == (points ? QSize(100, 60) : QSize(200, 120)),
                "direct capture must record the desktop origin in the selection's units");
        require(entry.desktopGeometry == expected,
                "snapshot lost the active canvas desktop origin or units");
        entry.resultImage = solidImage(QSize(80, 60), qRgb(10, 20, 30));
        history.commit(std::move(entry));
        history.drainPendingWrites();
        require(repository->records().size() == 1 &&
                    repository->records().front().desktopGeometry == expected,
                "history publication lost snapshot desktop geometry");

        // Navigating a saved item does not replace the editor's active display geometry.
        displays.displayAt(0).physicalRect.translate(1920, 1080);
        require(history.navigateToRecord(repository->records().front().id),
                "history navigation failed");
        waitForNavigation(history, "desktop snapshot navigation timed out");
        const auto edited = takeSnapshot(history.snapshotCurrent(true), "restored snapshot failed");
        require(edited.desktopGeometry && edited.desktopGeometry->canvasOrigin.isNull() &&
                    edited.desktopGeometry->canvasUsesPoints == points,
                "re-exporting history must capture the live canvas position, not stale desktop "
                "metadata");
    }
}

void explicitHistoryEditSeesExternalPublications(const QString& root) {
    using namespace snow_shot::presentation;
    auto repository = storage::makeCaptureHistoryRepository(root);
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("A"), QStringLiteral("Display A"),
                                   QRect(0, 0, 200, 120),
                                   solidImage(QSize(200, 120), qRgb(10, 20, 30))));
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent},
                                     *repository);
    DirectCaptureRequest request;
    request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
    request.requestedAt = QDateTime::currentDateTimeUtc();
    DirectCaptureFrame frame{solidImage(QSize(80, 60), qRgb(40, 50, 60)),
                             QRect(20, 30, 80, 60),
                             QStringLiteral("A"),
                             2,
                             {}};
    const QImage desktop = solidImage(QSize(200, 120), qRgb(40, 50, 60));
    frame.displays.push_back({desktop, desktop.rect(), frame.identity, frame.identity});
    const auto published = repository->publish(directCaptureHistoryDraft({request, frame})).get();
    require(published.storage.success, "external history publication failed");
    require(history.navigateToRecord(published.record.id),
            "Edit ignored a direct capture published after the editor was constructed");
    waitForNavigation(history, "external history edit timed out");
    require(selection.pixelSelection() == frame.physicalBounds &&
                equalPixels(displays.displayAt(0).image, desktop),
            "Edit did not load the externally published capture");
}

void directCaptureRetainsTheWholeDesktop(const QString& root) {
    using namespace snow_shot::presentation;
    const QVector<DirectCaptureDisplay> capturedDisplays{
        {solidImage(QSize(100, 120), qRgb(110, 20, 30)), QRect(-100, -20, 100, 120),
         QStringLiteral("A"), QStringLiteral("Left")},
        {solidImage(QSize(160, 100), qRgb(20, 120, 30)), QRect(0, 0, 160, 100), QStringLiteral("B"),
         QStringLiteral("Right")}};
    for (const auto target :
         {DirectCaptureTarget::FocusedWindow, DirectCaptureTarget::CurrentMonitor}) {
        const QString directory = QDir(root).filePath(QString::number(static_cast<int>(target)));
        DirectCaptureRequest request;
        request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
        request.target = target;
        request.requestedAt = QDateTime::currentDateTimeUtc();
        DirectCaptureFrame frame;
        frame.displays = capturedDisplays;
        request.cursorVisible = target == DirectCaptureTarget::FocusedWindow;
        frame.displays.front().cursor = {solidImage(QSize(2, 2), qRgb(4, 5, 6)), QRect(3, 4, 2, 2)};
        if (request.cursorVisible) {
            frame.displays.front().cursor.image.setPixelColor(0, 0, QColor(0, 0, 255, 128));
        }
        frame.image = target == DirectCaptureTarget::FocusedWindow
                          ? solidImage(QSize(80, 60), qRgb(40, 50, 160))
                          : capturedDisplays.back().image;
        if (target == DirectCaptureTarget::FocusedWindow) {
            frame.image.setPixel(0, 0, qRgba(10, 20, 30, 0));
            frame.image.setPixel(1, 0, qRgba(40, 50, 60, 64));
            frame.image.setPixel(2, 0, qRgba(70, 80, 90, 128));
        }
        frame.physicalBounds = target == DirectCaptureTarget::FocusedWindow
                                   ? QRect(-30, 10, 80, 60)
                                   : capturedDisplays.back().physicalBounds;
        frame.identity = QStringLiteral("target");
        QString id;
        {
            auto repository = storage::makeCaptureHistoryRepository(directory);
            auto draft = directCaptureHistoryDraft({request, frame});
            require(draft.desktopGeometry &&
                        draft.desktopGeometry->canvasOrigin == QPoint(-100, -20) &&
                        !draft.desktopGeometry->canvasUsesPoints,
                    "direct desktop capture lost its original native origin");
            require(draft.contentKind == storage::CaptureHistoryContentKind::ScreenshotSession &&
                        draft.canvasBounds == QRect(0, 0, 260, 120) &&
                        draft.selection.rectangle == frame.physicalBounds.translated(100, 20) &&
                        draft.displays.size() == capturedDisplays.size(),
                    "direct capture did not persist a complete desktop selection session");
            const auto published = repository->publish(draft).get();
            require(published.storage.success, "complete direct history publication failed");
            id = published.record.id;
        }
        auto repository = storage::makeCaptureHistoryRepository(directory);
        const auto record = repository->records().front();
        const auto result = repository->loadResultImage(record);
        require(result && equalPixels(*result, frame.image),
                "direct history lost the separate window or monitor result image");
        ScreenshotDisplaySession displays;
        for (const auto& captured : capturedDisplays) {
            displays.appendDisplay(display(captured.stableId, captured.name,
                                           captured.physicalBounds,
                                           solidImage(captured.image.size(), qRgb(0, 0, 0))));
        }
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        displays.displayAt(1).logicalRect = QRect(0, 0, 128, 80);
        SnowCanvasRuntime runtime;
        ScreenshotSelectionModel selection;
        ScreenshotInteractionState interaction;
        interaction.enterOverlayVisible(false);
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent},
                                         *repository);
        require(history.navigateToRecord(id), "complete direct history could not be edited");
        waitForNavigation(history, "complete direct history edit timed out");
        require(displays.cursorAvailable && displays.cursorVisible == request.cursorVisible &&
                    displays.displayAt(0).cursorPixelRect == QRect(3, 4, 2, 2) &&
                    equalPixels(displays.displayAt(0).cursorPatch,
                                frame.displays.front().cursor.image) &&
                    displays.displayAt(1).cursorPatch.isNull(),
                "edit must restore a direct cursor outside the selected target at its captured "
                "location");
        if (request.cursorVisible)
            require(displays.displayAt(0).cursorPatch.pixelColor(0, 0) == QColor(0, 0, 255, 128),
                    "reopened filtered window pixels must retain their alpha");
        displays.cursorVisible = !displays.cursorVisible;
        require(
            selection.pixelSelection() ==
                geometry.canvasRectForPhysicalRect(displays, frame.physicalBounds).toAlignedRect(),
            "complete direct history restored the wrong target selection");
        for (qsizetype index = 0; index < capturedDisplays.size(); ++index) {
            require(equalPixels(displays.displayAt(index).image, capturedDisplays[index].image) &&
                        displays.displayAt(index).imageSourceCanvasRect ==
                            displays.displayAt(index).canvasRect,
                    "editing direct history lost a display image or its position");
        }
        selection.setSelectionRect(displays.displayAt(0).canvasRect);
        const auto expanded = takeSnapshot(history.snapshotCurrent(true),
                                           "could not expand direct history onto another display");
        require(expanded.displays.size() == 2 && expanded.cursorAvailable &&
                    expanded.cursorVisible != request.cursorVisible &&
                    expanded.displays[0].cursorPixelRect == QRect(3, 4, 2, 2) &&
                    expanded.selection.selection == displays.displayAt(0).canvasRect,
                "direct history could not be edited beyond the original capture target");
    }
    DirectCaptureRequest request;
    request.historyMode = snow_shot::storage::CaptureHistoryMode::Full;
    DirectCaptureFrame incomplete;
    incomplete.image = capturedDisplays.front().image;
    incomplete.physicalBounds = capturedDisplays.front().physicalBounds;
    require(directCaptureHistoryDraft({request, incomplete}).id.isEmpty(),
            "direct history accepted a capture without its desktop images");
}

void navigationMatchesDisplaysAndRestoresLiveEndpoint(const QString& root) {
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("A"), QStringLiteral("Left"),
                                   QRect(0, 0, 100, 80),
                                   solidImage(QSize(60, 40), qRgba(255, 0, 0, 255))));
    displays.appendDisplay(display(QStringLiteral("B"), QStringLiteral("Right"),
                                   QRect(100, 0, 100, 80),
                                   solidImage(QSize(80, 60), qRgba(0, 255, 0, 255))));

    displays.cursorVisible = true;
    displays.cursorAvailable = true;
    displays.displayAt(1).cursorPixelRect = QRect(3, 4, 2, 2);
    displays.displayAt(1).cursorPatch = solidImage(QSize(2, 2), qRgba(200, 100, 50, 255));
    const QImage historicalCursor = displays.displayAt(1).cursorPatch;
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 10, 170, 60));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    ScreenshotIntelligentSelectionModel intelligent;
    intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    require(intelligent.applyCanvasHitPath({QRectF(10, 10, 170, 60)}, QRectF(0, 0, 200, 80), 1.0),
            "failed to initialize intelligent selection");

    int presentationChanges = 0;
    int intelligentSelectionRequests = 0;
    QVector<bool> loadingStates;
    ScreenshotHistoryService history(
        ScreenshotHistoryServiceContext{
            displays,
            runtime,
            selection,
            interaction,
            intelligent,
            [&presentationChanges]() { ++presentationChanges; },
            [&loadingStates](bool loading) { loadingStates.push_back(loading); },
            [&intelligentSelectionRequests]() { ++intelligentSelectionRequests; },
        },
        root);
    auto saved = takeSnapshot(history.snapshotCurrent(true), "failed to create history entry");
    requireCanvasHistoryPayload(saved.canvasHistory);
    history.commit(std::move(saved));

    std::swap(displays.displayAt(0).stableId, displays.displayAt(1).stableId);
    std::swap(displays.displayAt(0).name, displays.displayAt(1).name);
    displays.displayAt(0).image = solidImage(QSize(100, 80), qRgba(0, 0, 255, 255));
    displays.displayAt(1).image = solidImage(QSize(100, 80), qRgba(255, 255, 0, 255));
    displays.cursorVisible = false;
    displays.cursorAvailable = true;
    displays.displayAt(0).cursorPatch = solidImage(QSize(2, 2), qRgba(10, 20, 30, 255));
    displays.displayAt(0).cursorPixelRect = QRect(8, 9, 2, 2);
    const QImage liveCursor = displays.displayAt(0).cursorPatch;
    const QImage liveFirst = displays.displayAt(0).image;
    const QImage liveSecond = displays.displayAt(1).image;
    selection.setSelectionRect(QRectF(20, 15, 40, 30));

    require(history.navigatePrevious(), "previous history navigation failed");
    require(history.navigationInProgress(),
            "persistent history navigation did not start asynchronously");
    require(displays.displayAt(0).image == liveFirst && displays.displayAt(1).image == liveSecond,
            "asynchronous history navigation changed displays before completion");
    require(!history.navigatePrevious(), "concurrent history navigation was accepted");
    waitForNavigation(history, "previous history navigation timed out");
    require(displays.cursorVisible && displays.cursorAvailable,
            "history must restore cursor visibility and availability");
    require(equalPixels(displays.displayAt(0).cursorPatch, historicalCursor) &&
                displays.displayAt(0).cursorPixelRect == QRect(3, 4, 2, 2),
            "history must restore its cursor independently of the live screenshot");
    displays.cursorVisible = false;
    require(interaction.manualSelecting(), "persistent entry did not enter manual mode");
    require(displays.displayAt(0).image.pixel(0, 0) == qRgba(0, 255, 0, 255),
            "stable-id monitor matching failed");
    require(displays.displayAt(0).imageSourceCanvasRect == QRect(0, 0, 80, 60),
            "historical image was not placed at native size");
    require(loadingStates == QVector<bool>({true, false}),
            "current-session disk loading did not bracket navigation");
    require(!history.navigatePrevious(), "oldest boundary should be a no-op");
    require(intelligentSelectionRequests == 0,
            "historical entry unexpectedly requested intelligent selection");

    require(history.navigateNext(), "live endpoint navigation failed");
    require(!displays.cursorVisible && displays.cursorAvailable &&
                displays.displayAt(0).cursorPatch == liveCursor &&
                displays.displayAt(0).cursorPixelRect == QRect(8, 9, 2, 2),
            "returning to live must restore its cursor pixels and own visibility");
    require(interaction.intelligentSelecting(), "live intelligent mode was not restored");
    require(displays.displayAt(0).image == liveFirst, "first live image was not restored");
    require(displays.displayAt(1).image == liveSecond, "second live image was not restored");
    require(presentationChanges == 2, "unexpected presentation update count");
    require(intelligentSelectionRequests == 1,
            "returning to live did not request intelligent selection exactly once");

    const QRect updatedLiveSelection(30, 20, 50, 40);
    selection.setSelectionRect(updatedLiveSelection);
    interaction.confirmSelection();
    require(history.navigatePrevious(), "second history navigation failed");
    waitForNavigation(history, "second history navigation timed out");
    require(history.navigateNext(), "second live endpoint navigation failed");
    require(interaction.movingSelection(), "updated live selection stage was not recorded");
    require(selection.pixelSelection() == updatedLiveSelection,
            "updated live selection was not recorded");
    require(intelligentSelectionRequests == 1,
            "confirmed live selection unexpectedly requested intelligent selection");
    require(presentationChanges == 4, "second traversal did not update presentation");
    history.drainPendingWrites();
}

void navigationSharesCanvasCreationStyles(const QString& root) {
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("only"), QStringLiteral("Only"),
                                   QRect(0, 0, 64, 64),
                                   solidImage(QSize(64, 64), qRgba(20, 30, 40, 255))));
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(0, 0, 64, 64));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent, {}},
                                     root);

    require(canvas.setCanvasTool(SnowCanvasTool::Shape),
            "failed to activate the historical shape tool");
    SnowCanvasShapeStyle historicalStyle = canvas.canvasStyleToolbarState().shapeStyle;
    historicalStyle.stroke = QColor(17, 34, 51, 255);
    historicalStyle.strokeWidth = 13.0;
    require(canvas.setCanvasShapeStylePatch(historicalStyle,
                                            SnowCanvasShapeStylePropertyStrokeColor |
                                                SnowCanvasShapeStylePropertyStrokeWidth,
                                            SnowCanvasShapeKind::Rectangle),
            "failed to configure the historical creation style");
    auto entry =
        takeSnapshot(history.snapshotCurrent(true), "failed to snapshot the styled history entry");
    requireCanvasHistoryPayload(entry.canvasHistory);
    history.commit(std::move(entry));

    SnowCanvasShapeStyle liveStyle = historicalStyle;
    liveStyle.stroke = QColor(204, 85, 102, 255);
    liveStyle.strokeWidth = 7.0;
    require(canvas.setCanvasShapeStylePatch(liveStyle,
                                            SnowCanvasShapeStylePropertyStrokeColor |
                                                SnowCanvasShapeStylePropertyStrokeWidth,
                                            SnowCanvasShapeKind::Rectangle),
            "failed to configure the live creation style");

    require(history.navigatePrevious(), "styled history navigation failed");
    waitForNavigation(history, "styled history navigation timed out");
    require(canvas.canvasTool() == SnowCanvasTool::Select,
            "history navigation restored a transient canvas tool");
    require(canvas.setCanvasTool(SnowCanvasTool::Shape),
            "failed to reactivate shape after historical restore");
    const SnowCanvasShapeStyle restoredHistorical = canvas.canvasStyleToolbarState().shapeStyle;
    require(restoredHistorical.stroke == liveStyle.stroke &&
                restoredHistorical.strokeWidth == liveStyle.strokeWidth,
            "history navigation did not retain the shared canvas creation style");

    SnowCanvasShapeStyle sharedStyle = restoredHistorical;
    sharedStyle.stroke = QColor(68, 136, 204, 255);
    sharedStyle.strokeWidth = 5.0;
    require(canvas.setCanvasShapeStylePatch(sharedStyle,
                                            SnowCanvasShapeStylePropertyStrokeColor |
                                                SnowCanvasShapeStylePropertyStrokeWidth,
                                            SnowCanvasShapeKind::Rectangle),
            "failed to change the shared creation style from screenshot history");

    require(history.navigateNext(), "styled live navigation failed");
    require(canvas.setCanvasTool(SnowCanvasTool::Shape),
            "failed to reactivate shape after live restore");
    const SnowCanvasShapeStyle restoredLive = canvas.canvasStyleToolbarState().shapeStyle;
    require(restoredLive.stroke == sharedStyle.stroke &&
                restoredLive.strokeWidth == sharedStyle.strokeWidth,
            "style changed in screenshot history was not shared with the live screenshot");
    history.drainPendingWrites();
}

void fullSessionEntriesRemainReadable(const QString& root) {
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("only"), QStringLiteral("Only"),
                                   QRect(0, 0, 32, 32),
                                   solidImage(QSize(32, 32), qRgba(12, 34, 56, 255))));
    const QRgb storedPixel = displays.displayAt(0).image.pixel(0, 0);
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(0, 0, 32, 32));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent, {}},
                                     root);

    require(canvas.setCanvasTool(SnowCanvasTool::Shape),
            "failed to activate shape for the full-session entry");
    SnowCanvasShapeStyle fullSessionStyle = canvas.canvasStyleToolbarState().shapeStyle;
    fullSessionStyle.strokeWidth = 13.0;
    require(canvas.setCanvasShapeStylePatch(fullSessionStyle,
                                            SnowCanvasShapeStylePropertyStrokeWidth,
                                            SnowCanvasShapeKind::Rectangle),
            "failed to configure the full-session style");
    auto entry = takeSnapshot(history.snapshotCurrent(true),
                              "failed to snapshot the full-session history entry");
    entry.canvasHistory = runtime.serializeDocumentSession();
    require(!entry.canvasHistory.isEmpty(), "failed to create a full-session canvas payload");
    history.commit(std::move(entry));

    SnowCanvasShapeStyle sharedStyle = fullSessionStyle;
    sharedStyle.strokeWidth = 7.0;
    require(canvas.setCanvasShapeStylePatch(sharedStyle, SnowCanvasShapeStylePropertyStrokeWidth,
                                            SnowCanvasShapeKind::Rectangle),
            "failed to configure the shared style after the full-session snapshot");
    displays.displayAt(0).image = solidImage(QSize(32, 32), qRgba(200, 210, 220, 255));
    require(history.navigatePrevious(), "full-session history navigation failed");
    waitForNavigation(history, "full-session history navigation timed out");
    require(displays.displayAt(0).image.pixel(0, 0) == storedPixel,
            "the full-session canvas payload was not restored");
    require(canvas.setCanvasTool(SnowCanvasTool::Shape),
            "failed to reactivate shape after restoring the full-session entry");
    require(canvas.canvasStyleToolbarState().shapeStyle.strokeWidth == sharedStyle.strokeWidth,
            "full-session navigation restored its screenshot-local creation style");
    history.drainPendingWrites();
}

void persistenceAndExactRetentionCutoff(const QString& root) {
    QDateTime now =
        QDateTime::fromString(QStringLiteral("2026-08-03T12:00:00.000Z"), Qt::ISODateWithMs);
    QDateTime cutoff = now.addDays(-7);

    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("only"), QStringLiteral("Only"),
                                   QRect(0, 0, 64, 64),
                                   solidImage(QSize(64, 64), qRgba(20, 30, 40, 255))));
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(0, 0, 64, 64));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;

    {
        ScreenshotHistoryService writer(
            {displays, runtime, selection, interaction, intelligent, {}}, root,
            [cutoff]() { return cutoff; });
        auto entry = takeSnapshot(writer.snapshotCurrent(true), "failed to snapshot cutoff entry");
        writer.commit(std::move(entry));
        writer.drainPendingWrites();
    }

    QVector<bool> loadingStates;
    ScreenshotHistoryService reader(
        {
            displays,
            runtime,
            selection,
            interaction,
            intelligent,
            {},
            [&loadingStates](bool loading) { loadingStates.push_back(loading); },
        },
        root, [now]() { return now; });
    require(reader.navigatePrevious(), "entry exactly at cutoff was pruned");
    waitForNavigation(reader, "cutoff entry navigation timed out");
    require(loadingStates == QVector<bool>({true, false}),
            "lazy history loading did not bracket the restore");
    reader.resetCaptureNavigation();
}

void corruptLazyEntryDoesNotBlockOlderEntries(const QString& root, bool cursorPatch = false) {
    QDateTime clock =
        QDateTime::fromString(QStringLiteral("2026-08-03T12:00:00.000Z"), Qt::ISODateWithMs);
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("only"), QStringLiteral("Only"),
                                   QRect(0, 0, 64, 64),
                                   solidImage(QSize(64, 64), qRgba(255, 0, 0, 255))));
    if (cursorPatch) {
        displays.cursorAvailable = true;
        displays.displayAt(0).cursorPixelRect = QRect(4, 5, 2, 2);
        displays.displayAt(0).cursorPatch = solidImage(QSize(2, 2), qRgb(20, 30, 40));
    }
    const QRgb olderPixel = displays.displayAt(0).image.pixel(0, 0);
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(0, 0, 64, 64));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;

    QString newerId;
    {
        ScreenshotHistoryService writer(
            {displays, runtime, selection, interaction, intelligent, {}}, root,
            [&clock]() { return clock; });
        auto older = takeSnapshot(writer.snapshotCurrent(true), "failed to snapshot older entry");
        writer.commit(std::move(older));
        clock = clock.addSecs(1);
        displays.displayAt(0).image = solidImage(QSize(64, 64), qRgba(0, 255, 0, 255));
        auto newer = takeSnapshot(writer.snapshotCurrent(true), "failed to snapshot newer entry");
        newerId = newer.id;
        writer.commit(std::move(newer));
        writer.drainPendingWrites();
    }

    displays.displayAt(0).image = solidImage(QSize(64, 64), qRgba(0, 0, 255, 255));
    QVector<bool> loadingStates;
    ScreenshotHistoryService reader(
        {
            displays,
            runtime,
            selection,
            interaction,
            intelligent,
            {},
            [&loadingStates](bool loading) { loadingStates.push_back(loading); },
        },
        root, [&clock]() { return clock; });
    const QFileInfoList directories =
        historyDirectory(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    require(directories.size() == 2, "history entries were not persisted");
    QFile corrupt(QDir(historyDirectory(root).filePath(newerId))
                      .filePath(cursorPatch ? QStringLiteral("cursor_0.png")
                                            : QStringLiteral("canvas_history.json")));
    require(corrupt.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "failed to open session for corruption");
    require(corrupt.write("{") == 1, "failed to corrupt session");
    corrupt.close();

    const QImage liveImage = displays.displayAt(0).image;
    const QByteArray liveSession = runtime.serializeDocumentSession();
    require(reader.navigatePrevious(), "corrupt entry load was not started");
    waitForNavigation(reader, "corrupt entry navigation timed out");
    require(displays.displayAt(0).image == liveImage, "failed navigation changed the live image");
    require(runtime.serializeDocumentSession() == liveSession,
            "failed navigation changed the live canvas session");
    require(loadingStates == QVector<bool>({true, false}),
            "failed history loading left the loading state active");
    require(reader.navigatePrevious(), "corrupt entry blocked an older entry");
    waitForNavigation(reader, "older valid entry navigation timed out");
    require(displays.displayAt(0).image.pixel(0, 0) == olderPixel,
            "older valid entry was not restored");
    require(loadingStates == QVector<bool>({true, false, true, false}),
            "loading state did not cover the valid entry after a failure");
}

void expiredCurrentEntryCanReturnToConfirmedLiveSelection(const QString& root) {
    QDateTime clock =
        QDateTime::fromString(QStringLiteral("2026-08-03T12:00:00.000Z"), Qt::ISODateWithMs);
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("only"), QStringLiteral("Only"),
                                   QRect(0, 0, 64, 64),
                                   solidImage(QSize(64, 64), qRgba(255, 0, 0, 255))));
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(0, 0, 64, 64));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent, {}},
                                     root, [&clock]() { return clock; });
    auto entry = takeSnapshot(history.snapshotCurrent(true), "failed to snapshot expiring entry");
    history.commit(std::move(entry));
    history.drainPendingWrites();

    displays.displayAt(0).image = solidImage(QSize(64, 64), qRgba(0, 0, 255, 255));
    const QRect liveSelection(7, 8, 30, 31);
    selection.setSelectionRect(liveSelection);
    const QImage liveImage = displays.displayAt(0).image;
    require(history.navigatePrevious(), "failed to browse expiring entry");
    require(interaction.movingSelection(),
            "manual live selection was not confirmed before history navigation");
    waitForNavigation(history, "expiring entry navigation timed out");
    clock = clock.addDays(8);
    require(history.navigateNext(), "expired entry could not return to live");
    require(displays.displayAt(0).image == liveImage, "live image was not restored after pruning");
    require(interaction.movingSelection(),
            "returning to live did not restore the confirmed selection stage");
    require(selection.pixelSelection() == liveSelection,
            "returning to live did not restore the confirmed selection");
}

void multipleValidEntriesCanBeTraversed(const QString& root) {
    QDateTime clock = QDateTime::currentDateTimeUtc();
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("only"), QStringLiteral("Only"),
                                   QRect(0, 0, 64, 64),
                                   solidImage(QSize(64, 64), qRgba(255, 0, 0, 255))));
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(1, 1, 20, 20));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent, {}},
                                     root, [&clock]() { return clock; });

    const QRgb olderPixel = displays.displayAt(0).image.pixel(0, 0);
    auto older =
        takeSnapshot(history.snapshotCurrent(true), "failed to snapshot older traversal entry");
    const QString olderId = older.id;
    history.commit(std::move(older));

    displays.displayAt(0).image = solidImage(QSize(64, 64), qRgba(0, 255, 0, 255));
    const QRgb newerPixel = displays.displayAt(0).image.pixel(0, 0);
    clock = clock.addSecs(1);
    selection.setSelectionRect(QRectF(2, 2, 30, 30));
    auto newer =
        takeSnapshot(history.snapshotCurrent(true), "failed to snapshot newer traversal entry");
    history.commit(std::move(newer));

    displays.displayAt(0).image = solidImage(QSize(64, 64), qRgba(0, 0, 255, 255));
    const QImage liveImage = displays.displayAt(0).image;
    selection.setSelectionRect(QRectF(3, 3, 40, 40));
    require(!history.navigateToRecord(QStringLiteral("missing-record")) &&
                !history.navigationInProgress() && displays.displayAt(0).image == liveImage,
            "unknown direct history navigation changed the live endpoint");
    require(history.navigateToRecord(olderId), "failed to navigate directly to older entry");
    waitForNavigation(history, "direct older entry navigation timed out");
    require(displays.displayAt(0).image.pixel(0, 0) == olderPixel,
            "direct navigation did not apply the requested older entry");
    require(history.navigateNext(), "failed to navigate from older to newer entry");
    waitForNavigation(history, "newer entry navigation timed out");
    require(displays.displayAt(0).image.pixel(0, 0) == newerPixel,
            "newer traversal entry was not applied after direct navigation");
    require(history.navigateNext() && displays.displayAt(0).image == liveImage,
            "forward navigation did not restore the live endpoint");
}

void transientMcpDocumentPreservesUndoAndSources(const QString& root) {
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("A"), QStringLiteral("Primary"),
                                   QRect(0, 0, 200, 100),
                                   solidImage(QSize(200, 100), qRgb(30, 60, 90))));
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRect(10, 10, 120, 70));
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent},
                                     root);
    require(!runtime
                 .applyAnnotationTransaction(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[20,20,30,40]}]})")
                 .isEmpty(),
            "transient document fixture must contain a real undoable edit");
    auto entry = takeSnapshot(history.snapshotCurrent(false), "transient snapshot must succeed");
    const auto originalSelection = entry.selection;
    require(runtime.undo(), "fixture must change live history before importing");
    selection.setSelectionRect(QRect(0, 0, 20, 20));
    require(history.presentTransientEntry(entry),
            "transient document must present without persistence");
    require(selection.pixelSelection() == originalSelection.selection && runtime.canUndo() &&
                !runtime.canRedo(),
            "transient presentation must restore exact selection and full undo history");
    require(runtime.undo() && runtime.redo(), "imported edit history must remain usable");
    require(historyDirectory(root).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(),
            "presenting an isolated document must not publish a history record");
}

void scaledMcpDocumentSurvivesHistory(const QString& root) {
    ScreenshotDisplaySession displays;
    const QRect desktop(0, 0, 200, 100);
    const QRect canvas(0, 0, 100, 50);
    displays.appendDisplay(display(QStringLiteral("A"), QStringLiteral("Primary"), desktop,
                                   solidImage(desktop.size(), qRgb(30, 60, 90))));
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(canvas);
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryService history({displays, runtime, selection, interaction, intelligent},
                                     root);
    auto entry = takeSnapshot(history.snapshotCurrent(false), "create transient MCP document");
    entry.recordedCanvasBounds = canvas;
    auto& source = entry.displays.front();
    source.sourceCanvasOrigin = canvas.topLeft();
    source.sourceCanvasRect = canvas;
    source.backingScale = 2.0;
    source.cursorPixelRect = QRect(120, 50, 4, 4);
    source.cursorPatch = solidImage(source.cursorPixelRect.size(), qRgb(255, 0, 0));
    entry.cursorAvailable = entry.cursorVisible = true;
    require(history.presentTransientEntry(entry) &&
                displays.displayAt(0).imageSourceCanvasRect == canvas,
            "present the native source at half scale on a pixel-based desktop");
    auto saved = takeSnapshot(history.snapshotCurrent(true), "save scaled MCP document");
    const auto id = saved.id;
    history.commit(std::move(saved));
    history.drainPendingWrites();
    require(history.navigateToRecord(id), "reopen scaled MCP document");
    waitForNavigation(history, "scaled MCP document restore timed out");
    const auto& restored = displays.displayAt(0);
    require(restored.imageSourceCanvasRect == canvas && selection.pixelSelection() == canvas &&
                restored.image.size() == desktop.size() &&
                restored.cursorPixelRect == source.cursorPixelRect && displays.cursorVisible,
            "history must preserve the scaled canvas, native pixels and cursor placement");

    // Older snapshots omitted the anchor when both origins were zero.
    source.sourceCanvasOrigin.reset();
    require(history.presentTransientEntry(entry) &&
                displays.displayAt(0).imageSourceCanvasRect == canvas,
            "an unanchored record at its original monitor must retain its saved size");
}

void committedSelectionFollowsHistory(const QString& root) {
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("A"), QStringLiteral("Primary"),
                                   QRect(0, 0, 200, 100),
                                   solidImage(QSize(200, 100), qRgba(255, 0, 0, 255))));
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    ScreenshotInteractionState interaction;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotHistoryServiceContext context{displays, runtime, selection, interaction, intelligent};
    ScreenshotHistoryService history(std::move(context), root);
    const ScreenshotSelectionRestoreTarget target{QRect(0, 0, 200, 100), {}, false};
    std::optional<ScreenshotSelectionParams> lastExported;
    int exportedCount = 0;
    for (const auto source : {storage::CaptureHistorySource::CopiedToClipboard,
                              storage::CaptureHistorySource::SavedToFile,
                              storage::CaptureHistorySource::PinnedToScreen}) {
        selection.setSelectionRect(QRect(10 + exportedCount, 20, 80, 50));
        auto entry = takeSnapshot(history.snapshotCurrent(true), "history snapshot failed");
        entry.createdUtc = QDateTime::currentDateTimeUtc().addMSecs(exportedCount);
        const ScreenshotSelectionParams exported = entry.selection;
        require(history.latestSelectionParams(target) == lastExported,
                "snapshotting must not remember the selection");
        selection.setSelectionRect(QRect(100, 5, 30, 20));
        entry.source = source;
        history.commit(std::move(entry));
        history.drainPendingWrites();
        lastExported = exported;
        ++exportedCount;
        require(history.latestSelectionParams(target) == lastExported,
                "every export destination must expose its history selection");
    }
    auto abandoned = history.snapshotCurrent(true);
    require(abandoned.has_value(), "abandoned export should have a valid snapshot");
    history.commit(ScreenshotHistoryEntry{});
    require(history.latestSelectionParams(target) == lastExported,
            "uncommitted exports and invalid history must not replace the previous selection");
    require(history.navigatePrevious(), "history navigation should start");
    waitForNavigation(history, "history navigation timed out");
    require(history.navigateNext(), "live screenshot should be restored");
    require(history.latestSelectionParams(target) == lastExported,
            "browsing history must not replace the previous exported selection");
}

struct SelectionHistoryFixture {
    const QRect bounds{0, 0, 200, 100};
    ScreenshotDisplaySession displays;
    SnowCanvasRuntime runtime;
    ScreenshotSelectionModel selection;
    ScreenshotInteractionState interaction;
    ScreenshotIntelligentSelectionModel intelligent;
    std::unique_ptr<storage::CaptureHistoryRepository> repository;
    std::unique_ptr<ScreenshotHistoryService> history;
    const QDateTime started = QDateTime::currentDateTimeUtc();

    explicit SelectionHistoryFixture(const QString& root,
                                     storage::CaptureHistoryRepositoryOptions options = {}) {
        displays.appendDisplay(display(QStringLiteral("selection-history"),
                                       QStringLiteral("Selection history"), bounds,
                                       solidImage(bounds.size(), qRgb(20, 40, 60))));
        selection.setSelectionRect(QRect(1, 1, 30, 20));
        interaction.enterOverlayVisible(false);
        repository = storage::makeCaptureHistoryRepository(root, std::move(options));
        history = std::make_unique<ScreenshotHistoryService>(
            ScreenshotHistoryServiceContext{displays, runtime, selection, interaction, intelligent},
            *repository);
    }

    ScreenshotSelectionRestoreTarget target(QPoint origin = {}) const {
        return {bounds, origin, false};
    }

    ScreenshotHistoryEntry entry(const ScreenshotSelectionParams& params, int order) const {
        auto result = takeSnapshot(history->snapshotCurrent(true), "selection snapshot failed");
        result.selection = params;
        result.createdUtc = started.addMSecs(order);
        return result;
    }

    QString commit(ScreenshotHistoryEntry entry, bool drain = true) {
        const QString id = entry.id;
        history->commit(std::move(entry));
        if (drain)
            history->drainPendingWrites();
        return id;
    }

    bool apply(const ScreenshotSelectionParams& params) {
        if (!selection.applyParams(params, bounds))
            return false;
        interaction.confirmSelection();
        return true;
    }
};

ScreenshotSelectionParams selectionHistoryParams(QRect rectangle, int radius, int shadowWidth,
                                                 QColor shadowColor) {
    ScreenshotSelectionParams params;
    params.selection = rectangle;
    params.radius = radius;
    params.shadowWidth = shadowWidth;
    params.shadowColor = shadowColor;
    params.lockAspectRatio = true;
    params.lockDragAspectRatio = true;
    return params;
}

void selectionHistoryBrowsesRegionsAndEffects(const QString& root) {
    SelectionHistoryFixture fixture(root);
    auto older = selectionHistoryParams(QRect(20, 10, 50, 30), 4, 6, QColor(10, 30, 50, 90));
    older.region = QRegion(older.selection).subtracted(QRect(30, 20, 10, 10));
    const auto newest = selectionHistoryParams(QRect(100, 35, 80, 40), 12, 9, QColor(50, 80, 110));
    fixture.commit(fixture.entry(older, 0));
    fixture.commit(fixture.entry(older, 1));
    fixture.commit(fixture.entry(newest, 2));
    const auto target = fixture.target();
    const QByteArray canvasBefore = fixture.runtime.serializeDocumentHistory();
    const QImage imageBefore = fixture.displays.displayAt(0).image;
    int applied = 0;
    const auto apply = [&](const ScreenshotSelectionParams& params) {
        ++applied;
        return fixture.apply(params);
    };
    require(!fixture.history->browseNextSelection(target, apply) && applied == 0,
            "forward selection history must do nothing before browsing begins");
    require(fixture.history->latestSelectionParams(target) == newest &&
                !fixture.history->browseNextSelection(target, apply),
            "querying the latest selection must not start browsing");
    require(fixture.history->browsePreviousSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == newest,
            "first previous selection must apply the newest geometry and effects together");
    require(!fixture.history->browseNextSelection(target, apply) && applied == 1,
            "forward selection history must stop at the newest entry");
    require(fixture.history->browsePreviousSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == older &&
                fixture.history->browsePreviousSelection(target, apply) && applied == 3,
            "selection history must preserve compound regions and repeated records");
    require(!fixture.history->browsePreviousSelection(target, apply) && applied == 3,
            "previous selection must stop at the oldest entry");
    require(fixture.history->browseNextSelection(target, apply) &&
                fixture.history->browseNextSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == newest,
            "selection history must move forward through newer records");
    require(!fixture.history->browsePreviousSelection(target, [](const auto&) { return false; }) &&
                !fixture.history->browseNextSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == newest,
            "a rejected restore must preserve both selection and browse position");
    require(fixture.runtime.serializeDocumentHistory() == canvasBefore &&
                equalPixels(fixture.displays.displayAt(0).image, imageBefore),
            "selection history must leave captured pixels and annotations unchanged");
}

void selectionHistoryRestartsAfterEditsAndModeChanges(const QString& root) {
    SelectionHistoryFixture fixture(root);
    const auto oldest = selectionHistoryParams(QRect(10, 10, 40, 20), 3, 4, QColor(20, 30, 40));
    const auto newest = selectionHistoryParams(QRect(80, 35, 60, 30), 7, 8, QColor(50, 60, 70));
    fixture.commit(fixture.entry(oldest, 0));
    fixture.commit(fixture.entry(newest, 1));
    const auto target = fixture.target();
    const auto apply = [&](const auto& params) { return fixture.apply(params); };
    const auto reachOldest = [&]() {
        fixture.history->resetSelectionNavigation();
        require(fixture.history->browsePreviousSelection(target, apply) &&
                    fixture.history->browsePreviousSelection(target, apply),
                "could not browse to the oldest selection");
    };
    const auto expectRestart = [&]() {
        require(!fixture.history->browseNextSelection(target, apply),
                "an edited selection must reset forward browsing");
        require(fixture.history->browsePreviousSelection(target, apply) &&
                    fixture.selection.params(fixture.bounds) == newest,
                "browsing after a selection change must restart with the newest record");
    };
    reachOldest();
    fixture.selection.setSelectionRect(QRect(30, 20, 50, 25));
    expectRestart();
    reachOldest();
    static_cast<void>(fixture.selection.setCornerRadius(20));
    expectRestart();
    reachOldest();
    static_cast<void>(fixture.selection.setShadowWidth(12));
    expectRestart();
    reachOldest();
    fixture.selection.setShadowColor(QColor(90, 80, 70));
    expectRestart();
    reachOldest();
    fixture.selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
    fixture.selection.cancelRegionOperation();
    expectRestart();
    reachOldest();
    fixture.interaction.returnToSelectionMode(true);
    fixture.interaction.confirmSelection();
    expectRestart();
    reachOldest();
    require(fixture.history->navigatePrevious() && fixture.history->navigationInProgress() &&
                !fixture.history->browsePreviousSelection(target, apply),
            "selection browsing must wait for a full screenshot history restore");
    waitForNavigation(*fixture.history, "full history restore for selection cursor timed out");
    expectRestart();
    reachOldest();
    fixture.history->resetCaptureNavigation();
    expectRestart();
    reachOldest();
    require(fixture.history->browseNextSelection(target,
                                                 [&](const auto& params) {
                                                     const bool result = fixture.apply(params);
                                                     fixture.history->resetCaptureNavigation();
                                                     return result;
                                                 }),
            "restore callback with synchronous capture reset should still apply its selection");
    require(!fixture.history->browseNextSelection(target, apply) &&
                fixture.history->browsePreviousSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == newest,
            "a synchronous capture reset must not reinstall an obsolete browse position");
}

void resultsOnlySelectionAndNavigation(const QString& root) {
    SelectionHistoryFixture fixture(root);
    const auto old =
        fixture.entry(selectionHistoryParams(QRect(10, 10, 20, 20), 0, 0, Qt::black), 0);
    fixture.commit(old);
    auto policy = fixture.repository->policy();
    policy.mode = storage::CaptureHistoryMode::ResultsOnly;
    require(fixture.repository->updatePolicy(policy).get().success, "set results-only policy");
    const auto params = selectionHistoryParams(QRect(60, 25, 40, 20), 3, 0, Qt::black);
    auto flat = fixture.entry(params, 1);
    require(flat.displays.isEmpty() && flat.canvasHistory.isEmpty() &&
                flat.contentKind == storage::CaptureHistoryContentKind::ResultOnly,
            "a results-only snapshot must not retain desktop pixels or serialize a canvas");
    flat.desktopGeometry = storage::CaptureHistoryDesktopGeometry{QPoint(-100, 0), false};
    flat.resultImage = solidImage(QSize(40, 72), qRgb(1, 2, 3));
    fixture.commit(std::move(flat));
    for (const auto mode :
         {storage::CaptureHistoryMode::Disabled, storage::CaptureHistoryMode::Full}) {
        policy.mode = mode;
        require(fixture.repository->updatePolicy(policy).get().success,
                "apply changed retention mode");
        const auto before = fixture.selection.pixelSelection();
        require(!fixture.history->navigatePrevious() &&
                    fixture.selection.pixelSelection() == before &&
                    !fixture.history->navigationInProgress(),
                "history navigation must stop before the flat record");
        auto expected = params;
        expected.selection.translate(-10, 0);
        require(
            fixture.history->latestSelectionParams(fixture.target(QPoint(-90, 0))) == expected,
            "flat-record selection uses desktop coordinates independently of output dimensions");
    }
    require(fixture.history->navigateToRecord(old.id),
            "explicitly opening an older full record must work");
    waitForNavigation(*fixture.history, "explicit full history open timed out");
}

void selectionHistoryMapsCoordinatesAndSkipsUnavailableRecords(const QString& root) {
    SelectionHistoryFixture fixture(root);
    auto legacy = selectionHistoryParams(QRect(10, 15, 40, 25), 5, 6, QColor(10, 20, 30));
    auto saved = fixture.entry(legacy, 0);
    saved.desktopGeometry.reset();
    fixture.commit(std::move(saved));
    const auto target = fixture.target(QPoint(-100, -50));
    require(fixture.history->latestSelectionParams(target) == legacy,
            "legacy screenshot selection must preserve canvas coordinates");

    auto modern = selectionHistoryParams(QRect(70, 20, 40, 25), 9, 10, QColor(40, 50, 60));
    QPainterPath path;
    path.addEllipse(QRectF(modern.selection));
    modern.region = ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Curve);
    saved = fixture.entry(modern, 1);
    saved.desktopGeometry = storage::CaptureHistoryDesktopGeometry{QPoint(-150, -50), false};
    fixture.commit(std::move(saved));
    auto translated = modern;
    translated.selection.translate(-50, 0);
    translated.region->translate(QPoint(-50, 0));
    require(fixture.history->latestSelectionParams(target) == translated,
            "modern selection and vector region must translate through desktop origins");

    auto direct = legacy;
    direct.selection.translate(-100, -50);
    direct.region = QRegion(direct.selection).subtracted(QRect(-85, -30, 5, 5));
    saved = fixture.entry(direct, 2);
    saved.desktopGeometry.reset();
    saved.recordedCanvasBounds = QRect(-100, -50, 200, 100);
    saved.source = storage::CaptureHistorySource::FocusedWindow;
    fixture.commit(std::move(saved));
    auto normalized = direct;
    normalized.selection.translate(100, 50);
    normalized.region->translate(QPoint(100, 50));
    require(fixture.history->latestSelectionParams(target) == normalized,
            "legacy direct capture must normalize both rectangle and compound region");

    saved = fixture.entry(modern, 3);
    saved.desktopGeometry = storage::CaptureHistoryDesktopGeometry{{}, true};
    fixture.commit(std::move(saved));
    saved = fixture.entry(modern, 4);
    saved.desktopGeometry =
        storage::CaptureHistoryDesktopGeometry{QPoint(std::numeric_limits<int>::max(), 0), false};
    fixture.commit(std::move(saved));
    auto outside = modern;
    outside.selection.translate(400, 0);
    outside.region->translate(QPoint(400, 0));
    saved = fixture.entry(outside, 5);
    saved.desktopGeometry.reset();
    fixture.commit(std::move(saved));
    saved = fixture.entry(modern, 6);
    saved.contentKind = storage::CaptureHistoryContentKind::Image;
    saved.resultImage = fixture.displays.displayAt(0).image;
    fixture.commit(std::move(saved));
    require(fixture.repository->records().size() == 7 &&
                fixture.history->latestSelectionParams(target) == normalized,
            "image-local, incompatible, overflowed and empty clipped regions must be skipped");
    const auto apply = [&](const auto& params) { return fixture.apply(params); };
    require(fixture.history->browsePreviousSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == normalized &&
                fixture.history->browsePreviousSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == translated &&
                fixture.history->browseNextSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == normalized,
            "both browse directions must skip unavailable records");
}

void selectionHistorySharesRepositoryLifecycle(const QString& root) {
    SelectionHistoryFixture fixture(root);
    const auto oldest = selectionHistoryParams(QRect(10, 10, 40, 20), 3, 4, QColor(20, 30, 40));
    const auto newest = selectionHistoryParams(QRect(80, 35, 60, 30), 7, 8, QColor(50, 60, 70));
    fixture.commit(fixture.entry(oldest, 0));
    const QString newestId = fixture.commit(fixture.entry(newest, 1));
    const auto target = fixture.target();
    const auto apply = [&](const auto& params) { return fixture.apply(params); };
    auto policy = fixture.repository->policy();
    policy.mode = snow_shot::storage::CaptureHistoryMode::Disabled;
    require(fixture.repository->updatePolicy(policy).get().success &&
                !fixture.history->snapshotCurrent(true) &&
                fixture.history->latestSelectionParams(target) == newest &&
                fixture.history->browsePreviousSelection(target, apply),
            "disabling history storage must retain browsing of existing records");
    require(fixture.repository->remove(newestId).get().success &&
                !fixture.history->browseNextSelection(target, apply) &&
                fixture.history->browsePreviousSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == oldest,
            "removing the browsed record must reset the selection cursor");
    require(fixture.repository->requestClear().get().success &&
                !fixture.history->latestSelectionParams(target) &&
                !fixture.history->browsePreviousSelection(target, apply) &&
                !fixture.history->browseNextSelection(target, apply),
            "clearing screenshot history must clear available previous selections");

    policy.mode = snow_shot::storage::CaptureHistoryMode::Full;
    policy.maxEntries = 1;
    require(fixture.repository->updatePolicy(policy).get().success,
            "could not enable constrained selection history");
    fixture.commit(fixture.entry(oldest, 2));
    require(fixture.history->browsePreviousSelection(target, apply),
            "could not browse retained oldest selection");
    auto direct = fixture.entry(newest, 3);
    direct.source = storage::CaptureHistorySource::CurrentMonitor;
    fixture.commit(std::move(direct));
    require(fixture.repository->records().size() == 1 &&
                !fixture.history->browseNextSelection(target, apply) &&
                fixture.history->browsePreviousSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == newest,
            "retention pruning must reset the cursor and include direct captures");
    auto scrolling = fixture.entry(oldest, 4);
    scrolling.scrolling = true;
    fixture.commit(std::move(scrolling));
    require(fixture.history->latestSelectionParams(target) == oldest,
            "scrolling history must expose its original screenshot selection viewport");
}

void selectionHistoryUsesPendingMetadataAndDropsFailedWrites(const QString& root) {
    std::mutex gateMutex;
    std::condition_variable gateChanged;
    bool entered = false;
    bool released = false;
    storage::CaptureHistoryRepositoryOptions options;
    options.operationObserved = [&](storage::CaptureHistoryOperation operation) {
        if (operation != storage::CaptureHistoryOperation::WorkerStarted)
            return;
        std::unique_lock lock(gateMutex);
        entered = true;
        gateChanged.notify_all();
        require(gateChanged.wait_for(lock, std::chrono::seconds(5), [&]() { return released; }),
                "selection publication gate was not released");
    };
    SelectionHistoryFixture fixture(root, std::move(options));
    auto saved = selectionHistoryParams(QRect(std::numeric_limits<int>::max() - 30, 10, 20, 20), 8,
                                        9, QColor(10, 20, 30));
    QPainterPath path;
    path.addEllipse(QRectF(20, 10, 80, 45));
    saved.region = ScreenshotRegionGeometry::fromPath(path, ScreenshotRegionType::Curve);
    auto expected = saved;
    expected.region->translate(QPoint(30, 20));
    expected.selection = expected.region->boundingRect();
    const auto target = fixture.target(QPoint(-30, -20));
    const auto apply = [&](const auto& params) { return fixture.apply(params); };
    fixture.commit(fixture.entry(saved, 0), false);
    {
        std::unique_lock lock(gateMutex);
        require(gateChanged.wait_for(lock, std::chrono::seconds(5), [&]() { return entered; }),
                "pending selection publication did not reach its gate");
    }
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(fixture.displays);
    auto native = expected;
    native.translate(target.canvasOrigin);
    using namespace snow_shot::presentation;
    DirectCaptureHistory direct;
    direct.request.historyMode = storage::CaptureHistoryMode::ResultsOnly;
    direct.request.target = DirectCaptureTarget::FocusedWindow;
    direct.frame.image = solidImage(QSize(30, 20), qRgb(30, 40, 50));
    direct.frame.physicalBounds = QRect(QPoint(50, 40), direct.frame.image.size());
    const auto repeatWithDirectCopy = [&](int order) {
        direct.request.requestedAt = fixture.started.addMSecs(order);
        return fixture.history->selectionForRepeatCapture(fixture.displays, geometry,
                                                          directCaptureHistoryMetadata(direct));
    };
    const auto newerCopy = repeatWithDirectCopy(1);
    require(newerCopy && newerCopy->selection == direct.frame.physicalBounds &&
                repeatWithDirectCopy(-1) == native,
            "Repeat must order pending editor and direct captures by capture time");
    direct.frame.physicalBounds.moveLeft(500);
    require(!repeatWithDirectCopy(1),
            "an off-screen pending copy must not expose an older editor selection");
    require(fixture.repository->records().isEmpty() &&
                fixture.history->selectionForRepeatCapture(fixture.displays, geometry,
                                                           std::nullopt) == native &&
                fixture.history->latestSelectionParams(target) == expected &&
                fixture.history->browsePreviousSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == expected,
            "pending selection reuse must check overflow against its authoritative region");
    {
        const std::lock_guard lock(gateMutex);
        released = true;
    }
    gateChanged.notify_all();
    fixture.history->drainPendingWrites();
    require(
        fixture.history->latestSelectionParams(target) == expected &&
            !fixture.history->browsePreviousSelection(target, apply) &&
            !fixture.history->browseNextSelection(target, apply),
        "published selection metadata must retain its authoritative region and browse position");
    auto invalid = fixture.entry(saved, 1);
    invalid.selection.selection = QRect(90, 50, 60, 35);
    invalid.canvasHistory = QByteArrayLiteral("invalid canvas payload");
    fixture.commit(std::move(invalid));
    require(fixture.repository->records().size() == 1 &&
                fixture.history->latestSelectionParams(target) == expected,
            "failed history writes must not leave a separate previous selection behind");
    fixture.history.reset();
    fixture.repository.reset();
    fixture.repository = storage::makeCaptureHistoryRepository(root);
    fixture.history = std::make_unique<ScreenshotHistoryService>(
        ScreenshotHistoryServiceContext{fixture.displays, fixture.runtime, fixture.selection,
                                        fixture.interaction, fixture.intelligent},
        *fixture.repository);
    require(fixture.history->latestSelectionParams(target) == expected &&
                fixture.history->browsePreviousSelection(target, apply) &&
                fixture.selection.params(fixture.bounds) == expected,
            "reloaded history must restore the same authoritative region as pending metadata");
}

void repeatCaptureUsesTheLatestAreaBeforeClamping(const QString& root) {
    SelectionHistoryFixture fixture(root);
    ScreenshotDisplaySession screens;
    screens.appendDisplay(display(QStringLiteral("left"), {}, QRect(-100, 0, 100, 100), {}));
    screens.appendDisplay(display(QStringLiteral("right"), {}, QRect(50, 0, 100, 100), {}));
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(screens);
    const auto repeat = [&] {
        return fixture.history->selectionForRepeatCapture(screens, geometry, std::nullopt);
    };
    const auto target = ScreenshotSelectionRestoreTarget::fromDisplays(screens, geometry);
    require(!repeat(), "empty history must select the focused-window fallback");

    auto params = selectionHistoryParams(QRect(10, 15, 40, 25), 4, 6, Qt::black);
    const auto save = [&](QPoint origin, int order) {
        auto saved = fixture.entry(params, order);
        saved.desktopGeometry = storage::CaptureHistoryDesktopGeometry{origin, false};
        fixture.commit(std::move(saved));
    };
    save(QPoint(-120, 0), 0);
    const auto clamped = repeat();
    require(clamped && clamped->selection == QRect(-100, 15, 40, 25) && clamped->shadowWidth == 6 &&
                clamped->radius == 4,
            "partial rectangles must use restore's size-preserving clamp in desktop coordinates");
    params.region = QRegion(params.selection).subtracted(QRect(25, 20, 5, 5));
    save(QPoint(-120, 0), 1);
    auto clipped = fixture.history->latestSelectionParams(target);
    require(clipped.has_value(), "a partially visible region must remain restorable");
    clipped->translate(target.canvasOrigin);
    require(repeat() == clipped && clipped->selection == QRect(-100, 15, 30, 25) &&
                !clipped->region->contains(QPoint(-94, 21)),
            "repeat must preserve the clipped shape and its holes at a negative desktop origin");

    save(QPoint(300, 0), 2);
    require(!repeat() && fixture.history->latestSelectionParams(target).has_value(),
            "a disconnected shape must fall back to the window instead of an older selection");
    params.region.reset();
    save(QPoint(300, 0), 3);
    require(!repeat() && fixture.history->latestSelectionParams(target).has_value(),
            "reject fully off-screen rectangles before the editor can move them into view");
    save(QPoint(-10, 0), 4);
    require(!repeat(), "a rectangle in the gap between displays is entirely off-screen");
    save(QPoint(50, 0), 5);
    const auto latest = repeat();
    require(latest && latest->selection == QRect(60, 15, 40, 25),
            "a newer selection replaces the fallback");
    auto incompatible = fixture.entry(params, 6);
    incompatible.desktopGeometry = storage::CaptureHistoryDesktopGeometry{{}, true};
    fixture.commit(std::move(incompatible));
    require(!repeat(), "incompatible desktop units must not expose an older repeat target");
    auto legacy = fixture.entry(params, 7);
    legacy.desktopGeometry.reset();
    fixture.commit(std::move(legacy));
    require(!repeat() && fixture.history->latestSelectionParams(target) == params,
            "only interactive restore may reuse canvas coordinates without a desktop origin");
    require(fixture.repository->requestClear().get().success && !repeat(),
            "clearing history must remove the repeat target");
}

void selectionHistoryBrowserTests(const QString& root) {
    const QDir directory(root);
    repeatCaptureUsesTheLatestAreaBeforeClamping(directory.filePath(QStringLiteral("repeat")));
    selectionHistoryBrowsesRegionsAndEffects(directory.filePath(QStringLiteral("regions")));
    selectionHistoryRestartsAfterEditsAndModeChanges(directory.filePath(QStringLiteral("edits")));
    resultsOnlySelectionAndNavigation(directory.filePath(QStringLiteral("results-only")));
    selectionHistoryMapsCoordinatesAndSkipsUnavailableRecords(
        directory.filePath(QStringLiteral("coordinates")));
    selectionHistorySharesRepositoryLifecycle(directory.filePath(QStringLiteral("lifecycle")));
    selectionHistoryUsesPendingMetadataAndDropsFailedWrites(
        directory.filePath(QStringLiteral("pending")));
}

void historyKeysOnlyWorkDuringSelectionStates() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    intelligent.beginPress(QPointF(4, 4), QRectF(0, 0, 8, 8));
    QWidget shortcutWindow;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    shortcutManager.addScopeWindow(&shortcutWindow);

    int previousCount = 0;
    int nextCount = 0;
    int pauseCount = 0;
    int showToolbarCount = 0;
    int selectionConfirmedCount = 0;
    int historyReselectionChecks = 0;
    int returnToIntelligentCount = 0;
    bool viewingHistory = false;
    ScreenshotOverlayInputActions actions;
    actions.navigateHistoryPrevious = [&previousCount]() {
        ++previousCount;
        return true;
    };
    actions.navigateHistoryNext = [&nextCount]() {
        ++nextCount;
        return true;
    };
    actions.reselectHistoricalScreenshot = [&]() {
        ++historyReselectionChecks;
        if (!viewingHistory)
            return false;
        selection.clearSelection();
        interaction.returnToSelectionMode(false);
        return true;
    };
    actions.returnToIntelligentSelection = [&returnToIntelligentCount](const QPoint&) {
        ++returnToIntelligentCount;
        return true;
    };
    actions.pauseIntelligentSelection = [&pauseCount]() { ++pauseCount; };
    actions.showToolbar = [&showToolbarCount]() { ++showToolbarCount; };
    actions.selectionConfirmed = [&selectionConfirmedCount]() { ++selectionConfirmedCount; };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        actions,
    });

    ScreenshotOverlayShortcutController shortcutController(shortcutManager, handler, interaction,
                                                           intelligent, actions);

    handler.confirmSelection();
    require(selectionConfirmedCount == 0 &&
                captureState.sessionState != ScreenshotSessionState::Editing &&
                !interaction.movingSelection(),
            "an empty selection must not trigger post-selection actions");

    require(dispatchShortcut(shortcutWindow, Qt::Key_Comma),
            "comma key was not handled during smart selection");
    require(previousCount == 1, "comma key did not navigate history during smart selection");
    require(!intelligent.pressActive(),
            "history navigation did not cancel the pending smart selection press");
    require(pauseCount == 1,
            "history navigation did not cancel the pending smart selection request");

    interaction.enterOverlayVisible(false);
    selection.setSelectionRect(QRectF(1, 2, 20, 21));
    require(dispatchShortcut(shortcutWindow, Qt::Key_Period),
            "period key was not handled during manual selection");
    require(nextCount == 1, "period key did not navigate history during manual selection");
    require(interaction.movingSelection(),
            "manual selection was not confirmed before history navigation");
    require(captureState.sessionState == ScreenshotSessionState::Editing,
            "confirming manual selection did not enter the editing session state");
    require(showToolbarCount == 1, "confirming manual selection did not show the toolbar");
    require(selectionConfirmedCount == 1,
            "confirming manual selection did not notify post-selection actions");

    require((handler.handleRightClick(nullptr, QPointF(4, 4)) ==
             ScreenshotOverlayRightClickResult::Handled),
            "right-click did not handle manual selection");
    require(historyReselectionChecks == 1,
            "right-click did not check for an active historical screenshot");
    require(returnToIntelligentCount == 1,
            "ordinary right-click did not return to intelligent selection");

    viewingHistory = true;
    require((handler.handleRightClick(nullptr, QPointF(4, 4)) ==
             ScreenshotOverlayRightClickResult::ReselectingHistory),
            "right-click did not handle historical selection");
    require(historyReselectionChecks == 2 && interaction.manualSelecting() &&
                !selection.hasPixelSelection(),
            "historical right-click did not clear the selection for manual reselection");
    require(returnToIntelligentCount == 1,
            "historical right-click incorrectly returned to intelligent selection");

    require(dispatchShortcut(shortcutWindow, Qt::Key_Period) && nextCount == 2,
            "forward history must remain available from an empty historical selection");

    selection.setSelectionRect(QRectF(1, 2, 20, 21));
    static_cast<void>(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::Marquee));
    require(dispatchShortcut(shortcutWindow, Qt::Key_Comma),
            "comma key was not handled during manual box selection");
    require(previousCount == 2, "comma key did not navigate history during manual box selection");
    require(!interaction.dragging(),
            "history navigation did not cancel the active manual selection drag");
    require(interaction.movingSelection(),
            "manual selection drag was not finalized before history navigation");

    interaction.confirmSelection();
    require(dispatchShortcut(shortcutWindow, Qt::Key_Period),
            "period key was not handled after confirming the selection");
    require(nextCount == 3, "period key did not navigate history after selection confirmation");
    require(pauseCount == 5,
            "history navigation did not consistently cancel smart selection requests");

    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    dispatchShortcut(shortcutWindow, Qt::Key_Comma);
    require(previousCount == 2, "comma key navigated history while editing");
}

void moveToolResizesSelectionFromOutsidePress() {
    ScreenshotCaptureState captureState;
    captureState.sessionState = ScreenshotSessionState::Editing;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 10, 20, 20));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();

    int overlayUpdates = 0;
    int guideLineUpdates = 0;
    int selectionConfirmedCount = 0;
    ScreenshotOverlayInputActions actions;
    actions.updateOverlayState = [&overlayUpdates]() { ++overlayUpdates; };
    actions.updateGuideLinesForOverlay =
        [&guideLineUpdates](ScreenshotOverlayWindow*, const QPointF&) { ++guideLineUpdates; };
    actions.selectionConfirmed = [&selectionConfirmedCount]() { ++selectionConfirmedCount; };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        std::move(actions),
    });

    require(handler.shouldHandleMouseEvent(nullptr, QPointF(50, 50), true),
            "Move must handle a press outside the confirmed selection as a resize");
    handler.handleMousePress(nullptr, QPointF(50, 50));
    require(interaction.manualSelecting() && interaction.modifyingSelection() &&
                interaction.dragging() && !interaction.movingSelection() &&
                interaction.dragMode() == ScreenshotSelectionDragMode::BottomRight,
            "Move press outside the selection did not enter a directional resize transaction");
    require(selection.normalizedSelection() == QRectF(10, 10, 20, 20),
            "Move press outside the selection replaced the selection with a new marquee");
    require(captureState.sessionState == ScreenshotSessionState::OverlayVisible,
            "outside resize entered the confirmed stage before release");
    require(overlayUpdates == 1, "outside resize did not refresh the overlay");
    require(guideLineUpdates == 1,
            "Move press outside the selection did not update the cursor guide lines");
    require(selectionConfirmedCount == 0, "outside resize was confirmed before release");

    handler.handleMouseMove(nullptr, QPointF(60, 70));
    handler.handleMouseRelease(nullptr, QPointF(60, 70));
    require(selection.normalizedSelection() == QRectF(10, 10, 30, 40),
            "outside Move drag did not resize the existing selection");
    require(interaction.movingSelection() && !interaction.dragging() &&
                captureState.sessionState == ScreenshotSessionState::Editing &&
                selectionConfirmedCount == 1,
            "outside resize did not confirm exactly once on release");
}

void externalSelectionSupportsHeldShortcuts() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("external"), QStringLiteral("external"),
                                   QRect(0, 0, 500, 500),
                                   solidImage(QSize(500, 500), qRgb(0, 0, 0))));
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    QWidget window;
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    ScreenshotOverlayInputActions actions;
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});
    ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                  actions);
    for (const bool batched : {false, true}) {
        for (const auto modifiers : {Qt::NoModifier, Qt::ControlModifier, Qt::AltModifier,
                                     Qt::MetaModifier, Qt::ShiftModifier}) {
            interaction.enterOverlayVisible(false);
            handler.setExternalDragActive(true);
            if (batched) {
                handler.beginExternalSelectionDrag(QPointF(100, 100), QPointF(160, 140));
            } else {
                handler.beginExternalSelectionDrag(QPointF(100, 100));
                handler.updateExternalSelectionDrag(QPointF(160, 140));
            }
            require(selection.normalizedSelection() == QRectF(100, 100, 61, 41),
                    "external drag must initialize a shared marquee");
            require(dispatchShortcut(window, Qt::Key_Space, modifiers),
                    "external selection must accept Space with the activation modifier still held");
            handler.updateExternalSelectionDrag(QPointF(180, 170));
            require(selection.normalizedSelection() == QRectF(120, 130, 61, 41),
                    "Space must translate the external selection without resizing it");
            require(dispatchShortcutRelease(window, Qt::Key_Space, modifiers),
                    "Space release must restore the external marquee");
            handler.updateExternalSelectionDrag(QPointF(200, 180));
            require(selection.normalizedSelection() == QRectF(120, 130, 81, 51),
                    "resumed external resizing must retain the translated anchor");
            require(dispatchShortcut(window, Qt::Key_Shift, Qt::ShiftModifier | modifiers),
                    "external selection must accept the aspect ratio shortcut");
            handler.updateExternalSelectionDrag(QPointF(220, 190));
            require(selection.normalizedSelection().width() ==
                        selection.normalizedSelection().height(),
                    "Shift must constrain external selection to a square");
            require(dispatchShortcutRelease(window, Qt::Key_Shift),
                    "external aspect shortcut must release after activation modifiers change");
            require(!dispatchShortcut(window, Qt::Key_Comma) &&
                        !dispatchShortcut(window, Qt::Key_Return),
                    "external drag must not allow history or premature confirmation");
            handler.setExternalDragActive(false);
            interaction.finishDrag();
        }
    }
    handler.setExternalDragActive(true);
    interaction.enterOverlayVisible(false);
    handler.beginExternalSelectionDrag(QPointF(100, 100));
    require(dispatchShortcut(window, Qt::Key_Space), "early Space must be accepted");
    handler.updateExternalSelectionDrag(QPointF(160, 140));
    handler.updateExternalSelectionDrag(QPointF(100, 100));
    require(selection.normalizedSelection() == QRectF(40, 60, 61, 41),
            "moving back to the original press must preserve a nonempty selection");
    handler.updateExternalSelectionDrag(QPointF(-100, -100));
    require(selection.normalizedSelection() == QRectF(0, 0, 61, 41),
            "external translation must clamp at canvas bounds without resizing");
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_Space));
    handler.setExternalDragActive(false);
    interaction.finishDrag();
    interaction.enterOverlayVisible(false);
    handler.setExternalDragActive(true);
    handler.beginExternalSelectionDrag(QPointF(10, 10));
    handler.updateExternalSelectionDrag(QPointF(80, 50));
    require(selection.normalizedSelection() == QRectF(10, 10, 71, 41),
            "completed external gestures must not leak held shortcut state into the next drag");
    handler.setExternalDragActive(false);
}

void manualSelectionUsesSharedMarqueeTransaction() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);

    int overlayUpdates = 0;
    int selectionConfirmedCount = 0;
    ScreenshotOverlayInputActions actions;
    actions.updateOverlayState = [&overlayUpdates]() { ++overlayUpdates; };
    actions.selectionConfirmed = [&selectionConfirmedCount]() { ++selectionConfirmedCount; };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        std::move(actions),
    });

    handler.setExternalDragActive(true);
    handler.handleMousePress(nullptr, QPointF(10, 10));
    handler.handleMouseMove(nullptr, QPointF(30, 40));
    handler.handleMouseRelease(nullptr, QPointF(30, 40));
    require((handler.handleRightClick(nullptr, {}) == ScreenshotOverlayRightClickResult::Handled) &&
                handler.handleWheel(nullptr, wheelInput({0, 120})),
            "external drags must consume ordinary right-click and wheel commands");
    handler.handleMouseCompletion(snow_shot::mouse::Action::ShotPin, nullptr, {});
    handler.handleMouseCompletion(snow_shot::mouse::Action::ShotCopy, nullptr, {});
    require(!selection.hasPixelSelection() && !interaction.dragging() &&
                selectionConfirmedCount == 0 && handler.shouldBlockUnhandledKeyInput(),
            "ordinary overlay input must not create or confirm an external drag selection");
    handler.setExternalDragActive(false);

    require(handler.shouldHandleMouseEvent(nullptr, QPointF(50, 50), true),
            "manual selection must handle an initial marquee press");
    handler.handleMousePress(nullptr, QPointF(50, 50));
    require(interaction.manualSelecting() && interaction.marqueeSelecting() &&
                interaction.dragging() &&
                interaction.dragMode() == ScreenshotSelectionDragMode::Marquee &&
                !interaction.movingSelection() &&
                captureState.sessionState == ScreenshotSessionState::OverlayVisible,
            "manual selection did not enter the shared unconfirmed marquee transaction");
    require(selection.normalizedSelection() == QRectF(50, 50, 0, 0),
            "manual marquee did not reset the selection origin");
    require(overlayUpdates == 1, "manual marquee did not refresh the overlay");
    require(selectionConfirmedCount == 0, "manual marquee was confirmed before the drag finished");

    handler.handleMouseMove(nullptr, QPointF(70, 80));
    handler.handleMouseRelease(nullptr, QPointF(70, 80));
    require(selection.normalizedSelection() == QRectF(50, 50, 21, 31),
            "the shared marquee transaction produced the wrong selection");
    require(interaction.movingSelection() && !interaction.dragging() &&
                captureState.sessionState == ScreenshotSessionState::Editing &&
                selectionConfirmedCount == 1,
            "marquee release must confirm the shared selection transaction exactly once");
}

void manualSelectionCanMoveExistingSelection() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 10, 20, 20));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);

    int selectionConfirmedCount = 0;
    ScreenshotOverlayInputActions actions;
    actions.selectionConfirmed = [&selectionConfirmedCount]() { ++selectionConfirmedCount; };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        actions,
    });

    require(handler.activateMoveEntireSelectionShortcut(),
            "manual selection did not accept the whole-selection movement shortcut");
    handler.handleMousePress(nullptr, QPointF(20, 20));
    require(interaction.manualSelecting() && interaction.modifyingSelection() &&
                interaction.dragging() &&
                interaction.dragMode() == ScreenshotSelectionDragMode::All,
            "manual selection press inside an existing rectangle did not enter "
            "whole-selection "
            "movement");
    require(selection.normalizedSelection() == QRectF(10, 10, 20, 20),
            "manual whole-selection movement changed the rectangle before the drag moved");

    handler.handleMouseMove(nullptr, QPointF(25, 30));
    handler.handleMouseRelease(nullptr, QPointF(25, 30));
    require(selection.normalizedSelection() == QRectF(15, 20, 20, 20),
            "manual whole-selection movement produced the wrong translated rectangle");
    require(interaction.movingSelection() && !interaction.dragging() &&
                captureState.sessionState == ScreenshotSessionState::Editing &&
                selectionConfirmedCount == 1,
            "manual whole-selection movement did not confirm exactly once on release");
}

void moveToolModificationLeavesConfirmedStageUntilRelease() {
    ScreenshotCaptureState captureState;
    captureState.sessionState = ScreenshotSessionState::Editing;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 10, 20, 20));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();

    int selectionConfirmedCount = 0;
    ScreenshotOverlayInputActions actions;
    actions.selectionConfirmed = [&selectionConfirmedCount]() { ++selectionConfirmedCount; };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        std::move(actions),
    });

    handler.handleMousePress(nullptr, QPointF(20, 20));
    require(interaction.manualSelecting() && interaction.modifyingSelection() &&
                !interaction.movingSelection() && interaction.dragging() &&
                interaction.dragMode() == ScreenshotSelectionDragMode::All &&
                captureState.sessionState == ScreenshotSessionState::OverlayVisible,
            "selection modification must leave the confirmed stage for the whole drag");

    handler.confirmSelection();
    require(interaction.modifyingSelection() && selectionConfirmedCount == 0,
            "an active modification must not be confirmable before release");

    handler.handleMouseMove(nullptr, QPointF(25, 25));
    require(interaction.modifyingSelection() && !interaction.movingSelection() &&
                captureState.sessionState == ScreenshotSessionState::OverlayVisible,
            "selection modification re-entered the confirmed stage during pointer movement");
    handler.handleMouseRelease(nullptr, QPointF(25, 25));
    require(selection.normalizedSelection() == QRectF(15, 15, 20, 20),
            "the unified Move transaction produced the wrong translated selection");
    require(interaction.movingSelection() && !interaction.dragging() &&
                captureState.sessionState == ScreenshotSessionState::Editing &&
                selectionConfirmedCount == 1,
            "selection modification must confirm exactly once when the drag finishes");
}

void quickSelectionModificationControlsBorderResize() {
    storage::ScreenshotSettings settings;
    require(settings.quickSelectionModification(), "quick selection modification defaults on");
    require(settings.setQuickSelectionModification(false), "disable quick selection modification");
    for (const auto tool :
         {ScreenshotActiveTool::Shape, ScreenshotActiveTool::Brush, ScreenshotActiveTool::Select,
          ScreenshotActiveTool::Text, ScreenshotActiveTool::Ocr,
          ScreenshotActiveTool::TextTranslation, ScreenshotActiveTool::Table,
          ScreenshotActiveTool::Qr, ScreenshotActiveTool::Latex, ScreenshotActiveTool::Markdown,
          ScreenshotActiveTool::Html}) {
        ScreenshotCaptureState captureState;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRectF(10, 10, 80, 60));
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.setCanvasTool(tool);
        ScreenshotSelectionDragMode cursor = ScreenshotSelectionDragMode::Right;
        ScreenshotOverlayInputActions actions;
        actions.setOverlayCursor = [&](ScreenshotOverlayWindow*, ScreenshotSelectionDragMode mode) {
            cursor = mode;
        };
        ScreenshotOverlayInputHandler handler({captureState, interaction, selection, intelligent,
                                               geometry, displays, std::move(actions)});
        for (const auto point : {QPointF(90, 40), QPointF(10, 10), QPointF(50, 70)}) {
            require(handler.selectionResizeDragModeAtCanvasPosition(point) ==
                        ScreenshotSelectionDragMode::None,
                    "disabled quick modification hides edge and corner resize targets");
            require(handler.shouldHandleMouseEvent(nullptr, point, false) ==
                        isScreenshotRecognitionTool(tool),
                    "disabled quick modification leaves border hover to the active tool");
            handler.handleMouseMove(nullptr, point);
            require(cursor == ScreenshotSelectionDragMode::None,
                    "disabled quick modification must not show a resize cursor");
            require(!handler.beginSelectionResizeAtCanvasPosition(point),
                    "disabled quick modification rejects canvas border resize");
            handler.handleMousePress(nullptr, point);
            require(!interaction.dragging() && interaction.activeTool() == tool &&
                        selection.normalizedSelection() == QRectF(10, 10, 80, 60),
                    "disabled border press preserves the tool and selection");
        }
        interaction.setMoveTool(true, false);
        require(handler.beginSelectionResizeAtCanvasPosition(QPointF(90, 40)),
                "Move must still resize when quick modification is disabled");
        handler.updateSelectionResizeAtCanvasPosition(QPointF(100, 40));
        handler.finishSelectionResizeAtCanvasPosition(QPointF(100, 40));
        require(selection.normalizedSelection() == QRectF(10, 10, 90, 60),
                "Move border drag must change the selection size");
    }
    require(settings.setQuickSelectionModification(true), "restore quick selection modification");
}

void nonMoveToolPermanentlySwitchesForSelectionResize() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 10, 20, 20));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);

    QVector<ScreenshotSelectionDragMode> cursors;
    QVector<ScreenshotActiveTool> activatedTools;
    ScreenshotOverlayInputActions actions;
    actions.setOverlayCursor = [&cursors](ScreenshotOverlayWindow*,
                                          ScreenshotSelectionDragMode dragMode) {
        cursors.push_back(dragMode);
    };
    actions.activateTool = [&interaction, &activatedTools](ScreenshotActiveTool tool,
                                                           ScreenshotToolActivationReason reason) {
        require(reason == ScreenshotToolActivationReason::SelectionResize,
                "selection resize must use its gesture-specific activation reason");
        activatedTools.push_back(tool);
        if (tool == ScreenshotActiveTool::Move) {
            interaction.setMoveTool(true, false);
        } else {
            interaction.setCanvasTool(tool);
        }
        return true;
    };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        std::move(actions),
    });

    handler.handleMouseMove(nullptr, QPointF(30, 20));
    require(!cursors.isEmpty() && cursors.constLast() == ScreenshotSelectionDragMode::Right,
            "a drawing tool must show the resize cursor over the selection border");
    require(handler.shouldHandleMouseEvent(nullptr, QPointF(30, 20), false),
            "a drawing tool must reserve selection-border hover events for resizing");
    require(!handler.shouldHandleMouseEvent(nullptr, QPointF(20, 20), false),
            "a drawing tool must keep handling events inside the selection");

    handler.handleMousePress(nullptr, QPointF(30, 20));
    require(interaction.moveToolActive() && interaction.modifyingSelection() &&
                interaction.dragMode() == ScreenshotSelectionDragMode::Right,
            "pressing a selection border must permanently activate Move before resizing");
    require(activatedTools == QVector<ScreenshotActiveTool>{ScreenshotActiveTool::Move},
            "selection-border resize must use the permanent Move activation path");

    handler.handleMouseMove(nullptr, QPointF(40, 20));
    handler.handleMouseRelease(nullptr, QPointF(40, 20));
    require(selection.normalizedSelection() == QRectF(10, 10, 30, 20),
            "the Move tool did not resize the selection");
    require(interaction.activeTool() == ScreenshotActiveTool::Shape && interaction.editing() &&
                !interaction.dragging(),
            "finishing selection resize must restore the previously active tool");
    require(activatedTools == QVector<ScreenshotActiveTool>{ScreenshotActiveTool::Move,
                                                            ScreenshotActiveTool::Shape},
            "selection resize must permanently reactivate the previous tool after release");

    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    handler.handleMousePress(nullptr, QPointF(40, 20));
    handler.resetTransientShortcuts();
    require(interaction.activeTool() == ScreenshotActiveTool::Shape && interaction.editing(),
            "canceling selection resize must restore the previously active tool");
    require(activatedTools.constLast() == ScreenshotActiveTool::Shape,
            "canceling selection resize must permanently reactivate the previous tool");
}

void selectionBorderResizeFollowsToolMode() {
    const ScreenshotActiveTool recognitionTools[] = {
        ScreenshotActiveTool::Ocr,
        ScreenshotActiveTool::TextTranslation,
        ScreenshotActiveTool::Table,
        ScreenshotActiveTool::Qr,
    };
    for (const ScreenshotActiveTool tool : recognitionTools) {
        ScreenshotCaptureState captureState;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRectF(10, 10, 20, 20));
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.setCanvasTool(tool);
        require(!interaction.selectionHandlesVisible(),
                "recognition tools must hide selection control points");
        QVector<ScreenshotActiveTool> activatedTools;
        ScreenshotOverlayInputActions actions;
        actions.activateTool = [&interaction,
                                &activatedTools](ScreenshotActiveTool activeTool,
                                                 ScreenshotToolActivationReason reason) {
            require(reason == ScreenshotToolActivationReason::SelectionResize,
                    "recognition resize must preserve the current gesture receiver");
            activatedTools.push_back(activeTool);
            if (activeTool == ScreenshotActiveTool::Move) {
                interaction.setMoveTool(true, false);
            } else {
                interaction.setCanvasTool(activeTool);
            }
            return true;
        };
        actions.showToolbar = [&] {
            require(interaction.activeTool() == tool && interaction.editing(),
                    "resized recognition must be restored before toolbar presentation");
        };
        ScreenshotOverlayInputHandler handler({
            captureState,
            interaction,
            selection,
            intelligent,
            geometry,
            displays,
            std::move(actions),
        });

        require(handler.selectionResizeDragModeAtCanvasPosition(QPointF(30, 20)) ==
                    ScreenshotSelectionDragMode::Right,
                "recognition tools must expose the selection border resize hit target");
        require(handler.beginSelectionResizeAtCanvasPosition(QPointF(30, 20)) &&
                    interaction.moveToolActive() && interaction.modifyingSelection(),
                "recognition border press must permanently activate Move before resizing");
        require(interaction.selectionHandlesVisible(),
                "permanent Move activation must restore normal selection control points");
        handler.updateSelectionResizeAtCanvasPosition(QPointF(40, 20));
        handler.finishSelectionResizeAtCanvasPosition(QPointF(40, 20));
        require(selection.normalizedSelection() == QRectF(10, 10, 30, 20) &&
                    interaction.activeTool() == tool && interaction.editing(),
                "recognition border resize must restore the active recognition tool");
        require(!interaction.selectionHandlesVisible(),
                "restored recognition tools must keep selection control points hidden");
        require(activatedTools == QVector<ScreenshotActiveTool>{ScreenshotActiveTool::Move, tool},
                "recognition resize must use permanent Move and recognition activations");
    }

    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 10, 20, 20));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterScrollingCapture();
    const auto revision = selection.changeRevision();
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, {}});
    const QPointF edge(30, 20);
    require(!interaction.canResizeSelection() && !interaction.selectionHandlesVisible() &&
                !interaction.enterSelectionDrag(ScreenshotSelectionDragMode::All) &&
                !handler.shouldHandleMouseEvent(nullptr, edge, false) &&
                !handler.shouldHandleMouseEvent(nullptr, edge, true) &&
                handler.selectionResizeDragModeAtCanvasPosition(edge) ==
                    ScreenshotSelectionDragMode::None &&
                !handler.beginSelectionResizeAtCanvasPosition(edge),
            "scrolling capture must pass border input through without offering handles");
    handler.handleMousePress(nullptr, edge);
    handler.handleMouseMove(nullptr, QPointF(40, 20));
    handler.handleMouseRelease(nullptr, QPointF(40, 20));
    handler.beginRegionOperation(false);
    handler.beginRegionOperation(true);
    handler.setRegionType(ScreenshotRegionType::Freehand);
    handler.confirmSelection();
    require(!handler.cycleRegionType(false) && !handler.canActivateRegionOperationShortcut() &&
                !handler.activateMoveEntireSelectionShortcut() &&
                selection.changeRevision() == revision && interaction.scrollingCapture() &&
                !handler.selectionTransactionActive(),
            "direct selection edits and shortcuts must leave scrolling and its selection intact");
}

void selectionResizeModeAdjustsGrabOffsetAtPress() {
    struct DragResult {
        QRectF pressed;
        QRectF released;
    };
    auto dragRightBorder = []() -> DragResult {
        ScreenshotCaptureState captureState;
        captureState.sessionState = ScreenshotSessionState::Editing;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRectF(10, 10, 20, 20));
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.confirmSelection();
        ScreenshotOverlayInputHandler handler({captureState, interaction, selection, intelligent,
                                               geometry, displays,
                                               ScreenshotOverlayInputActions()});

        handler.handleMousePress(nullptr, QPointF(34, 20));
        const QRectF pressed = selection.normalizedSelection();
        handler.handleMouseMove(nullptr, QPointF(40, 20));
        handler.handleMouseRelease(nullptr, QPointF(40, 20));
        return {pressed, selection.normalizedSelection()};
    };

    require(storage::ScreenshotSettings().setSelectionResizeMode(
                QStringLiteral("follow_mouse_position")),
            "failed to enable the follow-position selection resize mode");
    const auto positionFollow = dragRightBorder();
    require(positionFollow.pressed == QRectF(10, 10, 25, 20),
            "follow-position resize must adjust the selection by the grab offset at press");
    require(positionFollow.released == QRectF(10, 10, 31, 20),
            "follow-position resize must keep the dragged border on the pointer cell");

    require(storage::ScreenshotSettings().setSelectionResizeMode(
                QStringLiteral("follow_mouse_movement")),
            "failed to restore the follow-movement selection resize mode");
    const auto movementFollow = dragRightBorder();
    require(movementFollow.pressed == QRectF(10, 10, 20, 20),
            "follow-movement resize must not adjust the selection at press");
    require(movementFollow.released == QRectF(10, 10, 26, 20),
            "follow-movement resize must keep the press-time grab offset on the dragged border");
}

void eraserWheelUsesBrushCreationWidthOnly() {
    ScreenshotCaptureState captureState;
    captureState.sessionState = ScreenshotSessionState::Editing;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(0, 0, 200, 160));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();
    QList<int> directions;
    ScreenshotOverlayInputActions actions;
    actions.stepBrushFilterStrokeWidth = [&](int direction) {
        directions.append(direction);
        return true;
    };
    actions.stepStrokeWidth = [](int) {
        require(false, "eraser width must not use shape stroke editing");
        return false;
    };
    ScreenshotOverlayInputHandler handler({captureState, interaction, selection, intelligent,
                                           geometry, displays, std::move(actions)});
    interaction.setCanvasTool(ScreenshotActiveTool::BrushEraser);
    require(handler.handleWheel(nullptr, wheelInput({0, 120})) && directions == QList<int>{1},
            "screenshot brush eraser wheel reaches the shared creation width route");
    require(handler.handleWheel(nullptr, wheelInput({0, 120}, {0, -1})) &&
                directions == QList<int>{1, -1},
            "precise brush eraser wheel direction takes priority over estimated notches");
    require(!handler.handleWheel(nullptr, wheelInput({})) && directions.size() == 2,
            "zero wheel delta leaves brush eraser width unchanged");
    handler.setExternalDragActive(true);
    require(handler.handleWheel(nullptr, wheelInput({0, 120})) && directions.size() == 2,
            "external drag consumes the wheel without changing brush eraser creation width");
    handler.setExternalDragActive(false);
    for (const auto tool : {ScreenshotActiveTool::Eraser, ScreenshotActiveTool::RectangleEraser,
                            ScreenshotActiveTool::SmartEraser}) {
        interaction.setCanvasTool(tool);
        require(!handler.handleWheel(nullptr, wheelInput({0, 120})) && directions.size() == 2,
                "non-brush erasers do not expose a brush width wheel editor");
    }
    interaction.setCanvasTool(ScreenshotActiveTool::BrushEraser);
    interaction.enterScrollingCapture();
    require(!handler.handleWheel(nullptr, wheelInput({0, 120})) && directions.size() == 2,
            "scrolling capture retains its wheel input instead of editing an eraser width");
}

void completionGesturesUseSharedEligibilityAcrossTools() {
    using enum snow_shot::mouse::Action;
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);

    QStringList dispatched;
    bool commandEnabled = true;
    bool shortcutInputAllowed = true;
    QString availableCommand;
    int selectionPreparations = 0;
    int directCopies = 0;
    auto sessionStateAtDispatch = captureState.sessionState;
    ScreenshotOverlayInputActions actions;
    actions.localShortcutInputAllowed = [&] { return shortcutInputAllowed; };
    actions.canActivateScreenshotShortcut = [&](const QString& actionId) {
        return commandEnabled && actionId == availableCommand;
    };
    actions.prepareSelection = [&](ScreenshotSelectionIntent intent) {
        require(intent == ScreenshotSelectionIntent::SupersedeWithCommand,
                "a smart selection middle click must supersede the capture launch action");
        ++selectionPreparations;
    };
    actions.activateScreenshotShortcut = [&](const QString& actionId) {
        if (!commandEnabled) {
            return false;
        }
        sessionStateAtDispatch = captureState.sessionState;
        dispatched.append(actionId);
        return true;
    };
    actions.cancelCapture = [&] { dispatched.append(QStringLiteral("cancel_screenshot")); };
    actions.copySelectionToClipboard = [&]() { ++directCopies; };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        std::move(actions),
    });

    handler.handleMouseCompletion(ShotCopy, nullptr, {});
    handler.handleMouseCompletion(ShotSave, nullptr, {});
    require(dispatched.isEmpty(),
            "completion gestures must not run while the initial selection is active");

    selection.setSelectionRect(QRectF(1, 2, 20, 21));
    interaction.confirmSelection();
    handler.handleMouseCompletion(ShotCopy, nullptr, {});
    require(dispatched == QStringList{QStringLiteral("copy_to_clipboard")},
            "double-click must use the Copy toolbar command for the confirmed Move tool");

    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    handler.handleMouseCompletion(ShotSave, nullptr, {});
    require(dispatched ==
                QStringList{QStringLiteral("copy_to_clipboard"), QStringLiteral("save_as_file")},
            "middle-click must use its configured toolbar command for a drawing tool");

    const std::pair<snow_shot::mouse::Action, QString> commands[] = {
        {ShotCopy, QStringLiteral("copy_to_clipboard")},
        {ShotSave, QStringLiteral("save_as_file")},
        {ShotQuickSave, QStringLiteral("quick_save")},
        {ShotPin, QStringLiteral("pin_to_screen")},
        {ShotOcr, QStringLiteral("text_recognition")},
        {ShotOcrCopy, QStringLiteral("text_recognition_copy")}};
    for (const auto& [action, command] : commands) {
        const ScreenshotActiveTool tools[] = {
            ScreenshotActiveTool::Move,
            ScreenshotActiveTool::Select,
            ScreenshotActiveTool::Shape,
            ScreenshotActiveTool::Arrow,
            ScreenshotActiveTool::Line,
            ScreenshotActiveTool::Brush,
            ScreenshotActiveTool::RectangleHighlight,
            ScreenshotActiveTool::BrushHighlight,
            ScreenshotActiveTool::Eraser,
            ScreenshotActiveTool::RectangleEraser,
            ScreenshotActiveTool::BrushEraser,
            ScreenshotActiveTool::RectangleFilter,
            ScreenshotActiveTool::Watermark,
            ScreenshotActiveTool::Text,
            ScreenshotActiveTool::SequenceNumber,
            ScreenshotActiveTool::Ocr,
            ScreenshotActiveTool::Table,
            ScreenshotActiveTool::Qr,
            ScreenshotActiveTool::BrushFilter,
            ScreenshotActiveTool::Spotlight,
            ScreenshotActiveTool::Markdown,
            ScreenshotActiveTool::Html,
            ScreenshotActiveTool::AutoFilter,
            ScreenshotActiveTool::Latex,
        };
        for (int mode = 0; mode <= static_cast<int>(std::size(tools)); ++mode) {
            if (mode == static_cast<int>(std::size(tools))) {
                interaction.enterScrollingCapture();
            } else if (tools[mode] == ScreenshotActiveTool::Move) {
                interaction.setMoveTool(true, false);
            } else {
                interaction.setCanvasTool(tools[mode]);
            }
            {
                const auto trigger = [&] {
                    handler.handleMouseCompletion(action, nullptr, {10, 10});
                };
                dispatched.clear();
                trigger();
                require(dispatched == (command.isEmpty() ? QStringList{} : QStringList{command}),
                        "each completion gesture must dispatch its toolbar command exactly once, "
                        "including during scrolling capture; None must do nothing");
                dispatched.clear();
                commandEnabled = false;
                trigger();
                require(dispatched.isEmpty() && directCopies == 0,
                        "a disabled toolbar action must not fall back to a direct completion");
                commandEnabled = true;
                handler.setExternalDragActive(true);
                trigger();
                require(dispatched.isEmpty(),
                        "an external drag must suppress both completion gestures");
                handler.setExternalDragActive(false);
            }
        }
        dispatched.clear();
        selectionPreparations = 0;
        captureState.sessionState = ScreenshotSessionState::OverlayVisible;
        interaction.enterOverlayVisible(true);
        selection.setRegionType(ScreenshotRegionType::Rectangle);
        const QRect preview = selection.pixelSelection();
        const auto activatePreview = [&](QPointF position = {10, 10}) {
            handler.handleMouseCompletion(action, nullptr, position);
        };
        availableCommand = command;
        shortcutInputAllowed = false;
        activatePreview();
        shortcutInputAllowed = true;
        require(dispatched.isEmpty() && selectionPreparations == 0 &&
                    interaction.intelligentSelecting(),
                "text input must retain ownership during smart selection");
        commandEnabled = false;
        activatePreview();
        commandEnabled = true;
        require(dispatched.isEmpty() && selectionPreparations == 0 &&
                    interaction.intelligentSelecting(),
                "an unavailable command must leave the smart selection preview intact");
        activatePreview(QPointF(preview.right() + 1, preview.center().y()));
        require(dispatched.isEmpty() && selectionPreparations == 0 &&
                    interaction.intelligentSelecting(),
                "a release outside the preview leaves it unconfirmed");
        activatePreview();
        require(dispatched == QStringList{command} && selectionPreparations == 1 &&
                    !interaction.intelligentSelecting() && selection.pixelSelection() == preview &&
                    sessionStateAtDispatch == ScreenshotSessionState::Editing,
                "every selection action can complete the smart preview under the pointer");
        dispatched.clear();
        interaction.enterOverlayVisible(false);
        handler.handleMouseCompletion(ShotSave, nullptr, {});
        require(dispatched.isEmpty(), "middle-click must defer to unfinished manual selection");
        interaction.confirmSelection();
        interaction.setCanvasTool(ScreenshotActiveTool::Ocr);
        require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::All),
                "begin a selection drag before testing mouse action eligibility");
        handler.handleMouseCompletion(ShotCopy, nullptr, {});
        handler.handleMouseCompletion(ShotSave, nullptr, {});
        require(dispatched.isEmpty(), "mouse actions must defer to unfinished selection drags");
        interaction.finishDrag();
        interaction.confirmSelection();
        selection.setRegionType(ScreenshotRegionType::Polyline);
        selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
        handler.handleMouseCompletion(ShotCopy, nullptr, {});
        handler.handleMouseCompletion(ShotSave, nullptr, {});
        require(dispatched.isEmpty(), "mouse actions must defer to region construction");
        selection.cancelRegionOperation();
        handler.handleMouseCompletion(ShotCopy, nullptr, {});
        handler.handleMouseCompletion(ShotSave, nullptr, {});
        require(dispatched == QStringList{QStringLiteral("copy_to_clipboard"),
                                          QStringLiteral("save_as_file")},
                "each mouse action must resume after region construction ends");
        dispatched.clear();
        selection.clearSelection();
        handler.handleMouseCompletion(ShotCopy, nullptr, {});
        handler.handleMouseCompletion(ShotSave, nullptr, {});
        require(dispatched.isEmpty(), "mouse actions require a nonempty screenshot selection");
        selection.setSelectionRect(QRectF(1, 2, 20, 21));
    }

    dispatched.clear();
    interaction.setCanvasTool(ScreenshotActiveTool::Ocr);
    require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::All),
            "begin a selection drag with a non-drawing tool");
    handler.handleMouseCompletion(ShotCopy, nullptr, {});
    handler.handleMouseCompletion(ShotSave, nullptr, {});
    require(dispatched.isEmpty(), "neither gesture may complete an unfinished selection drag");
    interaction.finishDrag();
    interaction.confirmSelection();

    selection.setRegionType(ScreenshotRegionType::Polyline);
    selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
    handler.handleMouseCompletion(ShotCopy, nullptr, {});
    handler.handleMouseCompletion(ShotSave, nullptr, {});
    require(dispatched.isEmpty(), "both completion gestures must defer to region construction");
    selection.cancelRegionOperation();
    handler.handleMouseCompletion(ShotCopy, nullptr, {});
    handler.handleMouseCompletion(ShotSave, nullptr, {});
    require(dispatched ==
                QStringList{QStringLiteral("copy_to_clipboard"), QStringLiteral("save_as_file")},
            "both gestures resume after the region transaction ends");
    dispatched.clear();
    interaction.enterScrollingCapture();

    selection.clearSelection();
    handler.handleMouseCompletion(ShotCopy, nullptr, {});
    handler.handleMouseCompletion(ShotSave, nullptr, {});
    require(dispatched.isEmpty(), "scrolling completion requires a nonempty selection");
    handler.handleMouseCompletion(ShotCancel, nullptr, {});
    require(dispatched == QStringList{QStringLiteral("cancel_screenshot")},
            "Cancel works without any selection");
}

void colorCopyEndsCaptureOnlyAfterSuccessfulCopy() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();
    QWidget shortcutWindow;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    shortcutManager.addScopeWindow(&shortcutWindow);

    bool colorAvailable = false;
    int copyCalls = 0;
    int cancelCalls = 0;
    ScreenshotOverlayInputActions actions;
    actions.copyColorPickerColorToClipboard = [&]() {
        if (interaction.inactive()) {
            return false;
        }
        ++copyCalls;
        return colorAvailable;
    };
    actions.cancelCapture = [&]() {
        require(colorAvailable && copyCalls > cancelCalls,
                "capture must close only after a successful color copy");
        ++cancelCalls;
        interaction.reset();
    };
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});
    ScreenshotOverlayShortcutController shortcutController(shortcutManager, handler, interaction,
                                                           intelligent, actions);
    require(!dispatchShortcut(shortcutWindow, Qt::Key_C) && copyCalls == 1 && cancelCalls == 0 &&
                !interaction.inactive(),
            "a failed color copy must keep the capture open");
    colorAvailable = true;
    require(dispatchShortcut(shortcutWindow, Qt::Key_C) && copyCalls == 2 && cancelCalls == 1 &&
                interaction.inactive(),
            "a successful color copy must end the capture");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_C) && copyCalls == 2 && cancelCalls == 1,
            "an inactive capture must not copy or close again");

    interaction.beginCapture();
    interaction.enterOverlayVisible(true);
    require(dispatchShortcut(shortcutWindow, Qt::Key_C) && copyCalls == 3 && cancelCalls == 2 &&
                interaction.inactive(),
            "copying a color during initial selection must also end the capture");
}

void sharedShiftShortcutChoosesResizeOrColorFormat() {
    const storage::ScreenshotShortcutSettings shortcutSettings;
    const snow_shot::shortcuts::ShortcutBindingList originalAspectShortcuts =
        shortcutSettings.keepSelectionWidthAndHeightConsistent();
    require(shortcutSettings.setKeepSelectionWidthAndHeightConsistent({QStringLiteral("Shift")}),
            "failed to establish the default aspect shortcut");

    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 10, 40, 20));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();
    QWidget shortcutWindow;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    shortcutManager.addScopeWindow(&shortcutWindow);

    int colorFormatCycles = 0;
    ScreenshotOverlayInputActions actions;
    actions.cycleColorPickerFormat = [&colorFormatCycles]() {
        ++colorFormatCycles;
        return true;
    };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        actions,
    });
    ScreenshotOverlayShortcutController shortcutController(shortcutManager, handler, interaction,
                                                           intelligent, actions);

    require(dispatchShortcut(shortcutWindow, Qt::Key_Shift),
            "idle Shift press without a modifier flag was not reserved for its contextual action");
    require(colorFormatCycles == 0,
            "default Shift changed color format before its resize intent was known");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Shift) && colorFormatCycles == 1,
            "idle default Shift did not switch color format exactly once on release");

    for (const auto transition : {QEvent::Hide, QEvent::WindowDeactivate, QEvent::None}) {
        selection.setSelectionRect(QRectF(10, 10, 40, 20));
        interaction.confirmSelection();
        require(dispatchShortcut(shortcutWindow, Qt::Key_Shift, Qt::ShiftModifier) &&
                    dispatchShortcut(shortcutWindow, Qt::Key_Space, Qt::ShiftModifier),
                "temporary selection modifiers did not activate");
        if (transition == QEvent::None) {
            const auto suspension = shortcutManager.suspendInput();
            shortcutManager.resumeInput(suspension);
        } else {
            QEvent event(transition);
            QCoreApplication::sendEvent(&shortcutWindow, &event);
        }
        static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Space));
        static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Shift));
        require(colorFormatCycles == 1, "canceling Shift must not cycle the color format");
        handler.handleMousePress(nullptr, QPointF(50, 20));
        require(interaction.dragMode() == ScreenshotSelectionDragMode::Right,
                "canceled Space must not leave whole-selection movement enabled");
        handler.handleMouseMove(nullptr, QPointF(90, 20));
        handler.handleMouseRelease(nullptr, QPointF(90, 20));
        require(selection.normalizedSelection().size() == QSizeF(80, 20),
                "canceled Shift must not constrain a later resize");
    }
    selection.setSelectionRect(QRectF(10, 10, 40, 20));
    interaction.confirmSelection();

    require(dispatchShortcut(shortcutWindow, Qt::Key_Shift, Qt::ShiftModifier),
            "pre-held default Shift did not activate the aspect shortcut");
    handler.handleMousePress(nullptr, QPointF(50, 20));
    require(interaction.dragging() && interaction.dragMode() == ScreenshotSelectionDragMode::Right,
            "pre-held Shift did not allow the edge resize to begin");
    handler.handleMouseMove(nullptr, QPointF(90, 20));
    handler.handleMouseRelease(nullptr, QPointF(90, 20));
    const QRectF shiftResized = selection.normalizedSelection();
    require(shiftResized.size() == QSizeF(80, 80),
            "pre-held default Shift did not keep the selection width and height equal");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Shift) && colorFormatCycles == 1,
            "using default Shift for a resize also switched color format");

    selection.setSelectionRect(QRectF(10, 10, 40, 20));
    interaction.confirmSelection();
    require(dispatchShortcut(shortcutWindow, Qt::Key_Shift, Qt::ShiftModifier),
            "Shift did not activate before whole-selection movement");
    require(dispatchShortcut(shortcutWindow, Qt::Key_Space, Qt::ShiftModifier),
            "Shift followed by Space did not activate whole-selection movement");
    handler.handleMousePress(nullptr, QPointF(20, 15));
    handler.handleMouseMove(nullptr, QPointF(25, 15));
    handler.handleMouseRelease(nullptr, QPointF(25, 15));
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Space, Qt::ShiftModifier),
            "Space release did not clear the whole-selection modifier");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Shift) && colorFormatCycles == 1,
            "Shift plus whole-selection movement also switched color format");

    // The overlay starts in intelligent-selection mode; the aspect shortcut
    // must arm there so it can be held before the selection drag begins.
    interaction.enterOverlayVisible(true);
    selection.clearSelection();
    require(dispatchShortcut(shortcutWindow, Qt::Key_Shift, Qt::ShiftModifier),
            "pre-held Shift was rejected before any selection existed");
    handler.handleMousePress(nullptr, QPointF(50, 50));
    handler.handleMouseMove(nullptr, QPointF(90, 75));
    require(interaction.dragging() &&
                interaction.dragMode() == ScreenshotSelectionDragMode::Marquee,
            "an intelligent-selection press did not convert into a marquee drag");
    require(selection.normalizedSelection().size() == QSizeF(41, 41),
            "pre-held Shift did not keep the new selection width and height equal");
    handler.handleMouseRelease(nullptr, QPointF(90, 75));
    require(interaction.movingSelection(),
            "releasing the constrained marquee did not confirm the selection");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Shift) && colorFormatCycles == 1,
            "using pre-held Shift for a new selection also switched color format");

    require(shortcutSettings.setKeepSelectionWidthAndHeightConsistent({QStringLiteral("K")}),
            "failed to remap the aspect shortcut");
    shortcutController.reloadConfiguredShortcuts();
    require(dispatchShortcut(shortcutWindow, Qt::Key_Shift, Qt::ShiftModifier) &&
                colorFormatCycles == 2,
            "Shift did not switch color format after the aspect shortcut was remapped");
    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Shift));

    selection.setSelectionRect(QRectF(10, 10, 40, 20));
    interaction.confirmSelection();
    require(dispatchShortcut(shortcutWindow, Qt::Key_K),
            "pre-held remapped aspect shortcut was not handled");
    handler.handleMousePress(nullptr, QPointF(50, 20));
    handler.handleMouseMove(nullptr, QPointF(90, 20));
    handler.handleMouseRelease(nullptr, QPointF(90, 20));
    const QRectF remappedResized = selection.normalizedSelection();
    require(remappedResized.size() == QSizeF(80, 80),
            "pre-held remapped shortcut did not keep the selection width and height equal");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_K) && colorFormatCycles == 2,
            "remapped aspect shortcut unexpectedly switched color format");

    require(shortcutSettings.setKeepSelectionWidthAndHeightConsistent(originalAspectShortcuts),
            "failed to restore the aspect shortcut after contextual input test");
}

void selectAllShortcutSelectsCurrentScreenThenDesktop() {
    for (int stage = 0; stage < 4; ++stage) {
        ScreenshotCaptureState capture;
        capture.sessionState = ScreenshotSessionState::OverlayVisible;
        ScreenshotDisplaySession displays;
        auto left = display(QStringLiteral("left"), QStringLiteral("Left"),
                            QRect(-800, -120, 800, 600), {});
        left.logicalRect = left.physicalRect;
        left.logicalToPhysicalScale = 1.0;
        left.geometryResolved = true;
        auto right = display(QStringLiteral("right"), QStringLiteral("Right"),
                             QRect(0, -120, 1200, 800), {});
        right.logicalRect = QRect(0, -60, 600, 400);
        right.logicalToPhysicalScale = 2.0;
        right.geometryResolved = true;
        displays.appendDisplay(left);
        displays.appendDisplay(right);
        auto inactive = display(QStringLiteral("inactive"), QStringLiteral("Inactive"),
                                QRect(-2000, -1000, 400, 300), {});
        inactive.active = false;
        displays.appendDisplay(inactive);
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        ScreenshotSelectionModel selection;
        require(
            selection.setAspectRatioPreset(ScreenshotSelectionAspectRatioPreset::Square, {}, 1.0),
            "arm a remembered aspect ratio for full-screen selection");
        if (stage == 0)
            selection.setSelectionRect(displays.displayAt(1).canvasRect);
        if (stage == 2)
            selection.setSelectionRegion(
                QRegion(QRect(40, 20, 60, 40)).united(QRect(820, 20, 100, 60)));
        if (stage == 3) {
            QPainterPath triangle;
            triangle.moveTo(820, 20);
            triangle.lineTo(920, 20);
            triangle.lineTo(870, 80);
            triangle.closeSubpath();
            selection.setSelectionRegion(
                ScreenshotRegionGeometry::fromPath(triangle, ScreenshotRegionType::Polyline));
        }
        ScreenshotIntelligentSelectionModel intelligent;
        intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
        ScreenshotInteractionState interaction;
        interaction.enterOverlayVisible(stage == 0);
        if (stage >= 2)
            interaction.setMoveTool(true, true);
        QWidget receiver;
        snow_shot::presentation::WindowShortcutManager manager;
        manager.addScopeWindow(&receiver);
        int preparations = 0;
        int confirmations = 0;
        int presentations = 0;
        int replacements = 0;
        bool inputAllowed = true;
        QPoint cursor(120, 80);
        ScreenshotOverlayInputActions actions;
        actions.currentLogicalCursorPosition = [&] { return cursor; };
        actions.localShortcutInputAllowed = [&] { return inputAllowed; };
        actions.prepareSelection = [&](ScreenshotSelectionIntent intent) {
            if (intent == ScreenshotSelectionIntent::SupersedeWithCommand)
                ++preparations;
            else
                ++replacements;
        };
        actions.showToolbar = [&] { ++presentations; };
        actions.selectionConfirmed = [&] { ++confirmations; };
        ScreenshotOverlayInputHandler handler(
            {capture, interaction, selection, intelligent, geometry, displays, actions});
        ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                      actions);
        const QRect originalSelection = selection.pixelSelection();
        inputAllowed = false;
        static_cast<void>(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier));
        require(selection.pixelSelection() == originalSelection && preparations == 0,
                "text input ownership must suppress full-screen selection");
        QLineEdit editor(&receiver);
        editor.setText(QStringLiteral("editable text"));
        editor.setCursorPosition(0);
        static_cast<void>(dispatchShortcut(editor, Qt::Key_A, Qt::ControlModifier));
        require(editor.selectedText() == editor.text() && preparations == 0,
                "Ctrl+A must remain available to text editors");
        inputAllowed = true;
        static_cast<void>(
            dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier | Qt::AltModifier));
        require(preparations == 0, "full-screen selection must require the exact shortcut");
        for (const int slot : {1, 0}) {
            cursor = displays.displayAt(slot).logicalRect.center();
            require(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier),
                    "Ctrl+A must select the current screen in each selection mode");
            const QRect expected = displays.displayAt(slot).canvasRect;
            require(selection.pixelSelection() == expected && selection.rectangular() &&
                        selection.selectionRegion().boundingRect() == expected &&
                        selection.aspectRatioPreset() ==
                            ScreenshotSelectionAspectRatioPreset::Free &&
                        interaction.movingSelection() && !interaction.dragging() &&
                        capture.sessionState == ScreenshotSessionState::Editing &&
                        !intelligent.pressActive(),
                    "full-screen selection must replace the old region with exact display bounds");
            const int count = slot == 1 ? 1 : 2;
            require(preparations == 0 && replacements == count && confirmations == count &&
                        presentations == count,
                    "full-screen selection must confirm without replacing the capture action");
            static_cast<void>(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier, true));
            require(confirmations == count, "held Ctrl+A must not repeat selection confirmation");
            static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_A, Qt::ControlModifier));
        }

        const QRect desktop(0, 0, 2000, 800);
        const auto selectAndExpect = [&](const QRect& expected) {
            const int count = confirmations + 1;
            require(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier),
                    "a fresh Ctrl+A press must select a screen or expand to the desktop");
            require(selection.pixelSelection() == expected && selection.rectangular() &&
                        preparations == 0 && replacements == count && confirmations == count &&
                        presentations == count,
                    "Ctrl+A must confirm the exact target once, excluding inactive displays");
            static_cast<void>(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier, true));
            require(selection.pixelSelection() == expected && confirmations == count,
                    "holding Ctrl+A must not expand or reconfirm the selection");
            static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_A, Qt::ControlModifier));
        };
        selectAndExpect(desktop);
        cursor = right.logicalRect.center();
        selectAndExpect(desktop);

        // A custom region with screen-sized bounds has not selected the whole screen.
        const QRect screen = displays.displayAt(1).canvasRect;
        QPainterPath triangle;
        triangle.moveTo(screen.x(), screen.y());
        triangle.lineTo(screen.x() + screen.width(), screen.y());
        triangle.lineTo(screen.center().x(), screen.y() + screen.height());
        triangle.closeSubpath();
        selection.setSelectionRegion(
            ScreenshotRegionGeometry::fromPath(triangle, ScreenshotRegionType::Polyline));
        require(selection.pixelSelection() == screen, "custom region must span the current screen");
        selectAndExpect(screen);
        selectAndExpect(desktop);

        selection.setSelectionRegion(QRegion(desktop).subtracted(QRect(100, 100, 100, 100)));
        selectAndExpect(screen);

        const QRect confirmed = selection.pixelSelection();
        const int confirmedCount = confirmations;
        const auto rejectShortcut = [&] {
            static_cast<void>(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier));
            require(selection.pixelSelection() == confirmed && confirmations == confirmedCount,
                    "ineligible Ctrl+A must leave the current selection untouched");
        };
        interaction.enterScrollingCapture();
        rejectShortcut();
        interaction.reset();
        rejectShortcut();
        interaction.setCanvasTool(ScreenshotActiveTool::Shape);
        rejectShortcut();
        interaction.setMoveTool(true, false);
        handler.setExternalDragActive(true);
        rejectShortcut();
        handler.setExternalDragActive(false);
        require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::All),
                "start an active selection move");
        rejectShortcut();
        interaction.cancelDrag();
        selection.setDraftRegion(ScreenshotRegionGeometry(QRect(10, 10, 40, 40)));
        static_cast<void>(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier));
        require(selection.constructionActive() &&
                    selection.pixelSelection() == QRect(10, 10, 40, 40) &&
                    confirmations == confirmedCount,
                "Ctrl+A must leave an unfinished region draft untouched");
        selection.clearDraftRegion();
        selection.setSelectionRect(confirmed);
        selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
        const QRect pending = selection.pixelSelection();
        static_cast<void>(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier));
        require(selection.regionOperationActive() && selection.pixelSelection() == pending &&
                    confirmations == confirmedCount,
                "Ctrl+A must not interrupt an active region operation");
        selection.cancelRegionOperation();
        displays.startup = std::make_shared<ScreenshotStartupContext>();
        displays.startup->phase = ScreenshotStartupContext::Phase::Preparing;
        rejectShortcut();
        displays.startup.reset();
        cursor = QPoint(900, 900);
        rejectShortcut();
        displays.displayAt(0).active = false;
        cursor = left.logicalRect.center();
        rejectShortcut();
    }
}

void selectAllShortcutWithSingleScreen() {
    for (const bool canvasUsesPoints : {false, true}) {
        ScreenshotCaptureState capture;
        ScreenshotDisplaySession displays;
        auto screen = display(QStringLiteral("only"), QStringLiteral("Only"),
                              QRect(-1200, -400, 1200, 800), {});
        screen.logicalRect = QRect(-800, -200, 800, 400);
        screen.logicalToPhysicalScale = 1.5;
        screen.canvasUsesPoints = canvasUsesPoints;
        screen.geometryResolved = true;
        displays.appendDisplay(screen);
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.enterOverlayVisible(false);
        QWidget receiver;
        snow_shot::presentation::WindowShortcutManager manager;
        manager.addScopeWindow(&receiver);
        int confirmations = 0;
        ScreenshotOverlayInputActions actions;
        actions.currentLogicalCursorPosition = [&] { return screen.logicalRect.center(); };
        actions.selectionConfirmed = [&] { ++confirmations; };
        ScreenshotOverlayInputHandler handler(
            {capture, interaction, selection, intelligent, geometry, displays, actions});
        ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                      actions);
        for (int count = 1; count <= 3; ++count) {
            require(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier),
                    "Ctrl+A must remain available with one screen");
            require(selection.pixelSelection() == displays.displayAt(0).canvasRect &&
                        selection.rectangular() && interaction.movingSelection() &&
                        confirmations == count,
                    "repeated Ctrl+A must retain the single display's exact canvas extent");
            static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_A, Qt::ControlModifier));
        }
    }
}

void selectAllShortcutHandsConfirmedRegionToPendingRecording() {
    for (const bool smartSelection : {false, true}) {
        ScreenshotCaptureState capture;
        capture.sessionState = ScreenshotSessionState::OverlayVisible;
        ScreenshotDisplaySession displays;
        auto screen = display(QStringLiteral("recording"), QStringLiteral("Recording"),
                              QRect(-1200, -300, 1200, 600), {});
        screen.logicalRect = QRect(-800, -200, 800, 400);
        screen.logicalToPhysicalScale = 1.5;
        screen.geometryResolved = true;
        displays.appendDisplay(screen);
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRect(10, 20, 80, 60));
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.enterOverlayVisible(smartSelection);
        QObject recordingOwner;
        bool pendingRecording = true;
        int confirmations = 0;
        int toolbarShows = 0;
        int recordingOpens = 0;
        QRect recordingRegion;
        ScreenshotOverlayInputActions actions;
        actions.currentLogicalCursorPosition = [&] { return screen.logicalRect.center(); };
        actions.prepareSelection = [&](ScreenshotSelectionIntent intent) {
            if (intent == ScreenshotSelectionIntent::SupersedeWithCommand)
                pendingRecording = false;
        };
        actions.showToolbar = [&] { ++toolbarShows; };
        actions.selectionConfirmed = [&] {
            ++confirmations;
            if (!std::exchange(pendingRecording, false))
                return;
            snow_shot::presentation::recording::startScreenshotRecording(
                selection.pixelSelection(), geometry.canvasOrigin(),
                {recordingOwner, [] { return true; },
                 [&] {
                     interaction.reset();
                     selection.clearSelection();
                     capture.sessionState = ScreenshotSessionState::IdlePrepared;
                 },
                 [&](const QRect& region) {
                     ++recordingOpens;
                     recordingRegion = region;
                 }});
        };
        ScreenshotOverlayInputHandler handler(
            {capture, interaction, selection, intelligent, geometry, displays, actions});
        QWidget receiver;
        snow_shot::presentation::WindowShortcutManager manager;
        manager.addScopeWindow(&receiver);
        ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                      actions);
        require(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier) && confirmations == 1 &&
                    interaction.inactive() && selection.pixelSelection().isEmpty() &&
                    toolbarShows == 0 && recordingOpens == 0,
                "Ctrl+A must hand off the pending recording before presenting screenshot tools");
        static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_A, Qt::ControlModifier));
        QCoreApplication::processEvents();
        require(recordingOpens == 1 && recordingRegion == screen.physicalRect && toolbarShows == 0,
                "recording must open once with the full display's physical bounds after cleanup");
    }
}

void previousSelectionShortcutUsesSharedConfirmation() {
    const storage::ScreenshotShortcutSettings settings;
    const auto original = settings.allShortcuts();
    const auto restoreShortcuts = qScopeGuard(
        [&] { require(settings.setAllShortcutsAtomic(original), "restore selection shortcuts"); });
    for (const Qt::Key key : {Qt::Key_R, Qt::Key_K}) {
        auto configured = original;
        configured.insert(QStringLiteral("select_previously_selected_area"),
                          {key == Qt::Key_R ? QStringLiteral("R") : QStringLiteral("K")});
        require(settings.setAllShortcutsAtomic(configured), "configure previous selection key");
        for (int stage = 0; stage < 3; ++stage) {
            for (const bool quickAction : {false, true}) {
                for (const bool complexRegion : {false, true}) {
                    ScreenshotCaptureState capture;
                    capture.sessionState = ScreenshotSessionState::OverlayVisible;
                    ScreenshotDisplaySession displays;
                    displays.appendDisplay(display(QStringLiteral("main"), QStringLiteral("Main"),
                                                   QRect(0, 0, 300, 200), {}));
                    ScreenshotGeometryMapper geometry;
                    geometry.rebuild(displays);
                    ScreenshotSelectionModel selection;
                    require(selection.setAspectRatioPreset(
                                ScreenshotSelectionAspectRatioPreset::Square, {}, 1.0),
                            "seed remembered aspect ratio before restoring selection");
                    selection.setSelectionRect(QRectF(10, 10, 50, 50));
                    ScreenshotIntelligentSelectionModel intelligent;
                    intelligent.beginCaptureSession(
                        snow_shot::SmartSelectionMode::WindowSubElement);
                    ScreenshotInteractionState interaction;
                    interaction.enterOverlayVisible(stage == 0);
                    if (stage == 2) {
                        interaction.setMoveTool(true, false);
                        capture.sessionState = ScreenshotSessionState::Editing;
                    }
                    intelligent.beginPress(QPointF(20, 20), selection.normalizedSelection());
                    ScreenshotSelectionParams previous;
                    previous.selection = QRect(40, 30, 120, 60);
                    previous.radius = 6;
                    previous.shadowWidth = 8;
                    previous.lockDragAspectRatio = true;
                    if (complexRegion) {
                        previous.region =
                            QRegion(QRect(40, 30, 50, 60)).united(QRect(110, 30, 50, 60));
                    }
                    bool available = false;
                    bool pending = quickAction;
                    int confirmations = 0;
                    int executions = 0;
                    int presentations = 0;
                    int preparations = 0;
                    ScreenshotOverlayInputActions actions;
                    actions.prepareSelection = [&](ScreenshotSelectionIntent intent) {
                        require(intent == ScreenshotSelectionIntent::SupersedeWithCommand,
                                "toolbar commands explicitly supersede the launch action");
                        ++preparations;
                        pending = false;
                    };
                    actions.showToolbar = [&] {
                        if (!quickAction)
                            ++presentations;
                    };
                    actions.selectionConfirmed = [&] {
                        require(
                            capture.sessionState == ScreenshotSessionState::Editing &&
                                interaction.movingSelection() && !intelligent.pressActive() &&
                                selection.pixelSelection() == previous.selection &&
                                selection.selectionRegion() ==
                                    previous.region.value_or(
                                        ScreenshotRegionGeometry(previous.selection)),
                            "restoration must publish its committed geometry before notification");
                        ++confirmations;
                        if (std::exchange(pending, false))
                            ++executions;
                    };
                    ScreenshotOverlayInputHandler handler({capture, interaction, selection,
                                                           intelligent, geometry, displays,
                                                           actions});
                    actions.selectPreviousSelection = [&] {
                        return available && handler.restorePreviousSelection(previous);
                    };
                    QWidget receiver;
                    snow_shot::presentation::WindowShortcutManager manager;
                    manager.addScopeWindow(&receiver);
                    ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction,
                                                                  intelligent, actions);
                    require(!dispatchShortcut(receiver, key) && confirmations == 0 &&
                                pending == quickAction && intelligent.pressActive(),
                            "missing previous selection must preserve the pending action");
                    available = true;
                    require(
                        dispatchShortcut(receiver, key) && confirmations == 1 &&
                            executions == (quickAction ? 1 : 0) && !pending && preparations == 0 &&
                            presentations == (quickAction ? 0 : 1) &&
                            selection.cornerRadius() == previous.radius &&
                            selection.shadowWidth() == previous.shadowWidth,
                        "R must confirm restored selection and execute its pending action once");
                    static_cast<void>(dispatchShortcut(receiver, key, Qt::NoModifier, true));
                    static_cast<void>(dispatchShortcutRelease(receiver, key));
                    handler.handleMouseRelease(nullptr, QPointF(20, 20));
                    require(
                        confirmations == 1 && executions == (quickAction ? 1 : 0),
                        "held R and stale mouse release must not reconfirm the restored selection");

                    require(dispatchShortcut(receiver, key) && confirmations == 2 &&
                                executions == (quickAction ? 1 : 0),
                            "later restoration must not replay an already consumed quick action");
                    static_cast<void>(dispatchShortcutRelease(receiver, key));

                    pending = quickAction;
                    const auto beforeUnavailable = selection.params(QRect(0, 0, 300, 200));
                    previous.region = ScreenshotRegionGeometry(QRect(500, 500, 20, 20));
                    require(!dispatchShortcut(receiver, key) && confirmations == 2 &&
                                pending == quickAction &&
                                selection.params(QRect(0, 0, 300, 200)) == beforeUnavailable &&
                                interaction.movingSelection() &&
                                capture.sessionState == ScreenshotSessionState::Editing,
                            "unavailable Previous must preserve the selection and pending action");
                    selection.setSelectionRect(QRectF(40, 30, 120, 60));
                    previous.region.reset();
                    handler.confirmSelection();
                    require(confirmations == 3 && executions == (quickAction ? 2 : 0),
                            "normal confirmation after failed restoration must still execute the "
                            "action");
                }
            }
        }
    }
}

void selectionHistoryShortcutsKeepShiftContextAndConfiguration(const QString& root) {
    const storage::ScreenshotShortcutSettings settings;
    const auto original = settings.allShortcuts();
    const auto restoreShortcuts = qScopeGuard(
        [&] { require(settings.setAllShortcutsAtomic(original), "restore selection shortcuts"); });
    auto configured = original;
    configured.insert(QStringLiteral("select_previously_selected_area"), {QStringLiteral("R")});
    configured.insert(QStringLiteral("select_next_previously_selected_area"),
                      {QStringLiteral("Shift+R")});
    configured.insert(QStringLiteral("keep_selection_width_and_height_consistent"),
                      {QStringLiteral("Shift")});
    require(settings.setAllShortcutsAtomic(configured), "configure selection history chords");

    SelectionHistoryFixture fixture(root);
    const auto older = selectionHistoryParams(QRect(20, 10, 50, 30), 4, 6, QColor(10, 30, 50, 90));
    const auto newest = selectionHistoryParams(QRect(100, 35, 80, 40), 12, 9, QColor(50, 80, 110));
    fixture.commit(fixture.entry(older, 0));
    fixture.commit(fixture.entry(newest, 1));
    fixture.interaction.setMoveTool(true, false);
    ScreenshotCaptureState capture;
    capture.sessionState = ScreenshotSessionState::Editing;
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(fixture.displays);
    int colorFormatCycles = 0;
    int confirmations = 0;
    int forwardCalls = 0;
    ScreenshotOverlayInputActions actions;
    actions.cycleColorPickerFormat = [&] {
        ++colorFormatCycles;
        return true;
    };
    actions.selectionConfirmed = [&] { ++confirmations; };
    ScreenshotOverlayInputHandler handler({capture, fixture.interaction, fixture.selection,
                                           fixture.intelligent, geometry, fixture.displays,
                                           actions});
    const auto apply = [&](const auto& params) { return handler.restorePreviousSelection(params); };
    actions.selectPreviousSelection = [&] {
        return fixture.history->browsePreviousSelection(fixture.target(), apply);
    };
    actions.selectNextPreviousSelection = [&] {
        ++forwardCalls;
        return fixture.history->browseNextSelection(fixture.target(), apply);
    };
    QWidget receiver;
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&receiver);
    ScreenshotOverlayShortcutController shortcuts(manager, handler, fixture.interaction,
                                                  fixture.intelligent, actions);
    const auto forwardChord = [&](bool expected) {
        require(dispatchShortcut(receiver, Qt::Key_Shift), "arm the physical Shift hold");
        require(dispatchShortcut(receiver, Qt::Key_R, Qt::ShiftModifier) == expected,
                "Shift+R must follow selection history availability");
        static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_R, Qt::ShiftModifier));
        static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_Shift));
        require(colorFormatCycles == 0, "Shift+R release must not cycle the color format");
    };
    forwardChord(false);
    require(forwardCalls == 1 && confirmations == 0,
            "forward history before browsing must not confirm a selection");
    for (const auto& expected : {newest, older}) {
        require(dispatchShortcut(receiver, Qt::Key_R) &&
                    fixture.selection.params(fixture.bounds) == expected,
                "R must traverse screenshot selection history");
        static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_R));
    }
    require(confirmations == 2, "backward browsing must confirm once per physical R press");
    require(dispatchShortcut(receiver, Qt::Key_Shift) &&
                dispatchShortcut(receiver, Qt::Key_R, Qt::ShiftModifier) &&
                fixture.selection.params(fixture.bounds) == newest && forwardCalls == 2 &&
                confirmations == 3,
            "physical Shift+R must restore the newer selection and effects");
    static_cast<void>(dispatchShortcut(receiver, Qt::Key_R, Qt::ShiftModifier, true));
    static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_R, Qt::ShiftModifier));
    static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_Shift));
    require(forwardCalls == 2 && confirmations == 3 && colorFormatCycles == 0,
            "held forward history must ignore repeat and suppress standalone Shift effects");
    forwardChord(false);
    require(forwardCalls == 3 && confirmations == 3 &&
                fixture.selection.params(fixture.bounds) == newest,
            "the forward endpoint must preserve selection and confirmation state");
    require(dispatchShortcut(receiver, Qt::Key_Shift) &&
                dispatchShortcutRelease(receiver, Qt::Key_Shift) && colorFormatCycles == 1,
            "a standalone Shift tap must retain its color-format action");

    const QString forwardId = QStringLiteral("select_next_previously_selected_area");
    require(settings.setShortcuts(forwardId, {QStringLiteral("Alt+F10")}),
            "remap forward selection history");
    shortcuts.reloadConfiguredShortcuts();
    require(!dispatchShortcut(receiver, Qt::Key_R, Qt::ShiftModifier) && forwardCalls == 3,
            "remapping forward history must remove its Shift+R default");
    static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_R, Qt::ShiftModifier));
    require(dispatchShortcut(receiver, Qt::Key_R), "browse backward before the remapped command");
    static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_R));
    require(dispatchShortcut(receiver, Qt::Key_F10, Qt::AltModifier) && forwardCalls == 4 &&
                confirmations == 5 && fixture.selection.params(fixture.bounds) == newest,
            "the configured forward key must restore the newer selection");
    static_cast<void>(dispatchShortcut(receiver, Qt::Key_F10, Qt::AltModifier, true));
    static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_F10, Qt::AltModifier));
    require(forwardCalls == 4 && confirmations == 5,
            "remapped forward history must ignore auto-repeat");
    require(settings.setShortcuts(forwardId, {}), "disable forward selection history");
    shortcuts.reloadConfiguredShortcuts();
    require(dispatchShortcut(receiver, Qt::Key_R),
            "backward history remains independently enabled");
    static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_R));
    require(!dispatchShortcut(receiver, Qt::Key_F10, Qt::AltModifier) && forwardCalls == 4 &&
                confirmations == 6 && fixture.selection.params(fixture.bounds) == older,
            "an unassigned forward shortcut must not navigate or confirm");
    static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_F10, Qt::AltModifier));
}

void smartSelectionWheelAccumulatesMovement() {
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    QVector<QRectF> layers;
    for (int i = 0; i < 16; ++i)
        layers.append(QRectF(50 - i, 50 - i, 20 + i * 2, 20 + i * 2));
    require(intelligent.applyCanvasHitPath(layers, QRectF(0, 0, 200, 200), 1),
            "smart wheel fixture must expose nested layers");
    selection.setSelectionRect(intelligent.currentSelection());
    int requests = 0;
    ScreenshotOverlayInputActions actions;
    actions.requestUiSelectorHitTest = [&](const QPoint&) { ++requests; };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    ScreenshotOverlayEventAdapter adapter;
    adapter.setEventTargets(handler, [] {});
    const auto scroll = [&](QPoint pixels, QPoint angles, Qt::ScrollPhase phase,
                            quint64 timestamp = 0,
                            Qt::MouseEventSource source = Qt::MouseEventNotSynthesized) {
        QWheelEvent event(QPointF(60, 60), QPointF(60, 60), pixels, angles, Qt::NoButton,
                          Qt::NoModifier, phase, false, source);
        event.setTimestamp(timestamp);
        require(adapter.handleOverlayWheel(nullptr, event),
                "smart selection must consume its wheel gesture");
    };
    const auto expectLayer = [&](int index, const char* message) {
        require(intelligent.index() == index && selection.normalizedSelection() == layers[index],
                message);
    };
    scroll({}, {}, Qt::ScrollBegin);
    scroll(QPoint(20, 0), {}, Qt::ScrollUpdate);
    expectLayer(0, "empty and horizontal scroll input must not switch layers");
    scroll(QPoint(0, 1), {}, Qt::ScrollUpdate);
    expectLayer(1, "the first precise scroll point must switch one layer immediately");
    for (int i = 0; i < 99; ++i)
        scroll(QPoint(0, 1), {}, Qt::ScrollUpdate);
    expectLayer(1, "small trackpad updates must accumulate without switching every event");
    scroll(QPoint(0, 1), {}, Qt::ScrollUpdate);
    expectLayer(2, "continued scrolling must switch after another 100 points");
    scroll(QPoint(0, 250), {}, Qt::ScrollUpdate);
    expectLayer(4, "coalesced movement must switch all accumulated layers");
    scroll(QPoint(0, 50), {}, Qt::ScrollUpdate);
    expectLayer(5, "coalesced movement must retain its remainder");
    const int activeRequests = requests;
    scroll(QPoint(0, 500), {}, Qt::ScrollMomentum);
    scroll(QPoint(0, 500), {}, Qt::ScrollEnd);
    expectLayer(5, "momentum and scroll-end deltas must not switch layers");
    require(requests == activeRequests, "momentum and scroll end must not request hit tests");
    scroll(QPoint(0, 1), {}, Qt::ScrollBegin);
    expectLayer(6, "a new gesture must respond immediately in the same direction");
    scroll(QPoint(0, -1), {}, Qt::ScrollUpdate);
    expectLayer(5, "direction reversal must switch one layer immediately");
    scroll({}, {}, Qt::ScrollEnd);
    scroll({}, QPoint(0, 1), Qt::NoScrollPhase, 1000);
    expectLayer(6, "a small angle-only wheel input must switch immediately");
    scroll({}, QPoint(0, 119), Qt::NoScrollPhase, 1010);
    expectLayer(6, "angle-only updates must accumulate within a burst");
    scroll({}, QPoint(0, 1), Qt::NoScrollPhase, 1020);
    expectLayer(7, "continued angle scrolling must advance once per notch");
    scroll({}, QPoint(0, 1), Qt::NoScrollPhase, 2000);
    expectLayer(8, "a wheel burst after an idle gap must switch immediately");
    scroll({}, QPoint(0, -240), Qt::NoScrollPhase, 2010);
    expectLayer(6, "angle reversal must apply every reverse notch");
    scroll(QPoint(0, -1), {}, Qt::NoScrollPhase, 2020);
    expectLayer(5, "switching delta units must start a fresh sequence");
    handler.resetTransientShortcuts();
    scroll(QPoint(0, -1), {}, Qt::NoScrollPhase, 2030);
    expectLayer(4, "capture input reset must clear pending scroll state");
    scroll(QPoint(0, 10000), {}, Qt::ScrollBegin);
    expectLayer(15, "large scroll movement must clamp to the outermost layer");
    scroll(QPoint(0, -1), {}, Qt::ScrollUpdate);
    expectLayer(14, "reversal at the layer limit must respond immediately");
    scroll(QPoint(0, -10000), {}, Qt::ScrollUpdate);
    expectLayer(0, "large reverse movement must clamp to the deepest layer");
#ifdef Q_OS_MACOS
    scroll({}, {}, Qt::ScrollEnd);
    scroll(QPoint(0, 2), QPoint(0, 120), Qt::NoScrollPhase, 3000);
    expectLayer(1, "a Cocoa mouse notch must switch one layer");
    scroll(QPoint(0, 2), QPoint(0, 120), Qt::NoScrollPhase, 3010);
    expectLayer(2, "each rapid Cocoa mouse notch must switch one layer");
    scroll(QPoint(0, 80), QPoint(0, 120), Qt::NoScrollPhase, 3020);
    expectLayer(3, "estimated pixel acceleration must not change mouse notch selection");
    for (quint64 i = 0; i < 2; ++i) {
        scroll(QPoint(0, 2), QPoint(0, 4), Qt::NoScrollPhase, 3030 + i * 10,
               Qt::MouseEventSynthesizedBySystem);
        expectLayer(4, "phase-less precise Cocoa input must retain pixel accumulation");
    }
#endif
    handler.setExternalDragActive(true);
    const int beforeExternalDrag = intelligent.index();
    scroll(QPoint(0, 100), {}, Qt::ScrollUpdate);
    expectLayer(beforeExternalDrag, "external drags must consume wheel input without selecting");
    handler.setExternalDragActive(false);
    scroll(QPoint(0, 1), {}, Qt::ScrollUpdate);
    expectLayer(beforeExternalDrag + 1, "leaving an external drag must start fresh scroll input");
    handler.confirmSelection();
    interaction.returnToSelectionMode(true);
    scroll(QPoint(0, 1), {}, Qt::ScrollUpdate);
    expectLayer(beforeExternalDrag + 2, "confirmed selection must clear its wheel remainder");
    require(handler.toggleIntelligentSelectionTargetShortcut(),
            "wheel fixture must allow switching to window selection");
    scroll(QPoint(0, -1000), {}, Qt::ScrollBegin);
    expectLayer(15, "wheel movement in window mode must retain the window selection");
    require(handler.toggleIntelligentSelectionTargetShortcut(),
            "wheel fixture must allow returning to element selection");
    const int elementIndex = intelligent.index();
    scroll(QPoint(0, -1), {}, Qt::ScrollUpdate);
    expectLayer(std::max(0, elementIndex - 1),
                "switching selection target must clear pending scroll state");
}

void configuredSelectionShortcutsRouteTabHistoryAndColorActions(bool targetSwitchOnly = false) {
    using snow_shot::SmartSelectionMode;
    auto& appStorage = storage::ApplicationStorage::instance();
    const auto originalMode = appStorage.smartSelectionMode();
    require(appStorage.requestSmartSelectionMode(SmartSelectionMode::Window),
            "failed to configure window-only smart selection");
    const storage::ScreenshotShortcutSettings shortcutSettings;
    const snow_shot::shortcuts::ShortcutBindingMap originalShortcuts =
        shortcutSettings.allShortcuts();
    snow_shot::shortcuts::ShortcutBindingMap defaults = originalShortcuts;
    defaults.insert(QStringLiteral("move_entire_selection"), {QStringLiteral("Space")});
    defaults.insert(QStringLiteral("keep_selection_width_and_height_consistent"),
                    {QStringLiteral("Shift")});
    defaults.insert(QStringLiteral("switch_selection_between_window_and_window_sub_element"),
                    {QStringLiteral("Tab")});
    defaults.insert(QStringLiteral("previous_screenshot_history"), {QStringLiteral(",")});
    defaults.insert(QStringLiteral("next_screenshot_history"), {QStringLiteral(".")});
    defaults.insert(QStringLiteral("select_previously_selected_area"), {QStringLiteral("R")});
    defaults.insert(QStringLiteral("copy_color"), {QStringLiteral("C")});
    require(shortcutSettings.setAllShortcutsAtomic(defaults),
            "failed to establish selection shortcut defaults");

    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    intelligent.beginCaptureSession(appStorage.smartSelectionMode());
    const QRectF windowSelection(10, 10, 40, 30);
    const QRectF childSelection(15, 15, 20, 12);
    const QRectF nestedChildSelection(17, 17, 12, 8);
    require(intelligent.applyCanvasHitPath({nestedChildSelection, childSelection, windowSelection},
                                           QRectF(0, 0, 100, 100), 1.0),
            "failed to seed intelligent-selection candidates");
    selection.setSelectionRect(windowSelection);

    QWidget shortcutWindow;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    shortcutManager.addScopeWindow(&shortcutWindow);

    int overlayUpdates = 0;
    int previousHistoryCalls = 0;
    int nextHistoryCalls = 0;
    int previousSelectionCalls = 0;
    int copyColorCalls = 0;
    int coordinateToggles = 0;
    int coordinateCancelCalls = 0;
    int printCalls = 0;
    int brushCalls = 0;
    int annotationOptionCycles = 0;
    bool optionsEnabled = true;
    bool coordinateInputAllowed = true;
    int selectorHitTestRequests = 0;
    bool previousSelectionAvailable = true;
    ScreenshotOverlayInputActions actions;
    actions.updateOverlayState = [&overlayUpdates]() { ++overlayUpdates; };
    actions.requestUiSelectorHitTest = [&selectorHitTestRequests](const QPoint&) {
        ++selectorHitTestRequests;
    };
    actions.navigateHistoryPrevious = [&previousHistoryCalls]() {
        ++previousHistoryCalls;
        return true;
    };
    actions.navigateHistoryNext = [&nextHistoryCalls]() {
        ++nextHistoryCalls;
        return true;
    };
    actions.selectPreviousSelection = [&previousSelectionCalls, &previousSelectionAvailable]() {
        ++previousSelectionCalls;
        return previousSelectionAvailable;
    };
    actions.copyColorPickerColorToClipboard = [&copyColorCalls]() {
        ++copyColorCalls;
        return true;
    };
    actions.toggleColorPickerCoordinateMode = [&]() {
        ++coordinateToggles;
        return true;
    };
    actions.cancelCapture = [&]() { ++coordinateCancelCalls; };
    actions.localShortcutInputAllowed = [&]() { return coordinateInputAllowed; };
    actions.activateScreenshotShortcut = [&](const QString& id) {
        if (id == QStringLiteral("print")) {
            ++printCalls;
            return true;
        }
        return false;
    };
    actions.toolOptionsShortcutContext = [&] {
        return interaction.activeTool() == ScreenshotActiveTool::Shape;
    };
    actions.canActivateDrawingShortcut = [&](const QString& id) {
        return id != QStringLiteral("cycle_annotation_tool_options") || optionsEnabled;
    };
    actions.activateDrawingShortcut = [&](const QString& id) {
        if (id == QStringLiteral("cycle_annotation_tool_options")) {
            ++annotationOptionCycles;
            return true;
        }
        if (id == QStringLiteral("brush")) {
            ++brushCalls;
            return true;
        }
        return false;
    };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        actions,
    });
    ScreenshotOverlayShortcutController shortcutController(shortcutManager, handler, interaction,
                                                           intelligent, actions);

    intelligent.beginPress(QPointF(18, 18), windowSelection);
    require(dispatchShortcut(shortcutWindow, Qt::Key_Tab) &&
                intelligent.selectionTarget() ==
                    ScreenshotIntelligentSelectionTarget::WindowSubElement &&
                intelligent.index() == 0 &&
                selection.normalizedSelection() == nestedChildSelection &&
                !intelligent.pressActive() && selectorHitTestRequests == 1,
            "Tab did not switch intelligent selection to window sub-elements");
    require(appStorage.smartSelectionMode() == SmartSelectionMode::Window,
            "switching to window sub-elements must preserve the saved smart selection setting");
    require(intelligent.setIndex(1) && intelligent.index() == 1 &&
                intelligent.currentSelection() == childSelection,
            "window sub-element mode did not retain full-path navigation");
    const QRectF nextWindowSelection(50, 10, 40, 30);
    const QRectF nextChildSelection(55, 15, 20, 12);
    const QRectF nextNestedChildSelection(57, 17, 12, 8);
    require(intelligent.applyCanvasHitPath(
                {nextNestedChildSelection, nextChildSelection, nextWindowSelection},
                QRectF(0, 0, 100, 100), 1.0) &&
                intelligent.index() == 0 &&
                intelligent.currentSelection() == nextNestedChildSelection,
            "window sub-element mode did not reset a changed hit path to its deepest element");
    require(dispatchShortcut(shortcutWindow, Qt::Key_Tab) &&
                intelligent.selectionTarget() == ScreenshotIntelligentSelectionTarget::Window &&
                intelligent.index() == 2 &&
                selection.normalizedSelection() == nextWindowSelection &&
                selectorHitTestRequests == 2,
            "Tab did not switch intelligent selection back to windows");
    require(intelligent.setIndex(0) && intelligent.index() == 2,
            "window mode allowed a window sub-element selection level");
    require(intelligent.applyCanvasHitPath({nestedChildSelection, childSelection, windowSelection},
                                           QRectF(0, 0, 100, 100), 1.0) &&
                intelligent.currentSelection() == windowSelection,
            "window mode did not persist across smart hit tests");
    require(dispatchShortcut(shortcutWindow, Qt::Key_Tab) &&
                intelligent.applyCanvasHitPath({windowSelection}, QRectF(0, 0, 100, 100), 1.0) &&
                intelligent.currentSelection() == windowSelection && selectorHitTestRequests == 3,
            "window sub-element mode did not retain the original window fallback");
    require(handler.handleWheel(nullptr, wheelInput({0, 120})) &&
                intelligent.selectionTarget() ==
                    ScreenshotIntelligentSelectionTarget::WindowSubElement &&
                selectorHitTestRequests == 4,
            "element-level scrolling unexpectedly switched back to window mode");
    require(dispatchShortcut(shortcutWindow, Qt::Key_Tab),
            "Tab did not switch back to window mode after an empty sub-element hit");
    require(intelligent.selectionTarget() == ScreenshotIntelligentSelectionTarget::Window,
            "empty sub-element hit prevented switching back to window mode");
    require(intelligent.currentSelection() == windowSelection &&
                selection.normalizedSelection() == windowSelection,
            "window mode did not restore the available window selection");
    require(selectorHitTestRequests == 5,
            "switching back to window mode did not request a fresh hit test");

    require(dispatchShortcut(shortcutWindow, Qt::Key_Tab) &&
                intelligent.smartSelectionMode() == SmartSelectionMode::WindowSubElement &&
                selectorHitTestRequests == 6,
            "Tab must switch to sub-elements before starting another capture");
    intelligent.beginCaptureSession(appStorage.smartSelectionMode());
    require(intelligent.smartSelectionMode() == SmartSelectionMode::Window,
            "the next capture must start in the saved window mode");

    intelligent.beginCaptureSession(SmartSelectionMode::Disabled);
    require(!intelligent.applyCanvasHitPath({nestedChildSelection, childSelection, windowSelection},
                                            QRectF(0, 0, 100, 100), 1.0),
            "disabled intelligent selection must reject candidates");
    selection.setSelectionRect(intelligent.currentSelection());
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Tab) &&
                !intelligent.smartSelectionEnabled() &&
                intelligent.selectionTarget() == ScreenshotIntelligentSelectionTarget::Window &&
                !intelligent.hasCurrentSelection() && selection.normalizedSelection().isEmpty() &&
                selectorHitTestRequests == 6,
            "disabled Smart selection must reject Tab and remain manual");
    require(appStorage.requestSmartSelectionMode(originalMode),
            "failed to restore the smart selection setting");
    if (targetSwitchOnly) {
        require(shortcutSettings.setAllShortcutsAtomic(originalShortcuts),
                "failed to restore selection shortcuts after target-switch test");
        return;
    }

    intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    intelligent.beginPress(QPointF(18, 18), windowSelection);
    previousSelectionAvailable = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_R) && previousSelectionCalls == 1 &&
                intelligent.pressActive(),
            "R must leave intelligent selection untouched when no previous area is available");
    previousSelectionAvailable = true;
    interaction.confirmSelection();
    require(dispatchShortcut(shortcutWindow, Qt::Key_R) && previousSelectionCalls == 2 &&
                !intelligent.pressActive(),
            "R did not request the previously selected area in Move mode");
    require(dispatchShortcut(shortcutWindow, Qt::Key_P, Qt::ControlModifier) && printCalls == 1 &&
                coordinateToggles == 0 && coordinateCancelCalls == 0 && copyColorCalls == 0,
            "Ctrl+P must print without toggling coordinates or copying color");
    require(dispatchShortcut(shortcutWindow, Qt::Key_P, Qt::ShiftModifier) &&
                coordinateToggles == 1 && coordinateCancelCalls == 0 && copyColorCalls == 0,
            "Shift+P must toggle coordinates without copying or ending capture");
    static_cast<void>(dispatchShortcut(shortcutWindow, Qt::Key_P, Qt::ShiftModifier, true));
    require(coordinateToggles == 1, "coordinate toggle must ignore auto-repeat");
    coordinateInputAllowed = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_P, Qt::ShiftModifier) &&
                coordinateToggles == 1,
            "coordinate shortcut must respect local input restrictions");
    coordinateInputAllowed = true;
    require(dispatchShortcut(shortcutWindow, Qt::Key_P) && brushCalls == 1 &&
                coordinateToggles == 1,
            "unmodified P must still activate Brush");
    require(dispatchShortcut(shortcutWindow, Qt::Key_C) && copyColorCalls == 1,
            "C did not copy the color-picker color in Move mode");

    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(annotationOptionCycles == 0 && dispatchShortcut(shortcutWindow, Qt::Key_Tab) &&
                annotationOptionCycles == 1,
            "Tab must cycle the annotation only after entering capture editing");
    static_cast<void>(dispatchShortcut(shortcutWindow, Qt::Key_Tab, Qt::NoModifier, true));
    require(annotationOptionCycles == 1 &&
                !dispatchShortcut(shortcutWindow, Qt::Key_Backtab, Qt::ShiftModifier),
            "annotation cycling must ignore auto-repeat and Shift+Tab");
    const snow_shot::storage::DrawingShortcutSettings drawingShortcuts;
    const QString cycleId = QStringLiteral("cycle_annotation_tool_options");
    const auto originalPrint = shortcutSettings.shortcuts(QStringLiteral("print"));
    const auto originalCycle = drawingShortcuts.shortcuts(cycleId);
    require(shortcutSettings.setShortcuts(QStringLiteral("print"), {QStringLiteral("F6")}) &&
                drawingShortcuts.setShortcuts(cycleId, {QStringLiteral("F6")}) &&
                dispatchShortcut(shortcutWindow, Qt::Key_F6) && printCalls == 1 &&
                annotationOptionCycles == 2,
            "annotation options own their shortcut while the Shape tool is active");
    optionsEnabled = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_F6) && printCalls == 1 &&
                annotationOptionCycles == 2,
            "temporarily disabled annotation options must not trigger Print");
    interaction.setMoveTool(true, false);
    require(dispatchShortcut(shortcutWindow, Qt::Key_F6) && printCalls == 2 &&
                annotationOptionCycles == 2,
            "Move mode returns the shared shortcut to Print");
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    optionsEnabled = true;
    require(shortcutSettings.setShortcuts(QStringLiteral("print"), originalPrint) &&
                drawingShortcuts.setShortcuts(cycleId, originalCycle),
            "restore the shortcuts after testing priority");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_P, Qt::ShiftModifier) &&
                coordinateToggles == 1,
            "coordinate toggle must be inactive in drawing modes");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_R) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_C) && previousSelectionCalls == 2 &&
                copyColorCalls == 1,
            "R and C must be inactive while a drawing tool is active");
    interaction.setMoveTool(true, false);

    require(dispatchShortcut(shortcutWindow, Qt::Key_Comma) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Period) && previousHistoryCalls == 1 &&
                nextHistoryCalls == 1,
            "default history shortcuts did not navigate the previous and next entries");

    snow_shot::shortcuts::ShortcutBindingMap remapped = shortcutSettings.allShortcuts();
    remapped.insert(QStringLiteral("switch_selection_between_window_and_window_sub_element"),
                    {QStringLiteral("J")});
    remapped.insert(QStringLiteral("select_previously_selected_area"), {QStringLiteral("K")});
    remapped.insert(QStringLiteral("copy_color"), {QStringLiteral("B")});
    remapped.insert(QStringLiteral("toggle_coordinate_mode"), {QStringLiteral("Alt+P")});
    remapped.insert(QStringLiteral("previous_screenshot_history"),
                    {QStringLiteral("Y"), QStringLiteral("Enter")});
    remapped.insert(QStringLiteral("next_screenshot_history"), {QStringLiteral("U")});
    remapped.insert(QStringLiteral("print"), {QStringLiteral("Y")});
    require(shortcutSettings.setAllShortcutsAtomic(remapped),
            "failed to remap selection, history, and color shortcuts");
    shortcutController.reloadConfiguredShortcuts();

    interaction.returnToSelectionMode(true);
    require(intelligent.applyCanvasHitPath({windowSelection, childSelection},
                                           QRectF(0, 0, 100, 100), 1.0),
            "failed to restore intelligent-selection candidates after remapping");
    selection.setSelectionRect(windowSelection);
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Tab) &&
                dispatchShortcut(shortcutWindow, Qt::Key_J) && selectorHitTestRequests == 7,
            "remapped Tab shortcut did not replace the default key");
    interaction.confirmSelection();
    require(!dispatchShortcut(shortcutWindow, Qt::Key_P, Qt::ShiftModifier) &&
                dispatchShortcut(shortcutWindow, Qt::Key_P, Qt::AltModifier) &&
                coordinateToggles == 2,
            "configured coordinate shortcut must replace Shift+P");
    require(shortcutSettings.setShortcuts(QStringLiteral("toggle_coordinate_mode"), {}),
            "failed to disable coordinate shortcut");
    shortcutController.reloadConfiguredShortcuts();
    require(!dispatchShortcut(shortcutWindow, Qt::Key_P, Qt::AltModifier) && coordinateToggles == 2,
            "unassigned coordinate shortcut must be inactive");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_R) &&
                dispatchShortcut(shortcutWindow, Qt::Key_K) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_C) &&
                dispatchShortcut(shortcutWindow, Qt::Key_B) && previousSelectionCalls == 3 &&
                copyColorCalls == 2,
            "remapped R and C shortcuts did not replace their default keys");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Comma) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_Period) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Y) &&
                dispatchShortcut(shortcutWindow, Qt::Key_U) && previousHistoryCalls == 2 &&
                nextHistoryCalls == 2,
            "remapped history shortcuts did not replace comma and period");
    const auto originalPolicy = appStorage.captureHistoryPolicy();
    for (const auto mode :
         {storage::CaptureHistoryMode::ResultsOnly, storage::CaptureHistoryMode::Disabled}) {
        auto policy = originalPolicy;
        policy.mode = mode;
        require(appStorage.requestCaptureHistoryPolicyAsync(policy).get().success &&
                    !dispatchShortcut(shortcutWindow, Qt::Key_Y) &&
                    !dispatchShortcut(shortcutWindow, Qt::Key_U) &&
                    shortcutSettings.allShortcuts().value(
                        QStringLiteral("previous_screenshot_history")) ==
                        remapped.value(QStringLiteral("previous_screenshot_history")) &&
                    !shortcutSettings.activeShortcuts()
                         .value(QStringLiteral("select_previously_selected_area"))
                         .isEmpty(),
                "suspending screenshot history retains stored bindings and selection commands");
        ScreenshotShortcutHintContext hints;
        hints.activeTool = ScreenshotActiveTool::Move;
        hints.captureMode = interaction.mode();
        hints.configuredShortcuts = storage::visibleLocalShortcuts(
            snow_shot::shortcuts::LocalShortcutContext::ScreenshotMoving);
        require(hints.configuredShortcuts->value(QStringLiteral("print")).isEmpty(),
                "disabled screenshot history must reserve its key before the legend is hidden");
        const auto copy = QStringLiteral("copy_to_clipboard");
        require(hints.configuredShortcuts->value(copy) == shortcutSettings.shortcuts(copy) &&
                    !dispatchShortcut(shortcutWindow, Qt::Key_Return),
                "a suspended history assignment must still suppress implicit Copy");
        const auto rows = screenshotShortcutHintRows(hints);
        require(
            std::none_of(rows.cbegin(), rows.cend(),
                         [](const auto& row) { return row.label == u"Switch screenshot history"; }),
            "suspended history shortcuts must disappear from the screenshot hints");
    }
    require(appStorage.requestCaptureHistoryPolicyAsync(originalPolicy).get().success &&
                dispatchShortcut(shortcutWindow, Qt::Key_Y) &&
                dispatchShortcut(shortcutWindow, Qt::Key_U),
            "returning to full history immediately reactivates both custom bindings");

    interaction.setMoveTool(true, false);
    selection.setSelectionRect(QRectF(10, 10, 40, 20));
    handler.handleMousePress(nullptr, QPointF(50, 20));
    require(interaction.dragging() && interaction.dragMode() == ScreenshotSelectionDragMode::Right,
            "selection-border fixture did not enter a right-edge resize");
    handler.handleMouseMove(nullptr, QPointF(60, 20));
    require(selection.normalizedSelection() == QRectF(10, 10, 50, 20),
            "selection-border fixture did not resize before Space was pressed");
    require(dispatchShortcut(shortcutWindow, Qt::Key_Space) &&
                interaction.dragMode() == ScreenshotSelectionDragMode::All,
            "Space did not switch an active resize into whole-selection movement");
    handler.handleMouseMove(nullptr, QPointF(70, 20));
    require(selection.normalizedSelection() == QRectF(20, 10, 50, 20),
            "Space did not move the entire selection without changing its size");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Space) &&
                interaction.dragMode() == ScreenshotSelectionDragMode::Right,
            "releasing Space did not restore the original resize edge");
    handler.handleMouseMove(nullptr, QPointF(80, 20));
    handler.handleMouseRelease(nullptr, QPointF(80, 20));
    require(selection.normalizedSelection() == QRectF(20, 10, 60, 20),
            "the resumed resize did not use the rebased pointer position");

    require(shortcutSettings.setAllShortcutsAtomic(originalShortcuts),
            "failed to restore selection shortcuts after route test");
}

void tapAltDuringPausedTabletStroke(SnowCanvasWidget& canvas) {
    require(canvas.setCanvasTool(SnowCanvasTool::FreeDraw), "activate the tablet brush");
    QPointingDevice pen(QStringLiteral("guide shortcut pen"), 95, QInputDevice::DeviceType::Stylus,
                        QPointingDevice::PointerType::Pen,
                        QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1,
                        1);
    const auto tablet = [&](QEvent::Type type, QPointF point, Qt::MouseButton button,
                            Qt::MouseButtons buttons) {
        QTabletEvent event(type, &pen, point, canvas.mapToGlobal(point), 0.5, 0, 0, 0, 0, 0,
                           Qt::NoModifier, button, buttons);
        event.ignore();
        QApplication::sendEvent(&canvas, &event);
        require(event.isAccepted(), "the canvas must accept the tablet stroke");
    };
    tablet(QEvent::TabletPress, {20, 20}, Qt::LeftButton, Qt::LeftButton);
    tablet(QEvent::TabletMove, {30, 30}, Qt::NoButton, Qt::LeftButton);
    require(QWidget::mouseGrabber() == &canvas && QApplication::mouseButtons() == Qt::NoButton,
            "the pen must capture the canvas independently of the mouse");
    dispatchShortcut(canvas, Qt::Key_Alt, Qt::AltModifier);
    dispatchShortcutRelease(canvas, Qt::Key_Alt);
    tablet(QEvent::TabletRelease, {30, 30}, Qt::LeftButton, Qt::NoButton);
}

void guideToggleShortcutFollowsSessionInputAndRemapping() {
    const storage::ScreenshotShortcutSettings settings;
    const auto original = settings.allShortcuts();
    auto configured = original;
    configured.insert(QStringLiteral("toggle_guides"), {QStringLiteral("Alt")});
    configured.insert(QStringLiteral("toggle_cursor_visibility"), {QStringLiteral("`")});
    require(settings.setAllShortcutsAtomic(configured),
            "failed to configure the standalone guide shortcut");

    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    QWidget window;
    window.show();
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    bool inputAllowed = true;
    int toggles = 0;
    int cursorToggles = 0;
    ScreenshotOverlayInputActions actions;
    actions.localShortcutInputAllowed = [&] { return inputAllowed; };
    actions.cursorVisibilityAvailable = [] { return true; };
    actions.toggleCursorVisibility = [&] {
        ++cursorToggles;
        return true;
    };
    actions.toggleGuidesForCurrentSession = [&] {
        ++toggles;
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});
    ScreenshotOverlayShortcutController controller(manager, handler, interaction, intelligent,
                                                   actions);

    SnowCanvasRuntimeConfig config;
    config.automaticallySelectNewlyCreatedElements = true;
    SnowCanvasRuntime runtime(config);
    SnowCanvasWidget canvas(runtime);
    canvas.resize(320, 240);
    canvas.show();
    QApplication::processEvents();
    manager.addScopeWindow(&canvas);
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(canvas.setCanvasTool(SnowCanvasTool::Shape), "activate the shape tool");
    auto* surface = canvas.windowHandle();
    const QPoint corner(200, 150);
    const QPoint resizedCorner(220, 160);
    QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, {120, 90});
    QTest::mouseMove(surface, corner);
    QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, corner);
    require(runtime.selectedElementIds().size() == 1, "create a selected rectangle");

    QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, corner);
    dispatchShortcut(canvas, Qt::Key_Alt, Qt::AltModifier);
    QTest::mouseEvent(QTest::MouseMove, surface, Qt::NoButton, Qt::AltModifier, resizedCorner);
    QTest::mouseRelease(surface, Qt::LeftButton, Qt::AltModifier, resizedCorner);
    dispatchShortcutRelease(canvas, Qt::Key_Alt);
    require(runtime.selectedElementIds().size() == 1 &&
                canvas.hasQuickSelectionTargetAt({100, 120}, Qt::RightButton),
            "dragging the right corner with Alt must also move the left edge outward");
    require(toggles == 0, "releasing Alt after scaling from center must leave guides unchanged");

    QTest::mousePress(surface, Qt::LeftButton, Qt::NoModifier, resizedCorner);
    dispatchShortcut(canvas, Qt::Key_Alt, Qt::AltModifier);
    dispatchShortcutRelease(canvas, Qt::Key_Alt);
    QTest::mouseRelease(surface, Qt::LeftButton, Qt::NoModifier, resizedCorner);
    require(toggles == 0, "Alt released with the pointer held still must not toggle guides");

    interaction.setCanvasTool(ScreenshotActiveTool::Brush);
    tapAltDuringPausedTabletStroke(canvas);
    require(toggles == 0, "Alt tapped during a paused tablet stroke must not toggle guides");

    interaction.enterOverlayVisible(true);
    dispatchShortcut(window, Qt::Key_Alt, Qt::AltModifier);
    require(toggles == 0, "guide shortcut must wait for Alt release");
    dispatchShortcutRelease(window, Qt::Key_Alt);
    require(toggles == 1 && cursorToggles == 0,
            "standalone Alt must toggle guides without changing captured cursor visibility");
    dispatchShortcut(window, Qt::Key_QuoteLeft);
    require(toggles == 1 && cursorToggles == 1,
            "the cursor shortcut must toggle captured cursor visibility without changing guides");
    dispatchShortcutRelease(window, Qt::Key_QuoteLeft);
    inputAllowed = false;
    dispatchShortcut(window, Qt::Key_Alt, Qt::AltModifier);
    dispatchShortcutRelease(window, Qt::Key_Alt);
    dispatchShortcut(window, Qt::Key_QuoteLeft);
    dispatchShortcutRelease(window, Qt::Key_QuoteLeft);
    require(toggles == 1 && cursorToggles == 1,
            "guide and cursor toggles must respect suspended local shortcut input");
    inputAllowed = true;

    configured.insert(QStringLiteral("toggle_guides"), {QStringLiteral("Ctrl+G")});
    require(settings.setAllShortcutsAtomic(configured), "failed to remap the guide shortcut");
    controller.reloadConfiguredShortcuts();
    dispatchShortcut(window, Qt::Key_Alt, Qt::AltModifier);
    dispatchShortcutRelease(window, Qt::Key_Alt);
    require(toggles == 1, "remapping guides must retire the old Alt binding");
    const auto tapRemappedGuides = [&] {
        dispatchShortcut(window, Qt::Key_G, Qt::ControlModifier);
        dispatchShortcutRelease(window, Qt::Key_G, Qt::ControlModifier);
    };
    for (const auto tool : {ScreenshotActiveTool::Ocr, ScreenshotActiveTool::TextTranslation,
                            ScreenshotActiveTool::Table, ScreenshotActiveTool::Document,
                            ScreenshotActiveTool::Qr, ScreenshotActiveTool::Latex,
                            ScreenshotActiveTool::Markdown, ScreenshotActiveTool::Html}) {
        interaction.setCanvasTool(tool);
        tapRemappedGuides();
        require(toggles == 1, "recognition must ignore the remapped guide shortcut");
    }
    interaction.enterScrollingCapture();
    tapRemappedGuides();
    require(toggles == 1, "scrolling capture must ignore the guide shortcut despite using Move");
    interaction.enterOverlayVisible(true);
    handler.handleMousePress(nullptr, {20, 20});
    tapRemappedGuides();
    require(intelligent.pressActive() && toggles == 1,
            "a smart selection press must block guides before the drag threshold");
    handler.handleMouseRelease(nullptr, {20, 20});
    handler.setExternalDragActive(true);
    tapRemappedGuides();
    require(toggles == 1, "an external selection drag must block guides before its first frame");
    handler.setExternalDragActive(false);
    selection.setRegionType(ScreenshotRegionType::Freehand);
    handler.handleMousePress(nullptr, {20, 20});
    tapRemappedGuides();
    require(toggles == 1, "a paused freehand selection must block the remapped guide shortcut");
    handler.handleMouseRelease(nullptr, {20, 20});
    selection.setRegionType(ScreenshotRegionType::Polyline);
    handler.handleMousePress(nullptr, {20, 20});
    handler.handleMouseRelease(nullptr, {20, 20});
    tapRemappedGuides();
    require(selection.constructionActive() && toggles == 2,
            "the remapped guide shortcut must work between polygon clicks");
    require(handler.cancelRegionOperation(), "discard the unfinished polygon");

    interaction.setCanvasTool(ScreenshotActiveTool::Brush);
    tapRemappedGuides();
    require(toggles == 3, "an idle annotation tool must accept the guide shortcut");
    interaction.enterOverlayVisible(true);
    configured.insert(QStringLiteral("toggle_guides"), {});
    require(settings.setAllShortcutsAtomic(configured), "failed to clear the guide shortcut");
    controller.reloadConfiguredShortcuts();
    tapRemappedGuides();
    require(toggles == 3, "an unset guide shortcut must remain inactive");
    dispatchShortcut(window, Qt::Key_QuoteLeft);
    dispatchShortcutRelease(window, Qt::Key_QuoteLeft);
    require(toggles == 3 && cursorToggles == 2,
            "remapping and clearing the guide shortcut must preserve the cursor shortcut");
    require(settings.setAllShortcutsAtomic(original),
            "failed to restore screenshot shortcuts after guide test");
}

void screenshotTextEditingTakesPriorityOverCancelShortcut() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();
    SnowCanvasRuntime runtime;
    SnowCanvasWidget canvas(runtime);
    canvas.resize(320, 240);
    canvas.show();
    QApplication::processEvents();
    const QPointF position(80, 80);
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&canvas);
    QWidget toolbar;
    toolbar.show();
    manager.addScopeWindow(&toolbar);
    int cancellations = 0;
    ScreenshotOverlayInputActions actions;
    actions.localShortcutInputAllowed = [&] { return !canvas.hasActiveTextEditing(); };
    actions.cancelCaptureViaShortcut = [&] {
        ++cancellations;
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});
    ScreenshotOverlayShortcutController controller(manager, handler, interaction, intelligent,
                                                   actions);
    const storage::ScreenshotShortcutSettings settings;
    const auto original = settings.allShortcuts();
    auto configured = original;
    for (const auto modifiers : {Qt::NoModifier, Qt::AltModifier}) {
        configured.insert(
            QStringLiteral("cancel_screenshot"),
            {modifiers == Qt::NoModifier ? QStringLiteral("Esc") : QStringLiteral("Alt+Esc")});
        require(settings.setAllShortcutsAtomic(configured), "configure screenshot cancellation");
        require(canvas.setCanvasTool(SnowCanvasTool::Text), "activate text tool for cancellation");
        QMouseEvent press(QEvent::MouseButtonPress, position, position, Qt::LeftButton,
                          Qt::LeftButton, Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, position, position, Qt::LeftButton,
                            Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&canvas, &press);
        QApplication::sendEvent(&canvas, &release);
        require(canvas.hasActiveTextEditing(), "cancellation fixture must edit text");
        require(dispatchShortcut(canvas, Qt::Key_A, Qt::ControlModifier),
                "select the complete draft before replacement");
        PhysicalKeyEvent insert(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier,
                                QStringLiteral("Keep this draft"));
        QApplication::sendEvent(&canvas, &insert);
        const int before = cancellations;
        require(dispatchShortcut(canvas, Qt::Key_Escape, modifiers) && cancellations == before,
                "Escape must finish text editing before screenshot cancellation");
        require(!canvas.hasActiveTextEditing() &&
                    !canvas.testAttribute(Qt::WA_InputMethodEnabled) &&
                    canvas.canvasHistoryState().canUndo,
                "Escape must commit text and end input mode in the screenshot window");
        const QByteArray committed = runtime.serializeDocumentHistory();
        require(committed.contains("Keep this draft"), "Escape must preserve the input content");
        static_cast<void>(dispatchShortcut(canvas, Qt::Key_Escape, modifiers, true));
        static_cast<void>(dispatchShortcutRelease(canvas, Qt::Key_Escape, modifiers, true));
        static_cast<void>(dispatchShortcutRelease(toolbar, Qt::Key_Escape));
        require(cancellations == before && runtime.serializeDocumentHistory() == committed,
                "repeat and release after ending text editing must not terminate the screenshot");
        require(dispatchShortcut(canvas, Qt::Key_Escape, modifiers) && cancellations == before,
                "a fresh Escape press after editing must reserve screenshot cancellation");
        require(dispatchShortcutRelease(toolbar, Qt::Key_Escape) && cancellations == before + 1,
                "a fresh Escape release must still cancel the screenshot after editing ends");
    }
    require(settings.setAllShortcutsAtomic(original), "restore screenshot cancellation shortcuts");
}

void screenshotEnterRespectsExplicitAssignments() {
    const storage::ScreenshotShortcutSettings screenshot;
    const storage::DrawingShortcutSettings drawing;
    const auto original = screenshot.allShortcuts();
    const auto arrow = QStringLiteral("arrow");
    const auto originalArrow = drawing.shortcuts(arrow);
    const auto copy = QStringLiteral("copy_to_clipboard");
    const auto save = QStringLiteral("save_as_file");
    const auto recapture = QStringLiteral("recapture");
    const auto enter = QStringLiteral("Enter");

    ScreenshotCaptureState capture;
    capture.sessionState = ScreenshotSessionState::OverlayVisible;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(1, 2, 20, 21));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    bool available = true;
    QStringList activations;
    ScreenshotOverlayInputActions actions;
    actions.recaptureAvailable = [&] { return available; };
    actions.canActivateScreenshotShortcut = [&](const QString& id) {
        return id != save || available;
    };
    actions.activateScreenshotShortcut = [&](const QString& id) {
        require(!interaction.selecting() && selection.pixelSelection() == QRect(1, 2, 20, 21),
                "Enter must dispatch with the current selection committed");
        activations.append(id);
        return true;
    };
    actions.activateDrawingShortcut = actions.activateScreenshotShortcut;
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    QWidget receiver;
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&receiver);
    ScreenshotOverlayShortcutController controller(manager, handler, interaction, intelligent,
                                                   actions);
    const auto press = [&](Qt::Key key = Qt::Key_Return,
                           Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        activations.clear();
        dispatchShortcut(receiver, key, modifiers);
        dispatchShortcutRelease(receiver, key, modifiers);
        return activations;
    };
    const auto suspension = manager.suspendInput();
    require(press().isEmpty() && interaction.selecting(), "a modal must suppress Enter");
    manager.resumeInput(suspension);
    require(press(Qt::Key_Return, Qt::ShiftModifier).isEmpty() && interaction.selecting(),
            "unassigned modified Enter must not confirm a selection");
    require(press() == QStringList{copy} && !interaction.selecting(),
            "one Enter must copy an unconfirmed selection exactly once");
    require(screenshot.setShortcuts(save, {QStringLiteral("Shift+Enter")}) &&
                press() == QStringList{copy} &&
                press(Qt::Key_Return, Qt::ShiftModifier) == QStringList{save},
            "a modified Enter shortcut must not replace plain Enter");

    interaction.returnToSelectionMode(true);
    available = false;
    require(screenshot.setShortcuts(save, {QStringLiteral("Ctrl+S"), enter}) && press().isEmpty() &&
                interaction.selecting(),
            "an unavailable second-slot assignment must not confirm or copy");
    available = true;
    require(press(Qt::Key_Enter, Qt::KeypadModifier) == QStringList{save} &&
                press(Qt::Key_C, Qt::ControlModifier) == QStringList{copy},
            "keypad Enter must run Save while the regular Copy shortcut still works");
    interaction.setMoveTool(true, false);
    require(screenshot.setShortcuts(save, original.value(save)) &&
                drawing.setShortcuts(arrow, {enter}) && press() == QStringList{arrow},
            "an annotation assignment must suppress implicit Copy immediately");
    require(screenshot.setShortcuts(recapture, {enter}) && press() == QStringList{recapture},
            "an explicit screenshot action has priority over an annotation");
    available = false;
    require(press().isEmpty(), "unavailable Recapture must reserve Enter in Move mode");
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(press() == QStringList{arrow}, "the explicit Arrow shortcut owns Enter while editing");
    interaction.setMoveTool(true, false);
    require(drawing.setShortcuts(arrow, originalArrow) && press().isEmpty(),
            "unavailable Recapture alone must never fall through to Copy");
    require(screenshot.setAllShortcutsAtomic(original) && press() == QStringList{copy},
            "clearing the last override restores implicit Enter without reopening the window");
    const auto undo = QStringLiteral("undo");
    require(screenshot.setShortcuts(undo, {enter}) && press() == QStringList{undo} &&
                screenshot.setShortcuts(undo, original.value(undo)) && press() == QStringList{copy},
            "canvas history assignments must also update implicit Copy immediately");
}

void configuredScreenshotShortcutsControlMoveAndCursorNavigation() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(1, 2, 20, 21));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();
    QWidget shortcutWindow;
    shortcutWindow.show();
    QWidget colorPickerToolWindow;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    shortcutManager.addScopeWindow(&shortcutWindow);

    const storage::ScreenshotShortcutSettings shortcutSettings;
    const snow_shot::shortcuts::ShortcutBindingMap originalShortcuts =
        shortcutSettings.allShortcuts();
    snow_shot::shortcuts::ShortcutBindingMap defaults = originalShortcuts;
    defaults.insert(QStringLiteral("move_tool"), {QStringLiteral("M")});
    defaults.insert(QStringLiteral("move_cursor_up"), {QStringLiteral("W"), QStringLiteral("Up")});
    defaults.insert(QStringLiteral("move_cursor_down"),
                    {QStringLiteral("S"), QStringLiteral("Down")});
    defaults.insert(QStringLiteral("move_cursor_left"),
                    {QStringLiteral("A"), QStringLiteral("Left")});
    defaults.insert(QStringLiteral("move_cursor_right"),
                    {QStringLiteral("D"), QStringLiteral("Right")});
    defaults.insert(QStringLiteral("recapture"), {QStringLiteral("Alt+R")});
    defaults.insert(QStringLiteral("pin_to_screen"), {QStringLiteral("Ctrl+F")});
    defaults.insert(QStringLiteral("cancel_screenshot"), {QStringLiteral("Esc")});
    defaults.insert(QStringLiteral("copy_to_clipboard"), {QStringLiteral("Ctrl+C")});
    defaults.insert(QStringLiteral("undo"), {QStringLiteral("Ctrl+Z")});
    defaults.insert(QStringLiteral("redo"), {QStringLiteral("Ctrl+Y")});
    require(shortcutSettings.setAllShortcutsAtomic(defaults),
            "failed to establish screenshot shortcut defaults");

    const storage::DrawingShortcutSettings drawingShortcutSettings;
    const snow_shot::shortcuts::ShortcutBindingMap originalDrawingShortcuts =
        drawingShortcutSettings.allShortcuts();
    snow_shot::shortcuts::ShortcutBindingMap collidingDrawingShortcuts = originalDrawingShortcuts;
    for (auto shortcuts = collidingDrawingShortcuts.begin();
         shortcuts != collidingDrawingShortcuts.end(); ++shortcuts) {
        shortcuts.value().clear();
    }
    collidingDrawingShortcuts.insert(QStringLiteral("shape"), {QStringLiteral("W")});
    collidingDrawingShortcuts.insert(QStringLiteral("reset_canvas"),
                                     {QStringLiteral("Ctrl+Shift+Z")});
    require(drawingShortcutSettings.setAllShortcutsAtomic(collidingDrawingShortcuts),
            "failed to establish a cross-category shortcut collision");

    int moveToolActivations = 0;
    int drawingToolActivations = 0;
    int resetCanvasActivations = 0;
    int pinActivations = 0;
    int cancelActivations = 0;
    int genericCancelActivations = 0;
    int copyActivations = 0;
    int quickSaves = 0;
    int undoActivations = 0;
    int redoActivations = 0;
    int recaptureActivations = 0;
    bool cursorMoveHandles = true;
    bool localShortcutInputAllowed = true;
    bool recaptureAvailable = true;
    QVector<QPoint> cursorMoves;
    ScreenshotOverlayInputActions actions;
    actions.physicalCursorMovementAvailable = []() { return true; };
    actions.localShortcutInputAllowed = [&localShortcutInputAllowed]() {
        return localShortcutInputAllowed;
    };
    bool cursorAvailable = true;
    int cursorVisibilityToggles = 0;
    actions.cursorVisibilityAvailable = [&cursorAvailable] { return cursorAvailable; };
    actions.toggleCursorVisibility = [&cursorVisibilityToggles] {
        ++cursorVisibilityToggles;
        return true;
    };
    actions.recaptureAvailable = [&recaptureAvailable]() { return recaptureAvailable; };
    actions.moveCursorOnePixel = [&cursorMoves, &cursorMoveHandles](const QPoint& direction) {
        if (!cursorMoveHandles) {
            return false;
        }
        cursorMoves.push_back(direction);
        return true;
    };
    actions.activateDrawingShortcut = [&](const QString& toolId) {
        if (toolId == QStringLiteral("reset_canvas")) {
            ++resetCanvasActivations;
            return true;
        }
        if (toolId != QStringLiteral("shape")) {
            return false;
        }
        ++drawingToolActivations;
        return true;
    };
    actions.activateScreenshotShortcut = [&](const QString& actionId) {
        if (actionId == QStringLiteral("move_tool")) {
            ++moveToolActivations;
            interaction.setMoveTool(true, false);
        } else if (actionId == QStringLiteral("pin_to_screen")) {
            ++pinActivations;
        } else if (actionId == QStringLiteral("cancel_screenshot")) {
            ++genericCancelActivations;
        } else if (actionId == QStringLiteral("copy_to_clipboard")) {
            ++copyActivations;
        } else if (actionId == QStringLiteral("quick_save")) {
            ++quickSaves;
        } else if (actionId == QStringLiteral("undo")) {
            ++undoActivations;
        } else if (actionId == QStringLiteral("redo")) {
            ++redoActivations;
        } else if (actionId == QStringLiteral("recapture")) {
            ++recaptureActivations;
        } else {
            return false;
        }
        return true;
    };
    actions.cancelCaptureViaShortcut = [&cancelActivations]() {
        ++cancelActivations;
        return true;
    };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        actions,
    });
    ScreenshotOverlayShortcutController shortcutController(shortcutManager, handler, interaction,
                                                           intelligent, actions);

    interaction.setCanvasTool(ScreenshotActiveTool::Watermark);
    localShortcutInputAllowed = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_W) && cursorMoves.isEmpty(),
            "focused color-editor input must suppress ordinary cursor shortcuts");
    handler.armCanvasColorSampling();
    require(dispatchShortcut(colorPickerToolWindow, Qt::Key_W) &&
                cursorMoves == QVector<QPoint>{QPoint(0, -1)},
            "an armed canvas color sampler must route cursor movement from its transient color "
            "picker window independently of the active drawing tool and focused color editor");
    require(dispatchShortcutRelease(colorPickerToolWindow, Qt::Key_W),
            "canvas sampling cursor movement must release its held direction");
    handler.cancelCanvasColorSampling();
    require(!dispatchShortcut(colorPickerToolWindow, Qt::Key_W) && cursorMoves.size() == 1,
            "the transient color picker window must lose cursor shortcuts after canvas sampling");
    cursorMoves.clear();
    localShortcutInputAllowed = true;

    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(dispatchShortcut(shortcutWindow, Qt::Key_W),
            "cursor shortcut was not handled in the drawing tool");
    require(drawingToolActivations == 0 && cursorMoves == QVector<QPoint>{QPoint(0, -1)},
            "drawing-tool cursor movement must use the higher-priority "
            "screenshot shortcut");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_W),
            "drawing-tool cursor movement must release its held direction");

    require(dispatchShortcut(shortcutWindow, Qt::Key_M), "default Move shortcut was not handled");
    require(moveToolActivations == 1 && interaction.moveToolActive(),
            "default Move shortcut must activate the Move tool");

    require(dispatchShortcut(shortcutWindow, Qt::Key_QuoteLeft) && cursorVisibilityToggles == 1,
            "backtick must toggle captured cursor visibility");
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(dispatchShortcut(shortcutWindow, Qt::Key_QuoteLeft) && cursorVisibilityToggles == 2,
            "cursor visibility shortcut must work outside the move tool");
    cursorAvailable = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_QuoteLeft) && cursorVisibilityToggles == 2,
            "missing cursor data must not consume backtick");
    cursorAvailable = true;
    localShortcutInputAllowed = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_QuoteLeft),
            "cursor visibility must respect text input and modal shortcut suspension");
    localShortcutInputAllowed = true;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_QuoteLeft, Qt::ShiftModifier),
            "shifted backtick must not activate the unmodified default");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_QuoteLeft, Qt::NoModifier, true) &&
                cursorVisibilityToggles == 2,
            "cursor visibility must disable autorepeat");
    interaction.setMoveTool(true, false);
    require(dispatchShortcut(shortcutWindow, Qt::Key_R, Qt::AltModifier) &&
                recaptureActivations == 1,
            "default recapture shortcut must dispatch through the screenshot action path");
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(!dispatchShortcut(shortcutWindow, Qt::Key_R, Qt::AltModifier) &&
                recaptureActivations == 1,
            "recapture shortcut must remain inactive for drawing tools");
    interaction.setMoveTool(true, false);
    recaptureAvailable = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_R, Qt::AltModifier) &&
                recaptureActivations == 1,
            "recapture shortcut must respect the shared availability guard");
    recaptureAvailable = true;
    localShortcutInputAllowed = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_R, Qt::AltModifier) &&
                recaptureActivations == 1,
            "recapture shortcut must not consume input while local shortcuts are blocked");
    localShortcutInputAllowed = true;
    require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::All),
            "recapture drag guard fixture did not start a selection drag");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_R, Qt::AltModifier) &&
                recaptureActivations == 1,
            "recapture shortcut must remain inactive during selection drags");
    interaction.finishDrag();
    interaction.enterScrollingCapture();
    require(!dispatchShortcut(shortcutWindow, Qt::Key_QuoteLeft),
            "scrolling capture must suppress cursor visibility shortcuts");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_R, Qt::AltModifier) &&
                recaptureActivations == 1,
            "recapture shortcut must remain inactive during scrolling capture");
    interaction.setMoveTool(true, false);

    require(dispatchShortcut(shortcutWindow, Qt::Key_F, Qt::ControlModifier) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Escape) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_Escape) &&
                dispatchShortcut(shortcutWindow, Qt::Key_C, Qt::ControlModifier) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Z, Qt::ControlModifier) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Y, Qt::ControlModifier) &&
                pinActivations == 1 && cancelActivations == 1 && copyActivations == 1 &&
                genericCancelActivations == 0 && undoActivations == 1 && redoActivations == 1,
            "default toolbar command shortcuts must invoke their configured actions");

    require(dispatchShortcut(shortcutWindow, Qt::Key_Return) && copyActivations == 2,
            "Enter must copy the confirmed selection alongside Ctrl+C");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Return, Qt::ShiftModifier) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_Return, Qt::NoModifier, true) &&
                copyActivations == 2,
            "the default Enter copy shortcut must reject modifiers and autorepeat");
    localShortcutInputAllowed = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Return) && copyActivations == 2,
            "Enter must preserve text input and modal shortcut suspension");
    localShortcutInputAllowed = true;

    require(dispatchShortcut(shortcutWindow, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier) &&
                resetCanvasActivations == 1 && undoActivations == 1 && redoActivations == 1,
            "canvas reset must dispatch separately from Undo and Redo");
    localShortcutInputAllowed = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier) &&
                resetCanvasActivations == 1,
            "canvas reset must preserve annotations when local shortcut input is blocked");
    localShortcutInputAllowed = true;
    require(drawingShortcutSettings.setShortcuts(QStringLiteral("reset_canvas"),
                                                 {QStringLiteral("Ctrl+Alt+F12")}),
            "customize the screenshot canvas reset shortcut");
    require(
        !dispatchShortcut(shortcutWindow, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier) &&
            dispatchShortcut(shortcutWindow, Qt::Key_F12, Qt::ControlModifier | Qt::AltModifier) &&
            resetCanvasActivations == 2,
        "screenshot canvas reset shortcut changes must apply immediately");
    require(
        drawingShortcutSettings.setShortcuts(QStringLiteral("reset_canvas"), {}) &&
            !dispatchShortcut(shortcutWindow, Qt::Key_F12, Qt::ControlModifier | Qt::AltModifier) &&
            resetCanvasActivations == 2,
        "clearing the screenshot canvas reset shortcut must disable it");

    require(dispatchShortcut(shortcutWindow, Qt::Key_W) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Up),
            "default cursor-up shortcuts were not handled");
    require(cursorMoves == QVector<QPoint>{QPoint(0, -1), QPoint(0, -1), QPoint(0, -1)},
            "W and Up must move the cursor up by one pixel");
    require(drawingToolActivations == 0,
            "higher-priority screenshot shortcut must win a cross-category "
            "collision in Move mode");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_W) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_Up),
            "both cursor-up aliases must release before testing a new shortcut press");

    cursorMoveHandles = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_W) && drawingToolActivations == 0 &&
                cursorMoves.size() == 3,
            "declined cursor movement must not select a drawing tool");
    cursorMoveHandles = true;

    require(shortcutSettings.setMoveCursorUp({QStringLiteral("Ctrl+Alt+K")}),
            "failed to customize the cursor-up shortcut");
    dispatchShortcut(shortcutWindow, Qt::Key_W);
    require(drawingToolActivations == 1 && cursorMoves.size() == 3,
            "remapping cursor movement must release W to the drawing tool");
    require(dispatchShortcut(shortcutWindow, Qt::Key_K, Qt::ControlModifier | Qt::AltModifier) &&
                cursorMoves.constLast() == QPoint(0, -1),
            "customized cursor shortcut must take effect without restarting capture");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_K),
            "the custom cursor shortcut must release its held direction");

    require(shortcutSettings.setMoveTool({QStringLiteral("Ctrl+Alt+M")}),
            "failed to customize the Move shortcut");
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    dispatchShortcut(shortcutWindow, Qt::Key_M);
    require(
        moveToolActivations == 1 &&
            dispatchShortcut(shortcutWindow, Qt::Key_M, Qt::ControlModifier | Qt::AltModifier) &&
            moveToolActivations == 2 && interaction.moveToolActive(),
        "customized Move shortcut must replace the default key immediately");

    snow_shot::shortcuts::ShortcutBindingMap remappedCommands = shortcutSettings.allShortcuts();
    remappedCommands.insert(QStringLiteral("quick_save"), {QStringLiteral("F8")});
    remappedCommands.insert(QStringLiteral("pin_to_screen"), {QStringLiteral("Alt+F")});
    remappedCommands.insert(QStringLiteral("cancel_screenshot"), {QStringLiteral("Alt+Esc")});
    remappedCommands.insert(QStringLiteral("copy_to_clipboard"),
                            {QStringLiteral("Alt+C"), QStringLiteral("F11")});
    remappedCommands.insert(QStringLiteral("undo"), {QStringLiteral("Alt+Z")});
    remappedCommands.insert(QStringLiteral("redo"), {QStringLiteral("Alt+Y")});
    require(shortcutSettings.setAllShortcutsAtomic(remappedCommands),
            "failed to customize toolbar command shortcuts");
    require(dispatchShortcut(shortcutWindow, Qt::Key_F8) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_F8, Qt::NoModifier, true) &&
                quickSaves == 1,
            "a shared Quick save key invokes the screenshot command once");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_F, Qt::ControlModifier) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_Escape) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_C, Qt::ControlModifier) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_Z, Qt::ControlModifier) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_Y, Qt::ControlModifier),
            "custom toolbar bindings must remove configurable defaults");
    require(dispatchShortcut(shortcutWindow, Qt::Key_F, Qt::AltModifier) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Escape, Qt::AltModifier) &&
                shortcutSettings.setShortcuts(QStringLiteral("print"), {}) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_Escape) && cancelActivations == 2,
            "editing a shared action must preserve an unrelated command waiting for key release");
    require(dispatchShortcut(shortcutWindow, Qt::Key_C, Qt::AltModifier) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Z, Qt::AltModifier) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Y, Qt::AltModifier) &&
                pinActivations == 2 && cancelActivations == 2 && copyActivations == 3 &&
                undoActivations == 2 && redoActivations == 2,
            "custom toolbar bindings must invoke commands at their configured phase");

    require(dispatchShortcut(shortcutWindow, Qt::Key_F11) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Return) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Enter, Qt::KeypadModifier) &&
                copyActivations == 6,
            "both configurable slots and both physical Enter keys must copy");
    require(shortcutSettings.setShortcuts(QStringLiteral("copy_to_clipboard"), {}),
            "clear the shared copy setting");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_F11) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_C, Qt::AltModifier) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Return) && copyActivations == 7,
            "Enter must continue to copy with an empty shared shortcut");
    require(shortcutSettings.setAllShortcutsAtomic(remappedCommands), "restore copy bindings");

    // Recognition presents an independent top-level surface, but it remains
    // part of the screenshot session. Screenshot and drawing commands must
    // continue to dispatch through the shared manager while that surface has
    // focus.
    interaction.setCanvasTool(ScreenshotActiveTool::Ocr);
    QWidget recognitionWindow(nullptr, Qt::Tool);
    recognitionWindow.show();
    recognitionWindow.winId();
    shortcutWindow.show();
    shortcutWindow.winId();
    if (recognitionWindow.windowHandle() != nullptr && shortcutWindow.windowHandle() != nullptr) {
        recognitionWindow.windowHandle()->setTransientParent(shortcutWindow.windowHandle());
    }
    shortcutManager.addScopeWindow(&recognitionWindow);
    require(dispatchShortcut(recognitionWindow, Qt::Key_F, Qt::AltModifier) &&
                dispatchShortcut(recognitionWindow, Qt::Key_Escape, Qt::AltModifier) &&
                dispatchShortcutRelease(recognitionWindow, Qt::Key_Escape) &&
                dispatchShortcut(recognitionWindow, Qt::Key_C, Qt::AltModifier) &&
                pinActivations == 3 && cancelActivations == 3 && copyActivations == 8,
            "screenshot commands must remain available from a focused recognition surface");
    require(dispatchShortcut(recognitionWindow, Qt::Key_W) && drawingToolActivations == 2,
            "drawing shortcuts must remain available from a focused recognition surface");
    recognitionWindow.hide();
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);

#ifdef Q_OS_MACOS
    const auto reset = QStringLiteral("reset_canvas");
    const int previousResets = resetCanvasActivations;
    const int previousCancels = cancelActivations;
    require(drawingShortcutSettings.setShortcuts(reset, {QStringLiteral("Ctrl+F4")}),
            "bind Command+F4 to Reset during capture");
    const auto commandF4 = [&] {
        dispatchShortcut(shortcutWindow, Qt::Key_F4, Qt::ControlModifier);
        dispatchShortcutRelease(shortcutWindow, Qt::Key_F4);
    };
    commandF4();
    require(resetCanvasActivations == previousResets + 1 && cancelActivations == previousCancels,
            "Command+F4 must reset once without closing capture on release");
    localShortcutInputAllowed = false;
    commandF4();
    require(resetCanvasActivations == previousResets + 1 && cancelActivations == previousCancels,
            "blocked Reset must not fall through to Close");
    require(drawingShortcutSettings.setShortcuts(reset, {}), "remove the Reset shortcut");
    commandF4();
    require(cancelActivations == previousCancels + 1,
            "unbinding Command+F4 restores standard Close immediately");
    localShortcutInputAllowed = true;
#endif

    require(shortcutSettings.setAllShortcutsAtomic(originalShortcuts),
            "failed to restore screenshot shortcuts after input test");
    require(drawingShortcutSettings.setAllShortcutsAtomic(originalDrawingShortcuts),
            "failed to restore drawing shortcuts after input test");
    cursorMoves.clear();
    require(dispatchShortcut(shortcutWindow, Qt::Key_Up),
            "restored cursor shortcut was not handled");
    require(cursorMoves == QVector<QPoint>{QPoint(0, -1)},
            "restored cursor shortcut must use the persisted configuration");
}

#ifdef Q_OS_MACOS
void standardCloseExitsScreenshotSession() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    QWidget overlay;
    QWidget toolbar;
    QWidget unrelated;
    QLineEdit editor(&overlay);
    overlay.show();
    toolbar.show();
    unrelated.show();
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&overlay);
    manager.addScopeWindow(&toolbar);
    int exits = 0;
    bool confirm = false;
    snow_shot::presentation::ScreenshotShortcutExitConfirmation confirmation(
        manager, [&] { ++exits; }, [](QWidget*) {});
    ScreenshotOverlayInputActions actions;
    actions.localShortcutInputAllowed = [] { return false; }; // A text editor owns input.
    actions.cancelCaptureViaShortcut = [&] { return confirmation.request(confirm, &overlay); };
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});
    ScreenshotOverlayShortcutController controller(manager, handler, interaction, intelligent,
                                                   actions);
    // Qt maps ControlModifier to Command on macOS.
    const auto press = [&](QWidget& receiver) {
        return dispatchShortcut(receiver, Qt::Key_W, Qt::ControlModifier);
    };
    const auto release = [&](QWidget& receiver) {
        return dispatchShortcutRelease(receiver, Qt::Key_W, Qt::ControlModifier);
    };
    const storage::ScreenshotShortcutSettings settings;
    const auto original = settings.allShortcuts();
    auto remapped = original;
    remapped.insert(QStringLiteral("move_cursor_up"), {QStringLiteral("Up")});
    remapped.insert(QStringLiteral("move_entire_selection"), {QStringLiteral("W")});
    require(settings.setAllShortcutsAtomic(remapped), "bind plain W to Move entire selection");
    require(press(overlay) && release(overlay) && exits == 1,
            "outside a drag, a plain W shortcut must leave Command+W available");
    require(settings.setAllShortcutsAtomic(original), "restore selection shortcuts");
    for (QWidget* receiver : {&overlay, &toolbar, static_cast<QWidget*>(&editor)}) {
        const int previous = exits;
        require(press(*receiver) && exits == previous,
                "standard Close must reserve the screenshot command until key release");
        require(release(*receiver) && exits == previous + 1,
                "overlay, toolbar and text editor must close through the session exit action");
    }
    const int previous = exits;
    static_cast<void>(press(unrelated));
    static_cast<void>(release(unrelated));
    require(exits == previous, "standard Close must not exit capture from unrelated windows");
    interaction.enterScrollingCapture();
    confirm = true;
    require(press(overlay) && release(overlay) && exits == previous,
            "standard Close must respect screenshot exit confirmation while scrolling");
    auto* modal = overlay.findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotShortcutExitConfirmation"));
    require(modal && modal->isOpen(), "standard Close opens the existing confirmation");
    static_cast<void>(press(toolbar));
    static_cast<void>(release(toolbar));
    require(exits == previous, "confirmation must suspend capture shortcuts");
    modal->acceptButton()->click();
    require(exits == previous + 1, "accepting confirmation exits capture exactly once");
}
#endif

void shortcutExitConfirmationGatesCancellation() {
    const storage::ScreenshotSettings settings;
    const bool originalConfirmation = settings.confirmBeforeExitingViaShortcut();
    const auto restore = qScopeGuard([&] {
        require(settings.setConfirmBeforeExitingViaShortcut(originalConfirmation),
                "restore screenshot exit confirmation preference");
    });
    require(settings.setConfirmBeforeExitingViaShortcut(true), "enable exit confirmation");
    QWidget owner;
    owner.show();
    QWidget otherDisplayOverlay;
    otherDisplayOverlay.show();
    otherDisplayOverlay.winId();
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    shortcutManager.addScopeWindow(&owner);

    int unrelatedActivations = 0;
    snow_shot::presentation::WindowShortcutManager::Binding unrelated;
    unrelated.id = QStringLiteral("confirmation-test.unrelated");
    unrelated.shortcuts = {
        snow_shot::shortcuts::resolveShortcut(QKeyCombination(Qt::NoModifier, Qt::Key_F11))};
    unrelated.activate = [&unrelatedActivations](const auto&) {
        ++unrelatedActivations;
        return true;
    };
    require(shortcutManager.addBinding(&owner, std::move(unrelated)) != 0,
            "failed to register confirmation suspension probe");

    int exits = 0;
    int restores = 0;
    QWidget* restoredOwner = nullptr;
    snow_shot::presentation::ScreenshotShortcutExitConfirmation confirmation(
        shortcutManager, [&exits]() { ++exits; },
        [&restores, &restoredOwner](QWidget* widget) {
            ++restores;
            restoredOwner = widget;
        });

    require(confirmation.request(false, &owner) && exits == 1 &&
                owner.findChild<adqt::widgets::AdModal*>(
                    QStringLiteral("screenshotShortcutExitConfirmation")) == nullptr,
            "disabled confirmation must exit immediately without creating a modal");
    exits = 0;

    require(confirmation.request(true, &owner), "enabled confirmation request was declined");
    auto* modal = owner.findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotShortcutExitConfirmation"));
    require(modal != nullptr && modal->ownerWindow() == &owner &&
                modal->windowModality() == Qt::ApplicationModal &&
                adqt::widgets::detail::blockingModalWindow(otherDisplayOverlay.windowHandle()) &&
                modal->mode() == adqt::widgets::AdModal::Mode::Window &&
                modal->windowTitle() == QStringLiteral("Exit screenshot?") &&
                modal->text() == QStringLiteral("Your current screenshot will be discarded") &&
                modal->acceptButton() != nullptr &&
                modal->acceptButton()->text() == QStringLiteral("Exit") &&
                modal->acceptAccentRole() == adqt::widgets::AdButton::AccentRole::Danger &&
                modal->rejectButton() != nullptr &&
                modal->rejectButton()->text() == QStringLiteral("Cancel") && exits == 0,
            "enabled confirmation must show the configured destructive modal on its owner");
    require(modal->acceptButton()->window()->isWindow() &&
                modal->acceptButton()->window() != &owner,
            "confirmation must use a native window that can cover floating screenshot tools");
    require(confirmation.request(true, &owner) &&
                owner.findChildren<adqt::widgets::AdModal*>(
                         QStringLiteral("screenshotShortcutExitConfirmation"))
                        .size() == 1,
            "repeated shortcut cancellation must reuse the active confirmation");
    require(!dispatchShortcut(owner, Qt::Key_F11) && unrelatedActivations == 0,
            "screenshot shortcuts must remain suspended while confirmation is open");

    modal->rejectButton()->click();
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(exits == 0 && restores == 1 && restoredOwner == &owner &&
                dispatchShortcut(owner, Qt::Key_F11) && unrelatedActivations == 1 &&
                settings.confirmBeforeExitingViaShortcut(),
            "rejecting confirmation must preserve capture, restore its owner, and resume input");

    require(confirmation.request(true, &owner), "Escape confirmation request was declined");
    modal = owner.findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotShortcutExitConfirmation"));
    const auto modalOverlays = owner.findChildren<QWidget*>(QStringLiteral("ad-modal-overlay"));
    const auto visibleOverlay =
        std::find_if(modalOverlays.cbegin(), modalOverlays.cend(),
                     [](const QWidget* overlay) { return overlay->isVisible(); });
    QWidget* modalOverlay = visibleOverlay != modalOverlays.cend() ? *visibleOverlay : nullptr;
    require(modal != nullptr && modalOverlay != nullptr, "Escape confirmation modal did not open");
    const auto modalShortcuts = modalOverlay->findChildren<QShortcut*>();
    const auto escapeShortcut =
        std::find_if(modalShortcuts.cbegin(), modalShortcuts.cend(), [](const QShortcut* shortcut) {
            return shortcut->key() == QKeySequence(Qt::Key_Escape);
        });
    require(escapeShortcut != modalShortcuts.cend(),
            "Escape confirmation shortcut was not available");
    (*escapeShortcut)->activated();
    QCoreApplication::processEvents();
    require(!modal->isOpen(), "Escape must close the confirmation modal");
    require(exits == 0, "Escape must not exit capture");
    require(restores == 2, "Escape must restore the capture owner");
    require(confirmation.request(true, &owner), "acceptance confirmation request was declined");
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!dispatchShortcut(owner, Qt::Key_F11) && unrelatedActivations == 1,
            "deleting an older confirmation must preserve the new input suspension");
    modal = owner.findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotShortcutExitConfirmation"));
    require(modal != nullptr, "acceptance confirmation modal did not open");
    modal->acceptButton()->click();
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(exits == 1 && restores == 2 && dispatchShortcut(owner, Qt::Key_F11) &&
                unrelatedActivations == 2 && settings.confirmBeforeExitingViaShortcut(),
            "accepting confirmation must exit exactly once and resume shortcut input");

    require(confirmation.request(true, &owner), "open exit confirmation for Don't ask again");
    QCoreApplication::processEvents();
    modal = owner.findChild<adqt::widgets::AdModal*>(
        QStringLiteral("screenshotShortcutExitConfirmation"));
    auto* skip = modal->acceptButton()->parentWidget()->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("confirmationDontAskAgainButton"));
    require(skip != nullptr, "exit confirmation exposes Don't ask again");
    require(skip->isVisible(), "Don't ask again is visible in the confirmation footer");
    require(skip->text() == QStringLiteral("Don't ask again"), "Don't ask again uses English copy");
    require(!skip->isDefault(), "Don't ask again must require an explicit choice");
    class SkipTranslator final : public QTranslator {
      public:
        QString translate(const char* context, const char* source, const char*,
                          int) const override {
            if (QByteArray(context) == "ConfirmationSkipButton" &&
                QByteArray(source) == "Don't ask again")
                return QStringLiteral("Translated skip confirmation");
            return {};
        }
    } translator;
    QApplication::installTranslator(&translator);
    QEvent languageChange(QEvent::LanguageChange);
    QApplication::sendEvent(skip, &languageChange);
    require(skip->text() == QStringLiteral("Translated skip confirmation"),
            "Don't ask again retranslates while the confirmation is open");
    QApplication::removeTranslator(&translator);
    QApplication::sendEvent(skip, &languageChange);
    skip->click();
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(exits == 2 && restores == 2 && !settings.confirmBeforeExitingViaShortcut() &&
                dispatchShortcut(owner, Qt::Key_F11) && unrelatedActivations == 3,
            "Don't ask again disables exit confirmation, exits once, and resumes input");
    auto& appStorage = storage::ApplicationStorage::instance();
    require(appStorage.configuration().flushNow().success, "flush disabled exit confirmation");
    storage::ConfigurationStore reloaded(
        QDir(appStorage.configurationDirectory()).filePath(QStringLiteral("config.json")), true,
        false);
    require(
        !reloaded.value(QStringLiteral("screenshot/confirm_before_exiting_via_shortcut")).toBool(),
        "Don't ask again persists the disabled screenshot confirmation");
    require(confirmation.request(settings.confirmBeforeExitingViaShortcut(), &owner) &&
                exits == 3 &&
                !owner.findChild<adqt::widgets::AdModal*>(
                    QStringLiteral("screenshotShortcutExitConfirmation")),
            "subsequent screenshot exits skip the confirmation");
}

void rightClickSeparatesDismissalFromSelectionChanges() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    int cancels = 0;
    ScreenshotOverlayInputActions actions;
    actions.cancelCapture = [&] { ++cancels; };
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});
    require(handler.handleRightClick(nullptr, {}) ==
                    ScreenshotOverlayRightClickResult::CancelCapture &&
                cancels == 0,
            "intelligent selection right press must only request deferred cancellation");
    handler.completeRightClickCancellation();
    require(cancels == 1, "release completion must execute capture cancellation");
    handler.armCanvasColorSampling();
    require(handler.handleRightClick(nullptr, {}) == ScreenshotOverlayRightClickResult::Handled &&
                cancels == 1,
            "color sampling cancellation must not dismiss the overlay");
}

void areaTypesExitFromPreselectionButKeepDraftCancellation() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("area-types"), QStringLiteral("area-types"),
                                   QRect(0, 0, 300, 300), solidImage(QSize(300, 300), Qt::white)));
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    int exits = 0;
    int expectedExits = 0;
    ScreenshotOverlayInputActions actions;
    actions.cancelCapture = [&] { ++exits; };
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});

    for (const auto type : {ScreenshotRegionType::Rectangle, ScreenshotRegionType::Polyline,
                            ScreenshotRegionType::Curve, ScreenshotRegionType::Freehand}) {
        selection.clearSelection();
        selection.setRegionType(type);
        interaction.enterOverlayVisible(type == ScreenshotRegionType::Rectangle);
        if (type == ScreenshotRegionType::Rectangle)
            selection.setSelectionRect(QRectF(20, 20, 80, 60)); // Smart hover candidate.
        require(interaction.preselectionActive(selection),
                "the initial area-selection phase must include every region type");
        require(handler.handleRightClick(nullptr, QPointF(10, 10)) ==
                        ScreenshotOverlayRightClickResult::CancelCapture &&
                    exits == expectedExits,
                "right press during preselection must defer capture exit for every region type");
        handler.completeRightClickCancellation();
        require(exits == ++expectedExits, "release completion must exit once for each area type");

        if (type != ScreenshotRegionType::Rectangle) {
            handler.handleMousePress(nullptr, QPointF(20, 20));
            require(selection.constructionActive() && !interaction.preselectionActive(selection),
                    "starting a custom outline must end the initial area-selection phase");
            require(handler.handleRightClick(nullptr, QPointF(20, 20)) ==
                            ScreenshotOverlayRightClickResult::Handled &&
                        !selection.constructionActive() && exits == expectedExits,
                    "right press during a custom outline must cancel its draft");
            require(interaction.preselectionActive(selection),
                    "canceling an initial outline must restore the initial selection phase");
        } else {
            static_cast<void>(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::Marquee));
            require(!interaction.preselectionActive(selection),
                    "a rectangle drag must hide the area type indicator");
            interaction.cancelDrag();
        }
        selection.setSelectionRect(QRectF(20, 20, 80, 60));
        interaction.confirmSelection();
        require(!interaction.preselectionActive(selection),
                "a confirmed area must not display the initial area type indicator");
    }

    selection.clearSelection();
    interaction.enterOverlayVisible(false);
    require(interaction.preselectionActive(selection) &&
                handler.handleRightClick(nullptr, {}) ==
                    ScreenshotOverlayRightClickResult::CancelCapture,
            "manual rectangle fallback must also exit from the initial selection phase");
}

struct RightClickReselectionFixture {
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    bool smart = false;
    bool viewingHistory = false;
    int reselections = 0;
    int historyChecks = 0;
    int confirmations = 0;
    int cancellations = 0;
    QVector<ScreenshotActiveTool> activatedTools;
    ScreenshotOverlayInputHandler input{
        {capture, interaction, selection, intelligent, geometry, displays, actions()}};

    explicit RightClickReselectionFixture(ScreenshotActiveTool tool = ScreenshotActiveTool::Shape) {
        displays.appendDisplay(display(QStringLiteral("right-click"), QStringLiteral("right-click"),
                                       QRect(0, 0, 400, 300),
                                       solidImage(QSize(400, 300), Qt::white)));
        geometry.rebuild(displays);
        selection.setSelectionRect(QRectF(40, 40, 120, 100));
        intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
        interaction.setCanvasTool(tool);
        capture.sessionState = ScreenshotSessionState::Editing;
    }

    ScreenshotOverlayInputActions actions() {
        ScreenshotOverlayInputActions result;
        result.activateTool = [this](ScreenshotActiveTool tool,
                                     ScreenshotToolActivationReason reason) {
            require(reason == ScreenshotToolActivationReason::Reselection,
                    "reselection must retire the previous tool's input surface");
            activatedTools.append(tool);
            if (tool == ScreenshotActiveTool::Move)
                interaction.setMoveTool(selection.hasPixelSelection(), smart);
            else
                interaction.setCanvasTool(tool);
            return true;
        };
        result.returnToIntelligentSelection = [this](const QPoint&) {
            ++reselections;
            selection.clearSelection();
            intelligent.clearTransientState();
            interaction.returnToSelectionMode(smart);
            capture.sessionState = ScreenshotSessionState::OverlayVisible;
            return true;
        };
        result.reselectHistoricalScreenshot = [this] {
            ++historyChecks;
            if (!viewingHistory)
                return false;
            selection.clearSelection();
            intelligent.setSmartSelectionSuppressed(true);
            interaction.returnToSelectionMode(false);
            capture.sessionState = ScreenshotSessionState::OverlayVisible;
            return true;
        };
        result.selectionConfirmed = [this] { ++confirmations; };
        result.currentLogicalCursorPosition = [] { return QPoint(200, 150); };
        result.cancelCapture = [this] {
            ++cancellations;
            input.endCaptureSession();
            interaction.reset();
            selection.reset();
        };
        return result;
    }

    void beginReselection() {
        require(input.handleRightClick(nullptr, QPointF(250, 220)) ==
                        ScreenshotOverlayRightClickResult::Handled &&
                    interaction.moveToolActive(),
                "outside right click must temporarily activate Edit selection");
    }

    void requireRestored(ScreenshotActiveTool tool) const {
        require(interaction.activeTool() == tool && interaction.editing() &&
                    activatedTools ==
                        QVector<ScreenshotActiveTool>{ScreenshotActiveTool::Move, tool},
                "confirmed reselection must restore the exact previous tool once");
    }
};

void nonMoveToolsReselectOnlyOutsideCaptureBounds() {
    const ScreenshotActiveTool tools[] = {
        ScreenshotActiveTool::Select,
        ScreenshotActiveTool::Shape,
        ScreenshotActiveTool::Arrow,
        ScreenshotActiveTool::Line,
        ScreenshotActiveTool::Brush,
        ScreenshotActiveTool::RectangleHighlight,
        ScreenshotActiveTool::BrushHighlight,
        ScreenshotActiveTool::Eraser,
        ScreenshotActiveTool::RectangleFilter,
        ScreenshotActiveTool::Watermark,
        ScreenshotActiveTool::Text,
        ScreenshotActiveTool::SequenceNumber,
        ScreenshotActiveTool::Ocr,
        ScreenshotActiveTool::Table,
        ScreenshotActiveTool::Qr,
        ScreenshotActiveTool::BrushFilter,
        ScreenshotActiveTool::Spotlight,
        ScreenshotActiveTool::Markdown,
        ScreenshotActiveTool::Html,
        ScreenshotActiveTool::AutoFilter,
        ScreenshotActiveTool::Latex,
        ScreenshotActiveTool::RectangleEraser,
        ScreenshotActiveTool::BrushEraser,
        ScreenshotActiveTool::TextTranslation,
        ScreenshotActiveTool::Distance,
        ScreenshotActiveTool::Angle,
        ScreenshotActiveTool::Magnifier,
        ScreenshotActiveTool::SpeechBubble,
        ScreenshotActiveTool::Bracket,
    };
    for (const auto tool : tools) {
        for (const auto point : {QPointF(80, 80), QPointF(40, 90), QPointF(160, 90),
                                 QPointF(100, 40), QPointF(100, 140), QPointF(160, 140)}) {
            RightClickReselectionFixture fixture(tool);
            const auto original = fixture.selection.selectionRegion();
            require(fixture.input.handleRightClick(nullptr, point) !=
                            ScreenshotOverlayRightClickResult::CancelCapture &&
                        fixture.interaction.activeTool() == tool &&
                        fixture.selection.selectionRegion() == original &&
                        fixture.activatedTools.isEmpty() && fixture.reselections == 0 &&
                        fixture.historyChecks == 0,
                    "inside and boundary right clicks must retain every non-Move tool");
        }
        for (const auto point :
             {QPointF(39.99, 90), QPointF(160.01, 90), QPointF(100, 39.99), QPointF(100, 140.01)}) {
            RightClickReselectionFixture fixture(tool);
            require(fixture.input.handleRightClick(nullptr, point) ==
                            ScreenshotOverlayRightClickResult::Handled &&
                        fixture.interaction.manualSelecting() &&
                        fixture.interaction.moveToolActive() &&
                        !fixture.selection.hasPixelSelection() && fixture.reselections == 1 &&
                        fixture.activatedTools ==
                            QVector<ScreenshotActiveTool>{ScreenshotActiveTool::Move},
                    "outside right click must enter reselection for every non-Move tool");
            fixture.selection.setSelectionRect(QRectF(70, 60, 160, 140));
            fixture.input.confirmSelection();
            fixture.requireRestored(tool);
        }
    }
    for (const bool withHole : {false, true}) {
        RightClickReselectionFixture fixture;
        const QRegion region =
            withHole ? QRegion(QRect(40, 40, 120, 100)).subtracted(QRect(70, 60, 40, 40))
                     : QRegion(QRect(40, 40, 30, 100)).united(QRect(130, 40, 30, 100));
        fixture.selection.setSelectionRegion(region);
        require(!fixture.selection.selectionRegion().contains(QPointF(90, 80)),
                "compound fixture must place the pointer in a hole or gap");
        require(fixture.input.handleRightClick(nullptr, QPointF(90, 80)) !=
                        ScreenshotOverlayRightClickResult::CancelCapture &&
                    fixture.interaction.activeTool() == ScreenshotActiveTool::Shape &&
                    fixture.reselections == 0 && fixture.activatedTools.isEmpty(),
                "holes and gaps inside capture bounds must retain annotation interaction");
    }
}

void rightClickReselectionRestoresAfterManualAndSmartConfirmation() {
    for (const bool smart : {false, true}) {
        RightClickReselectionFixture fixture(ScreenshotActiveTool::Brush);
        fixture.smart = smart;
        fixture.beginReselection();
        fixture.input.confirmSelection();
        fixture.input.resetTransientShortcuts();
        require(fixture.interaction.moveToolActive() && fixture.confirmations == 0 &&
                    fixture.activatedTools.size() == 1,
                "empty selection and transient shortcut reset must retain pending restoration");
        if (smart) {
            fixture.selection.setSelectionRect(QRectF(70, 60, 160, 140));
            require(fixture.intelligent.applyCanvasHitPath({QRectF(70, 60, 160, 140)},
                                                           fixture.geometry.canvasBounds(), 1.0),
                    "smart reselection fixture must accept a candidate");
            fixture.input.handleMousePress(nullptr, QPointF(100, 100));
            fixture.input.handleMouseRelease(nullptr, QPointF(100, 100));
        } else {
            fixture.input.handleMousePress(nullptr, QPointF(70, 60));
            // Manual marquees include both pointer cells, unlike a smart candidate's extent.
            fixture.input.handleMouseMove(nullptr, QPointF(229, 199));
            fixture.input.handleMouseRelease(nullptr, QPointF(229, 199));
        }
        fixture.requireRestored(ScreenshotActiveTool::Brush);
        require(fixture.confirmations == 1 &&
                    fixture.selection.pixelSelection() == QRect(70, 60, 160, 140),
                "manual and smart reselection must confirm the replacement exactly once");
        fixture.input.resetTransientShortcuts();
        require(fixture.activatedTools.size() == 2,
                "later shortcut cleanup must not repeat tool restoration");
    }
}

void rightClickReselectionWaitsForCustomRegionCompletion() {
    for (const auto type : {ScreenshotRegionType::Polyline, ScreenshotRegionType::Curve,
                            ScreenshotRegionType::Freehand}) {
        RightClickReselectionFixture fixture(ScreenshotActiveTool::Text);
        fixture.selection.setRegionType(type);
        fixture.beginReselection();
        fixture.input.handleMousePress(nullptr, QPointF(30, 30));
        if (type == ScreenshotRegionType::Freehand) {
            fixture.input.handleMouseMove(nullptr, QPointF(180, 30));
            fixture.input.handleMouseMove(nullptr, QPointF(180, 180));
            fixture.input.handleMouseMove(nullptr, QPointF(30, 180));
            fixture.input.confirmSelection();
            require(fixture.selection.constructionActive() && fixture.confirmations == 0 &&
                        fixture.activatedTools.size() == 1,
                    "unfinished freehand selection must retain pending tool restoration");
            fixture.input.handleMouseRelease(nullptr, QPointF(30, 30));
        } else {
            fixture.input.handleMouseRelease(nullptr, QPointF(30, 30));
            fixture.input.handleMousePress(nullptr, QPointF(180, 30));
            fixture.input.handleMouseRelease(nullptr, QPointF(180, 30));
            fixture.input.confirmSelection();
            require(fixture.input.handleRegionDoubleClick(nullptr, QPointF(180, 30)) &&
                        fixture.selection.constructionActive() && fixture.confirmations == 0 &&
                        fixture.activatedTools.size() == 1,
                    "degenerate custom selection must retain pending tool restoration");
            fixture.input.handleMouseRelease(nullptr, QPointF(180, 30));
            fixture.input.handleMousePress(nullptr, QPointF(100, 180));
            fixture.input.handleMouseRelease(nullptr, QPointF(100, 180));
            require(fixture.input.handleRegionDoubleClick(nullptr, QPointF(100, 180)),
                    "custom reselection must consume its closing double click");
            fixture.input.handleMouseRelease(nullptr, QPointF(100, 180));
        }
        fixture.requireRestored(ScreenshotActiveTool::Text);
        require(fixture.confirmations == 1 && !fixture.selection.constructionActive(),
                "custom reselection must confirm and restore once after its outline closes");
    }
}

void selectionShortcutsRestorePendingReselectionTool() {
    for (const bool previousSelection : {false, true}) {
        RightClickReselectionFixture fixture(ScreenshotActiveTool::BrushHighlight);
        fixture.beginReselection();
        const QRect expected = previousSelection ? QRect(70, 60, 160, 140) : QRect(0, 0, 400, 300);
        if (previousSelection) {
            ScreenshotSelectionParams params;
            params.selection = expected;
            require(fixture.input.restorePreviousSelection(params),
                    "previous-selection shortcut must confirm a pending reselection");
        } else {
            require(fixture.input.selectCurrentScreen(),
                    "select-screen shortcut must confirm a pending reselection");
        }
        fixture.requireRestored(ScreenshotActiveTool::BrushHighlight);
        fixture.input.resetTransientShortcuts();
        require(fixture.selection.pixelSelection() == expected && fixture.confirmations == 1 &&
                    fixture.activatedTools.size() == 2,
                "selection shortcuts must retain exact geometry and restore the prior tool once");
    }
}

void rightClickReselectionCancellationAndSessionEndDiscardRestoration() {
    for (const bool cancelViaRightClick : {false, true}) {
        RightClickReselectionFixture fixture;
        fixture.beginReselection();
        if (cancelViaRightClick) {
            require(fixture.input.handleRightClick(nullptr, QPointF(250, 220)) ==
                            ScreenshotOverlayRightClickResult::CancelCapture &&
                        fixture.cancellations == 0,
                    "second preselection right press must defer screenshot cancellation");
            fixture.input.completeRightClickCancellation();
            require(fixture.cancellations == 1,
                    "right button release must complete screenshot cancellation once");
        } else {
            fixture.input.endCaptureSession();
            fixture.interaction.reset();
            fixture.selection.reset();
        }
        ++fixture.capture.sessionId;
        fixture.interaction.enterOverlayVisible(false);
        fixture.selection.setSelectionRect(QRectF(70, 60, 160, 140));
        fixture.input.confirmSelection();
        require(fixture.interaction.moveToolActive() && fixture.activatedTools.size() == 1,
                "a new capture must never restore a terminated capture's annotation tool");
    }
}

void explicitReselectionShortcutSupersedesPreviousTool() {
    RightClickReselectionFixture fixture;
    fixture.beginReselection();
    fixture.selection.setSelectionRect(QRectF(70, 60, 160, 140));
    int commands = 0;
    require(fixture.input.activateToolbarShortcutForSelection([&] {
        ++commands;
        fixture.interaction.setCanvasTool(ScreenshotActiveTool::Arrow);
        return true;
    }),
            "a drawing shortcut must be able to confirm a pending reselection");
    fixture.input.resetTransientShortcuts();
    require(commands == 1 && fixture.interaction.activeTool() == ScreenshotActiveTool::Arrow &&
                fixture.activatedTools.size() == 1,
            "explicit drawing shortcut must supersede the previously active tool");
    fixture.interaction.setMoveTool(true, false);
    fixture.input.confirmSelection();
    require(fixture.interaction.moveToolActive() && fixture.activatedTools.size() == 1,
            "superseded tool restoration must not survive a later selection confirmation");

    RightClickReselectionFixture explicitMove;
    explicitMove.beginReselection();
    explicitMove.input.discardReselectionTool();
    explicitMove.interaction.setMoveTool(false, false);
    explicitMove.selection.setSelectionRect(QRectF(70, 60, 160, 140));
    explicitMove.input.confirmSelection();
    require(explicitMove.interaction.moveToolActive() && explicitMove.confirmations == 1 &&
                explicitMove.activatedTools ==
                    QVector<ScreenshotActiveTool>{ScreenshotActiveTool::Move},
            "an explicit Move command must discard pending restoration before confirmation");
}

void historicalReselectionRestoresToolAfterManualConfirmation() {
    RightClickReselectionFixture fixture(ScreenshotActiveTool::Angle);
    fixture.viewingHistory = true;
    require(fixture.input.handleRightClick(nullptr, QPointF(80, 80)) ==
                    ScreenshotOverlayRightClickResult::Ignored &&
                fixture.historyChecks == 0 &&
                fixture.interaction.activeTool() == ScreenshotActiveTool::Angle,
            "inside right click must preserve the drawing tool when viewing history");
    require(fixture.input.handleRightClick(nullptr, QPointF(250, 220)) ==
                    ScreenshotOverlayRightClickResult::ReselectingHistory &&
                fixture.historyChecks == 1 && fixture.reselections == 0 &&
                fixture.interaction.manualSelecting() && !fixture.selection.hasPixelSelection() &&
                fixture.activatedTools == QVector<ScreenshotActiveTool>{ScreenshotActiveTool::Move},
            "outside right click must enter manual history reselection with Move");

    class ReadySelector final : public ScreenshotSelectorServicePort {
      public:
        void resetHitTestState() override {}
        void discardInitialResult() override {}
        bool ready() const override {
            return true;
        }
        bool refreshInFlight() const override {
            return false;
        }
        bool startRefresh(const QVector<std::uintptr_t>&) override {
            return true;
        }
        bool requestHitTest(const QPoint&, ScreenshotSelectorHitTestMode) override {
            ++requests;
            return true;
        }
        int requests = 0;
    } selector;
    class NoExclusions final : public ScreenshotOverlayExclusionPort {
      public:
        QVector<std::uintptr_t> excludedHwnds(const ScreenshotDisplaySession&) const override {
            return {};
        }
    } exclusions;
    ScreenshotSelectorWorkflow workflow({fixture.capture,
                                         selector,
                                         exclusions,
                                         fixture.displays,
                                         fixture.geometry,
                                         fixture.interaction,
                                         fixture.selection,
                                         fixture.intelligent,
                                         {}});
    workflow.updateSmartSelectionMode(snow_shot::SmartSelectionMode::Window);
    workflow.handleRefreshFinished(true);
    workflow.handleInitialResult(true, {QRectF(70, 60, 160, 140)});
    require(fixture.interaction.manualSelecting() && !fixture.selection.hasPixelSelection() &&
                !fixture.intelligent.smartSelectionEnabled() && selector.requests == 0,
            "smart settings and late selector results must keep history reselection empty");

    fixture.input.handleMousePress(nullptr, QPointF(70, 60));
    fixture.input.handleMouseMove(nullptr, QPointF(229, 199));
    fixture.input.handleMouseRelease(nullptr, QPointF(229, 199));
    fixture.requireRestored(ScreenshotActiveTool::Angle);
}

void rightClickReselectionTests() {
    nonMoveToolsReselectOnlyOutsideCaptureBounds();
    rightClickReselectionRestoresAfterManualAndSmartConfirmation();
    rightClickReselectionWaitsForCustomRegionCompletion();
    selectionShortcutsRestorePendingReselectionTool();
    rightClickReselectionCancellationAndSessionEndDiscardRestoration();
    explicitReselectionShortcutSupersedesPreviousTool();
    historicalReselectionRestoresToolAfterManualConfirmation();
}

void scrollingCaptureRoutesEveryToolbarShortcut() {
    const storage::ScreenshotShortcutSettings settings;
    const auto original = settings.allShortcuts();
    const QStringList commands{
        QStringLiteral("move_tool"),
        QStringLiteral("table_recognition"),
        QStringLiteral("qr_code_recognition"),
        QStringLiteral("text_recognition"),
        QStringLiteral("text_translation"),
        QStringLiteral("video_recording"),
        QStringLiteral("scrolling_screenshot"),
        QStringLiteral("save_as_file"),
        QStringLiteral("pin_to_screen"),
        QStringLiteral("pin_window_to_screen"),
        QStringLiteral("cancel_screenshot"),
        QStringLiteral("copy_to_clipboard"),
        QStringLiteral("undo"),
        QStringLiteral("redo"),
    };
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    QWidget window;
    window.show();
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    QStringList dispatched;
    bool inputAllowed = true;
    bool commandEnabled = true;
    ScreenshotOverlayInputActions actions;
    actions.localShortcutInputAllowed = [&]() { return inputAllowed; };
    actions.activateScreenshotShortcut = [&](const QString& id) {
        if (!commandEnabled) {
            return false;
        }
        dispatched.append(id);
        return true;
    };
    actions.cancelCaptureViaShortcut = [&]() {
        if (!commandEnabled) {
            return false;
        }
        dispatched.append(QStringLiteral("cancel_screenshot"));
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});
    ScreenshotOverlayShortcutController controller(manager, handler, interaction, intelligent,
                                                   actions);
    for (const auto& command : commands) {
        auto shortcuts = original;
        for (auto& keys : shortcuts) {
            keys.clear();
        }
        shortcuts[command] = {QStringLiteral("Ctrl+Alt+F12")};
        require(settings.setAllShortcutsAtomic(shortcuts), "failed to bind toolbar command");
        interaction.enterScrollingCapture();
        dispatched.clear();
        require(dispatchShortcut(window, Qt::Key_F12, Qt::ControlModifier | Qt::AltModifier),
                "toolbar command must accept its trigger");
        if (command == QStringLiteral("cancel_screenshot")) {
            require(dispatched.isEmpty(), "screenshot cancel must wait for release");
            require(dispatchShortcutRelease(window, Qt::Key_F12),
                    "cancel release must be consumed");
        }
        require(dispatched == QStringList{command},
                "every scrolling toolbar shortcut must invoke the common command exactly once");
        commandEnabled = false;
        const bool accepted =
            dispatchShortcut(window, Qt::Key_F12, Qt::ControlModifier | Qt::AltModifier);
        if (command == QStringLiteral("cancel_screenshot")) {
            require(accepted && dispatchShortcutRelease(window, Qt::Key_F12),
                    "a reserved release stays consumed even when the action declines");
        } else {
            require(!accepted, "a declined press action must remain unhandled");
        }
        require(dispatched.size() == 1,
                "a declined toolbar command must not be replaced by a shortcut implementation");
        commandEnabled = true;
        inputAllowed = false;
        require(!dispatchShortcut(window, Qt::Key_F12, Qt::ControlModifier | Qt::AltModifier) &&
                    dispatched.size() == 1,
                "text input must retain shortcuts while scrolling, including cancellation");
        static_cast<void>(dispatchShortcutRelease(window, Qt::Key_F12));
        require(dispatched.size() == 1, "blocked shortcuts must not activate on release");
        inputAllowed = true;
    }
    require(settings.setAllShortcutsAtomic(original), "failed to restore toolbar shortcuts");
}

void intelligentSelectionSupportsCursorMovementShortcuts() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    QWidget shortcutWindow;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    shortcutManager.addScopeWindow(&shortcutWindow);

    QVector<QPoint> cursorMoves;
    ScreenshotOverlayInputActions actions;
    actions.physicalCursorMovementAvailable = []() { return true; };
    actions.moveCursorOnePixel = [&cursorMoves](const QPoint& direction) {
        cursorMoves.push_back(direction);
        return true;
    };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        actions,
    });
    ScreenshotOverlayShortcutController shortcutController(shortcutManager, handler, interaction,
                                                           intelligent, actions);

    require(dispatchShortcut(shortcutWindow, Qt::Key_W) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_W) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Up) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_Up) &&
                dispatchShortcut(shortcutWindow, Qt::Key_S) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_S) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Down) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_Down) &&
                dispatchShortcut(shortcutWindow, Qt::Key_A) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_A) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Left) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_Left) &&
                dispatchShortcut(shortcutWindow, Qt::Key_D) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_D) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Right) &&
                dispatchShortcut(shortcutWindow, Qt::Key_Right, Qt::NoModifier, true) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_Right),
            "cursor movement shortcuts were not handled during intelligent selection");
    require(cursorMoves ==
                QVector<QPoint>{
                    QPoint(0, -1),
                    QPoint(0, -1),
                    QPoint(0, 1),
                    QPoint(0, 1),
                    QPoint(-1, 0),
                    QPoint(-1, 0),
                    QPoint(1, 0),
                    QPoint(1, 0),
                    QPoint(1, 0),
                },
            "configured cursor shortcuts must move in every direction and auto-repeat");
}

void heldCursorMovementShortcutsCombineDirections() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    QWidget window;
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    QVector<QPoint> moves;
    ScreenshotOverlayInputActions actions;
    actions.physicalCursorMovementAvailable = [] { return true; };
    actions.moveCursorOnePixel = [&](const QPoint& direction) {
        moves.push_back(direction);
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});
    ScreenshotOverlayShortcutController controller(manager, handler, interaction, intelligent,
                                                   actions);

    require(dispatchShortcut(window, Qt::Key_Left) && dispatchShortcut(window, Qt::Key_Up),
            "both cursor direction presses must be handled");
    require(moves == QVector<QPoint>{QPoint(-1, 0), QPoint(-1, -1)},
            "holding Left while pressing Up must move the cursor diagonally up-left");
    require(dispatchShortcut(window, Qt::Key_Up, Qt::NoModifier, true) &&
                moves.constLast() == QPoint(-1, -1) && moves.size() == 3,
            "repeating either held key must retain the combined cursor direction");
    require(dispatchShortcutRelease(window, Qt::Key_Left) &&
                dispatchShortcut(window, Qt::Key_Up, Qt::NoModifier, true) &&
                moves.constLast() == QPoint(0, -1) && moves.size() == 4,
            "releasing Left must leave only Up active");
    require(dispatchShortcutRelease(window, Qt::Key_Up),
            "the final cursor direction release must be handled");

    const storage::ScreenshotShortcutSettings settings;
    const auto original = settings.allShortcuts();
    auto configured = original;
    for (auto& bindings : configured)
        bindings.clear();
    configured[QStringLiteral("move_cursor_left")] = {QStringLiteral("Ctrl+Alt+K")};
    configured[QStringLiteral("move_cursor_up")] = {QStringLiteral("Ctrl+Alt+I")};
    require(settings.setAllShortcutsAtomic(configured), "configure custom cursor directions");
    moves.clear();
    require(dispatchShortcut(window, Qt::Key_K, Qt::ControlModifier | Qt::AltModifier) &&
                dispatchShortcut(window, Qt::Key_I, Qt::ControlModifier | Qt::AltModifier) &&
                moves == QVector<QPoint>{QPoint(-1, 0), QPoint(-1, -1)},
            "configured movement chords must stack by direction");
    require(dispatchShortcutRelease(window, Qt::Key_K) &&
                dispatchShortcut(window, Qt::Key_I, Qt::ControlModifier | Qt::AltModifier, true) &&
                moves.size() == 3 && moves.constLast() == QPoint(0, -1),
            "movement chord releases must balance even after their modifiers are released");
    require(dispatchShortcutRelease(window, Qt::Key_I), "release the final custom cursor chord");
    require(settings.setAllShortcutsAtomic(original), "restore cursor shortcut configuration");
}

void cursorMovementEligibilityFollowsInteractionState() {
    ScreenshotInteractionState interaction;
    require(!interaction.cursorMovementEnabled(),
            "an inactive screenshot must not enable cursor movement");

    interaction.enterOverlayVisible(true);
    require(interaction.cursorMovementEnabled(),
            "the Move tool must enable cursor movement during selection");

    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(interaction.cursorMovementEnabled(),
            "a drawing tool must enable cursor movement while editing");

    interaction.enterOverlayVisible(false);
    require(interaction.cursorMovementEnabled(), "manual selection must enable cursor movement");
    interaction.confirmSelection();
    require(interaction.cursorMovementEnabled(),
            "a confirmed selection must enable cursor movement");
    interaction.setOcrTool();
    require(interaction.enterSelectionDrag(ScreenshotSelectionDragMode::Marquee) &&
                interaction.cursorMovementEnabled(),
            "recognition selection drags must retain cursor movement");

    interaction.enterScrollingCapture();
    require(!interaction.cursorMovementEnabled(),
            "scrolling capture must not enable cursor movement");
}

void cursorMovementShortcutsAreIndependentOfActiveTool() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    QWidget shortcutWindow;
    snow_shot::presentation::WindowShortcutManager shortcutManager;
    shortcutManager.addScopeWindow(&shortcutWindow);

    bool inputAllowed = true;
    bool physicalCursorAvailable = true;
    QVector<QPoint> cursorMoves;
    ScreenshotOverlayInputActions actions;
    actions.localShortcutInputAllowed = [&] { return inputAllowed; };
    actions.physicalCursorMovementAvailable = [&] { return physicalCursorAvailable; };
    actions.moveCursorOnePixel = [&](const QPoint& direction) {
        cursorMoves.push_back(direction);
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {captureState, interaction, selection, intelligent, geometry, displays, actions});
    ScreenshotOverlayShortcutController shortcuts(shortcutManager, handler, interaction,
                                                  intelligent, actions);

    const ScreenshotActiveTool tools[] = {
        ScreenshotActiveTool::Move,
        ScreenshotActiveTool::Select,
        ScreenshotActiveTool::Shape,
        ScreenshotActiveTool::Arrow,
        ScreenshotActiveTool::Line,
        ScreenshotActiveTool::Brush,
        ScreenshotActiveTool::RectangleHighlight,
        ScreenshotActiveTool::BrushHighlight,
        ScreenshotActiveTool::Eraser,
        ScreenshotActiveTool::RectangleFilter,
        ScreenshotActiveTool::Watermark,
        ScreenshotActiveTool::Text,
        ScreenshotActiveTool::SequenceNumber,
        ScreenshotActiveTool::Ocr,
        ScreenshotActiveTool::Table,
        ScreenshotActiveTool::Qr,
        ScreenshotActiveTool::BrushFilter,
        ScreenshotActiveTool::Spotlight,
        ScreenshotActiveTool::Markdown,
        ScreenshotActiveTool::Html,
        ScreenshotActiveTool::AutoFilter,
        ScreenshotActiveTool::Latex,
        ScreenshotActiveTool::RectangleEraser,
        ScreenshotActiveTool::BrushEraser,
    };
    const std::pair<Qt::Key, QPoint> movements[] = {
        {Qt::Key_W, QPoint(0, -1)},    {Qt::Key_S, QPoint(0, 1)},     {Qt::Key_A, QPoint(-1, 0)},
        {Qt::Key_D, QPoint(1, 0)},     {Qt::Key_Up, QPoint(0, -1)},   {Qt::Key_Down, QPoint(0, 1)},
        {Qt::Key_Left, QPoint(-1, 0)}, {Qt::Key_Right, QPoint(1, 0)},
    };
    for (const auto tool : tools) {
        interaction.setCanvasTool(tool);
        for (const auto& [key, direction] : movements) {
            cursorMoves.clear();
            require(dispatchShortcut(shortcutWindow, key) &&
                        dispatchShortcut(shortcutWindow, key, Qt::NoModifier, true) &&
                        cursorMoves == QVector<QPoint>{direction, direction},
                    "every tool must route cursor shortcuts and auto-repeat in every direction");
            static_cast<void>(dispatchShortcutRelease(shortcutWindow, key));
            require(interaction.activeTool() == tool && interaction.editing(),
                    "cursor movement must preserve the current tool and interaction mode");

            inputAllowed = false;
            cursorMoves.clear();
            require(!dispatchShortcut(shortcutWindow, key) && cursorMoves.isEmpty(),
                    "text input must block cursor movement for every tool");
            inputAllowed = true;

            physicalCursorAvailable = false;
            require(!dispatchShortcut(shortcutWindow, key) && cursorMoves.isEmpty(),
                    "an unavailable physical cursor must not consume movement shortcuts");
            physicalCursorAvailable = true;
        }

        cursorMoves.clear();
        const auto suspension = shortcutManager.suspendInput();
        require(!dispatchShortcut(shortcutWindow, Qt::Key_W) && cursorMoves.isEmpty(),
                "modal input suspension must block cursor movement for every tool");
        shortcutManager.resumeInput(suspension);
    }

    for (const bool scrolling : {false, true}) {
        if (scrolling)
            interaction.enterScrollingCapture();
        else
            interaction.reset();
        cursorMoves.clear();
        for (const auto& [key, direction] : movements) {
            static_cast<void>(direction);
            require(!dispatchShortcut(shortcutWindow, key) && cursorMoves.isEmpty(),
                    "inactive and scrolling captures must not route cursor movement");
        }
    }
}

void pinWindowShortcutUsesConfiguredBindings() {
    const storage::ScreenshotShortcutSettings settings;
    const QString id = QStringLiteral("pin_window_to_screen");
    const auto original = settings.shortcuts(id);
    const auto restore = qScopeGuard(
        [&] { require(settings.setShortcuts(id, original), "restore window pin shortcut"); });
    require(original == snow_shot::shortcuts::ShortcutBindingList{QStringLiteral("Alt+W")},
            "window pin must default to Alt+W");
    ScreenshotCaptureState capture;
    capture.sessionState = ScreenshotSessionState::Editing;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 20, 80, 60));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    interaction.confirmSelection();
    bool inputAllowed = true;
    int activations = 0;
    ScreenshotOverlayInputActions actions;
    actions.mainToolbarVisible = [] { return true; };
    actions.localShortcutInputAllowed = [&] { return inputAllowed; };
    actions.activateScreenshotShortcut = [&](const QString& action) {
        require(action == id, "window pin shortcut must dispatch the window pin action");
        ++activations;
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    QWidget receiver;
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&receiver);
    ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                  actions);
    const auto trigger = [&](Qt::Key key) {
        const bool handled = dispatchShortcut(receiver, key, Qt::AltModifier);
        static_cast<void>(dispatchShortcutRelease(receiver, key, Qt::AltModifier));
        return handled;
    };
    require(trigger(Qt::Key_W) && activations == 1,
            "Alt+W must activate window pin exactly once for a confirmed selection");
    inputAllowed = false;
    require(!trigger(Qt::Key_W) && activations == 1,
            "text input must suppress the window pin shortcut");
    inputAllowed = true;
    const auto suspension = manager.suspendInput();
    require(!trigger(Qt::Key_W) && activations == 1,
            "modal input suspension must suppress the window pin shortcut");
    manager.resumeInput(suspension);
    require(settings.setShortcuts(id, {QStringLiteral("Alt+J"), QStringLiteral("Alt+K")}),
            "configure two window pin shortcuts");
    require(!trigger(Qt::Key_W) && trigger(Qt::Key_J) && trigger(Qt::Key_K) && activations == 3,
            "rebinding must immediately replace Alt+W with both configured shortcuts");
    require(settings.setShortcuts(id, {}) && !trigger(Qt::Key_W) && !trigger(Qt::Key_J) &&
                !trigger(Qt::Key_K) && activations == 3,
            "clearing window pin shortcuts must disable every configured binding");
}

void selectionStagesActivateEveryToolbarShortcut() {
    const storage::ScreenshotShortcutSettings screenshotSettings;
    const storage::DrawingShortcutSettings drawingSettings;
    const auto originalScreenshot = screenshotSettings.allShortcuts();
    const auto originalDrawing = drawingSettings.allShortcuts();
    auto screenshotBindings = originalScreenshot;
    auto drawingBindings = originalDrawing;
    for (auto& binding : screenshotBindings)
        binding.clear();
    for (auto& binding : drawingBindings)
        binding.clear();

    const QStringList screenshotCommands = {
        QStringLiteral("move_tool"),
        QStringLiteral("table_recognition"),
        QStringLiteral("qr_code_recognition"),
        QStringLiteral("video_recording"),
        QStringLiteral("text_recognition"),
        QStringLiteral("text_translation"),
        QStringLiteral("scrolling_screenshot"),
        QStringLiteral("quick_save"),
        QStringLiteral("save_as_file"),
        QStringLiteral("pin_to_screen"),
        QStringLiteral("pin_window_to_screen"),
        QStringLiteral("copy_to_clipboard"),
        QStringLiteral("undo"),
        QStringLiteral("redo"),
    };
    for (const bool drawing : {false, true}) {
        const auto commands = drawing ? originalDrawing.keys() : screenshotCommands;
        for (const auto& id : commands) {
            auto screenshot = screenshotBindings;
            auto draw = drawingBindings;
            (drawing ? draw : screenshot).insert(id, {QStringLiteral("Alt+J")});
            require(screenshotSettings.setAllShortcutsAtomic(screenshot) &&
                        drawingSettings.setAllShortcutsAtomic(draw),
                    "configure isolated toolbar shortcut");
            // Smart hover, smart press, manual idle, marquee, move, and resize.
            for (int stage = 0; stage < 6; ++stage) {
                ScreenshotCaptureState capture;
                capture.sessionState = ScreenshotSessionState::OverlayVisible;
                ScreenshotDisplaySession displays;
                ScreenshotGeometryMapper geometry;
                ScreenshotSelectionModel selection;
                selection.setSelectionRect(QRectF(10, 20, 80, 60));
                ScreenshotIntelligentSelectionModel intelligent;
                ScreenshotInteractionState interaction;
                interaction.enterOverlayVisible(stage < 2);
                if (stage == 1)
                    intelligent.beginPress(QPointF(30, 40), selection.normalizedSelection());
                if (stage >= 3)
                    require(interaction.enterSelectionDrag(
                                stage == 3   ? ScreenshotSelectionDragMode::Marquee
                                : stage == 4 ? ScreenshotSelectionDragMode::All
                                             : ScreenshotSelectionDragMode::Right),
                            "start selection drag fixture");
                const QRect bounds = selection.pixelSelection();
                bool available = false;
                bool inputAllowed = true;
                bool toolbarVisible = false;
                bool pendingQuickAction = true;
                bool rememberedTool = true;
                int activations = 0;
                int confirmations = 0;
                int preparations = 0;
                int automaticActions = 0;
                ScreenshotOverlayInputActions actions;
                actions.mainToolbarVisible = [&] { return toolbarVisible; };
                actions.localShortcutInputAllowed = [&] { return inputAllowed; };
                actions.canActivateScreenshotShortcut = [&](const QString& command) {
                    return !drawing && command == id && available;
                };
                actions.canActivateDrawingShortcut = [&](const QString& command) {
                    return drawing && command == id && available;
                };
                actions.prepareSelection = [&](ScreenshotSelectionIntent intent) {
                    require(intent == ScreenshotSelectionIntent::SupersedeWithCommand,
                            "tool commands explicitly supersede the launch action");
                    ++preparations;
                    pendingQuickAction = false;
                    rememberedTool = false;
                };
                actions.updateOverlayState = [&] {
                    require(activations == 1 &&
                                interaction.activeTool() == ScreenshotActiveTool::Shape,
                            "selection confirmation must not present an intermediate Move state");
                };
                actions.showToolbar = [&] {
                    require(activations == 1 &&
                                interaction.activeTool() == ScreenshotActiveTool::Shape,
                            "first toolbar presentation must already use the requested tool");
                    toolbarVisible = true;
                    if (rememberedTool)
                        ++automaticActions;
                };
                actions.selectionConfirmed = [&] {
                    ++confirmations;
                    if (pendingQuickAction)
                        ++automaticActions;
                };
                const auto activate = [&](const QString& command) {
                    require(command == id && !interaction.selecting() && !interaction.dragging() &&
                                capture.sessionState == ScreenshotSessionState::Editing &&
                                selection.pixelSelection() == bounds && !toolbarVisible,
                            "toolbar command must observe the committed selection");
                    ++activations;
                    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
                    return true;
                };
                actions.activateScreenshotShortcut = activate;
                actions.activateDrawingShortcut = activate;
                ScreenshotOverlayInputHandler handler(
                    {capture, interaction, selection, intelligent, geometry, displays, actions});
                QWidget receiver;
                snow_shot::presentation::WindowShortcutManager manager;
                manager.addScopeWindow(&receiver);
                ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction,
                                                              intelligent, actions);
                require(!dispatchShortcut(receiver, Qt::Key_J, Qt::AltModifier) &&
                            interaction.selecting() && interaction.dragging() == (stage >= 3) &&
                            preparations == 0 && !toolbarVisible,
                        "disabled commands must leave the selection gesture untouched");
                available = true;
                inputAllowed = false;
                require(!dispatchShortcut(receiver, Qt::Key_J, Qt::AltModifier) &&
                            preparations == 0,
                        "text input must suppress selection-stage toolbar shortcuts");
                inputAllowed = true;
                if (drawing && id == snow_shot::shortcuts::kCycleAnnotationToolOptions) {
                    require(!dispatchShortcut(receiver, Qt::Key_J, Qt::AltModifier) &&
                                preparations == 0,
                            "cycling options requires an active annotation tool");
                    continue;
                }
                require(dispatchShortcut(receiver, Qt::Key_J, Qt::AltModifier) &&
                            activations == 1 && preparations == 1 && confirmations == 1 &&
                            automaticActions == 0 && !intelligent.pressActive(),
                        "explicit toolbar shortcut must confirm and activate exactly once");
                static_cast<void>(dispatchShortcut(receiver, Qt::Key_J, Qt::AltModifier, true));
                static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_J, Qt::AltModifier));
                if (stage == 1 || stage >= 3)
                    require(handler.shouldHandleMouseEvent(nullptr, QPointF(300, 300), true),
                            "selection release must not leak to the newly activated canvas tool");
                handler.handleMouseMove(nullptr, QPointF(300, 300));
                handler.handleMouseRelease(nullptr, QPointF(300, 300));
                require(selection.pixelSelection() == bounds && activations == 1 &&
                            confirmations == 1 &&
                            interaction.activeTool() == ScreenshotActiveTool::Shape,
                        "later mouse and key events must not complete the selection again");
            }
        }
    }
    require(screenshotSettings.setAllShortcutsAtomic(originalScreenshot) &&
                drawingSettings.setAllShortcutsAtomic(originalDrawing),
            "restore toolbar shortcuts");
}

using GlobalAction = snow_shot::presentation::GlobalShortcutAction;
constexpr std::pair<GlobalAction, const char*> kGlobalScreenshotTools[] = {
    {GlobalAction::ScreenshotPinToScreen, "pin_to_screen"},
    {GlobalAction::ScreenshotOcr, "text_recognition"},
    {GlobalAction::ScreenshotTranslation, "text_translation"},
    {GlobalAction::ScreenshotScrolling, "scrolling_screenshot"},
    {GlobalAction::ScreenshotCopy, "copy_to_clipboard"},
    {GlobalAction::ScreenshotSave, "save_as_file"},
    {GlobalAction::ScreenshotQuickSave, "quick_save"},
    {GlobalAction::ScreenshotPinWindowToScreen, "pin_window_to_screen"},
    {GlobalAction::ScreenRecord, "video_recording"},
    {GlobalAction::ScreenRecordCopy, "video_recording"},
};

void globalScreenshotShortcutsUseCurrentSelection() {
    for (const auto& [globalAction, localAction] : kGlobalScreenshotTools) {
        // Confirmed editing, smart hover/press, manual idle, marquee, move, and resize.
        for (int stage = 0; stage < 7; ++stage) {
            ScreenshotCaptureState capture;
            capture.sessionId = 42;
            capture.sessionState = stage == 0 ? ScreenshotSessionState::Editing
                                              : ScreenshotSessionState::OverlayVisible;
            ScreenshotDisplaySession displays;
            ScreenshotGeometryMapper geometry;
            ScreenshotSelectionModel selection;
            selection.setSelectionRect(QRectF(10, 20, 80, 60));
            const QRect bounds = selection.pixelSelection();
            ScreenshotIntelligentSelectionModel intelligent;
            ScreenshotInteractionState interaction;
            interaction.enterOverlayVisible(stage == 1 || stage == 2);
            if (stage == 0)
                interaction.confirmSelection();
            if (stage == 2)
                intelligent.beginPress(QPointF(30, 40), selection.normalizedSelection());
            if (stage >= 4)
                require(interaction.enterSelectionDrag(
                            stage == 4   ? ScreenshotSelectionDragMode::Marquee
                            : stage == 5 ? ScreenshotSelectionDragMode::All
                                         : ScreenshotSelectionDragMode::Right),
                        "start global shortcut selection drag");
            bool toolbarVisible = stage == 0;
            bool pendingAction = stage != 0;
            int preparations = 0;
            int confirmations = 0;
            int activations = 0;
            ScreenshotOverlayInputActions actions;
            actions.mainToolbarVisible = [&] { return toolbarVisible; };
            actions.canActivateScreenshotShortcut = [&](const QString& id) {
                return id == QLatin1String(localAction);
            };
            actions.prepareSelection = [&](ScreenshotSelectionIntent intent) {
                require(intent == ScreenshotSelectionIntent::SupersedeWithCommand,
                        "local commands explicitly supersede the launch action");
                ++preparations;
                pendingAction = false;
            };
            actions.activateScreenshotShortcut = [&](const QString& id) {
                require(id == QLatin1String(localAction) &&
                            capture.sessionState == ScreenshotSessionState::Editing &&
                            capture.sessionId == 42 && !interaction.selecting() &&
                            !interaction.dragging() && selection.pixelSelection() == bounds &&
                            !pendingAction && confirmations == 0,
                        "global tool must use the committed current capture before presentation");
                ++activations;
                interaction.setCanvasTool(ScreenshotActiveTool::Shape);
                return true;
            };
            actions.updateOverlayState = [&] {
                require(activations == 1, "global tool must activate before overlay presentation");
            };
            actions.showToolbar = [&] {
                require(activations == 1, "global tool must activate before toolbar presentation");
                toolbarVisible = true;
            };
            actions.selectionConfirmed = [&] {
                require(!pendingAction, "global tool must supersede the pending capture action");
                ++confirmations;
            };
            ScreenshotOverlayInputHandler handler(
                {capture, interaction, selection, intelligent, geometry, displays, actions});
            snow_shot::presentation::WindowShortcutManager manager;
            ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction,
                                                          intelligent, actions);
            require(shortcuts.handleGlobalScreenshotShortcut(globalAction, true) &&
                        activations == 1 && preparations == (stage == 0 ? 0 : 1) &&
                        confirmations == (stage == 0 ? 0 : 1) && !intelligent.pressActive(),
                    "global screenshot tool must confirm and activate exactly once");
            if (stage == 2 || stage >= 4)
                require(handler.shouldHandleMouseEvent(nullptr, QPointF(300, 300), true),
                        "global shortcut must consume the pending selection release");
            handler.handleMouseMove(nullptr, QPointF(300, 300));
            handler.handleMouseRelease(nullptr, QPointF(300, 300));
            QCoreApplication::processEvents();
            require(capture.sessionId == 42 && selection.pixelSelection() == bounds &&
                        activations == 1 && confirmations == (stage == 0 ? 0 : 1) &&
                        interaction.activeTool() == ScreenshotActiveTool::Shape,
                    "later release must not restart capture or repeat the global tool");
        }
    }
}

void rejectedGlobalScreenshotShortcutsPreserveSession() {
    const storage::DrawingShortcutSettings drawingSettings;
    const auto originalShapeShortcut = drawingSettings.shape();
    const auto restore = qScopeGuard([&] {
        require(drawingSettings.setShape(originalShapeShortcut), "restore shape shortcut");
    });
    require(drawingSettings.setShape({QStringLiteral("Alt+J")}), "configure shape shortcut");
    enum class Rejection {
        EmptySelection,
        PolylineDraft,
        FreehandDraft,
        AddRegion,
        SubtractRegion,
        ExternalDrag,
        TextInput,
        UnavailableSelectionTool,
        PreparingStartup,
        Capturing,
        Releasing,
        Suspended,
        ModalSelection,
        ModalEditing,
        CornerRadiusDrag,
        ShadowDrag,
        Inactive,
        HiddenToolbar,
        UnavailableEditingTool,
    };
    for (const auto& [globalAction, localAction] : kGlobalScreenshotTools) {
        Q_UNUSED(localAction);
        for (const auto reason :
             {Rejection::EmptySelection, Rejection::PolylineDraft, Rejection::FreehandDraft,
              Rejection::AddRegion, Rejection::SubtractRegion, Rejection::ExternalDrag,
              Rejection::TextInput, Rejection::UnavailableSelectionTool,
              Rejection::PreparingStartup, Rejection::Capturing, Rejection::Releasing,
              Rejection::Suspended, Rejection::ModalSelection, Rejection::ModalEditing,
              Rejection::CornerRadiusDrag, Rejection::ShadowDrag, Rejection::Inactive,
              Rejection::HiddenToolbar, Rejection::UnavailableEditingTool}) {
            ScreenshotCaptureState capture;
            capture.sessionId = 42;
            capture.sessionState = ScreenshotSessionState::OverlayVisible;
            ScreenshotDisplaySession displays;
            ScreenshotGeometryMapper geometry;
            ScreenshotSelectionModel selection;
            selection.setSelectionRect(QRectF(10, 20, 80, 60));
            ScreenshotIntelligentSelectionModel intelligent;
            ScreenshotInteractionState interaction;
            interaction.enterOverlayVisible(true);
            const bool available = reason != Rejection::UnavailableSelectionTool &&
                                   reason != Rejection::UnavailableEditingTool;
            const bool modal =
                reason == Rejection::ModalSelection || reason == Rejection::ModalEditing;
            const bool effectDrag =
                reason == Rejection::CornerRadiusDrag || reason == Rejection::ShadowDrag;
            int rollbacks = 0;
            bool captureReady = true;
            switch (reason) {
            case Rejection::EmptySelection:
                selection.setSelectionRect({});
                break;
            case Rejection::PolylineDraft:
            case Rejection::FreehandDraft:
                selection.setRegionType(reason == Rejection::PolylineDraft
                                            ? ScreenshotRegionType::Polyline
                                            : ScreenshotRegionType::Freehand);
                selection.setDraftRegion(selection.selectionRegion());
                break;
            case Rejection::AddRegion:
            case Rejection::SubtractRegion:
                selection.beginRegionOperation(
                    reason == Rejection::AddRegion
                        ? ScreenshotSelectionModel::RegionOperation::Add
                        : ScreenshotSelectionModel::RegionOperation::Subtract);
                break;
            case Rejection::PreparingStartup:
                displays.startup = std::make_shared<ScreenshotStartupContext>();
                displays.startup->phase = ScreenshotStartupContext::Phase::Preparing;
                break;
            case Rejection::Capturing:
                capture.sessionState = ScreenshotSessionState::Capturing;
                capture.captureInProgress = true;
                captureReady = false;
                break;
            case Rejection::Releasing:
                capture.sessionState = ScreenshotSessionState::Releasing;
                captureReady = false;
                break;
            case Rejection::Suspended:
                captureReady = false;
                break;
            case Rejection::Inactive:
                interaction.reset();
                break;
            case Rejection::HiddenToolbar:
            case Rejection::UnavailableEditingTool:
            case Rejection::ModalEditing:
            case Rejection::CornerRadiusDrag:
            case Rejection::ShadowDrag:
                interaction.confirmSelection();
                capture.sessionState = ScreenshotSessionState::Editing;
                break;
            default:
                break;
            }
            if (effectDrag) {
                ScreenshotInteractionState::EffectGesture gesture;
                gesture.handle = reason == Rejection::CornerRadiusDrag
                                     ? ScreenshotSelectionEffectHandle::TopLeft
                                     : ScreenshotSelectionEffectHandle::Width;
                gesture.rollback = [&] { ++rollbacks; };
                require(interaction.beginEffectDrag(std::move(gesture)),
                        "start global shortcut effect drag");
            }
            int mutations = 0;
            int activations = 0;
            ScreenshotOverlayInputActions actions;
            actions.mainToolbarVisible = [&] {
                return reason == Rejection::UnavailableEditingTool ||
                       reason == Rejection::ModalEditing || effectDrag;
            };
            actions.localShortcutInputAllowed = [&] { return reason != Rejection::TextInput; };
            actions.canActivateScreenshotShortcut = [&](const QString&) { return available; };
            actions.activateScreenshotShortcut = [&](const QString&) {
                if (!available)
                    return false;
                ++mutations;
                ++activations;
                if (effectDrag)
                    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
                return true;
            };
            actions.activateDrawingShortcut = [&](const QString&) {
                ++mutations;
                interaction.setCanvasTool(ScreenshotActiveTool::Shape);
                return true;
            };
            actions.prepareSelection = [&](ScreenshotSelectionIntent intent) {
                require(intent == ScreenshotSelectionIntent::SupersedeWithCommand,
                        "drawing commands explicitly supersede the launch action");
                ++mutations;
            };
            actions.showToolbar = [&] { ++mutations; };
            actions.selectionConfirmed = [&] { ++mutations; };
            const auto region = selection.selectionRegion();
            const auto state = capture.sessionState;
            const auto mode = interaction.mode();
            ScreenshotOverlayInputHandler handler(
                {capture, interaction, selection, intelligent, geometry, displays, actions});
            if (reason == Rejection::ExternalDrag)
                handler.setExternalDragActive(true);
            QWidget receiver;
            snow_shot::presentation::WindowShortcutManager manager;
            manager.addScopeWindow(&receiver);
            ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction,
                                                          intelligent, actions);
            const auto firstSuspension = modal ? manager.suspendInput() : 0;
            const auto secondSuspension = modal ? manager.suspendInput() : 0;
            if (effectDrag) {
                require(!dispatchShortcut(receiver, Qt::Key_J, Qt::AltModifier) && mutations == 0 &&
                            handler.effectDragActive() && rollbacks == 0,
                        "drawing shortcuts must preserve an active effect drag");
                static_cast<void>(dispatchShortcutRelease(receiver, Qt::Key_J, Qt::AltModifier));
                for (const auto& undo : QKeySequence::keyBindings(QKeySequence::Undo)) {
                    require(
                        !dispatchShortcut(receiver, undo[0].key(), undo[0].keyboardModifiers()) &&
                            mutations == 0 && handler.effectDragActive() && rollbacks == 0,
                        "history shortcuts must preserve an active effect drag");
                    static_cast<void>(dispatchShortcutRelease(receiver, undo[0].key(),
                                                              undo[0].keyboardModifiers()));
                }
            }
            require(shortcuts.handleGlobalScreenshotShortcut(globalAction, captureReady),
                    "rejected global screenshot tool must be consumed without capture fallback");
            QCoreApplication::processEvents();
            require(mutations == 0 && activations == 0 && rollbacks == 0 &&
                        handler.effectDragActive() == effectDrag && capture.sessionId == 42 &&
                        capture.sessionState == state && interaction.mode() == mode &&
                        selection.selectionRegion() == region,
                    "rejected global screenshot tool must preserve the session and region");
            if (modal) {
                manager.resumeInput(firstSuspension);
                require(shortcuts.handleGlobalScreenshotShortcut(globalAction, true) &&
                            mutations == 0 && activations == 0 && capture.sessionState == state &&
                            interaction.mode() == mode,
                        "partial modal resume must keep global screenshot tools suspended");
                manager.resumeInput(secondSuspension);
                require(shortcuts.handleGlobalScreenshotShortcut(globalAction, true) &&
                            activations == 1 && capture.sessionId == 42,
                        "final modal resume must restore global screenshot tool activation");
            } else if (effectDrag) {
                require(handler.cancelEffectDrag() && rollbacks == 1 &&
                            !handler.effectDragActive() &&
                            shortcuts.handleGlobalScreenshotShortcut(globalAction, true) &&
                            activations == 1 && rollbacks == 1,
                        "finishing an effect gesture must restore global screenshot tools");
            }
        }
    }
}

void unrelatedGlobalShortcutsLeaveScreenshotToolsUntouched() {
    ScreenshotCaptureState capture;
    capture.sessionId = 42;
    capture.sessionState = ScreenshotSessionState::Editing;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 20, 80, 60));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    interaction.confirmSelection();
    int activations = 0;
    ScreenshotOverlayInputActions actions;
    actions.mainToolbarVisible = [] { return true; };
    actions.activateScreenshotShortcut = [&](const QString&) {
        ++activations;
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    snow_shot::presentation::WindowShortcutManager manager;
    ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                  actions);
    for (const auto action :
         {GlobalAction::Screenshot, GlobalAction::ScreenshotDelay,
          GlobalAction::ScreenshotFullScreen, GlobalAction::ScreenshotFocusedWindow,
          GlobalAction::ScreenshotRepeatLastCapture, GlobalAction::OpenScreenRecordingFolder,
          GlobalAction::OpenCaptureHistory, GlobalAction::OpenSettings,
          GlobalAction::PinClipboardContent, GlobalAction::TranslateSelectedText,
          GlobalAction::PinSelectedFiles, GlobalAction::RestoreLastClosedWindows,
          GlobalAction::ToggleGlobalShortcuts, GlobalAction::ToggleFocusedWindowRules,
          GlobalAction::OpenPinToScreenManagement, GlobalAction::GlobalCanvas,
          GlobalAction::SwitchWindowGroup})
        require(!shortcuts.handleGlobalScreenshotShortcut(action, true) && activations == 0 &&
                    capture.sessionId == 42 &&
                    capture.sessionState == ScreenshotSessionState::Editing &&
                    selection.pixelSelection() == QRect(10, 20, 80, 60),
                "unrelated global actions must keep their existing application dispatch");
}

void globalCompletionShortcutsDoNotReopenCapture() {
    for (const auto action : {GlobalAction::ScreenshotPinToScreen, GlobalAction::ScreenshotCopy,
                              GlobalAction::ScreenshotQuickSave, GlobalAction::ScreenRecord,
                              GlobalAction::ScreenRecordCopy}) {
        ScreenshotCaptureState capture;
        capture.sessionState = ScreenshotSessionState::OverlayVisible;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRectF(10, 20, 80, 60));
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.enterOverlayVisible(true);
        int activations = 0;
        int presentations = 0;
        ScreenshotOverlayInputActions actions;
        actions.canActivateScreenshotShortcut = [](const QString&) { return true; };
        actions.activateScreenshotShortcut = [&](const QString&) {
            ++activations;
            interaction.reset();
            capture.sessionState = ScreenshotSessionState::Releasing;
            return true;
        };
        actions.showToolbar = [&] { ++presentations; };
        actions.updateOverlayState = [&] { ++presentations; };
        actions.selectionConfirmed = [&] { ++presentations; };
        ScreenshotOverlayInputHandler handler(
            {capture, interaction, selection, intelligent, geometry, displays, actions});
        snow_shot::presentation::WindowShortcutManager manager;
        ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                      actions);
        require(shortcuts.handleGlobalScreenshotShortcut(action, true) && activations == 1 &&
                    presentations == 0 && interaction.inactive(),
                "completed global tool must not reopen its retired screenshot session");
    }
}

void toolbarSelectionPreparationRejectsIncompleteRegions() {
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    int preparations = 0;
    ScreenshotOverlayInputActions actions;
    actions.prepareSelection = [&](ScreenshotSelectionIntent intent) {
        require(intent == ScreenshotSelectionIntent::SupersedeWithCommand,
                "toolbar preparation explicitly supersedes the launch action");
        ++preparations;
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    QWidget receiver;
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&receiver);
    ScreenshotOverlayShortcutController controller(manager, handler, interaction, intelligent,
                                                   actions);
    const auto rejected = [&] {
        require(!handler.canPrepareSelectionForToolbarShortcut() &&
                    !handler.activateToolbarShortcutForSelection([] { return true; }) &&
                    !dispatchShortcut(receiver, Qt::Key_Return) &&
                    !dispatchShortcut(receiver, Qt::Key_C, Qt::ControlModifier) &&
                    preparations == 0 && interaction.selecting(),
                "incomplete or externally owned selection must reject toolbar preparation");
    };
    rejected();
    selection.setSelectionRect(QRectF(10, 20, 80, 60));
    handler.setExternalDragActive(true);
    rejected();
    handler.setExternalDragActive(false);
    for (const auto type : {ScreenshotRegionType::Polyline, ScreenshotRegionType::Freehand}) {
        selection.setSelectionRect(QRectF(10, 20, 80, 60));
        selection.setRegionType(type);
        selection.setDraftRegion(selection.selectionRegion());
        rejected();
        selection.clearDraftRegion();
    }
    for (const auto operation : {ScreenshotSelectionModel::RegionOperation::Add,
                                 ScreenshotSelectionModel::RegionOperation::Subtract}) {
        selection.setSelectionRect(QRectF(10, 20, 80, 60));
        selection.beginRegionOperation(operation);
        rejected();
        selection.cancelRegionOperation();
    }
    require(handler.activateToolbarShortcutForSelection([] { return true; }) && preparations == 1,
            "a completed region must allow toolbar preparation");
}

void explicitToolbarCommandFinishesCanvasResize() {
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRectF(10, 20, 80, 60));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.setCanvasTool(ScreenshotActiveTool::Text);
    int restoredTools = 0;
    int confirmations = 0;
    ScreenshotOverlayInputActions actions;
    actions.activateTool = [&](ScreenshotActiveTool tool, ScreenshotToolActivationReason reason) {
        require(reason == ScreenshotToolActivationReason::SelectionResize,
                "selection resize must retain its activation reason through shortcut cleanup");
        if (tool == ScreenshotActiveTool::Move)
            interaction.setMoveTool(true, false);
        else {
            ++restoredTools;
            interaction.setCanvasTool(tool);
        }
        return true;
    };
    actions.selectionConfirmed = [&] { ++confirmations; };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    require(handler.beginSelectionResizeAtCanvasPosition(QPointF(90, 50)),
            "begin a real canvas selection resize");
    handler.updateSelectionResizeAtCanvasPosition(QPointF(120, 50));
    const QRect committed = selection.pixelSelection();
    const auto activateShape = [&] {
        interaction.setCanvasTool(ScreenshotActiveTool::Shape);
        return true;
    };
    require(committed.width() > 80 && handler.activateToolbarShortcutForSelection(activateShape),
            "explicit toolbar command must commit the current resized bounds");
    handler.updateSelectionResizeAtCanvasPosition(QPointF(140, 50));
    handler.finishSelectionResizeAtCanvasPosition(QPointF(140, 50));
    handler.handleMouseRelease(nullptr, QPointF(140, 50));
    handler.resetTransientShortcuts();
    require(restoredTools == 0 && confirmations == 1 && selection.pixelSelection() == committed &&
                interaction.activeTool() == ScreenshotActiveTool::Shape,
            "resized tool must not return after explicit tool activation");

    interaction.enterScrollingCapture();
    require(
        !handler.beginSelectionResizeAtCanvasPosition(QPointF(committed.right(), 50)) &&
            !handler.activateToolbarShortcutForSelection(activateShape) && confirmations == 1 &&
            interaction.scrollingCapture(),
        "scrolling must not start a resize transaction or dispatch through resize confirmation");
}

void selectionToolbarCommandsDoNotReopenRetiredCaptures() {
    for (int completion = 0; completion < 3; ++completion) {
        ScreenshotCaptureState capture;
        ScreenshotDisplaySession displays;
        ScreenshotGeometryMapper geometry;
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRectF(10, 20, 80, 60));
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.enterOverlayVisible(true);
        int presentations = 0;
        int confirmations = 0;
        ScreenshotOverlayInputActions actions;
        actions.showToolbar = [&] { ++presentations; };
        actions.updateOverlayState = [&] { ++presentations; };
        actions.selectionConfirmed = [&] { ++confirmations; };
        ScreenshotOverlayInputHandler handler(
            {capture, interaction, selection, intelligent, geometry, displays, actions});
        require(handler.activateToolbarShortcutForSelection([&] {
            require(!interaction.selecting() && presentations == 0,
                    "completion commands must run before selection presentation");
            if (completion == 0)
                interaction.reset();
            else if (completion == 1)
                ++capture.sessionId;
            else
                capture.presentationSuppressed = true;
            return true;
        }) && presentations == 0 &&
                    confirmations == 0,
                "a completed command must not reopen or notify a retired or hidden capture");
    }
}

void pendingSelectionCommandsDoNotPresentRetiredCaptures() {
    enum class Confirmation { Direct, Drag, PreviousSelection, CurrentScreen, Silent };
    for (const auto confirmation :
         {Confirmation::Direct, Confirmation::Drag, Confirmation::PreviousSelection,
          Confirmation::CurrentScreen, Confirmation::Silent}) {
        for (int completion = 0; completion < 3; ++completion) {
            ScreenshotCaptureState capture;
            capture.sessionState = ScreenshotSessionState::OverlayVisible;
            capture.presentationSuppressed = confirmation == Confirmation::Silent;
            ScreenshotDisplaySession displays;
            displays.appendDisplay(display(QStringLiteral("confirmation"),
                                           QStringLiteral("confirmation"), QRect(0, 0, 400, 300),
                                           solidImage(QSize(400, 300), Qt::white)));
            ScreenshotGeometryMapper geometry;
            geometry.rebuild(displays);
            ScreenshotSelectionModel selection;
            selection.setSelectionRect(QRectF(10, 20, 80, 60));
            ScreenshotIntelligentSelectionModel intelligent;
            ScreenshotInteractionState interaction;
            interaction.enterOverlayVisible(false);
            int commands = 0;
            int presentations = 0;
            ScreenshotOverlayInputActions actions;
            actions.currentLogicalCursorPosition = [] { return QPoint(100, 100); };
            actions.prepareSelection = [](ScreenshotSelectionIntent intent) {
                require(intent == ScreenshotSelectionIntent::PreserveLaunchAction,
                        "region confirmation must preserve the pending capture action");
            };
            actions.showToolbar = [&] { ++presentations; };
            actions.showSelectionToolbar = [&] { ++presentations; };
            actions.updateOverlayState = [&] { ++presentations; };
            actions.updateColorPickerForOverlay = [&](auto*, const auto&) { ++presentations; };
            actions.selectionConfirmed = [&] {
                require(!interaction.selecting() && !interaction.dragging() &&
                            capture.sessionState == ScreenshotSessionState::Editing &&
                            selection.hasPixelSelection() && presentations == 0,
                        "pending capture commands must receive committed geometry before UI");
                ++commands;
                if (completion == 0)
                    interaction.reset();
                else if (completion == 1)
                    ++capture.sessionId;
                else
                    capture.presentationSuppressed = true;
            };
            ScreenshotOverlayInputHandler handler(
                {capture, interaction, selection, intelligent, geometry, displays, actions});
            if (confirmation == Confirmation::Drag) {
                handler.handleMousePress(nullptr, QPointF(10, 20));
                handler.handleMouseMove(nullptr, QPointF(90, 80));
                presentations = 0;
                handler.handleMouseRelease(nullptr, QPointF(90, 80));
            } else if (confirmation == Confirmation::PreviousSelection) {
                ScreenshotSelectionParams params;
                params.selection = QRect(10, 20, 80, 60);
                require(handler.restorePreviousSelection(params),
                        "previous selection should confirm through the shared command path");
            } else if (confirmation == Confirmation::CurrentScreen) {
                QWidget receiver;
                snow_shot::presentation::WindowShortcutManager manager;
                manager.addScopeWindow(&receiver);
                ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction,
                                                              intelligent, actions);
                require(dispatchShortcut(receiver, Qt::Key_A, Qt::ControlModifier) &&
                            selection.pixelSelection() == QRect(0, 0, 400, 300),
                        "Ctrl+A must commit the full display before dispatching a pending action");
                static_cast<void>(
                    dispatchShortcutRelease(receiver, Qt::Key_A, Qt::ControlModifier));
            } else {
                handler.confirmSelection();
            }
            require(commands == 1 && presentations == 0,
                    "retired, replaced, and silent captures must not show editing UI");
        }
    }
}

void canvasColorSamplingConsumesOneCanvasClick() {
    ScreenshotCaptureState captureState;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);

    int sampleCount = 0;
    int cancelCount = 0;
    int previewCount = 0;
    ScreenshotOverlayInputActions actions;
    actions.sampleCanvasColor = [&sampleCount](ScreenshotOverlayWindow*, const QPointF&) {
        ++sampleCount;
        return true;
    };
    actions.cancelCanvasColorSampling = [&cancelCount]() { ++cancelCount; };
    actions.previewCanvasColor = [&previewCount](ScreenshotOverlayWindow*, const QPointF&) {
        ++previewCount;
    };
    ScreenshotOverlayInputHandler handler({
        captureState,
        interaction,
        selection,
        intelligent,
        geometry,
        displays,
        actions,
    });

    handler.armCanvasColorSampling();
    require(handler.shouldHandleMouseEvent(nullptr, QPointF(12, 16), false),
            "an armed canvas sampler must handle the next canvas click");
    handler.handleMouseMove(nullptr, QPointF(12, 16));
    require(previewCount == 1, "an armed canvas sampler must preview the color under the cursor");
    handler.handleMousePress(nullptr, QPointF(12, 16));
    require(sampleCount == 1 && !interaction.dragging(),
            "canvas sampling must consume its click before selection or drawing begins");

    handler.handleMousePress(nullptr, QPointF(12, 16));
    require(interaction.dragging() && previewCount == 1,
            "normal canvas input must resume after the one-shot sampler completes");
    handler.resetTransientShortcuts();

    handler.armCanvasColorSampling();
    require((handler.handleRightClick(nullptr, QPointF(12, 16)) ==
             ScreenshotOverlayRightClickResult::Handled) &&
                sampleCount == 1 && cancelCount == 1,
            "right-click must cancel an armed canvas sampler without sampling");
    handler.armCanvasColorSampling();
    handler.resetTransientShortcuts();
    require(cancelCount == 2, "capture resets must cancel an armed canvas sampler");
}
} // namespace

void startupInputWaitsForRevealAndIgnoresSyntheticEvents() {
    ScreenshotCaptureState state;
    auto startup = std::make_shared<ScreenshotStartupContext>();
    startup->phase = ScreenshotStartupContext::Phase::Preparing;
    ScreenshotDisplaySession displays;
    displays.startup = startup;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    ScreenshotOverlayInputHandler handler(
        {state, interaction, selection, intelligent, geometry, displays, {}});
    require(!handler.acceptInput() && !handler.acceptInput(false),
            "startup must reject input before reveal");
    startup->phase = ScreenshotStartupContext::Phase::Revealed;
    require(startup->suppressesInput() && startup->anchored(),
            "reading the gate must not release the invocation anchor");
    require(!handler.acceptInput(false) && startup->anchored(),
            "synthetic focus/show input must preserve the invocation anchor");
    require(handler.acceptInput() && !startup->anchored(),
            "the first real input must resume live tracking");
    startup->phase = ScreenshotStartupContext::Phase::Preparing;
    startup->anchorCursor = false;
    require(handler.acceptInput(), "external drags must continue receiving input before reveal");
}

namespace {
class InputSelector final : public ScreenshotSelectorServicePort {
  public:
    void resetHitTestState() override {}
    bool available = true;
    int requests = 0;
    int discarded = 0;
    QPoint lastPoint;
    bool ready() const override {
        return available;
    }
    bool refreshInFlight() const override {
        return false;
    }
    bool startRefresh(const QVector<std::uintptr_t>&) override {
        return true;
    }
    bool requestHitTest(const QPoint& point, ScreenshotSelectorHitTestMode) override {
        ++requests;
        lastPoint = point;
        return true;
    }
    void discardInitialResult() override {
        ++discarded;
    }
};

class NoOverlayExclusions final : public ScreenshotOverlayExclusionPort {
  public:
    QVector<std::uintptr_t> excludedHwnds(const ScreenshotDisplaySession&) const override {
        return {};
    }
};
} // namespace

void smartPressSurvivesLateSelectorCallbacks() {
    InputSelector selector;
    NoOverlayExclusions exclusions;
    ScreenshotCaptureState capture;
    capture.sessionId = 1;
    capture.sessionState = ScreenshotSessionState::OverlayVisible;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("screen"), QStringLiteral("screen"),
                                   QRect(0, 0, 300, 300), solidImage(QSize(300, 300), Qt::white)));
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::Window);
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(true);
    ScreenshotSelectorWorkflow workflow({capture,
                                         selector,
                                         exclusions,
                                         displays,
                                         geometry,
                                         interaction,
                                         selection,
                                         intelligent,
                                         {}});
    ScreenshotOverlayInputActions actions;
    actions.requestUiSelectorHitTestOnDisplay = [&](const QPoint& point, quint32 id) {
        require(workflow.requestHitTest(point, id), "only a ready selector should be queried");
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    const QPoint origin(20, 30);
    const QRect target(10, 10, 100, 100);
    require(workflow.updateSelectionAt(origin), "initial smart query must be admitted");
    handler.handleMousePress(nullptr, origin);
    workflow.handleInitialResult(true, {QRectF(target)});
    require(intelligent.pressActive() && !selection.hasPixelSelection() && selector.discarded == 1,
            "a late result must leave the press frozen and release its duplicate target");
    handler.handleMouseRelease(nullptr, origin);
    require(selector.requests == 2 && selector.lastPoint == origin && !intelligent.pressActive() &&
                !selection.hasPixelSelection(),
            "an empty click must retry the original position without confirming unseen pixels");
    workflow.handleInitialResult(true, {QRectF(target)});
    handler.handleMousePress(nullptr, origin);
    handler.handleMouseRelease(nullptr, origin);
    require(interaction.movingSelection() && selection.pixelSelection() == target,
            "the next stationary click must confirm the recovered preview");

    for (bool drag : {false, true}) {
        workflow.clearSelection();
        interaction.enterOverlayVisible(true);
        capture.sessionState = ScreenshotSessionState::OverlayVisible;
        selector.available = false;
        handler.handleMousePress(nullptr, origin);
        workflow.handleRefreshFinished(false);
        require(interaction.manualSelecting() && handler.selectionPointerActive(),
                "falling back to manual selection must preserve the pending press");
        const QPoint end = drag ? QPoint(120, 170) : origin;
        if (drag) {
            handler.handleMouseMove(nullptr, end);
            require(interaction.dragging() && selection.pixelSelection() == QRect(origin, end),
                    "a delayed manual drag must use the original press as its anchor");
        }
        handler.handleMouseRelease(nullptr, end);
        require(!handler.selectionPointerActive() && interaction.movingSelection() == drag &&
                    selection.pixelSelection() == (drag ? QRect(origin, end) : QRect()) &&
                    selector.requests == 2,
                "manual fallback must finish a drag or clear an empty press without retrying");
    }
}

void rectangularRegionOperationsUseSmartSelection() {
    InputSelector selector;
    NoOverlayExclusions exclusions;
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("smart-regions"), QStringLiteral("smart-regions"),
                                   QRect(0, 0, 300, 300), solidImage(QSize(300, 300), Qt::white)));
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
    ScreenshotInteractionState interaction;
    ScreenshotSelectorWorkflow workflow({capture,
                                         selector,
                                         exclusions,
                                         displays,
                                         geometry,
                                         interaction,
                                         selection,
                                         intelligent,
                                         {}});
    ScreenshotOverlayInputActions actions;
    actions.returnToIntelligentSelection = [&](const QPoint& point) {
        return workflow.returnToSelection(point);
    };
    actions.requestUiSelectorHitTest = [&](const QPoint& point) {
        static_cast<void>(workflow.requestHitTest(point));
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    const QRect original(10, 10, 80, 60);
    const QRect target(30, 30, 100, 100);
    for (bool subtract : {false, true}) {
        selection.setSelectionRegion(QRegion(original));
        interaction.confirmSelection();
        const int requests = selector.requests;
        handler.beginRegionOperation(subtract);
        require(selector.requests > requests && interaction.intelligentSelecting() &&
                    selection.regionOperationActive() &&
                    selection.confirmedRegion() == QRegion(original),
                "rectangle operations must enter smart selection and preserve the base region");
        workflow.applyHitPath({});
        require(selection.regionOperationActive() &&
                    selection.confirmedRegion() == QRegion(original),
                "an empty hit path must preserve the pending operation");
        workflow.applyHitPath({QRectF(target)});
        const QRegion expected =
            subtract ? QRegion(original).subtracted(target) : QRegion(original).united(target);
        require(selection.selectionRegion() == expected,
                "smart hover must preview the boolean region operation");
        handler.handleMousePress(nullptr, QPointF(40, 40));
        handler.handleMouseRelease(nullptr, QPointF(40, 40));
        require(!selection.regionOperationActive() && selection.selectionRegion() == expected &&
                    interaction.movingSelection(),
                "smart click must commit the boolean region operation");
    }
    handler.handleMousePress(nullptr, QPointF(250, 250));
    require(interaction.intelligentSelecting() && !selection.hasPixelSelection(),
            "resetting a rectangle selection must resume smart selection");
    for (const auto type : {ScreenshotRegionType::Polyline, ScreenshotRegionType::Curve,
                            ScreenshotRegionType::Freehand}) {
        handler.setRegionType(type);
        const int requests = selector.requests;
        require(interaction.manualSelecting(), "custom regions must remain in manual selection");
        workflow.handleInitialResult(true, {QRectF(target)});
        workflow.handleRefinement({QRectF(target)}, 0, true);
        require(!workflow.requestHitTest(QPoint(40, 40)) && selector.requests == requests &&
                    !selection.hasPixelSelection(),
                "custom regions must neither query nor apply smart selection");
    }
    selection.setSelectionRegion(QRegion(original));
    interaction.confirmSelection();
    handler.beginRegionOperation(false);
    handler.setRegionType(ScreenshotRegionType::Rectangle);
    require(interaction.intelligentSelecting() && selection.regionOperationActive() &&
                selection.confirmedRegion() == QRegion(original),
            "switching a pending operation to rectangle must resume smart selection");
    workflow.applyHitPath({QRectF(target)});
    handler.handleMousePress(nullptr, QPointF(40, 40));
    handler.handleMouseMove(nullptr, QPointF(180, 180));
    require(interaction.dragging() && selection.confirmedRegion() == QRegion(original),
            "smart operation must still allow a manual marquee drag");
    require(handler.cancelRegionOperation() && selection.selectionRegion() == QRegion(original),
            "cancelling smart operation must restore the base region");
    selector.available = false;
    handler.beginRegionOperation(true);
    require(interaction.manualSelecting() && selection.regionOperationActive(),
            "unavailable selector must preserve the operation in manual mode");
    selector.available = true;
    workflow.handleRefreshFinished(true);
    require(interaction.intelligentSelecting() && selection.regionOperationActive(),
            "selector refresh must resume smart selection for the pending operation");
    workflow.applyHitPath({QRectF(0, 0, 300, 300)});
    handler.handleMousePress(nullptr, QPointF(40, 40));
    handler.handleMouseRelease(nullptr, QPointF(40, 40));
    require(interaction.manualSelecting() && !selection.hasPixelSelection() &&
                !selection.regionOperationActive() && selection.multiRegionEditing(),
            "subtracting the entire selection retains the empty multi-region context");
    selection.setSelectionRegion(QRegion(original));
    interaction.confirmSelection();
    require(handler.handleRightClick(nullptr, QPointF(40, 40)) ==
                    ScreenshotOverlayRightClickResult::Handled &&
                interaction.intelligentSelecting() && !selection.hasPixelSelection(),
            "right-click reset must resume rectangle smart selection");
    setScreenshotRegionPreference(ScreenshotRegionType::Rectangle);
}

void regionOperationsUseMarqueeAndRestoreOnCancel() {
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("regions"), QStringLiteral("regions"),
                                   QRect(0, 0, 300, 300), solidImage(QSize(300, 300), Qt::white)));
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotSelectionModel selection;
    selection.setSelectionRect(QRect(10, 10, 80, 60));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();
    ScreenshotOverlayInputActions actions;
    int shown = 0, cancelled = 0;
    actions.showToolbar = [&] { ++shown; };
    actions.cancelCaptureViaShortcut = [&] {
        ++cancelled;
        return true;
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    const auto original = selection.selectionRegion();
    handler.beginRegionOperation(false);
    require(interaction.manualSelecting() && !interaction.selectionHandlesVisible(),
            "add entry must force manual selection without handles");
    handler.handleMousePress(nullptr, QPointF(20, 20));
    require(interaction.dragMode() == ScreenshotSelectionDragMode::Marquee,
            "press inside confirmed content must start a new marquee");
    handler.handleMouseMove(nullptr, QPointF(160, 70));
    require(selection.confirmedRegion() == original, "drag must preserve committed region");
    const auto preview = selection.selectionRegion();
    handler.handleMouseRelease(nullptr, QPointF(160, 70));
    require(selection.selectionRegion() == preview && !selection.rectangular() && shown == 1,
            "release must commit preview and return to editing");
    require(handler.selectionResizeDragModeAtCanvasPosition(QPointF(10, 10)) ==
                ScreenshotSelectionDragMode::None,
            "complex shape has no resize hit target");
    handler.beginRegionOperation(true);
    handler.handleMousePress(nullptr, QPointF(30, 30));
    handler.handleMouseMove(nullptr, QPointF(50, 50));
    require(!selection.selectionRegion().contains(QPoint(40, 40)),
            "subtraction must preview its hole");
    require(handler.handleRightClick(nullptr, QPointF(40, 40)) ==
                    ScreenshotOverlayRightClickResult::Handled &&
                selection.selectionRegion() == preview,
            "right click must cancel pending subtraction");
    QWidget window;
    window.show();
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                  actions);
    handler.beginRegionOperation(false);
    require(dispatchShortcut(window, Qt::Key_Escape) &&
                dispatchShortcutRelease(window, Qt::Key_Escape),
            "Escape must handle a pending region operation");
    require(!selection.regionOperationActive() && selection.selectionRegion() == preview &&
                cancelled == 0,
            "Escape must restore confirmed geometry without cancelling capture");
    handler.beginRegionOperation(true);
    handler.handleMousePress(nullptr, QPointF(0, 0));
    handler.handleMouseMove(nullptr, QPointF(250, 250));
    handler.handleMouseRelease(nullptr, QPointF(250, 250));
    require(!selection.hasPixelSelection() && interaction.manualSelecting() &&
                !selection.regionOperationActive(),
            "empty result must enter ordinary manual selection");
    handler.handleMousePress(nullptr, QPointF(100, 100));
    handler.handleMouseRelease(nullptr, QPointF(150, 150));
    require(selection.rectangular() && interaction.movingSelection(),
            "manual recovery after total subtraction");
}

void individualRegionSnapInput() {
    for (qreal displayScale : {1.0, 1.5, 2.0}) {
        ScreenshotCaptureState capture;
        ScreenshotDisplaySession displays;
        auto screen = display(QStringLiteral("snap"), QStringLiteral("snap"),
                              QRect(-100, -100, 500, 500), {});
        screen.geometryResolved = true;
        screen.logicalToPhysicalScale = displayScale;
        displays.appendDisplay(screen);
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        ScreenshotSelectionModel selection;
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.confirmSelection();
        int presentations = 0;
        ScreenshotOverlayInputActions actions;
        actions.requestSelectionDragPresentation = [&] { ++presentations; };
        actions.updateOverlayState = [&] { ++presentations; };
        ScreenshotOverlayInputHandler handler(
            {capture, interaction, selection, intelligent, geometry, displays, actions});
        ScreenshotOverlayEventAdapter adapter;
        adapter.setEventTargets(handler, [] {});
        const auto seed = [&] {
            selection.setSelectionRect(QRect(20, 30, 40, 40));
            selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
            selection.setSelectionRect(QRect(180, 130, 40, 40));
            selection.commitRegionOperation();
        };
        seed();
        const auto moving = selection.regionAt({190, 140});
        adapter.handleOverlayMousePress(nullptr, {190, 140});
        adapter.handleOverlayMouseMove(nullptr, {34, 122});
        require(selection.highlightedRegion()->boundingRect().x() == 24,
                "ordinary pointer movement remains unsnapped");
        adapter.updateOverlayModifiers(Qt::ControlModifier, true);
        require(selection.highlightedRegion()->boundingRect().x() == 20 &&
                    !selection.moveSnapGuides().isEmpty(),
                "Ctrl press snaps the last pointer sample without another mouse move");
        adapter.updateOverlayModifiers(Qt::NoModifier, true);
        require(selection.highlightedRegion()->boundingRect().x() == 24 &&
                    selection.moveSnapGuides().isEmpty(),
                "Ctrl release restores raw movement without accumulated offsets");
        adapter.updateOverlayModifiers(Qt::ControlModifier, true);
        const auto beforeGroup = selection.selectionRegion();
        require(handler.activateMoveEntireSelectionShortcut() &&
                    selection.moveSnapGuides().isEmpty(),
                "Space suspends snapping");
        adapter.handleOverlayMouseMove(nullptr, {39, 127});
        require(selection.selectionRegion() == beforeGroup.translated(5, 5),
                "Ctrl does not snap whole-selection movement");
        require(handler.releaseMoveEntireSelectionShortcut(), "resume individual region");
        adapter.handleOverlayMouseMove(nullptr, {43, 127});
        require(selection.highlightedRegion()->boundingRect().x() == 25 &&
                    selection.regionAt({35, 130}) == moving,
                "resuming individual movement snaps against the translated target");
        adapter.clearOverlaySnapping();
        require(selection.moveSnapGuides().isEmpty(), "focus loss clears guides");
        adapter.handleOverlayMouseRelease(nullptr, {43, 127});
        require(selection.moveSnapGuides().isEmpty(), "release retires guide state");

        seed();
        adapter.updateOverlayModifiers(Qt::ControlModifier, false);
        adapter.handleOverlayMousePress(nullptr, {190, 140});
        // Mouse release has its own endpoint even if no move event was delivered.
        adapter.handleOverlayMouseRelease(nullptr, {34, 122});
        require(selection.regionAt({30, 120}).has_value() &&
                    selection.selectionRegion().contains({20, 112}) &&
                    selection.moveSnapGuides().isEmpty(),
                "Ctrl held before press also snaps the final release endpoint");

        seed();
        adapter.handleOverlayMousePress(nullptr, {190, 140});
        adapter.handleOverlayMouseMove(nullptr, {30, 122});
        const auto aligned = selection.selectionRegion();
        const int beforeGuides = presentations;
        adapter.updateOverlayModifiers(Qt::NoModifier, true);
        require(selection.selectionRegion() == aligned && selection.moveSnapGuides().isEmpty() &&
                    presentations > beforeGuides,
                "guide-only changes request presentation even when pixels stay aligned");
        adapter.updateOverlayModifiers(Qt::ControlModifier, true);
        handler.resetTransientShortcuts();
        require(selection.moveSnapGuides().isEmpty(), "session reset clears guides");
    }
}

void independentRegionInputAndShortcuts() {
    using RegionOperation = ScreenshotSelectionModel::RegionOperation;
    const auto add = QStringLiteral("add_screenshot_region");
    const auto subtract = QStringLiteral("subtract_screenshot_region");
    const storage::ScreenshotShortcutSettings settings;
    const auto original = settings.allShortcuts();
    const auto restore = qScopeGuard([&] {
        require(settings.setAllShortcutsAtomic(original), "restore multi-region shortcuts");
    });
    auto configured = original;
    configured.insert(QStringLiteral("duplicate_latest_region"), {QStringLiteral("R")});
    configured.insert(QStringLiteral("move_entire_selection"), {QStringLiteral("Space")});
    require(settings.setAllShortcutsAtomic(configured), "shared contextual R defaults are valid");
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    auto screen =
        display(QStringLiteral("regions"), QStringLiteral("regions"), QRect(0, 0, 300, 300), {});
    screen.geometryResolved = true;
    screen.logicalToPhysicalScale = 1.0;
    displays.appendDisplay(screen);
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();
    int historyCalls = 0, confirmations = 0;
    bool localInputAllowed = true;
    bool recaptureBusy = false;
    QPoint cursor(150, 150);
    ScreenshotOverlayInputActions actions;
    actions.currentLogicalCursorPosition = [&] { return cursor; };
    actions.localShortcutInputAllowed = [&] { return localInputAllowed; };
    actions.regionOperationAvailable = [&] { return !recaptureBusy; };
    actions.mainToolbarVisible = [] { return false; };
    actions.selectPreviousSelection = actions.selectNextPreviousSelection = [&] {
        ++historyCalls;
        return true;
    };
    actions.selectionConfirmed = [&] { ++confirmations; };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    QWidget window;
    window.show();
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&window);
    ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                  actions);
    const auto press = [&](Qt::Key key) {
        const bool handled = dispatchShortcut(window, key);
        static_cast<void>(dispatchShortcutRelease(window, key));
        return handled;
    };
    selection.setSelectionRect(QRect(10, 10, 40, 40));
    require(!press(Qt::Key_F6) && !press(Qt::Key_F7) && !handler.regionOperationActive(),
            "region operations must have no default shortcuts");
    require(settings.setShortcuts(add, {QStringLiteral("F6")}) &&
                settings.setShortcuts(subtract, {QStringLiteral("F7")}),
            "configure region operations after constructing the shortcut controller");
    interaction.beginCapture();
    require(!press(Qt::Key_F6), "region shortcuts require a confirmed selection");
    interaction.confirmSelection();
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(!press(Qt::Key_F7), "region shortcuts are unavailable with a drawing tool");
    interaction.enterScrollingCapture();
    require(!press(Qt::Key_F6), "scrolling capture owns the selection");
    interaction.confirmSelection();
    localInputAllowed = false;
    require(!press(Qt::Key_F6), "region shortcuts must respect text input");
    localInputAllowed = true;
    recaptureBusy = true;
    require(!press(Qt::Key_F7), "region shortcuts must wait for recapture to finish");
    recaptureBusy = false;
    handler.armCanvasColorSampling();
    require(!press(Qt::Key_F6), "region shortcuts must respect active canvas color sampling");
    handler.cancelCanvasColorSampling();
    const auto suspension = manager.suspendInput();
    require(!press(Qt::Key_F7), "a modal input suspension blocks region shortcuts");
    manager.resumeInput(suspension);
    require(!dispatchShortcut(window, Qt::Key_F6, Qt::NoModifier, true),
            "repeated keypresses must not start a region operation");
    require(!dispatchShortcut(window, Qt::Key_Space, Qt::ControlModifier),
            "single-region Space retains its existing modifier eligibility");
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_Space, Qt::ControlModifier));
    require(press(Qt::Key_F6) && selection.regionOperation() == RegionOperation::Add,
            "the configured add shortcut must enter add mode with the toolbar hidden");
    require(!press(Qt::Key_F7) && selection.regionOperation() == RegionOperation::Add,
            "the opposite shortcut must not interrupt an active region operation");
    handler.handleMousePress(nullptr, {80, 10});
    handler.handleMouseMove(nullptr, {119, 49});
    handler.handleMouseRelease(nullptr, {119, 49});
    require(selection.createdRegionCount() == 2 && interaction.movingSelection(),
            "confirming add preserves the multi-region session");
    const auto addedSelection = selection;
    const auto addedRegion = selection.selectionRegion();
    require(press(Qt::Key_F7) && selection.regionOperation() == RegionOperation::Subtract &&
                selection.confirmedRegion() == addedRegion,
            "the subtract shortcut must enter subtract mode and preserve the base region");
    require(dispatchShortcut(window, Qt::Key_Escape) &&
                dispatchShortcutRelease(window, Qt::Key_Escape) &&
                !handler.regionOperationActive() && selection.selectionRegion() == addedRegion,
            "Esc must cancel subtraction and restore the selection");
    require(settings.setShortcuts(subtract, {QStringLiteral("F8")}) && !press(Qt::Key_F7) &&
                press(Qt::Key_F8) && selection.regionOperation() == RegionOperation::Subtract,
            "the remapped shortcut must replace the previous binding immediately");
    handler.handleMousePress(nullptr, {15, 15});
    handler.handleMouseMove(nullptr, {29, 29});
    handler.handleMouseRelease(nullptr, {29, 29});
    require(!handler.regionOperationActive() &&
                selection.selectionRegion() == addedRegion.subtracted(QRect(15, 15, 15, 15)),
            "drawing a subtraction must remove only the selected pixels");
    require(settings.setShortcuts(subtract, {}) && !press(Qt::Key_F8),
            "clearing a binding must immediately disable its shortcut");
    selection = addedSelection;
    const auto second = selection.regionAt({90, 20});
    handler.handleMousePress(nullptr, {90, 20});
    handler.handleMouseMove(nullptr, {110, 50});
    require(!press(Qt::Key_F6) && !handler.regionOperationActive(),
            "a region move drag must not be interrupted by the add shortcut");
    require(dispatchShortcut(window, Qt::Key_R) && selection.createdRegionCount() == 2,
            "duplication during a region drag is a consumed no-op");
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_R));
    handler.handleMouseRelease(nullptr, {110, 50});
    require(selection.regionAt({110, 50}) == second &&
                selection.selectionRegion() ==
                    QRegion(QRect(10, 10, 40, 40)).united(QRect(100, 40, 40, 40)),
            "mouse input moves only the chosen region");
    const auto beforeGap = selection.selectionRegion();
    handler.handleMousePress(nullptr, {70, 35});
    handler.handleMouseMove(nullptr, {75, 35});
    handler.handleMouseRelease(nullptr, {75, 35});
    require(selection.selectionRegion() == beforeGap && !interaction.dragging(),
            "empty space within the union bounds must not replace or move the selection");
    const auto beforeSpace = selection;
    require(dispatchShortcut(window, Qt::Key_Space, Qt::ControlModifier),
            "Ctrl must allow the group movement shortcut while editing multiple regions");
    require(dispatchShortcutRelease(window, Qt::Key_Space, Qt::ControlModifier),
            "Ctrl group movement shortcut releases normally");
    for (const QPointF start : {QPointF(20, 20), QPointF(70, 35)}) {
        require(dispatchShortcut(window, Qt::Key_Space),
                "Space must arm whole-selection movement in multi-region editing");
        handler.handleMousePress(nullptr, start);
        handler.handleMouseMove(nullptr, start + QPointF(15, 20));
        require(interaction.dragging() &&
                    selection.selectionRegion() == beforeGap.translated(15, 20),
                "Space-drag from a region or gap must translate every region together");
        handler.handleMouseRelease(nullptr, start + QPointF(15, 20));
        require(dispatchShortcutRelease(window, Qt::Key_Space) && selection.multiRegionEditing() &&
                    selection.createdRegionCount() == 2 && selection.regionAt({125, 70}) == second,
                "whole-selection movement must retain independent region identities");
        selection = beforeSpace;
    }
    handler.handleMousePress(nullptr, {110, 50});
    handler.handleMouseMove(nullptr, {115, 57});
    const auto beforeSwitch = selection.selectionRegion();
    require(dispatchShortcut(window, Qt::Key_Space) && selection.selectionRegion() == beforeSwitch,
            "pressing Space during a region drag must preserve the current geometry");
    handler.handleMouseMove(nullptr, {125, 72});
    require(selection.selectionRegion() == beforeSwitch.translated(10, 15),
            "Space during an individual drag must immediately move the entire selection");
    const auto beforeRelease = selection.selectionRegion();
    require(dispatchShortcutRelease(window, Qt::Key_Space) &&
                selection.selectionRegion() == beforeRelease,
            "releasing Space during a drag must preserve the current geometry");
    handler.handleMouseMove(nullptr, {130, 75});
    handler.handleMouseRelease(nullptr, {130, 75});
    require(selection.selectionRegion() ==
                    QRegion(QRect(20, 25, 40, 40)).united(QRect(120, 65, 40, 40)) &&
                selection.regionAt({130, 75}) == second,
            "Space release must resume individual movement from the latest pointer position");
    selection = beforeSpace;
    handler.handleMousePress(nullptr, {110, 50});
    require(dispatchShortcut(window, Qt::Key_Space), "Space must activate during another drag");
    handler.handleMouseMove(nullptr, {1000, 1000});
    require(selection.pixelSelection() == QRect(170, 230, 130, 70),
            "whole-selection dragging must clamp every region together at the canvas edge");
    require(dispatchShortcutRelease(window, Qt::Key_Space), "clamped Space drag must release");
    handler.handleMouseMove(nullptr, {995, 993});
    handler.handleMouseRelease(nullptr, {995, 993});
    require(
        selection.selectionRegion() ==
                QRegion(QRect(170, 230, 40, 40)).united(QRect(255, 253, 40, 40)) &&
            selection.regionAt({265, 263}) == second,
        "Space release outside the clamped selection must retain the originally grabbed region");
    selection = beforeSpace;
    const int beforeCopy = confirmations;
    require(dispatchShortcut(window, Qt::Key_R) && selection.createdRegionCount() == 3 &&
                selection.highlightedRegion() == ScreenshotRegionGeometry(QRect(130, 130, 40, 40)),
            "R centers a copy on the live cursor");
    static_cast<void>(dispatchShortcut(window, Qt::Key_R, Qt::NoModifier, true));
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_R));
    require(confirmations == beforeCopy + 1 && selection.createdRegionCount() == 3,
            "held R must create and confirm only one region");
    static_cast<void>(dispatchShortcut(window, Qt::Key_R, Qt::ShiftModifier));
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_R, Qt::ShiftModifier));
    ScreenshotSelectionParams previous;
    previous.selection = QRect(0, 0, 30, 30);
    require(historyCalls == 0 && !handler.restorePreviousSelection(previous),
            "both shortcut and restore entry points must suppress selection history");
    configured.insert(QStringLiteral("duplicate_latest_region"), {QStringLiteral("K")});
    configured.insert(QStringLiteral("select_next_previously_selected_area"),
                      {QStringLiteral("K")});
    require(settings.setAllShortcutsAtomic(configured),
            "duplicate may share the remapped next key");
    static_cast<void>(dispatchShortcut(window, Qt::Key_R));
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_R));
    require(historyCalls == 0 && selection.createdRegionCount() == 3,
            "remapped previous history stays suppressed");
    handler.beginRegionOperation(true);
    selection.setSelectionRect(QRect(0, 0, 300, 300));
    require(dispatchShortcut(window, Qt::Key_K) && !selection.regionOperationActive() &&
                selection.createdRegionCount() == 4 &&
                selection.selectionRegion().contains({15, 15}),
            "idle duplication discards subtract hover preview and adds a region");
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_K));
    handler.beginRegionOperation(false);
    handler.setRegionType(ScreenshotRegionType::Polyline);
    handler.handleMousePress(nullptr, {20, 20});
    const auto draft = selection.draftVertices();
    require(dispatchShortcut(window, Qt::Key_K) && selection.draftVertices() == draft &&
                selection.createdRegionCount() == 4,
            "unfinished custom construction must own input without committing a copy");
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_K));
    require(handler.cancelRegionOperation(), "cancel unfinished custom addition");
    handler.setRegionType(ScreenshotRegionType::Rectangle);
    handler.beginRegionOperation(true);
    selection.setSelectionRect(QRect(0, 0, 300, 300));
    handler.confirmSelection();
    require(selection.multiRegionEditing() && selection.createdRegionCount() == 0 &&
                dispatchShortcut(window, Qt::Key_K) && historyCalls == 0,
            "empty multi-region sessions consume duplication without navigating history");
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_K));
    selection.setSelectionRect(QRect(10, 10, 40, 40));
    interaction.confirmSelection();
    require(dispatchShortcut(window, Qt::Key_K) && historyCalls == 1,
            "replacement restores the usual history context for a shared shortcut");
    static_cast<void>(dispatchShortcutRelease(window, Qt::Key_K));
    setScreenshotRegionPreference(ScreenshotRegionType::Rectangle);
}

void duplicatedRegionsUseDisplayCoordinates() {
    for (bool points : {false, true}) {
        ScreenshotCaptureState capture;
        ScreenshotDisplaySession displays;
        auto screen = display(QStringLiteral("scaled"), QStringLiteral("scaled"),
                              QRect(-1200, -400, 1200, 800), {});
        screen.logicalRect = QRect(-800, -200, 800, 400);
        screen.logicalToPhysicalScale = 1.5;
        screen.canvasUsesPoints = points;
        screen.geometryResolved = true;
        displays.appendDisplay(screen);
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        ScreenshotSelectionModel selection;
        const auto bounds = geometry.canvasBounds().toAlignedRect();
        selection.setSelectionRect(QRect(bounds.topLeft() + QPoint(10, 10), QSize(31, 21)));
        selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.returnToSelectionMode(false);
        ScreenshotOverlayInputActions actions;
        const QPoint logical = screen.logicalRect.center();
        actions.currentLogicalCursorPosition = [=] { return logical; };
        ScreenshotOverlayInputHandler handler(
            {capture, interaction, selection, intelligent, geometry, displays, actions});
        const auto expectedCenter = geometry.canvasPositionForPhysicalPoint(
            displays, geometry.physicalPositionForLogicalPoint(displays, logical));
        require(handler.duplicateLatestRegion(),
                "duplicate on a scaled negative-coordinate display");
        const QRectF actual(selection.highlightedRegion()->boundingRect());
        require(std::abs(actual.center().x() - expectedCenter.x()) <= 0.5 &&
                    std::abs(actual.center().y() - expectedCenter.y()) <= 0.5 &&
                    actual.size() == QSizeF(31, 21),
                "cursor conversion centers odd-size copies without changing canvas size");
    }
}

void complexRegionsMoveFromTheirBoundingRectangle() {
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("region-move"), QStringLiteral("region-move"),
                                   QRect(0, 0, 300, 300), solidImage(QSize(300, 300), Qt::white)));
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, {}});

    const QRegion withHole = QRegion(QRect(20, 20, 160, 160)).subtracted(QRect(70, 70, 60, 60));
    const QRegion disconnected = QRegion(QRect(20, 20, 40, 40)).united(QRect(140, 140, 40, 40));
    QPainterPath triangle;
    triangle.addPolygon(QPolygonF{{20, 20}, {180, 20}, {100, 180}});
    triangle.closeSubpath();

    const auto verifyMove = [&](const ScreenshotRegionGeometry& region, const QPointF& press) {
        selection.setSelectionRegion(region);
        interaction.confirmSelection();
        const auto original = selection.selectionRegion();
        require(!original.contains(press) && selection.pixelSelection().contains(press.toPoint()),
                "move fixture must press inside the bounds but outside the painted region");
        require(!handler.shouldHandleMouseEvent(nullptr, QPointF(190, 190), false),
                "a point outside the bounding rectangle must not start a move");
        require(handler.shouldHandleMouseEvent(nullptr, press, false),
                "empty space inside a complex region's bounds must accept move input");
        handler.handleMousePress(nullptr, press);
        require(interaction.dragging() &&
                    interaction.dragMode() == ScreenshotSelectionDragMode::All,
                "pressing inside complex region bounds must start a move drag");
        const QPointF release = press + QPointF(15, 25);
        handler.handleMouseMove(nullptr, release);
        handler.handleMouseRelease(nullptr, release);
        require(selection.selectionRegion() == original.translated(15, 25) &&
                    interaction.movingSelection() && !interaction.dragging(),
                "moving from empty bounds must translate the complete region without reshaping it");
    };

    verifyMove(withHole, QPointF(100, 100));
    verifyMove(disconnected, QPointF(100, 100));
    for (const auto type : {ScreenshotRegionType::Polyline, ScreenshotRegionType::Curve,
                            ScreenshotRegionType::Freehand}) {
        verifyMove(ScreenshotRegionGeometry::fromPath(triangle, type), QPointF(30, 150));
    }

    selection.setRegionType(ScreenshotRegionType::Polyline);
    selection.setSelectionRegion(
        ScreenshotRegionGeometry::fromPath(triangle, ScreenshotRegionType::Polyline));
    interaction.confirmSelection();
    const QPointF outside(250, 250);
    require(handler.shouldHandleMouseEvent(nullptr, outside, true),
            "outside a custom region must accept a new selection press");
    handler.handleMousePress(nullptr, outside);
    require(interaction.manualSelecting() && !selection.constructionActive() &&
                !selection.hasPixelSelection() && !selection.regionOperationActive(),
            "an outside click must only clear the confirmed custom region");
    handler.handleMouseRelease(nullptr, outside);
    handler.handleMousePress(nullptr, QPointF(100, 100));
    require(selection.constructionActive(),
            "the next press inside the old bounds must start a new custom region");
}

void moveToolResizesSingleRectangleRegionFromOutsidePress() {
    ScreenshotCaptureState captureState;
    captureState.sessionState = ScreenshotSessionState::Editing;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setRegionType(ScreenshotRegionType::Rectangle);
    selection.setSelectionRegion(QRegion(QRect(10, 10, 20, 40)));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();

    int overlayUpdates = 0;
    int toolbarHides = 0;
    ScreenshotSelectionDragMode cursor = ScreenshotSelectionDragMode::All;
    ScreenshotOverlayInputActions actions;
    actions.updateOverlayState = [&overlayUpdates]() { ++overlayUpdates; };
    actions.hideMainToolbar = [&toolbarHides]() { ++toolbarHides; };
    actions.setOverlayCursor = [&cursor](ScreenshotOverlayWindow*,
                                         ScreenshotSelectionDragMode mode) { cursor = mode; };
    ScreenshotOverlayInputHandler handler({captureState, interaction, selection, intelligent,
                                           geometry, displays, std::move(actions)});

    const QPointF outside(80, 80);
    const QRectF original = selection.normalizedSelection();
    require(selection.rectangular(), "a single rectangular region must expose resize handles");
    handler.handleMouseMove(nullptr, outside);
    require(cursor == ScreenshotSelectionDragMode::BottomRight,
            "outside a single Rectangle region must show the diagonal resize cursor");
    require(handler.shouldHandleMouseEvent(nullptr, outside, true),
            "outside a single Rectangle region must route the press to Move");
    handler.handleMousePress(nullptr, outside);
    require(interaction.dragging() &&
                interaction.dragMode() == ScreenshotSelectionDragMode::BottomRight &&
                selection.normalizedSelection() == original,
            "outside press must start resizing the existing rectangular region");
    handler.handleMouseMove(nullptr, outside + QPointF(10, 10));
    handler.handleMouseRelease(nullptr, outside + QPointF(10, 10));
    require(selection.normalizedSelection() == QRectF(10, 10, 30, 50) &&
                interaction.movingSelection() && !interaction.dragging() &&
                captureState.sessionState == ScreenshotSessionState::Editing &&
                overlayUpdates > 0 && toolbarHides == 1,
            "outside drag must resize and confirm the single Rectangle region");

    selection.setRegionType(ScreenshotRegionType::Polyline);
    selection.setSelectionRegion(QRegion(QRect(10, 10, 20, 40)));
    interaction.confirmSelection();
    require(handler.shouldHandleMouseEvent(nullptr, outside, true),
            "a different active screenshot type must receive an outside recreation press");
    handler.handleMousePress(nullptr, outside);
    require(!selection.hasPixelSelection() && interaction.manualSelecting() &&
                !interaction.dragging(),
            "an outside press with a custom screenshot type must clear the retained rectangle");
}

void moveToolClearsMultiRectangleForOutsideRecreation() {
    ScreenshotCaptureState captureState;
    captureState.sessionState = ScreenshotSessionState::Editing;
    ScreenshotDisplaySession displays;
    ScreenshotGeometryMapper geometry;
    ScreenshotSelectionModel selection;
    selection.setSelectionRegion(QRegion(QRect(10, 10, 20, 40)).united(QRect(50, 10, 20, 40)));
    static_cast<void>(selection.setCornerRadius(6));
    static_cast<void>(selection.setAspectRatioLockEnabled(true, 1.0));
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.confirmSelection();

    int overlayUpdates = 0;
    int selectionConfirmedCount = 0;
    ScreenshotOverlayInputActions actions;
    actions.updateOverlayState = [&overlayUpdates]() { ++overlayUpdates; };
    actions.selectionConfirmed = [&selectionConfirmedCount]() { ++selectionConfirmedCount; };
    ScreenshotOverlayInputHandler handler({captureState, interaction, selection, intelligent,
                                           geometry, displays, std::move(actions)});

    const QPointF outside(80, 80);
    require(handler.shouldHandleMouseEvent(nullptr, outside, true),
            "Move must receive an outside press to recreate the selection");
    handler.handleMousePress(nullptr, outside);
    require(interaction.manualSelecting() && !interaction.dragging() &&
                !selection.hasPixelSelection() && selection.cornerRadius() == 6 &&
                selection.aspectRatioLocked() && overlayUpdates == 1 &&
                captureState.sessionState == ScreenshotSessionState::OverlayVisible,
            "outside press must only clear the old selection and return to selection mode");
    handler.handleMouseMove(nullptr, QPointF(100, 90));
    handler.handleMouseRelease(nullptr, QPointF(100, 90));
    require(!selection.hasPixelSelection() && !interaction.dragging() &&
                selectionConfirmedCount == 0,
            "moving and releasing after the clearing press must not confirm a selection");

    const QPointF insideOldBounds(15, 20);
    handler.handleMousePress(nullptr, insideOldBounds);
    require(interaction.dragging() &&
                interaction.dragMode() == ScreenshotSelectionDragMode::Marquee,
            "the next press inside the old bounds must begin a new marquee");
    handler.handleMouseMove(nullptr, QPointF(23, 28));
    require(selection.normalizedSelection().size() == QSizeF(9, 9),
            "the new marquee must use its own aspect ratio and origin");
    handler.handleMouseRelease(nullptr, QPointF(23, 28));
    require(interaction.movingSelection() && selectionConfirmedCount == 1,
            "recreated selection must confirm on release");

    handler.handleMousePress(nullptr, QPointF(140, 140));
    require(interaction.dragging() &&
                interaction.dragMode() == ScreenshotSelectionDragMode::BottomRight,
            "a recreated single Rectangle region must regain outside resize handles");
    handler.handleMouseRelease(nullptr, QPointF(140, 140));
    require(selection.hasPixelSelection() && interaction.movingSelection() &&
                !interaction.dragging() && selectionConfirmedCount == 2,
            "outside resize must confirm the recreated single rectangle");
}

void customRegionsMoveDuringManualSelection() {
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("manual-region-move"),
                                   QStringLiteral("manual-region-move"), QRect(0, 0, 300, 300),
                                   solidImage(QSize(300, 300), Qt::white)));
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    ScreenshotSelectionDragMode hoverMode = ScreenshotSelectionDragMode::None;
    ScreenshotOverlayInputActions actions;
    actions.setOverlayCursor = [&](ScreenshotOverlayWindow*, ScreenshotSelectionDragMode mode) {
        hoverMode = mode;
    };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});

    QPainterPath triangle;
    triangle.addPolygon(QPolygonF{{20, 20}, {180, 20}, {100, 180}});
    triangle.closeSubpath();
    for (const auto type : {ScreenshotRegionType::Polyline, ScreenshotRegionType::Curve,
                            ScreenshotRegionType::Freehand}) {
        selection.setRegionType(type);
        selection.setSelectionRegion(ScreenshotRegionGeometry::fromPath(triangle, type));
        interaction.returnToSelectionMode(false);
        const auto original = selection.selectionRegion();
        const QPointF press(100, 70);
        require(original.contains(press), "manual region move fixture needs a selected point");

        handler.handleMouseMove(nullptr, press);
        require(hoverMode == ScreenshotSelectionDragMode::All,
                "hovering a retained custom region must show the move cursor");
        handler.handleMousePress(nullptr, press);
        require(interaction.dragging() &&
                    interaction.dragMode() == ScreenshotSelectionDragMode::All &&
                    !selection.constructionActive() && selection.selectionRegion() == original,
                "pressing a retained custom region must begin a move instead of construction");
        handler.handleMouseMove(nullptr, press + QPointF(15, 25));
        handler.handleMouseRelease(nullptr, press + QPointF(15, 25));
        require(selection.selectionRegion() == original.translated(15, 25) &&
                    interaction.movingSelection() && !interaction.dragging(),
                "manual custom-region drag must move and confirm the complete region");

        interaction.returnToSelectionMode(false);
        handler.handleMousePress(nullptr, QPointF(250, 250));
        require(selection.constructionActive() && !selection.hasPixelSelection() &&
                    !interaction.dragging(),
                "pressing outside a retained custom region must clear it and start a new outline");
        selection.clearDraftRegion();
    }
}

void freehandRegionSuppressesSlowJitter() {
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("custom"), QStringLiteral("custom"),
                                   QRect(0, 0, 500, 500),
                                   solidImage(QSize(500, 500), qRgb(0, 0, 0))));
    ScreenshotGeometryMapper mapper;
    mapper.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    int confirmations = 0, completions = 0, hitTests = 0;
    ScreenshotOverlayInputActions actions;
    actions.selectionConfirmed = [&] { ++confirmations; };
    actions.activateScreenshotShortcut = [&](const QString&) {
        ++completions;
        return true;
    };
    actions.requestUiSelectorHitTest = [&](const QPoint&) { ++hitTests; };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, mapper, displays, actions});
    handler.setRegionType(ScreenshotRegionType::Freehand);
    for (int stroke = 0; stroke < 2; ++stroke) {
        selection.clearSelection();
        interaction.enterOverlayVisible(false);
        const qreal top = 50.0 + stroke * 100.0;
        handler.handleMousePress(nullptr, QPointF(50, top));
        for (int i = 1; i <= 1200; ++i) {
            handler.handleMouseMove(nullptr, QPointF(50.0 + i * 0.1, top + (i % 2 ? -1 : 1)));
            if (i % 16 == 0)
                QCoreApplication::processEvents();
        }
        const auto path = selection.draftPath();
        int interiorPoints = 0;
        for (int i = 0; i < path.elementCount(); ++i) {
            const auto point = path.elementAt(i);
            // Inspect the curve and its controls away from the start and tip.
            if (point.x > 60 && point.x < 160) {
                ++interiorPoints;
                require(std::abs(point.y - top) < 0.3,
                        "slow freehand boundary must suppress one-pixel pointer jitter");
            }
        }
        require(interiorPoints > 0, "slow motion still produces a curved region draft");
        handler.handleMouseMove(nullptr, QPointF(170, top + 60));
        handler.handleMouseMove(nullptr, QPointF(50, top + 60));
        handler.handleMouseRelease(nullptr, QPointF(50, top));
        require(selection.hasPixelSelection() &&
                    selection.selectionRegion().contains(QPointF(100, top + 30)),
                "filtered freehand release closes and preserves the region interior");
    }
}

void customRegionInputTransactions() {
    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    displays.appendDisplay(display(QStringLiteral("custom"), QStringLiteral("custom"),
                                   QRect(0, 0, 500, 500),
                                   solidImage(QSize(500, 500), qRgb(0, 0, 0))));
    ScreenshotGeometryMapper mapper;
    mapper.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    int confirmations = 0, completions = 0, hitTests = 0;
    bool inputAllowed = true;
    ScreenshotOverlayInputActions actions;
    actions.localShortcutInputAllowed = [&] { return inputAllowed; };
    actions.selectionConfirmed = [&] { ++confirmations; };
    actions.activateScreenshotShortcut = [&](const QString&) {
        ++completions;
        return true;
    };
    actions.requestUiSelectorHitTest = [&](const QPoint&) { ++hitTests; };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, mapper, displays, actions});
    for (const auto type : {ScreenshotRegionType::Polyline, ScreenshotRegionType::Curve}) {
        selection.clearSelection();
        interaction.enterOverlayVisible(false);
        handler.setRegionType(type);
        handler.handleMouseMove(nullptr, QPointF(20, 20));
        require(hitTests == 0, "custom preselection must not request window elements");
        handler.handleMousePress(nullptr, QPointF(20, 20));
        handler.handleMouseRelease(nullptr, QPointF(20, 20));
        handler.handleMousePress(nullptr, QPointF(180, 20));
        handler.handleMouseRelease(nullptr, QPointF(180, 20));
        require(selection.constructionActive() && interaction.selecting(),
                "clicks retain unfinished custom transaction");
        handler.confirmSelection();
        require(selection.constructionActive(),
                "Enter cannot export or confirm an unfinished outline");
        handler.handleMousePress(nullptr, QPointF(90, 180));
        handler.handleMouseRelease(nullptr, QPointF(90, 180));
        require(handler.handleRegionDoubleClick(nullptr, QPointF(90, 180)),
                "double click is consumed by region construction");
        handler.handleMouseRelease(nullptr, QPointF(90, 180));
        require(!selection.constructionActive() && !selection.rectangular() &&
                    interaction.movingSelection(),
                "double click confirms custom selection");
        require(completions == 0, "finalizing a region must not invoke completion action");
        require(selection.selectionRegion().contains(QPointF(90, 70)),
                "custom region retains its interior");
    }
    require(confirmations == 2, "each outline confirms exactly once");
    const auto confirmed = selection.selectionRegion();
    handler.beginRegionOperation(true);
    handler.handleMousePress(nullptr, QPointF(70, 50));
    handler.handleMouseRelease(nullptr, QPointF(70, 50));
    handler.setRegionType(ScreenshotRegionType::Freehand);
    require(selection.regionOperationActive() && !selection.constructionActive() &&
                selection.confirmedRegion() == confirmed,
            "type change restarts only the draft and retains subtract intent");
    handler.handleMousePress(nullptr, QPointF(70, 50));
    handler.handleMouseMove(nullptr, QPointF(100, 50));
    handler.handleMouseMove(nullptr, QPointF(90, 95));
    QCoreApplication::processEvents();
    SnowCanvasStrokeFilter referenceFilter;
    referenceFilter.reset({70, 50});
    referenceFilter.append({100, 50});
    referenceFilter.append({90, 95});
    QVector<QPointF> filteredPoints{{70, 50}};
    filteredPoints.append(referenceFilter.takePoints());
    if (filteredPoints.size() >= 128)
        filteredPoints = simplifyScreenshotRegionPoints(filteredPoints, 0.125);
    const auto expectedFreehandPath = snowCanvasCatmullRomPath(filteredPoints, true);
    require(selection.draftPath() == expectedFreehandPath &&
                selection.draftPath().elementAt(1).type == QPainterPath::CurveToElement,
            "freehand preview uses the same smooth path as Free Draw");
    handler.handleMouseRelease(nullptr, QPointF(70, 50));
    require(!selection.selectionRegion().contains(QPointF(87, 65)),
            "freehand release commits a cutout");
    const auto withHole = selection.selectionRegion();
    const auto operands = withHole.toJson().value(QStringLiteral("operands")).toArray();
    require(operands.size() >= 2, "committed freehand region retains its vector operand");
    const auto freehandOperand = operands.at(1).toObject();
    const auto freehandCommands = freehandOperand.value(QStringLiteral("commands")).toArray();
    require(freehandOperand.value(QStringLiteral("type")) ==
                    QJsonValue(QStringLiteral("freehand")) &&
                freehandCommands.size() >= 2 &&
                freehandCommands.at(1).toArray().at(0).toInt() == int(QPainterPath::CurveToElement),
            "committed freehand region retains smooth segments");
    handler.beginRegionOperation(false);
    handler.setRegionType(ScreenshotRegionType::Polyline);
    handler.handleMousePress(nullptr, QPointF(250, 200));
    handler.handleMouseRelease(nullptr, QPointF(250, 200));
    handler.handleMousePress(nullptr, QPointF(350, 200));
    require(handler.removeRegionVertex() && selection.draftVertices().size() == 1,
            "Backspace removes one vertex");
    require(handler.cancelRegionOperation() && selection.selectionRegion() == withHole,
            "cancel retains previous cutout exactly");
    require(screenshotRegionPreference() == ScreenshotRegionType::Polyline,
            "region preference survives across captures");
    QWidget shortcutWindow;
    snow_shot::presentation::WindowShortcutManager shortcuts;
    shortcuts.addScopeWindow(&shortcutWindow);
    ScreenshotOverlayShortcutController controller(shortcuts, handler, interaction, intelligent,
                                                   actions);
    const auto cycleModifier = screenshotRegionTypeCycleKey().keyboardModifiers();
    require(dispatchShortcut(shortcutWindow, Qt::Key_Tab, cycleModifier) &&
                selection.regionType() == ScreenshotRegionType::Curve,
            "the platform region shortcut advances the type in Move mode");
    require(dispatchShortcut(shortcutWindow, Qt::Key_Backtab, cycleModifier | Qt::ShiftModifier) &&
                selection.regionType() == ScreenshotRegionType::Polyline,
            "the platform reverse region shortcut accepts Backtab");
    require(dispatchShortcut(shortcutWindow, Qt::Key_Tab, cycleModifier | Qt::ShiftModifier) &&
                selection.regionType() == ScreenshotRegionType::Rectangle,
            "the reverse region shortcut also accepts Shift+Tab");
    require(dispatchShortcut(shortcutWindow, Qt::Key_Tab, cycleModifier) &&
                selection.regionType() == ScreenshotRegionType::Polyline,
            "region cycling restores the type needed by the following shape transaction");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Tab, cycleModifier, true) &&
                selection.regionType() == ScreenshotRegionType::Polyline,
            "holding the cycling shortcut must not repeat selection-type changes");
#ifdef Q_OS_MACOS
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Tab, Qt::ControlModifier) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_Tab, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Polyline,
            "the macOS default must use physical Control rather than Command or Option");
#endif
    const storage::ScreenshotShortcutSettings settings;
    const auto nextDefault = settings.shortcuts(QStringLiteral("next_selection_type"));
    const auto previousDefault = settings.shortcuts(QStringLiteral("previous_selection_type"));
    require(settings.setShortcuts(QStringLiteral("next_selection_type"),
                                  {QStringLiteral("Alt+F6"), QStringLiteral("Alt+F7")}) &&
                settings.setShortcuts(QStringLiteral("previous_selection_type"),
                                      {QStringLiteral("Alt+F8"), QStringLiteral("Alt+F9")}),
            "customize both region cycling directions while the overlay is alive");
    require(
        !dispatchShortcut(shortcutWindow, Qt::Key_Tab, cycleModifier) &&
            !dispatchShortcut(shortcutWindow, Qt::Key_Backtab, cycleModifier | Qt::ShiftModifier) &&
            selection.regionType() == ScreenshotRegionType::Polyline,
        "rebinding must remove both previous cycling shortcuts immediately");
    require(dispatchShortcut(shortcutWindow, Qt::Key_F6, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Curve &&
                dispatchShortcut(shortcutWindow, Qt::Key_F7, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Freehand &&
                dispatchShortcut(shortcutWindow, Qt::Key_F6, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Rectangle,
            "both custom forward shortcuts must cycle and wrap through every region type");
    require(dispatchShortcut(shortcutWindow, Qt::Key_F8, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Freehand &&
                dispatchShortcut(shortcutWindow, Qt::Key_F9, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Curve,
            "both custom reverse shortcuts must cycle and wrap backward");
    inputAllowed = false;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_F6, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Curve,
            "configured cycling must honor blocked local input");
    inputAllowed = true;
    handler.setExternalDragActive(true);
    require(!dispatchShortcut(shortcutWindow, Qt::Key_F6, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Curve,
            "configured cycling must remain unavailable during an external drag");
    handler.setExternalDragActive(false);
    const auto suspension = shortcuts.suspendInput();
    require(!dispatchShortcut(shortcutWindow, Qt::Key_F8, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Curve,
            "modal input suspension must block configured cycling");
    shortcuts.resumeInput(suspension);
    interaction.setCanvasTool(ScreenshotActiveTool::Shape);
    require(!dispatchShortcut(shortcutWindow, Qt::Key_F6, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Curve,
            "cycling must remain unavailable while using an annotation tool");
    interaction.setMoveTool(true, false);
    require(settings.setShortcuts(QStringLiteral("next_selection_type"), {}) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_F6, Qt::AltModifier) &&
                dispatchShortcut(shortcutWindow, Qt::Key_F8, Qt::AltModifier) &&
                selection.regionType() == ScreenshotRegionType::Polyline,
            "disabling forward cycling must preserve the configured reverse action");
    require(settings.setShortcuts(QStringLiteral("previous_selection_type"), {}) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_F8, Qt::AltModifier) &&
                settings.setShortcuts(QStringLiteral("next_selection_type"), nextDefault) &&
                settings.setShortcuts(QStringLiteral("previous_selection_type"), previousDefault),
            "clearing both directions must disable cycling and defaults must be restorable");
    interaction.enterOverlayVisible(false);
    selection.clearSelection();
    handler.handleMousePress(nullptr, QPointF(20, 20));
    handler.handleMouseRelease(nullptr, QPointF(20, 20));
    handler.handleMousePress(nullptr, QPointF(80, 20));
    handler.handleMouseRelease(nullptr, QPointF(80, 20));
    require(handler.handleRegionDoubleClick(nullptr, QPointF(80, 20)) &&
                selection.constructionActive(),
            "degenerate double click keeps the draft available for correction");
    handler.handleMouseRelease(nullptr, QPointF(80, 20));
    require(handler.cancelRegionOperation() && !selection.constructionActive(),
            "cancel initial draft returns to preselection");
    handler.setRegionType(ScreenshotRegionType::Freehand);
    handler.handleMousePress(nullptr, QPointF(20, 20));
    handler.handleMouseRelease(nullptr, QPointF(80, 20));
    require(!selection.constructionActive() && interaction.selecting(),
            "invalid freehand release leaves the operation ready");
    handler.setRegionType(ScreenshotRegionType::Rectangle);
}

void rememberedRatioNormalizesSmartPicksBeforePresentation() {
    for (const auto preset : {ScreenshotSelectionAspectRatioPreset::Landscape16x9,
                              ScreenshotSelectionAspectRatioPreset::Portrait3x4}) {
        ScreenshotCaptureState capture;
        ScreenshotDisplaySession displays;
        CapturedDisplayModel display;
        display.active = true;
        display.physicalRect = QRect(-500, -200, 1920, 1080);
        display.logicalRect = display.physicalRect;
        displays.appendDisplay(display);
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        const QRectF canvas = geometry.canvasBounds();
        const QRectF detected(canvas.topLeft() + QPointF(50, 60), QSizeF(320, 100));
        ScreenshotSelectionModel selection;
        require(selection.setAspectRatioPreset(preset, {}, 1.0),
                "remembered ratio must arm before smart selection");
        selection.setSelectionRect(detected);
        ScreenshotIntelligentSelectionModel intelligent;
        intelligent.beginCaptureSession(snow_shot::SmartSelectionMode::WindowSubElement);
        require(intelligent.applyCanvasHitPath({detected}, canvas, 1.0),
                "smart selection fixture must accept its detected frame");
        ScreenshotInteractionState interaction;
        interaction.enterOverlayVisible(true);
        int presentations = 0;
        int confirmations = 0;
        const auto assertFinalGeometry = [&] {
            const QRectF rectangle = selection.normalizedSelection();
            require(rectangle.width() == detected.width() &&
                        qFuzzyCompare(rectangle.height() / rectangle.width(),
                                      screenshotSelectionAspectRatioHeightOverWidth(preset)) &&
                        selection.aspectRatioPreset() == preset && selection.aspectRatioLocked(),
                    "the first confirmed presentation must already use the remembered ratio");
        };
        ScreenshotOverlayInputActions actions;
        actions.updateOverlayState = assertFinalGeometry;
        actions.showToolbar = [&] {
            assertFinalGeometry();
            ++presentations;
        };
        actions.selectionConfirmed = [&] { ++confirmations; };
        ScreenshotOverlayInputHandler handler(
            {capture, interaction, selection, intelligent, geometry, displays, actions});
        require(selection.normalizedSelection() == detected,
                "remembered ratio must leave smart hover previews at detected dimensions");
        require(handler.activateKeepSelectionAspectRatioShortcut(false),
                "idle aspect shortcut must not replace a smart pick's remembered preset");
        handler.handleMousePress(nullptr, detected.center());
        handler.handleMouseRelease(nullptr, detected.center());
        require(presentations == 1 && confirmations == 1 && interaction.movingSelection() &&
                    capture.sessionState == ScreenshotSessionState::Editing,
                "smart pick must normalize and confirm exactly once");
        interaction.enterOverlayVisible(true);
        selection.setSelectionRect(detected);
        int activations = 0;
        require(handler.activateToolbarShortcutForSelection([&] {
            assertFinalGeometry();
            ++activations;
            return true;
        }),
                "selection toolbar shortcuts must accept the smart-picked rectangle");
        require(activations == 1 && presentations == 2 && confirmations == 2,
                "toolbar actions must see the final ratio before the first presentation");
    }
}

void rectangularRegionEditsPreserveExactGeometryWithRememberedRatio() {
    struct RegionEdit {
        ScreenshotSelectionModel::RegionOperation operation;
        QRect original;
        QRect operand;
        QRect expected;
    };
    const RegionEdit edits[] = {
        {ScreenshotSelectionModel::RegionOperation::Add, QRect(100, 100, 100, 100),
         QRect(200, 100, 100, 100), QRect(100, 100, 200, 100)},
        {ScreenshotSelectionModel::RegionOperation::Subtract, QRect(100, 100, 200, 200),
         QRect(200, 100, 100, 200), QRect(100, 100, 100, 200)},
    };
    for (const auto& edit : edits) {
        ScreenshotCaptureState capture;
        ScreenshotDisplaySession displays;
        CapturedDisplayModel display;
        display.active = true;
        display.physicalRect = QRect(0, 0, 1920, 1080);
        display.logicalRect = display.physicalRect;
        displays.appendDisplay(display);
        ScreenshotGeometryMapper geometry;
        geometry.rebuild(displays);
        ScreenshotSelectionModel selection;
        selection.setSelectionRect(QRectF(edit.original));
        require(selection.setAspectRatioPreset(ScreenshotSelectionAspectRatioPreset::Square,
                                               geometry.canvasBounds(), 1.0),
                "region edit fixture must start with an explicit square preset");
        selection.beginRegionOperation(edit.operation);
        selection.setSelectionRect(QRectF(edit.operand));
        require(selection.selectionRegion() == QRegion(edit.expected) &&
                    selection.selectionRegion().rectCount() == 1,
                "region edit fixture must collapse to a single exact rectangle");
        ScreenshotIntelligentSelectionModel intelligent;
        ScreenshotInteractionState interaction;
        interaction.beginCapture();
        int presentations = 0;
        const auto assertExactReplacement = [&] {
            require(selection.normalizedSelection() == QRectF(edit.expected) &&
                        selection.selectionRegion() == QRegion(edit.expected) &&
                        selection.aspectRatioPreset() ==
                            ScreenshotSelectionAspectRatioPreset::Free &&
                        selection.aspectRatioLocked(),
                    "a rectangular Boolean result must retain exact geometry and a custom lock");
        };
        ScreenshotOverlayInputActions actions;
        actions.updateOverlayState = assertExactReplacement;
        actions.showToolbar = [&] {
            assertExactReplacement();
            ++presentations;
        };
        ScreenshotOverlayInputHandler handler(
            {capture, interaction, selection, intelligent, geometry, displays, actions});
        handler.confirmSelection();
        require(presentations == 1 && !selection.regionOperationActive(),
                "a rectangular Boolean result should confirm exactly once");
        selection.beginMoveDrag(selection.normalizedSelection().bottomRight());
        const QRectF resized = selection.selectionRectForDrag(
            ScreenshotSelectionDragMode::Right,
            selection.normalizedSelection().bottomRight() + QPointF(20, 0), geometry.canvasBounds(),
            1.0);
        require(qFuzzyCompare(resized.height() / resized.width(),
                              static_cast<qreal>(edit.expected.height()) / edit.expected.width()),
                "resizing a Boolean result should retain its new custom aspect ratio");
    }
}

void aspectRatioDragConfirmationPreservesPreview() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const QString ratioKey = QStringLiteral("screenshot_selection/aspect_ratio");
    const QString lockKey = QStringLiteral("screenshot_selection/lock_aspect_ratio");
    enum class Completion { MouseRelease, ToolbarShortcut, MoveThenRelease, ReleaseThenShortcut };
    struct Gesture {
        bool marquee;
        bool constrained;
        Completion completion;
    };
    const Gesture gestures[] = {
        {false, true, Completion::MouseRelease},
        {true, true, Completion::MouseRelease},
        {false, true, Completion::ToolbarShortcut},
        {true, true, Completion::ToolbarShortcut},
        {false, true, Completion::MoveThenRelease},
        {true, true, Completion::MoveThenRelease},
        {false, true, Completion::ReleaseThenShortcut},
        {true, true, Completion::ReleaseThenShortcut},
        {false, false, Completion::MouseRelease},
        {true, false, Completion::MouseRelease},
    };
    for (const auto preset :
         {Preset::Free, Preset::Square, Preset::Landscape3x2, Preset::Landscape4x3,
          Preset::Landscape16x9, Preset::Landscape16x10, Preset::Portrait2x3, Preset::Portrait3x4,
          Preset::Portrait9x16, Preset::Portrait10x16}) {
        const QString savedPreset = screenshotSelectionAspectRatioPresetId(preset);
        require(
            configuration.setValues({{ratioKey, savedPreset}, {lockKey, preset != Preset::Free}}),
            "drag fixture must persist its next-capture aspect ratio preference");
        for (const auto& gesture : gestures) {
            ScreenshotCaptureState capture;
            ScreenshotDisplaySession displays;
            CapturedDisplayModel display;
            display.active = true;
            display.physicalRect = QRect(0, 0, 1920, 1080);
            display.logicalRect = display.physicalRect;
            displays.appendDisplay(display);
            ScreenshotGeometryMapper geometry;
            geometry.rebuild(displays);
            ScreenshotSelectionModel selection;
            static_cast<void>(selection.setAspectRatioPreset(preset, {}, 1.0));
            ScreenshotIntelligentSelectionModel intelligent;
            ScreenshotInteractionState interaction;
            QPointF press(100, 100);
            QPointF pointer(220, 150);
            if (gesture.marquee) {
                interaction.enterOverlayVisible(false);
            } else {
                selection.setSelectionRect(QRectF(300, 300, 320, 180));
                static_cast<void>(selection.finalizeAspectRatio(geometry.canvasBounds(), 1.0));
                interaction.confirmSelection();
                press = QPointF(selection.normalizedSelection().right(),
                                selection.normalizedSelection().center().y());
                pointer = press + QPointF(40, 0);
            }
            const Preset expectedPreset =
                gesture.constrained && preset != Preset::Free && preset != Preset::Square
                    ? Preset::Free
                    : preset;
            std::optional<QRectF> committedPreview;
            int confirmations = 0;
            const auto assertCommittedPreview = [&] {
                require(committedPreview.has_value(), "drag must provide a committed preview");
                const QRectF current = selection.normalizedSelection();
                require(qFuzzyCompare(1.0 + current.x(), 1.0 + committedPreview->x()) &&
                            qFuzzyCompare(1.0 + current.y(), 1.0 + committedPreview->y()) &&
                            qFuzzyCompare(1.0 + current.width(), 1.0 + committedPreview->width()) &&
                            qFuzzyCompare(1.0 + current.height(), 1.0 + committedPreview->height()),
                        "confirmation must preserve the completed drag's preview geometry");
                require(selection.aspectRatioPreset() == expectedPreset &&
                            selection.aspectRatioLocked() == (preset != Preset::Free),
                        "overridden presets must become custom locks; matching presets remain");
            };
            ScreenshotOverlayInputActions actions;
            actions.updateOverlayState = [&] {
                if (committedPreview) {
                    assertCommittedPreview();
                }
            };
            actions.showToolbar = assertCommittedPreview;
            actions.selectionConfirmed = [&] {
                // The controller finalizes again after the input handler presents the selection.
                static_cast<void>(selection.finalizeAspectRatio(geometry.canvasBounds(), 1.0));
                assertCommittedPreview();
                ++confirmations;
            };
            ScreenshotOverlayInputHandler handler(
                {capture, interaction, selection, intelligent, geometry, displays, actions});
            if (gesture.constrained) {
                require(handler.activateKeepSelectionAspectRatioShortcut(false),
                        "aspect shortcut must arm before the pointer drag");
            }
            handler.handleMousePress(nullptr, press);
            handler.handleMouseMove(nullptr, pointer);
            require(interaction.dragging(), "pointer fixture must start a selection drag");
            if (gesture.constrained) {
                const QSizeF size = selection.normalizedSelection().size();
                require(qFuzzyCompare(size.width(), size.height()),
                        "the aspect shortcut must preview a square for every preset");
            }
            require(selection.aspectRatioPreset() == preset,
                    "a temporary preview must retain its preset until the drag is committed");
            if (gesture.completion == Completion::MoveThenRelease) {
                require(handler.activateMoveEntireSelectionShortcut(),
                        "whole-selection shortcut must temporarily move the resized rectangle");
                pointer += QPointF(20, 10);
                handler.handleMouseMove(nullptr, pointer);
            } else if (gesture.completion == Completion::ReleaseThenShortcut) {
                require(handler.releaseKeepSelectionAspectRatioShortcut(),
                        "aspect shortcut must release before committing through the toolbar");
            }
            committedPreview = selection.normalizedSelection();
            if (gesture.completion == Completion::ToolbarShortcut ||
                gesture.completion == Completion::ReleaseThenShortcut) {
                require(handler.activateToolbarShortcutForSelection([&] {
                    assertCommittedPreview();
                    return true;
                }),
                        "toolbar commands must commit the displayed selection before activation");
            }
            handler.handleMouseRelease(nullptr, pointer);
            assertCommittedPreview();
            require(confirmations == 1 && !interaction.dragging() && interaction.movingSelection(),
                    "each pointer gesture must confirm exactly once");
            require(configuration.value(ratioKey) == savedPreset &&
                        configuration.value(lockKey).toBool() == (preset != Preset::Free),
                    "temporary aspect overrides must retain the next capture's saved preference");
            selection.beginMoveDrag(selection.normalizedSelection().bottomRight());
            const QRectF nextResize = selection.selectionRectForDrag(
                ScreenshotSelectionDragMode::Right,
                selection.normalizedSelection().bottomRight() + QPointF(10, 0),
                geometry.canvasBounds(), 1.0);
            if (preset != Preset::Free) {
                require(qFuzzyCompare(nextResize.height() / nextResize.width(),
                                      committedPreview->height() / committedPreview->width()),
                        "subsequent resizing must retain the committed preset or custom lock");
                static_cast<void>(selection.setAspectRatioPreset(preset, {}, 1.0));
                selection.setSelectionRect(QRectF(100, 100, 240, 80));
                static_cast<void>(selection.finalizeAspectRatio(geometry.canvasBounds(), 1.0));
                require(selection.aspectRatioPreset() == preset &&
                            qFuzzyCompare(selection.normalizedSelection().height() /
                                              selection.normalizedSelection().width(),
                                          screenshotSelectionAspectRatioHeightOverWidth(preset)),
                        "a later smart-picked rectangle must still apply its remembered preset");
            }
        }
    }
}

void configuredSnapCanBeCancelledWithoutChangingSelectionGeometry() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    for (const QPointF offset :
         {QPointF(160, 110), QPointF(-160, 110), QPointF(160, -110), QPointF(-160, -110)}) {
        for (const bool cancelAfterDrag : {false, true}) {
            ScreenshotCaptureState capture;
            ScreenshotDisplaySession displays;
            CapturedDisplayModel display;
            display.active = true;
            display.physicalRect = QRect(0, 0, 1920, 1080);
            display.logicalRect = display.physicalRect;
            displays.appendDisplay(display);
            ScreenshotGeometryMapper geometry;
            geometry.rebuild(displays);
            ScreenshotSelectionModel selection;
            ScreenshotIntelligentSelectionModel intelligent;
            ScreenshotInteractionState interaction;
            interaction.enterOverlayVisible(false);
            int saves = 0;
            Preset savedPreset = Preset::Free;
            bool savedLock = false;
            ScreenshotOverlayInputActions actions;
            actions.persistSelectionAspectRatioPreference = [&](Preset preset, bool locked) {
                ++saves;
                savedPreset = preset;
                savedLock = locked;
            };
            ScreenshotOverlayInputHandler handler(
                {capture, interaction, selection, intelligent, geometry, displays, actions});
            QWidget shortcutWindow;
            shortcutWindow.show();
            snow_shot::presentation::WindowShortcutManager manager;
            manager.addScopeWindow(&shortcutWindow);
            ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction,
                                                          intelligent, actions);
            const QPointF anchor(400, 400);
            const QPointF pointer = anchor + offset;
            handler.handleMousePress(nullptr, anchor);
            handler.handleMouseMove(nullptr, pointer);
            require(dispatchShortcut(shortcutWindow, Qt::Key_Q) && selection.aspectRatioLocked(),
                    "the first Q press must snap and lock a free marquee");
            static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q));
            if (cancelAfterDrag)
                handler.handleMouseRelease(nullptr, pointer);
            const QRectF snapped = selection.normalizedSelection();
            require(
                dispatchShortcut(shortcutWindow, Qt::Key_Q) && !selection.aspectRatioLocked() &&
                    selection.aspectRatioPreset() == Preset::Free &&
                    selection.normalizedSelection() == snapped && savedPreset == Preset::Free &&
                    !savedLock && saves == 2,
                "a second Q press must clear the snap and saved lock without changing geometry");
            static_cast<void>(dispatchShortcut(shortcutWindow, Qt::Key_Q, Qt::NoModifier, true));
            require(!selection.aspectRatioLocked() && selection.normalizedSelection() == snapped &&
                        saves == 2,
                    "auto-repeat must not snap an unlocked selection again");
            if (!cancelAfterDrag) {
                handler.handleMouseMove(nullptr, pointer);
                require(selection.normalizedSelection() == snapped && saves == 2,
                        "holding Q after unlocking must preserve geometry at the same pointer");
                static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q));
                const QPointF movement(offset.x() > 0 ? 23 : -23, offset.y() > 0 ? 7 : -7);
                handler.handleMouseMove(nullptr, pointer + movement);
                const QRectF free = selection.normalizedSelection();
                require(free.width() == snapped.width() + 23 &&
                            free.height() == snapped.height() + 7 && !selection.aspectRatioLocked(),
                        "an unlocked marquee must continue freely from its current geometry");
                handler.handleMouseRelease(nullptr, pointer + movement);
                require(selection.normalizedSelection() == free && !selection.aspectRatioLocked(),
                        "mouse release must retain the free marquee without restoring its snap");
            } else {
                static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q));
                const QPointF border = snapped.bottomRight();
                handler.handleMousePress(nullptr, border);
                handler.handleMouseMove(nullptr, border + QPointF(23, 7));
                require(selection.normalizedSelection().width() == snapped.width() + 23 &&
                            selection.normalizedSelection().height() == snapped.height() + 7 &&
                            !selection.aspectRatioLocked(),
                        "unlocking an idle selection must allow its next resize to be free");
                handler.handleMouseRelease(nullptr, border + QPointF(23, 7));
            }
        }
    }
}

void configuredSnapArmsBeforeManualSelection() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    enum class Boundary { Drag, KeyRelease, FocusLoss, Reset, SmartClick };
    for (const bool smartSelection : {false, true}) {
        for (const bool armAfterPress : {false, true}) {
            if (!smartSelection && armAfterPress)
                continue;
            for (const auto boundary : {Boundary::Drag, Boundary::KeyRelease, Boundary::FocusLoss,
                                        Boundary::Reset, Boundary::SmartClick}) {
                if (!smartSelection && boundary == Boundary::SmartClick)
                    continue;
                ScreenshotCaptureState capture;
                ScreenshotDisplaySession displays;
                CapturedDisplayModel display;
                display.active = true;
                display.physicalRect = QRect(0, 0, 1920, 1080);
                display.logicalRect = display.physicalRect;
                displays.appendDisplay(display);
                ScreenshotGeometryMapper geometry;
                geometry.rebuild(displays);
                ScreenshotSelectionModel selection;
                ScreenshotIntelligentSelectionModel intelligent;
                intelligent.beginCaptureSession(
                    smartSelection ? snow_shot::SmartSelectionMode::WindowSubElement
                                   : snow_shot::SmartSelectionMode::Disabled);
                const QRectF detected(50, 50, 320, 240);
                if (smartSelection) {
                    selection.setSelectionRect(detected);
                    require(
                        intelligent.applyCanvasHitPath({detected}, geometry.canvasBounds(), 1.0),
                        "prearmed snap fixture must have a smart hover selection");
                }
                ScreenshotInteractionState interaction;
                interaction.enterOverlayVisible(smartSelection);
                int saved = 0;
                int presentations = 0;
                int dragSamples = 0;
                ScreenshotOverlayInputActions actions;
                actions.persistSelectionAspectRatioPreference = [&](Preset, bool) { ++saved; };
                actions.updateOverlayState = [&] { ++presentations; };
                actions.updateColorPickerForSelectionDrag = [&](const QPointF&) { ++dragSamples; };
                ScreenshotOverlayInputHandler handler(
                    {capture, interaction, selection, intelligent, geometry, displays, actions});
                QWidget shortcutWindow;
                shortcutWindow.show();
                snow_shot::presentation::WindowShortcutManager manager;
                manager.addScopeWindow(&shortcutWindow);
                ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction,
                                                              intelligent, actions);
                const QPointF anchor(100, 100);
                if (armAfterPress)
                    handler.handleMousePress(nullptr, anchor);
                const QRectF hover = selection.normalizedSelection();
                require(
                    handler.canActivateSelectionAspectRatioSnapShortcut() &&
                        dispatchShortcut(shortcutWindow, Qt::Key_Q),
                    "Q must arm before the manual marquee starts, including a pending smart press");
                require(selection.normalizedSelection() == hover &&
                            selection.aspectRatioPreset() == Preset::Free && saved == 0 &&
                            presentations == 0 && dragSamples == 0 && !interaction.dragging(),
                        "arming Q must preserve smart hover geometry without saving or sampling a "
                        "drag");
                switch (boundary) {
                case Boundary::KeyRelease:
                    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q),
                            "the armed snap key must release before dragging");
                    break;
                case Boundary::FocusLoss: {
                    QEvent deactivate(QEvent::WindowDeactivate);
                    QCoreApplication::sendEvent(&shortcutWindow, &deactivate);
                    break;
                }
                case Boundary::Reset:
                    handler.resetTransientShortcuts();
                    break;
                case Boundary::Drag:
                case Boundary::SmartClick:
                    break;
                }
                if (!armAfterPress)
                    handler.handleMousePress(nullptr, anchor);
                if (boundary == Boundary::SmartClick) {
                    handler.handleMouseRelease(nullptr, anchor);
                    require(interaction.movingSelection() &&
                                selection.normalizedSelection() == detected && saved == 0 &&
                                !selection.aspectRatioLocked() && dragSamples == 0,
                            "a smart click with Q armed must confirm the detected frame unchanged");
                    const QPointF border(detected.center().x(), detected.bottom());
                    handler.handleMousePress(nullptr, border);
                    handler.handleMouseMove(nullptr, border + QPointF(0, 120));
                    require(saved == 0 && !selection.aspectRatioLocked(),
                            "Q held through smart confirmation must not snap the next resize");
                    handler.handleMouseRelease(nullptr, border + QPointF(0, 120));
                    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q));
                    continue;
                }
                const QPointF firstPointer(250, 200);
                handler.handleMouseMove(nullptr, firstPointer);
                require(interaction.dragging() &&
                            interaction.dragMode() == ScreenshotSelectionDragMode::Marquee,
                        "crossing the smart threshold must enter a manual marquee");
                if (boundary == Boundary::Drag) {
                    require(selection.aspectRatioPreset() == Preset::Landscape3x2 && saved == 1 &&
                                selection.aspectRatioLocked() &&
                                selection.normalizedSelection().topLeft() == anchor &&
                                qFuzzyCompare(selection.normalizedSelection().height() /
                                                  selection.normalizedSelection().width(),
                                              2.0 / 3.0),
                            "prearmed Q must snap the first usable marquee at its original anchor");
                    static_cast<void>(
                        dispatchShortcut(shortcutWindow, Qt::Key_Q, Qt::NoModifier, true));
                    require(selection.aspectRatioLocked() && saved == 1,
                            "auto-repeat must not unlock a snap armed before dragging");
                    handler.handleMouseMove(nullptr, QPointF(250, 370));
                    require(selection.aspectRatioPreset() == Preset::Portrait9x16 && saved == 2,
                            "prearmed Q must keep tracking the nearest ratio while held");
                    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q),
                            "prearmed Q must release during the manual drag");
                    handler.handleMouseMove(nullptr, QPointF(350, 300));
                    require(selection.aspectRatioPreset() == Preset::Portrait9x16 && saved == 2,
                            "Q release must retain the last ratio through the manual drag");
                    handler.handleMouseRelease(nullptr, QPointF(350, 300));
                    require(interaction.movingSelection() && selection.aspectRatioLocked() &&
                                selection.aspectRatioPreset() == Preset::Portrait9x16,
                            "confirmation must retain the ratio snapped by a prearmed key");
                } else {
                    require(
                        selection.normalizedSelection() == QRectF(100, 100, 151, 101) &&
                            selection.aspectRatioPreset() == Preset::Free && saved == 0 &&
                            !selection.aspectRatioLocked(),
                        "cancelling prearmed Q must leave the inclusive pointer-cell marquee free");
                    handler.handleMouseRelease(nullptr, firstPointer);
                    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q));
                }
            }
        }
    }
}

void configuredSnapTracksPresetsAndPersistsSelectionRatio() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const QString ratioKey = QStringLiteral("screenshot_selection/aspect_ratio");
    const QString lockKey = QStringLiteral("screenshot_selection/lock_aspect_ratio");
    require(configuration.setValues({{ratioKey, QStringLiteral("free")}, {lockKey, false}}),
            "snap fixture must begin with a free selection");

    ScreenshotCaptureState capture;
    ScreenshotDisplaySession displays;
    CapturedDisplayModel display;
    display.active = true;
    display.physicalRect = QRect(0, 0, 1920, 1080);
    display.logicalRect = display.physicalRect;
    displays.appendDisplay(display);
    ScreenshotGeometryMapper geometry;
    geometry.rebuild(displays);
    ScreenshotSelectionModel selection;
    ScreenshotIntelligentSelectionModel intelligent;
    ScreenshotInteractionState interaction;
    interaction.enterOverlayVisible(false);
    int saved = 0;
    int confirmed = 0;
    ScreenshotOverlayInputActions actions;
    actions.persistSelectionAspectRatioPreference = [&](Preset preset, bool locked) {
        ++saved;
        require(configuration.setValues({{ratioKey, screenshotSelectionAspectRatioPresetId(preset)},
                                         {lockKey, locked}}),
                "snap must write the actual aspect ratio preference immediately");
    };
    actions.selectionConfirmed = [&] { ++confirmed; };
    ScreenshotOverlayInputHandler handler(
        {capture, interaction, selection, intelligent, geometry, displays, actions});
    QWidget shortcutWindow;
    shortcutWindow.show();
    snow_shot::presentation::WindowShortcutManager manager;
    manager.addScopeWindow(&shortcutWindow);
    ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction, intelligent,
                                                  actions);

    require(dispatchShortcut(shortcutWindow, Qt::Key_Q) &&
                handler.canActivateSelectionAspectRatioSnapShortcut(),
            "Q must arm snapping before a rectangular marquee starts");
    require(configuration.value(ratioKey) == QStringLiteral("free") && saved == 0,
            "Q before a drag must leave an idle selection preference untouched");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q),
            "releasing the prearmed snap key must cancel its pending gesture");
    handler.handleMousePress(nullptr, QPointF(100, 100));
    handler.handleMouseMove(nullptr, QPointF(260, 200));
    require(
        selection.aspectRatioPreset() == Preset::Free && saved == 0 &&
            !dispatchShortcut(shortcutWindow, Qt::Key_Q, Qt::NoModifier, true),
        "Q released before the drag must not start snapping on pointer movement or auto-repeat");
    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q));
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Control, Qt::ControlModifier) && saved == 0,
            "starting a Ctrl or Command chord during a drag must not snap or save a ratio");
    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Control));
    require(dispatchShortcut(shortcutWindow, Qt::Key_Q),
            "Q must snap a rectangular marquee already being adjusted");
    require(selection.aspectRatioPreset() == Preset::Landscape16x10 &&
                qFuzzyCompare(selection.normalizedSelection().height() /
                                  selection.normalizedSelection().width(),
                              10.0 / 16.0) &&
                configuration.value(ratioKey) == QStringLiteral("16:10") && saved == 1,
            "the unconstrained pointer ratio must choose and save its nearest preset immediately");
    handler.handleMouseMove(nullptr, QPointF(250, 350));
    require(selection.aspectRatioPreset() == Preset::Portrait10x16 &&
                configuration.value(ratioKey) == QStringLiteral("10:16") && saved == 2,
            "a held Q must track a changing nearest preset without repeated writes");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q),
            "releasing Q must stop target tracking");
    handler.handleMouseMove(nullptr, QPointF(350, 300));
    require(selection.aspectRatioPreset() == Preset::Portrait10x16 && saved == 2 &&
                qFuzzyCompare(selection.normalizedSelection().height() /
                                  selection.normalizedSelection().width(),
                              16.0 / 10.0),
            "releasing Q must keep the last snapped ratio through the rest of the drag");
    handler.handleMouseRelease(nullptr, QPointF(350, 300));
    require(confirmed == 1 && selection.aspectRatioPreset() == Preset::Portrait10x16 &&
                configuration.value(ratioKey) == QStringLiteral("10:16") &&
                configuration.value(lockKey).toBool(),
            "confirmation must preserve the selected snap and saved lock");

    interaction.enterOverlayVisible(false);
    selection.clearSelection();
    static_cast<void>(selection.setAspectRatioLockEnabled(false, 1.0));
    require(handler.activateKeepSelectionAspectRatioShortcut(false),
            "Shift must arm before the competing marquee drag");
    handler.handleMousePress(nullptr, QPointF(100, 100));
    handler.handleMouseMove(nullptr, QPointF(180, 240));
    require(qFuzzyCompare(selection.normalizedSelection().width(),
                          selection.normalizedSelection().height()),
            "Shift must initially preview a square");
    require(dispatchShortcut(shortcutWindow, Qt::Key_Q, Qt::ShiftModifier),
            "Q pressed mid-drag must activate snapping");
    require(selection.aspectRatioPreset() == Preset::Portrait9x16 &&
                !qFuzzyCompare(selection.normalizedSelection().width(),
                               selection.normalizedSelection().height()),
            "Q must supersede Shift using the unconstrained current gesture");
    handler.handleMouseMove(nullptr, QPointF(280, 200));
    require(selection.aspectRatioPreset() == Preset::Landscape16x9 &&
                configuration.value(ratioKey) == QStringLiteral("16:9"),
            "Q plus Shift must continue tracking the nearest preset");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q, Qt::ShiftModifier),
            "Q release must preserve the last target even while Shift remains held");
    require(handler.activateToolbarShortcutForSelection(
                [&] { return selection.aspectRatioPreset() == Preset::Landscape16x9; }),
            "toolbar confirmation must see the snapped ratio before command activation");
    handler.handleMouseRelease(nullptr, QPointF(280, 200));
    require(confirmed == 2 && selection.aspectRatioPreset() == Preset::Landscape16x9 &&
                configuration.value(ratioKey) == QStringLiteral("16:9"),
            "toolbar confirmation must retain the final snapped preference");

    const int savesBeforeMove = saved;
    require(handler.activateMoveEntireSelectionShortcut(),
            "the whole-selection modifier must arm for the move-only check");
    const QPointF center = selection.normalizedSelection().center();
    handler.handleMousePress(nullptr, center);
    require(interaction.dragging() && interaction.dragMode() == ScreenshotSelectionDragMode::All,
            "the retained rectangle must start a whole-selection move");
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Q) &&
                !handler.activateSelectionAspectRatioSnapShortcut(),
            "Q must not arm snapping during a whole-selection move");
    handler.handleMouseMove(nullptr, center + QPointF(20, 10));
    require(saved == savesBeforeMove && configuration.value(ratioKey) == QStringLiteral("16:9"),
            "a whole-selection move must not choose or persist another snap preset");
    handler.handleMouseRelease(nullptr, center + QPointF(20, 10));
    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q));
    require(handler.releaseMoveEntireSelectionShortcut(),
            "move-only modifiers must release after the gesture");

    interaction.enterOverlayVisible(false);
    selection.setRegionType(ScreenshotRegionType::Polyline);
    require(!handler.activateSelectionAspectRatioSnapShortcut(),
            "nonrectangular region input must not arm Q snapping");
    selection.setRegionType(ScreenshotRegionType::Rectangle);
    selection.beginRegionOperation(ScreenshotSelectionModel::RegionOperation::Add);
    require(!handler.activateSelectionAspectRatioSnapShortcut(),
            "Boolean region operations must not arm Q snapping");
    selection.cancelRegionOperation();

    handler.resetTransientShortcuts();
    selection.clearSelection();
    static_cast<void>(selection.setAspectRatioLockEnabled(false, 1.0));
    const QString snapId = QStringLiteral("selection_aspect_ratio_snap");
    storage::ScreenshotShortcutSettings shortcutSettings;
    const QString moveId = QStringLiteral("move_entire_selection");
    const auto originalMove = shortcutSettings.moveEntireSelection();
    require(shortcutSettings.setShortcuts(snapId, {QStringLiteral("Ctrl+G")}) &&
                shortcutSettings.setShortcuts(moveId, {QStringLiteral("G")}),
            "configure overlapping snap and move gestures");
    require(dispatchShortcut(shortcutWindow, Qt::Key_G, Qt::ControlModifier | Qt::ShiftModifier) &&
                dispatchShortcutRelease(shortcutWindow, Qt::Key_G),
            "inactive multi-region and external drag modifiers must not block shifted snap");
    require(shortcutSettings.setShortcuts(moveId, originalMove), "restore the move shortcut");
    require(
        shortcutSettings.setShortcuts(snapId, {QStringLiteral("G"), QStringLiteral("Ctrl+Alt+G")}),
        "snap must support two configured shortcuts through the settings adapter");
    require(dispatchShortcut(shortcutWindow, Qt::Key_G),
            "a custom snap key must also arm before adjustment");
    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_G));
    handler.handleMousePress(nullptr, QPointF(100, 100));
    handler.handleMouseMove(nullptr, QPointF(250, 200));
    const int savesBeforeRemappedSnap = saved;
    require(!dispatchShortcut(shortcutWindow, Qt::Key_Q) && saved == savesBeforeRemappedSnap,
            "remapping snap must immediately disable the Q default");
    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q));
    require(dispatchShortcut(shortcutWindow, Qt::Key_G) &&
                selection.aspectRatioPreset() == Preset::Landscape3x2 &&
                saved == savesBeforeRemappedSnap + 1,
            "the remapped key must snap an active adjustment without recreating the controller");
    require(dispatchShortcutRelease(shortcutWindow, Qt::Key_G),
            "the remapped snap key must release normally");
    handler.handleMouseMove(nullptr, QPointF(250, 350));
    const QRectF remappedPreview = selection.normalizedSelection();
    require(dispatchShortcut(shortcutWindow, Qt::Key_G, Qt::ControlModifier | Qt::AltModifier) &&
                !selection.aspectRatioLocked() &&
                selection.normalizedSelection() == remappedPreview &&
                configuration.value(ratioKey) == QStringLiteral("free") &&
                !configuration.value(lockKey).toBool(),
            "the secondary configured chord must also cancel snapping during adjustment");
    static_cast<void>(
        dispatchShortcutRelease(shortcutWindow, Qt::Key_G, Qt::ControlModifier | Qt::AltModifier));
    require(dispatchShortcut(shortcutWindow, Qt::Key_G, Qt::ControlModifier | Qt::AltModifier) &&
                selection.aspectRatioPreset() == Preset::Landscape3x2,
            "the secondary configured chord must snap again after unlocking");
    QEvent deactivate(QEvent::WindowDeactivate);
    QCoreApplication::sendEvent(&shortcutWindow, &deactivate);
    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_G));
    const int savesBeforeCancelledHold = saved;
    handler.handleMouseMove(nullptr, QPointF(350, 300));
    require(saved == savesBeforeCancelledHold &&
                selection.aspectRatioPreset() == Preset::Landscape3x2,
            "focus loss must stop snap tracking while retaining the last selected ratio");
    handler.handleMouseRelease(nullptr, QPointF(350, 300));
    const QRectF confirmedSnap = selection.normalizedSelection();
    require(dispatchShortcut(shortcutWindow, Qt::Key_G) && !selection.aspectRatioLocked() &&
                selection.normalizedSelection() == confirmedSnap,
            "the remapped key must cancel a snap after adjustment ends");
    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_G));

    QPointF heldKeyBorder = selection.normalizedSelection().bottomLeft() +
                            QPointF(selection.normalizedSelection().width() / 2.0, 0);
    handler.handleMousePress(nullptr, heldKeyBorder);
    require(dispatchShortcut(shortcutWindow, Qt::Key_G),
            "a fresh snap press must activate during a border adjustment");
    handler.handleMouseRelease(nullptr, heldKeyBorder);
    const int savesAfterFinishedDrag = saved;
    heldKeyBorder = selection.normalizedSelection().bottomLeft() +
                    QPointF(selection.normalizedSelection().width() / 2.0, 0);
    handler.handleMousePress(nullptr, heldKeyBorder);
    handler.handleMouseMove(nullptr, heldKeyBorder + QPointF(0, 200));
    require(saved == savesAfterFinishedDrag,
            "a snap key held past mouse release must not track ratios in the next adjustment");
    static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_G));
    handler.handleMouseRelease(nullptr, heldKeyBorder + QPointF(0, 200));

    require(shortcutSettings.setShortcuts(snapId, {}), "snap shortcuts must support disabling");
    const QPointF bottom = selection.normalizedSelection().bottomLeft() +
                           QPointF(selection.normalizedSelection().width() / 2.0, 0);
    handler.handleMousePress(nullptr, bottom);
    require(handler.canActivateSelectionAspectRatioSnapShortcut() &&
                !dispatchShortcut(shortcutWindow, Qt::Key_G) &&
                !dispatchShortcut(shortcutWindow, Qt::Key_Q),
            "clearing the configured shortcuts must disable snapping even during resizing");
    handler.handleMouseRelease(nullptr, bottom);
    require(shortcutSettings.setShortcuts(snapId, {QStringLiteral("Q")}),
            "restore the default snap shortcut for subsequent fixtures");
}

void configuredSnapBorderResizePreservesDrivenEdge() {
    using Preset = ScreenshotSelectionAspectRatioPreset;
    auto& configuration = storage::ApplicationStorage::instance().configuration();
    const QString ratioKey = QStringLiteral("screenshot_selection/aspect_ratio");
    const QString lockKey = QStringLiteral("screenshot_selection/lock_aspect_ratio");
    for (const bool followPosition : {false, true}) {
        require(storage::ScreenshotSettings().setSelectionResizeMode(
                    followPosition ? QStringLiteral("follow_mouse_position")
                                   : QStringLiteral("follow_mouse_movement")),
                "border snap fixture must select its grab behavior");
        for (const bool snapAtPress : {false, true}) {
            require(configuration.setValues({{ratioKey, QStringLiteral("free")}, {lockKey, false}}),
                    "border snap fixture must begin with an unlocked selection");
            ScreenshotCaptureState capture;
            ScreenshotDisplaySession displays;
            CapturedDisplayModel display;
            display.active = true;
            display.physicalRect = QRect(0, 0, 1920, 1080);
            display.logicalRect = display.physicalRect;
            displays.appendDisplay(display);
            ScreenshotGeometryMapper geometry;
            geometry.rebuild(displays);
            ScreenshotSelectionModel selection;
            selection.setSelectionRect(QRectF(100, 100, 150, 100));
            ScreenshotIntelligentSelectionModel intelligent;
            ScreenshotInteractionState interaction;
            interaction.confirmSelection();
            int saved = 0;
            int confirmed = 0;
            ScreenshotOverlayInputActions actions;
            actions.persistSelectionAspectRatioPreference = [&](Preset preset, bool locked) {
                ++saved;
                require(configuration.setValues(
                            {{ratioKey, screenshotSelectionAspectRatioPresetId(preset)},
                             {lockKey, locked}}),
                        "border snapping must persist the chosen ratio");
            };
            actions.selectionConfirmed = [&] { ++confirmed; };
            ScreenshotOverlayInputHandler handler(
                {capture, interaction, selection, intelligent, geometry, displays, actions});
            QWidget shortcutWindow;
            shortcutWindow.show();
            snow_shot::presentation::WindowShortcutManager manager;
            manager.addScopeWindow(&shortcutWindow);
            ScreenshotOverlayShortcutController shortcuts(manager, handler, interaction,
                                                          intelligent, actions);
            handler.handleMousePress(nullptr, QPointF(175, 200));
            require(interaction.dragMode() == ScreenshotSelectionDragMode::Bottom,
                    "the bottom border must start a vertical resize");
            if (snapAtPress) {
                require(dispatchShortcut(shortcutWindow, Qt::Key_Q),
                        "Q must snap after the border drag starts");
                // The initial 3:2 snap is a separate preference change.
                require(saved == 1, "snapping at mouse-down must save the initial ratio");
                saved = 0;
            }
            handler.handleMouseMove(nullptr, QPointF(175, 250));
            if (!snapAtPress)
                require(dispatchShortcut(shortcutWindow, Qt::Key_Q),
                        "Q must snap an in-progress border drag");
            const qreal grabbedCellOffset = followPosition ? 1.0 : 0.0;
            const QRectF square = selection.normalizedSelection();
            require(selection.aspectRatioPreset() == Preset::Square && square.top() == 100 &&
                        square.center().x() == 175 && square.bottom() == 250 + grabbedCellOffset &&
                        square.width() == square.height(),
                    "a square snap must preserve the dragged bottom edge and opposite anchor");
            handler.handleMouseMove(nullptr, QPointF(175, 300));
            require(selection.aspectRatioPreset() == Preset::Portrait3x4 && saved == 2 &&
                        selection.normalizedSelection().bottom() == 300 + grabbedCellOffset &&
                        selection.pixelSelection().bottom() + 1 == 300 + grabbedCellOffset &&
                        configuration.value(ratioKey) == QStringLiteral("3:4"),
                    "changing the nearest ratio must keep the bottom border on the pointer");
            require(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q),
                    "Q must release during a border drag");
            handler.handleMouseMove(nullptr, QPointF(175, 350));
            const QRectF preview = selection.normalizedSelection();
            require(selection.aspectRatioPreset() == Preset::Portrait3x4 && saved == 2 &&
                        preview.top() == 100 && preview.center().x() == 175 &&
                        preview.bottom() == 350 + grabbedCellOffset &&
                        selection.pixelSelection().bottom() + 1 == 350 + grabbedCellOffset &&
                        qFuzzyCompare(preview.height() / preview.width(), 4.0 / 3.0),
                    "Q release must retain the snapped ratio while the border follows the pointer");
            handler.handleMouseRelease(nullptr, QPointF(175, 350));
            require(confirmed == 1 && selection.normalizedSelection() == preview &&
                        selection.aspectRatioPreset() == Preset::Portrait3x4 &&
                        configuration.value(lockKey).toBool(),
                    "confirmation must preserve the border snap preview and persisted lock");

            const QPointF border(preview.center().x(), preview.bottom());
            handler.handleMousePress(nullptr, border);
            const QPointF pointer = border + QPointF(0, 10);
            handler.handleMouseMove(nullptr, pointer);
            const QRectF beforeUnlock = selection.normalizedSelection();
            require(dispatchShortcut(shortcutWindow, Qt::Key_Q) && !selection.aspectRatioLocked() &&
                        selection.normalizedSelection() == beforeUnlock &&
                        configuration.value(ratioKey) == QStringLiteral("free") &&
                        !configuration.value(lockKey).toBool(),
                    "Q during a later border resize must clear its lock without moving the border");
            handler.handleMouseMove(nullptr, pointer);
            require(selection.normalizedSelection() == beforeUnlock,
                    "an unlocked border must remain stable when the pointer has not moved");
            static_cast<void>(dispatchShortcutRelease(shortcutWindow, Qt::Key_Q));
            handler.handleMouseMove(nullptr, pointer + QPointF(0, 20));
            const QRectF free = selection.normalizedSelection();
            require(free.width() == beforeUnlock.width() &&
                        free.height() == beforeUnlock.height() + 20 &&
                        free.topLeft() == beforeUnlock.topLeft(),
                    "free border resizing must change only the dragged edge after unlocking");
            handler.handleMouseRelease(nullptr, pointer + QPointF(0, 20));
            require(
                confirmed == 2 && selection.normalizedSelection() == free &&
                    !selection.aspectRatioLocked() && saved == 3,
                "border resize confirmation must preserve the unlocked selection and preference");
        }
    }
    require(storage::ScreenshotSettings().setSelectionResizeMode(
                QStringLiteral("follow_mouse_movement")),
            "restore movement-follow resizing after the border snap fixture");
}

int main(int argc, char** argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication application(argc, argv);
    if (QCoreApplication::arguments().contains(QStringLiteral("--selection-aspect-ratio-only"))) {
        QTemporaryDir temporary;
        require(temporary.isValid(), "temporary settings directory unavailable");
        auto& appStorage = storage::ApplicationStorage::instance();
        appStorage.shutdown();
        require(appStorage
                    .initialize({temporary.filePath(QStringLiteral("bin")),
                                 temporary.filePath(QStringLiteral("settings")), 0})
                    .success,
                "initialize isolated aspect ratio settings");
        rememberedRatioNormalizesSmartPicksBeforePresentation();
        rectangularRegionEditsPreserveExactGeometryWithRememberedRatio();
        aspectRatioDragConfirmationPreservesPreview();
        configuredSnapCanBeCancelledWithoutChangingSelectionGeometry();
        configuredSnapArmsBeforeManualSelection();
        configuredSnapTracksPresetsAndPersistsSelectionRatio();
        configuredSnapBorderResizePreservesDrivenEdge();
        appStorage.shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--canvas-color-sampling-only"))) {
        canvasColorSamplingConsumesOneCanvasClick();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--selection-border-resize-only"))) {
        QTemporaryDir temporary;
        require(temporary.isValid(), "temporary settings directory unavailable");
        auto& appStorage = storage::ApplicationStorage::instance();
        appStorage.shutdown();
        require(appStorage
                    .initialize({QDir(temporary.path()).filePath(QStringLiteral("bin")),
                                 QDir(temporary.path()).filePath(QStringLiteral("settings")), 0})
                    .success,
                "initialize isolated quick selection settings");
        quickSelectionModificationControlsBorderResize();
        nonMoveToolPermanentlySwitchesForSelectionResize();
        selectionBorderResizeFollowsToolMode();
        appStorage.shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--selection-input-only"))) {
        moveToolResizesSelectionFromOutsidePress();
        moveToolResizesSingleRectangleRegionFromOutsidePress();
        moveToolClearsMultiRectangleForOutsideRecreation();
        manualSelectionUsesSharedMarqueeTransaction();
        manualSelectionCanMoveExistingSelection();
        moveToolModificationLeavesConfirmedStageUntilRelease();
        nonMoveToolPermanentlySwitchesForSelectionResize();
        selectionBorderResizeFollowsToolMode();
        return 0;
    }
    QTemporaryDir temporary;
    require(temporary.isValid(), "temporary directory unavailable");
    storage::ApplicationStorage::instance().shutdown();
    const storage::StorageInitializationOptions storageOptions{
        QDir(temporary.path()).filePath(QStringLiteral("bin")),
        QDir(temporary.path()).filePath(QStringLiteral("settings")),
        0,
    };
    require(storage::ApplicationStorage::instance().initialize(storageOptions).success,
            "failed to initialize isolated shortcut settings");
    if (QCoreApplication::arguments().contains(QStringLiteral("--right-click-reselection-only"))) {
        rightClickReselectionTests();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(
            QStringLiteral("--global-screenshot-shortcuts-only"))) {
        globalScreenshotShortcutsUseCurrentSelection();
        rejectedGlobalScreenshotShortcutsPreserveSession();
        unrelatedGlobalShortcutsLeaveScreenshotToolsUntouched();
        globalCompletionShortcutsDoNotReopenCapture();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--cursor-shortcuts-only"))) {
        heldCursorMovementShortcutsCombineDirections();
        cursorMovementShortcutsAreIndependentOfActiveTool();
        cursorMovementEligibilityFollowsInteractionState();
        intelligentSelectionSupportsCursorMovementShortcuts();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--eraser-wheel-only"))) {
        eraserWheelUsesBrushCreationWidthOnly();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--smart-selection-wheel-only"))) {
        smartSelectionWheelAccumulatesMovement();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--smart-selection-press-only"))) {
        smartPressSurvivesLateSelectorCallbacks();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    auto metadataLifecycle = [&]() {
        const QDir root(temporary.path());
        idlePublicationsReconcileRepositoryLimits(root.filePath(QStringLiteral("metadata-limits")));
        rejectedPublicationsPreservePendingMetadata(
            root.filePath(QStringLiteral("metadata-pending")));
        failedPublicationsReleaseMetadata(root.filePath(QStringLiteral("metadata-failures")));
        historyDestructionDiscardsQueuedCompletion(
            root.filePath(QStringLiteral("metadata-shutdown")));
        historyNavigationSurvivesIdlePublication(
            root.filePath(QStringLiteral("metadata-navigation-pruned")), 1);
        historyNavigationSurvivesIdlePublication(
            root.filePath(QStringLiteral("metadata-navigation-retained")), 3);
        explicitNavigationRetriesUnreadableFavorites(
            root.filePath(QStringLiteral("favorite-retry")));
        storageClearPreservesHistoryLiveEndpoint();
        removedHistoryRecordRemainsADetachedSnapshot();
    };
    if (QCoreApplication::arguments().contains(
            QStringLiteral("--history-metadata-lifecycle-only"))) {
        metadataLifecycle();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--history-worker-lifecycle-only"))) {
        validationWorkersRetireAndRestart();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--mcp-transient-only"))) {
        transientMcpDocumentPreservesUndoAndSources(temporary.path());
        scaledMcpDocumentSurvivesHistory(temporary.filePath(QStringLiteral("scaled")));
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--independent-regions-only"))) {
        individualRegionSnapInput();
        independentRegionInputAndShortcuts();
        duplicatedRegionsUseDisplayCoordinates();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--region-shapes-only"))) {
        rectangularRegionOperationsUseSmartSelection();
        customRegionInputTransactions();
        freehandRegionSuppressesSlowJitter();
        regionOperationsUseMarqueeAndRestoreOnCancel();
        complexRegionsMoveFromTheirBoundingRectangle();
        customRegionsMoveDuringManualSelection();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--previous-selection-only"))) {
        previousSelectionShortcutUsesSharedConfirmation();
        selectionHistoryShortcutsKeepShiftContextAndConfiguration(
            QDir(temporary.path()).filePath(QStringLiteral("selection-history-shortcuts")));
        selectionHistoryBrowserTests(
            QDir(temporary.path()).filePath(QStringLiteral("selection-browser")));
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--select-all-screens-only"))) {
        selectAllShortcutSelectsCurrentScreenThenDesktop();
        selectAllShortcutWithSingleScreen();
        selectAllShortcutHandsConfirmedRegionToPendingRecording();
        pendingSelectionCommandsDoNotPresentRetiredCaptures();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    regionOperationsUseMarqueeAndRestoreOnCancel();
    if (QCoreApplication::arguments().contains(QStringLiteral("--completion-gestures-only"))) {
        completionGesturesUseSharedEligibilityAcrossTools();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--direct-capture-only"))) {
        directCaptureRetainsTheWholeDesktop(
            QDir(temporary.path()).filePath(QStringLiteral("desktop")));
        explicitHistoryEditSeesExternalPublications(
            QDir(temporary.path()).filePath(QStringLiteral("external")));
        directCaptureHistoryPreservesSelectionRegions(temporary.path());
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(
            QStringLiteral("--intelligent-selection-target-shortcut-only"))) {
        configuredSelectionShortcutsRouteTabHistoryAndColorActions(true);
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(
            QStringLiteral("--intelligent-selection-cursor-shortcut-only"))) {
        intelligentSelectionSupportsCursorMovementShortcuts();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(
            QStringLiteral("--shortcut-exit-confirmation-only"))) {
        shortcutExitConfirmationGatesCancellation();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--shortcut-input-only"))) {
        historyKeysOnlyWorkDuringSelectionStates();
        selectAllShortcutSelectsCurrentScreenThenDesktop();
        selectAllShortcutWithSingleScreen();
        selectAllShortcutHandsConfirmedRegionToPendingRecording();
        previousSelectionShortcutUsesSharedConfirmation();
        selectionHistoryShortcutsKeepShiftContextAndConfiguration(
            QDir(temporary.path()).filePath(QStringLiteral("selection-history-shortcuts")));
        startupInputWaitsForRevealAndIgnoresSyntheticEvents();
#ifdef Q_OS_MACOS
        standardCloseExitsScreenshotSession();
#endif
        shortcutExitConfirmationGatesCancellation();
        rightClickSeparatesDismissalFromSelectionChanges();
        areaTypesExitFromPreselectionButKeepDraftCancellation();
        scrollingCaptureRoutesEveryToolbarShortcut();
        externalSelectionSupportsHeldShortcuts();
        colorCopyEndsCaptureOnlyAfterSuccessfulCopy();
        sharedShiftShortcutChoosesResizeOrColorFormat();
        configuredSelectionShortcutsRouteTabHistoryAndColorActions();
        guideToggleShortcutFollowsSessionInputAndRemapping();
        intelligentSelectionSupportsCursorMovementShortcuts();
        cursorMovementEligibilityFollowsInteractionState();
        heldCursorMovementShortcutsCombineDirections();
        cursorMovementShortcutsAreIndependentOfActiveTool();
        screenshotTextEditingTakesPriorityOverCancelShortcut();
        screenshotEnterRespectsExplicitAssignments();
        configuredScreenshotShortcutsControlMoveAndCursorNavigation();
        pinWindowShortcutUsesConfiguredBindings();
        selectionStagesActivateEveryToolbarShortcut();
        toolbarSelectionPreparationRejectsIncompleteRegions();
        explicitToolbarCommandFinishesCanvasResize();
        selectionToolbarCommandsDoNotReopenRetiredCaptures();
        pendingSelectionCommandsDoNotPresentRetiredCaptures();
        storage::ApplicationStorage::instance().shutdown();
        return 0;
    }
    selectAllShortcutSelectsCurrentScreenThenDesktop();
    selectAllShortcutWithSingleScreen();
    selectAllShortcutHandsConfirmedRegionToPendingRecording();
    previousSelectionShortcutUsesSharedConfirmation();
    selectionHistoryShortcutsKeepShiftContextAndConfiguration(
        QDir(temporary.path()).filePath(QStringLiteral("selection-history-shortcuts")));
    selectionHistoryBrowserTests(
        QDir(temporary.path()).filePath(QStringLiteral("selection-browser")));
    snapshotsRetainTheLiveDesktopGeometry();
    metadataLifecycle();
    validationWorkersRetireAndRestart();
    editorHistoryUsesConfiguredDisplayCompression(
        QDir(temporary.path()).filePath(QStringLiteral("compression")));
    pointHistorySurvivesDisplayRemoval();
    committedSelectionFollowsHistory(
        QDir(temporary.path()).filePath(QStringLiteral("committed-selection")));
    navigationMatchesDisplaysAndRestoresLiveEndpoint(
        QDir(temporary.path()).filePath(QStringLiteral("navigation")));
    directCaptureRetainsTheWholeDesktop(QDir(temporary.path()).filePath(QStringLiteral("desktop")));
    explicitHistoryEditSeesExternalPublications(
        QDir(temporary.path()).filePath(QStringLiteral("external")));
    directCaptureHistoryPreservesSelectionRegions(
        QDir(temporary.path()).filePath(QStringLiteral("direct-images")));
    navigationSharesCanvasCreationStyles(
        QDir(temporary.path()).filePath(QStringLiteral("creation-styles")));
    fullSessionEntriesRemainReadable(
        QDir(temporary.path()).filePath(QStringLiteral("full-session-payload")));
    persistenceAndExactRetentionCutoff(
        QDir(temporary.path()).filePath(QStringLiteral("retention")));
    corruptLazyEntryDoesNotBlockOlderEntries(
        QDir(temporary.path()).filePath(QStringLiteral("corrupt")));
    corruptLazyEntryDoesNotBlockOlderEntries(
        QDir(temporary.path()).filePath(QStringLiteral("corrupt-cursor")), true);
    expiredCurrentEntryCanReturnToConfirmedLiveSelection(
        QDir(temporary.path()).filePath(QStringLiteral("expired-navigation")));
    multipleValidEntriesCanBeTraversed(
        QDir(temporary.path()).filePath(QStringLiteral("multi-entry-navigation")));
    historyKeysOnlyWorkDuringSelectionStates();
    moveToolResizesSelectionFromOutsidePress();
    moveToolResizesSingleRectangleRegionFromOutsidePress();
    moveToolClearsMultiRectangleForOutsideRecreation();
    manualSelectionUsesSharedMarqueeTransaction();
    manualSelectionCanMoveExistingSelection();
    moveToolModificationLeavesConfirmedStageUntilRelease();
    nonMoveToolPermanentlySwitchesForSelectionResize();
    selectionBorderResizeFollowsToolMode();
    rightClickReselectionTests();
    selectionResizeModeAdjustsGrabOffsetAtPress();
    eraserWheelUsesBrushCreationWidthOnly();
    smartSelectionWheelAccumulatesMovement();
    completionGesturesUseSharedEligibilityAcrossTools();
    externalSelectionSupportsHeldShortcuts();
    colorCopyEndsCaptureOnlyAfterSuccessfulCopy();
    sharedShiftShortcutChoosesResizeOrColorFormat();
    configuredSelectionShortcutsRouteTabHistoryAndColorActions();
    guideToggleShortcutFollowsSessionInputAndRemapping();
    intelligentSelectionSupportsCursorMovementShortcuts();
    cursorMovementEligibilityFollowsInteractionState();
    heldCursorMovementShortcutsCombineDirections();
    cursorMovementShortcutsAreIndependentOfActiveTool();
    screenshotTextEditingTakesPriorityOverCancelShortcut();
    screenshotEnterRespectsExplicitAssignments();
    configuredScreenshotShortcutsControlMoveAndCursorNavigation();
    shortcutExitConfirmationGatesCancellation();
    scrollingCaptureRoutesEveryToolbarShortcut();
    pinWindowShortcutUsesConfiguredBindings();
    selectionStagesActivateEveryToolbarShortcut();
    toolbarSelectionPreparationRejectsIncompleteRegions();
    explicitToolbarCommandFinishesCanvasResize();
    selectionToolbarCommandsDoNotReopenRetiredCaptures();
    pendingSelectionCommandsDoNotPresentRetiredCaptures();
    canvasColorSamplingConsumesOneCanvasClick();
    storage::ApplicationStorage::instance().shutdown();
    return 0;
}
