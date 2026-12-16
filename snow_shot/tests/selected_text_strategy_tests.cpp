#include "snow_shot/presentation/selectedtexttranslationcontroller.h"
#include "snow_selected_text.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEvent>
#include <QThread>

#include <cstdlib>
#include <iostream>

using snow_shot::presentation::SelectedTextTranslationController;

namespace {
int submissions = 0;
int completions = 0;
int destroyedRequests = 0;
int polls = 0;
bool acceptSubmission = false;
bool nativeWorkerBusy = false;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
} // namespace

// Substitute the C boundary so the production native backend can be exercised without
// accessing another application, injecting input, or modifying the clipboard.
struct SnowSelectedTextRequest {
    uint8_t bytes[4] = {'a', 0, 0xc3, 0xa9};
};

extern "C" {
uint8_t snow_selected_text_service_busy() {
    return nativeWorkerBusy ? 1 : 0;
}

uint32_t snow_selected_text_start(SnowSelectedTextRequest** output) {
    ++submissions;
    if (acceptSubmission) {
        nativeWorkerBusy = true;
        *output = new SnowSelectedTextRequest;
        return SNOW_SELECTED_TEXT_PENDING;
    }
    *output = nullptr;
    return SNOW_SELECTED_TEXT_FAILED;
}

uint32_t snow_selected_text_request_poll(SnowSelectedTextRequest* request,
                                         SnowSelectedTextBytes* text) {
    require(request != nullptr, "failed submission must not be polled");
    if (++polls == 1)
        return SNOW_SELECTED_TEXT_PENDING;
    *text = {request->bytes, sizeof(request->bytes)};
    nativeWorkerBusy = false;
    return SNOW_SELECTED_TEXT_SELECTED;
}

void snow_selected_text_request_destroy(SnowSelectedTextRequest* request) {
    ++destroyedRequests;
    delete request;
}
} // extern "C"

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    SelectedTextTranslationController controller;
    QObject::connect(&controller, &SelectedTextTranslationController::textReady, &controller,
                     [&](const QString& text) {
                         require(text.isEmpty(), "failed capture must not deliver a payload");
                         ++completions;
                     });
    controller.capture();
    require(submissions == 1 && completions == 1,
            "failed capture must complete without submitting another strategy");
    controller.capture();
    require(submissions == 2 && completions == 2, "an explicit retry must submit exactly once");
    const auto idleCount =
        snow_shot::runtime::RuntimeActivityTracker::shared().snapshot().activeCount;
    acceptSubmission = true;
    {
        SelectedTextTranslationController selected;
        QString received;
        QObject::connect(&selected, &SelectedTextTranslationController::textReady, &selected,
                         [&](const QString& text) { received = text; });
        selected.capture();
        QElapsedTimer deadline;
        deadline.start();
        while (selected.pending() && deadline.elapsed() < 2000) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        require(polls == 2 && destroyedRequests == 1 &&
                    received == QString::fromUtf8("a\0\xc3\xa9", 4),
                "one terminal poll must copy the complete UTF-8 view before releasing its request");
        require(snow_shot::runtime::RuntimeActivityTracker::shared().snapshot().activeCount ==
                    idleCount,
                "completed capture must release its activity");
    }
    {
        SelectedTextTranslationController pending;
        pending.capture();
        pending.shutdown();
    }
    const auto activeCount = [] {
        return snow_shot::runtime::RuntimeActivityTracker::shared().snapshot().activeCount;
    };
    require(destroyedRequests == 2 && activeCount() > idleCount,
            "cancellation must drop the request but retain activity during native cleanup");
    nativeWorkerBusy = false;
    QElapsedTimer deadline;
    deadline.start();
    while (activeCount() > idleCount && deadline.elapsed() < 2000) {
        QCoreApplication::processEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(1);
    }
    require(activeCount() == idleCount,
            "native worker retirement must release its retained activity");
    return 0;
}
