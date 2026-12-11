#pragma once

#include "snow_shot/presentation/screenrecordingfolder.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <functional>

class QWidget;

class RecordingExportTask : public QObject {
  public:
    using QObject::QObject;
    enum class Outcome { Succeeded, UsedOriginal, Kept, Discarded, Canceled, Failed };
    enum class FailurePolicy { AwaitDecision, KeepSource };

    virtual void start() = 0;
    virtual void prepareForSessionEnd() = 0;
    virtual void setFailurePolicy(FailurePolicy policy) = 0;
    virtual bool cancel() = 0;
    virtual bool retry() = 0;
    virtual bool useOriginalRecording() = 0;
    virtual bool release(bool discard) = 0;
    [[nodiscard]] virtual QJsonObject state() const = 0;
    [[nodiscard]] virtual QString sourcePath() const = 0;
    [[nodiscard]] virtual QString error() const = 0;

    QString destination;
    snow_shot::presentation::recording::RecordingPathLease destinationLease;
    std::function<void(QWidget*)> windowOpened;
    std::function<void()> changed;
    std::function<void(Outcome)> finished;
};
