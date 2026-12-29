#include <QAccessible>
#include <QApplication>
#include <QCoreApplication>
#include <QHelpEvent>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLayout>
#include <QListView>
#include <QMenu>
#include <QMouseEvent>
#include <QImage>
#include <QPainter>
#include <QListWidget>
#include <QProxyStyle>
#include <QPointer>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QSignalSpy>
#include <QStyleOption>
#include <QTest>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>

#include "widgets/date_picker.h"
#include "widgets/button.h"
#include "widgets/color_picker.h"
#include "widgets/detail/overlay_popup_surface.h"
#include "widgets/detail/overlay_popup_controller.h"
#include "widgets/detail/qt_tooltip_bridge.h"
#include "widgets/popover.h"
#include "widgets/popup_interaction_host.h"
#include "widgets/popup_surface_guard.h"
#include "widgets/select.h"
#include "widgets/tooltip.h"

#if defined(Q_OS_MACOS)
#include "macos_native_input.h"
#endif

using adqt::widgets::AdColorPicker;
using adqt::widgets::AdDatePicker;
using adqt::widgets::AdDateRangePicker;
using adqt::widgets::AdPopover;
using adqt::widgets::AdSelect;
using adqt::widgets::AdTooltip;

namespace adqt::widgets::detail {

class OverlayPopupSurfaceTestAccess final {
 public:
  static bool hasPathCache(const OverlayPopupSurface& surface) {
    return surface.pathCache_ != nullptr;
  }

  static bool hasShadowCache(const OverlayPopupSurface& surface) {
    return surface.shadowCache_ != nullptr;
  }

  static bool pathCacheValid(const OverlayPopupSurface& surface) {
    return surface.pathCache_ && surface.pathCache_->valid;
  }

  static bool shadowCacheValid(const OverlayPopupSurface& surface) {
    return surface.shadowCache_ && surface.shadowCache_->valid;
  }
};

}  // namespace adqt::widgets::detail

namespace {

AdSelect::Option makeOption(const QString& value, const QString& label) {
  AdSelect::Option option;
  option.value = value;
  option.label = label;
  return option;
}

QWidget* selectPopupSurface(AdSelect& select) {
  QWidget* candidate = select.view();
  while (candidate && candidate->objectName() != QStringLiteral("adselect-popup")) {
    candidate = candidate->parentWidget();
  }
  return candidate;
}

QWidget* findSurface(const QString& objectName, bool visibleOnly = false) {
  for (QWidget* candidate : QApplication::allWidgets()) {
    if (candidate && candidate->objectName() == objectName &&
        (!visibleOnly || candidate->isVisible())) {
      return candidate;
    }
  }
  return nullptr;
}

void enterWidget(QWidget& widget) {
  const QPoint center = widget.rect().center();
  QEnterEvent event(center, widget.mapTo(widget.window(), center), widget.mapToGlobal(center));
  QApplication::sendEvent(&widget, &event);
}

void requestHelp(QWidget& target, const QPoint& pos) {
  QHelpEvent event(QEvent::ToolTip, pos, target.mapToGlobal(pos));
  QApplication::sendEvent(&target, &event);
}

class TooltipDelayStyle final : public QProxyStyle {
 public:
  int styleHint(StyleHint hint, const QStyleOption* option = nullptr,
                const QWidget* widget = nullptr, QStyleHintReturn* data = nullptr) const override {
    return hint == QStyle::SH_ToolTip_WakeUpDelay
               ? 100
               : QProxyStyle::styleHint(hint, option, widget, data);
  }
};

adqt::widgets::detail::OverlayPopupSurface* visibleTooltipSurface() {
  return qobject_cast<adqt::widgets::detail::OverlayPopupSurface*>(
      findSurface(QStringLiteral("adtooltip-surface"), true));
}

// Native show/hide can synthesize another Enter for the widget under the
// cursor. Keep timed hover tests driven only by their explicit input.
void placeHoverHost(QWidget& host) {
  const auto screen = QApplication::primaryScreen()->availableGeometry();
  host.resize(280, 80);
  const int offset = QCursor::pos().x() <= screen.center().x() ? 20 : -host.width() - 20;
  host.move(screen.center() + QPoint(offset, 0));
}

AdTooltip* visibleTooltip() {
  for (auto* tip : qApp->findChildren<AdTooltip*>()) {
    if (tip->isVisible()) return tip;
  }
  return nullptr;
}

void verifyNativeResourcesReleased(QWidget* surface) {
  QVERIFY(surface);
  QTRY_VERIFY(!surface->isVisible());
  QTRY_VERIFY(surface->windowHandle() == nullptr);
  QCOMPARE(surface->backingStore(), nullptr);
}

class ReleaseOnEvent final : public QObject {
 public:
  ReleaseOnEvent(QEvent::Type type, std::function<void()> release)
      : type_(type), release_(std::move(release)) {}

  bool released = false;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == type_) {
      watched->removeEventFilter(this);
      released = true;
      release_();
    }
    return false;
  }

 private:
  QEvent::Type type_;
  std::function<void()> release_;
};

}  // namespace

class QtToolPopupTest final : public QObject {
  Q_OBJECT

 private slots:
  void customButtonHitAreaIgnoresNativeBevel();
  void popupHoverShapeTracksPaintedSurface();
  void popupSurfacePreservesAntialiasedEdges();
#if defined(Q_OS_MACOS)
  void popupShadowDoesNotCoverUnderlyingWindow();
#endif
  void siblingPopoversReopenAfterOverdueHoverTasks();
  void siblingPopoversReopenAfterScopeRecreation();
  void popoverReleasesAndRecreatesNativeResources();
  void popupTriggerTooltipsRequireOptIn_data();
  void popupTriggerTooltipsRequireOptIn();
  void groupedTriggerTooltipFollowsPopoverPlacement();
  void popupOptionTooltipsRemainVisible();
  void unrelatedLeaveDoesNotDismissTooltip();
  void shortcutTooltipAdaptsToWidth();
  void longShortcutBadgePreservesKeys();
  void toolbarTooltipKeepsShapeWhenShortcutChanges();
  void openTooltipFollowsToolbarStyle();
  void closedTooltipFollowsToolbarStyle();
  void toolbarTooltipFollowsNestedPopups();
  void toolbarTooltipFollowsReparentedTrigger();
  void toolbarTooltipFollowsSelect();
  void menuTooltipFollowsAction();
  void menuTooltipFollowsTranslationAndLayout();
  void pendingMenuTooltipFollowsAction();
  void tooltipGroupsHaveIndependentHoverCycles();
  void itemTooltipFollowsViewportRegion();
  void warmGroupReusesTooltipSurface();
  void visibleTooltipReparentsPopupInteraction();
  void liveTooltipContentTracksPresentationChanges();
  void guardedHoverWaitsForVisibleTooltip();
  void guardedPopupTooltipExpiresAfterApproval();
  void guardedExplicitTooltipKeepsRequestedText();
  void guardedTooltipCancelsOnClipping_data();
  void guardedTooltipCancelsOnClipping();
  void rejectedLayoutPreservesReplacementTooltip();
  void guardedTooltipsCancelBeforeApproval();
  void guardedTooltipSurfaceStaysWithinScope();
  void guardedTooltipSurvivesNativeReplacement();
  void tooltipAccessibilityReflectsSurfaceVisibility();
  void rejectedGroupTooltipReleasesAnchor();
  void resetGroupIgnoresDelayedHelpEvent();
  void reenteredTriggerKeepsTooltipOnlyForPopupFocus();
  void popupTriggerTooltipsAvoidPopoverAtScreenEdges();
  void popupTriggerTooltipsRequireSpaceBelow();
  void warmTooltipSurvivesGroupPopoverOpening();
  void hoveringFromTooltipToAdjacentPopoverOpensPopover();
  void pendingTooltipSurvivesGroupRouteRegistration();
  void selectReleasesAndRecreatesNativeResources();
  void selectSurvivesPopupContainerDestructionOrder();
  void tooltipReleasesAndRecreatesNativeResources();
  void datePickerReleasesAndRecreatesNativeResources();
  void dateRangePickerReleasesAndRecreatesNativeResources();
  void datePickerSurvivesPopupContainerDestructionOrder();
  void dateRangePickerSurvivesPopupContainerDestructionOrder();
  void popoverSurvivesExternalSurfaceDestruction();
  void popoverFactoryAllowsOwnerDeletion();
  void popoverShowGuardAllowsOwnerDeletion();
  void popoverVisibilityObserverAllowsOwnerDeletion();
  void popoverOpeningPrecedesSurfaceVisibility();
  void popoverOpeningObserverAllowsOwnerDeletion();
  void popoverShowEventAllowsOwnerDeletion();
  void popoverPropertyObserversAllowOwnerDeletion();
  void recreateLifetimeStillDestroysPopupSurface();
  void retainedPopupCachesFollowVisibilityAndStayComponentLocal();
  void retainedFactoryContentIsLazyAndOwnerBound();
  void recreateFactoryContentIsReleasedAfterHide();
  void releasePopoverResourcesBetweenSessions();
  void popoverContentReparentingCanDeleteOwnerDuringRelease();
  void popoverFactoryContentEventsCanReleaseSurface();
  void releaseSelectResourcesBetweenSessions();
  void selectCurrentRowChangeCanReleaseSurface();
  void selectPaletteChangeCanReleaseSurface();
  void selectPopupFactoryCanReleaseSurface();
  void selectPopupContentEventsCanReleaseSurface();
  void selectEmptyContentEventsCanReleaseSurface();
  void colorPickerCanSetValueAfterCancelingPopup();
  void directContentRemainsCompatibleWithFactoryApi();
  void popoverDestructionAllowsUiEvents();
  void tooltipDestructionAllowsUiEvents();
  void datePickerDestructionAllowsUiEvents();
  void datePickerPopupReplacementAllowsOwnerDeletion();
  void colorPickerPrewarmCanBeDisabled();
  void stationaryPopoverStopsRelayout();
  void visiblePopoverRelayoutDoesNotRaise();
};

void QtToolPopupTest::stationaryPopoverStopsRelayout() {
  using adqt::widgets::detail::OverlayPopupController;
  for (auto layer : {AdPopover::PopupLayerMode::InWindow, AdPopover::PopupLayerMode::QtTool}) {
    QWidget host;
    host.resize(640, 400);
    QPushButton trigger(QStringLiteral("Open"), &host);
    trigger.setGeometry(200, 200, 100, 32);
    AdPopover popover;
    popover.setSourceWidget(&trigger);
    popover.setPopupLayerMode(layer);
    popover.setText(QStringLiteral("Stationary popup"));
    host.show();
    popover.show();
    QVERIFY(popover.isVisible());
    // Allow the bounded opening geometry tail to finish, then require quiescence.
    QTest::qWait(250);
    OverlayPopupController::resetSyncPopupGeometryCountersForTesting();
    QTest::qWait(100);
    QCOMPARE(OverlayPopupController::syncPopupGeometryCallCountForTesting(), 0);
    popover.hide();
  }
}

