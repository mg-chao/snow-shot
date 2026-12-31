#include "snow_shot/presentation/components/historypagecommon.h"
#include "snow_shot/presentation/components/pagecontainerwidget.h"
#include "snow_shot/presentation/components/windowconfirmation.h"
#include "snow_shot/storage/settingsadapters.h"

#include "antd_icons.h"
#include "theme/theme_manager.h"
#include "widgets/button.h"
#include "widgets/context_menu.h"
#include "widgets/date_picker.h"
#include "widgets/pagination.h"
#include "widgets/popconfirm.h"
#include "widgets/segmented.h"
#include "widgets/select.h"
#include "widgets/message.h"

#include <QAction>
#include <QBoxLayout>
#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QLabel>
#include <QPalette>
#include <QSignalBlocker>
#include <QWidget>

#include <algorithm>
#include <utility>

namespace snow_shot::presentation::components::history_page {
namespace {
constexpr auto kEntryAction = "historyEntryAction";

void updateAction(QAction* action, const EntryAction& definition) {
    action->setText(definition.text);
    action->setToolTip(definition.tooltip.isEmpty() ? definition.text : definition.tooltip);
    action->setEnabled(definition.enabled);
    action->setVisible(definition.visible);
}
} // namespace

FavoriteButton::FavoriteButton(QWidget* parent) : AdButton(parent) {
    setObjectName(QStringLiteral("screenshotHistoryFavorite"));
    setButtonStyle(ButtonStyle::Text);
    setShape(Shape::Circle);
    setSizeClass(SizeClass::Small);
    setReferenceIconSize(QSize(18, 18));
    setCheckable(true);
    setCheckedUsesActiveStyle(false);
    setFocusPolicy(Qt::StrongFocus);
    setCursor(Qt::PointingHandCursor);
    retranslateUi();
}

void FavoriteButton::setFavorite(bool favorite) {
    if (isChecked() == favorite)
        return;
    setChecked(favorite);
    updateIcon();
    retranslateUi();
}

void FavoriteButton::applyTheme(const styles::ThemeColorScheme& scheme) {
    m_outline = scheme.map.colorTextSecondary;
    m_gold = adqt::theme::ThemeManager::instance().globalResolvedTheme().values.gold;
    updateIcon();
}

void FavoriteButton::updateIcon() {
    using adqt::icons::IconColors;
    setIconRef(isChecked() ? adqt::icons::antd::filled::Star(IconColors::primary(m_gold))
                           : adqt::icons::antd::outlined::Star(IconColors::primary(m_outline)));
}

void FavoriteButton::retranslateUi() {
    const QString label = isChecked()
                              ? QCoreApplication::translate("HistoryView", "Remove from Favorites")
                              : QCoreApplication::translate("HistoryView", "Add to Favorites");
    setToolTip(label);
    setAccessibleName(label);
}

void FavoriteButton::changeEvent(QEvent* event) {
    AdButton::changeEvent(event);
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
}

void configureViewSwitch(adqt::widgets::AdSegmented* control, storage::HistoryViewMode mode) {
    using storage::HistoryViewMode;
    namespace icons = adqt::icons::antd::outlined;
    const QSignalBlocker blocker(control);
    control->setAccessibleName(QCoreApplication::translate("HistoryView", "View mode"));
    const QString list = QCoreApplication::translate("HistoryView", "List");
    const QString grid = QCoreApplication::translate("HistoryView", "Grid");
    if (control->count() == 0) {
        const bool animated = control->animated();
        control->setAnimated(false);
        control->setOptions({{.value = QVariant::fromValue(HistoryViewMode::List),
                              .label = list,
                              .icon = icons::UnorderedList()},
                             {.value = QVariant::fromValue(HistoryViewMode::Grid),
                              .label = grid,
                              .icon = icons::Appstore()}});
        control->setCurrentValue(QVariant::fromValue(mode));
        control->setAnimated(animated);
    } else {
        control->setOptionLabel(0, list);
        control->setOptionLabel(1, grid);
    }
}

QString previewActionText() {
    return QCoreApplication::translate("HistoryView", "Preview");
}

void updateEntryButton(adqt::widgets::AdButton* button, const EntryAction& definition) {
    button->setText(definition.text);
    button->setEnabled(definition.enabled);
    button->setVisible(definition.visible);
    if (!definition.tooltip.isEmpty()) {
        button->setToolTip(definition.tooltip);
        button->setAccessibleName(definition.tooltip);
    }
}

void addEntryAction(adqt::widgets::AdContextMenu* menu, EntryActionId id,
                    const EntryAction& definition, std::function<void()> activate) {
    auto* action = menu->addItem(definition.text, definition.icon);
    action->setProperty(kEntryAction, static_cast<int>(id));
    action->setObjectName(definition.objectName);
    updateAction(action, definition);
    if (definition.danger)
        menu->setActionDanger(action);
    QObject::connect(action, &QAction::triggered, menu, std::move(activate));
}

void updateEntryMenu(adqt::widgets::AdContextMenu* menu,
                     const std::function<EntryAction(EntryActionId)>& definition) {
    for (auto* action : menu->actions()) {
        const QVariant id = action->property(kEntryAction);
        if (id.isValid())
            updateAction(action, definition(static_cast<EntryActionId>(id.toInt())));
    }
}

adqt::widgets::AdModal* createDeleteModal(QWidget* page, const QString& objectName) {
    auto* modal = modal_window::createConfirmation(page, page->window());
    modal->setObjectName(objectName);
    modal->setAcceptAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
    modal->setCloseOnEscape(true);
    return modal;
}

void setDeletePrompt(adqt::widgets::AdPopconfirm* popconfirm, adqt::widgets::AdModal* modal,
                     const DeletePrompt& prompt) {
    using Button = adqt::widgets::AdPopconfirm::StandardButton;
    if (popconfirm) {
        popconfirm->setText(prompt.title);
        popconfirm->setInformativeText(prompt.body);
        popconfirm->setButtonText(Button::Ok, prompt.accept);
        popconfirm->setButtonText(Button::Cancel, prompt.cancel);
    }
    if (modal) {
        modal->setWindowTitle(prompt.title);
        modal->setText(prompt.body);
        modal->setAcceptText(prompt.accept);
        modal->setRejectText(prompt.cancel);
    }
}

int PreviewModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : m_count;
}

