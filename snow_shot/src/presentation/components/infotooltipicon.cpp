#include "snow_shot/presentation/components/infotooltipicon.h"

#include "snow_shot/presentation/components/icons/iconrenderutils.h"

#include "antd_icons.h"
#include "widgets/tooltip.h"
#include "widgets/popover.h"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPixmap>
#include <QPalette>
#include <QSize>

#include <algorithm>

namespace {
namespace outlined_icons = adqt::icons::antd::outlined;
}

InfoTooltipIcon::InfoTooltipIcon(int iconSize, QWidget* parent)
    : QLabel(parent), m_tooltip(new adqt::widgets::AdTooltip(this)),
      m_iconSize(std::max(1, iconSize)) {
    setAlignment(Qt::AlignCenter);
    setAttribute(Qt::WA_Hover, true);
    setMouseTracking(true);
    setFocusPolicy(Qt::NoFocus);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(m_iconSize, m_iconSize);
    m_iconColor = palette().color(QPalette::WindowText);
    syncIcon();

    m_tooltip->setTargetWidget(this);
    m_tooltip->setAnchorWidget(this);
    m_tooltip->setPlacement(adqt::widgets::AdTooltip::Placement::Top);
    m_tooltip->setArrowPointAtCenter(true);
    m_tooltip->setHoverOpenDelayMs(0);
    m_tooltip->setEnabled(false);
}

QString InfoTooltipIcon::tooltipText() const {
    return m_tooltip->text();
}

void InfoTooltipIcon::setTooltipText(const QString& text) {
    const bool hasText = !text.trimmed().isEmpty();
    m_tooltip->setText(hasText ? text : QString());
    m_tooltip->setEnabled(hasText && !(m_popover && m_popover->isEnabled()));
    setAccessibleDescription(hasText ? text : QString());

    if (!hasText) {
        m_tooltip->hide();
    }
}

void InfoTooltipIcon::setInteractiveContent(QWidget* content) {
    if (content && !m_popover) {
        m_popover = new adqt::widgets::AdPopover(this);
        m_popover->setSourceWidget(this);
        m_popover->setAnchorWidget(this);
        m_popover->setPlacement(adqt::widgets::AdPopover::Placement::Top);
        m_popover->setArrowPointAtCenter(true);
        m_popover->setHoverOpenDelayMs(0);
        m_popover->setHoverCloseDelayMs(180);
        m_popover->setTriggers(adqt::widgets::AdPopover::Trigger::Hover);
    }
    if (m_popover) {
        m_popover->setContentWidget(content);
        m_popover->setEnabled(content != nullptr);
    }
    setFocusPolicy(content ? Qt::StrongFocus : Qt::NoFocus);
    m_tooltip->setEnabled(!content && !m_tooltip->text().isEmpty());
}

void InfoTooltipIcon::keyPressEvent(QKeyEvent* event) {
    if (m_popover && m_popover->isEnabled() &&
        (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter ||
         event->key() == Qt::Key_Space)) {
        event->accept();
        m_popover->show();
        if (auto* content = m_popover->contentWidget()) {
            content->setFocus(Qt::TabFocusReason);
        }
        return;
    }
    QLabel::keyPressEvent(event);
}

void InfoTooltipIcon::mousePressEvent(QMouseEvent* event) {
    if (m_popover && m_popover->isEnabled() && event->button() == Qt::LeftButton) {
        event->accept();
        m_popover->show();
        return;
    }
    QLabel::mousePressEvent(event);
}

void InfoTooltipIcon::setIconColor(const QColor& color) {
    if (m_iconColor == color) {
        return;
    }

    m_iconColor = color;
    syncIcon();
}

adqt::widgets::AdTooltip* InfoTooltipIcon::tooltipHost() const {
    return m_tooltip;
}

void InfoTooltipIcon::syncIcon() {
    const QPixmap pixmap = snow_shot::presentation::icons::renderTintedIconPixmap(
        outlined_icons::InfoCircle(), QSize(m_iconSize, m_iconSize), devicePixelRatioF(),
        m_iconColor);
    setPixmap(pixmap);
}
