// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>

#include <functional>
#include <iterator>
#include <utility>

#ifdef Q_OS_WIN
#include "snow_shot/platform/windows/extendedfilepath.h"
#include <qt_windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <unistd.h>
#endif

namespace screenshot_export_file_transfer {
struct Publication {
    bool success = false;
    bool conflict = false;
    QString error;
};

inline bool pathExists(const QString& path) {
    const QFileInfo info(path);
    return info.exists() || info.isSymLink();
}

#ifdef Q_OS_WIN
using snow_shot::platform::windows::extendedFilePath;

inline QString windowsFileError(DWORD code) {
    wchar_t buffer[512]{};
    const auto length =
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
                       buffer, static_cast<DWORD>(std::size(buffer)), nullptr);
    return length ? QString::fromWCharArray(buffer, qsizetype(length)).trimmed()
                  : QString::number(code);
}
#endif

inline Publication copyExclusive(const QString& source, const QString& target,
                                 const std::function<bool()>& cancelled) {
    const auto stopped = [&] { return cancelled && cancelled(); };
    if (stopped())
        return {};
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly))
        return {false, false, input.errorString()};

    QFile output(target);
    if (!output.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        return {false, pathExists(target), output.errorString()};
    auto removeIncomplete = qScopeGuard([&] { static_cast<void>(output.remove()); });
    QByteArray buffer(1024 * 1024, Qt::Uninitialized);
    while (!stopped()) {
        const auto size = input.read(buffer.data(), buffer.size());
        if (size < 0)
            return {false, false, input.errorString()};
        if (size == 0) {
            if (!output.flush())
                return {false, false, output.errorString()};
            if (stopped())
                return {};
            output.setPermissions(input.permissions());
            removeIncomplete.dismiss();
            return {true, false, {}};
        }
        if (output.write(buffer.constData(), size) != size)
            return {false, false, output.errorString()};
    }
    return {};
}

// The source must be complete, closed and on the destination filesystem.
// QFile::rename can fall back to copy/delete or a replacing rename.
inline Publication moveExclusive(const QString& source, const QString& target,
                                 [[maybe_unused]] const std::function<bool()>& cancelled = {}) {
#ifdef Q_OS_WIN
    if (MoveFileExW(qUtf16Printable(extendedFilePath(source)),
                    qUtf16Printable(extendedFilePath(target)), MOVEFILE_WRITE_THROUGH))
        return {true, false, {}};

    const DWORD code = GetLastError();
    return {false,
            code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS ||
                (code == ERROR_ACCESS_DENIED && pathExists(target)),
            windowsFileError(code)};
#else
    const auto from = QFile::encodeName(source);
    const auto to = QFile::encodeName(target);
    const auto failure = [](int code) {
        return Publication{false, code == EEXIST, QString::fromLocal8Bit(std::strerror(code))};
    };
    const auto unsupported = [](int code) { return code == ENOTSUP || code == EOPNOTSUPP; };
#ifdef Q_OS_MACOS
    if (renamex_np(from.constData(), to.constData(), RENAME_EXCL) == 0)
        return {true, false, {}};
    if (const int code = errno; !unsupported(code))
        return failure(code);
#endif
    if (::link(from.constData(), to.constData()) == 0) {
        if (::unlink(from.constData()) == 0)
            return {true, false, {}};
        const int code = errno;
        static_cast<void>(::unlink(to.constData()));
        return failure(code);
    }
    const int code = errno;
    const QFileInfo sourceInfo(source);
    if (!unsupported(code) || !sourceInfo.isFile() || sourceInfo.isSymLink())
        return failure(code);

    // FAT and some other filesystems have neither exclusive rename nor hard links.
    // Claim the final filename exclusively and remove an incomplete copy on failure.
    auto result = copyExclusive(source, target, cancelled);
    if (!result.success)
        return result;
    QFile original(source);
    if (original.remove())
        return result;
    static_cast<void>(QFile::remove(target));
    return {false, false, original.errorString()};
#endif
}

// Keep a completed private source available for reuse. A hard link publishes it
// immediately. The cross-volume fallback copies privately before publishing.
inline bool publishExclusive(const QString& source, const QString& destination,
                             const std::function<bool()>& cancelled, QString* error,
                             bool tryHardLink = true) {
    if (cancelled && cancelled())
        return false;
    if (tryHardLink) {
#ifdef Q_OS_WIN
        if (CreateHardLinkW(qUtf16Printable(extendedFilePath(destination)),
                            qUtf16Printable(extendedFilePath(source)), nullptr))
            return true;
#else
        if (::link(QFile::encodeName(source).constData(),
                   QFile::encodeName(destination).constData()) == 0)
            return true;
#endif
    }
    if (pathExists(destination)) {
        if (error) {
#ifdef Q_OS_WIN
            *error = windowsFileError(ERROR_ALREADY_EXISTS);
#else
            *error = QString::fromLocal8Bit(std::strerror(EEXIST));
#endif
        }
        return false;
    }
    const auto directory = QFileInfo(destination).absoluteDir();
    QTemporaryDir staging(directory.filePath(QStringLiteral(".snow-shot-export-XXXXXX")));
    if (!staging.isValid()) {
        if (error)
            *error = staging.errorString();
        return false;
    }
    const auto staged = staging.filePath(QStringLiteral("file"));
    auto result = copyExclusive(source, staged, cancelled);
    if (result.success) {
        if (cancelled && cancelled())
            return false;
        result = moveExclusive(staged, destination, cancelled);
    }
    if (!result.success && error)
        *error = std::move(result.error);
    return result.success;
}
} // namespace screenshot_export_file_transfer
