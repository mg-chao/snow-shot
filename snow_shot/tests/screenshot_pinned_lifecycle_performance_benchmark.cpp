#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "snow_shot/presentation/pinnedwindowgroupmanager.h"
#include "snow_shot/presentation/screenshotselectionexportuiservices.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/pinnedwindowrepository.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_draw_qt/snow_canvas_runtime.h"

#include <QApplication>
#include <QAction>
#include <QCommandLineParser>
#include <QDir>
#include <QElapsedTimer>
#include <QEvent>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QScreen>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <qscopeguard.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <future>
#include <iostream>
#include <stdexcept>
#include <vector>

#if defined(Q_OS_WIN)
#include <windows.h>
#include <psapi.h>
#elif defined(Q_OS_MACOS)
#include <mach/mach.h>
#endif

namespace {
namespace storage = snow_shot::storage;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

QImage sourceImage(QSize size) {
    QImage image(size, QImage::Format_RGB32);
    require(!image.isNull(), "allocate lifecycle fixture");
    for (int y = 0; y < size.height(); ++y) {
        auto* row = reinterpret_cast<QRgb*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x)
            row[x] = qRgb((x * 7 + y) & 255, (y * 13 + x) & 255, (x * 3 + y * 5) & 255);
    }
    return image;
}

struct Sample {
    double openMs = 0;
    double closeReturnMs = 0;
    double firstHiddenMs = 0;
    double lastHiddenMs = 0;
    double destroyedMs = 0;
    double longestEventTurnMs = 0;
    qint64 residentBeforeBytes = 0;
    qint64 residentLiveBytes = 0;
    qint64 residentAfterBytes = 0;
    qint64 privateBeforeBytes = 0;
    qint64 privateLiveBytes = 0;
    qint64 privateAfterBytes = 0;
};

struct ProcessMemory {
    qint64 residentBytes = 0;
    qint64 privateBytes = 0;
};

ProcessMemory processMemory() {
#if defined(Q_OS_WIN)
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(),
                                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                static_cast<DWORD>(sizeof(counters))))
        return {static_cast<qint64>(counters.WorkingSetSize),
                static_cast<qint64>(counters.PrivateUsage)};
#elif defined(Q_OS_MACOS)
    mach_task_basic_info_data_t counters{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&counters),
                  &count) == KERN_SUCCESS)
        return {static_cast<qint64>(counters.resident_size), 0};
#endif
    return {};
}

void memoryBeforeOpen(Sample& sample) {
    const auto memory = processMemory();
    sample.residentBeforeBytes = memory.residentBytes;
    sample.privateBeforeBytes = memory.privateBytes;
}

void memoryWhileOpen(Sample& sample) {
    const auto memory = processMemory();
    sample.residentLiveBytes = memory.residentBytes;
    sample.privateLiveBytes = memory.privateBytes;
}

void memoryAfterClose(Sample& sample) {
    const auto memory = processMemory();
    sample.residentAfterBytes = memory.residentBytes;
    sample.privateAfterBytes = memory.privateBytes;
}

class HideObserver final : public QObject {
  public:
    HideObserver(QElapsedTimer& timer, Sample& sample) : m_timer(timer), m_sample(sample) {}

  protected:
    bool eventFilter(QObject*, QEvent* event) override {
        if (event->type() == QEvent::Hide) {
            m_sample.lastHiddenMs = double(m_timer.nsecsElapsed()) / 1'000'000.;
            if (m_sample.firstHiddenMs == 0)
                m_sample.firstHiddenMs = m_sample.lastHiddenMs;
        }
        return false;
    }

  private:
    QElapsedTimer& m_timer;
    Sample& m_sample;
};

storage::PinnedWindowRecord record(const QString& id, const QImage& image, QScreen& screen,
                                   bool showShadow) {
    const auto fit = ScreenshotGeometryMapper::fitImageToAvailableGeometry(
        image.size(), screen.availableGeometry(), screen.geometry(),
        ScreenshotGeometryMapper::physicalRectForScreen(screen), 16);
    require(fit.valid, "fit lifecycle fixture");
    storage::PinnedWindowRecord result;
    result.id = id;
    result.image = image;
    result.nativeGeometry = fit.nativeGeometry;
    result.initialWindowSize = fit.initialWindowSize;
    result.canvasSourceRect = QRectF(QPointF(), image.size());
    result.contentCanvasRect = result.canvasSourceRect;
    result.surfaceCanvasRect = result.canvasSourceRect;
    result.showBorder = true;
    result.showShadow = showShadow;
    return result;
}

