// SPDX-License-Identifier: Apache-2.0
#include "window_caption.h"

#include "antd_icons.h"
#include "icon_renderer.h"
#include "window_size_icon.h"
#ifdef Q_OS_MACOS
#include "detail/native_window_chrome.h"
#include "theme/theme_manager.h"
#include <QGuiApplication>
#endif

#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QToolButton>
#include <QStyleOptionFocusRect>

namespace adqt::widgets {
namespace {
constexpr int kCaptionHeight = 32;

class CaptionLabel final : public QLabel {
 public:
  explicit CaptionLabel(QWidget* parent) : QLabel(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setTextFormat(Qt::PlainText);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    QFont captionFont = QFontDatabase::systemFont(QFontDatabase::TitleFont);
#ifdef Q_OS_MACOS
    setAlignment(Qt::AlignCenter);
#else
#ifdef Q_OS_WIN
    captionFont.setPixelSize(13);
#else
    captionFont.setPixelSize(12);
#endif
    captionFont.setWeight(QFont::Normal);
    setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
#endif
    setFont(captionFont);
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    painter.setPen(palette().color(foregroundRole()));
#ifdef Q_OS_WIN
    constexpr auto elideMode = Qt::ElideMiddle;
#else
    constexpr auto elideMode = Qt::ElideRight;
#endif
    painter.drawText(rect(), static_cast<int>(alignment()) | Qt::TextSingleLine,
                     fontMetrics().elidedText(text(), elideMode, width()));
  }
};

enum class Action { Pin, Minimize, Maximize, Close };

class CaptionButton final : public QToolButton {
 public:
  CaptionButton(Action action, QWidget* parent) : QToolButton(parent), action_(action) {
    setFocusPolicy(Qt::NoFocus);
    setAutoRaise(true);
    setAttribute(Qt::WA_Hover);
    setFixedSize(action == Action::Pin ? kCaptionHeight : 46, kCaptionHeight);
  }

  void setMaximized(bool maximized) {
    maximized_ = maximized;
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    QColor ink = palette().color(QPalette::WindowText);
    if (isEnabled() && (underMouse() || isDown() || property("snowNativeCaptionHover").toBool())) {
      const bool close = action_ == Action::Close;
      const int channel = palette().color(QPalette::Window).lightness() < 128 ? 255 : 0;
      painter.fillRect(rect(), close ? (isDown() ? QColor(196, 43, 28) : QColor(232, 17, 35))
                                     : QColor(channel, channel, channel, isDown() ? 20 : 30));
      if (close) ink = Qt::white;
    }
    if (hasFocus()) {
      QStyleOptionFocusRect focus;
      focus.initFrom(this);
      focus.rect = rect().adjusted(2, 2, -2, -2);
      style()->drawPrimitive(QStyle::PE_FrameFocusRect, &focus, &painter, this);
    }
    const qreal dpr = devicePixelRatioF();
    if (action_ == Action::Pin) {
      const auto colors = adqt::icons::IconColors::primary(ink);
      const auto glyph = isChecked() ? adqt::icons::antd::filled::Pushpin(colors)
                                     : adqt::icons::antd::outlined::Pushpin(colors);
      constexpr int size = 14;
      painter.drawPixmap((width() - size) / 2, (height() - size) / 2,
                         adqt::icons::renderIconPixmap(glyph, {QSize(size, size), dpr}));
      return;
    }

    // Align strokes to the backing store, including when the button starts at a
    // fractional physical pixel in a scaled window.
    const int side = qRound(10 * dpr);
    const int stroke = qMax(1, qRound(dpr));
    const QPointF offset = painter.deviceTransform().map(QPointF());
    const QPointF center = QRectF(rect()).center() * dpr + offset;
    painter.scale(1 / dpr, 1 / dpr);
    painter.translate(QPointF(qRound(center.x() - side / 2.0), qRound(center.y() - side / 2.0)) -
                      offset);
    painter.setPen(QPen(ink, stroke));
    if (action_ == Action::Minimize) {
      painter.fillRect(QRect(0, (side - stroke) / 2, side, stroke), ink);
    } else if (action_ == Action::Maximize) {
      paintWindowSizeIcon(painter, side, stroke, qMax(stroke + 1, qRound(2 * dpr)), maximized_);
    } else {
      painter.setRenderHint(QPainter::Antialiasing);
      const qreal a = stroke / 2.0;
      const qreal b = side - a;
      painter.drawLine(QPointF(a, a), QPointF(b, b));
      painter.drawLine(QPointF(a, b), QPointF(b, a));
    }
  }

 private:
  Action action_;
  bool maximized_ = false;
};
}  // namespace

#ifdef Q_OS_WIN
class WindowCaption::CaptionIcon final : public QWidget {
 public:
  explicit CaptionIcon(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("ad-modal-window-icon"));
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setFixedSize(16, 16);
    hide();
  }

