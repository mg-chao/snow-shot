#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/presentation/screenshotimagefileservice.h"
#include "screenshotexportfiletransfer_p.h"

#include "snowimageexportlimits.h"
#include "snowimageqtcodec.h"
#include "snow_shot/storage/exportfilename.h"
#include "snow_shot/storage/timevariables.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QMimeData>
#include <QSaveFile>
#include <QReadWriteLock>
#include <QScopeGuard>
#ifdef Q_OS_MACOS
#include <sys/clonefile.h>
#endif
#ifdef Q_OS_WIN
#include "snow_shot/platform/windows/extendedfilepath.h"
#include <qt_windows.h>
#include <fcntl.h>
#include <io.h>
#endif
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>

#include <utility>

namespace {
QString filterForFormat(ScreenshotImageFileFormat format) {
    switch (format) {
    case ScreenshotImageFileFormat::Pdf:
        return QCoreApplication::translate("ScreenshotImageFileService", "PDF document (*.pdf)");
    case ScreenshotImageFileFormat::Png:
        return QCoreApplication::translate("ScreenshotImageFileService", "PNG image (*.png)");
    case ScreenshotImageFileFormat::Jpeg:
        return QCoreApplication::translate("ScreenshotImageFileService",
                                           "JPEG image (*.jpg *.jpeg)");
    case ScreenshotImageFileFormat::Bmp:
        return QCoreApplication::translate("ScreenshotImageFileService", "BMP image (*.bmp)");
    case ScreenshotImageFileFormat::Webp:
        return QCoreApplication::translate("ScreenshotImageFileService", "WebP image (*.webp)");
    case ScreenshotImageFileFormat::Jxl:
        return QCoreApplication::translate("ScreenshotImageFileService", "JPEG XL image (*.jxl)");
    case ScreenshotImageFileFormat::Avif:
        return QCoreApplication::translate("ScreenshotImageFileService", "AVIF image (*.avif)");
    case ScreenshotImageFileFormat::Tiff:
        return QCoreApplication::translate("ScreenshotImageFileService",
                                           "TIFF image (*.tif *.tiff)");
    }
    return {};
}

// Finalized image and PDF bytes pass sequentially to the atomic file. TIFF encoders
// stage their seekable output first so backpatches are included in this digest.
class HashedOutput final : public QIODevice {
  public:
    explicit HashedOutput(QIODevice& output) : m_output(output) {
        open(QIODevice::WriteOnly);
    }
    bool isSequential() const override {
        return true;
    }
    qint64 pos() const override {
        return m_count;
    }
    QByteArray sha256() const {
        return m_hash.result().toHex();
    }
    qint64 byteCount() const {
        return m_count;
    }

  protected:
    qint64 readData(char*, qint64) override {
        return -1;
    }
    qint64 writeData(const char* data, qint64 size) override {
        const qint64 written = m_output.write(data, size);
        if (written > 0) {
            m_hash.addData(QByteArrayView(data, written));
            m_count += written;
        }
        if (written != size)
            setErrorString(m_output.errorString());
        return written;
    }

