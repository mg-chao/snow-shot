// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <windows.h>
#include <memory>
#include <string>

// Unicode NSIS plug-in stack entries are allocated with GlobalAlloc.
struct NsisStackEntry {
    NsisStackEntry* next;
    wchar_t text[1];
};

inline auto popEntry(NsisStackEntry*& top) noexcept {
    auto* entry = top;
    top = entry->next;
    return std::unique_ptr<NsisStackEntry, decltype(&GlobalFree)>(entry, GlobalFree);
}

inline std::wstring popString(NsisStackEntry*& top) {
    return popEntry(top)->text;
}
