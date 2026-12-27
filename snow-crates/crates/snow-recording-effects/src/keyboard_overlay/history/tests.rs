use super::*;
use crate::keyboard_overlay::{KeyboardOverlayConfig, test_input::*};

impl Row {
    fn chord_keys(&self) -> &[(u16, String)] {
        let RowContent::Chord { keys, .. } = &self.content else {
            panic!("expected chord")
        };
        keys
    }

    fn count(&self) -> u32 {
        let RowContent::Chord { count, .. } = self.content else {
            panic!("expected chord")
        };
        count
    }

    fn text(&self) -> &str {
        let RowContent::Text { value, .. } = &self.content else {
            panic!("expected text")
        };
        value
    }

    fn scroll_key(&self) -> u16 {
        let RowContent::Scroll { key, .. } = self.content else {
            panic!("expected scroll")
        };
        key
    }
}

#[test]
fn scrolling_visible_indicator_is_reused_across_wheel_gaps() {
    let mut model = KeyboardModel::default();
    assert!(model.scroll_event(scroll(0, ScrollDirection::Down)));
    model.advance(MOVE_MS);
    for at in [400, 800, 1800, 2800] {
        assert!(!model.scroll_event(scroll(at, ScrollDirection::Down)));
        assert_eq!(
            model.rows.len(),
            1,
            "visible scroll indicators must not stack"
        );
        assert_eq!((model.rows[0].born, model.rows[0].moved), (0, 0));
        assert!(!model.needs_frame(at));
        assert_eq!(model.next_frame_at(at), Some(at + SCROLL_GAP_MS + HOLD_MS));
    }
    assert!(model.scroll_event(scroll(3200, ScrollDirection::Up)));
    assert_eq!(model.rows.len(), 1);
    assert_eq!((model.rows[0].born, model.rows[0].moved), (0, 0));
    assert_eq!(model.rows[0].scroll_key(), ScrollDirection::Up.key());
}

#[test]
fn scrolling_during_fade_restores_one_indicator_and_expired_rows_restart() {
    let mut model = KeyboardModel::default();
    model.scroll_event(scroll(0, ScrollDirection::Down));
    let fading_at = SCROLL_GAP_MS + HOLD_MS + FADE_MS / 2;
    model.advance(fading_at);
    assert_eq!(model.rows[0].opacity(fading_at), 0.5);
    assert!(model.scroll_event(scroll(fading_at, ScrollDirection::Down)));
    assert_eq!(model.rows.len(), 1);
    assert_eq!(model.rows[0].opacity(fading_at), 1.0);
    assert_eq!((model.rows[0].born, model.rows[0].moved), (0, 0));
    assert!(model.needs_frame(fading_at));
    model.advance(fading_at);
    assert!(!model.scroll_event(scroll(fading_at + 1, ScrollDirection::Down)));
    assert!(!model.needs_frame(fading_at));

    let expired_at = fading_at + 1 + SCROLL_GAP_MS + HOLD_MS + FADE_MS;
    // Expiration must work even if no frame has pruned the old row yet.
    assert!(model.scroll_event(scroll(expired_at, ScrollDirection::Down)));
    assert_eq!(model.rows.len(), 1);
    assert_eq!(
        (model.rows[0].born, model.rows[0].moved),
        (expired_at, expired_at)
    );
    let next_at = expired_at + SCROLL_GAP_MS + HOLD_MS + FADE_MS;
    model.advance(next_at);
    assert!(model.rows.is_empty());
    assert!(model.scroll_event(scroll(next_at, ScrollDirection::Down)));
    assert_eq!(model.rows.len(), 1);
    assert_eq!(model.rows[0].born, next_at);
}

