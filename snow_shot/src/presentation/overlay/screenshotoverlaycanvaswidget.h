#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYCANVASWIDGET_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYCANVASWIDGET_H

#include "snow_draw_qt/snow_canvas_widget.h"

class QPaintEvent;

class ScreenshotOverlayCanvasWidget final : public SnowCanvasWidget {
  public:
    using SnowCanvasWidget::SnowCanvasWidget;

  protected:
    void paintEvent(QPaintEvent* event) override;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOVERLAYCANVASWIDGET_H
