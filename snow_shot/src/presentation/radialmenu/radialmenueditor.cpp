// SPDX-License-Identifier: GPL-3.0-or-later
#include "radialmenueditor.h"

#include "../components/toollayouteditor_p.h"

#include "radialmenurenderer.h"
#include "radialmenutools.h"
#include "snow_shot/presentation/settings/settingsruntimesession.h"
#include "snow_shot/presentation/styles/thememanager.h"

#include <QApplication>
#include <QHash>
#include <QDrag>
#include <QDragEnterEvent>
#include <QHelpEvent>
#include <QLabel>
#include <QLayout>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QToolTip>
#include <algorithm>
#include <functional>
#include <optional>
#include <utility>

namespace snow_shot::presentation {
namespace {
const auto wheelMenuEditorPrefix = QStringLiteral("settings-wheel-menu");
const auto wheelButtonSizeField = QStringLiteral("wheel-menu.button-size");
const auto wheelToolMimeType = QStringLiteral("application/x-snow-shot-wheel-tool");
constexpr int hiddenSource = -1;

struct WheelToolDrag {
    int source = hiddenSource;
    QString id;
};

std::optional<WheelToolDrag> readWheelToolDrag(const QMimeData* mime) {
    if (!mime || !mime->hasFormat(wheelToolMimeType))
        return std::nullopt;
    const auto payload = mime->data(wheelToolMimeType);
    const auto separator = payload.indexOf('\n');
    if (separator < 0)
        return std::nullopt;
    bool valid = false;
    const int source = payload.first(separator).toInt(&valid);
    const auto id = QString::fromUtf8(payload.sliced(separator + 1));
    if (!valid || (source != hiddenSource && !radial::isSector(source)) ||
        !storage::radialMenuToolIds().contains(id))
        return std::nullopt;
    return WheelToolDrag{source, id};
}

QByteArray wheelToolDragPayload(int source, const QString& id) {
    return QByteArray::number(source) + '\n' + id.toUtf8();
}

void startWheelToolDrag(QWidget& source, const WheelToolDrag& tool, const QPixmap& icon) {
    auto* mime = new QMimeData;
    mime->setData(wheelToolMimeType, wheelToolDragPayload(tool.source, tool.id));
    auto* drag = new QDrag(&source);
    drag->setMimeData(mime);
    drag->setPixmap(icon);
    const auto extent = icon.deviceIndependentSize() / 2;
    drag->setHotSpot(QPoint(qRound(extent.width()), qRound(extent.height())));
    static_cast<void>(drag->exec(Qt::MoveAction));
}

using WheelToolDrop = std::function<bool(const WheelToolDrag&, std::optional<int>)>;

class WheelPreview final : public QWidget {
  public:
    WheelPreview(QStringView buttonSize, WheelToolDrop drop, QWidget* parent)
        : QWidget(parent), m_drop(std::move(drop)) {
        setObjectName(QStringLiteral("settings-wheel-menu-preview"));
        setButtonSize(buttonSize);
        setAcceptDrops(true);
        setMouseTracking(true);
    }

    void setButtonSize(QStringView buttonSize) {
        const auto geometry = radial::Layout::preferred(buttonSize);
        if (m_geometry.radius == geometry.radius)
            return;
        m_geometry = geometry;
        m_pressed = radial::outside;
        m_highlight = {};
        setFixedSize(geometry.diameter(), geometry.diameter());
        invalidate();
    }

    void setTools(const storage::RadialMenuLayout& tools) {
        if (m_tools != tools) {
            m_tools = tools;
            invalidate();
        }
    }

    void setDelaySeconds(int delay) {
        if (m_delay != delay) {
            m_delay = delay;
            invalidate();
        }
    }

    void applyTheme(const styles::ThemeColorScheme& theme) {
        m_theme = theme;
        invalidate();
    }

  protected:
    void paintEvent(QPaintEvent*) override {
        prepare();
        QPainter painter(this);
        m_renderer.paint(painter, m_highlight);
    }

    void changeEvent(QEvent* event) override {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::LanguageChange || event->type() == QEvent::FontChange ||
            event->type() == QEvent::DevicePixelRatioChange)
            invalidate();
    }

