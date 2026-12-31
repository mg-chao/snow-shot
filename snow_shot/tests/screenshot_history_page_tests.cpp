#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/presentation/components/screenshothistorypagewidget.h"
#include "snow_shot/presentation/components/historypagecommon.h"
#include "legacy_thumbnail_test_support.h"
#include "snow_shot/presentation/components/pinnedwindowmanagementpagewidget.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/storage/settingsadapters.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/historypinplacement.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "../src/presentation/pinned/screenshotclipboardplacementgeometry.h"
#include <QClipboard>
#include <QColorSpace>
#include <QMimeData>
#include "snowimageqtcodec.h"

#include "widgets/date_picker.h"
#include "theme/theme_manager.h"
#include "widgets/select.h"
#include "widgets/image.h"
#include "widgets/modal.h"
#include "widgets/button.h"
#include "widgets/checkbox.h"
#include "widgets/pagination.h"
#include "widgets/context_menu.h"
#include "widgets/popconfirm.h"
#include "widgets/message.h"
#include "widgets/scroll_area.h"
#include "history_sticky_selection_test_support.h"
#include "history_grid_test_support.h"
#include "snow_shot/presentation/components/historyentrylayout.h"
#include "history_viewport_test_support.h"
#include "history_drag_test_support.h"
#include "physical_key_test_support.h"
#include "widgets/carousel.h"
#include "snow_shot/storage/storageusagetracker.h"

#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QDateTime>
#include <QEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QDir>
#include <QFrame>
#include <QImage>
#include <QPainter>
#include <QPointer>
#include <QRegion>
#include <QScopeGuard>
#include <QStringList>
#include <QUuid>
#include <QLabel>
#include <QLayout>
#include <QBoxLayout>
#include <QKeyEvent>
#include <QTemporaryDir>
#include <QTranslator>
#include <QTimer>
#include <QHoverEvent>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace storage = snow_shot::storage;

namespace {
void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void flushEvents() {
    QCoreApplication::sendPostedEvents(nullptr, QEvent::PolishRequest);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    QCoreApplication::processEvents();
}

void activateMenuAction(QMenu* menu, QAction* action) {
    const QRect geometry = menu->actionGeometry(action);
    const QPoint local = geometry.center();
    const QPoint global = menu->mapToGlobal(local);
    QCursor::setPos(global);
    QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QApplication::sendEvent(menu, &press);
    QApplication::sendEvent(menu, &release);
}

void recordFiltersPreserveLocalDateBoundaries() {
    using snow_shot::presentation::components::history_page::RecordFilter;
    const QDate day(2026, 10, 4);
    const QDateTime timestamp(day, QTime(0, 30));
    const QVariant source = QStringLiteral("copy");
    const RecordFilter unrestricted;
    require(unrestricted.isEmpty() && unrestricted.matches(source, timestamp.toUTC()),
            "unfiltered history includes every source and date");
    require(!RecordFilter{{source}, {}, {}}.isEmpty() && !RecordFilter{{}, day, {}}.isEmpty() &&
                !RecordFilter{{}, {}, day}.isEmpty(),
            "a source or either date boundary must disable unfiltered record sharing");
    const RecordFilter exact{{source}, day, day};
    require(exact.matches(source, timestamp.toUTC()),
            "date boundaries include the selected local day even for UTC records");
    require(exact.matches(source, QDateTime(day, QTime(23, 30)).toUTC()),
            "both ends of the local day are included regardless of their UTC date");
    require(!exact.matches(QStringLiteral("save"), timestamp),
            "source and date restrictions are combined");
    require(!RecordFilter{{}, day.addDays(1), {}}.matches(source, timestamp),
            "an open-ended start date excludes earlier records");
    require(!RecordFilter{{}, {}, day.addDays(-1)}.matches(source, timestamp),
            "an open-ended end date excludes later records");
}

class MutableHistoryDataSource : public ScreenshotHistoryPageDataSource {
  public:
    using ScreenshotHistoryPageDataSource::ScreenshotHistoryPageDataSource;

    storage::CaptureHistorySnapshot snapshot() const override {
        return {m_revision, m_records};
    }
    const QVector<storage::CaptureHistoryRecord>& records() const {
        return m_records;
    }

    std::optional<storage::CaptureHistoryAssetSet>
    displayAssets(const storage::CaptureHistoryRecord& record) const override {
        ++displayAssetRequests;
        const auto found = assets.constFind(record.id);
        return found != assets.cend() ? std::optional(*found) : std::nullopt;
    }

    void toggleFavorite(const QString& id) override {
        for (auto& record : m_records) {
            if (record.id == id) {
                record.favorite = !record.favorite;
                ++m_revision;
                emit historyChanged();
                return;
            }
        }
        require(false, "favorite action must target an existing entry");
    }
    QVector<QString> removedIds;
    QStringList revealedIds;
    bool revealSucceeds = true;
    bool revealRecord(const QString& id) override {
        revealedIds.append(id);
        return revealSucceeds;
    }
    bool requestRemove(const QVector<QString>& ids, quint64 revision) override {
        if (revision != m_revision)
            return false;
        if (ids.size() == 1)
            removedIds.append(ids.first());
        removedBatches.push_back(ids);
        return acceptRemoval;
    }
    void reportReadFailure(const storage::CaptureHistoryRecord&, const QString&) override {
        ++readFailures;
    }
    int readFailures = 0;
    mutable int displayAssetRequests = 0;
    QHash<QString, storage::CaptureHistoryAssetSet> assets;
    QVector<QVector<QString>> removedBatches;
    bool acceptRemoval = true;
    int clearRequests = 0;
    bool requestClear(quint64 revision) override {
        if (revision != m_revision)
            return false;
        ++clearRequests;
        return true;
    }

    void setRecords(QVector<storage::CaptureHistoryRecord> records) {
        ++m_revision;
        m_records = std::move(records);
    }

  private:
    quint64 m_revision = 0;
    QVector<storage::CaptureHistoryRecord> m_records;
};

QVector<storage::CaptureHistoryRecord> historyRecords(int count) {
    QVector<storage::CaptureHistoryRecord> records;
    records.reserve(count);
    const QDateTime now = QDateTime::currentDateTimeUtc();
    for (int index = 0; index < count; ++index) {
        storage::CaptureHistoryRecord record;
        record.id = QStringLiteral("record-%1").arg(index);
        record.createdUtc = now.addSecs(-index);
        record.source = index % 2 == 0 ? storage::CaptureHistorySource::CopiedToClipboard
                                       : storage::CaptureHistorySource::PinnedToScreen;
        record.selection.rectangle = QRect(10 + index, 20 + index, 320, 180);
        record.totalBytes = 1024 + index;
        records.push_back(record);
    }
    return records;
}

void historyVirtualizesPage() {
    MutableHistoryDataSource source;
    source.setRecords(historyRecords(55));
    storage::InterfaceSettings settings;
    const int original = settings.screenshotHistoryPageSize();
    const auto restore = qScopeGuard([&] { settings.setScreenshotHistoryPageSize(original); });
    settings.setScreenshotHistoryPageSize(50);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.setActive(true);
    require(source.displayAssetRequests < 10,
            "initial history construction resolves assets only for the viewport");
    QSet<QString> expected;
    for (int index = 0; index < 50; ++index)
        expected.insert(QStringLiteral("record-%1").arg(index));
    history_viewport_test::verifyPage(page, QStringLiteral("screenshotHistory"), expected, require);
}

void historyConfirmsEntryDeletionById() {
    MutableHistoryDataSource source;
    auto records = historyRecords(55);
    records[1].favorite = true;
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(980, 640);
    page.show();
    page.setActive(true);
    history_sticky_test::settleLayout();
    const auto open = [&](int index) {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        auto* row =
            page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-%1").arg(index));
        require(row, "confirmation fixture record is in the viewport");
        auto* more =
            row->findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryEntryMore"));
        more->click();
        flushEvents();
        auto* menu = row->findChild<adqt::widgets::AdContextMenu*>();
        require(menu && menu->isPopupVisible(), "record menu exposes deletion");
        history_grid_test::trigger(menu, menu->actions().last());
        auto* confirmation =
            page.findChild<adqt::widgets::AdModal*>(QStringLiteral("screenshotHistoryDeleteModal"));
        require(confirmation && confirmation->isOpen() &&
                    confirmation->preset() == adqt::widgets::AdModal::Preset::Confirm,
                "single deletion opens a confirmation modal");
        require(confirmation->text().contains(QStringLiteral("important content")) ==
                    records[index].favorite,
                "single deletion warns only for favorites");
        return confirmation;
    };
    open(1)->accept();
    history_sticky_test::settleLayout();
    require(source.removedIds == QVector<QString>{QStringLiteral("record-1")},
            "shared confirmation deletes exactly its current record");
    open(0)->reject();
    history_sticky_test::settleLayout();
    require(source.removedIds.size() == 1, "rejecting deletion preserves the record");
    QPointer<adqt::widgets::AdModal> pending = open(0);
    source.toggleFavorite(records[0].id);
    history_sticky_test::settleLayout();
    require((!pending || !pending->isOpen()) && source.removedIds.size() == 1,
            "a newly starred record invalidates an earlier deletion prompt");
}

class SkinBackdrop final : public QWidget {
  public:
    QColor color = QColor(35, 90, 145);

  protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.fillRect(rect(), color);
    }
};

void selectionPanelSticksWhileScrolling() {
    MutableHistoryDataSource source;
    source.setRecords(historyRecords(55));
    storage::InterfaceSettings settings;
    const int originalPageSize = settings.screenshotHistoryPageSize();
    const auto restorePageSize =
        qScopeGuard([&] { settings.setScreenshotHistoryPageSize(originalPageSize); });
    for (const int pageSize : {10, 20, 50}) {
        require(settings.setScreenshotHistoryPageSize(pageSize), "save history fixture page size");
        ScreenshotHistoryPageWidget page(&source, nullptr);
        require(page.findChild<adqt::widgets::AdPagination*>()->pageSize() == pageSize,
                "sticky history fixture restores the saved page size");
        page.resize(980, 640);
        page.show();
        history_sticky_test::settleLayout();
        auto* row = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-0"));
        require(row != nullptr, "sticky history fixture has an entry");
        history_sticky_test::verifySelection(page, QStringLiteral("screenshotHistory"),
                                             row->findChild<adqt::widgets::AdCheckbox*>(), require);
    }
}

class StyleChangeRecorder final : public QObject {
  public:
    QStringList styles;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::StyleChange) {
            styles.push_back(static_cast<QWidget*>(watched)->styleSheet());
        }
        return false;
    }
};

void entryDescriptionsUseSmallThemeText() {
    MutableHistoryDataSource source;
    source.setRecords(historyRecords(2));
    QWidget host;
    QFont inheritedFont = host.font();
    inheritedFont.setPixelSize(14);
    inheritedFont.setHintingPreference(QFont::PreferNoHinting);
    host.setFont(inheritedFont);
    ScreenshotHistoryPageWidget page(&source, &host);
    host.resize(980, 640);
    page.resize(host.size());
    host.show();
    page.show();
    page.setActive(true);
    flushEvents();

    for (const int fontSize : {14, 20, 14}) {
        snow_shot::presentation::styles::ThemeStyleConfig config;
        config.fontSize = fontSize;
        const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme(config);
        page.applyTheme(scheme);
        const auto requireDescriptionFonts = [&] {
            for (const auto* name :
                 {"screenshotHistorySourceBadge", "screenshotHistoryEntrySummary",
                  "screenshotHistoryEntryMetadata"}) {
                const auto labels = page.findChildren<QLabel*>(QString::fromLatin1(name));
                require(!labels.isEmpty() &&
                            labels.size() ==
                                page.findChildren<adqt::widgets::AdCheckbox*>(
                                        QStringLiteral("screenshotHistoryEntrySelection"))
                                    .size(),
                        "every materialized screenshot entry exposes all three description labels");
                for (const auto* label : labels) {
                    require(label->font().pixelSize() == scheme.metricAlias.fontSizeSM &&
                                label->font().weight() == QFont::Normal &&
                                label->font().hintingPreference() == QFont::PreferNoHinting,
                            "screenshot descriptions use small theme text and inherited hinting");
                }
            }
            const auto timestamps = page.findChildren<adqt::widgets::AdCheckbox*>(
                QStringLiteral("screenshotHistoryEntrySelection"));
            for (const auto* timestamp : timestamps) {
                require(timestamp->font().pixelSize() == scheme.metricAlias.fontSizeLG &&
                            timestamp->font().weight() == QFont::DemiBold,
                        "screenshot timestamps retain their heading text style");
            }
        };
        flushEvents();
        requireDescriptionFonts();
        inheritedFont.setPointSizeF(24);
        inheritedFont.setWeight(QFont::Bold);
        host.setFont(inheritedFont);
        flushEvents();
        requireDescriptionFonts();
        source.setRecords(historyRecords(static_cast<int>(source.records().size()) + 1));
        page.refresh();
        flushEvents();
        requireDescriptionFonts();
    }
}

void historyThemeChangesDoNotRestyleTwice() {
    auto& themeManager = snow_shot::presentation::styles::ThemeManager::instance();
    themeManager.setThemeAppearance(snow_shot::presentation::styles::ThemeAppearance::Light);
    MutableHistoryDataSource source;
    source.setRecords(historyRecords(2));
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(980, 640);
    page.show();
    flushEvents();
    auto* badge = page.findChild<QLabel*>(QStringLiteral("screenshotHistorySourceBadge"));
    require(badge != nullptr, "the history theme regression needs a seeded source badge");
    StyleChangeRecorder recorder;
    badge->installEventFilter(&recorder);
    for (const auto appearance : {snow_shot::presentation::styles::ThemeAppearance::Dark,
                                  snow_shot::presentation::styles::ThemeAppearance::Light}) {
        const QString previous = badge->styleSheet();
        recorder.styles.clear();
        themeManager.setThemeAppearance(appearance);
        require(recorder.styles.size() == 1 && recorder.styles.first() != previous,
                "an unskinned history theme change must apply each source badge exactly once");
    }
    QWidget unrelated;
    adqt::theme::ThemeOverride overrideValue;
    overrideValue.backgroundOpacity = 0.4;
    auto& controlTheme = adqt::theme::ThemeManager::instance();
    recorder.styles.clear();
    controlTheme.setScopeOverride(&unrelated, overrideValue);
    controlTheme.clearScopeOverride(&unrelated);
    require(recorder.styles.isEmpty(),
            "an unrelated skin must not restyle unskinned history source badges");
}

void historyRowsRespectSkinMask() {
    MutableHistoryDataSource source;
    auto records = historyRecords(2);
    records[0].favorite = true;
    source.setRecords(records);
    SkinBackdrop backdrop;
    backdrop.resize(980, 640);
    ScreenshotHistoryPageWidget page(&source, &backdrop);
    page.resize(backdrop.size());
    backdrop.show();
    page.show();
    flushEvents();
    auto* row = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-0"));
    require(row != nullptr && row->width() > 100, "seeded history mask fixture has a visible row");
    const QColor fill = snow_shot::presentation::styles::ThemeManager::instance()
                            .themeColorScheme()
                            .map.colorBgContainer;
    auto& manager = adqt::theme::ThemeManager::instance();
    for (const qreal opacity : {0.4, 0.0, 1.0}) {
        adqt::theme::ThemeOverride overrideValue;
        overrideValue.backgroundOpacity = opacity;
        manager.setScopeOverride(&backdrop, overrideValue);
        flushEvents();
        QImage rendered(backdrop.size(), QImage::Format_ARGB32_Premultiplied);
        rendered.fill(Qt::transparent);
        backdrop.render(&rendered);
        const QPoint sample = row->mapTo(&backdrop, QPoint(row->width() / 2, 5));
        const QColor actual = rendered.pixelColor(sample);
        const qreal alpha = static_cast<qreal>(fill.alphaF()) * opacity;
        require(std::abs(actual.red() -
                         qRound(fill.red() * alpha + backdrop.color.red() * (1 - alpha))) <= 1 &&
                    std::abs(actual.green() - qRound(fill.green() * alpha +
                                                     backdrop.color.green() * (1 - alpha))) <= 1 &&
                    std::abs(actual.blue() - qRound(fill.blue() * alpha +
                                                    backdrop.color.blue() * (1 - alpha))) <= 1,
                "history row background must paint one mask and expose the backdrop at zero");
        const QString reviewDirectory = qEnvironmentVariable("SNOW_SKIN_PAGE_REVIEW_DIR");
        if (!reviewDirectory.isEmpty()) {
            require(QDir().mkpath(reviewDirectory), "create seeded history review directory");
            require(rendered.save(QDir(reviewDirectory)
                                      .filePath(QStringLiteral("seeded-history-mask-%1.png")
                                                    .arg(qRound(opacity * 100)))),
                    "save seeded history skin review");
        }
    }
    manager.clearScopeOverride(&backdrop);
}

class PreviewHistoryDataSource final : public MutableHistoryDataSource {
  public:
    bool holdAssetRequests = false;
    QVector<QString> requested;
    QVector<std::pair<QString, quint64>> resultRequests;
    bool supportsAsyncDisplayAssets() const override {
        return true;
    }
    void requestDisplayAssets(const QVector<storage::CaptureHistoryRecord>& records,
                              quint64 generation) override {
        QVector<ScreenshotHistoryAssetResolution> resolutions;
        for (const auto& record : records) {
            requested.push_back(record.id);
            resolutions.push_back({record.id, assets.value(record.id)});
        }
        if (holdAssetRequests)
            return;
        QTimer::singleShot(0, this, [this, generation, resolutions] {
            emit displayAssetsReady(generation, resolutions);
        });
    }
    void requestResultImage(const storage::CaptureHistoryRecord& record,
                            quint64 generation) override {
        resultRequests.append({record.id, generation});
    }
};

