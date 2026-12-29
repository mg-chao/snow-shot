#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "../src/presentation/ocr/screenshotocrprotocol.h"
#include "warning_counter.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QThread>
#include <QProcess>
#include <QSemaphore>
#include <QSet>
#include <QScopeGuard>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <utility>
#include <vector>
#ifdef Q_OS_WIN
#include <Windows.h>
#endif

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

constexpr int kRecognitionTimeoutMs = 30'000;

#ifdef Q_OS_MACOS
const QString kWorkerName = QStringLiteral("snow-ocr-process");
#else
const QString kWorkerName = QStringLiteral("snow-ocr-process.exe");
#endif
QString sourceRuntimeDirectory;
#ifdef Q_OS_MACOS
QString sourceWorkerPath;
#endif

ScreenshotOcrRecognitionService::Options sourceRuntimeOptions() {
    require(!sourceRuntimeDirectory.isEmpty(), "the source OCR runtime must be staged first");
    const QDir models(QDir(QCoreApplication::applicationDirPath())
                          .filePath(QStringLiteral("assets/ocr/models/ppocrv6-small-463ea9f")));
    ScreenshotOcrRecognitionService::Options options;
#ifdef Q_OS_MACOS
    options.processPath = sourceWorkerPath;
#else
    options.processPath = QDir(sourceRuntimeDirectory).filePath(kWorkerName);
#endif
    options.detectorModelPath = models.filePath(QStringLiteral("PP-OCRv6_det_small.onnx"));
    options.recognizerModelPath = models.filePath(QStringLiteral("PP-OCRv6_rec_small.onnx"));
    options.dictionaryPath = models.filePath(QStringLiteral("ppocrv6_dict.txt"));
    return options;
}

void stageSourceRuntime(const QString& directory) {
    sourceRuntimeDirectory = directory;
#ifndef Q_OS_MACOS
    const QDir destination(directory);
#endif
    QString executable = QStringLiteral(SNOW_TEST_OCR_EXECUTABLE);
    for (const QString& argument : QCoreApplication::arguments()) {
        if (argument.startsWith(QStringLiteral("--worker="))) {
            executable = QFileInfo(argument.mid(9)).absoluteFilePath();
        }
    }
#ifdef Q_OS_MACOS
    const QDir application(QCoreApplication::applicationDirPath());
    // Execute deployed code in place: copying a signed worker away from its
    // Frameworks directory would no longer test the packaged dependency closure.
    sourceWorkerPath = executable == QStringLiteral(SNOW_TEST_OCR_EXECUTABLE)
                           ? application.filePath(kWorkerName)
                           : executable;
    require(QFileInfo(sourceWorkerPath).isExecutable(), "the native OCR worker must be staged");
#else
    require(QFile::copy(executable, destination.filePath(kWorkerName)),
            "the source OCR worker must be copied from the build target into the test fixture");
#endif
}

QImage whiteImage(int edge = 64) {
    QImage image(edge, edge, QImage::Format_RGBA8888);
    image.fill(Qt::white);
    return image;
}

bool waitUntil(const std::function<bool()>& condition, int timeoutMs) {
    if (condition()) {
        return true;
    }
    QEventLoop loop;
    QTimer poll;
    QTimer timeout;
    poll.setInterval(5);
    timeout.setSingleShot(true);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&]() {
        if (condition()) {
            loop.quit();
        }
    });
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    poll.start();
    timeout.start(timeoutMs);
    loop.exec();
    return condition();
}

void processEventsFor(int durationMs) {
    QEventLoop loop;
    QTimer::singleShot(durationMs, &loop, &QEventLoop::quit);
    loop.exec();
}

void assetWarningsIdentifyFailuresWithoutDetails() {
    using namespace snow_shot::diagnostics;
    QTemporaryDir root(QDir(QDir::tempPath()).canonicalPath() +
                       QStringLiteral("/snow-ocr-diagnostics-XXXXXX"));
    DiagnosticsOptions logging;
    logging.directories = {root.path()};
    logging.clock = [] { return QDateTime(QDate(2026, 12, 26), QTime(12, 0)); };
    logging.enableCrashCapture = false;
    logging.mirrorToConsole = false;
    DiagnosticsService diagnostics;
    require(root.isValid() && diagnostics.initialize(logging), "start OCR asset diagnostics");
    ScreenshotOcrRecognitionService::Options options;
    options.offlineRoot = root.path();
    options.modelType = ScreenshotOcrModelType::Small;
    ScreenshotOcrRecognitionService service(options);
    auto* manager = service.findChild<ScreenshotOcrAssets*>();
    require(manager != nullptr, "OCR uses the asset manager");
    using Cause = ScreenshotOcrAssetFailure::Cause;
    manager->failed({Cause::BundledRuntime, {}});
    manager->failed({Cause::BundledRuntime, {}});
    manager->failed({Cause::StoreRuntime, {}});
    manager->failed({Cause::Manifest, QStringLiteral("missing descriptor")});
    require(diagnostics.flush(), "flush OCR asset warnings");
    QFile log(diagnostics.status().currentFile);
    require(log.open(QIODevice::ReadOnly), "read OCR asset warnings");
    const auto records = log.readAll();
    require(records.count("bundled_runtime_invalid") == 1 &&
                records.count("store_runtime_invalid") == 1 &&
                records.count("manifest_invalid") == 1 && records.contains("missing descriptor") &&
                records.count("model: small") == 3,
            "each distinct cause retains its identifier, model and any available detail");
}

void residentAssetRetriesReportTransitions() {
    QTemporaryDir root;
    require(root.isValid(), "an empty OCR asset directory is required");
    snow_shot::test::WarningCounter warnings(QStringLiteral("OCR asset preparation failed:"));
    ScreenshotOcrRecognitionService::Options options;
    options.offlineRoot = root.path();
    options.modelType = ScreenshotOcrModelType::Small;
    options.retryTimeUnitMilliseconds = 5;
    ScreenshotOcrRecognitionService service(options);
    auto* manager = service.findChild<ScreenshotOcrAssets*>();
    require(manager != nullptr, "resident OCR uses the asset manager");
    using Cause = ScreenshotOcrAssetFailure::Cause;
    int attempts = 0;
    std::optional<ScreenshotOcrAssetFailure> last;
    QObject::connect(manager, &ScreenshotOcrAssets::failed, &service,
                     [&](const ScreenshotOcrAssetFailure& failure) {
                         ++attempts;
                         last = failure;
                         if (attempts == 1)
                             require(!failure.retryAutomatically(),
                                     "a missing manifest requires repair");
                     });
    auto configuration = service.runtimeConfiguration();
    configuration.residentProcess = true;
    service.setRuntimeConfiguration(configuration);
    require(waitUntil([&] { return attempts == 1; }, 5000), "observe a missing descriptor");
    processEventsFor(150);
    require(attempts == 1 && warnings.count() == 1,
            "resident mode suspends idle checks of a broken installation");

    int completions = 0;
    const QImage image = whiteImage();
    const auto token = service.recognize(
        ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))}, &service,
        [&](ScreenshotOcrRecognitionResult result) {
            require(!result.error.isEmpty(), "the request receives its own asset failure");
            ++completions;
        });
    require(token != 0 && waitUntil([&] { return completions == 1; }, 5000) && attempts == 2 &&
                warnings.count() == 1,
            "a new request retries without duplicating a persistent warning");

    const auto original = *last;
    manager->failed({Cause::CacheAccess, original.detail});
    require(waitUntil([&] { return attempts >= 4; }, 5000) && warnings.count() == 3,
            "a transient cause with the same detail is reported and automatically retried");
    manager->failed({Cause::InvalidProxy, QStringLiteral("invalid proxy")});
    service.setProxyUrl(QStringLiteral("http://127.0.0.1:1"));
    require(waitUntil([&] { return attempts >= 6; }, 5000) && warnings.count() == 5,
            "a proxy change resumes resident preparation after an invalid configuration");
    ScreenshotOcrResolvedAssets ready;
    ready.modelType = configuration.modelType;
    manager->ready(ready);
    manager->failed(original);
    require(warnings.count() == 6, "asset recovery re-arms the warning");
    configuration.modelType = ScreenshotOcrModelType::Medium;
    service.setRuntimeConfiguration(configuration);
    const int previous = attempts;
    require(waitUntil([&] { return attempts > previous; }, 5000),
            "a configuration change resumes resident asset preparation");
    require(warnings.count() == 7, "the same cause for a different model is reported");
}

