// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QString>

#include <functional>

class QWidget;

namespace snow_shot::platform {

// Select one application without launching it. Cancellation returns an empty path.
void chooseApplicationPath(QWidget* parent, std::function<void(QString)> completion);

// Check the installation only when adding it. A saved app may be temporarily unavailable.
[[nodiscard]] bool isSelectableApplication(const QString& path);

} // namespace snow_shot::platform
