#include "recognitioncompanioncontroller.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include <QScreen>
#include <QTimer>
#include <QWindow>
#include <QTextDocument>
#include <algorithm>
#include <utility>

#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
#include "snow_shot/presentation/screenshotlatexrenderer.h"
#include "theme/theme_manager.h"

class LatexPreviewPresenter final : public QObject {
    using Error = ScreenshotLatexRenderer::Error;
    struct Key {
        QString source;
        QSize size;
        qreal dpr = 0;
        QColor foreground;
        bool operator==(const Key& other) const {
            return source == other.source && size == other.size && qFuzzyCompare(dpr, other.dpr) &&
                   foreground == other.foreground;
        }
    };

  public:
    explicit LatexPreviewPresenter(ScreenshotRecognitionWindow& owner)
        : QObject(&owner), m_owner(owner), m_renderer(this) {
        m_timer.setSingleShot(true);
        m_timer.setInterval(150);
        connect(&m_timer, &QTimer::timeout, &owner,
                &ScreenshotRecognitionWindow::refreshOriginalImagePreview);
        connect(&m_renderer, &ScreenshotLatexRenderer::rendered, this,
                [this](quint64 token, const QImage& image, Error error) {
                    if (!m_token || token != m_token)
                        return;
                    m_token = 0;
                    if (!m_fallback)
                        m_error = error;
                    if (error == Error::None && (!m_streaming || !image.isNull())) {
                        m_image = image;
                        m_valid = m_pending;
                        if (!m_fallback)
                            m_attempted = {};
                    }
                    m_fallback = false;
                    m_owner.refreshOriginalImagePreview();
                });
    }

    void cancel() {
        m_timer.stop();
        if (m_token) {
            m_renderer.cancel();
            m_requested = {};
            m_attempted = {};
        }
        m_token = 0;
        m_fallback = false;
    }

    void finishStream() {
        cancel();
        m_requested = {};
        m_error = Error::None;
    }

    void schedule(bool streaming, bool empty) {
        if (streaming) {
            // Throttle a continuous stream but debounce edits to a finished document.
            if (!m_timer.isActive())
                m_timer.start();
            return;
        }
        cancel();
        if (empty) {
            m_image = {};
            m_valid = {};
            m_requested = {};
            m_error = Error::None;
            m_owner.refreshOriginalImagePreview();
        } else {
            m_timer.start();
        }
    }

    void prepare(ScreenshotOriginalImagePreviewState& state, const QString& source, bool streaming,
                 qreal outputDpr, qreal scale) {
        m_streaming = streaming;
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(&m_owner);
        const qreal unitsPerPoint =
            ScreenshotOriginalImagePreviewWindow::usesPhysicalGeometry() ? outputDpr : 1.0;
        const QSizeF logical = QSizeF(state.resultRect.size()) / unitsPerPoint;
        const qreal padding = std::min({12.0, logical.width() / 8, logical.height() / 8});
        const QSize bounds(std::max(1, qFloor(logical.width() - 2 * padding)),
                           std::max(1, qFloor(logical.height() - 2 * padding)));
        // Zoom changes raster density, never the layout width or line breaks.
        const Key key{source, bounds, std::min(8.0, outputDpr * scale), theme.colorText};
        const bool empty = source.trimmed().isEmpty();
        if (!empty && !m_timer.isActive() && (!streaming || !m_token) && key != m_requested) {
            m_requested = key;
            if (m_fallback)
                m_attempted = {};
            request(key, false);
        } else if (!m_token && !m_timer.isActive() && m_error != Error::None && !m_image.isNull() &&
                   !m_valid.source.isEmpty()) {
            // A retained valid formula can need a new raster while the draft stays invalid.
            const Key fallback{m_valid.source, bounds, key.dpr, key.foreground};
            if (fallback != m_valid && fallback != m_attempted) {
                m_attempted = fallback;
                request(fallback, true);
            }
        }
        state.image = m_image;
        auto& formula = state.content.emplace<FormulaPreviewContent>();
        formula.background = theme.colorBgContainer;
        formula.statusColor = theme.colorText;
        formula.dimmed = m_error != Error::None && !(streaming && m_error == Error::InvalidFormula);
        formula.status = status(empty);
        QSizeF extent = logical;
        if (!m_image.isNull()) {
            extent = m_image.deviceIndependentSize();
            if (extent.width() > bounds.width() || extent.height() > bounds.height())
                extent.scale(QSizeF(bounds), Qt::KeepAspectRatio);
        }
        QRectF target(QPointF(), extent * unitsPerPoint);
        target.moveCenter(QRectF(QPointF(), QSizeF(state.resultRect.size())).center());
        state.imageRectInViewport = target;
    }

