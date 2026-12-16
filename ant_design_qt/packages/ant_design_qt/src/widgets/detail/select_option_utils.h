#pragma once

#include "../select.h"

#include <QModelIndex>
#include <QString>

namespace adqt::widgets::detail {

inline constexpr char kSelectTagTextMetadataKey[] = "__tagText";
inline constexpr char kSelectSelectedTextMetadataKey[] = "__selectedText";
inline constexpr char kSelectFontMetadataKey[] = "__font";

QString syntheticRoleFieldName(int role);
QVariant normalizeSelectValue(const QVariant& value);
QString selectValueKey(const QVariant& value);
AdSelect::Option materializeSelectOption(const QModelIndex& index);

}  // namespace adqt::widgets::detail