void explicitAssetsControlReadiness() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary OCR asset directory should be available");

    ScreenshotOcrRecognitionService::Options options;
    options.processPath = QDir(directory.path()).filePath(kWorkerName);
    options.detectorModelPath = QDir(directory.path()).filePath(QStringLiteral("det.onnx"));
    options.recognizerModelPath = QDir(directory.path()).filePath(QStringLiteral("rec.onnx"));
    options.dictionaryPath = QDir(directory.path()).filePath(QStringLiteral("dict.txt"));
    ScreenshotOcrRecognitionService service(options);
    require(!service.modelFilesReady(),
            "missing explicit OCR assets must report that components are unavailable");

    for (const QString& path : {options.processPath, options.detectorModelPath,
                                options.recognizerModelPath, options.dictionaryPath}) {
        QFile file(path);
        require(file.open(QIODevice::WriteOnly), "OCR asset fixture file should be writable");
        file.write("fixture");
    }
    require(service.modelFilesReady(), "a complete explicit OCR asset set must report ready");
}

void modelInitializationFailureIsReportedOnRequestsAndRetries() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary OCR initialization directory should be available");
    ScreenshotOcrRecognitionService::Options options;
    options.processPath = sourceRuntimeOptions().processPath;
    options.detectorModelPath = QDir(directory.path()).filePath(QStringLiteral("invalid-det.onnx"));
    options.recognizerModelPath =
        QDir(directory.path()).filePath(QStringLiteral("invalid-rec.onnx"));
    options.dictionaryPath = QDir(directory.path()).filePath(QStringLiteral("invalid-dict.txt"));
    require(QFileInfo(options.processPath).isFile(),
            "the staged OCR runtime and temporary state directory should be available");
    for (const QString& path :
         {options.detectorModelPath, options.recognizerModelPath, options.dictionaryPath}) {
        QFile file(path);
        require(file.open(QIODevice::WriteOnly),
                "invalid OCR initialization fixture should be writable");
        require(file.write(QByteArrayLiteral("invalid model fixture")) > 0,
                "invalid OCR initialization fixture write should complete");
    }

    ScreenshotOcrRecognitionService service(options);
    QObject receiver;
    const QImage image = whiteImage();
    int completions = 0;
    const auto submit = [&]() {
        const auto token = service.recognize(
            ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))}, &receiver,
            [&](ScreenshotOcrRecognitionResult result) {
                require(!result.error.isEmpty(),
                        "invalid selected model initialization should fail recognition");
                ++completions;
            });
        require(token != 0, "an initialization-failure request should be accepted");
    };

    submit();
    require(waitUntil([&]() { return completions == 1; }, 10'000) &&
                service.assetStatus().phase != ScreenshotOcrAssetPhase::Failed,
            "model initialization failure must reach its request without corrupting resource "
            "readiness");
    submit();
    require(
        waitUntil([&]() { return completions == 2; }, 10'000) &&
            service.assetStatus().phase != ScreenshotOcrAssetPhase::Failed,
        "a later OCR request should retry and report the selected model initialization failure");
}

void workerReusesRecognitionEngineAfterGroupingFailure() {
    using namespace snow_shot::diagnostics;
    QTemporaryDir directory;
    DiagnosticsOptions logging;
    logging.directories = {QFileInfo(directory.path()).canonicalFilePath()};
    logging.enableCrashCapture = false;
    logging.mirrorToConsole = false;
    auto& diagnostics = DiagnosticsService::instance();
    require(diagnostics.initialize(logging), "engine reuse diagnostics must initialize");
    {
        auto options = sourceRuntimeOptions();
        // A failed grouping operation must leave the recognition session usable.
        options.paragraphModelPath = directory.filePath(QStringLiteral("invalid-paragraph.onnx"));
        QFile invalid(options.paragraphModelPath);
        require(invalid.open(QIODevice::WriteOnly) && invalid.write("invalid") == 7,
                "create the invalid paragraph model");
        invalid.close();
        ScreenshotOcrRecognitionService service(options);
        QObject receiver;
        const QImage image = whiteImage();
        int completions = 0;
        const auto request =
            ScreenshotOcrRequest{image, QRectF(0, 0, image.width(), image.height())};
        service.recognize(request, &receiver, [&](ScreenshotOcrRecognitionResult first) {
            require(first.error.isEmpty(), "first initialized-engine request must succeed");
            ++completions;
            service.recognize(request, &receiver, [&](ScreenshotOcrRecognitionResult second) {
                require(second.error.isEmpty(), "reused-engine request must succeed");
                ++completions;
            });
        });
        const QPolygonF quad{{1, 1}, {7, 1}, {7, 3}, {1, 3}};
        const auto paragraphToken = service.groupParagraphs(
            {image, request.canvasRect, {quad, quad.translated(0, 3)}}, &receiver,
            [&](auto result) {
                require(!result.error.isEmpty(), "invalid paragraph model must fail grouping");
                ++completions;
            });
        require(paragraphToken &&
                    waitUntil([&] { return completions == 3 && service.processId() == 0; },
                              kRecognitionTimeoutMs),
                "recognition and grouping requests must finish and release the engine");
        require(diagnostics.flush(), "engine reuse diagnostics must flush");
        QFile log(diagnostics.status().currentFile);
        require(log.open(QIODevice::ReadOnly), "engine reuse log must be readable");
        int starts = 0, initializations = 0, workers = 0;
        int readyCount = 0;
        for (const auto& line : log.readAll().split('\n')) {
            const auto record = QJsonDocument::fromJson(line).object();
            const auto event = record.value(QStringLiteral("event")).toString();
            const auto fields = record.value(QStringLiteral("fields")).toObject();
            if (event == QStringLiteral("ocr.process_started"))
                ++starts;
            if (event == QStringLiteral("ocr.engine_ready")) {
                ++initializations;
                require(readyCount == 1, "process readiness must precede model loading");
                require(fields.value(QStringLiteral("operation")) == QStringLiteral("1") &&
                            fields.value(QStringLiteral("backend")) == QStringLiteral("cpu") &&
                            fields.value(QStringLiteral("outcome")) == QStringLiteral("succeeded"),
                        "the runtime must log the session operation and selected CPU backend");
            }
            if (event == QStringLiteral("ocr.process_ready"))
                ++readyCount;
            if (event == QStringLiteral("ocr.worker_finished")) {
                ++workers;
                require(fields.value(QStringLiteral("initialization_ms")).toInteger() == 0,
                        "requests must reuse the initialized engine");
            }
        }
        require(starts == 1 && initializations == 1 && workers == 2 && readyCount == 1,
                "the worker must reuse its recognition engine across independent grouping");
    }
    diagnostics.shutdown();
}

void residentRuntimeRebuildsWarmSessions() {
    using namespace snow_shot::diagnostics;
    QTemporaryDir directory;
    DiagnosticsOptions logging;
    logging.directories = {QFileInfo(directory.path()).canonicalFilePath()};
    logging.enableCrashCapture = false;
    logging.mirrorToConsole = false;
    auto& diagnostics = DiagnosticsService::instance();
    require(diagnostics.initialize(logging), "resident diagnostics must initialize");
    const auto count = [&](const QString& event, const QString& stage = QString()) {
        require(diagnostics.flush(), "resident diagnostics must flush");
        QFile log(diagnostics.status().currentFile);
        require(log.open(QIODevice::ReadOnly), "resident diagnostics must be readable");
        int found = 0;
        for (const auto& line : log.readAll().split('\n')) {
            const auto record = QJsonDocument::fromJson(line).object();
            if (record.value(QStringLiteral("event")) == event &&
                (stage.isEmpty() ||
                 record.value(QStringLiteral("fields")).toObject().value(QStringLiteral("stage")) ==
                     stage))
                ++found;
        }
        return found;
    };
    {
        ScreenshotOcrRecognitionService service(sourceRuntimeOptions());
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.residentProcess = configuration.modelHotStart = true;
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return count(QStringLiteral("ocr.engine_ready")) == 1; },
                          kRecognitionTimeoutMs),
                "real warm-up must create the selected engine");
        const auto pid = service.processId();
        require(pid != 0 && count(QStringLiteral("ocr.buffer_allocated")) == 0 &&
                    count(QStringLiteral("ocr.worker_finished")) == 0,
                "real warm-up must hold no transfer buffer and perform no inference");
        QObject receiver;
        int completed = 0;
        for (int cycle = 1; cycle <= 2; ++cycle) {
            const auto image = whiteImage();
            require(service.recognize(
                        {image, QRectF(0, 0, image.width(), image.height())}, &receiver,
                        [&](ScreenshotOcrRecognitionResult result) {
                            require(result.error.isEmpty() && result.presentation != nullptr,
                                    "warm recognition must succeed");
                            ++completed;
                        }) != 0,
                    "warm recognition must be accepted");
            require(waitUntil(
                        [&] {
                            return completed == cycle &&
                                   count(QStringLiteral("ocr.engine_ready")) == cycle + 1;
                        },
                        kRecognitionTimeoutMs),
                    "each inference cycle must end with a fresh warm request");
            require(
                count(QStringLiteral("ocr.engine_ready"), QStringLiteral("initialization")) == 1 &&
                    count(QStringLiteral("ocr.engine_ready"), QStringLiteral("request_reset")) ==
                        cycle,
                "hot reset must reuse compiled models after each real inference");
            require(service.processId() == pid &&
                        count(QStringLiteral("ocr.buffer_released")) == cycle,
                    "warm cycles must retain the process and release every transfer mapping");
        }
        configuration.modelHotStart = false;
        service.setRuntimeConfiguration(configuration);
        const auto image = whiteImage();
        service.recognize({image, QRectF(0, 0, image.width(), image.height())}, &receiver,
                          [&](ScreenshotOcrRecognitionResult result) {
                              require(result.error.isEmpty(), "resident-only request must succeed");
                              ++completed;
                          });
        require(waitUntil([&] { return completed == 3; }, kRecognitionTimeoutMs),
                "resident-only request must complete after hot start is disabled");
        require(count(QStringLiteral("ocr.engine_ready"), QStringLiteral("initialization")) == 2 &&
                    count(QStringLiteral("ocr.engine_ready"), QStringLiteral("request_reset")) == 2,
                "disabling hot start must discard retained models before the next preparation");
        configuration.residentProcess = false;
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return service.processId() == 0; }, 5000),
                "resident shutdown must finish");
    }
    diagnostics.shutdown();
}

