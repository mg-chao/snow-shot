#pragma once

#include <QLoggingCategory>
#include <QString>
#include <mutex>

namespace snow_shot::test {

// Scope the process-wide handler to one fixture. Count at the producer, before
// diagnostics can coalesce messages. Some producers run on background threads.
class WarningCounter final {
  public:
    explicit WarningCounter(const QString& text) {
        std::lock_guard lock(mutex);
        Q_ASSERT(!active);
        active = this;
        needle = text;
        previous = qInstallMessageHandler(handle);
    }
    ~WarningCounter() {
        std::lock_guard lock(mutex);
        qInstallMessageHandler(previous);
        active = nullptr;
    }
    WarningCounter(const WarningCounter&) = delete;
    WarningCounter& operator=(const WarningCounter&) = delete;

    int count() const {
        std::lock_guard lock(mutex);
        return matches;
    }

  private:
    static void handle(QtMsgType type, const QMessageLogContext& context, const QString& message) {
        std::unique_lock lock(mutex);
        if (active && type == QtWarningMsg && message.contains(active->needle)) {
            ++active->matches;
            return;
        }
        const auto forward = previous;
        lock.unlock();
        if (forward)
            forward(type, context, message);
    }

    static inline std::mutex mutex;
    static inline WarningCounter* active = nullptr;
    static inline QtMessageHandler previous = nullptr;
    QString needle;
    int matches = 0;
};

} // namespace snow_shot::test
