#pragma once

#include <QImage>
#include <QObject>
#include <QPointer>
#include <QRect>

#include <functional>
#include <optional>
#include <utility>

namespace snow_shot::capture_detail {

// Owns the temporary pause and a bounded, latest-position image request queue. Callbacks run
// on the owner's GUI thread; source shutdown and extraction remain asynchronous.
class ScrollingHoverPreview final : public QObject {
  public:
    struct Context {
        std::function<void(std::function<void()>)> pause;
        std::function<bool(const QRect&, std::function<void(QImage)>)> request;
        std::function<void(const QImage&, const QRect&, std::optional<int>)> present;
        std::function<void()> clear;
        std::function<void()> resume;
    };

    explicit ScrollingHoverPreview(Context context) : m_context(std::move(context)) {}

    void setEnabled(bool enabled, bool hoverEnabled = true) {
        m_enabled = enabled;
        m_hoverEnabled = hoverEnabled;
        reconcile();
    }

    void setHoverRect(const QRect& rect, std::optional<int> draggedBoundary = std::nullopt) {
        const bool dragStateChanged = m_draggedBoundary.has_value() != draggedBoundary.has_value();
        // A drag transition gives a failed extraction another chance.
        if (dragStateChanged && m_completedImage.isNull())
            m_completed = {};
        const bool canReuseImage = rect == m_completed && !m_completedImage.isNull() &&
                                   (m_desired != rect || m_draggedBoundary != draggedBoundary);
        m_draggedBoundary = draggedBoundary;
        m_desired = rect;
        reconcile();
        if (canReuseImage)
            refreshPresentation();
    }

    void sourceChanged() {
        ++m_sourceRevision;
        m_completed = {};
        m_completedImage = {};
        dispatch();
    }

    void refreshPresentation() {
        if (m_paused && m_ready && m_desired == m_completed && !m_completedImage.isNull())
            m_context.present(m_completedImage, m_completed, m_draggedBoundary);
    }

    // Session teardown cancels even a request whose pipeline will no longer deliver a callback.
    void reset() {
        m_enabled = false;
        m_desired = {};
        m_draggedBoundary.reset();
        reconcile();
        ++m_requestSerial;
        m_pending = false;
        ++m_sourceRevision;
    }

    [[nodiscard]] std::optional<int> draggedBoundary() const {
        return m_draggedBoundary;
    }

    [[nodiscard]] bool paused() const {
        return m_paused;
    }

  private:
    void reconcile() {
        const bool wanted =
            m_enabled && (m_hoverEnabled || m_draggedBoundary) && !m_desired.isEmpty();
        if (!wanted) {
            if (!m_paused)
                return;
            ++m_epoch;
            m_paused = false;
            m_ready = false;
            m_completed = {};
            m_completedImage = {};
            m_context.clear();
            m_context.resume();
            return;
        }
        if (m_paused) {
            dispatch();
            return;
        }
        m_paused = true;
        m_ready = false;
        const quint64 epoch = ++m_epoch;
        const QPointer<ScrollingHoverPreview> receiver(this);
        m_context.pause([receiver, epoch] {
            if (!receiver || receiver->m_epoch != epoch || !receiver->m_paused)
                return;
            receiver->m_ready = true;
            receiver->dispatch();
        });
    }

    void dispatch() {
        if (!m_paused || !m_ready || m_pending || m_desired.isEmpty() || m_desired == m_completed)
            return;
        const QRect rect = m_desired;
        const quint64 epoch = m_epoch;
        const quint64 sourceRevision = m_sourceRevision;
        const quint64 serial = ++m_requestSerial;
        m_pending = true;
        const QPointer<ScrollingHoverPreview> receiver(this);
        const bool accepted =
            m_context.request(rect, [receiver, rect, epoch, sourceRevision, serial](QImage image) {
                if (!receiver || serial != receiver->m_requestSerial)
                    return;
                receiver->m_pending = false;
                if (receiver->m_paused && receiver->m_ready && epoch == receiver->m_epoch &&
                    sourceRevision == receiver->m_sourceRevision && rect == receiver->m_desired) {
                    receiver->m_completed = rect;
                    receiver->m_completedImage = std::move(image);
                    if (receiver->m_completedImage.isNull())
                        receiver->m_context.clear();
                    else
                        receiver->refreshPresentation();
                }
                receiver->dispatch();
            });
        if (!accepted && serial == m_requestSerial) {
            m_pending = false;
            m_completed = rect;
            m_completedImage = {};
            m_context.clear();
        }
    }

    Context m_context;
    QRect m_desired;
    QRect m_completed;
    QImage m_completedImage;
    std::optional<int> m_draggedBoundary;
    quint64 m_epoch = 0;
    quint64 m_sourceRevision = 0;
    quint64 m_requestSerial = 0;
    bool m_enabled = false;
    bool m_hoverEnabled = true;
    bool m_paused = false;
    bool m_ready = false;
    bool m_pending = false;
};

} // namespace snow_shot::capture_detail
