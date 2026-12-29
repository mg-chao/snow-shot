#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTEXPORTSERVICE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTEXPORTSERVICE_H

#include "snow_shot/presentation/screenshotgeometry.h"
#include "snow_shot/presentation/screenshotselectionexportworkflowports.h"

#include <QImage>
#include <QRect>

#include <functional>
#include <memory>

class ScreenshotDisplaySession;
class QObject;
class QThread;
class SnowCanvasRuntime;

struct ScreenshotExportServiceContext {
    const ScreenshotDisplaySession& displaySession;
    SnowCanvasRuntime& runtime;
    const ScreenshotGeometryMapper& geometry;
};

class ScreenshotExportService final : public ScreenshotSelectionImageComposerPort {
  public:
    using PinnedSelectionRender = std::function<ScreenshotPinnedSelectionResultHandle()>;
    struct FrozenSelection {
        std::function<bool(QObject*, ImageCallback)> load;
        snow_shot::ImageFrame frame;
    };

    explicit ScreenshotExportService(ScreenshotExportServiceContext context);
    ~ScreenshotExportService() override;

    [[nodiscard]] bool requestSelectionResult(const QRect& selection,
                                              const ScreenshotResultStyle& style, QObject* receiver,
                                              ImageCallback callback,
                                              ScreenshotLayoutCompaction compaction = {}) override;
    [[nodiscard]] bool
    requestSelectionClipboard(const QRect& selection, const ScreenshotResultStyle& style,
                              QObject* receiver, ClipboardCallback callback,
                              ScreenshotLayoutCompaction compaction = {}) override;
    [[nodiscard]] bool requestSelectionResultAtScale(const QRect& selection,
                                                     const ScreenshotResultStyle& style,
                                                     qreal scale, QObject* receiver,
                                                     ImageCallback callback,
                                                     ScreenshotLayoutCompaction compaction = {});
    // Owns the current selection pixels and drawing state. Schedules its render once.
    [[nodiscard]] FrozenSelection freezeSelectionResult(const QRect& selection,
                                                        const ScreenshotResultStyle& style,
                                                        ScreenshotLayoutCompaction compaction,
                                                        qreal scale = 1.0);
    [[nodiscard]] std::optional<ScreenshotPinnedSelectionRequest>
    preparePinnedSelection(const QRect& selection, const ScreenshotResultStyle& style,
                           ScreenshotLayoutCompaction compaction = {}) const override;
    // Editable pins retain original canvas coordinates and never compact the layout.
    [[nodiscard]] std::optional<ScreenshotPinnedSelectionRequest>
    prepareEditablePinnedSelection(const QRect& selection,
                                   const ScreenshotResultStyle& style) const;
    // Freeze render input while the capture is available. The callable schedules it once.
    [[nodiscard]] PinnedSelectionRender
    freezePinnedSelection(ScreenshotPinnedSelectionRequest& request) const;
    [[nodiscard]] std::optional<ScreenshotClipboardPlacement>
    prepareClipboardPlacement(const QRect& selection, const ScreenshotResultStyle& style,
                              ScreenshotLayoutCompaction compaction = {}) const;
    [[nodiscard]] bool schedulePinnedSelection(ScreenshotPinnedSelectionRequest request,
                                               QObject* receiver,
                                               PinRequestCallback callback) override;

  private:
    ScreenshotExportServiceContext m_context;
    std::unique_ptr<QThread> m_thread;
    QObject* m_worker = nullptr;
    QObject* m_completionContext = nullptr;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTEXPORTSERVICE_H
