#include "snow_shot/presentation/pinnedwindowselectioncontroller.h"
#include "snow_shot/platform/applicationqos.h"
#include "../pinned/pinnedwindowplatform.h"
#include "snow_shot/presentation/screenshotselectionexportuiservices.h"
#include "snow_shot/presentation/screenshotpinnedtextpreparation.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"

#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "snow_shot/presentation/livewindowsource.h"
#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/screenshothistorytypes.h"
#include "snow_shot/presentation/screenshotselectionpin.h"
#include "snow_shot/presentation/pinnedgeometry.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
#include "snow_shot/presentation/pinnedwindowstackingcoordinator.h"
#include <QScopeGuard>
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotqrrecognitionservice.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "snow_shot/network/snowshotapiclient.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "../pinned/screenshotpinnedrestoregeometry.h"
#include "../pinned/screenshotpintoperfinstrumentation.h"

#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QElapsedTimer>
#include <QHash>
#include <QPalette>
#include <QPointer>
#include <QScreen>
#include <QStringList>
#include <QTimer>
#include <QDataStream>
#include <QJsonDocument>
#include <QUuid>

#include <algorithm>
#include <limits>
#include <optional>

namespace {
void applyPinRuntimeSettings(ScreenshotPinnedWindow::Config* config) {
    if (config == nullptr) {
        return;
    }
    const snow_shot::storage::PinToScreenSettings settings;
    config->mouseWheelZoomMode = settings.mouseWheelZoomMode();
    config->automaticTextRecognition = settings.automaticTextRecognition();
}

void applyPersistence(ScreenshotPinnedWindow::Config* config, const QString& id = {},
                      bool sourceManaged = false) {
    if (config == nullptr) {
        return;
    }
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized()) {
        return;
    }
    config->persistenceId = id.isEmpty() ? QUuid::createUuid().toString(QUuid::WithoutBraces) : id;
    if (id.isEmpty())
        storage.pinnedWindows().reserveCreation(config->persistenceId,
                                                QDateTime::currentDateTimeUtc(), config->groupId);
    config->persistenceWriter =
        [sourceManaged](const snow_shot::storage::PinnedWindowRecord& record) {
            auto& storage = snow_shot::storage::ApplicationStorage::instance();
            if (!storage.configurationDirectory().isEmpty()) {
                static_cast<void>(sourceManaged ? storage.pinnedWindows().updateState(record)
                                                : storage.pinnedWindows().upsertExisting(record));
            }
        };
    config->persistenceRemover = [](const QString& recordId) {
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (!storage.configurationDirectory().isEmpty()) {
            static_cast<void>(storage.pinnedWindows().remove(recordId));
        }
    };
    config->persistenceCloser = [](const snow_shot::storage::PinnedWindowRecord& record) {
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            // For a pin still awaiting its initial save, the closing snapshot
            // carries any pending file bytes to the creation coordinator.
            static_cast<void>(storage.pinnedWindows().updateState(record));
            if (storage.pinnedWindows().markClosedDeferred(record.id).success)
                storage.requestPinnedWindowRetentionCleanup();
        }
    };
    config->replacementPersistenceWriter =
        [](const snow_shot::storage::PinnedWindowRecord& record) {
            using Result = ScreenshotPinnedWindow::ReplacementPersistenceResult;
            auto& storage = snow_shot::storage::ApplicationStorage::instance();
            if (!storage.isInitialized())
                return Result::Failed;
            auto& repository = storage.pinnedWindows();
            if (repository.upsertExisting(record).success)
                return Result::Accepted;
            const auto pending = repository.summary(record.id);
            return pending && pending->pending ? Result::PendingCreation : Result::Failed;
        };
}

screenshot_pinned_restore_geometry::PlacementState
reconcileRestoreState(const snow_shot::storage::PinnedWindowRecord& record, QScreen& target) {
    using namespace snow_shot::presentation;
    QList<PinnedDisplayGeometry> screens;
    for (const QScreen* screen : QGuiApplication::screens()) {
        screens.append(pinnedDisplayGeometry(*screen));
    }
    return screenshot_pinned_restore_geometry::reconcileSavedState(
        {record.placement, record.preThumbnailPlacement, record.hideToTopPlacement},
        pinnedDisplayGeometry(target), screens);
}

QScreen* restoreScreen(const snow_shot::storage::PinnedWindowRecord& record) {
    return snow_shot::presentation::pinnedDisplay(record.placement);
}

} // namespace

class ScreenshotPinnedWindowPool final : public QObject {
  public:
    explicit ScreenshotPinnedWindowPool(QObject* parent = nullptr) : QObject(parent) {}

    ~ScreenshotPinnedWindowPool() override {
        if (m_spare != nullptr) {
            delete m_spare;
            m_spare = nullptr;
        }
    }

    ScreenshotPinnedWindow* acquire(QScreen* screen) {
        if (screen != nullptr) {
            m_targetScreen = screen;
        }
        if (m_suspended) {
            schedulePrewarm(screen);
            return nullptr;
        }

        ScreenshotPinnedWindow* window = m_spare;
        [[maybe_unused]] bool usedSpare = false;
        if (window != nullptr) {
            m_spare = nullptr;
            if (window->prewarm(resolvedTargetScreen())) {
                usedSpare = true;
            } else {
                window->deleteLater();
                window = nullptr;
            }
        }
        if (window == nullptr) {
            const QElapsedTimer timer = [&]() {
                QElapsedTimer value;
                value.start();
                return value;
            }();
            window = new ScreenshotPinnedWindow();
            if (window != nullptr && window->prewarm(resolvedTargetScreen())) {
                SNOW_SHOT_PIN_PERF_COUNTER("shell.construction_ns", timer.nsecsElapsed());
            } else {
                if (window != nullptr) {
                    window->deleteLater();
                    window = nullptr;
                }
            }
        }

        SNOW_SHOT_PIN_PERF_COUNTER(usedSpare ? "shell.hit" : "shell.miss", 1);
        if (window == nullptr) {
            schedulePrewarm(screen);
        }
        return window;
    }

    void prewarm(QScreen* screen) {
        if (screen != nullptr) {
            m_targetScreen = screen;
        }
        if (m_suspended) {
            m_prewarmPending = true;
            return;
        }
        m_prewarmPending = false;
        QScreen* targetScreen = resolvedTargetScreen();
        if (targetScreen == nullptr) {
            return;
        }
        if (m_spare != nullptr) {
            if (m_spare->prewarm(targetScreen)) {
                return;
            }
            m_spare->deleteLater();
            m_spare = nullptr;
        }

        auto* spare = new ScreenshotPinnedWindow();
        if (spare == nullptr || !spare->prewarm(targetScreen)) {
            if (spare != nullptr) {
                spare->deleteLater();
            }
            return;
        }
        m_spare = spare;
    }

    void schedulePrewarm(QScreen* screen) {
        if (m_spare != nullptr) {
            return;
        }
        if (screen != nullptr) {
            m_targetScreen = screen;
        }
        m_prewarmPending = true;
        if (m_suspended || m_prewarmScheduled) {
            return;
        }
        m_prewarmScheduled = true;
        QTimer::singleShot(0, this, snow_shot::runtime::trackRuntimeWork([this]() {
                               m_prewarmScheduled = false;
                               if (!m_suspended && m_prewarmPending && m_spare == nullptr) {
                                   prewarm(m_targetScreen.data());
                               }
                           }));
    }

    void setSuspended(bool suspended) {
        m_suspended = suspended;
        if (!suspended && m_prewarmPending)
            schedulePrewarm(m_targetScreen.data());
    }

  private:
    QScreen* resolvedTargetScreen() const {
        if (m_targetScreen != nullptr) {
            return m_targetScreen.data();
        }
        if (QScreen* cursorScreen = QGuiApplication::screenAt(QCursor::pos())) {
            return cursorScreen;
        }
        return QGuiApplication::primaryScreen();
    }

    QPointer<ScreenshotPinnedWindow> m_spare;
    QPointer<QScreen> m_targetScreen;
    bool m_prewarmScheduled = false;
    // This resource owner retains its own retry/replenishment intent across application pauses.
    bool m_prewarmPending = false;
    bool m_suspended = false;
};

class ScreenshotPendingPinCoordinator final : public QObject {
  public:
    explicit ScreenshotPendingPinCoordinator(std::function<void()> restoreVisible,
                                             QObject* parent = nullptr)
        : QObject(parent), m_restoreVisible(std::move(restoreVisible)) {}
    ~ScreenshotPendingPinCoordinator() override {
        const QStringList persistenceIds = m_transactions.keys();
        for (const QString& persistenceId : persistenceIds) {
            finish(persistenceId);
        }
    }

    void reserve(ScreenshotPinnedWindow* window, const QString& persistenceId,
                 const QString& groupId,
                 snow_shot::presentation::PinnedWindowGroupManager* groupManager,
                 std::shared_ptr<ScreenshotExportArtifact> artifact = {}, QByteArray fileBytes = {},
                 const snow_shot::storage::PinnedSourceIdentity& sourceIdentity = {}) {
        if (persistenceId.isEmpty()) {
            return;
        }
        auto pending = m_transactions.find(persistenceId);
        if (pending == m_transactions.end()) {
            Transaction transaction;
            transaction.snapshot.id = persistenceId;
            transaction.snapshot.groupId = groupId;
            transaction.snapshot.sourceIdentity = sourceIdentity;
            transaction.groupManager = groupManager;
            pending = m_transactions.insert(persistenceId, std::move(transaction));
            if (groupManager != nullptr) {
                groupManager->registerPendingPin(persistenceId, groupId);
                pending->groupDeletionConnection = QObject::connect(
                    groupManager,
                    &snow_shot::presentation::PinnedWindowGroupManager::groupDeletionRequested,
                    this, [this, persistenceId](const QString& deletedGroup) {
                        auto transaction = m_transactions.find(persistenceId);
                        if (transaction == m_transactions.end())
                            return;
                        const QString group = transaction->window ? transaction->window->groupId()
                                                                  : transaction->snapshot.groupId;
                        if (deletedGroup == group) {
                            removePersistedRecord(persistenceId);
                            finish(persistenceId);
                        }
                    });
            }
        }
        pending->snapshot.groupId = groupId;
        pending->artifact = std::move(artifact);
        pending->fileBytes = std::move(fileBytes);
        if (window == nullptr)
            return;
        pending->window = window;
        pending->closingConnection = QObject::connect(
            window, &ScreenshotPinnedWindow::closingForPersistence, this,
            [this, persistenceId](const snow_shot::storage::PinnedWindowRecord& snapshot,
                                  snow_shot::storage::PinnedWindowCloseIntent intent) {
                auto transaction = m_transactions.find(persistenceId);
                if (transaction == m_transactions.end()) {
                    return;
                }
                transaction->snapshot = snapshot;
                transaction->intent = intent;
                if (intent == snow_shot::storage::PinnedWindowCloseIntent::Destroy) {
                    transaction->removed = true;
                    removePersistedRecord(persistenceId);
                    finish(persistenceId);
                }
            });
        pending->destroyedConnection =
            QObject::connect(window, &QObject::destroyed, this, [this, persistenceId]() {
                auto transaction = m_transactions.find(persistenceId);
                if (transaction != m_transactions.end()) {
                    transaction->window = nullptr;
                }
            });
    }

