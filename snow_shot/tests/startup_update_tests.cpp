#include "snow_shot/app/singleinstancecoordinator.h"
#include "snow_shot/app/applicationinputguard.h"
#include "snow_shot/app/shellimagelaunch.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "snow_shot/update/startupupdate.h"
#include "snow_shot/update/relaunchintent.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <cstdlib>
#include <iostream>
#include <string>

using snow_shot::update::StartupUpdateResult;
using snow_shot::update::UpdateService;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

QString argument(int argc, char** argv, const char* name) {
    for (int index = 1; index + 1 < argc; ++index) {
        if (QByteArray(argv[index]) == name)
            return QString::fromLocal8Bit(argv[index + 1]);
    }
    return {};
}

void frame(const QJsonObject& value) {
    std::cout << QJsonDocument(value).toJson(QJsonDocument::Compact).constData() << '\n'
              << std::flush;
}

void status(const char* state) {
    frame({{QStringLiteral("protocol"), 2},
           {QStringLiteral("type"), QStringLiteral("status")},
           {QStringLiteral("status"),
            QJsonObject{{QStringLiteral("state"), QString::fromLatin1(state)},
                        {QStringLiteral("version"), QStringLiteral("2.0.0")}}}});
}

void complete(const char* outcome, const char* state) {
    frame({{QStringLiteral("protocol"), 2},
           {QStringLiteral("type"), QStringLiteral("operation_complete")},
           {QStringLiteral("operation"), QStringLiteral("apply")},
           {QStringLiteral("outcome"), QString::fromLatin1(outcome)},
           {QStringLiteral("status"),
            QJsonObject{{QStringLiteral("state"), QString::fromLatin1(state)},
                        {QStringLiteral("version"), QStringLiteral("2.0.0")}}}});
}

void saveCommand(const QString& cache, const QJsonObject& command,
                 const QString& name = QStringLiteral("handoff.json")) {
    require(QDir().mkpath(cache), "create fake startup cache");
    QFile file(QDir(cache).filePath(name));
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "record startup handoff");
    file.write(QJsonDocument(command).toJson(QJsonDocument::Compact));
}

QJsonObject handoff(const QString& cache, const QString& name = QStringLiteral("handoff.json")) {
    QFile file(QDir(cache).filePath(name));
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object()
                                          : QJsonObject{};
}

int fakeSidecar(int argc, char** argv) {
    const QString scenario = QUrl(argument(argc, argv, "--github-api-url")).path().mid(1);
    const QString cache = argument(argc, argv, "--cache");
    frame({{QStringLiteral("protocol"), 2},
           {QStringLiteral("type"), QStringLiteral("hello")},
           {QStringLiteral("updaterVersion"), QStringLiteral("test")}});
    status("Idle");
    std::string line;
    while (std::getline(std::cin, line)) {
        const auto command = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
        const QString name = command.value(QStringLiteral("command")).toString();
        if (name == u"execute") {
            require(command.value(QStringLiteral("operation")).toString() == u"apply" &&
                        command.value(QStringLiteral("trigger")).toString() == u"startup" &&
                        command.value(QStringLiteral("mode")).toString() == u"next_launch",
                    "startup uses only the cached apply operation");
            if (scenario == u"absent" || scenario == u"invalid" || scenario == u"partial") {
                complete("success", "Available");
                return 0;
            }
            if (scenario == u"declined" || scenario == u"failed") {
                complete("failed", "Failed");
                return 0;
            }
            if (scenario == u"malformed") {
                std::cout << "{invalid}\n" << std::flush;
                return 0;
            }
            if (scenario == u"timeout")
                continue;
            status("Applying");
            if (scenario == u"late-ready") {
                require(QDir().mkpath(cache), "create gated startup cache");
                const QString release = QDir(cache).filePath(QStringLiteral("release-ready"));
                QElapsedTimer wait;
                wait.start();
                while (!QFileInfo::exists(release) && wait.elapsed() < 5000)
                    QThread::msleep(1);
                require(QFileInfo::exists(release), "parent releases late readiness after timeout");
            }
            if (scenario == u"delayed")
                QThread::msleep(250);
            frame({{QStringLiteral("protocol"), 2},
                   {QStringLiteral("type"), QStringLiteral("handoff_ready")}});
        } else if (name == u"handoff_decision") {
            saveCommand(cache, command);
            const bool proceed = command.value(QStringLiteral("proceed")).toBool();
            if (scenario.startsWith(u"late-forward")) {
                QElapsedTimer deadline;
                deadline.start();
                while (!QFileInfo::exists(QDir(cache).filePath(QStringLiteral("forwarded"))) &&
                       deadline.elapsed() < 5000)
                    QThread::msleep(1);
                require(deadline.elapsed() < 5000,
                        "late foreground request arrives before commitment acknowledgment");
            }
            frame({{QStringLiteral("protocol"), 2},
                   {QStringLiteral("type"), QStringLiteral("command_result")},
                   {QStringLiteral("id"), command.value(QStringLiteral("id"))},
                   {QStringLiteral("ok"), scenario != u"commit-failed"}});
            if (!proceed) {
                complete("cancelled", "Ready");
                return 0;
            }
            if (scenario == u"commit-failed")
                return 0;
        } else if (name == u"relaunch_arguments") {
            const bool accepted = scenario != u"late-forward-failed";
            saveCommand(cache, command, QStringLiteral("relaunch.json"));
            if (scenario == u"late-forward-disconnected")
                return 0;
            frame({{QStringLiteral("protocol"), 2},
                   {QStringLiteral("type"), QStringLiteral("command_result")},
                   {QStringLiteral("id"), command.value(QStringLiteral("id"))},
                   {QStringLiteral("ok"), accepted}});
            if (!accepted) {
                complete("failed", "Failed");
                return 0;
            }
        } else if (name == u"cancel" || name == u"shutdown") {
            complete("cancelled", "Idle");
            return 0;
        }
    }
    return 0;
}

