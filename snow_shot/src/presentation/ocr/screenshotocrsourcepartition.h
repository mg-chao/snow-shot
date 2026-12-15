// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotocrpresentation.h"

namespace snow_shot::presentation {
// Every source row must occur exactly once. Sampling excludes neighboring rows, so even
// dropping a row without recognizable ink can invalidate a different row's estimate.
template <typename QuadAt>
bool matchesOcrSourcePartition(const QVector<ScreenshotOcrLine>& lines, qsizetype sourceCount,
                               QuadAt sourceQuad) {
    QVector<bool> seen(sourceCount, false);
    qsizetype matched = 0;
    for (const auto& line : lines) {
        const auto& indices = line.sourceLineIndices;
        if (indices.isEmpty() || indices.size() != line.sourceLineQuads.size())
            return false;
        for (qsizetype i = 0; i < indices.size(); ++i) {
            const int index = indices.at(i);
            if (index < 0 || index >= sourceCount || seen.at(index) ||
                sourceQuad(index) != line.sourceLineQuads.at(i))
                return false;
            seen[index] = true;
            ++matched;
        }
    }
    return matched == sourceCount;
}
} // namespace snow_shot::presentation
