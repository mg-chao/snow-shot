#include "windowssession.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTimeZone>

#include <Windows.h>

#include <algorithm>

namespace snow_shot::diagnostics {
QDateTime windowsFileTimeToDateTime(quint64 ticks) {
    constexpr quint64 unixEpoch = 116444736000000000ULL;
    if (ticks < unixEpoch)
        return {};
    return QDateTime::fromMSecsSinceEpoch(static_cast<qint64>((ticks - unixEpoch) / 10000),
                                          QTimeZone::UTC);
}

QDateTime currentWindowsProcessStartTime() {
    FILETIME created{}, ended{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &created, &ended, &kernel, &user))
        return {};
    return windowsFileTimeToDateTime((quint64{created.dwHighDateTime} << 32) |
                                     created.dwLowDateTime);
}

bool saveSessionCheckpoint(const QString& path, const QJsonObject& state) {
    QSaveFile file(path);
    const auto bytes = QJsonDocument(state).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QJsonObject readSessionCheckpoint(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 8192)
        return {};
    const auto raw = QJsonDocument::fromJson(file.readAll()).object();
    const QString run = raw.value(QStringLiteral("run_id")).toString();
    static const QRegularExpression uuid(QStringLiteral(R"(\A[a-f0-9]{32}\z)"));
    const auto start =
        QDateTime::fromString(raw.value(QStringLiteral("started")).toString(), Qt::ISODate);
    const auto pid = raw.value(QStringLiteral("process_id")).toInteger();
    if (!uuid.match(run).hasMatch() || !start.isValid() || pid <= 0 || pid > UINT32_MAX)
        return {};
    QJsonObject state{{QStringLiteral("run_id"), run},
                      {QStringLiteral("process_id"), pid},
                      {QStringLiteral("started"), start.toUTC().toString(Qt::ISODateWithMs)},
                      {QStringLiteral("shutdown_completed"),
                       raw.value(QStringLiteral("shutdown_completed")).toBool()},
                      {QStringLiteral("crash_capture_available"),
                       raw.value(QStringLiteral("crash_capture_available")).toBool()}};
    const auto processStart =
        QDateTime::fromString(raw.value(QStringLiteral("process_started")).toString(), Qt::ISODate);
    if (processStart.isValid())
        state.insert(QStringLiteral("process_started"),
                     processStart.toUTC().toString(Qt::ISODateWithMs));
    if (raw.value(QStringLiteral("session_ordinal")).toInteger() > 0)
        state.insert(QStringLiteral("session_ordinal"),
                     raw.value(QStringLiteral("session_ordinal")).toInteger());
    const auto ended =
        QDateTime::fromString(raw.value(QStringLiteral("session_ended")).toString(), Qt::ISODate);
    if (ended.isValid())
        state.insert(QStringLiteral("session_ended"), ended.toUTC().toString(Qt::ISODateWithMs));
    return state;
}

QJsonObject readWindowsExit(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 100)
        return {};
    const auto numbers = file.readAll().trimmed().split(' ');
    if (numbers.size() != 4)
        return {};
    bool ok[4]{};
    const uint pid = numbers[0].toUInt(ok);
    const auto start = numbers[1].toLongLong(ok + 1);
    const auto end = numbers[2].toLongLong(ok + 2);
    const uint code = numbers[3].toUInt(ok + 3);
    if (!std::all_of(std::begin(ok), std::end(ok), [](bool value) { return value; }) || !pid ||
        start < 0 || end <= 0)
        return {};
    QJsonObject result{
        {QStringLiteral("process_id"), static_cast<qint64>(pid)},
        {QStringLiteral("ended"),
         QDateTime::fromMSecsSinceEpoch(end, QTimeZone::UTC).toString(Qt::ISODateWithMs)},
        {QStringLiteral("exit_code"), static_cast<qint64>(code)},
        {QStringLiteral("exit_code_hex"), QStringLiteral("0x%1").arg(code, 8, 16, u'0')},
        {QStringLiteral("exit_code_source"),
         QStringLiteral("crashpad_handler.GetExitCodeProcess")}};
    if (start)
        result.insert(
            QStringLiteral("process_started"),
            QDateTime::fromMSecsSinceEpoch(start, QTimeZone::UTC).toString(Qt::ISODateWithMs));
    return result;
}

