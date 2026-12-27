#include "recordingeffectpreview.h"
#include "recordingeffectstyle.h"
#include "snow_shot/presentation/recordinginputs.h"
#include "widgets/detail/window_modality.h"
#include "recordingeffectgeometry.h"
#include "screenrecordingperfinstrumentation.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/screenrecordingareawindow.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_draw_qt/snow_canvas_widget.h"
#include <QApplication>
#include <QDialog>
#include <QPainter>
#include "antd_icons.h"
#include <algorithm>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dwmapi.h>
#endif

class RecordingStatusPrompt final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(RecordingStatusPrompt)

  public:
    explicit RecordingStatusPrompt(QWidget* parent) : QWidget(parent) {
        setObjectName(QStringLiteral("screenRecordingStatusPrompt"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setFocusPolicy(Qt::NoFocus);
        hide();
        refresh();
        connect(&snow_shot::presentation::styles::ThemeManager::instance(),
                &snow_shot::presentation::styles::ThemeManager::themeChanged, this,
                [this] { update(); });
    }

    void setStatus(const QString& format, bool microphone, bool systemAudio) {
        if (m_format == format && m_microphone == microphone && m_systemAudio == systemAudio)
            return;
        m_format = format;
        m_microphone = microphone;
        m_systemAudio = systemAudio;
        refresh();
    }

    void present(const QRectF& bounds, bool visible) {
        m_bounds = bounds;
        m_visible = visible;
        updateLayout();
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 150));
        painter.drawRoundedRect(rect(), 6, 6);
        painter.setPen(Qt::white);
        const int textWidth = fontMetrics().horizontalAdvance(m_text);
        painter.drawText(QRect(kPadding, 0, textWidth, height()), Qt::AlignCenter, m_text);
        namespace custom = snow_shot::presentation::icons::custom::outlined;
        const auto colors =
            snow_shot::presentation::styles::ThemeManager::instance().themeColorScheme().map;
        const auto microphoneColor = adqt::icons::IconColors::primary(
            m_microphone ? colors.colorSuccess : colors.colorError);
        const auto systemAudioColor = adqt::icons::IconColors::primary(
            m_systemAudio ? colors.colorSuccess : colors.colorError);
        const QRect microphone(kPadding + textWidth + kGap, (height() - kIconSize) / 2, kIconSize,
                               kIconSize);
        adqt::icons::paintIcon(&painter,
                               m_microphone ? custom::RecordingMicrophone(microphoneColor)
                                            : custom::RecordingMicrophoneOff(microphoneColor),
                               microphone);
        adqt::icons::paintIcon(&painter,
                               m_systemAudio ? adqt::icons::antd::outlined::Sound(systemAudioColor)
                                             : custom::RecordingSpeakerOff(systemAudioColor),
                               microphone.translated(kIconSize + kGap, 0));
    }

    void changeEvent(QEvent* event) override {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::LanguageChange || event->type() == QEvent::FontChange ||
            event->type() == QEvent::ApplicationFontChange)
            refresh();
    }

  private:
    void refresh() {
        m_text = snow_shot::presentation::recordingFormatLabel(m_format);
        setAccessibleName(
            tr("Format: %1; %2; %3")
                .arg(m_text, m_microphone ? tr("Microphone enabled") : tr("Microphone disabled"),
                     m_systemAudio ? tr("System audio enabled") : tr("System audio disabled")));
        updateLayout();
        update();
    }

    void updateLayout() {
        const QSize desired(fontMetrics().horizontalAdvance(m_text) +
                                2 * (kPadding + kGap + kIconSize),
                            std::max(fontMetrics().height(), kIconSize) + 16);
        const QRectF bounds = m_bounds.intersected(parentWidget()->rect());
        const bool fits = bounds.width() >= desired.width() && bounds.height() >= desired.height();
        resize(desired);
        move(qRound(bounds.center().x() - width() / 2.0),
             qRound(bounds.center().y() - height() / 2.0));
        setVisible(m_visible && fits);
        if (isVisible())
            raise();
    }

    static constexpr int kPadding = 12;
    static constexpr int kGap = 12;
    static constexpr int kIconSize = 20;
    QString m_format = QStringLiteral("mp4");
    QString m_text;
    bool m_microphone = false;
    bool m_systemAudio = false;
    bool m_visible = false;
    QRectF m_bounds;
};

