// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotactionresult.h"
#include "snow_shot/presentation/screenshotclipboardpin.h"
#include "snow_shot/presentation/screenshotencodedexport.h"
#include "snow_shot/presentation/screenshotimagecopyoptions.h"
#include "snow_shot/presentation/screenshotpinsourcetracker.h"

namespace snow_shot::presentation {

// GUI thread only. The producer owns the operation. Abandoning its callbacks also abandons
// the attached pin. The tracker never keeps an export or a controller alive.
class ScreenshotCopyTracker final {
  public:
    using PublicationId = ScreenshotClipboardService::PublicationId;
    using Pin = std::shared_ptr<ScreenshotClipboardPin>;

    struct Result {
        ScreenshotActionResult action;
        ScreenshotEncodedExport file{};
        std::optional<quint64> publishedRevision = std::nullopt;
    };
    using Completion = std::function<void(Result)>;

    class Operation final : public QObject {
      public:
        explicit Operation(PublicationId publication) : id(publication) {}
        const PublicationId id;
        [[nodiscard]] bool pinRequested() const {
            return m_pin && m_pin->pending();
        }
        void requestPin(Pin pin);
        // A rejected request returns false without calling completion. The producer keeps
        // this operation and its commit scope alive until completion or cancellation.
        [[nodiscard]] bool publish(QObject* owner, ScreenshotClipboardCommitScope& scope,
                                   std::shared_ptr<ScreenshotExportArtifact> image,
                                   const ScreenshotImageCopyOptions& options,
                                   const QDateTime& requestedAt, Completion completion);

      private:
        friend class ScreenshotCopyTracker;
        Pin m_pin;
    };
    using Handle = std::shared_ptr<Operation>;

    explicit ScreenshotCopyTracker(QClipboard* clipboard)
        : m_clipboard(clipboard), m_sources(clipboard) {}

    [[nodiscard]] Handle begin();
    [[nodiscard]] Handle track(PublicationId id);
    [[nodiscard]] Handle pending() const;
    [[nodiscard]] Pin finish(const Handle& copy, std::optional<quint64> publishedRevision);
    [[nodiscard]] storage::PinnedSourceIdentity clipboardIdentity() const {
        return m_sources.clipboardIdentity();
    }

  private:
    QPointer<QClipboard> m_clipboard;
    ScreenshotPinSourceTracker m_sources;
    std::weak_ptr<Operation> m_current;
};

} // namespace snow_shot::presentation
