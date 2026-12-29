#include "snow_draw_qt/snow_canvas_image.h"
#include "snow_shot/platform/applicationqos.h"
#include "snow_shot/runtime/runtimeactivitytracker.h"
#include "snow_shot/presentation/screenshotocrrecognitionservice.h"
#include "screenshotocrlinegeometry.h"
#include "screenshotocrtransport.h"

#include "snow_shot/presentation/screenshotocrpresentation.h"
#include "snow_shot/presentation/screenshotocrvisuals.h"
#include "snow_shot/diagnostics/diagnostics.h"

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonObject>
#include <QMetaObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QPointer>
#include <QRunnable>
#include <QThreadPool>
#include <QThread>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <memory>
#include <deque>
#include <optional>
#include <utility>
#include <vector>

namespace {
using namespace snow_shot::ocr::protocol;

QString assetFailureCode(ScreenshotOcrAssetFailure::Cause cause) {
    using Cause = ScreenshotOcrAssetFailure::Cause;
    switch (cause) {
    case Cause::Manifest:
        return QStringLiteral("manifest_invalid");
    case Cause::StoreRuntime:
        return QStringLiteral("store_runtime_invalid");
    case Cause::BundledRuntime:
        return QStringLiteral("bundled_runtime_invalid");
    case Cause::IncompatibleModel:
        return QStringLiteral("ocr_model_requires_new_runtime");
    case Cause::MissingCacheRoot:
        return QStringLiteral("missing_cache_root");
    case Cause::InvalidProxy:
        return QStringLiteral("invalid_proxy");
    case Cause::LocalMiss:
        return QStringLiteral("local_miss");
    case Cause::Interrupted:
        return QStringLiteral("interrupted");
    case Cause::CacheAccess:
        return QStringLiteral("cache_access");
    case Cause::Acquisition:
        return QStringLiteral("acquisition");
    }
    Q_UNREACHABLE();
}

void renderFilteredImage(QImage source, const QRectF& canvasRect,
                         const std::shared_ptr<ScreenshotOcrPresentation>& presentation,
                         const QColor& backgroundColor, SnowCanvasRegionFilterScratch* scratch,
                         ScreenshotOcrRecognitionResult& result) {
    if (source.isNull() || presentation == nullptr || !canvasRect.isValid() || canvasRect.isEmpty())
        return;
    if (source.devicePixelRatio() != 1.0 && !snowCanvasDetachImage(source))
        return;
    source.setDevicePixelRatio(1.0);
    auto background =
        renderScreenshotOcrBackground(source, canvasRect, *presentation, backgroundColor, scratch);
    if (result.presentation && !background.applyContrast(*result.presentation))
        return;
    result.filteredImage = std::move(background.image);
    result.filteredImageCanvasRect = background.canvasRect;
}
using snow_shot::ocr::ScreenshotOcrTransport;

} // namespace

class ScreenshotOcrRecognitionService::Impl final {
    friend class ScreenshotOcrRecognitionService;

  public:
    Impl(ScreenshotOcrRecognitionService* owner, const Options& options)
        : m_owner(owner),
          m_shutdownTimeoutMilliseconds(std::max(1, options.shutdownTimeoutMilliseconds)),
          m_retryTimeUnit(std::max(1, options.retryTimeUnitMilliseconds)),
          m_beforeLocalRender(options.beforeLocalRender), m_modelType(options.modelType),
          m_tryCachedFallbackAtStartup(options.tryCachedFallbackAtStartup),
          m_deferIdleDownload(options.tryCachedFallbackAtStartup) {
        m_configuration.modelType = options.modelType;
        m_configuration.textDetectionProcessing = options.textDetectionProcessing;
        m_configuration.hardwareAcceleration = options.hardwareAcceleration;
        m_queueClock.start();
        m_localPool->setMaxThreadCount(1);
        if (!options.processPath.trimmed().isEmpty() &&
            !options.detectorModelPath.trimmed().isEmpty() &&
            !options.recognizerModelPath.trimmed().isEmpty() &&
            !options.dictionaryPath.trimmed().isEmpty()) {
            m_assets.runtimeVersion = QString::fromLatin1(kRuntimeVersion);
            m_assets.modelType = options.modelType;
            m_assets.modelId = screenshotOcrModelTypeValue(options.modelType);
            m_assets.processPath = options.processPath;
            m_assets.runtimeDirectory = QFileInfo(options.processPath).absolutePath();
            m_assets.detectorModelPath = options.detectorModelPath;
            m_assets.recognizerModelPath = options.recognizerModelPath;
            m_assets.dictionaryPath = options.dictionaryPath;
            m_assetStatus = {ScreenshotOcrAssetPhase::ReadyCached, QStringLiteral("assets")};
        } else {
            const QString offlineRoot = options.offlineRoot.trimmed().isEmpty()
                                            ? QDir(QCoreApplication::applicationDirPath())
                                                  .filePath(QStringLiteral("assets/ocr"))
                                            : options.offlineRoot;
            m_modelAssetOptions = {offlineRoot, options.cacheRoot, options.proxyUrl,
                                   options.modelType};
            m_assetManager = std::make_unique<ScreenshotOcrAssets>(m_modelAssetOptions, owner);
            connect(m_assetManager.get(), &ScreenshotOcrAssets::statusChanged, owner,
                    [this](const ScreenshotOcrAssetStatus& status) {
                        if (!m_assetProbeOnly ||
                            status.phase == ScreenshotOcrAssetPhase::ReadyOffline ||
                            status.phase == ScreenshotOcrAssetPhase::ReadyCached)
                            m_assetStatus = status;
                    });
            connect(
                m_assetManager.get(), &ScreenshotOcrAssets::ready, owner,
                [this](const ScreenshotOcrResolvedAssets& assets) {
                    m_assetPreparing = false;
                    m_assetProbeOnly = false;
                    if (assets.modelType != m_modelType) {
                        if (!m_deferIdleDownload) {
                            // A local choice superseded the startup cache probe.
                            scheduleReconcile();
                            return;
                        }
                        if (!m_deferredModel) {
                            probeDeferredModel(m_modelType, false);
                        } else if (m_deferredModel == assets.modelType) {
                            m_deferredModel.reset();
                        }
                        auto configuration = m_configuration;
                        configuration.modelType = assets.modelType;
                        applyRuntimeConfiguration(configuration, &assets);
                        if (std::any_of(m_pending.cbegin(), m_pending.cend(), [](const auto& job) {
                                return !job->paragraph && !job->cancelled.load() &&
                                       job->request.priority ==
                                           ScreenshotOcrRequestPriority::Interactive;
                            })) {
                            prepareDeferredModelForUse();
                        }
                        return;
                    }
                    m_assets = assets;
                    m_lastAssetFailure.reset();
                    m_assetRetryCount = 0;
                    scheduleReconcile();
                });
            connect(m_assetManager.get(), &ScreenshotOcrAssets::failed, owner,
                    [this](const ScreenshotOcrAssetFailure& failure) {
                        m_assetPreparing = false;
                        if (std::exchange(m_assetProbeOnly, false)) {
                            scheduleReconcile();
                            return;
                        }
                        if (m_lastAssetFailure != failure) {
                            m_lastAssetFailure = failure;
                            auto reason = assetFailureCode(failure.cause);
                            if (!failure.detail.isEmpty())
                                reason += u' ' + failure.detail;
                            qWarning().noquote()
                                << "OCR asset preparation failed:" << reason
                                << "model:" << screenshotOcrModelTypeValue(m_modelType);
                        }
                        if (failure.retryAutomatically())
                            scheduleAssetRetry();
                        failPendingForAssetError(failure.cause);
                    });
        }
        if (!options.processPath.isEmpty() && !options.paragraphModelPath.isEmpty()) {
            m_paragraphAssets.runtimeVersion = QString::fromLatin1(kRuntimeVersion);
            m_paragraphAssets.modelId = QStringLiteral("line2para-1-2-956253e");
            m_paragraphAssets.processPath = options.processPath;
            m_paragraphAssets.runtimeDirectory = QFileInfo(options.processPath).absolutePath();
            m_paragraphAssets.paragraphModelPath = options.paragraphModelPath;
        } else {
            ScreenshotOcrAssets::Options paragraphOptions;
            paragraphOptions.offlineRoot = options.offlineRoot.isEmpty()
                                               ? QDir(QCoreApplication::applicationDirPath())
                                                     .filePath(QStringLiteral("assets/ocr"))
                                               : options.offlineRoot;
            paragraphOptions.cacheRoot = options.cacheRoot;
            paragraphOptions.proxyUrl = options.proxyUrl;
            paragraphOptions.paragraphGrouping = true;
            m_paragraphAssetManager =
                std::make_unique<ScreenshotOcrAssets>(paragraphOptions, owner);
            connect(m_paragraphAssetManager.get(), &ScreenshotOcrAssets::ready, owner,
                    [this](const ScreenshotOcrResolvedAssets& assets) {
                        m_paragraphPreparing = false;
                        m_paragraphAssets = assets;
                        scheduleReconcile();
                    });
            connect(m_paragraphAssetManager.get(), &ScreenshotOcrAssets::failed, owner,
                    [this](const ScreenshotOcrAssetFailure& failure) {
                        m_paragraphPreparing = false;
                        const auto pending = m_pending;
                        for (const auto& job : pending)
                            if (job->paragraph)
                                failJob(job, assetFailureText(failure.cause));
                    });
        }
    }