  private:
    QIODevice& m_output;
    QCryptographicHash m_hash{QCryptographicHash::Sha256};
    qint64 m_count = 0;
};

QReadWriteLock commitLock;

template <typename Encoder>
ScreenshotImageFileSaveResult writeAtomically(const QString& outputPath, bool retainFile,
                                              Encoder&& encoder) {
    QSaveFile file(outputPath);
    if (!file.open(QIODevice::WriteOnly)) {
        return {{}, file.errorString()};
    }
    HashedOutput output(file);
    QString encodeError;
    if (!encoder(&output, &encodeError)) {
        file.cancelWriting();
        return {{},
                encodeError.isEmpty()
                    ? QCoreApplication::translate("ScreenshotImageFileService",
                                                  "The image could not be encoded")
                    : encodeError};
    }
    // Readers for overlapping saves must bind to their own atomic replacement. Ordinary
    // writers can commit concurrently. Encoding and network I/O never take this lock.
    if (retainFile)
        commitLock.lockForWrite();
    else
        commitLock.lockForRead();
    const auto unlock = qScopeGuard([] { commitLock.unlock(); });
    if (!file.commit()) {
        return {{}, file.errorString()};
    }
    return {outputPath,
            {},
            output.sha256(),
            output.byteCount(),
            retainFile ? ScreenshotImageFileService::openExportReader(outputPath) : nullptr};
}

template <typename Writer>
ScreenshotImageFileSaveResult
savePreparedAutomatically(const QStringList& directories, ScreenshotImageFileFormat format,
                          const QString& filenameFormat, const QDateTime& timestamp,
                          const std::function<bool()>& cancelled,
                          const snow_shot::storage::ScreenshotExportContext& names, bool retainFile,
                          quint64 firstSuffix, Writer&& writer) {
    const QString baseName =
        ScreenshotImageFileService::suggestedBaseName(filenameFormat, timestamp, names);
    if (baseName.isEmpty() || baseName.contains(QLatin1Char('/')) ||
        baseName.contains(QLatin1Char('\\')))
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The screenshot filename format is invalid")};
    QString lastError = QCoreApplication::translate("ScreenshotImageFileService",
                                                    "No automatic screenshot folder is available");
    for (const QString& candidate : directories) {
        if (cancelled && cancelled())
            return {{},
                    QCoreApplication::translate("ScreenshotImageFileService",
                                                "The save was cancelled")};
        const QString directory = QDir::cleanPath(candidate.trimmed());
        if (candidate.trimmed().isEmpty())
            continue;
        if (!QDir().mkpath(directory)) {
            lastError =
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The screenshot folder could not be created: %1")
                    .arg(directory);
            continue;
        }
        const QDir target(directory);
        const auto extension = ScreenshotImageFileService::extension(format);
        const auto nameFor = [&](quint64 suffix) {
            const auto ending = suffix == 0 ? u'.' + extension
                                            : QStringLiteral("_%1.%2").arg(suffix).arg(extension);
            return snow_shot::storage::composeExportFileName(baseName, ending);
        };
        quint64 suffix = firstSuffix;
        auto name = nameFor(suffix);
        while (screenshot_export_file_transfer::pathExists(target.filePath(name))) {
            if (cancelled && cancelled())
                break;
            name = nameFor(++suffix);
        }
        if (cancelled && cancelled())
            return {{},
                    QCoreApplication::translate("ScreenshotImageFileService",
                                                "The save was cancelled")};
        screenshot_export_file_transfer::StagedFile staging(target, name);
        if (staging.path().isEmpty()) {
            lastError = staging.errorString();
            continue;
        }
        auto saved = writer(staging.path(), name);
        if (!saved.succeeded()) {
            lastError = std::move(saved.error);
            continue;
        }
        for (;; name = nameFor(++suffix)) {
            if (cancelled && cancelled())
                break;
            const auto path = target.absoluteFilePath(name);
            // Bind retained readers to the published bytes before another writer can replace them.
            if (retainFile)
                commitLock.lockForWrite();
            else
                commitLock.lockForRead();
            const auto unlock = qScopeGuard([] { commitLock.unlock(); });
            auto publication = staging.publish(path, cancelled);
            if (publication.success) {
                saved.path = path;
                saved.nextFilenameSuffix = suffix + 1;
                if (retainFile)
                    saved.reader = ScreenshotImageFileService::openExportReader(path);
                return saved;
            }
            if (!publication.conflict) {
                lastError = std::move(publication.error);
                break;
            }
        }
        if (cancelled && cancelled())
            return {{},
                    QCoreApplication::translate("ScreenshotImageFileService",
                                                "The save was cancelled")};
    }
    return {{}, lastError};
}
} // namespace

std::shared_ptr<QFile> ScreenshotImageFileService::openExportReader(const QString& path) {
    auto file = std::make_shared<QFile>(path);
#ifdef Q_OS_WIN
    // The file may be replaced while a network reply is streaming its previous contents.
    const auto nativePath = snow_shot::platform::windows::extendedFilePath(path);
    HANDLE handle = CreateFileW(reinterpret_cast<LPCWSTR>(nativePath.utf16()), GENERIC_READ,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_RDONLY | _O_BINARY);
    if (fd == -1) {
        CloseHandle(handle);
        return {};
    }
    if (!file->open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
        _close(fd);
        return {};
    }
#else
    if (!file->open(QIODevice::ReadOnly))
        return {};
#endif
    if (auto* app = QCoreApplication::instance(); app && file->thread() != app->thread())
        file->moveToThread(app->thread());
    return file;
}

