#include "snow_shot/presentation/screenshotocrassets.h"
#include "../src/presentation/ocr/screenshotocrprotocol.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QSemaphore>
#include <QSet>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <cstdlib>
#include <atomic>
#include <functional>
#include <iostream>
#ifdef Q_OS_WIN
#include <Windows.h>
#endif

#include <mz.h>
#include <mz_strm.h>
#include <mz_strm_mem.h>
#include <mz_zip.h>
#include <mz_zip_rw.h>

namespace {
#if defined(Q_OS_WIN) && defined(Q_PROCESSOR_ARM_64)
const QString kWindowsPlatform = QStringLiteral("windows-arm64");
#else
const QString kWindowsPlatform = QStringLiteral("windows-x64");
#endif
const QString kCurrentRuntimeVersion =
    QString::fromLatin1(snow_shot::ocr::protocol::kRuntimeVersion);
const QString kWindowsWorkerName =
    QStringLiteral("snow-ocr-process-%1-%2.exe").arg(kCurrentRuntimeVersion, kWindowsPlatform);
const QString kWindowsArchiveName =
    QStringLiteral("snow-ocr-runtime-%1-%2.zip").arg(kCurrentRuntimeVersion, kWindowsPlatform);
#ifdef Q_OS_MACOS
const QString kWorkerName = QStringLiteral("snow-ocr-process");
#if defined(Q_PROCESSOR_ARM_64)
const QString kMacPlatform = QStringLiteral("macos-arm64");
const QString kOtherMacPlatform = QStringLiteral("macos-x64");
const QByteArray kMacHeader = QByteArray::fromHex("cffaedfe0c000001") + QByteArray(24, '\0');
const QByteArray kOtherMacHeader = QByteArray::fromHex("cffaedfe07000001") + QByteArray(24, '\0');
#else
const QString kMacPlatform = QStringLiteral("macos-x64");
const QString kOtherMacPlatform = QStringLiteral("macos-arm64");
const QByteArray kMacHeader = QByteArray::fromHex("cffaedfe07000001") + QByteArray(24, '\0');
const QByteArray kOtherMacHeader = QByteArray::fromHex("cffaedfe0c000001") + QByteArray(24, '\0');
#endif
#endif
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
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

QJsonObject assetFile(const QString& name, const QByteArray& contents, const QString& url = {}) {
    QJsonObject result{
        {QStringLiteral("name"), name},
        {QStringLiteral("size"), contents.size()},
        {QStringLiteral("sha256"),
         QString::fromLatin1(
             QCryptographicHash::hash(contents, QCryptographicHash::Sha256).toHex())}};
    if (!url.isEmpty())
        result.insert(QStringLiteral("url"), url);
    return result;
}

void writeFixture(const QString& path, const QByteArray& contents) {
    require(QDir().mkpath(QFileInfo(path).dir().absolutePath()),
            "OCR asset fixture directory should be writable");
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate),
            "OCR asset fixture should be writable");
    require(file.write(contents) == contents.size(), "OCR asset fixture write should complete");
}

void changeFixtureContentsWithoutResizing(const QString& path) {
    QFile file(path);
    require(file.open(QIODevice::ReadOnly), "the content-change fixture should be readable");
    QByteArray contents = file.readAll();
    file.close();
    require(!contents.isEmpty(), "the content-change fixture must not be empty");
    contents.back() = char(contents.back() ^ 1);
    writeFixture(path, contents);
}

void writeInstalledSmallModelFixture(const QString& root) {
    const QDir model(QDir(root).filePath(QStringLiteral("models/ppocrv6-small-463ea9f")));
    writeFixture(model.filePath(QStringLiteral("PP-OCRv6_det_small.onnx")), "detector");
    writeFixture(model.filePath(QStringLiteral("PP-OCRv6_rec_small.onnx")), "recognizer");
    writeFixture(model.filePath(QStringLiteral("ppocrv6_dict.txt")), "dictionary");
    writeFixture(model.filePath(QStringLiteral(".complete.json")),
                 R"({"schema":1,"component":"ppocrv6-small-463ea9f"})");
}

void writeAssetManifest(const QString& root, bool completePayload,
                        const QString& version = kCurrentRuntimeVersion) {
    const QByteArray process("process");
    const QByteArray runtimeManifest("runtime");
    const QByteArray detector("detector");
    const QByteArray recognizer("recognizer");
    const QByteArray dictionary("dictionary");
    const QString workerName =
        QStringLiteral("snow-ocr-process-%1-%2.exe").arg(version, kWindowsPlatform);
    const QString archiveName =
        QStringLiteral("snow-ocr-runtime-%1-%2.zip").arg(version, kWindowsPlatform);
    const QString runtimeDirectory =
        QDir(root).filePath(QStringLiteral("runtimes/%1/%2").arg(version, kWindowsPlatform));
    if (completePayload) {
        writeFixture(QDir(runtimeDirectory).filePath(workerName), process);
        writeFixture(QDir(runtimeDirectory).filePath(QStringLiteral("runtime-manifest.json")),
                     runtimeManifest);
        writeFixture(QDir(runtimeDirectory).filePath(QStringLiteral(".complete.json")),
                     QJsonDocument(QJsonObject{{QStringLiteral("schema"), 1},
                                               {QStringLiteral("component"), version}})
                         .toJson());
        writeInstalledSmallModelFixture(root);
    }
    const QJsonArray runtimeFiles{
        assetFile(workerName, process),
        assetFile(QStringLiteral("runtime-manifest.json"), runtimeManifest)};
    const auto model = [](const QString& type, const QString& id, const QString& detectorName,
                          const QByteArray& detectorContents, const QString& recognizerName,
                          const QByteArray& recognizerContents, const QString& dictionaryName,
                          const QByteArray& dictionaryContents) {
        return QJsonObject{
            {QStringLiteral("type"), type},
            {QStringLiteral("id"), id},
            {QStringLiteral("detector"), detectorName},
            {QStringLiteral("recognizer"), recognizerName},
            {QStringLiteral("dictionary"), dictionaryName},
            {QStringLiteral("files"),
             QJsonArray{
                 assetFile(detectorName, detectorContents,
                           QStringLiteral("https://example.invalid/") + detectorName),
                 assetFile(recognizerName, recognizerContents,
                           QStringLiteral("https://example.invalid/") + recognizerName),
                 assetFile(dictionaryName, dictionaryContents,
                           QStringLiteral("https://example.invalid/") + dictionaryName),
             }},
        };
    };
    const QByteArray archive("archive");
    QJsonObject manifest{
        {QStringLiteral("schema"), 2},
        {QStringLiteral("default_model"), QStringLiteral("small")},
        {QStringLiteral("runtime"),
         QJsonObject{
             {QStringLiteral("version"), version},
             {QStringLiteral("platform"), kWindowsPlatform},
             {QStringLiteral("archive"),
              assetFile(archiveName, archive, QStringLiteral("https://example.invalid/runtime"))},
             {QStringLiteral("files"), runtimeFiles}}},
        {QStringLiteral("models"),
         QJsonArray{
             model(QStringLiteral("extra_small"), QStringLiteral("ppocrv6-tiny-cd609a1"),
                   QStringLiteral("PP-OCRv6_det_tiny.onnx"), QByteArray("tiny-detector"),
                   QStringLiteral("PP-OCRv6_rec_tiny.onnx"), QByteArray("tiny-recognizer"),
                   QStringLiteral("ppocrv6_tiny_dict.txt"), QByteArray("tiny-dictionary")),
             model(QStringLiteral("small"), QStringLiteral("ppocrv6-small-463ea9f"),
                   QStringLiteral("PP-OCRv6_det_small.onnx"), detector,
                   QStringLiteral("PP-OCRv6_rec_small.onnx"), recognizer,
                   QStringLiteral("ppocrv6_dict.txt"), dictionary),
             model(QStringLiteral("medium"), QStringLiteral("ppocrv6-medium-f5063c6"),
                   QStringLiteral("PP-OCRv6_det_medium.onnx"), QByteArray("medium-detector"),
                   QStringLiteral("PP-OCRv6_rec_medium.onnx"), QByteArray("medium-recognizer"),
                   QStringLiteral("ppocrv6_dict.txt"), dictionary),
             model(QStringLiteral("russian_v5"), QStringLiteral("ppocrv5-eslav-bdfaaff"),
                   QStringLiteral("PP-OCRv6_det_small.onnx"), detector,
                   QStringLiteral("eslav_PP-OCRv5_mobile_rec.onnx"), QByteArray("eslav-recognizer"),
                   QStringLiteral("ppocrv5_eslav_dict.txt"), QByteArray("eslav-dictionary")),
             model(QStringLiteral("korean_v5"), QStringLiteral("ppocrv5-korean-6ec2f5c"),
                   QStringLiteral("PP-OCRv6_det_small.onnx"), detector,
                   QStringLiteral("korean_PP-OCRv5_mobile_rec.onnx"),
                   QByteArray("korean-recognizer"), QStringLiteral("ppocrv5_korean_dict.txt"),
                   QByteArray("korean-dictionary")),
         }}};
#ifdef Q_OS_MACOS
    const QByteArray macProcess = kMacHeader + process;
    writeFixture(QDir(root).filePath(kWorkerName), macProcess);
    require(QFile::setPermissions(QDir(root).filePath(kWorkerName), QFileDevice::ReadOwner |
                                                                        QFileDevice::WriteOwner |
                                                                        QFileDevice::ExeOwner),
            "the fixture worker must have execute permission");
    manifest.insert(QStringLiteral("schema"), 3);
    manifest.insert(
        QStringLiteral("runtime"),
        QJsonObject{{QStringLiteral("version"), version},
                    {QStringLiteral("platform"), kMacPlatform},
                    {QStringLiteral("delivery"), QStringLiteral("bundled")},
                    {QStringLiteral("protocol"), 8},
                    {QStringLiteral("executable"), kWorkerName},
                    {QStringLiteral("files"), QJsonArray{assetFile(kWorkerName, macProcess)}}});
#endif
    writeFixture(QDir(root).filePath(QStringLiteral("asset-manifest.json")),
                 QJsonDocument(manifest).toJson(QJsonDocument::Compact));
}

