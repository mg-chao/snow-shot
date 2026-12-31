#include "snow_shot/presentation/components/historyentrygrid.h"

#include "snow_shot/presentation/components/actionpopupmenu.h"
#include "snow_shot/presentation/components/historyentrydragframe.h"
#include "snow_shot/presentation/components/historyentryviewport.h"
#include "snow_shot/presentation/components/historypagecommon.h"

#include "widgets/checkbox.h"
#include "widgets/image.h"

#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QEnterEvent>
#include <QHideEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QResizeEvent>
#include <QSignalBlocker>

#include <algorithm>
#include <cmath>
#include <utility>

namespace snow_shot::presentation::components {

class HistoryGridTile final : public HistoryEntryDragFrame {
  public:
    HistoryGridTile(QWidget* parent, const QString& prefix, const QString& id,
                    adqt::widgets::AdImageLoader* loader, const HistoryEntryGrid::MenuFactory& menu,
                    const HistoryEntryGrid::SelectionChanged& selectionChanged,
                    bool supportsFavorites)
        : HistoryEntryDragFrame(parent) {
        setObjectName(prefix + QStringLiteral("GridTile"));
        setProperty("recordId", id);
        setCursor(Qt::PointingHandCursor);

        m_image = new adqt::widgets::AdImage(this);
        m_image->setObjectName(prefix + QStringLiteral("GridCover"));
        m_image->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_image->setImageLoader(loader);
        m_image->setPreviewEnabled(false);
        m_image->setLoadingPolicy(adqt::widgets::AdImage::LoadingPolicy::WhenVisible);
        m_image->setDecodePolicy(adqt::widgets::AdImage::DecodePolicy::FitWidget);
        m_image->setRetryOnFailure(false);
        connect(m_image, &adqt::widgets::AdImage::naturalImageSizeChanged, this,
                [this] { updateImageFit(); });

        m_checkbox = new adqt::widgets::AdCheckbox(this);
        m_checkbox->setObjectName(prefix + QStringLiteral("GridSelection"));
        m_checkbox->setComponentTokenResolver([this](const auto& state) {
            adqt::widgets::AdCheckbox::ComponentTokens tokens;
            if (!state.checked && !state.disabled && !state.hovered && !state.pressed)
                tokens.colors.indicatorBorderColor = m_scheme.map.colorTextTertiary;
            return tokens;
        });
        if (supportsFavorites)
            m_favorite = new history_page::FavoriteButton(this);
        m_popup = new ActionPopupMenu(*m_checkbox, [this, menu, id] {
            m_menu = menu(this, id);
            return m_menu.data();
        });
        connect(m_checkbox, &QAbstractButton::toggled, this, [this, selectionChanged, id](bool on) {
            updateCoverStyle();
            selectionChanged(id, on);
        });
    }

    [[nodiscard]] adqt::widgets::AdImage* image() const {
        return m_image;
    }

    [[nodiscard]] history_page::FavoriteButton* favoriteButton() const {
        return m_favorite;
    }

    [[nodiscard]] adqt::widgets::AdContextMenu* menu() const {
        return m_menu && m_menu->isPopupVisible() ? m_menu.data() : nullptr;
    }

    void setCover(const HistoryEntryGrid::Cover& cover, quint64 generation) {
        if (m_favorite)
            m_favorite->setFavorite(cover.favorite.value());
        m_image->setAltText(cover.image.altText);
        setToolTip(cover.timestamp);
        m_checkbox->setAccessibleName(
            QCoreApplication::translate("HistoryView", "Select entry from %1")
                .arg(cover.timestamp));
        const bool refreshed = m_refreshGeneration != generation;
        if (m_image->source() == cover.image.source &&
            (m_revision != cover.revision ||
             (refreshed && (!cover.revision || m_image->loadFailed())))) {
            m_image->reload();
        }
        m_revision = cover.revision;
        m_refreshGeneration = generation;
        m_image->setSource(cover.image.source);
    }

    void setSelected(bool selected) {
        if (m_checkbox->isChecked() == selected)
            return;
        const QSignalBlocker blocker(m_checkbox);
        m_checkbox->setChecked(selected);
        updateCoverStyle();
    }

