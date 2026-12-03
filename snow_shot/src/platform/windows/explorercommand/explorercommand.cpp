#include "explorercommand.h"
#include "supportedformats.h"
#include "snow_shot/platform/windows/shellbatchfile.h"
#include <filesystem>

#include <shlwapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>
#include <span>
#include <utility>

namespace snow_shot::platform::windows::explorer {
namespace {

HMODULE commandModule = nullptr;
std::atomic<ULONG> objectCount{0};
std::atomic<ULONG> serverLockCount{0};

constexpr size_t kMaximumCommandLineLength = 32767;

packaged_context_menu::Preference contextMenuPreference() {
    return packaged_context_menu::readPreference(packaged_context_menu::preferencePath());
}

wchar_t asciiLower(wchar_t character) noexcept {
    return character >= L'A' && character <= L'Z' ? static_cast<wchar_t>(character + (L'a' - L'A'))
                                                  : character;
}

bool isSeparator(wchar_t character) noexcept {
    return character == L'\\' || character == L'/';
}

bool isAbsolutePath(std::wstring_view path) noexcept {
    if (path.size() >= 3 && asciiLower(path[0]) >= L'a' && asciiLower(path[0]) <= L'z' &&
        path[1] == L':' && isSeparator(path[2]))
        return true;
    if (path.size() < 5 || !isSeparator(path[0]) || !isSeparator(path[1]))
        return false;
    const size_t serverEnd = path.find_first_of(L"\\/", 2);
    if (serverEnd == std::wstring_view::npos || serverEnd <= 2 || serverEnd + 1 >= path.size() ||
        isSeparator(path[serverEnd + 1]))
        return false;
    const size_t shareEnd = path.find_first_of(L"\\/", serverEnd + 1);
    return shareEnd != std::wstring_view::npos && shareEnd + 1 < path.size();
}

HRESULT modulePath(HMODULE module, std::wstring* path) {
    std::wstring buffer(512, L'\0');
    for (;;) {
        const DWORD size =
            GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (size == 0)
            return HRESULT_FROM_WIN32(GetLastError());
        if (size < buffer.size()) {
            buffer.resize(size);
            *path = std::move(buffer);
            return S_OK;
        }
        if (buffer.size() >= kMaximumCommandLineLength)
            return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
        buffer.resize((std::min)(buffer.size() * 2, kMaximumCommandLineLength));
    }
}

HRESULT executablePath(HMODULE module, std::wstring* path) {
    HRESULT result = modulePath(module, path);
    if (FAILED(result))
        return result;
    const size_t separator = path->find_last_of(L"\\/");
    if (separator == std::wstring::npos)
        return HRESULT_FROM_WIN32(ERROR_BAD_PATHNAME);
    path->resize(separator + 1);
    path->append(L"snow_shot.exe");
    return S_OK;
}

// Quote every operand using the Windows CRT's backslash/quote rules. No command shell is involved.
void appendQuoted(std::wstring_view argument, std::wstring* commandLine) {
    commandLine->push_back(L'"');
    size_t backslashes = 0;
    for (wchar_t character : argument) {
        if (character == L'\\') {
            ++backslashes;
            continue;
        }
        commandLine->append(backslashes * (character == L'"' ? 2 : 1), L'\\');
        if (character == L'"')
            commandLine->push_back(L'\\');
        backslashes = 0;
        commandLine->push_back(character);
    }
    commandLine->append(backslashes * 2, L'\\');
    commandLine->push_back(L'"');
}

bool supportedSelectionItem(IShellItemArray* items, DWORD index, ShellContextMenuMode mode,
                            std::vector<std::wstring>* paths) {
    Microsoft::WRL::ComPtr<IShellItem> item;
    if (FAILED(items->GetItemAt(index, &item)) || !item)
        return false;
    SFGAOF attributes = 0;
    if (FAILED(item->GetAttributes(SFGAO_FILESYSTEM | SFGAO_FOLDER, &attributes)) ||
        (attributes & SFGAO_FILESYSTEM) == 0 || (attributes & SFGAO_FOLDER) != 0)
        return false;
    PWSTR nativePath = nullptr;
    const HRESULT result = item->GetDisplayName(SIGDN_FILESYSPATH, &nativePath);
    std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(nativePath, CoTaskMemFree);
    if (FAILED(result) || !path || !isSupportedPath(path.get(), mode))
        return false;
    if (paths)
        paths->emplace_back(path.get());
    return true;
}

HRESULT collectSelectionPaths(IShellItemArray* items, ShellContextMenuMode mode,
                              std::vector<std::wstring>& paths) {
    if (!items)
        return E_INVALIDARG;
    DWORD count = 0;
    const HRESULT result = items->GetCount(&count);
    if (FAILED(result) || count == 0)
        return FAILED(result) ? result : E_INVALIDARG;
    paths.reserve(count);
    for (DWORD index = 0; index < count; ++index)
        supportedSelectionItem(items, index, mode, &paths);
    return paths.empty() ? S_FALSE : S_OK;
}

HRESULT launchProcess(const std::wstring& executable, const std::wstring& commandLine) {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    std::wstring mutableCommandLine = commandLine;
    if (!CreateProcessW(executable.c_str(), mutableCommandLine.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, nullptr, &startup, &process))
        return HRESULT_FROM_WIN32(GetLastError());
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return S_OK;
}

CLSID actionClsid(std::optional<ShellAction> action) {
    auto clsid = kEditCommandClsid;
    clsid.Data4[7] +=
        static_cast<unsigned char>(action ? actionIndex(*action) : shellActionIds.size());
    return clsid;
}

HRESULT launchSelection(const std::wstring& executable, const std::vector<std::wstring>& paths,
                        ShellAction action, ProcessLauncher launcher) {
    const auto directory = shellBatchDirectory(false, true);
    if (directory.empty())
        return E_FAIL;
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error)
        return HRESULT_FROM_WIN32(error.value());
    GUID guid{};
    wchar_t token[39]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, token, 39))
        return E_FAIL;
    const auto filePath = directory / token;
    HANDLE file = CreateFileW(filePath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return HRESULT_FROM_WIN32(GetLastError());
    auto write = [&](const std::wstring& line) {
        DWORD written = 0;
        const auto bytes = static_cast<DWORD>(line.size() * sizeof(wchar_t));
        return WriteFile(file, line.data(), bytes, &written, nullptr) && written == bytes;
    };
    bool ok = write(std::to_wstring(actionIndex(action)) + L"\n");
    for (const auto& path : paths) {
        if (!ok)
            break;
        ok = write(path) && write(L"\n");
    }
    CloseHandle(file);
    HRESULT result = E_FAIL;
    if (ok) {
        std::wstring command;
        appendQuoted(executable, &command);
        command.append(L" --explorer-selection ").append(token);
        result = launcher(executable, command);
    }
    if (FAILED(result))
        DeleteFileW(filePath.c_str());
    return result;
}

