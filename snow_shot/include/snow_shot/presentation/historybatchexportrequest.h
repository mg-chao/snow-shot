// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/storage/capturehistorytypes.h"

#include <QStringList>
#include <QVector>
#include <variant>

namespace snow_shot::presentation {

enum class HistoryBatchExportAction { CopyFiles, SaveAsFile };

using HistoryExportEntries = std::variant<QVector<storage::CaptureHistoryRecord>, QStringList>;

struct HistoryBatchExportRequest {
    HistoryBatchExportAction action;
    HistoryExportEntries entries;
};

} // namespace snow_shot::presentation
