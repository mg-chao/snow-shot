// SPDX-License-Identifier: GPL-3.0-or-later
#include "canvas_automatic_selection_test_support.h"
#include "angle_wheel_host_test_support.h"
#include "screenshot_clipboard_test_output.h"
#include "physical_key_test_support.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/presentation/components/icons/iconrenderutils.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/imageeditingdocument.h"
#include "snow_shot/presentation/imageeditingwindow.h"
#include "snow_shot/presentation/imageeditingcanvas.h"
#include "snow_shot/presentation/wheeladjustmentcursor.h"
#include "../src/presentation/imageediting/imageeditingexportcontroller.h"
#include "../src/presentation/tools/screenshottoolpalettebuttons.h"
#include "snow_shot/presentation/screenshotautofiltercontroller.h"
#include "snow_shot/presentation/screenshotcanvastoolstyles.h"
#include "snow_shot/presentation/screenshottoolpalette.h"
#include "snow_shot/presentation/screenshottoolpalettehost.h"
#include "snow_shot/presentation/screenshotfloatingtoolpalettewindow.h"
#include "snow_shot/presentation/screenshottoolbarlayoutmodel.h"
#ifdef Q_OS_WIN
#include "snow_shot/presentation/windowalwaysontop.h"
#include "snow_shot/platform/windows/windowalwaysontop.h"
#endif
#include "widgets/modal.h"
#include "widgets/slider.h"
#include "widgets/popover.h"
#include "widgets/message.h"
#include <QApplication>
#include <QLocale>
#include <QByteArrayView>
#include <QFontDatabase>
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/storage/windowmemorysettings.h"
#include "window_always_on_top_test_support.h"
#include "snow_shot/storage/imageeditingsettings.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include <QClipboard>
#include <QMimeData>
#include <QElapsedTimer>
#include <QThread>
#include <QTimer>
#include <QBackingStore>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include "snow_shot/presentation/screenshotprintservice.h"
#include "snow_shot/presentation/screenshotairdropservice.h"
#include "cloud_upload_test_support.h"
#include <QDir>
#include <QUuid>
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include <QTextEdit>
#include <QWheelEvent>
#include <QMouseEvent>
#include <QPromise>
#include <QTranslator>
#include <QScreen>
#include <QScopeGuard>
#include <qpa/qplatformscreen.h>
#include <qpa/qwindowsysteminterface.h>
#include <QWindow>
#include <QAbstractButton>
#include <QLabel>
#include <QPainter>
#include "widgets/button.h"
#include "widgets/divider.h"
#include <QLayout>
#include "widgets/color_picker.h"
#include "widgets/select.h"
#include "widgets/slider.h"
#include "toolbar_tooltip_test_support.h"
#include "icon_renderer.h"
#include "snow_shot/presentation/screenshotrecognitionsessioncontroller.h"
#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "recognition_attachment_test_access.h"
#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotexportartifact.h"
#include "snow_shot/presentation/screenshottextannotationgeometry.h"
#include "snow_shot/presentation/screenshotscrollingsnapshot.h"
#include "snow_stitch_images.h"
#include <QColorSpace>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLineEdit>
#include <stdexcept>
#include <algorithm>
#include <cmath>
#include <utility>
#if defined(Q_OS_WIN)
#include <qt_windows.h>
#endif

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
void awaitCondition(const std::function<bool()>& condition, const char* message) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < 15000) {
        QApplication::processEvents();
        QThread::msleep(1);
    }
    require(condition(), message);
}
} // namespace

namespace {
void sendWindowInteraction(snow_shot::presentation::ImageEditingWindow& window, bool active) {
#if defined(Q_OS_WIN)
    MSG message{};
    message.hwnd = reinterpret_cast<HWND>(window.canvas()->window()->winId());
    message.message = active ? WM_ENTERSIZEMOVE : WM_EXITSIZEMOVE;
    qintptr result = 0;
    QWindowSystemInterface::handleNativeEvent(window.canvas()->window()->windowHandle(),
                                              QByteArrayLiteral("windows_generic_MSG"), &message,
                                              &result);
#else
    if (active)
        window.modal()->windowInteractionStarted();
    else
        window.modal()->windowInteractionFinished();
#endif
}
QJsonObject annotationData(const SnowCanvasRuntime& runtime) {
    auto data = QJsonDocument::fromJson(runtime.serializeDocumentSession())
                    .object()
                    .value(QStringLiteral("document"))
                    .toObject();
    data.remove(QStringLiteral("revision"));
    return data;
}
class EditorCatalog final {
  public:
    explicit EditorCatalog(const QString& locale) {
        if (!m_translator.load(QStringLiteral(":/i18n/snow_shot_%1.qm").arg(locale)) ||
            !QApplication::installTranslator(&m_translator))
            throw std::runtime_error(
                QStringLiteral("Could not install the %1 catalog").arg(locale).toStdString());
    }
    ~EditorCatalog() {
        QApplication::removeTranslator(&m_translator);
    }
    QString text(const char* source,
                 const QMetaObject& context =
                     snow_shot::presentation::ImageEditingWindow::staticMetaObject) const {
        return text(source, context.className());
    }
    QString text(const char* source, const char* context) const {
        const auto translated = m_translator.translate(context, source);
        if (translated.isEmpty() || translated == QString::fromUtf8(source))
            throw std::runtime_error(QStringLiteral("Missing %1 translation for %2 in %3")
                                         .arg(m_translator.language(), QString::fromUtf8(source),
                                              QString::fromLatin1(context))
                                         .toStdString());
        return translated;
    }

  private:
    QTranslator m_translator;
};
adqt::widgets::AdMessageHandle* editorMessage(snow_shot::presentation::ImageEditingWindow& window,
                                              const QString& key) {
    auto* messages = adqt::widgets::AdMessageService::instance(window.canvas()->window());
    require(messages != nullptr, "editor has a window-scoped message service");
    for (auto* handle : messages->findChildren<adqt::widgets::AdMessageHandle*>())
        if (handle->isOpen() && handle->key() == key)
            return handle;
    return nullptr;
}
adqt::widgets::AdMessageHandle* statusMessage(snow_shot::presentation::ImageEditingWindow& window) {
    return editorMessage(window, QStringLiteral("imageEditingStatus"));
}
void verifyStatusTranslation(
    snow_shot::presentation::ImageEditingWindow& window, const char* source,
    const char* context =
        snow_shot::presentation::ImageEditingWindow::staticMetaObject.className()) {
    QPointer handle = statusMessage(window);
    require(handle && handle->content() == QString::fromUtf8(source),
            "the editor starts with the expected English status");
    {
        EditorCatalog catalog(QStringLiteral("ru"));
        QApplication::processEvents();
        require(handle && handle == statusMessage(window) &&
                    handle->content() == catalog.text(source, context),
                "language changes update the active editor status in place");
    }
    QApplication::processEvents();
    require(handle && handle == statusMessage(window) &&
                handle->content() == QString::fromUtf8(source),
            "removing the translator restores the original status");
}
class PreviewLayoutObserver final : public QObject {
  public:
    int hidden = 0;
    int resized = 0;
    int moved = 0;
    int enabledChanges = 0;
    bool eventFilter(QObject*, QEvent* event) override {
        hidden += event->type() == QEvent::Hide;
        resized += event->type() == QEvent::Resize;
        moved += event->type() == QEvent::Move;
        enabledChanges += event->type() == QEvent::EnabledChange;
        return false;
    }
    bool steady() const {
        return !hidden && !resized && !moved && !enabledChanges;
    }
};
void verifyLoadingFeedback(snow_shot::presentation::ImageEditingSource original) {
    using namespace snow_shot::presentation;
    using adqt::widgets::AdMessage;
    ImageEditingWindow window;
    window.present(original);
    QApplication::processEvents();
    auto* surface = window.canvas()->parentWidget();
    auto* editor = surface->window();
    auto* toolbar = window.palette()->window();
    const auto frame = editor->geometry();
    const auto preview = surface->geometry();
    const auto toolbarGeometry = toolbar->geometry();
    PreviewLayoutObserver observer;
    surface->installEventFilter(&observer);
    bool complete = false, success = false;
    QObject::connect(&window, &ImageEditingWindow::loaded, &window, [&](bool value) {
        complete = true;
        success = value;
    });
    auto layered = original;
    layered.layeredImage = ScreenshotImageSource::fromImage(original.image, original.canvasRect);
    layered.pixelSize = original.image.size();
    layered.image = {};
    window.present(layered);
    require(surface->isVisible() && !surface->isEnabled() && !window.modal()->contentLoading() &&
                !window.canvas()->isEnabled() && !toolbar->isEnabled(),
            "loading retains the preview and blocks edits without replacing modal content");
    QPointer<adqt::widgets::AdMessageHandle> loading = statusMessage(window);
    require(loading && loading->type() == AdMessage::Type::Loading &&
                loading->content() == QStringLiteral("Loading image…") &&
                loading->noticeWidget()->window() == editor,
            "image loading shows a window-scoped loading message");
    {
        EditorCatalog catalog(QStringLiteral("zh_CN"));
        // Deliver only the language event while the asynchronous load is still pending.
        QEvent languageChange(QEvent::LanguageChange);
        QApplication::sendEvent(surface, &languageChange);
        require(loading && loading->content() == catalog.text("Loading image…"),
                "loading message retranslates without changing layout");
    }
    awaitCondition([&] { return complete; }, "layered image finishes loading");
    QApplication::processEvents();
    require(success && !statusMessage(window) && window.canvas()->isEnabled() &&
                toolbar->isEnabled(),
            "successful loading dismisses its message and restores editing");
    require(observer.hidden == 0 && observer.resized == 0 && editor->geometry() == frame &&
                surface->geometry() == preview && toolbar->geometry() == toolbarGeometry,
            "image loading keeps window, preview, and toolbar geometry stable");
    for (const bool history : {false, true}) {
        complete = false;
        if (history)
            window.presentHistory({});
        else
            window.presentPinnedRecord(QStringLiteral("missing-loading-feedback-fixture"));
        require(statusMessage(window) && statusMessage(window)->type() == AdMessage::Type::Loading,
                "history and pinned image loading share message feedback");
        awaitCondition([&] { return complete; }, "missing image completes loading");
        require(!success && statusMessage(window) &&
                    statusMessage(window)->type() == AdMessage::Type::Error &&
                    window.canvas()->isEnabled() && toolbar->isEnabled(),
                "loading errors replace the spinner and restore editing");
        verifyStatusTranslation(window, "The image could not be loaded");
        statusMessage(window)->close();
        {
            EditorCatalog catalog(QStringLiteral("zh_TW"));
            QApplication::processEvents();
            require(!statusMessage(window), "a language change cannot reopen a dismissed error");
        }
        window.present(original);
        require(!statusMessage(window), "successful retry clears previous loading errors");
    }
    auto flattened = original;
    flattened.flattened = true;
    window.present(flattened);
    require(!statusMessage(window) && window.canvas()->isEnabled() && toolbar->isEnabled(),
            "composited images open normally without an annotation notice");
    QEvent flattenedLanguageChange(QEvent::LanguageChange);
    QApplication::sendEvent(surface, &flattenedLanguageChange);
    require(!statusMessage(window), "language changes do not introduce an annotation notice");
    auto flattenedLayered = layered;
    flattenedLayered.flattened = true;
    complete = false;
    window.present(flattenedLayered);
    awaitCondition([&] { return complete; }, "composited layered image finishes loading");
    require(success && !statusMessage(window) && window.canvas()->isEnabled() &&
                toolbar->isEnabled(),
            "asynchronous composited loading dismisses its spinner without an annotation notice");
    // A detailed upstream error can coincide with an English source string.
    const auto detail = QStringLiteral("The image could not be loaded");
    ImageEditingSource failure;
    failure.error = ImageEditingError(detail);
    window.present(completeImageEditingComposite(std::move(failure), {}));
    {
        EditorCatalog catalog(QStringLiteral("ru"));
        QApplication::processEvents();
        require(statusMessage(window) && statusMessage(window)->content() == detail,
                "upstream diagnostics are not classified by their wording");
    }
    QApplication::processEvents();
    window.present(layered);
    window.present(original);
    QApplication::processEvents();
    require(!statusMessage(window) && window.document()->image() == original.image,
            "superseded image loading cannot overwrite the new image or its message");
    window.shutdown();
    require(!statusMessage(window), "closing the editor clears its message");

    ImageEditingWindow fresh;
    complete = false;
    QObject::connect(&fresh, &ImageEditingWindow::loaded, &fresh, [&](bool value) {
        complete = true;
        success = value;
    });
    fresh.present(layered);
    auto* freshSurface = fresh.canvas()->parentWidget();
    const auto initialGeometry = freshSurface->geometry();
    PreviewLayoutObserver initialObserver;
    freshSurface->installEventFilter(&initialObserver);
    awaitCondition([&] { return complete; }, "initial layered image finishes loading");
    QApplication::processEvents();
    require(
        success && freshSurface->geometry() == initialGeometry && initialObserver.hidden == 0 &&
            initialObserver.resized == 0 &&
            qFuzzyCompare(fresh.canvas()->zoom(),
                          std::min((fresh.canvas()->width() - 48) / original.canvasRect.width(),
                                   (fresh.canvas()->height() - 48) / original.canvasRect.height())),
        "initial loading fits the image once in the final preview geometry");
    fresh.shutdown();
}
void verifySourceLoading(const snow_shot::presentation::ImageEditingSource& original) {
    using namespace snow_shot::presentation;
    using adqt::widgets::AdMessage;
    ImageEditingWindow window;
    int loads = 0;
    bool success = false;
    QObject::connect(&window, &ImageEditingWindow::loaded, &window, [&](bool value) {
        ++loads;
        success = value;
    });
    std::function<void(QImage)> deliver;
    const auto deferred = [&] {
        return ScreenshotExportSource::fromImageLoader(
            [&](QObject*, std::function<void(QImage)> callback) {
                deliver = std::move(callback);
                return true;
            });
    };
    window.presentSource(deferred());
    require(statusMessage(window) && statusMessage(window)->type() == AdMessage::Type::Loading,
            "capture source displays the editor loading message");
    awaitCondition([&] { return bool(deliver); }, "capture source requests its pixels");
    std::exchange(deliver, {})(original.image);
    awaitCondition([&] { return loads == 1; }, "capture source finishes loading");
    require(success && window.document()->image() == original.image &&
                window.document()->bounds() == QRectF(QPointF(), QSizeF(original.image.size())) &&
                !window.dirty() && !statusMessage(window),
            "capture source opens exact pixels with physical bounds and a clean working copy");

    window.presentSource({});
    awaitCondition([&] { return loads == 2; }, "invalid capture source completes");
    require(!success && statusMessage(window) &&
                statusMessage(window)->type() == AdMessage::Type::Error,
            "invalid capture sources display the existing load error");
    window.presentSource(deferred());
    awaitCondition([&] { return bool(deliver); }, "failed capture source requests its pixels");
    std::exchange(deliver, {})({});
    awaitCondition([&] { return loads == 3; }, "failed capture source completes");
    require(!success && statusMessage(window) &&
                statusMessage(window)->type() == AdMessage::Type::Error,
            "capture materialization failures replace the loading message");

    window.presentSource(deferred());
    awaitCondition([&] { return bool(deliver); }, "superseded capture source starts loading");
    window.present(original);
    require(loads == 4 && success, "replacement content loads immediately");
    std::exchange(deliver, {})(QImage(4, 4, QImage::Format_RGB32));
    QApplication::processEvents();
    require(loads == 4 && window.document()->image() == original.image && !statusMessage(window),
            "superseded capture completion cannot replace newer editor content");

    window.presentSource(deferred());
    awaitCondition([&] { return bool(deliver); }, "closing capture source starts loading");
    window.shutdown();
    std::exchange(deliver, {})(original.image);
    QApplication::processEvents();
    require(loads == 4 && !window.modal()->isOpen() && !statusMessage(window),
            "closing cancels capture loading without reopening the editor");

    ImageEditingWindowCoordinator coordinator({});
    coordinator.presentSource(ScreenshotExportSource::fromImage(original.image));
    coordinator.presentSource(ScreenshotExportSource::fromImage(original.image));
    const auto editors = coordinator.windows();
    require(editors.size() == 2 && editors[0] != editors[1],
            "each capture source opens an independent editor");
    awaitCondition(
        [&] {
            return editors[0]->document()->image() == original.image &&
                   editors[1]->document()->image() == original.image;
        },
        "both independent capture editors load");
    coordinator.shutdown();
}
void verifyScrollingSourceImport() {
    using namespace snow_shot::presentation;
    for (const bool horizontal : {false, true}) {
        QImage original(horizontal ? QSize(450, 400) : QSize(400, 450), QImage::Format_RGBA8888);
        original.setColorSpace(QColorSpace::SRgb);
        quint32 random = 1234567;
        for (int y = 0; y < original.height(); ++y)
            for (int x = 0; x < original.width(); ++x) {
                random ^= random << 13;
                random ^= random >> 17;
                random ^= random << 5;
                original.setPixelColor(x, y, QColor::fromRgb(random | 0xff000000U));
            }
        SnowStitchConfig config{};
        require(snow_stitch_config_default(&config) != 0, "configure scrolling editor fixture");
        config.axis = horizontal ? SNOW_STITCH_AXIS_HORIZONTAL : SNOW_STITCH_AXIS_VERTICAL;
        std::unique_ptr<SnowStitchSession, decltype(&snow_stitch_session_destroy)> session(
            snow_stitch_session_create(&config), snow_stitch_session_destroy);
        require(bool(session), "create scrolling editor fixture");
        SnowStitchFrameOutcome outcome{};
        for (const QPoint origin : {QPoint(), horizontal ? QPoint(50, 0) : QPoint(0, 50)}) {
            auto* frame = new QImage(original.copy(QRect(origin, QSize(400, 400))));
            require(snow_stitch_session_push_external_rgba_with_viewport(
                        session.get(), 400, 400, frame->constBits(),
                        static_cast<size_t>(frame->sizeInBytes()),
                        [](void* context) { delete static_cast<QImage*>(context); }, frame,
                        &outcome, nullptr) != 0,
                    "stitch overlapping editor fixture frames");
        }
        require(QSize(int(outcome.output_width), int(outcome.output_height)) == original.size(),
                "editor fixture stitches both frames along the selected axis");
        const QImage expected =
            original.copy(horizontal ? QRect(12, 0, 426, 400) : QRect(0, 12, 400, 426));
        auto snapshot = ScreenshotScrollingSnapshot::adoptNative(
            snow_stitch_session_snapshot_axis(session.get(), 12, 438), expected.size());
        require(snapshot.isValid(), "create trimmed scrolling editor snapshot");
        session.reset();
        ImageEditingWindow editor;
        bool loaded = false;
        QObject::connect(&editor, &ImageEditingWindow::loaded, &editor, [&](bool success) {
            require(success, "trimmed scrolling source loads into the editor");
            loaded = true;
        });
        editor.presentSource(ScreenshotExportSource::fromScrollingSnapshot(std::move(snapshot)));
        awaitCondition([&] { return loaded; }, "detached scrolling editor import completes");
        require(editor.document()->image() == expected &&
                    editor.document()->bounds() == QRectF(QPointF(), QSizeF(expected.size())),
                "editor imports exact stitched pixels and trim after scrolling session teardown");
        require(editor.document()->crop(ImageEditingDocument::CropAxis::Rows, 4, 8),
                "scrolling screenshot can be edited before copying");
        const auto edited = editor.document()->image();
        adqt::widgets::AdButton* copy = nullptr;
        for (auto* button : editor.palette()->findChildren<adqt::widgets::AdButton*>()) {
            if (button->property("screenshotToolbarItemId").toString() == QStringLiteral("copy") &&
                !button->isHidden()) {
                copy = button;
                break;
            }
        }
        require(copy && copy->isEnabled(),
                "copy button stays enabled after asynchronous scrolling import and editing");
        bool copied = false;
        QObject::connect(&editor, &ImageEditingWindow::exportFinished, &editor, [&](bool success) {
            require(success, "edited scrolling screenshot copies successfully");
            copied = true;
        });
        copy->click();
        awaitCondition([&] { return copied; }, "clicking copy exports the edited scrolling image");
        require(readScreenshotClipboardOutput().image.convertToFormat(QImage::Format_RGBA8888) ==
                        edited.convertToFormat(QImage::Format_RGBA8888) &&
                    !editor.dirty() && editor.modal()->isOpen(),
                "copy publishes the full edited image and keeps the editor open");
        editor.shutdown();
    }
}
void mouse(QWidget* widget, QEvent::Type type, QPointF position, Qt::MouseButton button,
           Qt::MouseButtons buttons) {
    QMouseEvent event(type, position, widget->mapToGlobal(position.toPoint()), button, buttons,
                      Qt::NoModifier);
    QApplication::sendEvent(widget, &event);
}
void sendStandardShortcut(QWidget* widget, QKeySequence::StandardKey command) {
    const auto combination = QKeySequence::keyBindings(command).first()[0];
    for (const auto type : {QEvent::ShortcutOverride, QEvent::KeyPress, QEvent::KeyRelease}) {
        PhysicalKeyEvent event(type, combination.key(), combination.keyboardModifiers());
        QApplication::sendEvent(widget, &event);
    }
}
void verifyLinearPreviewScaling() {
    using namespace snow_shot::presentation;
    ImageEditingDocument document;
    ImageEditingCanvas canvas(document);
    canvas.resize(320, 320);
    ImageEditingSource original;
    original.image = QImage(64, 64, QImage::Format_ARGB32);
    for (int y = 0; y < original.image.height(); ++y)
        for (int x = 0; x < original.image.width(); ++x)
            original.image.setPixelColor(x, y, x % 2 == 0 ? Qt::black : Qt::white);
    original.canvasRect = QRectF(-20, 15, 32, 32);
    require(document.load(original), "load linear preview scaling fixture");
    canvas.show();
    QApplication::processEvents();
    for (const double scale : {1.0, 0.75, 4.0}) {
        const auto center = document.bounds().center();
        canvas.setViewportCamera(center.x(), center.y(), 2 * scale / canvas.devicePixelRatioF());
        const auto pixels = canvas.grab().toImage();
        const auto imageRect =
            QTransform::fromScale(pixels.devicePixelRatio(), pixels.devicePixelRatio())
                .mapRect(canvas.canvasToViewTransform().mapRect(document.bounds()))
                .toAlignedRect();
        int blendedPixels = 0;
        for (int x = 1; x < imageRect.width() - 1; ++x) {
            const auto color = pixels.pixelColor(imageRect.left() + x, imageRect.center().y());
            if (scale == 1.0)
                require(color == original.image.pixelColor(x, original.image.height() / 2),
                        "actual-size preview preserves exact source pixels");
            blendedPixels += color.red() > 16 && color.red() < 239 &&
                             color.red() == color.green() && color.red() == color.blue() &&
                             color.alpha() == 255;
        }
        if (scale != 1.0)
            require(blendedPixels > 0, "zoomed preview linearly blends neighboring source pixels");
    }
    require(document.image() == original.image && !document.dirty(),
            "preview interpolation preserves the document pixels and saved state");
}
void verifyCropMeasurementColor() {
    using namespace snow_shot::presentation;
    ImageEditingDocument document;
    ImageEditingCanvas canvas(document);
    canvas.resize(320, 240);
    ImageEditingSource original;
    original.image = QImage(320, 240, QImage::Format_ARGB32);
    original.image.fill(Qt::black);
    original.canvasRect = QRectF(0, 0, 320, 240);
    require(document.load(original), "load crop measurement color fixture");
    canvas.show();
    QApplication::processEvents();
    for (const auto textColor : {Qt::black, Qt::white}) {
        auto palette = canvas.palette();
        palette.setColor(QPalette::Text, textColor);
        canvas.setPalette(palette);
        for (const auto mode :
             {ImageEditingCanvas::Mode::CropRows, ImageEditingCanvas::Mode::CropColumns}) {
            canvas.setMode(mode);
            const auto transform = canvas.canvasToViewTransform();
            mouse(&canvas, QEvent::MouseButtonPress, transform.map(QPointF(80, 60)), Qt::LeftButton,
                  Qt::LeftButton);
            mouse(&canvas, QEvent::MouseMove, transform.map(QPointF(240, 180)), Qt::NoButton,
                  Qt::LeftButton);
            const auto unit =
                canvas.grab(QRect(canvas.width() / 2, canvas.height() / 2 - 16, 60, 32)).toImage();
            int whitePixels = 0;
            for (int y = 0; y < unit.height(); ++y)
                for (int x = 0; x < unit.width(); ++x) {
                    const auto pixel = unit.pixelColor(x, y);
                    whitePixels += pixel.red() > 240 && pixel.green() > 240 && pixel.blue() > 240;
                }
            require(whitePixels > 10,
                    "crop unit text stays white in both directions regardless of text palette");
        }
    }
}
class DeferredOcr final : public ScreenshotOcrRecognitionPort {
  public:
    struct Pending {
        ScreenshotOcrRequest request;
        QPointer<QObject> receiver;
        Completion completion;
    };
    QVector<Pending> pending;
    int cancelled = 0;
    bool assetsReady = true;
    ScreenshotOcrAssetStatus assets{ScreenshotOcrAssetPhase::ReadyCached};
    RequestToken recognize(ScreenshotOcrRequest request, QObject* receiver,
                           Completion completion) override {
        pending.append({std::move(request), receiver, std::move(completion)});
        return quint64(pending.size());
    }
    void cancel(RequestToken) override {
        ++cancelled;
    }
    bool reprioritize(RequestToken, ScreenshotOcrRequestPriority) override {
        return true;
    }
    bool modelFilesReady() const override {
        return assetsReady;
    }
    ScreenshotOcrAssetStatus assetStatus() const override {
        return assets;
    }
    void complete(int index, std::shared_ptr<ScreenshotOcrPresentation> result, QString error = {},
                  QImage filtered = {}, QRectF filteredBounds = {}) {
        auto callback = pending[index].completion;
        if (pending[index].receiver)
            callback(ScreenshotOcrRecognitionResult{std::move(result), std::move(error),
                                                    std::move(filtered), filteredBounds});
    }
};
snow_shot::presentation::ImageEditingSource source() {
    snow_shot::presentation::ImageEditingSource value;
    value.image = QImage(12, 10, QImage::Format_ARGB32);
    for (int y = 0; y < value.image.height(); ++y)
        for (int x = 0; x < value.image.width(); ++x)
            value.image.setPixel(x, y, qRgba(x * 10, y * 11, x + y, 20 + x + y));
    value.canvasRect = QRectF(-20, 15, 6, 5);
    return value;
}
constexpr auto kOpenWithFailure = "The image could not be opened in another app";

void verifyOpenInAnotherApp() {
    using namespace snow_shot::presentation;
    using Axis = ImageEditingDocument::CropAxis;
    using Result = snow_shot::platform::OpenWithResult;
    QPromise<Result> firstLaunch;
    firstLaunch.start();
    bool accepted = false;
    int requests = 0;
    QString path;
    ImageEditingServices services;
    services.openWith = [&](const QString& file) {
        ++requests;
        path = file;
        if (requests == 1)
            return firstLaunch.future();
        return QtFuture::makeReadyValueFuture(accepted ? Result::Accepted : Result::Dismissed);
    };
    ImageEditingWindow editor(services);
    int completions = 0;
    QObject::connect(&editor, &ImageEditingWindow::exportFinished, [&](bool success) {
        require(success == accepted, "only accepted chooser launches count as an export");
        ++completions;
    });
    auto original = source();
    original.image.fill(QColor(20, 40, 80, 128));
    editor.present(original);
    auto& document = *editor.document();
    require(document.crop(Axis::Rows, 2, 6) && editor.dirty(), "start with unsaved edits");
    const auto exported = document.image();
    auto* open = editor.palette()->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenshotOpenInAnotherAppButton"));
    require(open, "the editor toolbar has Open in another app");
    open->click();
    awaitCondition([&] { return requests == 1; }, "dispatch the first native request");
    require(editor.dirty() && completions == 0, "dispatch alone cannot mark edits exported");
    firstLaunch.addResult(Result::Failed);
    firstLaunch.finish();
    awaitCondition([&] { return completions == 1; }, "reject the first chooser launch");
    require(editor.dirty() && editor.modal()->isOpen() && !QFileInfo::exists(path),
            "a rejected request keeps edits unsaved and removes the file");
    verifyStatusTranslation(editor, kOpenWithFailure, "ScreenshotOpenWith");
    open->click();
    awaitCondition([&] { return completions == 2; }, "dismiss the second chooser");
    require(requests == 2 && editor.dirty() && editor.modal()->isOpen() && !statusMessage(editor) &&
                !QFileInfo::exists(path),
            "dismissal leaves edits unsaved and discards the staged PNG without an error");
    accepted = true;
    const snow_shot::storage::ScreenshotShortcutSettings shortcuts;
    const QString id = QStringLiteral("open_in_another_app");
    require(shortcuts.setShortcuts(id, {QStringLiteral("F9")}),
            "assign the screenshot shortcut while the editor is open");
    auto* canvas = editor.canvas();
    canvas->window()->activateWindow();
    canvas->setFocus();
    QApplication::processEvents();
    require(open->toolTip().contains(QStringLiteral("F9")),
            "the editor displays the updated screenshot shortcut");
    for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
        PhysicalKeyEvent event(type, Qt::Key_F9, Qt::NoModifier);
        QApplication::sendEvent(canvas, &event);
    }
    require(document.crop(Axis::Columns, 3, 8), "change the image while the export is pending");
    awaitCondition([&] { return completions == 3; }, "accept the edited PNG");
    require(requests == 3 && editor.modal()->isOpen() && editor.dirty() && document.undo() &&
                !editor.dirty(),
            "only the version accepted by the other app counts as exported");
    require(shortcuts.setShortcuts(id, {}), "clear the editor shortcut");
    QApplication::processEvents();
    PhysicalKeyEvent cleared(QEvent::ShortcutOverride, Qt::Key_F9, Qt::NoModifier);
    QApplication::sendEvent(canvas, &cleared);
    require(!cleared.isAccepted() && !open->toolTip().contains(QStringLiteral("F9")),
            "clearing the shortcut releases the key and removes its hint");
    editor.requestClose();
    QImage saved(path);
    saved.setColorSpace(exported.colorSpace());
    require(!editor.dirty() && path.endsWith(QStringLiteral(".png")) &&
                saved.convertToFormat(exported.format()) == exported,
            "a later read gets the original edited PNG after the editor closes");
}

void verifyOpenInAnotherAppPreparationError() {
    using namespace snow_shot::presentation;
    // An upstream diagnostic can have the same wording as the native failure.
    const auto detail = QString::fromUtf8(kOpenWithFailure);
    auto input = ScreenshotExportSource::fromRowSourceLoader(
        [detail](QObject*, auto ready) {
            ready({}, detail);
            return true;
        },
        1024);
    QWidget owner;
    bool launched = false;
    ImageEditingExportController exporter(nullptr, &owner, {}, nullptr, [&](const QString&) {
        launched = true;
        return QtFuture::makeReadyValueFuture(snow_shot::platform::OpenWithResult::Failed);
    });
    bool completed = false;
    exporter.start(ImageEditingExportController::Operation::OpenInAnotherApp, std::move(input),
                   &owner, nullptr, [&](bool success, const ImageEditingError& error) {
                       require(!success && error == ImageEditingError(detail),
                               "PNG preparation preserves the original diagnostic verbatim");
                       completed = true;
                   });
    awaitCondition([&] { return completed; }, "report the PNG preparation failure");
    require(!launched && !exporter.busy(), "failed preparation finishes without a chooser");
}

void verifyOpenInAnotherAppShutdown() {
    using namespace snow_shot::presentation;
    using Result = snow_shot::platform::OpenWithResult;
    QPromise<Result> chooser;
    chooser.start();
    bool launched = false;
    bool completed = false;
    ImageEditingServices services;
    QString path;
    services.openWith = [&](const QString& file) {
        path = file;
        launched = true;
        return chooser.future();
    };
    ImageEditingWindow editor(services);
    QObject::connect(&editor, &ImageEditingWindow::exportFinished, &editor,
                     [&](bool) { completed = true; });
    editor.present(source());
    editor.palette()->openInAnotherAppRequested();
    awaitCondition([&] { return launched; }, "dispatch the chooser before shutting down");
    editor.shutdown();
    chooser.addResult(Result::Accepted);
    chooser.finish();
    QApplication::processEvents();
    require(!completed && !QImage(path).isNull(),
            "a late acceptance retains the file without notifying the closed editor");
}

void verifyRecognitionOverlayViewport() {
    using namespace snow_shot::presentation;
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto fillKey = QStringLiteral("text_recognition/fill_style");
    const auto oldFill = configuration.value(fillKey);
    const auto restoreFill = qScopeGuard([&] { configuration.setValue(fillKey, oldFill); });
    require(configuration.setValue(fillKey, QStringLiteral("blur")), "select filtered OCR");
    const snow_shot::storage::TextRecognitionSettings settings;
    const bool highlight = settings.showTextHighlighting();
    const bool recognitionImages = settings.saveRecognitionResultAsImage();
    const auto restoreRecognition = qScopeGuard([&] {
        settings.setShowTextHighlighting(highlight);
        settings.setSaveRecognitionResultAsImage(recognitionImages);
    });
    require(settings.setShowTextHighlighting(false) &&
                settings.setSaveRecognitionResultAsImage(true),
            "configure recognition image export for the pixel fixture");

    const snow_shot::storage::ScreenshotSettings output;
    const snow_shot::storage::CloudUploadConfigurationSettings cloud;
    const auto previousCloud = cloud.settings();
    const auto previousDirectory = output.imageSaveDirectory();
    const auto previousFormat = output.imageFormat();
    const auto previousName = output.autoSaveFilenameFormat();
    const auto restoreOutput = qScopeGuard([&] {
        output.setImageSaveDirectory(previousDirectory);
        output.setImageFormat(previousFormat);
        output.setAutoSaveFilenameFormat(previousName);
        cloud.setSettings(previousCloud);
    });
    QTemporaryDir directory;
    cloud_upload_tests::S3Server server;
    const auto profile = cloud_upload_tests::configuration(server.url());
    require(directory.isValid() && output.setImageSaveDirectory(directory.path()) &&
                output.setImageFormat(QStringLiteral("png")) &&
                cloud.setSettings({{profile}, profile.id}),
            "configure isolated recognition image destinations");

    DeferredOcr provider;
    QImage printed;
    ScreenshotPrintService printing([&](QWidget*, QImage image, auto completion) {
        printed = std::move(image);
        completion({ScreenshotPrintService::Status::Submitted, {}});
    });
    ImageEditingServices services;
    services.providers = [&] { return ScreenshotPinnedRecognitionProviders{&provider}; };
    services.printing = &printing;
#ifdef Q_OS_MACOS
    QImage shared;
    QWidget* shareOwner = nullptr;
    ScreenshotAirDropService sharing([&](QWidget* owner, QString path, auto completion) {
        shareOwner = owner;
        shared = QImage(path);
        completion({ScreenshotAirDropService::Status::Shared, {}});
    });
    services.airDrop = &sharing;
#endif
    ImageEditingWindow window(services);
    ImageEditingSource input;
    input.image = QImage(160, 100, QImage::Format_ARGB32_Premultiplied);
    input.image.fill(Qt::blue);
    input.canvasRect = QRectF(-20.5, 15.5, 80, 50);
    window.present(input);
    require(window.document()->crop(ImageEditingDocument::CropAxis::Rows, 68, 80),
            "overlay fixture crops the recognition target");
    require(!window.document()
                 ->runtime()
                 .applyAnnotationTransaction(QByteArrayLiteral(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[23,40,10,10]}]})"))
                 .isEmpty(),
            "overlay fixture keeps a drawing on the standard composite");
    int completed = 0;
    QObject::connect(&window, &ImageEditingWindow::exportFinished, &window, [&](bool success) {
        require(success, "recognition image export succeeds");
        ++completed;
    });
    const auto invoke = [&](auto action) {
        const int expected = completed + 1;
        action();
        awaitCondition([&] { return completed == expected; }, "image output completes once");
    };
    const auto save = [&](const QString& name) {
        require(output.setAutoSaveFilenameFormat(name), "choose a unique test output filename");
        invoke([&] { window.palette()->quickSaveRequested(); });
        return QImage(directory.filePath(name + QStringLiteral(".png")));
    };
    window.palette()->ocrRequested();
    const auto bounds = window.document()->bounds();
    require(provider.pending.size() == 1 && provider.pending[0].request.canvasRect == bounds &&
                provider.pending[0].request.image == window.document()->image() &&
                provider.pending[0].request.rendersBackground(),
            "fresh OCR and its filtered background use the cropped image");
    const auto pending = save(QStringLiteral("pending"));
    require(ScreenshotPrintService::opaqueImage(pending) ==
                    ScreenshotPrintService::opaqueImage(window.document()->image()) &&
                window.dirty(),
            "pending OCR exports the base image and leaves annotations unsaved");
    const QRectF lineBounds(bounds.topLeft() + QPointF(18, 10), QSizeF(40, 8));
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = bounds.toAlignedRect();
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Recognized text");
    line.quad = {lineBounds.topLeft(), lineBounds.topRight(), lineBounds.bottomRight(),
                 lineBounds.bottomLeft()};
    presentation->lines.append(line);
    presentation->prepareForRendering();
    QImage filtered(128, 44, QImage::Format_ARGB32_Premultiplied);
    filtered.fill(Qt::green);
    const QRectF filteredBounds(bounds.topLeft() + QPointF(8, 5), QSizeF(64, 22));
    provider.complete(0, presentation, {}, filtered, filteredBounds);

    auto* canvas = window.canvas();
    auto* view = canvas->findChild<ScreenshotRecognitionWindow*>();
    require(view && canvas->isVisible() && view->boxSelectionEnabled() &&
                !canvas->canvasContentVisible(),
            "the shared selectable OCR layer covers the base image while drawings are hidden");
    const auto aligned = [&] {
        return view->geometry() == canvas->rect() &&
               ScreenshotRecognitionWindowTestAccess::canvasSelection(*view) ==
                   canvas->canvasToViewTransform().inverted().mapRect(QRectF(canvas->rect()));
    };
    const auto sampledColor = [&] {
        const QImage pixels = canvas->grab().toImage();
        const QPointF pixel =
            canvas->canvasToViewTransform().map(filteredBounds.topLeft() + QPointF(3, 3));
        return pixels.pixelColor((pixel * pixels.devicePixelRatio()).toPoint());
    };
    require(aligned(), "the first OCR result is aligned to the cropped image viewport");
    require(sampledColor() == QColor(Qt::green),
            "the shared background painter places the worker crop at its canvas coordinates");
    window.palette()->showOriginalImageRequested(true);
    auto* rotate =
        canvas->findChild<adqt::widgets::AdButton*>(QStringLiteral("imageEditingRotateClockwise"));
    require(rotate && !rotate->isEnabled(), "recognition previews cannot mutate image orientation");
    require(!view->boxSelectionEnabled() && sampledColor() == QColor(Qt::blue),
            "the original-image action hides the text and filtered background");
    window.palette()->showOriginalImageRequested(false);
    require(view->boxSelectionEnabled() && sampledColor() == QColor(Qt::green),
            "restoring results reuses the filtered crop");

    canvas->actualSize();
    require(aligned(), "Actual Size keeps the overlay aligned");
    const auto zoom = canvas->zoom();
    const QPointF center = canvas->rect().center();
    QWheelEvent wheel(center, canvas->mapToGlobal(center), {}, QPoint(0, 120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(view, &wheel);
    require(canvas->zoom() > zoom && aligned(), "wheel zoom keeps the overlay aligned");
    const auto beforePan = canvas->center();
    const auto mouse = [&](QEvent::Type type, const QPointF& point, Qt::MouseButton button,
                           Qt::MouseButtons buttons) {
        QMouseEvent event(type, point, view->mapToGlobal(point), button, buttons, Qt::NoModifier);
        QApplication::sendEvent(view, &event);
    };
    mouse(QEvent::MouseButtonPress, center, Qt::MiddleButton, Qt::MiddleButton);
    mouse(QEvent::MouseMove, center + QPointF(24, 8), Qt::NoButton, Qt::MiddleButton);
    mouse(QEvent::MouseButtonRelease, center + QPointF(24, 8), Qt::MiddleButton, Qt::NoButton);
    require(canvas->center() != beforePan && aligned(), "middle drag keeps the overlay aligned");
    canvas->resize(canvas->size() - QSize(32, 24));
    require(aligned(), "resize keeps the overlay aligned");
    canvas->fit();
    require(aligned(), "Fit keeps the overlay aligned");
    const QImage saved = save(QStringLiteral("recognized"));
    invoke([&] { window.palette()->printRequested(); });
    invoke([&] { window.palette()->cloudUploadRequested(); });
    require(printed.size() == window.document()->image().size() &&
                printed == ScreenshotPrintService::opaqueImage(saved) &&
                printed == ScreenshotPrintService::opaqueImage(QImage::fromData(server.body)),
            "save, print and upload receive the same recognition pixels at document resolution");
#ifdef Q_OS_MACOS
    require(window.palette()->findChild<QWidget*>(QStringLiteral("screenshotAirDropButton")),
            "Image Editing exposes AirDrop on macOS");
    invoke([&] { window.palette()->airDropRequested(); });
    require(shareOwner == window.canvas()->window() &&
                ScreenshotPrintService::opaqueImage(shared) == printed,
            "editor AirDrop shares the same raster from the editor window");
#endif
    const auto printedColor = [&](const QPointF& point) {
        const auto position = point - bounds.topLeft();
        return printed.pixelColor(qRound(position.x() * printed.width() / bounds.width()),
                                  qRound(position.y() * printed.height() / bounds.height()));
    };
    require(printedColor(bounds.topLeft() + QPointF(3, 3)) == QColor(Qt::blue) &&
                printedColor(filteredBounds.topLeft() + QPointF(3, 3)) == QColor(Qt::green),
            "printing composites both the original and filtered pixels beneath OCR");
    require(settings.setSaveRecognitionResultAsImage(false), "disable recognition image output");
    const auto standard = save(QStringLiteral("standard"));
    require(!standard.isNull() && ScreenshotPrintService::opaqueImage(standard) != printed,
            "disabling recognition output restores the annotated image");
    require(settings.setSaveRecognitionResultAsImage(true), "restore recognition output");
    window.palette()->showOriginalImageRequested(true);
    require(save(QStringLiteral("original")) == standard,
            "Show Original Image exports the standard composite");
    window.palette()->showOriginalImageRequested(false);
    const auto transform = canvas->canvasToViewTransform();
    const QPointF selectionStart = transform.map(lineBounds.center());
    const QPointF selectionEnd =
        transform.map(QPointF(lineBounds.right() + 4, lineBounds.center().y()));
    mouse(QEvent::MouseButtonPress, selectionStart, Qt::LeftButton, Qt::LeftButton);
    mouse(QEvent::MouseMove, selectionEnd, Qt::NoButton, Qt::LeftButton);
    mouse(QEvent::MouseButtonRelease, selectionEnd, Qt::LeftButton, Qt::NoButton);
    const QString selectedText = presentation->selectedText();
    require(!selectedText.isEmpty(), "left drag selects the mapped image text");
    window.palette()->copyRequested();
    require(QApplication::clipboard()->text() == selectedText, "selected OCR text can be copied");
    window.palette()->textEditRequested();
    require(window.recognition()->editing() && !view->showsOcrLayer(),
            "Edit opens the OCR text draft");
    require(save(QStringLiteral("editor")) == standard,
            "saving with the OCR editor open uses the standard composite");
    window.palette()->textEditRequested();
    require(!window.recognition()->editing() && view->boxSelectionEnabled() && aligned(),
            "Edit toggles back to the aligned OCR layer");
    window.palette()->moveRequested();
    require(canvas->canvasContentVisible() && view->isHidden(),
            "leaving recognition restores drawing layers");
    window.shutdown();
}
void verifyRotatedRecognition() {
    using namespace snow_shot::presentation;
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto fillKey = QStringLiteral("text_recognition/fill_style");
    const auto oldFill = configuration.value(fillKey);
    const auto restoreFill = qScopeGuard([&] { configuration.setValue(fillKey, oldFill); });
    require(configuration.setValue(fillKey, QStringLiteral("blur")), "select filtered OCR");
    DeferredOcr provider;
    ImageEditingWindow window(
        {[&] { return ScreenshotPinnedRecognitionProviders{&provider, nullptr, nullptr}; }});
    auto input = source();
    input.image = QImage(700, 500, QImage::Format_ARGB32_Premultiplied);
    input.image.fill(Qt::blue);
    const QRect marker(488, 158, 24, 24);
    {
        QPainter painter(&input.image);
        painter.fillRect(marker, Qt::red);
    }
    input.canvasRect = QRectF(-8.5, 12.25, 1400, 750);
    window.present(input);
    auto& document = *window.document();
    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.angleRequest(-35))) ==
                SnowCanvasImageEditResult::Applied,
            "rotate before recognition");
    auto* canvas = window.canvas();
    const auto markerPixel = QRectF(marker).center();
    const auto sourceView =
        canvas->canvasToViewTransform().map(document.pixelsToCanvas().map(markerPixel));
    const auto outputPixel = document.projection().pixelsToOutput.map(markerPixel);
    require(QLineF(canvas->outputPixelAt(sourceView), outputPixel).length() < .01,
            "the color picker maps editable pixels to the exported raster");
    window.palette()->ocrRequested();
    awaitCondition([&] { return !provider.pending.isEmpty(); }, "send tilted recognition target");
    const auto& request = provider.pending.first().request;
    require(request.image.size() == document.projection().size &&
                request.image.pixelColor(0, 0).alpha() == 0 &&
                request.image.pixelColor(outputPixel.toPoint()) == QColor(Qt::red) &&
                request.canvasRect == window.canvas()->outputBounds(),
            "recognition receives rotated base pixels and corresponding output bounds");
    const auto outputPoint = document.pixelsToCanvas().map(outputPixel);
    const QRectF patchBounds(outputPoint - QPointF(30, 24), QSizeF(60, 48));
    QImage patch(30, 32, QImage::Format_ARGB32_Premultiplied);
    patch.fill(Qt::green);
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = request.canvasRect.toAlignedRect();
    const QRectF lineBounds(outputPoint + QPointF(-22, -17), QSizeF(44, 10));
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Marker");
    line.quad = {lineBounds.topLeft(), lineBounds.topRight(), lineBounds.bottomRight(),
                 lineBounds.bottomLeft()};
    presentation->lines.append(line);
    presentation->prepareForRendering();
    provider.complete(0, presentation, {}, patch, patchBounds);
    auto* view = canvas->findChild<ScreenshotRecognitionWindow*>();
    require(view && view->isVisible(), "show the tilted recognition layer");
    const auto markerPosition = [&] {
        // Use the selectable OCR layer's actual mapping, independently of how the canvas paints.
        const auto selection = ScreenshotRecognitionWindowTestAccess::canvasSelection(*view);
        const auto offset = outputPoint - selection.topLeft();
        return QPointF(offset.x() * view->width() / selection.width(),
                       offset.y() * view->height() / selection.height());
    };
    const auto sampleMarker = [&] {
        const auto point = markerPosition();
        const auto pixels = canvas->grab().toImage();
        return pixels.pixelColor((point * pixels.devicePixelRatio()).toPoint());
    };
    require(sampleMarker() == QColor(Qt::green), "the filtered patch aligns with the OCR layer");
    const auto anchor = markerPosition();
    const auto zoom = canvas->zoom();
    QWheelEvent wheel(anchor, canvas->mapToGlobal(anchor), {}, QPoint(0, 120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(view, &wheel);
    require(canvas->zoom() > zoom && QLineF(anchor, markerPosition()).length() < .01 &&
                sampleMarker() == QColor(Qt::green),
            "zoom keeps the tilted recognition patch under the cursor");
    const QPointF delta(24, 8);
    mouse(view, QEvent::MouseButtonPress, anchor, Qt::MiddleButton, Qt::MiddleButton);
    mouse(view, QEvent::MouseMove, anchor + delta, Qt::NoButton, Qt::MiddleButton);
    mouse(view, QEvent::MouseButtonRelease, anchor + delta, Qt::MiddleButton, Qt::NoButton);
    require(QLineF(anchor + delta, markerPosition()).length() < .01 &&
                sampleMarker() == QColor(Qt::green),
            "pan moves the tilted recognition patch and selection together");
    window.palette()->showOriginalImageRequested(true);
    require(sampleMarker() == QColor(Qt::red),
            "the source marker stays under the OCR patch with unequal pixel scales");
    canvas->fit();
    window.palette()->moveRequested();
    require(QLineF(sourceView,
                   canvas->canvasToViewTransform().map(document.pixelsToCanvas().map(markerPixel)))
                    .length() < .01,
            "leaving recognition restores the editable canvas projection");
    window.shutdown();
}

void verifyRecognitionFeedback(snow_shot::presentation::ImageEditingSource original) {
    using namespace snow_shot::presentation;
    using adqt::widgets::AdMessage;
    const QString recognitionKey = QStringLiteral("imageEditingRecognition");
    const QString downloadKey = QStringLiteral("imageEditingModelDownload");
    const QString statusKey = QStringLiteral("imageEditingRecognitionStatus");
    DeferredOcr provider;
    ImageEditingWindow window(
        {[&] { return ScreenshotPinnedRecognitionProviders{&provider, nullptr, nullptr}; }});
    original.flattened = true;
    window.present(original);
    require(!statusMessage(window),
            "recognition fixture opens a composited image without a notice");
    ImageEditingSource failedSource;
    failedSource.error = ImageEditingError(QStringLiteral("Image source fixture failed"));
    window.present(failedSource);
    QPointer<adqt::widgets::AdMessageHandle> imageError = statusMessage(window);
    require(imageError && imageError->type() == AdMessage::Type::Error &&
                imageError->content() == QStringLiteral("Image source fixture failed"),
            "recognition fixture retains an unrelated image load error");
    window.palette()->ocrRequested();
    QPointer<adqt::widgets::AdMessageHandle> progress = editorMessage(window, recognitionKey);
    require(progress && progress->type() == AdMessage::Type::Loading &&
                progress->content() == QStringLiteral("Recognizing text") &&
                progress->noticeWidget()->window() == window.canvas()->window(),
            "text recognition uses a window-scoped loading message");
    require(imageError && imageError->isOpen(),
            "recognition progress does not replace image feedback");
    provider.complete(0, {}, QStringLiteral("Recognition fixture failed"));
    auto* failure = editorMessage(window, statusKey);
    require(!editorMessage(window, recognitionKey) && failure &&
                failure->type() == AdMessage::Type::Error &&
                failure->content() == QStringLiteral("Recognition fixture failed"),
            "recognition failure dismisses progress while keeping the error visible");
    require(imageError && imageError->isOpen(),
            "recognition cleanup does not dismiss unrelated image feedback");
    window.palette()->ocrRequested();
    require(editorMessage(window, recognitionKey), "failed recognition can retry with loading");
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = original.canvasRect.toRect();
    presentation->prepareForRendering();
    provider.complete(1, presentation);
    require(!editorMessage(window, recognitionKey) && window.recognition()->hasTextResult() &&
                !window.recognition()->editing(),
            "successful recognition dismisses progress and shows the image overlay");
    window.shutdown();
    require(!editorMessage(window, recognitionKey) && !editorMessage(window, statusKey),
            "closing the editor dismisses recognition feedback");

    DeferredOcr downloadProvider;
    downloadProvider.assetsReady = false;
    downloadProvider.assets = {ScreenshotOcrAssetPhase::Verifying};
    ImageEditingWindow downloading({[&] {
        return ScreenshotPinnedRecognitionProviders{&downloadProvider, nullptr, nullptr};
    }});
    downloading.present(original);
    auto* messages = adqt::widgets::AdMessageService::instance(downloading.canvas()->window());
    messages->setDefaultDurationMs(1);
    downloading.palette()->ocrRequested();
    require(editorMessage(downloading, recognitionKey) && !editorMessage(downloading, downloadKey),
            "component verification uses recognition loading without a download prompt");
    downloadProvider.assets = {ScreenshotOcrAssetPhase::Downloading, QStringLiteral("models"),
                               qint64(25), qint64(100)};
    awaitCondition([&] { return editorMessage(downloading, downloadKey) != nullptr; },
                   "a real component download displays progress");
    QPointer<adqt::widgets::AdMessageHandle> download = editorMessage(downloading, downloadKey);
    require(download->type() == AdMessage::Type::Loading &&
                download->content() ==
                    QStringLiteral("Preparing text recognition components (25%)") &&
                editorMessage(downloading, recognitionKey),
            "download and recognition loading remain independently addressable without timing out");
    downloadProvider.assets.receivedBytes = 75;
    awaitCondition(
        [&] {
            return download && download->content() ==
                                   QStringLiteral("Preparing text recognition components (75%)");
        },
        "component progress updates the existing loading message");
    require(download == editorMessage(downloading, downloadKey),
            "component progress keeps the same message handle");
    downloadProvider.assetsReady = true;
    downloadProvider.assets = {ScreenshotOcrAssetPhase::ReadyCached};
    awaitCondition([&] { return !editorMessage(downloading, downloadKey); },
                   "download readiness dismisses only component progress");
    require(editorMessage(downloading, recognitionKey),
            "recognition loading remains after component download completes");
    downloading.palette()->moveRequested();
    require(!editorMessage(downloading, recognitionKey) && !editorMessage(downloading, downloadKey),
            "leaving recognition dismisses its loading messages");
    downloadProvider.complete(0, {}, QStringLiteral("Cancelled fixture failed"));
    require(!editorMessage(downloading, statusKey),
            "a cancelled recognition completion cannot show a stale error");
    downloadProvider.assetsReady = false;
    downloadProvider.assets = {ScreenshotOcrAssetPhase::Downloading};
    downloading.palette()->ocrRequested();
    require(editorMessage(downloading, downloadKey), "download can restart after cancellation");
    downloading.shutdown();
    require(!editorMessage(downloading, recognitionKey) && !editorMessage(downloading, downloadKey),
            "closing during a download dismisses all recognition loading");

    auto oversized = original;
    oversized.flattened = false;
    oversized.image = QImage(3840, 2161, QImage::Format_ARGB32_Premultiplied);
    oversized.image.fill(Qt::transparent);
    oversized.canvasRect = QRectF(QPointF(), QSizeF(oversized.image.size()));
    ImageEditingWindow limited(
        {[&] { return ScreenshotPinnedRecognitionProviders{&provider, nullptr, nullptr}; }});
    limited.present(oversized);
    limited.palette()->ocrRequested();
    auto* warning = editorMessage(limited, statusKey);
    require(
        warning && warning->type() == AdMessage::Type::Warning &&
            warning->content() ==
                QStringLiteral("Text recognition is unavailable for screenshots larger than 4K") &&
            !editorMessage(limited, recognitionKey) && provider.pending.size() == 2,
        "recognition limits use the screenshot window's warning severity without starting OCR");
    limited.shutdown();
}
void verifyCanvasToolbar(snow_shot::presentation::ImageEditingSource original) {
    using namespace snow_shot::presentation;
    using adqt::widgets::AdButton;
    ImageEditingWindow window;
    window.present(original);
    QApplication::processEvents();
    auto* canvas = window.canvas();
    auto* editor = canvas->window();
    auto* toolbar = canvas->findChild<QWidget*>(QStringLiteral("imageEditingCanvasToolbar"));
    auto* fit = canvas->findChild<AdButton*>(QStringLiteral("imageEditingFit"));
    auto* actual = canvas->findChild<AdButton*>(QStringLiteral("imageEditingActualSize"));
    auto* hint = canvas->findChild<CanvasStatusReadout*>(QStringLiteral("imageEditingZoom"));
    require(hint && hint->isHidden() && !hint->dismissalTimer()->isActive(),
            "opening an image must fit it without flashing a scale readout");
    require(toolbar && toolbar->parentWidget() == canvas && !toolbar->isWindow() &&
                toolbar->isVisible() && fit && actual && fit->parentWidget() == toolbar &&
                actual->parentWidget() == toolbar,
            "zoom actions float together over the image canvas");
    auto* clockwise = toolbar->findChild<AdButton*>(QStringLiteral("imageEditingRotateClockwise"));
    auto* counter =
        toolbar->findChild<AdButton*>(QStringLiteral("imageEditingRotateCounterclockwise"));
    auto* horizontal = toolbar->findChild<AdButton*>(QStringLiteral("imageEditingFlipHorizontal"));
    auto* vertical = toolbar->findChild<AdButton*>(QStringLiteral("imageEditingFlipVertical"));
    auto* reset = toolbar->findChild<AdButton*>(QStringLiteral("imageEditingResetTransform"));
    auto* angle = dynamic_cast<IconNumericValuePreviewButton*>(
        toolbar->findChild<AdButton*>(QStringLiteral("imageEditingAngle")));
    auto* rasterize = toolbar->findChild<AdButton*>(QStringLiteral("imageEditingRasterize"));
    auto* divider = toolbar->findChild<adqt::widgets::AdDivider*>();
    require(
        clockwise && counter && horizontal && vertical && reset && divider &&
            divider->orientation() == adqt::widgets::AdDivider::Orientation::Vertical && angle &&
            rasterize && angle->valueText() == QStringLiteral("0°") &&
            angle->accessibleName() == QStringLiteral("Rotation angle") &&
            rasterize->toolTip() == QStringLiteral("Rasterize") &&
            toolbar->layout()->count() == 11 && toolbar->layout()->indexOf(clockwise) == 0 &&
            toolbar->layout()->indexOf(counter) == 1 && toolbar->layout()->indexOf(angle) == 2 &&
            toolbar->layout()->indexOf(horizontal) == 3 &&
            toolbar->layout()->indexOf(vertical) == 4 && toolbar->layout()->indexOf(reset) == 5 &&
            toolbar->layout()->indexOf(divider) == 6 &&
            toolbar->layout()->indexOf(rasterize) == 7 && toolbar->layout()->indexOf(fit) == 9 &&
            toolbar->layout()->indexOf(actual) == 10 && !reset->isEnabled(),
        "the angle follows counterclockwise, with Rasterize between separators after Reset");
    const int angleContent = angle->contentWidth(angle->valueText());
    require(angle->text().isEmpty() && angle->height() == fit->height() &&
                angle->accentRole() == AdButton::AccentRole::Neutral &&
                angle->focusPolicy() == Qt::StrongFocus && angle->iconSize() == QSize(16, 16) &&
                angleContent < angle->width() &&
                angle->accessibleDescription() == angle->valueText(),
            "the watermark-style angle button reserves space for its icon and accessible value");
    const auto withIcon = angle->grab().toImage();
    angle->setIconRef({});
    const auto withoutIcon = angle->grab().toImage();
    const int left = (angle->width() - angleContent) / 2;
    const QRect margin(0, 0, qFloor((left - 1) * withIcon.devicePixelRatio()), withIcon.height());
    require(withoutIcon != withIcon && withIcon.copy(margin) == withoutIcon.copy(margin),
            "the icon stays beside a short value, centered together within the fixed button");
    angle->setIconRef(icons::custom::outlined::Angle());
    require(angle->grab().toImage() == withIcon, "the angle icon matches the watermark editor");
    require(fit->text().isEmpty() && fit->iconRef().isValid() && fit->size() == QSize(32, 32) &&
                fit->toolTip() == QStringLiteral("Fit image to window") &&
                actual->text().isEmpty() && actual->iconRef().isValid() &&
                actual->size() == fit->size() &&
                actual->toolTip() == QStringLiteral("View at actual size (100%)"),
            "zoom actions use the same button size as other preview toolbars");
    for (auto* action : {clockwise, counter, horizontal, vertical, reset, rasterize, fit, actual})
        require(action->size() == fit->size() && action->iconRef().isValid() &&
                    action->text().isEmpty() && !action->toolTip().isEmpty() &&
                    action->buttonStyle() == AdButton::ButtonStyle::Text &&
                    action->sizeClass() == AdButton::SizeClass::Medium &&
                    action->iconSize() == QSize(18, 18) &&
                    action->focusPolicy() == Qt::StrongFocus &&
                    action->accessibleName() == action->toolTip(),
                "canvas zoom actions retain keyboard focus and accessible labels");
    require(!window.palette()->window()->findChild<AdButton*>(QStringLiteral("imageEditingFit")) &&
                !window.palette()->window()->findChild<AdButton*>(
                    QStringLiteral("imageEditingActualSize")),
            "zoom actions are separate from the drawing toolbar");
    const auto checkpoint = window.document()->checkpoint();
    editor->setMinimumSize(0, 0);
    const auto requireAnchored = [&] {
        require(canvas->rect().contains(toolbar->geometry()) &&
                    std::abs(QRectF(toolbar->geometry()).center().x() -
                             QRectF(canvas->rect()).center().x()) <= .5 &&
                    canvas->height() - toolbar->geometry().bottom() - 1 == 16,
                "zoom toolbar stays centered with the segmentation toolbar bottom inset");
    };
    for (const QSize size : {QSize(1100, 720), QSize(900, 600), QSize(540, 300)}) {
        editor->resize(size);
        QApplication::processEvents();
        requireAnchored();
        const auto geometry = toolbar->geometry();
        fit->click();
        const auto fittedZoom = canvas->zoom();
        const auto fittedCenter = canvas->center();
        actual->click();
        require(qFuzzyCompare(canvas->zoom(), original.image.width() / original.canvasRect.width() /
                                                  canvas->devicePixelRatioF()),
                "100 percent uses the source pixel scale");
        const QPointF anchor(100, 100);
        QWheelEvent zoom(anchor, canvas->mapToGlobal(anchor.toPoint()), {}, QPoint(0, 120),
                         Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(canvas, &zoom);
        require(hint->isVisible() && hint->text() == QStringLiteral("Scale: 115%") &&
                    hint->x() == 8 && canvas->height() - hint->geometry().bottom() - 1 == 8 &&
                    hint->dismissalTimer()->isActive() &&
                    hint->dismissalTimer()->interval() == 1000,
                "wheel zoom displays a transient scale relative to actual size at every DPI");
        const int timerId = hint->dismissalTimer()->timerId();
        mouse(canvas, QEvent::MouseButtonPress, anchor, Qt::MiddleButton, Qt::MiddleButton);
        mouse(canvas, QEvent::MouseMove, anchor + QPointF(20, 10), Qt::NoButton, Qt::MiddleButton);
        mouse(canvas, QEvent::MouseButtonRelease, anchor + QPointF(20, 10), Qt::MiddleButton,
              Qt::NoButton);
        require(toolbar->geometry() == geometry,
                "image zooming and panning preserve the floating toolbar geometry");
        require(hint->dismissalTimer()->timerId() == timerId,
                "panning must not restart the zoom readout timer");
        fit->click();
        require(qFuzzyCompare(canvas->zoom(), fittedZoom) && canvas->center() == fittedCenter &&
                    window.document()->checkpoint() == checkpoint && !window.dirty(),
                "floating fit action restores the camera without changing image content");
        hint->dismissalTimer()->stop();
        require(
            QMetaObject::invokeMethod(hint->dismissalTimer(), "timeout", Qt::DirectConnection) &&
                hint->isHidden(),
            "the editing scale readout must disappear after the shared timeout");
        mouse(toolbar, QEvent::MouseButtonPress, {1, 1}, Qt::MiddleButton, Qt::MiddleButton);
        mouse(toolbar, QEvent::MouseMove, {6, 1}, Qt::NoButton, Qt::MiddleButton);
        mouse(toolbar, QEvent::MouseButtonRelease, {6, 1}, Qt::MiddleButton, Qt::NoButton);
        require(canvas->center() == fittedCenter,
                "floating toolbar background gestures cannot pan the image");
    }
    const struct {
        AdButton* button;
        const char* source;
    } toolbarLabels[] = {
        {clockwise, "Rotate clockwise to the next multiple of 90°"},
        {counter, "Rotate counterclockwise to the next multiple of 90°"},
        {horizontal, "Flip horizontally"},
        {vertical, "Flip vertically"},
        {reset, "Reset transform"},
        {rasterize, "Rasterize"},
        {fit, "Fit image to window"},
        {actual, "View at actual size (100%)"},
    };
    const auto checkLabel = [](const AdButton* button, const QString& expected,
                               const QString& locale) {
        if (button->toolTip() != expected || button->accessibleName() != expected ||
            !button->text().isEmpty() || button->size() != QSize(32, 32))
            throw std::runtime_error(
                QStringLiteral("Incorrect %1 label or geometry for %2 (expected %3, tooltip %4, "
                               "accessible name %5)")
                    .arg(locale, button->objectName(), expected, button->toolTip(),
                         button->accessibleName())
                    .toStdString());
    };
    for (const auto& locale :
         {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"), QStringLiteral("ru")}) {
        {
            EditorCatalog catalog(locale);
            QApplication::processEvents();
            for (const auto& label : toolbarLabels)
                checkLabel(label.button, catalog.text(label.source), locale);
            require(angle->accessibleName() == catalog.text("Rotation angle"),
                    "the angle control follows live language changes");
            requireAnchored();
        }
        QApplication::processEvents();
        for (const auto& label : toolbarLabels)
            checkLabel(label.button, QString::fromUtf8(label.source), QStringLiteral("en_US"));
        requireAnchored();
    }
    editor->resize(900, 600);
    QApplication::processEvents();
    if (!qEnvironmentVariableIsEmpty("SNOW_IMAGE_EDITING_ZOOM_SCREENSHOT"))
        require(editor->grab().save(qEnvironmentVariable("SNOW_IMAGE_EDITING_ZOOM_SCREENSHOT")),
                "save floating zoom toolbar visual inspection artifact");
    auto& document = *window.document();
    const auto invoke = [&](AdButton* button) {
        const auto state = document.baseState();
        require(button->isEnabled(), "transform action available");
        button->click();
        awaitCondition([&] { return document.baseState() != state; },
                       "toolbar transform publishes the new image");
        requireAnchored();
    };
    fit->click();
    invoke(clockwise);
    require(document.image().size() == original.image.size().transposed() &&
                document.image().pixel(0, 0) ==
                    original.image.pixel(0, original.image.height() - 1) &&
                reset->isEnabled() && canvas->center() == document.bounds().center() &&
                qFuzzyCompare(canvas->zoom(),
                              std::min((canvas->width() - 48) / document.bounds().width(),
                                       (canvas->height() - 48) / document.bounds().height())),
            "clockwise rotation refits the new bounds");
    invoke(counter);
    require(!reset->isEnabled() && document.image() == original.image,
            "the opposite rotation restores the original orientation");
    actual->click();
    const auto zoom = canvas->zoom();
    const QPointF anchor(142, 181);
    mouse(canvas, QEvent::MouseButtonPress, anchor, Qt::MiddleButton, Qt::MiddleButton);
    mouse(canvas, QEvent::MouseMove, anchor + QPointF(2, 1), Qt::NoButton, Qt::MiddleButton);
    mouse(canvas, QEvent::MouseButtonRelease, anchor + QPointF(2, 1), Qt::MiddleButton,
          Qt::NoButton);
    const auto center = canvas->center();
    invoke(horizontal);
    require(qFuzzyCompare(canvas->zoom(), zoom) &&
                canvas->center() ==
                    QPointF(2 * document.bounds().center().x() - center.x(), center.y()) &&
                document.image().pixel(0, 0) == original.image.pixel(original.image.width() - 1, 0),
            "manual view follows the same detail across a horizontal flip");
    invoke(vertical);
    const auto flipped = document.image();
    require(flipped.pixel(0, 0) ==
                original.image.pixel(original.image.width() - 1, original.image.height() - 1),
            "vertical flip inverts the displayed rows");
    invoke(reset);
    const auto resetState = document.baseState();
    require(!reset->isEnabled() && document.image() == original.image && canvas->undo(),
            "reset is undoable from the canvas");
    awaitCondition([&] { return document.baseState() != resetState; }, "undo reset");
    require(reset->isEnabled() && document.image() == flipped && canvas->redo(),
            "redo reset from the canvas");
    require(!clockwise->isEnabled() && !reset->isEnabled(),
            "transform actions wait for raster redo");
    awaitCondition([&] { return document.baseState() == resetState; }, "redo reset");
    require(clockwise->isEnabled() && !reset->isEnabled() && document.image() == original.image,
            "redo restored exact initial pixels");
    window.shutdown();
    require(!toolbar->isVisible(), "closing the editor hides the canvas zoom toolbar");
}
void stepAngleRight(adqt::widgets::AdSlider* slider) {
    require(slider, "the angle slider is available");
    QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
    QApplication::sendEvent(slider, &right);
    QKeyEvent rightReleased(QEvent::KeyRelease, Qt::Key_Right, Qt::NoModifier);
    QApplication::sendEvent(slider, &rightReleased);
}

void verifyAngleControl() {
    using namespace snow_shot::presentation;
    using namespace adqt::widgets;
    ImageEditingWindow window;
    window.present(source());
    QApplication::processEvents();
    auto* canvas = window.canvas();
    auto& document = *window.document();
    auto* angle = dynamic_cast<IconNumericValuePreviewButton*>(
        canvas->findChild<AdButton*>(QStringLiteral("imageEditingAngle")));
    auto* flatten = canvas->findChild<AdButton*>(QStringLiteral("imageEditingRasterize"));
    require(angle && flatten, "the editor exposes the numeric angle button and rasterization");
    const auto hasWheelCursor = [](const QWidget* widget) {
        return widget && widget->cursor() == wheelAdjustmentCursor(widget->devicePixelRatioF());
    };
    require(hasWheelCursor(angle) && !hasWheelCursor(canvas),
            "only the angle control uses the watermark editor's wheel cursor over the canvas");
    auto* popup = angle->findChild<AdPopover*>(QStringLiteral("imageEditingAnglePopover"));
    require(popup && popup->triggers().testFlag(AdPopover::Trigger::Hover) && !flatten->isEnabled(),
            "hover opens the angle control on an unchanged image");
    popup->showForHover();
    auto* slider =
        popup->contentWidget()->findChild<AdSlider*>(QStringLiteral("imageEditingAngleSlider"));
    require(slider && slider->minimum() == -180 && slider->maximum() == 180 &&
                slider->singleStep() == 1 && slider->value() == 0 && slider->tooltipFormatter() &&
                slider->tooltipFormatter()(-18) == QStringLiteral("-18°"),
            "the slider covers a complete turn in whole degrees");
    auto* label =
        popup->contentWidget()->findChild<QLabel*>(QStringLiteral("screenshotNumericSliderLabel"));
    require(hasWheelCursor(angle) && hasWheelCursor(popup->surfaceWidget()) &&
                hasWheelCursor(label) && hasWheelCursor(slider),
            "the angle trigger, popover padding, label and slider share the wheel cursor");
    const auto wheel = [](QWidget* widget, bool shift = false) {
        const QPointF center = widget->rect().center();
        QWheelEvent event(center, widget->mapToGlobal(center), {}, {0, 120}, Qt::NoButton,
                          shift ? Qt::ShiftModifier : Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(widget, &event);
        require(event.isAccepted(), "the angle control consumes scrolling before canvas zoom");
    };
    const auto saved = document.checkpoint();
    const auto width = angle->width();
    {
        EditorCatalog catalog(QStringLiteral("zh_CN"));
        auto& theme = styles::ThemeManager::instance();
        theme.setThemeAppearance(styles::ThemeAppearance::Dark);
        QApplication::processEvents();
        require(popup->isVisible() && slider->accessibleName() == catalog.text("Rotation angle"),
                "the open slider updates its language and follows the theme");
        theme.setThemeAppearance(styles::ThemeAppearance::Light);
    }
    QApplication::processEvents();
    popup->hide();
    popup->releasePopupResources();
    wheel(angle);
    QKeyEvent cancelWheel(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(angle, &cancelWheel);
    require(angle->valueText() == QStringLiteral("0°") && document.checkpoint() == saved,
            "Escape cancels a wheel burst before the popup opens");
    wheel(angle);
    popup->showForHover();
    slider = popup->contentWidget()->findChild<AdSlider*>();
    require(hasWheelCursor(slider) && hasWheelCursor(popup->surfaceWidget()),
            "recreating the angle popover restores the wheel cursor");
    wheel(slider);
    wheel(popup->surfaceWidget(), true);
    require(document.checkpoint() == saved && angle->valueText() == QStringLiteral("3°") &&
                angle->accessibleDescription() == angle->valueText() && slider->value() == 3 &&
                angle->width() == width,
            "wheel preview spans the trigger, slider and padding without publishing pixels");
    awaitCondition([&] { return document.transform().angle() == 3; }, "wheel burst commits");
    require(flatten->isEnabled() && canvas->undo(), "one undo reverts the wheel burst");
    awaitCondition([&] { return document.checkpoint() == saved; }, "restore wheel origin");
    require(!document.runtime().canUndo(), "wheel events are one history entry");
    angle->click();
    slider = popup->contentWidget()->findChild<AdSlider*>();
    stepAngleRight(slider);
    require(document.transform().angle() == 1 && angle->valueText() == QStringLiteral("1°") &&
                canvas->undo(),
            "keyboard adjustment changes the angle by one degree");
    awaitCondition([&] { return document.checkpoint() == saved; }, "undo keyboard step");
    angle->click();
    slider = popup->contentWidget()->findChild<AdSlider*>();
    const auto drag = [](AdSlider* control, QEvent::Type type, int x) {
        const QPointF point(x, control->height() / 2.);
        QMouseEvent event(type, point, control->mapToGlobal(point),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                          Qt::NoModifier);
        QApplication::sendEvent(control, &event);
    };
    drag(slider, QEvent::MouseButtonPress, slider->width() - 1);
    drag(slider, QEvent::MouseMove, slider->width() / 4);
    require(document.checkpoint() == saved && angle->value() != 0 &&
                angle->value() == qRound(angle->value()) &&
                angle->valueText() == slider->tooltipFormatter()(slider->sliderPosition()),
            "the live preview and tooltip agree on whole degrees without editing history");
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(slider, &escape);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(angle, &release);
    require(angle->valueText() == QStringLiteral("0°") && document.checkpoint() == saved,
            "Escape drops the preview without an undo entry");
    angle->click();
    slider = popup->contentWidget()->findChild<AdSlider*>();
    drag(slider, QEvent::MouseButtonPress, slider->width() / 4);
    drag(slider, QEvent::MouseMove, slider->width() - 1);
    drag(slider, QEvent::MouseButtonRelease, slider->width() - 1);
    require(!angle->isEnabled() && !hasWheelCursor(angle),
            "the angle button releases the wheel cursor during a pending rotation");
    awaitCondition([&] { return document.transform().angle() == 180; },
                   "slider commits on release");
    require(hasWheelCursor(angle), "the angle button restores its wheel cursor after rotation");
    require(angle->valueText() == QStringLiteral("180°") && flatten->isEnabled(),
            "published angle enables rasterization");
    const auto before = document.checkpoint();
    flatten->click();
    awaitCondition([&] { return !document.hasTransform(); }, "Rasterize clears rotation");
    require(!flatten->isEnabled() && canvas->undo(), "the flattened image is undoable");
    awaitCondition([&] { return document.checkpoint() == before; }, "restore pre-raster state");
    require(canvas->undo(), "undo slider drag");
    awaitCondition([&] { return document.checkpoint() == saved; }, "one undo per drag");
    {
        const QLocale previous;
        QLocale::setDefault(QLocale(QLocale::Russian));
        QEvent localeChange(QEvent::LocaleChange);
        QApplication::sendEvent(angle, &localeChange);
        const auto restore = qScopeGuard([&] {
            QLocale::setDefault(previous);
            QApplication::sendEvent(angle, &localeChange);
        });
        const auto localizedWidth = angle->width();
        require(document.applyEdit(ImageEditingDocument::prepareEdit(
                    document.angleRequest(-179))) == SnowCanvasImageEditResult::Applied &&
                    angle->valueText() == QStringLiteral("-179°") &&
                    angle->accessibleDescription() == angle->valueText() &&
                    angle->width() == localizedWidth &&
                    angle->contentWidth(angle->valueText()) + 12 <= localizedWidth,
                "a localized negative angle fits without moving the adjacent buttons");
    }
    window.shutdown();
}

void verifyQueuedTransforms() {
    using namespace snow_shot::presentation;
    using adqt::widgets::AdButton;
    const auto original = source();
    QList<QImage> published;
    ImageEditingWindow window;
    window.present(original);
    QApplication::processEvents();
    auto* canvas = window.canvas();
    auto* toolbar = canvas->findChild<QWidget*>(QStringLiteral("imageEditingCanvasToolbar"));
    auto* floating = window.palette()->window();
    auto* right = canvas->findChild<AdButton*>(QStringLiteral("imageEditingRotateClockwise"));
    auto* flip = canvas->findChild<AdButton*>(QStringLiteral("imageEditingFlipHorizontal"));
    auto* reset = canvas->findChild<AdButton*>(QStringLiteral("imageEditingResetTransform"));
    auto* crop = floating->findChild<AdButton*>(QStringLiteral("imageEditingCropRows"));
    require(toolbar && right && flip && reset && crop, "editor has both sets of controls");
    PreviewLayoutObserver observer;
    toolbar->installEventFilter(&observer);
    floating->installEventFilter(&observer);
    auto& document = *window.document();
    QObject::connect(&document, &ImageEditingDocument::baseImageChanged, &window,
                     [&] { published.append(document.image()); });
    const auto click = [](AdButton* button, QEvent::Type press = QEvent::MouseButtonPress) {
        const auto center = button->rect().center();
        mouse(button, press, center, Qt::LeftButton, Qt::LeftButton);
        mouse(button, QEvent::MouseButtonRelease, center, Qt::LeftButton, Qt::NoButton);
    };

    // Worker completions are delivered on the GUI thread. Send the whole burst before
    // processing events so even a tiny fixture exercises the pending state deterministically.
    click(right);
    click(right, QEvent::MouseButtonDblClick);
    require(published.isEmpty() && window.dirty() && right->isEnabled() && reset->isEnabled() &&
                floating->isEnabled() && !statusMessage(window),
            "a second turn and Reset are available immediately without loading feedback");
    const auto center = canvas->center();
    const auto tool = canvas->canvasTool();
    click(crop);
    window.palette()->shapeRequested();
    mouse(canvas, QEvent::MouseButtonPress, {10, 10}, Qt::MiddleButton, Qt::MiddleButton);
    mouse(canvas, QEvent::MouseMove, {30, 30}, Qt::NoButton, Qt::MiddleButton);
    mouse(canvas, QEvent::MouseButtonRelease, {30, 30}, Qt::MiddleButton, Qt::NoButton);
    require(!crop->isChecked() && canvas->mode() == ImageEditingMode::Pan &&
                canvas->canvasTool() == tool && canvas->center() == center && !canvas->undo(),
            "pending turns guard the canvas and drawing palette without dimming them");
    awaitCondition([&] { return published.size() == 2; }, "each click publishes one rotation");
    const auto turned = original.image.transformed(QTransform().rotate(90));
    require(published.first() == turned &&
                document.image() == original.image.transformed(QTransform().rotate(180)) &&
                !statusMessage(window) && canvas->undo(),
            "a double click turns the image 180 degrees and permits Undo");
    require(!right->isEnabled() && !flip->isEnabled() && !reset->isEnabled(),
            "transform actions cannot accept clicks during raster undo");
    awaitCondition([&] { return document.image() == turned; }, "one Undo removes one turn");
    require(right->isEnabled() && reset->isEnabled(), "actions recover after raster undo");
    reset->click();
    awaitCondition([&] { return document.image() == original.image; }, "reset to initial pixels");

    require(document.applyEdit(ImageEditingDocument::prepareEdit(document.angleRequest(18))) ==
                SnowCanvasImageEditResult::Applied,
            "start a queued turn at 18 degrees");
    published.clear();
    right->click();
    right->click();
    awaitCondition([&] { return published.size() == 2; }, "publish both snapped turns");
    require(published.first() == turned && document.transform().angle() == 180 && canvas->undo(),
            "queued clicks advance from 18 to 90 to 180 degrees");
    awaitCondition([&] { return document.transform().angle() == 90; }, "undo the second turn");
    require(canvas->undo(), "undo the first snapped turn");
    awaitCondition([&] { return document.transform().angle() == 18; }, "restore the exact tilt");
    reset->click();
    require(!document.hasTransform() && right->isEnabled() && canvas->undo() &&
                document.transform().angle() == 18 && right->isEnabled() && canvas->redo() &&
                !document.hasTransform() && right->isEnabled(),
            "viewport reset, undo and redo finish without blocking the toolbar or pumping events");

    published.clear();
    right->click();
    flip->click();
    reset->click();
    require(!reset->isEnabled() && !canvas->undo() && !canvas->redo(),
            "Reset reflects the queued orientation and history waits for the queue");
    PreviewLayoutObserver resetObserver;
    reset->installEventFilter(&resetObserver);
    awaitCondition([&] { return published.size() == 3; }, "all three transforms complete");
    require(published[0] == turned && published[1] == turned.flipped(Qt::Horizontal) &&
                published[2] == original.image && !reset->isEnabled() &&
                !resetObserver.enabledChanges && observer.steady(),
            "rotate, flip and reset use the preceding result without either toolbar flashing");

    // Make the in-flight request stale without replacing the image or cancelling the job.
    right->click();
    right->click();
    require(!document.runtime()
                 .applyAnnotationTransaction(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[-19,16,2,2]}]})")
                 .isEmpty(),
            "change the document revision before publication");
    awaitCondition([&] { return statusMessage(window) != nullptr; }, "report the failed edit");
    verifyStatusTranslation(window, "The image edit could not be applied");
    require(document.image() == original.image && !reset->isEnabled(),
            "a failed transform discards its queued orientation");
    flip->click();
    awaitCondition([&] { return document.image() == original.image.flipped(Qt::Horizontal); },
                   "new input works after a failure without replaying stale clicks");

    canvas->stripRequested({ImageStripAxis::Rows, 1, -1}, {});
    require(!right->isEnabled() && !flip->isEnabled() && !reset->isEnabled(),
            "strip jobs temporarily disable every transform action");
    awaitCondition([&] { return document.image().height() == original.image.height() - 1; },
                   "strip edit completes");
    require(right->isEnabled() && flip->isEnabled() && reset->isEnabled(),
            "strip completion restores actions for the current orientation");

    ImageEditingWindow other;
    other.present(original);
    QApplication::processEvents();
    const auto beforeClose = document.baseState();
    right->click();
    reset->click();
    auto* otherCrop =
        other.palette()->mainPanel()->findChild<AdButton*>(QStringLiteral("imageEditingCropRows"));
    require(otherCrop, "second editor exposes its own crop control");
    click(otherCrop);
    require(other.canvas()->mode() == ImageEditingMode::CropRows,
            "pending transforms do not block another editor's input");
    window.shutdown();
    QApplication::processEvents();
    require(document.baseState() == beforeClose && !window.palette()->signalsBlocked(),
            "shutdown cancels pending edits and releases the input guard");
}
void verifyTiltDuringAutoFilterDetection() {
    using namespace snow_shot::presentation;
    using namespace adqt::widgets;
    int completions = 0;
    ImageEditingWindow window;
    window.present(source());
    QApplication::processEvents();
    auto* canvas = window.canvas();
    auto* detector = window.findChild<ScreenshotAutoFilterController*>();
    auto* button = canvas->findChild<AdButton*>(QStringLiteral("imageEditingAngle"));
    require(button && detector, "angle control and Auto Mosaic are available");
    button->click();
    auto* popup = button->findChild<AdPopover*>(QStringLiteral("imageEditingAnglePopover"));
    require(popup && popup->contentWidget(), "open the angle slider before starting detection");
    auto* slider = popup->contentWidget()->findChild<AdSlider*>();
    QObject::connect(detector, &ScreenshotAutoFilterController::detectionFinished, &window,
                     [&] { ++completions; });
    // Commit the viewport change before the GUI thread can deliver the detector result.
    window.palette()->autoFilterRequested();
    require(detector->detecting(), "start Auto Mosaic before tilting");
    stepAngleRight(slider);
    auto& document = *window.document();
    require(document.transform().angle() == 1 && detector->detecting() && completions == 0,
            "a viewport-only edit keeps the existing detection in flight");
    awaitCondition([&] { return canvas->autoFilterRegions().has_value(); },
                   "the original detection publishes on the tilted canvas");
    require(completions == 1 && canvas->autoFilterRegions()->sourceBounds == document.bounds(),
            "the scan publishes once in working image coordinates");
    require(canvas->undo() && !canvas->autoFilterRegions(), "undo the scan result before tilt");
    detector->validate();
    require(detector->detecting() && canvas->undo() && document.transform().angle() == 0 &&
                !detector->detecting() && document.runtime().canRedo(),
            "undoing the tilt cancels detection to protect the redo branch");
    require(canvas->redo() && document.transform().angle() == 1 && canvas->redo() &&
                canvas->autoFilterRegions().has_value(),
            "redo restores the tilt and the detected regions in order");
    window.shutdown();
}

void verifyTransformsDuringAutoFilterDetection() {
    using namespace snow_shot::presentation;
    const auto original = source();
    QList<QImage> published;
    bool detectedDuringEdit = false;
    ImageEditingWindow window;
    window.present(original);
    QApplication::processEvents();
    auto* canvas = window.canvas();
    auto* detector = window.findChild<ScreenshotAutoFilterController*>();
    auto* turn =
        canvas->findChild<adqt::widgets::AdButton*>(QStringLiteral("imageEditingRotateClockwise"));
    window.palette()->autoFilterRequested();
    require(turn && detector && detector->detecting(), "start Auto Mosaic before rotating");

    auto& document = *window.document();
    QObject::connect(&document, &ImageEditingDocument::baseImageChanged, &window, [&] {
        published.append(document.image());
        if (detector->detecting() || canvas->autoFilterRegions())
            detectedDuringEdit = true;
    });
    // Hold GUI delivery of all worker results until both rotations have been requested.
    turn->click();
    turn->click();
    detector->validate();
    require(!detector->detecting(), "detection stays suspended throughout the rotation queue");
    awaitCondition([&] { return canvas->autoFilterRegions().has_value(); },
                   "Auto Mosaic resumes on the final image");
    const auto turned = original.image.transformed(QTransform().rotate(90));
    require(!detectedDuringEdit && published.size() == 2 && published.first() == turned &&
                published.last() == original.image.transformed(QTransform().rotate(180)) &&
                canvas->autoFilterRegions()->sourceBounds == document.bounds() &&
                !statusMessage(window),
            "both rotations publish before the new detection result");

    require(canvas->undo() && !canvas->autoFilterRegions(), "undo the detection result");
    detector->validate();
    require(detector->detecting() && canvas->undo(), "undo a rotation during detection");
    awaitCondition([&] { return document.image() == turned; }, "undo restores the first rotation");
    require(!detector->detecting() && !canvas->autoFilterRegions() && document.runtime().canRedo(),
            "automatic detection cannot replace the redo branch");
    window.shutdown();
}

void verifyRasterUndoEndsPan() {
    using namespace snow_shot::presentation;
    const auto original = source();
    ImageEditingWindow window;
    window.present(original);
    auto* canvas = window.canvas();
    canvas->window()->activateWindow();
    canvas->setFocus();
    QApplication::processEvents();
    auto* turn =
        canvas->findChild<adqt::widgets::AdButton*>(QStringLiteral("imageEditingRotateClockwise"));
    require(turn, "the editor exposes clockwise rotation");
    turn->click();
    awaitCondition([&] { return window.document()->hasTransform(); }, "rotate before panning");
    mouse(canvas, QEvent::MouseButtonPress, {10, 10}, Qt::MiddleButton, Qt::MiddleButton);
    mouse(canvas, QEvent::MouseMove, {30, 30}, Qt::NoButton, Qt::MiddleButton);
    require(canvas->cursor().shape() == Qt::ClosedHandCursor, "middle drag starts a pan");
    sendStandardShortcut(canvas, QKeySequence::Undo);
    require(!turn->isEnabled(), "keyboard Undo is waiting for the raster");
    require(canvas->cursor().shape() == Qt::OpenHandCursor, "Undo immediately ends the active pan");
    mouse(canvas, QEvent::MouseButtonRelease, {30, 30}, Qt::MiddleButton, Qt::NoButton);
    awaitCondition([&] { return window.document()->image() == original.image; },
                   "keyboard Undo restores the original image");
    const auto center = canvas->center();
    mouse(canvas, QEvent::MouseMove, {120, 120}, Qt::NoButton, Qt::NoButton);
    require(canvas->center() == center, "a release during Undo ends panning");
    require(canvas->cursor().shape() == Qt::OpenHandCursor,
            "the idle pan cursor survives Undo and the next hover");
    window.shutdown();
}

void verifyCropToolHighlight(snow_shot::presentation::ImageEditingWindow& window) {
    using namespace snow_shot::presentation;
    using adqt::widgets::AdButton;
    auto* panel = window.palette()->mainPanel();
    auto* rows = panel->findChild<AdButton*>(QStringLiteral("imageEditingCropRows"));
    auto* columns = panel->findChild<AdButton*>(QStringLiteral("imageEditingCropColumns"));
    require(rows && columns, "editor crop tools exist");
    const auto requireHighlight = [&](AdButton* selected) {
        for (auto* button : {rows, columns}) {
            const bool active = button == selected;
            const auto expectedStyle =
                active ? AdButton::ButtonStyle::Solid : AdButton::ButtonStyle::Text;
            const auto expectedAccent =
                active ? AdButton::AccentRole::Primary : AdButton::AccentRole::Neutral;
            require(button->isChecked() == active && button->buttonStyle() == expectedStyle &&
                        button->accentRole() == expectedAccent,
                    "crop tools share the drawing toolbar's active and inactive appearance");
            require(!button->checkedUsesActiveStyle(),
                    "checked state does not replace the tool highlight with pressed styling");
        }
    };
    requireHighlight(nullptr);
    for (auto* selected : {rows, columns}) {
        for (int repeat = 0; repeat < 2; ++repeat) {
            selected->click();
            require(window.canvas()->mode() == (selected == rows
                                                    ? ImageEditingCanvas::Mode::CropRows
                                                    : ImageEditingCanvas::Mode::CropColumns),
                    "the first crop click selects its editing mode");
            requireHighlight(selected);
            selected->click();
            require(window.canvas()->mode() == ImageEditingCanvas::Mode::Pan &&
                        window.palette()->activeTool() == ScreenshotToolPalette::Tool::Move &&
                        !window.canvas()->interactionEnabled(),
                    "clicking the active crop tool restores Pan and disables annotation input");
            requireHighlight(nullptr);
        }
    }
    rows->click();
    window.palette()->shapeRequested();
    require(window.canvas()->mode() == ImageEditingCanvas::Mode::Draw, "drawing exits crop mode");
    requireHighlight(nullptr);
    rows->click();
    require(
        window.palette()->activateToolShortcut(ScreenshotToolPalette::Tool::Shape) &&
            window.palette()->activeTool() == ScreenshotToolPalette::Tool::Shape &&
            window.palette()->styleToolbarVisible() &&
            !window.palette()->findChild<QWidget*>(QStringLiteral("imageEditingCropStyleControls")),
        "resuming the same drawing tool replaces the crop row");
    rows->click();
    window.palette()->moveRequested();
    require(window.canvas()->mode() == ImageEditingCanvas::Mode::Pan, "pan exits crop mode");
    requireHighlight(nullptr);
}
void verifyEditingToolbar(snow_shot::presentation::ImageEditingWindow& window) {
    verifyCropToolHighlight(window);
    auto* fit = window.canvas()->findChild<QWidget*>(QStringLiteral("imageEditingFit"));
    adqt::widgets::AdTooltip ordinary;
    ordinary.setAnchorWidget(window.canvas());
    require(snow_shot::tests::showsToolbarTooltip(fit) && ordinary.arrowVisible(),
            "the transform toolbar must scope its tooltip style to its own controls");
    using Tool = ScreenshotToolPalette::Tool;
    using Mode = snow_shot::presentation::ImageEditingCanvas::Mode;
    auto* palette = window.palette();
    const auto checkpoint = window.document()->checkpoint();
    for (const auto& [tool, label] :
         {std::pair{Tool::Select, "Select elements"}, std::pair{Tool::Shape, "Shape"},
          std::pair{Tool::Move, "Pan"}}) {
        adqt::widgets::AdButton* button = nullptr;
        for (auto* candidate : palette->findChildren<adqt::widgets::AdButton*>()) {
            if (candidate->accessibleName() == QLatin1String(label)) {
                button = candidate;
                break;
            }
        }
        require(button, "the editor exposes the tool's toolbar control");
        for (const bool shortcut : {false, true}) {
            palette->clearActiveTool();
            const auto activate = [&] {
                if (shortcut)
                    require(palette->activateToolShortcut(tool), "editor tool shortcut activates");
                else
                    button->click();
            };
            activate();
            require(palette->activeTool() == tool &&
                        window.canvas()->mode() == (tool == Tool::Move ? Mode::Pan : Mode::Draw),
                    "the first activation selects the requested editor mode");
            activate();
            require(palette->activeTool() == Tool::Move && window.canvas()->mode() == Mode::Pan &&
                        !window.canvas()->interactionEnabled(),
                    "repeating an editor tool returns to Pan and disables annotation interaction");
        }
    }
    require(window.document()->checkpoint() == checkpoint,
            "returning to Pan preserves the editor document and history");
    auto* screen = QGuiApplication::primaryScreen();
    require(screen && screen->handle(), "editing toolbar fixture has a screen");
    const auto originalBounds = screen->handle()->geometry();
    const auto originalAvailable = screen->handle()->availableGeometry();
    const auto restoreScreen = qScopeGuard([&] {
        QWindowSystemInterface::handleScreenGeometryChange(screen, originalBounds,
                                                           originalAvailable);
        QWindowSystemInterface::flushWindowSystemEvents();
        QApplication::processEvents();
    });
    const qreal dpr = screen->devicePixelRatio();
    const QRect nativeBounds(0, 0, qRound(1800 * dpr), qRound(1200 * dpr));
    // Reserve space on every edge so the Dock or taskbar can disqualify a placement
    // that would otherwise fit on the display.
    const int inset = qRound(96 * dpr);
    QWindowSystemInterface::handleScreenGeometryChange(
        screen, nativeBounds, nativeBounds.adjusted(inset, inset, -inset, -inset));
    QWindowSystemInterface::flushWindowSystemEvents();
    QApplication::processEvents();
    auto* editor = window.canvas()->window();
    auto* toolbar = qobject_cast<ScreenshotFloatingToolPaletteWindow*>(window.palette()->window());
    require(toolbar && toolbar != editor && toolbar->isWindow() &&
                toolbar->windowType() == Qt::Tool,
            "editing toolbar uses the shared floating palette window");
    require(!toolbar->parentWidget() && toolbar->isVisible(),
            "editing toolbar has an independent native surface");
    require(toolbar->windowHandle()->transientParent() == editor->windowHandle(),
            "native toolbar window follows the editor stacking order");
    const auto geometry = editor->geometry();
    const auto minimum = editor->minimumSize();
    const auto available = editor->screen()->availableGeometry();
    require(available != screen->geometry(), "the editing toolbar fixture reserves screen edges");
    editor->setMinimumSize(0, 0);
    editor->resize(available.width() - 24, available.height() / 3);
    editor->move(available.topLeft() + QPoint(12, 12));
    QApplication::processEvents();
    const auto mainRect = [&] {
        auto* panel = window.palette()->mainPanel();
        return QRect(panel->mapToGlobal(QPoint()), panel->size());
    };
    const auto occupiedRect = [&] {
        return toolbar->occupiedContentRect().translated(toolbar->contentPosition());
    };
    const auto requireAnchored = [&](bool above = false) {
        const auto frame = editor->frameGeometry();
        const QRect main = mainRect();
        require(main.right() == frame.right() + 1,
                "visible editing toolbar aligns with the window right edge like a pin toolbar");
        require(above ? main.bottom() == frame.top() - 5 : main.top() == frame.bottom() + 6,
                "editing toolbar uses the pin toolbar gap without shadow or scroll padding");
        require(available.contains(occupiedRect()), "all editing toolbar panels fit the work area");
        if (window.palette()->styleToolbarVisible()) {
            auto* style = window.palette()->stylePanel();
            const QRect settings(style->mapToGlobal(QPoint()), style->size());
            require(above ? settings.bottom() < main.top() : settings.top() > main.bottom(),
                    "editing sub-toolbars expand away from the editor window");
        }
    };
    requireAnchored();
    for (const auto& name :
         {QStringLiteral("imageEditingCropRows"), QStringLiteral("imageEditingCropColumns")}) {
        auto* crop = window.palette()->mainPanel()->findChild<adqt::widgets::AdButton*>(name);
        require(crop, "the crop action is available at this scale");
        crop->click();
        QApplication::processEvents();
        require(window.palette()->styleToolbarVisible(),
                "the crop settings row opens at this scale");
        requireAnchored();
        crop->click();
        QApplication::processEvents();
        require(!window.palette()->styleToolbarVisible(), "Pan hides the crop settings");
        requireAnchored();
    }
    for (const bool resize : {false, true}) {
        window.palette()->setActiveTool(Tool::Shape);
        QApplication::processEvents();
        adqt::widgets::AdColorPicker* picker = nullptr;
        for (auto* candidate : window.palette()->findChildren<adqt::widgets::AdColorPicker*>())
            if (candidate->isVisible()) {
                picker = candidate;
                break;
            }
        require(picker, "moving and resizing fixture has a visible color picker");
        picker->setPopupVisible(true);
        require(picker->popupVisible(), "moving and resizing fixture opens the color popup");
        toolbar->moveContentTo(toolbar->contentPosition() + QPoint(0, 25));
        toolbar->dragFinished();
        sendWindowInteraction(window, true);
        require(!toolbar->isVisible(), "moving or resizing hides the editing toolbar immediately");
        require(!picker->popupVisible(), "moving or resizing dismisses the toolbar's color popup");
        const auto hiddenPosition = toolbar->pos();
        if (resize)
            editor->resize(editor->size() - QSize(10, 20));
        else
            editor->move(editor->pos() + QPoint(5, 15));
        QApplication::processEvents();
        require(!toolbar->isVisible() && toolbar->pos() == hiddenPosition,
                "window geometry updates defer toolbar placement until the interaction ends");
        window.palette()->setActiveTool(Tool::Text);
        QEvent dpiChange(QEvent::DevicePixelRatioChange);
        QApplication::sendEvent(window.canvas()->parentWidget(), &dpiChange);
        QApplication::processEvents();
        require(!toolbar->isVisible(),
                "layout and DPI updates keep the toolbar hidden during interaction");
        sendWindowInteraction(window, false);
        require(toolbar->isVisible(), "finishing the interaction restores the editing toolbar");
        requireAnchored();
        window.palette()->setActiveTool(Tool::Move);
        QApplication::processEvents();
        requireAnchored();
    }
    sendWindowInteraction(window, true);
    editor->hide();
    sendWindowInteraction(window, false);
    require(!toolbar->isVisible(),
            "ending an interaction on a hidden editor keeps its toolbar hidden");
    editor->show();
    QApplication::processEvents();
    require(toolbar->isVisible(),
            "showing the editor after an interrupted drag restores its toolbar");
    requireAnchored();
    if (!qEnvironmentVariableIsEmpty("SNOW_IMAGE_EDITING_TOOLBAR_SCREENSHOT")) {
        const QRect bounds = editor->geometry().united(toolbar->geometry());
        QPixmap preview(bounds.size());
        preview.fill(QColor(224, 228, 233));
        QPainter painter(&preview);
        painter.drawPixmap(editor->pos() - bounds.topLeft(), editor->grab());
        painter.drawPixmap(toolbar->pos() - bounds.topLeft(), toolbar->grab());
        painter.end();
        require(preview.save(qEnvironmentVariable("SNOW_IMAGE_EDITING_TOOLBAR_SCREENSHOT")),
                "save standalone editing toolbar visual inspection artifact");
    }
    editor->move(editor->pos() + QPoint(5, 15));
    QApplication::processEvents();
    requireAnchored();
    editor->resize(editor->size() - QSize(10, 20));
    QApplication::processEvents();
    requireAnchored();
    window.palette()->setActiveTool(Tool::Shape);
    QApplication::processEvents();
    requireAnchored();
    window.palette()->setActiveTool(Tool::Move);
    QApplication::processEvents();
    requireAnchored();
    editor->move(QPoint(available.left() + 12, available.bottom() - editor->height() - 10));
    QApplication::processEvents();
    requireAnchored(true);
    window.palette()->setActiveTool(Tool::Shape);
    QApplication::processEvents();
    requireAnchored(true);
    window.palette()->setActiveTool(Tool::Move);
    QApplication::processEvents();

    // The collapsed row fits below; opening its settings must reconsider placement
    // even though the shared native backing window retains exactly the same size.
    const auto collapsed = toolbar->placementSnapshot().bottom;
    const int depth =
        collapsed.occupiedContentRect.bottom() - collapsed.mainToolbarContentRect.top();
    const int desiredBottom = available.bottom() - depth - 6;
    editor->move(editor->pos() + QPoint(0, desiredBottom - editor->frameGeometry().bottom()));
    QApplication::processEvents();
    requireAnchored();
    const auto below = mainRect();
    const auto fixedFrame = toolbar->size();
    window.palette()->setActiveTool(Tool::Shape);
    QApplication::processEvents();
    requireAnchored(true);
    require(toolbar->size() == fixedFrame, "opening settings preserves the native toolbar frame");
    window.palette()->setActiveTool(Tool::Move);
    QApplication::processEvents();
    requireAnchored();
    require(mainRect() == below, "closing settings restores the preferred bottom placement");

    editor->setGeometry(available);
    window.palette()->setActiveTool(Tool::Shape);
    QApplication::processEvents();
    require(available.contains(occupiedRect()) && occupiedRect().bottom() == available.bottom(),
            "a maximized editor keeps the toolbar and its settings above the Dock or taskbar");

    // Clamp visible panels at work area edges, including settings wider than a compact main row.
    const auto drawing = snow_shot::storage::ScreenshotToolbarSettings().layout(
        snow_shot::storage::ScreenshotToolbarLayoutKind::DrawingTools);
    const auto actions = snow_shot::storage::ScreenshotToolbarSettings().layout(
        snow_shot::storage::ScreenshotToolbarLayoutKind::ImageEditingActionTools);
    auto hiddenDrawing = snow_shot::presentation::toolbar_layout::defaultOrder(
        snow_shot::storage::ScreenshotToolbarLayoutKind::DrawingTools);
    hiddenDrawing.removeAll(QStringLiteral("text"));
    window.palette()->setToolbarLayout({{{QStringLiteral("text")}}, hiddenDrawing});
    window.palette()->setActionToolsLayout(
        {{},
         snow_shot::presentation::toolbar_layout::defaultOrder(
             snow_shot::storage::ScreenshotToolbarLayoutKind::ImageEditingActionTools)});
    editor->resize(180, 300);
    editor->move(available.topLeft() + QPoint(12, 100));
    window.palette()->setActiveTool(Tool::Text);
    QApplication::processEvents();
    require(occupiedRect().width() > mainRect().width() &&
                occupiedRect().left() == available.left() && available.contains(occupiedRect()),
            "wider settings remain visible at the left edge of the work area");
    editor->move(editor->pos() + QPoint(available.right() - editor->frameGeometry().right(), 0));
    QApplication::processEvents();
    require(occupiedRect().right() == available.right() && available.contains(occupiedRect()),
            "editing toolbar remains visible at the right edge of the work area");
    window.palette()->setToolbarLayout(drawing);
    window.palette()->setActionToolsLayout(actions);
    window.palette()->setActiveTool(Tool::Move);
    editor->resize(available.width() - 24, available.height() / 3);
    editor->move(available.topLeft() + QPoint(12, 12));
    QApplication::processEvents();

    const auto normalWidth = mainRect().width();
    auto& configuration = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto originalSize = snow_shot::storage::ScreenshotUiSettings().toolbarSize();
    configuration.setValue(QStringLiteral("screenshot_ui/toolbar_size"), QStringLiteral("small"));
    QApplication::processEvents();
    require(mainRect().width() < normalWidth, "editing toolbar applies the shared size preference");
    requireAnchored();
    configuration.setValue(QStringLiteral("screenshot_ui/toolbar_size"), originalSize);
    QApplication::processEvents();
    requireAnchored();
    editor->hide();
    QApplication::processEvents();
    require(!toolbar->isVisible(), "hiding the editor hides its standalone toolbar");
    editor->show();
    QApplication::processEvents();
    require(toolbar->isVisible(), "showing the editor restores its standalone toolbar");
    editor->move(available.topLeft() + QPoint(12, 12));
    QApplication::processEvents();
    const auto beforeDrag = toolbar->pos();
    toolbar->moveContentTo(toolbar->contentPosition() + QPoint(0, 25));
    toolbar->dragFinished();
    require(toolbar->pos() == beforeDrag + QPoint(0, 25),
            "manual placement uses the shared toolbar's global content coordinates");
    const auto dragged = toolbar->pos();
    editor->move(editor->pos() + QPoint(0, 10));
    QApplication::processEvents();
    require(toolbar->pos() == dragged + QPoint(0, 10),
            "dragged toolbar retains its offset when the editor moves");
    const auto manualMainPosition = mainRect().topLeft();
    for (const auto tool : {Tool::Shape, Tool::Text, Tool::Move}) {
        window.palette()->setActiveTool(tool);
        QApplication::processEvents();
        require(mainRect().topLeft() == manualMainPosition,
                "opening and replacing settings preserve the manually dragged main row");
    }
    require(window.document()->crop(snow_shot::presentation::ImageEditingDocument::CropAxis::Rows,
                                    1, 2),
            "standalone toolbar shortcut fixture");
    for (const auto type : {QEvent::ShortcutOverride, QEvent::KeyPress, QEvent::KeyRelease}) {
        PhysicalKeyEvent undo(type, Qt::Key_Z, Qt::ControlModifier);
        QApplication::sendEvent(toolbar, &undo);
    }
    awaitCondition([&] { return !window.dirty(); },
                   "keyboard undo works with the standalone toolbar focused");
    editor->setMinimumSize(minimum);
    editor->setGeometry(geometry);
    QApplication::processEvents();
}
void verifyRecognitionHistoryShortcuts() {
    using namespace snow_shot::presentation;
    auto recognized = source();
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = recognized.canvasRect.toRect();
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Original text");
    line.quad = {QPointF(-20, 15), QPointF(-15, 15), QPointF(-15, 17), QPointF(-20, 17)};
    presentation->lines.append(line);
    presentation->prepareForRendering();
    recognized.recognition.key = QStringLiteral("editor-history");
    recognized.recognition.text = ScreenshotOcrRecognitionResult{presentation};
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    const snow_shot::storage::ScreenshotTranslationSettings settings;
    const bool imageMode = settings.originalImageTranslationEnabled();
    const auto restore = qScopeGuard(
        [&] { static_cast<void>(settings.setOriginalImageTranslationEnabled(imageMode)); });
    require(settings.setOriginalImageTranslationEnabled(false), "select editable translation");
#endif
    for (const bool translation : {false, true}) {
#if !SNOW_SHOT_ENABLE_TEXT_TRANSLATION
        if (translation)
            continue;
#endif
        ImageEditingWindow window;
        window.present(recognized);
        window.palette()->ocrRequested();
        window.palette()->textEditRequested();
        auto* session = window.recognition();
        require(session && session->editing(), "image editor opens editable cached OCR");
        if (translation) {
            window.palette()->textTranslationRequested();
            session->setTextDraft(QStringLiteral("Translation"));
        }
        auto* text = window.canvas()->parentWidget()->findChild<QTextEdit*>(
            QStringLiteral("screenshotOcrEditor"));
        require(text && text->isVisible() && !text->isReadOnly(),
                "image editor exposes the active recognition result");
        const QString baseline = session->textDraft();
        auto cursor = text->textCursor();
        cursor.movePosition(QTextCursor::End);
        cursor.insertText(QStringLiteral(" edited"));
        const QString edited = baseline + QStringLiteral(" edited");
        window.canvas()->window()->activateWindow();
        text->setFocus();
        QApplication::processEvents();
        require(text->hasFocus() && session->textDraft() == edited,
                "typed result receives image editor keyboard commands");
        sendStandardShortcut(text, QKeySequence::Undo);
        require(session->textDraft() == baseline,
                "keyboard Undo reaches the image editor result history");
        sendStandardShortcut(text, QKeySequence::Redo);
        require(session->textDraft() == edited,
                "keyboard Redo reaches the image editor result history");
        window.shutdown();
    }
}
void annotationOptionShortcutReachesEditorCanvas() {
    using namespace snow_shot::presentation;
    ImageEditingWindow window;
    window.present(source());
    auto* canvas = window.canvas();
    require(window.palette()->activateToolShortcut(ScreenshotToolPalette::Tool::Shape) &&
                canvas->canvasTool() == SnowCanvasTool::Shape,
            "activate Shape on the image editor canvas");
    const auto currentShape = [canvas] {
        return canvas->canvasStyleToolbarState().shapeStyle.shape;
    };
    const auto pressTab = [](QWidget& widget) {
        for (const auto type : {QEvent::ShortcutOverride, QEvent::KeyPress, QEvent::KeyRelease}) {
            PhysicalKeyEvent event(type, Qt::Key_Tab, Qt::NoModifier);
            QApplication::sendEvent(&widget, &event);
        }
    };
    const auto originalShape = currentShape();
    pressTab(*canvas);
    const auto cycledShape = currentShape();
    require(originalShape != cycledShape &&
                cycledShape == window.palette()->creationStyleDefaults().rectangle.shape,
            "Tab advances the image editor canvas and its toolbar together");

    QLineEdit field(canvas);
    field.show();
    canvas->window()->activateWindow();
    field.setFocus();
    QApplication::processEvents();
    require(field.hasFocus(), "the annotation shortcut fixture must focus the text field");
    pressTab(field);
    require(currentShape() == cycledShape, "the text field owns its Tab input");
    field.hide();

    QWidget popup(canvas);
    popup.setProperty("adqt.interaction.surface", true);
    popup.setFocusPolicy(Qt::StrongFocus);
    popup.show();
    popup.setFocus();
    require(popup.hasFocus(), "the annotation shortcut fixture must focus the popup");
    pressTab(popup);
    require(currentShape() == cycledShape, "popup input must not cycle annotation options");
}

void verifySharedAnnotationStyles() {
    using namespace snow_shot::presentation;
    const auto original = screenshotCanvasToolStyleDefaults();
    const auto restore =
        qScopeGuard([&] { static_cast<void>(persistScreenshotCanvasToolStyles(original)); });

    ImageEditingWindow editor;
    auto shape = original.rectangle;
    shape.strokeWidth = 13.0;
    require(persistScreenshotCanvasStyleEdit(
                SnowCanvasShapeEdit{shape, SnowCanvasShapeStylePropertyStrokeWidth}),
            "save a shape style through the screenshot preference path");
    const auto openShapeTool = [](ImageEditingWindow& window, double expectedWidth) {
        require(window.palette()->activateToolShortcut(ScreenshotToolPalette::Tool::Shape) &&
                    window.canvas()->canvasTool() == SnowCanvasTool::Shape &&
                    window.canvas()->canvasStyleToolbarState().shapeStyle.strokeWidth ==
                        expectedWidth &&
                    window.palette()->creationStyleDefaults().rectangle.strokeWidth ==
                        expectedWidth,
                "the editor canvas and palette use the shared creation width");
    };
    editor.present(source());
    openShapeTool(editor, shape.strokeWidth);
    require(editor.palette()->stepStrokeWidth(1),
            "commit a creation width from the editor toolbar");
    const double editedWidth = editor.canvas()->canvasStyleToolbarState().shapeStyle.strokeWidth;
    require(editedWidth > shape.strokeWidth &&
                screenshotCanvasToolStyleDefaults().rectangle.strokeWidth == editedWidth,
            "the screenshot preference reader sees the editor's committed width");
    require(!editor.document()->dirty(), "changing a creation style leaves the image clean");

    ImageEditingWindow restored;
    auto drawing = source();
    SnowCanvasRuntime older{SnowCanvasRuntimeConfig{original}};
    require(!older
                 .applyAnnotationTransaction(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[-19,16,2,2]}]})")
                 .isEmpty(),
            "create an annotated image with older creation styles");
    const auto checkpoint = older.documentCheckpoint();
    for (const bool fullSession : {true, false}) {
        drawing.canvasSession = fullSession ? older.serializeDocumentSession() : QByteArray{};
        drawing.canvasHistory = fullSession ? QByteArray{} : older.serializeDocumentHistory();
        restored.present(drawing);
        openShapeTool(restored, editedWidth);
        require(restored.document()->runtime().documentCheckpoint() == checkpoint &&
                    restored.document()->runtime().canUndo() && !restored.document()->dirty(),
                "loading shared styles preserves the imported annotations and undo history");
    }
}

void verifyAnnotationWheelRouting() {
    using namespace snow_shot::presentation;
    using Tool = ScreenshotToolPalette::Tool;
    const auto originalStyles = screenshotCanvasToolStyleDefaults();
    const snow_shot::storage::ScreenshotToolbarSettings toolbarSettings;
    const auto originalFilter = toolbarSettings.lastFilterTool();
    const auto restore = qScopeGuard([&] {
        static_cast<void>(persistScreenshotCanvasToolStyles(originalStyles));
        static_cast<void>(toolbarSettings.setLastFilterTool(originalFilter));
    });
    require(toolbarSettings.setLastFilterTool(QStringLiteral("rectangle-filter")),
            "the filter shortcut opens the rectangle filter for this fixture");

    ImageEditingSource image;
    image.image = QImage(320, 240, QImage::Format_ARGB32_Premultiplied);
    image.image.fill(Qt::white);
    image.canvasRect = QRectF(QPointF(), QSizeF(image.image.size()));
    ImageEditingWindow editor;
    editor.present(image);
    QApplication::processEvents();
    auto* canvas = editor.canvas();
    auto* palette = editor.palette();
    const QPointF anchor = canvas->canvasToViewTransform().map(QPointF(120, 100));
    const auto wheel = [&](int delta = 120, Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        QWheelEvent event(anchor, canvas->mapToGlobal(anchor), {}, {0, delta}, Qt::NoButton,
                          modifiers, Qt::NoScrollPhase, false);
        event.ignore();
        QApplication::sendEvent(canvas, &event);
        require(event.isAccepted(), "the image editor accepts routed wheel input");
    };

    const auto camera = canvas->canvasToViewTransform();
    const auto initialZoom = canvas->zoom();
    const auto checkpoint = editor.document()->checkpoint();
    require(palette->activateToolShortcut(Tool::Shape), "activate editor shape for wheel input");
    const auto width = canvas->canvasStyleToolbarState().shapeStyle.strokeWidth;
    wheel();
    require(canvas->canvasStyleToolbarState().shapeStyle.strokeWidth == width + 1.0 &&
                canvas->canvasToViewTransform() == camera &&
                editor.document()->checkpoint() == checkpoint,
            "plain wheel increases shape stroke width once and preserves the camera and image");

    require(palette->activateToolShortcut(Tool::RectangleFilter) &&
                canvas->canvasTool() == SnowCanvasTool::RectangleFilter,
            "activate editor rectangle filter for wheel input");
    const auto strength = canvas->canvasStyleToolbarState().filterStyle.strength;
    wheel(strength > 0.5 ? -120 : 120);
    require(canvas->canvasStyleToolbarState().filterStyle.strength != strength &&
                canvas->canvasToViewTransform() == camera,
            "plain wheel adjusts filter strength while preserving the camera");

    require(palette->activateToolShortcut(Tool::Text), "activate editor text for wheel input");
    const auto fontSize = canvas->canvasStyleToolbarState().textStyle.fontSize;
    wheel();
    require(canvas->canvasStyleToolbarState().textStyle.fontSize > fontSize &&
                canvas->canvasToViewTransform() == camera,
            "plain wheel adjusts the text tool's default font size");
    angle_wheel_host_test_support::click(*canvas, anchor);
    require(canvas->hasActiveTextEditing(), "start an editor text draft");
    const auto draftSize = canvas->canvasStyleToolbarState().textStyle.fontSize;
    wheel();
    require(canvas->canvasStyleToolbarState().textStyle.fontSize > draftSize &&
                canvas->canvasToViewTransform() == camera,
            "an active text draft retains wheel input for its font size");

    require(palette->activateToolShortcut(Tool::Shape), "return to the shape tool");
    wheel(120, Qt::ControlModifier);
    require(canvas->zoom() > initialZoom &&
                QLineF(camera.inverted().map(anchor),
                       canvas->canvasToViewTransform().inverted().map(anchor))
                        .length() < 1e-6 &&
                canvas->canvasStyleToolbarState().shapeStyle.strokeWidth == width + 1.0,
            "modified wheel falls back to cursor-anchored zoom during shape annotation");

    require(palette->activateToolShortcut(Tool::Move), "return to editor pan mode");
    const auto beforePanZoom = canvas->zoom();
    wheel();
    require(canvas->zoom() > beforePanZoom, "plain wheel zooms when no annotation tool owns it");

    require(palette->activateToolShortcut(Tool::Angle), "activate editor angle for wheel input");
    canvas->fit();
    angle_wheel_host_test_support::exercise(
        *canvas, [&] { return editor.document()->runtime().serializeDocumentSession(); });
}
} // namespace

void runImageEditingOcrCopyShortcutTests() {
    using namespace snow_shot::presentation;
    const snow_shot::storage::ScreenshotShortcutSettings shortcuts;
    const snow_shot::storage::TextRecognitionSettings settings;
    const QString id = QStringLiteral("text_recognition_copy");
    const auto original = shortcuts.shortcuts(id);
    const auto formatting = settings.defaultFormatting();
    const auto punctuation = settings.defaultPunctuation();
    const auto restore = qScopeGuard([&] {
        shortcuts.setShortcuts(id, original);
        settings.setDefaultFormatting(formatting);
        settings.setDefaultPunctuation(punctuation);
    });
    const auto copyBinding = snow_shot::shortcuts::recordApplicationShortcut(
        PhysicalKeyEvent(QEvent::KeyPress, Qt::Key_D, Qt::ShiftModifier, QStringLiteral("D")));
    require(shortcuts.setShortcuts(id, {copyBinding}) &&
                settings.setDefaultFormatting(QStringLiteral("remove")) &&
                settings.setDefaultPunctuation(QStringLiteral("half")),
            "configure the shared copy shortcut and OCR transforms");
    DeferredOcr provider;
    ImageEditingServices services;
    services.providers = [&] { return ScreenshotPinnedRecognitionProviders{&provider}; };
    ImageEditingWindow window(services);
    window.present(source());
    auto* canvas = window.canvas();
    require(window.palette()->activateDrawingShortcut(QStringLiteral("shape")),
            "activate the shape tool");
    canvas->window()->activateWindow();
    canvas->setFocus();
    QApplication::processEvents();
    const auto press = [](QWidget* receiver) {
        for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
            PhysicalKeyEvent event(type, Qt::Key_D, Qt::ShiftModifier, QStringLiteral("D"));
            QApplication::sendEvent(receiver, &event);
        }
    };
    press(canvas);
    press(canvas);
    require(provider.pending.size() == 1 && window.recognition()->active() &&
                window.recognition()->mode() ==
                    ScreenshotRecognitionSessionController::Mode::Text &&
                window.palette()->activeToolForTests() == ScreenshotToolPalette::Tool::Ocr,
            "copy immediately selects the OCR tool and repeated copy joins the visible request");
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = window.document()->bounds().toAlignedRect();
    for (const QString& text : {QStringLiteral("Alpha！"), QStringLiteral("Beta")}) {
        ScreenshotOcrLine line;
        line.text = text;
        line.quad =
            QPolygonF(QRectF(-20, 15 + static_cast<qreal>(presentation->lines.size()), 5, 1));
        presentation->lines.append(line);
    }
    presentation->prepareForRendering();
    provider.complete(0, presentation);
    const auto expected = QStringLiteral("Alpha!Beta");
    auto* view = canvas->parentWidget()->findChild<ScreenshotRecognitionWindow*>();
    require(QApplication::clipboard()->text() == expected && view && view->isVisible() &&
                window.recognition()->active() &&
                window.palette()->activeToolForTests() == ScreenshotToolPalette::Tool::Ocr,
            "copy formats the full original and keeps the recognition view open");

    window.palette()->textEditRequested();
    const QPointer<QTextEdit> editor =
        canvas->parentWidget()->findChild<QTextEdit*>(QStringLiteral("screenshotOcrEditor"));
    require(editor && editor->isVisible(), "open the OCR draft");
    const QString draft = QStringLiteral("Draft only");
    window.recognition()->setTextDraft(draft);
    editor->selectAll();
    editor->setFocus();
    QApplication::processEvents();
    const auto sentinel = QStringLiteral("Previous clipboard");
    QApplication::clipboard()->setText(sentinel);
    press(editor);
    require(QApplication::clipboard()->text() == sentinel &&
                editor->toPlainText() == QStringLiteral("D"),
            "Shift+D types into the focused draft without triggering OCR copy");
    editor->selectAll();
    canvas->setFocus();
    press(canvas);
    require(QApplication::clipboard()->text() == expected && provider.pending.size() == 1 &&
                !window.recognition()->editing() && view->isVisible() &&
                (!editor || !editor->isVisible()) &&
                window.recognition()->textDraft() == QStringLiteral("D"),
            "copy leaves the draft for the original result and retains the draft text");
    window.recognition()->setShowOriginalImage(true);
    press(canvas);
    require(!window.recognition()->showOriginalImage() && view->isVisible(),
            "copy returns from the original image preview to the recognition result");

    require(window.document()->crop(ImageEditingDocument::CropAxis::Rows, 1, 3),
            "replace the OCR target");
    canvas->setFocus();
    press(canvas);
    require(provider.pending.size() == 2 &&
                provider.pending.last().request.image == window.document()->image(),
            "fresh editor OCR uses the cropped document state");
    QApplication::clipboard()->setText(sentinel);
    provider.complete(1, presentation);
    require(QApplication::clipboard()->text() == sentinel, "a newer clipboard write wins");
    require(window.document()->crop(ImageEditingDocument::CropAxis::Columns, 1, 3),
            "create an uncached target");
    press(canvas);
    require(provider.pending.size() == 3, "start OCR before replacing this target");
    require(window.document()->undo(), "leave the target with pending OCR");
    provider.complete(2, presentation);
    require(QApplication::clipboard()->text() == sentinel,
            "stale target completion cannot publish");
    press(canvas);
    require(provider.pending.size() == 3 && QApplication::clipboard()->text() == expected,
            "the restored target reuses its completed OCR");
    require(window.document()->redo(), "restore the target whose OCR was cancelled");
    QApplication::clipboard()->setText(sentinel);
    press(canvas);
    require(provider.pending.size() == 4,
            "restart the cancelled recognition on the restored target");
    provider.complete(3, {}, QStringLiteral("OCR failed"));
    require(QApplication::clipboard()->text() == sentinel,
            "recognition failures preserve the clipboard");
    press(canvas);
    require(provider.pending.size() == 5, "retry after failed recognition");
    provider.complete(4, std::make_shared<ScreenshotOcrPresentation>());
    require(QApplication::clipboard()->mimeData()->hasText() &&
                QApplication::clipboard()->text().isEmpty(),
            "successful empty editor OCR replaces the clipboard with empty text");
    window.shutdown();
#if SNOW_SHOT_ENABLE_TEXT_TRANSLATION
    auto translatedSource = source();
    translatedSource.recognition.text = ScreenshotOcrRecognitionResult{presentation};
    auto translation = std::make_shared<ScreenshotOcrPresentation>(*presentation);
    translation->setLineText(0, QStringLiteral("Translated line"));
    translatedSource.recognition.translatedText = translation;
    ImageEditingWindow translatedWindow;
    translatedWindow.present(std::move(translatedSource));
    translatedWindow.palette()->textTranslationRequested();
    auto* translatedSession = translatedWindow.recognition();
    require(translatedSession && translatedSession->translating(), "open the cached translation");
    auto* translatedCanvas = translatedWindow.canvas();
    translatedCanvas->window()->activateWindow();
    translatedCanvas->setFocus();
    QApplication::processEvents();
    press(translatedCanvas);
    require(translatedSession->active() && !translatedSession->translating() &&
                translatedWindow.palette()->activeToolForTests() ==
                    ScreenshotToolPalette::Tool::Ocr &&
                QApplication::clipboard()->text() == expected,
            "copy selects original OCR from a translated editor without a provider");
    translatedWindow.shutdown();
#endif
}

void runImageEditingEntryPointTests() {
    const int font = QFontDatabase::addApplicationFont(
        QStringLiteral(":/recording-test-fonts/SnowRecordingTestSans-Regular.ttf"));
    require(font >= 0, "editor entry fixtures load the bundled font");
    QApplication::setFont(QFont(QFontDatabase::applicationFontFamilies(font).first(), 12));
    verifySourceLoading(source());
    verifyScrollingSourceImport();
    annotationOptionShortcutReachesEditorCanvas();
}
void runImageEditingImportTests();
void runImageEditingLifetimeTests();
void runImageEditingCloseTests();
void runImageEditingSourceTests();
void runImageEditingSmartEraseTests();
void runImageEditingSaveTests();
void runImageEditingPinTests();
void runImageEditingSpreadsheetOpenTests();
void runImageEditingConversionAvailabilityTests();
void runImageEditingCanvasTests();
void runImageEditingCrosshairTests();
void runImageEditingCanvasPreferencesTests();
void runImageEditingDocumentTests();
void runImageEditingTranslationTests();
void runImageEditingBranchTests();
namespace {
void requireEditorToolbarStacking(const snow_shot::presentation::ImageEditingWindow& window) {
    const bool pinned = window.modal()->windowAlwaysOnTop();
    auto* toolbar = window.palette()->window();
    require(toolbar->isVisible() && toolbar->windowHandle() &&
                toolbar->windowFlags().testFlag(Qt::WindowStaysOnTopHint) == pinned &&
                toolbar->windowHandle()->flags().testFlag(Qt::WindowStaysOnTopHint) == pinned,
            "the toolbar widget and its live handle follow the editor pin");
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("windows")) {
        const auto hwnd = reinterpret_cast<HWND>(toolbar->internalWinId());
        const auto owner = reinterpret_cast<HWND>(window.canvas()->window()->internalWinId());
        const auto style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        require(((style & WS_EX_TOPMOST) != 0) == pinned && (style & WS_EX_LAYERED) != 0,
                "the native toolbar retains its stacking and layered rendering");
        HWND above = GetWindow(owner, GW_HWNDPREV);
        while (above && above != hwnd)
            above = GetWindow(above, GW_HWNDPREV);
        require(above == hwnd && GetWindow(hwnd, GW_OWNER) == owner,
                "the toolbar stays above its editor even while keyboard focus moves");
    }
#endif
}

void verifyCropSizeKeyboardFocus(const snow_shot::presentation::ImageEditingWindow& window,
                                 adqt::widgets::AdSlider* size) {
    auto* canvas = window.canvas();
    canvas->window()->activateWindow();
    canvas->setFocus();
    QApplication::processEvents();
    auto* toolbar = size->window()->windowHandle();
    require(canvas->hasFocus() && toolbar &&
                toolbar->flags().testFlag(Qt::WindowDoesNotAcceptFocus),
            "the floating toolbar initially leaves keyboard focus on the canvas");
    const auto sliderCenter = size->rect().center();
    mouse(size, QEvent::MouseButtonPress, sliderCenter, Qt::LeftButton, Qt::LeftButton);
    mouse(size, QEvent::MouseButtonRelease, sliderCenter, Qt::LeftButton, Qt::NoButton);
    QApplication::processEvents();
    require(QApplication::focusWidget() == size && QApplication::focusWindow() == toolbar &&
                !toolbar->flags().testFlag(Qt::WindowDoesNotAcceptFocus),
            "clicking the crop size slider gives it keyboard focus after release");
    requireEditorToolbarStacking(window);
    const int clickedSize = canvas->cropEffect().size;
    for (const auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
        QKeyEvent increase(type, Qt::Key_Right, Qt::NoModifier);
        QApplication::sendEvent(QApplication::focusWindow(), &increase);
    }
    require(canvas->cropEffect().size == clickedSize + 1,
            "arrow keys adjust the focused crop size by one pixel");
    size->clearFocus();
    awaitCondition(
        [&] {
            return canvas->hasFocus() && toolbar->flags().testFlag(Qt::WindowDoesNotAcceptFocus);
        },
        "leaving the slider restores canvas focus and the toolbar activation policy");
    requireEditorToolbarStacking(window);
}

void verifyCropToolbarAndPreferences() {
    using snow_shot::ImageCropEffect;
    using namespace snow_shot::presentation;
    using namespace adqt::widgets;
    using Style = ImageCropEffect::Style;
    auto& settings = snow_shot::storage::ApplicationStorage::instance().configuration();
    const auto key = QStringLiteral("image_editing/crop_effect");
    const auto saved = settings.value(key);
    const auto restore = qScopeGuard([&] { settings.setValue(key, saved); });
    require(
        settings.setValue(key, QJsonObject{{QStringLiteral("style"), 95},
                                           {QStringLiteral("size"), 101},
                                           {QStringLiteral("gap_color"), QStringLiteral("???")}}),
        "load invalid crop settings to verify defaults");
    const auto activate = [](ImageEditingWindow& window, const QString& name) {
        auto* item = window.palette()->mainPanel()->findChild<AdButton*>(name);
        require(item, "the crop action is present");
        item->click();
        QApplication::processEvents();
    };
    ImageEditingWindow window;
    auto original = source();
    original.image = QImage(120, 80, QImage::Format_RGB32);
    const QColor sampled(88, 137, 202);
    original.image.fill(sampled);
    original.canvasRect = QRectF(-20, 15, 60, 40);
    window.present(original);
    QApplication::processEvents();
    activate(window, QStringLiteral("imageEditingCropRows"));
    auto* palette = window.palette();
    auto* row = palette->stylePanel();
    require(row && palette->styleToolbarVisible() && !palette->activeTool(),
            "crop owns the secondary row without activating a drawing tool");
    auto* style = row->findChild<AdSelect*>(QStringLiteral("imageEditingCropStyle"));
    auto* icon = row->findChild<QLabel*>(QStringLiteral("imageEditingCropSizeIcon"));
    auto* size = row->findChild<AdSlider*>(QStringLiteral("imageEditingCropSizeSlider"));
    auto* picker = row->findChild<AdColorPicker*>(QStringLiteral("imageEditingCropGapColorPicker"));
    require(style && style->isVisible() && style->model()->rowCount() == 4 &&
                style->currentValue().toInt() == 0 && icon && icon->isVisible() && size &&
                size->minimum() == 3 && size->maximum() == 100 && size->value() == 10 && picker &&
                picker->alphaChannelEnabled() && picker->value().solidColor.alpha() == 0 &&
                window.canvas()->cropEffect() == ImageCropEffect{},
            "crop defaults use the select, pixel slider, icon and transparent stroke picker");
    const auto effectIcon = icons::renderTintedIconPixmap(
        icons::custom::outlined::CropEffectSize(), icon->pixmap().deviceIndependentSize().toSize(),
        icon->devicePixelRatioF(), styles::generateThemeColorScheme().map.colorText);
    require(!effectIcon.isNull() && icon->pixmap().toImage() == effectIcon.toImage(),
            "vertical crop shows the themed effect size icon");
    require(style->currentText() == QStringLiteral("No effect") && style->toolTip().isEmpty() &&
                style->lineEdit()->toolTip().isEmpty(),
            "crop style displays No effect without a control or selection tooltip");
    const auto sharedColor = settings.value(QStringLiteral("drawing/shared_tool_color"));
    require(style->focusPolicy() == Qt::StrongFocus && size->focusPolicy() == Qt::StrongFocus,
            "both crop controls participate in keyboard navigation");
    verifyCropSizeKeyboardFocus(window, size);
    picker->setPopupVisible(true);
    auto* sampler = qobject_cast<QAbstractButton*>(picker->previewContent());
    require(sampler, "the gap color editor exposes the existing canvas eyedropper");
    auto* clear =
        sampler->window()->findChild<QAbstractButton*>(QStringLiteral("ad-color-picker-clear"));
    require(clear && clear->isVisible(), "the gap color popup offers one-click transparency");
    picker->setValue(AdColorValue::solid(Qt::red));
    require(window.canvas()->cropEffect().gapColor == Qt::red, "the gap color starts opaque");
    clear->click();
    require(picker->value().isSolid() && picker->value().solidColor == Qt::transparent &&
                window.canvas()->cropEffect().gapColor == Qt::transparent &&
                settings.value(key).toObject().value(QStringLiteral("gap_color")).toString() ==
                    QColor(Qt::transparent).name(QColor::HexArgb),
            "clearing the gap color updates the picker, canvas and saved preference");
    sampler->click();
    const auto center = window.canvas()->canvasToViewTransform().map(original.canvasRect.center());
    awaitCondition(
        [&] {
            mouse(window.canvas(), QEvent::MouseMove, center, Qt::NoButton, Qt::NoButton);
            for (const auto* widget : QApplication::topLevelWidgets())
                if (widget->isVisible() &&
                    widget->objectName() == QStringLiteral("screenshotCanvasColorSamplerWindow"))
                    return true;
            return false;
        },
        "the gap eyedropper previews the canvas color");
    mouse(window.canvas(), QEvent::MouseButtonRelease, center, Qt::LeftButton, Qt::NoButton);
    require(window.canvas()->cropEffect().gapColor == sampled,
            "sampling changes the crop gap color");
    const ImageCropEffect chosen{Style::TornPaper, 32, QColor(193, 50, 72, 123)};
    style->setCurrentValue(static_cast<int>(chosen.style));
    size->setValue(chosen.size);
    picker->setValue(AdColorValue::solid(chosen.gapColor));
    SnowCanvasStyleToolbarState unrelated;
    unrelated.source = SnowCanvasStyleToolbarSource::Watermark;
    palette->setStyleToolbarState(unrelated);
    require(palette->styleToolbarVisible() && row->findChild<AdSelect*>() == style &&
                !palette->activeTool(),
            "a delayed canvas update cannot replace the crop row");
    activate(window, QStringLiteral("imageEditingCropColumns"));
    require(icon->pixmap().toImage() == effectIcon.toImage(),
            "horizontal crop keeps the same effect size icon");
    require(window.canvas()->cropEffect() == chosen && palette->styleToolbarVisible() &&
                size->isVisible() && size->accessibleDescription() == QStringLiteral("32 px") &&
                !window.document()->dirty() && !window.document()->runtime().canUndo() &&
                settings.value(QStringLiteral("drawing/shared_tool_color")) == sharedColor,
            "both axes share settings without affecting drawing colors or history");
    for (const auto& locale :
         {QStringLiteral("zh_CN"), QStringLiteral("zh_TW"), QStringLiteral("ru")}) {
        EditorCatalog catalog(locale);
        QApplication::processEvents();
        const auto& context = ScreenshotToolPalette::staticMetaObject;
        require(style->accessibleName() == catalog.text("Crop style", context) &&
                    style->toolTip().isEmpty() && style->lineEdit()->toolTip().isEmpty() &&
                    size->accessibleName() == catalog.text("Effect size", context) &&
                    style->model()->index(0, 0).data(AdSelect::DefaultLabelRole).toString() ==
                        catalog.text("No effect", context) &&
                    style->model()->index(2, 0).data(AdSelect::DefaultLabelRole).toString() ==
                        catalog.text("Torn Paper", context) &&
                    window.canvas()->cropEffect() == chosen,
                "the visible crop toolbar retranslates while retaining its values");
    }
    activate(window, QStringLiteral("imageEditingExpandRows"));
    require(!palette->styleToolbarVisible(), "expansion hides the crop toolbar");
    activate(window, QStringLiteral("imageEditingCropRows"));
    require(window.canvas()->cropEffect() == chosen && palette->styleToolbarVisible(),
            "returning to crop restores the selected style");
    ImageEditingWindow restored;
    restored.present(original);
    activate(restored, QStringLiteral("imageEditingCropColumns"));
    require(restored.canvas()->cropEffect() == chosen &&
                restored.palette()->stylePanel()->findChild<AdSelect*>()->currentValue().toInt() ==
                    static_cast<int>(chosen.style),
            "a new editor remembers the shared crop settings");
    auto* canvas = restored.canvas();
    auto* controls = restored.palette()->stylePanel();
    auto* otherSize =
        palette->stylePanel()->findChild<AdSlider*>(QStringLiteral("imageEditingCropSizeSlider"));
    require(otherSize, "the first editor has a separate size control");
    otherSize->setValue(19);
    controls->findChild<AdSelect*>()->setCurrentValue(static_cast<int>(Style::Sawtooth));
    require(snow_shot::storage::ImageEditingSettings{}.cropEffect() ==
                    ImageCropEffect{Style::Sawtooth, 19, chosen.gapColor} &&
                window.canvas()->cropEffect().style == chosen.style &&
                restored.canvas()->cropEffect().size == chosen.size,
            "concurrent editors merge only changed fields while retaining independent controls");
    window.shutdown();
    const auto view = canvas->canvasToViewTransform();
    const auto from = view.map(original.canvasRect.center());
    const auto pastLeft = view.map(original.canvasRect.topLeft() - QPointF(10, 0));
    mouse(canvas, QEvent::MouseButtonPress, from, Qt::LeftButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseMove, pastLeft, Qt::NoButton, Qt::LeftButton);
    mouse(canvas, QEvent::MouseButtonRelease, pastLeft, Qt::LeftButton, Qt::NoButton);
    awaitCondition([&] { return restored.document()->image().size() == QSize(60, 80); },
                   "a reverse crop extending past the boundary commits through the editor");
    const auto& result = restored.document()->image();
    require(result.pixelColor(0, 20).alpha() == chosen.gapColor.alpha() &&
                result.pixelColor(59, 20) == sampled && restored.document()->runtime().canUndo(),
            "the worker applies the selected translucent effect only to the retained cut edge");
    restored.shutdown();
}

void verifyExpansionToolbarAndHistory() {
    using namespace snow_shot::presentation;
    ImageEditingWindow window;
    const auto original = source();
    window.present(original);
    QApplication::processEvents();
    auto* panel = window.palette()->mainPanel();
    const auto button = [panel](const QString& name) {
        return panel->findChild<adqt::widgets::AdButton*>(name);
    };
    auto* crop = button(QStringLiteral("imageEditingCropColumns"));
    auto* rows = button(QStringLiteral("imageEditingExpandRows"));
    auto* columns = button(QStringLiteral("imageEditingExpandColumns"));
    require(crop && rows && columns && crop->isVisible() && rows->isVisible() &&
                columns->isVisible(),
            "both expansions are separate, visible main toolbar buttons");
    const auto geometry = [panel](const auto* item) {
        return QRect(item->mapTo(panel, QPoint{}), item->size());
    };
    const auto gap = geometry(rows).left() - geometry(crop).right();
    require(gap > 0 && geometry(columns).left() - geometry(rows).right() == gap &&
                geometry(rows).y() == geometry(crop).y() &&
                geometry(columns).y() == geometry(crop).y(),
            "vertical and horizontal expansion follow horizontal crop with standard spacing");
    adqt::icons::IconRenderRequest iconRequest;
    iconRequest.logicalSize = QSize(16, 16);
    const auto rowIcon = adqt::icons::renderIconPixmap(rows->iconRef(), iconRequest).toImage();
    const auto columnIcon =
        adqt::icons::renderIconPixmap(columns->iconRef(), iconRequest).toImage();
    require(rows->text().isEmpty() && columns->text().isEmpty() && !rowIcon.isNull() &&
                !columnIcon.isNull() && rowIcon != columnIcon,
            "the outlined row and column icons render distinctly at toolbar size");

    {
        EditorCatalog catalog(QStringLiteral("zh_TW"));
        QApplication::processEvents();
        const auto& context = ScreenshotToolPalette::staticMetaObject;
        require(rows->accessibleName() == catalog.text("Vertical expansion", context) &&
                    columns->accessibleName() == catalog.text("Horizontal expansion", context),
                "expansion accessible names update on a live language change");
    }
    QApplication::processEvents();

    auto* canvas = window.canvas();
    auto* document = window.document();
    PreviewLayoutObserver observer;
    auto* toolbar = canvas->findChild<QWidget*>(QStringLiteral("imageEditingCanvasToolbar"));
    require(toolbar, "strip tools share the canvas with the transform bar");
    toolbar->installEventFilter(&observer);
    window.palette()->window()->installEventFilter(&observer);
    const auto dragPoint = [&](QPointF pixel) {
        return canvas->canvasToViewTransform().map(original.canvasRect.topLeft() +
                                                   QPointF(pixel.x() / 2, pixel.y() / 2));
    };
    rows->click();
    require(canvas->mode() == ImageEditingMode::ExpandRows && rows->isChecked() &&
                !columns->isChecked(),
            "vertical expansion selects its own exclusive mode");
    for (const bool vertical : {true, false}) {
        if (!vertical)
            columns->click();
        require(canvas->mode() == (vertical ? ImageEditingMode::ExpandRows
                                            : ImageEditingMode::ExpandColumns) &&
                    rows->isChecked() == vertical && columns->isChecked() != vertical,
                "switching axes clears the previous checked button");
        const QPointF start = dragPoint(vertical ? QPointF(7.8, 7.8) : QPointF(4.8, 4.8));
        const QPointF end = dragPoint(vertical ? QPointF(7.8, -50) : QPointF(50, 4.8));
        const auto pointAt = [vertical](int axis) {
            return vertical ? QPoint(2, axis) : QPoint(axis, 2);
        };
        const int anchor = vertical ? 8 : 5;
        const int length = vertical ? 8 : 7;
        const auto topLeft = dragPoint({0, 0});
        mouse(canvas, QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
        mouse(canvas, QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
        require(document->image() == original.image && !document->runtime().canUndo(),
                "expansion preview does not modify the image");
        mouse(canvas, QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
        const QSize expandedSize =
            original.image.size() + (vertical ? QSize(0, length) : QSize(length, 0));
        awaitCondition([&] { return document->image().size() == expandedSize; },
                       "expansion release commits the clamped selection");
        require(dragPoint({0, 0}) == topLeft &&
                    document->bounds().topLeft() == original.canvasRect.topLeft() &&
                    document->image().pixel(pointAt(anchor - 1)) ==
                        original.image.pixel(pointAt(anchor - 1)) &&
                    document->image().pixel(pointAt(anchor)) ==
                        original.image.pixel(vertical ? QPoint(7, 7) : QPoint(4, 4)) &&
                    document->image().pixel(pointAt(anchor + length)) ==
                        original.image.pixel(pointAt(anchor)),
                "expansion starts at the mouse-down boundary and preserves the sampled alpha");
        const auto edited = document->image();
        const snow_shot::storage::ScreenshotShortcutSettings settings;
        const auto previous = settings.shortcuts(QStringLiteral("undo"));
        const auto restore =
            qScopeGuard([&] { settings.setShortcuts(QStringLiteral("undo"), previous); });
        require(settings.setShortcuts(QStringLiteral("undo"), {}), "disable image Undo");
        const auto history = canvas->historyRequested;
        int unexpected = 0;
        canvas->historyRequested = [&](bool) {
            ++unexpected;
            return true;
        };
        for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
            QKeyEvent oldUndo(type, Qt::Key_Y, Qt::ControlModifier, 0x2c, 6, 0);
            QApplication::sendEvent(canvas, &oldUndo);
        }
        canvas->historyRequested = history;
        require(!unexpected && document->image() == edited,
                "clearing Undo must disable its physical shortcut on the canvas");
        require(settings.setShortcuts(QStringLiteral("undo"), {QStringLiteral("Ctrl+F10")}),
                "remap image Undo");
        for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
            PhysicalKeyEvent undo(type, Qt::Key_F10, Qt::ControlModifier);
            QApplication::sendEvent(canvas, &undo);
        }
        awaitCondition([&] { return document->image() == original.image; },
                       "one keyboard undo restores the original raster");
        SnowCanvasWidget& sharedCanvas = *canvas;
        if (vertical)
            window.palette()->redoRequested();
        else
            require(sharedCanvas.redo(), "shared canvas redo uses the strip history path");
        awaitCondition([&] { return document->image() == edited; },
                       "redo restores the inserted band");
        require(sharedCanvas.undo(), "shared canvas undo uses the same strip history path");
        awaitCondition([&] { return document->image() == original.image; },
                       "canvas undo restores the original raster");
        require(observer.steady(), "expansion and raster history leave both toolbars steady");
    }
    window.shutdown();
}

void verifyToolbarPinAfterRecreation(snow_shot::presentation::ImageEditingWindow& window) {
    auto* toolbar = qobject_cast<ScreenshotFloatingToolPaletteWindow*>(window.palette()->window());
    require(toolbar && !window.modal()->windowAlwaysOnTop(),
            "recreate the floating toolbar while the editor is unpinned");
    toolbar->releaseNativeSurface();
    require(!toolbar->internalWinId(), "the old toolbar surface was released");
    toolbar->restoreNativeSurface();
    toolbar->show();
    const WId id = toolbar->internalWinId();
    requireEditorToolbarStacking(window);
    requireWindowPin(window.modal(), false, require)->click();
    requireWindowPin(window.modal(), true, require);
    requireEditorToolbarStacking(window);
    auto* crop =
        toolbar->findChild<adqt::widgets::AdButton*>(QStringLiteral("imageEditingCropRows"));
    require(crop, "the editor exposes the row crop tool");
    crop->click();
    QApplication::processEvents();
    auto* size =
        toolbar->findChild<adqt::widgets::AdSlider*>(QStringLiteral("imageEditingCropSizeSlider"));
    require(size && size->isVisible(), "the crop size slider is visible");
    const auto initialSize = size->value();
    verifyCropSizeKeyboardFocus(window, size);
    size->setValue(initialSize);
    require(toolbar->internalWinId() == id, "pinning and editing preserve the live toolbar");
}

void verifyIndependentEditorPins() {
    using namespace snow_shot::presentation;
    using Window = snow_shot::storage::ToolWindowKind;
    const snow_shot::storage::WindowMemorySettings settings;
    ImageEditingWindow first;
    ImageEditingWindow second;
    first.present(source());
    second.present(source());
    auto* toolbar = first.palette()->window();
    const WId toolbarId = toolbar->winId();
    const auto toolbarGeometry = toolbar->geometry();
    requireWindowPin(first.modal(), true, require)->click();
    requireWindowPin(first.modal(), false, require);
    require(!toolbar->windowFlags().testFlag(Qt::WindowStaysOnTopHint) &&
                toolbar->winId() == toolbarId && toolbar->geometry() == toolbarGeometry &&
                toolbar->isVisible(),
            "unpinning keeps the floating toolbar visible and in place");
    requireWindowPin(second.modal(), true, require);
    require(second.palette()->window()->windowFlags().testFlag(Qt::WindowStaysOnTopHint),
            "the other editor's toolbar stays pinned");
    require(!settings.alwaysOnTop(Window::ImageEditing) &&
                settings.alwaysOnTop(Window::ImageStitching) &&
                settings.alwaysOnTop(Window::ImageSplitting) &&
                settings.alwaysOnTop(Window::ImageCompression),
            "a pin click immediately updates only the editor default");
    second.shutdown();
    ImageEditingWindow third;
    third.present(source());
    require(!third.palette()->window()->windowFlags().testFlag(Qt::WindowStaysOnTopHint),
            "a toolbar opens in the restored stacking state");
    verifyToolbarPinAfterRecreation(third);
    requireWindowPin(first.modal(), false, require);
    first.shutdown();
    third.shutdown();
    require(settings.alwaysOnTop(Window::ImageEditing),
            "the last click wins even when an older editor closes later");
}

#ifdef Q_OS_WIN
void verifyEditorPinCommands() {
    using namespace snow_shot::presentation;
    using namespace snow_shot::platform::windows;
    ImageEditingWindow editor;
    editor.present(source());
    QApplication::processEvents();
    auto* modal = editor.modal();
    requireWindowPin(modal, true, require);
    auto target = modal->contentWidget()->window()->winId();
    {
        QWidget dialog(modal->contentWidget()->window(), Qt::Dialog);
        require(!toggleLocalWindowAlwaysOnTop(dialog.winId()).has_value(),
                "an owned dialog does not change the editor preference");
        requireWindowPin(modal, true, require);
    }
    // Neither command should need the native read/write callbacks for a local window.
    const WindowAlwaysOnTopAccess access{
        .cursorPosition = [] { return QPoint(10, 10); },
        .windowAt = [&](const QPoint&) { return target; },
        .rootWindow = [](WId id) { return id; },
        .eligible = [](WId) { return true; },
    };
    require(toggleWindowUnderCursorAlwaysOnTop(access, &toggleLocalWindowAlwaysOnTop) ==
                WindowAlwaysOnTopResult::ChangeRequested,
            "the global shortcut toggles the editor through its modal");
    requireWindowPin(modal, false, require);
    ImageEditingWindow another;
    another.present(source());
    requireWindowPin(another.modal(), false, require);

    target = editor.palette()->window()->winId();
    require(
        toggleWindowAtPointAlwaysOnTop(access, QPoint(20, 20), 0, &toggleLocalWindowAlwaysOnTop) ==
            WindowAlwaysOnTopResult::ChangeRequested,
        "the radial menu over the floating toolbar toggles its editor");
    requireWindowPin(modal, true, require);
    requireWindowPin(another.modal(), false, require);
    another.shutdown();
    editor.shutdown();
    require(snow_shot::storage::WindowMemorySettings{}.alwaysOnTop(
                snow_shot::storage::ToolWindowKind::ImageEditing),
            "the radial menu change persists after both editors close");
}
#endif
} // namespace

