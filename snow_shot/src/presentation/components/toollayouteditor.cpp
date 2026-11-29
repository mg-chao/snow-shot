// SPDX-License-Identifier: GPL-3.0-or-later
#include "toollayouteditor_p.h"

#include "snow_shot/presentation/styles/mainwindowcomponenttoken.h"
#include "theme/theme_manager.h"
#include "widgets/detail/flow_layout.h"

#include <QApplication>
#include <QDrag>
#include <QDragEnterEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>
#include <utility>

namespace snow_shot::presentation::components {
SettingsLayoutUpdate::SettingsLayoutUpdate(QWidget& widget) {
    for (QLayout* layout : widget.findChildren<QLayout*>()) {
        if (layout != widget.layout() && layout->isEnabled()) {
            m_childLayouts.push_back(layout);
            layout->setEnabled(false);
        }
    }
    for (QWidget* ancestor = &widget; ancestor != nullptr; ancestor = ancestor->parentWidget()) {
        if (QLayout* layout = ancestor->layout(); layout && layout->isEnabled()) {
            m_ancestorLayouts.push_back(layout);
            layout->setEnabled(false);
        }
    }
}

SettingsLayoutUpdate::~SettingsLayoutUpdate() {
    const auto activate = [](const QPointer<QLayout>& layout) {
        if (layout) {
            layout->setEnabled(true);
            layout->activate();
        }
    };
    // Commit the children first so their size hints are ready when the parents run.
    for (auto it = m_childLayouts.crbegin(); it != m_childLayouts.crend(); ++it)
        activate(*it);
    for (const auto& layout : m_ancestorLayouts)
        activate(layout);
}

ToolLayoutDragButton::ToolLayoutDragButton(const QString& itemId, const QString& objectNamePrefix,
                                           QWidget* parent)
    : adqt::widgets::AdButton(parent), m_payload(itemId.toUtf8()) {
    setProperty(kToolbarItemProperty, itemId);
    setObjectName(QStringLiteral("%1-item-%2").arg(objectNamePrefix, itemId));
    setButtonStyle(ButtonStyle::Text);
    setAccentRole(AccentRole::Neutral);
    setCursor(Qt::OpenHandCursor);
    setFixedSize(kToolLayoutButtonSize, kToolLayoutButtonSize);
    constexpr int iconSize = 24;
    setIconSize(QSize(iconSize, iconSize));
}

void ToolLayoutDragButton::setDragPayload(const QString& mimeType, QByteArray payload) {
    m_mimeType = mimeType;
    m_payload = std::move(payload);
}

void ToolLayoutDragButton::mousePressEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton)
        m_pressPosition = event->position().toPoint();
    adqt::widgets::AdButton::mousePressEvent(event);
}

void ToolLayoutDragButton::mouseMoveEvent(QMouseEvent* event) {
    if (!(event->buttons() & Qt::LeftButton) ||
        (event->position().toPoint() - m_pressPosition).manhattanLength() <
            QApplication::startDragDistance()) {
        adqt::widgets::AdButton::mouseMoveEvent(event);
        return;
    }

    auto* mimeData = new QMimeData;
    mimeData->setData(m_mimeType, m_payload);
    auto* drag = new QDrag(this);
    drag->setMimeData(mimeData);
    const qreal dpr = devicePixelRatioF();
    QPixmap preview(qRound(width() * dpr), qRound(height() * dpr));
    preview.setDevicePixelRatio(dpr);
    preview.fill(Qt::transparent);
    render(&preview);
    drag->setPixmap(preview);
    drag->setHotSpot(m_pressPosition);
    setCursor(Qt::ClosedHandCursor);
    const QPointer<ToolLayoutDragButton> button(this);
    static_cast<void>(drag->exec(Qt::MoveAction));
    if (button)
        button->setCursor(Qt::OpenHandCursor);
}

HiddenToolDropZone::HiddenToolDropZone(DragValidator acceptsDrag, DropHandler drop,
                                       const QString& objectNamePrefix, bool wrap, QWidget* parent)
    : QFrame(parent), m_acceptsDrag(std::move(acceptsDrag)), m_drop(std::move(drop)) {
    setObjectName(QStringLiteral("%1-hidden-zone").arg(objectNamePrefix));
    setAcceptDrops(true);
    setAttribute(Qt::WA_StyledBackground, false);
    setMinimumHeight(56);

    if (wrap) {
        QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        policy.setHeightForWidth(true);
        setSizePolicy(policy);
        m_layout =
            new adqt::widgets::detail::FlowLayout(this, 0, kToolLayoutSpacing, kToolLayoutSpacing);
    } else {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_row = new QHBoxLayout(this);
        m_row->setSpacing(kToolLayoutSpacing);
        m_row->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        m_layout = m_row;
    }
    m_layout->setContentsMargins(12, 10, 12, 10);

    m_emptyLabel = new QLabel(this);
    m_emptyLabel->setObjectName(QStringLiteral("%1-hidden-empty").arg(objectNamePrefix));
    m_emptyLabel->setAlignment(Qt::AlignCenter);
    m_layout->addWidget(m_emptyLabel);
    connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged, this,
            [this] { update(); });
}

