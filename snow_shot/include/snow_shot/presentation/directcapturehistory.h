#ifndef SNOW_SHOT_PRESENTATION_DIRECTCAPTUREHISTORY_H
#define SNOW_SHOT_PRESENTATION_DIRECTCAPTUREHISTORY_H

#include "snow_shot/presentation/directcaptureworkflow.h"
#include "snow_shot/storage/capturehistorytypes.h"

namespace snow_shot::presentation {
[[nodiscard]] std::optional<storage::CaptureHistoryRecord>
directCaptureHistoryMetadata(const DirectCaptureHistory& history);
[[nodiscard]] storage::CaptureHistoryDraft
directCaptureHistoryDraft(const DirectCaptureHistory& history,
                          std::optional<storage::PreparedPngImage> png = {});
} // namespace snow_shot::presentation
#endif
