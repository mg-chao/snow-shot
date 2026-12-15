#include "snow_shot/presentation/screenshotrecognitionwindow.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/presentation/crosshaircursor.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/screenshotocrtextlayout.h"
#include <QAbstractTextDocumentLayout>
#include <QAbstractItemDelegate>
#include <QScrollBar>
#include <QTableView>
#include <QStyleOptionViewItem>
#include <QPainter>
#include <QSet>

#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
#include "snow_shot/presentation/screenshotimageconversionview.h"
#endif
#include "snow_shot/platform/screenshotnative.h"

#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotocrtexttransform.h"
#include "snow_shot/presentation/screenshotocrtextlayer.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/screenshottableeditor.h"
#include "snow_shot/presentation/windowshortcutmanager.h"
#include "antd_icons.h"
#include "theme/theme_manager.h"
#include "widgets/context_menu.h"
#include "widgets/input_text_edit.h"
#include "widgets/scroll_area.h"
#include "widgets/spin.h"
#include "widgets/alert.h"
#include "widgets/button.h"

#include <QApplication>
#include <QChildEvent>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QEvent>
#include <QFocusEvent>
#include <QFrame>
#include <QGraphicsScene>
#include <QGraphicsSceneMouseEvent>
#include <QGraphicsTextItem>
#include <QGraphicsView>
#include <QKeyEvent>
#include <QLayout>
#include <QMouseEvent>
#include <QMimeData>
#include <QPainter>
#include <QPalette>
#include <QResizeEvent>
#include <QScreen>
#include <QSignalBlocker>
#include <QScopeGuard>
#include <QSizePolicy>
#include <QStackedLayout>
#include <QStyleOptionGraphicsItem>
#include <QTimer>
#if SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
#include <QTextBrowser>
#endif
#include <QTextCharFormat>
#include <QTextBlock>
#include <QTextLayout>
#include <QTextBoundaryFinder>
#include <QTextCursor>
#include <QTextDocument>
#include "snow_shot/presentation/screenshotrecognizeddocument.h"
#include <QTextDocumentFragment>
#include <QTextEdit>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindow>
#include <QtMath>
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
#include "snow_shot/presentation/screenshotlatexrenderer.h"
#endif

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION
QMargins adTextAreaContentMargins(const adqt::theme::ThemeMapToken& theme) {
    const int borderInset = std::max(1, qRound(theme.lineWidth));
    const int horizontalPadding = std::max(8, qRound(theme.sizeSM - theme.lineWidth));
    const double baseVerticalPadding =
        (theme.controlHeight - theme.fontSize * theme.lineHeight) / 2.0;
    const double roundedVerticalPadding = std::round(baseVerticalPadding * 10.0) / 10.0;
    const int verticalPadding = std::max(0, qRound(roundedVerticalPadding - theme.lineWidth));
    return QMargins(borderInset + horizontalPadding, borderInset + verticalPadding,
                    borderInset + horizontalPadding, borderInset + verticalPadding);
}
#endif

void applyTextEditorContainerBackground(QWidget* container) {
    if (container == nullptr) {
        return;
    }
    const adqt::theme::ThemeMapToken theme =
        adqt::theme::ThemeManager::instance().resolveTheme(container);
    QPalette palette = container->palette();
    palette.setColor(QPalette::Window, theme.colorBgContainer);
    palette.setColor(QPalette::Base, theme.colorBgContainer);
    container->setPalette(palette);
    container->setAutoFillBackground(true);
}

#if SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
bool isHttpUrl(const QString& text, QUrl* result = nullptr) {
    const QUrl url(text, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    const bool valid = url.isValid() && !url.isRelative() && !url.host().isEmpty() &&
                       (scheme == QStringLiteral("http") || scheme == QStringLiteral("https"));
    if (valid && result != nullptr) {
        *result = url;
    }
    return valid;
}
#endif

QList<QKeyCombination> standardCombinations(QKeySequence::StandardKey standardKey) {
    QList<QKeyCombination> combinations;
    for (const QKeySequence& sequence : QKeySequence::keyBindings(standardKey)) {
        if (sequence.count() == 1 && !combinations.contains(sequence[0])) {
            combinations.push_back(sequence[0]);
        }
    }
    return combinations;
}

bool focusInside(const QWidget* container, const QWidget* focus) {
    return container != nullptr && focus != nullptr &&
           (container == focus || container->isAncestorOf(focus));
}

bool compatibleOcrSelection(const ScreenshotOcrPresentation& source,
                            const ScreenshotOcrPresentation& replacement) {
    return source.selection == replacement.selection &&
           source.lines.size() == replacement.lines.size() &&
           std::equal(source.lines.cbegin(), source.lines.cend(), replacement.lines.cbegin(),
                      [](const ScreenshotOcrLine& oldLine, const ScreenshotOcrLine& newLine) {
                          return oldLine.text == newLine.text && oldLine.quad == newLine.quad &&
                                 oldLine.sourceLineQuads == newLine.sourceLineQuads &&
                                 oldLine.direction == newLine.direction &&
                                 oldLine.paragraph == newLine.paragraph;
                      });
}
} // namespace

class ScreenshotFormattedTextItem final : public QGraphicsTextItem {
  public:
    using QGraphicsTextItem::QGraphicsTextItem;
    bool selectionOnly = false;
    bool selectionInProgress = false;
    std::function<void()> selectionChanged;

    void setSelectionCursor(const QTextCursor& cursor) {
        const QTextCursor previous = textCursor();
        const bool previousProgress = selectionInProgress;
        selectionInProgress = false;
        setTextCursor(cursor);
        notifySelectionChanged(previous, previousProgress);
    }

    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option,
               QWidget* widget = nullptr) override {
        if (selectionOnly) {
            const QTextCursor cursor = textCursor();
            if (!cursor.hasSelection())
                return;
            painter->save();
            painter->setClipRect(boundingRect(), Qt::IntersectClip);
            // Use the same shaped fragments as persistent annotations. Drawing the native
            // layout itself would also paint inline HTML objects with transparent text.
            QPainterPath highlights;
            highlights.setFillRule(Qt::WindingFill);
            const auto fragments = screenshotFormattedTextAnnotationFragments(
                *document(), {{0, cursor.selectionStart(), cursor.selectionEnd()}});
            for (const auto& fragment : fragments)
                highlights.addPolygon(fragment.localToSource.map(QPolygonF(fragment.rect)));
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(64, 150, 255, 102));
            painter->drawPath(highlights);
            painter->restore();
            return;
        }
        QStyleOptionGraphicsItem textOption(*option);
        // Qt's graphics-text focus indicator is a dashed item outline. The pinned surface
        // still needs focus for keyboard selection, but that outline is not part of the HTML.
        textOption.state &= ~QStyle::State_HasFocus;
        QGraphicsTextItem::paint(painter, &textOption, widget);
    }

  protected:
    bool sceneEvent(QEvent* event) override {
        const QTextCursor previous = textCursor();
        const bool previousProgress = selectionInProgress;
        const bool canceled = selectionInProgress && (event->type() == QEvent::UngrabMouse ||
                                                      event->type() == QEvent::Hide);
        if ((event->type() == QEvent::GraphicsSceneMousePress ||
             event->type() == QEvent::GraphicsSceneMouseDoubleClick) &&
            static_cast<QGraphicsSceneMouseEvent*>(event)->button() == Qt::LeftButton)
            selectionInProgress = true;
        // Native release handling can synchronously send UngrabMouse back to the item.
        // Commit the gesture state before that nested event so it cannot cancel the range.
        if ((event->type() == QEvent::GraphicsSceneMouseRelease &&
             static_cast<QGraphicsSceneMouseEvent*>(event)->button() == Qt::LeftButton) ||
            event->type() == QEvent::UngrabMouse || event->type() == QEvent::Hide)
            selectionInProgress = false;
        const bool handled = QGraphicsTextItem::sceneEvent(event);
        if (canceled) {
            auto cursor = textCursor();
            cursor.clearSelection();
            setTextCursor(cursor);
        }
        notifySelectionChanged(previous, previousProgress);
        return handled;
    }

  private:
    void notifySelectionChanged(const QTextCursor& previous, bool previousProgress) {
        const QTextCursor current = textCursor();
        if (previous.selectionStart() != current.selectionStart() ||
            previous.selectionEnd() != current.selectionEnd() ||
            previousProgress != selectionInProgress) {
            const auto callback = selectionChanged;
            if (callback)
                callback();
        }
    }
};

class ScreenshotFormattedTextLayer final : public QGraphicsView {
  public:
    std::function<void()> selectionChanged;
    explicit ScreenshotFormattedTextLayer(QWidget* parent = nullptr)
        : QGraphicsView(parent), m_scene(new QGraphicsScene(this)),
          m_textItem(new ScreenshotFormattedTextItem) {
        setObjectName(QStringLiteral("screenshotClipboardText"));
        setScene(m_scene);
        m_scene->addItem(m_textItem);
        setFrameShape(QFrame::NoFrame);
        setContentsMargins(0, 0, 0, 0);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setAlignment(Qt::AlignLeft | Qt::AlignTop);
        const QColor background = QGuiApplication::palette().color(QPalette::Base);
        QPalette layerPalette = palette();
        layerPalette.setColor(QPalette::Base, background);
        layerPalette.setColor(QPalette::Window, background);
        setPalette(layerPalette);
        viewport()->setPalette(layerPalette);
        viewport()->setAutoFillBackground(true);
        setBackgroundBrush(background);
        setFocusPolicy(Qt::StrongFocus);
        setInteractive(true);
        setMouseTracking(true);
        setOptimizationFlag(QGraphicsView::DontSavePainterState, true);
        setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing |
                       QPainter::SmoothPixmapTransform);
        setStyleSheet(QStringLiteral("QGraphicsView#screenshotClipboardText { border: none; }"));

        m_textItem->setObjectName(QStringLiteral("screenshotClipboardTextItem"));
        m_textItem->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                            Qt::TextSelectableByKeyboard);
        m_textItem->setOpenExternalLinks(false);
        m_textItem->setFlag(QGraphicsItem::ItemIsFocusable, true);
        m_textItem->setAcceptedMouseButtons(Qt::LeftButton);
        m_textItem->selectionChanged = [this] {
            const auto callback = selectionChanged;
            if (callback)
                callback();
        };
        m_textItem->hide();
        hide();
    }

    ~ScreenshotFormattedTextLayer() override {
        clearDocument();
    }

    void setDocument(std::shared_ptr<QTextDocument> document, const QRectF& canvasRect,
                     qreal devicePixelRatio, ScreenshotOcrTextLayer::RenderingMode mode,
                     const std::optional<QTransform>& documentToCanvas) {
        if (document == nullptr || !canvasRect.isValid() || canvasRect.isEmpty() ||
            !std::isfinite(devicePixelRatio) || devicePixelRatio <= 0.0) {
            clearDocument();
            return;
        }
        if (m_document != document) {
            clearDocument();
            m_document = std::move(document);
            m_textItem->setDocument(m_document.get());
        }
        m_canvasRect = canvasRect.normalized();
        m_textItem->setPos(QPointF());
        m_textItem->setScale(1.0);
        // Preserve the public item's scale in the ordinary formatted-text presentation.
        if (documentToCanvas) {
            m_textItem->setTransform(*documentToCanvas);
        } else {
            m_textItem->setTransform(QTransform());
            m_textItem->setPos(m_canvasRect.topLeft());
            m_textItem->setScale(devicePixelRatio);
        }
        const bool selectionOnly = mode == ScreenshotOcrTextLayer::RenderingMode::SelectionOnly;
        m_textItem->selectionOnly = selectionOnly;
        setAutoFillBackground(!selectionOnly);
        viewport()->setAutoFillBackground(!selectionOnly);
        setAttribute(Qt::WA_NoSystemBackground, selectionOnly);
        viewport()->setAttribute(Qt::WA_NoSystemBackground, selectionOnly);
        setBackgroundBrush(selectionOnly ? QBrush(Qt::NoBrush)
                                         : QBrush(palette().color(QPalette::Base)));
        setStyleSheet(
            selectionOnly
                ? QStringLiteral("QGraphicsView#screenshotClipboardText {"
                                 " background: transparent; border: none; }")
                : QStringLiteral("QGraphicsView#screenshotClipboardText { border: none; }"));
        m_textItem->show();
        m_textItem->update();
    }

    [[nodiscard]] QTextCursor textCursor() const {
        return m_textItem->textCursor();
    }

    [[nodiscard]] ScreenshotTextSelectionSnapshot
    selectionSnapshot(ScreenshotRecognitionWindow::TextSelectionSnapshotMode mode) const {
        ScreenshotTextSelectionSnapshot snapshot;
        snapshot.source = ScreenshotTextAnnotationSource::Formatted;
        snapshot.inProgress = m_textItem->selectionInProgress;
        if (snapshot.inProgress &&
            mode == ScreenshotRecognitionWindow::TextSelectionSnapshotMode::CompletedOnly)
            return snapshot;
        const QTextCursor cursor = textCursor();
        if (!m_document || !cursor.hasSelection())
            return snapshot;
        const int revision = m_document->revision();
        const auto transform = m_textItem->sceneTransform();
        const auto documentSize = m_document->documentLayout()->documentSize();
        if (m_cachedSelection && m_cachedSelection->start == cursor.selectionStart() &&
            m_cachedSelection->end == cursor.selectionEnd() &&
            m_cachedSelection->revision == revision && m_cachedSelection->transform == transform &&
            m_cachedSelection->documentSize == documentSize &&
            m_cachedSelection->textWidth == m_document->textWidth() &&
            m_cachedSelection->font == m_document->defaultFont()) {
            auto cached = m_cachedSelection->snapshot;
            cached.inProgress = snapshot.inProgress;
            return cached;
        }
        const auto normalizedBoundary = [this](int position, bool start) {
            const auto block = m_document->findBlock(position);
            auto* layout = block.layout();
            if (!layout)
                return position;
            const int offset = position - block.position();
            if (layout->isValidCursorPosition(offset))
                return position;
            return block.position() + (start ? layout->previousCursorPosition(offset)
                                             : layout->nextCursorPosition(offset));
        };
        snapshot.ranges.push_back({0, normalizedBoundary(cursor.selectionStart(), true),
                                   normalizedBoundary(cursor.selectionEnd(), false)});
        snapshot.canvasBounds =
            screenshotFormattedTextSelectionBounds(*m_document, snapshot.ranges, transform);
        m_cachedSelection = SelectionCache{
            cursor.selectionStart(), cursor.selectionEnd(),     revision, transform, documentSize,
            m_document->textWidth(), m_document->defaultFont(), snapshot};
        return snapshot;
    }

    void clearSelection() {
        auto cursor = textCursor();
        cursor.clearSelection();
        m_textItem->setSelectionCursor(cursor);
    }

    [[nodiscard]] bool selectionActive() const {
        return m_scene->mouseGrabberItem() == m_textItem;
    }

    [[nodiscard]] bool textAt(const QPointF& canvasPosition) const {
        return m_document && m_document->documentLayout()->hitTest(
                                 m_textItem->mapFromScene(canvasPosition), Qt::ExactHit) >= 0;
    }

    void paintPrintViewport(QPainter& painter) const {
        if (!m_document)
            return;
        painter.save();
        painter.setTransform(m_textItem->sceneTransform() * viewportTransform(), true);
        QAbstractTextDocumentLayout::PaintContext context;
        context.palette = palette();
        m_document->documentLayout()->draw(&painter, context);
        painter.restore();
    }

    void clearDocument() {
        m_cachedSelection.reset();
        m_textItem->selectionInProgress = false;
        if (m_textItem != nullptr) {
            m_textItem->clearFocus();
            m_textItem->hide();
            m_textItem->setScale(1.0);
            m_textItem->setDocument(nullptr);
        }
        m_document.reset();
        m_canvasRect = {};
        hide();
    }

    void synchronize(const QTransform& canvasToViewTransform, const QRect& viewportRect) {
        if (m_document == nullptr || m_canvasRect.isEmpty() || viewportRect.isEmpty()) {
            hide();
            return;
        }
        if (geometry() != viewportRect) {
            setGeometry(viewportRect);
        }
        // Match the scene extent to the host camera, including zoomed or rotated pins.
        // QGraphicsView otherwise recenters a stale document rectangle via its scrollbars.
        setSceneRect(canvasToViewTransform.inverted().mapRect(
            QRectF(QPointF(), QSizeF(viewportRect.size()))));
        setTransform(canvasToViewTransform, false);
        show();
        raise();
        viewport()->update();
    }

    void focusText() {
        setFocus(Qt::OtherFocusReason);
        m_textItem->setFocus(Qt::OtherFocusReason);
    }

  private:
    struct SelectionCache {
        int start;
        int end;
        int revision;
        QTransform transform;
        QSizeF documentSize;
        qreal textWidth;
        QFont font;
        ScreenshotTextSelectionSnapshot snapshot;
    };
    QGraphicsScene* m_scene = nullptr;
    ScreenshotFormattedTextItem* m_textItem = nullptr;
    std::shared_ptr<QTextDocument> m_document;
    QRectF m_canvasRect;
    mutable std::optional<SelectionCache> m_cachedSelection;
};

