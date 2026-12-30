#include <QApplication>
#include <QAbstractEventDispatcher>
#include <QEventLoop>
#include <QDialog>
#include <QFileDialog>
#include <QFontDatabase>
#include <QLayout>
#include <QPointer>
#include <QPushButton>
#include <QScreen>
#include <QScopeGuard>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QToolButton>
#include <QVariant>
#include <QWidget>
#include <QVBoxLayout>
#include <QWindow>
#include <QtTest>
#include <memory>

#ifdef Q_OS_MACOS
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <objc/runtime.h>

// adqt is linked statically. Count its AppKit feedback requests without playing audio.
static int blockedClickBeeps = 0;
extern "C" void NSBeep(void) { ++blockedClickBeeps; }
#endif

#ifdef Q_OS_WIN
#include <qpa/qwindowsysteminterface.h>
#include <qt_windows.h>
#endif

#include "widgets/modal.h"
#include "widgets/switch.h"
#include "widgets/window_caption.h"
#include "theme/theme.h"
#include "widgets/form.h"
#include "icons/widget_icons.h"

using adqt::widgets::AdModal;

namespace {

constexpr auto kOverlayObjectName = "ad-modal-overlay";

#ifdef Q_OS_MACOS
struct NativeOrderRecord {
  QString title;
  NSWindowOrderingMode mode;
  NSInteger relative;
  NSWindowAnimationBehavior animation;
};
QList<NativeOrderRecord> nativeOrders;
NSWindow* ownerActivatingDuringOrderOut = nil;

void observeNativeOrdering() {
  static const bool installed = [] {
    const SEL selector = @selector(orderWindow:relativeTo:);
    const Method method = class_getInstanceMethod(NSWindow.class, selector);
    const IMP original = method_getImplementation(method);
    method_setImplementation(
        method, imp_implementationWithBlock(^(NSWindow* window, NSWindowOrderingMode mode,
                                              NSInteger relative) {
          nativeOrders.append(
              {QString::fromNSString(window.title), mode, relative, window.animationBehavior});
          if (mode == NSWindowOut && ownerActivatingDuringOrderOut) {
            // AppKit can return focus to the owner synchronously inside orderOut,
            // before QWidget clears its visible state. Reproduce that ordering.
            NSWindow* owner = ownerActivatingDuringOrderOut;
            ownerActivatingDuringOrderOut = nil;
            [NSNotificationCenter.defaultCenter
                postNotificationName:NSWindowDidBecomeKeyNotification
                              object:owner];
          }
          reinterpret_cast<void (*)(id, SEL, NSWindowOrderingMode, NSInteger)>(original)(
              window, selector, mode, relative);
        }));
    return true;
  }();
  Q_UNUSED(installed)
  nativeOrders.clear();
}

bool orderedAbove(NSWindow* window, NSWindow* owner) {
  NSArray<NSNumber*>* windows = [NSWindow windowNumbersWithOptions:0];
  const NSUInteger windowIndex = [windows indexOfObject:@(window.windowNumber)];
  const NSUInteger ownerIndex = [windows indexOfObject:@(owner.windowNumber)];
  return windowIndex != NSNotFound && ownerIndex != NSNotFound && windowIndex < ownerIndex;
}
#endif

bool nativeWindowControlsAreHidden(QWidget* surface) {
#ifdef Q_OS_MACOS
  if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
    NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
    return window && [window standardWindowButton:NSWindowCloseButton].hidden &&
           [window standardWindowButton:NSWindowMiniaturizeButton].hidden &&
           [window standardWindowButton:NSWindowZoomButton].hidden;
  }
#else
  Q_UNUSED(surface)
#endif
  return true;
}

class SurfaceLifecycleObserver : public QObject {
 public:
  int disruptions = 0;
  int orderChanges = 0;

 protected:
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::Hide || event->type() == QEvent::Show ||
        event->type() == QEvent::WinIdChange) {
      ++disruptions;
    }
    if (event->type() == QEvent::ZOrderChange) {
      ++orderChanges;
    }
    return QObject::eventFilter(watched, event);
  }
};

class ModalityObserver : public QObject {
 public:
  bool blocked = false;

 protected:
  bool eventFilter(QObject*, QEvent* event) override {
    if (event->type() == QEvent::WindowBlocked) {
      blocked = true;
    } else if (event->type() == QEvent::WindowUnblocked) {
      blocked = false;
    }
    return false;
  }
};

// Model wrapped content whose preferred height decreases at the modal width,
// without depending on the platform's font metrics.
class HeightForWidthContent : public QWidget {
 public:
  QSize sizeHint() const override { return QSize(180, 90); }
  QSize minimumSizeHint() const override { return QSize(20, 30); }
  bool hasHeightForWidth() const override { return true; }
  int heightForWidth(int width) const override { return width >= 300 ? 30 : 90; }
};

// Returns the modal dialog surface the way an external observer would find
// it: as a top-level widget. A window-mode overlay with no owner window is a
// parentless top-level dialog, so findChild() cannot be used here.
QWidget* visibleOverlaySurface(const QString& title = {}) {
  const QList<QWidget*> topLevels = QApplication::topLevelWidgets();
  for (QWidget* widget : topLevels) {
    if (widget && widget->isVisible() &&
        widget->objectName() == QString::fromLatin1(kOverlayObjectName) &&
        (title.isEmpty() || widget->windowTitle() == title)) {
      return widget;
    }
  }
  return nullptr;
}

QWidget* modalSection(QWidget* surface, const char* objectName) {
  if (surface == nullptr) {
    return nullptr;
  }
  return surface->findChild<QWidget*>(QString::fromLatin1(objectName));
}

QMargins sectionMargins(QWidget* surface, const char* objectName) {
  QWidget* section = modalSection(surface, objectName);
  if (section == nullptr || section->layout() == nullptr) {
    return {};
  }
  return section->layout()->contentsMargins();
}

// A window-mode modal must show a dialog surface even when no owner window
// can be resolved: tray-menu actions and background notifications open
// dialogs while the application has no active or visible window.
void requireOpenProducesVisibleWindow(AdModal& modal, const QString& title) {
  modal.setWindowTitle(title);
  modal.open();

  QVERIFY(modal.isOpen());
  QWidget* surface = visibleOverlaySurface(title);
  QVERIFY2(surface, "window-mode modal is open but no visible dialog surface exists");
  QVERIFY(!surface->geometry().isEmpty());

  modal.close();
  QVERIFY(!modal.isOpen());
  QVERIFY(!visibleOverlaySurface(title));
}

class TstModalWindow : public QObject {
  Q_OBJECT

 private slots:
  void initTestCase() {
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      observeNativeOrdering();
    }
#endif
  }
  // Guard the precondition shared by the tests below: no ambient window
  // state that resolveOwnerWindow() could pick up.
  void init() {
    for (QWidget* widget : QApplication::topLevelWidgets()) {
      if (widget && widget->objectName() != QString::fromLatin1(kOverlayObjectName)) {
        widget->hide();
        widget->deleteLater();
      }
    }
    qApp->processEvents();
    QVERIFY(QApplication::activeWindow() == nullptr);
  }

  void enterActivatesDefaultFooterButton_data() {
    QTest::addColumn<AdModal::Mode>("mode");
    QTest::newRow("window") << AdModal::Mode::Window;
    QTest::newRow("overlay") << AdModal::Mode::Overlay;
  }

  void enterActivatesDefaultFooterButton() {
    QFETCH(AdModal::Mode, mode);
    QWidget owner;
    owner.show();
    AdModal modal(&owner);
    modal.setMode(mode);
    modal.setClosePolicy(AdModal::ClosePolicy::Manual);
    auto* content = new QWidget;
    auto* fields = new QVBoxLayout(content);
    auto* name = new QLineEdit(content);
    auto* notes = new QPlainTextEdit(content);
    fields->addWidget(name);
    fields->addWidget(notes);
    modal.setContentWidget(content);
    modal.open();

    QSignalSpy accepted(modal.acceptButton(), &QAbstractButton::clicked);
    QSignalSpy rejected(modal.rejectButton(), &QAbstractButton::clicked);
    QTRY_VERIFY(modal.acceptButton()->hasFocus());
    name->setFocus();
    QTest::keyClick(name, Qt::Key_Return);
    QCOMPARE(accepted.size(), 1);
    notes->setFocus();
    QTest::keyClick(notes, Qt::Key_Return);
    QCOMPARE(notes->toPlainText(), QStringLiteral("\n"));
    modal.rejectButton()->setFocus();
    QTest::keyClick(modal.rejectButton(), Qt::Key_Enter, Qt::KeypadModifier);
    QCOMPARE(rejected.size(), 1);
    QCOMPARE(accepted.size(), 1);

    auto* custom = new adqt::widgets::AdButton;
    custom->setDefault(true);
    modal.setFooterWidget(custom);
    QSignalSpy customClicks(custom, &QAbstractButton::clicked);
    name->setFocus();
    QTest::keyClick(name, Qt::Key_Enter, Qt::KeypadModifier);
    QCOMPARE(customClicks.size(), 1);
    QTest::keyClick(name, Qt::Key_Return, Qt::ControlModifier);
    QKeyEvent repeat(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier, {}, true);
    QApplication::sendEvent(name, &repeat);
    custom->setEnabled(false);
    QTest::keyClick(name, Qt::Key_Return);
    custom->setEnabled(true);
    custom->setBusy(true);
    QTest::keyClick(name, Qt::Key_Return);
    custom->setBusy(false);
    modal.setFooterVisible(false);
    QTest::keyClick(name, Qt::Key_Return);
    QCOMPARE(customClicks.size(), 1);
    QCOMPARE(accepted.size(), 1);
    modal.close();
    modal.setFooterVisible(true);
    modal.open();
    QCOMPARE(custom->window()->focusWidget(), custom);
  }

  void focusedControlsHandleHeldAndBusyEnter() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    auto* button = new adqt::widgets::AdButton(content);
    auto* toggle = new adqt::widgets::AdSwitch(content);
    layout->addWidget(button);
    layout->addWidget(toggle);
    modal.setContentWidget(content);
    modal.open();
    QSignalSpy accepted(&modal, &AdModal::accepted);
    for (auto* control : QList<QAbstractButton*>{button, toggle}) {
      control->setFocus();
      QTRY_VERIFY(control->hasFocus());
      QSignalSpy clicks(control, &QAbstractButton::clicked);
      QTest::keyPress(control, Qt::Key_Return);
      for (auto type : {QEvent::KeyRelease, QEvent::KeyPress}) {
        QKeyEvent repeat(type, Qt::Key_Return, Qt::NoModifier, {}, true);
        QApplication::sendEvent(control, &repeat);
      }
      QCOMPARE(clicks.size(), 0);
      QTest::keyRelease(control, Qt::Key_Return);
      QCOMPARE(clicks.size(), 1);
      if (control == button)
        button->setBusy(true);
      else
        toggle->setLoading(true);
      QTest::keyClick(control, Qt::Key_Return);
      QCOMPARE(clicks.size(), 1);
      QCOMPARE(accepted.size(), 0);
    }
  }

#ifdef Q_OS_MACOS
  void macPlatformCaptionMetrics_data() {
    QTest::addColumn<int>("height");
    QTest::addColumn<bool>("taskbarVisible");
    QTest::newRow("standard") << 32 << true;
    QTest::newRow("compact") << 28 << true;
    QTest::newRow("tool") << 32 << false;
  }

  void macPlatformCaptionMetrics() {
    QFETCH(int, height);
    QFETCH(bool, taskbarVisible);
    auto& themes = adqt::theme::ThemeManager::instance();
    const auto original = themes.config();
    const auto restoreTheme = qScopeGuard([&] { themes.setConfig(original); });
    auto config = original;
    config.controlHeight = height;
    themes.setConfig(config);

    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowTaskbarVisible(taskbarVisible);
    modal.setWindowResizable(true);
    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowMaximizeButtonVisible(true);
    modal.setWindowTitle(QStringLiteral("Caption metrics"));
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    QVERIFY(caption);
    auto checkGeometry = [&] {
      qApp->processEvents();
      QCOMPARE(caption->height(), height);
      if (QGuiApplication::platformName() != QStringLiteral("cocoa")) return;
      NSView* view = reinterpret_cast<NSView*>(surface->winId());
      [view.superview layoutSubtreeIfNeeded];
      const NSRect content = [view convertRect:view.bounds toView:nil];
      CGFloat x = NSMinX(content) + 14;
      for (auto kind : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
        NSButton* button = [view.window standardWindowButton:kind];
        QVERIFY(button);
        const NSRect frame = [button convertRect:button.bounds toView:nil];
        QCOMPARE(NSMinX(frame), x);
        QCOMPARE(NSMaxY(content) - NSMidY(frame), height / 2.0);
        NSView* root = view.superview;
        const NSPoint center = [root convertPoint:NSMakePoint(NSMidX(frame), NSMidY(frame))
                                         fromView:nil];
        QVERIFY([[root hitTest:center] isDescendantOf:button]);
        x = NSMaxX(frame) + 6;
      }
    };
    checkGeometry();
    modal.setWindowAlwaysOnTopButtonVisible(true);
    surface->resize(surface->width() + 40, surface->height() + 20);
    checkGeometry();
    QCOMPARE(caption->pinButton()->height(), height);
    modal.setWindowTitle(QStringLiteral("Updated caption"));
    checkGeometry();
  }

  void macPlatformDialogTitleIsCentered() {
    QWidget owner;
    owner.show();
    AdModal modal(&owner, AdModal::WindowTitleBar::Platform);
    modal.setOwnerWindow(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModality(Qt::ApplicationModal);
    modal.setPreferredWidth(500);
    modal.setWindowTitle(QStringLiteral("Resize selection"));
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    QVERIFY(caption);
    QVERIFY(!modal.windowAlwaysOnTopButtonVisible());
    for (const bool showPin : {false, true, false}) {
      modal.setWindowAlwaysOnTopButtonVisible(showPin);
      qApp->processEvents();
      if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
        id title = window.accessibilityTitleUIElement;
        QVERIFY([title respondsToSelector:@selector(accessibilityFrame)]);
        const NSRect frame = [title accessibilityFrame];
        QVERIFY(NSWidth(frame) > 0);
        QVERIFY(qAbs(NSMidX(frame) - NSMidX(window.frame)) <= 1);
      } else {
        QLabel* title = caption->titleLabel();
        QVERIFY(title->isVisible() && title->alignment().testFlag(Qt::AlignHCenter));
        QCOMPARE(title->mapTo(surface, title->rect().center()).x(), surface->rect().center().x());
      }
    }
    modal.reject();
  }

  void macPlatformCloseHintPreservesTransientParent() {
    QWidget owner(nullptr, Qt::Tool | Qt::WindowStaysOnTopHint);
    QWidget toolbar(&owner, Qt::Tool | Qt::WindowStaysOnTopHint);
    owner.show();
    toolbar.show();

    AdModal modal(&owner, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModality(Qt::ApplicationModal);
    modal.setWindowTitle(QStringLiteral("Save as file"));
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    surface->windowHandle()->setTransientParent(toolbar.windowHandle());

    const WId id = surface->winId();
    const auto otherFlags = surface->windowFlags() & ~Qt::WindowCloseButtonHint;
    SurfaceLifecycleObserver observer;
    surface->installEventFilter(&observer);
    auto verifyClose = [&](bool enabled) {
      QCoreApplication::processEvents();
      QCOMPARE(observer.disruptions, 0);
      QCOMPARE(surface->winId(), id);
      QCOMPARE(surface->windowHandle()->transientParent(), toolbar.windowHandle());
      QCOMPARE(surface->windowFlags() & ~Qt::WindowCloseButtonHint, otherFlags);
      QCOMPARE(surface->windowFlags().testFlag(Qt::WindowCloseButtonHint), enabled);
      if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        NSWindow* window = reinterpret_cast<NSView*>(id).window;
        QCOMPARE(bool([window standardWindowButton:NSWindowCloseButton].enabled), enabled);
      }
    };

    verifyClose(true);
    modal.setPreset(AdModal::Preset::Confirm);
    verifyClose(false);
    modal.setPreset(AdModal::Preset::Plain);
    verifyClose(true);
    modal.setAcceptButtonBusy(true);
    modal.setCloseButtonVisible(false);
    verifyClose(false);
    modal.setAcceptButtonBusy(false);
    verifyClose(false);
    modal.setCloseButtonVisible(true);
    verifyClose(true);
    modal.setAcceptButtonBusy(true);
    verifyClose(false);
    modal.setAcceptButtonBusy(false);
    verifyClose(true);

    surface->removeEventFilter(&observer);
    modal.close();
  }
