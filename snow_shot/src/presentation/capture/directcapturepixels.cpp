// SPDX-License-Identifier: GPL-3.0-or-later
#include "directcapturepixels.h"
#include "snowimageqtcodec.h"
#include <algorithm>
#include <cstring>
#include <utility>

namespace snow_shot::presentation {
ScreenshotImageRowSource directCaptureRows(const QImage& image,
                                           const ScreenshotCursorPatch& cursor) {
    auto rows = image_codec::srgbRowSource(image);
    if (!rows.isValid() || !cursor.fits(image))
        return rows;
    // Resolve the format once. Encoders may read arbitrary row ranges repeatedly.
    const auto rect = cursor.pixelRect;
    auto patch = cursor.image.convertToFormat(QImage::Format_RGBA8888);
    if (patch.isNull())
        return {};
    // A consumer must never bypass the overlay through an unmodified backing image or reader.
    rows.backingImage = {};
    rows.readRegion = {};
    rows.classifyAlpha = {};
    rows.readRows = [read = std::move(rows.readRows), rect, patch = std::move(patch)](
                        int first, int count, qsizetype stride, uchar* dst, qsizetype capacity) {
        if (!read(first, count, stride, dst, capacity))
            return false;
        const int end = std::min(first + count, rect.y() + rect.height());
        for (int y = std::max(first, rect.y()); y < end; ++y)
            std::memcpy(dst + (y - first) * stride + rect.x() * 4,
                        patch.constScanLine(y - rect.y()), size_t(rect.width()) * 4);
        return true;
    };
    return rows;
}
} // namespace snow_shot::presentation