ScreenshotRecognitionWindow::ScreenshotRecognitionWindow(
    ScreenshotRecognitionWindowActions actions, QWidget* parent, PresentationMode presentationMode,
    snow_shot::presentation::WindowShortcutManager* shortcutManager)
    : QWidget(parent, presentationMode == PresentationMode::EmbeddedChild
                          ? Qt::Widget
                          : Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint),
      m_actions(std::move(actions)), m_contentContainer(new QWidget(this)),
      m_stack(new QStackedLayout(m_contentContainer)),
      m_textLayer(new ScreenshotOcrTextLayer(
          this, presentationMode == PresentationMode::EmbeddedChild
                    ? ScreenshotOcrTextLayer::HighlightingResolution::Image
                    : ScreenshotOcrTextLayer::HighlightingResolution::Device)),
      m_presentationMode(presentationMode) {
    if (shortcutManager == nullptr) {
        m_ownedShortcutManager = std::make_unique<snow_shot::presentation::WindowShortcutManager>();
        shortcutManager = m_ownedShortcutManager.get();
    }
    m_shortcutManager = shortcutManager;
    // The recognition surface is an input-bearing top-level window. Register
    // it with the manager that owns the surrounding screenshot session so
    // shortcut dispatch remains active even before the platform publishes its
    // transient-parent relationship.
    m_shortcutManager->addScopeWindow(this);
    setObjectName(QStringLiteral("screenshotRecognitionWindow"));
    if (m_presentationMode == PresentationMode::TopLevelWindow) {
        // This is an exact selection overlay, not a floating panel. Cocoa otherwise
        // shadows every nontransparent pixel, outlining Message's painted shadow.
        setWindowFlag(Qt::NoDropShadowWindowHint);
        setAttribute(Qt::WA_TranslucentBackground, true);
    }
    setAutoFillBackground(false);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);

    auto* outerLayout = new QStackedLayout(this);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSizeConstraint(QLayout::SetNoConstraint);
    outerLayout->addWidget(m_contentContainer);
    m_contentContainer->setObjectName(QStringLiteral("screenshotRecognitionContent"));
    // The mouse-transparent OCR layer exposes this container as the hit-test
    // receiver. It must receive button-free moves so they can reach the window's
    // hover cursor and selection-resize handling in both presentation modes.
    m_contentContainer->setMouseTracking(true);
    m_stack->setContentsMargins(0, 0, 0, 0);
    // This window is an exact overlay for the screenshot selection. Child pages such as
    // QGraphicsView and AdTextEdit have useful standalone minimum size hints, but those hints
    // must never enlarge the overlay and desynchronize it from the selected pixels.
    m_stack->setSizeConstraint(QLayout::SetNoConstraint);
    m_stack->setStackingMode(QStackedLayout::StackOne);
    m_stack->addWidget(m_textLayer);
    connect(m_stack, &QStackedLayout::currentChanged, this,
            &ScreenshotRecognitionWindow::resultPageChanged);
    m_textLayer->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_textLayer->viewport()->setAttribute(Qt::WA_TransparentForMouseEvents, true);

    registerWindowShortcuts();
    m_originalImagePreviewHost = this;
    installEventFilter(this);
    connect(qApp, &QGuiApplication::screenAdded, this, [this] {
        m_originalImagePreviewHostHandle = nullptr;
        refreshOriginalImagePreview();
    });
    connect(qApp, &QGuiApplication::screenRemoved, this, [this] {
        m_originalImagePreviewHostHandle = nullptr;
        refreshOriginalImagePreview();
    });
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged, this,
            [this] { refreshOriginalImagePreview(); });
#endif
}

ScreenshotRecognitionWindow::~ScreenshotRecognitionWindow() {
    m_previewCommit.cancel();
    ++m_attachmentToken;
    m_sessionOwner.clear();
    auto callbacks = std::move(m_sessionCallbacks);
    if (callbacks.cancelCopy)
        callbacks.cancelCopy();
    cancelLineBoxSelection();
    clearLatexPreview();
    delete m_originalImagePreview.data();
    clearFormattedText();
    if (m_textEditor != nullptr) {
        const QSignalBlocker blocker(m_textEditor);
        m_textEditor->setDocument(nullptr);
    }
    if (m_tableEditor != nullptr) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
        m_tableEditor->clearSession();
#endif
    }
}

void ScreenshotRecognitionWindow::installSelectionResizeEventFilters(QWidget* widget) {
    if (widget == nullptr) {
        return;
    }
    if (widget != this) {
        widget->installEventFilter(this);
    }
    const QList<QWidget*> children = widget->findChildren<QWidget*>();
    for (QWidget* child : children) {
        if (child != nullptr) {
            child->installEventFilter(this);
        }
    }
}

bool ScreenshotRecognitionWindow::present(const Config& config) {
    if (config.screen == nullptr || !config.geometry.isValid() || config.geometry.isEmpty() ||
        !config.canvasSelection.isValid() || config.canvasSelection.isEmpty() ||
        !std::isfinite(config.formattedTextDevicePixelRatio) ||
        config.formattedTextDevicePixelRatio <= 0.0) {
        return false;
    }

    cancelLineBoxSelection();
    m_canvasSelection = config.canvasSelection.normalized();
    m_originalImagePreviewTransientOwner = config.transientOwner;
    m_formattedTextDevicePixelRatio = config.formattedTextDevicePixelRatio;
    m_presentationMode = config.presentationMode;
#ifdef Q_OS_WIN
    m_screenshotToolbar =
        m_presentationMode == PresentationMode::TopLevelWindow ? config.screenshotToolbar : nullptr;
#endif
    if (m_presentationMode == PresentationMode::TopLevelWindow) {
#ifdef Q_OS_MACOS
        // Recognition is selection content: keep it below the toolbar and popovers,
        // even when showing or activating this window raises its native surface.
        snow_shot::platform::configureScreenshotRecognitionWindow(this);
#endif
        static_cast<void>(winId());
        if (QWindow* handle = windowHandle()) {
            handle->setScreen(config.screen);
            if (config.transientOwner != nullptr) {
                static_cast<void>(config.transientOwner->winId());
                handle->setTransientParent(config.transientOwner->windowHandle());
            }
        }
    }
    // The selection owns this surface's size. Native edge resizing must not
    // intercept the mouse events used to resize the screenshot selection.
    if (m_presentationMode == PresentationMode::TopLevelWindow) {
        setFixedSize(config.geometry.size());
    }
    setGeometry(config.geometry);
    show();
    if (m_presentationMode == PresentationMode::TopLevelWindow) {
        raise();
        activateWindow();
    }
    if (config.takeFocus) {
        setFocus(Qt::OtherFocusReason);
    }
    synchronizeTextLayer();
    installSelectionResizeEventFilters(this);
    if (window() != this) {
        window()->installEventFilter(this);
    }
    refreshOriginalImagePreview();
    return true;
}

bool ScreenshotRecognitionWindow::updateSelectionGeometry(const QRect& geometry,
                                                          const QRectF& canvasSelection) {
    if (!geometry.isValid() || geometry.isEmpty() || !canvasSelection.isValid() ||
        canvasSelection.isEmpty()) {
        return false;
    }
    if (geometry != this->geometry() || canvasSelection.normalized() != m_canvasSelection) {
        cancelLineBoxSelection();
    }
    m_canvasSelection = canvasSelection.normalized();
    if (m_presentationMode == PresentationMode::TopLevelWindow) {
        setFixedSize(geometry.size());
    }
    setGeometry(geometry);
    synchronizeTextLayer();
    update();
    refreshOriginalImagePreview();
    return true;
}

void ScreenshotRecognitionWindow::setOriginalImagePreviewEnabled(bool enabled, bool preferLeft) {
    if (m_originalImagePreviewEnabled == enabled &&
        m_originalImagePreviewPreferLeft == preferLeft) {
        return;
    }
    m_originalImagePreviewEnabled = enabled;
    m_originalImagePreviewPreferLeft = preferLeft;
    refreshOriginalImagePreview();
}

bool ScreenshotRecognitionWindow::originalImagePreviewEnabled() const {
    return m_originalImagePreviewEnabled;
}

void ScreenshotRecognitionWindow::setOriginalImagePreviewSource(QImage image,
                                                                const QRectF& canvasRect) {
    if (m_originalImagePreviewSource.cacheKey() == image.cacheKey() &&
        m_originalImagePreviewCanvasRect == canvasRect) {
        return;
    }
    m_originalImagePreviewSource = std::move(image);
    m_originalImagePreviewCanvasRect = canvasRect;
    refreshOriginalImagePreview();
}

void ScreenshotRecognitionWindow::setOriginalImagePreviewProvider(
    std::function<std::optional<ScreenshotOriginalImagePreviewState>()> provider, QWidget* host) {
    if (m_originalImagePreviewHost && m_originalImagePreviewHost != this) {
        m_originalImagePreviewHost->removeEventFilter(this);
    }
    m_originalImagePreviewProvider = std::move(provider);
    m_originalImagePreviewHost = host != nullptr ? host : this;
    m_originalImagePreviewHost->installEventFilter(this);
    if (m_originalImagePreviewHostHandle) {
        m_originalImagePreviewHostHandle->removeEventFilter(this);
    }
    m_originalImagePreviewHostHandle = nullptr;
    refreshOriginalImagePreview();
}

void ScreenshotRecognitionWindow::setOriginalImagePreviewSuppressed(bool suppressed) {
    if (m_originalImagePreviewSuppressed == suppressed) {
        return;
    }
    m_originalImagePreviewSuppressed = suppressed;
    refreshOriginalImagePreview();
}

void ScreenshotRecognitionWindow::setOriginalImagePreviewAboveSiblingProvider(
    std::function<QWidget*()> provider) {
    m_originalImagePreviewAboveSiblingProvider = std::move(provider);
    refreshOriginalImagePreview();
}

void ScreenshotRecognitionWindow::syncOriginalImagePreviewStacking(bool staysOnTop) {
    if (m_originalImagePreviewStaysOnTop == staysOnTop) {
        return;
    }
    m_originalImagePreviewStaysOnTop = staysOnTop;
    refreshOriginalImagePreview();
}

void ScreenshotRecognitionWindow::refreshOriginalImagePreview() {
    if (!companionPreviewEnabled() || m_originalImagePreviewSuppressed || !isVisible() ||
        !m_originalImagePreviewHost || !m_originalImagePreviewHost->isVisible() ||
        m_originalImagePreviewHost->isMinimized()) {
        destroyOriginalImagePreview();
        return;
    }
    if (m_originalImagePreviewRefreshPending) {
        return;
    }
    m_originalImagePreviewRefreshPending = true;
    QTimer::singleShot(0, this, [this] {
        m_originalImagePreviewRefreshPending = false;
        updateOriginalImagePreview();
    });
}

void ScreenshotRecognitionWindow::destroyOriginalImagePreview() {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (m_latexRenderer && m_latexRenderPending) {
        m_latexRenderer->cancel();
        m_latexRequestToken = 0;
        m_latexRenderPending = false;
        m_latexFallbackPending = false;
        m_latexPendingKey = {};
        m_latexFallbackAttemptKey = {};
        m_latexRequestedSize = {};
    }
#endif
    if (!m_originalImagePreview) {
        return;
    }
    auto* preview = m_originalImagePreview.data();
    m_originalImagePreview = nullptr;
    preview->removeEventFilter(this);
    preview->hide();
    // Hide can arrive while Qt is dispatching events to the preview or its host.
    preview->deleteLater();
}

void ScreenshotRecognitionWindow::observeOriginalImagePreviewHost() {
    QWindow* handle = m_originalImagePreviewHost->window()->windowHandle();
    if (m_originalImagePreviewHostHandle == handle &&
        !m_originalImagePreviewConnections.isEmpty()) {
        return;
    }
    for (const auto& connection : std::as_const(m_originalImagePreviewConnections)) {
        disconnect(connection);
    }
    m_originalImagePreviewConnections.clear();
    if (m_originalImagePreviewHostHandle) {
        m_originalImagePreviewHostHandle->removeEventFilter(this);
    }
    m_originalImagePreviewHostHandle = handle;
    if (handle != nullptr) {
        handle->installEventFilter(this);
        m_originalImagePreviewConnections.append(connect(
            handle, &QWindow::screenChanged, this, [this] { refreshOriginalImagePreview(); }));
    }
    for (QScreen* screen : QGuiApplication::screens()) {
        m_originalImagePreviewConnections.append(
            connect(screen, &QScreen::availableGeometryChanged, this,
                    [this] { refreshOriginalImagePreview(); }));
        m_originalImagePreviewConnections.append(connect(
            screen, &QScreen::geometryChanged, this, [this] { refreshOriginalImagePreview(); }));
        m_originalImagePreviewConnections.append(
            connect(screen, &QScreen::logicalDotsPerInchChanged, this,
                    [this] { refreshOriginalImagePreview(); }));
    }
}

void ScreenshotRecognitionWindow::updateOriginalImagePreview() {
    if (!companionPreviewEnabled() || m_originalImagePreviewSuppressed || !isVisible() ||
        !m_originalImagePreviewHost || !m_originalImagePreviewHost->isVisible() ||
        m_originalImagePreviewHost->isMinimized()) {
        destroyOriginalImagePreview();
        return;
    }
    observeOriginalImagePreviewHost();
    std::optional<ScreenshotOriginalImagePreviewState> state;
    if (m_originalImagePreviewProvider) {
        state = m_originalImagePreviewProvider();
    } else {
        state.emplace();
        state->mouseWheelZoomMode = snow_shot::storage::PinToScreenSettings().mouseWheelZoomMode();
        state->image = m_originalImagePreviewSource;
        state->imageRectInViewport =
            canvasToLocalTransform().mapRect(m_originalImagePreviewCanvasRect);
        if (ScreenshotOriginalImagePreviewWindow::usesPhysicalGeometry()) {
            const qreal dpr = devicePixelRatioF();
            state->imageRectInViewport = QRectF(state->imageRectInViewport.topLeft() * dpr,
                                                state->imageRectInViewport.size() * dpr);
        }
        state->resultRect = ScreenshotOriginalImagePreviewWindow::nativeClientRect(this);
        state->transientOwner = m_originalImagePreviewTransientOwner
                                    ? m_originalImagePreviewTransientOwner.data()
                                    : this;
    }
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (state && m_latexPreviewEnabled)
        prepareLatexPreview(*state);
#endif
    if (!state || (!state->formula && state->image.isNull()) || state->resultRect.isEmpty() ||
        !state->imageRectInViewport.isValid()) {
        destroyOriginalImagePreview();
        return;
    }
    state->staysOnTop = m_originalImagePreviewStaysOnTop;
    state->preferLeft = m_originalImagePreviewPreferLeft;
    if (m_originalImagePreviewAboveSiblingProvider) {
        state->aboveSibling = m_originalImagePreviewAboveSiblingProvider();
    }
    if (!m_originalImagePreview) {
        m_originalImagePreview = new ScreenshotOriginalImagePreviewWindow(this);
        auto* preview = m_originalImagePreview.data();
        connect(preview, &ScreenshotOriginalImagePreviewWindow::hidden, this, [this, preview] {
            if (m_originalImagePreview == preview) {
                destroyOriginalImagePreview();
            }
        });
    }
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    m_originalImagePreview->setAccessibleName(m_latexPreviewEnabled ? tr("LaTeX formula preview")
                                                                    : tr("Original image preview"));
#endif
    if (!m_originalImagePreview->present(*state)) {
        destroyOriginalImagePreview();
    }
}

std::optional<ScreenshotRecognitionImageSnapshot> ScreenshotRecognitionWindow::imageSnapshot(
    QImage image, const QRectF& canvasRect, QImage filteredImage, const QRectF& filteredCanvasRect,
    const ScreenshotResultStyle& style, bool includeHiddenContent) const {
    if ((!includeHiddenContent && (m_showOriginalImage || m_selectionOnly)) ||
        m_stack->currentWidget() != m_textLayer || image.isNull() || !canvasRect.isValid() ||
        !std::isfinite(canvasRect.left()) || !std::isfinite(canvasRect.top()) ||
        !std::isfinite(canvasRect.right()) || !std::isfinite(canvasRect.bottom()))
        return std::nullopt;
    auto snapshot = ocrImageSnapshot();
    snapshot.image = std::move(image);
    snapshot.canvasRect = canvasRect;
    snapshot.filteredImage = std::move(filteredImage);
    snapshot.filteredCanvasRect = filteredCanvasRect;
    snapshot.resultStyle = style;
    return snapshot;
}

