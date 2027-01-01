// SPDX-License-Identifier: GPL-3.0-or-later
#include "macos_global_mouse_probe.h"

#include <QApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSemaphore>
#include <mach/mach.h>
#include <algorithm>
#include <array>
#include <deque>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace snow_shot::presentation;
using mac_mouse_test::Probe;
using Kind = GlobalMouseDragEvent::Kind;
using namespace std::chrono_literals;

double microseconds(Probe::Clock::duration duration) {
    return std::chrono::duration<double, std::micro>(duration).count();
}

QJsonObject statistics(std::vector<double> samples) {
    if (samples.empty())
        throw std::runtime_error("Missing gesture samples");
    std::sort(samples.begin(), samples.end());
    const auto n = samples.size();
    return {{"samples", static_cast<qint64>(n)},
            {"median_us", (samples[(n - 1) / 2] + samples[n / 2]) / 2},
            {"p95_us", samples[(n * 95 - 1) / 100]}};
}

// Count actual returns from sleep, including run-loop overhead outside the tap callback.
struct Worker {
    mach_port_t thread = MACH_PORT_NULL;
    std::atomic_int wakes{0};
    std::atomic_bool timeToggles{false};
    // Written only by the worker. Read after stop() joins it.
    std::vector<double> enables, disables;
    ~Worker() {
        if (thread != MACH_PORT_NULL)
            mach_port_deallocate(mach_task_self(), thread);
    }
    void observe() {
        if (thread != MACH_PORT_NULL)
            return;
        thread = mach_thread_self();
        CFRunLoopObserverContext context{0, this, nullptr, nullptr, nullptr};
        auto observer = CFRunLoopObserverCreate(
            nullptr, kCFRunLoopAfterWaiting, true, 0,
            [](CFRunLoopObserverRef, CFRunLoopActivity, void* data) {
                ++static_cast<Worker*>(data)->wakes;
            },
            &context);
        CFRunLoopAddObserver(CFRunLoopGetCurrent(), observer, kCFRunLoopDefaultMode);
        CFRelease(observer);
    }
    double cpuUs() const {
        thread_basic_info_data_t info{};
        mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
        if (thread_info(thread, THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info),
                        &count) != KERN_SUCCESS)
            throw std::runtime_error("Could not read gesture thread CPU time");
        return (info.user_time.seconds + info.system_time.seconds) * 1e6 +
               info.user_time.microseconds + info.system_time.microseconds;
    }
};

QJsonObject measure(Probe& probe, Worker& worker, CGEventType type) {
    constexpr int samples = 250;
    std::array<double, samples> latency{};
    const auto send = [&](CGEventType event) {
        const int expected = probe.received + 1;
        if (!probe.post(event) || !probe.waitFor(expected) || probe.lastType != event)
            throw std::runtime_error("Tagged event did not reach the receiver unchanged");
    };
    if (type == kCGEventLeftMouseDragged)
        send(kCGEventLeftMouseDown);
    for (int i = 0; i < 10; ++i)
        send(type);
    const auto cpu = worker.cpuUs();
    const auto wakes = worker.wakes.load();
    const auto calls = probe.callbacks.load();
    for (auto& us : latency) {
        send(type);
        us = microseconds(probe.delivered - probe.sent);
        std::this_thread::sleep_until(probe.sent + 1ms);
    }
    const auto delta = worker.cpuUs() - cpu;
    const auto wakeups = worker.wakes.load() - wakes;
    const auto callbacks = probe.callbacks.load() - calls;
    if (type == kCGEventLeftMouseDragged)
        send(kCGEventLeftMouseUp);
    std::sort(latency.begin(), latency.end());
    return {{"events", samples},
            {"callbacks", callbacks},
            {"worker_wakeups", wakeups},
            {"worker_cpu_us", delta},
            {"median_us", (latency[samples / 2 - 1] + latency[samples / 2]) / 2},
            {"p95_us", latency[(samples * 95 - 1) / 100]}};
}
// Claimed presses and releases never reach the receiver. Timestamp delivery
// on the gesture worker, before signalling the posting thread or painting UI.
class GestureObserver {
  public:
    void record(const GlobalMouseDragEvent& event) {
        const auto arrival = Probe::Clock::now();
        std::lock_guard lock(mutex);
        deliveries.push_back({event.kind, event.id, arrival});
        ready.release();
    }

    double send(Probe& probe, CGEventType type, Kind expected) {
        const auto received = probe.received;
        if (!probe.post(type, expected == Kind::Finish ? 0 : kCGEventFlagMaskCommand))
            throw std::runtime_error("Cannot post a tagged gesture");
        if (expected == Kind::Update &&
            (!probe.waitFor(received + 1) || probe.lastType != kCGEventMouseMoved ||
             (probe.lastFlags & kCGEventFlagMaskCommand)))
            throw std::runtime_error("Claimed drag did not become unmodified movement");

        // Pump the receiver even on failure so an unclaimed test press cannot
        // stall session input while waiting for a missing worker callback.
        const auto deadline = Probe::Clock::now() + 2s;
        while (!ready.tryAcquire(1, 1)) {
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.001, true);
            if (Probe::Clock::now() >= deadline ||
                (expected != Kind::Update && probe.received != received))
                throw std::runtime_error("Missing native gesture callback");
        }
        std::lock_guard lock(mutex);
        const auto sample = deliveries.front();
        deliveries.pop_front();
        if (sample.kind != expected || (expected != Kind::Begin && sample.id != id))
            throw std::runtime_error("Unexpected native gesture order");
        id = sample.id;
        return microseconds(sample.arrival - probe.sent);
    }

    void acknowledge(GlobalMouseBackend& backend, CGEventMask idleMask) const {
        backend.cancel(id);
        // Outside the timed interval, wait for the UI acknowledgement to retire
        // the keyboard tap before starting the next independent gesture.
        const auto deadline = Probe::Clock::now() + 2s;
        while (Probe::activeMask() != idleMask) {
            if (Probe::Clock::now() >= deadline)
                throw std::runtime_error("Keyboard tap did not return to idle");
            CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.001, true);
        }
    }

  private:
    struct Sample {
        Kind kind;
        quint64 id;
        Probe::Clock::time_point arrival;
    };
    std::mutex mutex;
    std::deque<Sample> deliveries;
    QSemaphore ready;
    quint64 id = 0;
};

