#include "snow_shot/storage/internalpaths.h"
#include "snow_shot/app/singleinstancecoordinator.h"
#include "snow_shot/app/distribution.h"
#include "snow_shot/app/edition.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QThread>
#include <QtEndian>
#include <QUuid>

#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace snow_shot::app {
#ifdef Q_OS_WIN
void SingleInstanceCoordinator::PrimaryReservation::CloseKernelHandle::operator()(
    void* handle) const {
    CloseHandle(handle);
}
#endif
namespace {
using Reservation = SingleInstanceCoordinator::PrimaryReservation;

constexpr int kMaximumRequestBytes = 1024 * 1024;
constexpr qsizetype kMaximumRememberedRequests = 4096;
constexpr int kLegacyProtocolVersion = 1;
constexpr int kReceiptProtocolVersion = 2;
constexpr int kStartupForwardingTimeout = 30000;

QString instanceIdentity() {
    QString identityText = QDir::homePath() + u'|' + QCoreApplication::organizationName() + u'|' +
                           QCoreApplication::applicationName();
    if (distribution::isStoreManaged())
        identityText += u'|' + distribution::installationIdentity();
    const QByteArray identity = identityText.toUtf8();
    return QString::fromLatin1(
        QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex().left(24));
}

QString instanceName() {
    return QStringLiteral("snow-shot-") + instanceIdentity();
}

QString primaryLockPath(const QString& root, const QString& name) {
    if (root.isEmpty() || !QDir::isAbsolutePath(root))
        return {};
    return QDir(root).filePath(name + QStringLiteral(".lock"));
}

QString startupLockPath(const QString& ownershipPath) {
    return ownershipPath + QStringLiteral(".startup");
}

std::unique_ptr<QLockFile> makeLock(const QString& path) {
    auto lock = std::make_unique<QLockFile>(path);
    lock->setStaleLockTime(0);
    return lock;
}

std::unique_ptr<QLockFile> makePrimaryLock(const QString& path) {
    if (path.isEmpty() || !QDir().mkpath(QFileInfo(path).absolutePath()))
        return {};
    return makeLock(path);
}

std::unique_ptr<QLockFile> makeStartupLock(const QLockFile& owner) {
    auto startup = makeLock(startupLockPath(owner.fileName()));
    if (!startup->tryLock(0))
        return {};
    return startup;
}

enum class Ownership { Acquired, Busy, Unavailable };

Ownership claimFile(QLockFile& file) {
    if (file.tryLock(0) || (file.error() == QLockFile::LockFailedError &&
                            file.removeStaleLockFile() && file.tryLock(0)))
        return Ownership::Acquired;
    return file.error() == QLockFile::LockFailedError ? Ownership::Busy : Ownership::Unavailable;
}

#ifdef Q_OS_WIN
// The presence of the kernel object is the lease. Waiting on a mutex would
// allow recursive acquisition on the same thread. Closing the last handle
// also releases the lease on a crash, without a shared disk location.
Ownership claimName(const QString& name, Reservation::Handle& lease) {
    const auto object = QStringLiteral("Global\\") + name;
    SetLastError(ERROR_SUCCESS);
    Reservation::Handle handle(
        CreateMutexExW(nullptr, reinterpret_cast<LPCWSTR>(object.utf16()), 0, SYNCHRONIZE));
    const auto error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS || (!handle && error == ERROR_ACCESS_DENIED))
        return Ownership::Busy;
    if (!handle)
        return Ownership::Unavailable;
    lease = std::move(handle);
    return Ownership::Acquired;
}

QString startupName(const QString& name) {
    return name + QStringLiteral("-starting");
}
#endif

