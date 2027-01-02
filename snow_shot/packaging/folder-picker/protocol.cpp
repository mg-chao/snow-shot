// SPDX-License-Identifier: GPL-3.0-or-later
#include "nsisstack.h"
#include "snow_shot/platform/windows/screenclipregistry.h"

#include <string_view>

// Keep the stack balanced even on allocation failure. The last argument is an
// NSIS-allocated output slot. No C++ exception may cross the plug-in boundary.
extern "C" __declspec(dllexport) void __cdecl Apply(HWND, int capacity, wchar_t*,
                                                    NsisStackEntry** stack, void*) {
    namespace clip = snow_shot::platform::windows::screenclip;
    auto& top = *stack;
    const auto operation = popEntry(top);
    const auto scope = popEntry(top);
    const auto software = popEntry(top);
    const auto id = popEntry(top);
    const auto name = popEntry(top);
    const auto binary = popEntry(top);
    const auto directory = popEntry(top);
    lstrcpynW(top->text, L"failed", capacity);
    try {
        const clip::Root root{std::wstring_view(scope->text) == L"machine", software->text};
        const auto suffix = std::wstring(L"\\bin\\") + binary->text + L".exe";
        const clip::Application app{id->text, name->text, directory->text + suffix};
        const bool removing = std::wstring_view(operation->text) == L"remove";
        const auto result = removing ? clip::uninstall(root, app) : clip::install(root, app);
        if (result.ok())
            lstrcpynW(top->text, L"ok", capacity);
    } catch (...) {
        return;
    }
}
