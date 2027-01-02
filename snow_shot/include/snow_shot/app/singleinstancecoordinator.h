#ifndef SNOW_SHOT_APP_SINGLEINSTANCECOORDINATOR_H
#define SNOW_SHOT_APP_SINGLEINSTANCECOORDINATOR_H

#include <QObject>
#include <QLockFile>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QQueue>
#include <QSet>

#include <functional>
#include <memory>

class QLocalServer;
class QLocalSocket;

namespace snow_shot::app {
enum class SingleInstanceOutcome {
    Primary,
    Forwarded,
    Failed,
};

struct SingleInstanceResult {
    SingleInstanceOutcome outcome = SingleInstanceOutcome::Failed;
    QString error;
};

class SingleInstanceCoordinator final : public QObject {
    Q_OBJECT

  public:
    struct PrimaryReservation {
#ifdef Q_OS_WIN
        struct CloseKernelHandle {
            void operator()(void* handle) const;
        };
        using Handle = std::unique_ptr<void, CloseKernelHandle>;
        // Declared first so the IPC identity stays reserved until the local locks close.
        Handle instance;
        Handle starting;
        // Earlier standalone builds only consult the shared runtime lock files.
        std::unique_ptr<QLockFile> previousOwnership;
        std::unique_ptr<QLockFile> previousStartup;
#endif
        std::unique_ptr<QLockFile> ownership;
        std::unique_ptr<QLockFile> startup;

        explicit operator bool() const {
            return ownership && ownership->isLocked();
        }
    };

    explicit SingleInstanceCoordinator(QObject* parent = nullptr);
    explicit SingleInstanceCoordinator(PrimaryReservation reservation, QObject* parent = nullptr);
    ~SingleInstanceCoordinator() override;

    // Reserve primary startup before QApplication. The IPC servers start in acquireOrForward.
    [[nodiscard]] static PrimaryReservation reservePrimaryLock();
    // A core-only sender can become the next primary. Carry ownership across Qt teardown
    // without publishing a server that cannot dispatch requests yet.
    [[nodiscard]] static SingleInstanceResult forwardOrReserve(const QStringList& arguments,
                                                               PrimaryReservation& reservation);
    void finishPrimaryStartup();
    // Modern primaries acknowledge receipt IDs on a versioned endpoint. Legacy primaries
    // retain one-way forwarding, with no retry once a write has started.
    static constexpr int defaultForwardingTimeout = 1500;
    [[nodiscard]] SingleInstanceResult
    acquireOrForward(const QStringList& arguments,
                     int forwardingTimeoutMilliseconds = defaultForwardingTimeout);
    [[nodiscard]] bool isPrimary() const;
    [[nodiscard]] QString lockFilePath() const;
    [[nodiscard]] bool hasPendingLaunchRequests() const {
        return !m_pendingRequests.isEmpty();
    }
    void setLaunchRequestHandler(std::function<void(const QStringList&)> handler);
    // Synchronous inspection before dispatch/receipt; must not dispatch or pump events.
    // Rejected intent is never queued or remembered.
    // Legacy senders remain one-way and cannot observe a refusal.
    void setLaunchRequestAdmission(std::function<bool(const QStringList&)> admission);
    // Reject new requests before the event loop stops, while retaining storage ownership
    // until destruction. Receipt-capable senders retry against the replacement.
    void stopAcceptingLaunchRequests();

  signals:
    void launchRequestReceived(const QStringList& arguments);

  private:
    enum class ForwardResult { Forwarded, Retry, Failed };

    [[nodiscard]] SingleInstanceResult claimOrForward(const QStringList& arguments,
                                                      int forwardingTimeoutMilliseconds);
    [[nodiscard]] bool startServer(QString* error);
    [[nodiscard]] ForwardResult forwardRequest(const QStringList& arguments,
                                               const QString& requestId, int timeoutMilliseconds,
                                               bool& receiptRequired, QString* error) const;
    void acceptConnections(QLocalServer* server, int protocolVersion);
    void readSocket(QLocalSocket* socket, int protocolVersion);
    void dispatchRequest(QStringList arguments);

    QString m_legacyServerName;
    QString m_receiptServerName;
    PrimaryReservation m_reservation;
    std::unique_ptr<QLocalServer> m_receiptServer;
    std::unique_ptr<QLocalServer> m_legacyServer;
    std::function<void(const QStringList&)> m_handler;
    std::function<bool(const QStringList&)> m_admission;
    QVector<QStringList> m_pendingRequests;
    QSet<QLocalSocket*> m_clients;
    QSet<QString> m_receivedRequestIds;
    QQueue<QString> m_requestOrder;
    bool m_primary = false;
    bool m_acceptingRequests = false;
};
} // namespace snow_shot::app

#endif // SNOW_SHOT_APP_SINGLEINSTANCECOORDINATOR_H