Ownership tryOwn(Reservation& reservation, const QString& name) {
    if (reservation)
        return Ownership::Acquired;
#ifdef Q_OS_WIN
    reservation.previousOwnership.reset();
    Reservation::Handle lease;
    const auto result = claimName(name, lease);
    if (result != Ownership::Acquired)
        return result;
#endif
    // On Windows the named lease arbitrates across installations before we probe a
    // portable root. A sender only needs a file lock if it can become the primary.
    const auto& paths = storage::storageLayout();
    if (!reservation.ownership)
        reservation.ownership = makePrimaryLock(primaryLockPath(paths.runtimeDirectory, name));
    if (!reservation.ownership)
        return Ownership::Unavailable;
#ifdef Q_OS_WIN
    // A running pre-mutex release already created its runtime directory. Coordinate
    // in both directions there, without provisioning AppData for a portable launch.
    const auto& previousRoot = paths.previousRuntimeDirectory;
    const auto previousPath = primaryLockPath(previousRoot, name);
    std::unique_ptr<QLockFile> previous;
    if (!previousPath.isEmpty() && QDir(previousRoot).exists() &&
        previousPath.compare(reservation.ownership->fileName(), Qt::CaseInsensitive) != 0) {
        previous = makeLock(previousPath);
        const auto status = claimFile(*previous);
        if (status != Ownership::Acquired) {
            // An unwritable system directory alone must not disable portable startup.
            if (status == Ownership::Busy || QFileInfo::exists(previousPath)) {
                reservation.previousOwnership = std::move(previous);
                return Ownership::Busy;
            }
            previous.reset();
        }
    }
#endif
    const auto status = claimFile(*reservation.ownership);
    if (status != Ownership::Acquired)
        return status;
#ifdef Q_OS_WIN
    reservation.instance = std::move(lease);
    reservation.previousOwnership = std::move(previous);
#endif
    return Ownership::Acquired;
}

void markPrimaryStarting(Reservation& reservation, const QString& name) {
#ifdef Q_OS_WIN
    claimName(startupName(name), reservation.starting);
    if (reservation.previousOwnership)
        reservation.previousStartup = makeStartupLock(*reservation.previousOwnership);
#else
    Q_UNUSED(name);
#endif
    reservation.startup = makeStartupLock(*reservation.ownership);
}

const QLockFile* blockingLock(const Reservation& reservation) {
#ifdef Q_OS_WIN
    if (reservation.previousOwnership)
        return reservation.previousOwnership.get();
#endif
    return reservation.ownership.get();
}

bool primaryIsStarting(const QString& name, const QLockFile* ownership) {
#ifdef Q_OS_WIN
    const auto object = QStringLiteral("Global\\") + startupName(name);
    Reservation::Handle marker(
        OpenMutexW(SYNCHRONIZE, FALSE, reinterpret_cast<LPCWSTR>(object.utf16())));
    if (marker)
        return true;
#else
    Q_UNUSED(name);
#endif
    if (!ownership)
        return false;
    const QLockFile startup(startupLockPath(ownership->fileName()));
    qint64 starterPid = 0;
    QString starterHost;
    if (!startup.getLockInfo(&starterPid, &starterHost, nullptr))
        return false;
    qint64 ownerPid = 0;
    QString ownerHost;
    return ownership->getLockInfo(&ownerPid, &ownerHost, nullptr) && ownerPid == starterPid &&
           ownerHost == starterHost;
}

QByteArray requestPayload(const QStringList& arguments, const QString& requestId,
                          int protocolVersion) {
    QJsonArray argumentArray;
    for (const QString& argument : arguments) {
        argumentArray.push_back(argument);
    }
    QJsonObject request{
        {QStringLiteral("version"), protocolVersion},
        {QStringLiteral("arguments"), argumentArray},
        {QStringLiteral("activate"), true},
    };
    if (protocolVersion == kReceiptProtocolVersion)
        request.insert(QStringLiteral("requestId"), requestId);
    return QJsonDocument(request).toJson(QJsonDocument::Compact);
}

QByteArray framedPayload(const QByteArray& payload) {
    QByteArray frame;
    frame.resize(static_cast<qsizetype>(sizeof(quint32)) + payload.size());
    qToBigEndian(static_cast<quint32>(payload.size()), frame.data());
    std::copy(payload.cbegin(), payload.cend(), frame.begin() + sizeof(quint32));
    return frame;
}

bool writeFrame(QLocalSocket& socket, const QByteArray& frame,
                const std::function<int()>& remaining) {
    if (socket.write(frame) != frame.size())
        return false;
    while (socket.bytesToWrite() > 0) {
        const int timeout = remaining();
        if (timeout <= 0 || !socket.waitForBytesWritten(timeout))
            return false;
    }
    return true;
}
} // namespace

