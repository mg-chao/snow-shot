// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QUuid>

#include <functional>
#include <iterator>
#include <optional>
#include <utility>

#ifdef Q_OS_WIN
#include "snow_shot/platform/windows/extendedfilepath.h"
#include <qt_windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <unistd.h>
#ifdef Q_OS_MACOS
#include <sys/clonefile.h>
#endif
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

inline Publication publicationFailure(DWORD code, const QString& target) {
    return {false,
            code == ERROR_FILE_EXISTS || code == ERROR_ALREADY_EXISTS ||
                (code == ERROR_ACCESS_DENIED && pathExists(target)),
            windowsFileError(code)};
}
#endif

inline Publication copyExclusive(const QString& source, const QString& target,
                                 const std::function<bool()>& cancelled) {
    auto stopped = [&] { return cancelled && cancelled(); };
    if (stopped())
        return {};
#ifdef Q_OS_WIN
    // Let Windows optimize the transfer. CopyFile2 creates a new file without
    // copying the source security descriptor, and CANCEL discards partial data.
    COPYFILE2_EXTENDED_PARAMETERS parameters{};
    parameters.dwSize = sizeof(parameters);
    // A cached encoding may inherit EFS even when the export volume lacks it.
    parameters.dwCopyFlags = COPY_FILE_FAIL_IF_EXISTS | COPY_FILE_ALLOW_DECRYPTED_DESTINATION;
    parameters.pvCallbackContext = &stopped;
    parameters.pProgressRoutine = [](const COPYFILE2_MESSAGE*, void* context) {
        return (*static_cast<decltype(stopped)*>(context))() ? COPYFILE2_PROGRESS_CANCEL
                                                             : COPYFILE2_PROGRESS_CONTINUE;
    };
    const auto hr = CopyFile2(qUtf16Printable(extendedFilePath(source)),
                              qUtf16Printable(extendedFilePath(target)), &parameters);
    if (SUCCEEDED(hr))
        return {true, false, {}};
    if (hr == HRESULT_FROM_WIN32(ERROR_REQUEST_ABORTED))
        return {};
    return publicationFailure(HRESULT_CODE(hr), target);
#else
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
#endif
}

// The source must be complete, closed and on the destination filesystem.
// QFile::rename can fall back to copy/delete or a replacing rename.
inline Publication moveExclusive(const QString& source, const QString& target,
                                 [[maybe_unused]] const std::function<bool()>& cancelled = {}) {
#ifdef Q_OS_WIN
    if (MoveFileExW(qUtf16Printable(extendedFilePath(source)),
                    qUtf16Printable(extendedFilePath(target)), MOVEFILE_WRITE_THROUGH))
        return {true, false, {}};

    return publicationFailure(GetLastError(), target);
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

// Only for writers which exclusively create the file and clean up on failure.
inline QString newStagingPath(const QDir& directory) {
    return directory.filePath(QStringLiteral(".snow-shot-") +
                              QUuid::createUuid().toString(QUuid::Id128) + QStringLiteral(".tmp"));
}

// A Windows rename carries the file's ACL with it. Create the file directly in
// its destination so even immediate-child-only rules apply. Other platforms
// need an unused path in a private directory for clonefile and exclusive links.
class StagedFile final {
  public:
    explicit StagedFile(QString ownedPath) : m_path(std::move(ownedPath)) {}

#ifdef Q_OS_WIN
    StagedFile(const QDir& directory, const QString& name) {
        // QTemporaryFile::close retains the native handle. Destroy it before
        // handing the reserved path to an encoder that uses QSaveFile.
        QTemporaryFile file(
            directory.filePath(QStringLiteral(".snow-shot-XXXXXX.") + QFileInfo(name).suffix()));
        if (!file.open()) {
            m_error = file.errorString();
            return;
        }
        m_path = file.fileName();
        file.setAutoRemove(false);
    }

#else
    StagedFile(const QDir& directory, const QString& name)
        : m_staging(std::in_place, directory.filePath(QStringLiteral(".snow-shot-export-XXXXXX"))) {
        if (m_staging->isValid())
            m_path = m_staging->filePath(name);
        else
            m_error = m_staging->errorString();
    }
#endif
    ~StagedFile() {
        if (!m_path.isEmpty())
            QFile::remove(m_path);
    }

    Q_DISABLE_COPY_MOVE(StagedFile)

    const QString& path() const {
        return m_path;
    }
    const QString& errorString() const {
        return m_error;
    }

    [[nodiscard]] Publication publish(const QString& target,
                                      const std::function<bool()>& cancelled) {
        auto result = moveExclusive(m_path, target, cancelled);
        if (result.success)
            m_path.clear();
        return result;
    }

  private:
#ifndef Q_OS_WIN
    std::optional<QTemporaryDir> m_staging;
#endif
    QString m_path;
    QString m_error;
};

// Clipboard files live in a private cache. They can share the encoded file's
// permissions and lifetime is independent once the link exists.
inline Publication publishClipboardFile(const QString& source, const QString& destination,
                                        const std::function<bool()>& cancelled) {
    if (cancelled && cancelled())
        return {};
#ifdef Q_OS_WIN
    if (CreateHardLinkW(qUtf16Printable(extendedFilePath(destination)),
                        qUtf16Printable(extendedFilePath(source)), nullptr))
#else
    if (::link(QFile::encodeName(source).constData(), QFile::encodeName(destination).constData()) ==
        0)
#endif
        return {true, false, {}};
    // The directory is private until clipboard commit, so no second staging file is needed.
    return copyExclusive(source, destination, cancelled);
}

// User-visible files must be complete before publication. In particular a Windows
// hard link would expose the private cache's ACL and share all subsequent edits.
inline Publication publishExclusive(const QString& source, const QString& destination,
                                    const std::function<bool()>& cancelled) {
    if (cancelled && cancelled())
        return {};
    if (pathExists(destination)) {
#ifdef Q_OS_WIN
        return {false, true, windowsFileError(ERROR_ALREADY_EXISTS)};
#else
        return {false, true, QString::fromLocal8Bit(std::strerror(EEXIST))};
#endif
    }
    const auto path = newStagingPath(QFileInfo(destination).absoluteDir());
#ifdef Q_OS_MACOS
    // APFS can clone the cached data without coupling subsequent edits.
    if (::clonefile(QFile::encodeName(source).constData(), QFile::encodeName(path).constData(),
                    0) != 0)
#endif
    {
        auto result = copyExclusive(source, path, cancelled);
        if (!result.success)
            return result;
    }
    StagedFile staging(path);
    if (cancelled && cancelled())
        return {};
    return staging.publish(destination, cancelled);
}
} // namespace screenshot_export_file_transfer
