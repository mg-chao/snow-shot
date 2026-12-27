#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/diagnostics/diagnostics.h"
#include "../src/presentation/ocr/screenshotocrtransport.h"

#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QPainter>
#include <QProcess>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThread>

#include <algorithm>
#include <cstdio>
#include <array>
#include <csignal>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <thread>
#include <mutex>
#include <vector>
#ifdef Q_OS_WIN
#include <Windows.h>
#include <fcntl.h>
#include <io.h>
#endif

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::_Exit(1);
    }
}

bool waitUntil(const std::function<bool()>& condition) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!condition() && elapsed.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return condition();
}

QList<QJsonObject> recordsFor(const QString& event) {
    auto& diagnostics = snow_shot::diagnostics::DiagnosticsService::instance();
    require(diagnostics.flush(), "lifecycle diagnostics must flush");
    QFile file(diagnostics.status().currentFile);
    require(file.open(QIODevice::ReadOnly), "lifecycle log must be readable");
    QList<QJsonObject> result;
    for (const auto& line : file.readAll().split('\n')) {
        const auto record = QJsonDocument::fromJson(line).object();
        if (record.value(QStringLiteral("event")) == event)
            result.append(record);
    }
    return result;
}
QList<QJsonObject> processExits() {
    return recordsFor(QStringLiteral("ocr.process_exit"));
}

void processStartFailuresRetainSystemError() {
    QTemporaryDir directory;
    require(directory.isValid(), "OCR startup fixture directory must exist");
    const QString processPath = directory.filePath(QStringLiteral("invalid-ocr-worker.exe"));
    QFile worker(processPath);
    require(worker.open(QIODevice::WriteOnly), "invalid OCR worker must be writable");
    require(worker.write("invalid executable\n") > 0, "invalid OCR worker must contain data");
    worker.close();
    require(worker.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                  QFileDevice::ExeOwner),
            "invalid OCR worker must reach the operating system loader");

    QProcess probe;
    probe.setWorkingDirectory(directory.path());
    probe.start(processPath);
    require(!probe.waitForStarted(5000) && probe.error() == QProcess::FailedToStart,
            "the invalid executable must produce an operating system startup error");
    const QString systemError = probe.errorString();
    require(!systemError.isEmpty(), "the operating system startup error must describe the cause");

    ScreenshotOcrRecognitionService::Options options;
    options.processPath = processPath;
    options.detectorModelPath = processPath;
    options.recognizerModelPath = processPath;
    options.dictionaryPath = processPath;
    ScreenshotOcrRecognitionService service(options);
    QObject receiver;
    QImage image(8, 8, QImage::Format_RGBA8888);
    image.fill(Qt::white);
    const qsizetype initialFailures = recordsFor(QStringLiteral("ocr.process_failed")).size();
    const qsizetype initialStarts = recordsFor(QStringLiteral("ocr.process_started")).size();
    int completions = 0;
    for (int attempt = 1; attempt <= 2; ++attempt) {
        const auto token = service.recognize(
            {image, QRectF(0, 0, 8, 8)}, &receiver, [&](ScreenshotOcrRecognitionResult result) {
                require(result.error.contains(systemError),
                        "OCR startup failure must expose the operating system reason to the user");
                ++completions;
            });
        require(token != 0 && waitUntil([&] { return completions == attempt; }),
                "each failed OCR startup attempt must complete its request exactly once");
        const auto failures = recordsFor(QStringLiteral("ocr.process_failed"));
        require(failures.size() == initialFailures + attempt,
                "each failed OCR startup must produce exactly one diagnostic record");
        const auto failure = failures.back();
        const auto fields = failure.value(QStringLiteral("fields")).toObject();
        require(failure.value(QStringLiteral("message")).toString() ==
                        snow_shot::diagnostics::DiagnosticsService::sanitize(systemError) &&
                    fields.value(QStringLiteral("stage")) == QStringLiteral("start_failed") &&
                    fields.value(QStringLiteral("child_pid")).toInteger() == 0,
                "startup diagnostics must retain the system reason before destroying QProcess");
        require(fields.value(QStringLiteral("program")).toString() ==
                        snow_shot::diagnostics::DiagnosticsService::sanitize(processPath) &&
                    fields.value(QStringLiteral("working_directory")).toString() ==
                        snow_shot::diagnostics::DiagnosticsService::sanitize(directory.path()) &&
                    fields.value(QStringLiteral("program_exists")).toBool() &&
                    fields.value(QStringLiteral("working_directory_exists")).toBool() &&
                    !fields.value(QStringLiteral("version")).toString().isEmpty(),
                "startup diagnostics must identify the resolved executable and working directory");
        require(service.processId() == 0 && service.modelFilesReady(),
                "startup failure must preserve independent resource readiness");
        require(waitUntil([&] {
                    return service.findChildren<QThread*>(QStringLiteral("snow-ocr-transport"))
                        .isEmpty();
                }),
                "failed startup must retire its transport thread before retrying");
    }
    require(recordsFor(QStringLiteral("ocr.process_started")).size() == initialStarts &&
                completions == 2,
            "failed startups must neither report a child PID nor duplicate request completion");
}

void imageTransfersConvertDirectlyWithoutPublishingReady() {
    using namespace snow_shot::ocr;
    QImage fixture(17, 11, QImage::Format_RGBA8888);
    for (int y = 0; y < fixture.height(); ++y)
        for (int x = 0; x < fixture.width(); ++x)
            fixture.setPixelColor(
                x, y,
                QColor((x * 17) % 256, (y * 23) % 256, (x + y) % 256, (x * 13 + y * 11) % 256));
    const qsizetype bytes = fixture.width() * fixture.height() * 4;
    constexpr qsizetype trailingGuard = 17;
    constexpr uchar sentinel = 0xa9;
    for (const auto format :
         {QImage::Format_RGBA8888, QImage::Format_ARGB32_Premultiplied, QImage::Format_RGB888,
          QImage::Format_RGBA64_Premultiplied, QImage::Format_RGBA32FPx4}) {
        const QImage source = fixture.convertToFormat(format);
        const QImage expected = source.convertToFormat(QImage::Format_RGBA8888);
        std::vector<uchar> slot(static_cast<std::size_t>(kSlotHeaderBytes + bytes + trailingGuard),
                                sentinel);
        writeU32(slot.data() + kSlotStateOffset, kSlotReady);
        require(transport_detail::copyImageToTransferSlot(source, slot.data(),
                                                          kSlotHeaderBytes + bytes, 0xabcdef0123),
                "OCR staging must directly convert every supported source format");
        const QByteArray header(reinterpret_cast<const char*>(slot.data()), kSlotHeaderBytes);
        const auto field = [&header](qsizetype offset) {
            quint32 value = 0;
            require(takeU32(header, offset, &value), "OCR slot field must fit its header");
            return value;
        };
        qsizetype sequenceOffset = kSlotSequenceOffset;
        quint64 sequence = 0;
        require(takeU64(header, sequenceOffset, &sequence) && sequence == 0xabcdef0123 &&
                    field(kSlotStateOffset) == kSlotFree &&
                    field(kSlotWidthOffset) == static_cast<quint32>(source.width()) &&
                    field(kSlotHeightOffset) == static_cast<quint32>(source.height()) &&
                    field(kSlotStrideOffset) == static_cast<quint32>(source.width()) * 4 &&
                    field(kSlotBytesOffset) == static_cast<quint32>(bytes) &&
                    field(kSlotMagicOffset) == kSlotMagic,
                "OCR staging must write exact geometry without publishing Ready");
        for (int row = 0; row < source.height(); ++row)
            require(std::memcmp(slot.data() + kSlotHeaderBytes + row * source.width() * 4,
                                expected.constScanLine(row),
                                static_cast<std::size_t>(source.width()) * 4) == 0,
                    "direct OCR transfer must match Qt alpha and format conversion");
        require(std::all_of(slot.end() - trailingGuard, slot.end(),
                            [](uchar value) { return value == sentinel; }),
                "OCR staging must stay within slot capacity");
    }
    std::array<uchar, 64> slot{};
    const auto failUnpublished = [&](const QImage& source, qsizetype capacity) {
        slot.fill(sentinel);
        writeU32(slot.data() + kSlotStateOffset, kSlotReady);
        require(!transport_detail::copyImageToTransferSlot(source, slot.data(), capacity, 7),
                "invalid OCR transfer staging must fail");
        const QByteArray header(reinterpret_cast<const char*>(slot.data()), kSlotHeaderBytes);
        qsizetype stateOffset = kSlotStateOffset;
        quint32 state = kSlotReady;
        require(takeU32(header, stateOffset, &state) && state == kSlotFree,
                "failed OCR staging must leave Ready unpublished");
        require(std::all_of(slot.begin() + kSlotHeaderBytes, slot.end(),
                            [](uchar value) { return value == sentinel; }),
                "OCR capacity failure must not write pixel bytes");
    };
    failUnpublished(fixture, static_cast<qsizetype>(slot.size()));
    failUnpublished({}, static_cast<qsizetype>(slot.size()));
    // An independently wrapped shared slot must not be reused as its own
    // conversion source. This fails after staging has marked the slot Free.
    const QImage overlapping(static_cast<const uchar*>(slot.data() + kSlotHeaderBytes), 1, 1, 4,
                             QImage::Format_RGBA8888);
    failUnpublished(overlapping, static_cast<qsizetype>(slot.size()));
    require(!transport_detail::copyImageToTransferSlot(fixture, nullptr, 0, 7),
            "absent OCR mappings must reject staging");
    require(
        !transport_detail::copyImageToTransferSlot(fixture, slot.data(), kSlotHeaderBytes - 1, 7),
        "OCR mappings shorter than a header must reject staging");
}

