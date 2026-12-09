#include "windowsevents.h"
#include "windowssession.h"
#include "snow_shot/app/edition.h"
#include "snow_shot/app/distribution.h"

#include <QDir>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QUuid>
#include <QXmlStreamReader>

#include <algorithm>
#include <atomic>
#include <future>
#include <thread>

#include <Windows.h>
#include <winevt.h>

namespace snow_shot::diagnostics {
namespace {
constexpr int collectionBudgetMs = 2000;
constexpr int maximumMatches = 256;
constexpr DWORD maximumXmlBytes = 256 * 1024;

quint32 readApplicationEvents(const QDateTime& start, const QDateTime& end,
                              const WindowsEventVisitor& visit) {
    QElapsedTimer timer;
    timer.start();
    const QString query =
        QStringLiteral("*[System[((Provider[@Name='Application Error'] and EventID=1000) or "
                       "(Provider[@Name='Application Hang'] and EventID=1002) or "
                       "(Provider[@Name='Windows Error Reporting'] and EventID=1001)) and "
                       "TimeCreated[@SystemTime >= '%1' and @SystemTime < '%2']]]")
            .arg(start.toUTC().toString(Qt::ISODateWithMs),
                 end.toUTC().toString(Qt::ISODateWithMs));
    EVT_HANDLE results = EvtQuery(nullptr, L"Application", reinterpret_cast<LPCWSTR>(query.utf16()),
                                  EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!results)
        return GetLastError();
    const auto closeResults = qScopeGuard([&] { EvtClose(results); });
    quint32 status = ERROR_SUCCESS;
    while (timer.elapsed() < collectionBudgetMs) {
        EVT_HANDLE event = nullptr;
        DWORD returned = 0;
        if (!EvtNext(results, 1, &event,
                     static_cast<DWORD>(std::max<qint64>(0, collectionBudgetMs - timer.elapsed())),
                     0, &returned)) {
            const DWORD error = GetLastError();
            return error == ERROR_NO_MORE_ITEMS ? status : error;
        }
        const auto closeEvent = qScopeGuard([&] { EvtClose(event); });
        DWORD size = 0, count = 0;
        EvtRender(nullptr, event, EvtRenderEventXml, 0, nullptr, &size, &count);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size < sizeof(wchar_t) ||
            size > maximumXmlBytes || size % sizeof(wchar_t)) {
            status = ERROR_INVALID_DATA;
            continue;
        }
        std::wstring xml(size / sizeof(wchar_t), L'\0');
        if (!EvtRender(nullptr, event, EvtRenderEventXml, size, xml.data(), &size, &count)) {
            status = GetLastError();
            continue;
        }
        if (!visit(QString::fromWCharArray(xml.data(), size / sizeof(wchar_t) - 1)))
            return status;
    }
    return ERROR_TIMEOUT;
}

// EvtQuery and EvtRender are synchronous and have no timeout. A stalled local
// event service must not hold up the export or accumulate threads across retries.
quint32 readWithDeadline(const WindowsEventReader& reader, const QDateTime& start,
                         const QDateTime& end, const WindowsEventVisitor& visit) {
    struct Request {
        std::mutex mutex;
        WindowsEventVisitor visitor;
        std::promise<quint32> finished;
    };
    static std::atomic_flag reading;
    auto request = std::make_shared<Request>();
    auto result = request->finished.get_future();
    request->visitor = visit;
    if (reading.test_and_set())
        return ERROR_BUSY;
    try {
        std::thread([request, reader, start, end] {
            quint32 status = ERROR_GEN_FAILURE;
            try {
                status = reader(start, end, [&](const QString& xml) {
                    std::lock_guard lock(request->mutex);
                    return request->visitor && request->visitor(xml);
                });
            } catch (...) {
            }
            reading.clear();
            request->finished.set_value(status);
        }).detach();
    } catch (...) {
        reading.clear();
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    if (result.wait_for(std::chrono::milliseconds(collectionBudgetMs)) == std::future_status::ready)
        return result.get();
    // Revoke access to the export's result before returning. A delayed native
    // call may still finish and release its own handles.
    std::lock_guard lock(request->mutex);
    request->visitor = {};
    return ERROR_TIMEOUT;
}

QString normalizedPath(QString value) {
    return QDir::cleanPath(QDir::fromNativeSeparators(value)).toLower();
}

QJsonObject normalizeEvent(const QString& xml, const QString& appDirectory, bool& malformed,
                           bool& needsReportMatch) {
    QXmlStreamReader stream(xml);
    QString provider;
    int id = 0;
    qint64 recordId = 0;
    QDateTime time;
    QMap<QString, QString> named;
    QStringList data;
    if (!stream.readNextStartElement() || stream.name() != u"Event") {
        malformed = true;
        return {};
    }
    while (stream.readNextStartElement()) {
        if (stream.name() == u"System") {
            while (stream.readNextStartElement()) {
                if (stream.name() == u"Provider")
                    provider = stream.attributes().value(u"Name").toString();
                else if (stream.name() == u"TimeCreated")
                    time = QDateTime::fromString(
                        stream.attributes().value(u"SystemTime").toString(), Qt::ISODate);
                else if (stream.name() == u"EventRecordID") {
                    recordId = stream.readElementText().toLongLong();
                    continue;
                } else if (stream.name() == u"EventID") {
                    id = stream.readElementText().toInt();
                    continue;
                }
                stream.skipCurrentElement();
            }
        } else if (stream.name() == u"EventData") {
            while (stream.readNextStartElement()) {
                if (stream.name() != u"Data" || data.size() >= 64) {
                    stream.skipCurrentElement();
                    continue;
                }
                const QString key = stream.attributes().value(u"Name").toString();
                const QString value = stream.readElementText();
                data.append(value);
                if (!key.isEmpty())
                    named.insert(key, value);
            }
        } else
            stream.skipCurrentElement();
    }
    const bool crash = id == 1000 && provider == u"Application Error";
    const bool hang = id == 1002 && provider == u"Application Hang";
    const bool wer = id == 1001 && provider == u"Windows Error Reporting";
    if (stream.hasError() || !time.isValid()) {
        malformed = true;
        return {};
    }
    if (!crash && !hang && !wer)
        return {};
    // Legacy events use positional insertion strings. Named manifests can reorder them.
    const auto field = [&](const QString& key, int position = -1) {
        return named.isEmpty() ? data.value(position) : named.value(key);
    };
    QString image = field(QStringLiteral("AppName"), 0);
    QString path =
        field(hang ? QStringLiteral("ExeFileName") : QStringLiteral("AppPath"), hang ? 5 : 10);
    QString reportKind;
    if (wer) {
        const QString kind = field(QStringLiteral("EventName"), 2);
        static const QRegularExpression reports(
            QStringLiteral(
                R"(\A(APPCRASH|AppHangB1|AppHangTransient|AppHangXProcB1|BEX64|BEX|MoAppCrash|MoAppHang)\z)"),
            QRegularExpression::CaseInsensitiveOption);
        if (!reports.match(kind).hasMatch())
            return {};
        reportKind = kind;
        image = field(QStringLiteral("P1"), 5);
        path = image;
        if (kind.startsWith(u"MoApp", Qt::CaseInsensitive)) {
            // Packaged WER signatures may identify a manifest application ID and package full name.
            const QString family = app::distribution::packageFamilyName();
            const auto parts = image.split(u'_');
            if (!family.isEmpty() && parts.size() == 5 &&
                (parts.first() + u'_' + parts.last()).compare(family, Qt::CaseInsensitive) == 0 &&
                field(QStringLiteral("P2"), 6).compare(u"SnowShot", Qt::CaseInsensitive) == 0)
                image = app::edition::executableName();
        }
    }
    const QString name = normalizedPath(image).section(u'/', -1);
    const QString fullPath = normalizedPath(path.isEmpty() ? image : path);
    QString role;
    if (name == app::edition::executableName())
        role = QStringLiteral("application");
    else if (name == app::edition::updaterName())
        role = QStringLiteral("updater");
    else if (name == app::edition::mcpName())
        role = QStringLiteral("mcp");
    else if (name == u"crashpad_handler.exe") {
        if (fullPath == name && wer)
            needsReportMatch = true;
        else if (fullPath != appDirectory + u'/' + name)
            return {};
        role = QStringLiteral("crashpad_handler");
    } else {
        static const QRegularExpression runtime(
            QStringLiteral(R"(\Asnow-ocr-process-\d+\.\d+\.\d+-windows-(x64|arm64)\.exe\z)"));
        if (name == u"snow-ocr-process.exe" || runtime.match(name).hasMatch())
            role = QStringLiteral("ocr");
        else
            return {};
    }

    QJsonObject result{{QStringLiteral("provider"), provider},
                       {QStringLiteral("event_id"), id},
                       {QStringLiteral("time"), time.toUTC().toString(Qt::ISODateWithMs)},
                       {QStringLiteral("component"), role}};
    if (recordId > 0)
        result.insert(QStringLiteral("record_id"), recordId);
    if (!reportKind.isEmpty())
        result.insert(QStringLiteral("report_kind"), reportKind);
    if (hang) {
        const QString type = field(QStringLiteral("HangType"), 9);
        if (type == u"Unknown" || type == u"Cross-process" || type == u"Top level window is idle")
            result.insert(QStringLiteral("hang_type"), type);
    }
    if (crash || hang) {
        bool ok = false;
        const QString pidText = field(QStringLiteral("ProcessId"), hang ? 2 : 8);
        // Application Error uses a typed PID (often 0x-prefixed). Hang's legacy PID is hex.
        const uint pid = pidText.toUInt(&ok, 16);
        if (ok && pid)
            result.insert(QStringLiteral("process_id"), static_cast<qint64>(pid));
        const auto ticks =
            field(hang ? QStringLiteral("StartTime") : QStringLiteral("ProcessCreationTime"),
                  hang ? 3 : 9)
                .toULongLong(&ok, 16);
        const auto processStart = windowsFileTimeToDateTime(ticks);
        if (ok && processStart.isValid())
            result.insert(QStringLiteral("process_started"),
                          processStart.toString(Qt::ISODateWithMs));
    }
    const QString reportId = wer    ? field(QStringLiteral("ReportId"), 19)
                             : hang ? field(QStringLiteral("ReportId"), 6)
                                    : field(QStringLiteral("IntegratorReportId"), 12);
    const QUuid uuid(reportId);
    if (needsReportMatch && uuid.isNull())
        return {};
    if (!uuid.isNull())
        result.insert(QStringLiteral("report_id"), uuid.toString(QUuid::WithoutBraces));
    if (crash) {
        const QString module =
            normalizedPath(field(QStringLiteral("ModuleName"), 3)).section(u'/', -1);
        static const QRegularExpression binary(
            QStringLiteral(R"(\A[a-z0-9_.-]{1,96}\.(dll|exe|sys)\z)"));
        if (binary.match(module).hasMatch())
            result.insert(QStringLiteral("fault_module"), module);
        const QString version = field(QStringLiteral("ModuleVersion"), 4);
        static const QRegularExpression versionPattern(
            QStringLiteral(R"(\A[0-9]{1,10}(\.[0-9]{1,10}){0,3}\z)"));
        if (versionPattern.match(version).hasMatch())
            result.insert(QStringLiteral("fault_module_version"), version);
        const QString offset = field(QStringLiteral("FaultingOffset"), 7);
        static const QRegularExpression offsetPattern(
            QStringLiteral(R"(\A(?:0x)?[0-9a-f]{1,16}\z)"),
            QRegularExpression::CaseInsensitiveOption);
        if (offsetPattern.match(offset).hasMatch())
            result.insert(QStringLiteral("fault_offset"),
                          QStringLiteral("0x%1").arg(offset.toULongLong(nullptr, 16), 0, 16));
        bool ok = false;
        const uint code = field(QStringLiteral("ExceptionCode"), 6).toUInt(&ok, 16);
        if (ok)
            result.insert(QStringLiteral("exception_code"),
                          QStringLiteral("0x%1").arg(code, 8, 16, u'0'));
    }
    return result;
}
} // namespace

QJsonObject collectWindowsEvents(const QDateTime& start, const QDateTime& end,
                                 const QString& applicationDirectory,
                                 const WindowsEventReader& reader) {
    QJsonArray events;
    const auto appDirectory = normalizedPath(applicationDirectory);
    // A WER report that names only the shared handler basename needs a report GUID
    // from a path-verified fault. Either record can arrive first.
    QMap<QString, QJsonObject> pendingHandlerReports;
    QSet<QString> verifiedHandlerReports;
    bool malformed = false;
    bool capped = false;
    QElapsedTimer timer;
    timer.start();
    const auto visit = [&](const QString& xml) {
        if (timer.elapsed() >= collectionBudgetMs)
            return false;
        bool needsReportMatch = false;
        const auto event = normalizeEvent(xml, appDirectory, malformed, needsReportMatch);
        if (!event.isEmpty()) {
            const auto time =
                QDateTime::fromString(event.value(QStringLiteral("time")).toString(), Qt::ISODate);
            if (time < start || time >= end)
                return true;
            const QString id = event.value(QStringLiteral("report_id")).toString();
            if (needsReportMatch && !verifiedHandlerReports.contains(id)) {
                if (pendingHandlerReports.size() == maximumMatches &&
                    !pendingHandlerReports.contains(id)) {
                    capped = true;
                    return false;
                }
                pendingHandlerReports.insert(id, event);
                return true;
            }
            events.append(event);
            if (!needsReportMatch && !id.isEmpty() &&
                event.value(QStringLiteral("component")).toString() == u"crashpad_handler") {
                verifiedHandlerReports.insert(id);
                const auto pending = pendingHandlerReports.take(id);
                if (events.size() < maximumMatches && !pending.isEmpty())
                    events.append(pending);
            }
        }
        capped = events.size() == maximumMatches;
        return !capped;
    };
    quint32 error = ERROR_GEN_FAILURE;
    try {
        error = readWithDeadline(reader ? reader : WindowsEventReader(readApplicationEvents), start,
                                 end, visit);
    } catch (...) {
        // Preserve all other export evidence even if enumeration fails.
    }
    QString status, reason;
    if (capped || error == ERROR_TIMEOUT || timer.elapsed() >= collectionBudgetMs) {
        status = QStringLiteral("partial");
        reason = capped ? QStringLiteral("record_limit") : QStringLiteral("timeout");
    } else if (error != ERROR_SUCCESS || malformed) {
        status = error == ERROR_INVALID_DATA || malformed || !events.isEmpty()
                     ? QStringLiteral("partial")
                     : QStringLiteral("unavailable");
        reason = error == ERROR_BUSY                        ? QStringLiteral("reader_busy")
                 : error == ERROR_ACCESS_DENIED             ? QStringLiteral("access_denied")
                 : error == ERROR_INVALID_DATA || malformed ? QStringLiteral("invalid_record")
                                                            : QStringLiteral("query_failed");
    } else
        status = events.isEmpty() ? QStringLiteral("no_matches") : QStringLiteral("collected");
    QJsonObject result{{QStringLiteral("status"), status},
                       {QStringLiteral("events"), events},
                       {QStringLiteral("from"), start.toUTC().toString(Qt::ISODateWithMs)},
                       {QStringLiteral("until"), end.toUTC().toString(Qt::ISODateWithMs)}};
    if (!reason.isEmpty())
        result.insert(QStringLiteral("reason"), reason);
    if (error)
        result.insert(QStringLiteral("win32_error"), static_cast<qint64>(error));
    return result;
}
} // namespace snow_shot::diagnostics