#[test]
fn scrolling_coalesces_without_restarting_or_dirtying_and_reverses_in_place() {
    let mut model = KeyboardModel::default();
    assert!(model.scroll_event(scroll(0, ScrollDirection::Up)));
    model.advance(180);
    assert!(!model.needs_frame(180));
    for at in (200..=2000).step_by(200) {
        assert!(!model.scroll_event(scroll(at, ScrollDirection::Up)));
        assert!(!model.needs_frame(at));
        assert_eq!(model.rows.len(), 1);
        assert_eq!((model.rows[0].born, model.rows[0].moved), (0, 0));
    }
    assert!(model.scroll_event(scroll(2250, ScrollDirection::Down)));
    assert_eq!(model.rows.len(), 1);
    assert_eq!((model.rows[0].born, model.rows[0].moved), (0, 0));
    assert_eq!(model.rows[0].scroll_key(), ScrollDirection::Down.key());
    model.advance(2250);
    assert_eq!(model.rows[0].opacity(3700), 1.0);
    assert!((model.rows[0].opacity(3900) - 0.5).abs() < 0.001);
    model.advance(4100);
    assert!(model.rows.is_empty());
}
#[test]
fn scrolling_gap_reset_and_held_keys_are_independent() {
    let mut model = KeyboardModel::default();
    model.event(KeyEvent {
        action: KeyAction::Plain,
        at_ms: 0,
        key: 65,
        down: true,
        label: "A".into(),
        modifiers: vec![],
    });
    model.scroll_event(scroll(10, ScrollDirection::Up));
    model.event(KeyEvent {
        action: KeyAction::Plain,
        at_ms: 20,
        key: 65,
        down: false,
        label: "A".into(),
        modifiers: vec![],
    });
    assert!(model.held.is_empty());
    assert_eq!(model.rows[0].released, Some(20));
    assert!(!model.scroll_event(scroll(260, ScrollDirection::Up)));
    assert!(!model.scroll_event(scroll(511, ScrollDirection::Up)));
    assert_eq!(model.rows.len(), 2);
    model.reset(520);
    assert!(model.scroll_event(scroll(530, ScrollDirection::Up)));
    assert_eq!(model.rows.len(), 2);
    assert_eq!(model.rows.back().unwrap().born, 530);
}
#[test]
fn scrolling_survives_input_history_pressure_without_renewing_old_rows_on_reset() {
    let mut model = KeyboardModel::default();
    model.scroll_event(scroll(0, ScrollDirection::Up));
    for at in (100..1000).step_by(100) {
        model.event(KeyEvent {
            action: KeyAction::Plain,
            at_ms: at,
            key: 65,
            down: true,
            label: "A".into(),
            modifiers: vec![],
        });
        model.event(KeyEvent {
            action: KeyAction::Plain,
            at_ms: at + 1,
            key: 65,
            down: false,
            label: "A".into(),
            modifiers: vec![],
        });
    }
    assert!(model.scroll_event(scroll(1000, ScrollDirection::Up)));
    let newest = model.visible_rows().next().unwrap();
    assert!(newest.is_scroll());
    assert_eq!(newest.born, 0);
    model.reset(2000);
    assert_eq!(
        model.rows.iter().find(|r| r.is_scroll()).unwrap().released,
        Some(1250)
    );
}

#[test]
fn repeat_counts_releases_and_represses_even_when_modifiers_are_reentered() {
    let mut m = KeyboardModel::default();
    m.event(event(0, 0xa2, true, &[0xa2]));
    tap(&mut m, 10, 90, &[0xa2]);
    m.event(event(50, 90, true, &[0xa2]));
    m.event(event(60, 90, true, &[0xa2])); // OS repeat
    assert_eq!(m.rows[0].count(), 2);
    assert_eq!(m.rows[0].released, None);
    m.event(event(80, 0xa2, false, &[]));
    m.event(event(90, 90, false, &[]));
    m.event(event(100, 0xa2, true, &[0xa2]));
    tap(&mut m, 110, 90, &[0xa2]);
    assert_eq!(m.rows.len(), 1);
    assert_eq!(m.rows[0].count(), 3);
    assert_eq!(m.rows[0].released, Some(111));
    m.advance(500);
    assert_eq!(m.next_frame_at(500), Some(111 + HOLD_MS));
    tap(&mut m, 600, 89, &[0xa2]);
    tap(&mut m, 700, 90, &[0xa2]);
    assert_eq!(m.rows.len(), 3);
    assert_eq!(m.rows.back().unwrap().count(), 1);
}