void QtToolPopupTest::visiblePopoverRelayoutDoesNotRaise() {
  class StackingObserver final : public QObject {
   public:
    int changes = 0;
    bool eventFilter(QObject*, QEvent* event) override {
      if (event->type() == QEvent::ZOrderChange) ++changes;
      return false;
    }
  };
  QWidget host;
  host.resize(800, 600);
  QPushButton trigger(QStringLiteral("Open"), &host);
  trigger.setGeometry(250, 300, 100, 32);
  AdPopover popover;
  popover.setSourceWidget(&trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  auto* content = new QWidget;
  content->setFixedSize(100, 40);
  popover.setContentWidget(content);
  host.show();
  popover.show();
  QTest::qWait(250);
  QWidget* surface = content->window();
  QVERIFY(surface && surface->isVisible());
  StackingObserver observer;
  surface->installEventFilter(&observer);
  const QRect original = surface->geometry();
  content->setFixedSize(180, 80);
  QTRY_VERIFY(surface->size().width() > original.width());
  const QPoint beforeMove = surface->pos();
  trigger.move(trigger.pos() + QPoint(30, 0));
  QTRY_COMPARE(surface->pos(), beforeMove + QPoint(30, 0));
  content->setFixedSize(100, 40);
  QTRY_COMPARE(surface->size(), original.size());
  popover.refreshPopupLayout();
  QTest::qWait(200);
  QCOMPARE(observer.changes, 0);
}

void QtToolPopupTest::customButtonHitAreaIgnoresNativeBevel() {
  class InsetButtonStyle final : public QProxyStyle {
   public:
    QRect subElementRect(SubElement element, const QStyleOption* option,
                         const QWidget* widget = nullptr) const override {
      if (element == SE_PushButtonBevel) {
        return option->rect.adjusted(6, 6, -6, -6);
      }
      return QProxyStyle::subElementRect(element, option, widget);
    }
  };
  adqt::widgets::AdButton button;
  auto* style = new InsetButtonStyle;
  style->setParent(&button);
  button.setStyle(style);
  button.setShape(adqt::widgets::AdButton::Shape::Rounded);
  button.resize(32, 32);
  button.show();
  QSignalSpy clicked(&button, &adqt::widgets::AdButton::clicked);
  int expected = 0;
  for (const QPoint point :
       {QPoint(16, 1), QPoint(16, 16), QPoint(16, 30), QPoint(1, 16), QPoint(30, 16)}) {
    QTest::mouseClick(&button, Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(clicked.count(), ++expected);
  }
  button.setShape(adqt::widgets::AdButton::Shape::Circle);
  QTest::mouseClick(&button, Qt::LeftButton, Qt::NoModifier, QPoint(1, 1));
  QCOMPARE(clicked.count(), expected);
  QTest::mouseClick(&button, Qt::LeftButton, Qt::NoModifier, QPoint(16, 16));
  QCOMPARE(clicked.count(), ++expected);
  button.setDisabled(true);
  QTest::mouseClick(&button, Qt::LeftButton, Qt::NoModifier, QPoint(16, 16));
  QCOMPARE(clicked.count(), expected);
}

#if defined(Q_OS_MACOS)
void QtToolPopupTest::popupShadowDoesNotCoverUnderlyingWindow() {
  if (QGuiApplication::platformName() != QStringLiteral("cocoa")) {
    QSKIP("Requires the Cocoa window server");
  }
  QVERIFY2(macCanPostMouseEvents(),
           "Native click test requires Accessibility event-posting access");
  MacCursorRestore restoreCursor;
  using namespace adqt::widgets::detail;
  QWidget host;
  host.resize(500, 300);
  host.move(QApplication::primaryScreen()->availableGeometry().center() - host.rect().center());
  auto* underlying = new QPushButton(QStringLiteral("Underlying"), &host);
  underlying->setGeometry(host.rect());
  QSignalSpy clicked(underlying, &QPushButton::clicked);
  host.show();
  host.raise();
  macRaiseTestWindow(&host, 1100);
  macActivateApplication();
  host.activateWindow();
  QTRY_VERIFY(host.isActiveWindow());
  OverlayPopupSurface surface;
  surface.setWindowFlags(overlayPopupSurfaceWindowFlags(adqt::widgets::adQtToolWindowFlags()));
  surface.setAttribute(Qt::WA_TranslucentBackground);
  surface.setAttribute(Qt::WA_ShowWithoutActivating);
  OverlayPopupSurfaceStyle style;
  style.background = Qt::white;
  surface.setSurfaceStyle(style);
  surface.resize(240, 120);
  auto* option = new QPushButton(QStringLiteral("Popup option"), surface.bodyWidget());
  option->setGeometry(surface.bodyWidget()->rect().adjusted(16, 16, -16, -16));
  QSignalSpy optionClicked(option, &QPushButton::clicked);
  surface.move(host.mapToGlobal(QPoint(80, 60)));
  syncTopLevelToolTransientParent(&surface, &host);
  int expectedUnderlyingClicks = 0;
  int expectedOptionClicks = 0;
  for (int cycle = 0; cycle < 3; ++cycle) {
    surface.setArrowVisible(cycle < 2);
    surface.show();
    surface.raise();
    macRaiseTestWindow(&surface, 1101);
    for (const auto placement : {OverlayPopupPlacement::Top, OverlayPopupPlacement::Bottom,
                                 OverlayPopupPlacement::Left, OverlayPopupPlacement::Right}) {
      surface.setPlacement(placement);
      surface.setArrowCenter(80);
      option->setGeometry(surface.bodyWidget()->rect().adjusted(16, 16, -16, -16));
      const QPoint body = option->mapToGlobal(option->rect().center());
      QCOMPARE(surface.shadowMargins(), QMargins());
      QVERIFY(!surface.windowFlags().testFlag(Qt::NoDropShadowWindowHint));
      QTRY_VERIFY(macWindowReceivesPoint(&surface, body));
      QVERIFY(macWindowHasShadow(&surface));
      // Test real delivery outside the frame, in a rounded corner, and in the
      // transparent strip beside the arrow. No mouse events are replayed.
      const QPoint gutter =
          placement == OverlayPopupPlacement::Top      ? QPoint(20, surface.height() - 2)
          : placement == OverlayPopupPlacement::Bottom ? QPoint(20, 1)
          : placement == OverlayPopupPlacement::Left   ? QPoint(surface.width() - 2, 20)
                                                       : QPoint(1, 20);
      QVector<QPoint> transparentPoints{QPoint(surface.width() / 2, surface.height() + 4),
                                        QPoint(0, 0)};
      if (surface.arrowVisible()) {
        transparentPoints.push_back(gutter);
      }
      for (const QPoint local : transparentPoints) {
        const QPoint point = surface.mapToGlobal(local);
        macPostClick(point);
        ++expectedUnderlyingClicks;
        QTRY_VERIFY2(
            clicked.count() == expectedUnderlyingClicks,
            qPrintable(
                QStringLiteral(
                    "click did not reach underlying button: placement %1, local %2,%3, cycle %4")
                    .arg(static_cast<int>(placement))
                    .arg(local.x())
                    .arg(local.y())
                    .arg(cycle)));
      }
      macPostClick(body);
      ++expectedOptionClicks;
      QTRY_COMPARE(optionClicked.count(), expectedOptionClicks);
      QCOMPARE(clicked.count(), expectedUnderlyingClicks);
    }
    surface.hide();
    surface.releaseTopLevelToolResources();
    syncTopLevelToolTransientParent(&surface, &host);
  }
}
#endif

void QtToolPopupTest::popupSurfacePreservesAntialiasedEdges() {
#if defined(Q_OS_MACOS)
  using namespace adqt::widgets::detail;
  OverlayPopupSurface surface;
  surface.setWindowFlags(overlayPopupSurfaceWindowFlags(adqt::widgets::adQtToolWindowFlags()));
  surface.setAttribute(Qt::WA_TranslucentBackground);
  OverlayPopupSurfaceStyle style;
  style.background = Qt::white;
  style.borderColor = Qt::black;
  style.metrics.borderRadius = 12;
  surface.setSurfaceStyle(style);
  surface.resize(240, 120);
  surface.show();
  const auto verifyRendering = [&surface]() {
    for (const qreal dpr : {1.0, 1.5, 2.0}) {
      const auto render = [&surface, dpr](QWidget::RenderFlags flags) {
        QImage image(QSize(qRound(surface.width() * dpr), qRound(surface.height() * dpr)),
                     QImage::Format_ARGB32_Premultiplied);
        image.setDevicePixelRatio(dpr);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        surface.render(&painter, QPoint(), QRegion(), flags);
        return image;
      };
      const QImage expected = render(QWidget::DrawChildren | QWidget::IgnoreMask);
      const QImage actual = render(QWidget::DrawChildren);
      int blendedPixels = 0;
      for (int y = 0; y < expected.height(); ++y) {
        for (int x = 0; x < expected.width(); ++x) {
          const int alpha = qAlpha(expected.pixel(x, y));
          blendedPixels += alpha > 0 && alpha < 255;
        }
      }
      if (surface.arrowVisible() || surface.surfaceStyle().metrics.borderRadius > 0) {
        QVERIFY(blendedPixels > 0);
      }
      QVERIFY2(
          actual == expected,
          qPrintable(
              QStringLiteral("native surface clipping loses painted edges at DPR %1").arg(dpr)));
    }
  };
  for (const auto placement : {OverlayPopupPlacement::Top, OverlayPopupPlacement::Bottom,
                               OverlayPopupPlacement::Left, OverlayPopupPlacement::Right}) {
    surface.setPlacement(placement);
    for (const qreal center : {42.0, 83.5}) {
      surface.setArrowCenter(center);
      for (const int borderWidth : {0, 1, 3}) {
        style.metrics.borderWidth = borderWidth;
        style.arrowBackground = QColor(230, 240, 255);
        style.arrowBorderColor = QColor(30, 60, 90);
        surface.setSurfaceStyle(style);
        verifyRendering();
      }
    }
    surface.resize(surface.width() + 10, surface.height() + 10);
    verifyRendering();
  }
  surface.setArrowVisible(false);
  verifyRendering();
  style.metrics.borderRadius = 0;
  surface.setSurfaceStyle(style);
  verifyRendering();
  surface.hide();
  surface.releaseTopLevelToolResources();
  surface.setArrowVisible(true);
  surface.show();
  verifyRendering();
  QWidget parent;
  parent.resize(500, 300);
  surface.hide();
  surface.setParent(&parent);
  parent.show();
  surface.show();
  verifyRendering();
  surface.hide();
  surface.setParent(nullptr, overlayPopupSurfaceWindowFlags(adqt::widgets::adQtToolWindowFlags()));
  surface.show();
  verifyRendering();
#endif
}

void QtToolPopupTest::popupHoverShapeTracksPaintedSurface() {
#if defined(Q_OS_MACOS)
  using namespace adqt::widgets::detail;
  OverlayPopupSurface surface;
  surface.setWindowFlags(overlayPopupSurfaceWindowFlags(adqt::widgets::adQtToolWindowFlags()));
  surface.setAttribute(Qt::WA_TranslucentBackground);
  OverlayPopupSurfaceStyle style;
  style.background = Qt::white;
  style.metrics.borderRadius = 12;
  surface.setSurfaceStyle(style);
  surface.resize(240, 120);
  const auto verifyShape = [&surface]() {
    QImage image(surface.size(), QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    surface.render(&painter, QPoint(), QRegion(), QWidget::DrawChildren);
    painter.end();
    QVERIFY(surface.containsInteractiveLocalPos(surface.bodyWidget()->geometry().center()));
    QCOMPARE(surface.shadowMargins(), QMargins());
    // Sample away from rasterized edges: input must follow the bubble and arrow,
    // never the surrounding painted-shadow frame.
    for (int y = 2; y < surface.height(); y += 5) {
      for (int x = 2; x < surface.width(); x += 5) {
        const QPoint point(x, y);
        const bool inside = surface.containsInteractiveLocalPos(point);
        bool awayFromEdge = true;
        for (int dy = -2; dy <= 2; ++dy) {
          for (int dx = -2; dx <= 2; ++dx) {
            awayFromEdge &= inside == surface.containsInteractiveLocalPos(point + QPoint(dx, dy));
          }
        }
        if (awayFromEdge) {
          QVERIFY2((qAlpha(image.pixel(point)) > 0) == inside,
                   qPrintable(QStringLiteral("shape mismatch at %1,%2").arg(x).arg(y)));
        }
      }
    }
  };
  surface.show();
  QCoreApplication::processEvents();
  verifyShape();
  for (auto placement : {OverlayPopupPlacement::Bottom, OverlayPopupPlacement::Left,
                         OverlayPopupPlacement::Right, OverlayPopupPlacement::Top}) {
    surface.setPlacement(placement);
    surface.setArrowCenter(42);
    verifyShape();
    surface.resize(surface.width() + 20, surface.height() + 10);
    verifyShape();
  }
  surface.setArrowVisible(false);
  verifyShape();
  style.metrics.borderRadius = 0;
  surface.setSurfaceStyle(style);
  verifyShape();
  surface.hide();
  surface.releaseTopLevelToolResources();
  surface.setArrowVisible(true);
  surface.show();
  QCoreApplication::processEvents();
  verifyShape();
  QWidget parent;
  parent.resize(500, 300);
  surface.hide();
  surface.setParent(&parent);
  parent.show();
  surface.show();
  QCoreApplication::processEvents();
  QVERIFY(surface.mask().isEmpty());
  surface.setParent(nullptr, overlayPopupSurfaceWindowFlags(adqt::widgets::adQtToolWindowFlags()));
  surface.show();
  QCoreApplication::processEvents();
  verifyShape();
#endif
}

void QtToolPopupTest::shortcutTooltipAdaptsToWidth() {
  QWidget host;
  host.resize(560, 360);
  QPushButton target(&host);
  target.setGeometry(200, 170, 100, 32);
  host.show();
  QCoreApplication::processEvents();
  AdTooltip tooltip;
  tooltip.setActivationMode(AdTooltip::ActivationMode::Manual);
  tooltip.setTargetWidget(&target);
  // The offscreen plugin can use a square fallback glyph for every character.
  AdTooltip::ComponentTokens tokens;
  tokens.popupMaximumWidth = 440;
  tooltip.setComponentTokens(tokens);
  tooltip.setText(QStringLiteral("Copy"));
  tooltip.setShortcutText(QStringLiteral("Ctrl+C / Enter"));
  tooltip.show();
  QVERIFY(tooltip.isVisible());
  auto* body = host.findChild<QWidget*>(QStringLiteral("adtooltip-popup"));
  QVERIFY(body);
  auto* badge = body->findChild<QLabel*>(QStringLiteral("adtooltip-shortcut"));
  QVERIFY(badge && badge->isVisible());
  QCOMPARE(badge->text(), tooltip.shortcutText());
  QCOMPARE(body->accessibleName(), QStringLiteral("Copy (Ctrl+C / Enter)"));
  QVERIFY(!tooltip.arrowVisible());
  auto* title = body->findChild<QLabel*>();
  QVERIFY(title && title != badge);
  QVERIFY(badge->geometry().left() > title->geometry().right());
  tokens.popupMaximumWidth = 250;
  tooltip.setComponentTokens(tokens);
  tooltip.setText(QStringLiteral("Copy the selected image to the clipboard"));
  QCoreApplication::processEvents();
  QVERIFY(badge->geometry().top() > title->geometry().bottom());
  QCOMPARE(badge->text(), tooltip.shortcutText());
  QVERIFY(body->rect().contains(badge->geometry()));
  tooltip.setShortcutText(QStringLiteral("   "));
  QVERIFY(!badge->isVisible());
  QVERIFY(tooltip.arrowVisible());
  QCOMPARE(body->accessibleName(), tooltip.text());
}

void QtToolPopupTest::longShortcutBadgePreservesKeys() {
  QWidget host;
  host.resize(580, 480);
  QPushButton target(&host);
  target.setGeometry(230, 370, 100, 32);
  host.show();
  QCoreApplication::processEvents();
  AdTooltip tip;
  tip.setActivationMode(AdTooltip::ActivationMode::Manual);
  tip.setTargetWidget(&target);
  const QString keys = QStringLiteral("Ctrl+Alt+Shift+F11 / Ctrl+Alt+Shift+F12");
  tip.setContent({QStringLiteral("Reset"), keys});
  AdTooltip::ComponentTokens tokens;
  tokens.popupMaximumWidth = 180;
  tip.setComponentTokens(tokens);
  tip.show();
  auto* body = host.findChild<QWidget*>(QStringLiteral("adtooltip-popup"));
  QVERIFY(body && tip.isVisible());
  auto* badge = body->findChild<QLabel*>(QStringLiteral("adtooltip-shortcut"));
  QVERIFY(badge && badge->isVisible());
  auto* title = body->findChild<QLabel*>();
  QVERIFY(title && title != badge);
  const auto checkWrapped = [&] {
    QCOMPARE(badge->text(), tip.shortcutText());
    QCOMPARE(badge->accessibleName(), tip.shortcutText());
    QCOMPARE(body->accessibleName(), QStringLiteral("Reset (%1)").arg(tip.shortcutText()));
    QCOMPARE(target.accessibleDescription(), body->accessibleName());
    QVERIFY(body->width() <= *tokens.popupMaximumWidth);
    QVERIFY(body->rect().contains(badge->geometry()));
    QVERIFY(badge->height() >= 2 * badge->fontMetrics().height());
    QVERIFY(badge->geometry().top() > title->geometry().bottom());
  };
  checkWrapped();
  const int wrappedHeight = badge->height();
  tokens.popupMaximumWidth = 100;
  tip.setComponentTokens(tokens);
  tip.setShortcutText(QStringLiteral("Ctrl+Alt+Shift+PageDown"));
  checkWrapped();
  tip.setShortcutText(QStringLiteral("F2"));
  QCOMPARE(badge->text(), QStringLiteral("F2"));
  QVERIFY(badge->height() < wrappedHeight);
  QVERIFY(body->rect().contains(badge->geometry()));

  // Leave room for any one key but no pair. Splitting key names in the middle
  // would squeeze this chord onto two lines.
  const int lineHeight = badge->height();
  tokens.popupMaximumWidth = 440;
  tip.setComponentTokens(tokens);
  tip.setShortcutText(QStringLiteral("Ctrl+Shift+Home"));
  const auto margins = body->layout()->contentsMargins();
  const auto fm = badge->fontMetrics();
  const int padding = badge->width() - fm.horizontalAdvance(tip.shortcutText());
  const int pairWidth = std::min(fm.horizontalAdvance(QStringLiteral("Ctrl+Shift+")),
                                 fm.horizontalAdvance(QStringLiteral("Shift+Home")));
  tokens.popupMaximumWidth = margins.left() + margins.right() + padding + pairWidth - 4;
  tip.setComponentTokens(tokens);
  checkWrapped();
  QVERIFY(badge->height() >= 3 * lineHeight);
}

void QtToolPopupTest::toolbarTooltipKeepsShapeWhenShortcutChanges() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QWidget toolbar(&host);
  toolbar.setGeometry(10, 20, 120, 40);
  AdTooltip::useToolbarStyle(&toolbar);
  QPushButton action(&toolbar), other(&host);
  other.setGeometry(150, 20, 100, 32);
  AdTooltip::setWidgetContent(&action, {QStringLiteral("Arrow"), QStringLiteral("2")});
  other.setToolTip(QStringLiteral("Other"));
  host.show();
  QCoreApplication::processEvents();
  requestHelp(action, action.rect().center());
  auto* tip = visibleTooltip();
  QVERIFY(tip && tip->targetWidget() == &action);
  auto* surface = visibleTooltipSurface();
  QVERIFY(surface && !surface->arrowVisible());
  auto* body = surface->bodyWidget();
  auto* badge = body->findChild<QLabel*>(QStringLiteral("adtooltip-shortcut"));
  QVERIFY(badge && badge->isVisible());
  const int radius = surface->surfaceStyle().metrics.borderRadius;
  const int height = body->minimumHeight();
  const int leading = body->layout()->contentsMargins().left();
  QCOMPARE(radius, height / 2);
  QSignalSpy arrowChanges(tip, &AdTooltip::arrowVisibleChanged);
  AdTooltip::setWidgetContent(&action, {QStringLiteral("Arrow"), QStringLiteral("F2")});
  QCOMPARE(badge->text(), QStringLiteral("F2"));
  AdTooltip::setWidgetContent(&action, {QStringLiteral("Arrow"), {}});
  QVERIFY(!badge->isVisible() && !surface->arrowVisible());
  QCOMPARE(arrowChanges.count(), 0);
  QCOMPARE(surface->surfaceStyle().metrics.borderRadius, radius);
  QCOMPARE(body->minimumHeight(), height);
  QCOMPARE(body->layout()->contentsMargins().left(), leading);
  QCOMPARE(body->layout()->contentsMargins().right(), leading);
  QCOMPARE(body->layout()->spacing(), 0);
  auto* label = body->findChild<QLabel*>();
  QVERIFY(label && label->text() == action.toolTip());
  QCOMPARE(label->alignment(), Qt::AlignCenter);
  QCOMPARE(body->accessibleName(), QStringLiteral("Arrow"));
  action.setToolTip(QStringLiteral("Sequence number (scroll to adjust)"));
  QCOMPARE(tip->text(), action.toolTip());
  QVERIFY(tip->shortcutText().isEmpty() && !tip->arrowVisible());
  requestHelp(other, other.rect().center());
  QVERIFY(tip->isVisible() && tip->targetWidget() == &other && tip->arrowVisible());
  QVERIFY(visibleTooltipSurface() && visibleTooltipSurface()->arrowVisible());
}

void QtToolPopupTest::openTooltipFollowsToolbarStyle() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QWidget toolbar(&host);
  toolbar.setGeometry(10, 20, 120, 40);
  QPushButton action(&toolbar);
  action.setToolTip(QStringLiteral("Color"));
  host.show();
  QCoreApplication::processEvents();
  requestHelp(action, action.rect().center());
  auto* tip = visibleTooltip();
  auto* surface = visibleTooltipSurface();
  QVERIFY(tip && surface && tip->arrowVisible() && surface->arrowVisible());
  QSignalSpy arrows(tip, &AdTooltip::arrowVisibleChanged);
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);
  AdTooltip::useToolbarStyle(&toolbar);
  AdTooltip::useToolbarStyle(&toolbar);
  QVERIFY(!tip->arrowVisible() && !surface->arrowVisible());
  QCOMPARE(surface->surfaceStyle().metrics.borderRadius,
           surface->bodyWidget()->minimumHeight() / 2);
  QCOMPARE(arrows.count(), 1);
  QCOMPARE(arrows.at(0).at(0).toBool(), false);
  QCOMPARE(visibility.count(), 0);
  action.setToolTip({});

  QWidget other(&host);
  other.setGeometry(150, 20, 110, 40);
  other.show();
  AdTooltip manual;
  manual.setActivationMode(AdTooltip::ActivationMode::Manual);
  manual.setTargetWidget(&other);
  manual.setText(QStringLiteral("Manual"));
  manual.setArrowVisible(true);
  manual.show();
  QSignalSpy overrides(&manual, &AdTooltip::arrowVisibleChanged);
  AdTooltip::useToolbarStyle(&other);
  auto* local = host.findChild<adqt::widgets::detail::OverlayPopupSurface*>();
  QVERIFY(local && local->isVisible() && local->arrowVisible() && manual.arrowVisible());
  QCOMPARE(local->surfaceStyle().metrics.borderRadius, local->bodyWidget()->minimumHeight() / 2);
  QCOMPARE(overrides.count(), 0);
}

void QtToolPopupTest::closedTooltipFollowsToolbarStyle() {
  QWidget host;
  QWidget toolbar(&host), unrelated(&host);
  QPushButton button(&toolbar);
  AdTooltip tip;
  tip.setActivationMode(AdTooltip::ActivationMode::Manual);
  tip.setTargetWidget(&button);
  tip.setText(QStringLiteral("Color"));
  QSignalSpy arrows(&tip, &AdTooltip::arrowVisibleChanged);
  QSignalSpy visibility(&tip, &AdTooltip::visibleChanged);
  AdTooltip::useToolbarStyle(&toolbar);
  AdTooltip::useToolbarStyle(&toolbar);
  AdTooltip::useToolbarStyle(&unrelated);
  QVERIFY(!tip.arrowVisible());
  QCOMPARE(arrows.size(), 1);
  QCOMPARE(arrows.first().first().toBool(), false);
  QVERIFY(!host.findChild<adqt::widgets::detail::OverlayPopupSurface*>());

  host.show();
  tip.show();
  QVERIFY(tip.isVisible());
  tip.hide();
  QCOMPARE(arrows.size(), 1);
  visibility.clear();
  tip.setShortcutText(QStringLiteral("F2"));
  button.setParent(&host);
  QCOMPARE(arrows.size(), 1);
  tip.setShortcutText({});
  QVERIFY(tip.arrowVisible());
  QCOMPARE(arrows.size(), 2);
  QCOMPARE(arrows.last().first().toBool(), true);
  tip.setArrowVisible(true);
  button.setParent(&toolbar);
  QVERIFY(tip.arrowVisible());
  QCOMPARE(arrows.size(), 2);
  QCOMPARE(visibility.size(), 0);
}

void QtToolPopupTest::toolbarTooltipFollowsNestedPopups() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  host.resize(600, 460);
  host.move(QApplication::primaryScreen()->availableGeometry().center() - host.rect().center());
  QPushButton toolbar(&host), other(&host);
  toolbar.move(140, 320);
  other.move(320, 320);
  AdTooltip::useToolbarStyle(&toolbar);
  QWidget separateWindow(&toolbar, Qt::Tool);
  separateWindow.show();
  AdTooltip::showText(&separateWindow, QStringLiteral("Separate"));
  QVERIFY(visibleTooltipSurface() && visibleTooltipSurface()->arrowVisible());
  separateWindow.hide();
  AdPopover outer;
  outer.setVisibilityPolicy(AdPopover::VisibilityPolicy::Manual);
  auto* innerTrigger = new QPushButton(QStringLiteral("Options"));
  outer.setContentWidget(innerTrigger);
  AdPopover inner;
  inner.setVisibilityPolicy(AdPopover::VisibilityPolicy::Manual);
  inner.setSourceWidget(innerTrigger);
  inner.setContentFactory([] { return new QPushButton(QStringLiteral("Color")); });
  host.show();
  QCoreApplication::processEvents();
  using Layer = AdPopover::PopupLayerMode;
  for (auto parentLayer : {Layer::QtTool, Layer::InWindow}) {
    outer.setPopupLayerMode(parentLayer);
    for (auto childLayer : {Layer::QtTool, Layer::InWindow}) {
      inner.setPopupLayerMode(childLayer);
      for (auto* trigger : {&toolbar, &other, &toolbar}) {
        outer.setSourceWidget(trigger);
        outer.show();
        inner.show();
        QCoreApplication::processEvents();
        auto* option = inner.contentWidget();
        QVERIFY(option && option->isVisible());
        AdTooltip::showText(option, QStringLiteral("Color"));
        auto* tip = visibleTooltip();
        QVERIFY(tip && tip->targetWidget() == option && tip->shortcutText().isEmpty());
        QVERIFY(visibleTooltipSurface());
        QCOMPARE(visibleTooltipSurface()->arrowVisible(), trigger == &other);
        QCOMPARE(tip->arrowVisible(), trigger == &other);
        inner.hide();
        outer.hide();
        QVERIFY(!visibleTooltip());
      }
    }
  }

  // A fixed geometry anchor must not obscure a change in the logical trigger.
  outer.setAnchorWidget(&other);
  outer.show();
  AdTooltip::showText(innerTrigger, QStringLiteral("Options"));
  auto* tip = visibleTooltip();
  auto* surface = visibleTooltipSurface();
  QVERIFY(tip && surface && !surface->arrowVisible());
  QSignalSpy arrows(tip, &AdTooltip::arrowVisibleChanged);
  outer.setSourceWidget(&other);
  QVERIFY(tip->isVisible() && surface->arrowVisible());
  outer.setSourceWidget(&toolbar);
  QVERIFY(tip->isVisible() && !surface->arrowVisible());
  QCOMPARE(arrows.count(), 2);
}