#endif

  void fixedPlatformCaptionFollowsSizeChanges() {
    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowTitle(QStringLiteral("Fixed-size caption"));
    modal.setPreferredWidth(320);
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    QVERIFY(caption);
    const auto verifyWidth = [&](int width) {
      QCoreApplication::processEvents();
      QCOMPARE(surface->width(), width);
      QCOMPARE(caption->width(), width);
    };

    verifyWidth(320);
    modal.setWindowPreferredSize(QSize(480, 240));
    verifyWidth(480);
    modal.setWindowMinimumSize(QSize(520, 240));
    verifyWidth(520);
    modal.setWindowMinimumSize(QSize());
    verifyWidth(480);
    modal.setWindowPreferredSize(QSize());
    verifyWidth(320);
    modal.close();
  }

  void platformCaptionFollowsTheWindow() {
    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowTaskbarVisible(true);
    modal.setWindowResizable(true);
    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowMaximizeButtonVisible(true);
    modal.setWindowAlwaysOnTopButtonVisible(true);
    modal.setWindowTitle(QStringLiteral("Translation"));
    modal.setClosePolicy(AdModal::ClosePolicy::Manual);
    modal.open();
    auto* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    QVERIFY(caption && caption->isVisible());
    QCOMPARE(caption->titleLabel()->text(), modal.windowTitle());
    const int height = caption->height();
    QCOMPARE(caption->mapTo(surface, QPoint()), QPoint());
    QCOMPARE(caption->width(), surface->width());
#ifndef Q_OS_WIN
    QVERIFY(!surface->findChild<QWidget*>(QStringLiteral("ad-modal-window-icon")));
#endif
    modal.setWindowTitle(QString(150, u'W'));
    qApp->processEvents();
    QCOMPARE(caption->height(), height);
    QCOMPARE(caption->titleLabel()->text(), modal.windowTitle());
    QVERIFY(caption->pinButton()->isVisible());
    caption->pinButton()->click();
    QVERIFY(modal.windowAlwaysOnTop());
    QVERIFY(caption->pinButton()->isChecked());
#ifdef Q_OS_MACOS
    auto* pin = caption->pinButton();
    const bool cocoa = QGuiApplication::platformName() == QStringLiteral("cocoa");
    QCOMPARE(caption->titleLabel()->isHidden(), cocoa);
    if (!cocoa) {
      const QFont systemTitle = QFontDatabase::systemFont(QFontDatabase::TitleFont);
      QCOMPARE(caption->titleLabel()->font().weight(), systemTitle.weight());
      QCOMPARE(caption->titleLabel()->font().pointSizeF(), systemTitle.pointSizeF());
      QVERIFY(pin->geometry().right() < caption->titleLabel()->x());
    }
    modal.setWindowAlwaysOnTopButtonVisible(false);
    qApp->processEvents();
    QVERIFY(pin->isHidden());
    if (cocoa) {
      NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
      QCOMPARE(window.titlebarAccessoryViewControllers.count, NSUInteger(1));
      QCOMPARE(NSWidth(window.titlebarAccessoryViewControllers.firstObject.view.frame), 0.0);
      QCOMPARE(window.titleVisibility, NSWindowTitleVisible);
      QCOMPARE(QString::fromNSString(window.title), modal.windowTitle());
      for (const bool dark : {true, false}) {
        caption->setCaptionColors(dark ? Qt::white : Qt::black, Qt::gray,
                                  dark ? Qt::black : Qt::white);
        NSAppearanceName match = [window.effectiveAppearance
            bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
        QVERIFY([match isEqualToString:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua]);
      }
    }
    modal.setWindowAlwaysOnTopButtonVisible(true);
    qApp->processEvents();
    QVERIFY(caption->closeButton()->isHidden() && caption->minimizeButton()->isHidden() &&
            caption->maximizeButton()->isHidden());
    if (cocoa) {
      NSView* view = reinterpret_cast<NSView*>(surface->winId());
      NSWindow* window = view.window;
      QCOMPARE(window.titleVisibility, NSWindowTitleVisible);
      QCOMPARE(window.titlebarAccessoryViewControllers.count, NSUInteger(1));
      QCOMPARE(QString::fromNSString(window.title), modal.windowTitle());
      QCOMPARE(window.titlebarSeparatorStyle, NSTitlebarSeparatorStyleNone);
      for (auto kind : {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
        NSButton* button = [window standardWindowButton:kind];
        QVERIFY(button && !button.hidden && button.enabled);
        NSRect frame = [button.superview convertRect:button.frame toView:window.contentView];
        const CGFloat y = window.contentView.isFlipped
                              ? NSMidY(frame)
                              : NSMaxY(window.contentView.bounds) - NSMidY(frame);
        QVERIFY(qAbs(y - height / 2.0) <= 1);
      }
      NSButton* zoom = [window standardWindowButton:NSWindowZoomButton];
      const NSRect zoomFrame = [zoom.superview convertRect:zoom.frame toView:nil];
      const QPoint center = pin->mapTo(surface, pin->rect().center());
      const CGFloat pinY = view.isFlipped ? center.y() : NSHeight(view.bounds) - center.y();
      const NSPoint point = [view convertPoint:NSMakePoint(center.x(), pinY) toView:nil];
      NSView* pinSpace = window.titlebarAccessoryViewControllers.firstObject.view;
      QVERIFY(NSPointInRect(point, [pinSpace convertRect:pinSpace.bounds toView:nil]));
      QVERIFY(point.x - pin->width() / 2.0 >= NSMaxX(zoomFrame) - 1);
      QVERIFY(point.x - NSMaxX(zoomFrame) <= pin->width());
      QVERIFY(qAbs(point.y - NSMidY(zoomFrame)) <= 2);
      QVERIFY(window.level > NSNormalWindowLevel);
      for (bool pinned : {false, true}) {
        for (auto type : {NSEventTypeLeftMouseDown, NSEventTypeLeftMouseUp}) {
          [NSApp sendEvent:[NSEvent mouseEventWithType:type
                                              location:point
                                         modifierFlags:0
                                             timestamp:NSProcessInfo.processInfo.systemUptime
                                          windowNumber:window.windowNumber
                                               context:nil
                                           eventNumber:1
                                            clickCount:1
                                              pressure:1]];
        }
        QTRY_COMPARE(modal.windowAlwaysOnTop(), pinned);
        QCOMPARE(pin->isChecked(), pinned);
        if (pinned) {
          QVERIFY(window.level > NSNormalWindowLevel);
        } else {
          QCOMPARE(window.level, NSNormalWindowLevel);
        }
      }
      modal.setWindowTitle(QStringLiteral("Translation"));
      QCOMPARE(QString::fromNSString(window.title), modal.windowTitle());
      modal.setCloseButtonVisible(false);
      QVERIFY(![window standardWindowButton:NSWindowCloseButton].enabled);
      modal.setCloseButtonVisible(true);
      QSignalSpy requested(&modal, &AdModal::closeRequested);
      [[window standardWindowButton:NSWindowCloseButton] performClick:nil];
      QTRY_COMPARE(requested.count(), 1);
      QCOMPARE(requested.first().first().value<AdModal::CloseReason>(),
               AdModal::CloseReason::CloseButton);
      QVERIFY(modal.isOpen());
    }
#else
    QCOMPARE(caption->pinButton()->geometry().right() + 1, caption->minimizeButton()->x());
    QCOMPARE(caption->minimizeButton()->geometry().right() + 1, caption->maximizeButton()->x());
    QCOMPARE(caption->closeButton()->geometry().right(), caption->rect().right());
#endif
    modal.reject();
  }

#ifdef Q_OS_WIN
  void windowsModalForwardsNonClientActivation() {
    QWidget owner;
    owner.show();
    AdModal modal(&owner, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setOwnerWindow(&owner);
    modal.setWindowTitle(QStringLiteral("Modal feedback"));
    modal.open();
    auto* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);

    // The offscreen plugin has no HWND. Give DefWindowProc a hidden native window so we can
    // check the caption state without relying on screen pixels, animation timing or a beep.
    const bool native = QGuiApplication::platformName() == QStringLiteral("windows");
    const HWND hwnd =
        native ? reinterpret_cast<HWND>(surface->winId())
               : CreateWindowExW(0, L"STATIC", L"", WS_POPUP | WS_CAPTION, 0, 0, 200, 100, nullptr,
                                 nullptr, GetModuleHandleW(nullptr), nullptr);
    QVERIFY(hwnd);
    const auto cleanup = qScopeGuard([&] {
      if (!native) DestroyWindow(hwnd);
    });
    const auto* focus = surface->focusWidget();
    for (const bool active : {true, false, true}) {
      MSG message{};
      message.hwnd = hwnd;
      message.message = WM_NCACTIVATE;
      message.wParam = active;
      qintptr result = 0;
      QVERIFY(QWindowSystemInterface::handleNativeEvent(
          surface->windowHandle(), QByteArrayLiteral("windows_generic_MSG"), &message, &result));
      if (!active) QVERIFY(result);
      WINDOWINFO info{};
      info.cbSize = sizeof(info);
      QVERIFY(GetWindowInfo(hwnd, &info));
      QCOMPARE((info.dwWindowStatus & WS_ACTIVECAPTION) != 0, active);
      QCOMPARE(surface->focusWidget(), focus);
    }
    modal.close();
  }

  void windowsPlatformCaptionUsesProductLogoAndTitleSpacing() {
    QPixmap logoPixmap(16, 16);
    logoPixmap.fill(Qt::green);
    adqt::widgets::AdModal::setDefaultWindowCaptionIcon(QIcon(logoPixmap));
    const auto resetLogo =
        qScopeGuard([] { adqt::widgets::AdModal::setDefaultWindowCaptionIcon(QIcon()); });
    QPixmap windowPixmap(20, 20);
    windowPixmap.fill(Qt::red);
    const QIcon windowIcon(windowPixmap);

    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setPreferredWidth(320);
    modal.setWindowTitle(QString(100, u'W'));
    modal.setWindowIcon(windowIcon);
    modal.open();
    auto* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QCOMPARE(surface->windowIcon().cacheKey(), windowIcon.cacheKey());
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    QVERIFY(caption);
    auto* logo = caption->findChild<QWidget*>(QStringLiteral("ad-modal-window-icon"));
    QVERIFY(logo && logo->isVisible());
    QCOMPARE(logo->geometry(), QRect(16, 8, 16, 16));
    QVERIFY(logo->testAttribute(Qt::WA_TransparentForMouseEvents));
    const QImage paintedLogo = logo->grab().toImage();
    const QColor center = paintedLogo.pixelColor(paintedLogo.rect().center());
    QVERIFY(center.green() > center.red());

    const auto* title = caption->titleLabel();
    QCOMPARE(title->x(), logo->geometry().right() + 1 + 10);
    QCOMPARE(title->geometry().right() + 1 + 16, caption->minimizeButton()->x());
    QCOMPARE(title->font().pixelSize(), 13);
    QCOMPARE(title->font().weight(), QFont::Normal);
    QCOMPARE(title->text(), modal.windowTitle());
    QCOMPARE(title->accessibleName(), modal.windowTitle());
    QCOMPARE(surface->width(), 320);

    modal.setWindowPreferredSize(QSize(160, 180));
    QTRY_COMPARE(surface->width(), caption->minimumSizeHint().width());
    QCOMPARE(logo->width(), 16);
    QCOMPARE(caption->closeButton()->geometry().right(), caption->rect().right());
    modal.setWindowResizable(true);
    QCOMPARE(surface->minimumWidth(), caption->minimumSizeHint().width());
  }

  void windowsPlatformCaptionIconChangesPreserveWindowPosition() {
    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowPreferredSize(QSize(160, 180));
    modal.setWindowTitle(QStringLiteral("Caption icon changes"));
    modal.open();

    auto* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    QVERIFY(caption);
    auto* logo = caption->findChild<QWidget*>(QStringLiteral("ad-modal-window-icon"));
    QVERIFY(logo && logo->isHidden());
    const int widthWithoutIcon = surface->width();
    const QPoint initialPosition = surface->pos();
    surface->move(initialPosition + QPoint(60, 40));
    const QPoint movedPosition = surface->pos();
    QVERIFY(movedPosition != initialPosition);

    QPixmap firstIcon(16, 16);
    firstIcon.fill(Qt::red);
    modal.setWindowIcon(QIcon(firstIcon));
    QVERIFY(logo->isVisible());
    QCOMPARE(surface->width(), caption->minimumSizeHint().width());
    const int widthWithIcon = surface->width();
    QVERIFY(widthWithIcon > widthWithoutIcon);
    QCOMPARE(surface->pos(), movedPosition);

    QPixmap secondIcon(16, 16);
    secondIcon.fill(Qt::blue);
    modal.setWindowIcon(QIcon(secondIcon));
    QCOMPARE(surface->width(), widthWithIcon);
    QCOMPARE(surface->pos(), movedPosition);

    modal.setWindowIcon({});
    QVERIFY(logo->isHidden());
    QCOMPARE(surface->width(), widthWithoutIcon);
    QCOMPARE(surface->pos(), movedPosition);
  }

  void windowsPlatformCaptionFadesOpaqueIconsOverTheBackground() {
    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowTitle(QStringLiteral("Caption icon opacity"));
    AdModal::ComponentTokens tokens;
    tokens.contentBg = Qt::white;
    modal.setComponentTokens(tokens);
    QPixmap icon(16, 16);
    icon.fill(Qt::green);
    QVERIFY(!icon.hasAlphaChannel());
    modal.setWindowIcon(QIcon(icon));
    modal.open();

    auto* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    auto* logo = surface->findChild<QWidget*>(QStringLiteral("ad-modal-window-icon"));
    QVERIFY(logo && logo->isVisible());
    const auto logoColor = [surface, logo] {
      const QImage pixels = surface->grab().toImage();
      const QPointF center = logo->mapTo(surface, logo->rect().center());
      return pixels.pixelColor((center * pixels.devicePixelRatio()).toPoint());
    };

    surface->activateWindow();
    QTRY_VERIFY(surface->isActiveWindow());
    QCOMPARE(logoColor(), QColor(Qt::green));

    QWidget otherWindow;
    otherWindow.show();
    otherWindow.activateWindow();
    QTRY_VERIFY(!surface->isActiveWindow());
    const QColor inactive = logoColor();
    QVERIFY(qAbs(inactive.red() - 128) <= 1);
    QCOMPARE(inactive.green(), 255);
    QVERIFY(qAbs(inactive.blue() - 128) <= 1);
  }

  void windowsPlatformCaptionKeepsUnavailableControlsVisible() {
    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowTaskbarVisible(true);
    modal.setWindowTitle(QStringLiteral("Window controls"));
    modal.open();
    auto* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    QVERIFY(caption);
    auto* minimize = caption->minimizeButton();
    auto* maximize = caption->maximizeButton();
    QSignalSpy minimized(minimize, &QToolButton::clicked);
    QSignalSpy maximized(maximize, &QToolButton::clicked);

    const auto verifyButtons = [&](bool canMinimize, bool canMaximize) {
      QVERIFY(minimize->isVisible() && maximize->isVisible());
      QCOMPARE(minimize->isEnabled(), canMinimize);
      QCOMPARE(maximize->isEnabled(), canMaximize);
      QCOMPARE(minimize->geometry().right() + 1, maximize->x());
      QCOMPARE(maximize->geometry().right() + 1, caption->closeButton()->x());
    };
    verifyButtons(false, false);
    minimize->click();
    maximize->click();
    QCOMPARE(minimized.count(), 0);
    QCOMPARE(maximized.count(), 0);
    QVERIFY(!surface->isMinimized() && !surface->isMaximized());

    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowMaximizeButtonVisible(true);
    verifyButtons(true, false);
    modal.setWindowResizable(true);
    verifyButtons(true, true);
    modal.setAcceptButtonBusy(true);
    verifyButtons(false, false);
    modal.setAcceptButtonBusy(false);
    verifyButtons(true, true);
    modal.setWindowMinimizeButtonVisible(false);
    modal.setWindowMaximizeButtonVisible(false);
    verifyButtons(false, false);
  }

  void windowsPlatformCaptionSkipsWindowControlsInKeyboardFocusOrder() {
    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowTitle(QStringLiteral("Caption keyboard focus"));
    modal.setWindowResizable(true);
    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowMaximizeButtonVisible(true);
    modal.setWindowAlwaysOnTopButtonVisible(true);
    modal.setFooterVisible(false);

    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    auto* first = new QPushButton(QStringLiteral("First"), content);
    auto* second = new QPushButton(QStringLiteral("Second"), content);
    layout->addWidget(first);
    layout->addWidget(second);
    modal.setContentWidget(content);
    modal.open();

    auto* surface = content->window();
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    QVERIFY(caption);
    for (auto* button : {caption->pinButton(), caption->minimizeButton(), caption->maximizeButton(),
                         caption->closeButton()}) {
      QVERIFY(button->isVisible() && button->isEnabled());
      QCOMPARE(button->focusPolicy(), Qt::NoFocus);
    }
    QTRY_COMPARE(QApplication::focusWidget(), first);
    QTest::keyClick(first, Qt::Key_Tab);
    QCOMPARE(surface->focusWidget(), second);
    QTest::keyClick(second, Qt::Key_Tab);
    QCOMPARE(surface->focusWidget(), first);
    QTest::keyClick(first, Qt::Key_Tab, Qt::ShiftModifier);
    QCOMPARE(surface->focusWidget(), second);
  }

  void windowsPlatformCaptionResolvesBackgroundAndExplicitOverrides() {
    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowTitle(QStringLiteral("Caption background"));
    modal.setWindowPreferredSize(QSize(440, 200));
    modal.setFooterVisible(false);
    auto* content = new QWidget;
    content->setMinimumHeight(100);
    modal.setContentWidget(content);
    modal.open();

    auto* surface = content->window();
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    auto* body = modalSection(surface, "ad-modal-body");
    QVERIFY(caption && body && body->isVisible());
    const auto verifyBackground = [&](const QColor& expectedBody, const QColor& expectedCaption) {
      const QImage pixels = surface->grab().toImage();
      const auto backgroundAt = [&](const QWidget* section, const QPoint& point) {
        const QPointF position = section->mapTo(surface, point);
        return pixels.pixelColor((position * pixels.devicePixelRatio()).toPoint());
      };
      QCOMPARE(backgroundAt(body, body->rect().center()), expectedBody);
      QCOMPARE(backgroundAt(caption, QPoint(8, caption->height() / 2)), expectedCaption);
      QCOMPARE(caption->palette().color(QPalette::Window), expectedCaption);
    };

    AdModal::ComponentTokens tokens;
    for (const QColor& container : {QColor(240, 200, 160), QColor(24, 28, 34)}) {
      tokens.contentBg = container;
      modal.setComponentTokens(tokens);
      verifyBackground(container, container);
    }
    tokens.contentBg = QColor(240, 200, 160);
    modal.setComponentTokens(tokens);
    AdModal::SemanticStyles styles;
    styles.body.backgroundColor = QColor(20, 40, 60);
    modal.setSemanticStyles(styles);
    verifyBackground(QColor(20, 40, 60), QColor(20, 40, 60));

    styles.body.backgroundColor = QColor(0, 0, 0, 128);
    modal.setSemanticStyles(styles);
    verifyBackground(QColor(120, 100, 80), QColor(120, 100, 80));

    styles.header.backgroundColor = QColor(20, 40, 60);
    modal.setSemanticStyles(styles);
    verifyBackground(QColor(120, 100, 80), QColor(20, 40, 60));

    styles.header.backgroundColor = QColor(0, 0, 0, 64);
    modal.setSemanticStyles(styles);
    verifyBackground(QColor(120, 100, 80), QColor(180, 150, 120));
  }

  void platformCaptionRoutesNativeMaximizeAndPinSeparately() {
    if (QGuiApplication::platformName() != QStringLiteral("windows")) {
      QSKIP("Requires the Windows platform plugin");
    }

    AdModal modal(nullptr, AdModal::WindowTitleBar::Platform);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowTaskbarVisible(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowResizable(true);
    modal.setWindowMaximizeButtonVisible(true);
    modal.setWindowAlwaysOnTopButtonVisible(true);
    modal.setWindowTitle(QStringLiteral("Snap Layouts"));
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    auto* caption = surface->findChild<adqt::widgets::WindowCaption*>();
    QVERIFY(caption);
    auto* maximize = caption->maximizeButton();
    auto* pin = caption->pinButton();
    QVERIFY(maximize->isVisible() && maximize->isEnabled() && pin->isVisible());
    const auto hwnd = reinterpret_cast<HWND>(surface->winId());

    // Send coordinates directly so the test never has to move the desktop pointer.
    const auto nativeClientPoint = [&](const QWidget* widget) {
      const auto center = widget->mapTo(surface, widget->rect().center());
      const qreal scale = surface->devicePixelRatioF();
      return POINT{qRound(center.x() * scale), qRound(center.y() * scale)};
    };
    const auto screenLParam = [&](POINT position) {
      ClientToScreen(hwnd, &position);
      return MAKELPARAM(position.x, position.y);
    };
    const auto hitTest = [&](const QWidget* widget) {
      return SendMessageW(hwnd, WM_NCHITTEST, 0, screenLParam(nativeClientPoint(widget)));
    };
    QCOMPARE(hitTest(maximize), LRESULT(HTMAXBUTTON));
    QCOMPARE(hitTest(pin), LRESULT(HTCLIENT));
    QCOMPARE(hitTest(caption->minimizeButton()), LRESULT(HTCLIENT));
    maximize->setEnabled(false);
    QCOMPARE(hitTest(maximize), LRESULT(HTCLIENT));
    maximize->setEnabled(true);

    SendMessageW(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, screenLParam(nativeClientPoint(maximize)));
    QVERIFY(maximize->property("snowNativeCaptionHover").toBool());
    SendMessageW(hwnd, WM_NCMOUSELEAVE, 0, 0);
    QVERIFY(!maximize->property("snowNativeCaptionHover").toBool());

    QSignalSpy clicked(maximize, &QToolButton::clicked);
    for (const bool maximized : {true, false}) {
      const POINT position = nativeClientPoint(maximize);
      QCOMPARE(hitTest(maximize), LRESULT(HTMAXBUTTON));
      SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, screenLParam(position));
      QTRY_VERIFY(maximize->isDown());
      QCOMPARE(GetCapture(), hwnd);
      SendMessageW(hwnd, WM_LBUTTONUP, 0, MAKELPARAM(position.x, position.y));
      QTRY_COMPARE(surface->isMaximized(), maximized);
      QCOMPARE(clicked.count(), maximized ? 1 : 2);
    }
    QVERIFY(!modal.windowAlwaysOnTop());
    QTest::mouseClick(pin, Qt::LeftButton);
    QVERIFY(modal.windowAlwaysOnTop());
  }
#endif

  void windowModeWithoutOwnerShowsDialog() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    requireOpenProducesVisibleWindow(modal, QStringLiteral("Ownerless window"));
  }

  void windowModeDetachedWithoutOwnerShowsDialog() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    requireOpenProducesVisibleWindow(modal, QStringLiteral("Ownerless detached"));
  }

  void ownerBackedWindowRestacksWithoutActivating() {
    QWidget owner;
    owner.show();
    AdModal existing(&owner);
    existing.setMode(AdModal::Mode::Window);
    existing.setWindowModality(Qt::NonModal);
    existing.setWindowTitle(QStringLiteral("Existing sibling"));
    existing.open();
    QWidget* sibling = visibleOverlaySurface(existing.windowTitle());
    QVERIFY(sibling);

    QWidget source;
    source.show();
    source.activateWindow();
#ifdef Q_OS_MACOS
    const bool cocoa = QGuiApplication::platformName() == QStringLiteral("cocoa");
    if (cocoa) {
      QTRY_VERIFY(source.isActiveWindow());
    }
#endif
    SurfaceLifecycleObserver siblingEvents;
    sibling->installEventFilter(&siblingEvents);

    AdModal pending(&owner);
    pending.setMode(AdModal::Mode::Window);
    pending.setWindowModality(Qt::NonModal);
    pending.setWindowTitle(QStringLiteral("Pending sibling"));
    QSignalSpy openChanges(&pending, &AdModal::openChanged);
    pending.presentWithoutActivating();
    QWidget* surface = visibleOverlaySurface(pending.windowTitle());
    QVERIFY(pending.isOpen() && surface);
    QCOMPARE(openChanges.size(), 1);
    QCOMPARE(surface->parentWidget(), &owner);
    QCOMPARE(surface->windowHandle()->transientParent(), owner.windowHandle());
    QVERIFY(siblingEvents.orderChanges > 0);
#ifdef Q_OS_MACOS
    if (cocoa) {
      QVERIFY(source.isActiveWindow());
      NSWindow* nativeSurface = reinterpret_cast<NSView*>(surface->winId()).window;
      NSWindow* nativeSibling = reinterpret_cast<NSView*>(sibling->winId()).window;
      QVERIFY(orderedAbove(nativeSurface, nativeSibling));
    }
#endif
    pending.close();
    QVERIFY(existing.isOpen() && sibling->isVisible());
  }

  void windowModeNativeContentKeepsOpaqueSurface() {
    for (const bool customFooter : {false, true}) {
      QWidget owner(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
      owner.setAttribute(Qt::WA_TranslucentBackground);
      owner.resize(800, 600);
      owner.show();
      QVERIFY(QTest::qWaitForWindowExposed(&owner));

      AdModal modal(&owner);
      modal.setOwnerWindow(&owner);
      modal.setMode(AdModal::Mode::Window);
      modal.setWindowModality(Qt::ApplicationModal);
      modal.setWindowTitle(QStringLiteral("Native content"));
      auto* content = new QLabel(QStringLiteral("Native control"));
      // Native controls create their ancestors' handles when they are reparented
      // out of the modal's parking widget, before the first show().
      content->winId();
      if (customFooter) {
        modal.setFooterWidget(content);
      } else {
        modal.setContentWidget(content);
      }

      modal.open();
      auto* surface = visibleOverlaySurface(modal.windowTitle());
      QVERIFY(surface);
      QCOMPARE(QApplication::activeModalWidget(), surface);
      QVERIFY(!surface->testAttribute(Qt::WA_TranslucentBackground));
      QVERIFY2(!surface->windowHandle()->format().hasAlpha(),
               "opaque modal must not retain a translucent native backing store");
      // Native descendants can cover the entire top-level client area, leaving
      // its isExposed() false on Windows while the child surfaces are painted.
      QVERIFY(QTest::qWaitForWindowExposed(content->windowHandle()));
      QVERIFY(content->isVisible());
#ifdef Q_OS_WIN
      if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        const auto hwnd = reinterpret_cast<HWND>(surface->winId());
        QCOMPARE(GetWindowLongPtr(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED, LONG_PTR(0));
      }
#endif
      modal.close();
      QVERIFY(QApplication::activeModalWidget() == nullptr);
    }
  }

  void windowModeKeepsExplicitToolOwner() {
    QWidget owner(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    owner.setAttribute(Qt::WA_TranslucentBackground);
    owner.resize(800, 600);
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));

    AdModal modal(&owner);
    modal.setOwnerWindow(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModality(Qt::ApplicationModal);
    modal.setWindowTitle(QStringLiteral("Capture-owned modal"));
    modal.open();
    auto* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    QCOMPARE(surface->windowHandle()->transientParent(), owner.windowHandle());
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
      const auto modalHandle = reinterpret_cast<HWND>(surface->winId());
      const auto ownerHandle = reinterpret_cast<HWND>(owner.winId());
      QCOMPARE(GetWindow(modalHandle, GW_OWNER), ownerHandle);
      owner.raise();
      QCoreApplication::processEvents();
      bool modalAboveOwner = false;
      for (HWND candidate = GetWindow(ownerHandle, GW_HWNDPREV); candidate;
           candidate = GetWindow(candidate, GW_HWNDPREV)) {
        modalAboveOwner |= candidate == modalHandle;
      }
      QVERIFY2(modalAboveOwner, "raising the capture owner must not cover its modal");
    }
#endif
    modal.close();
    modal.open();
    QCOMPARE(surface->windowHandle()->transientParent(), owner.windowHandle());
    modal.close();
  }

  void overlayModeFitsNestedFormBeforeShowing() {
    for (const bool centered : {false, true}) {
      for (const int rowCount : {1, 2}) {
        QWidget owner;
        owner.resize(900, 700);
        owner.show();
        qApp->processEvents();

        AdModal modal(&owner);
        modal.setOwnerWindow(&owner);
        modal.setWindowTitle(QStringLiteral("Nested form"));
        modal.setCentered(centered);
        auto* form = new adqt::widgets::AdForm;
        form->setFormLayout(adqt::widgets::AdForm::FormLayout::Vertical);
        auto* content = new QWidget;
        auto* contentLayout = new QVBoxLayout(content);
        contentLayout->setContentsMargins(0, 0, 0, 0);
        contentLayout->setSpacing(16);
        for (int row = 0; row < rowCount; ++row) {
          auto* control = new QWidget(content);
          control->setFixedHeight(32);
          contentLayout->addWidget(control);
        }
        auto* item = new adqt::widgets::AdFormItem(form);
        item->setControlWidget(content);
        form->addItem(item);
        modal.setContentWidget(form);
        modal.open();

        auto* panel = modalSection(&owner, "ad-modal-panel");
        QVERIFY(panel);
        const int expectedContentHeight = rowCount * 32 + (rowCount - 1) * 16;
        QCOMPARE(content->height(), expectedContentHeight);
        const QRect openingGeometry = panel->geometry();
        for (int turn = 0; turn < 6; ++turn) {
          qApp->processEvents();
          QCOMPARE(panel->geometry(), openingGeometry);
          QCOMPARE(content->height(), expectedContentHeight);
        }
        modal.close();
      }
    }
  }

  void windowModeRefreshPreservesHeightForWidthGeometry() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowTitle(QStringLiteral("Wrapped content"));
    modal.setPreferredWidth(500);
    auto* content = new HeightForWidthContent;
    modal.setContentWidget(content);
    auto* footer = new QPushButton(QStringLiteral("Keep Source"));
    modal.setFooterWidget(footer);
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QWidget* panel = modalSection(surface, "ad-modal-panel");
    QVERIFY(panel);

    for (const int width : {500, 240, 500}) {
      modal.setPreferredWidth(width);
      for (int refresh = 0; refresh < 3; ++refresh) {
        modal.open();
        qApp->processEvents();
        QVERIFY(surface->rect().contains(panel->geometry()));
        QCOMPARE(content->height(), content->heightForWidth(content->width()));
        const int footerBottom = footer->mapTo(surface, QPoint()).y() + footer->height();
        const int bottomInset = sectionMargins(surface, "ad-modal-footer").bottom();
        QVERIFY(bottomInset > 0);
        QVERIFY(surface->height() - footerBottom >= bottomInset);
      }
    }
    modal.close();
  }

  void windowModeFitsNestedContentVisibilityChanges() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowTitle(QStringLiteral("Changing content"));
    modal.setPreferredWidth(500);
    auto* body = new QWidget;
    auto* bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    auto* status = new QLabel(QStringLiteral("Rendering"), body);
    bodyLayout->addWidget(status);
    auto* details = new HeightForWidthContent;
    bodyLayout->addWidget(details);
    modal.setContentWidget(body);
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);

    for (int transition = 0; transition < 3; ++transition) {
      details->show();
      modal.open();
      const QSize expanded = surface->size();
      details->hide();
      modal.open();
      QVERIFY(surface->height() < expanded.height());
      details->show();
      modal.open();
      QCOMPARE(surface->size(), expanded);
    }
    modal.close();
  }

