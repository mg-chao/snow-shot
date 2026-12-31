#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOCRCONTROLLER_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOCRCONTROLLER_H

#include "snow_shot/presentation/screenshotocrtextedit.h"
#include "snow_shot/presentation/screenshotrecognitioncopy.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/screenshotinteractionstate.h"
#include "snow_shot/presentation/screenshotselectiongeometry.h"
#include "snow_shot/presentation/screenshotmessageservice.h"
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "snow_shot/presentation/screenshotqrrecognitionservice.h"
#include "snow_shot/network/snowshotapiclient.h"

#include "snow_shot/presentation/screenshotrecognitionimage.h"
#include "snow_shot/presentation/screenshotrecognitionfileexport.h"
#include <optional>
#include <QObject>
#include <QJsonObject>
#include <QPointer>
#include <QImage>
#include <QRect>
#include <QVector>

#include <functional>
#include <memory>

class ScreenshotDisplaySession;
class ScreenshotGeometryMapper;
class ScreenshotOcrPresentation;
class ScreenshotRecognitionWindow;
class ScreenshotRecognitionSessionController;
class ScreenshotTableEditingSession;
class ScreenshotOverlayCoordinator;
class ScreenshotSelectionModel;
class SnowCanvasWidget;
class QWidget;
class QUrl;
class QTextDocument;
struct ScreenshotCaptureState;
struct ScreenshotTableCommandState;
struct ScreenshotRecognitionResults;
struct ScreenshotRecognitionTarget;
struct ScreenshotClipboardOriginalContent;

namespace snow_shot::presentation {
class WindowShortcutManager;
}

struct ScreenshotOcrControllerContext {
    ScreenshotCaptureState& captureState;
    const ScreenshotInteractionState& interaction;
    ScreenshotSelectionModel& selection;
    ScreenshotDisplaySession& displaySession;
    ScreenshotGeometryMapper& geometry;
    ScreenshotOverlayCoordinator& overlayCoordinator;
    ScreenshotOcrRecognitionPort& recognition;
    std::function<void(ScreenshotActiveTool)> commitTool;
    ScreenshotQrRecognitionPort* qrRecognition = nullptr;
    SnowShotApiClient* tableRecognition = nullptr;
    std::function<void()> hideColorPicker = []() {};
    std::function<void()> cancelCapture = []() {};
    std::function<ScreenshotSelectionDragMode(const QPointF&)> selectionResizeDragMode =
        [](const QPointF&) { return ScreenshotSelectionDragMode::None; };
    std::function<bool(const QPointF&)> beginSelectionResize = [](const QPointF&) { return false; };
    std::function<void(const QPointF&)> updateSelectionResize = [](const QPointF&) {};
    std::function<void(const QPointF&)> finishSelectionResize = [](const QPointF&) {};
    snow_shot::presentation::WindowShortcutManager* shortcutManager = nullptr;
    std::function<bool()> requestCancelViaShortcut{};
    std::function<bool()> copyResultAndEndCapture{};
};

class ScreenshotOcrController final : public QObject {
    Q_OBJECT

  public:
    using Mode = ScreenshotRecognitionMode;

    explicit ScreenshotOcrController(ScreenshotOcrControllerContext context,
                                     QObject* parent = nullptr);
    ~ScreenshotOcrController() override;

    void activate(ScreenshotActiveTool tool = ScreenshotActiveTool::Ocr);
    // Transfer matching work and UI-dependent output choices before releasing the capture.
    std::unique_ptr<ScreenshotRecognitionSessionController>
    takeCopySession(ScreenshotRecognitionCopy intent, bool translate,
                    ScreenshotClipboardService::PublicationId publication, QString& error);
    void setRecognitionModel(const QString& selection);
    // Retires the recognition input surface while retaining completed results in the cache.
    void deactivate();
    // Keeps the window alive as the mouse event receiver until the resize gesture finishes.
    void deactivateForSelectionResize();
    // Invalidates the capture session and cancels all recognition work.
    void invalidateSession();
    [[nodiscard]] bool active() const;
    [[nodiscard]] bool ownsTextEditorInput(const QWidget* widget) const;
    [[nodiscard]] std::optional<ScreenshotRecognitionImageSnapshot> imageSnapshot() const;
    [[nodiscard]] Mode mode() const;
    [[nodiscard]] bool tableModeActive() const;
    [[nodiscard]] bool qrModeActive() const;
    [[nodiscard]] bool latexModeActive() const;
    [[nodiscard]] bool copyRecognitionToClipboard(ScreenshotRecognitionCopy intent);
    void mergeTableSelection();
    void splitTableSelection();
    void resetTable();
    [[nodiscard]] bool openSpreadsheetFile();
    [[nodiscard]] bool openDocumentFile(std::function<void()> opened = {});
    void undoTableEdit();
    void redoTableEdit();
    void undoTextEdit();
    void redoTextEdit();

