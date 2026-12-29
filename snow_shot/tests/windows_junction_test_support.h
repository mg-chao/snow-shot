// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QDir>
#include <qt_windows.h>
#include <winioctl.h>
#include <cstring>
#include <iterator>
#include <string>

namespace storage_tests {
// Create a directory junction on NTFS without a symlink privilege. Remove only
// the reparse point before the fixture's temporary directory is cleaned up.
class Junction final {
    Q_DISABLE_COPY_MOVE(Junction)
  public:
    Junction(const QString& junction, const QString& external)
        : m_path(QDir::toNativeSeparators(junction).toStdWString()) {
        if (!QDir().mkpath(junction))
            qFatal("create junction fixture directory");
        HANDLE handle =
            CreateFileW(m_path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            qFatal("open junction fixture");
        struct JunctionData {
            DWORD tag;
            WORD length;
            WORD reserved;
            WORD substituteOffset;
            WORD substituteLength;
            WORD printOffset;
            WORD printLength;
            wchar_t paths[2048];
        } data{};
        const auto print = QDir::toNativeSeparators(external).toStdWString();
        // NT substitute names start with backslash, two question marks, backslash.
        const auto target = std::wstring(1, L'\\') + L"??" + L'\\' + print;
        if (target.size() + print.size() + 2 > std::size(data.paths))
            qFatal("junction target exceeds test buffer");
        data.tag = IO_REPARSE_TAG_MOUNT_POINT;
        data.substituteLength = static_cast<WORD>(target.size() * sizeof(wchar_t));
        data.printOffset = static_cast<WORD>((target.size() + 1) * sizeof(wchar_t));
        data.printLength = static_cast<WORD>(print.size() * sizeof(wchar_t));
        data.length = static_cast<WORD>(8 + data.printOffset + data.printLength + sizeof(wchar_t));
        std::memcpy(data.paths, target.c_str(), (target.size() + 1) * sizeof(wchar_t));
        std::memcpy(reinterpret_cast<char*>(data.paths) + data.printOffset, print.c_str(),
                    (print.size() + 1) * sizeof(wchar_t));
        DWORD returned = 0;
        const bool created = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data,
                                             data.length + 8, nullptr, 0, &returned, nullptr) != 0;
        CloseHandle(handle);
        if (!created)
            qFatal("create NTFS junction without elevation");
    }

    ~Junction() {
        if (!RemoveDirectoryW(m_path.c_str()))
            qFatal("remove junction fixture");
    }

  private:
    std::wstring m_path;
};
} // namespace storage_tests