void QtToolPopupTest::toolbarTooltipFollowsReparentedTrigger() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  host.resize(600, 460);
  QWidget toolbar(&host), container(&host), trigger(&container), anchor(&host);
  anchor.setGeometry(240, 320, 100, 32);
  AdTooltip::useToolbarStyle(&toolbar);
  AdPopover popup;
  popup.setVisibilityPolicy(AdPopover::VisibilityPolicy::Manual);
  popup.setPopupLayerMode(AdPopover::PopupLayerMode::InWindow);
  popup.setAnchorWidget(&anchor);
  popup.setSourceWidget(&trigger);
  auto* option = new QPushButton(QStringLiteral("Options"));
  popup.setContentWidget(option);
  host.show();
  popup.show();
  QCoreApplication::processEvents();
  AdTooltip::showText(option, QStringLiteral("Color"));
  auto* tip = visibleTooltip();
  auto* surface = visibleTooltipSurface();
  QVERIFY(tip && surface && surface->arrowVisible());
  QSignalSpy arrows(tip, &AdTooltip::arrowVisibleChanged);
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);

  // The trigger and anchor stay the same even when the entire group moves.
  container.setParent(&toolbar);
  container.show();
  QVERIFY(!tip->arrowVisible() && !surface->arrowVisible());
  QCOMPARE(arrows.size(), 1);
  trigger.setParent(&host);
  trigger.show();
  QVERIFY(tip->arrowVisible() && surface->arrowVisible());
  QCOMPARE(arrows.size(), 2);
  container.setParent(&host);
  container.show();
  QCOMPARE(arrows.size(), 2);
  QCOMPARE(visibility.size(), 0);

  // A retained popup suspends its trigger link while it is hidden. A closed
  // tooltip on the same option must follow that link when the popup reopens.
  AdTooltip closed;
  closed.setAnchorWidget(option);
  QSignalSpy closedArrows(&closed, &AdTooltip::arrowVisibleChanged);
  trigger.setParent(&toolbar);
  trigger.show();
  QVERIFY(!closed.arrowVisible());
  popup.hide();
  QVERIFY(closed.arrowVisible());
  popup.show();
  QVERIFY(!closed.arrowVisible());
  QCOMPARE(closedArrows.size(), 3);
}

void QtToolPopupTest::toolbarTooltipFollowsSelect() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  host.resize(460, 320);
  AdSelect select(&host);
  select.setGeometry(40, 50, 220, 32);
  select.setOptions({makeOption(QStringLiteral("one"), QStringLiteral("One"))});
  AdTooltip::useToolbarStyle(&select);
  host.show();
  QCoreApplication::processEvents();
  for (auto layer : {AdSelect::PopupLayerMode::InWindow, AdSelect::PopupLayerMode::QtTool}) {
    select.setPopupLayerMode(layer);
    select.showPopup();
    QCoreApplication::processEvents();
    auto* view = select.view();
    QVERIFY(view && view->isVisible());
    AdTooltip::showText(view->viewport(), QStringLiteral("One"));
    QVERIFY(visibleTooltipSurface() && !visibleTooltipSurface()->arrowVisible());
    select.hidePopup();
    QVERIFY(!visibleTooltip());
  }
}

void QtToolPopupTest::menuTooltipFollowsAction() {
  AdTooltip::installApplicationTooltips();
  QMenu menu;
  menu.setToolTipsVisible(true);
  AdTooltip::useToolbarStyle(&menu);
  auto* plain = menu.addAction(QStringLiteral("&Copy"));
  auto* action = menu.addAction(QStringLiteral("Save"));
  action->setToolTip(QStringLiteral("Save as file"));
  auto* other = menu.addAction(QStringLiteral("Open"));
  other->setToolTip(QStringLiteral("Open a file"));
  menu.popup(QPoint(100, 100));
  QCoreApplication::processEvents();
  requestHelp(menu, menu.actionGeometry(plain).center());
  QVERIFY(!visibleTooltip());
  requestHelp(menu, menu.actionGeometry(action).center());
  auto* tip = visibleTooltip();
  QVERIFY(tip && tip->targetWidget() == &menu);
  QCOMPARE(tip->text(), action->toolTip());
  QCOMPARE(tip->anchorRect(), menu.actionGeometry(action));
  QVERIFY(visibleTooltipSurface() && !visibleTooltipSurface()->arrowVisible());
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);
  action->setToolTip(QStringLiteral("Save a copy"));
  QCOMPARE(tip->text(), action->toolTip());
  other->setToolTip(QStringLiteral("Open another file"));
  QCOMPARE(tip->text(), action->toolTip());
  QCOMPARE(visibility.size(), 0);
  requestHelp(menu, menu.actionGeometry(other).center());
  QCOMPARE(tip->text(), other->toolTip());
  QCOMPARE(tip->anchorRect(), menu.actionGeometry(other));
  other->setToolTip({});
  QVERIFY(!visibleTooltip());
  requestHelp(menu, menu.actionGeometry(action).center());
  QVERIFY(tip->isVisible());
  menu.removeAction(action);
  QVERIFY(!visibleTooltip());
  menu.addAction(action);
  requestHelp(menu, menu.actionGeometry(action).center());
  QVERIFY(tip->isVisible());
  menu.hide();
  QVERIFY(!visibleTooltip());
  menu.setToolTipsVisible(false);
  menu.popup(QPoint(100, 100));
  QCoreApplication::processEvents();
  requestHelp(menu, menu.actionGeometry(action).center());
  QVERIFY(!visibleTooltip());
}

void QtToolPopupTest::menuTooltipFollowsTranslationAndLayout() {
  class Menu final : public QMenu {
   public:
    QAction* save = addAction(QStringLiteral("Save"));

   protected:
    void changeEvent(QEvent* event) override {
      QMenu::changeEvent(event);
      if (event->type() == QEvent::LanguageChange) save->setToolTip(QStringLiteral("Save a copy"));
    }
  };

  AdTooltip::installApplicationTooltips();
  Menu menu;
  menu.setToolTipsVisible(true);
  menu.save->setToolTip(QStringLiteral("Save as file"));
  menu.popup(QPoint(100, 100));
  QCoreApplication::processEvents();
  requestHelp(menu, menu.actionGeometry(menu.save).center());
  auto* tip = visibleTooltip();
  QVERIFY(tip);
  QEvent languageChange(QEvent::LanguageChange);
  QApplication::sendEvent(&menu, &languageChange);
  QCoreApplication::processEvents();
  QVERIFY(tip->isVisible());
  QCOMPARE(tip->text(), QStringLiteral("Save a copy"));

  const QRect previous = tip->anchorRect();
  menu.insertAction(menu.save, new QAction(QStringLiteral("Open"), &menu));
  QCoreApplication::processEvents();
  QVERIFY(menu.actionGeometry(menu.save) != previous);
  QVERIFY(!visibleTooltip());

  AdTooltip::showText(&menu, QStringLiteral("Menu help"));
  menu.removeAction(menu.save);
  QCoreApplication::processEvents();
  QVERIFY(tip->isVisible());
  QCOMPARE(tip->text(), QStringLiteral("Menu help"));
}

void QtToolPopupTest::pendingMenuTooltipFollowsAction() {
  AdTooltip::installApplicationTooltips();
  TooltipDelayStyle style;
  QMenu menu;
  menu.setStyle(&style);
  menu.setToolTipsVisible(true);
  auto* action = menu.addAction(QStringLiteral("Save"));
  action->setToolTip(QStringLiteral("Save as file"));
  menu.addAction(QStringLiteral("Close"));
  menu.popup(QPoint(100, 100));
  QCoreApplication::processEvents();

  // Force an existing wake timer to fire without waiting for a platform delay.
  AdTooltip::setHoverGroupDelay(&menu, AdTooltip::HoverDelay::Normal);
  const auto enterAction = [&] {
    const QPoint pos = menu.actionGeometry(action).center();
    QEnterEvent event(pos, pos, menu.mapToGlobal(pos));
    QApplication::sendEvent(&menu, &event);
  };
  enterAction();
  QVERIFY(!visibleTooltip());
  action->setToolTip(QStringLiteral("Save a copy"));
  AdTooltip::setHoverGroupDelay(&menu, AdTooltip::HoverDelay::Immediate);
  auto* tip = visibleTooltip();
  QVERIFY(tip && tip->text() == action->toolTip());
  AdTooltip::resetHoverGroup(&menu);
  AdTooltip::setHoverGroupDelay(&menu, AdTooltip::HoverDelay::Normal);
  enterAction();
  delete action;
  AdTooltip::setHoverGroupDelay(&menu, AdTooltip::HoverDelay::Immediate);
  QVERIFY(!visibleTooltip());
}

void QtToolPopupTest::itemTooltipFollowsViewportRegion() {
  AdTooltip::installApplicationTooltips();
  QListWidget list;
  list.resize(260, 120);
  list.addItems({QStringLiteral("First"), QStringLiteral("Second")});
  list.item(0)->setToolTip(QStringLiteral("First item"));
  list.item(1)->setToolTip(QStringLiteral("Second item"));
  list.show();
  QCoreApplication::processEvents();

  const auto help = [&](int row) {
    const QPoint pos = list.visualItemRect(list.item(row)).center();
    QHelpEvent request(QEvent::ToolTip, pos, list.viewport()->mapToGlobal(pos));
    QApplication::sendEvent(list.viewport(), &request);
    QVERIFY(request.isAccepted());
  };
  help(0);
  auto* tip = visibleTooltip();
  QVERIFY(tip);
  QCOMPARE(tip->targetWidget(), list.viewport());
  QCOMPARE(tip->text(), list.item(0)->toolTip());
  QCOMPARE(tip->anchorRect(), list.visualItemRect(list.item(0)));
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);
  list.viewport()->setToolTip(QStringLiteral("List help"));
  QCOMPARE(tip->text(), list.item(0)->toolTip());
  help(1);
  QCOMPARE(tip->text(), list.item(1)->toolTip());
  QCOMPARE(tip->anchorRect(), list.visualItemRect(list.item(1)));
  QCOMPARE(visibility.count(), 0);
}

void QtToolPopupTest::visibleTooltipReparentsPopupInteraction() {
  QWidget host;
  host.resize(400, 160);
  host.move(QApplication::primaryScreen()->availableGeometry().center() - host.rect().center());
  QPushButton first(&host), second(&host);
  first.setGeometry(20, 64, 100, 32);
  second.setGeometry(240, 64, 100, 32);
  host.show();
  QCoreApplication::processEvents();
  AdPopover menu;
  menu.setSourceWidget(&first);
  menu.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  menu.setPlacement(AdPopover::Placement::Top);
  auto* content = new QWidget;
  content->setFixedSize(120, 50);
  menu.setContentWidget(content);
  menu.show();
  AdTooltip tip;
  tip.setActivationMode(AdTooltip::ActivationMode::Manual);
  tip.setLayerMode(AdTooltip::LayerMode::TopLevelTransient);
  tip.setPlacement(AdTooltip::Placement::Bottom);
  tip.setTargetWidget(&first);
  tip.setText(QStringLiteral("Help"));
  tip.show();
  QVERIFY(menu.isVisible() && tip.isVisible());
  QSignalSpy visibility(&tip, &AdTooltip::visibleChanged);
  tip.setTargetWidget(&second);
  QVERIFY(!menu.isVisible());
  QVERIFY(tip.isVisible());
  QCOMPARE(visibility.count(), 0);
}

void QtToolPopupTest::warmGroupReusesTooltipSurface() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  host.resize(300, 80);
  QPushButton copy(&host), save(&host);
  copy.setGeometry(0, 0, 100, 32);
  save.setGeometry(120, 0, 100, 32);
  AdTooltip::setWidgetContent(&copy, {QStringLiteral("Copy"), QStringLiteral("Ctrl+C")});
  save.setToolTip(QStringLiteral("Save"));
  host.show();
  QCoreApplication::processEvents();
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(copy);
  auto* tip = visibleTooltip();
  QVERIFY(tip);
  QPointer<QWidget> surface = findSurface(QStringLiteral("adtooltip-surface"), true);
  QVERIFY(surface);
  QPointer<QWindow> handle = surface->windowHandle();
  QVERIFY(handle);
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);
  QWidget* targetWhenTextChanged = nullptr;
  const auto connection = connect(tip, &AdTooltip::textChanged, &host,
                                  [&] { targetWhenTextChanged = tip->targetWidget(); });
  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(&copy, &leave);
  AdTooltip::resetSyncPopupGeometryCountersForTesting();
  enterWidget(save);
  disconnect(connection);
  QCOMPARE(visibility.count(), 0);
  QCOMPARE(targetWhenTextChanged, &save);
  QCOMPARE(tip->anchorWidget(), &save);
  QCOMPARE(tip->text(), save.toolTip());
  QVERIFY(tip->shortcutText().isEmpty());
  QVERIFY(surface && surface->isVisible() && handle && surface->windowHandle() == handle);
  // One prepare pass measures before and after showing the surface.
  QVERIFY(AdTooltip::syncPopupGeometryCallCountForTesting() <= 2);
}

void QtToolPopupTest::liveTooltipContentTracksPresentationChanges() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QPushButton button(&host);
  button.setGeometry(10, 10, 100, 32);
  const AdTooltip::Content copy{QStringLiteral("Copy"), QStringLiteral("Ctrl+C")};
  AdTooltip::setWidgetContent(&button, copy);
  host.show();
  QCoreApplication::processEvents();
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(button);
  auto* tip = visibleTooltip();
  QVERIFY(tip);
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);
  AdTooltip::resetSyncPopupGeometryCountersForTesting();
  AdTooltip::setWidgetContent(&button, copy);
  QCOMPARE(AdTooltip::syncPopupGeometryCallCountForTesting(), 0);
  AdTooltip::setWidgetContent(&button, {copy.displayText(), {}});
  QCOMPARE(tip->text(), copy.displayText());
  QVERIFY(tip->shortcutText().isEmpty());
  AdTooltip::setWidgetContent(&button, copy);
  QCOMPARE(tip->text(), copy.text);
  QCOMPARE(tip->shortcutText(), copy.shortcut);
  QCOMPARE(visibility.count(), 0);

  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(&button, &leave);
  AdTooltip::setWidgetContent(&button, {copy.text, QStringLiteral("Ctrl+Insert")});
  QTRY_VERIFY_WITH_TIMEOUT(!tip->isVisible(), 1000);
}

void QtToolPopupTest::guardedHoverWaitsForVisibleTooltip() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QPushButton first(&host), second(&host);
  first.setGeometry(10, 10, 100, 32);
  second.setGeometry(150, 10, 100, 32);
  first.setToolTip(QStringLiteral("Pause"));
  second.setToolTip(QStringLiteral("Stop"));
  host.show();
  QCoreApplication::processEvents();

  bool allow = false;
  auto guard =
      std::make_unique<adqt::widgets::AdPopupSurfaceGuard>(&host, [&](QWidget*) { return allow; });
  QSignalSpy requests(guard.get(), &adqt::widgets::AdPopupSurfaceGuard::surfaceRequested);
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(first);
  QCOMPARE(requests.size(), 1);
  QVERIFY(!visibleTooltip());
  AdTooltip::setWidgetContent(&first, {QStringLiteral("Resume"), QStringLiteral("F8")});
  enterWidget(first);
  guard->refresh();
  QCOMPARE(requests.size(), 1);
  QVERIFY(!visibleTooltip());
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Normal);
  allow = true;
  guard->refresh();
  auto* tip = visibleTooltip();
  QVERIFY(tip);
  QCOMPARE(tip->targetWidget(), &first);
  QCOMPARE(tip->text(), QStringLiteral("Resume"));
  QCOMPARE(tip->shortcutText(), QStringLiteral("F8"));

  // The delayed show warms this group just like a synchronous show.
  enterWidget(second);
  QVERIFY(tip->isVisible());
  QCOMPARE(tip->targetWidget(), &second);
  QCOMPARE(requests.size(), 1);

  // Recording can stop while the current surface is waiting for a new filter.
  allow = false;
  guard->refresh();
  QVERIFY(!tip->isVisible());
  guard.reset();
  QVERIFY(!tip->targetWidget());
  QVERIFY(!adqt::widgets::detail::popupInteractionActive(&host));
  QCoreApplication::processEvents();
  QVERIFY(!visibleTooltip());
  second.setToolTip(QStringLiteral("Finish"));
  enterWidget(second);
  QVERIFY(tip->isVisible());
  QCOMPARE(tip->targetWidget(), &second);
  QCOMPARE(tip->text(), second.toolTip());
}

void QtToolPopupTest::guardedPopupTooltipExpiresAfterApproval() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QPushButton trigger(&host);
  host.show();
  QCoreApplication::processEvents();
  AdPopover popup;
  popup.setSourceWidget(&trigger);
  popup.setTriggers({});
  popup.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  auto* option = new QPushButton(QStringLiteral("Rectangle"));
  option->setToolTip(QStringLiteral("Draw rectangle"));
  option->setToolTipDuration(1);
  popup.setContentWidget(option);
  bool allowParent = false;
  bool allowTooltip = false;
  adqt::widgets::AdPopupSurfaceGuard guard(&host, [&](QWidget* surface) {
    return surface == popup.surfaceWidget() ? allowParent : allowTooltip;
  });
  popup.show();
  QVERIFY(!option->isVisible());
  allowParent = true;
  guard.refresh();
  QCoreApplication::processEvents();
  QVERIFY(option->isVisible());

  const QPoint center = option->rect().center();
  QHelpEvent help(QEvent::ToolTip, center, option->mapToGlobal(center));
  QApplication::sendEvent(option, &help);
  QVERIFY(help.isAccepted());
  const AdTooltip::Content updated{QStringLiteral("Draw square"), QStringLiteral("Shift")};
  AdTooltip::setWidgetContent(option, updated);
  QTest::qWait(20);  // Longer than the requested display duration.
  QVERIFY(!visibleTooltip());
  allowTooltip = true;
  guard.refresh();
  auto* tip = visibleTooltip();
  QVERIFY(tip && tip->targetWidget() == option);
  QCOMPARE(tip->anchorWidget(), popup.surfaceWidget());
  QCOMPARE(tip->text(), updated.text);
  QCOMPARE(tip->shortcutText(), updated.shortcut);
  QTRY_VERIFY_WITH_TIMEOUT(!tip->isVisible(), 1000);
  QVERIFY(option->isVisible());

  allowTooltip = false;
  QApplication::sendEvent(option, &help);
  QCOMPARE(tip->targetWidget(), option);
  option->setToolTip({});
  QVERIFY(!tip->targetWidget());
  allowTooltip = true;
  guard.refresh();
  QVERIFY(!visibleTooltip());
  QVERIFY(option->isVisible());
}

