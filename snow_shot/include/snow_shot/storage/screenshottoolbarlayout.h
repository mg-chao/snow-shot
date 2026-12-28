// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QJsonObject>
#include <QStringList>
#include <QVector>
#include <optional>

namespace snow_shot::storage {
struct ScreenshotToolbarLayout {
    QVector<QStringList> positions;
    QStringList hidden;

    friend bool operator==(const ScreenshotToolbarLayout& first,
                           const ScreenshotToolbarLayout& second) {
        return first.positions == second.positions && first.hidden == second.hidden;
    }
    friend bool operator!=(const ScreenshotToolbarLayout& first,
                           const ScreenshotToolbarLayout& second) {
        return !(first == second);
    }
};

enum class ScreenshotToolbarLayoutKind {
    PinnedActionTools,
    DrawingTools,
    ActionTools,
    FloatingTools,
    RecordingActionTools,
    ImageEditingActionTools,
};

namespace toolbar {
[[nodiscard]] QString key(ScreenshotToolbarLayoutKind kind);
[[nodiscard]] std::optional<ScreenshotToolbarLayoutKind> kindForKey(QStringView key);
[[nodiscard]] QJsonObject toJson(const ScreenshotToolbarLayout& layout);
[[nodiscard]] ScreenshotToolbarLayout fromJson(const QJsonObject& object);

[[nodiscard]] const ScreenshotToolbarLayout& defaultLayout(ScreenshotToolbarLayoutKind kind);
[[nodiscard]] QStringList itemIds(ScreenshotToolbarLayoutKind kind);
[[nodiscard]] bool isSeparator(const QString& itemId);
[[nodiscard]] bool requiresOwnPosition(const QString& itemId, ScreenshotToolbarLayoutKind kind);
[[nodiscard]] ScreenshotToolbarLayout
normalizedLayout(const ScreenshotToolbarLayout& input,
                 ScreenshotToolbarLayoutKind kind = ScreenshotToolbarLayoutKind::DrawingTools);
} // namespace toolbar
} // namespace snow_shot::storage
