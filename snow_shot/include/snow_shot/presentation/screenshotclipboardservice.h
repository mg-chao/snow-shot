#ifndef SNOW_SHOT_PRESENTATION_SCREENSHOTCLIPBOARDSERVICE_H
#define SNOW_SHOT_PRESENTATION_SCREENSHOTCLIPBOARDSERVICE_H

#include "snow_shot/presentation/screenshotimagerowsource.h"
#include "snow_shot/presentation/screenshotclipboardplacement.h"
#include "snow_shot/presentation/screenshotclipboardappearance.h"
#include "snow_shot/presentation/screenshotimagefileservice.h"

#include <QByteArray>
#include <QImage>
#include <QString>

#include <QtGlobal>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

class QClipboard;
class QMimeData;
class QObject;
class QUrl;
struct ScreenshotClipboardPayloadTestAccess;
struct ScreenshotClipboardCommitState;
struct ScreenshotClipboardCommitScopeState;

class ScreenshotClipboardPayload final {
  public:
    ScreenshotClipboardPayload() = default;
    ~ScreenshotClipboardPayload();

    ScreenshotClipboardPayload(const ScreenshotClipboardPayload&) = delete;
    ScreenshotClipboardPayload& operator=(const ScreenshotClipboardPayload&) = delete;
    ScreenshotClipboardPayload(ScreenshotClipboardPayload&& other) noexcept;
    ScreenshotClipboardPayload& operator=(ScreenshotClipboardPayload&& other) noexcept;

    [[nodiscard]] bool isValid() const;
    [[nodiscard]] const QByteArray& pngBytes() const {
        return m_pngBytes;
    }
    [[nodiscard]] const QByteArray& appearanceBytes() const {
        return m_appearanceBytes;
    }
    [[nodiscard]] const QByteArray& placementBytes() const {
        return m_placementBytes;
    }
    [[nodiscard]] const QString& filePath() const {
        return m_filePath;
    }

  private:
    friend class ScreenshotClipboardService;
    friend struct ScreenshotClipboardPayloadTestAccess;

    void reset() noexcept;
    void confirmFilePublication();

#if defined(Q_OS_WIN) || defined(_WIN32)
    void* m_dibHandle = nullptr;
    void* m_pngHandle = nullptr;
    void* m_placementHandle = nullptr;
    void* m_appearanceHandle = nullptr;
    void* m_fileHandle = nullptr;
#endif
    QByteArray m_pngBytes;
    QByteArray m_placementBytes;
    QByteArray m_appearanceBytes;
    QString m_filePath;
    std::function<void()> m_filePublished;
};

enum class ScreenshotClipboardCommitFailure {
    None,
    Cancelled,
    InvalidPayload,
    ClipboardUnavailable,
    Busy,
    ClearFailed,
    PublishFailed,
};

struct ScreenshotClipboardCommitResult final {
    ScreenshotClipboardCommitFailure failure = ScreenshotClipboardCommitFailure::None;
    quint32 nativeError = 0;
    int attempts = 0;
    // A newer request took precedence before this publication reached the clipboard.
    bool superseded = false;
    // Valid for published() results, even when the platform's first revision is zero.
    std::optional<quint64> publishedRevision = std::nullopt;

    // Supersession is a successful no-op; inspect superseded when actual publication matters.
    [[nodiscard]] bool succeeded() const {
        return failure == ScreenshotClipboardCommitFailure::None;
    }
    // User-visible completion (closing a capture or marking an edit exported) needs a real write.
    [[nodiscard]] bool published() const {
        return succeeded() && !superseded;
    }
    [[nodiscard]] QString errorString() const;
    [[nodiscard]] static QString writeFailureMessage();
};

class ScreenshotClipboardCommitHandle final {
  public:
    ScreenshotClipboardCommitHandle() = default;

