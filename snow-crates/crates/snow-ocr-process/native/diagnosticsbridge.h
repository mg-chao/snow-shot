// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SNOW_DIAGNOSTICS_BRIDGE_H
#define SNOW_DIAGNOSTICS_BRIDGE_H
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
// Crashpad is bound once to a database/endpoint for the lifetime of the process.
// The application may refresh its logging session. A registered child keeps its original identity.
int snow_diag_start(const char* handler, const char* database, const char* session,
                    const char* version, const char* revision);
// Prepares local worker diagnostics even when the collector endpoint is unavailable.
int snow_diag_attach(const char* pipe, const char* session, const char* version, const char* role,
                     const char* product, const char* phase);
void snow_diag_prepare(const char* session, const char* version, const char* revision);
const char* snow_diag_pipe(void);
// Immutable after successful startup; empty for an attached child.
const char* snow_diag_database(void);
#ifdef __APPLE__
int snow_diag_healthy(void);
void snow_diag_install_signal_logging(int crashpad_available);
#endif
void snow_diag_open_emergency(const char* path);
void snow_diag_emergency(const char* record, size_t length);
void snow_diag_fatal(const char* event);
void snow_diag_qt_fatal(const char* event, const char* location, size_t length);
#ifdef _WIN32
const char* snow_diag_run_id(void);
// Keep updater metadata and thread-local setup on its main thread. The connection may block.
int snow_diag_prepare_updater(const char* session, const char* version, const char* product,
                              const char* phase);
int snow_diag_connect_updater(const char* pipe);
// The updater panic hook may unwind in development builds. Only emit its safe location here.
void snow_diag_report_updater_panic(const unsigned char* location, size_t length);
#endif
void snow_diag_breadcrumb(const char* record, size_t length);
void snow_diag_panic(const unsigned char* location, size_t length);
// Retires the logging session's emergency file. Process crash capture remains active.
void snow_diag_shutdown(void);
#ifdef __cplusplus
}
#endif
#endif