RecordingEffectPreview::RecordingEffectPreview(ScreenRecordingAreaWindow& area,
                                               std::unique_ptr<RecordingEffectsSource> source)
    : QObject(&area), m_area(area),
      m_source(source ? std::move(source) : createNativeRecordingEffectsSource()),
      m_readout(new CanvasStatusReadout(&area)), m_statusPrompt(new RecordingStatusPrompt(&area)) {
    m_readout->setObjectName(QStringLiteral("screenRecordingMotionPreviewLabel"));
    m_readout->setMessage(CanvasStatusReadout::Message::MotionPreview);
    area.canvas()->setCustomRenderer(this);
    connect(&area, &ScreenRecordingAreaWindow::selectionLayoutChanged, this,
            &RecordingEffectPreview::updateReadout);
    qApp->installEventFilter(this);
    m_configurationTimer.setSingleShot(true);
    m_configurationTimer.setInterval(0);
    connect(&m_configurationTimer, &QTimer::timeout, this, [this]() { synchronize(); });
    connect(&snow_shot::presentation::styles::ThemeManager::instance(),
            &snow_shot::presentation::styles::ThemeManager::themeChanged, this, [this]() {
                m_configurationDirty = true;
                m_failed = false;
                m_configurationTimer.start();
            });
}

RecordingEffectPreview::~RecordingEffectPreview() {
    qApp->removeEventFilter(this);
    stopAndClear();
    m_area.canvas()->setCustomRenderer(nullptr);
    delete m_readout;
    delete m_statusPrompt;
}

void RecordingEffectPreview::configure(const RecordingPreviewScene& scene,
                                       const RecordingPreviewWebcamLayout& layout) {
    if (m_sessionEnding)
        return;
    const bool sameScene = m_scene == scene;
    if (sameScene && m_webcamLayout == layout)
        return;
    if (sameScene && scene.webcam) {
        // Layout edits share the active stream's generation. Keep its displayed frame
        // until the worker replaces it; rapid gestures must not starve presentation.
        m_webcamLayoutDirty = true;
    } else {
        // Clear with the old transform before changing the scene or disabling an effect.
        clearFrame();
        clearPlaybackFrame();
        ++m_generation;
        m_configurationDirty = true;
    }
    m_scene = scene;
    m_webcamLayout = layout;
    updateWebcamControl();
    m_failed = false;
    if (!scene.motionEnabled() && scene.playbackOverlay == 0)
        stopAndClear();
    // Status prompts remain available even when no native effect observer is needed.
    m_configurationTimer.start();
}

void RecordingEffectPreview::setStatusPrompts(bool enabled, const QString& format, bool microphone,
                                              bool systemAudio, bool showWithoutPreview) {
    m_showStatusWithoutPreview = showWithoutPreview;
    m_showStatusPrompts = enabled;
    m_statusPrompt->setStatus(format, microphone, systemAudio);
    updateReadout();
}

void RecordingEffectPreview::setEligible(bool eligible) {
    if (m_sessionEnding)
        return;
    if (m_eligible == eligible) {
        return;
    }
    m_eligible = eligible;
    m_failed = false;
    if (!eligible) {
        stopAndClear();
    } else {
        synchronize();
    }
}

