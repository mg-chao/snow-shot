// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "snow_shot/presentation/globalshortcutmanager.h"

// Keep settings tests and their benchmarks independent of desktop hotkey ownership.
namespace snow_shot::test {
class SettingsTestShortcutBackend final : public snow_shot::presentation::GlobalShortcutBackend {
  public:
    void setActivationHandler(ActivationHandler) override {}
    snow_shot::presentation::GlobalShortcutValidationResult
    validateShortcut(const snow_shot::shortcuts::ShortcutBinding& binding) const override {
        return {binding.portableText, true,
                snow_shot::presentation::GlobalShortcutFailureReason::None, binding};
    }
    snow_shot::presentation::GlobalShortcutBackendResult
    registerShortcut(int, const snow_shot::shortcuts::ShortcutBinding&) override {
        return {true, snow_shot::presentation::GlobalShortcutFailureReason::None, 0};
    }
    void unregisterShortcut(int) override {}
};
} // namespace snow_shot::test
