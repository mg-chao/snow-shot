#ifndef SNOW_DIAGNOSTICS_PRODUCT
#define SNOW_DIAGNOSTICS_PRODUCT "Snow Shot"
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
#include "diagnosticsbridge.h"

#include "client/annotation.h"
#include "client/crashpad_client.h"
#include "client/crashpad_info.h"
#include "client/simple_string_dictionary.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <mutex>
#include <string>
#include <string_view>
#include <fcntl.h>
#include <mach/mach.h>
#include <pthread.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace {
crashpad::CrashpadClient client;
crashpad::SimpleStringDictionary annotations;
std::string databaseDirectory;
std::mutex captureMutex;
bool captureAttempted = false;
std::atomic<int> emergencyHandle{-1};
std::atomic<unsigned> emergencyUsers{0};
std::atomic<size_t> emergencyBytes{0};
std::atomic<size_t> breadcrumbIndex{0};
std::array<std::array<char, 1024>, 16> breadcrumbs{};
std::array<std::atomic<bool>, 16> breadcrumbBusy{};
crashpad::Annotation breadcrumbAnnotation(crashpad::Annotation::Type::kString, "snow.recent_events",
                                          breadcrumbs.data());
std::array<char, 1024> fatalLocation{};
crashpad::Annotation fatalAnnotation(crashpad::Annotation::Type::kString, "snow.fatal_location",
                                     fatalLocation.data());
std::array<char, 64> sessionIdentity{};
std::terminate_handler previousTerminate = nullptr;
std::atomic<bool> fatalEntered{false};
std::atomic<bool> collectorReady{false};
std::atomic<bool> childProcess{false};
std::atomic_flag fatalRecorded;

void emergencyWrite(const char* record, size_t length, bool sync = true) noexcept {
    emergencyUsers.fetch_add(1);
    const int fd = emergencyHandle.load();
    if (fd >= 0) {
        while (length != 0) {
            const ssize_t written = write(fd, record, length);
            if (written < 0 && errno == EINTR)
                continue;
            if (written <= 0)
                break;
            record += written;
            length -= static_cast<size_t>(written);
        }
        if (sync)
            fsync(fd);
    }
    emergencyUsers.fetch_sub(1);
}

struct SignalEvent {
    int number;
    std::string_view name;
};

constexpr SignalEvent terminationSignals[]{
    {SIGTERM, "SIGTERM"}, {SIGINT, "SIGINT"}, {SIGHUP, "SIGHUP"}};
constexpr SignalEvent faultSignals[]{{SIGABRT, "SIGABRT"},
                                     {SIGBUS, "SIGBUS"},
                                     {SIGFPE, "SIGFPE"},
                                     {SIGILL, "SIGILL"},
                                     {SIGSEGV, "SIGSEGV"}};

void writeSignalRecord(std::string_view name) noexcept {
    static_assert(decltype(emergencyHandle)::is_always_lock_free);
    static_assert(decltype(emergencyUsers)::is_always_lock_free);
    // Format only fixed metadata in the signal handler. Recovery gets the session from the file.
    char record[128];
    char* end = record;
    const auto append = [&end](std::string_view text) {
        std::memcpy(end, text.data(), text.size());
        end += text.size();
    };
    const auto appendNumber = [&append](uint64_t number) {
        char digits[20];
        char* first = digits + sizeof(digits);
        do {
            *--first = static_cast<char>('0' + number % 10);
            number /= 10;
        } while (number);
        append({first, static_cast<size_t>(digits + sizeof(digits) - first)});
    };
    append("{\"level\":\"FATAL\",\"event\":\"posix.signal.");
    append(name);
    append("\",\"pid\":");
    appendNumber(static_cast<uint64_t>(getpid()));
    append(",\"time_unix\":");
    const auto now = time(nullptr);
    appendNumber(now > 0 ? static_cast<uint64_t>(now) : 0);
    append("}\n");
    emergencyWrite(record, static_cast<size_t>(end - record), false);
}

void recordSignal(int signal, siginfo_t* info, void*) noexcept {
    const int savedErrno = errno;
    struct sigaction action{};
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    if (sigaction(signal, &action, nullptr) != 0)
        _exit(128 + signal);

    if (!fatalRecorded.test_and_set()) {
        for (const auto& event : terminationSignals) {
            if (event.number == signal)
                writeSignalRecord(event.name);
        }
        for (const auto& event : faultSignals) {
            if (event.number == signal)
                writeSignalRecord(event.name);
        }
    }
    // A synchronous hardware fault recurs with its original context after returning to the
    // instruction. Signals sent to the process need to be delivered again with SIG_DFL.
    const bool synchronous =
        info && info->si_code > 0 && info->si_code < SI_USER &&
        (signal == SIGBUS || signal == SIGFPE || signal == SIGILL || signal == SIGSEGV);
    if (!synchronous && raise(signal) != 0)
        _exit(128 + signal);
    errno = savedErrno;
}

void configureSignal(int number, bool enabled) {
    struct sigaction current{};
    if (sigaction(number, nullptr, &current) != 0)
        return;
    struct sigaction action{};
    sigemptyset(&action.sa_mask);
    if (enabled && current.sa_handler == SIG_DFL) {
        action.sa_sigaction = recordSignal;
        action.sa_flags = SA_SIGINFO;
    } else if (!enabled && (current.sa_flags & SA_SIGINFO) &&
               current.sa_sigaction == recordSignal) {
        action.sa_handler = SIG_DFL;
    } else {
        return;
    }
    sigaction(number, &action, nullptr);
}

void closeEmergency(int fd) {
    if (fd < 0)
        return;
    while (emergencyUsers.load() != 0)
        std::this_thread::yield();
    close(fd);
}

void tryWriteStderr(const char* record, size_t length) {
    const int flags = fcntl(STDERR_FILENO, F_GETFL);
    if (flags < 0 || fcntl(STDERR_FILENO, F_SETFL, flags | O_NONBLOCK) < 0)
        return;
    // The supervisor can disappear between registration and the fatal callback.
    if (fcntl(STDERR_FILENO, F_SETNOSIGPIPE, 1) == 0)
        static_cast<void>(write(STDERR_FILENO, record, length));
    fcntl(STDERR_FILENO, F_SETFL, flags);
}

void captureFatal(const char* event, const unsigned char* location, size_t length) noexcept {
    if (fatalEntered.exchange(true))
        _exit(3);
    const size_t count = std::min(length, fatalLocation.size() - 1);
    std::memcpy(fatalLocation.data(), location, count);
    fatalAnnotation.SetSize(static_cast<crashpad::Annotation::ValueSizeType>(count));
    snow_diag_fatal(event);
    // EXC_CRASH is delivered to the out-of-process collector on abort. No Qt logging,
    // allocation, or custom signal handler runs during crash capture.
    std::abort();
}

void terminateNow() noexcept {
    constexpr char event[] = "cpp.terminate";
    captureFatal(event, reinterpret_cast<const unsigned char*>(event), sizeof(event) - 1);
}

void configure(const char* role, const char* session, const char* version, const char* product,
               const char* phase) {
    childProcess.store(std::strcmp(role, "application") != 0);
    std::snprintf(sessionIdentity.data(), sessionIdentity.size(), "%s", session);
    annotations.SetKeyValue("product", product);
    if (phase)
        annotations.SetKeyValue("phase", phase);
    annotations.SetKeyValue("role", role);
    annotations.SetKeyValue("session", session);
    annotations.SetKeyValue("version", version);
#ifdef SNOW_DIAGNOSTICS_BUILD
    annotations.SetKeyValue("build", SNOW_DIAGNOSTICS_BUILD);
#endif
#ifdef SNOW_DIAGNOSTICS_REVISION
    annotations.SetKeyValue("revision", SNOW_DIAGNOSTICS_REVISION);
#endif
    crashpad::CrashpadInfo::GetCrashpadInfo()->set_simple_annotations(&annotations);
    crashpad::CrashpadInfo::GetCrashpadInfo()->set_gather_indirectly_referenced_memory(
        crashpad::TriState::kDisabled, 0);
    breadcrumbAnnotation.SetSize(
        static_cast<crashpad::Annotation::ValueSizeType>(sizeof(breadcrumbs)));
    if (previousTerminate == nullptr)
        previousTerminate = std::set_terminate(terminateNow);
}

// Mach exception ports survive fork/exec (including QProcess' posix_spawn).
// Query the inherited port instead of publishing a globally discoverable service.
bool hasCrashPort() {
    exception_mask_t masks[EXC_TYPES_COUNT]{};
    mach_port_t ports[EXC_TYPES_COUNT]{};
    exception_behavior_t behaviors[EXC_TYPES_COUNT]{};
    thread_state_flavor_t flavors[EXC_TYPES_COUNT]{};
    mach_msg_type_number_t count = EXC_TYPES_COUNT;
    if (task_get_exception_ports(mach_task_self(), EXC_MASK_CRASH, masks, &count, ports, behaviors,
                                 flavors) != KERN_SUCCESS)
        return false;
    bool available = false;
    for (mach_msg_type_number_t i = 0; i < count; ++i) {
        mach_port_type_t type = 0;
        if (MACH_PORT_VALID(ports[i])) {
            available |= mach_port_type(mach_task_self(), ports[i], &type) == KERN_SUCCESS &&
                         (type & MACH_PORT_TYPE_SEND) != 0;
            mach_port_deallocate(mach_task_self(), ports[i]);
        }
    }
    return available;
}
} // namespace

void snow_diag_prepare(const char* session, const char* version, const char* revision) {
    try {
        std::lock_guard lock(captureMutex);
        configure("application", session, version, SNOW_DIAGNOSTICS_PRODUCT, nullptr);
        annotations.SetKeyValue("revision", revision);
    } catch (...) {
    }
}

