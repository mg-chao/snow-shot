#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONTOOLBARWIDGET_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONTOOLBARWIDGET_H

#include "snow_shot/presentation/screenshotselectiondisplayunit.h"
#include "snow_shot/presentation/screenshotselectionaspectratio.h"
#include "snow_shot/presentation/screenshotselectionparams.h"

#include <memory>
#include <optional>
#include <QList>
#include <QMargins>
#include <QPoint>
#include <QPointer>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>
#include <QWidget>

class QLabel;
class QEvent;
class QHideEvent;
class QPaintEvent;
class QShowEvent;
class QListView;
class QTimer;
class QWheelEvent;
class ScreenshotSelectionToolbarCommandSink;
namespace adqt::widgets {
class AdSelect;
}

class ScreenshotSelectionToolbarWidget final : public QWidget {
    Q_OBJECT

  public:
    enum class DisplayMode {
        Full,
        SizeOnly,
    };

    explicit ScreenshotSelectionToolbarWidget(ScreenshotSelectionToolbarCommandSink& commands,
                                              QWidget* parent = nullptr);
    ~ScreenshotSelectionToolbarWidget() override;

    void resetForNewCapture();
    void releaseCapturePopups();
    void prepareForDisplay();
    void prewarm();
    void setSelectionEditCapabilities(bool editable, bool resizable);
    void setPointerInteractionEnabled(bool enabled);
    void setCornerRadiusApplicable(bool enabled);
    void setBorderType(ScreenshotSelectionBorderType type);
    void
    setSelectionState(const QRect& selection, bool aspectRatioLocked, int cornerRadius,
                      int effectWidth, DisplayMode displayMode = DisplayMode::Full,
                      bool canvasUsesPoints = false,
                      std::optional<ScreenshotSelectionDisplayValues> displayValues = std::nullopt,
                      ScreenshotSelectionAspectRatioPreset aspectRatioPreset =
                          ScreenshotSelectionAspectRatioPreset::Free);
    QSize contentSizeHint() const;
    bool containsInteractiveGlobalPoint(const QPoint& globalPosition) const;
    void moveContentTo(const QPoint& position);

  private:
    struct EffectSliderPopover;
    enum class Field {
        PositionX,
        PositionY,
        Width,
        Height,
        Radius,
        EffectWidth,
    };
    struct FieldControl {
        Field field;
        QLabel* label;
    };

    bool eventFilter(QObject* watched, QEvent* event) override;
    void changeEvent(QEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

    QLabel* addValueLabel(const QString& tooltip, Field field);
    QLabel* addStaticLabel(const QString& text, const QString& tooltip = QString(),
                           const QMargins& margins = QMargins());
    QLabel* addIconLabel(const QString& tooltip);
    QWidget* addSeparator();
    void setToolbarHovered(bool hovered);
    void scheduleToolbarHoverSync();
    void updateAspectRatioOptions();
    void refreshSelectionQuickSets();
    void prepareAspectRatioPopupInput();
    void updateAspectRatioSelectStyle();
    void updateInputAvailability();
    void closeAspectRatioPopup();
    void showEffectSliderPopover(FieldControl control);
    void closeEffectSliderPopovers();
    void releaseEffectSliderPopovers();
    void updatePopupInteraction();
    bool canResizeSelection() const;
    bool canAdjustField(FieldControl control) const;
    bool handleFieldWheel(FieldControl control, QWheelEvent* event);
    bool isPointInInteractiveContent(const QPoint& localPosition) const;
    void updateInputRegion();
    void releaseNativeInputSurface();
    bool updateLabels(bool refreshGeometry = false, bool refreshUnits = true);
    void retranslateUi();
    void updateLockIconPixmap();
    void updateIconPixmaps();
    void updateDisplayMode();
    void updateFieldAvailability(FieldControl control);
    void updateMouseEventTransparency();
    bool pointerInteractionEnabled() const;
    bool selectionInputEnabled() const;
    void updateWindowSize();
    QPoint contentOffset() const;

    ScreenshotSelectionToolbarCommandSink& m_commands;
    QWidget* m_panel = nullptr;
    QList<FieldControl> m_fieldControls;
    QLabel* m_xLabel = nullptr;
    QLabel* m_yLabel = nullptr;
    bool m_selectionEditable = true;
    bool m_selectionResizable = true;
    bool m_pointerInteractionEnabled = true;
    bool m_cornerRadiusApplicable = true;
    QLabel* m_widthLabel = nullptr;
    QLabel* m_sizeUnitLabel = nullptr;
    QLabel* m_positionUnitLabel = nullptr;
    ScreenshotSelectionDisplayValues m_displayValues;
    QList<QLabel*> m_canvasUnitLabels;
    bool m_canvasUsesPoints = false;
    QLabel* m_heightLabel = nullptr;
    QLabel* m_radiusLabel = nullptr;
    QLabel* m_effectLabel = nullptr;
    std::unique_ptr<EffectSliderPopover> m_radiusPopover;
    std::unique_ptr<EffectSliderPopover> m_effectWidthPopover;
    QLabel* m_lockIconLabel = nullptr;
    adqt::widgets::AdSelect* m_aspectRatioSelect = nullptr;
    ScreenshotSelectionAspectRatioPreset m_aspectRatioPreset =
        ScreenshotSelectionAspectRatioPreset::Free;
    bool m_aspectRatioSelectHovered = false;
    std::optional<bool> m_aspectRatioSelectHighlight;
    QPointer<QWidget> m_focusBeforeAspectRatioPopup;
    QPointer<QListView> m_aspectRatioPopupView;
    QPointer<QWidget> m_aspectRatioPopupWindow;
    QTimer* m_aspectRatioHoverCloseTimer = nullptr;
    quint64 m_popupGeneration = 0;
    bool m_aspectRatioPopupHovered = false;
    bool m_popupVisible = false;
    QString m_aspectRatioValueBeforePopupActivation;
    std::optional<ScreenshotSelectionParams> m_previousQuickSet;
    QVector<ScreenshotSelectionPreset> m_savedQuickSets;
    QList<QWidget*> m_positionWidgets;
    QList<QWidget*> m_sizeWidgets;
    QList<QWidget*> m_editingWidgets;
    QRect m_selection;
    bool m_aspectRatioLocked = false;
    bool m_toolbarHovered = false;
    DisplayMode m_displayMode = DisplayMode::Full;
    int m_cornerRadius = 0;
    int m_effectWidth = 0;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTSELECTIONTOOLBARWIDGET_H
