#include "snow_shot/update/startupupdate.h"
#include "snow_shot/app/shellimagelaunch.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QStandardPaths>
#include <QScopeGuard>
#include <QTimer>

#ifndef Q_OS_MACOS
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/diagnostics/processdiagnostics.h"

#include <QElapsedTimer>
#include <QProcess>
#include <QRegularExpression>

#include <algorithm>
#endif

namespace snow_shot::update {
namespace {
constexpr auto kSkipStartupUpdate = "--skip-startup-update";
}

UpdateService::Options defaultUpdateServiceOptions() {
    UpdateService::Options options;
    options.applicationDirectory = QCoreApplication::applicationDirPath();
    options.root = QFileInfo(options.applicationDirectory).dir().absolutePath();
    const QString identity = QString::fromLatin1(
        QCryptographicHash::hash(options.root.toUtf8(), QCryptographicHash::Sha256)
            .toHex()
            .left(24));
    options.cacheDirectory = QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation))
                                 .filePath(QStringLiteral("updates/") + identity);
    return options;
}

#ifndef Q_OS_MACOS
std::optional<bool> updateTransactionPending(const QString& helperPath, const QString& root) {
    const QString category = QStringLiteral("snow_shot.update");
    const QString event = QStringLiteral("updater.transaction_probe_failed");
    QElapsedTimer elapsed;
    elapsed.start();
    QByteArray stderrTail;
    QProcess helper;
    helper.setProcessEnvironment(
        diagnostics::DiagnosticsService::instance().childProcessEnvironment());
    const auto readDiagnostics = [&] {
        constexpr qsizetype limit = 16 * 1024;
        const QByteArray data = helper.readAllStandardError();
        stderrTail.append(data.last(std::min(data.size(), limit)));
        if (stderrTail.size() > limit)
            stderrTail.remove(0, stderrTail.size() - limit);
    };
    QObject::connect(&helper, &QProcess::readyReadStandardError, &helper, readDiagnostics);
    helper.start(helperPath,
                 {QStringLiteral("--transaction-state"), QStringLiteral("--target"), root},
                 QIODevice::ReadOnly);
    if (!helper.waitForStarted(10000)) {
        diagnostics::logEvent(category, event,
                              {{QStringLiteral("outcome"), QStringLiteral("start_failed")},
                               {QStringLiteral("duration_ms"), elapsed.elapsed()},
                               {QStringLiteral("code"), static_cast<int>(helper.error())}},
                              QtWarningMsg);
        return std::nullopt;
    }
    const qint64 pid = helper.processId();
    const bool finished = helper.waitForFinished(10000) || helper.state() == QProcess::NotRunning;
    readDiagnostics();
    QJsonObject fields{{QStringLiteral("child_pid"), pid},
                       {QStringLiteral("duration_ms"), elapsed.elapsed()},
                       {QStringLiteral("stage"), QStringLiteral("transaction_state")}};
    QString fatalReason;
    for (const auto& line : stderrTail.split('\n')) {
        const QString message = QString::fromUtf8(line).trimmed();
        const auto notice = diagnostics::childCrashMessage(message, &fatalReason);
        if (notice == diagnostics::ChildCrashMessage::Registered ||
            notice == diagnostics::ChildCrashMessage::RegistrationFailed) {
            const bool registered = notice == diagnostics::ChildCrashMessage::Registered;
            auto registration = fields;
            registration.insert(QStringLiteral("status"), registered ? QStringLiteral("registered")
                                                                     : QStringLiteral("failed"));
            diagnostics::logEvent(category, QStringLiteral("updater.crash_capture"), registration,
                                  registered ? QtInfoMsg : QtWarningMsg);
        }
        static const QRegularExpression errorCode(
            QStringLiteral("^updater\\.error ([a-z0-9_]{1,80})$"));
        const auto match = errorCode.match(message);
        if (match.hasMatch())
            fields.insert(QStringLiteral("code"), match.captured(1));
    }
    if (!fatalReason.isEmpty())
        fields.insert(QStringLiteral("reason"), fatalReason);
    if (!finished) {
        fields.insert(QStringLiteral("outcome"), QStringLiteral("wait_failed"));
        fields.insert(QStringLiteral("code"), static_cast<int>(helper.error()));
        diagnostics::logEvent(category, event, fields, QtWarningMsg);
        return std::nullopt;
    }
    const QByteArray output = helper.readAllStandardOutput().trimmed();
    QString outcome;
    if (helper.exitStatus() == QProcess::CrashExit || !fatalReason.isEmpty())
        outcome = QStringLiteral("crashed");
    else if (helper.exitCode() != 0)
        outcome = QStringLiteral("nonzero_exit");
    else if (output != "pending" && output != "clean")
        outcome = QStringLiteral("invalid_response");
    else
        return output == "pending";

    fields.insert(QStringLiteral("outcome"), outcome);
    diagnostics::logEvent(
        category, event,
        diagnostics::childExitFields(helper.exitCode(), helper.exitStatus(), fields),
        outcome == u"crashed" ? QtCriticalMsg : QtWarningMsg);
    diagnostics::DiagnosticsService::instance().requestMaintenance();
    return std::nullopt;
}
#endif