#ifdef Q_OS_MACOS
  void macOwnerModalPreservesDefaultPresentation_data() {
    QTest::addColumn<bool>("confirm");
    QTest::addColumn<bool>("elevated");
    QTest::addColumn<bool>("nonmodal");
    QTest::newRow("regular-modal") << false << false << false;
    QTest::newRow("destroy-confirm") << true << false << false;
    QTest::newRow("elevated-modal") << false << true << false;
    QTest::newRow("elevated-confirm") << true << true << false;
    QTest::newRow("elevated-nonmodal") << false << true << true;
  }

  void macOwnerModalPreservesDefaultPresentation() {
    QFETCH(bool, confirm);
    QFETCH(bool, elevated);
    QFETCH(bool, nonmodal);
    QWidget owner;
    if (elevated) {
      owner.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    }
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    AdModal modal(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.setPreset(confirm ? AdModal::Preset::Confirm : AdModal::Preset::Plain);
    if (nonmodal) {
      modal.setWindowModality(Qt::NonModal);
    }
    modal.setWindowTitle(QStringLiteral("Default modal presentation"));
    modal.setText(QStringLiteral("Destroy this pinned window?"));
    const auto verifyPresentation = [&] {
      QWidget* surface = visibleOverlaySurface(modal.windowTitle());
      QVERIFY(surface);
      QVERIFY(QTest::qWaitForWindowExposed(surface));
      if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
        NSWindow* nativeOwner = reinterpret_cast<NSView*>(owner.winId()).window;
        // AppKit starts a normal order-in animation for this independent window.
        // addChildWindow after show cancels it; attaching before show suppresses it.
        QVERIFY(window.parentWindow == nil);
        QCOMPARE(window.animationBehavior, NSWindowAnimationBehaviorDefault);
        QVERIFY(orderedAbove(window, nativeOwner));
        bool presented = false;
        for (const auto& order : nativeOrders) {
          if (order.title == modal.windowTitle() && order.mode == NSWindowAbove) {
            presented = true;
            QCOMPARE(order.animation, NSWindowAnimationBehaviorDocumentWindow);
          }
        }
        QVERIFY(presented);
        if (!nonmodal) {
          [nativeOwner orderFront:nil];
          QVERIFY(orderedAbove(window, nativeOwner));
        }
      }
      nativeOrders.clear();
    };
    nativeOrders.clear();
    modal.open();
    verifyPresentation();
    modal.close();
    modal.open();
    verifyPresentation();
    modal.setWindowTaskbarVisible(true);
    verifyPresentation();
    modal.setWindowTaskbarVisible(false);
    verifyPresentation();
    modal.close();
  }

  void macClosingDoesNotReactivateSurface_data() {
    QTest::addColumn<int>("action");
    QTest::newRow("cancel") << 0;
    QTest::newRow("destroy") << 1;
    QTest::newRow("window-close") << 2;
  }

  void macClosingDoesNotReactivateSurface() {
    QFETCH(int, action);
    QWidget owner;
    owner.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    AdModal modal(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.setPreset(AdModal::Preset::Confirm);
    modal.setWindowTitle(QStringLiteral("Closing confirmation"));
    for (int presentation = 0; presentation < 2; ++presentation) {
      modal.open();
      QWidget* surface = modal.acceptButton()->window();
      QVERIFY(QTest::qWaitForWindowExposed(surface));
      QVERIFY(QGuiApplication::modalWindow());
      const bool cocoa = QGuiApplication::platformName() == QStringLiteral("cocoa");
      if (cocoa) {
        ownerActivatingDuringOrderOut = reinterpret_cast<NSView*>(owner.winId()).window;
      }
      nativeOrders.clear();
      if (action == 0) {
        modal.reject();
      } else if (action == 1) {
        modal.accept();
      } else {
        surface->close();
      }
      QVERIFY(!modal.isOpen());
      QVERIFY(!surface->isVisible());
      QVERIFY(!QGuiApplication::modalWindow());
      if (cocoa) {
        QVERIFY(!ownerActivatingDuringOrderOut);
        bool hidden = false;
        for (const auto& order : nativeOrders) {
          if (order.title != modal.windowTitle()) {
            continue;
          }
          // Dismissal may order out more than once, but must never order in
          // again or restart the native presentation animation.
          QCOMPARE(order.mode, NSWindowOut);
          hidden = true;
        }
        QVERIFY(hidden);
      }
    }
  }

  void macPresentationRespectsExplicitAnimationAndRestoresDefault() {
    QWidget owner;
    owner.setWindowFlags(Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    AdModal modal(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowTitle(QStringLiteral("Explicit presentation"));
    modal.open();
    QWidget* surface = modal.acceptButton()->window();
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    if (QGuiApplication::platformName() != QStringLiteral("cocoa")) {
      return;
    }
    NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
    for (auto behavior : {NSWindowAnimationBehaviorNone, NSWindowAnimationBehaviorUtilityWindow,
                          NSWindowAnimationBehaviorDefault}) {
      window.animationBehavior = behavior;
      nativeOrders.clear();
      modal.close();
      modal.open();
      QVERIFY(QTest::qWaitForWindowExposed(surface));
      bool shown = false;
      bool hidden = false;
      for (const auto& order : nativeOrders) {
        if (order.title != modal.windowTitle()) {
          continue;
        }
        shown |= order.mode == NSWindowAbove;
        hidden |= order.mode == NSWindowOut;
        QCOMPARE(order.animation, behavior == NSWindowAnimationBehaviorDefault
                                      ? NSWindowAnimationBehaviorDocumentWindow
                                      : behavior);
      }
      QVERIFY(shown);
      QVERIFY(hidden);
      QCOMPARE(window.animationBehavior, behavior);
    }
    modal.close();
    QCOMPARE(window.animationBehavior, NSWindowAnimationBehaviorDefault);
  }

  void macApplicationModalPreservesNativeAnimationPolicy() {
    QWidget owner;
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    AdModal modal(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModality(Qt::ApplicationModal);
    modal.setWindowTitle(QStringLiteral("Application modal presentation"));
    nativeOrders.clear();
    modal.open();
    QVERIFY(QTest::qWaitForWindowExposed(modal.acceptButton()->window()));
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      // Cocoa begins application modality at the event-loop boundary and can
      // present through its own modal-session API rather than orderWindow.
      QEventLoop loop;
      connect(QAbstractEventDispatcher::instance(), &QAbstractEventDispatcher::aboutToBlock, &loop,
              &QEventLoop::quit, Qt::QueuedConnection);
      loop.exec();
      NSWindow* window = reinterpret_cast<NSView*>(modal.acceptButton()->window()->winId()).window;
      QCOMPARE(NSApp.modalWindow, window);
      QCOMPARE(window.animationBehavior, NSWindowAnimationBehaviorDefault);
      [window orderFront:nil];
      bool presented = false;
      for (const auto& order : nativeOrders) {
        if (order.title == modal.windowTitle() && order.mode == NSWindowAbove) {
          presented = true;
          QCOMPARE(order.animation, NSWindowAnimationBehaviorDefault);
        }
      }
      QVERIFY(presented);
    }
  }

  void macOwnerOrderingDoesNotPromoteModalAboveUnrelatedWindows() {
    QWidget owner;
    owner.setWindowTitle(QStringLiteral("Ordering owner"));
    QWidget unrelated;
    owner.show();
    unrelated.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    QVERIFY(QTest::qWaitForWindowExposed(&unrelated));
    AdModal modal(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.open();
    QWidget* surface = modal.acceptButton()->window();
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
      NSWindow* nativeOwner = reinterpret_cast<NSView*>(owner.winId()).window;
      NSWindow* nativeUnrelated = reinterpret_cast<NSView*>(unrelated.winId()).window;
      QCOMPARE(window.level, nativeOwner.level);
      [nativeUnrelated makeKeyAndOrderFront:nil];
      QVERIFY(orderedAbove(nativeUnrelated, window));
      nativeOrders.clear();
      [nativeOwner orderFront:nil];
      // Verify the ordering passed to AppKit, before any update notification can
      // repair an inverted order. The owner must never cover its modal for a frame.
      bool orderedOwner = false;
      for (const auto& order : nativeOrders) {
        if (order.title == owner.windowTitle()) {
          orderedOwner = true;
          QCOMPARE(order.mode, NSWindowBelow);
          QCOMPARE(order.relative, window.windowNumber);
        }
      }
      QVERIFY(orderedOwner);
      QVERIFY(orderedAbove(window, nativeOwner));
      QVERIFY(orderedAbove(nativeUnrelated, window));
      [nativeOwner makeKeyAndOrderFront:nil];
      QVERIFY(NSApp.keyWindow != nativeOwner);
      QVERIFY(orderedAbove(window, nativeOwner));
      [nativeUnrelated makeKeyAndOrderFront:nil];
      QVERIFY(orderedAbove(nativeUnrelated, window));
      [window orderBack:nil];
      QVERIFY(orderedAbove(window, nativeOwner));
      QVERIFY(orderedAbove(nativeUnrelated, window));
      modal.close();
      [nativeOwner makeKeyAndOrderFront:nil];
      QVERIFY(orderedAbove(nativeOwner, nativeUnrelated));
    }
  }

  void macConfirmationStaysAboveStandaloneOwner() {
    const bool cocoa = QGuiApplication::platformName() == QStringLiteral("cocoa");
    const auto activationPolicy = NSApp.activationPolicy;
    const auto restoreActivationPolicy = qScopeGuard([=] {
      if (cocoa) [NSApp setActivationPolicy:activationPolicy];
    });
    if (cocoa) {
      [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    }
    AdModal editor;
    editor.setMode(AdModal::Mode::Window);
    editor.setWindowModeDetached(true);
    editor.setWindowModality(Qt::NonModal);
    editor.setWindowTaskbarVisible(true);
    editor.setWindowMinimizeButtonVisible(true);
    editor.setWindowMaximizeButtonVisible(true);
    editor.setWindowResizable(true);
    editor.setWindowAlwaysOnTop(true);
    editor.setWindowPreferredSize(QSize(640, 480));
    editor.setClosePolicy(AdModal::ClosePolicy::Manual);
    auto* editorButton = new QPushButton(QStringLiteral("Editor"));
    editor.setContentWidget(editorButton);
    editor.present();
    QWidget* owner = editorButton->window();
    QVERIFY(QTest::qWaitForWindowExposed(owner));

    AdModal confirmation;
    confirmation.setOwnerWindow(owner);
    confirmation.setMode(AdModal::Mode::Window);
    confirmation.setPreset(AdModal::Preset::Confirm);
    confirmation.setCentered(true);
    confirmation.setMaskVisible(false);
    confirmation.setWindowTitle(QStringLiteral("Discard changes?"));
    connect(&editor, &AdModal::closeRequested, &confirmation, [&] { confirmation.present(); });
    owner->close();
    QWidget* surface = visibleOverlaySurface(confirmation.windowTitle());
    QVERIFY(surface);
    QVERIFY(QTest::qWaitForWindowExposed(surface));

    QSignalSpy editorClicks(editorButton, &QPushButton::clicked);
    QTest::mouseClick(owner->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      editorButton->mapTo(owner, editorButton->rect().center()));
    QCOMPARE(editorClicks.count(), 0);

    if (cocoa) {
      NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
      NSWindow* nativeOwner = reinterpret_cast<NSView*>(owner->winId()).window;
      QCOMPARE(window.level, nativeOwner.level);
      QVERIFY(orderedAbove(window, nativeOwner));
      [nativeOwner orderFrontRegardless];
      QVERIFY(orderedAbove(window, nativeOwner));
      QCOMPARE(NSApp.keyWindow, window);
      QVERIFY(window.parentWindow == nil);
      if (CGPreflightPostEventAccess()) {
        const QPoint originalCursor = QCursor::pos();
        const auto restoreCursor = qScopeGuard([&] { QCursor::setPos(originalCursor); });
        const QPoint click = owner->mapToGlobal(QPoint(25, owner->height() - 25));
        QVERIFY(!surface->frameGeometry().contains(click));
        const auto nativePoint = [](const QPoint& point) {
          return NSMakePoint(point.x(), NSMaxY(NSScreen.screens.firstObject.frame) - point.y());
        };
        const auto topAt = [&](const QPoint& point) {
          return [NSWindow windowNumberAtPoint:nativePoint(point) belowWindowWithWindowNumber:0];
        };
        QTRY_COMPARE(topAt(click), nativeOwner.windowNumber);
        QTRY_COMPARE(topAt(surface->frameGeometry().center()), window.windowNumber);
        const auto oldBeeps = blockedClickBeeps;
        for (CGEventType type : {kCGEventLeftMouseDown, kCGEventLeftMouseUp}) {
          CGEventRef event = CGEventCreateMouseEvent(
              nullptr, type, CGPointMake(click.x(), click.y()), kCGMouseButtonLeft);
          QVERIFY(event);
          CGEventSetIntegerValueField(event, kCGMouseEventClickState, 1);
          CGEventPost(kCGHIDEventTap, event);
          CFRelease(event);
        }
        QTRY_COMPARE(blockedClickBeeps, oldBeeps + 1);
        QCOMPARE(editorClicks.count(), 0);
        QCOMPARE(window.parentWindow, nativeOwner);
        QTRY_COMPARE(topAt(surface->frameGeometry().center()), window.windowNumber);
        QCOMPARE(NSApp.keyWindow, window);
        [nativeOwner orderFrontRegardless];
        QVERIFY(orderedAbove(window, nativeOwner));
      }
    }

    QPushButton independent(QStringLiteral("Independent"));
    independent.show();
    QVERIFY(QTest::qWaitForWindowExposed(&independent));
    QSignalSpy independentClicks(&independent, &QPushButton::clicked);
    QTest::mouseClick(independent.windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      independent.rect().center());
    QCOMPARE(independentClicks.count(), 1);

    confirmation.reject();
    if (cocoa) {
      QVERIFY(reinterpret_cast<NSView*>(surface->winId()).window.parentWindow == nil);
    }
    QTest::mouseClick(owner->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      editorButton->mapTo(owner, editorButton->rect().center()));
    QCOMPARE(editorClicks.count(), 1);
  }

  void macBlockedClicksRequestFeedback() {
    if (QGuiApplication::platformName() != QStringLiteral("cocoa"))
      QSKIP("Requires AppKit event dispatch");
    QPushButton owner(QStringLiteral("Owner"));
    QPushButton independent(QStringLiteral("Independent"));
    const auto available = qApp->primaryScreen()->availableGeometry();
    owner.setGeometry(available.left() + 30, available.top() + 30, 160, 80);
    independent.setGeometry(available.right() - 200, available.bottom() - 100, 160, 80);
    owner.show();
    independent.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    QVERIFY(QTest::qWaitForWindowExposed(&independent));
    QSignalSpy ownerClicks(&owner, &QPushButton::clicked);
    QSignalSpy independentClicks(&independent, &QPushButton::clicked);
    const auto send = [](QWidget& target, NSEventType type) {
      NSWindow* window = reinterpret_cast<NSView*>(target.winId()).window;
      NSPoint point =
          NSMakePoint(NSMidX(window.contentView.bounds), NSMidY(window.contentView.bounds));
      NSEvent* event = [NSEvent mouseEventWithType:type
                                          location:point
                                     modifierFlags:0
                                         timestamp:NSProcessInfo.processInfo.systemUptime
                                      windowNumber:window.windowNumber
                                           context:nil
                                       eventNumber:1
                                        clickCount:1
                                          pressure:1];
      [NSApp sendEvent:event];
      QCoreApplication::processEvents();
    };
    for (auto preset : {AdModal::Preset::Plain, AdModal::Preset::Confirm}) {
      AdModal modal(&owner);
      modal.setMode(AdModal::Mode::Window);
      modal.setPreset(preset);
      modal.open();
      QWidget* surface = modal.acceptButton()->window();
      QVERIFY(QTest::qWaitForWindowExposed(surface));
      NSWindow* other = reinterpret_cast<NSView*>(independent.winId()).window;
      [other makeKeyAndOrderFront:nil];
      blockedClickBeeps = 0;
      const auto oldClicks = ownerClicks.count();
      send(owner, NSEventTypeLeftMouseDown);
      QCOMPARE(blockedClickBeeps, 1);
      QCOMPARE(NSApp.keyWindow, reinterpret_cast<NSView*>(surface->winId()).window);
      send(owner, NSEventTypeLeftMouseDragged);
      send(owner, NSEventTypeLeftMouseUp);
      send(owner, NSEventTypeMouseMoved);
      QCOMPARE(ownerClicks.count(), oldClicks);
      QCOMPARE(blockedClickBeeps, 1);
      send(owner, NSEventTypeRightMouseDown);
      send(owner, NSEventTypeRightMouseUp);
      send(owner, NSEventTypeOtherMouseDown);
      send(owner, NSEventTypeOtherMouseUp);
      QCOMPARE(blockedClickBeeps, 3);
      [other makeKeyAndOrderFront:nil];
      const auto oldIndependentClicks = independentClicks.count();
      send(independent, NSEventTypeLeftMouseDown);
      send(independent, NSEventTypeLeftMouseUp);
      QCOMPARE(independentClicks.count(), oldIndependentClicks + 1);
      modal.close();
      [reinterpret_cast<NSView*>(owner.winId()).window makeKeyAndOrderFront:nil];
      send(owner, NSEventTypeLeftMouseDown);
      send(owner, NSEventTypeLeftMouseUp);
      QCOMPARE(ownerClicks.count(), oldClicks + 1);
      QCOMPARE(blockedClickBeeps, 3);
    }
  }

  void macOwnerModalMovesIndependentlyAndBlocksOnlyOwner_data() {
    QTest::addColumn<bool>("expandedOwner");
    QTest::newRow("ordinary-owner") << false;
    QTest::newRow("main-window-owner") << true;
  }

  void macOwnerModalMovesIndependentlyAndBlocksOnlyOwner() {
    QFETCH(bool, expandedOwner);
    QWidget owner;
    if (expandedOwner) {
      owner.setWindowFlags(owner.windowFlags() | Qt::ExpandedClientAreaHint |
                           Qt::NoTitleBarBackgroundHint);
    }
    QWidget unrelated;
    QPushButton ownerButton(QStringLiteral("Owner"), &owner);
    QPushButton unrelatedButton(QStringLiteral("Unrelated"), &unrelated);
    QSignalSpy ownerClicks(&ownerButton, &QPushButton::clicked);
    QSignalSpy unrelatedClicks(&unrelatedButton, &QPushButton::clicked);
    const QRect available = qApp->primaryScreen()->availableGeometry();
    owner.setGeometry(available.right() - 100, available.bottom() - 80, 100, 80);
    unrelated.setGeometry(available.left() + 50, available.top() + 100, 100, 80);
    owner.show();
    unrelated.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    QVERIFY(QTest::qWaitForWindowExposed(&unrelated));
    ModalityObserver ownerState;
    ModalityObserver unrelatedState;
    owner.windowHandle()->installEventFilter(&ownerState);
    unrelated.windowHandle()->installEventFilter(&unrelatedState);

    AdModal modal(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.setPreset(AdModal::Preset::Confirm);
    modal.setWindowTitle(QStringLiteral("Destroy pinned window"));
    modal.setText(QStringLiteral("Destroy this pinned window?"));
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    QVERIFY(ownerState.blocked);
    QVERIFY(!unrelatedState.blocked);
    QVERIFY(surface->isEnabled());
    QCOMPARE(modal.windowModality(), Qt::WindowModal);
    QCOMPARE(surface->windowModality(), Qt::NonModal);
    QVERIFY(available.contains(surface->frameGeometry()));
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
      NSWindow* nativeOwner = reinterpret_cast<NSView*>(owner.winId()).window;
      QVERIFY(!window.isSheet);
      QVERIFY(window.movable);
      QVERIFY(orderedAbove(window, nativeOwner));
      [nativeOwner makeKeyAndOrderFront:nil];
      QVERIFY(NSApp.keyWindow != nativeOwner);
      QVERIFY(orderedAbove(window, nativeOwner));
    }
    QTest::mouseClick(owner.windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      ownerButton.geometry().center());
    QTest::mouseClick(unrelated.windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      unrelatedButton.geometry().center());
    QCOMPARE(ownerClicks.count(), 0);
    QCOMPARE(unrelatedClicks.count(), 1);

    QWidget* panel = modalSection(surface, "ad-modal-panel");
    QVERIFY(panel);
    const QPoint before = surface->pos();
    const QPoint local(8, 8);
    const QPoint press = panel->mapToGlobal(local);
    const QPoint delta(-60, -40);
    QMouseEvent down(QEvent::MouseButtonPress, local, press, Qt::LeftButton, Qt::LeftButton,
                     Qt::NoModifier);
    QApplication::sendEvent(panel, &down);
    QMouseEvent move(QEvent::MouseMove, surface->mapFromGlobal(press + delta), press + delta,
                     Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(surface, &move);
    QMouseEvent up(QEvent::MouseButtonRelease, surface->mapFromGlobal(press + delta), press + delta,
                   Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(surface, &up);
    qApp->processEvents();
    QCOMPARE(surface->pos(), before + delta);
    QVERIFY(ownerState.blocked);
    QTest::mouseClick(surface->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      modal.rejectButton()->mapTo(surface, modal.rejectButton()->rect().center()));
    QVERIFY(!modal.isOpen());
    QVERIFY(!ownerState.blocked);
    QVERIFY(QGuiApplication::modalWindow() == nullptr);
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      QVERIFY(reinterpret_cast<NSView*>(surface->winId()).window.parentWindow == nil);
    }
    modal.open();
    QVERIFY(ownerState.blocked);
    QVERIFY(available.contains(surface->frameGeometry()));
    QTest::mouseClick(surface->windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      modal.acceptButton()->mapTo(surface, modal.acceptButton()->rect().center()));
    QVERIFY(!modal.isOpen());
    QVERIFY(!ownerState.blocked);
    QVERIFY(!unrelatedState.blocked);
    QTest::mouseClick(owner.windowHandle(), Qt::LeftButton, Qt::NoModifier,
                      ownerButton.geometry().center());
    QCOMPARE(ownerClicks.count(), 1);
  }

  void macOwnerModalReleasesBlockingOnChangesAndDestruction() {
    QWidget owner;
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    ModalityObserver ownerState;
    owner.windowHandle()->installEventFilter(&ownerState);
    auto modal = std::make_unique<AdModal>(&owner);
    modal->setMode(AdModal::Mode::Window);
    modal->open();
    QVERIFY(ownerState.blocked);
    modal->setWindowModality(Qt::NonModal);
    QVERIFY(!ownerState.blocked);
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      QWidget* surface = modal->acceptButton()->window();
      QVERIFY(reinterpret_cast<NSView*>(surface->winId()).window.parentWindow == nil);
    }
    modal->setWindowModality(Qt::WindowModal);
    QVERIFY(ownerState.blocked);
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      QWidget* surface = modal->acceptButton()->window();
      QVERIFY(orderedAbove(reinterpret_cast<NSView*>(surface->winId()).window,
                           reinterpret_cast<NSView*>(owner.winId()).window));
    }
    modal.reset();
    QVERIFY(!ownerState.blocked);
    QVERIFY(QGuiApplication::modalWindow() == nullptr);
  }

  void macNestedOwnerModalsCloseThroughActiveModalWidget() {
    QWidget owner;
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    ModalityObserver ownerState;
    owner.windowHandle()->installEventFilter(&ownerState);
    AdModal outer(&owner);
    outer.setMode(AdModal::Mode::Window);
    outer.setWindowTitle(QStringLiteral("Outer modal"));
    outer.open();
    QWidget* outerSurface = visibleOverlaySurface(outer.windowTitle());
    QVERIFY(outerSurface);
    ModalityObserver outerState;
    outerSurface->windowHandle()->installEventFilter(&outerState);
    AdModal inner(outerSurface);
    inner.setMode(AdModal::Mode::Window);
    inner.setWindowTitle(QStringLiteral("Inner modal"));
    inner.open();
    QVERIFY(ownerState.blocked);
    QVERIFY(outerState.blocked);
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      NSWindow* nativeOuter = reinterpret_cast<NSView*>(outerSurface->winId()).window;
      NSWindow* nativeInner =
          reinterpret_cast<NSView*>(inner.acceptButton()->window()->winId()).window;
      QVERIFY(orderedAbove(nativeInner, nativeOuter));
      NSWindow* nativeOwner = reinterpret_cast<NSView*>(owner.winId()).window;
      [nativeOwner orderFront:nil];
      QVERIFY(orderedAbove(nativeOuter, nativeOwner));
      QVERIFY(orderedAbove(nativeInner, nativeOuter));
      [nativeOwner orderWindow:NSWindowAbove relativeTo:nativeInner.windowNumber];
      [nativeInner orderBack:nil];
      QVERIFY(orderedAbove(nativeOuter, nativeOwner));
      QVERIFY(orderedAbove(nativeInner, nativeOuter));
      [nativeOuter makeKeyAndOrderFront:nil];
      QVERIFY(NSApp.keyWindow != nativeOuter);
    }
    QVERIFY(QApplication::activeModalWidget());
    QApplication::activeModalWidget()->close();
    QVERIFY(!inner.isOpen());
    QVERIFY(outer.isOpen());
    QVERIFY(ownerState.blocked);
    QVERIFY(!outerState.blocked);
    QVERIFY(QApplication::activeModalWidget());
    QApplication::activeModalWidget()->close();
    QVERIFY(!outer.isOpen());
    QVERIFY(!ownerState.blocked);
    QVERIFY(QApplication::activeModalWidget() == nullptr);
  }

  void macWindowChromeSurvivesSurfaceChanges() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowTitle(QStringLiteral("Native modal chrome"));
    const auto verifyChrome = [&] {
      QWidget* surface = visibleOverlaySurface(modal.windowTitle());
      QVERIFY(surface);
      QVERIFY(!surface->windowFlags().testFlag(Qt::FramelessWindowHint));
      QVERIFY(surface->windowFlags().testFlag(Qt::WindowTitleHint));
      QVERIFY(surface->windowFlags().testFlag(Qt::ExpandedClientAreaHint));
      QVERIFY(surface->windowFlags().testFlag(Qt::NoTitleBarBackgroundHint));
      QVERIFY(!surface->testAttribute(Qt::WA_TranslucentBackground));
      surface->layout()->activate();
      QWidget* panel = modalSection(surface, "ad-modal-panel");
      QVERIFY(panel);
      QCOMPARE(panel->mapTo(surface, QPoint()).y(), 0);
      if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
        QVERIFY(window);
        QVERIFY(window.styleMask & NSWindowStyleMaskTitled);
        QVERIFY(window.styleMask & NSWindowStyleMaskFullSizeContentView);
        QVERIFY(window.hasShadow);
        QVERIFY(window.titlebarAppearsTransparent);
        QCOMPARE(window.titleVisibility, NSWindowTitleHidden);
        QVERIFY([window standardWindowButton:NSWindowCloseButton].hidden);
        QVERIFY([window standardWindowButton:NSWindowMiniaturizeButton].hidden);
        QVERIFY([window standardWindowButton:NSWindowZoomButton].hidden);
      }
    };
    modal.open();
    verifyChrome();
    modal.setWindowAlwaysOnTop(true);
    verifyChrome();
    modal.setWindowTaskbarVisible(true);
    verifyChrome();
    modal.setWindowTitle(QStringLiteral("Updated native title"));
    verifyChrome();
    modal.setWindowAlwaysOnTop(false);
    modal.setWindowTaskbarVisible(false);
    verifyChrome();
    modal.setWindowResizable(true);
    verifyChrome();
    modal.close();
    modal.open();
    verifyChrome();
    modal.close();
  }