    bool storageBusy() const {
        return !m_jobs.isEmpty() || m_assetPreparing || m_paragraphPreparing ||
               m_deferredAssetPreparing;
    }
    ScreenshotOcrRuntimeConfiguration configuration() const {
        return m_configuration;
    }
    ~Impl() {
        shutdown();
    }

    RequestToken enqueue(RequestToken token, ScreenshotOcrRequest request, QObject* receiver,
                         Completion completion,
                         std::optional<ScreenshotOcrParagraphRequest> paragraph = {},
                         ParagraphCompletion paragraphCompletion = {}) {
        auto job = makeJob(token, std::move(request), receiver, std::move(completion));
        job->paragraph = std::move(paragraph);
        job->paragraphCompletion = std::move(paragraphCompletion);
        {
            if (m_stopping) {
                QObject::disconnect(job->receiverDestroyed);
                return 0;
            }
            if (m_jobs.size() >= kMaximumOutstandingRequests) {
                QObject::disconnect(job->receiverDestroyed);
                return 0;
            }
            qsizetype receiverRequests = 0;
            for (auto it = m_jobs.cbegin(); it != m_jobs.cend(); ++it) {
                if (it.value()->receiver == receiver) {
                    ++receiverRequests;
                }
            }
            if (receiverRequests >= kMaximumOutstandingRequestsPerReceiver) {
                QObject::disconnect(job->receiverDestroyed);
                return 0;
            }
            job->queuedAtMilliseconds = m_queueClock.elapsed();
            if (m_pending.empty() && !m_active)
                ++m_idleGeneration;
            m_jobs.insert(token, job);
            m_pending.push_back(job);
        }
        m_deliveryQueue.push_back(job);
        if (job->paragraph && job->paragraph->quads.size() < 2) {
            std::erase(m_pending, job);
            QTimer::singleShot(0, m_owner, [this, alive = m_alive, job] {
                if (!alive->load() || job->cancelled.load())
                    return;
                if (!job->paragraph->quads.isEmpty())
                    job->paragraphGroups = {{0}};
                deliver(job, {});
            });
            return token;
        }
        if (job->request.priority == ScreenshotOcrRequestPriority::Interactive)
            prepareForInteractiveUse(*job);
        if (m_sessionState == SessionState::Failed)
            m_sessionState = SessionState::Empty;
        if (!screenshotOcrImageWithinPixelLimit(job->imageSize)) {
            failJob(job, QCoreApplication::translate("ScreenshotOcrController",
                                                     "Text recognition failed"));
        } else {
            scheduleReconcile();
        }
        return token;
    }

    RequestToken render(RequestToken token, ScreenshotOcrRequest request, QObject* receiver,
                        Completion completion) {
        auto job = makeJob(token, std::move(request), receiver, std::move(completion));
        {
            if (m_stopping) {
                QObject::disconnect(job->receiverDestroyed);
                return 0;
            }
            if (m_jobs.size() >= kMaximumOutstandingRequests) {
                QObject::disconnect(job->receiverDestroyed);
                return 0;
            }
            qsizetype receiverRequests = 0;
            for (auto it = m_jobs.cbegin(); it != m_jobs.cend(); ++it) {
                if (it.value()->receiver == receiver) {
                    ++receiverRequests;
                }
            }
            if (receiverRequests >= kMaximumOutstandingRequestsPerReceiver) {
                QObject::disconnect(job->receiverDestroyed);
                return 0;
            }
            m_jobs.insert(token, job);
            job->localRendering = true;
            job->submittedAt = 0;
            job->completedAt = 0;
            ++m_localRenderingCount;
        }
        const QPointer<ScreenshotOcrRecognitionService> service(m_owner);
        const auto alive = m_alive;
        m_localPool->start(QRunnable::create([service, job, alive,
                                              beforeRender = m_beforeLocalRender]() {
            snow_shot::platform::applyApplicationQoSToCurrentThread();
            if (alive->load(std::memory_order_acquire) &&
                !job->cancelled.load(std::memory_order_acquire) && beforeRender)
                beforeRender();
            SnowCanvasRegionFilterScratch scratch;
            ScreenshotOcrRecognitionResult result;
            if (alive->load(std::memory_order_acquire) &&
                !job->cancelled.load(std::memory_order_acquire)) {
                auto& request = job->request;
                if (request.prepareVisualColors) {
                    const auto colors = request.colorSource.value_or(ScreenshotOcrColorSource{
                        request.image, request.canvasRect, request.presentation});
                    prepareScreenshotOcrTextColors(*colors.presentation, colors.image,
                                                   colors.canvasRect, &job->cancelled);
                    prepareScreenshotOcrFillColors(*colors.presentation, colors.image,
                                                   colors.canvasRect, request.backgroundFill,
                                                   &job->cancelled);
                    result.presentation = colors.presentation;
                    if (request.presentation != colors.presentation)
                        request.presentation->applyPreparedColors(*colors.presentation);
                }
                if (request.rendersBackground() && !job->cancelled.load(std::memory_order_acquire))
                    renderFilteredImage(std::move(request.image), request.canvasRect,
                                        request.presentation, request.backgroundColor, &scratch,
                                        result);
                if (request.rendersBackground() && result.filteredImage.isNull()) {
                    result.error = QCoreApplication::translate("ScreenshotOcrController",
                                                               "Text recognition failed");
                }
            }
            QMetaObject::invokeMethod(
                service,
                [service, job, alive, result = std::move(result)]() mutable {
                    if (alive->load(std::memory_order_acquire) && service != nullptr &&
                        service->m_impl != nullptr) {
                        service->m_impl->finishLocalJob(job, std::move(result));
                    }
                },
                Qt::QueuedConnection);
        }));
        return token;
    }

    void cancel(RequestToken token) {
        auto it = m_jobs.find(token);
        if (it == m_jobs.end() || it.value()->cancelled.exchange(true))
            return;
        const auto job = it.value();
        auto fields = jobFields(job);
        fields.insert(QStringLiteral("outcome"), QStringLiteral("cancelled"));
        fields.insert(QStringLiteral("stage"), m_active == job       ? QStringLiteral("worker")
                                               : job->localRendering ? QStringLiteral("render")
                                                                     : QStringLiteral("queue"));
        snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.ocr"),
                                         QStringLiteral("ocr.cancelled"), fields);
        std::erase(m_pending, job);
        if (m_staged == job) {
            sendFrame(makeFrame(kDiscardImage, token));
            m_staged.reset();
        }
        if (m_active == job) {
            sendFrame(makeFrame(kCancel, token));
            if (!m_configuration.residentProcess && !job->residentSubmission && m_pending.empty()) {
                m_processState = ProcessState::Stopping;
                clearActiveJob();
                stopTransport(ScreenshotOcrTransport::StopReason::Cancelled);
            }
        }
        QObject::disconnect(job->receiverDestroyed);
        if (!job->request.renderOnly) {
            job->result.emplace();
            drainCompletions();
        }
        if (m_active != job && !job->localRendering && m_transferring != job)
            m_jobs.remove(token);
        scheduleReconcile();
    }

    bool reprioritize(RequestToken token, ScreenshotOcrRequestPriority priority) {
        auto it = m_jobs.find(token);
        if (it == m_jobs.end() || it.value()->cancelled.load())
            return false;
        it.value()->request.priority = priority;
        if (priority == ScreenshotOcrRequestPriority::Interactive) {
            it.value()->request.retainProcessThroughCompletion = true;
            prepareForInteractiveUse(*it.value());
        }
        scheduleReconcile();
        return true;
    }

    bool setRendering(RequestToken token, ScreenshotOcrRendering rendering,
                      const QColor& backgroundColor, bool backgroundFill) {
        auto it = m_jobs.find(token);
        if (it == m_jobs.end() || it.value()->request.renderOnly || it.value()->localRendering ||
            it.value()->cancelled.load())
            return false;
        auto& request = it.value()->request;
        request.rendering = rendering;
        request.backgroundColor = request.rendersBackground() ? backgroundColor : QColor();
        request.backgroundFill = request.rendersBackground() && backgroundFill;
        return true;
    }

    void setProxyUrl(const QString& proxyUrl) {
        m_modelAssetOptions.proxyUrl = proxyUrl;
        if (m_paragraphAssetManager)
            m_paragraphAssetManager->setProxyUrl(proxyUrl);
        if (m_assetManager != nullptr)
            m_assetManager->setProxyUrl(proxyUrl);
        if (m_deferredAssetManager != nullptr)
            m_deferredAssetManager->setProxyUrl(proxyUrl);
        if (m_lastAssetFailure &&
            m_lastAssetFailure->cause == ScreenshotOcrAssetFailure::Cause::InvalidProxy) {
            m_lastAssetFailure.reset();
            scheduleReconcile();
        }
    }

    void setRuntimeConfiguration(ScreenshotOcrRuntimeConfiguration configuration,
                                 bool deferModelDownload = false) {
        if (m_deferIdleDownload != deferModelDownload) {
            m_deferIdleDownload = deferModelDownload;
            scheduleReconcile();
        }
        if (!deferModelDownload)
            m_tryCachedFallbackAtStartup = false;
        if (deferModelDownload && !screenshotOcrModelIsLanguageSpecific(configuration.modelType) &&
            configuration.modelType != m_modelType && m_assetManager) {
            if (m_deferredModel != configuration.modelType)
                probeDeferredModel(configuration.modelType);
            configuration.modelType = m_modelType;
        } else {
            m_deferredModel.reset();
        }
        applyRuntimeConfiguration(configuration);
    }

    void applyRuntimeConfiguration(const ScreenshotOcrRuntimeConfiguration& configuration,
                                   const ScreenshotOcrResolvedAssets* preparedAssets = nullptr) {
        if (m_configuration == configuration)
            return;
        const bool modelChanged = m_modelType != configuration.modelType;
        const bool accelerationChanged =
            !m_owner->m_accelerationSuspended &&
            m_configuration.hardwareAcceleration != configuration.hardwareAcceleration;
        const bool sessionChanged =
            modelChanged || accelerationChanged ||
            m_configuration.textDetectionProcessing != configuration.textDetectionProcessing;
        if (sessionChanged)
            ++m_configurationGeneration;
        if (m_configuration.modelHotStart &&
            (!configuration.modelHotStart || !configuration.residentProcess))
            m_invalidateWarmSession = true;
        if (modelChanged || (!m_configuration.residentProcess && configuration.residentProcess))
            m_lastAssetFailure.reset();
        m_configuration = configuration;
        if (accelerationChanged && processReady())
            configureAcceleration();
        m_modelType = configuration.modelType;
        if (modelChanged) {
            if (m_assetManager != nullptr) {
                m_assetPreparing = false;
                m_assetProbeOnly = false;
                m_assetProbeAttempted = false;
                m_assetManager->setModelType(m_modelType);
                if (preparedAssets != nullptr) {
                    m_assets = *preparedAssets;
                    m_assetStatus = {m_assets.offline ? ScreenshotOcrAssetPhase::ReadyOffline
                                                      : ScreenshotOcrAssetPhase::ReadyCached,
                                     QStringLiteral("assets")};
                }
            } else {
                m_assets.modelType = m_modelType;
                m_assets.modelId = screenshotOcrModelTypeValue(m_modelType);
            }
        }
        ++m_retryGeneration;
        m_retryPending = false;
        m_assetRetryCount = 0;
        if (m_sessionState == SessionState::Failed)
            m_sessionState = SessionState::Empty;
        scheduleReconcile();
    }

    int liveWorkerCount() const {
        return m_transport && !processStopping() && (m_active || !m_pending.empty()) ? 1 : 0;
    }

    qint64 processId() const {
        return m_transport != nullptr ? m_childPid : 0;
    }
    QString processPath() const {
        return m_transport != nullptr
                   ? (assetsReady() ? m_assets.processPath : m_paragraphAssets.processPath)
                   : QString();
    }

    bool modelFilesReady() const {
        return assetsReady();
    }
    ScreenshotOcrAssetStatus assetStatus() const {
        return m_assetStatus;
    }

  private:
    void probeDeferredModel(ScreenshotOcrModelType modelType, bool probeCache = true) {
        m_deferredModel = modelType;
        m_deferredDownloadStarted = false;
        if (!m_deferredAssetManager) {
            m_deferredAssetManager =
                std::make_unique<ScreenshotOcrAssets>(m_modelAssetOptions, m_owner);
            connect(m_deferredAssetManager.get(), &ScreenshotOcrAssets::statusChanged, m_owner,
                    [this](const ScreenshotOcrAssetStatus& status) {
                        m_deferredAssetPreparing =
                            status.phase == ScreenshotOcrAssetPhase::Verifying ||
                            status.phase == ScreenshotOcrAssetPhase::Downloading;
                    });
            connect(m_deferredAssetManager.get(), &ScreenshotOcrAssets::ready, m_owner,
                    [this](const ScreenshotOcrResolvedAssets& assets) {
                        if (m_stopping || m_deferredModel != assets.modelType)
                            return;
                        m_deferredModel.reset();
                        auto configuration = m_configuration;
                        configuration.modelType = assets.modelType;
                        applyRuntimeConfiguration(configuration, &assets);
                    });
            connect(m_deferredAssetManager.get(), &ScreenshotOcrAssets::failed, m_owner,
                    [this] { m_deferredDownloadStarted = false; });
        }
        m_deferredAssetManager->setModelType(modelType);
        if (probeCache)
            m_deferredAssetManager->prepare(false);
    }

    void prepareDeferredModelForUse() {
        if (!m_deferredModel || m_deferredDownloadStarted)
            return;
        if (assetsReady()) {
            // Continue servicing recognition with the current model while the newly selected
            // components use the ordinary downloader and become available for later requests.
            m_deferredDownloadStarted = true;
            m_deferredAssetManager->prepare();
        } else {
            auto configuration = m_configuration;
            configuration.modelType = *m_deferredModel;
            m_deferredModel.reset();
            applyRuntimeConfiguration(configuration);
        }
    }

    enum class ProcessState { Absent, Starting, Ready, Stopping };
    enum class SessionState { Empty, Preparing, Ready, Releasing, Failed };
    enum class BufferState { Empty, Attaching, Ready, Detaching };

    // The worker has one executor. A session operation and a request can have the same
    // numeric ID, so every backend report must match both the command and the ID.
    struct Execution {
        enum class Backend { Pending, Gpu, Cpu };
        quint16 command;
        quint64 id;
        Backend backend = Backend::Pending;

        bool acceptBackend(quint64 operation, const QByteArray& payload) {
            if (id != operation || payload.size() != 3 ||
                qFromLittleEndian<quint16>(payload.constData()) != command)
                return false;
            const auto target = payload.at(2);
            if (target == 1 && backend == Backend::Pending)
                backend = Backend::Gpu;
            else if (target == 0 && backend != Backend::Cpu)
                backend = Backend::Cpu;
            else
                return false;
            return true;
        }
    };

    struct Job {
        snow_shot::runtime::RuntimeActivityLease activity =
            snow_shot::runtime::RuntimeActivityTracker::shared().acquire();
        Job() {
            elapsed.start();
        }
        QElapsedTimer elapsed;
        RequestToken token = 0;
        ScreenshotOcrRequest request;
        QSize imageSize;
        QPointer<QObject> receiver;
        Completion completion;
        std::optional<ScreenshotOcrParagraphRequest> paragraph;
        ParagraphCompletion paragraphCompletion;
        QVector<QVector<int>> paragraphGroups;
        QMetaObject::Connection receiverDestroyed;
        std::atomic_bool cancelled{false};
        bool localRendering = false;
        bool processContinuationPending = false;
        qint64 submittedAt = -1;
        qint64 completedAt = -1;
        qint64 childPid = 0;
        qint64 queuedAtMilliseconds = 0;
        bool residentSubmission = false;
        std::optional<ScreenshotOcrRecognitionResult> result;
    };

    void prepareForInteractiveUse(const Job& job) {
        rearmResidency();
        if (!job.paragraph && !job.request.renderOnly &&
            screenshotOcrImageWithinPixelLimit(job.imageSize))
            prepareDeferredModelForUse();
    }

    std::shared_ptr<Job> makeJob(RequestToken token, ScreenshotOcrRequest request,
                                 QObject* receiver, Completion completion) {
        auto job = std::make_shared<Job>();
        job->token = token;
        job->imageSize = request.image.size();
        job->request = std::move(request);
        job->receiver = receiver;
        job->completion = std::move(completion);
        QPointer<ScreenshotOcrRecognitionService> service(m_owner);
        job->receiverDestroyed =
            QObject::connect(receiver, &QObject::destroyed, m_owner, [service, token]() {
                if (service != nullptr)
                    service->cancel(token);
            });
        return job;
    }

    bool ensureProcess() {
        if ((!assetsReady() && !m_paragraphAssets.valid()) || m_stopping)
            return false;
        if (m_transport != nullptr)
            return !processStopping();
        if (m_pending.empty() && !residentEffective())
            return true;
        m_processState = ProcessState::Starting;
        m_childPid = 0;

        const quint64 generation = ++m_processGeneration;
        const auto alive = m_alive;
        const auto valid = [this, alive, generation]() {
            return alive->load(std::memory_order_acquire) && generation == m_processGeneration;
        };
        m_transport = new ScreenshotOcrTransport(
            m_owner,
            {[this, valid](qint64 pid) {
                 if (valid())
                     m_childPid = pid;
             },
             [this, valid](QByteArray bytes) {
                 if (valid())
                     readProcessOutput(bytes);
             },
             [this, valid](ScreenshotOcrTransport::Exit exit) {
                 if (valid())
                     handleProcessExit(exit);
             },
             [this, valid](const QString& stage, const QString& error, QJsonObject fields) {
                 if (valid())
                     processFailed(stage.toLatin1().constData(), error, std::move(fields));
             }});
        // Each transport owns one child-process lifetime. Retiring its thread
        // also releases the I/O stack when nonresident OCR returns to idle.
        m_transportThreads.erase(std::remove_if(m_transportThreads.begin(),
                                                m_transportThreads.end(),
                                                [](const auto& thread) { return thread.isNull(); }),
                                 m_transportThreads.end());
        m_transportThread = new QThread(m_owner);
        m_transportThread->setObjectName(QStringLiteral("snow-ocr-transport"));
        m_transportThreads.emplace_back(m_transportThread);
        m_transport->moveToThread(m_transportThread);
        QObject::connect(m_transportThread, &QThread::finished, m_transport, &QObject::deleteLater);
        QObject::connect(m_transportThread, &QThread::finished, m_transportThread,
                         &QObject::deleteLater);
        snow_shot::platform::configureApplicationQoSThread(m_transportThread);
        m_transportThread->start();
        const auto& diagnostics = snow_shot::diagnostics::DiagnosticsService::instance();
        const auto environment = diagnostics.childProcessEnvironment();
        const auto& assets = assetsReady() ? m_assets : m_paragraphAssets;
        m_childRuntimeVersion = assets.runtimeVersion;
        QMetaObject::invokeMethod(
            m_transport,
            snow_shot::runtime::trackRuntimeWork([transport = m_transport, assets, environment]() {
                transport->start(assets, environment);
            }),
            Qt::QueuedConnection);
        QTimer::singleShot(5000, m_owner, [this, valid]() {
            if (valid() && m_transport != nullptr && !processReady() && !processStopping())
                processFailed("ready_timeout");
        });
        return true;
    }

    void sendFrame(const QByteArray& frame) {
        if (m_transport != nullptr)
            QMetaObject::invokeMethod(
                m_transport,
                snow_shot::runtime::trackRuntimeWork(
                    [transport = m_transport, frame]() { transport->send(frame); }),
                Qt::QueuedConnection);
    }

    void stopTransport(ScreenshotOcrTransport::StopReason reason) {
        if (m_transport != nullptr) {
            m_transport->requestStop(reason);
            const bool force = reason == ScreenshotOcrTransport::StopReason::Cancelled;
            QMetaObject::invokeMethod(
                m_transport,
                snow_shot::runtime::trackRuntimeWork(
                    [transport = m_transport, force]() { transport->stop(force); }),
                Qt::QueuedConnection);
        }
    }

    void releaseTransport(
        ScreenshotOcrTransport::StopReason reason = ScreenshotOcrTransport::StopReason::None) {
        if (m_transport != nullptr) {
            m_transport->requestStop(reason);
            m_transport->deleteLater();
            m_transport = nullptr;
        }
        if (m_transportThread != nullptr) {
            m_transportThread->quit();
            m_transportThread = nullptr;
        }
        ++m_processGeneration;
    }

    QJsonObject jobFields(const std::shared_ptr<Job>& job) const {
        const qint64 now = job->elapsed.elapsed();
        return {{QStringLiteral("operation"), QString::number(job->token)},
                {QStringLiteral("child_pid"), job->childPid},
                {QStringLiteral("duration_ms"), now},
                {QStringLiteral("queue_ms"), job->submittedAt < 0 ? now : job->submittedAt},
                {QStringLiteral("worker_ms"),
                 job->submittedAt < 0
                     ? 0
                     : (job->completedAt < 0 ? now : job->completedAt) - job->submittedAt},
                {QStringLiteral("render_ms"), job->completedAt < 0 ? 0 : now - job->completedAt},
                {QStringLiteral("width"), job->imageSize.width()},
                {QStringLiteral("height"), job->imageSize.height()},
                {QStringLiteral("priority"),
                 job->request.priority == ScreenshotOcrRequestPriority::Interactive
                     ? QStringLiteral("interactive")
                     : QStringLiteral("prefetch")}};
    }

    bool processReady() const {
        return m_processState == ProcessState::Ready;
    }
    bool processStopping() const {
        return m_processState == ProcessState::Stopping;
    }
    bool residentEffective() const {
        return m_configuration.residentProcess && !m_residentSuspended;
    }
    bool accelerationEffective() const {
        return m_configuration.hardwareAcceleration && !m_owner->m_accelerationSuspended;
    }
    bool hotEffective() const {
        return residentEffective() && m_configuration.modelHotStart;
    }
    void rearmResidency() {
        if (!m_residentSuspended && !m_retryPending)
            return;
        m_residentSuspended = false;
        m_crashes.clear();
        m_retryPending = false;
        ++m_retryGeneration;
    }
    void scheduleReconcile() {
        if (m_reconcileScheduled || m_stopping)
            return;
        m_reconcileScheduled = true;
        QTimer::singleShot(0, m_owner, [this, alive = m_alive]() {
            if (!alive->load())
                return;
            m_reconcileScheduled = false;
            reconcile();
        });
    }
    void scheduleRetry(int seconds) {
        if (!residentEffective() || m_stopping)
            return;
        m_retryPending = true;
        const auto generation = ++m_retryGeneration;
        QTimer::singleShot(
            seconds * m_retryTimeUnit, m_owner, [this, generation, alive = m_alive]() {
                if (!alive->load())
                    return;
                if (generation != m_retryGeneration || !residentEffective() || m_stopping)
                    return;
                m_retryPending = false;
                scheduleReconcile();
            });
    }
    void scheduleAssetRetry() {
        static constexpr int delays[] = {5, 15, 60};
        scheduleRetry(delays[m_assetRetryCount]);
        if (m_assetRetryCount + 1 < std::size(delays))
            ++m_assetRetryCount;
    }
    void prepareAssets(bool hasRecognitionDemand) {
        if (!hasRecognitionDemand && m_lastAssetFailure &&
            !m_lastAssetFailure->retryAutomatically())
            return;
        if (m_assetManager == nullptr) {
            failPendingForAssetError();
            if (!m_retryPending)
                scheduleAssetRetry();
            return;
        }
        const bool allowDownload =
            !m_tryCachedFallbackAtStartup && (hasRecognitionDemand || !m_deferIdleDownload);
        if (m_assetPreparing || (!allowDownload && m_assetProbeAttempted))
            return;
        const bool tryCachedFallback = std::exchange(m_tryCachedFallbackAtStartup, false);
        m_assetPreparing = true;
        m_assetProbeOnly = !allowDownload;
        m_assetProbeAttempted = true;
        m_assetManager->prepare(allowDownload, tryCachedFallback);
    }
    void releaseSession() {
        m_sessionState = SessionState::Releasing;
        sendFrame(makeFrame(kReleaseSession, ++m_sessionOperation));
    }
    void dispatch(quint16 command, quint64 id, const QByteArray& payload = {}) {
        // Capture the preference at dispatch. Later settings changes apply to future work.
        Q_ASSERT(!m_execution);
        if (accelerationEffective())
            m_execution.emplace(command, id);
        sendFrame(makeFrame(command, id, payload));
    }

    void clearActiveJob() {
        m_active.reset();
        m_execution.reset();
    }

    void prepareSession(bool warm) {
        m_sessionState = SessionState::Preparing;
        m_sessionGeneration = m_configurationGeneration;
        m_sessionWarm = warm;
        m_sessionIdleGeneration = m_idleGeneration;
        m_invalidateWarmSession = false;
        QByteArray payload;
        appendU8(payload, 0); // Reserved protocol 8 resize field.
        appendU8(payload, m_configuration.textDetectionProcessing ==
                                  ScreenshotOcrTextDetectionProcessing::SpeedFirst
                              ? 1
                              : 0);
        appendU8(payload, accelerationEffective() ? 1 : 0);
        appendString(payload, m_assets.detectorModelPath);
        appendString(payload, m_assets.recognizerModelPath);
        appendString(payload, m_assets.dictionaryPath);
        dispatch(kPrepareSession, ++m_sessionOperation, payload);
    }
    void configureAcceleration() {
        m_accelerationReadyPending = false;
        QByteArray payload;
        appendU8(payload, accelerationEffective() ? 1 : 0);
        sendFrame(makeFrame(kConfigureAcceleration, 0, payload));
    }
    void releaseBuffer() {
        if (m_bufferState != BufferState::Ready || m_transferring != nullptr)
            return;
        m_bufferState = BufferState::Detaching;
        sendFrame(makeFrame(kDetachBuffer, m_bufferGeneration));
    }

    void reconcile() {
        if (m_stopping || processStopping())
            return;
        const bool demand = !m_pending.empty() || m_active;
        // Do not discard CPU preparation for queued requests when discovery finishes.
        // Promote a resident session only after existing requests have drained.
        if (!demand && m_accelerationReadyPending) {
            m_accelerationReadyPending = false;
            ++m_configurationGeneration;
        }
        if (!demand && !residentEffective()) {
            // The OCR completion callback may synchronously enqueue paragraph recognition.
            if (m_processContinuations == 0 && m_transport != nullptr) {
                m_processState = ProcessState::Stopping;
                stopTransport(ScreenshotOcrTransport::StopReason::Shutdown);
            }
            return;
        }
        const bool undelivered =
            std::any_of(m_pending.begin(), m_pending.end(), [this](const auto& job) {
                return job != m_staged && !job->cancelled.load();
            });
        if (!undelivered && m_transferring == nullptr)
            releaseBuffer();
        if (m_retryPending && !demand)
            return;
        const bool paragraph = !m_pending.empty() && m_pending.front()->paragraph.has_value();
        if (paragraph && !m_paragraphAssets.valid()) {
            if (!m_paragraphPreparing && m_paragraphAssetManager) {
                m_paragraphPreparing = true;
                m_paragraphAssetManager->prepare();
            } else if (!m_paragraphAssetManager) {
                failJob(m_pending.front(), QStringLiteral("paragraph model is unavailable"));
            }
            return;
        }
        if (!paragraph && !(m_active && m_active->paragraph) && !assetsReady()) {
            // Old inference may drain while the next model is being acquired.
            if (!m_active && m_sessionState == SessionState::Ready)
                releaseSession();
            prepareAssets(demand);
            return;
        }
        if (!ensureProcess() || !processReady())
            return;

        // Only one transfer may own the mapping, and only one copied image waits ahead.
        std::shared_ptr<Job> nextImage;
        qsizetype largest = 0;
        for (const auto& job : m_pending) {
            if (job == m_staged || job == m_transferring || job->cancelled.load())
                continue;
            if (nextImage == nullptr)
                nextImage = job;
            largest = std::max(largest, static_cast<qsizetype>(job->imageSize.width()) *
                                            job->imageSize.height() * 4);
        }
        if (m_transferring == nullptr) {
            if (nextImage == nullptr)
                releaseBuffer();
            else if (m_staged == nullptr) {
                if (m_bufferState == BufferState::Empty) {
                    m_slotBytes = kSlotHeaderBytes + largest;
                    m_bufferState = BufferState::Attaching;
                    ++m_bufferGeneration;
                    m_transferSequence = 0;
                    QMetaObject::invokeMethod(m_transport,
                                              snow_shot::runtime::trackRuntimeWork(
                                                  [transport = m_transport, bytes = m_slotBytes,
                                                   generation = m_bufferGeneration]() {
                                                      transport->allocateBuffer(bytes, generation);
                                                  }),
                                              Qt::QueuedConnection);
                } else if (m_bufferState == BufferState::Ready) {
                    const qsizetype bytes = static_cast<qsizetype>(nextImage->imageSize.width()) *
                                            nextImage->imageSize.height() * 4;
                    if (bytes > m_slotBytes - kSlotHeaderBytes)
                        releaseBuffer();
                    else {
                        m_transferring = nextImage;
                        const auto sequence = ++m_transferSequence;
                        QMetaObject::invokeMethod(
                            m_transport,
                            snow_shot::runtime::trackRuntimeWork(
                                [transport = m_transport, image = nextImage->request.image,
                                 sequence, token = nextImage->token]() {
                                    transport->submit(image, sequence, token);
                                }),
                            Qt::QueuedConnection);
                    }
                }
            }
        }
        if (m_active || m_sessionState == SessionState::Preparing ||
            m_sessionState == SessionState::Releasing)
            return;
        const bool idle = m_pending.empty();
        if (!paragraph && m_sessionState == SessionState::Ready &&
            (m_sessionGeneration != m_configurationGeneration ||
             (m_sessionWarm && m_invalidateWarmSession) ||
             (idle && (!m_sessionWarm || m_sessionIdleGeneration != m_idleGeneration ||
                       !hotEffective())))) {
            if (idle && hotEffective() && !m_invalidateWarmSession &&
                m_sessionGeneration == m_configurationGeneration) {
                // Replace mutable inference storage while retaining immutable models.
                // Like initial warm-up, reset starts only after the mapping is detached.
                if (m_bufferState == BufferState::Empty)
                    prepareSession(true);
                return;
            }
            releaseSession();
            return;
        }
        if (!paragraph && m_sessionState == SessionState::Empty && (!idle || hotEffective())) {
            // Idle warm-up begins only after the image mapping is completely detached.
            if (!idle || m_bufferState == BufferState::Empty)
                prepareSession(idle);
            return;
        }
        if (!idle && (paragraph || m_sessionState == SessionState::Ready) && m_staged != nullptr) {
            const auto job = m_staged;
            if (m_pending.front() != job) {
                processFailed("queue_order");
                return;
            }
            m_pending.erase(m_pending.begin());
            m_staged.reset();
            m_active = job;
            job->residentSubmission = m_configuration.residentProcess;
            job->submittedAt = job->elapsed.elapsed();
            job->childPid = m_childPid;
            if (!paragraph)
                m_sessionWarm = false;
            auto fields = jobFields(job);
            fields.insert(QStringLiteral("pending_count"), static_cast<int>(m_pending.size()));
            snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.ocr"),
                                             QStringLiteral("ocr.submitted"), fields);
            if (job->paragraph) {
                QByteArray payload;
                appendString(payload, m_paragraphAssets.paragraphModelPath);
                appendU8(payload, accelerationEffective() ? 1 : 0);
                appendU32(payload, static_cast<quint32>(job->paragraph->quads.size()));
                const auto rect = job->request.canvasRect;
                for (const auto& quad : job->paragraph->quads)
                    for (const auto& point : quad) {
                        appendF32(payload,
                                  static_cast<float>((point.x() - rect.left()) *
                                                     job->imageSize.width() / rect.width()));
                        appendF32(payload,
                                  static_cast<float>((point.y() - rect.top()) *
                                                     job->imageSize.height() / rect.height()));
                    }
                dispatch(kGroupParagraphs, job->token, payload);
            } else {
                dispatch(kRecognize, job->token);
            }
            scheduleReconcile();
        }
    }

    void readProcessOutput(const QByteArray& bytes) {
        const auto generation = m_processGeneration;
        m_readBuffer.append(bytes);
        while (m_readBuffer.size() >= kFrameHeaderBytes) {
            const qsizetype magicPosition = m_readBuffer.indexOf(kProtocolMagic);
            if (magicPosition < 0) {
                // A split magic prefix may still be at the end of this read.
                m_readBuffer.remove(0, m_readBuffer.size() - (kProtocolMagic.size() - 1));
                return;
            }
            if (magicPosition > 0)
                m_readBuffer.remove(0, magicPosition);
            if (m_readBuffer.size() < kFrameHeaderBytes)
                return;
            const auto* header = m_readBuffer.constData();
            const auto version = qFromLittleEndian<quint16>(header + 4);
            const auto kind = qFromLittleEndian<quint16>(header + 6);
            const auto id = qFromLittleEndian<quint64>(header + 8);
            const auto length = qFromLittleEndian<quint32>(header + 16);
            if (version != kProtocolVersion || length > static_cast<quint32>(kMaximumFrameBytes)) {
                processFailed("protocol_frame");
                return;
            }
            const auto frameBytes = kFrameHeaderBytes + static_cast<qsizetype>(length);
            if (m_readBuffer.size() < frameBytes)
                return;
            const QByteArray payload = m_readBuffer.mid(kFrameHeaderBytes, length);
            m_readBuffer.remove(0, frameBytes);
            if (kind == kReady)
                handleReady(payload);
            else if (kind == kComplete)
                handleComplete(id, payload);
            else if (kind == kParagraphsComplete)
                handleParagraphsComplete(id, payload);
            else
                handleControl(kind, id, payload);
            if (generation != m_processGeneration)
                return;
            // ShutdownAck precedes process exit. Keep ownership until finished().
        }
    }

    void handleControl(quint16 kind, quint64 id, const QByteArray& payload) {
        if (kind == kExecutionStarted) {
            if (!processStopping() && (!m_execution || !m_execution->acceptBackend(id, payload)))
                processFailed("execution_started");
            return;
        }
        if (kind == kAccelerationReady && id == 0 && payload.isEmpty()) {
            m_accelerationReadyPending = accelerationEffective();
        } else if (kind == kBufferAttached && id == m_bufferGeneration &&
                   m_bufferState == BufferState::Attaching) {
            m_bufferState = BufferState::Ready;
        } else if (kind == kBufferDetached && id == m_bufferGeneration &&
                   m_bufferState == BufferState::Detaching) {
            QMetaObject::invokeMethod(
                m_transport, snow_shot::runtime::trackRuntimeWork([transport = m_transport]() {
                    transport->releaseBuffer();
                }),
                Qt::QueuedConnection);
            m_bufferState = BufferState::Empty;
            m_slotBytes = 0;
        } else if (kind == kImageConsumed && m_transferring != nullptr &&
                   id == m_transferring->token) {
            qsizetype offset = 0;
            quint64 generation = 0, sequence = 0;
            if (!takeU64(payload, offset, &generation) || !takeU64(payload, offset, &sequence) ||
                offset != payload.size() || generation != m_bufferGeneration ||
                sequence != m_transferSequence) {
                processFailed("transfer_ack");
                return;
            }
            if (m_transferring->cancelled.load() ||
                std::find(m_pending.begin(), m_pending.end(), m_transferring) == m_pending.end()) {
                sendFrame(makeFrame(kDiscardImage, id));
                m_jobs.remove(id);
            } else
                m_staged = m_transferring;
            m_transferring.reset();
        } else if (kind == kSessionReady && id == m_sessionOperation &&
                   m_sessionState == SessionState::Preparing) {
            if (payload.size() != 1) {
                processFailed("session_ack");
                return;
            }
            m_execution.reset();
            const bool ok = payload.at(0) == 1;
            m_sessionState = ok ? SessionState::Ready : SessionState::Failed;
            if (!ok && !m_pending.empty())
                failPendingForAssetError();
        } else if (kind == kSessionReleased && id == m_sessionOperation &&
                   m_sessionState == SessionState::Releasing) {
            m_sessionState = SessionState::Empty;
        } else if (kind != kShutdownAck) {
            processFailed("control_ack");
            return;
        }
        scheduleReconcile();
    }

    void handleReady(const QByteArray& payload) {
        qsizetype offset = 0;
        quint8 ok = 0;
        QString provider, runtimeVersion;
        quint32 protocolVersion = 0;
        if (!takeU8(payload, offset, &ok) || !takeString(payload, offset, &provider) ||
            !takeString(payload, offset, &runtimeVersion) ||
            !takeU32(payload, offset, &protocolVersion) || offset != payload.size() || ok == 0 ||
            runtimeVersion != m_childRuntimeVersion || protocolVersion != kProtocolVersion) {
            processFailed("handshake");
            return;
        }
        snow_shot::diagnostics::logEvent(
            QStringLiteral("snow_shot.ocr"), QStringLiteral("ocr.process_ready"),
            {{QStringLiteral("backend"), provider},
             {QStringLiteral("version"), runtimeVersion},
             {QStringLiteral("child_pid"), m_childPid},
             {QStringLiteral("stage"), QStringLiteral("command_channel")},
             {QStringLiteral("outcome"), QStringLiteral("ready")}});

        m_processState = ProcessState::Ready;
        configureAcceleration();
        if (assetsReady())
            m_assetStatus = {m_assets.offline ? ScreenshotOcrAssetPhase::ReadyOffline
                                              : ScreenshotOcrAssetPhase::ReadyCached,
                             QStringLiteral("assets")};
        scheduleReconcile();
    }

    void handleParagraphsComplete(quint64 id, const QByteArray& payload) {
        const auto job = m_jobs.value(id);
        if (processStopping())
            return;
        if (!job || !job->paragraph || m_active != job) {
            processFailed("paragraph_completion_ownership");
            return;
        }
        ScreenshotOcrRecognitionResult delivery;
        qsizetype offset = 0;
        quint8 status = 0;
        quint32 count = 0;
        bool valid = takeU8(payload, offset, &status);
        const auto lineCount = job->paragraph->quads.size();
        QVector<bool> seen(lineCount, false);
        if (valid && status == 1) {
            valid = takeU32(payload, offset, &count) && count <= lineCount;
            for (quint32 group = 0; valid && group < count; ++group) {
                quint32 members = 0;
                valid = takeU32(payload, offset, &members) && members > 0 && members <= lineCount;
                QVector<int> indices;
                for (quint32 member = 0; valid && member < members; ++member) {
                    quint32 index = 0;
                    valid = takeU32(payload, offset, &index) && index < lineCount && !seen[index];
                    if (valid) {
                        seen[index] = true;
                        indices.push_back(static_cast<int>(index));
                    }
                }
                job->paragraphGroups.push_back(std::move(indices));
            }
            valid = valid && std::all_of(seen.cbegin(), seen.cend(), [](bool v) { return v; });
        } else if (valid && (status == 0 || status == 2)) {
            valid = takeString(payload, offset, &delivery.error) && !delivery.error.isEmpty();
        } else {
            valid = false;
        }
        if (!valid || offset != payload.size())
            delivery.error = QStringLiteral("invalid paragraph result");
        if (!delivery.error.isEmpty())
            job->paragraphGroups.clear();
        job->completedAt = job->elapsed.elapsed();
        clearActiveJob();
        deliver(job, std::move(delivery));
        scheduleReconcile();
    }

    void handleComplete(quint64 id, const QByteArray& payload) {
        if (processStopping())
            return;
        std::shared_ptr<Job> job;
        ScreenshotOcrRecognitionResult result;
        {
            auto it = m_jobs.find(id);
            if (it == m_jobs.end() || it.value()->paragraph || m_active != it.value()) {
                processFailed("completion_ownership");
                return;
            }
            job = it.value();
            job->completedAt = job->elapsed.elapsed();
            qsizetype offset = 0;
            quint8 status = 0;
            if (!takeU8(payload, offset, &status)) {
                failJob(job, QCoreApplication::translate("ScreenshotOcrController",
                                                         "Text recognition failed"));
                return;
            }
            if (status == 0) {
                QString error;
                takeString(payload, offset, &error);
                result.error = error.isEmpty()
                                   ? QCoreApplication::translate("ScreenshotOcrController",
                                                                 "Text recognition failed")
                                   : error;
            } else if (status == 1) {
                QString ignored;
                quint32 lineCount = 0;
                if (!takeString(payload, offset, &ignored) ||
                    !takeU32(payload, offset, &lineCount) || lineCount > 100000) {
                    failJob(job, QCoreApplication::translate("ScreenshotOcrController",
                                                             "Text recognition failed"));
                    return;
                }
                result.presentation = std::make_shared<ScreenshotOcrPresentation>();
                result.presentation->selection = job->request.canvasRect.toAlignedRect();
                result.presentation->lines.reserve(static_cast<qsizetype>(lineCount));
                for (quint32 index = 0; index < lineCount; ++index) {
                    QString text;
                    float confidence = 0.0F;
                    if (!takeString(payload, offset, &text) ||
                        !takeF32(payload, offset, &confidence)) {
                        failJob(job, QCoreApplication::translate("ScreenshotOcrController",
                                                                 "Text recognition failed"));
                        return;
                    }
                    ScreenshotOcrLine line;
                    line.quad.reserve(4);
                    for (int corner = 0; corner < 4; ++corner) {
                        float x = 0, y = 0;
                        if (!takeF32(payload, offset, &x) || !takeF32(payload, offset, &y) ||
                            !std::isfinite(x) || !std::isfinite(y)) {
                            failJob(job, QCoreApplication::translate("ScreenshotOcrController",
                                                                     "Text recognition failed"));
                            return;
                        }
                        line.quad.push_back({static_cast<qreal>(x), static_cast<qreal>(y)});
                    }
                    line.text = std::move(text);
                    line.confidence = static_cast<qreal>(confidence);
                    result.presentation->lines.push_back(std::move(line));
                }
            } else {
                result.error = QCoreApplication::translate("ScreenshotOcrController",
                                                           "Text recognition failed");
            }
            clearActiveJob();
            const bool prepareLines =
                !job->cancelled.load() && result.error.isEmpty() &&
                result.presentation != nullptr &&
                (!result.presentation->lines.isEmpty() || job->request.rendersBackground());
            if (prepareLines) {
                job->localRendering = true;
                ++m_localRenderingCount;
                if (job->request.retainProcessThroughCompletion) {
                    job->processContinuationPending = true;
                    ++m_processContinuations;
                }
            }
        }
        if (job->localRendering) {
            const QImage source = job->request.image;
            const QRectF canvasRect = job->request.canvasRect;
            const QColor background = job->request.backgroundColor;
            const auto rendering = job->request.rendering;
            const bool backgroundFill = job->request.backgroundFill;
            const QPointer<ScreenshotOcrRecognitionService> service(m_owner);
            const auto alive = m_alive;
            m_localPool->start(
                QRunnable::create([service, job, alive, beforeRender = m_beforeLocalRender,
                                   result = std::move(result), source, canvasRect, background,
                                   rendering, backgroundFill]() mutable {
                    snow_shot::platform::applyApplicationQoSToCurrentThread();
                    if (alive->load(std::memory_order_acquire) &&
                        !job->cancelled.load(std::memory_order_acquire) && beforeRender)
                        beforeRender();
                    if (alive->load(std::memory_order_acquire) && !job->cancelled.load()) {
                        snow_shot::ocr::prepareDetectedLineGeometry(result.presentation->lines,
                                                                    source.size(), canvasRect);
                        if (rendering != ScreenshotOcrRendering::None) {
                            result.presentation->prepareForRendering();
                            prepareScreenshotOcrTextColors(*result.presentation, source, canvasRect,
                                                           &job->cancelled);
                        }
                        if (rendering == ScreenshotOcrRendering::TextAndBackground &&
                            !job->cancelled.load()) {
                            SnowCanvasRegionFilterScratch scratch;
                            prepareScreenshotOcrFillColors(*result.presentation, source, canvasRect,
                                                           backgroundFill, &job->cancelled);
                            if (!job->cancelled.load())
                                renderFilteredImage(source, canvasRect, result.presentation,
                                                    background, &scratch, result);
                        }
                    }
                    QMetaObject::invokeMethod(
                        service,
                        [service, job, alive, result = std::move(result)]() mutable {
                            if (alive->load(std::memory_order_acquire) && service != nullptr &&
                                service->m_impl != nullptr) {
                                service->m_impl->finishLocalJob(job, std::move(result));
                            }
                        },
                        Qt::QueuedConnection);
                }));
        } else {
            deliver(job, std::move(result));
        }
        scheduleReconcile();
    }

    void deliver(const std::shared_ptr<Job>& job, ScreenshotOcrRecognitionResult result) {
        auto fields = jobFields(job);
        fields.insert(QStringLiteral("outcome"), job->cancelled.load() ? QStringLiteral("cancelled")
                                                 : result.error.isEmpty()
                                                     ? QStringLiteral("succeeded")
                                                     : QStringLiteral("failed"));
        snow_shot::diagnostics::DiagnosticsService::instance().record(
            result.error.isEmpty() || job->cancelled.load() ? QtInfoMsg : QtWarningMsg,
            QStringLiteral("snow_shot.ocr"), QStringLiteral("ocr.finished"), result.error, fields);
        if (job->request.renderOnly) {
            QObject::disconnect(job->receiverDestroyed);
            m_jobs.remove(job->token);
            if (!job->cancelled.load() && job->receiver != nullptr) {
                if (job->paragraphCompletion)
                    job->paragraphCompletion({std::move(job->paragraphGroups), result.error});
                else if (job->completion)
                    job->completion(std::move(result));
            }
            return;
        }
        job->result = std::move(result);
        drainCompletions();
        if (job->cancelled.load() && m_active != job && !job->localRendering)
            m_jobs.remove(job->token);
    }

    void drainCompletions() {
        if (m_delivering)
            return;
        m_delivering = true;
        while (!m_deliveryQueue.empty() && m_deliveryQueue.front()->result.has_value()) {
            const auto job = m_deliveryQueue.front();
            m_deliveryQueue.pop_front();
            if (m_active != job && !job->localRendering && m_transferring != job)
                m_jobs.remove(job->token);
            QObject::disconnect(job->receiverDestroyed);
            auto result = std::move(*job->result);
            job->result.reset();
            if (!job->cancelled.load() && job->receiver != nullptr) {
                if (job->paragraphCompletion)
                    job->paragraphCompletion({std::move(job->paragraphGroups), result.error});
                else if (job->completion)
                    job->completion(std::move(result));
            }
            releaseProcessContinuation(job);
        }
        m_delivering = false;
    }

    void releaseProcessContinuation(const std::shared_ptr<Job>& job) {
        if (!job->processContinuationPending)
            return;
        job->processContinuationPending = false;
        if (m_processContinuations > 0)
            --m_processContinuations;
    }

    void finishLocalJob(const std::shared_ptr<Job>& job, ScreenshotOcrRecognitionResult result) {
        {
            auto it = m_jobs.find(job->token);
            if (it == m_jobs.end())
                return;
            job->localRendering = false;
            if (m_localRenderingCount > 0)
                --m_localRenderingCount;
        }
        deliver(job, std::move(result));
        scheduleReconcile();
    }

    // A caller may pass m_pending.front(). Retain the job across queue removal.
    void failJob(std::shared_ptr<Job> job, const QString& error) {
        std::erase(m_pending, job);
        if (m_staged == job) {
            sendFrame(makeFrame(kDiscardImage, job->token));
            m_staged.reset();
        }
        if (m_active == job)
            clearActiveJob();
        ScreenshotOcrRecognitionResult result;
        result.error = error;
        deliver(job, std::move(result));
        scheduleReconcile();
    }

    void handleProcessExit(const ScreenshotOcrTransport::Exit& exit) {
        if (processStopping()) {
            resetProcess(ScreenshotOcrTransport::StopReason::None);
            scheduleReconcile();
            return;
        }
        if (exit.reason == snow_shot::diagnostics::ChildExit::Crash && m_execution &&
            m_execution->backend == Execution::Backend::Gpu) {
            recoverGpuCrash(exit.code);
            return;
        }
        processFailed("process_exit", {}, {{QStringLiteral("exit_code"), exit.code}});
    }

    void recoverGpuCrash(int exitCode) {
        m_owner->m_accelerationSuspended = true;
        // Preparation (including idle warm-up) has no active job. Queued and staged
        // images still belong to m_pending. Only a dispatched job needs requeuing.
        auto fields =
            m_active ? jobFields(m_active)
                     : QJsonObject{{QStringLiteral("child_pid"), m_childPid},
                                   {QStringLiteral("operation"), QString::number(m_execution->id)}};
        const bool cancelled = m_active && (m_active->cancelled.load() || !m_active->receiver);
        if (m_active && !cancelled)
            m_pending.insert(m_pending.begin(), m_active);

        fields.insert(QStringLiteral("exit_code"), exitCode);
        fields.insert(QStringLiteral("stage"), !m_active ? QStringLiteral("preparation")
                                               : m_active->paragraph
                                                   ? QStringLiteral("grouping")
                                                   : QStringLiteral("recognition"));
        fields.insert(QStringLiteral("backend"), QStringLiteral("cpu"));
        fields.insert(QStringLiteral("outcome"),
                      cancelled ? QStringLiteral("cancelled") : QStringLiteral("retry"));
        snow_shot::diagnostics::logEvent(QStringLiteral("snow_shot.ocr"),
                                         QStringLiteral("ocr.gpu_crash_recovery"), fields,
                                         QtWarningMsg);
        resetProcess(ScreenshotOcrTransport::StopReason::Failure);
        scheduleReconcile();
        emit m_owner->switchedToCpuAfterGpuCrash();
    }

    void resetProcess(ScreenshotOcrTransport::StopReason reason) {
        releaseTransport(reason);
        for (auto it = m_jobs.begin(); it != m_jobs.end();) {
            if (it.value()->cancelled.load() && !it.value()->localRendering)
                it = m_jobs.erase(it);
            else
                ++it;
        }
        m_staged.reset();
        m_transferring.reset();
        clearActiveJob();
        m_processState = ProcessState::Absent;
        m_sessionState = SessionState::Empty;
        m_bufferState = BufferState::Empty;
        m_slotBytes = 0;
        m_readBuffer.clear();
        m_accelerationReadyPending = false;
    }

    void processFailed(const char* stage, const QString& error = {}, QJsonObject fields = {}) {
        if (m_transport == nullptr || m_stopping || processStopping())
            return;
        fields.insert(QStringLiteral("stage"), QString::fromLatin1(stage));
        fields.insert(QStringLiteral("status"),
                      processReady() ? QStringLiteral("ready") : QStringLiteral("starting"));
        fields.insert(QStringLiteral("child_pid"), m_childPid);
        fields.insert(QStringLiteral("version"), m_childRuntimeVersion);
        fields.insert(QStringLiteral("outcome"), QStringLiteral("failed"));
        snow_shot::diagnostics::DiagnosticsService::instance().record(
            QtWarningMsg, QStringLiteral("snow_shot.ocr"), QStringLiteral("ocr.process_failed"),
            error, fields);
        std::vector<std::shared_ptr<Job>> failed;
        for (const auto& job : m_deliveryQueue) {
            if (!job->localRendering && !job->result.has_value())
                failed.push_back(job);
        }
        m_pending.clear();
        resetProcess(ScreenshotOcrTransport::StopReason::Failure);
        const qint64 now = m_queueClock.elapsed();
        // The retry delay can be shortened in tests. Process startup and the
        // crash history window still run on the same real monotonic clock.
        constexpr qint64 crashWindowMilliseconds = 60'000;
        while (!m_crashes.empty() && now - m_crashes.front() >= crashWindowMilliseconds)
            m_crashes.pop_front();
        m_crashes.push_back(now);
        if (m_configuration.residentProcess) {
            if (m_crashes.size() >= 3)
                m_residentSuspended = true;
            else
                scheduleRetry(static_cast<int>(m_crashes.size()));
        }
        const QString message =
            error.isEmpty() || qstrcmp(stage, "start_failed") != 0
                ? QCoreApplication::translate("ScreenshotOcrController",
                                              "Text recognition components could not be prepared")
                : QCoreApplication::translate(
                      "ScreenshotOcrController",
                      "The text recognition component could not be started: %1")
                      .arg(error);
        for (const auto& job : failed) {
            job->childPid = m_childPid;
            failJob(job, message);
        }
    }

    static QString assetFailureText(std::optional<ScreenshotOcrAssetFailure::Cause> cause) {
        using Cause = ScreenshotOcrAssetFailure::Cause;
        if (cause == Cause::StoreRuntime)
            return QCoreApplication::translate(
                "ScreenshotOcrController",
                "The packaged text recognition runtime is missing or damaged. Repair or "
                "reinstall Snow Shot from Microsoft Store");
        if (cause == Cause::BundledRuntime)
            return QCoreApplication::translate(
                "ScreenshotOcrController",
                "The bundled text recognition runtime is damaged or incompatible. Reinstall "
                "Snow Shot for this Mac");
        if (cause == Cause::IncompatibleModel)
            return QCoreApplication::translate(
                "ScreenshotOcrController", "Update Snow Shot to use this text recognition model");
        return QCoreApplication::translate("ScreenshotOcrController",
                                           "Text recognition components could not be prepared");
    }

    void failPendingForAssetError(std::optional<ScreenshotOcrAssetFailure::Cause> cause = {}) {
        const auto message = assetFailureText(cause);
        const auto failed = m_pending;
        for (const auto& job : failed)
            if (!job->paragraph)
                failJob(job, message);
    }

    bool assetsReady() const {
        return m_assets.valid() && m_assets.modelType == m_modelType;
    }

    void beginShutdown() {
        m_alive->store(false, std::memory_order_release);
        {
            m_stopping = true;
            for (const auto& job : std::as_const(m_jobs)) {
                job->cancelled.store(true, std::memory_order_release);
                QObject::disconnect(job->receiverDestroyed);
            }
            m_jobs.clear();
            m_pending.clear();
            m_localRenderingCount = 0;
            m_processContinuations = 0;
            releaseTransport(ScreenshotOcrTransport::StopReason::Shutdown);
        }
    }

    void drainShutdown() {
        m_deferredAssetManager.reset();
        // Deleting the pool would wait for in-flight renders unconditionally;
        // orphan it past the deadline. Its runnables hold only shared state, a
        // QPointer to the service and the liveness flag, so completing after
        // destruction is safe.
        if (m_localPool && !m_localPool->waitForDone(m_shutdownTimeoutMilliseconds)) {
            qWarning("OCR render workers did not stop within %d milliseconds; abandoning them",
                     m_shutdownTimeoutMilliseconds);
            m_localPool.release();
        }
        for (const auto& thread : m_transportThreads) {
            if (thread.isNull())
                continue;
            thread->quit();
            if (!thread->wait(kTransportStopTimeoutMilliseconds)) {
                qWarning("OCR transport thread did not stop within %lu milliseconds; still waiting",
                         kTransportStopTimeoutMilliseconds);
                // A running QThread must never be destroyed. Retiring threads
                // are included so an earlier child cannot outlive the service.
                thread->wait();
            }
        }
    }

    void shutdown() {
        beginShutdown();
        drainShutdown();
    }

    ScreenshotOcrRecognitionService* m_owner = nullptr;
    const int m_shutdownTimeoutMilliseconds;
    const int m_retryTimeUnit;
    const std::function<void()> m_beforeLocalRender;
    ScreenshotOcrModelType m_modelType = ScreenshotOcrModelType::Small;
    bool m_tryCachedFallbackAtStartup = false;
    bool m_deferIdleDownload = false;
    ScreenshotOcrResolvedAssets m_assets;
    ScreenshotOcrResolvedAssets m_paragraphAssets;
    std::unique_ptr<ScreenshotOcrAssets> m_paragraphAssetManager;
    bool m_paragraphPreparing = false;
    ScreenshotOcrAssetStatus m_assetStatus;
    std::unique_ptr<ScreenshotOcrAssets> m_assetManager;
    ScreenshotOcrAssets::Options m_modelAssetOptions;
    std::unique_ptr<ScreenshotOcrAssets> m_deferredAssetManager;
    std::optional<ScreenshotOcrModelType> m_deferredModel;
    bool m_deferredDownloadStarted = false;
    bool m_deferredAssetPreparing = false;
    QHash<RequestToken, std::shared_ptr<Job>> m_jobs;
    std::vector<std::shared_ptr<Job>> m_pending;
    std::shared_ptr<Job> m_active;
    std::optional<Execution> m_execution;
    std::unique_ptr<QThreadPool> m_localPool = std::make_unique<QThreadPool>();
    QElapsedTimer m_queueClock;
    std::shared_ptr<std::atomic_bool> m_alive = std::make_shared<std::atomic_bool>(true);
    QThread* m_transportThread = nullptr;
    std::vector<QPointer<QThread>> m_transportThreads;
    ScreenshotOcrTransport* m_transport = nullptr;
    qsizetype m_slotBytes = 0;
    int m_localRenderingCount = 0, m_processContinuations = 0;
    QByteArray m_readBuffer;
    QString m_childRuntimeVersion;
    qint64 m_childPid = 0;
    bool m_stopping = false;
    quint64 m_processGeneration = 0;
    ScreenshotOcrRuntimeConfiguration m_configuration;
    ProcessState m_processState = ProcessState::Absent;
    SessionState m_sessionState = SessionState::Empty;
    BufferState m_bufferState = BufferState::Empty;
    quint64 m_configurationGeneration = 1, m_sessionGeneration = 0, m_sessionOperation = 0;
    quint64 m_bufferGeneration = 0, m_transferSequence = 0, m_retryGeneration = 0;
    quint64 m_idleGeneration = 0, m_sessionIdleGeneration = 0;
    bool m_sessionWarm = false, m_invalidateWarmSession = false;
    bool m_accelerationReadyPending = false;
    bool m_residentSuspended = false, m_retryPending = false, m_assetPreparing = false;
    bool m_assetProbeOnly = false, m_assetProbeAttempted = false;
    bool m_reconcileScheduled = false, m_delivering = false;
    std::optional<ScreenshotOcrAssetFailure> m_lastAssetFailure;
    std::size_t m_assetRetryCount = 0;
    std::deque<qint64> m_crashes;
    std::shared_ptr<Job> m_transferring, m_staged;
    std::deque<std::shared_ptr<Job>> m_deliveryQueue;
};

