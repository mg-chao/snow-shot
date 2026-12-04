#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "../src/presentation/ocr/screenshotocrprotocol.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QPainter>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QThread>
#include <QProcess>
#include <QSemaphore>
#include <QSet>
#include <QUrl>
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
#ifdef Q_OS_MACOS
#include <libproc.h>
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

void oneEngineIsInitializedAfterReadyAndReused() {
    using namespace snow_shot::diagnostics;
    QTemporaryDir directory;
    DiagnosticsOptions logging;
    logging.directories = {QFileInfo(directory.path()).canonicalFilePath()};
    logging.enableCrashCapture = false;
    logging.mirrorToConsole = false;
    auto& diagnostics = DiagnosticsService::instance();
    require(diagnostics.initialize(logging), "engine reuse diagnostics must initialize");
    {
        ScreenshotOcrRecognitionService service(sourceRuntimeOptions());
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
        require(waitUntil([&] { return completions == 2 && service.processId() == 0; },
                          kRecognitionTimeoutMs),
                "both requests must finish and release the engine");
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
                require(fields.value(QStringLiteral("operation")) == QStringLiteral("0") &&
                            fields.value(QStringLiteral("outcome")) == QStringLiteral("succeeded"),
                        "the real engine must initialize for a session");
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
                "one worker engine must serve both requests after successful readiness");
    }
    diagnostics.shutdown();
}

