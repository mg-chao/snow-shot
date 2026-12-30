#ifndef SNOW_SHOT_PLATFORM_FOCUSEDWINDOWOBSERVER_H
#define SNOW_SHOT_PLATFORM_FOCUSEDWINDOWOBSERVER_H

#include <QObject>

#include <functional>
#include <memory>

namespace snow_shot::platform {

// A subscription lives on the Qt event thread. Notifications are hints to inspect the
// current window, which may already differ from the one that generated the event.
class FocusedWindowObserver : public QObject {
    Q_OBJECT

  public:
    using Factory = std::function<std::unique_ptr<FocusedWindowObserver>()>;

    // Retarget after missed events, or release the geometry hook for app-only rules.
    // Return true only when native events cover the requested changes. NSWorkspace
    // misses in-place window changes and the last window closing in the active app.
    virtual bool refreshTarget(bool /*trackGeometry*/) {
        return false;
    }

  signals:
    void foregroundChanged();
    void geometryChanged();
};

[[nodiscard]] std::unique_ptr<FocusedWindowObserver> createFocusedWindowObserver();

} // namespace snow_shot::platform

#endif // SNOW_SHOT_PLATFORM_FOCUSEDWINDOWOBSERVER_H