// Cleanup may remove and recreate the staging directory. Observe the actual
// download phase even when the loopback proxy rejects the request immediately.
struct ModelDownloadObserver final : QObject {
    explicit ModelDownloadObserver(const ScreenshotOcrRecognitionService& service) {
        for (auto* assets : service.findChildren<ScreenshotOcrAssets*>()) {
            connect(assets, &ScreenshotOcrAssets::statusChanged, this,
                    [this](const ScreenshotOcrAssetStatus& status) {
                        if (status.phase == ScreenshotOcrAssetPhase::Downloading &&
                            status.component == u"models")
                            started = true;
                    });
        }
    }

    bool started = false;
};

void diskBackedEngineCompletesThroughTheQtWorker(bool managedRuntime = false) {
    QTemporaryDir cache;
    require(cache.isValid(), "an isolated OCR cache is required");
    auto options =
        managedRuntime ? ScreenshotOcrRecognitionService::Options{} : sourceRuntimeOptions();
    QString expectedProcess = options.processPath;
    if (managedRuntime) {
        const QDir applicationDir(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
        expectedProcess = applicationDir.filePath(kWorkerName);
#else
        QFile manifest(applicationDir.filePath(QStringLiteral("assets/ocr/asset-manifest.json")));
        require(manifest.open(QIODevice::ReadOnly), "the managed OCR manifest must be staged");
        const auto runtime = QJsonDocument::fromJson(manifest.readAll())
                                 .object()
                                 .value(QStringLiteral("runtime"))
                                 .toObject();
        expectedProcess = applicationDir.filePath(
            QStringLiteral("assets/ocr/runtimes/%1/%2/snow-ocr-process-%1-%2.exe")
                .arg(runtime.value(QStringLiteral("version")).toString(),
                     runtime.value(QStringLiteral("platform")).toString()));
#endif
        // Exercise the same trusted offline selection as the app, without a
        // pre-existing user cache or a successful network fallback.
        options.cacheRoot = cache.path();
        options.proxyUrl = QStringLiteral("http://127.0.0.1:1");
        require(QFileInfo::exists(expectedProcess), "the managed OCR runtime must be staged");
    }
    ScreenshotOcrRecognitionService service(options);
    require(service.liveWorkerCount() == 0,
            "OCR service construction must not create worker threads eagerly");
    QEventLoop loop;
    ScreenshotOcrRecognitionResult output;
    bool completed = false;
    bool timedOut = false;
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        loop.quit();
    });

    const QImage image = whiteImage();
    const ScreenshotOcrRecognitionPort::RequestToken token =
        service.recognize(ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))},
                          &loop, [&](ScreenshotOcrRecognitionResult result) {
                              require(service.processId() != 0 &&
                                          QFileInfo(service.processPath()).canonicalFilePath() ==
                                              QFileInfo(expectedProcess).canonicalFilePath(),
                                      "OCR integration must execute the selected runtime");
                              output = std::move(result);
                              completed = true;
                              loop.quit();
                          });

    require(token != 0, "a valid OCR image should schedule recognition");
    timeout.start(kRecognitionTimeoutMs);
    loop.exec();

    require(!timedOut && completed, "OCR recognition should complete within the test timeout");
    if (!output.error.isEmpty()) {
        std::cerr << "OCR error: " << output.error.toStdString() << '\n';
    }
    require(output.error.isEmpty(), "the disk-backed OCR engine should not report an error");
    require(output.presentation != nullptr, "OCR recognition should return a presentation");
    if (managedRuntime) {
        require(service.assetStatus().phase == ScreenshotOcrAssetPhase::ReadyOffline,
                "managed OCR must use the verified offline payload without downloading");
        auto synchronized = service.runtimeConfiguration();
        synchronized.modelType = ScreenshotOcrModelType::Medium;
        synchronized.residentProcess = true;
        service.setRuntimeConfiguration(synchronized, true);
        ModelDownloadObserver deferredDownload(service);
        require(waitUntil([&] { return !service.storageBusy(); }, 5000) &&
                    service.modelFilesReady() && !deferredDownload.started,
                "a synchronized unavailable model keeps the ready model without downloading");
        QObject fallbackReceiver;
        bool fallbackCompleted = false;
        ScreenshotOcrRequest prefetch{image, QRectF(QPointF(), QSizeF(image.size()))};
        prefetch.priority = ScreenshotOcrRequestPriority::Prefetch;
        const auto fallback = service.recognize(
            std::move(prefetch), &fallbackReceiver,
            [&](const ScreenshotOcrRecognitionResult& result) {
                require(result.error.isEmpty() && result.presentation != nullptr,
                        "the available model handles OCR while the preferred model is unavailable");
                fallbackCompleted = true;
            });
        require(fallback != 0 &&
                    service.reprioritize(fallback, ScreenshotOcrRequestPriority::Interactive) &&
                    waitUntil([&] { return deferredDownload.started; }, 5000),
                "promoting a prefetch starts preparation of the deferred model");
        require(waitUntil([&] { return fallbackCompleted; }, kRecognitionTimeoutMs),
                "deferred model preparation preserves active recognition");

        QTemporaryDir restartedCache;
        require(restartedCache.isValid(), "restart with isolated OCR component storage");
        options.cacheRoot = restartedCache.path();
        options.modelType = ScreenshotOcrModelType::Medium;
        options.tryCachedFallbackAtStartup = true;
        ScreenshotOcrRecognitionService restarted(options);
        restarted.setRuntimeConfiguration(synchronized, true);
        ModelDownloadObserver explicitDownload(restarted);
        require(waitUntil([&] { return restarted.modelFilesReady(); }, 5000) &&
                    restarted.runtimeConfiguration().modelType == ScreenshotOcrModelType::Medium &&
                    restarted.assetStatus().phase == ScreenshotOcrAssetPhase::ReadyOffline &&
                    !explicitDownload.started,
                "resident startup restores a cached fallback without replacing the preference");
        synchronized.modelHotStart = true;
        restarted.setRuntimeConfiguration(synchronized, false);
        require(waitUntil([&] { return explicitDownload.started; }, 5000),
                "explicitly choosing the uncached model starts its download while OCR is idle");
    }
}

