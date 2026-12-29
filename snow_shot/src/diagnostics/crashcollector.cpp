#include "snow_shot/diagnostics/diagnostics.h"
#include "diagnosticsbridge.h"
#include "diagnosticstorage.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QFile>
#include <QRegularExpression>
#include <QTimeZone>
#include <QUuid>

#include <QtEndian>

#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#include "client/crash_report_database.h"
#include "client/settings.h"
#endif
#ifdef Q_OS_WIN
#include <Windows.h>
#endif

namespace snow_shot::diagnostics {
namespace {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
base::FilePath nativePath(const QString& path) {
#ifdef Q_OS_WIN
    return base::FilePath(path.toStdWString());
#else
    return base::FilePath(QFile::encodeName(path).toStdString());
#endif
}
QString qtPath(const base::FilePath& path) {
#ifdef Q_OS_WIN
    return QString::fromStdWString(path.value());
#else
    return QFile::decodeName(path.value().c_str());
#endif
}

QByteArray readDumpBytes(QFile& file, qint64 offset, qint64 size) {
    if (offset <= 0 || size <= 0 || size > file.size() - offset || !file.seek(offset))
        return {};
    return file.read(size);
}

QByteArray readLocation(QFile& file, const char* descriptor, quint32 limit) {
    const auto size = qFromLittleEndian<quint32>(descriptor);
    const auto offset = qFromLittleEndian<quint32>(descriptor + 4);
    return size <= limit ? readDumpBytes(file, offset, size) : QByteArray{};
}

QByteArray readAnnotationString(QFile& file, const char* reference) {
    const qint64 offset = qFromLittleEndian<quint32>(reference);
    const auto header = readDumpBytes(file, offset, 4);
    if (header.size() != 4)
        return {};
    const auto size = qFromLittleEndian<quint32>(header.constData());
    return size <= 128 ? readDumpBytes(file, offset + 4, size) : QByteArray{};
}

QJsonObject readSnowAnnotations(QFile& file, const QByteArray& dictionary) {
    if (dictionary.size() < 4)
        return {};
    const char* data = dictionary.constData();
    const auto count = qFromLittleEndian<quint32>(data);
    if (count > static_cast<quint32>((dictionary.size() - 4) / 8))
        return {};

    QJsonObject fields;
    bool snowProduct = false;
    for (quint32 index = 0; index < count; ++index) {
        const char* entry = data + 4 + index * 8;
        const auto key = readAnnotationString(file, entry);
        if (key != "product" && key != "role" && key != "session" && key != "phase" &&
            key != "build" && key != "revision" && key != "version")
            continue;
        const auto value = readAnnotationString(file, entry + 4);
        if (key == "product") {
            snowProduct = value == "Snow Shot" || value == "Snow Shot Mini";
        } else if (key == "role") {
            if (value == "application" || value == "ocr" || value == "updater")
                fields.insert(QStringLiteral("process_role"), QString::fromLatin1(value));
        } else if (key == "session") {
            static const QRegularExpression sessionId(QStringLiteral("\\A[a-fA-F0-9]{32}\\z"));
            const auto session = QString::fromLatin1(value);
            if (sessionId.match(session).hasMatch())
                fields.insert(QStringLiteral("crash_session"), session);
        } else if (key != "phase") {
            static const QRegularExpression identifier(
                QStringLiteral("\\A[a-zA-Z0-9_.-]{1,96}\\z"));
            const QString token = QString::fromLatin1(value);
            if (identifier.match(token).hasMatch())
                fields.insert(QString::fromLatin1(key), token);
        } else if (value == "service" || value == "transaction_state" || value == "launch" ||
                   value == "broker") {
            fields.insert(QStringLiteral("stage"), QString::fromLatin1(value));
        }
    }
    return snowProduct && fields.contains(QStringLiteral("process_role")) ? fields : QJsonObject{};
}

QJsonObject crashpadContext(QFile& file, quint32 offset, quint32 size) {
    // Snow's simple annotations belong to the module that registered the Crashpad client.
    // Read the version-1 prefix of MinidumpCrashpadInfo and its module links.
    const auto stream = size >= 52 ? readDumpBytes(file, offset, 52) : QByteArray{};
    if (stream.size() != 52 || qFromLittleEndian<quint32>(stream.constData()) == 0)
        return {};
    const auto modules = readLocation(file, stream.constData() + 44, 4 + 128 * 12);
    if (modules.size() < 4)
        return {};
    const auto count = qFromLittleEndian<quint32>(modules.constData());
    if (count > static_cast<quint32>((modules.size() - 4) / 12))
        return {};
    for (quint32 index = 0; index < count; ++index) {
        const auto module = readLocation(file, modules.constData() + 8 + index * 12, 256);
        if (module.size() < 20 || qFromLittleEndian<quint32>(module.constData()) == 0)
            continue;
        const auto annotations = readLocation(file, module.constData() + 12, 4 + 128 * 8);
        const auto fields = readSnowAnnotations(file, annotations);
        if (!fields.isEmpty())
            return fields;
    }
    return {};
}

// Minidumps use the same little-endian wire format on Windows and macOS.
// Read bounded fields rather than host SDK structs (whose layout is platform-specific).
std::optional<QJsonObject> dumpContext(const QString& path) {
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink())
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray header = file.read(32);
    if (header.size() != 32 || !header.startsWith("MDMP"))
        return {};
    const auto* bytes = reinterpret_cast<const uchar*>(header.constData());
    const quint32 count = qFromLittleEndian<quint32>(bytes + 8);
    const quint32 offset = qFromLittleEndian<quint32>(bytes + 12);
    if (count > 1024 ||
        static_cast<quint64>(offset) + count * 12ULL > static_cast<quint64>(file.size()))
        return {};
    QJsonObject context;
    for (quint32 index = 0; index < count; ++index) {
        if (!file.seek(static_cast<qint64>(offset) + index * 12LL))
            break;
        const QByteArray directory = file.read(12);
        if (directory.size() != 12)
            break;
        bytes = reinterpret_cast<const uchar*>(directory.constData());
        const quint32 type = qFromLittleEndian<quint32>(bytes);
        const quint32 size = qFromLittleEndian<quint32>(bytes + 4);
        const quint32 rva = qFromLittleEndian<quint32>(bytes + 8);
        if (static_cast<quint64>(rva) + size > static_cast<quint64>(file.size()) || !file.seek(rva))
            continue;
        if (type == 6 && size >= 168) { // ExceptionStream
            const QByteArray exception = file.read(32);
            if (exception.size() != 32)
                continue;
            bytes = reinterpret_cast<const uchar*>(exception.constData());
            context.insert(
                QStringLiteral("exception_code"),
                QStringLiteral("0x%1").arg(qFromLittleEndian<quint32>(bytes + 8), 8, 16, u'0'));
            context.insert(
                QStringLiteral("exception_address"),
                QStringLiteral("0x%1").arg(qFromLittleEndian<quint64>(bytes + 24), 0, 16));
            context.insert(QStringLiteral("thread_id"),
                           static_cast<qint64>(qFromLittleEndian<quint32>(bytes)));
        } else if (type == 15 && size >= 12) { // MiscInfoStream, MINIDUMP_MISC_INFO
            const QByteArray misc = file.read(12);
            if (misc.size() != 12)
                continue;
            bytes = reinterpret_cast<const uchar*>(misc.constData());
            if (qFromLittleEndian<quint32>(bytes) >= 12 &&
                (qFromLittleEndian<quint32>(bytes + 4) & 1) != 0) { // MINIDUMP_MISC1_PROCESS_ID
                context.insert(QStringLiteral("process_id"),
                               static_cast<qint64>(qFromLittleEndian<quint32>(bytes + 8)));
            }
        } else if (type == 0x43500001) { // MinidumpCrashpadInfo
            const auto fields = crashpadContext(file, rva, size);
            for (auto field = fields.begin(); field != fields.end(); ++field)
                context.insert(field.key(), field.value());
        }
    }
    return context;
}
#endif
class LocalCrashCollector final : public CrashCollector {
  public:
    bool initialize(const QString& directory, const QString& handler, const QString& session,
                    QString* error) override {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        // Archive readers open the requested database. Capture sessions share the
        // database registered by the process's one Crashpad client.
        const bool capture = !handler.isEmpty() || !session.isEmpty();
        const QString registered = capture ? QString::fromUtf8(snow_diag_database()) : QString();
        m_directory = registered.isEmpty() ? directory : registered;
        m_contexts.clear();
        m_database = crashpad::CrashReportDatabase::Initialize(nativePath(m_directory));
        if (!m_database || !m_database->GetSettings()->SetUploadsEnabled(false)) {
            *error = QString::fromUtf8(QT_TRANSLATE_NOOP(
                "DiagnosticsService", "The local crash database could not be initialized"));
            return false;
        }
        if (!capture)
            return true;
        if ((registered.isEmpty() && !QFileInfo(handler).isFile()) ||
            !snow_diag_start(handler.toUtf8().constData(), m_directory.toUtf8().constData(),
                             session.toUtf8().constData(), SNOW_DIAGNOSTICS_VERSION,
                             SNOW_DIAGNOSTICS_REVISION)) {
            *error = QString::fromUtf8(QT_TRANSLATE_NOOP(
                "DiagnosticsService",
                "The crash collector could not be started. Check the application installation"));
            return false;
        }
        m_pipe = QString::fromUtf8(snow_diag_pipe());
        return true;
#else
        Q_UNUSED(directory);
        Q_UNUSED(handler);
        Q_UNUSED(session);
        *error = QString::fromUtf8(QT_TRANSLATE_NOOP(
            "DiagnosticsService", "Crash capture is unavailable on this platform"));
        return false;
#endif
    }
    CrashReportListing listReports() override {
        using Status = CrashReportListing::Status;
        CrashReportListing result;
        result.status = Status::Failed;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        if (!m_database)
            return result;
        std::vector<crashpad::CrashReportDatabase::Report> reports;
        std::vector<crashpad::CrashReportDatabase::Report> completed;
        const bool pendingRead =
            m_database->GetPendingReports(&reports) == crashpad::CrashReportDatabase::kNoError;
        const bool completedRead =
            m_database->GetCompletedReports(&completed) == crashpad::CrashReportDatabase::kNoError;
        reports.insert(reports.end(), completed.begin(), completed.end());
        if (pendingRead && completedRead)
            result.status = Status::Complete;
        else if (pendingRead || completedRead || !reports.empty())
            result.status = Status::Partial;
        // A completed dump is immutable. Keep only entries still present in the database.
        QHash<QString, QJsonObject> contexts;
        for (const auto& report : reports) {
            const auto id = QString::fromStdString(report.uuid.ToString());
            const auto path = qtPath(report.file_path);
            const auto cached = m_contexts.constFind(id);
            const auto context = cached == m_contexts.cend()
                                     ? dumpContext(path).value_or(QJsonObject{})
                                     : cached.value();
            if (!context.isEmpty())
                contexts.insert(id, context);
            result.reports.push_back(
                {id, path, QDateTime::fromSecsSinceEpoch(report.creation_time, QTimeZone::UTC),
                 static_cast<qint64>(report.total_size), context});
        }
        m_contexts.swap(contexts);
#endif
        return result;
    }
    bool removeReport(const QString& id) override {
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
        crashpad::UUID uuid;
        return m_database && uuid.InitializeFromString(id.toStdString()) &&
               m_database->DeleteReport(uuid) == crashpad::CrashReportDatabase::kNoError;
#else
        Q_UNUSED(id);
        return false;
#endif
    }
    QString pipeName() const override {
        return m_pipe;
    }
    QString databaseDirectory() const override {
        return m_directory;
    }
    bool healthy() const override {
#ifdef Q_OS_WIN
        if (m_pipe.isEmpty())
            return false;
        if (WaitNamedPipeW(reinterpret_cast<LPCWSTR>(m_pipe.utf16()), NMPWAIT_NOWAIT))
            return true;
        const DWORD error = GetLastError();
        return error == ERROR_SEM_TIMEOUT || error == ERROR_PIPE_BUSY;
#elif defined(Q_OS_MACOS)
        return !m_pipe.isEmpty() && snow_diag_healthy();
#else
        return false;
#endif
    }