void favoritesFollowTheEntryAcrossViewsAndFilters() {
    using history_grid_test::clickAt;
    using history_sticky_test::settleLayout;
    using storage::HistoryViewMode;
    const storage::InterfaceSettings settings;
    const auto originalMode = settings.screenshotHistoryViewMode();
    const auto originalSize = settings.screenshotHistoryPageSize();
    const auto restore = qScopeGuard([&] {
        settings.setScreenshotHistoryViewMode(originalMode);
        settings.setScreenshotHistoryPageSize(originalSize);
    });
    settings.setScreenshotHistoryViewMode(HistoryViewMode::List);
    settings.setScreenshotHistoryPageSize(10);
    MutableHistoryDataSource source;
    auto records = historyRecords(12);
    records[1].favorite = true;
    records[10].favorite = true;
    records[10].createdUtc = records[0].createdUtc.addDays(-2);
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(980, 760);
    page.show();
    settleLayout();
    const QString prefix = QStringLiteral("screenshotHistory");
    const QString starName = prefix + QStringLiteral("Favorite");
    auto* favorites =
        page.findChild<adqt::widgets::AdSegmented*>(prefix + QStringLiteral("FavoriteFilter"));
    auto* views = page.findChild<adqt::widgets::AdSegmented*>(prefix + QStringLiteral("ViewMode"));
    auto* sources = page.findChild<adqt::widgets::AdSelect*>();
    auto* dates = page.findChild<adqt::widgets::AdDateRangePicker*>();
    auto* pages = page.findChild<adqt::widgets::AdPagination*>();
    require(favorites && views && sources && dates && pages &&
                favorites->optionLabel(0) == QStringLiteral("All") &&
                favorites->optionLabel(1) == QStringLiteral("Favorites") &&
                favorites->currentIndex() == 0 && favorites->geometry().right() < sources->x() &&
                pages->total() == records.size(),
            "All is the default segment to the left of the source filter");
    auto* row = page.findChild<QFrame*>(prefix + QStringLiteral("Entry-record-0"));
    require(row, "first list entry is visible");
    auto* selection = row->findChild<adqt::widgets::AdCheckbox*>();
    QPointer<adqt::widgets::AdButton> star = row->findChild<adqt::widgets::AdButton*>(starName);
    require(star && selection && star->x() > selection->geometry().right() && !star->isChecked() &&
                star->buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Text &&
                star->iconRef().isValid() &&
                star->accessibleName() == QStringLiteral("Add to Favorites"),
            "an unstarred entry has an accessible, borderless star beside the timestamp");
    const auto* outline = star->iconRef().descriptor();
    const auto buttonSize = star->size();
    const auto assetsBefore = source.displayAssetRequests;
    clickAt(star, star->rect().center());
    settleLayout();
    require(star && star->isChecked() && !selection->isChecked() && source.records()[0].favorite &&
                star->iconRef().isValid() && star->iconRef().descriptor() != outline &&
                star->toolTip() == QStringLiteral("Remove from Favorites") &&
                source.displayAssetRequests == assetsBefore,
            "starring an entry preserves its existing card, assets and selection");
    clickAt(selection, selection->rect().center(), Qt::MiddleButton);
    settleLayout();
    require(star->isChecked() && !selection->isChecked(),
            "checkbox stays outside the entry gesture");
    clickAt(row, {3, 3}, Qt::MiddleButton);
    settleLayout();
    require(!star->isChecked() && !selection->isChecked(),
            "middle-clicking list padding removes a star");
    auto* summary = row->findChild<QLabel*>(prefix + QStringLiteral("EntrySummary"));
    require(summary, "the card has a summary in its selectable details area");
    clickAt(summary, summary->rect().center(), Qt::MiddleButton);
    settleLayout();
    require(star->isChecked() && !selection->isChecked(),
            "middle-clicking the details area adds a star without selecting the row");

    pages->setCurrentPage(2);
    settleLayout();
    favorites->setCurrentIndex(1);
    settleLayout();
    require(pages->currentPage() == 1 && pages->total() == 3,
            "Favorites filters before pagination");
    sources->setCurrentValues({QStringLiteral("clipboard")});
    require(pages->total() == 2, "source filtering narrows favorites");
    const QDate today = records[0].createdUtc.toLocalTime().date();
    dates->setRange(today, today);
    require(pages->total() == 1, "date filtering narrows favorites too");
    views->setCurrentValue(QVariant::fromValue(HistoryViewMode::Grid));
    settleLayout();
    auto* tile = history_grid_test::tile(page, prefix, records[0].id);
    require(tile, "the matching favorite follows the user to Grid");
    star = tile->findChild<adqt::widgets::AdButton*>(starName);
    selection = tile->findChild<adqt::widgets::AdCheckbox*>();
    require(star && star->isChecked() && star->x() > tile->width() / 2 && star->y() < 10 &&
                star->buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Text &&
                star->size() == buttonSize && selection &&
                !selection->geometry().intersects(star->geometry()),
            "Grid shows the same borderless star at the same size, clear of selection");
    selection->click();
    clickAt(tile, tile->rect().center(), Qt::MiddleButton);
    settleLayout();
    require(!source.records()[0].favorite && pages->total() == 0,
            "removing the last matching favorite clears the results");
    require(!page.findChild<adqt::widgets::AdButton*>(prefix + QStringLiteral("DeleteSelected"))
                    ->isEnabled() &&
                page.findChild<QLabel*>(prefix + QStringLiteral("SelectionSummary"))->text() ==
                    QStringLiteral("Selected 0 items"),
            "removing a favorite drops its hidden selection");
    favorites->setCurrentIndex(0);
    settleLayout();
    tile = history_grid_test::tile(page, prefix, records[0].id);
    require(tile, "removing a star keeps the original screenshot under All");
    star = tile->findChild<adqt::widgets::AdButton*>(starName);
    require(star && !star->isChecked(), "Grid updates the star after a filter change");
    clickAt(star, star->rect().center());
    settleLayout();
    require(star && star->isChecked() &&
                !tile->findChild<adqt::widgets::AdCheckbox*>()->isChecked(),
            "clicking the top-right star toggles the favorite without selecting the tile");
}

void favoriteDeletionChecksAllPages() {
    using history_sticky_test::settleLayout;
    const storage::InterfaceSettings settings;
    const auto oldSize = settings.screenshotHistoryPageSize();
    const auto restore = qScopeGuard([&] { settings.setScreenshotHistoryPageSize(oldSize); });
    settings.setScreenshotHistoryPageSize(10);
    MutableHistoryDataSource source;
    auto records = historyRecords(11);
    records[0].favorite = true;
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(1000, 800);
    page.show();
    settleLayout();
    const QString prefix = QStringLiteral("screenshotHistory");
    auto* selected =
        page.findChild<adqt::widgets::AdButton*>(prefix + QStringLiteral("DeleteSelected"));
    auto* popup = page.findChild<adqt::widgets::AdPopconfirm*>(
        prefix + QStringLiteral("DeleteSelectedConfirm"));
    const auto modal = [&] {
        settleLayout();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        auto* dialog =
            page.findChild<adqt::widgets::AdModal*>(prefix + QStringLiteral("DeleteModal"));
        require(dialog && dialog->isOpen() &&
                    dialog->text().contains(QStringLiteral("important content")) &&
                    !popup->isVisible(),
                "a favorite requires a single modal with an explicit warning");
        return dialog;
    };
    const auto select = [&](int index) {
        auto* row = page.findChild<QFrame*>(prefix + QStringLiteral("Entry-") + records[index].id);
        require(row, "selection spans two pages");
        row->findChild<adqt::widgets::AdCheckbox*>()->click();
    };
    select(0);
    page.findChild<adqt::widgets::AdPagination*>()->setCurrentPage(2);
    settleLayout();
    select(10);
    selected->click();
    modal()->reject();
    settleLayout();
    require(source.removedBatches.isEmpty() && selected->isEnabled(),
            "cancel preserves both selections");
    selected->click();
    modal()->accept();
    settleLayout();
    require(source.removedBatches == QVector<QVector<QString>>{{records[0].id, records[10].id}},
            "confirming the mixed batch deletes only the two chosen records");
    page.findChild<adqt::widgets::AdSelect*>()->setCurrentValues({QStringLiteral("pinned")});
    page.findChild<adqt::widgets::AdButton*>(prefix + QStringLiteral("DeleteAll"))->click();
    modal()->accept();
    require(source.clearRequests == 1, "Delete all warns even when a filter hides the favorite");
}

void cardsDragSelectedRecords() {
    using namespace history_drag_test;
    const storage::InterfaceSettings settings;
    const auto originalMode = settings.screenshotHistoryViewMode();
    const int originalPageSize = settings.screenshotHistoryPageSize();
    const auto restore = qScopeGuard([&] {
        settings.setScreenshotHistoryViewMode(originalMode);
        settings.setScreenshotHistoryPageSize(originalPageSize);
    });
    settings.setScreenshotHistoryViewMode(storage::HistoryViewMode::List);
    settings.setScreenshotHistoryPageSize(10);
    QTemporaryDir directory;
    MutableHistoryDataSource source;
    auto records = historyRecords(11);
    QImage finalImage(401, 213, QImage::Format_RGB32);
    finalImage.setColorSpace(QColorSpace::SRgb);
    finalImage.fill(Qt::red);
    QImage display(500, 300, QImage::Format_RGB32);
    display.fill(Qt::blue);
    const auto finalPath = directory.filePath(QStringLiteral("final.png"));
    const auto displayPath = directory.filePath(QStringLiteral("display.png"));
    require(finalImage.save(finalPath) && display.save(displayPath), "save card drag fixtures");
    for (int i : {0, 1, 10}) {
        auto& record = records[i];
        auto& assets = source.assets[record.id];
        assets.recordId = record.id;
        storage::CaptureHistoryDisplayRecord monitor;
        monitor.stableId = QStringLiteral("monitor");
        monitor.imageSize = display.size();
        record.displays.push_back(monitor);
        assets.displays.push_back(
            {record.id, monitor.stableId, {}, display.size(), QUrl::fromLocalFile(displayPath)});
        if (i != 1) {
            record.result = storage::CaptureHistoryResultRecord{finalImage.size(), 100};
            assets.result = storage::CaptureHistoryResultAsset{record.id, finalImage.size(),
                                                               QUrl::fromLocalFile(finalPath)};
        }
    }
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(1000, 900);
    page.show();
    page.setActive(true);
    history_sticky_test::settleLayout();
    const auto card = [&](int index) {
        return page.findChild<QFrame*>(
            QStringLiteral("screenshotHistoryEntry-record-%1").arg(index));
    };
    auto* row = card(0);
    require(row && card(1), "the first page's drag fixture cards are materialized");
    auto* checkbox = row->findChild<adqt::widgets::AdCheckbox*>();
    auto* edit =
        row->findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryEntryEdit"));
    auto* batch =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryBatchActions"));
    require(checkbox && edit && batch, "the history page provides selection and editing controls");
    QStringList edits;
    QObject::connect(&page, &ScreenshotHistoryPageWidget::editRequested, &page,
                     [&](const QString& id) { edits.append(id); });
    const QPoint padding(3, 3);
    history_grid_test::clickAt(row, padding);
    require(checkbox->isChecked() && batch->isEnabled() && edits.isEmpty(),
            "clicking screenshot card padding selects the record for batch actions");
    mouse(row, QEvent::MouseButtonDblClick, padding);
    mouse(row, QEvent::MouseButtonRelease, padding);
    require(edits.isEmpty(), "double-clicking a screenshot card does not request editing");
    const bool selected = checkbox->isChecked();
    history_grid_test::clickAt(edit, edit->rect().center());
    require(edits == QStringList{records[0].id} && checkbox->isChecked() == selected,
            "the Edit button still edits its record without changing selection");
    checkbox->setChecked(true);
    auto* pagination = page.findChild<adqt::widgets::AdPagination*>();
    pagination->setCurrentPage(2);
    history_sticky_test::settleLayout();
    require(card(10), "the cross-page drag fixture is materialized");
    auto* other = card(10)->findChild<adqt::widgets::AdCheckbox*>();
    history_grid_test::clickAt(other, other->rect().center());
    require(other->isChecked(), "clicking the checkbox selects its record once");
    pagination->setCurrentPage(1);
    history_sticky_test::settleLayout();
    row = card(0);
    require(row, "the first selected card is materialized again");
    checkbox = row->findChild<adqt::widgets::AdCheckbox*>();
    QList<QVector<storage::CaptureHistoryRecord>> requests;
    QPointer<QObject> gesture;
    QObject::connect(
        &page, &ScreenshotHistoryPageWidget::imageDragRequested, &page,
        [&](QObject* active, const snow_shot::presentation::HistoryExportEntries& entries) {
            gesture = active;
            requests.append(std::get<QVector<storage::CaptureHistoryRecord>>(entries));
        });
    auto* carousel = row->findChild<adqt::widgets::AdCarousel*>();
    carousel->setTransitionDuration(0);
    auto* preview = row->findChildren<adqt::widgets::AdImage*>().front();
    const QPoint center = preview->rect().center();
    mouse(preview, QEvent::MouseButtonPress, center);
    mouse(preview, QEvent::MouseMove, center - QPoint(90, 0));
    mouse(preview, QEvent::MouseButtonRelease, center - QPoint(90, 0));
    require(waitFor([&] { return carousel->currentIndex() == 1; }) && requests.isEmpty() &&
                checkbox->isChecked(),
            "a horizontal swipe switches slides without changing selection");
    auto* summary = row->findChild<QLabel*>(QStringLiteral("screenshotHistoryEntrySummary"));
    auto* details = summary->parentWidget();
    const QPoint origin = summary->mapTo(details, summary->rect().center());
    require(row->cursor().shape() == Qt::PointingHandCursor &&
                details->cursor().shape() == checkbox->cursor().shape(),
            "screenshot card padding and details use the checkbox's pointing hand");
    history_grid_test::clickAt(details, origin);
    require(!checkbox->isChecked() && batch->isEnabled(),
            "clicking screenshot details deselects only this record");
    mouse(details, QEvent::MouseButtonPress, origin);
    mouse(details, QEvent::MouseMove, origin + QPoint(QApplication::startDragDistance() - 1, 0));
    mouse(details, QEvent::MouseButtonRelease, origin);
    require(requests.isEmpty() && checkbox->isChecked(),
            "sub-threshold movement on screenshot details selects without dragging");
    start(details, origin);
    require(requests.size() == 1 && gesture && checkbox->isChecked() &&
                requests.last() == QVector<storage::CaptureHistoryRecord>{records[0], records[10]},
            "dragging detail text requests both selected screenshots in record order");
    mouse(details, QEvent::MouseMove, origin + QPoint(60, 0));
    mouse(details, QEvent::MouseButtonRelease, origin);
    require(!gesture && requests.size() == 1, "one press requests a drag and release retires it");
    checkbox->click();
    start(row, QPoint(3, 3));
    require(requests.size() == 2 && !checkbox->isChecked() &&
                requests.last() == QVector<storage::CaptureHistoryRecord>{records[0]},
            "an unchecked card requests only its own screenshot");
    mouse(row, QEvent::MouseButtonRelease, QPoint(3, 3));

    for (auto* control : {static_cast<QWidget*>(checkbox),
                          static_cast<QWidget*>(row->findChild<adqt::widgets::AdButton*>())}) {
        mouse(control, QEvent::MouseButtonPress, control->rect().center());
        const auto outside = control->mapFromGlobal(row->mapToGlobal(QPoint(3, 3)));
        mouse(control, QEvent::MouseMove, outside);
        mouse(control, QEvent::MouseButtonRelease, outside);
    }
    start(card(1), QPoint(3, 3));
    mouse(card(1), QEvent::MouseButtonRelease, QPoint(3, 3));
    require(requests.size() == 2, "controls and unselected display-only cards do not drag");
    card(1)->findChild<adqt::widgets::AdCheckbox*>()->setChecked(true);
    start(card(1), QPoint(3, 3));
    require(requests.size() == 3 &&
                requests.last() == QVector<storage::CaptureHistoryRecord>{records[1], records[10]},
            "the exporter receives every selected record, including a missing final image");
    mouse(card(1), QEvent::MouseButtonRelease, QPoint(3, 3));
}

void continuousHistoryPreview() {
    QTemporaryDir directory;
    PreviewHistoryDataSource source;
    auto records = historyRecords(15);
    for (auto& record : records) {
        const QString path = directory.filePath(record.id + QStringLiteral(".png"));
        QImage image(32, 24, QImage::Format_RGB32);
        image.fill(Qt::red);
        require(image.save(path), "save preview fixture");
        record.result = storage::CaptureHistoryResultRecord{image.size(), 100};
        storage::CaptureHistoryAssetSet assets;
        assets.recordId = record.id;
        assets.result =
            storage::CaptureHistoryResultAsset{record.id, image.size(), QUrl::fromLocalFile(path)};
        source.assets.insert(record.id, assets);
    }
    storage::CaptureHistoryDisplayRecord display;
    display.stableId = QStringLiteral("monitor");
    display.name = QStringLiteral("Monitor");
    records.front().displays.push_back(display);
    auto& firstAssets = source.assets[records.front().id];
    firstAssets.displays.push_back({records.front().id, display.stableId, display.name,
                                    QSize(32, 24), firstAssets.result->localFileUrl});
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(980, 640);
    page.setActive(true);
    page.show();
    for (int index = 0; index < 5; ++index)
        flushEvents();
    auto* viewer = page.findChild<adqt::widgets::AdImageViewer*>();
    require(viewer && viewer->rowCount() == 16,
            "history preview includes all filtered records and their display images");
    const auto images =
        page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-0"))
            ->findChildren<adqt::widgets::AdImage*>(QStringLiteral("screenshotHistoryImage"));
    require(images.size() == 2 &&
                std::all_of(images.cbegin(), images.cend(),
                            [viewer](auto* image) { return image->viewer() == viewer; }) &&
                std::any_of(images.cbegin(), images.cend(),
                            [](auto* image) { return image->previewRow() == 0; }) &&
                std::any_of(images.cbegin(), images.cend(),
                            [](auto* image) { return image->previewRow() == 1; }),
            "history thumbnails share the continuous viewer and start at the clicked image");
    viewer->openAt(0);
    viewer->activate(1);
    require(viewer->currentRow() == 1 &&
                viewer->itemAt(1).source.fragment() == QStringLiteral("display:monitor"),
            "history next preserves display previews within a record");
    viewer->activate(1);
    require(viewer->currentRow() == 2 && viewer->itemAt(2).source.path() == records[1].id,
            "history next continues into the next record");
    viewer->activate(-1);
    require(viewer->currentRow() == 1, "history previous returns to the preceding image");
    viewer->openAt(10);
    viewer->activate(1);
    flushEvents();
    require(viewer->currentRow() == 11 && viewer->itemAt(11).source.path() == records[10].id,
            "history next crosses the pagination boundary");
    auto* reply = viewer->imageLoader()->load(viewer->itemAt(11).source, {}, &page);
    QElapsedTimer timer;
    timer.start();
    while (!reply->isFinished() && timer.elapsed() < 5000)
        flushEvents();
    require(reply->isSuccessful() && reply->image().size() == QSize(32, 24) &&
                source.requested.contains(records[10].id),
            "off-page history previews resolve asynchronously and load full images");
    delete reply;
    auto* canceled = viewer->imageLoader()->load(viewer->itemAt(12).source, {}, &page);
    canceled->abort();
    flushEvents();
    require(canceled->isFinished() && !canceled->isSuccessful(),
            "canceled history preview cannot become a successful late reply");
    delete canceled;
    viewer->close();
    source.requested.clear();
    viewer->setCurrentRow(15);
    flushEvents();
    require(!source.requested.contains(records.last().id),
            "a closed history viewer must not resolve off-page image assets");
    auto* pagination = page.findChild<adqt::widgets::AdPagination*>();
    pagination->setCurrentPage(2);
    for (int index = 0; index < 5; ++index)
        flushEvents();
    auto* secondPageImage =
        page.findChild<adqt::widgets::AdImage*>(QStringLiteral("screenshotHistoryImage"));
    require(secondPageImage && secondPageImage->previewRow() == 11,
            "second-page history thumbnail opens its absolute image row");
    auto* filter = page.findChild<adqt::widgets::AdSelect*>();
    filter->setCurrentValues({QStringLiteral("clipboard")});
    flushEvents();
    require(viewer->rowCount() == 9 && viewer->itemAt(2).source.path() == records[2].id,
            "continuous history respects active source filters");
    viewer->openAt(0);
    records.removeFirst();
    source.setRecords(records);
    page.refresh();
    require(!viewer->isVisible() && viewer->rowCount() == 7,
            "history refresh closes stale preview and removes deleted images");
}