ScreenshotRecognitionImageSnapshot ScreenshotRecognitionWindow::ocrImageSnapshot() const {
    ScreenshotRecognitionImageSnapshot snapshot;
    if (m_ocrPresentation != nullptr) {
        snapshot.lines = m_ocrPresentation->lines;
        snapshot.colorCache = m_ocrPresentation->colorCache;
    }
    snapshot.font = QApplication::font();
    snapshot.textColor = m_textLayer->textColor();
    return snapshot;
}

ScreenshotRecognitionWindow::AttachmentToken
ScreenshotRecognitionWindow::attachSession(QObject* owner, SessionCallbacks callbacks) {
    m_previewCommit.cancel();
    auto retire = std::move(m_sessionCallbacks.cancelCopy);
    const auto token = ++m_attachmentToken;
    m_sessionOwner = owner;
    m_sessionAttached = true;
    m_sessionCallbacks = std::move(callbacks);
    const QPointer<ScreenshotRecognitionWindow> view(this);
    if (retire)
        retire();
    if (view && view->m_attachmentToken == token)
        view->setModelThinking(false);
    return token;
}

bool ScreenshotRecognitionWindow::ownsAttachment(const QObject* owner,
                                                 AttachmentToken token) const {
    return m_sessionAttached && owner && m_sessionOwner == owner && token != 0 &&
           token == m_attachmentToken;
}

bool ScreenshotRecognitionWindow::commandAttachmentMatches(const QObject* owner,
                                                           AttachmentToken token) const {
    return token == m_attachmentToken && m_sessionOwner == owner &&
           (!m_sessionAttached || !m_sessionOwner.isNull());
}

void ScreenshotRecognitionWindow::detachSession(const QObject* owner, AttachmentToken token) {
    if (!ownsAttachment(owner, token))
        return;
    m_previewCommit.cancel();
    auto retire = std::move(m_sessionCallbacks.cancelCopy);
    const auto detached = ++m_attachmentToken;
    m_sessionOwner.clear();
    m_sessionAttached = false;
    m_sessionCallbacks = {};
    const QPointer<ScreenshotRecognitionWindow> view(this);
    if (retire)
        retire();
    if (view && view->m_attachmentToken == detached)
        view->setModelThinking(false);
}

bool ScreenshotRecognitionWindow::translationCopyActive() const {
    const QPointer<const ScreenshotRecognitionWindow> lifetime(this);
    const auto owner = m_sessionOwner;
    const auto token = m_attachmentToken;
    const auto active = m_sessionCallbacks.translationActive;
    const bool result = owner && active && active();
    return lifetime && lifetime->ownsAttachment(owner, token) && result;
}

QImage ScreenshotRecognitionWindow::translationDocumentImage() const {
    if (!m_textEditor || m_textEditor->document()->isEmpty())
        return {};
    // Clone the document so layout and painting cannot alter the live editor or its history.
    const std::unique_ptr<QTextDocument> document(m_textEditor->document()->clone());
    document->setTextWidth(std::max(1, m_textEditor->viewport()->width()));
    const QSizeF size = document->documentLayout()->documentSize();
    const qreal dpr = m_textEditor->devicePixelRatioF();
    if (!std::isfinite(size.width()) || !std::isfinite(size.height()) || size.width() <= 0 ||
        size.height() <= 0 || size.width() * dpr > std::numeric_limits<int>::max() ||
        size.height() * dpr > std::numeric_limits<int>::max())
        return {};
    QImage image(QSize(qCeil(size.width() * dpr), qCeil(size.height() * dpr)),
                 QImage::Format_ARGB32_Premultiplied);
    if (image.isNull())
        return {};
    image.setDevicePixelRatio(dpr);
    image.fill(m_textEditorContainer->palette().window().color());
    QPainter painter(&image);
    QAbstractTextDocumentLayout::PaintContext context;
    context.palette = m_textEditor->palette();
    document->documentLayout()->draw(&painter, context);
    return image;
}

QImage ScreenshotRecognitionWindow::printViewportSnapshot(
    QImage background, const QRectF& canvasRect, QImage filtered, const QRectF& filteredRect,
    qreal contentOpacity, QSize outputPixelSize,
    const ScreenshotTextAnnotationRenderSnapshot& textAnnotations) {
    if (m_showOriginalImage || !m_stack->currentWidget())
        return {};
    QWidget* content = m_stack->currentWidget();
    QTextEdit* text = qobject_cast<QTextEdit*>(content);
    if (!text) {
        for (auto* candidate : content->findChildren<QTextEdit*>()) {
            if (candidate->isVisibleTo(content)) {
                text = candidate;
                break;
            }
        }
    }
    auto* table = qobject_cast<QTableView*>(content);
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (table && table == m_tableEditor && m_tableEditor->isEditingCell() &&
        !m_tableEditor->commitActiveEdit())
        return {};
#endif
    QWidget* viewport = content;
    if (auto* scroll = qobject_cast<QAbstractScrollArea*>(content))
        viewport = scroll->viewport();
    if (text)
        viewport = text->viewport();
    if (viewport->size().isEmpty())
        return {};
    const qreal dpr = viewport->devicePixelRatioF();
    const bool explicitSize = !outputPixelSize.isEmpty();
    QImage snapshot(explicitSize ? outputPixelSize : viewport->size() * dpr,
                    QImage::Format_ARGB32_Premultiplied);
    if (snapshot.isNull())
        return {};
    snapshot.fill(Qt::transparent);
    QPainter painter(&snapshot);
    painter.setClipRect(snapshot.rect());
    painter.scale(explicitSize ? qreal(snapshot.width()) / viewport->width() : dpr,
                  explicitSize ? qreal(snapshot.height()) / viewport->height() : dpr);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setRenderHint(QPainter::TextAntialiasing);
    if (content == m_textLayer) {
        const auto transform = canvasToLocalTransform();
        painter.save();
        painter.setTransform(transform, true);
        if (!background.isNull() && !canvasRect.isEmpty())
            painter.drawImage(canvasRect, background);
        painter.restore();
        auto overlay = ocrImageSnapshot();
        if (m_selectionOnly)
            overlay.lines.clear();
        overlay.canvasRect = transform.inverted().mapRect(QRectF(viewport->rect()));
        overlay.filteredImage = std::move(filtered);
        overlay.filteredCanvasRect = filteredRect;
        overlay.textAnnotations = textAnnotations;
        if (!paintScreenshotRecognitionOverlay(painter, overlay, transform))
            return {};
    } else if (content == m_formattedTextLayer) {
        painter.fillRect(viewport->rect(), viewport->palette().base());
        m_formattedTextLayer->paintPrintViewport(painter);
        paintScreenshotTextAnnotations(painter, textAnnotations,
                                       m_formattedTextLayer->viewportTransform());
    } else if (text) {
        // AdTextEdit has a transparent base; its visible background belongs to
        // the editor container. Other recognition browsers paint their own base.
        painter.fillRect(viewport->rect(), text == m_textEditor
                                               ? m_textEditorContainer->palette().window()
                                               : text->palette().base());
        painter.save();
        painter.translate(-text->horizontalScrollBar()->value(),
                          -text->verticalScrollBar()->value());
        QAbstractTextDocumentLayout::PaintContext context;
        context.palette = text->palette();
        text->document()->documentLayout()->draw(&painter, context);
        painter.restore();
    } else if (table && table->model()) {
        painter.fillRect(viewport->rect(), table->palette().base());
        QSet<QModelIndex> painted;
        const int firstRow = std::max(0, table->rowAt(0));
        const int firstColumn = std::max(0, table->columnAt(0));
        const int bottom = table->rowAt(viewport->height() - 1);
        const int right = table->columnAt(viewport->width() - 1);
        const int lastRow = bottom < 0 ? table->model()->rowCount() - 1 : bottom;
        const int lastColumn = right < 0 ? table->model()->columnCount() - 1 : right;
        for (int row = firstRow; row <= lastRow; ++row) {
            for (int column = firstColumn; column <= lastColumn; ++column) {
                const auto index = table->model()->index(row, column);
                const QRect rect = table->visualRect(index);
                const QRect visible = rect.intersected(viewport->rect());
                if (visible.isEmpty())
                    continue;
                const auto anchor = table->indexAt(visible.center());
                if (!anchor.isValid() || painted.contains(anchor))
                    continue;
                painted.insert(anchor);
                QStyleOptionViewItem option;
                option.initFrom(table);
                option.state = QStyle::State_Enabled;
                option.rect = table->visualRect(anchor);
                option.font = table->font();
                option.widget = table;
                table->itemDelegate()->paint(&painter, option, anchor);
            }
        }
    } else {
        viewport->render(&painter);
    }
    if (contentOpacity < 1.0) {
        painter.setCompositionMode(QPainter::CompositionMode_DestinationIn);
        painter.fillRect(viewport->rect(),
                         QColor(0, 0, 0, qRound(255 * std::clamp(contentOpacity, 0.0, 1.0))));
    }
    return snapshot;
}

void ScreenshotRecognitionWindow::setShowOriginalImage(bool show) {
    if (show) {
        cancelLineBoxSelection();
        cancelPointerTextSelection();
    }
    m_showOriginalImage = show;
    m_contentContainer->setVisible(!show);
    if (show) {
        setFocus(Qt::OtherFocusReason);
    }
    refreshOriginalImagePreview();
    notifyTextSelectionChanged();
}

bool ScreenshotRecognitionWindow::showsOcrLayer() const {
    return m_stack->currentWidget() == m_textLayer;
}

void ScreenshotRecognitionWindow::setOcrCopyDefaultsEnabled(bool enabled) {
    m_ocrCopyDefaultsEnabled = enabled;
}

void ScreenshotRecognitionWindow::setTextHighlighting(bool enabled, const QColor& maskColor) {
    m_textLayer->setTextHighlighting(enabled, maskColor);
}

void ScreenshotRecognitionWindow::setOcrPresentation(
    std::shared_ptr<ScreenshotOcrPresentation> presentation,
    ScreenshotOcrTextLayer::RenderingMode mode, bool takeFocus) {
    m_textSelectionPointerActive = false;
    m_cachedTextSelectionPresentation = nullptr;
    m_cachedTextSelectionLineBounds.clear();
    cancelLineBoxSelection();
    if (m_ocrPresentation != nullptr) {
        m_ocrPresentation->finishTextSelection();
    }
    if (presentation != nullptr) {
        presentation->cancelLineBoxSelection();
        presentation->finishTextSelection();
        presentation->prepareForRendering();
    }
    const bool selectionOnly = mode == ScreenshotOcrTextLayer::RenderingMode::SelectionOnly;
    if (m_ocrPresentation != nullptr && presentation != nullptr &&
        m_ocrPresentation != presentation && m_selectionOnly == selectionOnly &&
        m_ocrPresentation->hasTextSelection() && !presentation->hasTextSelection() &&
        compatibleOcrSelection(*m_ocrPresentation, *presentation)) {
        presentation->copyCommittedSelectionFrom(*m_ocrPresentation);
    }
    clearImageConversion();
    hideTextEditor();
    clearFormattedText();
    clearTableSession();
    clearQrContents();
    m_selectionOnly = selectionOnly;
    m_ocrPresentation = std::move(presentation);
    m_textLayer->setPresentation(m_ocrPresentation, mode);
    m_stack->setCurrentWidget(m_textLayer);
    synchronizeTextLayer();
    if (takeFocus && !m_showOriginalImage) {
        setFocus(Qt::OtherFocusReason);
    }
    notifyTextSelectionChanged();
}

void ScreenshotRecognitionWindow::updateOcrSelection() {
    m_textLayer->updateSelection();
    notifyTextSelectionChanged();
}

void ScreenshotRecognitionWindow::clearOcrSelection() {
    m_textSelectionPointerActive = false;
    cancelLineBoxSelection();
    if (m_ocrPresentation != nullptr) {
        m_ocrPresentation->clearTextSelection();
        updateOcrSelection();
    }
    unsetCursor();
}

void ScreenshotRecognitionWindow::clearTextSelection() {
    clearOcrSelection();
    if (m_formattedTextLayer)
        m_formattedTextLayer->clearSelection();
}

bool ScreenshotRecognitionWindow::textSelectionActive() const {
    return m_textSelectionPointerActive ||
           (m_ocrPresentation && m_ocrPresentation->textSelectionActive()) ||
           (m_formattedTextLayer && m_formattedTextLayer->selectionActive());
}

ScreenshotTextSelectionSnapshot
ScreenshotRecognitionWindow::textSelectionSnapshot(TextSelectionSnapshotMode mode) const {
    if (m_showOriginalImage)
        return {};
    if (m_formattedTextLayer && m_stack->currentWidget() == m_formattedTextLayer)
        return m_formattedTextLayer->selectionSnapshot(mode);
    ScreenshotTextSelectionSnapshot snapshot;
    snapshot.inProgress = m_textSelectionPointerActive ||
                          (m_ocrPresentation && m_ocrPresentation->textSelectionActive());
    if (snapshot.inProgress && mode == TextSelectionSnapshotMode::CompletedOnly)
        return snapshot;
    if (m_stack->currentWidget() != m_textLayer || !m_ocrPresentation ||
        !m_ocrPresentation->hasTextSelection())
        return snapshot;
    const bool sameGeometry = m_cachedTextSelectionPresentation == m_ocrPresentation.get() &&
                              m_cachedTextSelectionFont == m_textLayer->font();
    if (sameGeometry && m_cachedTextSelectionRevision == m_ocrPresentation->selectionRevision()) {
        auto cached = m_cachedTextSelectionSnapshot;
        cached.inProgress = snapshot.inProgress;
        return cached;
    }
    for (int index = 0; index < m_ocrPresentation->lines.size(); ++index) {
        const auto range = m_ocrPresentation->textSelectionForLine(index);
        if (!range.empty())
            snapshot.ranges.push_back({index, range.start, range.start + range.length});
    }
    const auto* changed =
        sameGeometry ? m_ocrPresentation->selectionChangesSince(m_cachedTextSelectionRevision)
                     : nullptr;
    QVector<ScreenshotTextSelectionRange> changedRanges;
    if (changed) {
        changedRanges.reserve(changed->size());
        for (int sourceLine : *changed) {
            m_cachedTextSelectionLineBounds.remove(sourceLine);
            const auto range = m_ocrPresentation->textSelectionForLine(sourceLine);
            if (!range.empty())
                changedRanges.push_back({sourceLine, range.start, range.start + range.length});
        }
    } else {
        m_cachedTextSelectionLineBounds.clear();
        changedRanges = snapshot.ranges;
    }
    const auto fragments = screenshotOcrTextAnnotationFragments(*m_ocrPresentation, changedRanges,
                                                                m_textLayer->font());
    for (const auto& fragment : fragments) {
        const auto bounds = fragment.localToSource.mapRect(fragment.rect);
        auto& rowBounds = m_cachedTextSelectionLineBounds[fragment.range.sourceLine];
        rowBounds = rowBounds.isEmpty() ? bounds : rowBounds.united(bounds);
    }
    for (const auto& bounds : m_cachedTextSelectionLineBounds)
        snapshot.canvasBounds =
            snapshot.canvasBounds.isEmpty() ? bounds : snapshot.canvasBounds.united(bounds);
    m_cachedTextSelectionPresentation = m_ocrPresentation.get();
    m_cachedTextSelectionRevision = m_ocrPresentation->selectionRevision();
    m_cachedTextSelectionFont = m_textLayer->font();
    m_cachedTextSelectionSnapshot = snapshot;
    return snapshot;
}

void ScreenshotRecognitionWindow::setTextSelectionFocusPreserver(
    std::function<bool(QWidget*)> predicate) {
    m_textSelectionFocusPreserver = std::move(predicate);
}

void ScreenshotRecognitionWindow::notifyTextSelectionChanged() {
    emit textSelectionChanged();
}

void ScreenshotRecognitionWindow::cancelPointerTextSelection() {
    const bool active = m_textSelectionPointerActive ||
                        (m_ocrPresentation && m_ocrPresentation->textSelectionActive() &&
                         !m_ocrPresentation->lineBoxSelectionActive());
    m_textSelectionPointerActive = false;
    if (active && m_ocrPresentation) {
        m_ocrPresentation->clearTextSelection();
        updateOcrSelection();
    }
}

std::unique_ptr<QMimeData> ScreenshotRecognitionWindow::textSelectionClipboardMimeData() const {
    if (m_textEditor && m_stack->currentWidget() == m_textEditorContainer) {
        const auto cursor = m_textEditor->textCursor();
        if (!cursor.hasSelection())
            return {};
        auto mime = std::make_unique<QMimeData>();
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
        if (m_latexDocument) {
            mime->setText(currentLatexSource(cursor.selectionStart(), cursor.selectionEnd()));
            return mime;
        }
#endif
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
        if (m_recognizedDocument) {
            auto selection = *m_recognizedDocument;
            selection.preparedClipboard.reset();
            selection.html = QTextDocumentFragment(cursor).toHtml();
            const auto clipboard = selection.clipboardContent();
            mime->setHtml(clipboard.html);
            mime->setText(clipboard.text);
            return mime;
        }
#endif
        mime->setText(QTextDocumentFragment(cursor).toPlainText());
        return mime;
    }
    if (m_formattedTextLayer && m_stack->currentWidget() == m_formattedTextLayer) {
        const auto cursor = m_formattedTextLayer->textCursor();
        if (!cursor.hasSelection())
            return {};
        const QTextDocumentFragment fragment(cursor);
        auto mime = std::make_unique<QMimeData>();
        mime->setText(fragment.toPlainText());
        mime->setHtml(fragment.toHtml());
        return mime;
    }
#if SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (m_qrBrowser && m_stack->currentWidget() == m_qrBrowser) {
        const auto cursor = m_qrBrowser->textCursor();
        if (!cursor.hasSelection())
            return {};
        auto mime = std::make_unique<QMimeData>();
        const qsizetype start = m_qrSourceOffsets.at(cursor.selectionStart());
        const qsizetype end = m_qrSourceOffsets.at(cursor.selectionEnd());
        mime->setText(m_qrSource.mid(start, end - start));
        return mime;
    }
#endif
    if (m_stack->currentWidget() != m_textLayer || !m_ocrPresentation ||
        !m_ocrPresentation->hasTextSelection())
        return {};
    auto mime = std::make_unique<QMimeData>();
    mime->setText(m_ocrPresentation->selectedText());
    return mime;
}

void ScreenshotRecognitionWindow::updateOcrText(int lineIndex, const QString& text,
                                                bool streaming) {
    updateOcrTexts({{lineIndex, text, streaming}});
}

void ScreenshotRecognitionWindow::updateOcrTexts(const QVector<ScreenshotOcrTextUpdate>& updates) {
    if (m_ocrPresentation != nullptr) {
        QVector<int> indices;
        indices.reserve(updates.size());
        for (const auto& update : updates) {
            m_ocrPresentation->setLineText(update.index, update.text, update.streaming);
            indices.push_back(update.index);
        }
        m_textLayer->updateLineTexts(indices);
        notifyTextSelectionChanged();
    }
}

void ScreenshotRecognitionWindow::updateOcrColors(const QVector<int>& lineIndices) {
    m_textLayer->updateTextColors(lineIndices);
}

void ScreenshotRecognitionWindow::clearOcrPresentation() {
    m_textSelectionPointerActive = false;
    cancelLineBoxSelection();
    if (m_ocrPresentation != nullptr) {
        m_ocrPresentation->finishTextSelection();
    }
    m_selectionOnly = false;
    m_ocrPresentation.reset();
    m_cachedTextSelectionPresentation = nullptr;
    m_cachedTextSelectionSnapshot = {};
    m_cachedTextSelectionLineBounds.clear();
    m_textLayer->clearPresentation();
    unsetCursor();
    notifyTextSelectionChanged();
}

void ScreenshotRecognitionWindow::showFormattedText(std::shared_ptr<QTextDocument> document,
                                                    ScreenshotOcrTextLayer::RenderingMode mode,
                                                    bool takeFocus,
                                                    std::optional<QTransform> documentToCanvas) {
    if (document == nullptr) {
        return;
    }
    clearImageConversion();
    hideTextEditor();
    clearOcrPresentation();
    clearTableSession();
    clearQrContents();
    m_selectionOnly = mode == ScreenshotOcrTextLayer::RenderingMode::SelectionOnly;
    if (m_formattedTextLayer == nullptr) {
        m_formattedTextLayer = new ScreenshotFormattedTextLayer(this);
        m_formattedTextLayer->selectionChanged = [this] { notifyTextSelectionChanged(); };
        m_stack->addWidget(m_formattedTextLayer);
        installSelectionResizeEventFilters(m_formattedTextLayer);
    }
    m_formattedTextLayer->setDocument(std::move(document), m_canvasSelection,
                                      m_formattedTextDevicePixelRatio, mode, documentToCanvas);
    m_stack->setCurrentWidget(m_formattedTextLayer);
    synchronizeTextLayer();
    if (takeFocus && !m_showOriginalImage) {
        m_formattedTextLayer->focusText();
    }
    notifyTextSelectionChanged();
}

void ScreenshotRecognitionWindow::clearFormattedText() {
    if (m_formattedTextLayer == nullptr) {
        return;
    }
    m_formattedTextLayer->clearDocument();
    m_stack->removeWidget(m_formattedTextLayer);
    delete m_formattedTextLayer;
    m_formattedTextLayer = nullptr;
    m_stack->setCurrentWidget(m_textLayer);
    notifyTextSelectionChanged();
}

void ScreenshotRecognitionWindow::setTableSession(
    std::shared_ptr<ScreenshotTableEditingSession> session) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    const bool preservePreview = m_tablePreview && m_tableEditor;
    const int vertical = preservePreview ? m_tableEditor->verticalScrollBar()->value() : 0;
    const int horizontal = preservePreview ? m_tableEditor->horizontalScrollBar()->value() : 0;
    QVector<int> widths;
    if (preservePreview)
        widths = tableColumnWidths();
    clearImageConversion();
    hideTextEditor();
    clearFormattedText();
    clearOcrPresentation();
    clearQrContents();
    if (m_tableEditor == nullptr) {
        m_tableEditor = new ScreenshotTableEditor(this);
        m_stack->addWidget(m_tableEditor);
        installSelectionResizeEventFilters(m_tableEditor);
        connect(m_tableEditor, &ScreenshotTableEditor::commandStateChanged, this,
                [this](const ScreenshotTableCommandState& state) {
                    const auto callback = m_actions.handleTableCommandStateChanged;
                    const auto payload = state;
                    if (callback) {
                        callback(payload);
                    }
                });
        connect(m_tableEditor, &ScreenshotTableEditor::operationRejected, this,
                [this](const QString& message) {
                    const auto callback = m_actions.handleTableOperationRejected;
                    const QString payload = message;
                    callback(payload);
                });
        m_tableEditor->setCopyRequestHandler(
            [this](ScreenshotRecognitionCopy intent) { return requestCopy(intent); });
    }
    // Showing and focusing a table scrolls its current cell into view. Do that while unbound,
    // then let session restoration apply the model's independent selection and scroll position.
    m_tablePreview = false;
    m_tableEditor->setPreviewOnly(false);
    m_stack->setCurrentWidget(m_tableEditor);
    if (!m_showOriginalImage) {
        m_tableEditor->setFocus(Qt::OtherFocusReason);
    }
    m_tableEditor->setSession(std::move(session));
    if (preservePreview) {
        for (int column = 0;
             column < std::min(widths.size(), qsizetype(m_tableEditor->model()->columnCount()));
             ++column)
            m_tableEditor->setColumnWidth(column, widths[column]);
        m_tableEditor->horizontalScrollBar()->setValue(horizontal);
        m_tableEditor->verticalScrollBar()->setValue(vertical);
    }
#else
    Q_UNUSED(session)
#endif
}

void ScreenshotRecognitionWindow::showTablePreview(const ScreenshotTableDocument& document) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    const QPointer<ScreenshotRecognitionWindow> guard(this);
    if (!m_tablePreview || !m_tableEditor)
        setTableSession({});
    if (!guard)
        return;
    m_tablePreview = true;
    m_stack->setCurrentWidget(m_tableEditor);
    m_tableEditor->setPreview(document);
#else
    Q_UNUSED(document)
#endif
}

void ScreenshotRecognitionWindow::setModelThinking(bool active) {
    m_modelThinkingActive = active;
    if (!active) {
        if (m_modelThinkingReadout)
            m_modelThinkingReadout->dismiss();
        return;
    }
    if (!m_modelThinkingReadout) {
        m_modelThinkingReadout = new CanvasStatusReadout(m_contentContainer);
        m_modelThinkingReadout->setObjectName(QStringLiteral("screenshotModelThinkingReadout"));
        m_modelThinkingReadout->setMessage(CanvasStatusReadout::Message::Thinking);
        m_contentContainer->installEventFilter(this);
    }
    if (m_modelThinkingReadout->isHidden()) {
        m_modelThinkingReadout->layoutIn(m_contentContainer->rect());
        m_modelThinkingReadout->showPersistent();
    }
}

void ScreenshotRecognitionWindow::clearTableSession(bool retainEditor) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEditor == nullptr) {
        return;
    }
    m_tablePreview = false;
    m_tableEditor->setPreviewOnly(false);
    m_tableEditor->clearSession();
    if (!retainEditor) {
        m_stack->removeWidget(m_tableEditor);
        delete m_tableEditor;
        m_tableEditor = nullptr;
    }
    m_stack->setCurrentWidget(m_textLayer);
#else
    Q_UNUSED(retainEditor)
#endif
}

ScreenshotTableCommandState ScreenshotRecognitionWindow::tableCommandState() const {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    return m_tableEditor != nullptr ? m_tableEditor->commandState() : ScreenshotTableCommandState{};
#else
    return {};
#endif
}

void ScreenshotRecognitionWindow::mergeTableSelection() {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEditor != nullptr) {
        m_tableEditor->mergeSelection();
    }
#endif
}

void ScreenshotRecognitionWindow::splitTableSelection() {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEditor != nullptr) {
        m_tableEditor->splitSelection();
    }
#endif
}

void ScreenshotRecognitionWindow::resetTable() {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEditor != nullptr) {
        m_tableEditor->resetDocument();
    }
#endif
}

void ScreenshotRecognitionWindow::undoTableEdit() {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEditor != nullptr) {
        m_tableEditor->undoEdit();
    }
#endif
}

void ScreenshotRecognitionWindow::redoTableEdit() {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEditor != nullptr) {
        m_tableEditor->redoEdit();
    }
#endif
}

QVector<int> ScreenshotRecognitionWindow::tableColumnWidths() const {
    QVector<int> widths;
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEditor && m_tableEditor->model()) {
        const int columns = m_tableEditor->model()->columnCount();
        widths.reserve(columns);
        for (int column = 0; column < columns; ++column)
            widths.append(m_tableEditor->columnWidth(column));
    }
#endif
    return widths;
}

void ScreenshotRecognitionWindow::commitActiveTableEdit() {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEditor != nullptr) {
        static_cast<void>(m_tableEditor->commitActiveEdit());
    }
#endif
}

bool ScreenshotRecognitionWindow::companionPreviewEnabled() const {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    // Formula previews remain available while the selection displays the original image.
    if (m_latexPreviewEnabled)
        return true;
#endif
    return m_originalImagePreviewEnabled && !m_showOriginalImage;
}

void ScreenshotRecognitionWindow::setLatexPreviewEnabled(bool enabled) {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (m_latexPreviewEnabled == enabled)
        return;
    m_latexPreviewEnabled = enabled;
    if (!enabled && m_latexRenderer) {
        m_latexRenderer->cancel();
        m_latexRequestToken = 0;
        m_latexRenderPending = false;
        m_latexFallbackPending = false;
        m_latexPendingKey = {};
        m_latexFallbackAttemptKey = {};
        m_latexRequestedSize = {};
    }
    refreshOriginalImagePreview();
#else
    Q_UNUSED(enabled)
#endif
}

void ScreenshotRecognitionWindow::clearLatexPreview() {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    m_latexStreaming = false;
    const bool enabled = std::exchange(m_latexPreviewEnabled, false);
    if (enabled && m_textEditor)
        m_textEditor->setAccessibleName({});
    disconnect(m_latexDocumentConnection);
    m_latexDocument = nullptr;
    m_latexSource = {};
    if (m_latexRenderer)
        m_latexRenderer->clearCache();
    if (m_latexPreviewTimer)
        m_latexPreviewTimer->stop();
    m_latexRequestToken = 0;
    m_latexPreviewImage = {};
    m_latexValidKey = {};
    m_latexPendingKey = {};
    m_latexFallbackAttemptKey = {};
    m_latexRequestedSource.clear();
    m_latexRequestedSize = {};
    m_latexPreviewError = 0;
    m_latexRenderPending = false;
    m_latexFallbackPending = false;
    if (enabled)
        refreshOriginalImagePreview();
#endif
}

void ScreenshotRecognitionWindow::showLatexEditor(QTextDocument* document,
                                                  std::function<QString()> source, bool streaming) {
    showLatexEditorWithOwner(document, {}, std::move(source), streaming);
}

void ScreenshotRecognitionWindow::showLatexEditor(std::shared_ptr<QTextDocument> document,
                                                  std::function<QString()> source, bool streaming) {
    auto* borrowedDocument = document.get();
    showLatexEditorWithOwner(borrowedDocument, std::move(document), std::move(source), streaming);
}

void ScreenshotRecognitionWindow::showLatexEditorWithOwner(
    QTextDocument* document, std::shared_ptr<QTextDocument> documentOwner,
    std::function<QString()> source, bool streaming) {
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    const QPointer<ScreenshotRecognitionWindow> lifetime(this);
    const bool completingStream = m_latexStreaming && !streaming && document && m_textEditor;
    if (completingStream) {
        // Rebind the validated editing baseline without dropping the passive companion or
        // its last valid image. Retire work which still refers to the provisional document.
        disconnect(m_latexDocumentConnection);
        if (m_latexRenderer)
            m_latexRenderer->cancel();
        m_latexPreviewTimer->stop();
        m_latexRequestToken = 0;
        m_latexRenderPending = false;
        m_latexFallbackPending = false;
        m_latexPendingKey = {};
        m_latexFallbackAttemptKey = {};
        m_latexRequestedSource.clear();
        m_latexRequestedSize = {};
        m_latexPreviewError = 0;
    }
    showTextEditorWithOwner(document, std::move(documentOwner), streaming, streaming,
                            completingStream);
    if (!lifetime)
        return;
    if (!document || !m_textEditor)
        return;
    m_textEditor->setAccessibleName(tr("LaTeX formula source"));
    m_latexStreaming = streaming;
    m_latexDocument = document;
    m_latexSource = std::move(source);
    if (!m_latexPreviewTimer) {
        m_latexPreviewTimer = new QTimer(this);
        m_latexPreviewTimer->setSingleShot(true);
        m_latexPreviewTimer->setInterval(150);
        connect(m_latexPreviewTimer, &QTimer::timeout, this,
                &ScreenshotRecognitionWindow::refreshOriginalImagePreview);
    }
    m_latexDocumentConnection = connect(document, &QTextDocument::contentsChanged, this,
                                        &ScreenshotRecognitionWindow::scheduleLatexPreview);
    setLatexPreviewEnabled(true);
    if (completingStream)
        refreshOriginalImagePreview();
#else
    Q_UNUSED(document)
    Q_UNUSED(documentOwner)
    Q_UNUSED(source)
    Q_UNUSED(streaming)
#endif
}

#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
QString ScreenshotRecognitionWindow::currentLatexSource() const {
    if (!m_latexDocument)
        return {};
    return m_latexSource ? m_latexSource() : m_latexDocument->toPlainText();
}

QString ScreenshotRecognitionWindow::currentLatexSource(int selectionStart,
                                                        int selectionEnd) const {
    const QString source = currentLatexSource();
    qsizetype sourceStart = source.size();
    qsizetype sourceEnd = source.size();
    qsizetype documentPosition = 0;
    for (qsizetype index = 0; index < source.size(); ++index) {
        if (documentPosition == selectionStart)
            sourceStart = index;
        if (documentPosition == selectionEnd) {
            sourceEnd = index;
            break;
        }
        // QTextDocument stores a CRLF pair as one paragraph position. Other source
        // characters, including NBSP and Unicode separators, each retain their position.
        if (source.at(index) == QLatin1Char('\r') && index + 1 < source.size() &&
            source.at(index + 1) == QLatin1Char('\n')) {
            ++index;
        }
        ++documentPosition;
    }
    return source.mid(sourceStart, sourceEnd - sourceStart);
}

