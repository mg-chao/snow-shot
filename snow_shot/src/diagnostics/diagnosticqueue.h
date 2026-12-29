#pragma once

#include "diagnosticspolicy.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"

#include <deque>
#include <functional>

namespace snow_shot::diagnostics::detail {

enum class TaskOrigin { Application, Writer, DropSummary, Shutdown };

struct DiagnosticTask {
    DiagnosticTask() = default;
    DiagnosticTask(QByteArray bytes, QDate day, QtMsgType severity, TaskOrigin source,
                   MessageBursts::Admission token = {})
        : record(std::move(bytes)), admission(std::move(token)), date(day), level(severity),
          origin(source), activity(runtime::RuntimeActivityTracker::shared().acquire(false)) {}
    explicit DiagnosticTask(std::function<void()> work)
        : command(std::move(work)),
          activity(runtime::RuntimeActivityTracker::shared().acquire(false)) {}

    QByteArray record;
    MessageBursts::Admission admission;
    QDate date;
    QtMsgType level = QtInfoMsg;
    TaskOrigin origin = TaskOrigin::Application;
    std::function<void()> command;
    runtime::RuntimeActivityLease activity;
};

// All operations are serialized by the session mutex. Commands are ordered
// barriers and cannot be displaced by records, including under overload.
class DiagnosticQueue final {
  public:
    DiagnosticQueue(qsizetype bytes, qsizetype records) : maxBytes(bytes), maxRecords(records) {}

    quint64 admit(DiagnosticTask task);
    DiagnosticTask take();

    void post(std::function<void()> work) {
        tasks.emplace_back(std::move(work));
    }
    bool empty() const {
        return tasks.empty();
    }
    bool recordsDrained() const {
        return records == 0;
    }
    bool canPostBarrier() const {
        return tasks.size() < static_cast<std::size_t>(maxRecords) + 64;
    }
    void clear() {
        tasks.clear();
        bytes = records = infoRecords = 0;
    }

  private:
    void release(const DiagnosticTask& task);
    std::deque<DiagnosticTask> tasks;
    const qsizetype maxBytes;
    const qsizetype maxRecords;
    qsizetype bytes = 0;
    qsizetype records = 0;
    qsizetype infoRecords = 0;
};

} // namespace snow_shot::diagnostics::detail
