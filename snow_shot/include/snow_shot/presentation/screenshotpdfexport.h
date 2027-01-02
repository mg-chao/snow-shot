#pragma once

#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/pdfpage.h"
#include "snow_shot/presentation/screenshotimagerowsource.h"
#include <QDateTime>
#include <QRectF>
#include <QTemporaryDir>
#include <functional>
#include <memory>
#include <optional>

class QIODevice;

namespace screenshot_pdf {
struct Metadata {
    QString title{};
    QDateTime creationTime{};
};
[[nodiscard]] constexpr int effectiveQuality(int quality) {
    return qBound(1, quality, 100);
}
} // namespace screenshot_pdf

struct ScreenshotPdfOptions {
    snow_shot::pdf::PageSettings page{};
    screenshot_pdf::Metadata metadata{};

    // Resolve the title from the final name before writing to a staging path.
    [[nodiscard]] ScreenshotPdfOptions forFile(const QString& name) const;
};

namespace screenshot_pdf {
// Compressed tiles live on disk, independently of document layout and metadata.
struct Tile {
    QRect rect;
    qint64 offset = 0;
    qsizetype colorBytes = 0;
    qsizetype alphaBytes = 0;
};
struct Payload {
    QTemporaryDir directory{snow_shot::storage::temporaryTemplate(QStringLiteral("export"))};
    QSize size;
    int quality = 100;
    QList<Tile> tiles;
    [[nodiscard]] QString path() const;
};
using PreparedImage = std::shared_ptr<const Payload>;
using Cancelled = std::function<bool()>;
using Progress = std::function<void(qreal)>;
// verifiedOpaque may be set only after every source pixel's alpha was established as 255.
[[nodiscard]] PreparedImage prepare(const ScreenshotImageRowSource& source, int quality,
                                    QString* error, bool verifiedOpaque = false,
                                    const Progress& progress = {});
struct Layer {
    PreparedImage payload;
    QRectF imageMillimeters;
    // Top-left based, like imageMillimeters. A clip allows the image to extend beyond the page.
    std::optional<QRectF> clipMillimeters;
};
// The producer is invoked once per page, immediately before writing that page. Its payloads
// retire before the next invocation, keeping document working memory independent of page count.
struct Page {
    QSizeF pageMillimeters;
    QList<Layer> layers;
};
using PageProducer = std::function<bool(qsizetype, Page*, QString*)>;
using DocumentProgress = std::function<void(qsizetype, qreal)>;
[[nodiscard]] bool writeDocument(qsizetype pageCount, const PageProducer& produce,
                                 QIODevice* output, const Metadata& metadata, QString* error,
                                 const Cancelled& cancelled = {},
                                 const DocumentProgress& progress = {});
// Counts the same serialized objects as write(), without opening the tile file.
[[nodiscard]] std::optional<qint64> measure(const PreparedImage& payload,
                                            const ScreenshotPdfOptions& options, QString* error);
[[nodiscard]] bool write(const PreparedImage& payload, QIODevice* output,
                         const ScreenshotPdfOptions& options, QString* error,
                         const Cancelled& cancelled = {});
[[nodiscard]] bool decodeTiles(const Payload& payload,
                               const std::function<bool(QRect, const QImage&)>& consume,
                               QString* error, const Cancelled& cancelled = {}, QRect region = {});
} // namespace screenshot_pdf