void ScreenshotRecognitionWindow::scheduleLatexPreview() {
    if (m_latexStreaming) {
        // Throttle instead of debouncing: an uninterrupted token stream must still render.
        if (!m_latexPreviewTimer->isActive())
            m_latexPreviewTimer->start();
        return;
    }
    if (m_latexRenderPending && m_latexRenderer) {
        m_latexRenderer->cancel();
        m_latexRequestedSize = {};
    }
    m_latexRequestToken = 0;
    m_latexRenderPending = false;
    m_latexFallbackPending = false;
    m_latexPendingKey = {};
    m_latexFallbackAttemptKey = {};
    if (currentLatexSource().trimmed().isEmpty()) {
        m_latexPreviewTimer->stop();
        m_latexPreviewImage = {};
        m_latexValidKey = {};
        m_latexRequestedSource.clear();
        m_latexRequestedSize = {};
        m_latexPreviewError = 0;
        refreshOriginalImagePreview();
    } else {
        m_latexPreviewTimer->start();
    }
}

QString ScreenshotRecognitionWindow::latexPreviewStatus() const {
    using Error = ScreenshotLatexRenderer::Error;
    if (m_latexStreaming && static_cast<Error>(m_latexPreviewError) == Error::InvalidFormula)
        return m_latexPreviewImage.isNull() ? tr("Rendering formula...") : QString{};
    switch (static_cast<Error>(m_latexPreviewError)) {
    case Error::InvalidFormula:
        return tr("Unable to preview this formula. Check the LaTeX source");
    case Error::LimitExceeded:
        return tr("Formula preview limit exceeded");
    case Error::InitializationFailed:
        return tr("Formula renderer is unavailable");
    case Error::None:
        break;
    }
    if (m_latexRenderPending || (m_latexStreaming && m_latexPreviewImage.isNull()))
        return tr("Rendering formula...");
    if (currentLatexSource().trimmed().isEmpty())
        return tr("No formula to preview");
    return {};
}

void ScreenshotRecognitionWindow::prepareLatexPreview(ScreenshotOriginalImagePreviewState& state) {
    state.formula = true;
    const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
    state.background = theme.colorBgContainer;
    state.statusColor = theme.colorText;
    const qreal dpr = devicePixelRatioF();
    const qreal geometryScale =
        ScreenshotOriginalImagePreviewWindow::usesPhysicalGeometry() ? 1.0 / dpr : 1.0;
    const QSizeF logicalViewport = QSizeF(state.resultRect.size()) * geometryScale;
    const qreal padding =
        std::min({12.0, logicalViewport.width() / 8.0, logicalViewport.height() / 8.0});
    const QSize renderSize(std::max(1, qFloor(logicalViewport.width() - padding * 2)),
                           std::max(1, qFloor(logicalViewport.height() - padding * 2)));
    if (m_latexDocument) {
        const QString source = currentLatexSource();
        if (!source.trimmed().isEmpty() && !m_latexPreviewTimer->isActive() &&
            (!m_latexStreaming || !m_latexRenderPending) &&
            (source != m_latexRequestedSource || renderSize != m_latexRequestedSize ||
             !qFuzzyCompare(dpr, m_latexRequestedDpr) ||
             theme.colorText != m_latexRequestedForeground)) {
            if (!m_latexRenderer) {
                m_latexRenderer = new ScreenshotLatexRenderer(this);
                connect(m_latexRenderer, &ScreenshotLatexRenderer::rendered, this,
                        [this](quint64 token, const QImage& image,
                               ScreenshotLatexRenderer::Error error) {
                            if (token != m_latexRequestToken || !m_latexPreviewEnabled ||
                                !m_latexDocument)
                                return;
                            m_latexRenderPending = false;
                            if (!m_latexFallbackPending)
                                m_latexPreviewError = static_cast<int>(error);
                            if (error == ScreenshotLatexRenderer::Error::None &&
                                (!m_latexStreaming || !image.isNull())) {
                                m_latexPreviewImage = image;
                                m_latexValidKey = m_latexPendingKey;
                                if (!m_latexFallbackPending)
                                    m_latexFallbackAttemptKey = {};
                            }
                            m_latexFallbackPending = false;
                            refreshOriginalImagePreview();
                        });
            }
            m_latexRequestedSource = source;
            m_latexRequestedSize = renderSize;
            m_latexRequestedDpr = dpr;
            m_latexRequestedForeground = theme.colorText;
            m_latexRenderPending = true;
            if (m_latexFallbackPending)
                m_latexFallbackAttemptKey = {};
            m_latexFallbackPending = false;
            m_latexPendingKey = {source, renderSize, dpr, theme.colorText};
            m_latexRequestToken =
                m_latexRenderer->request(source, renderSize, dpr, theme.colorText);
        } else if (!m_latexRenderPending && !m_latexPreviewTimer->isActive() &&
                   m_latexPreviewError != 0 && !m_latexPreviewImage.isNull() &&
                   !m_latexValidKey.source.isEmpty()) {
            const LatexRenderKey fallback{m_latexValidKey.source, renderSize, dpr, theme.colorText};
            if (!(fallback == m_latexValidKey) && !(fallback == m_latexFallbackAttemptKey)) {
                // Keep the invalid draft's request key and error intact. The retained formula
                // needs its own raster for a new theme or viewport, not another draft retry.
                m_latexFallbackAttemptKey = fallback;
                m_latexPendingKey = fallback;
                m_latexRenderPending = true;
                m_latexFallbackPending = true;
                m_latexRequestToken = m_latexRenderer->request(fallback.source, fallback.size,
                                                               fallback.dpr, fallback.foreground);
            }
        }
    }
    state.image = m_latexPreviewImage;
    state.dimmed =
        m_latexPreviewError != 0 &&
        !(m_latexStreaming &&
          m_latexPreviewError == static_cast<int>(ScreenshotLatexRenderer::Error::InvalidFormula));
    state.status = latexPreviewStatus();
    const qreal viewScale = 1.0 / geometryScale;
    const QRectF logicalRect(QPointF(), logicalViewport);
    QRectF formulaRect = logicalRect;
    if (!state.image.isNull()) {
        QSizeF formulaSize = QSizeF(state.image.size()) / state.image.devicePixelRatio();
        if (formulaSize.width() > renderSize.width() || formulaSize.height() > renderSize.height())
            formulaSize.scale(QSizeF(renderSize), Qt::KeepAspectRatio);
        formulaRect = QRectF(logicalRect.center() -
                                 QPointF(formulaSize.width() / 2, formulaSize.height() / 2),
                             formulaSize);
    }
    state.imageRectInViewport =
        QRectF(formulaRect.topLeft() * viewScale, formulaRect.size() * viewScale);
}
#endif

void ScreenshotRecognitionWindow::showDocument(
    std::shared_ptr<const ScreenshotRecognizedDocument> document,
    std::shared_ptr<QTextDocument> preview) {
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    if (!document || !preview)
        return;
    if (m_textEditor && m_textEditor->document() == preview.get() &&
        m_stack->currentWidget() == m_textEditorContainer) {
        m_recognizedDocument = std::move(document);
        m_textEditor->viewport()->update();
        return;
    }
    const QPointer<ScreenshotRecognitionWindow> guard(this);
    const auto text = preview;
    showTextEditor(std::move(preview), true);
    if (guard) {
        text->setLayoutEnabled(true);
        if (!guard || !m_textEditor || m_textEditor->document() != text.get())
            return;
        m_recognizedDocument = std::move(document);
        if (m_textEditor) {
            m_textEditor->setReadOnly(true);
            m_textEditor->setAccessibleName(tr("Recognized document"));
        }
    }
#else
    Q_UNUSED(document)
    Q_UNUSED(preview)
#endif
}

#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
QString ScreenshotRecognitionWindow::documentSelectionHtml() const {
    if (!m_recognizedDocument || !m_textEditor || m_stack->currentWidget() != m_textEditorContainer)
        return {};
    const auto cursor = m_textEditor->textCursor();
    return cursor.hasSelection() ? QTextDocumentFragment(cursor).toHtml() : QString{};
}
#endif

void ScreenshotRecognitionWindow::showTextEditor(QTextDocument* document, bool readOnly,
                                                 bool streaming) {
    showTextEditorWithOwner(document, {}, readOnly, streaming);
}

void ScreenshotRecognitionWindow::showTextEditor(std::shared_ptr<QTextDocument> document,
                                                 bool readOnly, bool streaming) {
    auto* borrowedDocument = document.get();
    showTextEditorWithOwner(borrowedDocument, std::move(document), readOnly, streaming);
}

void ScreenshotRecognitionWindow::showTextEditorWithOwner(
    QTextDocument* document, std::shared_ptr<QTextDocument> documentOwner, bool readOnly,
    bool streaming, bool preserveLatexPreview) {
    if (document == nullptr) {
        clearLatexPreview();
        return;
    }
    m_recognizedDocument.reset();
    if (!documentOwner && m_textEditorDocumentOwner.get() == document)
        documentOwner = m_textEditorDocumentOwner;
    [[maybe_unused]] const auto activeOwner = documentOwner;
    const QPointer<ScreenshotRecognitionWindow> lifetime(this);
    // QTextEdit borrows its document. Retain the old owner until Qt has detached it,
    // and the replacement owner for as long as the editor displays that document.
    [[maybe_unused]] const auto previousOwner =
        std::exchange(m_textEditorDocumentOwner, std::move(documentOwner));
    if (!preserveLatexPreview)
        clearLatexPreview();
    if (!lifetime)
        return;
    clearImageConversion();
    if (!lifetime)
        return;
    clearOcrPresentation();
    clearFormattedText();
    clearTableSession();
    clearQrContents();
    if (m_textEditor == nullptr) {
        m_textEditorContainer = new QWidget(this);
        m_textEditorContainer->setObjectName(QStringLiteral("screenshotOcrEditorContainer"));
        m_textEditorContainer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        auto* editorLayout = new QVBoxLayout(m_textEditorContainer);
        editorLayout->setContentsMargins(0, 0, 0, 0);
        auto* editor = new adqt::widgets::AdTextEdit(m_textEditorContainer);
        m_textEditor = editor;
        m_textEditor->setObjectName(QStringLiteral("screenshotOcrEditor"));
        editor->setHeightMode(adqt::widgets::AdTextEdit::HeightMode::FixedGeometry);
        editor->setVariant(adqt::widgets::AdTextEdit::Variant::Borderless);
        m_textEditor->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        m_textEditor->setAcceptRichText(false);
        m_textEditor->setContextMenuPolicy(Qt::CustomContextMenu);
        editorLayout->addWidget(editor);
        m_textEditorSpin = new adqt::widgets::AdSpin(m_textEditorContainer);
        m_textEditorSpin->setObjectName(QStringLiteral("screenshotOcrTranslationSpin"));
        m_textEditorSpin->setSizeClass(adqt::widgets::AdSpin::SizeClass::Small);
        m_textEditorSpin->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_textEditorSpin->hide();
        applyTextEditorContainerBackground(m_textEditorContainer);
        connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged,
                m_textEditorContainer, [container = m_textEditorContainer]() {
                    applyTextEditorContainerBackground(container);
                });
        m_stack->addWidget(m_textEditorContainer);
        installSelectionResizeEventFilters(m_textEditorContainer);
        connect(editor, &adqt::widgets::AdTextEdit::textEdited, this, [this](const QString& text) {
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
            if (m_recognizedDocument)
                return;
#endif
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
            // The formula session observes the document directly and preserves source
            // whitespace. AdTextEdit's plain-text notification normalizes that source.
            if (m_latexDocument)
                return;
#endif
            const auto callback = m_actions.handleTextEdited;
            const QString payload = text;
            callback(payload);
        });
        connect(m_textEditor, &QWidget::customContextMenuRequested, this,
                [this](const QPoint& position) {
                    showTextEditorContextMenu(m_textEditor->viewport()->mapToGlobal(position));
                });
    }
    const QPointer<QTextEdit> editor(m_textEditor);
    {
        const bool previouslyBlocked = editor->blockSignals(true);
        const auto restoreSignals = qScopeGuard([editor, previouslyBlocked] {
            if (editor)
                editor->blockSignals(previouslyBlocked);
        });
        editor->setDocument(document);
        if (!lifetime || !editor)
            return;
        editor->setReadOnly(readOnly || !m_textEditorEditingEnabled);
        if (!lifetime || !editor)
            return;
        const adqt::theme::ThemeMapToken theme =
            adqt::theme::ThemeManager::instance().resolveTheme(editor);
        QFont editorFont = theme.appFont.family().isEmpty() ? editor->font() : theme.appFont;
        editorFont.setPixelSize(qRound(theme.fontSize));
        editor->setFont(editorFont);
        if (!lifetime || !editor)
            return;
        document->setDefaultFont(editorFont);
        if (!lifetime || !editor)
            return;
    }
    m_stack->setCurrentWidget(m_textEditorContainer);
    if (!lifetime)
        return;
    setTextEditorStreaming(streaming);
    if (!lifetime)
        return;
    if (!readOnly && m_textEditorEditingEnabled && !m_showOriginalImage) {
        static_cast<adqt::widgets::AdTextEdit*>(m_textEditor)->focusEditor();
    }
}

void ScreenshotRecognitionWindow::registerWindowShortcuts() {
    using ShortcutManager = snow_shot::presentation::WindowShortcutManager;

    ShortcutManager::Binding cancelBox;
    cancelBox.id = QStringLiteral("recognition.cancel_box_selection");
    cancelBox.keyCombinations = {QKeyCombination(Qt::NoModifier, Qt::Key_Escape)};
    cancelBox.allowedAdditionalModifiers =
        Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier;
    cancelBox.priority = ShortcutManager::StandardPriority::WindowCommand + 2;
    cancelBox.canActivate = [this](const ShortcutManager::ActivationContext& context) {
        return context.scopeWindow == window() && isVisible() && lineBoxSelectionActive();
    };
    cancelBox.activate = [this](const auto&) {
        cancelLineBoxSelection();
        return true;
    };
    cancelBox.release = [](const auto&) { return true; };
    cancelBox.cancel = [this]() { cancelLineBoxSelection(); };
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(cancelBox)));

    ShortcutManager::Binding cancel;
    cancel.id = QStringLiteral("recognition.cancel");
    cancel.keyCombinations = {QKeyCombination(Qt::NoModifier, Qt::Key_Escape)};
    cancel.priority = ShortcutManager::StandardPriority::WindowCommand;
    cancel.activationTrigger = ShortcutManager::Binding::ActivationTrigger::Release;
    cancel.canActivate = [this](const ShortcutManager::ActivationContext& context) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
        return context.scopeWindow == this && isVisible() &&
               (m_tableEditor == nullptr || !m_tableEditor->isEditingCell());
#else
        return context.scopeWindow == this && isVisible();
#endif
    };
    cancel.activate = [this](const auto&) {
        // Cancel and Copy can synchronously destroy this window and its action storage.
        // The executing handler must retain its captures until it returns.
        const auto callback = m_actions.handleCancel;
        callback();
        return true;
    };
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(cancel)));