SingleInstanceCoordinator::SingleInstanceCoordinator(QObject* parent)
    : SingleInstanceCoordinator({}, parent) {}

SingleInstanceCoordinator::SingleInstanceCoordinator(PrimaryReservation reservation,
                                                     QObject* parent)
    : QObject(parent), m_legacyServerName(instanceName()),
      m_receiptServerName(m_legacyServerName + QStringLiteral("-v2")),
      m_reservation(std::move(reservation)) {}

SingleInstanceCoordinator::~SingleInstanceCoordinator() {
    stopAcceptingLaunchRequests();
}

SingleInstanceCoordinator::PrimaryReservation SingleInstanceCoordinator::reservePrimaryLock() {
    const auto name = instanceName();
    PrimaryReservation reservation;
    if (tryOwn(reservation, name) != Ownership::Acquired)
        return {};
    markPrimaryStarting(reservation, name);
    return reservation;
}

SingleInstanceResult SingleInstanceCoordinator::forwardOrReserve(const QStringList& arguments,
                                                                 PrimaryReservation& reservation) {
    if (reservation)
        return {SingleInstanceOutcome::Primary, {}};
    SingleInstanceCoordinator sender;
    auto result = sender.claimOrForward(arguments, defaultForwardingTimeout);
    if (result.outcome == SingleInstanceOutcome::Primary) {
        markPrimaryStarting(sender.m_reservation, sender.m_legacyServerName);
        reservation = std::move(sender.m_reservation);
    }
    return result;
}

void SingleInstanceCoordinator::finishPrimaryStartup() {
    m_reservation.startup.reset();
#ifdef Q_OS_WIN
    m_reservation.previousStartup.reset();
    m_reservation.starting.reset();
#endif
}

SingleInstanceResult
SingleInstanceCoordinator::acquireOrForward(const QStringList& arguments,
                                            int forwardingTimeoutMilliseconds) {
    if (m_primary)
        return {SingleInstanceOutcome::Primary, {}};
    if (!m_reservation) {
        auto result = claimOrForward(arguments, forwardingTimeoutMilliseconds);
        if (result.outcome != SingleInstanceOutcome::Primary)
            return result;
    }
    QString error;
    if (!startServer(&error)) {
        m_reservation = {};
        return {SingleInstanceOutcome::Failed, error};
    }
    m_primary = true;
    return {SingleInstanceOutcome::Primary, {}};
}

SingleInstanceResult SingleInstanceCoordinator::claimOrForward(const QStringList& arguments,
                                                               int forwardingTimeoutMilliseconds) {
    const QString requestId = QUuid::createUuid().toString(QUuid::Id128);
    int forwardTimeoutMilliseconds = std::max(1, forwardingTimeoutMilliseconds);
    QElapsedTimer timer;
    timer.start();
    QString forwardError;
    bool receiptRequired = false;
    do {
        const auto ownership = tryOwn(m_reservation, m_legacyServerName);
        if (ownership == Ownership::Acquired)
            return {SingleInstanceOutcome::Primary, {}};
        if (ownership == Ownership::Unavailable)
            return {
                SingleInstanceOutcome::Failed,
                QStringLiteral("Cannot create the single-instance lock in %1").arg(lockFilePath())};
        const int remaining = forwardTimeoutMilliseconds - static_cast<int>(timer.elapsed());
        if (remaining > 0) {
            const auto forwarded = forwardRequest(arguments, requestId, std::min(500, remaining),
                                                  receiptRequired, &forwardError);
            if (forwarded == ForwardResult::Forwarded)
                return {SingleInstanceOutcome::Forwarded, {}};
            if (forwarded == ForwardResult::Failed)
                break;
        }
        // A reserved primary may still be initializing before it can acknowledge IPC.
        // Match both locks so a marker from a previous owner cannot extend the wait.
        if (forwardTimeoutMilliseconds < kStartupForwardingTimeout &&
            primaryIsStarting(m_legacyServerName, blockingLock(m_reservation))) {
            forwardTimeoutMilliseconds = kStartupForwardingTimeout;
        }
        QThread::msleep(25);
    } while (timer.elapsed() < forwardTimeoutMilliseconds);

    const auto* lock = blockingLock(m_reservation);
    if (!lock)
        return {SingleInstanceOutcome::Failed, forwardError};
    qint64 processId = 0;
    QString hostName;
    QString applicationName;
    static_cast<void>(lock->getLockInfo(&processId, &hostName, &applicationName));
    return {
        SingleInstanceOutcome::Failed,
        QStringLiteral("Another Snow Shot process owns the storage lock but could not be "
                       "contacted (PID %1 on %2, %3), %4")
            .arg(processId)
            .arg(hostName, applicationName, forwardError),
    };
}