    void setShowOriginalImage(bool show);
    void beginTextEditing();
    void toggleTextEditing();
    void beginTextTranslation();
    void endTextTranslation();
    void openTranslationSettings();
    void resetTextEditing();
    void convertTextCase(snow_shot::OcrCaseConversion conversion);
    void applyTextFormatting(const QString& value);
    void applyTextPunctuation(const QString& value);
    bool applyTextRecognitionModel(const QString& value, bool translate);
    void applyTextTargetLanguage(const QString& language);
    void requestTextTranslationServices();
    void applyTextTranslationService(const QString& service);
    [[nodiscard]] bool editing() const;
    [[nodiscard]] bool translating() const;
    [[nodiscard]] bool translationRequested() const;
    [[nodiscard]] bool hasTextResult() const;
    [[nodiscard]] QString sourceTextDraft() const;
    [[nodiscard]] std::optional<ScreenshotRecognitionFileSnapshot> fileExportSnapshot();
    [[nodiscard]] ScreenshotRecognitionResults recognitionResultsSnapshot() const;
    void setTextDraft(const QString& text);
    [[nodiscard]] QJsonObject workflowState() const;
    [[nodiscard]] QJsonObject workflowResult() const;
    [[nodiscard]] bool editWorkflow(const QJsonObject& params);
    void cancelWorkflow();
    void seedImportedResults(ScreenshotRecognitionResults results,
                             const ScreenshotClipboardOriginalContent& originalContent);

  signals:
    void textEditingChanged(bool editing);
    void textResultChanged(bool available);
    void textDraftChanged(const QString& text);
    void workflowStateChanged();

  private:
    struct CanvasState {
        QPointer<SnowCanvasWidget> canvas;
        bool contentVisible = true;
        bool interactionEnabled = true;
    };
    void createSession();
    [[nodiscard]] ScreenshotRecognitionTarget selectionTarget(const QString& key,
                                                              QImage image) const;
    void handleQrLinkActivated(const QUrl& url);
    void updateOverlays() const;
    void
    applyOcrBackgroundToOverlays(const std::shared_ptr<ScreenshotOcrPresentation>& presentation,
                                 QImage filteredImage = {}, QRectF filteredImageCanvasRect = {});
    void clearOcrBackgroundFromOverlays();
    enum class Deactivation { Hide, PreserveWindow, Invalidate };
    void deactivateImpl(Deactivation mode);
    void restorePreviousToolAfterFailure();
    void showStatus(const QString& message, bool error) const;
    [[nodiscard]] bool ensureRecognitionWindow();
    [[nodiscard]] std::unique_ptr<ScreenshotRecognitionWindow> createRecognitionWindow();
    void updateRecognitionWindowGeometry();
    [[nodiscard]] QString currentCacheKey() const;

    ScreenshotOcrControllerContext m_context;
    QVector<CanvasState> m_canvasStates;
    ScreenshotActiveTool m_previousTool = ScreenshotActiveTool::Move;
    std::unique_ptr<ScreenshotMessageService> m_messages;
    std::unique_ptr<ScreenshotRecognitionSessionController> m_session;
    std::unique_ptr<ScreenshotRecognitionWindow> m_recognitionWindow;
    QString m_importedTargetKey;
    std::shared_ptr<QTextDocument> m_importedFormattedDocument;
    QString m_importedPlainText;
    QImage m_filteredImage;
    QRectF m_filteredCanvasRect;
    std::shared_ptr<ScreenshotOcrPresentation> m_backgroundPresentation;
    Mode m_mode = Mode::Text;
    bool m_active = false;
    quint64 m_activationId = 0;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOCRCONTROLLER_H
