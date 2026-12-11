#ifndef SNOW_SHOT_RECORDINGRENDERDIALOG_H
#define SNOW_SHOT_RECORDINGRENDERDIALOG_H

#include "recordingexporttask.h"
#include "widgets/modal.h"

class QLabel;
namespace adqt::widgets {
class AdProgress;
class AdButton;
} // namespace adqt::widgets

// Shared presentation for recording renders and trimmed clip exports.
class RecordingRenderDialog final : public QObject {
  public:
    RecordingRenderDialog(RecordingExportTask& task, QScreen* screen, const QRect& anchorGeometry);
    static const char* presetExportFailedMessage();
    static const char* sourceChangedMessage();
    void refresh();
    static bool isRenderWindow(const QWidget* window);
    adqt::widgets::AdModal* modal = nullptr;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    RecordingExportTask& m_task;
    adqt::widgets::AdButton* minimizeButton = nullptr;
    QLabel* status = nullptr;
    QLabel* details = nullptr;
    adqt::widgets::AdProgress* progress = nullptr;
    adqt::widgets::AdButton* cancelButton = nullptr;
    adqt::widgets::AdButton* retryButton = nullptr;
    adqt::widgets::AdButton* keepButton = nullptr;
    adqt::widgets::AdButton* discardButton = nullptr;
};

#endif