void RecordingEffectPreview::synchronize() {
    if (m_sessionEnding)
        return;
    SNOW_SHOT_RECORDING_PERF_SCOPE("preview.synchronize");
    const bool enabled = m_eligible && m_area.isVisible() && !m_windowBlocked &&
                         !adqt::widgets::detail::blockingModalWindow(m_area.windowHandle()) &&
                         m_scene.capture.isValid() && m_scene.output.isValid();
    if (!enabled) {
        stopAndClear();
        return;
    }
    m_previewVisible = true;
    updateWebcamControl();
    updateReadout();
#ifdef Q_OS_MACOS
    // Native input uses desktop points; every preview layer uses physical display pixels.
    const double canvasScale = m_area.devicePixelRatioF();
#else
    const double canvasScale = 1.0;
#endif
    if (m_configurationDirty || m_playbackDirty) {
        clearPlaybackFrame();
        m_playbackDirty = false;
        if (m_scene.playbackOverlay != 0) {
            const RecordingKeyboardFont font;
            m_playbackFrame =
                takeRecordingEffectsFrame(snow_recording_effects_playback_preview_with_size(
                    static_cast<uint32_t>(m_scene.capture.width()),
                    static_cast<uint32_t>(m_scene.capture.height()), canvasScale,
                    m_scene.playbackOverlay, recordingRgba(m_scene.progressBarColor),
                    static_cast<uint32_t>(m_scene.progressBarSize), font.family.constData(),
                    font.cjkFamily.constData(), font.weight));
            if (m_playbackFrame) {
                m_area.canvas()->update(frameRegion(*m_playbackFrame));
            } else {
                if (reportError) {
                    reportError(QString::fromUtf8(snow_recording_effects_last_error()));
                }
            }
        }
    }
    if (!m_scene.motionEnabled()) {
        m_running = false;
        m_source->stop();
        clearFrame();
        m_readout->dismiss();
        m_configurationDirty = false;
        return;
    }
    if (m_failed || (m_running && !m_configurationDirty && !m_webcamLayoutDirty)) {
        updateReadout();
        return;
    }
    if (!m_running || m_configurationDirty) {
        ++m_generation;
        clearFrame();
    }
    const RecordingKeyboardLabels labels(m_scene.keyboard.visible || m_scene.recordMouseClicks ||
                                         m_scene.recordMouseScrolling);
    const RecordingKeyboardFont font;
    SnowRecordingEffectsConfig config{};
    config.version = SNOW_RECORDING_EFFECTS_CONFIG_VERSION;
    config.struct_size = sizeof(config);
    config.x = m_scene.capture.x();
    config.y = m_scene.capture.y();
    config.width = static_cast<uint32_t>(m_scene.capture.width());
    config.height = static_cast<uint32_t>(m_scene.capture.height());
    config.output_width = static_cast<uint32_t>(m_scene.output.width());
    config.output_height = static_cast<uint32_t>(m_scene.output.height());
    config.trail_rgba = recordingRgba(m_scene.trail);
    config.click_rgba = recordingRgba(m_scene.click);
    config.labels = labels.previewEntries.constData();
    config.label_count = static_cast<uint32_t>(labels.previewEntries.size());
    config.trail_duration_ms = static_cast<uint32_t>(m_scene.trailDurationMs);
    config.generation = m_generation;
    config.highlight_rgba = recordingRgba(m_scene.highlight);
    config.record_mouse_clicks = m_scene.recordMouseClicks;
    config.canvas_scale = canvasScale;
    config.highlight_radius = static_cast<uint32_t>(m_scene.highlightRadius);
    config.webcam_source = m_scene.webcam;
    config.webcam_size = static_cast<uint32_t>(m_webcamLayout.size);
    config.webcam_shape = m_webcamLayout.shape;
    config.webcam_offset_left = static_cast<uint32_t>(m_webcamLayout.offset.x());
    config.webcam_offset_bottom = static_cast<uint32_t>(m_webcamLayout.offset.y());
    config.record_mouse_scrolling = m_scene.recordMouseScrolling;
    config.webcam_orientation = m_webcamLayout.orientation;
    applyKeyboardOptions(config, m_scene.keyboard);
    font.applyTo(config);
    QString error;
    const bool success = m_running ? m_source->configure(config, error)
                                   : m_source->start(
                                         config,
                                         [this]() {
                                             if (!m_notificationPending.exchange(true)) {
                                                 QMetaObject::invokeMethod(
                                                     this,
                                                     [this]() {
                                                         m_notificationPending = false;
                                                         receiveFrame();
                                                     },
                                                     Qt::QueuedConnection);
                                             }
                                         },
                                         error);
    m_running = success;
    m_configurationDirty = false;
    m_webcamLayoutDirty = false;
    if (!success) {
        stopAndClear();
        m_failed = true;
        if (reportError) {
            reportError(error);
        }
    }
}

