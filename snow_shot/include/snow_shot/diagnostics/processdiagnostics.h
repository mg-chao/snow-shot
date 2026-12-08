#pragma once

#include <QByteArrayView>
#include <QJsonObject>
#include <QProcess>
#include <QStringView>

#ifdef Q_OS_UNIX
#include <csignal>
#endif

namespace snow_shot::diagnostics {

// Pipe reads can split a line or a UTF-8 character. Discard a whole oversized line,
// including any marker-looking suffix in a later read.
class ChildDiagnosticLines {
  public:
    static constexpr qsizetype maximumBytes = 8192;

    template <typename Visitor> void consume(QByteArrayView bytes, bool finished, Visitor visit) {
        while (!bytes.empty()) {
            const auto newline = bytes.indexOf('\n');
            const auto part = newline < 0 ? bytes : bytes.first(newline);
            if (!m_oversized) {
                m_oversized = part.size() > maximumBytes - m_line.size();
                if (!m_oversized)
                    m_line.append(part);
            }
            if (newline < 0)
                break;
            finishLine(visit);
            bytes = bytes.sliced(newline + 1);
        }
        if (finished && (m_oversized || !m_line.isEmpty()))
            finishLine(visit);
    }

  private:
    template <typename Visitor> void finishLine(Visitor& visit) {
        if (m_oversized)
            m_line.resize(0);
        else if (m_line.endsWith('\r'))
            m_line.chop(1);
        visit(m_line, m_oversized);
        m_line.resize(0);
        m_oversized = false;
    }

    QByteArray m_line;
    bool m_oversized = false;
};

enum class ChildCrashMessage { Other, Registered, RegistrationFailed, Fatal };

inline ChildCrashMessage childCrashMessage(QStringView message, QString* reason) {
    if (message == u"snow.diagnostics: crash capture registered")
        return ChildCrashMessage::Registered;
    if (message == u"snow.diagnostics: crash capture registration failed")
        return ChildCrashMessage::RegistrationFailed;

    constexpr auto prefix = QStringView(u"snow.diagnostics: fatal ");
    if (message.startsWith(prefix)) {
        const auto event = message.sliced(prefix.size());
        if (event == u"runtime.panic" || event == u"runtime.abort" || event == u"cpp.terminate" ||
            event == u"crt.invalid_parameter" || event == u"crt.pure_virtual_call") {
            *reason = event.toString();
            return ChildCrashMessage::Fatal;
        }
    }
    return ChildCrashMessage::Other;
}

#ifdef Q_OS_WIN
inline QStringView childCrashpadExitReason(quint32 code) {
    // Crashpad's fallback exit codes are outside Qt's Windows crash-status range.
    switch (code) {
    case 0x40000015:
        return u"fatal_app_exit";
    case 0xffff7001:
        return u"crashpad_no_dump";
    case 0xffff7002:
        return u"crashpad_snapshot_failed";
    case 0xffff7003:
        return u"crashpad_not_connected";
    case 0xe0534e4f:
        return u"runtime_failure";
    default:
        return {};
    }
}
#endif

enum class ChildExit { Clean, Nonzero, Crash, Terminated, StoppedByParent };

struct ChildStopRequests {
    bool terminate = false;
    bool kill = false;
};

inline ChildExit classifyChildExit(int code, QProcess::ExitStatus status,
                                   const QString& fatalReason, ChildStopRequests stop = {}) {
    if (!fatalReason.isEmpty())
        return ChildExit::Crash;
#ifdef Q_OS_WIN
    if (!childCrashpadExitReason(static_cast<quint32>(code)).isEmpty())
        return ChildExit::Crash;
    // QProcess::kill() supplies this exit code. terminate() posts WM_CLOSE.
    constexpr int qtKillExitCode = 0xf291;
    if (stop.kill && status == QProcess::CrashExit && code == qtKillExitCode)
        return ChildExit::StoppedByParent;
#elif defined(Q_OS_UNIX)
    if (status == QProcess::CrashExit) {
        if ((stop.kill && code == SIGKILL) || (stop.terminate && code == SIGTERM))
            return ChildExit::StoppedByParent;
        if (code == SIGKILL || code == SIGTERM || code == SIGINT || code == SIGHUP)
            return ChildExit::Terminated;
    }
#else
    Q_UNUSED(stop);
#endif
    if (status == QProcess::CrashExit)
        return ChildExit::Crash;
    return code == 0 ? ChildExit::Clean : ChildExit::Nonzero;
}

inline QJsonObject childExitFields(int code, QProcess::ExitStatus status, QJsonObject fields = {}) {
    fields.insert(QStringLiteral("exit_code"), code);
    fields.insert(QStringLiteral("status"), status == QProcess::CrashExit
                                                ? QStringLiteral("crash_exit")
                                                : QStringLiteral("normal_exit"));
#ifdef Q_OS_WIN
    const auto nativeCode = static_cast<quint32>(code);
    fields.insert(QStringLiteral("exit_code_hex"),
                  QStringLiteral("0x%1").arg(nativeCode, 8, 16, u'0'));
    const auto reason = childCrashpadExitReason(nativeCode);
    if (!reason.isEmpty())
        fields.insert(QStringLiteral("native_exit_reason"), reason.toString());
#elif defined(Q_OS_UNIX)
    // Qt returns the signal number in exitCode() for a signaled child on Unix.
    if (status == QProcess::CrashExit && code > 0)
        fields.insert(QStringLiteral("exit_signal"), code);
#endif
    return fields;
}

} // namespace snow_shot::diagnostics
