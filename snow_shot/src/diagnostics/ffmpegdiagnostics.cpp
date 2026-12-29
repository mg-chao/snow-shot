#include "snow_shot/diagnostics/ffmpegdiagnostics.h"
#include "snow_shot/diagnostics/diagnostics.h"

extern "C" {
#include <libavutil/log.h>
}

#include <QScopedValueRollback>
#include <array>
#include <atomic>
#include <cstdarg>
#include <mutex>

namespace snow_shot::diagnostics {
namespace {
std::atomic_bool forwarding{false};
void ffmpegLog(void* context, int level, const char* format, va_list arguments) noexcept {
    thread_local bool recording = false;
    if (recording)
        return;
    if (!forwarding.load()) {
        av_log_default_callback(context, level, format, arguments);
        return;
    }
    if (level > av_log_get_level())
        return;
    const QScopedValueRollback guard(recording, true);
    try {
        // Format a copy so the original list can be forwarded after admission.
        std::array<char, 4096> line{};
        int prefix = 1;
        va_list fileArguments;
        va_copy(fileArguments, arguments);
        av_log_format_line2(context, level, format, fileArguments, line.data(),
                            static_cast<int>(line.size()), &prefix);
        va_end(fileArguments);
        // Native progress and warnings are console-only, like Qt debug output.
        // They cannot consume the allowance for FFmpeg errors.
        const bool error = level <= AV_LOG_ERROR;
        const auto action = DiagnosticsService::instance().record(
            error ? QtCriticalMsg : QtDebugMsg, QStringLiteral("snow_shot.ffmpeg"),
            error ? QStringLiteral("ffmpeg.error") : QStringLiteral("ffmpeg.console"),
            QString::fromUtf8(line.data()).trimmed());
        if (action == DiagnosticsService::ConsoleAction::Forward)
            av_log_default_callback(context, level, format, arguments);
    } catch (...) {
        // A logging failure must never unwind through a native media callback.
    }
}
} // namespace

void installFfmpegDiagnostics() {
    static std::once_flag installed;
    std::call_once(installed, [] { av_log_set_callback(ffmpegLog); });
    forwarding.store(true);
}

void stopFfmpegDiagnostics() {
    forwarding.store(false);
}
} // namespace snow_shot::diagnostics
