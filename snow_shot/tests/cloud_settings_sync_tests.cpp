// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/app/accountsessionservice.h"
#include "snow_shot/app/cloudsettingssyncservice.h"
#include "snow_shot/network/snowshotapiclient.h"
#include "snow_shot/storage/cloudsyncconfiguration.h"
#include "snow_shot/storage/configurationschema.h"
#include "snow_shot/storage/configurationstore.h"
#include "snow_shot/storage/exporttasks.h"
#include "snow_shot/storage/radialmenusettings.h"
#include "snow_shot/presentation/translationpagecontroller.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUrlQuery>

#include <cstdlib>
#include <functional>
#include <iostream>
#include <thread>
#include <utility>

void runCloudSettingsLayoutTests();

namespace {
using namespace Qt::StringLiterals;
using snow_shot::app::AccountSessionService;
using snow_shot::app::CloudSettingsSyncService;
using snow_shot::storage::ConfigurationStore;
using snow_shot::storage::ConfigurationWriteOrigin;

const auto theme = u"interface/theme_mode"_s;
const auto font = u"interface/app_font_size"_s;
const auto delay = u"screenshot/delay_seconds"_s;
const auto tasks = u"export_tasks/screenshot_copy"_s;

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

void waitUntil(const std::function<bool()>& done, const char* message) {
    QElapsedTimer timer;
    timer.start();
    while (!done() && timer.elapsed() < 4000) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    require(done(), message);
}

class Service {
  public:
    QTcpServer listener;
    QMap<QString, QJsonObject> snapshots;
    QMap<QString, int> revisions;
    int reads = 0;
    int writes = 0;
    int unchanged = 0;
    int unavailable = 0;
    QString permanentlyRejectedKey;
    bool holdRead = false;
    bool holdWrite = false;
    QList<std::function<void()>> held;
    QJsonObject lastUpdate;

    Service() {
        require(listener.listen(QHostAddress::LocalHost), "fake account server listens");
        QObject::connect(&listener, &QTcpServer::newConnection, &listener, [this] {
            while (auto* connection = listener.nextPendingConnection()) {
                QObject::connect(connection, &QTcpSocket::disconnected, connection,
                                 &QObject::deleteLater);
                QObject::connect(
                    connection, &QTcpSocket::readyRead, connection,
                    [this, connection, buffer = QByteArray{}]() mutable {
                        buffer += connection->readAll();
                        const auto end = buffer.indexOf("\r\n\r\n");
                        if (end < 0)
                            return;
                        const auto headers = buffer.left(end).split('\n');
                        qsizetype size = 0;
                        QString account;
                        for (const auto& header : headers) {
                            if (header.toLower().startsWith("content-length:"))
                                size = header.mid(header.indexOf(':') + 1).trimmed().toInt();
                            if (header.startsWith("Authorization: Bearer token-"))
                                account = QString::fromUtf8(header.sliced(28).trimmed());
                        }
                        if (buffer.size() < end + 4 + size)
                            return;
                        const auto request = headers.first().split(' ');
                        const auto data =
                            QJsonDocument::fromJson(buffer.sliced(end + 4, size)).object();
                        handle(connection, request.at(0), QUrl::fromEncoded(request.at(1)), account,
                               data);
                        buffer.clear();
                    });
            }
        });
    }

    [[nodiscard]] QString origin() const {
        return u"http://127.0.0.1:"_s + QString::number(listener.serverPort());
    }

    [[nodiscard]] QString profileKey(const QString& account) const {
        return QString::fromLatin1(
            QCryptographicHash::hash(origin().toUtf8() + '\0' + account.toUtf8(),
                                     QCryptographicHash::Sha256)
                .toHex());
    }

    void set(const QString& account, const QString& key, const QJsonValue& value) {
        snapshots[account].insert(key, QJsonObject{{u"op"_s, u"set"_s}, {u"value"_s, value}});
        ++revisions[account];
    }

    [[nodiscard]] QJsonObject operation(const QString& account, const QString& key) const {
        return snapshots.value(account).value(key).toObject();
    }

    [[nodiscard]] QJsonObject lastChange(const QString& key) const {
        for (const auto group : lastUpdate.value(u"groups"_s).toArray()) {
            for (const auto change : group.toObject().value(u"changes"_s).toArray()) {
                if (change.toObject().value(u"key"_s) == key)
                    return change.toObject();
            }
        }
        return {};
    }

    [[nodiscard]] QList<QSet<QString>> lastChangeGroups() const {
        QList<QSet<QString>> groups;
        for (const auto group : lastUpdate.value(u"groups"_s).toArray()) {
            QSet<QString> keys;
            for (const auto change : group.toObject().value(u"changes"_s).toArray())
                keys.insert(change.toObject().value(u"key"_s).toString());
            groups.append(keys);
        }
        return groups;
    }

    void release() {
        const auto responses = std::exchange(held, {});
        for (const auto& respond : responses)
            respond();
    }

  private:
    static void respond(QTcpSocket* socket, int status, const QJsonObject& data) {
        if (!socket || socket->state() != QAbstractSocket::ConnectedState)
            return;
        const auto payload = QJsonDocument(QJsonObject{{u"code"_s, 0}, {u"data"_s, data}})
                                 .toJson(QJsonDocument::Compact);
        socket->write(
            "HTTP/1.1 " + QByteArray::number(status) +
            " Reply\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
            QByteArray::number(payload.size()) + "\r\n\r\n" + payload);
        socket->disconnectFromHost();
    }

    QJsonObject snapshot(const QString& account, const QString& clientRevision) {
        if (!snapshots.contains(account))
            return {{u"version"_s, 1},
                    {u"state"_s, u"missing"_s},
                    {u"revision"_s, QJsonValue()},
                    {u"platform_initialized"_s, false},
                    {u"settings"_s, QJsonObject{}}};
        const auto revision = QString::number(revisions.value(account));
        const bool matches = clientRevision == revision;
        QJsonObject data{{u"version"_s, 1},
                         {u"state"_s, matches ? u"unchanged"_s : u"snapshot"_s},
                         {u"revision"_s, revision},
                         {u"platform_initialized"_s, true}};
        if (!matches)
            data.insert(u"settings"_s, snapshots.value(account));
        else
            ++unchanged;
        return data;
    }

    QJsonObject update(const QString& account, const QJsonObject& input) {
        const bool exists = snapshots.contains(account);
        const auto expected =
            exists ? QJsonValue(QString::number(revisions.value(account))) : QJsonValue();
        if (input.value(u"base_revision"_s) != expected)
            return {{u"version"_s, 1},
                    {u"state"_s, u"conflict"_s},
                    {u"revision"_s, expected},
                    {u"platform_initialized"_s, exists}};
        QJsonArray accepted;
        QJsonArray rejected;
        bool changed = !exists;
        auto& values = snapshots[account];
        const auto resolvedValue = [](const QString& key, const QJsonObject& operation) {
            return operation.value(u"op"_s) == u"reset"_s
                       ? snow_shot::storage::ConfigurationSchema::defaultValue(key)
                       : operation.value(u"value"_s);
        };
        QMap<QString, QJsonValue> current;
        for (auto it = values.begin(); it != values.end(); ++it)
            current.insert(it.key(), resolvedValue(it.key(), it.value().toObject()));
        for (const auto group : input.value(u"groups"_s).toArray()) {
            QJsonObject operations;
            QMap<QString, QJsonValue> changes;
            QString reason;
            for (const auto raw : group.toObject().value(u"changes"_s).toArray()) {
                auto item = raw.toObject();
                const auto key = item.take(u"key"_s).toString();
                const bool ifMissing = item.take(u"if_missing"_s).toBool();
                if (reason.isEmpty()) {
                    if (key == permanentlyRejectedKey)
                        reason = u"invalid_value"_s;
                    else if (ifMissing && values.contains(key))
                        reason = u"already_present"_s;
                }
                if (!current.contains(key))
                    current.insert(key, QJsonValue::Undefined);
                operations.insert(key, item);
                changes.insert(key, resolvedValue(key, item));
            }
            if (reason.isEmpty() &&
                !snow_shot::storage::cloudSettingShortcutChangesValid(current, changes))
                reason = u"binding_conflict"_s;
            for (auto it = operations.begin(); it != operations.end(); ++it) {
                if (!reason.isEmpty()) {
                    rejected.append(QJsonObject{{u"key"_s, it.key()}, {u"reason"_s, reason}});
                } else {
                    changed = changed || values.value(it.key()) != it.value();
                    values.insert(it.key(), it.value());
                    current.insert(it.key(), changes.value(it.key()));
                    accepted.append(it.key());
                }
            }
        }
        if (changed)
            ++revisions[account];
        return {{u"version"_s, 1},
                {u"state"_s, u"applied"_s},
                {u"revision"_s, QString::number(revisions.value(account))},
                {u"platform_initialized"_s, true},
                {u"accepted"_s, accepted},
                {u"rejected"_s, rejected}};
    }

    void handle(QTcpSocket* connection, const QByteArray& method, const QUrl& url,
                const QString& account, const QJsonObject& body) {
        if (url.path() == u"/api/v2/auth/login") {
            const auto id = body.value(u"username"_s).toString();
            respond(connection, 200,
                    {{u"account_id"_s, id},
                     {u"access_token"_s, u"token-"_s + id},
                     {u"refresh_token"_s, u"refresh-"_s + id}});
            return;
        }
        if (url.path() != u"/api/v2/account/settings-sync") {
            respond(connection, 200, {});
            return;
        }
        require(!account.isEmpty(), "settings transport carries its account bearer token");
        const bool read = method == "GET";
        if (read) {
            ++reads;
            require(QUrlQuery(url).queryItemValue(u"version"_s) == u"1",
                    "GET advertises protocol version");
        } else {
            ++writes;
            lastUpdate = body;
        }
        auto send = [this, socket = QPointer(connection), read, url, account, body] {
            if (unavailable) {
                respond(socket, unavailable, {});
                return;
            }
            const auto data = read ? snapshot(account, QUrlQuery(url).queryItemValue(u"revision"_s))
                                   : update(account, body);
            respond(socket, 200, data);
        };
        if ((read && holdRead) || (!read && holdWrite))
            held.append(std::move(send));
        else
            send();
    }
};

class Device {
  public:
    QDateTime now = QDateTime::fromString(u"2025-06-15T12:00:00Z"_s, Qt::ISODate);
    ConfigurationStore store;
    SnowShotApiClient client;
    AccountSessionService account;
    CloudSettingsSyncService sync;

    Device(const QString& path, const Service& service, bool writable = true,
           int retryInitialMs = 10'000, int editDelayMs = 40)
        : store(path, true, writable, 100), client(service.origin()),
          account(client, {.persistSecrets = false}), sync(account, store,
                                                           {.editDelayMs = editDelayMs,
                                                            .trayIntervalMs = 1'800'000,
                                                            .retryInitialMs = retryInitialMs,
                                                            .observeConnectivity = false,
                                                            .utcNow = [this] { return now; }}) {}

    void signIn(const QString& id) {
        account.signIn(id, u"password"_s);
        // During an account switch the previous access token remains valid until login completes.
        waitUntil(
            [&] { return account.signedIn() && account.settingsSyncAccount().accountId == id; },
            "requested account signed in");
    }

    void signInAndSync(const QString& id) {
        signIn(id);
        waitUntil([this] { return sync.lastSuccessfulSync().isValid() && !sync.checking(); },
                  "complete the signed-in account's first sync");
    }

    void check() {
        waitUntil([this] { return !sync.checking(); }, "previous check settles");
        now = now.addSecs(7);
        sync.syncNow();
        waitUntil([this] { return sync.lastSuccessfulSync() == now && !sync.checking(); },
                  "manual check succeeds");
    }
};

void accountLifecycle(const QString& path) {
    Service service;
    service.set(u"A"_s, theme, u"dark"_s);
    service.set(u"A"_s, tasks, QJsonArray{u"auto_save"_s});
    Device device(path, service);
    require(device.store.setValue(theme, u"light"_s), "signed-out theme set");
    QCoreApplication::processEvents();
    device.sync.settingsOpened();
    device.sync.syncNow();
    require(!device.sync.checking() && service.reads == 0 && service.writes == 0 &&
                device.store.flushNow().success && device.store.cloudSyncState().isEmpty(),
            "a fresh signed-out client leaves the cloud journal empty");
    const QSet<QString> imported{theme};
    require(device.store.setValue(font, 22) &&
                device.store.applySnapshot({{theme, u"light"_s}}, 0, &imported) &&
                device.store.flushNow().success &&
                ConfigurationStore(path, true, false)
                    .cloudSyncState()
                    .value(u"signed_out_local_only"_s)
                    .toArray()
                    .contains(font),
            "a signed-out import checkpoints implicit defaults before the first account");
    service.holdRead = true;
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "first sync held");
    require(device.store.setValue(font, 17) && device.store.setValue(font, 19),
            "edits arrive during first read");
    service.holdRead = false;
    service.release();
    waitUntil(
        [&] {
            return device.sync.lastSuccessfulSync().isValid() &&
                   service.operation(u"A"_s, font).value(u"value"_s).toInt() == 19 &&
                   !device.sync.checking();
        },
        "first sync and the debounced edit succeed");
    require(device.store.value(theme) == QJsonValue(u"dark"_s), "cloud theme adopted");
    require(service.operation(u"A"_s, font).value(u"value"_s).toInt() == 19 && service.writes == 1,
            "first-session edits coalesce and survive the initial read");

    const int reads = service.reads;
    const int unchanged = service.unchanged;
    device.now = device.now.addSecs(7);
    device.sync.syncNow();
    device.sync.syncNow();
    waitUntil(
        [&] { return device.sync.lastSuccessfulSync() == device.now && !device.sync.checking(); },
        "unchanged check succeeds");
    require(service.reads == reads + 1 && service.unchanged == unchanged + 1,
            "manual clicks share one revision-only read");
    device.sync.settingsOpened();
    require(!device.sync.checking(), "Settings can reuse a recent confirmed check");

    service.holdRead = true;
    device.sync.syncNow();
    waitUntil([&] { return service.held.size() == 1; }, "manual read held");
    device.sync.setEnabled(false);
    service.set(u"A"_s, theme, u"system"_s);
    service.holdRead = false;
    service.release();
    require(!device.sync.enabled() && device.store.value(theme) == QJsonValue(u"dark"_s),
            "pausing protects local state against an earlier response");
    require(device.store.setValue(theme, u"light"_s) && device.store.setValue(delay, 8),
            "paused edits work locally");
    const auto previous = device.sync.lastSuccessfulSync();
    device.now = device.now.addSecs(7);
    device.sync.setEnabled(true);
    waitUntil([&] { return device.sync.lastSuccessfulSync() == device.now; },
              "resuming checks the latest cloud");
    require(previous < device.sync.lastSuccessfulSync() &&
                device.store.value(theme) == QJsonValue(u"system"_s) &&
                device.store.value(delay).toInt() == 8 &&
                service.operation(u"A"_s, delay).isEmpty(),
            "resuming adopts present cloud keys and preserves absent paused edits locally");
    require(device.store.setValue(delay, 8), "explicit choice of retained value");
    waitUntil([&] { return !service.operation(u"A"_s, delay).isEmpty(); },
              "re-edit admits previously paused key");

    device.account.signOut();
    require(device.store.value(theme) == QJsonValue(u"system"_s), "sign-out keeps active settings");
    require(device.store.setValue(font, device.store.value(font)) &&
                device.store.flushNow().success,
            "record an explicit signed-out choice in the independent baseline");
    require(device.store.setValue(font, device.store.value(font)) && !device.store.isDirty(),
            "repeating a signed-out choice needs no journal checkpoint");
    require(device.store.setValue(tasks, QJsonArray{u"auto_save"_s, u"upload_to_cloud"_s}),
            "only automatic upload changes while signed out");
    require(device.store.setValue(font, 21), "signed-out font change");
    device.now = device.now.addSecs(7);
    device.signIn(u"B"_s);
    waitUntil([&] { return device.sync.lastSuccessfulSync() == device.now; },
              "second account initialized");
    require(device.store.value(theme) == QJsonValue(u"light"_s) &&
                device.store.value(font).toInt() == 21,
            "new account starts from independent signed-out preferences");
    require(service.operation(u"B"_s, delay).isEmpty(),
            "first account's pending or local edits do not leak");
    require(service.operation(u"B"_s, tasks).isEmpty() &&
                device.store.value(tasks) == QJsonArray{u"upload_to_cloud"_s},
            "the device keeps automatic upload and excludes the previous account's export tasks");
}

void unchangedChecksShareNextFlush(const QString& path) {
    Service service;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return device.sync.lastSuccessfulSync().isValid() && !device.sync.checking(); },
              "first sync reaches its durable checkpoint");
    const auto persistedTime = [&] {
        const ConfigurationStore reloaded(path, true, false);
        const auto state = reloaded.cloudSyncState();
        const auto profile = state.value(u"profiles"_s)
                                 .toObject()
                                 .value(state.value(u"owner"_s).toString())
                                 .toObject();
        return QDateTime::fromString(profile.value(u"last_success"_s).toString(),
                                     Qt::ISODateWithMs);
    };
    const auto first = device.sync.lastSuccessfulSync();
    require(persistedTime() == first, "a substantive sync persists its success time");
    QFile file(path);
    require(file.open(QIODevice::ReadWrite) &&
                file.setFileTime(QDateTime::fromMSecsSinceEpoch(1'600'000'000'000LL),
                                 QFileDevice::FileModificationTime),
            "mark the last configuration write before polling");
    file.close();
    const auto modified = QFileInfo(path).lastModified();
    const int unchanged = service.unchanged;
    device.check();
    device.check();
    require(service.unchanged == unchanged + 2 && device.sync.lastSuccessfulSync() > first &&
                !device.store.isDirty() && persistedTime() == first &&
                QFileInfo(path).lastModified() == modified,
            "unchanged checks advance live status without rewriting configuration");
    require(device.store.flushNow().success && persistedTime() == device.now,
            "an explicit shutdown checkpoint includes the latest check time");
    device.check();
    const auto localKey = u"screen_recording/enable_microphone"_s;
    require(device.store.setValue(localKey, !device.store.value(localKey).toBool()),
            "a device-only preference schedules a normal save");
    waitUntil([&] { return !device.store.isDirty(); }, "normal debounced save completes");
    require(persistedTime() == device.now, "the normal save includes the deferred timestamp");
}