    void applyTheme(const styles::ThemeColorScheme& scheme) {
        m_scheme = scheme;
        if (m_favorite)
            m_favorite->applyTheme(scheme);
        adqt::widgets::AdImage::ComponentTokens tokens;
        tokens.borderRadius = scheme.metricAlias.borderRadius;
        tokens.borderWidth = std::max<qreal>(1.0, scheme.metricAlias.lineWidth);
        m_image->setComponentTokens(tokens);
        updateCoverStyle();
        m_checkbox->update();
    }

  protected:
    void enterEvent(QEnterEvent* event) override {
        QFrame::enterEvent(event);
        setHovered(true);
    }

    void leaveEvent(QEvent* event) override {
        QFrame::leaveEvent(event);
        setHovered(false);
    }

    void hideEvent(QHideEvent* event) override {
        QFrame::hideEvent(event);
        setHovered(false);
    }

    void contextMenuEvent(QContextMenuEvent* event) override {
        endImageDrag();
        m_popup->openContextMenu(*event);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (QRectF(rect()).contains(event->position()) &&
            !QRectF(m_checkbox->geometry()).contains(event->position()) &&
            (!m_favorite || !QRectF(m_favorite->geometry()).contains(event->position())) &&
            beginEntryPress(*event, m_checkbox, m_favorite)) {
            event->accept();
            return;
        }
        QFrame::mousePressEvent(event);
    }

    void resizeEvent(QResizeEvent* event) override {
        QFrame::resizeEvent(event);
        m_image->setGeometry(rect());
        const int inset = std::min({6, width() / (m_favorite ? 12 : 6), height() / 6});
        const QSize controlSpace(std::max(1, width() - 2 * inset),
                                 std::max(1, height() - 2 * inset));
        m_checkbox->resize(m_checkbox->sizeHint().boundedTo(controlSpace));
        m_checkbox->move(inset, inset);
        if (m_favorite) {
            const int side = std::min({m_favorite->sizeHint().height(), controlSpace.height(),
                                       controlSpace.width() - m_checkbox->width() - 2});
            m_favorite->resize(std::max(1, side), std::max(1, side));
            m_favorite->move(width() - inset - m_favorite->width(), inset);
        }
        updateImageFit();
    }

  private:
    void setHovered(bool hovered) {
        if (m_hovered == hovered)
            return;
        m_hovered = hovered;
        updateCoverStyle();
    }

    void updateCoverStyle() {
        const auto& colors = m_scheme.map;
        adqt::widgets::AdImage::SemanticStyles style;
        style.root.backgroundColor = colors.colorFillQuaternary;
        style.root.borderColor =
            m_hovered ? colors.colorPrimaryBorderHover : colors.colorBorderSecondary;
        if (m_checkbox->isChecked())
            style.root.borderColor = colors.colorPrimary;
        m_image->setSemanticStyles(style);
    }

    void updateImageFit() {
        using FitMode = adqt::widgets::AdImage::FitMode;
        const QSize natural = m_image->naturalImageSize();
        const qreal ratio = natural.isEmpty() ? 0 : qreal(natural.width()) / natural.height();
        // Fill closes pixel-rounding gaps. While a newly loaded size is waiting for
        // reflow, contain the image at its original proportions.
        const bool matches = ratio > 0 && std::abs(width() - height() * ratio) <= 1 + ratio / 2;
        m_image->setFitMode(matches ? FitMode::Fill : FitMode::Contain);
    }

