// SPDX-License-Identifier: GPL-3.0-or-later
#include "imageeditcontroller.h"

#include <QPointer>
#include <memory>
#include <utility>

namespace snow_shot::presentation {
ImageEditController::ImageEditController(ImageEditingDocument& document) : m_document(document) {
    connect(&document, &ImageEditingDocument::baseImageChanged, this, [this] {
        // Our own completion retires its handle before publishing the raster.
        if (m_job.isValid())
            cancel();
    });
}

ImageEditController::~ImageEditController() {
    m_job.cancel();
}

bool ImageEditController::canTransform(Transform operation) const {
    if (m_phase == Phase::Exclusive || m_document.image().isNull())
        return false;
    return operation != Transform::Reset ||
           (busy() ? !m_target.isIdentity() : m_document.hasTransform());
}

void ImageEditController::transform(Transform operation) {
    if (!canTransform(operation))
        return;
    const auto current = busy() ? m_target : m_document.transform();
    m_target = current.applied(operation);
    if (busy()) {
        m_queue.enqueue(operation);
        emit stateChanged();
        return;
    }
    submit(m_document.transformRequest(operation), Phase::Transforming);
}

void ImageEditController::setAngle(int degrees) {
    if (busy() || m_document.image().isNull())
        return;
    m_target = m_document.transform().withAngle(degrees);
    submit(m_document.angleRequest(degrees), Phase::Transforming);
}

void ImageEditController::rasterize() {
    if (!busy() && m_document.canRasterize())
        submit(m_document.rasterizeRequest(), Phase::Exclusive);
}

void ImageEditController::editStrip(ImageEditingStrip strip, QPoint sample) {
    if (!busy() && strip.canApply(m_document.image().size()))
        submit(m_document.stripRequest(strip, sample), Phase::Exclusive);
}

bool ImageEditController::travelHistory(bool redo) {
    if (busy())
        return false;
    return submit(m_document.historyTransition(redo), Phase::Exclusive);
}

void ImageEditController::cancel() {
    ++m_generation;
    m_job.cancel();
    m_job = {};
    if (busy())
        finish();
}

void ImageEditController::finish() {
    m_queue.clear();
    m_phase = Phase::Idle;
    emit stateChanged();
}

void ImageEditController::complete(quint64 generation, SnowCanvasImageEditResult result,
                                   bool reportFailure) {
    if (generation != m_generation)
        return;
    if (result == SnowCanvasImageEditResult::Applied && !m_queue.isEmpty()) {
        // Capture the revision just published. Every click remains independently undoable.
        submit(m_document.transformRequest(m_queue.dequeue()), Phase::Transforming);
        return;
    }
    const QPointer<ImageEditController> lifetime(this);
    if (busy())
        finish();
    if (lifetime && generation == m_generation && reportFailure &&
        result != SnowCanvasImageEditResult::Applied)
        emit failed(result);
}

bool ImageEditController::submit(ImageEditingDocument::Edit edit, Phase phase) {
    const QPointer<ImageEditController> lifetime(this);
    const auto generation = ++m_generation;
    // The document chooses the same execution path for forward and reverse edits.
    // Viewport updates never block keyboard repeats or wait for raster workers.
    if (!edit.needsWorker()) {
        using Kind = ImageEditingDocument::Edit::Kind;
        const auto kind = edit.kind();
        const auto result =
            kind == Kind::Unchanged
                ? SnowCanvasImageEditResult::Applied
                : m_document.applyEdit(ImageEditingDocument::prepareEdit(std::move(edit)));
        if (lifetime)
            complete(generation, result, kind != Kind::DrawingHistory);
        return result == SnowCanvasImageEditResult::Applied;
    }
    if (!busy()) {
        m_phase = phase;
        emit stateChanged();
        if (!lifetime || generation != m_generation)
            return false;
    }
    const auto workingBytes = edit.workingBytes();
    auto prepared = std::make_shared<ImageEditingDocument::Edit>();
    m_job = ScreenshotExportCoordinator::shared().submit(
        this, ScreenshotExportCoordinator::Priority::Foreground,
        [request = std::move(edit), prepared](const auto& cancel) mutable {
            *prepared = ImageEditingDocument::prepareEdit(
                std::move(request), [&cancel] { return cancel.isCancellationRequested(); });
            return ScreenshotExportTaskResult{};
        },
        [this, generation, prepared](const auto& result) {
            if (generation != m_generation)
                return;
            const QPointer<ImageEditController> guard(this);
            m_job = {};
            const auto applied = result.succeeded() ? m_document.applyEdit(std::move(*prepared))
                                                    : SnowCanvasImageEditResult::Failed;
            if (guard)
                complete(generation, applied,
                         result.failureStage != ScreenshotExportFailureStage::Cancelled);
        },
        workingBytes);
    if (m_job.isValid())
        return true;
    complete(generation, SnowCanvasImageEditResult::Failed, true);
    return false;
}
} // namespace snow_shot::presentation