void QtToolPopupTest::guardedExplicitTooltipKeepsRequestedText() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QPushButton button(&host);
  const QString text = QStringLiteral("Record");
  button.setToolTip(text);
  host.show();
  QCoreApplication::processEvents();
  bool allow = false;
  adqt::widgets::AdPopupSurfaceGuard guard(&host, [&](QWidget*) { return allow; });
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(button);
  // Even identical text can switch from widget-owned content to an explicit request.
  AdTooltip::showText(&button, text);
  button.setToolTip(QStringLiteral("Pause"));
  allow = true;
  guard.refresh();
  auto* tip = visibleTooltip();
  QVERIFY(tip && tip->targetWidget() == &button);
  QCOMPARE(tip->text(), text);
  button.setToolTip({});
  QVERIFY(tip->isVisible());
  QCOMPARE(tip->text(), text);
}

void QtToolPopupTest::guardedTooltipCancelsOnClipping_data() {
  QTest::addColumn<bool>("approved");
  QTest::newRow("visible") << true;
  QTest::newRow("waiting for approval") << false;
}

void QtToolPopupTest::guardedTooltipCancelsOnClipping() {
  QFETCH(bool, approved);
  using adqt::widgets::detail::popupInteractionActive;
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QPushButton button(&host);
  button.setGeometry(10, 10, 100, 32);
  button.setToolTip(QStringLiteral("Pause"));
  host.show();
  QCoreApplication::processEvents();
  adqt::widgets::AdPopupSurfaceGuard guard(&host, [&](QWidget*) { return approved; });
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(button);
  auto* tip = qApp->findChild<AdTooltip*>();
  QVERIFY(tip && tip->targetWidget() == &button);
  QCOMPARE(tip->isVisible(), approved);
  QVERIFY(popupInteractionActive(&host));

  // A deferred layout can reject an anchor without a Leave or even a surface Hide.
  const QPoint original = button.pos();
  button.move(host.width() + 1, original.y());
  QTRY_VERIFY_WITH_TIMEOUT(!popupInteractionActive(&host), 1000);
  QVERIFY(!tip->isVisible());
  QVERIFY(!tip->targetWidget());
  QVERIFY(!tip->anchorWidget());
  button.move(original);
  approved = true;
  guard.refresh();
  QCoreApplication::processEvents();
  QVERIFY(!visibleTooltip());
  enterWidget(button);
  QVERIFY(tip->isVisible());
}

void QtToolPopupTest::rejectedLayoutPreservesReplacementTooltip() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QPushButton first(&host), second(&host);
  first.setGeometry(10, 10, 100, 32);
  second.setGeometry(150, 10, 100, 32);
  host.show();
  QCoreApplication::processEvents();
  adqt::widgets::AdPopupSurfaceGuard guard(&host, [](QWidget*) { return true; });
  AdTooltip::showText(&first, QStringLiteral("Pause"));
  auto* tip = visibleTooltip();
  QVERIFY(tip && tip->targetWidget() == &first);
  QPointer<QWidget> surface = findSurface(QStringLiteral("adtooltip-surface"), true);
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);
  connect(
      tip, &AdTooltip::targetWidgetChanged, &host,
      [&](QWidget* target) {
        if (!target) AdTooltip::showText(&second, QStringLiteral("Stop"));
      },
      Qt::SingleShotConnection);

  // The replacement reuses the same native window inside the first layout's callback.
  first.move(host.width() + 1, first.y());
  guard.refresh();
  QCOMPARE(tip->targetWidget(), &second);
  QVERIFY(surface && surface->isVisible());
  QCOMPARE(visibility.count(), 2);
}

void QtToolPopupTest::guardedTooltipsCancelBeforeApproval() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QPushButton button(&host);
  button.setToolTip(QStringLiteral("Record"));
  host.show();
  QCoreApplication::processEvents();
  bool allow = false;
  adqt::widgets::AdPopupSurfaceGuard guard(&host, [&](QWidget*) { return allow; });
  QSignalSpy requests(&guard, &adqt::widgets::AdPopupSurfaceGuard::surfaceRequested);
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(button);
  QCOMPARE(requests.size(), 1);
  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(&button, &leave);
  allow = true;
  guard.refresh();
  QVERIFY(!visibleTooltip());
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Normal);
  enterWidget(button);
  QVERIFY(!visibleTooltip());  // A cancelled request does not warm the group.

  allow = false;
  AdTooltip::showText(&button, button.toolTip());
  QCOMPARE(requests.size(), 2);
  AdTooltip::showText(&button, {});
  allow = true;
  guard.refresh();
  QVERIFY(!visibleTooltip());

  allow = false;
  AdTooltip manual;
  manual.setLayerMode(AdTooltip::LayerMode::TopLevelTransient);
  manual.setTargetWidget(&button);
  manual.setText(button.toolTip());
  manual.toggle();
  QCOMPARE(requests.size(), 3);
  QVERIFY(!manual.isVisible());
  QPointer<QWidget> pending = requests.last().first().value<QWidget*>();
  QVERIFY(pending);
  QEvent replacement(QEvent::WinIdChange);
  QApplication::sendEvent(pending, &replacement);
  manual.setPopupLifetime(AdTooltip::PopupLifetime::RecreateOnOpen);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(pending);
  manual.toggle();
  allow = true;
  guard.refresh();
  QVERIFY(!manual.isVisible());
}

void QtToolPopupTest::guardedTooltipSurfaceStaysWithinScope() {
  AdTooltip::installApplicationTooltips();
  QWidget host, other;
  placeHoverHost(host);
  placeHoverHost(other);
  other.move(other.pos() - QPoint(0, 140));
  QPushButton first(&host), second(&other);
  first.setToolTip(QStringLiteral("Record"));
  second.setToolTip(QStringLiteral("Settings"));
  host.show();
  other.show();
  QCoreApplication::processEvents();
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  AdTooltip::setHoverGroupDelay(&other, AdTooltip::HoverDelay::Immediate);

  // A tooltip may already be open when the recording guard is installed.
  enterWidget(first);
  QPointer<QWidget> surface = findSurface(QStringLiteral("adtooltip-surface"), true);
  QVERIFY(surface && surface->internalWinId());
  const auto nativeId = surface->internalWinId();
  {
    adqt::widgets::AdPopupSurfaceGuard guard(&host, [](QWidget*) { return true; });
    guard.refresh();
    AdTooltip::resetHoverGroup(&host);
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(surface && !surface->isVisible());
    QCOMPARE(surface->internalWinId(), nativeId);

    enterWidget(second);
    auto* unrelated = findSurface(QStringLiteral("adtooltip-surface"), true);
    QVERIFY(unrelated && unrelated != surface);
    enterWidget(first);
    QVERIFY(surface->isVisible());
    QCOMPARE(surface->internalWinId(), nativeId);
    QVERIFY(visibleTooltip());
    QCOMPARE(visibleTooltip()->targetWidget(), &first);

    // An explicit presentation can switch scopes without a preceding leave.
    QPointer<QWidget> secondSurface;
    {
      adqt::widgets::AdPopupSurfaceGuard otherGuard(&other, [](QWidget*) { return true; });
      AdTooltip::showText(&second, second.toolTip());
      QVERIFY(surface && !surface->isVisible());
      secondSurface = findSurface(QStringLiteral("adtooltip-surface"), true);
      QVERIFY(secondSurface && secondSurface != surface);
      AdTooltip::showText(&first, first.toolTip());
      QVERIFY(secondSurface && !secondSurface->isVisible());
    }
    QTRY_VERIFY(!secondSurface);
    QVERIFY(surface && surface->isVisible());
    QCOMPARE(surface->internalWinId(), nativeId);
    AdTooltip::resetHoverGroup(&host);
  }
  QTRY_VERIFY(!surface);
}

void QtToolPopupTest::guardedTooltipSurvivesNativeReplacement() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  placeHoverHost(host);
  QPushButton button(&host);
  button.setToolTip(QStringLiteral("Pause"));
  button.setToolTipDuration(10);
  host.show();
  QCoreApplication::processEvents();
  bool allow = false;
  adqt::widgets::AdPopupSurfaceGuard guard(&host, [&](QWidget*) { return allow; });
  QSignalSpy requests(&guard, &adqt::widgets::AdPopupSurfaceGuard::surfaceRequested);
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(button);
  QCOMPARE(requests.size(), 1);
  QPointer<QWidget> pending = requests.first().first().value<QWidget*>();
  QVERIFY(pending && !pending->isVisible());
  QEvent replacement(QEvent::WinIdChange);
  QApplication::sendEvent(pending, &replacement);
  // The native identity changed, but the queued layout has not run yet.
  enterWidget(button);
  QCOMPARE(requests.size(), 1);
  allow = true;
  guard.refresh();
  QVERIFY(pending && pending->isVisible());

  // A second replacement interrupts display. The old timer must not cancel
  // the open request while the new native identity is awaiting approval.
  allow = false;
  QApplication::sendEvent(pending, &replacement);
  QVERIFY(!pending->isVisible());
  QTest::qWait(40);
  allow = true;
  guard.refresh();
  QCOMPARE(requests.size(), 1);
  QVERIFY(pending && pending->isVisible());
  QTRY_VERIFY_WITH_TIMEOUT(!pending || !pending->isVisible(), 1000);
  QVERIFY(pending);
}

void QtToolPopupTest::tooltipAccessibilityReflectsSurfaceVisibility() {
  QWidget host;
  QPushButton button(&host);
  host.show();
  QCoreApplication::processEvents();
  static QList<QAccessible::Event> announcements;
  announcements.clear();
  const bool wasActive = QAccessible::isActive();
  QAccessible::setActive(true);
  const auto previous = QAccessible::installUpdateHandler([](QAccessibleEvent* event) {
    if ((event->type() == QAccessible::ObjectShow || event->type() == QAccessible::ObjectHide) &&
        event->object() && event->object()->objectName() == QStringLiteral("adtooltip-surface"))
      announcements.append(event->type());
  });
  const auto restore = qScopeGuard([&] {
    QAccessible::installUpdateHandler(previous);
    QAccessible::setActive(wasActive);
  });
  AdTooltip tip;
  tip.setTargetWidget(&button);
  tip.setText(QStringLiteral("Pause"));
  tip.show();
  tip.hide();
  QCOMPARE(announcements, (QList{QAccessible::ObjectShow, QAccessible::ObjectHide}));

  announcements.clear();
  bool allow = false;
  adqt::widgets::AdPopupSurfaceGuard guard(&host, [&](QWidget*) { return allow; });
  tip.setLayerMode(AdTooltip::LayerMode::TopLevelTransient);
  tip.show();
  QVERIFY(announcements.isEmpty());
  allow = true;
  guard.refresh();
  guard.refresh();
  QCOMPARE(announcements, QList{QAccessible::ObjectShow});
  allow = false;
  guard.refresh();
  tip.hide();
  QCOMPARE(announcements, (QList{QAccessible::ObjectShow, QAccessible::ObjectHide}));
}

void QtToolPopupTest::rejectedGroupTooltipReleasesAnchor() {
  AdTooltip::installApplicationTooltips();
  const QRect screen = QApplication::primaryScreen()->availableGeometry();
  QWidget host(nullptr, Qt::FramelessWindowHint);
  host.setGeometry(screen.center().x() - 120, screen.bottom() - 36, 240, 32);
  QPushButton trigger(&host), plain(&host);
  trigger.setGeometry(0, 0, 100, 32);
  plain.setGeometry(120, 0, 100, 32);
  trigger.setToolTip(QStringLiteral("Arrow"));
  trigger.setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
  plain.setToolTip(QStringLiteral("Select"));
  host.show();
  QCoreApplication::processEvents();
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(plain);
  auto* tip = visibleTooltip();
  QVERIFY(tip);
  enterWidget(trigger);
  QVERIFY(!tip->isVisible());
  QVERIFY(!tip->targetWidget());
  QVERIFY(!tip->anchorWidget());
  AdTooltip::resetSyncPopupGeometryCountersForTesting();
  enterWidget(trigger);
  QCOMPARE(AdTooltip::syncPopupGeometryCallCountForTesting(), 0);
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);
  enterWidget(plain);
  QCOMPARE(visibility.count(), 1);
  QVERIFY(tip->isVisible());
  QCOMPARE(tip->targetWidget(), &plain);
  QCOMPARE(tip->text(), plain.toolTip());
  adqt::widgets::AdPopupSurfaceGuard guard(&host, [](QWidget*) { return true; });
  enterWidget(trigger);
  QVERIFY(!tip->isVisible());
  QVERIFY(!tip->targetWidget());
  host.move(screen.center());
  enterWidget(trigger);
  QVERIFY(tip->isVisible());
  QCOMPARE(tip->targetWidget(), &trigger);
}

void QtToolPopupTest::resetGroupIgnoresDelayedHelpEvent() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  QPushButton button(&host);
  button.setToolTip(QStringLiteral("Copy"));
  host.show();
  QCoreApplication::processEvents();
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Normal);
  enterWidget(button);
  AdTooltip::resetHoverGroup(&host);
  const QPoint center = button.rect().center();
  QHelpEvent delayed(QEvent::ToolTip, center, button.mapToGlobal(center));
  QApplication::sendEvent(&button, &delayed);
  QVERIFY(!visibleTooltip());
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(button);
  QVERIFY(visibleTooltip());
}

void QtToolPopupTest::reenteredTriggerKeepsTooltipOnlyForPopupFocus() {
  AdTooltip::installApplicationTooltips();
  QWidget host(nullptr, Qt::FramelessWindowHint);
  host.resize(300, 80);
  host.move(QApplication::primaryScreen()->availableGeometry().center() - host.rect().center());
  QPushButton trigger(&host), other(&host);
  trigger.setGeometry(0, 0, 100, 32);
  other.setGeometry(120, 0, 100, 32);
  trigger.setToolTip(QStringLiteral("Draw"));
  trigger.setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
  QWidget popup(nullptr, Qt::Tool | Qt::FramelessWindowHint);
  popup.setGeometry(host.x(), host.y() - 80, 200, 60);
  host.show();
  popup.show();
  QCoreApplication::processEvents();
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(trigger);
  auto* tip = visibleTooltip();
  QVERIFY(tip);
  QObject owner;
  adqt::widgets::detail::syncTopLevelPopupTooltipRoute(&owner, &trigger, &popup, true);
  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(&trigger, &leave);
  enterWidget(trigger);
  QFocusEvent popupFocus(QEvent::FocusOut, Qt::PopupFocusReason);
  QApplication::sendEvent(&trigger, &popupFocus);
  QVERIFY(tip->isVisible());
  QFocusEvent tabFocus(QEvent::FocusIn, Qt::TabFocusReason);
  QApplication::sendEvent(&other, &tabFocus);
  QVERIFY(!tip->isVisible());
  adqt::widgets::detail::syncTopLevelPopupTooltipRoute(&owner, &trigger, &popup, false);
}

void QtToolPopupTest::tooltipGroupsHaveIndependentHoverCycles() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  host.resize(540, 300);
  QWidget main(&host), secondary(&host);
  main.setGeometry(20, 30, 300, 40);
  secondary.setGeometry(20, 90, 300, 40);
  QPushButton copy(&main), save(&main), width(&secondary);
  copy.setGeometry(0, 0, 100, 32);
  save.setGeometry(120, 0, 100, 32);
  width.setGeometry(0, 0, 100, 32);
  AdTooltip::setWidgetContent(&copy, {QStringLiteral("Copy"), QStringLiteral("Ctrl+C")});
  QCOMPARE(copy.toolTip(), QStringLiteral("Copy (Ctrl+C)"));
  save.setToolTip(QStringLiteral("Save"));
  width.setToolTip(QStringLiteral("Width"));
  QWidget popup(&main, Qt::Tool);
  popup.setToolTip(QStringLiteral("Options"));
  host.show();
  popup.show();
  QCoreApplication::processEvents();
  AdTooltip::setHoverGroupDelay(&main, AdTooltip::HoverDelay::Normal);
  AdTooltip::setHoverGroupDelay(&secondary, AdTooltip::HoverDelay::Normal);
  enterWidget(copy);
  QVERIFY(!visibleTooltip());
  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(&copy, &leave);
  enterWidget(save);
  QVERIFY(!visibleTooltip());
  QTRY_VERIFY_WITH_TIMEOUT(visibleTooltip() && visibleTooltip()->targetWidget() == &save, 2000);
  QFocusEvent focusOut(QEvent::FocusOut);
  QApplication::sendEvent(&save, &focusOut);
  QVERIFY(!visibleTooltip());
  enterWidget(copy);
  QVERIFY(visibleTooltip() && visibleTooltip()->targetWidget() == &copy);
  QCOMPARE(visibleTooltip()->shortcutText(), QStringLiteral("Ctrl+C"));
  AdTooltip::setWidgetContent(&copy, {QStringLiteral("Copy"), QStringLiteral("Ctrl+Insert")});
  QCOMPARE(visibleTooltip()->shortcutText(), QStringLiteral("Ctrl+Insert"));
  auto* tip = visibleTooltip();
  QString keysWhenTitleChanged;
  const auto connection = connect(tip, &AdTooltip::textChanged, &host,
                                  [&] { keysWhenTitleChanged = tip->shortcutText(); });
  QSignalSpy arrowChanges(tip, &AdTooltip::arrowVisibleChanged);
  AdTooltip::setWidgetContent(&copy, {QStringLiteral("Copy image"), QStringLiteral("Ctrl+I")});
  QCOMPARE(keysWhenTitleChanged, QStringLiteral("Ctrl+I"));
  QCOMPARE(arrowChanges.count(), 0);
  disconnect(connection);
  enterWidget(width);
  QVERIFY(!visibleTooltip());
  enterWidget(save);
  QVERIFY(visibleTooltip() && visibleTooltip()->targetWidget() == &save);
  QVERIFY(visibleTooltip()->shortcutText().isEmpty());
  AdTooltip::resetHoverGroup(&secondary);
  QApplication::sendEvent(&save, &focusOut);
  enterWidget(popup);
  QVERIFY(!visibleTooltip());
  enterWidget(copy);
  QVERIFY(visibleTooltip());
  main.hide();
  main.show();
  enterWidget(copy);
  QVERIFY(!visibleTooltip());
  AdTooltip::setHoverGroupDelay(&secondary, AdTooltip::HoverDelay::Immediate);
  enterWidget(width);
  QVERIFY(visibleTooltip() && visibleTooltip()->targetWidget() == &width);
  AdTooltip::setHoverGroupDelay(&secondary, AdTooltip::HoverDelay::Normal);
  AdTooltip::resetHoverGroup(&secondary);
  enterWidget(width);
  QVERIFY(!visibleTooltip());
  width.setToolTip(QStringLiteral("Stroke width"));
  AdTooltip::setHoverGroupDelay(&secondary, AdTooltip::HoverDelay::Immediate);
  QVERIFY(visibleTooltip() && visibleTooltip()->text() == width.toolTip());
}

void QtToolPopupTest::unrelatedLeaveDoesNotDismissTooltip() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  host.resize(400, 300);
  QPushButton target(QStringLiteral("Target"), &host);
  target.setGeometry(30, 30, 100, 30);
  target.setToolTip(QStringLiteral("Target help"));
  QWidget unrelated(&host);
  unrelated.setGeometry(250, 200, 50, 50);
  host.show();
  host.activateWindow();
  QCoreApplication::processEvents();
  const QPoint local = target.rect().center();
  QHelpEvent help(QEvent::ToolTip, local, target.mapToGlobal(local));
  QApplication::sendEvent(&target, &help);
  QTRY_VERIFY(findSurface(QStringLiteral("adtooltip-surface"), true));
  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(&unrelated, &leave);
  QTest::qWait(400);
  QVERIFY(findSurface(QStringLiteral("adtooltip-surface"), true));
  target.hide();
  QTRY_VERIFY(!findSurface(QStringLiteral("adtooltip-surface"), true));
}

