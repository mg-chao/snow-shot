#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_PINNEDWINDOWMANAGEMENTPAGEWIDGET_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_PINNEDWINDOWMANAGEMENTPAGEWIDGET_H

#include "snow_shot/presentation/historybatchexportrequest.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "snow_shot/storage/pinnedwindowrepository.h"

#include <QHash>
#include <QPointer>
#include <QSet>
#include <QSize>
#include <QStringList>
#include <QWidget>
#include <functional>
#include <optional>
#include <stop_token>

class QAction;
class QBoxLayout;
class QLabel;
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
class AdModal;
class AdImageListModel;
class AdDateRangePicker;
class AdPagination;
class AdPopconfirm;
class AdSegmented;
class AdSelect;
} // namespace adqt::widgets

class PinnedWindowManagementDataSource : public QObject {
    Q_OBJECT

  public:
    using QObject::QObject;
    ~PinnedWindowManagementDataSource() override = default;
    virtual QVector<snow_shot::storage::PinnedWindowSummary> records() const = 0;
    virtual QVector<snow_shot::storage::PinnedWindowGroup> groups() const = 0;
    virtual void requestPreview(const QString& id, quint64 requestId, const QSize& targetSize) = 0;
    // Unknown revisions force a fresh row so custom sources cannot show a stale preview.
    virtual std::optional<quint64> previewRevision(const QString&) const {
        return std::nullopt;
    }
    virtual void requestFullImage(const QString& id, quint64 requestId, std::stop_token stop) = 0;
    virtual void cancelPreviews() {}
    virtual void cancelPreview(quint64) {}
    virtual void showRecord(const QString& id) = 0;
    virtual void showRecords(const QStringList& ids) = 0;
    // Resolve the path on the UI thread after any deferred file preparation finishes.
    virtual void prepareFileAccess(const QString&, std::function<void()> finished) {
        finished();
    }
    [[nodiscard]] virtual bool revealRecord(const QString&) {
        return false;
    }
    [[nodiscard]] virtual std::optional<QString> imagePath(const QString&) const {
        return std::nullopt;
    }
    virtual void removeRecords(const QVector<QString>& ids) = 0;

  signals:
    void changed();
    void previewReady(const QString& id, quint64 requestId, const QImage& image,
                      const QSize& naturalSize);
    void fullImageReady(const QString& id, quint64 requestId, const QImage& image);
};

class PinnedWindowManagementPageWidget final : public QWidget {
    Q_OBJECT

  public:
    explicit PinnedWindowManagementPageWidget(QWidget* parent = nullptr);
    PinnedWindowManagementPageWidget(PinnedWindowManagementDataSource* source, QWidget* parent);
    ~PinnedWindowManagementPageWidget() override;

    void refresh();
    void setBatchExportBusy(bool busy);
    void retranslateUi();
    void applyTheme(const snow_shot::presentation::styles::ThemeColorScheme& scheme);

  signals:
    void imageDragRequested(QObject* gesture,
                            const snow_shot::presentation::HistoryExportEntries& entries);
    void stitchImagesRequested(const QStringList& recordIds);
    void batchExportRequested(const snow_shot::presentation::HistoryBatchExportRequest& request);
    void splitRequested(const QString& recordId);
    void imageEditingRequested(const QString& recordId);
    void imageCompressionRequested(const QString& recordId);

