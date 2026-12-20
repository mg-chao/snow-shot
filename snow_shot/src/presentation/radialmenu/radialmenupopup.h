// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "radialmenurenderer.h"
#include <QPointer>
#include <QTimer>
#include <QWidget>

namespace snow_shot::presentation {
class RadialMenuPopup final : public QWidget {
    Q_OBJECT
  public:
    RadialMenuPopup();
    void openAt(QPointF pointer, QScreen& screen, const storage::RadialMenuLayout& tools,
                int delaySeconds, bool nativeDrag,
                const QString& buttonSize = QStringLiteral("medium"));
    void setTools(const storage::RadialMenuLayout& tools);
    void setDelaySeconds(int seconds);
    void dismiss();
    void trackPointer(QPointF global);
    [[nodiscard]] int highlighted() const {
        return m_hovered >= 0 && !hasTool(m_hovered) ? radial::outside : m_hovered;
    }
    [[nodiscard]] QString toolAt(int slot) const;

  signals:
    void clicked(int target, QPointF globalPosition);

  protected:
    void paintEvent(QPaintEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void leaveEvent(QEvent*) override;
    void changeEvent(QEvent*) override;
    bool nativeEvent(const QByteArray&, void*, qintptr*) override;

  private:
    void invalidate();
    void place();
    void setHovered(int slot);
    void updateItem(int slot);
    [[nodiscard]] bool hasTool(int slot) const;

    radial::Layout m_layout{0, false};
    storage::RadialMenuLayout m_tools;
    styles::ThemeColorScheme m_theme;
    radial::Renderer m_renderer;
    QTimer m_releaseTimer{this};
    QPointer<QScreen> m_screen;
    QPointF m_anchor;
    QString m_buttonSize;
    qreal m_maskRadius = 0;
    int m_delay = 0;
    int m_hovered = radial::outside;
    int m_pressed = radial::outside;
    bool m_moved = false;
    bool m_nativeDrag = false;
};
} // namespace snow_shot::presentation