#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    ShortcutManager::Binding cancelEdit;
    cancelEdit.id = QStringLiteral("recognition.cancel_edit");
    cancelEdit.keyCombinations = {QKeyCombination(Qt::NoModifier, Qt::Key_Escape)};
    cancelEdit.priority = ShortcutManager::StandardPriority::WindowCommand + 1;
    cancelEdit.canActivate = [this](const auto& context) {
        return context.scopeWindow == this && isVisible() && !m_showOriginalImage &&
               m_tableEditor && m_tableEditor->isEditingCell();
    };
    cancelEdit.activate = [this](const auto&) { return m_tableEditor->cancelActiveEdit(); };
    cancelEdit.release = [](const auto&) { return true; };
    cancelEdit.cancel = [] {};
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(cancelEdit)));
#endif

    const auto recognitionCommandsAllowed =
        [this](const ShortcutManager::ActivationContext& context) {
            QWidget* focus = context.focusWidget;
            if (context.scopeWindow != this || !isVisible() || m_showOriginalImage) {
                return false;
            }

            // OCR's canvas and QR's read-only browser are recognition surfaces. The
            // editable/table/formatted-text pages retain native Qt command handling.
            if (m_conversionView != nullptr) {
                return focusInside(m_conversionView, focus);
            }
            if (m_qrBrowser != nullptr) {
                return focusInside(m_qrBrowser, focus);
            }
            return m_ocrPresentation != nullptr && !focusInside(m_textEditorContainer, focus) &&
                   !focusInside(m_tableEditor, focus) && !focusInside(m_formattedTextLayer, focus);
        };

    const auto copyCommandsAllowed = [this](const ShortcutManager::ActivationContext& context) {
        if (!isVisible() ||
            (m_selectionOnly && m_presentationMode == PresentationMode::EmbeddedChild)) {
            return false;
        }
        QWidget* focus = context.focusWidget;
        if (m_conversionView || m_recognizedDocument) {
            return context.scopeWindow == window() && focusInside(this, focus);
        }
        if (context.scopeWindow != this) {
            return false;
        }
        if (m_showOriginalImage) {
            return m_tableEditor != nullptr || m_textEditor != nullptr || m_qrBrowser != nullptr ||
                   m_ocrPresentation != nullptr;
        }
        if (m_tableEditor != nullptr) {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
            if (m_tableEditor->isEditingCell())
                return false;
#endif
            return focusInside(m_tableEditor, focus);
        }
        if (m_textEditor != nullptr) {
            return focusInside(m_textEditor, focus);
        }
        if (m_qrBrowser != nullptr) {
            return focusInside(m_qrBrowser, focus);
        }
        return m_ocrPresentation != nullptr && !focusInside(m_textEditorContainer, focus) &&
               !focusInside(m_formattedTextLayer, focus);
    };

    ShortcutManager::Binding selectAll;
    selectAll.id = QStringLiteral("recognition.select_all");
    selectAll.keyCombinations = standardCombinations(QKeySequence::SelectAll);
    selectAll.allowedAdditionalModifiers = Qt::ShiftModifier | Qt::AltModifier | Qt::KeypadModifier;
    selectAll.priority = ShortcutManager::StandardPriority::WindowCommand;
    selectAll.canActivate = recognitionCommandsAllowed;
    selectAll.activate = [this](const auto&) {
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
        if (m_conversionView != nullptr) {
            m_conversionView->selectAll();
            return true;
        }
#endif
#if SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
        if (m_qrBrowser != nullptr) {
            m_qrBrowser->selectAll();
            return true;
        }
#endif
        if (m_ocrPresentation == nullptr) {
            return false;
        }
        cancelLineBoxSelection();
        const quint64 previousRevision = m_ocrPresentation->selectionRevision();
        m_ocrPresentation->selectAll();
        if (m_ocrPresentation->selectionRevision() != previousRevision) {
            updateOcrSelection();
        }
        return true;
    };
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(selectAll)));

    ShortcutManager::Binding copy;
    copy.id = QStringLiteral("recognition.copy");
    copy.keyCombinations = standardCombinations(QKeySequence::Copy);
    copy.allowedAdditionalModifiers = Qt::ShiftModifier | Qt::AltModifier | Qt::KeypadModifier;
    copy.priority = ShortcutManager::StandardPriority::WindowCommand;
    copy.canActivate = copyCommandsAllowed;
    copy.activate = [this]([[maybe_unused]] const ShortcutManager::ActivationContext& context) {
#ifdef Q_OS_WIN
        if (context.event != nullptr &&
            context.event->keyCombination() ==
                QKeyCombination(Qt::ControlModifier | Qt::KeypadModifier, Qt::Key_Insert)) {
            // Consume keypad Ctrl+Insert so another shortcut cannot handle it.
            return true;
        }
#endif
        // A selection in a rendered preview uses its own clipboard format.
        const bool preview = (m_recognizedDocument && m_textEditor->textCursor().hasSelection())
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
                             || (m_conversionView && m_conversionView->hasTextSelection())
#endif
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
                             || m_latexDocument
#endif
            ;
        static_cast<void>(requestCopy(preview ? ScreenshotRecognitionCopy::Preview
                                              : ScreenshotRecognitionCopy::Result));
        return true;
    };
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(copy)));

    const auto textEditorWritable = [this](const ShortcutManager::ActivationContext& context) {
        // Embedded recognition shares its host's top-level shortcut scope. The focused
        // editor identifies which recognition surface owns the text history command.
        return context.scopeWindow == window() && m_textEditor != nullptr &&
               !m_textEditor->isReadOnly() && focusInside(m_textEditor, context.focusWidget);
    };
    ShortcutManager::Binding undo;
    undo.id = QStringLiteral("recognition.text.undo");
    undo.keyCombinations = standardCombinations(QKeySequence::Undo);
    undo.priority = ShortcutManager::StandardPriority::WindowCommand;
    undo.canActivate = textEditorWritable;
    undo.activate = [this](const auto&) {
        const auto callback = m_actions.handleUndoTextEdit;
        callback();
        return true;
    };
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(undo)));

    ShortcutManager::Binding redo;
    redo.id = QStringLiteral("recognition.text.redo");
    redo.keyCombinations = standardCombinations(QKeySequence::Redo);
    redo.priority = ShortcutManager::StandardPriority::WindowCommand;
    redo.canActivate = textEditorWritable;
    redo.activate = [this](const auto&) {
        const auto callback = m_actions.handleRedoTextEdit;
        callback();
        return true;
    };
    static_cast<void>(m_shortcutManager->addBinding(this, std::move(redo)));
}

void ScreenshotRecognitionWindow::setTextEditorEditingEnabled(bool enabled) {
    m_textEditorEditingEnabled = enabled;
    if (m_textEditor != nullptr) {
        m_textEditor->setReadOnly(m_recognizedDocument || !enabled || m_textEditorStreaming);
    }
}

void ScreenshotRecognitionWindow::setTextEditorStreaming(bool streaming) {
    m_textEditorStreaming = streaming;
    if (m_textEditor != nullptr) {
        m_textEditor->setReadOnly(m_recognizedDocument || streaming || !m_textEditorEditingEnabled);
    }
    if (m_textEditorSpin != nullptr) {
        m_textEditorSpin->setSpinning(streaming);
        m_textEditorSpin->setVisible(streaming);
        if (streaming) {
            updateTextEditorSpinGeometry();
            m_textEditorSpin->raise();
        }
    }
}

void ScreenshotRecognitionWindow::hideTextEditor() {
    m_recognizedDocument.reset();
    [[maybe_unused]] const auto previousOwner = std::exchange(m_textEditorDocumentOwner, {});
    clearLatexPreview();
    if (m_textEditor == nullptr) {
        return;
    }
    // Detaching the document can emit textChanged with an empty editor. This is
    // teardown, not a user edit, so do not forward it to the OCR draft cache.
    {
        const QSignalBlocker blocker(m_textEditor);
        m_textEditor->setDocument(nullptr);
    }
    m_stack->removeWidget(m_textEditorContainer);
    delete m_textEditorContainer;
    m_textEditorContainer = nullptr;
    m_textEditor = nullptr;
    m_textEditorSpin = nullptr;
    m_stack->setCurrentWidget(m_textLayer);
}

void ScreenshotRecognitionWindow::showQrContents(const QStringList& contents, bool detectLinks) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (detectLinks && !snow_shot::app::edition::qrRecognition)
        return;
    clearImageConversion();
    hideTextEditor();
    clearFormattedText();
    clearOcrPresentation();
    clearTableSession();
    if (m_qrBrowser == nullptr) {
        m_qrBrowser = new QTextBrowser(this);
        m_qrBrowser->setObjectName(QStringLiteral("screenshotQrContents"));
        m_qrBrowser->setFrameStyle(QFrame::NoFrame);
        m_qrBrowser->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        m_qrBrowser->setContentsMargins(0, 0, 0, 0);
        m_qrBrowser->setLineWrapMode(QTextEdit::WidgetWidth);
        m_qrBrowser->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_qrBrowser->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_qrBrowser->setVerticalScrollBar(
            new adqt::widgets::AdScrollBar(Qt::Vertical, m_qrBrowser));
        m_qrBrowser->setOpenLinks(false);
        m_qrBrowser->setOpenExternalLinks(false);
        m_qrBrowser->setTextInteractionFlags(Qt::TextBrowserInteraction);
        m_qrBrowser->setContextMenuPolicy(Qt::CustomContextMenu);
        m_stack->addWidget(m_qrBrowser);
        installSelectionResizeEventFilters(m_qrBrowser);
        connect(m_qrBrowser, &QTextBrowser::anchorClicked, this, [this](const QUrl& url) {
            const auto callback = m_actions.handleLinkActivated;
            const QUrl payload = url;
            callback(payload);
        });
        connect(m_qrBrowser, &QWidget::customContextMenuRequested, this,
                [this](const QPoint& position) {
                    showQrContextMenu(m_qrBrowser->viewport()->mapToGlobal(position));
                });
    }

    const adqt::theme::ThemeMapToken theme =
        adqt::theme::ThemeManager::instance().resolveTheme(m_qrBrowser);
    const QMargins contentMargins = adTextAreaContentMargins(theme);
    m_qrBrowser->setStyleSheet(
        QStringLiteral("QTextBrowser#screenshotQrContents { border: none; border-radius: 0; "
                       "padding: %1px %2px; background-color: palette(base); }")
            .arg(contentMargins.top())
            .arg(contentMargins.left()));

    m_qrDetectLinks = detectLinks;
    m_qrBrowser->setAccessibleName(detectLinks ? tr("Barcode recognition result")
                                               : tr("LaTeX formula source"));
    QTextDocument* document = m_qrBrowser->document();
    document->clear();
    m_qrSource = contents.join(QLatin1Char('\n'));
    m_qrSourceOffsets = {0};
    document->setDocumentMargin(0.0);
    QFont browserFont = theme.appFont.family().isEmpty() ? m_qrBrowser->font() : theme.appFont;
    browserFont.setPixelSize(qRound(theme.fontSize));
    m_qrBrowser->setFont(browserFont);
    document->setDefaultFont(browserFont);

    QTextCursor cursor(document);
    QTextCharFormat plainFormat;
    plainFormat.setFont(browserFont);
    QTextCharFormat linkFormat = plainFormat;
    linkFormat.setAnchor(true);
    linkFormat.setFontUnderline(true);
    linkFormat.setForeground(theme.colorLink);

    for (qsizetype index = 0; index < contents.size(); ++index) {
        if (index > 0) {
            cursor.insertBlock();
            m_qrSourceOffsets.append(m_qrSourceOffsets.constLast() + 1);
        }
        const QString content = contents.at(index);
        const qsizetype sourceOffset = m_qrSourceOffsets.constLast();
        for (qsizetype position = 0; position < content.size(); ++position) {
            // QTextDocument stores CRLF as one position and preserves other character
            // positions. Map each payload separately from the inserted separator.
            if (content.at(position) == QLatin1Char('\r') && position + 1 < content.size() &&
                content.at(position + 1) == QLatin1Char('\n')) {
                ++position;
            }
            m_qrSourceOffsets.append(sourceOffset + position + 1);
        }
        const QString trimmed = content.trimmed();
        QUrl url;
        if (detectLinks && !trimmed.isEmpty() && isHttpUrl(trimmed, &url)) {
            const qsizetype start = content.indexOf(trimmed);
            cursor.insertText(content.left(start), plainFormat);
            linkFormat.setAnchorHref(url.toString(QUrl::FullyEncoded));
            cursor.insertText(trimmed, linkFormat);
            cursor.insertText(content.mid(start + trimmed.size()), plainFormat);
        } else {
            cursor.insertText(content, plainFormat);
        }
    }
    cursor.movePosition(QTextCursor::Start);
    m_qrBrowser->setTextCursor(cursor);
    // Present the decoded payload fully selected so a plain Ctrl+C copies
    // every payload without requiring a manual Select All first.
    m_qrBrowser->selectAll();
    m_stack->setCurrentWidget(m_qrBrowser);
    if (!m_showOriginalImage) {
        m_qrBrowser->setFocus(Qt::OtherFocusReason);
    }
#else
    Q_UNUSED(contents)
    Q_UNUSED(detectLinks)
#endif
}

void ScreenshotRecognitionWindow::clearQrContents() {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (m_qrBrowser == nullptr) {
        return;
    }
    m_stack->removeWidget(m_qrBrowser);
    delete m_qrBrowser;
    m_qrBrowser = nullptr;
    m_qrSource.clear();
    m_qrSourceOffsets.clear();
    m_stack->setCurrentWidget(m_textLayer);
#endif
}

void ScreenshotRecognitionWindow::showImageConversion(SnowShotImageConversionFormat format,
                                                      const QString& source, bool busy,
                                                      const QString& error) {
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
    if (m_conversionView == nullptr) {
        hideTextEditor();
        clearFormattedText();
        clearOcrPresentation();
        clearTableSession();
        clearQrContents();
        m_conversionView = new ScreenshotImageConversionView(this);
        m_conversionView->setCopyRequestHandler(
            [this] { return requestCopy(ScreenshotRecognitionCopy::Preview); });
        m_stack->addWidget(m_conversionView);
        installSelectionResizeEventFilters(m_conversionView);
        connect(m_conversionView, &ScreenshotImageConversionView::retryRequested, this,
                &ScreenshotRecognitionWindow::imageConversionRetryRequested);
        connect(m_conversionView, &ScreenshotImageConversionView::linkActivated, this,
                [this](const QUrl& url) {
                    const auto callback = m_actions.handleLinkActivated;
                    const QUrl payload = url;
                    callback(payload);
                });
        if (!m_showOriginalImage) {
            m_conversionView->setFocus(Qt::OtherFocusReason);
        }
    }
    m_conversionView->setContent(format, source, busy, error);
    m_stack->setCurrentWidget(m_conversionView);
#else
    Q_UNUSED(format)
    Q_UNUSED(source)
    Q_UNUSED(busy)
    Q_UNUSED(error)
#endif
}

void ScreenshotRecognitionWindow::clearImageConversion() {
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
    if (m_conversionView != nullptr) {
        m_stack->removeWidget(m_conversionView);
        delete m_conversionView;
        m_conversionView = nullptr;
        m_stack->setCurrentWidget(m_textLayer);
    }
#endif
}

void ScreenshotRecognitionWindow::showRecognitionError(const QString& error) {
    clearRecognitionError();
    m_recognitionErrorPage = new QWidget(m_contentContainer);
    m_recognitionErrorPage->setObjectName(QStringLiteral("screenshotRecognitionError"));
    auto* layout = new QVBoxLayout(m_recognitionErrorPage);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->addStretch();
    auto* alert = new adqt::widgets::AdAlert(m_recognitionErrorPage);
    alert->setSeverity(adqt::widgets::AdAlert::Severity::Error);
    alert->setText(error);
    m_recognitionRetry = new adqt::widgets::AdButton(alert);
    m_recognitionRetry->setObjectName(QStringLiteral("screenshotRecognitionRetry"));
    m_recognitionRetry->setText(tr("Retry"));
    m_recognitionRetry->setAccessibleName(tr("Retry recognition"));
    alert->setActionsWidget(m_recognitionRetry);
    connect(m_recognitionRetry, &adqt::widgets::AdButton::clicked, this,
            &ScreenshotRecognitionWindow::recognitionRetryRequested);
    layout->addWidget(alert);
    layout->addStretch();
    m_stack->addWidget(m_recognitionErrorPage);
    m_stack->setCurrentWidget(m_recognitionErrorPage);
}

void ScreenshotRecognitionWindow::clearRecognitionError() {
    if (!m_recognitionErrorPage)
        return;
    m_stack->removeWidget(m_recognitionErrorPage);
    // Retry may synchronously replace this page from its own clicked handler.
    m_recognitionErrorPage->hide();
    m_recognitionErrorPage->deleteLater();
    m_recognitionErrorPage = nullptr;
    m_recognitionRetry = nullptr;
    m_stack->setCurrentWidget(m_textLayer);
}

bool ScreenshotRecognitionWindow::copyVisibleContentToClipboard() {
    return requestCopy(ScreenshotRecognitionCopy::Preview);
}

bool ScreenshotRecognitionWindow::requestCopy(ScreenshotRecognitionCopy intent) {
    const QPointer<ScreenshotRecognitionWindow> self(this);
    const auto owner = m_sessionOwner;
    const auto token = m_attachmentToken;
    if (!commandAttachmentMatches(owner, token) || m_recognitionErrorPage)
        return false;
    const auto published = [self, owner, token, intent] {
        if (intent == ScreenshotRecognitionCopy::Result && self &&
            self->commandAttachmentMatches(owner, token)) {
            const auto completed = self->m_actions.resultCopied;
            completed();
        }
    };
    if (const auto copy = m_sessionCallbacks.copy)
        return copy(intent, m_ocrPresentation.get(), published);

    auto* clipboard = QApplication::clipboard();
    if (!clipboard)
        return false;
    const auto publication = ScreenshotClipboardService::reservePublication(clipboard);
    m_previewCommit.cancel();
    const auto active = m_sessionCallbacks.translationActive;
    const auto provider = m_sessionCallbacks.translationClipboard;
    const bool translating =
        intent != ScreenshotRecognitionCopy::TableSelection && owner && active && active();
    if (!self || !commandAttachmentMatches(owner, token))
        return false;
    std::unique_ptr<QMimeData> mime;
    if (intent == ScreenshotRecognitionCopy::TableSelection)
        mime = tableSelectionClipboardMimeData();
    else
        mime = translating ? (provider ? provider() : nullptr) : previewClipboardMimeData();
    if (!self || !commandAttachmentMatches(owner, token) || !mime)
        return false;
    auto handle = ScreenshotClipboardService::publishMimeData(
        clipboard, this, std::move(mime), publication, [published](const auto& result) {
            if (result.published())
                published();
        });
    if (self && commandAttachmentMatches(owner, token) &&
        !ScreenshotClipboardService::publicationSuperseded(publication))
        m_previewCommit = std::move(handle);
    else
        handle.cancel();
    return true;
}