    bool event(QEvent* event) override {
        if (event->type() == QEvent::ToolTip) {
            const auto* help = static_cast<QHelpEvent*>(event);
            const int slot = m_geometry.hit(help->pos());
            if (radial::isSector(slot)) {
                const auto* tool =
                    radial::toolPresentation(m_tools[static_cast<std::size_t>(slot)]);
                if (tool)
                    QToolTip::showText(help->globalPos(), tool->title(m_delay), this);
                else
                    QToolTip::hideText();
                return true;
            }
            QToolTip::hideText();
        }
        return QWidget::event(event);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton)
            return;
        m_pressPosition = event->position();
        m_pressed = m_geometry.hit(m_pressPosition);
        trackPointer(m_pressPosition);
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        trackPointer(event->position());
        if (!event->buttons().testFlag(Qt::LeftButton) || !radial::isSector(m_pressed) ||
            (event->position() - m_pressPosition).manhattanLength() <
                QApplication::startDragDistance())
            return;
        const int slot = std::exchange(m_pressed, radial::outside);
        const auto index = static_cast<std::size_t>(slot);
        if (!m_tools[index].isEmpty()) {
            prepare();
            setHighlight({});
            startWheelToolDrag(*this, {slot, m_tools[index]}, m_renderer.icon(slot));
        }
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            m_pressed = radial::outside;
            trackPointer(event->position());
            event->accept();
        }
    }

    void leaveEvent(QEvent*) override {
        setHighlight({});
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        // Start tracking even when the pointer enters through the center or a
        // transparent corner. Those parts never accept a drop.
        if (readWheelToolDrag(event->mimeData())) {
            highlightDropTarget(m_geometry.hit(event->position()));
            event->acceptProposedAction();
        }
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        const int slot = m_geometry.hit(event->position());
        const bool valid = radial::isSector(slot) && readWheelToolDrag(event->mimeData());
        highlightDropTarget(valid ? slot : radial::outside);
        if (valid)
            event->acceptProposedAction();
    }

    void dragLeaveEvent(QDragLeaveEvent*) override {
        setHighlight({});
    }

    void dropEvent(QDropEvent* event) override {
        const int slot = m_geometry.hit(event->position());
        setHighlight({});
        if (const auto tool = readWheelToolDrag(event->mimeData());
            tool && radial::isSector(slot) && m_drop(*tool, slot)) {
            event->acceptProposedAction();
        }
    }

  private:
    void invalidate() {
        m_renderer.invalidate();
        update();
    }

    void prepare() {
        m_renderer.prepare(m_geometry, m_tools, m_theme, font(), devicePixelRatioF(), m_delay);
    }

    void trackPointer(QPointF position) {
        const int slot = m_geometry.hit(position);
        setHighlight({.hovered = slot, .pressed = slot != radial::outside && slot == m_pressed});
    }

    void highlightDropTarget(int slot) {
        setHighlight(radial::isSector(slot) ? radial::Highlight{.hovered = slot, .allowEmpty = true}
                                            : radial::Highlight{});
    }

    void setHighlight(radial::Highlight highlight) {
        if (m_highlight != highlight) {
            m_highlight = highlight;
            update();
        }
    }

    radial::Layout m_geometry;
    const WheelToolDrop m_drop;
    storage::RadialMenuLayout m_tools;
    styles::ThemeColorScheme m_theme;
    radial::Renderer m_renderer;
    radial::Highlight m_highlight;
    QPointF m_pressPosition;
    int m_delay = 0;
    int m_pressed = radial::outside;
};

class RadialMenuEditor final : public SettingsCustomWidget {
    Q_DECLARE_TR_FUNCTIONS(RadialMenuEditor)

  public:
    RadialMenuEditor(const settings::SettingsItemDefinition& definition,
                     settings::SettingsRuntimeSession& session, QWidget* parent)
        : SettingsCustomWidget(parent), m_definition(definition), m_session(session),
          m_view(
              *this, wheelMenuEditorPrefix, true,
              [](const QMimeData& mime) {
                  const auto tool = readWheelToolDrag(&mime);
                  return tool && tool->source != hiddenSource;
              },
              [this](const QMimeData& mime, int) {
                  const auto tool = readWheelToolDrag(&mime);
                  return tool && moveTool(*tool, std::nullopt);
              }) {
        m_preview = new WheelPreview(
            session.state(wheelButtonSizeField).acceptedValue.toString(),
            [this](const WheelToolDrag& tool, std::optional<int> target) {
                return moveTool(tool, target);
            },
            m_view.previewStage());
        m_view.setPreview(m_preview);
        m_error = new QLabel(this);
        m_error->setWordWrap(true);
        m_error->hide();
        layout()->addWidget(m_error);

        for (const auto& id : storage::radialMenuToolIds()) {
            if (const auto* tool = radial::toolPresentation(id)) {
                auto* button =
                    new components::ToolLayoutDragButton(id, wheelMenuEditorPrefix, this);
                button->setIconRef(tool->iconFactory());
                button->setDragPayload(wheelToolMimeType, wheelToolDragPayload(hiddenSource, id));
                button->hide();
                m_buttons.insert(id, button);
            }
        }

        connect(&session, &settings::SettingsRuntimeSession::fieldChanged, this,
                [this](const QString& id, const settings::SettingsFieldState& state) {
                    if (id == m_definition.id)
                        sync(state);
                    else if (id == wheelButtonSizeField)
                        m_preview->setButtonSize(state.acceptedValue.toString());
                });
        connect(&session, &settings::SettingsRuntimeSession::auxiliaryIntegerChanged, this,
                [this](settings::SettingsIntegerBinding binding, int) {
                    if (binding == settings::SettingsIntegerBinding::ScreenshotDelaySeconds)
                        retranslateTools();
                });
        const auto initialState = m_session.state(m_definition.id);
        m_tools = initialState.acceptedValue.value<storage::RadialMenuLayout>();
        retranslateUi();
        applyTheme(styles::ThemeManager::instance().themeColorScheme());
        rebuild();
        sync(initialState);
    }

