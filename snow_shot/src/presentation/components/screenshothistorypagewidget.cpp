#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/platform/filemanager.h"
#include "snow_shot/presentation/components/screenshothistorypagewidget.h"

#include "snowimageqtcodec.h"

#include "snow_shot/presentation/components/actionpopupmenu.h"
#include "snow_shot/presentation/components/emptystateicon.h"
#include "snow_shot/presentation/components/historyselectionbar.h"
#include "snow_shot/presentation/components/historypagecommon.h"
#include "snow_shot/presentation/components/historyentrycard.h"
#include "snow_shot/presentation/components/historyentrygrid.h"
#include "snow_shot/presentation/components/historyentryviewport.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/components/pagecontainerwidget.h"
#include "snow_shot/presentation/components/themedheadericonbutton.h"
#include "snow_shot/presentation/screenshotclipboardservice.h"
#include "snow_shot/presentation/historypinplacement.h"
#include "../pinned/screenshotclipboardplacementgeometry.h"

#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/styles/mainwindowcomponenttoken.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/capturehistoryrepository.h"
#include "snow_shot/storage/settingsadapters.h"

#include "antd_icons.h"
#include "theme/theme_manager.h"
#include "widgets/button.h"
#include "widgets/carousel.h"
#include "widgets/checkbox.h"
#include "widgets/date_picker.h"
#include "widgets/detail/flow_layout.h"
#include "widgets/image.h"
#include "widgets/message.h"
#include "widgets/modal.h"
#include "widgets/pagination.h"
#include "widgets/context_menu.h"
#include "widgets/popconfirm.h"
#include "widgets/segmented.h"
#include "widgets/select.h"
#include "widgets/scroll_area.h"

#include <QAction>
#include <QBoxLayout>
#include <QPointer>
#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QSignalBlocker>
#include <QPalette>
#include <QResizeEvent>
#include <QScrollBar>
#include <QShowEvent>
#include <QSizePolicy>
#include <QUrl>
#include <QVariantList>
#include <QVBoxLayout>
#include <QTimer>
#include <QThreadPool>

#include <algorithm>
#include <limits>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <utility>

namespace {
namespace outlined_icons = adqt::icons::antd::outlined;
namespace history_page = snow_shot::presentation::components::history_page;
namespace custom_outlined_icons = snow_shot::presentation::icons::custom::outlined;
namespace storage = snow_shot::storage;
namespace styles = snow_shot::presentation::styles;
using history_page::EntryActionId;
using snow_shot::presentation::components::HistoryEntryCard;
using snow_shot::presentation::components::HistoryEntryGrid;
using storage::HistoryViewMode;

// Reserve the empty-state stack before its first layout measurement is available.
constexpr int kEmptyStateBaselineHeight = 260;

class ScreenshotHistoryTaskExecutor final {
  public:
    ScreenshotHistoryTaskExecutor() {
        m_pool.setObjectName(QStringLiteral("snow-shot-history"));
        m_pool.setMaxThreadCount(2);
        m_pool.setExpiryTimeout(0);
    }

    // Drains queued and active jobs, then rejects every later submission so no
    // task can execute once application teardown begins. Call from the shutdown
    // path, before the storage the jobs read is torn down; submissions and
    // shutdown both happen on the GUI thread, so no new work can race in after
    // the stopped flag is observed.
    void shutdown() {
        bool running = false;
        if (!m_stopped.compare_exchange_strong(running, true)) {
            return;
        }
        m_pool.waitForDone();
    }

    template <typename Function> void submit(Function&& function) {
        if (m_stopped.load(std::memory_order_acquire)) {
            return;
        }
        m_pendingJobs.fetch_add(1, std::memory_order_relaxed);
        try {
            m_pool.start(snow_shot::runtime::trackRuntimeWork(
                [this, function = std::forward<Function>(function)]() mutable {
                    snow_shot::platform::applyApplicationQoSToCurrentThread();
                    struct Completion final {
                        ScreenshotHistoryTaskExecutor* executor;
                        ~Completion() {
                            executor->m_pendingJobs.fetch_sub(1, std::memory_order_release);
                        }
                    } completion{this};
                    function();
                }));
        } catch (...) {
            // The runnable never started, so release its pending-job count.
            m_pendingJobs.fetch_sub(1, std::memory_order_release);
            throw;
        }
    }

    [[nodiscard]] int pendingJobs() const {
        return m_pendingJobs.load(std::memory_order_acquire);
    }
    [[nodiscard]] int workerCount() const {
        return m_pool.maxThreadCount();
    }
    [[nodiscard]] int expiryTimeout() const {
        return m_pool.expiryTimeout();
    }

  private:
    std::atomic_int m_pendingJobs{0};
    std::atomic_bool m_stopped{false};
    // Declare the pool last so it is destroyed first: shutdown() drains it
    // while the diagnostic counters are still alive, and process-exit
    // destruction then only has to join already-idle workers.
    QThreadPool m_pool;
};

ScreenshotHistoryTaskExecutor& historyTaskExecutor() {
    static ScreenshotHistoryTaskExecutor executor;
    return executor;
}

adqt::widgets::AdSelect::Option sourceOption(const QString& value, const QString& label) {
    adqt::widgets::AdSelect::Option option;
    option.value = value;
    option.label = label;
    return option;
}

QString sourceKey(storage::CaptureHistorySource source) {
    switch (source) {
    case storage::CaptureHistorySource::CopiedToClipboard:
        return QStringLiteral("clipboard");
    case storage::CaptureHistorySource::SavedToFile:
        return QStringLiteral("file");
    case storage::CaptureHistorySource::PinnedToScreen:
        return QStringLiteral("pinned");
    case storage::CaptureHistorySource::CurrentMonitor:
        return QStringLiteral("current-monitor");
    case storage::CaptureHistorySource::FocusedWindow:
        return QStringLiteral("focused-window");
    case storage::CaptureHistorySource::RepeatLastCapture:
        return QStringLiteral("repeat-last-capture");
    case storage::CaptureHistorySource::OpenedInImageEditing:
        return QStringLiteral("image-editing");
    case storage::CaptureHistorySource::OpenedInAnotherApp:
        return QStringLiteral("open-in-another-app");
    }
    return QStringLiteral("clipboard");
}

bool sameCaptures(const QVector<storage::CaptureHistoryRecord>& first,
                  const QVector<storage::CaptureHistoryRecord>& second) {
    return std::equal(first.cbegin(), first.cend(), second.cbegin(), second.cend(),
                      [](const auto& a, const auto& b) { return sameCapture(a, b); });
}

QString formattedBytes(qint64 bytes) {
    if (bytes < 1024) {
        return ScreenshotHistoryPageWidget::tr("%1 B").arg(bytes);
    }
    if (bytes < 1024 * 1024) {
        return ScreenshotHistoryPageWidget::tr("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0,
                                                            'f', 1);
    }
    return ScreenshotHistoryPageWidget::tr("%1 MB").arg(
        static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
}

class ApplicationStorageHistoryDataSource final : public ScreenshotHistoryPageDataSource {
  public:
    bool revealRecord(const QString& id) override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        if (!applicationStorage.isInitialized())
            return false;
        const auto path = applicationStorage.captureHistory().revealPath(id);
        return path && snow_shot::platform::revealInFileManager(*path);
    }

    explicit ApplicationStorageHistoryDataSource(QObject* parent = nullptr)
        : ScreenshotHistoryPageDataSource(parent) {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        connect(&applicationStorage, &storage::ApplicationStorage::captureHistoryChanged, this,
                &ScreenshotHistoryPageDataSource::historyChanged);
        connect(&applicationStorage, &storage::ApplicationStorage::captureHistoryClearFinished,
                this, &ScreenshotHistoryPageDataSource::clearFinished);
        m_cancellationToken = std::make_shared<std::atomic_bool>(false);
    }

    ~ApplicationStorageHistoryDataSource() override {
        if (m_cancellationToken != nullptr) {
            m_cancellationToken->store(true, std::memory_order_release);
        }
    }

    void cancelPending() override {
        if (m_cancellationToken != nullptr) {
            m_cancellationToken->store(true, std::memory_order_release);
        }
        m_cancellationToken = std::make_shared<std::atomic_bool>(false);
    }

    storage::CaptureHistorySnapshot snapshot() const override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        return applicationStorage.isInitialized()
                   ? applicationStorage.captureHistory().recordsSnapshot()
                   : storage::CaptureHistorySnapshot{};
    }

