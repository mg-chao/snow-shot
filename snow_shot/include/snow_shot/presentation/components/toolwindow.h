// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/storage/windowmemorysettings.h"

class QObject;
namespace adqt::widgets {
class AdModal;
}

namespace snow_shot::presentation {

[[nodiscard]] adqt::widgets::AdModal* createToolWindow(QObject* lifetime,
                                                       storage::ToolWindowKind kind);

} // namespace snow_shot::presentation