void RecordingEffectPreview::stopAndClear(bool present) {
    m_area.setWebcamOverlay({});
    m_configurationTimer.stop();
    ++m_generation;
    m_running = false;
    m_webcamLayoutDirty = false;
    m_source->stop();
    clearFrame();
    clearPlaybackFrame();
    m_previewVisible = false;
    updateReadout();
    if (present && m_area.isVisible()) {
        m_area.repaint();
        m_area.canvas()->repaint();
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName() == QStringLiteral("windows")) {
            static_cast<void>(DwmFlush());
        }
#endif
    }
}

void RecordingEffectPreview::receiveFrame() {
    if (m_sessionEnding || !m_running) {
        return;
    }
    auto frame = m_source->acquire();
    if (!frame || frame->generation != m_generation ||
        (m_frame && frame->revision == m_frame->revision)) {
        return;
    }
    if (!frame->error.isEmpty()) {
        const QString error = frame->error;
        stopAndClear();
        m_failed = true;
        if (reportError) {
            reportError(error);
        }
        return;
    }
    QRegion damage = frameRegion(*frame);
    if (m_frame) {
        damage += frameRegion(*m_frame);
    }
    m_frame = std::move(frame);
    SNOW_SHOT_RECORDING_PERF_MILESTONE("preview.first_frame_received");
    if (!damage.isEmpty()) {
        m_area.canvas()->update(damage);
    }
    updateReadout();
}

void RecordingEffectPreview::prepareForSessionEnd() {
    m_sessionEnding = true;
    m_configurationTimer.stop();
    reportError = {};
    qApp->removeEventFilter(this);
    disconnect(&snow_shot::presentation::styles::ThemeManager::instance(), nullptr, this, nullptr);
    // Native source teardown joins its observer. The retained UI session keeps it alive until
    // process termination instead of invoking stopAndClear() on the session-ending thread.
}

void RecordingEffectPreview::clearFrame() {
    if (m_frame) {
        const QRegion damage = frameRegion(*m_frame);
        m_frame.reset();
        if (!damage.isEmpty()) {
            m_area.canvas()->update(damage);
        }
    }
}

void RecordingEffectPreview::clearPlaybackFrame() {
    m_playbackDirty = true;
    if (m_playbackFrame) {
        const QRegion damage = frameRegion(*m_playbackFrame);
        m_playbackFrame.reset();
        m_area.canvas()->update(damage);
    }
}

QTransform RecordingEffectPreview::outputToCanvas(const QSize& output) const {
    return recordingEffectsOutputTransform(m_scene.capture, m_area.recordingRegion(),
                                           m_area.selectionRect(),
                                           m_area.canvasGeometry().topLeft(),
#ifdef Q_OS_MACOS
                                           1.0,
#else
                                           m_area.devicePixelRatioF(),
#endif
                                           output);
}

QRegion RecordingEffectPreview::frameRegion(const RecordingEffectsFrame& frame) const {
    if (frame.output.isEmpty()) {
        return {};
    }
    QRegion result;
    for (const auto& tile : frame.tiles) {
        const QTransform transform =
            outputToCanvas(tile.coordinateSize.isEmpty() ? frame.output : tile.coordinateSize);
        result += transform.mapRect(QRectF(tile.rect)).toAlignedRect().adjusted(-1, -1, 1, 1);
    }
    return result.intersected(m_area.canvas()->rect());
}

void RecordingEffectPreview::updateWebcamControl() {
    if (!m_previewVisible || !m_eligible || !m_scene.webcam || m_scene.capture.isEmpty()) {
        m_area.setWebcamOverlay({});
        return;
    }
#ifdef Q_OS_MACOS
    const qreal scale = m_area.devicePixelRatioF();
#else
    const qreal scale = 1;
#endif
    const QSize physical(qRound(m_scene.capture.width() * scale),
                         qRound(m_scene.capture.height() * scale));
    const auto placement = snow_webcam_placement(static_cast<uint32_t>(physical.width()),
                                                 static_cast<uint32_t>(physical.height()),
                                                 static_cast<uint32_t>(m_webcamLayout.size),
                                                 static_cast<uint32_t>(m_webcamLayout.offset.x()),
                                                 static_cast<uint32_t>(m_webcamLayout.offset.y()));
    const QRectF bounds =
        outputToCanvas(physical)
            .mapRect(QRectF(placement.x, placement.y, placement.size, placement.size))
            .translated(m_area.canvasGeometry().topLeft());
    m_area.setWebcamOverlay(
        bounds, physical, m_webcamLayout.size, m_webcamLayout.offset,
        QPoint(static_cast<int>(placement.x),
               physical.height() - static_cast<int>(placement.y + placement.size)),
        m_webcamLayout.shape == 1);
}