int snow_diag_start(const char* handler, const char* database, const char* session,
                    const char* version, const char* revision) {
    try {
        std::lock_guard lock(captureMutex);
        if (captureAttempted && (!collectorReady.load() || databaseDirectory != database))
            return 0;
        configure("application", session, version, SNOW_DIAGNOSTICS_PRODUCT, nullptr);
        annotations.SetKeyValue("revision", revision);
        if (captureAttempted)
            return 1;
        captureAttempted = true;
        const bool started =
            client.StartHandler(base::FilePath(handler), base::FilePath(database), base::FilePath(),
                                "", {}, {"--no-periodic-tasks"}, true, false);
        if (started)
            databaseDirectory = database;
        collectorReady.store(started);
        return started ? 1 : 0;
    } catch (...) {
        return 0;
    }
}

int snow_diag_attach(const char* endpoint, const char* session, const char* version,
                     const char* role, const char* product, const char* phase) {
    try {
        std::lock_guard lock(captureMutex);
        if (captureAttempted)
            return collectorReady.load() && databaseDirectory.empty() &&
                   std::strcmp(endpoint, "mach-inherited") == 0 && hasCrashPort();
        configure(role, session, version, product, phase);
        if (std::strcmp(endpoint, "mach-inherited") != 0 || !hasCrashPort())
            return 0;
        captureAttempted = true;
        collectorReady.store(true);
        return 1;
    } catch (...) {
        return 0;
    }
}

const char* snow_diag_pipe(void) {
    return snow_diag_healthy() ? "mach-inherited" : "";
}

const char* snow_diag_database(void) {
    return collectorReady.load() ? databaseDirectory.c_str() : "";
}

int snow_diag_healthy(void) {
    return collectorReady.load() && hasCrashPort() ? 1 : 0;
}

void snow_diag_install_signal_logging(int crashpadAvailable) {
    for (const auto& event : terminationSignals)
        configureSignal(event.number, true);
    for (const auto& event : faultSignals)
        configureSignal(event.number, !crashpadAvailable);
}

void snow_diag_open_emergency(const char* path) {
    // O_NOFOLLOW prevents replacing a diagnostic file with a symlink target.
    const int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    struct stat info{};
    if (fd >= 0 && (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode))) {
        close(fd);
        return;
    }
    const int previous = emergencyHandle.exchange(fd);
    closeEmergency(previous);
    emergencyBytes.store(fd >= 0 ? static_cast<size_t>(info.st_size) : 0);
}

void snow_diag_fatal(const char* event) {
    // Explicit fatal callbacks have already recorded the reason when abort() raises SIGABRT.
    fatalRecorded.test_and_set();
    if (childProcess.load()) {
        std::array<char, 128> marker{};
        const int size =
            std::snprintf(marker.data(), marker.size(), "snow.diagnostics: fatal %s\n", event);
        if (size > 0 && static_cast<size_t>(size) < marker.size())
            tryWriteStderr(marker.data(), static_cast<size_t>(size));
    }
    timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    tm utc{};
    gmtime_r(&now.tv_sec, &utc);
    uint64_t thread = 0;
    pthread_threadid_np(nullptr, &thread);
    std::array<char, 1024> record{};
    const int length = std::snprintf(
        record.data(), record.size(),
        "{\"time\":\"%04d-%02d-%02dT%02d:%02d:%02d.%03ldZ\",\"level\":\"FATAL\","
        "\"category\":\"snow_shot.runtime\",\"pid\":%d,\"tid\":%llu,\"session\":\"%s\","
        "\"sequence\":0,\"event\":\"%s\",\"message\":\"\"}\n",
        utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec,
        now.tv_nsec / 1000000, getpid(), static_cast<unsigned long long>(thread),
        sessionIdentity.data(), event);
    if (length > 0 && static_cast<size_t>(length) < record.size())
        emergencyWrite(record.data(), static_cast<size_t>(length));
}

void snow_diag_emergency(const char* record, size_t length) {
    const size_t count = std::min<size_t>(length, 16384);
    if (emergencyBytes.fetch_add(count) < 64 * 1024)
        emergencyWrite(record, count);
}

void snow_diag_breadcrumb(const char* record, size_t length) {
    const size_t index = breadcrumbIndex.fetch_add(1) % breadcrumbs.size();
    if (breadcrumbBusy[index].exchange(true))
        return;
    auto& slot = breadcrumbs[index];
    const size_t count = std::min(length, slot.size() - 1);
    std::memset(slot.data(), 0, slot.size());
    std::memcpy(slot.data(), record, count);
    slot[count] = '\n';
    breadcrumbBusy[index].store(false);
}

void snow_diag_qt_fatal(const char* event, const char* location, size_t length) {
    captureFatal(event, reinterpret_cast<const unsigned char*>(location), length);
}

void snow_diag_panic(const unsigned char* location, size_t length) {
    captureFatal("runtime.panic", location, length);
}

void snow_diag_shutdown(void) {
    for (const auto& event : terminationSignals)
        configureSignal(event.number, false);
    for (const auto& event : faultSignals)
        configureSignal(event.number, false);
    closeEmergency(emergencyHandle.exchange(-1));
}
