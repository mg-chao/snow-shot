// SPDX-License-Identifier: GPL-3.0-only
#include "snow_shot/presentation/components/collageeditorwidget.h"
#include "collagepreviewrows_p.h"
#include "snow_shot/shortcuts/shortcutresolver.h"
#include "collageimageediting_p.h"
#include "collagefreelayout_p.h"
#include "snow_draw_qt/snow_canvas_snapping.h"
#include <QPaintEvent>
#include "collagethumbnailactions_p.h"
#include "collageoriginalpreview_p.h"
#include "snow_shot/presentation/components/collagepdfpagegrid.h"
#include "snow_shot/presentation/components/collagepdfsettingswidget.h"
#include "snow_shot/presentation/components/collagepdftemplatewidget.h"
#include "snow_shot/presentation/components/colorswatchbutton.h"

#include "snow_shot/presentation/screenshotcanvascolorsampler.h"
#include "snow_shot/presentation/screenshotcanvascolorsamplerwindow.h"
#include "snow_shot/presentation/screenshotwheelinput.h"
#include "snow_shot/shortcuts/shortcutdisplayservice.h"
#include "snow_shot/presentation/screenshotexportcoordinator.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/components/overlaycontrolbutton.h"
#include "snow_shot/presentation/canvasstatusreadout.h"
#include "snow_shot/presentation/components/canvasactiontoolbar.h"
#include "snow_shot/presentation/components/canvascheckerboard.h"
#include "snow_shot/presentation/components/imagedropsurface.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/styles/imageformscrollstyle.h"
#include "snow_shot/presentation/styles/outputdescriptionstyle.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "antd_icons.h"
#include "icon_renderer.h"
#include "theme/theme_manager.h"
#include "widgets/button.h"
#include "widgets/color_picker.h"
#include "widgets/divider.h"
#include "widgets/form.h"
#include "widgets/input_number.h"
#include "widgets/segmented.h"
#include "snowimageqtcodec.h"
#include "snow_draw_qt/snow_canvas_image.h"

#include <QApplication>
#include <QCoreApplication>
#include <QColorSpace>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFocusEvent>
#include <QHideEvent>
#include <QShowEvent>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QMetaObject>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QRgba64>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWheelEvent>
#include "collageresourcebudget_p.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <vector>

namespace snow_shot::presentation::components {
namespace {
using adqt::widgets::AdButton;
using adqt::widgets::AdColorPicker;
using adqt::widgets::AdColorValue;
using adqt::widgets::AdDivider;
using adqt::widgets::AdForm;
using adqt::widgets::AdFormItem;
using adqt::widgets::AdInputNumber;
using adqt::widgets::AdScrollArea;
using adqt::widgets::AdSegmented;
namespace icons = adqt::icons::antd::outlined;
// Match rectangle movement in the screenshot canvas (Command on macOS, Ctrl on Windows).
constexpr QKeyCombination kFreeSnapKey(Qt::ControlModifier, Qt::Key_Control);
constexpr auto kDragType = "application/x-snow-shot-collage-item";
const QSize kThumbnailSize{108, 84};
constexpr int kThumbnailMargin = 2;
constexpr int kCanvasToolbarBottomInset = 12;
constexpr int kCanvasToolbarClearance = 8;
constexpr std::array<const char*, 8> kColorValues{"#FFFFFF", "#000000", "#8C8C8C", "#FFCCC7",
                                                  "#D9F7BE", "#BAE0FF", "#FFF1B8", "#EFDBFF"};
// These strings also supply labels constructed dynamically by the form and toolbar.
[[maybe_unused]] constexpr std::array kTranslations{
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Replace image"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Preview original image"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "The original image is unavailable"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Image preview was cancelled"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Delete image"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Image %1: %2"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget",
                      "Select to center this image; drag onto another image to swap"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Image stitching preview"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget",
                      "Drag an image to move or swap it; drag selection handles to scale around "
                      "its center. Drag with the middle mouse button to pan; scroll to zoom"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Rotate clockwise by 90°"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Rotate counterclockwise by 90°"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Flip horizontally"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Flip vertically"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Reset transform"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Add images"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Add images to start image stitching"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Drag image files here, or choose add images"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Drop images to stitch"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Add multiple image files at once"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "%1 × %2 px"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Total: %1 images"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Vertical"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Horizontal"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Free"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget",
                      "Drag to move an image. Hold %1 to snap to other images. Drag a handle to "
                      "resize around the center."),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget",
                      "Percentage of the first image’s original height after rotation"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget",
                      "Percentage of the greatest original image height after rotation"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Custom"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Rows"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Columns"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Uniform size"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Original size"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Layout type"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Layout style"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Grid"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Masonry"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Layout direction"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Image type"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Static image"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "PDF document"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "%1 × %2 mm"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Total: %1 pages"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Image sizing"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Outer border"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Image spacing"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Background color"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Pick color from preview"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Outer border in output pixels"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Image spacing in output pixels"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Outer border unit"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Image spacing unit"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Outer border in percentage"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Image spacing in percentage"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Pixels"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Percentage"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Percentage of the widest image after sizing"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Percentage of the tallest image after sizing"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Percentage of the column width"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Percentage of the row height"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget",
                      "Choose a background color, including transparency"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "White"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Black"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Gray"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Red"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Green"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Blue"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Yellow"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Purple"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Fit to canvas"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Clear all"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", "Reverse image order"),
    QT_TRANSLATE_NOOP("ImageStitchingEditorWidget", " px"),
};

QString text(const char* value) {
    return QCoreApplication::translate("ImageStitchingEditorWidget", value);
}

bool sameLayoutSettings(ImageStitchingSettings first, ImageStitchingSettings second) {
    first.background = second.background;
    return first == second;
}

// Large enough for Qt's parallel SIMD converter/scaler, independent of source raster height.
constexpr qint64 maximumAreaStripBytes = 8 * 1024 * 1024;

int areaStripRows(const QImage& image, QRect crop, QSize output) {
    if (output.width() > crop.width() / 4 || output.height() > crop.height() / 4)
        return 0;
    // The native crop, ICC conversion and high-precision horizontal result coexist.
    // Qt's native FP16 color transform expands to FP32 before restoring its input format.
    const bool halfFloat = image.format() == QImage::Format_RGBX16FPx4 ||
                           image.format() == QImage::Format_RGBA16FPx4 ||
                           image.format() == QImage::Format_RGBA16FPx4_Premultiplied;
    const qint64 row = qint64(crop.width()) * std::max(halfFloat ? 16 : 8, image.depth() / 8) * 3;
    return static_cast<int>(std::min<qint64>(64, maximumAreaStripBytes / row));
}

QImage areaDetail(const QImage& image, QRect crop, QSize output, int stripRows,
                  const ScreenshotExportCancellation& cancellation) {
    QImage reduced = snowCanvasAllocateImage(output, QImage::Format_RGBA64_Premultiplied);
    if (reduced.isNull())
        return {};
    std::vector<std::uint64_t> sums(size_t(output.width()) * 4, 0);
    int targetRow = 0;
    for (int first = 0; first < crop.height(); first += stripRows) {
        if (cancellation.isCancellationRequested())
            return {};
        const int rows = std::min(stripRows, crop.height() - first);
        QImage strip = image.copy(QRect(crop.left(), crop.top() + first, crop.width(), rows));
        if (strip.isNull())
            return {};
        if (strip.colorSpace().isValid() && strip.colorSpace() != QColorSpace(QColorSpace::SRgb))
            strip = strip.convertedToColorSpace(QColorSpace::SRgb);
        strip = strip.convertToFormat(QImage::Format_RGBA64_Premultiplied);
        strip = strip.scaled(output.width(), rows, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        if (strip.isNull())
            return {};
        for (int local = 0; local < rows; ++local) {
            if (cancellation.isCancellationRequested())
                return {};
            const auto* pixels = reinterpret_cast<const QRgba64*>(strip.constScanLine(local));
            // Integer source/target overlap gives each output row exactly crop.height() weight.
            qint64 cursor = qint64(first + local) * output.height();
            const qint64 end = cursor + output.height();
            while (cursor < end) {
                const qint64 boundary = qint64(targetRow + 1) * crop.height();
                const auto weight = static_cast<std::uint64_t>(std::min(end, boundary) - cursor);
                for (int x = 0; x < output.width(); ++x) {
                    auto* sum = sums.data() + size_t(x) * 4;
                    sum[0] += std::uint64_t(pixels[x].red()) * weight;
                    sum[1] += std::uint64_t(pixels[x].green()) * weight;
                    sum[2] += std::uint64_t(pixels[x].blue()) * weight;
                    sum[3] += std::uint64_t(pixels[x].alpha()) * weight;
                }
                cursor += qint64(weight);
                if (cursor == boundary) {
                    auto* target = reinterpret_cast<QRgba64*>(reduced.scanLine(targetRow));
                    for (int x = 0; x < output.width(); ++x) {
                        const auto* sum = sums.data() + size_t(x) * 4;
                        const auto channel = [sum, height = crop.height()](int index) {
                            return static_cast<quint16>((sum[index] + unsigned(height) / 2) /
                                                        unsigned(height));
                        };
                        target[x] =
                            QRgba64::fromRgba64(channel(0), channel(1), channel(2), channel(3));
                    }
                    std::fill(sums.begin(), sums.end(), 0);
                    ++targetRow;
                }
            }
        }
    }
    return cancellation.isCancellationRequested()
               ? QImage{}
               : reduced.convertToFormat(QImage::Format_RGBA8888);
}

class DetailWorkingLifetime final {
  public:
    DetailWorkingLifetime(std::shared_ptr<void> reservation,
                          std::shared_ptr<std::atomic<qint64>> total, qint64 bytes,
                          ImageStitchingPreviewCanvas* owner)
        : m_reservation(std::move(reservation)), m_total(std::move(total)), m_bytes(bytes),
          m_owner(owner) {
        m_total->fetch_add(m_bytes);
    }
    ~DetailWorkingLifetime() {
        m_total->fetch_sub(m_bytes);
        // Work captures can retire after cancellation or window destruction, independently of
        // completion delivery. Keep diagnostics tied to the reservation's actual lifetime.
        if (m_owner)
            QMetaObject::invokeMethod(
                m_owner,
                [owner = m_owner, total = m_total] {
                    if (owner)
                        owner->setProperty("detailWorkingBytes", total->load());
                },
                Qt::QueuedConnection);
    }

  private:
    std::shared_ptr<void> m_reservation;
    std::shared_ptr<std::atomic<qint64>> m_total;
    qint64 m_bytes;
    QPointer<ImageStitchingPreviewCanvas> m_owner;
};

quint64 dragItem(const QMimeData* mime, const ImageStitchingDocument* document) {
    if (!mime || !mime->hasFormat(QString::fromLatin1(kDragType)))
        return 0;
    bool valid = false;
    const auto parts = mime->data(QString::fromLatin1(kDragType)).split(':');
    if (parts.size() != 2 || parts[0].toULongLong() != reinterpret_cast<quintptr>(document))
        return 0;
    const auto value = parts[1].toULongLong(&valid);
    return valid ? value : 0;
}

QStringList droppedImageFiles(const QMimeData* mime) {
    // Internal thumbnail drags belong to the existing swap interaction.
    if (!mime || !mime->hasUrls() || mime->hasFormat(QString::fromLatin1(kDragType)))
        return {};
    const auto supported = ScreenshotClipboardContentReader::supportedImageFileExtensions();
    QStringList paths;
    for (const auto& url : mime->urls()) {
        if (url.isLocalFile() &&
            supported.contains(QFileInfo(url.toLocalFile()).suffix().toLower()))
            paths.append(url.toLocalFile());
    }
    return paths;
}

QRectF alignedPreviewBounds(const QPainter& painter, const QRectF& bounds, QSizeF imagePixels) {
    // Qt rounds the origin of an unscaled image away from zero at half pixels.
    // Translating into the sampling raster can change the sign. Round ties in the
    // same direction on both surfaces and preserve subpixel filtering at other scales.
    const auto device = painter.deviceTransform();
    const auto pixels = device.mapRect(bounds);
    if (pixels.size() != imagePixels)
        return bounds;
    const QPointF origin(std::floor(pixels.x() + .5), std::floor(pixels.y() + .5));
    return device.inverted().mapRect(QRectF(origin, imagePixels));
}

void drawTransformedPreview(QPainter& painter, const QRectF& target, const QImage& image,
                            const QTransform& transform) {
    if (image.isNull() || target.isEmpty())
        return;
    const auto transformed = transform.mapRect(QRectF(QPointF{}, image.size()));
    painter.save();
    painter.translate(alignedPreviewBounds(painter, target, transformed.size()).topLeft());
    painter.scale(target.width() / transformed.width(), target.height() / transformed.height());
    painter.translate(-transformed.topLeft());
    painter.setTransform(transform, true);
    painter.drawImage(QPointF{}, image);
    painter.restore();
}

class ImageStitchingColorPresetButton final : public AdButton {
  public:
    ImageStitchingColorPresetButton(const QColor& color, QWidget* parent)
        : AdButton(parent), m_color(color) {
        setSizeClass(AdButton::SizeClass::Small);
        setShape(AdButton::Shape::Rounded);
        setButtonStyle(AdButton::ButtonStyle::Text);
        setFixedSize(28, 28);
        setCheckable(true);
        setCheckedUsesActiveStyle(false);
        setFocusPolicy(Qt::StrongFocus);
    }

    void setSelected(bool selected) {
        setChecked(selected);
        setButtonStyle(selected ? AdButton::ButtonStyle::Tonal : AdButton::ButtonStyle::Text);
        setAccentRole(selected ? AdButton::AccentRole::Primary : AdButton::AccentRole::Neutral);
    }

  protected:
    void paintEvent(QPaintEvent* event) override {
        AdButton::paintEvent(event);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        if (!isEnabled())
            painter.setOpacity(.4);
        const QRectF swatch(QRectF(rect()).center() - QPointF(11, 11), QSizeF(22, 22));
        QPainterPath path;
        path.addRoundedRect(swatch, 3, 3);
        painter.fillPath(path, m_color);
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
        painter.setPen(QPen(theme.colorBorder, 1.0));
        painter.setBrush(Qt::NoBrush);
        painter.drawPath(path);
    }

  private:
    QColor m_color;
};

const ImageStitchingItem* itemById(const ImageStitchingDocument& document, quint64 id) {
    const int index = document.indexOf(id);
    return index < 0 ? nullptr : &document.items()[index];
}

class ImageStitchingThumbnail final : public QWidget {
  public:
    ImageStitchingThumbnail(ImageStitchingDocument* document, quint64 id, QWidget* parent)
        : QWidget(parent), m_document(document), m_id(id) {
        setObjectName(QStringLiteral("collageThumbnail_%1").arg(id));
        setProperty("collageItemId", QVariant::fromValue(id));
        setFixedSize(kThumbnailSize);
        setFocusPolicy(Qt::StrongFocus);
        setAcceptDrops(true);
        m_actions = new image_stitching_detail::ThumbnailActions(this, "collageReplaceImage",
                                                                 "collageDeleteImage");
        connect(m_actions->replace, &QAbstractButton::clicked, this, [this] {
            if (editStarted)
                editStarted();
            if (replaceRequested)
                replaceRequested(m_id);
        });
        connect(m_actions->remove, &QAbstractButton::clicked, this, [this] {
            if (editStarted)
                editStarted();
            m_document->remove(m_id);
        });
        retranslate();
    }
    std::function<void(quint64)> selected;
    std::function<bool(quint64, quint64)> swapRequested;
    std::function<void(quint64)> replaceRequested;
    std::function<void()> editStarted;
    void setEditingEnabled(bool enabled, bool replacementAllowed) {
        m_editing = enabled;
        m_actions->setEditingEnabled(enabled, replacementAllowed);
    }
    void setItem(const ImageStitchingItem& item, int ordinal, bool force = false) {
        if (!force && m_revision == item.revision && m_ordinal == ordinal && m_label == item.label)
            return;
        m_revision = item.revision;
        m_label = item.label;
        m_ordinal = ordinal;
        retranslate();
        update();
    }
    void retranslate() {
        m_actions->retranslate(text("Replace image"), text("Delete image"));
        setAccessibleName(text("Image %1: %2").arg(m_ordinal).arg(m_label));
        setAccessibleDescription(
            text("Select to center this image; drag onto another image to swap"));
        setToolTip(m_label);
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF outer = QRectF(rect()).adjusted(1, 1, -1, -1);
        painter.setBrush(theme.colorBgContainer);
        painter.setPen(
            QPen(m_target ? theme.colorPrimary : theme.colorBorderSecondary, m_target ? 2 : 1));
        painter.drawRoundedRect(outer, theme.borderRadiusSM, theme.borderRadiusSM);
        const QRectF imageArea = outer.adjusted(5, 5, -5, -20);
        painter.fillRect(imageArea, canvasCheckerboard(theme));
        if (const auto* item = itemById(*m_document, m_id)) {
            const auto size = item->transform.mapRect(QRectF(QPointF{}, item->preview.size()))
                                  .size()
                                  .scaled(imageArea.size(), Qt::KeepAspectRatio);
            const QRectF target(imageArea.center() - QPointF(size.width() / 2, size.height() / 2),
                                size);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            drawTransformedPreview(painter, target, item->preview, item->transform);
        }
        painter.setPen(theme.colorTextSecondary);
        painter.drawText(QRect(5, height() - 20, width() - 10, 17), Qt::AlignCenter,
                         QString::number(m_ordinal));
        if (m_document->selectedId() == m_id || hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(theme.colorPrimary, 2));
            painter.drawRoundedRect(outer, theme.borderRadiusSM, theme.borderRadiusSM);
        }
    }
    void focusInEvent(QFocusEvent* event) override {
        update();
        QWidget::focusInEvent(event);
    }
    void focusOutEvent(QFocusEvent* event) override {
        QTimer::singleShot(0, this, [this] { update(); });
        QWidget::focusOutEvent(event);
    }
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            m_press = event->position();
            setFocus(Qt::MouseFocusReason);
            m_document->select(m_id);
            event->accept();
        }
    }
    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton || !m_press) {
            QWidget::mouseReleaseEvent(event);
            return;
        }
        m_press.reset();
        if (selected && QRectF(rect()).contains(event->position()))
            selected(m_id);
        event->accept();
    }
    void mouseMoveEvent(QMouseEvent* event) override {
        if (!m_press || !(event->buttons() & Qt::LeftButton) || !m_editing ||
            (event->position() - *m_press).manhattanLength() < QApplication::startDragDistance())
            return;
        m_press.reset();
        const auto* item = itemById(*m_document, m_id);
        if (!item)
            return;
        auto* drag = new QDrag(this);
        auto* mime = new QMimeData;
        mime->setData(QString::fromLatin1(kDragType),
                      QByteArray::number(reinterpret_cast<quintptr>(m_document)) + ':' +
                          QByteArray::number(m_id));
        drag->setMimeData(mime);
        drag->setPixmap(QPixmap::fromImage(item->preview)
                            .scaled(80, 64, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        drag->exec(Qt::MoveAction);
    }
    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Space || event->key() == Qt::Key_Return) {
            if (selected)
                selected(m_id);
            event->accept();
        } else if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) &&
                   m_editing) {
            m_document->remove(m_id);
            event->accept();
        } else {
            QWidget::keyPressEvent(event);
        }
    }
    void dragEnterEvent(QDragEnterEvent* event) override {
        if (m_editing && dragItem(event->mimeData(), m_document) != 0 &&
            dragItem(event->mimeData(), m_document) != m_id) {
            m_target = true;
            update();
            event->acceptProposedAction();
        }
    }
    void dragMoveEvent(QDragMoveEvent* event) override {
        event->acceptProposedAction();
    }
    void dragLeaveEvent(QDragLeaveEvent*) override {
        m_target = false;
        update();
    }
    void dropEvent(QDropEvent* event) override {
        const auto source = dragItem(event->mimeData(), m_document);
        m_target = false;
        if (m_editing && source != 0 && swapRequested && swapRequested(source, m_id))
            event->acceptProposedAction();
        update();
    }

  private:
    ImageStitchingDocument* m_document;
    quint64 m_id;
    quint64 m_revision = std::numeric_limits<quint64>::max();
    QString m_label;
    std::optional<QPointF> m_press;
    int m_ordinal = 1;
    bool m_target = false;
    bool m_editing = true;
    image_stitching_detail::ThumbnailActions* m_actions = nullptr;
};
} // namespace

