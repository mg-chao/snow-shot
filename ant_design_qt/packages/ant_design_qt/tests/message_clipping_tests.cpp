#include <QAccessible>
#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QLabel>
#include <QScreen>
#include <QCursor>
#include <QSignalSpy>
#include <QTest>
#include <QWidget>

#include "theme/theme.h"
#include "widgets/message.h"

using adqt::theme::ThemeConfig;
using adqt::theme::ThemeManager;
using adqt::widgets::AdMessage;

namespace {

void showOwner(QWidget* owner) {
  owner->resize(720, 480);
  owner->show();
  QVERIFY(QTest::qWaitForWindowExposed(owner));
  QCoreApplication::processEvents();
}

AdMessage::Request persistentRequest(const QString& content,
                                     AdMessage::Type type = AdMessage::Type::Info) {
  AdMessage::Request request;
  request.type = type;
  request.content = content;
  request.durationMs = 0;
  return request;
}

}  // namespace

class MessageClippingTest final : public QObject {
  Q_OBJECT

 private slots:
  void initTestCase() {
    qRegisterMetaType<AdMessage::Type>();
    qRegisterMetaType<AdMessage::CloseReason>();
    originalTheme_ = ThemeManager::instance().config();
  }

  void init() {
    ThemeConfig config = originalTheme_;
    config.motion = false;
    ThemeManager::instance().setConfig(config);
  }

  void cleanup() {
    adqt::widgets::AdMessageService::destroyAll();
    adqt::widgets::AdMessageService::setConfig({});
    ThemeManager::instance().setConfig(originalTheme_);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
  }

  void loadingMessageHidesWhenClippedAndReturnsAfterResize() {
    QWidget owner;
    showOwner(&owner);
    AdMessage messages(&owner);
    auto request = persistentRequest(QStringLiteral("Recognizing text"), AdMessage::Type::Loading);
    request.key = QStringLiteral("recognition");
    request.hideWhenClipped = true;
    auto* handle = messages.open(request);
    QVERIFY(handle);
    auto* notice = handle->noticeWidget();
    QVERIFY(notice->isVisible());
    const int requiredHeight = notice->geometry().bottom() + 1;

    owner.resize(720, requiredHeight);
    QCoreApplication::processEvents();
    QVERIFY(notice->isVisible());
    owner.resize(720, requiredHeight - 1);
    QCoreApplication::processEvents();
    QVERIFY(!notice->isVisible());
    QVERIFY(handle->isOpen());
    QCOMPARE(messages.count(), 1);
    QVERIFY(notice->parentWidget()->testAttribute(Qt::WA_TransparentForMouseEvents));

    owner.resize(40, 480);
    QCoreApplication::processEvents();
    QVERIFY(!notice->isVisible());
    owner.resize(720, 480);
    QCoreApplication::processEvents();
    QVERIFY(notice->isVisible());
    QVERIFY(owner.rect().contains(notice->geometry()));
    QVERIFY(!notice->parentWidget()->testAttribute(Qt::WA_TransparentForMouseEvents));

    owner.resize(80, 30);
    QCoreApplication::processEvents();
    request.content = QStringLiteral("Preparing text recognition components (50%)");
    QCOMPARE(messages.open(request), handle);
    QVERIFY(!notice->isVisible());
    messages.destroy(request.key);
    QCOMPARE(messages.count(), 0);
    owner.resize(720, 480);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
    QCOMPARE(messages.count(), 0);
  }

  void loadingMessageStartsHiddenInSmallOwnerWithMotion() {
    ThemeConfig config = originalTheme_;
    config.motion = true;
    ThemeManager::instance().setConfig(config);
    QWidget owner;
    showOwner(&owner);
    owner.resize(40, 30);
    AdMessage messages(&owner);
    auto request = persistentRequest(QStringLiteral("Recognizing text"), AdMessage::Type::Loading);
    request.hideWhenClipped = true;
    auto* handle = messages.open(request);
    QVERIFY(handle);
    QVERIFY(!handle->noticeWidget()->isVisible());
    QTest::qWait(400);
    QVERIFY(!handle->noticeWidget()->isVisible());
    owner.resize(720, 480);
    QCoreApplication::processEvents();
    QVERIFY(handle->noticeWidget()->isVisible());
  }

