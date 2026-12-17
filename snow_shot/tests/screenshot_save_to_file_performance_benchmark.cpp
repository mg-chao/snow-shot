#include "screenshotsaveexportpipeline.h"
#include "screenshotexportfiletransfer_p.h"

#include "snow_shot/presentation/screenshotexportcoordinator.h"
#include "snow_shot/storage/capturehistoryrepository.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QColorSpace>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>

#include <algorithm>
#include <atomic>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>

namespace pipeline = screenshot_save_export;
using Format = ScreenshotImageFileFormat;

namespace {
struct Scenario final {
    const char* name;
    QSize sourceSize;
    QSize outputSize;
    bool streaming = false;
};

struct RowCounters final {
    std::atomic<qint64> calls{0};
    std::atomic<qint64> rows{0};
    std::atomic<qint64> maximumBatch{0};

    void record(int count) {
        calls.fetch_add(1, std::memory_order_relaxed);
        rows.fetch_add(count, std::memory_order_relaxed);
        qint64 observed = maximumBatch.load(std::memory_order_relaxed);
        while (observed < count &&
               !maximumBatch.compare_exchange_weak(observed, count, std::memory_order_relaxed)) {
        }
    }
};

struct Sample final {
    qint64 provisionalNanoseconds = 0;
    qint64 resizeNanoseconds = 0;
    qint64 pngEncodeNanoseconds = 0;
    qint64 exactPreviewNanoseconds = 0;
    qint64 exactPreviewBytes = 0;
    qint64 jpegPreviewBytes = 0;
    qint64 jpegEncodeNanoseconds = 0;
    qint64 decodeNanoseconds = 0;
    qint64 sourceReadCalls = 0;
    qint64 sourceRows = 0;
    qint64 encodeReadCalls = 0;
    qint64 encodeRows = 0;
    qint64 maximumRowBatch = 0;
    qint64 mappedBytes = 0;
    int decodeCount = 0;
    int additionalSourceMaterializations = 0;
};

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

void require(bool condition, const QString& message) {
    if (!condition)
        fail(message);
}

QImage makeImage(QSize size) {
    QImage image(size, QImage::Format_RGBA8888);
    require(!image.isNull(), QStringLiteral("Could not allocate benchmark source image"));
    for (int y = 0; y < size.height(); ++y) {
        uchar* row = image.scanLine(y);
        for (int x = 0; x < size.width(); ++x) {
            row[x * 4] = uchar((x + y * 3) & 0xff);
            row[x * 4 + 1] = uchar((x * 5 + y) & 0xff);
            row[x * 4 + 2] = uchar((x * 3 + y * 7) & 0xff);
            row[x * 4 + 3] = 255;
        }
    }
    image.setColorSpace(QColorSpace::SRgb);
    return image;
}

ScreenshotImageRowSource streamingRows(QSize size,
                                       const ScreenshotExportCancellation& cancellation) {
    ScreenshotImageRowSource rows;
    rows.size = size;
    rows.cancellationRequested = [&cancellation] { return cancellation.isCancellationRequested(); };
    rows.readRows = [size, &cancellation](int first, int count, qsizetype stride, uchar* target,
                                          qsizetype capacity) {
        const qsizetype rowBytes = qsizetype(size.width()) * 4;
        if (cancellation.isCancellationRequested() || target == nullptr || first < 0 || count < 1 ||
            first > size.height() || count > size.height() - first || stride < rowBytes ||
            capacity < rowBytes || count - 1 > (capacity - rowBytes) / stride) {
            return false;
        }
        for (int offset = 0; offset < count; ++offset) {
            const int y = first + offset;
            uchar* row = target + qsizetype(offset) * stride;
            for (int x = 0; x < size.width(); ++x) {
                row[x * 4] = uchar((x + y * 3) & 0xff);
                row[x * 4 + 1] = uchar((x * 5 + y) & 0xff);
                row[x * 4 + 2] = uchar((x * 3 + y * 7) & 0xff);
                row[x * 4 + 3] = 255;
            }
        }
        return true;
    };
    return rows;
}

ScreenshotImageRowSource countedRows(ScreenshotImageRowSource rows, RowCounters& counters) {
    const auto readRows = rows.readRows;
    rows.readRows = [readRows, &counters](int first, int count, qsizetype stride, uchar* target,
                                          qsizetype capacity) {
        counters.record(count);
        return readRows(first, count, stride, target, capacity);
    };
    return rows;
}

qint64 elapsed(const std::function<void()>& operation) {
    QElapsedTimer timer;
    timer.start();
    operation();
    return timer.nsecsElapsed();
}

Sample runSample(const Scenario& scenario, const QImage& image,
                 const ScreenshotExportCancellation& cancellation) {
    RowCounters sourceCounters;
    RowCounters encodeCounters;
    ScreenshotImageRowSource rows = scenario.streaming
                                        ? streamingRows(scenario.sourceSize, cancellation)
                                        : snow_shot::image_codec::srgbRowSource(image);
    rows.cancellationRequested = [&cancellation] { return cancellation.isCancellationRequested(); };
    rows = countedRows(std::move(rows), sourceCounters);
    const uchar* canonicalBacking = rows.backingImage.constBits();

    QString error;
    pipeline::Source source;
    Sample sample;
    sample.provisionalNanoseconds =
        elapsed([&] { source = pipeline::prepare(rows, cancellation, &error); });
    require(source.rows.isValid() && !source.preview.isNull(),
            QStringLiteral("Source preparation failed: %1").arg(error));
    if (scenario.streaming) {
        require(source.rows.backingImage.isNull(),
                QStringLiteral("Streaming source was unexpectedly materialized"));
        sample.additionalSourceMaterializations = source.rows.backingImage.isNull() ? 0 : 1;
    } else {
        require(source.rows.backingImage.constBits() == image.constBits(),
                QStringLiteral("Image-backed source did not preserve its canonical backing"));
        sample.additionalSourceMaterializations =
            source.rows.backingImage.constBits() == canonicalBacking ? 0 : 1;
    }

    std::shared_ptr<pipeline::PreparedPixels> pixels;
    sample.resizeNanoseconds = elapsed([&] {
        pixels = pipeline::preparePixels(source, scenario.outputSize, cancellation, &error);
    });
    require(pixels != nullptr && pixels->rows.isValid(),
            QStringLiteral("Pixel preparation failed: %1").arg(error));
    sample.mappedBytes =
        scenario.outputSize == scenario.sourceSize ? 0 : pixels->exactImage.sizeInBytes();
    if (scenario.outputSize == scenario.sourceSize) {
        require(pixels->exactImage.constBits() == source.rows.backingImage.constBits(),
                QStringLiteral("Source-sized pixels did not reuse the canonical backing"));
    } else if (qint64(scenario.outputSize.width()) * scenario.outputSize.height() * 4 <=
               pipeline::kMaximumPreparedPixelCacheBytes) {
        require(
            !pixels->exactImage.isNull() && pixels->exactImage.sizeInBytes() == sample.mappedBytes,
            QStringLiteral("Cacheable resized pixels did not retain one reusable bounded raster"));
    } else {
        require(pixels->exactImage.isNull() && pixels->rows.backingImage.isNull(),
                QStringLiteral("Large resized output was unexpectedly materialized"));
    }

    pixels->rows = countedRows(std::move(pixels->rows), encodeCounters);
    std::shared_ptr<pipeline::Encoded> png;
    sample.pngEncodeNanoseconds = elapsed([&] {
        png =
            pipeline::render(pixels, {scenario.outputSize, Format::Png, 100}, cancellation, &error);
    });
    require(png != nullptr && png->codecResult.roundTrip == snow::image::PixelRoundTrip::exact,
            QStringLiteral("Exact PNG encoding failed: %1").arg(error));
    QImage exactPreview;
    sample.exactPreviewNanoseconds =
        elapsed([&] { exactPreview = pipeline::preview(*png, source, cancellation, &error); });
    require(!exactPreview.isNull(), QStringLiteral("Exact PNG preview failed: %1").arg(error));
    sample.exactPreviewBytes = exactPreview.sizeInBytes();

    std::shared_ptr<pipeline::Encoded> jpeg;
    sample.jpegEncodeNanoseconds = elapsed([&] {
        jpeg =
            pipeline::render(pixels, {scenario.outputSize, Format::Jpeg, 85}, cancellation, &error);
    });
    require(jpeg != nullptr &&
                jpeg->codecResult.roundTrip == snow::image::PixelRoundTrip::codec_artifact,
            QStringLiteral("JPEG artifact encoding failed: %1").arg(error));

    QImage decoded;
    sample.decodeNanoseconds = elapsed([&] {
        ++sample.decodeCount;
        decoded = pipeline::preview(*jpeg, source, cancellation, &error);
    });
    sample.jpegPreviewBytes = decoded.sizeInBytes();
    require(!decoded.isNull() && decoded.width() <= 2048 && decoded.height() <= 2048,
            QStringLiteral("JPEG preview decode failed: %1").arg(error));
    require(sample.decodeCount == 1,
            QStringLiteral("Exact and codec-artifact previews used the wrong decode routes"));

    sample.sourceReadCalls = sourceCounters.calls.load(std::memory_order_relaxed);
    sample.sourceRows = sourceCounters.rows.load(std::memory_order_relaxed);
    sample.encodeReadCalls = encodeCounters.calls.load(std::memory_order_relaxed);
    sample.encodeRows = encodeCounters.rows.load(std::memory_order_relaxed);
    sample.maximumRowBatch = std::max(sourceCounters.maximumBatch.load(std::memory_order_relaxed),
                                      encodeCounters.maximumBatch.load(std::memory_order_relaxed));
    require(sample.additionalSourceMaterializations == 0,
            QStringLiteral("The save pipeline materialized an additional full source raster"));
    require(sample.maximumRowBatch < scenario.sourceSize.height() ||
                scenario.sourceSize.height() == 1,
            QStringLiteral("The benchmark observed an unbounded full-source row request"));
    return sample;
}

Sample runOnWorker(const Scenario& scenario, const QImage& image) {
    QObject receiver;
    auto sample = std::make_shared<Sample>();
    bool complete = false;
    QString failure;
    const auto job = ScreenshotExportCoordinator::shared().submit(
        &receiver, ScreenshotExportCoordinator::Priority::Foreground,
        [scenario, image, sample](const ScreenshotExportCancellation& cancellation) {
            *sample = runSample(scenario, image, cancellation);
            return ScreenshotExportTaskResult{};
        },
        [&](ScreenshotExportTaskResult result) {
            failure = std::move(result.error);
            complete = true;
        });
    require(job.isValid(), QStringLiteral("The export benchmark worker queue is full"));
    QElapsedTimer timeout;
    timeout.start();
    while (!complete && timeout.elapsed() < 600'000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    require(complete, QStringLiteral("The export benchmark timed out"));
    require(failure.isEmpty(), failure);
    return *sample;
}

qint64 median(std::vector<qint64> values) {
    std::sort(values.begin(), values.end());
    return values[values.size() / 2];
}

double milliseconds(qint64 nanoseconds) {
    return double(nanoseconds) / 1'000'000.0;
}

void benchmarkPublication(int samples) {
    namespace transfer = screenshot_export_file_transfer;
    namespace storage = snow_shot::storage;
    QTemporaryDir root;
    require(root.isValid(), root.errorString());
    QDir out(root.path());
    QTemporaryDir cache(out.filePath(QStringLiteral("cache-XXXXXX")));
    require(cache.isValid(), cache.errorString());
    const auto measure = [&](const char* name, int count, const auto& publish) {
        std::vector<qint64> times;
        for (int sample = -1; sample < samples; ++sample) {
            QElapsedTimer timer;
            timer.start();
            for (int i = 0; i < count; ++i)
                publish(out.filePath(QStringLiteral("result-%1.png").arg(i)));
            if (sample >= 0)
                times.push_back(timer.nsecsElapsed());
            for (int i = 0; i < count; ++i)
                require(out.remove(QStringLiteral("result-%1.png").arg(i)),
                        QStringLiteral("remove benchmark output"));
        }
        std::cout << name << " files=" << count << " median_ms=" << std::fixed
                  << std::setprecision(3) << milliseconds(median(times)) << '\n';
    };

    // The compression editor retains a completed file for subsequent preview and export.
    QRandomGenerator random(42);
    for (const int mib : {1, 32}) {
        QFile source(cache.filePath(QStringLiteral("encoded")));
        require(source.open(QIODevice::WriteOnly), source.errorString());
        std::vector<quint32> block(1024 * 1024 / sizeof(quint32));
        for (int i = 0; i < mib; ++i) {
            random.generate(block.begin(), block.end());
            require(source.write(reinterpret_cast<const char*>(block.data()), 1024 * 1024) ==
                        1024 * 1024,
                    source.errorString());
        }
        source.close();
        std::cout << "encoded_mib=" << mib << ' ';
        measure("compression", 1, [&](const QString& path) {
            const auto result =
                transfer::publishExclusive(source.fileName(), path, [] { return false; });
            require(result.success, result.error);
        });
        std::cout << "encoded_mib=" << mib << ' ';
        measure("clipboard_file", 1, [&](const QString& path) {
            const auto result =
                transfer::publishClipboardFile(source.fileName(), path, [] { return false; });
            require(result.success, result.error);
        });
    }

    auto repository = storage::makeCaptureHistoryRepository(root.path());
    storage::CaptureHistoryDraft draft;
    draft.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    draft.contentKind = storage::CaptureHistoryContentKind::ResultOnly;
    draft.createdUtc = QDateTime::currentDateTimeUtc();
    draft.resultImage = makeImage({256, 144});
    draft.canvasBounds = draft.resultImage->rect();
    draft.selection.rectangle = draft.canvasBounds;
    draft.selection.shadowColor = Qt::black;
    draft.desktopGeometry = storage::CaptureHistoryDesktopGeometry{};
    const auto saved = repository->publish(std::move(draft)).get();
    require(saved.storage.success, saved.storage.error);
    repository->drain();
    measure("history_png", 64, [&](const QString& path) {
        const auto staging = transfer::newStagingPath(out);
        const auto copy =
            repository->copyResultPngPreservingRecord(saved.record, staging, [] { return false; });
        require(copy.success, copy.error);
        transfer::StagedFile file(staging);
        const auto result = file.publish(path, {});
        require(result.success, result.error);
    });
}

void report(const Scenario& scenario, const std::vector<Sample>& samples) {
    const auto values = [&](const auto& member) {
        std::vector<qint64> result;
        result.reserve(samples.size());
        for (const auto& sample : samples)
            result.push_back(member(sample));
        return result;
    };
    std::cout
        << std::left << std::setw(11) << scenario.name << ' ' << scenario.sourceSize.width() << 'x'
        << scenario.sourceSize.height() << " -> " << scenario.outputSize.width() << 'x'
        << scenario.outputSize.height() << std::fixed << std::setprecision(2) << " provisional_ms="
        << milliseconds(
               median(values([](const Sample& value) { return value.provisionalNanoseconds; })))
        << " resize_ms="
        << milliseconds(median(values([](const Sample& value) { return value.resizeNanoseconds; })))
        << " png_encode_ms=" << milliseconds(median(values([](const Sample& value) {
               return value.pngEncodeNanoseconds;
           })))
        << " exact_preview_ms=" << milliseconds(median(values([](const Sample& value) {
               return value.exactPreviewNanoseconds;
           })))
        << " exact_preview_mib="
        << double(median(values([](const Sample& value) { return value.exactPreviewBytes; }))) /
               (1024.0 * 1024.0)
        << " jpeg_encode_ms=" << milliseconds(median(values([](const Sample& value) {
               return value.jpegEncodeNanoseconds;
           })))
        << " jpeg_decode_ms="
        << milliseconds(median(values([](const Sample& value) { return value.decodeNanoseconds; })))
        << " jpeg_preview_mib="
        << double(median(values([](const Sample& value) { return value.jpegPreviewBytes; }))) /
               (1024.0 * 1024.0)
        << " source_read_calls="
        << median(values([](const Sample& value) { return value.sourceReadCalls; }))
        << " source_rows=" << median(values([](const Sample& value) { return value.sourceRows; }))
        << " encode_read_calls="
        << median(values([](const Sample& value) { return value.encodeReadCalls; }))
        << " encode_rows=" << median(values([](const Sample& value) { return value.encodeRows; }))
        << " max_row_batch="
        << median(values([](const Sample& value) { return value.maximumRowBatch; }))
        << " decode_count="
        << median(values([](const Sample& value) { return qint64(value.decodeCount); }))
        << " retained_raster_mib="
        << double(median(values([](const Sample& value) { return value.mappedBytes; }))) /
               (1024.0 * 1024.0)
        << " extra_source_materializations=" << median(values([](const Sample& value) {
               return qint64(value.additionalSourceMaterializations);
           }))
        << '\n';
}
} // namespace

int main(int argc, char* argv[]) {
#if defined(_DEBUG)
    std::cerr << "This benchmark must be built in Release mode\n";
    return 2;
#endif
    QCoreApplication application(argc, argv);
    QCommandLineParser parser;
    parser.addHelpOption();
    QCommandLineOption samplesOption(QStringLiteral("samples"),
                                     QStringLiteral("Samples per scenario (median is reported)."),
                                     QStringLiteral("count"), QStringLiteral("3"));
    parser.addOption(samplesOption);
    const QCommandLineOption publication(
        QStringLiteral("publication"),
        QStringLiteral("Measure cached image and history export only."));
    parser.addOption(publication);
    parser.process(application);
    bool validSamples = false;
    const int sampleCount = parser.value(samplesOption).toInt(&validSamples);
    if (!validSamples || sampleCount < 1 || sampleCount > 20) {
        std::cerr << "--samples must be between 1 and 20\n";
        return 2;
    }

    const std::vector<Scenario> scenarios{
        {"1080p", QSize(1920, 1080), QSize(1920, 1080), false},
        {"4k", QSize(3840, 2160), QSize(1920, 1080), false},
        {"8k", QSize(7680, 4320), QSize(3840, 2160), false},
        {"tall", QSize(1440, 12000), QSize(720, 6000), true},
        {"row-tall", QSize(1440, 12000), QSize(1440, 12000), true},
    };

    try {
        std::cout << "Save-to-File pipeline medians, samples=" << sampleCount << '\n';
        if (parser.isSet(publication)) {
            benchmarkPublication(sampleCount);
            return 0;
        }
        for (const auto& scenario : scenarios) {
            const QImage image = scenario.streaming ? QImage{} : makeImage(scenario.sourceSize);
            std::vector<Sample> samples;
            samples.reserve(size_t(sampleCount));
            for (int sample = 0; sample < sampleCount; ++sample)
                samples.push_back(runOnWorker(scenario, image));
            report(scenario, samples);
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
