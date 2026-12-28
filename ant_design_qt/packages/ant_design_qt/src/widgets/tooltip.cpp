#include "tooltip.h"

#include "detail/overlay_accessibility.h"
#include "detail/overlay_popup_controller.h"
#include "detail/overlay_popup_surface.h"
#include "detail/qt_tooltip_bridge.h"
#include "detail/tooltip_scopes.h"
#include "popup_surface_guard.h"
#include "theme/theme.h"
#include "tooltip_style.h"

#include <QAccessible>
#include <QApplication>
#include <QEvent>
#include <QFontMetricsF>
#include <QLabel>
#include <QMetaObject>
#include <QPainter>
#include <QPalette>
#include <QSet>
#include <QStyle>
#include <QStringList>
#include <QTextDocument>
#include <QTextLayout>
#include <QVariant>
#include <QBoxLayout>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

#if defined(Q_OS_WIN) || defined(_WIN32)
#include <qt_windows.h>
#endif

namespace adqt::widgets {

class AdTooltipPrivate;

namespace {

constexpr char kShortcutContentProperty[] = "adqt.tooltip.shortcutContent";

int measureSingleLineTextWidth(const QFontMetricsF& metrics, const QString& line) {
  if (line.isEmpty()) {
    return 0;
  }

  const qreal advance = metrics.horizontalAdvance(line);
  const qreal boundsWidth = metrics.boundingRect(line).width();
  return std::max(0, static_cast<int>(std::ceil(std::max(advance, boundsWidth))));
}

class ShortcutBadge final : public QLabel {
 public:
  explicit ShortcutBadge(QWidget* parent) : QLabel(parent) {
    setObjectName(QStringLiteral("adtooltip-shortcut"));
    setTextFormat(Qt::PlainText);
    setAlignment(Qt::AlignCenter);
    setAttribute(Qt::WA_TransparentForMouseEvents);
  }

  void setShortcut(const QString& keys, const detail::TooltipVisualStyle& style, int maxWidth) {
    const auto& metrics = style.metrics;
    setFont(metrics.textFont);
    QPalette colors = palette();
    colors.setColor(QPalette::WindowText, style.contentColor);
    setPalette(colors);
    setText(keys);
    setAccessibleName(keys);

    const QFontMetricsF fm(metrics.textFont);
    const int padding = metrics.shortcutPadding;
    const int naturalWidth = measureSingleLineTextWidth(fm, keys) + 2 * padding;
    const int lineHeight = std::max(metrics.shortcutHeight, qCeil(fm.height()));
    const int width = std::min(maxWidth, std::max(lineHeight, naturalWidth));
    radius_ = lineHeight / 2.0;
    if (naturalWidth <= width) {
      wrapped_.reset();
      setFixedSize(width, lineHeight);
      return;
    }

    // Only suggest breaks inside chords that cannot fit on their own. Keep
    // zero-width spaces out of the label and its accessible name.
    const int textWidth = std::max(1, width - 2 * padding);
    auto parts = keys.split(u' ');
    for (auto& part : parts) {
      if (part.contains(u'+') && fm.horizontalAdvance(part) > textWidth) {
        part.replace(u'+', QStringLiteral("+\u200B"));
      }
    }
    wrapped_ = std::make_unique<QTextLayout>(parts.join(u' '), metrics.textFont);
    QTextOption option;
    option.setAlignment(Qt::AlignHCenter);
    option.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    wrapped_->setTextOption(option);
    wrapped_->setCacheEnabled(true);
    wrapped_->beginLayout();
    int y = 0;
    while (true) {
      auto line = wrapped_->createLine();
      if (!line.isValid()) break;
      line.setLineWidth(textWidth);
      const int height = std::max(lineHeight, qCeil(line.height()));
      line.setPosition(QPointF(padding, y + (height - line.height()) / 2));
      y += height;
    }
    wrapped_->endLayout();
    setFixedSize(width, y);
  }

 protected:
  void paintEvent(QPaintEvent* event) override {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    QColor tint = palette().color(QPalette::WindowText);
    tint.setAlphaF(0.24F);
    painter.setBrush(tint);
    painter.setPen(Qt::NoPen);
    painter.drawRoundedRect(QRectF(rect()), radius_, radius_);
    if (wrapped_) {
      painter.setPen(palette().color(QPalette::WindowText));
      wrapped_->draw(&painter, {});
      return;
    }
    painter.end();
    QLabel::paintEvent(event);
  }

 private:
  std::unique_ptr<QTextLayout> wrapped_;
  qreal radius_ = 0;
};

#if defined(Q_OS_WIN) || defined(_WIN32)
HWND hwndFromWId(WId id) {
  // Qt transports the native HWND through its integer-valued WId type.
  return reinterpret_cast<HWND>(id);  // NOLINT(performance-no-int-to-ptr)
}
#endif

bool isVisualRefreshEvent(QEvent::Type type) {
  return type == QEvent::FontChange || type == QEvent::PaletteChange ||
         type == QEvent::StyleChange || type == QEvent::ApplicationFontChange ||
         type == QEvent::ApplicationPaletteChange;
}

int measureTooltipNaturalTextWidth(const QString& text, const QFont& font) {
  if (text.isEmpty()) {
    return 0;
  }

  if (Qt::mightBeRichText(text)) {
    QTextDocument document;
    document.setDocumentMargin(0.0);
    document.setDefaultFont(font);
    document.setHtml(text);
    return std::max(0, static_cast<int>(std::ceil(document.idealWidth())));
  }

  const QFontMetricsF metrics(font);
  const QStringList lines = text.split(QChar::LineFeed);
  int maxWidth = 0;
  for (QString line : lines) {
    line.remove(QChar::CarriageReturn);
    maxWidth = std::max(maxWidth, measureSingleLineTextWidth(metrics, line));
  }
  return maxWidth;
}

QString accessibleTextForTooltip(const QString& text) {
  if (text.isEmpty()) {
    return QString();
  }
  if (!Qt::mightBeRichText(text)) {
    return text.trimmed();
  }

  QTextDocument document;
  document.setDocumentMargin(0.0);
  document.setHtml(text);
  return document.toPlainText().trimmed();
}

void mergeSemanticSlotStyle(AdTooltip::SemanticSlotStyle* target,
                            const AdTooltip::SemanticSlotStyle& extra) {
  if (!target) {
    return;
  }
  if (extra.textColor.has_value()) {
    target->textColor = extra.textColor;
  }
  if (extra.backgroundColor.has_value()) {
    target->backgroundColor = extra.backgroundColor;
  }
  if (extra.borderColor.has_value()) {
    target->borderColor = extra.borderColor;
  }
}

AdTooltip::SemanticStyles mergeSemanticStyles(const AdTooltip::SemanticStyles& base,
                                              const AdTooltip::SemanticStyles& extra) {
  AdTooltip::SemanticStyles merged = base;
  mergeSemanticSlotStyle(&merged.surface, extra.surface);
  mergeSemanticSlotStyle(&merged.content, extra.content);
  mergeSemanticSlotStyle(&merged.arrow, extra.arrow);
  return merged;
}

detail::OverlayPopupPlacement toOverlayPlacement(AdTooltip::Placement value) {
  switch (value) {
    case AdTooltip::Placement::Top:
      return detail::OverlayPopupPlacement::Top;
    case AdTooltip::Placement::TopLeft:
      return detail::OverlayPopupPlacement::TopLeft;
    case AdTooltip::Placement::TopRight:
      return detail::OverlayPopupPlacement::TopRight;
    case AdTooltip::Placement::Bottom:
      return detail::OverlayPopupPlacement::Bottom;
    case AdTooltip::Placement::BottomLeft:
      return detail::OverlayPopupPlacement::BottomLeft;
    case AdTooltip::Placement::BottomRight:
      return detail::OverlayPopupPlacement::BottomRight;
    case AdTooltip::Placement::Left:
      return detail::OverlayPopupPlacement::Left;
    case AdTooltip::Placement::LeftTop:
      return detail::OverlayPopupPlacement::LeftTop;
    case AdTooltip::Placement::LeftBottom:
      return detail::OverlayPopupPlacement::LeftBottom;
    case AdTooltip::Placement::Right:
      return detail::OverlayPopupPlacement::Right;
    case AdTooltip::Placement::RightTop:
      return detail::OverlayPopupPlacement::RightTop;
    case AdTooltip::Placement::RightBottom:
      return detail::OverlayPopupPlacement::RightBottom;
  }
  return detail::OverlayPopupPlacement::Top;
}

detail::OverlayPopupController::Triggers toOverlayTriggers(AdTooltip::Triggers value) {
  detail::OverlayPopupController::Triggers mapped;
  if (value.testFlag(AdTooltip::Trigger::Hover)) {
    mapped |= detail::OverlayPopupController::Trigger::Hover;
  }
  if (value.testFlag(AdTooltip::Trigger::Focus)) {
    mapped |= detail::OverlayPopupController::Trigger::Focus;
  }
  if (value.testFlag(AdTooltip::Trigger::Click)) {
    mapped |= detail::OverlayPopupController::Trigger::Click;
  }
  if (value.testFlag(AdTooltip::Trigger::ContextMenu)) {
    mapped |= detail::OverlayPopupController::Trigger::ContextMenu;
  }
  return mapped;
}

detail::OverlayPopupController::VisibilityMode toControllerActivationMode(
    AdTooltip::ActivationMode value) {
  return value == AdTooltip::ActivationMode::Manual
             ? detail::OverlayPopupController::VisibilityMode::External
             : detail::OverlayPopupController::VisibilityMode::Automatic;
}

int arrowOffsetHorizontalForRadius(int borderRadius) {
  if (borderRadius > 12) {
    return borderRadius + 2;
  }
  return 12;
}

int arrowOffsetVerticalForRadius(int borderRadius) {
  return std::min(8, arrowOffsetHorizontalForRadius(borderRadius));
}

int tooltipWakeUpDelay(const QWidget* widget) {
  QStyle* style = widget ? widget->style() : QApplication::style();
  if (!style) {
    return 700;
  }
  return std::max(0, style->styleHint(QStyle::SH_ToolTip_WakeUpDelay, nullptr, widget));
}

Qt::WindowFlags topLevelTooltipWindowFlags() {
  return Qt::ToolTip | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint |
         Qt::WindowDoesNotAcceptFocus | Qt::WindowTransparentForInput;
}

void clearTooltipManager(QWidget* widget, const AdTooltip* tooltip) {
  if (!widget || widget->property(detail::kTooltipManagerProperty).value<QObject*>() != tooltip) {
    return;
  }
  widget->setProperty(detail::kTooltipManagerProperty, QVariant());
}

void setTooltipManager(QWidget* widget, AdTooltip* tooltip) {
  if (widget) {
    widget->setProperty(detail::kTooltipManagerProperty,
                        QVariant::fromValue(static_cast<QObject*>(tooltip)));
  }
}

}  // namespace

class TooltipPopupView final {
 public:
  void ensureSurface(AdTooltipPrivate* owner, QWidget* scopeWindow);
  void releaseSurface(AdTooltipPrivate* owner);
  void syncContent(const QString& text, const QString& accessibleText) const;
  int syncShortcut(const QString& keys, const detail::TooltipVisualStyle& style, int maxWidth);
  void layoutContent(const QString& text, const QString& keys,
                     const detail::TooltipVisualStyle& style, int minimumBodyWidth);

