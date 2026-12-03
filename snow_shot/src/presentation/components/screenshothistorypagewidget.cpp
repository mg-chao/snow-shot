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
#include "widgets/image.h"
#include "widgets/pagination.h"
#include "widgets/context_menu.h"
#include "widgets/popconfirm.h"
#include "widgets/select.h"
#include "widgets/scroll_area.h"

#include <QAction>
#include <QBoxLayout>
#include <QPointer>
#include <QApplication>
#include <QScopeGuard>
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
using snow_shot::presentation::components::HistoryEntryCard;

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
    case storage::CaptureHistorySource::OpenedInImageEditing:
        return QStringLiteral("image-editing");
    }
    return QStringLiteral("clipboard");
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

void clearLayoutItems(QLayout* layout) {
    if (layout == nullptr) {
        return;
    }
    while (QLayoutItem* item = layout->takeAt(0)) {
        delete item;
    }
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

    QVector<storage::CaptureHistoryRecord> records() const override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        return applicationStorage.isInitialized() ? applicationStorage.captureHistory().records()
                                                  : QVector<storage::CaptureHistoryRecord>{};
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

    void remove(const QString& id) override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        if (applicationStorage.isInitialized()) {
            static_cast<void>(applicationStorage.captureHistory().remove(id));
        }
    }

    bool requestRemoveMany(const QVector<QString>& ids) override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        if (ids.isEmpty()) {
            return true;
        }
        if (!applicationStorage.isInitialized() || !applicationStorage.status().writeAvailable) {
            return false;
        }
        const auto result = applicationStorage.captureHistory().removeMany(ids);
        return result.valid() &&
               (result.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready ||
                result.get().success);
    }

    bool requestClear() override {
        return storage::ApplicationStorage::instance().requestCaptureHistoryClear();
    }

  private:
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

// Resolve only the image being viewed, including records outside the rendered page.
class HistoryPreviewLoader final : public adqt::widgets::AdImageLoader {
  public:
    HistoryPreviewLoader(ScreenshotHistoryPageDataSource* source, QObject* parent)
        : AdImageLoader(parent), m_source(source) {}

    QVector<storage::CaptureHistoryRecord> records;