    std::optional<storage::CaptureHistoryAssetSet>
    displayAssets(const storage::CaptureHistoryRecord& record) const override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        return applicationStorage.isInitialized()
                   ? applicationStorage.captureHistory().displayAssets(record)
                   : std::nullopt;
    }

    bool supportsAsyncDisplayAssets() const override {
        return false;
    }

    void reportReadFailure(const storage::CaptureHistoryRecord& record,
                           const QString& reason) override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        if (applicationStorage.isInitialized()) {
            applicationStorage.captureHistory().reportReadFailure(record, reason);
        }
    }

    void requestDisplayAssets(const QVector<storage::CaptureHistoryRecord>& records,
                              quint64 generation) override {
        const QPointer<ApplicationStorageHistoryDataSource> guarded(this);
        const auto cancellationToken = m_cancellationToken;
        historyTaskExecutor().submit([guarded, records, generation, cancellationToken]() {
            if (guarded == nullptr || cancellationToken->load(std::memory_order_acquire)) {
                return;
            }
            QVector<ScreenshotHistoryAssetResolution> resolutions;
            resolutions.reserve(records.size());
            for (const storage::CaptureHistoryRecord& record : records) {
                if (guarded == nullptr || cancellationToken->load(std::memory_order_acquire)) {
                    return;
                }
                auto& applicationStorage = storage::ApplicationStorage::instance();
                resolutions.push_back(
                    {record.id, applicationStorage.isInitialized()
                                    ? applicationStorage.captureHistory().displayAssets(record)
                                    : std::nullopt});
            }
            if (guarded == nullptr || cancellationToken->load(std::memory_order_acquire)) {
                return;
            }
            QMetaObject::invokeMethod(
                guarded,
                snow_shot::runtime::trackRuntimeWork([guarded, generation,
                                                      resolutions = std::move(resolutions),
                                                      cancellationToken]() {
                    if (guarded != nullptr && !cancellationToken->load(std::memory_order_acquire)) {
                        emit guarded->displayAssetsReady(generation, resolutions);
                    }
                }),
                Qt::QueuedConnection);
        });
    }

    void requestResultImage(const storage::CaptureHistoryRecord& record,
                            quint64 generation) override {
        const QPointer<ApplicationStorageHistoryDataSource> guarded(this);
        const auto cancellationToken = m_cancellationToken;
        const auto request = snow_shot::presentation::historySelectionPinPlacement(record);
        const auto placement =
            request.isPrepared()
                ? screenshotClipboardSelectionPlacement(request.geometry.nativeGeometry,
                                                        request.initialWindowSize, request.screen)
                : std::nullopt;
        std::optional<ScreenshotClipboardAppearance> appearance;
        if (record.contentKind != storage::CaptureHistoryContentKind::Image && record.result) {
            appearance.emplace();
            appearance->rasterSize = record.result->imageSize;
            appearance->borderAppearance =
                snow_shot::presentation::historySelectionBorderAppearance(record);
            appearance->checkerboardEnabled =
                screenshotSelectionNeedsCheckerboard(appearance->borderAppearance);
        }
        historyTaskExecutor().submit([guarded, record, generation, cancellationToken, placement,
                                      appearance]() {
            if (guarded == nullptr || cancellationToken->load(std::memory_order_acquire)) {
                return;
            }
            std::shared_ptr<ScreenshotClipboardPayload> payload;
            auto& applicationStorage = storage::ApplicationStorage::instance();
            if (applicationStorage.isInitialized()) {
                auto png = applicationStorage.captureHistory().loadResultPng(record);
                if (png.has_value()) {
                    // Decode once for the DIB fallback; publish the stored PNG unchanged.
                    QImage image = snow_shot::image_codec::decode(
                        png->bytes(), snow::image::Format::png, "history");
                    if (!image.isNull() && image.size() == png->pixelSize()) {
                        payload = std::make_shared<ScreenshotClipboardPayload>(
                            ScreenshotClipboardService::prepareEncoded(
                                snow_shot::image_codec::srgbRowSource(image), png->bytes(),
                                placement, appearance));
                    } else {
                        applicationStorage.captureHistory().reportReadFailure(
                            record, QStringLiteral("Unable to read a capture-history payload"));
                    }
                }
            }
            if (guarded == nullptr || cancellationToken->load(std::memory_order_acquire)) {
                return;
            }
            QMetaObject::invokeMethod(
                guarded,
                snow_shot::runtime::trackRuntimeWork([guarded, generation, recordId = record.id,
                                                      payload = std::move(payload),
                                                      cancellationToken]() mutable {
                    if (guarded != nullptr && !cancellationToken->load(std::memory_order_acquire)) {
                        emit guarded->resultImageReady(
                            generation,
                            ScreenshotHistoryResultResolution{recordId, std::move(payload)});
                    }
                }),
                Qt::QueuedConnection);
        });
    }

    void toggleFavorite(const QString& id) override {
        auto& app = storage::ApplicationStorage::instance();
        const auto error = ScreenshotHistoryPageWidget::tr("Could not update Favorites");
        if (!app.isInitialized()) {
            emit writeFailed(error);
            return;
        }
        observeWrite(app.captureHistory().toggleFavorite(id), error);
    }

    bool requestRemove(const QVector<QString>& ids, quint64 revision) override {
        auto& app = storage::ApplicationStorage::instance();
        if (!app.isInitialized() || !app.status().writeAvailable)
            return false;
        return observeWrite(
            app.captureHistory().removeIfRevision(ids, revision),
            ScreenshotHistoryPageWidget::tr("Could not delete the selected screenshots"));
    }

    bool requestClear(quint64 revision) override {
        return observeWrite(
            storage::ApplicationStorage::instance().requestCaptureHistoryClearAsync(revision),
            ScreenshotHistoryPageWidget::tr("Could not clear screenshot history"));
    }

  private:
    bool observeWrite(std::shared_future<storage::StorageResult> result, const QString& error) {
        if (result.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
            if (result.get().success)
                return true;
            emit writeFailed(error);
            return false;
        }
        const QPointer<ApplicationStorageHistoryDataSource> guarded(this);
        historyTaskExecutor().submit([guarded, result = std::move(result), error] {
            if (result.get().success)
                return;
            QMetaObject::invokeMethod(qApp, snow_shot::runtime::trackRuntimeWork([guarded, error] {
                                          if (guarded)
                                              emit guarded->writeFailed(error);
                                      }),
                                      Qt::QueuedConnection);
        });
        return true;
    }

    std::shared_ptr<std::atomic_bool> m_cancellationToken;
};

class HistoryThumbnailReply final : public adqt::widgets::AdImageReply {
  public:
    explicit HistoryThumbnailReply(QObject* parent = nullptr) : AdImageReply(parent) {}

    void finishFailure(const QString& reason) {
        fail(reason);
    }

    void attach(adqt::widgets::AdImageReply* source,
                std::function<void(const QString&)> onFailure) {
        sourceReply_ = source;
        onFailure_ = std::move(onFailure);
        if (sourceReply_ == nullptr) {
            fail(QStringLiteral("Thumbnail source reply was unavailable"));
            return;
        }
        connect(sourceReply_, &adqt::widgets::AdImageReply::finished, this, [this]() {
            if (aborted_)
                return;
            auto* source = sourceReply_.data();
            if (source == nullptr) {
                fail(QStringLiteral("Thumbnail source reply was destroyed"));
                return;
            }
            sourceReply_.clear();
            source->deleteLater();
            if (source->isSuccessful()) {
                succeed(source->image(), source->naturalSize());
            } else {
                auto onFailure = std::move(onFailure_);
                if (onFailure)
                    onFailure(source->errorString());
                else
                    fail(source->errorString());
            }
        });
    }

    void abort() override {
        if (isFinished()) {
            return;
        }
        aborted_ = true;
        if (sourceReply_ != nullptr) {
            sourceReply_->abort();
        }
        fail(QStringLiteral("Thumbnail load aborted"));
    }

  private:
    QPointer<adqt::widgets::AdImageReply> sourceReply_;
    std::function<void(const QString&)> onFailure_;
    bool aborted_ = false;
};

class HistoryThumbnailLoader final : public adqt::widgets::AdImageLoader {
  public:
    HistoryThumbnailLoader(storage::CaptureHistoryRecord record,
                           ScreenshotHistoryPageDataSource* dataSource, QObject* parent)
        : AdImageLoader(parent), m_record(std::move(record)), m_dataSource(dataSource) {}

    adqt::widgets::AdImageReply* load(const QUrl& source,
                                      const adqt::widgets::AdImageLoadOptions& options,
                                      QObject* parent = nullptr) override {
        auto* reply = new HistoryThumbnailReply(parent);
        reply->attach(adqt::widgets::defaultAdImageLoader()->load(source, options, reply),
                      [record = m_record, dataSource = m_dataSource, reply](const QString& reason) {
                          if (dataSource)
                              dataSource->reportReadFailure(record, reason);
                          reply->finishFailure(reason);
                      });
        return reply;
    }

  private:
    storage::CaptureHistoryRecord m_record;
    QPointer<ScreenshotHistoryPageDataSource> m_dataSource;
};

QUrl historyImageSource(const QString& id, const QString& fragment) {
    QUrl source;
    source.setScheme(QStringLiteral("history"));
    source.setPath(id);
    source.setFragment(fragment);
    return source;
}

adqt::widgets::AdImageItem historyCoverItem(const QString& id, const QString& altText) {
    return {historyImageSource(id, QStringLiteral("cover")), altText};
}

quint64 historyCoverRevision(const storage::CaptureHistoryRecord& record) {
    // Capture payloads are immutable under their record ID. Include the result and the
    // fallback display metadata so a replacement record also invalidates a retained tile.
    const auto result = record.result.value_or(storage::CaptureHistoryResultRecord{});
    const auto revision =
        qHashMulti(0, record.result.has_value(), result.imageSize, result.encodedBytes);
    if (record.displays.isEmpty())
        return revision;
    const auto& display = record.displays.front();
    return qHashMulti(revision, display.stableId, display.imageSize, display.encodedBytes);
}

void loadHistoryCover(HistoryThumbnailReply* reply,
                      const std::optional<storage::CaptureHistoryAssetSet>& assets,
                      const adqt::widgets::AdImageLoadOptions& options) {
    const QUrl result = assets && assets->result ? assets->result->localFileUrl : QUrl();
    const QUrl display =
        assets && !assets->displays.isEmpty() ? assets->displays.front().localFileUrl : QUrl();
    auto* loader = adqt::widgets::defaultAdImageLoader();
    if (!result.isEmpty()) {
        // A damaged result may have a usable display. Cover failures must stay local to
        // the image request, since history read-failure reporting removes the record.
        reply->attach(loader->load(result, options, reply),
                      [reply, loader, display, result, options](const QString& reason) {
                          if (!display.isEmpty() && display != result)
                              reply->attach(loader->load(display, options, reply), {});
                          else
                              reply->finishFailure(reason);
                      });
    } else if (!display.isEmpty()) {
        reply->attach(loader->load(display, options, reply), {});
    } else {
        reply->finishFailure(QStringLiteral("History cover is unavailable"));
    }
}

// Resolve only the image being viewed, including records outside the rendered page.
class HistoryPreviewLoader final : public adqt::widgets::AdImageLoader {
  public:
    using Lookup = std::function<const storage::CaptureHistoryRecord*(const QString&)>;
    HistoryPreviewLoader(ScreenshotHistoryPageDataSource* source, Lookup lookup, QObject* parent)
        : AdImageLoader(parent), m_source(source), m_lookup(std::move(lookup)) {}

    adqt::widgets::AdImageReply* load(const QUrl& source,
                                      const adqt::widgets::AdImageLoadOptions& options,
                                      QObject* parent) override {
        auto* reply = new HistoryThumbnailReply(parent);
        const auto* found = m_lookup(source.path());
        const auto record = found ? *found : storage::CaptureHistoryRecord{};
        const QPointer<ScreenshotHistoryPageDataSource> dataSource = m_source;
        const auto resolve = [reply, record, dataSource, source, options](
                                 const std::optional<storage::CaptureHistoryAssetSet>& assets) {
            if (reply->isFinished())
                return;
            if (source.fragment() == QStringLiteral("cover")) {
                loadHistoryCover(reply, assets, options);
                return;
            }
            QUrl imageSource;
            if (assets) {
                if (source.fragment() == QStringLiteral("result")) {
                    if (assets->result)
                        imageSource = assets->result->localFileUrl;
                } else {
                    for (const auto& display : assets->displays) {
                        if (QStringLiteral("display:") + display.stableId == source.fragment()) {
                            imageSource = display.localFileUrl;
                            break;
                        }
                    }
                }
            }
            if (imageSource.isEmpty()) {
                reply->finishFailure(QStringLiteral("History image is unavailable"));
                return;
            }
            auto* loader = new HistoryThumbnailLoader(record, dataSource, reply);
            reply->attach(loader->load(imageSource, options, reply), {});
        };
        QMetaObject::invokeMethod(
            reply, snow_shot::runtime::trackRuntimeWork([reply, record, dataSource, resolve]() {
                if (reply->isFinished())
                    return;
                if (!dataSource || record.id.isEmpty()) {
                    resolve(std::nullopt);
                } else if (!dataSource->supportsAsyncDisplayAssets()) {
                    resolve(dataSource->displayAssets(record));
                } else {
                    // Page generations count up from zero; viewer requests count down.
                    static quint64 nextGeneration = std::numeric_limits<quint64>::max();
                    const quint64 generation = nextGeneration--;
                    QObject::connect(dataSource,
                                     &ScreenshotHistoryPageDataSource::displayAssetsReady, reply,
                                     [generation, record, resolve](
                                         quint64 completedGeneration,
                                         const QVector<ScreenshotHistoryAssetResolution>& results) {
                                         if (completedGeneration != generation)
                                             return;
                                         for (const auto& result : results) {
                                             if (result.recordId == record.id) {
                                                 resolve(result.assets);
                                                 return;
                                             }
                                         }
                                         resolve(std::nullopt);
                                     });
                    dataSource->requestDisplayAssets({record}, generation);
                }
            }),
            Qt::QueuedConnection);
        return reply;
    }

  private:
    QPointer<ScreenshotHistoryPageDataSource> m_source;
    Lookup m_lookup;
};

} // namespace

adqt::widgets::AdImageLoader*
createScreenshotHistoryImageLoader(const storage::CaptureHistoryRecord& record,
                                   ScreenshotHistoryPageDataSource* dataSource, QObject* parent) {
    return new HistoryThumbnailLoader(record, dataSource, parent);
}

