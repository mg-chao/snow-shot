#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/screenshotencodingsettings.h"
#include "snow_shot/presentation/screenshothidpiimagescaling.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_draw_qt/snow_canvas_image.h"

#include "snowimageqtcodec.h"
#include "screenshotexportmemory_p.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/exportfilecache.h"
#include "snow_shot/diagnostics/diagnostics.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QColorSpace>
#include <QDir>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPointer>
#include <QFileInfo>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>
#include <QUuid>

#include <snow/image/codec.h>
#include <snow/image/format.h>

#include <array>
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <utility>
#include <vector>
#include <map>
#include <tuple>
#include <limits>

namespace {
enum class RequestPhase { Empty, Pending, Ready, Failed };
using DeliveryCancellation = std::shared_ptr<std::atomic_bool>;
constexpr qint64 kOutputReaderCacheBytes = 2 * 1024 * 1024;
constexpr qint64 kMaximumScaledOutputCacheBytes = 64 * 1024 * 1024;

// Workers retain callbacks until their inputs are no longer in use. A callback can own the
// artifact itself, so releasing the last worker lease must retire it on the GUI thread even
// after cancellation removed the artifact's reference to this subscriber list.
template <typename Subscriber> std::shared_ptr<std::vector<Subscriber>> makeSubscriberLease() {
    struct Lease final : QObject {
        std::vector<Subscriber> subscribers;
    };
    auto* lease = new Lease;
    return {&lease->subscribers, [lease](std::vector<Subscriber>*) {
                if (QThread::currentThread() == lease->thread()) {
                    delete lease;
                    return;
                }
                static_cast<void>(QMetaObject::invokeMethod(
                    lease, snow_shot::runtime::trackRuntimeWork([lease] { delete lease; }),
                    Qt::QueuedConnection));
            }};
}

// Queued deliveries must outlive the artifact without borrowing its QObject or Impl.
// Cancellation retires callbacks that have not started; an executing callback may finish.
template <Qt::ConnectionType Connection = Qt::AutoConnection, typename Callback,
          typename... Results>
bool dispatchResult(const DeliveryCancellation& cancelled, QObject* receiver, Callback callback,
                    Results... results) {
    if (cancelled->load() || receiver == nullptr || !callback)
        return false;
    const QPointer<QObject> guardedReceiver(receiver);
    auto deliver = [cancelled, guardedReceiver, callback = std::move(callback),
                    results = std::make_tuple(std::move(results)...)]() mutable {
        if (!cancelled->load() && guardedReceiver)
            std::apply(std::move(callback), std::move(results));
    };
    if (Connection == Qt::AutoConnection && QThread::currentThread() == receiver->thread()) {
        deliver();
        return true;
    }
    return QMetaObject::invokeMethod(
        receiver, snow_shot::runtime::trackRuntimeWork(std::move(deliver)), Qt::QueuedConnection);
}

int pngCompression(ScreenshotCompressionLevel level) {
    return ScreenshotImageFileService::encodeOptions(ScreenshotImageFileFormat::Png,
                                                     ScreenshotImageEncodingOptions{100, level})
        .compression_level;
}

ScreenshotExportEncodingResult encodePng(const ScreenshotImageRowSource& source,
                                         int compressionLevel) {
    if (!source.isValid()) {
        return {{}, QStringLiteral("The screenshot row source is unavailable")};
    }
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly)) {
        return {{}, QStringLiteral("The screenshot PNG buffer could not be opened")};
    }
    snow::image::EncodeOptions options = ScreenshotImageFileService::encodeOptions(
        ScreenshotImageFileFormat::Png, ScreenshotImageEncodingOptions{});
    options.compression_level = compressionLevel;
    QString error;
    if (!snow_shot::image_codec::encodeToDevice(source, &buffer, snow::image::Format::png, options,
                                                &error)) {
        return {{},
                error.isEmpty() ? QStringLiteral("The screenshot could not be PNG encoded")
                                : error};
    }
    auto prepared = snow_shot::storage::PreparedPngImage::fromBytes(
        source.size, std::make_shared<const QByteArray>(std::move(bytes)));
    if (!prepared.has_value()) {
        return {{}, QStringLiteral("The encoded screenshot PNG is invalid")};
    }
    return {std::move(*prepared), {}};
}

ScreenshotImageRowSource withCancellation(const ScreenshotImageRowSource& source,
                                          std::function<bool()> cancellation) {
    ScreenshotImageRowSource result = source;
    const auto sourceCancellation = source.cancellationRequested;
    result.cancellationRequested = [sourceCancellation, cancellation = std::move(cancellation)] {
        return (sourceCancellation && sourceCancellation()) || (cancellation && cancellation());
    };
    return result;
}

// An admitted, moderate-sized output is shared by every encoding and raster consumer. A failed
// cache allocation/admission is optional; large outputs keep the bounded streaming path.
std::optional<ScreenshotImageRowSource> cachedScaledOutputRows(const ScreenshotImageRowSource& rows,
                                                               QSize size) {
    const auto bytes = screenshot_pinned_render::rasterBytes(size);
    const auto working = snow_shot::image_codec::resizeWorkingBytes(rows.size, size);
    if (!bytes || !working || *bytes > kMaximumScaledOutputCacheBytes)
        return std::nullopt;
    struct Storage {
        std::shared_ptr<void> reservation;
        QImage image;
    };
    auto storage = std::make_unique<Storage>();
    std::shared_ptr<void> scratch;
    if (rows.reserveResources) {
        QString error;
        storage->reservation = rows.reserveResources(*bytes, 0, &error);
        if (!storage->reservation)
            return std::nullopt;
        qint64 scratchBytes = *working;
        if (!screenshot_pinned_render::addBytes(scratchBytes, kOutputReaderCacheBytes))
            return std::nullopt;
        scratch = rows.reserveResources(0, scratchBytes, &error);
        if (!scratch)
            return std::nullopt;
    }
    storage->image = snowCanvasAllocateImage(size, QImage::Format_RGBA8888);
    if (storage->image.isNull())
        return std::nullopt;
    if (!snow_shot::image_codec::resizeToRgba8(rows, size, storage->image.bits(),
                                               storage->image.bytesPerLine(),
                                               storage->image.sizeInBytes()) ||
        (rows.cancellationRequested && rows.cancellationRequested()))
        return ScreenshotImageRowSource{};
    const auto& pixels = storage->image;
    QImage image(
        pixels.constBits(), pixels.width(), pixels.height(), pixels.bytesPerLine(), pixels.format(),
        [](void* context) { delete static_cast<Storage*>(context); }, storage.get());
    if (image.isNull())
        return std::nullopt;
    storage.release();
    image.setColorSpace(QColorSpace::SRgb);
    auto result = snow_shot::image_codec::srgbRowSource(image);
    result.cancellationRequested = rows.cancellationRequested;
    result.reserveResources = rows.reserveResources;
    result.isKnownOpaque = rows.isKnownOpaque;
    return result;
}

ScreenshotImageRowSource scaledOutputRows(ScreenshotImageRowSource rows, QSize size) {
    if (!rows.isValid() || size.isEmpty())
        return {};
    if (size == rows.size)
        return rows;
    if (rows.cancellationRequested && rows.cancellationRequested())
        return {};
    if (auto cached = cachedScaledOutputRows(rows, size))
        return std::move(*cached);
    const auto resources = snow_shot::image_codec::resizeResources(rows.size, size);
    if (!resources || (rows.cancellationRequested && rows.cancellationRequested()))
        return {};
    std::shared_ptr<void> owner;
    if (rows.reserveResources) {
        QString error;
        qint64 retained = resources->retainedBytes;
        if (!screenshot_pinned_render::addBytes(retained, kOutputReaderCacheBytes))
            return {};
        owner = rows.reserveResources(retained, resources->scratchBytes, &error);
        if (!owner)
            return {};
    }
    auto scaled = snow_shot::image_codec::resizedRowSource(std::move(rows), size);
    if (owner && scaled.isValid()) {
        const auto readRows = std::move(scaled.readRows);
        scaled.readRows = [readRows, owner](int first, int count, qsizetype stride, uchar* output,
                                            qsizetype capacity) {
            return readRows(first, count, stride, output, capacity);
        };
        const auto readRegion = std::move(scaled.readRegion);
        scaled.readRegion = [readRegion, owner](QRect region, qsizetype stride, uchar* output,
                                                qsizetype capacity) {
            return readRegion(region, stride, output, capacity);
        };
    }
    return scaled;
}

QImage scaledOutputImage(QImage image, qreal scale,
                         const ScreenshotExportCancellation& cancellation) {
    const QSize size = screenshotHiDpiImageSize(image.size(), scale);
    if (image.isNull() || size.isEmpty() || cancellation.isCancellationRequested())
        return {};
    if (size == image.size())
        return image;
    auto rows = withCancellation(snow_shot::image_codec::srgbRowSource(image),
                                 [cancellation] { return cancellation.isCancellationRequested(); });
    QImage result = snowCanvasAllocateImage(size, QImage::Format_RGBA8888);
    if (result.isNull() ||
        !snow_shot::image_codec::resizeToRgba8(rows, size, result.bits(), result.bytesPerLine(),
                                               result.sizeInBytes()) ||
        cancellation.isCancellationRequested())
        return {};
    result.setColorSpace(QColorSpace::SRgb);
    return result;
}
} // namespace

void ScreenshotExportSource::prepareOutputScale() {
    if (m_outputScale == 1.0)
        return;
    if (!std::isfinite(m_outputScale) || m_outputScale <= 0.0 ||
        (m_outputScale > 1.0 && !m_rowSourceLoader)) {
        m_imageLoader = {};
        m_imageProducer = {};
        m_rowSourceFactory = {};
        m_rowSourceLoader = {};
        return;
    }
    const qreal scale = m_outputScale;
    if (!m_encodingCacheKey.isEmpty())
        m_encodingCacheKey += QByteArrayLiteral("/scale/") + QByteArray::number(scale, 'g', 17);
    if (m_rowSourceLoader)
        return;
    auto prepare = std::move(m_loadedImagePreparation);
    m_loadedImagePreparation = [prepare, scale](QImage image,
                                                const ScreenshotExportCancellation& cancellation) {
        if (prepare)
            image = prepare(std::move(image), cancellation);
        return scaledOutputImage(std::move(image), scale, cancellation);
    };
    auto working = std::move(m_loadedImageWorkingBytes);
    m_loadedImageWorkingBytes = [working, scale](QSize size) {
        qint64 bytes = working ? working(size) : 0;
        const QSize output = screenshotHiDpiImageSize(size, scale);
        const auto resize = snow_shot::image_codec::resizeWorkingBytes(size, output);
        const auto raster = screenshot_pinned_render::rasterBytes(output);
        if (!resize || !raster || !screenshot_pinned_render::addBytes(bytes, *resize) ||
            !screenshot_pinned_render::addBytes(bytes, *raster) ||
            !screenshot_pinned_render::addBytes(bytes, kOutputReaderCacheBytes))
            return std::numeric_limits<qint64>::max();
        return bytes;
    };
}

ScreenshotExportSource
ScreenshotExportSource::fromImage(QImage image,
                                  std::optional<ScreenshotClipboardPlacement> placement,
                                  std::optional<ScreenshotClipboardAppearance> appearance) {
    if (placement)
        placement->rasterSize = image.size();
    // The artifact acquires its image once and caches the prepared output. Move the input out
    // so a scaled export does not retain the original raster for the artifact's lifetime.
    auto source = fromImageLoader(
        [image = std::move(image)](QObject*, std::function<void(QImage)> complete) mutable {
            complete(std::exchange(image, {}));
            return true;
        });
    source.m_clipboardPlacement = std::move(placement);
    source.m_clipboardAppearance = std::move(appearance);
    return source;
}

ScreenshotExportSource
ScreenshotExportSource::fromArtifact(std::shared_ptr<ScreenshotExportArtifact> artifact) {
    if (!artifact || !artifact->isValid() || artifact->isCancelled())
        return {};
    ScreenshotExportSource source;
    source.m_clipboardPlacement = artifact->clipboardPlacement();
    source.m_clipboardAppearance = artifact->clipboardAppearance();
    source.m_imagePinPlacement = artifact->imagePinPlacement();
    source.m_rowSourceLoader = [artifact = std::move(artifact)](QObject* receiver, auto complete) {
        return artifact->requestRowSource(receiver, std::move(complete));
    };
    return source;
}

ScreenshotExportSource
ScreenshotExportSource::fromRowSourceLoader(RowSourceLoader loader, qint64 maximumImagePixels,
                                            std::optional<ImagePinPlacement> pinPlacement) {
    ScreenshotExportSource source;
    source.m_rowSourceLoader = std::move(loader);
    source.m_maximumImagePixels = maximumImagePixels;
    source.m_imagePinPlacement = std::move(pinPlacement);
    return source;
}

