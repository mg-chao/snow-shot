#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGAUTOSCROLLER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGAUTOSCROLLER_H

#include "snow_shot/presentation/screenshotscrollingtypes.h"

#include <QObject>
#include <QRect>
#include <QTimer>

#include <algorithm>
#include <functional>
#include <utility>

namespace snow_shot::capture_detail {

class ScreenshotScrollingAutoScroller final : public QObject {
  public:
    using ScrollStep = std::function<void(const QRect&, const QPoint&)>;

    explicit ScreenshotScrollingAutoScroller(ScrollStep scrollStep)
        : m_scrollStep(std::move(scrollStep)) {
        m_timer.setParent(this);
        m_timer.setInterval(kScreenshotScrollingAutoScrollIntervalDefault);
        m_timer.setTimerType(Qt::PreciseTimer);
        connect(&m_timer, &QTimer::timeout, this, [this]() {
            if (m_timer.isActive()) {
                const QPoint step = m_mode == ScreenshotScrollingRecognitionMode::Horizontal
                                        ? QPoint(120, 0)
                                        : QPoint(0, -120);
                m_scrollStep(m_selection, m_reversed ? -step : step);
            }
        });
    }

    void start(const QRect& physicalSelection, ScreenshotScrollingRecognitionMode mode) {
        stop();
        m_selection = physicalSelection;
        m_mode = mode;
    }

    void setSelection(const QRect& physicalSelection) {
        m_selection = physicalSelection;
    }

    void setMode(ScreenshotScrollingRecognitionMode mode) {
        m_mode = mode;
    }

    void setReversed(bool reversed) {
        m_reversed = reversed;
    }

    void setIntervalMs(int milliseconds) {
        const int interval = std::clamp(milliseconds, kScreenshotScrollingAutoScrollIntervalMinimum,
                                        kScreenshotScrollingAutoScrollIntervalMaximum);
        if (m_timer.interval() != interval) {
            m_timer.setInterval(interval);
        }
    }

    void setEnabled(bool enabled) {
        m_enabled = enabled && !m_selection.isEmpty();
        updateTimer();
    }

    void setPaused(bool paused) {
        m_paused = paused;
        updateTimer();
    }

    void stop() {
        m_timer.stop();
        m_selection = {};
        m_reversed = false;
        m_enabled = false;
        m_paused = false;
    }

  private:
    void updateTimer() {
        if (m_enabled && !m_paused) {
            if (!m_timer.isActive()) {
                m_timer.start();
            }
        } else {
            m_timer.stop();
        }
    }

    QTimer m_timer;
    ScrollStep m_scrollStep;
    QRect m_selection;
    ScreenshotScrollingRecognitionMode m_mode = ScreenshotScrollingRecognitionMode::Vertical;
    bool m_reversed = false;
    bool m_enabled = false;
    bool m_paused = false;
};

} // namespace snow_shot::capture_detail

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSCROLLINGAUTOSCROLLER_H
