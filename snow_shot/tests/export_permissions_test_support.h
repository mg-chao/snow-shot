// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QtGlobal>

#ifdef Q_OS_WIN
#include <QScopeGuard>
#include <QString>
#include <qt_windows.h>
#include <aclapi.h>
#include <sddl.h>

#include <stdexcept>

namespace export_permissions_test {
inline QString fileDacl(const QString& path) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(qUtf16Printable(path), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, nullptr, nullptr, &descriptor) != ERROR_SUCCESS)
        throw std::runtime_error("read export security descriptor");
    const auto freeDescriptor = qScopeGuard([&] { LocalFree(descriptor); });
    LPWSTR text = nullptr;
    if (!ConvertSecurityDescriptorToStringSecurityDescriptorW(
            descriptor, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr))
        throw std::runtime_error("read export DACL");
    const auto freeText = qScopeGuard([&] { LocalFree(text); });
    return QString::fromWCharArray(text);
}

// Give SYSTEM read access to immediate files only. A nested directory would
// lose this rule even if it inherited the directory's other permissions.
inline void configureDirectory(const QString& path) {
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;OICI;FA;;;OW)(A;OINPIO;FR;;;SY)", SDDL_REVISION_1, &descriptor, nullptr))
        throw std::runtime_error("create test folder permissions");
    const auto freeDescriptor = qScopeGuard([&] { LocalFree(descriptor); });
    if (!SetFileSecurityW(qUtf16Printable(path),
                          DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                          descriptor))
        throw std::runtime_error("set isolated export directory permissions");
}
} // namespace export_permissions_test
#endif