struct ImageStitchingPreviewCanvas::Impl {
    explicit Impl(ImageStitchingPreviewCanvas* canvas) : owner(canvas), sampling(*canvas) {}

    struct Detail {
        QImage image;
        QRectF transformedPixels;
        QSize fullSize;
        quint64 revision = 0;
        quint64 used = 0;
        qreal resolution = 0;
        std::shared_ptr<void> reservation;
    };
    ImageStitchingPreviewCanvas* owner;
    ScreenshotCanvasColorSamplingSession sampling;
    std::optional<QPointF> samplePosition;
    QPointer<ImageStitchingDocument> document;
    ImageStitchingLayout layout;
    ImageStitchingSettings cachedSettings;
    bool initialized = false;
    QVector<quint64> order;
    QHash<quint64, qsizetype> indexById;
    QHash<quint64, Detail> details;
    struct DetailJob {
        ScreenshotExportJobHandle handle;
        quint64 ticket = 0;
        quint64 revision = 0;
    };
    QHash<quint64, DetailJob> detailJobs;
    QHash<quint64, qint64> pendingDetailBytes;
    qint64 detailCacheBytes = 0;
    qint64 pendingPreviewBytes = 0;
    std::shared_ptr<std::atomic<qint64>> workingBytes = std::make_shared<std::atomic<qint64>>(0);
    QTimer* detailTimer = nullptr;
    bool detailsVisible = false;
    bool restoreDetailsOnShow = false;
    quint64 nextDetailTicket = 0;
    quint64 detailClock = 0;
    qreal zoom = 1;
    QPointF offset;
    QPointF last;
    QPointF press;
    quint64 pressedId = 0;
    quint64 targetId = 0;
    bool panning = false;
    bool dragging = false;
    SnowCanvasSelectionHandle handle = SnowCanvasSelectionHandle::None;
    QRectF initialImage;
    QRectF pendingImage;
    ImageStitchingStaticPlacement pendingPlacement;
    struct FreeDrag {
        ImageStitchingFreePlacement initial;
        ImageStitchingFreePlacement pending;
        QSize sourceSize;
        QRectF stationary;
        QVector<QRectF> references;
        QVector<SnowCanvasSnapGuide> guides;
        QRectF canvas;
        QPointF pointer;
    };
    std::optional<FreeDrag> freeDrag;
    QSize displayedSize;

    bool automaticFit = true;
    bool swappingImages = false;
    bool editing = true;
    bool replacementAllowed = true;
    bool rendering = true;
    CanvasActionToolbar* toolbar = nullptr;
    CanvasStatusReadout* zoomReadout = nullptr;
    std::array<AdButton*, 8> actions{};

    bool freeMode() const {
        return cachedSettings.layoutType == ImageStitchingLayoutType::Free;
    }
    QRectF canvasBounds() const {
        return freeDrag && dragging ? freeDrag->canvas : QRectF(layout.origin, layout.size);
    }
    void beginFreeDrag(int index) {
        auto& gesture = freeDrag.emplace();
        const auto& item = document->items()[index];
        gesture.initial = *item.freePlacement;
        gesture.pending = gesture.initial;
        gesture.sourceSize = transformedSize(item);
        gesture.canvas = QRectF(layout.origin, layout.size);
        gesture.pointer = press;
        for (qsizetype i = 0; i < layout.imageRects.size(); ++i) {
            if (i == index)
                continue;
            const auto world = QRectF(layout.imageRects[i]).translated(layout.origin);
            gesture.stationary = gesture.stationary.united(world);
            // Shift inflated rectangles by half-spacing to keep top-left corners on the output
            // pixel grid with odd spacing. Undo that shift when painting the engine guides.
            gesture.references.append(
                world.adjusted(0, 0, cachedSettings.spacing, cachedSettings.spacing));
        }
    }
    void updateFreeDrag(QPointF pointer, bool snapEnabled) {
        auto& gesture = *freeDrag;
        gesture.pointer = pointer;
        const auto delta = (pointer - press) / zoom;
        auto placement = gesture.initial;
        QVector<SnowCanvasSnapGuide> guides;
        QRectF image;
        if (handle == SnowCanvasSelectionHandle::None) {
            QPointF movement(std::floor(delta.x() + .5), std::floor(delta.y() + .5));
            image = initialImage.translated(movement);
            if (snapEnabled) {
                const auto inflated =
                    image.adjusted(0, 0, cachedSettings.spacing, cachedSettings.spacing);
                // Use the engine's integral translation grid. Admission below checks the union
                // with the other images, since the current canvas is free to grow or shrink.
                const qreal margin = std::numeric_limits<int>::max();
                const SnowCanvasMoveSnapConstraints limits{
                    inflated.adjusted(-margin, -margin, margin, margin), 1};
                if (const auto snap =
                        snowCanvasSnapMove(inflated, gesture.references, zoom, {}, limits)) {
                    movement += snap->correction;
                    image.translate(snap->correction);
                    guides = snap->guides;
                }
            }
            placement.centerPixels += movement;
        } else {
            const auto resized =
                image_stitching_detail::centeredResize(initialImage, handle, delta, zoom);
            const auto source = gesture.sourceSize;
            placement.pixelsPerPixel = source.width() >= source.height()
                                           ? resized.width() / source.width()
                                           : resized.height() / source.height();
            image = image_stitching_detail::scaledFreeImageRect(placement.centerPixels, source,
                                                                *placement.pixelsPerPixel);
        }
        const auto bounds = image_stitching_detail::freeCanvasBounds(
            gesture.stationary.united(image), cachedSettings.border);
        if (bounds.isEmpty() || image.isEmpty()) {
            if (!gesture.guides.isEmpty()) {
                gesture.guides.clear();
                owner->update();
            }
            return;
        }
        if (dragging && placement == gesture.pending && guides == gesture.guides)
            return;
        gesture.pending = placement;
        gesture.canvas = bounds;
        gesture.guides = std::move(guides);
        pendingImage = image;
        dragging = true;
        geometryChanged();
    }
    void cancelDetails() {
        for (const auto& job : detailJobs)
            job.handle.cancel();
        detailJobs.clear();
    }
    void releaseDetails() {
        detailTimer->stop();
        cancelDetails();
        details.clear();
        detailCacheBytes = 0;
        previewStatisticsChanged();
    }
    void scheduleDetails() {
        if (!detailsVisible || !rendering)
            return;
        // Geometry changes may debounce interaction, but must not postpone a queued restoration.
        if (!restoreDetailsOnShow || !detailTimer->isActive())
            detailTimer->start(restoreDetailsOnShow ? 0 : 70);
    }
    qint64 previewBytes() const {
        return (document ? document->previewBytes() : 0) + detailCacheBytes + pendingPreviewBytes;
    }
    void previewStatisticsChanged() {
        owner->setProperty("detailPreviewBytes", previewBytes());
        owner->setProperty("detailTileCount", details.size());
        owner->setProperty("detailPendingCount", pendingDetailBytes.size());
        owner->setProperty("detailWorkingBytes", workingBytes->load());
    }
    QRectF detailViewport(const Detail& detail, const QRectF& item) const {
        return {
            item.left() + item.width() * detail.transformedPixels.left() / detail.fullSize.width(),
            item.top() + item.height() * detail.transformedPixels.top() / detail.fullSize.height(),
            item.width() * detail.transformedPixels.width() / detail.fullSize.width(),
            item.height() * detail.transformedPixels.height() / detail.fullSize.height()};
    }
    void requestDetails() {
        restoreDetailsOnShow = false;
        if (!detailsVisible || !rendering || !document ||
            document->outputType() == ImageStitchingOutputType::PdfDocument || !layout.isValid())
            return;
        for (qsizetype index = 0; index < document->items().size(); ++index) {
            const auto& item = document->items()[index];
            const auto bounds = viewportRect(index);
            const auto visible =
                bounds.intersected(owner->rect())
                    .intersected(item.id == document->selectedId() ? QRectF(owner->rect())
                                                                   : clipViewportRect(item.id));
            if (visible.isEmpty() || detailJobs.contains(item.id))
                continue;
            const auto fullSize = transformedSize(item);
            const qreal screenScale = bounds.width() / fullSize.width();
            const qreal screenScaleY = bounds.height() / fullSize.height();
            const qreal desiredScale =
                std::min(1.0, std::max(screenScale, screenScaleY) * owner->devicePixelRatioF());
            const auto smallSize =
                item.transform.mapRect(QRectF(QPointF{}, item.preview.size())).size();
            if (bounds.width() * owner->devicePixelRatioF() <= smallSize.width() * 1.25 &&
                bounds.height() * owner->devicePixelRatioF() <= smallSize.height() * 1.25)
                continue;
            // Cancelled requests still own preview storage until completion retires it.
            if (pendingDetailBytes.size() >= 2)
                break;
            const auto padded = visible.adjusted(-48, -48, 48, 48).intersected(bounds);
            const QRectF pixels((padded.left() - bounds.left()) / screenScale,
                                (padded.top() - bounds.top()) / screenScaleY,
                                padded.width() / screenScale, padded.height() / screenScaleY);
            const auto sourceBounds = item.transform.mapRect(QRectF(QPointF{}, item.image.size()));
            QTransform normalized = item.transform;
            normalized.setMatrix(normalized.m11(), normalized.m12(), normalized.m13(),
                                 normalized.m21(), normalized.m22(), normalized.m23(),
                                 normalized.dx() - sourceBounds.left(),
                                 normalized.dy() - sourceBounds.top(), normalized.m33());
            const QRect crop = normalized.inverted().mapRect(pixels).toAlignedRect().intersected(
                QRect(QPoint{}, item.image.size()));
            if (crop.isEmpty())
                continue;
            const QRectF transformedCrop = normalized.mapRect(QRectF(crop));
            const QSize wanted(std::max(1, qCeil(transformedCrop.width() * desiredScale)),
                               std::max(1, qCeil(transformedCrop.height() * desiredScale)));
            const auto tileSize = wanted.width() > 2048 || wanted.height() > 2048
                                      ? wanted.scaled(QSize(2048, 2048), Qt::KeepAspectRatio)
                                      : wanted;
            const qreal scale = std::min(qreal(tileSize.width()) / transformedCrop.width(),
                                         qreal(tileSize.height()) / transformedCrop.height());
            const QSize unrotated(std::max(1, qCeil(crop.width() * scale)),
                                  std::max(1, qCeil(crop.height() * scale)));
            const auto transformedTile =
                item.transform.mapRect(QRectF(QPointF{}, unrotated)).size();
            const qreal resolution = transformedTile.width() / transformedCrop.width();
            auto existing = details.find(item.id);
            if (existing != details.end() && existing->revision == item.revision &&
                existing->resolution >= resolution * .9 &&
                detailViewport(*existing, bounds).contains(visible)) {
                existing->used = ++detailClock;
                continue;
            }
            const qint64 bytes = qint64(unrotated.width()) * unrotated.height() * 4;
            while (!details.isEmpty() &&
                   previewBytes() + bytes > image_stitching_detail::maximumWindowPreviewBytes) {
                auto oldest = details.begin();
                for (auto it = details.begin(); it != details.end(); ++it)
                    if (it->used < oldest->used)
                        oldest = it;
                detailCacheBytes -= oldest->image.sizeInBytes();
                details.erase(oldest);
            }
            if (previewBytes() + bytes > image_stitching_detail::maximumWindowPreviewBytes)
                continue;
            const int stripRows = areaStripRows(item.image, crop, unrotated);
            const auto resizeBytes = stripRows > 0
                                         ? std::optional<qint64>(0)
                                         : image_codec::resizeWorkingBytes(crop.size(), unrotated);
            if (!resizeBytes)
                continue;
            // Area reduction retains native strips, a high-precision output and its accumulator.
            // Native resize retains its sRGB cache, Qt conversion tiles and a possible mono row.
            // Both paths also allow a transform result while it replaces the reduced raster.
            const qint64 scratchBytes =
                stripRows > 0
                    ? maximumAreaStripBytes + bytes * 3 + qint64(unrotated.width()) * 32
                    : *resizeBytes + 6 * 1024 * 1024 + qint64(crop.width() + 7) * 4 + bytes;
            auto reservation = reserveImageStitchingPreview(bytes);
            auto working = image_stitching_detail::reserveWorking(scratchBytes);
            if (!reservation || !working)
                continue;
            auto workLifetime = std::make_shared<DetailWorkingLifetime>(
                std::move(working), workingBytes, scratchBytes, owner);
            auto prepared = std::make_shared<Detail>();
            prepared->transformedPixels = transformedCrop;
            prepared->fullSize = fullSize;
            prepared->revision = item.revision;
            prepared->resolution = resolution;
            prepared->reservation = std::move(reservation);
            const quint64 ticket = ++nextDetailTicket;
            const auto job = ScreenshotExportCoordinator::shared().submit(
                owner, ScreenshotExportCoordinator::Priority::Background,
                [image = item.image, sourceOwner = item.resourceOwner, transform = item.transform,
                 crop, unrotated, stripRows, prepared,
                 workLifetime](const ScreenshotExportCancellation& cancellation) {
                    Q_UNUSED(sourceOwner);
                    Q_UNUSED(workLifetime);
                    if (cancellation.isCancellationRequested())
                        return ScreenshotExportTaskResult::failure(
                            ScreenshotExportFailureStage::Cancelled, {});
                    QImage tile;
                    if (stripRows > 0) {
                        tile = areaDetail(image, crop, unrotated, stripRows, cancellation);
                    } else {
                        tile = snowCanvasAllocateImage(unrotated, QImage::Format_RGBA8888);
                        const auto rows =
                            image_stitching_detail::croppedRows(image, crop, cancellation);
                        if (!tile.isNull() &&
                            !image_codec::resizeToRgba8(rows, unrotated, tile.bits(),
                                                        tile.bytesPerLine(), tile.sizeInBytes()))
                            tile = {};
                    }
                    if (tile.isNull())
                        return ScreenshotExportTaskResult::failure(
                            ScreenshotExportFailureStage::Render, {});
                    if (cancellation.isCancellationRequested())
                        return ScreenshotExportTaskResult::failure(
                            ScreenshotExportFailureStage::Cancelled, {});
                    tile = snowCanvasTransformImage(tile, transform, Qt::FastTransformation);
                    if (tile.isNull())
                        return ScreenshotExportTaskResult::failure(
                            ScreenshotExportFailureStage::Render, {});
                    tile.setDevicePixelRatio(1);
                    tile.setColorSpace(QColorSpace::SRgb);
                    if (cancellation.isCancellationRequested())
                        return ScreenshotExportTaskResult::failure(
                            ScreenshotExportFailureStage::Cancelled, {});
                    prepared->image = std::move(tile);
                    return ScreenshotExportTaskResult{};
                },
                [this, id = item.id, ticket, prepared](const ScreenshotExportTaskResult& result) {
                    pendingPreviewBytes -= pendingDetailBytes.take(ticket);
                    const auto current = detailJobs.constFind(id);
                    const bool accepted = current != detailJobs.cend() && current->ticket == ticket;
                    if (accepted)
                        detailJobs.remove(id);
                    const auto* currentItem =
                        accepted && document ? itemById(*document, id) : nullptr;
                    if (result.succeeded() && currentItem &&
                        currentItem->revision == prepared->revision && !prepared->image.isNull()) {
                        prepared->used = ++detailClock;
                        if (const auto cachedDetail = details.constFind(id);
                            cachedDetail != details.cend())
                            detailCacheBytes -= cachedDetail->image.sizeInBytes();
                        detailCacheBytes += prepared->image.sizeInBytes();
                        details.insert(id, std::move(*prepared));
                        owner->update();
                        if (samplePosition)
                            updateSample(*samplePosition);
                    }
                    previewStatisticsChanged();
                    if (!accepted || result.succeeded())
                        scheduleDetails();
                });
            if (job.isValid()) {
                detailJobs.insert(item.id, {job, ticket, item.revision});
                pendingDetailBytes.insert(ticket, bytes);
                pendingPreviewBytes += bytes;
            }
        }
        previewStatisticsChanged();
    }

