#pragma once

#include <QDateTime>
#include <QJsonObject>
#include <QLoggingCategory>

namespace snow_shot::diagnostics::detail {
inline constexpr qsizetype kRecordLimit = 16 * 1024;

// Build the sanitized payload independently of the queue. Only the session's
// final envelope needs serialization with admission to assign sequence numbers.
class DiagnosticRecordEncoder final {
  public:
    explicit DiagnosticRecordEncoder(const QString& session) : sessionId(session) {}

    static QJsonObject payload(QtMsgType level, const QString& category, const QString& event,
                               const QString& message, const QJsonObject& fields,
                               const QMessageLogContext& context);
    QByteArray encode(QJsonObject payload, const QDateTime& now);
    QByteArray encode(QtMsgType level, const QString& category, const QString& event,
                      const QString& message, const QJsonObject& fields,
                      const QMessageLogContext& context, const QDateTime& now);

  private:
    const QString sessionId;
    quint64 sequence = 0;
};
} // namespace snow_shot::diagnostics::detail