  void desktopStackUsesCursorScreenAndReleasesLastSurface() {
    QWidget owner;
    showOwner(&owner);
    QPointer<QWidget> active = QApplication::activeWindow();
    using adqt::widgets::AdMessageService;
    auto* first = AdMessageService::openOnCursorScreen(persistentRequest(QStringLiteral("First")));
    auto* second =
        AdMessageService::openOnCursorScreen(persistentRequest(QStringLiteral("Second")));
    QVERIFY(first && second);
    QPointer<QWidget> host = first->noticeWidget()->window();
    QCOMPARE(second->noticeWidget()->window(), host.data());
    QVERIFY(host->isVisible() && host->isWindow());
    QVERIFY(host->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    QVERIFY(host->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
    QVERIFY(host->windowFlags().testFlag(Qt::WindowTransparentForInput));
    auto* screen = QGuiApplication::screenAt(QCursor::pos());
    if (!screen) screen = QGuiApplication::primaryScreen();
    QCOMPARE(host->screen(), screen);
    const QRect area = screen->availableGeometry();
    QVERIFY(qAbs(host->geometry().center().x() - area.center().x()) <= 1);
    QCOMPARE(host->y(), area.y());
    QVERIFY(host->height() < area.height());
    QCOMPARE(QApplication::activeWindow(), active.data());
    first->close();
    QVERIFY(host && host->isVisible());
    second->close();
    QTRY_VERIFY(!host);
  }

  void updateDesktopContentInPlace() {
    auto* handle = adqt::widgets::AdMessageService::openOnCursorScreen(
        persistentRequest(QStringLiteral("OCR"), AdMessage::Type::Loading));
    QVERIFY(handle);
    QSignalSpy changed(handle, &adqt::widgets::AdMessageHandle::contentChanged);
    auto* notice = handle->noticeWidget();
    auto* label = notice->findChild<QLabel*>(QStringLiteral("ad-message-content"));
    QVERIFY(label);
    QPointer<QWidget> host = notice->window();
    const int originalWidth = host->width();
    const auto text = QStringLiteral("Recognizing text in the selected screenshot");
    handle->setContent(text);
    handle->setContent(text);
    QCOMPARE(changed.count(), 1);
    QCOMPARE(changed.first().first().toString(), text);
    QCOMPARE(handle->content(), text);
    QCOMPARE(handle->type(), AdMessage::Type::Loading);
    QCOMPARE(handle->noticeWidget(), notice);
    QCOMPARE(notice->window(), host.data());
    QVERIFY(host->width() > originalWidth);
    QCOMPARE(label->text(), text);
    auto* accessible = QAccessible::queryAccessibleInterface(notice);
    QVERIFY(accessible);
    QCOMPARE(accessible->text(QAccessible::Name), text);

    handle->close();
    handle->setContent(QStringLiteral("Late update"));
    QCOMPARE(changed.count(), 1);
    QVERIFY(!handle->isOpen());
    QTRY_VERIFY(!host);
  }

  void desktopNoticesAddTopInsetWithoutChangingWindowPlacement() {
    QWidget owner;
    showOwner(&owner);
    using adqt::widgets::AdMessageService;
    auto request = persistentRequest(QStringLiteral("Saved"));
    request.hideWhenClipped = true;
    auto* windowHandle = AdMessageService::open(request, &owner);
    auto* desktopHandle = AdMessageService::openOnCursorScreen(request);
    QVERIFY(windowHandle && desktopHandle);
    auto* windowNotice = windowHandle->noticeWidget();
    auto* desktopNotice = desktopHandle->noticeWidget();
    const int windowY = windowNotice->y();

    QCOMPARE(desktopNotice->y(), windowY + 83);
    QVERIFY(desktopNotice->isVisible());

    auto config = AdMessageService::config();
    config.topOffset += 16;
    AdMessageService::setConfig(config);
    QCOMPARE(windowNotice->y(), windowY + 16);
    QCOMPARE(desktopNotice->y(), windowNotice->y() + 83);
    QVERIFY(desktopNotice->isVisible());
  }

  void desktopNoticesFollowTheCursorBetweenScreens() {
    const auto screens = QGuiApplication::screens();
    if (screens.size() < 2) QSKIP("Exercised with the two-screen offscreen configuration");
    using adqt::widgets::AdMessageService;
    const auto previous = QCursor::pos();
    QCursor::setPos(screens[0]->geometry().center());
    auto* first =
        AdMessageService::openOnCursorScreen(persistentRequest(QStringLiteral("First screen")));
    QCursor::setPos(screens[1]->geometry().center());
    if (first) first->setContent(QStringLiteral("Still on the first screen"));
    auto* second =
        AdMessageService::openOnCursorScreen(persistentRequest(QStringLiteral("Second screen")));
    QCursor::setPos(previous);
    QVERIFY(first && second);
    QPointer<QWidget> firstHost = first->noticeWidget()->window();
    QPointer<QWidget> secondHost = second->noticeWidget()->window();
    QVERIFY(firstHost != secondHost);
    QCOMPARE(firstHost->screen(), screens[0]);
    QCOMPARE(secondHost->screen(), screens[1]);
    QVERIFY(screens[0]->availableGeometry().contains(firstHost->geometry()));
    QVERIFY(screens[1]->availableGeometry().contains(secondHost->geometry()));
    first->close();
    QTRY_VERIFY(!firstHost);
    QVERIFY(secondHost && secondHost->isVisible());
    second->close();
    QTRY_VERIFY(!secondHost);
  }

  void clippingSuppressionIsOptIn() {
    QWidget owner;
    showOwner(&owner);
    owner.resize(40, 30);
    AdMessage messages(&owner);
    auto* handle = messages.warning(persistentRequest(QStringLiteral("Warning")));
    QVERIFY(handle);
    QVERIFY(handle->noticeWidget()->isVisible());
  }

 private:
  ThemeConfig originalTheme_;
};

QTEST_MAIN(MessageClippingTest)

#include "message_clipping_tests.moc"