QList<adqt::widgets::AdCheckbox*> entryCheckboxes(ScreenshotHistoryPageWidget& page) {
    return page.findChildren<adqt::widgets::AdCheckbox*>(
        QStringLiteral("screenshotHistoryEntrySelection"));
}

QString entryId(adqt::widgets::AdCheckbox* checkbox) {
    QWidget* entry = checkbox != nullptr && checkbox->parentWidget() != nullptr
                         ? checkbox->parentWidget()->parentWidget()
                         : nullptr;
    const QString prefix = QStringLiteral("screenshotHistoryEntry-");
    return entry != nullptr && entry->objectName().startsWith(prefix)
               ? entry->objectName().mid(prefix.size())
               : QString();
}

int verticalLayoutGap(QWidget& root, QWidget* upper, QWidget* lower) {
    const int upperBottom = upper->mapTo(&root, QPoint(0, upper->height())).y();
    const int lowerTop = lower->mapTo(&root, QPoint()).y();
    return lowerTop - upperBottom;
}

int colorDistance(const QColor& first, const QColor& second) {
    return std::max({std::abs(first.red() - second.red()), std::abs(first.green() - second.green()),
                     std::abs(first.blue() - second.blue()),
                     std::abs(first.alpha() - second.alpha())});
}

void requireUniformEntryBorder(QWidget* entry) {
    constexpr qreal devicePixelRatio = 2.0;
    const QSize pixelSize(qRound(entry->width() * devicePixelRatio),
                          qRound(entry->height() * devicePixelRatio));
    QImage rendered(pixelSize, QImage::Format_ARGB32_Premultiplied);
    rendered.setDevicePixelRatio(devicePixelRatio);
    rendered.fill(Qt::transparent);
    QPainter painter(&rendered);
    entry->render(&painter, QPoint(), QRegion(), QWidget::DrawChildren);
    painter.end();

    const int centerX = rendered.width() / 2;
    const int centerY = rendered.height() / 2;
    constexpr int profileDepth = 8;
    for (int offset = 0; offset < profileDepth; ++offset) {
        const QColor top = rendered.pixelColor(centerX, offset);
        const QColor bottom = rendered.pixelColor(centerX, rendered.height() - 1 - offset);
        const QColor left = rendered.pixelColor(offset, centerY);
        const QColor right = rendered.pixelColor(rendered.width() - 1 - offset, centerY);
        require(colorDistance(top, bottom) <= 2 && colorDistance(top, left) <= 2 &&
                    colorDistance(top, right) <= 2,
                "history entry borders must have uniform device-pixel stroke profiles");
    }

    // Sample inside the one-logical-pixel stroke at this device scale.
    const QColor stroke = rendered.pixelColor(centerX, qFloor(0.5 * devicePixelRatio));
    const QColor fill = rendered.pixelColor(centerX, qRound(8.0 * devicePixelRatio));
    require(colorDistance(stroke, fill) > 2,
            "history entries must visibly paint a border around the container fill");
}

void triggerBatchStitch(adqt::widgets::AdButton* trigger) {
    trigger->click();
    QCoreApplication::processEvents();
    auto* menu = trigger->window()->findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotHistoryBatchActionsMenu"));
    require(menu && menu->isPopupVisible(), "Batch Actions opens its menu");
    menu->setActiveAction(menu->actions().first());
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(menu, &enter);
    QCoreApplication::processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}

void entriesUseBordersAndSupportCrossPageSelection() {
    MutableHistoryDataSource dataSource;
    const QVector<storage::CaptureHistoryRecord> records = historyRecords(12);
    dataSource.setRecords(records);
    ScreenshotHistoryPageWidget page(&dataSource, nullptr);
    page.resize(900, 720);
    page.show();
    page.setActive(true);
    flushEvents();

    auto checkboxes = entryCheckboxes(page);
    require(!checkboxes.isEmpty() && checkboxes.size() < 10,
            "the first history page creates title checkboxes only near the viewport");
    require(page.findChildren<QWidget*>(QStringLiteral("screenshotHistoryEntryDivider")).isEmpty(),
            "history entries must not retain divider widgets after restoring record borders");
    for (adqt::widgets::AdCheckbox* checkbox : checkboxes) {
        QWidget* entry = checkbox->parentWidget()->parentWidget();
        auto* frame = qobject_cast<QFrame*>(entry);
        require(frame != nullptr && frame->frameShape() == QFrame::NoFrame,
                "history entry borders must be custom-painted instead of using QFrame strokes");
        require(!checkbox->text().isEmpty() && !entryId(checkbox).isEmpty(),
                "history title checkboxes must retain the timestamp and record identity");
    }
    requireUniformEntryBorder(checkboxes.first()->parentWidget()->parentWidget());

    auto* filters = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryFilters"));
    auto* selectionBar = page.findChild<QWidget*>(QStringLiteral("screenshotHistorySelectionBar"));
    auto* selectionPanel =
        page.findChild<QWidget*>(QStringLiteral("screenshotHistorySelectionPanel"));
    auto* selectionActions =
        page.findChild<QWidget*>(QStringLiteral("screenshotHistorySelectionActions"));
    auto* summary = page.findChild<QLabel*>(QStringLiteral("screenshotHistorySelectionSummary"));
    auto* deleteSelected =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryDeleteSelected"));
    auto* selectAll =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistorySelectAll"));
    auto* batchActions =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryBatchActions"));
    auto* deselectAll =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryDeselectAll"));
    auto* pagination =
        page.findChild<adqt::widgets::AdPagination*>(QStringLiteral("screenshotHistoryPagination"));
    auto* sourceFilter =
        page.findChild<adqt::widgets::AdSelect*>(QStringLiteral("screenshotHistorySourceFilter"));
    auto* dateFilter = page.findChild<adqt::widgets::AdDateRangePicker*>(
        QStringLiteral("screenshotHistoryDateRangeFilter"));
    require(filters != nullptr && selectionBar != nullptr && selectionPanel != nullptr &&
                selectionActions != nullptr && summary != nullptr && deleteSelected != nullptr &&
                selectAll != nullptr && batchActions != nullptr && deselectAll != nullptr &&
                pagination != nullptr && sourceFilter != nullptr && dateFilter != nullptr,
            "history selection controls must be discoverable");
    const auto selectionIsEmpty = [&] {
        return selectionBar->isVisible() && summary->text() == QStringLiteral("Selected 0 items") &&
               batchActions->isVisible() && !batchActions->isEnabled() &&
               !deleteSelected->isEnabled() && !deselectAll->isEnabled();
    };
    require(selectionIsEmpty() && selectAll->isEnabled(),
            "the inline selection bar starts with only Select all enabled");
    QWidget* firstEntry = checkboxes.first()->parentWidget()->parentWidget();
    require(verticalLayoutGap(page, filters, firstEntry) > 0,
            "history entries must retain a gap below the filters when selection is empty");
    require(!deleteSelected->contentPaddingEnabled() && !selectAll->contentPaddingEnabled() &&
                !batchActions->contentPaddingEnabled() && !deselectAll->contentPaddingEnabled(),
            "selection actions use text-sized links");
    require(selectionActions->layout()->indexOf(batchActions) + 1 ==
                selectionActions->layout()->indexOf(selectAll),
            "Batch Actions must appear immediately to the left of Select all");
    require(deleteSelected->buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Link &&
                deleteSelected->accentRole() == adqt::widgets::AdButton::AccentRole::Danger &&
                selectAll->buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Link &&
                batchActions->buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Link &&
                deselectAll->buttonStyle() == adqt::widgets::AdButton::ButtonStyle::Link,
            "selection actions must use link styling with a danger Delete action");

    adqt::widgets::AdCheckbox* firstCheckbox = checkboxes.first();
    auto* scrollArea =
        page.findChild<adqt::widgets::AdScrollArea*>(QStringLiteral("screenshotHistoryScrollArea"));
    require(scrollArea != nullptr && scrollArea->verticalScrollBar()->maximum() > 0,
            "selection performance test requires a scrollable history page");
    scrollArea->verticalScrollBar()->setValue(
        std::min(100, scrollArea->verticalScrollBar()->maximum()));
    flushEvents();
    const int assetRequestsBeforeSelection = dataSource.displayAssetRequests;
    const int scrollPositionBeforeSelection = scrollArea->verticalScrollBar()->value();
    firstCheckbox->click();
    flushEvents();
    require(selectionBar->isVisible() && summary->text() == QStringLiteral("Selected 1 item"),
            "selecting one entry must show the singular selection summary");
    require(batchActions->isVisible() && batchActions->text() == QStringLiteral("Batch actions") &&
                !batchActions->toolTip().isEmpty() && !batchActions->accessibleName().isEmpty(),
            "one selected screenshot exposes an accessible Batch Actions menu");
    QVector<QVector<storage::CaptureHistoryRecord>> imageStitchingRequests;
    QObject::connect(&page, &ScreenshotHistoryPageWidget::stitchImagesRequested, &page,
                     [&imageStitchingRequests](const auto& selected) {
                         imageStitchingRequests.append(selected);
                     });
    triggerBatchStitch(batchActions);
    require(imageStitchingRequests.size() == 1 &&
                imageStitchingRequests.first() == QVector{records.first()},
            "Collage emits the selected complete history record");
    auto* countLabel = page.findChild<QLabel*>(QStringLiteral("screenshotHistoryCountLabel"));
    require(countLabel != nullptr &&
                countLabel->font().pixelSize() == summary->font().pixelSize() &&
                countLabel->font().weight() == summary->font().weight(),
            "selected history records keep the same text style as the page subtitle");
    require(verticalLayoutGap(page, filters, selectionPanel) > 0 &&
                verticalLayoutGap(page, selectionPanel, firstEntry) > 0,
            "the selection bar must preserve gaps below the filters and above the first entry");
    require(entryCheckboxes(page).first() == firstCheckbox &&
                dataSource.displayAssetRequests == assetRequestsBeforeSelection &&
                scrollArea->verticalScrollBar()->value() == scrollPositionBeforeSelection,
            "selection must not recreate entries, request assets, or reset scrolling");

    QTranslator chineseTranslator;
    require(chineseTranslator.load(QStringLiteral(":/i18n/snow_shot_zh_CN.qm")),
            "load the Simplified Chinese history translations");
    QCoreApplication::installTranslator(&chineseTranslator);
    flushEvents();
    QString translatedSummary = chineseTranslator.translate("ScreenshotHistoryPageWidget",
                                                            "Selected %n item(s)", nullptr, 1);
    translatedSummary.replace(QStringLiteral("%n"), QStringLiteral("1"));
    require(summary->text() == translatedSummary && firstCheckbox->isChecked(),
            "language changes must retranslate the summary without changing selection");
    QCoreApplication::removeTranslator(&chineseTranslator);
    flushEvents();
    require(summary->text() == QStringLiteral("Selected 1 item") && firstCheckbox->isChecked(),
            "removing a translator must restore English without changing selection");

    selectAll->click();
    flushEvents();
    require(summary->text() == QStringLiteral("Selected 10 items") && !selectAll->isEnabled(),
            "Select all must add only the current page and disable when that page is complete");

    pagination->setCurrentPage(2);
    flushEvents();
    checkboxes = entryCheckboxes(page);
    require(checkboxes.size() == 2 && summary->text() == QStringLiteral("Selected 10 items") &&
                selectionBar->isVisible(),
            "page navigation must carry selection while rendering only the new page");
    require(!checkboxes.first()->isChecked() && !checkboxes.last()->isChecked(),
            "Select all on page one must not select page two");
    checkboxes.first()->click();
    flushEvents();
    require(summary->text() == QStringLiteral("Selected 11 items"),
            "cross-page selection count must include the newly selected entry");
    triggerBatchStitch(batchActions);
    triggerBatchStitch(batchActions);
    require(imageStitchingRequests.size() == 3 && imageStitchingRequests.at(1).size() == 11 &&
                imageStitchingRequests.at(2) == imageStitchingRequests.at(1),
            "each Stitch Image activation independently emits all selections across pages");
    for (qsizetype index = 0; index < imageStitchingRequests.at(1).size(); ++index)
        require(imageStitchingRequests.at(1).at(index) == records.at(index),
                "collage inputs must preserve history list order and the complete record metadata");
    require(summary->text() == QStringLiteral("Selected 11 items") &&
                checkboxes.first()->isChecked(),
            "opening collages must leave the original history selection unchanged");

    pagination->setCurrentPage(1);
    flushEvents();
    checkboxes = entryCheckboxes(page);
    require(std::all_of(checkboxes.cbegin(), checkboxes.cend(),
                        [](const auto* checkbox) { return checkbox->isChecked(); }),
            "returning to a page must restore its selected checkboxes");
    pagination->setPageSize(20);
    flushEvents();
    require(summary->text() == QStringLiteral("Selected 11 items"),
            "page-size changes must preserve cross-page selection");

    deselectAll->click();
    flushEvents();
    checkboxes = entryCheckboxes(page);
    require(selectionIsEmpty() &&
                std::none_of(checkboxes.cbegin(), checkboxes.cend(),
                             [](const auto* checkbox) { return checkbox->isChecked(); }),
            "Deselect all must clear the complete cross-page selection");

    entryCheckboxes(page).first()->click();
    sourceFilter->setCurrentValues({QStringLiteral("clipboard")});
    flushEvents();
    require(selectionIsEmpty(), "changing the source filter must clear selection");
    sourceFilter->setCurrentValues({});
    flushEvents();
    entryCheckboxes(page).first()->click();
    dateFilter->setRange(QDate::currentDate(), QDate::currentDate());
    flushEvents();
    require(selectionIsEmpty(), "changing the date filter must clear selection");

    dateFilter->clear();
    flushEvents();
    pagination->setPageSize(10);
    pagination->setCurrentPage(1);
    flushEvents();
    checkboxes = entryCheckboxes(page);
    const QString removedSelectionId = entryId(checkboxes.first());
    checkboxes.first()->click();
    pagination->setCurrentPage(2);
    flushEvents();
    entryCheckboxes(page).first()->click();
    require(summary->text() == QStringLiteral("Selected 2 items"),
            "refresh-pruning fixture must begin with two selected records");
    QVector<storage::CaptureHistoryRecord> reducedRecords = records;
    reducedRecords.removeIf([&](const auto& record) { return record.id == removedSelectionId; });
    dataSource.setRecords(reducedRecords);
    page.refresh();
    flushEvents();
    require(summary->text() == QStringLiteral("Selected 1 item"),
            "refresh must prune selected IDs that no longer exist");

    deselectAll->click();
    dataSource.setRecords(records);
    page.refresh();
    pagination->setPageSize(10);
    pagination->setCurrentPage(1);
    flushEvents();
    selectAll->click();
    pagination->setCurrentPage(2);
    flushEvents();
    entryCheckboxes(page).first()->click();
    auto* confirmation = page.findChild<adqt::widgets::AdPopconfirm*>(
        QStringLiteral("screenshotHistoryDeleteSelectedConfirm"));
    require(confirmation != nullptr &&
                confirmation->text() == QStringLiteral("Delete 11 selected items?"),
            "bulk deletion confirmation must describe the complete cross-page selection");
    deleteSelected->click();
    flushEvents();
    require(confirmation->isVisible(), "ordinary batches keep the popconfirm");
    confirmation->button(adqt::widgets::AdPopconfirm::StandardButton::Cancel)->click();
    // AdPopconfirm queues the close after dispatching the button action.
    flushEvents();
    require(!confirmation->isVisible() && dataSource.removedBatches.isEmpty(),
            "canceling bulk deletion dismisses the prompt without submitting a batch");
    dataSource.acceptRemoval = false;
    deleteSelected->click();
    flushEvents();
    require(confirmation->isVisible(), "the selection can be reviewed again after canceling");
    confirmation->button(adqt::widgets::AdPopconfirm::StandardButton::Ok)->click();
    flushEvents();
    require(dataSource.removedBatches.size() == 1 && selectionBar->isVisible() &&
                summary->text() == QStringLiteral("Selected 11 items"),
            "a synchronously rejected batch must preserve the complete selection");
    dataSource.removedBatches.clear();
    dataSource.acceptRemoval = true;
    deleteSelected->click();
    flushEvents();
    confirmation->button(adqt::widgets::AdPopconfirm::StandardButton::Ok)->click();
    flushEvents();
    require(dataSource.removedBatches.size() == 1 && dataSource.removedBatches.first().size() == 11,
            "confirming bulk deletion must submit exactly one complete batch");
    for (qsizetype index = 0; index < dataSource.removedBatches.first().size(); ++index) {
        require(dataSource.removedBatches.first()[index] == records[index].id,
                "bulk deletion IDs must follow deterministic repository order");
    }
    require(selectionIsEmpty(), "an accepted bulk deletion request must clear selection");
}

