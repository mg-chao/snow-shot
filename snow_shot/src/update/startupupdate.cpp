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

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QProcess>
#include <QRegularExpression>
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
namespace {
std::optional<bool> probeTransaction(const QString& helperPath, const QString& root,
                                     const QProcessEnvironment& environment,
                                     int timeoutMilliseconds, bool& timedOut) {
    const QString category = QStringLiteral("snow_shot.update");
    const QString event = QStringLiteral("updater.transaction_probe_failed");
    QElapsedTimer elapsed;
    elapsed.start();
    diagnostics::ChildDiagnosticLines lines;
    QString fatalReason;
    QJsonObject fields{{QStringLiteral("stage"), QStringLiteral("transaction_state")}};
    QProcess helper;
    helper.setProcessEnvironment(environment);
    const auto readLine = [&](const QByteArray& line, bool oversized) {
        if (oversized)
            return;
        const QString message = QString::fromUtf8(line);
        const auto notice = diagnostics::childCrashMessage(message, &fatalReason);
        if (notice == diagnostics::ChildCrashMessage::Registered ||
            notice == diagnostics::ChildCrashMessage::RegistrationFailed) {
            const bool registered = notice == diagnostics::ChildCrashMessage::Registered;
            auto registration = fields;
            const auto status =
                registered ? QStringLiteral("registered") : QStringLiteral("failed");
            registration.insert(QStringLiteral("status"), status);
            diagnostics::logEvent(category, QStringLiteral("updater.crash_capture"), registration,
                                  registered ? QtInfoMsg : QtWarningMsg);
            return;
        }
        static const QRegularExpression errorCode(
            QStringLiteral("^updater\\.error ([a-z0-9_]{1,80})$"));
        const auto match = errorCode.match(message);
        if (match.hasMatch())
            fields.insert(QStringLiteral("code"), match.captured(1));
    };
    QObject::connect(&helper, &QProcess::readyReadStandardError, &helper,
                     [&] { lines.consume(helper.readAllStandardError(), false, readLine); });
    helper.start(helperPath,
                 {QStringLiteral("--transaction-state"), QStringLiteral("--target"), root},
                 QIODevice::ReadOnly);
    if (!helper.waitForStarted(timeoutMilliseconds)) {
        diagnostics::logEvent(category, event,
                              {{QStringLiteral("outcome"), QStringLiteral("start_failed")},
                               {QStringLiteral("duration_ms"), elapsed.elapsed()},
                               {QStringLiteral("code"), static_cast<int>(helper.error())}},
                              QtWarningMsg);
        return std::nullopt;
    }
    fields.insert(QStringLiteral("child_pid"), helper.processId());
    const bool finished =
        helper.waitForFinished(timeoutMilliseconds) || helper.state() == QProcess::NotRunning;
    fields.insert(QStringLiteral("duration_ms"), elapsed.elapsed());
    const auto error = helper.error();
    if (!finished) {
        helper.kill();
        const bool reaped =
            helper.waitForFinished(timeoutMilliseconds) || helper.state() == QProcess::NotRunning;
        timedOut = error == QProcess::Timedout && reaped;
    }
    lines.consume(helper.readAllStandardError(), true, readLine);
    if (!fatalReason.isEmpty())
        fields.insert(QStringLiteral("reason"), fatalReason);
    if (!finished) {
        fields.insert(QStringLiteral("outcome"), QStringLiteral("wait_failed"));
        fields.insert(QStringLiteral("code"), static_cast<int>(error));
        diagnostics::logEvent(category, event, fields, QtWarningMsg);
        return std::nullopt;
    }
    const QByteArray output = helper.readAllStandardOutput().trimmed();
    QString outcome;
    const auto exit =
        diagnostics::classifyChildExit(helper.exitCode(), helper.exitStatus(), fatalReason);
    if (exit == diagnostics::ChildExit::Crash || exit == diagnostics::ChildExit::Terminated)
        outcome = QStringLiteral("crashed");
    else if (exit == diagnostics::ChildExit::Nonzero)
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
} // namespace

std::optional<bool> updateTransactionPending(const QString& helperPath, const QString& root,
                                             int timeoutMilliseconds) {
    auto environment = diagnostics::DiagnosticsService::instance().childProcessEnvironment();
    bool timedOut = false;
    const auto result =
        probeTransaction(helperPath, root, environment, timeoutMilliseconds, timedOut);
    const auto pipe = QStringLiteral("SNOW_SHOT_CRASHPAD_PIPE");
    if (!timedOut || environment.value(pipe).isEmpty())
        return result;
    // Crashpad registration can wait for a busy pipe. This read-only probe is safe to repeat
    // after the first child has exited. Every other failure keeps its original outcome.
    environment.remove(pipe);
    return probeTransaction(helperPath, root, environment, timeoutMilliseconds, timedOut);
}

bool startUpdateRecovery(const QString& helperPath, const QStringList& arguments, qint64* pid) {
    auto environment = diagnostics::DiagnosticsService::instance().childProcessEnvironment();
    // Both the launcher and its detached broker inherit this environment. Recovery must proceed
    // even if Crashpad registration would block after a successful transaction probe.
    environment.remove(QStringLiteral("SNOW_SHOT_CRASHPAD_PIPE"));
    QProcess helper;
    helper.setProgram(helperPath);
    helper.setArguments(arguments);
    helper.setProcessEnvironment(environment);
    return helper.startDetached(pid);
}

QString exchangeRecoveryHandoff(QIODevice* channel) {
    if (!channel)
        return QStringLiteral("read_ready");
    QDeadlineTimer deadline(10000);
    while (!channel->canReadLine()) {
        if (deadline.hasExpired() ||
            !channel->waitForReadyRead(static_cast<int>(deadline.remainingTime())))
            return QStringLiteral("read_ready");
    }
    if (channel->readLine(16).trimmed() != "ready")
        return QStringLiteral("invalid_ready");
    if (channel->write("go\n", 3) != 3)
        return QStringLiteral("write_go");
    deadline.setRemainingTime(5000);
    while (channel->bytesToWrite() > 0) {
        if (deadline.hasExpired() ||
            !channel->waitForBytesWritten(static_cast<int>(deadline.remainingTime())))
            return QStringLiteral("write_go");
    }
    return {};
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
