#pragma once

#include <QVector>
#include <algorithm>
#include <cstdint>
#include <utility>

namespace snow_shot::presentation {

// GUI-thread state for asynchronous replacement of the recording capture filter.
// Every replacement must include all currently live excluded windows. Therefore
// an already acknowledged identity stays safe while an expanded filter is pending,
// even if that update fails or only some capture streams apply it.
class RecordingPopupExclusions final {
  public:
    enum class Completion { Pending, Applied, Failed };

    template <typename Request>
    bool canShow(std::uint32_t windowId, QVector<std::uint32_t> windows, Request&& request,
                 bool visible = false) {
        std::sort(windows.begin(), windows.end());
        windows.erase(std::unique(windows.begin(), windows.end()), windows.end());
        if (!windowId || !windows.contains(windowId))
            return true;

        // Only an in-flight or fully applied snapshot can satisfy this request.
        if (windows != m_submitted && !m_failed.contains(windows)) {
            if (const std::uint64_t generation = request(windows)) {
                // An accepted removal can take effect before the next update.
                m_acknowledged.removeIf([&windows](auto id) { return !windows.contains(id); });
                m_generation = generation;
                m_submitted = std::move(windows);
            } else {
                // A rejection leaves the previously accepted generation in flight.
                m_failed.push_back(std::move(windows));
            }
        }

        // Delay only a new identity covered by an outstanding request. A child
        // retry must leave its visible parent open, including after a failure.
        // The popup controller hides replaced native surfaces before rechecking.
        return visible || m_acknowledged.contains(windowId) || !pending() ||
               !m_submitted.contains(windowId);
    }

    Completion complete(std::uint64_t requested, std::uint64_t applied, unsigned status) {
        if (!m_generation || requested != m_generation || status == 1)
            return Completion::Pending;
        if (status != 0 || applied != requested)
            return failPending();
        m_generation = 0;
        m_acknowledged = m_submitted;
        return Completion::Applied;
    }

    Completion failPending() {
        if (!m_generation)
            return Completion::Pending;
        m_generation = 0;
        // A failed removal may have changed only some streams. The surviving
        // IDs are safe, but the full filter must be reconciled on the next open.
        m_failed.push_back(std::exchange(m_submitted, {}));
        return Completion::Failed;
    }

    void retry() {
        m_failed.clear();
    }

    bool pending() const {
        return m_generation != 0;
    }

  private:
    std::uint64_t m_generation = 0;
    QVector<std::uint32_t> m_acknowledged;
    QVector<std::uint32_t> m_submitted;
    QVector<QVector<std::uint32_t>> m_failed;
};

} // namespace snow_shot::presentation