    void applyTheme(const styles::ThemeColorScheme& scheme) override {
        m_preview->applyTheme(scheme);
        m_view.applyTheme(scheme);
        QPalette palette = m_error->palette();
        palette.setColor(QPalette::WindowText, scheme.map.colorError);
        m_error->setPalette(palette);
    }

    void retranslateUi() override {
        m_view.setText({
            .instruction = m_definition.description.translated(),
            .previewName = tr("Wheel menu preview"),
            .hiddenTitle =
                QCoreApplication::translate("FloatingToolbarEditorSettingsWidget", "Hidden tools"),
            .hiddenDescription = tr("Drag tools here to hide them from the wheel menu"),
            .emptyText = QCoreApplication::translate("FloatingToolbarEditorSettingsWidget",
                                                     "No hidden tools"),
            .hiddenZoneName = tr("Hidden wheel menu tools"),
        });
        m_error->setText(tr("Could not save the wheel layout"));
        retranslateTools();
    }

  protected:
    void changeEvent(QEvent* event) override {
        SettingsCustomWidget::changeEvent(event);
        if (event->type() == QEvent::LanguageChange)
            retranslateUi();
    }

  private:
    void retranslateTools() {
        const int delay =
            m_session.integerValue(settings::SettingsIntegerBinding::ScreenshotDelaySeconds);
        m_preview->setDelaySeconds(delay);
        for (auto it = m_buttons.cbegin(); it != m_buttons.cend(); ++it) {
            const QString label = radial::toolPresentation(it.key())->title(delay);
            it.value()->setToolTip(label);
            it.value()->setAccessibleName(label);
        }
    }

    void rebuild() {
        const components::SettingsLayoutUpdate update(*this);
        m_preview->setTools(m_tools);
        QVector<components::ToolLayoutDragButton*> hiddenButtons;
        for (const auto& id : storage::radialMenuToolIds()) {
            if (auto* button = m_buttons.value(id)) {
                if (std::find(m_tools.cbegin(), m_tools.cend(), id) == m_tools.cend())
                    hiddenButtons.push_back(button);
                else
                    button->hide();
            }
        }
        m_view.hiddenZone()->setButtons(hiddenButtons);
    }

    void sync(const settings::SettingsFieldState& state) {
        m_error->setVisible(state.phase == settings::SettingsWritePhase::Rejected ||
                            state.phase == settings::SettingsWritePhase::Failed);
        const auto tools = state.acceptedValue.value<storage::RadialMenuLayout>();
        if (m_tools != tools) {
            m_tools = tools;
            rebuild();
        }
    }

    bool moveTool(const WheelToolDrag& tool, std::optional<int> target) {
        const auto found = std::find(m_tools.cbegin(), m_tools.cend(), tool.id);
        const int source =
            found == m_tools.cend() ? hiddenSource : static_cast<int>(found - m_tools.cbegin());
        if (source != tool.source || (!target && source == hiddenSource))
            return false;
        auto candidate = m_tools;
        if (!target)
            candidate[static_cast<std::size_t>(source)].clear();
        else if (source == hiddenSource)
            candidate[static_cast<std::size_t>(*target)] = tool.id;
        else
            std::swap(candidate[static_cast<std::size_t>(source)],
                      candidate[static_cast<std::size_t>(*target)]);
        return m_session.submitDraft(m_definition.id, QVariant::fromValue(candidate));
    }

    const settings::SettingsItemDefinition& m_definition;
    settings::SettingsRuntimeSession& m_session;
    storage::RadialMenuLayout m_tools;
    components::ToolLayoutEditorView m_view;
    QHash<QString, components::ToolLayoutDragButton*> m_buttons;
    WheelPreview* m_preview = nullptr;
    QLabel* m_error = nullptr;
};
} // namespace

SettingsCustomWidget* createRadialMenuEditor(const settings::SettingsItemDefinition& definition,
                                             settings::SettingsRuntimeSession& session,
                                             QWidget* parent) {
    return new RadialMenuEditor(definition, session, parent);
}
} // namespace snow_shot::presentation