#[test]
fn repeat_identity_uses_physical_keys_and_is_bounded_by_time_and_resets() {
    let mut m = KeyboardModel::default();
    for key in [0x08, 0x25, 0x133, 0x17b] {
        tap(&mut m, 0, key, &[]);
        tap(&mut m, GROUP_GAP_MS, key, &[]);
        assert_eq!(m.rows.back().unwrap().count(), 2);
        tap(&mut m, 2 * GROUP_GAP_MS + 1, key, &[]);
        assert_eq!(m.rows.back().unwrap().count(), 1);
        m.reset(2 * GROUP_GAP_MS + 10);
        tap(&mut m, 2 * GROUP_GAP_MS + 20, key, &[]);
        assert_eq!(m.rows.back().unwrap().count(), 1);
        m = KeyboardModel::default();
    }
    for (at, code) in [(0, 0xa2), (100, 0xa3)] {
        let mut down = event(at, 90, true, &[code]);
        down.modifiers[0].1 = "Ctrl".into();
        m.event(down);
        m.event(event(at + 1, 90, false, &[code]));
    }
    assert_eq!(m.rows.len(), 2, "left and right Ctrl differ");
    m.scroll_event(scroll(120, ScrollDirection::Up));
    tap(&mut m, 140, 0x25, &[]);
    m.scroll_event(scroll(150, ScrollDirection::Up));
    tap(&mut m, 160, 0x25, &[]);
    assert_eq!(m.rows.back().unwrap().count(), 1);
}

#[test]
fn plain_keys_remain_distinct_without_text_and_held_keys_never_count_twice() {
    let mut m = KeyboardModel::default();
    for at in [0, 20] {
        tap(&mut m, at, 65, &[]);
    }
    assert_eq!(m.rows.len(), 2);
    tap(&mut m, 40, 0x08, &[]);
    m.event(event(60, 0x08, true, &[]));
    m.event(event(70, 0x08, true, &[]));
    assert_eq!(m.rows.back().unwrap().count(), 2);
    m.event(event(80, 0x25, true, &[]));
    assert_eq!(m.rows.back().unwrap().count(), 1);
    assert_eq!(m.rows.back().unwrap().chord_keys().len(), 1);
}

#[test]
fn overlapping_actions_release_only_the_row_that_owns_the_key() {
    let mut m = KeyboardModel::default();
    tap(&mut m, 0, 0x08, &[]);
    m.event(event(40, 0x08, true, &[]));
    tap(&mut m, 80, 0x25, &[]);
    m.advance(1900);
    assert_eq!(m.rows.len(), 1);
    assert_eq!(m.rows[0].count(), 2);
    assert_eq!(m.rows[0].released, None);
    assert_eq!(m.next_frame_at(1900 + MOVE_MS), None);
    m.event(event(2090, 0x08, false, &[]));
    assert_eq!(m.rows[0].released, Some(2090));

    m.event(typed(2100, 65, 'a'));
    m.event(event(2110, 0x200, true, &[]));
    m.event(event(2120, 0x200, false, &[]));
    m.advance(4000);
    assert_eq!(m.rows.len(), 1);
    assert_eq!(m.rows[0].text(), "a");
    assert_eq!(m.rows[0].released, None);
    m.event(event(4100, 65, false, &[]));
    assert_eq!(m.rows[0].released, Some(4100));
}

#[test]
fn shortcut_rollover_preserves_the_original_chord_and_subsequent_text() {
    let mut m = KeyboardModel::default();
    m.event(event(0, 0xa2, true, &[0xa2]));
    m.event(event(10, 65, true, &[0xa2]));
    m.event(event(20, 0xa2, false, &[]));
    m.event(typed(30, 66, 'b'));
    m.event(event(40, 65, false, &[]));
    m.event(event(50, 66, false, &[]));
    m.event(typed(60, 67, 'c'));
    assert_eq!(m.rows.len(), 2);
    assert_eq!(
        m.rows[0].chord_keys(),
        &[(0xa2, "162".into()), (65, "65".into())]
    );
    assert_eq!(m.rows[0].released, Some(40));
    assert_eq!(m.rows[1].text(), "bc");
    assert_eq!(m.rows[1].released, None);
}

