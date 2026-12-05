#include "snow_shot/presentation/permissionguidecontroller.h"
#include "snow_shot/presentation/components/permissionguidewidget.h"
#include <QApplication>
#include <algorithm>
#include <chrono>
#include <QtMath>

namespace snow_shot::presentation {
namespace {
bool isSettingsWindow(const PermissionGuideWindow& window) {
    return window.layer == 0 && window.alpha > 0.01 && window.bounds.width() >= 300 &&
           window.bounds.height() >= 200;
}
} // namespace
qint64 PermissionGuidePlatform::monotonicMilliseconds() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::optional<PermissionGuideWindow>
selectPermissionGuideWindow(const QVector<PermissionGuideWindow>& windows, quint32 previous) {
    std::optional<PermissionGuideWindow> first;
    for (const auto& window : windows) {
        if (!window.onScreen || !isSettingsWindow(window))
            continue;
        if (window.id == previous)
            return window;
        if (!first)
            first = window;
    }
    return first;
}
QRect permissionGuidePlacement(const std::optional<QRectF>& window, const QVector<QRect>& screens,
                               int height) {
    if (screens.isEmpty())
        return {};
    QRect screen = screens.first();
    if (window) {
        qreal largest = -1;
        for (const auto& candidate : screens) {
            const QRectF overlap = window->intersected(QRectF(candidate));
            const qreal area = overlap.width() * overlap.height();
            if (area > largest) {
                largest = area;
                screen = candidate;
            }
        }
    }
    const int width = std::max(1, std::min({500, screen.width() - 24,
                                            window ? qFloor(window->width() * 0.68) - 24 : 500}));
    height = std::clamp(height, 1, std::max(1, screen.height() - 24));
    const int right = window ? qFloor(window->x() + window->width()) : screen.x() + screen.width();
    const int bottom =
        window ? qFloor(window->y() + window->height()) : screen.y() + screen.height();
    return {std::clamp(right - width - 12, screen.x() + 12,
                       std::max(screen.x() + 12, screen.x() + screen.width() - width - 12)),
            std::clamp(bottom - height - 16, screen.y() + 12,
                       std::max(screen.y() + 12, screen.y() + screen.height() - height - 12)),
            width, height};
}
PermissionGuideController::PermissionGuideController(AppPermissionService& service, QObject* parent)
    : PermissionGuideController(service, createPermissionGuidePlatform(), parent) {}
PermissionGuideController::PermissionGuideController(
    AppPermissionService& service, std::unique_ptr<PermissionGuidePlatform> platform,
    QObject* parent)
    : QObject(parent), m_service(service), m_platform(std::move(platform)) {
    m_timer.setInterval(100);
    m_timer.setTimerType(Qt::CoarseTimer);
    connect(&m_timer, &QTimer::timeout, this, &PermissionGuideController::updatePlacement);
    connect(&service, &AppPermissionService::settingsOpened, this,
            &PermissionGuideController::showFor);
    connect(&service, &AppPermissionService::changed, this, [this] {
        if (!m_permission)
            return;
        if (m_service.snapshot().granted(*m_permission))
            dismiss();
        else
            updateContent();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, &PermissionGuideController::dismiss);
}
PermissionGuideController::~PermissionGuideController() {
    m_service.observe(this, false);
    if (m_widget) {
        disconnect(m_widget, nullptr, this, nullptr);
        // QDrag runs a nested event loop. Keep its source alive until it unwinds.
        if (m_widget->interacting()) {
            m_widget->hide();
            connect(m_widget, &PermissionGuideWidget::interactionFinished, m_widget,
                    &QObject::deleteLater);
        } else {
            delete m_widget;
        }
    }
}
void PermissionGuideController::showFor(AppPermission permission) {
    if (m_service.snapshot().granted(permission))
        return;
    if (!m_widget) {
        m_widget = new PermissionGuideWidget(m_platform->application());
        connect(m_widget, &PermissionGuideWidget::dismissed, this,
                &PermissionGuideController::dismiss);
        connect(m_widget, &PermissionGuideWidget::requestAccess, this, [this] {
            if (m_permission)
                m_service.request(*m_permission);
        });
        connect(m_widget, &PermissionGuideWidget::interactionFinished, this, [this] {
            if (m_dismissAfterInteraction)
                dismiss();
            else
                updatePlacement();
        });
        connect(m_widget, &PermissionGuideWidget::contentSizeChanged, this, [this] {
            QMetaObject::invokeMethod(this, &PermissionGuideController::updatePlacement,
                                      Qt::QueuedConnection);
        });
    }
    if (m_widget->interacting())
        return;
    setVisible(false);
    m_permission = permission;
    m_windowId = 0;
    m_dismissAfterInteraction = false;
    m_discoveryStarted = m_platform->monotonicMilliseconds();
    updateContent();
    updatePlacement();
}
void PermissionGuideController::dismiss() {
    if (m_widget && m_widget->interacting()) {
        m_dismissAfterInteraction = true;
        return;
    }
    m_permission.reset();
    m_dismissAfterInteraction = false;
    m_timer.stop();
    setVisible(false);
}
void PermissionGuideController::setVisible(bool visible) {
    if (!m_widget)
        return;
    if (visible && !m_widget->isVisible()) {
        m_widget->winId();
        m_platform->prepareWindow(m_widget);
        m_widget->show();
    } else if (!visible) {
        m_widget->hide();
    }
    m_service.observe(this, visible);
}
void PermissionGuideController::updateContent() {
    if (m_widget && m_permission)
        m_widget->setPermission(*m_permission, m_service.snapshot().status(*m_permission),
                                m_service.requestPending(), m_windowId == 0);
}
void PermissionGuideController::updatePlacement() {
    if (!m_permission || !m_widget || m_widget->interacting())
        return;
    const auto environment = m_platform->environment(m_windowId);
    const auto window = selectPermissionGuideWindow(environment.windows, m_windowId);
    if (m_windowId && !window &&
        std::none_of(environment.windows.begin(), environment.windows.end(),
                     [this](const auto& candidate) { return candidate.id == m_windowId; })) {
        dismiss();
        return;
    }
    if (window)
        m_windowId = window->id;
    const bool discovering =
        !m_windowId && m_platform->monotonicMilliseconds() - m_discoveryStarted < 5000;
    if (!environment.settingsRunning && !discovering) {
        dismiss();
        return;
    }
    const bool showFallback =
        !m_windowId && !discovering && environment.settingsActive &&
        std::none_of(environment.windows.begin(), environment.windows.end(), isSettingsWindow);
    if (!(environment.settingsActive || environment.snowShotActive) || (!window && !showFallback)) {
        setVisible(false);
        m_timer.start(discovering ? 100 : 250);
        return;
    }
    updateContent();
    const auto bounds = window ? std::optional<QRectF>(window->bounds) : std::nullopt;
    QRect placement = permissionGuidePlacement(bounds, environment.availableScreens, 100);
    if (!placement.isEmpty()) {
        placement = permissionGuidePlacement(bounds, environment.availableScreens,
                                             m_widget->heightForGuideWidth(placement.width()));
        if (placement != m_widget->geometry())
            m_widget->setGeometry(placement);
        setVisible(true);
    } else {
        setVisible(false);
    }
    m_timer.start(window ? 100 : 250);
}
#ifndef Q_OS_MACOS
namespace {
class NoPermissionGuidePlatform final : public PermissionGuidePlatform {
    PermissionGuideApplication application() override {
        return {};
    }
    PermissionGuideEnvironment environment(quint32) override {
        return {};
    }
    void prepareWindow(QWidget*) override {}
};
} // namespace
std::unique_ptr<PermissionGuidePlatform> createPermissionGuidePlatform() {
    return std::make_unique<NoPermissionGuidePlatform>();
}
#endif
} // namespace snow_shot::presentation