void signOutDuringStorageMove(const QString& path) {
    Service service;
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();
    require(device.store.setValue(font, 27), "edit immediately before suspending storage");
    device.store.suspendWrites(true);
    device.account.signOut();
    require(device.store.flushNow().success, "checkpoint accepted edits during suspension");
    const ConfigurationStore checkpoint(path, true, false);
    const auto state = checkpoint.cloudSyncState();
    const auto owner = state.value(u"owner"_s).toString();
    const auto profile = state.value(u"profiles"_s).toObject().value(owner).toObject();
    const auto pending = profile.value(u"pending"_s).toObject().value(font).toObject();
    require(!owner.isEmpty() && checkpoint.value(font).toInt() == 27 &&
                pending.value(u"operation"_s).toObject().value(u"value"_s).toInt() == 27,
            "the checkpoint keeps the preference and its original account's pending intent");
    device.store.suspendWrites(false);
    waitUntil([&] { return !device.store.isDirty(); }, "resumed storage persists sign-out");
    require(ConfigurationStore(path, true, false)
                .cloudSyncState()
                .value(u"owner"_s)
                .toString()
                .isEmpty(),
            "the deferred sign-out is saved after writes resume");
}

void workerEditsAcrossSignOut(const QString& path) {
    Service service;
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();
    std::thread writer([&] {
        require(device.store.setValue(font, 27), "worker commits a setting for account A");
    });
    writer.join();
    device.account.signOut();
    device.signIn(u"B"_s);
    device.check();
    require(device.store.value(font) == device.store.defaultValue(font) &&
                service.operation(u"B"_s, font).isEmpty(),
            "a worker write before sign-out cannot seed the next account");
    device.account.signOut();
    device.signIn(u"A"_s);
    device.check();
    require(device.store.value(font).toInt() == 27 && service.operation(u"A"_s, font).isEmpty(),
            "sign-out retains the worker edit in its original account's local profile");

    device.sync.setEnabled(false);
    std::thread pausedWriter(
        [&] { require(device.store.setValue(delay, 8), "worker edits a paused profile"); });
    pausedWriter.join();
    device.sync.setEnabled(true);
    device.check();
    require(device.store.value(delay).toInt() == 8 && service.operation(u"A"_s, delay).isEmpty(),
            "a queued edit made while paused stays local after enabling sync");
}

void workerEditDuringSnapshot(const QString& path) {
    Service service;
    service.set(u"A"_s, font, 22);
    service.holdRead = true;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "initial snapshot is in flight");
    bool edited = false;
    for (auto* reply : device.account.findChildren<QNetworkReply*>()) {
        if (reply->url().path().endsWith(u"/settings-sync")) {
            QObject::connect(reply, &QIODevice::readyRead, reply, [&] {
                if (std::exchange(edited, true))
                    return;
                std::thread writer(
                    [&] { require(device.store.setValue(font, 27), "worker edits font"); });
                writer.join();
            });
        }
    }
    service.holdRead = false;
    service.release();
    waitUntil(
        [&] {
            return edited && service.operation(u"A"_s, font).value(u"value"_s).toInt() == 27 &&
                   !device.sync.checking();
        },
        "the first snapshot preserves and uploads the concurrent edit");
    require(device.store.value(font).toInt() == 27, "the device and cloud agree after the upload");
}

void workerCheckpointSurvivesRestart(const QString& path) {
    Service service;
    {
        Device device(path, service);
        device.signIn(u"A"_s);
        device.check();
        std::thread writer([&] {
            require(device.store.setValue(font, 27) && device.store.flushNow().success,
                    "worker checkpoints its edit before the owner thread can process events");
        });
        writer.join();
    }
    Device restarted(path, service);
    restarted.signIn(u"A"_s);
    restarted.check();
    require(restarted.store.value(font).toInt() == 27 &&
                service.operation(u"A"_s, font).value(u"value"_s).toInt() == 27,
            "restart restores and uploads the worker's checkpointed preference");
}

void ocrModelDownloadOrigin(const QString& path) {
    const auto model = u"text_recognition/model_type"_s;
    Service service;
    service.set(u"A"_s, model, u"medium"_s);
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();
    const auto deferredOnDisk = [&] {
        ConfigurationStore checkpoint(path, true, false);
        return CloudSettingsSyncService::shouldDeferOcrModelDownload(checkpoint);
    };
    require(deferredOnDisk(), "a synchronized OCR model remains deferred across restart");
    require(device.store.setValue(model, u"medium"_s) && device.store.flushNow().success &&
                !deferredOnDisk(),
            "explicit model selection restores local hot start across restart");
}

void restorePausedAccount(const QString& path) {
    Service service;
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();
    device.sync.setEnabled(false);
    require(device.store.setValue(font, 24), "paused account chooses a font size");
    device.account.signOut();
    device.signIn(u"B"_s);
    device.check();
    require(device.store.setValue(font, 18), "second account chooses a different font size");
    device.account.signOut();
    device.store.suspendWrites(true);
    const int reads = service.reads;
    const int writes = service.writes;
    device.signIn(u"A"_s);
    require(!device.sync.enabled() && device.store.value(font).toInt() == 18,
            "profile restoration waits for writable storage");
    device.store.suspendWrites(false);
    waitUntil([&] { return device.store.value(font).toInt() == 24 && !device.store.isDirty(); },
              "resuming writes restores and persists the paused account's local settings");
    require(service.reads == reads && service.writes == writes,
            "restoring a paused account does not contact the sync endpoint");
}

namespace pdf_sync {
const auto paper = u"screenshot/pdf_page_size"_s;
const auto orientation = u"screenshot/pdf_orientation"_s;
const QJsonObject reset{{u"op"_s, u"reset"_s}};

void legacyPdfSync(const QString& path) {
    Service service;
    {
        Device previous(path, service);
        previous.signInAndSync(u"A"_s);
        const auto owner = previous.store.cloudSyncState().value(u"owner"_s).toString();
        previous.account.signOut();
        auto journal = previous.store.cloudSyncState();
        journal[u"profiles"_s] = QJsonObject{
            {owner, QJsonObject{{u"joined"_s, true},
                                {u"values"_s, QJsonObject{{paper, u"a4_landscape"_s}}}}}};
        require(previous.store.setCloudSyncState(journal) && previous.store.flushNow().success,
                "persist the legacy account's combined PDF preset");
    }
    service.holdRead = true;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the initial PDF settings read");
    require(device.store.value(paper) == u"a4"_s &&
                device.store.value(orientation) == u"landscape"_s,
            "restore the legacy PDF profile even when the cloud is unavailable");
    service.holdRead = false;
    service.release();
    device.check();
    service.set(u"A"_s, paper, u"a4_portrait"_s);
    device.check();
    require(device.store.value(orientation) == u"portrait"_s,
            "project a changed legacy preset over the restored account settings");
    service.set(u"A"_s, paper, u"a4_landscape"_s);
    device.check();
    require(device.store.value(paper) == u"a4"_s &&
                device.store.value(orientation) == u"landscape"_s,
            "legacy cloud A4 landscape splits into paper and orientation");
    service.snapshots[u"A"_s].insert(paper, reset);
    ++service.revisions[u"A"_s];
    device.check();
    require(device.store.value(paper) == u"a4"_s &&
                device.store.value(orientation) == u"portrait"_s &&
                service.operation(u"A"_s, orientation).isEmpty(),
            "a legacy remote reset restores portrait A4 without writing a new cloud record");
    service.set(u"A"_s, orientation, u"landscape"_s);
    device.check();
    require(device.store.value(orientation) == u"landscape"_s,
            "an independent orientation takes precedence over a paper reset");
    service.set(u"A"_s, paper, u"a4_landscape"_s);
    service.set(u"A"_s, orientation, u"portrait"_s);
    device.check();
    require(device.store.value(orientation) == u"portrait"_s,
            "an explicit cloud orientation wins over an older combined preset");
}

void removedPresetOrientation(const QString& firstPath, const QString& secondPath) {
    Service service;
    service.set(u"A"_s, paper, u"a4_landscape"_s);
    Device first(firstPath, service);
    first.signInAndSync(u"A"_s);
    require(first.store.value(orientation) == u"landscape"_s, "inherit the old preset");

    service.set(u"A"_s, paper, u"image_size"_s);
    first.check();
    require(first.store.value(orientation) == first.store.defaultValue(orientation),
            "an older client switching to image size relinquishes the preset's orientation");
    require(first.store.setValue(paper, u"letter"_s), "leave image-sized paper");
    first.check();
    Device second(secondPath, service);
    second.signInAndSync(u"A"_s);
    require(service.operation(u"A"_s, orientation).isEmpty() &&
                second.store.value(paper) == u"letter"_s &&
                second.store.value(orientation) == first.store.value(orientation),
            "both devices agree on Letter without uploading an explicit orientation");
}

void choosePrivatePortrait(Device& device) {
    device.sync.setEnabled(false);
    require(device.store.setValue(orientation, u"portrait"_s), "choose a device-only orientation");
    device.sync.setEnabled(true);
    device.check();
    require(device.store.value(orientation) == u"portrait"_s,
            "an implicit cloud orientation does not replace a private choice");
}

void replaceLegacyPdfPaper(const QString& firstPath, const QString& secondPath,
                           bool privateOrientation) {
    Service service;
    service.set(u"A"_s, paper, u"a4_landscape"_s);
    Device first(firstPath, service);
    first.signInAndSync(u"A"_s);
    require(first.store.value(orientation) == u"landscape"_s &&
                service.operation(u"A"_s, orientation).isEmpty(),
            "reading the combined preset leaves the server free to accept older clients' edits");
    if (privateOrientation)
        choosePrivatePortrait(first);
    require(first.store.setValue(paper, u"letter"_s), "replace only the paper size");
    first.check();
    require(service.lastChangeGroups().contains(QSet<QString>{paper, orientation}) &&
                service.lastChange(orientation).value(u"if_missing"_s).toBool(),
            "replace the preset and preserve its implicit orientation in one conditional group");
    require(first.store.value(orientation) == (privateOrientation ? u"portrait"_s : u"landscape"_s),
            "splitting the cloud preset preserves the device's orientation");

    Device second(secondPath, service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(paper) == u"letter"_s &&
                second.store.value(orientation) == u"landscape"_s,
            "a new device receives the same landscape Letter page");
}

void privateOrientationAfterRestart(const QString& path, bool concurrentOrientation) {
    Service service;
    service.set(u"A"_s, paper, u"a4_landscape"_s);
    {
        Device device(path, service);
        device.signInAndSync(u"A"_s);
        choosePrivatePortrait(device);
        service.holdWrite = true;
        require(device.store.setValue(paper, u"letter"_s), "replace only the paper size");
        waitUntil([&] { return service.held.size() == 1; }, "checkpoint the conditional upload");
    }
    // An independent write of the same orientation makes the whole group conflict.
    if (concurrentOrientation)
        service.set(u"A"_s, orientation, u"landscape"_s);
    service.holdWrite = false;
    service.release();
    const int writes = service.writes;
    Device restored(path, service);
    restored.signInAndSync(u"A"_s);
    restored.check();
    require(service.operation(u"A"_s, paper).value(u"value"_s) == u"letter"_s &&
                service.operation(u"A"_s, orientation).value(u"value"_s) == u"landscape"_s,
            "the cloud retains landscape Letter after restart");
    if (concurrentOrientation) {
        require(restored.store.value(orientation) == u"landscape"_s &&
                    service.lastChange(orientation).isEmpty(),
                "a genuine remote orientation wins and only paper is retried");
    } else {
        require(restored.store.value(orientation) == u"portrait"_s && service.writes == writes,
                "a lost reply preserves the private orientation without replaying the upload");
    }
}

void concurrentPdfOrientation(const QString& path) {
    Service service;
    service.set(u"A"_s, paper, u"a4_landscape"_s);
    service.holdRead = true;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the first PDF settings read");
    require(device.store.setValue(paper, u"letter"_s), "change the paper during the first read");
    service.holdRead = false;
    service.holdWrite = true;
    service.release();
    waitUntil([&] { return service.held.size() == 1; }, "hold the paper replacement");
    require(device.store.value(orientation) == u"landscape"_s,
            "a pending paper edit still inherits the original preset's orientation");
    service.set(u"A"_s, orientation, u"portrait"_s);
    service.holdWrite = false;
    service.release();
    device.check();
    require(service.lastChange(orientation).isEmpty() &&
                service.operation(u"A"_s, paper).value(u"value"_s) == u"letter"_s &&
                device.store.value(orientation) == u"portrait"_s,
            "retry the paper change without replacing a concurrently set orientation");
}

void savePendingPreset(const QString& path, const Service& service, const QJsonObject& operation) {
    const auto base = service.operation(u"A"_s, paper);
    const bool seed = base.isEmpty();
    const auto value = operation.value(u"value"_s).toString(u"a4_portrait"_s);
    const QJsonObject edit{
        {u"sequence"_s, u"1"_s},
        {u"operation"_s, operation},
        {u"base"_s, seed ? QJsonValue() : QJsonValue(base)},
        {u"if_missing"_s, seed},
        {u"fallback"_s, seed ? QJsonValue(u"a4_portrait"_s) : base.value(u"value"_s)}};
    const QJsonObject profile{{u"joined"_s, true},
                              {u"read"_s, true},
                              {u"confirmed"_s, service.snapshots.value(u"A"_s)},
                              {u"values"_s, QJsonObject{{paper, value}}},
                              {u"sequence"_s, u"1"_s},
                              {u"pending"_s, QJsonObject{{paper, edit}}}};
    const QJsonObject journal{{u"version"_s, snow_shot::storage::cloudSyncJournalVersion},
                              {u"profiles"_s, QJsonObject{{service.profileKey(u"A"_s), profile}}}};
    ConfigurationStore store(path, true, true);
    require(store.setCloudSyncState(journal) && store.flushNow().success,
            "checkpoint a pending PDF edit from before the orientation setting existed");
}

void coalescedPendingPreset(const QString& path, const QString& base, const QString& replacement) {
    Service service;
    if (!base.isEmpty())
        service.set(u"A"_s, paper, base);
    savePendingPreset(path, service, {{u"op"_s, u"set"_s}, {u"value"_s, u"a4_landscape"_s}});
    service.holdRead = true;
    {
        Device device(path, service);
        device.signIn(u"A"_s);
        waitUntil([&] { return service.held.size() == 1; }, "hold the legacy profile's read");
        require(device.store.setValue(paper, u"letter"_s) &&
                    device.store.setValue(paper, replacement) &&
                    device.store.value(orientation) == u"landscape"_s &&
                    device.store.flushNow().success,
                "checkpoint successive paper changes before the pending preset can upload");
    }
    service.holdRead = false;
    service.release();
    Device restored(path, service);
    restored.signInAndSync(u"A"_s);
    require(restored.store.value(paper) == replacement &&
                restored.store.value(orientation) == u"landscape"_s &&
                service.operation(u"A"_s, paper).value(u"value"_s) == replacement &&
                service.operation(u"A"_s, orientation).value(u"value"_s) == u"landscape"_s &&
                service.lastChangeGroups().contains(QSet<QString>{paper, orientation}) &&
                !service.lastChange(paper).value(u"if_missing"_s).toBool() &&
                service.lastChange(orientation).value(u"if_missing"_s).toBool(),
            "the pending preset's orientation follows the latest paper through restart");
}

void pendingPresetConflict(const QString& path, const QString& replacement,
                           const QString& expectedPaper) {
    Service service;
    service.set(u"A"_s, paper, u"image_size"_s);
    savePendingPreset(path, service, {{u"op"_s, u"set"_s}, {u"value"_s, u"a4_landscape"_s}});
    service.holdWrite = true;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the migrated preset upload");
    require(device.store.value(orientation) == u"landscape"_s &&
                service.lastChangeGroups().contains(QSet<QString>{paper, orientation}) &&
                service.lastChange(paper).value(u"value"_s) == u"a4"_s &&
                service.lastChange(orientation).value(u"value"_s) == u"landscape"_s &&
                service.lastChange(orientation).value(u"if_missing"_s).toBool(),
            "a queued preset uploads both settings as one conditional group");
    service.set(u"A"_s, paper, replacement);
    service.holdWrite = false;
    service.release();
    device.check();
    require(device.store.value(paper) == expectedPaper &&
                device.store.value(orientation) == u"portrait"_s &&
                service.operation(u"A"_s, paper).value(u"value"_s) == replacement &&
                service.operation(u"A"_s, orientation).isEmpty(),
            "a concurrent preset change discards the entire older edit, including its orientation");
}

void pendingReset(const QString& path) {
    Service service;
    service.set(u"A"_s, paper, u"a4_landscape"_s);
    savePendingPreset(path, service, reset);
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    require(device.store.value(paper) == u"a4"_s &&
                device.store.value(orientation) == u"portrait"_s &&
                service.lastChangeGroups().contains(QSet<QString>{paper, orientation}) &&
                service.operation(u"A"_s, paper) == reset &&
                service.operation(u"A"_s, orientation) == reset,
            "a queued legacy reset resets both defaults instead of inheriting landscape");
}

void pendingPresetRestart(const QString& path) {
    Service service;
    service.set(u"A"_s, paper, u"a4_portrait"_s);
    savePendingPreset(path, service, {{u"op"_s, u"set"_s}, {u"value"_s, u"a4_landscape"_s}});
    service.holdWrite = true;
    {
        Device device(path, service);
        device.signIn(u"A"_s);
        waitUntil([&] { return service.held.size() == 1; }, "checkpoint the migrated upload");
        require(device.store.value(orientation) == u"landscape"_s,
                "the pending preset takes precedence over the confirmed preset");
    }
    service.holdWrite = false;
    service.release();
    const int writes = service.writes;
    Device restored(path, service);
    restored.signInAndSync(u"A"_s);
    require(service.writes == writes &&
                service.operation(u"A"_s, paper).value(u"value"_s) == u"a4"_s &&
                service.operation(u"A"_s, orientation).value(u"value"_s) == u"landscape"_s &&
                restored.store.value(orientation) == u"landscape"_s,
            "a committed preset with a lost reply survives restart without another upload");
}

void imageSizeProfiles(const QString& path, const QString& otherPath) {
    Service service;
    service.set(u"A"_s, paper, u"a4_landscape"_s);
    const QJsonObject imageSize{{paper, u"image_size"_s}};
    const QJsonObject existing{{u"joined"_s, true}, {u"values"_s, imageSize}};
    {
        const QJsonObject journal{
            {u"version"_s, snow_shot::storage::cloudSyncJournalVersion},
            {u"signed_out"_s, imageSize},
            {u"profiles"_s, QJsonObject{{service.profileKey(u"B"_s), existing}}}};
        ConfigurationStore store(path, true, true);
        require(store.setCloudSyncState(journal) && store.flushNow().success,
                "persist legacy image-sized paper in an account and the signed-out baseline");
    }
    Device device(path, service);
    // B has a saved profile. C starts from the independent signed-out preferences.
    for (const auto& account : {u"B"_s, u"C"_s}) {
        device.signIn(u"A"_s);
        device.check();
        require(device.store.value(orientation) == u"landscape"_s, "A uses landscape");
        service.set(account, paper, u"image_size"_s);
        service.holdRead = true;
        device.signIn(account);
        waitUntil([&] { return service.held.size() == 1; }, "hold the new account's read");
        require(device.store.value(paper) == u"image_size"_s &&
                    device.store.value(orientation) == device.store.defaultValue(orientation),
                "image-sized profiles restore the default orientation before the first read");
        service.holdRead = false;
        service.release();
        device.check();
        require(device.store.setValue(paper, u"letter"_s), "select standard paper");
        device.check();
        require(service.operation(account, orientation).isEmpty(),
                "restoring the default orientation does not create an explicit cloud choice");
    }
    Device other(otherPath, service);
    other.signInAndSync(u"C"_s);
    require(other.store.value(paper) == u"letter"_s &&
                device.store.value(orientation) == other.store.value(orientation),
            "both devices use the same direction after leaving image-sized paper");
}

void run(const QTemporaryDir& temp) {
    legacyPdfSync(temp.filePath(u"pdf.json"_s));
    coalescedPendingPreset(temp.filePath(u"pdf-coalesced.json"_s), u"a4_portrait"_s, u"legal"_s);
    coalescedPendingPreset(temp.filePath(u"pdf-seed.json"_s), {}, u"legal"_s);
    coalescedPendingPreset(temp.filePath(u"pdf-same-size.json"_s), u"image_size"_s,
                           u"image_size"_s);
    removedPresetOrientation(temp.filePath(u"pdf-removed.json"_s),
                             temp.filePath(u"pdf-removed-other.json"_s));
    privateOrientationAfterRestart(temp.filePath(u"pdf-private-restart.json"_s), false);
    privateOrientationAfterRestart(temp.filePath(u"pdf-private-conflict.json"_s), true);
    replaceLegacyPdfPaper(temp.filePath(u"pdf-first.json"_s), temp.filePath(u"pdf-second.json"_s),
                          false);
    replaceLegacyPdfPaper(temp.filePath(u"pdf-private.json"_s), temp.filePath(u"pdf-new.json"_s),
                          true);
    concurrentPdfOrientation(temp.filePath(u"pdf-concurrent.json"_s));
    pendingPresetConflict(temp.filePath(u"pdf-conflict.json"_s), u"a4_portrait"_s, u"a4"_s);
    pendingPresetConflict(temp.filePath(u"pdf-letter.json"_s), u"letter"_s, u"letter"_s);
    pendingReset(temp.filePath(u"pdf-reset.json"_s));
    pendingPresetRestart(temp.filePath(u"pdf-restart.json"_s));
    imageSizeProfiles(temp.filePath(u"pdf-accounts.json"_s), temp.filePath(u"pdf-other.json"_s));
}
} // namespace pdf_sync