void QtToolPopupTest::popupOptionTooltipsRemainVisible() {
  AdTooltip::installApplicationTooltips();
  QWidget host;
  host.resize(640, 360);
  host.move(QApplication::primaryScreen()->availableGeometry().center() - host.rect().center());
  auto* trigger = new QPushButton(QStringLiteral("Draw"), &host);
  trigger->setGeometry(240, 160, 100, 32);
  trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
  AdPopover popover(trigger);
  popover.setSourceWidget(trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover.setPlacement(AdPopover::Placement::Top);
  auto* option = new QPushButton(QStringLiteral("Rectangle"));
  option->setToolTip(QStringLiteral("Draw rectangle"));
  popover.setContentWidget(option);
  host.show();
  QCoreApplication::processEvents();
  popover.show();
  QCoreApplication::processEvents();
  QVERIFY(option->isVisible());
  host.activateWindow();
  QCoreApplication::processEvents();
  QVERIFY(!option->window()->isActiveWindow());
  const QPoint center = option->rect().center();
  QTest::mouseMove(option->window()->windowHandle(), option->mapTo(option->window(), center));
  QTRY_VERIFY_WITH_TIMEOUT(findSurface(QStringLiteral("adtooltip-surface"), true), 2000);
  QVERIFY(popover.isVisible());
  QVERIFY(findSurface(QStringLiteral("adtooltip-surface"), true));
  auto* tip = visibleTooltip();
  QVERIFY(tip && tip->targetWidget() == option);
  QCOMPARE(tip->text(), option->toolTip());

  // A delayed help event from the trigger must leave the popup option alone.
  trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, false);
  const QPoint triggerCenter = trigger->rect().center();
  QHelpEvent delayed(QEvent::ToolTip, triggerCenter, trigger->mapToGlobal(triggerCenter));
  QApplication::sendEvent(trigger, &delayed);
  QVERIFY(!delayed.isAccepted());
  QVERIFY(tip->isVisible() && tip->targetWidget() == option);
}

void QtToolPopupTest::popupTriggerTooltipsRequireOptIn_data() {
  QTest::addColumn<bool>("grouped");
  QTest::newRow("ordinary") << false;
  QTest::newRow("hover group") << true;
}

void QtToolPopupTest::popupTriggerTooltipsRequireOptIn() {
  QFETCH(bool, grouped);
  AdTooltip::installApplicationTooltips();
  QWidget host;
  host.resize(320, 80);
  host.move(QApplication::primaryScreen()->availableGeometry().center() - host.rect().center());
  auto* trigger = new QPushButton(QStringLiteral("Draw"), &host);
  trigger->setGeometry(24, 24, 100, 32);
  trigger->setToolTip(QStringLiteral("Draw (2)"));
  AdPopover popover;
  popover.setSourceWidget(trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover.setText(QStringLiteral("Drawing options"));
  popover.setPlacement(AdPopover::Placement::Top);
  host.show();
  QCoreApplication::processEvents();
  popover.show();
  QCoreApplication::processEvents();
  QVERIFY(popover.isVisible());

  if (grouped) AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  for (bool enabled : {false, true, false}) {
    trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, enabled);
    if (grouped && enabled) enterWidget(*trigger);
    const QPoint center = trigger->rect().center();
    QHelpEvent help(QEvent::ToolTip, center, trigger->mapToGlobal(center));
    QApplication::sendEvent(trigger, &help);
    QCOMPARE(help.isAccepted(), enabled);
    auto* tip = visibleTooltip();
    QCOMPARE(tip != nullptr, enabled);
    if (tip) {
      QCOMPARE(tip->targetWidget(), trigger);
      QCOMPARE(tip->text(), trigger->toolTip());
    }
  }
}

void QtToolPopupTest::groupedTriggerTooltipFollowsPopoverPlacement() {
  AdTooltip::installApplicationTooltips();
  const QRect screen = QApplication::primaryScreen()->availableGeometry();
  QWidget host(nullptr, Qt::FramelessWindowHint);
  host.setGeometry(screen.center().x() - 150, screen.top() + 120, 300, 48);
  QPushButton trigger(&host);
  trigger.setGeometry(100, 8, 100, 32);
  trigger.setToolTip(QStringLiteral("Draw"));
  trigger.setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
  AdPopover popover;
  popover.setSourceWidget(&trigger);
  popover.setTriggers(AdPopover::Trigger::Click);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover.setPlacement(AdPopover::Placement::Top);
  auto* content = new QWidget;
  content->setFixedSize(180, 32);
  popover.setContentWidget(content);
  host.show();
  QCoreApplication::processEvents();
  popover.show();
  QCoreApplication::processEvents();
  QVERIFY(content->isVisible());
  const auto aboveTrigger = [&] {
    return content->mapToGlobal(content->rect().bottomLeft()).y() <
           trigger.mapToGlobal(QPoint()).y();
  };
  QVERIFY(aboveTrigger());
  AdTooltip::setHoverGroupDelay(&host, AdTooltip::HoverDelay::Immediate);
  enterWidget(trigger);
  auto* tip = visibleTooltip();
  QVERIFY(tip && tip->targetWidget() == &trigger);

  // Resizing precedes repositioning. Only the final placement should affect the tip.
  content->setFixedHeight(64);
  popover.refreshPopupLayout();
  QTRY_VERIFY(aboveTrigger());
  QVERIFY(tip->isVisible());

  // Content can force a flip while the pointer remains stationary.
  content->setFixedHeight(160);
  QTRY_VERIFY(content->mapToGlobal(QPoint()).y() >
              trigger.mapToGlobal(trigger.rect().bottomLeft()).y());
  QVERIFY(popover.isVisible());
  QVERIFY(!tip->isVisible());
  QVERIFY(!tip->targetWidget());

  content->setFixedHeight(32);
  popover.refreshPopupLayout();
  QTRY_VERIFY(aboveTrigger());
  const QPoint center = trigger.rect().center();
  QHelpEvent delayed(QEvent::ToolTip, center, trigger.mapToGlobal(center));
  QApplication::sendEvent(&trigger, &delayed);
  QVERIFY(!delayed.isAccepted());
  QVERIFY(!visibleTooltip());
  enterWidget(trigger);
  QVERIFY(tip->isVisible() && tip->targetWidget() == &trigger);
}

void QtToolPopupTest::popupTriggerTooltipsAvoidPopoverAtScreenEdges() {
  AdTooltip::installApplicationTooltips();
  const QRect screen = QApplication::primaryScreen()->availableGeometry();
  for (int position : {0, 1, 2}) {
    QWidget host(nullptr, Qt::FramelessWindowHint);
    const int y = position == 0   ? screen.top() + 2
                  : position == 1 ? screen.center().y()
                                  : screen.bottom() - 41;
    host.setGeometry(screen.center().x() - 160, y, 320, 40);
    auto* trigger = new QPushButton(QStringLiteral("Draw"), &host);
    trigger->setGeometry(100, 8, 100, 32);
    trigger->setToolTip(QStringLiteral("Draw (2)"));
    trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
    AdPopover popover;
    popover.setSourceWidget(trigger);
    popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
    popover.setPlacement(AdPopover::Placement::Top);
    auto* content = new QWidget;
    content->setFixedSize(260, 90);
    popover.setContentWidget(content);
    host.show();
    QCoreApplication::processEvents();
    const auto requestTooltip = [trigger]() {
      const QPoint center = trigger->rect().center();
      QHelpEvent help(QEvent::ToolTip, center, trigger->mapToGlobal(center));
      QApplication::sendEvent(trigger, &help);
      for (auto* tip : qApp->findChildren<AdTooltip*>()) {
        if (tip->isVisible() && tip->targetWidget() == trigger) {
          return tip;
        }
      }
      return static_cast<AdTooltip*>(nullptr);
    };
    // Bottom-only placement applies before the group menu opens as well.
    QCOMPARE(requestTooltip() != nullptr, position != 2);
    popover.show();
    QCoreApplication::processEvents();
    QVERIFY(popover.isVisible());
    auto* popup = static_cast<adqt::widgets::detail::OverlayPopupSurface*>(content->window());
    const QRect popupBody =
        QRect(popup->mapToGlobal(QPoint()), popup->size()).marginsRemoved(popup->shadowMargins());
    const QRect triggerRect(trigger->mapToGlobal(QPoint()), trigger->size());
    QCOMPARE(popupBody.center().y() > triggerRect.center().y(), position == 0);
    AdTooltip* tip = requestTooltip();
    QCOMPARE(tip != nullptr, position == 1);
    if (tip) {
      QCOMPARE(tip->anchorWidget(), trigger);
      QCOMPARE(tip->anchorRect(), trigger->rect());
      QCOMPARE(tip->placement(), AdTooltip::Placement::Bottom);
      auto* surface = static_cast<adqt::widgets::detail::OverlayPopupSurface*>(
          findSurface(QStringLiteral("adtooltip-surface"), true));
      QVERIFY(surface && surface->isVisible());
      const QRect body = QRect(surface->mapToGlobal(QPoint()), surface->size())
                             .marginsRemoved(surface->shadowMargins());
      QVERIFY(body.top() > triggerRect.bottom());
      QVERIFY(!body.intersects(popupBody));
      QVERIFY(screen.contains(body));
    }
    popover.hide();
    QCoreApplication::processEvents();
    QCOMPARE(requestTooltip() != nullptr, position != 2);
  }
}

void QtToolPopupTest::popupTriggerTooltipsRequireSpaceBelow() {
  AdTooltip::installApplicationTooltips();
  const QRect screen = QApplication::primaryScreen()->availableGeometry();
  QWidget host(nullptr, Qt::FramelessWindowHint);
  host.setGeometry(screen.center().x() - 100, screen.center().y(), 200, 32);
  auto* trigger = new QPushButton(QStringLiteral("Draw"), &host);
  trigger->setGeometry(50, 0, 100, 32);
  trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
  host.show();
  QCoreApplication::processEvents();
  AdTooltip::showText(trigger, QStringLiteral("Draw (2)"));
  auto* surface = static_cast<adqt::widgets::detail::OverlayPopupSurface*>(
      findSurface(QStringLiteral("adtooltip-surface"), true));
  QVERIFY(surface && surface->isVisible());
  const QRect body = QRect(surface->mapToGlobal(QPoint()), surface->size())
                         .marginsRemoved(surface->shadowMargins());
  const int requiredSpace = body.bottom() - trigger->mapToGlobal(trigger->rect().bottomLeft()).y();
  for (int extraSpace : {0, -1, 1}) {
    for (auto* tip : qApp->findChildren<AdTooltip*>()) {
      tip->hide();
    }
    const int triggerBottom = screen.bottom() - requiredSpace - extraSpace;
    host.move(host.x(), triggerBottom - trigger->height() + 1);
    QCoreApplication::processEvents();
    AdTooltip::showText(trigger, QStringLiteral("Draw (2)"));
    bool visible = false;
    for (auto* tip : qApp->findChildren<AdTooltip*>()) {
      visible |= tip->isVisible() && tip->targetWidget() == trigger;
    }
    QCOMPARE(visible, extraSpace >= 0);
  }
}

void QtToolPopupTest::warmTooltipSurvivesGroupPopoverOpening() {
  AdTooltip::installApplicationTooltips();
  QWidget host(nullptr, Qt::FramelessWindowHint);
  host.resize(400, 100);
  host.move(QApplication::primaryScreen()->availableGeometry().center() - host.rect().center());
  auto* previous = new QPushButton(QStringLiteral("Previous"), &host);
  previous->setGeometry(20, 20, 100, 32);
  previous->setToolTip(QStringLiteral("Previous tool"));
  auto* trigger = new QPushButton(QStringLiteral("Draw"), &host);
  trigger->setGeometry(140, 20, 100, 32);
  trigger->setToolTip(QStringLiteral("Draw (2)"));
  trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
  AdPopover popover;
  popover.setSourceWidget(trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover.setPlacement(AdPopover::Placement::Top);
  popover.setTriggers(AdPopover::Trigger::Hover);
  auto* content = new QWidget;
  content->setFixedSize(240, 60);
  popover.setContentWidget(content);
  host.show();
  QCoreApplication::processEvents();

  const auto requestTooltip = [](QWidget* target) {
    const QPoint center = target->rect().center();
    QHelpEvent help(QEvent::ToolTip, center, target->mapToGlobal(center));
    QApplication::sendEvent(target, &help);
  };
  requestTooltip(previous);
  AdTooltip* tip = nullptr;
  for (auto* candidate : qApp->findChildren<AdTooltip*>()) {
    if (candidate->isVisible() && candidate->targetWidget() == previous) {
      tip = candidate;
      break;
    }
  }
  QVERIFY(tip);
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);
  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(previous, &leave);
  requestTooltip(trigger);
  QVERIFY(tip->isVisible());
  QCOMPARE(tip->targetWidget(), trigger);
  QCOMPARE(tip->text(), trigger->toolTip());
  for (int cycle = 0; cycle < 3; ++cycle) {
    popover.show();
    QVERIFY(popover.isVisible());
    const auto* surface =
        static_cast<const adqt::widgets::detail::OverlayPopupSurface*>(content->window());
    const QRect body = surface->rect().marginsRemoved(surface->shadowMargins());
    QVERIFY(surface->mapToGlobal(body.bottomLeft()).y() < trigger->mapToGlobal(QPoint()).y());
    QVERIFY2(tip->isVisible(), "opening the upper group popover must preserve its visible tip");
    QCOMPARE(tip->targetWidget(), trigger);
    QCOMPARE(tip->text(), trigger->toolTip());
    popover.hide();
    QVERIFY(tip->isVisible());
  }
  QCOMPARE(visibility.count(), 0);
  tip->hide();
}

void QtToolPopupTest::hoveringFromTooltipToAdjacentPopoverOpensPopover() {
  AdTooltip::installApplicationTooltips();
  QWidget host(nullptr, Qt::FramelessWindowHint);
  host.resize(400, 120);
  host.move(QApplication::primaryScreen()->availableGeometry().center() - host.rect().center());
  auto* previous = new QPushButton(QStringLiteral("Scroll"), &host);
  previous->setGeometry(80, 55, 100, 32);
  previous->setToolTip(QStringLiteral("Scrolling screenshot"));
  auto* trigger = new QPushButton(QStringLiteral("Save"), &host);
  trigger->setGeometry(180, 55, 100, 32);
  trigger->setToolTip(QStringLiteral("Save as file"));
  trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
  AdPopover popover;
  popover.setSourceWidget(trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover.setPlacement(AdPopover::Placement::Top);
  popover.setTriggers(AdPopover::Trigger::Hover);
  popover.setHoverOpenDelayMs(30);
  auto* content = new QWidget;
  content->setFixedSize(160, 40);
  popover.setContentWidget(content);
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));
  host.raise();

  QTest::mouseMove(previous, previous->rect().center());
  AdTooltip::showText(previous, previous->toolTip());
  QTRY_VERIFY(findSurface(QStringLiteral("adtooltip-surface"), true));
  QTest::mouseMove(trigger, trigger->rect().center());
  AdTooltip::showText(trigger, trigger->toolTip());
  QTRY_VERIFY(findSurface(QStringLiteral("adtooltip-surface"), true));
  QTRY_VERIFY(popover.isVisible());
  QTRY_VERIFY(content->window()->isVisible());
}

void QtToolPopupTest::pendingTooltipSurvivesGroupRouteRegistration() {
  AdTooltip::installApplicationTooltips();
  QWidget host(nullptr, Qt::FramelessWindowHint);
  host.resize(400, 100);
  host.move(QApplication::primaryScreen()->availableGeometry().center() - host.rect().center());
  auto* trigger = new QPushButton(QStringLiteral("Draw"), &host);
  trigger->setGeometry(140, 20, 100, 32);
  trigger->setToolTip(QStringLiteral("Draw (2)"));
  trigger->setProperty(adqt::widgets::detail::kPopupTriggerTooltipEnabledProperty, true);
  auto* style = new TooltipDelayStyle;
  style->setParent(trigger);
  trigger->setStyle(style);
  // Exercise route registration separately from platform focus changes when
  // opening native windows. The route's surface is already laid out above the button.
  QWidget popup(nullptr, Qt::Tool | Qt::FramelessWindowHint);
  popup.setGeometry(trigger->mapToGlobal(QPoint(0, -80)).x(),
                    trigger->mapToGlobal(QPoint(0, -80)).y(), 180, 60);
  host.show();
  popup.show();
  QCoreApplication::processEvents();
  const QPoint center = trigger->rect().center();
  const QPoint global = trigger->mapToGlobal(center);
  QMouseEvent move(QEvent::MouseMove, center, global, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(trigger, &move);
  QHelpEvent help(QEvent::ToolTip, center, global);
  QApplication::sendEvent(trigger, &help);
  QVERIFY(help.isAccepted());
  const auto visibleTip = [trigger]() -> AdTooltip* {
    for (auto* tip : qApp->findChildren<AdTooltip*>()) {
      if (tip->isVisible() && tip->targetWidget() == trigger) {
        return tip;
      }
    }
    return nullptr;
  };
  QVERIFY(!visibleTip());
  QObject owner;
  adqt::widgets::detail::syncTopLevelPopupTooltipRoute(&owner, trigger, &popup, true);
  QTRY_VERIFY_WITH_TIMEOUT(visibleTip(), 1500);
  AdTooltip* tip = visibleTip();
  QSignalSpy visibility(tip, &AdTooltip::visibleChanged);
  adqt::widgets::detail::syncTopLevelPopupTooltipRoute(&owner, trigger, &popup, false);
  QVERIFY(tip->isVisible());
  QCOMPARE(visibility.count(), 0);
  tip->hide();
}

void QtToolPopupTest::siblingPopoversReopenAfterOverdueHoverTasks() {
  QWidget host;
  host.resize(640, 360);
  QPushButton first(QStringLiteral("First"), &host), second(QStringLiteral("Second"), &host);
  first.setGeometry(50, 150, 100, 32);
  second.setGeometry(220, 150, 100, 32);
  AdPopover firstPopup, secondPopup;
  firstPopup.setSourceWidget(&first);
  secondPopup.setSourceWidget(&second);
  for (auto* popup : {&firstPopup, &secondPopup}) {
    popup->setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
    popup->setTriggers(AdPopover::Trigger::Hover);
    popup->setHoverOpenDelayMs(10);
    popup->setHoverCloseDelayMs(10);
    auto* content = new QWidget;
    content->setFixedSize(100, 30);
    popup->setContentWidget(content);
  }
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));
  host.raise();
  for (int cycle = 0; cycle < 3; ++cycle) {
    QTest::mouseMove(&host, QPoint(400, 280));
    QTRY_VERIFY(!firstPopup.isVisible() && !secondPopup.isVisible());
    QTest::mouseMove(&first, first.rect().center());
    // Let hover deadlines become overdue without dispatching GUI events.
    QTest::qSleep(40);
    QTRY_VERIFY(firstPopup.isVisible());
    QTRY_VERIFY(firstPopup.contentWidget()->window()->isVisible());
    QTest::mouseMove(&second, second.rect().center());
    QTest::qSleep(40);
    QTRY_VERIFY(secondPopup.isVisible());
    QTRY_VERIFY(secondPopup.contentWidget()->window()->isVisible());
    QTRY_VERIFY(!firstPopup.isVisible());
  }
}