QJsonObject measureClaimed(Probe& probe, Worker& worker, GestureObserver& observer,
                           GlobalMouseBackend& backend, CGEventMask idleMask) {
    std::vector<double> begin, firstMove, finish, sustained;
    constexpr int iterations = 80;
    for (int i = -8; i < iterations; ++i) {
        if (i == 0)
            worker.timeToggles = true;
        const auto down = observer.send(probe, kCGEventLeftMouseDown, Kind::Begin);
        const auto move = observer.send(probe, kCGEventLeftMouseDragged, Kind::Update);
        const auto up = observer.send(probe, kCGEventLeftMouseUp, Kind::Finish);
        observer.acknowledge(backend, idleMask);
        if (i >= 0) {
            begin.push_back(down);
            firstMove.push_back(move);
            finish.push_back(up);
        }
    }
    worker.timeToggles = false;
    observer.send(probe, kCGEventLeftMouseDown, Kind::Begin);
    constexpr int updates = 1000;
    sustained.reserve(updates);
    const auto cpu = worker.cpuUs();
    const auto wakes = worker.wakes.load();
    const auto start = Probe::Clock::now();
    for (int i = 0; i < updates; ++i) {
        sustained.push_back(observer.send(probe, kCGEventLeftMouseDragged, Kind::Update));
        // Anchor the schedule once. Rounding every relative sleep independently
        // would accumulate scheduler jitter and lower the effective input rate.
        std::this_thread::sleep_until(start + std::chrono::milliseconds(i + 1));
    }
    const auto duration = Probe::Clock::now() - start;
    const auto cpuTime = worker.cpuUs() - cpu;
    const auto wakeups = worker.wakes.load() - wakes;
    observer.send(probe, kCGEventLeftMouseUp, Kind::Finish);
    observer.acknowledge(backend, idleMask);
    auto motion = statistics(std::move(sustained));
    motion.insert("worker_cpu_us", cpuTime);
    motion.insert("worker_wakeups", wakeups);
    motion.insert("events_per_second", updates * 1e6 / microseconds(duration));
    return {{"press_to_begin", statistics(std::move(begin))},
            {"first_drag_to_update", statistics(std::move(firstMove))},
            {"release_to_finish", statistics(std::move(finish))},
            {"sustained_drag_to_update", motion}};
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    if (!Probe::permitted()) {
        std::cerr << "Native gesture benchmark requires Input Monitoring and Accessibility\n";
        return 77;
    }
    try {
        Probe probe;
        Worker worker;
        GestureObserver gestures;
        if (!probe.install())
            throw std::runtime_error("Could not install tagged input receiver");
        auto api = probe.api();
        api.createTap = [&, create = api.createTap](auto mask, auto callback, auto context) {
            worker.observe();
            return create(mask, callback, context);
        };
        api.enableTap = [&, enable = api.enableTap](auto port, bool enabled) {
            const bool timing = worker.timeToggles.load();
            if (!timing) {
                enable(port, enabled);
                return;
            }
            const auto start = Probe::Clock::now();
            enable(port, enabled);
            const auto elapsed = microseconds(Probe::Clock::now() - start);
            (enabled ? worker.enables : worker.disables).push_back(elapsed);
        };
        QSemaphore changed;
        auto backend = detail::createMacGlobalMouseBackend(std::move(api));
        backend->setStateHandler([&](auto) { changed.release(); });
        backend->usePermissionSnapshot(true, true);
        const GlobalMouseConfiguration binding{
            {{settings::SettingsGlobalMouseAction::ScreenshotCopy, GlobalMouseModifier::Command,
              Qt::LeftButton}},
            true};
        backend->configure(binding);
        backend->start([&](const auto& event) { gestures.record(event); }, [](auto) {});
        QJsonObject result;
        // Pausing and clearing the last binding both deliver an empty binding list.
        for (const bool enabled : {true, false}) {
            if (!enabled)
                backend->configure({{}, true});
            if (!changed.tryAcquire(1, 5000) ||
                backend->permissionState().status != GlobalMousePermissionState::Status::Ready ||
                backend->permissionState().tapAvailable != enabled)
                throw std::runtime_error("Unexpected listener state");
            const auto mask = Probe::activeMask();
            if (!mask)
                throw std::runtime_error("Cannot inspect event masks");
            result.insert(enabled ? "configured" : "unbound",
                          QJsonObject{{"active_mask", QString::number(*mask, 16)},
                                      {"move", measure(probe, worker, kCGEventMouseMoved)},
                                      {"drag", measure(probe, worker, kCGEventLeftMouseDragged)},
                                      {"scroll", measure(probe, worker, kCGEventScrollWheel)}});
            if (enabled)
                result.insert("claimed", measureClaimed(probe, worker, gestures, *backend, *mask));
        }
        backend->stop();
        result.insert("enable_call", statistics(std::move(worker.enables)));
        result.insert("disable_call", statistics(std::move(worker.disables)));
        std::cout << QJsonDocument(result).toJson().constData();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