    void updateSnapshot(const QString& persistenceId,
                        const snow_shot::storage::PinnedWindowRecord& snapshot) {
        auto transaction = m_transactions.find(persistenceId);
        if (transaction != m_transactions.end() &&
            transaction->intent == snow_shot::storage::PinnedWindowCloseIntent::Preserve) {
            transaction->snapshot = snapshot;
        }
    }

    snow_shot::storage::PinnedSourceIdentity sourceIdentity(const QString& id) const {
        return m_transactions.value(id).snapshot.sourceIdentity;
    }

    void cancel(const QString& persistenceId) {
        finish(persistenceId);
    }

    ScreenshotImageLoader wrapLoader(const QString& persistenceId, ScreenshotImageLoader loader) {
        const QPointer<ScreenshotPendingPinCoordinator> receiver(this);
        return [receiver, persistenceId, loader = std::move(loader)](
                   QObject*, ScreenshotImageLoadCallback callback) mutable {
            if (receiver.isNull() || !loader) {
                callback({});
                return;
            }
            loader(receiver,
                   [receiver, persistenceId, callback = std::move(callback)](QImage image) mutable {
                       if (receiver.isNull()) {
                           callback({});
                           return;
                       }
                       receiver->completeLoadedImage(persistenceId, image);
                       callback(std::move(image));
                   });
        };
    }

    void completePresentation(const QString& persistenceId, bool success,
                              bool persistOnly = false) {
        auto transaction = m_transactions.find(persistenceId);
        if (transaction == m_transactions.end()) {
            return;
        }
        if ((!success &&
             transaction->intent != snow_shot::storage::PinnedWindowCloseIntent::Close &&
             transaction->intent != snow_shot::storage::PinnedWindowCloseIntent::Hide) ||
            transaction->removed || transaction->artifact == nullptr) {
            finish(persistenceId);
            return;
        }
        if (success) {
            auto& storage = snow_shot::storage::ApplicationStorage::instance();
            if (storage.isInitialized())
                static_cast<void>(storage.pinnedWindows().markCreationPresented(persistenceId));
        }
        if (!transaction->window.isNull() &&
            transaction->intent == snow_shot::storage::PinnedWindowCloseIntent::Preserve)
            transaction->snapshot = transaction->window->persistenceSnapshot();
        if (persistOnly) {
            // Replay a show request or group switch that arrives during persistence.
            transaction->intent = snow_shot::storage::PinnedWindowCloseIntent::Hide;
            transaction->window = nullptr;
        }
        if (transaction->snapshot.animationSource ||
            transaction->snapshot.sourceKind !=
                snow_shot::storage::PinnedWindowSourceKind::ImageData) {
            persistNonImageSource(*transaction);
            if (transaction->intent == snow_shot::storage::PinnedWindowCloseIntent::Close)
                snow_shot::storage::ApplicationStorage::instance()
                    .requestPinnedWindowRetentionCleanup();
            finish(persistenceId);
            return;
        }
        const QPointer<ScreenshotPendingPinCoordinator> receiver(this);
        const std::shared_ptr<ScreenshotExportArtifact> artifact = transaction->artifact;
        const auto compression = snow_shot::storage::ApplicationStorage::instance()
                                     .configuration()
                                     .value(QStringLiteral("pinned_history/compression_level"))
                                     .toString();
        if (!artifact->requestPng(
                this, ScreenshotImageFileService::compressionLevelForKey(compression),
                [receiver, persistenceId](ScreenshotExportEncodingResult result) mutable {
                    if (!receiver.isNull()) {
                        receiver->completePreparedSource(persistenceId, std::move(result));
                    }
                })) {
            qWarning("Pinned source PNG encoding could not be started");
            finish(persistenceId);
        }
    }

  private:
    struct Transaction final {
        QPointer<ScreenshotPinnedWindow> window;
        snow_shot::storage::PinnedWindowRecord snapshot;
        QPointer<snow_shot::presentation::PinnedWindowGroupManager> groupManager;
        std::shared_ptr<ScreenshotExportArtifact> artifact;
        QImage image;
        QByteArray fileBytes;
        QMetaObject::Connection groupDeletionConnection;
        QMetaObject::Connection closingConnection;
        QMetaObject::Connection destroyedConnection;
        bool removed = false;
        snow_shot::storage::PinnedWindowCloseIntent intent =
            snow_shot::storage::PinnedWindowCloseIntent::Preserve;
    };

    static void removePersistedRecord(const QString& persistenceId) {
        if (persistenceId.isEmpty()) {
            return;
        }
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            static_cast<void>(storage.pinnedWindows().remove(persistenceId));
        }
    }

    void persistNonImageSource(Transaction& transaction) {
        if (!transaction.window.isNull() &&
            transaction.intent == snow_shot::storage::PinnedWindowCloseIntent::Preserve) {
            transaction.snapshot = transaction.window->persistenceSnapshot();
        }
        if (transaction.snapshot.id.isEmpty()) {
            return;
        }
        if (transaction.snapshot.sourceKind ==
                snow_shot::storage::PinnedWindowSourceKind::ClipboardImageFile &&
            !transaction.snapshot.animationSource &&
            transaction.snapshot.originalFileBytes.isEmpty()) {
            transaction.snapshot.originalFileBytes = std::move(transaction.fileBytes);
        }
        transaction.snapshot.updatedUtc = QDateTime::currentDateTimeUtc();
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            const auto persisted = storage.pinnedWindows().createReserved(transaction.snapshot);
            if (!persisted.success) {
                reportPersistenceFailure(transaction, persisted.error);
            } else {
                if (transaction.window)
                    transaction.window->acknowledgePersistedFile(transaction.snapshot);
                finishHiddenCreation(transaction);
            }
        }
    }

    static void reportPersistenceFailure(const Transaction& transaction, const QString& error) {
        qWarning("Pinned source persistence failed: %s", qPrintable(error));
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        // An explicit close can cancel the reservation when history is disabled.
        if (transaction.intent == snow_shot::storage::PinnedWindowCloseIntent::Close &&
            storage.isInitialized() && !storage.pinnedWindows().policy().enabled)
            return;
        auto* window = transaction.window.data();
        if (window && window->persistenceId() == transaction.snapshot.id)
            window->initialPersistenceFailed();
        else
            ScreenshotPinnedWindow::showPersistenceFailure();
    }

    void completePreparedSource(const QString& persistenceId,
                                ScreenshotExportEncodingResult result) {
        auto transaction = m_transactions.find(persistenceId);
        if (transaction == m_transactions.end()) {
            return;
        }
        if (!transaction->window.isNull() &&
            transaction->intent == snow_shot::storage::PinnedWindowCloseIntent::Preserve)
            transaction->snapshot = transaction->window->persistenceSnapshot();
        if (!transaction->removed && (transaction->snapshot.animationSource ||
                                      transaction->snapshot.sourceKind !=
                                          snow_shot::storage::PinnedWindowSourceKind::ImageData)) {
            // Content may have been replaced while the initial static source's
            // PNG was being prepared. Persist the live immutable source rather
            // than applying that obsolete encoding to the new content.
            persistNonImageSource(*transaction);
        } else if (!transaction->removed && result.succeeded()) {
            if (transaction->snapshot.image.isNull() && !transaction->image.isNull()) {
                transaction->snapshot.image = transaction->image;
            }
            auto& storage = snow_shot::storage::ApplicationStorage::instance();
            if (storage.isInitialized()) {
                const auto persisted = storage.pinnedWindows().createReserved(
                    transaction->snapshot, std::move(result.image));
                if (!persisted.success) {
                    reportPersistenceFailure(*transaction, persisted.error);
                } else {
                    finishHiddenCreation(*transaction);
                }
            }
        } else if (!result.succeeded()) {
            qWarning("Pinned source PNG encoding failed: %s", qPrintable(result.error));
        }
        if (transaction->intent == snow_shot::storage::PinnedWindowCloseIntent::Close)
            snow_shot::storage::ApplicationStorage::instance()
                .requestPinnedWindowRetentionCleanup();
        finish(persistenceId);
    }

    void finishHiddenCreation(const Transaction& transaction) {
        if (transaction.intent != snow_shot::storage::PinnedWindowCloseIntent::Hide)
            return;
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        auto& repository = storage.pinnedWindows();
        const auto found = repository.summary(transaction.snapshot.id);
        if (!found || found->pending)
            return;
        if (found->ignored)
            storage.requestPinnedWindowRetentionCleanup();
        else if (m_restoreVisible && !found->hidden && found->groupId == repository.activeGroupId())
            m_restoreVisible();
    }

    void completeLoadedImage(const QString& persistenceId, const QImage& image) {
        auto transaction = m_transactions.find(persistenceId);
        if (transaction == m_transactions.end()) {
            return;
        }
        if (!transaction->removed && !image.isNull()) {
            transaction->image = image;
        }
    }

    void finish(const QString& persistenceId) {
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            storage.pinnedWindows().cancelCreation(persistenceId);
        }
        auto transaction = m_transactions.find(persistenceId);
        if (transaction == m_transactions.end()) {
            return;
        }
        QObject::disconnect(transaction->groupDeletionConnection);
        QObject::disconnect(transaction->closingConnection);
        QObject::disconnect(transaction->destroyedConnection);
        const auto groupManager = transaction->groupManager;
        m_transactions.erase(transaction);
        if (!groupManager.isNull()) {
            groupManager->completePendingPin(persistenceId);
        }
    }

    std::function<void()> m_restoreVisible;
    QHash<QString, Transaction> m_transactions;
};

