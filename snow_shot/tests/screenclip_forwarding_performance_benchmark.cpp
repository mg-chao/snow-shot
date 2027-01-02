// SPDX-License-Identifier: GPL-3.0-or-later
// Alternating fresh senders against one idle instance. Measures IPC through dispatch, not capture.
#include "snow_shot/app/shelllaunchcoordinator.h"
#include "snow_shot/app/shellimagelaunch.h"
#include "snow_shot/app/singleinstancecoordinator.h"
#include "snow_shot/storage/internalpaths.h"
#include <QApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <QStandardPaths>
#include <QFile>
#include <QUuid>
#include <QEventLoop>
#include <cstdio>
#include <memory>
#include <chrono>

using namespace snow_shot::app;
using namespace std::chrono;
using Clock = steady_clock;
double ms(Clock::time_point from, Clock::time_point to) {
    return duration<double, std::milli>(to - from).count();
}
int main(int argc, char** argv) {
    const auto enter = Clock::now();
    if (classifyScreenClipOperands(argc, argv) == ScreenClipOperands::Invalid)
        return 64;
    const bool child = argc > 1;
    const bool gui = qEnvironmentVariableIntValue("CLIP_TEST_GUI") == 1;
    const auto key =
        child ? qEnvironmentVariable("CLIP_TEST_ID") : QUuid::createUuid().toString(QUuid::Id128);
    if (key.isEmpty())
        return 1;
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("SnowShotTests");
    QCoreApplication::setApplicationName("clip-forwarding-benchmark-" + key);
    std::unique_ptr<QTemporaryDir> scratch;
    if (!child)
        scratch = std::make_unique<QTemporaryDir>();
    const auto root = child ? qEnvironmentVariable("CLIP_TEST_ROOT") : scratch->path();
    if (!QDir::isAbsolutePath(root) || !QDir(root).exists())
        return 2;
    snow_shot::storage::initializeStorageLayout({root, root});
    auto reservation = SingleInstanceCoordinator::reservePrimaryLock();
    if (child == static_cast<bool>(reservation))
        return 3;
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    const auto beforeQt = Clock::now();
    std::unique_ptr<QCoreApplication> app;
    if (gui && child) {
        app = std::make_unique<QApplication>(argc, argv);
        if (QApplication::platformName() != u"windows")
            return 4;
    } else
        app = std::make_unique<QCoreApplication>(argc, argv);
    const auto afterQt = Clock::now();
    const bool fast = child && !gui;
    std::unique_ptr<SingleInstanceCoordinator> coordinator;
    if (!fast)
        coordinator = std::make_unique<SingleInstanceCoordinator>(std::move(reservation));
    auto arguments = fast ? QCoreApplication::arguments().mid(1)
                          : processLaunchOperands(QCoreApplication::arguments());
    const auto beforeParse = Clock::now();
    const auto initial = ShellLaunchCoordinator::parse(arguments);
    if (const auto* capture = std::get_if<CaptureLaunch>(&initial))
        arguments = screenClipArguments(*capture);
    const auto afterParse = Clock::now();
    const auto result = fast ? SingleInstanceCoordinator::forwardOrReserve(arguments, reservation)
                             : coordinator->acquireOrForward(arguments);
    const auto afterAck = Clock::now();
    if (child) {
        if (std::get<CaptureLaunch>(initial) != CaptureLaunch::Screenshot ||
            result.outcome != SingleInstanceOutcome::Forwarded)
            return 5;
        std::printf("%.6f,%.6f,%.6f,%.6f,%.6f\n", ms(enter, beforeQt), ms(beforeQt, afterQt),
                    ms(beforeParse, afterParse), ms(afterParse, afterAck), ms(enter, afterAck));
        return 0;
    }
    if (result.outcome != SingleInstanceOutcome::Primary)
        return 6;
    const QStringList request{QStringLiteral("--screenclip"),
                              QStringLiteral("ms-screenclip://capture/image?source=HotKey")};
    int received = 0;
    Clock::time_point receipt;
    coordinator->setLaunchRequestHandler([&](const QStringList& args) {
        if (args == screenClipArguments(CaptureLaunch::Screenshot) &&
            std::get<CaptureLaunch>(ShellLaunchCoordinator::parse(args)) ==
                CaptureLaunch::Screenshot) {
            receipt = Clock::now();
            ++received;
        }
    });
    coordinator->finishPrimaryStartup();
    std::puts("client,launch_to_handler_ms,launch_to_exit_ms,main_to_qt_ms,qt_init_ms,parse_ms,ipc_"
              "ack_ms,main_to_ack_ms");
    for (int i = 0; i < 88; ++i) {
        const bool widgets = (i % 4 == 0 || i % 4 == 3);
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert("CLIP_TEST_ID", key);
        env.insert("CLIP_TEST_ROOT", root);
        env.insert("CLIP_TEST_GUI", widgets ? "1" : "0");
        env.insert("QT_QPA_PLATFORM", "windows");
        QProcess process;
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(&process, &QProcess::finished, &loop, &QEventLoop::quit);
        process.setProcessEnvironment(env);
        process.setProgram(QCoreApplication::applicationFilePath());
        process.setArguments(request);
        timeout.start(5000);
        const auto start = Clock::now();
        process.start();
        if (process.state() != QProcess::NotRunning)
            loop.exec();
        const auto stop = Clock::now();
        if (!timeout.isActive() || process.exitStatus() != QProcess::NormalExit ||
            process.exitCode() != 0 || received != i + 1) {
            std::fprintf(stderr, "child failed, exit=%d, received=%d, %s\n", process.exitCode(),
                         received, process.readAllStandardError().constData());
            return 7;
        }
        const auto data = process.readAllStandardOutput().trimmed();
        if (data.count(',') != 4)
            return 8;
        if (i >= 8)
            std::printf("%s,%.6f,%.6f,%s\n", widgets ? "QApplication" : "QCoreApplication",
                        ms(start, receipt), ms(start, stop), data.constData());
    }
    return 0;
}