std::shared_ptr<ScreenshotOcrPresentation> filterPresentation(const QRect& selection) {
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = selection;
    ScreenshotOcrLine line;
    line.text = QStringLiteral("OCR");
    line.quad = QPolygonF({QPointF(selection.left() + 8.0, selection.top() + 8.0),
                           QPointF(selection.right() - 8.0, selection.top() + 8.0),
                           QPointF(selection.right() - 8.0, selection.bottom() - 8.0),
                           QPointF(selection.left() + 8.0, selection.bottom() - 8.0)});
    presentation->lines.push_back(std::move(line));
    presentation->prepareForRendering();
    return presentation;
}

void renderOnlyWorkRunsOnTheOcrWorkerWithoutAnEngine(qreal scale = 1, bool fill = false) {
    QSemaphore entered;
    QSemaphore resume;
    std::atomic_bool ranOffGui = false;
    const auto gui = QThread::currentThread();
    ScreenshotOcrRecognitionService::Options options;
    options.beforeLocalRender = [&] {
        ranOffGui.store(QThread::currentThread() != gui);
        entered.release();
        resume.acquire();
    };
    ScreenshotOcrRecognitionService service(options);
    QObject receiver;
    QImage image(96, 64, QImage::Format_RGBA8888);
    image.fill(QColor(20, 80, 220));
    const QRectF canvasRect(QPointF(-32, 17), QSizeF(image.size()) / scale);
    ScreenshotOcrRequest request;
    request.image = image;
    request.canvasRect = canvasRect;
    request.presentation = filterPresentation(canvasRect.toAlignedRect());
    request.backgroundColor = QColor(30, 40, 50);
    const auto display = request.presentation;
    if (fill) {
        QImage source(image.size(), QImage::Format_RGBA8888);
        source.fill(QColor(170, 30, 40));
        request.colorSource = ScreenshotOcrColorSource{
            source, canvasRect, std::make_shared<ScreenshotOcrPresentation>(*display)};
        request.prepareVisualColors = true;
        request.rendering = ScreenshotOcrRendering::TextAndBackground;
        request.backgroundFill = true;
    }

    ScreenshotOcrRecognitionResult output;
    bool completed = false;
    const auto token =
        service.render(std::move(request), &receiver, [&](ScreenshotOcrRecognitionResult result) {
            output = std::move(result);
            completed = true;
        });
    require(token != 0, "a valid render-only OCR request should be accepted");
    const bool workerStarted = entered.tryAcquire(1, kRecognitionTimeoutMs);
    resume.release();
    require(workerStarted && ranOffGui.load() && !completed,
            "the worker renders independently of its GUI completion");
    require(waitUntil([&]() { return completed; }, kRecognitionTimeoutMs),
            "render-only OCR work should complete on the worker");
    require(output.error.isEmpty() && static_cast<bool>(output.presentation) == fill &&
                !output.filteredImage.isNull(),
            "render-only work returns colors when requested alongside the filtered image");
    if (fill)
        require(output.presentation->lines[0].backgroundFillColor == QColor(170, 30, 40) &&
                    output.filteredImage.pixelColor(output.filteredImage.rect().center()) ==
                        QColor(170, 30, 40),
                "a transformed render uses fill colors sampled from the original source");
    require(output.filteredImageCanvasRect.isValid() && !output.filteredImageCanvasRect.isEmpty() &&
                canvasRect.contains(output.filteredImageCanvasRect),
            "render-only OCR work should report the canvas rect covered by its filtered crop");
    const qreal renderScale = image.width() / canvasRect.width();
    require(std::abs(output.filteredImage.width() -
                     output.filteredImageCanvasRect.width() * renderScale) <= 1.0 &&
                std::abs(output.filteredImage.height() -
                         output.filteredImageCanvasRect.height() * renderScale) <= 1.0,
            "the filtered image should be sized to match its canvas rect at source resolution");
    require(waitUntil([&]() { return service.liveWorkerCount() == 0; }, 1'000),
            "the render-only OCR worker should retire after its queue drains");
}

void transformedBlurUsesDisplayPixelsAndPublishesSourceGeometry() {
    ScreenshotOcrRecognitionService service;
    QObject receiver;
    ScreenshotOcrRequest request;
    request.image = QImage(160, 80, QImage::Format_RGB32);
    request.image.fill(Qt::white);
    request.canvasRect = QRectF(200, 100, 160, 80);
    request.presentation = filterPresentation(request.canvasRect.toRect());
    request.backgroundColor = Qt::white;
    request.prepareVisualColors = true;
    request.rendering = ScreenshotOcrRendering::TextAndBackground;
    QImage original(80, 160, QImage::Format_RGB32);
    original.fill(Qt::black);
    const auto source = filterPresentation(original.rect());
    request.colorSource = ScreenshotOcrColorSource{original, original.rect(), source};
    const auto sourceQuad = source->lines.at(0).quad;
    bool completed = false;
    const auto token = service.render(std::move(request), &receiver, [&](auto result) {
        require(result.presentation && result.presentation->lines.at(0).quad == sourceQuad &&
                    result.presentation->lines.at(0).blurredBackground.contrastingTextColor(
                        Qt::white) == Qt::black,
                "blur contrast must sample the transformed display and return source coordinates");
        completed = true;
    });
    require(token && waitUntil([&] { return completed; }, kRecognitionTimeoutMs),
            "transformed blur preparation must complete");
}

void destructionStaysBoundedWhileRendersAreInFlight() {
    ScreenshotOcrRecognitionService::Options options;
    options.shutdownTimeoutMilliseconds = 150;
    QImage image(2560, 1440, QImage::Format_RGBA8888);
    image.fill(QColor(20, 80, 220));
    QObject receiver;
    QElapsedTimer timer;
    {
        ScreenshotOcrRecognitionService service(options);
        for (int index = 0; index < 16; ++index) {
            ScreenshotOcrRequest request;
            request.image = image;
            request.canvasRect = QRectF(QPointF(), QSizeF(image.size()));
            request.presentation = filterPresentation(request.canvasRect.toAlignedRect());
            request.backgroundColor = QColor(30, 40, 50);
            service.render(std::move(request), &receiver, [](ScreenshotOcrRecognitionResult) {});
        }
        timer.start();
    }
    require(timer.elapsed() < 5000, "OCR service destruction stalled on in-flight local renders");
}

void recognitionRenderIntentCanChangeWhileQueued() {
    auto options = sourceRuntimeOptions();
    ScreenshotOcrRecognitionService service(options);
    QObject receiver;
    const QImage blocker = whiteImage(768);
    bool blockerCompleted = false;
    const auto blockerToken =
        service.recognize(ScreenshotOcrRequest{blocker, QRectF(QPointF(), QSizeF(blocker.size()))},
                          &receiver, [&](ScreenshotOcrRecognitionResult result) {
                              require(result.error.isEmpty() && result.presentation != nullptr,
                                      "the render-intent blocker recognition should succeed");
                              blockerCompleted = true;
                          });
    require(blockerToken != 0, "the render-intent blocker should be accepted");

    QImage promotedImage(96, 64, QImage::Format_RGBA8888);
    promotedImage.fill(QColor(20, 80, 220));
    ScreenshotOcrRequest promotedRequest;
    promotedRequest.image = promotedImage;
    promotedRequest.canvasRect = QRectF(QPointF(), QSizeF(promotedImage.size()));
    promotedRequest.priority = ScreenshotOcrRequestPriority::Prefetch;
    bool promotedCompleted = false;
    ScreenshotOcrRecognitionResult promotedOutput;
    const auto promotedToken = service.recognize(std::move(promotedRequest), &receiver,
                                                 [&](ScreenshotOcrRecognitionResult result) {
                                                     promotedOutput = std::move(result);
                                                     promotedCompleted = true;
                                                 });
    require(promotedToken != 0 &&
                service.setRendering(promotedToken, ScreenshotOcrRendering::TextAndBackground,
                                     QColor(Qt::white)),
            "a queued prefetch should accept interactive render promotion");
    require(
        waitUntil([&]() { return blockerCompleted && promotedCompleted; }, kRecognitionTimeoutMs),
        "promoted recognition should finish within the timeout");
    require(promotedOutput.error.isEmpty() && promotedOutput.presentation != nullptr &&
                !promotedOutput.filteredImage.isNull(),
            "a promoted prefetch should render its transient effect in the recognition worker");

    ScreenshotOcrRequest suppressedRequest;
    suppressedRequest.image = promotedImage;
    suppressedRequest.canvasRect = QRectF(QPointF(), QSizeF(promotedImage.size()));
    suppressedRequest.rendering = ScreenshotOcrRendering::TextAndBackground;
    bool suppressedCompleted = false;
    ScreenshotOcrRecognitionResult suppressedOutput;
    const auto suppressedToken = service.recognize(std::move(suppressedRequest), &receiver,
                                                   [&](ScreenshotOcrRecognitionResult result) {
                                                       suppressedOutput = std::move(result);
                                                       suppressedCompleted = true;
                                                   });
    require(suppressedToken != 0 &&
                service.setRendering(suppressedToken, ScreenshotOcrRendering::None),
            "an abandoned recognition should accept render suppression");
    require(waitUntil([&]() { return suppressedCompleted; }, kRecognitionTimeoutMs),
            "render-suppressed recognition should still complete and remain cacheable");
    require(suppressedOutput.error.isEmpty() && suppressedOutput.presentation != nullptr &&
                suppressedOutput.filteredImage.isNull(),
            "render suppression should preserve OCR output without retaining filtered pixels");
}

void concurrentRequestsCompleteExactlyOnce() {
    constexpr int kRequestCount = 3;
    ScreenshotOcrRecognitionService service(sourceRuntimeOptions());
    QObject receiver;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    bool timedOut = false;
    int completions = 0;
    std::vector<int> completionOrder;
    std::vector<ScreenshotOcrRecognitionResult> outputs;
    completionOrder.reserve(kRequestCount);
    outputs.reserve(kRequestCount);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        loop.quit();
    });

    for (int index = 0; index < kRequestCount; ++index) {
        const QImage image = whiteImage();
        const auto token = service.recognize(
            ScreenshotOcrRequest{image, QRectF(QPointF(index, index), QSizeF(image.size()))},
            &receiver, [&, index](ScreenshotOcrRecognitionResult result) {
                ++completions;
                completionOrder.push_back(index);
                outputs.push_back(std::move(result));
                if (completions == kRequestCount) {
                    loop.quit();
                }
            });
        require(token != 0, "every concurrent OCR request should be accepted");
    }

    timeout.start(kRecognitionTimeoutMs);
    loop.exec();
    require(!timedOut, "concurrent OCR requests should finish within the test timeout");
    require(completions == kRequestCount, "every concurrent OCR request should complete once");
    std::sort(completionOrder.begin(), completionOrder.end());
    require(completionOrder == std::vector<int>({0, 1, 2}),
            "every OCR request should complete exactly once");
    for (const auto& output : outputs) {
        require(output.error.isEmpty(), "concurrent OCR should not report an error");
        require(output.presentation != nullptr,
                "every concurrent OCR request should return a presentation");
    }

    require(waitUntil([&]() { return service.liveWorkerCount() == 0; }, 1'000),
            "OCR workers should exit once a concurrent burst is drained");

    outputs.clear();
}