int screenshotHistoryPendingJobCount() {
    return historyTaskExecutor().pendingJobs();
}

int screenshotHistoryWorkerCount() {
    return historyTaskExecutor().workerCount();
}

int screenshotHistoryWorkerExpiryTimeout() {
    return historyTaskExecutor().expiryTimeout();
}

void shutdownScreenshotHistoryTasks() {
    historyTaskExecutor().shutdown();
}

namespace {

constexpr EntryActionId kHistoryPrimaryActions[] = {EntryActionId::Edit, EntryActionId::Copy,
                                                    EntryActionId::Preview};
constexpr EntryActionId kHistoryMoreActions[] = {EntryActionId::Pin,
                                                 EntryActionId::Stitch,
                                                 EntryActionId::Split,
                                                 EntryActionId::ImageEditing,
                                                 EntryActionId::ImageCompression,
                                                 EntryActionId::CopyImagePath,
                                                 EntryActionId::Reveal,
                                                 EntryActionId::Delete};

class HistoryEntryWidget final : public HistoryEntryCard {
    Q_DECLARE_TR_FUNCTIONS(HistoryEntryWidget)

  public:
    static history_page::EntryAction action(EntryActionId id, bool hasResult,
                                            bool copyEnabled = true);
    HistoryEntryWidget(const storage::CaptureHistoryRecord& record,
                       const std::optional<storage::CaptureHistoryAssetSet>& assets,
                       ScreenshotHistoryPageDataSource* dataSource,
                       adqt::widgets::AdImageViewer* viewer, bool selected, bool copyEnabled,
                       std::function<void(bool)> selectionChanged,
                       std::function<void()> toggleFavorite,
                       std::function<void(EntryActionId)> actionRequested,
                       QWidget* parent = nullptr)
        : HistoryEntryCard(parent), m_record(record), m_assets(assets),
          m_selectionChanged(std::move(selectionChanged)),
          m_actionRequested(std::move(actionRequested)) {
        setObjectName(QStringLiteral("screenshotHistoryEntry-%1").arg(record.id));
        auto* details = detailsWidget();
        m_selectionCheckbox = selectionCheckbox();
        m_selectionCheckbox->setText(
            record.createdUtc.toLocalTime().toString(QStringLiteral("yyyy-MM-dd  HH:mm:ss")));
        m_selectionCheckbox->setObjectName(QStringLiteral("screenshotHistoryEntrySelection"));
        m_selectionCheckbox->setChecked(selected);
        m_favorite = new history_page::FavoriteButton(details);
        setTitleAction(m_favorite);
        m_favorite->setFavorite(record.favorite);
        connect(m_favorite, &QAbstractButton::clicked, this, std::move(toggleFavorite));
        m_sourceLabel = sourceLabel();
        m_sourceLabel->setObjectName(QStringLiteral("screenshotHistorySourceBadge"));

        const QRect selection = record.selection.rectangle;
        auto* summary = summaryLabel();
        if (record.contentKind == storage::CaptureHistoryContentKind::ResultOnly && record.result)
            summary->setText(HistoryEntryWidget::tr("%1 x %2 px")
                                 .arg(record.result->imageSize.width())
                                 .arg(record.result->imageSize.height()));
        else
            summary->setText(HistoryEntryWidget::tr("%1 x %2 px  ·  %3 display(s)")
                                 .arg(selection.width())
                                 .arg(selection.height())
                                 .arg(record.displays.size()));
        summary->setObjectName(QStringLiteral("screenshotHistoryEntrySummary"));
        auto* metadata = metadataLabel();
        const QPoint origin =
            record.desktopGeometry ? record.desktopGeometry->canvasOrigin : QPoint();
        metadata->setText(HistoryEntryWidget::tr("Position %1, %2  ·  %3")
                              .arg(qint64(selection.x()) + origin.x())
                              .arg(qint64(selection.y()) + origin.y())
                              .arg(formattedBytes(record.totalBytes)));
        metadata->setObjectName(QStringLiteral("screenshotHistoryEntryMetadata"));

        m_editButton = new adqt::widgets::AdButton(details);
        m_editButton->setObjectName(QStringLiteral("screenshotHistoryEntryEdit"));
        m_editButton->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
        m_editButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
        m_editButton->setIconRef(outlined_icons::Edit());
        addAction(m_editButton);
        m_copyButton = new adqt::widgets::AdButton(details);
        m_copyButton->setObjectName(QStringLiteral("screenshotHistoryEntryCopy"));
        m_copyButton->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
        m_copyButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
        m_copyButton->setIconRef(outlined_icons::Copy());
        m_copyButton->setEnabled(copyEnabled);
        addAction(m_copyButton);
        m_moreButton = new adqt::widgets::AdButton(details);
        m_moreButton->setObjectName(QStringLiteral("screenshotHistoryEntryMore"));
        m_moreButton->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
        m_moreButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
        m_moreButton->setHoverStyleEnabled(false);
        m_moreButton->setIconRef(outlined_icons::Ellipsis());
        addAction(m_moreButton);
        new snow_shot::presentation::ActionPopupMenu(
            m_moreButton, [this] { return createMoreMenu(); },
            snow_shot::presentation::ActionPopupMenu::Placement::BottomLeft,
            snow_shot::presentation::ActionPopupMenu::Surface::Widget);

        m_carousel = new adqt::widgets::AdCarousel(this);
        m_carousel->setObjectName(QStringLiteral("screenshotHistoryImageCarousel"));
        m_carousel->setEffect(adqt::widgets::AdCarousel::Effect::Fade);
        m_carousel->setAutoplay(false);
        m_carousel->setDraggable(true);

        auto* imageLoader = createScreenshotHistoryImageLoader(record, dataSource, this);
        adqt::widgets::AdImageItems previewItems;
        if (assets.has_value()) {
            previewItems.reserve(assets->displays.size() + (assets->result.has_value() ? 1 : 0));
            if (assets->result.has_value()) {
                adqt::widgets::AdImageItem item;
                item.source = assets->result->localFileUrl;
                item.altText = HistoryEntryWidget::tr("Screenshot result");
                previewItems.push_back(item);
            }
            for (const storage::CaptureHistoryDisplayAsset& asset : assets->displays) {
                adqt::widgets::AdImageItem item;
                item.source = asset.localFileUrl;
                item.altText = asset.name.isEmpty() ? HistoryEntryWidget::tr("Screenshot display")
                                                    : asset.name;
                previewItems.push_back(item);
            }
        }

        for (qsizetype index = 0; index < previewItems.size(); ++index) {
            auto* slide = new QWidget;
            auto* slideLayout = new QVBoxLayout(slide);
            slideLayout->setContentsMargins(0, 0, 0, 0);
            slideLayout->setSpacing(4);
            auto* image = new adqt::widgets::AdImage(slide);
            image->setObjectName(QStringLiteral("screenshotHistoryImage"));
            adqt::widgets::AdImage::SemanticStyles imageStyles;
            imageStyles.root.borderColor = QColor(Qt::transparent);
            image->setSemanticStyles(imageStyles);
            image->setLoadingPolicy(adqt::widgets::AdImage::LoadingPolicy::WhenVisible);
            image->setDecodePolicy(adqt::widgets::AdImage::DecodePolicy::FitWidget);
            image->setRetryOnFailure(false);
            image->setViewer(viewer);
            image->setImageLoader(imageLoader);
            QUrl previewSource;
            previewSource.setScheme(QStringLiteral("history"));
            previewSource.setPath(record.id);
            const bool isResult = assets->result && index == 0;
            previewSource.setFragment(
                isResult ? QStringLiteral("result")
                         : QStringLiteral("display:") +
                               assets->displays[index - (assets->result ? 1 : 0)].stableId);
            image->setProperty("historyPreviewSource", previewSource);
            m_images.push_back(image);
            image->setPreferredImageSize(QSize(kPreviewWidth, kPreviewHeight));
            image->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
            image->setAltText(previewItems[index].altText);
            image->setSource(previewItems[index].source);
            slideLayout->addWidget(image, 1);
            m_carousel->addSlide(slide);
        }

        if (m_carousel->count() == 0) {
            m_previewPlaceholder = new QLabel(this);
            m_previewPlaceholder->setObjectName(
                QStringLiteral("screenshotHistoryPreviewPlaceholder"));
            m_previewPlaceholder->setAlignment(Qt::AlignCenter);
            m_carousel->addSlide(m_previewPlaceholder);
        }
        const bool multiple = m_carousel->count() > 1;
        m_carousel->setArrowsVisible(multiple);
        m_carousel->setDotsVisible(multiple);
        m_carousel->setInfinite(multiple);
        setPreviewWidget(m_carousel);

        connect(m_editButton, &QAbstractButton::clicked, this,
                [this] { m_actionRequested(EntryActionId::Edit); });
        connect(m_selectionCheckbox, &QAbstractButton::toggled, this,
                [this](bool checked) { m_selectionChanged(checked); });
        connect(m_copyButton, &QAbstractButton::clicked, this,
                [this] { m_actionRequested(EntryActionId::Copy); });

        retranslateUi();
    }

    bool matchesRecord(const storage::CaptureHistoryRecord& record) const {
        return sameCapture(m_record, record);
    }

    void setFavorite(bool favorite) {
        m_record.favorite = favorite;
        m_favorite->setFavorite(favorite);
    }

    void applyTheme(const styles::ThemeColorScheme& scheme) {
        HistoryEntryCard::applyTheme(scheme);
        m_favorite->applyTheme(scheme);
    }

    bool matchesAssets(const std::optional<storage::CaptureHistoryAssetSet>& assets) const {
        return m_assets == assets;
    }

    void refreshThumbnails(quint64 generation) {
        // A retained favorite may keep the same URLs even after its files are restored.
        // Retry failed images once per asset refresh, regardless of how often the row rebinds.
        if (m_thumbnailGeneration == generation)
            return;
        m_thumbnailGeneration = generation;
        for (auto* image : m_images) {
            if (image->loadFailed())
                image->reload();
        }
    }

    void setSelected(bool selected) {
        if (m_selectionCheckbox == nullptr || m_selectionCheckbox->isChecked() == selected) {
            return;
        }
        const QSignalBlocker blocker(m_selectionCheckbox);
        m_selectionCheckbox->setChecked(selected);
    }

    void updatePreviewRows(int firstRow) {
        for (auto* image : m_images) {
            const QString fragment = image->property("historyPreviewSource").toUrl().fragment();
            int relative = -1;
            if (fragment == QStringLiteral("result") && m_record.result)
                relative = 0;
            for (int index = 0; relative < 0 && index < m_record.displays.size(); ++index)
                if (fragment == QStringLiteral("display:") + m_record.displays[index].stableId)
                    relative = index + (m_record.result ? 1 : 0);
            image->setPreviewRow(firstRow < 0 || relative < 0 ? -1 : firstRow + relative);
        }
    }

    void setCopyEnabled(bool enabled) {
        if (m_copyButton != nullptr) {
            m_copyButton->setEnabled(enabled);
        }
    }

