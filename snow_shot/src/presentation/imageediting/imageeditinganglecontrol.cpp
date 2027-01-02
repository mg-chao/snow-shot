// SPDX-License-Identifier: GPL-3.0-or-later
#include "imageeditinganglecontrol.h"
#include "imageeditcontroller.h"
#include "snow_shot/presentation/imageeditingcanvas.h"
#include "../tools/screenshottoolpalettebuttons.h"
#include "widgets/popover.h"

#include <QApplication>
#include <QKeyEvent>
#include <QLocale>
#include <QPointer>

namespace snow_shot::presentation {
namespace {
QString angleText(double degrees) {
    return QLocale().toString(qRound(degrees)) + QChar(0xb0);
}
} // namespace

ImageEditingAngleControl::ImageEditingAngleControl(IconNumericValuePreviewButton& trigger,
                                                   ImageEditingCanvas& canvas,
                                                   ImageEditingDocument& document,
                                                   ImageEditController& edits,
                                                   std::function<bool()> begin)
    : m_button(trigger), m_canvas(canvas), m_document(document), m_edits(edits),
      m_begin(std::move(begin)) {
    m_wheel.setSingleShot(true);
    m_wheel.setInterval(250);
    connect(&m_wheel, &QTimer::timeout, this, [this] {
        if (m_preview)
            commit(*m_preview);
    });
    connect(&document, &ImageEditingDocument::baseImageChanged, this, [this] {
        stopWheel();
        m_preview.reset();
        refresh();
    });
    connect(&edits, &ImageEditController::failed, this, &ImageEditingAngleControl::cancel);

    trigger.setCompact(true);
    trigger.setReferenceIconSize({16, 16});
    trigger.setValueFormatter(angleText);
    ScreenshotToolPaletteNumericSliderConfig config;
    config.label =
        QT_TRANSLATE_NOOP("snow_shot::presentation::ImageEditingWindow", "Rotation angle");
    config.labelContext = "snow_shot::presentation::ImageEditingWindow";
    config.objectName = QStringLiteral("imageEditingAngleSlider");
    config.minimum = -ImageEditingTransform::halfTurn;
    config.maximum = ImageEditingTransform::halfTurn;
    config.step = 1;
    config.keyboardEnabled = true;
    config.readValue = [this] { return angle(); };
    config.tooltipFormatter = angleText;
    config.preview = [this](double value) { return preview(qRound(value)); };
    config.cancelPreview = [this] { cancel(); };
    config.commit = [this](double value) { commit(qRound(value)); };
    config.wheelGesture = [this](const QWheelEvent& wheel) { adjust(wheel); };
    m_popup = bindScreenshotToolPaletteNumericSlider(&trigger, config);
    m_popup->setObjectName(QStringLiteral("imageEditingAnglePopover"));
    m_popup->setPlacement(adqt::widgets::AdPopover::Placement::Top);
    connect(m_popup, &adqt::widgets::AdPopover::visibleChanged, this, [this](bool visible) {
        if (visible && m_wheel.isActive())
            qApp->installEventFilter(this);
    });
    trigger.installEventFilter(this);
    updateWidth();
    refresh();
}

int ImageEditingAngleControl::angle() const {
    return m_preview.value_or(m_document.transform().angle());
}

void ImageEditingAngleControl::updateWidth() {
    // Keep adjacent buttons stationary as the sign and number of digits change.
    m_button.setFixedWidth(m_button.contentWidth(angleText(-ImageEditingTransform::halfTurn)) + 14);
}

void ImageEditingAngleControl::refresh() {
    m_button.setValue(angle());
    m_button.setAccessibleDescription(m_button.valueText());
}

void ImageEditingAngleControl::sync(bool enabled) {
    m_button.setEnabled(enabled && !m_edits.busy());
}

bool ImageEditingAngleControl::preview(int degrees) {
    if (!m_button.isEnabled() || m_edits.busy())
        return false;
    const QPointer<ImageEditingAngleControl> guard(this);
    if (!m_preview && (!m_begin() || !guard))
        return false;
    m_preview = degrees;
    m_canvas.previewAngle(degrees);
    refresh();
    return true;
}

void ImageEditingAngleControl::commit(int degrees) {
    stopWheel();
    if (!preview(degrees))
        return;
    const QPointer<ImageEditingAngleControl> guard(this);
    m_edits.setAngle(degrees);
    // Equivalent endpoints and drags back to the initial value publish no change.
    if (guard && !m_edits.busy() && m_preview)
        cancel();
}

void ImageEditingAngleControl::cancel() {
    stopWheel();
    if (m_preview) {
        m_preview.reset();
        m_canvas.previewAngle(std::nullopt);
        refresh();
    }
}

void ImageEditingAngleControl::adjust(const QWheelEvent& wheel) {
    const int steps = m_steps.consume(wheel, pinnedWheelAngleDelta(wheel));
    if (wheel.phase() == Qt::ScrollEnd) {
        finishWheel();
        return;
    }
    constexpr auto limit = ImageEditingTransform::halfTurn;
    const auto next = std::clamp(angle() + steps, -limit, limit);
    if (next != angle() && preview(next)) {
        if (!m_wheel.isActive())
            qApp->installEventFilter(this);
        m_wheel.start();
    } else if (m_wheel.isActive() && wheel.phase() != Qt::ScrollMomentum) {
        // A high-resolution wheel may need several events for the next step.
        m_wheel.start();
    }
}

void ImageEditingAngleControl::stopWheel() {
    m_wheel.stop();
    m_steps.reset();
    qApp->removeEventFilter(this);
}

void ImageEditingAngleControl::finishWheel() {
    if (m_wheel.isActive() && m_preview)
        commit(*m_preview);
}

bool ImageEditingAngleControl::eventFilter(QObject* watched, QEvent* event) {
    const auto type = event->type();
    if (watched == &m_button && (type == QEvent::LanguageChange || type == QEvent::LocaleChange ||
                                 type == QEvent::FontChange)) {
        updateWidth();
        refresh();
    }
    if (!m_wheel.isActive())
        return false;
    if (type == QEvent::KeyPress || type == QEvent::ShortcutOverride) {
        if (static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
            auto* widget = qobject_cast<QWidget*>(watched);
            auto* popup = m_popup->surfaceWidget();
            if (!widget || (widget->window() != m_button.window() &&
                            (!popup || widget->window() != popup->window())))
                return false;
            event->accept();
            if (type == QEvent::KeyPress)
                cancel();
            return true;
        }
        if (type == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() != Qt::Key_Shift)
            finishWheel();
    } else if (type == QEvent::MouseButtonPress || type == QEvent::TabletPress ||
               type == QEvent::ApplicationDeactivate) {
        finishWheel();
    }
    return false;
}
} // namespace snow_shot::presentation
