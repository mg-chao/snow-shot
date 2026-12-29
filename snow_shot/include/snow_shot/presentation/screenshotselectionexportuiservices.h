#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONEXPORTUISERVICES_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONEXPORTUISERVICES_H

#include "snow_shot/storage/pinnedwindowtypes.h"
#include "snow_shot/storage/storageresult.h"

#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/screenshotimagesource.h"
#include "snow_shot/presentation/screenshotselectionexportworkflowports.h"
#include "snow_shot/presentation/screenshotpinnedwindow.h"
#include "snow_shot/presentation/screenshotclipboardpin.h"

#include <atomic>
#include <QSet>
#include <QHash>
#include <QPointer>
#include <QStringList>
#include <functional>
#include <memory>

class QScreen;
struct ScreenshotPinnedImageFit;
class ScreenshotOcrRecognitionPort;
class ScreenshotQrRecognitionPort;
class SnowShotApiClient;
class ScreenshotPinnedWindowPool;
class ScreenshotPinnedWindow;
class ScreenshotPendingPinCoordinator;
class QTextDocument;
struct ScreenshotPinnedRecognitionProviders;

namespace snow_shot::presentation {
class LiveWindowSource;
class PinnedWindowGroupManager;
class PinnedWindowStackingCoordinator;
class PinnedWindowSelectionController;
} // namespace snow_shot::presentation

class ScreenshotSelectionExportUiServices final : public ScreenshotSelectionExportDestinationPort {
  public:
    explicit ScreenshotSelectionExportUiServices(
        ScreenshotOcrRecognitionPort* recognition = nullptr,
        ScreenshotQrRecognitionPort* qrRecognition = nullptr,
        SnowShotApiClient* tableRecognition = nullptr,
        std::function<void()> showMainWindowRequested = {},
        std::function<ScreenshotPinnedRecognitionProviders()> recognitionProvider = {},
        snow_shot::presentation::PinnedWindowGroupManager* groupManager = nullptr,
        std::function<void(const QVector<ScreenshotPinnedImageSnapshot>&)> imageStitchingRequested =
            {},
        std::function<void(const ScreenshotPinnedImageSnapshot&)> imageSplittingRequested = {},
        std::function<void(const QString&)> imageEditingRequested = {},
        // Hosts with application suspension route automatic visibility intent through their
        // admission owner. Standalone hosts retain immediate automatic restoration.
        std::function<void()> automaticRestoreRequested = {});
    ~ScreenshotSelectionExportUiServices() override;

