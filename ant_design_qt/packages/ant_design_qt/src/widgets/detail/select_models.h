#pragma once

#include "select_option_utils.h"

#include <QAbstractListModel>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QSortFilterProxyModel>

namespace adqt::widgets::detail {

class SelectCompositeModel final : public QAbstractListModel {
  Q_OBJECT

 public:
  explicit SelectCompositeModel(QObject* parent = nullptr);

  void setPrimaryModel(QAbstractItemModel* model);
  void setOverlayModel(QAbstractItemModel* model);
  void setPrimaryColumn(int column);

  int rowCount(const QModelIndex& parent = QModelIndex()) const override;
  QModelIndex index(int row, int column = 0,
                    const QModelIndex& parent = QModelIndex()) const override;
  QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
  Qt::ItemFlags flags(const QModelIndex& index) const override;
  QMap<int, QVariant> itemData(const QModelIndex& index) const override;

 private:
  QModelIndex mapToUnderlying(const QModelIndex& index) const;
  void reconnectSourceModel(QPointer<QAbstractItemModel>* slot, QAbstractItemModel* model);
  void resetFromSourceChange();

  QPointer<QAbstractItemModel> primaryModel_;
  QPointer<QAbstractItemModel> overlayModel_;
  int primaryColumn_ = 0;
};

class SelectFilterProxyModel final : public QSortFilterProxyModel {
  Q_OBJECT

 public:
  explicit SelectFilterProxyModel(QObject* parent = nullptr);

  void setSearchEnabled(bool value);
  void setSearchText(const QString& value);
  void setSearchPolicy(AdSelect::SearchPolicy value);
  void setSearchFilterFields(const QStringList& fields);
  void setFilterPredicate(const AdSelect::FilterPredicate& predicate);
  void setSortComparator(const AdSelect::SortComparator& comparator);

 protected:
  bool filterAcceptsRow(int sourceRow, const QModelIndex& sourceParent) const override;
  bool lessThan(const QModelIndex& sourceLeft, const QModelIndex& sourceRight) const override;

 private:
  void refreshFilter();

  bool searchEnabled_ = false;
  QString searchText_;
  AdSelect::SearchPolicy searchPolicy_ = AdSelect::SearchPolicy::LocalFilter;
  QStringList searchFilterFields_;
  AdSelect::FilterPredicate filterPredicate_;
  AdSelect::SortComparator sortComparator_;
};

}  // namespace adqt::widgets::detail