#ifdef Q_OS_MACOS
void allocatorPolicyAppliesOnlyToTheOcrChild() {
    const auto setting = QStringLiteral("MallocLargeCache");
    const auto parent = QProcessEnvironment::systemEnvironment();
    const auto check = [&](const QString& overrideValue, const QByteArray& expectedValue) {
        QProcessEnvironment environment;
        environment.insert(QStringLiteral("SNOW_TEST_OCR_ENVIRONMENT"), QStringLiteral("kept"));
        if (!overrideValue.isNull())
            environment.insert(setting, overrideValue);

        QObject receiver;
        QByteArray output;
        bool finished = false;
        snow_shot::ocr::ScreenshotOcrTransport transport(
            &receiver, {[](qint64) {}, [&](QByteArray chunk) { output += chunk; },
                        [&](snow_shot::ocr::ScreenshotOcrTransport::Exit exit) {
                            require(exit.reason == snow_shot::diagnostics::ChildExit::Clean,
                                    "the child environment probe must exit successfully");
                            finished = true;
                        },
                        [](QString stage, QString, QJsonObject) {
                            require(stage != QStringLiteral("start_failed"),
                                    "the child environment probe must launch");
                        }});
        ScreenshotOcrResolvedAssets assets;
        assets.processPath = QStringLiteral("/usr/bin/env");
        assets.runtimeDirectory = QDir::tempPath();
        transport.start(assets, environment);
        require(waitUntil([&] { return finished; }), "the child environment probe must finish");

        const auto variables = output.split('\n');
        require(variables.contains("MallocLargeCache=" + expectedValue) &&
                    variables.contains("SNOW_TEST_OCR_ENVIRONMENT=kept"),
                "OCR launch must supply its allocator default while preserving explicit values");
        require(QProcessEnvironment::systemEnvironment() == parent,
                "OCR launch must leave the parent environment unchanged");
    };
    check({}, "0");
    check(QStringLiteral("1"), "1");
    check(QStringLiteral(""), "");
}
#endif
} // namespace

// A real subprocess with the OCR wire handshake, but no model or inference timing.
// Each submit is acknowledged on disk and held until the parent ends the process.
int runOcrLifecycleChild() {
    using namespace snow_shot::ocr::protocol;
#ifdef Q_OS_WIN
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    QString mappingPath;
    quint64 mappingBytes = 0, mappingGeneration = 0;
    const auto failure = qgetenv("SNOW_TEST_OCR_CRASH_CASE");
    bool accelerated = false;
    bool completedInference = false;
    quint16 crashOnFrame = 0;
    quint64 pendingParagraph = 0;
    const auto crash = [] {
#ifdef Q_OS_WIN
        TerminateProcess(GetCurrentProcess(), 0x80000003);
#else
        std::abort();
#endif
    };
    static std::mutex outputMutex;
    const auto reply = [](quint16 kind, quint64 token, const QByteArray& payload = {}) {
        std::lock_guard lock(outputMutex);
        QByteArray frame;
        QDataStream stream(&frame, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        const quint16 version = qEnvironmentVariableIsSet("SNOW_TEST_OCR_OLD_PROTOCOL") ? 7 : 8;
        stream << quint32(0x52434f53) << version << kind << token << quint32(payload.size());
        frame.append(payload);
        std::fwrite(frame.constData(), 1, static_cast<std::size_t>(frame.size()), stdout);
        std::fflush(stdout);
    };
    const auto started = [reply](quint16 command, quint64 id, bool gpu) {
        QByteArray payload;
        QDataStream output(&payload, QIODevice::WriteOnly);
        output.setByteOrder(QDataStream::LittleEndian);
        output << command << quint8(gpu);
        reply(kExecutionStarted, id, payload);
    };
    const auto event = [](const QByteArray& value) {
        QFile file(qEnvironmentVariable("SNOW_TEST_OCR_LIFECYCLE_MARKER") +
                   QStringLiteral(".events"));
        if (file.open(QIODevice::WriteOnly | QIODevice::Append))
            file.write(value + '\n');
    };
    const auto complete = [reply](quint64 token) {
        QByteArray payload;
        QDataStream stream(&payload, QIODevice::WriteOnly);
        stream.setByteOrder(QDataStream::LittleEndian);
        stream << quint8(1) << quint32(0);
        if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_PARAGRAPH_CHAIN")) {
            stream << quint32(2) << quint32(5);
            stream.writeRawData("First", 5);
            stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
            stream << 0.95F;
            for (float coordinate : {1.F, 1.F, 7.F, 1.F, 7.F, 3.F, 1.F, 3.F})
                stream << coordinate;
            stream << quint32(6);
            stream.writeRawData("Second", 6);
            stream << 0.95F;
            for (float coordinate : {1.F, 4.F, 7.F, 4.F, 7.F, 6.F, 1.F, 6.F})
                stream << coordinate;
        } else if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_TEXT_COLOR")) {
            stream << quint32(1) << quint32(7);
            stream.writeRawData("Colored", 7);
            stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
            stream << 0.95F;
            for (float coordinate : {20.F, 20.F, 380.F, 20.F, 380.F, 44.F, 20.F, 44.F})
                stream << coordinate;
        } else {
            stream << quint32(0);
        }
        reply(kComplete, token, payload);
    };
    while (true) {
        QByteArray header(20, '\0');
        if (std::fread(header.data(), 1, 20, stdin) != 20)
            return 0;
        QDataStream input(header);
        input.setByteOrder(QDataStream::LittleEndian);
        quint32 magic = 0, size = 0;
        quint16 version = 0, kind = 0;
        quint64 token = 0;
        input >> magic >> version >> kind >> token >> size;
        if (magic != 0x52434f53 || version != 8 || size > 1024 * 1024)
            return 2;
        QByteArray payload(size, '\0');
        if (std::fread(payload.data(), 1, size, stdin) != size)
            return 3;
        if (kind == kHello) {
            event("start");
            if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_EARLY_EXIT")) {
                if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_FATAL_EXIT")) {
                    const QByteArray oversized(9000, 'x');
                    std::fputs("private oversized diagnostic ", stderr);
                    std::fwrite(oversized.constData(), 1, static_cast<size_t>(oversized.size()),
                                stderr);
                    std::fputs(" private partial diagnostic\n", stderr);
                }
                std::fputs("snow.diagnostics: crash capture registration failed\n", stderr);
                if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_FATAL_EXIT"))
                    std::fputs("snow.diagnostics: fatal cpp.terminate", stderr);
                std::fflush(stderr);
#ifdef Q_OS_UNIX
                if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_SIGNAL_EXIT"))
                    std::raise(SIGKILL);
#endif
                return qEnvironmentVariableIntValue("SNOW_TEST_OCR_EARLY_EXIT");
            }
            const auto crashPath = QFileInfo(qEnvironmentVariable("SNOW_TEST_OCR_LIFECYCLE_MARKER"))
                                       .dir()
                                       .filePath(QStringLiteral("crash"));
            std::thread([crashPath]() {
                while (!QFileInfo::exists(crashPath))
                    QThread::msleep(1);
#ifdef Q_OS_WIN
                TerminateProcess(GetCurrentProcess(), 0xc0000005);
#else
                std::abort();
#endif
            }).detach();
            if (failure.isEmpty() || failure == "staged")
                std::fputs("OCR [Error]: fragmented \xe4", stderr);
            std::fflush(stderr);
            QByteArray ready;
            QDataStream output(&ready, QIODevice::WriteOnly);
            output.setByteOrder(QDataStream::LittleEndian);
            const QByteArray runtimeVersion(kRuntimeVersion);
            output << quint8(1) << quint32(0) << quint32(runtimeVersion.size());
            output.writeRawData(runtimeVersion.constData(), runtimeVersion.size());
            output << quint32(kProtocolVersion);
            reply(kReady, 0, ready);
        } else if (kind == kConfigureAcceleration) {
            event("acceleration " + payload.toHex());
            if (pendingParagraph && payload == QByteArray(1, '\0')) {
                started(kGroupParagraphs, pendingParagraph, false);
                crash();
            }
            if (!failure.isEmpty() && failure != "paragraph-gpu" && payload == QByteArray(1, '\1'))
                reply(kAccelerationReady, 0);
            if (payload == QByteArray(1, '\1') &&
                qEnvironmentVariableIsSet("SNOW_TEST_OCR_GPU_READY")) {
                const auto gate = QFileInfo(qEnvironmentVariable("SNOW_TEST_OCR_LIFECYCLE_MARKER"))
                                      .dir()
                                      .filePath(QStringLiteral("gpu-ready"));
                std::thread([gate, reply]() {
                    while (!QFileInfo::exists(gate))
                        QThread::msleep(1);
                    reply(kAccelerationReady, 0);
                }).detach();
            }
        } else if (kind == kPrepareSession) {
            event("prepare " + payload.toHex());
            accelerated = !failure.isEmpty() && payload.at(2) == 1;
            if (accelerated && failure == "legacy") {
                // Older workers have diagnostics only. They cannot confirm this operation.
                std::fputs("{\"event\":\"ocr.gpu_initialization\",\"fields\":{\"backend\":\"gpu\","
                           "\"outcome\":\"succeeded\"}}\n"
                           "{\"event\":\"ocr.engine_ready\",\"fields\":{\"backend\":\"gpu\","
                           "\"operation\":\"0\",\"outcome\":\"succeeded\"}}\n",
                           stderr);
                std::fflush(stderr);
            } else if (accelerated) {
                started(kind, token, failure != "cpu");
                if (failure == "prepare-fallback")
                    started(kind, token, false);
                if (failure == "prepare" || failure == "prepare-fallback")
                    crash();
            }
            if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_CLOSE_INPUT")) {
                std::fclose(stdin);
                reply(kSessionReady, token, QByteArray(1, '\1'));
                // The parent must detect the failed write while the child is still alive.
                QEventLoop().exec();
                return 0;
            }
            if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_PREPARE_HOLD")) {
                const auto gate = QFileInfo(qEnvironmentVariable("SNOW_TEST_OCR_LIFECYCLE_MARKER"))
                                      .dir()
                                      .filePath(QStringLiteral("prepared-%1").arg(token));
                std::thread([gate, token, reply]() {
                    while (!QFileInfo::exists(gate))
                        QThread::msleep(1);
                    reply(kSessionReady, token, QByteArray(1, '\1'));
                }).detach();
            } else {
                reply(kSessionReady, token,
                      QByteArray(1, qEnvironmentVariableIsSet("SNOW_TEST_OCR_PREPARE_FAIL")
                                        ? '\0'
                                        : '\1'));
            }
        } else if (kind == kReleaseSession) {
            event("release");
            reply(kSessionReleased, token);
        } else if (kind == kAttachBuffer) {
            QDataStream buffer(payload);
            buffer.setByteOrder(QDataStream::LittleEndian);
            quint32 length = 0;
            buffer >> length;
            QByteArray path(length, '\0');
            buffer.readRawData(path.data(), length);
            mappingPath = QString::fromUtf8(path);
            buffer >> mappingBytes;
            mappingGeneration = token;
            if (QFileInfo(mappingPath).size() != qint64(mappingBytes))
                return 7;
            event("attach " + QByteArray::number(mappingBytes));
            reply(kBufferAttached, token);
        } else if (kind == kDetachBuffer) {
            event("detach");
            mappingPath.clear();
            reply(kBufferDetached, token);
        } else if (kind == kSubmit) {
            QDataStream request(payload);
            request.setByteOrder(QDataStream::LittleEndian);
            quint64 generation = 0, sequence = 0;
            quint32 width = 0, height = 0, stride = 0;
            request >> generation >> width >> height >> stride >> sequence;
            if (generation != mappingGeneration || width == 0 || height == 0 || stride != width * 4)
                return 6;
            QFile mapped(mappingPath);
            if (!mapped.open(QIODevice::ReadOnly) || mapped.size() != qint64(mappingBytes))
                return 8;
            const auto pixels = mapped.readAll().mid(32, stride * height);
            if (pixels.size() != stride * height ||
                (!qEnvironmentVariableIsSet("SNOW_TEST_OCR_TEXT_COLOR") &&
                 pixels != QByteArray(stride * height, '\xff')))
                return 9;
            event("transfer " + QByteArray::number(token));
            QByteArray consumed;
            QDataStream ack(&consumed, QIODevice::WriteOnly);
            ack.setByteOrder(QDataStream::LittleEndian);
            ack << generation << sequence;
            reply(kImageConsumed, token, consumed);
            if (crashOnFrame == kind)
                crash();
        } else if (kind == kCancel && crashOnFrame == kind) {
            crash();
        } else if (kind == kRecognize) {
            event("infer " + QByteArray::number(token));
            if (accelerated) {
                if (failure == "legacy" || failure == "unreported" ||
                    (failure == "between" && completedInference))
                    crash();
                started(failure == "wrong-command" ? kPrepareSession : kind, token,
                        failure != "cpu");
                if (failure == "staged" || failure == "cancelled") {
                    crashOnFrame = failure == "staged" ? kSubmit : kCancel;
                    continue;
                }
                if (failure == "nonzero")
                    return 42;
                if (failure == "fallback") {
                    started(kind, token, false);
                    const QByteArray message(9000, 'x');
                    std::fprintf(stderr,
                                 "{\"event\":\"ocr.gpu_fallback\",\"fields\":{\"backend\":\"cpu\","
                                 "\"message\":\"%s\"}}\n",
                                 message.constData());
                    std::fflush(stderr);
                }
                if (failure == "between") {
                    complete(token);
                    completedInference = true;
                    continue;
                }
                if (failure == "completed")
                    complete(token);
                if (failure == "invalid-transition") {
                    started(kind, token, false);
                    started(kind, token, true);
                }
                if (!failure.startsWith("paragraph-"))
                    crash();
            } else if (failure == "both") {
                crash();
            }
            if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_LIFECYCLE_COMPLETE")) {
                complete(token);
                continue;
            }
            const QString directory =
                QFileInfo(qEnvironmentVariable("SNOW_TEST_OCR_LIFECYCLE_MARKER")).absolutePath();
            std::thread([directory, token, complete]() {
                const auto finish =
                    QDir(directory).filePath(QStringLiteral("finish-%1").arg(token));
                while (!QFileInfo::exists(finish)) {
                    if (QFileInfo::exists(QDir(directory).filePath(QStringLiteral("crash")))) {
#ifdef Q_OS_WIN
                        TerminateProcess(GetCurrentProcess(), 0xc0000005);
#else
                        std::abort();
#endif
                    }
                    QThread::msleep(1);
                }
                complete(token);
            }).detach();
            std::fputs(
                "\xb8\xad error\n{\"event\":\"ocr.engine_ready\",\"fields\":{\"operation\":\"1\","
                "\"stage\":\"initialization\",\"backend\":\"cpu\",\"outcome\":\"succeeded\","
                "\"duration_ms\":7}}\n",
                stderr);
            std::fflush(stderr);
            QFile marker(qEnvironmentVariable("SNOW_TEST_OCR_LIFECYCLE_MARKER"));
            if (!marker.open(QIODevice::WriteOnly | QIODevice::Append))
                return 5;
            marker.write(QByteArray::number(token) + '\n');
        } else if (kind == kGroupParagraphs &&
                   qEnvironmentVariableIsSet("SNOW_TEST_OCR_PARAGRAPH_CHAIN")) {
            event("group " + QByteArray::number(token));
            if (failure.startsWith("paragraph-")) {
                QDataStream request(payload);
                request.setByteOrder(QDataStream::LittleEndian);
                quint32 length = 0;
                request >> length;
                const bool gpu = payload.at(4 + length) == 1;
                if (gpu && failure == "paragraph-disabled") {
                    // Hold backend selection until the command thread disables the device.
                    pendingParagraph = token;
                    continue;
                }
                if (gpu) {
                    if (failure == "paragraph-unreported") {
                        std::fprintf(
                            stderr,
                            "{\"event\":\"ocr.paragraph_started\",\"fields\":{"
                            "\"operation\":\"%s\",\"backend\":\"gpu\",\"outcome\":\"started\"}}\n",
                            QByteArray::number(token).constData());
                        std::fflush(stderr);
                    } else {
                        started(kind, failure == "paragraph-other-token" ? token + 1 : token, true);
                    }
                    crash();
                }
            }
            QByteArray grouped;
            QDataStream output(&grouped, QIODevice::WriteOnly);
            output.setByteOrder(QDataStream::LittleEndian);
            output << quint8(1) << quint32(2) << quint32(1) << quint32(0) << quint32(1)
                   << quint32(1);
            reply(kParagraphsComplete, token, grouped);
        } else if (kind == kShutdown) {
            if (qEnvironmentVariableIsSet("SNOW_TEST_OCR_LIFECYCLE_COMPLETE"))
                return 0;
            return QCoreApplication::exec();
        }
    }
}

namespace {
ScreenshotOcrRecognitionService::Options
initializeLifecycleFixture(const QTemporaryDir& directory) {
    using namespace snow_shot::diagnostics;
    const auto markerPath = directory.filePath(QStringLiteral("submitted"));
    qputenv("SNOW_TEST_OCR_LIFECYCLE_CHILD", "1");
    qputenv("SNOW_TEST_OCR_LIFECYCLE_MARKER", markerPath.toUtf8());
    DiagnosticsOptions logging;
    logging.directories = {
        QDir(QFileInfo(directory.path()).canonicalFilePath()).filePath(QStringLiteral("logs"))};
    logging.enableCrashCapture = false;
    logging.mirrorToConsole = false;
    auto& diagnostics = DiagnosticsService::instance();
    require(diagnostics.initialize(logging), "lifecycle diagnostics must initialize");
    ScreenshotOcrRecognitionService::Options options;
    options.processPath = QCoreApplication::applicationFilePath();
    options.detectorModelPath = options.processPath;
    options.recognizerModelPath = options.processPath;
    options.dictionaryPath = options.processPath;
    return options;
}

QByteArrayList lifecycleEvents() {
    QFile file(qEnvironmentVariable("SNOW_TEST_OCR_LIFECYCLE_MARKER") + QStringLiteral(".events"));
    if (!file.exists())
        return {};
    require(file.open(QIODevice::ReadOnly), "child lifecycle events must be readable");
    auto events = file.readAll().split('\n');
    events.removeAll(QByteArray());
    return events;
}

struct RecoveryScenario {
    using Service = ScreenshotOcrRecognitionService;

    RecoveryScenario(const Service::Options& options, const QByteArray& failure)
        : service(options) {
        qputenv("SNOW_TEST_OCR_CRASH_CASE", failure);
        QObject::connect(&service, &Service::switchedToCpuAfterGpuCrash, &service,
                         [this] { ++warnings; });
    }

    QByteArrayList events() const {
        return lifecycleEvents().mid(start);
    }

    QByteArrayList matching(const QByteArray& prefix) const {
        auto entries = events();
        entries.removeIf([&](const QByteArray& entry) { return !entry.startsWith(prefix); });
        return entries;
    }

    const qsizetype start = lifecycleEvents().size();
    int warnings = 0;
    Service service;
};
} // namespace

void ocrGpuRecoveryTests() {
    QTemporaryDir directory;
    require(directory.isValid(), "GPU recovery fixture directory must exist");
    auto options = initializeLifecycleFixture(directory);
    qputenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE", "1");
    options.hardwareAcceleration = true;
    QObject receiver;
    QImage image(8, 8, QImage::Format_RGBA8888);
    image.fill(Qt::white);
    const ScreenshotOcrRequest request{image, QRectF(0, 0, 8, 8)};
    for (const QByteArray failure : {"staged", "cancelled", "prepare"}) {
        const bool cancel = failure == "cancelled";
        RecoveryScenario scenario(options, failure);
        QList<int> completions;
        const auto submit = [&](int id) {
            return scenario.service.recognize(request, &receiver, [&, id](auto result) {
                require(result.error.isEmpty() && result.presentation,
                        "the replacement CPU process must produce a real result");
                completions.append(id);
            });
        };
        const auto first = submit(1);
        const auto second = submit(2);
        require(first && second, "both jobs must be accepted before the GPU crash");
        if (cancel) {
            require(waitUntil([&] { return scenario.matching("infer ").size() == 1; }),
                    "cancel while GPU inference is active");
            scenario.service.cancel(first);
        }
        const QList<int> expected = cancel ? QList<int>{2} : QList<int>{1, 2};
        require(
            waitUntil([&] { return completions == expected && scenario.service.processId() == 0; }),
            "GPU recovery must preserve completion order and skip cancelled jobs");
        const auto firstAttempt = "infer " + QByteArray::number(first);
        const auto secondAttempt = "infer " + QByteArray::number(second);
        QByteArrayList expectedAttempts;
        if (failure != "prepare")
            expectedAttempts.append(firstAttempt);
        if (!cancel)
            expectedAttempts.append(firstAttempt);
        expectedAttempts.append(secondAttempt);
        const auto log = scenario.events();
        require(scenario.matching("infer ") == expectedAttempts && scenario.warnings == 1 &&
                    log.count("start") == 2 && log.count("acceleration 01") == 1 &&
                    log.count("acceleration 00") == 1 &&
                    scenario.matching("prepare 000000").size() == 1 &&
                    scenario.service.runtimeConfiguration().hardwareAcceleration,
                "switch once to a fresh CPU worker without changing tokens or preferences");
        if (failure == "staged") {
            require(log.count("transfer " + QByteArray::number(second)) == 2,
                    "an image staged ahead must be transferred again to the new worker");
            scenario.service.suspendStorage();
            scenario.service.drainStorage();
            scenario.service.resumeStorage(options.cacheRoot);
            scenario.service.setHardwareAcceleration(false);
            auto config = scenario.service.runtimeConfiguration();
            config.hardwareAcceleration = true;
            config.residentProcess = config.modelHotStart = true;
            scenario.service.setRuntimeConfiguration(config);
            require(submit(3) && waitUntil([&] {
                        return completions == QList<int>{1, 2, 3} &&
                               scenario.matching("prepare 000000").size() == 3;
                    }) &&
                        scenario.warnings == 1 && scenario.events().count("acceleration 00") == 2,
                    "storage relocation and resident warm-up must preserve the CPU policy");
        }
    }

    {
        // An idle hot start has no request to requeue, but still needs a new CPU session.
        RecoveryScenario scenario(options, "prepare");
        auto config = scenario.service.runtimeConfiguration();
        config.residentProcess = config.modelHotStart = true;
        scenario.service.setRuntimeConfiguration(config);
        require(waitUntil([&] { return scenario.matching("prepare 000000").size() == 1; }) &&
                    scenario.warnings == 1 && scenario.matching("infer ").isEmpty(),
                "a GPU crash during idle warm-up must prepare a CPU worker without a fake job");
        bool finished = false;
        require(scenario.service.recognize(request, &receiver,
                                           [&](auto result) {
                                               finished =
                                                   result.error.isEmpty() && result.presentation;
                                           }) &&
                    waitUntil([&] { return finished; }) && scenario.events().count("start") == 2,
                "the next recognition must use the replacement warm CPU session");
    }
    for (const QByteArray failure : {"completed", "between"}) {
        RecoveryScenario scenario(options, failure);
        int completions = 0;
        require(scenario.service.recognize(
                    request, &receiver,
                    [&](auto result) {
                        require(result.error.isEmpty() && result.presentation,
                                "a complete reply must win over the subsequent crash");
                        ++completions;
                    }) != 0,
                "first recognition must be accepted");
        const int expected = failure == "between" ? 2 : 1;
        if (expected == 2) {
            require(scenario.service.recognize(request, &receiver,
                                               [&](auto result) {
                                                   require(
                                                       !result.error.isEmpty() && completions == 1,
                                                       "the next command has no confirmed backend");
                                                   ++completions;
                                               }) != 0,
                    "a second image must be staged while the first job runs");
        }
        require(waitUntil(
                    [&] { return completions == expected && scenario.service.processId() == 0; }) &&
                    scenario.warnings == 0 && scenario.matching("infer ").size() == expected,
                "a completed GPU command must never cause a subsequent crash to trigger recovery");
    }

    for (const QByteArray failure : {"cpu", "fallback", "prepare-fallback", "unreported", "legacy",
                                     "wrong-command", "invalid-transition", "nonzero", "both"}) {
        RecoveryScenario scenario(options, failure);
        int failures = 0;
        require(scenario.service.recognize(request, &receiver,
                                           [&](auto result) {
                                               require(
                                                   !result.error.isEmpty(),
                                                   "terminal worker failure must reach the caller");
                                               ++failures;
                                           }) &&
                    waitUntil([&] { return failures && scenario.service.processId() == 0; }),
                "a CPU crash or ordinary failure must terminate the job");
        const int retries = failure == "both" ? 1 : 0;
        require(failures == 1 && scenario.warnings == retries &&
                    scenario.events().count("start") == 1 + retries,
                "only a GPU crash may cause a single retry, even after device discovery");
    }

    qputenv("SNOW_TEST_OCR_PARAGRAPH_CHAIN", "1");
    options.paragraphModelPath = options.processPath;
    const QPolygonF line{{1, 1}, {7, 1}, {7, 3}, {1, 3}};
    const ScreenshotOcrParagraphRequest paragraph{
        image, request.canvasRect, {line, line.translated(0, 3)}};
    for (const QByteArray failure :
         {"paragraph-gpu", "paragraph-disabled", "paragraph-unreported", "paragraph-other-token"}) {
        RecoveryScenario scenario(options, failure);
        const bool retry = failure == "paragraph-gpu";
        if (failure == "paragraph-disabled") {
            // A GPU recognition session must not count as evidence for subsequent grouping.
            require(scenario.service.recognize(request, &receiver,
                                               [](auto result) {
                                                   require(result.error.isEmpty(),
                                                           "initial GPU recognition must succeed");
                                               }) != 0,
                    "recognition must precede the independently selected grouping backend");
        }
        int completions = 0;
        const auto token = scenario.service.groupParagraphs(paragraph, &receiver, [&](auto result) {
            require(result.error.isEmpty() == retry && result.groups.size() == (retry ? 2 : 0),
                    "only a confirmed GPU grouping crash can recover on CPU");
            ++completions;
        });
        require(token != 0, "paragraph grouping must be accepted");
        const auto attempt = "group " + QByteArray::number(token);
        if (failure == "paragraph-disabled") {
            require(waitUntil([&] { return scenario.events().contains(attempt); }),
                    "disable acceleration after dispatch but before backend selection");
            scenario.service.setHardwareAcceleration(false);
        }
        require(waitUntil([&] { return completions && scenario.service.processId() == 0; }) &&
                    completions == 1 && scenario.warnings == (retry ? 1 : 0) &&
                    scenario.events().count(attempt) == (retry ? 2 : 1),
                "grouping recovery must require GPU confirmation for the active token");
        if (failure == "paragraph-disabled") {
            qunsetenv("SNOW_TEST_OCR_CRASH_CASE");
            scenario.service.setHardwareAcceleration(true);
            bool grouped = false;
            require(scenario.service.groupParagraphs(paragraph, &receiver,
                                                     [&](auto result) {
                                                         grouped = result.error.isEmpty() &&
                                                                   result.groups.size() == 2;
                                                     }) &&
                        waitUntil([&] { return grouped && scenario.service.processId() == 0; }) &&
                        scenario.events().count("acceleration 01") == 2,
                    "a CPU grouping crash must leave acceleration available for the next worker");
        }
    }
    for (const auto& name :
         {QStringLiteral("ocr.gpu_initialization"), QStringLiteral("ocr.paragraph_started")}) {
        const auto records = recordsFor(name);
        require(records.size() == 1 &&
                    records.front().value(QStringLiteral("level")) == QStringLiteral("INFO"),
                "successful legacy GPU diagnostics must remain informational");
    }
    qunsetenv("SNOW_TEST_OCR_PARAGRAPH_CHAIN");
    qunsetenv("SNOW_TEST_OCR_CRASH_CASE");
    qunsetenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE");
    qunsetenv("SNOW_TEST_OCR_LIFECYCLE_CHILD");
    qunsetenv("SNOW_TEST_OCR_LIFECYCLE_MARKER");
    snow_shot::diagnostics::DiagnosticsService::instance().shutdown();
}

