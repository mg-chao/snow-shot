#ifndef SNOW_DIAGNOSTICS_PRODUCT
#define SNOW_DIAGNOSTICS_PRODUCT "Snow Shot"
#endif

// SPDX-License-Identifier: GPL-3.0-or-later
#include "diagnosticsbridge.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#ifdef _WIN32
#include <Windows.h>
#include "client/annotation.h"
#include "client/crashpad_client.h"
#include "client/crashpad_info.h"
#include "client/simple_string_dictionary.h"
#include "util/misc/capture_context.h"
#include "util/win/context_wrappers.h"

namespace {
constexpr DWORD kRuntimeFailureException = 0xE0534E4F;
constexpr size_t kStderrRecordBytes = 1100;

crashpad::CrashpadClient client;
crashpad::SimpleStringDictionary annotations;
std::string pipeName;
std::string databaseDirectory;
std::string runIdentity;
std::mutex captureMutex;
bool captureAttempted = false;
std::atomic<HANDLE> emergencyHandle{INVALID_HANDLE_VALUE};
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
std::terminate_handler previousTerminate = nullptr;
std::atomic<bool> fatalEntered{false};
std::atomic<bool> collectorReady{false};
enum class ProcessRole { Application, Ocr, Updater };
std::atomic<ProcessRole> processRole{ProcessRole::Application};
std::array<char, 64> sessionIdentity{};

void emergencyWrite(const char* record, DWORD length) noexcept {
    emergencyUsers.fetch_add(1);
    const HANDLE handle = emergencyHandle.load();
    if (handle != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(handle, record, length, &written, nullptr);
        FlushFileBuffers(handle);
    }
    emergencyUsers.fetch_sub(1);
}

void closeEmergency(HANDLE handle) {
    if (handle == INVALID_HANDLE_VALUE)
        return;
    // Readers never wait on the writer; rotation retires a handle after native writes finish.
    while (emergencyUsers.load() != 0)
        std::this_thread::yield();
    CloseHandle(handle);
}

std::wstring wide(const char* value) {
    if (value == nullptr || *value == '\0') {
        return {};
    }
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, nullptr, 0);
    if (count <= 0) {
        return {};
    }
    std::wstring result(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, result.data(), count);
    result.pop_back();
    return result;
}

void tryWritePipeStderr(HANDLE pipe, const char* record, size_t length) noexcept {
    // A cancelled write can still be pending when we return. Keep its buffer and event alive
    // and leave them untouched until Windows signals completion.
    static OVERLAPPED operation{};
    static std::array<char, kStderrRecordBytes> buffer{};
    static bool pending = false;
    if (length > buffer.size() ||
        (pending && WaitForSingleObject(operation.hEvent, 0) != WAIT_OBJECT_0))
        return;
    pending = false;
    if (!operation.hEvent)
        operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent)
        return;

    // Qt's stderr handle is overlapped. Other launchers can pass a synchronous pipe.
    DWORD mode = PIPE_NOWAIT;
    if (!SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr))
        return;
    std::memcpy(buffer.data(), record, length);
    const auto deadline = GetTickCount64() + 25;
    for (size_t offset = 0; offset < length && GetTickCount64() < deadline;) {
        if (!WriteFile(pipe, buffer.data() + offset, static_cast<DWORD>(length - offset), nullptr,
                       &operation)) {
            if (GetLastError() != ERROR_IO_PENDING)
                break;
            const auto now = GetTickCount64();
            const auto timeout = now < deadline ? static_cast<DWORD>(deadline - now) : 0;
            if (WaitForSingleObject(operation.hEvent, timeout) != WAIT_OBJECT_0) {
                CancelIoEx(pipe, &operation);
                pending = true;
                break;
            }
        }
        DWORD written = 0;
        if (!GetOverlappedResult(pipe, &operation, &written, FALSE) || written == 0)
            break;
        offset += written;
    }
    mode = PIPE_WAIT;
    SetNamedPipeHandleState(pipe, &mode, nullptr, nullptr);
}

