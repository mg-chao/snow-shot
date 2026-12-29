#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QLoggingCategory>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <optional>
#include <utility>

namespace snow_shot::diagnostics::detail {

using SteadyClock = std::chrono::steady_clock;

inline bool clockDiscontinuity(const QDateTime& previous, const QDateTime& current,
                               SteadyClock::duration elapsed, SteadyClock::duration waited) {
    // Only an unexpectedly long wait suggests a suspended machine. The writer's
    // own work can take arbitrarily long without indicating a clock change.
    using namespace std::chrono;
    return waited > seconds(5) || (previous.isValid() && current.isValid() &&
                                   std::abs(previous.msecsTo(current) -
                                            duration_cast<milliseconds>(elapsed).count()) > 5000);
}

// Only free-form streams are eligible. Lifecycle, crash and operation records
// remain separate observations, even if their serialized payloads are identical.
enum class MessageStream {
    QtDebug,
    QtInfo,
    QtWarning,
    QtCritical,
    Ffmpeg,
    FfmpegConsole,
    Ocr,
    Updater,
    Count
};

inline std::optional<MessageStream> messageStream(QStringView event, QtMsgType level) {
    if (event == u"qt.message") {
        // A flood of progress output must leave room for warnings and errors.
        switch (level) {
        case QtDebugMsg:
            return MessageStream::QtDebug;
        case QtInfoMsg:
            return MessageStream::QtInfo;
        case QtWarningMsg:
            return MessageStream::QtWarning;
        case QtCriticalMsg:
            return MessageStream::QtCritical;
        case QtFatalMsg:
            return std::nullopt;
        }
    }
    if (event == u"ffmpeg.console")
        return MessageStream::FfmpegConsole;
    if (event == u"ffmpeg.error")
        return MessageStream::Ffmpeg;
    if (event == u"ocr.stderr" || event == u"ocr.stderr_oversized")
        return MessageStream::Ocr;
    if (event == u"updater.stderr" || event == u"updater.stderr_oversized")
        return MessageStream::Updater;
    return std::nullopt;
}

// Each session owns one bounded cache under the admission mutex. Keys contain
// only sanitized, stable data. No timeout or extra queue task writes summaries.
class MessageBursts final {
    struct StreamBudget {
        SteadyClock::time_point resetAt{};
        unsigned attempts = 0;
    };

    struct Window {
        QDate date;
        SteadyClock::time_point start;
        int admitted = 0;
        int attempts = 0;
    };

    struct History {
        Window window;
        SteadyClock::time_point lastSeen;
        quint64 generation = 0;
        qint64 repeats = 0;
    };

  public:
    static constexpr unsigned attemptsPerMinute = 128;
    static constexpr int attemptsPerMessage = 4;

    // Check before building a potentially expensive payload, then recheck on
    // admission since several producers can prepare records concurrently.
    bool rejectIfSaturated(MessageStream stream, SteadyClock::time_point now) {
        auto& budget = streams[static_cast<size_t>(stream)];
        if (now >= budget.resetAt)
            budget = {now + std::chrono::minutes(1), 0};
        if (budget.attempts < attemptsPerMinute)
            return false;
        ++rateLimited;
        return true;
    }

    // Repeats belong to the message across windows. A lost record can only
    // refund a slot while its own window is still current.
    struct Admission {
        std::shared_ptr<History> history;
        quint64 generation = 0;
        qint64 repeats = 0;

        void cancel() const {
            if (!history)
                return;
            if (history->generation == generation)
                --history->window.admitted;
            history->repeats += repeats;
        }
    };

    // The first two observations preserve a quick recurrence. After that, fold
    // repeats into the next admitted observation of this message.
    std::optional<Admission> observe(MessageStream stream, QJsonObject key, QDate date,
                                     SteadyClock::time_point now) {
        if (rejectIfSaturated(stream, now))
            return std::nullopt;
        // Child-process uptime changes on every stderr line.
        auto fields = key.value(QStringLiteral("fields")).toObject();
        if (fields.contains(QStringLiteral("duration_ms"))) {
            fields.remove(QStringLiteral("duration_ms"));
            key.insert(QStringLiteral("fields"), fields);
        }
        auto it = histories.find(key);
        if (it == histories.end()) {
            if (histories.size() == capacity) {
                const auto oldest = std::min_element(
                    histories.begin(), histories.end(),
                    [](const auto& a, const auto& b) { return a->lastSeen < b->lastSeen; });
                histories.erase(oldest);
            }
            it = histories.insert(key, std::make_shared<History>(Window{date, now}, now));
        }
        auto& history = *it.value();
        auto& window = history.window;
        if (window.date != date || now - window.start >= std::chrono::minutes(1)) {
            window = {date, now};
            ++history.generation;
        }
        history.lastSeen = now;
        if (window.admitted >= 2 || window.attempts >= attemptsPerMessage) {
            ++history.repeats;
            ++suppressed;
            return std::nullopt;
        }
        // Refund the observation on loss, but never the work already spent.
        // Two spare attempts allow the first two failures to recover without
        // repeatedly hammering an unavailable sink.
        ++streams[static_cast<size_t>(stream)].attempts;
        ++window.attempts;
        ++window.admitted;
        return Admission{it.value(), history.generation, std::exchange(history.repeats, 0)};
    }

    qint64 totalSuppressed() const {
        return suppressed;
    }

    qint64 totalRateLimited() const {
        return rateLimited;
    }

  private:
    std::array<StreamBudget, static_cast<size_t>(MessageStream::Count)> streams{};
    qint64 rateLimited = 0;
    static constexpr qsizetype capacity = 64;
    QHash<QJsonObject, std::shared_ptr<History>> histories;
    qint64 suppressed = 0;
};

} // namespace snow_shot::diagnostics::detail
