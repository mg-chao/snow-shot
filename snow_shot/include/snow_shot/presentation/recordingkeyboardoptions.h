#pragma once

#include <QColor>

namespace snow_shot::presentation {

// Preview and capture must use the same input filters and presentation options.
struct RecordingKeyboardOptions {
    bool visible = false;
    int size = 64;
    QColor backgroundColor{0, 0, 0, 204};
    QColor foregroundColor{Qt::white};
    bool recordNumberKeys = true;
    bool recordLettersAndSymbols = true;
    bool recordControlKeys = true;
    bool preserveKeyboardShortcuts = true;
    bool mergeConsecutiveText = false;

    bool operator==(const RecordingKeyboardOptions&) const = default;
};

} // namespace snow_shot::presentation