void runImageEditingTests() {
    using namespace snow_shot::presentation;
    using Axis = ImageEditingDocument::CropAxis;
    const int font = QFontDatabase::addApplicationFont(
        QStringLiteral(":/recording-test-fonts/SnowRecordingTestSans-Regular.ttf"));
    require(font >= 0, "editor fixtures load the bundled font");
    QApplication::setFont(QFont(QFontDatabase::applicationFontFamilies(font).first(), 12));
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-strip-tools-only"))) {
        verifyCropToolbarAndPreferences();
        verifyExpansionToolbarAndHistory();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-style-only"))) {
        verifySharedAnnotationStyles();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-wheel-only"))) {
        verifyAnnotationWheelRouting();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-import-only"))) {
        runImageEditingImportTests();
        return;
    }
    if (QApplication::arguments().contains(
            QStringLiteral("--image-editing-text-annotations-only"))) {
        ImageEditingSource original;
        original.image = QImage(80, 60, QImage::Format_ARGB32_Premultiplied);
        original.image.fill(Qt::white);
        original.canvasRect = QRectF(100, 200, 80, 60);
        SnowCanvasRuntime drawing;
        require(
            !drawing
                 .applyAnnotationTransaction(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[115,215,10,10],"style":{"fill":[0,0,255,255],"stroke":[0,0,0,0]}}]})")
                 .isEmpty(),
            "create ordinary drawing content for quick annotation import");
        original.canvasSession = drawing.serializeDocumentSession();
        QPainterPath highlight;
        highlight.addRect(QRectF(105, 205, 40, 30));
        original.textAnnotations.items.append({highlight, QColor(255, 0, 0, 128), true});
        original.textAnnotations.bounds = highlight.boundingRect();
        const auto expected = renderScreenshotTextAnnotations(original.image, original.canvasRect,
                                                              original.textAnnotations);
        ImageEditingWindow window;
        bool loaded = false;
        QObject::connect(&window, &ImageEditingWindow::loaded, &window, [&](bool success) {
            require(success, "quick text annotation import completes successfully");
            loaded = true;
        });
        window.present(original);
        awaitCondition([&] { return loaded; }, "wait for the asynchronous text annotation bake");
        require(window.document()->image() == expected &&
                    original.image.pixelColor(12, 12) == QColor(Qt::white),
                "quick annotations bake into an owned editing base exactly once");
        const auto snapshot = window.document()->snapshot();
        require(snapshot.textAnnotations.empty() &&
                    window.document()->runtime().hasDocumentContent(),
                "import consumes quick annotation metadata while preserving ordinary drawing");
        QImage output;
        ScreenshotExportArtifact artifact(imageEditingExportSource(snapshot));
        require(artifact.requestImage(&window,
                                      [&](ScreenshotExportImageResult result) {
                                          require(result.succeeded(),
                                                  "export the imported text annotation image");
                                          output = std::move(result.image);
                                      }),
                "schedule an image-editor export after text mark transfer");
        awaitCondition([&] { return !output.isNull(); }, "complete imported text mark export");
        require(output.pixelColor(12, 12) == expected.pixelColor(12, 12) &&
                    output.pixelColor(20, 20) == QColor(Qt::blue),
                "editor export preserves text marks without duplicate alpha below ordinary shapes");
        window.shutdown();

        auto cropped = original;
        cropped.canvasSession.clear();
        cropped.resultStyle = ScreenshotResultStyle{};
        cropped.resultStyle->cornerRadius = 30;
        const auto rounded = ScreenshotResultCompositor::compose(expected, *cropped.resultStyle);
        const auto expectedCrop = rounded.copy(QRect(0, 0, 70, 50));
        require(expectedCrop.pixelColor(5, 5).alpha() == 0,
                "the rounded text annotation fixture has a transparent selected corner");
        restrictImageEditingSource(cropped, original.canvasRect.adjusted(0, 0, -10, -10));
        loaded = false;
        ImageEditingWindow croppedWindow;
        QObject::connect(&croppedWindow, &ImageEditingWindow::loaded, &croppedWindow,
                         [&](bool success) {
                             require(success, "cropped rounded text annotation import succeeds");
                             loaded = true;
                         });
        croppedWindow.present(cropped);
        awaitCondition([&] { return loaded; }, "complete cropped rounded text annotation import");
        require(croppedWindow.document()->image() == expectedCrop,
                "text annotation import preserves rounded alpha and paints each mark once");
        require(cropped.textAnnotations.empty() && !cropped.resultStyle &&
                    cropped.samplingSources.size() == 1 &&
                    cropped.samplingSources.front().image == original.image,
                "cropping consumes marks before the appearance and retains pristine donors");
        croppedWindow.shutdown();

        snow_shot::storage::PinnedWindowRecord record;
        record.sourceKind = snow_shot::storage::PinnedWindowSourceKind::ClipboardText;
        record.originalText = QStringLiteral("Preserved source text");
        record.firstCreationTextDpi = 1.5;
        const auto preparation = captureScreenshotPinnedTextPreparation();
        ScreenshotClipboardOriginalContent content;
        content.text = record.originalText;
        const auto rendered =
            prepareScreenshotPinnedText(content, record.firstCreationTextDpi, preparation);
        require(rendered && rendered->formattedDocument,
                "prepare the closed formatted pin annotation fixture");
        ScreenshotTextAnnotationDocument annotations;
        annotations.bindSource(
            ScreenshotTextAnnotationSource::Formatted,
            screenshotFormattedTextAnnotationFingerprint(*rendered->formattedDocument));
        ScreenshotTextAnnotationStyle style;
        style.color = QColor(30, 180, 60, 150);
        require(annotations.toggle({{0, 0, 9}}, ScreenshotTextAnnotationTool::Highlight, style),
                "annotate the persisted formatted text source");
        record.textAnnotations = annotations.serialize();
        record.canvasSession = original.canvasSession;
        record.canvasSourceRect = record.contentCanvasRect =
            QRectF(QPointF(100, 200), rendered->image.size());
        record.initialWindowSize = rendered->image.size();
        record.nativeGeometry = QRect(QPoint(), rendered->image.size());
        auto restored = readImageEditingPinned(record, preparation);
        require(restored.error.isEmpty() && restored.textAnnotations.empty() &&
                    restored.canvasSession.isEmpty() && restored.flattened,
                "closed-pin import bakes quick marks and drawing into the shared rendered base");
        QTransform toCanvas;
        toCanvas.translate(100, 200);
        const auto marks = screenshotFormattedTextAnnotationSnapshot(
            annotations, *rendered->formattedDocument, QTransform::fromScale(1.5, 1.5) * toCanvas);
        ScreenshotPinnedViewportExportSource expectedSource{
            {original.canvasSession, original.canvasFont},
            ScreenshotResultCompositor::normalizeImage(rendered->image),
            record.contentCanvasRect,
            rendered->image.size(),
            {},
            {}};
        expectedSource.textAnnotations = marks;
        const auto expectedStored = renderScreenshotPinnedViewport(expectedSource);
        loaded = false;
        ImageEditingWindow storedWindow;
        QObject::connect(&storedWindow, &ImageEditingWindow::loaded, &storedWindow,
                         [&](bool success) {
                             require(success, "stored pin text annotation import succeeds");
                             loaded = true;
                         });
        storedWindow.present(restored);
        awaitCondition([&] { return loaded; }, "complete closed pin annotation import");
        require(storedWindow.document()->image() == expectedStored &&
                    !storedWindow.document()->runtime().hasDocumentContent() &&
                    record.originalText == QStringLiteral("Preserved source text"),
                "closed-pin marks survive editing transfer while source text remains unchanged");
        storedWindow.shutdown();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--open-with-only"))) {
        verifyOpenInAnotherApp();
        verifyOpenInAnotherAppPreparationError();
        verifyOpenInAnotherAppShutdown();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-pin-only"))) {
        runImageEditingPinTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-history-only"))) {
        verifyRecognitionHistoryShortcuts();
        return;
    }
    if (QApplication::arguments().contains(
            QStringLiteral("--image-editing-automatic-selection-only"))) {
        canvas_automatic_selection_test::exercise([](auto verify) {
            ImageEditingWindow window;
            window.present(source());
            window.canvas()->setMode(ImageEditingCanvas::Mode::Draw);
            verify(*window.canvas());
            require(snow_shot::storage::DrawingSettings().setAutomaticSelectionExcludedTools({}),
                    "enable automatic selection for every image-editor drawing tool");
            // Reload without another settings notification to exercise retained runtime policy.
            window.present(source());
            window.canvas()->setMode(ImageEditingCanvas::Mode::Draw);
            auto& canvas = *window.canvas();
            require(canvas.setCanvasTool(SnowCanvasTool::Shape), "activate shape after reload");
            canvas_automatic_selection_test::mouse(canvas, QEvent::MouseButtonPress, {60, 60},
                                                   Qt::LeftButton, Qt::LeftButton);
            canvas_automatic_selection_test::mouse(canvas, QEvent::MouseMove, {160, 120},
                                                   Qt::NoButton, Qt::LeftButton);
            canvas_automatic_selection_test::mouse(canvas, QEvent::MouseButtonRelease, {160, 120},
                                                   Qt::LeftButton, Qt::NoButton);
            require(window.document()->runtime().selectedElementIds().size() == 1,
                    "document reload preserves the image-editor automatic selection preference");
            require(canvas.undo(), "remove the reloaded document's test shape");
            window.shutdown();
        });
        return;
    }
    if (QApplication::arguments().contains(
            QStringLiteral("--image-editing-canvas-preferences-only"))) {
        runImageEditingCanvasPreferencesTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-translation-only"))) {
        runImageEditingTranslationTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-branch-only"))) {
        runImageEditingBranchTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-crosshair-only"))) {
        runImageEditingCrosshairTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-canvas-only"))) {
        runImageEditingCanvasTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-document-only"))) {
        runImageEditingDocumentTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-save-only"))) {
        runImageEditingSaveTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--spreadsheet-open-only"))) {
        runImageEditingSpreadsheetOpenTests();
        return;
    }
    if (QApplication::arguments().contains(
            QStringLiteral("--image-editing-conversion-availability-only"))) {
        runImageEditingConversionAvailabilityTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-close-only"))) {
        runImageEditingCloseTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-source-only"))) {
        runImageEditingSourceTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-smart-erase-only"))) {
        runImageEditingSmartEraseTests();
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-lifetime-only"))) {
        runImageEditingLifetimeTests();
        return;
    }
    if (QApplication::arguments().contains(
            QStringLiteral("--image-editing-recognition-feedback-only"))) {
        verifyRecognitionFeedback(source());
        verifyRecognitionOverlayViewport();
        return;
    }
    const bool nativeToolbar =
        QApplication::arguments().contains(QStringLiteral("--image-editing-toolbar-native-only"));
    if (nativeToolbar ||
        QApplication::arguments().contains(QStringLiteral("--image-editing-toolbar-only"))) {
        // Match main.cpp: isolating alien siblings exposes native-child destruction
        // when the modal reparents its preview during initial presentation.
        const auto nativeSiblings = Qt::AA_DontCreateNativeWidgetSiblings;
        const bool previousNativeSiblings = QCoreApplication::testAttribute(nativeSiblings);
        QCoreApplication::setAttribute(nativeSiblings);
        const auto restoreNativeSiblings = qScopeGuard(
            [&] { QCoreApplication::setAttribute(nativeSiblings, previousNativeSiblings); });
        const auto requireEditorOpen = [](const ImageEditingWindow& editor) {
            auto* surface = editor.canvas()->window();
            require(surface->isVisible() && surface->windowHandle() &&
                        surface->windowHandle()->isVisible(),
                    "the image editor surface opens immediately");
#if defined(Q_OS_WIN)
            if (QGuiApplication::platformName() == QStringLiteral("windows")) {
                const auto hwnd = reinterpret_cast<HWND>(surface->winId());
                require(IsWindow(hwnd) && IsWindowVisible(hwnd),
                        "the native image editor surface is visible when its toolbar opens");
            }
#endif
            auto* toolbar = editor.palette()->window();
            if (editor.document()->image().isNull()) {
                require(!toolbar->isVisible(),
                        "editing controls stay hidden until the first image loads");
                return;
            }
            require(toolbar->isVisible() && editor.palette()->mainPanel()->isVisible() &&
                        toolbar->windowHandle() && toolbar->windowHandle()->isVisible(),
                    "main editing toolbar opens immediately without a resize or user interaction");
        };
        {
            ImageEditingWindow loading;
            std::function<void(QImage)> deliver;
            bool loaded = false;
            QObject::connect(&loading, &ImageEditingWindow::loaded, &loading,
                             [&](bool success) { loaded = success; });
            loading.presentSource(ScreenshotExportSource::fromImageLoader(
                [&](QObject*, std::function<void(QImage)> callback) {
                    deliver = std::move(callback);
                    return true;
                }));
            requireEditorOpen(loading);
            awaitCondition([&] { return bool(deliver); }, "fresh editor starts loading");
            requireEditorOpen(loading);
            auto* message = statusMessage(loading);
            require(message, "fresh editor shows loading feedback");
            QPointer<QWidget> loadingNotice = message->noticeWidget();
            std::exchange(deliver, {})(source().image);
            awaitCondition([&] { return loaded; }, "fresh editor finishes loading");
            requireEditorOpen(loading);
            awaitCondition([&] { return !loadingNotice; }, "loading feedback finishes closing");
            requireEditorOpen(loading);
            loading.shutdown();
        }
        ImageEditingWindow window;
        window.present(source());
        requireEditorOpen(window);
        QApplication::processEvents();
        if (nativeToolbar) {
            std::function<void(QImage)> deliver;
            bool loaded = false;
            QObject::connect(&window, &ImageEditingWindow::loaded, &window,
                             [&](bool success) { loaded = success; });
            window.presentSource(ScreenshotExportSource::fromImageLoader(
                [&](QObject*, std::function<void(QImage)> callback) {
                    deliver = std::move(callback);
                    return true;
                }));
            awaitCondition([&] { return bool(deliver); }, "native source starts loading");
            std::exchange(deliver, {})(source().image);
            awaitCondition([&] { return loaded; }, "native source finishes loading");
            QApplication::processEvents();
#if defined(Q_OS_WIN)
            auto* toolbar = window.palette()->window();
            const auto hwnd = reinterpret_cast<HWND>(toolbar->winId());
            require(IsWindow(hwnd) && IsWindowVisible(hwnd),
                    "the native editing toolbar survives presentation and remains visible");
            require(GetWindow(hwnd, GW_OWNER) ==
                        reinterpret_cast<HWND>(window.canvas()->window()->winId()),
                    "the native editing toolbar belongs to the visible editor");
            auto* editor = window.canvas()->window();
            const auto editorHwnd = reinterpret_cast<HWND>(editor->winId());
            for (const bool resize : {false, true}) {
                SendMessageW(editorHwnd, WM_ENTERSIZEMOVE, 0, 0);
                require(!toolbar->isVisible() && !IsWindowVisible(hwnd),
                        "native move/resize entry hides the editing toolbar");
                if (resize)
                    editor->resize(editor->size() - QSize(10, 20));
                else
                    editor->move(editor->pos() + QPoint(10, 10));
                window.palette()->setActiveTool(resize ? ScreenshotToolPalette::Tool::Text
                                                       : ScreenshotToolPalette::Tool::Shape);
                QApplication::processEvents();
                require(!toolbar->isVisible() && !IsWindowVisible(hwnd),
                        "native geometry and layout updates cannot reveal the toolbar mid-drag");
                SendMessageW(editorHwnd, WM_EXITSIZEMOVE, 0, 0);
                require(toolbar->isVisible() && IsWindowVisible(hwnd),
                        "native move/resize exit restores the editing toolbar");
            }
#endif
            requireEditorOpen(window);
            requireWindowPin(window.modal(), true, require)->click();
            verifyToolbarPinAfterRecreation(window);
            window.shutdown();
            return;
        }
        verifyEditingToolbar(window);
        sendWindowInteraction(window, true);
        window.shutdown();
        sendWindowInteraction(window, false);
        require(!window.palette()->window()->isVisible(),
                "finishing an interaction cannot restore a closed editor's toolbar");

        QPointer<QWidget> loadingToolbar;
        {
            ImageEditingWindow loading;
            loading.presentSource(ScreenshotExportSource::fromImageLoader(
                [](QObject*, std::function<void(QImage)>) { return true; }));
            loadingToolbar = loading.palette()->window();
            requireEditorOpen(loading);
            loading.shutdown();
        }
        require(!loadingToolbar, "closing the editor releases its independent toolbar");
        return;
    }
    if (QApplication::arguments().contains(QStringLiteral("--image-editing-transforms-only"))) {
        verifyCanvasToolbar(source());
        verifyAngleControl();
        verifyRotatedRecognition();
        verifyQueuedTransforms();
        verifyTiltDuringAutoFilterDetection();
        verifyTransformsDuringAutoFilterDetection();
        return;
    }
    verifyLinearPreviewScaling();
    verifyCropMeasurementColor();
    if (QApplication::arguments().contains(QStringLiteral("--crop-measurement-color-only")))
        return;
    verifyIndependentEditorPins();
#ifdef Q_OS_WIN
    verifyEditorPinCommands();
