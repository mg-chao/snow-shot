#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/presentation/components/pinnedwindowmanagementpagewidget.h"

#include "snow_shot/presentation/components/historyselectionbar.h"
#include "snow_shot/presentation/components/actionpopupmenu.h"
#include "snow_shot/platform/filemanager.h"
#include "snow_shot/presentation/components/historypagecommon.h"
#include "snow_shot/presentation/components/historyentrycard.h"
#include "snow_shot/presentation/components/historyentrygrid.h"
#include "snow_shot/presentation/components/historyentryviewport.h"
#include "snow_shot/presentation/components/icons/snowshoticons.h"
#include "snow_shot/presentation/components/emptystateicon.h"
#include "snow_shot/presentation/components/pagecontainerwidget.h"
#include "snow_shot/presentation/components/themedheadericonbutton.h"
#include "snow_shot/presentation/screenshotclipboardcontent.h"
#include "snow_shot/presentation/styles/thememanager.h"
#include "snow_shot/presentation/styles/mainwindowcomponenttoken.h"
#include "snow_shot/storage/applicationstorage.h"
#include "snow_shot/storage/settingsadapters.h"

#include "antd_icons.h"
#include "theme/theme_manager.h"
#include "widgets/button.h"
#include "widgets/checkbox.h"
#include "widgets/date_picker.h"
#include "widgets/image.h"
#include "widgets/modal.h"
#include "widgets/pagination.h"
#include "widgets/popconfirm.h"
#include "widgets/segmented.h"
#include "widgets/select.h"
#include "widgets/scroll_area.h"

#include <QBoxLayout>
#include <QApplication>
#include <QCache>
#include <QEvent>
#include <QFrame>
#include <QHideEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QSet>
#include <QSignalBlocker>
#include <QShowEvent>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <atomic>
#include <memory>
#include <limits>
#include <utility>

using namespace snow_shot;

namespace {
namespace outlined_icons = adqt::icons::antd::outlined;
namespace styles = snow_shot::presentation::styles;
namespace storage = snow_shot::storage;
namespace history_page = snow_shot::presentation::components::history_page;
namespace custom_outlined_icons = snow_shot::presentation::icons::custom::outlined;
using history_page::EntryActionId;
using snow_shot::presentation::components::HistoryEntryCard;
using snow_shot::presentation::components::HistoryEntryGrid;
using storage::HistoryViewMode;

constexpr EntryActionId kPinnedPrimaryActions[] = {EntryActionId::Show, EntryActionId::Delete,
                                                   EntryActionId::Preview};
constexpr EntryActionId kPinnedMoreActions[] = {
    EntryActionId::Stitch,           EntryActionId::Split,         EntryActionId::ImageEditing,
    EntryActionId::ImageCompression, EntryActionId::CopyImagePath, EntryActionId::Reveal};

history_page::EntryAction pinnedEntryAction(EntryActionId id,
                                            const storage::PinnedWindowSummary& record) {
    switch (id) {
    case EntryActionId::Show:
        return {QStringLiteral("pinnedManagementEntryShow"),
                record.ignored ? PinnedWindowManagementPageWidget::tr("Restore")
                               : PinnedWindowManagementPageWidget::tr("Show"),
                outlined_icons::Pushpin()};
    case EntryActionId::Delete:
        return {.objectName = QStringLiteral("pinnedManagementEntryDelete"),
                .text = PinnedWindowManagementPageWidget::tr("Delete"),
                .icon = outlined_icons::IconDelete(),
                .danger = true};
    case EntryActionId::Preview:
        return {QStringLiteral("pinnedManagementEntryPreviewAction"),
                history_page::previewActionText(), outlined_icons::Eye()};
    case EntryActionId::Stitch:
        return {QStringLiteral("pinnedManagementEntryStitch"),
                PinnedWindowManagementPageWidget::tr("Stitch images"),
                custom_outlined_icons::ImageStitching()};
    case EntryActionId::Split:
        return {QStringLiteral("pinnedManagementEntrySplit"),
                PinnedWindowManagementPageWidget::tr("Image splitting"),
                custom_outlined_icons::ImageSplitting()};
    case EntryActionId::ImageEditing:
        return {QStringLiteral("pinnedManagementEntryImageEditing"),
                PinnedWindowManagementPageWidget::tr("Image editing"),
                custom_outlined_icons::ImageEditing()};
    case EntryActionId::ImageCompression:
        return {QStringLiteral("pinnedManagementEntryImageCompression"),
                PinnedWindowManagementPageWidget::tr("Image compression"),
                custom_outlined_icons::ImageCompression()};
    case EntryActionId::CopyImagePath:
        return {.objectName = QStringLiteral("pinnedManagementEntryCopyImagePath"),
                .text = history_page::copyImagePathActionText(),
                .icon = outlined_icons::Copy(),
                .enabled = !record.pending};
    case EntryActionId::Reveal:
        return {.objectName = QStringLiteral("pinnedManagementEntryReveal"),
                .text = history_page::revealActionText(),
                .icon = custom_outlined_icons::RevealInFolder(),
                .enabled = !record.pending};
    default:
        return {};
    }
}

QUrl pinnedImageSource(const QString& id) {
    QUrl source;
    source.setScheme(QStringLiteral("pinned"));
    source.setPath(id);
    return source;
}

adqt::widgets::AdImageItem pinnedCoverItem(const QString& id, const QString& altText) {
    return {pinnedImageSource(id), altText};
}

struct PinnedPreviewCacheEntry {
    QImage image;
    QSize naturalSize;
};

PinnedPreviewCacheEntry loadPinnedPreview(storage::PinnedWindowRepository* repository,
                                          const QString& id,
                                          const PinnedColorSwatchStyle& swatchStyle,
                                          QSize targetSize,
                                          const std::function<bool()>& cancelled = {}) {
    const auto source = targetSize.isEmpty()
                            ? repository->loadPreviewSource(id, {}, cancelled)
                            : repository->loadThumbnailSource(id, targetSize, cancelled);
    if (!source) {
        return {};
    }
    if (source->sourceKind == storage::PinnedWindowSourceKind::ClipboardText) {
        ScreenshotClipboardOriginalContent content;
        content.html = source->originalHtml;
        content.text = source->originalText;
        content.textStyle = source->textStyle;
        content.textFormat = source->textFormat;
        ScreenshotClipboardContentReader::TextRenderOptions options;
        options.cancelled = cancelled;
        options.colorSwatchStyle = swatchStyle;
        if (!targetSize.isEmpty())
            options.thumbnailSize = targetSize;
        QSize naturalSize;
        const auto rendered = ScreenshotClipboardContentReader::renderOriginalText(
            content, source->firstCreationTextDpi, options, &naturalSize);
        if (rendered)
            return {rendered->image, naturalSize};
        if (targetSize.isEmpty() && !(cancelled && cancelled()))
            return {source->image, source->image.size()};
        return {};
    }
    return {source->image, source->naturalSize};
}

QString swatchAppearanceKey(const PinnedColorSwatchStyle& style) {
    return QStringList{QStringLiteral("swatch-v2"),
                       style.font.toString(),
                       style.background.name(QColor::HexArgb),
                       style.foreground.name(QColor::HexArgb),
                       style.secondary.name(QColor::HexArgb),
                       style.link.name(QColor::HexArgb),
                       style.colorLabel,
                       style.labels[0],
                       style.labels[1],
                       style.labels[2],
                       style.rgbaLabel,
                       style.hslaLabel}
        .join(u'|');
}

class ApplicationPinnedDataSource final : public PinnedWindowManagementDataSource {
    struct PreviewWork {
        std::atomic_bool cancelled{false};
        QVector<quint64> requests;
    };

  public:
    void prepareFileAccess(const QString& id, std::function<void()> finished) override {
        auto& app = storage::ApplicationStorage::instance();
        if (!app.isInitialized() || !app.pinnedWindows().needsFileMigration(id)) {
            finished();
            return;
        }
        auto* repository = &app.pinnedWindows();
        const auto alive = m_alive;
        const auto generation = m_storageGeneration;
        app.pinnedFullImagePool().start(runtime::trackRuntimeWork(
            [this, alive, generation, repository, id, finished = std::move(finished)] {
                platform::applyApplicationQoSToCurrentThread();
                if (!alive->load())
                    return;
                // Another request may already have migrated the pin. A busy writer
                // can also defer admission until its current queue has drained.
                for (int attempt = 0; attempt < 2 && repository->needsFileMigration(id);
                     ++attempt) {
                    if (!repository->loadRecord(id) || !repository->flush().success)
                        break;
                }
                QMetaObject::invokeMethod(
                    &storage::ApplicationStorage::instance(),
                    runtime::trackRuntimeWork([this, alive, generation, finished] {
                        if (alive->load() && generation == m_storageGeneration)
                            finished();
                    }),
                    Qt::QueuedConnection);
            }));
    }