    void retranslateUi() {
        switch (m_record.source) {
        case storage::CaptureHistorySource::CopiedToClipboard:
            m_sourceLabel->setText(HistoryEntryWidget::tr("Copy to clipboard"));
            break;
        case storage::CaptureHistorySource::SavedToFile:
            m_sourceLabel->setText(HistoryEntryWidget::tr("Save as file"));
            break;
        case storage::CaptureHistorySource::PinnedToScreen:
            m_sourceLabel->setText(HistoryEntryWidget::tr("Pin to screen"));
            break;
        case storage::CaptureHistorySource::CurrentMonitor:
            m_sourceLabel->setText(HistoryEntryWidget::tr("Current monitor"));
            break;
        case storage::CaptureHistorySource::FocusedWindow:
            m_sourceLabel->setText(HistoryEntryWidget::tr("Focused window"));
            break;
        case storage::CaptureHistorySource::RepeatLastCapture:
            m_sourceLabel->setText(HistoryEntryWidget::tr("Last screenshot selection"));
            break;
        case storage::CaptureHistorySource::OpenedInImageEditing:
            m_sourceLabel->setText(HistoryEntryWidget::tr("Image editing"));
            break;
        case storage::CaptureHistorySource::OpenedInAnotherApp:
            m_sourceLabel->setText(HistoryEntryWidget::tr("Open in another app"));
            break;
        }
        history_page::updateEntryButton(m_editButton,
                                        action(EntryActionId::Edit, m_record.result.has_value()));
        history_page::updateEntryButton(m_copyButton,
                                        action(EntryActionId::Copy, m_record.result.has_value(),
                                               m_copyButton->isEnabledTo(this)));
        m_moreButton->setText(HistoryEntryWidget::tr("More"));
        m_moreButton->setToolTip(HistoryEntryWidget::tr("More actions"));
        m_moreButton->setAccessibleName(HistoryEntryWidget::tr("More actions"));
        if (m_moreMenu) {
            history_page::updateEntryMenu(m_moreMenu, [this](EntryActionId id) {
                return action(id, m_record.result.has_value());
            });
        }
        if (m_previewPlaceholder != nullptr) {
            m_previewPlaceholder->setText(m_assets.has_value()
                                              ? HistoryEntryWidget::tr("Preview unavailable")
                                              : HistoryEntryWidget::tr("Loading preview…"));
        }
    }

  protected:
    void changeEvent(QEvent* event) override {
        QFrame::changeEvent(event);
        if (event != nullptr && event->type() == QEvent::LanguageChange) {
            retranslateUi();
        }
    }

  private:
    adqt::widgets::AdContextMenu* createMoreMenu() {
        auto* menu = new adqt::widgets::AdContextMenu(this);
        menu->setObjectName(QStringLiteral("screenshotHistoryEntryMoreMenu"));
        m_moreMenu = menu;
        for (const auto id : kHistoryMoreActions) {
            history_page::addEntryAction(
                menu, id, action(id, m_record.result.has_value()), [this, id] {
                    if (id == EntryActionId::Delete) {
                        QTimer::singleShot(0, this, [this, id] { m_actionRequested(id); });
                    } else {
                        m_actionRequested(id);
                    }
                });
        }
        return menu;
    }

    storage::CaptureHistoryRecord m_record;
    std::optional<storage::CaptureHistoryAssetSet> m_assets;
    std::function<void(bool)> m_selectionChanged;
    std::function<void(EntryActionId)> m_actionRequested;
    history_page::FavoriteButton* m_favorite = nullptr;
    adqt::widgets::AdCheckbox* m_selectionCheckbox = nullptr;
    QLabel* m_sourceLabel = nullptr;
    adqt::widgets::AdButton* m_editButton = nullptr;
    adqt::widgets::AdButton* m_copyButton = nullptr;
    adqt::widgets::AdButton* m_moreButton = nullptr;
    QPointer<adqt::widgets::AdContextMenu> m_moreMenu;
    adqt::widgets::AdCarousel* m_carousel = nullptr;
    QVector<adqt::widgets::AdImage*> m_images;
    quint64 m_thumbnailGeneration = 0;
    QLabel* m_previewPlaceholder = nullptr;
};

history_page::EntryAction HistoryEntryWidget::action(EntryActionId id, bool hasResult,
                                                     bool copyEnabled) {
    switch (id) {
    case EntryActionId::Edit:
        return {QStringLiteral("screenshotHistoryEntryEdit"), tr("Edit"), outlined_icons::Edit(),
                tr("Edit screenshot history entry")};
    case EntryActionId::Copy:
        return {.objectName = QStringLiteral("screenshotHistoryEntryCopy"),
                .text = tr("Copy"),
                .icon = outlined_icons::Copy(),
                .tooltip = tr("Copy screenshot result"),
                .enabled = copyEnabled,
                .visible = hasResult};
    case EntryActionId::Preview:
        return {QStringLiteral("screenshotHistoryEntryPreviewAction"),
                history_page::previewActionText(), outlined_icons::Eye()};
    case EntryActionId::Pin:
        return {QStringLiteral("screenshotHistoryEntryPin"), tr("Pin to screen"),
                custom_outlined_icons::PinToScreen(),
                hasResult ? tr("Pin this screenshot to the screen")
                          : tr("This screenshot cannot be pinned"),
                hasResult};
    case EntryActionId::Stitch:
        return {.objectName = QStringLiteral("screenshotHistoryEntryStitch"),
                .text = tr("Stitch images"),
                .icon = custom_outlined_icons::ImageStitching(),
                .enabled = hasResult};
    case EntryActionId::Split:
        return {.objectName = QStringLiteral("screenshotHistoryEntrySplit"),
                .text = QCoreApplication::translate(
                    "ImageSplitWindow", QT_TRANSLATE_NOOP("ImageSplitWindow", "Image splitting")),
                .icon = custom_outlined_icons::ImageSplitting(),
                .enabled = hasResult};
    case EntryActionId::ImageEditing:
        return {QStringLiteral("screenshotHistoryEntryImageEditing"), tr("Image editing"),
                custom_outlined_icons::ImageEditing()};
    case EntryActionId::ImageCompression:
        return {.objectName = QStringLiteral("screenshotHistoryEntryImageCompression"),
                .text = tr("Image compression"),
                .icon = custom_outlined_icons::ImageCompression(),
                .enabled = hasResult};
    case EntryActionId::CopyImagePath:
        return {.objectName = QStringLiteral("screenshotHistoryEntryCopyImagePath"),
                .text = history_page::copyImagePathActionText(),
                .icon = outlined_icons::Copy(),
                .enabled = hasResult};
    case EntryActionId::Reveal:
        return {QStringLiteral("screenshotHistoryEntryReveal"), history_page::revealActionText(),
                custom_outlined_icons::RevealInFolder()};
    case EntryActionId::Delete:
        return {.objectName = QStringLiteral("screenshotHistoryEntryDelete"),
                .text = tr("Delete"),
                .icon = outlined_icons::IconDelete(),
                .tooltip = tr("Delete history entry"),
                .danger = true};
    case EntryActionId::Show:
        break;
    }
    return {};
}
} // namespace

ScreenshotHistoryPageWidget::ScreenshotHistoryPageWidget(QWidget* parent)
    : ScreenshotHistoryPageWidget(nullptr, parent) {}