enum class Lifecycle { Open, EditBeforeClose, ConcurrentRead, Restore, CloseAll, Destroy };

struct Scenario {
    QString name;
    Lifecycle lifecycle;
    QSize size;
    int editBatches = 0;
    int windows = 1;
};

Sample runSample(const storage::PinnedWindowRecord& source, QScreen& screen,
                 storage::PinnedWindowRepository& repository, Lifecycle lifecycle) {
    Sample sample;
    ScreenshotPinnedWindow::Config config;
    config.screen = &screen;
    config.nativeGeometry = source.nativeGeometry;
    config.initialWindowSize = source.initialWindowSize;
    config.canvasSourceRect = source.canvasSourceRect;
    config.imageSource = ScreenshotImageSource::fromImage(source.image, source.canvasSourceRect);
    config.initialCanvasSession = source.canvasSession;
    config.automaticTextRecognition = false;
    config.persistenceId = source.id;
    config.persistenceWriter = [&repository](const auto& snapshot) {
        require(repository.updateState(snapshot).success, "persist lifecycle state");
    };
    config.closePersistence = std::make_shared<ScreenshotPinnedWindow::ClosePersistence>();
    config.closePersistence->retainClosedWindows = [&repository] {
        return repository.policy().enabled;
    };
    config.closePersistence->remove = [&repository](const auto& ids) {
        return repository.removeMany(ids).success;
    };
    config.closePersistence->close = [&repository](const auto& records) {
        require(repository.closeWindowsDeferred(records).success, "persist lifecycle close state");
        storage::ApplicationStorage::instance().requestPinnedWindowRetentionCleanup();
    };
    require(repository.markRestored(source.id).success, "mark lifecycle source restored");
    memoryBeforeOpen(sample);
    QElapsedTimer open;
    open.start();
    QPointer<ScreenshotPinnedWindow> window(new ScreenshotPinnedWindow);
    require(window->present(config), "present lifecycle window");
    sample.openMs = double(open.nsecsElapsed()) / 1'000'000.;
    QApplication::processEvents();
    const QJsonObject visibility = window->automationState();
    require(visibility.value(QStringLiteral("show_border")).toBool() &&
                visibility.value(QStringLiteral("show_shadow")).toBool() == source.showShadow,
            "lifecycle pin must use the configured border and shadow visibility");
    memoryWhileOpen(sample);

    QSemaphore readStarted;
    std::atomic<bool> announced = false;
    std::future<bool> loading;
    if (lifecycle == Lifecycle::EditBeforeClose) {
        // Do not pump the event loop between this edit and Close. Autosave must
        // not warm the session cache on behalf of the measured command.
        const auto edit =
            QJsonDocument::fromJson(
                R"({"version":1,"operations":[{"type":"rectangle","bounds":[50,60,70,80]}]})")
                .object();
        QString error;
        require(!window->automationEdit(QStringLiteral("annotations"), edit, &error).isEmpty() &&
                    error.isEmpty(),
                "change the drawing after presentation");
    } else if (lifecycle == Lifecycle::ConcurrentRead) {
        loading = std::async(std::launch::async, [&] {
            return repository
                .loadRecord(QStringLiteral("73b485f8-e136-4387-b357-7e79a81a9c76"),
                            [&](qint64) {
                                if (!announced.exchange(true))
                                    readStarted.release();
                                return true;
                            })
                .has_value();
        });
        require(readStarted.tryAcquire(1, 10000), "background read started");
    }

    QElapsedTimer close;
    close.start();
    HideObserver observer(close, sample);
    window->installEventFilter(&observer);
    QObject::connect(window, &QObject::destroyed, &observer,
                     [&] { sample.destroyedMs = double(close.nsecsElapsed()) / 1'000'000.; });
    require(window->automationAction(QStringLiteral("close")), "lifecycle close input accepted");
    sample.closeReturnMs = double(close.nsecsElapsed()) / 1'000'000.;
    while (window && close.elapsed() < 30000) {
        QElapsedTimer turn;
        turn.start();
        QApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        sample.longestEventTurnMs =
            std::max(sample.longestEventTurnMs, double(turn.nsecsElapsed()) / 1'000'000.);
    }
    require(!window, "lifecycle window deletion completed");
    require(sample.firstHiddenMs > 0 && sample.destroyedMs > 0, "observe hide and destruction");
    if (loading.valid())
        require(loading.get(), "background source loaded successfully");
    memoryAfterClose(sample);
    return sample;
}