void RecordingEffectPreview::updateReadout() {
    const bool showPrompt = m_showStatusPrompts && (m_previewVisible || m_showStatusWithoutPreview);
    m_statusPrompt->present(m_area.selectionRect(), showPrompt);
    if (!m_running || !m_frame) {
        m_readout->dismiss();
        return;
    }
    m_readout->layoutIn(m_area.selectionRect());
    m_readout->showPersistent();
}

bool RecordingEffectPreview::eventFilter(QObject* watched, QEvent* event) {
    if (watched == &m_area) {
        switch (event->type()) {
        case QEvent::Hide:
            stopAndClear();
            break;
        case QEvent::WindowBlocked:
            m_windowBlocked = true;
            stopAndClear();
            break;
        case QEvent::WindowUnblocked:
            m_windowBlocked = false;
            m_configurationTimer.start();
            break;
        case QEvent::ApplicationFontChange:
            m_configurationDirty = true;
            m_configurationTimer.start();
            break;
        case QEvent::Show:
            m_failed = false;
            m_configurationTimer.start();
            break;
        case QEvent::Resize:
            updateWebcamControl();
            break;
        case QEvent::DevicePixelRatioChange:
        case QEvent::ScreenChangeInternal:
            m_configurationDirty = true;
            m_failed = false;
            m_configurationTimer.start();
            updateReadout();
            break;
        case QEvent::LanguageChange:
            m_configurationDirty = true;
            m_failed = false;
            m_configurationTimer.start();
            break;
        default:
            break;
        }
    }
    // This filter is installed on the application, so it sees every event in the
    // process. Only Show and Hide are handled below; test the cheap event type
    // before the cast rather than casting on every delivery.
    if (event->type() == QEvent::Show || event->type() == QEvent::Hide) {
        if (auto* dialog = qobject_cast<QDialog*>(watched);
            dialog != nullptr && dialog->isModal()) {
            if (event->type() == QEvent::Show) {
                stopAndClear();
            }
            m_configurationTimer.start();
        }
    }
    return QObject::eventFilter(watched, event);
}

void RecordingEffectPreview::renderBeforeCanvas(QPainter& painter,
                                                const SnowCanvasRenderContext& context) {
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(context.exposedRegion.boundingRect(), Qt::transparent);
    // The child canvas shares the layered window's backing store. Retain the area's
    // hit-test coverage while clearing old tiles, even when preview is stopped.
    const QColor inputColor = m_area.inputSurfaceColor();
    if (inputColor.alpha() != 0) {
        painter.fillRect(m_area.selectionRect().translated(-m_area.canvasGeometry().topLeft()),
                         inputColor);
    }
}

void RecordingEffectPreview::renderAfterCanvas(QPainter& painter, const SnowCanvasRenderContext&) {
    painter.setClipRect(m_area.selectionRect().translated(-m_area.canvasGeometry().topLeft()),
                        Qt::IntersectClip);
    const QTransform canvasTransform = painter.transform();
    QSize coordinateSize;
    for (const auto& frame : {m_frame, m_playbackFrame}) {
        if (!frame) {
            continue;
        }
        for (const auto& tile : frame->tiles) {
            const QSize next = tile.coordinateSize.isEmpty() ? frame->output : tile.coordinateSize;
            if (next != coordinateSize) {
                painter.setTransform(canvasTransform);
                painter.setTransform(outputToCanvas(next), true);
                coordinateSize = next;
            }
            painter.drawImage(tile.rect.topLeft(), tile.image);
        }
    }
}

bool RecordingEffectPreview::active() const {
    return m_running;
}
quint64 RecordingEffectPreview::generation() const {
    return m_generation;
}
bool RecordingEffectPreview::hasFrame() const {
    return m_frame && !m_frame->tiles.empty();
}