#[test]
fn a_provisional_modifier_never_evicts_history_on_merge() {
    let mut m = KeyboardModel::default();
    for key in 65..68 {
        tap(&mut m, u64::from(key), key, &[]);
    }
    m.event(event(90, 0xa2, true, &[0xa2]));
    tap(&mut m, 100, 90, &[0xa2]);
    m.event(event(110, 0xa2, false, &[]));
    let oldest = m.rows[0].content_id;
    m.event(event(120, 0xa2, true, &[0xa2]));
    assert_eq!(m.visible_rows().count(), MAX_ROWS);
    assert_eq!(m.visible_rows().next().unwrap().chord_keys()[0].0, 0xa2);
    tap(&mut m, 130, 90, &[0xa2]);
    m.event(event(140, 0xa2, false, &[]));
    assert_eq!(m.rows.len(), MAX_ROWS);
    assert_eq!(m.rows[0].content_id, oldest);
    assert_eq!(m.rows.back().unwrap().count(), 2);
    // A genuinely standalone modifier commits exactly one slot.
    m.event(event(150, 0xa0, true, &[0xa0]));
    m.event(event(151, 0xa0, false, &[]));
    assert_eq!(m.rows.len(), MAX_ROWS);
    assert_ne!(m.rows[0].content_id, oldest);
    assert_eq!(m.rows.back().unwrap().released, Some(151));
}

#[test]
fn reset_and_eviction_do_not_reassign_stale_releases() {
    let mut m = KeyboardModel::default();
    for key in 65..70 {
        m.event(typed(u64::from(key - 65) * 900, key, 'x'));
    }
    assert_eq!(m.rows.len(), MAX_ROWS);
    m.event(typed(3610, 65, 'x')); // repeat of the evicted key
    m.event(event(3620, 65, false, &[]));
    assert!(
        m.rows
            .iter()
            .all(|r| r.text() == "x" && r.released.is_none())
    );
    m.event(event(3630, 0xa0, true, &[0xa0]));
    m.reset(3700);
    assert!(m.held.is_empty());
    assert!(m.pending_modifiers.is_none());
    assert!(m.rows.iter().all(|r| r.released == Some(3700)));
    m.event(typed(3710, 65, 'x'));
    assert!(m.rows.back().unwrap().released.is_none());
}

#[test]
fn grouped_text_handles_rollover_shift_spaces_and_unicode_without_replaying_keys() {
    let mut m = KeyboardModel::default();
    m.event(typed(0, 65, 'a'));
    m.event(typed(10, 66, 'b'));
    m.event(event(20, 65, false, &[]));
    assert_eq!(m.rows[0].released, None);
    m.event(event(30, 66, false, &[]));
    m.event(typed(40, 66, 'b'));
    m.event(event(50, 66, false, &[]));
    m.event(typed(60, 0x20, ' '));
    m.event(event(70, 0x20, false, &[]));
    m.event(event(80, 0xa0, true, &[0xa0]));
    let mut shifted = typed(90, 0x100, 'É');
    shifted.modifiers.push((0xa0, "Shift".into()));
    m.event(shifted);
    m.event(event(100, 0x100, false, &[0xa0]));
    m.event(event(110, 0xa0, false, &[]));
    assert_eq!(m.rows.len(), 1);
    assert_eq!(m.rows[0].text(), "abb É");
    assert_eq!(m.rows[0].released, Some(100));
    tap(&mut m, 120, 0x08, &[]);
    m.event(typed(130, 67, 'c'));
    assert_eq!(m.rows.len(), 3);
    assert_eq!(m.rows[2].text(), "c");
}