  private:
    void request(const Key& key, bool fallback) {
        m_pending = key;
        m_fallback = fallback;
        m_token = m_renderer.request(key.source, key.size, key.dpr, key.foreground);
    }

    QString status(bool empty) const {
        if (m_streaming && m_error == Error::InvalidFormula)
            return m_image.isNull() ? ScreenshotRecognitionWindow::tr("Rendering formula...")
                                    : QString{};
        switch (m_error) {
        case Error::InvalidFormula:
            return ScreenshotRecognitionWindow::tr(
                "Unable to preview this formula. Check the LaTeX source");
        case Error::LimitExceeded:
            return ScreenshotRecognitionWindow::tr("Formula preview limit exceeded");
        case Error::InitializationFailed:
            return ScreenshotRecognitionWindow::tr("Formula renderer is unavailable");
        case Error::None:
            break;
        }
        if (m_token || (m_streaming && m_image.isNull()))
            return ScreenshotRecognitionWindow::tr("Rendering formula...");
        return empty ? ScreenshotRecognitionWindow::tr("No formula to preview") : QString{};
    }

    ScreenshotRecognitionWindow& m_owner;
    ScreenshotLatexRenderer m_renderer;
    QTimer m_timer;
    Key m_requested, m_pending, m_valid, m_attempted;
    QImage m_image;
    quint64 m_token = 0;
    Error m_error = Error::None;
    bool m_streaming = false;
    bool m_fallback = false;
};

void RecognitionCompanionController::cancelFormula() {
    if (m_formula)
        m_formula->cancel();
}

void RecognitionCompanionController::resetFormula(bool keepImage) {
    if (!keepImage)
        m_formula.reset();
    else if (m_formula)
        m_formula->finishStream();
}

void RecognitionCompanionController::scheduleFormula() {
    if (!m_formula)
        m_formula = std::make_unique<LatexPreviewPresenter>(m_owner);
    m_formula->schedule(m_owner.m_latexStreaming,
                        !m_owner.m_latexStreaming &&
                            m_owner.currentLatexSource().trimmed().isEmpty());
}
#endif

RecognitionCompanionController::RecognitionCompanionController(ScreenshotRecognitionWindow& owner)
    : m_owner(owner), m_host(&owner) {
    auto& storage = snow_shot::storage::ApplicationStorage::instance();
    if (storage.isInitialized()) {
        connect(&storage.configuration(), &snow_shot::storage::ConfigurationStore::valueChanged,
                this, [this](const QString& key) {
                    if (m_preview && key == QStringLiteral("pin_to_screen/image_scaling_effect"))
                        refresh();
                });
    }
}

RecognitionCompanionController::~RecognitionCompanionController() = default;

void RecognitionCompanionController::setEnabled(bool enabled, bool preferLeft) {
    if (m_enabled == enabled && m_preferLeft == preferLeft)
        return;
    m_enabled = enabled;
    m_preferLeft = preferLeft;
    refresh();
}

void RecognitionCompanionController::setSource(QImage image, const QRectF& canvasRect) {
    if (m_source.cacheKey() == image.cacheKey() && m_canvasRect == canvasRect)
        return;
    m_source = std::move(image);
    m_canvasRect = canvasRect;
    refresh();
}

void RecognitionCompanionController::setSuppressed(bool suppressed) {
    if (std::exchange(m_suppressed, suppressed) != suppressed)
        refresh();
}

void RecognitionCompanionController::setStaysOnTop(bool staysOnTop) {
    if (std::exchange(m_staysOnTop, staysOnTop) != staysOnTop)
        refresh();
}

void RecognitionCompanionController::setAboveSibling(std::function<QWidget*()> provider) {
    m_aboveSibling = std::move(provider);
    refresh();
}

void RecognitionCompanionController::setProvider(Provider provider, QWidget* host) {
    m_provider = std::move(provider);
    if (m_host && m_host != &m_owner)
        m_host->removeEventFilter(&m_owner);
    m_host = host ? host : &m_owner;
    m_host->installEventFilter(&m_owner);
    if (m_handle)
        m_handle->removeEventFilter(&m_owner);
    disconnect(m_screenChanged);
    m_handle = nullptr;
    refresh();
}