namespace {
bool presentPinnedWindowAndSynchronize(
    ScreenshotPinnedWindowPool* pool, ScreenshotPinnedWindow* window,
    const ScreenshotPinnedWindow::Config& requestedConfig,
    const std::function<void()>& showMainWindowRequested,
    const std::function<void(const ScreenshotPinnedImageSnapshot&)>& imageSplittingRequested,
    const std::function<void(const QString&)>& imageEditingRequested,
    const std::function<void(const ScreenshotPinnedImageSnapshot&)>& imageCompressionRequested,
    const std::function<void(const ScreenshotExportSource&)>& imageEditingSourceRequested,
    std::function<void(bool, QImage)> completion = {}) {
    ScreenshotPinnedWindow::Config config = requestedConfig;
    // Runtime preferences also apply when saved pins are recreated by a group switch or restore.
    applyPinRuntimeSettings(&config);
    if (!config.placement.isValid() && config.screen)
        config.placement =
            snow_shot::presentation::pinnedPlacement(config.nativeGeometry, *config.screen);
    if (window == nullptr) {
        return false;
    }
    QObject::disconnect(window, &ScreenshotPinnedWindow::showMainWindowRequested, window, nullptr);
    if (showMainWindowRequested) {
        QObject::connect(window, &ScreenshotPinnedWindow::showMainWindowRequested, window,
                         showMainWindowRequested);
    }
    QObject::disconnect(window, &ScreenshotPinnedWindow::splitRequested, window, nullptr);
    if (imageSplittingRequested) {
        QObject::connect(window, &ScreenshotPinnedWindow::splitRequested, window,
                         imageSplittingRequested);
    }
    QObject::disconnect(window, &ScreenshotPinnedWindow::imageCompressionRequested, window,
                        nullptr);
    if (imageCompressionRequested)
        QObject::connect(window, &ScreenshotPinnedWindow::imageCompressionRequested, window,
                         imageCompressionRequested);
    QObject::disconnect(window, &ScreenshotPinnedWindow::imageEditingRequested, window, nullptr);
    if (imageEditingRequested) {
        QObject::connect(window, &ScreenshotPinnedWindow::imageEditingRequested, window,
                         imageEditingRequested);
    }
    QObject::disconnect(window, &ScreenshotPinnedWindow::imageEditingOutputRequested, window,
                        nullptr);
    QObject::disconnect(window, &ScreenshotPinnedWindow::imageEditingSnapshotRequested, window,
                        nullptr);
    if (imageEditingSourceRequested) {
        QObject::connect(window, &ScreenshotPinnedWindow::imageEditingOutputRequested, window,
                         imageEditingSourceRequested);
        if (config.liveSource) {
            QObject::connect(window, &ScreenshotPinnedWindow::imageEditingSnapshotRequested, window,
                             [imageEditingSourceRequested](
                                 const snow_shot::presentation::ImageEditingSource& snapshot) {
                                 imageEditingSourceRequested(
                                     ScreenshotExportSource::fromImage(snapshot.image));
                             });
        }
    }
    SNOW_SHOT_PIN_PERF_MILESTONE("ui.pinned_window_constructed");
    const QPointer<ScreenshotPinnedWindowPool> guardedPool(pool);
    const QPointer<QScreen> guardedScreen(config.screen);
    auto synchronizedCompletion = [guardedPool, guardedScreen, completion = std::move(completion)](
                                      bool succeeded, QImage image) mutable {
        if (completion) {
            completion(succeeded, std::move(image));
        }
        if (guardedPool != nullptr) {
            guardedPool->schedulePrewarm(guardedScreen.data());
        }
    };
    const bool presented = window->present(config, std::move(synchronizedCompletion));
    if (!presented) {
        window->deleteLater();
        if (guardedPool != nullptr) {
            guardedPool->schedulePrewarm(guardedScreen.data());
        }
        return false;
    }
    SNOW_SHOT_PIN_PERF_COUNTER("window.visible", window->isVisible() ? 1 : 0);
    SNOW_SHOT_PIN_PERF_COUNTER(
        "window.geometry_valid",
        window->currentNativeGeometry() ==
                snow_shot::presentation::pinnedOuterRect(config.nativeGeometry)
            ? 1
            : 0);
    SNOW_SHOT_PIN_PERF_MILESTONE("window.present_returned");
    return true;
}
} // namespace

ScreenshotSelectionExportUiServices::ScreenshotSelectionExportUiServices(
    ScreenshotOcrRecognitionPort* recognition, ScreenshotQrRecognitionPort* qrRecognition,
    SnowShotApiClient* tableRecognition, std::function<void()> showMainWindowRequested,
    std::function<ScreenshotPinnedRecognitionProviders()> recognitionProvider,
    snow_shot::presentation::PinnedWindowGroupManager* groupManager,
    std::function<void(const QVector<ScreenshotPinnedImageSnapshot>&)> imageStitchingRequested,
    std::function<void(const ScreenshotPinnedImageSnapshot&)> imageSplittingRequested,
    std::function<void(const QString&)> imageEditingRequested,
    std::function<void()> automaticRestoreRequested)
    : m_recognition(recognition), m_qrRecognition(qrRecognition),
      m_tableRecognition(tableRecognition),
      m_showMainWindowRequested(std::move(showMainWindowRequested)),
      m_imageSplittingRequested(std::move(imageSplittingRequested)),
      m_imageEditingRequested(std::move(imageEditingRequested)),
      m_automaticRestoreRequested(std::move(automaticRestoreRequested)),
      m_recognitionProvider(std::move(recognitionProvider)), m_groupManager(groupManager),
      m_selectionController(
          std::make_unique<snow_shot::presentation::PinnedWindowSelectionController>(
              nullptr, [this](const QVector<QString>& ids) { return tryDestroyRecords(ids); })),
      m_windowPool(std::make_unique<ScreenshotPinnedWindowPool>()),
      m_pendingPinCoordinator(std::make_unique<ScreenshotPendingPinCoordinator>([this]() {
          if (m_automaticRestoreRequested)
              m_automaticRestoreRequested();
          else
              restorePersistedWindows();
      })) {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!m_groupManager && storage.isInitialized())
        m_ownedStacking =
            std::make_unique<snow_shot::presentation::PinnedWindowStackingCoordinator>(
                &storage.pinnedWindows());
    if (imageStitchingRequested)
        QObject::connect(
            m_selectionController.get(),
            &snow_shot::presentation::PinnedWindowSelectionController::imageStitchingRequested,
            m_selectionController.get(), std::move(imageStitchingRequested));
    if (m_groupManager) {
        QObject::connect(
            m_groupManager,
            &snow_shot::presentation::PinnedWindowGroupManager::showAllWindowsRequested,
            m_pendingPinCoordinator.get(), [this]() { showAllWindows(); });
        QObject::connect(
            m_groupManager,
            &snow_shot::presentation::PinnedWindowGroupManager::hideOtherWindowsRequested,
            m_pendingPinCoordinator.get(),
            [this](const QString& id) { static_cast<void>(hideOtherWindows(id)); });
    }
}

ScreenshotSelectionExportUiServices::~ScreenshotSelectionExportUiServices() {
    const auto activity = snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
    m_selectionController.reset();
    m_restoreAlive->store(false);
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    while (!m_restoringIds.isEmpty()) {
        const QString id = m_restoringIds.cbegin().key();
        cancelRestore(id);
    }
    if (m_ownedStacking && storage.isInitialized())
        m_ownedStacking->shutdown();
    cancelClipboardPublication();
}

bool ScreenshotSelectionExportUiServices::publishClipboard(QObject* receiver,
                                                           ScreenshotClipboardPayload payload,
                                                           ClipboardCompletion completion) {
    return publishClipboard(receiver, std::move(payload), std::move(completion),
                            ScreenshotClipboardService::reservePublication());
}

bool ScreenshotSelectionExportUiServices::publishClipboard(QObject* receiver,
                                                           ScreenshotClipboardPayload payload,
                                                           ClipboardCompletion completion,
                                                           quint64 publicationId) {
    const auto commit = m_clipboardScope.commit(
        QApplication::clipboard(), receiver, std::move(payload),
        [completion = std::move(completion)](ScreenshotClipboardCommitResult result) mutable {
            if (completion) {
                completion(result.succeeded());
            }
        },
        publicationId);
    return commit.isValid();
}

void ScreenshotSelectionExportUiServices::cancelClipboardPublication() {
    m_clipboardScope.cancelAll();
}

void ScreenshotSelectionExportUiServices::prewarmPinnedWindow(QScreen* screen) {
    if (m_windowPool != nullptr) {
        m_windowPool->prewarm(screen);
    }
}

void ScreenshotSelectionExportUiServices::setPresentationSuspended(bool suspended) {
    if (m_windowPool)
        m_windowPool->setSuspended(suspended);
}

bool ScreenshotSelectionExportUiServices::presentPinnedSelection(
    const ScreenshotPinnedSelectionRequest& request, ScreenshotPinnedSelectionResultHandle result,
    PinnedCompletion completion) {
    SNOW_SHOT_PIN_PERF_SCOPE("ui.present_pinned_selection");
    if (!request.isPrepared() || !result.isValid()) {
        return false;
    }

    const ScreenshotPinnedSelectionResultHandle cancellation = result;
    auto artifact =
        std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImageLoader(
            [result = std::move(result)](QObject* receiver,
                                         std::function<void(QImage)> callback) mutable {
                return result.subscribe(
                    receiver, [callback = std::move(callback)](bool success, QImage image) mutable {
                        callback(success ? std::move(image) : QImage{});
                    });
            }));
    const bool presented = presentPinnedArtifact(
        request, std::move(artifact),
        [receiver = QPointer<ScreenshotPinnedWindowPool>(m_windowPool.get()), cancellation,
         completion = std::move(completion)](bool success, auto) mutable {
            if (!completion)
                return;
            if (!success || !receiver) {
                completion(false, {});
                return;
            }
            static_cast<void>(cancellation.subscribe(receiver, std::move(completion)));
        });
    if (!presented) {
        cancellation.cancel();
    }
    return presented;
}

