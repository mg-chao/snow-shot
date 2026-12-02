#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_OVERLAYSLIDER_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_OVERLAYSLIDER_H

#include "snow_shot/presentation/components/icons/iconrenderutils.h"
#include "theme/theme_manager.h"
#include "widgets/slider.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>

namespace snow_shot::presentation::components {

class OverlaySlider : public QWidget {
  public:
    explicit OverlaySlider(const adqt::icons::IconRef& icon, QWidget* parent = nullptr)
        : QWidget(parent), m_iconRef(icon), m_icon(new QLabel(this)),
          m_slider(new adqt::widgets::AdSlider(this)) {
        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(12, 4, 12, 4);
        layout->setSpacing(8);
        layout->setAlignment(Qt::AlignCenter);

        m_icon->setFixedSize(24, 24);
        m_icon->setAlignment(Qt::AlignCenter);
        m_icon->setAttribute(Qt::WA_TransparentForMouseEvents);
        refreshIcon();
        layout->addWidget(m_icon);

        m_slider->setFixedSize(96, 24);
        m_slider->setFocusPolicy(Qt::NoFocus);
        m_slider->setSingleStep(1);
        m_slider->setPageStep(5);
        adqt::widgets::AdSlider::ComponentTokens tokens;
        tokens.railBg = QColor(255, 255, 255, 80);
        tokens.railHoverBg = QColor(255, 255, 255, 110);
        tokens.trackBg = Qt::white;
        tokens.trackHoverBg = Qt::white;
        tokens.handleColor = Qt::white;
        tokens.handleActiveColor = Qt::white;
        tokens.handleActiveOutlineColor = QColor(255, 255, 255, 90);
        m_slider->setComponentTokens(tokens);
        layout->addWidget(m_slider);
        setFixedSize(layout->sizeHint());
    }

    static QColor capsuleColor(const QWidget* widget) {
        const auto color = adqt::theme::ThemeManager::instance().resolveTheme(widget).colorBgMask;
        return color.isValid() ? color : QColor(0, 0, 0, 115);
    }

    QLabel* iconLabel() const {
        return m_icon;
    }
    adqt::widgets::AdSlider* slider() const {
        return m_slider;
    }

  protected:
    bool event(QEvent* event) override {
        const bool result = QWidget::event(event);
        if (event->type() == QEvent::DevicePixelRatioChange) {
            refreshIcon();
        }
        return result;
    }

  private:
    void refreshIcon() {
        m_icon->setPixmap(icons::renderTintedIconPixmap(m_iconRef, QSize(18, 18),
                                                        devicePixelRatioF(), Qt::white));
    }

    adqt::icons::IconRef m_iconRef;
    QLabel* m_icon;
    adqt::widgets::AdSlider* m_slider;
};

} // namespace snow_shot::presentation::components

#endif // SNOW_SHOT_PRESENTATION_COMPONENTS_OVERLAYSLIDER_H
