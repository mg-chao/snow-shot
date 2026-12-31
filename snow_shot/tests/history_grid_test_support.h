#pragma once

#include "history_sticky_selection_test_support.h"
#include "snow_shot/storage/settingsadapters.h"

#include "widgets/checkbox.h"
#include "widgets/context_menu.h"
#include "widgets/image.h"
#include "widgets/segmented.h"

#include <QContextMenuEvent>
#include <QCursor>
#include <QEnterEvent>
#include <QEventLoop>
#include <QFrame>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScopeGuard>
#include <QSet>
#include <QTimer>
#include <QTranslator>
#include <QWindow>

#include <algorithm>
#include <cmath>

namespace history_grid_test {

inline QList<QFrame*> tiles(QWidget& page, const QString& prefix) {
    return page.findChildren<QFrame*>(prefix + QStringLiteral("GridTile"));
}

inline QFrame* tile(QWidget& page, const QString& prefix, const QString& id) {
    for (auto* candidate : tiles(page, prefix)) {
        if (candidate->property("recordId").toString() == id)
            return candidate;
    }
    return nullptr;
}

inline adqt::widgets::AdContextMenu* openMenu(QWidget* tile, const QString& prefix,
                                              QContextMenuEvent::Reason reason) {
    const QPoint local = tile->rect().center();
    QContextMenuEvent context(reason, local, tile->mapToGlobal(local));
    QApplication::sendEvent(tile, &context);
    return tile->findChild<adqt::widgets::AdContextMenu*>(prefix + QStringLiteral("GridMenu"));
}

inline void trigger(adqt::widgets::AdContextMenu* menu, QAction* action) {
    menu->dismissPopup();
    action->trigger();
    history_sticky_test::settleLayout();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

inline QStringList actionOrder(const QMenu* menu) {
    QStringList result;
    for (const auto* action : menu->actions()) {
        if (action->isVisible())
            result.push_back(action->isSeparator() ? QStringLiteral("|") : action->objectName());
    }
    return result;
}

inline void clickAt(QWidget* target, const QPoint& position,
                    Qt::MouseButton button = Qt::LeftButton) {
    const QPoint global = target->mapToGlobal(position);
    auto* window = target->window()->windowHandle();
    const QPoint windowPosition = window->mapFromGlobal(global);
    QMouseEvent press(QEvent::MouseButtonPress, windowPosition, global, button, button,
                      Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, windowPosition, global, button, Qt::NoButton,
                        Qt::NoModifier);
    // Exercise the window-to-widget delivery path used for real clicks.
    QApplication::sendEvent(window, &press);
    QApplication::sendEvent(window, &release);
}

template <typename Require> void verifyMinimumTile(QWidget* tile, Require require) {
    require(tile && tile->width() >= 48 && tile->height() >= 48,
            "extreme image ratios leave at least a 48 by 48 pixel tile");
    auto* cover = tile->findChild<adqt::widgets::AdImage*>();
    auto* checkbox = tile->findChild<adqt::widgets::AdCheckbox*>();
    require(cover && cover->geometry() == tile->rect() &&
                cover->fitMode() == adqt::widgets::AdImage::FitMode::Contain,
            "the cover fills the tile and keeps the image proportions within it");
    require(checkbox && !checkbox->isChecked() && checkbox->size() == checkbox->sizeHint(),
            "the full selection checkbox fits on the extreme-aspect-ratio tile");
    const QPoint padding(tile->width() - 8, tile->height() - 8);
    clickAt(tile, padding);
    require(checkbox->isChecked(), "clicking the cover padding selects the entry");
    clickAt(tile, padding);
    require(!checkbox->isChecked(), "clicking the cover padding again clears the selection");
}

template <typename Require>
void verifyTileInput(QWidget* tile, const QString& prefix, Require require) {
    auto* checkbox = tile->findChild<adqt::widgets::AdCheckbox*>();
    auto* cover = tile->findChild<adqt::widgets::AdImage*>();
    require(checkbox && cover, "grid tile provides a cover and a selection checkbox");
    checkbox->setChecked(false);
    require(tile->cursor().shape() == Qt::PointingHandCursor &&
                tile->cursor().shape() == checkbox->cursor().shape(),
            "the cover's mouse target and checkbox use the same pointing-hand cursor");

    int activationCount = 0;
    const auto clickConnection =
        QObject::connect(checkbox, &QAbstractButton::clicked, checkbox, [&] { ++activationCount; });
    const auto disconnectClick =
        qScopeGuard([clickConnection] { QObject::disconnect(clickConnection); });
    const QPoint checkboxCenter = checkbox->geometry().center();
    const QPoint local(tile->rect().right() - checkboxCenter.x(), tile->rect().center().y());
    const auto colors =
        snow_shot::presentation::styles::ThemeManager::instance().themeColorScheme().map;
    QEvent leaveTile(QEvent::Leave);
    QApplication::sendEvent(tile, &leaveTile);
    require(cover->semanticStyles().root.borderColor == colors.colorBorderSecondary,
            "an idle unselected cover shows the list entry border color");
    QEnterEvent enterTile(local, tile->mapTo(tile->window(), local), tile->mapToGlobal(local));
    QApplication::sendEvent(tile, &enterTile);
    require(cover->semanticStyles().root.borderColor == colors.colorPrimaryBorderHover,
            "hovering a cover shows the primary hover border");
    require(!tile->childAt(local), "the cover below the corner controls accepts clicks");
    clickAt(tile, local);
    require(checkbox->isChecked() && activationCount == 1,
            "clicking the cover selects the record through one checkbox activation");
    require(cover->semanticStyles().root.borderColor == colors.colorPrimary,
            "the selected border takes priority over the hover border");
    QApplication::sendEvent(tile, &leaveTile);
    require(cover->semanticStyles().root.borderColor == colors.colorPrimary,
            "the selected border stays visible when the pointer leaves");
    QApplication::sendEvent(tile, &enterTile);
    clickAt(tile, local);
    require(!checkbox->isChecked() && activationCount == 2,
            "clicking the selected cover deselects it through one checkbox activation");
    require(cover->semanticStyles().root.borderColor == colors.colorPrimaryBorderHover,
            "deselecting a hovered record restores the hover border");

    const QPoint checkboxLocal = checkbox->rect().center();
    clickAt(checkbox, checkboxLocal);
    require(checkbox->isChecked() && activationCount == 3 &&
                cover->semanticStyles().root.borderColor == colors.colorPrimary,
            "the checkbox selects the same record and updates the cover border");
    clickAt(checkbox, checkboxLocal);
    require(!checkbox->isChecked() && activationCount == 4 &&
                cover->semanticStyles().root.borderColor == colors.colorPrimaryBorderHover,
            "the checkbox deselects the same record and updates the cover border");
    QApplication::sendEvent(tile, &leaveTile);
    require(cover->semanticStyles().root.borderColor == colors.colorBorderSecondary,
            "leaving an unselected record restores the list entry border color");
    const QString menuName = prefix + QStringLiteral("GridMenu");
    require(!tile->findChild<adqt::widgets::AdContextMenu*>(menuName),
            "hovering, clicking the cover, and toggling the checkbox leave the menu closed");

    const QPoint originalCursor = QCursor::pos();
    const auto restoreCursor = qScopeGuard([originalCursor] { QCursor::setPos(originalCursor); });
    const auto dismissWithEscape = [&](QPointer<adqt::widgets::AdContextMenu> menu) {
        QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(menu, &escape);
        require(!menu || !menu->isPopupVisible(), "Escape still dismisses the context menu");
        history_sticky_test::settleLayout();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        require(!menu, "closing the context menu retires its popup session");
    };
    QContextMenuEvent context(QContextMenuEvent::Mouse, local, tile->mapToGlobal(local));
    QApplication::sendEvent(tile, &context);
    QPointer menu = tile->findChild<adqt::widgets::AdContextMenu*>(menuName);
    require(menu && menu->isPopupVisible() && !checkbox->isChecked(),
            "right-click opens the menu without selecting the tile");

    const QPoint outside = tile->window()->mapToGlobal(QPoint(-30, -30));
    QCursor::setPos(outside);
    QMouseEvent move(QEvent::MouseMove, menu->mapFromGlobal(outside), outside, Qt::NoButton,
                     Qt::NoButton, Qt::NoModifier);
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(menu, &move);
    QApplication::sendEvent(menu, &leave);
    QEventLoop dwell;
    QTimer::singleShot(240, &dwell, &QEventLoop::quit);
    dwell.exec();
    require(menu && menu->isPopupVisible(), "the right-click menu stays open on pointer leave");
    dismissWithEscape(menu);

    auto* window = checkbox->window();
    window->activateWindow();
    history_sticky_test::settleLayout();
    checkbox->setFocus(Qt::TabFocusReason);
    require(checkbox->hasFocus(), "keyboard context is dispatched from the focused checkbox");
    const QPoint keyboardAnchor = checkbox->rect().center();
    QContextMenuEvent keyboardContext(QContextMenuEvent::Keyboard, keyboardAnchor,
                                      checkbox->mapToGlobal(keyboardAnchor));
    QApplication::sendEvent(checkbox, &keyboardContext);
    menu = tile->findChild<adqt::widgets::AdContextMenu*>(menuName);
    require(menu && menu->isPopupVisible() && menu->activeAction() &&
                menu->activeAction()->isEnabled() && !checkbox->isChecked(),
            "the focused checkbox can open the context menu with an available action active");
    dismissWithEscape(menu);
    require(window->focusWidget() == checkbox,
            "dismissing the keyboard context menu restores checkbox focus in the owner window");
    clickAt(tile, local);
}

template <typename Require> void verifyRows(QWidget& page, const QString& prefix, Require require) {
    auto* host = page.findChild<QWidget*>(prefix + QStringLiteral("Entries"));
    auto visible = tiles(page, prefix);
    require(host && !visible.isEmpty(), "justified grid has visible rows");
    std::sort(visible.begin(), visible.end(), [](const auto* left, const auto* right) {
        return left->y() == right->y() ? left->x() < right->x() : left->y() < right->y();
    });
    int y = -1;
    int height = 0;
    int end = 0;
    for (const auto* tile : visible) {
        if (tile->y() != y) {
            require(y < 0 || end == host->width(), "every row fills the available width");
            require(tile->x() == 0 && (y < 0 || tile->y() >= y + height),
                    "rows start at the leading edge and do not overlap");
            y = tile->y();
            height = tile->height();
            end = 0;
        }
        require(tile->height() == height && tile->x() >= end,
                "images in the same row have one height and do not overlap");
        end = tile->x() + tile->width();

        const auto* image = tile->findChild<adqt::widgets::AdImage*>();
        const auto* checkbox = tile->findChild<adqt::widgets::AdCheckbox*>();
        require(image && image->geometry() == tile->rect() &&
                    image->componentTokens().borderRadius.value_or(0) > 0,
                "the rounded thumbnail occupies the whole card");
        require(checkbox && tile->rect().contains(checkbox->geometry()) &&
                    checkbox->x() == checkbox->y(),
                "the checkbox sits in the upper-left corner");
        const auto buttons = tile->findChildren<adqt::widgets::AdButton*>();
        if (prefix == QStringLiteral("screenshotHistory")) {
            require(buttons.size() == 1 &&
                        buttons.first()->objectName() == prefix + QStringLiteral("Favorite") &&
                        buttons.first()->y() == checkbox->y() &&
                        buttons.first()->geometry().right() == tile->rect().right() - checkbox->x(),
                    "the favorite button occupies the opposite corner");
        } else {
            require(buttons.isEmpty(), "pinned history keeps only the checkbox overlay");
        }
        const QSize natural = image->naturalImageSize();
        if (!natural.isEmpty()) {
            using adqt::widgets::AdImage;
            const qreal ratio = qreal(natural.width()) / natural.height();
            const bool matches = std::abs(tile->width() - tile->height() * ratio) <= 1 + ratio / 2;
            const auto expected = matches ? AdImage::FitMode::Fill : AdImage::FitMode::Contain;
            require(image->fitMode() == expected,
                    "covers fill matching tiles and keep their proportions within padded tiles");
        }
    }
    require(end == host->width(), "the final materialized row spans the full width too");
}

template <typename Require>
void verifyViewport(QWidget& page, const QString& prefix, const QStringList& ids, Require require) {
    const auto settle = history_sticky_test::settleLayout;
    auto* area = page.findChild<adqt::widgets::AdScrollArea*>();
    auto* selectAll =
        page.findChild<adqt::widgets::AdButton*>(prefix + QStringLiteral("SelectAll"));
    require(area && selectAll, "grid shares the scroll area and the page selection action");
    page.resize(980, 640);
    page.show();
    settle();

    auto* first = tile(page, prefix, ids[0]);
    auto* third = tile(page, prefix, ids[2]);
    require(first && third, "the first entries appear in the wide grid");
    verifyRows(page, prefix, require);
    const int initialWidth = first->width();
    page.resize(500, 640);
    settle();
    require(first == tile(page, prefix, ids[0]) && first->width() != initialWidth,
            "resizing reflows the grid and keeps visible tiles");
    verifyRows(page, prefix, require);
    page.resize(980, 640);
    first->findChild<adqt::widgets::AdCheckbox*>()->setChecked(true);
    settle();
    selectAll->click();
    settle();
    require(!selectAll->isEnabled(), "Select all includes unmaterialized grid entries");

    auto* scroll = area->verticalScrollBar();
    require(scroll->maximum() > 1000 && tiles(page, prefix).size() < ids.size(),
            "spacers represent a full page using a bounded number of tiles");
    QSet<QString> visited;
    for (int position = 0;; position = std::min(scroll->maximum(), position + 300)) {
        scroll->setValue(position);
        settle();
        require(tiles(page, prefix).size() < ids.size(),
                "scrolling the grid recycles tiles as thumbnail sizes resolve");
        for (auto* visible : tiles(page, prefix)) {
            visited.insert(visible->property("recordId").toString());
            require(visible->template findChild<adqt::widgets::AdCheckbox*>()->isChecked(),
                    "recycled tiles restore the selection for their record ID");
        }
        if (scroll->value() == scroll->maximum())
            break;
    }
    verifyRows(page, prefix, require);
    require(visited == QSet<QString>(ids.cbegin(), ids.cend()),
            "grid scroll reaches all entries on the current page");

    scroll->setValue(0);
    settle();
    tile(page, prefix, ids[0])->findChild<adqt::widgets::AdCheckbox*>()->setFocus();
    QStringList focusOrder;
    for (qsizetype step = 0; step < ids.size() * 4 && focusOrder.size() < ids.size(); ++step) {
        auto* focus = QApplication::focusWidget();
        require(focus, "grid traversal keeps a keyboard focus target");
        for (auto* visible : tiles(page, prefix)) {
            if (visible->isAncestorOf(focus)) {
                const QString id = visible->property("recordId").toString();
                if (focusOrder.isEmpty() || focusOrder.last() != id)
                    focusOrder.push_back(id);
                break;
            }
        }
        QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
        QApplication::sendEvent(focus, &tab);
        settle();
    }
    require(focusOrder == ids, "Tab traverses every virtual grid tile in display order");
    scroll->setValue(0);
    settle();
    auto* firstTile = tile(page, prefix, ids[0]);
    require(firstTile, "the first grid tile is visible again after scrolling");
    verifyTileInput(firstTile, prefix, require);
}

template <typename Require>
void verifyLocalizedLayout(QWidget& page, const QString& prefix, Require require) {
    using snow_shot::presentation::styles::ThemeAppearance;
    auto& themes = snow_shot::presentation::styles::ThemeManager::instance();
    const auto originalMode = themes.themeMode();
    QTranslator translator;
    require(translator.load(QStringLiteral(":/i18n/snow_shot_ru.qm")),
            "load a translated layout for the view switch");
    QCoreApplication::installTranslator(&translator);
    const auto restore = qScopeGuard([&] {
        themes.setThemeMode(originalMode);
        QCoreApplication::removeTranslator(&translator);
    });
    auto* views = page.findChild<adqt::widgets::AdSegmented*>(prefix + QStringLiteral("ViewMode"));
    auto* deleteAll =
        page.findChild<adqt::widgets::AdButton*>(prefix + QStringLiteral("DeleteAll"));
    const QString reviewDirectory = qEnvironmentVariable("SNOW_HISTORY_LAYOUT_REVIEW_DIR");
    const bool animated = views->animated();
    const auto restoreAnimation = qScopeGuard([&] { views->setAnimated(animated); });
    if (!reviewDirectory.isEmpty())
        views->setAnimated(false);
    for (const auto appearance : {ThemeAppearance::Light, ThemeAppearance::Dark}) {
        themes.setThemeAppearance(appearance);
        for (int width : {980, 500}) {
            page.resize(width, 640);
            history_sticky_test::settleLayout();
            require(views->currentIndex() == 1 &&
                        views->optionLabel(1) == translator.translate("HistoryView", "Grid") &&
                        views->geometry().right() < deleteAll->x() &&
                        views->rect().contains(views->optionRect(1)),
                    "translated grid control keeps its selected value and fits the header");
            if (!reviewDirectory.isEmpty()) {
                const QString name = QStringLiteral("%1-grid-%2-%3.png")
                                         .arg(prefix)
                                         .arg(static_cast<int>(appearance))
                                         .arg(width);
                QPixmap snapshot(page.size());
                snapshot.fill(themes.themeColorScheme().map.colorBgLayout);
                page.render(&snapshot, QPoint(), QRegion(), QWidget::DrawChildren);
                require(QDir().mkpath(reviewDirectory) &&
                            snapshot.save(QDir(reviewDirectory).filePath(name)),
                        "capture the localized grid for visual review");
            }
        }
    }
}

} // namespace history_grid_test