#endif

  void serviceShowInfoWithoutOwnerShowsDialog() {
    QPointer<AdModal> modal;
    {
      AdModal* opened = adqt::widgets::AdModalService::showInfo(
          {.mode = AdModal::Mode::Window, .text = QStringLiteral("Tray info")}, nullptr);
      QVERIFY(opened != nullptr);
      modal = opened;
    }
    qApp->processEvents();
    QVERIFY(modal != nullptr);
    QVERIFY(modal->isOpen());
    QVERIFY2(visibleOverlaySurface(), "service modal without owner has no visible surface");
    modal->close();
    QVERIFY(!modal->isOpen());
  }

  void windowChromeSurvivesModalBlocking_data() {
    QTest::addColumn<Qt::WindowModality>("modality");
    QTest::addColumn<bool>("accept");
    QTest::newRow("owner-reject") << Qt::WindowModal << false;
    QTest::newRow("owner-accept") << Qt::WindowModal << true;
    QTest::newRow("application-reject") << Qt::ApplicationModal << false;
    QTest::newRow("application-accept") << Qt::ApplicationModal << true;
  }

  void windowChromeSurvivesModalBlocking() {
    QFETCH(Qt::WindowModality, modality);
    QFETCH(bool, accept);
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowTaskbarVisible(true);
    modal.setWindowResizable(true);
    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowMaximizeButtonVisible(true);
    modal.setWindowTitle(QStringLiteral("Blocking chrome"));
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    QVERIFY(nativeWindowControlsAreHidden(surface));
    ModalityObserver observer;
    surface->windowHandle()->installEventFilter(&observer);
    QDialog child(surface);
    child.setWindowModality(modality);
    child.show();
    QVERIFY(observer.blocked);
    QVERIFY(nativeWindowControlsAreHidden(surface));
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
      QVERIFY(![window standardWindowButton:NSWindowCloseButton].enabled);
      QVERIFY([window standardWindowButton:NSWindowMiniaturizeButton].enabled);
      QVERIFY([window standardWindowButton:NSWindowZoomButton].enabled);
    }
