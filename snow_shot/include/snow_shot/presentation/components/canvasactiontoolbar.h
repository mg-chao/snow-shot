// SPDX-License-Identifier: GPL-3.0-only
#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_CANVASACTIONTOOLBAR_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_CANVASACTIONTOOLBAR_H

#include "theme/theme_manager.h"
#include "widgets/button.h"
#include "widgets/divider.h"
#include "widgets/tooltip.h"

#include <QHBoxLayout>
#include <QPainter>

namespace snow_shot::presentation::components {

class CanvasActionToolbar final : public QWidget {
  public:
    enum class Role { Preview, Contextual };

    CanvasActionToolbar(Role role, QWidget* parent)
        : QWidget(parent), m_metrics(role == Role::Preview ? previewMetrics : contextualMetrics) {
        adqt::widgets::AdTooltip::useToolbarStyle(this);
        setAttribute(Qt::WA_NoMousePropagation);
        m_layout = new QHBoxLayout(this);
        m_layout->setContentsMargins(m_metrics.margins);
        m_layout->setSpacing(0);
        connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged,
                this, [this] { update(); });
    }

    template <typename Button = adqt::widgets::AdButton>
    Button* addAction(const adqt::icons::IconRef& icon, const char* name) {
        using adqt::widgets::AdButton;
        auto* button = new Button(this);
        button->setObjectName(QString::fromLatin1(name));
        button->setIconRef(icon);
        button->setSizeClass(m_metrics.buttonClass);
        button->setButtonStyle(AdButton::ButtonStyle::Text);
        button->setFixedSize(m_metrics.buttonSide, m_metrics.buttonSide);
        button->setReferenceIconSize({m_metrics.iconSide, m_metrics.iconSide});
        button->setFocusPolicy(Qt::StrongFocus);
        m_layout->addWidget(button);
        return button;
    }

    void addSeparator() {
        using adqt::widgets::AdDivider;
        auto* divider = new AdDivider(this);
        divider->setOrientation(AdDivider::Orientation::Vertical);
        divider->setFixedSize(m_metrics.dividerSize);
        m_layout->addWidget(divider, 0, Qt::AlignVCenter);
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        const auto theme = adqt::theme::ThemeManager::instance().resolveTheme(this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(theme.colorBorderSecondary);
        painter.setBrush(theme.colorBgContainer);
        painter.drawRoundedRect(QRectF(rect()).adjusted(.5, .5, -.5, -.5), theme.borderRadiusSM,
                                theme.borderRadiusSM);
    }

  private:
    struct Metrics {
        QMargins margins;
        adqt::widgets::AdButton::SizeClass buttonClass;
        int buttonSide;
        int iconSide;
        QSize dividerSize;
    };

    static constexpr Metrics previewMetrics{
        {4, 4, 4, 4}, adqt::widgets::AdButton::SizeClass::Medium, 32, 18, {10, 18}};
    static constexpr Metrics contextualMetrics{
        {3, 2, 3, 2}, adqt::widgets::AdButton::SizeClass::Small, 26, 14, {7, 14}};

    const Metrics& m_metrics;
    QHBoxLayout* m_layout;
};

} // namespace snow_shot::presentation::components

#endif // SNOW_SHOT_PRESENTATION_COMPONENTS_CANVASACTIONTOOLBAR_H
