// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/historybatchexportrequest.h"
#include "snow_shot/presentation/screenshotpinnedimagesnapshot.h"

class QWidget;

namespace snow_shot::presentation {

// The window owns the session. The returned object lives through the dialog and all queued work.
[[nodiscard]] QObject* startHistoryBatchExport(QWidget* owner, HistoryBatchExportRequest request,
                                               ScreenshotPinnedImageSnapshotRequest requestPinned);

} // namespace snow_shot::presentation
