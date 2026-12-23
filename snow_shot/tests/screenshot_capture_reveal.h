// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

#include <stdexcept>

namespace capture_startup {

inline qsizetype traceLineCount(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return 0;
    return file.readAll().count('\n');
}

inline QJsonObject readTraceLine(const QString& path, int expectedLine) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("could not open app trace");
    const auto lines = file.readAll().split('\n');
    if (expectedLine <= 0 || expectedLine > lines.size())
        throw std::runtime_error("trace line was unavailable");
    const auto document = QJsonDocument::fromJson(lines.at(expectedLine - 1));
    if (!document.isObject())
        throw std::runtime_error("trace JSON was invalid");
    return document.object();
}

inline qint64 milestoneNs(const QJsonObject& record, const QString& name) {
    return record.value(QStringLiteral("milestones_ns")).toObject().value(name).toInteger();
}

inline bool selectionWaitExpired(const QJsonObject& record) {
    const auto expired = milestoneNs(record, QStringLiteral("selector.initial_wait_expired"));
    return expired > 0 &&
           expired <= milestoneNs(record, QStringLiteral("presentation.reveal_begin")) &&
           !milestoneNs(record, QStringLiteral("selector.initial_resolved"));
}

// Each state requires a complete match against the original captured fixture, including
// the pixels outside the target. Only the selection mask may change after a timeout.
enum class OverlayFrame { Invalid, Masked, Selected };

struct RevealExpectation {
    bool smartSelection;
    bool waitExpired;

    [[nodiscard]] bool acceptsFirst(OverlayFrame frame) const {
        if (frame == OverlayFrame::Selected)
            return smartSelection;
        return frame == OverlayFrame::Masked && (!smartSelection || waitExpired);
    }

    [[nodiscard]] bool allowsChange(OverlayFrame from, OverlayFrame to) const {
        return smartSelection && waitExpired && from == OverlayFrame::Masked &&
               to == OverlayFrame::Selected;
    }
};

} // namespace capture_startup