#[test]
fn grouped_text_splits_at_length_idle_reset_and_shortcuts() {
    let mut m = KeyboardModel::default();
    let mut now = 0;
    for _ in 0..=MAX_TEXT_CHARS {
        m.event(typed(now, 65, 'é'));
        m.event(event(now + 1, 65, false, &[]));
        now += 10;
    }
    assert_eq!(m.rows.len(), 2);
    assert_eq!(m.rows[0].text(), "é".repeat(MAX_TEXT_CHARS));
    assert_eq!(m.rows[1].text(), "é");
    now += GROUP_GAP_MS;
    m.event(typed(now, 66, 'b'));
    m.reset(now + 1);
    m.event(typed(now + 2, 67, 'c'));
    assert_eq!(m.rows.len(), 4);
    assert_eq!(m.rows[2].text(), "b");
    assert_eq!(m.rows[3].text(), "c");
    m.event(event(now + 3, 67, false, &[]));
    tap(&mut m, now + 4, 67, &[0x5b]);
    m.event(typed(now + 6, 68, 'd'));
    assert_eq!(m.rows[2].count(), 1);
    assert_eq!(m.rows[3].text(), "d");
}

#[test]
fn mouse_and_keyboard_holds_share_a_chord_and_release_independently() {
    let mut model = KeyboardModel::default();
    let key = |key, down, at_ms| KeyEvent {
        action: KeyAction::Plain,
        at_ms,
        key,
        down,
        label: format!("{key}"),
        modifiers: vec![],
    };
    model.event(key(65, true, 0));
    model.event(key(0x200, true, 10));
    assert_eq!(model.rows.len(), 1);
    assert_eq!(model.rows[0].chord_keys().len(), 2);
    model.event(key(65, false, 20));
    assert!(model.rows[0].released.is_none());
    model.event(key(0x200, false, 30));
    assert_eq!(model.rows[0].released, Some(30));
}

#[test]
fn physical_modifiers_are_not_deduplicated_by_their_labels() {
    let mut model = KeyboardModel::default();
    let mut input = event(0, 65, true, &[0xa2, 0xa3]);
    for (_, label) in &mut input.modifiers {
        *label = "Ctrl".into();
    }
    model.event(input);
    assert_eq!(
        model.rows[0]
            .chord_keys()
            .iter()
            .map(|key| key.0)
            .collect::<Vec<_>>(),
        [0xa2, 0xa3, 65]
    );
}

#[test]
fn mouse_chords_preserve_both_modifier_sides() {
    use crate::keyboard_hook::MODIFIER_KEYS;
    use crate::mouse_hook::{MouseClickObservation, ObservedMouseButton};
    let style = KeyboardOverlayConfig {
        font: None,
        keycap_size: 64,
        merge_consecutive_text: false,
        background_rgba: [0; 4],
        text_rgba: [255; 4],
        border_rgba: [0; 4],
        labels: Default::default(),
    };
    let click = MouseClickObservation {
        at: std::time::Instant::now(),
        x: 0,
        y: 0,
        button: ObservedMouseButton::Left,
        down: true,
        modifiers: [true; 8],
    };
    let input = click.event(0, &style, true);
    assert_eq!(
        input
            .modifiers
            .iter()
            .map(|(key, _)| *key)
            .collect::<Vec<_>>(),
        MODIFIER_KEYS
    );
    for pair in input.modifiers.chunks_exact(2) {
        assert!(pair[0].1.starts_with("Left "));
        assert!(pair[1].1.starts_with("Right "));
    }
    let mut model = KeyboardModel::default();
    model.event(input);
    assert_eq!(model.rows[0].chord_keys().len(), 9);
    assert!(click.event(1, &style, false).modifiers.is_empty());
}