ScreenshotOcrRecognitionService::ScreenshotOcrRecognitionService(QObject* parent)
    : ScreenshotOcrRecognitionService(Options{}, parent) {}
ScreenshotOcrRecognitionService::ScreenshotOcrRecognitionService(const Options& options,
                                                                 QObject* parent)
    : ScreenshotOcrRecognitionPort(parent), m_impl(std::make_unique<Impl>(this, options)),
      m_storageOptions(options), m_runtimeConfiguration(m_impl->configuration()),
      m_deferModelDownload(options.tryCachedFallbackAtStartup) {}
ScreenshotOcrRecognitionService::~ScreenshotOcrRecognitionService() = default;

ScreenshotOcrRecognitionPort::RequestToken ScreenshotOcrRecognitionService::groupParagraphs(
    ScreenshotOcrParagraphRequest request, QObject* receiver, ParagraphCompletion completion) {
    if (!receiver || !completion || !m_impl || request.quads.size() > 10000)
        return 0;
    if (request.quads.size() >= 2 && (request.image.isNull() || !request.canvasRect.isValid()))
        return 0;
    for (const auto& quad : request.quads) {
        if (quad.size() != 4)
            return 0;
        for (const auto& point : quad)
            if (!std::isfinite(point.x()) || !std::isfinite(point.y()))
                return 0;
    }
    ScreenshotOcrRequest image;
    image.image = request.image;
    image.canvasRect = request.canvasRect;
    do {
        ++m_nextToken;
    } while (m_nextToken == 0);
    return m_impl->enqueue(m_nextToken, std::move(image), receiver, {}, std::move(request),
                           std::move(completion));
}

ScreenshotOcrRecognitionPort::RequestToken
ScreenshotOcrRecognitionService::recognize(ScreenshotOcrRequest request, QObject* receiver,
                                           Completion completion) {
    if (request.image.isNull() || !request.canvasRect.isValid() || request.canvasRect.isEmpty() ||
        receiver == nullptr || !completion || m_impl == nullptr)
        return 0;
    do {
        ++m_nextToken;
    } while (m_nextToken == 0);
    return m_impl->enqueue(m_nextToken, std::move(request), receiver, std::move(completion));
}
ScreenshotOcrRecognitionPort::RequestToken
ScreenshotOcrRecognitionService::render(ScreenshotOcrRequest request, QObject* receiver,
                                        Completion completion) {
    if (request.image.isNull() || !request.canvasRect.isValid() || request.canvasRect.isEmpty() ||
        request.presentation == nullptr ||
        (request.colorSource && request.colorSource->presentation == nullptr) ||
        receiver == nullptr || !completion || m_impl == nullptr)
        return 0;
    request.renderOnly = true;
    if (!request.prepareVisualColors)
        request.rendering = ScreenshotOcrRendering::TextAndBackground;
    do {
        ++m_nextToken;
    } while (m_nextToken == 0);
    return m_impl->render(m_nextToken, std::move(request), receiver, std::move(completion));
}
bool ScreenshotOcrRecognitionService::setRendering(RequestToken token,
                                                   ScreenshotOcrRendering rendering,
                                                   const QColor& backgroundColor,
                                                   bool backgroundFill) {
    return m_impl != nullptr && token != 0 &&
           m_impl->setRendering(token, rendering, backgroundColor, backgroundFill);
}
void ScreenshotOcrRecognitionService::cancel(RequestToken token) {
    if (m_impl != nullptr && token != 0)
        m_impl->cancel(token);
}
bool ScreenshotOcrRecognitionService::reprioritize(RequestToken token,
                                                   ScreenshotOcrRequestPriority priority) {
    return m_impl != nullptr && token != 0 && m_impl->reprioritize(token, priority);
}
bool ScreenshotOcrRecognitionService::modelFilesReady() const {
    return m_impl != nullptr && m_impl->modelFilesReady();
}
ScreenshotOcrAssetStatus ScreenshotOcrRecognitionService::assetStatus() const {
    return m_impl != nullptr ? m_impl->assetStatus() : ScreenshotOcrAssetStatus{};
}

QString ScreenshotOcrRecognitionService::proxyUrl() const {
    return m_storageOptions.proxyUrl;
}

void ScreenshotOcrRecognitionService::setProxyUrl(const QString& proxyUrl) {
    if (m_storageOptions.proxyUrl == proxyUrl)
        return;
    m_storageOptions.proxyUrl = proxyUrl;
    if (m_impl != nullptr)
        m_impl->setProxyUrl(proxyUrl);
}
void ScreenshotOcrRecognitionService::setModelType(ScreenshotOcrModelType modelType) {
    auto configuration = m_runtimeConfiguration;
    configuration.modelType = modelType;
    setRuntimeConfiguration(configuration);
}
void ScreenshotOcrRecognitionService::setTextDetectionProcessing(
    ScreenshotOcrTextDetectionProcessing processing) {
    auto configuration = m_runtimeConfiguration;
    configuration.textDetectionProcessing = processing;
    setRuntimeConfiguration(configuration, m_deferModelDownload);
}
int ScreenshotOcrRecognitionService::liveWorkerCount() const {
    return m_impl != nullptr ? m_impl->liveWorkerCount() : 0;
}

qint64 ScreenshotOcrRecognitionService::processId() const {
    return m_impl != nullptr ? m_impl->processId() : 0;
}
QString ScreenshotOcrRecognitionService::processPath() const {
    return m_impl != nullptr ? m_impl->processPath() : QString();
}

void ScreenshotOcrRecognitionService::setRuntimeConfiguration(
    const ScreenshotOcrRuntimeConfiguration& configuration, bool deferModelDownload) {
    m_runtimeConfiguration = configuration;
    m_deferModelDownload = deferModelDownload;
    if (m_impl != nullptr)
        m_impl->setRuntimeConfiguration(configuration, deferModelDownload);
}

void ScreenshotOcrRecognitionService::setHardwareAcceleration(bool enabled) {
    auto configuration = m_runtimeConfiguration;
    configuration.hardwareAcceleration = enabled;
    setRuntimeConfiguration(configuration, m_deferModelDownload);
}

bool ScreenshotOcrRecognitionService::storageBusy() const {
    return m_impl && m_impl->storageBusy();
}
void ScreenshotOcrRecognitionService::suspendStorage() {
    if (!m_impl)
        return;
    m_storageOptions.modelType = m_impl->configuration().modelType;
    m_impl->beginShutdown();
    m_suspendedImpl = std::move(m_impl);
}
void ScreenshotOcrRecognitionService::drainStorage() {
    if (m_suspendedImpl)
        m_suspendedImpl->drainShutdown();
}
void ScreenshotOcrRecognitionService::resumeStorage(const QString& cacheRoot) {
    m_suspendedImpl.reset();
    m_storageOptions.cacheRoot = cacheRoot;
    if (!m_deferModelDownload)
        m_storageOptions.modelType = m_runtimeConfiguration.modelType;
    m_impl = std::make_unique<Impl>(this, m_storageOptions);
    m_impl->setRuntimeConfiguration(m_runtimeConfiguration, m_deferModelDownload);
}