    std::optional<QString> imagePath(const QString& id) const override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        return applicationStorage.isInitialized() ? applicationStorage.pinnedWindows().imagePath(id)
                                                  : std::nullopt;
    }

    bool revealRecord(const QString& id) override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        if (!applicationStorage.isInitialized())
            return false;
        const auto path = applicationStorage.pinnedWindows().revealPath(id);
        return path && platform::revealInFileManager(*path);
    }

    explicit ApplicationPinnedDataSource(QObject* parent)
        : PinnedWindowManagementDataSource(parent) {
        m_previewCache.setMaxCost(32 * 1024);
        connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged,
                this, &PinnedWindowManagementDataSource::changed);
        connect(&storage::ApplicationStorage::instance(),
                &storage::ApplicationStorage::pinnedWindowsChanged, this,
                &PinnedWindowManagementDataSource::changed);
        connect(&storage::ApplicationStorage::instance(),
                &storage::ApplicationStorage::directoryChangeFinished, this,
                [this](const auto&) { ++m_storageGeneration; });
    }

    ~ApplicationPinnedDataSource() override {
        m_alive->store(false);
        cancelPreviews();
    }

    QVector<storage::PinnedWindowSummary> records() const override {
        const auto records =
            storage::ApplicationStorage::instance().pinnedWindows().unorderedSummaries();
        if (m_previewCache.isEmpty())
            return records;
        QSet<QString> retainedIds;
        retainedIds.reserve(records.size());
        for (const auto& summary : records) {
            retainedIds.insert(summary.id);
        }
        for (const QString& key : m_previewCache.keys()) {
            if (!retainedIds.contains(key.left(key.indexOf(u':')))) {
                m_previewCache.remove(key);
            }
        }
        return records;
    }

    QVector<storage::PinnedWindowGroup> groups() const override {
        return storage::ApplicationStorage::instance().pinnedWindows().groups();
    }

    std::optional<quint64> previewRevision(const QString& id) const override {
        bool colorSwatch = false;
        const auto revision =
            storage::ApplicationStorage::instance().pinnedWindows().previewSourceRevision(
                id, &colorSwatch);
        return revision && colorSwatch
                   ? std::optional<quint64>(qHashMulti(
                         *revision, swatchAppearanceKey(capturePinnedColorSwatchStyle())))
                   : revision;
    }

    void cancelPreviews() override {
        m_previewEpoch->fetch_add(1);
        for (const auto& work : std::as_const(m_previewWork))
            work->cancelled.store(true);
        m_previewWork.clear();
        m_previewRequests.clear();
        m_waitingPreviewRequests.clear();
    }

    void cancelPreview(quint64 requestId) override {
        m_waitingPreviewRequests.remove(requestId);
        const auto request = m_previewRequests.find(requestId);
        if (request == m_previewRequests.end())
            return;
        const QString key = request.value();
        m_previewRequests.erase(request);
        const auto work = m_previewWork.value(key);
        if (!work)
            return;
        work->requests.removeAll(requestId);
        if (work->requests.isEmpty()) {
            work->cancelled.store(true);
            m_previewWork.remove(key);
        }
    }

    void requestPreview(const QString& id, quint64 requestId, const QSize& targetSize) override {
        requestPreviewAttempt(id, requestId, targetSize, true);
    }

    void requestPreviewAttempt(const QString& id, quint64 requestId, const QSize& targetSize,
                               bool retryAllowed) {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        if (!applicationStorage.isInitialized()) {
            emit previewReady(id, requestId, {}, {});
            return;
        }
        auto* repository = &applicationStorage.pinnedWindows();
        bool colorSwatch = false;
        const auto revision = repository->previewSourceRevision(id, &colorSwatch);
        if (!revision) {
            emit previewReady(id, requestId, {}, {});
            return;
        }
        const QSize boundedSize =
            targetSize.isValid() && !targetSize.isEmpty()
                ? targetSize
                : QSize(HistoryEntryCard::kPreviewWidth, HistoryEntryCard::kPreviewHeight);
        const auto swatchStyle = capturePinnedColorSwatchStyle();
        QString cacheKey = id + u':' + QString::number(*revision) + u':' +
                           QString::number(boundedSize.width()) + u'x' +
                           QString::number(boundedSize.height());
        if (colorSwatch)
            cacheKey += u':' + swatchAppearanceKey(swatchStyle);
        if (const PinnedPreviewCacheEntry* cached = m_previewCache.object(cacheKey)) {
            emit previewReady(id, requestId, cached->image, cached->naturalSize);
            return;
        }
        m_previewRequests.insert(requestId, cacheKey);
        if (const auto existing = m_previewWork.value(cacheKey)) {
            existing->requests.push_back(requestId);
            return;
        }
        const auto work = std::make_shared<PreviewWork>();
        work->requests.push_back(requestId);
        if (m_previewWork.isEmpty())
            m_previewPriority = 0;
        m_previewWork.insert(cacheKey, work);
        if (m_previewPriority < std::numeric_limits<int>::max())
            ++m_previewPriority;
        const auto alive = m_alive;
        const auto previewEpoch = m_previewEpoch;
        const quint64 requestedEpoch = previewEpoch->load();
        const quint64 storageGeneration = m_storageGeneration;
        auto* receiver = this;
        applicationStorage.pinnedPreviewPool().start(
            snow_shot::runtime::trackRuntimeWork([alive, previewEpoch, requestedEpoch, receiver,
                                                  repository, id, work, boundedSize, cacheKey,
                                                  storageGeneration, retryAllowed, swatchStyle]() {
                snow_shot::platform::applyApplicationQoSToCurrentThread();
                const auto cancelled = [alive, previewEpoch, requestedEpoch, work] {
                    return work->cancelled.load() || !alive->load() ||
                           previewEpoch->load() != requestedEpoch;
                };
                if (cancelled()) {
                    return;
                }
                const auto preview =
                    loadPinnedPreview(repository, id, swatchStyle, boundedSize, cancelled);
                const auto& image = preview.image;
                const auto& naturalSize = preview.naturalSize;
                if (cancelled()) {
                    return;
                }
                QMetaObject::invokeMethod(
                    &storage::ApplicationStorage::instance(),
                    snow_shot::runtime::trackRuntimeWork(
                        [alive, previewEpoch, requestedEpoch, receiver, id, work, cacheKey, image,
                         naturalSize, boundedSize, storageGeneration, retryAllowed]() {
                            if (!alive->load() || previewEpoch->load() != requestedEpoch ||
                                work->cancelled.load()) {
                                return;
                            }
                            if (receiver->m_previewWork.value(cacheKey) != work)
                                return;
                            receiver->m_previewWork.remove(cacheKey);
                            const auto requests = work->requests;
                            auto& applicationStorage = storage::ApplicationStorage::instance();
                            if (image.isNull() && retryAllowed &&
                                (applicationStorage.directoryChanging() ||
                                 receiver->m_storageGeneration != storageGeneration)) {
                                for (quint64 requestId : requests) {
                                    receiver->m_previewRequests.remove(requestId);
                                    receiver->retryPreviewAfterDirectoryChange(
                                        id, requestId, boundedSize, requestedEpoch);
                                }
                                return;
                            }
                            if (!image.isNull()) {
                                const auto cost =
                                    std::max<qsizetype>(1, (image.sizeInBytes() + 1023) / 1024);
                                receiver->m_previewCache.insert(
                                    cacheKey, new PinnedPreviewCacheEntry{image, naturalSize},
                                    static_cast<int>(cost));
                            }
                            for (quint64 requestId : requests) {
                                if (!alive->load())
                                    break;
                                if (receiver->m_previewRequests.remove(requestId))
                                    emit receiver->previewReady(id, requestId, image, naturalSize);
                            }
                        }),
                    Qt::QueuedConnection);
            }),
            m_previewPriority);
    }

    void requestFullImage(const QString& id, quint64 requestId, std::stop_token stop) override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        if (!applicationStorage.isInitialized()) {
            emit fullImageReady(id, requestId, {});
            return;
        }
        auto* repository = &applicationStorage.pinnedWindows();
        const auto alive = m_alive;
        auto* receiver = this;
        const auto cancelled = [alive, stop] { return stop.stop_requested() || !alive->load(); };
        applicationStorage.pinnedFullImagePool().start(
            snow_shot::runtime::trackRuntimeWork([cancelled, receiver, repository, id, requestId,
                                                  swatchStyle = capturePinnedColorSwatchStyle()] {
                if (cancelled())
                    return;
                snow_shot::platform::applyApplicationQoSToCurrentThread();
                const auto image =
                    loadPinnedPreview(repository, id, swatchStyle, {}, cancelled).image;
                if (cancelled())
                    return;
                QMetaObject::invokeMethod(&storage::ApplicationStorage::instance(),
                                          snow_shot::runtime::trackRuntimeWork(
                                              [cancelled, receiver, id, requestId, image] {
                                                  if (!cancelled())
                                                      emit receiver->fullImageReady(id, requestId,
                                                                                    image);
                                              }),
                                          Qt::QueuedConnection);
            }));
    }

    void showRecord(const QString& id) override {
        storage::ApplicationStorage::instance().requestPinnedWindowShow(id);
    }

    void showRecords(const QStringList& ids) override {
        storage::ApplicationStorage::instance().requestPinnedWindowsShow(ids);
    }

    void removeRecords(const QVector<QString>& ids) override {
        storage::ApplicationStorage::instance().requestPinnedWindowDelete(ids);
    }

  private:
    void retryPreviewAfterDirectoryChange(const QString& id, quint64 requestId,
                                          const QSize& targetSize, quint64 requestedEpoch) {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        if (!applicationStorage.directoryChanging()) {
            requestPreviewAttempt(id, requestId, targetSize, false);
            return;
        }
        const auto alive = m_alive;
        const auto previewEpoch = m_previewEpoch;
        m_waitingPreviewRequests.insert(requestId);
        connect(
            &applicationStorage, &storage::ApplicationStorage::directoryChangeFinished, this,
            [this, alive, previewEpoch, requestedEpoch, id, requestId, targetSize](const auto&) {
                if (alive->load() && previewEpoch->load() == requestedEpoch &&
                    m_waitingPreviewRequests.remove(requestId))
                    requestPreviewAttempt(id, requestId, targetSize, false);
            },
            Qt::SingleShotConnection);
    }

    quint64 m_storageGeneration = 0;
    std::shared_ptr<std::atomic_bool> m_alive = std::make_shared<std::atomic_bool>(true);
    std::shared_ptr<std::atomic<quint64>> m_previewEpoch =
        std::make_shared<std::atomic<quint64>>(0);
    mutable QCache<QString, PinnedPreviewCacheEntry> m_previewCache;
    QHash<QString, std::shared_ptr<PreviewWork>> m_previewWork;
    QHash<quint64, QString> m_previewRequests;
    QSet<quint64> m_waitingPreviewRequests;
    int m_previewPriority = 0;
};

class PinnedImageReply final : public adqt::widgets::AdImageReply {
  public:
    PinnedImageReply(PinnedWindowManagementDataSource* source, QString id,
                     const adqt::widgets::AdImageLoadOptions& options, QObject* parent)
        : AdImageReply(parent), m_source(source), m_id(std::move(id)),
          m_requestId(++s_nextRequestId), m_targetSize(options.targetPixelSize) {
        const bool thumbnail = m_targetSize.isValid() && !m_targetSize.isEmpty();
        if (thumbnail) {
            connect(source, &PinnedWindowManagementDataSource::previewReady, this,
                    [this](const QString& id, quint64 requestId, const QImage& image,
                           const QSize& naturalSize) {
                        completeImage(id, requestId, image, naturalSize);
                    });
        } else {
            connect(source, &PinnedWindowManagementDataSource::fullImageReady, this,
                    [this](const QString& id, quint64 requestId, const QImage& image) {
                        completeImage(id, requestId, image, image.size());
                    });
        }
        QMetaObject::invokeMethod(
            this, snow_shot::runtime::trackRuntimeWork([this]() {
                if (!isFinished()) {
                    if (m_source) {
                        if (m_targetSize.isValid() && !m_targetSize.isEmpty()) {
                            m_source->requestPreview(m_id, m_requestId, m_targetSize);
                        } else {
                            m_fullImageStop = std::stop_source{};
                            m_source->requestFullImage(m_id, m_requestId,
                                                       m_fullImageStop.get_token());
                        }
                    } else {
                        fail(QStringLiteral("Pinned image source is unavailable"));
                    }
                }
            }),
            Qt::QueuedConnection);
    }

    ~PinnedImageReply() override {
        cancelRequest();
    }

    void abort() override {
        if (!isFinished()) {
            cancelRequest();
            fail(QStringLiteral("Pinned image load aborted"));
        }
    }

  private:
    void cancelRequest() {
        if (isFinished())
            return;
        if (m_targetSize.isEmpty())
            m_fullImageStop.request_stop();
        else if (m_source)
            m_source->cancelPreview(m_requestId);
    }

    void completeImage(const QString& id, quint64 requestId, const QImage& image,
                       const QSize& naturalSize) {
        if (isFinished() || id != m_id || requestId != m_requestId) {
            return;
        }
        if (image.isNull()) {
            fail(QStringLiteral("Pinned image is unavailable"));
        } else {
            succeed(image, naturalSize);
        }
    }

    static std::atomic<quint64> s_nextRequestId;
    QPointer<PinnedWindowManagementDataSource> m_source;
    QString m_id;
    quint64 m_requestId;
    QSize m_targetSize;
    std::stop_source m_fullImageStop{std::nostopstate};
};

std::atomic<quint64> PinnedImageReply::s_nextRequestId{0};

class PinnedImageLoader final : public adqt::widgets::AdImageLoader {
  public:
    PinnedImageLoader(PinnedWindowManagementDataSource* source, QObject* parent)
        : AdImageLoader(parent), m_source(source) {}

    adqt::widgets::AdImageReply* load(const QUrl& source,
                                      const adqt::widgets::AdImageLoadOptions& options,
                                      QObject* parent) override {
        return new PinnedImageReply(m_source, source.path(), options, parent);
    }

  private:
    QPointer<PinnedWindowManagementDataSource> m_source;
};

} // namespace

class PinnedWindowManagementPageWidget::PinnedEntryCard final : public HistoryEntryCard {
  public:
    using HistoryEntryCard::HistoryEntryCard;
    std::optional<quint64> revision;
    quint64 refreshGeneration = 0;
    adqt::widgets::AdImage* preview = nullptr;
    adqt::widgets::AdButton* showButton = nullptr;
    adqt::widgets::AdButton* removeButton = nullptr;
    adqt::widgets::AdButton* moreButton = nullptr;
};

PinnedWindowManagementPageWidget::PinnedWindowManagementPageWidget(QWidget* parent)
    : PinnedWindowManagementPageWidget(nullptr, parent) {}

PinnedWindowManagementPageWidget::PinnedWindowManagementPageWidget(
    PinnedWindowManagementDataSource* source, QWidget* parent)
    : QWidget(parent), m_source(source != nullptr ? source : new ApplicationPinnedDataSource(this)),
      m_viewMode(storage::InterfaceSettings().pinnedWindowManagementViewMode()),
      m_scheme(styles::ThemeManager::instance().themeColorScheme()) {
    m_previewViewer = new adqt::widgets::AdImageViewer(this);
    m_previewViewer->setOwnerWindow(this);
    m_previewViewer->setImageLoader(new PinnedImageLoader(m_source, m_previewViewer));
    m_previewModel = new history_page::PreviewModel(m_previewViewer);
    m_previewViewer->setModel(m_previewModel);
    setObjectName(QStringLiteral("pinnedWindowManagementPage"));
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    const auto metric = m_scheme.metricAlias;
    auto* container = new PageContainerWidget(metric, this);
    container->setObjectName(QStringLiteral("pinnedManagementPageContainer"));
    root->addWidget(container, 1);
    auto* content = container->contentWidget();
    auto* layout = container->contentLayout();
    layout->setSpacing(0);

    auto* titleGroup = new QWidget(content);
    auto* titleLayout = new QVBoxLayout(titleGroup);
    titleLayout->setContentsMargins(0, 0, 0, 0);
    titleLayout->setSpacing(metric.marginXXS);
    m_title = new QLabel(titleGroup);
    m_title->setObjectName(QStringLiteral("pinnedManagementTitle"));
    m_title->setWordWrap(true);
    m_count = new QLabel(titleGroup);
    m_count->setObjectName(QStringLiteral("pinnedManagementCountLabel"));
    titleLayout->addWidget(m_title);
    titleLayout->addWidget(m_count);

    auto* headerActions = new QWidget(content);
    auto* headerActionsLayout = new QHBoxLayout(headerActions);
    headerActionsLayout->setContentsMargins(0, 0, 0, 0);
    headerActionsLayout->setSpacing(metric.marginXS);
    m_viewSwitch = new adqt::widgets::AdSegmented(headerActions);
    m_viewSwitch->setObjectName(QStringLiteral("pinnedManagementViewMode"));
    headerActionsLayout->addWidget(m_viewSwitch);
    m_deleteAll = new ThemedHeaderIconButton(metric, outlined_icons::IconDelete(), headerActions);
    m_deleteAll->setObjectName(QStringLiteral("pinnedManagementDeleteAll"));
    m_deleteAll->setAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
    headerActionsLayout->addWidget(m_deleteAll);
    m_refresh = new ThemedHeaderIconButton(metric, outlined_icons::Reload(), headerActions);
    m_refresh->setObjectName(QStringLiteral("pinnedManagementRefresh"));
    headerActionsLayout->addWidget(m_refresh);
    auto* headerLayout = new QHBoxLayout;
    headerLayout->setContentsMargins(0, metric.marginMD, 0, 0);
    headerLayout->setSpacing(12);
    headerLayout->addWidget(titleGroup, 1);
    headerLayout->addWidget(headerActions, 0, Qt::AlignTop);
    layout->addLayout(headerLayout);
    layout->addSpacing(metric.marginSM);

    auto* filters = new QWidget(content);
    filters->setObjectName(QStringLiteral("pinnedManagementFilters"));
    filters->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* filtersLayout = new QHBoxLayout(filters);
    filtersLayout->setContentsMargins(0, 0, 0, 0);
    filtersLayout->setSpacing(8);
    m_sourceFilter = new adqt::widgets::AdSelect(filters);
    m_sourceFilter->setObjectName(QStringLiteral("pinnedManagementSourceFilter"));
    history_page::configureSourceFilter(m_sourceFilter);
    filtersLayout->addWidget(m_sourceFilter);
    m_dates = new adqt::widgets::AdDateRangePicker(filters);
    m_dates->setObjectName(QStringLiteral("pinnedManagementDateFilter"));
    history_page::configureDateFilter(m_dates);
    filtersLayout->addWidget(m_dates);
    filtersLayout->addStretch(1);
    layout->addWidget(filters);
    layout->addSpacing(metric.marginSM);

    m_selectionBar = new QWidget(content);
    m_selectionBar->setObjectName(QStringLiteral("pinnedManagementSelectionBar"));
    m_selectionBar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* selectionOuter = new QVBoxLayout(m_selectionBar);
    selectionOuter->setContentsMargins(0, 0, 0, metric.margin);
    m_selectionPanel = new HistorySelectionBar(m_selectionBar);
    m_selectionPanel->setObjectName(QStringLiteral("pinnedManagementSelectionPanel"));
    m_selectionPanel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    m_selectionLayout = new QBoxLayout(QBoxLayout::LeftToRight, m_selectionPanel);
    m_selectionLayout->setContentsMargins(metric.paddingLG, metric.paddingSM, metric.paddingLG,
                                          metric.paddingSM);
    m_selectionLayout->setSpacing(metric.marginXS);
    m_selectionSummary = new QLabel(m_selectionPanel);
    m_selectionSummary->setObjectName(QStringLiteral("pinnedManagementSelectionSummary"));
    m_selectionLayout->addWidget(m_selectionSummary);
    m_selectionLayout->addStretch(1);
    m_selectionActions = new QWidget(m_selectionPanel);
    m_selectionActions->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    auto* selectionActionsLayout = new QHBoxLayout(m_selectionActions);
    selectionActionsLayout->setContentsMargins(0, 0, 0, 0);
    selectionActionsLayout->setSpacing(metric.margin);
    m_deleteSelected = new adqt::widgets::AdButton(m_selectionActions);
    m_deleteSelected->setObjectName(QStringLiteral("pinnedManagementDeleteSelected"));
    history_page::configureSelectionAction(m_deleteSelected, true);
    selectionActionsLayout->addWidget(m_deleteSelected);
    m_batchActionsButton = new adqt::widgets::AdButton(m_selectionActions);
    m_batchActionsButton->setObjectName(QStringLiteral("pinnedManagementBatchActions"));
    history_page::configureSelectionAction(m_batchActionsButton, false);
    selectionActionsLayout->addWidget(m_batchActionsButton);
    m_selectPage = new adqt::widgets::AdButton(m_selectionActions);
    m_selectPage->setObjectName(QStringLiteral("pinnedManagementSelectAll"));
    history_page::configureSelectionAction(m_selectPage, false);
    selectionActionsLayout->addWidget(m_selectPage);
    m_deselect = new adqt::widgets::AdButton(m_selectionActions);
    m_deselect->setObjectName(QStringLiteral("pinnedManagementDeselectAll"));
    history_page::configureSelectionAction(m_deselect, false);
    selectionActionsLayout->addWidget(m_deselect);
    m_selectionLayout->addWidget(m_selectionActions);
    selectionOuter->addWidget(m_selectionPanel);
    container->addStickyWidget(m_selectionBar, metric.marginSM);

    m_deleteAllConfirmation = new adqt::widgets::AdPopconfirm(content);
    m_deleteAllConfirmation->setObjectName(QStringLiteral("pinnedManagementDeleteAllConfirm"));
    m_deleteAllConfirmation->setSourceWidget(m_deleteAll);
    history_page::configureDeleteConfirmation(m_deleteAllConfirmation);
    m_deleteSelectedConfirmation = new adqt::widgets::AdPopconfirm(content);
    m_deleteSelectedConfirmation->setObjectName(
        QStringLiteral("pinnedManagementDeleteSelectedConfirm"));
    m_deleteSelectedConfirmation->setSourceWidget(m_deleteSelected);
    history_page::configureDeleteConfirmation(m_deleteSelectedConfirmation);
    m_entryDeleteConfirmation = new adqt::widgets::AdPopconfirm(content);
    m_entryDeleteConfirmation->setObjectName(QStringLiteral("pinnedManagementEntryDeleteConfirm"));
    m_entryDeleteConfirmation->setPlacement(adqt::widgets::AdPopconfirm::Placement::Top);
    m_entryDeleteConfirmation->setPopupLayerMode(
        adqt::widgets::AdPopconfirm::PopupLayerMode::QtTool);
    history_page::configureDeleteConfirmation(m_entryDeleteConfirmation);

    m_entries = new QWidget(content);
    m_entries->setObjectName(QStringLiteral("pinnedManagementEntries"));
    m_entries->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_entries->setMinimumHeight(260);
    auto* entryLayout = new QVBoxLayout(m_entries);
    entryLayout->setContentsMargins(0, 0, 0, 0);
    entryLayout->setSpacing(metric.marginSM);
    m_entryViewport = new presentation::components::HistoryEntryViewport(
        container->scrollArea(), m_entries, entryLayout, [this] { rebuildEntries(false); }, this);
    m_entryGrid = new HistoryEntryGrid(
        m_entries, m_entryViewport, m_previewViewer->imageLoader(),
        QStringLiteral("pinnedManagement"),
        [this](QWidget* tile, const QString& id) { return createEntryMenu(tile, id, true); },
        [this](const QString& id, bool selected) { handleEntrySelectionChanged(id, selected); });
    connect(m_entryGrid, &HistoryEntryGrid::imageDragRequested, this,
            &PinnedWindowManagementPageWidget::requestImageDrag);
    m_entries->installEventFilter(this);
    layout->addWidget(m_entries, 1);
    m_emptyIcon = new QLabel(m_entries);
    m_emptyIcon->setObjectName(QStringLiteral("pinnedManagementEmptyIcon"));
    m_emptyIcon->setAlignment(Qt::AlignCenter);
    m_emptyIcon->setFixedSize(96, 62);
    m_emptyTitle = new QLabel(m_entries);
    m_emptyTitle->setObjectName(QStringLiteral("pinnedManagementEmptyTitle"));
    m_emptyTitle->setAlignment(Qt::AlignCenter);
    m_emptyDescription = new QLabel(m_entries);
    m_emptyDescription->setObjectName(QStringLiteral("pinnedManagementEmptyDescription"));
    m_emptyDescription->setAlignment(Qt::AlignCenter);
    m_emptyDescription->setWordWrap(true);

    m_entryViewport->setEmptyState(m_emptyIcon, m_emptyTitle, m_emptyDescription);

    m_pagination = new adqt::widgets::AdPagination(content);
    m_pagination->setObjectName(QStringLiteral("pinnedManagementPagination"));
    history_page::configurePagination(
        m_pagination, storage::InterfaceSettings().pinnedWindowManagementPageSize());
    m_pagination->setTotalTextFormatter(
        [](int total, const adqt::widgets::AdPagination::Range& range) {
            return PinnedWindowManagementPageWidget::tr("%1-%2 of %3")
                .arg(range.first)
                .arg(range.last)
                .arg(total);
        });
    layout->addSpacing(14);
    layout->addWidget(m_pagination);

    connect(m_viewSwitch, &adqt::widgets::AdSegmented::currentValueChanged, this,
            [this](const QVariant& value) { setViewMode(value.value<HistoryViewMode>()); });
    connect(m_refresh, &QAbstractButton::clicked, this, &PinnedWindowManagementPageWidget::refresh);
    connect(m_deleteAllConfirmation, &adqt::widgets::AdPopconfirm::accepted, this,
            &PinnedWindowManagementPageWidget::requestDeleteAll);
    connect(m_deleteSelectedConfirmation, &adqt::widgets::AdPopconfirm::accepted, this,
            &PinnedWindowManagementPageWidget::deleteSelected);
    connect(m_entryDeleteConfirmation, &adqt::widgets::AdPopconfirm::accepted, this, [this]() {
        const QString id = m_entryViewport->idForControl(m_entryDeleteConfirmation->sourceWidget());
        m_entryDeleteConfirmation->hide();
        m_entryDeleteConfirmation->setSourceWidget(nullptr);
        if (m_source && !id.isEmpty())
            m_source->removeRecords({id});
    });
    connect(m_selectPage, &QAbstractButton::clicked, this,
            &PinnedWindowManagementPageWidget::selectCurrentPage);
    new presentation::ActionPopupMenu(
        m_batchActionsButton,
        [this] {
            auto* menu = new adqt::widgets::AdContextMenu(this);
            menu->setObjectName(QStringLiteral("pinnedManagementBatchActionsMenu"));
            m_batchStitchAction =
                menu->addItem(QString(), presentation::icons::custom::outlined::ImageStitching());
            m_batchStitchAction->setObjectName(QStringLiteral("pinnedManagementBatchStitch"));
            m_batchPinAction =
                menu->addItem(QString(), presentation::icons::custom::outlined::PinToScreen());
            m_batchPinAction->setObjectName(QStringLiteral("pinnedManagementBatchPin"));
            m_batchCopyFilesAction = menu->addItem(QString(), outlined_icons::Copy());
            m_batchCopyFilesAction->setObjectName(QStringLiteral("pinnedManagementBatchCopyFiles"));
            m_batchSaveAction =
                menu->addItem(QString(), presentation::icons::custom::outlined::Save());
            m_batchSaveAction->setObjectName(QStringLiteral("pinnedManagementBatchSave"));
            updateBatchActions();
            connect(m_batchStitchAction, &QAction::triggered, this, [this] {
                const QStringList selected = selectedRecordIds();
                if (!selected.isEmpty())
                    emit stitchImagesRequested(selected);
            });
            connect(m_batchPinAction, &QAction::triggered, this, [this] {
                if (m_source && selectedGroupId())
                    m_source->showRecords(selectedRecordIds());
            });
            using presentation::HistoryBatchExportAction;
            connect(m_batchCopyFilesAction, &QAction::triggered, this, [this] {
                emit batchExportRequested(
                    {HistoryBatchExportAction::CopyFiles, selectedRecordIds()});
            });
            connect(m_batchSaveAction, &QAction::triggered, this, [this] {
                emit batchExportRequested(
                    {HistoryBatchExportAction::SaveAsFile, selectedRecordIds()});
            });
            return menu;
        },
        presentation::ActionPopupMenu::Placement::BottomLeft,
        presentation::ActionPopupMenu::Surface::Widget);
    connect(m_deselect, &QAbstractButton::clicked, this,
            &PinnedWindowManagementPageWidget::clearSelection);
    connect(m_sourceFilter, &adqt::widgets::AdSelect::currentValuesChanged, this,
            [this](const QVariantList&) {
                clearSelection();
                rebuildFilteredRecords(true);
            });
    connect(m_dates, &adqt::widgets::AdDateRangePicker::rangeChanged, this,
            [this](const QDate&, const QDate&) {
                clearSelection();
                rebuildFilteredRecords(true);
            });
    connect(m_pagination, &adqt::widgets::AdPagination::currentPageChanged, this, [this](int) {
        if (!m_updatingPagination) {
            m_entryViewport->resetScroll();
            rebuildPage();
        }
    });
    connect(m_pagination, &adqt::widgets::AdPagination::pageSizeChanged, this,
            [this](int pageSize) {
                storage::InterfaceSettings().setPinnedWindowManagementPageSize(pageSize);
                if (!m_updatingPagination) {
                    m_entryViewport->resetScroll();
                    rebuildPage();
                }
            });
    connect(m_source, &PinnedWindowManagementDataSource::changed, this,
            &PinnedWindowManagementPageWidget::handleSourceChanged);
    connect(m_previewViewer, &adqt::widgets::AdImageViewer::visibleChanged, this,
            [this](bool visible) {
                if (visible)
                    captureActivePreviewRevision();
            });
    connect(m_previewViewer, &adqt::widgets::AdImageViewer::currentRowChanged, this,
            [this](int) { captureActivePreviewRevision(); });
    connect(&styles::ThemeManager::instance(), &styles::ThemeManager::themeChanged, this,
            &PinnedWindowManagementPageWidget::applyTheme);
    connect(&adqt::theme::ThemeManager::instance(), &adqt::theme::ThemeManager::themeChanged, this,
            [this] { updateSkinBackgrounds(); });

    retranslateUi();
    refresh();
    applyTheme(m_scheme);
}

PinnedWindowManagementPageWidget::~PinnedWindowManagementPageWidget() {
    if (m_source) {
        m_source->cancelPreviews();
    }
}

QString
PinnedWindowManagementPageWidget::sourceLabel(storage::PinnedWindowCreationSource source) const {
    switch (source) {
    case storage::PinnedWindowCreationSource::Screenshot:
        return tr("Screenshot");
    case storage::PinnedWindowCreationSource::ScreenshotHistory:
        return tr("Screenshot history");
    case storage::PinnedWindowCreationSource::Clipboard:
        return tr("Clipboard");
    case storage::PinnedWindowCreationSource::SelectedFiles:
        return tr("Selected files");
    case storage::PinnedWindowCreationSource::Other:
        return tr("Other / legacy");
    }
    return {};
}

void PinnedWindowManagementPageWidget::setViewMode(HistoryViewMode mode) {
    if (m_viewMode == mode)
        return;
    m_viewMode = mode;
    storage::InterfaceSettings().setPinnedWindowManagementViewMode(mode);
    if (m_gridDeleteConfirmation)
        m_gridDeleteConfirmation->reject();
    m_previewViewer->close();
    m_entryDeleteConfirmation->hide();
    m_entryDeleteConfirmation->setSourceWidget(nullptr);
    m_entryViewport->resetScroll();
    rebuildPage();
}

adqt::widgets::AdContextMenu*
PinnedWindowManagementPageWidget::createEntryMenu(QWidget* owner, const QString& id, bool grid) {
    const int index = m_recordIndices.value(id, -1);
    if (index < 0)
        return nullptr;
    auto* menu = new adqt::widgets::AdContextMenu(owner);
    menu->setObjectName(grid ? QStringLiteral("pinnedManagementGridMenu")
                             : QStringLiteral("pinnedManagementEntryMoreMenu"));
    const auto addAction = [&](EntryActionId action) {
        history_page::addEntryAction(
            menu, action, pinnedEntryAction(action, m_filteredRecords.at(index)),
            [this, id, action, grid] {
                if (grid) {
                    QTimer::singleShot(0, this, [this, id, action] {
                        if (isVisible() && m_viewMode == HistoryViewMode::Grid)
                            runEntryAction(action, id);
                    });
                } else {
                    runEntryAction(action, id);
                }
            });
    };
    if (grid) {
        for (const auto action : kPinnedPrimaryActions)
            addAction(action);
        menu->addSeparator();
    }
    for (const auto action : kPinnedMoreActions)
        addAction(action);
    return menu;
}

void PinnedWindowManagementPageWidget::runEntryAction(EntryActionId action, const QString& id,
                                                      QWidget* anchor) {
    const int index = m_recordIndices.value(id, -1);
    if (index < 0 || !pinnedEntryAction(action, m_filteredRecords.at(index)).enabled)
        return;
    switch (action) {
    case EntryActionId::Show:
        if (m_source)
            m_source->showRecord(id);
        break;
    case EntryActionId::Delete:
        if (anchor) {
            m_entryDeleteConfirmation->hide();
            m_entryDeleteConfirmation->setSourceWidget(anchor);
            m_entryDeleteConfirmation->show();
        } else {
            requestGridEntryDeletion(id);
        }
        break;
    case EntryActionId::Preview:
        m_previewViewer->openAt(index);
        break;
    case EntryActionId::Stitch:
        emit stitchImagesRequested({id});
        break;
    case EntryActionId::Split:
        emit splitRequested(id);
        break;
    case EntryActionId::ImageEditing:
        emit imageEditingRequested(id);
        break;
    case EntryActionId::ImageCompression:
        emit imageCompressionRequested(id);
        break;
    case EntryActionId::CopyImagePath:
    case EntryActionId::Reveal:
        if (m_source) {
            m_source->prepareFileAccess(id, [page = QPointer(this), action, id] {
                if (!page || !page->m_source)
                    return;
                if (action == EntryActionId::CopyImagePath) {
                    const auto path = page->m_source->imagePath(id);
                    history_page::copyImagePath(path.value_or(QString()), page);
                } else if (!page->m_source->revealRecord(id)) {
                    history_page::showRevealFailure(page);
                }
            });
        }
        break;
    default:
        break;
    }
}

void PinnedWindowManagementPageWidget::requestGridEntryDeletion(const QString& id) {
    if (m_gridDeleteConfirmation || !m_source)
        return;
    auto* modal =
        history_page::createDeleteModal(this, QStringLiteral("pinnedManagementGridDeleteConfirm"));
    m_gridDeleteConfirmation = modal;
    updateEntryDeletePrompt();
    connect(modal, &adqt::widgets::AdModal::finished, this,
            [this, id](adqt::widgets::AdModal::DialogCode result) {
                m_gridDeleteConfirmation.clear();
                if (result == adqt::widgets::AdModal::DialogCode::Accepted && m_source &&
                    isVisible() && m_viewMode == HistoryViewMode::Grid &&
                    m_recordIndices.contains(id)) {
                    m_source->removeRecords({id});
                }
            });
    modal->open();
}

void PinnedWindowManagementPageWidget::updateEntryDeletePrompt() {
    history_page::setDeletePrompt(m_entryDeleteConfirmation, m_gridDeleteConfirmation,
                                  {tr("Delete this pinned window?"),
                                   tr("The saved record and its open window will be removed"),
                                   tr("Delete"), tr("Cancel")});
}

void PinnedWindowManagementPageWidget::refresh() {
    if (!m_source) {
        return;
    }
    m_dirty = false;
    ++m_previewGeneration;
    m_records = m_source->records();
    if (!m_selected.isEmpty()) {
        QSet<QString> ids;
        ids.reserve(m_records.size());
        for (const auto& record : std::as_const(m_records)) {
            ids.insert(record.id);
        }
        m_selected.intersect(ids);
    }
    std::sort(m_records.begin(), m_records.end(), [](const auto& left, const auto& right) {
        if (left.activitySequence != right.activitySequence) {
            return left.activitySequence > right.activitySequence;
        }
        if (left.activityUtc() != right.activityUtc()) {
            return left.activityUtc() > right.activityUtc();
        }
        return left.id < right.id;
    });
    rebuildFilteredRecords(false);
}

void PinnedWindowManagementPageWidget::handleSourceChanged() {
    m_dirty = true;
    if (isVisible()) {
        if (!m_refreshQueued) {
            m_refreshQueued = true;
            QTimer::singleShot(0, this, [this] {
                m_refreshQueued = false;
                if (m_dirty && isVisible())
                    refresh();
            });
        }
    } else if (m_previewViewer->isVisible()) {
        m_previewViewer->close();
    }
}

void PinnedWindowManagementPageWidget::captureActivePreviewRevision() {
    if (!m_previewViewer->isVisible())
        return;
    m_activePreviewId = m_previewViewer->itemAt(m_previewViewer->currentRow()).source.path();
    m_activePreviewRevision =
        m_source ? m_source->previewRevision(m_activePreviewId) : std::nullopt;
}

void PinnedWindowManagementPageWidget::rebuildFilteredRecords(bool resetPage) {
    if (resetPage)
        m_entryViewport->resetScroll();
    const auto filter = history_page::currentFilter(m_sourceFilter, m_dates);
    if (filter.isEmpty()) {
        m_filteredRecords = m_records;
    } else {
        m_filteredRecords.clear();
        for (const auto& record : std::as_const(m_records)) {
            if (filter.matches(static_cast<int>(record.creationSource), record.activityUtc()))
                m_filteredRecords.push_back(record);
        }
    }
    history_page::updatePagination(m_pagination, static_cast<int>(m_filteredRecords.size()),
                                   resetPage, m_updatingPagination);
    updateHeader();
    rebuildPreview();
    rebuildPage();
}

void PinnedWindowManagementPageWidget::rebuildPreview() {
    const QString altText = tr("Pinned window image");
    bool itemsChanged =
        m_previewAltText != altText || m_recordIndices.size() != m_filteredRecords.size();
    if (!itemsChanged) {
        for (int index = 0; index < m_filteredRecords.size(); ++index) {
            if (m_recordIndices.value(m_filteredRecords.at(index).id, -1) != index) {
                itemsChanged = true;
                break;
            }
        }
    }
    if (!itemsChanged) {
        if (m_previewViewer->isVisible() &&
            (!m_activePreviewRevision || !m_source ||
             m_source->previewRevision(m_activePreviewId) != m_activePreviewRevision)) {
            m_previewViewer->close();
        }
        return;
    }
    m_previewViewer->close();
    m_previewAltText = altText;
    m_recordIndices.clear();
    m_recordIndices.reserve(m_filteredRecords.size());
    for (int index = 0; index < m_filteredRecords.size(); ++index)
        m_recordIndices.insert(m_filteredRecords.at(index).id, index);
    m_previewModel->reset(static_cast<int>(m_filteredRecords.size()),
                          [records = m_filteredRecords, altText](int row) {
                              return pinnedCoverItem(records[row].id, altText);
                          });
}

PinnedWindowManagementPageWidget::PinnedEntryCard*
PinnedWindowManagementPageWidget::createListEntry(const QString& id) {
    auto* row = new PinnedEntryCard(m_entries);
    row->setObjectName(QStringLiteral("pinnedManagementRecord"));
    row->setProperty("recordId", id);
    auto* details = row->detailsWidget();
    auto* checkbox = row->selectionCheckbox();
    checkbox->setObjectName(QStringLiteral("pinnedManagementEntrySelection"));
    row->sourceLabel()->setObjectName(QStringLiteral("pinnedManagementSourceBadge"));
    row->summaryLabel()->setObjectName(QStringLiteral("pinnedManagementGroup"));
    row->metadataLabel()->setObjectName(QStringLiteral("pinnedManagementStatus"));
    auto* show = new adqt::widgets::AdButton(details);
    row->showButton = show;
    show->setObjectName(QStringLiteral("pinnedManagementEntryShow"));
    show->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    show->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
    row->addAction(show);
    auto* remove = new adqt::widgets::AdButton(details);
    row->removeButton = remove;
    remove->setObjectName(QStringLiteral("pinnedManagementEntryDelete"));
    remove->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    remove->setAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
    row->addAction(remove);
    auto* more = new adqt::widgets::AdButton(details);
    row->moreButton = more;
    more->setObjectName(QStringLiteral("pinnedManagementEntryMore"));
    more->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
    more->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
    more->setHoverStyleEnabled(false);
    more->setIconRef(outlined_icons::Ellipsis());
    row->addAction(more);
    new presentation::ActionPopupMenu(
        more, [this, row, id] { return createEntryMenu(row, id, false); },
        presentation::ActionPopupMenu::Placement::BottomLeft,
        presentation::ActionPopupMenu::Surface::Widget);

    auto* preview = new adqt::widgets::AdImage(row);
    row->preview = preview;
    preview->setObjectName(QStringLiteral("pinnedManagementPreview"));
    adqt::widgets::AdImage::SemanticStyles imageStyles;
    imageStyles.root.borderColor = QColor(Qt::transparent);
    preview->setSemanticStyles(imageStyles);
    preview->setLoadingPolicy(adqt::widgets::AdImage::LoadingPolicy::WhenVisible);
    preview->setDecodePolicy(adqt::widgets::AdImage::DecodePolicy::FitWidget);
    preview->setPreferredImageSize(
        QSize(HistoryEntryCard::kPreviewWidth, HistoryEntryCard::kPreviewHeight));
    row->setPreviewWidget(preview);
    const QUrl imageSource = pinnedImageSource(id);
    connect(row, &HistoryEntryCard::imageDragRequested, this,
            [this, id](QObject* gesture) { requestImageDrag(gesture, id); });
    preview->setViewer(m_previewViewer);
    preview->setImageLoader(m_previewViewer->imageLoader());
    preview->setSource(imageSource);
    connect(remove, &QAbstractButton::clicked, this,
            [this, remove, id] { runEntryAction(EntryActionId::Delete, id, remove); });
    connect(show, &QAbstractButton::clicked, this,
            [this, id] { runEntryAction(EntryActionId::Show, id); });
    connect(checkbox, &QAbstractButton::toggled, this,
            [this, id](bool on) { handleEntrySelectionChanged(id, on); });
    row->applyTheme(m_scheme);
    return row;
}

void PinnedWindowManagementPageWidget::rebuildPage() {
    const auto [first, last] =
        history_page::pageRange(m_pagination, static_cast<int>(m_filteredRecords.size()));
    m_pageIds.clear();
    for (int index = first; index < last; ++index)
        m_pageIds.push_back(m_filteredRecords.at(index).id);
    if (m_viewMode == HistoryViewMode::Grid) {
        m_entryGrid->setPage(m_pageIds, m_previewGeneration, [&](int index) {
            const auto& record = m_filteredRecords.at(first + index);
            if (auto* menu = m_entryGrid->menu(record.id)) {
                history_page::updateEntryMenu(
                    menu, [&](EntryActionId action) { return pinnedEntryAction(action, record); });
            }
            return HistoryEntryGrid::Cover{
                pinnedCoverItem(record.id, m_previewAltText),
                record.activityUtc().toLocalTime().toString(QStringLiteral("yyyy-MM-dd  HH:mm:ss")),
                m_source ? m_source->previewRevision(record.id) : std::nullopt};
        });
    } else {
        m_groupNames.clear();
        if (m_source) {
            for (const auto& group : m_source->groups())
                m_groupNames.insert(group.id, group.id == QStringLiteral("default") ? tr("Default")
                                                                                    : group.name);
        }
    }
    rebuildEntries();
    updateSelectionBar();
}

void PinnedWindowManagementPageWidget::rebuildEntries(bool updateRetained) {
    if (m_pageIds.isEmpty()) {
        m_entryViewport->clear();
        m_emptyTitle->setText(m_records.isEmpty() ? tr("No pinned windows")
                                                  : tr("No matching pinned windows"));
        m_emptyDescription->setText(
            m_records.isEmpty() ? tr("Pinned images and text will appear here")
                                : tr("Change the source or date range to see more pinned windows"));
        return;
    }
    if (m_viewMode == HistoryViewMode::Grid) {
        m_entryGrid->updateVisibleEntries(m_selected, updateRetained);
        return;
    }
    const int first =
        history_page::pageRange(m_pagination, static_cast<int>(m_filteredRecords.size())).first;

    m_entryViewport->updateEntries(
        m_pageIds,
        [&](int rowIndex, QWidget* retained) -> QWidget* {
            const auto& record = m_filteredRecords.at(first + rowIndex);
            const auto revision = m_source ? m_source->previewRevision(record.id) : std::nullopt;
            auto* row = static_cast<PinnedEntryCard*>(retained);
            if (!row || row->revision != revision ||
                (row->refreshGeneration != m_previewGeneration &&
                 (!revision || row->preview->loadFailed()))) {
                row = createListEntry(record.id);
                row->revision = revision;
            }
            row->refreshGeneration = m_previewGeneration;
            auto* checkbox = row->selectionCheckbox();
            checkbox->setText(record.activityUtc().toLocalTime().toString(
                QStringLiteral("yyyy-MM-dd  HH:mm:ss")));
            checkbox->setAccessibleName(tr("Select record"));
            {
                const QSignalBlocker blocker(checkbox);
                checkbox->setChecked(m_selected.contains(record.id));
            }
            row->sourceLabel()->setText(sourceLabel(record.creationSource));
            row->summaryLabel()->setText(
                tr("Group: %1").arg(m_groupNames.value(record.groupId, tr("Default"))));
            row->metadataLabel()->setText(record.ignored  ? tr("Closed")
                                          : record.hidden ? tr("Hidden")
                                                          : tr("Not closed"));
            history_page::updateEntryButton(row->showButton,
                                            pinnedEntryAction(EntryActionId::Show, record));
            history_page::updateEntryButton(row->removeButton,
                                            pinnedEntryAction(EntryActionId::Delete, record));
            auto* more = row->moreButton;
            more->setText(tr("More"));
            more->setToolTip(tr("More actions"));
            more->setAccessibleName(tr("More actions"));
            row->setProperty("pending", record.pending);
            if (auto* menu = row->findChild<adqt::widgets::AdContextMenu*>(
                    QStringLiteral("pinnedManagementEntryMoreMenu"), Qt::FindDirectChildrenOnly)) {
                history_page::updateEntryMenu(
                    menu, [&](EntryActionId action) { return pinnedEntryAction(action, record); });
            }
            row->preview->setAltText(m_previewAltText);
            row->preview->setPreviewRow(m_recordIndices.value(record.id));
            return row;
        },
        updateRetained);
}

void PinnedWindowManagementPageWidget::updateHeader() {
    m_count->setText(tr("%n pinned window(s)", nullptr, static_cast<int>(m_records.size())));
    m_deleteAll->setEnabled(!m_records.isEmpty());
    m_deleteAllConfirmation->setEnabled(!m_records.isEmpty());
    updateSelectionBar();
}

void PinnedWindowManagementPageWidget::requestImageDrag(QObject* gesture, const QString& recordId) {
    if (m_recordIndices.contains(recordId))
        emit imageDragRequested(gesture, m_selected.contains(recordId) ? selectedRecordIds()
                                                                       : QStringList{recordId});
}

QStringList PinnedWindowManagementPageWidget::selectedRecordIds() const {
    if (m_selected.isEmpty())
        return {};
    QStringList selected;
    selected.reserve(m_selected.size());
    for (const auto& record : m_records)
        if (m_selected.contains(record.id))
            selected.append(record.id);
    return selected;
}

std::optional<QString> PinnedWindowManagementPageWidget::selectedGroupId() const {
    if (m_selected.isEmpty())
        return std::nullopt;
    std::optional<QString> groupId;
    for (const auto& record : m_records) {
        if (!m_selected.contains(record.id))
            continue;
        if (groupId && *groupId != record.groupId)
            return std::nullopt;
        groupId = record.groupId;
    }
    return groupId;
}

void PinnedWindowManagementPageWidget::setBatchExportBusy(bool busy) {
    m_batchExportBusy = busy;
    updateBatchActions();
}

void PinnedWindowManagementPageWidget::updateBatchActions() {
    const bool hasSelection = !m_selected.isEmpty();
    m_batchActionsButton->setEnabled(hasSelection);
    history_page::updateBatchExportActions(m_batchCopyFilesAction, m_batchSaveAction,
                                           hasSelection && !m_batchExportBusy);
    if (m_batchStitchAction) {
        m_batchStitchAction->setText(tr("Stitch images"));
        m_batchStitchAction->setToolTip(m_batchStitchAction->text());
        m_batchStitchAction->setEnabled(hasSelection);
    }
    if (m_batchPinAction) {
        const bool singleGroup = selectedGroupId().has_value();
        m_batchPinAction->setText(tr("Pin to screen"));
        m_batchPinAction->setToolTip(
            singleGroup
                ? m_batchPinAction->text()
                : tr("Select pinned windows from the same group to pin them to the screen"));
        m_batchPinAction->setEnabled(m_source && singleGroup);
    }
}

void PinnedWindowManagementPageWidget::updateSelectionBar() {
    const int count = static_cast<int>(m_selected.size());
    history_page::updateSelectionBar(
        {m_selectionBar, m_selectionLayout, m_selectionSummary, m_selectionActions, m_selectPage,
         m_deleteSelected, m_deselect, m_deleteSelectedConfirmation},
        m_selected, m_pageIds, true, m_entries->width(), tr("Selected %n item(s)", nullptr, count),
        tr("Delete %n selected item(s)?", nullptr, count));
    updateBatchActions();
}

void PinnedWindowManagementPageWidget::clearSelection() {
    m_selected.clear();
    updateEntrySelection();
    updateSelectionBar();
}

void PinnedWindowManagementPageWidget::selectCurrentPage() {
    for (const auto& id : std::as_const(m_pageIds)) {
        m_selected.insert(id);
    }
    updateEntrySelection();
    updateSelectionBar();
}

void PinnedWindowManagementPageWidget::handleEntrySelectionChanged(const QString& id,
                                                                   bool selected) {
    if (selected)
        m_selected.insert(id);
    else
        m_selected.remove(id);
    updateSelectionBar();
}

void PinnedWindowManagementPageWidget::updateEntrySelection() {
    if (m_viewMode == HistoryViewMode::Grid) {
        m_entryGrid->setSelection(m_selected);
        return;
    }
    const auto& widgets = m_entryViewport->widgets();
    for (auto it = widgets.cbegin(); it != widgets.cend(); ++it) {
        auto* checkbox = static_cast<PinnedEntryCard*>(it.value())->selectionCheckbox();
        const QSignalBlocker blocker(checkbox);
        checkbox->setChecked(m_selected.contains(it.key()));
    }
}

void PinnedWindowManagementPageWidget::deleteSelected() {
    if (!m_source || m_selected.isEmpty()) {
        return;
    }
    QVector<QString> ids;
    for (const auto& record : std::as_const(m_records)) {
        if (m_selected.contains(record.id)) {
            ids.push_back(record.id);
        }
    }
    if (!ids.isEmpty()) {
        m_source->removeRecords(ids);
        clearSelection();
    }
}

void PinnedWindowManagementPageWidget::requestDeleteAll() {
    if (!m_source) {
        return;
    }
    QVector<QString> ids;
    ids.reserve(m_records.size());
    for (const auto& record : std::as_const(m_records)) {
        ids.push_back(record.id);
    }
    if (!ids.isEmpty()) {
        m_source->removeRecords(ids);
    }
}

void PinnedWindowManagementPageWidget::retranslateUi() {
    m_title->setText(tr("Pin to screen management"));
    history_page::configureViewSwitch(m_viewSwitch, m_viewMode);
    m_sourceFilter->setPlaceholder(tr("All sources"));
    m_sourceFilter->setAccessibleName(tr("Source"));
    const auto selectedSources = m_sourceFilter->currentValues();
    QVector<adqt::widgets::AdSelect::Option> options;
    for (int index = 0;
         index <= static_cast<int>(storage::PinnedWindowCreationSource::SelectedFiles); ++index) {
        options.push_back(
            {index, sourceLabel(static_cast<storage::PinnedWindowCreationSource>(index))});
    }
    {
        const QSignalBlocker blocker(m_sourceFilter);
        m_sourceFilter->setOptions(options);
        m_sourceFilter->setCurrentValues(selectedSources);
    }
    m_dates->setAccessibleName(tr("Date"));
    m_dates->setRangePlaceholders(tr("Start date"), tr("End date"));
    m_selectionBar->setAccessibleDescription(tr("Bulk actions for selected pinned windows"));
    m_deleteSelected->setText(tr("Delete"));
    m_deleteSelected->setToolTip(tr("Delete selected pinned windows"));
    m_deleteSelected->setAccessibleName(tr("Delete selected pinned windows"));
    m_batchActionsButton->setText(tr("Batch actions"));
    m_batchActionsButton->setToolTip(tr("Batch actions"));
    m_batchActionsButton->setAccessibleName(tr("Batch actions"));
    updateBatchActions();
    m_selectPage->setText(tr("Select all"));
    m_selectPage->setToolTip(tr("Select all entries on this page"));
    m_selectPage->setAccessibleName(tr("Select all entries on this page"));
    m_deselect->setText(tr("Deselect all"));
    m_deselect->setToolTip(tr("Deselect all pinned windows"));
    m_deselect->setAccessibleName(tr("Deselect all pinned windows"));
    m_deleteAll->setToolTip(tr("Delete all pinned windows"));
    m_deleteAll->setAccessibleName(tr("Delete all pinned windows"));
    m_refresh->setToolTip(tr("Refresh pinned windows"));
    m_refresh->setAccessibleName(tr("Refresh pinned windows"));
    for (auto* confirmation : {m_deleteAllConfirmation, m_deleteSelectedConfirmation}) {
        confirmation->setInformativeText(
            tr("Saved records and their open windows will be removed"));
        confirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Ok, tr("Delete"));
        confirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Cancel,
                                    tr("Cancel"));
    }
    m_deleteAllConfirmation->setText(tr("Delete all pinned windows?"));
    updateEntryDeletePrompt();
    updateHeader();
}

void PinnedWindowManagementPageWidget::applyTheme(const styles::ThemeColorScheme& scheme) {
    m_scheme = scheme;
    m_entryGrid->applyTheme(scheme);
    m_backgroundOpacity = styles::mainWindowBackgroundOpacity(this);
    history_page::applyTextTheme(
        {m_title, m_count, m_selectionSummary, m_emptyTitle, m_emptyDescription}, scheme);
    static_cast<HistorySelectionBar*>(m_selectionPanel)->applyTheme(scheme);
    m_emptyIcon->setPixmap(snow_shot::presentation::components::renderEmptyStateIcon(
        scheme, m_emptyIcon->size(), m_emptyIcon->devicePixelRatioF()));
    for (auto* widget : m_entryViewport->widgets()) {
        if (auto* row = dynamic_cast<HistoryEntryCard*>(widget))
            row->applyTheme(scheme);
    }
    if (m_viewMode == HistoryViewMode::Grid && isVisible()) {
        rebuildPreview();
        rebuildPage();
    }
    updateSelectionBar();
}

void PinnedWindowManagementPageWidget::updateSkinBackgrounds() {
    const qreal opacity = styles::mainWindowBackgroundOpacity(this);
    if (m_backgroundOpacity == opacity) {
        return;
    }
    m_backgroundOpacity = opacity;
    m_entryGrid->applyTheme(m_scheme);
    for (auto* widget : m_entryViewport->widgets()) {
        if (auto* row = dynamic_cast<HistoryEntryCard*>(widget))
            row->updateBackgroundStyle();
    }
    m_selectionPanel->update();
}

void PinnedWindowManagementPageWidget::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        retranslateUi();
        rebuildPreview();
        rebuildPage();
    }
}

void PinnedWindowManagementPageWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (m_dirty)
        refresh();
}

void PinnedWindowManagementPageWidget::hideEvent(QHideEvent* event) {
    if (m_gridDeleteConfirmation)
        m_gridDeleteConfirmation->reject();
    if (m_previewViewer->isVisible())
        m_previewViewer->close();
    QWidget::hideEvent(event);
}

bool PinnedWindowManagementPageWidget::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_entries && event->type() == QEvent::Resize) {
        updateSelectionBar();
    }
    return QWidget::eventFilter(watched, event);
}