void RecognitionCompanionController::observeHost() {
    auto* handle = m_host->window()->windowHandle();
    if (m_handle == handle)
        return;
    disconnect(m_screenChanged);
    if (m_handle)
        m_handle->removeEventFilter(&m_owner);
    m_handle = handle;
    if (handle) {
        handle->installEventFilter(&m_owner);
        m_screenChanged = connect(handle, &QWindow::screenChanged, this, [this] { refresh(); });
    }
}

bool RecognitionCompanionController::watches(QObject* object) const {
    return object == m_host || object == m_handle;
}

bool RecognitionCompanionController::isPreview(QObject* object) const {
    return object == m_preview;
}

void RecognitionCompanionController::handleHostEvent(QEvent::Type type) {
    switch (type) {
    case QEvent::Hide:
    case QEvent::Close:
        dismiss();
        refresh();
        break;
    case QEvent::Show:
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::WindowStateChange:
    case QEvent::ScreenChangeInternal:
    case QEvent::DevicePixelRatioChange:
    case QEvent::WinIdChange:
    case QEvent::PlatformSurface:
        refresh();
        break;
    default:
        break;
    }
}

bool RecognitionCompanionController::reconcileVisibility() {
    if (!m_owner.companionPreviewEnabled() || !m_owner.isVisible() || !m_host ||
        !m_host->isVisible() || m_host->isMinimized()) {
        dismiss();
        return false;
    }
    if (!m_suppressed)
        return true;
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    // Suppressing a formula also cancels its asynchronous renderer.
    if (m_owner.m_latexPreviewEnabled) {
        dismiss();
        return false;
    }
#endif
    if (m_preview && !m_preview->isHidden())
        m_preview->suspend();
    return false;
}

void RecognitionCompanionController::refresh() {
    // Hide immediately, even when a presentation is already queued.
    if (!reconcileVisibility() || m_pending)
        return;
    m_pending = true;
    QTimer::singleShot(0, this, [this] {
        m_pending = false;
        if (reconcileVisibility())
            present();
    });
}

void RecognitionCompanionController::dismiss() {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    cancelFormula();
#endif
    if (!m_preview)
        return;
    auto* preview = m_preview.data();
    m_preview = nullptr;
    preview->removeEventFilter(&m_owner);
    preview->clear();
    preview->deleteLater();
}

void RecognitionCompanionController::present() {
    observeHost();
    std::optional<ScreenshotOriginalImagePreviewState> state;
    if (m_provider) {
        state = m_provider();
    } else {
        state.emplace();
        const snow_shot::storage::PinToScreenSettings settings;
        state->mouseWheelZoomMode = settings.mouseWheelZoomMode();
        state->image = m_source;
        if (!m_source.isNull() && !state->setSourceRegion(m_canvasRect, m_owner.m_canvasSelection,
                                                          settings.imageUpscalingMode()))
            state->image = {};
        state->resultRect = ScreenshotOriginalImagePreviewWindow::nativeClientRect(&m_owner);
        state->transientOwner = m_transientOwner ? m_transientOwner.data() : &m_owner;
    }
    if (!state || state->resultRect.isEmpty()) {
        dismiss();
        return;
    }
    state->staysOnTop = m_staysOnTop;
    state->preferLeft = m_preferLeft;
    if (m_aboveSibling)
        state->aboveSibling = m_aboveSibling();
    if (!m_preview) {
        m_preview = new ScreenshotOriginalImagePreviewWindow(&m_owner);
        auto* preview = m_preview.data();
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
        connect(preview, &ScreenshotOriginalImagePreviewWindow::outputChanged, this,
                [this, preview] {
                    if (m_preview == preview && m_owner.m_latexPreviewEnabled)
                        refresh();
                });
#endif
        connect(preview, &ScreenshotOriginalImagePreviewWindow::hidden, this, [this, preview] {
            if (m_preview == preview)
                dismiss();
        });
    }
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (m_owner.m_latexPreviewEnabled) {
        if (!m_formula)
            m_formula = std::make_unique<LatexPreviewPresenter>(m_owner);
        const auto output = m_preview->formulaOutput(*state);
        m_formula->prepare(*state, m_owner.currentLatexSource(), m_owner.m_latexStreaming,
                           output.dpr, output.scale);
    }
#endif
    m_preview->setAccessibleName(state->formula()
                                     ? ScreenshotRecognitionWindow::tr("LaTeX formula preview")
                                     : ScreenshotRecognitionWindow::tr("Original image preview"));
    if (!m_preview->present(*state))
        dismiss();
}
