#include "snow_shot/presentation/directcaptureworkflow.h"
#include "snow_shot/platform/screenshotwindownames.h"

#include <QCoreApplication>
#include <QPointer>
#include <QTimer>

#include <utility>

namespace snow_shot::presentation {
namespace {
QString queueError() {
    return QCoreApplication::translate("DirectCaptureController",
                                       "The capture operation could not be queued");
}

storage::ScreenshotExportContext windowNamesForExport(const DirectCaptureRequest& request) {
    const auto fields =
        storage::screenshotWindowNameFields(request.exportDirectory, request.copy.filenameFormat);
    if (!fields.any())
        return {};
    if (request.capturesFocusedWindow() && request.window != 0)
        return platform::screenshotWindowNamesForWindow(request.window, fields);
    if (request.previousSelection)
        return platform::screenshotWindowNamesAtPoint(
            QRectF(request.previousSelection->selection).center(), {}, fields);
    if (request.target == DirectCaptureTarget::CurrentMonitor && !request.monitorName.isEmpty())
        return platform::screenshotWindowNamesAtPoint(request.monitorCursor, {}, fields);
    return {};
}
} // namespace

DirectCaptureWorkflow::DirectCaptureWorkflow(DirectCapturePorts ports, QObject* parent)
    : QObject(parent), m_ports(std::move(ports)) {}

void DirectCaptureWorkflow::enqueue(DirectCaptureRequest request) {
    if (m_phase == Phase::Stopped)
        return;
    m_queue.push_back(std::move(request));
    const QPointer<DirectCaptureWorkflow> self(this);
    if (m_queue.back().shutterSoundNotification && m_ports.captureRequested)
        m_ports.captureRequested();
    if (self && self->m_phase == Phase::Idle)
        self->startNext();
}

qsizetype DirectCaptureWorkflow::pendingCount() const {
    return static_cast<qsizetype>(m_queue.size());
}

const DirectCaptureHistory* DirectCaptureWorkflow::pendingHistory() const {
    return m_pendingHistory.get();
}

void DirectCaptureWorkflow::shutdown() {
    ++m_generation;
    m_phase = Phase::Stopped;
    m_queue.clear();
    m_frame = {};
    m_pendingHistory.reset();
}

void DirectCaptureWorkflow::report(const QString& error, bool warning) {
    if (!error.isEmpty() && m_ports.report)
        m_ports.report(error, warning);
}

void DirectCaptureWorkflow::startNext() {
    if (m_phase != Phase::Idle || m_queue.empty())
        return;
    m_phase = Phase::Acquiring;
    const quint64 generation = ++m_generation;
    const QPointer<DirectCaptureWorkflow> self(this);
    auto complete = [self, generation](DirectCaptureFrame frame) {
        if (!self || self->m_generation != generation || self->m_phase != Phase::Acquiring)
            return;
        if (!frame.isValid()) {
            if (!frame.failure.silent()) {
                self->report(
                    frame.failure.detail.isEmpty()
                        ? QCoreApplication::translate("DirectCaptureController",
                                                      "The capture returned an invalid image")
                        : frame.failure.detail);
            }
            if (self)
                self->finish();
            return;
        }
        self->m_frame = std::move(frame);
        self->copy();
    };
    if (!m_ports.acquire(m_queue.front(), complete))
        complete(DirectCaptureFrame{{}, {}, {}, 0, queueError()});
}

void DirectCaptureWorkflow::copy() {
    m_phase = Phase::Copying;
    const quint64 generation = m_generation;
    const QPointer<DirectCaptureWorkflow> self(this);
    auto names = windowNamesForExport(m_queue.front());
    if (!self || m_generation != generation || m_phase != Phase::Copying)
        return;
    m_queue.front().exportContext = std::move(names);

    auto complete = [self, generation](bool published, QString error) {
        if (!self || self->m_generation != generation || self->m_phase != Phase::Copying)
            return;
        if (!error.isEmpty()) {
            self->report(error);
            if (!self || self->m_generation != generation || self->m_phase != Phase::Copying)
                return;
        }
        if (!published) {
            self->finish();
            return;
        }
        // A follow-up task may invoke Repeat synchronously or shut down the host.
        auto& request = self->m_queue.front();
        auto tasks = std::move(request.afterCopy);
        if (request.historyMode != storage::CaptureHistoryMode::Disabled) {
            self->m_pendingHistory = std::make_shared<DirectCaptureHistory>(
                std::move(request), std::move(self->m_frame));
        }
        self->m_phase = Phase::History;
        if (tasks) {
            const auto history = self->m_pendingHistory;
            tasks(history ? history->frame : self->m_frame);
        }
        if (self && self->m_generation == generation && self->m_phase == Phase::History)
            self->publishHistory();
    };
    if (!m_ports.copy(m_queue.front(), m_frame, complete))
        complete(false, queueError());
}

void DirectCaptureWorkflow::publishHistory() {
    if (!m_pendingHistory) {
        finish();
        return;
    }
    const quint64 generation = m_generation;
    const QPointer<DirectCaptureWorkflow> self(this);
    auto complete = [self, generation](QString error) {
        if (!self || self->m_generation != generation || self->m_phase != Phase::History)
            return;
        self->m_pendingHistory.reset();
        self->report(error, true);
        if (self)
            self->finish();
    };
    if (!m_ports.history(m_pendingHistory, complete))
        complete(queueError());
}

void DirectCaptureWorkflow::finish() {
    if (m_phase == Phase::Stopped || m_phase == Phase::Idle)
        return;
    m_queue.pop_front();
    m_frame = {};
    m_phase = Phase::Idle;
    const QPointer<DirectCaptureWorkflow> self(this);
    if (m_ports.finished)
        m_ports.finished();
    if (self)
        QTimer::singleShot(0, this, [this]() { startNext(); });
}
} // namespace snow_shot::presentation
