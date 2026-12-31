#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_SCREENSHOTHISTORYPAGEWIDGET_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_SCREENSHOTHISTORYPAGEWIDGET_H

#include "snow_shot/presentation/historybatchexportrequest.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "snow_shot/storage/capturehistorytypes.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"

#include <QDate>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QMetaType>
#include <QSet>
#include <QVector>
#include <QWidget>

#include <optional>

struct ScreenshotHistoryAssetResolution {
    QString recordId;
    std::optional<snow_shot::storage::CaptureHistoryAssetSet> assets;
};
Q_DECLARE_METATYPE(ScreenshotHistoryAssetResolution)
Q_DECLARE_METATYPE(QVector<ScreenshotHistoryAssetResolution>)

struct ScreenshotHistoryResultResolution {
    QString recordId;
    std::shared_ptr<ScreenshotClipboardPayload> payload;
};
Q_DECLARE_METATYPE(ScreenshotHistoryResultResolution)

class QEvent;
class QAction;
class QBoxLayout;
class QLabel;
class QResizeEvent;
class QShowEvent;
class QHideEvent;
class QVBoxLayout;
namespace snow_shot::presentation::components {
class HistoryEntryGrid;
class HistoryEntryViewport;
namespace history_page {
enum class EntryActionId;
class PreviewModel;
} // namespace history_page
} // namespace snow_shot::presentation::components
namespace snow_shot::storage {
enum class HistoryViewMode;
}
namespace adqt::widgets {
class AdButton;
class AdContextMenu;
class AdImageViewer;
class AdImageListModel;
class AdDateRangePicker;
class AdPagination;
class AdPopconfirm;
class AdScrollArea;
class AdImageLoader;
class AdModal;
class AdSegmented;
class AdSelect;
} // namespace adqt::widgets

class ScreenshotHistoryPageDataSource : public QObject {
    Q_OBJECT

  public:
    using QObject::QObject;
    ~ScreenshotHistoryPageDataSource() override = default;

    // Cancels page-facing work submitted by the current request generation.
    virtual void cancelPending() {}

    [[nodiscard]] virtual snow_shot::storage::CaptureHistorySnapshot snapshot() const = 0;
    [[nodiscard]] virtual std::optional<snow_shot::storage::CaptureHistoryAssetSet>
    displayAssets(const snow_shot::storage::CaptureHistoryRecord& record) const = 0;
    virtual bool supportsAsyncDisplayAssets() const {
        return false;
    }
    virtual void requestDisplayAssets(const QVector<snow_shot::storage::CaptureHistoryRecord>&,
                                      quint64) {}
    virtual void requestResultImage(const snow_shot::storage::CaptureHistoryRecord&, quint64) {}
    virtual void toggleFavorite(const QString& id) = 0;
    [[nodiscard]] virtual bool revealRecord(const QString&) {
        return false;
    }
    [[nodiscard]] virtual bool requestRemove(const QVector<QString>& ids, quint64 revision) = 0;
    virtual void reportReadFailure(const snow_shot::storage::CaptureHistoryRecord&,
                                   const QString&) {}
    [[nodiscard]] virtual bool requestClear(quint64 revision) = 0;

  signals:
    void historyChanged();
    void writeFailed(const QString& message);
    void clearFinished(bool success, const QString& error);
    void displayAssetsReady(quint64 generation,
                            const QVector<ScreenshotHistoryAssetResolution>& resolutions);
    void resultImageReady(quint64 generation, const ScreenshotHistoryResultResolution& resolution);
};

class ScreenshotHistoryPageWidget final : public QWidget {
    Q_OBJECT

  public:
    explicit ScreenshotHistoryPageWidget(QWidget* parent = nullptr);
    ScreenshotHistoryPageWidget(ScreenshotHistoryPageDataSource* dataSource, QWidget* parent);
    ~ScreenshotHistoryPageWidget() override;