bool ScreenshotSelectionExportUiServices::presentPinnedArtifact(
    const ScreenshotPinnedSelectionRequest& request,
    std::shared_ptr<ScreenshotExportArtifact> artifact, PinnedArtifactCompletion completion,
    std::function<void(bool)> firstFrame) {
    SNOW_SHOT_PIN_PERF_SCOPE("ui.present_pinned_artifact");
    if (!request.isPrepared() || artifact == nullptr || !artifact->isValid() ||
        (!request.canvasSession.isEmpty() && request.layoutCompaction.enabled)) {
        return false;
    }

    snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.export"),
                                     QStringLiteral("pin.started"),
                                     {{QStringLiteral("operation"), artifact->diagnosticId()}});

    auto* pinnedWindow = m_windowPool != nullptr ? m_windowPool->acquire(request.screen) : nullptr;
    ScreenshotPinnedWindow::Config config;
    config.creationSource = snow_shot::storage::PinnedWindowCreationSource::Screenshot;
    config.nativeGeometry = request.geometry.nativeGeometry;
    config.canvasSourceRect = request.surfaceCanvasRect;
    config.contentCanvasRect = request.surfaceCanvasRect;
    config.surfaceCanvasRect = request.surfaceCanvasRect;
    // Selection effects are already baked into the image in both modes.
    // The pin only adds the transferred annotations, if any.
    config.resultStyle = ScreenshotResultStyle{};
    config.initialCanvasSession = request.canvasSession;
    config.borderAppearance = screenshotSelectionBorderAppearance(
        request.selection.size(), request.resultStyle, request.layoutCompaction);
    config.checkerboardEnabled = screenshotSelectionNeedsCheckerboard(config.borderAppearance);
    config.initialWindowSize = request.initialWindowSize;
    config.screen = request.screen;
    config.enableEditing = true;
    config.recognition = m_recognition;
    config.qrRecognition = m_qrRecognition;
    config.tableRecognition = m_tableRecognition;
    config.recognitionProvider = m_recognitionProvider;
    // The pinned image retains the source canvas coordinates, including shadow padding.
    // Cached OCR quads must stay in that same space to align with the image.
    const bool layoutChanged = request.layoutPlan && request.layoutPlan->changed;
    config.recognitionResults =
        layoutChanged ? ScreenshotRecognitionResults{} : request.recognitionResults;
    config.recognitionVisible = !layoutChanged && request.recognitionVisible;
    config.translationVisible = !layoutChanged && request.translationVisible;
    config.formattedTextDocument.reset();
    config.formattedPlainText.clear();
    config.groupManager = m_groupManager;
    config.selectionController = m_selectionController.get();
    config.groupId =
        m_groupManager != nullptr ? m_groupManager->activeGroupId() : QStringLiteral("default");
    applyPersistence(&config, {}, true);
    configureVisibility(&config);
    m_pendingPinCoordinator->reserve(pinnedWindow, config.persistenceId, config.groupId,
                                     m_groupManager, artifact);
    ScreenshotImageLoader loader = [artifact](QObject* receiver,
                                              ScreenshotImageLoadCallback callback) mutable {
        auto sharedCallback = std::make_shared<ScreenshotImageLoadCallback>(std::move(callback));
        if (!artifact->requestImage(
                receiver, [sharedCallback](ScreenshotExportImageResult result) mutable {
                    if (*sharedCallback) {
                        auto completion = std::move(*sharedCallback);
                        completion(result.succeeded() ? std::move(result.image) : QImage{});
                    }
                })) {
            if (*sharedCallback) {
                auto completion = std::move(*sharedCallback);
                completion({});
            }
        }
    };
    config.imageLoader =
        m_pendingPinCoordinator->wrapLoader(config.persistenceId, std::move(loader));
    const QPointer<ScreenshotPendingPinCoordinator> coordinator(m_pendingPinCoordinator.get());
    const QString persistenceId = config.persistenceId;
    auto synchronizedCompletion = [coordinator, persistenceId, operation = artifact->diagnosticId(),
                                   window = QPointer<ScreenshotPinnedWindow>(pinnedWindow),
                                   editable = !request.canvasSession.isEmpty(), artifact,
                                   firstFrame = std::move(firstFrame),
                                   completion = std::move(completion)](bool success,
                                                                       QImage) mutable {
        snow_shot::diagnostics::logEvent(
            QStringLiteral("snow_shot.export"), QStringLiteral("pin.finished"),
            {{QStringLiteral("operation"), operation},
             {QStringLiteral("stage"), QStringLiteral("first_frame")},
             {QStringLiteral("outcome"),
              success ? QStringLiteral("succeeded") : QStringLiteral("failed")}},
            success ? QtInfoMsg : QtWarningMsg);
        if (firstFrame)
            firstFrame(success);
        if (!coordinator.isNull()) {
            coordinator->completePresentation(persistenceId, success);
        }
        // Capture the transferred annotations once. All optional outputs share the
        // same immutable snapshot and render it only when requested.
        success = success && !artifact->isCancelled();
        auto output = artifact;
        if (success && editable)
            output = window ? window->fileSaveArtifact() : nullptr;
        success = success && output != nullptr;
        if (completion)
            completion(success, std::move(output));
    };
    trackSourceWindow(pinnedWindow, config.sourceIdentity);
    const bool presented = presentPinnedWindowAndSynchronize(
        m_windowPool.get(), pinnedWindow, config, m_showMainWindowRequested,
        m_imageSplittingRequested, m_imageEditingRequested, m_imageCompressionRequested,
        m_imageEditingSourceRequested, std::move(synchronizedCompletion));
    if (!presented) {
        artifact->cancel();
        m_pendingPinCoordinator->cancel(config.persistenceId);
        snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.export"),
                                         QStringLiteral("pin.rejected"),
                                         {{QStringLiteral("operation"), artifact->diagnosticId()},
                                          {QStringLiteral("stage"), QStringLiteral("presentation")},
                                          {QStringLiteral("outcome"), QStringLiteral("failed")}},
                                         QtWarningMsg);
        return false;
    }
    m_pendingPinCoordinator->updateSnapshot(config.persistenceId,
                                            pinnedWindow->persistenceSnapshot());
    return true;
}

bool ScreenshotSelectionExportUiServices::presentPinnedImageArtifact(
    std::shared_ptr<ScreenshotExportArtifact> artifact, QScreen* screen,
    const QRect& nativeGeometry, const QSize& initialWindowSize, PinnedCompletion completion) {
    SNOW_SHOT_PIN_PERF_SCOPE("ui.present_pinned_image_artifact");
    if (artifact == nullptr || !artifact->isValid() || screen == nullptr ||
        nativeGeometry.isEmpty() || initialWindowSize.isEmpty()) {
        return false;
    }

    snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.export"),
                                     QStringLiteral("pin.started"),
                                     {{QStringLiteral("operation"), artifact->diagnosticId()}});

    auto* pinnedWindow = m_windowPool != nullptr ? m_windowPool->acquire(screen) : nullptr;
    ScreenshotPinnedWindow::Config config;
    config.creationSource = snow_shot::storage::PinnedWindowCreationSource::Screenshot;
    config.nativeGeometry = nativeGeometry;
    config.canvasSourceRect = QRectF(QPointF(0.0, 0.0), QSizeF(initialWindowSize));
    config.contentCanvasRect = config.canvasSourceRect;
    config.surfaceCanvasRect = config.canvasSourceRect;
    config.initialWindowSize = initialWindowSize;
    config.screen = screen;
    config.checkerboardEnabled = false;
    config.enableEditing = true;
    config.recognition = m_recognition;
    config.qrRecognition = m_qrRecognition;
    config.tableRecognition = m_tableRecognition;
    config.recognitionProvider = m_recognitionProvider;
    config.groupManager = m_groupManager;
    config.selectionController = m_selectionController.get();
    config.groupId =
        m_groupManager != nullptr ? m_groupManager->activeGroupId() : QStringLiteral("default");
    applyPersistence(&config, {}, true);
    configureVisibility(&config);
    m_pendingPinCoordinator->reserve(pinnedWindow, config.persistenceId, config.groupId,
                                     m_groupManager, artifact);
    ScreenshotImageLoader loader = [artifact](QObject* receiver,
                                              ScreenshotImageLoadCallback callback) mutable {
        auto sharedCallback = std::make_shared<ScreenshotImageLoadCallback>(std::move(callback));
        if (!artifact->requestImage(receiver,
                                    [sharedCallback](ScreenshotExportImageResult result) mutable {
                                        if (*sharedCallback) {
                                            auto completion = std::move(*sharedCallback);
                                            completion(result.succeeded() ? std::move(result.image)
                                                                          : QImage{});
                                        }
                                    }) &&
            *sharedCallback) {
            auto completion = std::move(*sharedCallback);
            completion({});
        }
    };
    config.imageLoader =
        m_pendingPinCoordinator->wrapLoader(config.persistenceId, std::move(loader));
    const QPointer<ScreenshotPendingPinCoordinator> coordinator(m_pendingPinCoordinator.get());
    const QString persistenceId = config.persistenceId;
    auto synchronizedCompletion =
        [coordinator, persistenceId, operation = artifact->diagnosticId(), artifact,
         completion = std::move(completion)](bool success, QImage completedImage) mutable {
            snow_shot::diagnostics::logEvent(
                QStringLiteral("snow_shot.export"), QStringLiteral("pin.finished"),
                {{QStringLiteral("operation"), operation},
                 {QStringLiteral("stage"), QStringLiteral("first_frame")},
                 {QStringLiteral("outcome"),
                  success ? QStringLiteral("succeeded") : QStringLiteral("failed")}},
                success ? QtInfoMsg : QtWarningMsg);
            if (!coordinator.isNull()) {
                coordinator->completePresentation(persistenceId, success);
            }
            if (completion) {
                completion(success, completedImage);
            }
        };
    trackSourceWindow(pinnedWindow, config.sourceIdentity);
    const bool presented = presentPinnedWindowAndSynchronize(
        m_windowPool.get(), pinnedWindow, config, m_showMainWindowRequested,
        m_imageSplittingRequested, m_imageEditingRequested, m_imageCompressionRequested,
        m_imageEditingSourceRequested, std::move(synchronizedCompletion));
    if (!presented) {
        artifact->cancel();
        m_pendingPinCoordinator->cancel(config.persistenceId);
        snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.export"),
                                         QStringLiteral("pin.rejected"),
                                         {{QStringLiteral("operation"), artifact->diagnosticId()},
                                          {QStringLiteral("stage"), QStringLiteral("presentation")},
                                          {QStringLiteral("outcome"), QStringLiteral("failed")}},
                                         QtWarningMsg);
        return false;
    }
    m_pendingPinCoordinator->updateSnapshot(config.persistenceId,
                                            pinnedWindow->persistenceSnapshot());
    return true;
}

bool ScreenshotSelectionExportUiServices::presentDecodedContentOnScreen(
    ScreenshotClipboardContent content, QScreen* screen, bool autoResizeWindow,
    snow_shot::storage::PinnedWindowCreationSource source, bool initialAnnotationMode,
    PinnedCompletion completion) {
    if (screen == nullptr || !content.isValid()) {
        return false;
    }
    const qreal rasterScale = content.isFormattedText() ? content.formattedTextDevicePixelRatio
                                                        : screen->devicePixelRatio();
    const ScreenshotPinnedImageFit fit = snow_shot::presentation::fitPinnedImageOnScreen(
        *screen, snow_shot::presentation::pinnedImageWindowSize(content.image, rasterScale),
        autoResizeWindow);
    return fit.valid &&
           presentPinnedImage(
               content.image, screen, fit.nativeGeometry, fit.initialWindowSize,
               std::move(content.formattedDocument), content.plainText,
               content.formattedTextDevicePixelRatio, std::move(content.originalContent), {},
               std::move(completion),
               content.appearance ? content.appearance->borderAppearance : std::nullopt,
               content.appearance ? std::optional(content.appearance->checkerboardEnabled)
                                  : std::nullopt,
               source, std::move(content.sourceIdentity),
               content.appearance ? content.appearance->showBorder : std::nullopt,
               content.appearance ? content.appearance->showShadow : std::nullopt,
               std::move(content.animationSource), initialAnnotationMode,
               content.preparedImageTransform.isIdentity() ? std::move(content.preparedDisplayImage)
                                                           : QImage{});
}

QString ScreenshotSelectionExportUiServices::reservePendingImagePin(
    const snow_shot::storage::PinnedSourceIdentity& sourceIdentity) {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return {};
    const QString groupId =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto& repository = storage.pinnedWindows();
    repository.reserveCreation(id, QDateTime::currentDateTimeUtc(), groupId);
    if (!repository.summary(id))
        return {};
    m_pendingPinCoordinator->reserve(nullptr, id, groupId, m_groupManager, {}, {}, sourceIdentity);
    return id;
}

void ScreenshotSelectionExportUiServices::cancelPendingImagePin(const QString& id) {
    if (!id.isEmpty())
        m_pendingPinCoordinator->cancel(id);
}

bool ScreenshotSelectionExportUiServices::presentPinnedImage(
    const QImage& image, QScreen* screen, const QRect& nativeGeometry,
    const QSize& initialWindowSize, std::shared_ptr<QTextDocument> formattedTextDocument,
    const QString& formattedPlainText, qreal formattedTextDevicePixelRatio,
    ScreenshotClipboardOriginalContent originalContent, ScreenshotImageLoader imageLoader,
    PinnedCompletion completion,
    std::optional<snow_shot::storage::PinnedBorderAppearance> borderAppearance,
    std::optional<bool> checkerboardEnabled, snow_shot::storage::PinnedWindowCreationSource source,
    snow_shot::storage::PinnedSourceIdentity sourceIdentity,
    std::optional<bool> initialBorderVisible, std::optional<bool> initialShadowVisible,
    std::shared_ptr<const ScreenshotAnimationSource> animationSource, bool initialAnnotationMode,
    QImage preparedDisplayImage, const QString& pendingPinId) {
    const QSize imageSize =
        !image.isNull() && !image.size().isEmpty() ? image.size() : initialWindowSize;
    if (imageSize.isEmpty() || (!imageLoader && image.isNull()) || screen == nullptr ||
        nativeGeometry.isEmpty()) {
        return false;
    }
    return presentPinnedImageOnCanvas(
        image, screen, nativeGeometry, initialWindowSize,
        QRectF(QPointF(0.0, 0.0), QSizeF(imageSize)), std::move(formattedTextDocument),
        formattedPlainText, formattedTextDevicePixelRatio, std::move(originalContent),
        std::move(imageLoader), std::move(completion), std::move(borderAppearance),
        checkerboardEnabled, source, nullptr, std::move(sourceIdentity), initialBorderVisible,
        initialShadowVisible, std::move(animationSource), initialAnnotationMode,
        std::move(preparedDisplayImage), pendingPinId);
}