void recognitionRequestsKeepSubmissionOrder() {
    auto options = sourceRuntimeOptions();
    ScreenshotOcrRecognitionService service(options);
    QObject receiver;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    bool timedOut = false;
    std::vector<int> completionOrder;
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        loop.quit();
    });

    const auto submit = [&](int id, int imageEdge, ScreenshotOcrRequestPriority priority) {
        const QImage image = whiteImage(imageEdge);
        const auto token = service.recognize(
            ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size())), priority},
            &receiver, [&, id](ScreenshotOcrRecognitionResult result) {
                require(result.error.isEmpty() && result.presentation != nullptr,
                        "priority test OCR requests should succeed");
                completionOrder.push_back(id);
                if (completionOrder.size() == 3) {
                    loop.quit();
                }
            });
        require(token != 0, "priority test OCR requests should be accepted");
    };

    // Cold ONNX startup can exceed the scheduler's prefetch-aging threshold.
    // Queue the priority comparison while a warmed child is still alive.
    const QImage warmup = whiteImage(512);
    service.recognize(ScreenshotOcrRequest{warmup, QRectF(QPointF(), QSizeF(warmup.size()))},
                      &receiver, [&](ScreenshotOcrRecognitionResult result) {
                          require(result.error.isEmpty(), "priority-test engine warms up");
                          submit(0, 512, ScreenshotOcrRequestPriority::Interactive);
                          submit(1, 64, ScreenshotOcrRequestPriority::Prefetch);
                          submit(2, 64, ScreenshotOcrRequestPriority::Interactive);
                      });

    timeout.start(kRecognitionTimeoutMs);
    loop.exec();
    require(!timedOut, "priority test OCR requests should finish within the timeout");
    require(completionOrder == std::vector<int>({0, 1, 2}),
            "recognitions must remain FIFO across interactive and prefetch requests");
}

