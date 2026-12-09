#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QMap>
#include <QJsonObject>

namespace snow_shot::diagnostics {

struct SessionEvidence {
    QJsonObject checkpoint;
    QJsonArray dumps;
    QDate firstDate;
    QDate lastDate;
    bool live = false;
    bool legacyClean = false;
    QJsonObject legacyTail;
    void include(QDate date) {
        if (!firstDate.isValid() || date < firstDate)
            firstDate = date;
        if (!lastDate.isValid() || date > lastDate)
            lastDate = date;
    }
    bool overlaps(QDate first, QDate last) const {
        return firstDate <= last && (live || lastDate >= first);
    }
};

QJsonObject summarizeSessions(QMap<QString, SessionEvidence> sessions,
                              const QMap<QString, QJsonObject>& exits,
                              const QJsonArray& unassignedReports, const QJsonObject& reportScan,
                              const QDateTime& from, const QDateTime& until);

QDateTime windowsFileTimeToDateTime(quint64 ticks);
QDateTime currentWindowsProcessStartTime();
bool saveSessionCheckpoint(const QString& path, const QJsonObject& state);
QJsonObject readSessionCheckpoint(const QString& path);
QJsonObject readWindowsExit(const QString& path);

} // namespace snow_shot::diagnostics