ScreenshotExportSource
ScreenshotExportSource::fromImageLoader(ImageLoader loader,
                                        std::optional<ScreenshotClipboardPlacement> placement,
                                        std::optional<ScreenshotClipboardAppearance> appearance) {
    return fromDeferredImage(std::move(loader), {}, {}, std::move(placement),
                             std::move(appearance));
}

ScreenshotExportSource
ScreenshotExportSource::fromDeferredImage(ImageLoader loader, ImagePreparation preparation,
                                          std::function<qint64(QSize)> workingBytes,
                                          std::optional<ScreenshotClipboardPlacement> placement,
                                          std::optional<ScreenshotClipboardAppearance> appearance) {
    ImageResultLoader loadResult;
    if (loader) {
        loadResult = [loader = std::move(loader)](QObject* receiver, auto complete) {
            return loader(receiver, [complete = std::move(complete)](QImage image) {
                complete({std::move(image), {}});
            });
        };
    }
    return fromDeferredImageResult(std::move(loadResult), std::move(preparation),
                                   std::move(workingBytes), std::move(placement),
                                   std::move(appearance));
}

ScreenshotExportSource ScreenshotExportSource::fromDeferredImageResult(
    ImageResultLoader loader, ImagePreparation preparation,
    std::function<qint64(QSize)> workingBytes,
    std::optional<ScreenshotClipboardPlacement> placement,
    std::optional<ScreenshotClipboardAppearance> appearance) {
    ScreenshotExportSource source;
    source.m_imageLoader = std::move(loader);
    source.m_clipboardPlacement = std::move(placement);
    source.m_clipboardAppearance = std::move(appearance);
    source.m_loadedImagePreparation = std::move(preparation);
    source.m_loadedImageWorkingBytes = std::move(workingBytes);
    return source;
}

ScreenshotExportSource
ScreenshotExportSource::fromProducer(ImageProducer producer, RowSourceFactory rowSourceFactory,
                                     std::optional<ScreenshotClipboardPlacement> placement,
                                     std::optional<ScreenshotClipboardAppearance> appearance) {
    ScreenshotExportSource source;
    source.m_imageProducer = std::move(producer);
    source.m_rowSourceFactory = std::move(rowSourceFactory);
    source.m_clipboardPlacement = std::move(placement);
    source.m_clipboardAppearance = std::move(appearance);
    return source;
}

ScreenshotExportSource ScreenshotExportSource::fromSharedProducer(
    ImageProducer producer, qint64 workingBytes,
    std::optional<ScreenshotClipboardPlacement> placement,
    std::optional<ScreenshotClipboardAppearance> appearance) {
    if (!producer)
        return {};
    struct SharedPixels {
        QMutex mutex;
        ImageProducer render;
        QImage image;
    };
    auto pixels = std::make_shared<SharedPixels>();
    pixels->render = std::move(producer);
    auto result = fromProducer(
        [pixels = std::move(pixels)](const ScreenshotExportCancellation& cancellation) {
            QMutexLocker lock(&pixels->mutex);
            if (cancellation.isCancellationRequested())
                return QImage{};
            if (pixels->image.isNull()) {
                auto image = pixels->render(cancellation);
                if (image.isNull() || cancellation.isCancellationRequested())
                    return QImage{};
                pixels->image = std::move(image);
                pixels->render = {};
            }
            return pixels->image;
        },
        {}, std::move(placement), std::move(appearance));
    result.m_renderingBytes = workingBytes;
    return result;
}

bool ScreenshotExportSource::isValid() const {
    return static_cast<bool>(m_imageLoader) || static_cast<bool>(m_imageProducer) ||
           static_cast<bool>(m_rowSourceFactory) || static_cast<bool>(m_rowSourceLoader);
}

struct ScreenshotExportArtifact::FileSource final {
    QSize pixelSize;
    snow_shot::storage::PreparedPngImage png;
    std::shared_ptr<QTemporaryDir> directory;
    QString path;
    QByteArray bytes;
    ScreenshotImageRowSource rows;
    screenshot_pdf::PreparedImage pdf;
    qint64 byteCount = 0;

    [[nodiscard]] std::optional<snow_shot::storage::PreparedPngPayload> originalPng() const {
        using namespace snow_shot::storage;
        if (png.isValid())
            return PreparedPngPayload(png);
        if (!bytes.isEmpty())
            return PreparedPngImage::fromBytes(pixelSize, bytes);
        return PreparedPngPayload::fromSpillFile(pixelSize, directory, path);
    }

    // Start with bounded encoded bytes; spill only large outputs to disk. Small
    // cold exports then require only the final file write, like the direct path.
    class Output final : public QIODevice {
      public:
        Output(FileSource& source, qsizetype limit) : m_source(source), m_limit(limit) {
            open(QIODevice::WriteOnly);
        }
        bool isSequential() const override {
            return true;
        }
        qint64 pos() const override {
            return m_position;
        }
        bool finish() {
            if (m_file.isOpen()) {
                if (!m_file.flush()) {
                    setErrorString(m_file.errorString());
                    return false;
                }
                m_source.byteCount = m_file.size();
                m_file.close();
            } else {
                m_source.bytes.squeeze();
                m_source.byteCount = m_source.bytes.size();
            }
            return true;
        }

      protected:
        qint64 readData(char*, qint64) override {
            return -1;
        }
        qint64 writeData(const char* data, qint64 size) override {
            if (!m_file.isOpen() && size <= m_limit - m_source.bytes.size()) {
                m_source.bytes.append(data, size);
                m_position += size;
                return size;
            }
            if (!m_file.isOpen()) {
                m_source.directory = std::make_shared<QTemporaryDir>(
                    snow_shot::storage::temporaryTemplate(QStringLiteral("snow-shot-export")));
                if (!m_source.directory->isValid()) {
                    setErrorString(m_source.directory->errorString());
                    return -1;
                }
                m_source.path = m_source.directory->filePath(QStringLiteral("encoded"));
                m_file.setFileName(m_source.path);
                if (!m_file.open(QIODevice::WriteOnly) ||
                    m_file.write(m_source.bytes) != m_source.bytes.size()) {
                    setErrorString(m_file.errorString());
                    return -1;
                }
                m_source.bytes = {};
            }
            const qint64 written = m_file.write(data, size);
            if (written > 0)
                m_position += written;
            if (written != size)
                setErrorString(m_file.errorString());
            return written;
        }

      private:
        FileSource& m_source;
        const qsizetype m_limit;
        qint64 m_position = 0;
        QFile m_file;
    };
};

struct ScreenshotExportArtifact::Impl final {
    struct ImageSubscriber final {
        QPointer<QObject> receiver;
        ImageCallback callback;
    };
    struct EncodingSubscriber final {
        QPointer<QObject> receiver;
        EncodingCallback callback;
    };
    struct ClipboardSubscriber final {
        QPointer<QObject> receiver;
        ClipboardCallback callback;
    };
    struct RowSourceSubscriber final {
        QPointer<QObject> receiver;
        RowSourceCallback callback;
    };

    Impl(ScreenshotExportSource value, ScreenshotCompressionLevel compression,
         PngCachePolicy policy)
        : source(std::move(value)), compressionLevel(compression),
          maximumPngBytes(std::max(qsizetype{0}, policy.maximumBytes)),
          encodingStarted(std::move(policy.encodingStarted)),
          maximumFileBytes(std::max(qint64{0}, policy.maximumFileBytes)),
          fileEncodingStarted(std::move(policy.fileEncodingStarted)) {}

    ScreenshotExportSource source;
    const ScreenshotCompressionLevel compressionLevel;
    const qsizetype maximumPngBytes;
    const std::function<void()> encodingStarted;
    const qint64 maximumFileBytes;
    const std::function<void(ScreenshotImageFileFormat)> fileEncodingStarted;
    using FileKey = std::tuple<ScreenshotImageFileFormat, int, int>;
    struct FileEncoding final {
        RequestPhase phase = RequestPhase::Empty;
        std::shared_ptr<FileSource> source;
        std::shared_ptr<std::vector<FileSourceCallback>> subscribers;
        ScreenshotExportJobHandle job;
        quint64 lastUsed = 0;
    };
    std::map<FileKey, FileEncoding> fileEncodings;
    quint64 pngUseSerial = 0;
    const QString diagnosticId = QUuid::createUuid().toString(QUuid::Id128);
    mutable QMutex mutex;
    snow_shot::storage::ScreenshotExportContext exportContext;
    const DeliveryCancellation cancelled = std::make_shared<std::atomic_bool>(false);
    RequestPhase imagePhase = RequestPhase::Empty;
    QImage image;
    QString imageError;
    std::vector<ImageSubscriber> imageSubscribers;
    RequestPhase rowSourcePhase = RequestPhase::Empty;
    ScreenshotImageRowSource rowSource;
    QString rowSourceError;
    std::vector<RowSourceSubscriber> rowSourceSubscribers;
    struct PngEncoding final {
        RequestPhase phase = RequestPhase::Empty;
        snow_shot::storage::PreparedPngImage image;
        std::shared_ptr<std::vector<EncodingSubscriber>> subscribers;
        std::shared_ptr<std::vector<ClipboardSubscriber>> clipboardSubscribers;
        bool preparesClipboard = false;
        bool modeSealed = false;
        bool foreground = false;
        ScreenshotExportJobHandle job;
        quint64 lastUsed = 0;
    };
    // The source pixels and PNG options other than compression are immutable.
    std::array<PngEncoding, 10> pngEncodings;

    // PNG compression levels are 0..9. std::array indexes with size_t.
    [[nodiscard]] PngEncoding& encodingAt(int level) {
        return pngEncodings[static_cast<std::size_t>(level)];
    }

    // Called under mutex. Pending encodings are never evicted; their subscribers
    // receive the result even when it is too large to retain in this cache.
    void retainPng(int level, const snow_shot::storage::PreparedPngImage& encoded) {
        auto& target = encodingAt(level);
        target.phase = RequestPhase::Empty;
        target.image = {};
        const qsizetype bytes = encoded.bytes().size();
        if (bytes > maximumPngBytes)
            return;
        makeMemoryRoom(bytes);
        target.phase = RequestPhase::Ready;
        target.image = encoded;
        target.lastUsed = ++pngUseSerial;
    }
    void makeMemoryRoom(qsizetype bytes) {
        qsizetype retained = 0;
        for (const auto& entry : pngEncodings)
            retained += entry.image.bytes().size();
        for (const auto& [key, entry] : fileEncodings) {
            Q_UNUSED(key);
            if (entry.source)
                retained += entry.source->bytes.size();
        }
        while (retained > maximumPngBytes - bytes) {
            PngEncoding* png = nullptr;
            FileEncoding* file = nullptr;
            quint64 oldest = std::numeric_limits<quint64>::max();
            for (auto& entry : pngEncodings) {
                if (entry.phase == RequestPhase::Ready && entry.lastUsed < oldest) {
                    png = &entry;
                    oldest = entry.lastUsed;
                }
            }
            for (auto& [key, entry] : fileEncodings) {
                Q_UNUSED(key);
                if (entry.phase == RequestPhase::Ready && !entry.source->bytes.isEmpty() &&
                    entry.lastUsed < oldest) {
                    file = &entry;
                    oldest = entry.lastUsed;
                }
            }
            if (file) {
                retained -= file->source->bytes.size();
                file->source.reset();
                file->phase = RequestPhase::Empty;
            } else if (png) {
                retained -= png->image.bytes().size();
                png->image = {};
                png->phase = RequestPhase::Empty;
            } else {
                break;
            }
        }
    }
    ScreenshotExportJobHandle imageJob;
    ScreenshotExportJobHandle rowSourceJob;
    std::vector<ScreenshotExportJobHandle> outputJobs;
};

// Only the participating commands keep a broker alive while its encoding is in flight.
struct ScreenshotExportArtifact::SharedEncodings final {
    std::map<QByteArray, std::weak_ptr<ScreenshotExportArtifact>> pending;
};

ScreenshotExportArtifact::SharedEncodings& ScreenshotExportArtifact::sharedEncodings() {
    Q_ASSERT(!QCoreApplication::instance() ||
             QThread::currentThread() == QCoreApplication::instance()->thread());
    static SharedEncodings encodings;
    return encodings;
}

