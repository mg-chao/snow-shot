#include "snow_shot/presentation/components/historyentrycard.h"

#include "snow_shot/presentation/components/historypagecommon.h"
#include "snow_shot/presentation/styles/mainwindowcomponenttoken.h"

#include "widgets/button.h"
#include "widgets/checkbox.h"
#include "widgets/detail/button_rendering.h"
#include <QBoxLayout>
#include <QEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>

namespace snow_shot::presentation::components {

namespace {
constexpr int kHorizontalPadding = 18;
constexpr int kVerticalPadding = 16;
} // namespace

HistoryEntryCard::HistoryEntryCard(QWidget* parent) : HistoryEntryDragFrame(parent) {
    setFrameShape(QFrame::NoFrame);
    setCursor(Qt::PointingHandCursor);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
    m_layout = new QBoxLayout(QBoxLayout::LeftToRight, this);
    m_layout->setContentsMargins(kHorizontalPadding, kVerticalPadding, kHorizontalPadding,
                                 kVerticalPadding);
    m_layout->setSpacing(18);

    m_details = new QWidget(this);
    // Keep the preview column aligned across pages with different action labels.
    m_details->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto* detailsLayout = new QVBoxLayout(m_details);
    detailsLayout->setContentsMargins(0, 0, 0, 0);
    detailsLayout->setSpacing(9);
    m_titleRow = new QHBoxLayout;
    m_titleRow->setContentsMargins(0, 0, 0, 0);
    m_titleRow->setSpacing(8);
    m_selectionCheckbox = new adqt::widgets::AdCheckbox(m_details);
    m_titleRow->addWidget(m_selectionCheckbox, 0, Qt::AlignVCenter);
    m_titleRow->addStretch(1);
    detailsLayout->addLayout(m_titleRow);
    m_sourceLabel = new QLabel(m_details);
    detailsLayout->addWidget(m_sourceLabel, 0, Qt::AlignLeft);
    m_summaryLabel = new QLabel(m_details);
    detailsLayout->addWidget(m_summaryLabel);
    m_metadataLabel = new QLabel(m_details);
    detailsLayout->addWidget(m_metadataLabel);
    for (auto* label : {m_sourceLabel, m_summaryLabel, m_metadataLabel})
        label->setAttribute(Qt::WA_TransparentForMouseEvents);
    detailsLayout->addStretch(1);

    m_actions = new QHBoxLayout;
    m_actions->setContentsMargins(0, 0, 0, 0);
    m_actions->setSpacing(6);
    m_actions->addStretch(1);
    detailsLayout->addLayout(m_actions);
    m_layout->addWidget(m_details, 1);
    if (parent != nullptr) {
        parent->installEventFilter(this);
    }
}

adqt::widgets::AdCheckbox* HistoryEntryCard::selectionCheckbox() const {
    return m_selectionCheckbox;
}

QLabel* HistoryEntryCard::sourceLabel() const {
    return m_sourceLabel;
}

QLabel* HistoryEntryCard::summaryLabel() const {
    return m_summaryLabel;
}

QLabel* HistoryEntryCard::metadataLabel() const {
    return m_metadataLabel;
}

QWidget* HistoryEntryCard::detailsWidget() const {
    return m_details;
}

int HistoryEntryCard::minimumHeightForWidth(int availableWidth) {
    return kPreviewHeight +
           (availableWidth >= history_page::kWideEntryBreakpoint ? 2 * kVerticalPadding : 190);
}

void HistoryEntryCard::addAction(adqt::widgets::AdButton* button) {
    m_actions->insertWidget(m_actions->count() - 1, button);
}

void HistoryEntryCard::setPreviewWidget(QWidget* preview) {
    m_preview = preview;
    m_layout->addWidget(preview, 0, Qt::AlignCenter);
    updateResponsiveLayout();
}

void HistoryEntryCard::setTitleAction(adqt::widgets::AdButton* button) {
    m_titleAction = button;
    m_titleRow->insertWidget(1, button, 0, Qt::AlignVCenter);
}

void HistoryEntryCard::mousePressEvent(QMouseEvent* event) {
    QWidget* hit = childAt(event->position().toPoint());
    if ((!hit || hit == m_details) && beginEntryPress(*event, m_selectionCheckbox, m_titleAction)) {
        event->accept();
        return;
    }
    QFrame::mousePressEvent(event);
}

void HistoryEntryCard::applyTheme(const styles::ThemeColorScheme& scheme) {
    m_scheme = scheme;
    QPalette primary = m_selectionCheckbox->palette();
    primary.setColor(QPalette::WindowText, scheme.map.colorText);
    m_selectionCheckbox->setPalette(primary);
    QFont dateFont = m_selectionCheckbox->font();
    dateFont.setPixelSize(scheme.metricAlias.fontSizeLG);
    dateFont.setWeight(QFont::DemiBold);
    m_selectionCheckbox->setFont(dateFont);
    // Keep the timestamp row aligned with and without a small title action.
    m_selectionCheckbox->setMinimumHeight(scheme.metricAlias.controlHeightSM);
    for (QLabel* label : {m_sourceLabel, m_summaryLabel, m_metadataLabel}) {
        history_page::applyEntryDescriptionFont(label, scheme);
    }
    QPalette secondary = m_summaryLabel->palette();
    secondary.setColor(QPalette::WindowText, scheme.map.colorTextSecondary);
    m_summaryLabel->setPalette(secondary);
    QPalette tertiary = m_metadataLabel->palette();
    tertiary.setColor(QPalette::WindowText, scheme.map.colorTextTertiary);
    m_metadataLabel->setPalette(tertiary);
    updateBackgroundStyle();
}

void HistoryEntryCard::updateBackgroundStyle() {
    m_sourceLabel->setStyleSheet(
        QStringLiteral("QLabel { color: %1; background: %2; border: 1px solid %3; "
                       "border-radius: 4px; padding: 2px 7px; }")
            .arg(m_scheme.map.colorPrimaryText.name(),
                 styles::mainWindowBackgroundColor(m_sourceLabel, m_scheme.map.colorPrimaryBg)
                     .name(QColor::HexArgb),
                 m_scheme.map.colorPrimaryBorder.name()));
    update();
}

bool HistoryEntryCard::eventFilter(QObject* watched, QEvent* event) {
    // Let the details widget propagate the release to the card before resolving the click.
    if (watched == m_details && event->type() == QEvent::MouseButtonRelease)
        return false;
    if (watched == parentWidget() && event->type() == QEvent::Resize) {
        updateResponsiveLayout();
    }
    return HistoryEntryDragFrame::eventFilter(watched, event);
}

void HistoryEntryCard::resizeEvent(QResizeEvent* event) {
    QFrame::resizeEvent(event);
    updateResponsiveLayout();
}

void HistoryEntryCard::updateResponsiveLayout() {
    const int availableWidth = parentWidget() != nullptr ? parentWidget()->width() : width();
    const bool wide = availableWidth >= history_page::kWideEntryBreakpoint;
    m_layout->setDirection(wide ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom);
    setMinimumHeight(minimumHeightForWidth(availableWidth));
    if (m_preview != nullptr) {
        m_preview->setFixedSize(wide ? kPreviewWidth
                                     : std::max(220, availableWidth - 2 * kHorizontalPadding),
                                kPreviewHeight);
    }
}

void HistoryEntryCard::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event)
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    const auto border = adqt::widgets::detail::roundedWidgetBorder(
        rect(), std::max<qreal>(1.0, m_scheme.metricAlias.lineWidth),
        m_scheme.metricAlias.borderRadius, painter.deviceTransform());
    if (border.path.isEmpty())
        return;
    painter.fillPath(border.path,
                     styles::mainWindowBackgroundColor(this, m_scheme.map.colorBgContainer));
    painter.setPen(adqt::widgets::detail::makeButtonBorderPen(m_scheme.map.colorBorderSecondary,
                                                              border.width, Qt::SolidLine));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(border.path);
}

} // namespace snow_shot::presentation::components
