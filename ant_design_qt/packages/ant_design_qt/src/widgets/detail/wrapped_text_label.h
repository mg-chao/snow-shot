#pragma once

#include <QEvent>
#include <QLabel>
#include <QPainter>
#include <QStyle>
#include <QTextLayout>

#include <algorithm>

namespace adqt::widgets::detail {

// Keep QLabel's accessible interface while measuring and painting the same wrapped lines.
class WrappedTextLabel final : public QLabel {
 public:
  explicit WrappedTextLabel(Qt::Alignment alignment, QWidget* parent) : QLabel(parent) {
    setTextFormat(Qt::PlainText);
    setWordWrap(true);
    setAlignment(alignment | Qt::AlignTop);
    QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    policy.setHeightForWidth(true);
    setSizePolicy(policy);
  }

  void configure(const QString& text, const QFont& font, qreal lineHeight) {
    if (font != this->font() || lineHeight != lineHeight_) {
      setFont(font);
      lineHeight_ = lineHeight;
      invalidateTextLayout();
    }
    setContent(text);
  }

  void setContent(const QString& content) {
    if (content != text()) {
      setText(content);
      invalidateTextLayout();
    }
  }

  QSize sizeHint() const override {
    int width = 1;
    for (const QString& line : text().split(QLatin1Char('\n'))) {
      width = std::max(width, fontMetrics().horizontalAdvance(line));
    }
    width = std::min(width, 640);
    return QSize(width, heightForWidth(width));
  }
  QSize minimumSizeHint() const override { return QSize(0, qCeil(lineHeight_)); }
  bool hasHeightForWidth() const override { return true; }
  int heightForWidth(int width) const override {
    ensureLayout(width);
    return cachedHeight_;
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    ensureLayout(width());
    QPainter painter(this);
    painter.setPen(
        palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled, QPalette::WindowText));
    textLayout_.draw(&painter, QPointF());
  }
  void changeEvent(QEvent* event) override {
    QLabel::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::LayoutDirectionChange) {
      invalidateTextLayout();
    }
  }

 private:
  void invalidateTextLayout() {
    cachedWidth_ = -1;
    updateGeometry();
    update();
  }

  void ensureLayout(int width) const {
    width = std::max(1, width);
    if (cachedWidth_ == width) {
      return;
    }
    cachedWidth_ = width;
    QString content = text();
    content.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    content.replace(QLatin1Char('\n'), QChar::LineSeparator);
    textLayout_.setText(content);
    textLayout_.setFont(font());
    QTextOption option(QStyle::visualAlignment(layoutDirection(), alignment()));
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    option.setTextDirection(layoutDirection());
    textLayout_.setTextOption(option);
    textLayout_.setCacheEnabled(true);
    qreal y = 0;
    textLayout_.beginLayout();
    while (true) {
      QTextLine line = textLayout_.createLine();
      if (!line.isValid()) {
        break;
      }
      line.setLineWidth(width);
      const qreal height = std::max(lineHeight_, line.height());
      line.setPosition(QPointF(0, y + (height - line.height()) / 2));
      y += height;
    }
    textLayout_.endLayout();
    cachedHeight_ = qCeil(y);
  }

  qreal lineHeight_ = 22;
  mutable QTextLayout textLayout_;
  mutable int cachedWidth_ = -1;
  mutable int cachedHeight_ = 0;
};

}  // namespace adqt::widgets::detail
