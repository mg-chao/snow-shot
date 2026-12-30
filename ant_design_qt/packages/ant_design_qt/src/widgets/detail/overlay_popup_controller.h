#pragma once

#include "../popup_interaction_host.h"
#include "../popup_placement.h"
#include "../popup_types.h"
#include "popup_geometry.h"

#include <QFlags>
#include <QHash>
#include <QMetaObject>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QScrollBar>
#include <QVector>

#include <functional>
#include <optional>

class QEvent;
class QWidget;

namespace adqt::widgets::detail {

class OverlayPopupControllerDelegate {
 public:
  virtual ~OverlayPopupControllerDelegate() = default;

  virtual QObject* popupOwnerObject() const = 0;
  virtual QWidget* popupTriggerWidget() const { return popupAnchorWidget(); }
  virtual QWidget* popupAnchorWidget() const = 0;
  virtual QWidget* popupScopeWindow() const = 0;
  virtual QWidget* popupSurfaceWidget() const = 0;
  virtual QWidget* popupEnsureSurface() = 0;
  virtual void popupPrepareToShow() = 0;
  virtual bool popupHasContent() const = 0;
  virtual bool popupAcceptsGeometry(const QRect&, const QSize&, const QRect&) const { return true; }
  // Overrides remain in popupTriggerWidget()/popupAnchorWidget() local coordinates.
  virtual std::optional<QRect> popupTriggerLocalRect() const { return std::nullopt; }
  virtual std::optional<QRect> popupAnchorLocalRect() const { return std::nullopt; }
  // Optional captured placement for transient tooltips; never used for hit testing.
  virtual std::optional<PopupScreenRect> popupAnchorScreenSnapshot() const { return std::nullopt; }
  virtual OverlayPopupPlacement popupPlacement() const = 0;
  virtual AdPopupLayerMode popupLayerMode() const { return AdPopupLayerMode::InWindow; }
  virtual bool popupAutoAdjustOverflow() const = 0;
  virtual bool popupArrowVisible() const = 0;
  virtual bool popupArrowPointAtCenter() const = 0;
  virtual int popupOffset() const = 0;
  virtual int popupArrowOffsetHorizontal() const = 0;
  virtual int popupArrowOffsetVertical() const = 0;
  virtual void popupApplyResolvedPlacement(OverlayPopupPlacement placement,
                                           qreal arrowCenterCoord) = 0;
  virtual bool popupReleaseOnHide() const { return false; }
  virtual void popupReleaseSurface() {}
  virtual bool popupHasSurfaceShowGuard() const { return false; }
  virtual bool popupSurfaceCanShow() const { return true; }
};

class OverlayPopupController final : public QObject, private PopupInteractionOwner {
  Q_OBJECT

 public:
  using CursorPositionProvider = std::function<QPoint()>;
  using PointerTargetProvider = std::function<QWidget*(const QPoint&)>;

  enum class Trigger {
    Hover = 0x1,
    Focus = 0x2,
    Click = 0x4,
    ContextMenu = 0x8,
  };
  Q_DECLARE_FLAGS(Triggers, Trigger)

  enum class VisibilityMode {
    Automatic,
    External,
  };

  explicit OverlayPopupController(OverlayPopupControllerDelegate* delegate,
                                  QObject* parent = nullptr,
                                  CursorPositionProvider cursorPositionProvider = {},
                                  PointerTargetProvider pointerTargetProvider = {});
  ~OverlayPopupController() override;

  static void resetSyncPopupGeometryCountersForTesting();
  static qint64 syncPopupGeometryCallCountForTesting();
  static qint64 syncPopupGeometryShortCircuitCountForTesting();

  OverlayPopupControllerDelegate* delegate() const { return delegate_; }

  Triggers triggerModes() const { return triggerModes_; }
  void setTriggerModes(Triggers value);

  VisibilityMode visibilityMode() const { return visibilityMode_; }
  void setVisibilityMode(VisibilityMode value);

  // The request stays open across guard checks and native window replacement.
  bool popupVisible() const { return popupVisible_; }
  void setPopupVisible(bool value);
  void showForHover();

