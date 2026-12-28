#ifndef SNOW_SHOT_STORAGE_PREPAREDPNGIMAGE_H
#define SNOW_SHOT_STORAGE_PREPAREDPNGIMAGE_H

#include <QByteArray>
#include <QSize>
#include <QString>

#include <memory>
#include <optional>

class QIODevice;
class QTemporaryDir;

namespace snow_shot::storage {

class PreparedPngImage final {
  public:
    PreparedPngImage() = default;

    [[nodiscard]] static std::optional<PreparedPngImage>
    fromBytes(QSize pixelSize, std::shared_ptr<const QByteArray> bytes);
    [[nodiscard]] static std::optional<PreparedPngImage> fromBytes(QSize pixelSize,
                                                                   QByteArray bytes);

    [[nodiscard]] bool isValid() const;
    [[nodiscard]] QSize pixelSize() const;
    [[nodiscard]] const QByteArray& bytes() const;
    [[nodiscard]] const std::shared_ptr<const QByteArray>& sharedBytes() const;

  private:
    PreparedPngImage(QSize pixelSize, std::shared_ptr<const QByteArray> bytes);

    QSize m_pixelSize;
    std::shared_ptr<const QByteArray> m_bytes;
    bool m_valid = false;
};

// A completed PNG can outlive its encoder without retaining the source pixels.
// Only the encoder's private spill file is eligible, never a user-editable export.
class PreparedPngPayload final {
  public:
    PreparedPngPayload(PreparedPngImage image);
    [[nodiscard]] static std::optional<PreparedPngPayload>
    fromSpillFile(QSize size, std::shared_ptr<QTemporaryDir> directory, const QString& path);

    [[nodiscard]] QSize pixelSize() const {
        return m_pixelSize;
    }
    [[nodiscard]] qint64 byteCount() const {
        return m_byteCount;
    }
    [[nodiscard]] const PreparedPngImage& memoryImage() const {
        return m_image;
    }
    [[nodiscard]] bool writeTo(QIODevice& output) const;

  private:
    PreparedPngPayload() = default;
    PreparedPngImage m_image;
    QSize m_pixelSize;
    qint64 m_byteCount = 0;
    std::shared_ptr<QTemporaryDir> m_directory;
    QString m_path;
};

} // namespace snow_shot::storage

#endif // SNOW_SHOT_STORAGE_PREPAREDPNGIMAGE_H