void colorPickerDisplayModeSync(const QString& firstPath, const QString& secondPath) {
    const auto key = u"screenshot_ui/color_picker_display_mode"_s;
    const auto hide = u"always_hide"_s;
    const auto follow = u"follow_guide_visibility"_s;
    Service service;
    {
        Device previous(firstPath, service);
        previous.signInAndSync(u"A"_s);
        const auto owner = previous.store.cloudSyncState().value(u"owner"_s).toString();
        previous.account.signOut();
        auto state = previous.store.cloudSyncState();
        state[u"profiles"_s] = QJsonObject{
            {owner, QJsonObject{{u"joined"_s, true}, {u"values"_s, QJsonObject{{key, hide}}}}}};
        require(!owner.isEmpty() && previous.store.setCloudSyncState(state) &&
                    previous.store.flushNow().success,
                "save an account profile from before the picker upgrade");
    }
    service.set(u"A"_s, key, hide);
    service.holdRead = true;
    Device first(firstPath, service);
    first.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the initial picker settings read");
    require(first.store.value(key) == hide, "preserve the cached Always hide choice offline");
    service.holdRead = false;
    service.release();
    first.check();
    require(first.store.value(key) == hide && first.store.setValue(key, follow),
            "an existing Always hide choice must survive sync until explicitly changed");
    first.check();
    require(service.operation(u"A"_s, key).value(u"value"_s) == follow,
            "Follow guide visibility must sync as its own choice");
    Device second(secondPath, service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(key) == follow && second.store.setValue(key, hide),
            "a second device can switch from Follow guide visibility to Always hide");
    second.check();
    first.check();
    require(first.store.value(key) == hide, "Always hide must sync back unchanged");
}

void restoreImportedGlobalMouseBindings(const QString& path) {
    const auto copy = u"global_mouse/screenshot_copy"_s;
    const auto recording = u"global_mouse/screen_recording"_s;
    const QJsonObject shared{{u"activation_key"_s, u"shift"_s},
                             {u"mouse_button"_s, u"left_drag"_s}};
    Service service;
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    device.sync.setEnabled(false);
    const QSet<QString> imported{copy, recording};
    require(device.store.applySnapshot({{copy, shared}, {recording, shared}}, 0, &imported),
            "a paused account can import a profile with duplicate gestures");
    device.account.signOut();
    device.signInAndSync(u"B"_s);
    require(device.store.value(recording) == QJsonObject{},
            "the imported gestures stay with their account");
    device.account.signOut();
    device.signIn(u"A"_s);
    require(!device.sync.enabled() && device.store.value(copy) == shared &&
                device.store.value(recording) == shared,
            "pre-existing duplicate gestures must not block account restoration");
}

void globalShortcutResetSync(const QString& firstPath, const QString& secondPath) {
    const auto screenshot = u"global_shortcuts/screenshot"_s;
    const auto recording = u"global_shortcuts/screen_record"_s;
    Service service;
    Device first(firstPath, service);
    first.signInAndSync(u"A"_s);
    const auto original = first.store.defaultValue(screenshot);
    const QJsonArray retained{QJsonObject{{u"portable"_s, u"F8"_s}}};
    auto reassigned = original.toArray();
    reassigned.append(retained.first());
    require(first.store.setValues({{screenshot, QJsonArray{}}, {recording, reassigned}}),
            "give recording the default Screenshot shortcut and a second shortcut");
    first.check();
    Device second(secondPath, service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(recording) == reassigned &&
                second.store.value(screenshot) == QJsonArray{},
            "the second device receives both recording shortcuts");

    require(first.store.setValue(screenshot, original, ConfigurationWriteOrigin::Reset),
            "reset Screenshot without manually releasing the recording shortcut");
    first.check();
    second.check();
    require(service.operation(u"A"_s, screenshot).value(u"op"_s) == u"reset"_s &&
                service.operation(u"A"_s, recording).value(u"op"_s) == u"set"_s,
            "only the selected category should use a cloud reset");
    for (const auto* device : {&first, &second}) {
        require(device->store.value(screenshot) == original &&
                    device->store.value(recording) == retained,
                "sync must preserve the other recording shortcut on both devices");
    }
}

#ifndef Q_OS_MACOS
void globalMouseResetSync(const QString& firstPath, const QString& secondPath) {
    const auto copy = u"global_mouse/screenshot_copy"_s;
    const auto save = u"global_mouse/screenshot_save"_s;
    const auto recording = u"global_mouse/screen_recording"_s;
    Service service;
    Device first(firstPath, service);
    first.signInAndSync(u"A"_s);
    const auto gesture = first.store.defaultValue(copy);
    const QJsonObject custom{{u"activation_key"_s, u"shift"_s},
                             {u"mouse_button"_s, u"left_drag"_s}};
    require(first.store.setValues({{copy, QJsonObject{}}, {recording, gesture}, {save, custom}}),
            "move the default Copy gesture to recording and customize Save");
    first.check();
    Device second(secondPath, service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(recording) == gesture && second.store.value(copy) == QJsonObject{} &&
                second.store.value(save) == custom,
            "the second device receives the reassignment");

    const QMap<QString, QJsonValue> defaults{{copy, gesture},
                                             {save, first.store.defaultValue(save)}};
    const auto before = first.store.snapshot();
    require(!first.store.setValues(defaults) && first.store.snapshot() == before,
            "manual edits must still reject duplicate gestures");

    require(first.store.setValues(defaults, ConfigurationWriteOrigin::Reset),
            "reset the section and release the recording gesture together");
    first.check();
    second.check();
    require(service.operation(u"A"_s, copy).value(u"op"_s) == u"reset"_s &&
                service.operation(u"A"_s, save).value(u"op"_s) == u"reset"_s &&
                service.operation(u"A"_s, recording).value(u"op"_s) == u"clear"_s,
            "the server must accept the section reset and the explicit recording clear");
    for (const auto* device : {&first, &second}) {
        require(device->store.value(copy) == gesture &&
                    device->store.value(recording) == QJsonObject{} &&
                    device->store.value(save) == QJsonObject{},
                "the successful reset must survive sync on both devices");
    }
}
#endif

void drawingCursorModeSync(const QString& firstPath, const QString& secondPath) {
    const auto key = u"drawing/crosshair_cursor_type"_s;
    Service service;
    Device first(firstPath, service);
    first.signInAndSync(u"A"_s);
    require(first.store.value(key) == u"stroke_preview"_s && first.store.setValue(key, u"plain"_s),
            "change the default stroke preview to a plain crosshair");
    first.check();
    Device second(secondPath, service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(key) == u"plain"_s &&
                second.store.setValue(key, u"brush_tip_preview"_s),
            "the second device receives the plain crosshair and can choose the brush tip");
    second.check();
    first.check();
    require(first.store.value(key) == u"brush_tip_preview"_s,
            "the brush tip choice syncs back to the first device");
}

