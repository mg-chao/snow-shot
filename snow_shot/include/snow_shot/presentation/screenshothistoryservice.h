#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTHISTORYSERVICE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTHISTORYSERVICE_H

#include "snow_shot/presentation/screenshothistorytypes.h"
#include "snow_shot/storage/capturehistoryrepository.h"

#include <QObject>
#include <QSet>
#include <QString>
#include <QVector>

#include <functional>
#include <future>
#include <optional>

class ScreenshotDisplaySession;
class ScreenshotGeometryMapper;
class ScreenshotInteractionState;
class ScreenshotHistoryValidationQueue;
class ScreenshotSelectionModel;
class SnowCanvasRuntime;

struct ScreenshotSelectionRestoreTarget {
    QRect bounds;
    QPoint canvasOrigin;
    bool canvasUsesPoints = false;

    [[nodiscard]] static ScreenshotSelectionRestoreTarget
    fromDisplays(const ScreenshotDisplaySession& displays,
                 const ScreenshotGeometryMapper& geometry);
};

struct ScreenshotHistoryServiceContext {
    ScreenshotDisplaySession& displays;
    SnowCanvasRuntime& runtime;
    ScreenshotSelectionModel& selection;
    ScreenshotInteractionState& interaction;
    ScreenshotIntelligentSelectionModel& intelligentSelection;
    std::function<void()> presentationChanged = []() {};
    std::function<void(bool)> loadingStateChanged = [](bool) {};
    std::function<void()> intelligentSelectionRequested = []() {};
};

class ScreenshotHistoryService final : public QObject {
  public:
    using Clock = std::function<QDateTime()>;

    explicit ScreenshotHistoryService(ScreenshotHistoryServiceContext context,
                                      QString storageRoot = {}, Clock clock = {});
    ScreenshotHistoryService(ScreenshotHistoryServiceContext context,
                             snow_shot::storage::CaptureHistoryRepository& repository,
                             Clock clock = {});
    ~ScreenshotHistoryService();

    [[nodiscard]] std::optional<ScreenshotHistoryEntry>
    snapshotCurrent(bool persistent, std::optional<QRect> scrollingViewport = std::nullopt) const;
    void commit(ScreenshotHistoryEntry entry);
    [[nodiscard]] bool navigateToRecord(const QString& recordId);
    [[nodiscard]] bool canNavigatePrevious();
    [[nodiscard]] bool navigatePrevious();
    [[nodiscard]] bool navigateNext();
    [[nodiscard]] bool viewingHistoricalScreenshot() const;
    [[nodiscard]] bool navigationInProgress() const;
    void resetCaptureNavigation();
    void drainPendingWrites();
    void refreshMetadata();
    [[nodiscard]] bool presentTransientEntry(const ScreenshotHistoryEntry& entry);
    [[nodiscard]] std::optional<ScreenshotSelectionParams>
    latestSelectionParams(const ScreenshotSelectionRestoreTarget& target);
    // Returns native desktop coordinates without advancing the editor's selection browser.
    [[nodiscard]] std::optional<ScreenshotSelectionParams> selectionForRepeatCapture(
        const ScreenshotDisplaySession& displays, const ScreenshotGeometryMapper& geometry,
        const std::optional<snow_shot::storage::CaptureHistoryRecord>& pendingDirectCapture);
    [[nodiscard]] bool browsePreviousSelection(
        const ScreenshotSelectionRestoreTarget& target,
        const std::function<bool(const ScreenshotSelectionParams&)>& applySelection);
    [[nodiscard]] bool browseNextSelection(
        const ScreenshotSelectionRestoreTarget& target,
        const std::function<bool(const ScreenshotSelectionParams&)>& applySelection);
    void resetSelectionNavigation();

  private:
    friend class ScreenshotHistoryServiceTestAccess;

    struct PendingWrite {
        QString entryId;
        std::shared_future<snow_shot::storage::CaptureHistoryPublishResult> result;
    };

    [[nodiscard]] QRect currentCanvasBounds() const;
    [[nodiscard]] bool ensureLiveEndpoint();
    [[nodiscard]] bool navigateTo(int index);
    [[nodiscard]] bool applyEntry(const ScreenshotHistoryEntry& entry,
                                  const ScreenshotSelectionModel* liveSelection = nullptr);
    void finishPersistentNavigation(quint64 generation, int index, const QString& entryId,
                                    std::optional<ScreenshotHistoryEntry> entry);
    void reapCompletedLoads();
    void drainPendingLoads();
    void initializeRepository();
    void reapCompletedWrites();
    void scheduleWrite(ScreenshotHistoryEntry entry);
    [[nodiscard]] std::shared_future<snow_shot::storage::CaptureHistoryPublishResult>
    pendingWriteFor(const QString& entryId) const;
    [[nodiscard]] bool
    browseSelection(const ScreenshotSelectionRestoreTarget& target, bool previous,
                    const std::function<bool(const ScreenshotSelectionParams&)>& applySelection);

    ScreenshotHistoryServiceContext m_context;
    std::unique_ptr<snow_shot::storage::CaptureHistoryRepository> m_ownedRepository;
    snow_shot::storage::CaptureHistoryRepository* m_repository = nullptr;
    std::unique_ptr<ScreenshotHistoryValidationQueue> m_validationQueue;
    Clock m_clock;
    QVector<snow_shot::storage::CaptureHistoryRecord> m_entries;
    QSet<QString> m_unreadableEntries;
    struct LiveEndpoint;
    std::unique_ptr<LiveEndpoint> m_liveEndpoint;
    int m_navigationIndex = -1;
    quint64 m_navigationGeneration = 0;
    bool m_navigationInProgress = false;
    QString m_selectionNavigationId;
    quint64 m_selectionNavigationGeneration = 0;
    quint64 m_selectionNavigationRevision = 0;
    quint64 m_selectionNavigationModeRevision = 0;
    std::vector<std::future<void>> m_pendingLoads;
    std::vector<PendingWrite> m_pendingWrites;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTHISTORYSERVICE_H