class Subcommands final : public IEnumExplorerCommand {
  public:
    using Commands = std::array<Microsoft::WRL::ComPtr<IExplorerCommand>, shellActionIds.size()>;
    explicit Subcommands(const Commands& commands, size_t position = 0) noexcept
        : m_commands(commands), m_position(position) {
        ++objectCount;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object)
            return E_POINTER;
        *object = nullptr;
        if (iid != IID_IUnknown && iid != IID_IEnumExplorerCommand)
            return E_NOINTERFACE;
        *object = static_cast<IEnumExplorerCommand*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++m_references;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto references = --m_references;
        if (!references)
            delete this;
        return references;
    }
    HRESULT STDMETHODCALLTYPE Next(ULONG count, IExplorerCommand** commands,
                                   ULONG* fetched) override {
        if (fetched)
            *fetched = 0;
        if (!commands || (!fetched && count != 1))
            return E_POINTER;
        ULONG copied = 0;
        while (copied < count && m_position < m_commands.size() && m_commands[m_position])
            m_commands[m_position++].CopyTo(&commands[copied++]);
        if (fetched)
            *fetched = copied;
        return copied == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG count) override {
        while (count && m_position < m_commands.size() && m_commands[m_position]) {
            --count;
            ++m_position;
        }
        return count ? S_FALSE : S_OK;
    }
    HRESULT STDMETHODCALLTYPE Reset() override {
        m_position = 0;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IEnumExplorerCommand** copy) override {
        if (!copy)
            return E_POINTER;
        *copy = new (std::nothrow) Subcommands(m_commands, m_position);
        return *copy ? S_OK : E_OUTOFMEMORY;
    }

  private:
    ~Subcommands() {
        --objectCount;
    }
    std::atomic<ULONG> m_references{1};
    Commands m_commands;
    size_t m_position;
};