// Serialize use of the pipe's write buffer and changes to its wait mode.
void tryWriteStderr(const char* record, size_t length, bool managed) noexcept {
    static std::atomic_flag writing;
    if (writing.test_and_set())
        return;
    HANDLE stderrHandle = GetStdHandle(STD_ERROR_HANDLE);
    const DWORD type = GetFileType(stderrHandle);
    if (type == FILE_TYPE_PIPE) {
        tryWritePipeStderr(stderrHandle, record, length);
    } else if (!managed && (type == FILE_TYPE_CHAR || type == FILE_TYPE_DISK)) {
        // Standalone updater invocations also report the redacted location to a console or file.
        DWORD written = 0;
        WriteFile(stderrHandle, record, static_cast<DWORD>(length), &written, nullptr);
    }
    writing.clear();
}

void captureFatal(const char* event, const unsigned char* location, size_t length,
                  DWORD exceptionCode = kRuntimeFailureException) noexcept {
    if (fatalEntered.exchange(true)) {
        TerminateProcess(GetCurrentProcess(), 3);
        return;
    }
    const size_t count = std::min(length, fatalLocation.size() - 1);
    std::memcpy(fatalLocation.data(), location, count);
    fatalAnnotation.SetSize(static_cast<crashpad::Annotation::ValueSizeType>(count));
    if (processRole.load() == ProcessRole::Updater && std::strcmp(event, "runtime.panic") == 0)
        snow_diag_report_updater_panic(location, length);
    snow_diag_fatal(event);
    if (!collectorReady.load()) {
        TerminateProcess(GetCurrentProcess(), exceptionCode);
        return;
    }
    CONTEXT context{};
    crashpad::CaptureContext(&context);
    EXCEPTION_RECORD exception{};
    exception.ExceptionCode = exceptionCode;
    exception.ExceptionFlags = EXCEPTION_NONCONTINUABLE;
    exception.ExceptionAddress = crashpad::ProgramCounterFromCONTEXT(&context);
    EXCEPTION_POINTERS pointers{&exception, &context};
    crashpad::CrashpadClient::DumpAndCrash(&pointers);
    TerminateProcess(GetCurrentProcess(), exceptionCode);
}

template <size_t Size>
void captureFatal(const char (&event)[Size],
                  DWORD exceptionCode = kRuntimeFailureException) noexcept {
    captureFatal(event, reinterpret_cast<const unsigned char*>(event), Size - 1, exceptionCode);
}

void abortNow(int) {
    captureFatal("runtime.abort", STATUS_FATAL_APP_EXIT);
}

void installAbortHandler(bool crashpadInstalled) {
    const auto previous = std::signal(SIGABRT, abortNow);
    if (!crashpadInstalled && previous != SIG_DFL && previous != SIG_ERR && previous != abortNow)
        std::signal(SIGABRT, previous);
}

void installCrtHandlers() {
    // Keep any application-provided recovery policy. Thread-local CRT handlers also take priority.
    if (!_get_invalid_parameter_handler()) {
        _set_invalid_parameter_handler([](const wchar_t*, const wchar_t*, const wchar_t*, unsigned,
                                          uintptr_t) { captureFatal("crt.invalid_parameter"); });
    }
    if (!_get_purecall_handler()) {
        _set_purecall_handler([] { captureFatal("crt.pure_virtual_call"); });
    }
}

void terminateNow() noexcept {
    captureFatal("cpp.terminate");
    std::abort();
}

void configure(const char* role, const char* session, const char* version, const char* product,
               const char* phase) {
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    // Crashpad handles a stack overflow on the exception thread itself.
    ULONG guaranteedStack = 64 * 1024;
    SetThreadStackGuarantee(&guaranteedStack);
    processRole.store(std::strcmp(role, "ocr") == 0       ? ProcessRole::Ocr
                      : std::strcmp(role, "updater") == 0 ? ProcessRole::Updater
                                                          : ProcessRole::Application);
    strncpy_s(sessionIdentity.data(), sessionIdentity.size(), session, _TRUNCATE);
    annotations.SetKeyValue("product", product);
    if (phase)
        annotations.SetKeyValue("phase", phase);
    annotations.SetKeyValue("role", role);
    annotations.SetKeyValue("version", version);
    annotations.SetKeyValue("session", session);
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
    installCrtHandlers();
    installAbortHandler(false);
}

// The caller holds captureMutex and has already configured its process metadata.
bool connectChildCollector(const char* pipe) {
    if (captureAttempted)
        return collectorReady.load() && databaseDirectory.empty() && pipeName == pipe;
    const auto nativePipe = wide(pipe);
    if (nativePipe.empty())
        return false;
    captureAttempted = true;
    const bool attached = client.SetHandlerIPCPipe(nativePipe);
    if (attached) {
        pipeName = pipe;
        installAbortHandler(true);
    }
    collectorReady.store(attached);
    return attached;
}
} // namespace
#endif