QByteArray modelFixtureContents(const QString& name) {
    if (name == QStringLiteral("PP-OCRv6_det_tiny.onnx"))
        return QByteArray("tiny-detector");
    if (name == QStringLiteral("PP-OCRv6_rec_tiny.onnx"))
        return QByteArray("tiny-recognizer");
    if (name == QStringLiteral("ppocrv6_tiny_dict.txt"))
        return QByteArray("tiny-dictionary");
    if (name == QStringLiteral("PP-OCRv6_det_small.onnx"))
        return QByteArray("detector");
    if (name == QStringLiteral("PP-OCRv6_rec_small.onnx"))
        return QByteArray("recognizer");
    if (name == QStringLiteral("PP-OCRv6_det_medium.onnx"))
        return QByteArray("medium-detector");
    if (name == QStringLiteral("PP-OCRv6_rec_medium.onnx"))
        return QByteArray("medium-recognizer");
    if (name == QStringLiteral("ppocrv6_dict.txt"))
        return QByteArray("dictionary");
    if (name == QStringLiteral("eslav_PP-OCRv5_mobile_rec.onnx"))
        return QByteArray("eslav-recognizer");
    if (name == QStringLiteral("ppocrv5_eslav_dict.txt"))
        return QByteArray("eslav-dictionary");
    if (name == QStringLiteral("korean_PP-OCRv5_mobile_rec.onnx"))
        return QByteArray("korean-recognizer");
    if (name == QStringLiteral("ppocrv5_korean_dict.txt"))
        return QByteArray("korean-dictionary");
    return {};
}

bool writeDownloadedModelFixture(const QString& destination, QString* error) {
    const QByteArray contents = modelFixtureContents(QFileInfo(destination).fileName());
    if (contents.isEmpty()) {
        *error = QStringLiteral("unexpected fixture download");
        return false;
    }
    writeFixture(destination, contents);
    return true;
}

// Builds the runtime archive in memory so the fixture itself never depends on
// path encoding choices made by the production archive reader.
[[maybe_unused]] QByteArray buildRuntimeArchiveBytes() {
    const QList<QPair<QString, QByteArray>> entries{
        {kWindowsWorkerName, QByteArray("process")},
        {QStringLiteral("runtime-manifest.json"), QByteArray("runtime")},
    };
    void* stream = mz_stream_mem_create();
    require(stream != nullptr, "the fixture memory stream must be created");
    mz_stream_mem_set_grow_size(stream, 64 * 1024);
    require(mz_stream_mem_open(stream, nullptr, MZ_OPEN_MODE_CREATE) == MZ_OK,
            "the fixture memory stream must open");
    void* writer = mz_zip_writer_create();
    require(writer != nullptr, "the fixture archive writer must be created");
    require(mz_zip_writer_open(writer, stream, 0) == MZ_OK, "the fixture archive writer must open");
    for (const auto& entry : entries) {
        const QByteArray name = entry.first.toUtf8();
        mz_zip_file info{};
        info.filename = name.constData();
        info.compression_method = MZ_COMPRESS_METHOD_DEFLATE;
        require(mz_zip_writer_add_buffer(writer, entry.second.constData(),
                                         static_cast<int32_t>(entry.second.size()), &info) == MZ_OK,
                "the fixture archive entry must be written");
    }
    require(mz_zip_writer_close(writer) == MZ_OK, "the fixture archive must close");
    const void* buffer = nullptr;
    require(mz_stream_mem_get_buffer(stream, &buffer) == MZ_OK && buffer != nullptr,
            "the fixture archive buffer must be readable");
    int32_t length = 0;
    mz_stream_mem_get_buffer_length(stream, &length);
    const QByteArray archive(static_cast<const char*>(buffer), length);
    mz_zip_writer_delete(&writer);
    mz_stream_mem_close(stream);
    mz_stream_mem_delete(&stream);
    return archive;
}

void paragraphAssetsAreIndependent() {
    QTemporaryDir offline, cache;
    writeAssetManifest(offline.path(), true);
    const QString manifestPath =
        QDir(offline.path()).filePath(QStringLiteral("asset-manifest.json"));
    QFile file(manifestPath);
    require(file.open(QIODevice::ReadOnly), "read paragraph fixture manifest");
    auto manifest = QJsonDocument::fromJson(file.readAll()).object();
    file.close();
    const QString modelId = QStringLiteral("line2para-1-2-956253e");
    const QString modelName = QStringLiteral("line2para_1_2-epoch12-signed-1.625.onnx");
    const auto modelFile = assetFile(modelName, QByteArray("paragraph"),
                                     QStringLiteral("https://example.invalid/paragraph"));
    manifest.insert(QStringLiteral("paragraph_model"),
                    QJsonObject{{QStringLiteral("id"), modelId},
                                {QStringLiteral("files"), QJsonArray{modelFile}}});
    writeFixture(manifestPath, QJsonDocument(manifest).toJson());
    const QDir legacyModel(cache.filePath(QStringLiteral("models/line2para-1-c8cede9")));
    writeFixture(legacyModel.filePath(QStringLiteral("line2para_1.onnx")), "old-model");
    writeFixture(legacyModel.filePath(QStringLiteral(".complete.json")),
                 R"({"schema":1,"component":"line2para-1-c8cede9"})");
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.cacheRoot = cache.path();
    int downloads = 0;
    options.downloadOverride = [&](const QString& url, const QString& path, QString*) {
        ++downloads;
        require(url.endsWith(QStringLiteral("/paragraph")),
                "grouping downloads only paragraph weights");
        writeFixture(path, "paragraph");
        return true;
    };
    {
        ScreenshotOcrAssets recognition(options);
        bool ready = false;
        QObject::connect(&recognition, &ScreenshotOcrAssets::ready, &recognition,
                         [&](const auto& result) { ready = result.valid(); });
        recognition.prepare();
        require(waitUntil([&] { return ready; }, 5000) && downloads == 0,
                "ordinary OCR never acquires paragraph weights");
    }
    // Remove OCR weights: grouping needs only the independently available runtime.
    const QDir model(QDir(offline.path()).filePath(QStringLiteral("models/ppocrv6-small-463ea9f")));
    require(QFile::remove(model.filePath(QStringLiteral("PP-OCRv6_det_small.onnx"))),
            "remove detector fixture");
    options.paragraphGrouping = true;
    ScreenshotOcrAssets paragraph(options);
    int ready = 0;
    QObject::connect(&paragraph, &ScreenshotOcrAssets::ready, &paragraph, [&](const auto& result) {
        require(result.valid() && result.detectorModelPath.isEmpty() && result.modelId == modelId &&
                    result.paragraphModelPath.endsWith(
                        QStringLiteral("/%1/%2").arg(modelId, modelName)),
                "paragraph resolution selects the new model independently of OCR and old caches");
        ++ready;
    });
    paragraph.prepare();
    require(waitUntil([&] { return ready == 1; }, 5000) && downloads == 1,
            "lazy paragraph acquisition");
    paragraph.prepare();
    require(waitUntil([&] { return ready == 2; }, 5000) && downloads == 1,
            "verified paragraph cache reuse");
    for (const bool corrupt : {false, true}) {
        QTemporaryDir failedCache;
        options.cacheRoot = failedCache.path();
        int attempts = 0;
        options.downloadOverride = [&](const QString&, const QString& path, QString* error) {
            ++attempts;
            if (corrupt) {
                writeFixture(path, "incorrect");
                return true;
            }
            *error = QStringLiteral("unavailable");
            return false;
        };
        ScreenshotOcrAssets unavailable(options);
        bool failed = false;
        QObject::connect(&unavailable, &ScreenshotOcrAssets::failed, &unavailable,
                         [&] { failed = true; });
        QObject::connect(&unavailable, &ScreenshotOcrAssets::ready, &unavailable, [&](const auto&) {
            require(false, "invalid paragraph weights rejected");
        });
        unavailable.prepare();
        require(waitUntil([&] { return failed; }, 5000) && attempts == 1,
                "paragraph acquisition fails directly without automatic retry");
        require(!QFileInfo::exists(
                    QDir(failedCache.path())
                        .filePath(QStringLiteral("models/%1/.complete.json").arg(modelId))),
                "failed paragraph downloads never become a usable cache");
    }
}