void emptyStateRemainsVisibleAfterFilteringEmptyHistory() {
    MutableHistoryDataSource dataSource;
    ScreenshotHistoryPageWidget page(&dataSource, nullptr);
    page.resize(720, 600);
    page.show();
    page.setActive(true);
    flushEvents();

    auto* title = page.findChild<QLabel*>(QStringLiteral("screenshotHistoryEmptyTitle"));
    auto* description =
        page.findChild<QLabel*>(QStringLiteral("screenshotHistoryEmptyDescription"));
    auto* icon = page.findChild<QLabel*>(QStringLiteral("screenshotHistoryEmptyIcon"));
    auto* sourceFilter =
        page.findChild<adqt::widgets::AdSelect*>(QStringLiteral("screenshotHistorySourceFilter"));
    auto* dateFilter = page.findChild<adqt::widgets::AdDateRangePicker*>(
        QStringLiteral("screenshotHistoryDateRangeFilter"));
    require(title != nullptr && description != nullptr && icon != nullptr &&
                sourceFilter != nullptr && dateFilter != nullptr,
            "screenshot history page must expose its empty state and filters");
    require(page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryDeleteAll"))
                ->isEnabled(),
            "empty history must allow explicit cleanup of unmanaged files or a broken index");
    const auto requireCompleteEmptyState = [title, description, icon](const char* message) {
        require(title->isVisible() && description->isVisible() && icon->isVisible(), message);
        require(title->text() == QStringLiteral("No screenshot history") &&
                    description->text() ==
                        QStringLiteral("Copied or pinned screenshots will appear here"),
                "an empty repository must retain its unfiltered empty-state wording");
    };
    requireCompleteEmptyState(
        "an empty screenshot history must display the complete empty-state prompt");

    sourceFilter->setCurrentValues({QStringLiteral("clipboard")});
    flushEvents();
    requireCompleteEmptyState(
        "source filtering an empty screenshot history must preserve the empty-state prompt");

    const QDate today = QDate::currentDate();
    dateFilter->setRange(today, today);
    flushEvents();
    requireCompleteEmptyState(
        "date filtering an empty screenshot history must preserve the empty-state prompt");

    page.refresh();
    flushEvents();
    requireCompleteEmptyState(
        "refreshing filtered empty screenshot history must preserve the empty-state prompt");

    storage::CaptureHistoryRecord nonMatchingRecord;
    nonMatchingRecord.id = QStringLiteral("image-editing-record");
    nonMatchingRecord.createdUtc = QDateTime::currentDateTimeUtc();
    nonMatchingRecord.source = storage::CaptureHistorySource::OpenedInImageEditing;
    dataSource.setRecords({nonMatchingRecord});
    page.refresh();
    flushEvents();
    require(title->isVisible() && description->isVisible() && icon->isVisible(),
            "a non-empty history with no filtered matches must display the empty-state prompt");
    require(title->text() == QStringLiteral("No matching screenshots") &&
                description->text() ==
                    QStringLiteral("Change the source or date range to see more history"),
            "a reused empty layout must update its prompt when repository state changes");

    sourceFilter->setCurrentValues({QStringLiteral("image-editing")});
    flushEvents();
    auto* badge = page.findChild<QLabel*>(QStringLiteral("screenshotHistorySourceBadge"));
    require(!title->isVisible() && badge && badge->isVisible() &&
                badge->text() == QStringLiteral("Image editing"),
            "the Image editing filter displays the matching history entry and source label");

    nonMatchingRecord.id = QStringLiteral("open-with-record");
    nonMatchingRecord.source = storage::CaptureHistorySource::OpenedInAnotherApp;
    dataSource.setRecords({nonMatchingRecord});
    page.refresh();
    sourceFilter->setCurrentValues({QStringLiteral("open-in-another-app")});
    flushEvents();
    badge = page.findChild<QLabel*>(QStringLiteral("screenshotHistorySourceBadge"));
    require(!title->isVisible() && badge && badge->isVisible() &&
                badge->text() == QStringLiteral("Open in another app"),
            "the Open in another app filter matches its own history source");

    nonMatchingRecord.id = QStringLiteral("repeat-record");
    nonMatchingRecord.source = storage::CaptureHistorySource::RepeatLastCapture;
    dataSource.setRecords({nonMatchingRecord});
    page.refresh();
    sourceFilter->setCurrentValues({QStringLiteral("repeat-last-capture")});
    flushEvents();
    badge = page.findChild<QLabel*>(QStringLiteral("screenshotHistorySourceBadge"));
    require(!title->isVisible() && badge && badge->isVisible() &&
                badge->text() == QStringLiteral("Last screenshot selection"),
            "the repeat filter must find captures by their own source");

    dataSource.setRecords({});
    page.refresh();
    flushEvents();
    requireCompleteEmptyState(
        "an emptied repository must restore the unfiltered empty-state prompt");
}

void pageTextAndEmptyStateMatchPinnedWindowManagement() {
    MutableHistoryDataSource dataSource;
    ScreenshotHistoryPageWidget historyPage(&dataSource, nullptr);
    PinnedWindowManagementPageWidget pinnedPage;
    auto* historyIcon =
        historyPage.findChild<QLabel*>(QStringLiteral("screenshotHistoryEmptyIcon"));
    auto* pinnedIcon = pinnedPage.findChild<QLabel*>(QStringLiteral("pinnedManagementEmptyIcon"));
    require(historyIcon != nullptr && pinnedIcon != nullptr,
            "both management pages must expose their empty-state icons");
    auto* historyCount =
        historyPage.findChild<QLabel*>(QStringLiteral("screenshotHistoryCountLabel"));
    auto* pinnedCount = pinnedPage.findChild<QLabel*>(QStringLiteral("pinnedManagementCountLabel"));
    auto* historySelection =
        historyPage.findChild<QLabel*>(QStringLiteral("screenshotHistorySelectionSummary"));
    auto* pinnedSelection =
        pinnedPage.findChild<QLabel*>(QStringLiteral("pinnedManagementSelectionSummary"));
    require(historyCount != nullptr && pinnedCount != nullptr && historySelection != nullptr &&
                pinnedSelection != nullptr,
            "both management pages must expose their count and selection labels");

    for (const auto appearance : {snow_shot::presentation::styles::ThemeAppearance::Light,
                                  snow_shot::presentation::styles::ThemeAppearance::Dark}) {
        snow_shot::presentation::styles::ThemeStyleConfig config;
        config.appearance = appearance;
        const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme(config);
        historyPage.applyTheme(scheme);
        pinnedPage.applyTheme(scheme);
        require(!historyIcon->pixmap().isNull() &&
                    historyIcon->pixmap().toImage() == pinnedIcon->pixmap().toImage(),
                "the empty-state icon must use identical colors on both pages in each theme");
        for (QLabel* label : {historyCount, pinnedCount, historySelection, pinnedSelection}) {
            require(label->font().pixelSize() == scheme.metricAlias.fontSize &&
                        label->font().weight() == QFont::Normal,
                    "both page subtitles and selection summaries use the body font");
        }
        for (QLabel* label : {historySelection, pinnedSelection}) {
            require(label->palette().color(QPalette::WindowText) == scheme.map.colorTextTertiary,
                    "both selection summaries use the alert text color");
        }
    }
}

void batchFileActionsExportSelection() {
    using snow_shot::presentation::HistoryBatchExportAction;
    using snow_shot::presentation::HistoryBatchExportRequest;
    MutableHistoryDataSource source;
    auto records = historyRecords(12);
    records[0].result = storage::CaptureHistoryResultRecord{QSize(32, 18), 128};
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(900, 720);
    page.show();
    page.setActive(true);
    flushEvents();
    auto* trigger =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryBatchActions"));
    auto* pagination =
        page.findChild<adqt::widgets::AdPagination*>(QStringLiteral("screenshotHistoryPagination"));
    require(trigger && pagination && !trigger->isEnabled(), "export requires a selection");
    pagination->setCurrentPage(2);
    flushEvents();
    entryCheckboxes(page).first()->setChecked(true);
    QList<HistoryBatchExportRequest> requests;
    QObject::connect(&page, &ScreenshotHistoryPageWidget::batchExportRequested, &page,
                     [&](const auto& request) { requests.append(request); });
    const auto openMenu = [&] {
        trigger->click();
        flushEvents();
        auto* menu = page.findChild<adqt::widgets::AdContextMenu*>(
            QStringLiteral("screenshotHistoryBatchActionsMenu"));
        require(menu && menu->isPopupVisible(), "open the history Batch actions menu");
        return menu;
    };
    const auto activate = [](QMenu* menu, QAction* action) {
        menu->setActiveAction(action);
        QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
        QApplication::sendEvent(menu, &enter);
        flushEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };

    auto* menu = openMenu();
    auto* copy = menu->findChild<QAction*>(QStringLiteral("screenshotHistoryBatchCopyFiles"));
    auto* save = menu->findChild<QAction*>(QStringLiteral("screenshotHistoryBatchSave"));
    require(copy && copy->isEnabled() &&
                copy->text() == QStringLiteral("Copy files to clipboard") && save &&
                save->isEnabled() && save->text() == QStringLiteral("Save as file"),
            "both file actions are available for a single history entry");
    QTranslator translator;
    require(translator.load(QStringLiteral(":/i18n/snow_shot_zh_CN.qm")),
            "load the translated batch export actions");
    QCoreApplication::installTranslator(&translator);
    QEvent languageChange(QEvent::LanguageChange);
    QApplication::sendEvent(&page, &languageChange);
    require(copy->text() == translator.translate("HistoryBatchExport", "Copy files to clipboard") &&
                save->text() == translator.translate("HistoryBatchExport", "Save as file") &&
                copy->toolTip() == copy->text() && save->toolTip() == save->text(),
            "history export actions and tooltips retranslate with the menu open");
    QCoreApplication::removeTranslator(&translator);
    activate(menu, copy);
    require(requests.size() == 1 &&
                requests.first().action == HistoryBatchExportAction::CopyFiles &&
                std::get<QVector<storage::CaptureHistoryRecord>>(requests.first().entries) ==
                    QVector<storage::CaptureHistoryRecord>{records[10]},
            "copy dispatches the selected entry even when its result is unavailable");

    pagination->setCurrentPage(1);
    flushEvents();
    entryCheckboxes(page).first()->setChecked(true);
    menu = openMenu();
    save = menu->findChild<QAction*>(QStringLiteral("screenshotHistoryBatchSave"));
    require(save && save->isEnabled(), "save supports a cross-page selection");
    activate(menu, save);
    require(requests.size() == 2 &&
                requests.last().action == HistoryBatchExportAction::SaveAsFile &&
                std::get<QVector<storage::CaptureHistoryRecord>>(requests.last().entries) ==
                    QVector<storage::CaptureHistoryRecord>{records[0], records[10]},
            "save dispatches the current selection across pages in record order");
}

