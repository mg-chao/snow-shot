// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/imagecropedges.h"
#include <QRegion>

class QPainter;

namespace snow_shot::presentation {

// Caches only visible bands. The source image and history are shared with the
// document for the duration of a drag.
class ImageCropPreview {
  public:
    // Returns damage in source pixels, including pixels restored after a move or cancel.
    [[nodiscard]] QRegion update(const QImage& image, const ImageEditingStrip& strip,
                                 const ImageCropHistory& history);
    bool isEmpty() const {
        return m_bands.isEmpty();
    }
    void draw(QPainter& painter, const QTransform& imageToView, const QRegion& exposed);

  private:
    struct Band {
        ImageCropEdges edges;
        QRect coverage;
        QRect tile;
        QImage pixels;
    };
    bool prepareTile(Band& band, const QRect& tile) const;

    QList<Band> m_bands;
    QImage m_image;
    QImage::Format m_format = QImage::Format_Invalid;
    ImageCropHistory m_history;
};

} // namespace snow_shot::presentation