void validOfflineAssetsAreSelectedWithoutNetwork() {
    QTemporaryDir offline;
    QTemporaryDir cache;
    require(offline.isValid() && cache.isValid(), "temporary OCR asset roots should be available");
    writeAssetManifest(offline.path(), true);
    int downloads = 0;
    bool ready = false;
    bool failed = false;
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.cacheRoot = cache.path();
    options.downloadOverride = [&](const QString&, const QString&, QString*) {
        ++downloads;
        return false;
    };
    ScreenshotOcrAssets assets(options);
    QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                     [&](const ScreenshotOcrResolvedAssets& result) {
#ifdef Q_OS_WIN
                         require(QFileInfo(result.processPath).fileName() == kWindowsWorkerName,
                                 "resolved OCR worker must match the compiled Windows platform");
#endif
                         ready = result.offline && result.valid();
                     });
    QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets, [&] { failed = true; });
    assets.prepare();
    require(waitUntil([&]() { return ready || failed; }, 5'000),
            "offline OCR asset validation should complete");
    require(ready && !failed, "a complete offline payload should be selected");
    require(downloads == 0, "valid offline OCR assets must not use the network");
}

void installedAssetsUseLightweightChecks() {
    for (const bool cached : {false, true}) {
        for (const auto& mutation :
             {QStringLiteral("contents"), QStringLiteral("missing"), QStringLiteral("size"),
              QStringLiteral("directory"), QStringLiteral("link"), QStringLiteral("marker"),
              QStringLiteral("component"), QStringLiteral("schema")}) {
            QTemporaryDir offline;
            QTemporaryDir cache;
            require(offline.isValid() && cache.isValid(),
                    "temporary installed OCR roots should be available");
            writeAssetManifest(offline.path(), !cached);
            if (cached)
                writeAssetManifest(cache.path(), true);
            const QString payloadRoot = cached ? cache.path() : offline.path();
            const QDir model(
                QDir(payloadRoot).filePath(QStringLiteral("models/ppocrv6-small-463ea9f")));
            // Changed content with unchanged sizes must pass startup checks for every
            // model role and runtime file. Keep the macOS executable header intact.
            for (const auto& name :
                 {QStringLiteral("PP-OCRv6_det_small.onnx"),
                  QStringLiteral("PP-OCRv6_rec_small.onnx"), QStringLiteral("ppocrv6_dict.txt")})
                changeFixtureContentsWithoutResizing(model.filePath(name));
#ifdef Q_OS_MACOS
            changeFixtureContentsWithoutResizing(QDir(offline.path()).filePath(kWorkerName));
#else
            const QDir runtime(QDir(payloadRoot)
                                   .filePath(QStringLiteral("runtimes/%1/%2")
                                                 .arg(kCurrentRuntimeVersion, kWindowsPlatform)));
            changeFixtureContentsWithoutResizing(runtime.filePath(kWindowsWorkerName));
            changeFixtureContentsWithoutResizing(
                runtime.filePath(QStringLiteral("runtime-manifest.json")));
#endif
            const QString detector = model.filePath(QStringLiteral("PP-OCRv6_det_small.onnx"));
            const QString marker = model.filePath(QStringLiteral(".complete.json"));
            if (mutation == QStringLiteral("missing")) {
                require(QFile::remove(detector), "the detector fixture should be removable");
            } else if (mutation == QStringLiteral("size")) {
                writeFixture(detector, "short");
            } else if (mutation == QStringLiteral("directory")) {
                require(QFile::remove(detector) && QDir().mkpath(detector),
                        "a directory should replace the detector fixture");
            } else if (mutation == QStringLiteral("link")) {
                const QString target = model.filePath(QStringLiteral("linked-detector"));
                require(QFile::rename(detector, target) && QFile::link(target, detector),
                        "a link should replace the detector fixture");
            } else if (mutation == QStringLiteral("marker")) {
                require(QFile::remove(marker), "the completion marker should be removable");
            } else if (mutation == QStringLiteral("component")) {
                writeFixture(marker, R"({"schema":1,"component":"wrong-model"})");
            } else if (mutation == QStringLiteral("schema")) {
                writeFixture(marker, R"({"schema":2,"component":"ppocrv6-small-463ea9f"})");
            }

            ScreenshotOcrAssets::Options options;
            options.offlineRoot = offline.path();
            options.bundledRuntimeRoot = offline.path();
            options.cacheRoot = cache.path();
            std::atomic<int> downloads = 0;
            options.downloadOverride = [&](const QString&, const QString&, QString* error) {
                ++downloads;
                *error = QStringLiteral("fixture download stopped");
                return false;
            };
            ScreenshotOcrAssets assets(options);
            bool ready = false, failed = false;
            QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                             [&](const ScreenshotOcrResolvedAssets& result) {
                                 require(result.valid() && result.offline == !cached,
                                         "startup should resolve the selected installed payload");
                                 ready = true;
                             });
            QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets,
                             [&] { failed = true; });
            assets.prepare();
            require(waitUntil([&] { return ready || failed; }, 5'000),
                    "installed OCR metadata validation should complete");
            if (mutation == QStringLiteral("contents")) {
                require(ready && !failed && downloads == 0,
                        "startup must reuse same-size installed files without hashing contents");
            } else {
                require(failed && !ready && downloads == 1,
                        "invalid installed metadata must trigger acquisition instead of reuse");
            }
        }
    }
}

void downloadedModelsStillRequireMatchingHashes() {
    for (const auto& corruptName :
         {QStringLiteral("PP-OCRv6_det_small.onnx"), QStringLiteral("PP-OCRv6_rec_small.onnx"),
          QStringLiteral("ppocrv6_dict.txt")}) {
        QTemporaryDir offline;
        QTemporaryDir cache;
        require(offline.isValid() && cache.isValid(),
                "temporary OCR download integrity roots should be available");
        writeAssetManifest(offline.path(), false);
        ScreenshotOcrAssets::Options options;
        options.offlineRoot = offline.path();
        options.bundledRuntimeRoot = offline.path();
        options.cacheRoot = cache.path();
        options.downloadOverride = [&](const QString&, const QString& destination, QString* error) {
            if (!writeDownloadedModelFixture(destination, error))
                return false;
            if (QFileInfo(destination).fileName() == corruptName)
                changeFixtureContentsWithoutResizing(destination);
            return true;
        };
        ScreenshotOcrAssets assets(options);
        bool ready = false;
        QString failure;
        QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                         [&](const ScreenshotOcrResolvedAssets&) { ready = true; });
        QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets,
                         [&](const ScreenshotOcrAssetFailure& error) { failure = error.detail; });
        assets.prepare();
        require(waitUntil([&] { return ready || !failure.isEmpty(); }, 5'000),
                "downloaded model hash validation should complete");
        require(!ready && failure.contains(QStringLiteral("invalid SHA-256")),
                "same-size corruption in any downloaded model role must fail SHA-256 validation");
        require(!QDir(cache.path()).exists(QStringLiteral("models/ppocrv6-small-463ea9f")) &&
                    QDir(QDir(cache.path()).filePath(QStringLiteral(".staging")))
                        .entryList(QDir::NoDotAndDotDot | QDir::AllEntries)
                        .isEmpty(),
                "corrupt downloaded models must never be published or retain staging files");
    }
}

void acquiredRuntimeStillRequiresMatchingHashes() {
#ifdef Q_OS_WIN
    for (const auto& stage :
         {QStringLiteral("archive"), QStringLiteral("entry"), QStringLiteral("override")}) {
        QTemporaryDir offline;
        QTemporaryDir cache;
        require(offline.isValid() && cache.isValid(),
                "temporary OCR runtime integrity roots should be available");
        writeAssetManifest(offline.path(), false);
        // Runtime integrity must reach the runtime phase without first publishing unrelated models.
        writeInstalledSmallModelFixture(offline.path());
        const QByteArray archive = buildRuntimeArchiveBytes();
        const QString manifestPath =
            QDir(offline.path()).filePath(QStringLiteral("asset-manifest.json"));
        QFile input(manifestPath);
        require(input.open(QIODevice::ReadOnly), "the runtime fixture manifest should open");
        auto manifest = QJsonDocument::fromJson(input.readAll()).object();
        input.close();
        auto runtime = manifest.value(QStringLiteral("runtime")).toObject();
        runtime.insert(QStringLiteral("archive"),
                       assetFile(kWindowsArchiveName, archive,
                                 QStringLiteral("https://example.invalid/runtime")));
        if (stage == QStringLiteral("entry")) {
            auto files = runtime.value(QStringLiteral("files")).toArray();
            files.replace(0, assetFile(kWindowsWorkerName, QByteArray("Process")));
            runtime.insert(QStringLiteral("files"), files);
        }
        manifest.insert(QStringLiteral("runtime"), runtime);
        writeFixture(manifestPath, QJsonDocument(manifest).toJson(QJsonDocument::Compact));
        ScreenshotOcrAssets::Options options;
        options.offlineRoot = offline.path();
        options.cacheRoot = cache.path();
        std::atomic<int> runtimeDownloads = 0;
        std::atomic<int> unexpectedModelDownloads = 0;
        options.downloadOverride = [&](const QString& url, const QString& destination,
                                       QString* error) {
            if (url != QStringLiteral("https://example.invalid/runtime")) {
                ++unexpectedModelDownloads;
                *error = QStringLiteral("the runtime fixture must reuse its installed model");
                return false;
            }
            ++runtimeDownloads;
            writeFixture(destination, archive);
            if (stage == QStringLiteral("archive"))
                changeFixtureContentsWithoutResizing(destination);
            return true;
        };
        if (stage == QStringLiteral("override")) {
            options.extractOverride = [](const QString&, const QString& destination, QString*) {
                writeFixture(QDir(destination).filePath(kWindowsWorkerName), "Process");
                writeFixture(QDir(destination).filePath(QStringLiteral("runtime-manifest.json")),
                             "runtime");
                return true;
            };
        }
        ScreenshotOcrAssets assets(options);
        bool ready = false;
        QString failure;
        QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                         [&](const ScreenshotOcrResolvedAssets&) { ready = true; });
        QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets,
                         [&](const ScreenshotOcrAssetFailure& error) { failure = error.detail; });
        assets.prepare();
        require(waitUntil([&] { return ready || !failure.isEmpty(); }, 5'000),
                "runtime acquisition integrity validation should complete");
        if (ready || !failure.contains(QStringLiteral("invalid SHA-256")) ||
            runtimeDownloads != 1 || unexpectedModelDownloads != 0) {
            std::cerr << "runtime integrity stage=" << stage.toStdString() << " ready=" << ready
                      << " runtime downloads=" << runtimeDownloads
                      << " model downloads=" << unexpectedModelDownloads
                      << " failure=" << failure.toStdString() << '\n';
        }
        require(runtimeDownloads == 1 && unexpectedModelDownloads == 0,
                "runtime integrity must acquire only the runtime and reuse the installed model");
        require(!ready && failure.contains(QStringLiteral("invalid SHA-256")),
                "runtime archives, extracted entries, and staged overrides must match SHA-256");
        require(!QDir(cache.path())
                        .exists(QStringLiteral("runtimes/%1/%2/.complete.json")
                                    .arg(kCurrentRuntimeVersion, kWindowsPlatform)) &&
                    QDir(QDir(cache.path()).filePath(QStringLiteral(".staging")))
                        .entryList(QDir::NoDotAndDotDot | QDir::AllEntries)
                        .isEmpty(),
                "corrupt runtimes must never be published or retain staging files");
    }
