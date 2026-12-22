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
    const auto current = busy() ? m_target : m_document.orientation();
    m_target = current.then(ImageEditingDocument::transformAxes(operation, current));
    if (busy()) {
        m_queue.enqueue(operation);
        emit stateChanged();
        return;
    }
    submit(m_document.transformRequest(operation), Phase::Transforming);
}

void ImageEditController::editStrip(ImageEditingStrip strip, QPoint sample) {
    if (!busy() && strip.canApply(m_document.image().size()))
        submit(m_document.stripRequest(strip, sample), Phase::Exclusive);
}

bool ImageEditController::travelHistory(bool redo) {
    if (busy())
        return false;
    auto edit = m_document.historyTransition(redo);
    if (edit.requiresRaster())
        return submit(std::move(edit), Phase::Exclusive);
    return m_document.applyEdit(std::move(edit)) == SnowCanvasImageEditResult::Applied;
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

bool ImageEditController::submit(ImageEditingDocument::Edit edit, Phase phase) {
    const QPointer<ImageEditController> lifetime(this);
    const auto generation = ++m_generation;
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
            if (!guard || generation != m_generation)
                return;
            if (applied == SnowCanvasImageEditResult::Applied && !m_queue.isEmpty()) {
                // Capture the revision and pixels just published, one undo step per click.
                submit(m_document.transformRequest(m_queue.dequeue()), Phase::Transforming);
                return;
            }
            finish();
            if (guard && generation == m_generation &&
                applied != SnowCanvasImageEditResult::Applied &&
                result.failureStage != ScreenshotExportFailureStage::Cancelled)
                emit failed(applied);
        },
        workingBytes);
    if (m_job.isValid())
        return true;
    finish();
    if (lifetime && generation == m_generation)
        emit failed(SnowCanvasImageEditResult::Failed);
    return false;
}
} // namespace snow_shot::presentation