void drawingCursorModeOnUpgrade(const QString& path) {
    const auto key = u"drawing/crosshair_cursor_type"_s;
    const auto tip = u"brush_tip_preview"_s;
    Service service;
    {
        // Sign-out leaves A's cursor on the device. The older baseline and B's cache lack it.
        const QJsonObject profiles{
            {service.profileKey(u"A"_s), QJsonObject{{u"values"_s, QJsonObject{{key, tip}}}}},
            {service.profileKey(u"B"_s), QJsonObject{{u"joined"_s, true}}}};
        const QJsonObject journal{{u"version"_s, snow_shot::storage::cloudSyncJournalVersion},
                                  {u"signed_out"_s, QJsonObject{}},
                                  {u"profiles"_s, profiles}};
        ConfigurationStore store(path, true, true);
        require(store.setCloudSyncState(journal, {{key, tip}}) && store.flushNow().success,
                "persist a sync journal with no signed-out cursor preference");
    }

    Device device(path, service);
    const auto fallback = device.store.defaultValue(key);
    device.signInAndSync(u"A"_s);
    require(device.store.value(key) == tip, "A retains its brush tip");
    device.account.signOut();
    service.holdRead = true;
    device.signIn(u"B"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold B's first cursor sync");
    require(device.store.value(key) == fallback,
            "a cached account restores the default cursor before the cloud responds");
    service.holdRead = false;
    service.release();
    device.check();
    require(device.store.value(key) == fallback && service.operation(u"B"_s, key).isEmpty(),
            "a missing cloud cursor cannot inherit or upload A's brush tip");

    service.set(u"B"_s, key, u"plain"_s);
    device.check();
    require(device.store.value(key) == u"plain"_s, "B's own cloud cursor replaces the default");
    device.signInAndSync(u"A"_s);
    require(device.store.value(key) == tip, "switching back restores A's cached brush tip");
    device.signInAndSync(u"C"_s);
    require(device.store.value(key) == fallback && service.operation(u"C"_s, key).isEmpty(),
            "a new account also starts from the independent signed-out cursor");
}

void rectangularSelectionSync(const QString& firstPath, const QString& secondPath) {
    const auto enabled = u"pin_to_screen/rectangular_text_selection_when_displayed"_s;
    const auto shown = u"pin_to_screen/rectangular_text_selection_prompt_shown"_s;
    Service service;
    Device first(firstPath, service);
    first.signInAndSync(u"A"_s);
    require(first.store.value(enabled) == true && first.store.value(shown) == false &&
                first.store.setValue(shown, true),
            "dismissing the first prompt changes only its history");
    first.check();
    Device second(secondPath, service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(shown) == true && second.store.value(enabled) == true &&
                second.store.setValue(enabled, false),
            "a second device sees the dismissal");
    second.check();
    first.check();
    require(first.store.value(enabled) == false && first.store.value(shown) == true &&
                first.store.setValue(enabled, true, ConfigurationWriteOrigin::Reset),
            "the preference syncs separately from history");
    first.check();
    second.check();
    require(second.store.value(enabled) == true && second.store.value(shown) == true,
            "resetting the preference keeps the prompt suppressed");
}

void copyAfterRecognitionPromptSync(const QString& firstPath, const QString& secondPath) {
    const auto action = u"screenshot/auto_execute_after_text_recognition"_s;
    const auto shown = u"screenshot/copy_after_recognition_prompt_shown"_s;
    Service service;
    Device first(firstPath, service);
    first.signInAndSync(u"A"_s);
    require(first.store.value(shown) == false && first.store.setValue(shown, true),
            "showing the OCR prompt records first use even if cancelled");
    first.check();

    Device second(secondPath, service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(shown) == true && second.store.value(action) == u"no_action"_s,
            "a second device skips the dismissed prompt without enabling automatic copy");
    require(second.store.setValue(action, u"copy_text_and_end_screenshot"_s),
            "enable automatic copy on the second device");
    second.check();
    first.check();
    require(first.store.value(action) == u"copy_text_and_end_screenshot"_s &&
                first.store.value(shown) == true &&
                first.store.setValue(action, u"no_action"_s, ConfigurationWriteOrigin::Reset),
            "the recognition action syncs independently of prompt history");
    first.check();
    second.check();
    require(second.store.value(shown) == true && second.store.value(action) == u"no_action"_s,
            "resetting the recognition action keeps the prompt suppressed");
}

void radialMenuSync(const QString& firstPath, const QString& secondPath) {
    using namespace snow_shot::storage;
    const auto layout = radialMenuLayoutKey();
    const auto size = radialMenuButtonSizeKey();
    const auto crop = u"pin_to_screen_shortcuts/apply_crop"_s;
    const QJsonArray shortcut{QJsonObject{{u"portable"_s, u"Ctrl+F7"_s}}};
    const auto empty = radialMenuLayoutToJson({});
    auto custom = empty;
    custom[4] = radialMenuMainWindowId();
    custom[13] = u"global_shortcuts/screenshot_copy"_s;
    Service service;
    service.set(u"A"_s, size, u"large"_s);
    {
        const auto owner = service.profileKey(u"A"_s);
        const QJsonObject rejected{
            {u"operation"_s, QJsonObject{{u"op"_s, u"set"_s}, {u"value"_s, shortcut}}},
            {u"sequence"_s, u"1"_s},
            {u"rejection"_s, u"invalid_value"_s}};
        const QJsonObject profile{{u"joined"_s, true},
                                  {u"confirmed"_s, service.snapshots[u"A"_s]},
                                  {u"values"_s, QJsonObject{{crop, shortcut}}},
                                  {u"sequence"_s, u"1"_s},
                                  {u"pending"_s, QJsonObject{{crop, rejected}}}};
        const QJsonObject journal{{u"version"_s, 1},
                                  {u"profiles"_s, QJsonObject{{owner, profile}}}};
        ConfigurationStore store(firstPath, true, true);
        require(store.setCloudSyncState(journal, {{layout, custom}, {size, u"small"_s}}) &&
                    store.flushNow().success,
                "an existing account has local wheel preferences from before wheel sync");
    }
    Device first(firstPath, service);
    first.signInAndSync(u"A"_s);
    require(service.operation(u"A"_s, layout).value(u"value"_s) == custom &&
                first.store.value(size) == u"large"_s,
            "upgrade seeds only the missing wheel setting and honors the existing cloud size");
    require(service.operation(u"A"_s, crop).value(u"value"_s) == shortcut,
            "upgrade retries a pending crop shortcut rejected by the previous API");
    Device second(secondPath, service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(layout) == custom && second.store.value(size) == u"large"_s,
            "another device receives the wheel layout and size together");
    require(second.store.setValues({{layout, empty}, {size, u"small"_s}}),
            "remove every wheel action and shrink the buttons");
    second.check();
    first.check();
    require(first.store.value(layout) == empty && first.store.value(size) == u"small"_s &&
                service.operation(u"A"_s, layout).value(u"op"_s) == u"set"_s,
            "an intentionally empty wheel survives sync as sixteen empty slots");
    require(first.store.setValues({{layout, first.store.defaultValue(layout)},
                                   {size, first.store.defaultValue(size)}},
                                  ConfigurationWriteOrigin::Reset),
            "reset the wheel section");
    first.check();
    second.check();
    require(second.store.value(layout) == second.store.defaultValue(layout) &&
                second.store.value(size) == u"medium"_s &&
                service.operation(u"A"_s, layout).value(u"op"_s) == u"reset"_s &&
                service.operation(u"A"_s, size).value(u"op"_s) == u"reset"_s,
            "wheel resets restore each device's factory settings");

    auto cloud = custom;
    cloud[2] = u"global_shortcuts/future_tool"_s;
    service.set(u"A"_s, layout, cloud);
    second.check();
    require(second.store.value(layout) == custom,
            "a tool this device cannot display leaves a gap in the same slot");
    custom[0] = u"global_shortcuts/screen_record"_s;
    require(second.store.setValue(layout, custom), "edit a visible sector");
    cloud[0] = custom.at(0);
    waitUntil(
        [&] {
            return service.operation(u"A"_s, layout).value(u"value"_s) == cloud &&
                   !second.sync.checking();
        },
        "editing a visible sector syncs without clearing a cloud-only action");
    custom[2] = u"global_shortcuts/screenshot"_s;
    require(second.store.setValue(layout, custom), "assign a locally empty sector");
    second.check();
    require(service.operation(u"A"_s, layout).value(u"value"_s) == cloud &&
                second.store.value(layout) == custom,
            "a conflicting edit stays local and preserves the unrecognized cloud action");
}

void competingEdits(const QString& firstPath, const QString& secondPath) {
    Service service;
    Device first(firstPath, service);
    Device second(secondPath, service);
    first.signIn(u"A"_s);
    second.signIn(u"A"_s);
    waitUntil(
        [&] {
            return first.sync.lastSuccessfulSync().isValid() &&
                   second.sync.lastSuccessfulSync().isValid();
        },
        "two devices share an initialized snapshot");
    service.holdWrite = true;
    require(first.store.setValue(theme, u"dark"_s), "first device changes theme");
    waitUntil([&] { return service.held.size() == 1; }, "first upload is in flight");
    require(first.store.setValue(theme, u"light"_s), "same-key edit while upload in flight");
    service.holdWrite = false;
    service.release();
    waitUntil(
        [&] { return service.operation(u"A"_s, theme).value(u"value"_s).toString() == u"light"; },
        "acknowledging first edit preserves the newer edit");
    second.check();
    require(second.store.value(theme) == QJsonValue(u"light"_s),
            "second device receives final value");

    const auto scopedTasks =
        snow_shot::storage::exportTaskScopedKey(snow_shot::storage::ExportTrigger::ScreenshotCopy);
    const QJsonArray localUploads{u"upload_to_cloud"_s};
    const QJsonArray localScopedUploads{u"upload_to_cloud.focused_window"_s};
    require(second.store.setValues({{tasks, localUploads}, {scopedTasks, localScopedUploads}}),
            "device-only uploads enabled");
    require(first.store.setValues(
                {{tasks, QJsonArray{}},
                 {scopedTasks, QJsonArray{u"auto_save.scrolling"_s, u"upload_to_cloud.normal"_s}}}),
            "set a synced task and a device-only task on the first device");
    waitUntil([&] { return !service.operation(u"A"_s, scopedTasks).isEmpty(); },
              "eligible export task uploaded");
    require(service.operation(u"A"_s, tasks).isEmpty() &&
                service.operation(u"A"_s, scopedTasks).value(u"value"_s).toArray() ==
                    QJsonArray{u"auto_save.scrolling"_s},
            "only the eligible scoped option reaches the cloud");
    second.check();
    const QJsonArray remotelyScoped{u"auto_save.scrolling"_s, u"upload_to_cloud.focused_window"_s};
    require(second.store.value(tasks) == localUploads &&
                second.store.value(scopedTasks) == remotelyScoped,
            "sync combines scoped actions with this device's upload settings");
    service.set(u"A"_s, tasks, QJsonArray{u"pin_to_screen"_s});
    second.check();
    require(second.store.value(tasks) == QJsonArray{u"pin_to_screen"_s, u"upload_to_cloud"_s} &&
                second.store.value(scopedTasks) == remotelyScoped,
            "a legacy device can replace all-types choices without losing scoped tasks");
    first.check();
    require(first.store.setValues({{tasks, QJsonArray{}}, {scopedTasks, QJsonArray{}}},
                                  ConfigurationWriteOrigin::Reset),
            "export trigger reset clears both records");
    waitUntil(
        [&] {
            return service.operation(u"A"_s, tasks).value(u"op"_s).toString() == u"reset" &&
                   service.operation(u"A"_s, scopedTasks).value(u"op"_s).toString() == u"reset";
        },
        "both reset markers uploaded");
    second.check();
    require(second.store.value(tasks) == localUploads &&
                second.store.value(scopedTasks) == localScopedUploads,
            "receiving a reset preserves local auto-upload");

    require(first.store.setValue(theme, u"dark"_s), "first device edits the shared key");
    waitUntil(
        [&] { return service.operation(u"A"_s, theme).value(u"value"_s) == QJsonValue(u"dark"_s); },
        "first device commits its edit");
    require(second.store.setValues({{theme, u"system"_s}, {font, 23}}),
            "second device edits the same key and an independent key");
    second.check();
    require(second.store.value(theme) == QJsonValue(u"dark"_s) &&
                service.operation(u"A"_s, font).value(u"value"_s).toInt() == 23,
            "the committed result wins a same-key conflict and the independent edit uploads");
}

void pauseSurvivesWriteFailure(const QString& directory, bool suspend) {
    require(QDir().mkpath(directory), "create the pause test's configuration directory");
    const QString path = QDir(directory).filePath(u"config.json"_s);
    Service service;
    {
        Device device(path, service, true, 25);
        device.signIn(u"A"_s);
        device.check();
        const int reads = service.reads;
        if (suspend)
            device.store.suspendWrites(true);
        else
            device.store.relocate(path + u"/unavailable"_s);
        device.sync.setEnabled(false);
        require(!device.sync.enabled(), "pausing takes effect immediately");
        if (suspend) {
            device.store.suspendWrites(false);
            require(device.store.flushNow().success, "shutdown can checkpoint the resumed store");
        } else {
            waitUntil([&] { return !device.store.lastError().isEmpty(); },
                      "the asynchronous pause write fails");
            device.store.relocate(directory);
            waitUntil([&] { return !device.store.isDirty(); }, "the pause write is retried");
        }
        require(service.reads == reads, "retrying the preference does not start a cloud check");
    }
    Device restored(path, service);
    restored.signIn(u"A"_s);
    require(!restored.sync.enabled() && !restored.sync.checking(),
            "restarted account stays paused");
}

void conflictingShortcutSwap(const QString& firstPath, const QString& secondPath) {
    const auto first = u"global_shortcuts/screenshot_delay"_s;
    const auto second = u"global_shortcuts/screenshot"_s;
    const auto chord = [](const QString& key) {
        return QJsonArray{QJsonObject{{u"portable"_s, key}}};
    };
    Service service;
    service.set(u"A"_s, first, chord(u"Ctrl+F8"_s));
    Device editing(firstPath, service);
    Device competing(secondPath, service);
    editing.signIn(u"A"_s);
    editing.check();
    competing.signIn(u"A"_s);
    competing.check();
    const auto originalSecond = editing.store.value(second);
    service.holdWrite = true;
    require(editing.store.setValues(
                {{first, originalSecond}, {second, chord(u"Ctrl+F8"_s)}, {font, 22}}),
            "edit a shortcut swap and an independent preference");
    waitUntil([&] { return service.held.size() == 1; }, "the swap is in flight");
    service.holdWrite = false;
    require(competing.store.setValue(first, chord(u"Ctrl+F10"_s)),
            "competing device changes one action");
    competing.check();
    service.release();
    editing.check();
    require(editing.store.value(first) == chord(u"Ctrl+F10"_s) &&
                editing.store.value(second) == originalSecond &&
                service.operation(u"A"_s, second).isEmpty() &&
                service.operation(u"A"_s, font).value(u"value"_s).toInt() == 22,
            "a revision conflict rolls back the entire swap and retains independent edits");
}

void blockedShortcutRollback(const QString& path, bool hasCloudRecord) {
    const auto first = u"global_shortcuts/screenshot"_s;
    const auto newer = u"global_shortcuts/screenshot_delay"_s;
    const auto occupied = u"global_shortcuts/screenshot_fixed"_s;
    const QJsonArray previousChord{QJsonObject{{u"portable"_s, u"Ctrl+Shift+F17"_s}}};
    const QJsonArray rejectedChord{QJsonObject{{u"portable"_s, u"Ctrl+Shift+F18"_s}}};
    Service service;
    if (hasCloudRecord)
        service.set(u"A"_s, first, previousChord);
    service.set(u"A"_s, occupied, rejectedChord);
    QJsonValue previous;
    {
        Device device(path, service);
        device.signIn(u"A"_s);
        device.check();
        previous = device.store.value(first);
        require(!previous.toArray().isEmpty(), "the action starts with a binding to restore");
        require(device.store.setValue(occupied, QJsonArray{}, ConfigurationWriteOrigin::Internal),
                "simulate a local-only override of a cloud binding");

        const int previousWrites = service.writes;
        service.holdWrite = true;
        require(device.store.setValue(first, rejectedChord), "choose the cloud-occupied chord");
        waitUntil([&] { return service.held.size() == 1; }, "hold the rejected binding upload");
        require(device.store.setValue(newer, previous), "another action takes the previous chord");
        service.holdWrite = false;
        service.release();
        waitUntil([&] { return service.writes == previousWrites + 2 && !device.sync.checking(); },
                  "both edits are processed");

        if (hasCloudRecord) {
            require(device.store.value(first) == previous &&
                        device.store.value(newer) == QJsonArray{},
                    "once both edits are rejected, the original cloud binding is restored");
            return;
        }
        require(device.store.value(first) == rejectedChord &&
                    service.operation(u"A"_s, newer).value(u"value"_s) == previous &&
                    service.operation(u"A"_s, first).isEmpty(),
                "the accepted newer edit blocks rollback of the action without a cloud record");
        require(device.store.flushNow().success, "checkpoint the blocked rollback before restart");
    }

    Device restored(path, service);
    restored.signIn(u"A"_s);
    waitUntil([&] { return !restored.sync.checking(); }, "restore the account after restart");
    require(restored.store.setValue(newer, QJsonArray{}), "free the chord blocking the rollback");
    restored.check();
    require(restored.store.value(first) == previous && service.operation(u"A"_s, first).isEmpty(),
            "the stored rollback restores the original local binding without uploading it");
}

void unsupportedShortcutList(const QString& path) {
    const auto key = u"global_shortcuts/screenshot"_s;
    Service service;
    service.set(u"A"_s, key,
                QJsonArray{QJsonObject{{u"portable"_s, u"Ctrl+F9"_s}},
                           QJsonObject{{u"portable"_s, u"UnknownFutureKey"_s}}});
    service.set(u"A"_s, font, 23);
    Device device(path, service);
    const auto original = device.store.value(key);
    device.signIn(u"A"_s);
    device.check();
    require(device.store.value(key) == original && device.store.value(font).toInt() == 23,
            "an unsupported member preserves the entire local action while other changes sync");
}

namespace shared_shortcuts {
const auto previousFrame = u"pin_to_screen_shortcuts/previous_frame"_s;
const auto quick = u"screenshot_shortcuts/quick_save"_s;
const auto copy = u"screenshot_shortcuts/copy_to_clipboard"_s;
const auto nextFrame = u"pin_to_screen_shortcuts/next_frame"_s;
const auto move = u"screenshot_shortcuts/move_tool"_s;
const auto ocr = u"screenshot_shortcuts/text_recognition"_s;
const auto translation = u"screenshot_shortcuts/text_translation"_s;
const QJsonArray ctrlE{QJsonObject{{u"portable"_s, u"Ctrl+E"_s}}};
const QJsonArray f8{QJsonObject{{u"portable"_s, u"F8"_s}}};
const QJsonArray f9{QJsonObject{{u"portable"_s, u"F9"_s}}};
const QJsonArray f10{QJsonObject{{u"portable"_s, u"F10"_s}}};
const QJsonArray both{f8.first(), f9.first()};

enum class EditTiming { BeforeLogin, AfterLogin, DuringUpload };

void confirmedShortcutSurvivesLocalConflict(const QTemporaryDir& temp, EditTiming timing) {
    const auto line = u"drawing_shortcuts/line"_s;
    const auto shape = u"drawing_shortcuts/shape"_s;
    const auto prefix = u"confirmed-owner-%1-"_s.arg(static_cast<int>(timing));
    Service service;
    Device device(temp.filePath(prefix + u"first.json"_s), service);
    if (timing == EditTiming::BeforeLogin) {
        service.set(u"A"_s, shape, f10);
    } else {
        service.set(u"A"_s, shape, f8);
        service.set(u"A"_s, line, f9);
        device.signInAndSync(u"A"_s);
    }
    const auto previous = device.store.value(line);
    service.holdWrite = timing == EditTiming::DuringUpload;
    require(device.store.setValues({{line, f10}, {font, 22}}),
            "assign an available shortcut and an unrelated preference");
    if (timing == EditTiming::BeforeLogin) {
        device.signInAndSync(u"A"_s);
    } else {
        if (service.holdWrite)
            waitUntil([&] { return service.held.size() == 1; }, "hold the shortcut upload");
        service.set(u"A"_s, shape, f10);
        service.holdWrite = false;
        service.release();
        device.check();
    }
    require(service.operation(u"A"_s, shape).value(u"value"_s) == f10 &&
                (timing == EditTiming::BeforeLogin
                     ? service.operation(u"A"_s, line).isEmpty()
                     : service.operation(u"A"_s, line).value(u"value"_s) == previous) &&
                service.operation(u"A"_s, font).value(u"value"_s) == 22,
            "a pending edit cannot clear a different command in a valid cloud profile");
    const auto writes = service.writes;
    Device replica(temp.filePath(prefix + u"replica.json"_s), service);
    replica.signInAndSync(u"A"_s);
    for (auto* client : {&device, &replica})
        require(client->store.value(shape) == f10 && client->store.value(line) == previous,
                "the conflicting shortcut rolls back on both devices");
    require(service.writes == writes, "the resolved conflict needs no further repairs");
}

void independentEditAlongsideSwap(const QString& path) {
    const auto arrow = u"drawing_shortcuts/arrow"_s;
    const auto shape = u"drawing_shortcuts/shape"_s;
    const auto stop = u"screen_recording_shortcuts/export"_s;
    Service service;
    service.set(u"A"_s, arrow, f8);
    service.set(u"A"_s, shape, f9);
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    service.permanentlyRejectedKey = arrow;
    const QMap<QString, QJsonValue> changes{{arrow, f9}, {shape, f8}, {stop, f8}};
    require(
        snow_shot::storage::cloudSettingShortcutChangesValid(device.store.snapshot(), changes) &&
            device.store.setValues(changes),
        "Stop can share F8 with either drawing tool");
    const int writes = service.writes;
    device.sync.syncNow();
    waitUntil([&] { return service.writes > writes && !device.sync.checking(); },
              "finish the partially rejected upload");
    const auto groups = service.lastChangeGroups();
    require(groups.size() == 2 && groups.contains({arrow, shape}) && groups.contains({stop}) &&
                service.operation(u"A"_s, arrow).value(u"value"_s) == f8 &&
                service.operation(u"A"_s, shape).value(u"value"_s) == f9 &&
                service.operation(u"A"_s, stop).value(u"value"_s) == f8,
            "rejecting a swap cannot block a compatible change to the same chord");
}

void explicitOwnerAndDependentsAreAtomic(const QString& path, bool beforeLogin) {
    Service service;
    Device device(path, service);
    if (!beforeLogin)
        device.signInAndSync(u"A"_s);
    service.permanentlyRejectedKey = move;
    const int writes = service.writes;
    const QMap<QString, QJsonValue> changes{{move, ctrlE}, {ocr, ctrlE}, {translation, ctrlE}};
    require(
        snow_shot::storage::cloudSettingShortcutChangesValid(device.store.snapshot(), changes) &&
            device.store.setValues(changes),
        "remove M and keep Ctrl+E as the owner of the shared chord");
    if (beforeLogin)
        device.signIn(u"A"_s);
    else
        device.sync.syncNow();
    waitUntil([&] { return service.writes > writes && !device.sync.checking(); },
              "finish the rejected owner upload");
    require(service.lastChangeGroups().contains({move, ocr, translation}) &&
                service.operation(u"A"_s, move).isEmpty() &&
                service.operation(u"A"_s, ocr).isEmpty() &&
                service.operation(u"A"_s, translation).isEmpty(),
            "a shortcut present only on this device must upload with both dependents");
}

void sharedChordRequiresDefaultOwner(const QTemporaryDir& temp, EditTiming timing) {
    const QMap<QString, QJsonValue> edits{{ocr, ctrlE}, {translation, ctrlE}};
    const auto prefix = u"shared-owner-%1-"_s.arg(static_cast<int>(timing));
    Service service;
    Device first(temp.filePath(prefix + u"first.json"_s), service);
    if (timing != EditTiming::BeforeLogin)
        first.signInAndSync(u"A"_s);
    if (timing == EditTiming::DuringUpload) {
        service.holdWrite = true;
        require(first.store.setValue(font, 21), "start an unrelated upload");
        first.sync.syncNow();
        waitUntil([&] { return service.held.size() == 1; }, "hold the font upload");
    }
    require(snow_shot::storage::cloudSettingShortcutChangesValid(first.store.snapshot(), edits) &&
                first.store.setValues(edits),
            "Edit selection masks the tie between the two pinned image commands");
    if (timing == EditTiming::BeforeLogin) {
        first.signInAndSync(u"A"_s);
    } else if (timing == EditTiming::DuringUpload) {
        service.holdWrite = false;
        service.release();
        waitUntil([&] { return !first.sync.checking(); }, "finish both uploads");
    } else {
        first.check();
    }
    require(service.lastChangeGroups().contains({move, ocr, translation}) &&
                service.operation(u"A"_s, move).value(u"op"_s) == u"reset"_s &&
                service.operation(u"A"_s, u"screen_recording_shortcuts/export"_s).isEmpty() &&
                service.operation(u"A"_s, ocr).value(u"value"_s) == ctrlE &&
                service.operation(u"A"_s, translation).value(u"value"_s) == ctrlE,
            "sync must include the required factory owner in the same group as its dependents");
    const int writes = service.writes;
    Device second(temp.filePath(prefix + u"second.json"_s), service);
    second.signInAndSync(u"A"_s);
    for (auto* device : {&first, &second})
        require(device->store.value(move) == device->store.defaultValue(move) &&
                    device->store.value(ocr) == ctrlE && device->store.value(translation) == ctrlE,
                "both devices retain the valid shared chord");
    require(service.writes == writes, "the replica must not repair the shared chord again");

    require(first.store.setValue(move, ctrlE, ConfigurationWriteOrigin::ImportDefaults),
            "keep only the second Edit selection alias on this device");
    first.check();
    require(first.store.value(move) == ctrlE && first.store.value(translation) == ctrlE &&
                service.writes == writes,
            "a private override must not hide the confirmed owner from cloud validation");
}

void privateOverrideCannotChangePublicOwner(const QTemporaryDir& temp) {
    for (const bool localEdit : {false, true}) {
        for (const auto& privateMove : {ctrlE, f8}) {
            if (localEdit && privateMove != ctrlE)
                continue; // Without a live owner the editor would reject the tie.
            Service service;
            const auto path = temp.filePath(
                u"private-owner-%1-%2.json"_s.arg(localEdit).arg(privateMove == ctrlE));
            {
                Device device(path, service);
                device.signInAndSync(u"A"_s);
                device.sync.setEnabled(false);
                require(device.store.setValue(move, privateMove),
                        "customize Edit selection offline");
                device.sync.setEnabled(true);
                device.check();

                service.set(u"A"_s, ocr, ctrlE);
                if (localEdit) {
                    device.check();
                    const QMap<QString, QJsonValue> edit{{translation, ctrlE}};
                    require(snow_shot::storage::cloudSettingShortcutChangesValid(
                                device.store.snapshot(), edit) &&
                                device.store.setValues(edit),
                            "the private owner also makes this local edit valid");
                } else {
                    service.set(u"A"_s, translation, ctrlE);
                }
                device.check();
                require(service.operation(u"A"_s, move).value(u"op"_s) == u"reset"_s &&
                            service.operation(u"A"_s, ocr).value(u"value"_s) == ctrlE &&
                            service.operation(u"A"_s, translation).value(u"value"_s) == ctrlE,
                        "only the public factory owner can repair an omitted cloud owner");
                require(
                    device.store.value(move) == privateMove &&
                        (privateMove != ctrlE || device.store.value(translation) == ctrlE) &&
                        device.store.flushNow().success,
                    "a server repair must preserve private preferences and locally valid edits");
            }
            const auto writes = service.writes;
            Device restored(path, service);
            restored.signInAndSync(u"A"_s);
            require(restored.store.value(move) == privateMove,
                    "an acknowledged factory repair preserves the private list after restart");
            require(service.writes == writes,
                    "an acknowledged factory repair is not repeated after restart");
        }
    }
}

void privateOwnerSurvivesLostRepairReply(const QString& path) {
    Service service;
    {
        Device device(path, service);
        device.signInAndSync(u"A"_s);
        require(device.store.setValue(move, ctrlE, ConfigurationWriteOrigin::ImportDefaults),
                "privately keep only the second Edit selection alias");
        service.set(u"A"_s, ocr, ctrlE);
        service.set(u"A"_s, translation, ctrlE);
        service.holdWrite = true;
        device.sync.syncNow();
        waitUntil([&] { return service.held.size() == 1; }, "checkpoint the public owner repair");
    }
    service.holdWrite = false;
    service.release();
    const auto writes = service.writes;
    Device restored(path, service);
    restored.signInAndSync(u"A"_s);
    require(service.operation(u"A"_s, move).value(u"op"_s) == u"reset"_s &&
                restored.store.value(move) == ctrlE && restored.store.value(translation) == ctrlE &&
                service.writes == writes,
            "a lost acknowledgement cannot turn a public repair into a private edit");
}

void rejectedEditKeepsConfirmedOwner(const QString& path) {
    Service service;
    Device device(path, service);
    const auto original = device.store.defaultValue(move);
    service.set(u"A"_s, move, original);
    service.set(u"A"_s, ocr, ctrlE);
    service.set(u"A"_s, translation, ctrlE);
    device.signInAndSync(u"A"_s);
    service.permanentlyRejectedKey = move;
    require(device.store.setValue(move, ctrlE), "remove only M from Edit selection");
    device.sync.syncNow();
    waitUntil([&] { return service.writes == 1 && !device.sync.checking(); },
              "the server rejects the change to Edit selection");

    service.set(u"A"_s, font, 21);
    device.sync.syncNow();
    waitUntil([&] { return device.store.value(font) == 21 && !device.sync.checking(); },
              "read an unrelated revision while the edit remains rejected");
    require(service.writes == 1 && service.operation(u"A"_s, move).value(u"value"_s) == original &&
                service.operation(u"A"_s, ocr).value(u"value"_s) == ctrlE &&
                service.operation(u"A"_s, translation).value(u"value"_s) == ctrlE &&
                device.store.value(move) == ctrlE && device.store.value(translation) == ctrlE,
            "the confirmed owner protects both cloud aliases without replacing the local edit");

    // M is owned only on the server. The local edit cannot establish that these
    // lists are valid, even though it still owns Ctrl+E.
    service.set(u"A"_s, ocr, original);
    service.set(u"A"_s, translation, original);
    const int reads = service.reads;
    device.sync.syncNow();
    waitUntil([&] { return service.reads > reads && !device.sync.checking(); },
              "pull a chord that depends on the server's first alias");
    require(service.writes == 1 &&
                service.operation(u"A"_s, translation).value(u"value"_s) == original &&
                device.store.value(move) == ctrlE && device.store.value(translation) == ctrlE,
            "a rejected edit must not replace the confirmed list during cloud validation");
}

void unsupportedOwnerDefersRepair(const QString& path) {
    Service service;
    const QJsonArray unsupported{ctrlE.first(),
                                 QJsonObject{{u"portable"_s, u"UnknownFutureKey"_s}}};
    service.set(u"A"_s, move, unsupported);
    service.set(u"A"_s, ocr, ctrlE);
    service.set(u"A"_s, translation, ctrlE);
    service.set(u"A"_s, quick, f8);
    service.set(u"A"_s, previousFrame, both);
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    require(service.operation(u"A"_s, move).value(u"value"_s) == unsupported &&
                service.operation(u"A"_s, ocr).value(u"value"_s) == ctrlE &&
                service.operation(u"A"_s, translation).value(u"value"_s) == ctrlE &&
                device.store.value(move) == device.store.defaultValue(move) &&
                device.store.value(translation) == ctrlE &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == f9,
            "an unsupported list protects its chord and still allows independent pin repairs");

    service.set(u"A"_s, move, QJsonArray{});
    device.check();
    require(service.operation(u"A"_s, translation).value(u"value"_s) == QJsonArray{} &&
                service.operation(u"A"_s, ocr).value(u"value"_s) == ctrlE,
            "a confirmed release allows the exposed tie to be repaired");
}

void partialDefaultOwnerSyncsWithDependent(const QTemporaryDir& temp) {
    const auto toggle = u"screenshot_shortcuts/toggle_cursor_visibility"_s;
    const QJsonArray m{QJsonObject{{u"portable"_s, u"M"_s}}};
    Service service;
    service.set(u"A"_s, toggle, m);
    service.set(u"A"_s, ocr, ctrlE);
    Device first(temp.filePath(u"partial-default.json"_s), service);
    first.signInAndSync(u"A"_s);
    require(first.store.value(move) == ctrlE && service.operation(u"A"_s, move).isEmpty(),
            "M is already assigned and the remaining default is still implicit");
    const QMap<QString, QJsonValue> edit{{translation, ctrlE}};
    require(snow_shot::storage::cloudSettingShortcutChangesValid(first.store.snapshot(), edit) &&
                first.store.setValues(edit),
            "the remaining Edit selection alias permits the new translation shortcut");
    first.check();
    const auto owner = service.operation(u"A"_s, move);
    require(service.lastChangeGroups().contains({move, translation}) &&
                service.lastChange(move).value(u"if_missing"_s).toBool() &&
                owner.value(u"op"_s) == u"set"_s && owner.value(u"value"_s) == ctrlE &&
                service.operation(u"A"_s, toggle).value(u"value"_s) == m &&
                service.operation(u"A"_s, translation).value(u"value"_s) == ctrlE,
            "only the usable default must upload atomically with its dependent");
    const int writes = service.writes;
    Device second(temp.filePath(u"partial-default-replica.json"_s), service);
    second.signInAndSync(u"A"_s);
    for (auto* device : {&first, &second})
        require(device->store.value(move) == ctrlE && device->store.value(toggle) == m &&
                    device->store.value(ocr) == ctrlE && device->store.value(translation) == ctrlE,
                "both devices retain the shared chord and the explicit M assignment");
    require(service.writes == writes, "a partial default needs no follow-up repair");
}

void partialDefaultRecomputedOnConflict(const QString& path) {
    const auto toggle = u"screenshot_shortcuts/toggle_cursor_visibility"_s;
    Service service;
    service.set(u"A"_s, toggle, QJsonArray{QJsonObject{{u"portable"_s, u"M"_s}}});
    service.set(u"A"_s, ocr, ctrlE);
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    service.holdWrite = true;
    require(device.store.setValue(translation, ctrlE), "share Ctrl+E while M is occupied");
    device.sync.syncNow();
    waitUntil([&] { return service.held.size() == 1; }, "hold the partial default upload");
    require(service.lastChange(move).value(u"value"_s) == ctrlE,
            "the first upload proposes only the compatible alternative");
    service.set(u"A"_s, toggle, QJsonArray{});
    service.holdWrite = false;
    service.release();
    waitUntil([&] { return !device.sync.checking(); }, "retry against the newer snapshot");
    require(service.operation(u"A"_s, move).value(u"op"_s) == u"reset"_s &&
                service.lastChangeGroups().contains({move, translation}) &&
                device.store.value(move) == device.store.defaultValue(move) &&
                device.store.value(translation) == ctrlE,
            "the retry can restore the full factory list once M becomes available");
}

void explicitShortcutTakesPrecedenceOverMissingDefault(const QTemporaryDir& temp) {
    const auto print = u"screenshot_shortcuts/print"_s;
    Service service;
    Device first(temp.filePath(u"private-print.json"_s), service);
    first.signInAndSync(u"A"_s);
    const auto ctrlP = first.store.defaultValue(print);
    first.sync.setEnabled(false);
    require(first.store.setValue(print, QJsonArray{}), "clear Print on this device");
    first.sync.setEnabled(true);
    first.check();
    require(snow_shot::storage::cloudSettingShortcutChangesValid(first.store.snapshot(),
                                                                 {{ocr, ctrlP}}) &&
                first.store.setValue(ocr, ctrlP),
            "assign the released Print shortcut to OCR");
    first.check();
    require(first.store.value(ocr) == ctrlP && first.store.value(print) == QJsonArray{} &&
                service.operation(u"A"_s, ocr).value(u"value"_s) == ctrlP &&
                service.operation(u"A"_s, print).isEmpty(),
            "the absent Print default cannot clear the explicit OCR upload");

    const int writes = service.writes;
    Device second(temp.filePath(u"implicit-print.json"_s), service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(ocr) == ctrlP && second.store.value(print) == QJsonArray{} &&
                service.writes == writes,
            "a replica yields its implicit Print default without changing the cloud");
    service.set(u"A"_s, ocr, QJsonArray{});
    first.check();
    second.check();
    require(first.store.value(print) == QJsonArray{} && second.store.value(print) == ctrlP &&
                service.writes == writes,
            "only the implicit default returns when OCR releases the chord");
}

void localAliasesSurviveCloudConflicts(const QString& path) {
    const auto undo = u"screenshot_shortcuts/undo"_s;
    const auto shape = u"drawing_shortcuts/shape"_s;
    const auto arrow = u"drawing_shortcuts/arrow"_s;
    Service service;
    {
        Device device(path, service);
        device.signInAndSync(u"A"_s);
        device.sync.setEnabled(false);
        require(device.store.setValue(shape, both), "assign two Shape aliases on this device");
        device.sync.setEnabled(true);
        device.check();
        const QJsonArray assigned{f8.first(), device.store.defaultValue(arrow).toArray().first()};
        service.set(u"A"_s, undo, assigned);
        device.check();
        require(device.store.value(undo) == assigned && device.store.value(shape) == f9 &&
                    device.store.value(arrow) == QJsonArray{} && device.store.flushNow().success,
                "Undo temporarily hides a private alias and an omitted factory shortcut");
    }
    Device restored(path, service);
    restored.signInAndSync(u"A"_s);
    require(restored.store.value(shape) == f9 && restored.store.value(arrow) == QJsonArray{},
            "restarting keeps displaced aliases hidden");
    restored.signInAndSync(u"B"_s);
    require(restored.store.value(shape) == restored.store.defaultValue(shape) &&
                restored.store.value(arrow) == restored.store.defaultValue(arrow),
            "another account inherits neither the private list nor the temporary conflict");
    restored.signInAndSync(u"A"_s);
    const int writes = service.writes;
    service.set(u"A"_s, undo, f10);
    restored.check();
    require(restored.store.value(shape) == both &&
                restored.store.value(arrow) == restored.store.defaultValue(arrow) &&
                service.operation(u"A"_s, shape).isEmpty() &&
                service.operation(u"A"_s, arrow).isEmpty() && service.writes == writes,
            "releasing Undo restores the original private list and factory shortcut locally");
}

void clearWhileHiddenReplacesSavedShortcut(const QString& path) {
    const auto undo = u"screenshot_shortcuts/undo"_s;
    const auto shape = u"drawing_shortcuts/shape"_s;
    Service service;
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    device.sync.setEnabled(false);
    require(device.store.setValue(undo, f8), "assign F8 to private Undo");
    device.sync.setEnabled(true);
    device.check();
    service.set(u"A"_s, shape, f8);
    device.check();
    require(device.store.value(shape) == QJsonArray{} &&
                service.operation(u"A"_s, shape).value(u"value"_s) == f8,
            "an invisible cloud shortcut retains its assignment");
    service.set(u"A"_s, shape, QJsonArray{});
    device.check();
    require(device.store.setValue(undo, f9), "release the private owner after a remote clear");
    device.check();
    require(device.store.value(shape) == QJsonArray{} &&
                service.operation(u"A"_s, shape).value(u"value"_s) == QJsonArray{},
            "an explicit clear supersedes the saved shortcut even when already hidden");
}

void missingSharedDefaultStillDisplacesPinAlias(const QString& path) {
    const auto print = u"screenshot_shortcuts/print"_s;
    Service service;
    Device device(path, service);
    const auto ctrlP = device.store.defaultValue(print).toArray();
    service.set(u"A"_s, previousFrame, QJsonArray{ctrlP.first(), f9.first()});
    device.signInAndSync(u"A"_s);
    require(device.store.value(print) == ctrlP && device.store.value(previousFrame) == f9 &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == f9 &&
                service.operation(u"A"_s, print).isEmpty(),
            "an implicit shared default still retires only the obsolete pin alias");
}

void privateOwnerTemporarilyHidesCloudAlias(const QString& path) {
    const auto undo = u"screenshot_shortcuts/undo"_s;
    const auto reset = u"drawing_shortcuts/reset_canvas"_s;
    Service service;
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    device.sync.setEnabled(false);
    require(device.store.setValue(undo, f8), "assign a device-only Undo shortcut");
    device.sync.setEnabled(true);
    device.check();
    service.set(u"A"_s, reset, both);
    device.check();
    require(device.store.value(reset) == f9 && service.operation(u"A"_s, undo).isEmpty() &&
                service.operation(u"A"_s, reset).value(u"value"_s) == both,
            "private Undo hides only the conflicting Reset canvas alias on this device");
    service.set(u"A"_s, font, 20);
    device.check();
    require(device.store.value(reset) == f9 && device.store.value(undo) == f8,
            "another revision cannot restore a still-displaced alias");
    service.set(u"A"_s, reset, f8);
    device.check();
    require(device.store.value(reset) == QJsonArray{} &&
                service.operation(u"A"_s, reset).value(u"value"_s) == f8,
            "a completely hidden shortcut must retain the latest cloud assignment");
    const auto unchanged = service.unchanged;
    require(device.store.setValue(undo, device.store.defaultValue(undo)), "free the private chord");
    device.check();
    require(service.unchanged > unchanged && device.store.value(reset) == f8 &&
                service.operation(u"A"_s, reset).value(u"value"_s) == f8 &&
                service.lastChangeGroups() == QList<QSet<QString>>{{undo}},
            "releasing a private chord restores the unchanged cloud list without uploading it");
}

void v14RecordingAndResetRemainIndependent(const QTemporaryDir& temp) {
    Service service;
    const auto reset = u"drawing_shortcuts/reset_canvas"_s;
    const auto stop = u"screen_recording_shortcuts/export"_s;
    const auto arrow = u"drawing_shortcuts/arrow"_s;
    const auto toggle = u"screen_recording_shortcuts/toggle_recording"_s;
    const QJsonArray chord{QJsonObject{{u"portable"_s, u"Ctrl+Alt+Z"_s}}};
    service.set(u"A"_s, reset, chord);
    service.set(u"A"_s, stop, chord);
    service.set(u"A"_s, quick, f10);
    Device first(temp.filePath(u"v14-recording.json"_s), service);
    first.signInAndSync(u"A"_s);
    require(first.store.value(reset) == chord && first.store.value(stop) == chord &&
                first.store.value(quick) == f10,
            "a valid v14 shortcut profile must sync intact");
    require(first.store.setValues({{arrow, f8}, {toggle, f9}}), "edit both groups");
    first.check();
    Device second(temp.filePath(u"v14-recording-replica.json"_s), service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(reset) == chord && second.store.value(stop) == chord &&
                second.store.value(arrow) == f8 && second.store.value(toggle) == f9 &&
                second.store.value(quick) == f10,
            "the original shared chord and unrelated edits converge on the next device");
}

void releasedSharedKeyConverges(const QTemporaryDir& temp) {
    Service service;
    service.set(u"A"_s, previousFrame, both);
    service.set(u"A"_s, quick, f8);
    Device first(temp.filePath(u"before-release.json"_s), service);
    first.signInAndSync(u"A"_s);
    require(first.store.value(previousFrame) == f9 && first.store.value(quick) == f8 &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == f9,
            "the shared binding displaces only one playback shortcut locally and on the server");
    const auto print = u"screenshot_shortcuts/print"_s;
    require(first.store.setValues({{quick, QJsonArray{}}, {print, f8}}),
            "transfer the shared F8 binding to Print");
    first.check();
    Device second(temp.filePath(u"after-release.json"_s), service);
    second.signInAndSync(u"A"_s);
    require(first.store.value(quick) == QJsonArray{} && second.store.value(quick) == QJsonArray{},
            "both clients see the cleared shared binding");
    require(first.store.value(print) == f8 && second.store.value(print) == f8,
            "the server accepts a transfer of the repaired chord");
    require(first.store.setValue(print, QJsonArray{}), "release F8 entirely");
    first.check();
    Device third(temp.filePath(u"after-clear.json"_s), service);
    third.signInAndSync(u"A"_s);
    require(first.store.value(previousFrame) == f9 && third.store.value(previousFrame) == f9 &&
                third.store.value(print) == QJsonArray{},
            "a new client must not resurrect a pin binding after the shared key is released");
}

void seedAndPinReleaseAreAtomic(const QString& path) {
    Service service;
    service.set(u"A"_s, previousFrame, both);
    Device device(path, service);
    require(device.store.setValue(quick, f8), "seed a signed-out Quick save binding");
    device.signInAndSync(u"A"_s);
    require(device.store.value(previousFrame) == f9 &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == f9 &&
                service.operation(u"A"_s, quick).value(u"value"_s) == f8,
            "first sync transfers the chord without losing the other pin alias");
    require(service.lastChangeGroups().contains({quick, previousFrame}),
            "a seeded shared key and the pin releasing it must have one atomic group");
}

void competingPinRepair(const QString& path, const QString& changedKey, const QJsonArray& changed,
                        const QJsonArray& expected, bool seedPin = false) {
    Service service;
    service.set(u"A"_s, quick, f8);
    if (!seedPin)
        service.set(u"A"_s, previousFrame, both);
    service.holdWrite = true;
    Device device(path, service);
    if (seedPin)
        require(device.store.setValue(previousFrame, both),
                "seed both pin aliases before first sign-in");
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the first shortcut repair");
    require(device.store.value(previousFrame) == f9,
            "the first snapshot projects only the free alias");
    service.set(u"A"_s, changedKey, changed);
    service.holdWrite = false;
    service.release();
    device.check();
    require(device.store.value(previousFrame) == expected &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == expected,
            "a revision conflict must recompute ownership from both original aliases");
}

void competingRepairs(const QTemporaryDir& temp) {
    competingPinRepair(temp.filePath(u"new-pin.json"_s), previousFrame, {f8.first(), f10.first()},
                       f10);
    competingPinRepair(temp.filePath(u"released-shared.json"_s), quick, f10, both);
    competingPinRepair(temp.filePath(u"moved-shared.json"_s), quick, f9, f8);
    competingPinRepair(temp.filePath(u"repaired-seed.json"_s), quick, f9, f8, true);
}

void pendingAliasMatchesPreviousCloudValue(const QString& path) {
    Service service;
    service.set(u"A"_s, quick, f8);
    service.set(u"A"_s, previousFrame, f9);
    service.holdRead = true;
    service.holdWrite = true;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the first snapshot");
    require(device.store.setValue(previousFrame, both),
            "add F8 before learning about the shared owner");
    service.holdRead = false;
    service.release();
    waitUntil([&] { return service.held.size() == 1; }, "hold the projected pin edit");
    require(device.store.value(previousFrame) == f9,
            "the projected edit matches the previous server value");
    service.set(u"A"_s, quick, f10);
    service.holdWrite = false;
    service.release();
    device.check();
    require(device.store.value(previousFrame) == both &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == both,
            "an unchanged server value cannot acknowledge a rejected projection");
}

void localChangeBeforeRepairUpload(const QString& path) {
    Service service;
    service.set(u"A"_s, quick, f8);
    service.set(u"A"_s, previousFrame, both);
    service.holdRead = true;
    // Keep the automatic upload behind the edit timer until the manual check.
    Device device(path, service, true, 10'000, 60'000);
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the initial read for a local edit");
    require(device.store.setValue(font, 22), "start the edit timer");
    QCoreApplication::processEvents();
    service.holdRead = false;
    service.release();
    waitUntil([&] { return !device.sync.checking(); }, "first projection completes");
    require(service.writes == 0 && device.store.value(previousFrame) == f9,
            "the pin release is visible locally and still waiting for upload");
    require(device.store.setValue(quick, f10), "release F8 before the repair is sent");
    device.check();
    require(service.unchanged == 1 && device.store.value(previousFrame) == both &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == both &&
                service.operation(u"A"_s, quick).value(u"value"_s) == f10,
            "an unchanged server revision must still account for a new local owner");
}

void restartDuringPinRepair(const QString& path, bool committed) {
    Service service;
    service.set(u"A"_s, quick, f8);
    service.holdWrite = true;
    {
        Device device(path, service);
        require(device.store.setValue(previousFrame, both), "seed two pin aliases");
        device.signIn(u"A"_s);
        waitUntil([&] { return service.held.size() == 1; }, "checkpoint the projected seed");
        require(device.store.value(previousFrame) == f9,
                "the shared key hides F8 during the first sync");
    }
    // The process never sees the response. Moving Quick save before the write
    // invalidates its revision. Moving it afterwards leaves an accepted release.
    service.holdWrite = false;
    if (!committed)
        service.set(u"A"_s, quick, f10);
    service.release();
    if (committed)
        service.set(u"A"_s, quick, f10);
    Device restored(path, service);
    restored.signInAndSync(u"A"_s);
    const auto& expected = committed ? f9 : both;
    require(restored.store.value(previousFrame) == expected &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == expected &&
                service.writes == (committed ? 1 : 2),
            "restart must retry only uncommitted repairs using the full seed");
}

void signOutDuringPinRepair(const QString& path) {
    Service service;
    service.set(u"A"_s, quick, f8);
    service.set(u"A"_s, previousFrame, both);
    service.holdWrite = true;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "interrupt an automatic pin repair");
    device.account.signOut();
    service.set(u"A"_s, quick, f9);
    service.holdWrite = false;
    service.release();
    device.signInAndSync(u"A"_s);
    require(device.store.value(previousFrame) == f8 &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == f8,
            "sign-out must not convert an unfinished server repair into a private assignment");
}

void pendingPinUpgrade(const QString& path, const QJsonValue& cloudQuick,
                       const QJsonArray& expectedCloud, const QJsonArray& expectedLocal) {
    Service service;
    if (!cloudQuick.isUndefined())
        service.set(u"A"_s, quick, cloudQuick);
    const auto owner = service.profileKey(u"A"_s);
    {
        const QJsonObject edit{
            {u"sequence"_s, u"1"_s},
            {u"operation"_s, QJsonObject{{u"op"_s, u"set"_s}, {u"value"_s, both}}}};
        const QJsonObject profile{{u"joined"_s, true},
                                  {u"read"_s, true},
                                  {u"confirmed"_s, service.snapshots[u"A"_s]},
                                  {u"values"_s, QJsonObject{{quick, f8}, {previousFrame, both}}},
                                  {u"local_only"_s, QJsonArray{quick}},
                                  {u"sequence"_s, u"1"_s},
                                  {u"pending"_s, QJsonObject{{previousFrame, edit}}}};
        const QJsonObject journal{{u"version"_s, 1},
                                  {u"profiles"_s, QJsonObject{{owner, profile}}}};
        ConfigurationStore store(path, true, true);
        require(store.setCloudSyncState(journal) && store.flushNow().success,
                "persist a legacy pending pin edit and a private shared key");
    }
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    require(service.operation(u"A"_s, previousFrame).value(u"value"_s) == expectedCloud &&
                device.store.value(previousFrame) == expectedLocal &&
                service.operation(u"A"_s, quick).value(u"value"_s) == cloudQuick,
            "only the current cloud assignment may displace an alias from a pending upload");
}

void explicitEnterSyncs(const QTemporaryDir& temp) {
    const QJsonObject ctrlC{{u"portable"_s, u"Ctrl+C"_s}};
    const QJsonObject enter{{u"portable"_s, u"Enter"_s}};
    const QJsonArray assigned{ctrlC, enter};
    Service service;
    service.set(u"A"_s, copy, assigned);
    Device first(temp.filePath(u"explicit-enter.json"_s), service);
    first.signInAndSync(u"A"_s);
    require(first.store.value(copy) == assigned && service.writes == 0,
            "live Copy assignments retain Enter without a repair upload");

    require(first.store.setValues({{copy, QJsonArray{ctrlC}}, {nextFrame, QJsonArray{enter}}}),
            "transfer Enter from shared Copy to a pin command");
    first.check();
    require(service.lastChangeGroups().contains({copy, nextFrame}) &&
                service.operation(u"A"_s, nextFrame).value(u"value"_s) == QJsonArray{enter},
            "release and transfer Enter in the same upload group");
    require(first.store.setValues({{nextFrame, QJsonArray{}}, {quick, QJsonArray{enter}}}),
            "assign Enter to Quick save");
    first.check();
    const auto writes = service.writes;
    Device second(temp.filePath(u"synced-enter.json"_s), service);
    second.signInAndSync(u"A"_s);
    require(second.store.value(quick) == QJsonArray{enter} &&
                second.store.value(copy) == QJsonArray{ctrlC} && service.writes == writes,
            "another device receives the explicit Enter override without adding it to Copy");

    const QJsonArray unsupported{enter, QJsonObject{{u"portable"_s, u"UnknownFutureKey"_s}}};
    service.set(u"A"_s, copy, unsupported);
    second.check();
    require(second.store.value(copy) == QJsonArray{ctrlC} && service.writes == writes &&
                service.operation(u"A"_s, copy).value(u"value"_s) == unsupported,
            "an unsupported alias prevents rewriting the entire cloud action");
}

void privateShortcutsStayLocalDuringRepair(const QString& path) {
    Service service;
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    require(device.store.setValue(quick, f8, ConfigurationWriteOrigin::ImportDefaults),
            "an implicit imported shortcut must stay on this device");
    service.set(u"A"_s, previousFrame, both);
    device.check();
    require(device.store.value(previousFrame) == f9 && service.operation(u"A"_s, quick).isEmpty() &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == both,
            "a private shared shortcut must not displace a cloud assignment");
    require(device.store.setValues(
                {{quick, QJsonArray{}}, {previousFrame, QJsonArray{f8.first(), f10.first()}}},
                ConfigurationWriteOrigin::ImportDefaults),
            "keep a private pin shortcut");
    service.set(u"A"_s, quick, f8);
    device.check();
    require(device.store.value(previousFrame) == f10 &&
                service.operation(u"A"_s, previousFrame).value(u"value"_s) == f9,
            "Quick save displaces F8 publicly and locally without uploading the private F10");
}

void sharedShortcutUpgrade(const QString& path) {
    const auto save = u"screenshot_shortcuts/save_as_file"_s;
    const auto retired = u"pin_to_screen_shortcuts/save_as_file"_s;
    const QJsonArray enter{QJsonObject{{u"portable"_s, u"Enter"_s}}};
    Service service;
    service.set(u"A"_s, retired, f9);
    service.set(u"A"_s, quick, f8);
    service.set(u"A"_s, previousFrame, both);
    service.set(u"A"_s, copy, QJsonArray{QJsonObject{{u"portable"_s, u"Num+Enter"_s}}});
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    const auto verify = [&] {
        require(
            device.store.value(save) == device.store.defaultValue(save) &&
                device.store.value(copy) == enter && device.store.value(quick) == f8 &&
                device.store.value(previousFrame) == f9 &&
                !device.store.snapshot().contains(retired) &&
                !QJsonDocument(device.store.cloudSyncState()).toJson().contains(retired.toUtf8()),
            "cloud migration ignores old pin overrides and removes only overlapping keys");
    };
    verify();
    const auto writes = service.writes;
    device.check();
    verify();
    require(service.writes == writes,
            "an unchanged snapshot does not upload shortcut repairs again");
    const QJsonArray updated{enter.first(), f9.first()};
    service.set(u"A"_s, copy, updated);
    device.check();
    require(device.store.value(copy) == updated &&
                device.store.value(previousFrame) == QJsonArray{},
            "a shared-only cloud update can release the final local pin shortcut");
    service.set(u"A"_s, previousFrame, both);
    device.check();
    require(device.store.value(previousFrame) == QJsonArray{},
            "a later pin-only update cannot take active shared shortcuts");
    device.signInAndSync(u"B"_s);
    device.check();
    require(device.store.value(copy) == device.store.defaultValue(copy),
            "the other account retains its own Copy shortcut");
    device.signInAndSync(u"A"_s);
    device.check();
    require(device.store.value(copy) == updated &&
                device.store.value(previousFrame) == QJsonArray{},
            "restoring a profile retains the migrated shortcuts");
}

void run(const QTemporaryDir& temp) {
    for (const auto timing :
         {EditTiming::BeforeLogin, EditTiming::AfterLogin, EditTiming::DuringUpload}) {
        sharedChordRequiresDefaultOwner(temp, timing);
        confirmedShortcutSurvivesLocalConflict(temp, timing);
    }
    independentEditAlongsideSwap(temp.filePath(u"independent-stop.json"_s));
    explicitOwnerAndDependentsAreAtomic(temp.filePath(u"seeded-owner.json"_s), true);
    explicitOwnerAndDependentsAreAtomic(temp.filePath(u"explicit-owner.json"_s), false);
    privateOverrideCannotChangePublicOwner(temp);
    privateOwnerSurvivesLostRepairReply(temp.filePath(u"repair-reply.json"_s));
    rejectedEditKeepsConfirmedOwner(temp.filePath(u"rejected-owner.json"_s));
    unsupportedOwnerDefersRepair(temp.filePath(u"unsupported-owner.json"_s));
    partialDefaultOwnerSyncsWithDependent(temp);
    partialDefaultRecomputedOnConflict(temp.filePath(u"partial-default-retry.json"_s));
    explicitShortcutTakesPrecedenceOverMissingDefault(temp);
    localAliasesSurviveCloudConflicts(temp.filePath(u"local-aliases.json"_s));
    clearWhileHiddenReplacesSavedShortcut(temp.filePath(u"clear-while-hidden.json"_s));
    missingSharedDefaultStillDisplacesPinAlias(temp.filePath(u"implicit-pin-owner.json"_s));
    privateOwnerTemporarilyHidesCloudAlias(temp.filePath(u"private-owner.json"_s));
    v14RecordingAndResetRemainIndependent(temp);
    releasedSharedKeyConverges(temp);
    privateShortcutsStayLocalDuringRepair(temp.filePath(u"private-shortcuts.json"_s));
    seedAndPinReleaseAreAtomic(temp.filePath(u"seed-and-release.json"_s));
    competingRepairs(temp);
    pendingAliasMatchesPreviousCloudValue(temp.filePath(u"unchanged-pin.json"_s));
    localChangeBeforeRepairUpload(temp.filePath(u"unsent-repair.json"_s));
    restartDuringPinRepair(temp.filePath(u"accepted-repair.json"_s), true);
    restartDuringPinRepair(temp.filePath(u"stale-repair.json"_s), false);
    signOutDuringPinRepair(temp.filePath(u"interrupted-repair.json"_s));
    pendingPinUpgrade(temp.filePath(u"private-quick.json"_s), QJsonValue::Undefined, both, f9);
    pendingPinUpgrade(temp.filePath(u"released-quick.json"_s), f10, both, both);
    pendingPinUpgrade(temp.filePath(u"cloud-quick.json"_s), f9, f8, f8);
    explicitEnterSyncs(temp);
    sharedShortcutUpgrade(temp.filePath(u"shared-upgrade.json"_s));
}
} // namespace shared_shortcuts