// Exercise the asynchronous disk restore and window pool. For sequential closes
// deliver both inputs in one turn so cleanup cannot hide the next input's latency.
Sample runRestoreSample(ScreenshotSelectionExportUiServices& services,
                        snow_shot::presentation::PinnedWindowGroupManager& groups,
                        const Scenario& scenario, const QStringList& ids, bool showShadow) {
    const int windowCount = scenario.windows;
    Sample sample;
    std::vector<QPointer<ScreenshotPinnedWindow>> windows;
    memoryBeforeOpen(sample);
    QElapsedTimer open;
    open.start();
    if (scenario.lifecycle == Lifecycle::CloseAll)
        require(services.restoreRecords(ids), "restore the Close All fixture");
    else
        for (int index = 0; index < windowCount; ++index)
            services.restoreLastClosedWindow();
    while (int(windows.size()) < windowCount && open.elapsed() < 30000) {
        QElapsedTimer turn;
        turn.start();
        QApplication::processEvents();
        sample.longestEventTurnMs =
            std::max(sample.longestEventTurnMs, double(turn.nsecsElapsed()) / 1'000'000.);
        for (auto* window : groups.liveWindows()) {
            if (std::find(windows.cbegin(), windows.cend(), window) == windows.cend() &&
                window->automationState().value(QStringLiteral("ready")).toBool()) {
                windows.emplace_back(window);
            }
        }
        if (int(windows.size()) < windowCount)
            QThread::msleep(1);
    }
    require(int(windows.size()) == windowCount, "last closed windows restored and ready");
    sample.openMs = double(open.nsecsElapsed()) / 1'000'000.;
    for (const auto& window : windows) {
        const QJsonObject visibility = window->automationState();
        require(visibility.value(QStringLiteral("show_border")).toBool() &&
                    visibility.value(QStringLiteral("show_shadow")).toBool() == showShadow,
                "restored lifecycle pin must retain the configured decoration visibility");
    }
    memoryWhileOpen(sample);
    QElapsedTimer close;
    std::vector<std::unique_ptr<HideObserver>> observers;
    for (const auto& window : windows) {
        observers.push_back(std::make_unique<HideObserver>(close, sample));
        window->installEventFilter(observers.back().get());
        QObject::connect(window, &QObject::destroyed, observers.back().get(),
                         [&] { sample.destroyedMs = double(close.nsecsElapsed()) / 1'000'000.; });
    }
    close.start();
    if (scenario.lifecycle == Lifecycle::CloseAll) {
        require(windows.front()->automationAction(QStringLiteral("close_all")),
                "restored windows accept Close All");
    } else {
        const auto action = scenario.lifecycle == Lifecycle::Destroy ? QStringLiteral("destroy")
                                                                     : QStringLiteral("close");
        for (auto it = windows.rbegin(); it != windows.rend(); ++it)
            require((*it)->automationAction(action), "restored window accepts close input");
    }
    sample.closeReturnMs = double(close.nsecsElapsed()) / 1'000'000.;
    for (const auto& window : windows)
        require(!window->isVisible(), "an accepted command immediately hides all target windows");
    while (
        std::any_of(windows.cbegin(), windows.cend(), [](const auto& window) { return window; }) &&
        close.elapsed() < 30000) {
        QElapsedTimer turn;
        turn.start();
        QApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        sample.longestEventTurnMs =
            std::max(sample.longestEventTurnMs, double(turn.nsecsElapsed()) / 1'000'000.);
    }
    require(
        std::all_of(windows.cbegin(), windows.cend(), [](const auto& window) { return !window; }),
        "restored windows deleted");
    memoryAfterClose(sample);
    return sample;
}

