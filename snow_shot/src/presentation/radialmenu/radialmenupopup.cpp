// SPDX-License-Identifier: GPL-3.0-or-later
#include "radialmenupopup.h"

#include "snow_shot/platform/windowpresentation.h"
#include "snow_shot/presentation/styles/thememanager.h"
#ifdef Q_OS_MACOS
#include "snow_shot/platform/screenshotnative.h"
#endif
#include <QApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QScreen>
#include <QWindow>
#include <algorithm>
#include <chrono>
#include <utility>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#include <dwmapi.h>
#endif

namespace snow_shot::presentation {

RadialMenuPopup::RadialMenuPopup()
    : QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                           Qt::WindowDoesNotAcceptFocus | Qt::NoDropShadowWindowHint),
      m_theme(styles::ThemeManager::instance().themeColorScheme()) {
    setObjectName(QStringLiteral("radialMenuPopup"));
    // Repeated gestures share the rendered rings. The selected action also uses
    // the popup's native ID immediately after dismiss() returns.
    m_releaseTimer.setObjectName(QStringLiteral("radialMenuReleaseTimer"));
    m_releaseTimer.setSingleShot(true);
    m_releaseTimer.setInterval(std::chrono::seconds(2));
    connect(&m_releaseTimer, &QTimer::timeout, this, [this] {
        if (!isHidden())
            return;
        m_renderer.invalidate();
        if (!platform::tryReleaseHiddenWindowBuffers(*this,
                                                     platform::WindowFrameSource::QtBackingStore))
            destroy(true, true);
    });
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_QuitOnClose, false);
#ifdef Q_OS_MACOS
    setAttribute(Qt::WA_MacAlwaysShowToolWindow);
#endif
    setFocusPolicy(Qt::NoFocus);
    setMouseTracking(true);
    setAccessibleName(tr("Wheel menu"));
    setCursor(Qt::ArrowCursor);
    connect(&styles::ThemeManager::instance(), &styles::ThemeManager::themeChanged, this,
            [this](const auto& theme) {
                m_theme = theme;
                invalidate();
                if (isVisible())
                    place();
            });
}

void RadialMenuPopup::openAt(QPointF pointer, QScreen& screen,
                             const storage::RadialMenuLayout& tools, int delaySeconds,
                             bool nativeDrag, const QString& buttonSize) {
    m_releaseTimer.stop();
    m_anchor = pointer;
    m_buttonSize = buttonSize;
    m_moved = false;
    m_nativeDrag = nativeDrag;
    m_pressed = m_hovered = radial::outside;
    setAccessibleDescription(tr("Cancel"));
    setTools(tools);
    setDelaySeconds(delaySeconds);
    if (m_screen != &screen) {
        if (m_screen)
            disconnect(m_screen, nullptr, this, nullptr);
        m_screen = &screen;
        connect(&screen, &QScreen::availableGeometryChanged, this, [this] {
            if (isVisible())
                place();
        });
        invalidate();
    }
    if (!windowHandle())
        static_cast<void>(winId());
    if (windowHandle()->screen() != &screen)
        windowHandle()->setScreen(&screen);
    place();
#ifdef Q_OS_MACOS
    platform::configureRadialMenuWindow(this);
#endif
    show();
    raise();
    update();
}

void RadialMenuPopup::dismiss() {
    hide();
#ifdef Q_OS_MACOS
    platform::flushScreenshotPresentationTransactions(*this);
#elif defined(Q_OS_WIN)
    // Desktop capture can otherwise sample the last composed frame after hide().
    if (QGuiApplication::platformName() == QStringLiteral("windows"))
        static_cast<void>(DwmFlush());
#endif
    m_releaseTimer.start();
}

void RadialMenuPopup::place() {
    if (!m_screen)
        return;
    const auto preferred = radial::Layout::preferred(m_buttonSize, m_theme.metricAlias.fontSize);
    const auto bounds =
        radial::Layout::placement(m_anchor, m_screen->availableGeometry(), preferred.diameter());
    if (bounds.isEmpty())
        return;
    const qreal outerRadius = std::min(preferred.radius, std::max(0.0, bounds.width() * 0.5 - 1));
    if (size() != bounds.size() || m_layout.radius != outerRadius) {
        m_layout.radius = outerRadius;
        invalidate();
        setGeometry(bounds);
    } else {
        move(bounds.topLeft());
    }
    if (const auto radius = m_layout.visibleRadius(); m_maskRadius != radius) {
        m_maskRadius = radius;
        // Leave a few logical pixels around the painted rim for antialiasing.
        const auto inputDisk =
            QRegion(m_layout.circle(radius + 3).toAlignedRect(), QRegion::Ellipse);
        setMask(inputDisk.intersected(rect()));
    }
}