  private:
    QString m_pipe;
    QString m_directory;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
    std::unique_ptr<crashpad::CrashReportDatabase> m_database;
    QHash<QString, QJsonObject> m_contexts;
#endif
};
} // namespace

CrashReportListing detail::readArchivedCrashReports(const QString& database) {
    // Even InitializeWithoutCreating can create Crashpad subdirectories and open
    // metadata for writing. An inactive database is strictly an export source.
    CrashReportListing listing;
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
#ifdef Q_OS_WIN
    const QStringList directories{QStringLiteral("reports")};
#else
    // Crashpad writes unfinished macOS dumps into a separate "new" directory.
    const QStringList directories{QStringLiteral("pending"), QStringLiteral("completed")};
#endif
    for (const auto& name : directories) {
        const auto path = QDir(database).filePath(name);
        const QFileInfo folder(path);
        if (!safePath(path) || (folder.exists() && (!folder.isDir() || !folder.isReadable()))) {
            listing.status = CrashReportListing::Status::Partial;
            continue;
        }
        if (!folder.exists())
            continue;
        for (const auto& file :
             QDir(path).entryInfoList({QStringLiteral("*.dmp")}, QDir::Files | QDir::Hidden)) {
            const auto id = file.completeBaseName();
            if (id.size() != 36 || QUuid::fromString(id).isNull())
                continue;
            const auto report = file.absoluteFilePath();
            const auto context = safePath(report) ? dumpContext(report) : std::nullopt;
            if (!context) {
                listing.status = CrashReportListing::Status::Partial;
                continue;
            }
            listing.reports.append(
                {id, report, file.lastModified().toUTC(), file.size(), *context});
        }
    }
#else
    Q_UNUSED(database);
    listing.status = CrashReportListing::Status::Failed;
#endif
    return listing;
}

std::shared_ptr<CrashCollector> makeCrashCollector() {
    return std::make_shared<LocalCrashCollector>();
}
} // namespace snow_shot::diagnostics
