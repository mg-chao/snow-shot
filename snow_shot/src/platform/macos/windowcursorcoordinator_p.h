#ifndef SNOW_SHOT_PLATFORM_MACOS_WINDOWCURSORCOORDINATOR_P_H
#define SNOW_SHOT_PLATFORM_MACOS_WINDOWCURSORCOORDINATOR_P_H

#include <QCursor>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QWidget>
#include <QWindow>
#include <functional>
#include <optional>

namespace snow_shot::platform::macos::detail {
// Keep Qt's hover receiver and Cocoa's cursor owner in sync. Qt still selects
// and converts the cursor, including child widgets and application overrides.
class WindowCursorCoordinator final : public QObject {
  public:
    struct Backend {
        std::function<bool()> active;
        std::function<bool()> suspended;
        // Hit-test the event's native desktop point, or the live pointer for cursor refreshes.
        std::function<QWidget*(std::optional<QPointF>)> hoverTarget;
        std::function<QWidget*()> mouseGrabber;
        std::function<bool(QWidget*)> inputEnabled;
        std::function<void(QWidget*, bool)> apply;
        // Native tracking loops can consume a release before Qt sees it. An
        // optional physical snapshot reconciles that boundary without polling.
        std::function<bool()> buttonsPressed;
    };

    explicit WindowCursorCoordinator(Backend backend, QObject* parent = nullptr);
    // Offscreen fixtures can supply a backend before the first window registers.
    static QPointer<WindowCursorCoordinator>& shared();
    void addWindow(QWidget* window);
    // A native cursor reset needs a fresh ownership check, but no widget hit test.
    void invalidateCursor();
    void invalidateHover();

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    // An idle pointer over the desktop has no target, but can still end a
    // masked window's hover. Suspended input must leave hover untouched.
    enum class CursorSource { None, Hover, Grab };
    struct Owner {
        QWidget* target = nullptr;
        CursorSource source = CursorSource::None;
    };

    Owner cursorOwner();
    bool manages(QWidget* widget) const;
    bool surfaceAcceptsInput(QWindow* surface) const;
    bool acceptsInput(QWidget* target) const;
    bool canRouteHover() const;
    // AppKit hit-tests the top-level window. Qt delivers tracking events
    // to the nearest native widget, which can be a child of that window.
    QWidget* enteredWindow() const;
    QWidget* enteredNativeWidget() const;
    bool filterWindowHover(QWindow* surface, const QEvent* event);
    void forwardMaskedMove(QWindow* surface, const QMouseEvent& move) const;
    bool preserveWindowHover(QWidget* window) const;
    bool beginHoverRepair(QWidget* receiver);
    bool reconcileHover(QWidget* window);
    void observeWindow(QWindow* window);
    void refresh();
    void observeCursorOwnership();
    void clearInteraction();

    Backend m_backend;
    QList<QPointer<QWidget>> m_roots;
    QSet<QWindow*> m_observed;
    QSet<QWindow*> m_blocked;
    QSet<QWindow*> m_destroying;
    QPointer<QWidget> m_hoverReceiver;
    QList<QPointer<QWidget>> m_hoverRepairs;
    QPointer<QWidget> m_grabber;
    QPointer<QWidget> m_pressedWindow;
    QPointer<QWindow> m_pressedSurface;
    Qt::MouseButtons m_buttons = Qt::NoButton;
    std::optional<QCursor> m_override;
    bool m_queued = false;
    bool m_hoverDirty = false;
};
} // namespace snow_shot::platform::macos::detail

#endif