bool ScreenshotSelectionExportUiServices::presentCompositedSelectionImage(
    const QImage& image, const ScreenshotPinnedSelectionRequest& request,
    PinnedCompletion completion) {
    if (image.isNull() || image.size().isEmpty() || !request.isPrepared() ||
        request.screen.isNull() ||
        request.surfaceCanvasRect.size() != QSizeF(request.initialWindowSize)) {
        return false;
    }
    const auto appearance = screenshotSelectionBorderAppearance(
        request.selection.size(), request.resultStyle, request.layoutCompaction);
    return presentPinnedImageOnCanvas(
        image, request.screen.data(), request.geometry.nativeGeometry, request.initialWindowSize,
        request.surfaceCanvasRect, {}, {}, 1.0, {}, {}, std::move(completion), appearance,
        screenshotSelectionNeedsCheckerboard(appearance),
        snow_shot::storage::PinnedWindowCreationSource::ScreenshotHistory);
}

bool ScreenshotSelectionExportUiServices::presentPinnedImageOnCanvas(
    const QImage& image, QScreen* screen, const QRect& nativeGeometry,
    const QSize& initialWindowSize, const QRectF& canvasRect,
    std::shared_ptr<QTextDocument> formattedTextDocument, const QString& formattedPlainText,
    qreal formattedTextDevicePixelRatio, ScreenshotClipboardOriginalContent originalContent,
    ScreenshotImageLoader imageLoader, PinnedCompletion completion,
    std::optional<snow_shot::storage::PinnedBorderAppearance> borderAppearance,
    std::optional<bool> checkerboardEnabled, snow_shot::storage::PinnedWindowCreationSource source,
    const ScreenshotHistoryEntry* document, snow_shot::storage::PinnedSourceIdentity sourceIdentity,
    std::optional<bool> initialBorderVisible, std::optional<bool> initialShadowVisible,
    std::shared_ptr<const ScreenshotAnimationSource> animationSource, bool initialAnnotationMode,
    QImage preparedDisplayImage, const QString& pendingPinId) {
    SNOW_SHOT_PIN_PERF_SCOPE("ui.present_pinned_image");
    const QSize imageSize =
        !image.isNull() && !image.size().isEmpty() ? image.size() : initialWindowSize;
    if (imageSize.isEmpty() || (!imageLoader && image.isNull()) || screen == nullptr ||
        nativeGeometry.isEmpty() || !canvasRect.isValid() || canvasRect.isEmpty()) {
        return false;
    }

    const QString activeGroup =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    std::optional<snow_shot::storage::PinnedWindowSummary> reservation;
    if (!pendingPinId.isEmpty()) {
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (storage.isInitialized())
            reservation = storage.pinnedWindows().summary(pendingPinId);
        if (!reservation || !reservation->pending) {
            cancelPendingImagePin(pendingPinId);
            if (completion)
                completion(false, {});
            return true;
        }
    }
    const bool persistOnly = reservation && (reservation->hidden || reservation->ignored ||
                                             reservation->groupId != activeGroup);

    if (!image.isNull()) {
        SNOW_SHOT_PIN_PERF_COUNTER("source.mode.materialized", 1);
        SNOW_SHOT_PIN_PERF_COUNTER("source.retained_bytes", image.sizeInBytes());
    }

    const bool pending = static_cast<bool>(imageLoader);
    std::shared_ptr<ScreenshotExportArtifact> artifact;
    if (pending) {
        artifact =
            std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImageLoader(
                [loader = std::move(imageLoader)](QObject* receiver,
                                                  std::function<void(QImage)> callback) mutable {
                    loader(receiver, std::move(callback));
                    return true;
                }));
    } else {
        artifact =
            std::make_shared<ScreenshotExportArtifact>(ScreenshotExportSource::fromImage(image));
    }

    auto* pinnedWindow = m_windowPool != nullptr ? m_windowPool->acquire(screen) : nullptr;
    ScreenshotPinnedWindow::Config config;
    config.creationSource = source;
    config.initialAnnotationMode = initialAnnotationMode;
    config.preparedDisplayImage = std::move(preparedDisplayImage);
    config.sourceIdentity = std::move(sourceIdentity);
    config.animationSource = std::move(animationSource);
    config.nativeGeometry = nativeGeometry;
    config.canvasSourceRect = canvasRect;
    config.borderAppearance = std::move(borderAppearance);
    config.initialBorderVisible = initialBorderVisible;
    config.initialShadowVisible = initialShadowVisible;
    config.checkerboardEnabled =
        formattedTextDocument != nullptr ? std::optional<bool>(false) : checkerboardEnabled;
    if (!image.isNull()) {
        config.imageSource = ScreenshotImageSource::fromImage(image, canvasRect);
    }
    config.contentCanvasRect = canvasRect;
    config.surfaceCanvasRect = canvasRect;
    config.initialWindowSize = initialWindowSize.isEmpty() ? imageSize : initialWindowSize;
    config.screen = screen;
    config.enableEditing = true;
    config.formattedTextDocument = std::move(formattedTextDocument);
    config.formattedPlainText = formattedPlainText;
    config.formattedTextDevicePixelRatio = formattedTextDevicePixelRatio;
    config.originalClipboardContent = std::move(originalContent);
    config.recognition = m_recognition;
    config.qrRecognition = m_qrRecognition;
    config.tableRecognition = m_tableRecognition;
    config.recognitionProvider = m_recognitionProvider;
    if (document != nullptr) {
        const auto& selection = document->selection;
        config.resultStyle = selection.resultStyle();
        config.borderAppearance =
            screenshotSelectionBorderAppearance(selection.selection.size(), config.resultStyle);
        config.checkerboardEnabled = screenshotSelectionNeedsCheckerboard(config.borderAppearance);
        const auto layout = ScreenshotResultCompositor::layoutForContent(selection.selection.size(),
                                                                         config.resultStyle);
        config.surfaceCanvasRect =
            QRectF(QPointF(selection.selection.topLeft() - layout.contentRect.topLeft()),
                   QSizeF(layout.outputRect.size()));
        config.initialWindowSize = layout.outputRect.size();
        config.initialCanvasSession = document->documentSession;
        config.initialCanvasHistory = document->canvasHistory;
        config.initialCanvasTool = document->tool;
        config.recognitionResults = document->recognitionResults;
    }
    config.groupId = reservation ? reservation->groupId : activeGroup;
    applyPersistence(&config, pendingPinId, true);
    if (persistOnly) {
        config.presentationPolicy = ScreenshotPinnedWindow::PresentationPolicy::PersistOnly;
    } else {
        config.groupManager = m_groupManager;
        config.selectionController = m_selectionController.get();
        configureVisibility(&config);
    }
    m_pendingPinCoordinator->reserve(
        pinnedWindow, config.persistenceId, config.groupId, m_groupManager, artifact,
        std::exchange(config.originalClipboardContent.localFileBytes, {}));
    if (pending) {
        ScreenshotImageLoader artifactLoader =
            [artifact](QObject* receiver, ScreenshotImageLoadCallback callback) mutable {
                auto sharedCallback =
                    std::make_shared<ScreenshotImageLoadCallback>(std::move(callback));
                if (!artifact->requestImage(
                        receiver,
                        [sharedCallback](ScreenshotExportImageResult result) mutable {
                            if (*sharedCallback) {
                                auto completion = std::move(*sharedCallback);
                                completion(result.succeeded() ? std::move(result.image) : QImage{});
                            }
                        }) &&
                    *sharedCallback) {
                    auto completion = std::move(*sharedCallback);
                    completion({});
                }
            };
        config.imageLoader =
            m_pendingPinCoordinator->wrapLoader(config.persistenceId, std::move(artifactLoader));
    }
    const QPointer<ScreenshotPendingPinCoordinator> coordinator(m_pendingPinCoordinator.get());
    const QString persistenceId = config.persistenceId;
    auto synchronizedCompletion =
        [coordinator, persistenceId, persistOnly,
         completion = std::move(completion)](bool success, QImage completedImage) mutable {
            if (!coordinator.isNull())
                coordinator->completePresentation(persistenceId, success, persistOnly);
            if (completion) {
                completion(success, completedImage);
            }
        };
    if (!persistOnly)
        trackSourceWindow(pinnedWindow, config.sourceIdentity);
    const bool presented = presentPinnedWindowAndSynchronize(
        m_windowPool.get(), pinnedWindow, config, m_showMainWindowRequested,
        m_imageSplittingRequested, m_imageEditingRequested, m_imageCompressionRequested,
        m_imageEditingSourceRequested, std::move(synchronizedCompletion));
    if (!presented) {
        artifact->cancel();
        m_pendingPinCoordinator->cancel(config.persistenceId);
        return false;
    }
    if (persistOnly)
        pinnedWindow->deleteLater();
    else
        m_pendingPinCoordinator->updateSnapshot(config.persistenceId,
                                                pinnedWindow->persistenceSnapshot());
    return true;
}

bool ScreenshotSelectionExportUiServices::presentPinnedDocument(const QImage& background,
                                                                QScreen* screen,
                                                                const QRect& nativeGeometry,
                                                                const ScreenshotHistoryEntry& entry,
                                                                PinnedCompletion completion) {
    if (background.isNull() || entry.selection.selection.isEmpty() ||
        (entry.documentSession.isEmpty() && entry.canvasHistory.isEmpty()))
        return false;
    return presentPinnedImageOnCanvas(
        background, screen, nativeGeometry, background.size(), QRectF(entry.selection.selection),
        {}, {}, 1.0, entry.originalContent, {}, std::move(completion), {}, {},
        snow_shot::storage::PinnedWindowCreationSource::ScreenshotHistory, &entry);
}