#[test]
fn mouse_buttons_share_hold_release_and_fade_without_colliding_with_keys() {
    use crate::mouse_hook::{MouseClickObservation, ObservedMouseButton};
    let style = KeyboardOverlayConfig {
        font: None,
        keycap_size: 64,
        merge_consecutive_text: false,
        background_rgba: [0; 4],
        text_rgba: [255; 4],
        border_rgba: [0; 4],
        labels: [(0xa2, "Left Ctrl".into()), (0x203, "Side four".into())].into(),
    };
    for button in [
        ObservedMouseButton::Left,
        ObservedMouseButton::Right,
        ObservedMouseButton::Middle,
        ObservedMouseButton::Button4,
        ObservedMouseButton::Button5,
    ] {
        let mut model = KeyboardModel::default();
        let mut observation = MouseClickObservation {
            at: std::time::Instant::now(),
            x: 0,
            y: 0,
            button,
            down: true,
            modifiers: [true, false, false, false, false, false, false, false],
        };
        let mut default_style = style.clone();
        default_style.labels.clear();
        assert!(
            observation
                .event(0, &default_style, true)
                .modifiers
                .iter()
                .all(|(_, label)| !label.is_empty())
        );
        let event = observation.event(10, &style, false);
        assert!(event.key >= 0x200 && event.modifiers.is_empty());
        model.event(event.clone());
        model.event(event);
        assert_eq!(model.rows.len(), 1);
        assert_eq!(model.rows[0].chord_keys().len(), 1);
        assert!(model.rows[0].released.is_none());
        assert_eq!(
            observation.event(20, &style, true).modifiers,
            [(0xa2, "Left Ctrl".into())]
        );
        observation.down = false;
        model.event(observation.event(100, &style, false));
        assert_eq!(model.rows[0].released, Some(100));
        assert_eq!(model.rows[0].opacity(100 + HOLD_MS), 1.0);
        assert_eq!(model.rows[0].opacity(100 + HOLD_MS + FADE_MS), 0.0);
        observation.down = true;
        model.event(observation.event(200, &style, false));
        assert_eq!(model.rows.len(), 2, "double clicks remain distinct");
        model.reset(300);
        assert!(model.held.is_empty());
        assert!(model.rows.iter().all(|row| row.released.is_some()));
    }
}

#[test]
fn shortcuts_are_combined_but_successive_actions_are_separate() {
    let mut m = KeyboardModel::default();
    m.event(event(0, 0xa2, true, &[0xa2]));
    m.event(event(10, 0xa0, true, &[0xa2, 0xa0]));
    m.event(event(20, 83, true, &[0xa2, 0xa0]));
    assert_eq!(m.rows.len(), 1);
    assert_eq!(
        m.rows[0]
            .chord_keys()
            .iter()
            .map(|k| k.0)
            .collect::<Vec<_>>(),
        [0xa2, 0xa0, 83]
    );
    m.event(event(30, 83, false, &[0xa2, 0xa0]));
    m.event(event(40, 86, true, &[0xa2, 0xa0]));
    assert_eq!(m.rows.len(), 2);
    assert_eq!(m.rows[0].released, Some(30));
    assert_eq!(m.rows[1].chord_keys().last().unwrap().0, 86);
}
#[test]
fn held_keys_ignore_repeats_and_overlapping_keys_form_a_chord() {
    let mut m = KeyboardModel::default();
    m.event(event(0, 65, true, &[]));
    m.event(event(50, 65, true, &[]));
    m.event(event(100, 66, true, &[]));
    m.event(event(150, 65, false, &[]));
    assert_eq!(m.rows.len(), 1);
    assert_eq!(m.rows[0].chord_keys().len(), 2);
    assert_eq!(m.rows[0].opacity(20_000), 1.0);
    m.event(event(200, 66, false, &[]));
    assert_eq!(m.rows[0].opacity(1400), 1.0);
    assert_eq!(m.rows[0].opacity(1600), 0.5);
    assert!(m.needs_frame(1800));
    m.advance(1800);
    assert!(m.rows.is_empty());
    assert!(!m.needs_frame(1800));
}
#[test]
fn movement_retargets_continuously_and_history_is_bounded() {
    let mut m = KeyboardModel::default();
    for index in 0..20 {
        m.event(event(index * 30, 65, true, &[]));
        m.event(event(index * 30 + 1, 65, false, &[]));
    }
    assert_eq!(m.rows.len(), MAX_ROWS);
    let at = 580;
    let position = m.rows.back().unwrap().y(at);
    m.event(event(at, 66, true, &[]));
    assert!((m.rows[m.rows.len() - 2].y(at) - position).abs() < 0.001);
    m.reset(590);
    assert!(m.held.is_empty());
    assert!(m.rows.iter().all(|row| row.released.is_some()));
}
#[test]
fn modifier_snapshot_finishes_a_chord_that_started_before_observation() {
    let mut model = KeyboardModel::default();
    // Ctrl was already held when the hook began observing keys.
    model.event(event(0, 0xa0, true, &[0xa2, 0xa0]));
    model.event(event(10, 0xa0, false, &[0xa2]));
    model.event(event(20, 0x200, false, &[]));
    model.advance(MOVE_MS);
    assert_eq!(model.next_frame_at(MOVE_MS), None);
    assert_eq!(model.visible_rows().next().unwrap().chord_keys().len(), 2);

    model.event(event(300, 0xa2, false, &[]));
    model.advance(300);
    assert_eq!(model.next_frame_at(300), Some(300 + HOLD_MS));
    model.advance(300 + HOLD_MS + FADE_MS);
    assert!(model.visible_rows().next().is_none());
}