class ProbeCollector final : public snow_shot::diagnostics::CrashCollector {
  public:
    bool initialize(const QString&, const QString&, const QString&, QString*) override {
        return true;
    }
    snow_shot::diagnostics::CrashReportListing listReports() override {
        return {};
    }
    bool removeReport(const QString&) override {
        return false;
    }
    QString pipeName() const override {
        return QStringLiteral("fixture-pipe");
    }
};

void checkTransactionProbeDiagnostics() {
    using snow_shot::diagnostics::DiagnosticsOptions;
    using snow_shot::diagnostics::DiagnosticsService;
    using snow_shot::update::updateTransactionPending;
    QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                            QStringLiteral("/snow-update-probe-XXXXXX"));
    require(directory.isValid(), "create transaction diagnostics directory");
    DiagnosticsOptions options;
    options.directories = {directory.path()};
    options.crashCollector = std::make_shared<ProbeCollector>();
    options.installMessageHandler = false;
    auto& service = DiagnosticsService::instance();
    require(service.initialize(std::move(options)), "initialize transaction diagnostics");

    QBuffer recovery;
    recovery.setData("ready\n");
    require(recovery.open(QIODevice::ReadWrite) &&
                snow_shot::update::exchangeRecoveryHandoff(&recovery).isEmpty() &&
                recovery.data() == "ready\ngo\n",
            "complete recovery only after sending go");
    recovery.close();
    require(recovery.open(QIODevice::ReadOnly) &&
                snow_shot::update::exchangeRecoveryHandoff(&recovery) == u"write_go",
            "a failed go write is a failed recovery handoff");

    const QString executable = QCoreApplication::applicationFilePath();
    require(updateTransactionPending(executable, QStringLiteral("pending")) == true &&
                updateTransactionPending(executable, QStringLiteral("clean")) == false,
            "transaction probe reads both successful replies");
    require(updateTransactionPending(executable, QStringLiteral("registration-timeout")) == false,
            "a Crashpad registration timeout preserves a successful transaction reply");
    require(!updateTransactionPending(directory.filePath(QStringLiteral("missing-helper.exe")),
                                      QStringLiteral("clean")) &&
                !updateTransactionPending(executable, QStringLiteral("nonzero")) &&
                !updateTransactionPending(executable, QStringLiteral("fatal")) &&
                !updateTransactionPending(executable, QStringLiteral("no-dump")) &&
                !updateTransactionPending(executable, QStringLiteral("invalid")),
            "transaction probe rejects failures");
    require(updateTransactionPending(executable, QStringLiteral("busy-collector"), 1000) == true,
            "a stalled diagnostic attachment cannot suppress a pending update");

    QLocalServer recoveryServer;
    recoveryServer.setSocketOptions(QLocalServer::UserAccessOption);
    const QString pipe =
        QStringLiteral("snow-recovery-") + QUuid::createUuid().toString(QUuid::Id128);
    require(recoveryServer.listen(pipe), "listen for the detached recovery helper");
    const QStringList recoveryArguments{QStringLiteral("--launch"), QStringLiteral("--recovery"),
                                        QStringLiteral("--pipe"), pipe};
    qint64 recoveryPid = 0;
    require(snow_shot::update::startUpdateRecovery(executable, recoveryArguments, &recoveryPid) &&
                recoveryPid > 0,
            "launch recovery while the collector endpoint is still configured");
    require(recoveryServer.waitForNewConnection(5000), "recovery connects without Crashpad");
    auto* channel = recoveryServer.nextPendingConnection();
    require(snow_shot::update::exchangeRecoveryHandoff(channel).isEmpty(),
            "complete the recovery handoff after a stalled probe");
    require((channel->canReadLine() || channel->waitForReadyRead(5000)) &&
                channel->readLine() == "received\n",
            "the detached recovery helper receives go");

    require(service.flush(), "persist transaction probe diagnostics");
    QFile file(service.status().currentFile);
    require(file.open(QIODevice::ReadOnly), "read transaction diagnostics");
    QStringList outcomes;
    int registrationTimeouts = 0;
    for (const auto& line : file.readAll().split('\n')) {
        require(!line.contains("private probe"), "keep raw probe output out of diagnostics");
        const auto row = QJsonDocument::fromJson(line).object();
        const auto event = row.value(QStringLiteral("event")).toString();
        const auto fields = row.value(QStringLiteral("fields")).toObject();
        if (event == u"updater.crash_capture" &&
            fields.value(QStringLiteral("status")).toString() == u"timed_out") {
            require(fields.value(QStringLiteral("stage")).toString() == u"transaction_state" &&
                        fields.value(QStringLiteral("child_pid")).toInteger() > 0,
                    "correlate the registration timeout with the successful probe");
            ++registrationTimeouts;
        }
        if (event != u"updater.transaction_probe_failed")
            continue;
        const auto outcome = fields.value(QStringLiteral("outcome")).toString();
        outcomes.append(outcome);
        if (outcome == u"nonzero_exit") {
            require(fields.value(QStringLiteral("code")) == QStringLiteral("fixture_failure"),
                    "keep the bounded updater error code");
        } else if (outcome == u"crashed") {
            require(
                fields.value(QStringLiteral("child_pid")).toInteger() > 0 &&
                    (fields.value(QStringLiteral("reason")) == QStringLiteral("runtime.panic") ||
                     fields.value(QStringLiteral("native_exit_reason")) ==
                         QStringLiteral("crashpad_no_dump")),
                "the probe correlates a fatal marker or crash exit code with the child");
        }
    }
    require(outcomes == QStringList{QStringLiteral("start_failed"), QStringLiteral("nonzero_exit"),
                                    QStringLiteral("crashed"), QStringLiteral("crashed"),
                                    QStringLiteral("invalid_response"),
                                    QStringLiteral("wait_failed")},
            "transaction failures have distinct diagnostic outcomes");
    require(registrationTimeouts == 1, "record the successful probe's registration timeout once");
    file.close();
    service.shutdown();
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 5 && QByteArray(argv[1]) == "--launch" && QByteArray(argv[2]) == "--recovery" &&
        QByteArray(argv[3]) == "--pipe") {
        QCoreApplication fixture(argc, argv);
        require(qgetenv("SNOW_SHOT_CRASHPAD_PIPE").isEmpty() &&
                    qgetenv("SNOW_SHOT_DIAGNOSTICS_SESSION").size() == 32,
                "skip Crashpad registration and retain the diagnostic session in recovery");
        QLocalSocket channel;
        channel.connectToServer(fixture.arguments().at(4));
        require(channel.waitForConnected(5000) && channel.write("ready\n", 6) == 6 &&
                    (channel.bytesToWrite() == 0 || channel.waitForBytesWritten(5000)),
                "send the recovery ready frame");
        require((channel.canReadLine() || channel.waitForReadyRead(5000)) &&
                    channel.readLine() == "go\n",
                "read the recovery approval");
        require(channel.write("received\n", 9) == 9 &&
                    (channel.bytesToWrite() == 0 || channel.waitForBytesWritten(5000)),
                "acknowledge recovery approval to the fixture");
        return 0;
    }
    if (argc == 4 && QByteArray(argv[1]) == "--transaction-state") {
        const QByteArray response(argv[3]);
        if (response == "registration-timeout") {
            std::cerr << "snow.diagnostics: crash capture registration timed out";
            std::cout << "clean\n";
            return 0;
        }
        if (response == "busy-collector") {
            require(qgetenv("SNOW_SHOT_DIAGNOSTICS_SESSION").size() == 32,
                    "keep the session on retry");
            if (!qgetenv("SNOW_SHOT_CRASHPAD_PIPE").isEmpty())
                QThread::sleep(10);
            std::cout << "pending\n";
            return 0;
        }
        if (response == "nonzero") {
            require(qgetenv("SNOW_SHOT_DIAGNOSTICS_SESSION").size() == 32,
                    "transaction probe receives the current diagnostic session");
            std::cerr << "private probe stderr\nupdater.error fixture_failure\n";
            return 23;
        }
        if (response == "fatal") {
            std::cerr << "snow.diagnostics: fatal runtime.panic";
            return 3;
        }
        if (response == "no-dump")
            return static_cast<int>(0xffff7001u);
        std::cout << (response == "invalid" ? "private probe output" : response.constData())
                  << '\n';
        return 0;
    }
    for (int index = 1; index < argc; ++index) {
        if (QByteArray(argv[index]) == "--service")
            return fakeSidecar(argc, argv);
    }
    QCoreApplication::setOrganizationName(QStringLiteral("SnowShotTests"));
    QCoreApplication::setApplicationName(argument(argc, argv, "--forward-startup-test").isEmpty()
                                             ? QStringLiteral("startup-update-") +
                                                   QUuid::createUuid().toString(QUuid::Id128)
                                             : argument(argc, argv, "--forward-startup-test"));
    QCoreApplication app(argc, argv);
    if (!argument(argc, argv, "--forward-startup-test").isEmpty()) {
        snow_shot::app::SingleInstanceCoordinator secondary;
        auto forwarded = app.arguments().mid(3);
        if (forwarded.isEmpty())
            forwarded.append(QStringLiteral("--show-main-window"));
        forwarded.prepend(QStringLiteral("snow-shot"));
        return secondary.acquireOrForward(forwarded).outcome ==
                       snow_shot::app::SingleInstanceOutcome::Forwarded
                   ? EXIT_SUCCESS
                   : EXIT_FAILURE;
    }

    checkTransactionProbeDiagnostics();

    {
        snow_shot::app::ApplicationInputGuard guard(nullptr);
        for (const auto type : {QEvent::KeyPress, QEvent::MouseButtonPress, QEvent::Shortcut,
                                QEvent::Drop, QEvent::Close, QEvent::Quit}) {
            QEvent event(type);
            require(!guard.eventFilter(nullptr, &event), "ordinary input is allowed");
            guard.active = true;
            require(guard.eventFilter(nullptr, &event), "handoff input cannot mutate or close");
            guard.active = false;
            require(!guard.eventFilter(nullptr, &event), "failed handoff restores input");
        }
        guard.active = true;
        for (const auto type : {QEvent::Paint, QEvent::Timer, QEvent::SockAct}) {
            QEvent event(type);
            require(!guard.eventFilter(nullptr, &event),
                    "handoff keeps painting and IPC responsive");
        }
    }

    const QStringList original{QStringLiteral("snow-shot"), QStringLiteral("--autostart"),
                               QStringLiteral("--skip-startup-update")};
    {
        using namespace snow_shot::update;
        const auto maximum = static_cast<int>(kMaximumRelaunchArgumentsBytes);
        require(relaunchIntentFits({QString(maximum - 4, u'x')}, QStringLiteral("app.exe")),
                "relaunch budget includes the compact JSON array delimiters");
        require(!relaunchIntentFits({QString(maximum - 3, u'x')}, QStringLiteral("app.exe")),
                "relaunch budget refuses the first byte beyond its boundary");
        require(!relaunchIntentFits({QString(maximum / 2, u'\\')}, QStringLiteral("app.exe")) &&
                    !relaunchIntentFits({QString(maximum / 3, QChar(0x96ea))},
                                        QStringLiteral("app.exe")),
                "escaping and UTF-8 bytes consume capacity rather than UTF-16 characters");
        require(!relaunchIntentFits({QStringLiteral("--autostart")}, QString(32751, u'x')),
                "native command line admission includes executable quoting and terminating NUL");
        QStringList supplementary{QStringLiteral("--edit-with-snow-shot"),
                                  QDir::temp().filePath(QStringLiteral("image "))};
        const auto remaining = maximum - QJsonDocument(QJsonArray::fromStringList(supplementary))
                                             .toJson(QJsonDocument::Compact)
                                             .size();
        supplementary.last().append(QString::fromUcs4(U"\U0001f642").repeated(remaining / 4));
        supplementary.last().append(QString(remaining % 4, u'x'));
        require(relaunchIntentFits(supplementary, QStringLiteral("app.exe")),
                "supplementary Unicode fits at the exact serialized UTF-8 boundary");
        supplementary.last().append(u'x');
        require(!relaunchIntentFits(supplementary, QStringLiteral("app.exe")),
                "supplementary Unicode cannot be budgeted as UTF-16 units");
        UpdateService bounded(UpdateService::Options{});
        require(bounded.setRelaunchArguments({QStringLiteral("--autostart")}) &&
                    !bounded.setRelaunchArguments({QString(maximum, u'x')}),
                "oversized intent is explicitly refused before mutating service state");
    }
    require(snow_shot::update::isStartupUpdateRelaunch(original), "detect updater relaunch guard");
    require(snow_shot::update::startupUpdateMayDelayLaunch(original) &&
                !snow_shot::update::startupUpdateMayDelayLaunch(
                    snow_shot::app::shellImageLaunchArguments(
                        {QDir::temp().filePath(QStringLiteral("edit.png"))})) &&
                !snow_shot::update::startupUpdateMayDelayLaunch(
                    {QStringLiteral("--edit-with-snow-shot")}),
            "ordinary startup can update, while file opens and invalid operands resolve promptly");
    require(snow_shot::update::normalStartupArguments(original) ==
                QStringList{QStringLiteral("snow-shot"), QStringLiteral("--autostart")},
            "strip updater guard before ordinary launch processing");
    require(snow_shot::update::startupUpdateRelaunchArguments() ==
                QStringList{QStringLiteral("--autostart"), QStringLiteral("--skip-startup-update")},
            "automatic updates relaunch in the tray and skip the startup gate once");
    require(snow_shot::update::startupUpdateRelaunchArguments(true) ==
                QStringList{QStringLiteral("--show-main-window"),
                            QStringLiteral("--skip-startup-update")},
            "a new foreground request opens the replacement and skips the startup gate once");
    const auto defaults = snow_shot::update::defaultUpdateServiceOptions();
    require(defaults.root == QFileInfo(defaults.applicationDirectory).dir().absolutePath() &&
                QFileInfo(defaults.cacheDirectory).fileName().size() == 24,
            "startup and running services share the installation-specific cache factory");