void RadialMenuPopup::invalidate() {
    m_renderer.invalidate();
    update();
}

void RadialMenuPopup::setTools(const storage::RadialMenuLayout& tools) {
    if (m_tools == tools)
        return;
    m_tools = tools;
    m_hovered = m_pressed = radial::outside;
    m_layout.outerRingVisible = std::any_of(tools.cbegin() + radial::sectorsPerRing, tools.cend(),
                                            [](const QString& id) { return !id.isEmpty(); });
    invalidate();
    if (isVisible())
        place();
}

void RadialMenuPopup::setDelaySeconds(int seconds) {
    if (m_delay != seconds) {
        m_delay = seconds;
        invalidate();
    }
}

bool RadialMenuPopup::hasTool(int slot) const {
    return radial::isSector(slot) && !m_tools[static_cast<std::size_t>(slot)].isEmpty();
}

QString RadialMenuPopup::toolAt(int slot) const {
    return hasTool(slot) ? m_tools[static_cast<std::size_t>(slot)] : QString();
}

void RadialMenuPopup::paintEvent(QPaintEvent* event) {
    if (m_renderer.prepare(m_layout, m_tools, m_theme, font(), devicePixelRatioF(), m_delay))
        setAccessibleDescription(m_renderer.caption(m_hovered));
    QPainter painter(this);
    // Replace the previous frame's alpha as the pointer switches rings.
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.fillRect(event->rect(), Qt::transparent);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    m_renderer.paint(painter, {.hovered = m_hovered, .pressed = m_pressed == m_hovered});
}

void RadialMenuPopup::updateItem(int slot) {
    if (slot == radial::cancel || hasTool(slot))
        update(m_renderer.highlightBounds(slot));
}

void RadialMenuPopup::setHovered(int slot) {
    if (slot == m_hovered)
        return;
    const int previous = std::exchange(m_hovered, slot);
    if (radial::Layout::ringOf(previous) != radial::Layout::ringOf(slot)) {
        update();
    } else {
        updateItem(previous);
        updateItem(slot);
        updateItem(radial::cancel);
    }
    setAccessibleDescription(m_renderer.caption(slot));
}

void RadialMenuPopup::trackPointer(QPointF global) {
    if (!m_moved && global.toPoint() == m_anchor.toPoint())
        return;
    m_moved = true;
    setHovered(m_layout.hit(mapFromGlobal(global)));
}

void RadialMenuPopup::mouseMoveEvent(QMouseEvent* event) {
    if (!m_nativeDrag)
        trackPointer(event->globalPosition());
}

void RadialMenuPopup::leaveEvent(QEvent*) {
    if (!m_nativeDrag)
        setHovered(radial::outside);
}

void RadialMenuPopup::mousePressEvent(QMouseEvent* event) {
    if (m_nativeDrag || event->button() != Qt::LeftButton)
        return;
    m_pressed = m_layout.hit(event->position());
    setHovered(m_pressed);
    updateItem(m_pressed);
    event->accept();
}

void RadialMenuPopup::mouseReleaseEvent(QMouseEvent* event) {
    if (m_nativeDrag || event->button() != Qt::LeftButton)
        return;
    const int pressed = std::exchange(m_pressed, radial::outside);
    updateItem(pressed);
    event->accept();
    if ((pressed == radial::cancel || hasTool(pressed)) &&
        pressed == m_layout.hit(event->position()))
        emit clicked(pressed, event->globalPosition());
}

void RadialMenuPopup::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        setAccessibleName(tr("Wheel menu"));
        invalidate();
    } else if (event->type() == QEvent::FontChange ||
               event->type() == QEvent::DevicePixelRatioChange) {
        invalidate();
    }
}

bool RadialMenuPopup::nativeEvent(const QByteArray& type, void* message, qintptr* result) {
#ifdef Q_OS_WIN
    if (static_cast<MSG*>(message)->message == WM_MOUSEACTIVATE) {
        *result = MA_NOACTIVATE;
        return true;
    }
#endif
    return QWidget::nativeEvent(type, message, result);
}
} // namespace snow_shot::presentation
