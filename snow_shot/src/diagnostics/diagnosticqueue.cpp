#include "diagnosticqueue.h"

#include <algorithm>

namespace snow_shot::diagnostics::detail {

quint64 DiagnosticQueue::admit(DiagnosticTask task) {
    const auto full = [&] {
        return task.record.size() > maxBytes - bytes || records >= maxRecords;
    };
    quint64 dropped = 0;
    while (full() && task.level != QtInfoMsg && infoRecords != 0) {
        const auto expendable = std::find_if(tasks.begin(), tasks.end(), [](const auto& entry) {
            return !entry.record.isEmpty() && entry.level == QtInfoMsg;
        });
        release(*expendable);
        expendable->admission.cancel();
        tasks.erase(expendable);
        ++dropped;
    }
    if (full()) {
        task.admission.cancel();
        return dropped + 1;
    }
    tasks.push_back(std::move(task));
    bytes += tasks.back().record.size();
    ++records;
    if (tasks.back().level == QtInfoMsg)
        ++infoRecords;
    return dropped;
}

void DiagnosticQueue::release(const DiagnosticTask& task) {
    if (task.record.isEmpty())
        return;
    bytes -= task.record.size();
    --records;
    if (task.level == QtInfoMsg)
        --infoRecords;
}

DiagnosticTask DiagnosticQueue::take() {
    auto task = std::move(tasks.front());
    tasks.pop_front();
    release(task);
    return task;
}

} // namespace snow_shot::diagnostics::detail
