//! Time-based input history. Holds outlive grouping decisions and are released
//! by physical key, even when another action has since taken the bottom row.
use super::{
    FADE_MS, HISTORY_OPACITY, HOLD_MS, KeyAction, KeyEvent, MAX_ROWS, MOVE_MS, SCROLL_GAP_MS,
    ScrollDirection, modifier,
};
use std::collections::{BTreeMap, VecDeque};

const GROUP_GAP_MS: u64 = 800;
const MAX_TEXT_CHARS: usize = 15;

fn modifier_order(key: u16) -> u16 {
    match key {
        0x11 | 0xa2 | 0xa3 => 0,
        0x12 | 0xa4 | 0xa5 => 1,
        0x10 | 0xa0 | 0xa1 => 2,
        _ => 3,
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct RowId(u64);

#[derive(Clone, Copy, PartialEq, Eq)]
enum Hold {
    Modifier,
    Action(RowId),
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(super) struct ContentId {
    row: RowId,
    revision: u64,
}

#[derive(Debug)]
pub(super) enum RowContent {
    Chord {
        keys: Vec<(u16, String)>,
        count: u32,
    },
    Text {
        value: String,
        space_label: Option<String>,
    },
    Scroll {
        key: u16,
        label: String,
        last: Option<u64>,
    },
}

impl RowContent {
    fn action(mut event: KeyEvent) -> Self {
        if let KeyAction::Text(ch) = event.action {
            Self::Text {
                value: ch.into(),
                space_label: ch.is_whitespace().then_some(event.label),
            }
        } else {
            event.modifiers.push((event.key, event.label));
            Self::Chord {
                keys: event.modifiers,
                count: 1,
            }
        }
    }
}

#[derive(Debug)]
pub(super) struct Row {
    pub(super) content_id: ContentId,
    pub(super) content: RowContent,
    pub(super) born: u64,
    released: Option<u64>,
    from: f32,
    target: f32,
    moved: u64,
}

impl Row {
    fn new(id: RowId, now: u64, content: RowContent) -> Self {
        Self {
            content_id: ContentId {
                row: id,
                revision: 0,
            },
            content,
            born: now,
            released: None,
            from: -0.3,
            target: 0.0,
            moved: now,
        }
    }

    fn changed(&mut self) {
        self.content_id.revision += 1;
    }

    fn is_scroll(&self) -> bool {
        matches!(self.content, RowContent::Scroll { .. })
    }

    fn try_merge(&mut self, event: &KeyEvent) -> bool {
        match (&mut self.content, event.action) {
            (RowContent::Text { value, space_label }, KeyAction::Text(ch))
                if value.chars().count() < MAX_TEXT_CHARS =>
            {
                value.push(ch);
                if !ch.is_whitespace() {
                    *space_label = None;
                }
            }
            (RowContent::Chord { keys, count }, KeyAction::Shortcut | KeyAction::Control)
                if self.released.is_some() =>
            {
                // Compare physical keys, including modifier sides, independently of labels.
                let chord = event
                    .modifiers
                    .iter()
                    .map(|(code, _)| *code)
                    .chain([event.key]);
                if !keys.iter().map(|(code, _)| *code).eq(chord) {
                    return false;
                }
                *count = count.saturating_add(1);
            }
            _ => return false,
        }
        self.released = None;
        self.changed();
        true
    }

    fn try_extend(&mut self, event: &mut KeyEvent) -> bool {
        let RowContent::Chord { keys, count: 1 } = &mut self.content else {
            return false;
        };
        // Rollover can extend a chord only while its modifier snapshot still matches.
        if self.released.is_some()
            || matches!(event.action, KeyAction::Text(_))
            || !keys
                .iter()
                .take_while(|(code, _)| modifier(*code))
                .map(|(code, _)| *code)
                .eq(event.modifiers.iter().map(|(code, _)| *code))
        {
            return false;
        }
        if !keys.iter().any(|(code, _)| *code == event.key) {
            keys.push((event.key, std::mem::take(&mut event.label)));
            self.changed();
        }
        true
    }

    fn retarget(&mut self, index: usize, now: u64) {
        if self.target != index as f32 {
            self.from = self.y(now);
            self.target = index as f32;
            self.moved = now;
        }
    }

    pub(super) fn y(&self, now: u64) -> f32 {
        let t = (now.saturating_sub(self.moved) as f32 / MOVE_MS as f32).min(1.0);
        self.from + (self.target - self.from) * (1.0 - (1.0 - t).powi(3))
    }

    // Follow the animated row position so older actions dim smoothly as they move up.
    pub(super) fn history_opacity(y: f32) -> f32 {
        let position = y.clamp(0.0, (MAX_ROWS - 1) as f32);
        let index = position as usize;
        let from = HISTORY_OPACITY[index];
        let to = HISTORY_OPACITY[(index + 1).min(MAX_ROWS - 1)];
        from + (to - from) * position.fract()
    }

    pub(super) fn opacity(&self, now: u64) -> f32 {
        self.released.map_or(1.0, |released| {
            1.0 - (now.saturating_sub(released.saturating_add(HOLD_MS)) as f32 / FADE_MS as f32)
                .min(1.0)
        })
    }
}

#[derive(Default)]
pub struct KeyboardModel {
    // Oldest to newest, including a provisional modifier at its actual input position.
    rows: VecDeque<Row>,
    pending_modifiers: Option<RowId>,
    held: BTreeMap<u16, Hold>,
    next_id: u64,
    last_press: Option<u64>,
    dirty: bool,
}

impl KeyboardModel {
    pub(super) fn visible_rows(&self) -> impl Iterator<Item = &Row> {
        self.rows.iter().rev().take(MAX_ROWS)
    }

    fn take_pending_modifiers(&mut self) -> Option<Row> {
        let id = self.pending_modifiers.take()?;
        let index = self.rows.iter().rposition(|row| row.content_id.row == id)?;
        self.rows.remove(index)
    }

    fn push_key(&mut self, pending: Option<Row>, now: u64, content: RowContent) -> RowId {
        let row = if let Some(mut row) = pending {
            row.content = content;
            row.changed();
            row
        } else {
            self.new_row(now, content)
        };
        let id = row.content_id.row;
        self.rows.push_back(row);
        id
    }

    fn new_row(&mut self, now: u64, content: RowContent) -> Row {
        self.next_id += 1;
        Row::new(RowId(self.next_id), now, content)
    }

    pub fn reset(&mut self, now: u64) {
        self.held.clear();
        self.last_press = None;
        self.finish_modifiers(now);
        for row in &mut self.rows {
            if let RowContent::Scroll { last, .. } = &mut row.content {
                *last = None;
            }
            if row.released.is_none_or(|at| at > now) {
                row.released = Some(now);
            }
        }
        self.dirty = true;
    }

    fn retarget(&mut self, now: u64) {
        for (index, row) in self.rows.iter_mut().rev().enumerate() {
            row.retarget(index, now);
        }
    }

    fn update_history(&mut self, now: u64) {
        // Reserve a slot until we know whether a modifier stands alone or merges
        // into a previous shortcut. Only the newest MAX_ROWS are drawn.
        if self.rows.len() > MAX_ROWS + usize::from(self.pending_modifiers.is_some()) {
            // Preserve active holds and the visible wheel indicator when possible.
            let oldest = self
                .rows
                .iter()
                .position(|row| match row.content {
                    RowContent::Scroll { last, .. } => last.is_none() || row.opacity(now) == 0.0,
                    _ => row.released.is_some(),
                })
                .unwrap_or(0);
            self.rows.remove(oldest);
        }
        self.retarget(now);
        self.dirty = true;
    }

    pub fn scroll_event(&mut self, event: KeyEvent) -> bool {
        let now = event.at_ms;
        self.last_press = None;
        if let Some(index) = self.rows.iter().rposition(Row::is_scroll) {
            let row = &mut self.rows[index];
            let opacity = row.opacity(now);
            if opacity > 0.0
                && let RowContent::Scroll {
                    key,
                    label,
                    last: Some(last),
                } = &mut row.content
                && now >= *last
            {
                *last = now;
                let content_changed = *key != event.key || *label != event.label;
                if content_changed {
                    *key = event.key;
                    *label = event.label;
                    row.changed();
                }
                row.released = Some(now.saturating_add(SCROLL_GAP_MS));
                // An uninterrupted burst only extends the deadline. After intervening
                // input, move the same indicator to the newest position.
                let moved = index + 1 != self.rows.len();
                if moved {
                    let row = self.rows.remove(index).unwrap();
                    self.rows.push_back(row);
                    self.retarget(now);
                }
                let changed = moved || content_changed || opacity < 1.0;
                self.dirty |= changed;
                return changed;
            }
            self.rows.remove(index);
        }
        let mut row = self.new_row(
            now,
            RowContent::Scroll {
                key: event.key,
                label: event.label,
                last: Some(now),
            },
        );
        row.released = Some(now.saturating_add(SCROLL_GAP_MS));
        self.rows.push_back(row);
        self.update_history(now);
        true
    }

    fn release_row(&mut self, id: RowId, now: u64) {
        if let Some(row) = self.rows.iter_mut().find(|row| row.content_id.row == id) {
            row.released = Some(now);
            self.dirty = true;
        }
    }

    fn finish_modifiers(&mut self, now: u64) {
        if let Some(id) = self.pending_modifiers.take() {
            self.last_press = None;
            // Commit the slot while the row is still held, without changing its order.
            self.update_history(now);
            self.release_row(id, now);
        }
    }

    fn release(&mut self, event: KeyEvent) {
        // The last modifier may have gone down before observation began. Only a
        // modifier release supplies the snapshot that ends a standalone chord.
        if modifier(event.key) && event.modifiers.is_empty() {
            self.held.retain(|_, owner| *owner != Hold::Modifier);
            self.finish_modifiers(event.at_ms);
        } else if let Some(Hold::Action(id)) = self.held.remove(&event.key)
            && !self.held.values().any(|owner| *owner == Hold::Action(id))
        {
            self.release_row(id, event.at_ms);
        }
    }

    fn press_action(&mut self, mut event: KeyEvent, pending: Option<Row>) -> RowId {
        let now = event.at_ms;
        let in_group = self
            .last_press
            .replace(now)
            .and_then(|at| now.checked_sub(at))
            .is_some_and(|gap| gap <= GROUP_GAP_MS);
        if let Some(row) = self.rows.back_mut()
            && ((in_group && row.try_merge(&event))
                || (pending.is_none() && row.try_extend(&mut event)))
        {
            return row.content_id.row;
        }

        self.push_key(pending, now, RowContent::action(event))
    }

    pub fn event(&mut self, mut event: KeyEvent) {
        if ScrollDirection::from_key(event.key).is_some() {
            self.scroll_event(event);
            return;
        }
        if !event.down {
            self.release(event);
            return;
        }
        let key = event.key;
        if self.held.contains_key(&key) {
            return; // OS auto-repeat
        }
        event
            .modifiers
            .sort_by_key(|(key, _)| (modifier_order(*key), *key));
        event.modifiers.dedup_by_key(|(key, _)| *key);
        let now = event.at_ms;
        let pending = self.take_pending_modifiers();
        let owner = if modifier(key) {
            let content = RowContent::Chord {
                keys: event.modifiers,
                count: 1,
            };
            self.pending_modifiers = Some(self.push_key(pending, now, content));
            Hold::Modifier
        } else {
            Hold::Action(self.press_action(event, pending))
        };
        self.held.insert(key, owner);
        self.update_history(now);
    }

    pub fn needs_frame(&self, now: u64) -> bool {
        self.dirty
            || self.visible_rows().any(|row| {
                now.saturating_sub(row.moved) < MOVE_MS
                    || row
                        .released
                        .is_some_and(|at| now >= at.saturating_add(HOLD_MS))
            })
    }

    /// Absolute deadline; stable held keys require no timer.
    pub fn next_frame_at(&self, now: u64) -> Option<u64> {
        if self.needs_frame(now) {
            return Some(now.saturating_add(16));
        }
        self.visible_rows()
            .filter_map(|row| row.released.map(|at| at.saturating_add(HOLD_MS)))
            .min()
    }

    pub(super) fn advance(&mut self, now: u64) {
        let previous = self.rows.len();
        self.rows.retain(|row| row.opacity(now) > 0.0);
        if previous != self.rows.len() {
            self.retarget(now);
        }
        self.dirty = false;
    }
}

#[cfg(test)]
mod tests;