void workerRecyclesImmediatelyAndCanBeRecreated() {
    ScreenshotOcrRecognitionService service(sourceRuntimeOptions());
    require(service.liveWorkerCount() == 0,
            "OCR service construction must not create worker threads eagerly");
    QObject receiver;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    bool timedOut = false;
    ScreenshotOcrRecognitionResult output;
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        loop.quit();
    });
    const QImage image = whiteImage();
    const auto token =
        service.recognize(ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))},
                          &receiver, [&](ScreenshotOcrRecognitionResult result) {
                              output = std::move(result);
                              loop.quit();
                          });
    require(token != 0, "the immediate-retirement OCR request should be accepted");
    timeout.start(kRecognitionTimeoutMs);
    loop.exec();
    require(!timedOut && output.presentation != nullptr && output.error.isEmpty(),
            "the OCR request should complete successfully");
    require(waitUntil([&]() { return service.liveWorkerCount() == 0; }, 1'000),
            "an OCR worker thread should exit as soon as its queue is empty");
    output.presentation.reset();

    bool recreated = false;
    const auto secondToken =
        service.recognize(ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))},
                          &receiver, [&](ScreenshotOcrRecognitionResult result) {
                              recreated = result.presentation != nullptr && result.error.isEmpty();
                          });
    require(secondToken != 0, "a request after immediate recycling should be accepted");
    require(waitUntil([&]() { return recreated; }, kRecognitionTimeoutMs),
            "a request after immediate recycling should recreate the OCR engine");
    require(waitUntil([&]() { return service.liveWorkerCount() == 0; }, 1'000),
            "the recreated OCR worker should exit after completing the request");
}

void modelChangeUsesTheSameProcessForPendingWork() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary OCR model-change directory should be available");
    const QDir assetRoot(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("assets/ocr")));
    auto options = sourceRuntimeOptions();
    options.processPath = sourceRuntimeOptions().processPath;
    options.detectorModelPath =
        assetRoot.filePath(QStringLiteral("models/ppocrv6-small-463ea9f/PP-OCRv6_det_small.onnx"));
    options.recognizerModelPath =
        assetRoot.filePath(QStringLiteral("models/ppocrv6-small-463ea9f/PP-OCRv6_rec_small.onnx"));
    options.dictionaryPath =
        assetRoot.filePath(QStringLiteral("models/ppocrv6-small-463ea9f/ppocrv6_dict.txt"));
    require(QFileInfo(options.processPath).isFile() &&
                QFileInfo(options.detectorModelPath).isFile() &&
                QFileInfo(options.recognizerModelPath).isFile() &&
                QFileInfo(options.dictionaryPath).isFile(),
            "the packaged explicit OCR assets should be available for model-change testing");

    ScreenshotOcrRecognitionService service(options);
    QObject receiver;
    std::vector<int> completionOrder;
    qint64 originalProcessId = 0;
    qint64 replacementProcessId = 0;
    bool workScheduled = false;
    const QImage warmup = whiteImage(768);
    const auto warmupToken = service.recognize(
        ScreenshotOcrRequest{warmup, QRectF(QPointF(), QSizeF(warmup.size()))}, &receiver,
        [&](ScreenshotOcrRecognitionResult result) {
            require(result.error.isEmpty() && result.presentation != nullptr,
                    "the model-change OCR child should warm successfully");
            require(service.processId() != 0, "the warmed OCR child should still be running");
            originalProcessId = service.processId();

            const QImage submitted = whiteImage(768);
            const auto submittedToken = service.recognize(
                ScreenshotOcrRequest{submitted, QRectF(QPointF(), QSizeF(submitted.size()))},
                &receiver, [&](ScreenshotOcrRecognitionResult submittedResult) {
                    require(submittedResult.error.isEmpty() &&
                                submittedResult.presentation != nullptr,
                            "work submitted before a model change should finish successfully");
                    completionOrder.push_back(1);
                });
            require(submittedToken != 0, "pre-change OCR work should be submitted");

            service.setModelType(ScreenshotOcrModelType::Medium);
            const QImage pending = whiteImage();
            const auto pendingToken = service.recognize(
                ScreenshotOcrRequest{pending, QRectF(QPointF(), QSizeF(pending.size()))}, &receiver,
                [&](ScreenshotOcrRecognitionResult pendingResult) {
                    require(pendingResult.error.isEmpty() && pendingResult.presentation != nullptr,
                            "work queued after a model change should finish successfully");
                    require(service.processId() != 0,
                            "pending OCR work should run in the existing child");
                    replacementProcessId = service.processId();
                    completionOrder.push_back(2);
                });
            require(pendingToken != 0, "post-change OCR work should remain queued");
            workScheduled = true;
        });
    require(warmupToken != 0, "the model-change warmup should be accepted");
    require(waitUntil([&]() { return workScheduled && completionOrder.size() == 2; },
                      kRecognitionTimeoutMs),
            "submitted and pending OCR work should complete across the model change");
    require(completionOrder == std::vector<int>({1, 2}) && originalProcessId > 0 &&
                replacementProcessId > 0 && replacementProcessId == originalProcessId,
            "a model change must preserve FIFO and the existing process");
}

void queuedCancellationSkipsExecution() {
    ScreenshotOcrRecognitionService service(sourceRuntimeOptions());
    QObject receiver;
    QEventLoop loop;
    QTimer timeout;
    timeout.setSingleShot(true);
    int completions = 0;
    QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
    std::vector<ScreenshotOcrRecognitionPort::RequestToken> tokens;
    for (int index = 0; index < 3; ++index) {
        const QImage image = whiteImage(256);
        tokens.push_back(
            service.recognize(ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))},
                              &receiver, [&](ScreenshotOcrRecognitionResult) {
                                  ++completions;
                                  if (completions == 2) {
                                      loop.quit();
                                  }
                              }));
        require(tokens.back() != 0, "queued cancellation requests should be accepted");
    }
    service.cancel(tokens.back());
    timeout.start(kRecognitionTimeoutMs);
    loop.exec();
    require(completions == 2, "cancelling the queued third request must suppress delivery");
}

void cancellationSuppressesCompletion() {
    ScreenshotOcrRecognitionService service(sourceRuntimeOptions());
    QObject receiver;
    bool completed = false;
    const QImage image = whiteImage();
    const auto token =
        service.recognize(ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))},
                          &receiver, [&](ScreenshotOcrRecognitionResult) { completed = true; });
    require(token != 0, "the cancellable OCR request should be accepted");
    service.cancel(token);
    processEventsFor(250);
    require(!completed, "an immediately cancelled OCR request must not invoke its completion");
    require(waitUntil([&]() { return service.liveWorkerCount() == 0; }, 1'000),
            "canceling the only OCR request must retire the child process");
}

void receiverDestructionSuppressesCompletion() {
    ScreenshotOcrRecognitionService service(sourceRuntimeOptions());
    auto receiver = std::make_unique<QObject>();
    bool completed = false;
    const QImage image = whiteImage();
    const auto token = service.recognize(
        ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))}, receiver.get(),
        [&](ScreenshotOcrRecognitionResult) { completed = true; });
    require(token != 0, "the receiver-guarded OCR request should be accepted");
    receiver.reset();
    processEventsFor(250);
    require(!completed, "destroying the receiver must suppress OCR completion");
}