#[test]
fn scrolling_again_moves_the_existing_indicator_ahead_of_held_modifiers() {
    let mut model = KeyboardModel::default();
    model.scroll_event(scroll(0, ScrollDirection::Up));
    let indicator = model.visible_rows().next().unwrap().content_id;
    model.event(event(100, 0xa2, true, &[0xa2]));
    assert!(!model.visible_rows().next().unwrap().is_scroll());
    assert!(model.scroll_event(scroll(200, ScrollDirection::Up)));
    assert_eq!(model.visible_rows().next().unwrap().content_id, indicator);
    assert!(!model.scroll_event(scroll(210, ScrollDirection::Up)));
    model.advance(210 + SCROLL_GAP_MS + HOLD_MS + FADE_MS);
    assert_eq!(model.visible_rows().count(), 1);
    assert!(model.visible_rows().next().unwrap().released.is_none());
}

#[test]
fn modifier_release_at_capacity_preserves_the_latest_scroll_and_other_holds() {
    let mut model = KeyboardModel::default();
    model.event(typed(0, 65, 'a'));
    for key in 66..69 {
        tap(&mut model, u64::from(key), key, &[]);
    }
    assert_eq!(model.visible_rows().count(), MAX_ROWS);
    // Equal timestamps still follow observation order.
    model.event(event(100, 0xa2, true, &[0xa2]));
    model.event(scroll(100, ScrollDirection::Down));
    model.event(event(100, 0xa2, false, &[]));
    assert_eq!(model.rows.len(), MAX_ROWS);
    assert!(model.visible_rows().next().unwrap().is_scroll());
    let ctrl = model.visible_rows().nth(1).unwrap();
    assert_eq!(ctrl.chord_keys()[0].0, 0xa2);
    assert_eq!(ctrl.released, Some(100));

    let expired = 100 + SCROLL_GAP_MS + HOLD_MS + FADE_MS;
    model.advance(expired);
    assert_eq!(model.rows.len(), 1);
    assert_eq!(model.rows[0].text(), "a");
    assert_eq!(model.rows[0].released, None);
    model.event(event(expired, 65, false, &[]));
    assert_eq!(model.rows[0].released, Some(expired));
}

#[test]
fn modifier_release_does_not_dismantle_chord_and_sides_release_independently() {
    let mut m = KeyboardModel::default();
    m.event(event(0, 0xa2, true, &[0xa2]));
    m.event(event(10, 0xa3, true, &[0xa2, 0xa3]));
    assert_eq!(
        m.visible_rows()
            .next()
            .unwrap()
            .chord_keys()
            .iter()
            .map(|key| key.0)
            .collect::<Vec<_>>(),
        [0xa2, 0xa3]
    );
    m.event(event(20, 0xa2, false, &[0xa3]));
    assert!(m.visible_rows().next().unwrap().released.is_none());
    m.event(event(30, 83, true, &[0xa3]));
    m.event(event(40, 0xa3, false, &[]));
    assert_eq!(m.rows[0].chord_keys().len(), 2);
    assert!(m.rows[0].released.is_none());
    m.event(event(50, 83, false, &[]));
    assert_eq!(m.rows[0].released, Some(50));
}
