#include "widgets/interaction_overlay_manager.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QPaintEvent>
#include <QScrollArea>
#include <QScrollBar>

#include <iostream>

namespace {

class OverlayEvents final : public QObject {
 public:
  int visibilityChanges = 0;
  int paints = 0;
  qint64 paintedPixels = 0;

  bool eventFilter(QObject*, QEvent* event) override {
    if (event->type() == QEvent::Hide || event->type() == QEvent::Show) {
      ++visibilityChanges;
    } else if (event->type() == QEvent::Paint) {
      ++paints;
      for (const QRect& rect : static_cast<QPaintEvent*>(event)->region()) {
        paintedPixels += rect.width() * rect.height();
      }
    }
    return false;
  }
};

void focus(QWidget& owner) {
  adqt::widgets::InteractionFocusRequest request;
  request.owner = &owner;
  request.baseRectInWindow = QRectF(owner.mapTo(owner.window(), QPoint()), owner.size());
  request.color = QColor(60, 90, 220);
  request.strokeWidth = 3;
  adqt::widgets::triggerInteractionFocus(request);
}

void flush() {
  QCoreApplication::sendPostedEvents();
  QCoreApplication::processEvents();
}

template <typename Step>
void measure(const char* scenario, QWidget& overlay, Step step) {
  for (int i = 0; i < 64; ++i) {
    step(i);
    flush();
  }
  OverlayEvents events;
  overlay.installEventFilter(&events);
  constexpr int iterations = 1024;
  QElapsedTimer timer;
  timer.start();
  for (int i = 0; i < iterations; ++i) {
    step(i);
    flush();
  }
  const double us = static_cast<double>(timer.nsecsElapsed()) / (1000 * iterations);
  std::cout << scenario << ',' << iterations << ',' << us << ',' << events.visibilityChanges << ','
            << events.paints << ',' << events.paintedPixels / iterations << '\n';
}

}  // namespace

int main(int argc, char** argv) {
#ifndef NDEBUG
  std::cerr << "Interaction overlay measurements require a Release build\n";
  return 1;
#else
  QApplication app(argc, argv);
  QWidget window;
  window.resize(960, 640);
  QScrollArea area(&window);
  area.setGeometry(20, 20, 920, 600);
  auto* content = new QWidget;
  content->resize(1000, 1000);
  area.setWidget(content);
  QWidget control(content);
  control.setGeometry(250, 300, 140, 36);
  QWidget anchor(&window);
  anchor.setGeometry(60, 60, 100, 36);
  window.show();
  flush();
  focus(control);
  flush();
  QWidget* overlay = nullptr;
  for (auto* widget : window.findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
    if (widget->property("adqt.interaction.overlay").toBool()) overlay = widget;
  }
  if (!overlay || !overlay->isVisible()) return 1;
  std::cout << "scenario,iterations,us_per_frame,visibility_changes,paints,pixels_per_frame\n";
  const auto offset = [](int i) { return qAbs(i % 128 - 64); };
  const auto move = [&](int i) { control.move(250 + offset(i), 300); };
  measure("move", *overlay, move);
  measure("scroll", *overlay, [&](int i) { area.verticalScrollBar()->setValue(offset(i)); });
  focus(anchor);
  measure("move-with-static-focus", *overlay, move);
  return 0;
#endif
}