#endif
    if (accept) {
      child.accept();
    } else {
      child.reject();
    }
    QVERIFY(!observer.blocked);
    QVERIFY(modal.isOpen());
    QVERIFY(nativeWindowControlsAreHidden(surface));
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
      QVERIFY([window standardWindowButton:NSWindowCloseButton].enabled);
      QVERIFY([window standardWindowButton:NSWindowMiniaturizeButton].enabled);
      QVERIFY([window standardWindowButton:NSWindowZoomButton].enabled);
    }
#endif
    modal.close();
  }

  void windowChromeSurvivesSizeHintChanges_data() {
    QTest::addColumn<bool>("minimize");
    QTest::addColumn<bool>("maximize");
    QTest::newRow("neither") << false << false;
    QTest::newRow("minimize") << true << false;
    QTest::newRow("maximize") << false << true;
    QTest::newRow("both") << true << true;
  }

  void windowChromeSurvivesSizeHintChanges() {
    QFETCH(bool, minimize);
    QFETCH(bool, maximize);
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowTaskbarVisible(true);
    modal.setWindowResizable(true);
    modal.setWindowMinimizeButtonVisible(minimize);
    modal.setWindowMaximizeButtonVisible(maximize);
    modal.setWindowTitle(QStringLiteral("Size hint chrome"));
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    QVERIFY(nativeWindowControlsAreHidden(surface));
    surface->setMinimumSize(surface->minimumSize() + QSize(10, 10));
    QVERIFY(nativeWindowControlsAreHidden(surface));
    surface->setMaximumSize(surface->size() + QSize(50, 50));
    QVERIFY(nativeWindowControlsAreHidden(surface));
    surface->setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
    QVERIFY(nativeWindowControlsAreHidden(surface));
    modal.close();
  }

  void windowChromeSurvivesFileDialogCancellation_data() {
    QTest::addColumn<bool>("directory");
    QTest::newRow("reload-image") << false;
    QTest::newRow("export-directory") << true;
  }

  void windowChromeLeavesNativeControlsUntouched() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.open();
    modal.close();

    QWidget native(nullptr, Qt::Window | Qt::WindowTitleHint | Qt::WindowCloseButtonHint |
                                Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint);
    native.resize(400, 300);
    native.show();
    QVERIFY(QTest::qWaitForWindowExposed(&native));
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      NSWindow* window = reinterpret_cast<NSView*>(native.winId()).window;
      for (const NSWindowButton kind :
           {NSWindowCloseButton, NSWindowMiniaturizeButton, NSWindowZoomButton}) {
        NSButton* button = [window standardWindowButton:kind];
        QVERIFY(button);
        QVERIFY(!button.hidden);
        button.hidden = YES;
        QVERIFY(button.hidden);
        button.hidden = NO;
        QVERIFY(!button.hidden);
      }
      native.setMinimumSize(200, 150);
      QVERIFY(![window standardWindowButton:NSWindowCloseButton].hidden);
      QVERIFY(![window standardWindowButton:NSWindowMiniaturizeButton].hidden);
      QVERIFY(![window standardWindowButton:NSWindowZoomButton].hidden);
    }
