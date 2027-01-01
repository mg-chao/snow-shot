// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "globalmousebackend_p.h"

namespace snow_shot::presentation::detail {

// Owns the Quartz resources on the worker run loop. Gesture and permission
// policy live outside this class. A disabled tap can still have queued messages.
class MacGlobalMouseTapSet final {
  public:
    enum class Source { Buttons, Pointer, Keyboard };
    using Handler = std::function<CGEventRef(Source, CGEventType, CGEventRef)>;

    MacGlobalMouseTapSet(const MacGlobalMouseApi& api, Handler handler);
    [[nodiscard]] bool install(MacMouseStreams initial);
    [[nodiscard]] bool installed() const;
    [[nodiscard]] MacMouseStreams
    interruptions(std::optional<Source> reported = std::nullopt) const;
    [[nodiscard]] MacMouseStreams subscriptions() const {
        return {buttons.enabled, pointer.enabled, keyboard.enabled};
    }
    [[nodiscard]] bool canForwardButtons() const {
        return pointer.receiving();
    }
    [[nodiscard]] bool apply(MacMouseStreams requested);
    void retain(MacMouseStreams remaining);
    void close();

  private:
    class Tap {
      public:
        Tap(MacGlobalMouseTapSet& owner, Source source);
        ~Tap();
        Tap(const Tap&) = delete;
        Tap& operator=(const Tap&) = delete;

        [[nodiscard]] bool installed() const {
            return port != nullptr;
        }
        [[nodiscard]] bool intact() const;
        [[nodiscard]] bool receiving() const {
            return enabled && intact();
        }
        [[nodiscard]] bool open(CGEventMask mask, bool wanted);
        [[nodiscard]] bool setEnabled(bool wanted);
        void close();
        bool enabled = false;

      private:
        static CGEventRef callback(CGEventTapProxy, CGEventType type, CGEventRef event,
                                   void* context);
        MacGlobalMouseTapSet& owner;
        const Source source;
        CFMachPortRef port = nullptr;
        CFRunLoopSourceRef runLoopSource = nullptr;
    };

    const MacGlobalMouseApi& api;
    Handler handle;
    Tap buttons{*this, Source::Buttons};
    Tap pointer{*this, Source::Pointer};
    Tap keyboard{*this, Source::Keyboard};
};

} // namespace snow_shot::presentation::detail