    [[nodiscard]] bool publishClipboard(QObject* receiver, ScreenshotClipboardPayload payload,
                                        ClipboardCompletion completion) override;
    [[nodiscard]] bool publishClipboard(QObject* receiver, ScreenshotClipboardPayload payload,
                                        ClipboardCompletion completion,
                                        quint64 publicationId) override;
    void cancelClipboardPublication();
    // Prepares one hidden native shell for the next Pin to Screen presentation.
    void prewarmPinnedWindow(QScreen* screen = nullptr);
    // Stop native shell acquisition and retain pool retry/replenishment intent until resume.
    void setPresentationSuspended(bool suspended);
    [[nodiscard]] bool
    presentLiveWindow(std::shared_ptr<snow_shot::presentation::LiveWindowSource> source,
                      QScreen* screen, const QRect& nativeGeometry, const QSize& initialWindowSize,
                      PinnedCompletion completion = {});
    // Fits decoded file or drop content on the target screen, retaining its text document.
    [[nodiscard]] bool presentDecodedContentOnScreen(
        ScreenshotClipboardContent content, QScreen* screen, bool autoResizeWindow,
        snow_shot::storage::PinnedWindowCreationSource source, bool initialAnnotationMode = false,
        PinnedCompletion completion = {});
    void reservePendingImagePin(ScreenshotClipboardPin& pin);
    // The caller has already resolved any placement metadata against the current displays.
    [[nodiscard]] bool
    presentDecodedContent(ScreenshotClipboardContent content, QScreen* screen,
                          const ScreenshotPinnedImageFit& fit,
                          snow_shot::storage::PinnedWindowCreationSource source,
                          PinnedCompletion completion = {}, const ScreenshotPinTarget& target = {},
                          std::shared_ptr<ScreenshotExportArtifact> artifact = {},
                          bool initialAnnotationMode = false);
    // A null image is accepted when imageLoader is provided and
    // initialWindowSize supplies the known canvas dimensions.
    [[nodiscard]] bool
    presentPinnedImage(const QImage& image, QScreen* screen, const QRect& nativeGeometry,
                       const QSize& initialWindowSize = {},
                       std::shared_ptr<QTextDocument> formattedTextDocument = {},
                       const QString& formattedPlainText = {},
                       qreal formattedTextDevicePixelRatio = 1.0,
                       ScreenshotClipboardOriginalContent originalContent = {},
                       ScreenshotImageLoader imageLoader = {}, PinnedCompletion completion = {},
                       std::optional<snow_shot::ImageFrame> borderAppearance = {},
                       std::optional<bool> checkerboardEnabled = {},
                       snow_shot::storage::PinnedWindowCreationSource source =
                           snow_shot::storage::PinnedWindowCreationSource::Other,
                       snow_shot::storage::PinnedSourceIdentity sourceIdentity = {},
                       std::optional<bool> initialBorderVisible = {},
                       std::optional<bool> initialShadowVisible = {},
                       std::shared_ptr<const ScreenshotAnimationSource> animationSource = {},
                       bool initialAnnotationMode = false, QImage preparedDisplayImage = {});
    // An already composited selection bitmap placed by screenshotSelectionPinRequest.
    [[nodiscard]] bool
    presentCompositedSelectionImage(const QImage& image,
                                    const ScreenshotPinnedSelectionRequest& request,
                                    PinnedCompletion completion = {});
    [[nodiscard]] bool presentPinnedSelection(const ScreenshotPinnedSelectionRequest& request,
                                              ScreenshotPinnedSelectionResultHandle result,
                                              PinnedCompletion completion) override;
    // Place a worker-rendered selection with no desktop anchor on the target screen.
    [[nodiscard]] bool presentSelectionOnScreen(ScreenshotPinnedSelectionRequest request,
                                                QImage image, QScreen* screen,
                                                bool autoResizeWindow,
                                                std::function<void(bool)> completion);
    using PinnedArtifactCompletion =
        std::function<void(bool, std::shared_ptr<ScreenshotExportArtifact>)>;
    [[nodiscard]] bool presentPinnedArtifact(const ScreenshotPinnedSelectionRequest& request,
                                             std::shared_ptr<ScreenshotExportArtifact> artifact,
                                             PinnedArtifactCompletion completion = {},
                                             std::function<void(bool)> firstFrame = {},
                                             const ScreenshotPinTarget& target = {});
    [[nodiscard]] bool
    presentPinnedImageArtifact(std::shared_ptr<ScreenshotExportArtifact> artifact, QScreen* screen,
                               const QRect& nativeGeometry, const QSize& initialWindowSize,
                               PinnedCompletion completion = {},
                               const ScreenshotPinTarget& target = {});
    void restorePersistedWindows();
    // Accepted restoration owns its load and native presentation until settlement. A pause
    // admission check must observe it even after the worker has posted its GUI completion.
    [[nodiscard]] bool restoringWindows() const {
        return !m_restoringIds.isEmpty();
    }
    // Returns whether restoration was queued; completion and failures are asynchronous.
    bool restoreRecord(const QString& id, bool activateGroup = true);
    // Validates the whole selection before activating its common group once.
    // Mixed groups or missing records are rejected without partial restoration.
    bool restoreRecords(const QStringList& ids);
    void restoreLastClosedWindow();
    void showAllWindows();
    bool hideOtherWindows(const QString& exceptId);
    bool toggleAllWindowsVisibility();
    void setVisibilityFailureHandler(std::function<void()> handler) {
        m_visibilityFailure = std::move(handler);
    }
    [[nodiscard]] ScreenshotPinnedWindow*
    findDuplicatePin(const snow_shot::storage::PinnedSourceIdentity& identity) const;
    [[nodiscard]] QSet<QString> duplicateSourceKeys() const;
    // A true result consumes the request. The caller owns one restore guard per action/batch.
    bool handleDuplicatePin(const snow_shot::storage::PinnedSourceIdentity& identity,
                            const QString& action, bool& restored);

    void setRestoreFailureHandler(std::function<void()> handler) {
        m_restoreFailure = std::move(handler);
    }
    void
    setImageCompressionHandler(std::function<void(const ScreenshotPinnedImageSnapshot&)> handler) {
        m_imageCompressionRequested = std::move(handler);
    }
    void setImageEditingSourceHandler(std::function<void(const ScreenshotExportSource&)> handler) {
        m_imageEditingSourceRequested = std::move(handler);
    }
    void destroyRecords(const QVector<QString>& ids);