QVariant PreviewModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_count || !m_itemAt)
        return {};
    if (role == adqt::widgets::AdImageItemRoles::SourceRole)
        return m_itemAt(index.row()).source;
    if (role == adqt::widgets::AdImageItemRoles::AltTextRole || role == Qt::DisplayRole)
        return m_itemAt(index.row()).altText;
    return {};
}

void PreviewModel::reset(int count, std::function<adqt::widgets::AdImageItem(int)> itemAt) {
    beginResetModel();
    m_count = count;
    m_itemAt = std::move(itemAt);
    endResetModel();
}

QString revealActionText() {
#ifdef Q_OS_WIN
    return QCoreApplication::translate("HistoryFileLocation", "Open in Explorer");
#elif defined(Q_OS_MACOS)
    return QCoreApplication::translate("HistoryFileLocation", "Reveal in Finder");
#else
    return QCoreApplication::translate("HistoryFileLocation", "Open containing folder");
#endif
}

void showRevealFailure(QWidget* parent) {
    adqt::widgets::AdMessage::Request request;
    request.key = QStringLiteral("historyRevealFailure");
    request.content = QCoreApplication::translate("HistoryFileLocation",
                                                  "Unable to open this entry's file location");
    adqt::widgets::AdMessageService::error(std::move(request), parent->window());
}

QString copyImagePathActionText() {
    return QCoreApplication::translate("HistoryFileLocation", "Copy image path");
}

void copyImagePath(const QString& path, QWidget* parent) {
    const QFileInfo file(path);
    if (!path.isEmpty() && file.isFile()) {
        QGuiApplication::clipboard()->setText(QDir::toNativeSeparators(file.absoluteFilePath()));
        return;
    }
    adqt::widgets::AdMessage::Request request;
    request.key = QStringLiteral("historyCopyImagePathFailure");
    request.content = QCoreApplication::translate("HistoryFileLocation",
                                                  "Unable to copy this entry's image path");
    adqt::widgets::AdMessageService::error(std::move(request), parent->window());
}

void configureSourceFilter(adqt::widgets::AdSelect* filter) {
    filter->setMode(adqt::widgets::AdSelect::Mode::Multiple);
    filter->setAllowClear(true);
    filter->setMaxTagCount(1);
    filter->setMinimumWidth(140);
    filter->setMaximumWidth(170);
}

void configureDateFilter(adqt::widgets::AdDateRangePicker* filter) {
    filter->setAllowClear(true);
    filter->setMinimumWidth(220);
    filter->setMaximumWidth(260);
}

void configurePagination(adqt::widgets::AdPagination* pagination, int pageSize) {
    pagination->setPageSize(pageSize);
    pagination->setPageSizeOptions({10, 20, 50});
    pagination->setSizeChangerMode(adqt::widgets::AdPagination::SizeChangerMode::Always);
    pagination->setAlignment(adqt::widgets::AdPagination::Alignment::End);
    pagination->setResponsive(true);
}

void configureSelectionAction(adqt::widgets::AdButton* button, bool destructive) {
    button->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Link);
    button->setAccentRole(destructive ? adqt::widgets::AdButton::AccentRole::Danger
                                      : adqt::widgets::AdButton::AccentRole::Primary);
    button->setContentPaddingEnabled(false);
}

void updateBatchExportActions(QAction* copy, QAction* save, bool enabled) {
    const auto update = [enabled](QAction* action, const QString& text) {
        action->setText(text);
        action->setToolTip(text);
        action->setEnabled(enabled);
    };
    if (copy)
        update(copy, QCoreApplication::translate("HistoryBatchExport", "Copy files to clipboard"));
    if (save)
        update(save, QCoreApplication::translate("HistoryBatchExport", "Save as file"));
}

