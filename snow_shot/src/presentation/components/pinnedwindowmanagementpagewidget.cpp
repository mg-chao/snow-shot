#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_draw_engine_qt/snow_canvas_image.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/presentation/components/pinnedwindowmanagementpagewidget.h"

#include "snow_shot/presentation/components/historyselectionbar.h"
#include "snow_shot/presentation/components/actionpopupmenu.h"
#include "snow_shot/platform/filemanager.h"
#include "snow_shot/presentation/components/historypagecommon.h"
#include "snow_shot/presentation/components/historyentrycard.h"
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
#include "widgets/pagination.h"
#include "widgets/popconfirm.h"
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
using snow_shot::presentation::components::HistoryEntryCard;

class PinnedEntryCard final : public HistoryEntryCard {
  public:
    using HistoryEntryCard::HistoryEntryCard;
    adqt::widgets::AdImage* preview = nullptr;
    adqt::widgets::AdButton* showButton = nullptr;
    adqt::widgets::AdButton* removeButton = nullptr;
    adqt::widgets::AdButton* moreButton = nullptr;
};

bool pinnedRowPreviewFailed(const HistoryEntryCard* row) {
    const auto* preview = row ? static_cast<const PinnedEntryCard*>(row)->preview : nullptr;
    return preview && preview->loadFailed();
}

