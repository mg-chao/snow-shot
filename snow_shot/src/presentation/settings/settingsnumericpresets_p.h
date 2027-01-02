// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/components/formfields.h"
#include "snow_shot/presentation/settings/settingscatalog.h"

namespace snow_shot::presentation::settings {

class SettingsRuntimeSession;

[[nodiscard]] components::form_fields::Handle<QWidget>
numericPresetsField(const components::form_fields::Metadata& metadata,
                    const SettingsNumericPresetsDefinition& definition,
                    components::form_fields::Options options, SettingsRuntimeSession& session);

} // namespace snow_shot::presentation::settings
