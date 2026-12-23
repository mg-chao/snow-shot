#ifndef SNOW_SHOT_PRESENTATION_DIRECTCAPTURECONTROLLER_H
#define SNOW_SHOT_PRESENTATION_DIRECTCAPTURECONTROLLER_H

#include "snow_shot/presentation/directcaptureworkflow.h"
#include "snow_shot/storage/capturehistorytypes.h"
#include <QObject>
#include <QImage>
#include <QJsonObject>
#include <functional>
#include <memory>

struct ScreenshotClipboardContent;
Q_MOC_INCLUDE("snow_shot/presentation/screenshotclipboardcontent.h")

namespace snow_shot::presentation {
class DirectCaptureControllerTestAccess;

class DirectCaptureController final : public QObject {
    Q_OBJECT
  public:
    explicit DirectCaptureController(QObject* parent = nullptr);
    ~DirectCaptureController() override;
    void captureFocusedWindow();
    void captureCurrentMonitor();
    [[nodiscard]] std::optional<storage::CaptureHistoryRecord> pendingHistoryRecord() const;
    void repeatLastCapture(std::optional<ScreenshotSelectionParams> selection);
    void shutdown();
    void cancelMcpCapture();
    // Admission can run on native capture threads and must be thread-safe.
    // A negative byte count reports invalid or over-limit raster geometry.
    [[nodiscard]] bool
    mcpCapture(const QJsonObject& options, DirectCaptureOutput output,
               std::function<void(ScreenshotCaptureImage, QJsonObject, QString)> completion,
               std::function<bool(qint64)> admitRasterBytes = {});
    [[nodiscard]] bool blocksApplicationUpdate() const;

  signals:
    void pinRequested(const ScreenshotClipboardContent& content, const QRect& logicalBounds);
    void captureActivityChanged(const QString& source, bool active);
    void operationFailed(const QString& message, bool warning);

  private:
    friend class DirectCaptureControllerTestAccess;
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace snow_shot::presentation
#endif