QJsonObject distribution(std::vector<double> values, QStringView unit = u"ms") {
    std::sort(values.begin(), values.end());
    const auto percentile = [&](double fraction) {
        const auto index = size_t(std::ceil(fraction * double(values.size())) - 1);
        return values[std::min(index, values.size() - 1)];
    };
    return {{QStringLiteral("p50_%1").arg(unit), percentile(.50)},
            {QStringLiteral("p95_%1").arg(unit), percentile(.95)},
            {QStringLiteral("p99_%1").arg(unit), percentile(.99)},
            {QStringLiteral("max_%1").arg(unit), values.back()}};
}

QJsonObject measureSerialization(const QByteArray& session, int count) {
    QByteArray expected;
    std::vector<double> cold;
    std::vector<double> repeated;
    for (int cycle = -3; cycle < count; ++cycle) {
        // Restoring outside the timed region gives each first read a new engine.
        SnowCanvasRuntime runtime;
        require(session.isEmpty() || runtime.restoreDocumentSession(session),
                "restore serialization fixture");
        QElapsedTimer timer;
        timer.start();
        const auto bytes = runtime.serializeDocumentSession();
        const double first = double(timer.nsecsElapsed()) / 1'000'000.;
        timer.restart();
        const auto again = runtime.serializeDocumentSession();
        const double second = double(timer.nsecsElapsed()) / 1'000'000.;
        if (expected.isEmpty())
            expected = bytes;
        require(!bytes.isEmpty() && bytes == expected && again == expected,
                "fresh and repeated serializations produce identical bytes");
        if (cycle >= 0) {
            cold.push_back(first);
            repeated.push_back(second);
        }
    }
    return {{QStringLiteral("session_bytes"), expected.size()},
            {QStringLiteral("first_snapshot"), distribution(std::move(cold))},
            {QStringLiteral("repeated_snapshot"), distribution(std::move(repeated))}};
}

QJsonObject measurePreparedShell(QScreen& screen, int count) {
    std::vector<double> construction;
    std::vector<double> nativePrewarm;
    for (int cycle = -3; cycle < count; ++cycle) {
        QElapsedTimer timer;
        timer.start();
        auto window = std::make_unique<ScreenshotPinnedWindow>();
        const double constructed = double(timer.nsecsElapsed()) / 1'000'000.;
        timer.restart();
        require(window->prewarm(&screen), "prepare native shell");
        const double prepared = double(timer.nsecsElapsed()) / 1'000'000.;
        if (cycle >= 0) {
            construction.push_back(constructed);
            nativePrewarm.push_back(prepared);
        }
        window.reset();
        QApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
    return {{QStringLiteral("construction"), distribution(std::move(construction))},
            {QStringLiteral("native_prewarm"), distribution(std::move(nativePrewarm))}};
}
} // namespace