QJsonObject summarizeSessions(QMap<QString, SessionEvidence> sessions,
                              const QMap<QString, QJsonObject>& exits,
                              const QJsonArray& unassignedReports, const QJsonObject& reportScan,
                              const QDateTime& from, const QDateTime& until) {
    // A storage change may start a new logging session with the original handler.
    // Associate the one observed process exit with the last session of that run.
    QMap<QString, QString> latest;
    for (auto it = sessions.cbegin(); it != sessions.cend(); ++it) {
        const auto& checkpoint = it->checkpoint;
        const QString run = checkpoint.value(QStringLiteral("run_id")).toString();
        if (run.isEmpty())
            continue;
        const auto previous = latest.constFind(run);
        if (previous == latest.cend() ||
            sessions.constFind(*previous)
                    ->checkpoint.value(QStringLiteral("session_ordinal"))
                    .toInteger() < checkpoint.value(QStringLiteral("session_ordinal")).toInteger())
            latest.insert(run, it.key());
    }
    for (auto exit = exits.cbegin(); exit != exits.cend(); ++exit) {
        const auto id = latest.value(exit.key(), exit.key());
        sessions[id].include(
            QDateTime::fromString(exit->value(QStringLiteral("ended")).toString(), Qt::ISODate)
                .toLocalTime()
                .date());
    }
    QJsonArray summaries;

    const QDate firstDay = from.toLocalTime().date();
    const QDate lastDay = until.addMSecs(-1).toLocalTime().date();
    for (auto it = sessions.cbegin(); it != sessions.cend(); ++it) {
        const auto& session = it.value();
        if (!session.overlaps(firstDay, lastDay))
            continue;
        QJsonObject result = session.checkpoint;
        if (result.isEmpty() && !session.legacyTail.isEmpty())
            result.insert(QStringLiteral("process_id"),
                          session.legacyTail.value(QStringLiteral("previous_pid")));
        result.insert(QStringLiteral("session"), it.key());
        const auto run = result.value(QStringLiteral("run_id")).toString(it.key());
        const bool rotated = latest.value(run, it.key()) != it.key();
        auto exit = rotated ? QJsonObject{} : exits.value(run);
        const auto processStart = result.value(QStringLiteral("process_started"));
        const auto exitProcessStart = exit.value(QStringLiteral("process_started"));
        if ((!exit.isEmpty() && result.contains(QStringLiteral("process_id")) &&
             exit.value(QStringLiteral("process_id")) !=
                 result.value(QStringLiteral("process_id"))) ||
            (processStart.isString() && exitProcessStart.isString() &&
             processStart != exitProcessStart)) {
            exit = {};
        }
        for (auto field = exit.begin(); field != exit.end(); ++field)
            result.insert(field.key(), field.value());
        result.insert(QStringLiteral("exit_code_status"),
                      exit.isEmpty() ? QStringLiteral("unavailable") : QStringLiteral("available"));
        bool appDump = false;
        bool appException = false;
        for (const auto dump : session.dumps) {
            const auto report = dump.toObject();
            if (report.value(QStringLiteral("process_role")).toString() == u"application") {
                appDump = true;
                appException |= report.contains(QStringLiteral("exception_code"));
            }
        }
        result.insert(QStringLiteral("exception_status"),
                      appException ? QStringLiteral("available") : QStringLiteral("unavailable"));
        result.insert(QStringLiteral("reports"), session.dumps);
        result.insert(QStringLiteral("application_dump_status"),
                      appDump ? QStringLiteral("available") : QStringLiteral("unavailable"));
        if (!appDump) {
            const auto scanStatus = reportScan.value(QStringLiteral("status")).toString();
            result.insert(QStringLiteral("application_dump_reason"),
                          scanStatus == u"complete" ? QStringLiteral("no_matching_report")
                                                    : scanStatus);
        }
        const bool completed = result.value(QStringLiteral("shutdown_completed")).toBool() ||
                               (session.checkpoint.isEmpty() && session.legacyClean);
        const bool running = session.live && exit.isEmpty();
        if (exit.isEmpty()) {
            const bool disabled = result.contains(QStringLiteral("crash_capture_available")) &&
                                  !result.value(QStringLiteral("crash_capture_available")).toBool();
            result.insert(QStringLiteral("exit_code_reason"),
                          rotated    ? QStringLiteral("session_replaced")
                          : running  ? QStringLiteral("process_running")
                          : disabled ? QStringLiteral("capture_unavailable")
                                     : QStringLiteral("no_exit_record"));
        }
        const auto outcome = rotated   ? QStringLiteral("session_replaced")
                             : running ? QStringLiteral("running")
                             : appDump ? QStringLiteral("unexpected")
                             : completed && exit.value(QStringLiteral("exit_code")).toInteger() != 0
                                 ? QStringLiteral("exited_with_error")
                             : completed                     ? QStringLiteral("expected")
                             : !session.checkpoint.isEmpty() ? QStringLiteral("unexpected")
                                                             : QStringLiteral("unknown");
        result.insert(QStringLiteral("outcome"), outcome);
        summaries.append(result);
    }
    return {{QStringLiteral("sessions"), summaries},
            {QStringLiteral("unassigned_reports"), unassignedReports},
            {QStringLiteral("crash_reports"), reportScan}};
}
} // namespace snow_shot::diagnostics
