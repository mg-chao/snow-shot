#pragma once

#include "snow_draw_engine.h"

#include <cstdint>
#include <memory>
#include <vector>

class SnowCanvasRuntime;
namespace snow_canvas_smart_erase {
class Coordinator;
}

namespace snow_canvas_runtime {

using RuntimeLease = std::shared_ptr<SnowRuntimeImpl>;

class Client {
  public:
    virtual ~Client() = default;

    virtual std::uint64_t runtimeViewportId() const = 0;
    // Retained renderers can depend on a source viewport in addition to the live view.
    virtual bool observesRuntimeViewport(std::uint64_t id) const {
        return id == runtimeViewportId();
    }
    virtual void detachRuntimeForReplacement() = 0;
    virtual void attachRuntime(SnowRuntime runtime) = 0;
    virtual void detachRuntimeOwner(SnowCanvasRuntime* runtimeOwner) = 0;
    virtual void clearRenderState() = 0;
    // Called after the old document is discarded, before syncing the empty viewports.
    virtual void resetDocumentRetainedState() = 0;
    virtual void smartEraseChanged() {
        clearRenderState();
    }
    virtual bool prepareForImageExport() {
        return true;
    }
    virtual bool resetEditingState(bool restoreSelectTool) = 0;
    // A text editor can have other visible views of the same document.
    virtual bool hasTextEffectPreview() const {
        return false;
    }
    virtual void observeTextEffectPreview(bool) {}
    virtual void syncAfterEngineMutation() = 0;
    virtual void refreshStateFromEngine(bool emitSignals) = 0;
};

struct Access {
    static snow_canvas_smart_erase::Coordinator& smartErase(SnowCanvasRuntime& runtime);
    static SnowRuntime handle(const SnowCanvasRuntime& runtime);
    static RuntimeLease retainHandle(const SnowCanvasRuntime& runtime);
    static void registerClient(SnowCanvasRuntime& runtime, Client& client);
    static void unregisterClient(SnowCanvasRuntime& runtime, Client& client);
    static void syncChangedViewports(SnowCanvasRuntime& runtime,
                                     SnowChangedViewportList changedViewports);
    static void syncChangedViewportIds(SnowCanvasRuntime& runtime,
                                       const std::vector<std::uint64_t>& changedViewportIds);
};

} // namespace snow_canvas_runtime