void SingleInstanceCoordinator::stopAcceptingLaunchRequests() {
    m_acceptingRequests = false;
    finishPrimaryStartup();
    // Close the legacy endpoint first: a stopping modern primary must never look legacy-only.
    for (auto* server : {m_legacyServer.get(), m_receiptServer.get()}) {
        if (!server)
            continue;
        server->close();
        while (server->hasPendingConnections()) {
            if (auto* socket = server->nextPendingConnection()) {
                socket->abort();
                socket->deleteLater();
            }
        }
    }
    const auto clients = std::exchange(m_clients, {});
    for (auto* socket : clients) {
        QObject::disconnect(socket, nullptr, this, nullptr);
        socket->abort();
        socket->deleteLater();
    }
}

bool SingleInstanceCoordinator::isPrimary() const {
    return m_primary;
}

QString SingleInstanceCoordinator::lockFilePath() const {
    if (m_reservation.ownership)
        return m_reservation.ownership->fileName();
    return primaryLockPath(storage::storageLayout().runtimeDirectory, m_legacyServerName);
}

void SingleInstanceCoordinator::setLaunchRequestAdmission(
    std::function<bool(const QStringList&)> admission) {
    m_admission = std::move(admission);
}

void SingleInstanceCoordinator::setLaunchRequestHandler(
    std::function<void(const QStringList&)> handler) {
    m_handler = std::move(handler);
    if (!m_handler) {
        return;
    }
    const QVector<QStringList> pending = std::move(m_pendingRequests);
    m_pendingRequests.clear();
    for (const QStringList& arguments : pending) {
        m_handler(arguments);
    }
}

bool SingleInstanceCoordinator::startServer(QString* error) {
    const auto listen = [this, error](const QString& name, int protocolVersion,
                                      std::unique_ptr<QLocalServer>& server) {
        QLocalServer::removeServer(name);
        server = std::make_unique<QLocalServer>(this);
        // A normal launch must be able to activate an elevated instance of the same
        // user. Windows' default pipe ACL can grant access only to administrators.
        server->setSocketOptions(QLocalServer::UserAccessOption);
        auto* endpoint = server.get();
        connect(endpoint, &QLocalServer::newConnection, this, [this, endpoint, protocolVersion] {
            acceptConnections(endpoint, protocolVersion);
        });
        if (!endpoint->listen(name)) {
            if (error)
                *error = QStringLiteral("Unable to start the single-instance IPC server: ") +
                         endpoint->errorString();
            return false;
        }
        return true;
    };
    // The endpoint itself advertises receipt support without dispatching a capability probe.
    // Publish it before the legacy endpoint so readiness cannot cause a protocol downgrade.
    if (!listen(m_receiptServerName, kReceiptProtocolVersion, m_receiptServer) ||
        !listen(m_legacyServerName, kLegacyProtocolVersion, m_legacyServer)) {
        stopAcceptingLaunchRequests();
        m_legacyServer.reset();
        m_receiptServer.reset();
        return false;
    }
    m_acceptingRequests = true;
    return true;
}