void configureDeleteConfirmation(adqt::widgets::AdPopconfirm* confirmation) {
    confirmation->setButtonAccentRole(adqt::widgets::AdPopconfirm::StandardButton::Ok,
                                      adqt::widgets::AdButton::AccentRole::Danger);
}

void applyTextTheme(const TextControls& controls, const styles::ThemeColorScheme& scheme) {
    auto setColor = [](QLabel* label, const QColor& color) {
        QPalette palette = label->palette();
        palette.setColor(QPalette::WindowText, color);
        label->setPalette(palette);
    };
    auto setFont = [](QLabel* label, int pixelSize, QFont::Weight weight) {
        QFont font = label->font();
        font.setPixelSize(pixelSize);
        font.setWeight(weight);
        label->setFont(font);
    };

    setColor(controls.title, scheme.map.colorText);
    setFont(controls.title, scheme.metricAlias.fontSizeHeading4, QFont::DemiBold);
    setColor(controls.count, scheme.map.colorTextSecondary);
    setFont(controls.count, scheme.metricAlias.fontSize, QFont::Normal);
    setColor(controls.selectionSummary, scheme.map.colorTextTertiary);
    setFont(controls.selectionSummary, scheme.metricAlias.fontSize, QFont::Normal);
    controls.selectionSummary->setMinimumHeight(scheme.metricMap.font.fontHeight);
    setColor(controls.emptyTitle, scheme.map.colorText);
    setFont(controls.emptyTitle, scheme.metricAlias.fontSizeLG, QFont::DemiBold);
    setColor(controls.emptyDescription, scheme.map.colorTextSecondary);
}

void applyEntryDescriptionFont(QLabel* label, const styles::ThemeColorScheme& scheme) {
    // Keep entry descriptions compact instead of inheriting the application body font.
    QFont font = label->font();
    font.setPixelSize(scheme.metricAlias.fontSizeSM);
    font.setWeight(QFont::Normal);
    label->setFont(font);
}

bool RecordFilter::isEmpty() const {
    return sources.isEmpty() && !start.isValid() && !end.isValid();
}

bool RecordFilter::matches(const QVariant& source, const QDateTime& timestamp) const {
    if (!sources.isEmpty() && !sources.contains(source)) {
        return false;
    }
    // Initial display has no date constraint. Only resolve the platform's local
    // timezone when an active date filter actually needs the local date.
    if (!start.isValid() && !end.isValid()) {
        return true;
    }
    const QDate date = timestamp.toLocalTime().date();
    return (!start.isValid() || date >= start) && (!end.isValid() || date <= end);
}

RecordFilter currentFilter(const adqt::widgets::AdSelect* sourceFilter,
                           const adqt::widgets::AdDateRangePicker* dateFilter) {
    return {sourceFilter->currentValues(), dateFilter->startDate(), dateFilter->endDate()};
}

void updatePagination(adqt::widgets::AdPagination* pagination, int total, bool resetPage,
                      bool& updating) {
    updating = true;
    if (resetPage) {
        pagination->setCurrentPage(1);
    }
    pagination->setTotal(total);
    updating = false;
}

PageRange pageRange(const adqt::widgets::AdPagination* pagination, int total) {
    const int first = std::max(0, (pagination->currentPage() - 1) * pagination->pageSize());
    return {first, std::min(first + pagination->pageSize(), total)};
}

bool isCurrentPageSelected(const QSet<QString>& selected, const QVector<QString>& pageIds) {
    if (pageIds.isEmpty()) {
        return false;
    }
    for (const QString& id : pageIds) {
        if (!selected.contains(id)) {
            return false;
        }
    }
    return true;
}

void updateSelectionBar(const SelectionControls& controls, const QSet<QString>& selected,
                        const QVector<QString>& pageIds, bool canDelete, int availableWidth,
                        const QString& summary, const QString& deletePrompt) {
    const int count = static_cast<int>(selected.size());
    PageContainerWidget::setStickyWidgetEnabled(controls.bar, count > 0);
    controls.summary->setText(summary);
    controls.bar->setAccessibleName(summary);
    controls.deleteConfirmation->setText(deletePrompt);
    controls.selectPage->setEnabled(!pageIds.isEmpty() &&
                                    !isCurrentPageSelected(selected, pageIds));
    controls.deleteSelected->setEnabled(canDelete && count > 0);
    controls.deleteConfirmation->setEnabled(canDelete && count > 0);
    controls.deselect->setEnabled(count > 0);
    const bool wide = availableWidth >= kWideEntryBreakpoint;
    controls.layout->setDirection(wide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    controls.layout->setAlignment(controls.summary, wide ? Qt::AlignVCenter : Qt::AlignLeft);
    controls.layout->setAlignment(controls.actions, wide ? Qt::AlignRight | Qt::AlignVCenter
                                                         : Qt::AlignRight | Qt::AlignTop);
}

} // namespace snow_shot::presentation::components::history_page