  bool disabled() const { return disabled_; }
  void setDisabled(bool value);

  int mouseEnterDelayMs() const { return mouseEnterDelayMs_; }
  void setMouseEnterDelayMs(int value);

  int mouseLeaveDelayMs() const { return mouseLeaveDelayMs_; }
  void setMouseLeaveDelayMs(int value);
  void setHoverCloseHeld(bool held);

  void anchorWidgetChanged();
  void popupSurfaceChanged();
  void popupContentChanged(bool emitSignal = true);
  void refreshVisiblePopup();
  void invalidatePopupGeometry();
  void nativeSurfaceChanged();

 signals:
  void popupOpening();
  void popupVisibleChanged(bool value);
  void popupVisibilityRequested(bool value);
  // A layout can lose its anchor even while the surface is waiting for a guard.
  void popupPlacementRejected();

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override;

 private:
  enum class InternalOpenReason {
    Hover,
    Focus,
    Click,
    ContextMenu,
    Programmatic,
  };

  enum class VisibilityUpdateSource {
    InternalState,
    UserInteraction,
  };

  QRect resolvedAnchorRect(QWidget* coordinateWidget, QScreen** screen = nullptr) const;
  void tracePopup(const char* event, int detail = 0) const;
  void setReasonOpen(InternalOpenReason reason, bool enabled);
  bool reasonOpen(InternalOpenReason reason) const;
  void clearAllOpenReasons();
  bool hasTrigger(Trigger trigger) const;
  bool shouldBeOpen() const;
  QPoint cursorGlobalPos() const;
  bool triggerContainsGlobalPos(const QPoint& globalPos) const;
  bool hoverRegionContainsGlobalPos(const QPoint& globalPos, const QWidget* target) const;
  const QWidget* resolvedHoverTarget(const QPoint& globalPos, const QWidget* target) const;
  void handleHoverEvent(QObject* watched, QEvent* event);
  void transitionHover(bool inside);
  void scheduleHoverReconcile();
  void reconcileHoverFromCursor();
  void scheduleHoverOpen();
  void scheduleHoverClose();
  void finishHoverOpen(bool recheck = true);
  void finishHoverClose(bool recheck = true);
  void resetHoverInteraction();

  void noteGeometryActivity();
  void schedulePopupRelayout(bool extendFrameTail);
  void cancelPopupRelayout();
  void refreshGeometryFrameSync();
  void resetGeometrySyncSnapshot();
  void markAnchorScrollWatchersDirty();
  void refreshAnchorScrollBarWatchers();
  void clearAnchorScrollBarWatchers();

  void emitVisibilityRequest(bool requestedVisible);
  void updatePopupVisibility(bool emitSignal, VisibilityUpdateSource source);
  void setPopupVisibleInternal(bool visible, bool emitSignal);
  void finishPopupVisibilityUpdate();
  bool preparePopupSurface();
  void syncPreparedPopupVisibility();
  bool syncPopupSurface(const QPointer<QWidget>& popup);
  bool isRequestedSurface(const QWidget* popup) const;
  void applySurfaceVisibility(const QPointer<QWidget>& popup, bool shouldShow);
  bool hasSurfaceShowGuard() const;
  enum class GeometryRejection { None, MissingParent, InvisibleAnchor, PlacementPolicy };
  bool syncPopupGeometry(const QPointer<QWidget>& popup);
  bool popupUsesInWindowLayer() const;
  bool popupUsesTopLevelToolLayer() const;
  void syncPopupTooltipRoute();

  void refreshTriggerWatchers();
  void clearTriggerWatchers();
  bool watchedByTrigger(QObject* watched) const;
  bool watchedByPopup(QObject* watched) const;

  void handleTriggerPress(QObject* watched, QEvent* event);
  void handleTriggerRelease(QObject* watched, QEvent* event);
  void handleTriggerKeyPress(QEvent* event);
  void handleTriggerKeyRelease(QEvent* event);
  void handleTriggerContextMenu(QEvent* event);
  void handleTriggerFocusOutDeferred();
  bool handlePopupShadowPointerEvent(QEvent* event);