  QPointer<QWidget> surface;
  QPointer<QWidget> bodyHost;
  QPointer<QBoxLayout> bodyLayout;
  QPointer<QLabel> contentLabel;
  QPointer<ShortcutBadge> shortcutBadge;
};

class AdTooltipPrivate final : public QObject, private detail::OverlayPopupControllerDelegate {
  Q_DECLARE_PUBLIC(AdTooltip)

 public:
  explicit AdTooltipPrivate(AdTooltip* q);
  ~AdTooltipPrivate() override;

  bool eventFilter(QObject* watched, QEvent* event) override;

  QWidget* resolveAnchor(QWidget* target, QWidget* anchor) const;
  QWidget* resolvedAnchorWidget() const;
  QWidget* scopeWidget() const;
  bool isEffectivelyDisabled() const;
  QFont effectiveBaseFont() const;
  QString accessibleText() const;
  bool hasRenderableContent() const;
  bool canShowByState() const;
  bool logicalVisible() const;
  bool actualVisible() const;
  void syncActualVisible();

  struct Presentation {
    QPointer<QWidget> target;
    QPointer<QWidget> anchor;
    std::optional<QRect> anchorRect;
    AdTooltip::Content content;
    bool autoAdjustOverflow = true;
  };

  Presentation presentation() const;
  void applyPresentation(const Presentation& next);
  void updateWidgets(QWidget* target, QWidget* anchor);
  void refreshPresentation();
  void prepareApplicationPresentation(QWidget* anchor);
  void bindApplicationSurface(QWidget* scope);
  void releasePopupSurface();
  void syncPopupContent();
  void updateStyle();
  detail::TooltipVariant variant() const;
  void syncArrowVisibility();
  void syncAccessibleState();
  void refreshVisiblePopup();
  void syncControllerConfiguration();
  void refreshDefaultHoverOpenDelay(bool emitSignal);
  void refreshObservedWidgets();
  void clearObservedWidgets();
  void handleObservedWidgetDestroyed(QObject* object);
  void ensureClosedWhenUnavailable();
  void applyInitiallyVisibleIfNeeded();
  void captureTopLevelTransientAnchor();
  void syncTransientOwner();
  void clearTransientOwner();
  AdTooltip::SemanticStyles effectiveSemanticStyles(bool showArrow) const;
  void handleControllerPopupVisibleChanged(bool value);

  QObject* popupOwnerObject() const override;
  QWidget* popupTriggerWidget() const override;
  QWidget* popupAnchorWidget() const override;
  QWidget* popupScopeWindow() const override;
  QWidget* popupSurfaceWidget() const override;
  QWidget* popupEnsureSurface() override;
  void popupPrepareToShow() override;
  bool popupHasContent() const override;
  bool popupAcceptsGeometry(const QRect& anchor, const QSize& size,
                            const QRect& bounds) const override;
  std::optional<QRect> popupTriggerLocalRect() const override;
  std::optional<QRect> popupAnchorLocalRect() const override;
  std::optional<detail::PopupScreenRect> popupAnchorScreenSnapshot() const override;
  detail::OverlayPopupPlacement popupPlacement() const override;
  AdPopupLayerMode popupLayerMode() const override;
  bool popupAutoAdjustOverflow() const override;
  bool popupArrowVisible() const override;
  bool popupArrowPointAtCenter() const override;
  int popupOffset() const override;
  int popupArrowOffsetHorizontal() const override;
  int popupArrowOffsetVertical() const override;
  void popupApplyResolvedPlacement(detail::OverlayPopupPlacement placement,
                                   qreal arrowCenterCoord) override;
  bool popupReleaseOnHide() const override;
  void popupReleaseSurface() override;

  AdTooltip* const q_ptr;

  AdTooltip::Placement placement = AdTooltip::Placement::Top;
  AdTooltip::Triggers triggers = AdTooltip::Trigger::Hover;
  AdTooltip::ActivationMode activationMode = AdTooltip::ActivationMode::Automatic;
  AdTooltip::PopupLifetime popupLifetime = AdTooltip::PopupLifetime::Retained;
  AdTooltip::LayerMode layerMode = AdTooltip::LayerMode::InWindow;
  bool initiallyVisible = false;
  bool initiallyVisibleApplied = false;
  bool explicitVisibleSet = false;
  bool autoAdjustOverflow = true;
  std::optional<bool> arrowVisible;
  bool arrowPointAtCenter = false;
  int hoverOpenDelayMs = 700;
  int hoverCloseDelayMs = 300;
  bool hoverOpenDelayExplicit = false;
  bool enabled = true;
  QString text;
  QString shortcutText;
  AdTooltip::ComponentTokens componentTokens;
  AdTooltip::SemanticStyles semanticStyles;
  AdTooltip::SemanticStyleResolver semanticStyleResolver;

