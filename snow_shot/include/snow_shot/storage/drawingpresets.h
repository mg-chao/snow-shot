// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonArray>
#include <QStringView>
#include <QVector>

#include <iterator>
#include <span>

namespace snow_shot::storage::drawing_presets {

enum class Group { StrokeWidth, Size, WatermarkFontSize };

struct Definition {
    Group group;
    QStringView key;
    int minimum;
    int maximum;
    std::span<const int> defaults;

    // An invalid row is rejected as a whole. Slots can repeat and need not be sorted.
    [[nodiscard]] QVector<int> decode(const QJsonArray& array) const {
        if (array.size() != std::ssize(defaults))
            return {};
        QVector<int> result;
        result.reserve(array.size());
        for (const auto& item : array) {
            const int value = item.toInt(-1);
            if (value < minimum || value > maximum)
                return {};
            result.append(value);
        }
        return result;
    }
};

inline constexpr int strokeWidths[] = {2, 4, 8};
inline constexpr int sizes[] = {24, 30, 42, 54};
inline constexpr int watermarkFontSizes[] = {12, 16, 24, 30};

inline constexpr Definition definitions[] = {
    {Group::StrokeWidth, u"screenshot/stroke_width_presets", 1, 72, strokeWidths},
    // A shared shortcut must work for both fonts and symbols (min 6) and brushes (max 72).
    {Group::Size, u"screenshot/size_presets", 6, 72, sizes},
    {Group::WatermarkFontSize, u"screenshot/watermark_font_size_presets", 6, 83,
     watermarkFontSizes},
};

[[nodiscard]] constexpr const Definition& definition(Group group) {
    for (const auto& spec : definitions) {
        if (spec.group == group)
            return spec;
    }
    Q_UNREACHABLE();
}

[[nodiscard]] inline QJsonArray toJson(std::span<const int> values) {
    QJsonArray result;
    for (const int value : values)
        result.append(value);
    return result;
}

[[nodiscard]] QVector<int> values(Group group);
[[nodiscard]] bool setValues(Group group, const QVector<int>& values);

} // namespace snow_shot::storage::drawing_presets