void retiredShortcutJournal(const QString& path) {
    const auto copy = u"screenshot_shortcuts/copy_to_clipboard"_s;
    const auto old = u"pin_to_screen_shortcuts/copy_to_clipboard"_s;
    const QJsonArray enter{u"Return"_s};
    const QJsonObject values{{copy, enter}, {old, QJsonArray{u"F8"_s}}};
    const QJsonObject assigned{{u"op"_s, u"set"_s}, {u"value"_s, enter}};
    const QJsonObject edit{{u"sequence"_s, u"1"_s},
                           {u"operation"_s, assigned},
                           {u"shortcut_repair"_s, assigned},
                           {u"fallback"_s, enter},
                           {u"base"_s, assigned}};
    const QJsonObject pending{{old, edit}, {copy, edit}};
    const QJsonObject profile{{u"values"_s, values},
                              {u"seed"_s, values},
                              {u"pending"_s, pending},
                              {u"sent"_s, QJsonObject{{old, edit}}},
                              {u"confirmed"_s, values},
                              {u"deferred_bindings"_s, values},
                              {u"local_only"_s, QJsonArray{old}}};
    const QJsonObject journal{{u"version"_s, 1},
                              {u"signed_out"_s, values},
                              {u"signed_out_local_only"_s, QJsonArray{old}},
                              {u"profiles"_s, QJsonObject{{u"other"_s, profile}}}};
    {
        ConfigurationStore store(path, true, true);
        require(store.setCloudSyncState(journal) && store.flushNow().success,
                "persist a legacy shortcut journal");
    }
    ConfigurationStore store(path, true, true);
    const auto state = store.cloudSyncState();
    const auto upgraded = state.value(u"profiles"_s).toObject().value(u"other"_s).toObject();
    const auto migrated = upgraded.value(u"pending"_s).toObject().value(copy).toObject();
    const auto operation = migrated.value(u"operation"_s).toObject();
    require(state.value(u"version"_s) == snow_shot::storage::cloudSyncJournalVersion &&
                upgraded.value(u"resume"_s).toBool() &&
                !QJsonDocument(state).toJson().contains(old.toUtf8()) &&
                state.value(u"signed_out"_s).toObject().value(copy) == QJsonArray{} &&
                upgraded.value(u"seed"_s).toObject().value(copy) == QJsonArray{} &&
                upgraded.value(u"deferred_bindings"_s).toObject().value(copy) == QJsonArray{} &&
                migrated.value(u"fallback"_s) == QJsonArray{} &&
                migrated.value(u"shortcut_repair"_s) == operation &&
                migrated.value(u"base"_s) == assigned && operation.value(u"op"_s) == u"clear"_s &&
                operation.value(u"value"_s) == QJsonArray{} && store.flushNow().success &&
                ConfigurationStore(path, true, false).cloudSyncState() == state,
            "inactive profiles and pending uploads cannot reintroduce retired pin keys or Enter");
}

