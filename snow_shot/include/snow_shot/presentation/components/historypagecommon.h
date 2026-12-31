#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_HISTORYPAGECOMMON_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_HISTORYPAGECOMMON_H

#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "icon_core.h"
#include "widgets/button.h"
#include "widgets/image.h"

#include <QDate>
#include <QDateTime>
#include <QSet>
#include <QString>
#include <QVariant>
#include <QVector>
#include <functional>

class QAction;
class QBoxLayout;
class QLabel;
class QWidget;

namespace adqt::widgets {
class AdContextMenu;
class AdDateRangePicker;
class AdModal;
class AdPagination;
class AdPopconfirm;
class AdSegmented;
class AdSelect;
} // namespace adqt::widgets

namespace snow_shot::storage {
enum class HistoryViewMode;
}

namespace snow_shot::presentation::components::history_page {

class FavoriteButton final : public adqt::widgets::AdButton {
  public:
    explicit FavoriteButton(QWidget* parent);
    void setFavorite(bool favorite);
    void applyTheme(const styles::ThemeColorScheme& scheme);

  protected:
    // The committed history snapshot owns the checked state.
    void nextCheckState() override {}
    void changeEvent(QEvent* event) override;

  private:
    void updateIcon();
    void retranslateUi();
    QColor m_outline;
    QColor m_gold;
};

// Gallery metadata is generated only for rows queried by the viewer.
class PreviewModel final : public QAbstractListModel {
  public:
    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    void reset(int count, std::function<adqt::widgets::AdImageItem(int)> itemAt);

  private:
    int m_count = 0;
    std::function<adqt::widgets::AdImageItem(int)> m_itemAt;
};

inline constexpr int kWideEntryBreakpoint = 560;

enum class EntryActionId {
    Edit,
    Copy,
    Preview,
    Show,
    Delete,
    Pin,
    Stitch,
    Split,
    ImageEditing,
    ImageCompression,
    CopyImagePath,
    Reveal
};

struct EntryAction {
    QString objectName;
    QString text;
    adqt::icons::IconRef icon;
    QString tooltip = {};
    bool enabled = true;
    bool visible = true;
    bool danger = false;
};

struct DeletePrompt {
    QString title;
    QString body;
    QString accept;
    QString cancel;
};

void configureViewSwitch(adqt::widgets::AdSegmented* control, storage::HistoryViewMode mode);
[[nodiscard]] QString previewActionText();
void updateEntryButton(adqt::widgets::AdButton* button, const EntryAction& definition);
void addEntryAction(adqt::widgets::AdContextMenu* menu, EntryActionId id,
                    const EntryAction& definition, std::function<void()> activate);
void updateEntryMenu(adqt::widgets::AdContextMenu* menu,
                     const std::function<EntryAction(EntryActionId)>& definition);
[[nodiscard]] adqt::widgets::AdModal* createDeleteModal(QWidget* page, const QString& objectName);
void setDeletePrompt(adqt::widgets::AdPopconfirm* popconfirm, adqt::widgets::AdModal* modal,
                     const DeletePrompt& prompt);

struct SelectionControls {
    QWidget* bar = nullptr;
    QBoxLayout* layout = nullptr;
    QLabel* summary = nullptr;
    QWidget* actions = nullptr;
    adqt::widgets::AdButton* selectPage = nullptr;
    adqt::widgets::AdButton* deleteSelected = nullptr;
    adqt::widgets::AdButton* deselect = nullptr;
    adqt::widgets::AdPopconfirm* deleteConfirmation = nullptr;
};

struct PageRange {
    int first = 0;
    int last = 0;
};

struct TextControls {
    QLabel* title = nullptr;
    QLabel* count = nullptr;
    QLabel* selectionSummary = nullptr;
    QLabel* emptyTitle = nullptr;
    QLabel* emptyDescription = nullptr;
};

void configureSourceFilter(adqt::widgets::AdSelect* filter);
[[nodiscard]] QString revealActionText();
void showRevealFailure(QWidget* parent);
[[nodiscard]] QString copyImagePathActionText();
void copyImagePath(const QString& path, QWidget* parent);
void configureDateFilter(adqt::widgets::AdDateRangePicker* filter);
void configurePagination(adqt::widgets::AdPagination* pagination, int pageSize);
void configureSelectionAction(adqt::widgets::AdButton* button, bool destructive);
void updateBatchExportActions(QAction* copy, QAction* save, bool enabled);
void configureDeleteConfirmation(adqt::widgets::AdPopconfirm* confirmation);
void applyTextTheme(const TextControls& controls, const styles::ThemeColorScheme& scheme);
void applyEntryDescriptionFont(QLabel* label, const styles::ThemeColorScheme& scheme);

struct RecordFilter {
    QVariantList sources;
    QDate start;
    QDate end;

    [[nodiscard]] bool isEmpty() const;
    [[nodiscard]] bool matches(const QVariant& source, const QDateTime& timestamp) const;
};

[[nodiscard]] RecordFilter currentFilter(const adqt::widgets::AdSelect* sourceFilter,
                                         const adqt::widgets::AdDateRangePicker* dateFilter);
void updatePagination(adqt::widgets::AdPagination* pagination, int total, bool resetPage,
                      bool& updating);
[[nodiscard]] PageRange pageRange(const adqt::widgets::AdPagination* pagination, int total);
[[nodiscard]] bool isCurrentPageSelected(const QSet<QString>& selected,
                                         const QVector<QString>& pageIds);
void updateSelectionBar(const SelectionControls& controls, const QSet<QString>& selected,
                        const QVector<QString>& pageIds, bool canDelete, int availableWidth,
                        const QString& summary, const QString& deletePrompt);

} // namespace snow_shot::presentation::components::history_page

#endif // SNOW_SHOT_PRESENTATION_COMPONENTS_HISTORYPAGECOMMON_H
