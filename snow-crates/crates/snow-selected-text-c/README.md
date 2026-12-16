# snow-selected-text-c

Snow Shot uses this GPL-3.0-or-later C interface to capture a foreground selection
for translation. Link the `snow_selected_text_c` CMake target. The handle and
pointer contracts are in `include/snow_selected_text.h`.

Call `snow_selected_text_start` before activating the translation popup. macOS uses
Accessibility with guarded Copy fallback and a two-second timeout. Windows uses
clipboard-only capture with an 800 ms timeout. Both use the native 1 MiB text limit.

Poll the request on the Qt event loop. The first terminal poll supplies both
the status and any selected text. Copy the borrowed UTF-8 bytes by length,
including embedded NUL bytes, before destroying the request. Destroying a
pending request cancels it without blocking the event loop.

The process-wide worker may still be restoring the clipboard after cancellation
or timeout. Keep the runtime activity lease until `snow_selected_text_service_busy`
returns zero. See the Rust crate README for clipboard behavior and platform tests.