    adqt::widgets::AdImageReply* load(const QUrl& source,
                                      const adqt::widgets::AdImageLoadOptions& options,
                                      QObject* parent) override {
        auto* reply = new HistoryThumbnailReply(parent);
        const auto found = std::find_if(records.cbegin(), records.cend(), [&](const auto& record) {
            return record.id == source.path();
        });
        const auto record = found == records.cend() ? storage::CaptureHistoryRecord{} : *found;
        const QPointer<ScreenshotHistoryPageDataSource> dataSource = m_source;
        const auto resolve = [reply, record, dataSource, source, options](
                                 const std::optional<storage::CaptureHistoryAssetSet>& assets) {
            if (reply->isFinished())
                return;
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
                if (!dataSource) {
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

class HistoryEntryWidget final : public HistoryEntryCard {
    Q_DECLARE_TR_FUNCTIONS(HistoryEntryWidget)

  public:
    HistoryEntryWidget(const storage::CaptureHistoryRecord& record,
                       const std::optional<storage::CaptureHistoryAssetSet>& assets,
                       ScreenshotHistoryPageDataSource* dataSource,
                       adqt::widgets::AdImageViewer* viewer, bool selected,
                       std::function<void(bool)> selectionChanged,
                       std::function<void()> editRequested, std::function<void()> copyRequested,
                       std::function<void()> pinRequested, std::function<void()> stitchRequested,
                       std::function<void()> splitRequested,
                       std::function<void()> imageEditingRequested,
                       std::function<void()> imageCompressionRequested,
                       std::function<void()> copyImagePathRequested,
                       std::function<void()> revealRequested,
                       std::function<void(QWidget*)> deleteRequested, QWidget* parent = nullptr)
        : HistoryEntryCard(parent), m_record(record), m_assets(assets),
          m_selectionChanged(std::move(selectionChanged)),
          m_editRequested(std::move(editRequested)), m_copyRequested(std::move(copyRequested)),
          m_pinRequested(std::move(pinRequested)), m_stitchRequested(std::move(stitchRequested)),
          m_splitRequested(std::move(splitRequested)),
          m_imageEditingRequested(std::move(imageEditingRequested)),
          m_imageCompressionRequested(std::move(imageCompressionRequested)),
          m_copyImagePathRequested(std::move(copyImagePathRequested)),
          m_revealRequested(std::move(revealRequested)),
          m_deleteRequested(std::move(deleteRequested)) {
        setObjectName(QStringLiteral("screenshotHistoryEntry-%1").arg(record.id));
        auto* details = detailsWidget();
        m_selectionCheckbox = selectionCheckbox();
        m_selectionCheckbox->setText(
            record.createdUtc.toLocalTime().toString(QStringLiteral("yyyy-MM-dd  HH:mm:ss")));
        m_selectionCheckbox->setObjectName(QStringLiteral("screenshotHistoryEntrySelection"));
        m_selectionCheckbox->setChecked(selected);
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
        m_copyButton->setVisible(record.result.has_value());
        addAction(m_copyButton);
        m_moreButton = new adqt::widgets::AdButton(details);
        m_moreButton->setObjectName(QStringLiteral("screenshotHistoryEntryMore"));
        m_moreButton->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
        m_moreButton->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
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
        if (record.result && assets && assets->result)
            setDragImage(imageLoader, assets->result->localFileUrl);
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

        connect(m_editButton, &QAbstractButton::clicked, this, [this]() {
            if (m_editRequested) {
                m_editRequested();
            }
        });
        connect(m_selectionCheckbox, &QAbstractButton::toggled, this, [this](bool checked) {
            if (m_selectionChanged) {
                m_selectionChanged(checked);
            }
        });
        connect(m_copyButton, &QAbstractButton::clicked, this, [this]() {
            if (m_copyRequested) {
                m_copyButton->setEnabled(false);
                m_copyRequested();
            }
        });

        retranslateUi();
    }

    bool matchesRecord(const storage::CaptureHistoryRecord& record) const {
        return m_record == record;
    }

    bool matchesAssets(const std::optional<storage::CaptureHistoryAssetSet>& assets) const {
        return m_assets == assets;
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
        case storage::CaptureHistorySource::OpenedInImageEditing:
            m_sourceLabel->setText(HistoryEntryWidget::tr("Image editing"));
            break;
        }
        m_editButton->setText(HistoryEntryWidget::tr("Edit"));
        m_editButton->setToolTip(HistoryEntryWidget::tr("Edit screenshot history entry"));
        m_editButton->setAccessibleName(HistoryEntryWidget::tr("Edit screenshot history entry"));
        m_copyButton->setText(HistoryEntryWidget::tr("Copy"));
        m_copyButton->setToolTip(HistoryEntryWidget::tr("Copy screenshot result"));
        m_copyButton->setAccessibleName(HistoryEntryWidget::tr("Copy screenshot result"));
        m_moreButton->setText(HistoryEntryWidget::tr("More"));
        m_moreButton->setToolTip(HistoryEntryWidget::tr("More actions"));
        m_moreButton->setAccessibleName(HistoryEntryWidget::tr("More actions"));
        retranslateMoreActions();
        if (m_previewPlaceholder != nullptr) {
            m_previewPlaceholder->setText(m_assets.has_value()
                                              ? HistoryEntryWidget::tr("Preview unavailable")
                                              : HistoryEntryWidget::tr("Loading preview…"));
        }
    }

  protected:
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event != nullptr && event->button() == Qt::LeftButton) {
            if (m_editRequested) {
                m_editRequested();
            }
            event->accept();
            return;
        }
        QFrame::mouseDoubleClickEvent(event);
    }

    void mousePressEvent(QMouseEvent* event) override {
        if (event != nullptr && event->button() == Qt::MiddleButton) {
            if (m_copyRequested && m_copyButton != nullptr && m_copyButton->isEnabled() &&
                m_copyButton->isVisible()) {
                m_copyButton->setEnabled(false);
                m_copyRequested();
            }
            event->accept();
            return;
        }
        HistoryEntryCard::mousePressEvent(event);
    }

    void changeEvent(QEvent* event) override {
        QFrame::changeEvent(event);
        if (event != nullptr && event->type() == QEvent::LanguageChange) {
            retranslateUi();
        }
    }

  private:
    void retranslateMoreActions() {
        if (m_copyImagePathAction != nullptr) {
            m_copyImagePathAction->setText(history_page::copyImagePathActionText());
            m_copyImagePathAction->setToolTip(m_copyImagePathAction->text());
        }
        if (m_revealAction != nullptr) {
            m_revealAction->setText(history_page::revealActionText());
            m_revealAction->setToolTip(m_revealAction->text());
        }
        if (m_pinAction != nullptr) {
            m_pinAction->setText(HistoryEntryWidget::tr("Pin to screen"));
            m_pinAction->setToolTip(
                m_pinAction->isEnabled()
                    ? HistoryEntryWidget::tr("Pin this screenshot to the screen")
                    : HistoryEntryWidget::tr("This screenshot cannot be pinned"));
        }
        if (m_stitchAction != nullptr) {
            m_stitchAction->setText(HistoryEntryWidget::tr("Stitch images"));
            m_stitchAction->setToolTip(HistoryEntryWidget::tr("Stitch images"));
        }
        if (m_imageEditingAction != nullptr) {
            m_imageEditingAction->setText(HistoryEntryWidget::tr("Image editing"));
            m_imageEditingAction->setToolTip(m_imageEditingAction->text());
        }
        if (m_imageCompressionAction != nullptr) {
            m_imageCompressionAction->setText(HistoryEntryWidget::tr("Image compression"));
            m_imageCompressionAction->setToolTip(m_imageCompressionAction->text());
        }
        if (m_splitAction != nullptr) {
            const QString label = QCoreApplication::translate(
                "ImageSplitWindow", QT_TRANSLATE_NOOP("ImageSplitWindow", "Image splitting"));
            m_splitAction->setText(label);
            m_splitAction->setToolTip(label);
        }
        if (m_deleteAction != nullptr) {
            m_deleteAction->setText(HistoryEntryWidget::tr("Delete"));
            m_deleteAction->setToolTip(HistoryEntryWidget::tr("Delete history entry"));
        }
    }

    adqt::widgets::AdContextMenu* createMoreMenu() {
        auto* menu = new adqt::widgets::AdContextMenu(this);
        m_moreMenu = menu;
        menu->setObjectName(QStringLiteral("screenshotHistoryEntryMoreMenu"));
        auto* pin = menu->addItem(QString(), custom_outlined_icons::PinToScreen());
        pin->setObjectName(QStringLiteral("screenshotHistoryEntryPin"));
        pin->setEnabled(m_record.result.has_value());
        m_pinAction = pin;
        auto* stitch = menu->addItem(QString(), custom_outlined_icons::ImageStitching());
        stitch->setObjectName(QStringLiteral("screenshotHistoryEntryStitch"));
        stitch->setEnabled(m_record.result.has_value());
        m_stitchAction = stitch;
        auto* split = menu->addItem(QString(), custom_outlined_icons::ImageSplitting());
        split->setObjectName(QStringLiteral("screenshotHistoryEntrySplit"));
        split->setEnabled(m_record.result.has_value());
        m_splitAction = split;
        m_imageEditingAction = menu->addItem(HistoryEntryWidget::tr("Image editing"),
                                             custom_outlined_icons::ImageEditing());
        m_imageEditingAction->setObjectName(QStringLiteral("screenshotHistoryEntryImageEditing"));
        connect(m_imageEditingAction, &QAction::triggered, this, [this] {
            if (m_imageEditingRequested)
                m_imageEditingRequested();
        });
        m_imageCompressionAction = menu->addItem(HistoryEntryWidget::tr("Image compression"),
                                                 custom_outlined_icons::ImageCompression());
        m_imageCompressionAction->setObjectName(
            QStringLiteral("screenshotHistoryEntryImageCompression"));
        m_imageCompressionAction->setEnabled(m_record.result.has_value());
        connect(m_imageCompressionAction, &QAction::triggered, this, [this] {
            if (m_imageCompressionRequested)
                m_imageCompressionRequested();
        });
        m_copyImagePathAction = menu->addItem(QString(), outlined_icons::Copy());
        m_copyImagePathAction->setObjectName(QStringLiteral("screenshotHistoryEntryCopyImagePath"));
        m_copyImagePathAction->setEnabled(m_record.result.has_value());
        connect(m_copyImagePathAction, &QAction::triggered, this, [this] {
            if (m_copyImagePathRequested)
                m_copyImagePathRequested();
        });
        auto* reveal = menu->addItem(QString(), custom_outlined_icons::RevealInFolder());
        reveal->setObjectName(QStringLiteral("screenshotHistoryEntryReveal"));
        m_revealAction = reveal;
        auto* remove = menu->addItem(QString(), outlined_icons::IconDelete());
        remove->setObjectName(QStringLiteral("screenshotHistoryEntryDelete"));
        m_deleteAction = remove;
        menu->setActionDanger(remove);
        retranslateMoreActions();
        connect(pin, &QAction::triggered, this, [this]() {
            if (m_pinRequested) {
                m_pinRequested();
            }
        });
        connect(stitch, &QAction::triggered, this, [this]() {
            if (m_stitchRequested) {
                m_stitchRequested();
            }
        });
        connect(split, &QAction::triggered, this, [this]() {
            if (m_splitRequested) {
                m_splitRequested();
            }
        });
        connect(remove, &QAction::triggered, this, [this]() {
            QTimer::singleShot(0, this, [this]() {
                if (m_deleteRequested)
                    m_deleteRequested(m_moreButton);
            });
        });
        connect(reveal, &QAction::triggered, this, [this]() {
            if (m_revealRequested)
                m_revealRequested();
        });
        return menu;
    }

    storage::CaptureHistoryRecord m_record;
    std::optional<storage::CaptureHistoryAssetSet> m_assets;
    std::function<void(bool)> m_selectionChanged;
    std::function<void()> m_editRequested;
    std::function<void()> m_copyRequested;
    std::function<void()> m_pinRequested;
    std::function<void()> m_stitchRequested;
    std::function<void()> m_splitRequested;
    std::function<void()> m_imageEditingRequested;
    std::function<void()> m_imageCompressionRequested;
    QPointer<QAction> m_imageEditingAction;
    QPointer<QAction> m_imageCompressionAction;
    std::function<void()> m_copyImagePathRequested;
    QPointer<QAction> m_copyImagePathAction;
    std::function<void()> m_revealRequested;
    std::function<void(QWidget*)> m_deleteRequested;
    adqt::widgets::AdCheckbox* m_selectionCheckbox = nullptr;
    QLabel* m_sourceLabel = nullptr;
    adqt::widgets::AdButton* m_editButton = nullptr;
    adqt::widgets::AdButton* m_copyButton = nullptr;
    adqt::widgets::AdButton* m_moreButton = nullptr;
    QPointer<adqt::widgets::AdContextMenu> m_moreMenu;
    QPointer<QAction> m_revealAction;
    QPointer<QAction> m_pinAction;
    QPointer<QAction> m_stitchAction;
    QPointer<QAction> m_splitAction;
    QPointer<QAction> m_deleteAction;
    adqt::widgets::AdCarousel* m_carousel = nullptr;
    QVector<adqt::widgets::AdImage*> m_images;
    QLabel* m_previewPlaceholder = nullptr;
};
} // namespace

ScreenshotHistoryPageWidget::ScreenshotHistoryPageWidget(QWidget* parent)
    : ScreenshotHistoryPageWidget(nullptr, parent) {}

ScreenshotHistoryPageWidget::ScreenshotHistoryPageWidget(
    ScreenshotHistoryPageDataSource* dataSource, QWidget* parent)
    : QWidget(parent),
      m_dataSource(dataSource != nullptr ? dataSource
                                         : new ApplicationStorageHistoryDataSource(this)),
      m_colorScheme(styles::ThemeManager::instance().themeColorScheme()) {
    m_previewViewer = new adqt::widgets::AdImageViewer(this);
    m_previewViewer->setOwnerWindow(this);
    m_previewViewer->setImageLoader(new HistoryPreviewLoader(m_dataSource, m_previewViewer));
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
    m_countLabel = new QLabel(titleGroup);
    m_countLabel->setObjectName(QStringLiteral("screenshotHistoryCountLabel"));
    titleLayout->addWidget(m_titleLabel);
    titleLayout->addWidget(m_countLabel);

    auto* actions = new QWidget(content);
    actions->setObjectName(QStringLiteral("screenshotHistoryActions"));
    auto* actionsLayout = new QHBoxLayout(actions);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->setSpacing(metric.marginXS);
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
    auto* filtersLayout = new QHBoxLayout(filtersHost);
    filtersLayout->setContentsMargins(0, 0, 0, 0);
    filtersLayout->setSpacing(8);
    m_sourceFilter = new adqt::widgets::AdSelect(filtersHost);
    m_sourceFilter->setObjectName(QStringLiteral("screenshotHistorySourceFilter"));
    history_page::configureSourceFilter(m_sourceFilter);
    filtersLayout->addWidget(m_sourceFilter, 0);

    m_dateRangeFilter = new adqt::widgets::AdDateRangePicker(filtersHost);
    m_dateRangeFilter->setObjectName(QStringLiteral("screenshotHistoryDateRangeFilter"));
    history_page::configureDateFilter(m_dateRangeFilter);
    filtersLayout->addWidget(m_dateRangeFilter, 0);
    filtersLayout->addStretch(1);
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
    m_entryDeleteConfirmation = new adqt::widgets::AdPopconfirm(content);
    m_entryDeleteConfirmation->setObjectName(QStringLiteral("screenshotHistoryEntryDeleteConfirm"));
    // More anchors the shared confirmation; only a Delete action may open it.
    m_entryDeleteConfirmation->setTriggers({});
    m_entryDeleteConfirmation->setPlacement(adqt::widgets::AdPopconfirm::Placement::Top);
    m_entryDeleteConfirmation->setPopupLayerMode(
        adqt::widgets::AdPopconfirm::PopupLayerMode::QtTool);
    history_page::configureDeleteConfirmation(m_entryDeleteConfirmation);
    connect(m_entryDeleteConfirmation, &adqt::widgets::AdPopconfirm::accepted, this, [this] {
        const QString id = std::exchange(m_pendingEntryDeleteId, {});
        m_entryDeleteConfirmation->setSourceWidget(nullptr);
        if (!id.isEmpty() && m_entryWidgetsById.contains(id))
            removeEntry(id);
    });
    connect(m_entryDeleteConfirmation, &adqt::widgets::AdPopconfirm::rejected, this, [this] {
        m_pendingEntryDeleteId.clear();
        m_entryDeleteConfirmation->setSourceWidget(nullptr);
    });

    m_entriesHost = new QWidget(content);
    m_entriesHost->setObjectName(QStringLiteral("screenshotHistoryEntries"));
    m_entriesHost->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_emptyStateMinimumHeight = kEmptyStateBaselineHeight;
    m_entriesLayout = new QVBoxLayout(m_entriesHost);
    m_entriesLayout->setContentsMargins(0, 0, 0, 0);
    m_entriesLayout->setSpacing(metric.marginSM);
    m_entryViewport = new snow_shot::presentation::components::HistoryEntryViewport(
        m_scrollArea, m_entriesHost, m_entriesLayout, [this] { rebuildEntries(); }, this);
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

    connect(m_sourceFilter, &adqt::widgets::AdSelect::currentValuesChanged, this,
            [this](const QVariantList&) {
                clearSelection();
                rebuildFilteredRecords(true);
            });
    connect(m_dateRangeFilter, &adqt::widgets::AdDateRangePicker::rangeChanged, this,
            [this](const QDate&, const QDate&) {
                clearSelection();
                rebuildFilteredRecords(true);
            });
    connect(m_refreshButton, &QAbstractButton::clicked, this,
            &ScreenshotHistoryPageWidget::refresh);
    connect(m_deleteAllConfirmation, &adqt::widgets::AdPopconfirm::accepted, this,
            &ScreenshotHistoryPageWidget::requestDeleteAll);
    connect(m_deleteSelectedConfirmation, &adqt::widgets::AdPopconfirm::accepted, this,
            &ScreenshotHistoryPageWidget::requestDeleteSelected);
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
            rebuildEntries();
        }
    });
    connect(m_pagination, &adqt::widgets::AdPagination::pageSizeChanged, this,
            [this](int pageSize) {
                storage::InterfaceSettings().setScreenshotHistoryPageSize(pageSize);
                if (!m_updatingPagination) {
                    m_entryViewport->resetScroll();
                    rebuildEntries();
                }
            });

    connect(m_dataSource, &ScreenshotHistoryPageDataSource::historyChanged, this,
            &ScreenshotHistoryPageWidget::handleHistoryChanged);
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
    if (m_dataSource != nullptr) {
        m_dataSource->cancelPending();
    }
    m_refreshQueued = false;
    m_dirty = false;
    ++m_assetGeneration;
    ++m_resultGeneration;
    m_pendingResultRecordIds.clear();
    m_resolvedAssets.clear();
    m_records = m_dataSource != nullptr ? m_dataSource->records()
                                        : QVector<storage::CaptureHistoryRecord>{};
    if (!m_selectedRecordIds.isEmpty()) {
        QSet<QString> existingIds;
        existingIds.reserve(m_records.size());
        for (const storage::CaptureHistoryRecord& record : std::as_const(m_records)) {
            existingIds.insert(record.id);
        }
        m_selectedRecordIds.intersect(existingIds);
    }
    rebuildFilteredRecords(false);
}

void ScreenshotHistoryPageWidget::setActive(bool active) {
    if (!active) {
        m_entryDeleteConfirmation->hide();
        m_entryDeleteConfirmation->setSourceWidget(nullptr);
        m_pendingEntryDeleteId.clear();
        m_previewViewer->close();
        if (m_dataSource != nullptr) {
            m_dataSource->cancelPending();
        }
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
    m_filteredRecords.clear();
    const auto filter = history_page::currentFilter(m_sourceFilter, m_dateRangeFilter);
    for (const storage::CaptureHistoryRecord& record : m_records) {
        if (filter.matches(sourceKey(record.source), record.createdUtc)) {
            m_filteredRecords.push_back(record);
        }
    }
    history_page::updatePagination(m_pagination, static_cast<int>(m_filteredRecords.size()),
                                   resetPage, m_updatingPagination);
    updateHeader();
    rebuildPreview();
    rebuildEntries();
}

void ScreenshotHistoryPageWidget::rebuildPreview() {
    auto* loader = static_cast<HistoryPreviewLoader*>(m_previewViewer->imageLoader());
    const QString resultText = HistoryEntryWidget::tr("Screenshot result");
    const QString displayText = HistoryEntryWidget::tr("Screenshot display");
    if (loader->records == m_filteredRecords && m_previewResultText == resultText &&
        m_previewDisplayText == displayText)
        return;
    m_previewResultText = resultText;
    m_previewDisplayText = displayText;
    m_previewViewer->close();
    m_previewRows.clear();
    loader->records = m_filteredRecords;
    QVector<int> ends;
    ends.reserve(m_filteredRecords.size());
    int count = 0;
    for (const auto& record : std::as_const(m_filteredRecords)) {
        m_previewRows.insert(record.id, count);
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

void ScreenshotHistoryPageWidget::rebuildEntries() {
    const auto updatePreviewRows = qScopeGuard([this]() {
        for (auto it = m_entryWidgetsById.cbegin(); it != m_entryWidgetsById.cend(); ++it)
            static_cast<HistoryEntryWidget*>(it.value())
                ->updatePreviewRows(m_previewRows.value(it.key(), -1));
    });
    const auto [firstIndex, lastIndex] =
        history_page::pageRange(m_pagination, static_cast<int>(m_filteredRecords.size()));
    m_pageRecordIds.clear();
    for (int index = firstIndex; index < lastIndex; ++index)
        m_pageRecordIds.push_back(m_filteredRecords[index].id);
    int focusedRow = -1;
    for (auto it = m_entryWidgetsById.cbegin(); it != m_entryWidgetsById.cend(); ++it)
        if (it.value()->isAncestorOf(QApplication::focusWidget()))
            focusedRow = static_cast<int>(m_pageRecordIds.indexOf(it.key()));
    const auto wantedRows = m_entryViewport->wantedRows(lastIndex - firstIndex, focusedRow);

    auto requestUnresolvedAssets = [this, firstIndex, lastIndex, &wantedRows]() {
        if (m_dataSource == nullptr || !m_dataSource->supportsAsyncDisplayAssets() ||
            firstIndex >= lastIndex) {
            return;
        }
        QVector<storage::CaptureHistoryRecord> unresolved;
        for (int row : wantedRows) {
            const int index = firstIndex + row;
            const storage::CaptureHistoryRecord& record = m_filteredRecords[index];
            if (!m_resolvedAssets.contains(record.id)) {
                unresolved.push_back(record);
            }
        }
        if (!unresolved.isEmpty()) {
            m_dataSource->requestDisplayAssets(unresolved, m_assetGeneration);
        }
    };

    QVector<QString> desiredIds;
    desiredIds.reserve(wantedRows.size());
    for (int row : wantedRows) {
        desiredIds.push_back(m_filteredRecords[firstIndex + row].id);
    }
    const QSet<QString> desiredIdSet(desiredIds.cbegin(), desiredIds.cend());

    bool layoutNeedsRebuild = desiredIds != m_entryLayoutIds;
    for (int row : wantedRows) {
        const int index = firstIndex + row;
        const storage::CaptureHistoryRecord& record = m_filteredRecords[index];
        auto* entry =
            dynamic_cast<HistoryEntryWidget*>(m_entryWidgetsById.value(record.id, nullptr));
        if (entry == nullptr || !entry->matchesRecord(record)) {
            layoutNeedsRebuild = true;
        } else if (m_resolvedAssets.contains(record.id) &&
                   !entry->matchesAssets(m_resolvedAssets.value(record.id))) {
            layoutNeedsRebuild = true;
        }
    }

    for (auto iterator = m_entryWidgetsById.begin(); iterator != m_entryWidgetsById.end();) {
        if (desiredIdSet.contains(iterator.key())) {
            ++iterator;
            continue;
        }
        if (m_pendingEntryDeleteId == iterator.key()) {
            m_entryDeleteConfirmation->hide();
            m_entryDeleteConfirmation->setSourceWidget(nullptr);
            m_pendingEntryDeleteId.clear();
        }
        delete iterator.value();
        iterator = m_entryWidgetsById.erase(iterator);
    }

    if (firstIndex >= lastIndex) {
        m_entryViewport->clear();
        m_emptyIcon->show();
        m_emptyTitle->show();
        m_emptyDescription->show();
        updateEmptyStateText();
        if (!layoutNeedsRebuild && m_entriesLayout->count() > 0) {
            updateSelectionBar();
            requestUnresolvedAssets();
            return;
        }
        clearLayoutItems(m_entriesLayout);
        m_entryLayoutIds.clear();
        m_entriesLayout->addSpacing(48);
        m_entriesLayout->addStretch(1);
        m_entriesLayout->addWidget(m_emptyIcon, 0, Qt::AlignHCenter);
        m_entriesLayout->addSpacing(18);
        m_entriesLayout->addWidget(m_emptyTitle);
        m_entriesLayout->addSpacing(8);
        m_entriesLayout->addWidget(m_emptyDescription);
        m_entriesLayout->addStretch(1);
        m_entriesLayout->addSpacing(48);
        retranslateUi();
        applyTheme(m_colorScheme);
        updateSelectionBar();
        return;
    }

    m_emptyIcon->hide();
    m_emptyTitle->hide();
    m_emptyDescription->hide();

    if (!layoutNeedsRebuild) {
        QMap<int, QWidget*> rows;
        for (int row : wantedRows)
            rows.insert(row, m_entryWidgetsById.value(m_filteredRecords[firstIndex + row].id));
        m_entryViewport->setRows(lastIndex - firstIndex, rows);
        for (const QString& id : std::as_const(desiredIds)) {
            if (auto* entry =
                    dynamic_cast<HistoryEntryWidget*>(m_entryWidgetsById.value(id, nullptr));
                entry != nullptr) {
                entry->setSelected(m_selectedRecordIds.contains(id));
            }
        }
        const int responsiveEntryMinimumHeight =
            HistoryEntryCard::minimumHeightForWidth(m_entriesHost->width());
        m_entriesHost->setMinimumHeight(
            std::max(m_emptyStateMinimumHeight, responsiveEntryMinimumHeight));
        updateSelectionBar();
        requestUnresolvedAssets();
        return;
    }

    clearLayoutItems(m_entriesLayout);
    const int responsiveEntryMinimumHeight =
        HistoryEntryCard::minimumHeightForWidth(m_entriesHost->width());
    m_entriesHost->setMinimumHeight(
        std::max(m_emptyStateMinimumHeight, responsiveEntryMinimumHeight));
    QMap<int, QWidget*> rows;
    for (int row : wantedRows) {
        const int index = firstIndex + row;
        const storage::CaptureHistoryRecord& record = m_filteredRecords[index];
        auto* entry =
            dynamic_cast<HistoryEntryWidget*>(m_entryWidgetsById.value(record.id, nullptr));
        std::optional<storage::CaptureHistoryAssetSet> assets;
        bool assetsResolved = false;
        if (m_dataSource != nullptr && m_dataSource->supportsAsyncDisplayAssets()) {
            assetsResolved = m_resolvedAssets.contains(record.id);
            if (assetsResolved) {
                assets = m_resolvedAssets.value(record.id);
            }
        } else if (m_dataSource != nullptr) {
            assets = m_resolvedAssets.contains(record.id) ? m_resolvedAssets.value(record.id)
                                                          : m_dataSource->displayAssets(record);
            assetsResolved = true;
            m_resolvedAssets.insert(record.id, assets);
        }
        if (entry == nullptr || !entry->matchesRecord(record) ||
            (assetsResolved && !entry->matchesAssets(assets))) {
            if (m_pendingEntryDeleteId == record.id) {
                m_entryDeleteConfirmation->hide();
                m_entryDeleteConfirmation->setSourceWidget(nullptr);
                m_pendingEntryDeleteId.clear();
            }
            delete entry;
            entry = new HistoryEntryWidget(
                record, assets, m_dataSource, m_previewViewer,
                m_selectedRecordIds.contains(record.id),
                [this, id = record.id](bool selected) {
                    handleEntrySelectionChanged(id, selected);
                },
                [this, id = record.id]() { emit editRequested(id); },
                [this, record]() { copyEntry(record); },
                [this, id = record.id]() { emit pinRequested(id); },
                [this, record]() { emit stitchImagesRequested({record}); },
                [this, record]() { emit splitRequested(record); },
                [this, record]() { emit imageEditingRequested(record); },
                [this, record]() { emit imageCompressionRequested(record); },
                [this, record]() {
                    const auto resolvedAssets =
                        m_dataSource ? m_dataSource->displayAssets(record) : std::nullopt;
                    history_page::copyImagePath(
                        resolvedAssets && resolvedAssets->result
                            ? resolvedAssets->result->localFileUrl.toLocalFile()
                            : QString(),
                        this);
                },
                [this, id = record.id]() {
                    if (!m_dataSource || !m_dataSource->revealRecord(id))
                        history_page::showRevealFailure(this);
                },
                [this, id = record.id](QWidget* anchor) { requestEntryDeletion(id, anchor); },
                m_entriesHost);
            connect(entry, &HistoryEntryCard::imageDragRequested, this,
                    &ScreenshotHistoryPageWidget::imageDragRequested);
            entry->applyTheme(m_colorScheme);
            m_entryWidgetsById.insert(record.id, entry);
        }
        rows.insert(row, entry);
    }
    m_entryViewport->setRows(lastIndex - firstIndex, rows);
    m_entryLayoutIds = desiredIds;
    updateSelectionBar();
    requestUnresolvedAssets();
}

void ScreenshotHistoryPageWidget::handleDisplayAssetsReady(
    quint64 generation, const QVector<ScreenshotHistoryAssetResolution>& resolutions) {
    if (generation != m_assetGeneration) {
        return;
    }
    for (const ScreenshotHistoryAssetResolution& resolution : resolutions) {
        m_resolvedAssets.insert(resolution.recordId, resolution.assets);
    }
    rebuildEntries();
}

void ScreenshotHistoryPageWidget::copyEntry(const storage::CaptureHistoryRecord& record) {
    if (m_dataSource == nullptr || !record.result.has_value() ||
        m_pendingResultRecordIds.contains(record.id)) {
        return;
    }
    auto* entry = dynamic_cast<HistoryEntryWidget*>(m_entryWidgetsById.value(record.id, nullptr));
    if (entry == nullptr) {
        return;
    }
    m_pendingResultRecordIds.insert(record.id);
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
    auto* entry = dynamic_cast<HistoryEntryWidget*>(m_entryWidgetsById.value(recordId, nullptr));
    if (entry != nullptr) {
        entry->setCopyEnabled(true);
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
    if (selected) {
        m_selectedRecordIds.insert(entryId);
    } else {
        m_selectedRecordIds.remove(entryId);
    }
    updateSelectionBar();
}

void ScreenshotHistoryPageWidget::clearSelection() {
    m_selectedRecordIds.clear();
    for (const QString& id : std::as_const(m_entryLayoutIds)) {
        if (auto* entry = dynamic_cast<HistoryEntryWidget*>(m_entryWidgetsById.value(id, nullptr));
            entry != nullptr) {
            entry->setSelected(false);
        }
    }
    updateSelectionBar();
}

void ScreenshotHistoryPageWidget::selectCurrentPage() {
    for (const QString& id : std::as_const(m_pageRecordIds)) {
        m_selectedRecordIds.insert(id);
        if (auto* entry = dynamic_cast<HistoryEntryWidget*>(m_entryWidgetsById.value(id, nullptr));
            entry != nullptr) {
            entry->setSelected(true);
        }
    }
    updateSelectionBar();
}

QVector<storage::CaptureHistoryRecord> ScreenshotHistoryPageWidget::selectedRecords() const {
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

void ScreenshotHistoryPageWidget::requestDeleteSelected() {
    if (m_dataSource == nullptr || m_selectedRecordIds.isEmpty()) {
        return;
    }

    QVector<QString> selectedIds;
    selectedIds.reserve(m_selectedRecordIds.size());
    for (const storage::CaptureHistoryRecord& record : std::as_const(m_records)) {
        if (m_selectedRecordIds.contains(record.id)) {
            selectedIds.push_back(record.id);
        }
    }
    if (!selectedIds.isEmpty() && m_dataSource->requestRemoveMany(selectedIds)) {
        clearSelection();
    } else {
        updateSelectionBar();
    }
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

void ScreenshotHistoryPageWidget::requestDeleteAll() {
    m_deleteAllButton->setEnabled(false);
    if (m_dataSource == nullptr || !m_dataSource->requestClear()) {
        updateHeader();
    }
}

void ScreenshotHistoryPageWidget::requestEntryDeletion(const QString& entryId, QWidget* anchor) {
    m_entryDeleteConfirmation->hide();
    m_pendingEntryDeleteId = entryId;
    m_entryDeleteConfirmation->setSourceWidget(anchor);
    m_entryDeleteConfirmation->show();
}

void ScreenshotHistoryPageWidget::removeEntry(const QString& entryId) {
    if (m_dataSource != nullptr) {
        m_dataSource->remove(entryId);
    }
}

void ScreenshotHistoryPageWidget::retranslateUi() {
    m_entryDeleteConfirmation->setText(
        HistoryEntryWidget::tr("Delete this screenshot history entry?"));
    m_entryDeleteConfirmation->setInformativeText(
        HistoryEntryWidget::tr("This action cannot be undone"));
    m_entryDeleteConfirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Ok,
                                             HistoryEntryWidget::tr("Delete"));
    m_entryDeleteConfirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Cancel,
                                             HistoryEntryWidget::tr("Cancel"));
    m_titleLabel->setText(tr("Screenshot history"));
    m_sourceFilter->setPlaceholder(tr("All sources"));
    const QVariantList selectedSources = m_sourceFilter->currentValues();
    {
        const QSignalBlocker blocker(m_sourceFilter);
        m_sourceFilter->setOptions(
            {sourceOption(QStringLiteral("clipboard"), tr("Copy to clipboard")),
             sourceOption(QStringLiteral("file"), tr("Save as file")),
             sourceOption(QStringLiteral("image-editing"), tr("Image editing")),
             sourceOption(QStringLiteral("pinned"), tr("Pin to screen")),
             sourceOption(QStringLiteral("current-monitor"), tr("Current monitor")),
             sourceOption(QStringLiteral("focused-window"), tr("Focused window"))});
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
    for (QWidget* child :
         m_entriesHost->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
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
    for (QWidget* child :
         m_entriesHost->findChildren<QWidget*>(QString(), Qt::FindDirectChildrenOnly)) {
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
        rebuildEntries();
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