  protected:
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    void handleSourceChanged();
    void captureActivePreviewRevision();
    void updateSkinBackgrounds();
    void rebuildFilteredRecords(bool resetPage);
    void rebuildPage();
    void rebuildEntries(bool updateRetained = true);
    class PinnedEntryCard;
    PinnedEntryCard* createListEntry(const QString& id);
    void rebuildPreview();
    void setViewMode(snow_shot::storage::HistoryViewMode mode);
    adqt::widgets::AdContextMenu* createEntryMenu(QWidget* owner, const QString& id, bool grid);
    void runEntryAction(snow_shot::presentation::components::history_page::EntryActionId action,
                        const QString& id, QWidget* anchor = nullptr);
    void requestGridEntryDeletion(const QString& id);
    void updateEntryDeletePrompt();
    void updateHeader();
    void updateSelectionBar();
    void updateBatchActions();
    void requestImageDrag(QObject* gesture, const QString& recordId);
    [[nodiscard]] QStringList selectedRecordIds() const;
    [[nodiscard]] std::optional<QString> selectedGroupId() const;
    void clearSelection();
    void selectCurrentPage();
    void handleEntrySelectionChanged(const QString& id, bool selected);
    void updateEntrySelection();
    void deleteSelected();
    void requestDeleteAll();
    QString sourceLabel(snow_shot::storage::PinnedWindowCreationSource source) const;

    QPointer<PinnedWindowManagementDataSource> m_source;
    snow_shot::storage::HistoryViewMode m_viewMode;
    QLabel* m_title = nullptr;
    QLabel* m_count = nullptr;
    adqt::widgets::AdSelect* m_sourceFilter = nullptr;
    adqt::widgets::AdDateRangePicker* m_dates = nullptr;
    adqt::widgets::AdPagination* m_pagination = nullptr;
    adqt::widgets::AdButton* m_refresh = nullptr;
    adqt::widgets::AdSegmented* m_viewSwitch = nullptr;
    adqt::widgets::AdButton* m_deleteAll = nullptr;
    adqt::widgets::AdPopconfirm* m_deleteAllConfirmation = nullptr;
    QWidget* m_selectionBar = nullptr;
    QWidget* m_selectionPanel = nullptr;
    QBoxLayout* m_selectionLayout = nullptr;
    QLabel* m_selectionSummary = nullptr;
    QWidget* m_selectionActions = nullptr;
    adqt::widgets::AdButton* m_deleteSelected = nullptr;
    adqt::widgets::AdButton* m_batchActionsButton = nullptr;
    QPointer<QAction> m_batchStitchAction;
    QPointer<QAction> m_batchPinAction;
    QPointer<QAction> m_batchCopyFilesAction;
    QPointer<QAction> m_batchSaveAction;
    adqt::widgets::AdButton* m_selectPage = nullptr;
    adqt::widgets::AdButton* m_deselect = nullptr;
    adqt::widgets::AdPopconfirm* m_deleteSelectedConfirmation = nullptr;
    adqt::widgets::AdPopconfirm* m_entryDeleteConfirmation = nullptr;
    QPointer<adqt::widgets::AdModal> m_gridDeleteConfirmation;
    QWidget* m_entries = nullptr;
    snow_shot::presentation::components::HistoryEntryViewport* m_entryViewport = nullptr;
    snow_shot::presentation::components::HistoryEntryGrid* m_entryGrid = nullptr;
    QLabel* m_emptyIcon = nullptr;
    QLabel* m_emptyTitle = nullptr;
    QLabel* m_emptyDescription = nullptr;
    QVector<snow_shot::storage::PinnedWindowSummary> m_records;
    QVector<snow_shot::storage::PinnedWindowSummary> m_filteredRecords;
    QVector<QString> m_pageIds;
    QHash<QString, QString> m_groupNames;
    quint64 m_previewGeneration = 0;
    QSet<QString> m_selected;
    snow_shot::presentation::styles::ThemeColorScheme m_scheme;
    qreal m_backgroundOpacity = 1.0;
    adqt::widgets::AdImageViewer* m_previewViewer = nullptr;
    snow_shot::presentation::components::history_page::PreviewModel* m_previewModel = nullptr;
    QHash<QString, int> m_recordIndices;
    QString m_previewAltText;
    QString m_activePreviewId;
    std::optional<quint64> m_activePreviewRevision;
    bool m_dirty = false;
    bool m_batchExportBusy = false;
    bool m_refreshQueued = false;
    bool m_updatingPagination = false;
};

#endif // SNOW_SHOT_PRESENTATION_COMPONENTS_PINNEDWINDOWMANAGEMENTPAGEWIDGET_H
