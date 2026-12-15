#include "previewrenderer.h"
#include "snow_shot/presentation/screenshotimagerendering.h"

#include <QPainter>
#include <algorithm>

namespace snow_shot::presentation {
namespace {
void paintFormula(QPainter& painter, const PreviewRenderPlan& plan, const QImage& image,
                  const PreviewRenderPlan::Formula& layer) {
    const auto& formula = layer.content;
    const QSize pixelSize = plan.pixelSize;
    const QRectF pixelImageRect = plan.destinationPixels;
    QRectF formulaRect = pixelImageRect;
    QRectF statusRect;
    if (!formula.status.isEmpty()) {
        const qreal textScale = layer.statusDpr;
        const QFont& statusFont = *layer.statusFont;
        painter.setFont(statusFont);
        painter.setPen(formula.statusColor);
        const qreal inset =
            std::min({8 * textScale, pixelSize.width() / 8.0, pixelSize.height() / 8.0});
        const QRectF contentRect =
            QRectF(QRect(QPoint(), pixelSize)).adjusted(inset, inset, -inset, -inset);
        if (image.isNull()) {
            statusRect = contentRect;
        } else {
            QRectF formulaArea = contentRect;
            const qreal footerHeight = 36 * textScale;
            // Small selections retain the complete formula and accessible error text.
            // Show a footer only when it leaves room for a formula line and a gap.
            if (contentRect.width() >= 4 * statusFont.pixelSize() &&
                contentRect.height() >= footerHeight + statusFont.pixelSize() + inset) {
                statusRect = contentRect;
                statusRect.setTop(statusRect.bottom() - footerHeight);
                formulaArea.setBottom(statusRect.top() - inset);
            }
            QSizeF formulaSize = pixelImageRect.size();
            if (formulaSize.width() > formulaArea.width() ||
                formulaSize.height() > formulaArea.height())
                formulaSize.scale(formulaArea.size(), Qt::KeepAspectRatio);
            formulaRect = QRectF(formulaArea.center() -
                                     QPointF(formulaSize.width() / 2, formulaSize.height() / 2),
                                 formulaSize);
        }
    }
    if (!image.isNull()) {
        painter.setRenderHint(QPainter::SmoothPixmapTransform,
                              formulaRect.size() != QSizeF(image.size()));
        painter.setOpacity(formula.dimmed ? 0.35 : 1.0);
        painter.drawImage(formulaRect, image);
        painter.setOpacity(1.0);
    }
    if (!statusRect.isEmpty())
        painter.drawText(statusRect, Qt::AlignCenter | Qt::TextWordWrap, formula.status);
}

bool paintImage(QPainter& painter, const PreviewRenderPlan& plan, const QImage& image,
                const PreviewRenderPlan::Image& layer) {
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, layer.linear);
    return paintExposedScreenshotImage(painter, plan.destinationPixels, image, layer.sourcePixels,
                                       QRegion(QRect(QPoint(), plan.pixelSize)));
}
} // namespace

bool PreviewFrame::prepare(const PreviewRenderPlan& plan, const QImage& source, qreal dpr) {
    if (!m_image.isNull() && m_plan == plan) {
        if (!qFuzzyCompare(m_image.devicePixelRatio(), dpr))
            setOutputScale(dpr);
        return true;
    }
    if (!allocate(plan.pixelSize))
        return false;

    if (const auto* formula = std::get_if<PreviewRenderPlan::Formula>(&plan.layer)) {
        m_image.fill(formula->content.background);
        QPainter painter(&m_image);
        paintFormula(painter, plan, source, *formula);
    } else {
        // Source replaces even translucent pixels. Only padding and letterboxing
        // need a clear, so the common 1:1 path writes each pixel once.
        if (!plan.destinationPixels.contains(QRectF(m_image.rect())))
            m_image.fill(Qt::transparent);
        QPainter painter(&m_image);
        if (!paintImage(painter, plan, source, std::get<PreviewRenderPlan::Image>(plan.layer)))
            return false;
    }
    m_image.setDevicePixelRatio(dpr);
    m_plan = plan;
    return true;
}
} // namespace snow_shot::presentation