#endif
    const auto original = source();
    verifyCanvasToolbar(original);
    verifyAngleControl();
    verifyRotatedRecognition();
    verifyQueuedTransforms();
    verifyTiltDuringAutoFilterDetection();
    verifyTransformsDuringAutoFilterDetection();
    verifyRasterUndoEndsPan();
    verifyLoadingFeedback(original);
    verifyRecognitionFeedback(original);
    verifyRecognitionOverlayViewport();
    verifySourceLoading(original);
    verifyScrollingSourceImport();
    ImageEditingDocument document;
    require(document.load(original), "load independent document");
    require(!document.dirty(), "initial document is saved");
    const auto initial = document.checkpoint();
    require(!document.crop(Axis::Rows, 2, 2), "empty range rejected");
    require(!document.crop(Axis::Rows, -100, 100), "whole image rejected");
    require(document.checkpoint() == initial, "invalid crop leaves history unchanged");
    require(document.crop(Axis::Rows, 6, 2), "reversed row crop");
    require(document.image().size() == QSize(12, 6), "remove exact row extent");
    require(document.bounds() == QRectF(-20, 15, 6, 3), "origin and pixel mapping unchanged");
    for (int y = 0; y < 6; ++y)
        for (int x = 0; x < 12; ++x)
            require(document.image().pixel(x, y) == original.image.pixel(x, y < 2 ? y : y + 4),
                    "exact crop colors and alpha");
    require(document.dirty(), "crop dirty");
    const auto cropped = document.checkpoint();
    document.markExported(cropped);
    require(!document.dirty(), "successful export saves that checkpoint");
    require(document.crop(Axis::Columns, 3, 8), "column crop");
    require(document.image().size() == QSize(7, 6), "column dimensions");
    document.markExported(cropped);
    require(document.dirty(), "late export does not save later edits");
    require(document.undo() && document.checkpoint() == cropped,
            "column undo restores saved state");
    require(document.undo() && document.image() == original.image, "row undo restores exact image");
    require(document.checkpoint() == initial, "history counters do not mark content dirty");
    require(document.redo() && document.redo(), "crop redo chain");
    require(document.undo() && document.crop(Axis::Columns, 1, 2), "new branch");
    require(!document.redo(), "abandoned redo removed");
    require(original.image.size() == QSize(12, 10), "source remains unchanged");

    {
        auto transparent = original;
        transparent.image.fill(Qt::transparent);
        ImageEditingWindow preview;
        preview.present(transparent);
        QApplication::processEvents();
        auto* surface = preview.canvas()->parentWidget();
        const QPoint probe = preview.canvas()->rect().center();
        const auto previewPixel = [&](QPoint position) {
            const auto pixels = surface->grab().toImage();
            return pixels.pixelColor((QPointF(position) * pixels.devicePixelRatio()).toPoint());
        };
        const auto first = previewPixel(probe), second = previewPixel(probe + QPoint(10, 0));
        require(first != second && first.alpha() == 255 && second.alpha() == 255,
                "transparent pixels show the preview checkerboard");
        const auto requireCheckerboardAtEdges = [&] {
            const auto pixels = surface->grab().toImage();
            const auto colorAt = [&](QPoint position) {
                return pixels.pixelColor((QPointF(position) * pixels.devicePixelRatio()).toPoint());
            };
            for (const QPoint edge :
                 {QPoint(0, 0), QPoint(surface->width() - 11, 0), QPoint(0, surface->height() - 1),
                  QPoint(surface->width() - 11, surface->height() - 1)}) {
                const auto color = colorAt(edge);
                const auto alternate = colorAt(edge + QPoint(10, 0));
                require(color != alternate && color.alpha() == 255 && alternate.alpha() == 255,
                        "checkerboard covers every preview edge without a gray surround");
                require(color != colorAt(edge + QPoint(0, edge.y() == 0 ? 10 : -10)),
                        "preview edge checkerboard alternates vertically");
            }
        };
        requireCheckerboardAtEdges();
        preview.canvas()->actualSize();
        mouse(preview.canvas(), QEvent::MouseButtonPress, {100, 100}, Qt::MiddleButton,
              Qt::MiddleButton);
        mouse(preview.canvas(), QEvent::MouseMove, {132, 116}, Qt::NoButton, Qt::MiddleButton);
        mouse(preview.canvas(), QEvent::MouseButtonRelease, {132, 116}, Qt::MiddleButton,
              Qt::NoButton);
        requireCheckerboardAtEdges();
        preview.canvas()->window()->resize(900, 600);
        QApplication::processEvents();
        requireCheckerboardAtEdges();
        auto& theme = styles::ThemeManager::instance();
        theme.setThemeAppearance(styles::ThemeAppearance::Dark);
        QApplication::processEvents();
        require(previewPixel(probe).lightness() < first.lightness(),
                "checkerboard adapts to runtime dark theme");
        requireCheckerboardAtEdges();
        theme.setThemeAppearance(styles::ThemeAppearance::Light);
        QApplication::processEvents();
        const auto snapshot = preview.document()->snapshot();
        require(snapshot.image.pixelColor(0, 0).alpha() == 0,
                "checkerboard never enters the document image");
        preview.shutdown();
    }
    ImageEditingWindow window;
    window.present(original);
    QApplication::processEvents();
    require(window.modal()->mode() == adqt::widgets::AdModal::Mode::Window,
            "detached Modal window");
    require(window.modal()->windowModality() == Qt::NonModal, "main window remains interactive");
    require(window.modal()->windowAlwaysOnTop(), "always on top initially");
    require(!window.modal()->footerVisible(), "no footer");
    auto* surface = window.canvas()->window();
    const QSize available = surface->screen()->availableGeometry().size() - QSize(40, 40);
    require(surface->size() == QSize(1100, 660).boundedTo(available),
            "image editing opens at the default size within the available screen");
    auto* title = surface->findChild<QLabel*>(QStringLiteral("ad-modal-title"));
    require(window.modal()->centered() && !window.modal()->windowIcon().isNull() && title &&
                title->isVisible() ==
                    (QGuiApplication::platformName() != QStringLiteral("cocoa")) &&
                surface->windowTitle() == window.modal()->windowTitle() &&
                title->text() == surface->windowTitle(),
            "the editor caption names the window and retains its system icon");
    const auto requireWindowControls = [&] {
        for (const auto* name : {"ad-modal-minimize", "ad-modal-maximize", "ad-modal-always-on-top",
                                 "ad-modal-close"}) {
            auto* button =
                window.canvas()->window()->findChild<QWidget*>(QString::fromLatin1(name));
#ifdef Q_OS_MACOS
            const bool customControl = QByteArrayView(name) == "ad-modal-always-on-top";
#else
            const bool customControl = true;
#endif
            require(button && button->isVisible() == customControl,
                    "the editor exposes each caption action through its platform control");
        }
    };
    requireWindowControls();
    require(!window.dirty(), "opening and fitting are not content changes");
    verifyEditingToolbar(window);
    auto* floating = window.palette()->window();
    auto* rowButton =
        floating->findChild<adqt::widgets::AdButton*>(QStringLiteral("imageEditingCropRows"));
    auto* columnButton =
        floating->findChild<adqt::widgets::AdButton*>(QStringLiteral("imageEditingCropColumns"));
    auto* mainPanel = window.palette()->mainPanel();
    const auto verifyCropButtons = [&](bool reversed = false) {
        adqt::widgets::AdButton* tableButton = nullptr;
        for (auto* button : mainPanel->findChildren<adqt::widgets::AdButton*>()) {
            if (button->isVisible() && button->property("screenshotToolbarPositionItems")
                                           .toStringList()
                                           .contains(QStringLiteral("table-recognition"))) {
                tableButton = button;
                break;
            }
        }
        require(rowButton && columnButton && tableButton,
                "editor crop and recognition buttons exist");
        require(rowButton->parentWidget() == mainPanel &&
                    columnButton->parentWidget() == mainPanel && rowButton->isVisible() &&
                    columnButton->isVisible(),
                "crop actions live in the main toolbar");
        require(rowButton->text().isEmpty() && columnButton->text().isEmpty() &&
                    rowButton->iconRef().isValid() && columnButton->iconRef().isValid(),
                "crop actions use icons without text");
        require(rowButton->size() == tableButton->size() &&
                    columnButton->size() == tableButton->size(),
                "crop buttons match the toolbar metrics");
        const QRect rowGeometry(rowButton->mapTo(mainPanel, QPoint{}), rowButton->size());
        const QRect columnGeometry(columnButton->mapTo(mainPanel, QPoint{}), columnButton->size());
        const QRect tableGeometry(tableButton->mapTo(mainPanel, QPoint{}), tableButton->size());
        const bool ordered = reversed ? tableGeometry.right() < columnGeometry.left() &&
                                            columnGeometry.right() < rowGeometry.left()
                                      : rowGeometry.right() < columnGeometry.left() &&
                                            columnGeometry.right() < tableGeometry.left();
        require(ordered && rowGeometry.y() == tableGeometry.y() &&
                    columnGeometry.y() == tableGeometry.y(),
                "crop and table recognition positions follow the configured order");
    };
    verifyCropButtons();
    const auto savedActionLayout = snow_shot::storage::ScreenshotToolbarSettings().layout(
        snow_shot::storage::ScreenshotToolbarLayoutKind::ImageEditingActionTools);
    auto reorderedActions = savedActionLayout;
    std::reverse(reorderedActions.positions.begin(), reorderedActions.positions.end());
    window.palette()->setActionToolsLayout(reorderedActions);
    QApplication::processEvents();
    verifyCropButtons(true);
    window.palette()->setActionToolsLayout(savedActionLayout);
    QApplication::processEvents();
    verifyCropButtons();
    rowButton->click();
    require(window.canvas()->mode() == ImageEditingCanvas::Mode::CropRows &&
                rowButton->isChecked() && !columnButton->isChecked(),
            "vertical crop selects rows");
    columnButton->click();
    require(window.canvas()->mode() == ImageEditingCanvas::Mode::CropColumns &&
                columnButton->isChecked() && !rowButton->isChecked(),
            "horizontal crop selects columns");
    window.palette()->moveRequested();
    require(window.canvas()->mode() == ImageEditingCanvas::Mode::Pan && !rowButton->isChecked() &&
                !columnButton->isChecked(),
            "pan clears crop selection");
    const QSize buttonSize = rowButton->size();
    const auto unzoomed = window.document()->checkpoint();
    const QPointF anchor(250, 200);
    const auto anchorCanvas = window.canvas()->canvasToViewTransform().inverted().map(anchor);
    const auto fittedZoom = window.canvas()->zoom();
    QWheelEvent zoomEvent(anchor, window.canvas()->mapToGlobal(anchor.toPoint()), {},
                          QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(window.canvas(), &zoomEvent);
    require(window.canvas()->zoom() > fittedZoom,
            "zooming in never jumps out from a fitted small image");
    require(QLineF(anchorCanvas, window.canvas()->canvasToViewTransform().inverted().map(anchor))
                    .length() < 1e-4,
            "zoom anchors the cursor");
    require(rowButton->size() == buttonSize && window.document()->checkpoint() == unzoomed,
            "zoom changes neither toolbar scale nor image content");
    const auto panStart = window.canvas()->center();
    mouse(window.canvas(), QEvent::MouseButtonPress, QPointF(200, 200), Qt::MiddleButton,
          Qt::MiddleButton);
    mouse(window.canvas(), QEvent::MouseMove, QPointF(232, 216), Qt::NoButton, Qt::MiddleButton);
    mouse(window.canvas(), QEvent::MouseButtonRelease, QPointF(232, 216), Qt::MiddleButton,
          Qt::NoButton);
    require(QLineF(window.canvas()->center(), panStart - QPointF(32, 16) / window.canvas()->zoom())
                    .length() < 1e-6,
            "middle-button pans in drawing coordinates");
    const auto cameraBeforeFlags = window.canvas()->center();
    const auto scaleBeforeFlags = window.canvas()->zoom();
    auto* originalCanvas = window.canvas();
    window.modal()->setWindowAlwaysOnTop(false);
    QApplication::processEvents();
    window.modal()->setWindowAlwaysOnTop(true);
    QApplication::processEvents();
    window.canvas()->window()->showMaximized();
    QApplication::processEvents();
    window.canvas()->window()->showMinimized();
    QApplication::processEvents();
    require(!floating->isVisible(), "minimizing the editor hides its standalone toolbar");
    auto* release = window.findChild<QTimer*>(QStringLiteral("imageEditingCacheReleaseTimer"));
    require(release && release->isActive(), "minimizing schedules editor cache release");
    window.canvas()->window()->showNormal();
    QApplication::processEvents();
    require(floating->isVisible() && !release->isActive(),
            "restoring the editor restores its toolbar and cancels cache release");
    window.canvas()->window()->showMinimized();
    release->setInterval(0);
    QApplication::processEvents();
    require(!release->isActive() &&
                (!floating->backingStore() || floating->backingStore()->size().isEmpty()),
            "a minimized editor releases the hidden toolbar buffers");
    window.canvas()->window()->showNormal();
    QApplication::processEvents();
    require(floating->isVisible() && window.document()->checkpoint() == unzoomed,
            "restoring after cache release preserves the document");
    require(window.canvas() == originalCanvas && window.canvas()->center() == cameraBeforeFlags &&
                window.canvas()->zoom() == scaleBeforeFlags,
            "window controls preserve document widgets and drawing camera");
    requireWindowControls();
    {
        EditorCatalog catalog(QStringLiteral("zh_CN"));
        QApplication::processEvents();
        require(rowButton->accessibleName() ==
                        catalog.text("Vertical crop", ScreenshotToolPalette::staticMetaObject) &&
                    rowButton->toolTip() == rowButton->accessibleName() &&
                    rowButton->text().isEmpty(),
                "open editor retranslates at runtime");
    }
    QApplication::processEvents();
    require(rowButton->accessibleName() == QStringLiteral("Vertical crop"),
            "runtime language restored");
    rowButton->click();
    const auto map = window.canvas()->canvasToViewTransform();
    const QPointF start = map.map(QPointF(-18, 16.1));
    const QPointF end = map.map(QPointF(-18, 17.9));
    mouse(window.canvas(), QEvent::MouseButtonPress, start, Qt::LeftButton, Qt::LeftButton);
    mouse(window.canvas(), QEvent::MouseMove, end, Qt::NoButton, Qt::LeftButton);
    require(window.document()->image() == original.image,
            "crop drag preview does not mutate pixels");
    mouse(window.canvas(), QEvent::MouseButtonRelease, end, Qt::LeftButton, Qt::NoButton);
    awaitCondition([&] { return window.document()->image().height() == 6; },
                   "crop maps zoomed and panned drag to rounded source pixels");
    require(window.document()->undo() && window.document()->image() == original.image,
            "one undo restores the raster after the crop gesture");
    const auto cancelledCrop = ImageEditingDocument::prepareEdit(
        window.document()->stripRequest({ImageStripAxis::Rows, 1, -4}), [] { return true; });
    require(window.document()->applyEdit(cancelledCrop) != SnowCanvasImageEditResult::Applied &&
                !window.dirty(),
            "cancelled crop preserves pixels history and checkpoint");
    window.canvas()->fit();
    if (!qEnvironmentVariableIsEmpty("SNOW_IMAGE_EDITING_SCREENSHOT")) {
        QApplication::setFont(QFont(QStringLiteral("Segoe UI"), 12));
        QApplication::processEvents();
        require(window.canvas()->window()->grab().save(
                    qEnvironmentVariable("SNOW_IMAGE_EDITING_SCREENSHOT")),
                "save editor visual inspection artifact");
    }
    const auto center = window.canvas()->center();
    const auto zoom = window.canvas()->zoom();
    window.canvas()->resize(930, 650);
    require(window.canvas()->center() == center && window.canvas()->zoom() == zoom,
            "resize preserves camera");
    require(window.document()->crop(Axis::Rows, 2, 5), "window crop");
    QKeyEvent undo(QEvent::KeyPress, Qt::Key_Y, Qt::ControlModifier, 0x2c, 6, 0);
    QApplication::sendEvent(window.canvas(), &undo);
    awaitCondition([&] { return window.document()->image() == original.image; },
                   "keyboard undo uses document crop history");
    bool decision = true;
    require(window.document()->crop(Axis::Columns, 1, 4), "dirty close fixture");
    floating->close();
    auto dialogs = window.findChildren<adqt::widgets::AdModal*>();
    require(dialogs.size() == 2, "unsaved close opens confirmation");
    for (auto* dialog : dialogs)
        if (dialog != window.modal()) {
            require(dialog->rejectButton()->isDefault() && !dialog->acceptButton()->isDefault(),
                    "Continue Editing is the sole default close decision");
            QObject::connect(dialog, &adqt::widgets::AdModal::rejected, &window,
                             [&] { decision = false; });
            dialog->reject();
        }
    awaitCondition([&] { return !decision; }, "continue editing cancels close");
    require(window.dirty() && window.modal()->isOpen(), "continue retains window and content");
    window.shutdown();
    require(!floating->isVisible(), "closing the editor hides its standalone toolbar");

    ImageEditingDocument mixed;
    auto editable = source();
    SnowCanvasRuntime saved;
    require(
        !saved
             .applyAnnotationTransaction(
                 R"({"version":1,"operations":[{"type":"rectangle","bounds":[-19,18,3,1],"style":{"fill":[255,0,0,255],"stroke":[0,0,0,0]}}]})")
             .isEmpty(),
        "editable annotation fixture");
    editable.canvasHistory = saved.serializeDocumentHistory();
    require(mixed.load(editable) && mixed.runtime().canUndo(), "import annotation history");
    const auto annotations = annotationData(mixed.runtime());
    require(mixed.crop(Axis::Rows, 2, 8), "crop moves an annotation outside the image");
    const auto croppedAnnotations = annotationData(mixed.runtime());
    require(croppedAnnotations != annotations, "crop translates the preserved annotation");
    auto snap = mixed.snapshot();
    auto artifact = std::make_shared<ScreenshotExportArtifact>(
        ScreenshotExportSource::fromPinnedViewport({{snap.canvasSession, snap.canvasFont},
                                                    snap.image,
                                                    snap.canvasRect,
                                                    snap.image.size(),
                                                    {},
                                                    snap.smartErase}));
    QImage output;
    require(artifact->requestImage(&window, [&](auto result) { output = result.image; }),
            "export starts");
    awaitCondition([&] { return !output.isNull(); }, "export finishes");
    require(output.size() == QSize(12, 4), "export uses image pixels, not viewport");
    require(output.pixelColor(5, 2).alpha() < 255,
            "clipped annotation and checkerboard absent from export");
    require(mixed.undo() && mixed.image() == editable.image &&
                annotationData(mixed.runtime()) == annotations,
            "crop undo restores the original bounds and annotation geometry");
    require(mixed.undo(), "imported drawing undo follows crop");
    require(mixed.redo() && mixed.redo(), "mixed redo order preserved");
    require(annotationData(mixed.runtime()) == croppedAnnotations,
            "redo restores translated annotations");

    auto recognized = source();
    auto presentation = std::make_shared<ScreenshotOcrPresentation>();
    presentation->selection = recognized.canvasRect.toRect();
    ScreenshotOcrLine line;
    line.text = QStringLiteral("Original text");
    line.confidence = 1;
    line.quad = QPolygonF{QPointF(-20, 15), QPointF(-15, 15), QPointF(-15, 17), QPointF(-20, 17)};
    presentation->lines.append(line);
    presentation->prepareForRendering();
    recognized.recognition.key = QStringLiteral("original-record");
    recognized.recognition.text = ScreenshotOcrRecognitionResult{presentation};
    ImageEditingWindow ocr;
    ocr.present(recognized);
    ocr.palette()->ocrRequested();
    require(ocr.recognition() && ocr.recognition()->hasTextResult() &&
                !ocr.recognition()->editing() && ocr.canvas()->isVisible(),
            "cached OCR opens on the original image");
    ocr.palette()->showOriginalImageRequested(true);
    require(ocr.recognition()->showOriginalImage(), "the original-image action hides recognition");
    ocr.palette()->textEditRequested();
    const auto camera = ocr.canvas()->center();
    const auto cameraZoom = ocr.canvas()->zoom();
    ocr.recognition()->setTextDraft(QStringLiteral("Unsaved draft"));
    require(ocr.dirty(), "text edits are unsaved");
    ocr.palette()->moveRequested();
    require(ocr.dirty(), "leaving recognition retains unsaved drafts");
    require(ocr.canvas()->center() == camera && ocr.canvas()->zoom() == cameraZoom,
            "drawing camera restored");
    ocr.palette()->ocrRequested();
    require(ocr.recognition()->textDraft() == QStringLiteral("Unsaved draft"),
            "recognition draft survives mode switches");
    ocr.palette()->copyRequested();
    require(ocr.dirty() && QApplication::clipboard()->text() == QStringLiteral("Original text"),
            "copying the visible OCR result preserves the hidden unsaved draft");
    ocr.palette()->textEditRequested();
    bool copied = false;
    QObject::connect(&ocr, &ImageEditingWindow::exportFinished, &ocr,
                     [&](bool success) { copied = success; });
    ocr.palette()->copyRequested();
    require(copied && QApplication::clipboard()->text() == QStringLiteral("Unsaved draft"),
            "OCR copy exports text");
    require(!ocr.dirty() && ocr.modal()->isOpen(),
            "successful text export saves content and keeps window open");
    ocr.palette()->moveRequested();
    require(ocr.document()->crop(Axis::Rows, 1, 3), "crop invalidates recognition input");
    ocr.palette()->ocrRequested();
    require(!ocr.recognition()->hasTextResult(),
            "old cached recognition not applied to cropped base");
    ocr.palette()->moveRequested();
    require(ocr.document()->undo(), "restore recognized base");
    ocr.palette()->ocrRequested();
    require(ocr.recognition()->textDraft() == QStringLiteral("Unsaved draft"),
            "matching cache and draft reused after undo");
    bool cachedReadyOnImage = false;
    const auto cachedConnection = QObject::connect(
        ocr.recognition(), &ScreenshotRecognitionSessionController::textResultChanged, &ocr,
        [&](bool ready) {
            if (ready)
                cachedReadyOnImage = !ocr.recognition()->editing();
        });
    ocr.palette()->moveRequested();
    ocr.palette()->ocrRequested();
    require(cachedReadyOnImage, "cached OCR publishes the overlay before notifying consumers");
    QObject::disconnect(cachedConnection);
    auto* recognitionView = ocr.canvas()->parentWidget()->findChild<ScreenshotRecognitionWindow*>();
    ocr.palette()->textEditRequested();
    auto* textEditor = recognitionView ? recognitionView->findChild<QTextEdit*>() : nullptr;
    require(textEditor && !ocr.canvas()->canvasContentVisible() &&
                recognitionView->geometry() == ocr.canvas()->rect(),
            "recognition fills the preview at UI scale");
    const auto textFont = textEditor->font();
    QWheelEvent textWheel(QPointF(20, 20), textEditor->mapToGlobal(QPoint(20, 20)), {},
                          QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(textEditor->viewport(), &textWheel);
    require(textEditor->font() == textFont && ocr.canvas()->zoom() == cameraZoom,
            "recognition controls own wheel input and do not change the drawing camera");
    QTemporaryDir exportDirectory;
    const snow_shot::storage::ScreenshotSettings exportSettings;
    const QString oldDirectory = exportSettings.imageSaveDirectory();
    const auto oldFormat = exportSettings.imageFormat();
    const auto oldDialog = exportSettings.saveAsFileDialog();
    require(exportSettings.setImageSaveDirectory(exportDirectory.path()) &&
                exportSettings.setImageFormat(QStringLiteral("png")) &&
                exportSettings.setSaveAsFileDialog(QStringLiteral("system")),
            "configure isolated image exports");
    // Expose both save actions directly while a text draft is active.
    using Kind = snow_shot::storage::ScreenshotToolbarLayoutKind;
    constexpr auto kind = Kind::ImageEditingActionTools;
    auto layout = toolbar_layout::moveItemToPosition(toolbar_layout::normalizedLayout({}, kind),
                                                     kind, QStringLiteral("quick-save"), 0);
    layout = toolbar_layout::moveItemToPosition(layout, kind, QStringLiteral("save-as-file"), 1);
    ocr.palette()->setActionToolsLayout(layout);
    auto* quickSave = ocr.palette()->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenshotQuickSaveButton"));
    auto* saveAs = ocr.palette()->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenshotSaveAsFileButton"));
    require(quickSave && quickSave->isVisible() && saveAs && saveAs->isVisible(),
            "unstacking Quick Save keeps both save actions available");
    int fileExports = 0;
    bool fileSucceeded = false;
    QObject::connect(&ocr, &ImageEditingWindow::exportFinished, &ocr, [&](bool success) {
        ++fileExports;
        fileSucceeded = success;
    });
    ocr.recognition()->setTextDraft(QStringLiteral("Quick Save text"));
    quickSave->click();
    awaitCondition([&] { return fileExports == 1; }, "image Quick Save completes");
    const auto imageFiles =
        QDir(exportDirectory.path()).entryList({QStringLiteral("*.png")}, QDir::Files);
    require(fileSucceeded && imageFiles.size() == 1 && ocr.dirty() && ocr.modal()->isOpen() &&
                ocr.recognition()->textDraft() == QStringLiteral("Quick Save text"),
            "Quick Save exports the image and leaves the open text draft unsaved");
    const auto savedImage = exportDirectory.filePath(imageFiles.first());
    require(QImage(savedImage).size() == ocr.document()->image().size(),
            "Quick Save preserves the image dimensions");
    require(exportSettings.setImageSaveDirectory(savedImage), "configure failure fixture");
    ocr.recognition()->setTextDraft(QStringLiteral("Still unsaved"));
    quickSave->click();
    awaitCondition([&] { return fileExports == 2; }, "failed Quick Save completes");
    require(!fileSucceeded && ocr.dirty() &&
                ocr.recognition()->textDraft() == QStringLiteral("Still unsaved"),
            "failed export preserves the editor and its unsaved content");
    static_cast<void>(exportSettings.setImageSaveDirectory(oldDirectory));
    static_cast<void>(exportSettings.setImageFormat(oldFormat));
    const bool previousNativeDialogs = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    saveAs->click();
    awaitCondition(
        [&] {
            return ocr.canvas()->window()->findChild<QFileDialog*>(
                QStringLiteral("screenshotManualSaveDialog"));
        },
        "Save As opens the image dialog while editing text");
    ocr.shutdown();
    require(!ocr.modal()->isOpen() && fileExports == 2,
            "closing during Save As prevents a late export callback");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, previousNativeDialogs);
    static_cast<void>(exportSettings.setSaveAsFileDialog(oldDialog));
    DeferredOcr provider;
    ImageEditingWindow fresh(
        {[&] { return ScreenshotPinnedRecognitionProviders{&provider, nullptr, nullptr}; }});
    fresh.present(original);
    fresh.palette()->ocrRequested();
    require(provider.pending.size() == 1, "fresh OCR starts once");
    require(provider.pending[0].request.image == original.image, "recognition uses base pixels");
    provider.complete(0, presentation);
    require(fresh.recognition()->hasTextResult() && !fresh.recognition()->editing(),
            "fresh OCR opens on the image");
    fresh.palette()->moveRequested();
    require(fresh.document()->crop(Axis::Rows, 1, 3), "new recognition state");
    fresh.palette()->ocrRequested();
    require(provider.pending.size() == 2 &&
                provider.pending[1].request.image.size() == QSize(12, 8),
            "cropped input reaches OCR");
    fresh.palette()->moveRequested();
    require(fresh.document()->crop(Axis::Columns, 2, 5), "crop while OCR is pending");
    fresh.palette()->ocrRequested();
    provider.complete(1, presentation);
    require(!fresh.recognition()->hasTextResult(), "stale recognition completion ignored");
    fresh.shutdown();
    provider.complete(2, presentation);

    QTemporaryDir historyDirectory;
    auto repository = snow_shot::storage::makeCaptureHistoryRepository(historyDirectory.path());
    snow_shot::storage::CaptureHistoryDraft draft;
    draft.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    draft.createdUtc = QDateTime::currentDateTimeUtc();
    draft.canvasBounds = original.canvasRect.toRect();
    draft.selection.rectangle = draft.canvasBounds;
    draft.selection.shadowColor = Qt::transparent;
    draft.canvasHistory = editable.canvasHistory;
    snow_shot::storage::CaptureHistoryDisplayDraft display;
    display.stableId = QStringLiteral("display");
    display.name = QStringLiteral("Mixed DPI");
    display.image = original.image;
    display.sourceCanvasOrigin = draft.canvasBounds.topLeft();
    display.sourceCanvasRect = draft.canvasBounds;
    display.canvasUsesPoints = true;
    display.backingScale = 2;
    draft.displays.append(display);
    draft.resultImage = original.image;
    const auto published = repository->publish(std::move(draft)).get();
    require(published.storage.success, "history fixture publishes");
    const auto snapshotRevision = repository->recordsSnapshot().revision;
    const auto storedResult = repository->loadResultImagePreservingRecord(published.record);
    require(storedResult.has_value(), "history fixture retains its encoded result image");
    const auto historySource = readImageEditingHistory(*repository, published.record);
    require(historySource.error.isEmpty() && historySource.flattened &&
                historySource.canvasHistory.isEmpty() && historySource.canvasSession.isEmpty() &&
                historySource.canvasRect == QRectF(QPointF(), QSizeF(original.image.size())) &&
                historySource.image == *storedResult &&
                historySource.pixelSize == original.image.size(),
            "history opens its stored result as a new image in pixel coordinates");
    require(repository->recordsSnapshot().revision == snapshotRevision,
            "opening history never writes record");
    const auto assets = repository->displayAssets(published.record);
    require(assets && !assets->displays.isEmpty() && assets->result, "history files available");
    require(
        QFile::remove(QDir(QFileInfo(assets->displays[0].localFileUrl.toLocalFile()).absolutePath())
                          .filePath(QStringLiteral("canvas_history.json"))),
        "corrupt history fixture");
    const auto flattened = readImageEditingHistory(*repository, published.record);
    require(flattened.error.isEmpty() && flattened.flattened && flattened.canvasHistory.isEmpty(),
            "history opens the result independently of its unreadable canvas history");
    require(repository->records().size() == 1 &&
                repository->recordsSnapshot().revision == snapshotRevision,
            "failed read never prunes history");
    require(QFile::remove(assets->result->localFileUrl.toLocalFile()), "missing composite fixture");
    require(!readImageEditingHistory(*repository, published.record).error.isEmpty() &&
                repository->records().size() == 1,
            "missing pixels give recoverable error without pruning");
    ImageEditingDocument independent;
    require(independent.load(historySource), "owned working copy survives source deletion");

    snow_shot::storage::PinnedWindowRecord pinRecord;
    pinRecord.image = original.image;
    pinRecord.canvasSession = saved.serializeDocumentSession();
    pinRecord.imageTransform.rotate(90);
    pinRecord.imageTransform.scale(-1, 1);
    pinRecord.quarterTurns = 1;
    pinRecord.canvasSourceRect = original.canvasRect;
    pinRecord.contentCanvasRect = QRectF(-20, 15, 5, 6);
    pinRecord.initialWindowSize = QSize(6, 5);
    pinRecord.nativeGeometry = QRect(0, 0, 10, 12);
    const auto renderPreparation = captureScreenshotPinnedRenderPreparation();
    const auto textPreparation = renderPreparation.text;
    auto rotated = readImageEditingPinned(pinRecord, renderPreparation);
    const auto transformed = ScreenshotResultCompositor::normalizeImage(snowCanvasTransformImage(
        original.image, pinRecord.imageTransform, Qt::SmoothTransformation));
    ScreenshotPinnedViewportExportSource expectedPin{{pinRecord.canvasSession, {}},
                                                     transformed,
                                                     pinRecord.contentCanvasRect,
                                                     transformed.size(),
                                                     {},
                                                     {}};
    require(rotated.image == renderScreenshotPinnedViewport(expectedPin) &&
                rotated.canvasSession.isEmpty() && rotated.flattened,
            "pinned transform and annotations bake into the shared rendering output");
    auto animation = std::make_shared<ScreenshotAnimationSource>();
    animation->firstFrame = original.image;
    pinRecord.animationSource = animation;
    pinRecord.image.fill(Qt::black);
    expectedPin.canvas = {};
    require(readImageEditingPinned(pinRecord, renderPreparation).image ==
                renderScreenshotPinnedViewport(expectedPin),
            "closed animation uses first frame");
    pinRecord = {};
    pinRecord.sourceKind = snow_shot::storage::PinnedWindowSourceKind::ClipboardText;
    pinRecord.originalHtml =
        QStringLiteral("<p style='font-size:24px;color:#c03060'><b>Styled text</b></p>");
    pinRecord.originalText = QStringLiteral("Styled text");
    pinRecord.firstCreationTextDpi = 1.5;
    auto textImage = readImageEditingPinned(pinRecord, textPreparation);
    ScreenshotClipboardOriginalContent textContent;
    textContent.html = pinRecord.originalHtml;
    textContent.text = pinRecord.originalText;
    auto rendered = prepareScreenshotPinnedText(textContent, 1.5, textPreparation);
    require(rendered && textImage.image ==
                            snowCanvasTransformImage(rendered->image, {}, Qt::SmoothTransformation),
            "formatted text retains original rendering scale");

    ImageEditingWindow exportWindow;
    exportWindow.present(original);
    require(!exportWindow.document()
                 ->runtime()
                 .applyAnnotationTransaction(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[-19,16,2,2]}]})")
                 .isEmpty(),
            "export checkpoint fixture");
    const auto exportedCheckpoint = exportWindow.document()->checkpoint();
    bool drawingExportFinished = false;
    QObject::connect(&exportWindow, &ImageEditingWindow::exportFinished, &exportWindow,
                     [&](bool success) {
                         require(success, "drawing copy succeeds");
                         drawingExportFinished = true;
                     });
    exportWindow.palette()->copyRequested();
    require(!exportWindow.document()
                 ->runtime()
                 .applyAnnotationTransaction(
                     R"({"version":1,"operations":[{"type":"rectangle","bounds":[-17,18,1,1]}]})")
                 .isEmpty(),
            "edit during asynchronous export");
    awaitCondition([&] { return drawingExportFinished; }, "drawing copy completes");
    require(exportWindow.dirty() && exportWindow.modal()->isOpen(),
            "later edits remain unsaved after export");
    require(statusMessage(exportWindow) &&
                statusMessage(exportWindow)->type() == adqt::widgets::AdMessage::Type::Success &&
                statusMessage(exportWindow)->content() == QStringLiteral("Export completed"),
            "completed image copy displays a success message");
    require(exportWindow.document()->undo() &&
                exportWindow.document()->checkpoint() == exportedCheckpoint &&
                !exportWindow.dirty(),
            "export saves exactly its captured content");
    exportWindow.shutdown();
    // Exercise export completion at the editor boundary with deterministic print results.
    ScreenshotPrintService::Completion printCompletion;
    QImage printedImage;
    ScreenshotPrintService printing([&](QWidget*, QImage image, auto completion) {
        printedImage = std::move(image);
        printCompletion = std::move(completion);
    });
    ImageEditingServices outputServices;
    outputServices.printing = &printing;
    ImageEditingWindow outputs(outputServices);
    outputs.present(original);
    require(outputs.document()->crop(Axis::Rows, 2, 4), "output fixture has unsaved content");
    int outputCount = 0;
    bool outputSucceeded = false;
    QObject::connect(&outputs, &ImageEditingWindow::exportFinished, &outputs, [&](bool success) {
        ++outputCount;
        outputSucceeded = success;
    });
    require(exportSettings.setImageSaveDirectory(exportDirectory.path()),
            "drawing export directory");
    const bool nativeDialogsDisabled = QApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    outputs.palette()->saveRequested();
    auto* saveDialog = outputs.canvas()->window()->findChild<QFileDialog*>(
        QStringLiteral("screenshotManualSaveDialog"));
    require(saveDialog, "Save as file uses the existing dialog");
    saveDialog->reject();
    awaitCondition([&] { return outputCount == 1; }, "save cancellation completes");
    require(!outputSucceeded && outputs.dirty() && outputs.modal()->isOpen(),
            "cancelled save preserves content and keeps editor open");
    require(!statusMessage(outputs), "cancelled export dismisses its loading message");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    outputs.palette()->saveRequested();
    saveDialog = outputs.canvas()->window()->findChild<QFileDialog*>(
        QStringLiteral("screenshotManualSaveDialog"));
    require(saveDialog, "save can retry after cancellation");
    const auto destination = exportDirectory.filePath(QStringLiteral("editor-result.png"));
    saveDialog->selectFile(destination);
    QMetaObject::invokeMethod(saveDialog, "accept", Qt::DirectConnection);
    awaitCondition([&] { return outputCount == 2; }, "manual image save completes");
    require(outputSucceeded && QFileInfo::exists(destination) && !outputs.dirty(),
            "successful save marks only current drawing content saved");
    require(statusMessage(outputs) &&
                statusMessage(outputs)->type() == adqt::widgets::AdMessage::Type::Success,
            "completed image file export displays a success message");
    QApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDialogsDisabled);
    require(outputs.document()->crop(Axis::Columns, 1, 2), "print fixture");
    const auto printSize = outputs.document()->image().size();
    outputs.palette()->printRequested();
    awaitCondition([&] { return bool(printCompletion); }, "print receives immutable image");
    require(statusMessage(outputs) &&
                statusMessage(outputs)->type() == adqt::widgets::AdMessage::Type::Loading,
            "image export displays a loading message until output completes");
    require(printedImage.size() == printSize, "print ignores the preview viewport size");
    std::exchange(printCompletion, {})({ScreenshotPrintService::Status::Cancelled, {}});
    awaitCondition([&] { return outputCount == 3; }, "print cancellation completes");
    require(!outputSucceeded && outputs.dirty(), "cancelled printing preserves unsaved changes");
    outputs.palette()->printRequested();
    awaitCondition([&] { return bool(printCompletion); }, "print retry starts");
    const auto submittedCheckpoint = outputs.document()->checkpoint();
    require(outputs.document()->crop(Axis::Rows, 1, 2), "drawing changes while printing");
    std::exchange(printCompletion, {})({ScreenshotPrintService::Status::Submitted, {}});
    awaitCondition([&] { return outputCount == 4; }, "print submission completes");
    require(outputSucceeded && outputs.dirty() && outputs.document()->undo() &&
                outputs.document()->checkpoint() == submittedCheckpoint && !outputs.dirty(),
            "print completion saves its snapshot and preserves later edits");
    require(outputs.document()->crop(Axis::Rows, 1, 2), "upload failure fixture");
    outputs.palette()->cloudUploadRequested();
    awaitCondition([&] { return outputCount == 5; }, "unconfigured upload completes");
    require(!outputSucceeded && outputs.dirty() && outputs.modal()->isOpen(),
            "unavailable upload preserves the editing session");
    require(statusMessage(outputs) &&
                statusMessage(outputs)->type() == adqt::widgets::AdMessage::Type::Error,
            "failed image export replaces the spinner with an error message");
    verifyStatusTranslation(outputs, "Configure cloud upload before uploading an image");
    outputs.palette()->quickSaveRequested();
    awaitCondition([&] { return outputCount == 6; }, "drawing Quick Save completes");
    require(outputSucceeded && !outputs.dirty() && outputs.modal()->isOpen(),
            "drawing Quick Save saves the current checkpoint without closing");
    static_cast<void>(exportSettings.setImageSaveDirectory(oldDirectory));
    outputs.shutdown();
    ImageEditingWindowCoordinator coordinator({});
    coordinator.presentPinnedRecord(QStringLiteral("missing-test-record"));
    coordinator.presentPinnedRecord(QStringLiteral("missing-test-record"));
    const auto editors = coordinator.windows();
    require(editors.size() == 2 && editors[0] != editors[1],
            "each invocation creates an independent window");
    for (auto editor : editors)
        editor->present(original);
    QApplication::processEvents();
    require(editors[0]->document()->crop(Axis::Rows, 1, 3) &&
                editors[1]->document()->image() == original.image,
            "editing one working copy cannot change another");
    bool reviewed = false, accepted = false;
    coordinator.confirmShutdown([&](bool value) {
        reviewed = true;
        accepted = value;
    });
    for (auto* dialog : editors[0]->findChildren<adqt::widgets::AdModal*>())
        if (dialog != editors[0]->modal())
            dialog->reject();
    awaitCondition([&] { return reviewed; }, "shutdown decision delivered");
    require(!accepted && editors[0]->modal()->isOpen() && editors[0]->dirty(),
            "Continue Editing cancels application exit");
    reviewed = false;
    coordinator.confirmShutdown([&](bool value) {
        reviewed = true;
        accepted = value;
    });
    for (auto* dialog : editors[0]->findChildren<adqt::widgets::AdModal*>())
        if (dialog != editors[0]->modal() && dialog->isOpen())
            dialog->accept();
    awaitCondition([&] { return reviewed; }, "discard decision delivered");
    require(accepted, "discard allows application exit");
    coordinator.shutdown();
}