ScreenshotImageFileSaveResult ScreenshotImageFileService::saveEncodedAutomatically(
    const QString& encodedFile, const QStringList& directories, ScreenshotImageFileFormat format,
    const QString& filenameFormat, const QDateTime& timestamp, std::function<bool()> cancelled,
    const snow_shot::storage::ScreenshotExportContext& names, bool retainFile,
    QByteArray sourceSha256, quint64 firstSuffix) {
    return savePreparedAutomatically(
        directories, format, filenameFormat, timestamp, cancelled, names, retainFile, firstSuffix,
        [&](const QString& path, const QString&) {
#ifdef Q_OS_MACOS
            // A completed private export can be cloned atomically on APFS. The two files
            // can be edited independently. Cross-volume and other filesystems use streaming.
            if (!sourceSha256.isEmpty() && !retainFile && (!cancelled || !cancelled()) &&
                ::clonefile(QFile::encodeName(encodedFile).constData(),
                            QFile::encodeName(path).constData(), 0) == 0)
                return ScreenshotImageFileSaveResult{
                    path, {}, sourceSha256, QFileInfo(path).size()};
#else
            Q_UNUSED(sourceSha256)
#endif
            return writeEncodedFile(encodedFile, path, format, cancelled);
        });
}

ScreenshotImageFileSaveResult
ScreenshotImageFileService::writeEncodedBytes(const QByteArray& bytes, const QString& path,
                                              ScreenshotImageFileFormat format,
                                              std::function<bool()> cancelled, bool retainFile) {
    const QString outputPath = normalizedPath(path, format);
    if (bytes.isEmpty())
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The encoded image is empty")};
    if (outputPath.isEmpty())
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "No output file was selected")};
    if (cancelled && cancelled())
        return {
            {},
            QCoreApplication::translate("ScreenshotImageFileService", "The save was cancelled")};
    if (!QDir().mkpath(QFileInfo(outputPath).absolutePath()))
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The output directory could not be created")};
    return writeAtomically(outputPath, retainFile, [&](QIODevice* device, QString* error) {
        for (qsizetype offset = 0; offset < bytes.size(); offset += 1024 * 1024) {
            if (cancelled && cancelled()) {
                *error = QCoreApplication::translate("ScreenshotImageFileService",
                                                     "The save was cancelled");
                return false;
            }
            const qsizetype count = qMin(qsizetype{1024 * 1024}, bytes.size() - offset);
            if (device->write(bytes.constData() + offset, count) != count) {
                *error = device->errorString();
                return false;
            }
        }
        if (cancelled && cancelled()) {
            *error =
                QCoreApplication::translate("ScreenshotImageFileService", "The save was cancelled");
            return false;
        }
        return true;
    });
}

ScreenshotImageFileSaveResult ScreenshotImageFileService::saveEncodedBytesAutomatically(
    const QByteArray& bytes, const QStringList& directories, ScreenshotImageFileFormat format,
    const QString& filenameFormat, const QDateTime& timestamp, std::function<bool()> cancelled,
    const snow_shot::storage::ScreenshotExportContext& names, bool retainFile,
    quint64 firstSuffix) {
    return savePreparedAutomatically(directories, format, filenameFormat, timestamp, cancelled,
                                     names, retainFile, firstSuffix,
                                     [&](const QString& path, const QString&) {
                                         return writeEncodedBytes(bytes, path, format, cancelled);
                                     });
}

ScreenshotImageFileSaveResult ScreenshotImageFileService::savePdfAutomatically(
    const screenshot_pdf::Payload& payload, const QStringList& directories,
    const QString& filenameFormat, const QDateTime& timestamp, ScreenshotPdfOptions options,
    std::function<bool()> cancelled, const snow_shot::storage::ScreenshotExportContext& names,
    bool retainFile, quint64 firstSuffix) {
    return savePreparedAutomatically(directories, ScreenshotImageFileFormat::Pdf, filenameFormat,
                                     timestamp, cancelled, names, retainFile, firstSuffix,
                                     [&](const QString& path, const QString& name) {
                                         options.title = QFileInfo(name).completeBaseName();
                                         return writePdf(payload, path, options, cancelled);
                                     });
}

