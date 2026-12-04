// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/historybatchexportrequest.h"
#include "snow_shot/presentation/screenshotpinnedimagesnapshot.h"
#include "../pinned/screenshotpinneddragexport.h"

class QWidget;

namespace snow_shot::presentation {

class PinnedWindowGroupManager;

void startHistoryImageDrag(ScreenshotPinnedDragExport& drag, HistoryExportEntries entries,
                           PinnedWindowGroupManager& pins,
                           ScreenshotPinnedDragExport::Completion completion,
                           std::function<bool()> canStart, QObject* gesture);

// The window owns the session. The returned object lives through the dialog and all queued work.
[[nodiscard]] QObject* startHistoryBatchExport(QWidget* owner, HistoryBatchExportRequest request,
                                               ScreenshotPinnedImageSnapshotRequest requestPinned);

} // namespace snow_shot::presentation