SingleInstanceCoordinator::ForwardResult
SingleInstanceCoordinator::forwardRequest(const QStringList& arguments, const QString& requestId,
                                          int timeoutMilliseconds, bool& receiptRequired,
                                          QString* error) const {
    QByteArray payload = requestPayload(arguments, requestId, kReceiptProtocolVersion);
    if (payload.size() > kMaximumRequestBytes) {
        if (error != nullptr) {
            *error = QStringLiteral("The launch request is too large");
        }
        return ForwardResult::Failed;
    }
    QElapsedTimer timer;
    timer.start();
    const auto remaining = [&] {
        return std::max(0, timeoutMilliseconds - static_cast<int>(timer.elapsed()));
    };
    QLocalSocket receiptSocket;
    QLocalSocket legacySocket;
    QLocalSocket* selectedSocket = &receiptSocket;
    const auto connectReceipts = [&] {
        receiptSocket.connectToServer(m_receiptServerName, QIODevice::ReadWrite);
        return receiptSocket.waitForConnected(std::min(100, remaining()));
    };
    const auto receiptsUnavailable = [&] {
        return !receiptRequired && (receiptSocket.error() == QLocalSocket::ServerNotFoundError ||
                                    receiptSocket.error() == QLocalSocket::ConnectionRefusedError);
    };
    int protocolVersion = kReceiptProtocolVersion;
    if (!connectReceipts()) {
        // Only an absent endpoint permits legacy delivery. A busy, inaccessible, or
        // unresponsive modern endpoint retains its receipt contract on every retry.
        if (!receiptsUnavailable()) {
            if (error)
                *error = receiptSocket.errorString();
            return ForwardResult::Retry;
        }
        if (remaining() <= 0)
            return ForwardResult::Retry;
        legacySocket.connectToServer(m_legacyServerName, QIODevice::ReadWrite);
        if (!legacySocket.waitForConnected(std::min(100, remaining()))) {
            if (error)
                *error = legacySocket.errorString();
            return ForwardResult::Retry;
        }
        // A modern primary may have published both endpoints between our first probe and
        // the legacy connection. Recheck before sending any launch data on that connection.
        if (remaining() <= 0)
            return ForwardResult::Retry;
        receiptSocket.abort();
        if (!connectReceipts()) {
            if (!receiptsUnavailable()) {
                if (error)
                    *error = receiptSocket.errorString();
                return ForwardResult::Retry;
            }
            selectedSocket = &legacySocket;
            protocolVersion = kLegacyProtocolVersion;
            payload = requestPayload(arguments, {}, protocolVersion);
        }
    }
    // Keep this contract across attempts, even if the endpoint disappears after a write.
    if (protocolVersion == kReceiptProtocolVersion)
        receiptRequired = true;
    if (remaining() <= 0)
        return ForwardResult::Retry;
    auto& socket = *selectedSocket;
    const bool written = writeFrame(socket, framedPayload(payload), remaining);
    if (protocolVersion == kLegacyProtocolVersion) {
        // A legacy primary cannot deduplicate retries or acknowledge dispatch. Once a
        // write starts, never resend it, even if completion of that write is uncertain.
        if (error && !written)
            *error = socket.errorString();
        if (written)
            socket.disconnectFromServer();
        return written ? ForwardResult::Forwarded : ForwardResult::Failed;
    }
    if (written) {
        QByteArray receipt;
        while (timer.elapsed() < timeoutMilliseconds) {
            receipt.append(socket.readAll());
            if (receipt.size() >= static_cast<qsizetype>(sizeof(quint32))) {
                const auto size = qFromBigEndian<quint32>(receipt.constData());
                if (size == 0 || size > 1024)
                    break;
                if (receipt.size() >= static_cast<qsizetype>(sizeof(quint32)) + size) {
                    const auto response =
                        QJsonDocument::fromJson(receipt.mid(sizeof(quint32), size)).object();
                    if (response.value(QStringLiteral("version")).toInt() ==
                            kReceiptProtocolVersion &&
                        response.value(QStringLiteral("requestId")).toString() == requestId &&
                        response.value(QStringLiteral("accepted")).isBool()) {
                        if (response.value(QStringLiteral("accepted")).toBool())
                            return ForwardResult::Forwarded;
                        if (error)
                            *error = QStringLiteral(
                                "The primary application refused the launch request");
                        return ForwardResult::Failed;
                    }
                    break;
                }
            }
            if (!socket.waitForReadyRead(remaining()))
                break;
        }
    }
    if (error != nullptr) {
        *error =
            QStringLiteral("The primary application did not acknowledge the launch request: ") +
            socket.errorString();
    }
    return ForwardResult::Retry;
}

