// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

namespace snow_shot::platform::windows::screenclip {

// Native Windows adapter shared by the x86 NSIS plug-in and the desktop application.
// All paths use the 64-bit view. A fixture can redirect both roots into an isolated hive.
struct Root {
    bool machine;
    std::wstring software = L"Software";
};

struct Application {
    std::wstring id;
    std::wstring name;
    std::wstring executable;
};

enum class Status { Unchanged, Changed, Failed };
struct Result {
    Status status;
    unsigned long error = 0;
    [[nodiscard]] bool ok() const {
        return status != Status::Failed;
    }
};

[[nodiscard]] Result install(const Root& root, const Application& app);
[[nodiscard]] Result uninstall(const Root& root, const Application& app);

enum class Target { User, Machine };
struct Preparation {
    Result result;
    Target target;
};
[[nodiscard]] Preparation prepare(const Root& user, const Root& machine, const Application& app);
} // namespace snow_shot::platform::windows::screenclip