#ifdef Q_OS_WIN
    // The copied sidecar needs the same deployed DLLs as this test executable.
    qputenv("PATH", QDir::toNativeSeparators(QCoreApplication::applicationDirPath()).toLocal8Bit() +
                        ';' + qgetenv("PATH"));
    QTemporaryDir directory;
    require(directory.isValid(), "create startup test directory");
    const QString root = directory.filePath(QStringLiteral("Snow Shot"));
    const QString binary = QDir(root).filePath(QStringLiteral("bin"));
    require(QDir().mkpath(binary), "create startup installation");
    require(QFile::copy(QCoreApplication::applicationFilePath(),
                        QDir(binary).filePath(QStringLiteral("snow-shot-updater.exe"))),
            "copy startup fake updater");
    int index = 0;
    const auto options = [&](const QString& scenario) {
        UpdateService::Options result;
        result.root = root;
        result.applicationDirectory = binary;
        result.cacheDirectory = directory.filePath(QStringLiteral("cache-%1").arg(++index));
        result.githubApiUrl = QUrl(QStringLiteral("https://updates.example.test/") + scenario);
        return result;
    };

    const QStringList initialImages{directory.filePath(QStringLiteral("\u56fe\u7247 one.png")),
                                    directory.filePath(QStringLiteral("second image.avif"))};
    {
        auto value = options(QStringLiteral("ready"));
        const QString cache = value.cacheDirectory;
        UpdateService service(std::move(value));
        service.setMode(QStringLiteral("next_launch"));
        const QStringList acceptedPaths{
            directory.filePath(QString(snow_shot::update::kMaximumRelaunchArgumentsBytes, u'x'))};
        int commits = 0;
        QString reportedReason;
        QObject::connect(&service, &UpdateService::statusChanged, &app, [&] {
            if (!service.status().error.isEmpty())
                reportedReason = service.status().error;
        });
        QObject::connect(&service, &UpdateService::handoffCommitted, &app, [&] { ++commits; });
        require(snow_shot::update::runStartupUpdate(
                    service, [] { return true; }, {}, std::chrono::seconds(5),
                    [&] {
                        return snow_shot::update::startupUpdateRelaunchArguments(false,
                                                                                 acceptedPaths);
                    }) == StartupUpdateResult::ContinueStartup &&
                    commits == 0 && !service.handoffPending(),
                "already accepted oversized intent refuses handoff before helper commitment");
        require(!handoff(cache).value(QStringLiteral("proceed")).toBool(true) &&
                    acceptedPaths.size() == 1 &&
                    reportedReason ==
                        QCoreApplication::translate(
                            "UpdateErrors", "The selected files exceed the update restart limit"),
                "refused update preserves the caller's complete intent for normal startup");
    }
    const auto initialIntent =
        snow_shot::update::startupUpdateRelaunchArguments(false, initialImages);
    require(!initialIntent.contains(QStringLiteral("--autostart")) &&
                !initialIntent.contains(QStringLiteral("--show-main-window")) &&
                snow_shot::app::parseShellImageLaunchRequest(initialIntent).paths == initialImages,
            "shell relaunch preserves all image paths without opening the main window");
    require(snow_shot::app::parseShellImageLaunchRequest(
                snow_shot::update::startupUpdateRelaunchArguments(true, initialImages))
                    .paths == initialImages,
            "an explicit foreground request does not erase shell images");

    for (const QString& scenario :
         {QStringLiteral("ready"), QStringLiteral("commit-failed"), QStringLiteral("late-forward"),
          QStringLiteral("late-forward-failed"), QStringLiteral("late-forward-disconnected")}) {
        const bool late = scenario.startsWith(u"late-forward");
        const bool accepted = scenario == u"ready" || scenario == u"late-forward";
        snow_shot::app::SingleInstanceCoordinator primary;
        require(primary.acquireOrForward({QStringLiteral("snow-shot")}).outcome ==
                    snow_shot::app::SingleInstanceOutcome::Primary,
                "acquire shell startup singleton");
        auto value = options(scenario);
        const QString cache = value.cacheDirectory;
        UpdateService service(std::move(value));
        service.setMode(QStringLiteral("next_launch"));
        QStringList images = initialImages;
        const QStringList forwardedImages{directory.filePath(QStringLiteral("late \u96ea.jpeg")),
                                          directory.filePath(QStringLiteral("last image.webp"))};
        QProcess secondary;
        QObject::connect(&service, &UpdateService::handoffPendingChanged, &app, [&](bool pending) {
            if (pending && late)
                QTimer::singleShot(0, &app, [&] {
                    QStringList arguments{QStringLiteral("--forward-startup-test"),
                                          QCoreApplication::applicationName()};
                    arguments.append(snow_shot::app::shellImageLaunchArguments(forwardedImages));
                    secondary.start(QCoreApplication::applicationFilePath(), arguments);
                });
        });
        const auto connection = QObject::connect(
            &primary, &snow_shot::app::SingleInstanceCoordinator::launchRequestReceived, &app,
            [&](const QStringList& arguments) {
                const auto request = snow_shot::app::parseShellImageLaunchRequest(arguments);
                require(request.valid && request.paths == forwardedImages,
                        "shell paths preserve Unicode and spaces through single-instance IPC");
                images.append(request.paths);
                service.setRelaunchArguments(
                    snow_shot::update::startupUpdateRelaunchArguments(false, images));
                QFile marker(QDir(cache).filePath(QStringLiteral("forwarded")));
                require(marker.open(QIODevice::WriteOnly), "acknowledge shell forwarding");
            });
        const auto result = snow_shot::update::runStartupUpdate(
            service, [] { return true; }, {}, std::chrono::seconds(5),
            [&] { return snow_shot::update::startupUpdateRelaunchArguments(false, images); });
        QObject::disconnect(connection);
        if (result != (accepted ? StartupUpdateResult::ExitForUpdate
                                : StartupUpdateResult::ContinueStartup)) {
            std::cerr << "Shell startup scenario " << scenario.toStdString() << ": "
                      << service.status().error.toStdString() << '\n';
        }
        require(result == (accepted ? StartupUpdateResult::ExitForUpdate
                                    : StartupUpdateResult::ContinueStartup),
                "shell relaunch acknowledgment gates startup exit");
        require(handoff(cache).value(QStringLiteral("relaunchArguments")).toArray() ==
                    QJsonArray::fromStringList(initialIntent),
                "initial shell images are included in the committed handoff request");
        if (late) {
            require(
                (secondary.state() == QProcess::NotRunning || secondary.waitForFinished(3000)) &&
                    secondary.exitCode() == 0,
                "late shell launch forwards successfully");
            require(images == initialImages + forwardedImages &&
                        handoff(cache, QStringLiteral("relaunch.json"))
                                .value(QStringLiteral("relaunchArguments"))
                                .toArray() ==
                            QJsonArray::fromStringList(
                                snow_shot::update::startupUpdateRelaunchArguments(false, images)),
                    "late shell images reach the replacement without erasing initial images");
            if (!accepted) {
                int handled = 0;
                primary.setLaunchRequestHandler([&](const QStringList& arguments) {
                    require(snow_shot::app::parseShellImageLaunchRequest(arguments).paths ==
                                forwardedImages,
                            "failed handoff retains the original forwarded shell request");
                    ++handled;
                });
                require(handled == 1, "failed handoff dispatches a shell request exactly once");
            }
        }
    }

    for (const QString& scenario :
         {QStringLiteral("absent"), QStringLiteral("invalid"), QStringLiteral("partial"),
          QStringLiteral("declined"), QStringLiteral("failed"), QStringLiteral("malformed"),
          QStringLiteral("timeout"), QStringLiteral("commit-failed")}) {
        UpdateService service(options(scenario));
        service.setMode(QStringLiteral("next_launch"));
        int flushes = 0;
        const auto result = snow_shot::update::runStartupUpdate(
            service,
            [&] {
                ++flushes;
                return true;
            },
            {}, scenario == u"timeout" ? std::chrono::milliseconds(100) : std::chrono::seconds(5));
        require(result == StartupUpdateResult::ContinueStartup,
                "cache no-op, rejected handoff, malformed response, and timeout continue startup");
        require(flushes == (scenario == u"commit-failed" ? 1 : 0),
                "only a prepared handoff flushes application storage");
    }

    {
        auto value = options(QStringLiteral("late-ready"));
        const QString cache = value.cacheDirectory;
        UpdateService service(std::move(value));
        service.setMode(QStringLiteral("next_launch"));
        int flushes = 0;
        int suspensions = 0;
        int commits = 0;
        QObject::connect(&service, &UpdateService::handoffPendingChanged, &app,
                         [&](bool pending) { suspensions += pending ? 1 : 0; });
        QObject::connect(&service, &UpdateService::handoffCommitted, &app, [&] { ++commits; });
        require(snow_shot::update::runStartupUpdate(
                    service,
                    [&] {
                        ++flushes;
                        return true;
                    },
                    {}, std::chrono::seconds(1)) == StartupUpdateResult::ContinueStartup &&
                    service.status().state == snow_shot::update::UpdateState::Applying,
                "startup timeout returns while readiness remains gated in helper");
        QFile release(QDir(cache).filePath(QStringLiteral("release-ready")));
        require(release.open(QIODevice::WriteOnly), "release readiness after owner scope ended");
        release.close();
        QElapsedTimer wait;
        wait.start();
        while (service.busy() && wait.elapsed() < 5000) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        require(!service.busy() && flushes == 0 && suspensions == 0 && commits == 0,
                "late readiness after timeout cannot use expired approval or suspend/commit");
    }

    for (const bool foregroundRequested : {false, true}) {
        auto value = options(QStringLiteral("ready"));
        const QString cache = value.cacheDirectory;
        UpdateService service(std::move(value));
        service.setMode(QStringLiteral("next_launch"));
        const auto result = snow_shot::update::runStartupUpdate(
            service, [] { return true; }, [&] { return foregroundRequested; });
        require(result == StartupUpdateResult::ExitForUpdate,
                "automatic update commits the requested launch behavior");
        require(handoff(cache).value(QStringLiteral("relaunchArguments")).toArray() ==
                    QJsonArray{foregroundRequested ? QStringLiteral("--show-main-window")
                                                   : QStringLiteral("--autostart"),
                               QStringLiteral("--skip-startup-update")},
                "automatic update stays in the tray unless a new foreground request arrives");
    }

    for (const bool flushSucceeds : {false, true}) {
        auto value = options(QStringLiteral("ready"));
        const QString cache = value.cacheDirectory;
        UpdateService service(std::move(value));
        service.setMode(QStringLiteral("next_launch"));
        int flushes = 0;
        const auto result = snow_shot::update::runStartupUpdate(service, [&] {
            ++flushes;
            return flushSucceeds;
        });
        require(flushes == 1, "startup handoff flushes exactly once");
        require(result == (flushSucceeds ? StartupUpdateResult::ExitForUpdate
                                         : StartupUpdateResult::ContinueStartup),
                "only a flushed and acknowledged handoff exits the application");
        const auto decision = handoff(cache);
        require(decision.value(QStringLiteral("proceed")).toBool() == flushSucceeds,
                "flush failure cancels installation before the parent exits");
        if (flushSucceeds)
            require(decision.value(QStringLiteral("relaunchArguments")).toArray() ==
                        QJsonArray{QStringLiteral("--autostart"),
                                   QStringLiteral("--skip-startup-update")},
                    "autostart stays in the tray and skips the next startup gate once");
    }

    for (const bool flushSucceeds : {false, true}) {
        snow_shot::app::SingleInstanceCoordinator primary;
        require(primary.acquireOrForward({QStringLiteral("snow-shot")}).outcome ==
                    snow_shot::app::SingleInstanceOutcome::Primary,
                "acquire startup singleton");
        auto value = options(QStringLiteral("delayed"));
        const QString cache = value.cacheDirectory;
        UpdateService service(std::move(value));
        service.setMode(QStringLiteral("next_launch"));
        QProcess secondary;
        bool secondaryStarted = false;
        bool foreground = false;
        QObject::connect(&service, &UpdateService::statusChanged, &app, [&] {
            if (service.status().state == snow_shot::update::UpdateState::Applying &&
                !secondaryStarted) {
                secondaryStarted = true;
                secondary.start(QCoreApplication::applicationFilePath(),
                                {QStringLiteral("--forward-startup-test"),
                                 QCoreApplication::applicationName()});
            }
        });
        const auto connection = QObject::connect(
            &primary, &snow_shot::app::SingleInstanceCoordinator::launchRequestReceived, &app,
            [&](const QStringList&) { foreground = true; });
        const auto result = snow_shot::update::runStartupUpdate(
            service, [&] { return flushSucceeds; }, [&] { return foreground; });
        QObject::disconnect(connection);
        require(secondaryStarted && foreground, "duplicate launch forwards during startup apply");
        require((secondary.state() == QProcess::NotRunning || secondary.waitForFinished(3000)) &&
                    secondary.exitCode() == 0,
                "duplicate launch does not become a second primary");
        require(result == (flushSucceeds ? StartupUpdateResult::ExitForUpdate
                                         : StartupUpdateResult::ContinueStartup),
                "forwarded activation preserves the startup handoff result");
        if (flushSucceeds) {
            require(handoff(cache).value(QStringLiteral("relaunchArguments")).toArray() ==
                        QJsonArray{QStringLiteral("--show-main-window"),
                                   QStringLiteral("--skip-startup-update")},
                    "forwarded foreground activation reaches the replacement application");
        } else {
            bool handled = false;
            primary.setLaunchRequestHandler([&](const QStringList&) { handled = true; });
            require(handled,
                    "fallback retains queued launch requests for the application controller");
        }
    }

    for (const QString& scenario :
         {QStringLiteral("late-forward"), QStringLiteral("late-forward-failed"),
          QStringLiteral("late-forward-disconnected")}) {
        const bool accepted = scenario == u"late-forward";
        snow_shot::app::SingleInstanceCoordinator primary;
        require(primary.acquireOrForward({QStringLiteral("snow-shot")}).outcome ==
                    snow_shot::app::SingleInstanceOutcome::Primary,
                "acquire late-forward startup singleton");
        auto value = options(scenario);
        const QString cache = value.cacheDirectory;
        UpdateService service(std::move(value));
        service.setMode(QStringLiteral("next_launch"));
        QProcess secondary;
        bool foreground = false;
        bool suspended = false;
        int commits = 0;
        QObject::connect(&service, &UpdateService::handoffPendingChanged, &app, [&](bool pending) {
            suspended = pending;
            if (pending)
                QTimer::singleShot(0, &app, [&] {
                    secondary.start(QCoreApplication::applicationFilePath(),
                                    {QStringLiteral("--forward-startup-test"),
                                     QCoreApplication::applicationName()});
                });
        });
        const auto connection = QObject::connect(
            &primary, &snow_shot::app::SingleInstanceCoordinator::launchRequestReceived, &app,
            [&](const QStringList&) {
                require(suspended && commits == 0, "forwarded launch arrives during commitment");
                foreground = true;
                service.setRelaunchArguments(
                    snow_shot::update::startupUpdateRelaunchArguments(foreground));
                QFile marker(QDir(cache).filePath(QStringLiteral("forwarded")));
                require(marker.open(QIODevice::WriteOnly),
                        "acknowledge late forwarding to fixture");
            });
        QObject::connect(&service, &UpdateService::handoffCommitted, &app, [&] {
            require(foreground && suspended, "commit follows the accepted late relaunch intent");
            ++commits;
        });
        const auto result = snow_shot::update::runStartupUpdate(service, [] { return true; });
        QObject::disconnect(connection);
        require(
            foreground &&
                (secondary.state() == QProcess::NotRunning || secondary.waitForFinished(3000)) &&
                secondary.exitCode() == 0,
            "late foreground request is successfully forwarded");
        require(
            handoff(cache).value(QStringLiteral("relaunchArguments")).toArray() ==
                QJsonArray{QStringLiteral("--autostart"), QStringLiteral("--skip-startup-update")},
            "initial handoff predates the foreground request");
        require(handoff(cache, QStringLiteral("relaunch.json"))
                        .value(QStringLiteral("relaunchArguments"))
                        .toArray() == QJsonArray{QStringLiteral("--show-main-window"),
                                                 QStringLiteral("--skip-startup-update")},
                "late foreground intent reaches the updater before the application exits");
        require(result == (accepted ? StartupUpdateResult::ExitForUpdate
                                    : StartupUpdateResult::ContinueStartup) &&
                    commits == (accepted ? 1 : 0) && suspended == accepted,
                "relaunch acknowledgment gates exit and failure restores suspended actions");
        if (!accepted) {
            bool handled = false;
            primary.setLaunchRequestHandler([&](const QStringList&) { handled = true; });
            require(handled, "failed commitment retains foreground requests for normal startup");
        }
    }
#endif
    return 0;
}
