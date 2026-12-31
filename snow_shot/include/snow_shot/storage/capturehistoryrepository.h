#ifndef SNOW_SHOT_STORAGE_CAPTUREHISTORYREPOSITORY_H
#define SNOW_SHOT_STORAGE_CAPTUREHISTORYREPOSITORY_H

#include "snow_shot/storage/capturehistorytypes.h"

#include <QDateTime>
#include <QString>
#include <QVector>

#include <functional>
#include <future>
#include <memory>
#include <optional>

namespace snow_shot::storage {
enum class CaptureHistoryOperation {
    IndexRead,
    IndexWrite,
    PayloadRead,
    WorkerStarted,
    PayloadWritten
};

struct CaptureHistoryRepositoryCallbacks {
    std::function<void()> recordsChanged;
    std::function<void(const CaptureHistoryUsage&)> usageChanged;
    std::function<void(const QString&)> errorChanged;
    std::function<void(bool, const QString&)> policyFinished;
    std::function<void(bool, const QString&)> clearFinished;
};

struct CaptureHistoryRepositoryOptions {
    bool writeAvailable = true;
    CaptureHistoryPolicy policy;
    std::function<QDateTime()> clock;
    CaptureHistoryRepositoryCallbacks callbacks;
    int maxQueuedPublications = 2;
    // Optional diagnostics hook; called on the thread performing the operation.
    std::function<void(CaptureHistoryOperation)> operationObserved;
};

class CaptureHistoryRepository {
  public:
    virtual ~CaptureHistoryRepository() = default;

    [[nodiscard]] static bool supportsImageSize(QSize size);

    [[nodiscard]] virtual QVector<CaptureHistoryRecord> records() const = 0;
    // Resolves the managed file or entry directory without reading payloads or repairing records.
    [[nodiscard]] virtual std::optional<QString> revealPath(const QString&) const {
        return std::nullopt;
    }
    [[nodiscard]] virtual CaptureHistorySnapshot recordsSnapshot() const {
        return {0, records()};
    }
    [[nodiscard]] virtual std::shared_future<StorageResult>
    removeIfRevision(QVector<QString> ids, quint64 expectedRevision, bool clear = false) {
        Q_UNUSED(ids);
        Q_UNUSED(expectedRevision);
        Q_UNUSED(clear);
        std::promise<StorageResult> promise;
        promise.set_value(StorageResult::failure(QStringLiteral("unsupported")));
        return promise.get_future().share();
    }
    [[nodiscard]] virtual CaptureHistoryUsage usage() const = 0;
    [[nodiscard]] virtual CaptureHistoryPolicy policy() const = 0;
    [[nodiscard]] virtual std::shared_future<CaptureHistoryPublishResult>
    publish(CaptureHistoryDraft draft) = 0;
    [[nodiscard]] virtual std::optional<CaptureHistoryPayload>
    load(const CaptureHistoryRecord& record) const = 0;
    [[nodiscard]] virtual std::optional<CaptureHistoryAssetSet>
    displayAssets(const CaptureHistoryRecord& record) const = 0;
    [[nodiscard]] virtual std::optional<QImage>
    loadResultImage(const CaptureHistoryRecord& record) const = 0;
    // Independent editors must not remove a history record when its pixels cannot be read.
    [[nodiscard]] virtual std::optional<QImage>
    loadResultImagePreservingRecord(const CaptureHistoryRecord& record) const {
        Q_UNUSED(record);
        return std::nullopt;
    }
    [[nodiscard]] virtual std::optional<PreparedPngImage>
    loadResultPng(const CaptureHistoryRecord& record) const = 0;
    // Exclusively creates a new staging file, validates it and removes it on failure.
    // Read failures preserve the history record. The caller publishes the completed file.
    [[nodiscard]] virtual StorageResult
    copyResultPngPreservingRecord(const CaptureHistoryRecord&, const QString&,
                                  const std::function<bool()>&) const {
        return {};
    }
    virtual void reportReadFailure(const CaptureHistoryRecord& record, const QString& reason) = 0;
    [[nodiscard]] virtual std::shared_future<StorageResult> toggleFavorite(const QString& id) = 0;
    [[nodiscard]] virtual std::shared_future<StorageResult> remove(const QString& id) = 0;
    [[nodiscard]] virtual std::shared_future<StorageResult> removeMany(QVector<QString> ids) = 0;
    [[nodiscard]] virtual std::shared_future<StorageResult>
    updatePolicy(CaptureHistoryPolicy policy) = 0;
    [[nodiscard]] virtual std::shared_future<StorageResult>
    requestClear(std::optional<quint64> expectedRevision = std::nullopt) = 0;
    virtual void drain() = 0;
    virtual void requestExpiryCleanup() {}
    virtual void suspendWrites(bool) {}
    virtual StorageResult relocate(const QString&) {
        return StorageResult::failure(QStringLiteral("unsupported"));
    }
    [[nodiscard]] virtual QString lastError() const = 0;
};

[[nodiscard]] std::unique_ptr<CaptureHistoryRepository>
makeCaptureHistoryRepository(QString configurationDirectory,
                             CaptureHistoryRepositoryOptions options = {});
} // namespace snow_shot::storage

#endif // SNOW_SHOT_STORAGE_CAPTUREHISTORYREPOSITORY_H
