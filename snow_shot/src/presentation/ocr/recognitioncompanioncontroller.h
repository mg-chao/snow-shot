#ifndef SNOW_SHOT_RECOGNITIONCOMPANIONCONTROLLER_H
#define SNOW_SHOT_RECOGNITIONCOMPANIONCONTROLLER_H

#include "snow_shot/app/edition.h"
#include "snow_shot/presentation/screenshotoriginalimagepreviewwindow.h"
#include <QEvent>
#include <functional>
#include <optional>

class ScreenshotRecognitionWindow;
class LatexPreviewPresenter;

// Owned by one recognition view. The view can be a capture window or an
// embedded child of a pin, independently of the companion's transient owner.
class RecognitionCompanionController final : public QObject {
  public:
    explicit RecognitionCompanionController(ScreenshotRecognitionWindow& owner);
    ~RecognitionCompanionController() override;
    void refresh();
    void dismiss();
    using Provider = std::function<std::optional<ScreenshotOriginalImagePreviewState>()>;
    void setEnabled(bool enabled, bool preferLeft);
    [[nodiscard]] bool enabled() const {
        return m_enabled;
    }
    void setSource(QImage image, const QRectF& canvasRect);
    void setProvider(Provider provider, QWidget* host);
    void setTransientOwner(QWidget* owner) {
        m_transientOwner = owner;
    }
    void setAboveSibling(std::function<QWidget*()> provider);
    void setSuppressed(bool suppressed);
    void setStaysOnTop(bool staysOnTop);
    bool watches(QObject* object) const;
    bool isPreview(QObject* object) const;
    void handleHostEvent(QEvent::Type type);
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    void cancelFormula();
    void resetFormula(bool keepImage = false);
    void scheduleFormula();
#endif

  private:
    Provider m_provider;
    std::function<QWidget*()> m_aboveSibling;
    QPointer<QWidget> m_transientOwner;
    QImage m_source;
    QRectF m_canvasRect;
    bool m_enabled = false;
    bool m_preferLeft = false;
    bool m_suppressed = false;
    bool m_staysOnTop = true;

    [[nodiscard]] bool reconcileVisibility();
    void present();
    void observeHost();
    ScreenshotRecognitionWindow& m_owner;
    QPointer<ScreenshotOriginalImagePreviewWindow> m_preview;
    QPointer<QWidget> m_host;
    QPointer<QWindow> m_handle;
    QMetaObject::Connection m_screenChanged;
    bool m_pending = false;
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    std::unique_ptr<LatexPreviewPresenter> m_formula;
#endif
};

#endif
