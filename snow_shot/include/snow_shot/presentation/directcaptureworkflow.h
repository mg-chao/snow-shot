#ifndef SNOW_SHOT_PRESENTATION_DIRECTCAPTUREWORKFLOW_H
#define SNOW_SHOT_PRESENTATION_DIRECTCAPTUREWORKFLOW_H

#include "snow_shot/capturefailure.h"
#include "snow_shot/presentation/directcapturebudget.h"
#include "snow_shot/presentation/screenshotcursorpatch.h"
#include "snow_shot/presentation/capture/screenshotcapturepolicy.h"
#include "snow_shot/presentation/screenshotpdfexport.h"
#include "snow_shot/presentation/screenshotimagefileservice.h"
#include "snow_shot/presentation/screenshothidpiimagescaling.h"
#include "snow_shot/storage/screenshotexportvariables.h"
#include "snow_shot/storage/exporttasks.h"
#include "snow_shot/storage/capturehistorymode.h"
#include <QDateTime>
#include <QImage>
#include <QObject>
#include <QPointF>
#include <QRect>
#include <QSize>
#include <QStringList>
#include <QVector>

#include <deque>
#include <functional>
#include <memory>

struct SnowCaptureCursorSnapshotImpl;

namespace snow_shot::presentation {
enum class CursorHandling { Skip, Composite, Retain };
enum class DirectCaptureTarget { FocusedWindow, CurrentMonitor };

struct DirectCaptureFrame;

struct DirectCaptureDisplay {
    QImage image;
    QRect physicalBounds;
    QString stableId;
    QString name;
    QRect logicalBounds{};
    quint32 nativeDisplayId = 0;
    ScreenshotCursorPatch cursor{};
};

struct DirectCaptureRequest {
    DirectCaptureTarget target = DirectCaptureTarget::CurrentMonitor;
    quintptr window = 0;
    QString monitorName;
    QPointF monitorCursor;
    QDateTime requestedAt;
    std::function<void(const DirectCaptureFrame&)> afterCopy;
    bool copyFile = false;
    storage::CaptureHistoryMode historyMode = storage::CaptureHistoryMode::Disabled;
    QString imageFormat;
    ScreenshotImageEncodingOptions encoding;
    ScreenshotCompressionLevel historyDisplayCompressionLevel = ScreenshotCompressionLevel::Medium;
    ScreenshotPdfOptions pdf;
    QString exportDirectory;
    QString filenameFormat;
    bool restoreOriginalScreenColors = false;
    bool shutterSoundNotification = true;
    bool cursorVisible = false;
    DirectCaptureOutput output = DirectCaptureOutput::Export;
    std::shared_ptr<SnowCaptureCursorSnapshotImpl> cursorSnapshot{};
    capture::ScreenshotApiMode apiMode = capture::ScreenshotApiMode::Auto;
    // Called on native capture threads with the fixed target's geometry before allocation.
    std::function<bool(QSize)> admitRaster;
    QString hiDpiImageScaling = QStringLiteral("disabled");
    storage::ScreenshotExportContext exportContext;

    [[nodiscard]] bool fullHistory() const {
        return historyMode == storage::CaptureHistoryMode::Full;
    }

    // A full-history monitor shares its pixels with the desktop. A focused window
    // owns a separate frame, even when the desktop also needs editable overlays.
    [[nodiscard]] CursorHandling targetCursor() const {
        if (output == DirectCaptureOutput::EditableDocument ||
            (fullHistory() && target == DirectCaptureTarget::CurrentMonitor))
            return CursorHandling::Retain;
        if (!cursorVisible)
            return CursorHandling::Skip;
        // Stream exports from clean, possibly read-only native frames. Only a
        // caller that needs a flat image benefits from writing the native frame.
        return output == DirectCaptureOutput::Image ? CursorHandling::Composite
                                                    : CursorHandling::Retain;
    }

    [[nodiscard]] storage::ScreenshotType screenshotType() const {
        return target == DirectCaptureTarget::FocusedWindow
                   ? storage::ScreenshotType::FocusedWindow
                   : storage::ScreenshotType::CurrentMonitor;
    }
};

struct DirectCaptureFrame {
    QImage image;
    QRect physicalBounds;
    QString identity;
    quint8 backend = 0;
    CaptureFailure failure;
    QVector<DirectCaptureDisplay> displays{};
    QRect logicalBounds{};
    // A nonempty cursor always accompanies clean pixels. A flat target has no overlay.
    ScreenshotCursorPatch cursor{};

    [[nodiscard]] bool isValid() const {
        return !failure.failed() && !image.isNull() && physicalBounds.size() == image.size();
    }
};

[[nodiscard]] inline qreal
directCaptureImageScale(QStringView mode, const DirectCaptureFrame& frame,
                        const QVector<ScreenshotHiDpiDisplay>& displays) {
    const QRect bounds = frame.logicalBounds.isEmpty() ? frame.physicalBounds : frame.logicalBounds;
    return screenshotHiDpiImageScale(mode, QRectF(bounds), displays);
}

struct DirectCapturePorts {
    using Completion = std::function<void(QString)>;
    std::function<bool(const DirectCaptureRequest&, std::function<void(DirectCaptureFrame)>)>
        acquire;
    using CopyCompletion = std::function<void(bool published, QString error)>;
    std::function<bool(const DirectCaptureRequest&, const DirectCaptureFrame&, CopyCompletion)>
        copy;
    std::function<bool(const DirectCaptureRequest&, const DirectCaptureFrame&, Completion)> history;
    std::function<void(const QString&, bool)> report;
    std::function<void()> captureRequested;
    std::function<void()> finished{};
};

class DirectCaptureWorkflow final : public QObject {
  public:
    explicit DirectCaptureWorkflow(DirectCapturePorts ports, QObject* parent = nullptr);
    void enqueue(DirectCaptureRequest request);
    void shutdown();
    [[nodiscard]] qsizetype pendingCount() const;

  private:
    enum class Phase { Idle, Acquiring, Copying, History, Stopped };
    void startNext();
    void copy();
    void publishHistory();
    void finish();
    void report(const QString& error, bool warning = false);

    DirectCapturePorts m_ports;
    std::deque<DirectCaptureRequest> m_queue;
    DirectCaptureFrame m_frame;
    Phase m_phase = Phase::Idle;
    quint64 m_generation = 0;
};
} // namespace snow_shot::presentation

#endif
