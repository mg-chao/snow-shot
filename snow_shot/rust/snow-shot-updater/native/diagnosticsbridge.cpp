// SPDX-License-Identifier: GPL-3.0-or-later
#include "diagnosticsbridge.h"
#include "client/crashpad_info.h"
#include "client/simple_string_dictionary.h"

extern "C" int snow_updater_attach_crashpad(const char* pipe, const char* session,
                                            const char* version, const char* product,
                                            const char* phase) {
    const int attached = snow_diag_attach(pipe, session, version);
    if (auto* annotations = crashpad::CrashpadInfo::GetCrashpadInfo()->simple_annotations()) {
        annotations->SetKeyValue("product", product);
        annotations->SetKeyValue("role", "updater");
        annotations->SetKeyValue("phase", phase);
    }
    return attached;
}
