#pragma once

#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_capture.h"

namespace snow_shot::diagnostics {

inline void recordCaptureBackendAttempt(DiagnosticsService& service,
                                        const SnowCaptureBackendAttempt& attempt) {
    const auto text = [](SnowCaptureDiagnosticText view) {
        return QString::fromUtf8(reinterpret_cast<const char*>(view.data),
                                 static_cast<qsizetype>(view.size));
    };
    const QString outcome = text(attempt.outcome);
    QJsonObject fields{
        {QStringLiteral("attempt_group_id"), QString::number(attempt.group_id)},
        {QStringLiteral("backend"), text(attempt.backend)},
        {QStringLiteral("operation"), text(attempt.operation)},
        {QStringLiteral("outcome"), outcome},
        {QStringLiteral("duration_ms"), static_cast<double>(attempt.elapsed_us) / 1000.0},
    };
    if (attempt.stage.size != 0)
        fields.insert(QStringLiteral("stage"), text(attempt.stage));
    if (attempt.reason.size != 0)
        fields.insert(QStringLiteral("reason"), text(attempt.reason));
    if (attempt.has_hresult != 0) {
        const QString value = QString::number(static_cast<quint32>(attempt.hresult), 16)
                                  .rightJustified(8, u'0')
                                  .toUpper();
        fields.insert(QStringLiteral("hresult"), QStringLiteral("0x") + value);
    }
    service.record(outcome == u"failed" ? QtWarningMsg : QtInfoMsg,
                   QStringLiteral("snow_shot.capture"), QStringLiteral("capture.backend_attempt"),
                   text(attempt.error), fields);
}

inline void captureBackendAttemptCallback(const SnowCaptureBackendAttempt* attempt) {
    recordCaptureBackendAttempt(DiagnosticsService::instance(), *attempt);
}

inline void recordCaptureFirstFrameTimeout(DiagnosticsService& service,
                                           const SnowCaptureFirstFrameTimeout& timeout) {
    const auto text = [](SnowCaptureDiagnosticText view) {
        return QString::fromUtf8(reinterpret_cast<const char*>(view.data),
                                 static_cast<qsizetype>(view.size));
    };
    service.record(
        QtWarningMsg, QStringLiteral("snow_shot.capture"),
        QStringLiteral("capture.first_frame_timeout"), {},
        {{QStringLiteral("backend"), text(timeout.backend)},
         {QStringLiteral("target"), text(timeout.target)},
         {QStringLiteral("elapsed_ms"), static_cast<double>(timeout.elapsed_us) / 1000.0},
         {QStringLiteral("budget_ms"), static_cast<double>(timeout.budget_us) / 1000.0},
         {QStringLiteral("blocking_call"), timeout.blocking_call != 0}});
}

inline void captureFirstFrameTimeoutCallback(const SnowCaptureFirstFrameTimeout* timeout) {
    recordCaptureFirstFrameTimeout(DiagnosticsService::instance(), *timeout);
}

} // namespace snow_shot::diagnostics
