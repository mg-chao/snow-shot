#include "snow_shot/storage/preparedpngimage.h"

#include <QBuffer>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QTemporaryDir>

#include <algorithm>
#include <utility>

namespace snow_shot::storage {
namespace {
bool hasExpectedPngHeader(QIODevice& device, const QSize& expectedSize) {
    QImageReader reader(&device);
    reader.setDecideFormatFromContent(true);
    return !expectedSize.isEmpty() && reader.canRead() &&
           reader.format().compare("png", Qt::CaseInsensitive) == 0 &&
           reader.size() == expectedSize;
}

bool hasExpectedPngHeader(const QByteArray& bytes, const QSize& expectedSize) {
    if (bytes.isEmpty() || !expectedSize.isValid() || expectedSize.isEmpty()) {
        return false;
    }
    QBuffer buffer;
    buffer.setData(bytes);
    return buffer.open(QIODevice::ReadOnly) && hasExpectedPngHeader(buffer, expectedSize);
}
} // namespace

PreparedPngImage::PreparedPngImage(QSize pixelSize, std::shared_ptr<const QByteArray> bytes)
    : m_pixelSize(pixelSize), m_bytes(std::move(bytes)), m_valid(true) {}

std::optional<PreparedPngImage>
PreparedPngImage::fromBytes(QSize pixelSize, std::shared_ptr<const QByteArray> bytes) {
    if (bytes == nullptr || !hasExpectedPngHeader(*bytes, pixelSize)) {
        return std::nullopt;
    }
    return PreparedPngImage(pixelSize, std::move(bytes));
}

std::optional<PreparedPngImage> PreparedPngImage::fromBytes(QSize pixelSize, QByteArray bytes) {
    return fromBytes(pixelSize, std::make_shared<const QByteArray>(std::move(bytes)));
}

bool PreparedPngImage::isValid() const {
    return m_valid;
}

QSize PreparedPngImage::pixelSize() const {
    return m_pixelSize;
}

const QByteArray& PreparedPngImage::bytes() const {
    static const QByteArray empty;
    return m_bytes != nullptr ? *m_bytes : empty;
}

const std::shared_ptr<const QByteArray>& PreparedPngImage::sharedBytes() const {
    return m_bytes;
}

PreparedPngPayload::PreparedPngPayload(PreparedPngImage image)
    : m_image(std::move(image)), m_pixelSize(m_image.pixelSize()),
      m_byteCount(m_image.bytes().size()) {}

std::optional<PreparedPngPayload>
PreparedPngPayload::fromSpillFile(QSize size, std::shared_ptr<QTemporaryDir> directory,
                                  const QString& path) {
    QFile file(path);
    if (!directory || !directory->isValid() ||
        QFileInfo(path).absolutePath() != directory->path() || !file.open(QIODevice::ReadOnly) ||
        !hasExpectedPngHeader(file, size))
        return std::nullopt;
    PreparedPngPayload payload;
    payload.m_pixelSize = size;
    payload.m_byteCount = file.size();
    payload.m_directory = std::move(directory);
    payload.m_path = path;
    return payload;
}

bool PreparedPngPayload::writeTo(QIODevice& output) const {
    if (m_image.isValid())
        return output.write(m_image.bytes()) == m_byteCount;
    QFile file(m_path);
    if (!file.open(QIODevice::ReadOnly) || file.size() != m_byteCount)
        return false;
    QByteArray buffer(256 * 1024, Qt::Uninitialized);
    qint64 remaining = m_byteCount;
    while (remaining > 0) {
        const auto read = file.read(buffer.data(), std::min<qint64>(remaining, buffer.size()));
        if (read <= 0 || output.write(buffer.constData(), read) != read)
            return false;
        remaining -= read;
    }
    return true;
}

} // namespace snow_shot::storage