QImage loadPinnedImage(storage::PinnedWindowRepository* repository, const QString& id,
                       const PinnedColorSwatchStyle& swatchStyle) {
    const auto record = repository->loadRecord(id);
    if (!record) {
        return {};
    }
    if (record->sourceKind == storage::PinnedWindowSourceKind::ClipboardText) {
        ScreenshotClipboardOriginalContent content;
        content.html = record->originalHtml;
        content.text = record->originalText;
        content.textStyle = record->textStyle;
        content.textFormat = record->textFormat;
        const auto rendered = ScreenshotClipboardContentReader::renderOriginalText(
            content, record->firstCreationTextDpi, {}, {}, swatchStyle);
        if (rendered) {
            return rendered->image;
        }
    }
    return record->image;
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
    const auto source = repository->loadThumbnailSource(id, targetSize, cancelled);
    if (!source) {
        return {};
    }
    if (source->sourceKind == storage::PinnedWindowSourceKind::ClipboardText) {
        ScreenshotClipboardOriginalContent content;
        content.html = source->originalHtml;
        content.text = source->originalText;
        content.textStyle = source->textStyle;
        content.textFormat = source->textFormat;
        QSize naturalSize;
        const auto rendered = ScreenshotClipboardContentReader::renderOriginalTextThumbnail(
            content, source->firstCreationTextDpi, targetSize, &naturalSize, cancelled,
            swatchStyle);
        return {rendered ? rendered->image : QImage{}, naturalSize};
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
                this, [this] {
                    cancelPreviews();
                    m_previewCache.clear();
                    emit changed();
                });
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

    void requestFullImage(const QString& id, quint64 requestId) override {
        auto& applicationStorage = storage::ApplicationStorage::instance();
        if (!applicationStorage.isInitialized()) {
            emit fullImageReady(id, requestId, {});
            return;
        }
        auto* repository = &applicationStorage.pinnedWindows();
        const auto alive = m_alive;
        auto* receiver = this;
        applicationStorage.pinnedFullImagePool().start(
            snow_shot::runtime::trackRuntimeWork([alive, receiver, repository, id, requestId,
                                                  swatchStyle = capturePinnedColorSwatchStyle()]() {
                snow_shot::platform::applyApplicationQoSToCurrentThread();
                if (!alive->load()) {
                    return;
                }
                const QImage image = loadPinnedImage(repository, id, swatchStyle);
                if (!alive->load()) {
                    return;
                }
                QMetaObject::invokeMethod(
                    &storage::ApplicationStorage::instance(),
                    snow_shot::runtime::trackRuntimeWork([alive, receiver, id, requestId, image]() {
                        if (alive->load()) {
                            emit receiver->fullImageReady(id, requestId, image);
                        }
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
                            m_source->requestFullImage(m_id, m_requestId);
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
        if (!isFinished() && m_source && !m_targetSize.isEmpty())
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

PinnedWindowManagementPageWidget::PinnedWindowManagementPageWidget(QWidget* parent)
    : PinnedWindowManagementPageWidget(nullptr, parent) {}

PinnedWindowManagementPageWidget::PinnedWindowManagementPageWidget(
    PinnedWindowManagementDataSource* source, QWidget* parent)
    : QWidget(parent), m_source(source != nullptr ? source : new ApplicationPinnedDataSource(this)),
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
    m_count = new QLabel(titleGroup);
    m_count->setObjectName(QStringLiteral("pinnedManagementCountLabel"));
    titleLayout->addWidget(m_title);
    titleLayout->addWidget(m_count);

    auto* headerActions = new QWidget(content);
    auto* headerActionsLayout = new QHBoxLayout(headerActions);
    headerActionsLayout->setContentsMargins(0, 0, 0, 0);
    headerActionsLayout->setSpacing(metric.marginXS);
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
    m_entryLayout = new QVBoxLayout(m_entries);
    m_entryLayout->setContentsMargins(0, 0, 0, 0);
    m_entryLayout->setSpacing(metric.marginSM);
    m_entryViewport = new presentation::components::HistoryEntryViewport(
        container->scrollArea(), m_entries, m_entryLayout, [this] { rebuildEntries(); }, this);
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

    connect(m_refresh, &QAbstractButton::clicked, this, &PinnedWindowManagementPageWidget::refresh);
    connect(m_deleteAllConfirmation, &adqt::widgets::AdPopconfirm::accepted, this,
            &PinnedWindowManagementPageWidget::requestDeleteAll);
    connect(m_deleteSelectedConfirmation, &adqt::widgets::AdPopconfirm::accepted, this,
            &PinnedWindowManagementPageWidget::deleteSelected);
    connect(m_entryDeleteConfirmation, &adqt::widgets::AdPopconfirm::accepted, this, [this]() {
        const QString id = std::exchange(m_pendingEntryDeleteId, {});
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
            rebuildEntries();
        }
    });
    connect(m_pagination, &adqt::widgets::AdPagination::pageSizeChanged, this,
            [this](int pageSize) {
                storage::InterfaceSettings().setPinnedWindowManagementPageSize(pageSize);
                if (!m_updatingPagination) {
                    m_entryViewport->resetScroll();
                    rebuildEntries();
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
            [this]() { applyTheme(styles::ThemeManager::instance().themeColorScheme()); });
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

void PinnedWindowManagementPageWidget::refresh() {
    if (!m_source) {
        return;
    }
    m_dirty = false;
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
    m_filteredRecords.clear();
    const auto filter = history_page::currentFilter(m_sourceFilter, m_dates);
    for (const auto& record : std::as_const(m_records)) {
        if (!filter.matches(static_cast<int>(record.creationSource), record.activityUtc())) {
            continue;
        }
        m_filteredRecords.push_back(record);
    }
    history_page::updatePagination(m_pagination, static_cast<int>(m_filteredRecords.size()),
                                   resetPage, m_updatingPagination);
    updateHeader();
    rebuildPreview();
    rebuildEntries();
}

void PinnedWindowManagementPageWidget::rebuildPreview() {
    const QString altText = tr("Pinned window image");
    bool itemsChanged =
        m_previewAltText != altText || m_previewRows.size() != m_filteredRecords.size();
    if (!itemsChanged) {
        for (int index = 0; index < m_filteredRecords.size(); ++index) {
            if (m_previewRows.value(m_filteredRecords[index].id, -1) != index) {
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
    m_previewRows.clear();
    for (int index = 0; index < m_filteredRecords.size(); ++index)
        m_previewRows.insert(m_filteredRecords[index].id, index);
    m_previewModel->reset(static_cast<int>(m_filteredRecords.size()),
                          [records = m_filteredRecords, altText](int row) {
                              QUrl source;
                              source.setScheme(QStringLiteral("pinned"));
                              source.setPath(records[row].id);
                              return adqt::widgets::AdImageItem{source, altText};
                          });
}

void PinnedWindowManagementPageWidget::rebuildEntries() {
    const auto [first, last] =
        history_page::pageRange(m_pagination, static_cast<int>(m_filteredRecords.size()));
    m_pageIds.clear();
    for (int index = first; index < last; ++index)
        m_pageIds.push_back(m_filteredRecords[index].id);
    int focusedRow = -1;
    for (auto it = m_entryRows.cbegin(); it != m_entryRows.cend(); ++it)
        if (it.value() && it.value()->isAncestorOf(QApplication::focusWidget()))
            focusedRow = static_cast<int>(m_pageIds.indexOf(it.key()));
    const auto wantedRows = m_entryViewport->wantedRows(last - first, focusedRow);
    QSet<QString> retainedIds;
    QVector<QString> nextPageIds;
    for (int row : wantedRows) {
        const QString& id = m_filteredRecords[first + row].id;
        retainedIds.insert(id);
        nextPageIds.push_back(id);
    }
    bool layoutChanged = nextPageIds != m_visibleIds || m_entryLayout->count() == 0;
    for (const QString& id : std::as_const(nextPageIds)) {
        const auto revision = m_source ? m_source->previewRevision(id) : std::nullopt;
        if (m_entryRows.value(id).isNull() || !revision ||
            m_entryPreviewRevisions.value(id) != *revision ||
            pinnedRowPreviewFailed(m_entryRows.value(id))) {
            layoutChanged = true;
        }
    }
    if (layoutChanged && !m_pendingEntryDeleteId.isEmpty() &&
        !retainedIds.contains(m_pendingEntryDeleteId)) {
        m_entryDeleteConfirmation->hide();
        m_entryDeleteConfirmation->setSourceWidget(nullptr);
        m_pendingEntryDeleteId.clear();
    }
    if (layoutChanged) {
        while (auto* item = m_entryLayout->takeAt(0)) {
            QWidget* widget = item->widget();
            if (widget == m_emptyIcon || widget == m_emptyTitle || widget == m_emptyDescription)
                widget->hide();
            delete item;
        }
        for (auto it = m_entryRows.begin(); it != m_entryRows.end();) {
            if (!retainedIds.contains(it.key()) || it.value().isNull()) {
                delete it.value();
                m_entryPreviewRevisions.remove(it.key());
                it = m_entryRows.erase(it);
            } else {
                ++it;
            }
        }
    }
    m_visibleIds = std::move(nextPageIds);
    QHash<QString, QString> groups;
    if (m_source) {
        for (const auto& group : m_source->groups()) {
            groups.insert(group.id,
                          group.id == QStringLiteral("default") ? tr("Default") : group.name);
        }
    }

    QMap<int, QWidget*> rows;
    for (int rowIndex : wantedRows) {
        const int index = first + rowIndex;
        const auto record = m_filteredRecords[index];
        const auto previewRevision = m_source ? m_source->previewRevision(record.id) : std::nullopt;
        auto* row = static_cast<PinnedEntryCard*>(m_entryRows.value(record.id).data());
        if (row != nullptr &&
            (!previewRevision || m_entryPreviewRevisions.value(record.id) != *previewRevision ||
             pinnedRowPreviewFailed(row))) {
            if (m_pendingEntryDeleteId == record.id) {
                m_entryDeleteConfirmation->hide();
                m_entryDeleteConfirmation->setSourceWidget(nullptr);
                m_pendingEntryDeleteId.clear();
            }
            delete row;
            m_entryRows.remove(record.id);
            m_entryPreviewRevisions.remove(record.id);
            row = nullptr;
        }
        if (row == nullptr) {
            row = new PinnedEntryCard(m_entries);
            row->setObjectName(QStringLiteral("pinnedManagementRecord"));
            row->setProperty("recordId", record.id);
            auto* details = row->detailsWidget();
            auto* checkbox = row->selectionCheckbox();
            checkbox->setText(record.activityUtc().toLocalTime().toString(
                QStringLiteral("yyyy-MM-dd  HH:mm:ss")));
            checkbox->setObjectName(QStringLiteral("pinnedManagementEntrySelection"));
            checkbox->setChecked(m_selected.contains(record.id));
            checkbox->setAccessibleName(tr("Select record"));
            auto* source = row->sourceLabel();
            source->setText(sourceLabel(record.creationSource));
            source->setObjectName(QStringLiteral("pinnedManagementSourceBadge"));
            auto* group = row->summaryLabel();
            group->setText(tr("Group: %1").arg(groups.value(record.groupId, tr("Default"))));
            group->setObjectName(QStringLiteral("pinnedManagementGroup"));
            auto* status = row->metadataLabel();
            status->setText(record.ignored  ? tr("Closed")
                            : record.hidden ? tr("Hidden")
                                            : tr("Not closed"));
            status->setObjectName(QStringLiteral("pinnedManagementStatus"));
            auto* show = new adqt::widgets::AdButton(details);
            row->showButton = show;
            show->setObjectName(QStringLiteral("pinnedManagementEntryShow"));
            show->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
            show->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
            show->setText(record.ignored ? tr("Restore") : tr("Show"));
            row->addAction(show);
            auto* remove = new adqt::widgets::AdButton(details);
            row->removeButton = remove;
            remove->setObjectName(QStringLiteral("pinnedManagementEntryDelete"));
            remove->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
            remove->setAccentRole(adqt::widgets::AdButton::AccentRole::Danger);
            remove->setText(tr("Delete"));
            row->addAction(remove);
            auto* more = new adqt::widgets::AdButton(details);
            row->moreButton = more;
            more->setObjectName(QStringLiteral("pinnedManagementEntryMore"));
            more->setButtonStyle(adqt::widgets::AdButton::ButtonStyle::Text);
            more->setAccentRole(adqt::widgets::AdButton::AccentRole::Primary);
            more->setIconRef(outlined_icons::Ellipsis());
            row->addAction(more);
            new presentation::ActionPopupMenu(
                more,
                [this, row, id = record.id] {
                    auto* menu = new adqt::widgets::AdContextMenu(row);
                    menu->setObjectName(QStringLiteral("pinnedManagementEntryMoreMenu"));
                    auto* stitch =
                        menu->addItem(tr("Stitch images"),
                                      presentation::icons::custom::outlined::ImageStitching());
                    stitch->setObjectName(QStringLiteral("pinnedManagementEntryStitch"));
                    stitch->setToolTip(tr("Stitch images"));
                    const QString splitLabel = tr("Image splitting");
                    auto* split = menu->addItem(
                        splitLabel, presentation::icons::custom::outlined::ImageSplitting());
                    split->setObjectName(QStringLiteral("pinnedManagementEntrySplit"));
                    split->setToolTip(splitLabel);
                    auto* imageEditing = menu->addItem(
                        tr("Image editing"), presentation::icons::custom::outlined::ImageEditing());
                    imageEditing->setObjectName(
                        QStringLiteral("pinnedManagementEntryImageEditing"));
                    imageEditing->setToolTip(imageEditing->text());
                    connect(imageEditing, &QAction::triggered, row,
                            [this, id] { emit imageEditingRequested(id); });
                    auto* imageCompression =
                        menu->addItem(tr("Image compression"),
                                      presentation::icons::custom::outlined::ImageCompression());
                    imageCompression->setObjectName(
                        QStringLiteral("pinnedManagementEntryImageCompression"));
                    imageCompression->setToolTip(imageCompression->text());
                    connect(imageCompression, &QAction::triggered, row,
                            [this, id] { emit imageCompressionRequested(id); });
                    auto* copyImagePath = menu->addItem(history_page::copyImagePathActionText(),
                                                        outlined_icons::Copy());
                    copyImagePath->setObjectName(
                        QStringLiteral("pinnedManagementEntryCopyImagePath"));
                    copyImagePath->setToolTip(copyImagePath->text());
                    copyImagePath->setEnabled(!row->property("pending").toBool());
                    connect(copyImagePath, &QAction::triggered, row, [this, id] {
                        const auto path = m_source ? m_source->imagePath(id) : std::nullopt;
                        history_page::copyImagePath(path.value_or(QString()), this);
                    });
                    const QString revealLabel = history_page::revealActionText();
                    auto* reveal = menu->addItem(
                        revealLabel, presentation::icons::custom::outlined::RevealInFolder());
                    reveal->setObjectName(QStringLiteral("pinnedManagementEntryReveal"));
                    reveal->setToolTip(revealLabel);
                    reveal->setEnabled(!row->property("pending").toBool());
                    connect(reveal, &QAction::triggered, row, [this, id] {
                        if (!m_source || !m_source->revealRecord(id))
                            history_page::showRevealFailure(this);
                    });
                    connect(stitch, &QAction::triggered, row,
                            [this, id] { emit stitchImagesRequested({id}); });
                    connect(split, &QAction::triggered, row,
                            [this, id] { emit splitRequested(id); });
                    return menu;
                },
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
            QUrl imageSource;
            imageSource.setScheme(QStringLiteral("pinned"));
            imageSource.setPath(record.id);
            row->setDragImage(m_previewViewer->imageLoader(), imageSource);
            connect(row, &HistoryEntryCard::imageDragRequested, this,
                    &PinnedWindowManagementPageWidget::imageDragRequested);
            const QString altText = tr("Pinned window image");
            preview->setViewer(m_previewViewer);
            preview->setImageLoader(m_previewViewer->imageLoader());
            preview->setAltText(altText);
            preview->setSource(imageSource);
            connect(remove, &QAbstractButton::clicked, this, [this, remove, id = record.id]() {
                m_entryDeleteConfirmation->hide();
                m_pendingEntryDeleteId = id;
                m_entryDeleteConfirmation->setSourceWidget(remove);
                m_entryDeleteConfirmation->show();
            });
            connect(show, &QAbstractButton::clicked, this, [this, id = record.id]() {
                if (m_source)
                    m_source->showRecord(id);
            });
            connect(checkbox, &QAbstractButton::toggled, this,
                    [this, id = record.id](bool selected) {
                        if (selected)
                            m_selected.insert(id);
                        else
                            m_selected.remove(id);
                        updateSelectionBar();
                    });
            m_entryRows.insert(record.id, row);
            row->applyTheme(m_scheme);
            if (previewRevision)
                m_entryPreviewRevisions.insert(record.id, *previewRevision);
        }
        auto* checkbox = row->selectionCheckbox();
        checkbox->setText(
            record.activityUtc().toLocalTime().toString(QStringLiteral("yyyy-MM-dd  HH:mm:ss")));
        checkbox->setAccessibleName(tr("Select record"));
        {
            const QSignalBlocker blocker(checkbox);
            checkbox->setChecked(m_selected.contains(record.id));
        }
        row->sourceLabel()->setText(sourceLabel(record.creationSource));
        row->summaryLabel()->setText(
            tr("Group: %1").arg(groups.value(record.groupId, tr("Default"))));
        row->metadataLabel()->setText(record.ignored  ? tr("Closed")
                                      : record.hidden ? tr("Hidden")
                                                      : tr("Not closed"));
        row->showButton->setText(record.ignored ? tr("Restore") : tr("Show"));
        auto* more = row->moreButton;
        more->setText(tr("More"));
        more->setToolTip(tr("More actions"));
        more->setAccessibleName(tr("More actions"));
        row->setProperty("pending", record.pending);
        for (auto* copyImagePath :
             row->findChildren<QAction*>(QStringLiteral("pinnedManagementEntryCopyImagePath"))) {
            copyImagePath->setText(history_page::copyImagePathActionText());
            copyImagePath->setToolTip(copyImagePath->text());
            copyImagePath->setEnabled(!record.pending);
        }
        for (auto* reveal :
             row->findChildren<QAction*>(QStringLiteral("pinnedManagementEntryReveal"))) {
            reveal->setText(history_page::revealActionText());
            reveal->setToolTip(reveal->text());
            reveal->setEnabled(!record.pending);
        }
        for (auto* stitch :
             row->findChildren<QAction*>(QStringLiteral("pinnedManagementEntryStitch"))) {
            stitch->setText(tr("Stitch images"));
            stitch->setToolTip(tr("Stitch images"));
        }
        for (auto* action :
             row->findChildren<QAction*>(QStringLiteral("pinnedManagementEntryImageEditing"))) {
            action->setText(tr("Image editing"));
            action->setToolTip(action->text());
        }
        for (auto* action :
             row->findChildren<QAction*>(QStringLiteral("pinnedManagementEntryImageCompression"))) {
            action->setText(tr("Image compression"));
            action->setToolTip(action->text());
        }
        for (auto* split :
             row->findChildren<QAction*>(QStringLiteral("pinnedManagementEntrySplit"))) {
            const QString label = tr("Image splitting");
            split->setText(label);
            split->setToolTip(label);
        }
        row->removeButton->setText(tr("Delete"));
        const QString altText = tr("Pinned window image");
        row->preview->setAltText(altText);
        row->preview->setPreviewRow(m_previewRows.value(record.id));
        rows.insert(rowIndex, row);
    }

    if (m_pageIds.isEmpty()) {
        m_entryViewport->clear();
        m_emptyTitle->setText(m_records.isEmpty() ? tr("No pinned windows")
                                                  : tr("No matching pinned windows"));
        m_emptyDescription->setText(
            m_records.isEmpty() ? tr("Pinned images and text will appear here")
                                : tr("Change the source or date range to see more pinned windows"));
        if (layoutChanged) {
            m_entryLayout->addSpacing(48);
            m_entryLayout->addStretch(1);
            m_entryLayout->addWidget(m_emptyIcon, 0, Qt::AlignHCenter);
            m_entryLayout->addSpacing(18);
            m_entryLayout->addWidget(m_emptyTitle);
            m_entryLayout->addSpacing(8);
            m_entryLayout->addWidget(m_emptyDescription);
            m_entryLayout->addStretch(1);
            m_entryLayout->addSpacing(48);
        }
    } else {
        m_emptyIcon->hide();
        m_emptyTitle->hide();
        m_emptyDescription->hide();
        m_entryViewport->setRows(last - first, rows);
    }
    updateSelectionBar();
}

void PinnedWindowManagementPageWidget::updateHeader() {
    m_count->setText(tr("%n pinned window(s)", nullptr, static_cast<int>(m_records.size())));
    m_deleteAll->setEnabled(!m_records.isEmpty());
    m_deleteAllConfirmation->setEnabled(!m_records.isEmpty());
    updateSelectionBar();
}

QStringList PinnedWindowManagementPageWidget::selectedRecordIds() const {
    QStringList selected;
    for (const auto& record : m_records)
        if (m_selected.contains(record.id))
            selected.append(record.id);
    return selected;
}

std::optional<QString> PinnedWindowManagementPageWidget::selectedGroupId() const {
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
    for (auto* checkbox : m_entries->findChildren<adqt::widgets::AdCheckbox*>()) {
        const QSignalBlocker blocker(checkbox);
        checkbox->setChecked(false);
    }
    updateSelectionBar();
}

void PinnedWindowManagementPageWidget::selectCurrentPage() {
    for (const auto& id : std::as_const(m_pageIds)) {
        m_selected.insert(id);
    }
    for (auto* checkbox : m_entries->findChildren<adqt::widgets::AdCheckbox*>()) {
        const QSignalBlocker blocker(checkbox);
        checkbox->setChecked(true);
    }
    updateSelectionBar();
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
    m_entryDeleteConfirmation->setText(tr("Delete this pinned window?"));
    m_entryDeleteConfirmation->setInformativeText(
        tr("The saved record and its open window will be removed"));
    m_entryDeleteConfirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Ok,
                                             tr("Delete"));
    m_entryDeleteConfirmation->setButtonText(adqt::widgets::AdPopconfirm::StandardButton::Cancel,
                                             tr("Cancel"));
    updateHeader();
}

void PinnedWindowManagementPageWidget::applyTheme(const styles::ThemeColorScheme& scheme) {
    m_scheme = scheme;
    m_backgroundOpacity = styles::mainWindowBackgroundOpacity(this);
    history_page::applyTextTheme(
        {m_title, m_count, m_selectionSummary, m_emptyTitle, m_emptyDescription}, scheme);
    static_cast<HistorySelectionBar*>(m_selectionPanel)->applyTheme(scheme);
    m_emptyIcon->setPixmap(snow_shot::presentation::components::renderEmptyStateIcon(
        scheme, m_emptyIcon->size(), m_emptyIcon->devicePixelRatioF()));
    for (const auto& row : std::as_const(m_entryRows)) {
        if (row)
            row->applyTheme(scheme);
    }
    updateSelectionBar();
}

void PinnedWindowManagementPageWidget::updateSkinBackgrounds() {
    const qreal opacity = styles::mainWindowBackgroundOpacity(this);
    if (m_backgroundOpacity == opacity) {
        return;
    }
    m_backgroundOpacity = opacity;
    for (const auto& row : std::as_const(m_entryRows)) {
        if (row)
            row->updateBackgroundStyle();
    }
    m_selectionPanel->update();
}

void PinnedWindowManagementPageWidget::changeEvent(QEvent* event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::LanguageChange) {
        retranslateUi();
        rebuildPreview();
        rebuildEntries();
    }
}

void PinnedWindowManagementPageWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (m_dirty)
        refresh();
}

void PinnedWindowManagementPageWidget::hideEvent(QHideEvent* event) {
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
