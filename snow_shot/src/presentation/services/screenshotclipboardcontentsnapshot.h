#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCLIPBOARDCONTENTSNAPSHOT_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCLIPBOARDCONTENTSNAPSHOT_H

#include "snow_shot/presentation/screenshotclipboardcontent.h"

namespace snow_shot::presentation::detail {
enum class SnapshotMode { Content, Pixels, EditableImage };

// Admit the temporary parse and account for the retained outline. A malformed
// optional payload is ignored, while a failed memory reservation stops the import.
[[nodiscard]] bool
decodeSnapshotAppearance(ScreenshotClipboardContentSnapshot& snapshot, SnapshotMode mode,
                         const ScreenshotClipboardContentReader::AllocationCheck& allocate);

// Merge MIME content with formats already copied by the native clipboard reader.
[[nodiscard]] std::optional<ScreenshotClipboardContentSnapshot>
snapshotClipboardMimeData(const QMimeData* mimeData, qreal devicePixelRatio,
                          const QColor& baseColor, bool includeDetachedImage,
                          const ScreenshotClipboardContentReader::AllocationCheck& allocate = {},
                          std::optional<ScreenshotClipboardContentSnapshot> nativeSnapshot = {},
                          SnapshotMode mode = SnapshotMode::Content);
} // namespace snow_shot::presentation::detail

#endif