std::shared_ptr<ScreenshotExportArtifact>
ScreenshotExportArtifact::encodingBroker(const ScreenshotImageRowSource& rows) {
    if (m_impl->source.m_encodingCacheKey.isEmpty())
        return {};
    QImage image = rows.backingImage;
    if (image.isNull()) {
        QMutexLocker lock(&m_impl->mutex);
        // Image-derived rows can convert premultiplied or wide-gamut pixels lazily, without an
        // RGBA backingImage. Retain their original snapshot and let the broker create its own
        // row reader and cancellation token. An arbitrary row factory may capture cancellation
        // inside its callbacks, so only its explicit backingImage can be shared this way.
        if (!m_impl->source.m_rowSourceFactory)
            image = m_impl->image;
    }
    if (image.isNull())
        return {};
    auto& pending = sharedEncodings().pending;
    std::erase_if(pending, [](const auto& entry) { return entry.second.expired(); });
    auto& slot = pending[m_impl->source.m_encodingCacheKey];
    if (auto active = slot.lock())
        return active;
    PngCachePolicy policy;
    policy.maximumBytes = m_impl->maximumPngBytes;
    policy.maximumFileBytes = m_impl->maximumFileBytes;
    policy.encodingStarted = m_impl->encodingStarted;
    policy.fileEncodingStarted = m_impl->fileEncodingStarted;
    // The broker only encodes. Prepare its independent lazy row reader once, without scheduling
    // another image job or converting the entire snapshot to RGBA.
    auto source =
        ScreenshotExportSource::fromProducer({}, [image = std::move(image)](std::function<bool()>) {
            return snow_shot::image_codec::srgbRowSource(image);
        });
    auto broker = std::make_shared<ScreenshotExportArtifact>(std::move(source),
                                                             m_impl->compressionLevel, policy);
    slot = broker;
    return broker;
}

ScreenshotExportArtifact::ScreenshotExportArtifact(ScreenshotExportSource source, QObject* parent)
    : ScreenshotExportArtifact(std::move(source),
                               ScreenshotImageFileService::compressionLevelForKey(
                                   snow_shot::storage::ScreenshotSettings().compressionLevel()),
                               parent) {}

ScreenshotExportArtifact::ScreenshotExportArtifact(ScreenshotExportSource source,
                                                   ScreenshotCompressionLevel compressionLevel,
                                                   QObject* parent)
    : ScreenshotExportArtifact(std::move(source), compressionLevel, PngCachePolicy{}, parent) {}

ScreenshotExportArtifact::ScreenshotExportArtifact(ScreenshotExportSource source,
                                                   ScreenshotCompressionLevel compressionLevel,
                                                   PngCachePolicy cachePolicy, QObject* parent)
    : QObject(parent),
      m_impl(std::make_unique<Impl>(std::move(source), compressionLevel, cachePolicy)) {
    assertOwnerThread();
    m_impl->source.prepareOutputScale();
}

void ScreenshotExportArtifact::assertOwnerThread() const {
    Q_ASSERT(QThread::currentThread() == thread());
    Q_ASSERT(!QCoreApplication::instance() || thread() == QCoreApplication::instance()->thread());
}

void ScreenshotExportArtifact::setExportContext(snow_shot::storage::ScreenshotExportContext names) {
    assertOwnerThread();
    QMutexLocker lock(&m_impl->mutex);
    m_impl->exportContext = std::move(names);
}

snow_shot::storage::ScreenshotExportContext ScreenshotExportArtifact::exportContext() const {
    assertOwnerThread();
    QMutexLocker lock(&m_impl->mutex);
    return m_impl->exportContext;
}

QString ScreenshotExportArtifact::diagnosticId() const {
    return m_impl->diagnosticId;
}

ScreenshotExportArtifact::~ScreenshotExportArtifact() {
    cancel();
}

bool ScreenshotExportArtifact::requestImage(QObject* receiver, ImageCallback callback) {
    assertOwnerThread();
    if (receiver == nullptr || !callback || m_impl == nullptr) {
        return false;
    }
    const auto cancelled = m_impl->cancelled;
    ScreenshotExportImageResult ready;
    bool dispatchReady = false;
    bool start = false;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load() || !m_impl->source.isValid()) {
            return false;
        }
        if (m_impl->imagePhase == RequestPhase::Ready) {
            ready.image = m_impl->image;
            ready.appearance = m_impl->source.m_clipboardAppearance;
            dispatchReady = true;
        } else if (m_impl->imagePhase == RequestPhase::Failed) {
            ready.error = m_impl->imageError;
            dispatchReady = true;
        } else {
            m_impl->imageSubscribers.push_back({receiver, std::move(callback)});
            if (m_impl->imagePhase == RequestPhase::Empty) {
                m_impl->imagePhase = RequestPhase::Pending;
                start = true;
            }
        }
    }
    if (dispatchReady) {
        dispatchResult(cancelled, receiver, std::move(callback), std::move(ready));
    } else if (start) {
        startImage();
    }
    return true;
}

bool ScreenshotExportArtifact::requestRowSource(QObject* receiver, RowSourceCallback callback) {
    assertOwnerThread();
    if (receiver == nullptr || !callback || m_impl == nullptr)
        return false;
    const auto cancelled = m_impl->cancelled;
    ScreenshotImageRowSource ready;
    QString readyError;
    bool dispatchReady = false;
    bool start = false;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load() || !m_impl->source.isValid())
            return false;
        if (m_impl->rowSourcePhase == RequestPhase::Ready) {
            ready = m_impl->rowSource;
            dispatchReady = true;
        } else if (m_impl->rowSourcePhase == RequestPhase::Failed) {
            readyError = m_impl->rowSourceError;
            dispatchReady = true;
        } else {
            m_impl->rowSourceSubscribers.push_back({receiver, std::move(callback)});
            if (m_impl->rowSourcePhase == RequestPhase::Empty) {
                m_impl->rowSourcePhase = RequestPhase::Pending;
                start = true;
            }
        }
    }
    if (dispatchReady) {
        dispatchResult(cancelled, receiver, std::move(callback), std::move(ready),
                       std::move(readyError));
    } else if (start) {
        startRowSource();
    }
    return true;
}

void ScreenshotExportArtifact::startRowSource() {
    const QPointer<ScreenshotExportArtifact> guarded(this);
    if (m_impl->source.m_rowSourceLoader) {
        if (!m_impl->source.m_rowSourceLoader(
                this, [guarded](ScreenshotImageRowSource rows, QString error) {
                    if (!guarded || guarded->isCancelled())
                        return;
                    rows = withCancellation(rows, [cancelled = guarded->m_impl->cancelled] {
                        return cancelled->load();
                    });
                    if (rows.isValid() && error.isEmpty() &&
                        guarded->m_impl->source.m_outputScale != 1.0)
                        guarded->prepareScaledRowSource(std::move(rows));
                    else
                        guarded->completeRowSource(std::move(rows), std::move(error));
                }))
            completeRowSource({}, QCoreApplication::translate("ScreenshotExportArtifact",
                                                              "Image source unavailable"));
        return;
    }
    if (!m_impl->source.m_rowSourceFactory) {
        if (!requestImage(this, [guarded](ScreenshotExportImageResult result) mutable {
                if (guarded.isNull())
                    return;
                if (result.succeeded())
                    guarded->startRowSourceFromImage(std::move(result.image));
                else
                    guarded->completeRowSource({}, std::move(result.error));
            })) {
            completeRowSource({},
                              QStringLiteral("The screenshot image request could not be started"));
        }
        return;
    }

    const auto factory = m_impl->source.m_rowSourceFactory;
    auto rows = std::make_shared<ScreenshotImageRowSource>();
    const ScreenshotExportJobHandle job = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [factory, rows](const ScreenshotExportCancellation& cancellation) {
            *rows = withCancellation(
                factory([cancellation] { return cancellation.isCancellationRequested(); }),
                [cancellation] { return cancellation.isCancellationRequested(); });
            return rows->isValid() ? ScreenshotExportTaskResult{}
                                   : ScreenshotExportTaskResult::failure(
                                         cancellation.isCancellationRequested()
                                             ? ScreenshotExportFailureStage::Cancelled
                                             : ScreenshotExportFailureStage::Source,
                                         QCoreApplication::translate("ScreenshotExportArtifact",
                                                                     "Image source unavailable"));
        },
        [guarded, rows](ScreenshotExportTaskResult result) mutable {
            if (!guarded.isNull()) {
                if (result.succeeded() && guarded->m_impl->source.m_outputScale != 1.0)
                    guarded->prepareScaledRowSource(std::move(*rows));
                else
                    guarded->completeRowSource(result.succeeded() ? std::move(*rows)
                                                                  : ScreenshotImageRowSource{},
                                               std::move(result.error));
            }
        });
    if (!job.isValid()) {
        completeRowSource({}, QCoreApplication::translate("ScreenshotExportArtifact",
                                                          "The screenshot export queue is full"));
        return;
    }
    bool retained = false;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (!m_impl->cancelled->load() && m_impl->rowSourcePhase == RequestPhase::Pending) {
            m_impl->rowSourceJob = job;
            retained = true;
        }
    }
    if (!retained)
        job.cancel();
}

void ScreenshotExportArtifact::prepareScaledRowSource(ScreenshotImageRowSource source) {
    const qreal scale = m_impl->source.m_outputScale;
    QSize size = screenshotHiDpiImageSize(source.size, scale);
    if (scale > 1.0 && source.size.width() * scale <= std::numeric_limits<int>::max() &&
        source.size.height() * scale <= std::numeric_limits<int>::max())
        size = source.size * scale;
    if (source.size == size) {
        completeRowSource(std::move(source), {});
        return;
    }
    const auto resize = snow_shot::image_codec::resizeResources(source.size, size);
    const auto raster = screenshot_pinned_render::rasterBytes(size);
    qint64 workingBytes = kOutputReaderCacheBytes;
    if (!resize || !raster ||
        !screenshot_pinned_render::addBytes(workingBytes, resize->retainedBytes) ||
        !screenshot_pinned_render::addBytes(workingBytes, resize->scratchBytes) ||
        (*raster <= kMaximumScaledOutputCacheBytes &&
         !screenshot_pinned_render::addBytes(workingBytes, *raster))) {
        completeRowSource({}, QCoreApplication::translate("ScreenshotExportArtifact",
                                                          "Image source unavailable"));
        return;
    }
    // Factory dimensions are only known after acquisition. Admit the complete bounded resize
    // working set before allocating pixels, including sources without a private reservation hook.
    auto rows = std::make_shared<ScreenshotImageRowSource>();
    const QPointer<ScreenshotExportArtifact> guarded(this);
    auto job = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [source = std::move(source), rows, size](const ScreenshotExportCancellation& cancellation) {
            *rows = scaledOutputRows(
                withCancellation(source,
                                 [cancellation] { return cancellation.isCancellationRequested(); }),
                size);
            return rows->isValid() ? ScreenshotExportTaskResult{}
                                   : ScreenshotExportTaskResult::failure(
                                         cancellation.isCancellationRequested()
                                             ? ScreenshotExportFailureStage::Cancelled
                                             : ScreenshotExportFailureStage::Source,
                                         QCoreApplication::translate("ScreenshotExportArtifact",
                                                                     "Image source unavailable"));
        },
        [guarded, rows](ScreenshotExportTaskResult result) {
            if (guarded && !guarded->isCancelled())
                guarded->completeRowSource(result.succeeded() ? std::move(*rows)
                                                              : ScreenshotImageRowSource{},
                                           std::move(result.error));
        },
        workingBytes);
    if (!job.isValid()) {
        completeRowSource({}, QCoreApplication::translate("ScreenshotExportArtifact",
                                                          "The screenshot export queue is full"));
        return;
    }
    QMutexLocker lock(&m_impl->mutex);
    if (m_impl->cancelled->load() || m_impl->rowSourcePhase != RequestPhase::Pending)
        job.cancel();
    else
        m_impl->rowSourceJob = job;
}

void ScreenshotExportArtifact::startRowSourceFromImage(QImage image) {
    const QPointer<ScreenshotExportArtifact> guarded(this);
    auto rows = std::make_shared<ScreenshotImageRowSource>();
    const ScreenshotExportJobHandle job = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [image = std::move(image), rows](const ScreenshotExportCancellation& cancellation) {
            if (!cancellation.isCancellationRequested()) {
                *rows =
                    withCancellation(snow_shot::image_codec::srgbRowSource(image), [cancellation] {
                        return cancellation.isCancellationRequested();
                    });
            }
            return rows->isValid() ? ScreenshotExportTaskResult{}
                                   : ScreenshotExportTaskResult::failure(
                                         cancellation.isCancellationRequested()
                                             ? ScreenshotExportFailureStage::Cancelled
                                             : ScreenshotExportFailureStage::Source,
                                         QCoreApplication::translate("ScreenshotExportArtifact",
                                                                     "Image source unavailable"));
        },
        [guarded, rows](ScreenshotExportTaskResult result) mutable {
            if (!guarded.isNull()) {
                guarded->completeRowSource(result.succeeded() ? std::move(*rows)
                                                              : ScreenshotImageRowSource{},
                                           std::move(result.error));
            }
        });
    if (!job.isValid()) {
        completeRowSource({}, QCoreApplication::translate("ScreenshotExportArtifact",
                                                          "The screenshot export queue is full"));
        return;
    }
    bool retained = false;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (!m_impl->cancelled->load() && m_impl->rowSourcePhase == RequestPhase::Pending) {
            m_impl->rowSourceJob = job;
            retained = true;
        }
    }
    if (!retained)
        job.cancel();
}