QString ScreenshotImageFileService::suggestedBaseName(const QDateTime& timestamp) {
    return suggestedBaseName(QStringLiteral("SnowShot_{YYYY-MM-DD_HH-mm-ss}"), timestamp);
}

QString ScreenshotImageFileService::suggestedBaseName(
    const QString& filenameFormat, const QDateTime& timestamp,
    const snow_shot::storage::ScreenshotExportContext& names) {
    return snow_shot::storage::expandScreenshotExportVariables(filenameFormat, timestamp, names);
}

QString ScreenshotImageFileService::dialogFilter(ScreenshotImageFileFormat format) {
    return filterForFormat(format);
}

QString ScreenshotImageFileService::saveDialogFilter() {
    return QStringList{filterForFormat(ScreenshotImageFileFormat::Png),
                       filterForFormat(ScreenshotImageFileFormat::Jpeg),
                       filterForFormat(ScreenshotImageFileFormat::Bmp),
                       filterForFormat(ScreenshotImageFileFormat::Webp),
                       filterForFormat(ScreenshotImageFileFormat::Jxl),
                       filterForFormat(ScreenshotImageFileFormat::Avif),
                       filterForFormat(ScreenshotImageFileFormat::Tiff),
                       filterForFormat(ScreenshotImageFileFormat::Pdf)}
        .join(QStringLiteral(";;"));
}

QStringList ScreenshotImageFileService::automaticDirectories() {
    QStringList directories;
    for (QStandardPaths::StandardLocation location :
         {QStandardPaths::PicturesLocation, QStandardPaths::DocumentsLocation}) {
        const QString directory = QStandardPaths::writableLocation(location);
        if (directory.isEmpty()) {
            continue;
        }
        if (!directories.contains(directory, Qt::CaseInsensitive)) {
            directories.push_back(directory);
        }
    }
    return directories;
}

QStringList ScreenshotImageFileService::automaticDirectories(
    const QString& configuredDirectory, const QDateTime& timestamp,
    const snow_shot::storage::ScreenshotExportContext& names) {
    QStringList directories;
    const QString expanded =
        snow_shot::storage::expandScreenshotExportDirectory(configuredDirectory, timestamp, names);
    const QString configured = expanded.isEmpty() ? QString() : QDir::cleanPath(expanded);
    if (!configured.isEmpty() && (QFileInfo(configured).isDir() ||
                                  snow_shot::storage::containsTimeVariables(configuredDirectory))) {
        directories.push_back(configured);
    }
    for (const QString& fallback : automaticDirectories()) {
        if (!directories.contains(fallback, Qt::CaseInsensitive)) {
            directories.push_back(fallback);
        }
    }
    return directories;
}

QString ScreenshotImageFileService::saveDialogDirectory(
    const QString& lastDirectory, const QString& configuredDirectory, const QDateTime& timestamp,
    const snow_shot::storage::ScreenshotExportContext& names) {
    const QString remembered = lastDirectory.trimmed();
    if (!remembered.isEmpty()) {
        const QString cleaned = QDir::cleanPath(remembered);
        if (QFileInfo(cleaned).isDir()) {
            return cleaned;
        }
    }

    const QStringList candidates = automaticDirectories(configuredDirectory, timestamp, names);
    if (!candidates.isEmpty()) {
        return candidates.constFirst();
    }
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
}

QString ScreenshotImageFileService::extension(ScreenshotImageFileFormat format) {
    switch (format) {
    case ScreenshotImageFileFormat::Pdf:
        return QStringLiteral("pdf");
    case ScreenshotImageFileFormat::Png:
        return QStringLiteral("png");
    case ScreenshotImageFileFormat::Jpeg:
        return QStringLiteral("jpg");
    case ScreenshotImageFileFormat::Bmp:
        return QStringLiteral("bmp");
    case ScreenshotImageFileFormat::Webp:
        return QStringLiteral("webp");
    case ScreenshotImageFileFormat::Jxl:
        return QStringLiteral("jxl");
    case ScreenshotImageFileFormat::Avif:
        return QStringLiteral("avif");
    case ScreenshotImageFileFormat::Tiff:
        return QStringLiteral("tiff");
    }
    return {};
}

