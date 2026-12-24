// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/presentation/screenshotcopytracker.h"
#include <QGuiApplication>

namespace snow_shot::presentation {

void ScreenshotCopyTracker::Operation::requestPin(Pin pin) {
    if (pinRequested())
        return;
    // A new clipboard owner can invalidate a slow render before its completion is delivered.
    if (!m_pin) {
        ScreenshotClipboardService::observePublication(id, this, [this] {
            if (!ScreenshotClipboardService::publicationInProgress(id))
                m_pin.reset();
        });
    }
    m_pin = std::move(pin);
}

bool ScreenshotCopyTracker::Operation::publish(QObject* owner,
                                               ScreenshotClipboardCommitScope& scope,
                                               std::shared_ptr<ScreenshotExportArtifact> image,
                                               const ScreenshotImageCopyOptions& options,
                                               const QDateTime& requestedAt,
                                               Completion completion) {
    using Outcome = ScreenshotActionResult::Outcome;
    if (!ScreenshotClipboardService::publicationCurrent(id)) {
        completion({{Outcome::Superseded}});
        return true;
    }
    const bool reusePng = options.reuseEncoding &&
                          image->clipboardMatchesFileEncoding(options.format, options.encoding);
    const auto prepared = [operation = QPointer(this), owner, &scope, format = options.format,
                           reusePng, completion = std::move(completion)](
                              ScreenshotExportClipboardResult result) {
        if (!operation)
            return;
        if (!ScreenshotClipboardService::publicationCurrent(operation->id)) {
            completion({{Outcome::Superseded}});
            return;
        }
        if (!result.succeeded()) {
            completion({{Outcome::Failed, std::move(result.error)}});
            return;
        }
        auto file = ScreenshotEncodedExport::fromClipboard(result, format, reusePng);
        const auto handle = scope.commit(
            QGuiApplication::clipboard(), owner, std::move(result.payload),
            [completion, file = std::move(file)](ScreenshotClipboardCommitResult commit) mutable {
                completion({ScreenshotActionResult::fromClipboard(commit), std::move(file),
                            commit.publishedRevision});
            },
            operation->id);
        if (!handle.isValid())
            completion({{Outcome::Failed}});
    };
    return options.includeFile
               ? image->requestClipboardFile(owner, options.format, options.filenameFormat,
                                             options.encoding, prepared, options.pdf, requestedAt)
               : image->requestClipboard(owner, prepared);
}

ScreenshotCopyTracker::Handle ScreenshotCopyTracker::begin() {
    return track(ScreenshotClipboardService::reservePublication(m_clipboard));
}

ScreenshotCopyTracker::Handle ScreenshotCopyTracker::track(PublicationId id) {
    if (!ScreenshotClipboardService::publicationCurrent(id))
        return {};
    auto copy = std::make_shared<Operation>(id);
    m_current = copy;
    return copy;
}

ScreenshotCopyTracker::Handle ScreenshotCopyTracker::pending() const {
    auto copy = m_current.lock();
    // A synchronous dataChanged handler can run after the native write but before the
    // service records the new revision. It is still the same operation in that interval.
    if (copy && (ScreenshotClipboardService::publicationCurrent(copy->id) ||
                 ScreenshotClipboardService::publicationInProgress(copy->id)))
        return copy;
    return {};
}

ScreenshotCopyTracker::Pin ScreenshotCopyTracker::finish(const Handle& copy,
                                                         std::optional<quint64> publishedRevision) {
    if (!copy || copy != m_current.lock())
        return {};
    m_current.reset();
    auto pin = std::move(copy->m_pin);
    if (!publishedRevision || !pin || pin->cancelled())
        return {};
    pin->target.sourceIdentity = m_sources.identityForRevision(*publishedRevision);
    return pin;
}

} // namespace snow_shot::presentation
