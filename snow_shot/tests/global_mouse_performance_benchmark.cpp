#include "screenshot_selection_presentation_fixture.h"
#include "snow_shot/presentation/globalmousemanager.h"
#include "snow_shot/presentation/screenshotoverlayinputhandler.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopedValueRollback>
#include <QTextStream>
#include <QTimer>
#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <stdexcept>
#include <stop_token>
#include <thread>
#include <utility>

namespace {
using namespace snow_shot::presentation;
using namespace selection_presentation_test;
using Kind = GlobalMouseDragEvent::Kind;
constexpr auto action = settings::SettingsGlobalMouseAction::ScreenshotCopy;
constexpr int warmup = 8;
constexpr int iterations = 80;
const QPoint anchor(30, 40), endpoint(520, 360), buttonUp(525, 365);

// A paint event filter runs before rendering. Observe dispatch on both sides
// so the timestamp belongs to the geometry that actually entered the paint.
class BenchmarkApplication final : public QApplication {
  public:
    using QApplication::QApplication;

    void waitForPaint(Fixture& fixture, std::function<bool(const QRectF&)> finished) {
        QEventLoop loop;
        QTimer watchdog;
        watchdog.setSingleShot(true);
        QObject::connect(&watchdog, &QTimer::timeout, &loop, &QEventLoop::quit);
        QScopedValueRollback watch(m_fixture, &fixture);
        QScopedValueRollback restore(m_painted);
        bool complete = false;
        m_painted = [&](const QRectF& selection) {
            if (!complete && finished(selection)) {
                complete = true;
                loop.quit();
            }
        };
        watchdog.start(5000);
        loop.exec();
        if (!complete)
            throw std::runtime_error("timed out waiting for the moving selection to paint");
    }

    bool notify(QObject* receiver, QEvent* event) override {
        if (event->type() != QEvent::Paint || !m_fixture || receiver != m_fixture->overlay.canvas())
            return QApplication::notify(receiver, event);
        const auto selection = m_fixture->displayedSelection();
        const bool handled = QApplication::notify(receiver, event);
        if (handled)
            m_painted(selection);
        return handled;
    }

  private:
    Fixture* m_fixture = nullptr;
    std::function<void(const QRectF&)> m_painted;
};

class InputSource final : public GlobalMouseBackend {
  public:
    void start(Handler handler, FailureHandler) override {
        send = std::move(handler);
    }
    void stop() override {
        send = {};
    }
    void configure(const GlobalMouseConfiguration&) override {}
    void cancel(quint64) override {}
    void beginButtonDrag(settings::SettingsGlobalMouseAction) override {}
    bool shortcutKeyDown(quint32) const override {
        return false;
    }