    void cancelGesture() {
        if (sampling.active())
            cancelSampling();
        pressedId = 0;
        targetId = 0;
        dragging = false;
        panning = false;
        handle = SnowCanvasSelectionHandle::None;
        pendingImage = {};
        freeDrag.reset();
        owner->unsetCursor();
        owner->setProperty("swapTargetId", QVariant::fromValue(quint64{0}));
    }
    QRectF mapped(const QRectF& rect) const {
        return rect.isEmpty() ? QRectF{}
                              : QRectF(offset + rect.topLeft() * zoom, rect.size() * zoom);
    }
    QRectF itemRect(quint64 id) const {
        if (!layout.isValid())
            return {};
        if (id == pressedId && dragging)
            return pendingImage;
        const auto index = indexById.value(id, -1);
        return index >= 0 && index < layout.imageRects.size()
                   ? QRectF(layout.imageRects[index]).translated(layout.origin)
                   : QRectF{};
    }
    QRectF viewportRect(quint64 id) const {
        return mapped(itemRect(id));
    }
    QRectF viewportRect(qsizetype index) const {
        return index >= 0 && index < order.size() ? viewportRect(order[index]) : QRectF{};
    }
    QRectF clipViewportRect(quint64 id) const {
        if (freeMode())
            return viewportRect(id);
        const auto index = indexById.value(id, -1);
        return layout.isValid() && index >= 0 && index < layout.clipRects.size()
                   ? mapped(layout.clipRects[index])
                   : QRectF{};
    }
    quint64 hitCell(QPointF position) const {
        if (!layout.isValid() || zoom <= 0)
            return 0;
        if (freeMode())
            return hitImage(position);
        for (const auto id : order)
            if (clipViewportRect(id).contains(position))
                return id;
        return 0;
    }
    quint64 hitImage(QPointF position) const {
        if (!layout.isValid() || zoom <= 0)
            return 0;
        if (freeMode()) {
            for (auto it = order.crbegin(); it != order.crend(); ++it)
                if (viewportRect(*it).contains(position))
                    return *it;
            return 0;
        }
        const auto selectedId = document->selectedId();
        quint64 overflow = 0;
        for (const auto id : order) {
            const auto bounds = viewportRect(id);
            if (!bounds.contains(position))
                continue;
            const auto cell = clipViewportRect(id);
            if (cell.contains(position))
                return id;
            if (image_stitching_detail::showsImageOverflow(bounds, cell, id == selectedId))
                overflow = id;
        }
        return overflow;
    }
    SnowCanvasSelectionHandle handleAt(QPointF point) const {
        if (!editing)
            return SnowCanvasSelectionHandle::None;
        return snowCanvasImageSelectionHandleAt(viewportRect(document->selectedId()), point);
    }
    void paintImage(QPainter& painter, quint64 id) const {
        const auto bounds = viewportRect(id);
        if (!bounds.intersects(owner->rect()))
            return;
        const auto* item = itemById(*document, id);
        if (!item)
            return;
        const auto detail = details.constFind(id);
        if (detail != details.cend() && detail->revision == item->revision) {
            const auto tileBounds = alignedPreviewBounds(painter, detailViewport(*detail, bounds),
                                                         detail->image.size());
            QPainterPath imageArea;
            imageArea.addRect(bounds);
            QPainterPath tileArea;
            tileArea.addRect(tileBounds);
            painter.save();
            painter.setClipPath(imageArea.subtracted(tileArea), Qt::IntersectClip);
            drawTransformedPreview(painter, bounds, item->preview, item->transform);
            painter.restore();
            painter.drawImage(tileBounds, detail->image);
        } else {
            drawTransformedPreview(painter, bounds, item->preview, item->transform);
        }
    }
    void paintContent(QPainter& painter, const QRectF& region, bool showOverflow) const {
        painter.fillRect(mapped(canvasBounds()), document->settings().background);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        if (showOverflow && !freeMode()) {
            for (const auto id : order)
                image_stitching_detail::paintImageOverflow(
                    painter, owner->rect(), viewportRect(id), clipViewportRect(id),
                    id == document->selectedId(), [&] { paintImage(painter, id); });
        }
        for (const auto id : order) {
            const auto clip = clipViewportRect(id);
            if (!clip.intersects(region))
                continue;
            painter.save();
            painter.setClipRect(clip);
            paintImage(painter, id);
            painter.restore();
        }
    }

    QImage sampleAt(QPointF position) const {
        // Match the preview's physical pixel grid, including fractional display scales.
        // Use the same clipped layers and detail tiles without painting any editor chrome.
        const qreal scale = owner->devicePixelRatioF();
        const QPointF windowOffset = owner->mapTo(owner->window(), QPointF{});
        auto toPixels = QTransform::fromScale(scale, scale);
        toPixels.translate(windowOffset.x(), windowOffset.y());
        const QRectF output = mapped(canvasBounds()).intersected(owner->rect());
        const QRect pixels(toPixels.map(output.topLeft()).toPoint(),
                           toPixels.map(output.bottomRight()).toPoint() - QPoint(1, 1));
        const auto cursor = toPixels.map(position);
        const QPoint center(qFloor(cursor.x()), qFloor(cursor.y()));
        if (!document || pixels.isEmpty() || !pixels.contains(center))
            return {};

        constexpr int side = ScreenshotCanvasColorSampler::PreviewSize;
        const QPoint origin = center - QPoint(side / 2, side / 2);
        QImage preview(side, side, QImage::Format_ARGB32_Premultiplied);
        if (preview.isNull())
            return {};
        preview.fill(Qt::transparent);
        {
            QPainter painter(&preview);
            painter.setTransform(toPixels * QTransform::fromTranslate(-origin.x(), -origin.y()));
            const auto region = painter.transform().inverted().mapRect(QRectF(preview.rect()));
            paintContent(painter, region, false);
        }
        // Repeat the nearest output pixel at the edges, just like the pinned magnifier.
        const QRect valid = pixels.translated(-origin);
        if (!valid.contains(preview.rect())) {
            for (int y = 0; y < side; ++y) {
                for (int x = 0; x < side; ++x) {
                    const int sx = std::clamp(x, valid.left(), valid.right());
                    const int sy = std::clamp(y, valid.top(), valid.bottom());
                    preview.setPixel(x, y, preview.pixel(sx, sy));
                }
            }
        }
        return preview;
    }

    void hideSample() {
        samplePosition.reset();
        sampling.hidePreview();
    }

    void updateSample(QPointF position) {
        const QImage preview = sampleAt(position);
        if (preview.isNull()) {
            hideSample();
        } else {
            samplePosition = position;
            sampling.updatePreview(preview, owner->mapToGlobal(position).toPoint());
        }
    }

    void restoreAfterSampling() {
        samplePosition.reset();
        owner->unsetCursor();
        if (document)
            updateToolbar();
        owner->update();
        emit owner->colorSamplingChanged();
    }

    void cancelSampling() {
        sampling.end();
        restoreAfterSampling();
    }