void serviceDestructionJoinsWorkersAndSuppressesLateDelivery() {
    QObject receiver;
    int completions = 0;
    auto service = std::make_unique<ScreenshotOcrRecognitionService>(sourceRuntimeOptions());
    for (int index = 0; index < 3; ++index) {
        const QImage image = whiteImage(256);
        const auto token =
            service->recognize(ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))},
                               &receiver, [&](ScreenshotOcrRecognitionResult) { ++completions; });
        require(token != 0, "requests queued before service shutdown should be accepted");
    }

    require(waitUntil([&]() { return service->liveWorkerCount() > 0; }, kRecognitionTimeoutMs),
            "at least one OCR worker should initialize before shutdown");
    const int completionsBeforeDestruction = completions;
    service.reset();
    processEventsFor(250);
    require(completions == completionsBeforeDestruction,
            "destroyed OCR services must not deliver queued completions");
}

// Opt-in real-model coverage. Model payloads are supplied explicitly so the
// deterministic asset tests never need network access or large model fixtures.
void actualOcrCrashAfterInference() {
#ifdef Q_OS_WIN
    using namespace snow_shot::diagnostics;
    QTemporaryDir directory;
    auto& diagnostics = DiagnosticsService::instance();
    DiagnosticsOptions diagnosticsOptions;
    diagnosticsOptions.directories = {directory.path()};
    diagnosticsOptions.handlerPath = QStringLiteral(SNOW_TEST_CRASHPAD_HANDLER);
    diagnosticsOptions.mirrorToConsole = false;
    require(diagnostics.initialize(diagnosticsOptions) &&
                diagnostics.status().crashCaptureAvailable,
            "actual OCR crash collector starts");
    ScreenshotOcrRecognitionService service(sourceRuntimeOptions());
    QObject receiver;
    bool crashed = false;
    const auto image = whiteImage();
    service.recognize(
        ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))}, &receiver,
        [&](ScreenshotOcrRecognitionResult result) {
            require(result.error.isEmpty(), "actual OCR inference succeeds before crash");
            require(service.processId() != 0, "the test owns a running OCR child");
            HANDLE process =
                OpenProcess(PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION |
                                PROCESS_QUERY_INFORMATION | PROCESS_VM_WRITE | PROCESS_VM_READ,
                            FALSE, static_cast<DWORD>(service.processId()));
            require(process != nullptr, "open the test-owned OCR child");
            void* inaccessible =
                VirtualAllocEx(process, nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_NOACCESS);
            require(inaccessible != nullptr, "reserve inaccessible crash fixture page");
            HANDLE thread = CreateRemoteThread(
                process, nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(inaccessible),
                nullptr, 0, nullptr);
            require(thread != nullptr && WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0,
                    "isolated OCR native crash terminates");
            CloseHandle(thread);
            CloseHandle(process);
            crashed = true;
        });
    require(waitUntil([&] { return crashed; }, kRecognitionTimeoutMs),
            "actual OCR crash completes");
    require(waitUntil([&] { return service.processId() == 0; }, 5000),
            "parent observes the abnormal OCR exit");
    auto collector = makeCrashCollector();
    QString error;
    require(collector->initialize(QDir(directory.path()).filePath(QStringLiteral("crashes")), {},
                                  {}, &error),
            "open actual OCR crash database");
    require(waitUntil([&] { return !collector->reports().isEmpty(); }, 5000),
            "actual OCR dump arrives");
    const auto reports = collector->reports();
    require(reports.size() == 1 && reports.front().context.value(QStringLiteral(
                                       "exception_code")) == QStringLiteral("0xc0000005"),
            "actual OCR dump has native exception context");
    QFile dump(reports.front().path);
    require(dump.open(QIODevice::ReadOnly), "actual OCR dump is readable");
    const auto bytes = dump.readAll();
    dump.close();
    require(bytes.contains(diagnostics.status().sessionId.toUtf8()) &&
                bytes.contains("ocr.operation_started") &&
                bytes.contains(snow_shot::ocr::protocol::kRuntimeVersion),
            "actual OCR dump retains parent session, operation and runtime version");
    require(diagnostics.flush(), "actual OCR final diagnostics flush");
    diagnostics.shutdown();
#endif
}
} // namespace

int runOcrLifecycleChild();
void ocrProcessLifecycleTests();
void ocrGpuRecoveryTests();

void storageRelocationPreservesServiceIdentity() {
    QTemporaryDir root;
    ScreenshotOcrRecognitionService::Options options;
    options.offlineRoot = root.filePath(QStringLiteral("offline"));
    options.cacheRoot = root.filePath(QStringLiteral("old"));
    ScreenshotOcrRecognitionService service(options);
    require(!service.storageBusy(), "idle OCR can suspend");
    service.suspendStorage();
    auto drain = std::async(std::launch::async, [&] { service.drainStorage(); });
    drain.get();
    QCoreApplication::processEvents();
    require(service.liveWorkerCount() == 0 && service.processId() == 0,
            "old process fully drained without replacing service");
    service.resumeStorage(root.filePath(QStringLiteral("new")));
    QCoreApplication::processEvents();
    require(!service.storageBusy(), "new OCR service is ready for requests");
}

void storageRelocationAppliesLatestConfiguration() {
    QTemporaryDir fixture;
    require(fixture.isValid(), "paused OCR configuration fixture is isolated");
    const auto marker = fixture.filePath(QStringLiteral("submitted"));
    qputenv("SNOW_TEST_OCR_LIFECYCLE_CHILD", "1");
    qputenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE", "1");
    qputenv("SNOW_TEST_OCR_LIFECYCLE_MARKER", marker.toUtf8());
    const auto clearEnvironment = qScopeGuard([] {
        qunsetenv("SNOW_TEST_OCR_LIFECYCLE_CHILD");
        qunsetenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE");
        qunsetenv("SNOW_TEST_OCR_LIFECYCLE_MARKER");
    });
    const auto events = [&] {
        QFile file(marker + QStringLiteral(".events"));
        return file.open(QIODevice::ReadOnly) ? file.readAll().split('\n') : QList<QByteArray>();
    };
    const auto preparations = [&] {
        QList<QByteArray> result;
        for (const auto& event : events()) {
            if (event.startsWith("prepare "))
                result.append(event);
        }
        return result;
    };
    ScreenshotOcrRecognitionService::Options options;
    options.cacheRoot = fixture.filePath(QStringLiteral("old"));
    options.processPath = QCoreApplication::applicationFilePath();
    options.detectorModelPath = options.processPath;
    options.recognizerModelPath = options.processPath;
    options.dictionaryPath = options.processPath;
    options.modelType = ScreenshotOcrModelType::ExtraSmall;
    options.textDetectionProcessing = ScreenshotOcrTextDetectionProcessing::SpeedFirst;
    options.hardwareAcceleration = true;
    ScreenshotOcrRecognitionService service(options);
    require(service.runtimeConfiguration().modelType == options.modelType &&
                service.runtimeConfiguration().textDetectionProcessing ==
                    options.textDetectionProcessing &&
                service.runtimeConfiguration().hardwareAcceleration,
            "initial options establish the desired runtime configuration");
    service.suspendStorage();
    auto drain = std::async(std::launch::async, [&] { service.drainStorage(); });
    drain.get();
    ScreenshotOcrRuntimeConfiguration configuration;
    configuration.residentProcess = true;
    configuration.modelHotStart = true;
    service.setRuntimeConfiguration(configuration);
    service.setModelType(ScreenshotOcrModelType::Medium);
    service.setTextDetectionProcessing(ScreenshotOcrTextDetectionProcessing::SpeedFirst);
    service.setHardwareAcceleration(true);
    configuration.modelType = ScreenshotOcrModelType::Medium;
    configuration.textDetectionProcessing = ScreenshotOcrTextDetectionProcessing::SpeedFirst;
    configuration.hardwareAcceleration = true;
    require(service.runtimeConfiguration() == configuration,
            "all individual setters compose with whole configuration changes while paused");
    QObject receiver;
    const auto image = whiteImage(8);
    require(service.recognize({image, QRectF(0, 0, 8, 8)}, &receiver,
                              [](ScreenshotOcrRecognitionResult) {
                                  require(false, "paused OCR must not deliver new recognition");
                              }) == 0,
            "configuration does not reopen paused OCR request admission");
    QCoreApplication::processEvents();
    require(events().isEmpty() && service.processId() == 0,
            "configuration while paused cannot create a process or warm session");
    service.resumeStorage(fixture.filePath(QStringLiteral("new")));
    require(waitUntil([&] { return !preparations().isEmpty(); }, 5000) &&
                preparations().back().startsWith("prepare 000101") && service.processId() != 0,
            "resumed resident hot start uses the current processing and acceleration flags");
    require(service.runtimeConfiguration() == configuration,
            "resumed resources retain the selected model and latest runtime policy");

    service.suspendStorage();
    auto secondDrain = std::async(std::launch::async, [&] { service.drainStorage(); });
    secondDrain.get();
    configuration = {};
    configuration.modelType = ScreenshotOcrModelType::ExtraSmall;
    service.setRuntimeConfiguration(configuration);
    const auto previousEvents = events();
    // A failed relocation resumes against the original root; policy still comes from now.
    service.resumeStorage(options.cacheRoot);
    QCoreApplication::processEvents();
    require(service.processId() == 0 && events() == previousEvents,
            "disabling residency while paused prevents obsolete background startup on rollback");
    int completions = 0;
    require(service.recognize({image, QRectF(0, 0, 8, 8)}, &receiver,
                              [&](ScreenshotOcrRecognitionResult result) {
                                  require(result.error.isEmpty(), "resumed OCR request succeeds");
                                  ++completions;
                              }) != 0 &&
                waitUntil([&] { return completions == 1 && service.processId() == 0; }, 5000) &&
                preparations().back().startsWith("prepare 000000"),
            "whole configuration update reaches next worker and releases nonresident process");
}