void ScreenshotExportArtifact::completeRowSource(ScreenshotImageRowSource source, QString error) {
    assertOwnerThread();
    std::vector<Impl::RowSourceSubscriber> subscribers;
    const auto cancelled = m_impl->cancelled;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load() || m_impl->rowSourcePhase != RequestPhase::Pending)
            return;
        if (source.isValid() && error.isEmpty()) {
            m_impl->rowSourcePhase = RequestPhase::Ready;
            m_impl->rowSource = source;
        } else {
            m_impl->rowSourcePhase = RequestPhase::Failed;
            m_impl->rowSourceError =
                error.isEmpty() ? QStringLiteral("The screenshot row source is unavailable")
                                : std::move(error);
            error = m_impl->rowSourceError;
        }
        subscribers = std::move(m_impl->rowSourceSubscribers);
        m_impl->rowSourceSubscribers.clear();
    }
    for (auto& subscriber : subscribers)
        dispatchResult(cancelled, subscriber.receiver, std::move(subscriber.callback), source,
                       error);
}

void ScreenshotExportArtifact::startImage() {
    const QPointer<ScreenshotExportArtifact> guarded(this);
    if (m_impl->source.m_rowSourceLoader ||
        (m_impl->source.m_outputScale != 1.0 && m_impl->source.m_rowSourceFactory)) {
        if (!requestRowSource(this, [guarded](ScreenshotImageRowSource rows, QString error) {
                if (!guarded || guarded->isCancelled())
                    return;
                if (!rows.isValid()) {
                    guarded->completeImage({{}, std::move(error)});
                    return;
                }
                const auto limit = guarded->m_impl->source.m_maximumImagePixels;
                if (limit && qint64(rows.size.width()) * rows.size.height() > *limit) {
                    guarded->completeImage({{},
                                            QCoreApplication::translate(
                                                "ScreenshotSaveAsFileDialog",
                                                "The image dimensions exceed the export limit")});
                    return;
                }
                if (!rows.backingImage.isNull()) {
                    guarded->completeImage({std::move(rows.backingImage), {}});
                    return;
                }
                // Materialize the scaled rows only. The native scrolling canvas may be much
                // larger, and rebuilding it would repeat the resize already used by encoders.
                const auto bytes = screenshot_pinned_render::rasterBytes(rows.size);
                auto job = ScreenshotExportCoordinator::shared().submit(
                    guarded, ScreenshotExportCoordinator::Priority::Foreground,
                    [rows](const ScreenshotExportCancellation& cancellation) {
                        ScreenshotExportTaskResult result;
                        auto input = withCancellation(rows, [cancellation] {
                            return cancellation.isCancellationRequested();
                        });
                        if (!input.cancellationRequested()) {
                            result.image =
                                snowCanvasAllocateImage(input.size, QImage::Format_RGBA8888);
                            for (int first = 0;
                                 !result.image.isNull() && first < input.size.height();
                                 first += 64) {
                                const int count = std::min(64, input.size.height() - first);
                                const auto stride = result.image.bytesPerLine();
                                if (input.cancellationRequested() ||
                                    !input.readRows(first, count, stride,
                                                    result.image.scanLine(first),
                                                    result.image.sizeInBytes() - first * stride))
                                    result.image = {};
                            }
                            if (!result.image.isNull() && !input.cancellationRequested())
                                result.image.setColorSpace(QColorSpace::SRgb);
                            else
                                result.image = {};
                        }
                        return result;
                    },
                    [guarded](ScreenshotExportTaskResult result) {
                        if (guarded && !guarded->isCancelled())
                            guarded->completeImage(
                                {std::move(result.image), std::move(result.error)});
                    },
                    bytes.value_or(std::numeric_limits<qint64>::max()));
                if (!job.isValid())
                    guarded->completeImage(
                        {{},
                         QCoreApplication::translate("ScreenshotExportArtifact",
                                                     "The screenshot export queue is full")});
                else {
                    QMutexLocker lock(&guarded->m_impl->mutex);
                    if (guarded->m_impl->cancelled->load())
                        job.cancel();
                    else
                        guarded->m_impl->imageJob = job;
                }
            }))
            completeImage({{}, QStringLiteral("The screenshot row source is unavailable")});
        return;
    }
    if (m_impl->source.m_imageLoader) {
        const bool scheduled =
            m_impl->source.m_imageLoader(this, [guarded](ScreenshotExportImageResult result) {
                if (guarded && !guarded->isCancelled()) {
                    if (guarded->m_impl->source.m_loadedImagePreparation && result.succeeded())
                        guarded->prepareLoadedImage(std::move(result));
                    else
                        guarded->completeImage(std::move(result));
                }
            });
        if (!scheduled) {
            completeImage(
                {{}, QStringLiteral("The screenshot image request could not be started")});
        }
        return;
    }
    if (!m_impl->source.m_imageProducer) {
        completeImage({{}, QStringLiteral("The screenshot image source is unavailable")});
        return;
    }
    const auto producer = m_impl->source.m_imageProducer;
    const ScreenshotExportJobHandle job = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [producer](const ScreenshotExportCancellation& cancellation) {
            ScreenshotExportTaskResult result;
            result.image = producer(cancellation);
            if (result.image.isNull()) {
                return ScreenshotExportTaskResult::failure(
                    cancellation.isCancellationRequested() ? ScreenshotExportFailureStage::Cancelled
                                                           : ScreenshotExportFailureStage::Render,
                    cancellation.isCancellationRequested()
                        ? QStringLiteral("The screenshot image request was cancelled")
                        : QStringLiteral("The screenshot image could not be rendered"));
            }
            return result;
        },
        [guarded](ScreenshotExportTaskResult result) mutable {
            if (!guarded.isNull()) {
                if (result.succeeded() && !result.image.isNull() &&
                    guarded->m_impl->source.m_loadedImagePreparation)
                    guarded->prepareLoadedImage({std::move(result.image), {}});
                else
                    guarded->completeImage(
                        {result.succeeded() ? std::move(result.image) : QImage{}, result.error});
            }
        },
        m_impl->source.m_renderingBytes);
    if (!job.isValid()) {
        completeImage({{},
                       QCoreApplication::translate("ScreenshotExportArtifact",
                                                   "The screenshot export queue is full")});
        return;
    }
    bool retained = false;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (!m_impl->cancelled->load() && m_impl->imagePhase == RequestPhase::Pending) {
            m_impl->imageJob = job;
            retained = true;
        }
    }
    if (!retained)
        job.cancel();
}

void ScreenshotExportArtifact::prepareLoadedImage(ScreenshotExportImageResult loaded) {
    auto& image = loaded.image;
    assertOwnerThread();
    const QPointer<ScreenshotExportArtifact> guarded(this);
    const qint64 workingBytes = m_impl->source.m_loadedImageWorkingBytes
                                    ? m_impl->source.m_loadedImageWorkingBytes(image.size())
                                    : 0;
    const auto job = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [image = std::move(image), prepare = m_impl->source.m_loadedImagePreparation](
            const ScreenshotExportCancellation& cancellation) mutable {
            ScreenshotExportTaskResult result;
            if (!cancellation.isCancellationRequested())
                result.image = prepare(std::move(image), cancellation);
            if (cancellation.isCancellationRequested())
                return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::Cancelled,
                                                           {});
            return result;
        },
        [guarded,
         appearance = std::move(loaded.appearance)](ScreenshotExportTaskResult result) mutable {
            if (guarded && !guarded->isCancelled())
                guarded->completeImage(
                    {std::move(result.image), std::move(result.error), std::move(appearance)});
        },
        workingBytes);
    if (!job.isValid()) {
        completeImage({{},
                       QCoreApplication::translate("ScreenshotExportArtifact",
                                                   "The screenshot export queue is full")});
        return;
    }
    QMutexLocker lock(&m_impl->mutex);
    if (m_impl->cancelled->load() || m_impl->imagePhase != RequestPhase::Pending)
        job.cancel();
    else
        m_impl->imageJob = job;
}

void ScreenshotExportArtifact::completeImage(ScreenshotExportImageResult result) {
    assertOwnerThread();
    std::vector<Impl::ImageSubscriber> subscribers;
    const auto cancelled = m_impl->cancelled;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load() || m_impl->imagePhase != RequestPhase::Pending) {
            return;
        }
        if (result.succeeded()) {
            m_impl->imagePhase = RequestPhase::Ready;
            m_impl->image = result.image;
            auto& appearance = m_impl->source.m_clipboardAppearance;
            if (!appearance)
                appearance = std::move(result.appearance);
            if (appearance)
                appearance->rasterSize = result.image.size();
            result.appearance = appearance;
        } else {
            m_impl->imagePhase = RequestPhase::Failed;
            m_impl->imageError = result.error.isEmpty()
                                     ? QStringLiteral("The screenshot image is unavailable")
                                     : result.error;
            result.error = m_impl->imageError;
        }
        subscribers = std::move(m_impl->imageSubscribers);
        m_impl->imageSubscribers.clear();
    }
    snow_shot::diagnostics::DiagnosticsService::instance().record(
        result.succeeded() ? QtInfoMsg : QtWarningMsg, QStringLiteral("snow_shot.export"),
        QStringLiteral("export.image_finished"), result.error,
        {{QStringLiteral("operation"), diagnosticId()},
         {QStringLiteral("outcome"),
          result.succeeded() ? QStringLiteral("succeeded") : QStringLiteral("failed")},
         {QStringLiteral("width"), result.image.width()},
         {QStringLiteral("height"), result.image.height()}});
    for (auto& subscriber : subscribers) {
        auto delivered = result;
        dispatchResult(cancelled, subscriber.receiver, std::move(subscriber.callback),
                       std::move(delivered));
    }
}

bool ScreenshotExportArtifact::shouldCachePng(QSize pixelSize) const {
    assertOwnerThread();
    // Use the uncompressed footprint before starting work. The actual PNG size
    // is checked separately when retaining the result (including PNG overhead).
    return pixelSize.width() > 0 && pixelSize.height() > 0 &&
           qint64(pixelSize.width()) * pixelSize.height() <= m_impl->maximumPngBytes / 4;
}

snow_shot::storage::PreparedPngImage
ScreenshotExportArtifact::cachedPng(ScreenshotCompressionLevel compression) {
    assertOwnerThread();
    QMutexLocker lock(&m_impl->mutex);
    auto& entry = m_impl->encodingAt(pngCompression(compression));
    if (m_impl->cancelled->load() || entry.phase != RequestPhase::Ready)
        return {};
    entry.lastUsed = ++m_impl->pngUseSerial;
    return entry.image;
}

bool ScreenshotExportArtifact::requestCanonicalPng(QObject* receiver, EncodingCallback callback) {
    assertOwnerThread();
    return requestPng(receiver, m_impl->compressionLevel, std::move(callback));
}

bool ScreenshotExportArtifact::requestPng(QObject* receiver, ScreenshotCompressionLevel compression,
                                          EncodingCallback callback) {
    assertOwnerThread();
    if (receiver == nullptr || !callback || m_impl == nullptr) {
        return false;
    }
    const auto cancelled = m_impl->cancelled;
    const int compressionLevel = pngCompression(compression);
    ScreenshotExportEncodingResult ready;
    bool dispatchReady = false;
    bool start = false;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load() || !m_impl->source.isValid()) {
            return false;
        }
        if (m_impl->encodingAt(compressionLevel).phase == RequestPhase::Ready) {
            ready.image = m_impl->encodingAt(compressionLevel).image;
            m_impl->encodingAt(compressionLevel).lastUsed = ++m_impl->pngUseSerial;
            dispatchReady = true;
        } else {
            auto& pending = m_impl->encodingAt(compressionLevel);
            if (!pending.subscribers)
                pending.subscribers = makeSubscriberLease<Impl::EncodingSubscriber>();
            pending.subscribers->push_back({receiver, std::move(callback)});
            if (m_impl->encodingAt(compressionLevel).phase == RequestPhase::Empty) {
                m_impl->encodingAt(compressionLevel).phase = RequestPhase::Pending;
                m_impl->encodingAt(compressionLevel).job = {};
                m_impl->encodingAt(compressionLevel).modeSealed = false;
                start = true;
            }
        }
    }
    if (dispatchReady) {
        dispatchResult(cancelled, receiver, std::move(callback), std::move(ready));
    } else if (start) {
        startPng(compressionLevel);
    }
    return true;
}

void ScreenshotExportArtifact::startPng(int compressionLevel) {
    const QPointer<ScreenshotExportArtifact> guarded(this);
    if (!requestRowSource(this, [guarded, compressionLevel](ScreenshotImageRowSource source,
                                                            QString error) mutable {
            if (!guarded.isNull()) {
                if (source.isValid() && error.isEmpty())
                    guarded->startPngFromRows(compressionLevel, std::move(source));
                else
                    guarded->completePng(compressionLevel, {{}, std::move(error)});
            }
        })) {
        completePng(compressionLevel,
                    {{}, QStringLiteral("The screenshot row source request could not be started")});
    }
}