    void cancel() const;
    [[nodiscard]] bool isValid() const;
    [[nodiscard]] bool isCancellationRequested() const;
    [[nodiscard]] bool isFinished() const;

  private:
    friend class ScreenshotClipboardService;
    friend class ScreenshotClipboardCommitScope;
    explicit ScreenshotClipboardCommitHandle(std::shared_ptr<ScreenshotClipboardCommitState> state);
    std::shared_ptr<ScreenshotClipboardCommitState> m_state;
};

class ScreenshotClipboardService final {
  public:
    using PublicationId = quint64;
    using CommitCompletion = std::function<void(ScreenshotClipboardCommitResult)>;

    // Reserve before an immediate Qt clipboard write or before asynchronous preparation.
    // Carry the ID through a delayed commit so request order wins over completion order.
    [[nodiscard]] static PublicationId reservePublication() {
        const auto id = deferPublication();
        claimPublication(id);
        return id;
    }
    // On the GUI thread, also protect delayed work against writes by other clipboard users.
    [[nodiscard]] static PublicationId reservePublication(QClipboard* clipboard);
    // Same GUI-thread revision used by guarded writes, without reading the clipboard payload.
    [[nodiscard]] static quint64 clipboardRevision(QClipboard* clipboard);
    [[nodiscard]] static bool publicationCurrent(PublicationId id);
    // A native/Qt write can synchronously notify observers before its baseline is updated.
    [[nodiscard]] static bool publicationInProgress(PublicationId id);
    // Queued on the receiver's thread when a newer reservation or a clipboard write
    // retires this request. The receiver must also check before each irreversible step.
    static void observePublication(PublicationId id, QObject* receiver,
                                   std::function<void()> invalidated);
    // On the GUI thread, retire a reservation made with reservePublication(clipboard).
    static void cancelPublication(PublicationId id);
    // Order a clipboard follow-up at action time. It takes precedence over older requests
    // only once it attempts to publish, so an unsuccessful primary action has no effect.
    [[nodiscard]] static PublicationId deferPublication() {
        return s_publicationSequence.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    [[nodiscard]] static bool publicationSuperseded(PublicationId id) {
        return id < s_latestPublicationId.load(std::memory_order_acquire);
    }
    // Immediate UI copies make one attempt now. Contended native writes retry on the event loop.
    [[nodiscard]] static ScreenshotClipboardCommitHandle
    publishMimeData(QClipboard* clipboard, QObject* receiver, std::unique_ptr<QMimeData> mime,
                    PublicationId id, CommitCompletion completion);

    // Callers snapshot image export settings before scheduling asynchronous preparation.
    [[nodiscard]] static ScreenshotClipboardPayload
    prepare(const ScreenshotImageRowSource& source, ScreenshotImageEncodingOptions encoding = {},
            std::optional<ScreenshotClipboardPlacement> placement = {},
            std::optional<ScreenshotClipboardAppearance> appearance = {});
    [[nodiscard]] static ScreenshotClipboardPayload
    prepareImage(const QImage& image, ScreenshotImageEncodingOptions encoding = {},
                 std::optional<ScreenshotClipboardPlacement> placement = {},
                 std::optional<ScreenshotClipboardAppearance> appearance = {});
    // The supplied PNG must encode the same sRGB pixels as the source, using the
    // requested export settings. This only prepares native clipboard representations.
    [[nodiscard]] static ScreenshotClipboardPayload
    prepareEncoded(const ScreenshotImageRowSource& source, const QByteArray& png,
                   std::optional<ScreenshotClipboardPlacement> placement = {},
                   std::optional<ScreenshotClipboardAppearance> appearance = {});
    // Duplicate native ownership for simultaneous consumers without producing image rows again.
    [[nodiscard]] static ScreenshotClipboardPayload
    clonePrepared(const ScreenshotClipboardPayload& payload);
    // Keep staged files alive through the write. The optional callback runs when the clipboard
    // accepts the file or a listener reads its URL during publication, even if it then replaces
    // the clipboard contents or closes the receiver.
    [[nodiscard]] static ScreenshotClipboardPayload withFile(ScreenshotClipboardPayload payload,
                                                             const QString& path,
                                                             std::function<void()> published = {});
    [[nodiscard]] static ScreenshotClipboardCommitHandle commit(QClipboard* clipboard,
                                                                QObject* receiver,
                                                                ScreenshotClipboardPayload payload,
                                                                CommitCompletion completion);
    [[nodiscard]] static ScreenshotClipboardCommitHandle
    commit(QClipboard* clipboard, QObject* receiver, ScreenshotClipboardPayload payload,
           PublicationId publicationId, CommitCompletion completion);
    [[nodiscard]] static ScreenshotClipboardCommitHandle
    commitMimeData(QClipboard* clipboard, QObject* receiver, QMimeData* mimeData,
                   CommitCompletion completion);
    [[nodiscard]] static ScreenshotClipboardCommitHandle
    commitMimeData(QClipboard* clipboard, QObject* receiver, QMimeData* mimeData,
                   PublicationId publicationId, CommitCompletion completion);
    // The transfer callback keeps staged files alive during attempts and runs if their URLs reach
    // the clipboard or a synchronous reader, even if the receiver is destroyed during the write.
    [[nodiscard]] static ScreenshotClipboardCommitHandle
    commitFileUrls(QClipboard* clipboard, QObject* receiver, const QList<QUrl>& urls,
                   PublicationId publicationId, CommitCompletion completion,
                   std::function<void()> transferred);
    [[nodiscard]] static bool publish(QClipboard* clipboard, ScreenshotClipboardPayload payload);
    [[nodiscard]] static bool publishImage(QClipboard* clipboard, const QImage& image,
                                           ScreenshotImageEncodingOptions encoding = {});

  private:
    static ScreenshotClipboardCommitHandle
    startMimeCommit(QClipboard* clipboard, QObject* receiver, std::unique_ptr<QMimeData> mime,
                    PublicationId id, CommitCompletion completion, bool immediate,
                    std::function<void()> filesTransferred = {});
    static bool claimPublication(PublicationId id);

    inline static std::atomic<PublicationId> s_publicationSequence{0};
    inline static std::atomic<PublicationId> s_latestPublicationId{0};
};

// Owns cancellation for a set of publications on the GUI thread. Terminal operations
// leave the scope before notifying their receivers. Cancellation and destruction
// suppress remaining callbacks; the scope can be reused after cancelAll().
class ScreenshotClipboardCommitScope final {
  public:
    ScreenshotClipboardCommitScope() = default;
    ~ScreenshotClipboardCommitScope();
    ScreenshotClipboardCommitScope(const ScreenshotClipboardCommitScope&) = delete;
    ScreenshotClipboardCommitScope& operator=(const ScreenshotClipboardCommitScope&) = delete;

    [[nodiscard]] ScreenshotClipboardCommitHandle
    commit(QClipboard* clipboard, QObject* receiver, ScreenshotClipboardPayload payload,
           ScreenshotClipboardService::CommitCompletion completion,
           ScreenshotClipboardService::PublicationId publicationId = 0);
    [[nodiscard]] ScreenshotClipboardCommitHandle
    commitMimeData(QClipboard* clipboard, QObject* receiver, QMimeData* mimeData,
                   ScreenshotClipboardService::CommitCompletion completion,
                   ScreenshotClipboardService::PublicationId publicationId = 0);
    void cancelAll();
    [[nodiscard]] qsizetype pendingCount() const;

  private:
    void track(const ScreenshotClipboardCommitHandle& handle);
    std::shared_ptr<ScreenshotClipboardCommitScopeState> m_state;
};

#endif // SNOW_SHOT_PRESENTATION_SCREENSHOTCLIPBOARDSERVICE_H