void SingleInstanceCoordinator::acceptConnections(QLocalServer* server, int protocolVersion) {
    while (m_acceptingRequests && server != nullptr && server->hasPendingConnections()) {
        QLocalSocket* socket = server->nextPendingConnection();
        if (socket == nullptr) {
            continue;
        }
        m_clients.insert(socket);
        connect(socket, &QLocalSocket::disconnected, this,
                [this, socket] { m_clients.remove(socket); });
        connect(socket, &QObject::destroyed, this, [this, socket] { m_clients.remove(socket); });
        socket->setProperty("snowShotLaunchBuffer", QByteArray());
        connect(socket, &QLocalSocket::readyRead, this,
                [this, socket, protocolVersion]() { readSocket(socket, protocolVersion); });
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        readSocket(socket, protocolVersion);
    }
}

void SingleInstanceCoordinator::readSocket(QLocalSocket* socket, int protocolVersion) {
    if (socket == nullptr || !m_acceptingRequests) {
        return;
    }
    QByteArray buffer = socket->property("snowShotLaunchBuffer").toByteArray();
    buffer += socket->readAll();
    for (;;) {
        if (buffer.size() < static_cast<qsizetype>(sizeof(quint32))) {
            break;
        }
        const quint32 payloadSize = qFromBigEndian<quint32>(buffer.constData());
        if (payloadSize == 0 || payloadSize > kMaximumRequestBytes) {
            socket->disconnectFromServer();
            buffer.clear();
            break;
        }
        const qsizetype frameSize = static_cast<qsizetype>(sizeof(quint32)) + payloadSize;
        if (buffer.size() < frameSize) {
            break;
        }
        const QByteArray payload = buffer.mid(sizeof(quint32), payloadSize);
        buffer.remove(0, frameSize);
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(payload, &parseError);
        const QJsonObject object = document.object();
        if (parseError.error != QJsonParseError::NoError || !document.isObject() ||
            object.value(QStringLiteral("version")).toInt() != protocolVersion ||
            !object.value(QStringLiteral("arguments")).isArray() ||
            !object.value(QStringLiteral("activate")).toBool()) {
            continue;
        }
        QStringList arguments;
        bool valid = true;
        for (const QJsonValue& value : object.value(QStringLiteral("arguments")).toArray()) {
            if (!value.isString()) {
                valid = false;
                break;
            }
            arguments.push_back(value.toString());
        }
        const auto requestIdValue = object.value(QStringLiteral("requestId"));
        const QString requestId = requestIdValue.toString();
        if ((protocolVersion == kReceiptProtocolVersion || !requestIdValue.isUndefined()) &&
            (!requestIdValue.isString() || requestId.isEmpty() || requestId.size() > 64))
            valid = false;
        if (valid) {
            const bool duplicate = !requestId.isEmpty() && m_receivedRequestIds.contains(requestId);
            bool accepted = duplicate;
            if (!duplicate) {
                try {
                    const auto admission = m_admission;
                    accepted = !admission || admission(arguments);
                } catch (...) {
                    accepted = false;
                }
            }
            if (accepted && !duplicate) {
                if (!requestId.isEmpty()) {
                    m_receivedRequestIds.insert(requestId);
                    m_requestOrder.enqueue(requestId);
                    if (m_requestOrder.size() > kMaximumRememberedRequests)
                        m_receivedRequestIds.remove(m_requestOrder.dequeue());
                }
                dispatchRequest(std::move(arguments));
            }
            if (!m_acceptingRequests)
                break;
            if (requestId.isEmpty())
                continue;
            const auto receipt =
                framedPayload(QJsonDocument(QJsonObject{
                                                {QStringLiteral("version"), protocolVersion},
                                                {QStringLiteral("accepted"), accepted},
                                                {QStringLiteral("requestId"), requestId},
                                            })
                                  .toJson(QJsonDocument::Compact));
            socket->write(receipt);
            socket->flush();
        }
    }
    socket->setProperty("snowShotLaunchBuffer", buffer);
}

void SingleInstanceCoordinator::dispatchRequest(QStringList arguments) {
    emit launchRequestReceived(arguments);
    if (m_handler) {
        m_handler(arguments);
    } else {
        m_pendingRequests.push_back(std::move(arguments));
    }
}
} // namespace snow_shot::app