void HiddenToolDropZone::setButtons(const QVector<ToolLayoutDragButton*>& buttons) {
    releaseButtons();
    m_buttons = buttons;
    m_emptyLabel->setVisible(m_buttons.isEmpty());
    if (m_buttons.isEmpty()) {
        if (m_row)
            m_row->addWidget(m_emptyLabel, 1);
        else
            m_layout->addWidget(m_emptyLabel);
    } else {
        for (auto* button : m_buttons) {
            button->setParent(this);
            button->show();
            m_layout->addWidget(button);
        }
        if (m_row)
            m_row->addStretch(1);
    }
    updateGeometry();
    update();
}

void HiddenToolDropZone::releaseButtons() {
    while (auto* item = m_layout->takeAt(0))
        delete item;
    m_buttons.clear();
}

void HiddenToolDropZone::applyTheme(const styles::ThemeColorScheme& scheme) {
    const auto& colors = scheme.map;
    m_backgroundColor =
        colors.colorFillSecondary.isValid() ? colors.colorFillSecondary : QColor(0, 0, 0, 10);
    m_borderColor = colors.colorBorderSecondary.isValid() ? colors.colorBorderSecondary
                    : colors.colorBorder.isValid()        ? colors.colorBorder
                                                          : QColor(QStringLiteral("#D9D9D9"));
    m_accentColor =
        colors.colorPrimary.isValid() ? colors.colorPrimary : QColor(QStringLiteral("#1677FF"));
    QPalette palette = m_emptyLabel->palette();
    palette.setColor(QPalette::WindowText, colors.colorTextTertiary);
    m_emptyLabel->setPalette(palette);
    update();
}

void HiddenToolDropZone::setEmptyText(const QString& text) {
    m_emptyLabel->setText(text);
}

void HiddenToolDropZone::dragEnterEvent(QDragEnterEvent* event) {
    if (const auto* mime = event->mimeData(); mime && m_acceptsDrag(*mime)) {
        m_dragActive = true;
        update();
        event->acceptProposedAction();
        return;
    }
    QFrame::dragEnterEvent(event);
}

void HiddenToolDropZone::dragMoveEvent(QDragMoveEvent* event) {
    if (const auto* mime = event->mimeData(); mime && m_acceptsDrag(*mime)) {
        event->acceptProposedAction();
        return;
    }
    QFrame::dragMoveEvent(event);
}

void HiddenToolDropZone::dragLeaveEvent(QDragLeaveEvent* event) {
    m_dragActive = false;
    update();
    QFrame::dragLeaveEvent(event);
}

void HiddenToolDropZone::dropEvent(QDropEvent* event) {
    m_dragActive = false;
    update();
    const auto* mime = event->mimeData();
    if (!mime || !m_acceptsDrag(*mime) ||
        !m_drop(*mime, insertionIndex(event->position().toPoint()))) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::MoveAction);
    event->accept();
}

void HiddenToolDropZone::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(styles::mainWindowBackgroundColor(
        this, m_backgroundColor.isValid() ? m_backgroundColor : QColor(Qt::transparent)));
    const QColor outline = m_dragActive && m_accentColor.isValid() ? m_accentColor : m_borderColor;
    painter.setPen(outline.isValid() ? QPen(outline, m_dragActive ? 1.5 : 1.0) : Qt::NoPen);
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75), kToolLayoutRadius,
                            kToolLayoutRadius);
}

int HiddenToolDropZone::insertionIndex(const QPoint& position) const {
    const bool wrapped = !m_row;
    for (int index = 0; index < m_buttons.size(); ++index) {
        const QRect rect = m_buttons.at(index)->geometry();
        if (wrapped && position.y() > rect.bottom())
            continue;
        if ((wrapped && position.y() < rect.top()) || position.x() < rect.center().x())
            return index;
    }
    return static_cast<int>(m_buttons.size());
}