void QtToolPopupTest::siblingPopoversReopenAfterScopeRecreation() {
  class ReusableScope : public QWidget {
   public:
    void releaseNativeSurface() {
      hide();
      destroy(true, true);
    }
  } host;
  host.resize(640, 360);
  QPushButton first(QStringLiteral("First"), &host), second(QStringLiteral("Second"), &host);
  first.setGeometry(50, 150, 100, 32);
  second.setGeometry(220, 150, 100, 32);
  AdPopover firstPopup, secondPopup;
  firstPopup.setSourceWidget(&first);
  secondPopup.setSourceWidget(&second);
  for (auto* popup : {&firstPopup, &secondPopup}) {
    popup->setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
    popup->setTriggers(AdPopover::Trigger::Hover);
    popup->setHoverOpenDelayMs(40);
    popup->setHoverCloseDelayMs(10);
    auto* content = new QWidget;
    content->setFixedSize(100, 30);
    popup->setContentWidget(content);
  }
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));
  host.raise();
  for (bool closeBeforeHoverDeadline : {true, false}) {
    QTest::mouseMove(&host, QPoint(400, 280));
    QTRY_VERIFY(!firstPopup.isVisible() && !secondPopup.isVisible());
    QTest::mouseMove(&first, first.rect().center());
    if (closeBeforeHoverDeadline) {
      QVERIFY(!firstPopup.isVisible());
    } else {
      QTRY_VERIFY(firstPopup.isVisible());
      QVERIFY(firstPopup.contentWidget()->window()->isVisible());
    }
    // Capture exit retains the QObject tree but releases the toolbar's native window.
    host.releaseNativeSurface();
    QTest::qWait(80);
    QVERIFY(!firstPopup.isVisible() && !secondPopup.isVisible());
    QVERIFY(!host.windowHandle());
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    host.raise();
    QTest::mouseMove(&host, QPoint(400, 280));
    for (auto* popup : {&secondPopup, &firstPopup}) {
      QWidget* trigger = popup->sourceWidget();
      QTest::mouseMove(trigger, trigger->rect().center());
      QTRY_VERIFY(popup->isVisible());
      QVERIFY(popup->contentWidget()->isVisible());
      QVERIFY(popup->contentWidget()->window()->isVisible());
    }
  }
}

void QtToolPopupTest::popoverReleasesAndRecreatesNativeResources() {
  QWidget host;
  host.resize(640, 360);
  auto* trigger = new QPushButton(QStringLiteral("Open"), &host);
  trigger->setGeometry(24, 24, 100, 32);

  AdPopover popover;
  popover.setSourceWidget(trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover.setText(QStringLiteral("Popover content"));

  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  popover.show();
  QTRY_VERIFY(popover.isVisible());
  QWidget* surface = findSurface(QStringLiteral("adpopover-surface"));
  QVERIFY(surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());

  popover.hide();
  verifyNativeResourcesReleased(surface);

  popover.show();
  QTRY_VERIFY(popover.isVisible());
  QCOMPARE(findSurface(QStringLiteral("adpopover-surface")), surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());

  // A close followed by an immediate reopen must cancel the deferred release.
  popover.hide();
  popover.show();
  QTRY_VERIFY(popover.isVisible());
  QCoreApplication::processEvents();
  QVERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());
}

void QtToolPopupTest::selectSurvivesPopupContainerDestructionOrder() {
  auto* host = new QWidget;
  auto* select = new AdSelect(host);
  select->setOptions({makeOption(QStringLiteral("hsb"), QStringLiteral("HSB"))});
  host->show();
  select->showPopup();
  QPointer<QWidget> surface = selectPopupSurface(*select);
  QVERIFY(surface);
  QCOMPARE(surface->parentWidget(), host);
  select->hidePopup();

  // A picker reparents its format selector into a later-created panel. The
  // original container then destroys the popup before the selector itself.
  auto* panel = new QWidget(host);
  select->setParent(panel);
  QPointer<AdSelect> guardedSelect = select;
  delete host;
  QVERIFY(surface.isNull());
  QVERIFY(guardedSelect.isNull());

  QWidget survivingHost;
  host = new QWidget;
  select = new AdSelect(host);
  select->setOptions({makeOption(QStringLiteral("rgb"), QStringLiteral("RGB"))});
  host->show();
  select->showPopup();
  surface = selectPopupSurface(*select);
  QVERIFY(surface);
  select->hidePopup();
  select->setParent(&survivingHost);
  delete host;
  QVERIFY(surface.isNull());
  survivingHost.show();
  select->show();
  select->showPopup();
  QVERIFY(selectPopupSurface(*select));
  QVERIFY(select->popupVisible());
}

void QtToolPopupTest::selectReleasesAndRecreatesNativeResources() {
  QWidget host;
  host.resize(640, 360);
  AdSelect select(&host);
  select.setGeometry(24, 24, 180, 32);
  select.setPopupLayerMode(AdSelect::PopupLayerMode::QtTool);
  select.setOptions({makeOption(QStringLiteral("one"), QStringLiteral("One")),
                     makeOption(QStringLiteral("two"), QStringLiteral("Two"))});

  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  select.showPopup();
  QTRY_VERIFY(select.popupVisible());
  QWidget* surface = selectPopupSurface(select);
  QVERIFY(surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());

  select.hidePopup();
  verifyNativeResourcesReleased(surface);

  select.showPopup();
  QTRY_VERIFY(select.popupVisible());
  QCOMPARE(selectPopupSurface(select), surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());
}

void QtToolPopupTest::tooltipReleasesAndRecreatesNativeResources() {
  QWidget host;
  host.resize(640, 360);
  auto* target = new QPushButton(QStringLiteral("Target"), &host);
  target->setGeometry(24, 24, 100, 32);

  AdTooltip tooltip;
  tooltip.setTargetWidget(target);
  tooltip.setLayerMode(AdTooltip::LayerMode::TopLevelTransient);
  tooltip.setTriggers(AdTooltip::Trigger::Click);
  tooltip.setText(QStringLiteral("Tooltip content"));

  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  tooltip.show();
  QTRY_VERIFY(tooltip.isVisible());
  QWidget* surface = findSurface(QStringLiteral("adtooltip-surface"));
  QVERIFY(surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());

  tooltip.hide();
  verifyNativeResourcesReleased(surface);

  tooltip.show();
  QTRY_VERIFY(tooltip.isVisible());
  QCOMPARE(findSurface(QStringLiteral("adtooltip-surface")), surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());
}

void QtToolPopupTest::datePickerReleasesAndRecreatesNativeResources() {
  QWidget host;
  host.resize(640, 360);
  AdDatePicker picker(&host);
  picker.setGeometry(24, 24, 220, 32);
  picker.setPopupLayerMode(AdDatePicker::PopupLayerMode::QtTool);

  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  picker.showPopup();
  QTRY_VERIFY(picker.popupVisible());
  QWidget* surface = findSurface(QStringLiteral("addatepicker-popup"));
  QVERIFY(surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());

  picker.hidePopup();
  verifyNativeResourcesReleased(surface);

  picker.showPopup();
  QTRY_VERIFY(picker.popupVisible());
  QCOMPARE(findSurface(QStringLiteral("addatepicker-popup")), surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());
}

void QtToolPopupTest::dateRangePickerReleasesAndRecreatesNativeResources() {
  QWidget host;
  host.resize(760, 360);
  AdDateRangePicker picker(&host);
  picker.setGeometry(24, 24, 320, 32);
  picker.setPopupLayerMode(AdDateRangePicker::PopupLayerMode::QtTool);

  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  picker.showPopup();
  QTRY_VERIFY(picker.popupVisible());
  QWidget* surface = findSurface(QStringLiteral("addaterangepicker-popup"));
  QVERIFY(surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());

  picker.hidePopup();
  verifyNativeResourcesReleased(surface);

  picker.showPopup();
  QTRY_VERIFY(picker.popupVisible());
  QCOMPARE(findSurface(QStringLiteral("addaterangepicker-popup")), surface);
  QTRY_VERIFY(surface->isVisible());
  QVERIFY(surface->windowHandle());
  QVERIFY(surface->backingStore());
}

void QtToolPopupTest::datePickerSurvivesPopupContainerDestructionOrder() {
  auto* host = new QWidget;
  host->resize(640, 360);
  auto* picker = new AdDatePicker(host);
  picker->setGeometry(24, 24, 220, 32);
  host->show();
  picker->showPopup();
  QPointer<QWidget> surface = findSurface(QStringLiteral("addatepicker-popup"));
  QVERIFY(surface);
  QCOMPARE(surface->parentWidget(), host);
  picker->hidePopup();
  picker->raise();
  QVERIFY(host->children().indexOf(surface) < host->children().indexOf(picker));
  QPointer<AdDatePicker> guardedPicker = picker;
  delete host;
  QVERIFY(surface.isNull());
  QVERIFY(guardedPicker.isNull());

  QWidget survivingHost;
  survivingHost.resize(640, 360);
  host = new QWidget;
  host->resize(640, 360);
  picker = new AdDatePicker(host);
  picker->setGeometry(24, 24, 220, 32);
  host->show();
  picker->showPopup();
  surface = findSurface(QStringLiteral("addatepicker-popup"));
  QVERIFY(surface);
  picker->hidePopup();
  picker->setParent(&survivingHost);
  delete host;
  QVERIFY(surface.isNull());
  QVERIFY(!picker->popupVisible());
  picker->setDate(QDate(2026, 10, 11));
  survivingHost.show();
  picker->show();
  picker->showPopup();
  surface = findSurface(QStringLiteral("addatepicker-popup"));
  QVERIFY(surface);
  QCOMPARE(surface->parentWidget(), &survivingHost);
  QVERIFY(picker->popupVisible());
  QCOMPARE(picker->date(), QDate(2026, 10, 11));

  delete surface.data();
  QVERIFY(surface.isNull());
  QVERIFY(!picker->popupVisible());
  picker->setDate(QDate(2026, 10, 12));
  picker->showPopup();
  surface = findSurface(QStringLiteral("addatepicker-popup"), true);
  QVERIFY(surface);
  picker->clearPopupContentWrapperFactory();
  QPointer<QWidget> replacement = findSurface(QStringLiteral("addatepicker-popup"), true);
  QVERIFY(replacement);
  QVERIFY(replacement != surface);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(surface.isNull());
  QVERIFY(replacement);
  QVERIFY(picker->popupVisible());
  picker->setDate(QDate(2026, 10, 13));
  QCOMPARE(picker->date(), QDate(2026, 10, 13));
}

void QtToolPopupTest::dateRangePickerSurvivesPopupContainerDestructionOrder() {
  auto* host = new QWidget;
  host->resize(760, 360);
  auto* picker = new AdDateRangePicker(host);
  picker->setGeometry(24, 24, 320, 32);
  host->show();
  picker->showPopup();
  QPointer<QWidget> surface = findSurface(QStringLiteral("addaterangepicker-popup"));
  QVERIFY(surface);
  QCOMPARE(surface->parentWidget(), host);
  picker->hidePopup();
  picker->raise();
  QVERIFY(host->children().indexOf(surface) < host->children().indexOf(picker));
  QPointer<AdDateRangePicker> guardedPicker = picker;
  delete host;
  QVERIFY(surface.isNull());
  QVERIFY(guardedPicker.isNull());

  QWidget survivingHost;
  survivingHost.resize(760, 360);
  host = new QWidget;
  host->resize(760, 360);
  picker = new AdDateRangePicker(host);
  picker->setGeometry(24, 24, 320, 32);
  host->show();
  picker->showPopup();
  surface = findSurface(QStringLiteral("addaterangepicker-popup"));
  QVERIFY(surface);
  picker->hidePopup();
  picker->setParent(&survivingHost);
  delete host;
  QVERIFY(surface.isNull());
  QVERIFY(!picker->popupVisible());
  picker->setRange(QDate(2026, 10, 11), QDate(2026, 10, 12));
  survivingHost.show();
  picker->show();
  picker->showPopup();
  surface = findSurface(QStringLiteral("addaterangepicker-popup"));
  QVERIFY(surface);
  QCOMPARE(surface->parentWidget(), &survivingHost);
  QVERIFY(picker->popupVisible());
  QCOMPARE(picker->startDate(), QDate(2026, 10, 11));
  QCOMPARE(picker->endDate(), QDate(2026, 10, 12));

  delete surface.data();
  QVERIFY(surface.isNull());
  QVERIFY(!picker->popupVisible());
  picker->setRange(QDate(2026, 10, 12), QDate(2026, 10, 13));
  picker->showPopup();
  surface = findSurface(QStringLiteral("addaterangepicker-popup"), true);
  QVERIFY(surface);
  picker->clearPopupContentWrapperFactory();
  QPointer<QWidget> replacement = findSurface(QStringLiteral("addaterangepicker-popup"), true);
  QVERIFY(replacement);
  QVERIFY(replacement != surface);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(surface.isNull());
  QVERIFY(replacement);
  QVERIFY(picker->popupVisible());
  picker->setRange(QDate(2026, 10, 13), QDate(2026, 10, 14));
  QCOMPARE(picker->startDate(), QDate(2026, 10, 13));
  QCOMPARE(picker->endDate(), QDate(2026, 10, 14));
}

void QtToolPopupTest::popoverSurvivesExternalSurfaceDestruction() {
  QWidget host;
  host.resize(640, 360);
  QPushButton trigger(QStringLiteral("Open"), &host);
  trigger.setGeometry(24, 24, 100, 32);
  AdPopover popover;
  popover.setSourceWidget(&trigger);
  popover.setText(QStringLiteral("Fallback content"));
  QPointer<QWidget> title = new QPushButton(QStringLiteral("Title"));
  QPointer<QWidget> content = new QPushButton(QStringLiteral("Content"));
  popover.setTitleWidget(title);
  popover.setContentWidget(content);
  host.show();
  popover.show();
  QPointer<QWidget> surface = findSurface(QStringLiteral("adpopover-surface"), true);
  QVERIFY(surface);
  QVERIFY(surface->isAncestorOf(title));
  QVERIFY(surface->isAncestorOf(content));

  delete surface.data();
  QVERIFY(surface.isNull());
  QVERIFY(!popover.isVisible());
  QVERIFY(title);
  QVERIFY(content);
  QCOMPARE(popover.titleWidget(), title.data());
  QCOMPARE(popover.contentWidget(), content.data());
  popover.show();
  QPointer<QWidget> replacement = findSurface(QStringLiteral("adpopover-surface"), true);
  QVERIFY(replacement);
  QVERIFY(replacement->isAncestorOf(title));
  QVERIFY(replacement->isAncestorOf(content));
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  QPointer<QWidget> latest = findSurface(QStringLiteral("adpopover-surface"), true);
  QVERIFY(latest);
  QVERIFY(latest != replacement);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(replacement.isNull());
  QVERIFY(latest);
  QVERIFY(popover.isVisible());
  QVERIFY(latest->isAncestorOf(title));
  QVERIFY(latest->isAncestorOf(content));
}

void QtToolPopupTest::popoverFactoryAllowsOwnerDeletion() {
  for (int entryPoint = 0; entryPoint < 5; ++entryPoint) {
    QWidget host;
    host.resize(640, 360);
    QPushButton trigger(QStringLiteral("Open"), &host);
    trigger.setGeometry(24, 24, 100, 32);
    QPointer<AdPopover> popover = new AdPopover;
    popover->setSourceWidget(&trigger);
    popover->setTriggers(AdPopover::Trigger::Click);
    if (entryPoint == 2) {
      popover->setVisibilityPolicy(AdPopover::VisibilityPolicy::Manual);
    }
    if (entryPoint == 4) {
      connect(popover, &AdPopover::contentWidgetChanged, &host, [&](QWidget* content) {
        if (content) {
          delete popover.data();
        }
      });
    }
    int creations = 0;
    popover->setContentFactory([&]() -> QWidget* {
      ++creations;
      if (entryPoint == 4) {
        return new QWidget;
      }
      delete popover.data();
      return nullptr;
    });
    host.show();
    if (entryPoint == 0) {
      popover->preparePopup();
    } else if (entryPoint == 3) {
      QTest::mouseClick(&trigger, Qt::LeftButton);
    } else {
      popover->show();
    }
    QCOMPARE(creations, 1);
    QVERIFY(popover.isNull());
    QTest::mouseClick(&trigger, Qt::LeftButton);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }
}

