#ifndef SNOW_SHOT_PRESENTATION_COMPONENTS_INFOTOOLTIPICON_H
#define SNOW_SHOT_PRESENTATION_COMPONENTS_INFOTOOLTIPICON_H

#include <QColor>
#include <QLabel>
#include <QString>

namespace adqt::widgets {
class AdTooltip;
class AdPopover;
}

class InfoTooltipIcon final : public QLabel {
    Q_OBJECT

  public:
    explicit InfoTooltipIcon(int iconSize, QWidget* parent = nullptr);

    [[nodiscard]] QString tooltipText() const;
    void setTooltipText(const QString& text);
    void setInteractiveContent(QWidget* content);

    void setIconColor(const QColor& color);

    [[nodiscard]] adqt::widgets::AdTooltip* tooltipHost() const;

  protected:
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

  private:
    void syncIcon();

    adqt::widgets::AdTooltip* m_tooltip = nullptr;
    adqt::widgets::AdPopover* m_popover = nullptr;
    QColor m_iconColor;
    int m_iconSize = 14;
};

#endif // SNOW_SHOT_PRESENTATION_COMPONENTS_INFOTOOLTIPICON_H