  void setIcon(const QIcon& icon) {
    if (icon_.cacheKey() == icon.cacheKey()) return;
    icon_ = icon;
    setVisible(!icon_.isNull());
    update();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    const QPixmap pixmap = icon_.pixmap(size(), devicePixelRatioF());
    const QPointF inset =
        QRectF(rect()).center() - QRectF(QPointF(), pixmap.deviceIndependentSize()).center();
    QPainter painter(this);
    if (!isActiveWindow()) painter.setOpacity(0.5);
    painter.drawPixmap(inset, pixmap);
  }

  void changeEvent(QEvent* event) override {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::ActivationChange) update();
  }

 private:
  QIcon icon_;
};
#endif

WindowCaption::WindowCaption(QWidget* parent)
    : QFrame(parent),
#ifdef Q_OS_WIN
      icon_(new CaptionIcon(this)),
      titleLayout_(new QHBoxLayout),
#endif
      title_(new CaptionLabel(this)),
      pin_(new CaptionButton(Action::Pin, this)),
      minimize_(new CaptionButton(Action::Minimize, this)),
      maximize_(new CaptionButton(Action::Maximize, this)),
      close_(new CaptionButton(Action::Close, this)) {
  setFixedHeight(kCaptionHeight);
#ifndef Q_OS_WIN
  setAutoFillBackground(true);
#endif
  pin_->setCheckable(true);
#ifdef Q_OS_MACOS
  if (QGuiApplication::platformName() == QStringLiteral("cocoa")) {
    title_->hide();
    setControlsVisible(false, true, true, true);
    return;
  }
#endif
  auto* layout = new QHBoxLayout(this);
  layout->setDirection(QBoxLayout::LeftToRight);
  layout->setSpacing(0);
#ifdef Q_OS_MACOS
  layout->addWidget(pin_);
  layout->addWidget(title_, 1);
#elif defined(Q_OS_WIN)
  layout->setContentsMargins(0, 0, 0, 0);
  titleLayout_->setContentsMargins(16, 0, 16, 0);
  titleLayout_->setSpacing(10);
  titleLayout_->addWidget(icon_, 0, Qt::AlignVCenter);
  titleLayout_->addWidget(title_, 1);
  layout->addLayout(titleLayout_, 1);
#else
  layout->setContentsMargins(16, 0, 0, 0);
  layout->addWidget(title_, 1);
#endif
#ifndef Q_OS_MACOS
  layout->addWidget(pin_);
  layout->addWidget(minimize_);
  layout->addWidget(maximize_);
  layout->addWidget(close_);
#endif
  setControlsVisible(false, true, true, true);
}

void WindowCaption::setControlsVisible(bool pin, bool minimize, bool maximize, bool close) {
  pin_->setVisible(pin);
#ifdef Q_OS_MACOS
  Q_UNUSED(minimize)
  Q_UNUSED(maximize)
  Q_UNUSED(close)
  if (layout()) {
    const int inset = pin ? 72 : 80;
    layout()->setContentsMargins(inset, 0, inset + (pin ? pin_->width() : 0), 0);
  } else {
    syncNativeTitleBar();
  }
  minimize_->hide();
  maximize_->hide();
  close_->hide();
#else
  minimize_->setVisible(minimize);
  maximize_->setVisible(maximize);
  close_->setVisible(close);
#endif
}

void WindowCaption::setMaximized(bool maximized) {
  static_cast<CaptionButton*>(maximize_)->setMaximized(maximized);
}

#ifdef Q_OS_WIN
void WindowCaption::setIcon(const QIcon& icon) {
  const bool wasHidden = icon_->isHidden();
  icon_->setIcon(icon);
  if (icon_->isHidden() != wasHidden) {
    // Keep the caption's size hint current before the modal updates its window constraints.
    titleLayout_->invalidate();
    layout()->invalidate();
  }
}
#endif

void WindowCaption::setCaptionColors(const QColor& text, const QColor& inactiveText,
                                     const QColor& background) {
  QPalette colors = palette();
  colors.setColor(QPalette::Active, QPalette::WindowText, text);
  colors.setColor(QPalette::Inactive, QPalette::WindowText, inactiveText);
  colors.setColor(QPalette::Disabled, QPalette::WindowText, inactiveText);
  colors.setColor(QPalette::Window, background);
  setPalette(colors);
#ifdef Q_OS_MACOS
  syncNativeTitleBar();
#endif
}

#ifdef Q_OS_MACOS
void WindowCaption::syncNativeTitleBar() {
  const auto& theme = adqt::theme::ThemeManager::instance().globalResolvedTheme();
  const int captionHeight = qRound(theme.values.controlHeight);
  setFixedHeight(captionHeight);
  pin_->setFixedHeight(captionHeight);
  detail::syncMacModalCaption(this, pin_);
}
#endif

}  // namespace adqt::widgets