    Handler send;
};

QJsonObject timings(QVector<qint64> samples) {
    if (samples.isEmpty())
        throw std::runtime_error("missing Global Mouse benchmark samples");
    std::sort(samples.begin(), samples.end());
    const auto count = samples.size();
    return {{"samples", count},
            {"median_us", (samples[(count - 1) / 2] + samples[count / 2]) / 2000.0},
            {"p95_us", samples[(count * 95 - 1) / 100] / 1000.0}};
}

// Continue an already visible drag. Each endpoint has a unique x coordinate.
// Join the producer before reading its timestamps, avoiding synchronization in
// the input and paint callbacks beyond the manager's own queue.
QJsonObject measureSustainedMotion(BenchmarkApplication& app, Fixture& fixture, InputSource& mouse,
                                   quint64 id) {
    using Clock = std::chrono::steady_clock;
    constexpr int updates = 1000;
    std::array<Clock::time_point, updates> submitted;
    struct Paint {
        int index;
        Clock::time_point completed;
    };
    QVector<Paint> paints;
    paints.reserve(updates);
    std::jthread producer([&](std::stop_token stop) {
        const auto start = Clock::now();
        for (int i = 0; i < updates && !stop.stop_requested(); ++i) {
            // Coarse OS sleeps can batch a dozen samples into one burst. Keep
            // this bounded one-second producer independent of the GUI timer.
            const auto deadline = start + std::chrono::milliseconds(i);
            while (Clock::now() < deadline)
                std::this_thread::yield();
            submitted[static_cast<std::size_t>(i)] = Clock::now();
            mouse.send({Kind::Update, id, action, endpoint + QPoint(i + 1, 0)});
        }
    });
    app.waitForPaint(fixture, [&](const QRectF& selection) {
        const auto completed = Clock::now();
        const int index = selection.toRect().right() - endpoint.x() - 1;
        if (index < 0 || index >= updates || (!paints.isEmpty() && index <= paints.last().index) ||
            selection != QRectF(QRect(anchor, endpoint + QPoint(index + 1, 0))))
            return false;
        paints.append({index, completed});
        return index == updates - 1;
    });
    producer.join();
    QVector<qint64> submissionInterval, age, interval;
    const auto ns = [](auto duration) {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
    };
    for (std::size_t i = 1; i < submitted.size(); ++i)
        submissionInterval.append(ns(submitted[i] - submitted[i - 1]));
    for (qsizetype i = 0; i < paints.size(); ++i) {
        age.append(ns(paints[i].completed - submitted[static_cast<std::size_t>(paints[i].index)]));
        if (i > 0)
            interval.append(ns(paints[i].completed - paints[i - 1].completed));
    }
    return {{"submitted_updates", updates},
            {"submission_span_ms", ns(submitted.back() - submitted.front()) / 1e6},
            {"submission_interval", timings(submissionInterval)},
            {"input_age_at_paint_end", timings(age)},
            {"moving_paint_interval", timings(interval)}};
}

// A bounded batch of ordinary work that is already queued when the mouse event
// arrives. Measure delivery inside the subscriber, before draining the whole batch.
void queueWork(QObject& receiver) {
    QMetaObject::invokeMethod(
        &receiver,
        [] {
            QElapsedTimer work;
            work.start();
            while (work.nsecsElapsed() < 8'000'000) {
            }
        },
        Qt::QueuedConnection);
}

QJsonObject measure(BenchmarkApplication& app) {
    Fixture fixture(QSize(1800, 975), false, false);
    fixture.displays.startup->resumeLiveInput();
    fixture.enableColorPicker(ScreenshotColorPickerDisplayMode::AlwaysShow);
    ScreenshotOverlayInputActions actions;
    actions.updateOverlayState = [&] { fixture.services->updateOverlayState(); };
    actions.requestSelectionDragPresentation = [&] {
        fixture.services->requestSelectionDragPresentation();
    };
    actions.updateColorPickerForSelectionDrag = [&](const QPointF& point) {
        fixture.services->requestSelectionDragColorPickerPresentation(point);
    };
    ScreenshotOverlayInputHandler input({fixture.captureState, fixture.interaction,
                                         fixture.selection, fixture.intelligentSelection,
                                         fixture.geometry, fixture.displays, std::move(actions)});
    input.setExternalDragActive(true);

    auto source = std::make_unique<InputSource>();
    auto* mouse = source.get();
    GlobalMouseManager manager(std::move(source));
    manager.setCaptureAvailable(true);
    manager.initialize();
    QElapsedTimer clock;
    QVector<qint64> press, commit, paint, drain, release;
    QJsonObject sustained;
    qint64 synchronousPaints = 0;
    int canceledStarts = 0;
    quint64 id = 0;
    bool record = false;
    bool cancelBeforeDelivery = false;
    fixture.onSampleExternalDrag = [&] { manager.deliverPendingDrag(id); };
    QObject::connect(&manager, &GlobalMouseManager::dragUpdatePending, &manager,
                     [&] { fixture.services->requestExternalDragFrame(fixture.overlay.screen()); });
    QObject::connect(
        &manager, &GlobalMouseManager::dragEvent, &manager, [&](const GlobalMouseDragEvent& event) {
            if (cancelBeforeDelivery) {
                if (record && event.kind == Kind::Begin)
                    ++canceledStarts;
                return;
            }
            switch (event.kind) {
            case Kind::Begin:
                if (record)
                    press.append(clock.nsecsElapsed());
                input.beginExternalSelectionDrag(event.position);
                break;
            case Kind::Update:
                fixture.services->updatePointerPresentation(&fixture.overlay, event.position);
                input.updateExternalSelectionDrag(event.position);
                break;
            case Kind::Finish:
                if (record)
                    release.append(clock.nsecsElapsed());
                input.applyExternalReleasePosition(event.position);
                break;
            case Kind::Cancel:
                break;
            }
        });

    for (int trial = -warmup; trial < iterations; ++trial) {
        record = trial >= 0;
        ++id;
        fixture.services->resetPresentation();
        fixture.interaction.returnToSelectionMode(false);
        fixture.selection.clearSelection();
        fixture.services->updateOverlayState();
        fixture.processEvents();
        queueWork(manager);
        clock.start();
        mouse->send({Kind::Begin, id, action, anchor});
        QCoreApplication::sendPostedEvents(&manager);
        fixture.processEvents();
        fixture.resetCounters();

        // Let the real frame scheduler run. A manual flush here would hide a
        // whole refresh interval when the overlay was revealed without a drag.
        const QRectF expected{QRect(anchor, endpoint)};
        fixture.onStateChanged = [&] {
            if (record && fixture.displayedSelection() == expected) {
                commit.append(clock.nsecsElapsed());
                synchronousPaints += fixture.paintObserver.canvasPaints;
            }
        };
        clock.start();
        mouse->send({Kind::Update, id, action, endpoint});
        app.waitForPaint(fixture, [&](const QRectF& selection) {
            if (selection != expected)
                return false;
            if (record)
                paint.append(clock.nsecsElapsed());
            return true;
        });
        fixture.onStateChanged = {};
        fixture.processEvents();
        if (record)
            drain.append(clock.nsecsElapsed());
        if (trial == iterations - 1)
            sustained = measureSustainedMotion(app, fixture, *mouse, id);

        queueWork(manager);
        clock.start();
        mouse->send({Kind::Update, id, action, endpoint + QPoint(1, 1)});
        mouse->send({Kind::Finish, id, action, buttonUp});
        QCoreApplication::sendPostedEvents(&manager);
        if (fixture.selection.normalizedSelection() != QRectF(QRect(anchor, buttonUp)))
            throw std::runtime_error("release lost the button-up endpoint");
        manager.cancelGesture(id);
        fixture.interaction.finishDrag();

        ++id;
        cancelBeforeDelivery = true;
        mouse->send({Kind::Begin, id, action, anchor});
        mouse->send({Kind::Finish, id, action, buttonUp});
        mouse->send({Kind::Cancel, id, action, {}});
        QCoreApplication::sendPostedEvents(&manager);
        cancelBeforeDelivery = false;
    }
    fixture.onSampleExternalDrag = {};
    for (const auto* samples : {&press, &commit, &paint, &drain, &release}) {
        if (samples->size() != iterations)
            throw std::runtime_error("incomplete Global Mouse trial");
    }
    return {{"iterations", iterations},
            {"queued_work_ms", 8},
            {"refresh_hz", fixture.overlay.screen()->refreshRate()},
            {"press_to_gui", timings(press)},
            {"release_to_gui", timings(release)},
            {"first_move_to_commit", timings(commit)},
            {"first_move_to_paint_end", timings(paint)},
            {"first_move_through_event_drain", timings(drain)},
            {"sustained_motion", sustained},
            {"canvas_paints_before_commit", synchronousPaints},
            {"canceled_gestures_started", canceledStarts}};
}
} // namespace

int main(int argc, char* argv[]) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    BenchmarkApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    selection_presentation_test::IsolatedStorage storage;
    try {
        QTextStream(stdout) << QJsonDocument(measure(app)).toJson();
        return 0;
    } catch (const std::exception& error) {
        QTextStream(stderr) << error.what() << Qt::endl;
        return 1;
    }
}