void simultaneousReleasesDoNotExposeATie(const QString& path) {
    const auto move = u"screenshot_shortcuts/move_tool"_s;
    const auto ocr = u"screenshot_shortcuts/text_recognition"_s;
    const auto translation = u"screenshot_shortcuts/text_translation"_s;
    Service service;
    for (const auto& key : {move, ocr, translation})
        service.set(u"A"_s, key, shared_shortcuts::f8);
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    require(device.store.setValues({{move, QJsonArray{}}, {translation, QJsonArray{}}, {font, 21}}),
            "release the masking command and a competing owner");
    device.check();
    const auto groups = service.lastChangeGroups();
    require(groups.size() == 2 && groups.contains({move, translation}) && groups.contains({font}) &&
                service.operation(u"A"_s, ocr).value(u"value"_s) == shared_shortcuts::f8,
            "a partial sync cannot expose a tie on an unchanged action");
}

void transferWithUnchangedOwner(const QString& path) {
    const auto selection = u"screenshot_shortcuts/toggle_cursor_visibility"_s;
    const auto pin = u"screenshot_shortcuts/pin_to_screen"_s;
    const auto line = u"drawing_shortcuts/line"_s;
    Service service;
    service.set(u"A"_s, selection, shared_shortcuts::f10);
    service.set(u"A"_s, pin, shared_shortcuts::f10);
    service.set(u"A"_s, line, QJsonArray{});
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    // Pin stays available in the editor before this transfer and in screenshot
    // selection afterwards. Acquiring Line first would leave Pin nowhere to run.
    require(device.store.setValues(
                {{selection, QJsonArray{}}, {line, shared_shortcuts::f10}, {font, 22}}),
            "transfer a chord shared with an unchanged command");
    device.check();
    const auto groups = service.lastChangeGroups();
    require(groups.size() == 2 && groups.contains({selection, line}) && groups.contains({font}) &&
                service.operation(u"A"_s, pin).value(u"value"_s) == shared_shortcuts::f10 &&
                service.operation(u"A"_s, line).value(u"value"_s) == shared_shortcuts::f10,
            "the transfer is atomic and unrelated preferences can still sync independently");
}