int runPinnedLifecyclePerformanceBenchmark(QApplication& application) {
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption(
        {QStringLiteral("lifecycle"), QStringLiteral("Measure pinned open/close latency")});
    parser.addOption({QStringLiteral("show-shadow"),
                      QStringLiteral("Measure pinned lifecycle with border and shadow visible")});
    parser.addOption({QStringLiteral("samples"), QStringLiteral("Measured cycles per scenario"),
                      QStringLiteral("count"), QStringLiteral("40")});
    parser.addOption(
        {QStringLiteral("output"), QStringLiteral("JSON result path"), QStringLiteral("path")});
    parser.process(application);
    bool valid = false;
    const int count = parser.value(QStringLiteral("samples")).toInt(&valid);
    const bool showShadow = parser.isSet(QStringLiteral("show-shadow"));
    require(valid && count >= 5 && count <= 200, "samples must be between 5 and 200");
    QApplication::setQuitOnLastWindowClosed(false);
    auto* screen = QApplication::primaryScreen();
    require(screen, "lifecycle benchmark requires a screen");
    QTemporaryDir directory;
    require(directory.isValid(), "temporary lifecycle storage");
    auto& applicationStorage = storage::ApplicationStorage::instance();
    applicationStorage.shutdown();
    require(applicationStorage
                .initialize({QDir(directory.path()).filePath(QStringLiteral("bin")),
                             QDir(directory.path()).filePath(QStringLiteral("settings")), 20})
                .success,
            "initialize isolated lifecycle storage");
    const auto shutdown = qScopeGuard([&] { applicationStorage.shutdown(); });
    auto& repository = applicationStorage.pinnedWindows();
    const storage::PinToScreenSettings settings;
    require(settings.setDoubleClickAction(QStringLiteral("none")) &&
                settings.setAutomaticTextRecognition(false) &&
                settings.setConfirmBeforeClosingWindow(false) &&
                settings.setConfirmBeforeDestroyingWindow(false) &&
                settings.setShowBorderByDefault(true) &&
                settings.setShowShadowByDefault(showShadow),
            "configure reported pin settings in isolated storage");
    QJsonArray scenarios;
    QJsonObject serialization;
    const QSize normal(800, 600);
    const QSize large(2560, 1440);
    const Scenario cases[] = {
        {QStringLiteral("rapid-open-close"), Lifecycle::Open, normal},
        {QStringLiteral("edited-open-close"), Lifecycle::Open, normal, 8},
        {QStringLiteral("just-edited-close"), Lifecycle::EditBeforeClose, normal, 8},
        {QStringLiteral("large-history-just-edited-close"), Lifecycle::EditBeforeClose, normal, 64},
        {QStringLiteral("large-close-during-payload-read"), Lifecycle::ConcurrentRead, large},
        {QStringLiteral("restore-close"), Lifecycle::Restore, large},
        {QStringLiteral("restore-restore-close-close"), Lifecycle::Restore, normal, 0, 2},
        {QStringLiteral("edited-restore-close"), Lifecycle::Restore, normal, 8},
        {QStringLiteral("edited-restore-destroy"), Lifecycle::Destroy, normal, 8},
        {QStringLiteral("edited-restore-close-all"), Lifecycle::CloseAll, normal, 8, 8},
    };
    for (const auto& test : cases) {
        const bool concurrentRead = test.lifecycle == Lifecycle::ConcurrentRead;
        const bool restore = test.lifecycle == Lifecycle::Restore ||
                             test.lifecycle == Lifecycle::CloseAll ||
                             test.lifecycle == Lifecycle::Destroy;
        const auto image = sourceImage(test.size);
        auto source = record(QStringLiteral("638ab928-9c03-43ac-b63a-35dce600f014"), image, *screen,
                             showShadow);
        if (test.editBatches > 0) {
            SnowCanvasRuntime runtime;
            for (int batch = 0; batch < test.editBatches; ++batch) {
                QJsonArray operations;
                for (int index = 0; index < 64; ++index) {
                    operations.append(
                        QJsonObject{{QStringLiteral("type"), QStringLiteral("rectangle")},
                                    {QStringLiteral("bounds"),
                                     QJsonArray{(index * 13) % 750, (batch * 67) % 550, 30, 30}}});
                }
                require(
                    !runtime
                         .applyAnnotationTransaction(
                             QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                                       {QStringLiteral("operations"), operations}})
                                 .toJson(QJsonDocument::Compact))
                         .isEmpty(),
                    "create edited lifecycle fixture");
            }
            require(runtime.canUndo(), "edited lifecycle fixture has history");
            source.canvasSession = runtime.serializeDocumentSession();
            require(!source.canvasSession.isEmpty(), "serialize edited lifecycle fixture");
        }
        if (test.lifecycle == Lifecycle::Open)
            serialization[test.editBatches > 0 ? QStringLiteral("edited")
                                               : QStringLiteral("empty")] =
                measureSerialization(source.canvasSession, count);
        require(repository.clearClosed().success, "remove unrelated restore candidates");
        if (concurrentRead)
            require(repository
                        .upsert(record(QStringLiteral("73b485f8-e136-4387-b357-7e79a81a9c76"),
                                       sourceImage(QSize(4000, 3000)), *screen, showShadow))
                        .success,
                    "seed background read source");
        else
            require(
                repository.remove(QStringLiteral("73b485f8-e136-4387-b357-7e79a81a9c76")).success,
                "remove background read source");

        QStringList ids{source.id};
        for (int index = 1; index < test.windows; ++index)
            ids.append(QUuid::createUuid().toString(QUuid::WithoutBraces));
        const auto seed = [&] {
            for (const auto& id : ids) {
                auto pin = source;
                pin.id = id;
                require(repository.upsert(pin).success, "seed lifecycle source");
                if (restore)
                    require(repository.markClosedDeferred(id).success, "close restore fixture");
            }
            require(repository.flush().success, "commit lifecycle fixture");
        };
        seed();
        snow_shot::presentation::PinnedWindowGroupManager groups(&repository);
        ScreenshotSelectionExportUiServices services(nullptr, nullptr, nullptr, {}, {}, &groups);
        std::vector<Sample> samples;
        for (int cycle = -3; cycle < count; ++cycle) {
            if (test.lifecycle == Lifecycle::Destroy && cycle != -3)
                seed();
            const auto sample = restore ? runRestoreSample(services, groups, test, ids, showShadow)
                                        : runSample(source, *screen, repository, test.lifecycle);
            if (cycle >= 0)
                samples.push_back(sample);
        }
        const auto metric = [&](auto member, QStringView unit = u"ms") {
            std::vector<double> values;
            for (const auto& sample : samples)
                values.push_back(static_cast<double>(sample.*member));
            return distribution(std::move(values), unit);
        };
        const auto retained = [&](auto after, auto before) {
            std::vector<double> values;
            for (const auto& sample : samples)
                values.push_back(static_cast<double>(sample.*after - sample.*before));
            return distribution(std::move(values), u"bytes");
        };
        QJsonObject scenario{
            {QStringLiteral("name"), test.name},
            {QStringLiteral("samples"), count},
            {QStringLiteral("windows_per_cycle"), test.windows},
            {QStringLiteral("image_width"), image.width()},
            {QStringLiteral("image_height"), image.height()},
            {QStringLiteral("canvas_session_bytes"), source.canvasSession.size()},
            {QStringLiteral("show_border"), true},
            {QStringLiteral("show_shadow"), showShadow},
            {QStringLiteral("open"), metric(&Sample::openMs)},
            {QStringLiteral("close_return"), metric(&Sample::closeReturnMs)},
            {QStringLiteral("first_hidden"), metric(&Sample::firstHiddenMs)},
            {QStringLiteral("last_hidden"), metric(&Sample::lastHiddenMs)},
            {QStringLiteral("destroyed"), metric(&Sample::destroyedMs)},
            {QStringLiteral("longest_event_turn"), metric(&Sample::longestEventTurnMs)},
            {QStringLiteral("process_memory"),
             QJsonObject{
                 {QStringLiteral("resident_before"),
                  metric(&Sample::residentBeforeBytes, u"bytes")},
                 {QStringLiteral("resident_live"), metric(&Sample::residentLiveBytes, u"bytes")},
                 {QStringLiteral("resident_after"), metric(&Sample::residentAfterBytes, u"bytes")},
                 {QStringLiteral("resident_retained_delta"),
                  retained(&Sample::residentAfterBytes, &Sample::residentBeforeBytes)},
                 {QStringLiteral("private_before"), metric(&Sample::privateBeforeBytes, u"bytes")},
                 {QStringLiteral("private_live"), metric(&Sample::privateLiveBytes, u"bytes")},
                 {QStringLiteral("private_after"), metric(&Sample::privateAfterBytes, u"bytes")},
                 {QStringLiteral("private_retained_delta"),
                  retained(&Sample::privateAfterBytes, &Sample::privateBeforeBytes)}}}};
        scenarios.append(scenario);
        std::cout << QJsonDocument(scenario).toJson(QJsonDocument::Compact).constData() << '\n';
    }
    const QJsonDocument report(QJsonObject{
        {QStringLiteral("configuration"), QStringLiteral("Release")},
        {QStringLiteral("platform"), QApplication::platformName()},
        {QStringLiteral("show_border"), true},
        {QStringLiteral("show_shadow"), showShadow},
        {QStringLiteral("resident_memory_available"), processMemory().residentBytes > 0},
        {QStringLiteral("private_memory_available"), processMemory().privateBytes > 0},
        {QStringLiteral("scenarios"), scenarios},
        {QStringLiteral("serialization"), serialization},
        {QStringLiteral("prepared_shell"), measurePreparedShell(*screen, count)}});
    if (parser.isSet(QStringLiteral("output"))) {
        QFile output(parser.value(QStringLiteral("output")));
        require(output.open(QIODevice::WriteOnly), "open lifecycle report");
        require(output.write(report.toJson()) > 0, "write lifecycle report");
    }
    return 0;
}
