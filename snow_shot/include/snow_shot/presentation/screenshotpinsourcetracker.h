#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTPINSOURCETRACKER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTPINSOURCETRACKER_H

#include "snow_shot/storage/pinnedsourceidentity.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include <QClipboard>
#include <QPointer>
#include <QUuid>

// GUI-thread clipboard identities require no access to the clipboard payload.
class ScreenshotPinSourceTracker final {
  public:
    explicit ScreenshotPinSourceTracker(QClipboard* clipboard) : m_clipboard(clipboard) {}

    [[nodiscard]] snow_shot::storage::PinnedSourceIdentity clipboardIdentity() const {
        // The native write can finish before Qt delivers its change notification.
        return identityForRevision(ScreenshotClipboardService::clipboardRevision(m_clipboard));
    }

    [[nodiscard]] snow_shot::storage::PinnedSourceIdentity
    identityForRevision(quint64 revision) const {
        return {QStringLiteral("clipboard:%1:%2").arg(m_session).arg(revision)};
    }

  private:
    const QString m_session = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QPointer<QClipboard> m_clipboard;
};

#endif
