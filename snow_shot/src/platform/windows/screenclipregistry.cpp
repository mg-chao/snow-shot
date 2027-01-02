// SPDX-License-Identifier: GPL-3.0-or-later
#include "snow_shot/platform/windows/screenclipregistry.h"

#include <windows.h>
#include <ktmw32.h>
#include <shlobj.h>

#include <memory>
#include <optional>
#include <type_traits>
#include <vector>

namespace snow_shot::platform::windows::screenclip {
namespace {
using String = std::wstring;
using Value = std::optional<String>;
using Key = std::unique_ptr<std::remove_pointer_t<HKEY>, decltype(&RegCloseKey)>;

bool equal(const String& left, const String& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_EQUAL;
}

bool missing(LSTATUS status) {
    return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

void check(LSTATUS status) {
    if (status != ERROR_SUCCESS)
        throw Result{Status::Failed, static_cast<DWORD>(status)};
}

// Each operation sees a consistent command and capabilities. Uncommitted edits
// (including a failed commit) are rolled back by closing the last transaction handle.
class Transaction final {
  public:
    Transaction() : m_handle(CreateTransaction(nullptr, nullptr, 0, 0, 0, 0, nullptr)) {
        if (m_handle == INVALID_HANDLE_VALUE)
            throw Result{Status::Failed, GetLastError()};
    }
    ~Transaction() {
        CloseHandle(m_handle);
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    Result finish() const {
        if (!m_changed)
            return {Status::Unchanged};
        if (!CommitTransaction(m_handle))
            return {Status::Failed, GetLastError()};
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSHNOWAIT, nullptr, nullptr);
        return {Status::Changed};
    }

    Key open(const Root& root, const String& path, REGSAM access = KEY_QUERY_VALUE) const {
        HKEY key = nullptr;
        const auto status =
            RegOpenKeyTransactedW(root.machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER,
                                  (root.software + L"\\" + path).c_str(), 0,
                                  access | KEY_WOW64_64KEY, &key, m_handle, nullptr);
        if (!missing(status))
            check(status);
        return Key(key, RegCloseKey);
    }

    Value read(const Root& root, const String& path, const wchar_t* name) const {
        auto key = open(root, path);
        if (!key)
            return {};
        DWORD size = 0;
        DWORD type = 0;
        const auto status = RegQueryValueExW(key.get(), name, nullptr, &type, nullptr, &size);
        if (missing(status))
            return {};
        check(status);
        if (type != REG_SZ || size > 64 * 1024 || size % sizeof(wchar_t) != 0)
            return {};
        String text(size / sizeof(wchar_t), L'\0');
        check(RegQueryValueExW(key.get(), name, nullptr, nullptr,
                               reinterpret_cast<BYTE*>(text.data()), &size));
        if (!text.empty() && text.back() == L'\0')
            text.pop_back();
        if (text.find(L'\0') != String::npos)
            return {};
        return text;
    }

    void set(const Root& root, const String& path, const String& name, const String& value) {
        HKEY raw = nullptr;
        check(RegCreateKeyTransactedW(root.machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER,
                                      (root.software + L"\\" + path).c_str(), 0, nullptr, 0,
                                      KEY_SET_VALUE | KEY_WOW64_64KEY, nullptr, &raw, nullptr,
                                      m_handle, nullptr));
        Key key(raw, RegCloseKey);
        check(RegSetValueExW(key.get(), name.c_str(), 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(value.c_str()),
                             static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))));
        m_changed = true;
    }

    void remove(const Root& root, const String& path, const String& name) {
        auto key = open(root, path, KEY_SET_VALUE);
        if (!key)
            return;
        const auto status = RegDeleteValueW(key.get(), name.c_str());
        if (!missing(status)) {
            check(status);
            m_changed = true;
        }
    }