    void updateToolbar() {
        const auto selected = viewportRect(document->selectedId());
        const bool layoutRecovery = !layout.isValid() && indexById.contains(document->selectedId());
        const bool hasSelection = indexById.contains(document->selectedId());
        for (auto* action : actions)
            action->setEnabled(hasSelection && editing);
        actions[5]->setEnabled(hasSelection && editing && replacementAllowed);
        actions[6]->setEnabled(hasSelection);
        const bool showToolbar =
            !sampling.active() &&
            (layoutRecovery || (!selected.isEmpty() && selected.intersects(owner->rect())));
        toolbar->setVisible(showToolbar);
        if (showToolbar) {
            toolbar->adjustSize();
            const int maximumX = std::max(8, owner->width() - toolbar->width() - 8);
            const int maximumY = std::max(8, owner->contentsRect().height() - toolbar->height() -
                                                 kCanvasToolbarClearance);
            int x = layoutRecovery ? (owner->width() - toolbar->width()) / 2
                                   : qRound(selected.center().x() - toolbar->width() / 2.0);
            int y = layoutRecovery ? maximumY : qRound(selected.top() - toolbar->height() - 12);
            // Keep the image's top edge unobscured when a fitted image leaves a
            // useful side margin but no room above its floating controls.
            if (!layoutRecovery && y < 8 && selected.left() >= toolbar->width() + 20) {
                x = qRound(selected.left() - toolbar->width() - 12);
                y = qRound(selected.top());
            } else if (!layoutRecovery && y < 8 &&
                       selected.right() + toolbar->width() + 20 <= owner->width()) {
                x = qRound(selected.right() + 12);
                y = qRound(selected.top());
            }
            x = qBound(8, x, maximumX);
            y = qBound(8, y, maximumY);
            toolbar->move(x, y);
            toolbar->raise();
        }
    }
    void geometryChanged(bool showZoomReadout = false) {
        const QSize size = canvasBounds().size().toSize();
        if (displayedSize != size) {
            displayedSize = size;
            emit owner->previewSizeChanged(size);
        }
        owner->setProperty("zoom", zoom);
        owner->setProperty("viewportOffset", offset);
        previewStatisticsChanged();
        updateToolbar();
        zoomReadout->setScale(zoom, showZoomReadout);
        owner->update();
        scheduleDetails();
    }
    void refresh() {
        cancelGesture();
        if (!rendering || document->outputType() == ImageStitchingOutputType::PdfDocument) {
            detailTimer->stop();
            cancelDetails();
            previewStatisticsChanged();
            return;
        }
        const bool firstRefresh = !initialized;
        const auto nextSettings = document->settings();
        if (initialized && nextSettings.background != cachedSettings.background &&
            sameLayoutSettings(nextSettings, cachedSettings) &&
            order.size() == document->items().size()) {
            cachedSettings = nextSettings;
            geometryChanged();
            return;
        }
        const bool layoutTypeChanged = cachedSettings.layoutType != nextSettings.layoutType;
        const bool refit =
            layoutTypeChanged || (nextSettings.layoutType == ImageStitchingLayoutType::Custom &&
                                  nextSettings.custom != cachedSettings.custom);
        cachedSettings = nextSettings;
        if (layoutTypeChanged)
            owner->retranslateUi();
        initialized = true;
        const bool wasEmpty = order.isEmpty();
        const auto anchor = viewportRect(document->selectedId()).center();
        const bool anchored = !itemRect(document->selectedId()).isEmpty();
        const auto nextLayout = document->layout();
        const bool layoutChanged =
            nextLayout.origin != layout.origin || nextLayout.size != layout.size ||
            nextLayout.rects != layout.rects || nextLayout.error != layout.error;
        const bool placementChanged = nextLayout.imageRects != layout.imageRects;
        layout = nextLayout;
        QVector<quint64> nextOrder;
        nextOrder.reserve(document->items().size());
        for (const auto& item : document->items())
            nextOrder.push_back(item.id);
        const bool orderChanged = nextOrder != order;
        if (orderChanged) {
            order = std::move(nextOrder);
            indexById.clear();
            for (qsizetype index = 0; index < order.size(); ++index)
                indexById.insert(order[index], index);
        }
        for (auto it = details.begin(); it != details.end();) {
            const auto* item = itemById(*document, it.key());
            if (!item || item->revision != it->revision) {
                detailCacheBytes -= it->image.sizeInBytes();
                it = details.erase(it);
            } else
                ++it;
        }
        for (auto it = detailJobs.begin(); it != detailJobs.end();) {
            const auto* item = itemById(*document, it.key());
            if (!item || item->revision != it->revision) {
                it->handle.cancel();
                it = detailJobs.erase(it);
            } else {
                ++it;
            }
        }
        if (wasEmpty && !order.isEmpty())
            automaticFit = true;
        if (!swappingImages) {
            if ((refit || (automaticFit && layoutChanged)) && layout.isValid()) {
                owner->fitToCanvas();
                return;
            }
            if (!freeMode() && !automaticFit && (layoutChanged || orderChanged) && anchored &&
                !itemRect(document->selectedId()).isEmpty())
                offset += anchor - viewportRect(document->selectedId()).center();
        }
        if (document->items().isEmpty()) {
            automaticFit = true;
            offset = {};
            zoom = 1;
            zoomReadout->dismiss();
        }
        // Even an empty initial layout must project its state into newly created controls.
        if (firstRefresh || layoutChanged || orderChanged || placementChanged)
            this->geometryChanged();
        else {
            previewStatisticsChanged();
            owner->update();
            scheduleDetails();
        }
    }
};

ImageStitchingPreviewCanvas::ImageStitchingPreviewCanvas(ImageStitchingDocument* document,
                                                         QWidget* parent)
    : QWidget(parent), m_impl(std::make_unique<Impl>(this)) {
    auto& d = *m_impl;
    d.document = document;
    setObjectName(QStringLiteral("collagePreviewCanvas"));
    setMinimumSize(280, 220);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAcceptDrops(true);
    d.detailTimer = new QTimer(this);
    d.detailTimer->setObjectName(QStringLiteral("collageDetailTimer"));
    d.detailTimer->setSingleShot(true);
    connect(d.detailTimer, &QTimer::timeout, this, [this] { m_impl->requestDetails(); });
    d.toolbar = new CanvasActionToolbar(CanvasActionToolbar::Role::Contextual, this);
    d.toolbar->setObjectName(QStringLiteral("collageImageToolbar"));
    d.zoomReadout = new CanvasStatusReadout(this);
    d.zoomReadout->setObjectName(QStringLiteral("collagePreviewZoom"));
    d.zoomReadout->layoutIn(rect());
    const std::array<adqt::icons::IconRef, 8> refs{
        icons::RotateRight(),
        icons::RotateLeft(),
        snow_shot::presentation::icons::custom::outlined::FlipHorizontal(),
        snow_shot::presentation::icons::custom::outlined::FlipVertical(),
        icons::Reload(),
        snow_shot::presentation::icons::custom::outlined::ReplaceImage(),
        icons::Eye(),
        icons::IconDelete()};
    const std::array<const char*, 8> names{
        "collageRotateClockwise", "collageRotateCounterclockwise", "collageFlipHorizontal",
        "collageFlipVertical",    "collageResetTransform",         "collageReplaceSelected",
        "collagePreviewImage",    "collageDeleteSelected"};
    for (std::size_t i = 0; i < d.actions.size(); ++i) {
        if (i == 5)
            d.toolbar->addSeparator();
        d.actions[i] = d.toolbar->addAction(refs[i], names[i]);
        connect(d.actions[i], &QAbstractButton::pressed, this, [this] {
            preserveViewport();
            m_impl->cancelGesture();
        });
    }
    d.actions.back()->setAccentRole(AdButton::AccentRole::Danger);
    connect(d.actions[0], &QAbstractButton::clicked, this,
            [document] { document->rotate(document->selectedId(), true); });
    connect(d.actions[1], &QAbstractButton::clicked, this,
            [document] { document->rotate(document->selectedId(), false); });
    connect(d.actions[2], &QAbstractButton::clicked, this,
            [document] { document->flip(document->selectedId(), true); });
    connect(d.actions[3], &QAbstractButton::clicked, this,
            [document] { document->flip(document->selectedId(), false); });
    connect(d.actions[4], &QAbstractButton::clicked, this,
            [document] { document->resetTransform(document->selectedId()); });
    connect(d.actions[5], &QAbstractButton::clicked, this,
            [this, document] { emit replaceImageRequested(document->selectedId()); });
    connect(d.actions[6], &QAbstractButton::clicked, this,
            [this, document] { emit previewOriginalRequested(document->selectedId()); });
    connect(d.actions[7], &QAbstractButton::clicked, this,
            [document] { document->remove(document->selectedId()); });
    connect(document, &ImageStitchingDocument::changed, this, [this] { m_impl->refresh(); });
    connect(document, &ImageStitchingDocument::selectionChanged, this, [this] {
        m_impl->cancelGesture();
        m_impl->geometryChanged();
    });
    connect(document, &ImageStitchingDocument::staticPlacementChanged, this, [this](quint64) {
        m_impl->cancelGesture();
        m_impl->layout = m_impl->document->layout();
        m_impl->geometryChanged();
    });
    connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged, this,
            [this] { update(); });
    retranslateUi();
    d.refresh();
}

ImageStitchingPreviewCanvas::~ImageStitchingPreviewCanvas() {
    m_impl->cancelDetails();
}
qreal ImageStitchingPreviewCanvas::zoom() const {
    return m_impl->zoom;
}
QPointF ImageStitchingPreviewCanvas::offset() const {
    return m_impl->offset;
}
bool ImageStitchingPreviewCanvas::canFitToCanvas() const {
    return m_impl->layout.isValid();
}
QRectF ImageStitchingPreviewCanvas::imageViewportRect(quint64 id) const {
    return m_impl->viewportRect(id);
}
QRectF ImageStitchingPreviewCanvas::cellViewportRect(quint64 id) const {
    return m_impl->clipViewportRect(id);
}
void ImageStitchingPreviewCanvas::fitToCanvas(bool showZoomReadout) {
    auto& d = *m_impl;
    d.cancelGesture();
    if (!d.layout.isValid())
        return;
    d.automaticFit = true;
    constexpr int padding = 24;
    const int bottomInset = std::max(padding, contentsMargins().bottom() + kCanvasToolbarClearance);
    const QRectF area = QRectF(rect()).adjusted(padding, padding, -padding, -bottomInset);
    d.zoom = std::min({1.0, std::max(1.0, area.width()) / d.layout.size.width(),
                       std::max(1.0, area.height()) / d.layout.size.height()});
    // Keep the collage centered unless its bottom edge would fall under the preview actions.
    const auto scaled = QSizeF(d.layout.size) * d.zoom;
    const qreal top = std::min((height() - scaled.height()) / 2, area.bottom() - scaled.height());
    d.offset = QPointF((width() - scaled.width()) / 2, top) - d.layout.origin * d.zoom;
    d.geometryChanged(showZoomReadout);
}
void ImageStitchingPreviewCanvas::centerImage(quint64 id) {
    auto& d = *m_impl;
    d.cancelGesture();
    if (!d.indexById.contains(id))
        return;
    d.document->select(id);
    const auto bounds = d.itemRect(id);
    if (bounds.isEmpty())
        return;
    d.automaticFit = false;
    d.zoom = std::min({d.zoom, qreal(std::max(1, width() - 48)) / bounds.width(),
                       qreal(std::max(1, height() - 48)) / bounds.height()});
    d.offset = QPointF(width() / 2.0, height() / 2.0) - bounds.center() * d.zoom;
    d.geometryChanged(true);
}
void ImageStitchingPreviewCanvas::preserveViewport() {
    m_impl->automaticFit = false;
}
bool ImageStitchingPreviewCanvas::swapImages(quint64 source, quint64 target) {
    const QScopedValueRollback<bool> swapping(m_impl->swappingImages, true);
    return m_impl->document->swapItems(source, target);
}
void ImageStitchingPreviewCanvas::setEditingEnabled(bool enabled, bool replacementAllowed) {
    if (m_impl->editing == enabled && m_impl->replacementAllowed == replacementAllowed)
        return;
    m_impl->editing = enabled;
    m_impl->replacementAllowed = replacementAllowed;
    m_impl->cancelGesture();
    m_impl->geometryChanged();
}
void ImageStitchingPreviewCanvas::setRenderingEnabled(bool enabled) {
    auto& d = *m_impl;
    if (d.rendering == enabled)
        return;
    d.rendering = enabled;
    d.cancelGesture();
    if (!enabled) {
        d.restoreDetailsOnShow = false;
        d.releaseDetails();
    } else {
        d.refresh();
    }
}
void ImageStitchingPreviewCanvas::retranslateUi() {
    setAccessibleName(text("Image stitching preview"));
    setAccessibleDescription(
        m_impl->freeMode() ? text("Drag to move an image. Hold %1 to snap to other images. Drag "
                                  "a handle to resize around the center.")
                                 .arg(shortcuts::ShortcutDisplayService::instance().modifierText(
                                     kFreeSnapKey.keyboardModifiers()))
                           : text("Drag an image to move or swap it; drag selection handles to "
                                  "scale around its center. Drag with the middle mouse button to "
                                  "pan; scroll to zoom"));
    const std::array<const char*, 8> labels{
        "Rotate clockwise by 90°", "Rotate counterclockwise by 90°",
        "Flip horizontally",       "Flip vertically",
        "Reset transform",         "Replace image",
        "Preview original image",  "Delete image"};
    for (std::size_t i = 0; i < labels.size(); ++i) {
        m_impl->actions[i]->setToolTip(text(labels[i]));
        m_impl->actions[i]->setAccessibleName(m_impl->actions[i]->toolTip());
    }
    update();
}
bool ImageStitchingPreviewCanvas::colorSamplingActive() const {
    return m_impl->sampling.active();
}

void ImageStitchingPreviewCanvas::beginColorSampling(AdColorPicker* picker) {
    auto& d = *m_impl;
    if (!isVisible() || !d.editing || !d.rendering || !d.layout.isValid())
        return;
    d.cancelGesture();
    setFocus(Qt::OtherFocusReason);
    d.sampling.begin(picker, [this] { m_impl->cancelSampling(); });
    setCursor(ScreenshotCanvasColorSamplerWindow::samplingCursor());
    d.toolbar->hide();
    d.zoomReadout->dismiss();
    update();
    emit colorSamplingChanged();
    d.updateSample(mapFromGlobal(QCursor::pos()));
}

bool ImageStitchingPreviewCanvas::event(QEvent* event) {
    auto& d = *m_impl;
    if (d.sampling.active()) {
        switch (event->type()) {
        case QEvent::MouseMove:
            d.updateSample(static_cast<QMouseEvent*>(event)->position());
            event->accept();
            return true;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick: {
            auto* mouse = static_cast<QMouseEvent*>(event);
            mouse->accept();
            if (mouse->button() == Qt::RightButton) {
                d.cancelSampling();
            } else if (mouse->button() == Qt::LeftButton) {
                const QImage sample = d.sampleAt(mouse->position());
                if (sample.isNull())
                    d.hideSample();
                else
                    static_cast<void>(
                        d.sampling.commit(sample, [&d] { d.restoreAfterSampling(); }));
            }
            return true;
        }
        case QEvent::KeyPress:
            event->accept();
            if (shortcuts::commandKey(*static_cast<QKeyEvent*>(event)) == Qt::Key_Escape)
                d.cancelSampling();
            return true;
        case QEvent::ShortcutOverride: // Escape belongs to the sampler before the modal.
        case QEvent::KeyRelease:
        case QEvent::MouseButtonRelease:
        case QEvent::Wheel:
        case QEvent::ContextMenu:
            event->accept();
            return true;
        case QEvent::Leave:
            d.hideSample();
            break;
        case QEvent::WindowDeactivate:
        case QEvent::FocusOut:
            if (d.sampling.previewHasFocus()) {
                // Some backends activate even a non-interactive tool. Let Qt finish
                // the transfer and only reclaim focus from our own magnifier.
                QTimer::singleShot(0, this, [this] {
                    if (m_impl->sampling.previewHasFocus())
                        window()->activateWindow();
                });
            } else {
                d.cancelSampling();
            }
            break;
        default:
            break;
        }
    }
    return QWidget::event(event);
}