  QPointer<detail::OverlayPopupController> controller;
  QPointer<QWidget> targetWidget;
  QPointer<QWidget> anchorWidgetOverride;
  std::optional<QRect> triggerRect;
  std::optional<QRect> anchorRect;
  std::optional<detail::PopupScreenRect> topLevelTransientAnchorSnapshot;

  TooltipPopupView popupView;
  // The application bridge shares one presenter across windows. Each guard
  // needs its own native identity, including while the tooltip is hidden.
  struct ApplicationSurfaces {
    AdPopupSurfaceGuard* activeGuard = nullptr;
    QHash<AdPopupSurfaceGuard*, TooltipPopupView> hidden;
  };
  std::unique_ptr<ApplicationSurfaces> applicationSurfaces;
  detail::TooltipVisualStyle visualStyle;
  detail::TooltipScopeObserver scopeObserver;
  bool lastNotifiedArrowVisible = true;
  bool visible = false;

  QHash<QObject*, QMetaObject::Connection> observedWidgetDestroyedConnections;
};

void TooltipPopupView::ensureSurface(AdTooltipPrivate* owner, QWidget* scopeWindow) {
  if (surface && bodyHost && bodyLayout && contentLabel) {
    return;
  }
  if (surface || bodyHost || bodyLayout || contentLabel) {
    releaseSurface(owner);
  }

  const bool topLevelTransient = owner->layerMode == AdTooltip::LayerMode::TopLevelTransient;
  auto* surfaceWidget = new detail::OverlayPopupSurface(topLevelTransient ? nullptr : scopeWindow);
  if (topLevelTransient) {
    surfaceWidget->setWindowFlags(
        detail::overlayPopupSurfaceWindowFlags(topLevelTooltipWindowFlags()));
    surfaceWidget->setAttribute(Qt::WA_ShowWithoutActivating, true);
    surfaceWidget->setAttribute(Qt::WA_TranslucentBackground, true);
    surfaceWidget->setProperty("adqt.tooltip.topLevelTransient", true);
  }
  surfaceWidget->setObjectName(QStringLiteral("adtooltip-surface"));
  surfaceWidget->setProperty("adqt.interaction.surface", true);
  surfaceWidget->setAttribute(Qt::WA_DeleteOnClose, false);
  surfaceWidget->setAttribute(Qt::WA_Hover, true);
  surfaceWidget->setMouseTracking(true);
  surfaceWidget->installEventFilter(owner);

  surface = surfaceWidget;
  bodyHost = surfaceWidget->bodyWidget();
  if (bodyHost) {
    bodyHost->setObjectName(QStringLiteral("adtooltip-popup"));
    bodyHost->setProperty("adqt.interaction.surface", true);
    bodyHost->setAttribute(Qt::WA_Hover, true);
    bodyHost->setMouseTracking(true);

    auto* layout = new QBoxLayout(QBoxLayout::LeftToRight, bodyHost);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    bodyLayout = layout;

    auto* label = new QLabel(bodyHost);
    label->setWordWrap(true);
    label->setAlignment(Qt::AlignLeading | Qt::AlignTop);
    bodyLayout->addWidget(label);
    contentLabel = label;
  }
}

void TooltipPopupView::releaseSurface(AdTooltipPrivate* owner) {
  if (surface) {
    surface->removeEventFilter(owner);
    surface->hide();
    surface->deleteLater();
  }

  surface.clear();
  bodyHost.clear();
  bodyLayout.clear();
  contentLabel.clear();
  shortcutBadge.clear();
}

void TooltipPopupView::syncContent(const QString& text, const QString& accessibleText) const {
  if (contentLabel) {
    contentLabel->setText(text);
    contentLabel->setVisible(!text.trimmed().isEmpty());
    contentLabel->setAccessibleName(accessibleText);
    contentLabel->setAccessibleDescription(accessibleText);
  }
  if (bodyHost) {
    bodyHost->setAccessibleName(accessibleText);
    bodyHost->setAccessibleDescription(accessibleText);
  }
  if (surface) {
    surface->setAccessibleName(accessibleText);
    surface->setAccessibleDescription(accessibleText);
  }
}

int TooltipPopupView::syncShortcut(const QString& keys, const detail::TooltipVisualStyle& style,
                                   int maxWidth) {
  if (keys.isEmpty()) {
    if (shortcutBadge) shortcutBadge->hide();
    return 0;
  }
  if (!shortcutBadge) {
    shortcutBadge = new ShortcutBadge(bodyHost);
    bodyLayout->addWidget(shortcutBadge, 0, Qt::AlignTrailing | Qt::AlignVCenter);
  }
  shortcutBadge->setShortcut(keys, style, maxWidth);
  shortcutBadge->show();
  return shortcutBadge->width();
}

void TooltipPopupView::layoutContent(const QString& text, const QString& keys,
                                     const detail::TooltipVisualStyle& style,
                                     int minimumBodyWidth) {
  if (!bodyLayout || !bodyHost || !contentLabel) return;

  const auto& metrics = style.metrics;
  const int horizontalPadding = metrics.padding.left() + metrics.padding.right();
  const int verticalPadding = metrics.padding.top() + metrics.padding.bottom();
  const int minWidth = std::max(1, minimumBodyWidth - horizontalPadding);
  const int maxWidth = std::max(minWidth, metrics.popupMaximumWidth - horizontalPadding);
  const int textWidth = measureTooltipNaturalTextWidth(text, metrics.textFont);
  const int badgeWidth = syncShortcut(keys, style, maxWidth);
  const int inlineWidth = textWidth + metrics.shortcutGap + badgeWidth;
  const bool stacked = badgeWidth > 0 && inlineWidth > maxWidth;
  const int contentWidth =
      std::clamp(stacked ? std::max(textWidth, badgeWidth) : inlineWidth, minWidth, maxWidth);
  const int labelWidth = stacked ? contentWidth : contentWidth - metrics.shortcutGap - badgeWidth;

  bodyLayout->setDirection(badgeWidth && !stacked ? QBoxLayout::LeftToRight
                                                  : QBoxLayout::TopToBottom);
  bodyLayout->setSpacing(stacked ? metrics.shortcutRowGap : metrics.shortcutGap);
  bodyLayout->setContentsMargins(metrics.padding);
  bodyHost->setFixedWidth(contentWidth + horizontalPadding);
  bodyHost->setMinimumHeight(metrics.popupMinimumHeight);

  contentLabel->setWordWrap(textWidth > labelWidth);
  contentLabel->setAlignment(style.contentAlignment);
  contentLabel->setFixedWidth(labelWidth);
  contentLabel->setMinimumHeight(std::max(0, metrics.popupMinimumHeight - verticalPadding));
  contentLabel->setFont(metrics.textFont);
  QPalette palette = contentLabel->palette();
  palette.setColor(QPalette::WindowText, style.contentColor);
  contentLabel->setPalette(palette);
}

AdTooltipPrivate::AdTooltipPrivate(AdTooltip* q) : QObject(q), q_ptr(q) {
  hoverOpenDelayMs = tooltipWakeUpDelay(scopeWidget());
  controller = new detail::OverlayPopupController(this, this);
  connect(controller, &detail::OverlayPopupController::popupVisibleChanged, this,
          &AdTooltipPrivate::handleControllerPopupVisibleChanged);
  connect(controller, &detail::OverlayPopupController::popupVisibilityRequested, q_ptr,
          &AdTooltip::visibilityRequested);
  scopeObserver.setTrigger(popupTriggerWidget());
  lastNotifiedArrowVisible = popupArrowVisible();
  connect(&scopeObserver, &detail::TooltipScopeObserver::toolbarChanged, this, [this] {
    if (!shortcutText.isEmpty()) return;
    const QPointer<AdTooltip> lifetime(q_ptr);
    refreshVisiblePopup();
    if (lifetime) syncArrowVisibility();
  });
  syncControllerConfiguration();
}

AdTooltipPrivate::~AdTooltipPrivate() {
  clearTooltipManager(targetWidget, q_ptr);
  detail::clearDerivedAccessibleDescription(targetWidget);
  clearObservedWidgets();
  // Stop application observation before this delegate's state is released, rather
  // than leaving its child controller active through QObject destruction callbacks.
  delete controller.data();
  releasePopupSurface();
  if (applicationSurfaces) {
    for (auto& view : applicationSurfaces->hidden) view.releaseSurface(this);
  }
}

bool AdTooltipPrivate::eventFilter(QObject* watched, QEvent* event) {
  if (!watched || !event) {
    return QObject::eventFilter(watched, event);
  }

  if (watched == targetWidget || watched == anchorWidgetOverride) {
    if (event->type() == QEvent::EnabledChange) {
      syncControllerConfiguration();
      syncAccessibleState();
      ensureClosedWhenUnavailable();
      updateStyle();
      refreshVisiblePopup();
      syncActualVisible();
    } else if (isVisualRefreshEvent(event->type())) {
      refreshDefaultHoverOpenDelay(true);
      updateStyle();
      refreshVisiblePopup();
    }
  } else if (watched == popupView.surface) {
    if (event->type() == QEvent::Show ||
        (event->type() == QEvent::WinIdChange && logicalVisible())) {
      syncTransientOwner();
    }
    if (event->type() == QEvent::Show || event->type() == QEvent::Hide) {
      if (event->type() == QEvent::Hide) {
        clearTransientOwner();
      }
      syncActualVisible();
    }
  }

  return QObject::eventFilter(watched, event);
}

QWidget* AdTooltipPrivate::resolveAnchor(QWidget* target, QWidget* anchor) const {
  if (anchor) return anchor;
  return target ? target : qobject_cast<QWidget*>(q_ptr->parent());
}

QWidget* AdTooltipPrivate::resolvedAnchorWidget() const {
  return resolveAnchor(targetWidget, anchorWidgetOverride);
}

QWidget* AdTooltipPrivate::scopeWidget() const {
  if (QWidget* anchor = resolvedAnchorWidget()) {
    return anchor;
  }
  return qobject_cast<QWidget*>(q_ptr->parent());
}

bool AdTooltipPrivate::isEffectivelyDisabled() const {
  if (!enabled) {
    return true;
  }
  if (targetWidget && !targetWidget->isEnabled()) {
    return true;
  }
  if (anchorWidgetOverride && !anchorWidgetOverride->isEnabled()) {
    return true;
  }
  if (!targetWidget && !anchorWidgetOverride) {
    if (QWidget* parentWidget = qobject_cast<QWidget*>(q_ptr->parent())) {
      return !parentWidget->isEnabled();
    }
  }
  return false;
}

QFont AdTooltipPrivate::effectiveBaseFont() const {
  if (componentTokens.textFont.has_value()) {
    return componentTokens.textFont.value();
  }
  if (targetWidget) {
    return targetWidget->font();
  }
  if (anchorWidgetOverride) {
    return anchorWidgetOverride->font();
  }
  if (QWidget* parentWidget = qobject_cast<QWidget*>(q_ptr->parent())) {
    return parentWidget->font();
  }
  return QFont();
}

QString AdTooltipPrivate::accessibleText() const {
  return AdTooltip::Content{accessibleTextForTooltip(text), shortcutText}.displayText();
}

bool AdTooltipPrivate::hasRenderableContent() const { return !text.trimmed().isEmpty(); }

bool AdTooltipPrivate::canShowByState() const {
  return hasRenderableContent() && resolvedAnchorWidget() && !isEffectivelyDisabled();
}

bool AdTooltipPrivate::logicalVisible() const { return controller && controller->popupVisible(); }

bool AdTooltipPrivate::actualVisible() const {
  return popupView.surface && popupView.surface->isVisible();
}

void AdTooltipPrivate::syncActualVisible() {
  const bool nextVisible = actualVisible();
  if (visible == nextVisible) {
    return;
  }
  visible = nextVisible;
  // QWidget omits ObjectShow for Qt::ToolTip windows. It already announces
  // ordinary child widgets and all hides.
  if (visible && popupView.surface->windowType() == Qt::ToolTip) {
    detail::notifyAccessibilityEvent(popupView.surface, QAccessible::ObjectShow);
  }
  emit q_ptr->visibleChanged(visible);
}

void AdTooltipPrivate::prepareApplicationPresentation(QWidget* anchor) {
  if (!applicationSurfaces) {
    applicationSurfaces = std::make_unique<ApplicationSurfaces>();
    // Application tips end on placement failure. Manual tips keep their request
    // so a temporarily clipped anchor can return to view.
    connect(controller, &detail::OverlayPopupController::popupPlacementRejected, q_ptr,
            &AdTooltip::presentationRejected);
  } else if (logicalVisible()) {
    auto* guard = AdPopupSurfaceGuard::forScope(detail::resolvePopupScopeWindow(anchor));
    if (applicationSurfaces->activeGuard != guard) q_ptr->hide();
  }
}

void AdTooltipPrivate::bindApplicationSurface(QWidget* scope) {
  if (!applicationSurfaces || applicationSurfaces->activeGuard) return;
  auto* guard = AdPopupSurfaceGuard::forScope(scope);
  if (!guard) return;
  applicationSurfaces->activeGuard = guard;
  if (applicationSurfaces->hidden.contains(guard)) {
    popupView = applicationSurfaces->hidden.take(guard);
    return;
  }
  // Use the guard as an identity only. QObject has already cleared weak
  // references by the time destroyed() runs.
  connect(guard, &QObject::destroyed, this, [this, guard] {
    if (applicationSurfaces->activeGuard == guard) {
      applicationSurfaces->activeGuard = nullptr;
      q_ptr->clearPresentation();
    } else {
      applicationSurfaces->hidden.take(guard).releaseSurface(this);
    }
  });
}

void AdTooltipPrivate::releasePopupSurface() {
  clearTransientOwner();
  if (applicationSurfaces && applicationSurfaces->activeGuard && !logicalVisible()) {
    applicationSurfaces->hidden.insert(applicationSurfaces->activeGuard,
                                       std::exchange(popupView, {}));
    applicationSurfaces->activeGuard = nullptr;
  } else {
    popupView.releaseSurface(this);
  }
  if (controller) controller->popupSurfaceChanged();
  syncActualVisible();
}

void AdTooltipPrivate::syncPopupContent() { popupView.syncContent(text, accessibleText()); }

AdTooltip::SemanticStyles AdTooltipPrivate::effectiveSemanticStyles(bool showArrow) const {
  if (!semanticStyleResolver) {
    return semanticStyles;
  }

  AdTooltip::StyleContext context;
  context.placement = placement;
  context.triggers = triggers;
  context.visible = logicalVisible();
  context.enabled = !isEffectivelyDisabled();
  context.arrowVisible = showArrow;
  return mergeSemanticStyles(semanticStyles, semanticStyleResolver(context));
}

detail::TooltipVariant AdTooltipPrivate::variant() const {
  if (!shortcutText.isEmpty()) return detail::TooltipVariant::Shortcut;
  return scopeObserver.inToolbar() ? detail::TooltipVariant::Toolbar
                                   : detail::TooltipVariant::Standard;
}

void AdTooltipPrivate::syncArrowVisibility() {
  const bool next = popupArrowVisible();
  if (std::exchange(lastNotifiedArrowVisible, next) != next) emit q_ptr->arrowVisibleChanged(next);
}

void AdTooltipPrivate::updateStyle() {
  const QPointer<QWidget> anchor = resolvedAnchorWidget();
  const bool arrow = popupArrowVisible();
  detail::TooltipStyleInput input;
  input.variant = variant();
  input.disabled = isEffectivelyDisabled();
  input.rightToLeft = anchor && anchor->isRightToLeft();
  input.baseFont = effectiveBaseFont();
  input.componentTokens = componentTokens;
  input.semanticStyles = effectiveSemanticStyles(arrow);

  const auto theme = anchor ? adqt::theme::ThemeManager::instance().resolve(anchor, anchor)
                            : adqt::theme::makeResolvedTheme(adqt::theme::defaultThemeConfig());
  visualStyle = detail::resolveTooltipVisualStyle(input, theme);
  auto* surface = static_cast<detail::OverlayPopupSurface*>(popupView.surface.data());
  if (!surface) return;

  const auto& metrics = visualStyle.metrics;
  detail::OverlayPopupSurfaceStyle surfaceStyle;
  surfaceStyle.background = visualStyle.surfaceBackground;
  surfaceStyle.borderColor = visualStyle.surfaceBorderColor;
  surfaceStyle.arrowBackground = visualStyle.arrowBackground;
  surfaceStyle.arrowBorderColor = visualStyle.arrowBorderColor;
  surfaceStyle.metrics = {metrics.borderRadius, metrics.borderWidth, metrics.arrowSize};
  surface->setSurfaceStyle(surfaceStyle);
  surface->setArrowVisible(arrow);
  if (anchor) surface->setLayoutDirection(anchor->layoutDirection());
  surface->setPlacement(toOverlayPlacement(placement));

  const bool edgeAligned = placement == AdTooltip::Placement::TopLeft ||
                           placement == AdTooltip::Placement::TopRight ||
                           placement == AdTooltip::Placement::BottomLeft ||
                           placement == AdTooltip::Placement::BottomRight;
  const int radius = metrics.borderRadius;
  const int edgeSpace = edgeAligned ? arrowOffsetHorizontalForRadius(radius) : radius;
  const int arrowWidth = arrow ? 2 * metrics.arrowSize : 0;
  popupView.layoutContent(text, shortcutText, visualStyle, radius + edgeSpace + arrowWidth);
  if (controller) controller->invalidatePopupGeometry();
}

void AdTooltipPrivate::syncAccessibleState() {
  detail::syncDerivedAccessibleDescription(targetWidget, accessibleText());
}

void AdTooltipPrivate::refreshVisiblePopup() {
  if (controller && controller->popupVisible()) {
    controller->refreshVisiblePopup();
  }
}

void AdTooltipPrivate::syncControllerConfiguration() {
  if (!controller) {
    return;
  }
  controller->setTriggerModes(toOverlayTriggers(triggers));
  controller->setVisibilityMode(toControllerActivationMode(activationMode));
  controller->setDisabled(isEffectivelyDisabled());
  controller->setMouseEnterDelayMs(hoverOpenDelayMs);
  controller->setMouseLeaveDelayMs(hoverCloseDelayMs);
  controller->anchorWidgetChanged();
}

void AdTooltipPrivate::refreshDefaultHoverOpenDelay(bool emitSignal) {
  if (hoverOpenDelayExplicit) {
    return;
  }
  const int delay = tooltipWakeUpDelay(resolvedAnchorWidget());
  if (hoverOpenDelayMs == delay) {
    return;
  }
  hoverOpenDelayMs = delay;
  if (controller) {
    controller->setMouseEnterDelayMs(hoverOpenDelayMs);
  }
  if (emitSignal) {
    emit q_ptr->hoverOpenDelayMsChanged(hoverOpenDelayMs);
  }
}

void AdTooltipPrivate::refreshObservedWidgets() {
  scopeObserver.setTrigger(popupTriggerWidget());
  QSet<QObject*> nextWidgets;
  if (targetWidget) {
    nextWidgets.insert(targetWidget);
  }
  if (anchorWidgetOverride) {
    nextWidgets.insert(anchorWidgetOverride);
  }

  for (auto it = observedWidgetDestroyedConnections.begin();
       it != observedWidgetDestroyedConnections.end();) {
    QObject* object = it.key();
    if (!object || !nextWidgets.contains(object)) {
      if (object) {
        object->removeEventFilter(this);
      }
      disconnect(it.value());
      it = observedWidgetDestroyedConnections.erase(it);
    } else {
      ++it;
    }
  }

  for (QObject* object : nextWidgets) {
    if (!object || observedWidgetDestroyedConnections.contains(object)) {
      continue;
    }
    object->installEventFilter(this);
    observedWidgetDestroyedConnections.insert(
        object, connect(object, &QObject::destroyed, this,
                        &AdTooltipPrivate::handleObservedWidgetDestroyed));
  }
}

void AdTooltipPrivate::clearObservedWidgets() {
  for (auto it = observedWidgetDestroyedConnections.begin();
       it != observedWidgetDestroyedConnections.end(); ++it) {
    if (QObject* object = it.key()) {
      object->removeEventFilter(this);
    }
    disconnect(it.value());
  }
  observedWidgetDestroyedConnections.clear();
}

void AdTooltipPrivate::handleObservedWidgetDestroyed(QObject* object) {
  const QWidget* previousResolvedAnchor = resolvedAnchorWidget();
  const bool anchorChanged = previousResolvedAnchor && previousResolvedAnchor == object;

  if (object == targetWidget) {
    detail::clearDerivedAccessibleDescription(targetWidget);
    targetWidget.clear();
    if (triggerRect.has_value()) {
      triggerRect.reset();
      emit q_ptr->triggerRectChanged();
    }
    emit q_ptr->targetWidgetChanged(nullptr);
  }
  if (object == anchorWidgetOverride) {
    anchorWidgetOverride.clear();
    emit q_ptr->anchorWidgetChanged(nullptr);
  }

  auto it = observedWidgetDestroyedConnections.find(object);
  if (it != observedWidgetDestroyedConnections.end()) {
    disconnect(it.value());
    observedWidgetDestroyedConnections.erase(it);
  }

  if (anchorChanged && anchorRect.has_value()) {
    anchorRect.reset();
    emit q_ptr->anchorRectChanged();
  }

  scopeObserver.setTrigger(popupTriggerWidget());
  syncControllerConfiguration();
  syncAccessibleState();
  ensureClosedWhenUnavailable();
  updateStyle();
  applyInitiallyVisibleIfNeeded();
  refreshVisiblePopup();
  syncActualVisible();
  syncArrowVisibility();
}

void AdTooltipPrivate::ensureClosedWhenUnavailable() {
  if (controller && controller->popupVisible() && !canShowByState()) {
    controller->setPopupVisible(false);
  }
}

void AdTooltipPrivate::applyInitiallyVisibleIfNeeded() {
  if (!controller || initiallyVisibleApplied || explicitVisibleSet || !initiallyVisible ||
      activationMode == AdTooltip::ActivationMode::Manual || !canShowByState()) {
    return;
  }
  initiallyVisibleApplied = true;
  controller->setPopupVisible(true);
}

void AdTooltipPrivate::captureTopLevelTransientAnchor() {
  topLevelTransientAnchorSnapshot.reset();
  if (layerMode != AdTooltip::LayerMode::TopLevelTransient) {
    return;
  }

  QWidget* coordinateWidget = resolvedAnchorWidget();
  if (!coordinateWidget || !coordinateWidget->isVisible()) {
    return;
  }

  const QRect localRect = anchorRect.value_or(coordinateWidget->rect());
  if (!localRect.isValid()) {
    return;
  }
  const auto snapshot = detail::PopupWidgetRect{coordinateWidget, localRect}.visible().onScreen();
  // A clipped anchor has no placement to capture. Leave it uncaptured so a
  // subsequent layout can place the tooltip when the anchor becomes visible.
  if (snapshot.screen && snapshot.rect.isValid()) {
    topLevelTransientAnchorSnapshot = snapshot;
  }
}

void AdTooltipPrivate::syncTransientOwner() {
  if (layerMode != AdTooltip::LayerMode::TopLevelTransient || !popupView.surface) {
    return;
  }

  QWidget* anchor = resolvedAnchorWidget();
  QWidget* ownerWidget = anchor ? anchor->window() : nullptr;
  if (!ownerWidget || ownerWidget == popupView.surface) {
    return;
  }

  ownerWidget->winId();
  popupView.surface->winId();
  QWindow* ownerWindow = ownerWidget->windowHandle();
  QWindow* tooltipWindow = popupView.surface->windowHandle();
  if (!ownerWindow || !tooltipWindow) {
    return;
  }

  if (tooltipWindow->transientParent() != ownerWindow) {
    tooltipWindow->setTransientParent(ownerWindow);
  }

#if defined(Q_OS_WIN) || defined(_WIN32)
  const HWND tooltipHwnd = hwndFromWId(popupView.surface->winId());
  const HWND ownerHwnd = hwndFromWId(ownerWidget->winId());
  if (tooltipHwnd && ownerHwnd) {
    if (GetWindow(tooltipHwnd, GW_OWNER) != ownerHwnd) {
      SetWindowLongPtr(tooltipHwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(ownerHwnd));
    }
    SetWindowPos(tooltipHwnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
  }
#endif
}

void AdTooltipPrivate::clearTransientOwner() {
  if (!popupView.surface ||
      !popupView.surface->property("adqt.tooltip.topLevelTransient").toBool()) {
    return;
  }

  if (QWindow* tooltipWindow = popupView.surface->windowHandle()) {
    tooltipWindow->setTransientParent(nullptr);
  }

#if defined(Q_OS_WIN) || defined(_WIN32)
  const HWND tooltipHwnd = hwndFromWId(popupView.surface->effectiveWinId());
  if (tooltipHwnd && GetWindow(tooltipHwnd, GW_OWNER)) {
    SetWindowLongPtr(tooltipHwnd, GWLP_HWNDPARENT, 0);
  }
#endif
}

void AdTooltipPrivate::handleControllerPopupVisibleChanged(bool value) {
  if (value) return;
  if (popupView.surface) updateStyle();
  topLevelTransientAnchorSnapshot.reset();
  clearTransientOwner();
  syncActualVisible();
}

QObject* AdTooltipPrivate::popupOwnerObject() const { return q_ptr; }

QWidget* AdTooltipPrivate::popupTriggerWidget() const {
  if (targetWidget) {
    return targetWidget;
  }
  return resolvedAnchorWidget();
}

QWidget* AdTooltipPrivate::popupAnchorWidget() const { return resolvedAnchorWidget(); }

QWidget* AdTooltipPrivate::popupScopeWindow() const {
  return detail::resolvePopupScopeWindow(scopeWidget());
}

QWidget* AdTooltipPrivate::popupSurfaceWidget() const { return popupView.surface; }

QWidget* AdTooltipPrivate::popupEnsureSurface() {
  const auto* previous = popupView.surface.data();
  QWidget* scope = popupScopeWindow();
  // A guard can also be installed while an ordinary tooltip is already open.
  bindApplicationSurface(scope);
  popupView.ensureSurface(this, scope);
  if (previous != popupView.surface && controller) controller->popupSurfaceChanged();
  return popupView.surface;
}

void AdTooltipPrivate::popupPrepareToShow() {
  if (!topLevelTransientAnchorSnapshot.has_value()) {
    captureTopLevelTransientAnchor();
  }
  syncTransientOwner();
  syncPopupContent();
  updateStyle();
}

bool AdTooltipPrivate::popupHasContent() const { return hasRenderableContent(); }

bool AdTooltipPrivate::popupAcceptsGeometry(const QRect& anchor, const QSize& size,
                                            const QRect& bounds) const {
  if (!targetWidget ||
      !targetWidget->property(detail::kPopupTriggerTooltipEnabledProperty).toBool()) {
    return true;
  }
  // Group trigger tips stay below the button or remain hidden; never flip or
  // clamp them upward into the trigger or its popover.
  return placement == AdTooltip::Placement::Bottom &&
         anchor.bottom() + std::max(0, popupOffset()) + size.height() <= bounds.bottom();
}

std::optional<QRect> AdTooltipPrivate::popupTriggerLocalRect() const { return triggerRect; }

std::optional<QRect> AdTooltipPrivate::popupAnchorLocalRect() const { return anchorRect; }

std::optional<detail::PopupScreenRect> AdTooltipPrivate::popupAnchorScreenSnapshot() const {
  return layerMode == AdTooltip::LayerMode::TopLevelTransient ? topLevelTransientAnchorSnapshot
                                                              : std::nullopt;
}

detail::OverlayPopupPlacement AdTooltipPrivate::popupPlacement() const {
  return toOverlayPlacement(placement);
}

AdPopupLayerMode AdTooltipPrivate::popupLayerMode() const {
  return layerMode == AdTooltip::LayerMode::TopLevelTransient ? AdPopupLayerMode::QtTool
                                                              : AdPopupLayerMode::InWindow;
}

bool AdTooltipPrivate::popupAutoAdjustOverflow() const { return autoAdjustOverflow; }

bool AdTooltipPrivate::popupArrowVisible() const {
  return arrowVisible.value_or(variant() == detail::TooltipVariant::Standard);
}

bool AdTooltipPrivate::popupArrowPointAtCenter() const { return arrowPointAtCenter; }

int AdTooltipPrivate::popupOffset() const { return visualStyle.metrics.popupOffset; }

int AdTooltipPrivate::popupArrowOffsetHorizontal() const {
  return arrowOffsetHorizontalForRadius(visualStyle.metrics.borderRadius);
}

int AdTooltipPrivate::popupArrowOffsetVertical() const {
  return arrowOffsetVerticalForRadius(visualStyle.metrics.borderRadius);
}

void AdTooltipPrivate::popupApplyResolvedPlacement(detail::OverlayPopupPlacement placementValue,
                                                   qreal arrowCenterCoord) {
  auto* surface = static_cast<detail::OverlayPopupSurface*>(popupView.surface.data());
  if (!surface) {
    return;
  }
  surface->setPlacement(placementValue);
  surface->setArrowCenter(arrowCenterCoord);
}

bool AdTooltipPrivate::popupReleaseOnHide() const {
  return popupLifetime == AdTooltip::PopupLifetime::RecreateOnOpen;
}

void AdTooltipPrivate::popupReleaseSurface() { releasePopupSurface(); }

AdTooltip::AdTooltip(QObject* parent) : QObject(parent), d_ptr(new AdTooltipPrivate(this)) {}

AdTooltip::~AdTooltip() = default;

void AdTooltip::installApplicationTooltips() { detail::installQtTooltipBridge(); }

void AdTooltip::useToolbarStyle(QWidget* root) {
  if (root) detail::TooltipScopes::instance().addToolbar(root);
}

void AdTooltip::showText(QWidget* target, const QString& text, int displayTimeMs) {
  detail::showQtTooltip(target, text, displayTimeMs);
}

QString AdTooltip::Content::displayText() const {
  return text.isEmpty() || shortcut.trimmed().isEmpty()
             ? text
             : QStringLiteral("%1 (%2)").arg(text, shortcut);
}

void AdTooltip::setWidgetContent(QWidget* target, const Content& content) {
  if (!target) return;
  const QString label = content.displayText();
  const QVariant badge =
      content.shortcut.trimmed().isEmpty() ? QVariant{} : QVariant::fromValue(content);
  // QWidget sends ToolTipChange even for an equal string. A badge can also be
  // replaced by identical plain text, so compare both parts of the presentation.
  if (target->toolTip() == label && target->property(kShortcutContentProperty) == badge) return;
  target->setProperty(kShortcutContentProperty, badge);
  target->setToolTip(label);
}

AdTooltip::Content AdTooltip::widgetContent(const QWidget* target) {
  if (!target) return {};
  const auto content = target->property(kShortcutContentProperty).value<Content>();
  // A later setToolTip() may have replaced the hint with a status or error.
  return content.displayText() == target->toolTip() ? content : Content{target->toolTip(), {}};
}

void AdTooltip::resetSyncPopupGeometryCountersForTesting() {
  detail::OverlayPopupController::resetSyncPopupGeometryCountersForTesting();
}

qint64 AdTooltip::syncPopupGeometryCallCountForTesting() {
  return detail::OverlayPopupController::syncPopupGeometryCallCountForTesting();
}

qint64 AdTooltip::syncPopupGeometryShortCircuitCountForTesting() {
  return detail::OverlayPopupController::syncPopupGeometryShortCircuitCountForTesting();
}

AdTooltip::Placement AdTooltip::placement() const {
  Q_D(const AdTooltip);
  return d->placement;
}

void AdTooltip::setPlacement(Placement value) {
  Q_D(AdTooltip);
  if (d->placement == value) {
    return;
  }
  d->placement = value;
  emit placementChanged(d->placement);
  d->updateStyle();
  d->refreshVisiblePopup();
}

AdTooltip::Triggers AdTooltip::triggers() const {
  Q_D(const AdTooltip);
  return d->triggers;
}

void AdTooltip::setTriggers(Triggers value) {
  Q_D(AdTooltip);
  if (d->triggers == value) {
    return;
  }
  d->triggers = value;
  if (d->controller) {
    d->controller->setTriggerModes(toOverlayTriggers(d->triggers));
  }
  emit triggersChanged(d->triggers);
}

bool AdTooltip::isVisible() const {
  Q_D(const AdTooltip);
  return d->visible;
}

bool AdTooltip::hasActivePresentation() const {
  Q_D(const AdTooltip);
  return d->logicalVisible();
}

void AdTooltip::setVisible(bool value) {
  Q_D(AdTooltip);
  if (!d->controller) {
    return;
  }
  d->explicitVisibleSet = true;
  if (value && !d->canShowByState()) {
    d->controller->setPopupVisible(false);
    d->syncActualVisible();
    return;
  }
  d->controller->setPopupVisible(value);
  d->syncActualVisible();
}

void AdTooltip::show() { setVisible(true); }

void AdTooltip::hide() { setVisible(false); }

void AdTooltip::toggle() {
  Q_D(AdTooltip);
  setVisible(!d->logicalVisible());
}

AdTooltip::ActivationMode AdTooltip::activationMode() const {
  Q_D(const AdTooltip);
  return d->activationMode;
}

void AdTooltip::setActivationMode(ActivationMode value) {
  Q_D(AdTooltip);
  if (d->activationMode == value) {
    return;
  }
  d->activationMode = value;
  if (d->controller) {
    d->controller->setVisibilityMode(toControllerActivationMode(d->activationMode));
  }
  emit activationModeChanged(d->activationMode);
  d->applyInitiallyVisibleIfNeeded();
}

AdTooltip::PopupLifetime AdTooltip::popupLifetime() const {
  Q_D(const AdTooltip);
  return d->popupLifetime;
}

void AdTooltip::setPopupLifetime(PopupLifetime value) {
  Q_D(AdTooltip);
  if (d->popupLifetime == value) {
    return;
  }
  d->popupLifetime = value;
  emit popupLifetimeChanged(d->popupLifetime);
  if (!d->logicalVisible() && d->popupLifetime == PopupLifetime::RecreateOnOpen) {
    d->releasePopupSurface();
  }
}

AdTooltip::LayerMode AdTooltip::layerMode() const {
  Q_D(const AdTooltip);
  return d->layerMode;
}

void AdTooltip::setLayerMode(LayerMode value) {
  Q_D(AdTooltip);
  if (d->layerMode == value) {
    return;
  }

  const bool wasVisible = d->logicalVisible();
  d->layerMode = value;
  d->topLevelTransientAnchorSnapshot.reset();
  d->releasePopupSurface();
  emit layerModeChanged(d->layerMode);
  if (wasVisible) {
    d->refreshVisiblePopup();
  }
}

bool AdTooltip::initiallyVisible() const {
  Q_D(const AdTooltip);
  return d->initiallyVisible;
}

void AdTooltip::setInitiallyVisible(bool value) {
  Q_D(AdTooltip);
  if (d->initiallyVisible == value) {
    return;
  }
  d->initiallyVisible = value;
  if (d->initiallyVisible) {
    d->initiallyVisibleApplied = false;
  }
  emit initiallyVisibleChanged(d->initiallyVisible);
  d->applyInitiallyVisibleIfNeeded();
}

bool AdTooltip::autoAdjustOverflow() const {
  Q_D(const AdTooltip);
  return d->autoAdjustOverflow;
}

void AdTooltip::setAutoAdjustOverflow(bool value) {
  Q_D(AdTooltip);
  if (d->autoAdjustOverflow == value) {
    return;
  }
  d->autoAdjustOverflow = value;
  emit autoAdjustOverflowChanged(d->autoAdjustOverflow);
  d->refreshVisiblePopup();
}

bool AdTooltip::arrowVisible() const {
  Q_D(const AdTooltip);
  return d->popupArrowVisible();
}

void AdTooltip::setArrowVisible(bool value) {
  Q_D(AdTooltip);
  const bool previous = arrowVisible();
  d->arrowVisible = value;
  if (previous == value) return;
  d->syncArrowVisibility();
  d->updateStyle();
  d->refreshVisiblePopup();
}

bool AdTooltip::arrowPointAtCenter() const {
  Q_D(const AdTooltip);
  return d->arrowPointAtCenter;
}

void AdTooltip::setArrowPointAtCenter(bool value) {
  Q_D(AdTooltip);
  if (d->arrowPointAtCenter == value) {
    return;
  }
  d->arrowPointAtCenter = value;
  emit arrowPointAtCenterChanged(d->arrowPointAtCenter);
  d->refreshVisiblePopup();
}

int AdTooltip::hoverOpenDelayMs() const {
  Q_D(const AdTooltip);
  return d->hoverOpenDelayMs;
}

void AdTooltip::setHoverOpenDelayMs(int value) {
  Q_D(AdTooltip);
  const int normalized = std::max(0, value);
  d->hoverOpenDelayExplicit = true;
  if (d->hoverOpenDelayMs == normalized) {
    return;
  }
  d->hoverOpenDelayMs = normalized;
  if (d->controller) {
    d->controller->setMouseEnterDelayMs(d->hoverOpenDelayMs);
  }
  emit hoverOpenDelayMsChanged(d->hoverOpenDelayMs);
}

int AdTooltip::hoverCloseDelayMs() const {
  Q_D(const AdTooltip);
  return d->hoverCloseDelayMs;
}

void AdTooltip::setHoverCloseDelayMs(int value) {
  Q_D(AdTooltip);
  const int normalized = std::max(0, value);
  if (d->hoverCloseDelayMs == normalized) {
    return;
  }
  d->hoverCloseDelayMs = normalized;
  if (d->controller) {
    d->controller->setMouseLeaveDelayMs(d->hoverCloseDelayMs);
  }
  emit hoverCloseDelayMsChanged(d->hoverCloseDelayMs);
}

bool AdTooltip::isEnabled() const {
  Q_D(const AdTooltip);
  return d->enabled;
}

void AdTooltip::setEnabled(bool value) {
  Q_D(AdTooltip);
  if (d->enabled == value) {
    return;
  }
  d->enabled = value;
  emit enabledChanged(d->enabled);
  d->syncControllerConfiguration();
  d->syncAccessibleState();
  d->ensureClosedWhenUnavailable();
  d->updateStyle();
  d->applyInitiallyVisibleIfNeeded();
  d->refreshVisiblePopup();
  d->syncActualVisible();
}

QString AdTooltip::text() const {
  Q_D(const AdTooltip);
  return d->text;
}

void AdTooltip::setText(const QString& value) { setContent({value, shortcutText()}); }

QString AdTooltip::shortcutText() const {
  Q_D(const AdTooltip);
  return d->shortcutText;
}

void AdTooltip::setShortcutText(const QString& value) { setContent({text(), value}); }

AdTooltipPrivate::Presentation AdTooltipPrivate::presentation() const {
  return {targetWidget, anchorWidgetOverride, anchorRect, {text, shortcutText}, autoAdjustOverflow};
}

void AdTooltipPrivate::applyPresentation(const Presentation& next) {
  const bool targetChanged = targetWidget != next.target;
  const bool anchorChanged = anchorWidgetOverride != next.anchor;
  const bool rectChanged = anchorRect != next.anchorRect;
  const bool clearTriggerRect = targetChanged && triggerRect.has_value();
  const bool titleChanged = text != next.content.text;
  const QString shortcut = next.content.shortcut.trimmed();
  const bool keysChanged = shortcutText != shortcut;
  const bool overflowChanged = autoAdjustOverflow != next.autoAdjustOverflow;

  // Install every field before notifying observers or measuring the popup. A warm
  // switch can change the owner, position, arrow and shortcut in the same frame.
  if (targetChanged) {
    clearTooltipManager(targetWidget, q_ptr);
    detail::clearDerivedAccessibleDescription(targetWidget);
    targetWidget = next.target;
    triggerRect.reset();
  }
  anchorWidgetOverride = next.anchor;
  anchorRect = next.anchorRect;
  text = next.content.text;
  shortcutText = shortcut;
  autoAdjustOverflow = next.autoAdjustOverflow;
  if (targetChanged || anchorChanged) {
    if (targetChanged) setTooltipManager(targetWidget, q_ptr);
    refreshObservedWidgets();
    refreshDefaultHoverOpenDelay(true);
    syncControllerConfiguration();
  }
  if (targetChanged || titleChanged || keysChanged) syncAccessibleState();

  if (clearTriggerRect) emit q_ptr->triggerRectChanged();
  if (targetChanged) emit q_ptr->targetWidgetChanged(targetWidget);
  if (anchorChanged) emit q_ptr->anchorWidgetChanged(anchorWidgetOverride);
  if (rectChanged) emit q_ptr->anchorRectChanged();
  if (titleChanged) emit q_ptr->textChanged(text);
  if (keysChanged) emit q_ptr->shortcutTextChanged(shortcutText);
  syncArrowVisibility();
  if (overflowChanged) emit q_ptr->autoAdjustOverflowChanged(autoAdjustOverflow);
}

void AdTooltipPrivate::refreshPresentation() {
  ensureClosedWhenUnavailable();
  applyInitiallyVisibleIfNeeded();
  refreshVisiblePopup();
  syncActualVisible();
}

void AdTooltip::present(QWidget* target, QWidget* anchor, const QRect& rect,
                        const Content& content) {
  Q_D(AdTooltip);
  const AdTooltipPrivate::Presentation next{
      target, anchor, rect, content,
      !target->property(detail::kPopupTriggerTooltipEnabledProperty).toBool()};
  // Switching guards can synchronously hide the previous window and dispatch
  // user callbacks. Keep weak references across that transition.
  d->prepareApplicationPresentation(anchor);
  if (!next.target || !next.anchor) return;
  d->applyPresentation(next);
  d->captureTopLevelTransientAnchor();
  show();
}

void AdTooltip::clearPresentation() {
  Q_D(AdTooltip);
  hide();
  d->applyPresentation({});
}

void AdTooltip::setContent(const Content& content) {
  Q_D(AdTooltip);
  if (d->text == content.text && d->shortcutText == content.shortcut.trimmed()) return;
  auto next = d->presentation();
  next.content = content;
  d->applyPresentation(next);
  if (d->controller) d->controller->popupContentChanged(true);
  d->refreshPresentation();
}

QWidget* AdTooltip::targetWidget() const {
  Q_D(const AdTooltip);
  return d->targetWidget;
}

void AdTooltipPrivate::updateWidgets(QWidget* target, QWidget* anchor) {
  if (targetWidget == target && anchorWidgetOverride == anchor) return;
  auto next = presentation();
  next.target = target;
  next.anchor = anchor;
  const bool anchorChanged = resolvedAnchorWidget() != resolveAnchor(target, anchor);
  if (anchorChanged) next.anchorRect.reset();
  applyPresentation(next);
  if (logicalVisible()) {
    captureTopLevelTransientAnchor();
    // Direct property changes reuse the surface without calling show(). Update
    // its interaction owner when it moves to a different anchor.
    if (anchorChanged) controller->popupSurfaceChanged();
  }
  refreshPresentation();
}

void AdTooltip::setTargetWidget(QWidget* widget) {
  Q_D(AdTooltip);
  d->updateWidgets(widget, d->anchorWidgetOverride);
}

QWidget* AdTooltip::anchorWidget() const {
  Q_D(const AdTooltip);
  return d->anchorWidgetOverride;
}

void AdTooltip::setAnchorWidget(QWidget* widget) {
  Q_D(AdTooltip);
  d->updateWidgets(d->targetWidget, widget);
}

bool AdTooltip::hasTriggerRect() const {
  Q_D(const AdTooltip);
  return d->triggerRect.has_value();
}

QRect AdTooltip::triggerRect() const {
  Q_D(const AdTooltip);
  return d->triggerRect.value_or(QRect());
}

void AdTooltip::setTriggerRect(const QRect& rect) {
  Q_D(AdTooltip);
  if (!rect.isValid()) {
    clearTriggerRect();
    return;
  }
  if (d->triggerRect == rect) {
    return;
  }

  d->triggerRect = rect;
  emit triggerRectChanged();
  d->syncControllerConfiguration();
}

void AdTooltip::clearTriggerRect() {
  Q_D(AdTooltip);
  if (!d->triggerRect.has_value()) {
    return;
  }
  d->triggerRect.reset();
  emit triggerRectChanged();
  d->syncControllerConfiguration();
}

bool AdTooltip::hasAnchorRect() const {
  Q_D(const AdTooltip);
  return d->anchorRect.has_value();
}

QRect AdTooltip::anchorRect() const {
  Q_D(const AdTooltip);
  return d->anchorRect.value_or(QRect());
}

void AdTooltip::setAnchorRect(const QRect& rect) {
  Q_D(AdTooltip);
  if (!rect.isValid()) {
    clearAnchorRect();
    return;
  }
  if (d->anchorRect == rect) {
    if (d->layerMode == LayerMode::TopLevelTransient && d->logicalVisible()) {
      const auto previousSnapshot = d->topLevelTransientAnchorSnapshot;
      d->captureTopLevelTransientAnchor();
      if (d->topLevelTransientAnchorSnapshot != previousSnapshot) {
        d->refreshVisiblePopup();
      }
    }
    return;
  }

  d->anchorRect = rect;
  emit anchorRectChanged();
  if (d->logicalVisible()) {
    d->captureTopLevelTransientAnchor();
  }
  d->refreshVisiblePopup();
}

void AdTooltip::clearAnchorRect() {
  Q_D(AdTooltip);
  if (!d->anchorRect.has_value()) {
    return;
  }
  d->anchorRect.reset();
  emit anchorRectChanged();
  if (d->logicalVisible()) {
    d->captureTopLevelTransientAnchor();
  }
  d->refreshVisiblePopup();
}

AdTooltip::ComponentTokens AdTooltip::componentTokens() const {
  Q_D(const AdTooltip);
  return d->componentTokens;
}

void AdTooltip::setComponentTokens(const ComponentTokens& tokens) {
  Q_D(AdTooltip);
  d->componentTokens = tokens;
  emit componentTokensChanged();
  d->updateStyle();
  d->refreshVisiblePopup();
}

void AdTooltip::resetComponentTokens() {
  Q_D(AdTooltip);
  d->componentTokens = ComponentTokens{};
  emit componentTokensChanged();
  d->updateStyle();
  d->refreshVisiblePopup();
}

AdTooltip::SemanticStyles AdTooltip::semanticStyles() const {
  Q_D(const AdTooltip);
  return d->semanticStyles;
}

void AdTooltip::setSemanticStyles(const SemanticStyles& styles) {
  Q_D(AdTooltip);
  d->semanticStyles = styles;
  emit semanticStylesChanged();
  d->updateStyle();
  d->refreshVisiblePopup();
}

void AdTooltip::setSemanticStyleResolver(SemanticStyleResolver resolver) {
  Q_D(AdTooltip);
  d->semanticStyleResolver = std::move(resolver);
  emit semanticStylesChanged();
  d->updateStyle();
  d->refreshVisiblePopup();
}

}  // namespace adqt::widgets