    void removeIfEmpty(const Root& root, const String& path) {
        auto key = open(root, path);
        if (!key)
            return;
        DWORD keys = 0, values = 0;
        check(RegQueryInfoKeyW(key.get(), nullptr, nullptr, nullptr, &keys, nullptr, nullptr,
                               &values, nullptr, nullptr, nullptr, nullptr));
        if (keys || values)
            return;
        key.reset();
        check(RegDeleteKeyTransactedW(root.machine ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER,
                                      (root.software + L"\\" + path).c_str(), KEY_WOW64_64KEY, 0,
                                      m_handle, nullptr));
        m_changed = true;
    }

  private:
    HANDLE m_handle;
    bool m_changed = false;
};

template <class Action> Result transact(Action action) {
    try {
        Transaction registry;
        action(registry);
        return registry.finish();
    } catch (const Result& failure) {
        return failure;
    }
}

constexpr auto listed = L"RegisteredApplications";
constexpr auto arguments = L" --screenclip \"%1\"";

struct Entry {
    String path;
    String name;
    String value;
};

struct Handler {
    Transaction& registry;
    const Root& root;
    const Application& app;
    String progId = app.id + L".ScreenClip";
    String classes = L"Classes\\" + progId;
    String command = classes + L"\\shell\\open\\command";
    String commandLine = L"\"" + app.executable + L"\"" + arguments;
    String capabilities = L"Snow Apps\\" + progId + L"\\Capabilities";
    String associations = capabilities + L"\\URLAssociations";
    String capPath = root.software + L"\\" + capabilities;

    std::vector<Entry> entries() const {
        const String icon = L"\"" + app.executable + L"\",0";
        return {{classes, L"", app.name},
                {classes, L"URL Protocol", L""},
                {classes + L"\\DefaultIcon", L"", icon},
                {command, L"", commandLine},
                {capabilities, L"ApplicationName", app.name},
                {capabilities, L"ApplicationDescription", app.name},
                {capabilities, L"ApplicationIcon", icon},
                {associations, L"ms-screenclip", progId},
                {listed, app.id, capPath}};
    }

    bool matches(const String& path, const wchar_t* name, const String& expected) const {
        const auto value = registry.read(root, path, name);
        // Windows paths ignore case. The command-line parser requires the exact flag.
        return value && equal(*value, expected) && (path != command || value->ends_with(arguments));
    }

    bool targetsApplication() const {
        return matches(command, L"", commandLine);
    }

    // Display metadata can change without affecting activation or the Default apps link.
    bool ready() const {
        return targetsApplication() && matches(classes, L"URL Protocol", L"") &&
               matches(associations, L"ms-screenclip", progId) &&
               matches(listed, app.id.c_str(), capPath);
    }

    void publish() const {
        for (const auto& entry : entries()) {
            if (!matches(entry.path, entry.name.c_str(), entry.value))
                registry.set(root, entry.path, entry.name, entry.value);
        }
    }

    void retire() const {
        for (const auto& entry : entries()) {
            if (entry.path == listed && !matches(listed, app.id.c_str(), capPath))
                continue;
            registry.remove(root, entry.path, entry.name);
        }
        for (const auto& path :
             {command, classes + L"\\shell\\open", classes + L"\\shell", classes + L"\\DefaultIcon",
              classes, associations, capabilities, L"Snow Apps\\" + progId})
            registry.removeIfEmpty(root, path);
    }
};

} // namespace

Result install(const Root& root, const Application& app) {
    return transact([&](Transaction& registry) { Handler{registry, root, app}.publish(); });
}

Result uninstall(const Root& root, const Application& app) {
    return transact([&](Transaction& registry) {
        Handler handler{registry, root, app};
        if (handler.targetsApplication())
            handler.retire();
    });
}

Preparation prepare(const Root& user, const Root& machine, const Application& app) {
    Target target = Target::User;
    const auto result = transact([&](Transaction& registry) {
        Handler handler{registry, user, app};
        if (Handler{registry, machine, app}.ready()) {
            target = Target::Machine;
            // A user entry for this edition would shadow the machine command.
            handler.retire();
        } else if (!handler.ready()) {
            handler.publish();
        }
    });
    return {result, target};
}
} // namespace snow_shot::platform::windows::screenclip
