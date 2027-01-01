#include "snow_shot/presentation/globalmousegesture.h"

#include <utility>

namespace snow_shot::presentation {
std::optional<GlobalMouseBinding>
globalMouseBinding(settings::SettingsGlobalMouseAction action,
                   const settings::SettingsGlobalMouseCombination& combination) {
    GlobalMouseBinding binding{action, {}, Qt::NoButton};
    if (combination.activationKeys.isEmpty()) {
        return std::nullopt;
    }
    for (const QString& key : combination.activationKeys) {
        const auto modifier = globalMouseModifier(key);
        if (!modifier)
            return std::nullopt;
        binding.modifiers |= *modifier;
    }
    if (combination.mouseButton == QStringLiteral("left_drag")) {
        binding.button = Qt::LeftButton;
    } else if (combination.mouseButton == QStringLiteral("right_drag")) {
        binding.button = Qt::RightButton;
    } else if (combination.mouseButton == QStringLiteral("wheel_drag")) {
        binding.button = Qt::MiddleButton;
    } else if (combination.mouseButton == QStringLiteral("side_button_1_drag")) {
        binding.button = Qt::BackButton;
    } else if (combination.mouseButton == QStringLiteral("side_button_2_drag")) {
        binding.button = Qt::ForwardButton;
    } else {
        return std::nullopt;
    }
    return binding;
}

GlobalMouseInputResult
GlobalMouseGesture::beginButtonDrag(settings::SettingsGlobalMouseAction action,
                                    const QPointF& position) {
    if (pending() || m_consumedButtons != Qt::NoButton) {
        return {};
    }
    return begin({action, {}, Qt::LeftButton}, position, true);
}

GlobalMouseInputResult GlobalMouseGesture::begin(const GlobalMouseBinding& binding,
                                                 const QPointF& position, bool fromSettingsButton) {
    m_activeId = ++m_nextId;
    m_pendingId = m_activeId;
    m_action = binding.action;
    m_button = binding.button;
    // Qt already received a Settings press, so its release must also reach Qt.
    if (!fromSettingsButton)
        m_consumedButtons |= m_button;
    GlobalMouseDragEvent event{GlobalMouseDragEvent::Kind::Begin, m_activeId, m_action, position};
    event.fromSettingsButton = fromSettingsButton;
    return {!fromSettingsButton, binding.modifiers, event};
}

GlobalMouseInputResult GlobalMouseGesture::handle(const GlobalMouseInput& input,
                                                  const GlobalMouseConfiguration& configuration) {
    GlobalMouseInputResult result;
    if (input.injected) {
        return result;
    }
    if (input.kind == GlobalMouseInput::Kind::Cancel) {
        if (pending()) {
            result.consumed = true;
            result.event =
                GlobalMouseDragEvent{GlobalMouseDragEvent::Kind::Cancel,
                                     std::exchange(m_pendingId, 0), m_action, input.position};
            m_activeId = 0;
        }
        return result;
    }
    if (input.kind == GlobalMouseInput::Kind::Release) {
        // Ownership outlives cancellation. A preview can finish on a release
        // owned by Qt, and a cancelled drag still drains its swallowed press.
        result.consumed = ownsButton(input.button);
        m_consumedButtons.setFlag(input.button, false);
        if (active() && input.button == m_button) {
            result.event =
                GlobalMouseDragEvent{GlobalMouseDragEvent::Kind::Finish,
                                     std::exchange(m_activeId, 0), m_action, input.position};
        }
        return result;
    }
    if (input.kind == GlobalMouseInput::Kind::Press && needsMouseInput()) {
        // A repeat keeps the initiating press's owner, including Qt previews.
        if (active() && input.button == m_button) {
            result.consumed = ownsButton(input.button);
        } else {
            m_consumedButtons |= input.button;
            result.consumed = true;
        }
        return result;
    }
    if (active()) {
        if (input.kind == GlobalMouseInput::Kind::Move) {
            // The system must still advance the cursor. The swallowed button sequence
            // prevents this motion from becoming a drag in the foreground application.
            result.event = GlobalMouseDragEvent{GlobalMouseDragEvent::Kind::Update, m_activeId,
                                                m_action, input.position};
        } else {
            result.consumed = true;
        }
        return result;
    }
    if (input.kind != GlobalMouseInput::Kind::Press || pending() ||
        (input.heldButtons & ~Qt::MouseButtons(input.button)) != Qt::NoButton) {
        return result;
    }
    const GlobalMouseBinding* match = nullptr;
    for (const auto& binding : configuration.bindings) {
        if (binding.button == input.button && binding.modifiers == input.modifiers) {
            if (match != nullptr) {
                return result;
            }
            match = &binding;
        }
    }
    // Only a new claim consults the gate. Releases for already consumed presses
    // must still be drained, even if the focus or hook configuration changed.
    if (match == nullptr || !configuration.allows(match->action) ||
        (configuration.focusBlocked && configuration.focusBlocked->load())) {
        return result;
    }
    return begin(*match, input.position, false);
}

void GlobalMouseGesture::cancel(quint64 id) {
    if (m_pendingId == id) {
        m_pendingId = 0;
    }
    if (m_activeId == id) {
        m_activeId = 0;
    }
}
} // namespace snow_shot::presentation
