#include "snow_shot/presentation/selectedtexttranslationcontroller.h"

#include "snow_selected_text.h"
#include <QCoreApplication>

namespace snow_shot::presentation {
namespace {
SelectedTextStatus captureStatus(uint32_t status) {
    switch (status) {
    case SNOW_SELECTED_TEXT_PENDING:
        return SelectedTextStatus::Pending;
    case SNOW_SELECTED_TEXT_SELECTED:
        return SelectedTextStatus::Selected;
    case SNOW_SELECTED_TEXT_NO_SELECTION:
        return SelectedTextStatus::NoSelection;
    case SNOW_SELECTED_TEXT_UNSUPPORTED:
        return SelectedTextStatus::Unsupported;
    case SNOW_SELECTED_TEXT_BUSY:
        return SelectedTextStatus::Busy;
    case SNOW_SELECTED_TEXT_TIMED_OUT:
        return SelectedTextStatus::TimedOut;
    default:
        return SelectedTextStatus::Failed;
    }
}

class NativeSelectedTextCaptureBackend final : public SelectedTextCaptureBackend {
  public:
    ~NativeSelectedTextCaptureBackend() override {
        cancel();
    }

    SelectedTextCaptureResult start() override {
        auto activity = runtime::RuntimeActivityTracker::shared().acquire();
        SnowSelectedTextRequest* request = nullptr;
        const auto status = captureStatus(snow_selected_text_start(&request));
        m_request.reset(request);
        if (status == SelectedTextStatus::Pending)
            m_activity = std::move(activity);
        return {status, {}};
    }

    SelectedTextCaptureResult poll() override {
        SnowSelectedTextBytes text{};
        const auto status = captureStatus(snow_selected_text_request_poll(m_request.get(), &text));
        if (status == SelectedTextStatus::Pending)
            return {};

        SelectedTextCaptureResult result{status, {}};
        if (status == SelectedTextStatus::Selected) {
            result.text = QString::fromUtf8(reinterpret_cast<const char*>(text.data),
                                            static_cast<qsizetype>(text.length));
        }
        m_request.reset();
        retainUntilNativeIdle();
        return result;
    }

    void cancel() override {
        m_request.reset();
        retainUntilNativeIdle();
    }

  private:
    void retainUntilNativeIdle() {
        if (!m_activity)
            return;
        if (!snow_selected_text_service_busy()) {
            m_activity = {};
            return;
        }
        // Native cancellation publishes its result before clipboard restoration and
        // provider cleanup finish. Keep the activity alive until the process-wide worker is idle.
        auto* timer = new QTimer(QCoreApplication::instance());
        timer->setInterval(20);
        QObject::connect(timer, &QTimer::timeout, timer, [activity = std::move(m_activity), timer] {
            static_cast<void>(activity);
            if (!snow_selected_text_service_busy()) {
                timer->stop();
                timer->deleteLater();
            }
        });
        timer->start();
    }

    runtime::RuntimeActivityLease m_activity;
    std::unique_ptr<SnowSelectedTextRequest, decltype(&snow_selected_text_request_destroy)>
        m_request{nullptr, snow_selected_text_request_destroy};
};
} // namespace

SelectedTextTranslationController::SelectedTextTranslationController(QObject* parent)
    : SelectedTextTranslationController(std::make_unique<NativeSelectedTextCaptureBackend>(),
                                        parent) {}

SelectedTextTranslationController::SelectedTextTranslationController(
    std::unique_ptr<SelectedTextCaptureBackend> backend, QObject* parent)
    : QObject(parent), m_backend(std::move(backend)) {
    m_pollTimer.setInterval(20);
    connect(&m_pollTimer, &QTimer::timeout, this, [this]() { acceptResult(m_backend->poll()); });
}

SelectedTextTranslationController::~SelectedTextTranslationController() {
    shutdown();
}

void SelectedTextTranslationController::capture() {
    if (m_shutdown || m_pending) {
        return;
    }
    m_pending = true;
    m_activity = runtime::RuntimeActivityTracker::shared().acquire();
    m_pollTimer.start();
    const auto result = m_backend->start();
    emit captureStarted();
    acceptResult(result);
}

void SelectedTextTranslationController::shutdown() {
    if (m_shutdown) {
        return;
    }
    m_shutdown = true;
    cancel();
}

void SelectedTextTranslationController::cancel() {
    m_pending = false;
    m_pollTimer.stop();
    m_backend->cancel();
    m_activity = {};
}

void SelectedTextTranslationController::acceptResult(const SelectedTextCaptureResult& result) {
    if (m_shutdown || !m_pending || result.status == SelectedTextStatus::Pending) {
        return;
    }
    m_pollTimer.stop();
    m_pending = false;
    const auto activity = std::move(m_activity);
    // Every completed capture hands off, including empty outcomes.
    emit textReady(result.text);
}
} // namespace snow_shot::presentation