#endif
  }

  void windowChromeSurvivesFileDialogCancellation() {
    QFETCH(bool, directory);
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowTaskbarVisible(true);
    modal.setWindowResizable(true);
    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowMaximizeButtonVisible(true);
    modal.setWindowTitle(QStringLiteral("File picker chrome"));
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    QVERIFY(nativeWindowControlsAreHidden(surface));
    for (int attempt = 0; attempt < 2; ++attempt) {
      QFileDialog dialog(surface);
      dialog.setFileMode(directory ? QFileDialog::Directory : QFileDialog::ExistingFile);
      QSignalSpy finished(&dialog, &QDialog::finished);
      dialog.open();
      bool hiddenWhileChoosing = nativeWindowControlsAreHidden(surface);
#ifdef Q_OS_MACOS
      if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
        QTRY_VERIFY([window.attachedSheet isKindOfClass:NSOpenPanel.class]);
        hiddenWhileChoosing = nativeWindowControlsAreHidden(surface);
        [static_cast<NSOpenPanel*>(window.attachedSheet) cancel:nil];
      } else
#endif
      {
        dialog.reject();
      }
      QTRY_COMPARE(finished.count(), 1);
      QCOMPARE(finished.first().first().toInt(), int(QDialog::Rejected));
      QVERIFY(modal.isOpen());
      QVERIFY(surface->isVisible());
      QVERIFY(nativeWindowControlsAreHidden(surface));
      QVERIFY(hiddenWhileChoosing);
    }
    modal.close();
  }

  void windowInteractionLifecycle() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowResizable(true);
    modal.setWindowTitle(QStringLiteral("Window interaction"));
    modal.present();
    auto* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QSignalSpy started(&modal, &AdModal::windowInteractionStarted);
    QSignalSpy finished(&modal, &AdModal::windowInteractionFinished);
    const auto interaction = [&](bool active) {
#ifdef Q_OS_WIN
      if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        SendMessageW(reinterpret_cast<HWND>(surface->winId()),
                     active ? WM_ENTERSIZEMOVE : WM_EXITSIZEMOVE, 0, 0);
        return;
      }
#endif
#ifdef Q_OS_MACOS
      if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
        [NSNotificationCenter.defaultCenter
            postNotificationName:active ? NSWindowWillStartLiveResizeNotification
                                        : NSWindowDidEndLiveResizeNotification
                          object:window];
        return;
      }