void ScreenshotExportArtifact::startPngFromRows(int compressionLevel,
                                                ScreenshotImageRowSource source) {
    std::shared_ptr<std::vector<Impl::EncodingSubscriber>> subscribers;
    std::shared_ptr<std::vector<Impl::ClipboardSubscriber>> clipboardSubscribers;
    bool preparesClipboard = false;
    bool foreground = false;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load() ||
            m_impl->encodingAt(compressionLevel).phase != RequestPhase::Pending)
            return;
        auto& pending = m_impl->encodingAt(compressionLevel);
        // Late subscribers join these same lease holders while the worker reads. Seal the
        // chosen mode before submit exposes a running job without its retained handle.
        if (!pending.subscribers)
            pending.subscribers = makeSubscriberLease<Impl::EncodingSubscriber>();
        if (!pending.clipboardSubscribers)
            pending.clipboardSubscribers = makeSubscriberLease<Impl::ClipboardSubscriber>();
        subscribers = pending.subscribers;
        clipboardSubscribers = pending.clipboardSubscribers;
        preparesClipboard = pending.preparesClipboard;
        foreground = pending.foreground;
        pending.modeSealed = true;
    }
    const QPointer<ScreenshotExportArtifact> guarded(this);
    if (!preparesClipboard) {
        if (auto broker = encodingBroker(source)) {
            auto compression = ScreenshotCompressionLevel::Medium;
            for (const auto candidate :
                 {ScreenshotCompressionLevel::Low, ScreenshotCompressionLevel::Medium,
                  ScreenshotCompressionLevel::High})
                if (pngCompression(candidate) == compressionLevel)
                    compression = candidate;
            const bool accepted = broker->requestPng(
                broker.get(), compression,
                [broker, guarded, compressionLevel](ScreenshotExportEncodingResult result) {
                    if (guarded && !guarded->isCancelled())
                        guarded->completePng(compressionLevel, std::move(result));
                });
            if (!accepted)
                completePng(compressionLevel,
                            {{},
                             QCoreApplication::translate("ScreenshotExportArtifact",
                                                         "The screenshot export queue is full")});
            return;
        }
    }
    auto encoded = std::make_shared<ScreenshotExportEncodingResult>();
    auto clipboard = preparesClipboard ? std::make_shared<ScreenshotClipboardPayload>() : nullptr;
    const qint64 workingBytes = screenshot_export_memory::encodingWorkingBytes(
        source.size, ScreenshotImageFileFormat::Png,
        ScreenshotImageEncodingOptions{100, m_impl->compressionLevel},
        std::numeric_limits<qint64>::max(), preparesClipboard);
    const ScreenshotExportJobHandle job = ScreenshotExportCoordinator::shared().submit(
        this,
        foreground ? ScreenshotExportCoordinator::Priority::Foreground
                   : ScreenshotExportCoordinator::Priority::Background,
        [source = std::move(source), encoded, subscribers, clipboardSubscribers, clipboard,
         observed = m_impl->encodingStarted, compression = m_impl->compressionLevel,
         placement = m_impl->source.m_clipboardPlacement,
         appearance = m_impl->source.m_clipboardAppearance,
         compressionLevel](const ScreenshotExportCancellation& cancellation) {
            // Subscriber callbacks own any consumer output leases. Keep them
            // alive until the encoder unwinds, even after artifact cancellation.
            Q_UNUSED(subscribers);
            Q_UNUSED(clipboardSubscribers);
            if (cancellation.isCancellationRequested()) {
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Cancelled,
                    QStringLiteral("The screenshot PNG encoding was cancelled"));
            }
            if (observed)
                observed();
            auto rows = withCancellation(
                source, [&cancellation] { return cancellation.isCancellationRequested(); });
            if (clipboard) {
                *clipboard = ScreenshotClipboardService::prepare(
                    rows, ScreenshotImageEncodingOptions{100, compression}, placement, appearance);
                if (!clipboard->pngBytes().isEmpty()) {
                    auto png = snow_shot::storage::PreparedPngImage::fromBytes(
                        rows.size, std::make_shared<const QByteArray>(clipboard->pngBytes()));
                    if (png)
                        encoded->image = std::move(*png);
                }
                if (!encoded->succeeded())
                    encoded->error = QStringLiteral("The screenshot PNG is unavailable");
            } else {
                *encoded = encodePng(rows, compressionLevel);
            }
            if (cancellation.isCancellationRequested())
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Cancelled,
                    QStringLiteral("The screenshot PNG encoding was cancelled"));
            return encoded->succeeded() ? ScreenshotExportTaskResult{}
                                        : ScreenshotExportTaskResult::failure(
                                              ScreenshotExportFailureStage::Render, encoded->error);
        },
        [guarded, encoded, clipboard, compressionLevel](ScreenshotExportTaskResult result) mutable {
            if (!guarded.isNull()) {
                guarded->completePng(compressionLevel,
                                     result.succeeded()
                                         ? std::move(*encoded)
                                         : ScreenshotExportEncodingResult{{}, result.error},
                                     result.succeeded() ? std::move(clipboard) : nullptr);
            }
        },
        workingBytes);
    if (!job.isValid()) {
        completePng(compressionLevel,
                    {{},
                     QCoreApplication::translate("ScreenshotExportArtifact",
                                                 "The screenshot export queue is full")});
        return;
    }
    bool retained = false;
    bool promote = false;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (!m_impl->cancelled->load() &&
            m_impl->encodingAt(compressionLevel).phase == RequestPhase::Pending) {
            m_impl->encodingAt(compressionLevel).job = job;
            promote = m_impl->encodingAt(compressionLevel).foreground;
            retained = true;
        }
    }
    if (!retained)
        job.cancel();
    else if (promote)
        job.promoteToForeground();
}

void ScreenshotExportArtifact::completePng(int compressionLevel,
                                           ScreenshotExportEncodingResult result,
                                           std::shared_ptr<ScreenshotClipboardPayload> clipboard) {
    assertOwnerThread();
    std::vector<Impl::EncodingSubscriber> subscribers;
    std::vector<Impl::ClipboardSubscriber> clipboardSubscribers;
    const QPointer<ScreenshotExportArtifact> guarded(this);
    const auto cancelled = m_impl->cancelled;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load() ||
            m_impl->encodingAt(compressionLevel).phase != RequestPhase::Pending) {
            return;
        }
        if (result.succeeded()) {
            m_impl->retainPng(compressionLevel, result.image);
        } else {
            // Only successful encodings are cached. A new user request may retry a
            // transient queue/read failure; current subscribers all receive this failure.
            m_impl->encodingAt(compressionLevel).phase = RequestPhase::Empty;
            if (result.error.isEmpty())
                result.error = QStringLiteral("The screenshot PNG is unavailable");
        }
        if (auto pending = std::move(m_impl->encodingAt(compressionLevel).subscribers))
            subscribers = std::move(*pending);
        if (auto pending = std::move(m_impl->encodingAt(compressionLevel).clipboardSubscribers))
            clipboardSubscribers = std::move(*pending);
        m_impl->encodingAt(compressionLevel).preparesClipboard = false;
        m_impl->encodingAt(compressionLevel).modeSealed = false;
        m_impl->encodingAt(compressionLevel).foreground = false;
    }
    if (!clipboardSubscribers.empty()) {
        if (!result.succeeded() || !clipboard || !clipboard->isValid()) {
            const auto error =
                result.error.isEmpty()
                    ? QCoreApplication::translate("ScreenshotExportArtifact",
                                                  "The screenshot clipboard payload is invalid")
                    : result.error;
            for (auto& subscriber : clipboardSubscribers)
                dispatchResult(cancelled, subscriber.receiver, std::move(subscriber.callback),
                               ScreenshotExportClipboardResult{{}, error});
        } else {
            struct PendingNative final {
                DeliveryCancellation cancelled;
                Impl::ClipboardSubscriber first;
                std::shared_ptr<ScreenshotClipboardPayload> prototype;
                size_t remaining = 0;
                void deliverFirst() {
                    dispatchResult(cancelled, first.receiver, std::move(first.callback),
                                   ScreenshotExportClipboardResult{std::move(*prototype), {}});
                }
            };
            auto pending = std::make_shared<PendingNative>();
            pending->cancelled = cancelled;
            pending->first = std::move(clipboardSubscribers.front());
            pending->prototype = std::move(clipboard);
            pending->remaining = clipboardSubscribers.size() - 1;
            if (pending->remaining == 0) {
                pending->deliverFirst();
            } else {
                // The first consumer owns the original native allocation. Keep it immutable
                // until clones retire, then move it; canonical PNG is the only persistent cache.
                for (size_t index = 1; index < clipboardSubscribers.size(); ++index) {
                    auto subscriber = std::make_shared<Impl::ClipboardSubscriber>(
                        std::move(clipboardSubscribers[index]));
                    auto cloned = std::make_shared<ScreenshotClipboardPayload>();
                    const auto complete = [pending, subscriber,
                                           cloned](ScreenshotExportTaskResult nativeResult) {
                        dispatchResult(pending->cancelled, subscriber->receiver,
                                       std::move(subscriber->callback),
                                       ScreenshotExportClipboardResult{
                                           nativeResult.succeeded() ? std::move(*cloned)
                                                                    : ScreenshotClipboardPayload{},
                                           nativeResult.error});
                        if (--pending->remaining == 0)
                            pending->deliverFirst();
                    };
                    const auto job =
                        guarded
                            ? ScreenshotExportCoordinator::shared().submit(
                                  guarded, ScreenshotExportCoordinator::Priority::Foreground,
                                  [pending, cloned,
                                   subscriber](const ScreenshotExportCancellation& cancellation) {
                                      Q_UNUSED(subscriber);
                                      if (cancellation.isCancellationRequested())
                                          return ScreenshotExportTaskResult::failure(
                                              ScreenshotExportFailureStage::Cancelled, {});
                                      *cloned = ScreenshotClipboardService::clonePrepared(
                                          *pending->prototype);
                                      return cloned->isValid() &&
                                                     !cancellation.isCancellationRequested()
                                                 ? ScreenshotExportTaskResult{}
                                                 : ScreenshotExportTaskResult::failure(
                                                       ScreenshotExportFailureStage::Clipboard,
                                                       QCoreApplication::translate(
                                                           "ScreenshotExportArtifact",
                                                           "The screenshot clipboard payload is "
                                                           "invalid"));
                                  },
                                  complete,
                                  screenshot_export_memory::clipboardWorkingBytes(
                                      result.image.pixelSize(),
                                      pending->prototype->pngBytes().size()))
                            : ScreenshotExportJobHandle{};
                    if (!job.isValid()) {
                        complete(ScreenshotExportTaskResult::failure(
                            ScreenshotExportFailureStage::Queue,
                            QCoreApplication::translate("ScreenshotExportArtifact",
                                                        "The screenshot export queue is full")));
                        continue;
                    }
                    bool retained = false;
                    if (guarded) {
                        QMutexLocker lock(&guarded->m_impl->mutex);
                        if (!guarded->m_impl->cancelled->load()) {
                            guarded->m_impl->outputJobs.push_back(job);
                            retained = true;
                        }
                    }
                    if (!retained)
                        job.cancel();
                }
            }
        }
    }
    for (auto& subscriber : subscribers) {
        ScreenshotExportEncodingResult delivered{result.image, result.error};
        dispatchResult(cancelled, subscriber.receiver, std::move(subscriber.callback),
                       std::move(delivered));
    }
}

std::optional<ScreenshotExportSource::ImagePinPlacement>
ScreenshotExportArtifact::imagePinPlacement() const {
    assertOwnerThread();
    return m_impl->source.m_imagePinPlacement;
}

std::optional<ScreenshotClipboardPlacement> ScreenshotExportArtifact::clipboardPlacement() const {
    assertOwnerThread();
    QMutexLocker lock(&m_impl->mutex);
    auto placement = m_impl->source.m_clipboardPlacement;
    if (placement && m_impl->rowSource.isValid())
        placement->rasterSize = m_impl->rowSource.size;
    else if (placement && !m_impl->image.isNull())
        placement->rasterSize = m_impl->image.size();
    return placement;
}

std::optional<ScreenshotClipboardAppearance> ScreenshotExportArtifact::clipboardAppearance() const {
    assertOwnerThread();
    if (!m_impl)
        return {};
    QMutexLocker lock(&m_impl->mutex);
    auto appearance = m_impl->source.m_clipboardAppearance;
    if (appearance && m_impl->rowSource.isValid())
        appearance->rasterSize = m_impl->rowSource.size;
    else if (appearance && !m_impl->image.isNull())
        appearance->rasterSize = m_impl->image.size();
    return appearance;
}