void batchPinUsesEligibleSelectionAtActivation() {
    MutableHistoryDataSource source;
    auto records = historyRecords(12);
    for (auto& record : records)
        record.result = storage::CaptureHistoryResultRecord{};
    records[1].result.reset();
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(900, 720);
    page.show();
    page.setActive(true);
    flushEvents();
    auto* trigger =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryBatchActions"));
    auto* pagination =
        page.findChild<adqt::widgets::AdPagination*>(QStringLiteral("screenshotHistoryPagination"));
    auto boxes = entryCheckboxes(page);
    boxes[1]->setChecked(true);
    QStringList pinned;
    bool refreshOnPin = false;
    QObject::connect(&page, &ScreenshotHistoryPageWidget::pinRequested, &page,
                     [&](const QString& id) {
                         pinned.append(id);
                         if (refreshOnPin) {
                             source.setRecords(records);
                             page.refresh();
                         }
                     });
    int stitched = 0;
    QObject::connect(&page, &ScreenshotHistoryPageWidget::stitchImagesRequested, &page,
                     [&](const auto&) { ++stitched; });
    PhysicalKeyEvent open(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QApplication::sendEvent(trigger, &open);
    flushEvents();
    QPointer<adqt::widgets::AdContextMenu> menu = page.findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotHistoryBatchActionsMenu"));
    require(menu, "keyboard creates the history Batch Actions menu");
    require(menu->isPopupVisible() && !menu->nativeMenuEnabled(),
            "keyboard opens the widget Batch Actions menu");
    require(menu->actions().size() == 4 && pinned.isEmpty() && stitched == 0,
            "opening the menu presents four commands without dispatching one");
    auto* stitch = menu->actions()[0];
    auto* pin = menu->actions()[1];
    require(stitch->text() == QStringLiteral("Stitch images") &&
                pin->text() == QStringLiteral("Pin to screen") && !stitch->icon().isNull() &&
                !pin->icon().isNull() && !pin->isEnabled(),
            "batch menu has ordered themed actions and disables pin for unavailable records");
    boxes[0]->setChecked(true);
    require(pin->isEnabled(), "adding an eligible record enables the open menu pin action");
    boxes[0]->setChecked(false);
    require(!pin->isEnabled(), "removing the last eligible record disables the open pin action");
    boxes[0]->setChecked(true);
    for (const QString& locale : {QStringLiteral("zh_CN"), QStringLiteral("zh_TW")}) {
        QTranslator translator;
        require(translator.load(QStringLiteral(":/i18n/snow_shot_%1.qm").arg(locale)),
                "load batch action translations");
        QCoreApplication::installTranslator(&translator);
        QEvent language(QEvent::LanguageChange);
        QApplication::sendEvent(&page, &language);
        require(trigger->text() ==
                        translator.translate("ScreenshotHistoryPageWidget", "Batch actions") &&
                    trigger->accessibleName() == trigger->text() &&
                    stitch->text() ==
                        translator.translate("ScreenshotHistoryPageWidget", "Stitch images") &&
                    pin->text() ==
                        translator.translate("ScreenshotHistoryPageWidget", "Pin to screen") &&
                    pin->toolTip() == pin->text(),
                "language changes translate the trigger and both actions in the open menu");
        QCoreApplication::removeTranslator(&translator);
    }
    QEvent language(QEvent::LanguageChange);
    QApplication::sendEvent(&page, &language);
    pagination->setCurrentPage(2);
    flushEvents();
    entryCheckboxes(page).first()->setChecked(true);
    menu->setActiveAction(pin);
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(menu, &enter);
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(pinned == QStringList{records[0].id, records[10].id},
            "batch pin uses the current cross-page selection and skips unavailable records");
    require(!menu, "batch pin closes and retires its menu");
    require(entryCheckboxes(page).first()->isChecked(), "batch pin retains selection");
    pagination->setCurrentPage(1);
    flushEvents();
    entryCheckboxes(page)[1]->setChecked(false);
    pinned.clear();
    refreshOnPin = true;
    trigger->click();
    flushEvents();
    menu = page.findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotHistoryBatchActionsMenu"));
    require(menu && menu->actions()[1]->isEnabled(), "all eligible selections can be pinned again");
    menu->setActiveAction(menu->actions()[1]);
    QApplication::sendEvent(menu, &enter);
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(pinned == QStringList{records[0].id, records[10].id},
            "synchronous history refresh cannot invalidate the batch pin snapshot");
    page.resize(500, 720);
    flushEvents();
    auto* panel = page.findChild<QWidget*>(QStringLiteral("screenshotHistorySelectionPanel"));
    const QPoint origin = trigger->parentWidget()->mapTo(panel, QPoint());
    require(origin.x() >= 0 && origin.x() + trigger->parentWidget()->width() <= panel->width(),
            "Batch Actions fits the narrow history selection toolbar");
}

class PinnedLayoutDataSource final : public PinnedWindowManagementDataSource {
  public:
    storage::PinnedWindowSummary record;

    QVector<storage::PinnedWindowSummary> records() const override {
        return {record};
    }
    QVector<storage::PinnedWindowGroup> groups() const override {
        return {};
    }
    std::optional<quint64> previewRevision(const QString&) const override {
        return 1;
    }
    void requestPreview(const QString& id, quint64 request, const QSize&) override {
        QImage image(120, 60, QImage::Format_RGB32);
        image.fill(Qt::green);
        emit previewReady(id, request, image, image.size());
    }
    void requestFullImage(const QString&, quint64, std::stop_token) override {}
    void showRecord(const QString&) override {}
    void showRecords(const QStringList&) override {}
    void removeRecords(const QVector<QString>&) override {}
};

void moreButtonsKeepIdleStyleOnHover() {
    MutableHistoryDataSource historySource;
    historySource.setRecords(historyRecords(1));
    PinnedLayoutDataSource pinnedSource;
    pinnedSource.record.id = QStringLiteral("hover-pin");
    pinnedSource.record.createdUtc = historySource.records().first().createdUtc;

    const auto verifyMore = [](QWidget& page, const QString& buttonName, const QString& menuName) {
        page.resize(900, 720);
        page.show();
        flushEvents();
        auto* more = page.findChild<adqt::widgets::AdButton*>(buttonName);
        require(more && more->isVisible(), "each management page exposes a More button");
        more->setAttribute(Qt::WA_UnderMouse, false);
        const QImage idle = more->grab().toImage();
        const QPoint local(more->width() / 2, 0);
        QHoverEvent hover(QEvent::HoverMove, local, more->mapToGlobal(local), QPointF(-1, -1),
                          Qt::NoModifier);
        QApplication::sendEvent(more, &hover);
        auto* menu = page.findChild<adqt::widgets::AdContextMenu*>(menuName);
        require(menu && menu->isPopupVisible(), "hovering More still opens the action menu");
        more->setAttribute(Qt::WA_UnderMouse, true);
        require(!idle.isNull() && more->grab().toImage() == idle,
                "More keeps its idle appearance while its menu is visible");
        menu->dismissPopup();
        more->setAttribute(Qt::WA_UnderMouse, true);
        require(more->grab().toImage() == idle,
                "More keeps its idle appearance if Qt retains hover after dismissal");
        page.hide();
    };

    ScreenshotHistoryPageWidget historyPage(&historySource, nullptr);
    historyPage.setActive(true);
    verifyMore(historyPage, QStringLiteral("screenshotHistoryEntryMore"),
               QStringLiteral("screenshotHistoryEntryMoreMenu"));
    PinnedWindowManagementPageWidget pinnedPage(&pinnedSource, nullptr);
    verifyMore(pinnedPage, QStringLiteral("pinnedManagementEntryMore"),
               QStringLiteral("pinnedManagementEntryMoreMenu"));
}

void pageSizesRememberedIndependently(const QString& storageDirectory) {
    MutableHistoryDataSource historySource;
    historySource.setRecords(historyRecords(55));
    PinnedLayoutDataSource pinnedSource;
    pinnedSource.record.id = QStringLiteral("page-size-pin");
    pinnedSource.record.createdUtc = historySource.records().first().createdUtc;
    int previousHistorySize = 10;
    int previousPinnedSize = 10;

    for (const auto sizes : {std::pair{20, 50}, std::pair{50, 20}, std::pair{10, 10}}) {
        {
            ScreenshotHistoryPageWidget historyPage(&historySource, nullptr);
            PinnedWindowManagementPageWidget pinnedPage(&pinnedSource, nullptr);
            auto* historyPagination = historyPage.findChild<adqt::widgets::AdPagination*>();
            auto* pinnedPagination = pinnedPage.findChild<adqt::widgets::AdPagination*>();
            require(historyPagination->pageSize() == previousHistorySize &&
                        pinnedPagination->pageSize() == previousPinnedSize,
                    "each management page restores its own previous page size");
            historyPagination->setPageSize(sizes.first);
            require(pinnedPagination->pageSize() == previousPinnedSize,
                    "changing history page size leaves pinned management unchanged");
            pinnedPagination->setPageSize(sizes.second);
            historyPage.setActive(true);
            historyPage.refresh();
            pinnedPage.refresh();
            require(historyPagination->pageSize() == sizes.first &&
                        pinnedPagination->pageSize() == sizes.second,
                    "refresh preserves both selected page sizes");
            require(
                historyPage.findChildren<adqt::widgets::AdCheckbox*>(
                               QStringLiteral("screenshotHistoryEntrySelection"))
                            .size() < sizes.first &&
                    historyPagination->visibleItemRange().last == sizes.first,
                "history paginates all requested entries while materializing only the viewport");
        }

        storage::ApplicationStorage::instance().shutdown();
        require(storage::ApplicationStorage::instance()
                    .initialize({storageDirectory, storageDirectory, 8000})
                    .success,
                "reload persisted management page preferences");
        {
            ScreenshotHistoryPageWidget historyPage(&historySource, nullptr);
            PinnedWindowManagementPageWidget pinnedPage(&pinnedSource, nullptr);
            require(historyPage.findChild<adqt::widgets::AdPagination*>()->pageSize() ==
                            sizes.first &&
                        pinnedPage.findChild<adqt::widgets::AdPagination*>()->pageSize() ==
                            sizes.second,
                    "both management page sizes survive storage shutdown and reload");
        }
        previousHistorySize = sizes.first;
        previousPinnedSize = sizes.second;
    }

    auto& configuration = storage::ApplicationStorage::instance().configuration();
    for (const auto& key : {QStringLiteral("interface/screenshot_history_page_size"),
                            QStringLiteral("interface/pinned_window_management_page_size")}) {
        for (const auto& value : {QJsonValue(0), QJsonValue(15), QJsonValue(100), QJsonValue(20.5),
                                  QJsonValue(QStringLiteral("20")), QJsonValue(QJsonValue::Null)}) {
            require(!configuration.setValue(key, value) && configuration.value(key).toInt() == 10,
                    "unsupported page sizes and invalid types preserve the saved preference");
        }
    }
}

void entryLayoutsMatchAcrossManagementPages() {
    auto& themeManager = snow_shot::presentation::styles::ThemeManager::instance();
    const auto originalThemeMode = themeManager.themeMode();
    const auto restoreTheme = qScopeGuard([&] { themeManager.setThemeMode(originalThemeMode); });
    MutableHistoryDataSource historySource;
    auto records = historyRecords(1);
    records[0].createdUtc =
        QDateTime::fromString(QStringLiteral("2026-10-22T10:00:00Z"), Qt::ISODate);
    historySource.setRecords(records);
    PinnedLayoutDataSource pinnedSource;
    pinnedSource.record.id = QStringLiteral("layout-pin");
    pinnedSource.record.createdUtc = historySource.records().first().createdUtc;
    ScreenshotHistoryPageWidget historyPage(&historySource, nullptr);
    PinnedWindowManagementPageWidget pinnedPage(&pinnedSource, nullptr);
    historyPage.show();
    pinnedPage.show();
    historyPage.setActive(true);

    for (const auto appearance : {snow_shot::presentation::styles::ThemeAppearance::Light,
                                  snow_shot::presentation::styles::ThemeAppearance::Dark}) {
        themeManager.setThemeAppearance(appearance);
        snow_shot::presentation::styles::ThemeStyleConfig config;
        config.appearance = appearance;
        config.lineWidth =
            appearance == snow_shot::presentation::styles::ThemeAppearance::Dark ? 3 : 1;
        const auto scheme = snow_shot::presentation::styles::generateThemeColorScheme(config);
        historyPage.applyTheme(scheme);
        pinnedPage.applyTheme(scheme);
        for (const int width : {980, 608, 607, 500, 980}) {
            historyPage.resize(width, 720);
            pinnedPage.resize(width, 720);
            flushEvents();
            flushEvents();
            auto* history =
                historyPage.findChild<QFrame*>(QStringLiteral("screenshotHistoryEntry-record-0"));
            auto* pinned = pinnedPage.findChild<QFrame*>(QStringLiteral("pinnedManagementRecord"));
            require(history && pinned, "both management pages expose a seeded entry");
            auto* historyLayout = dynamic_cast<QBoxLayout*>(history->layout());
            auto* pinnedLayout = dynamic_cast<QBoxLayout*>(pinned->layout());
            require(historyLayout && pinnedLayout &&
                        historyLayout->contentsMargins() == QMargins(18, 16, 18, 16) &&
                        pinnedLayout->contentsMargins() == historyLayout->contentsMargins() &&
                        pinnedLayout->spacing() == historyLayout->spacing(),
                    "both entry layouts use Screenshot History padding and spacing");
            require(pinned->contentsRect() == history->contentsRect() &&
                        pinnedLayout->direction() == historyLayout->direction(),
                    "entry borders preserve equal content insets and responsive geometry");
            const auto relativeRect = [](QWidget* child, QWidget* row) {
                return QRect(child->mapTo(row, QPoint()), child->size());
            };
            auto* historyDate = history->findChild<adqt::widgets::AdCheckbox*>();
            auto* pinnedDate = pinned->findChild<adqt::widgets::AdCheckbox*>();
            require(relativeRect(pinnedDate, pinned) == relativeRect(historyDate, history),
                    "timestamps use identical alignment and leave no stretched checkbox area");
            for (const auto& names :
                 {std::pair{"screenshotHistorySourceBadge", "pinnedManagementSourceBadge"},
                  std::pair{"screenshotHistoryEntrySummary", "pinnedManagementGroup"},
                  std::pair{"screenshotHistoryEntryMetadata", "pinnedManagementStatus"},
                  std::pair{"screenshotHistoryEntryEdit", "pinnedManagementEntryShow"}}) {
                auto* historyControl =
                    history->findChild<QWidget*>(QString::fromLatin1(names.first));
                auto* pinnedControl =
                    pinned->findChild<QWidget*>(QString::fromLatin1(names.second));
                require(
                    historyControl && pinnedControl &&
                        relativeRect(pinnedControl, pinned).topLeft() ==
                            relativeRect(historyControl, history).topLeft() &&
                        pinnedControl->height() == historyControl->height(),
                    "badges, descriptions, and actions share entry padding and vertical spacing");
            }
            auto* historyPreview =
                history->findChild<QWidget*>(QStringLiteral("screenshotHistoryImageCarousel"));
            auto* pinnedPreview =
                pinned->findChild<QWidget*>(QStringLiteral("pinnedManagementPreview"));
            require(historyPreview && pinnedPreview &&
                        relativeRect(pinnedPreview, pinned) ==
                            relativeRect(historyPreview, history),
                    "previews share size and placement when narrowing and widening the pages");
            const QString reviewDirectory = qEnvironmentVariable("SNOW_HISTORY_LAYOUT_REVIEW_DIR");
            if (!reviewDirectory.isEmpty()) {
                require(QDir().mkpath(reviewDirectory), "create history layout review directory");
                const QString suffix =
                    QStringLiteral("%1-%2.png").arg(static_cast<int>(appearance)).arg(width);
                require(history->grab().save(
                            QDir(reviewDirectory).filePath(QStringLiteral("history-") + suffix)) &&
                            pinned->grab().save(
                                QDir(reviewDirectory).filePath(QStringLiteral("pinned-") + suffix)),
                        "save both entry layouts for visual review");
            }
        }
    }
}

void entryStitchActionUsesOnlyItsRecord() {
    MutableHistoryDataSource dataSource;
    auto records = historyRecords(3);
    storage::CaptureHistoryResultRecord result;
    result.imageSize = QSize(32, 18);
    records[0].result = result;
    records[2].result = result;
    dataSource.setRecords(records);
    ScreenshotHistoryPageWidget page(&dataSource, nullptr);
    page.resize(900, 720);
    page.show();
    page.setActive(true);
    flushEvents();

    QVector<storage::CaptureHistoryRecord> requested;
    int requests = 0;
    QObject::connect(&page, &ScreenshotHistoryPageWidget::stitchImagesRequested, &page,
                     [&](const auto& selected) {
                         requested = selected;
                         ++requests;
                     });
    auto* entry = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-0"));
    auto* other = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-2"));
    require(entry && other, "stitching fixtures retain their record identities");
    auto* selection = other->findChild<adqt::widgets::AdCheckbox*>();
    selection->setChecked(true);
    auto* more =
        entry->findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryEntryMore"));
    require(more && !entry->findChild<adqt::widgets::AdButton*>(
                        QStringLiteral("screenshotHistoryEntryStitch")),
            "history keeps Stitch Image inside More instead of the entry action row");
    const QPoint previousCursor = QCursor::pos();
    const auto restoreCursor = qScopeGuard([previousCursor] { QCursor::setPos(previousCursor); });
    more->click();
    flushEvents();
    QPointer<adqt::widgets::AdContextMenu> menu = entry->findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotHistoryEntryMoreMenu"));
    require(menu && menu->isPopupVisible(), "More opens the history stitching menu");
    auto* stitch = menu->findChild<QAction*>(QStringLiteral("screenshotHistoryEntryStitch"));
    require(stitch && stitch->isEnabled() && stitch->text() == QStringLiteral("Stitch images") &&
                !stitch->icon().isNull() && menu->actionGeometry(stitch).isValid(),
            "More exposes the labeled stitching action with its icon");
    activateMenuAction(menu, stitch);
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(requests == 1 && requested == QVector<storage::CaptureHistoryRecord>{records[0]} &&
                selection->isChecked() && dataSource.removedIds.isEmpty() && !menu,
            "entry stitching imports only that record, preserves selection, and closes More");
    auto* unavailableEntry =
        page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-1"));
    unavailableEntry
        ->findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryEntryMore"))
        ->click();
    flushEvents();
    auto* unavailableMenu = unavailableEntry->findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotHistoryEntryMoreMenu"));
    require(unavailableMenu && unavailableMenu->isPopupVisible(),
            "entries without a final image still expose More");
    auto* unavailable =
        unavailableMenu->findChild<QAction*>(QStringLiteral("screenshotHistoryEntryStitch"));
    require(unavailable && !unavailable->isEnabled(),
            "a history record without a final image cannot start stitching");
    activateMenuAction(unavailableMenu, unavailable);
    flushEvents();
    require(requests == 1, "disabled stitching must not dispatch an import");
    unavailableMenu->dismissPopup();
    flushEvents();

    more->click();
    flushEvents();
    menu = entry->findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotHistoryEntryMoreMenu"));
    require(menu && menu->isPopupVisible(), "More reopens the history stitching menu");
    stitch = menu->findChild<QAction*>(QStringLiteral("screenshotHistoryEntryStitch"));
    require(stitch != nullptr, "reopening More recreates the stitching action");

    QTranslator translator;
    require(translator.load(QStringLiteral(":/i18n/snow_shot_zh_CN.qm")),
            "load translations for the history stitching action");
    QCoreApplication::installTranslator(&translator);
    QEvent language(QEvent::LanguageChange);
    QApplication::sendEvent(entry, &language);
    const QString translated = translator.translate("HistoryEntryWidget", "Stitch images");
    require(!translated.isEmpty() && translated != QStringLiteral("Stitch images") &&
                stitch->text() == translated && stitch->toolTip() == translated,
            "language changes translate the stitching action in an open More menu");
    QCoreApplication::removeTranslator(&translator);
}

void entrySplitActionUsesOnlyItsRecord() {
    MutableHistoryDataSource dataSource;
    auto records = historyRecords(3);
    storage::CaptureHistoryResultRecord result;
    result.imageSize = QSize(32, 18);
    records[0].result = result;
    records[2].result = result;
    dataSource.setRecords(records);
    ScreenshotHistoryPageWidget page(&dataSource, nullptr);
    page.resize(900, 720);
    page.show();
    page.setActive(true);
    flushEvents();
    int requests = 0;
    storage::CaptureHistoryRecord requested;
    QObject::connect(&page, &ScreenshotHistoryPageWidget::splitRequested, &page,
                     [&](const auto& record) {
                         requested = record;
                         ++requests;
                     });
    auto* entry = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-0"));
    auto* other = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-2"));
    require(entry && other, "split fixtures retain their record identities");
    auto* selection = other->findChild<adqt::widgets::AdCheckbox*>();
    selection->setChecked(true);
    auto* more =
        entry->findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryEntryMore"));
    more->click();
    flushEvents();
    QPointer<adqt::widgets::AdContextMenu> menu = entry->findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotHistoryEntryMoreMenu"));
    require(menu && menu->isPopupVisible(), "More opens the history split menu");
    auto* split = menu->findChild<QAction*>(QStringLiteral("screenshotHistoryEntrySplit"));
    auto* stitch = menu->findChild<QAction*>(QStringLiteral("screenshotHistoryEntryStitch"));
    require(split && stitch && split->isEnabled() &&
                split->text() == QStringLiteral("Image splitting") && !split->icon().isNull() &&
                menu->actions().indexOf(split) == menu->actions().indexOf(stitch) + 1,
            "Image Splitting follows Stitch Image with a themed icon");
    class SplitTranslator final : public QTranslator {
      public:
        QString translate(const char* context, const char* source, const char*,
                          int) const override {
            return QByteArray(context) == "ImageSplitWindow" &&
                           QByteArray(source) == "Image splitting"
                       ? QStringLiteral("Translated Image splitting")
                       : QString();
        }
    } translator;
    QCoreApplication::installTranslator(&translator);
    const auto removeTranslator =
        qScopeGuard([&] { QCoreApplication::removeTranslator(&translator); });
    QEvent language(QEvent::LanguageChange);
    QApplication::sendEvent(entry, &language);
    require(split->text() == QStringLiteral("Translated Image splitting") &&
                split->toolTip() == split->text(),
            "open history Image Splitting action uses the shared translation context");
    activateMenuAction(menu, split);
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(requests == 1 && requested == records[0] && selection->isChecked() &&
                dataSource.removedIds.isEmpty() && !menu,
            "splitting dispatches only its source record and preserves history selection");
    auto* unavailableEntry =
        page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-1"));
    unavailableEntry
        ->findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryEntryMore"))
        ->click();
    flushEvents();
    auto* unavailableMenu = unavailableEntry->findChild<adqt::widgets::AdContextMenu*>(
        QStringLiteral("screenshotHistoryEntryMoreMenu"));
    require(unavailableMenu, "record without a result retains its More menu");
    auto* unavailable =
        unavailableMenu->findChild<QAction*>(QStringLiteral("screenshotHistoryEntrySplit"));
    require(unavailable && !unavailable->isEnabled(), "missing history result disables splitting");
    activateMenuAction(unavailableMenu, unavailable);
    require(requests == 1, "disabled split entry cannot dispatch");
}

void moreMenuOffersPinStitchAndDelete() {
    MutableHistoryDataSource dataSource;
    QTemporaryDir imageDirectory;
    const QString imagePath = imageDirectory.filePath(QString::fromUtf8("result image 路径.png"));
    QImage image(32, 18, QImage::Format_RGB32);
    image.fill(Qt::green);
    require(image.save(imagePath), "write the resulting history image path fixture");
    QVector<storage::CaptureHistoryRecord> records = historyRecords(2);
    storage::CaptureHistoryResultRecord result;
    result.imageSize = QSize(32, 18);
    result.encodedBytes = 256;
    records[0].result = result;
    dataSource.assets.insert(records[0].id,
                             {records[0].id,
                              storage::CaptureHistoryResultAsset{records[0].id, image.size(),
                                                                 QUrl::fromLocalFile(imagePath)},
                              {}});
    dataSource.setRecords(records);

    ScreenshotHistoryPageWidget page(&dataSource, nullptr);
    QString pinnedId;
    QObject::connect(&page, &ScreenshotHistoryPageWidget::pinRequested, &page,
                     [&pinnedId](const QString& recordId) { pinnedId = recordId; });
    page.resize(900, 720);
    page.show();
    page.setActive(true);
    flushEvents();
    const QPoint previousCursor = QCursor::pos();
    const auto restoreCursor = qScopeGuard([previousCursor] { QCursor::setPos(previousCursor); });

    auto* pinnableEntry =
        page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-0"));
    auto* plainEntry = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-1"));
    require(pinnableEntry != nullptr && plainEntry != nullptr,
            "history entries must keep their record identity");

    auto* more = pinnableEntry->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenshotHistoryEntryMore"));
    require(more != nullptr && more->text() == QStringLiteral("More") && more->isVisible(),
            "each history entry must replace Delete with a More button");
    require(pinnableEntry->findChild<adqt::widgets::AdContextMenu*>(
                QStringLiteral("screenshotHistoryEntryMoreMenu")) == nullptr,
            "the More menu must stay closed until it is opened");
    require(
        more->parentWidget()
            ->findChildren<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryEntryDelete"))
            .isEmpty(),
        "the entry action row must not contain Delete");

    auto visibleMenu = [](QWidget* entry) -> adqt::widgets::AdContextMenu* {
        const auto menus = entry->findChildren<adqt::widgets::AdContextMenu*>(
            QStringLiteral("screenshotHistoryEntryMoreMenu"));
        for (adqt::widgets::AdContextMenu* candidate : menus) {
            if (candidate->isPopupVisible()) {
                return candidate;
            }
        }
        return nullptr;
    };
    auto hover = [](QWidget* widget) {
        const QPoint local(widget->width() / 2, 0);
        const QPoint global = widget->mapToGlobal(local);
        QCursor::setPos(global);
        QEnterEvent event(local, local, global);
        QApplication::sendEvent(widget, &event);
    };
    hover(more);
    flushEvents();
    QPointer<adqt::widgets::AdContextMenu> menu = visibleMenu(pinnableEntry);
    require(menu != nullptr && menu->actions().size() == 8 && !menu->nativeMenuEnabled(),
            "hovering More must show the shared widget action menu");
    QAction* pin = menu->actions().at(0);
    QAction* stitch = menu->actions().at(1);
    QAction* split = menu->actions().at(2);
    QAction* copyImagePath = menu->actions().at(5);
    QAction* reveal = menu->actions().at(6);
    QAction* remove = menu->actions().at(7);
    require(copyImagePath->objectName() == QStringLiteral("screenshotHistoryEntryCopyImagePath") &&
                copyImagePath->text() == QStringLiteral("Copy image path") &&
                copyImagePath->toolTip() == copyImagePath->text() && copyImagePath->isEnabled() &&
                !copyImagePath->icon().isNull(),
            "Copy image path sits immediately above the reveal action");
    auto* imageEditing =
        menu->findChild<QAction*>(QStringLiteral("screenshotHistoryEntryImageEditing"));
    require(imageEditing && menu->actions().at(3) == imageEditing && imageEditing->isEnabled() &&
                imageEditing->text() == QStringLiteral("Image editing") &&
                !imageEditing->icon().isNull(),
            "independent image editing follows Image Splitting in the record menu");
    require(menu->actions().at(4)->objectName() ==
                    QStringLiteral("screenshotHistoryEntryImageCompression") &&
                menu->actions().at(4)->text() == QStringLiteral("Image compression"),
            "Image compression immediately follows Image editing");
    require(reveal->objectName() == QStringLiteral("screenshotHistoryEntryReveal") &&
                reveal->text() ==
                    snow_shot::presentation::components::history_page::revealActionText() &&
                reveal->toolTip() == reveal->text() && reveal->isEnabled() &&
                !reveal->icon().isNull(),
            "the platform reveal action follows Copy image path and precedes Delete");
    require(pin->text() == QStringLiteral("Pin to screen") && pin->isEnabled() &&
                stitch->text() == QStringLiteral("Stitch images") && stitch->isEnabled() &&
                split->text() == QStringLiteral("Image splitting") && split->isEnabled() &&
                remove->text() == QStringLiteral("Delete") && menu->actionDanger(remove) &&
                menu->actionGeometry(pin).isValid(),
            "the More menu preserves its existing image actions and danger Delete");
    QEvent languageChange(QEvent::LanguageChange);
    QApplication::sendEvent(pinnableEntry, &languageChange);
    flushEvents();
    require(pin->text() == QStringLiteral("Pin to screen") &&
                pin->toolTip() == QStringLiteral("Pin this screenshot to the screen") &&
                stitch->text() == QStringLiteral("Stitch images") &&
                remove->text() == QStringLiteral("Delete"),
            "an open More menu must keep its own action labels when the language changes");
    activateMenuAction(menu, pin);
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(pinnedId == QStringLiteral("record-0") && !menu,
            "Pin to screen must request that history entry and close the menu");

    QVector<storage::CaptureHistoryRecord> editingRequests;
    QVector<storage::CaptureHistoryRecord> compressionRequests;
    const QVector<storage::CaptureHistoryRecord> expectedRequests{records[0]};
    QObject::connect(&page, &ScreenshotHistoryPageWidget::imageEditingRequested, &page,
                     [&](const auto& record) { editingRequests.append(record); });
    QObject::connect(&page, &ScreenshotHistoryPageWidget::imageCompressionRequested, &page,
                     [&](const auto& record) { compressionRequests.append(record); });
    more->click();
    flushEvents();
    auto* editorMenu = visibleMenu(pinnableEntry);
    require(editorMenu, "reopen More for independent editing");
    activateMenuAction(editorMenu, editorMenu->findChild<QAction*>(
                                       QStringLiteral("screenshotHistoryEntryImageEditing")));
    flushEvents();
    require(editingRequests == expectedRequests && compressionRequests.isEmpty() &&
                dataSource.removedIds.isEmpty(),
            "Image editing dispatches only one editing request for the source record");

    more->click();
    flushEvents();
    auto* compressionMenu = visibleMenu(pinnableEntry);
    require(compressionMenu, "reopen More for compression");
    activateMenuAction(compressionMenu, compressionMenu->findChild<QAction*>(QStringLiteral(
                                            "screenshotHistoryEntryImageCompression")));
    flushEvents();
    require(compressionRequests == expectedRequests && editingRequests == expectedRequests &&
                dataSource.removedIds.isEmpty(),
            "Image compression dispatches only one compression request for the source record");

    more->click();
    flushEvents();
    menu = visibleMenu(pinnableEntry);
    require(menu, "reopen More for Copy image path");
    activateMenuAction(menu, menu->actions().at(5));
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!menu && QApplication::clipboard()->text() == QDir::toNativeSeparators(imagePath) &&
                !QApplication::clipboard()->mimeData()->hasUrls() &&
                !QApplication::clipboard()->mimeData()->hasImage() &&
                dataSource.revealedIds.isEmpty() && dataSource.removedIds.isEmpty(),
            "Copy image path copies the full native path as plain text and retires the menu");

    auto* plainMore = plainEntry->findChild<adqt::widgets::AdButton*>(
        QStringLiteral("screenshotHistoryEntryMore"));
    require(plainMore != nullptr, "every history entry must expose More");
    hover(plainMore);
    flushEvents();
    auto* plainMenu = visibleMenu(plainEntry);
    require(plainMenu != nullptr && !plainMenu->actions().at(0)->isEnabled() &&
                plainMenu->actions().at(0)->toolTip() ==
                    QStringLiteral("This screenshot cannot be pinned"),
            "Pin to screen must stay unavailable when the history entry has no image");
    require(!plainMenu->actions().at(5)->isEnabled(),
            "a missing result keeps Copy image path visible and disabled");
    require(plainMenu->actions().at(6)->isEnabled(),
            "resultless history still supports revealing its stored source or directory");
    activateMenuAction(plainMenu, plainMenu->actions().at(6));
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(dataSource.revealedIds == QStringList{QStringLiteral("record-1")},
            "resultless reveal uses its own record");

    auto* selected = plainEntry->findChild<adqt::widgets::AdCheckbox*>();
    selected->setChecked(true);
    more->click();
    flushEvents();
    menu = visibleMenu(pinnableEntry);
    require(menu, "reopen the menu for reveal translation");
    for (const QString& locale : {QStringLiteral("zh_CN"), QStringLiteral("zh_TW")}) {
        QTranslator translator;
        require(translator.load(QStringLiteral(":/i18n/snow_shot_%1.qm").arg(locale)),
                "load reveal action translations");
        QCoreApplication::installTranslator(&translator);
        QApplication::sendEvent(pinnableEntry, &languageChange);
        const QString label = snow_shot::presentation::components::history_page::revealActionText();
        const QString copyLabel = translator.translate("HistoryFileLocation", "Copy image path");
        require(!copyLabel.isEmpty() && menu->actions().at(5)->text() == copyLabel &&
                    menu->actions().at(5)->toolTip() == copyLabel,
                "open history menus translate Copy image path and its tooltip");
        require(menu && menu->actions().at(6)->text() == label &&
                    menu->actions().at(6)->toolTip() == label &&
                    !translator.translate("HistoryFileLocation", "Open in Explorer").isEmpty() &&
                    !translator.translate("HistoryFileLocation", "Reveal in Finder").isEmpty(),
                "open history menus translate their reveal label and tooltip");
        QCoreApplication::removeTranslator(&translator);
    }
    activateMenuAction(menu, menu->actions().at(6));
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!menu && selected->isChecked() &&
                dataSource.revealedIds.last() == QStringLiteral("record-0") &&
                dataSource.removedIds.isEmpty() && dataSource.readFailures == 0,
            "reveal preserves selection, targets only its row, and retires the popup");

    dataSource.revealSucceeds = false;
    QString failureMessage;
    auto* messages = adqt::widgets::AdMessageService::instance(&page);
    QObject::connect(
        messages, &adqt::widgets::AdMessage::messageOpened, &page,
        [&](adqt::widgets::AdMessageHandle* handle) { failureMessage = handle->content(); });
    for (const QString& unavailablePath :
         {imageDirectory.path(), imagePath + QStringLiteral(".missing")}) {
        dataSource.assets[records[0].id].result->localFileUrl =
            QUrl::fromLocalFile(unavailablePath);
        more->click();
        flushEvents();
        menu = visibleMenu(pinnableEntry);
        require(menu, "reopen Copy image path failure fixture menu");
        activateMenuAction(menu, menu->actions().at(5));
        flushEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        require(!menu &&
                    failureMessage == QStringLiteral("Unable to copy this entry's image path") &&
                    QApplication::clipboard()->text() == QDir::toNativeSeparators(imagePath) &&
                    dataSource.readFailures == 0 && selected->isChecked(),
                "missing image files and directories preserve the clipboard and selection");
        adqt::widgets::AdMessageService::destroyAll(&page);
    }
    more->click();
    flushEvents();
    menu = visibleMenu(pinnableEntry);
    require(menu, "reopen reveal failure fixture menu");
    // Exercise keyboard dispatch as well as the successful mouse activations above.
    menu->setActiveAction(menu->actions().at(6));
    QKeyEvent revealKey(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(menu, &revealKey);
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!menu && dataSource.removedIds.isEmpty() && dataSource.readFailures == 0 &&
                dataSource.records().size() == 2 && selected->isChecked(),
            "failed reveal preserves history and selection without invoking read-failure cleanup");
    require(dataSource.revealedIds.size() == 3 &&
                failureMessage == QStringLiteral("Unable to open this entry's file location") &&
                QApplication::activeModalWidget() == nullptr,
            "failed reveal displays a non-modal error");
    adqt::widgets::AdMessageService::destroyAll(&page);

    hover(more);
    flushEvents();
    menu = visibleMenu(pinnableEntry);
    require(menu != nullptr, "More must reopen its action menu");
    activateMenuAction(menu, menu->actions().last());
    flushEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    auto* confirmation =
        page.findChild<adqt::widgets::AdModal*>(QStringLiteral("screenshotHistoryDeleteModal"));
    require(confirmation && confirmation->isOpen() && !menu,
            "Delete must close the action menu and ask for confirmation");
    confirmation->accept();
    flushEvents();
    require(dataSource.removedIds.size() == 1 &&
                dataSource.removedIds.front() == QStringLiteral("record-0"),
            "confirming Delete must remove that history entry");
}