#endif
      Q_UNUSED(active)
    };
    if (QGuiApplication::platformName() != QStringLiteral("windows") &&
        QGuiApplication::platformName() != QStringLiteral("cocoa")) {
      QSKIP("Native window interaction notifications require Windows or Cocoa");
    }
    surface->move(surface->pos() + QPoint(5, 5));
    surface->resize(surface->size() + QSize(10, 10));
    QCOMPARE(started.count(), 0);
    QCOMPARE(finished.count(), 0);
    interaction(true);
    interaction(true);
    QCOMPARE(started.count(), 1);
    interaction(false);
    interaction(false);
    QCOMPARE(finished.count(), 1);
    interaction(true);
    surface->hide();
    QCOMPARE(started.count(), 2);
    QCOMPARE(finished.count(), 2);
    QVERIFY(!surface->isVisible());
    surface->show();
    interaction(true);
    QCOMPARE(started.count(), 3);
    modal.close();
    QCOMPARE(finished.count(), 3);
  }

  void resizableWindowRetainsGeometryAndReopensAtDefault() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowScreen(qApp->primaryScreen());
    modal.setWindowPreferredSize(QSize(960, 640));
    modal.setWindowMinimumSize(QSize(640, 480));
    modal.setWindowResizable(true);
    modal.setCentered(true);
    modal.setFooterVisible(false);
    modal.setWindowTitle(QStringLiteral("Resizable translation"));
    auto* content = new QLabel(QStringLiteral("Content"));
    modal.setContentWidget(content);
    modal.present();
    auto* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    const QRect available = qApp->primaryScreen()->availableGeometry().adjusted(16, 16, -16, -16);
    const QSize initial = QSize(960, 640).boundedTo(available.size());
    QCOMPARE(surface->size(), initial);
    QCOMPARE(surface->minimumSize(), QSize(640, 480).boundedTo(available.size()));
    QVERIFY((surface->geometry().center() - available.center()).manhattanLength() <= 2);
    QCOMPARE(content->window(), surface);
    surface->resize(initial - QSize(40, 40));
    surface->move(surface->pos() + QPoint(11, 7));
    const QRect changed = surface->geometry();
    modal.setWindowTitle(QStringLiteral("Updated title"));
    content->setText(QStringLiteral("More content that must not reset window geometry"));
    AdModal::ComponentTokens tokens;
    tokens.contentBg = QColor(Qt::darkGray);
    modal.setComponentTokens(tokens);
    QEvent languageChange(QEvent::LanguageChange);
    QApplication::sendEvent(surface, &languageChange);
    qApp->processEvents();
    modal.present();
    QCOMPARE(surface->geometry(), changed);
    surface->showMinimized();
    modal.present();
    QVERIFY(!surface->isMinimized());
    QCOMPARE(surface->geometry(), changed);
    modal.close();
    modal.present();
    QCOMPARE(content->window(), surface);
    QCOMPARE(surface->size(), initial);
    QVERIFY((surface->geometry().center() - available.center()).manhattanLength() <= 2);
    modal.close();
  }

  // Component tokens must pad only the modal's content area: the content
  // widget tracks the token, while the header section stays exactly where the
  // theme insets place it.
  void contentPaddingTokensPadOnlyTheContentArea() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowScreen(qApp->primaryScreen());
    modal.setWindowPreferredSize(QSize(480, 360));
    modal.setWindowResizable(true);
    modal.setFooterVisible(false);
    modal.setWindowTitle(QStringLiteral("Content padding"));
    auto* content = new QLabel(QStringLiteral("Content"));
    modal.setContentWidget(content);
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface != nullptr);
    auto* header = surface->findChild<QWidget*>(QStringLiteral("ad-modal-header"));
    QVERIFY(header != nullptr);

    AdModal::ComponentTokens tokens;
    tokens.bodyPaddingHorizontal = 0;
    tokens.bodyPaddingVertical = 0;
    tokens.contentPaddingHorizontal = 30;
    tokens.contentPaddingVertical = 26;
    modal.setComponentTokens(tokens);
    qApp->processEvents();
    const QPoint headerWithLargePadding = header->mapTo(surface, QPoint(0, 0));
    const QPoint contentWithLargePadding = content->mapTo(surface, QPoint(0, 0));

    tokens.contentPaddingHorizontal = 7;
    tokens.contentPaddingVertical = 5;
    modal.setComponentTokens(tokens);
    qApp->processEvents();
    const QPoint contentWithSmallPadding = content->mapTo(surface, QPoint(0, 0));

    QCOMPARE(contentWithLargePadding.x() - contentWithSmallPadding.x(), 23);
    QCOMPARE(contentWithLargePadding.y() - contentWithSmallPadding.y(), 21);
    QCOMPARE(contentWithSmallPadding.x(), 7);
    // The header is the first panel item, so its position follows only the
    // theme insets and must not move when the content area is re-padded.
    QCOMPARE(header->mapTo(surface, QPoint(0, 0)), headerWithLargePadding);
    modal.close();
  }

  // The header bottom margin token gaps the header and the content area:
  // the content moves by the token while the header itself stays put. A
  // non-resizable surface keeps sections at their hint sizes, so the margin
  // is not absorbed by extra-space redistribution.
  void headerMarginBottomTokenGapsHeaderAndContent() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowScreen(qApp->primaryScreen());
    modal.setWindowPreferredSize(QSize(480, 360));
    modal.setFooterVisible(false);
    modal.setWindowTitle(QStringLiteral("Header margin"));
    auto* content = new QLabel(QStringLiteral("Content"));
    modal.setContentWidget(content);
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface != nullptr);
    auto* header = surface->findChild<QWidget*>(QStringLiteral("ad-modal-header"));
    QVERIFY(header != nullptr);

    AdModal::ComponentTokens tokens;
    tokens.bodyPaddingHorizontal = 0;
    tokens.bodyPaddingVertical = 0;
    tokens.contentPaddingHorizontal = 7;
    tokens.contentPaddingVertical = 5;
    tokens.headerPaddingVertical = 0;
    tokens.headerMarginBottom = 12;
    modal.setComponentTokens(tokens);
    qApp->processEvents();
    const QPoint contentWithGap = content->mapTo(surface, QPoint(0, 0));
    const QMargins headerWithGapMargins = header->layout()->contentsMargins();

    tokens.headerMarginBottom = 0;
    modal.setComponentTokens(tokens);
    qApp->processEvents();
    const QPoint contentWithoutGap = content->mapTo(surface, QPoint(0, 0));
    const QMargins headerMarginsWithoutGap = header->layout()->contentsMargins();

    // The margin lands in the header layout's bottom edge; distribution of
    // leftover space may absorb geometry shifts, so assert the applied
    // margins rather than absolute content geometry.
    QCOMPARE(headerWithGapMargins.bottom() - headerMarginsWithoutGap.bottom(), 12);
    QCOMPARE(headerMarginsWithoutGap.bottom(), 0);
    QCOMPARE(headerMarginsWithoutGap.top(), headerWithGapMargins.top());
    QVERIFY(contentWithoutGap.y() <= contentWithGap.y());
    QCOMPARE(contentWithoutGap.x(), contentWithGap.x());
    modal.close();
  }

  void headerActionsStayAtRightEdge_data() {
    QTest::addColumn<AdModal::Mode>("mode");
    QTest::addColumn<AdModal::Preset>("preset");
    for (const auto mode : {AdModal::Mode::Overlay, AdModal::Mode::Window}) {
      for (const auto preset :
           {AdModal::Preset::Plain, AdModal::Preset::Info, AdModal::Preset::Success,
            AdModal::Preset::Error, AdModal::Preset::Warning, AdModal::Preset::Confirm}) {
        QTest::addRow("mode-%d-preset-%d", static_cast<int>(mode), static_cast<int>(preset))
            << mode << preset;
      }
    }
  }

  void presetCloseButtonVisibility_data() { headerActionsStayAtRightEdge_data(); }

  void presetCloseButtonVisibility() {
    QFETCH(AdModal::Mode, mode);
    QFETCH(AdModal::Preset, preset);
    QWidget owner;
    owner.resize(800, 600);
    owner.show();

    AdModal modal(&owner);
    modal.setOwnerWindow(&owner);
    modal.setMode(mode);
    QSignalSpy visibilityChanges(&modal, &AdModal::closeButtonVisibleChanged);
    modal.setPreset(preset);
    const bool defaultVisible = preset == AdModal::Preset::Plain;
    QCOMPARE(modal.closeButtonVisible(), defaultVisible);
    QCOMPARE(visibilityChanges.size(), defaultVisible ? 0 : 1);
    modal.setWindowTitle(QStringLiteral("Preset visibility"));
    modal.setText(QStringLiteral("Dialog body"));
    bool styledCloseVisible = !defaultVisible;
    modal.setSemanticStyleResolver([&](const AdModal::StyleContext& context) {
      styledCloseVisible = context.closeButtonVisible;
      return AdModal::SemanticStyles{};
    });
    modal.open();
    auto* close = modal.closeButton();
    QVERIFY(close);
    qApp->processEvents();
    QCOMPARE(close->isVisible(), defaultVisible);
    QCOMPARE(close->parentWidget()->isVisible(), defaultVisible);
    QCOMPARE(styledCloseVisible, defaultVisible);

    // Defaults follow the preset until the caller explicitly chooses a value.
    modal.setPreset(AdModal::Preset::Plain);
    QVERIFY(modal.closeButtonVisible());
    QVERIFY(close->isVisible());
    modal.setPreset(preset);
    QCOMPARE(close->isVisible(), defaultVisible);
    modal.setCloseButtonVisible(true);
    modal.setPreset(AdModal::Preset::Confirm);
    QVERIFY(modal.closeButtonVisible());
    QVERIFY(close->isVisible());
    QVERIFY(styledCloseVisible);
    modal.setCloseButtonVisible(false);
    modal.setPreset(AdModal::Preset::Plain);
    QVERIFY(!modal.closeButtonVisible());
    QVERIFY(!close->isVisible());
    QVERIFY(!styledCloseVisible);
    modal.close();

    // Setting the current default is still an explicit choice, even before open.
    AdModal explicitlyVisible;
    explicitlyVisible.setCloseButtonVisible(true);
    explicitlyVisible.setPreset(preset);
    QVERIFY(explicitlyVisible.closeButtonVisible());
    AdModal explicitlyHidden;
    explicitlyHidden.setPreset(AdModal::Preset::Error);
    explicitlyHidden.setCloseButtonVisible(false);
    explicitlyHidden.setPreset(AdModal::Preset::Plain);
    QVERIFY(!explicitlyHidden.closeButtonVisible());
  }

  void preparedWindowHonorsRequestedScope() {
    using adqt::widgets::AdModalService;
    QWidget owner;
    QWidget independent;
    owner.show();
    independent.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    QVERIFY(QTest::qWaitForWindowExposed(&independent));
    ModalityObserver ownerState;
    ModalityObserver independentState;
    owner.windowHandle()->installEventFilter(&ownerState);
    independent.windowHandle()->installEventFilter(&independentState);
    for (auto scope : {Qt::WindowModal, Qt::ApplicationModal}) {
      QObject lifetime;
      AdModalService::Request request;
      request.mode = AdModal::Mode::Window;
      request.preset = AdModal::Preset::Confirm;
      request.windowModality = scope;
      auto* modal = AdModalService::create(request, &lifetime, &owner);
      QCOMPARE(modal->parent(), &lifetime);
      QCOMPARE(modal->ownerWindow(), &owner);
      QVERIFY(!modal->isOpen());
      QVERIFY(!ownerState.blocked);
      QSignalSpy accepted(modal, &AdModal::accepted);
      modal->open();
      QVERIFY(ownerState.blocked);
      QCOMPARE(independentState.blocked, scope == Qt::ApplicationModal);
      modal->acceptButton()->click();
      QCOMPARE(accepted.count(), 1);
      QVERIFY(!ownerState.blocked);
      QVERIFY(!independentState.blocked);
    }
  }

  void servicePresetCloseButtonVisibility_data() {
    QTest::addColumn<AdModal::Mode>("mode");
    QTest::newRow("overlay") << AdModal::Mode::Overlay;
    QTest::newRow("window") << AdModal::Mode::Window;
  }

  void servicePresetCloseButtonVisibility() {
    QFETCH(AdModal::Mode, mode);
    QWidget owner;
    owner.resize(800, 600);
    owner.show();
    using adqt::widgets::AdModalService;
    for (const auto factory :
         {AdModalService::showInfo, AdModalService::showSuccess, AdModalService::showError,
          AdModalService::showWarning, AdModalService::showConfirm}) {
      for (const auto visible :
           {std::optional<bool>{}, std::optional<bool>{false}, std::optional<bool>{true}}) {
        AdModalService::Request request;
        request.mode = mode;
        request.closeButtonVisible = visible;
        QPointer<AdModal> modal = factory(request, &owner);
        QVERIFY(modal && modal->isOpen());
        QCOMPARE(modal->closeButtonVisible(), visible.value_or(false));
        qApp->processEvents();
        QVERIFY(modal->closeButton());
        QCOMPARE(modal->closeButton()->isVisible(), visible.value_or(false));
        modal->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(modal.isNull());
      }
    }
  }

  void headerActionsStayAtRightEdge() {
    QFETCH(AdModal::Mode, mode);
    QFETCH(AdModal::Preset, preset);
    QWidget owner;
    owner.resize(800, 600);
    owner.show();

    AdModal modal(&owner);
    modal.setOwnerWindow(&owner);
    modal.setMode(mode);
    modal.setPreset(preset);
    modal.setCloseButtonVisible(true);
    modal.setWindowTitle(QStringLiteral("Screen recording"));
    modal.setText(QStringLiteral("Unable to export recording: encode error"));
    modal.setStandardButtons(AdModal::StandardButton::Ok);
    modal.open();
    auto* close = modal.closeButton();
    QVERIFY(close);
    auto* header = close->parentWidget();
    QVERIFY(header && header->layout());
    qApp->processEvents();
    QVERIFY(close->isVisible());
    QCOMPARE(close->geometry().right(), header->layout()->contentsRect().right());

    // Both a hidden preset title and an empty plain title must leave the
    // actions anchored, including when title visibility changes while open.
    for (const auto& title : {QString(), QStringLiteral("Restored title")}) {
      modal.setWindowTitle(title);
      qApp->processEvents();
      QCOMPARE(close->geometry().right(), header->layout()->contentsRect().right());
    }

    if (mode == AdModal::Mode::Window) {
      modal.setWindowMinimizeButtonVisible(true);
      modal.setWindowMaximizeButtonVisible(true);
      modal.setWindowAlwaysOnTopButtonVisible(true);
      qApp->processEvents();
      int nextLeft = close->geometry().left();
      for (const auto* name :
           {"ad-modal-always-on-top", "ad-modal-maximize", "ad-modal-minimize"}) {
        auto* action = header->findChild<QToolButton*>(QString::fromLatin1(name));
        QVERIFY(action && action->isVisible());
        QCOMPARE(action->geometry().right() + 1, nextLeft);
        nextLeft = action->geometry().left();
      }
      QCOMPARE(close->geometry().right(), header->layout()->contentsRect().right());
    }
    modal.close();
  }

  // The panel's outer vertical inset lives on the header top and footer
  // bottom. Message/confirmation presets hide that header by default, so the body must inherit
  // the same inset instead of sitting flush against the panel edge.
  void hiddenEdgeSectionsInheritOuterVerticalInset() {
    AdModal reference;
    reference.setMode(AdModal::Mode::Window);
    reference.setWindowTitle(QStringLiteral("Reference"));
    reference.setText(QStringLiteral("Body"));
    reference.open();
    QWidget* referenceSurface = visibleOverlaySurface(QStringLiteral("Reference"));
    QVERIFY(referenceSurface != nullptr);
    auto* referenceHeader = modalSection(referenceSurface, "ad-modal-header");
    auto* referenceBody = modalSection(referenceSurface, "ad-modal-body");
    auto* referenceFooter = modalSection(referenceSurface, "ad-modal-footer");
    QVERIFY(referenceHeader != nullptr && !referenceHeader->isHidden());
    QVERIFY(referenceBody != nullptr);
    QVERIFY(referenceFooter != nullptr && !referenceFooter->isHidden());
    const int outerTop = sectionMargins(referenceSurface, "ad-modal-header").top();
    const int outerBottom = sectionMargins(referenceSurface, "ad-modal-footer").bottom();
    QVERIFY(outerTop > 0);
    QVERIFY(outerBottom > 0);
    QCOMPARE(sectionMargins(referenceSurface, "ad-modal-body").top(), 0);
    QCOMPARE(sectionMargins(referenceSurface, "ad-modal-body").bottom(), 0);
    reference.close();

    AdModal confirm;
    confirm.setMode(AdModal::Mode::Window);
    confirm.setPreset(AdModal::Preset::Confirm);
    confirm.setWindowTitle(QStringLiteral("Delete preset"));
    confirm.setText(QStringLiteral("Delete preset \"1049 x 700\"? This action cannot be undone"));
    confirm.open();
    QWidget* confirmSurface = visibleOverlaySurface(QStringLiteral("Delete preset"));
    QVERIFY(confirmSurface != nullptr);
    auto* confirmHeader = modalSection(confirmSurface, "ad-modal-header");
    auto* confirmBody = modalSection(confirmSurface, "ad-modal-body");
    auto* confirmFooter = modalSection(confirmSurface, "ad-modal-footer");
    auto* confirmPanel = modalSection(confirmSurface, "ad-modal-panel");
    auto* confirmIcon = modalSection(confirmSurface, "ad-modal-title-icon");
    QVERIFY(confirmHeader != nullptr && confirmHeader->isHidden());
    QVERIFY(confirmBody != nullptr);
    QVERIFY(confirmFooter != nullptr && !confirmFooter->isHidden());
    QVERIFY(confirmPanel != nullptr);
    QVERIFY(confirmIcon != nullptr);
    QCOMPARE(sectionMargins(confirmSurface, "ad-modal-body").top(), outerTop);
    QCOMPARE(sectionMargins(confirmSurface, "ad-modal-body").bottom(), 0);
    QCOMPARE(confirmIcon->mapTo(confirmPanel, QPoint(0, 0)).y(), outerTop);

    confirm.setFooterVisible(false);
    QVERIFY(confirmFooter->isHidden());
    QCOMPARE(sectionMargins(confirmSurface, "ad-modal-body").top(), outerTop);
    QCOMPARE(sectionMargins(confirmSurface, "ad-modal-body").bottom(), outerBottom);
    confirm.close();

    QWidget owner;
    owner.resize(800, 600);
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));

    AdModal overlayConfirm(&owner);
    overlayConfirm.setOwnerWindow(&owner);
    overlayConfirm.setPreset(AdModal::Preset::Confirm);
    overlayConfirm.setCloseButtonVisible(false);
    overlayConfirm.setWindowTitle(QStringLiteral("Overlay confirm"));
    overlayConfirm.setText(QStringLiteral("This action cannot be undone"));
    overlayConfirm.open();
    QWidget* overlaySurface = owner.findChild<QWidget*>(QString::fromLatin1(kOverlayObjectName));
    QVERIFY(overlaySurface != nullptr);
    auto* overlayHeader = modalSection(overlaySurface, "ad-modal-header");
    QVERIFY(overlayHeader != nullptr && overlayHeader->isHidden());
    QCOMPARE(sectionMargins(overlaySurface, "ad-modal-body").top(), outerTop);
    QCOMPARE(sectionMargins(overlaySurface, "ad-modal-body").bottom(), 0);
    overlayConfirm.close();
  }

  void windowOpeningAndSurfaceLookup() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    auto* content = new QLabel(QStringLiteral("Content"));
    modal.setContentWidget(content);
    int openings = 0;
    connect(&modal, &AdModal::aboutToOpen, &modal, [&] {
      ++openings;
      QVERIFY(!modal.isOpen());
      QVERIFY(!content->isVisible());
      modal.setWindowAlwaysOnTop(openings == 1);
      modal.present();  // A nested presentation must not start another opening.
    });
    modal.presentWithoutActivating();
    QWidget* surface = content->window();
    QVERIFY(surface->isVisible());
    QCOMPARE(AdModal::fromWindow(surface), &modal);
    QVERIFY(!AdModal::fromWindow(content));
    QVERIFY(!AdModal::fromWindow(nullptr));
    QVERIFY(surface->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    modal.present();
    modal.open();
    QCOMPARE(openings, 1);
    modal.close();
    QVERIFY(!AdModal::fromWindow(surface));
    modal.present();
    QCOMPARE(openings, 2);
    QCOMPARE(AdModal::fromWindow(content->window()), &modal);
    QVERIFY(!content->window()->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    modal.close();

    auto* disposable = new AdModal;
    connect(disposable, &AdModal::aboutToOpen, disposable, [disposable] { delete disposable; });
    disposable->present();
  }

  // Taskbar visibility swaps the detached Qt::Tool surface for a plain
  // Qt::Window, and the extra chrome buttons drive minimize and always-on-top
  // without disturbing the window geometry.
  void windowChromeButtonsAndTaskbarSurface() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowScreen(qApp->primaryScreen());
    modal.setWindowPreferredSize(QSize(480, 360));
    modal.setWindowResizable(true);
    modal.setWindowTaskbarVisible(true);
    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowAlwaysOnTopButtonVisible(true);
    modal.setWindowTitle(QStringLiteral("Chrome"));
    auto* content = new QLabel(QStringLiteral("Content"));
    modal.setContentWidget(content);
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface != nullptr);
    QVERIFY(QTest::qWaitForWindowExposed(surface));

    QCOMPARE(surface->windowFlags() & Qt::WindowType_Mask, Qt::Window);
    auto* minimize = surface->findChild<QToolButton*>(QStringLiteral("ad-modal-minimize"));
    auto* pin = surface->findChild<QToolButton*>(QStringLiteral("ad-modal-always-on-top"));
    QVERIFY(minimize != nullptr);
    QVERIFY(pin != nullptr);
    QVERIFY(minimize->isVisible());
    QVERIFY(pin->isVisible());
    QVERIFY(!modal.windowAlwaysOnTop());
    QVERIFY(!pin->isChecked());

    connect(&modal, &AdModal::windowAlwaysOnTopChanged, &modal, [&](bool enabled) {
      QCOMPARE(pin->isChecked(), enabled);
      QCOMPARE(surface->windowFlags().testFlag(Qt::WindowStaysOnTopHint), enabled);
    });
    const QRect geometry = surface->geometry();
    pin->click();
    QVERIFY(modal.windowAlwaysOnTop());
    QVERIFY(pin->isChecked());
    QVERIFY(surface->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    QCOMPARE(surface->geometry(), geometry);

    minimize->click();
    QTRY_VERIFY(surface->isMinimized());
    modal.present();
    QTRY_VERIFY(!surface->isMinimized());
    QCOMPARE(surface->geometry(), geometry);
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
      const auto hwnd = reinterpret_cast<HWND>(surface->winId());
      QVERIFY((GetWindowLongPtr(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
    }
#endif

    pin->click();
    QVERIFY(!modal.windowAlwaysOnTop());
    QVERIFY(!pin->isChecked());
    QVERIFY(!surface->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    QCOMPARE(surface->geometry(), geometry);

    // Toggling after the surface exists must keep the taskbar surface type.
    modal.setWindowTaskbarVisible(false);
    QCOMPARE(surface->windowFlags() & Qt::WindowType_Mask, Qt::Tool);
    modal.setWindowTaskbarVisible(true);
    QCOMPARE(surface->windowFlags() & Qt::WindowType_Mask, Qt::Window);
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
      const auto hwnd = reinterpret_cast<HWND>(surface->winId());
      const LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
      QCOMPARE(style & (WS_CAPTION | WS_SYSMENU | WS_THICKFRAME),
               LONG_PTR(WS_CAPTION | WS_SYSMENU | WS_THICKFRAME));
      QCOMPARE(GetWindowLongPtr(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED, LONG_PTR(0));
    }
#endif
    modal.close();
  }

  void alwaysOnTopPreservesSurfaceAndNativeChrome_data() {
    QTest::addColumn<AdModal::WindowTitleBar>("titleBar");
    QTest::newRow("default-caption") << AdModal::WindowTitleBar::Default;
    QTest::newRow("platform-caption") << AdModal::WindowTitleBar::Platform;
  }

  void alwaysOnTopPreservesSurfaceAndNativeChrome() {
    QFETCH(AdModal::WindowTitleBar, titleBar);
    AdModal modal(nullptr, titleBar);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowTaskbarVisible(true);
    modal.setWindowResizable(true);
    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowMaximizeButtonVisible(true);
    modal.setWindowAlwaysOnTopButtonVisible(true);
    modal.setWindowAlwaysOnTop(true);
    modal.setWindowTitle(QStringLiteral("Stable stacking"));
    modal.open();
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    const WId id = surface->winId();
    const QRect geometry = surface->geometry();
    const auto otherFlags = surface->windowFlags() & ~Qt::WindowStaysOnTopHint;
    auto* pin = surface->findChild<QToolButton*>(QStringLiteral("ad-modal-always-on-top"));
    QVERIFY(pin && pin->isVisible() && pin->isChecked());
    SurfaceLifecycleObserver observer;
    surface->installEventFilter(&observer);
#ifdef Q_OS_MACOS
    nativeOrders.clear();
#endif
    for (bool pinned : {false, true, false, true}) {
      pin->click();
      QCoreApplication::processEvents();
      QCOMPARE(observer.disruptions, 0);
      QCOMPARE(surface->winId(), id);
      QCOMPARE(surface->geometry(), geometry);
      QVERIFY(surface->isVisible());
      QCOMPARE(modal.windowAlwaysOnTop(), pinned);
      QCOMPARE(pin->isChecked(), pinned);
      QCOMPARE(surface->windowFlags() & ~Qt::WindowStaysOnTopHint, otherFlags);
      QCOMPARE(surface->windowFlags().testFlag(Qt::WindowStaysOnTopHint), pinned);
#ifdef Q_OS_MACOS
      if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
        NSWindow* window = reinterpret_cast<NSView*>(id).window;
        QCOMPARE(window.level, pinned ? NSModalPanelWindowLevel : NSNormalWindowLevel);
      }
#endif
#ifdef Q_OS_WIN
      if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        const auto hwnd = reinterpret_cast<HWND>(id);
        const LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
        const LONG_PTR exStyle = GetWindowLongPtr(hwnd, GWL_EXSTYLE);
        QCOMPARE((exStyle & WS_EX_TOPMOST) != 0, pinned);
        QCOMPARE(style & (WS_CAPTION | WS_SYSMENU | WS_THICKFRAME),
                 LONG_PTR(WS_CAPTION | WS_SYSMENU | WS_THICKFRAME));
        QCOMPARE(exStyle & WS_EX_LAYERED, LONG_PTR(0));
      }
#endif
    }
#ifdef Q_OS_MACOS
    for (const auto& order : nativeOrders) {
      if (order.title == modal.windowTitle()) {
        QVERIFY(order.mode != NSWindowOut);
      }
    }
#endif
    surface->removeEventFilter(&observer);
    modal.close();
  }

  void windowMaximizeRestoreAndIcon() {
    QWidget mainWindow;
    mainWindow.resize(600, 400);
    mainWindow.show();
    QObject lifetime(&mainWindow);
    AdModal modal(&lifetime);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.setWindowScreen(qApp->primaryScreen());
    modal.setWindowPreferredSize(QSize(480, 360));
    modal.setWindowMinimumSize(QSize(240, 180));
    modal.setWindowResizable(true);
    modal.setWindowTaskbarVisible(true);
    modal.setWindowMinimizeButtonVisible(true);
    modal.setWindowMaximizeButtonVisible(true);
    modal.setWindowTitle(QStringLiteral("Independent window chrome"));
    AdModal::ComponentTokens tokens;
    tokens.closeIconColor = QColor(36, 96, 156);
    modal.setComponentTokens(tokens);
    auto* content = new QLabel(QStringLiteral("Content"));
    modal.setContentWidget(content);
    QPixmap firstPixmap(16, 16);
    firstPixmap.fill(Qt::red);
    const QIcon firstIcon(firstPixmap);
    QSignalSpy iconChanged(&modal, &AdModal::windowIconChanged);
    modal.setWindowIcon(firstIcon);
    QCOMPARE(iconChanged.count(), 1);
    modal.setWindowIcon(firstIcon);
    QCOMPARE(iconChanged.count(), 1);
    modal.open();
    QWidget* surface = content->window();
    QVERIFY(QTest::qWaitForWindowExposed(surface));
    QVERIFY(surface != &mainWindow);
    QVERIFY(surface->parentWidget() == nullptr);
    QVERIFY(modal.ownerWindow() == nullptr);
    QCOMPARE(surface->windowModality(), Qt::NonModal);
    QCOMPARE(surface->windowFlags() & Qt::WindowType_Mask, Qt::Window);
    QCOMPARE(surface->windowIcon().cacheKey(), firstIcon.cacheKey());
    auto* icon = surface->findChild<QLabel*>(QStringLiteral("ad-modal-window-icon"));
    auto* maximize = surface->findChild<QToolButton*>(QStringLiteral("ad-modal-maximize"));
    auto* minimize = surface->findChild<QToolButton*>(QStringLiteral("ad-modal-minimize"));
    QVERIFY(icon && icon->isVisible() && !icon->pixmap().isNull());
    QVERIFY(maximize && maximize->isVisible() && maximize->isEnabled());
    QVERIFY(minimize && minimize->isVisible());
    const auto verifyWindowSizeIcon = [maximize, minimize](const adqt::icons::IconRef& glyph) {
      const QSize size = minimize->iconSize();
      const qreal ratio = maximize->devicePixelRatioF();
      const QIcon expected(adqt::icons::renderIconPixmap(glyph, {size, ratio}));
      QVERIFY(!expected.isNull());
      QCOMPARE(maximize->iconSize(), size);
      QCOMPARE(maximize->icon().pixmap(size, ratio).toImage(),
               expected.pixmap(size, ratio).toImage());
    };
    const auto iconColors = adqt::icons::IconColors::primary(*tokens.closeIconColor);
    const auto maximizeIcon = adqt::widgets::icons::outlined::WindowMaximize(iconColors);
    verifyWindowSizeIcon(maximizeIcon);
    QCOMPARE(maximize->focusPolicy(), Qt::StrongFocus);
    QCOMPARE(maximize->accessibleName(), QStringLiteral("Maximize"));
    QCOMPARE(maximize->toolTip(), QStringLiteral("Maximize"));
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
      const auto hwnd = reinterpret_cast<HWND>(surface->winId());
      const LONG_PTR style = GetWindowLongPtr(hwnd, GWL_STYLE);
      QCOMPARE(style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX),
               LONG_PTR(WS_MINIMIZEBOX | WS_MAXIMIZEBOX));
      QCOMPARE(GetWindowLongPtr(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW, LONG_PTR(0));
      QVERIFY(GetWindow(hwnd, GW_OWNER) == nullptr);
      QVERIFY(SendMessageW(hwnd, WM_GETICON, ICON_SMALL, 0) != 0);
      QVERIFY(SendMessageW(hwnd, WM_GETICON, ICON_BIG, 0) != 0);
    }
#endif
#ifdef Q_OS_MACOS
    if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
      NSWindow* window = reinterpret_cast<NSView*>(surface->winId()).window;
      QVERIFY(window.styleMask & NSWindowStyleMaskClosable);
      QVERIFY(window.styleMask & NSWindowStyleMaskMiniaturizable);
      QVERIFY(window.styleMask & NSWindowStyleMaskResizable);
      QVERIFY([window standardWindowButton:NSWindowMiniaturizeButton].enabled);
      QVERIFY([window standardWindowButton:NSWindowZoomButton].enabled);
      QVERIFY([window standardWindowButton:NSWindowMiniaturizeButton].hidden);
      QVERIFY([window standardWindowButton:NSWindowZoomButton].hidden);
    }