bool ScreenshotExportArtifact::requestClipboard(QObject* receiver, ClipboardCallback callback) {
    assertOwnerThread();
    if (receiver == nullptr || !callback || isCancelled())
        return false;
    const QPointer<ScreenshotExportArtifact> guarded(this);
    const auto cancelled = m_impl->cancelled;
    const QPointer<QObject> target(receiver);
    const int level = pngCompression(m_impl->compressionLevel);
    bool sharedCanonical = false;
    if (!m_impl->source.m_encodingCacheKey.isEmpty()) {
        const auto& key = m_impl->source.m_encodingCacheKey;
        const auto& pending = sharedEncodings().pending;
        const auto active = pending.find(key);
        sharedCanonical = active != pending.end() && !active->second.expired();
    }
    bool fused = false;
    bool start = false;
    ScreenshotExportJobHandle promote;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load() || !m_impl->source.isValid())
            return false;
        auto& encoding = m_impl->encodingAt(level);
        if (encoding.phase == RequestPhase::Empty || encoding.phase == RequestPhase::Pending) {
            encoding.foreground = true;
            promote = encoding.job;
        }
        if (!sharedCanonical && (encoding.phase == RequestPhase::Empty ||
                                 (encoding.phase == RequestPhase::Pending &&
                                  (encoding.preparesClipboard || !encoding.modeSealed)))) {
            if (!encoding.clipboardSubscribers)
                encoding.clipboardSubscribers = makeSubscriberLease<Impl::ClipboardSubscriber>();
            encoding.clipboardSubscribers->push_back({receiver, std::move(callback)});
            encoding.preparesClipboard = true;
            fused = true;
            if (encoding.phase == RequestPhase::Empty) {
                encoding.phase = RequestPhase::Pending;
                encoding.job = {};
                encoding.modeSealed = false;
                start = true;
            }
        }
    }
    promote.promoteToForeground();
    if (fused) {
        if (start)
            startPng(level);
        return true;
    }
    return requestCanonicalPng(this, [guarded, cancelled, target, callback = std::move(callback)](
                                         ScreenshotExportEncodingResult result) mutable {
        if (guarded.isNull() || guarded->isCancelled() || target.isNull())
            return;
        if (!result.succeeded()) {
            dispatchResult(cancelled, target, std::move(callback),
                           ScreenshotExportClipboardResult{{}, result.error});
            return;
        }
        auto completion = std::make_shared<ClipboardCallback>(std::move(callback));
        const bool scheduled = guarded->prepareClipboard(
            target, result.image.bytes(),
            [completion](ScreenshotExportClipboardResult prepared) mutable {
                if (*completion) {
                    auto deliver = std::move(*completion);
                    deliver(std::move(prepared));
                }
            });
        if (!scheduled && *completion) {
            dispatchResult(cancelled, target, std::move(*completion),
                           ScreenshotExportClipboardResult{
                               {},
                               QCoreApplication::translate("ScreenshotExportArtifact",
                                                           "The screenshot export queue is full")});
        }
    });
}

bool ScreenshotExportArtifact::prepareClipboard(QObject* receiver, QByteArray canonicalPng,
                                                ClipboardCallback callback) {
    if (receiver == nullptr || !callback || m_impl == nullptr || isCancelled()) {
        return false;
    }
    const QPointer<ScreenshotExportArtifact> guardedArtifact(this);
    const auto cancelled = m_impl->cancelled;
    const QPointer<QObject> guardedReceiver(receiver);
    return requestRowSource(this, [guardedArtifact, cancelled, guardedReceiver, receiver,
                                   canonicalPng = std::move(canonicalPng),
                                   callback = std::move(callback)](ScreenshotImageRowSource source,
                                                                   QString error) mutable {
        if (guardedArtifact.isNull() || guardedArtifact->isCancelled() ||
            guardedReceiver.isNull()) {
            return;
        }
        if (!source.isValid() || !error.isEmpty()) {
            dispatchResult(cancelled, guardedReceiver, std::move(callback),
                           ScreenshotExportClipboardResult{{}, std::move(error)});
            return;
        }
        auto payload = std::make_shared<ScreenshotClipboardPayload>();
        auto completion = std::make_shared<ClipboardCallback>(std::move(callback));
        const qint64 workingBytes =
            screenshot_export_memory::clipboardWorkingBytes(source.size, canonicalPng.size());
        ScreenshotExportJobHandle job = ScreenshotExportCoordinator::shared().submit(
            receiver, ScreenshotExportCoordinator::Priority::Foreground,
            [source = std::move(source), canonicalPng, payload,
             placement = guardedArtifact->m_impl->source.m_clipboardPlacement,
             appearance = guardedArtifact->m_impl->source.m_clipboardAppearance](
                const ScreenshotExportCancellation& cancellation) mutable {
                ScreenshotImageRowSource rows = withCancellation(
                    source, [&cancellation] { return cancellation.isCancellationRequested(); });
                *payload = ScreenshotClipboardService::prepareEncoded(rows, canonicalPng, placement,
                                                                      appearance);
                return payload->isValid() ? ScreenshotExportTaskResult{}
                                          : ScreenshotExportTaskResult::failure(
                                                cancellation.isCancellationRequested()
                                                    ? ScreenshotExportFailureStage::Cancelled
                                                    : ScreenshotExportFailureStage::Clipboard,
                                                QCoreApplication::translate(
                                                    "ScreenshotExportArtifact",
                                                    "The screenshot clipboard payload is invalid"));
            },
            [cancelled, guardedReceiver, payload,
             completion](ScreenshotExportTaskResult result) mutable {
                dispatchResult(cancelled, guardedReceiver, std::move(*completion),
                               ScreenshotExportClipboardResult{result.succeeded()
                                                                   ? std::move(*payload)
                                                                   : ScreenshotClipboardPayload{},
                                                               result.error});
            },
            workingBytes);
        if (!job.isValid()) {
            dispatchResult(cancelled, guardedReceiver, std::move(*completion),
                           ScreenshotExportClipboardResult{
                               {},
                               QCoreApplication::translate("ScreenshotExportArtifact",
                                                           "The screenshot export queue is full")});
            return;
        }
        bool retained = false;
        {
            QMutexLocker lock(&guardedArtifact->m_impl->mutex);
            if (!guardedArtifact->m_impl->cancelled->load()) {
                guardedArtifact->m_impl->outputJobs.push_back(job);
                retained = true;
            }
        }
        if (!retained)
            job.cancel();
    });
}

bool ScreenshotExportArtifact::requestStagedPng(QObject* receiver, QString filenameFormat,
                                                QDateTime requestedAt, StagedPngCallback callback) {
    assertOwnerThread();
    if (!callback)
        return false;
    auto staged = std::make_shared<StagedPng>();
    auto ready = [staged, callback = std::move(callback)](ScreenshotExportTaskResult result) {
        callback(std::move(result), std::move(*staged));
    };
    return requestFileSave(receiver, CachedFileDestination{staged}, ScreenshotImageFileFormat::Png,
                           std::move(filenameFormat), {100, m_impl->compressionLevel},
                           std::move(ready), {}, requestedAt,
                           ScreenshotExportCoordinator::Priority::Foreground);
}

bool ScreenshotExportArtifact::requestQuickSave(QObject* receiver,
                                                ScreenshotExportCoordinator::Completion callback,
                                                QDateTime requestedAt, bool retainFile) {
    assertOwnerThread();
    if (receiver == nullptr || !callback || isCancelled())
        return false;
    const snow_shot::storage::ScreenshotSettings settings;
    const QString directory = settings.imageSaveDirectory().trimmed();
    if (directory.isEmpty()) {
        return dispatchResult<Qt::QueuedConnection>(
            m_impl->cancelled, receiver, std::move(callback),
            ScreenshotExportTaskResult::failure(
                ScreenshotExportFailureStage::File,
                QCoreApplication::translate("ScreenshotExportArtifact",
                                            "The image save directory is not configured")));
    }
    if (!requestedAt.isValid())
        requestedAt = QDateTime::currentDateTime();
    return requestAutomaticSave(receiver,
                                {snow_shot::storage::expandScreenshotExportDirectory(
                                    directory, requestedAt, exportContext())},
                                ScreenshotImageFileService::formatForKey(settings.imageFormat()),
                                settings.autoSaveFilenameFormat(),
                                snow_shot::presentation::screenshotEncodingOptions(settings),
                                std::move(callback), ScreenshotPdfOptions{settings.pdfPage()},
                                requestedAt, retainFile);
}

bool ScreenshotExportArtifact::requestPreparedFileWriter(QObject* receiver,
                                                         ScreenshotImageFileFormat format,
                                                         ScreenshotImageEncodingOptions encoding,
                                                         ScreenshotPdfOptions pdf,
                                                         FileWriterCallback callback) {
    assertOwnerThread();
    if (!receiver || !callback || isCancelled())
        return false;
    return requestFileSource(
        format, encoding,
        [target = QPointer(receiver), format, encoding, pdf, callback = std::move(callback)](
            std::shared_ptr<FileSource> source, QString error) mutable {
            if (!target)
                return;
            if (!source || !error.isEmpty()) {
                callback({}, std::move(error));
                return;
            }
            PreparedFileWriter writer;
            writer.workingBytes = source->rows.isValid()
                                      ? screenshot_export_memory::encodingWorkingBytes(
                                            source->rows.size, format, encoding, 0)
                                      : qint64{1024 * 1024};
            writer.write = [source = std::move(source), format, encoding,
                            pdf](const QString& path, const QString& fileName,
                                 const std::function<bool()>& cancelled, bool retainFile) {
                const auto options =
                    format == ScreenshotImageFileFormat::Pdf ? pdf.forFile(fileName) : pdf;
                if (source->png.isValid())
                    return ScreenshotImageFileService::write(source->png, path, cancelled,
                                                             retainFile);
                if (!source->bytes.isEmpty())
                    return ScreenshotImageFileService::writeEncodedBytes(
                        source->bytes, path, format, cancelled, retainFile);
                if (source->rows.isValid())
                    return ScreenshotImageFileService::write(
                        withCancellation(source->rows, cancelled), path, format, options, encoding,
                        retainFile);
                if (source->pdf)
                    return ScreenshotImageFileService::writePdf(source->pdf, path, options,
                                                                cancelled, retainFile);
                return ScreenshotImageFileService::writeEncodedFile(source->path, path, format,
                                                                    cancelled, retainFile);
            };
            callback(std::move(writer), {});
        });
}

bool ScreenshotExportArtifact::requestSaveToPath(QObject* receiver, QString path,
                                                 ScreenshotImageFileFormat format,
                                                 ScreenshotImageEncodingOptions encoding,
                                                 ScreenshotExportCoordinator::Completion callback,
                                                 ScreenshotPdfOptions pdf,
                                                 std::shared_ptr<void> keepAlive, bool retainFile) {
    assertOwnerThread();
    if (receiver == nullptr || !callback || isCancelled())
        return false;
    const QPointer<ScreenshotExportArtifact> guarded(this);
    const auto deliveryCancelled = m_impl->cancelled;
    const QPointer<QObject> target(receiver);
    auto schedule = [guarded, deliveryCancelled, target, path = std::move(path), keepAlive,
                     retainFile, callback = std::move(callback)](PreparedFileWriter writer,
                                                                 QString error) mutable {
        if (guarded.isNull() || guarded->isCancelled() || target.isNull())
            return;
        if (!writer.write) {
            dispatchResult(deliveryCancelled, target, std::move(callback),
                           ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::File,
                                                               std::move(error)));
            return;
        }
        auto completion =
            std::make_shared<ScreenshotExportCoordinator::Completion>(std::move(callback));
        const auto workingBytes = writer.workingBytes;
        const ScreenshotExportJobHandle job = ScreenshotExportCoordinator::shared().submit(
            target, ScreenshotExportCoordinator::Priority::Foreground,
            [path, keepAlive, retainFile, write = std::move(writer.write)](
                const ScreenshotExportCancellation& cancellation) mutable {
                if (cancellation.isCancellationRequested()) {
                    return ScreenshotExportTaskResult::failure(
                        ScreenshotExportFailureStage::Cancelled,
                        QStringLiteral("The screenshot save was cancelled"));
                }
                Q_UNUSED(keepAlive);
                auto saved = write(
                    path, QFileInfo(path).fileName(),
                    [&] { return cancellation.isCancellationRequested(); }, retainFile);
                if (!saved.succeeded()) {
                    return ScreenshotExportTaskResult::failure(
                        cancellation.isCancellationRequested()
                            ? ScreenshotExportFailureStage::Cancelled
                            : ScreenshotExportFailureStage::File,
                        saved.error);
                }
                ScreenshotExportTaskResult result;
                result.savedPath = saved.path;
                result.encodedSha256 = saved.encodedSha256;
                result.encodedByteCount = saved.encodedByteCount;
                result.reader = std::move(saved.reader);
                return result;
            },
            [deliveryCancelled, target, completion](ScreenshotExportTaskResult result) mutable {
                dispatchResult(deliveryCancelled, target, std::move(*completion),
                               std::move(result));
            },
            workingBytes);
        if (!job.isValid()) {
            dispatchResult(deliveryCancelled, target, std::move(*completion),
                           ScreenshotExportTaskResult::failure(
                               ScreenshotExportFailureStage::Queue,
                               QCoreApplication::translate("ScreenshotExportArtifact",
                                                           "The screenshot export queue is full")));
            return;
        }
        bool retained = false;
        {
            QMutexLocker lock(&guarded->m_impl->mutex);
            if (!guarded->m_impl->cancelled->load()) {
                guarded->m_impl->outputJobs.push_back(job);
                retained = true;
            }
        }
        if (!retained)
            job.cancel();
    };
    return requestPreparedFileWriter(receiver, format, encoding, pdf, std::move(schedule));
}

bool ScreenshotExportArtifact::requestFileSource(ScreenshotImageFileFormat format,
                                                 ScreenshotImageEncodingOptions encoding,
                                                 FileSourceCallback callback) {
    const QPointer<ScreenshotExportArtifact> guarded(this);
    return requestRowSource(this, [guarded, format, encoding, callback = std::move(callback)](
                                      ScreenshotImageRowSource rows, QString error) mutable {
        if (!guarded || guarded->isCancelled())
            return;
        if (!error.isEmpty()) {
            callback({}, std::move(error));
            return;
        }
        if (!ScreenshotImageFileService::supportsSize(rows.size, format)) {
            callback({}, ScreenshotImageFileService::unsupportedSizeError());
            return;
        }
        // BMP performs only row packing. Spooling an uncompressed raster larger
        // than the memory budget adds more disk traffic than streaming it again.
        if (format == ScreenshotImageFileFormat::Bmp &&
            qint64(rows.size.width()) * rows.size.height() * 4 + 122 >
                guarded->m_impl->maximumPngBytes) {
            auto source = std::make_shared<FileSource>();
            source->rows = std::move(rows);
            callback(std::move(source), {});
            return;
        }
        if (format == ScreenshotImageFileFormat::Png) {
            // The pixel budget limits starting a new in-memory encoding. An
            // already retained PNG may fit even when its source pixels do not.
            auto cached = guarded->cachedPng(encoding.compressionLevel);
            if (cached.isValid()) {
                auto source = std::make_shared<FileSource>();
                source->png = std::move(cached);
                callback(std::move(source), {});
                return;
            }
        }
        if (format == ScreenshotImageFileFormat::Png && guarded->shouldCachePng(rows.size)) {
            auto completion = std::make_shared<FileSourceCallback>(std::move(callback));
            if (!guarded->requestPng(guarded, encoding.compressionLevel,
                                     [completion](ScreenshotExportEncodingResult result) {
                                         auto source = std::make_shared<FileSource>();
                                         source->png = std::move(result.image);
                                         (*completion)(std::move(source), std::move(result.error));
                                     }))
                (*completion)({},
                              QCoreApplication::translate("ScreenshotExportArtifact",
                                                          "The screenshot export queue is full"));
            return;
        }
        guarded->requestPreparedFile(std::move(rows), format, encoding, std::move(callback));
    });
}

void ScreenshotExportArtifact::requestPreparedFile(ScreenshotImageRowSource rows,
                                                   ScreenshotImageFileFormat format,
                                                   ScreenshotImageEncodingOptions encoding,
                                                   FileSourceCallback callback) {
    const auto options = ScreenshotImageFileService::encodeOptions(format, encoding);
    const int quality = format == ScreenshotImageFileFormat::Pdf
                            ? screenshot_pdf::effectiveQuality(encoding.quality)
                        : format == ScreenshotImageFileFormat::Jpeg ? qMax(1, options.quality)
                        : ScreenshotImageFileService::supportsQuality(format) ? options.quality
                                                                              : 100;
    const int effort =
        (format == ScreenshotImageFileFormat::Png || format == ScreenshotImageFileFormat::Tiff)
            ? options.compression_level
        : format == ScreenshotImageFileFormat::Webp && options.lossless ? options.lossless_effort
        : ScreenshotImageFileService::supportsCompressionLevel(format)  ? options.effort
                                                                        : 0;
    const Impl::FileKey key{format, quality, effort};
    std::shared_ptr<FileSource> ready;
    std::shared_ptr<std::vector<FileSourceCallback>> lifetimes;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load())
            return;
        auto& entry = m_impl->fileEncodings[key];
        if (entry.phase == RequestPhase::Ready) {
            ready = entry.source;
            entry.lastUsed = ++m_impl->pngUseSerial;
        } else {
            if (!entry.subscribers)
                entry.subscribers = makeSubscriberLease<FileSourceCallback>();
            entry.subscribers->push_back(std::move(callback));
            if (entry.phase == RequestPhase::Pending)
                return;
            entry.phase = RequestPhase::Pending;
            lifetimes = entry.subscribers;
        }
    }
    if (ready) {
        callback(std::move(ready), {});
        return;
    }
    const QPointer<ScreenshotExportArtifact> guarded(this);
    const auto deliver = [guarded, key](std::shared_ptr<FileSource> prepared, QString error) {
        if (!guarded)
            return;
        std::vector<FileSourceCallback> subscribers;
        {
            QMutexLocker lock(&guarded->m_impl->mutex);
            if (guarded->m_impl->cancelled->load())
                return;
            auto& entry = guarded->m_impl->fileEncodings[key];
            if (auto pending = std::move(entry.subscribers))
                subscribers = std::move(*pending);
            entry.phase = RequestPhase::Empty;
            entry.job = {};
            const qint64 budget = guarded->m_impl->maximumFileBytes;
            if (prepared && error.isEmpty() && prepared->byteCount <= budget) {
                qint64 retained = 0;
                for (const auto& [unused, cached] : guarded->m_impl->fileEncodings) {
                    Q_UNUSED(unused);
                    if (cached.source)
                        retained += cached.source->byteCount;
                }
                while (retained > budget - prepared->byteCount) {
                    Impl::FileEncoding* oldest = nullptr;
                    for (auto& [unused, cached] : guarded->m_impl->fileEncodings) {
                        Q_UNUSED(unused);
                        if (cached.phase == RequestPhase::Ready &&
                            (!oldest || cached.lastUsed < oldest->lastUsed))
                            oldest = &cached;
                    }
                    if (!oldest)
                        break;
                    retained -= oldest->source->byteCount;
                    oldest->source.reset();
                    oldest->phase = RequestPhase::Empty;
                }
                guarded->m_impl->makeMemoryRoom(prepared->bytes.size());
                entry.source = prepared;
                entry.phase = RequestPhase::Ready;
                entry.lastUsed = ++guarded->m_impl->pngUseSerial;
            }
        }
        for (auto& subscriber : subscribers) {
            if (!guarded || guarded->isCancelled())
                break;
            subscriber(prepared, error);
        }
    };
    if (auto broker = encodingBroker(rows)) {
        auto complete = [broker, lifetimes, deliver](std::shared_ptr<FileSource> prepared,
                                                     QString error) {
            Q_UNUSED(lifetimes);
            deliver(std::move(prepared), std::move(error));
        };
        // The broker has its own immutable rows; cancelling one command leaves other
        // subscribers and save destinations independent.
        if (!broker->requestFileSource(format, encoding, complete))
            complete({}, QCoreApplication::translate("ScreenshotExportArtifact",
                                                     "The screenshot export queue is full"));
        return;
    }
    auto prepared = std::make_shared<FileSource>();
    prepared->pixelSize = rows.size;
    const auto complete = [deliver, prepared](ScreenshotExportTaskResult result) {
        deliver(result.succeeded() ? prepared : nullptr, std::move(result.error));
    };
    const auto notify = m_impl->fileEncodingStarted;
    const auto memoryLimit = m_impl->maximumPngBytes;
    const qint64 workingBytes =
        screenshot_export_memory::encodingWorkingBytes(rows.size, format, encoding, memoryLimit);
    const auto job = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [rows = std::move(rows), prepared, lifetimes, format, encoding, notify,
         memoryLimit](const ScreenshotExportCancellation& cancellation) mutable {
            Q_UNUSED(lifetimes);
            rows = withCancellation(
                rows, [&cancellation] { return cancellation.isCancellationRequested(); });
            if (cancellation.isCancellationRequested())
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Cancelled,
                    QStringLiteral("The screenshot save was cancelled"));
            if (notify)
                notify(format);
            QString error;
            if (format == ScreenshotImageFileFormat::Pdf) {
                prepared->pdf = screenshot_pdf::prepare(rows, encoding.quality, &error);
                if (prepared->pdf)
                    prepared->byteCount = QFileInfo(prepared->pdf->path()).size();
            } else if (format == ScreenshotImageFileFormat::Tiff) {
                // TIFF backpatches its directory offsets. Retain a seekable spool; the final
                // atomic copy hashes only the finalized bytes and keeps memory bounded.
                prepared->directory = std::make_shared<QTemporaryDir>(
                    snow_shot::storage::temporaryTemplate(QStringLiteral("snow-shot-export")));
                if (!prepared->directory->isValid()) {
                    error = prepared->directory->errorString();
                } else {
                    prepared->path = prepared->directory->filePath(QStringLiteral("encoded.tiff"));
                    QFile output(prepared->path);
                    if (!output.open(QIODevice::WriteOnly)) {
                        error = output.errorString();
                    } else if (!snow_shot::image_codec::encodeToDevice(
                                   rows, &output,
                                   ScreenshotImageFileService::snowImageFormat(format),
                                   ScreenshotImageFileService::encodeOptions(format, encoding),
                                   &error) ||
                               !output.flush()) {
                        if (error.isEmpty())
                            error = output.errorString();
                    } else {
                        prepared->byteCount = output.size();
                    }
                }
            } else {
                FileSource::Output output(*prepared, memoryLimit);
                if (!snow_shot::image_codec::encodeToDevice(
                        rows, &output, ScreenshotImageFileService::snowImageFormat(format),
                        ScreenshotImageFileService::encodeOptions(format, encoding), &error) ||
                    !output.finish()) {
                    if (error.isEmpty())
                        error = output.errorString();
                }
            }
            if (cancellation.isCancellationRequested())
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::Cancelled,
                    QStringLiteral("The screenshot save was cancelled"));
            if (!error.isEmpty() || prepared->byteCount <= 0)
                return ScreenshotExportTaskResult::failure(
                    ScreenshotExportFailureStage::File,
                    error.isEmpty() ? QStringLiteral("The image could not be encoded") : error);
            return ScreenshotExportTaskResult{};
        },
        complete, workingBytes);
    if (!job.isValid()) {
        complete(ScreenshotExportTaskResult::failure(
            ScreenshotExportFailureStage::Queue,
            QCoreApplication::translate("ScreenshotExportArtifact",
                                        "The screenshot export queue is full")));
        return;
    }
    QMutexLocker lock(&m_impl->mutex);
    if (m_impl->cancelled->load())
        job.cancel();
    else
        m_impl->fileEncodings[key].job = job;
}

bool ScreenshotExportArtifact::clipboardMatchesFileEncoding(
    ScreenshotImageFileFormat format, ScreenshotImageEncodingOptions encoding) const {
    return format == ScreenshotImageFileFormat::Png &&
           pngCompression(encoding.compressionLevel) == pngCompression(m_impl->compressionLevel);
}