void snow_diag_prepare(const char* session, const char* version, const char* revision) {
#ifdef _WIN32
    try {
        std::lock_guard lock(captureMutex);
        configure("application", session, version, SNOW_DIAGNOSTICS_PRODUCT, nullptr);
        annotations.SetKeyValue("revision", revision);
    } catch (...) {
    }
#else
    static_cast<void>(session);
    static_cast<void>(version);
    static_cast<void>(revision);
#endif
}

int snow_diag_start(const char* handler, const char* database, const char* session,
                    const char* version, const char* revision) {
#ifdef _WIN32
    try {
        std::lock_guard lock(captureMutex);
        if (captureAttempted && (!collectorReady.load() || databaseDirectory != database))
            return 0;
        configure("application", session, version, SNOW_DIAGNOSTICS_PRODUCT, nullptr);
        annotations.SetKeyValue("revision", revision);
        if (captureAttempted)
            return 1;
        // StartHandler mutates process-wide exception state even if handler startup fails.
        // It must never be called again, including after an unsuccessful first attempt.
        captureAttempted = true;
        const bool started = client.StartHandler(
            base::FilePath(wide(handler)), base::FilePath(wide(database)), base::FilePath(), "",
            {{"snow_run_id", session}}, {"--no-periodic-tasks"}, true, false);
        // StartHandler installs its own SIGABRT handler even if the handler fails to launch.
        // Keep the same crash exception code and leave an emergency record before requesting a
        // dump.
        installAbortHandler(true);
        if (!started) {
            return 0;
        }
        const std::wstring pipe = client.GetHandlerIPCPipe();
        const int count = WideCharToMultiByte(
            CP_UTF8, 0, pipe.c_str(), static_cast<int>(pipe.size()), nullptr, 0, nullptr, nullptr);
        pipeName.resize(static_cast<size_t>(count));
        WideCharToMultiByte(CP_UTF8, 0, pipe.c_str(), static_cast<int>(pipe.size()),
                            pipeName.data(), count, nullptr, nullptr);
        runIdentity = session;
        databaseDirectory = database;
        collectorReady.store(true);
        return 1;
    } catch (...) {
        return 0;
    }
#else
    static_cast<void>(handler);
    static_cast<void>(database);
    static_cast<void>(session);
    static_cast<void>(version);
    static_cast<void>(revision);
    return 0;
#endif
}

int snow_diag_attach(const char* pipe, const char* session, const char* version, const char* role,
                     const char* product, const char* phase) {
#ifdef _WIN32
    try {
        std::lock_guard lock(captureMutex);
        if (!captureAttempted)
            configure(role, session, version, product, phase);
        return connectChildCollector(pipe);
    } catch (...) {
        return 0;
    }
#else
    static_cast<void>(pipe);
    static_cast<void>(session);
    static_cast<void>(version);
    static_cast<void>(role);
    static_cast<void>(product);
    static_cast<void>(phase);
    return 0;
#endif
}

#ifdef _WIN32
const char* snow_diag_run_id(void) {
    return collectorReady.load() ? runIdentity.c_str() : "";
}

int snow_diag_prepare_updater(const char* session, const char* version, const char* product,
                              const char* phase) {
    try {
        std::lock_guard lock(captureMutex);
        if (captureAttempted)
            return 0;
        configure("updater", session, version, product, phase);
        return 1;
    } catch (...) {
        return 0;
    }
}

int snow_diag_connect_updater(const char* pipe) {
    try {
        std::lock_guard lock(captureMutex);
        return connectChildCollector(pipe);
    } catch (...) {
        return 0;
    }
}
#endif

const char* snow_diag_pipe(void) {
#ifdef _WIN32
    return collectorReady.load() ? pipeName.c_str() : "";
#else
    return "";
#endif
}

const char* snow_diag_database(void) {
#ifdef _WIN32
    return collectorReady.load() ? databaseDirectory.c_str() : "";
#else
    return "";
#endif
}

