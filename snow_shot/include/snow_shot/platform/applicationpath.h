// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDir>
#include <QString>
#include <QStringView>

namespace snow_shot::platform {

// Keep this lexical. Focus checks must never hit the filesystem, and an application
// that is temporarily unavailable should stay in the user's list.
[[nodiscard]] inline QString normalizedApplicationPath(const QString& path) {
    if (path.isEmpty() || path.contains(QChar::Null))
        return {};
#ifdef Q_OS_WIN
    QString local = QDir::fromNativeSeparators(path);
    if (local.startsWith(u"//?/"))
        local.remove(0, 4);
    // Only fully qualified drive paths identify local installations. Exclude UNC,
    // device namespaces, drive-relative paths and alternate data streams.
    if (local.size() < 3 || local.at(1) != u':' || local.at(2) != u'/')
        return {};
    const QChar drive = local.front().toLower();
    if (drive < u'a' || drive > u'z')
        return {};
    for (const QChar c : QStringView(local).sliced(2)) {
        if (c.unicode() < 32 || QStringView(u":*?\"<>|").contains(c))
            return {};
    }
    constexpr QStringView suffix = u".exe";
#else
    if (!path.startsWith(u'/') || path.startsWith(u"//"))
        return {};
    const QString& local = path;
    constexpr QStringView suffix = u".app";
#endif
    const QString cleaned = QDir::cleanPath(local);
    if (!cleaned.endsWith(suffix, Qt::CaseInsensitive) ||
        cleaned.size() - cleaned.lastIndexOf(u'/') - 1 <= suffix.size())
        return {};
    return cleaned;
}

[[nodiscard]] inline QString applicationPathKey(const QString& path) {
#ifdef Q_OS_WIN
    return normalizedApplicationPath(path).toCaseFolded();
#else
    return normalizedApplicationPath(path);
#endif
}

} // namespace snow_shot::platform