bool ScreenshotExportArtifact::requestClipboardFile(
    QObject* receiver, ScreenshotImageFileFormat format, QString filenameFormat,
    ScreenshotImageEncodingOptions encoding, ClipboardCallback callback, ScreenshotPdfOptions pdf,
    QDateTime requestedAt) {
    assertOwnerThread();
    if (receiver == nullptr || !callback || isCancelled())
        return false;
    const QPointer<ScreenshotExportArtifact> guarded(this);
    const QPointer<QObject> target(receiver);
    const auto cancelled = m_impl->cancelled;
    const bool sharesPng = clipboardMatchesFileEncoding(format, encoding);
    const auto payload = std::make_shared<ScreenshotClipboardPayload>();
    auto save = makeFileSaveCallback(
        this, CachedFileDestination{}, format, std::move(filenameFormat),
        [cancelled, target, payload,
         callback = std::move(callback)](ScreenshotExportTaskResult result) mutable {
            ScreenshotExportClipboardResult prepared;
            if (result.succeeded()) {
                prepared.fileSha256 = std::move(result.encodedSha256);
                prepared.fileByteCount = result.encodedByteCount;
                // Metadata stays bound to the lossless image, even for a JPEG/PDF file.
                prepared.payload =
                    ScreenshotClipboardService::withFile(std::move(*payload), result.savedPath);
                if (!prepared.payload.isValid())
                    prepared.error = QCoreApplication::translate(
                        "ScreenshotExportArtifact", "The screenshot clipboard payload is invalid");
            } else
                prepared.error = std::move(result.error);
            dispatchResult(cancelled, target, std::move(callback), std::move(prepared));
        },
        pdf, requestedAt, ScreenshotExportCoordinator::Priority::Foreground);

    if (sharesPng) {
        // Matching PNG output has only one dependency. Pass its shared bytes straight to
        // the writer, even when the artifact does not retain the result.
        return requestClipboard(this, [target, payload, save = std::move(save)](
                                          ScreenshotExportClipboardResult prepared) mutable {
            if (!target)
                return;
            if (!prepared.succeeded()) {
                save({}, std::move(prepared.error));
                return;
            }
            *payload = std::move(prepared.payload);
            auto source = std::make_shared<FileSource>();
            source->bytes = payload->pngBytes();
            save(std::move(source), {});
        });
    }

    // Different encodings prepare independently. Join them before creating a file so
    // failed image preparation cannot leave an unused export. The writer captures only
    // the payload, never this join state, and is consumed exactly once.
    struct PendingFile final {
        QPointer<QObject> receiver;
        std::shared_ptr<ScreenshotClipboardPayload> payload;
        std::shared_ptr<FileSource> source;
        FileSourceCallback save;

        void complete(QString error = {}) {
            if (receiver.isNull()) {
                save = {};
                source.reset();
                *payload = {};
                return;
            }
            if (!save || (error.isEmpty() && (!payload->isValid() || !source)))
                return;
            if (!error.isEmpty()) {
                // The other encoder may still be running. Do not retain a native bitmap
                // or a prepared file through its outstanding subscription after failure.
                source.reset();
                *payload = {};
            }
            auto writer = std::exchange(save, {});
            writer(std::move(source), std::move(error));
        }
    };
    const auto pending =
        std::make_shared<PendingFile>(PendingFile{target, payload, {}, std::move(save)});
    if (!requestClipboard(this, [pending](ScreenshotExportClipboardResult prepared) {
            if (!pending->save)
                return;
            if (!prepared.succeeded()) {
                pending->complete(std::move(prepared.error));
                return;
            }
            *pending->payload = std::move(prepared.payload);
            pending->complete();
        }))
        return false;
    if (guarded && !cancelled->load() && pending->save && target) {
        if (!requestFileSource(format, encoding,
                               [pending](std::shared_ptr<FileSource> source, QString error) {
                                   if (!pending->save)
                                       return;
                                   pending->source = std::move(source);
                                   pending->complete(std::move(error));
                               })) {
            pending->complete(QCoreApplication::translate("ScreenshotExportArtifact",
                                                          "The screenshot export queue is full"));
        }
    }
    return true;
}

bool ScreenshotExportArtifact::requestAutomaticSave(
    QObject* receiver, QStringList directories, ScreenshotImageFileFormat format,
    QString filenameFormat, ScreenshotImageEncodingOptions encoding,
    ScreenshotExportCoordinator::Completion callback, ScreenshotPdfOptions pdf,
    QDateTime requestedAt, bool retainFile, quint64 firstSuffix) {
    assertOwnerThread();
    return requestFileSave(receiver, std::move(directories), format, std::move(filenameFormat),
                           encoding, std::move(callback), pdf, requestedAt,
                           ScreenshotExportCoordinator::Priority::Background, retainFile,
                           firstSuffix);
}

bool ScreenshotExportArtifact::requestAutomaticSaveToConfiguredDirectory(
    QObject* receiver, QString configuredDirectory, ScreenshotImageFileFormat format,
    QString filenameFormat, ScreenshotImageEncodingOptions encoding,
    ScreenshotExportCoordinator::Completion callback, ScreenshotPdfOptions pdf,
    QDateTime requestedAt, bool retainFile) {
    assertOwnerThread();
    return requestFileSave(receiver, std::move(configuredDirectory), format,
                           std::move(filenameFormat), encoding, std::move(callback), pdf,
                           requestedAt, ScreenshotExportCoordinator::Priority::Background,
                           retainFile);
}

bool ScreenshotExportArtifact::requestFileSave(QObject* receiver, FileSaveDestination destination,
                                               ScreenshotImageFileFormat format,
                                               QString filenameFormat,
                                               ScreenshotImageEncodingOptions encoding,
                                               ScreenshotExportCoordinator::Completion callback,
                                               ScreenshotPdfOptions pdf, QDateTime requestedAt,
                                               ScreenshotExportCoordinator::Priority priority,
                                               bool retainFile, quint64 firstSuffix) {
    if (receiver == nullptr || !callback || isCancelled())
        return false;
    return requestFileSource(format, encoding,
                             makeFileSaveCallback(receiver, std::move(destination), format,
                                                  std::move(filenameFormat), std::move(callback),
                                                  pdf, requestedAt, priority, retainFile,
                                                  firstSuffix));
}

ScreenshotExportArtifact::FileSourceCallback ScreenshotExportArtifact::makeFileSaveCallback(
    QObject* receiver, FileSaveDestination destination, ScreenshotImageFileFormat format,
    QString filenameFormat, ScreenshotExportCoordinator::Completion callback,
    ScreenshotPdfOptions pdf, QDateTime requestedAt, ScreenshotExportCoordinator::Priority priority,
    bool retainFile, quint64 firstSuffix) {
    const QPointer<ScreenshotExportArtifact> guarded(this);
    const auto deliveryCancelled = m_impl->cancelled;
    const QPointer<QObject> target(receiver);
    if (!requestedAt.isValid())
        requestedAt = QDateTime::currentDateTime();
    const auto names = exportContext();
    return [guarded, deliveryCancelled, target, destination = std::move(destination), format, pdf,
            priority, requestedAt, names, retainFile, firstSuffix,
            filenameFormat = std::move(filenameFormat), callback = std::move(callback)](
               std::shared_ptr<FileSource> source, QString error) mutable {
        if (guarded.isNull() || guarded->isCancelled() || target.isNull())
            return;
        if (!error.isEmpty()) {
            dispatchResult(deliveryCancelled, target, std::move(callback),
                           ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::File,
                                                               std::move(error)));
            return;
        }
        auto completion =
            std::make_shared<ScreenshotExportCoordinator::Completion>(std::move(callback));
        auto job = ScreenshotExportCoordinator::shared().submit(
            target, priority,
            [destination, format, pdf, requestedAt, filenameFormat, names, retainFile, firstSuffix,
             source = std::move(source)](const ScreenshotExportCancellation& cancellation) mutable {
                if (cancellation.isCancellationRequested()) {
                    return ScreenshotExportTaskResult::failure(
                        ScreenshotExportFailureStage::Cancelled,
                        QStringLiteral("The screenshot save was cancelled"));
                }
                std::unique_ptr<snow_shot::storage::ExportFileCache::ExportDirectory>
                    cacheDirectory;
                QStringList directories;
                const auto* cache = std::get_if<CachedFileDestination>(&destination);
                if (cache) {
                    QString error;
                    cacheDirectory =
                        snow_shot::storage::ExportFileCache::shared().createDirectory(&error);
                    if (!cacheDirectory)
                        return ScreenshotExportTaskResult::failure(
                            ScreenshotExportFailureStage::File, std::move(error));
                    directories = {cacheDirectory->path()};
                } else if (const auto* configuredDirectory = std::get_if<QString>(&destination)) {
                    directories = ScreenshotImageFileService::automaticDirectories(
                        *configuredDirectory, requestedAt, names);
                } else {
                    directories = std::get<QStringList>(destination);
                }
                ScreenshotImageFileSaveResult saved;
                const auto cancelled = [&cancellation] {
                    return cancellation.isCancellationRequested();
                };
                if (source->png.isValid()) {
                    // Use the same cancellation-aware atomic writer as manual output.
                    saved = ScreenshotImageFileService::saveAutomatically(
                        source->png, directories, filenameFormat, requestedAt, cancelled, names,
                        retainFile, firstSuffix);
                } else if (!source->bytes.isEmpty()) {
                    saved = ScreenshotImageFileService::saveEncodedBytesAutomatically(
                        source->bytes, directories, format, filenameFormat, requestedAt, cancelled,
                        names, retainFile, firstSuffix);
                } else if (source->rows.isValid()) {
                    auto rows = withCancellation(source->rows, cancelled);
                    saved = ScreenshotImageFileService::saveAutomatically(
                        rows, directories, format, filenameFormat, requestedAt, pdf, {}, names,
                        retainFile, firstSuffix);
                } else if (source->pdf) {
                    saved = ScreenshotImageFileService::savePdfAutomatically(
                        source->pdf, directories, filenameFormat, requestedAt, pdf, cancelled,
                        names, retainFile, firstSuffix);
                } else {
                    saved = ScreenshotImageFileService::saveEncodedAutomatically(
                        source->path, directories, format, filenameFormat, requestedAt, cancelled,
                        names, retainFile, {}, firstSuffix);
                }
                if (!saved.succeeded()) {
                    return ScreenshotExportTaskResult::failure(ScreenshotExportFailureStage::File,
                                                               saved.error);
                }
                if (cacheDirectory) {
                    if (cancellation.isCancellationRequested())
                        return ScreenshotExportTaskResult::failure(
                            ScreenshotExportFailureStage::Cancelled,
                            QStringLiteral("The screenshot save was cancelled"));
                    if (cache->staged) {
                        cache->staged->directory = std::move(cacheDirectory);
                        cache->staged->original = source->originalPng();
                    } else {
                        cacheDirectory->retain();
                    }
                }
                ScreenshotExportTaskResult result;
                result.savedPath = saved.path;
                result.encodedSha256 = saved.encodedSha256;
                result.encodedByteCount = saved.encodedByteCount;
                result.reader = std::move(saved.reader);
                result.nextFilenameSuffix = saved.nextFilenameSuffix;
                return result;
            },
            [deliveryCancelled, target, completion](ScreenshotExportTaskResult result) mutable {
                dispatchResult(deliveryCancelled, target, std::move(*completion),
                               std::move(result));
            });
        if (!job.isValid()) {
            dispatchResult(deliveryCancelled, target, std::move(*completion),
                           ScreenshotExportTaskResult::failure(
                               ScreenshotExportFailureStage::Queue,
                               QCoreApplication::translate("ScreenshotExportArtifact",
                                                           "The screenshot export queue is full")));
            return;
        }
        bool retained = false;
        {
            QMutexLocker lock(&guarded->m_impl->mutex);
            if (!guarded->m_impl->cancelled->load()) {
                guarded->m_impl->outputJobs.push_back(job);
                retained = true;
            }
        }
        if (!retained)
            job.cancel();
    };
}

void ScreenshotExportArtifact::cancel() {
    assertOwnerThread();
    if (m_impl == nullptr) {
        return;
    }
    ScreenshotExportJobHandle imageJob;
    ScreenshotExportJobHandle rowSourceJob;
    std::vector<ScreenshotExportJobHandle> outputJobs;
    bool pending = false;
    {
        QMutexLocker lock(&m_impl->mutex);
        if (m_impl->cancelled->load()) {
            return;
        }
        m_impl->cancelled->store(true);
        pending = m_impl->imagePhase == RequestPhase::Pending ||
                  m_impl->rowSourcePhase == RequestPhase::Pending;
        imageJob = m_impl->imageJob;
        rowSourceJob = m_impl->rowSourceJob;
        outputJobs = m_impl->outputJobs;
        m_impl->imageSubscribers.clear();
        m_impl->rowSourceSubscribers.clear();
        for (auto& [key, encoding] : m_impl->fileEncodings) {
            Q_UNUSED(key);
            pending = pending || encoding.phase == RequestPhase::Pending;
            outputJobs.push_back(encoding.job);
            encoding.subscribers.reset();
            encoding.source.reset();
        }
        for (auto& encoding : m_impl->pngEncodings) {
            pending = pending || encoding.phase == RequestPhase::Pending;
            outputJobs.push_back(encoding.job);
            encoding.subscribers.reset();
            encoding.clipboardSubscribers.reset();
            encoding.image = {};
        }
    }
    if (pending) {
        snow_shot::diagnostics::logEvent(
            QStringLiteral("snow_shot.export"), QStringLiteral("export.cancelled"),
            {{QStringLiteral("operation"), diagnosticId()},
             {QStringLiteral("outcome"), QStringLiteral("cancelled")}});
    }
    imageJob.cancel();
    rowSourceJob.cancel();
    for (const auto& job : outputJobs) {
        job.cancel();
    }
}

bool ScreenshotExportArtifact::isValid() const {
    return m_impl != nullptr && m_impl->source.isValid();
}

bool ScreenshotExportArtifact::isCancelled() const {
    if (m_impl == nullptr) {
        return true;
    }
    return m_impl->cancelled->load();
}