void historyHoverMovementDoesNotRequireSelectionOrEnter() {
    MutableHistoryDataSource dataSource;
    dataSource.setRecords(historyRecords(2));
    ScreenshotHistoryPageWidget page(&dataSource, nullptr);
    page.resize(900, 720);
    page.show();
    page.setActive(true);
    flushEvents();
    const QPoint previousCursor = QCursor::pos();
    const auto restoreCursor = qScopeGuard([previousCursor] { QCursor::setPos(previousCursor); });
    QCursor::setPos(page.mapToGlobal(QPoint(10, 10)));
    auto* first = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-record-0"));
    auto* selection = first->findChild<adqt::widgets::AdCheckbox*>();
    for (const bool selected : {false, true, false}) {
        selection->setChecked(selected);
        flushEvents();
        for (int index = 0; index < 2; ++index) {
            auto* row = page.findChild<QWidget*>(
                QStringLiteral("screenshotHistoryEntry-record-%1").arg(index));
            auto* more = row->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("screenshotHistoryEntryMore"));
            // The failing native stream contains HoverMove alone, including on
            // repeated visits to the first row before its selection bar opens.
            for (int visit = 0; visit < 2; ++visit) {
                const QPoint local(more->width() / 2, 0);
                QHoverEvent move(QEvent::HoverMove, local, more->mapToGlobal(local),
                                 QPointF(local.x(), -1), Qt::NoModifier);
                QApplication::sendEvent(more, &move);
                auto* menu = row->findChild<adqt::widgets::AdContextMenu*>(
                    QStringLiteral("screenshotHistoryEntryMoreMenu"));
                require(menu && menu->isPopupVisible(), "each row must open More immediately on "
                                                        "hover movement with or without selection");
                menu->dismissPopup();
                QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        }
    }
    require(dataSource.removedIds.isEmpty(), "hovering More must preserve every history entry");
}

void moreButtonClicksDoNotRequestDeletion() {
    MutableHistoryDataSource dataSource;
    dataSource.setRecords(historyRecords(1));
    ScreenshotHistoryPageWidget page(&dataSource, nullptr);
    page.resize(900, 720);
    page.show();
    page.setActive(true);
    flushEvents();
    auto* more =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryEntryMore"));
    require(more, "the click regression needs More");
    const auto hasConfirmation = [&] {
        return page.findChild<adqt::widgets::AdModal*>(
                   QStringLiteral("screenshotHistoryDeleteModal")) != nullptr;
    };
    const QPoint previousCursor = QCursor::pos();
    const auto restoreCursor = qScopeGuard([previousCursor] { QCursor::setPos(previousCursor); });
    const QPoint local = more->rect().center();
    const QPoint global = more->mapToGlobal(local);
    QCursor::setPos(global);
    for (int cycle = 0; cycle < 3; ++cycle) {
        QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton,
                          Qt::NoModifier);
        QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier);
        QApplication::sendEvent(more, &press);
        QApplication::sendEvent(more, &release);
        flushEvents();
        require(!hasConfirmation(), "clicking More must never open Delete confirmation");
        QPointer<adqt::widgets::AdContextMenu> menu = page.findChild<adqt::widgets::AdContextMenu*>(
            QStringLiteral("screenshotHistoryEntryMoreMenu"));
        require(menu && menu->isPopupVisible(), "clicking More must open the action menu");
        menu->dismissPopup();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        flushEvents();
    }
    for (const Qt::Key key : {Qt::Key_Return, Qt::Key_Space}) {
        PhysicalKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
        PhysicalKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
        QApplication::sendEvent(more, &press);
        QApplication::sendEvent(more, &release);
        flushEvents();
        require(!hasConfirmation(),
                "keyboard activation of More must never open Delete confirmation");
        auto* menu = page.findChild<adqt::widgets::AdContextMenu*>(
            QStringLiteral("screenshotHistoryEntryMoreMenu"));
        require(menu && menu->isPopupVisible() && menu->activeAction(),
                "keyboard activation must open More with an active action");
        menu->dismissPopup();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        flushEvents();
    }
    require(dataSource.removedIds.isEmpty(), "opening More must preserve its history entry");
}

void moreMenuRetirementKeepsIdleHistoryUsable() {
    MutableHistoryDataSource dataSource;
    dataSource.setRecords(historyRecords(1));
    ScreenshotHistoryPageWidget page(&dataSource, nullptr);
    page.resize(900, 720);
    page.show();
    page.setActive(true);
    flushEvents();
    auto* more =
        page.findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryEntryMore"));
    require(more != nullptr, "the idle history fixture must expose More");
    auto currentMenu = [&]() -> adqt::widgets::AdContextMenu* {
        for (auto* menu : page.findChildren<adqt::widgets::AdContextMenu*>(
                 QStringLiteral("screenshotHistoryEntryMoreMenu"))) {
            if (menu->isPopupVisible()) {
                return menu;
            }
        }
        return nullptr;
    };
    for (int cycle = 0; cycle < 4; ++cycle) {
        more->click();
        QPointer<adqt::widgets::AdContextMenu> menu = currentMenu();
        require(menu != nullptr, "More must open a fresh idle history menu");
        QPointer<QAction> action = menu->actions().last();
        menu->dismissPopup();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        flushEvents();
        require(!menu && !action && more->isVisible(),
                "menu teardown must release the popup and leave the idle history row usable");
    }
    more->click();
    QPointer<adqt::widgets::AdContextMenu> menu = currentMenu();
    require(menu != nullptr, "the row removal fixture must have an open menu");
    dataSource.setRecords({});
    page.refresh();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    flushEvents();
    require(!menu && page.findChildren<adqt::widgets::AdContextMenu*>().isEmpty(),
            "removing a history row must release its open action menu safely");
}

