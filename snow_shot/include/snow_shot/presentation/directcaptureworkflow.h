#ifndef SNOW_SHOT_PRESENTATION_DIRECTCAPTUREWORKFLOW_H
#define SNOW_SHOT_PRESENTATION_DIRECTCAPTUREWORKFLOW_H

#include "snow_shot/capturefailure.h"
#include "snow_shot/presentation/directcapturebudget.h"
#include "snow_shot/presentation/screenshotcursorpatch.h"
#include "snow_shot/presentation/screenshotresultcompositor.h"
#include "snow_shot/presentation/screenshotselectionparams.h"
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
#include <QUuid>
#include <QVector>

#include <deque>
#include <functional>
#include <memory>

struct SnowCaptureCursorSnapshotImpl;

namespace snow_shot::presentation {
enum class CursorHandling { Skip, Composite, Retain };
enum class DirectCaptureTarget { FocusedWindow, CurrentMonitor, PreviousSelection };

struct DirectCaptureFrame;

struct DirectCaptureDisplay {
    QImage image;
    QRect physicalBounds;
    QString stableId;
    QString name;
    QRect logicalBounds{};
    quint32 nativeDisplayId = 0;
    ScreenshotCursorPatch cursor{};
    qreal backingScale = 1.0;

    [[nodiscard]] bool usesPoints() const {
        return !logicalBounds.isEmpty();
    }

    [[nodiscard]] QRect desktopBounds() const {
        return usesPoints() ? logicalBounds : physicalBounds;
    }
};

struct DirectCaptureRequest {
    DirectCaptureTarget target = DirectCaptureTarget::CurrentMonitor;
    // Frozen at invocation in native desktop coordinates. An absent previous selection
    // uses the focused window while retaining the repeat action's settings.
    std::optional<ScreenshotSelectionParams> previousSelection;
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

    [[nodiscard]] bool capturesFocusedWindow() const {
        return target == DirectCaptureTarget::FocusedWindow ||
               (target == DirectCaptureTarget::PreviousSelection && !previousSelection);
    }

    [[nodiscard]] bool fullHistory() const {
        return historyMode == storage::CaptureHistoryMode::Full;
    }

    // A rendered background can sample pixels beyond the selection on another monitor.
    [[nodiscard]] bool canCaptureSelectionOnOneMonitor() const {
        return previousSelection && !fullHistory() &&
               !previousSelection->resultStyle().shouldRenderBackground();
    }

    // Selection rendering samples the cursor along with the source pixels. Editable
    // history also needs clean displays regardless of the initial cursor preference.
    [[nodiscard]] CursorHandling targetCursor() const {
        if (output == DirectCaptureOutput::EditableDocument ||
            (previousSelection && cursorVisible) || (fullHistory() && !capturesFocusedWindow()))
            return CursorHandling::Retain;
        if (!cursorVisible)
            return CursorHandling::Skip;
        // Stream exports from clean, possibly read-only native frames. Only a
        // caller that needs a flat image benefits from writing the native frame.
        return output == DirectCaptureOutput::Image ? CursorHandling::Composite
                                                    : CursorHandling::Retain;
    }

    [[nodiscard]] storage::ScreenshotType screenshotType() const {
        if (target == DirectCaptureTarget::PreviousSelection)
            return storage::ScreenshotType::RepeatLastCapture;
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

    // The source can differ from the raster after compaction or effects.
    QRect selectionBounds{};

    [[nodiscard]] QRect desktopBounds() const {
        QRect bounds;
        for (const auto& display : displays)
            bounds = bounds.united(display.desktopBounds());
        return bounds;
    }

    [[nodiscard]] QRect sourceBounds() const {
        if (!selectionBounds.isEmpty())
            return selectionBounds;
        return logicalBounds.isEmpty() ? physicalBounds : logicalBounds;
    }

    [[nodiscard]] bool isValid() const {
        return !failure.failed() && !image.isNull() && physicalBounds.size() == image.size();
    }
};

[[nodiscard]] inline qreal
directCaptureImageScale(QStringView mode, const DirectCaptureFrame& frame,
                        const QVector<ScreenshotHiDpiDisplay>& displays) {
    const QRect bounds = frame.sourceBounds();
    return screenshotHiDpiImageScale(mode, QRectF(bounds), displays);
}

// Give the confirmed copy a stable identity before asynchronous encoding starts.
struct DirectCaptureHistory {
    DirectCaptureRequest request;
    DirectCaptureFrame frame;
    QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
};

struct DirectCapturePorts {
    using Completion = std::function<void(QString)>;
    std::function<bool(const DirectCaptureRequest&, std::function<void(DirectCaptureFrame)>)>
        acquire;
    using CopyCompletion = std::function<void(bool published, QString error)>;
    std::function<bool(const DirectCaptureRequest&, const DirectCaptureFrame&, CopyCompletion)>
        copy;
    std::function<bool(std::shared_ptr<const DirectCaptureHistory>, Completion)> history;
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
    [[nodiscard]] const DirectCaptureHistory* pendingHistory() const;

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
    std::shared_ptr<const DirectCaptureHistory> m_pendingHistory;
    Phase m_phase = Phase::Idle;
    quint64 m_generation = 0;
};
} // namespace snow_shot::presentation

#endif