void sharedCanvasShortcutEditsAreIndependent(const QString& path) {
    const auto line = u"drawing_shortcuts/line"_s;
    const auto print = u"screenshot_shortcuts/print"_s;
    const QJsonArray chord{QJsonObject{{u"portable"_s, u"Ctrl+Shift+F17"_s}}};
    Service service;
    service.set(u"A"_s, line, chord);
    service.set(u"A"_s, print, QJsonArray{});
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();

    // Unlike an exclusive chord, this one can be active in both contexts at once.
    service.permanentlyRejectedKey = line;
    require(device.store.setValues({{line, QJsonArray{}}, {print, chord}}),
            "transfer a shareable chord across canvas scopes");
    waitUntil(
        [&] {
            return service.operation(u"A"_s, print).value(u"value"_s) == chord &&
                   !device.sync.checking();
        },
        "a rejected drawing edit must not block a compatible screenshot binding");
    require(service.operation(u"A"_s, line).value(u"value"_s) == chord,
            "the server retains both compatible bindings");
}

void atomicShortcutSwap(const QString& path, const QString& first, const QString& second,
                        const QString& shortcut = u"Ctrl+Shift+F17"_s) {
    const QJsonArray firstChord{QJsonObject{{u"portable"_s, shortcut}}};
    const QJsonArray secondChord{QJsonObject{{u"portable"_s, u"Ctrl+Shift+F18"_s}}};
    Service service;
    service.set(u"A"_s, first, firstChord);
    service.set(u"A"_s, second, secondChord);
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();
    require(device.store.setValues({{first, secondChord}, {second, firstChord}, {font, 22}}),
            "submit two dependent bindings and an independent font size");
    device.check();
    const auto groups = service.lastChangeGroups();
    require(groups.size() == 2 && groups.contains({first, second}) && groups.contains({font}) &&
                service.operation(u"A"_s, first).value(u"value"_s) == secondChord &&
                service.operation(u"A"_s, second).value(u"value"_s) == firstChord &&
                service.operation(u"A"_s, font).value(u"value"_s).toInt() == 22,
            "a swap commits in one wire group and the independent edit in another");

    service.permanentlyRejectedKey = first;
    require(device.store.setValues({{first, firstChord}, {second, secondChord}, {font, 23}}),
            "submit a swap with one rejected binding");
    waitUntil(
        [&] {
            return service.operation(u"A"_s, font).value(u"value"_s).toInt() == 23 &&
                   !device.sync.checking();
        },
        "the independent group commits despite the rejected swap");
    require(service.operation(u"A"_s, first).value(u"value"_s) == secondChord &&
                service.operation(u"A"_s, second).value(u"value"_s) == firstChord,
            "the rejected swap preserves both previous server bindings");
}

#ifdef Q_OS_WIN
void explorerSettingsOnUpgrade(const QString& path) {
    Service service;
    const auto options = u"system/context_menu_options"_s;
    const auto scope = u"system/context_menu_mode"_s;
    const auto shortcut = u"context_menu_shortcuts/compress_images"_s;
    const auto legacyToggle = u"system/annotation_mode_when_opening_for_editing"_s;
    {
        ConfigurationStore legacy(path, true, true, 100);
        require(legacy.setCloudSyncState(
                    {{u"version"_s, 1}, {u"signed_out"_s, QJsonObject{{legacyToggle, false}}}}) &&
                    legacy.flushNow().success,
                "persist a signed-out baseline that has no modern Explorer settings");
    }
    service.set(u"A"_s, legacyToggle, true);
    Device device(path, service);
    device.signIn(u"A"_s);
    const QJsonArray annotate{u"pin_to_screen_and_annotate"_s};
    waitUntil([&] { return device.store.value(options) == annotate; },
              "migrate the account's legacy annotation setting");
    device.check();
    const QJsonArray tools{u"stitch_images"_s, u"edit_images"_s};
    service.set(u"A"_s, options, tools);
    service.set(u"A"_s, u"system/context_menu_merge"_s, true);
    service.set(u"A"_s, scope, u"images_only"_s);
    const QJsonArray accessKey{QJsonObject{{u"portable"_s, u"C"_s}}};
    service.set(u"A"_s, shortcut, accessKey);
    device.check();
    require(device.store.value(options) == tools && device.store.value(scope) == u"images_only"_s &&
                device.store.value(shortcut) == accessKey &&
                device.store.value(u"system/context_menu_merge"_s) == true,
            "modern Explorer settings override legacy annotation and retain a hidden shortcut");

    device.account.signOut();
    service.holdRead = true;
    device.signIn(u"B"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the second account's first read");
    const QJsonArray pin{u"pin_to_screen"_s};
    require(device.store.value(options) == pin &&
                device.store.value(scope) == device.store.defaultValue(scope) &&
                device.store.value(shortcut) == QJsonArray{} &&
                device.store.value(u"system/context_menu_merge"_s) == false,
            "switching accounts restores the legacy baseline before reading the cloud");
    service.holdRead = false;
    service.release();
    device.check();
    require(service.operation(u"B"_s, options).isEmpty() &&
                service.operation(u"B"_s, scope).isEmpty() &&
                service.operation(u"B"_s, shortcut).isEmpty(),
            "the second account cannot upload the previous account's Explorer settings");
}

void writeLegacyExplorerProfile(const QString& path, const Service& service,
                                const QJsonObject& profile, const QString& scope) {
    const auto toggle = u"system/annotation_mode_when_opening_for_editing"_s;
    const auto owner = service.profileKey(u"A"_s);
    const QJsonObject journal{{u"version"_s, 1},
                              {u"signed_out"_s, QJsonObject{{toggle, false}}},
                              {u"profiles"_s, QJsonObject{{owner, profile}}}};
    const QJsonObject document{
        {u"storage"_s, QJsonObject{{u"schema_version"_s, 11}}},
        {u"system"_s, QJsonObject{{u"context_menu_mode"_s, scope},
                                  {u"annotation_mode_when_opening_for_editing"_s, false}}},
        {u"context_menu_shortcuts"_s, QJsonObject{{u"edit_with_snow_shot"_s, QJsonArray{u"K"_s}}}},
        {u"_cloud_settings_sync"_s, journal}};
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
                file.write(QJsonDocument(document).toJson()) > 0,
            "persist a v11 installation with local Explorer settings and a signed-out journal");
}

void explorerDeviceSettingsOnUpgrade(const QString& path) {
    const auto toggle = u"system/annotation_mode_when_opening_for_editing"_s;
    const auto scope = u"system/context_menu_mode"_s;
    const auto options = u"system/context_menu_options"_s;
    const auto pin = u"context_menu_shortcuts/pin_to_screen"_s;
    const auto annotate = u"context_menu_shortcuts/pin_to_screen_and_annotate"_s;
    const QJsonArray key{QJsonObject{{u"portable"_s, u"K"_s}}};
    Service service;
    const QJsonObject existing{{u"joined"_s, true}, {u"values"_s, QJsonObject{{toggle, true}}}};
    writeLegacyExplorerProfile(path, service, existing, u"disabled"_s);
    Device device(path, service);
    require(device.store.value(scope) == u"disabled"_s && device.store.value(pin) == key,
            "the signed-out v11 installation retains its disabled menu and custom access key");
    device.signInAndSync(u"A"_s);
    require(device.store.value(scope) == u"disabled"_s &&
                device.store.value(options) == QJsonArray{} &&
                device.store.value(annotate) == key && device.store.value(pin) == QJsonArray{},
            "an existing account inherits the device scope and the access key for its own action");
    device.account.signOut();
    device.signInAndSync(u"B"_s);
    require(device.store.value(scope) == u"disabled"_s &&
                device.store.value(options) == QJsonArray{} && device.store.value(pin) == key &&
                device.store.value(annotate) == QJsonArray{} &&
                service.operation(u"B"_s, pin).value(u"value"_s) == key,
            "a new account inherits the signed-out scope and access key after switching accounts");
}

void pendingExplorerEditOnUpgrade(const QString& path, bool sent, bool modern) {
    const auto toggle = u"system/annotation_mode_when_opening_for_editing"_s;
    const auto options = u"system/context_menu_options"_s;
    const auto set = [](bool value) {
        return QJsonObject{{u"op"_s, u"set"_s}, {u"value"_s, value}};
    };
    const auto edit = [&](bool desired, int sequence) {
        return QJsonObject{{u"operation"_s, set(desired)},
                           {u"base"_s, set(!sent)},
                           {u"fallback"_s, !sent},
                           {u"sequence"_s, QString::number(sequence)}};
    };
    const QJsonArray editImages{u"edit_images"_s};
    Service service;
    service.set(u"A"_s, toggle, true);
    if (modern)
        service.set(u"A"_s, options, editImages);
    QJsonObject profile{{u"joined"_s, true},
                        {u"read"_s, true},
                        {u"revision"_s, QString::number(service.revisions.value(u"A"_s))},
                        {u"client_version"_s, QCoreApplication::applicationVersion()},
                        {u"sequence"_s, u"2"_s},
                        {u"values"_s, QJsonObject{{toggle, false}}},
                        {u"confirmed"_s, QJsonObject{{toggle, set(!sent)}}},
                        {u"pending"_s, QJsonObject{{toggle, edit(false, 2)}}}};
    // The first upload reached the server before the second edit went offline.
    if (sent)
        profile.insert(u"sent"_s, QJsonObject{{toggle, edit(true, 1)}});
    writeLegacyExplorerProfile(path, service, profile, u"image_files"_s);
    Device device(path, service);
    device.signInAndSync(u"A"_s);
    const auto expected = modern ? editImages : QJsonArray{u"pin_to_screen"_s};
    require(device.store.value(options) == expected &&
                service.operation(u"A"_s, options).value(u"value"_s) == expected &&
                service.operation(u"A"_s, toggle) == set(true),
            "reconcile the legacy edit under its modern key while preserving newer cloud options");
}
#endif

void mousePreferencesOnUpgrade(const QString& path) {
    using namespace snow_shot::mouse;
    Service service;
    service.set(u"A"_s, u"screenshot/double_click_action"_s, u"quick_save"_s);
    service.set(u"A"_s, u"screenshot/middle_mouse_button_action"_s, u"quick_save"_s);
    const auto menu = definition(Action::Menu).key();
    const auto close = definition(Action::Close).key();
    const Binding right{Kind::Click, Qt::RightButton};
    const Binding side{Kind::DoubleClick, Qt::BackButton, Qt::ShiftModifier};
    service.set(u"A"_s, menu, encode(side));
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();
    require(
        device.store.mouseAction(Category::Screenshot, {Kind::DoubleClick, Qt::LeftButton}) ==
                Action::ShotQuickSave &&
            !device.store.mouseAction(Category::Screenshot, {Kind::Click, Qt::MiddleButton}) &&
            device.store.mouseAction(Category::Pinned, side) == Action::Menu &&
            service.operation(u"A"_s, definition(Action::ShotQuickSave).key()).value(u"value"_s) ==
                encode({Kind::DoubleClick, Qt::LeftButton}),
        "legacy cloud actions seed the current platform independently of new pinned preferences");
    require(
        device.store.setValues({{menu, encode(right)},
                                {close, encode({Kind::Click, Qt::BackButton, Qt::ShiftModifier})}}),
        "reassign the single-click family released by Menu");
    device.check();
    require(service.lastChangeGroups().contains({menu, close}),
            "a click and double-click transfer is synchronized as one group");
}

void signedOutMouseEditMergesWithLegacyCloud(const QString& path) {
    using namespace snow_shot::mouse;
    const auto fineOpacity = definition(Action::FineOpacity).key();
    const Binding wheel{Kind::Wheel, Qt::NoButton, Qt::ShiftModifier};
    const Binding doubleClick{Kind::DoubleClick, Qt::LeftButton};
    Service service;
    service.set(u"A"_s, u"pin_to_screen/double_click_action"_s, u"thumbnail_mode"_s);
    Device device(path, service);
    require(device.store.setValue(fineOpacity, encode(wheel)), "customize the wheel before login");
    device.signIn(u"A"_s);
    device.check();
    require(device.store.mouseAction(Category::Pinned, doubleClick) == Action::Thumbnail &&
                device.store.mouseAction(Category::Pinned, wheel) == Action::FineOpacity &&
                service.operation(u"A"_s, definition(Action::Thumbnail).key()).value(u"value"_s) ==
                    encode(doubleClick) &&
                service.operation(u"A"_s, fineOpacity).value(u"value"_s) == encode(wheel),
            "first login merges the legacy cloud click with the customized local wheel");
}

void pendingLegacyMouseEditsOnUpgrade(const QString& path) {
    using namespace snow_shot::mouse;
    const auto pin = u"pin_to_screen/double_click_action"_s;
    const auto shot = u"screenshot/double_click_action"_s;
    const Binding doubleClick{Kind::DoubleClick, Qt::LeftButton};
    const auto set = [](QString value) {
        return QJsonObject{{u"op"_s, u"set"_s}, {u"value"_s, value}};
    };
    const auto edit = [&](QString base, QString desired, QString sequence) {
        return QJsonObject{{u"operation"_s, set(desired)},
                           {u"base"_s, set(base)},
                           {u"fallback"_s, base},
                           {u"sequence"_s, sequence}};
    };
    Service service;
    {
        Device device(path, service);
        device.signIn(u"A"_s);
        device.check();
        const auto owner = device.store.cloudSyncState().value(u"owner"_s).toString();
        device.account.signOut();
        service.set(u"A"_s, pin, u"close"_s);
        service.set(u"A"_s, shot, u"quick_save"_s);
        auto state = device.store.cloudSyncState();
        const QJsonObject profile{
            {u"joined"_s, true},
            {u"read"_s, true},
            {u"revision"_s, QString::number(service.revisions.value(u"A"_s))},
            {u"client_version"_s, QCoreApplication::applicationVersion()},
            {u"sequence"_s, u"2"_s},
            {u"values"_s, QJsonObject{{pin, u"reset_zoom"_s}, {shot, u"ocr"_s}}},
            {u"confirmed"_s, QJsonObject{{pin, set(u"close"_s)}, {shot, set(u"save"_s)}}},
            {u"pending"_s, QJsonObject{{pin, edit(u"close"_s, u"reset_zoom"_s, u"1"_s)},
                                       {shot, edit(u"save"_s, u"ocr"_s, u"2"_s)}}}};
        state[u"profiles"_s] = QJsonObject{{owner, profile}};
        require(device.store.setCloudSyncState(state) && device.store.flushNow().success,
                "persist a pre-upgrade account with two pending mouse edits");
    }
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();
    require(device.store.mouseAction(Category::Pinned, doubleClick) == Action::ResetZoom &&
                service.operation(u"A"_s, definition(Action::ResetZoom).key()).value(u"value"_s) ==
                    encode(doubleClick) &&
                service.operation(u"A"_s, pin) == set(u"close"_s),
            "an unconflicted legacy edit is uploaded under its modern key only");
    require(
        device.store.mouseAction(Category::Screenshot, doubleClick) == Action::ShotQuickSave &&
            service.operation(u"A"_s, definition(Action::ShotQuickSave).key()).value(u"value"_s) ==
                encode(doubleClick) &&
            service.operation(u"A"_s, shot) == set(u"quick_save"_s),
        "a conflicting legacy edit yields to the newer cloud value");
}