bool ScreenshotSelectionExportUiServices::presentLiveWindow(
    std::shared_ptr<snow_shot::presentation::LiveWindowSource> source, QScreen* screen,
    const QRect& nativeGeometry, const QSize& initialWindowSize, PinnedCompletion completion) {
    if (!source || source->initialFrame().isNull() || !screen || !nativeGeometry.isValid())
        return false;
    auto* window = m_windowPool ? m_windowPool->acquire(screen) : nullptr;
    if (!window)
        return false;
    ScreenshotPinnedWindow::Config config;
    config.liveSource = std::move(source);
    config.screen = screen;
    config.nativeGeometry = nativeGeometry;
    config.initialWindowSize = initialWindowSize;
    config.canvasSourceRect = QRectF(QPointF(), QSizeF(initialWindowSize));
    config.checkerboardEnabled = false;
    config.imageSource = ScreenshotImageSource::fromImage(config.liveSource->initialFrame(),
                                                          config.canvasSourceRect);
    config.groupManager = m_groupManager;
    config.selectionController = m_selectionController.get();
    config.groupId = m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    config.creationSource = snow_shot::storage::PinnedWindowCreationSource::Screenshot;
    config.recognitionProvider = m_recognitionProvider;
    config.persistenceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    // Supply ordinary callbacks for conversion, without reserving a recoverable live record.
    applyPersistence(&config, config.persistenceId);
    config.persistenceWriter = [](const snow_shot::storage::PinnedWindowRecord& record) {
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        if (storage.isInitialized()) {
            auto& repository = storage.pinnedWindows();
            static_cast<void>(repository.summary(record.id) ? repository.updateState(record)
                                                            : repository.upsert(record));
        }
    };
    configureVisibility(&config);
    return presentPinnedWindowAndSynchronize(m_windowPool.get(), window, config,
                                             m_showMainWindowRequested, m_imageSplittingRequested,
                                             m_imageEditingRequested, m_imageCompressionRequested,
                                             m_imageEditingSourceRequested, std::move(completion));
}

void ScreenshotSelectionExportUiServices::configureVisibility(
    ScreenshotPinnedWindow::Config* config) {
    config->stackingCoordinator = stackingCoordinator();
    const QPointer<ScreenshotPendingPinCoordinator> lifetime(m_pendingPinCoordinator.get());
    config->persistenceHider = [this, lifetime](const auto& record) {
        return !lifetime.isNull() && persistHiddenWindow(record);
    };
    config->unpresentedGroupPins = [](const QString& group, const QSet<QString>& presented) {
        auto& storage = snow_shot::storage::ApplicationStorage::instance();
        return storage.isInitialized()
                   ? storage.pinnedWindows().unpresentedGroupPins(group, presented)
                   : snow_shot::storage::UnpresentedPins{};
    };
    config->closeUnpresentedPins =
        [this, lifetime](const QString& group, const snow_shot::storage::UnpresentedPins& pins) {
            auto& storage = snow_shot::storage::ApplicationStorage::instance();
            if (!lifetime || !storage.isInitialized() ||
                !storage.pinnedWindows().closeUnpresentedDeferred(group, pins).success)
                return false;
            for (auto it = pins.keyBegin(); it != pins.keyEnd(); ++it) {
                cancelRestore(*it);
                if (!storage.pinnedWindows().summary(*it))
                    lifetime->cancel(*it);
            }
            storage.requestPinnedWindowRetentionCleanup();
            return true;
        };
    config->showAllWindowsRequested = [this, lifetime]() {
        if (!lifetime.isNull())
            showAllWindows();
    };
    config->hideOtherWindowsRequested = [this, lifetime](const QString& id) {
        if (!lifetime.isNull())
            static_cast<void>(hideOtherWindows(id));
    };
    config->shakeToggleOtherWindowsRequested = [this, lifetime](const QString& id) {
        return lifetime.isNull() ? ScreenshotPinnedWindow::OtherWindowsVisibilityResult{}
                                 : toggleOtherWindowsForShake(id);
    };
}

ScreenshotPinnedWindow* ScreenshotSelectionExportUiServices::liveWindow(const QString& id) const {
    if (m_groupManager)
        return m_groupManager->hasWindow(id) ? m_groupManager->liveWindow(id) : nullptr;
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* window = qobject_cast<ScreenshotPinnedWindow*>(widget);
        if (window && window->persistenceId() == id && window->sourcePinAvailable())
            return window;
    }
    return nullptr;
}

void ScreenshotSelectionExportUiServices::cancelRestore(const QString& id) {
    m_pendingAttention.remove(id);
    const auto found = m_restoringIds.find(id);
    if (found == m_restoringIds.end())
        return;
    const auto batch = found->stackingBatch;
    m_restoringIds.erase(found);
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (storage.isInitialized())
        storage.pinnedWindows().cancelRestore(id);
    if (auto* stacking = stackingCoordinator())
        stacking->settleRestore(batch, id);
}

snow_shot::presentation::PinnedWindowStackingCoordinator*
ScreenshotSelectionExportUiServices::stackingCoordinator() const {
    return m_groupManager ? m_groupManager->stackingCoordinator() : m_ownedStacking.get();
}

bool ScreenshotSelectionExportUiServices::persistHiddenWindow(
    const snow_shot::storage::PinnedWindowRecord& record) {
    if (auto* stacking = stackingCoordinator())
        stacking->checkpoint();
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized()) {
        if (m_visibilityFailure)
            m_visibilityFailure();
        return false;
    }
    auto& repository = storage.pinnedWindows();
    const auto summary = repository.summary(record.id);
    const bool isPending = summary && summary->pending;
    if (isPending)
        static_cast<void>(repository.markCreationPresented(record.id));
    if ((!isPending && !repository.updateState(record).success) ||
        !repository.setRecordsHidden({record.id}, true).success) {
        if (m_visibilityFailure)
            m_visibilityFailure();
        return false;
    }
    cancelRestore(record.id);
    return true;
}

bool ScreenshotSelectionExportUiServices::hideRecords(const QVector<QString>& ids) {
    auto* stacking = stackingCoordinator();
    if (stacking)
        stacking->beginMutation();
    const auto mutation = qScopeGuard([stacking] {
        if (stacking)
            stacking->endMutation();
    });
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return false;
    auto& repository = storage.pinnedWindows();
    // Accepted pending windows join the group before this newer visibility command.
    for (const auto& id : ids)
        static_cast<void>(repository.markCreationPresented(id));
    if (!repository.setRecordsHidden(ids, true).success) {
        if (m_visibilityFailure)
            m_visibilityFailure();
        return false;
    }
    bool success = true;
    for (const auto& id : ids) {
        QPointer<ScreenshotPinnedWindow> window = liveWindow(id);
        if (!window && m_restoringIds.contains(id))
            window = m_restoringIds.value(id).window;
        cancelRestore(id);
        if (window && !window->requestHide()) {
            static_cast<void>(repository.setRecordsHidden({id}, false));
            success = false;
        }
    }
    return success;
}

void ScreenshotSelectionExportUiServices::showAllWindows() {
    auto* stacking = stackingCoordinator();
    if (stacking)
        stacking->checkpoint();
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return;
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    const auto records = storage.pinnedWindows().summariesIncludingPending();
    QVector<QString> ids;
    for (const auto& record : records)
        if (!record.ignored && record.groupId == group)
            ids.append(record.id);
    static_cast<void>(showRecords(group, ids));
}

bool ScreenshotSelectionExportUiServices::showRecords(const QString& group,
                                                      const QVector<QString>& ids) {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.pinnedWindows().setRecordsHidden(ids, false).success) {
        if (m_restoreFailure)
            m_restoreFailure();
        return false;
    }
    auto* stacking = stackingCoordinator();
    const auto batch = stacking ? stacking->beginRestore(group, ids) : 0;
    bool success = true;
    for (const auto& id : ids) {
        if (m_restoringIds.contains(id)) {
            if (stacking)
                stacking->settleRestore(batch, id);
        } else {
            success &= restoreRecordImpl(
                id, false, ScreenshotPinnedWindow::PresentationPolicy::PreserveFocus, batch);
        }
    }
    return success;
}

ScreenshotPinnedWindow::OtherWindowsVisibilityResult
ScreenshotSelectionExportUiServices::toggleOtherWindowsForShake(const QString& exceptId) {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return {};
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    QVector<QString> hiddenIds;
    for (const auto& record : storage.pinnedWindows().summariesIncludingPending()) {
        if (!record.ignored && record.hidden && record.groupId == group && record.id != exceptId)
            hiddenIds.append(record.id);
    }
    if (hiddenIds.isEmpty())
        return hideOtherWindowsWithResult(exceptId);
    if (auto* stacking = stackingCoordinator())
        stacking->checkpoint();
    return {showRecords(group, hiddenIds), true,
            ScreenshotPinnedWindow::OtherWindowsVisibilityResult::Action::Show};
}

bool ScreenshotSelectionExportUiServices::hideOtherWindows(const QString& exceptId) {
    return hideOtherWindowsWithResult(exceptId).success;
}

ScreenshotPinnedWindow::OtherWindowsVisibilityResult
ScreenshotSelectionExportUiServices::hideOtherWindowsWithResult(const QString& exceptId) {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return {};
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    const auto records = storage.pinnedWindows().summariesIncludingPending();
    QVector<QString> ids;
    bool changed = false;
    QSet<QString> seen;
    ids.reserve(records.size() + m_restoringIds.size());
    seen.reserve(records.size());
    for (const auto& record : records) {
        if (!record.ignored && record.groupId == group && record.id != exceptId) {
            ids.append(record.id);
            seen.insert(record.id);
            changed |= !record.hidden;
        }
    }
    for (auto it = m_restoringIds.cbegin(); it != m_restoringIds.cend(); ++it) {
        if (it->groupId == group && it.key() != exceptId) {
            changed = true;
            if (seen.contains(it.key()))
                continue;
            ids.append(it.key());
        }
    }
    return {hideRecords(ids), changed};
}

bool ScreenshotSelectionExportUiServices::toggleAllWindowsVisibility() {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return false;
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    const auto records = storage.pinnedWindows().summariesIncludingPending();
    QVector<QString> ids;
    bool shown = false;
    for (const auto& record : records) {
        if (!record.ignored && record.groupId == group) {
            ids.append(record.id);
            shown |= !record.hidden;
        }
    }
    for (auto it = m_restoringIds.cbegin(); it != m_restoringIds.cend(); ++it) {
        if (it->groupId == group) {
            shown = true;
            if (!ids.contains(it.key()))
                ids.append(it.key());
        }
    }
    if (shown)
        return hideRecords(ids);
    showAllWindows();
    return true;
}

void ScreenshotSelectionExportUiServices::restorePersistedWindows() {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return;
    QStringList ids;
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : storage.pinnedWindows().activeGroupId();
    for (const auto& summary : storage.pinnedWindows().summaries()) {
        if (summary.ignored || summary.hidden || summary.groupId != group ||
            m_restoringIds.contains(summary.id) || liveWindow(summary.id))
            continue;
        ids.append(summary.id);
    }
    auto* stacking = stackingCoordinator();
    const auto batch = stacking ? stacking->beginRestore(group, ids) : 0;
    for (const auto& id : ids)
        static_cast<void>(restoreRecordImpl(
            id, false, ScreenshotPinnedWindow::PresentationPolicy::PreserveFocus, batch));
}

bool ScreenshotSelectionExportUiServices::restoreRecords(const QStringList& ids) {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized() || ids.isEmpty())
        return false;
    auto& repository = storage.pinnedWindows();
    std::optional<QString> groupId;
    QStringList selected;
    QSet<QString> seen;
    for (const auto& id : ids) {
        if (seen.contains(id))
            continue;
        const auto found = repository.summary(id);
        if (!found || (groupId && *groupId != found->groupId))
            return false;
        groupId = found->groupId;
        seen.insert(id);
        selected.append(id);
    }
    if (m_groupManager && !m_groupManager->setActiveGroup(*groupId))
        return false;
    selected.clear();
    for (const auto& id : repository.stackingOrder(*groupId))
        if (seen.contains(id))
            selected.append(id);
    for (auto it = selected.crbegin(); it != selected.crend(); ++it)
        static_cast<void>(repository.promoteStackingWindow(*it));
    auto* stacking = stackingCoordinator();
    const auto batch = stacking ? stacking->beginRestore(*groupId, selected) : 0;
    bool success = true;
    for (const auto& id : selected) {
        const auto policy = id == selected.first()
                                ? ScreenshotPinnedWindow::PresentationPolicy::Activate
                                : ScreenshotPinnedWindow::PresentationPolicy::PreserveFocus;
        if (!restoreRecordImpl(id, false, policy, batch))
            success = false;
    }
    return success;
}