ScreenshotHistoryPageWidget::ScreenshotHistoryPageWidget(
    ScreenshotHistoryPageDataSource* dataSource, QWidget* parent)
    : QWidget(parent),
      m_dataSource(dataSource != nullptr ? dataSource
                                         : new ApplicationStorageHistoryDataSource(this)),
      m_viewMode(storage::InterfaceSettings().screenshotHistoryViewMode()),
      m_colorScheme(styles::ThemeManager::instance().themeColorScheme()) {
    m_previewViewer = new adqt::widgets::AdImageViewer(this);
    m_previewViewer->setOwnerWindow(this);
    m_previewViewer->setImageLoader(new HistoryPreviewLoader(
        m_dataSource, [this](const QString& id) { return filteredRecord(id); }, m_previewViewer));
    m_previewModel = new history_page::PreviewModel(m_previewViewer);
    m_previewViewer->setModel(m_previewModel);
    setObjectName(QStringLiteral("screenshotHistoryPage"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    const auto metric = m_colorScheme.metricAlias;
    auto* pageContainer = new PageContainerWidget(metric, this);
    pageContainer->setObjectName(QStringLiteral("screenshotHistoryPageContainer"));
    m_scrollArea = pageContainer->scrollArea();
    m_scrollArea->setObjectName(QStringLiteral("screenshotHistoryScrollArea"));
    QWidget* content = pageContainer->contentWidget();
    content->setObjectName(QStringLiteral("screenshotHistoryContent"));
    auto* contentLayout = pageContainer->contentLayout();
    contentLayout->setSpacing(0);
    root->addWidget(pageContainer, 1);

    auto* titleGroup = new QWidget(content);
    auto* titleLayout = new QVBoxLayout(titleGroup);
    titleLayout->setContentsMargins(0, 0, 0, 0);
    titleLayout->setSpacing(metric.marginXXS);
    m_titleLabel = new QLabel(titleGroup);
    m_titleLabel->setObjectName(QStringLiteral("screenshotHistoryTitle"));
    m_titleLabel->setWordWrap(true);
    m_countLabel = new QLabel(titleGroup);
    m_countLabel->setObjectName(QStringLiteral("screenshotHistoryCountLabel"));
    titleLayout->addWidget(m_titleLabel);
    titleLayout->addWidget(m_countLabel);

    auto* actions = new QWidget(content);
    actions->setObjectName(QStringLiteral("screenshotHistoryActions"));
    auto* actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->setSpacing(metric.marginXS);
    m_viewSwitch = new adqt::widgets::AdSegmented(actions);
    m_viewSwitch->setObjectName(QStringLiteral("screenshotHistoryViewMode"));
    actionsLayout->addWidget(m_viewSwitch, 0);
    m_deleteAllButton = new ThemedHeaderIconButton(metric, outlined_icons::IconDelete(), actions);
    m_deleteAllButton->setObjectName(QStringLiteral("screenshotHistoryDeleteAll"));
    m_deleteAllButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
    actionsLayout->addWidget(m_deleteAllButton, 0);

    m_refreshButton = new ThemedHeaderIconButton(metric, outlined_icons::Reload(), actions);
    m_refreshButton->setObjectName(QStringLiteral("screenshotHistoryRefresh"));
    actionsLayout->addWidget(m_refreshButton, 0);

    auto* headerLayout = new QHBoxLayout;
    headerLayout->setContentsMargins(0, metric.marginMD, 0, 0);
    headerLayout->setSpacing(12);
    headerLayout->addWidget(titleGroup, 1);
    headerLayout->addWidget(actions, 0, Qt::AlignTop);
    contentLayout->addLayout(headerLayout);
    contentLayout->addSpacing(metric.marginSM);

    auto* filtersHost = new QWidget(content);
    filtersHost->setObjectName(QStringLiteral("screenshotHistoryFilters"));
    filtersHost->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* filtersLayout =
        new adqt::widgets::detail::FlowLayout(filtersHost, 0, metric.marginXS, metric.marginXS);
    m_favoriteFilter = new adqt::widgets::AdSegmented(filtersHost);
    m_favoriteFilter->setObjectName(QStringLiteral("screenshotHistoryFavoriteFilter"));
    filtersLayout->addWidget(m_favoriteFilter);
    m_sourceFilter = new adqt::widgets::AdSelect(filtersHost);
    m_sourceFilter->setObjectName(QStringLiteral("screenshotHistorySourceFilter"));
    history_page::configureSourceFilter(m_sourceFilter);
    filtersLayout->addWidget(m_sourceFilter);

    m_dateRangeFilter = new adqt::widgets::AdDateRangePicker(filtersHost);
    m_dateRangeFilter->setObjectName(QStringLiteral("screenshotHistoryDateRangeFilter"));
    history_page::configureDateFilter(m_dateRangeFilter);
    filtersLayout->addWidget(m_dateRangeFilter);
    contentLayout->addWidget(filtersHost, 0);
    contentLayout->addSpacing(metric.marginSM);

    m_selectionBar = new QWidget(content);
    m_selectionBar->setObjectName(QStringLiteral("screenshotHistorySelectionBar"));
    m_selectionBar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* selectionBarOuterLayout = new QVBoxLayout(m_selectionBar);
    selectionBarOuterLayout->setContentsMargins(0, 0, 0, metric.margin);
    selectionBarOuterLayout->setSpacing(0);
    m_selectionPanel = new HistorySelectionBar(m_selectionBar);
    m_selectionPanel->setObjectName(QStringLiteral("screenshotHistorySelectionPanel"));
    m_selectionPanel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_selectionBarLayout = new QBoxLayout(QBoxLayout::LeftToRight, m_selectionPanel);
    m_selectionBarLayout->setContentsMargins(metric.paddingLG, metric.paddingSM, metric.paddingLG,
                                             metric.paddingSM);
    m_selectionBarLayout->setSpacing(metric.marginXS);
    m_selectionSummary = new QLabel(m_selectionPanel);
    m_selectionSummary->setObjectName(QStringLiteral("screenshotHistorySelectionSummary"));
    m_selectionBarLayout->addWidget(m_selectionSummary, 0, Qt::AlignVCenter);
    m_selectionBarLayout->addStretch(1);

    m_selectionActions = new QWidget(m_selectionPanel);
    m_selectionActions->setObjectName(QStringLiteral("screenshotHistorySelectionActions"));
    m_selectionActions->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto* selectionActionsLayout = new QHBoxLayout(m_selectionActions);
    selectionActionsLayout->setContentsMargins(0, 0, 0, 0);
    selectionActionsLayout->setSpacing(metric.margin);
    m_deleteSelectedButton = new adqt::widgets::AdButton(m_selectionActions);
    m_deleteSelectedButton->setObjectName(QStringLiteral("screenshotHistoryDeleteSelected"));
    history_page::configureSelectionAction(m_deleteSelectedButton, true);
    selectionActionsLayout->addWidget(m_deleteSelectedButton);
    m_batchActionsButton = new adqt::widgets::AdButton(m_selectionActions);
    m_batchActionsButton->setObjectName(QStringLiteral("screenshotHistoryBatchActions"));
    history_page::configureSelectionAction(m_batchActionsButton, false);
    selectionActionsLayout->addWidget(m_batchActionsButton);
    m_selectAllButton = new adqt::widgets::AdButton(m_selectionActions);
    m_selectAllButton->setObjectName(QStringLiteral("screenshotHistorySelectAll"));
    history_page::configureSelectionAction(m_selectAllButton, false);
    selectionActionsLayout->addWidget(m_selectAllButton);
    m_deselectAllButton = new adqt::widgets::AdButton(m_selectionActions);
    m_deselectAllButton->setObjectName(QStringLiteral("screenshotHistoryDeselectAll"));
    history_page::configureSelectionAction(m_deselectAllButton, false);
    selectionActionsLayout->addWidget(m_deselectAllButton);
    m_selectionBarLayout->addWidget(m_selectionActions, 0, Qt::AlignRight | Qt::AlignVCenter);
    selectionBarOuterLayout->addWidget(m_selectionPanel);
    pageContainer->addStickyWidget(m_selectionBar, metric.marginSM);

    m_deleteAllConfirmation = new adqt::widgets::AdPopconfirm(content);
    m_deleteAllConfirmation->setObjectName(QStringLiteral("screenshotHistoryDeleteAllConfirm"));
    m_deleteAllConfirmation->setSourceWidget(m_deleteAllButton);
    history_page::configureDeleteConfirmation(m_deleteAllConfirmation);
    m_deleteSelectedConfirmation = new adqt::widgets::AdPopconfirm(content);
    m_deleteSelectedConfirmation->setObjectName(
        QStringLiteral("screenshotHistoryDeleteSelectedConfirm"));
    m_deleteSelectedConfirmation->setSourceWidget(m_deleteSelectedButton);
    history_page::configureDeleteConfirmation(m_deleteSelectedConfirmation);
    // Decide which confirmation to show from the complete set of deletion targets.
    m_deleteAllConfirmation->setTriggers({});
    m_deleteSelectedConfirmation->setTriggers({});

    m_entriesHost = new QWidget(content);
    m_entriesHost->setObjectName(QStringLiteral("screenshotHistoryEntries"));
    m_entriesHost->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_emptyStateMinimumHeight = kEmptyStateBaselineHeight;
    m_entriesLayout = new QVBoxLayout(m_entriesHost);
    m_entriesLayout->setContentsMargins(0, 0, 0, 0);
    m_entriesLayout->setSpacing(metric.marginSM);
    m_entryViewport = new snow_shot::presentation::components::HistoryEntryViewport(
        m_scrollArea, m_entriesHost, m_entriesLayout, [this] { rebuildEntries(false); }, this);
    m_entryGrid = new HistoryEntryGrid(
        m_entriesHost, m_entryViewport, m_previewViewer->imageLoader(),
        QStringLiteral("screenshotHistory"),
        [this](QWidget* tile, const QString& id) { return createGridMenu(tile, id); },
        [this](const QString& id, bool selected) { handleEntrySelectionChanged(id, selected); });
    connect(m_entryGrid, &HistoryEntryGrid::imageDragRequested, this,
            &ScreenshotHistoryPageWidget::requestImageDrag);
    connect(m_entryGrid, &HistoryEntryGrid::favoriteToggleRequested, this,
            &ScreenshotHistoryPageWidget::toggleFavorite);
    contentLayout->addWidget(m_entriesHost, 1);

    m_emptyIcon = new QLabel(m_entriesHost);
    m_emptyIcon->setObjectName(QStringLiteral("screenshotHistoryEmptyIcon"));
    m_emptyIcon->setAlignment(Qt::AlignCenter);
    m_emptyIcon->setFixedSize(96, 62);
    m_emptyIcon->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    m_emptyTitle = new QLabel(m_entriesHost);
    m_emptyTitle->setObjectName(QStringLiteral("screenshotHistoryEmptyTitle"));
    m_emptyTitle->setAlignment(Qt::AlignCenter);
    m_emptyDescription = new QLabel(m_entriesHost);
    m_emptyDescription->setObjectName(QStringLiteral("screenshotHistoryEmptyDescription"));
    m_emptyDescription->setAlignment(Qt::AlignCenter);
    m_emptyDescription->setWordWrap(true);

    m_entryViewport->setEmptyState(m_emptyIcon, m_emptyTitle, m_emptyDescription);

    m_pagination = new adqt::widgets::AdPagination(content);
    m_pagination->setObjectName(QStringLiteral("screenshotHistoryPagination"));
    history_page::configurePagination(m_pagination,
                                      storage::InterfaceSettings().screenshotHistoryPageSize());
    m_pagination->setTotalTextFormatter(
        [](int total, const adqt::widgets::AdPagination::Range& range) {
            return ScreenshotHistoryPageWidget::tr("%1-%2 of %3")
                .arg(range.first)
                .arg(range.last)
                .arg(total);
        });
    contentLayout->addSpacing(14);
    contentLayout->addWidget(m_pagination, 0);

    connect(m_viewSwitch, &adqt::widgets::AdSegmented::currentValueChanged, this,
            [this](const QVariant& value) { setViewMode(value.value<HistoryViewMode>()); });
    const auto filterChanged = [this] {
        clearSelection();
        rebuildFilteredRecords(true);
    };
    connect(m_favoriteFilter, &adqt::widgets::AdSegmented::currentValueChanged, this,
            filterChanged);
    connect(m_sourceFilter, &adqt::widgets::AdSelect::currentValuesChanged, this, filterChanged);
    connect(m_dateRangeFilter, &adqt::widgets::AdDateRangePicker::rangeChanged, this,
            filterChanged);
    connect(m_refreshButton, &QAbstractButton::clicked, this,
            &ScreenshotHistoryPageWidget::refresh);
    const auto connectDeletion = [this](adqt::widgets::AdButton* button,
                                        adqt::widgets::AdPopconfirm* popup, DeleteScope scope) {
        connect(button, &QAbstractButton::clicked, this, [this, scope] { confirmDeletion(scope); });
        connect(popup, &adqt::widgets::AdPopconfirm::accepted, this,
                [this, scope] { acceptDeletion(scope); });
        connect(popup, &adqt::widgets::AdPopconfirm::visibleChanged, this,
                [this, scope](bool visible) {
                    if (!visible && m_pendingDeletion && m_pendingDeletion->scope == scope &&
                        !m_pendingDeletion->includesFavorites)
                        m_pendingDeletion.reset();
                });
    };
    connectDeletion(m_deleteAllButton, m_deleteAllConfirmation, DeleteScope::All);
    connectDeletion(m_deleteSelectedButton, m_deleteSelectedConfirmation, DeleteScope::Selection);
    connect(m_selectAllButton, &QAbstractButton::clicked, this,
            &ScreenshotHistoryPageWidget::selectCurrentPage);
    new snow_shot::presentation::ActionPopupMenu(
        m_batchActionsButton,
        [this] {
            auto* menu = new adqt::widgets::AdContextMenu(this);
            menu->setObjectName(QStringLiteral("screenshotHistoryBatchActionsMenu"));
            m_batchStitchAction = menu->addItem(QString(), custom_outlined_icons::ImageStitching());
            m_batchStitchAction->setObjectName(QStringLiteral("screenshotHistoryBatchStitch"));
            m_batchPinAction = menu->addItem(QString(), custom_outlined_icons::PinToScreen());
            m_batchPinAction->setObjectName(QStringLiteral("screenshotHistoryBatchPin"));
            m_batchCopyFilesAction = menu->addItem(QString(), outlined_icons::Copy());
            m_batchCopyFilesAction->setObjectName(
                QStringLiteral("screenshotHistoryBatchCopyFiles"));
            m_batchSaveAction = menu->addItem(QString(), custom_outlined_icons::Save());
            m_batchSaveAction->setObjectName(QStringLiteral("screenshotHistoryBatchSave"));
            updateBatchActions();
            connect(m_batchStitchAction, &QAction::triggered, this, [this] {
                const auto selected = selectedRecords();
                if (!selected.isEmpty())
                    emit stitchImagesRequested(selected);
            });
            connect(m_batchPinAction, &QAction::triggered, this, [this] {
                QStringList selected;
                for (const auto& record : std::as_const(m_records)) {
                    if (m_selectedRecordIds.contains(record.id) && record.result.has_value())
                        selected.append(record.id);
                }
                for (const auto& id : std::as_const(selected)) {
                    emit pinRequested(id);
                }
            });
            using snow_shot::presentation::HistoryBatchExportAction;
            connect(m_batchCopyFilesAction, &QAction::triggered, this, [this] {
                emit batchExportRequested({HistoryBatchExportAction::CopyFiles, selectedRecords()});
            });
            connect(m_batchSaveAction, &QAction::triggered, this, [this] {
                emit batchExportRequested(
                    {HistoryBatchExportAction::SaveAsFile, selectedRecords()});
            });
            return menu;
        },
        snow_shot::presentation::ActionPopupMenu::Placement::BottomLeft,
        snow_shot::presentation::ActionPopupMenu::Surface::Widget);
    connect(m_deselectAllButton, &QAbstractButton::clicked, this,
            &ScreenshotHistoryPageWidget::clearSelection);
    connect(m_pagination, &adqt::widgets::AdPagination::currentPageChanged, this, [this](int) {
        if (!m_updatingPagination) {
            m_entryViewport->resetScroll();
            rebuildPage();
        }
    });
    connect(m_pagination, &adqt::widgets::AdPagination::pageSizeChanged, this,
            [this](int pageSize) {
                storage::InterfaceSettings().setScreenshotHistoryPageSize(pageSize);
                if (!m_updatingPagination) {
                    m_entryViewport->resetScroll();
                    rebuildPage();
                }
            });

    connect(m_dataSource, &ScreenshotHistoryPageDataSource::historyChanged, this,
            &ScreenshotHistoryPageWidget::handleHistoryChanged);
    connect(m_dataSource, &ScreenshotHistoryPageDataSource::writeFailed, this,
            [this](const QString& message) {
                adqt::widgets::AdMessage::Request request;
                request.key = QStringLiteral("screenshotHistoryWriteFailure");
                request.content = message;
                adqt::widgets::AdMessageService::error(std::move(request), window());
            });
    connect(m_dataSource, &ScreenshotHistoryPageDataSource::displayAssetsReady, this,
            &ScreenshotHistoryPageWidget::handleDisplayAssetsReady);
    connect(m_dataSource, &ScreenshotHistoryPageDataSource::resultImageReady, this,
            &ScreenshotHistoryPageWidget::handleResultImageReady);
    connect(m_dataSource, &ScreenshotHistoryPageDataSource::clearFinished, this,
            [this](bool, const QString&) {
                m_deleteAllButton->setEnabled(true);
                handleHistoryChanged();
            });

    const auto& themeManager = styles::ThemeManager::instance();
    connect(&themeManager, &styles::ThemeManager::themeChanged, this,
            &ScreenshotHistoryPageWidget::applyTheme);
    connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged, this,
            [this] { updateSkinBackgrounds(); });
    retranslateUi();
    applyTheme(m_colorScheme);
}

ScreenshotHistoryPageWidget::~ScreenshotHistoryPageWidget() {
    if (m_dataSource != nullptr) {
        m_dataSource->cancelPending();
    }
}

void ScreenshotHistoryPageWidget::refresh() {
    auto snapshot = m_dataSource ? m_dataSource->snapshot() : storage::CaptureHistorySnapshot{};
    const bool changed = m_revision != snapshot.revision;
    if (changed)
        dismissDeletion();
    m_revision = snapshot.revision;
    // A star is metadata. Keep pending loads, the preview model and visible images
    // alive when the capture set has not changed.
    if (!changed || !sameCaptures(snapshot.records, m_records)) {
        cancelPendingLoads();
        m_resolvedAssets.clear();
    }
    m_records = std::move(snapshot.records);
    m_refreshQueued = false;
    m_dirty = false;
    rebuildFilteredRecords(false);
}

void ScreenshotHistoryPageWidget::cancelPendingLoads() {
    if (m_dataSource != nullptr) {
        if (m_viewMode == HistoryViewMode::Grid && m_dataSource->supportsAsyncDisplayAssets()) {
            // The source cancels unresolved asset requests without delivering a reply.
            m_entryGrid->cancelPendingLoads();
            m_previewViewer->close();
        }
        m_dataSource->cancelPending();
    }
    ++m_assetGeneration;
    ++m_resultGeneration;
    m_pendingResultRecordIds.clear();
    m_pendingAssetIds.clear();
}

void ScreenshotHistoryPageWidget::setActive(bool active) {
    if (!active) {
        dismissDeletion();
        m_previewViewer->close();
        cancelPendingLoads();
        m_active = false;
        // Any page-facing work canceled while hidden must be resubmitted when
        // the route becomes active again.
        m_dirty = true;
        return;
    }
    if (m_active == active) {
        if (m_active && m_dirty) {
            refresh();
        }
        return;
    }
    m_active = active;
    if (m_active && m_dirty) {
        refresh();
    }
}

bool ScreenshotHistoryPageWidget::isActive() const {
    return m_active;
}

void ScreenshotHistoryPageWidget::setViewMode(HistoryViewMode mode) {
    if (m_viewMode == mode)
        return;
    m_viewMode = mode;
    storage::InterfaceSettings().setScreenshotHistoryViewMode(mode);
    dismissDeletion();

    m_entryViewport->resetScroll();
    rebuildPreview(true);
    rebuildPage();
}

adqt::widgets::AdContextMenu* ScreenshotHistoryPageWidget::createGridMenu(QWidget* tile,
                                                                          const QString& id) {
    const auto* entry = filteredRecord(id);
    if (!entry)
        return nullptr;
    auto* menu = new adqt::widgets::AdContextMenu(tile);
    menu->setObjectName(QStringLiteral("screenshotHistoryGridMenu"));
    const auto addAction = [&](EntryActionId action) {
        history_page::addEntryAction(
            menu, action,
            HistoryEntryWidget::action(action, entry->result.has_value(),
                                       !m_pendingResultRecordIds.contains(id)),
            [this, id, action] {
                QTimer::singleShot(0, this, [this, id, action] {
                    if (m_active && m_viewMode == HistoryViewMode::Grid)
                        runEntryAction(action, id);
                });
            });
    };
    for (const auto action : kHistoryPrimaryActions)
        addAction(action);
    menu->addSeparator();
    for (const auto action : kHistoryMoreActions)
        addAction(action);
    return menu;
}

void ScreenshotHistoryPageWidget::runEntryAction(EntryActionId action, const QString& id) {
    const auto* entry = filteredRecord(id);
    if (!entry)
        return;
    const auto record = *entry;
    const auto definition = HistoryEntryWidget::action(action, record.result.has_value(),
                                                       !m_pendingResultRecordIds.contains(id));
    if (!definition.enabled || !definition.visible)
        return;

    switch (action) {
    case EntryActionId::Edit:
        emit editRequested(id);
        break;
    case EntryActionId::Copy:
        copyEntry(record);
        break;
    case EntryActionId::Preview:
        m_previewViewer->openAt(m_recordPositions.value(id).previewRow);
        break;
    case EntryActionId::Pin:
        emit pinRequested(id);
        break;
    case EntryActionId::Stitch:
        emit stitchImagesRequested({record});
        break;
    case EntryActionId::Split:
        emit splitRequested(record);
        break;
    case EntryActionId::ImageEditing:
        emit imageEditingRequested(record);
        break;
    case EntryActionId::ImageCompression:
        emit imageCompressionRequested(record);
        break;
    case EntryActionId::CopyImagePath: {
        const auto assets = m_dataSource ? m_dataSource->displayAssets(record) : std::nullopt;
        history_page::copyImagePath(
            assets && assets->result ? assets->result->localFileUrl.toLocalFile() : QString(),
            this);
        break;
    }
    case EntryActionId::Reveal:
        if (!m_dataSource || !m_dataSource->revealRecord(id))
            history_page::showRevealFailure(this);
        break;
    case EntryActionId::Delete:
        confirmDeletion(DeleteScope::Entry, id);
        break;
    case EntryActionId::Show:
        break;
    }
}

void ScreenshotHistoryPageWidget::toggleFavorite(const QString& id) {
    if (m_active && m_dataSource && filteredRecord(id))
        m_dataSource->toggleFavorite(id);
}

void ScreenshotHistoryPageWidget::handleHistoryChanged() {
    m_dirty = true;
    if (m_active) {
        queueRefresh();
    }
}

void ScreenshotHistoryPageWidget::queueRefresh() {
    if (m_refreshQueued) {
        return;
    }
    m_refreshQueued = true;
    QTimer::singleShot(0, this, [this]() {
        m_refreshQueued = false;
        if (m_active && m_dirty) {
            refresh();
        }
    });
}

void ScreenshotHistoryPageWidget::rebuildFilteredRecords(bool resetPage) {
    if (resetPage)
        m_entryViewport->resetScroll();
    QVector<storage::CaptureHistoryRecord> filtered;
    const auto filter = history_page::currentFilter(m_sourceFilter, m_dateRangeFilter);
    const bool favoritesOnly = m_favoriteFilter->currentValue().toBool();
    if (filter.isEmpty() && !favoritesOnly) {
        filtered = m_records;
    } else {
        for (const auto& record : std::as_const(m_records)) {
            if ((!favoritesOnly || record.favorite) &&
                filter.matches(sourceKey(record.source), record.createdUtc))
                filtered.push_back(record);
        }
    }
    const bool previewChanged = !sameCaptures(filtered, m_filteredRecords);
    m_filteredRecords = std::move(filtered);
    history_page::updatePagination(m_pagination, static_cast<int>(m_filteredRecords.size()),
                                   resetPage, m_updatingPagination);
    rebuildPreview(previewChanged);
    m_selectedRecordIds.removeIf(
        [this](const QString& id) { return !m_recordPositions.contains(id); });
    updateHeader();
    rebuildPage();
}

const storage::CaptureHistoryRecord*
ScreenshotHistoryPageWidget::filteredRecord(const QString& id) const {
    const auto it = m_recordPositions.constFind(id);
    return it == m_recordPositions.cend() ? nullptr : &m_filteredRecords.at(it->recordIndex);
}

void ScreenshotHistoryPageWidget::rebuildPreview(bool recordsOrModeChanged) {
    const QString resultText = HistoryEntryWidget::tr("Screenshot result");
    const QString displayText = HistoryEntryWidget::tr("Screenshot display");
    const QString coverText = tr("Screenshot preview");
    if (!recordsOrModeChanged && m_previewResultText == resultText &&
        m_previewDisplayText == displayText && m_previewCoverText == coverText)
        return;
    m_previewResultText = resultText;
    m_previewDisplayText = displayText;
    m_previewCoverText = coverText;
    m_previewViewer->close();
    m_recordPositions.clear();
    m_recordPositions.reserve(m_filteredRecords.size());
    if (m_viewMode == HistoryViewMode::Grid) {
        for (int index = 0; index < m_filteredRecords.size(); ++index)
            m_recordPositions.insert(m_filteredRecords.at(index).id, {index, index});
        m_previewModel->reset(static_cast<int>(m_filteredRecords.size()),
                              [records = m_filteredRecords, coverText](int row) {
                                  return historyCoverItem(records[row].id, coverText);
                              });
        return;
    }
    QVector<int> ends;
    ends.reserve(m_filteredRecords.size());
    int count = 0;
    for (int index = 0; index < m_filteredRecords.size(); ++index) {
        const auto& record = m_filteredRecords.at(index);
        m_recordPositions.insert(record.id, {index, count});
        count += static_cast<int>(record.displays.size()) + (record.result ? 1 : 0);
        ends.push_back(count);
    }
    m_previewModel->reset(count, [records = m_filteredRecords, ends = std::move(ends), resultText,
                                  displayText](int row) {
        const auto found = std::upper_bound(ends.cbegin(), ends.cend(), row);
        const auto index = std::distance(ends.cbegin(), found);
        const auto& record = records[index];
        const int relative = row - (index == 0 ? 0 : ends[index - 1]);
        QUrl source;
        source.setScheme(QStringLiteral("history"));
        source.setPath(record.id);
        if (record.result && relative == 0) {
            source.setFragment(QStringLiteral("result"));
            return adqt::widgets::AdImageItem{source, resultText};
        }
        const auto& display = record.displays[relative - (record.result ? 1 : 0)];
        source.setFragment(QStringLiteral("display:") + display.stableId);
        return adqt::widgets::AdImageItem{source,
                                          display.name.isEmpty() ? displayText : display.name};
    });
}

void ScreenshotHistoryPageWidget::rebuildPage() {
    const auto [firstIndex, lastIndex] =
        history_page::pageRange(m_pagination, static_cast<int>(m_filteredRecords.size()));
    m_pageRecordIds.clear();
    for (int index = firstIndex; index < lastIndex; ++index)
        m_pageRecordIds.push_back(m_filteredRecords.at(index).id);
    if (m_viewMode == HistoryViewMode::Grid) {
        m_entryGrid->setPage(m_pageRecordIds, m_assetGeneration, [&](int index) {
            const auto& record = m_filteredRecords.at(firstIndex + index);
            if (auto* menu = m_entryGrid->menu(record.id)) {
                history_page::updateEntryMenu(menu, [&](EntryActionId action) {
                    return HistoryEntryWidget::action(
                        action, record.result.has_value(),
                        !m_pendingResultRecordIds.contains(record.id));
                });
            }
            QSize estimate = record.result ? record.result->imageSize : QSize();
            if (estimate.isEmpty() && !record.displays.isEmpty())
                estimate = record.displays.front().imageSize;
            return HistoryEntryGrid::Cover{
                historyCoverItem(record.id, m_previewCoverText),
                record.createdUtc.toLocalTime().toString(QStringLiteral("yyyy-MM-dd  HH:mm:ss")),
                historyCoverRevision(record), estimate, record.favorite};
        });
    }
    rebuildEntries();
    updateSelectionBar();
}

void ScreenshotHistoryPageWidget::rebuildEntries(bool updateRetained) {
    if (m_pageRecordIds.isEmpty()) {
        m_entryViewport->clear();
        updateEmptyStateText();
        updateEmptyStateMinimumHeight();
        return;
    }

    if (m_viewMode == HistoryViewMode::Grid) {
        m_entriesHost->setMinimumHeight(m_emptyStateMinimumHeight);
        m_entryGrid->updateVisibleEntries(m_selectedRecordIds, updateRetained);
        return;
    }
    const int firstIndex =
        history_page::pageRange(m_pagination, static_cast<int>(m_filteredRecords.size())).first;

    m_entriesHost->setMinimumHeight(
        std::max(m_emptyStateMinimumHeight,
                 HistoryEntryCard::minimumHeightForWidth(m_entriesHost->width())));
    QVector<storage::CaptureHistoryRecord> unresolved;
    m_entryViewport->updateEntries(
        m_pageRecordIds,
        [&](int row, QWidget* retained) -> QWidget* {
            const auto& record = m_filteredRecords.at(firstIndex + row);
            auto assets = m_resolvedAssets.constFind(record.id);
            if (assets == m_resolvedAssets.cend() && m_dataSource) {
                if (!m_dataSource->supportsAsyncDisplayAssets()) {
                    assets =
                        m_resolvedAssets.insert(record.id, m_dataSource->displayAssets(record));
                } else if (!m_pendingAssetIds.contains(record.id)) {
                    unresolved.push_back(record);
                    m_pendingAssetIds.insert(record.id);
                }
            }
            auto* entry = static_cast<HistoryEntryWidget*>(retained);
            const bool selected = m_selectedRecordIds.contains(record.id);
            const bool copyEnabled = !m_pendingResultRecordIds.contains(record.id);
            if (!entry || !entry->matchesRecord(record) ||
                (assets != m_resolvedAssets.cend() && !entry->matchesAssets(*assets))) {
                entry = new HistoryEntryWidget(
                    record, assets != m_resolvedAssets.cend() ? *assets : std::nullopt,
                    m_dataSource, m_previewViewer, selected, copyEnabled,
                    [this, id = record.id](bool checked) {
                        handleEntrySelectionChanged(id, checked);
                    },
                    [this, id = record.id] { toggleFavorite(id); },
                    [this, id = record.id](EntryActionId action) { runEntryAction(action, id); },
                    m_entriesHost);
                connect(
                    entry, &HistoryEntryCard::imageDragRequested, this,
                    [this, id = record.id](QObject* gesture) { requestImageDrag(gesture, id); });
                entry->applyTheme(m_colorScheme);
            } else {
                entry->setSelected(selected);
                entry->setFavorite(record.favorite);
                entry->setCopyEnabled(copyEnabled);
            }
            entry->updatePreviewRows(m_recordPositions.value(record.id).previewRow);
            if (assets != m_resolvedAssets.cend())
                entry->refreshThumbnails(m_assetGeneration);
            return entry;
        },
        updateRetained);
    if (!unresolved.isEmpty())
        m_dataSource->requestDisplayAssets(unresolved, m_assetGeneration);
}

void ScreenshotHistoryPageWidget::handleDisplayAssetsReady(
    quint64 generation, const QVector<ScreenshotHistoryAssetResolution>& resolutions) {
    if (generation != m_assetGeneration) {
        return;
    }
    for (const ScreenshotHistoryAssetResolution& resolution : resolutions) {
        m_pendingAssetIds.remove(resolution.recordId);
        m_resolvedAssets.insert(resolution.recordId, resolution.assets);
    }
    rebuildEntries();
}

void ScreenshotHistoryPageWidget::copyEntry(const storage::CaptureHistoryRecord& record) {
    if (m_dataSource == nullptr || !record.result.has_value() ||
        m_pendingResultRecordIds.contains(record.id)) {
        return;
    }
    m_pendingResultRecordIds.insert(record.id);
    if (auto* entry =
            dynamic_cast<HistoryEntryWidget*>(m_entryViewport->widgets().value(record.id)))
        entry->setCopyEnabled(false);
    const quint64 generation = m_resultGeneration;
    m_dataSource->requestResultImage(record, generation);
}

void ScreenshotHistoryPageWidget::handleResultImageReady(
    quint64 generation, const ScreenshotHistoryResultResolution& resolution) {
    if (generation != m_resultGeneration ||
        !m_pendingResultRecordIds.contains(resolution.recordId)) {
        return;
    }
    const QString recordId = resolution.recordId;
    m_pendingResultRecordIds.remove(recordId);
    auto* entry = dynamic_cast<HistoryEntryWidget*>(m_entryViewport->widgets().value(recordId));
    if (entry != nullptr) {
        entry->setCopyEnabled(true);
    }
    if (auto* menu = m_entryGrid->menu(recordId)) {
        history_page::updateEntryMenu(
            menu, [](EntryActionId id) { return HistoryEntryWidget::action(id, true); });
    }
    if (resolution.payload != nullptr && resolution.payload->isValid()) {
        static_cast<void>(ScreenshotClipboardService::publish(QApplication::clipboard(),
                                                              std::move(*resolution.payload)));
    }
}

void ScreenshotHistoryPageWidget::updateEmptyStateText() {
    if (m_emptyTitle != nullptr) {
        m_emptyTitle->setText(m_records.isEmpty() ? tr("No screenshot history")
                                                  : tr("No matching screenshots"));
    }
    if (m_emptyDescription != nullptr) {
        m_emptyDescription->setText(
            m_records.isEmpty() ? tr("Copied or pinned screenshots will appear here")
            : m_favoriteFilter->currentValue().toBool()
                ? tr("Choose All to see more screenshots and add favorites")
                : tr("Change the source or date range to see more history"));
    }
}

void ScreenshotHistoryPageWidget::updateEmptyStateMinimumHeight() {
    if (m_emptyIcon == nullptr || !m_emptyIcon->isVisible() || m_entriesLayout == nullptr ||
        m_entriesHost == nullptr) {
        return;
    }

    // Keep the empty-state footprint as the baseline so a first record does not
    // synchronously reflow the page and move the controls below it.
    if (m_entriesLayout->count() == 0) {
        return;
    }
    m_entriesLayout->activate();
    const int responsiveEntryMinimumHeight =
        HistoryEntryCard::minimumHeightForWidth(m_entriesHost->width());
    m_emptyStateMinimumHeight =
        std::max({kEmptyStateBaselineHeight, m_entriesLayout->sizeHint().height(),
                  responsiveEntryMinimumHeight});
    m_entriesHost->setMinimumHeight(m_emptyStateMinimumHeight);
}

void ScreenshotHistoryPageWidget::handleEntrySelectionChanged(const QString& entryId,
                                                              bool selected) {
    dismissDeletion();
    if (selected) {
        m_selectedRecordIds.insert(entryId);
    } else {
        m_selectedRecordIds.remove(entryId);
    }
    updateSelectionBar();
}

void ScreenshotHistoryPageWidget::updateEntrySelection() {
    if (m_viewMode == HistoryViewMode::Grid) {
        m_entryGrid->setSelection(m_selectedRecordIds);
        return;
    }
    const auto& widgets = m_entryViewport->widgets();
    for (auto it = widgets.cbegin(); it != widgets.cend(); ++it)
        static_cast<HistoryEntryWidget*>(it.value())
            ->setSelected(m_selectedRecordIds.contains(it.key()));
}

void ScreenshotHistoryPageWidget::clearSelection() {
    dismissDeletion();
    m_selectedRecordIds.clear();
    updateEntrySelection();
    updateSelectionBar();
}

void ScreenshotHistoryPageWidget::selectCurrentPage() {
    dismissDeletion();
    for (const auto& id : std::as_const(m_pageRecordIds))
        m_selectedRecordIds.insert(id);
    updateEntrySelection();
    updateSelectionBar();
}

void ScreenshotHistoryPageWidget::requestImageDrag(QObject* gesture, const QString& recordId) {
    const auto* record = filteredRecord(recordId);
    if (!record)
        return;
    if (m_selectedRecordIds.contains(recordId))
        emit imageDragRequested(gesture, selectedRecords());
    else if (record->result)
        emit imageDragRequested(gesture, QVector<storage::CaptureHistoryRecord>{*record});
}

QVector<storage::CaptureHistoryRecord> ScreenshotHistoryPageWidget::selectedRecords() const {
    if (m_selectedRecordIds.isEmpty())
        return {};
    QVector<storage::CaptureHistoryRecord> selected;
    selected.reserve(m_selectedRecordIds.size());
    for (const auto& record : m_records) {
        if (m_selectedRecordIds.contains(record.id))
            selected.append(record);
    }
    return selected;
}

void ScreenshotHistoryPageWidget::setBatchExportBusy(bool busy) {
    m_batchExportBusy = busy;
    updateBatchActions();
}

void ScreenshotHistoryPageWidget::updateBatchActions() {
    const bool hasSelection = !m_selectedRecordIds.isEmpty();
    m_batchActionsButton->setEnabled(hasSelection);
    history_page::updateBatchExportActions(m_batchCopyFilesAction, m_batchSaveAction,
                                           hasSelection && !m_batchExportBusy);
    if (m_batchStitchAction) {
        m_batchStitchAction->setText(tr("Stitch images"));
        m_batchStitchAction->setToolTip(m_batchStitchAction->text());
        m_batchStitchAction->setEnabled(hasSelection);
    }
    if (m_batchPinAction) {
        m_batchPinAction->setText(tr("Pin to screen"));
        m_batchPinAction->setToolTip(m_batchPinAction->text());
        m_batchPinAction->setEnabled(
            hasSelection &&
            std::any_of(m_records.cbegin(), m_records.cend(), [this](const auto& record) {
                return m_selectedRecordIds.contains(record.id) && record.result.has_value();
            }));
    }
}

void ScreenshotHistoryPageWidget::updateSelectionBar() {
    if (m_selectionBar == nullptr) {
        return;
    }

    const int selectionCount = static_cast<int>(m_selectedRecordIds.size());
    const auto status = storage::ApplicationStorage::instance().status();
    const int availableWidth = m_entriesHost != nullptr ? m_entriesHost->width() : width();
    history_page::updateSelectionBar(
        {m_selectionBar, m_selectionBarLayout, m_selectionSummary, m_selectionActions,
         m_selectAllButton, m_deleteSelectedButton, m_deselectAllButton,
         m_deleteSelectedConfirmation},
        m_selectedRecordIds, m_pageRecordIds, m_dataSource != nullptr && status.writeAvailable,
        availableWidth, tr("Selected %n item(s)", nullptr, selectionCount),
        tr("Delete %n selected item(s)?", nullptr, selectionCount));
    updateBatchActions();
}

void ScreenshotHistoryPageWidget::confirmDeletion(DeleteScope scope, const QString& id) {
    if (!m_active || !m_dataSource || m_deleteModal)
        return;
    dismissDeletion();
    PendingDeletion request{scope, {}};
    if (scope == DeleteScope::Entry) {
        const auto* record = filteredRecord(id);
        if (!record)
            return;
        request.ids.append(id);
        request.includesFavorites = record->favorite;
    } else if (scope == DeleteScope::Selection) {
        request.ids.reserve(m_selectedRecordIds.size());
        for (const auto& record : std::as_const(m_filteredRecords)) {
            if (m_selectedRecordIds.contains(record.id)) {
                request.ids.append(record.id);
                request.includesFavorites |= record.favorite;
            }
        }
        if (request.ids.isEmpty())
            return;
    } else {
        request.includesFavorites = std::any_of(m_records.cbegin(), m_records.cend(),
                                                [](const auto& record) { return record.favorite; });
    }
    m_pendingDeletion = std::move(request);
    if (scope != DeleteScope::Entry && !m_pendingDeletion->includesFavorites) {
        (scope == DeleteScope::All ? m_deleteAllConfirmation : m_deleteSelectedConfirmation)
            ->show();
        return;
    }
    m_deleteModal =
        history_page::createDeleteModal(this, QStringLiteral("screenshotHistoryDeleteModal"));
    updateDeletePrompt();
    connect(m_deleteModal, &adqt::widgets::AdModal::finished, this,
            [this, scope](adqt::widgets::AdModal::DialogCode result) {
                m_deleteModal.clear();
                if (result == adqt::widgets::AdModal::DialogCode::Accepted)
                    acceptDeletion(scope);
                else
                    m_pendingDeletion.reset();
            });
    m_deleteModal->open();
}

void ScreenshotHistoryPageWidget::updateDeletePrompt() {
    if (!m_deleteModal || !m_pendingDeletion)
        return;
    history_page::DeletePrompt prompt;
    prompt.accept = tr("Delete");
    prompt.cancel = tr("Cancel");
    switch (m_pendingDeletion->scope) {
    case DeleteScope::Entry:
        prompt.title = HistoryEntryWidget::tr("Delete this screenshot history entry?");
        prompt.body =
            m_pendingDeletion->includesFavorites
                ? tr("This favorite contains important content. Deleting it cannot be undone.")
                : tr("This action cannot be undone");
        break;
    case DeleteScope::Selection:
        prompt.title = tr("Delete %n selected item(s)?", nullptr,
                          static_cast<int>(m_pendingDeletion->ids.size()));
        prompt.body = tr("This selection includes favorites with important content. Deleting these "
                         "entries cannot be undone.");
        break;
    case DeleteScope::All:
        prompt.title = tr("Delete all screenshot history?");
        prompt.body = tr("This will permanently delete all screenshots, including favorites with "
                         "important content.");
        prompt.accept = tr("Delete all");
        break;
    }
    history_page::setDeletePrompt(nullptr, m_deleteModal, prompt);
}

void ScreenshotHistoryPageWidget::acceptDeletion(DeleteScope scope) {
    if (!m_pendingDeletion || m_pendingDeletion->scope != scope || !m_active || !m_dataSource)
        return;
    const auto request = std::exchange(m_pendingDeletion, std::nullopt);
    // The storage worker checks the revision again after any earlier queued writes.
    if (scope == DeleteScope::All) {
        m_deleteAllButton->setEnabled(false);
        if (!m_dataSource->requestClear(m_revision))
            updateHeader();
    } else if (m_dataSource->requestRemove(request->ids, m_revision) &&
               scope == DeleteScope::Selection) {
        clearSelection();
    }
}

void ScreenshotHistoryPageWidget::dismissDeletion() {
    if (!m_pendingDeletion)
        return;
    m_pendingDeletion.reset();
    if (m_deleteModal)
        m_deleteModal->reject();
    m_deleteSelectedConfirmation->hide();
    m_deleteAllConfirmation->hide();
}

void ScreenshotHistoryPageWidget::updateHeader() {
    if (m_countLabel != nullptr) {
        m_countLabel->setText(tr("%n screenshot(s)", nullptr, static_cast<int>(m_records.size())));
    }
    const auto status = storage::ApplicationStorage::instance().status();
    const bool canClear =
        m_dataSource != nullptr && status.writeAvailable && !status.historyClearing;
    m_deleteAllButton->setEnabled(canClear);
    m_deleteAllConfirmation->setEnabled(canClear);
    updateSelectionBar();
}

void ScreenshotHistoryPageWidget::retranslateUi() {
    updateDeletePrompt();
    {
        const QSignalBlocker blocker(m_favoriteFilter);
        m_favoriteFilter->setAccessibleName(tr("Filter by favorite status"));
        if (m_favoriteFilter->count() == 0) {
            m_favoriteFilter->setOptions(
                {{.value = false, .label = tr("All")}, {.value = true, .label = tr("Favorites")}});
            m_favoriteFilter->setCurrentValue(false);
        } else {
            m_favoriteFilter->setOptionLabel(0, tr("All"));
            m_favoriteFilter->setOptionLabel(1, tr("Favorites"));
        }
    }
    history_page::configureViewSwitch(m_viewSwitch, m_viewMode);
    m_titleLabel->setText(tr("Screenshot history"));
    m_sourceFilter->setPlaceholder(tr("All sources"));
    const QVariantList selectedSources = m_sourceFilter->currentValues();
    {
        const QSignalBlocker blocker(m_sourceFilter);
        m_sourceFilter->setOptions(
            {sourceOption(QStringLiteral("clipboard"), tr("Copy to clipboard")),
             sourceOption(QStringLiteral("file"), tr("Save as file")),
             sourceOption(QStringLiteral("image-editing"), tr("Image editing")),
             sourceOption(QStringLiteral("open-in-another-app"), tr("Open in another app")),
             sourceOption(QStringLiteral("pinned"), tr("Pin to screen")),
             sourceOption(QStringLiteral("current-monitor"), tr("Current monitor")),
             sourceOption(QStringLiteral("focused-window"), tr("Focused window")),
             sourceOption(QStringLiteral("repeat-last-capture"), tr("Last screenshot selection"))});
        m_sourceFilter->setCurrentValues(selectedSources);
    }
    m_dateRangeFilter->setRangePlaceholders(tr("Start date"), tr("End date"));
    m_selectionBar->setAccessibleDescription(
        tr("Bulk actions for selected screenshot history entries"));
    m_deleteSelectedButton->setText(tr("Delete"));
    m_deleteSelectedButton->setToolTip(tr("Delete selected history entries"));
    m_deleteSelectedButton->setAccessibleName(tr("Delete selected history entries"));
    m_selectAllButton->setText(tr("Select all"));
    m_batchActionsButton->setText(tr("Batch actions"));
    m_batchActionsButton->setToolTip(tr("Batch actions"));
    m_batchActionsButton->setAccessibleName(tr("Batch actions"));
    updateBatchActions();
    m_selectAllButton->setToolTip(tr("Select all entries on this page"));
    m_selectAllButton->setAccessibleName(tr("Select all entries on this page"));
    m_deselectAllButton->setText(tr("Deselect all"));
    m_deselectAllButton->setToolTip(tr("Deselect all history entries"));
    m_deselectAllButton->setAccessibleName(tr("Deselect all history entries"));
    m_deleteSelectedConfirmation->setInformativeText(tr("This action cannot be undone"));
    m_deleteSelectedConfirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Ok,
                                                tr("Delete"));
    m_deleteSelectedConfirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Cancel,
                                                tr("Cancel"));
    m_deleteAllButton->setToolTip(tr("Delete all history"));
    m_deleteAllButton->setAccessibleName(tr("Delete all history"));
    m_refreshButton->setToolTip(tr("Refresh history"));
    m_refreshButton->setAccessibleName(tr("Refresh history"));
    m_deleteAllConfirmation->setText(tr("Delete all screenshot history?"));
    m_deleteAllConfirmation->setInformativeText(
        tr("This permanently removes every saved screenshot history entry"));
    m_deleteAllConfirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Ok,
                                           tr("Delete all"));
    m_deleteAllConfirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Cancel,
                                           tr("Cancel"));
    updateEmptyStateText();
    updateEmptyStateMinimumHeight();
    updateHeader();
}

