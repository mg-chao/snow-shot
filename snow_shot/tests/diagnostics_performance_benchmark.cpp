#include "snow_shot/diagnostics/diagnostics.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>

#include <cstdio>
#include <stdexcept>

namespace {
using namespace snow_shot::diagnostics;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void measure(const char* scenario, const QString& event, int uniqueMessages, int calls) {
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-diag-XXXXXX"));
    DiagnosticsOptions options;
    options.directories = {root.path()};
    options.installMessageHandler = false;
    options.enableCrashCapture = false;
    options.mirrorToConsole = false;
    DiagnosticsService service;
    require(root.isValid() && service.initialize(options), "initialize diagnostics");

    // Prepare messages outside the timed region. Cycling 65 identities exceeds
    // the repeat cache by one, a worst case for a cache-only implementation.
    QStringList messages;
    for (int i = 0; i < uniqueMessages; ++i)
        messages.append(QStringLiteral("pts %1 < dts 7000 in stream 0").arg(6144 + i));
    const auto category = QStringLiteral("snow_shot.ffmpeg");
    QElapsedTimer timer;
    timer.start();
    for (int i = 0; i < calls; ++i)
        service.record(QtCriticalMsg, category, event, messages[i % uniqueMessages]);
    const auto producerNs = timer.nsecsElapsed();
    require(service.flush(std::chrono::seconds(10)), "flush diagnostics");
    const auto elapsedNs = timer.nsecsElapsed();
    service.shutdown();

    QFile file(service.status().currentFile);
    require(file.open(QIODevice::ReadOnly) && !service.status().droppedRecords,
            "all admitted records should fit");
    const auto count = file.readAll().count("\"event\":\"" + event.toUtf8() + '"');
    std::printf("%s  calls=%d  written=%lld  producer_ns_per_call=%.1f  through_flush_ms=%.2f\n",
                scenario, calls, static_cast<long long>(count),
                static_cast<double>(producerNs) / calls, static_cast<double>(elapsedNs) / 1e6);
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    try {
        measure("repeated", QStringLiteral("ffmpeg.error"), 1, 20000);
        measure("changing", QStringLiteral("ffmpeg.error"), 65, 20000);
        measure("structured", QStringLiteral("recording.failed"), 1, 1024);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