bool ScreenshotSelectionExportUiServices::restoreRecord(const QString& id, bool activateGroup) {
    return restoreRecordImpl(id, activateGroup,
                             ScreenshotPinnedWindow::PresentationPolicy::Activate);
}

bool ScreenshotSelectionExportUiServices::restoreRecordImpl(
    const QString& id, bool activateGroup, ScreenshotPinnedWindow::PresentationPolicy policy,
    quint64 batch) {
    auto* stacking = stackingCoordinator();
    bool queued = false;
    const auto settlement = qScopeGuard([&] {
        if (!queued && stacking)
            stacking->settleRestore(batch, id);
    });
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return false;
    auto& repository = storage.pinnedWindows();
    const auto found = repository.summary(id);
    if (!found)
        return false;
    if (m_groupManager && ((activateGroup && !m_groupManager->setActiveGroup(found->groupId)) ||
                           found->groupId != m_groupManager->activeGroupId()))
        return false;
    if (auto pending = m_restoringIds.find(id); pending != m_restoringIds.end()) {
        if (policy == ScreenshotPinnedWindow::PresentationPolicy::Activate) {
            pending->presentationPolicy = policy;
            static_cast<void>(repository.promoteStackingWindow(id));
            if (pending->window)
                pending->window->showFromManagement();
        }
        return true;
    }
    if (!repository.setRecordsHidden({id}, false).success)
        return false;
    if (policy == ScreenshotPinnedWindow::PresentationPolicy::Activate)
        static_cast<void>(repository.promoteStackingWindow(id));
    if (auto* window = liveWindow(id)) {
        if (policy == ScreenshotPinnedWindow::PresentationPolicy::PreserveFocus)
            window->showPreservingStacking();
        else
            window->showFromManagement();
        return true;
    }
    // The pending source coordinator replays this desired visibility after its first save.
    if (found->pending)
        return true;
    if (!repository.beginRestore(id).success)
        return false;
    if (!batch && stacking)
        batch = stacking->beginRestore(found->groupId, {id});
    const quint64 generation = ++m_nextRestoreGeneration;
    RestoringPin restoring;
    restoring.sourceIdentity = repository.sourceIdentity(id);
    restoring.groupId = found->groupId;
    restoring.createdUtc = found->createdUtc;
    restoring.generation = generation;
    restoring.stackingBatch = batch;
    restoring.presentationPolicy = policy;
    restoring.attentionPending = m_pendingAttention.remove(id);
    m_restoringIds.insert(id, std::move(restoring));
    queued = true;
    auto* repositoryGuard = &repository;
    const auto alive = m_restoreAlive;
    storage.pinnedFullImagePool().start(
        snow_shot::runtime::trackRuntimeWork([this, alive, repositoryGuard, id, generation]() {
            snow_shot::platform::applyApplicationQoSToCurrentThread();
            auto loaded = repositoryGuard->loadRecord(id);
            QImage preparedAnimationFrame;
            QTransform preparedAnimationTransform;
            if (loaded && loaded->animationSource) {
                ScreenshotClipboardContent content;
                content.image = loaded->image;
                content.animationSource = loaded->animationSource;
                if (!ScreenshotClipboardContentReader::prepareAnimationDisplay(
                        content, loaded->imageTransform, [alive] { return !alive->load(); })) {
                    loaded.reset();
                } else {
                    preparedAnimationFrame = std::move(content.preparedDisplayImage);
                    // Restore assigns the persisted matrix directly. The
                    // raster has normalized pixel bounds, while this fingerprint
                    // matches that exact matrix for atomic geometry setup.
                    preparedAnimationTransform = loaded->imageTransform;
                }
            }
            QMetaObject::invokeMethod(
                &snow_shot::storage::ApplicationStorage::instance(),
                snow_shot::runtime::trackRuntimeWork(
                    [this, alive, repositoryGuard, id, generation,
                     preparedAnimationFrame = std::move(preparedAnimationFrame),
                     preparedAnimationTransform, loaded = std::move(loaded)]() mutable {
                        if (!alive->load() || !m_restoringIds.contains(id) ||
                            m_restoringIds.value(id).generation != generation)
                            return;
                        auto& storage = snow_shot::storage::ApplicationStorage::instance();
                        if (!storage.isInitialized() ||
                            &storage.pinnedWindows() != repositoryGuard) {
                            cancelRestore(id);
                            return;
                        }
                        const auto found = storage.pinnedWindows().summary(id);
                        if (!found || found->pending || found->hidden ||
                            (m_groupManager && found->groupId != m_groupManager->activeGroupId()) ||
                            (loaded && loaded->groupId != found->groupId)) {
                            cancelRestore(id);
                            return;
                        }
                        if (!loaded) {
                            cancelRestore(id);
                            if (m_restoreFailure)
                                m_restoreFailure();
                            return;
                        }
                        if (auto* window = liveWindow(id)) {
                            const auto policy = m_restoringIds.value(id).presentationPolicy;
                            cancelRestore(id);
                            if (policy == ScreenshotPinnedWindow::PresentationPolicy::PreserveFocus)
                                window->showPreservingStacking();
                            else
                                window->showFromManagement();
                            return;
                        }
                        loaded->hidden = false;
                        if (!presentRestoredRecord(std::move(*loaded),
                                                   std::move(preparedAnimationFrame),
                                                   preparedAnimationTransform) &&
                            m_restoringIds.contains(id) &&
                            m_restoringIds.value(id).generation == generation) {
                            cancelRestore(id);
                            if (m_restoreFailure)
                                m_restoreFailure();
                        }
                    }),
                Qt::QueuedConnection);
        }));
    return true;
}

bool ScreenshotSelectionExportUiServices::presentRestoredRecord(
    snow_shot::storage::PinnedWindowRecord record, QImage initialPreparedAnimationFrame,
    QTransform initialPreparedAnimationTransform) {
    QScreen* targetScreen = restoreScreen(record);
    if (targetScreen == nullptr || record.nativeGeometry.isEmpty()) {
        return false;
    }
    const screenshot_pinned_restore_geometry::PlacementState restored =
        reconcileRestoreState(record, *targetScreen);
    const auto geometry = [targetScreen](const auto& placement) {
        QScreen* screen = snow_shot::presentation::pinnedDisplay(placement, targetScreen);
        return placement.isValid() && screen
                   ? snow_shot::presentation::pinnedWindowRect(placement, *screen)
                   : QRect();
    };
    ScreenshotPinnedWindow::Config config;
    config.nativeGeometry = geometry(restored.placement);
    config.placement = restored.placement;
    config.canvasSourceRect = record.canvasSourceRect;
    // The persisted content/surface rects describe the post-transform
    // frame. Presentation starts from the immutable source canvas and
    // reapplies the transform below, so use the source rect for the
    // containment contract during setup.
    config.contentCanvasRect = record.canvasSourceRect;
    config.surfaceCanvasRect = record.canvasSourceRect;
    config.initialWindowSize = record.initialWindowSize;
    config.screen = targetScreen;
    config.enableEditing = true;
    const auto restoredStyle = decodeScreenshotResultStyle(record.resultStyle);
    if (!restoredStyle)
        return false;
    config.resultStyle = *restoredStyle;
    config.borderAppearance = record.borderAppearance;
    config.checkerboardEnabled = record.checkerboardEnabled;
    if (!config.checkerboardEnabled && config.borderAppearance) {
        // Records predating the stored decision still identify selection shapes.
        config.checkerboardEnabled = screenshotSelectionNeedsCheckerboard(config.borderAppearance);
    }
    config.persistenceId = record.id;
    config.presentationPolicy = m_restoringIds.value(record.id).presentationPolicy;
    if (config.presentationPolicy == ScreenshotPinnedWindow::PresentationPolicy::Activate) {
        const auto desired =
            snow_shot::storage::ApplicationStorage::instance().pinnedWindows().stackingOrder(
                record.groupId);
        // The explicit request reserved foreground order when it was accepted. A later
        // user activation or new pin takes precedence over this slow load's completion.
        if (desired.isEmpty() || desired.first() != record.id)
            config.presentationPolicy = ScreenshotPinnedWindow::PresentationPolicy::PreserveFocus;
    }
    config.creationSource = record.creationSource;
    config.sourceIdentity = record.sourceIdentity;
    config.sourceCreatedUtc = record.createdUtc;
    config.restorePersistentState = true;
    config.persistedOpacityPercent = record.opacityPercent;
    config.persistedClickThroughOpacityPercent = record.clickThroughOpacityPercent;
    config.animationSource = record.animationSource;
    config.initialPreparedAnimationFrame = std::move(initialPreparedAnimationFrame);
    config.initialPreparedAnimationTransform = initialPreparedAnimationTransform;
    config.persistedAnimationSpeedPercent = record.animationSpeedPercent;
    config.persistedAnimationPlaying = record.animationPlaying;
    config.persistedExactInitialWindowSize = record.exactInitialWindowSize;
    config.persistedCropRect = record.cropRect;
    config.persistedScalePercent = record.scalePercent;
    config.persistedContentCanvasRect = record.contentCanvasRect;
    config.persistedImageTransform = record.imageTransform;
    config.persistedQuarterTurns = record.quarterTurns;
    config.persistedHideToTopMode = record.hideToTopMode;
    config.persistedHideToTopHandleNativeGeometry = geometry(restored.hideToTopPlacement);
    config.persistedHideToTopAccentIndex = record.hideToTopAccentIndex;
    config.persistedThumbnailMode = record.thumbnailMode;
    config.persistedClickThroughMode = record.clickThroughMode;
    config.persistedLockedMode = record.lockedMode;
    config.persistedAlwaysOnTop = record.alwaysOnTop;
    config.persistedShowBorder = record.showBorder;
    config.persistedShowShadow = record.showShadow;
    config.persistedTransparentLayerMode = record.transparentLayerMode;
    config.persistedPreThumbnailNativeGeometry = geometry(restored.preThumbnailPlacement);
    config.persistedPreThumbnailPlacement = restored.preThumbnailPlacement;
    config.persistedFirstCreationTextDpi = record.firstCreationTextDpi;
    config.persistedCanvasSession = record.canvasSession;
    config.persistedRecognitionResults = record.recognitionResults;
    config.persistedTextAnnotations = record.textAnnotations;
    config.persistedTextType = record.textType;
    config.persistedRecognitionVisible = record.recognitionVisible;
    config.persistedTranslationVisible = record.translationVisible;
    config.groupManager = m_groupManager;
    config.selectionController = m_selectionController.get();
    config.groupId = record.groupId;
    config.recognition = m_recognition;
    config.qrRecognition = m_qrRecognition;
    config.tableRecognition = m_tableRecognition;
    config.recognitionProvider = m_recognitionProvider;
    // A disk decode has a new QImage cache key, but the repository still owns
    // the same immutable source. Save state without replacing/re-encoding it.
    // Explicit content replacement uses replacementPersistenceWriter instead.
    applyPersistence(&config, record.id, true);
    configureVisibility(&config);

    std::shared_ptr<QTextDocument> formattedDocument;
    if (record.sourceKind == snow_shot::storage::PinnedWindowSourceKind::ClipboardText) {
        config.checkerboardEnabled = false;
        ScreenshotClipboardOriginalContent original;
        original.html = record.originalHtml;
        original.text = record.originalText;
        original.textStyle = record.textStyle;
        original.textFormat = record.textFormat;
        const auto rendered = prepareScreenshotPinnedText(original, record.firstCreationTextDpi,
                                                          captureScreenshotPinnedTextPreparation());
        if (!rendered.has_value() || !rendered->isValid()) {
            return false;
        }
        config.imageSource =
            ScreenshotImageSource::fromImage(rendered->image, record.canvasSourceRect);
        config.formattedTextDocument = rendered->formattedDocument;
        config.formattedPlainText = rendered->plainText;
        config.formattedTextDevicePixelRatio = record.firstCreationTextDpi;
        config.originalClipboardContent = std::move(original);
    } else {
        if (record.image.isNull()) {
            return false;
        }
        config.imageSource =
            ScreenshotImageSource::fromImage(record.image, record.canvasSourceRect);
        if (record.sourceKind == snow_shot::storage::PinnedWindowSourceKind::ClipboardImageFile) {
            config.originalClipboardContent.localFilePath = record.originalFilePath;
        }
    }
    auto* window = m_windowPool != nullptr ? m_windowPool->acquire(targetScreen) : nullptr;
    if (!window)
        return false;
    const QPointer<ScreenshotPendingPinCoordinator> lifetime(m_pendingPinCoordinator.get());
    const QPointer<ScreenshotPinnedWindow> windowGuard(window);
    auto* repositoryGuard = &snow_shot::storage::ApplicationStorage::instance().pinnedWindows();
    const quint64 generation = m_restoringIds.value(record.id).generation;
    m_restoringIds[record.id].window = window;
    // A close can arrive after the shell is presented and before its first frame.
    config.persistenceCloser = [this, lifetime, generation,
                                close = std::move(config.persistenceCloser)](const auto& snapshot) {
        if (lifetime && m_restoringIds.value(snapshot.id).generation == generation)
            cancelRestore(snapshot.id);
        if (close)
            close(snapshot);
    };
    trackSourceWindow(window, config.sourceIdentity);
    const bool presented = presentPinnedWindowAndSynchronize(
        m_windowPool.get(), window, config, m_showMainWindowRequested, m_imageSplittingRequested,
        m_imageEditingRequested, m_imageCompressionRequested, m_imageEditingSourceRequested,
        [this, lifetime, id = record.id, generation, windowGuard, repositoryGuard](bool success,
                                                                                   QImage) {
            if (lifetime.isNull())
                return;
            if (!m_restoringIds.contains(id) || m_restoringIds.value(id).generation != generation) {
                // Cancellation owns retirement. A pooled widget may already belong to a
                // replacement request, so an obsolete completion must not touch it.
                return;
            }
            auto& storage = snow_shot::storage::ApplicationStorage::instance();
            if (!storage.isInitialized() || &storage.pinnedWindows() != repositoryGuard) {
                cancelRestore(id);
                if (windowGuard)
                    windowGuard->close();
                return;
            }
            const auto found = storage.pinnedWindows().summary(id);
            if (!found || found->pending || found->hidden ||
                (m_groupManager && found->groupId != m_groupManager->activeGroupId())) {
                cancelRestore(id);
                if (windowGuard)
                    windowGuard->close();
                return;
            }
            const bool attention = m_restoringIds.value(id).attentionPending;
            const auto stackingBatch = m_restoringIds.take(id).stackingBatch;
            if (success) {
                if (!storage.pinnedWindows().markRestored(id).success && windowGuard)
                    windowGuard->close();
                else if (attention && windowGuard)
                    windowGuard->shakeForAttention();
            } else {
                storage.pinnedWindows().cancelRestore(id);
                if (m_restoreFailure)
                    m_restoreFailure();
            }
            if (auto* stacking = stackingCoordinator())
                stacking->settleRestore(stackingBatch, id);
        });
    return presented;
}