std::unique_ptr<QMimeData> ScreenshotRecognitionWindow::tableSelectionClipboardMimeData() const {
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (!m_showOriginalImage && m_tableEditor && m_stack->currentWidget() == m_tableEditor)
        return m_tableEditor->selectedCellsClipboardMimeData();
#endif
    return {};
}

std::unique_ptr<QMimeData> ScreenshotRecognitionWindow::previewClipboardMimeData() const {
    if (m_recognitionErrorPage)
        return {};
#if SNOW_SHOT_ENABLE_IMAGE_CONVERSION
    if (m_conversionView)
        return m_conversionView->clipboardMimeData();
#endif
    if (auto selected = textSelectionClipboardMimeData()) {
        if (m_textEditor && m_stack->currentWidget() == m_textEditorContainer &&
            !m_recognizedDocument
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
            && !m_latexDocument
#endif
        )
            selected->setHtml(QTextDocumentFragment(m_textEditor->textCursor()).toHtml());
        return selected;
    }
#if SNOW_SHOT_ENABLE_TABLE_RECOGNITION
    if (m_tableEditor)
        return m_tableEditor->clipboardMimeData();
#endif
    const auto textMime = [](const QString& text) {
        auto mime = std::make_unique<QMimeData>();
        mime->setText(text);
        return mime;
    };
    QString text;
    bool contentAvailable = false;
    if (m_textEditor != nullptr) {
        contentAvailable = true;
        const QTextCursor cursor = m_textEditor->textCursor();
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
        if (m_latexDocument) {
            return textMime(cursor.hasSelection()
                                ? currentLatexSource(cursor.selectionStart(), cursor.selectionEnd())
                                : currentLatexSource());
        }
#endif
        text = cursor.hasSelection() ? QTextDocumentFragment(cursor).toPlainText()
                                     : m_textEditor->toPlainText();
    }
#if SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    else if (m_qrBrowser != nullptr) {
        return textMime(m_qrSource);
    }
#endif
    else if (m_ocrPresentation != nullptr) {
        contentAvailable = true;
        if (m_ocrPresentation->hasTextSelection()) {
            text = m_ocrPresentation->selectedText();
        } else if (m_ocrCopyDefaultsEnabled) {
            const snow_shot::storage::TextRecognitionSettings settings;
            text = snow_shot::presentation::applyOcrTextTransforms(
                *m_ocrPresentation, settings.defaultFormatting(), settings.defaultPunctuation());
        } else {
            text = snow_shot::presentation::originalOcrText(*m_ocrPresentation);
        }
    }
    if (!contentAvailable) {
        return {};
    }
    text.replace(QChar::ParagraphSeparator, QLatin1Char('\n'));
    return textMime(text);
}

bool ScreenshotRecognitionWindow::activeContentOwnsContextMenu(const QObject* watched) const {
    const auto* widget = qobject_cast<const QWidget*>(watched);
    return widget != nullptr &&
           ((widget == this && !m_showOriginalImage && m_ocrPresentation != nullptr) ||
            focusInside(m_conversionView, widget) || focusInside(m_qrBrowser, widget) ||
            (m_textEditorEditingEnabled && focusInside(m_textEditor, widget)) ||
            focusInside(m_tableEditor, widget));
}

void ScreenshotRecognitionWindow::showOcrContextMenu(const QPoint& globalPosition) {
    if (m_ocrPresentation == nullptr) {
        return;
    }
    auto* menu = new adqt::widgets::AdContextMenu(this);
    menu->setDeleteOnHide();
    populateOcrContextMenu(*menu);
    menu->popupAt(globalPosition);
}

void ScreenshotRecognitionWindow::populateOcrContextMenu(adqt::widgets::AdContextMenu& menu) {
    if (!m_ocrPresentation)
        return;
    menu.setObjectName(QStringLiteral("screenshotOcrContextMenu"));
    QAction* copy = menu.addItem(tr("Copy"), adqt::icons::antd::outlined::Copy());
    copy->setObjectName(QStringLiteral("screenshotOcrCopyAction"));
    QAction* selectAll = menu.addItem(tr("Select all"), adqt::icons::antd::outlined::Select());
    const auto owner = m_sessionOwner;
    const auto token = m_attachmentToken;
    copy->setEnabled(commandAttachmentMatches(owner, token));
    selectAll->setEnabled(!m_ocrPresentation->lines.isEmpty());
    connect(copy, &QAction::triggered, this, [this, owner, token] {
        if (commandAttachmentMatches(owner, token))
            static_cast<void>(copyVisibleContentToClipboard());
    });
    connect(selectAll, &QAction::triggered, this, [this, owner, token]() {
        if (!commandAttachmentMatches(owner, token) || m_ocrPresentation == nullptr) {
            return;
        }
        const quint64 previousRevision = m_ocrPresentation->selectionRevision();
        m_ocrPresentation->selectAll();
        if (m_ocrPresentation->selectionRevision() != previousRevision) {
            updateOcrSelection();
        }
    });
}

void ScreenshotRecognitionWindow::showQrContextMenu(const QPoint& globalPosition) {
#if SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (m_qrBrowser == nullptr) {
        return;
    }
    auto* menu = new adqt::widgets::AdContextMenu(this);
    menu->setDeleteOnHide();
    menu->setObjectName(QStringLiteral("screenshotQrContextMenu"));
    QAction* copy = menu->addItem(tr("Copy"), adqt::icons::antd::outlined::Copy());
    QAction* selectAll = menu->addItem(tr("Select all"), adqt::icons::antd::outlined::Select());
    const auto owner = m_sessionOwner;
    const auto token = m_attachmentToken;
    copy->setEnabled(commandAttachmentMatches(owner, token));
    selectAll->setEnabled(!m_qrBrowser->document()->isEmpty());
    connect(copy, &QAction::triggered, this, [this, owner, token] {
        if (commandAttachmentMatches(owner, token))
            static_cast<void>(copyVisibleContentToClipboard());
    });
    connect(selectAll, &QAction::triggered, m_qrBrowser, &QTextBrowser::selectAll);
    menu->popupAt(globalPosition);
#else
    Q_UNUSED(globalPosition)
#endif
}

void ScreenshotRecognitionWindow::showTextEditorContextMenu(const QPoint& globalPosition) {
    if (m_textEditor == nullptr) {
        return;
    }
    QPointer<adqt::widgets::AdContextMenu> menu = new adqt::widgets::AdContextMenu(this);
    menu->setDeleteOnHide();
    populateTextEditorContextMenu(*menu);
    if (menu)
        menu->popupAt(globalPosition);
}

void ScreenshotRecognitionWindow::populateTextEditorContextMenu(
    adqt::widgets::AdContextMenu& menu) {
    if (!m_textEditor)
        return;
    menu.setObjectName(QStringLiteral("screenshotTextEditorContextMenu"));
    QAction* copy = menu.addItem(tr("Copy"), adqt::icons::antd::outlined::Copy());
    copy->setObjectName(QStringLiteral("screenshotRecognitionCopyAction"));
    copy->setEnabled(false);
    QAction* cut = menu.addItem(tr("Cut"), adqt::icons::antd::outlined::Scissor());
    QAction* paste = menu.addItem(tr("Paste"), adqt::icons::antd::outlined::Snippets());
    QAction* remove = menu.addItem(tr("Delete"), adqt::icons::antd::outlined::IconDelete());
    menu.addSeparator();
    QAction* selectAll = menu.addItem(tr("Select all"), adqt::icons::antd::outlined::Select());

    const QPointer<ScreenshotRecognitionWindow> lifetime(this);
    const auto owner = m_sessionOwner;
    const auto token = m_attachmentToken;
    const bool hasSelection = m_textEditor->textCursor().hasSelection();
    const bool writable = !m_textEditor->isReadOnly();
    const bool translationCopy = translationCopyActive();
    if (!lifetime || !commandAttachmentMatches(owner, token))
        return;
    copy->setEnabled(hasSelection || (translationCopy && !m_textEditor->document()->isEmpty()));
    cut->setEnabled(writable && hasSelection);
    paste->setEnabled(writable && m_textEditor->canPaste());
    remove->setEnabled(writable && hasSelection);
    selectAll->setEnabled(!m_textEditor->document()->isEmpty());

    connect(copy, &QAction::triggered, m_textEditor, [this, owner, token]() {
        if (!commandAttachmentMatches(owner, token))
            return;
        static_cast<void>(copyVisibleContentToClipboard());
    });
    connect(cut, &QAction::triggered, m_textEditor, &QTextEdit::cut);
    connect(paste, &QAction::triggered, m_textEditor, &QTextEdit::paste);
    connect(remove, &QAction::triggered, this, [this]() {
        if (m_textEditor == nullptr || m_textEditor->isReadOnly()) {
            return;
        }
        QTextCursor cursor = m_textEditor->textCursor();
        if (cursor.hasSelection()) {
            cursor.removeSelectedText();
            m_textEditor->setTextCursor(cursor);
        }
    });
    connect(selectAll, &QAction::triggered, m_textEditor, &QTextEdit::selectAll);
}

void ScreenshotRecognitionWindow::focusOutEvent(QFocusEvent* event) {
    cancelLineBoxSelection();
    const bool preserve = m_textSelectionFocusPreserver &&
                          (m_textSelectionFocusPreserver(QApplication::focusWidget()) ||
                           m_textSelectionFocusPreserver(QApplication::activePopupWidget()) ||
                           m_textSelectionFocusPreserver(QApplication::activeWindow()));
    if (m_ocrPresentation != nullptr && event->reason() != Qt::PopupFocusReason && !preserve) {
        m_textSelectionPointerActive = false;
        const quint64 previousRevision = m_ocrPresentation->selectionRevision();
        m_ocrPresentation->clearTextSelection();
        if (m_ocrPresentation->selectionRevision() != previousRevision) {
            updateOcrSelection();
        }
    }
    QWidget::focusOutEvent(event);
}

ScreenshotSelectionDragMode ScreenshotRecognitionWindow::selectionResizeDragModeAtLocalPoint(
    const QPointF& localPosition) const {
    const auto callback = m_actions.selectionResizeDragModeAtGlobalPosition;
    return callback(mapToGlobal(localPosition));
}

Qt::CursorShape
ScreenshotRecognitionWindow::cursorForSelectionResize(ScreenshotSelectionDragMode dragMode) {
    switch (dragMode) {
    case ScreenshotSelectionDragMode::TopLeft:
    case ScreenshotSelectionDragMode::BottomRight:
        return Qt::SizeFDiagCursor;
    case ScreenshotSelectionDragMode::TopRight:
    case ScreenshotSelectionDragMode::BottomLeft:
        return Qt::SizeBDiagCursor;
    case ScreenshotSelectionDragMode::Top:
    case ScreenshotSelectionDragMode::Bottom:
        return Qt::SizeVerCursor;
    case ScreenshotSelectionDragMode::Right:
    case ScreenshotSelectionDragMode::Left:
        return Qt::SizeHorCursor;
    case ScreenshotSelectionDragMode::All:
        return Qt::SizeAllCursor;
    case ScreenshotSelectionDragMode::None:
    case ScreenshotSelectionDragMode::Marquee:
    default:
        return Qt::ArrowCursor;
    }
}

void ScreenshotRecognitionWindow::updateSelectionResizeCursor(const QPointF& localPosition) {
    const QPointer<ScreenshotRecognitionWindow> lifetime(this);
    const ScreenshotSelectionDragMode dragMode = selectionResizeDragModeAtLocalPoint(localPosition);
    if (!lifetime)
        return;
    if (dragMode != ScreenshotSelectionDragMode::None) {
        setCursor(cursorForSelectionResize(dragMode));
        return;
    }
    const auto hit = textHitAt(localPosition);
    if (hit != TextHit::None)
        setCursor(hit == TextHit::Text ? Qt::IBeamCursor : Qt::ArrowCursor);
    else
        unsetCursor();
}

bool ScreenshotRecognitionWindow::handleSelectionResizeEvent(QObject* watched, QEvent* event) {
    if (lineBoxSelectionActive()) {
        return false;
    }
    if (event == nullptr ||
        (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseMove &&
         event->type() != QEvent::MouseButtonRelease)) {
        return false;
    }

    auto* mouseEvent = static_cast<QMouseEvent*>(event);
    const QPointF globalPosition = mouseEvent->globalPosition();
    const QPointF localPosition = mapFromGlobal(globalPosition);
    const QPointer<ScreenshotRecognitionWindow> lifetime(this);
    const QPointer<QObject> watchedLifetime(watched);
    const bool wasAccepted = mouseEvent->isAccepted();
    // Action callbacks can retire either the recognition window or the editor receiving this
    // event. Stop Qt from propagating through that receiver before entering client code.
    mouseEvent->accept();
    const auto survived = [&] { return lifetime && (watched == nullptr || watchedLifetime); };

    if (event->type() == QEvent::MouseButtonPress && mouseEvent->button() == Qt::LeftButton) {
        const auto hitTest = m_actions.selectionResizeDragModeAtGlobalPosition;
        const ScreenshotSelectionDragMode dragMode = hitTest(globalPosition);
        if (!survived())
            return true;
        if (dragMode == ScreenshotSelectionDragMode::None) {
            mouseEvent->setAccepted(wasAccepted);
            return false;
        }
        const auto callback = m_actions.beginSelectionResizeAtGlobalPosition;
        // Beginning a resize clears recognition content and can delete the pressed viewport.
        // Keep the entire mouse gesture on the surviving window before invoking that callback.
        grabMouse();
        const bool started = callback(globalPosition);
        if (!lifetime)
            return true;
        if (!started) {
            releaseMouse();
            if (!survived())
                return true;
            mouseEvent->setAccepted(wasAccepted);
            return false;
        }
        m_selectionResizeActive = true;
        setCursor(cursorForSelectionResize(dragMode));
        mouseEvent->accept();
        return true;
    }

    if (event->type() == QEvent::MouseMove) {
        if (m_selectionResizeActive) {
            const auto callback = m_actions.updateSelectionResizeAtGlobalPosition;
            callback(globalPosition);
            return true;
        }
        // A held-button move can belong to the pin or one of the embedded controls.
        // Leave it to the receiver without replacing the host's cursor with hover feedback.
        if (m_presentationMode == PresentationMode::EmbeddedChild &&
            mouseEvent->buttons() != Qt::NoButton && !textSelectionActive()) {
            mouseEvent->setAccepted(wasAccepted);
            return false;
        }
        updateSelectionResizeCursor(localPosition);
        if (!survived())
            return true;
        const auto dragMode = selectionResizeDragModeAtLocalPoint(localPosition);
        if (!survived())
            return true;
        if (dragMode != ScreenshotSelectionDragMode::None) {
            return true;
        }
        mouseEvent->setAccepted(wasAccepted);
        return false;
    }

    if (event->type() == QEvent::MouseButtonRelease && mouseEvent->button() == Qt::LeftButton &&
        m_selectionResizeActive) {
        m_selectionResizeActive = false;
        releaseMouse();
        unsetCursor();
        // Restoring recognition can replace this window. Finish all local state changes and
        // copy callbacks before handing control back to the selection controller.
        const auto finishSelectionResize = m_actions.finishSelectionResizeAtGlobalPosition;
        const auto selectionResizeFinished = m_actions.selectionResizeFinished;
        mouseEvent->accept();
        finishSelectionResize(globalPosition);
        selectionResizeFinished();
        return true;
    }
    mouseEvent->setAccepted(wasAccepted);
    return false;
}

bool ScreenshotRecognitionWindow::forwardFormattedTextPointerEvent(QObject* watched,
                                                                   QEvent* event) {
    if (!event || !m_selectionOnly || !m_formattedTextLayer ||
        watched != m_formattedTextLayer->viewport() || textSelectionActive()) {
        return false;
    }
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
    case QEvent::MouseMove:
    case QEvent::MouseButtonRelease:
        break;
    default:
        return false;
    }
    auto* mouse = static_cast<QMouseEvent*>(event);
    const QPointF local = m_formattedTextLayer->viewport()->mapTo(this, mouse->position());
    // The host already checked its bindings. Forward only blank space so a replayed
    // modified press on text reaches the document when the drag threshold is crossed.
    if (!isOcrBackgroundAt(local)) {
        return false;
    }
    QMouseEvent forwarded(mouse->type(), local, mapTo(window(), local), mouse->globalPosition(),
                          mouse->button(), mouse->buttons(), mouse->modifiers(), mouse->source(),
                          mouse->pointingDevice());
    forwarded.setTimestamp(mouse->timestamp());
    forwarded.ignore();
    const bool handled = QCoreApplication::sendEvent(this, &forwarded);
    // The host action can delete the formatted viewport (for example, entering thumbnail mode).
    // Consume accepted events without accessing the viewport again.
    // Host event filters can handle a controlled move without setting the accepted flag.
    if (!handled && !forwarded.isAccepted()) {
        return false;
    }
    event->accept();
    return true;
}

