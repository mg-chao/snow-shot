#ifndef SNOW_SHOT_STORAGE_STORAGEDIRECTORYUTILS_P_H
#define SNOW_SHOT_STORAGE_STORAGEDIRECTORYUTILS_P_H

#include <QDir>
#include <QFileInfo>
#include <QStringList>
#include <utility>

namespace snow_shot::storage {

inline constexpr QLatin1StringView kDeviceStateDirectory(".snow-shot-device-state");

inline constexpr auto kScrollingInterfaceAcknowledgment =
    QLatin1StringView("scrolling-interface-acknowledged");
inline constexpr auto kGlobalShortcutInfoDismissed =
    QLatin1StringView("global-shortcut-info-dismissed");

inline bool storageLink(const QFileInfo& info) {
    return info.isSymLink() || info.isJunction();
}

// Inspect ancestors first. Checking only the final directory misses a link
// between an app-owned root and a cache or file below it.
inline bool linkedPath(const QString& path, const QString& trustedRoot = {}) {
    QStringList components;
    auto current = QDir::cleanPath(QDir::fromNativeSeparators(path));
    while (current != trustedRoot) {
        components.prepend(current);
        const auto parent = QFileInfo(current).absolutePath();
        if (parent == current)
            break;
        current = parent;
    }
    for (const auto& component : std::as_const(components)) {
        if (storageLink(QFileInfo(component)))
            return true;
    }
    return false;
}

// Allow a missing file for first use, but never follow a link while opening,
// replacing or removing a persistent record.
inline bool validStorageFile(const QString& path) {
    if (!QDir::isAbsolutePath(path) || linkedPath(path))
        return false;
    const QFileInfo file(path);
    return !file.exists() || file.isFile();
}

} // namespace snow_shot::storage

#endif // SNOW_SHOT_STORAGE_STORAGEDIRECTORYUTILS_P_H