void residentRuntimeRebuildsWarmSessions(
    const QImage& fixture = {},
    const ScreenshotOcrRecognitionService::Options* explicitOptions = nullptr) {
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
        ScreenshotOcrRecognitionService service(
            explicitOptions != nullptr ? *explicitOptions : sourceRuntimeOptions());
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
            auto image = fixture.isNull() ? whiteImage() : fixture;
            require(service.recognize(
                        {image, QRectF(0, 0, image.width(), image.height())}, &receiver,
                        [&](ScreenshotOcrRecognitionResult result) {
                            require(result.error.isEmpty() && result.presentation != nullptr,
                                    "warm recognition must succeed");
                            if (!fixture.isNull()) {
                                QString text;
                                for (const auto& line : result.presentation->lines)
                                    text += line.text;
                                text.remove(QLatin1Char(' '));
                                require(
                                    text.contains(QStringLiteral("SnowShot12345")) &&
                                        text.contains(QStringLiteral("\u6587\u5b57\u8bc6\u522b")),
                                    "packaged resident runtime must recognize the English and "
                                    "Chinese fixture");
                            }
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
        require(waitUntil([&] { return !service.storageBusy(); }, 5000) &&
                    service.modelFilesReady() &&
                    !QDir(cache.path()).exists(QStringLiteral(".staging")),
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
                    waitUntil([&] { return QDir(cache.path()).exists(QStringLiteral(".staging")); },
                              5000),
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
        require(waitUntil([&] { return restarted.modelFilesReady(); }, 5000) &&
                    restarted.runtimeConfiguration().modelType == ScreenshotOcrModelType::Medium &&
                    restarted.assetStatus().phase == ScreenshotOcrAssetPhase::ReadyOffline &&
                    !QDir(restartedCache.path()).exists(QStringLiteral(".staging")),
                "resident startup restores a cached fallback without replacing the preference");
        synchronized.modelHotStart = true;
        restarted.setRuntimeConfiguration(synchronized, false);
        require(waitUntil(
                    [&] { return QDir(restartedCache.path()).exists(QStringLiteral(".staging")); },
                    5000),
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
        request.renderFilteredImage = true;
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
                service.setRenderFilteredImage(promotedToken, true, QColor(Qt::white)),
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
    suppressedRequest.renderFilteredImage = true;
    bool suppressedCompleted = false;
    ScreenshotOcrRecognitionResult suppressedOutput;
    const auto suppressedToken = service.recognize(std::move(suppressedRequest), &receiver,
                                                   [&](ScreenshotOcrRecognitionResult result) {
                                                       suppressedOutput = std::move(result);
                                                       suppressedCompleted = true;
                                                   });
    require(suppressedToken != 0 && service.setRenderFilteredImage(suppressedToken, false),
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
void versionedModelsRecognizeText(const QString& modelRoot, const QString& fixturePath) {
    QFile manifest(QDir(QCoreApplication::applicationDirPath())
                       .filePath(QStringLiteral("assets/ocr/asset-manifest.json")));
    require(manifest.open(QIODevice::ReadOnly), "the staged model manifest must be readable");
    const QJsonArray models = QJsonDocument::fromJson(manifest.readAll())
                                  .object()
                                  .value(QStringLiteral("models"))
                                  .toArray();
    const QImage image(fixturePath);
    require(!image.isNull(), "the bilingual OCR fixture must be readable");
    int checked = 0;
    for (const QJsonValue& value : models) {
        const QJsonObject model = value.toObject();
        const QString type = model.value(QStringLiteral("type")).toString();
        const QDir directory(
            QDir(modelRoot).filePath(model.value(QStringLiteral("id")).toString()));
        auto options = sourceRuntimeOptions();
        options.detectorModelPath =
            directory.filePath(model.value(QStringLiteral("detector")).toString());
        options.recognizerModelPath =
            directory.filePath(model.value(QStringLiteral("recognizer")).toString());
        options.dictionaryPath =
            directory.filePath(model.value(QStringLiteral("dictionary")).toString());
        if (QCoreApplication::arguments().contains(QStringLiteral("--resident-models"))) {
            residentRuntimeRebuildsWarmSessions(image, &options);
            std::cerr << type.toStdString() << ": resident hot start passed\n";
            ++checked;
            continue;
        }
        ScreenshotOcrRecognitionService service(options);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.residentProcess = true;
        configuration.modelHotStart = true;
        service.setRuntimeConfiguration(configuration);
        QObject receiver;
        int completed = 0;
        QElapsedTimer timer;
        timer.start();
        qint64 previousMs = 0;
        for (int cycle = 0; cycle < 2; ++cycle) {
            service.recognize(
                ScreenshotOcrRequest{image, QRectF(QPointF(), QSizeF(image.size()))}, &receiver,
                [&, cycle](ScreenshotOcrRecognitionResult output) {
                    require(completed == cycle, "real inference callbacks must remain FIFO");
                    require(output.error.isEmpty() && output.presentation != nullptr,
                            "versioned model inference must succeed");
                    QString text;
                    for (const auto& line : output.presentation->lines) {
                        text += line.text;
                        require(line.quad.size() == 4 && line.quad.boundingRect().isValid() &&
                                    std::isfinite(line.confidence) && line.confidence >= 0.5 &&
                                    line.confidence <= 1.0,
                                "OCR geometry must be valid");
                        for (const auto& point : line.quad)
                            require(std::isfinite(point.x()) && std::isfinite(point.y()),
                                    "OCR geometry must be finite");
                    }
                    text.remove(u' ');
                    std::cerr << type.toStdString() << ": " << text.toStdString() << '\n';
                    require(text.contains(QStringLiteral("SnowShot12345")) &&
                                text.contains(QStringLiteral("文字识别")),
                            "each model must recognize English and Chinese fixture text");
                    const qint64 elapsedMs = timer.elapsed();
                    if (QCoreApplication::arguments().contains(QStringLiteral("--measure"))) {
                        QJsonObject measurement{
                            {QStringLiteral("model"), type},
                            {QStringLiteral("cycle"),
                             cycle == 0 ? QStringLiteral("cold") : QStringLiteral("warm")},
                            {QStringLiteral("elapsed_ms"), elapsedMs - previousMs}};
#ifdef Q_OS_MACOS
                        proc_taskinfo info{};
                        const int size =
                            proc_pidinfo(static_cast<int>(service.processId()), PROC_PIDTASKINFO, 0,
                                         &info, static_cast<int>(sizeof(info)));
                        require(size == static_cast<int>(sizeof(info)),
                                "worker memory measurements must be available");
                        measurement.insert(QStringLiteral("resident_bytes"),
                                           static_cast<qint64>(info.pti_resident_size));
#endif
                        std::cout
                            << QJsonDocument(measurement).toJson(QJsonDocument::Compact).constData()
                            << '\n';
                    }
                    previousMs = elapsedMs;
                    ++completed;
                });
        }
        require(waitUntil([&]() { return completed == 2; }, 90'000),
                "both real model inference cycles must complete");
        if (!QCoreApplication::arguments().contains(QStringLiteral("--measure"))) {
            configuration.modelHotStart = false;
            for (const auto processing : {ScreenshotOcrTextDetectionProcessing::AccuracyFirst,
                                          ScreenshotOcrTextDetectionProcessing::SpeedFirst}) {
                configuration.textDetectionProcessing = processing;
                service.setRuntimeConfiguration(configuration);
                const auto textStrip = [](QSize size, const QImage& text, QPoint origin) {
                    QImage strip(size, QImage::Format_RGB32);
                    strip.fill(Qt::white);
                    QPainter painter(&strip);
                    painter.drawImage(origin, text);
                    return strip;
                };
                const auto shortText = image.copy(20, 20, 130, 70);
                const auto edgeText = image.copy(35, 35, 350, 40);
                const QVector<QImage> cases{
                    whiteImage(),
                    shortText,
                    image.scaled(2100, 660),
                    textStrip(QSize(950, 136), edgeText, QPoint(600, 102)),
                    textStrip(QSize(136, 950), shortText, QPoint(3, 720)),
                    textStrip(QSize(384, 8193), edgeText, QPoint(20, 7520)),
                    textStrip(QSize(17, 11), {}, {}),
                };
                for (qsizetype index = 0; index < cases.size(); ++index) {
                    bool done = false;
                    const QImage& input = cases.at(index);
                    service.recognize(
                        {input, QRectF(QPointF(), QSizeF(input.size()))}, &receiver,
                        [&, index](ScreenshotOcrRecognitionResult output) {
                            require(output.error.isEmpty() && output.presentation != nullptr,
                                    "blank, narrow and large image inference must succeed");
                            QString text;
                            for (const auto& line : output.presentation->lines) {
                                text += line.text;
                                for (const auto& point : line.quad)
                                    require(QRectF(-1, -1, input.width() + 2, input.height() + 2)
                                                .contains(point),
                                            "boxes must remain in original image coordinates");
                                if (index == 2 && line.text.contains(QStringLiteral("12345")))
                                    require(line.quad.boundingRect().width() > 800 &&
                                                line.quad.boundingRect().top() < 250,
                                            "large-image boxes must scale back from detector "
                                            "coordinates");
                            }
                            text.remove(u' ');
                            if (index == 0 || index == 6)
                                require(output.presentation->lines.isEmpty(),
                                        "blank images must have no text");
                            else if (index != 2) {
                                const QString expected = index == 5 ? QStringLiteral("Shot12345")
                                                                    : QStringLiteral("Snow");
                                require(text.contains(expected, Qt::CaseInsensitive),
                                        "strip text must survive both recognition width floors");
                                if (index >= 3) {
                                    const auto bounds =
                                        output.presentation->lines.constFirst().quad.boundingRect();
                                    require(bounds.isValid(), "strip crop must remain valid");
                                    if (index == 3)
                                        require(bounds.right() > 935 && bounds.bottom() > 125,
                                                "edge text must map to the lower right");
                                    if (index == 4)
                                        require(bounds.top() > 700,
                                                "vertical strip text must map to its source row");
                                    if (index == 5)
                                        require(bounds.top() > 7400,
                                                "downscaled text must map to its source row");
                                }
                            } else
                                require(
                                    text.contains(QStringLiteral("SnowShot12345")) &&
                                        text.contains(QStringLiteral("\u6587\u5b57\u8bc6\u522b")),
                                    "large images must preserve bilingual text");
                            done = true;
                        });
                    require(waitUntil([&] { return done; }, 90'000),
                            "real model edge case must complete");
                }
            }
        }
        ++checked;
    }
    require(checked == 3, "real inference must cover all three V6 model bundles");
}

void packagedBundleRecognizesText(const QString& bundle) {
    QTemporaryDir temporaryCache;
    ScreenshotOcrRecognitionService::Options options;
    options.offlineRoot = QDir(bundle).filePath(QStringLiteral("Contents/MacOS/assets/ocr"));
    options.cacheRoot = temporaryCache.path();
    for (const auto& argument : QCoreApplication::arguments()) {
        if (argument.startsWith(QStringLiteral("--cache=")))
            options.cacheRoot = argument.mid(8);
        if (argument.startsWith(QStringLiteral("--model=")))
            options.modelType = screenshotOcrModelTypeFromValue(argument.mid(8));
    }
    if (QCoreApplication::arguments().contains(QStringLiteral("--offline")))
        options.proxyUrl = QStringLiteral("http://127.0.0.1:1");
    const QImage image(qEnvironmentVariable("SNOW_TEST_OCR_TEXT_FIXTURE"));
    require(!image.isNull(), "the packaged OCR text fixture must be readable");
    ScreenshotOcrRecognitionService service(options);
    ScreenshotOcrRuntimeConfiguration configuration;
    configuration.modelType = options.modelType;
    configuration.residentProcess = true;
    configuration.modelHotStart = false;
    service.setRuntimeConfiguration(configuration);
    QVector<ScreenshotOcrModelType> selected{options.modelType};
    if (QCoreApplication::arguments().contains(QStringLiteral("--all-models"))) {
        selected = {ScreenshotOcrModelType::ExtraSmall, ScreenshotOcrModelType::Small,
                    ScreenshotOcrModelType::Medium};
    }
    QObject receiver;
    qint64 originalPid = 0;
    for (const auto model : selected) {
        service.setModelType(model);
        int completions = 0;
        for (int cycle = 0; cycle < 2; ++cycle) {
            service.recognize(
                {image, QRectF(QPointF(), QSizeF(image.size()))}, &receiver,
                [&, cycle](ScreenshotOcrRecognitionResult result) {
                    if (!result.error.isEmpty())
                        std::cerr << result.error.toStdString() << '\n';
                    require(result.error.isEmpty() && result.presentation != nullptr,
                            "packaged OCR must succeed through managed asset resolution");
                    require(completions == cycle, "packaged callbacks must remain FIFO");
                    QString text;
                    for (const auto& line : result.presentation->lines) {
                        text += line.text;
                        require(line.quad.size() == 4 && line.quad.boundingRect().isValid(),
                                "packaged OCR geometry must be valid");
                        for (const auto& point : line.quad)
                            require(std::isfinite(point.x()) && std::isfinite(point.y()),
                                    "packaged OCR geometry must be finite");
                    }
                    text.remove(u' ');
                    if (model == ScreenshotOcrModelType::RussianV5) {
                        require(text.contains(QStringLiteral("Приветмир")),
                                "Russian V5 must recognize Cyrillic text");
                    } else if (model == ScreenshotOcrModelType::KoreanV5) {
                        require(text.contains(QStringLiteral("안녕하세요")),
                                "Korean V5 must recognize Hangul text");
                    } else {
                        require(text.contains(QStringLiteral("SnowShot12345")) &&
                                    text.contains(QStringLiteral("文字识别")),
                                "packaged V6 OCR must recognize bilingual text");
                    }
                    const auto pid = service.processId();
                    require(pid != 0 && (originalPid == 0 || pid == originalPid),
                            "model switching must retain the packaged process");
                    originalPid = pid;
                    ++completions;
                });
        }
        require(waitUntil([&] { return completions == 2; }, 180'000),
                "packaged recognition and optional model download must complete");
        std::cerr << screenshotOcrModelTypeValue(model).toStdString()
                  << ": packaged inference passed\n";
    }
    configuration.residentProcess = false;
    service.setRuntimeConfiguration(configuration);
    require(waitUntil([&] { return service.processId() == 0; }, 5000),
            "packaged worker must shut down when residency is disabled");
}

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

#ifdef Q_OS_WIN
void downloadedRuntimeRecognizesText(const QString& archive) {
    QTemporaryDir root;
    require(root.isValid(), "managed download fixture needs isolated storage");
    const QDir staged(
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("assets/ocr")));
    ScreenshotOcrAssets::Options assetsOptions;
    assetsOptions.offlineRoot = root.filePath(QStringLiteral("descriptor"));
    assetsOptions.cacheRoot = root.filePath(QStringLiteral("cache"));
    require(
        QDir().mkpath(assetsOptions.offlineRoot) &&
            QFile::copy(
                staged.filePath(QStringLiteral("asset-manifest.json")),
                QDir(assetsOptions.offlineRoot).filePath(QStringLiteral("asset-manifest.json"))),
        "online fixture stages only the trusted descriptor");
    const QString previousWorker = qEnvironmentVariable("SNOW_TEST_OCR_PREVIOUS_RUNTIME");
    if (!previousWorker.isEmpty()) {
        const QFileInfo previous(previousWorker);
        const QString platform = previous.completeBaseName().section(QStringLiteral("1.5.1-"), 1);
        const QDir previousCache(
            QDir(assetsOptions.cacheRoot).filePath(QStringLiteral("runtimes/1.5.1/") + platform));
        require(!platform.isEmpty() && QDir().mkpath(previousCache.path()) &&
                    QFile::copy(previous.absoluteFilePath(),
                                previousCache.filePath(previous.fileName())) &&
                    QFile::copy(previous.dir().filePath(QStringLiteral("runtime-manifest.json")),
                                previousCache.filePath(QStringLiteral("runtime-manifest.json"))),
                "upgrade fixture needs a previously installed runtime");
        QFile marker(previousCache.filePath(QStringLiteral(".complete.json")));
        require(marker.open(QIODevice::WriteOnly) &&
                    marker.write(R"({"schema":1,"component":"1.5.1"})") > 0,
                "upgrade fixture must mark the previous runtime as complete");
    }
    int downloads = 0;
    assetsOptions.downloadOverride = [&](const QString& url, const QString& destination,
                                         QString* error) {
        ++downloads;
        const QString name = QUrl(url).fileName();
        const QString source =
            name == QFileInfo(archive).fileName()
                ? archive
                : staged.filePath(QStringLiteral("models/ppocrv6-small-463ea9f/") + name);
        if (QFile::copy(source, destination))
            return true;
        *error = QStringLiteral("could not copy prepared release asset: ") + source;
        return false;
    };
    ScreenshotOcrAssets assets(assetsOptions);
    bool ready = false;
    QString failure;
    QObject::connect(
        &assets, &ScreenshotOcrAssets::ready, &assets,
        [&](const ScreenshotOcrResolvedAssets& resolved) {
            ready = resolved.valid() && !resolved.offline &&
                    QFileInfo(archive).fileName().startsWith(
                        QStringLiteral("snow-ocr-runtime-%1-").arg(resolved.runtimeVersion));
        });
    QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets,
                     [&](const QString& error) { failure = error; });
    assets.prepare();
    require(waitUntil([&] { return ready || !failure.isEmpty(); }, 30'000) && ready &&
                downloads == 4,
            "managed acquisition must verify the release archive and three Small model files");
    ScreenshotOcrRecognitionService::Options options;
    options.offlineRoot = assetsOptions.offlineRoot;
    options.cacheRoot = assetsOptions.cacheRoot;
    ScreenshotOcrRecognitionService service(options);
    const QImage image(qEnvironmentVariable("SNOW_TEST_OCR_TEXT_FIXTURE"));
    require(!image.isNull(), "managed recognition requires the bilingual fixture");
    QObject receiver;
    bool completed = false;
    service.recognize({image, QRectF(QPointF(), QSizeF(image.size()))}, &receiver,
                      [&](ScreenshotOcrRecognitionResult result) {
                          require(result.error.isEmpty() && result.presentation != nullptr,
                                  "downloaded runtime must execute through the managed cache");
                          QString text;
                          for (const auto& line : result.presentation->lines) {
                              text += line.text;
                              require(line.confidence >= 0.5 && line.confidence <= 1.0,
                                      "managed recognition must return confidence probabilities");
                          }
                          text.remove(u' ');
                          require(text.contains(QStringLiteral("SnowShot12345")) &&
                                      text.contains(QStringLiteral("\u6587\u5b57\u8bc6\u522b")),
                                  "downloaded runtime must recognize English and Chinese");
                          completed = true;
                      });
    require(waitUntil([&] { return completed; }, 30'000),
            "managed recognition must reuse the verified download cache");
}
#endif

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
#ifdef Q_OS_WIN
    for (const auto& argument : application.arguments()) {
        if (argument.startsWith(QStringLiteral("--downloaded-runtime="))) {
            downloadedRuntimeRecognizesText(QFileInfo(argument.mid(21)).absoluteFilePath());
            return 0;
        }
    }
#endif
    if (application.arguments().contains(QStringLiteral("--storage-relocation-only"))) {
        storageRelocationPreservesServiceIdentity();
        storageRelocationAppliesLatestConfiguration();
        return 0;
    }
    if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_LIFECYCLE_CHILD"))
        return runOcrLifecycleChild();
    if (application.arguments().contains(QStringLiteral("--process-lifecycle"))) {
        ocrProcessLifecycleTests();
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--managed-runtime-only"))) {
        diskBackedEngineCompletesThroughTheQtWorker(true);
        return 0;
    }
    for (const auto& argument : application.arguments()) {
        if (argument.startsWith(QStringLiteral("--bundle="))) {
            packagedBundleRecognizesText(argument.mid(9));
            return 0;
        }
    }
    if (application.arguments().contains(QStringLiteral("--measure"))) {
#ifndef SNOW_TEST_OCR_PERFORMANCE
        require(false, "OCR measurements require the performance preset");
#endif
    }
    QTemporaryDir sourceRuntime;
    require(sourceRuntime.isValid(), "an isolated source OCR runtime directory is required");
    stageSourceRuntime(sourceRuntime.path());
    if (application.arguments().contains(QStringLiteral("--resident-text-fixture"))) {
        const QImage fixture(qEnvironmentVariable("SNOW_TEST_OCR_TEXT_FIXTURE"));
        require(!fixture.isNull(), "resident text fixture must be readable");
        residentRuntimeRebuildsWarmSessions(fixture);
        return 0;
    }
    for (const QString& argument : application.arguments()) {
        if (argument.startsWith(QStringLiteral("--model-root="))) {
            const QString fixturePath = qEnvironmentVariable("SNOW_TEST_OCR_TEXT_FIXTURE");
            versionedModelsRecognizeText(argument.mid(13), fixturePath);
            return 0;
        }
    }
    if (application.arguments().contains(QStringLiteral("--native-crash"))) {
        actualOcrCrashAfterInference();
        return 0;
    }

    explicitAssetsControlReadiness();
    modelInitializationFailureIsReportedOnRequestsAndRetries();
    renderOnlyWorkRunsOnTheOcrWorkerWithoutAnEngine();
    renderOnlyWorkRunsOnTheOcrWorkerWithoutAnEngine(2);
    renderOnlyWorkRunsOnTheOcrWorkerWithoutAnEngine(1, true);
    destructionStaysBoundedWhileRendersAreInFlight();
    diskBackedEngineCompletesThroughTheQtWorker();
    residentRuntimeRebuildsWarmSessions();
    {
        oneEngineIsInitializedAfterReadyAndReused();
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