  QObject* popupOwnerObject() const override;
  QWidget* popupTriggerWidget() const;
  QWidget* popupAnchorWidget() const override;
  QWidget* popupScopeWindow() const override;
  QWidget* popupSurfaceWidget() const override;
  bool popupIsVisible() const override;
  bool popupIsRequestedVisible() const override;
  bool popupWantsHostFrameRelayout() const override;
  bool popupContainsGlobalPos(const QPoint& globalPos) const override;
  void popupCloseFromHost(PopupCloseReason reason) override;
  void popupRelayoutFromHost() override;

  OverlayPopupControllerDelegate* delegate_ = nullptr;
  Triggers triggerModes_ = Trigger::Hover;
  VisibilityMode visibilityMode_ = VisibilityMode::Automatic;
  bool popupVisible_ = false;
  bool disabled_ = false;
  int mouseEnterDelayMs_ = 100;
  int mouseLeaveDelayMs_ = 100;
  CursorPositionProvider cursorPositionProvider_;
  PointerTargetProvider pointerTargetProvider_;

  enum class HoverState { Outside, WaitingToOpen, Inside, WaitingToClose };
  HoverState hoverState_ = HoverState::Outside;
  QPointer<QWidget> lastHoverEventWindow_;
  QPoint lastHoverEventPosition_;
  quint64 hoverGeneration_ = 0;
  bool hoverReconcileQueued_ = false;
  bool hoverCloseHeld_ = false;
  bool focusTriggerActive_ = false;
  bool focusPopupActive_ = false;
  bool openByHover_ = false;
  bool openByFocus_ = false;
  bool openByClick_ = false;
  bool openByContextMenu_ = false;
  bool openByProgrammatic_ = false;
  bool triggerPressActive_ = false;
  bool triggerKeyPressActive_ = false;
  bool closingFromHost_ = false;
  enum class VisibilityPhase { Idle, PreparingToOpen, Applying };
  VisibilityPhase visibilityPhase_ = VisibilityPhase::Idle;
  bool applyingSurfaceVisibility_ = false;
  std::optional<bool> pendingPopupVisible_;
  bool pendingPopupVisibleEmitSignal_ = false;
  bool popupRelayoutQueued_ = false;
  QPointer<QWidget> popupRelayoutQueuedScope_;

  struct ScrollBarWatch {
    QMetaObject::Connection valueChanged;
    QMetaObject::Connection destroyed;
  };
  QHash<QScrollBar*, ScrollBarWatch> watchedAnchorScrollBars_;
  QPointer<QWidget> watchedScrollAnchor_;
  QPointer<QWidget> watchedScrollScope_;
  bool anchorScrollWatchersDirty_ = true;
  qint64 nextAnchorScrollWatchersRefreshMs_ = 0;
  bool geometryFrameSyncSubscribed_ = false;
  qint64 geometryFrameSyncDeadlineMs_ = -1;
  GeometryRejection geometryRejection_ = GeometryRejection::None;
  QPointer<QWidget> geometrySyncParent_;
  QRect geometrySyncAnchorRect_;
  QRect geometrySyncBounds_;
  QSize geometrySyncPopupSize_;
  OverlayPopupPlacement geometrySyncPlacement_ = OverlayPopupPlacement::Top;
  AdPopupLayerMode geometrySyncLayerMode_ = AdPopupLayerMode::InWindow;
  bool geometrySyncAutoAdjustOverflow_ = true;
  int geometrySyncPopupOffset_ = 0;
  bool geometrySyncArrowPointAtCenter_ = false;
  int geometrySyncArrowOffsetHorizontal_ = 0;
  int geometrySyncArrowOffsetVertical_ = 0;
  bool geometrySyncSnapshotValid_ = false;
  std::optional<QPoint> contextMenuGlobalPos_;
};

}  // namespace adqt::widgets::detail

Q_DECLARE_OPERATORS_FOR_FLAGS(adqt::widgets::detail::OverlayPopupController::Triggers)