void mousePreferencesStayWithTheirAccount(const QString& path) {
    using namespace snow_shot::mouse;
    const auto legacy = u"screenshot/double_click_action"_s;
    const Binding doubleClick{Kind::DoubleClick, Qt::LeftButton};
    Service service;
    {
        Device oldDevice(path, service);
        oldDevice.signIn(u"B"_s);
        oldDevice.check();
        const auto profileKey = oldDevice.store.cloudSyncState().value(u"owner"_s).toString();
        require(!profileKey.isEmpty(), "find the saved account profile");
        oldDevice.account.signOut();
        auto state = oldDevice.store.cloudSyncState();
        state[u"signed_out"_s] = QJsonObject{};
        state[u"profiles"_s] =
            QJsonObject{{profileKey, QJsonObject{{u"joined"_s, true},
                                                 {u"values"_s, QJsonObject{{legacy, u"save"_s}}}}}};
        require(oldDevice.store.setCloudSyncState(state), "write a pre-upgrade account profile");
        require(oldDevice.store.flushNow().success, "persist the pre-upgrade account profile");
    }
    service.set(u"A"_s, legacy, u"quick_save"_s);
    service.set(u"B"_s, legacy, u"ocr"_s);
    service.set(u"B"_s, u"screenshot/middle_mouse_button_action"_s, u"quick_save"_s);
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();
    require(device.store.mouseAction(Category::Screenshot, doubleClick) == Action::ShotQuickSave,
            "account A uses its legacy quick save");
    device.account.signOut();
    service.holdRead = true;
    device.signIn(u"B"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the account's first snapshot");
    require(device.store.mouseAction(Category::Screenshot, doubleClick) == Action::ShotSave,
            "offline restore uses the cached legacy action");
    const Binding middle{Kind::Click, Qt::MiddleButton};
    const auto cancel = definition(Action::ShotCancel).key();
    require(device.store.setValues(
                {{definition(Action::ShotPin).key(), encode({})}, {cancel, encode(middle)}}),
            "transfer the middle click while offline");
    service.holdRead = false;
    service.release();
    device.check();
    require(device.store.mouseAction(Category::Screenshot, middle) == Action::ShotCancel &&
                service.operation(u"B"_s, cancel).value(u"value"_s) == encode(middle),
            "the explicit middle click takes precedence over a conflicting legacy cloud gesture");
    require(device.store.mouseAction(Category::Screenshot, doubleClick) == Action::ShotOcr &&
                service.operation(u"B"_s, definition(Action::ShotOcr).key()).value(u"value"_s) ==
                    encode(doubleClick),
            "the latest cloud legacy action supersedes the restored offline cache for account B");
    device.account.signOut();
    device.signIn(u"A"_s);
    device.check();
    require(device.store.mouseAction(Category::Screenshot, doubleClick) == Action::ShotQuickSave,
            "switching back restores account A's migrated action");
}

void modernMouseSnapshotSupersedesLegacyClaims(const QString& path) {
    using namespace snow_shot::mouse;
    const auto legacy = u"screenshot/middle_mouse_button_action"_s;
    const auto pin = definition(Action::ShotPin).key();
    const auto save = definition(Action::ShotSave).key();
    const auto quickSave = definition(Action::ShotQuickSave).key();
    const auto cancel = definition(Action::ShotCancel).key();
    const Binding middle{Kind::Click, Qt::MiddleButton};
    const Binding side{Kind::Click, Qt::ForwardButton, Qt::ShiftModifier};
    Service service;
    {
        Device olderDevice(path, service);
        olderDevice.signIn(u"A"_s);
        olderDevice.check();
        const auto state = olderDevice.store.cloudSyncState();
        const auto accountKey = state.value(u"owner"_s).toString();
        require(!accountKey.isEmpty(), "find the joined account profile");
        olderDevice.account.signOut();
        auto legacyState = olderDevice.store.cloudSyncState();
        legacyState[u"profiles"_s] = QJsonObject{
            {accountKey, QJsonObject{{u"joined"_s, true},
                                     {u"values"_s, QJsonObject{{legacy, u"quick_save"_s}}}}}};
        require(olderDevice.store.setCloudSyncState(legacyState) &&
                    olderDevice.store.flushNow().success,
                "save the joined profile in its legacy format");
    }
    service.set(u"A"_s, legacy, u"quick_save"_s);
    service.set(u"A"_s, pin, encode({}));
    service.set(u"A"_s, save, encode(middle));
    service.holdRead = true;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return service.held.size() == 1; }, "hold the first modern snapshot");
    require(device.store.mouseAction(Category::Screenshot, middle) == Action::ShotQuickSave,
            "the old profile initially restores the legacy gesture");
    require(device.store.setValue(cancel, encode(side)),
            "record a modern local edit while the first snapshot is in flight");
    service.holdRead = false;
    service.release();
    device.check();
    require(device.store.mouseAction(Category::Screenshot, middle) == Action::ShotSave &&
                device.store.value(quickSave) == encode({}) &&
                service.operation(u"A"_s, quickSave).isEmpty(),
            "the partial modern snapshot replaces the migrated claim without uploading it");
    require(device.store.mouseAction(Category::Screenshot, side) == Action::ShotCancel &&
                service.operation(u"A"_s, cancel).value(u"value"_s) == encode(side),
            "the pending modern local edit survives reconciliation");
}

void expertTranslationModel(const QString& path) {
    const auto model = u"screenshot_translation/model"_s;
    Service service;
    service.set(u"A"_s, model, u"free-translation"_s);
    Device device(path, service);
    device.signIn(u"A"_s);
    device.check();
    device.sync.setEnabled(false);
    require(device.store.setValue(model, u"expert-model"_s), "select Expert Model while paused");
    device.sync.setEnabled(true);
    device.check();
    require(device.store.value(model) == u"expert-model"_s &&
                service.operation(u"A"_s, model).value(u"value"_s) == u"free-translation"_s,
            "Expert Model stays selected locally when a supported cloud model arrives");
    require(device.store.setValue(model, u"fast-translation"_s), "select a syncable model");
    device.check();
    require(service.operation(u"A"_s, model).value(u"value"_s) == u"fast-translation"_s,
            "explicitly selecting a supported model resumes model sync");
}

void translationPreferenceEdits(const QString& path) {
    const auto targetKey = u"screenshot_translation/target_language"_s;
    Service service;
    const QJsonObject reset{{u"op"_s, u"reset"_s}};
    service.snapshots[u"A"_s].insert(targetKey, reset);
    ++service.revisions[u"A"_s];
    Device device(path, service);
    snow_shot::presentation::TranslationPageController translation(device.client, device.store,
                                                                   QLocale::English);
    device.signIn(u"A"_s);
    device.check();
    const QString target = translation.preferences().targetLanguage;
    require(translation.setPreferences({.sourceLanguage = u"ja"_s}), "change the source language");
    device.check();
    require(service.snapshots.value(u"A"_s).size() == 2 &&
                service.operation(u"A"_s, u"screenshot_translation/source_language"_s)
                        .value(u"value"_s) == u"ja"_s &&
                service.operation(u"A"_s, targetKey) == reset,
            "changing one language preserves reset and missing records for untouched fields");
    require(translation.setPreferences({.targetLanguage = target}),
            "explicitly choose the displayed target");
    device.check();
    require(service.operation(u"A"_s, targetKey).value(u"value"_s) == target,
            "an explicit choice replaces the target reset marker");
}

void unsupportedService(const QString& path) {
    Service service;
    service.unavailable = 404;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return service.reads == 1; }, "custom service checked");
    device.sync.syncNow();
    require(service.writes == 0 && !device.sync.lastSuccessfulSync().isValid(),
            "unsupported endpoint does not initialize a snapshot or update success time");
}

void recoverLostAcknowledgement(const QString& path) {
    Service service;
    service.set(u"A"_s, theme, u"light"_s);
    {
        Device device(path, service);
        device.signIn(u"A"_s);
        waitUntil([&] { return device.sync.lastSuccessfulSync().isValid(); },
                  "initial sync persists");
        service.holdWrite = true;
        require(device.store.setValue(theme, u"dark"_s), "first edit on old process");
        waitUntil([&] { return service.held.size() == 1; }, "old process sends the first edit");
        require(device.store.setValue(theme, u"system"_s), "newer edit before shutdown");
        require(device.store.flushNow().success, "outbox and newer edit checkpoint together");
    }
    service.holdWrite = false;
    service.release();
    require(service.operation(u"A"_s, theme).value(u"value"_s) == QJsonValue(u"dark"_s),
            "server committed the original request without a client acknowledgement");
    Device restored(path, service);
    restored.now = restored.now.addSecs(7);
    restored.signIn(u"A"_s);
    waitUntil([&] { return restored.sync.lastSuccessfulSync() == restored.now; },
              "restored outbox settles");
    require(service.operation(u"A"_s, theme).value(u"value"_s) == QJsonValue(u"system"_s),
            "recovering the submitted operation keeps the newer edit pending");
}

void separateServiceAccounts(const QString& path) {
    Service first;
    Service second;
    first.set(u"same-name"_s, theme, u"dark"_s);
    second.set(u"same-name"_s, theme, u"light"_s);
    Device device(path, first);
    device.signIn(u"same-name"_s);
    waitUntil([&] { return device.sync.lastSuccessfulSync().isValid(); }, "first service syncs");
    first.holdRead = true;
    device.sync.syncNow();
    waitUntil([&] { return first.held.size() == 1; }, "first-service request is pending");
    require(device.store.setValue(font, 25), "pending edit belongs to the first service");
    require(device.client.setBaseUrl(second.origin()), "switch to a second account service");
    require(!device.sync.signedIn() && !device.sync.lastSuccessfulSync().isValid(),
            "new service starts with independent sync status");
    first.set(u"same-name"_s, theme, u"system"_s);
    first.release();
    device.now = device.now.addSecs(7);
    device.signIn(u"same-name"_s);
    waitUntil([&] { return device.sync.lastSuccessfulSync() == device.now; },
              "second service syncs");
    require(device.store.value(theme) == QJsonValue(u"light"_s) &&
                first.operation(u"same-name"_s, font).isEmpty() &&
                second.operation(u"same-name"_s, font).isEmpty(),
            "the previous service reply and pending edit cannot affect the new account");
}

void partialRejectionAndLocalFailure(const QString& path) {
    Service service;
    Device device(path, service);
    device.signIn(u"A"_s);
    waitUntil([&] { return device.sync.lastSuccessfulSync().isValid(); }, "initial success saved");
    const auto previousTime = device.sync.lastSuccessfulSync();
    service.permanentlyRejectedKey = font;
    device.now = device.now.addSecs(7);
    require(device.store.setValues({{font, 20}, {theme, u"dark"_s}}), "stage independent edits");
    waitUntil(
        [&] { return service.operation(u"A"_s, theme).value(u"value"_s) == QJsonValue(u"dark"_s); },
        "valid change makes progress alongside rejection");
    const int writes = service.writes;
    const int reads = service.reads;
    waitUntil(
        [&] {
            const auto state = device.store.cloudSyncState();
            const auto owner = state.value(u"owner"_s).toString();
            const auto profile = state.value(u"profiles"_s).toObject().value(owner).toObject();
            const auto edit = profile.value(u"pending"_s).toObject().value(font).toObject();
            return edit.value(u"rejection"_s) == QJsonValue(u"invalid_value"_s) &&
                   !device.store.isDirty() && !device.sync.checking();
        },
        "partial acknowledgement persisted");
    device.sync.syncNow();
    waitUntil([&] { return service.reads > reads && !device.sync.checking(); },
              "manual check after rejection");
    require(service.writes == writes && device.sync.lastSuccessfulSync() == previousTime &&
                device.store.value(font).toInt() == 20,
            "rejection preserves the local value and timestamp without resending it");

    device.store.suspendWrites(true);
    service.set(u"A"_s, theme, u"light"_s);
    const int newerRead = service.reads;
    device.sync.syncNow();
    waitUntil([&] { return service.reads > newerRead && !device.sync.checking(); },
              "download attempted with suspended writes");
    require(device.store.value(theme) == QJsonValue(u"dark"_s) &&
                device.sync.lastSuccessfulSync() == previousTime,
            "failed local save retains the last successful settings and timestamp");
    device.store.suspendWrites(false);
    service.permanentlyRejectedKey.clear();
    require(device.store.setValue(font, 22), "rejecting value corrected locally");
    device.check();
    require(device.store.value(theme) == QJsonValue(u"light"_s) &&
                service.operation(u"A"_s, font).value(u"value"_s).toInt() == 22,
            "writable retry completes remote changes and corrected upload");
}
} // namespace

int main(int argc, char* argv[]) {
    QGuiApplication application(argc, argv);
    QTemporaryDir temp;
    require(temp.isValid(), "temporary settings directory");
    if (application.arguments().contains(u"--drawing-cursor-only"_s)) {
        drawingCursorModeSync(temp.filePath(u"cursor-a.json"_s), temp.filePath(u"cursor-b.json"_s));
        drawingCursorModeOnUpgrade(temp.filePath(u"cursor-upgrade.json"_s));
        return 0;
    }
    if (application.arguments().contains(u"--color-picker-display-mode-only"_s)) {
        colorPickerDisplayModeSync(temp.filePath(u"first.json"_s), temp.filePath(u"second.json"_s));
        return 0;
    }
    if (application.arguments().contains(u"--global-mouse-only"_s)) {
        restoreImportedGlobalMouseBindings(temp.filePath(u"global-mouse-import.json"_s));
#ifndef Q_OS_MACOS
        globalMouseResetSync(temp.filePath(u"first.json"_s), temp.filePath(u"second.json"_s));
#endif
        return 0;
    }
    if (application.arguments().contains(u"--global-shortcut-reset-only"_s)) {
        globalShortcutResetSync(temp.filePath(u"first.json"_s), temp.filePath(u"second.json"_s));
        return 0;
    }
#ifdef Q_OS_WIN
    if (application.arguments().contains(u"--explorer-upgrade"_s)) {
        explorerSettingsOnUpgrade(temp.filePath(u"explorer.json"_s));
        explorerDeviceSettingsOnUpgrade(temp.filePath(u"explorer-device.json"_s));
        pendingExplorerEditOnUpgrade(temp.filePath(u"explorer-pending.json"_s), false, false);
        pendingExplorerEditOnUpgrade(temp.filePath(u"explorer-sent.json"_s), true, false);
        pendingExplorerEditOnUpgrade(temp.filePath(u"explorer-modern.json"_s), true, true);
        return 0;
    }
#endif
    runCloudSettingsLayoutTests();
    accountLifecycle(temp.filePath(u"device.json"_s));
    unchangedChecksShareNextFlush(temp.filePath(u"unchanged.json"_s));
    signOutDuringStorageMove(temp.filePath(u"suspend-sign-out.json"_s));
    workerEditsAcrossSignOut(temp.filePath(u"worker.json"_s));
    workerEditDuringSnapshot(temp.filePath(u"worker-snapshot.json"_s));
    workerCheckpointSurvivesRestart(temp.filePath(u"worker-checkpoint.json"_s));
    ocrModelDownloadOrigin(temp.filePath(u"ocr-origin.json"_s));
    restorePausedAccount(temp.filePath(u"paused-account.json"_s));
    colorPickerDisplayModeSync(temp.filePath(u"picker-a.json"_s),
                               temp.filePath(u"picker-b.json"_s));
    drawingCursorModeSync(temp.filePath(u"cursor-a.json"_s), temp.filePath(u"cursor-b.json"_s));
    drawingCursorModeOnUpgrade(temp.filePath(u"cursor-upgrade.json"_s));
    pdf_sync::run(temp);
    rectangularSelectionSync(temp.filePath(u"rectangle-a.json"_s),
                             temp.filePath(u"rectangle-b.json"_s));
    copyAfterRecognitionPromptSync(temp.filePath(u"ocr-prompt-a.json"_s),
                                   temp.filePath(u"ocr-prompt-b.json"_s));
    radialMenuSync(temp.filePath(u"wheel-a.json"_s), temp.filePath(u"wheel-b.json"_s));
    competingEdits(temp.filePath(u"first.json"_s), temp.filePath(u"second.json"_s));
    pauseSurvivesWriteFailure(temp.filePath(u"suspended-pause"_s), true);
    pauseSurvivesWriteFailure(temp.filePath(u"failed-pause"_s), false);
    conflictingShortcutSwap(temp.filePath(u"swap.json"_s), temp.filePath(u"competing.json"_s));
    blockedShortcutRollback(temp.filePath(u"rollback-confirmed.json"_s), true);
    blockedShortcutRollback(temp.filePath(u"rollback-local.json"_s), false);
    atomicShortcutSwap(temp.filePath(u"atomic-swap.json"_s), u"global_shortcuts/screenshot_delay"_s,
                       u"global_shortcuts/screenshot_copy"_s);
    atomicShortcutSwap(temp.filePath(u"shared-ocr-swap.json"_s),
                       u"screenshot_shortcuts/text_recognition"_s,
                       u"screenshot_shortcuts/text_recognition_copy"_s);
    atomicShortcutSwap(temp.filePath(u"canvas-redo-swap.json"_s),
                       u"drawing_shortcuts/reset_canvas"_s, u"screenshot_shortcuts/redo"_s,
                       u"Ctrl+Shift+Z"_s);
    atomicShortcutSwap(temp.filePath(u"resize-reset-swap.json"_s),
                       u"drawing_shortcuts/reset_canvas"_s,
                       u"pin_to_screen_shortcuts/resize_window"_s, u"Ctrl+Shift+Z"_s);
    shared_shortcuts::run(temp);
    retiredShortcutJournal(temp.filePath(u"shared-journal.json"_s));
    simultaneousReleasesDoNotExposeATie(temp.filePath(u"masked-releases.json"_s));
    transferWithUnchangedOwner(temp.filePath(u"third-owner.json"_s));
    sharedCanvasShortcutEditsAreIndependent(temp.filePath(u"shared-canvas.json"_s));
    atomicShortcutSwap(temp.filePath(u"modified-copy-swap.json"_s), u"drawing_shortcuts/line"_s,
                       u"screenshot_shortcuts/print"_s, u"Ctrl+Shift+C"_s);
    mousePreferencesOnUpgrade(temp.filePath(u"mouse-operations.json"_s));
    signedOutMouseEditMergesWithLegacyCloud(temp.filePath(u"mouse-signed-out.json"_s));
    pendingLegacyMouseEditsOnUpgrade(temp.filePath(u"mouse-pending-upgrade.json"_s));
    mousePreferencesStayWithTheirAccount(temp.filePath(u"mouse-operations-accounts.json"_s));
    modernMouseSnapshotSupersedesLegacyClaims(temp.filePath(u"mouse-operations-upgrade.json"_s));
    unsupportedShortcutList(temp.filePath(u"unsupported-binding.json"_s));
    translationPreferenceEdits(temp.filePath(u"translation.json"_s));
    expertTranslationModel(temp.filePath(u"expert-model.json"_s));
    unsupportedService(temp.filePath(u"unsupported.json"_s));
    recoverLostAcknowledgement(temp.filePath(u"restart.json"_s));
    separateServiceAccounts(temp.filePath(u"services.json"_s));
    partialRejectionAndLocalFailure(temp.filePath(u"partial.json"_s));
    return 0;
}
