// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/app/screencliplaunch.h"

#include <QStringList>

#include <functional>
#include <variant>

namespace snow_shot::app {

// GUI-thread owner of accepted launch intent while storage or the updater holds admission.
// Inspection does not reserve capacity: the transport owns receipts, and the updater owns
// durable transfer/acknowledgement. Accepted paths preserve invocation order, including repeats.
class ShellLaunchCoordinator final {
  public:
    enum class Activation { Normal, Foreground, Autostart };
    enum class Invalid { Files, ScreenClip };
    struct Files {
        // Validated flag/operand pairs in original order, including Explorer batch tokens.
        QStringList arguments;
        bool foreground = false;

        void append(const Files& files);
    };
    using Request = std::variant<Activation, Files, CaptureLaunch, Invalid>;

    using UpdateAdmission = std::function<bool(const QStringList&)>;

    [[nodiscard]] static Request parse(const QStringList& arguments);
    // Capture and invalid requests cannot be transferred to a replacement process.
    [[nodiscard]] bool acceptsUpdate(const Request& request,
                                     const UpdateAdmission& admission) const;
    void retainUpdate(const Request& request);
    [[nodiscard]] QStringList updateArguments() const;
    void retainStorage(const Files& files);
    // Taking transfers ownership before replay, so reentrant input belongs to the next batch.
    [[nodiscard]] Files takeUpdate();
    [[nodiscard]] Files takeStorage();

  private:
    static bool appendUpdate(Files& pending, const Request& request);
    Files m_update;
    Files m_storage;
};

} // namespace snow_shot::app