    adqt::widgets::AdCheckbox* m_checkbox = nullptr;
    history_page::FavoriteButton* m_favorite = nullptr;
    adqt::widgets::AdImage* m_image = nullptr;
    ActionPopupMenu* m_popup = nullptr;
    QPointer<adqt::widgets::AdContextMenu> m_menu;
    bool m_hovered = false;
    std::optional<quint64> m_revision;
    quint64 m_refreshGeneration = 0;
    styles::ThemeColorScheme m_scheme;
};

HistoryEntryGrid::HistoryEntryGrid(QWidget* host, HistoryEntryViewport* viewport,
                                   adqt::widgets::AdImageLoader* loader, QString namePrefix,
                                   MenuFactory createMenu, SelectionChanged selectionChanged)
    : QObject(host), m_host(host), m_viewport(viewport), m_loader(loader),
      m_namePrefix(std::move(namePrefix)), m_createMenu(std::move(createMenu)),
      m_selectionChanged(std::move(selectionChanged)) {}

void HistoryEntryGrid::setPage(const QVector<QString>& ids, quint64 generation,
                               const std::function<Cover(int)>& coverAt) {
    m_ids = ids;
    m_generation = generation;
    m_covers.clear();
    m_ratios.clear();
    for (int index = 0; index < ids.size(); ++index) {
        auto cover = coverAt(index);
        const auto* measured = m_coverSizes.object(ids[index]);
        QSize size = cover.estimatedSize;
        if (measured && measured->revision == cover.revision &&
            (cover.revision || measured->generation == generation))
            size = measured->size;
        m_ratios.push_back(size.isEmpty() ? 4.0 / 3.0 : qreal(size.width()) / size.height());
        m_covers.push_back(std::move(cover));
    }
}

void HistoryEntryGrid::updateVisibleEntries(const QSet<QString>& selected, bool updateRetained) {
    m_viewport->updateEntries(
        m_ids,
        [&](int index, QWidget* retained) -> QWidget* {
            const QString& id = m_ids[index];
            auto* tile = static_cast<HistoryGridTile*>(retained);
            if (!tile) {
                tile =
                    new HistoryGridTile(m_host, m_namePrefix, id, m_loader, m_createMenu,
                                        m_selectionChanged, m_covers[index].favorite.has_value());
                tile->applyTheme(m_scheme);
                if (auto* favorite = tile->favoriteButton()) {
                    connect(favorite, &QAbstractButton::clicked, this,
                            [this, id] { emit favoriteToggleRequested(id); });
                }
                connect(tile, &HistoryEntryDragFrame::imageDragRequested, this,
                        [this, id](QObject* gesture) { emit imageDragRequested(gesture, id); });
                connect(tile->image(), &adqt::widgets::AdImage::naturalImageSizeChanged, this,
                        [this, id](const QSize& size) { recordCoverSize(id, size); });
            }
            tile->setCover(m_covers[index], m_generation);
            tile->setSelected(selected.contains(id));
            return tile;
        },
        updateRetained, m_ratios);
}

void HistoryEntryGrid::recordCoverSize(const QString& id, const QSize& size) {
    if (size.isEmpty())
        return;
    const auto row = m_ids.indexOf(id);
    if (row < 0)
        return;
    const auto ratio = qreal(size.width()) / size.height();
    m_coverSizes.insert(id, new MeasuredCover{size, m_covers[row].revision, m_generation});
    if (m_ratios[row] != ratio) {
        m_ratios[row] = ratio;
        m_viewport->invalidateGridLayout();
    }
}

void HistoryEntryGrid::cancelPendingLoads() {
    for (auto* widget : m_viewport->widgets()) {
        auto* tile = dynamic_cast<HistoryGridTile*>(widget);
        if (tile && tile->image()->loading())
            tile->image()->setSource({});
    }
}

void HistoryEntryGrid::applyTheme(const styles::ThemeColorScheme& scheme) {
    m_scheme = scheme;
    for (auto* widget : m_viewport->widgets())
        if (auto* tile = dynamic_cast<HistoryGridTile*>(widget))
            tile->applyTheme(scheme);
}

void HistoryEntryGrid::setSelection(const QSet<QString>& selected) {
    const auto& widgets = m_viewport->widgets();
    for (auto it = widgets.cbegin(); it != widgets.cend(); ++it)
        if (auto* tile = dynamic_cast<HistoryGridTile*>(it.value()))
            tile->setSelected(selected.contains(it.key()));
}

adqt::widgets::AdContextMenu* HistoryEntryGrid::menu(const QString& id) const {
    const auto* tile = dynamic_cast<HistoryGridTile*>(m_viewport->widgets().value(id));
    return tile ? tile->menu() : nullptr;
}

} // namespace snow_shot::presentation::components
