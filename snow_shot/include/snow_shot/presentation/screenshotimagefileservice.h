#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTIMAGEFILESERVICE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTIMAGEFILESERVICE_H

#include "snow_shot/presentation/screenshotimagerowsource.h"
#include "snow_shot/storage/preparedpngimage.h"
#include "snow_shot/storage/screenshotexportvariables.h"

#include "snow_shot/presentation/screenshotpdfexport.h"

#include <QDateTime>
#include <QImage>
#include <QString>
#include <QStringList>

#include <snow/image/codec.h>
#include <snow/image/format.h>

#include <optional>
#include <memory>
#include <functional>

class QClipboard;
class QFile;

enum class ScreenshotImageFileFormat {
    Png,
    Jpeg,
    Webp,
    Jxl,
    Avif,
    Bmp,
    Pdf,
    Tiff,
};

enum class ScreenshotCompressionLevel {
    Low,
    Medium,
    High,
};

struct ScreenshotImageEncodingOptions {
    int quality = 100;
    ScreenshotCompressionLevel compressionLevel = ScreenshotCompressionLevel::Medium;

    friend bool operator==(const ScreenshotImageEncodingOptions&,
                           const ScreenshotImageEncodingOptions&) = default;
};

struct ScreenshotImageFileSaveResult {
    QString path;
    QString error;
    QByteArray encodedSha256{};
    qint64 encodedByteCount = -1;
    std::shared_ptr<QFile> reader{};
    quint64 nextFilenameSuffix = 0;

    [[nodiscard]] bool succeeded() const {
        return !path.isEmpty() && error.isEmpty();
    }
};

class ScreenshotImageFileService final {
  public:
    [[nodiscard]] static std::shared_ptr<QFile> openExportReader(const QString& path);
    [[nodiscard]] static QString
    suggestedBaseName(const QDateTime& timestamp = QDateTime::currentDateTime());
    [[nodiscard]] static QString
    suggestedBaseName(const QString& filenameFormat,
                      const QDateTime& timestamp = QDateTime::currentDateTime(),
                      const snow_shot::storage::ScreenshotExportContext& names = {});
    [[nodiscard]] static QString dialogFilter(ScreenshotImageFileFormat format);
    [[nodiscard]] static QString saveDialogFilter();
    [[nodiscard]] static QStringList automaticDirectories();
    [[nodiscard]] static QStringList
    automaticDirectories(const QString& configuredDirectory,
                         const QDateTime& timestamp = QDateTime::currentDateTime(),
                         const snow_shot::storage::ScreenshotExportContext& names = {});
    [[nodiscard]] static QString
    saveDialogDirectory(const QString& lastDirectory, const QString& configuredDirectory,
                        const QDateTime& timestamp = QDateTime::currentDateTime(),
                        const snow_shot::storage::ScreenshotExportContext& names = {});
    [[nodiscard]] static QString extension(ScreenshotImageFileFormat format);
    [[nodiscard]] static ScreenshotImageFileFormat formatForKey(const QString& key);
    [[nodiscard]] static QString formatKey(ScreenshotImageFileFormat format);
    [[nodiscard]] static QString normalizedPath(QString path, ScreenshotImageFileFormat format);
    [[nodiscard]] static std::optional<ScreenshotImageFileFormat>
    formatForPath(const QString& path);
    [[nodiscard]] static ScreenshotImageFileFormat
    formatForDialogSelection(const QString& path, const QString& selectedFilter);
    [[nodiscard]] static snow::image::Format snowImageFormat(ScreenshotImageFileFormat format);
    [[nodiscard]] static bool supportsQuality(ScreenshotImageFileFormat format);
    [[nodiscard]] static bool supportsCompressionLevel(ScreenshotImageFileFormat format);
    [[nodiscard]] static QString compressionLevelKey(ScreenshotCompressionLevel level);
    [[nodiscard]] static ScreenshotCompressionLevel compressionLevelForKey(const QString& key);
    [[nodiscard]] static snow::image::EncodeOptions
    encodeOptions(ScreenshotImageFileFormat format, ScreenshotImageEncodingOptions options = {});
    [[nodiscard]] static snow::image::EncodeOptions encodeOptions(ScreenshotImageFileFormat format,
                                                                  int quality);
    [[nodiscard]] static bool supportsSize(QSize size, ScreenshotImageFileFormat format);
    [[nodiscard]] static QString unsupportedSizeError();
    [[nodiscard]] static ScreenshotImageFileSaveResult
    writeEncodedFile(const QString& encodedFile, const QString& path,
                     ScreenshotImageFileFormat format, std::function<bool()> cancelled = {},
                     bool retainFile = false);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    writeEncodedBytes(const QByteArray& bytes, const QString& path,
                      ScreenshotImageFileFormat format, std::function<bool()> cancelled = {},
                      bool retainFile = false);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    saveEncodedBytesAutomatically(const QByteArray& bytes, const QStringList& directories,
                                  ScreenshotImageFileFormat format, const QString& filenameFormat,
                                  const QDateTime& timestamp, std::function<bool()> cancelled = {},
                                  const snow_shot::storage::ScreenshotExportContext& names = {},
                                  bool retainFile = false, quint64 firstSuffix = 0);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    saveEncodedAutomatically(const QString& encodedFile, const QStringList& candidateDirectories,
                             ScreenshotImageFileFormat format, const QString& filenameFormat,
                             const QDateTime& timestamp, std::function<bool()> cancelled = {},
                             const snow_shot::storage::ScreenshotExportContext& names = {},
                             bool retainFile = false, QByteArray sourceSha256 = {},
                             quint64 firstSuffix = 0);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    savePdfAutomatically(const screenshot_pdf::PreparedImage& payload,
                         const QStringList& candidateDirectories, const QString& filenameFormat,
                         const QDateTime& timestamp, ScreenshotPdfOptions options,
                         std::function<bool()> cancelled = {},
                         const snow_shot::storage::ScreenshotExportContext& names = {},
                         bool retainFile = false, quint64 firstSuffix = 0);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    write(const snow_shot::storage::PreparedPngImage& png, const QString& path,
          std::function<bool()> cancelled = {}, bool retainFile = false);

