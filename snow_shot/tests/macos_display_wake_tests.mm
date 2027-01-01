// SPDX-License-Identifier: GPL-3.0-or-later
#include "displaywakeobserver.h"
#include "snow_shot/diagnostics/macosdisplaydiagnostics.h"

#import <AppKit/AppKit.h>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

constexpr char failedRead[] = "generation=6 active_count=2 active_ids=[12, 29] primary_id=12 "
                              "display_id=29";

void checkExport(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "display log opens");
    QStringList events;
    while (!file.atEnd()) {
        const auto record = QJsonDocument::fromJson(file.readLine()).object();
        const auto event = record.value(QStringLiteral("event")).toString();
        if (event == QStringLiteral("display.wake")) {
            events.append(event);
        } else if (event == QStringLiteral("macos.display_enumeration_failed")) {
            events.append(event);
            const auto fields = record.value(QStringLiteral("fields")).toObject();
            require(record.value(QStringLiteral("level")) == QStringLiteral("WARN") &&
                        fields.value(QStringLiteral("reason")) ==
                            QStringLiteral("mode_unavailable") &&
                        record.value(QStringLiteral("message")) == QString::fromLatin1(failedRead),
                    "export preserves the native reason and the exact failed observation");
        }
    }
    require(events == QStringList{QStringLiteral("display.wake"),
                                  QStringLiteral("macos.display_enumeration_failed"),
                                  QStringLiteral("display.wake")},
            "each screen wake is logged once, in order with worker diagnostics");
}

} // namespace

int main(int argc, char* argv[]) {
    @autoreleasepool {
        QCoreApplication app(argc, argv);
        QTemporaryDir directory(QDir(QDir::tempPath()).canonicalPath() +
                                QStringLiteral("/snow-display-diag-XXXXXX"));
        require(directory.isValid(), "display log directory exists");
        snow_shot::diagnostics::DiagnosticsOptions options;
        options.directories = {directory.path()};
        options.enableCrashCapture = false;
        options.installMessageHandler = false;
        options.mirrorToConsole = false;
        auto& service = snow_shot::diagnostics::DiagnosticsService::instance();
        require(service.initialize(options), "display logger initializes");
        auto* workspace = NSWorkspace.sharedWorkspace;
        auto* center = workspace.notificationCenter;
        const auto post = [center, workspace](NSNotificationName name) {
            [center postNotificationName:name object:workspace];
        };
        int recoveries = 0;
        auto observer = snow_shot::platform::macos::observeDisplayWake([&] { ++recoveries; });

        post(NSWorkspaceWillSleepNotification);
        post(NSWorkspaceScreensDidSleepNotification);
        [center postNotificationName:NSWorkspaceScreensDidWakeNotification object:nil];
        post(NSWorkspaceDidWakeNotification);
        QCoreApplication::processEvents();
        require(recoveries == 0, "only a screen wake from the shared workspace triggers recovery");

        post(NSWorkspaceScreensDidWakeNotification);
        require(recoveries == 1, "publish the wake before a subsequent hotkey can be handled");
        std::thread worker([] {
            snow_shot::diagnostics::recordDisplayEnumerationFailure(
                "mode_unavailable", reinterpret_cast<const uint8_t*>(failedRead),
                sizeof(failedRead) - 1);
        });
        worker.join();

        // A second screen wake can happen without a system sleep or wake.
        post(NSWorkspaceScreensDidWakeNotification);
        require(recoveries == 2, "deliver each screen wake once");

        observer.reset();
        post(NSWorkspaceScreensDidWakeNotification);
        QCoreApplication::processEvents();
        require(recoveries == 2, "stop delivering screen wakes after teardown");

        const auto exported = service.exportDay(QDate::currentDate()).get();
        require(exported.success, "display diagnostics export");
        checkExport(exported.path);
        service.shutdown();
        require(
            QFile::setPermissions(exported.path, QFileDevice::ReadOwner | QFileDevice::WriteOwner),
            "release the exported log for cleanup");
    }
}