#endif
    const QRect normal = surface->geometry();
    maximize->click();
    QTRY_VERIFY(surface->isMaximized());
    QCOMPARE(maximize->accessibleName(), QStringLiteral("Restore"));
    QCOMPARE(maximize->toolTip(), QStringLiteral("Restore"));
    verifyWindowSizeIcon(adqt::widgets::icons::outlined::WindowRestore(iconColors));
    QCOMPARE(surface->normalGeometry(), normal);
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
      const auto hwnd = reinterpret_cast<HWND>(surface->winId());
      MONITORINFO monitor{};
      monitor.cbSize = sizeof(monitor);
      QVERIFY(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor));
      RECT bounds{};
      QVERIFY(GetClientRect(hwnd, &bounds));
      POINT origin{};
      QVERIFY(ClientToScreen(hwnd, &origin));
      QCOMPARE(origin.x, monitor.rcWork.left);
      QCOMPARE(origin.y, monitor.rcWork.top);
      QCOMPARE(origin.x + bounds.right, monitor.rcWork.right);
      QCOMPARE(origin.y + bounds.bottom, monitor.rcWork.bottom);
    }
#endif
    minimize->click();
    QTRY_VERIFY(surface->isMinimized());
    modal.present();
    QTRY_VERIFY(surface->isMaximized() && !surface->isMinimized());
    maximize->click();
    QTRY_VERIFY(!surface->isMaximized());
    QTRY_COMPARE(surface->geometry(), normal);
    QCOMPARE(maximize->accessibleName(), QStringLiteral("Maximize"));
    verifyWindowSizeIcon(maximizeIcon);
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
      const auto hwnd = reinterpret_cast<HWND>(surface->winId());
      SendMessageW(hwnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
      QTRY_VERIFY(surface->isMaximized());
      QCOMPARE(maximize->accessibleName(), QStringLiteral("Restore"));
      SendMessageW(hwnd, WM_SYSCOMMAND, SC_RESTORE, 0);
      QTRY_VERIFY(!surface->isMaximized());
      QTRY_COMPARE(surface->geometry(), normal);
      QCOMPARE(maximize->accessibleName(), QStringLiteral("Maximize"));
    }
#endif

    QPixmap replacementPixmap(16, 16);
    replacementPixmap.fill(Qt::blue);
    const QIcon replacement(replacementPixmap);
    modal.setWindowIcon(replacement);
    QCOMPARE(iconChanged.count(), 2);
    QCOMPARE(surface->windowIcon().cacheKey(), replacement.cacheKey());
    QCOMPARE(icon->pixmap().toImage().pixelColor(0, 0), QColor(Qt::blue));
    QEvent densityChange(QEvent::DevicePixelRatioChange);
    QApplication::sendEvent(surface, &densityChange);
    QCOMPARE(surface->geometry(), normal);
    mainWindow.hide();
    QVERIFY(modal.isOpen() && surface->isVisible());
    modal.setWindowIcon({});
    QVERIFY(modal.windowIcon().isNull());
    QVERIFY(icon->isHidden());
    modal.close();
  }

  void defaultWindowChromePreservesDialogCapabilities() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowTitle(QStringLiteral("Default dialog chrome"));
    QVERIFY(!modal.windowMaximizeButtonVisible());
    QVERIFY(modal.windowIcon().isNull());
    auto* content = new QLabel(QStringLiteral("Content"));
    modal.setContentWidget(content);
    modal.open();
    QWidget* surface = content->window();
    auto* maximize = surface->findChild<QToolButton*>(QStringLiteral("ad-modal-maximize"));
    auto* icon = surface->findChild<QLabel*>(QStringLiteral("ad-modal-window-icon"));
    QVERIFY(maximize && maximize->isHidden());
    QVERIFY(icon && icon->isHidden());
    QVERIFY(!surface->windowFlags().testFlag(Qt::WindowMaximizeButtonHint));
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
      const auto hwnd = reinterpret_cast<HWND>(surface->winId());
      QCOMPARE(GetWindowLongPtr(hwnd, GWL_STYLE) & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX), LONG_PTR(0));
    }
#endif
    modal.setWindowMaximizeButtonVisible(true);
    QVERIFY(maximize->isVisible() && !maximize->isEnabled());
    QVERIFY(!surface->windowFlags().testFlag(Qt::WindowMaximizeButtonHint));
    modal.setWindowResizable(true);
    QVERIFY(maximize->isEnabled());
    QVERIFY(surface->windowFlags().testFlag(Qt::WindowMaximizeButtonHint));
    modal.setWindowMaximizeButtonVisible(false);
    QVERIFY(maximize->isHidden());
    QVERIFY(!surface->windowFlags().testFlag(Qt::WindowMaximizeButtonHint));
    modal.close();
  }

  void explicitScreenCentersOnEachAvailableDisplay() {
    for (QScreen* screen : qApp->screens()) {
      qInfo() << "Modal display:" << screen->name() << screen->availableGeometry()
              << "DPR:" << screen->devicePixelRatio();
      AdModal modal;
      modal.setMode(AdModal::Mode::Window);
      modal.setWindowModeDetached(true);
      modal.setWindowModality(Qt::NonModal);
      modal.setWindowScreen(screen);
      modal.setWindowPreferredSize(QSize(960, 640));
      modal.setWindowMinimumSize(QSize(640, 480));
      modal.setWindowResizable(true);
      modal.setCentered(true);
      modal.open();
      auto* surface = visibleOverlaySurface();
      QVERIFY(surface);
      QVERIFY(QTest::qWaitForWindowExposed(surface));
      QTRY_COMPARE(surface->screen(), screen);
      const QRect available = screen->availableGeometry().adjusted(16, 16, -16, -16);
      QCOMPARE(surface->size(), QSize(960, 640).boundedTo(available.size()));
      QVERIFY((surface->geometry().center() - available.center()).manhattanLength() <= 2);
      modal.close();
    }
  }

  void explicitGeometryClampsOversizedMinimumToScreen() {
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowScreen(qApp->primaryScreen());
    modal.setWindowPreferredSize(QSize(100000, 100000));
    modal.setWindowMinimumSize(QSize(90000, 90000));
    modal.setWindowResizable(true);
    modal.setCentered(true);
    modal.open();
    auto* surface = visibleOverlaySurface();
    QVERIFY(surface);
    const QRect available = qApp->primaryScreen()->availableGeometry().adjusted(16, 16, -16, -16);
    QCOMPARE(surface->size(), available.size());
    QCOMPARE(surface->minimumSize(), available.size());
    QVERIFY(available.contains(surface->geometry()));
    modal.close();
  }

  void explicitAnchorCentersDetachedWindow() {
    for (QScreen* screen : qApp->screens()) {
      const QRect available = screen->availableGeometry().adjusted(16, 16, -16, -16);
      const QPoint center =
          available.topLeft() + QPoint(available.width() * 2 / 5, available.height() * 2 / 5);
      const QRect anchor(center - QPoint(40, 30), QSize(81, 61));
      for (bool resizable : {false, true}) {
        AdModal modal;
        modal.setMode(AdModal::Mode::Window);
        modal.setWindowModeDetached(true);
        modal.setWindowModality(Qt::NonModal);
        modal.setWindowScreen(screen);
        modal.setWindowAnchorGeometry(anchor);
        modal.setWindowPreferredSize(QSize(200, 120));
        modal.setWindowResizable(resizable);
        modal.setCentered(true);
        modal.open();
        auto* surface = visibleOverlaySurface();
        QVERIFY(surface);
        QCOMPARE(modal.windowAnchorGeometry(), anchor);
        QVERIFY(!modal.ownerWindow());
        QVERIFY(!surface->parentWidget());
        QVERIFY((surface->geometry().center() - center).manhattanLength() <= 2);
        if (!resizable) {
          modal.setWindowPreferredSize(QSize(240, 160));
          QVERIFY((surface->geometry().center() - center).manhattanLength() <= 2);
        }
        modal.close();
        modal.setWindowAnchorGeometry({});
        modal.open();
        surface = visibleOverlaySurface();
        QVERIFY(surface);
        QVERIFY((surface->geometry().center() - available.center()).manhattanLength() <= 2);
        modal.close();
      }
    }
  }

  void explicitAnchorClampsToAvailableScreen() {
    QScreen* screen = qApp->primaryScreen();
    const QRect available = screen->availableGeometry().adjusted(16, 16, -16, -16);
    for (bool resizable : {false, true}) {
      AdModal modal;
      modal.setMode(AdModal::Mode::Window);
      modal.setWindowModeDetached(true);
      modal.setWindowScreen(screen);
      modal.setWindowAnchorGeometry(QRect(available.topLeft(), QSize(10, 10)));
      modal.setWindowPreferredSize(QSize(200, 120));
      modal.setWindowResizable(resizable);
      modal.setCentered(true);
      modal.open();
      auto* surface = visibleOverlaySurface();
      QVERIFY(surface);
      QCOMPARE(surface->geometry().topLeft(), available.topLeft());
      QVERIFY(available.contains(surface->geometry()));
      modal.close();
    }
  }

  void detachedWindowDoesNotAcquireAmbientOwner() {
    QWidget owner;
    owner.show();
    AdModal modal;
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModeDetached(true);
    modal.setWindowModality(Qt::NonModal);
    modal.open();
    auto* surface = visibleOverlaySurface();
    QVERIFY(surface);
    QCOMPARE(modal.ownerWindow(), nullptr);
    QCOMPARE(surface->parentWidget(), nullptr);
    owner.hide();
    QVERIFY(modal.isOpen());
    modal.close();
  }

  void windowModeRetainsExplicitToolOwner() {
    QWidget ancestor;
    ancestor.show();
    QWidget owner(&ancestor, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint);
    owner.show();
    AdModal modal(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.setWindowModality(Qt::ApplicationModal);
    modal.setWindowTitle(QStringLiteral("Explicit tool owner"));
    const auto verify = [&] {
      QWidget* surface = visibleOverlaySurface(modal.windowTitle());
      QVERIFY(surface);
      QCOMPARE(surface->parentWidget(), &owner);
      QCOMPARE(surface->windowHandle()->transientParent(), owner.windowHandle());
#ifdef Q_OS_WIN
      if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        QCOMPARE(GetWindow(reinterpret_cast<HWND>(surface->winId()), GW_OWNER),
                 reinterpret_cast<HWND>(owner.winId()));
      }
#endif
      QCOMPARE(QApplication::activeModalWidget(), surface);
    };
    modal.open();
    verify();
    modal.setWindowTaskbarVisible(true);
    verify();
    modal.close();
    modal.open();
    verify();
    modal.setOwnerWindow(&ancestor);
    QWidget* surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QCOMPARE(surface->windowHandle()->transientParent(), ancestor.windowHandle());
    modal.setWindowModeDetached(true);
    surface = visibleOverlaySurface(modal.windowTitle());
    QVERIFY(surface);
    QCOMPARE(surface->parentWidget(), nullptr);
    QCOMPARE(surface->windowHandle()->transientParent(), nullptr);
    modal.close();
  }

  // Control case: with a visible owner the dialog remains anchored to it.
  void windowModeWithOwnerStillCentersOnOwner() {
    QWidget owner;
    owner.setObjectName(QStringLiteral("tst-modal-owner"));
    owner.setGeometry(200, 200, 400, 300);
    owner.show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));

    AdModal modal(&owner);
    modal.setMode(AdModal::Mode::Window);
    modal.setCentered(true);
    modal.setWindowTitle(QStringLiteral("With owner"));
    modal.open();
    QVERIFY(modal.isOpen());

    QWidget* surface = visibleOverlaySurface(QStringLiteral("With owner"));
    QVERIFY(surface != nullptr);
    QCOMPARE(surface->parentWidget(), &owner);

    modal.close();
    QVERIFY(!modal.isOpen());
  }
};

}  // namespace

QTEST_MAIN(TstModalWindow)
#include "tst_modal_window.moc"
