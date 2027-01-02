// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/screenshotexportcoordinator.h"
#include <QQueue>

namespace snow_shot::presentation {

// One foreground job per document. Consecutive transforms can queue, but strip
// coordinates and history destinations are meaningful only for the current image.
class ImageEditController final : public QObject {
    Q_OBJECT
  public:
    using Transform = ImageEditingDocument::Transform;
    explicit ImageEditController(ImageEditingDocument& document);
    ~ImageEditController() override;

    bool busy() const {
        return m_phase != Phase::Idle;
    }
    bool canTransform(Transform operation) const;
    void transform(Transform operation);
    void setAngle(int degrees);
    void rasterize();
    void editStrip(ImageEditingStrip strip, QPoint sample);
    bool travelHistory(bool redo);
    void cancel();

  signals:
    void stateChanged();
    void failed(SnowCanvasImageEditResult result);

  private:
    enum class Phase { Idle, Exclusive, Transforming };
    bool submit(ImageEditingDocument::Edit edit, Phase phase);
    void complete(quint64 generation, SnowCanvasImageEditResult result, bool reportFailure);
    void finish();

    ImageEditingDocument& m_document;
    ScreenshotExportJobHandle m_job;
    quint64 m_generation = 0;
    Phase m_phase = Phase::Idle;
    QQueue<Transform> m_queue;
    ImageEditingTransform m_target;
};
} // namespace snow_shot::presentation
