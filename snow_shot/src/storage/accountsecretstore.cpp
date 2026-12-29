#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/storage/accountsecretstore.h"
#include "snow_shot/storage/storagemigration.h"
#include "storagedirectoryutils_p.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QSaveFile>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dpapi.h>
#endif

namespace snow_shot::storage {
namespace {
QString accountKey(const QString& identity) {
    return QString::fromLatin1(
        QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex());
}

#ifndef Q_OS_MACOS
QString accountRecordPath(const QString& directory, const QString& key) {
    if (!QDir::isAbsolutePath(directory))
        return {};
    const auto path = QDir(directory).filePath(key + QStringLiteral(".dat"));
    return validStorageFile(path) ? path : QString();
}
#endif
} // namespace

AccountSecretStore::AccountSecretStore(QString identity, QString directory)
    : m_identity(accountKey(identity)),
      m_directory(directory.isEmpty() ? storageLayout().accountDirectory() : std::move(directory)) {
}

bool AccountSecretStore::migrate(const QString& previousIdentity) const {
#ifdef Q_OS_WIN
    const auto& paths = storageLayout();
    if ((paths.portable() || paths.packaged()) && m_directory == paths.accountDirectory()) {
        const auto file = m_identity + QStringLiteral(".dat");
        const auto legacyFile = previousIdentity.isEmpty()
                                    ? file
                                    : accountKey(previousIdentity) + QStringLiteral(".dat");
        return migration::importAccount(paths, legacyFile, file);
    }
#else
    Q_UNUSED(previousIdentity);
#endif
    return true;
}

#ifndef Q_OS_MACOS
QByteArray AccountSecretStore::read() const {
#ifdef Q_OS_WIN
    const auto path = accountRecordPath(m_directory, m_identity);
    if (path.isEmpty())
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 8 * 1024 * 1024)
        return {};
    auto bytes = file.readAll();
    DATA_BLOB input{static_cast<DWORD>(bytes.size()), reinterpret_cast<BYTE*>(bytes.data())};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                            &output))
        return {};
    const QByteArray plain(reinterpret_cast<const char*>(output.pbData),
                           static_cast<qsizetype>(output.cbData));
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return plain;
#else
    return {};
#endif
}

bool AccountSecretStore::write(const QByteArray& value) const {
#ifdef Q_OS_WIN
    const auto path = accountRecordPath(m_directory, m_identity);
    if (path.isEmpty())
        return false;
    DATA_BLOB input{static_cast<DWORD>(value.size()),
                    reinterpret_cast<BYTE*>(const_cast<char*>(value.constData()))};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"Snow Shot account", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output))
        return false;
    const QByteArray encrypted(reinterpret_cast<const char*>(output.pbData),
                               static_cast<qsizetype>(output.cbData));
    LocalFree(output.pbData);
    if (!QDir().mkpath(m_directory))
        return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    return file.write(encrypted) == encrypted.size() && file.commit();
#else
    Q_UNUSED(value);
    return false;
#endif
}

bool AccountSecretStore::remove() const {
    const auto path = accountRecordPath(m_directory, m_identity);
    if (path.isEmpty())
        return false;
#ifdef Q_OS_WIN
    // Sign-out is authoritative even if legacy data was inaccessible at startup
    // or a previous import was interrupted between saving the data and its flag.
    const auto& paths = storageLayout();
    if ((paths.portable() || paths.packaged()) && m_directory == paths.accountDirectory() &&
        !migration::completePersistentImport(path))
        return false;
#endif
    return !QFile::exists(path) || QFile::remove(path);
}
#endif
} // namespace snow_shot::storage
