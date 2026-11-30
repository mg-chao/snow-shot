#include "snow_shot/presentation/screenshotintelligentselectionmodel.h"

#include <algorithm>

using snow_shot::SmartSelectionMode;

namespace {
QVector<QRectF> boundedPath(const QVector<QRectF>& canvasHitRects, const QRectF& selectableBounds,
                            qreal minimumSelectionSize) {
    QVector<QRectF> boundedHitRects;
    boundedHitRects.reserve(canvasHitRects.size());
    for (const QRectF& hitRect : canvasHitRects) {
        const QRectF bounded = hitRect.intersected(selectableBounds);
        if (bounded.width() < minimumSelectionSize || bounded.height() < minimumSelectionSize) {
            continue;
        }
        if (!boundedHitRects.isEmpty() && bounded == boundedHitRects.constLast()) {
            continue;
        }
        boundedHitRects.push_back(bounded);
    }

    return boundedHitRects;
}
} // namespace

void ScreenshotIntelligentSelectionModel::beginCaptureSession(SmartSelectionMode mode) {
    clearTransientState();
    m_mode = mode;
    m_smartSelectionSuppressed = false;
}

void ScreenshotIntelligentSelectionModel::reset() {
    beginCaptureSession(SmartSelectionMode::Disabled);
}

void ScreenshotIntelligentSelectionModel::clearTransientState() {
    clearHitPath();
    clearPress();
}

void ScreenshotIntelligentSelectionModel::clearHitPath() {
    m_explicitSelection = false;
    m_hitRects.clear();
    m_index = -1;
}

void ScreenshotIntelligentSelectionModel::clearPress() {
    m_pressActive = false;
    m_pressPosition = QPointF();
    m_pressSelection = QRectF();
}

void ScreenshotIntelligentSelectionModel::setSmartSelectionSuppressed(bool suppressed) {
    m_smartSelectionSuppressed = suppressed;
    if (suppressed)
        clearTransientState();
}

bool ScreenshotIntelligentSelectionModel::updateSmartSelectionMode(SmartSelectionMode mode) {
    if (m_mode == mode)
        return false;
    m_mode = mode;
    if (!smartSelectionEnabled()) {
        clearTransientState();
        return true;
    }
    resetTargetPreference();
    clearPress();
    static_cast<void>(setIndex(selectionTarget() == ScreenshotIntelligentSelectionTarget::Window
                                   ? static_cast<int>(m_hitRects.size() - 1)
                                   : 0));
    return true;
}

bool ScreenshotIntelligentSelectionModel::applyCanvasHitPath(const QVector<QRectF>& canvasHitRects,
                                                             const QRectF& selectableBounds,
                                                             qreal minimumSelectionSize) {
    if (!smartSelectionEnabled() || canvasHitRects.isEmpty()) {
        clearHitPath();
        return false;
    }

    const QVector<QRectF> boundedHitRects =
        boundedPath(canvasHitRects, selectableBounds, minimumSelectionSize);

    if (boundedHitRects.isEmpty()) {
        clearHitPath();
        return false;
    }

    if (boundedHitRects == m_hitRects) {
        return setIndex(m_index);
    }

    m_hitRects = boundedHitRects;
    return setIndex(selectionTarget() == ScreenshotIntelligentSelectionTarget::Window
                        ? static_cast<int>(m_hitRects.size() - 1)
                        : 0);
}

bool ScreenshotIntelligentSelectionModel::setIndex(int index) {
    if (m_hitRects.isEmpty()) {
        clearHitPath();
        return false;
    }

    // Selector hit paths run from the deepest element to the outermost window.
    const int maximumIndex = static_cast<int>(m_hitRects.size() - 1);
    m_index = selectionTarget() == ScreenshotIntelligentSelectionTarget::Window
                  ? maximumIndex
                  : std::clamp(index, 0, maximumIndex);
    return true;
}