void paragraphOperationDoesNotRequireRecognitionModels() {
    QTemporaryDir fixture;
    require(fixture.isValid(), "paragraph fixture directory");
    {
        ScreenshotOcrRecognitionService::Options options;
        options.offlineRoot = fixture.path();
        options.cacheRoot = fixture.path();
        ScreenshotOcrRecognitionService service(options);
        QObject receiver;
        bool completed = false;
        const auto cancelled =
            service.groupParagraphs({}, &receiver, [&](auto) { completed = true; });
        require(cancelled != 0, "empty grouping is admitted without assets");
        service.cancel(cancelled);
        QCoreApplication::processEvents();
        require(!completed && service.processId() == 0, "trivial grouping can be cancelled");
        service.groupParagraphs({}, &receiver, [&](auto result) {
            require(result.groups.isEmpty() && result.error.isEmpty(), "empty grouping result");
            completed = true;
        });
        require(waitUntil([&] { return completed; }, 5000) && service.processId() == 0,
                "trivial grouping needs no worker or model download");
    }
    for (bool fail : {false, true}) {
        ScreenshotOcrRecognitionService::Options options;
        options.processPath = qEnvironmentVariable("SNOW_TEST_OCR_WORKER");
        options.paragraphModelPath = qEnvironmentVariable("SNOW_TEST_PARAGRAPH_MODEL");
        if (fail) {
            options.paragraphModelPath = fixture.filePath(QStringLiteral("invalid.onnx"));
            QFile invalid(options.paragraphModelPath);
            require(invalid.open(QIODevice::WriteOnly), "invalid paragraph fixture");
            invalid.write("invalid model");
        }
        ScreenshotOcrRecognitionService service(options);
        require(!service.modelFilesReady() && service.processId() == 0,
                "paragraph assets neither satisfy OCR readiness nor start inference eagerly");
        QObject receiver;
        QImage image(160, 100, QImage::Format_ARGB32);
        image.fill(Qt::white);
        ScreenshotOcrParagraphRequest request{image,
                                              QRectF(-50, -30, 80, 50),
                                              {{{-45, -25}, {20, -25}, {20, -20}, {-45, -20}},
                                               {{-45, -17}, {20, -17}, {20, -12}, {-45, -12}},
                                               {{-45, 5}, {20, 5}, {20, 10}, {-45, 10}}}};
        bool completed = false;
        require(service.groupParagraphs(
                    request, &receiver,
                    [&](auto result) {
                        if (result.error.isEmpty() == fail)
                            qWarning() << "paragraph result:" << result.error;
                        require(result.error.isEmpty() != fail,
                                "model failure belongs only to the paragraph operation");
                        if (!fail) {
                            QVector<int> indices;
                            for (const auto& group : result.groups)
                                indices += group;
                            std::sort(indices.begin(), indices.end());
                            require(indices == QVector<int>{0, 1, 2},
                                    "real model returns a complete index partition");
                        }
                        completed = true;
                    }) != 0,
                "independent paragraph operation is admitted");
        require(waitUntil([&] { return completed; }, 30000),
                "independent paragraph operation completes");
        require(!service.modelFilesReady(), "grouping does not prepare recognition models");
    }
}

void ocrProxyConfigurationTests();

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    if (application.arguments().contains(QStringLiteral("--paragraph-only"))) {
        paragraphOperationDoesNotRequireRecognitionModels();
        return 0;
    }

    if (application.arguments().contains(QStringLiteral("--proxy-configuration-only"))) {
        ocrProxyConfigurationTests();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--storage-relocation-only"))) {
        storageRelocationPreservesServiceIdentity();
        storageRelocationAppliesLatestConfiguration();
        return 0;
    }
    if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_LIFECYCLE_CHILD"))
        return runOcrLifecycleChild();
    if (application.arguments().contains(QStringLiteral("--gpu-recovery"))) {
        ocrGpuRecoveryTests();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--process-lifecycle"))) {
        assetWarningsIdentifyFailuresWithoutDetails();
        residentAssetRetriesReportTransitions();
        ocrProcessLifecycleTests();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--managed-runtime-only"))) {
        diskBackedEngineCompletesThroughTheQtWorker(true);
        return 0;
    }
    QTemporaryDir sourceRuntime;
    require(sourceRuntime.isValid(), "an isolated source OCR runtime directory is required");
    stageSourceRuntime(sourceRuntime.path());
    if (application.arguments().contains(QStringLiteral("--native-crash"))) {
        actualOcrCrashAfterInference();
        return 0;
    }

    explicitAssetsControlReadiness();
    modelInitializationFailureIsReportedOnRequestsAndRetries();
    renderOnlyWorkRunsOnTheOcrWorkerWithoutAnEngine();
    renderOnlyWorkRunsOnTheOcrWorkerWithoutAnEngine(2);
    renderOnlyWorkRunsOnTheOcrWorkerWithoutAnEngine(1, true);
    transformedBlurUsesDisplayPixelsAndPublishesSourceGeometry();
    destructionStaysBoundedWhileRendersAreInFlight();
    diskBackedEngineCompletesThroughTheQtWorker();
    residentRuntimeRebuildsWarmSessions();
    {
        workerReusesRecognitionEngineAfterGroupingFailure();
        recognitionRenderIntentCanChangeWhileQueued();
        concurrentRequestsCompleteExactlyOnce();
        recognitionRequestsKeepSubmissionOrder();
        queuedCancellationSkipsExecution();
        workerRecyclesImmediatelyAndCanBeRecreated();
        modelChangeUsesTheSameProcessForPendingWork();
        cancellationSuppressesCompletion();
        receiverDestructionSuppressesCompletion();
        serviceDestructionJoinsWorkersAndSuppressesLateDelivery();
    }
    return 0;
}