void QtToolPopupTest::popoverShowGuardAllowsOwnerDeletion() {
  QWidget host;
  host.resize(640, 360);
  QPushButton trigger(QStringLiteral("Open"), &host);
  trigger.setGeometry(24, 24, 100, 32);
  QPointer<AdPopover> popover = new AdPopover;
  popover->setSourceWidget(&trigger);
  popover->setText(QStringLiteral("Guarded popup"));
  int checks = 0;
  popover->setSurfaceShowGuard([&](QWidget*) {
    ++checks;
    delete popover.data();
    return true;
  });
  host.show();
  popover->show();
  QCOMPARE(checks, 1);
  QVERIFY(popover.isNull());
  QTest::mouseClick(&trigger, Qt::LeftButton);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void QtToolPopupTest::popoverVisibilityObserverAllowsOwnerDeletion() {
  for (bool deleteOnShow : {false, true}) {
    QWidget host;
    host.resize(640, 360);
    QPushButton trigger(QStringLiteral("Open"), &host);
    trigger.setGeometry(24, 24, 100, 32);
    QPointer<AdPopover> popover = new AdPopover;
    popover->setSourceWidget(&trigger);
    popover->setText(QStringLiteral("Observed popup"));
    connect(popover, &AdPopover::visibleChanged, &host, [&](bool visible) {
      if (visible == deleteOnShow) {
        delete popover.data();
      }
    });
    host.show();
    popover->show();
    if (!deleteOnShow) {
      QVERIFY(popover);
      popover->hide();
    }
    QVERIFY(popover.isNull());
    QTest::mouseClick(&trigger, Qt::LeftButton);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }
}

void QtToolPopupTest::popoverOpeningPrecedesSurfaceVisibility() {
  for (auto layer : {AdPopover::PopupLayerMode::InWindow, AdPopover::PopupLayerMode::QtTool}) {
    QWidget host;
    host.resize(640, 360);
    QPushButton trigger(QStringLiteral("Open"), &host);
    trigger.setGeometry(24, 24, 100, 32);
    AdPopover popover;
    popover.setSourceWidget(&trigger);
    popover.setTriggers(AdPopover::Trigger::Click);
    popover.setPopupLayerMode(layer);
    popover.setText(QStringLiteral("Alignment options"));
    QStringList transitions;
    connect(&popover, &AdPopover::popupOpening, &host, [&] {
      QVERIFY(!popover.surfaceWidget() || !popover.surfaceWidget()->isVisible());
      // A retained content owner may update its style before each presentation.
      popover.setMaximumWidth(popover.maximumWidth() + 1);
      popover.refreshPopupLayout();
      QVERIFY(!popover.surfaceWidget() || !popover.surfaceWidget()->isVisible());
      transitions.append(QStringLiteral("opening"));
    });
    connect(&popover, &AdPopover::visibleChanged, &host, [&](bool visible) {
      transitions.append(visible ? QStringLiteral("visible") : QStringLiteral("hidden"));
    });
    host.show();
    popover.preparePopup();
    QVERIFY(transitions.isEmpty());
    popover.show();
    QCOMPARE(transitions, QStringList({QStringLiteral("opening"), QStringLiteral("visible")}));
    popover.show();
    popover.refreshPopupLayout();
    QCOMPARE(transitions.size(), 2);
    popover.hide();
    transitions.clear();
    QTest::mouseClick(&trigger, Qt::LeftButton);
    QCOMPARE(transitions, QStringList({QStringLiteral("opening"), QStringLiteral("visible")}));
    popover.hide();
    QCOMPARE(transitions.last(), QStringLiteral("hidden"));
  }
}

void QtToolPopupTest::popoverOpeningObserverAllowsOwnerDeletion() {
  QWidget host;
  host.resize(640, 360);
  QPushButton trigger(QStringLiteral("Open"), &host);
  trigger.setGeometry(24, 24, 100, 32);
  QPointer<AdPopover> popover = new AdPopover;
  popover->setSourceWidget(&trigger);
  popover->setText(QStringLiteral("Observed popup"));
  connect(popover, &AdPopover::popupOpening, &host, [&] { delete popover.data(); });
  host.show();
  popover->show();
  QVERIFY(popover.isNull());
  QTest::mouseClick(&trigger, Qt::LeftButton);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void QtToolPopupTest::popoverShowEventAllowsOwnerDeletion() {
  class DeletionFilter final : public QObject {
   public:
    std::function<void()> onShow;
    bool eventFilter(QObject* watched, QEvent* event) override {
      if (event->type() != QEvent::Show) {
        return false;
      }
      const QPointer<QObject> receiver(watched);
      onShow();
      return receiver.isNull();
    }
  };

  for (const auto layer :
       {AdPopover::PopupLayerMode::InWindow, AdPopover::PopupLayerMode::QtTool}) {
    QWidget host;
    host.resize(640, 360);
    QPushButton trigger(QStringLiteral("Open"), &host);
    trigger.setGeometry(24, 24, 100, 32);
    QPointer<AdPopover> popover = new AdPopover;
    popover->setSourceWidget(&trigger);
    popover->setPopupLayerMode(layer);
    popover->setText(QStringLiteral("Observed popup"));
    host.show();
    popover->preparePopup();
    QPointer<QWidget> surface = findSurface(QStringLiteral("adpopover-surface"));
    QVERIFY(surface);
    DeletionFilter observer;
    observer.onShow = [&]() { delete popover.data(); };
    surface->installEventFilter(&observer);
    popover->show();
    QVERIFY(popover.isNull());
    QVERIFY(surface);
    QVERIFY(!surface->isVisible());
    QTest::mouseClick(&trigger, Qt::LeftButton);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  }
}

void QtToolPopupTest::popoverPropertyObserversAllowOwnerDeletion() {
  const auto verify = [&](auto signal, const auto& change) {
    QWidget host;
    host.resize(640, 360);
    QPushButton trigger(QStringLiteral("Open"), &host);
    QPointer<AdPopover> popover = new AdPopover;
    popover->setSourceWidget(&trigger);
    popover->setText(QStringLiteral("Initial content"));
    int notifications = 0;
    connect(popover, signal, &host, [&]() {
      ++notifications;
      delete popover.data();
    });
    change(popover.data(), &host);
    QCOMPARE(notifications, 1);
    QVERIFY(popover.isNull());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  };

  verify(&AdPopover::placementChanged,
         [](auto* p, QWidget*) { p->setPlacement(AdPopover::Placement::Left); });
  verify(&AdPopover::triggersChanged,
         [](auto* p, QWidget*) { p->setTriggers(AdPopover::Trigger::Click); });
  verify(&AdPopover::retainNativeSurfaceOnHideChanged, [](auto* p, QWidget*) {
    p->setRetainNativeSurfaceOnHide(!p->retainNativeSurfaceOnHide());
  });
  verify(&AdPopover::visibilityPolicyChanged,
         [](auto* p, QWidget*) { p->setVisibilityPolicy(AdPopover::VisibilityPolicy::Manual); });
  verify(&AdPopover::popupLifetimeChanged,
         [](auto* p, QWidget*) { p->setPopupLifetime(AdPopover::PopupLifetime::RecreateOnOpen); });
  verify(&AdPopover::destroyOnHiddenChanged,
         [](auto* p, QWidget*) { p->setDestroyOnHidden(true); });
  verify(&AdPopover::popupLayerModeChanged,
         [](auto* p, QWidget*) { p->setPopupLayerMode(AdPopover::PopupLayerMode::QtTool); });
  verify(&AdPopover::defaultVisibleChanged, [](auto* p, QWidget*) { p->setDefaultVisible(true); });
  verify(&AdPopover::autoAdjustOverflowChanged,
         [](auto* p, QWidget*) { p->setAutoAdjustOverflow(!p->autoAdjustOverflow()); });
  verify(&AdPopover::arrowVisibleChanged,
         [](auto* p, QWidget*) { p->setArrowVisible(!p->arrowVisible()); });
  verify(&AdPopover::arrowPointAtCenterChanged,
         [](auto* p, QWidget*) { p->setArrowPointAtCenter(!p->arrowPointAtCenter()); });
  verify(&AdPopover::hoverOpenDelayMsChanged,
         [](auto* p, QWidget*) { p->setHoverOpenDelayMs(p->hoverOpenDelayMs() + 1); });
  verify(&AdPopover::hoverCloseDelayMsChanged,
         [](auto* p, QWidget*) { p->setHoverCloseDelayMs(p->hoverCloseDelayMs() + 1); });
  verify(&AdPopover::enabledChanged, [](auto* p, QWidget*) { p->setEnabled(false); });
  verify(&AdPopover::titleChanged,
         [](auto* p, QWidget*) { p->setTitle(QStringLiteral("Changed title")); });
  verify(&AdPopover::textChanged,
         [](auto* p, QWidget*) { p->setText(QStringLiteral("Changed content")); });
  verify(&AdPopover::sourceWidgetChanged, [](auto* p, QWidget* host) { p->setSourceWidget(host); });
  verify(&AdPopover::anchorWidgetChanged, [](auto* p, QWidget* host) { p->setAnchorWidget(host); });
  verify(&AdPopover::titleWidgetChanged, [](auto* p, QWidget*) { p->setTitleWidget(new QWidget); });
  verify(&AdPopover::contentWidgetChanged,
         [](auto* p, QWidget*) { p->setContentWidget(new QWidget); });
  verify(&AdPopover::titleFontChanged, [](auto* p, QWidget*) {
    QFont font = p->titleFont();
    font.setBold(!font.bold());
    p->setTitleFont(font);
  });
  verify(&AdPopover::textFontChanged, [](auto* p, QWidget*) {
    QFont font = p->textFont();
    font.setBold(!font.bold());
    p->setTextFont(font);
  });
  verify(&AdPopover::backgroundColorChanged,
         [](auto* p, QWidget*) { p->setBackgroundColor(Qt::magenta); });
  verify(&AdPopover::borderColorChanged, [](auto* p, QWidget*) { p->setBorderColor(Qt::magenta); });
  verify(&AdPopover::titleColorChanged, [](auto* p, QWidget*) { p->setTitleColor(Qt::magenta); });
  verify(&AdPopover::textColorChanged, [](auto* p, QWidget*) { p->setTextColor(Qt::magenta); });
  verify(&AdPopover::contentMarginsChanged, [](auto* p, QWidget*) {
    p->setContentMargins(p->contentMargins() + QMargins(1, 1, 1, 1));
  });
  verify(&AdPopover::titleMinimumWidthChanged,
         [](auto* p, QWidget*) { p->setTitleMinimumWidth(p->titleMinimumWidth() + 1); });
  verify(&AdPopover::maximumWidthChanged,
         [](auto* p, QWidget*) { p->setMaximumWidth(p->maximumWidth() + 1); });
  verify(&AdPopover::zIndexChanged, [](auto* p, QWidget*) { p->setZIndex(p->zIndex() + 1); });
  verify(&AdPopover::cornerRadiusChanged,
         [](auto* p, QWidget*) { p->setCornerRadius(p->cornerRadius() + 1); });
  verify(&AdPopover::borderWidthChanged,
         [](auto* p, QWidget*) { p->setBorderWidth(p->borderWidth() + 1); });
  verify(&AdPopover::arrowSizeChanged,
         [](auto* p, QWidget*) { p->setArrowSize(p->arrowSize() + 1); });
  verify(&AdPopover::popupOffsetChanged,
         [](auto* p, QWidget*) { p->setPopupOffset(p->popupOffset() + 1); });
}

void QtToolPopupTest::recreateLifetimeStillDestroysPopupSurface() {
  QWidget host;
  host.resize(640, 360);
  auto* trigger = new QPushButton(QStringLiteral("Open"), &host);
  trigger->setGeometry(24, 24, 100, 32);

  AdPopover popover;
  popover.setSourceWidget(trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover.setPopupLifetime(AdPopover::PopupLifetime::RecreateOnOpen);
  popover.setText(QStringLiteral("Popover content"));

  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  popover.show();
  QTRY_VERIFY(popover.isVisible());
  QPointer<QWidget> firstSurface = findSurface(QStringLiteral("adpopover-surface"));
  QVERIFY(firstSurface);
  QTRY_VERIFY(firstSurface->isVisible());

  popover.hide();
  QTRY_VERIFY(!popover.isVisible());
  QTRY_VERIFY(firstSurface.isNull());

  popover.show();
  QTRY_VERIFY(popover.isVisible());
  QWidget* secondSurface = findSurface(QStringLiteral("adpopover-surface"));
  QVERIFY(secondSurface);
}

void QtToolPopupTest::retainedPopupCachesFollowVisibilityAndStayComponentLocal() {
  QWidget host;
  host.resize(640, 360);
  adqt::widgets::detail::OverlayPopupSurface first(&host);
  adqt::widgets::detail::OverlayPopupSurface second(&host);
  first.resize(180, 96);
  second.resize(180, 96);
  first.move(24, 80);
  second.move(240, 80);

  QVERIFY(!adqt::widgets::detail::OverlayPopupSurfaceTestAccess::hasPathCache(first));
  QVERIFY(!adqt::widgets::detail::OverlayPopupSurfaceTestAccess::hasShadowCache(first));

  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));
  first.show();
  second.show();
  QTRY_VERIFY(first.isVisible() && second.isVisible());
  QTRY_VERIFY(adqt::widgets::detail::OverlayPopupSurfaceTestAccess::pathCacheValid(first));
  QTRY_VERIFY(adqt::widgets::detail::OverlayPopupSurfaceTestAccess::shadowCacheValid(first));
  QTRY_VERIFY(adqt::widgets::detail::OverlayPopupSurfaceTestAccess::pathCacheValid(second));
  QTRY_VERIFY(adqt::widgets::detail::OverlayPopupSurfaceTestAccess::shadowCacheValid(second));

  first.hide();
  QTRY_VERIFY(!first.isVisible());
  QVERIFY(!first.containsInteractiveLocalPos(QPointF(40.0, 40.0)));
  QVERIFY(!adqt::widgets::detail::OverlayPopupSurfaceTestAccess::hasPathCache(first));
  QVERIFY(!adqt::widgets::detail::OverlayPopupSurfaceTestAccess::hasShadowCache(first));
  QVERIFY(adqt::widgets::detail::OverlayPopupSurfaceTestAccess::pathCacheValid(second));
  QVERIFY(adqt::widgets::detail::OverlayPopupSurfaceTestAccess::shadowCacheValid(second));

  first.show();
  QTRY_VERIFY(first.isVisible());
  QTRY_VERIFY(adqt::widgets::detail::OverlayPopupSurfaceTestAccess::pathCacheValid(first));
  QTRY_VERIFY(adqt::widgets::detail::OverlayPopupSurfaceTestAccess::shadowCacheValid(first));
}

void QtToolPopupTest::popoverDestructionAllowsUiEvents() {
  for (const auto layer :
       {AdPopover::PopupLayerMode::InWindow, AdPopover::PopupLayerMode::QtTool}) {
    for (int state = 0; state < 3; ++state) {
      QWidget host;
      host.resize(640, 360);
      QPushButton trigger(QStringLiteral("Open"), &host);
      trigger.setGeometry(24, 24, 100, 32);
      auto* popover = new AdPopover;
      popover->setSourceWidget(&trigger);
      popover->setTriggers(AdPopover::Trigger::Click);
      popover->setPopupLayerMode(layer);
      popover->setText(QStringLiteral("Popup content"));
      host.show();
      if (state > 0) popover->show();
      if (state == 2) popover->hide();

      bool replacementShown = false;
      connect(popover, &QObject::destroyed, &host, [&]() {
        // Destruction observers may immediately update the UI. The popup's application
        // filter must no longer call its delegate after the derived destructor returns.
        QTest::mouseClick(&trigger, Qt::LeftButton);
        QWidget replacement;
        replacement.show();
        replacementShown = replacement.isVisible();
      });
      delete popover;
      QVERIFY(replacementShown);
      QVERIFY(!findSurface(QStringLiteral("adpopover-surface"), true));
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
  }
}

void QtToolPopupTest::tooltipDestructionAllowsUiEvents() {
  for (const auto layer :
       {AdTooltip::LayerMode::InWindow, AdTooltip::LayerMode::TopLevelTransient}) {
    for (int state = 0; state < 3; ++state) {
      QWidget host;
      host.resize(640, 360);
      QPushButton target(QStringLiteral("Target"), &host);
      target.setGeometry(24, 24, 100, 32);
      auto* tooltip = new AdTooltip;
      tooltip->setTargetWidget(&target);
      tooltip->setLayerMode(layer);
      tooltip->setTriggers(AdTooltip::Trigger::Click);
      tooltip->setText(QStringLiteral("Tooltip content"));
      host.show();
      if (state > 0) tooltip->show();
      if (state == 2) tooltip->hide();

      bool replacementShown = false;
      // Observe child lifetimes as UI integrations can do. The delegate is a child
      // of AdTooltip, and its own children must not observe input after it is torn down.
      for (QObject* child : tooltip->findChildren<QObject*>()) {
        connect(child, &QObject::destroyed, &host, [&]() {
          QTest::mouseClick(&target, Qt::LeftButton);
          QWidget replacement;
          replacement.show();
          replacementShown = replacement.isVisible();
        });
      }
      delete tooltip;
      QVERIFY(replacementShown);
      QVERIFY(!findSurface(QStringLiteral("adtooltip-surface"), true));
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }
  }
}

void QtToolPopupTest::datePickerDestructionAllowsUiEvents() {
  for (const auto layer :
       {AdDatePicker::PopupLayerMode::InWindow, AdDatePicker::PopupLayerMode::QtTool}) {
    for (int state = 0; state < 3; ++state) {
      QWidget host;
      host.resize(760, 360);
      QPushButton trigger(QStringLiteral("Target"), &host);
      trigger.setGeometry(400, 24, 100, 32);
      host.show();
      const auto verifyDestruction = [&](auto* picker) {
        picker->setGeometry(24, 24, 320, 32);
        picker->setPopupLayerMode(layer);
        picker->show();
        if (state > 0) picker->showPopup();
        if (state == 2) picker->hidePopup();
        int notifications = 0;
        for (QObject* child : picker->template findChildren<QObject*>()) {
          connect(child, &QObject::destroyed, &host, [&]() {
            ++notifications;
            QTest::mouseClick(&trigger, Qt::LeftButton);
            QWidget replacement;
            replacement.show();
          });
        }
        delete picker;
        QVERIFY(notifications > 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
      };
      verifyDestruction(new AdDatePicker(&host));
      verifyDestruction(new AdDateRangePicker(&host));
    }
  }
}

void QtToolPopupTest::datePickerPopupReplacementAllowsOwnerDeletion() {
  for (const auto layer :
       {AdDatePicker::PopupLayerMode::InWindow, AdDatePicker::PopupLayerMode::QtTool}) {
    for (int replacement = 0; replacement < 3; ++replacement) {
      QWidget host;
      host.resize(760, 360);
      host.show();
      const auto verify = [&](auto* picker, auto signal) {
        picker->setGeometry(24, 24, 320, 32);
        picker->setPopupLayerMode(layer);
        picker->show();
        picker->showPopup();
        QVERIFY(picker->popupVisible());
        QPointer<QObject> lifetime(picker);
        int notifications = 0;
        connect(picker, signal, &host, [&](bool visible) {
          if (!visible) {
            ++notifications;
            delete picker;
          }
        });
        if (replacement == 0) {
          picker->setPopupLayerMode(layer == AdDatePicker::PopupLayerMode::InWindow
                                        ? AdDatePicker::PopupLayerMode::QtTool
                                        : AdDatePicker::PopupLayerMode::InWindow);
        } else if (replacement == 1) {
          picker->clearPopupContentWrapperFactory();
        } else {
          picker->clearPanelComponentFactory();
        }
        QCOMPARE(notifications, 1);
        QVERIFY(lifetime.isNull());
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
      };
      verify(new AdDatePicker(&host), &AdDatePicker::popupVisibleChanged);
      verify(new AdDateRangePicker(&host), &AdDateRangePicker::popupVisibleChanged);
    }
  }
}

void QtToolPopupTest::retainedFactoryContentIsLazyAndOwnerBound() {
  QWidget host;
  host.resize(640, 360);
  auto* trigger = new QPushButton(QStringLiteral("Open"), &host);
  trigger->setGeometry(24, 24, 100, 32);
  auto* popover = new AdPopover(trigger);
  popover->setSourceWidget(trigger);
  popover->setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);

  int creationCount = 0;
  popover->setContentFactory([&creationCount]() {
    ++creationCount;
    auto* content = new QWidget;
    content->setFixedSize(120, 48);
    return content;
  });
  QCOMPARE(popover->contentWidget(), nullptr);
  QCOMPARE(creationCount, 0);

  bool contentExistedWhenShown = false;
  connect(popover, &AdPopover::visibleChanged, popover,
          [popover, &contentExistedWhenShown](bool value) {
            if (value) {
              contentExistedWhenShown = popover->contentWidget() != nullptr;
            }
          });
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  popover->show();
  QTRY_VERIFY(popover->isVisible());
  QCOMPARE(creationCount, 1);
  QVERIFY(contentExistedWhenShown);
  QPointer<QWidget> retainedContent = popover->contentWidget();
  QVERIFY(retainedContent);

  popover->hide();
  QTRY_VERIFY(!popover->isVisible());
  QCOMPARE(popover->contentWidget(), retainedContent.data());
  QVERIFY(retainedContent);

  popover->show();
  QTRY_VERIFY(popover->isVisible());
  QCOMPARE(creationCount, 1);
  QCOMPARE(popover->contentWidget(), retainedContent.data());

  delete popover;
  QTRY_VERIFY(retainedContent.isNull());
}

void QtToolPopupTest::recreateFactoryContentIsReleasedAfterHide() {
  QWidget host;
  host.resize(640, 360);
  auto* trigger = new QPushButton(QStringLiteral("Open"), &host);
  trigger->setGeometry(24, 24, 100, 32);
  AdPopover popover;
  popover.setSourceWidget(trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);

  int creationCount = 0;
  popover.setContentFactory(
      [&creationCount]() {
        auto* content = new QWidget;
        content->setFixedSize(120, 48);
        content->setProperty("factoryGeneration", ++creationCount);
        auto* button = new QPushButton(QStringLiteral("Option"), content);
        button->setGeometry(8, 8, 80, 28);
        return content;
      },
      AdPopover::FactoryContentLifetime::RecreateOnOpen);
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  popover.show();
  QTRY_VERIFY(popover.isVisible());
  QCOMPARE(creationCount, 1);
  QPointer<QWidget> firstContent = popover.contentWidget();
  QPointer<QPushButton> firstButton = firstContent->findChild<QPushButton*>();
  QVERIFY(firstContent && firstButton);

  popover.hide();
  QTRY_VERIFY(!popover.isVisible());
  QCOMPARE(popover.contentWidget(), nullptr);
  QTRY_VERIFY(firstContent.isNull());
  QTRY_VERIFY(firstButton.isNull());

  popover.show();
  QTRY_VERIFY(popover.isVisible());
  QCOMPARE(creationCount, 2);
  QVERIFY(popover.contentWidget());
  QCOMPARE(popover.contentWidget()->property("factoryGeneration").toInt(), 2);
  QVERIFY(popover.contentWidget()->findChild<QPushButton*>());
}

void QtToolPopupTest::releasePopoverResourcesBetweenSessions() {
  QWidget host;
  host.resize(640, 360);
  QPushButton trigger(QStringLiteral("Open"), &host);
  trigger.setGeometry(230, 90, 100, 32);
  AdPopover popover(&trigger);
  popover.setSourceWidget(&trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover.setHoverOpenDelayMs(50);
  int creations = 0;
  popover.setContentFactory([&creations]() {
    auto* content = new QWidget;
    content->setFixedSize(120, 48);
    content->setProperty("creation", ++creations);
    return content;
  });
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  for (int attempt = 0; attempt < 3; ++attempt) {
    if (attempt == 0) {
      popover.preparePopup();
      QVERIFY(!popover.isVisible());
    } else {
      popover.show();
      QTRY_VERIFY(popover.surfaceWidget() && popover.surfaceWidget()->isVisible());
      QVERIFY(popover.surfaceWidget()->windowHandle());
      if (attempt == 1) {
        popover.hide();
      }
    }
    QPointer<QWidget> content = popover.contentWidget();
    QPointer<QWidget> surface = popover.surfaceWidget();
    QPointer<QWindow> native = surface->windowHandle();
    QVERIFY(content && surface);
    popover.releasePopupResources();
    QVERIFY(!popover.isVisible() && !popover.surfaceWidget() && !popover.contentWidget());
    QVERIFY(!surface->isVisible());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(!content && !surface && !native);
  }
  QCOMPARE(creations, 3);

  // Exercise hover deadlines with a synthetic pointer that cannot leave the test window.
  if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
    QTest::mouseMove(&host, QPoint(10, 300));
    QTest::mouseMove(&trigger, trigger.rect().center());
    popover.releasePopupResources();
    QTest::qWait(100);
    QCOMPARE(creations, 3);
    QVERIFY(!popover.isVisible());

    QTest::mouseMove(&host, QPoint(10, 300));
    QTest::mouseMove(&trigger, trigger.rect().center());
  } else {
    popover.show();
  }
  QTRY_VERIFY(popover.isVisible());
  QCOMPARE(popover.contentWidget()->property("creation").toInt(), 4);

  popover.releasePopupResources();
  if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
    QTest::mouseMove(&host, QPoint(10, 300));
    QTest::mouseMove(&trigger, trigger.rect().center());
  }
  connect(&popover, &AdPopover::popupOpening, &popover, &AdPopover::releasePopupResources,
          Qt::SingleShotConnection);
  popover.show();
  QTest::qWait(2 * popover.hoverOpenDelayMs());
  QVERIFY(!popover.isVisible() && !popover.surfaceWidget() && !popover.contentWidget());
  QCOMPARE(creations, 4);

  if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
    QTest::mouseMove(&host, QPoint(10, 300));
    QTest::mouseMove(&trigger, trigger.rect().center());
    QTRY_VERIFY(popover.isVisible());
    QCOMPARE(creations, 5);
  }
}