bool ScreenshotIntelligentSelectionModel::toggleSelectionTarget() {
    if (!smartSelectionEnabled())
        return false;
    return updateSmartSelectionMode(m_mode == SmartSelectionMode::Window
                                        ? SmartSelectionMode::WindowSubElement
                                        : SmartSelectionMode::Window);
}

bool ScreenshotIntelligentSelectionModel::smartSelectionEnabled() const {
    return smartSelectionMode() != SmartSelectionMode::Disabled;
}

SmartSelectionMode ScreenshotIntelligentSelectionModel::smartSelectionMode() const {
    return m_smartSelectionSuppressed ? SmartSelectionMode::Disabled : m_mode;
}

ScreenshotIntelligentSelectionTarget ScreenshotIntelligentSelectionModel::selectionTarget() const {
    return m_mode == SmartSelectionMode::WindowSubElement
               ? ScreenshotIntelligentSelectionTarget::WindowSubElement
               : ScreenshotIntelligentSelectionTarget::Window;
}

int ScreenshotIntelligentSelectionModel::index() const {
    return m_index;
}

bool ScreenshotIntelligentSelectionModel::hasCurrentSelection() const {
    return m_index >= 0 && m_index < m_hitRects.size();
}

QRectF ScreenshotIntelligentSelectionModel::currentSelection() const {
    return hasCurrentSelection() ? m_hitRects.at(m_index) : QRectF();
}

void ScreenshotIntelligentSelectionModel::beginPress(const QPointF& position,
                                                     const QRectF& selection) {
    m_pressActive = true;
    m_pressPosition = position;
    m_pressSelection = selection;
}

bool ScreenshotIntelligentSelectionModel::pressActive() const {
    return m_pressActive;
}

QPointF ScreenshotIntelligentSelectionModel::pressPosition() const {
    return m_pressPosition;
}

bool ScreenshotIntelligentSelectionModel::shouldStartManualDrag(const QPointF& position,
                                                                double dragStartDistance) const {
    if (!m_pressActive) {
        return false;
    }

    const QPointF delta = position - m_pressPosition;
    if (dragStartDistance <= 0.0) {
        return true;
    }

    const double distanceSquared = delta.x() * delta.x() + delta.y() * delta.y();
    return distanceSquared >= dragStartDistance * dragStartDistance;
}

QRectF ScreenshotIntelligentSelectionModel::takePressSelection() {
    const QRectF selection = m_pressSelection;
    clearPress();
    return selection;
}

void ScreenshotIntelligentSelectionModel::resetTargetPreference() {
    m_explicitSelection = false;
}

bool ScreenshotIntelligentSelectionModel::selectIndex(int index) {
    m_explicitSelection = true;
    return setIndex(index);
}

bool ScreenshotIntelligentSelectionModel::applyCanvasRefinementPath(
    const QVector<QRectF>& canvasHitRects, const QRectF& selectableBounds,
    qreal minimumSelectionSize) {
    if (m_pressActive ||
        selectionTarget() != ScreenshotIntelligentSelectionTarget::WindowSubElement ||
        m_hitRects.isEmpty())
        return false;
    const QVector<QRectF> refined =
        boundedPath(canvasHitRects, selectableBounds, minimumSelectionSize);
    if (refined.size() <= m_hitRects.size())
        return false;
#ifdef Q_OS_MACOS
    // Newly exposed accessibility containers can occur between known frames.
    // Keep every existing frame in order, including the explicitly selected one.
    qsizetype matched = 0;
    for (const QRectF& rect : refined) {
        if (matched < m_hitRects.size() && rect == m_hitRects.at(matched))
            ++matched;
    }
    if (matched != m_hitRects.size() || refined.constLast() != m_hitRects.constLast())
        return false;
#else
    const qsizetype added = refined.size() - m_hitRects.size();
    for (qsizetype i = 0; i < m_hitRects.size(); ++i) {
        if (refined.at(added + i) != m_hitRects.at(i))
            return false;
    }
#endif
    const QRectF selected = currentSelection();
    m_hitRects = refined;
    return setIndex(m_explicitSelection ? static_cast<int>(m_hitRects.indexOf(selected)) : 0);
}
