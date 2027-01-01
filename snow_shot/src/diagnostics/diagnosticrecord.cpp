#include "diagnosticrecord.h"
#include "snow_shot/diagnostics/diagnostics.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QThread>

namespace snow_shot::diagnostics {
namespace {
QString severity(QtMsgType type) {
    switch (type) {
    case QtDebugMsg:
        return QStringLiteral("DEBUG");
    case QtInfoMsg:
        return QStringLiteral("INFO");
    case QtWarningMsg:
        return QStringLiteral("WARN");
    case QtCriticalMsg:
        return QStringLiteral("ERROR");
    case QtFatalMsg:
        return QStringLiteral("FATAL");
    }
    return QStringLiteral("INFO");
}
} // namespace

QString DiagnosticsService::sanitize(QString text) {
    if (text.isEmpty())
        return text;
    static const QRegularExpression secret(QStringLiteral(
        "(?i)\\bauthorization\\s*[:=]\\s*(?:(?:bearer|basic)\\s+)?[^\\s,;\"']+|bearer\\s+[^\\s\"']+"
        "|\\b(?:api[_-]?key|token|password|secret)\\b\\s*[:=]\\s*[^\\s,;\"']+"));
    text.replace(secret, QStringLiteral("[redacted]"));
    static const QRegularExpression quotedSecret(QStringLiteral(
        R"((?i)\b(?:authorization|api[_-]?key|(?:access[_-]?|refresh[_-]?)?token|password|(?:client[_-]?)?secret)\b["']?\s*[:=]\s*(?:"[^"\r\n]*"|'[^'\r\n]*'|[^\s,;}]+))"));
    text.replace(quotedSecret, QStringLiteral("[redacted]"));
    static const QRegularExpression urlCredentials(
        QStringLiteral(R"((https?://)[^\s/@]+:[^\s/@]+@)"));
    text.replace(urlCredentials, QStringLiteral("\\1[redacted]@"));
    static const QRegularExpression urlQuery(QStringLiteral("(https?://[^\\s?]+)\\?[^\\s]+"));
    text.replace(urlQuery, QStringLiteral("\\1?[redacted]"));
    // Resolving the profile directory can call into the Windows shell. Keep
    // both spellings for the lifetime of the process, even across log sessions.
    static const QString home = QDir::homePath();
    static const QString nativeHome = QDir::toNativeSeparators(home);
    if (!home.isEmpty()) {
        text.replace(home, QStringLiteral("<home>"), Qt::CaseInsensitive);
        if (nativeHome != home)
            text.replace(nativeHome, QStringLiteral("<home>"), Qt::CaseInsensitive);
    }
    return text;
}

namespace detail {
QByteArray DiagnosticRecordEncoder::encode(QtMsgType level, const QString& category,
                                           const QString& event, const QString& message,
                                           const QJsonObject& fields,
                                           const QMessageLogContext& context,
                                           const QDateTime& now) {
    return encode(payload(level, category, event, message, fields, context), now);
}

QJsonObject DiagnosticRecordEncoder::payload(QtMsgType level, const QString& category,
                                             const QString& event, const QString& message,
                                             const QJsonObject& fields,
                                             const QMessageLogContext& context) {
    QJsonObject record{
        {QStringLiteral("level"), severity(level)},
        {QStringLiteral("category"), category.left(128)},
        {QStringLiteral("event"), event.left(128)},
        {QStringLiteral("message"), DiagnosticsService::sanitize(message.left(8192))}};
    QJsonObject safeFields;
    // Callers supply metadata only; deny content-bearing keys as a second boundary.
    static const QSet<QString> allowed{QStringLiteral("restore_presentation"),
                                       QStringLiteral("backend_preference"),
                                       QStringLiteral("format"),
                                       QStringLiteral("codec"),
                                       QStringLiteral("hardware"),
                                       QStringLiteral("fps"),
                                       QStringLiteral("quality"),
                                       QStringLiteral("encoding_preset"),
                                       QStringLiteral("post_processing"),
                                       QStringLiteral("first_frame"),
                                       QStringLiteral("end_frame"),
                                       QStringLiteral("start_us"),
                                       QStringLiteral("end_us"),
                                       QStringLiteral("speed_percent"),
                                       QStringLiteral("export_attempt"),
                                       QStringLiteral("cache_hit"),
                                       QStringLiteral("action"),
                                       QStringLiteral("detached"),
                                       QStringLiteral("foreground_is_self"),
                                       QStringLiteral("frames_received"),
                                       QStringLiteral("frames_accepted"),
                                       QStringLiteral("receive_timeouts"),
                                       QStringLiteral("duplicate_frames"),
                                       QStringLiteral("invalid_frames"),
                                       QStringLiteral("mailbox_replaced"),
                                       QStringLiteral("pool_unavailable"),
                                       QStringLiteral("dropped_events"),
                                       QStringLiteral("pixel_format"),
                                       QStringLiteral("stride_bytes"),
                                       QStringLiteral("duplicate"),
                                       QStringLiteral("expected_width"),
                                       QStringLiteral("expected_height"),
                                       QStringLiteral("changed"),
                                       QStringLiteral("fatal"),
                                       QStringLiteral("selection"),
                                       QStringLiteral("physical_selection"),
                                       QStringLiteral("overlay_rect"),
                                       QStringLiteral("thumbnail_visible"),
                                       QStringLiteral("restore_colors"),
                                       QStringLiteral("mode"),
                                       QStringLiteral("dpr"),
                                       QStringLiteral("display_index"),
                                       QStringLiteral("target_is_self"),
                                       QStringLiteral("capture_is_self"),
                                       QStringLiteral("target_found"),
                                       QStringLiteral("inactive_scroll_enabled"),
                                       QStringLiteral("preview_received"),
                                       QStringLiteral("reason"),
                                       QStringLiteral("operation"),
                                       QStringLiteral("stage"),
                                       QStringLiteral("queue_ms"),
                                       QStringLiteral("worker_ms"),
                                       QStringLiteral("initialization_ms"),
                                       QStringLiteral("inference_ms"),
                                       QStringLiteral("render_ms"),
                                       QStringLiteral("x"),
                                       QStringLiteral("y"),
                                       QStringLiteral("scale"),
                                       QStringLiteral("refresh_rate"),
                                       QStringLiteral("width"),
                                       QStringLiteral("height"),
                                       QStringLiteral("priority"),
                                       QStringLiteral("pending_count"),
                                       QStringLiteral("running_count"),
                                       QStringLiteral("slot_count"),
                                       QStringLiteral("shared_memory_bytes"),
                                       QStringLiteral("request_kind"),
                                       QStringLiteral("duration_ms"),
                                       QStringLiteral("attempt_group_id"),
                                       QStringLiteral("attempt"),
                                       QStringLiteral("source_index"),
                                       QStringLiteral("hresult"),
                                       QStringLiteral("code"),
                                       QStringLiteral("status"),
                                       QStringLiteral("backend"),
                                       QStringLiteral("preferred_backend"),
                                       QStringLiteral("display_backends"),
                                       QStringLiteral("version"),
                                       QStringLiteral("revision"),
                                       QStringLiteral("build"),
                                       QStringLiteral("qt"),
                                       QStringLiteral("os"),
                                       QStringLiteral("arch"),
                                       QStringLiteral("count"),
                                       QStringLiteral("child_pid"),
                                       QStringLiteral("program"),
                                       QStringLiteral("working_directory"),
                                       QStringLiteral("program_exists"),
                                       QStringLiteral("working_directory_exists"),
                                       QStringLiteral("exit_code"),
                                       QStringLiteral("exit_code_hex"),
                                       QStringLiteral("shutdown_completed"),
                                       QStringLiteral("exit_signal"),
                                       QStringLiteral("native_exit_reason"),
                                       QStringLiteral("outcome"),
                                       QStringLiteral("dump_id"),
                                       QStringLiteral("dump_file"),
                                       QStringLiteral("created"),
                                       QStringLiteral("previous_date"),
                                       QStringLiteral("current_date"),
                                       QStringLiteral("previous_session"),
                                       QStringLiteral("previous_started"),
                                       QStringLiteral("previous_pid"),
                                       QStringLiteral("last_event"),
                                       QStringLiteral("last_event_time"),
                                       QStringLiteral("last_fatal_event"),
                                       QStringLiteral("last_fatal_time"),
                                       QStringLiteral("crash_capture_available"),
                                       QStringLiteral("process_id"),
                                       QStringLiteral("process_role"),
                                       QStringLiteral("crash_session"),
                                       QStringLiteral("thread_id"),
                                       QStringLiteral("exception_status"),
                                       QStringLiteral("exception_code"),
                                       QStringLiteral("exception_address")};
    const bool captureTimeout =
        category == u"snow_shot.capture" && event == u"capture.first_frame_timeout";
    const bool displayConfiguration =
        category == u"snow_shot.platform" && event == u"display.configuration";
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const bool timeoutField =
            captureTimeout && (it.key() == u"target" || it.key() == u"elapsed_ms" ||
                               it.key() == u"budget_ms" || it.key() == u"blocking_call");
        // The session-local Quartz ID links refresh changes to failed mode reads.
        const bool displayId =
            displayConfiguration && it.key() == u"display_id" && it.value().isDouble();
        if ((allowed.contains(it.key()) || timeoutField || displayId) && !it.value().isObject() &&
            !it.value().isArray()) {
            safeFields.insert(it.key(), it.value().isString()
                                            ? QJsonValue(DiagnosticsService::sanitize(
                                                  it.value().toString().left(512)))
                                            : it.value());
        }
    }
    record.insert(QStringLiteral("fields"), safeFields);
    if (context.file != nullptr) {
        QString source = QString::fromUtf8(context.file).replace(u'\\', u'/');
        const qsizetype project = source.indexOf(QStringLiteral("snow_shot/"));
        source = project >= 0 ? source.mid(project) : QFileInfo(source).fileName();
        record.insert(QStringLiteral("source"), source.left(512));
        record.insert(QStringLiteral("line"), context.line);
    }
    return record;
}

QByteArray DiagnosticRecordEncoder::encode(QJsonObject record, const QDateTime& now) {
    record.insert(QStringLiteral("time"), now.toString(Qt::ISODateWithMs));
    record.insert(QStringLiteral("pid"), QCoreApplication::applicationPid());
    record.insert(QStringLiteral("tid"),
                  QString::number(reinterpret_cast<quintptr>(QThread::currentThreadId())));
    record.insert(QStringLiteral("session"), sessionId);
    record.insert(QStringLiteral("sequence"), static_cast<qint64>(++sequence));
    QByteArray bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
    if (bytes.size() >= kRecordLimit) {
        record.insert(QStringLiteral("message"), QStringLiteral("[record truncated]"));
        record.insert(QStringLiteral("fields"), QJsonObject{});
        record.insert(QStringLiteral("truncated"), true);
        bytes = QJsonDocument(record).toJson(QJsonDocument::Compact);
    }
    return bytes + '\n';
}
} // namespace detail
} // namespace snow_shot::diagnostics