void ImageStitchingPreviewCanvas::paintEvent(QPaintEvent* event) {
    const auto& d = *m_impl;
    const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
    QPainter painter(this);
    painter.fillRect(rect(), canvasCheckerboard(theme));
    if (!d.document || d.document->items().isEmpty()) {
        return;
    }
    if (!d.layout.isValid()) {
        painter.setPen(theme.colorError);
        painter.drawText(rect().adjusted(24, 24, -24, -24), Qt::AlignCenter | Qt::TextWordWrap,
                         d.layout.error);
        return;
    }
    d.paintContent(painter, rect(), !d.sampling.active());
    if (d.sampling.active())
        return;
    const auto output = d.mapped(d.canvasBounds());
    const auto selectedId = d.document->selectedId();
    image_stitching_detail::paintPreviewBorder(painter, output, theme.colorBorder);
    if (d.freeDrag && !d.freeDrag->guides.isEmpty()) {
        const qreal halfSpacing = d.cachedSettings.spacing / 2.0;
        QTransform transform;
        transform.translate(d.offset.x(), d.offset.y());
        transform.scale(d.zoom, d.zoom);
        transform.translate(-halfSpacing, -halfSpacing);
        snowCanvasPaintSnapGuides(painter, d.freeDrag->guides, transform, event->region());
    }
    if (!d.freeMode())
        for (const auto id : d.order)
            image_stitching_detail::paintPreviewBorder(painter, d.clipViewportRect(id),
                                                       QColor(0xf0, 0xf0, 0xf0));
    if (d.targetId && d.targetId != d.pressedId)
        snowCanvasPaintSelectionMarquee(painter, d.clipViewportRect(d.targetId));
    snowCanvasPaintImageSelection(painter, d.viewportRect(selectedId));
}
void ImageStitchingPreviewCanvas::resizeEvent(QResizeEvent*) {
    m_impl->cancelGesture();
    m_impl->zoomReadout->layoutIn(rect());
    if (m_impl->automaticFit)
        fitToCanvas();
    m_impl->geometryChanged();
}
void ImageStitchingPreviewCanvas::hideEvent(QHideEvent* event) {
    auto& d = *m_impl;
    // Native minimization sends a hide event while QWidget::isVisible() stays true.
    d.detailsVisible = false;
    d.cancelGesture();
    d.zoomReadout->dismiss();
    d.restoreDetailsOnShow =
        d.restoreDetailsOnShow || !d.details.isEmpty() || !d.detailJobs.isEmpty();
    d.releaseDetails();
    QWidget::hideEvent(event);
}
void ImageStitchingPreviewCanvas::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    auto& d = *m_impl;
    d.detailsVisible = true;
    d.refresh();
    d.geometryChanged();
}
void ImageStitchingPreviewCanvas::mousePressEvent(QMouseEvent* event) {
    auto& d = *m_impl;
    setFocus(Qt::MouseFocusReason);
    if (event->button() == Qt::MiddleButton) {
        d.cancelGesture();
        d.panning = true;
        d.automaticFit = false;
        d.last = event->position();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
    } else if (event->button() == Qt::LeftButton) {
        d.cancelGesture();
        d.automaticFit = false;
        const auto handle = d.handleAt(event->position());
        const auto selected = handle == SnowCanvasSelectionHandle::None
                                  ? d.hitImage(event->position())
                                  : d.document->selectedId();
        d.document->select(selected);
        if (d.editing && selected) {
            d.initialImage = d.itemRect(selected);
            d.pendingImage = d.initialImage;
            d.pressedId = selected;
            d.handle = handle;
            d.press = event->position();
            const int index = d.document->indexOf(selected);
            if (d.freeMode())
                d.beginFreeDrag(index);
            else
                d.pendingPlacement = {
                    d.initialImage.center() - QRectF(d.layout.clipRects[index]).center(),
                    d.initialImage.width() / transformedSize(d.document->items()[index]).width()};
            setCursor(handle == SnowCanvasSelectionHandle::None
                          ? Qt::ClosedHandCursor
                          : image_stitching_detail::resizeCursor(handle));
        }
        event->accept();
    }
}
void ImageStitchingPreviewCanvas::mouseMoveEvent(QMouseEvent* event) {
    auto& d = *m_impl;
    if (d.panning) {
        d.offset += event->position() - d.last;
        d.last = event->position();
        d.geometryChanged();
    } else if (d.pressedId && d.editing && (event->buttons() & Qt::LeftButton)) {
        if (!d.dragging &&
            (event->position() - d.press).manhattanLength() < QApplication::startDragDistance())
            return;
        if (d.freeDrag) {
            d.updateFreeDrag(event->position(),
                             event->modifiers().testAnyFlags(kFreeSnapKey.keyboardModifiers()));
            event->accept();
            return;
        }
        const auto delta = (event->position() - d.press) / d.zoom;
        const auto pending =
            d.handle == SnowCanvasSelectionHandle::None
                ? d.initialImage.translated(delta)
                : image_stitching_detail::centeredResize(d.initialImage, d.handle, delta, d.zoom);
        const int index = d.document->indexOf(d.pressedId);
        if (index < 0)
            return;
        auto candidate = d.document->items()[index];
        candidate.staticPlacement = {pending.center() - QRectF(d.layout.clipRects[index]).center(),
                                     pending.width() / transformedSize(candidate).width()};
        const auto resolved = resolveImageStitchingStaticImageRect(candidate, d.layout.rects[index],
                                                                   d.layout.clipRects[index]);
        if (resolved.isEmpty())
            return;
        d.dragging = true;
        d.pendingPlacement = candidate.staticPlacement;
        d.pendingImage = resolved;
        const auto target =
            d.handle == SnowCanvasSelectionHandle::None ? d.hitCell(event->position()) : 0;
        d.targetId = target != d.pressedId ? target : 0;
        if (d.handle == SnowCanvasSelectionHandle::None)
            setCursor(d.targetId ? Qt::DragMoveCursor : Qt::ClosedHandCursor);
        setProperty("swapTargetId", QVariant::fromValue(d.targetId));
        d.geometryChanged();
    } else {
        const auto handle = d.handleAt(event->position());
        if (handle == SnowCanvasSelectionHandle::None)
            unsetCursor();
        else
            setCursor(image_stitching_detail::resizeCursor(handle));
    }
    event->accept();
}
void ImageStitchingPreviewCanvas::mouseReleaseEvent(QMouseEvent* event) {
    auto& d = *m_impl;
    if (event->button() == Qt::MiddleButton) {
        d.panning = false;
        unsetCursor();
    }
    if (event->button() == Qt::LeftButton && d.pressedId) {
        if (d.dragging && d.editing) {
            QMouseEvent finalMove(QEvent::MouseMove, event->position(), event->globalPosition(),
                                  Qt::NoButton, Qt::LeftButton, event->modifiers());
            mouseMoveEvent(&finalMove);
        }
        const auto id = d.pressedId;
        const auto target = !d.freeDrag && d.handle == SnowCanvasSelectionHandle::None
                                ? d.hitCell(event->position())
                                : 0;
        const auto freePlacement = d.freeDrag ? std::optional(d.freeDrag->pending) : std::nullopt;
        const auto placement = d.pendingPlacement;
        const bool commit = d.dragging && d.editing;
        d.cancelGesture();
        if (commit) {
            if (freePlacement)
                d.document->setFreePlacement(id, *freePlacement);
            else if (target && target != id)
                swapImages(id, target);
            else
                d.document->setStaticPlacement(id, placement);
        }
    }
    d.geometryChanged();
    event->accept();
}
void ImageStitchingPreviewCanvas::wheelEvent(QWheelEvent* event) {
    auto& d = *m_impl;
    d.cancelGesture();
    if (!d.layout.isValid()) {
        event->accept();
        return;
    }
    const double steps = usesPreciseWheelDelta(*event) ? event->pixelDelta().y() / 100.0
                                                       : event->angleDelta().y() / 120.0;
    if (steps != 0) {
        const double next = std::clamp(d.zoom * std::pow(1.15, steps), 0.000000001, 16.0);
        d.offset = event->position() - (event->position() - d.offset) * (next / d.zoom);
        d.zoom = next;
        d.automaticFit = false;
        d.geometryChanged(true);
    }
    event->accept();
}
void ImageStitchingPreviewCanvas::keyPressEvent(QKeyEvent* event) {
    auto& d = *m_impl;
    const auto key = snow_shot::shortcuts::commandKey(*event);
    if (key == kFreeSnapKey.key() && d.freeDrag && d.dragging && !event->isAutoRepeat()) {
        d.updateFreeDrag(d.freeDrag->pointer, true);
    } else if (key == Qt::Key_F || key == Qt::Key_Home) {
        fitToCanvas(true);
    } else if ((key == Qt::Key_Delete || key == Qt::Key_Backspace) && d.editing) {
        d.document->remove(d.document->selectedId());
    } else if (key == Qt::Key_Escape) {
        const bool active = d.pressedId != 0;
        d.cancelGesture();
        if (!active)
            d.document->select(0);
        d.geometryChanged();
    } else if (key == Qt::Key_Left || key == Qt::Key_Up || key == Qt::Key_Right ||
               key == Qt::Key_Down) {
        const auto index = d.indexById.value(d.document->selectedId(), -1);
        const int delta = key == Qt::Key_Left || key == Qt::Key_Up ? -1 : 1;
        if (!d.order.isEmpty())
            centerImage(d.order[qBound(qsizetype{0}, index + delta, d.order.size() - 1)]);
    } else {
        QWidget::keyPressEvent(event);
        return;
    }
    event->accept();
}
void ImageStitchingPreviewCanvas::keyReleaseEvent(QKeyEvent* event) {
    auto& d = *m_impl;
    if (snow_shot::shortcuts::commandKey(*event) == kFreeSnapKey.key() && d.freeDrag &&
        d.dragging && !event->isAutoRepeat()) {
        d.updateFreeDrag(d.freeDrag->pointer, false);
        event->accept();
    } else {
        QWidget::keyReleaseEvent(event);
    }
}
void ImageStitchingPreviewCanvas::focusOutEvent(QFocusEvent* event) {
    if (m_impl->freeDrag) {
        m_impl->cancelGesture();
        m_impl->geometryChanged();
    }
    QWidget::focusOutEvent(event);
}
void ImageStitchingPreviewCanvas::dragEnterEvent(QDragEnterEvent* event) {
    m_impl->cancelGesture();
    if (m_impl->editing && dragItem(event->mimeData(), m_impl->document))
        event->acceptProposedAction();
}
void ImageStitchingPreviewCanvas::dragMoveEvent(QDragMoveEvent* event) {
    m_impl->targetId = m_impl->hitCell(event->position());
    if (m_impl->targetId && m_impl->targetId != dragItem(event->mimeData(), m_impl->document))
        event->acceptProposedAction();
    else
        event->ignore();
    update();
}
void ImageStitchingPreviewCanvas::dragLeaveEvent(QDragLeaveEvent*) {
    m_impl->targetId = 0;
    update();
}
void ImageStitchingPreviewCanvas::dropEvent(QDropEvent* event) {
    const auto target = m_impl->hitCell(event->position());
    const auto source = dragItem(event->mimeData(), m_impl->document);
    m_impl->targetId = 0;
    if (m_impl->editing && target && source && swapImages(source, target))
        event->acceptProposedAction();
    update();
}
void ImageStitchingPreviewCanvas::changeEvent(QEvent* event) {
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QWidget::changeEvent(event);
}

struct ImageStitchingEditorWidget::Impl {
    struct LengthEditor {
        AdFormItem* field = nullptr;
        QLabel* label = nullptr;
        AdInputNumber* input = nullptr;
        AdSegmented* unit = nullptr;
        bool percentage = false;

        void displayPixels(int pixels, int reference) const {
            const QSignalBlocker blocker(input);
            if (percentage && reference == 0)
                input->clear();
            else
                input->setValue(percentage ? 100.0 * pixels / reference : pixels);
        }
    };
    enum class CountEdit { Idle, Incomplete, Acceptable };
    ImageStitchingEditorWidget* owner = nullptr;
    ImageStitchingDocument* document = nullptr;
    ImageStitchingPreviewCanvas* canvas = nullptr;
    image_stitching_detail::OriginalPreview* originalPreview = nullptr;
    ImageStitchingPdfPageGrid* pdfGrid = nullptr;
    ImageStitchingPdfTemplateWidget* pdfTemplate = nullptr;
    ImageStitchingPdfSettingsWidget* pdfSettings = nullptr;
    AdSegmented* outputType = nullptr;
    AdFormItem* outputTypeField = nullptr;
    AdFormItem* pdfSettingsField = nullptr;
    ImageDropSurface* emptyState = nullptr;
    QLabel* emptyPrompt = nullptr;
    AdButton* emptyAdd = nullptr;
    ImageDropSurface* dropHint = nullptr;
    QWidget* thumbnailRow = nullptr;
    QWidget* outputDescription = nullptr;
    QLabel* dimensions = nullptr;
    QLabel* total = nullptr;
    AdButton* add = nullptr;
    AdButton* clear = nullptr;
    AdButton* reverse = nullptr;
    AdButton* fit = nullptr;
    CanvasActionToolbar* canvasToolbar = nullptr;
    AdScrollArea* strip = nullptr;
    QWidget* thumbnails = nullptr;
    QHBoxLayout* thumbnailLayout = nullptr;
    QHash<quint64, ImageStitchingThumbnail*> thumbnailById;
    quint64 selectedThumbnail = 0;
    AdForm* form = nullptr;
    AdSegmented* layoutType = nullptr;
    AdSegmented* layoutStyle = nullptr;
    AdSegmented* layoutDirection = nullptr;
    AdInputNumber* layoutCount = nullptr;
    CountEdit countEdit = CountEdit::Idle;
    AdFormItem* typeField = nullptr;
    AdFormItem* styleField = nullptr;
    AdFormItem* directionField = nullptr;
    AdFormItem* countField = nullptr;
    AdFormItem* sizingField = nullptr;
    AdFormItem* backgroundField = nullptr;
    AdSegmented* sizing = nullptr;
    LengthEditor border;
    LengthEditor spacing;
    AdColorPicker* color = nullptr;
    std::array<ImageStitchingColorPresetButton*, 8> presets{};
    ImageStitchingSettings cachedSettings;
    int referencePixels = 0;
    bool initialized = false;
    bool syncing = false;
    bool loading = false;
    bool exporting = false;

    void positionDropHint() {
        const auto* target = document->outputType() == ImageStitchingOutputType::PdfDocument
                                 ? (document->lastValidPdfSettings().stitchingMethod ==
                                            ImageStitchingPdfStitchingMethod::TemplateBased
                                        ? static_cast<QWidget*>(pdfTemplate)
                                        : static_cast<QWidget*>(pdfGrid))
                             : document->items().isEmpty() ? static_cast<QWidget*>(emptyState)
                                                           : static_cast<QWidget*>(canvas);
        dropHint->setGeometry(target->geometry());
        dropHint->raise();
        positionCanvasToolbar();
    }
    void updateSamplerButton() {
        if (auto* sampler = color->previewContent()) {
            const auto label = text("Pick color from preview");
            sampler->setToolTip(label);
            sampler->setAccessibleName(label);
            sampler->setEnabled(canvas->isVisible() && canvas->canFitToCanvas() && !exporting);
        }
    }
    void positionCanvasToolbar() {
        const bool pdf = document->outputType() == ImageStitchingOutputType::PdfDocument;
        const bool visible = !pdf && !canvas->colorSamplingActive();
        canvasToolbar->setVisible(visible);
        if (!visible)
            return;
        const auto* target = document->items().isEmpty() ? static_cast<QWidget*>(emptyState)
                                                         : static_cast<QWidget*>(canvas);
        canvasToolbar->adjustSize();
        canvasToolbar->move(target->x() + (target->width() - canvasToolbar->width()) / 2,
                            target->y() + target->height() - canvasToolbar->height() -
                                kCanvasToolbarBottomInset);
        canvasToolbar->raise();
    }
    bool acceptsImageDrop(const QMimeData* mime, Qt::DropActions actions) const {
        return !loading && !exporting && actions.testFlag(Qt::CopyAction) &&
               !droppedImageFiles(mime).isEmpty();
    }
    int lengthReference() const {
        const auto settings = document->settings();
        const bool width = settings.usesColumnWidth();
        // Automatic frames already carry the resolved column width or row height.
        // Free uses original sizes. Keep percentage editing available even for oversized output.
        if (settings.layoutType != ImageStitchingLayoutType::Free) {
            const auto layout = document->layout();
            if (layout.isValid()) {
                const QRect& frame = layout.clipRects.front();
                return width ? frame.width() : frame.height();
            }
        }
        int reference = 0;
        for (const auto& item : document->items()) {
            const auto size = transformedSize(item);
            reference = std::max(reference, width ? size.width() : size.height());
            if (settings.usesFirstImageSize())
                break;
        }
        return reference;
    }
    void syncLengthInputs(int reference) {
        const auto settings = document->settings();
        const auto description =
            text(settings.layoutType == ImageStitchingLayoutType::Free
                     ? (settings.sizing == ImageStitchingSizing::Uniform
                            ? "Percentage of the first image’s original height after rotation"
                            : "Percentage of the greatest original image height after rotation")
                 : settings.layoutType == ImageStitchingLayoutType::Custom
                     ? (settings.usesColumnWidth() ? "Percentage of the column width"
                                                   : "Percentage of the row height")
                 : settings.layoutType == ImageStitchingLayoutType::Vertical
                     ? "Percentage of the widest image after sizing"
                     : "Percentage of the tallest image after sizing");
        const auto sync = [reference, &description](LengthEditor& editor, int pixels,
                                                    const char* pixelName,
                                                    const char* percentageName) {
            const QSignalBlocker blocker(editor.input);
            editor.input->setRange(0, editor.percentage && reference > 0
                                          ? 100.0 * std::numeric_limits<int>::max() / reference
                                          : std::numeric_limits<int>::max());
            editor.input->setSuffixText(editor.percentage ? QStringLiteral("%") : text(" px"));
            editor.input->setAccessibleName(text(editor.percentage ? percentageName : pixelName));
            editor.input->setToolTip(editor.percentage ? description : text(pixelName));
            editor.unit->setToolTip(description);
            editor.input->setEnabled(!editor.percentage || reference > 0);
            editor.displayPixels(pixels, reference);
        };
        // Unit and display rounding changes must never alter the stored output pixels.
        sync(border, settings.border, "Outer border in output pixels",
             "Outer border in percentage");
        sync(spacing, settings.spacing, "Image spacing in output pixels",
             "Image spacing in percentage");
    }
    void changeLengthUnit(LengthEditor& editor, const QVariant& value) {
        if (syncing)
            return;
        if (auto* focus = QApplication::focusWidget();
            focus && (focus == editor.input || editor.input->isAncestorOf(focus)))
            focus->clearFocus();
        editor.percentage = value.toString() == QStringLiteral("percentage");
        syncLengthInputs(lengthReference());
    }
    void commitLength(const LengthEditor& editor, double value, const QString& field,
                      int ImageStitchingSettings::* member) {
        const double raw = editor.percentage ? value * referencePixels / 100.0 : value;
        const int pixels = qRound(std::clamp(raw, 0.0, double(std::numeric_limits<int>::max())));
        if (pixels == document->settings().*member) {
            // Rounding can leave the document unchanged, so no refresh will follow.
            editor.displayPixels(pixels, referencePixels);
            return;
        }
        settingsChanged(field, [member, pixels](ImageStitchingSettings& settings) {
            settings.*member = pixels;
        });
    }
    void syncLayoutCount() {
        countEdit = CountEdit::Idle;
        const QSignalBlocker blocker(layoutCount);
        layoutCount->setValue(document->settings().custom.count.value_or(1));
    }
    void commitLayoutCount() {
        countEdit = CountEdit::Idle;
        if (!layoutCount->hasValue()) {
            syncLayoutCount();
            return;
        }
        const int count = qRound(layoutCount->value());
        if (document->settings().custom.count != count)
            settingsChanged(
                QStringLiteral("custom_count"),
                [count](ImageStitchingSettings& settings) { settings.custom.count = count; });
    }
    void enabled() {
        if (loading || exporting)
            dropHint->hide();
        add->setEnabled(!loading && !exporting);
        add->setBusy(loading);
        clear->setEnabled(!exporting && !document->items().isEmpty());
        reverse->setEnabled(!loading && !exporting && document->items().size() > 1 &&
                            document->settings().layoutType != ImageStitchingLayoutType::Free);
        fit->setEnabled(canvas->canFitToCanvas());
        form->setEnabled(!exporting);
        for (auto* thumbnail : thumbnailById)
            thumbnail->setEditingEnabled(!exporting, !loading);
        canvas->setEditingEnabled(!exporting, !loading);
        updateSamplerButton();
        emptyAdd->setEnabled(!loading && !exporting);
        emptyAdd->setBusy(loading);
        pdfGrid->setLoading(loading);
        pdfGrid->setExportBusy(exporting);
        pdfTemplate->setLoading(loading);
        pdfTemplate->setExportBusy(exporting);
        positionCanvasToolbar();
    }
    void settingsChanged(const QString& field,
                         const std::function<void(ImageStitchingSettings&)>& edit) {
        if (syncing)
            return;
        canvas->preserveViewport();
        auto settings = document->settings();
        edit(settings);
        document->setSettings(settings);
        emit owner->settingsEdited(field);
    }
    void showStaticDimensions(QSize size) {
        dimensions->setText(
            size.isEmpty() ? QString{} : text("%1 × %2 px").arg(size.width()).arg(size.height()));
        dimensions->setVisible(!size.isEmpty());
    }
    void refreshPdfDescription() {
        const auto settings = document->lastValidPdfSettings();
        const bool templateMode =
            settings.stitchingMethod == ImageStitchingPdfStitchingMethod::TemplateBased;
        QSize pixels(1, 1);
        if (!templateMode && settings.paperSize == ImageStitchingPdfPaperSize::ImageSize) {
            const auto selected = document->indexOf(document->selectedId());
            pixels = selected < 0 ? QSize{} : transformedSize(document->items()[selected]);
        }
        const auto page = calculateImageStitchingPdfPageLayout(pixels, settings);
        const auto composed =
            templateMode ? calculateImageStitchingPdfComposedPage(document->items(), settings, 0)
                         : ImageStitchingPdfComposedPage{};
        const auto size =
            templateMode && composed.isValid() ? composed.pageMillimeters : page.pageMillimeters;
        dimensions->setText((templateMode ? composed.isValid() : page.isValid())
                                ? text("%1 × %2 mm")
                                      .arg(owner->locale().toString(size.width(), 'g', 6))
                                      .arg(owner->locale().toString(size.height(), 'g', 6))
                                : QString{});
        dimensions->setVisible(templateMode ? composed.isValid() : page.isValid());
        total->setText(text("Total: %1 pages")
                           .arg(imageStitchingPdfPageCount(document->items().size(), settings)));
    }
    bool pruneThumbnails() {
        const auto count = thumbnailById.size();
        for (auto it = thumbnailById.begin(); it != thumbnailById.end();) {
            if (document->indexOf(it.key()) >= 0) {
                ++it;
                continue;
            }
            thumbnailLayout->removeWidget(it.value());
            it.value()->hide();
            it.value()->deleteLater();
            it = thumbnailById.erase(it);
        }
        return count != thumbnailById.size();
    }
    void refresh(bool force = false) {
        syncing = true;
        const bool pdf = document->outputType() == ImageStitchingOutputType::PdfDocument;
        if (pdf)
            originalPreview->close();
        outputType->setCurrentValue(pdf ? QStringLiteral("pdf") : QStringLiteral("static"));
        pdfSettingsField->setItemHidden(!pdf);
        pdfSettings->setVisible(pdf);
        const bool templateMode = pdf && document->lastValidPdfSettings().stitchingMethod ==
                                             ImageStitchingPdfStitchingMethod::TemplateBased;
        pdfGrid->setVisible(pdf && !templateMode);
        pdfTemplate->setVisible(templateMode);
        const auto nextSettings = document->settings();
        const bool custom = !pdf && nextSettings.layoutType == ImageStitchingLayoutType::Custom;
        for (auto* field : {typeField, border.field, spacing.field, backgroundField})
            field->setItemHidden(pdf);
        for (auto* field : {styleField, directionField, countField})
            field->setItemHidden(!custom);
        sizingField->setItemHidden(pdf || nextSettings.isMasonry());
        canvas->setRenderingEnabled(!pdf);
        if (pdf) {
            // A language change can arrive while the static controls are hidden.
            if (force)
                initialized = false;
            canvas->hide();
            thumbnailRow->hide();
            if (pruneThumbnails())
                thumbnails->adjustSize();
            emptyState->hide();
            dropHint->hide();
            refreshPdfDescription();
            syncing = false;
            enabled();
            return;
        }
        force = force || !initialized;
        const bool backgroundOnly = !force &&
                                    nextSettings.background != cachedSettings.background &&
                                    sameLayoutSettings(nextSettings, cachedSettings) &&
                                    thumbnailById.size() == document->items().size();
        if (force || nextSettings.background != cachedSettings.background) {
            color->setValue(AdColorValue::solid(nextSettings.background));
            for (std::size_t i = 0; i < presets.size(); ++i)
                presets[i]->setSelected(nextSettings.background ==
                                        QColor(QString::fromLatin1(kColorValues[i])));
        }
        if (backgroundOnly) {
            syncing = false;
            cachedSettings = nextSettings;
            return;
        }
        const bool layoutTypeChanged = nextSettings.layoutType != cachedSettings.layoutType;
        if (force || layoutTypeChanged)
            layoutType->setCurrentValue(imageStitchingLayoutTypeKey(nextSettings.layoutType));
        if (force || nextSettings.custom.style != cachedSettings.custom.style)
            layoutStyle->setCurrentValue(nextSettings.custom.style ==
                                                 ImageStitchingLayoutStyle::Grid
                                             ? QStringLiteral("grid")
                                             : QStringLiteral("masonry"));
        if (force || nextSettings.custom.direction != cachedSettings.custom.direction) {
            const bool vertical =
                nextSettings.custom.direction == ImageStitchingLayoutDirection::Vertical;
            layoutDirection->setCurrentValue(vertical ? QStringLiteral("vertical")
                                                      : QStringLiteral("horizontal"));
            const auto label = text(vertical ? "Columns" : "Rows");
            countField->setLabel(label);
            layoutCount->setAccessibleName(label);
        }
        // The first import may finish while the user is still typing.
        if (countEdit == CountEdit::Idle &&
            (force || nextSettings.custom.count != cachedSettings.custom.count))
            syncLayoutCount();
        if (force || nextSettings.sizing != cachedSettings.sizing)
            sizing->setCurrentValue(nextSettings.sizing == ImageStitchingSizing::Uniform
                                        ? QStringLiteral("uniform")
                                        : QStringLiteral("original"));
        const int reference = lengthReference();
        if (force || reference != referencePixels || layoutTypeChanged ||
            nextSettings.custom.direction != cachedSettings.custom.direction ||
            nextSettings.sizing != cachedSettings.sizing ||
            nextSettings.border != cachedSettings.border ||
            nextSettings.spacing != cachedSettings.spacing)
            syncLengthInputs(reference);
        referencePixels = reference;
        cachedSettings = nextSettings;
        initialized = true;
        syncing = false;
        const bool countChanged = thumbnailById.size() != document->items().size();
        bool thumbnailsChanged = pruneThumbnails();
        QHash<QWidget*, int> thumbnailPositions;
        for (int index = 0; index < thumbnailLayout->count(); ++index)
            thumbnailPositions.insert(thumbnailLayout->itemAt(index)->widget(), index);
        int ordinal = 0;
        for (const auto& item : document->items()) {
            auto* thumbnail = thumbnailById.value(item.id);
            if (!thumbnail) {
                thumbnail = new ImageStitchingThumbnail(document, item.id, thumbnails);
                thumbnail->selected = [this](quint64 id) { canvas->centerImage(id); };
                thumbnail->swapRequested = [this](quint64 source, quint64 target) {
                    return canvas->swapImages(source, target);
                };
                thumbnail->editStarted = [this] { canvas->preserveViewport(); };
                thumbnail->replaceRequested = [this](quint64 id) {
                    emit owner->replaceImageRequested(id);
                };
                thumbnailById.insert(item.id, thumbnail);
                thumbnail->setEditingEnabled(!exporting, !loading);
                thumbnailPositions.insert(thumbnail, thumbnailLayout->count());
                thumbnailLayout->addWidget(thumbnail);
                thumbnailsChanged = true;
            }
            thumbnail->setItem(item, ++ordinal, force);
            const int targetIndex = ordinal - 1;
            const int currentIndex = thumbnailPositions.value(thumbnail);
            if (currentIndex != targetIndex) {
                // Earlier slots are final, so currentIndex is always beyond targetIndex. Swap
                // two layout items directly instead of shifting every intervening thumbnail.
                auto* desired = thumbnailLayout->takeAt(currentIndex);
                auto* displaced = thumbnailLayout->takeAt(targetIndex);
                thumbnailLayout->insertItem(targetIndex, desired);
                thumbnailLayout->insertItem(currentIndex, displaced);
                thumbnailPositions.insert(thumbnail, targetIndex);
                thumbnailPositions.insert(displaced->widget(), currentIndex);
                thumbnailsChanged = true;
            }
        }
        if (thumbnailsChanged)
            thumbnails->adjustSize();
        const bool empty = document->items().isEmpty();
        canvas->setVisible(!empty);
        thumbnailRow->setVisible(!empty);
        emptyState->setVisible(empty);
        positionDropHint();
        const auto layout = document->layout();
        fit->setEnabled(layout.isValid());
        showStaticDimensions(layout.isValid() ? layout.size : QSize{});
        total->setText(text("Total: %1 images").arg(document->items().size()));
        if (countChanged || force || layoutTypeChanged)
            enabled();
    }
    void theme() {
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(owner);
        auto labelFont = form->font();
        labelFont.setPixelSize(qMax(12, qRound(theme.fontSize)));
        labelFont.setWeight(QFont::Normal);
        for (auto* label : {border.label, spacing.label}) {
            label->setFont(labelFont);
            auto palette = label->palette();
            palette.setColor(QPalette::WindowText, theme.colorText);
            palette.setColor(QPalette::Disabled, QPalette::WindowText, theme.colorTextDisabled);
            label->setPalette(palette);
        }
        for (auto* label : {dimensions, total})
            styles::applyOutputDescriptionStyle(*label, form->font(), theme);
        emptyState->refreshTheme();
        dropHint->refreshTheme();
        const auto metric = styles::ThemeManager::instance().themeColorScheme().metricAlias;
        outputDescription->layout()->setSpacing(metric.marginSM);
        owner->update();
        for (auto* thumbnail : thumbnailById)
            thumbnail->update();
    }
};

ImageStitchingEditorWidget::ImageStitchingEditorWidget(ImageStitchingDocument* document,
                                                       QWidget* parent)
    : QWidget(parent), m_impl(std::make_unique<Impl>()) {
    auto& d = *m_impl;
    d.owner = this;
    d.document = document;
    d.selectedThumbnail = document->selectedId();
    setObjectName(QStringLiteral("collageEditorWidget"));
    setAcceptDrops(true);
    const auto theme = styles::ThemeManager::instance().themeColorScheme().metricAlias;
    d.outputDescription = new QWidget(this);
    d.outputDescription->setObjectName(QStringLiteral("collageOutputDescription"));
    d.outputDescription->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    d.outputDescription->hide();
    auto* descriptionLayout = new QHBoxLayout(d.outputDescription);
    descriptionLayout->setContentsMargins(0, 0, 0, 0);
    descriptionLayout->setSpacing(theme.marginSM);
    d.dimensions = new QLabel(d.outputDescription);
    d.dimensions->setObjectName(QStringLiteral("collageOutputDimensions"));
    d.total = new QLabel(d.outputDescription);
    d.total->setObjectName(QStringLiteral("collageImageTotal"));
    for (auto* label : {d.dimensions, d.total}) {
        label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        label->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        descriptionLayout->addWidget(label, 0, Qt::AlignVCenter);
    }
    descriptionLayout->addStretch(1);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(theme.marginSM);
    auto* body = new QHBoxLayout;
    body->setSpacing(theme.marginMD);
    auto* previewColumn = new QVBoxLayout;
    previewColumn->setSpacing(theme.marginXS);
    d.canvas = new ImageStitchingPreviewCanvas(document, this);
    d.originalPreview = new image_stitching_detail::OriginalPreview(
        document, this, "collageOriginalViewer", "ImageStitchingEditorWidget");
    connect(d.canvas, &ImageStitchingPreviewCanvas::previewSizeChanged, this, [this](QSize size) {
        if (m_impl->document->outputType() == ImageStitchingOutputType::StaticImage)
            m_impl->showStaticDimensions(size);
    });
    connect(d.canvas, &ImageStitchingPreviewCanvas::replaceImageRequested, this,
            &ImageStitchingEditorWidget::replaceImageRequested);
    connect(d.canvas, &ImageStitchingPreviewCanvas::previewOriginalRequested, this,
            [this](quint64 id) { m_impl->originalPreview->open(id); });
    previewColumn->addWidget(d.canvas, 1);
    d.pdfGrid = new ImageStitchingPdfPageGrid(document, this);
    previewColumn->addWidget(d.pdfGrid, 1);
    d.pdfTemplate = new ImageStitchingPdfTemplateWidget(document, this);
    previewColumn->addWidget(d.pdfTemplate, 1);
    d.emptyState = new ImageDropSurface(false, this);
    d.emptyState->setObjectName(QStringLiteral("collageEmptyState"));
    auto* emptyLayout = static_cast<QVBoxLayout*>(d.emptyState->layout());
    d.emptyPrompt = d.emptyState->title;
    d.emptyPrompt->setObjectName(QStringLiteral("collageEmptyPrompt"));
    d.emptyState->description->setObjectName(QStringLiteral("collageEmptyDropDescription"));
    d.emptyAdd = new AdButton(d.emptyState);
    d.emptyAdd->setObjectName(QStringLiteral("collageEmptyAddImages"));
    d.emptyAdd->setIconRef(icons::Plus());
    d.emptyAdd->setButtonStyle(AdButton::ButtonStyle::Solid);
    d.emptyAdd->setAccentRole(AdButton::AccentRole::Primary);
    d.emptyAdd->setFocusPolicy(Qt::StrongFocus);
    emptyLayout->insertSpacing(emptyLayout->count() - 1, 8);
    emptyLayout->insertWidget(emptyLayout->count() - 1, d.emptyAdd, 0, Qt::AlignHCenter);
    previewColumn->addWidget(d.emptyState, 1);
    body->addLayout(previewColumn, 1);

    d.dropHint = new ImageDropSurface(true, this);
    d.dropHint->setObjectName(QStringLiteral("collageDropHint"));
    d.dropHint->title->setObjectName(QStringLiteral("collageDropTitle"));
    d.dropHint->description->setObjectName(QStringLiteral("collageDropDescription"));
    d.dropHint->hide();

    auto* formScroll = new AdScrollArea(this);
    formScroll->setObjectName(QStringLiteral("collageSettingsScroll"));
    d.form = new AdForm;
    d.form->setObjectName(QStringLiteral("collageSettingsForm"));
    d.form->setFormLayout(AdForm::FormLayout::Vertical);
    d.form->setLabelAlign(AdForm::LabelAlign::Left);
    d.form->setColon(false);
    d.form->setRequiredMark(AdForm::RequiredMark::Hidden);
    styles::configureImageFormScrollArea(*formScroll, *d.form);
    body->addWidget(formScroll);
    outer->addLayout(body, 1);

    const auto segmented = [&d](const char* name, const char* first, const char* second,
                                AdFormItem*& field) {
        auto* control = new AdSegmented(d.form);
        control->setObjectName(QString::fromLatin1(name));
        control->setDistribution(AdSegmented::Distribution::Fill);
        control->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        control->addOption({}, QString::fromLatin1(first));
        control->addOption({}, QString::fromLatin1(second));
        field = d.form->addField({}, control, QString::fromLatin1(name));
        return control;
    };
    d.outputType = new AdSegmented(d.form);
    d.outputType->setObjectName(QStringLiteral("collageImageType"));
    d.outputType->setDistribution(AdSegmented::Distribution::Fill);
    d.outputType->addOption({}, QStringLiteral("static"));
    d.outputType->addOption({}, QStringLiteral("pdf"));
    d.outputTypeField = d.form->addField({}, d.outputType, QStringLiteral("output_type"));
    d.layoutType = segmented("collageLayoutType", "vertical", "horizontal", d.typeField);
    d.layoutType->addOption({}, QStringLiteral("free"));
    d.layoutType->addOption({}, QStringLiteral("custom"));
    d.layoutStyle = segmented("collageLayoutStyle", "grid", "masonry", d.styleField);
    d.layoutDirection =
        segmented("collageLayoutDirection", "vertical", "horizontal", d.directionField);
    d.layoutCount = new AdInputNumber(d.form);
    d.layoutCount->setObjectName(QStringLiteral("collageLayoutCount"));
    d.layoutCount->setDecimals(0);
    d.layoutCount->setRange(1, std::numeric_limits<int>::max());
    d.layoutCount->setSingleStep(1);
    d.layoutCount->setStepButtonLayout(AdInputNumber::StepButtonLayout::Compact);
    d.layoutCount->setKeyboardTracking(false);
    d.layoutCount->setWheelStepEnabled(false);
    d.layoutCount->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    d.countField = d.form->addField({}, d.layoutCount, d.layoutCount->objectName());
    d.sizing = segmented("collageSizing", "uniform", "original", d.sizingField);
    const auto number = [&d](Impl::LengthEditor& editor, const char* name) {
        auto* field = new QWidget(d.form);
        field->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        auto* layout = new QVBoxLayout(field);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(8);
        auto* header = new QHBoxLayout;
        header->setSpacing(8);
        editor.label = new QLabel(field);
        editor.label->setObjectName(QString::fromLatin1(name) + QStringLiteral("Label"));
        editor.label->setWordWrap(true);
        header->addWidget(editor.label, 1);
        editor.unit = new AdSegmented(field);
        editor.unit->setObjectName(QString::fromLatin1(name) + QStringLiteral("UnitSegmented"));
        editor.unit->setControlSize(AdSegmented::ControlSize::Small);
        editor.unit->setDistribution(AdSegmented::Distribution::Content);
        editor.unit->addOption({}, QStringLiteral("pixels"));
        editor.unit->addOption({}, QStringLiteral("percentage"));
        editor.unit->setCurrentValue(QStringLiteral("pixels"));
        header->addWidget(editor.unit, 0, Qt::AlignRight | Qt::AlignVCenter);
        layout->addLayout(header);
        auto* input = new AdInputNumber(field);
        input->setObjectName(QString::fromLatin1(name));
        input->setDecimals(0);
        input->setRange(0, std::numeric_limits<int>::max());
        input->setSingleStep(1);
        input->setStepButtonLayout(AdInputNumber::StepButtonLayout::Compact);
        input->setSuffixText(text(" px"));
        input->setKeyboardTracking(false);
        input->setWheelStepEnabled(false);
        input->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        layout->addWidget(input);
        editor.field = d.form->addField({}, field, QString::fromLatin1(name));
        editor.input = input;
    };
    number(d.border, "collageOuterBorder");
    number(d.spacing, "collageImageSpacing");
    auto* colors = new QWidget(d.form);
    colors->setObjectName(QStringLiteral("collageBackgroundColors"));
    colors->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* colorLayout = new QHBoxLayout(colors);
    colorLayout->setContentsMargins(0, 0, 0, 0);
    colorLayout->setSpacing(theme.marginXS);
    d.color = new AdColorPicker(colors);
    d.color->setObjectName(QStringLiteral("collageBackgroundColor"));
    d.color->setAlphaChannelEnabled(true);
    d.color->setAllowClear(true);
    d.color->setMode(AdColorPicker::Mode::Solid);
    d.color->setModeOptions({AdColorPicker::Mode::Solid});
    d.color->setTriggerTextVisible(false);
    d.color->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto* presets = new QWidget(colors);
    auto* presetLayout = new QHBoxLayout(presets);
    presetLayout->setContentsMargins(0, 0, 0, 0);
    presetLayout->setSpacing(theme.marginXXS);
    for (std::size_t i = 0; i < d.presets.size(); ++i) {
        auto* button = new ImageStitchingColorPresetButton(
            QColor(QString::fromLatin1(kColorValues[i])), presets);
        d.presets[i] = button;
        button->setObjectName(QStringLiteral("collageColorPreset_%1").arg(i));
        presetLayout->addWidget(button);
        connect(button, &QAbstractButton::clicked, this, [this, i, button] {
            m_impl->settingsChanged(
                QStringLiteral("background_color"), [i](ImageStitchingSettings& settings) {
                    settings.background = QColor(QString::fromLatin1(kColorValues[i]));
                });
            button->setSelected(true);
        });
    }
    colorLayout->addWidget(presets, 0, Qt::AlignVCenter);
    auto* colorSeparator = new AdDivider(colors);
    colorSeparator->setObjectName(QStringLiteral("collageColorSeparator"));
    colorSeparator->setOrientation(AdDivider::Orientation::Vertical);
    AdDivider::MetricTokens separatorMetrics;
    separatorMetrics.verticalMarginInline = 1;
    colorSeparator->setComponentTokens({{}, separatorMetrics});
    colorSeparator->setFixedHeight(24);
    colorLayout->addWidget(colorSeparator, 0, Qt::AlignVCenter);
    colorLayout->addWidget(d.color, 0, Qt::AlignVCenter);
    colorLayout->addStretch(1);
    d.backgroundField = d.form->addField({}, colors, QStringLiteral("background"));
    d.pdfSettings = new ImageStitchingPdfSettingsWidget(document, d.form);
    d.pdfSettingsField = d.form->addField({}, d.pdfSettings, QStringLiteral("pdf_settings"));
    d.pdfSettingsField->setNoStyle(true);
    d.form->layout()->setAlignment(Qt::AlignTop);

    d.thumbnailRow = new QWidget(this);
    d.thumbnailRow->setObjectName(QStringLiteral("collageThumbnailRow"));
    auto* stripRow = new QHBoxLayout(d.thumbnailRow);
    stripRow->setContentsMargins(0, 0, 0, 0);
    stripRow->setSpacing(theme.marginSM);
    d.strip = new AdScrollArea(this);
    d.strip->setObjectName(QStringLiteral("collageThumbnailStrip"));
    d.strip->setFrameShape(QFrame::NoFrame);
    d.strip->setWidgetResizable(false);
    // AdScrollArea overlays its own bars; enabling Qt's bars also reserves a second row.
    d.strip->setFitToWidth(false);
    d.strip->setFixedHeight(kThumbnailSize.height() + 2 * kThumbnailMargin);
    d.thumbnails = new QWidget;
    d.thumbnails->setObjectName(QStringLiteral("collageThumbnails"));
    d.thumbnailLayout = new QHBoxLayout(d.thumbnails);
    d.thumbnailLayout->setContentsMargins(kThumbnailMargin, kThumbnailMargin, kThumbnailMargin,
                                          kThumbnailMargin);
    d.thumbnailLayout->setSpacing(theme.marginXS);
    d.thumbnailLayout->setSizeConstraint(QLayout::SetFixedSize);
    d.strip->setContentWidget(d.thumbnails);
    d.strip->setAutoFillBackground(false);
    d.strip->viewport()->setAutoFillBackground(false);
    // QScrollArea::setWidget enables background filling on the content widget.
    d.thumbnails->setAutoFillBackground(false);
    stripRow->addWidget(d.strip, 1);
    d.canvasToolbar = new CanvasActionToolbar(CanvasActionToolbar::Role::Preview, this);
    d.canvasToolbar->setObjectName(QStringLiteral("collageCanvasToolbar"));
    d.reverse = d.canvasToolbar->addAction(
        snow_shot::presentation::icons::custom::outlined::ReverseOrder(), "collageReverseImages");
    d.add = d.canvasToolbar->addAction(icons::Plus(), "collageAddImages");
    d.canvasToolbar->addSeparator();
    d.fit = d.canvasToolbar->addAction(icons::Fullscreen(), "collageFitToCanvas");
    d.fit->setEnabled(d.canvas->canFitToCanvas());
    connect(d.fit, &QAbstractButton::clicked, this, [this] { m_impl->canvas->fitToCanvas(true); });
    d.clear = d.canvasToolbar->addAction(icons::IconDelete(), "collageClearAll");
    d.clear->setAccentRole(AdButton::AccentRole::Danger);
    d.canvas->setContentsMargins(0, 0, 0,
                                 d.canvasToolbar->sizeHint().height() + kCanvasToolbarBottomInset);
    d.canvas->installEventFilter(this);
    d.emptyState->installEventFilter(this);
    previewColumn->addWidget(d.thumbnailRow);

    connect(d.add, &QAbstractButton::clicked, this,
            &ImageStitchingEditorWidget::addImagesRequested);
    connect(d.emptyAdd, &QAbstractButton::clicked, this,
            &ImageStitchingEditorWidget::addImagesRequested);
    connect(d.clear, &QAbstractButton::clicked, this, &ImageStitchingEditorWidget::clearRequested);
    connect(d.reverse, &QAbstractButton::clicked, this, [this] {
        if (!m_impl->loading && !m_impl->exporting) {
            m_impl->canvas->preserveViewport();
            m_impl->document->reverseItems();
        }
    });
    connect(d.outputType, &AdSegmented::currentValueChanged, this, [this](const QVariant& value) {
        if (!m_impl->syncing && !m_impl->exporting)
            m_impl->document->setOutputType(value.toString() == QStringLiteral("pdf")
                                                ? ImageStitchingOutputType::PdfDocument
                                                : ImageStitchingOutputType::StaticImage);
    });
    connect(d.pdfSettings, &ImageStitchingPdfSettingsWidget::settingsEdited, this,
            [this](const QString& field) { emit settingsEdited(QStringLiteral("pdf/") + field); });
    connect(d.pdfGrid, &ImageStitchingPdfPageGrid::addImagesRequested, this,
            &ImageStitchingEditorWidget::addImagesRequested);
    connect(d.pdfGrid, &ImageStitchingPdfPageGrid::imageFilesDropped, this,
            &ImageStitchingEditorWidget::imageFilesDropped);
    connect(d.pdfGrid, &ImageStitchingPdfPageGrid::replaceImageRequested, this,
            &ImageStitchingEditorWidget::replaceImageRequested);
    connect(d.pdfGrid, &ImageStitchingPdfPageGrid::clearRequested, this,
            &ImageStitchingEditorWidget::clearRequested);
    connect(d.pdfTemplate, &ImageStitchingPdfTemplateWidget::addImagesRequested, this,
            &ImageStitchingEditorWidget::addImagesRequested);
    connect(d.pdfTemplate, &ImageStitchingPdfTemplateWidget::replaceImageRequested, this,
            &ImageStitchingEditorWidget::replaceImageRequested);
    connect(d.pdfTemplate, &ImageStitchingPdfTemplateWidget::clearRequested, this,
            &ImageStitchingEditorWidget::clearRequested);
    connect(d.layoutType, &AdSegmented::currentValueChanged, this, [this](const QVariant& value) {
        m_impl->settingsChanged(
            QStringLiteral("direction"), [&value](ImageStitchingSettings& settings) {
                settings.layoutType = imageStitchingLayoutTypeFromKey(value.toString());
            });
    });
    connect(d.layoutStyle, &AdSegmented::currentValueChanged, this, [this](const QVariant& value) {
        m_impl->settingsChanged(
            QStringLiteral("custom_style"), [&value](ImageStitchingSettings& settings) {
                settings.custom.style = value.toString() == QStringLiteral("masonry")
                                            ? ImageStitchingLayoutStyle::Masonry
                                            : ImageStitchingLayoutStyle::Grid;
            });
    });
    connect(d.layoutDirection, &AdSegmented::currentValueChanged, this,
            [this](const QVariant& value) {
                m_impl->settingsChanged(
                    QStringLiteral("custom_direction"), [&value](ImageStitchingSettings& settings) {
                        settings.custom.direction = value.toString() == QStringLiteral("horizontal")
                                                        ? ImageStitchingLayoutDirection::Horizontal
                                                        : ImageStitchingLayoutDirection::Vertical;
                    });
            });
    connect(d.layoutCount, &AdInputNumber::textEdited, this, [this] {
        m_impl->countEdit = m_impl->layoutCount->hasAcceptableInput() ? Impl::CountEdit::Acceptable
                                                                      : Impl::CountEdit::Incomplete;
    });
    connect(d.layoutCount, &AdInputNumber::valueChanged, this,
            [this] { m_impl->commitLayoutCount(); });
    connect(d.layoutCount, &AdInputNumber::editingFinished, this, [this] {
        // Retyping the provisional 1 is an explicit choice but emits no valueChanged.
        if (m_impl->countEdit == Impl::CountEdit::Acceptable)
            m_impl->commitLayoutCount();
        else if (m_impl->countEdit == Impl::CountEdit::Incomplete)
            m_impl->syncLayoutCount();
    });
    connect(d.sizing, &AdSegmented::currentValueChanged, this, [this](const QVariant& value) {
        m_impl->settingsChanged(QStringLiteral("sizing_mode"),
                                [&value](ImageStitchingSettings& settings) {
                                    settings.sizing = value.toString() == QStringLiteral("original")
                                                          ? ImageStitchingSizing::Original
                                                          : ImageStitchingSizing::Uniform;
                                });
    });
    connect(d.border.unit, &AdSegmented::currentValueChanged, this,
            [this](const QVariant& value) { m_impl->changeLengthUnit(m_impl->border, value); });
    connect(d.spacing.unit, &AdSegmented::currentValueChanged, this,
            [this](const QVariant& value) { m_impl->changeLengthUnit(m_impl->spacing, value); });
    connect(d.border.input, &AdInputNumber::valueChanged, this, [this](double value) {
        m_impl->commitLength(m_impl->border, value, QStringLiteral("border_px"),
                             &ImageStitchingSettings::border);
    });
    connect(d.spacing.input, &AdInputNumber::valueChanged, this, [this](double value) {
        m_impl->commitLength(m_impl->spacing, value, QStringLiteral("spacing_px"),
                             &ImageStitchingSettings::spacing);
    });
    connect(d.canvas, &ImageStitchingPreviewCanvas::colorSamplingChanged, this,
            [this] { m_impl->positionCanvasToolbar(); });
    connect(d.color, &AdColorPicker::popupOpening, this, [this] {
        auto& state = *m_impl;
        if (!state.color->previewContent()) {
            auto* sampler = ColorPickerSamplerButton::install(
                state.color, state.canvas, [canvas = state.canvas](AdColorPicker* picker) {
                    canvas->beginColorSampling(picker);
                });
            sampler->setObjectName(QStringLiteral("collageBackgroundColorSampler"));
        }
        state.updateSamplerButton();
    });
    connect(d.color, &AdColorPicker::valueChanged, this, [this](const AdColorValue& value) {
        if (value.isGradient())
            return;
        QColor color = value.isNone() ? QColor(Qt::transparent) : value.solidColor;
        if (color.isValid())
            m_impl->settingsChanged(
                QStringLiteral("background_color"),
                [&color](ImageStitchingSettings& settings) { settings.background = color; });
    });
    connect(document, &ImageStitchingDocument::changed, this, [this] { m_impl->refresh(); });
    connect(document, &ImageStitchingDocument::selectionChanged, this, [this] {
        if (m_impl->document->outputType() == ImageStitchingOutputType::PdfDocument)
            m_impl->refreshPdfDescription();
        const auto selected = m_impl->document->selectedId();
        if (auto* thumbnail = m_impl->thumbnailById.value(m_impl->selectedThumbnail))
            thumbnail->update();
        if (auto* thumbnail = m_impl->thumbnailById.value(selected))
            thumbnail->update();
        m_impl->selectedThumbnail = selected;
    });
    connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged, this,
            [this] { m_impl->theme(); });
    connect(&styles::ThemeManager::instance(), &styles::ThemeManager::themeChanged, this,
            [this, outer, body, previewColumn, colorLayout, presetLayout,
             stripRow](const styles::ThemeColorScheme& scheme) {
                const auto& metric = scheme.metricAlias;
                outer->setSpacing(metric.marginSM);
                body->setSpacing(metric.marginMD);
                previewColumn->setSpacing(metric.marginXS);
                colorLayout->setSpacing(metric.marginXS);
                presetLayout->setSpacing(metric.marginXXS);
                stripRow->setSpacing(metric.marginSM);
                m_impl->thumbnailLayout->setSpacing(metric.marginXS);
                m_impl->theme();
            });
    retranslateUi();
    d.refresh(true);
    d.theme();
}
ImageStitchingEditorWidget::~ImageStitchingEditorWidget() {
    // QWidget hides the canvas after m_impl is gone. Cancelling an active sample
    // then still emits colorSamplingChanged, before QObject disconnects our slots.
    disconnect(m_impl->canvas, nullptr, this, nullptr);
}
void ImageStitchingEditorWidget::setLoading(bool loading) {
    m_impl->loading = loading;
    m_impl->enabled();
}
void ImageStitchingEditorWidget::setExportBusy(bool busy) {
    m_impl->exporting = busy;
    m_impl->enabled();
}
ImageStitchingPreviewCanvas* ImageStitchingEditorWidget::canvas() const {
    return m_impl->canvas;
}
ImageStitchingPdfPageGrid* ImageStitchingEditorWidget::pdfGrid() const {
    return m_impl->pdfGrid;
}
ImageStitchingPdfTemplateWidget* ImageStitchingEditorWidget::pdfTemplateWidget() const {
    return m_impl->pdfTemplate;
}
QWidget* ImageStitchingEditorWidget::outputDescriptionWidget() const {
    return m_impl->outputDescription;
}
void ImageStitchingEditorWidget::retranslateUi() {
    auto& d = *m_impl;
    d.syncing = true;
    d.outputTypeField->setLabel(text("Image type"));
    d.outputType->setAccessibleName(text("Image type"));
    d.outputType->setOptionLabel(0, text("Static image"));
    d.outputType->setOptionLabel(1, text("PDF document"));
    d.pdfSettings->retranslateUi();
    d.pdfGrid->retranslateUi();
    d.pdfTemplate->retranslateUi();
    d.layoutType->setOptionLabel(0, text("Vertical"));
    d.layoutType->setOptionLabel(1, text("Horizontal"));
    d.layoutType->setOptionLabel(2, text("Free"));
    d.layoutType->setOptionLabel(3, text("Custom"));
    d.typeField->setLabel(text("Layout type"));
    d.layoutType->setAccessibleName(text("Layout type"));
    d.styleField->setLabel(text("Layout style"));
    d.layoutStyle->setAccessibleName(text("Layout style"));
    d.layoutStyle->setOptionLabel(0, text("Grid"));
    d.layoutStyle->setOptionLabel(1, text("Masonry"));
    d.directionField->setLabel(text("Layout direction"));
    d.layoutDirection->setAccessibleName(text("Layout direction"));
    d.layoutDirection->setOptionLabel(0, text("Vertical"));
    d.layoutDirection->setOptionLabel(1, text("Horizontal"));
    d.sizingField->setLabel(text("Image sizing"));
    d.sizing->setOptionLabel(0, text("Uniform size"));
    d.sizing->setOptionLabel(1, text("Original size"));
    d.sizing->setAccessibleName(text("Image sizing"));
    d.backgroundField->setLabel(text("Background color"));
    d.border.label->setText(text("Outer border"));
    d.spacing.label->setText(text("Image spacing"));
    d.border.unit->setAccessibleName(text("Outer border unit"));
    d.spacing.unit->setAccessibleName(text("Image spacing unit"));
    for (auto* unit : {d.border.unit, d.spacing.unit}) {
        unit->setOptionLabel(0, text("Pixels"));
        unit->setOptionLabel(1, text("Percentage"));
    }
    d.color->setAccessibleName(text("Background color"));
    d.updateSamplerButton();
    d.color->setToolTip(text("Choose a background color, including transparency"));
    constexpr std::array<const char*, 8> names{"White", "Black", "Gray",   "Red",
                                               "Green", "Blue",  "Yellow", "Purple"};
    for (std::size_t i = 0; i < d.presets.size(); ++i) {
        d.presets[i]->setToolTip(text(names[i]));
        d.presets[i]->setAccessibleName(text(names[i]));
    }
    d.add->setToolTip(text("Add images"));
    d.add->setAccessibleName(d.add->toolTip());
    d.fit->setToolTip(text("Fit to canvas"));
    d.fit->setAccessibleName(d.fit->toolTip());
    d.reverse->setToolTip(text("Reverse image order"));
    d.reverse->setAccessibleName(d.reverse->toolTip());
    d.emptyPrompt->setText(text("Add images to start image stitching"));
    d.emptyState->description->setText(text("Drag image files here, or choose add images"));
    d.dropHint->title->setText(text("Drop images to stitch"));
    d.dropHint->description->setText(text("Add multiple image files at once"));
    d.dropHint->setAccessibleName(d.dropHint->title->text());
    d.dropHint->setAccessibleDescription(d.dropHint->description->text());
    d.emptyAdd->setText(text("Add images"));
    d.emptyAdd->setAccessibleName(d.emptyAdd->text());
    d.clear->setToolTip(text("Clear all"));
    d.clear->setAccessibleName(d.clear->toolTip());
    d.canvas->retranslateUi();
    d.syncing = false;
    d.refresh(true);
}
void ImageStitchingEditorWidget::changeEvent(QEvent* event) {
    if (event->type() == QEvent::LanguageChange)
        retranslateUi();
    QWidget::changeEvent(event);
}

bool ImageStitchingEditorWidget::eventFilter(QObject* watched, QEvent* event) {
    if ((watched == m_impl->canvas || watched == m_impl->emptyState) &&
        (event->type() == QEvent::Resize || event->type() == QEvent::Move ||
         event->type() == QEvent::Show))
        m_impl->positionCanvasToolbar();
    return QWidget::eventFilter(watched, event);
}

void ImageStitchingEditorWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    layout()->activate();
    m_impl->positionDropHint();
}

void ImageStitchingEditorWidget::hideEvent(QHideEvent* event) {
    m_impl->dropHint->hide();
    m_impl->originalPreview->close();
    QWidget::hideEvent(event);
}

void ImageStitchingEditorWidget::dragEnterEvent(QDragEnterEvent* event) {
    if (!m_impl->acceptsImageDrop(event->mimeData(), event->possibleActions())) {
        m_impl->dropHint->hide();
        event->ignore();
        return;
    }
    m_impl->positionDropHint();
    m_impl->dropHint->show();
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void ImageStitchingEditorWidget::dragMoveEvent(QDragMoveEvent* event) {
    if (!m_impl->acceptsImageDrop(event->mimeData(), event->possibleActions())) {
        m_impl->dropHint->hide();
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void ImageStitchingEditorWidget::dragLeaveEvent(QDragLeaveEvent* event) {
    m_impl->dropHint->hide();
    event->accept();
}

void ImageStitchingEditorWidget::dropEvent(QDropEvent* event) {
    m_impl->dropHint->hide();
    if (!m_impl->acceptsImageDrop(event->mimeData(), event->possibleActions())) {
        event->ignore();
        return;
    }
    const auto paths = droppedImageFiles(event->mimeData());
    event->setDropAction(Qt::CopyAction);
    event->accept();
    emit imageFilesDropped(paths);
}
} // namespace snow_shot::presentation::components