    [[nodiscard]] static ScreenshotImageFileSaveResult
    writePdf(const screenshot_pdf::PreparedImage& payload, const QString& path,
             ScreenshotPdfOptions options, std::function<bool()> cancelled = {},
             bool retainFile = false);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    write(const QImage& image, const QString& path, ScreenshotImageFileFormat format,
          ScreenshotPdfOptions pdf = {}, std::function<bool()> cancelled = {},
          ScreenshotImageEncodingOptions encoding = {}, bool retainFile = false);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    write(const ScreenshotImageRowSource& source, const QString& path,
          ScreenshotImageFileFormat format, ScreenshotPdfOptions pdf = {},
          ScreenshotImageEncodingOptions encoding = {}, bool retainFile = false);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    saveAutomatically(const QImage& image, const QStringList& candidateDirectories,
                      const QDateTime& timestamp);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    saveAutomatically(const QImage& image, const QStringList& candidateDirectories,
                      ScreenshotImageFileFormat format, const QString& filenameFormat,
                      const QDateTime& timestamp = QDateTime::currentDateTime(),
                      ScreenshotPdfOptions pdf = {}, ScreenshotImageEncodingOptions encoding = {},
                      const snow_shot::storage::ScreenshotExportContext& names = {},
                      bool retainFile = false);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    saveAutomatically(const ScreenshotImageRowSource& source,
                      const QStringList& candidateDirectories, ScreenshotImageFileFormat format,
                      const QString& filenameFormat,
                      const QDateTime& timestamp = QDateTime::currentDateTime(),
                      ScreenshotPdfOptions pdf = {}, ScreenshotImageEncodingOptions encoding = {},
                      const snow_shot::storage::ScreenshotExportContext& names = {},
                      bool retainFile = false, quint64 firstSuffix = 0);
    [[nodiscard]] static bool publishFileToClipboard(QClipboard* clipboard, const QString& path);
    [[nodiscard]] static ScreenshotImageFileSaveResult
    saveAutomatically(const snow_shot::storage::PreparedPngImage& png,
                      const QStringList& candidateDirectories, const QString& filenameFormat,
                      const QDateTime& timestamp = QDateTime::currentDateTime(),
                      std::function<bool()> cancelled = {},
                      const snow_shot::storage::ScreenshotExportContext& names = {},
                      bool retainFile = false, quint64 firstSuffix = 0);
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTIMAGEFILESERVICE_H
