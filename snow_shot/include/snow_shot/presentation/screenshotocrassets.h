#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTOCRASSETS_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTOCRASSETS_H

#include <QObject>
#include <QString>

#include <memory>
#include <optional>
#include <functional>

enum class ScreenshotOcrModelType {
    ExtraSmall,
    Small,
    Medium,
    RussianV5,
    KoreanV5,
};

[[nodiscard]] QString screenshotOcrModelTypeValue(ScreenshotOcrModelType type);
[[nodiscard]] ScreenshotOcrModelType screenshotOcrModelTypeFromValue(const QString& value);
[[nodiscard]] constexpr bool screenshotOcrModelIsLanguageSpecific(ScreenshotOcrModelType type) {
    return type == ScreenshotOcrModelType::RussianV5 || type == ScreenshotOcrModelType::KoreanV5;
}

enum class ScreenshotOcrAssetPhase {
    Unchecked,
    Verifying,
    Downloading,
    ReadyOffline,
    ReadyCached,
    Failed,
};

struct ScreenshotOcrAssetFailure {
    enum class Cause {
        Manifest,
        StoreRuntime,
        BundledRuntime,
        IncompatibleModel,
        MissingCacheRoot,
        InvalidProxy,
        LocalMiss,
        Interrupted,
        CacheAccess,
        Acquisition,
    };

    Cause cause;
    QString detail;

    [[nodiscard]] bool retryAutomatically() const {
        return cause == Cause::CacheAccess || cause == Cause::Acquisition;
    }

    friend bool operator==(const ScreenshotOcrAssetFailure&,
                           const ScreenshotOcrAssetFailure&) = default;
};

struct ScreenshotOcrAssetStatus {
    ScreenshotOcrAssetPhase phase = ScreenshotOcrAssetPhase::Unchecked;
    QString component = {};
    qint64 receivedBytes = 0;
    qint64 totalBytes = 0;
    std::optional<ScreenshotOcrAssetFailure> failure = {};
};

struct ScreenshotOcrResolvedAssets {
    ScreenshotOcrModelType modelType = ScreenshotOcrModelType::Small;
    QString modelId;
    QString runtimeVersion;
    QString runtimeDirectory;
    QString processPath;
    QString detectorModelPath;
    QString recognizerModelPath;
    QString dictionaryPath;
    bool offline = false;
    QString paragraphModelPath;

    [[nodiscard]] bool valid() const;
};

class ScreenshotOcrAssets final : public QObject {
    Q_OBJECT

  public:
    struct Options {
        // The trusted descriptor and optional offline payload live here.
        QString offlineRoot;
        // Downloaded, application-managed components live here.
        QString cacheRoot;
        QString proxyUrl;
        ScreenshotOcrModelType modelType = ScreenshotOcrModelType::Small;
        // Optional test hooks. Production uses the built-in HTTPS downloader
        // and minizip-ng extractor.
        std::function<bool(const QString& url, const QString& destination, QString* error)>
            downloadOverride = {};
        std::function<bool(const QString& archive, const QString& destination, QString* error)>
            extractOverride = {};
        // macOS ships executable code with the app. Empty selects offlineRoot/../..
        // (the executable directory containing assets/ocr).
        QString bundledRuntimeRoot = {};
        // Executable code must come from the immutable application payload.
        bool requireBundledRuntime = false;
        // Acquire only the runtime and the independent paragraph model.
        bool paragraphGrouping = false;
    };

    explicit ScreenshotOcrAssets(Options options, QObject* parent = nullptr);
    ~ScreenshotOcrAssets() override;

    // Cache-only preparation may also select an available local model.
    void prepare(bool allowDownload = true, bool tryCachedFallback = false);
    void setProxyUrl(const QString& proxyUrl);
    void setModelType(ScreenshotOcrModelType modelType);

  signals:
    void statusChanged(const ScreenshotOcrAssetStatus& status);
    void ready(const ScreenshotOcrResolvedAssets& assets);
    void failed(const ScreenshotOcrAssetFailure& failure);

  private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

Q_DECLARE_METATYPE(ScreenshotOcrAssetFailure)
Q_DECLARE_METATYPE(ScreenshotOcrAssetStatus)
Q_DECLARE_METATYPE(ScreenshotOcrResolvedAssets)

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTOCRASSETS_H