bool ScreenshotRecognitionWindow::eventFilter(QObject* watched, QEvent* event) {
#ifdef Q_OS_WIN
    if (watched == this && event && m_screenshotToolbar &&
        (event->type() == QEvent::WindowActivate || event->type() == QEvent::ZOrderChange)) {
        // Reorder after Qt and Windows finish activating or raising the OCR window.
        QTimer::singleShot(0, this, [this] {
            if (isVisible() && m_screenshotToolbar && m_screenshotToolbar->isVisible())
                m_screenshotToolbar->raise();
        });
    }
#endif
    if (m_presentationMode == PresentationMode::EmbeddedChild && m_embeddedPointerEventHandler &&
        m_embeddedPointerEventHandler(watched, event))
        return true;
    if (event != nullptr && event->type() == QEvent::Resize && watched == m_contentContainer &&
        m_modelThinkingActive && m_modelThinkingReadout) {
        m_modelThinkingReadout->layoutIn(m_contentContainer->rect());
        if (m_modelThinkingReadout->isHidden())
            m_modelThinkingReadout->showPersistent();
    }
    if (event != nullptr &&
        (watched == this || watched == window() || watched == m_originalImagePreviewHost ||
         watched == m_originalImagePreviewHostHandle)) {
        switch (event->type()) {
        case QEvent::Hide:
        case QEvent::Close:
        case QEvent::WindowDeactivate:
        case QEvent::UngrabMouse:
            cancelPointerTextSelection();
            cancelLineBoxSelection();
            break;
        case QEvent::ScreenChangeInternal:
        case QEvent::DevicePixelRatioChange:
            cancelLineBoxSelection();
            break;
        default:
            break;
        }
    }
    if (watched == m_originalImagePreview) {
        return QWidget::eventFilter(watched, event);
    }
    if (event != nullptr && (watched == this || watched == m_originalImagePreviewHost ||
                             watched == m_originalImagePreviewHostHandle)) {
        switch (event->type()) {
        case QEvent::Hide:
        case QEvent::Close:
            destroyOriginalImagePreview();
            refreshOriginalImagePreview();
            break;
        case QEvent::Show:
        case QEvent::Move:
        case QEvent::Resize:
        case QEvent::WindowStateChange:
        case QEvent::ScreenChangeInternal:
        case QEvent::DevicePixelRatioChange:
        case QEvent::WinIdChange:
        case QEvent::PlatformSurface:
            refreshOriginalImagePreview();
            break;
        default:
            break;
        }
    }
    if (event != nullptr && event->type() == QEvent::ChildAdded) {
        const auto* childEvent = static_cast<const QChildEvent*>(event);
        if (auto* childWidget = qobject_cast<QWidget*>(childEvent->child());
            childWidget != nullptr) {
            installSelectionResizeEventFilters(childWidget);
        }
    }
    if (event != nullptr && event->type() == QEvent::ContextMenu && watched != this &&
        m_presentationMode == PresentationMode::EmbeddedChild &&
        !activeContentOwnsContextMenu(watched)) {
        auto* contextMenuEvent = static_cast<QContextMenuEvent*>(event);
        cancelLineBoxSelection();
        emit embeddedContextMenuRequested(contextMenuEvent->globalPos());
        contextMenuEvent->accept();
        return true;
    }
    if (handleSelectionResizeEvent(watched, event)) {
        return true;
    }
    if (forwardFormattedTextPointerEvent(watched, event)) {
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void ScreenshotRecognitionWindow::contextMenuEvent(QContextMenuEvent* event) {
    if (event == nullptr) {
        return;
    }
    cancelLineBoxSelection();
    if (!m_showOriginalImage && m_ocrPresentation != nullptr) {
        showOcrContextMenu(event->globalPos());
        event->accept();
        return;
    }
    if (m_presentationMode == PresentationMode::EmbeddedChild) {
        emit embeddedContextMenuRequested(event->globalPos());
        event->accept();
        return;
    }
    QWidget::contextMenuEvent(event);
}

void ScreenshotRecognitionWindow::mousePressEvent(QMouseEvent* event) {
    if (handleSelectionResizeEvent(this, event)) {
        return;
    }
    if (event != nullptr && event->button() == Qt::LeftButton && !m_showOriginalImage &&
        m_ocrPresentation != nullptr) {
        setFocus(Qt::MouseFocusReason);
        const QPointF canvasPosition = canvasPositionForLocalPoint(event->position());
        const ScreenshotOcrTextPosition textPosition =
            m_textLayer->textPositionAt(canvasPosition, false);
        if (boxSelectionEnabled() && event->modifiers() == Qt::NoModifier &&
            !textPosition.valid()) {
            cancelLineBoxSelection();
            m_lineBoxPressPosition = event->position();
            m_lineBoxThresholdReached = false;
            m_ocrPresentation->beginLineBoxSelection(canvasPosition);
            grabMouse();
            event->accept();
            return;
        }
        const quint64 previousRevision = m_ocrPresentation->selectionRevision();
        m_textSelectionPointerActive = textPosition.valid();
        m_ocrPresentation->beginTextSelection(textPosition);
        if (m_ocrPresentation->selectionRevision() != previousRevision ||
            m_textSelectionPointerActive) {
            updateOcrSelection();
        }
        event->accept();
        return;
    }
    QWidget::mousePressEvent(event);
}

void ScreenshotRecognitionWindow::mouseDoubleClickEvent(QMouseEvent* event) {
    if (event == nullptr) {
        return;
    }
    if (event->button() == Qt::LeftButton) {
        const QPointer<ScreenshotRecognitionWindow> lifetime(this);
        const bool wasAccepted = event->isAccepted();
        event->accept();
        if (m_selectionResizeActive)
            return;
        const auto dragMode = selectionResizeDragModeAtLocalPoint(event->position());
        if (!lifetime || dragMode != ScreenshotSelectionDragMode::None)
            return;
        event->setAccepted(wasAccepted);
    }
    if (event->button() != Qt::LeftButton || m_showOriginalImage || m_ocrPresentation == nullptr ||
        m_stack->currentWidget() != m_textLayer) {
        QWidget::mouseDoubleClickEvent(event);
        return;
    }

    const ScreenshotOcrTextPosition position =
        m_textLayer->textPositionAt(canvasPositionForLocalPoint(event->position()), false);
    if (!position.valid() || m_ocrPresentation->lines.at(position.lineIndex).text.isEmpty()) {
        QWidget::mouseDoubleClickEvent(event);
        return;
    }

    setFocus(Qt::MouseFocusReason);
    m_textSelectionPointerActive = true;
    m_ocrPresentation->beginTextSelection(ScreenshotOcrTextPosition{position.lineIndex, 0});
    m_ocrPresentation->updateTextSelection(ScreenshotOcrTextPosition{
        position.lineIndex,
        static_cast<int>(m_ocrPresentation->lines.at(position.lineIndex).text.size()),
    });
    m_ocrPresentation->finishTextSelection();
    updateOcrSelection();
    event->accept();
    static_cast<void>(copyVisibleContentToClipboard());
}

ScreenshotRecognitionWindow::TextHit
ScreenshotRecognitionWindow::textHitAt(const QPointF& localPosition) const {
    if (m_showOriginalImage || !rect().contains(localPosition.toPoint()))
        return TextHit::None;
    if (m_formattedTextLayer && m_stack->currentWidget() == m_formattedTextLayer)
        return m_formattedTextLayer->textAt(canvasPositionForLocalPoint(localPosition))
                   ? TextHit::Text
                   : TextHit::Background;
    if (m_ocrPresentation && m_stack->currentWidget() == m_textLayer)
        return m_textLayer->textPositionAt(canvasPositionForLocalPoint(localPosition), false)
                       .valid()
                   ? TextHit::Text
                   : TextHit::Background;
    return TextHit::None;
}

bool ScreenshotRecognitionWindow::isOcrBackgroundAt(const QPointF& localPosition) const {
    return !textSelectionActive() && textHitAt(localPosition) == TextHit::Background;
}

bool ScreenshotRecognitionWindow::boxSelectionEnabled() const {
    return isVisible() && !m_showOriginalImage && !m_selectionOnly &&
           m_ocrPresentation != nullptr && m_stack->currentWidget() == m_textLayer;
}

bool ScreenshotRecognitionWindow::lineBoxSelectionActive() const {
    return m_lineBoxPressPosition.has_value() ||
           (m_ocrPresentation != nullptr && m_ocrPresentation->lineBoxSelectionActive());
}

void ScreenshotRecognitionWindow::cancelLineBoxSelection() {
    const bool active = lineBoxSelectionActive();
    m_lineBoxPressPosition.reset();
    m_lineBoxThresholdReached = false;
    if (m_ocrPresentation != nullptr) {
        m_ocrPresentation->cancelLineBoxSelection();
        if (active) {
            updateOcrSelection();
        }
    }
    // Clear ownership before releaseMouse sends UngrabMouse back through the event filter.
    if (active && QWidget::mouseGrabber() == this && !m_selectionResizeActive) {
        releaseMouse();
    }
    if (active) {
        unsetCursor();
    }
}

void ScreenshotRecognitionWindow::updateLineBoxSelection(const QPointF& localPosition) {
    if (!m_lineBoxPressPosition || m_ocrPresentation == nullptr) {
        return;
    }
    const QPointF delta = localPosition - *m_lineBoxPressPosition;
    if (!m_lineBoxThresholdReached && delta.x() * delta.x() + delta.y() * delta.y() < 16.0) {
        return;
    }
    m_lineBoxThresholdReached = true;
    const QRectF rectangle(canvasPositionForLocalPoint(*m_lineBoxPressPosition),
                           canvasPositionForLocalPoint(localPosition));
    m_ocrPresentation->updateLineBoxSelection(rectangle.normalized());
    updateOcrSelection();
}

void ScreenshotRecognitionWindow::mouseMoveEvent(QMouseEvent* event) {
    if (event != nullptr && m_lineBoxPressPosition) {
        if (!event->buttons().testFlag(Qt::LeftButton)) {
            cancelLineBoxSelection();
        } else {
            updateLineBoxSelection(event->position());
            setCursor(snow_shot::presentation::crosshairCursor(devicePixelRatioF()));
            event->accept();
            return;
        }
    }
    if (handleSelectionResizeEvent(this, event)) {
        return;
    }
    if (event != nullptr && !m_showOriginalImage && m_ocrPresentation != nullptr) {
        if (m_ocrPresentation->textSelectionActive()) {
            const QPointF canvasPosition = canvasPositionForLocalPoint(event->position());
            const ScreenshotOcrTextPosition exactPosition =
                m_textLayer->textPositionAt(canvasPosition, false);
            const quint64 previousRevision = m_ocrPresentation->selectionRevision();
            m_ocrPresentation->updateTextSelection(
                exactPosition.valid() ? exactPosition
                                      : m_textLayer->textPositionAt(canvasPosition, true));
            if (m_ocrPresentation->selectionRevision() != previousRevision) {
                updateOcrSelection();
            }
        }
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void ScreenshotRecognitionWindow::mouseReleaseEvent(QMouseEvent* event) {
    if (event != nullptr && event->button() == Qt::LeftButton && m_lineBoxPressPosition) {
        updateLineBoxSelection(event->position());
        const bool boxDragged = m_lineBoxThresholdReached;
        m_lineBoxPressPosition.reset();
        m_lineBoxThresholdReached = false;
        if (boxDragged) {
            m_ocrPresentation->finishLineBoxSelection();
        } else {
            m_ocrPresentation->clearTextSelection();
        }
        updateOcrSelection();
        if (QWidget::mouseGrabber() == this) {
            releaseMouse();
        }
        updateSelectionResizeCursor(event->position());
        event->accept();
        return;
    }
    if (handleSelectionResizeEvent(this, event)) {
        return;
    }
    if (event != nullptr && event->button() == Qt::LeftButton && !m_showOriginalImage &&
        m_ocrPresentation != nullptr &&
        (m_ocrPresentation->textSelectionActive() || m_textSelectionPointerActive)) {
        m_ocrPresentation->updateTextSelection(
            m_textLayer->textPositionAt(canvasPositionForLocalPoint(event->position()), true));
        m_ocrPresentation->finishTextSelection();
        m_textSelectionPointerActive = false;
        updateOcrSelection();
        event->accept();
        return;
    }
    QWidget::mouseReleaseEvent(event);
}

void ScreenshotRecognitionWindow::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    if (m_presentationMode == PresentationMode::EmbeddedChild) {
        return;
    }
    // Windows excludes fully zero-alpha layered pixels from mouse hit testing.
    QPainter painter(this);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(rect(), QColor(0, 0, 0, 2));
}

void ScreenshotRecognitionWindow::resizeEvent(QResizeEvent* event) {
    cancelLineBoxSelection();
    QWidget::resizeEvent(event);
    synchronizeTextLayer();
    updateTextEditorSpinGeometry();
}

QPointF
ScreenshotRecognitionWindow::canvasPositionForLocalPoint(const QPointF& localPosition) const {
    bool invertible = false;
    const QTransform localToCanvas = canvasToLocalTransform().inverted(&invertible);
    return invertible ? localToCanvas.map(localPosition) : m_canvasSelection.topLeft();
}

QTransform ScreenshotRecognitionWindow::canvasToLocalTransform() const {
    const QRectF localRect(QPointF(0.0, 0.0), QSizeF(size()));
    if (!m_canvasSelection.isValid() || m_canvasSelection.isEmpty() || localRect.isEmpty()) {
        return {};
    }
    const QPolygonF canvasQuad({
        m_canvasSelection.topLeft(),
        m_canvasSelection.topRight(),
        m_canvasSelection.bottomRight(),
        m_canvasSelection.bottomLeft(),
    });
    const QPolygonF localQuad({
        localRect.topLeft(),
        localRect.topRight(),
        localRect.bottomRight(),
        localRect.bottomLeft(),
    });
    QTransform transform;
    return QTransform::quadToQuad(canvasQuad, localQuad, transform) ? transform : QTransform();
}

void ScreenshotRecognitionWindow::synchronizeTextLayer() {
    if (m_textLayer != nullptr) {
        m_textLayer->synchronize(canvasToLocalTransform(), rect());
    }
    if (m_formattedTextLayer != nullptr) {
        m_formattedTextLayer->synchronize(canvasToLocalTransform(), rect());
    }
    emit textSelectionGeometryChanged();
}

void ScreenshotRecognitionWindow::updateTextEditorSpinGeometry() {
    if (m_textEditorContainer == nullptr || m_textEditorSpin == nullptr) {
        return;
    }
    const QSize spinSize = m_textEditorSpin->sizeHint().expandedTo(QSize(20, 20));
    constexpr int margin = 12;
    m_textEditorSpin->setGeometry(m_textEditorContainer->width() - spinSize.width() - margin,
                                  m_textEditorContainer->height() - spinSize.height() - margin,
                                  spinSize.width(), spinSize.height());
}

void ScreenshotRecognitionWindow::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange && m_recognitionRetry) {
        m_recognitionRetry->setText(tr("Retry"));
        m_recognitionRetry->setAccessibleName(tr("Retry recognition"));
    }
#if SNOW_SHOT_ENABLE_QR_RECOGNITION || SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (event->type() == QEvent::LanguageChange && m_qrBrowser) {
        m_qrBrowser->setAccessibleName(m_qrDetectLinks ? tr("Barcode recognition result")
                                                       : tr("LaTeX formula source"));
    }
#endif
#if SNOW_SHOT_ENABLE_LATEX_RECOGNITION
    if (event->type() == QEvent::LanguageChange && m_latexPreviewEnabled && m_latexDocument &&
        m_textEditor)
        m_textEditor->setAccessibleName(tr("LaTeX formula source"));
#endif
#if SNOW_SHOT_ENABLE_DOCUMENT_RECOGNITION
    if (event->type() == QEvent::LanguageChange && m_recognizedDocument && m_textEditor)
        m_textEditor->setAccessibleName(tr("Recognized document"));
#endif
    if (event->type() == QEvent::LanguageChange && companionPreviewEnabled())
        refreshOriginalImagePreview();
}
