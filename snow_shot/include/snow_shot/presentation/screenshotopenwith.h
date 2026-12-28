// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/platform/openwith.h"
#include "snow_shot/storage/preparedpngimage.h"

#include <QDateTime>

class QObject;
class ScreenshotExportArtifact;

// Freeze the filename format and timestamp before an asynchronous capture or pin snapshot.
class ScreenshotOpenWith final {
  public:
    enum class Status { Accepted, Dismissed, PreparationFailed, LaunchFailed };
    struct Result {
        Status status;
        // Preserve export diagnostics verbatim. Native failures are translated at display time.
        QString detail{};
        [[nodiscard]] bool failed() const {
            return status == Status::PreparationFailed || status == Status::LaunchFailed;
        }
        [[nodiscard]] QString errorString() const;
    };
    [[nodiscard]] static QString launchFailureMessage();

    explicit ScreenshotOpenWith(snow_shot::platform::OpenWithLauncher launcher);
    [[nodiscard]] const QString& filenameFormat() const {
        return m_filenameFormat;
    }

    // Called once when preparation ends, including on failure. Return false to
    // discard a stale request before it can open a chooser or report an error.
    using Prepared = std::function<bool(std::optional<snow_shot::storage::PreparedPngPayload>)>;
    using Completion = std::function<void(Result)>;
    [[nodiscard]] bool start(QObject* receiver, std::shared_ptr<ScreenshotExportArtifact> artifact,
                             Completion complete, Prepared prepared = {}) const;

  private:
    snow_shot::platform::OpenWithLauncher m_launch;
    QString m_filenameFormat;
    QDateTime m_requestedAt;
};
