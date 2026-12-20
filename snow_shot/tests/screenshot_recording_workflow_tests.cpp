#include "../src/presentation/recording/screenshotrecordingworkflow.h"

#include <QCoreApplication>
#include <QStringList>

#include <cstdlib>
#include <iostream>

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void recordingHandoffStopsCaptureBeforeOpening(QSize size) {
    QObject owner;
    QStringList events;
    QRect selected(QPoint(40, 60), size);
    QRect recorded;
    snow_shot::presentation::recording::startScreenshotRecording(
        selected, QPoint(-1920, 100),
        {owner, []() { return true; },
         [&]() {
             selected = {};
             events << QStringLiteral("cancel capture");
         },
         [&](const QRect& region) {
             recorded = region;
             events << QStringLiteral("open recording");
         }});
    require(recorded.isEmpty(), "recording should open after screenshot cleanup returns");
    QCoreApplication::processEvents();
    require(recorded == QRect(QPoint(-1880, 160), size),
            "recording must retain the original physical selection after capture cleanup");
    require(events ==
                QStringList{QStringLiteral("cancel capture"), QStringLiteral("open recording")},
            "recording handoff must cancel capture before opening");
}

void rejectedRecordingPreservesCapture(const QRect& selection, bool recordingAvailable) {
    QObject owner;
    int mutations = 0;
    auto mutate = [&]() { ++mutations; };
    snow_shot::presentation::recording::startScreenshotRecording(
        selection, QPoint(),
        {owner, [&]() { return recordingAvailable; }, mutate, [&](const QRect&) { ++mutations; }});
    QCoreApplication::processEvents();
    require(mutations == 0, "rejected recording must preserve the current capture session");
}

void destroyedOwnerCancelsPendingRecording() {
    int opened = 0;
    {
        QObject owner;
        auto noOp = []() {};
        snow_shot::presentation::recording::startScreenshotRecording(
            QRect(10, 20, 320, 240), QPoint(),
            {owner, []() { return true; }, noOp, [&](const QRect&) { ++opened; }});
    }
    QCoreApplication::processEvents();
    require(opened == 0, "destroying the screenshot controller must cancel pending recording");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    recordingHandoffStopsCaptureBeforeOpening(QSize(320, 240));
    rejectedRecordingPreservesCapture(QRect(), true);
    recordingHandoffStopsCaptureBeforeOpening(QSize(1, 240));
    recordingHandoffStopsCaptureBeforeOpening(QSize(320, 1));
    recordingHandoffStopsCaptureBeforeOpening(QSize(1, 1));
    rejectedRecordingPreservesCapture(QRect(0, 0, 320, 240), false);
    destroyedOwnerCancelsPendingRecording();
    return 0;
}