void ScreenshotHistoryPageWidget::applyTheme(const styles::ThemeColorScheme& scheme) {
    m_colorScheme = scheme;
    m_entryGrid->applyTheme(scheme);
    m_backgroundOpacity = styles::mainWindowBackgroundOpacity(this);
    QPalette pagePalette = palette();
    pagePalette.setColor(QPalette::Window, Qt::transparent);
    setPalette(pagePalette);
    setAutoFillBackground(false);

    history_page::applyTextTheme(
        {m_titleLabel, m_countLabel, m_selectionSummary, m_emptyTitle, m_emptyDescription}, scheme);
    if (auto* selectionPanel = dynamic_cast<HistorySelectionBar*>(m_selectionPanel);
        selectionPanel != nullptr) {
        selectionPanel->applyTheme(scheme);
    }
    if (m_emptyIcon != nullptr) {
        m_emptyIcon->setPixmap(snow_shot::presentation::components::renderEmptyStateIcon(
            scheme, m_emptyIcon->size(), m_emptyIcon->devicePixelRatioF()));
    }
    for (auto* child : m_entryViewport->widgets()) {
        if (auto* entry = dynamic_cast<HistoryEntryWidget*>(child); entry != nullptr) {
            entry->applyTheme(scheme);
        }
    }
    updateEmptyStateMinimumHeight();
    updateSelectionBar();
    update();
}

void ScreenshotHistoryPageWidget::updateSkinBackgrounds() {
    const qreal opacity = styles::mainWindowBackgroundOpacity(this);
    if (m_backgroundOpacity == opacity) {
        return;
    }
    m_backgroundOpacity = opacity;
    m_entryGrid->applyTheme(m_colorScheme);
    for (auto* child : m_entryViewport->widgets()) {
        if (auto* entry = dynamic_cast<HistoryEntryWidget*>(child); entry != nullptr) {
            entry->updateBackgroundStyle();
        }
    }
    m_selectionPanel->update();
}

void ScreenshotHistoryPageWidget::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        retranslateUi();
        rebuildPreview();
        rebuildPage();
    }
}

void ScreenshotHistoryPageWidget::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    updateEmptyStateMinimumHeight();
    updateSelectionBar();
}

void ScreenshotHistoryPageWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    setActive(true);
}

void ScreenshotHistoryPageWidget::hideEvent(QHideEvent* event) {
    setActive(false);
    QWidget::hideEvent(event);
}