void snow_diag_open_emergency(const char* path) {
#ifdef _WIN32
    try {
        const HANDLE handle =
            CreateFileW(wide(path).c_str(), FILE_APPEND_DATA,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
        const HANDLE previous = emergencyHandle.exchange(handle);
        closeEmergency(previous);
        LARGE_INTEGER size{};
        emergencyBytes.store(GetFileSizeEx(handle, &size) ? static_cast<size_t>(size.QuadPart) : 0);
    } catch (...) {
        // Logging setup must not make application startup fail.
    }
#else
    static_cast<void>(path);
#endif
}

void snow_diag_fatal(const char* event) {
#ifdef _WIN32
    if (processRole.load() != ProcessRole::Application) {
        std::array<char, 128> marker{};
        const int size =
            std::snprintf(marker.data(), marker.size(), "snow.diagnostics: fatal %s\n", event);
        if (size > 0 && static_cast<size_t>(size) < marker.size())
            tryWriteStderr(marker.data(), static_cast<size_t>(size), true);
    }
    SYSTEMTIME time{};
    GetSystemTime(&time);
    std::array<char, 1024> record{};
    const int length = std::snprintf(
        record.data(), record.size(),
        "{\"time\":\"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ\",\"level\":\"FATAL\","
        "\"category\":\"snow_shot.runtime\",\"pid\":%lu,\"tid\":%lu,\"session\":\"%s\","
        "\"sequence\":0,\"event\":\"%s\",\"message\":\"\"}\n",
        time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond,
        time.wMilliseconds, GetCurrentProcessId(), GetCurrentThreadId(), sessionIdentity.data(),
        event);
    if (length > 0 && static_cast<size_t>(length) < record.size()) {
        // Reserve fatal evidence independently of the bounded ordinary emergency allowance.
        emergencyWrite(record.data(), static_cast<DWORD>(length));
    }
#else
    static_cast<void>(event);
#endif
}

void snow_diag_emergency(const char* record, size_t length) {
#ifdef _WIN32
    const size_t count = std::min<size_t>(length, 16384);
    if (emergencyBytes.fetch_add(count) >= 64 * 1024) {
        return;
    }
    emergencyWrite(record, static_cast<DWORD>(count));
#else
    static_cast<void>(record);
    static_cast<void>(length);
#endif
}

void snow_diag_breadcrumb(const char* record, size_t length) {
#ifdef _WIN32
    const size_t index = breadcrumbIndex.fetch_add(1) % breadcrumbs.size();
    if (breadcrumbBusy[index].exchange(true))
        return;
    auto& slot = breadcrumbs[index];
    const size_t count = std::min(length, slot.size() - 1);
    slot.fill('\0');
    std::memcpy(slot.data(), record, count);
    slot[count] = '\n';
    breadcrumbBusy[index].store(false);
#else
    static_cast<void>(record);
    static_cast<void>(length);
#endif
}

void snow_diag_qt_fatal(const char* event, const char* location, size_t length) {
#ifdef _WIN32
    captureFatal(event, reinterpret_cast<const unsigned char*>(location), length,
                 STATUS_FATAL_APP_EXIT);
#else
    static_cast<void>(event);
    static_cast<void>(location);
    static_cast<void>(length);
    std::abort();
#endif
}

#ifdef _WIN32
void snow_diag_report_updater_panic(const unsigned char* location, size_t length) {
    std::string_view source(reinterpret_cast<const char*>(location), length);
    constexpr std::string_view prefix = "rust.panic ";
    if (source.starts_with(prefix))
        source.remove_prefix(prefix.size());
    std::array<char, kStderrRecordBytes> record{};
    const int size =
        std::snprintf(record.data(), record.size(), "updater.runtime_panic %.*s\n",
                      static_cast<int>(std::min<size_t>(source.size(), 1024)), source.data());
    if (size > 0 && static_cast<size_t>(size) < record.size())
        tryWriteStderr(record.data(), static_cast<size_t>(size),
                       processRole.load() == ProcessRole::Updater);
}
#endif

void snow_diag_panic(const unsigned char* location, size_t length) {
#ifdef _WIN32
    captureFatal("runtime.panic", location, length);
#else
    static_cast<void>(location);
    static_cast<void>(length);
#endif
}

void snow_diag_shutdown(void) {
#ifdef _WIN32
    const HANDLE handle = emergencyHandle.exchange(INVALID_HANDLE_VALUE);
    closeEmergency(handle);
#endif
}
