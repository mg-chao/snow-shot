#pragma once

#include <QJsonObject>
#include <QProcess>
#include <QStringView>

namespace snow_shot::diagnostics {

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

inline QJsonObject childExitFields(int code, QProcess::ExitStatus status, QJsonObject fields = {}) {
    fields.insert(QStringLiteral("exit_code"), code);
    fields.insert(QStringLiteral("status"), status == QProcess::CrashExit
                                                ? QStringLiteral("crash_exit")
                                                : QStringLiteral("normal_exit"));
#ifdef Q_OS_WIN
    fields.insert(QStringLiteral("exit_code_hex"),
                  QStringLiteral("0x%1").arg(static_cast<quint32>(code), 8, 16, u'0'));
#endif
    return fields;
}

} // namespace snow_shot::diagnostics
