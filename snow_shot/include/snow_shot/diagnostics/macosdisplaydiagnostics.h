// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/diagnostics/diagnostics.h"
#include <cstddef>
#include <cstdint>

namespace snow_shot::diagnostics {
inline void recordDisplayEnumerationFailure(const char* reason, const uint8_t* details,
                                            size_t length) {
    DiagnosticsService::instance().record(
        QtWarningMsg, QStringLiteral("snow_shot.capture"),
        QStringLiteral("macos.display_enumeration_failed"),
        QString::fromUtf8(reinterpret_cast<const char*>(details), static_cast<qsizetype>(length)),
        {{QStringLiteral("reason"), QString::fromLatin1(reason)}});
}
} // namespace snow_shot::diagnostics
