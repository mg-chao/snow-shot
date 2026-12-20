// SPDX-License-Identifier: GPL-3.0-or-later
#include "screenshotocrtranslationcoordinator_p.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include <QCoreApplication>
#include <QThreadPool>
#include <utility>

namespace snow_shot::presentation {

// Only one task may use these measurements at a time. No QTextLayout crosses threads.
struct TranslationLayoutCoordinator::Worker {
    std::shared_ptr<const TranslationSpace> space;
    std::unique_ptr<TranslationFitter> fitter;

    QVector<QRectF> place(const Request& request, const std::function<bool()>& cancelled) {
        const auto& input = request.input;
        const auto resolved = input.resolveSpace(space, cancelled);
        if (space != resolved) {
            space = resolved;
            fitter.reset();
        }
        if (!space)
            return {};
        if (!fitter)
            fitter = std::make_unique<TranslationFitter>(space);
        return fitter->fit(input.lines, request.font, request.defaultInk, input.pending, cancelled);
    }
};

TranslationLayoutCoordinator::TranslationLayoutCoordinator(
    std::shared_ptr<const TranslationSpace> space, Publish publish)
    : m_worker(std::make_shared<Worker>()), m_publish(std::move(publish)) {
    m_worker->space = std::move(space);
}

void TranslationLayoutCoordinator::submit(Request request) {
    if (m_running) {
        m_next = std::move(request);
        return;
    }
    m_running = true;
    const auto owner = weak_from_this();
    auto* application = QCoreApplication::instance();
    QThreadPool::globalInstance()->start(runtime::trackRuntimeWork(
        [owner, application, worker = m_worker, request = std::move(request)] {
            const auto cancelled = [&] { return owner.expired(); };
            auto rects = worker->place(request, cancelled);
            if (cancelled())
                return;
            QMetaObject::invokeMethod(
                application,
                [owner, rects = std::move(rects), space = worker->space]() mutable {
                    const auto self = owner.lock();
                    if (!self)
                        return;
                    self->m_running = false;
                    if (auto next = std::exchange(self->m_next, std::nullopt)) {
                        // Reuse measurements, but never publish a superseded result.
                        self->submit(std::move(*next));
                        return;
                    }
                    self->m_publish(std::move(space), std::move(rects));
                },
                Qt::QueuedConnection);
        }));
}

} // namespace snow_shot::presentation
