// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/styles/themecolorscheme.h"
#include "widgets/button.h"

#include <QFrame>
#include <QPointer>
#include <QVector>
#include <functional>

class QHBoxLayout;
class QLabel;
class QLayout;
class QMimeData;
class QScrollArea;

namespace snow_shot::presentation::components {
inline constexpr char kToolbarItemMimeType[] = "application/x-snow-shot-toolbar-item";
inline constexpr char kToolbarItemProperty[] = "screenshotToolbarItemId";
inline constexpr int kToolLayoutButtonSize = 32;
inline constexpr int kToolLayoutSpacing = 8;
inline constexpr int kToolLayoutRadius = 8;

// Batch reparenting and visibility changes before the page measures its content again.
class SettingsLayoutUpdate final {
  public:
    explicit SettingsLayoutUpdate(QWidget& widget);
    ~SettingsLayoutUpdate();

  private:
    Q_DISABLE_COPY(SettingsLayoutUpdate)
    QVector<QPointer<QLayout>> m_childLayouts;
    QVector<QPointer<QLayout>> m_ancestorLayouts;
};

class ToolLayoutDragButton final : public adqt::widgets::AdButton {
  public:
    ToolLayoutDragButton(const QString& itemId, const QString& objectNamePrefix, QWidget* parent);
    void setDragPayload(const QString& mimeType, QByteArray payload);

  protected:
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;

  private:
    QString m_mimeType = QString::fromLatin1(kToolbarItemMimeType);
    QByteArray m_payload;
    QPoint m_pressPosition;
};

class HiddenToolDropZone final : public QFrame {
  public:
    using DragValidator = std::function<bool(const QMimeData&)>;
    using DropHandler = std::function<bool(const QMimeData&, int)>;

    HiddenToolDropZone(DragValidator acceptsDrag, DropHandler drop, const QString& objectNamePrefix,
                       bool wrap, QWidget* parent);
    void setButtons(const QVector<ToolLayoutDragButton*>& buttons);
    void releaseButtons();
    void applyTheme(const styles::ThemeColorScheme& scheme);
    void setEmptyText(const QString& text);

  protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

  private:
    [[nodiscard]] int insertionIndex(const QPoint& position) const;

    const DragValidator m_acceptsDrag;
    const DropHandler m_drop;
    QLayout* m_layout = nullptr;
    QHBoxLayout* m_row = nullptr;
    QLabel* m_emptyLabel = nullptr;
    QVector<ToolLayoutDragButton*> m_buttons;
    QColor m_backgroundColor;
    QColor m_borderColor;
    QColor m_accentColor;
    bool m_dragActive = false;
};

struct ToolLayoutEditorText {
    QString instruction;
    QString previewName;
    QString hiddenTitle;
    QString hiddenDescription;
    QString emptyText;
    QString hiddenZoneName;
};

class ToolLayoutEditorView final {
  public:
    ToolLayoutEditorView(QWidget& owner, const QString& objectNamePrefix, bool wrapHiddenTools,
                         HiddenToolDropZone::DragValidator acceptsDrag,
                         HiddenToolDropZone::DropHandler drop);
    [[nodiscard]] QWidget* previewStage() const;
    [[nodiscard]] HiddenToolDropZone* hiddenZone() const;
    void setPreview(QWidget* preview, bool horizontalScroll = false);
    void updatePreviewScrollHeight();
    void setText(const ToolLayoutEditorText& text);
    void applyTheme(const styles::ThemeColorScheme& scheme);

  private:
    const QString m_objectNamePrefix;
    QWidget* m_previewStage = nullptr;
    QHBoxLayout* m_previewLayout = nullptr;
    QWidget* m_preview = nullptr;
    QScrollArea* m_previewScroll = nullptr;
    QLabel* m_instruction = nullptr;
    QLabel* m_hiddenTitle = nullptr;
    QLabel* m_hiddenDescription = nullptr;
    HiddenToolDropZone* m_hiddenZone = nullptr;
};
} // namespace snow_shot::presentation::components
