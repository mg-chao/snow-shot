#include "snow_shot/presentation/pinnedsurface.h"
#include "pinnedwindowplatform.h"
#include "screenshotpinnednativegeometrycontroller.h"

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include <QGuiApplication>
#include <QScopedValueRollback>
#include <algorithm>
#include <cmath>

namespace snow_shot::presentation {

PinnedSurface::PinnedSurface(QWidget* window, Role role)
    : m_platform(createPinnedWindowPlatform(window, role == Role::Image
                                                        ? PinnedWindowPlatform::Role::Image
                                                        : PinnedWindowPlatform::Role::Companion)),
      m_geometry(std::make_unique<ScreenshotPinnedNativeGeometryController>()) {
    if (role == Role::Companion) {
        // A pin's application filter also discovers transient children. Reuse this
        // platform rather than installing another auxiliary handler on the same surface.
        m_platform->setObjectName(QStringLiteral("snowPinnedWindowPlatform"));
        m_platform->setParent(window);
    }
}

PinnedSurface::~PinnedSurface() = default;

bool PinnedSurface::usesPhysicalDesktop() {
#ifdef Q_OS_WIN
    return QGuiApplication::platformName() == QStringLiteral("windows");
#else
    return false;
#endif
}

#ifdef Q_OS_WIN
bool PinnedSurface::constrainWindowPosition(void* nativePosition) const {
    auto* position = static_cast<WINDOWPOS*>(nativePosition);
    if (!position || !m_geometry)
        return false;
    QRect proposal = m_geometry->targetGeometry();
    if (!proposal.isValid())
        proposal = m_platform->windowGeometry();
    if (!proposal.isValid())
        return false;
    const bool move = !(position->flags & SWP_NOMOVE);
    const bool resize = !(position->flags & SWP_NOSIZE);
    if (move)
        proposal.moveTopLeft(QPoint(position->x, position->y));
    if (resize)
        proposal.setSize(QSize(std::max(1, position->cx), std::max(1, position->cy)));
    const auto constrained = m_geometry->constrainWindowPos(proposal, move, resize);
    if (move) {
        position->x = constrained.x();
        position->y = constrained.y();
    }
    if (resize) {
        position->cx = constrained.width();
        position->cy = constrained.height();
    }
    return m_geometry->targetGeometry().isValid();
}
#endif

QRect PinnedSurface::committedGeometry() const {
    return m_geometry ? m_geometry->committedGeometry() : QRect{};
}

QRect PinnedSurface::observedGeometry() const {
    return m_platform ? m_platform->windowGeometry() : QRect{};
}

bool PinnedSurface::applyStablePlacement(const storage::PinnedWindowPlacement& placement,
                                         QScreen* screen) {
    const auto guard = scopedApply();
    return m_platform->applyStablePlacement(placement, screen);
}

bool PinnedSurface::applyPlacement(const storage::PinnedWindowPlacement& placement,
                                   QScreen* screen) {
    const auto guard = scopedApply();
    return m_platform->applyPlacement(placement, screen);
}

QRect PinnedSurface::applyAndObserve(const QRect& target, QScreen* screen) {
    if (!target.isValid() || m_applying)
        return {};
    const auto guard = scopedApply();
    if (!m_platform->applyGeometry(target, screen))
        return {};
    return m_platform->windowGeometry();
}

bool PinnedSurface::applyAndVerify(const QRect& target, QScreen* screen) {
    const QRect actual = applyAndObserve(target, screen);
    return actual.isValid() && (m_platform->usesControlledInteraction() || actual == target);
}

bool PinnedSurface::applyTarget(QScreen* screen) {
    const QRect actual = applyAndObserve(m_geometry->targetGeometry(), screen);
    return m_geometry->acceptAppliedGeometry(actual, m_platform->usesControlledInteraction());
}

bool PinnedSurface::place(const QRect& target, QScreen* screen) {
    using Controller = ScreenshotPinnedNativeGeometryController;
    if (m_geometry->phase() == Controller::Phase::Uninitialized && !m_geometry->initialize(target))
        return false;
    if (m_geometry->committedGeometry() == target && m_platform->windowGeometry() == target)
        return true;
    if (!m_geometry->beginProgrammatic(target, Controller::Origin::Scale))
        return false;
    if (applyTarget(screen)) {
        static_cast<void>(m_geometry->commitTarget());
        return true;
    }
    m_geometry->prepareRollback();
    static_cast<void>(m_geometry->finishRollback());
    return false;
}

int PinnedSurface::wheelScalePercent(double percent, int steps, int step) {
    // A fitted image can start between wheel levels. Advance to the next level
    // in the direction of travel, using the percentage displayed to the user.
    if (step <= 0 || steps == 0)
        return qRound(percent);
    const double level = static_cast<double>(qRound(percent)) / step;
    const double from = steps > 0 ? std::floor(level) : std::ceil(level);
    return qRound(qBound(10.0, (from + steps) * step, 500.0));
}
} // namespace snow_shot::presentation
