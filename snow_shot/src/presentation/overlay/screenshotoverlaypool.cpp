#include "snow_shot/presentation/screenshotoverlaypool.h"

#include "screenshotoverlaycanvaswidget.h"
#include "snow_shot/presentation/screenshotcapturedisplaymodelreconciler.h"
#include "snow_shot/presentation/screenshotdisplaysession.h"
#include "snow_shot/presentation/screenshotoverlayeventsink.h"
#include "snow_shot/presentation/screenshotoverlaywindow.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "snow_shot/presentation/screenshotselectionshadowrenderer.h"

#include <algorithm>
#include <utility>

ScreenshotOverlayPool::ScreenshotOverlayPool(
    ScreenshotOverlayEventSink& eventSink, SnowCanvasRuntime& canvasRuntime,
    snow_shot::presentation::WindowShortcutManager& shortcutManager,
    ScreenshotOverlayPoolCallbacks callbacks)
    : m_eventSink(eventSink), m_canvasRuntime(canvasRuntime), m_shortcutManager(shortcutManager),
      m_callbacks(std::move(callbacks)) {}

void ScreenshotOverlayPool::prewarmDisplayPool(ScreenshotDisplaySession& displaySession,
                                               int displayCount) const {
    // Recreating a Cocoa window can cost as much as closing it. Let input run
    // first when replenishing a retained slot. New slots are always ready now.
#ifdef Q_OS_MACOS
    constexpr auto restore = Restore::LowPriority;
#else
    constexpr auto restore = Restore::Immediate;
#endif
    prepareDisplayPool(displaySession, displayCount, restore);
}

void ScreenshotOverlayPool::prepareDisplayPoolForCapture(ScreenshotDisplaySession& displaySession,
                                                         int displayCount) const {
    prepareDisplayPool(displaySession, displayCount, Restore::Immediate);
}

void ScreenshotOverlayPool::prepareDisplayPool(ScreenshotDisplaySession& displaySession,
                                               int displayCount, Restore restore) const {
    if (displayCount <= 0) {
        return;
    }

    const qsizetype targetDisplayCount = static_cast<qsizetype>(displayCount);
    displaySession.removeInactiveDisplaysBeyond(
        targetDisplayCount, [this](ScreenshotOverlayWindow* overlay) { deleteOverlay(overlay); });

    displaySession.reserve(std::max(displaySession.size(), targetDisplayCount));
    while (displaySession.size() < targetDisplayCount) {
        displaySession.appendDisplay();
    }

    const auto prepare = [this, restore](ScreenshotOverlayWindow* overlay) {
        if (overlay && restore == Restore::LowPriority) {
            overlay->prewarmNativeSurface();
            return overlay;
        }
        return ensureOverlay(overlay);
    };
    for (qsizetype index = 0; index < targetDisplayCount; ++index)
        static_cast<void>(displaySession.ensureOverlayAt(index, prepare));
}

void ScreenshotOverlayPool::clearDisplays(ScreenshotDisplaySession& displaySession) const {
    // Restored history sources are owned separately from the display slots.
    // Releasing only the attached display images keeps those full-size frames alive.
    displaySession.setImageSources({});
    displaySession.forEachMutableDisplay([](qsizetype, CapturedDisplayModel& display) {
        ScreenshotCaptureDisplayModelReconciler::clearCaptureMetadata(display);
    });
    // The compositor may have cached a selection even for a capture without overlays.
    ScreenshotSelectionShadowRenderer::resetCacheForCurrentThread();
}

void ScreenshotOverlayPool::destroyDisplayPool(ScreenshotDisplaySession& displaySession) const {
    displaySession.takeEachOverlay(
        [this](qsizetype, ScreenshotOverlayWindow* overlay) { deleteOverlay(overlay); });
    displaySession.clear();
    ScreenshotSelectionShadowRenderer::resetCacheForCurrentThread();
}

ScreenshotOverlayWindow*
ScreenshotOverlayPool::ensureOverlay(ScreenshotOverlayWindow* overlay) const {
    if (overlay == nullptr) {
        auto* canvas = new ScreenshotOverlayCanvasWidget(m_canvasRuntime);
        overlay = new ScreenshotOverlayWindow(m_eventSink, canvas);
        // Cocoa can refocus a retired top-level window before its DeferredDelete arrives.
        // Release every remaining window while its event sink and canvas runtime are alive.
        QObject::connect(&m_windowLifetime, &QObject::destroyed, overlay,
                         [overlay] { delete overlay; });
        m_shortcutManager.addScopeWindow(overlay);
    }

    overlay->restoreNativeSurface();
    return overlay;
}

void ScreenshotOverlayPool::clearOverlayCanvas(ScreenshotOverlayWindow* overlay) const {
    if (m_callbacks.clearOverlayCanvas) {
        m_callbacks.clearOverlayCanvas(overlay);
    }
}

void ScreenshotOverlayPool::detachOverlayUi(ScreenshotOverlayWindow* overlay) const {
    if (m_callbacks.detachOverlayUi) {
        m_callbacks.detachOverlayUi(overlay);
    }
}

void ScreenshotOverlayPool::deleteOverlay(ScreenshotOverlayWindow* overlay) const {
    if (overlay == nullptr) {
        return;
    }

    detachOverlayUi(overlay);
    clearOverlayCanvas(overlay);
    m_shortcutManager.removeScopeWindow(overlay);
    overlay->releaseNativeSurface();
    overlay->deleteLater();
}