ScreenshotImageFileFormat ScreenshotImageFileService::formatForKey(const QString& key) {
    const QString normalized = key.trimmed().toLower();
    if (normalized == QStringLiteral("pdf"))
        return ScreenshotImageFileFormat::Pdf;
    if (normalized == QStringLiteral("jpeg") || normalized == QStringLiteral("jpg")) {
        return ScreenshotImageFileFormat::Jpeg;
    }
    if (normalized == QStringLiteral("bmp")) {
        return ScreenshotImageFileFormat::Bmp;
    }
    if (normalized == QStringLiteral("webp")) {
        return ScreenshotImageFileFormat::Webp;
    }
    if (normalized == QStringLiteral("jxl")) {
        return ScreenshotImageFileFormat::Jxl;
    }
    if (normalized == QStringLiteral("avif")) {
        return ScreenshotImageFileFormat::Avif;
    }
    if (normalized == QStringLiteral("tif") || normalized == QStringLiteral("tiff"))
        return ScreenshotImageFileFormat::Tiff;
    return ScreenshotImageFileFormat::Png;
}

QString ScreenshotImageFileService::formatKey(ScreenshotImageFileFormat format) {
    return format == ScreenshotImageFileFormat::Jpeg ? QStringLiteral("jpeg") : extension(format);
}

QString ScreenshotImageFileService::normalizedPath(QString path, ScreenshotImageFileFormat format) {
    path = QDir::cleanPath(path.trimmed());
    if (path.isEmpty()) {
        return {};
    }
    const QFileInfo information(path);
    const QString fileName = information.fileName();
    const qsizetype dot = fileName.lastIndexOf(QLatin1Char('.'));
    const bool hasExplicitSuffix = dot >= 0 && dot + 1 < fileName.size();
    // The format passed to write() describes the bytes being emitted. Always
    // make the filename agree with it; callers that need suffix inference do
    // that once, through formatForDialogSelection(), before writing.
    if (hasExplicitSuffix && dot > 0) {
        path.chop(fileName.size() - dot);
    } else if (path.endsWith(QLatin1Char('.'))) {
        path.chop(1);
    }
    if (format == ScreenshotImageFileFormat::Tiff &&
        information.suffix().compare(QStringLiteral("tif"), Qt::CaseInsensitive) == 0)
        return path + QStringLiteral(".tif");
    return path + QStringLiteral(".") + extension(format);
}

std::optional<ScreenshotImageFileFormat>
ScreenshotImageFileService::formatForPath(const QString& path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == QStringLiteral("pdf"))
        return ScreenshotImageFileFormat::Pdf;
    if (suffix == QStringLiteral("png")) {
        return ScreenshotImageFileFormat::Png;
    }
    if (suffix == QStringLiteral("jpg") || suffix == QStringLiteral("jpeg")) {
        return ScreenshotImageFileFormat::Jpeg;
    }
    if (suffix == QStringLiteral("bmp")) {
        return ScreenshotImageFileFormat::Bmp;
    }
    if (suffix == QStringLiteral("webp")) {
        return ScreenshotImageFileFormat::Webp;
    }
    if (suffix == QStringLiteral("jxl")) {
        return ScreenshotImageFileFormat::Jxl;
    }
    if (suffix == QStringLiteral("avif")) {
        return ScreenshotImageFileFormat::Avif;
    }
    if (suffix == QStringLiteral("tif") || suffix == QStringLiteral("tiff"))
        return ScreenshotImageFileFormat::Tiff;
    return std::nullopt;
}

ScreenshotImageFileFormat
ScreenshotImageFileService::formatForDialogSelection(const QString& path,
                                                     const QString& selectedFilter) {
    if (const auto fromPath = formatForPath(path); fromPath.has_value()) {
        return *fromPath;
    }
    for (ScreenshotImageFileFormat format :
         {ScreenshotImageFileFormat::Png, ScreenshotImageFileFormat::Jpeg,
          ScreenshotImageFileFormat::Bmp, ScreenshotImageFileFormat::Webp,
          ScreenshotImageFileFormat::Jxl, ScreenshotImageFileFormat::Avif,
          ScreenshotImageFileFormat::Tiff, ScreenshotImageFileFormat::Pdf}) {
        if (selectedFilter == filterForFormat(format)) {
            return format;
        }
    }
    return ScreenshotImageFileFormat::Png;
}

