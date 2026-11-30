#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTUREWORKER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTUREWORKER_H

#include "snow_shot/presentation/screenshottypes.h"

#include <QObject>
#include <QPointer>

#include <cstdint>

typedef struct SnowCaptureDesktopSessionImpl SnowCaptureDesktopSession;
typedef struct SnowCaptureCancellationTokenImpl SnowCaptureCancellationToken;

class ScreenshotCaptureCoordinator;

class ScreenshotCaptureWorker final : public QObject {
  public:
    ~ScreenshotCaptureWorker() override;

    void prepare(quint64 requestId, const QPointer<ScreenshotCaptureCoordinator>& coordinator);
    void refreshLayout(quint64 requestId,
                       const QPointer<ScreenshotCaptureCoordinator>& coordinator);
    void capture(const ScreenshotCaptureRequest& request,
                 const QPointer<ScreenshotCaptureCoordinator>& coordinator,
                 SnowCaptureCancellationToken* cancellationToken);

  private:
    bool ensureSession(const QVector<std::uint32_t>& excludedWindowIds = {});
    bool sessionPrepared() const;
    bool prepareSessionIfNeeded();
    bool applyLayoutRevision(quint64 revision, bool forCapture = false);
    static void postPrepared(quint64 requestId,
                             const QPointer<ScreenshotCaptureCoordinator>& coordinator, bool ok);
    void postCaptureResult(const QPointer<ScreenshotCaptureCoordinator>& coordinator,
                           ScreenshotCaptureResult result);

    SnowCaptureDesktopSession* m_session = nullptr;
    quint64 m_layoutRevision = 0;
    std::uint8_t m_sessionBackend = 0;
    QVector<std::uint32_t> m_sessionExcludedWindowIds;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTCAPTUREWORKER_H