void ocrProcessLifecycleTests() {
    imageTransfersConvertDirectlyWithoutPublishingReady();
#ifdef Q_OS_MACOS
    allocatorPolicyAppliesOnlyToTheOcrChild();
#endif
    require(!ScreenshotOcrRuntimeConfiguration{}.hardwareAcceleration &&
                !ScreenshotOcrRecognitionService::Options{}.hardwareAcceleration,
            "hardware acceleration must default off in runtime and initial options");
    using namespace snow_shot::diagnostics;
    require(ScreenshotOcrRuntimeConfiguration{}.textDetectionProcessing ==
                    ScreenshotOcrTextDetectionProcessing::AccuracyFirst &&
                ScreenshotOcrRecognitionService::Options{}.textDetectionProcessing ==
                    ScreenshotOcrTextDetectionProcessing::AccuracyFirst,
            "OCR processing must default to accuracy first for runtime and initial options");
    require(
        screenshotOcrTextDetectionProcessingFromValue(QStringLiteral("speed_first")) ==
                ScreenshotOcrTextDetectionProcessing::SpeedFirst &&
            screenshotOcrTextDetectionProcessingFromValue(QStringLiteral("accuracy_first")) ==
                ScreenshotOcrTextDetectionProcessing::AccuracyFirst &&
            screenshotOcrTextDetectionProcessingFromValue(QString()) ==
                ScreenshotOcrTextDetectionProcessing::AccuracyFirst &&
            screenshotOcrTextDetectionProcessingFromValue(QStringLiteral("invalid")) ==
                ScreenshotOcrTextDetectionProcessing::AccuracyFirst,
        "OCR processing values must preserve the accuracy default for missing or invalid settings");
    QTemporaryDir directory;
    require(directory.isValid(), "lifecycle fixture directory must exist");
    const auto options = initializeLifecycleFixture(directory);
    const auto markerPath = qEnvironmentVariable("SNOW_TEST_OCR_LIFECYCLE_MARKER");
    auto& diagnostics = DiagnosticsService::instance();
    {
        QObject receiver;
        ScreenshotOcrRecognitionService service(options);
        QImage image(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        int completions = 0;
        auto submit = [&]() {
            return service.recognize(ScreenshotOcrRequest{image, QRectF(0, 0, 8, 8)}, &receiver,
                                     [&](ScreenshotOcrRecognitionResult result) {
                                         require(!result.error.isEmpty(),
                                                 "unexpected child death must fail inference");
                                         ++completions;
                                     });
        };
        auto submitted = [&](quint64 token) {
            QFile marker(markerPath);
            return marker.open(QIODevice::ReadOnly) &&
                   marker.readAll().split('\n').contains(QByteArray::number(token));
        };
        const auto first = submit();
        require(service.processId() == 0,
                "recognize must return before asynchronous process startup is delivered");
        require(first != 0 && waitUntil([&] { return submitted(first); }),
                "first inference must reach the controlled child");
        const auto transports =
            service.findChildren<QThread*>(QStringLiteral("snow-ocr-transport"));
        require(transports.size() == 1 && transports.front()->isRunning(),
                "an active OCR child must own exactly one running transport thread");
        require(
            waitUntil([&] { return !recordsFor(QStringLiteral("ocr.engine_ready")).isEmpty(); }),
            "worker stage events must be relayed as structured records");
        const auto stderrRecords = recordsFor(QStringLiteral("ocr.stderr"));
        require(stderrRecords.size() == 1 &&
                    stderrRecords.front().value(QStringLiteral("message")) ==
                        QString::fromUtf8("OCR [Error]: fragmented \xe4\xb8\xad error"),
                "stderr must preserve a UTF-8 error fragmented across pipe writes");
        const auto submittedFields = recordsFor(QStringLiteral("ocr.submitted"))
                                         .front()
                                         .value(QStringLiteral("fields"))
                                         .toObject();
        require(submittedFields.value(QStringLiteral("width")).toInt() == 8 &&
                    submittedFields.value(QStringLiteral("height")).toInt() == 8 &&
                    submittedFields.contains(QStringLiteral("queue_ms")) &&
                    submittedFields.contains(QStringLiteral("pending_count")),
                "submission logs must retain image geometry and queue context");
        const auto allocation = recordsFor(QStringLiteral("ocr.buffer_allocated"))
                                    .back()
                                    .value(QStringLiteral("fields"))
                                    .toObject();
        require(allocation.value(QStringLiteral("shared_memory_bytes")).toInteger() ==
                    8 * 8 * 4 + 32,
                "an 8x8 request must allocate one 288-byte slot, not four 4K slots");
        const qint64 original = service.processId();
        service.cancel(first);
        service.cancel(first);
        require(recordsFor(QStringLiteral("ocr.cancelled")).size() == 1,
                "repeated cancellation must produce one request cancellation record");
        const auto second = submit();
        require(second != 0 &&
                    waitUntil([&] { return submitted(second) && service.processId() != original; }),
                "a request queued during cancellation must reach a fresh child");
        require(completions == 0, "canceling one request must not fail its replacement");
        const auto exits = processExits();
        require(exits.size() == 1, "cancellation must record exactly one child exit");
        std::cout << QJsonDocument(exits.front()).toJson(QJsonDocument::Compact).constData()
                  << '\n';
        require(exits.front().value(QStringLiteral("level")) == QStringLiteral("INFO") &&
                    exits.front()
                            .value(QStringLiteral("fields"))
                            .toObject()
                            .value(QStringLiteral("outcome")) == QStringLiteral("cancelled"),
                "intentional OCR cancellation must not be reported as a crash");
        require(service.processId() != 0, "replacement child must be running");
        // Identical OS exit code, but no service cancellation: this remains an error.
        QFile crashMarker(directory.filePath(QStringLiteral("crash")));
        require(crashMarker.open(QIODevice::WriteOnly), "the child crash trigger must be writable");
        crashMarker.close();
        require(waitUntil([&] { return completions == 1; }),
                "unexpected child death must complete the pending request with an error");
        const auto failures = recordsFor(QStringLiteral("ocr.process_failed"));
        require(failures.size() == 1 &&
                    failures.front()
                            .value(QStringLiteral("fields"))
                            .toObject()
                            .value(QStringLiteral("stage")) == QStringLiteral("process_exit"),
                "unexpected child death must identify the failed process stage");
        const auto finished = recordsFor(QStringLiteral("ocr.finished"));
        require(!finished.isEmpty(), "process failure must retain request completion diagnostics");
        const auto failedFields = finished.back().value(QStringLiteral("fields")).toObject();
        require(failedFields.value(QStringLiteral("outcome")) == QStringLiteral("failed") &&
                    failedFields.value(QStringLiteral("child_pid")).toInteger() > 0 &&
                    failedFields.contains(QStringLiteral("queue_ms")) &&
                    failedFields.contains(QStringLiteral("worker_ms")),
                "process failure must preserve the affected request PID and timings");
        const auto allExits = processExits();
        require(allExits.size() == 2 &&
                    allExits.back().value(QStringLiteral("level")) == QStringLiteral("ERROR") &&
                    allExits.back()
                            .value(QStringLiteral("fields"))
                            .toObject()
                            .value(QStringLiteral("outcome")) == QStringLiteral("crashed"),
                "unrequested termination must remain observable as a crash");
        require(crashMarker.remove(), "remove the consumed crash trigger");
        auto transientReceiver = std::make_unique<QObject>();
        const auto cancelledByReceiver =
            service.recognize(ScreenshotOcrRequest{image, QRectF(0, 0, 8, 8)},
                              transientReceiver.get(), [&](ScreenshotOcrRecognitionResult) {
                                  require(false, "destroyed receivers must not receive completion");
                              });
        require(waitUntil([&] { return submitted(cancelledByReceiver); }),
                "receiver-owned inference must reach a restarted child");
        transientReceiver.reset();
        require(waitUntil([&] { return service.liveWorkerCount() == 0; }),
                "receiver destruction must retire its only child job");
        require(waitUntil([&] { return processExits().size() == 3; }),
                "receiver destruction must record its child exit");
        require(processExits()
                        .back()
                        .value(QStringLiteral("fields"))
                        .toObject()
                        .value(QStringLiteral("outcome")) == QStringLiteral("cancelled"),
                "receiver destruction must use expected cancellation semantics");
        const auto third = submit();
        require(third != 0 && waitUntil([&] { return submitted(third); }),
                "recognition must be restartable after an unexpected child exit");
        // The controlled child ignores graceful shutdown, exercising the
        // destructor's forced-stop fallback without model-dependent timing.
    }
    const auto finalExits = processExits();
    require(finalExits.size() == 4 &&
                finalExits.back().value(QStringLiteral("level")) == QStringLiteral("INFO") &&
                finalExits.back()
                        .value(QStringLiteral("fields"))
                        .toObject()
                        .value(QStringLiteral("outcome")) == QStringLiteral("shutdown"),
            "forced service shutdown must be recorded as expected termination");
    qputenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE", "1");
    {
        ScreenshotOcrRecognitionService service(options);
        QObject receiver;
        QList<int> completed;
        const auto submitImage = [&](int edge) {
            // RGB input exercises worker-side conversion as well as mapping growth.
            QImage image(edge, edge, QImage::Format_RGB888);
            image.fill(Qt::white);
            require(service.recognize(
                        ScreenshotOcrRequest{image, QRectF(0, 0, edge, edge)}, &receiver,
                        [&, edge](ScreenshotOcrRecognitionResult result) {
                            require(QThread::currentThread() == receiver.thread(),
                                    "completion must return to the receiver's application thread");
                            require(result.error.isEmpty() && result.presentation != nullptr,
                                    "small and larger queued images must both complete");
                            completed.append(edge);
                        }) != 0,
                    "growth fixture request must be accepted");
        };
        const auto initialStarts = recordsFor(QStringLiteral("ocr.process_started")).size();
        submitImage(8);
        submitImage(32);
        submitImage(16);
        require(waitUntil([&] { return completed.size() == 3 && service.processId() == 0; }),
                "queued growth must drain and release the child without losing requests");
        require(completed == QList<int>({8, 32, 16}),
                "buffer growth must preserve FIFO order for equal-priority requests");
        const auto starts = recordsFor(QStringLiteral("ocr.process_started"));
        require(starts.size() == initialStarts + 1,
                "all queued image sizes must share one process");
        const auto fields = recordsFor(QStringLiteral("ocr.buffer_allocated"))
                                .back()
                                .value(QStringLiteral("fields"))
                                .toObject();
        require(fields.value(QStringLiteral("shared_memory_bytes")).toInteger() == 32 * 32 * 4 + 32,
                "replacement mapping must fit the largest queued image exactly");
        require(waitUntil([&] {
                    return service.findChildren<QThread*>(QStringLiteral("snow-ocr-transport"))
                        .isEmpty();
                }),
                "nonresident idle OCR must release its transport thread");
        submitImage(8);
        require(waitUntil([&] { return completed.size() == 4 && service.processId() == 0; }),
                "OCR must restart after its transport thread has retired");
        require(recordsFor(QStringLiteral("ocr.process_started")).size() == initialStarts + 2,
                "recognition after idle must create exactly one replacement child");
        require(waitUntil([&] {
                    return service.findChildren<QThread*>(QStringLiteral("snow-ocr-transport"))
                        .isEmpty();
                }),
                "a restarted nonresident transport must also retire at idle");
    }
    const auto countEvent = [&](const QByteArray& prefix) {
        int count = 0;
        for (const auto& event : lifecycleEvents())
            if (event.startsWith(prefix))
                ++count;
        return count;
    };
    {
        qputenv("SNOW_TEST_OCR_GPU_READY", "1");
        QObject receiver;
        ScreenshotOcrRecognitionService service(options);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.residentProcess = true;
        configuration.modelHotStart = true;
        configuration.hardwareAcceleration = true;
        const int initialLoads = countEvent("prepare ");
        const int initialConfigurations = countEvent("acceleration 01");
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return countEvent("prepare ") == initialLoads + 1; }),
                "pending GPU discovery must not block model hot start");
        require(countEvent("acceleration 01") == initialConfigurations + 1,
                "acceleration preference must be sent before session preparation");
        QImage image(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        bool completed = false;
        require(service.recognize({image, QRectF(0, 0, 8, 8)}, &receiver,
                                  [&](ScreenshotOcrRecognitionResult result) {
                                      require(result.error.isEmpty(),
                                              "pending GPU must allow CPU recognition");
                                      completed = true;
                                  }) != 0,
                "acceleration request must be accepted");
        require(waitUntil([&] { return completed && countEvent("prepare ") == initialLoads + 2; }),
                "recognition and idle reset must finish before GPU discovery completes");
        const auto pid = service.processId();
        QFile gate(directory.filePath(QStringLiteral("gpu-ready")));
        require(gate.open(QIODevice::WriteOnly), "GPU completion gate must open");
        gate.close();
        require(waitUntil([&] { return countEvent("prepare ") == initialLoads + 3; }),
                "completed GPU discovery must promote the idle resident session");
        require(service.processId() == pid, "GPU promotion must reuse the worker");
        QByteArray lastPrepare;
        for (const auto& event : lifecycleEvents())
            if (event.startsWith("prepare "))
                lastPrepare = event;
        require(lastPrepare.startsWith("prepare 000001"),
                "session configuration must carry enabled acceleration");
        service.setHardwareAcceleration(false);
        require(waitUntil([&] { return countEvent("prepare ") == initialLoads + 4; }),
                "disabling acceleration must rebuild the idle session");
        for (const auto& event : lifecycleEvents())
            if (event.startsWith("prepare "))
                lastPrepare = event;
        require(lastPrepare.startsWith("prepare 000000") && service.processId() == pid,
                "disabling acceleration must select CPU without replacing the worker");
        qunsetenv("SNOW_TEST_OCR_GPU_READY");
        QFile::remove(gate.fileName());
    }
    const auto touch = [&](const QString& name) {
        QFile file(directory.filePath(name));
        require(file.open(QIODevice::WriteOnly), "lifecycle control file must be writable");
    };
    for (const auto [resident, hot] :
         {std::pair{false, false}, std::pair{false, true}, std::pair{true, false}}) {
        // An initializer that never finishes must not change residency or retain a child.
        qputenv("SNOW_TEST_OCR_GPU_READY", "1");
        ScreenshotOcrRecognitionService service(options);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.hardwareAcceleration = true;
        configuration.residentProcess = resident;
        configuration.modelHotStart = hot;
        service.setRuntimeConfiguration(configuration);
        QObject receiver;
        QImage image(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        bool completed = false;
        service.recognize({image, QRectF(0, 0, 8, 8)}, &receiver,
                          [&](ScreenshotOcrRecognitionResult result) {
                              require(result.error.isEmpty(), "pending GPU must allow CPU work");
                              completed = true;
                          });
        require(waitUntil([&] { return completed && (resident || service.processId() == 0); }),
                "pending GPU must preserve cold, saved-hot, and resident-only behavior");
        configuration.residentProcess = false;
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return service.processId() == 0; }),
                "shutdown must not wait for pending GPU initialization");
        qunsetenv("SNOW_TEST_OCR_GPU_READY");
    }
    {
        const int initialStarts = countEvent("start");
        const int initialLoads = countEvent("prepare ");
        const int initialTransfers = countEvent("transfer ");
        const int initialBuffers = countEvent("attach ");
        const int initialReleases = countEvent("release");
        ScreenshotOcrRecognitionService service(options);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.modelHotStart = true;
        service.setRuntimeConfiguration(configuration);
        QCoreApplication::processEvents();
        require(service.processId() == 0, "saved hot start cannot activate residency");
        configuration.residentProcess = true;
        configuration.modelHotStart = false;
        service.setRuntimeConfiguration(configuration);
        require(service.processId() == 0, "resident settings must return before startup");
        require(waitUntil([&] { return countEvent("start") == initialStarts + 1; }),
                "resident mode must start without a request");
        const auto pid = service.processId();
        require(waitUntil([&] { return service.processId() != 0; }),
                "resident PID must become visible");
        require(countEvent("prepare ") == initialLoads && countEvent("attach ") == initialBuffers,
                "resident startup must not load a model or create a buffer");
        configuration.modelHotStart = true;
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return countEvent("prepare ") == initialLoads + 1; }),
                "hot start must load a session");
        require(countEvent("transfer ") == initialTransfers &&
                    countEvent("attach ") == initialBuffers,
                "warm-up must have no image or transfer buffer");
        QObject receiver;
        int completed = 0;
        const auto submit = [&]() {
            QImage image(8, 8, QImage::Format_RGBA8888);
            image.fill(Qt::white);
            return service.recognize(
                {image, QRectF(0, 0, 8, 8)}, &receiver, [&](ScreenshotOcrRecognitionResult result) {
                    require(result.error.isEmpty(), "resident recognition must succeed");
                    ++completed;
                });
        };
        require(submit() != 0, "hot recognition must be accepted");
        require(
            waitUntil([&] { return completed == 1 && countEvent("prepare ") == initialLoads + 2; }),
            "idle hot mode must replace the inference-used session with a fresh session");
        require(countEvent("attach ") == initialBuffers + 1 &&
                    countEvent("transfer ") == initialTransfers + 1,
                "one real recognition must perform exactly one transfer");
        const auto warmedPid = service.processId();
        require(pid == 0 || pid == warmedPid, "warm-up must preserve process identity");
        const auto before = lifecycleEvents();
        int detachIndex = -1, lastPrepare = -1;
        for (int i = 0; i < before.size(); ++i) {
            if (before[i] == "detach")
                detachIndex = i;
            if (before[i].startsWith("prepare "))
                lastPrepare = i;
        }
        require(detachIndex >= 0 && detachIndex < lastPrepare &&
                    countEvent("release") == initialReleases,
                "hot reset must detach the image mapping and preserve compiled models");
        require(before.at(lastPrepare).startsWith("prepare 0000"),
                "default warm session must send the reserved byte and accuracy-first processing");
        configuration.textDetectionProcessing = ScreenshotOcrTextDetectionProcessing::SpeedFirst;
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return countEvent("prepare ") == initialLoads + 3; }),
                "processing change must rebuild the idle warm session");
        require(countEvent("release") == initialReleases + 1,
                "configuration changes must release the previous model session before loading");
        QByteArray latestPrepare;
        for (const auto& event : lifecycleEvents()) {
            if (event.startsWith("prepare "))
                latestPrepare = event;
        }
        require(latestPrepare.startsWith("prepare 0001") && service.processId() == warmedPid,
                "speed-first processing must reach the existing worker");
        service.setTextDetectionProcessing(ScreenshotOcrTextDetectionProcessing::SpeedFirst);
        QCoreApplication::processEvents();
        require(countEvent("prepare ") == initialLoads + 3,
                "reapplying the selected processing mode must preserve the existing warm session");
        configuration.textDetectionProcessing = ScreenshotOcrTextDetectionProcessing::AccuracyFirst;
        service.setTextDetectionProcessing(configuration.textDetectionProcessing);
        require(waitUntil([&] { return countEvent("prepare ") == initialLoads + 4; }),
                "restoring accuracy first must rebuild the warm session");
        for (const auto& event : lifecycleEvents()) {
            if (event.startsWith("prepare "))
                latestPrepare = event;
        }
        require(latestPrepare.startsWith("prepare 0000") && service.processId() == warmedPid,
                "accuracy-first processing must be restored without replacing the worker");
        configuration.modelHotStart = false;
        const int released = countEvent("release");
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return countEvent("release") == released + 1; }),
                "hot-off must release its warm session");
        const int loads = countEvent("prepare ");
        require(submit() != 0, "resident-only recognition must be accepted");
        require(waitUntil([&] { return completed == 2 && countEvent("release") == released + 2; }),
                "resident-only recognition must release its model at idle");
        require(countEvent("prepare ") == loads + 1 && service.processId() == warmedPid,
                "resident-only must load once for recognition and retain the process");
        configuration.residentProcess = false;
        configuration.modelHotStart = true;
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return service.processId() == 0; }),
                "resident-off must exit even with saved hot start");
    }
    qunsetenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE");
    {
        // Hold real child responses, so transfer growth overlaps an active inference.
        ScreenshotOcrRecognitionService service(options);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.residentProcess = true;
        configuration.modelHotStart = true;
        service.setRuntimeConfiguration(configuration);
        QObject receiver;
        QList<int> completed;
        const int initialLoads = countEvent("prepare ");
        const int initialInference = countEvent("infer ");
        const int initialTransfers = countEvent("transfer ");
        const auto submit = [&](int edge, ScreenshotOcrRequestPriority priority) {
            QImage image(edge, edge, QImage::Format_RGBA8888);
            image.fill(Qt::white);
            return service.recognize({image, QRectF(0, 0, edge, edge), priority}, &receiver,
                                     [&, edge](ScreenshotOcrRecognitionResult result) {
                                         require(result.error.isEmpty(),
                                                 "controlled resident request must succeed");
                                         completed.append(edge);
                                     });
        };
        const auto first = submit(8, ScreenshotOcrRequestPriority::Interactive);
        require(waitUntil([&] { return countEvent("infer ") == initialInference + 1; }),
                "held inference must begin");
        const auto pid = service.processId();
        const auto second = submit(32, ScreenshotOcrRequestPriority::Prefetch);
        const auto third = submit(16, ScreenshotOcrRequestPriority::Interactive);
        require(waitUntil([&] { return countEvent("transfer ") == initialTransfers + 2; }),
                "a larger next image must transfer while inference is in flight");
        require(countEvent("infer ") == initialInference + 1 && service.processId() == pid,
                "buffer growth must neither start another inference nor replace the process");
        require(lifecycleEvents().contains("attach 4128"),
                "growth must use exactly the largest pending image capacity");
        configuration.modelType = ScreenshotOcrModelType::Medium;
        configuration.textDetectionProcessing = ScreenshotOcrTextDetectionProcessing::SpeedFirst;
        configuration.hardwareAcceleration = true;
        service.setRuntimeConfiguration(configuration);
        service.cancel(first);
        require(service.processId() == pid, "resident cancellation must preserve its child");
        touch(QStringLiteral("finish-%1").arg(first));
        require(waitUntil([&] { return countEvent("infer ") == initialInference + 2; }),
                "queued prefetch must execute second");
        require(completed.isEmpty(), "canceled inference must not deliver its result");
        require(
            countEvent("prepare ") == initialLoads + 2,
            "queued inference must load the latest configuration after the old inference drains");
        QByteArray latestPrepare;
        for (const auto& event : lifecycleEvents()) {
            if (event.startsWith("prepare "))
                latestPrepare = event;
        }
        require(
            latestPrepare.startsWith("prepare 000101"),
            "pending recognition must use the new processing mode after active inference drains");
        touch(QStringLiteral("finish-%1").arg(second));
        require(waitUntil([&] {
                    return completed == QList<int>({32}) &&
                           countEvent("infer ") == initialInference + 3;
                }),
                "mixed priorities must preserve strict FIFO");
        configuration.residentProcess = false;
        configuration.hardwareAcceleration = false;
        service.setRuntimeConfiguration(configuration);
        require(service.processId() == pid, "resident-off must let outstanding inference finish");
        touch(QStringLiteral("finish-%1").arg(third));
        require(waitUntil(
                    [&] { return completed == QList<int>({32, 16}) && service.processId() == 0; }),
                "resident-off must drain and exit without failing requests");
        for (const auto token : {first, second, third})
            QFile::remove(directory.filePath(QStringLiteral("finish-%1").arg(token)));
    }
    qputenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE", "1");
    {
        // Failing the queue head must not deliver its error to the job that replaces it.
        auto missingModel = options;
        missingModel.paragraphModelPath = directory.filePath(QStringLiteral("missing.onnx"));
        ScreenshotOcrRecognitionService service(missingModel);
        QObject receiver;
        QImage image(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        const QRectF canvas(0, 0, 8, 8);
        const QPolygonF line{{1, 1}, {7, 1}, {7, 3}, {1, 3}};
        int completions = 0;
        require(service.groupParagraphs({image, canvas, {line, line.translated(0, 3)}}, &receiver,
                                        [&](auto result) {
                                            require(!result.error.isEmpty() && completions == 0,
                                                    "only grouping must fail for a missing model");
                                            ++completions;
                                        }) &&
                    service.recognize({image, canvas}, &receiver,
                                      [&](auto result) {
                                          require(
                                              result.error.isEmpty() && completions == 1,
                                              "the queued recognition must keep its own result");
                                          ++completions;
                                      }) &&
                    waitUntil([&] { return completions == 2 && service.processId() == 0; }),
                "a missing paragraph model must not corrupt the pending queue");
    }
    {
        qputenv("SNOW_TEST_OCR_PARAGRAPH_CHAIN", "1");
        QSemaphore entered, resume;
        auto chainOptions = options;
        chainOptions.paragraphModelPath = chainOptions.processPath;
        chainOptions.beforeLocalRender = [&]() {
            entered.release();
            require(resume.tryAcquire(1, 5000), "paragraph-chain barrier must be released");
        };
        const qsizetype initialStarts = recordsFor(QStringLiteral("ocr.process_started")).size();
        const qsizetype initialExits = processExits().size();
        ScreenshotOcrRecognitionService service(chainOptions);
        QObject receiver;
        QImage image(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        bool paragraphCompleted = false;
        ScreenshotOcrRequest request;
        request.image = image;
        request.canvasRect = QRectF(0, 0, 8, 8);
        request.retainProcessThroughCompletion = true;
        require(service.recognize(
                    request, &receiver,
                    [&](ScreenshotOcrRecognitionResult result) {
                        require(result.error.isEmpty() && result.presentation &&
                                    result.presentation->lines.size() == 2,
                                "the OCR completion must expose lines before paragraph grouping");
                        QVector<QPolygonF> quads;
                        for (const auto& line : result.presentation->lines)
                            quads.push_back(line.quad);
                        require(service.groupParagraphs(
                                    {image, QRectF(0, 0, 8, 8), quads}, &receiver,
                                    [&](ScreenshotOcrParagraphResult grouped) {
                                        require(grouped.error.isEmpty() &&
                                                    grouped.groups.size() == 2,
                                                "the follow-up paragraph request must complete");
                                        paragraphCompleted = true;
                                    }) != 0,
                                "the OCR callback must enqueue paragraph grouping");
                    }) != 0,
                "the nonresident paragraph-chain OCR request must be accepted");
        require(waitUntil([&] { return entered.available() == 1; }),
                "OCR result preparation must pause before its completion callback");
        const qint64 childPid = service.processId();
        require(childPid != 0, "the OCR worker must remain available during local preparation");
        QElapsedTimer reconcileWindow;
        reconcileWindow.start();
        require(waitUntil([&] { return reconcileWindow.elapsed() >= 50; }),
                "the idle reconciliation must run while local preparation is paused");
        require(service.processId() == childPid && processExits().size() == initialExits &&
                    recordsFor(QStringLiteral("ocr.process_started")).size() == initialStarts + 1,
                "local result preparation must hold the same worker for its callback follow-up");
        resume.release();
        require(waitUntil([&] { return paragraphCompleted && service.processId() == 0; }),
                "paragraph grouping must finish before the nonresident worker exits");
        require(recordsFor(QStringLiteral("ocr.process_started")).size() == initialStarts + 1 &&
                    processExits().size() == initialExits + 1 && countEvent("group ") == 1,
                "OCR and paragraph grouping must share one child-process lifetime");
        qunsetenv("SNOW_TEST_OCR_PARAGRAPH_CHAIN");
    }
    {
        auto crashOptions = options;
        crashOptions.retryTimeUnitMilliseconds = 20;
        ScreenshotOcrRecognitionService service(crashOptions);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.residentProcess = true;
        configuration.modelHotStart = true;
        const int starts = countEvent("start");
        service.setRuntimeConfiguration(configuration);
        require(waitUntil(
                    [&] { return countEvent("start") == starts + 1 && service.processId() != 0; }),
                "crash fixture must start resident child");
        touch(QStringLiteral("crash"));
        require(waitUntil(
                    [&] { return countEvent("start") == starts + 3 && service.processId() == 0; }),
                "three unexpected exits must suspend background residency");
        QFile::remove(directory.filePath(QStringLiteral("crash")));
        QObject receiver;
        QImage image(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        bool prefetched = false;
        service.recognize({image, QRectF(0, 0, 8, 8), ScreenshotOcrRequestPriority::Prefetch},
                          &receiver, [&](ScreenshotOcrRecognitionResult result) {
                              require(result.error.isEmpty(),
                                      "automatic prefetch must still work on demand");
                              prefetched = true;
                          });
        require(waitUntil([&] { return prefetched && service.processId() == 0; }),
                "automatic prefetch must not re-arm suspended residency");
        int completed = 0;
        require(service.recognize({image, QRectF(0, 0, 8, 8)}, &receiver,
                                  [&](ScreenshotOcrRecognitionResult result) {
                                      require(result.error.isEmpty(),
                                              "user retry after crash suspension must succeed");
                                      ++completed;
                                  }) != 0,
                "user retry must be accepted");
        require(waitUntil([&] { return completed == 1 && service.processId() != 0; }),
                "user recognition must re-arm residency after crash backoff");
    }
    {
        QSemaphore entered, resume;
        auto renderOptions = options;
        renderOptions.beforeLocalRender = [&]() {
            entered.release();
            require(resume.tryAcquire(1, 5000), "ordered-render barrier must be released");
        };
        ScreenshotOcrRecognitionService service(renderOptions);
        QObject receiver;
        QList<int> completed;
        auto image = QImage(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        ScreenshotOcrRequest first{image, QRectF(0, 0, 8, 8)};
        first.rendering = ScreenshotOcrRendering::TextAndBackground;
        const int inferences = countEvent("infer ");
        service.recognize(first, &receiver, [&](ScreenshotOcrRecognitionResult result) {
            require(result.error.isEmpty(), "rendered recognition must succeed");
            completed.append(1);
        });
        QImage oversized(3840, 2161, QImage::Format_RGBA8888);
        service.recognize({oversized, QRectF(0, 0, 3840, 2161)}, &receiver,
                          [&](ScreenshotOcrRecognitionResult result) {
                              require(!result.error.isEmpty(),
                                      "an oversized recognition must fail");
                              completed.append(2);
                          });
        service.recognize({image, QRectF(0, 0, 8, 8)}, &receiver,
                          [&](ScreenshotOcrRecognitionResult result) {
                              require(result.error.isEmpty(), "following recognition must succeed");
                              completed.append(3);
                          });
        require(waitUntil([&] {
                    return entered.available() == 1 && countEvent("infer ") == inferences + 2 &&
                           service.processId() == 0;
                }),
                "local rendering must not retain the OCR process or block the next inference");
        require(completed.isEmpty(), "a later result must wait for the earlier rendered result");
        require(snow_shot::runtime::RuntimeActivityTracker::shared().snapshot().activeCount > 0,
                "local OCR rendering must protect memory after its child process exits");
        resume.release();
        require(waitUntil([&] { return completed == QList<int>({1, 2, 3}); }),
                "rendering must preserve callback submission order");
    }
    {
        const int loads = countEvent("prepare ");
        const int buffers = countEvent("attach ");
        auto delayedOptions = options;
        delayedOptions.retryTimeUnitMilliseconds = 10;
        delayedOptions.processPath = directory.filePath(QStringLiteral("later-worker.exe"));
        ScreenshotOcrRecognitionService service(delayedOptions);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.residentProcess = true;
        service.setRuntimeConfiguration(configuration);
        QCoreApplication::processEvents();
        require(service.processId() == 0 && !service.modelFilesReady(),
                "missing resources must postpone resident startup without blocking the caller");
        require(QFile::copy(QCoreApplication::applicationFilePath(), delayedOptions.processPath),
                "delayed runtime fixture must become available");
        require(
            waitUntil([&] { return service.processId() != 0; }),
            "background retries must automatically start the process when resources become ready");
        require(countEvent("prepare ") == loads && countEvent("attach ") == buffers,
                "deferred resident-only activation must not warm a model or allocate pixels");
    }
    {
        const int loads = countEvent("prepare ");
        const int transfers = countEvent("transfer ");
        ScreenshotOcrRecognitionService service(options);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.residentProcess = configuration.modelHotStart = true;
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return countEvent("prepare ") == loads + 1; }),
                "cancellation fixture must warm");
        QObject receiver;
        auto image = QImage(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        const auto token = service.recognize(
            {image, QRectF(0, 0, 8, 8)}, &receiver, [](ScreenshotOcrRecognitionResult) {
                require(false, "canceled queued request must not deliver");
            });
        service.cancel(token);
        require(waitUntil([&] { return countEvent("prepare ") == loads + 2; }),
                "even a canceled recognition cycle must leave a newly created warm session");
        require(countEvent("transfer ") == transfers,
                "queued cancellation must not transfer an image");
    }
    qputenv("SNOW_TEST_OCR_PREPARE_HOLD", "1");
    {
        const int loads = countEvent("prepare ");
        const int releases = countEvent("release");
        const int transfers = countEvent("transfer ");
        ScreenshotOcrRecognitionService service(options);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.residentProcess = configuration.modelHotStart = true;
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return countEvent("prepare ") == loads + 1; }),
                "held background warm-up must begin");
        const auto pid = service.processId();
        configuration.modelHotStart = false;
        service.setRuntimeConfiguration(configuration);
        touch(QStringLiteral("prepared-1"));
        require(waitUntil([&] { return countEvent("release") == releases + 1; }),
                "disabling hot start during loading must discard the completed warm session");
        require(countEvent("transfer ") == transfers && countEvent("prepare ") == loads + 1 &&
                    service.processId() == pid,
                "obsolete warm-up must neither infer nor relaunch nor create another session");
        QFile::remove(directory.filePath(QStringLiteral("prepared-1")));
    }
    qunsetenv("SNOW_TEST_OCR_PREPARE_HOLD");
    qputenv("SNOW_TEST_OCR_PREPARE_FAIL", "1");
    {
        const int loads = countEvent("prepare ");
        ScreenshotOcrRecognitionService service(options);
        ScreenshotOcrRuntimeConfiguration configuration;
        configuration.residentProcess = configuration.modelHotStart = true;
        service.setRuntimeConfiguration(configuration);
        require(waitUntil([&] { return countEvent("prepare ") == loads + 1; }),
                "background warm-up failure fixture must load");
        // Process pending background responses before initiating foreground recognition.
        QCoreApplication::processEvents();
        QObject receiver;
        auto image = QImage(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        int failed = 0;
        service.recognize({image, QRectF(0, 0, 8, 8)}, &receiver,
                          [&](ScreenshotOcrRecognitionResult result) {
                              require(!result.error.isEmpty(),
                                      "foreground session failure must reach its request");
                              ++failed;
                          });
        require(waitUntil([&] { return failed == 1; }),
                "only an actual recognition must expose session failure");
        require(
            service.processId() != 0 &&
                service.assetStatus().phase != ScreenshotOcrAssetPhase::Failed,
            "warm-up failure must preserve resident process and independent resource readiness");
    }
    qunsetenv("SNOW_TEST_OCR_PREPARE_FAIL");
    qunsetenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE");
    {
        qputenv("SNOW_TEST_OCR_OLD_PROTOCOL", "1");
        const auto initialExits = processExits().size();
        ScreenshotOcrRecognitionService service(options);
        QObject receiver;
        QImage image(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        bool rejected = false;
        service.recognize(
            {image, QRectF(0, 0, 8, 8)}, &receiver,
            [&](ScreenshotOcrRecognitionResult result) { rejected = !result.error.isEmpty(); });
        require(waitUntil([&] { return rejected; }),
                "protocol 7 workers must be rejected explicitly");
        require(waitUntil([&] { return processExits().size() == initialExits + 1; }),
                "retiring an incompatible worker must retain its final exit");
        const auto fields = processExits().back().value(QStringLiteral("fields")).toObject();
        require(fields.value(QStringLiteral("outcome")) == QStringLiteral("failed") &&
                    fields.value(QStringLiteral("reason")) == QStringLiteral("failure_cleanup"),
                "tearing down a failed protocol must record a failure cleanup");
        qunsetenv("SNOW_TEST_OCR_OLD_PROTOCOL");
    }
    qputenv("SNOW_TEST_OCR_TEXT_COLOR", "1");
    qputenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE", "1");
    for (const auto rendering : {ScreenshotOcrRendering::None, ScreenshotOcrRendering::Text,
                                 ScreenshotOcrRendering::TextAndBackground}) {
        ScreenshotOcrRecognitionService service(options);
        QObject receiver;
        QImage image(400, 70, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        const QColor ink(20, 80, 200);
        {
            QPainter painter(&image);
            for (int x = 24; x < 376; x += 11)
                painter.fillRect(QRect(x, 23, 3, 18), ink);
        }
        const qint64 imageKey = image.cacheKey();
        ScreenshotOcrRequest request{image, QRectF(100, 200, 200, 35)};
        request.rendering = rendering;
        bool completed = false;
        require(service.recognize(
                    request, &receiver,
                    [&](ScreenshotOcrRecognitionResult result) {
                        require(result.error.isEmpty() && result.presentation &&
                                    result.presentation->lines.size() == 1 &&
                                    result.presentation->lines[0].text == u"Colored" &&
                                    result.presentation->lines[0].quad.boundingRect() ==
                                        QRectF(110, 210, 180, 12),
                                "all rendering modes preserve text and scaled canvas geometry");
                        const auto color = result.presentation->lines[0].sourceTextColor;
                        require(rendering == ScreenshotOcrRendering::None ? !color.isValid()
                                                                          : color == ink,
                                "only copy-only recognition skips sampling the source ink");
                        require(result.filteredImage.isNull() != request.rendersBackground(),
                                "color preparation must preserve filtered-image request policy");
                        require(QThread::currentThread() == QCoreApplication::instance()->thread(),
                                "color-prepared OCR completion must return to the owner thread");
                        completed = true;
                    }) != 0 &&
                    waitUntil([&] { return completed; }),
                "the deterministic color recognition fixture must complete");
        require(image.cacheKey() == imageKey,
                "worker color preparation must preserve source pixels");
    }
    qunsetenv("SNOW_TEST_OCR_TEXT_COLOR");
    qunsetenv("SNOW_TEST_OCR_LIFECYCLE_COMPLETE");
    struct EarlyExit {
        int code;
        bool fatal = false;
        bool signaled = false;
        bool noDump = false;
    };
    const EarlyExit earlyExits[] = {
        {0},
        {42},
        {42, true},
#ifdef Q_OS_UNIX
        {SIGKILL, false, true},
#elif defined(Q_OS_WIN)
        {static_cast<int>(0xffff7001u), false, false, true},
#endif
    };
    for (const auto [code, fatal, signaled, noDump] : earlyExits) {
        qputenv("SNOW_TEST_OCR_EARLY_EXIT", QByteArray::number(code));
        if (fatal)
            qputenv("SNOW_TEST_OCR_FATAL_EXIT", "1");
        if (signaled)
            qputenv("SNOW_TEST_OCR_SIGNAL_EXIT", "1");
        const auto initialExits = processExits().size();
        const auto failureEvent = QStringLiteral("ocr.process_failed");
        const auto captureEvent = QStringLiteral("ocr.crash_capture");
        const auto fatalEvent = QStringLiteral("ocr.process_fatal");
        const auto stderrEvent = QStringLiteral("ocr.stderr");
        const auto oversizedEvent = QStringLiteral("ocr.stderr_oversized");
        const auto initialFailures = recordsFor(failureEvent).size();
        const auto initialCapture = recordsFor(captureEvent).size();
        const auto initialFatal = recordsFor(fatalEvent).size();
        const auto initialStderr = recordsFor(stderrEvent).size();
        const auto initialOversized = recordsFor(oversizedEvent).size();
        ScreenshotOcrRecognitionService service(options);
        QObject receiver;
        QImage image(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        bool failed = false;
        require(service.recognize({image, QRectF(0, 0, 8, 8)}, &receiver,
                                  [&](auto result) { failed = !result.error.isEmpty(); }) != 0 &&
                    waitUntil([&] { return failed; }),
                "a worker that exits before its handshake must fail recognition");
        const auto exits = processExits();
        require(exits.size() == initialExits + 1, "each worker exit must be logged once");
        const auto exit = exits.back();
        const auto fields = exit.value(QStringLiteral("fields")).toObject();
        const auto pid = fields.value(QStringLiteral("child_pid")).toInteger();
        const auto outcome = signaled          ? QStringLiteral("terminated")
                             : fatal || noDump ? QStringLiteral("crashed")
                             : code == 0       ? QStringLiteral("unexpected_exit")
                                               : QStringLiteral("failed");
        require(exit.value(QStringLiteral("level")) == (fatal || signaled || noDump
                                                            ? QStringLiteral("ERROR")
                                                            : QStringLiteral("WARN")) &&
                    fields.value(QStringLiteral("status")) ==
                        (signaled ? QStringLiteral("crash_exit") : QStringLiteral("normal_exit")) &&
                    fields.value(QStringLiteral("exit_code")).toInt(-1) == code &&
                    fields.value(QStringLiteral("outcome")) == outcome && pid > 0 &&
                    !fields.value(QStringLiteral("version")).toString().isEmpty(),
                "unexpected exits must retain severity, native status, exit code and identity");
        if (signaled) {
            require(fields.value(QStringLiteral("exit_signal")).toInt() == code,
                    "a forced OCR termination preserves the native signal");
            qunsetenv("SNOW_TEST_OCR_SIGNAL_EXIT");
        }
        if (noDump)
            require(fields.value(QStringLiteral("native_exit_reason")) ==
                        QStringLiteral("crashpad_no_dump"),
                    "a failed Crashpad dump preserves its exit reason");
        const auto failures = recordsFor(failureEvent);
        require(failures.size() == initialFailures + 1 &&
                    failures.back()
                            .value(QStringLiteral("fields"))
                            .toObject()
                            .value(QStringLiteral("status")) == QStringLiteral("starting"),
                "an early exit must indicate that the worker was still starting");
        const auto captures = recordsFor(captureEvent);
        const auto fatals = recordsFor(fatalEvent);
        require(captures.size() == initialCapture + 1 &&
                    fatals.size() == initialFatal + (fatal ? 1 : 0),
                "the worker must relay each diagnostic marker once");
        const auto capture = captures.back().value(QStringLiteral("fields")).toObject();
        require(capture.value(QStringLiteral("status")) == QStringLiteral("failed") &&
                    capture.value(QStringLiteral("child_pid")).toInteger() == pid,
                "capture registration failure must be correlated with the child exit");
        if (fatal) {
            const auto marker = fatals.back().value(QStringLiteral("fields")).toObject();
            require(marker.value(QStringLiteral("reason")) == QStringLiteral("cpp.terminate") &&
                        marker.value(QStringLiteral("child_pid")).toInteger() == pid,
                    "a final fatal marker without a newline must survive a normal-status exit");
            require(recordsFor(stderrEvent).size() == initialStderr &&
                        recordsFor(oversizedEvent).size() == initialOversized + 1,
                    "an oversized diagnostic line must be discarded before relaying later lines");
            qunsetenv("SNOW_TEST_OCR_FATAL_EXIT");
        }
    }
    qunsetenv("SNOW_TEST_OCR_EARLY_EXIT");
    {
        qputenv("SNOW_TEST_OCR_CLOSE_INPUT", "1");
        const auto failureEvent = QStringLiteral("ocr.process_failed");
        const auto initialFailures = recordsFor(failureEvent).size();
        ScreenshotOcrRecognitionService service(options);
        QObject receiver;
        QImage image(8, 8, QImage::Format_RGBA8888);
        image.fill(Qt::white);
        bool failed = false;
        require(service.recognize({image, QRectF(0, 0, 8, 8)}, &receiver,
                                  [&](auto result) { failed = !result.error.isEmpty(); }) != 0 &&
                    waitUntil([&] { return failed; }),
                "a broken command pipe must fail pending recognition");
        const auto failures = recordsFor(failureEvent);
        require(failures.size() == initialFailures + 1,
                "the broken pipe must produce one process failure");
        const auto fields = failures.back().value(QStringLiteral("fields")).toObject();
        require(fields.value(QStringLiteral("stage")) == QStringLiteral("write_error") &&
                    fields.value(QStringLiteral("status")) == QStringLiteral("ready") &&
                    !failures.back().value(QStringLiteral("message")).toString().isEmpty(),
                "the command pipe failure must preserve the stage and operating system error");
        qunsetenv("SNOW_TEST_OCR_CLOSE_INPUT");
    }
    processStartFailuresRetainSystemError();
    diagnostics.shutdown();
    qunsetenv("SNOW_TEST_OCR_LIFECYCLE_CHILD");
    qunsetenv("SNOW_TEST_OCR_LIFECYCLE_MARKER");
}