bool isStartupUpdateRelaunch(const QStringList& arguments) {
    return arguments.contains(QString::fromLatin1(kSkipStartupUpdate));
}

bool startupUpdateMayDelayLaunch(const QStringList& arguments) {
    return !app::parseShellImageLaunchRequest(arguments).requested;
}

QStringList normalStartupArguments(QStringList arguments) {
    arguments.removeAll(QString::fromLatin1(kSkipStartupUpdate));
    return arguments;
}

QStringList startupUpdateRelaunchArguments(bool foregroundRequested,
                                           const QStringList& imagePaths) {
    return startupUpdateShellArguments(foregroundRequested,
                                       app::shellImageLaunchArguments(imagePaths));
}

QStringList startupUpdateShellArguments(bool foregroundRequested,
                                        const QStringList& fileArguments) {
    QStringList arguments;
    if (foregroundRequested)
        arguments.append(QStringLiteral("--show-main-window"));
    else if (fileArguments.isEmpty())
        arguments.append(QStringLiteral("--autostart"));
    arguments.append(fileArguments);
    arguments.append(QString::fromLatin1(kSkipStartupUpdate));
    return arguments;
}

StartupUpdateResult runStartupUpdate(UpdateService& service, const std::function<bool()>& flush,
                                     const std::function<bool()>& foregroundRequested,
                                     std::chrono::milliseconds timeout,
                                     const std::function<QStringList()>& relaunchArguments) {
    if (!service.capabilities().install)
        return StartupUpdateResult::ContinueStartup;
    QEventLoop loop;
    QTimer deadline;
    deadline.setSingleShot(true);
    bool finished = false;
    StartupUpdateResult result = StartupUpdateResult::ContinueStartup;
    const auto finish = [&] {
        finished = true;
        deadline.stop();
        loop.quit();
    };
    QObject::connect(&service, &UpdateService::operationFinished, &loop,
                     [&](const QString&, const QString&) { finish(); });
    service.setHandoffApproval(&loop, [&] {
        if (!flush || !flush()) {
            service.reportBlocked(QCoreApplication::translate(
                "snow_shot::app::ApplicationController",
                "Your settings could not be saved. Please retry before updating"));
            return false;
        }
        if (!service.setRelaunchArguments(
                relaunchArguments ? relaunchArguments()
                                  : startupUpdateRelaunchArguments(foregroundRequested &&
                                                                   foregroundRequested()))) {
            service.reportBlocked(QCoreApplication::translate(
                "UpdateErrors", "The selected files exceed the update restart limit"));
            return false;
        }
        return true;
    });
    service.setHandoffValidation(&loop, [&] { return !finished; });
    const auto clearApproval = qScopeGuard([&] {
        service.setHandoffApproval(nullptr, {});
        service.setHandoffValidation(nullptr, {});
    });
    QObject::connect(&service, &UpdateService::handoffCommitted, &loop, [&] {
        result = StartupUpdateResult::ExitForUpdate;
        finish();
    });
    QObject::connect(&deadline, &QTimer::timeout, &loop, [&] {
        service.cancel();
        finish();
    });
    deadline.start(timeout);
    service.applyAtStartup();
    if (!finished)
        loop.exec();
    return result;
}

} // namespace snow_shot::update