ToolLayoutEditorView::ToolLayoutEditorView(QWidget& owner, const QString& objectNamePrefix,
                                           bool wrapHiddenTools,
                                           HiddenToolDropZone::DragValidator acceptsDrag,
                                           HiddenToolDropZone::DropHandler drop)
    : m_objectNamePrefix(objectNamePrefix) {
    auto* root = new QVBoxLayout(&owner);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(8);

    m_previewStage = new QWidget(&owner);
    m_previewStage->setObjectName(QStringLiteral("%1-preview-stage").arg(objectNamePrefix));
    m_previewStage->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_previewLayout = new QHBoxLayout(m_previewStage);
    m_previewLayout->setContentsMargins(24, 24, 24, 28);
    m_previewLayout->setSpacing(0);
    m_previewLayout->setAlignment(Qt::AlignHCenter | Qt::AlignBottom);
    root->addWidget(m_previewStage);

    m_instruction = new QLabel(&owner);
    m_instruction->setObjectName(QStringLiteral("%1-instruction").arg(objectNamePrefix));
    m_instruction->setWordWrap(true);
    m_instruction->setAlignment(Qt::AlignHCenter);
    root->addWidget(m_instruction);

    auto* hiddenSection = new QWidget(&owner);
    hiddenSection->setObjectName(QStringLiteral("%1-hidden-section").arg(objectNamePrefix));
    auto* hiddenLayout = new QVBoxLayout(hiddenSection);
    hiddenLayout->setContentsMargins(0, 8, 0, 0);
    hiddenLayout->setSpacing(4);

    m_hiddenTitle = new QLabel(hiddenSection);
    m_hiddenTitle->setObjectName(QStringLiteral("%1-hidden-title").arg(objectNamePrefix));
    hiddenLayout->addWidget(m_hiddenTitle);
    m_hiddenDescription = new QLabel(hiddenSection);
    m_hiddenDescription->setObjectName(
        QStringLiteral("%1-hidden-description").arg(objectNamePrefix));
    m_hiddenDescription->setWordWrap(true);
    hiddenLayout->addWidget(m_hiddenDescription);
    m_hiddenZone = new HiddenToolDropZone(std::move(acceptsDrag), std::move(drop), objectNamePrefix,
                                          wrapHiddenTools, hiddenSection);
    hiddenLayout->addWidget(m_hiddenZone);
    root->addWidget(hiddenSection);
}

QWidget* ToolLayoutEditorView::previewStage() const {
    return m_previewStage;
}

HiddenToolDropZone* ToolLayoutEditorView::hiddenZone() const {
    return m_hiddenZone;
}

void ToolLayoutEditorView::setPreview(QWidget* preview, bool horizontalScroll) {
    m_preview = preview;

    if (horizontalScroll) {
        m_previewScroll = new QScrollArea(m_previewStage);
        m_previewScroll->setObjectName(QStringLiteral("%1-preview-scroll").arg(m_objectNamePrefix));
        m_previewScroll->setFrameShape(QFrame::NoFrame);
        m_previewScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_previewScroll->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
        m_previewScroll->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_previewScroll->setWidget(preview);
        m_previewScroll->viewport()->setAutoFillBackground(false);
        preview->setAutoFillBackground(false);
        m_previewLayout->addWidget(m_previewScroll);
    } else {
        m_previewLayout->addWidget(preview, 0, Qt::AlignHCenter | Qt::AlignBottom);
    }
}

void ToolLayoutEditorView::updatePreviewScrollHeight() {
    if (m_previewScroll) {
        m_previewScroll->setFixedHeight(
            m_preview->height() + m_previewScroll->horizontalScrollBar()->sizeHint().height());
    }
}

void ToolLayoutEditorView::setText(const ToolLayoutEditorText& text) {
    m_instruction->setText(text.instruction);
    m_preview->setAccessibleName(text.previewName);
    m_preview->setAccessibleDescription(text.instruction);
    m_hiddenTitle->setText(text.hiddenTitle);
    m_hiddenDescription->setText(text.hiddenDescription);
    m_hiddenZone->setEmptyText(text.emptyText);
    m_hiddenZone->setAccessibleName(text.hiddenZoneName);
}

void ToolLayoutEditorView::applyTheme(const styles::ThemeColorScheme& scheme) {
    m_hiddenZone->applyTheme(scheme);
    QFont font = m_hiddenTitle->font();
    font.setPixelSize(scheme.metricAlias.fontSizeLG);
    font.setWeight(QFont::DemiBold);
    m_hiddenTitle->setFont(font);
    for (auto* label : {m_instruction, m_hiddenDescription}) {
        QPalette palette = label->palette();
        palette.setColor(QPalette::WindowText, scheme.map.colorTextSecondary);
        label->setPalette(palette);
    }
}
} // namespace snow_shot::presentation::components