void waitUntil(const std::function<bool()>& complete, const char* message) {
    QElapsedTimer deadline;
    deadline.start();
    while (!complete() && deadline.elapsed() < 10000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    require(complete(), message);
}

void screenshotListRetriesFailedThumbnailsOnRefresh() {
    using adqt::widgets::AdImage;
    using history_sticky_test::settleLayout;
    const storage::InterfaceSettings settings;
    const auto original = settings.screenshotHistoryViewMode();
    const auto restore = qScopeGuard([&] { settings.setScreenshotHistoryViewMode(original); });
    settings.setScreenshotHistoryViewMode(storage::HistoryViewMode::List);

    QTemporaryDir dir;
    QImage image(80, 40, QImage::Format_RGB32);
    image.fill(Qt::red);
    MutableHistoryDataSource source;
    auto records = historyRecords(2);
    records.front().favorite = true;
    for (auto& record : records) {
        const auto path = dir.filePath(record.id + QStringLiteral(".png"));
        if (!record.favorite)
            require(image.save(path), "save the readable list thumbnail");
        record.result = storage::CaptureHistoryResultRecord{image.size(), 100};
        source.assets[record.id] = {
            record.id,
            storage::CaptureHistoryResultAsset{record.id, image.size(), QUrl::fromLocalFile(path)},
            {}};
    }
    source.setRecords(records);
    int successfulImageReloads = 0;
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(980, 850);
    page.show();
    settleLayout();
    const auto thumbnail = [&](const QString& id) {
        auto* row = page.findChild<QWidget*>(QStringLiteral("screenshotHistoryEntry-") + id);
        require(row, "list thumbnail row is visible");
        return row->findChild<AdImage*>(QStringLiteral("screenshotHistoryImage"));
    };
    QPointer<AdImage> missing = thumbnail(records.front().id);
    QPointer<AdImage> ready = thumbnail(records.back().id);
    require(missing && ready, "both list thumbnails are materialized");
    waitUntil([&] { return source.readFailures > 0 && ready->naturalImageSize() == image.size(); },
              "the favorite fails to load while the other thumbnail succeeds");
    QObject::connect(ready, &AdImage::loadingChanged, &page, [&](bool loading) {
        if (loading)
            ++successfulImageReloads;
    });
    missing->repaint();
    source.toggleFavorite(records.back().id);
    settleLayout();
    require(missing && missing->loadFailed() && !missing->loading() && source.readFailures == 1,
            "repainting and favorite changes must not retry a missing thumbnail");

    page.refresh();
    waitUntil([&] { return source.readFailures >= 2; }, "refresh retries a missing thumbnail");
    settleLayout();
    require(missing && missing->loadFailed() && source.readFailures == 2,
            "a failed refresh should stop after one attempt");
    const auto url = source.assets.value(records.front().id).result->localFileUrl;
    require(image.save(url.toLocalFile()), "restore the favorite thumbnail at its original URL");
    page.refresh();
    waitUntil([&] { return missing && missing->naturalImageSize() == image.size(); },
              "refresh recovers the restored favorite thumbnail");
    require(ready && successfulImageReloads == 0, "refresh should retain successful thumbnails");
}

void historyGridJustifiesRoundedRows() {
    using snow_shot::presentation::components::HistoryEntryLayout;
    const auto layout = HistoryEntryLayout::grid({1, 1, 1, 1}, 357, 4);
    require(layout.rowStarts == QVector<int>({0, 2}) &&
                layout.entries == QVector<QRect>({{0, 0, 177, 177},
                                                  {181, 0, 176, 177},
                                                  {0, 181, 177, 177},
                                                  {181, 181, 176, 177}}) &&
                layout.height() == 358,
            "balanced rows distribute rounding pixels and fill the available width");
    require(layout.firstVisibleEntry(176) == 0 && layout.firstVisibleEntry(177) == 2 &&
                layout.firstVisibleEntry(358) == -1,
            "the scroll anchor uses the first row intersecting the viewport top or below it");
    const auto narrow = HistoryEntryLayout::grid({1, 2}, 1, 4);
    require(narrow.entries == QVector<QRect>({{0, 0, 1, 48}, {0, 52, 1, 48}}) &&
                HistoryEntryLayout::grid({}, 357, 4).height() == 0,
            "an empty grid has no height and a narrow grid fits the available width");
    const auto list = HistoryEntryLayout::list(9, 320, 40, 4);
    require(list.visibleEntries(176, 215, 0, 8) == QVector<int>({0, 3, 4, 5, 8}),
            "scrolling retains the visible row, its neighbors and the rows needed for focus");
}

void screenshotGridKeepsExtremeImagesSelectable() {
    const storage::InterfaceSettings settings;
    const auto original = settings.screenshotHistoryViewMode();
    const auto restore = qScopeGuard([&] { settings.setScreenshotHistoryViewMode(original); });
    settings.setScreenshotHistoryViewMode(storage::HistoryViewMode::Grid);

    QTemporaryDir directory;
    require(directory.isValid(), "extreme grid covers require a temporary directory");
    const QVector<QSize> sizes{{8, 960}, {120, 120}, {120, 120}, {960, 8}};
    PreviewHistoryDataSource source;
    auto records = historyRecords(static_cast<int>(sizes.size()));
    for (int index = 0; index < records.size(); ++index) {
        auto& record = records[index];
        QImage image(sizes[index], QImage::Format_RGB32);
        image.fill(Qt::red);
        const QString path = directory.filePath(record.id + QStringLiteral(".png"));
        require(image.save(path), "save a grid cover for the minimum size test");
        record.result = storage::CaptureHistoryResultRecord{image.size(), 100};
        source.assets[record.id] = {
            record.id,
            storage::CaptureHistoryResultAsset{record.id, image.size(), QUrl::fromLocalFile(path)},
            {}};
    }
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(800, 640);
    page.show();
    const QString prefix = QStringLiteral("screenshotHistory");
    for (int index : {0, 3}) {
        waitUntil(
            [&] {
                auto* tile = history_grid_test::tile(page, prefix, records[index].id);
                return tile && tile->findChild<adqt::widgets::AdImage*>()->naturalImageSize() ==
                                   sizes[index];
            },
            "the extreme screenshot cover loads at its recorded natural size");
        history_sticky_test::settleLayout();
        auto* tile = history_grid_test::tile(page, prefix, records[index].id);
        auto* star = tile->findChild<adqt::widgets::AdButton*>(prefix + QStringLiteral("Favorite"));
        require(star && tile->rect().contains(star->geometry()) &&
                    !star->geometry().intersects(
                        tile->findChild<adqt::widgets::AdCheckbox*>()->geometry()),
                "extreme tile aspect ratios leave room for both corner controls");
        history_grid_test::verifyMinimumTile(tile, require);
    }
    history_grid_test::verifyRows(page, prefix, require);
}

void screenshotGridRetriesOnlyInvalidCovers() {
    const storage::InterfaceSettings settings;
    const auto original = settings.screenshotHistoryViewMode();
    const auto restore = qScopeGuard([&] { settings.setScreenshotHistoryViewMode(original); });
    settings.setScreenshotHistoryViewMode(storage::HistoryViewMode::Grid);

    QTemporaryDir dir;
    QImage tall(32, 640, QImage::Format_RGB32);
    tall.fill(Qt::red);
    const auto path = dir.filePath(QStringLiteral("cover.png"));
    require(tall.save(path), "save a tall grid fixture");
    const auto sourceUrl = QUrl::fromLocalFile(path);
    PreviewHistoryDataSource source;
    auto records = historyRecords(2);
    for (auto& record : records) {
        record.result = storage::CaptureHistoryResultRecord{tall.size(), 100};
        source.assets[record.id] = {
            record.id, storage::CaptureHistoryResultAsset{record.id, tall.size(), sourceUrl}, {}};
    }
    const QString firstId = records.front().id;
    const QString secondId = records.back().id;
    source.assets[secondId].result->localFileUrl = QUrl::fromLocalFile(dir.filePath("missing.png"));
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(900, 640);
    page.show();
    history_sticky_test::settleLayout();
    auto* first = history_grid_test::tile(page, "screenshotHistory", firstId);
    auto* second = history_grid_test::tile(page, "screenshotHistory", secondId);
    require(first && second, "both tall tiles are materialized");
    auto* firstImage = first->findChild<adqt::widgets::AdImage*>();
    auto* secondImage = second->findChild<adqt::widgets::AdImage*>();
    waitUntil(
        [&] { return firstImage->naturalImageSize() == tall.size() && secondImage->loadFailed(); },
        "the first cover loads and the second reaches its failure state");
    source.requested.clear();
    for (int i = 0; i < 4; ++i) {
        secondImage->repaint();
        history_sticky_test::settleLayout();
    }
    require(source.requested.isEmpty(), "repainting a missing grid cover does not retry it");
    source.assets[secondId].result->localFileUrl = sourceUrl;
    page.refresh();
    waitUntil([&] { return secondImage->naturalImageSize() == tall.size(); },
              "refresh recovers a missing cover");
    require(source.requested == QVector<QString>{secondId},
            "refresh retries the failed cover and retains the successful one");
    source.requested.clear();
    source.holdAssetRequests = true;
    records[0].result->encodedBytes++;
    source.setRecords(records);
    page.refresh();
    waitUntil([&] { return !source.requested.isEmpty(); }, "changed cover metadata starts a load");
    require(firstImage->loading() && source.requested == QVector<QString>{firstId},
            "only the changed cover is waiting for asynchronous assets");
    source.toggleFavorite(firstId);
    history_sticky_test::settleLayout();
    require(firstImage->loading() && source.requested == QVector<QString>{firstId},
            "changing favorite metadata does not restart a pending image load");
    source.requested.clear();
    source.holdAssetRequests = false;
    page.refresh();
    waitUntil([&] { return firstImage->naturalImageSize() == tall.size(); },
              "refresh resubmits a canceled request for the same cover");
    require(source.requested == QVector<QString>{firstId}, "only the changed record reloads");

    auto* from = first->findChild<adqt::widgets::AdCheckbox*>();
    auto* to = second->findChild<adqt::widgets::AdCheckbox*>();
    auto* viewport = page.findChild<adqt::widgets::AdScrollArea*>()->viewport();
    require(second->height() > viewport->height(), "the tall tile exceeds the viewport");
    from->setFocus(Qt::TabFocusReason);
    QKeyEvent tab(QEvent::KeyPress, Qt::Key_Tab, Qt::NoModifier);
    QApplication::sendEvent(from, &tab);
    history_sticky_test::settleLayout();
    auto* star =
        first->findChild<adqt::widgets::AdButton*>(QStringLiteral("screenshotHistoryFavorite"));
    require(star && star->hasFocus(), "Tab reaches the star after its selection checkbox");
    QApplication::sendEvent(star, &tab);
    history_sticky_test::settleLayout();
    require(to->hasFocus() &&
                viewport->rect().contains(QRect(to->mapTo(viewport, QPoint()), to->size())),
            "Tab keeps the focused checkbox on a tall tile visible");
}

void screenshotGridKeepsPageAndSelection() {
    using storage::HistoryViewMode;
    const QString prefix = QStringLiteral("screenshotHistory");
    const storage::InterfaceSettings settings;
    const auto restore = qScopeGuard([&] {
        settings.setScreenshotHistoryViewMode(HistoryViewMode::List);
        settings.setScreenshotHistoryPageSize(10);
    });
    settings.setScreenshotHistoryPageSize(50);
    MutableHistoryDataSource source;
    const auto records = historyRecords(55);
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(980, 640);
    page.show();
    flushEvents();
    auto* views = page.findChild<adqt::widgets::AdSegmented*>(prefix + QStringLiteral("ViewMode"));
    auto* removeAll =
        page.findChild<adqt::widgets::AdButton*>(prefix + QStringLiteral("DeleteAll"));
    auto* pagination = page.findChild<adqt::widgets::AdPagination*>();
    require(views && removeAll && pagination &&
                views->parentWidget() == removeAll->parentWidget() &&
                views->geometry().right() < removeAll->x() &&
                views->currentValue().value<HistoryViewMode>() == HistoryViewMode::List &&
                views->optionLabel(0) == QStringLiteral("List") &&
                views->optionLabel(1) == QStringLiteral("Grid"),
            "List and Grid default to List beside the delete-all control");
    auto* card = page.findChild<QFrame*>(QStringLiteral("screenshotHistoryEntry-record-0"));
    require(card, "List keeps the original screenshot card");
    card->findChild<adqt::widgets::AdCheckbox*>()->setChecked(true);
    source.displayAssetRequests = 0;
    views->setCurrentValue(QVariant::fromValue(HistoryViewMode::Grid));
    history_sticky_test::settleLayout();
    auto* first = history_grid_test::tile(page, prefix, records.front().id);
    require(first && first->findChild<adqt::widgets::AdCheckbox*>()->isChecked(),
            "Grid restores the List selection for the same ID");
    waitUntil([&] { return source.displayAssetRequests > 0; }, "grid starts cover requests");
    require(source.displayAssetRequests < 50, "Grid resolves assets for nearby tiles only");
    require(settings.screenshotHistoryViewMode() == HistoryViewMode::Grid &&
                settings.pinnedWindowManagementViewMode() == HistoryViewMode::List,
            "Screenshot Grid saves an independent preference");

    QStringList ids;
    for (int index = 0; index < 50; ++index)
        ids.push_back(records[index].id);
    history_grid_test::verifyViewport(page, prefix, ids, require);
    pagination->setCurrentPage(2);
    flushEvents();
    auto* tile = history_grid_test::tile(page, prefix, records[50].id);
    require(tile && !tile->findChild<adqt::widgets::AdCheckbox*>()->isChecked(),
            "Select all leaves records on the next page unchecked");
    views->setCurrentValue(QVariant::fromValue(HistoryViewMode::List));
    require(pagination->currentPage() == 2 && pagination->pageSize() == 50,
            "switching keeps the current page and page size");
    pagination->setCurrentPage(1);
    flushEvents();
    card = page.findChild<QFrame*>(QStringLiteral("screenshotHistoryEntry-record-0"));
    require(card && card->findChild<adqt::widgets::AdCheckbox*>()->isChecked(),
            "returning to List keeps the grid selection");
    views->setCurrentValue(QVariant::fromValue(HistoryViewMode::Grid));
    ScreenshotHistoryPageWidget reopened(&source, nullptr);
    require(reopened.findChild<adqt::widgets::AdSegmented*>(prefix + QStringLiteral("ViewMode"))
                    ->currentValue()
                    .value<HistoryViewMode>() == HistoryViewMode::Grid,
            "recreated screenshot history restores Grid");
}

void screenshotGridSharesCoverAndActions() {
    using history_drag_test::mouse;
    using history_drag_test::start;
    using storage::HistoryViewMode;
    const storage::InterfaceSettings settings;
    const int originalPageSize = settings.screenshotHistoryPageSize();
    settings.setScreenshotHistoryPageSize(10);
    settings.setScreenshotHistoryViewMode(HistoryViewMode::Grid);
    const auto restore = qScopeGuard([&] {
        settings.setScreenshotHistoryViewMode(HistoryViewMode::List);
        settings.setScreenshotHistoryPageSize(originalPageSize);
    });
    const QString prefix = QStringLiteral("screenshotHistory");
    QTemporaryDir directory;
    require(directory.isValid(), "grid image fixtures require a temporary directory");
    const QSize resultSize(960, 640);
    const QSize displaySize(48, 88);
    const auto save = [&](const QString& name, const QSize& size, const QColor& color) {
        QImage image(size, QImage::Format_RGB32);
        image.fill(color);
        const QString file = directory.filePath(name + QStringLiteral(".png"));
        require(image.save(file), "save a distinct grid cover image");
        return QUrl::fromLocalFile(file);
    };
    const auto resultImage = save(QStringLiteral("result"), resultSize, Qt::red);
    const auto firstDisplay = save(QStringLiteral("first"), displaySize, Qt::green);
    const auto secondDisplay = save(QStringLiteral("second"), displaySize, Qt::blue);
    PreviewHistoryDataSource source;
    auto records = historyRecords(26);
    for (int index = 0; index < records.size(); ++index) {
        auto& record = records[index];
        auto& assets = source.assets[record.id];
        assets.recordId = record.id;
        if (index != 2 && index != 3) {
            record.result = storage::CaptureHistoryResultRecord{resultSize, 100};
            const auto url =
                index == 1 ? QUrl::fromLocalFile(directory.filePath(QStringLiteral("missing.png")))
                           : resultImage;
            assets.result = storage::CaptureHistoryResultAsset{record.id, resultSize, url};
        }
        if (index < 3) {
            for (const auto& url : {firstDisplay, secondDisplay}) {
                storage::CaptureHistoryDisplayRecord display;
                display.stableId = url.fileName();
                display.imageSize = displaySize;
                record.displays.append(display);
                assets.displays.append({record.id, display.stableId, {}, displaySize, url});
            }
        }
    }
    source.setRecords(records);
    ScreenshotHistoryPageWidget page(&source, nullptr);
    page.resize(980, 680);
    page.show();
    history_sticky_test::settleLayout();
    auto* viewer = page.findChild<adqt::widgets::AdImageViewer*>();
    require(viewer->rowCount() == records.size(), "Grid Preview has one row per screenshot");
    const auto tileAt = [&](int index) {
        auto* tile = history_grid_test::tile(page, prefix, records[index].id);
        require(tile, "visible screenshot has a grid tile");
        return tile;
    };
    for (int index = 0; index < 3; ++index) {
        auto* cover = tileAt(index)->findChild<adqt::widgets::AdImage*>();
        require(cover && cover->source() == viewer->itemAt(index).source,
                "thumbnail and gallery use the same cover source");
        const QColor expected = index == 0 ? Qt::red : Qt::green;
        const QSize expectedSize = index == 0 ? resultSize : displaySize;
        waitUntil(
            [&] {
                const QImage painted = cover->grab().toImage();
                const QPoint center = painted.rect().center();
                const int inset = qCeil(3.0 * painted.devicePixelRatio());
                return cover->naturalImageSize() == expectedSize &&
                       cover->fitMode() == adqt::widgets::AdImage::FitMode::Fill &&
                       !painted.isNull() && painted.pixelColor(center) == expected &&
                       painted.pixelColor(inset, center.y()) == expected &&
                       painted.pixelColor(painted.width() - 1 - inset, center.y()) == expected;
            },
            "the uncropped result or first display fills its aspect-ratio-matched tile");
        auto* reply = viewer->imageLoader()->load(cover->source(), {}, &page);
        waitUntil([&] { return reply->isFinished(); }, "full-resolution grid image load completes");
        require(reply->isSuccessful() && reply->image().pixelColor(0, 0) == expected,
                "Preview decodes the same image as the tile");
        delete reply;
    }
    auto* missingCover = tileAt(3)->findChild<adqt::widgets::AdImage*>();
    waitUntil([&] { return missingCover->loadFailed(); }, "no cover leaves an image placeholder");
    history_sticky_test::settleLayout();
    history_grid_test::verifyRows(page, prefix, require);
    require(source.readFailures == 0, "fallback and unavailable covers keep history records");

    QList<QVector<storage::CaptureHistoryRecord>> dragRequests;
    QPointer<QObject> gesture;
    QObject::connect(
        &page, &ScreenshotHistoryPageWidget::imageDragRequested, &page,
        [&](QObject* active, const snow_shot::presentation::HistoryExportEntries& entries) {
            gesture = active;
            dragRequests.append(std::get<QVector<storage::CaptureHistoryRecord>>(entries));
        });
    tileAt(0)->findChild<adqt::widgets::AdCheckbox*>()->setChecked(true);
    auto* pagination = page.findChild<adqt::widgets::AdPagination*>();
    pagination->setCurrentPage(2);
    history_sticky_test::settleLayout();
    auto* secondPageTile = tileAt(10);
    secondPageTile->findChild<adqt::widgets::AdCheckbox*>()->setChecked(true);
    const QVector<storage::CaptureHistoryRecord> selected{records[0], records[10]};
    start(secondPageTile, secondPageTile->rect().center());
    require(gesture && dragRequests.size() == 1 && dragRequests.last() == selected,
            "a grid drag from another page requests the entire selection in order");
    mouse(secondPageTile, QEvent::MouseButtonRelease, secondPageTile->rect().center());
    require(!gesture, "releasing the second-page tile retires the drag gesture");

    pagination->setCurrentPage(1);
    history_sticky_test::settleLayout();
    auto* dragTile = tileAt(0);
    auto* dragCheckbox = dragTile->findChild<adqt::widgets::AdCheckbox*>();
    const QPoint origin = dragTile->rect().center();
    start(dragTile, origin);
    mouse(dragTile, QEvent::MouseMove, QPoint(-20, origin.y()));
    require(gesture && dragRequests.size() == 2 && dragRequests.last() == selected,
            "dragging the selected tile on page one requests the same screenshots once");
    mouse(dragTile, QEvent::MouseButtonRelease, origin);
    require(dragRequests.size() == 2 && !gesture && dragCheckbox->isChecked(),
            "dragging and releasing over a tile preserves its selection");
    dragCheckbox->setChecked(false);

    auto* displayTile = tileAt(2);
    const QPoint displayOrigin = displayTile->rect().center();
    start(displayTile, displayOrigin);
    history_sticky_test::settleLayout();
    mouse(displayTile, QEvent::MouseButtonRelease, displayOrigin);
    require(dragRequests.size() == 2 &&
                !displayTile->findChild<adqt::widgets::AdCheckbox*>()->isChecked(),
            "moving past the drag threshold does not select a display-only tile");
    auto* unreadableTile = tileAt(1);
    start(unreadableTile, unreadableTile->rect().center());
    require(dragRequests.size() == 3 &&
                dragRequests.last() == QVector<storage::CaptureHistoryRecord>{records[1]},
            "an unselected tile requests its stored result independently of the selection");
    mouse(unreadableTile, QEvent::MouseButtonRelease, unreadableTile->rect().center());

    const auto open = [&](int index, QContextMenuEvent::Reason reason = QContextMenuEvent::Mouse) {
        auto* menu = history_grid_test::openMenu(tileAt(index), prefix, reason);
        require(menu && menu->isPopupVisible(), "the screenshot tile opens its context menu");
        return menu;
    };
    auto* menu = open(0, QContextMenuEvent::Keyboard);
    require(
        menu->activeAction() &&
            history_grid_test::actionOrder(menu) ==
                QStringList({"screenshotHistoryEntryEdit", "screenshotHistoryEntryCopy",
                             "screenshotHistoryEntryPreviewAction", "|",
                             "screenshotHistoryEntryPin", "screenshotHistoryEntryStitch",
                             "screenshotHistoryEntrySplit", "screenshotHistoryEntryImageEditing",
                             "screenshotHistoryEntryImageCompression",
                             "screenshotHistoryEntryCopyImagePath", "screenshotHistoryEntryReveal",
                             "screenshotHistoryEntryDelete"}),
        "keyboard context menu includes primary actions, Preview, then More actions");
    QString edited;
    QObject::connect(&page, &ScreenshotHistoryPageWidget::editRequested, &page,
                     [&](const QString& id) { edited = id; });
    history_grid_test::trigger(menu, menu->actions().front());
    require(edited == records[0].id, "Edit uses the targeted screenshot");
    menu = open(0);
    history_grid_test::trigger(menu,
                               menu->findChild<QAction*>(prefix + QStringLiteral("EntryCopy")));
    require(source.resultRequests.size() == 1 &&
                source.resultRequests.front().first == records[0].id,
            "Grid Copy uses the existing result request for the targeted screenshot");
    source.toggleFavorite(records[0].id);
    history_sticky_test::settleLayout();
    menu = open(0);
    auto* copy = menu->findChild<QAction*>(prefix + QStringLiteral("EntryCopy"));
    require(copy && !copy->isEnabled(), "changing a star keeps the pending Copy request active");
    emit source.resultImageReady(source.resultRequests.front().second, {records[0].id, {}});
    require(copy->isEnabled(), "open grid menu reflects the completed Copy request");
    menu->dismissPopup();
    history_sticky_test::settleLayout();
    menu = open(2);
    require(!menu->findChild<QAction*>(prefix + QStringLiteral("EntryCopy"))->isVisible() &&
                !menu->findChild<QAction*>(prefix + QStringLiteral("EntryPin"))->isEnabled(),
            "a display-only record keeps its list availability rules");
    menu->dismissPopup();
    history_sticky_test::settleLayout();

    const auto confirmDelete = [&] {
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        auto* actions = open(1);
        history_grid_test::trigger(actions, actions->actions().last());
        auto* modal =
            page.findChild<adqt::widgets::AdModal*>(prefix + QStringLiteral("DeleteModal"));
        require(modal && modal->isOpen() &&
                    modal->preset() == adqt::widgets::AdModal::Preset::Confirm &&
                    source.removedIds.isEmpty(),
                "Grid Delete opens a Confirm Modal before removing the entry");
        return modal;
    };
    confirmDelete()->reject();
    history_sticky_test::settleLayout();
    require(source.removedIds.isEmpty(), "canceling Grid Delete preserves the screenshot");
    confirmDelete()->accept();
    require(source.removedIds == QVector<QString>{records[1].id},
            "confirmed Grid Delete runs once");

    auto* filter = page.findChild<adqt::widgets::AdSelect*>();
    filter->setCurrentValues({QStringLiteral("clipboard")});
    pagination->setCurrentPage(2);
    history_sticky_test::settleLayout();
    history_grid_test::verifyRows(page, prefix, require);
    menu = open(20);
    history_grid_test::trigger(
        menu, menu->findChild<QAction*>(prefix + QStringLiteral("EntryPreviewAction")));
    require(viewer->isVisible() && viewer->currentRow() == 10 && viewer->rowCount() == 13,
            "Preview starts at the tile in the filtered gallery");
    viewer->activate(-1);
    require(viewer->currentRow() == 9 && viewer->itemAt(9).source.path() == records[18].id &&
                pagination->currentPage() == 2,
            "Previous crosses the filter's page boundary and keeps the page position");
    viewer->activate(1);
    require(viewer->currentRow() == 10, "Next returns to the selected entry across pages");
    viewer->close();
    history_grid_test::verifyLocalizedLayout(page, prefix, require);
}

// Production publishes native Windows formats even under the offscreen plugin.
// Read that boundary explicitly rather than inspecting the unrelated offscreen clipboard.
std::optional<ScreenshotClipboardContentSnapshot> historyClipboardSnapshot() {
#ifdef Q_OS_WIN
    if (QGuiApplication::platformName() == QStringLiteral("offscreen")) {
        if (!OpenClipboard(nullptr))
            return std::nullopt;
        const auto close = qScopeGuard([] { CloseClipboard(); });
        const auto bytes = [](const wchar_t* name) {
            const auto handle =
                static_cast<HGLOBAL>(GetClipboardData(RegisterClipboardFormatW(name)));
            const auto size = handle ? GlobalSize(handle) : 0;
            const void* memory = handle ? GlobalLock(handle) : nullptr;
            QByteArray result;
            if (memory && size)
                result = QByteArray(static_cast<const char*>(memory), qsizetype(size));
            if (memory)
                GlobalUnlock(handle);
            return result;
        };
        ScreenshotClipboardContentSnapshot snapshot;
        const auto png = bytes(L"PNG");
        if (png.isEmpty())
            return std::nullopt;
        snapshot.encodedImages.append({png, QStringLiteral("image/png")});
        snapshot.placement =
            decodeScreenshotClipboardPlacement(bytes(L"SnowShotScreenshotPlacement"));
        snapshot.appearance =
            decodeScreenshotClipboardAppearance(bytes(L"SnowShotScreenshotAppearance"));
        return snapshot;
    }
#endif
    return ScreenshotClipboardContentReader::snapshot(QApplication::clipboard(), 1);
}

void historyCopiesPreservePositionAndAppearance() {
    auto& repository = storage::ApplicationStorage::instance().captureHistory();
    for (int mode : {0, 1, 2, 3}) {
        storage::CaptureHistoryDraft draft;
        draft.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        draft.createdUtc = QDateTime::currentDateTimeUtc();
        draft.canvasBounds = QRect(0, 0, 400, 300);
        draft.selection.rectangle = QRect(100, 80, 100, 50);
        draft.selection.cornerRadius = 12;
        draft.selection.shadowWidth = 8;
        draft.selection.shadowColor = Qt::black;
        draft.canvasHistory =
            QByteArrayLiteral("{\"schemaVersion\":1,\"document\":{},\"history\":{}}");
        draft.scrolling = mode == 2;
        if (mode != 1) {
#ifdef Q_OS_MACOS
            draft.desktopGeometry = storage::CaptureHistoryDesktopGeometry{QPoint(), true};
#else
            draft.desktopGeometry = storage::CaptureHistoryDesktopGeometry{QPoint(), false};
#endif
        }
        QImage display(draft.canvasBounds.size(), QImage::Format_RGB32);
        display.fill(Qt::blue);
        draft.displays.push_back(
            {QStringLiteral("display-id"), QStringLiteral("Display"), display});
        const ScreenshotResultStyle style{12, 8, Qt::black};
        draft.resultImage =
            ScreenshotResultCompositor::compose(display.copy(draft.selection.rectangle), style);
        if (mode == 3) {
            draft.contentKind = storage::CaptureHistoryContentKind::ResultOnly;
            draft.canvasHistory.clear();
            draft.displays.clear();
        }
        const auto published = repository.publish(draft).get();
        require(published.storage.success, "publish clipboard history fixture");
        const auto stored = repository.loadResultPng(published.record);
        require(stored.has_value(), "history PNG fixture is unavailable");
        // Deliver the repository's publication notification before opening the page.
        // A refresh queued by that notification intentionally cancels pending copies.
        flushEvents();
        {
            ScreenshotHistoryPageWidget page;
            page.resize(900, 700);
            page.show();
            page.setActive(true);
            flushEvents();
            auto* entry = page.findChild<QWidget*>(
                QStringLiteral("screenshotHistoryEntry-%1").arg(published.record.id));
            require(entry != nullptr, "published history entry is unavailable");
            QPointer<adqt::widgets::AdButton> favorite = entry->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("screenshotHistoryFavorite"));
            require(favorite && !favorite->isChecked(), "a new screenshot starts unstarred");
            favorite->click();
            waitUntil([&] { return favorite && favorite->isChecked(); },
                      "the repository acknowledges the star on the existing card");
            require(repository.records().first().favorite,
                    "a saved favorite is visible to other history readers");
            auto* copy = entry->findChild<adqt::widgets::AdButton*>(
                QStringLiteral("screenshotHistoryEntryCopy"));
            require(copy != nullptr && copy->isVisible(), "history copy action is unavailable");
            QApplication::clipboard()->setText(QStringLiteral("before history copy"));
#ifdef Q_OS_WIN
            require(OpenClipboard(nullptr), "open clipboard for history fixture");
            require(EmptyClipboard(), "clear native clipboard for history fixture");
            CloseClipboard();
#endif
            copy->click();
            std::optional<ScreenshotClipboardContentSnapshot> snapshot;
            waitUntil(
                [&] {
                    // Async asset resolution may replace the row while copying.
                    auto* currentEntry = page.findChild<QWidget*>(
                        QStringLiteral("screenshotHistoryEntry-%1").arg(published.record.id));
                    auto* currentCopy = currentEntry
                                            ? currentEntry->findChild<adqt::widgets::AdButton*>(
                                                  QStringLiteral("screenshotHistoryEntryCopy"))
                                            : nullptr;
                    snapshot = historyClipboardSnapshot();
                    return currentCopy && currentCopy->isEnabled() && snapshot &&
                           !snapshot->encodedImages.isEmpty();
                },
                "history image copy did not finish");
            require(std::any_of(snapshot->encodedImages.cbegin(), snapshot->encodedImages.cend(),
                                [&](const auto& image) { return image.bytes == stored->bytes(); }),
                    "history copy changes the stored PNG");
            auto content = ScreenshotClipboardContentReader::decode(std::move(*snapshot));
            require(content && content->appearance &&
                        content->appearance->borderAppearance ==
                            snow_shot::presentation::historySelectionBorderAppearance(
                                published.record) &&
                        !content->appearance->checkerboardEnabled,
                    "history copy loses its baked selection appearance");
            const auto direct =
                snow_shot::presentation::historySelectionPinPlacement(published.record);
            require(content->placement.has_value() == direct.isPrepared(),
                    "history copy loses recoverable position or invents missing position");
            if (direct.isPrepared())
                require(content->placement->windowRect == direct.geometry.nativeGeometry,
                        "history clipboard position differs from direct history pinning");
        }
        require(repository.remove(published.record.id).get().success,
                "remove clipboard history fixture");
    }
}

QString thumbnailCachePath(const storage::CaptureHistoryRecord& record, const QUrl& source,
                           const adqt::widgets::AdImageLoadOptions& options) {
    QString key = record.id + u'|' + QDir::fromNativeSeparators(source.toLocalFile());
    key += QStringLiteral("|%1x%2|%3|%4")
               .arg(options.targetPixelSize.width())
               .arg(options.targetPixelSize.height())
               .arg(static_cast<int>(options.aspectRatioMode))
               .arg(options.allowUpscale ? 1 : 0);
    return thumbnail_tests::legacyPath(key);
}

void thumbnailsIgnoreDiskCacheAndRespectCancellation() {
    QTemporaryDir temporary;
    MutableHistoryDataSource dataSource;
    storage::CaptureHistoryRecord record;
    record.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString source = temporary.filePath(QStringLiteral("display_0.png"));
    QImage image(100, 80, QImage::Format_RGB32);
    image.fill(Qt::green);
    require(image.save(source), "failed to write image fixture");
    adqt::widgets::AdImageLoadOptions options;
    options.targetPixelSize = QSize(26, 16);
    const QString directory = storage::platformStorageLayout().thumbnailDirectory();
    const QString cache = thumbnailCachePath(record, QUrl::fromLocalFile(source), options);
    require(QDir().mkpath(directory), "create legacy thumbnail fixture directory");
    QImage stale(26, 16, QImage::Format_RGB32);
    stale.fill(Qt::magenta);
    require(stale.save(cache), "seed stale disk thumbnail");
    const QStringList originalFiles = QDir(directory).entryList(QDir::Files);
    for (int cycle = 0; cycle < 3; ++cycle) {
        QObject owner;
        auto* loader = createScreenshotHistoryImageLoader(record, &dataSource, &owner);
        auto* reply = loader->load(QUrl::fromLocalFile(source), options, &owner);
        waitUntil([&] { return reply->isFinished(); }, "source thumbnail did not finish");
        require(reply->isSuccessful() && reply->image().pixelColor(0, 0) == QColor(Qt::green) &&
                    reply->naturalSize() == image.size() && reply->image().width() <= 26 &&
                    reply->image().height() <= 16 && dataSource.readFailures == 0,
                "fresh loaders ignore disk thumbnails and retain bounded size and natural size");
        require(QDir(directory).entryList(QDir::Files) == originalFiles &&
                    QImage(cache).pixelColor(0, 0) == QColor(Qt::magenta),
                "thumbnail loads neither persist files nor overwrite legacy thumbnails");
    }
    auto* loader = createScreenshotHistoryImageLoader(record, &dataSource, &dataSource);
    auto* cancelled = loader->load(
        QUrl::fromLocalFile(temporary.filePath(QStringLiteral("cancelled.png"))), {}, &dataSource);
    cancelled->abort();
    flushEvents();
    require(dataSource.readFailures == 0, "cancellation invalidated history");
    auto* missing = loader->load(
        QUrl::fromLocalFile(temporary.filePath(QStringLiteral("missing.png"))), {}, &dataSource);
    waitUntil([&]() { return missing->isFinished(); }, "missing original read did not finish");
    require(!missing->isSuccessful() && dataSource.readFailures == 1,
            "original read failure was not reported exactly once");
    require(QFile::remove(cache) && QDir().rmdir(directory), "remove legacy fixture");
    {
        ScreenshotHistoryPageWidget page(&dataSource, nullptr);
        page.setActive(true);
        page.refresh();
        auto* fresh = loader->load(QUrl::fromLocalFile(source), options, &dataSource);
        waitUntil([&] { return fresh->isFinished(); }, "uncached thumbnail did not finish");
        require(fresh->isSuccessful() && !QDir(directory).exists(),
                "page refresh and thumbnail loads must not create a disk cache");
    }
}

// Must run last: shutdownScreenshotHistoryTasks() parks the process-wide
// history executor for the remainder of the test binary.
void shutdownDrainsBacklogThenRejectsNewWork() {
    ScreenshotHistoryPageWidget page;
    auto* source = page.findChild<ScreenshotHistoryPageDataSource*>();
    require(source != nullptr, "production history page owns its asynchronous data source");
    int completed = 0;
    QObject::connect(
        source, &ScreenshotHistoryPageDataSource::displayAssetsReady, &page,
        [&](quint64, const QVector<ScreenshotHistoryAssetResolution>&) { ++completed; });
    constexpr int kRequests = 32;
    const auto records = historyRecords(100);
    for (int index = 0; index < kRequests; ++index)
        source->requestDisplayAssets(records, static_cast<quint64>(index));
    shutdownScreenshotHistoryTasks();
    require(screenshotHistoryPendingJobCount() == 0,
            "shutdown must drain queued and active asset reads");
    flushEvents();
    require(completed == kRequests, "all accepted asset reads complete before storage teardown");
    source->requestDisplayAssets(records, kRequests);
    flushEvents();
    require(screenshotHistoryPendingJobCount() == 0 && completed == kRequests,
            "asset reads submitted after shutdown must be rejected");
}

} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    thumbnail_tests::CacheEnvironment cacheEnvironment;
    require(cacheEnvironment.isValid(), "history tests require isolated thumbnail caches");
    recordFiltersPreserveLocalDateBoundaries();
    QTranslator englishTranslator;
    require(englishTranslator.load(QStringLiteral(":/i18n/snow_shot_en_US.qm")),
            "load the English application translations");
    QCoreApplication::installTranslator(&englishTranslator);
    QTemporaryDir temporary;
    require(temporary.isValid(), "temporary storage directory must be available");
    require(storage::ApplicationStorage::instance()
                .initialize({temporary.path(), temporary.path(), 8000})
                .success,
            "isolated application storage must initialize");
    if (application.arguments().contains(QStringLiteral("--grid-only"))) {
        historyGridJustifiesRoundedRows();
        screenshotGridKeepsExtremeImagesSelectable();
        screenshotGridRetriesOnlyInvalidCovers();
        screenshotGridKeepsPageAndSelection();
        screenshotGridSharesCoverAndActions();
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--more-hover-style-only"))) {
        moreButtonsKeepIdleStyleOnHover();
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--source-filter-only"))) {
        favoritesFollowTheEntryAcrossViewsAndFilters();
        emptyStateRemainsVisibleAfterFilteringEmptyHistory();
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--sticky-only"))) {
        selectionPanelSticksWhileScrolling();
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    historyVirtualizesPage();
    if (application.arguments().contains(QStringLiteral("--viewport-only"))) {
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--page-size-only"))) {
        pageSizesRememberedIndependently(temporary.path());
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--entry-layout-only"))) {
        entryLayoutsMatchAcrossManagementPages();
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--clipboard-only"))) {
        historyCopiesPreservePositionAndAppearance();
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    batchPinUsesEligibleSelectionAtActivation();
    batchFileActionsExportSelection();
    if (application.arguments().contains(QStringLiteral("--batch-export-only"))) {
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    entryStitchActionUsesOnlyItsRecord();
    entrySplitActionUsesOnlyItsRecord();
    if (application.arguments().contains(QStringLiteral("--collage-only"))) {
        entriesUseBordersAndSupportCrossPageSelection();
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--context-menu-only"))) {
        historyConfirmsEntryDeletionById();
        historyHoverMovementDoesNotRequireSelectionOrEnter();
        moreButtonClicksDoNotRequestDeletion();
        moreMenuOffersPinStitchAndDelete();
        moreMenuRetirementKeepsIdleHistoryUsable();
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    entryDescriptionsUseSmallThemeText();
    favoritesFollowTheEntryAcrossViewsAndFilters();
    favoriteDeletionChecksAllPages();
    screenshotListRetriesFailedThumbnailsOnRefresh();
    historyThemeChangesDoNotRestyleTwice();
    historyRowsRespectSkinMask();
    selectionPanelSticksWhileScrolling();
    continuousHistoryPreview();
    cardsDragSelectedRecords();
    emptyStateRemainsVisibleAfterFilteringEmptyHistory();
    pageTextAndEmptyStateMatchPinnedWindowManagement();
    entryLayoutsMatchAcrossManagementPages();
    if (application.arguments().contains(QStringLiteral("--loading-only"))) {
        entriesUseBordersAndSupportCrossPageSelection();
        storage::ApplicationStorage::instance().shutdown();
        QCoreApplication::removeTranslator(&englishTranslator);
        return 0;
    }
    historyConfirmsEntryDeletionById();
    historyHoverMovementDoesNotRequireSelectionOrEnter();
    moreButtonClicksDoNotRequestDeletion();
    moreMenuOffersPinStitchAndDelete();
    moreMenuRetirementKeepsIdleHistoryUsable();
    entriesUseBordersAndSupportCrossPageSelection();
    historyCopiesPreservePositionAndAppearance();
    thumbnailsIgnoreDiskCacheAndRespectCancellation();
    shutdownDrainsBacklogThenRejectsNewWork();
    require(!QDir(cacheEnvironment.directory()).exists(),
            "history page loads, refreshes, and recreation must not create disk thumbnails");
    storage::ApplicationStorage::instance().shutdown();
    QCoreApplication::removeTranslator(&englishTranslator);
    return 0;
}