#endif
}

void incompleteOfflineAssetsFallBackToOnlineAcquisition() {
    QTemporaryDir offline;
    QTemporaryDir cache;
    require(offline.isValid() && cache.isValid(),
            "temporary OCR fallback roots should be available");
    writeAssetManifest(offline.path(), false);
    int downloads = 0;
    bool finished = false;
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.cacheRoot = cache.path();
    options.downloadOverride = [&](const QString&, const QString&, QString* error) {
        ++downloads;
        *error = QStringLiteral("fixture download stopped");
        return false;
    };
    ScreenshotOcrAssets assets(options);
    QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets, [&] { finished = true; });
    assets.prepare();
    require(waitUntil([&]() { return finished; }, 5'000),
            "invalid offline OCR assets should attempt online acquisition");
    require(downloads == 1, "incomplete offline assets must enter online acquisition once");
}

void everyModelMapsToItsOwnFilesAndCachesAreRetained(const QString& version) {
    QTemporaryDir offline;
    QTemporaryDir cache;
    require(offline.isValid() && cache.isValid(), "temporary OCR model roots should be available");
    writeAssetManifest(offline.path(), true, version);
    writeFixture(
        QDir(cache.path()).filePath(QStringLiteral("models/ppocrv5-small-7b2a75a/retained")),
        "old model");
    writeFixture(QDir(cache.path()).filePath(QStringLiteral("runtimes/1.0.10/retained")),
                 "old runtime");
    QSet<QString> downloads;
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.cacheRoot = cache.path();
    options.modelType = ScreenshotOcrModelType::Medium;
    options.downloadOverride = [&](const QString&, const QString& destination, QString* error) {
        downloads.insert(QFileInfo(destination).fileName());
        return writeDownloadedModelFixture(destination, error);
    };
    ScreenshotOcrAssets assets(options);
    ScreenshotOcrResolvedAssets resolved;
    int readyCount = 0;
    int failureCount = 0;
    QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                     [&](const ScreenshotOcrResolvedAssets& result) {
                         resolved = result;
                         ++readyCount;
                     });
    QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets, [&] { ++failureCount; });
    assets.prepare(false);
    require(waitUntil([&] { return failureCount == 1; }, 5'000) && downloads.isEmpty() &&
                !QDir(cache.path()).exists(QStringLiteral(".staging")),
            "checking an uncached model does not download assets or alter the cache");
    assets.prepare(false, true);
    require(waitUntil([&] { return readyCount == 1; }, 5'000) &&
                resolved.modelType == ScreenshotOcrModelType::Small && downloads.isEmpty(),
            "a cache-only startup check finds the available alternative without downloading");
    assets.prepare();
    require(waitUntil([&]() { return readyCount == 2; }, 5'000),
            "the Medium model fixture should be acquired");
    require(resolved.modelType == ScreenshotOcrModelType::Medium &&
                resolved.modelId == QStringLiteral("ppocrv6-medium-f5063c6") &&
                resolved.detectorModelPath.endsWith(QStringLiteral("PP-OCRv6_det_medium.onnx")) &&
                resolved.recognizerModelPath.endsWith(QStringLiteral("PP-OCRv6_rec_medium.onnx")) &&
                resolved.dictionaryPath.endsWith(QStringLiteral("ppocrv6_dict.txt")) &&
                !resolved.offline,
            "Medium must combine the bundled runtime with only its cached model files");
    require(downloads == QSet<QString>{QStringLiteral("PP-OCRv6_det_medium.onnx"),
                                       QStringLiteral("PP-OCRv6_rec_medium.onnx"),
                                       QStringLiteral("ppocrv6_dict.txt")},
            "Medium acquisition must download exactly its three role files");

    downloads.clear();
    assets.prepare(false);
    require(waitUntil([&] { return readyCount == 3; }, 5'000) && downloads.isEmpty(),
            "checking a cached model makes it usable without downloading again");

    assets.setModelType(ScreenshotOcrModelType::ExtraSmall);
    processEventsFor(100);
    require(downloads.isEmpty(),
            "changing the OCR model selection must not start acquisition without demand");
    assets.prepare();
    require(waitUntil([&]() { return readyCount == 4; }, 5'000),
            "the Extra Small model fixture should be acquired");
    require(resolved.modelType == ScreenshotOcrModelType::ExtraSmall &&
                resolved.modelId == QStringLiteral("ppocrv6-tiny-cd609a1") &&
                resolved.detectorModelPath.endsWith(QStringLiteral("PP-OCRv6_det_tiny.onnx")) &&
                resolved.recognizerModelPath.endsWith(QStringLiteral("PP-OCRv6_rec_tiny.onnx")) &&
                resolved.dictionaryPath.endsWith(QStringLiteral("ppocrv6_tiny_dict.txt")),
            "Extra Small must resolve its own detector, recognizer, and dictionary");
    require(
        QDir(cache.path()).exists(QStringLiteral("models/ppocrv6-medium-f5063c6/.complete.json")) &&
            QDir(cache.path()).exists(QStringLiteral("models/ppocrv6-tiny-cd609a1/.complete.json")),
        "switching models must retain every manifest-approved cached model");

    downloads.clear();
    assets.setModelType(ScreenshotOcrModelType::Small);
    assets.prepare();
    require(waitUntil([&]() { return readyCount == 5; }, 5'000),
            "the bundled Small model should be selected");
    require(resolved.modelType == ScreenshotOcrModelType::Small && resolved.offline &&
                downloads.isEmpty(),
            "Small must continue to resolve entirely offline without downloading");
    for (const auto type : {ScreenshotOcrModelType::ExtraSmall, ScreenshotOcrModelType::Small,
                            ScreenshotOcrModelType::Medium, ScreenshotOcrModelType::RussianV5,
                            ScreenshotOcrModelType::KoreanV5}) {
        require(screenshotOcrModelTypeFromValue(screenshotOcrModelTypeValue(type)) == type,
                "all recognition model identifiers round trip");
    }
    for (const auto* value : {"small_v4", "medium_v4", "small_v5", "medium_v5"})
        require(screenshotOcrModelTypeFromValue(QString::fromLatin1(value)) ==
                    ScreenshotOcrModelType::Small,
                "retired model identifiers fall back to Small");
    require(
        QFileInfo::exists(
            QDir(cache.path()).filePath(QStringLiteral("models/ppocrv5-small-7b2a75a/retained"))) &&
            QFileInfo::exists(
                QDir(cache.path()).filePath(QStringLiteral("runtimes/1.0.10/retained"))),
        "migration must preserve previously cached files");

    const auto checkLanguageModel = [&](ScreenshotOcrModelType type, const QString& id,
                                        const QString& recognizer, const QString& dictionary) {
        downloads.clear();
        assets.setModelType(type);
        const int failures = failureCount;
        assets.prepare(false, true);
        require(waitUntil([&] { return failureCount > failures; }, 5'000) && downloads.isEmpty(),
                "an uncached language model does not fall back to the bundled V6 recognizer");
        const int ready = readyCount;
        assets.prepare();
        require(waitUntil([&] { return readyCount > ready; }, 5'000), "acquire language model");
        const QString detector = QStringLiteral("PP-OCRv6_det_small.onnx");
        require(resolved.runtimeVersion == version && resolved.modelType == type &&
                    resolved.modelId == id &&
                    QFileInfo(resolved.detectorModelPath).fileName() == detector &&
                    QFileInfo(resolved.recognizerModelPath).fileName() == recognizer &&
                    QFileInfo(resolved.dictionaryPath).fileName() == dictionary &&
                    downloads == QSet<QString>{detector, recognizer, dictionary},
                "language-specific recognition pairs the Small V6 detector and its V5 recognizer");
        downloads.clear();
        assets.prepare(false);
        require(waitUntil([&] { return readyCount == ready + 2; }, 5'000) && downloads.isEmpty(),
                "a verified language-specific model is reusable from the cache");
    };
    checkLanguageModel(ScreenshotOcrModelType::RussianV5, QStringLiteral("ppocrv5-eslav-bdfaaff"),
                       QStringLiteral("eslav_PP-OCRv5_mobile_rec.onnx"),
                       QStringLiteral("ppocrv5_eslav_dict.txt"));
    checkLanguageModel(ScreenshotOcrModelType::KoreanV5, QStringLiteral("ppocrv5-korean-6ec2f5c"),
                       QStringLiteral("korean_PP-OCRv5_mobile_rec.onnx"),
                       QStringLiteral("ppocrv5_korean_dict.txt"));
}

void previousWindowsRuntimeSupportsV6WhileNewModelsWaitForTheUpdate() {
#ifdef Q_OS_WIN
    QTemporaryDir offline;
    QTemporaryDir cache;
    require(offline.isValid() && cache.isValid(), "temporary OCR model roots should be available");
    writeAssetManifest(offline.path(), true, QStringLiteral("1.5.4"));
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.cacheRoot = cache.path();
    int downloads = 0;
    options.downloadOverride = [&](const QString&, const QString&, QString*) {
        ++downloads;
        return false;
    };
    ScreenshotOcrAssets assets(options);
    ScreenshotOcrResolvedAssets resolved;
    std::optional<ScreenshotOcrAssetFailure::Cause> error;
    QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                     [&](const auto& result) { resolved = result; });
    QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets,
                     [&](const auto& failure) { error = failure.cause; });
    assets.prepare();
    require(waitUntil([&] { return resolved.valid(); }, 5000) && resolved.offline &&
                resolved.runtimeVersion == QStringLiteral("1.5.4"),
            "the published Windows worker still serves the bundled Small V6 model");
    assets.setModelType(ScreenshotOcrModelType::RussianV5);
    assets.prepare();
    require(waitUntil([&] { return error.has_value(); }, 5000) && downloads == 0 &&
                error == ScreenshotOcrAssetFailure::Cause::IncompatibleModel,
            "the language model waits for a compatible worker before transferring assets");
#endif
}

void invalidDownloadConfigurationRequiresAChange() {
    QTemporaryDir offline;
    QTemporaryDir cache;
    require(offline.isValid() && cache.isValid(), "create isolated configuration fixtures");
    writeAssetManifest(offline.path(), true);
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.modelType = ScreenshotOcrModelType::Medium;
    int downloads = 0;
    options.downloadOverride = [&](const QString&, const QString& destination, QString* error) {
        ++downloads;
        return writeDownloadedModelFixture(destination, error);
    };
    using Cause = ScreenshotOcrAssetFailure::Cause;
    const auto check = [&](Cause expected) {
        ScreenshotOcrAssets assets(options);
        std::optional<ScreenshotOcrAssetFailure> failure;
        bool ready = false;
        QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets,
                         [&](const auto& result) { failure = result; });
        QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets, [&] { ready = true; });
        assets.prepare();
        require(waitUntil([&] { return failure.has_value() || ready; }, 5000) && failure &&
                    failure->cause == expected && !failure->retryAutomatically() && downloads == 0,
                "invalid configuration must wait for input before downloading");
        if (expected == Cause::InvalidProxy) {
            assets.setProxyUrl({});
            assets.prepare();
            require(waitUntil([&] { return ready; }, 5000) && downloads == 3,
                    "a corrected proxy permits a new download");
        }
    };
    check(Cause::MissingCacheRoot);
    options.cacheRoot = cache.path();
    options.proxyUrl = QStringLiteral("invalid");
    check(Cause::InvalidProxy);
}

void selectedModelFailureNeverFallsBackToSmallAndCanRetry() {
    QTemporaryDir offline;
    QTemporaryDir cache;
    require(offline.isValid() && cache.isValid(),
            "temporary OCR failure roots should be available");
    writeAssetManifest(offline.path(), true);
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.cacheRoot = cache.path();
    options.modelType = ScreenshotOcrModelType::Medium;
    bool allowDownload = false;
    int downloadAttempts = 0;
    options.downloadOverride = [&](const QString&, const QString& destination, QString* error) {
        ++downloadAttempts;
        if (!allowDownload) {
            *error = QStringLiteral("selected model unavailable");
            return false;
        }
        return writeDownloadedModelFixture(destination, error);
    };
    ScreenshotOcrAssets assets(options);
    bool ready = false;
    int failureCount = 0;
    ScreenshotOcrResolvedAssets resolved;
    QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                     [&](const ScreenshotOcrResolvedAssets& result) {
                         resolved = result;
                         ready = true;
                     });
    QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets,
                     [&](const ScreenshotOcrAssetFailure& failure) {
                         require(failure.retryAutomatically(),
                                 "a failed download permits an automatic retry");
                         ++failureCount;
                         if (failureCount == 1) {
                             allowDownload = true;
                             assets.prepare();
                         }
                     });
    assets.prepare();
    require(waitUntil([&]() { return ready; }, 5'000),
            "a request arriving from the failure callback should retry model acquisition");
    require(failureCount == 1 && resolved.modelType == ScreenshotOcrModelType::Medium &&
                !resolved.offline && downloadAttempts == 4,
            "a failed Medium acquisition must retry safely without falling back to bundled Small");
}

void invalidSchemaTwoManifestsAreRejectedBeforeDownloading() {
    const auto rejectMutation = [](const std::function<void(QJsonObject*)>& mutate) {
        QTemporaryDir offline;
        QTemporaryDir cache;
        require(offline.isValid() && cache.isValid(),
                "temporary invalid-manifest roots should be available");
        writeAssetManifest(offline.path(), false);
        const QString manifestPath =
            QDir(offline.path()).filePath(QStringLiteral("asset-manifest.json"));
        QFile input(manifestPath);
        require(input.open(QIODevice::ReadOnly), "valid fixture manifest should be readable");
        QJsonObject manifest = QJsonDocument::fromJson(input.readAll()).object();
        input.close();
        mutate(&manifest);
        writeFixture(manifestPath, QJsonDocument(manifest).toJson(QJsonDocument::Compact));
        int downloads = 0;
        bool failed = false;
        ScreenshotOcrAssets::Options options;
        options.offlineRoot = offline.path();
        options.bundledRuntimeRoot = offline.path();
        options.cacheRoot = cache.path();
        options.downloadOverride = [&](const QString&, const QString&, QString*) {
            ++downloads;
            return false;
        };
        ScreenshotOcrAssets assets(options);
        QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets, [&] { failed = true; });
        assets.prepare();
        require(waitUntil([&]() { return failed; }, 5'000),
                "invalid schema-2 manifest should be rejected");
        require(downloads == 0, "an invalid trusted manifest must never initiate downloads");
    };

    rejectMutation([](QJsonObject* manifest) { manifest->insert(QStringLiteral("schema"), 1); });
    rejectMutation([](QJsonObject* manifest) {
        QJsonObject runtime = manifest->value(QStringLiteral("runtime")).toObject();
        runtime.insert(QStringLiteral("version"), QStringLiteral("1.0.9"));
        manifest->insert(QStringLiteral("runtime"), runtime);
    });
#ifdef Q_OS_WIN
    rejectMutation([](QJsonObject* manifest) {
        QJsonObject runtime = manifest->value(QStringLiteral("runtime")).toObject();
        runtime.insert(QStringLiteral("platform"),
                       kWindowsPlatform == QStringLiteral("windows-arm64")
                           ? QStringLiteral("windows-x64")
                           : QStringLiteral("windows-arm64"));
        manifest->insert(QStringLiteral("runtime"), runtime);
    });
#endif
    rejectMutation([](QJsonObject* manifest) {
        manifest->insert(QStringLiteral("default_model"), QStringLiteral("medium"));
    });
    rejectMutation([](QJsonObject* manifest) {
        QJsonArray models = manifest->value(QStringLiteral("models")).toArray();
        models.removeAt(2);
        manifest->insert(QStringLiteral("models"), models);
    });
    rejectMutation([](QJsonObject* manifest) {
        QJsonArray models = manifest->value(QStringLiteral("models")).toArray();
        QJsonObject medium = models.at(2).toObject();
        medium.insert(QStringLiteral("type"), QStringLiteral("small"));
        models.replace(2, medium);
        manifest->insert(QStringLiteral("models"), models);
    });
    rejectMutation([](QJsonObject* manifest) {
        QJsonArray models = manifest->value(QStringLiteral("models")).toArray();
        QJsonObject medium = models.at(2).toObject();
        medium.insert(QStringLiteral("id"), QStringLiteral("ppocrv6-tiny-cd609a1"));
        models.replace(2, medium);
        manifest->insert(QStringLiteral("models"), models);
    });
    rejectMutation([](QJsonObject* manifest) {
        QJsonArray models = manifest->value(QStringLiteral("models")).toArray();
        QJsonObject medium = models.at(2).toObject();
        medium.insert(QStringLiteral("type"), QStringLiteral("large"));
        models.replace(2, medium);
        manifest->insert(QStringLiteral("models"), models);
    });
    rejectMutation([](QJsonObject* manifest) {
        QJsonArray models = manifest->value(QStringLiteral("models")).toArray();
        QJsonObject smallModel = models.at(1).toObject();
        smallModel.insert(QStringLiteral("detector"), QStringLiteral("missing.onnx"));
        models.replace(1, smallModel);
        manifest->insert(QStringLiteral("models"), models);
    });
    rejectMutation([](QJsonObject* manifest) {
        QJsonArray models = manifest->value(QStringLiteral("models")).toArray();
        QJsonObject smallModel = models.at(1).toObject();
        QJsonArray files = smallModel.value(QStringLiteral("files")).toArray();
        QJsonObject recognizer = files.at(1).toObject();
        recognizer.insert(QStringLiteral("name"),
                          files.at(0).toObject().value(QStringLiteral("name")));
        files.replace(1, recognizer);
        smallModel.insert(QStringLiteral("files"), files);
        models.replace(1, smallModel);
        manifest->insert(QStringLiteral("models"), models);
    });
    rejectMutation([](QJsonObject* manifest) {
        QJsonArray models = manifest->value(QStringLiteral("models")).toArray();
        QJsonObject smallModel = models.at(1).toObject();
        QJsonArray files = smallModel.value(QStringLiteral("files")).toArray();
        QJsonObject detector = files.at(0).toObject();
        detector.insert(QStringLiteral("size"), 0);
        files.replace(0, detector);
        smallModel.insert(QStringLiteral("files"), files);
        models.replace(1, smallModel);
        manifest->insert(QStringLiteral("models"), models);
    });
    rejectMutation([](QJsonObject* manifest) {
        QJsonArray models = manifest->value(QStringLiteral("models")).toArray();
        QJsonObject smallModel = models.at(1).toObject();
        QJsonArray files = smallModel.value(QStringLiteral("files")).toArray();
        QJsonObject detector = files.at(0).toObject();
        detector.insert(QStringLiteral("sha256"), QStringLiteral("not-a-sha256"));
        files.replace(0, detector);
        smallModel.insert(QStringLiteral("files"), files);
        models.replace(1, smallModel);
        manifest->insert(QStringLiteral("models"), models);
    });
    rejectMutation([](QJsonObject* manifest) {
        QJsonArray models = manifest->value(QStringLiteral("models")).toArray();
        QJsonObject smallModel = models.at(1).toObject();
        QJsonArray files = smallModel.value(QStringLiteral("files")).toArray();
        QJsonObject detector = files.at(0).toObject();
        detector.insert(QStringLiteral("url"), QStringLiteral("http://example.invalid/model"));
        files.replace(0, detector);
        smallModel.insert(QStringLiteral("files"), files);
        models.replace(1, smallModel);
        manifest->insert(QStringLiteral("models"), models);
    });
}

void modelSelectionDuringAcquisitionIsLastSelectionWins() {
    QTemporaryDir offline;
    QTemporaryDir cache;
    require(offline.isValid() && cache.isValid(), "temporary OCR race roots should be available");
    writeAssetManifest(offline.path(), true);
    QSemaphore mediumStarted;
    QSemaphore releaseMedium;
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.cacheRoot = cache.path();
    options.modelType = ScreenshotOcrModelType::Medium;
    options.downloadOverride = [&](const QString&, const QString& destination, QString* error) {
        if (QFileInfo(destination).fileName() == QStringLiteral("PP-OCRv6_det_medium.onnx")) {
            mediumStarted.release();
            if (!releaseMedium.tryAcquire(1, 5'000)) {
                *error = QStringLiteral("timed out waiting for model switch");
                return false;
            }
        }
        return writeDownloadedModelFixture(destination, error);
    };
    ScreenshotOcrAssets assets(options);
    ScreenshotOcrResolvedAssets resolved;
    int readyCount = 0;
    QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                     [&](const ScreenshotOcrResolvedAssets& result) {
                         resolved = result;
                         ++readyCount;
                     });
    assets.prepare();
    require(waitUntil([&]() { return mediumStarted.available() > 0; }, 5'000),
            "Medium acquisition should reach the controlled download");
    require(mediumStarted.tryAcquire(), "the controlled Medium download should be observed");
    assets.setModelType(ScreenshotOcrModelType::ExtraSmall);
    assets.prepare();
    releaseMedium.release();
    require(waitUntil([&]() { return readyCount == 1; }, 10'000),
            "the replacement Tiny V6 acquisition should complete");
    require(resolved.modelType == ScreenshotOcrModelType::ExtraSmall &&
                QDir(cache.path())
                    .exists(QStringLiteral("models/ppocrv6-medium-f5063c6/.complete.json")),
            "a stale Medium V6 download may remain cached but must never become active");
}

// Destruction must interrupt the worker even while it sits in the
// cross-process cache-lock wait, which no event loop is pumping: without the
// interruption plumbing the destructor blocks the full 120 s lock timeout.
void assetDestructionInterruptsTheCacheLockWait() {
    QTemporaryDir offline;
    QTemporaryDir cache;
    require(offline.isValid() && cache.isValid(),
            "temporary OCR asset lock roots should be available");
    writeAssetManifest(offline.path(), false);
#ifdef Q_OS_WIN
    const QByteArray digest =
        QCryptographicHash::hash(QFileInfo(cache.path()).absoluteFilePath().toLower().toUtf8(),
                                 QCryptographicHash::Sha256)
            .toHex();
    const QString lockName =
        QStringLiteral("Local\\SnowShotOcrAssets-%1").arg(QString::fromLatin1(digest.left(32)));
    HANDLE lock = CreateMutexW(nullptr, FALSE, reinterpret_cast<LPCWSTR>(lockName.utf16()));
    require(lock != nullptr, "the test must be able to create the OCR cache lock");
    require(WaitForSingleObject(lock, 2'000) == WAIT_OBJECT_0,
            "the test must own the OCR cache lock before acquisition starts");
#else
    QLockFile lock(QDir(cache.path()).filePath(QStringLiteral(".assets.lock")));
    require(lock.tryLock(), "the test must own the OCR cache lock");
#endif
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.cacheRoot = cache.path();
    int downloads = 0;
    options.downloadOverride = [&](const QString&, const QString&, QString*) {
        ++downloads;
        return false;
    };
    ScreenshotOcrAssets* assets = new ScreenshotOcrAssets(options);
    assets->prepare();
    processEventsFor(500);
    QElapsedTimer shutdown;
    shutdown.start();
    delete assets;
    const qint64 elapsedMs = shutdown.elapsed();
#ifdef Q_OS_WIN
    ReleaseMutex(lock);
    CloseHandle(lock);
#else
    lock.unlock();
#endif
    require(elapsedMs < 15'000,
            "destroying ScreenshotOcrAssets during the cache-lock wait must not block on the "
            "lock timeout");
    require(downloads == 0, "the held cache lock must gate every OCR asset download");
}

void concurrentAcquisitionAndInterruptedDownload() {
    QTemporaryDir offline;
    QTemporaryDir cache;
    writeAssetManifest(offline.path(), true);
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.cacheRoot = cache.path();
    options.modelType = ScreenshotOcrModelType::Medium;
    std::atomic<int> downloads = 0;
    options.downloadOverride = [&](const QString&, const QString& destination, QString* error) {
        ++downloads;
        return writeDownloadedModelFixture(destination, error);
    };
    {
        ScreenshotOcrAssets first(options), second(options);
        int ready = 0;
        for (auto* assets : {&first, &second}) {
            QObject::connect(assets, &ScreenshotOcrAssets::ready, assets,
                             [&](const ScreenshotOcrResolvedAssets&) { ++ready; });
            assets->prepare();
        }
        require(waitUntil([&] { return ready == 2; }, 5'000),
                "concurrent asset managers must both acquire the selected model");
        require(downloads == 3, "the second cache owner must reuse the first verified download");
    }
    options.modelType = ScreenshotOcrModelType::ExtraSmall;
    QSemaphore started;
    options.downloadOverride = [&](const QString&, const QString& destination, QString* error) {
        writeFixture(destination, "partial");
        started.release();
        while (!QThread::currentThread()->isInterruptionRequested())
            QThread::msleep(5);
        *error = QStringLiteral("interrupted");
        return false;
    };
    auto assets = std::make_unique<ScreenshotOcrAssets>(options);
    assets->prepare();
    require(waitUntil([&] { return started.available() > 0; }, 5'000),
            "the interrupted download must have started");
    QElapsedTimer shutdown;
    shutdown.start();
    assets.reset();
    require(shutdown.elapsed() < 2'000, "download cancellation must allow bounded shutdown");
    require(
        !QDir(cache.path()).exists(QStringLiteral("models/ppocrv6-tiny-cd609a1/.complete.json")),
        "an interrupted model must never become active");
    require(QDir(QDir(cache.path()).filePath(QStringLiteral(".staging")))
                .entryList(QDir::AllEntries | QDir::NoDotAndDotDot)
                .isEmpty(),
            "interrupted downloads must remove partial staging files");
}

void runtimeArchivesExtractThroughUnicodeCachePaths() {
#ifndef Q_OS_MACOS
    // The macOS fixture manifest switches to the bundled runtime schema, which
    // never reaches archive extraction; the downloaded runtime path below is
    // the Windows delivery.
    QTemporaryDir offline;
    QTemporaryDir cache(QDir::tempPath() +
                        QStringLiteral("/snow OCR caf\u00e9 缓存-\U0001F9CA-XXXXXX"));
    require(offline.isValid() && cache.isValid(),
            "temporary OCR extraction roots should be available");
    writeAssetManifest(offline.path(), false);
    const QByteArray archive = buildRuntimeArchiveBytes();
    const QString manifestPath =
        QDir(offline.path()).filePath(QStringLiteral("asset-manifest.json"));
    QFile input(manifestPath);
    require(input.open(QIODevice::ReadOnly), "fixture manifest should be readable");
    QJsonObject manifest = QJsonDocument::fromJson(input.readAll()).object();
    input.close();
    QJsonObject runtime = manifest.value(QStringLiteral("runtime")).toObject();
    QJsonObject archiveEntry = runtime.value(QStringLiteral("archive")).toObject();
    archiveEntry.insert(QStringLiteral("size"), archive.size());
    archiveEntry.insert(
        QStringLiteral("sha256"),
        QString::fromLatin1(QCryptographicHash::hash(archive, QCryptographicHash::Sha256).toHex()));
    runtime.insert(QStringLiteral("archive"), archiveEntry);
    manifest.insert(QStringLiteral("runtime"), runtime);
    writeFixture(manifestPath, QJsonDocument(manifest).toJson(QJsonDocument::Compact));

    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.bundledRuntimeRoot = offline.path();
    options.cacheRoot = cache.path();
    options.downloadOverride = [&](const QString& url, const QString& destination, QString* error) {
        if (url == QStringLiteral("https://example.invalid/runtime")) {
            QFile archiveDestination(destination);
            if (!archiveDestination.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
                archiveDestination.write(archive) != archive.size()) {
                *error = QStringLiteral("fixture runtime archive write failed");
                return false;
            }
            return true;
        }
        return writeDownloadedModelFixture(destination, error);
    };
    ScreenshotOcrAssets assets(options);
    bool ready = false;
    bool failed = false;
    QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                     [&](const ScreenshotOcrResolvedAssets& result) { ready = result.valid(); });
    QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets, [&] { failed = true; });
    assets.prepare();
    require(waitUntil([&]() { return ready || failed; }, 5'000),
            "OCR runtime extraction should complete through a unicode cache path");
    require(ready && !failed,
            "runtime archives must extract from directories outside the ANSI code page");
#endif
}

void storeRuntimeNeverFallsBackToCachedCode() {
#ifndef Q_OS_MACOS
    for (const bool corrupt : {false, true}) {
        QTemporaryDir offline;
        QTemporaryDir cache;
        writeAssetManifest(offline.path(), true);
        writeAssetManifest(cache.path(), true);
        const QString worker =
            QDir(offline.path())
                .filePath(QStringLiteral("runtimes/%1/%2/%3")
                              .arg(kCurrentRuntimeVersion, kWindowsPlatform, kWindowsWorkerName));
        if (corrupt)
            changeFixtureContentsWithoutResizing(worker);
        else
            require(QFile::remove(worker), "the packaged worker fixture should be removable");
        ScreenshotOcrAssets::Options options;
        options.offlineRoot = offline.path();
        options.cacheRoot = cache.path();
        options.requireBundledRuntime = true;
        int downloads = 0;
        options.downloadOverride = [&](const QString&, const QString&, QString*) {
            ++downloads;
            return false;
        };
        ScreenshotOcrAssets assets(options);
        std::optional<ScreenshotOcrAssetFailure::Cause> failure;
        bool ready = false;
        QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets,
                         [&](const ScreenshotOcrAssetFailure& error) {
                             require(!error.retryAutomatically(),
                                     "a damaged packaged runtime cannot recover by downloading");
                             failure = error.cause;
                         });
        QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                         [&](const ScreenshotOcrResolvedAssets&) { ready = true; });
        assets.prepare();
        require(waitUntil([&] { return ready || failure.has_value(); }, 5000),
                "Store runtime validation should complete");
        require(!ready && failure == ScreenshotOcrAssetFailure::Cause::StoreRuntime &&
                    downloads == 0,
                "missing or corrupt packaged code must fail before cache or network fallback");
    }
#endif
}

void storeRuntimeCanAcquireModelData() {
#ifndef Q_OS_MACOS
    QTemporaryDir offline;
    QTemporaryDir cache;
    writeAssetManifest(offline.path(), true);
    require(QDir(QDir(offline.path()).filePath(QStringLiteral("models"))).removeRecursively(),
            "the model fixture should be removable");
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = offline.path();
    options.cacheRoot = cache.path();
    options.requireBundledRuntime = true;
    int downloads = 0;
    options.downloadOverride = [&](const QString& url, const QString& destination, QString* error) {
        require(url != QStringLiteral("https://example.invalid/runtime"),
                "Store acquisition must never request executable code");
        ++downloads;
        return writeDownloadedModelFixture(destination, error);
    };
    ScreenshotOcrAssets assets(options);
    ScreenshotOcrResolvedAssets result;
    bool failed = false;
    QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                     [&](const ScreenshotOcrResolvedAssets& value) { result = value; });
    QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets, [&] { failed = true; });
    assets.prepare();
    require(waitUntil([&] { return failed || result.valid(); }, 5000) && !failed && downloads == 3,
            "Store acquisition should download only the selected model data");
    require(result.processPath.startsWith(offline.path()) &&
                result.detectorModelPath.startsWith(cache.path()),
            "Store OCR must combine packaged code with verified cached model data");
#endif
}

void macosRuntimeOnlyBundleAcquiresAndReusesDefaultModel() {
#ifdef Q_OS_MACOS
    QTemporaryDir bundle;
    QTemporaryDir cache;
    require(bundle.isValid() && cache.isValid(),
            "temporary runtime-only OCR asset roots should be available");
    writeAssetManifest(bundle.path(), false);
    require(!QDir(bundle.path()).exists(QStringLiteral("models")),
            "the runtime-only bundle fixture must contain no OCR models");
    std::atomic<int> downloads = 0;
    QSet<QString> downloadedFiles;
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = bundle.path();
    options.bundledRuntimeRoot = bundle.path();
    options.cacheRoot = cache.path();
    options.downloadOverride = [&](const QString& url, const QString& destination, QString* error) {
        ++downloads;
        const QString name = QFileInfo(destination).fileName();
        require(url == QStringLiteral("https://example.invalid/") + name,
                "runtime-only acquisition must use the descriptor's model file URLs");
        downloadedFiles.insert(name);
        return writeDownloadedModelFixture(destination, error);
    };
    ScreenshotOcrAssets assets(options);
    ScreenshotOcrResolvedAssets resolved;
    ScreenshotOcrAssetPhase phase = ScreenshotOcrAssetPhase::Unchecked;
    int readyCount = 0;
    bool failed = false;
    QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                     [&](const ScreenshotOcrResolvedAssets& result) {
                         resolved = result;
                         ++readyCount;
                     });
    QObject::connect(&assets, &ScreenshotOcrAssets::statusChanged, &assets,
                     [&](const ScreenshotOcrAssetStatus& status) { phase = status.phase; });
    QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets, [&] { failed = true; });
    assets.prepare();
    require(waitUntil([&] { return readyCount == 1 || failed; }, 5'000) && !failed,
            "a valid bundled runtime must acquire missing Small model files");
    require(downloads == 3 &&
                downloadedFiles == QSet<QString>{QStringLiteral("PP-OCRv6_det_small.onnx"),
                                                 QStringLiteral("PP-OCRv6_rec_small.onnx"),
                                                 QStringLiteral("ppocrv6_dict.txt")},
            "runtime-only acquisition must download exactly the three Small model files");
    const QString modelDirectory =
        QDir(cache.path()).filePath(QStringLiteral("models/ppocrv6-small-463ea9f"));
    const QString processPath = QDir(bundle.path()).filePath(kWorkerName);
    require(resolved.valid() && !resolved.offline &&
                resolved.modelType == ScreenshotOcrModelType::Small &&
                resolved.modelId == QStringLiteral("ppocrv6-small-463ea9f") &&
                resolved.runtimeDirectory == bundle.path() && resolved.processPath == processPath &&
                resolved.detectorModelPath ==
                    QDir(modelDirectory).filePath(QStringLiteral("PP-OCRv6_det_small.onnx")) &&
                resolved.recognizerModelPath ==
                    QDir(modelDirectory).filePath(QStringLiteral("PP-OCRv6_rec_small.onnx")) &&
                resolved.dictionaryPath ==
                    QDir(modelDirectory).filePath(QStringLiteral("ppocrv6_dict.txt")) &&
                phase == ScreenshotOcrAssetPhase::ReadyCached,
            "runtime-only OCR must use bundled code with a completed cached Small model");
    QFile completion(QDir(modelDirectory).filePath(QStringLiteral(".complete.json")));
    require(completion.open(QIODevice::ReadOnly),
            "the acquired model must have a completion marker");
    const auto marker = QJsonDocument::fromJson(completion.readAll()).object();
    require(marker.value(QStringLiteral("schema")).toInt() == 1 &&
                marker.value(QStringLiteral("component")).toString() == resolved.modelId,
            "the cached model completion marker must identify the Small model");
    for (const auto& name : downloadedFiles) {
        QFile file(QDir(modelDirectory).filePath(name));
        require(file.open(QIODevice::ReadOnly) && file.readAll() == modelFixtureContents(name),
                "every downloaded model role must be promoted to its completed cache");
    }
    require(!QDir(bundle.path()).exists(QStringLiteral("models")) &&
                !QDir(cache.path()).exists(QStringLiteral("runtimes")),
            "model acquisition must not write to the bundle or download another runtime");
    downloads = 0;
    assets.prepare();
    require(
        waitUntil([&] { return readyCount == 2 || failed; }, 5'000) && !failed && downloads == 0 &&
            resolved.processPath == processPath &&
            resolved.detectorModelPath.startsWith(modelDirectory + QDir::separator()) &&
            phase == ScreenshotOcrAssetPhase::ReadyCached,
        "a second prepare must reuse the cached Small model and bundled runtime without downloads");
#endif
}

void macosBundledRuntimeTests() {
#ifdef Q_OS_MACOS
    QTemporaryDir root(QDir::tempPath() + QStringLiteral("/snow OCR 空间-XXXXXX"));
    require(root.isValid(), "Unicode runtime paths must be available");
    QTemporaryDir cache;
    const auto rejects = [&](const std::function<void(QJsonObject&)>& mutate) {
        writeAssetManifest(root.path(), true);
        const QString manifestPath =
            QDir(root.path()).filePath(QStringLiteral("asset-manifest.json"));
        QFile input(manifestPath);
        require(input.open(QIODevice::ReadOnly), "fixture manifest must open");
        auto manifest = QJsonDocument::fromJson(input.readAll()).object();
        input.close();
        mutate(manifest);
        writeFixture(manifestPath, QJsonDocument(manifest).toJson());
        ScreenshotOcrAssets::Options options;
        options.offlineRoot = root.path();
        options.bundledRuntimeRoot = root.path();
        options.cacheRoot = cache.path();
        int downloads = 0;
        options.downloadOverride = [&](const QString&, const QString&, QString*) {
            ++downloads;
            return false;
        };
        ScreenshotOcrAssets assets(options);
        bool failed = false;
        QObject::connect(&assets, &ScreenshotOcrAssets::failed, &assets,
                         [&](const ScreenshotOcrAssetFailure& error) {
                             failed =
                                 error.cause == ScreenshotOcrAssetFailure::Cause::BundledRuntime;
                         });
        assets.prepare();
        require(waitUntil([&] { return failed; }, 5'000), "invalid bundled code must fail closed");
        require(downloads == 0, "bundled runtime failure must never download executable code");
        QFile::setPermissions(QDir(root.path()).filePath(kWorkerName), QFileDevice::ReadOwner |
                                                                           QFileDevice::WriteOwner |
                                                                           QFileDevice::ExeOwner);
    };
    for (const auto& field : {QStringLiteral("platform"), QStringLiteral("protocol"),
                              QStringLiteral("delivery"), QStringLiteral("executable")}) {
        rejects([&](QJsonObject& manifest) {
            auto runtime = manifest.value(QStringLiteral("runtime")).toObject();
            runtime.insert(field, QStringLiteral("invalid"));
            manifest.insert(QStringLiteral("runtime"), runtime);
        });
    }
    rejects([&](QJsonObject& manifest) {
        auto runtime = manifest.value(QStringLiteral("runtime")).toObject();
        runtime.insert(QStringLiteral("protocol"), 3);
        manifest.insert(QStringLiteral("runtime"), runtime);
    });
    rejects([&](QJsonObject& manifest) {
        auto runtime = manifest.value(QStringLiteral("runtime")).toObject();
        runtime.insert(QStringLiteral("platform"), kOtherMacPlatform);
        manifest.insert(QStringLiteral("runtime"), runtime);
    });
    rejects([&](QJsonObject&) { QFile::remove(QDir(root.path()).filePath(kWorkerName)); });
    rejects([&](QJsonObject&) {
        QFile::setPermissions(QDir(root.path()).filePath(kWorkerName), QFileDevice::ReadOwner);
    });
    rejects(
        [&](QJsonObject&) { writeFixture(QDir(root.path()).filePath(kWorkerName), "corrupt"); });
    for (const auto& name : {kWorkerName}) {
        rejects([&](QJsonObject& manifest) {
            const QByteArray otherBinary = kOtherMacHeader + QByteArray("other-architecture");
            writeFixture(QDir(root.path()).filePath(name), otherBinary);
            auto runtime = manifest.value(QStringLiteral("runtime")).toObject();
            auto files = runtime.value(QStringLiteral("files")).toArray();
            for (int index = 0; index < files.size(); ++index) {
                if (files.at(index).toObject().value(QStringLiteral("name")).toString() == name)
                    files.replace(index, assetFile(name, otherBinary));
            }
            runtime.insert(QStringLiteral("files"), files);
            manifest.insert(QStringLiteral("runtime"), runtime);
        });
    }

    // A read-only bundle must recognize offline without writing state alongside code.
    writeAssetManifest(root.path(), true);
    ScreenshotOcrAssets::Options options;
    options.offlineRoot = root.path();
    options.bundledRuntimeRoot = root.path();
    options.cacheRoot = cache.path();
    const auto permissions = QFileInfo(root.path()).permissions();
    require(QFile::setPermissions(root.path(), QFileDevice::ReadOwner | QFileDevice::ExeOwner),
            "the fixture bundle must become read-only");
    {
        ScreenshotOcrAssets assets(options);
        bool ready = false;
        QObject::connect(
            &assets, &ScreenshotOcrAssets::ready, &assets,
            [&](const ScreenshotOcrResolvedAssets& result) { ready = result.offline; });
        assets.prepare();
        require(waitUntil([&] { return ready; }, 5'000),
                "read-only Unicode bundles must work offline");
    }
    QFile::setPermissions(root.path(), permissions);

    // Signed bundles expose resources through MacOS/assets. Resolve the runtime
    // lexically before the operating system follows that directory symlink.
    QTemporaryDir linkedBundle;
    const QDir app(linkedBundle.path());
    const QString runtime = app.filePath(QStringLiteral("Contents/MacOS"));
    const QString resources = app.filePath(QStringLiteral("Contents/Resources/assets"));
    const QString payload = QDir(resources).filePath(QStringLiteral("ocr"));
    writeAssetManifest(payload, true);
    require(QDir().mkpath(runtime), "the linked bundle runtime directory must exist");
    for (const auto& name : {kWorkerName})
        require(QFile::rename(QDir(payload).filePath(name), QDir(runtime).filePath(name)),
                "the runtime must reside beside the app executable");
    require(QFile::link(resources, QDir(runtime).filePath(QStringLiteral("assets"))),
            "the resource link must be created");
    options.offlineRoot = QDir(runtime).filePath(QStringLiteral("assets/ocr"));
    options.bundledRuntimeRoot.clear();
    {
        ScreenshotOcrAssets assets(options);
        bool ready = false;
        QObject::connect(&assets, &ScreenshotOcrAssets::ready, &assets,
                         [&](const ScreenshotOcrResolvedAssets& result) {
                             ready = result.offline && result.runtimeDirectory == runtime;
                         });
        assets.prepare();
        require(waitUntil([&] { return ready; }, 5000),
                "resource links must not redirect runtime lookup into Resources");
    }

    // A separate process owns the lock; terminating it must make the lock recoverable.
    QProcess child;
    child.start(QCoreApplication::applicationFilePath(),
                {QStringLiteral("--cache-lock-child"), cache.path()});
    require(child.waitForStarted() && child.waitForReadyRead() &&
                child.readAllStandardOutput().trimmed() == "locked",
            "the child must own the cache lock");
    QLockFile contender(QDir(cache.path()).filePath(QStringLiteral(".assets.lock")));
    contender.setStaleLockTime(0);
    require(!contender.tryLock(), "concurrent processes must not share the cache lock");
    child.kill();
    require(child.waitForFinished(), "the lock owner must terminate");
    require(contender.tryLock(1000), "cache locks must recover after the owner crashes");
#endif
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    if (application.arguments().contains(QStringLiteral("--cache-lock-child"))) {
        QLockFile lock(
            QDir(application.arguments().last()).filePath(QStringLiteral(".assets.lock")));
        require(lock.tryLock(), "the lock child must acquire the cache");
        std::cout << "locked" << std::endl;
        return application.exec();
    }
    paragraphAssetsAreIndependent();
    validOfflineAssetsAreSelectedWithoutNetwork();
    installedAssetsUseLightweightChecks();
    downloadedModelsStillRequireMatchingHashes();
    acquiredRuntimeStillRequiresMatchingHashes();
    incompleteOfflineAssetsFallBackToOnlineAcquisition();
    everyModelMapsToItsOwnFilesAndCachesAreRetained(kCurrentRuntimeVersion);
#ifdef Q_OS_WIN
    for (const char* version : snow_shot::ocr::protocol::kWindowsLegacyFullModelRuntimeVersions)
        everyModelMapsToItsOwnFilesAndCachesAreRetained(QString::fromLatin1(version));
#endif
    previousWindowsRuntimeSupportsV6WhileNewModelsWaitForTheUpdate();
    invalidDownloadConfigurationRequiresAChange();
    selectedModelFailureNeverFallsBackToSmallAndCanRetry();
    invalidSchemaTwoManifestsAreRejectedBeforeDownloading();
    modelSelectionDuringAcquisitionIsLastSelectionWins();
    assetDestructionInterruptsTheCacheLockWait();
    concurrentAcquisitionAndInterruptedDownload();
    runtimeArchivesExtractThroughUnicodeCachePaths();
    storeRuntimeNeverFallsBackToCachedCode();
    storeRuntimeCanAcquireModelData();
    macosRuntimeOnlyBundleAcquiresAndReusesDefaultModel();
    macosBundledRuntimeTests();
    return 0;
}