void QtToolPopupTest::popoverContentReparentingCanDeleteOwnerDuringRelease() {
  QWidget host;
  host.resize(640, 360);
  QPushButton trigger(QStringLiteral("Open"), &host);
  trigger.setGeometry(230, 90, 100, 32);
  QPointer<AdPopover> popover = new AdPopover(&trigger);
  popover->setSourceWidget(&trigger);
  popover->setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover->setRetainNativeSurfaceOnHide(true);
  auto* content = new QLabel(QStringLiteral("Content"));
  popover->setContentWidget(content);
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));
  popover->show();

  QPointer<QWidget> surface = popover->surfaceWidget();
  QVERIFY(surface && surface->isVisible());
  QPointer<QWindow> native = surface->windowHandle();
  QVERIFY(native);
  ReleaseOnEvent filter(QEvent::ParentChange, [&] { delete popover.data(); });
  content->installEventFilter(&filter);
  popover->releasePopupResources();
  QVERIFY(filter.released && !popover);

  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(!surface && !native);
}

void QtToolPopupTest::popoverFactoryContentEventsCanReleaseSurface() {
  for (const auto event : {QEvent::Hide, QEvent::ParentChange}) {
    QWidget host;
    host.resize(640, 360);
    QPushButton trigger(QStringLiteral("Open"), &host);
    trigger.setGeometry(230, 90, 100, 32);
    AdPopover popover(&trigger);
    popover.setSourceWidget(&trigger);
    popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);

    ReleaseOnEvent filter(event, [&] { popover.releasePopupResources(); });
    QPointer<QLabel> content;
    popover.setContentFactory([&]() {
      content = new QLabel(QStringLiteral("Content"), &host);
      content->show();
      if (!filter.released) {
        content->installEventFilter(&filter);
      }
      return content.data();
    });
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));

    popover.show();
    QVERIFY(filter.released);
    QVERIFY(!popover.isVisible() && !popover.surfaceWidget() && !popover.contentWidget());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(!content);

    popover.show();
    QVERIFY(content && popover.contentWidget() == content && popover.isVisible());
    QVERIFY(popover.surfaceWidget() && popover.surfaceWidget()->isVisible());
  }
}

void QtToolPopupTest::releaseSelectResourcesBetweenSessions() {
  QWidget host;
  host.resize(640, 360);
  AdSelect select(&host);
  select.setGeometry(24, 24, 180, 32);
  select.setPopupLayerMode(AdSelect::PopupLayerMode::QtTool);
  select.setOptions({makeOption(QStringLiteral("one"), QStringLiteral("One")),
                     makeOption(QStringLiteral("two"), QStringLiteral("Two"))});
  select.setCurrentValue(QStringLiteral("two"));
  select.setPopupExtraContentFactory([](QWidget* parent) { return new QLabel(parent); });
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  select.showPopup();
  QTRY_VERIFY(select.popupVisible());
  QPointer<QWidget> oldSurface = selectPopupSurface(select);
  QPointer<QListView> oldView = select.view();
  QPointer<QWindow> oldNative = oldSurface->windowHandle();
  QVERIFY(oldNative);
  select.hidePopup();
  select.releasePopupResources();
  select.showPopup();
  QTRY_VERIFY(select.popupVisible());
  QVERIFY(select.view() != oldView);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(!oldSurface && !oldView && !oldNative);
  QVERIFY(select.popupVisible() && selectPopupSurface(select)->isVisible());
  QCOMPARE(select.currentValue(), QVariant(QStringLiteral("two")));

  select.releasePopupResources();
  connect(&select, &AdSelect::popupOpening, &select, &AdSelect::releasePopupResources,
          Qt::SingleShotConnection);
  select.showPopup();
  QVERIFY(!select.popupVisible());
}

void QtToolPopupTest::selectCurrentRowChangeCanReleaseSurface() {
  QWidget host;
  AdSelect select(&host);
  select.setPopupLayerMode(AdSelect::PopupLayerMode::QtTool);
  select.setOptions({makeOption(QStringLiteral("one"), QStringLiteral("One")),
                     makeOption(QStringLiteral("two"), QStringLiteral("Two"))});
  select.setCurrentValue(QStringLiteral("two"));
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  for (bool reopen : {false, true}) {
    QPointer<QListView> retired = select.view();
    connect(
        retired->selectionModel(), &QItemSelectionModel::currentChanged, &select,
        [&] {
          select.releasePopupResources();
          if (reopen) select.showPopup();
        },
        Qt::SingleShotConnection);
    select.showPopup();
    QCOMPARE(select.popupVisible(), reopen);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(!retired);
    if (reopen) {
      QCOMPARE(select.view()->currentIndex().data().toString(), QStringLiteral("Two"));
    }
  }
}

void QtToolPopupTest::selectPaletteChangeCanReleaseSurface() {
  QWidget host;
  host.resize(640, 360);
  AdSelect select(&host);
  select.setGeometry(24, 24, 180, 32);
  select.setPopupLayerMode(AdSelect::PopupLayerMode::QtTool);
  select.setOptions({makeOption(QStringLiteral("one"), QStringLiteral("One"))});
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  select.showPopup();
  AdSelect::SemanticStyles styles;
  for (const QString& name :
       {QStringLiteral("adselect-list-scroll"), QStringLiteral("adselect-list")}) {
    QPointer<QWidget> surface = selectPopupSurface(select);
    QVERIFY(surface && surface->isVisible());
    auto* target = surface->findChild<QWidget*>(name);
    QVERIFY(target);
    ReleaseOnEvent filter(QEvent::PaletteChange, [&] { select.releasePopupResources(); });
    target->installEventFilter(&filter);

    const QColor background =
        name == QStringLiteral("adselect-list-scroll") ? Qt::cyan : Qt::magenta;
    styles.popup.backgroundColor = background;
    select.setSemanticStyles(styles);
    QVERIFY(filter.released && !select.popupVisible());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(!surface);

    select.showPopup();
    QVERIFY(select.popupVisible() && selectPopupSurface(select)->isVisible());
    QCOMPARE(select.view()->palette().color(QPalette::Base), background);
  }
}

void QtToolPopupTest::selectPopupFactoryCanReleaseSurface() {
  QWidget host;
  host.resize(640, 360);
  AdSelect select(&host);
  select.setGeometry(24, 24, 180, 32);
  select.setPopupLayerMode(AdSelect::PopupLayerMode::QtTool);
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  QPointer<QWidget> retiredSurface;
  QPointer<QLabel> retiredContent;
  select.setPopupExtraContentFactory([&](QWidget* parent) {
    retiredSurface = parent;
    select.releasePopupResources();
    retiredContent = new QLabel;
    return retiredContent.data();
  });
  select.showPopup();
  QVERIFY(!select.popupVisible());
  QVERIFY(retiredSurface && !retiredSurface->isVisible() && retiredContent);

  select.setPopupExtraContentFactory([](QWidget* parent) { return new QLabel(parent); });
  select.showPopup();
  QTRY_VERIFY(select.popupVisible());
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(!retiredSurface && !retiredContent && select.popupVisible());
}

void QtToolPopupTest::selectPopupContentEventsCanReleaseSurface() {
  for (const auto event : {QEvent::Hide, QEvent::ParentChange}) {
    QWidget host;
    host.resize(640, 360);
    AdSelect select(&host);
    select.setGeometry(24, 24, 180, 32);
    select.setPopupLayerMode(AdSelect::PopupLayerMode::QtTool);
    QPointer<QLabel> oldFooter;
    select.setPopupExtraContentFactory([&](QWidget* parent) {
      oldFooter = new QLabel(parent);
      return oldFooter.data();
    });
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    select.showPopup();
    QVERIFY(select.popupVisible() && oldFooter && oldFooter->isVisible());
    QPointer<QWidget> oldSurface = selectPopupSurface(select);

    ReleaseOnEvent filter(event, [&] { select.releasePopupResources(); });
    if (event == QEvent::Hide) {
      oldFooter->installEventFilter(&filter);
    }
    QPointer<QLabel> replacement;
    select.setPopupExtraContentFactory([&](QWidget*) {
      replacement = new QLabel;
      if (event == QEvent::ParentChange && !filter.released) {
        replacement->installEventFilter(&filter);
      }
      return replacement.data();
    });
    QVERIFY(filter.released);
    QVERIFY(!select.popupVisible());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(!oldSurface && !oldFooter && !replacement);

    select.showPopup();
    QVERIFY(select.popupVisible() && replacement && replacement->isVisible());
  }
}

void QtToolPopupTest::selectEmptyContentEventsCanReleaseSurface() {
  for (const auto event : {QEvent::ParentChange, QEvent::Hide}) {
    QWidget host;
    host.resize(640, 360);
    AdSelect select(&host);
    select.setGeometry(24, 24, 180, 32);
    select.setPopupLayerMode(AdSelect::PopupLayerMode::QtTool);
    auto* empty = new QLabel(QStringLiteral("Empty"), &select);
    select.setNotFoundContentWidget(empty);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));
    QPointer<QWidget> oldSurface = selectPopupSurface(select);
    QVERIFY(oldSurface);

    if (event == QEvent::Hide) {
      select.showPopup();
      QVERIFY(select.popupVisible() && empty->isVisible());
    }
    ReleaseOnEvent filter(event, [&] { select.releasePopupResources(); });
    empty->installEventFilter(&filter);
    if (event == QEvent::ParentChange) {
      select.showPopup();
    } else {
      select.setOptions({makeOption(QStringLiteral("one"), QStringLiteral("One"))});
    }
    QVERIFY(filter.released);
    QVERIFY(!select.popupVisible() && !oldSurface->isVisible());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QVERIFY(!oldSurface);
    QCOMPARE(select.notFoundContentWidget(), empty);

    select.setOptions({});
    select.showPopup();
    QVERIFY(select.popupVisible() && empty->isVisible());
  }
}

void QtToolPopupTest::colorPickerCanSetValueAfterCancelingPopup() {
  using adqt::widgets::AdColorValue;
  QWidget host;
  host.resize(640, 360);
  AdColorPicker picker(&host);
  picker.setGeometry(24, 24, 90, 32);
  picker.setValue(AdColorValue::solid(Qt::red));
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));

  QSignalSpy changed(&picker, &AdColorPicker::valueChanged);
  QSignalSpy finished(&picker, &AdColorPicker::editingFinished);
  picker.setPopupVisible(true);
  QTRY_VERIFY(picker.popupVisible());
  picker.commitValue(AdColorValue::solid(Qt::magenta));
  picker.closePopupWithoutCommit();
  QVERIFY(!picker.popupVisible());
  QCOMPARE(finished.size(), 0);

  const auto nextValue = AdColorValue::solid(Qt::blue);
  picker.setValue(nextValue);
  QVERIFY(picker.value() == nextValue && picker.state()->value() == nextValue);
  QCOMPARE(changed.size(), 2);
  QCOMPARE(finished.size(), 0);

  picker.setPopupVisible(true);
  QTRY_VERIFY(picker.popupVisible());
  picker.commitValue(AdColorValue::solid(Qt::green));
  picker.setPopupVisible(false);
  QCOMPARE(finished.size(), 1);

  connect(&picker, &AdColorPicker::popupOpening, &picker, &AdColorPicker::closePopupWithoutCommit,
          Qt::SingleShotConnection);
  picker.setPopupVisible(true);
  QVERIFY(!picker.popupVisible());
}

void QtToolPopupTest::directContentRemainsCompatibleWithFactoryApi() {
  QWidget host;
  host.resize(640, 360);
  auto* trigger = new QPushButton(QStringLiteral("Open"), &host);
  trigger->setGeometry(24, 24, 100, 32);
  AdPopover popover;
  popover.setSourceWidget(trigger);
  popover.setPopupLayerMode(AdPopover::PopupLayerMode::QtTool);
  popover.setContentFactory([]() {
    auto* content = new QWidget;
    content->setFixedSize(120, 48);
    return content;
  });
  popover.setContentWidget(nullptr);
  QVERIFY(!popover.contentFactory());
  popover.setContentFactory([]() {
    auto* content = new QWidget;
    content->setFixedSize(120, 48);
    return content;
  });

  auto* directContent = new QWidget;
  directContent->setFixedSize(140, 52);
  popover.setContentWidget(directContent);
  QVERIFY(!popover.contentFactory());
  QCOMPARE(popover.contentWidget(), directContent);

  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));
  for (int cycle = 0; cycle < 2; ++cycle) {
    popover.show();
    QTRY_VERIFY(popover.isVisible());
    QCOMPARE(popover.contentWidget(), directContent);
    popover.hide();
    QTRY_VERIFY(!popover.isVisible());
    QCOMPARE(popover.contentWidget(), directContent);
  }
}

void QtToolPopupTest::colorPickerPrewarmCanBeDisabled() {
  const auto pickerPanelCount = []() {
    const QWidgetList widgets = QApplication::allWidgets();
    return static_cast<int>(std::count_if(widgets.cbegin(), widgets.cend(), [](QWidget* widget) {
      return widget && widget->objectName() == QStringLiteral("ad-color-picker-picker-panel");
    }));
  };
  const int initialPickerPanelCount = pickerPanelCount();
  QWidget host;
  host.resize(640, 360);
  auto* defaultPicker = new AdColorPicker(&host);
  defaultPicker->setGeometry(24, 24, 120, 32);
  auto* explicitPicker = new AdColorPicker(&host);
  explicitPicker->setGeometry(24, 80, 120, 32);
  explicitPicker->setPopupPrewarmEnabled(false);
  auto* hoverPicker = new AdColorPicker(&host);
  hoverPicker->setGeometry(24, 136, 120, 32);
  hoverPicker->setPopupPrewarmEnabled(false);
  hoverPicker->setTrigger(AdColorPicker::Trigger::Hover);

  QCOMPARE(defaultPicker->popupPrewarmEnabled(), true);
  QCOMPARE(explicitPicker->popupPrewarmEnabled(), false);
  host.show();
  QVERIFY(QTest::qWaitForWindowExposed(&host));
  QTRY_COMPARE(pickerPanelCount(), initialPickerPanelCount + 1);
  QTest::qWait(100);
  QCOMPARE(pickerPanelCount(), initialPickerPanelCount + 1);

  explicitPicker->setPopupVisible(true);
  QTRY_VERIFY(explicitPicker->popupVisible());
  QCOMPARE(pickerPanelCount(), initialPickerPanelCount + 2);
  explicitPicker->setPopupVisible(false);
  QTRY_VERIFY(!explicitPicker->popupVisible());

  QWidget* hoverTrigger =
      hoverPicker->findChild<QWidget*>(QStringLiteral("ad-color-picker-trigger-frame"));
  QVERIFY(hoverTrigger);
  QTest::mouseMove(&host, QPoint(400, 280));
  QTest::mouseMove(hoverTrigger, hoverTrigger->rect().center());
  QTRY_VERIFY(hoverPicker->popupVisible());
  QCOMPARE(pickerPanelCount(), initialPickerPanelCount + 3);
}

int main(int argc, char** argv) {
  QApplication application(argc, argv);
  QStringList arguments = application.arguments();
  if (arguments.removeAll(QStringLiteral("--date-picker-popup-lifetime-only")) > 0) {
    arguments.append(QStringLiteral("datePickerSurvivesPopupContainerDestructionOrder"));
    arguments.append(QStringLiteral("dateRangePickerSurvivesPopupContainerDestructionOrder"));
  }
  QtToolPopupTest test;
  return QTest::qExec(&test, arguments);
}

#include "qt_tool_popup_tests.moc"
