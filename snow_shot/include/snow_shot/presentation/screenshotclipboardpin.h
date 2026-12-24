// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/storage/pinnedsourceidentity.h"
#include <QPointer>
#include <functional>
#include <memory>
#include <utility>

class QScreen;
class ScreenshotExportArtifact;

struct ScreenshotPinTarget {
    snow_shot::storage::PinnedSourceIdentity sourceIdentity;
    QString reservationId;

    // Only a combined automatic pin can retry with the published clipboard raster.
    // A synchronous rejection returns false to the caller. A presenter that accepts
    // a deferred load owns the retry until it opens the window or drops the reservation.
    using Retry = std::function<void()>;
    Retry retry;
};

// A shortcut owns its reservation until a presenter accepts it. Dropping a copy, a decode,
// or the requesting controller releases the reservation without cancelling the shared export.
struct ScreenshotClipboardPin final {
    ScreenshotClipboardPin() = default;
    ScreenshotClipboardPin(const ScreenshotClipboardPin&) = delete;
    ScreenshotClipboardPin& operator=(const ScreenshotClipboardPin&) = delete;
    ~ScreenshotClipboardPin() {
        cancel();
    }

    void reserve(QString id, std::function<bool(const QString&)> active,
                 std::function<void(const QString&)> release) {
        Q_ASSERT(!m_release && !m_cancelled);
        target.reservationId = std::move(id);
        m_active = std::move(active);
        m_release = std::move(release);
    }

    // Group and batch deletion can retire a reservation before the copy completes.
    // Keep the original destination until another shortcut explicitly replaces it.
    [[nodiscard]] bool hasDestination() const {
        return !m_active || m_active(target.reservationId);
    }

    [[nodiscard]] bool pending() const {
        return !m_cancelled && hasDestination();
    }

    // A newer shortcut may cancel the fallback while the automatic pin is loading.
    // Give the presenter the reservation now and return it only if it rejects the pin.
    [[nodiscard]] static ScreenshotPinTarget
    automaticTarget(std::shared_ptr<ScreenshotClipboardPin> shortcut,
                    std::shared_ptr<ScreenshotExportArtifact> copied, QPointer<QObject> owner) {
        auto target = shortcut->target;
        auto release = std::exchange(shortcut->m_release, {});
        target.retry = [shortcut = std::move(shortcut), copied = std::move(copied), owner,
                        release = std::move(release)]() mutable {
            shortcut->m_release = std::move(release);
            if (owner && shortcut->pending() && shortcut->present)
                shortcut->present(std::move(copied));
            else
                shortcut->cancel();
        };
        return target;
    }

    // From this point the presentation coordinator owns persistence and cleanup.
    void transferReservation() {
        m_release = {};
    }

    [[nodiscard]] bool cancelled() const {
        return m_cancelled;
    }
    void cancel() {
        m_cancelled = true;
        if (auto release = std::exchange(m_release, {}); release && hasDestination())
            release(target.reservationId);
    }

    ScreenshotPinTarget target;
    QPointer<QScreen> screen;
    QString group;
    bool autoResizeWindow = false;
    bool shake = false;
    std::function<void(std::shared_ptr<ScreenshotExportArtifact>)> present;

  private:
    bool m_cancelled = false;
    std::function<bool(const QString&)> m_active;
    std::function<void(const QString&)> m_release;
};