void ScreenshotSelectionExportUiServices::trackSourceWindow(
    ScreenshotPinnedWindow* window, const snow_shot::storage::PinnedSourceIdentity& identity) {
    if (!window || !identity.isValid())
        return;
    auto& windows = m_sourceWindows[identity.key];
    windows.append(window);
    const auto remove = [this, key = identity.key, window] {
        auto it = m_sourceWindows.find(key);
        if (it == m_sourceWindows.end())
            return;
        it->removeIf([window](const auto& candidate) { return !candidate || candidate == window; });
        if (it->isEmpty())
            m_sourceWindows.erase(it);
    };
    QObject::connect(window, &QObject::destroyed, m_pendingPinCoordinator.get(), remove);
    QObject::connect(window, &ScreenshotPinnedWindow::closingForPersistence,
                     m_pendingPinCoordinator.get(), remove);
}

ScreenshotPinnedWindow* ScreenshotSelectionExportUiServices::findDuplicatePin(
    const snow_shot::storage::PinnedSourceIdentity& identity) const {
    if (!identity.isValid())
        return nullptr;
    const auto it = m_sourceWindows.constFind(identity.key);
    if (it == m_sourceWindows.cend())
        return nullptr;
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    ScreenshotPinnedWindow* newest = nullptr;
    for (const auto& window : *it) {
        if (window && window->sourcePinAvailable() && window->sourceIdentity() == identity &&
            window->groupId() == group &&
            (!newest || window->sourceCreatedUtc() >= newest->sourceCreatedUtc()))
            newest = window;
    }
    return newest;
}

QSet<QString> ScreenshotSelectionExportUiServices::duplicateSourceKeys() const {
    QSet<QString> keys;
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    for (const auto& pending : m_restoringIds) {
        if (pending.groupId == group && pending.sourceIdentity.isValid())
            keys.insert(pending.sourceIdentity.key);
    }
    for (auto it = m_sourceWindows.cbegin(); it != m_sourceWindows.cend(); ++it) {
        if (findDuplicatePin({it.key()}))
            keys.insert(it.key());
    }
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (storage.isInitialized()) {
        const auto records = storage.pinnedWindows().summariesIncludingPending();
        for (const auto& record : records) {
            if (!record.hidden || record.ignored || record.groupId != group)
                continue;
            auto identity = storage.pinnedWindows().sourceIdentity(record.id);
            if (!identity.isValid())
                identity = m_pendingPinCoordinator->sourceIdentity(record.id);
            if (identity.isValid())
                keys.insert(identity.key);
        }
    }
    return keys;
}

QString ScreenshotSelectionExportUiServices::hiddenDuplicateId(
    const snow_shot::storage::PinnedSourceIdentity& identity) const {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return {};
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    const auto records = storage.pinnedWindows().summariesIncludingPending();
    QString newest;
    QDateTime created;
    for (const auto& record : records) {
        if (!record.hidden || record.ignored || record.groupId != group)
            continue;
        auto candidate = storage.pinnedWindows().sourceIdentity(record.id);
        if (!candidate.isValid())
            candidate = m_pendingPinCoordinator->sourceIdentity(record.id);
        if (candidate == identity && (newest.isEmpty() || record.createdUtc > created)) {
            newest = record.id;
            created = record.createdUtc;
        }
    }
    return newest;
}

bool ScreenshotSelectionExportUiServices::handleDuplicatePin(
    const snow_shot::storage::PinnedSourceIdentity& identity, const QString& action,
    bool& restored) {
    if (action == QStringLiteral("repeat_action"))
        return false;
    if (!identity.isValid())
        return false;
    auto* window = findDuplicatePin(identity);
    const QString group =
        m_groupManager ? m_groupManager->activeGroupId() : QStringLiteral("default");
    RestoringPin* pending = nullptr;
    for (auto& restoring : m_restoringIds) {
        if (restoring.sourceIdentity == identity && restoring.groupId == group &&
            (!window || restoring.createdUtc > window->sourceCreatedUtc()) &&
            (!pending || restoring.createdUtc > pending->createdUtc))
            pending = &restoring;
    }
    QString hiddenId = hiddenDuplicateId(identity);
    if (!hiddenId.isEmpty() && (window || pending)) {
        auto& repository = snow_shot::storage::ApplicationStorage::instance().pinnedWindows();
        const auto hidden = repository.summary(hiddenId);
        const QDateTime newestShown = pending ? pending->createdUtc : window->sourceCreatedUtc();
        if (hidden && hidden->createdUtc >= newestShown) {
            window = nullptr;
            pending = nullptr;
        } else {
            hiddenId.clear();
        }
    }
    if (!window && !pending && hiddenId.isEmpty())
        return false;
    if (action == QStringLiteral("restore_last_closed_window")) {
        if (!std::exchange(restored, true))
            restoreLastClosedWindow();
    } else if (action != QStringLiteral("none")) {
        if (pending)
            pending->attentionPending = true;
        else if (window)
            window->shakeForAttention();
        else {
            m_pendingAttention.insert(hiddenId);
            if (!restoreRecord(hiddenId, false)) {
                m_pendingAttention.remove(hiddenId);
                if (m_restoreFailure)
                    m_restoreFailure();
            }
        }
    }
    return true;
}

void ScreenshotSelectionExportUiServices::restoreLastClosedWindow() {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return;
    auto records = storage.pinnedWindows().summaries();
    std::sort(records.begin(), records.end(), [](const auto& a, const auto& b) {
        if (a.activitySequence != b.activitySequence)
            return a.activitySequence > b.activitySequence;
        return a.lastClosedUtc != b.lastClosedUtc ? a.lastClosedUtc > b.lastClosedUtc : a.id < b.id;
    });
    for (const auto& record : records) {
        if (!record.ignored || m_restoringIds.contains(record.id) ||
            (m_groupManager && record.groupId != m_groupManager->activeGroupId()))
            continue;
        if (!restoreRecord(record.id, false) && m_restoreFailure)
            m_restoreFailure();
        return;
    }
}

void ScreenshotSelectionExportUiServices::destroyRecords(const QVector<QString>& ids) {
    static_cast<void>(tryDestroyRecords(ids));
}

snow_shot::storage::StorageResult
ScreenshotSelectionExportUiServices::tryDestroyRecords(const QVector<QString>& ids) {
    auto* stacking = stackingCoordinator();
    if (stacking)
        stacking->beginMutation();
    const auto mutation = qScopeGuard([stacking] {
        if (stacking)
            stacking->endMutation();
    });
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (!storage.isInitialized())
        return snow_shot::storage::StorageResult::failure(
            QStringLiteral("Pinned-window storage is unavailable"));
    const auto result = storage.pinnedWindows().removeMany(ids);
    if (!result.success)
        return result;
    for (const auto& id : ids) {
        m_pendingPinCoordinator->cancel(id);
        cancelRestore(id);
        m_pendingAttention.remove(id);
        if (m_groupManager)
            m_groupManager->destroyWindow(id);
    }
    return snow_shot::storage::StorageResult::ok();
}
