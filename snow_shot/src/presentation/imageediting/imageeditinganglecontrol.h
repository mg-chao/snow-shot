// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/screenshotwheelinput.h"
#include <QTimer>
#include <functional>
#include <optional>

class IconNumericValuePreviewButton;
namespace adqt::widgets {
class AdPopover;
} // namespace adqt::widgets

namespace snow_shot::presentation {
class ImageEditingCanvas;
class ImageEditingDocument;
class ImageEditController;

// The provisional angle only affects the viewport. A completed interaction
// publishes a single request to the same history as the quarter-turn buttons.
class ImageEditingAngleControl final : public QObject {
  public:
    ImageEditingAngleControl(IconNumericValuePreviewButton& trigger, ImageEditingCanvas& canvas,
                             ImageEditingDocument& document, ImageEditController& edits,
                             std::function<bool()> begin);
    void sync(bool enabled);
    void finishWheel();
    void cancel();

  private:
    bool eventFilter(QObject* watched, QEvent* event) override;
    int angle() const;
    void refresh();
    void updateWidth();
    bool preview(int degrees);
    void commit(int degrees);
    void adjust(const QWheelEvent& wheel);
    void stopWheel();

    IconNumericValuePreviewButton& m_button;
    adqt::widgets::AdPopover* m_popup;
    ImageEditingCanvas& m_canvas;
    ImageEditingDocument& m_document;
    ImageEditController& m_edits;
    std::function<bool()> m_begin;
    std::optional<int> m_preview;
    WheelStepAccumulator m_steps;
    QTimer m_wheel;
};
} // namespace snow_shot::presentation