bool ScreenshotImageFileService::supportsSize(QSize size, ScreenshotImageFileFormat format) {
    using namespace snow_shot::image_codec;
    if (size.isEmpty())
        return false;
    const auto width = static_cast<std::uint32_t>(size.width());
    const auto height = static_cast<std::uint32_t>(size.height());
    if (!supportsExportRows(width, height) ||
        (format != ScreenshotImageFileFormat::Png &&
         std::uint64_t{width} * height > kMaximumMaterializedExportPixels))
        return false;
    if (format == ScreenshotImageFileFormat::Pdf) {
        constexpr snow::image::EncoderLimits pdfLimits{1'000'000, 1'000'000, 1};
        return pdfLimits.supports_dimensions(width, height);
    }
    const auto info = encoderInfo(snowImageFormat(format));
    return info && info->limits.supports_dimensions(width, height);
}

QString ScreenshotImageFileService::unsupportedSizeError() {
    return QCoreApplication::translate("ScreenshotSaveAsFileDialog",
                                       "The dimensions are not supported by this image format");
}

ScreenshotImageFileSaveResult
ScreenshotImageFileService::writeEncodedFile(const QString& encodedFile, const QString& path,
                                             ScreenshotImageFileFormat format,
                                             std::function<bool()> cancelled, bool retainFile) {
    const QString outputPath = normalizedPath(path, format);
    if (outputPath.isEmpty())
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "No output file was selected")};
    const QString cancelledMessage =
        QCoreApplication::translate("ScreenshotImageFileService", "The save was cancelled");
    if (cancelled && cancelled())
        return {{}, cancelledMessage};
    if (!QDir().mkpath(QFileInfo(outputPath).absolutePath()))
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The output directory could not be created")};
    return writeAtomically(outputPath, retainFile, [&](QIODevice* device, QString* error) {
        QFile input(encodedFile);
        if (!input.open(QIODevice::ReadOnly)) {
            *error = input.errorString();
            return false;
        }
        if (input.size() == 0) {
            *error = QCoreApplication::translate("ScreenshotImageFileService",
                                                 "The encoded image is empty");
            return false;
        }
        while (!input.atEnd()) {
            if (cancelled && cancelled()) {
                *error = cancelledMessage;
                return false;
            }
            const QByteArray bytes = input.read(1024 * 1024);
            if (bytes.isEmpty() || device->write(bytes) != bytes.size()) {
                *error = input.error() != QFileDevice::NoError ? input.errorString()
                                                               : device->errorString();
                return false;
            }
        }
        if (cancelled && cancelled()) {
            *error = cancelledMessage;
            return false;
        }
        return true;
    });
}

ScreenshotImageFileSaveResult
ScreenshotImageFileService::writePdf(const screenshot_pdf::Payload& payload, const QString& path,
                                     ScreenshotPdfOptions options, std::function<bool()> cancelled,
                                     bool retainFile) {
    const QString outputPath = normalizedPath(path, ScreenshotImageFileFormat::Pdf);
    if (outputPath.isEmpty())
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "No output file was selected")};
    if (cancelled && cancelled())
        return {
            {},
            QCoreApplication::translate("ScreenshotImageFileService", "The save was cancelled")};
    if (!QDir().mkpath(QFileInfo(outputPath).absolutePath()))
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The output directory could not be created")};
    if (options.title.isEmpty())
        options.title = QFileInfo(outputPath).completeBaseName();
    if (!options.creationTime.isValid())
        options.creationTime = QDateTime::currentDateTimeUtc();
    return writeAtomically(outputPath, retainFile, [&](QIODevice* device, QString* error) {
        return screenshot_pdf::write(payload, device, options, error, cancelled);
    });
}

ScreenshotImageFileSaveResult
ScreenshotImageFileService::write(const QImage& image, const QString& path,
                                  ScreenshotImageFileFormat format, ScreenshotPdfOptions pdf,
                                  std::function<bool()> cancelled,
                                  ScreenshotImageEncodingOptions encoding, bool retainFile) {
    if (format == ScreenshotImageFileFormat::Pdf || format == ScreenshotImageFileFormat::Tiff ||
        cancelled) {
        auto source = snow_shot::image_codec::srgbRowSource(image);
        source.cancellationRequested = std::move(cancelled);
        return write(source, path, format, std::move(pdf), encoding, retainFile);
    }
    if (image.isNull()) {
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The screenshot image is empty")};
    }
    if (!supportsSize(image.size(), format))
        return {{}, unsupportedSizeError()};
    const QString outputPath = normalizedPath(path, format);
    if (outputPath.isEmpty()) {
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "No output file was selected")};
    }

    return writeAtomically(
        outputPath, retainFile, [image, format, encoding](QIODevice* device, QString* error) {
            return snow_shot::image_codec::encodeToDevice(image, device, snowImageFormat(format),
                                                          encodeOptions(format, encoding), error);
        });
}

ScreenshotImageFileSaveResult
ScreenshotImageFileService::write(const snow_shot::storage::PreparedPngImage& png,
                                  const QString& path, std::function<bool()> cancelled,
                                  bool retainFile) {
    const QString outputPath = normalizedPath(path, ScreenshotImageFileFormat::Png);
    if (!png.isValid())
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The screenshot image is empty")};
    if (outputPath.isEmpty())
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "No output file was selected")};
    const QString cancelledMessage =
        QCoreApplication::translate("ScreenshotImageFileService", "The save was cancelled");
    if (cancelled && cancelled())
        return {{}, cancelledMessage};
    if (!QDir().mkpath(QFileInfo(outputPath).absolutePath()))
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The output directory could not be created")};
    return writeAtomically(
        outputPath, retainFile,
        [&png, &cancelled, &cancelledMessage](QIODevice* device, QString* error) {
            if (cancelled && cancelled()) {
                *error = cancelledMessage;
                return false;
            }
            const QByteArray& bytes = png.bytes();
            if (device->write(bytes) != bytes.size()) {
                *error = device->errorString();
                return false;
            }
            if (cancelled && cancelled()) {
                *error = cancelledMessage;
                return false;
            }
            return true;
        });
}

ScreenshotImageFileSaveResult
ScreenshotImageFileService::write(const ScreenshotImageRowSource& source, const QString& path,
                                  ScreenshotImageFileFormat format, ScreenshotPdfOptions pdf,
                                  ScreenshotImageEncodingOptions encoding, bool retainFile) {
    if (!source.isValid()) {
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The screenshot image source is empty")};
    }
    if (!supportsSize(source.size, format))
        return {{}, unsupportedSizeError()};
    const QString outputPath = normalizedPath(path, format);
    if (outputPath.isEmpty()) {
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "No output file was selected")};
    }
    if (format == ScreenshotImageFileFormat::Pdf) {
        QString error;
        pdf.quality = qBound(0, encoding.quality, 100);
        auto payload = screenshot_pdf::prepare(source, pdf.quality, &error);
        return payload ? writePdf(*payload, outputPath, std::move(pdf),
                                  source.cancellationRequested, retainFile)
                       : ScreenshotImageFileSaveResult{{}, error};
    }
    if (format == ScreenshotImageFileFormat::Tiff) {
        if (source.cancellationRequested && source.cancellationRequested())
            return {{},
                    QCoreApplication::translate("ScreenshotImageFileService",
                                                "The save was cancelled")};
        QTemporaryDir directory(
            snow_shot::storage::temporaryTemplate(QStringLiteral("snow-shot-tiff")));
        if (!directory.isValid())
            return {{}, directory.errorString()};
        const QString stagedPath = directory.filePath(QStringLiteral("encoded.tiff"));
        QFile staged(stagedPath);
        if (!staged.open(QIODevice::WriteOnly))
            return {{}, staged.errorString()};
        QString error;
        if (!snow_shot::image_codec::encodeToDevice(source, &staged, snowImageFormat(format),
                                                    encodeOptions(format, encoding), &error))
            return {{}, error};
        if (!staged.flush())
            return {{}, staged.errorString()};
        staged.close();
        return writeEncodedFile(stagedPath, outputPath, format, source.cancellationRequested,
                                retainFile);
    }
    return writeAtomically(
        outputPath, retainFile, [&source, format, encoding](QIODevice* device, QString* error) {
            return snow_shot::image_codec::encodeToDevice(source, device, snowImageFormat(format),
                                                          encodeOptions(format, encoding), error);
        });
}