    void refresh();
    void setActive(bool active);
    void setBatchExportBusy(bool busy);
    [[nodiscard]] bool isActive() const;
    void applyTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme);
    void retranslateUi();

  signals:
    void imageDragRequested(QObject* gesture,
                            const snow_shot::presentation::HistoryExportEntries& entries);
    void editRequested(const QString& recordId);
    void pinRequested(const QString& recordId);
    void stitchImagesRequested(const QVector<snow_shot::storage::CaptureHistoryRecord>& records);
    void batchExportRequested(const snow_shot::presentation::HistoryBatchExportRequest& request);
    void splitRequested(const snow_shot::storage::CaptureHistoryRecord& record);
    void imageEditingRequested(const snow_shot::storage::CaptureHistoryRecord& record);
    void imageCompressionRequested(const snow_shot::storage::CaptureHistoryRecord& record);

  protected:
    void changeEvent(QEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

  private:
    void cancelPendingLoads();
    void updateSkinBackgrounds();
    void rebuildFilteredRecords(bool resetPage);
    void rebuildPage();
    void rebuildEntries(bool updateRetained = true);
    void rebuildPreview(bool recordsOrModeChanged = false);
    void requestImageDrag(QObject* gesture, const QString& recordId);
    [[nodiscard]] const snow_shot::storage::CaptureHistoryRecord*
    filteredRecord(const QString& id) const;
    void setViewMode(snow_shot::storage::HistoryViewMode mode);
    adqt::widgets::AdContextMenu* createGridMenu(QWidget* tile, const QString& id);
    void runEntryAction(snow_shot::presentation::components::history_page::EntryActionId action,
                        const QString& id);
    void toggleFavorite(const QString& id);
    enum class DeleteScope { Entry, Selection, All };
    struct PendingDeletion {
        DeleteScope scope;
        QVector<QString> ids;
        bool includesFavorites = false;
    };
    void confirmDeletion(DeleteScope scope, const QString& id = {});
    void updateDeletePrompt();
    void acceptDeletion(DeleteScope scope);
    void dismissDeletion();
    void updateHeader();
    void updateSelectionBar();
    void updateBatchActions();
    [[nodiscard]] QVector<snow_shot::storage::CaptureHistoryRecord> selectedRecords() const;
    void updateEntrySelection();
    void clearSelection();
    void selectCurrentPage();
    void handleEntrySelectionChanged(const QString& entryId, bool selected);
    void handleHistoryChanged();
    void handleDisplayAssetsReady(quint64 generation,
                                  const QVector<ScreenshotHistoryAssetResolution>& resolutions);
    void handleResultImageReady(quint64 generation,
                                const ScreenshotHistoryResultResolution& resolution);
    void copyEntry(const snow_shot::storage::CaptureHistoryRecord& record);
    void queueRefresh();
    void updateEmptyStateText();
    void updateEmptyStateMinimumHeight();

    QLabel* m_titleLabel = nullptr;
    QLabel* m_countLabel = nullptr;
    adqt::widgets::AdSegmented* m_favoriteFilter = nullptr;
    adqt::widgets::AdSelect* m_sourceFilter = nullptr;
    adqt::widgets::AdDateRangePicker* m_dateRangeFilter = nullptr;
    adqt::widgets::AdSegmented* m_viewSwitch = nullptr;
    adqt::widgets::AdButton* m_deleteAllButton = nullptr;
    adqt::widgets::AdButton* m_refreshButton = nullptr;
    adqt::widgets::AdPopconfirm* m_deleteAllConfirmation = nullptr;
    QWidget* m_selectionBar = nullptr;
    QWidget* m_selectionPanel = nullptr;
    QLabel* m_selectionSummary = nullptr;
    QWidget* m_selectionActions = nullptr;
    QBoxLayout* m_selectionBarLayout = nullptr;
    adqt::widgets::AdButton* m_deleteSelectedButton = nullptr;
    adqt::widgets::AdButton* m_selectAllButton = nullptr;
    adqt::widgets::AdButton* m_batchActionsButton = nullptr;
    QPointer<QAction> m_batchStitchAction;
    QPointer<QAction> m_batchPinAction;
    QPointer<QAction> m_batchCopyFilesAction;
    QPointer<QAction> m_batchSaveAction;
    adqt::widgets::AdButton* m_deselectAllButton = nullptr;
    adqt::widgets::AdPopconfirm* m_deleteSelectedConfirmation = nullptr;
    std::optional<PendingDeletion> m_pendingDeletion;
    QPointer<adqt::widgets::AdModal> m_deleteModal;
    adqt::widgets::AdScrollArea* m_scrollArea = nullptr;
    QWidget* m_entriesHost = nullptr;
    QVBoxLayout* m_entriesLayout = nullptr;
    snow_shot::presentation::components::HistoryEntryViewport* m_entryViewport = nullptr;
    snow_shot::presentation::components::HistoryEntryGrid* m_entryGrid = nullptr;
    QLabel* m_emptyIcon = nullptr;
    QLabel* m_emptyTitle = nullptr;
    QLabel* m_emptyDescription = nullptr;
    adqt::widgets::AdPagination* m_pagination = nullptr;
    QVector<snow_shot::storage::CaptureHistoryRecord> m_records;
    quint64 m_revision = 0;
    QVector<snow_shot::storage::CaptureHistoryRecord> m_filteredRecords;
    struct RecordPosition {
        int recordIndex;
        int previewRow;
    };
    QHash<QString, RecordPosition> m_recordPositions;
    QPointer<ScreenshotHistoryPageDataSource> m_dataSource;
    snow_shot::storage::HistoryViewMode m_viewMode;
    QVector<QString> m_pageRecordIds;
    QSet<QString> m_selectedRecordIds;
    QHash<QString, std::optional<snow_shot::storage::CaptureHistoryAssetSet>> m_resolvedAssets;
    snow_shot::presentation::styles::ThemeColorScheme m_colorScheme;
    qreal m_backgroundOpacity = 1.0;
    bool m_active = false;
    bool m_batchExportBusy = false;
    bool m_dirty = true;
    bool m_refreshQueued = false;
    adqt::widgets::AdImageViewer* m_previewViewer = nullptr;
    snow_shot::presentation::components::history_page::PreviewModel* m_previewModel = nullptr;
    QString m_previewResultText;
    QString m_previewDisplayText;
    QString m_previewCoverText;
    bool m_updatingPagination = false;
    quint64 m_assetGeneration = 0;
    quint64 m_resultGeneration = 0;
    QSet<QString> m_pendingAssetIds;
    QSet<QString> m_pendingResultRecordIds;
    int m_emptyStateMinimumHeight = 0;
};

// Diagnostics for the dedicated history executor. These counters include both
// running and queued work and are intentionally read-only to callers.
[[nodiscard]] int screenshotHistoryPendingJobCount();
[[nodiscard]] adqt::widgets::AdImageLoader*
createScreenshotHistoryImageLoader(const snow_shot::storage::CaptureHistoryRecord& record,
                                   ScreenshotHistoryPageDataSource* dataSource, QObject* parent);
[[nodiscard]] int screenshotHistoryWorkerCount();
[[nodiscard]] int screenshotHistoryWorkerExpiryTimeout();

// Drains the shared history executor and rejects every later submission, so no
// history task can run once application teardown begins. Call during shutdown,
// before the storage those tasks read is torn down.
void shutdownScreenshotHistoryTasks();

#endif // SNOW_SHOT_PRESENTATION_COMPONENTS_SCREENSHOTHISTORYPAGEWIDGET_H
