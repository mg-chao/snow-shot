#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONRESIZEWORKFLOW_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONRESIZEWORKFLOW_H

#include "snow_shot/presentation/screenshotselectioneditworkflowports.h"
#include "snow_shot/presentation/screenshotselectionparams.h"

#include <QCoreApplication>
#include <QPointer>

class QObject;
class ScreenshotSelectionSettingsStore;
namespace adqt::widgets {
class AdModal;
}

class ScreenshotSelectionResizeWorkflow final {
    Q_DECLARE_TR_FUNCTIONS(ScreenshotSelectionResizeWorkflow)

  public:
    using ApplySelectionCallback = ScreenshotApplySelectionCallback;

    explicit ScreenshotSelectionResizeWorkflow(ScreenshotSelectionSettingsStore& settingsStore);

    [[nodiscard]] bool open(QObject* modalParent, const ScreenshotSelectionResizeRequest& request,
                            ApplySelectionCallback applySelection);
    void cancel();

  private:
    ScreenshotSelectionSettingsStore& m_settingsStore;
    QPointer<adqt::widgets::AdModal> m_modal;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONRESIZEWORKFLOW_H
