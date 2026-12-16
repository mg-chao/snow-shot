#include "select_models.h"

#include <QAbstractItemModel>
#include <QtGlobal>

namespace adqt::widgets::detail {

namespace {

QModelIndex underlyingIndexForRow(QAbstractItemModel* model, int row, int column) {
  return model ? model->index(row, column) : QModelIndex();
}

QString optionFieldValue(const AdSelect::Option& option, const QString& field) {
  if (field == QStringLiteral("label")) {
    const QString label = option.label.trimmed();
    return label.isEmpty() ? option.value.toString().trimmed() : label;
  }
  if (field == QStringLiteral("value")) {
    return option.value.toString().trimmed();
  }
  return option.metadata.value(field).toString();
}

}  // namespace

SelectCompositeModel::SelectCompositeModel(QObject* parent) : QAbstractListModel(parent) {}

void SelectCompositeModel::setPrimaryModel(QAbstractItemModel* model) {
  reconnectSourceModel(&primaryModel_, model);
}

void SelectCompositeModel::setOverlayModel(QAbstractItemModel* model) {
  reconnectSourceModel(&overlayModel_, model);
}

void SelectCompositeModel::setPrimaryColumn(int column) {
  const int normalized = qMax(0, column);
  if (primaryColumn_ == normalized) {
    return;
  }
  primaryColumn_ = normalized;
  resetFromSourceChange();
}

int SelectCompositeModel::rowCount(const QModelIndex& parent) const {
  if (parent.isValid()) {
    return 0;
  }
  const int primaryRows = primaryModel_ ? primaryModel_->rowCount() : 0;
  const int overlayRows = overlayModel_ ? overlayModel_->rowCount() : 0;
  return primaryRows + overlayRows;
}

QModelIndex SelectCompositeModel::index(int row, int column, const QModelIndex& parent) const {
  if (parent.isValid() || column != 0 || row < 0 || row >= rowCount()) {
    return QModelIndex();
  }
  return createIndex(row, column);
}

QVariant SelectCompositeModel::data(const QModelIndex& index, int role) const {
  const QModelIndex underlying = mapToUnderlying(index);
  return underlying.isValid() ? underlying.data(role) : QVariant();
}

Qt::ItemFlags SelectCompositeModel::flags(const QModelIndex& index) const {
  const QModelIndex underlying = mapToUnderlying(index);
  return underlying.isValid() ? underlying.model()->flags(underlying) : Qt::NoItemFlags;
}

QMap<int, QVariant> SelectCompositeModel::itemData(const QModelIndex& index) const {
  const QModelIndex underlying = mapToUnderlying(index);
  if (!underlying.isValid() || !underlying.model()) {
    return {};
  }
  return underlying.model()->itemData(underlying);
}

QModelIndex SelectCompositeModel::mapToUnderlying(const QModelIndex& index) const {
  if (!index.isValid()) {
    return QModelIndex();
  }

  const int row = index.row();
  const int primaryRows = primaryModel_ ? primaryModel_->rowCount() : 0;
  if (row < primaryRows) {
    return underlyingIndexForRow(primaryModel_, row, primaryColumn_);
  }
  return underlyingIndexForRow(overlayModel_, row - primaryRows, 0);
}

void SelectCompositeModel::reconnectSourceModel(QPointer<QAbstractItemModel>* slot,
                                                QAbstractItemModel* model) {
  if (*slot == model) {
    return;
  }
  if (*slot) {
    disconnect(*slot, nullptr, this, nullptr);
  }
  *slot = model;
  if (*slot) {
    connect(*slot, &QObject::destroyed, this, [this, slot]() {
      *slot = nullptr;
      resetFromSourceChange();
    });
    connect(*slot, &QAbstractItemModel::modelReset, this, [this]() { resetFromSourceChange(); });
    connect(*slot, &QAbstractItemModel::layoutChanged, this,
            [this](const QList<QPersistentModelIndex>&, QAbstractItemModel::LayoutChangeHint) {
              resetFromSourceChange();
            });
    connect(*slot, &QAbstractItemModel::rowsInserted, this,
            [this](const QModelIndex&, int, int) { resetFromSourceChange(); });
    connect(*slot, &QAbstractItemModel::rowsRemoved, this,
            [this](const QModelIndex&, int, int) { resetFromSourceChange(); });
    connect(
        *slot, &QAbstractItemModel::rowsMoved, this,
        [this](const QModelIndex&, int, int, const QModelIndex&, int) { resetFromSourceChange(); });
    connect(*slot,
            qOverload<const QModelIndex&, const QModelIndex&, const QList<int>&>(
                &QAbstractItemModel::dataChanged),
            this, [this](const QModelIndex&, const QModelIndex&, const QList<int>&) {
              resetFromSourceChange();
            });
  }
  resetFromSourceChange();
}

void SelectCompositeModel::resetFromSourceChange() {
  beginResetModel();
  endResetModel();
}

SelectFilterProxyModel::SelectFilterProxyModel(QObject* parent) : QSortFilterProxyModel(parent) {
  setDynamicSortFilter(true);
  setSortCaseSensitivity(Qt::CaseInsensitive);
}

void SelectFilterProxyModel::setSearchEnabled(bool value) {
  if (searchEnabled_ == value) {
    return;
  }
  searchEnabled_ = value;
  refreshFilter();
}

void SelectFilterProxyModel::setSearchText(const QString& value) {
  if (searchText_ == value) {
    return;
  }
  searchText_ = value;
  refreshFilter();
}

void SelectFilterProxyModel::setSearchPolicy(AdSelect::SearchPolicy value) {
  if (searchPolicy_ == value) {
    return;
  }
  searchPolicy_ = value;
  refreshFilter();
}

void SelectFilterProxyModel::setSearchFilterFields(const QStringList& fields) {
  if (searchFilterFields_ == fields) {
    return;
  }
  searchFilterFields_ = fields;
  refreshFilter();
}

void SelectFilterProxyModel::setFilterPredicate(const AdSelect::FilterPredicate& predicate) {
  filterPredicate_ = predicate;
  refreshFilter();
}

void SelectFilterProxyModel::setSortComparator(const AdSelect::SortComparator& comparator) {
  sortComparator_ = comparator;
  refreshFilter();
}

bool SelectFilterProxyModel::filterAcceptsRow(int sourceRow,
                                              const QModelIndex& sourceParent) const {
  if (!sourceModel()) {
    return false;
  }

  const QString term = searchText_.trimmed();
  if (!searchEnabled_ || term.isEmpty()) {
    return true;
  }
  if (searchPolicy_ == AdSelect::SearchPolicy::External) {
    return true;
  }

  const QModelIndex index = sourceModel()->index(sourceRow, 0, sourceParent);
  if (!index.isValid()) {
    return false;
  }

  const AdSelect::Option option = materializeSelectOption(index);
  if (filterPredicate_) {
    return filterPredicate_(term, option);
  }

  return std::any_of(searchFilterFields_.cbegin(), searchFilterFields_.cend(),
                     [&option, &term](const QString& field) {
                       return optionFieldValue(option, field).contains(term, Qt::CaseInsensitive);
                     });
}

bool SelectFilterProxyModel::lessThan(const QModelIndex& sourceLeft,
                                      const QModelIndex& sourceRight) const {
  if (!sortComparator_) {
    // rc-select preserves the source order unless filterSort is provided.
    if (sourceLeft.row() != sourceRight.row()) {
      return sourceLeft.row() < sourceRight.row();
    }
    return sourceLeft.column() < sourceRight.column();
  }

  const AdSelect::Option lhsOption = materializeSelectOption(sourceLeft);
  const AdSelect::Option rhsOption = materializeSelectOption(sourceRight);
  const bool lhsBefore = sortComparator_(lhsOption, rhsOption);
  const bool rhsBefore = sortComparator_(rhsOption, lhsOption);
  if (lhsBefore == rhsBefore) {
    return sourceLeft.row() < sourceRight.row();
  }
  return lhsBefore;
}

void SelectFilterProxyModel::refreshFilter() {
  invalidate();
  sort(0);
}

}  // namespace adqt::widgets::detail