ScreenshotImageFileSaveResult ScreenshotImageFileService::saveAutomatically(
    const QImage& image, const QStringList& candidateDirectories, const QDateTime& timestamp) {
    return saveAutomatically(image, candidateDirectories, ScreenshotImageFileFormat::Png,
                             QStringLiteral("SnowShot_{YYYY-MM-DD_HH-mm-ss}"), timestamp);
}

ScreenshotImageFileSaveResult ScreenshotImageFileService::saveAutomatically(
    const QImage& image, const QStringList& candidateDirectories, ScreenshotImageFileFormat format,
    const QString& filenameFormat, const QDateTime& timestamp, ScreenshotPdfOptions pdf,
    ScreenshotImageEncodingOptions encoding,
    const snow_shot::storage::ScreenshotExportContext& names, bool retainFile) {
    if (image.isNull()) {
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The screenshot image is empty")};
    }

    pdf.quality = qBound(0, encoding.quality, 100);
    return savePreparedAutomatically(candidateDirectories, format, filenameFormat, timestamp, {},
                                     names, retainFile, 0,
                                     [&](const QString& path, const QString& name) {
                                         if (format == ScreenshotImageFileFormat::Pdf)
                                             pdf.title = QFileInfo(name).completeBaseName();
                                         return write(image, path, format, pdf, {}, encoding);
                                     });
}

ScreenshotImageFileSaveResult ScreenshotImageFileService::saveAutomatically(
    const ScreenshotImageRowSource& source, const QStringList& candidateDirectories,
    ScreenshotImageFileFormat format, const QString& filenameFormat, const QDateTime& timestamp,
    ScreenshotPdfOptions pdf, ScreenshotImageEncodingOptions encoding,
    const snow_shot::storage::ScreenshotExportContext& names, bool retainFile,
    quint64 firstSuffix) {
    if (!source.isValid()) {
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The screenshot image source is empty")};
    }

    pdf.quality = qBound(0, encoding.quality, 100);
    return savePreparedAutomatically(candidateDirectories, format, filenameFormat, timestamp,
                                     source.cancellationRequested, names, retainFile, firstSuffix,
                                     [&](const QString& path, const QString& name) {
                                         if (format == ScreenshotImageFileFormat::Pdf)
                                             pdf.title = QFileInfo(name).completeBaseName();
                                         return write(source, path, format, pdf, encoding);
                                     });
}

ScreenshotImageFileSaveResult ScreenshotImageFileService::saveAutomatically(
    const snow_shot::storage::PreparedPngImage& png, const QStringList& candidateDirectories,
    const QString& filenameFormat, const QDateTime& timestamp, std::function<bool()> cancelled,
    const snow_shot::storage::ScreenshotExportContext& names, bool retainFile,
    quint64 firstSuffix) {
    if (!png.isValid())
        return {{},
                QCoreApplication::translate("ScreenshotImageFileService",
                                            "The screenshot image is empty")};
    return savePreparedAutomatically(
        candidateDirectories, ScreenshotImageFileFormat::Png, filenameFormat, timestamp, cancelled,
        names, retainFile, firstSuffix,
        [&](const QString& path, const QString&) { return write(png, path, cancelled); });
}

bool ScreenshotImageFileService::publishFileToClipboard(QClipboard* clipboard,
                                                        const QString& path) {
    if (clipboard == nullptr || path.isEmpty() || !QFileInfo::exists(path)) {
        return false;
    }
    auto* mimeData = new QMimeData();
    mimeData->setUrls({QUrl::fromLocalFile(QFileInfo(path).absoluteFilePath())});
    clipboard->setMimeData(mimeData, QClipboard::Clipboard);
    return true;
}
