#pragma once

#include "snow_shot/diagnostics/diagnostics.h"

namespace snow_shot::diagnostics {

// Only normalized, product-specific fields leave the collector.
QJsonObject collectWindowsEvents(const QDateTime& start, const QDateTime& end,
                                 const QString& applicationDirectory,
                                 const WindowsEventReader& reader);
} // namespace snow_shot::diagnostics