class EditCommand final : public IExplorerCommand, public IObjectWithSelection {
  public:
    EditCommand(HMODULE module, ProcessLauncher launcher, PreferenceReader preferenceReader,
                std::optional<ShellAction> action, bool submenuItem = false) noexcept
        : m_action(action), m_submenuItem(submenuItem), m_module(module), m_launcher(launcher),
          m_preferenceReader(preferenceReader) {
        ++objectCount;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object)
            return E_POINTER;
        *object = nullptr;
        if (iid == IID_IUnknown || iid == IID_IExplorerCommand)
            *object = static_cast<IExplorerCommand*>(this);
        else if (iid == IID_IObjectWithSelection)
            *object = static_cast<IObjectWithSelection*>(this);
        else
            return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++m_references;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG references = --m_references;
        if (references == 0)
            delete this;
        return references;
    }

    // Classic Explorer initializes each verb with IObjectWithSelection. The modern host
    // supplies its selection to GetState/Invoke and builds its own app-attributed flyout.
    HRESULT STDMETHODCALLTYPE SetSelection(IShellItemArray* selection) override {
        m_classicSelection = selection;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetSelection(REFIID iid, void** selection) override {
        if (!selection)
            return E_POINTER;
        *selection = nullptr;
        return m_classicSelection ? m_classicSelection->QueryInterface(iid, selection)
                                  : E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetTitle(IShellItemArray*, PWSTR* title) override {
        if (!title)
            return E_POINTER;
        *title = nullptr;
        try {
            const auto prefs = m_preferenceReader();
            // Some classic Explorer hosts render ECS_HIDDEN as a disabled menu item.
            if (visibleMode(prefs) == ShellContextMenuMode::Disabled)
                return E_FAIL;

            const wchar_t* text = nullptr;
            const UINT resource = m_action ? static_cast<UINT>(110 + actionIndex(*m_action)) : 116U;
            const int length = LoadStringW(m_module, resource, reinterpret_cast<PWSTR>(&text), 0);
            if (length <= 0)
                return HRESULT_FROM_WIN32(ERROR_RESOURCE_NAME_NOT_FOUND);
            std::wstring label;
            for (int index = 0; index < length; ++index) {
                label.push_back(text[index]);
                if (text[index] == L'&')
                    label.push_back(L'&');
            }
            const auto accessKey = m_action ? prefs.actions[actionIndex(*m_action)] : '.';
            if (packaged_context_menu::isAccessKey(accessKey)) {
                label.append(L" (&");
                label.push_back(accessKey);
                label.push_back(L')');
            }
            return SHStrDupW(label.c_str(), title);
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

    HRESULT STDMETHODCALLTYPE GetIcon(IShellItemArray*, PWSTR* icon) override {
        if (!icon)
            return E_POINTER;
        *icon = nullptr;
        try {
            std::wstring path;
            HRESULT result = modulePath(m_module, &path);
            if (FAILED(result))
                return result;
            path.append(L",-102");
            return SHStrDupW(path.c_str(), icon);
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

    HRESULT STDMETHODCALLTYPE GetToolTip(IShellItemArray*, PWSTR* tooltip) override {
        if (!tooltip)
            return E_POINTER;
        *tooltip = nullptr;
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalName(GUID* name) override {
        if (!name)
            return E_POINTER;
        *name = actionClsid(m_action);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetState(IShellItemArray* items, BOOL okToBeSlow,
                                       EXPCMDSTATE* state) override {
        if (!state)
            return E_POINTER;
        *state = ECS_HIDDEN;
        if (!items)
            items = m_classicSelection.Get();
        if (!items)
            return S_OK;
        // Checking the package preference and shell items may require I/O.
        if (!okToBeSlow)
            return E_PENDING;
        try {
            const auto mode = visibleMode(m_preferenceReader());
            if (mode == ShellContextMenuMode::Disabled)
                return S_OK;
            DWORD count = 0;
            if (FAILED(items->GetCount(&count)) || count == 0)
                return S_OK;
            for (DWORD index = 0; index < count; ++index)
                if (!supportedSelectionItem(items, index, mode, nullptr))
                    return S_OK;
            *state = ECS_ENABLED;
            return S_OK;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

    HRESULT STDMETHODCALLTYPE Invoke(IShellItemArray* items, IBindCtx*) override {
        try {
            const auto mode = visibleMode(m_preferenceReader());
            if (mode == ShellContextMenuMode::Disabled)
                return E_ACCESSDENIED;
            if (!m_action)
                return E_NOTIMPL;
            // Eligibility is checked only on invocation. A document can show every checked action.
            const auto supported =
                acceptsDocuments(*m_action) ? mode : ShellContextMenuMode::ImageFiles;
            std::vector<std::wstring> paths;
            if (!items)
                items = m_classicSelection.Get();
            HRESULT result = collectSelectionPaths(items, supported, paths);
            if (result != S_OK)
                return result;
            std::wstring executable;
            result = executablePath(m_module, &executable);
            if (FAILED(result))
                return result;
            return launchSelection(executable, paths, *m_action, m_launcher);
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

    HRESULT STDMETHODCALLTYPE GetFlags(EXPCMDFLAGS* flags) override {
        if (!flags)
            return E_POINTER;
        *flags = m_action ? ECF_DEFAULT : ECF_HASSUBCOMMANDS;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumSubCommands(IEnumExplorerCommand** commands) override {
        if (!commands)
            return E_POINTER;
        *commands = nullptr;
        if (m_action)
            return E_NOTIMPL;
        try {
            const auto prefs = m_preferenceReader();
            Subcommands::Commands children;
            size_t count = 0;
            if (prefs.grouped()) {
                for (size_t i = 0; i < prefs.actions.size(); ++i) {
                    if (prefs.actions[i] == '-')
                        continue;
                    auto* child =
                        new (std::nothrow) EditCommand(m_module, m_launcher, m_preferenceReader,
                                                       static_cast<ShellAction>(i), true);
                    if (!child)
                        return E_OUTOFMEMORY;
                    child->SetSelection(m_classicSelection.Get());
                    children[count++].Attach(child);
                }
            }
            *commands = new (std::nothrow) Subcommands(children);
            return *commands ? S_OK : E_OUTOFMEMORY;
        } catch (...) {
            return E_OUTOFMEMORY;
        }
    }

  private:
    ~EditCommand() {
        --objectCount;
    }

    std::atomic<ULONG> m_references{1};
    ShellContextMenuMode visibleMode(const ShellMenuPreferences& prefs) const {
        const bool classicGroup = prefs.grouped() && (m_classicSelection || m_submenuItem);
        if (!m_action)
            return classicGroup ? prefs.mode : ShellContextMenuMode::Disabled;
        if (prefs.actions[actionIndex(*m_action)] == '-' || classicGroup != m_submenuItem)
            return ShellContextMenuMode::Disabled;
        return prefs.mode;
    }

    Microsoft::WRL::ComPtr<IShellItemArray> m_classicSelection;
    std::optional<ShellAction> m_action;
    bool m_submenuItem;
    HMODULE m_module;
    ProcessLauncher m_launcher;
    PreferenceReader m_preferenceReader;
};

class CommandFactory final : public IClassFactory {
  public:
    explicit CommandFactory(std::optional<ShellAction> action) noexcept : m_action(action) {
        ++objectCount;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object)
            return E_POINTER;
        *object = nullptr;
        if (iid != IID_IUnknown && iid != IID_IClassFactory)
            return E_NOINTERFACE;
        *object = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ++m_references;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG references = --m_references;
        if (references == 0)
            delete this;
        return references;
    }

    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** object) override {
        if (!object)
            return E_POINTER;
        *object = nullptr;
        if (outer)
            return CLASS_E_NOAGGREGATION;
        Microsoft::WRL::ComPtr<IExplorerCommand> command;
        HRESULT result =
            createEditCommand(commandModule, launchProcess, &command, nullptr, m_action);
        return FAILED(result) ? result : command->QueryInterface(iid, object);
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock)
            ++serverLockCount;
        else
            --serverLockCount;
        return S_OK;
    }

  private:
    std::optional<ShellAction> m_action;
    ~CommandFactory() {
        --objectCount;
    }

    std::atomic<ULONG> m_references{1};
};

} // namespace

bool isSupportedPath(std::wstring_view path, ShellContextMenuMode mode) noexcept {
    if (mode == ShellContextMenuMode::Disabled || !isAbsolutePath(path))
        return false;
    for (wchar_t character : path)
        if (character == L'"' || character < L' ' || (character >= 127 && character <= 159))
            return false;
    const size_t separator = path.find_last_of(L"\\/");
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring_view::npos ||
        (separator != std::wstring_view::npos && dot <= separator))
        return false;
    const auto suffix = path.substr(dot);
    const auto extensions = mode == ShellContextMenuMode::ImageFiles
                                ? std::span<const std::wstring_view>(kSupportedImageExtensions)
                                : std::span<const std::wstring_view>(kSupportedExtensions);
    for (const auto extension : extensions) {
        if (suffix.size() != extension.size())
            continue;
        bool matches = true;
        for (size_t index = 0; index < suffix.size(); ++index)
            matches = matches && asciiLower(suffix[index]) == extension[index];
        if (matches)
            return true;
    }
    return false;
}

HRESULT createEditCommand(HMODULE module, ProcessLauncher launcher, IExplorerCommand** command,
                          PreferenceReader preferenceReader,
                          std::optional<ShellAction> action) noexcept {
    if (!command)
        return E_POINTER;
    *command = nullptr;
    if (!launcher)
        return E_INVALIDARG;
    auto* instance = new (std::nothrow) EditCommand(
        module, launcher, preferenceReader ? preferenceReader : contextMenuPreference, action);
    if (!instance)
        return E_OUTOFMEMORY;
    *command = instance;
    return S_OK;
}

} // namespace snow_shot::platform::windows::explorer

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID iid, void** object) {
    using namespace snow_shot::platform::windows;
    using namespace snow_shot::platform::windows::explorer;
    if (!object)
        return E_POINTER;
    *object = nullptr;
    const size_t index = clsid.Data4[7] & 15;
    const std::optional<ShellAction> action = index < shellActionIds.size()
                                                  ? std::optional(static_cast<ShellAction>(index))
                                                  : std::nullopt;
    if (clsid != actionClsid(action))
        return CLASS_E_CLASSNOTAVAILABLE;
    auto* factory = new (std::nothrow) CommandFactory(action);
    if (!factory)
        return E_OUTOFMEMORY;
    const HRESULT result = factory->QueryInterface(iid, object);
    factory->Release();
    return result;
}

extern "C" HRESULT __stdcall DllCanUnloadNow() {
    using namespace snow_shot::platform::windows::explorer;
    return objectCount == 0 && serverLockCount == 0 ? S_OK : S_FALSE;
}

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH)
        snow_shot::platform::windows::explorer::commandModule = module;
    return TRUE;
}