  private:
    [[nodiscard]] snow_shot::presentation::PinnedWindowStackingCoordinator*
    stackingCoordinator() const;
    bool restoreRecordImpl(const QString& id, bool activateGroup,
                           ScreenshotPinnedWindow::PresentationPolicy policy, quint64 batch = 0);
    [[nodiscard]] bool removeRecords(const QVector<QString>& ids);
    void configureVisibility(ScreenshotPinnedWindow::Config* config);
    [[nodiscard]] bool presentPin(ScreenshotPinnedWindow::Config config,
                                  std::shared_ptr<ScreenshotExportArtifact> artifact,
                                  const ScreenshotPinTarget& target, PinnedCompletion completion,
                                  PinnedArtifactCompletion output = {});
    bool persistHiddenWindow(const snow_shot::storage::PinnedWindowRecord& record);
    bool hideRecords(const QVector<QString>& ids);
    bool showRecords(const QString& group, const QVector<QString>& ids);
    [[nodiscard]] ScreenshotPinnedWindow::OtherWindowsVisibilityResult
    hideOtherWindowsWithResult(const QString& exceptId);
    [[nodiscard]] ScreenshotPinnedWindow::OtherWindowsVisibilityResult
    toggleOtherWindowsForShake(const QString& exceptId);
    void cancelRestore(const QString& id);
    void forgetRestore(const QString& id);
    [[nodiscard]] ScreenshotPinnedWindow* liveWindow(const QString& id) const;
    [[nodiscard]] QString
    hiddenDuplicateId(const snow_shot::storage::PinnedSourceIdentity& identity) const;
    void trackSourceWindow(ScreenshotPinnedWindow* window,
                           const snow_shot::storage::PinnedSourceIdentity& identity);
    [[nodiscard]] bool presentRestoredRecord(snow_shot::storage::PinnedWindowRecord record,
                                             QImage initialPreparedAnimationFrame = {},
                                             QTransform initialPreparedAnimationTransform = {});
    [[nodiscard]] bool presentImage(ScreenshotPinnedWindow::Config config, const QImage& image,
                                    PinnedCompletion completion,
                                    const ScreenshotPinTarget& target = {},
                                    std::shared_ptr<ScreenshotExportArtifact> artifact = {});

    QHash<QString, QList<QPointer<ScreenshotPinnedWindow>>> m_sourceWindows;
    std::function<void()> m_restoreFailure;
    std::function<void()> m_visibilityFailure;
    struct RestoringPin {
        snow_shot::storage::PinnedSourceIdentity sourceIdentity;
        QString groupId;
        QDateTime createdUtc;
        bool attentionPending = false;
        quint64 generation = 0;
        quint64 stackingBatch = 0;
        ScreenshotPinnedWindow::PresentationPolicy presentationPolicy =
            ScreenshotPinnedWindow::PresentationPolicy::Activate;
        QPointer<ScreenshotPinnedWindow> window;
    };
    QHash<QString, RestoringPin> m_restoringIds;
    quint64 m_nextRestoreGeneration = 0;
    QSet<QString> m_pendingAttention;
    std::shared_ptr<std::atomic_bool> m_restoreAlive = std::make_shared<std::atomic_bool>(true);
    ScreenshotOcrRecognitionPort* m_recognition = nullptr;
    ScreenshotQrRecognitionPort* m_qrRecognition = nullptr;
    SnowShotApiClient* m_tableRecognition = nullptr;
    std::function<void()> m_showMainWindowRequested;
    std::function<void(const ScreenshotPinnedImageSnapshot&)> m_imageSplittingRequested;
    std::function<void(const ScreenshotPinnedImageSnapshot&)> m_imageCompressionRequested;
    std::function<void(const QString&)> m_imageEditingRequested;
    std::function<void()> m_automaticRestoreRequested;
    std::function<void(const ScreenshotExportSource&)> m_imageEditingSourceRequested;
    std::function<ScreenshotPinnedRecognitionProviders()> m_recognitionProvider;
    snow_shot::presentation::PinnedWindowGroupManager* m_groupManager = nullptr;
    std::unique_ptr<snow_shot::presentation::PinnedWindowStackingCoordinator> m_ownedStacking;
    std::unique_ptr<snow_shot::presentation::PinnedWindowSelectionController> m_selectionController;
    std::unique_ptr<ScreenshotPinnedWindowPool> m_windowPool;
    std::unique_ptr<ScreenshotPendingPinCoordinator> m_pendingPinCoordinator;
    std::shared_ptr<ScreenshotPinnedWindow::ClosePersistence> m_closePersistence;
    ScreenshotClipboardCommitScope m_clipboardScope;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONEXPORTUISERVICES_H
