// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDir>
#include <QFileInfo>

namespace snow_shot::platform::windows {
inline QString extendedFilePath(const QString& path) {
    const auto native = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    if (native.startsWith(u"\\\\?\\") || native.startsWith(u"\\\\.\\"))
        return native;
    if (native.startsWith(u"\\\\"))
        return QStringLiteral("\\\\?\\UNC\\") + native.mid(2);
    return QStringLiteral("\\\\?\\") + native;
}
} // namespace snow_shot::platform::windows
