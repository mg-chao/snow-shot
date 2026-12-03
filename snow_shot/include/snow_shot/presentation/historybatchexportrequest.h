// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/storage/capturehistorytypes.h"

#include <QStringList>
#include <QVector>
#include <variant>

namespace snow_shot::presentation {

enum class HistoryBatchExportAction { CopyFiles, SaveAsFile };

struct HistoryBatchExportRequest {
    HistoryBatchExportAction action;
    std::variant<QVector<storage::CaptureHistoryRecord>, QStringList> entries;
};

} // namespace snow_shot::presentation
