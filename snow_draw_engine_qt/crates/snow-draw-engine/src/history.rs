use serde::{Deserialize, Serialize};
use snow_draw_engine_core::ErrorCode;
use std::collections::{HashMap, HashSet};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};

use snow_draw_engine_document::{
    DocumentDelta, ElementData, ElementId, FilterData, ImageStripTransaction, Operation,
    SerialNumberData, SpotlightConfig, TextData, Transaction, WatermarkConfig,
};
use snow_draw_engine_editor::DocumentSyncSnapshot;
use snow_draw_engine_model::{ApplyResult, DocumentModel};

static NEXT_HISTORY_GENERATION: AtomicU64 = AtomicU64::new(1);

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct HistoryEntry {
    pub label: String,
    pub undo: Transaction,
    pub redo: Transaction,
    pub undo_snapshot: DocumentSyncSnapshot,
    pub redo_snapshot: DocumentSyncSnapshot,
    #[serde(skip)]
    host_transition: Option<HostHistoryTransition>,
}

#[derive(Clone, Debug, PartialEq)]
struct HostHistoryTransition {
    before: u64,
    after: u64,
    strip: Option<ImageStripTransaction>,
}

impl HostHistoryTransition {
    fn destination(&self, redo: bool) -> u64 {
        if redo { self.after } else { self.before }
    }
}

#[derive(Clone, Debug, PartialEq)]
pub struct HistoryApplyResult {
    pub restore_selection: bool,
    pub changes: DocumentDelta,
    pub serial_population_changed: bool,
    pub snapshot: DocumentSyncSnapshot,
}

#[derive(Clone, Debug, Default, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub struct HistoryStore {
    #[serde(serialize_with = "serialize_annotation_entries")]
    undo_stack: Vec<HistoryEntry>,
    #[serde(serialize_with = "serialize_annotation_entries")]
    redo_stack: Vec<HistoryEntry>,
    #[serde(skip)]
    host_state: u64,
    #[serde(skip)]
    last_watermark_text_commit: Option<Instant>,
    #[serde(skip)]
    last_spotlight_commit: Option<Instant>,
    #[serde(skip)]
    last_filter_commit: Option<(FilterCoalesceKey, Instant)>,
    #[serde(skip)]
    last_angle_commit: Option<(Vec<ElementId>, Instant)>,
    #[serde(skip)]
    mutation_generation: u64,
}

fn serialize_annotation_entries<S: serde::Serializer>(
    entries: &[HistoryEntry],
    serializer: S,
) -> Result<S::Ok, S::Error> {
    use serde::ser::SerializeSeq;
    let mut sequence = serializer.serialize_seq(None)?;
    // Earlier annotation operations refer to geometry on the other side of a
    // raster edit. A standalone session has no pixels with which to replay it.
    let first = entries
        .iter()
        .rposition(|entry| {
            entry
                .host_transition
                .as_ref()
                .is_some_and(|transition| transition.strip.is_some())
        })
        .map_or(0, |boundary| boundary + 1);
    for entry in entries[first..]
        .iter()
        .filter(|entry| entry.host_transition.is_none())
    {
        sequence.serialize_element(entry)?;
    }
    sequence.end()
}

impl PartialEq for HistoryStore {
    fn eq(&self, other: &Self) -> bool {
        self.undo_stack == other.undo_stack
            && self.redo_stack == other.redo_stack
            && self.host_state == other.host_state
            && self.last_watermark_text_commit == other.last_watermark_text_commit
            && self.last_spotlight_commit == other.last_spotlight_commit
            && self.last_filter_commit == other.last_filter_commit
            && self.last_angle_commit == other.last_angle_commit
        // The amendment token identifies a runtime history state, not persisted content.
    }
}

impl HistoryStore {
    pub(crate) fn host_state(&self) -> u64 {
        self.host_state
    }

    pub(crate) fn host_history_states(&self, include_redo: bool) -> Vec<u64> {
        let mut states = vec![self.host_state];
        for entry in self
            .undo_stack
            .iter()
            .chain(self.redo_stack.iter().filter(|_| include_redo))
        {
            if let Some(transition) = &entry.host_transition {
                states.extend([transition.before, transition.after]);
            }
        }
        states.sort_unstable();
        states.dedup();
        states
    }

    pub(crate) fn next_host_state(&self, redo: bool) -> u64 {
        let entry = if redo {
            self.redo_stack.last()
        } else {
            self.undo_stack.last()
        };
        entry
            .and_then(|entry| entry.host_transition.as_ref())
            .map_or(self.host_state, |transition| transition.destination(redo))
    }

    pub(crate) fn push_host_state(&mut self, state: u64, snapshot: DocumentSyncSnapshot) {
        self.push_host_entry(state, snapshot, None);
    }

    pub(crate) fn push_host_strip(
        &mut self,
        state: u64,
        snapshot: DocumentSyncSnapshot,
        inverse: ImageStripTransaction,
    ) {
        self.push_host_entry(state, snapshot, Some(inverse));
    }

    fn push_host_entry(
        &mut self,
        state: u64,
        snapshot: DocumentSyncSnapshot,
        strip: Option<ImageStripTransaction>,
    ) {
        self.break_coalescing();
        self.undo_stack.push(HistoryEntry {
            label: "host image edit".into(),
            undo: Transaction::default(),
            redo: Transaction::default(),
            undo_snapshot: snapshot.clone(),
            redo_snapshot: snapshot,
            host_transition: Some(HostHistoryTransition {
                before: self.host_state,
                after: state,
                strip,
            }),
        });
        self.host_state = state;
        self.redo_stack.clear();
        self.mutation_generation = NEXT_HISTORY_GENERATION.fetch_add(1, Ordering::Relaxed);
    }

    pub(crate) fn mutation_generation(&self) -> u64 {
        self.mutation_generation
    }

    pub(crate) fn can_amend_latest(&self, generation: u64) -> bool {
        self.mutation_generation == generation
            && self.redo_stack.is_empty()
            && self
                .undo_stack
                .last()
                .is_some_and(|entry| entry.host_transition.is_none())
    }

    /// Attach host-measured geometry to its originating edit, preserving its undo boundary.
    pub(crate) fn amend_latest(
        &mut self,
        generation: u64,
        redo: &Transaction,
        undo: &Transaction,
        redo_snapshot: DocumentSyncSnapshot,
    ) -> bool {
        if !self.can_amend_latest(generation) {
            return false;
        }
        let entry = self.undo_stack.last_mut().expect("checked history entry");
        for operation in redo.operations() {
            entry.redo.push(operation.clone());
        }
        let mut amended_undo = Transaction::new(entry.undo.label());
        for operation in undo.operations().iter().chain(entry.undo.operations()) {
            amended_undo.push(operation.clone());
        }
        entry.undo = amended_undo;
        entry.redo_snapshot = redo_snapshot;
        self.mutation_generation = NEXT_HISTORY_GENERATION.fetch_add(1, Ordering::Relaxed);
        true
    }

    pub(crate) fn reorient(
        &mut self,
        orientation: snow_draw_engine_document::CanvasOrientation,
    ) -> Result<(), ErrorCode> {
        for entry in self.undo_stack.iter_mut().chain(&mut self.redo_stack) {
            // Strip history refers to raster states owned by a different host.
            if entry
                .host_transition
                .as_ref()
                .is_some_and(|host| host.strip.is_some())
            {
                return Err(ErrorCode::Unsupported);
            }
            orientation.transaction(&mut entry.undo);
            orientation.transaction(&mut entry.redo);
        }
        Ok(())
    }

    pub(crate) fn normalize_angle_invariants(&mut self) -> Result<(), ErrorCode> {
        for entry in self.undo_stack.iter_mut().chain(self.redo_stack.iter_mut()) {
            entry.undo.normalize_angle_invariants()?;
            entry.redo.normalize_angle_invariants()?;
        }
        Ok(())
    }

    pub(crate) fn update_text_layouts(
        &mut self,
        update: &mut impl FnMut(&mut TextData) -> Result<(), ErrorCode>,
    ) -> Result<(), ErrorCode> {
        for entry in self.undo_stack.iter_mut().chain(self.redo_stack.iter_mut()) {
            entry.undo.update_text_layouts(update)?;
            entry.redo.update_text_layouts(update)?;
        }
        Ok(())
    }

    pub fn validate_session(&self, document: &DocumentModel) -> Result<(), ErrorCode> {
        const MAX_HISTORY_ENTRIES: usize = 100_000;
        if self.undo_stack.len().saturating_add(self.redo_stack.len()) > MAX_HISTORY_ENTRIES {
            return Err(ErrorCode::InvalidArgument);
        }
        let validate_entry = |entry: &HistoryEntry| {
            if entry.label.len() > 16_384
                || entry.undo.operations().len() > 1_000_000
                || entry.redo.operations().len() > 1_000_000
            {
                return Err(ErrorCode::InvalidArgument);
            }
            Ok(())
        };
        for entry in self.undo_stack.iter().chain(self.redo_stack.iter()) {
            validate_entry(entry)?;
        }

        let mut undo_document = document.clone();
        for entry in self.undo_stack.iter().rev() {
            let before_undo = undo_document.document().clone();
            undo_document.apply_history_transaction(&entry.undo)?;
            entry.undo_snapshot.validate_session(&undo_document)?;
            let mut round_trip = undo_document.clone();
            round_trip.apply_history_transaction(&entry.redo)?;
            entry.redo_snapshot.validate_session(&round_trip)?;
            if !round_trip.document().has_same_session_content(&before_undo) {
                return Err(ErrorCode::InvalidArgument);
            }
        }
        let mut redo_document = document.clone();
        for entry in self.redo_stack.iter().rev() {
            let before_redo = redo_document.document().clone();
            redo_document.apply_history_transaction(&entry.redo)?;
            entry.redo_snapshot.validate_session(&redo_document)?;
            let mut round_trip = redo_document.clone();
            round_trip.apply_history_transaction(&entry.undo)?;
            entry.undo_snapshot.validate_session(&round_trip)?;
            if !round_trip.document().has_same_session_content(&before_redo) {
                return Err(ErrorCode::InvalidArgument);
            }
        }
        Ok(())
    }
}

impl HistoryStore {
    pub(crate) fn break_angle_wheel_coalescing(&mut self) {
        self.last_angle_commit = None;
    }

    pub(crate) fn break_watermark_text_coalescing(&mut self) {
        self.last_watermark_text_commit = None;
    }

    pub(crate) fn canonicalize_angle_wheel_transaction(
        &self,
        transaction: &mut Transaction,
    ) -> HashSet<ElementId> {
        if transaction.label() != "adjust angle" {
            return HashSet::new();
        }
        let Some((_, at)) = &self.last_angle_commit else {
            return HashSet::new();
        };
        if at.elapsed() > Duration::from_millis(220) {
            return HashSet::new();
        }
        let Some(last) = self
            .undo_stack
            .last()
            .filter(|entry| entry.label == "adjust angle")
        else {
            return HashSet::new();
        };
        let (Some(original), Some(next)) = (angle_updates(&last.undo), angle_updates(transaction))
        else {
            return HashSet::new();
        };
        if original.len() != next.len() {
            return HashSet::new();
        }
        let original_ids: Vec<_> = original.iter().map(|(id, _)| *id).collect();
        if original_ids != next.iter().map(|(id, _)| *id).collect::<Vec<_>>() {
            return HashSet::new();
        }
        let replacements: HashMap<_, _> = original
            .iter()
            .zip(next)
            .filter_map(|((id, original), (_, next))| {
                let mut comparison = next.clone();
                comparison.x = original.x;
                comparison.y = original.y;
                comparison.width = original.width;
                comparison.height = original.height;
                comparison.points = original.points.clone();
                let close = original
                    .global_points()
                    .iter()
                    .zip(next.global_points())
                    .all(|(a, b)| (a.x - b.x).hypot(a.y - b.y) <= 1e-8);
                (close && comparison == **original).then_some((*id, (*original).clone()))
            })
            .collect();
        if replacements.is_empty() {
            return HashSet::new();
        }
        let mut normalized = Transaction::new(transaction.label());
        for operation in transaction.operations() {
            if let Operation::UpdateElementData {
                id,
                data: ElementData::Arrow(_),
            } = operation
                && let Some(arrow) = replacements.get(id)
            {
                normalized.update_arrow(*id, arrow.clone());
            } else {
                normalized.push(operation.clone());
            }
        }
        let label_ids: HashSet<_> = replacements
            .values()
            .filter_map(|arrow| arrow.text_element_id)
            .collect();
        for operation in last.undo.operations() {
            if let Operation::UpdateElementData {
                id,
                data: ElementData::Text(_),
            } = operation
                && label_ids.contains(id)
            {
                normalized.push(operation.clone());
            }
        }
        *transaction = normalized;
        label_ids
    }

    pub fn push_committed(
        &mut self,
        label: impl Into<String>,
        redo: Transaction,
        undo: Transaction,
        undo_snapshot: DocumentSyncSnapshot,
        redo_snapshot: DocumentSyncSnapshot,
    ) {
        self.mutation_generation = NEXT_HISTORY_GENERATION.fetch_add(1, Ordering::Relaxed);
        let label = label.into();
        let now = Instant::now();
        if label == "adjust angle"
            && let Some(key) = angle_wheel_key(&undo, &redo)
        {
            let coalesce = self
                .last_angle_commit
                .as_ref()
                .is_some_and(|(previous, at)| {
                    *previous == key && now.duration_since(*at) <= Duration::from_millis(220)
                })
                && self.undo_stack.last().is_some_and(|last| {
                    last.label == "adjust angle"
                        && angle_wheel_key(&last.undo, &last.redo).as_ref() == Some(&key)
                });
            if coalesce {
                if self
                    .undo_stack
                    .last()
                    .is_some_and(|last| angle_updates_equal(&last.undo, &redo))
                {
                    self.undo_stack.pop();
                    self.last_angle_commit = None;
                } else if let Some(last) = self.undo_stack.last_mut() {
                    last.redo = redo;
                    last.redo_snapshot = redo_snapshot;
                    self.last_angle_commit = Some((key, now));
                }
                self.redo_stack.clear();
                return;
            }
            self.last_angle_commit = Some((key, now));
        } else {
            self.last_angle_commit = None;
        }
        if watermark_text_only_change(&undo, &redo) {
            let can_coalesce = self
                .last_watermark_text_commit
                .is_some_and(|at| now.duration_since(at) <= Duration::from_millis(220))
                && self.undo_stack.last().is_some_and(|last| {
                    watermark_text_only_change(&last.undo, &last.redo)
                        && watermark_config(&last.redo) == watermark_config(&undo)
                });
            if can_coalesce {
                if self
                    .undo_stack
                    .last()
                    .is_some_and(|last| watermark_config(&last.undo) == watermark_config(&redo))
                {
                    self.undo_stack.pop();
                    self.last_watermark_text_commit = None;
                } else if let Some(last) = self.undo_stack.last_mut() {
                    last.label = label;
                    last.redo = redo;
                    last.redo_snapshot = redo_snapshot;
                    self.last_watermark_text_commit = Some(now);
                }
                self.redo_stack.clear();
                return;
            }
            self.last_watermark_text_commit = Some(now);
        } else {
            self.last_watermark_text_commit = None;
        }
        if spotlight_opacity_change(&undo, &redo) {
            let can_coalesce = self
                .last_spotlight_commit
                .is_some_and(|at| now.duration_since(at) <= Duration::from_millis(220));
            if can_coalesce {
                if self
                    .undo_stack
                    .last()
                    .is_some_and(|last| spotlight_config(&last.undo) == spotlight_config(&redo))
                {
                    self.undo_stack.pop();
                    self.last_spotlight_commit = None;
                } else if let Some(last) = self.undo_stack.last_mut() {
                    last.label = label;
                    last.redo = redo;
                    last.redo_snapshot = redo_snapshot;
                    self.last_spotlight_commit = Some(now);
                }
                self.redo_stack.clear();
                return;
            }
            self.last_spotlight_commit = Some(now);
        } else {
            self.last_spotlight_commit = None;
        }
        if let Some(key) = filter_coalesce_key(&undo, &redo) {
            let can_coalesce = self
                .last_filter_commit
                .as_ref()
                .is_some_and(|(last_key, at)| {
                    *last_key == key && now.duration_since(*at) <= Duration::from_millis(220)
                });
            if can_coalesce {
                if self
                    .undo_stack
                    .last()
                    .is_some_and(|last| filter_update_data_equal(&last.undo, &redo))
                {
                    self.undo_stack.pop();
                    self.last_filter_commit = None;
                } else if let Some(last) = self.undo_stack.last_mut() {
                    last.label = label;
                    last.redo = redo;
                    last.redo_snapshot = redo_snapshot;
                    self.last_filter_commit = Some((key, now));
                }
                self.redo_stack.clear();
                return;
            }
            self.last_filter_commit = Some((key, now));
        } else {
            self.last_filter_commit = None;
        }
        if let Some(key) = serial_number_step_coalesce_key(&undo, &redo) {
            let last_key_matches = self
                .undo_stack
                .last()
                .filter(|entry| entry.host_transition.is_none())
                .and_then(|last| serial_number_step_coalesce_key(&last.undo, &last.redo))
                .is_some_and(|last_key| last_key == key);
            if last_key_matches {
                if self
                    .undo_stack
                    .last()
                    .is_some_and(|last| serial_number_update_data_equal(&last.undo, &redo))
                {
                    self.undo_stack.pop();
                } else if let Some(last) = self.undo_stack.last_mut() {
                    last.label = label;
                    last.redo = redo;
                    last.redo_snapshot = redo_snapshot;
                }
                self.redo_stack.clear();
                return;
            }
        }

        self.undo_stack.push(HistoryEntry {
            label,
            undo,
            redo,
            undo_snapshot,
            redo_snapshot,
            host_transition: None,
        });
        self.redo_stack.clear();
    }

    pub fn can_undo(&self) -> bool {
        !self.undo_stack.is_empty()
    }

    pub fn can_redo(&self) -> bool {
        !self.redo_stack.is_empty()
    }

    pub fn undo(
        &mut self,
        model: &mut DocumentModel,
    ) -> Result<Option<HistoryApplyResult>, ErrorCode> {
        self.travel(model, false, None)
    }

    pub fn redo(
        &mut self,
        model: &mut DocumentModel,
    ) -> Result<Option<HistoryApplyResult>, ErrorCode> {
        self.travel(model, true, None)
    }

    fn break_coalescing(&mut self) {
        self.last_watermark_text_commit = None;
        self.last_spotlight_commit = None;
        self.last_filter_commit = None;
        self.last_angle_commit = None;
    }

    pub(crate) fn travel(
        &mut self,
        model: &mut DocumentModel,
        redo: bool,
        prepared_host_state: Option<u64>,
    ) -> Result<Option<HistoryApplyResult>, ErrorCode> {
        let stack = if redo {
            &self.redo_stack
        } else {
            &self.undo_stack
        };
        let required_state = stack
            .last()
            .and_then(|entry| entry.host_transition.as_ref())
            .filter(|transition| transition.strip.is_some())
            .map(|transition| transition.destination(redo));
        if required_state != prepared_host_state {
            return Err(ErrorCode::InvalidState);
        }
        if stack.is_empty() {
            return Ok(None);
        }

        self.break_coalescing();
        let (from, to) = if redo {
            (&mut self.redo_stack, &mut self.undo_stack)
        } else {
            (&mut self.undo_stack, &mut self.redo_stack)
        };
        // Keep the entry on its stack until the complete operation succeeds.
        let entry = from.last_mut().expect("checked history entry");
        let (changes, serial_population_changed) = if let Some(host) = &mut entry.host_transition {
            if let Some(strip) = &mut host.strip {
                let applied = model.apply_host_strip_transaction(strip)?;
                *strip = applied.inverse;
                (applied.changes, false)
            } else {
                (DocumentDelta::default(), false)
            }
        } else {
            let applied =
                model.apply_history_transaction(if redo { &entry.redo } else { &entry.undo })?;
            let serials_changed = serial_number_population_changed(model, &applied);
            (applied.changes, serials_changed)
        };
        let entry = from.pop().expect("applied history entry");
        let restore_selection = entry.label == "duplicate selection";
        let snapshot = if redo {
            &entry.redo_snapshot
        } else {
            &entry.undo_snapshot
        }
        .clone();
        if let Some(transition) = &entry.host_transition {
            self.host_state = transition.destination(redo);
        }
        to.push(entry);
        self.mutation_generation = NEXT_HISTORY_GENERATION.fetch_add(1, Ordering::Relaxed);
        Ok(Some(HistoryApplyResult {
            restore_selection,
            changes,
            serial_population_changed,
            snapshot,
        }))
    }
}

fn serial_number_population_changed(model: &DocumentModel, result: &ApplyResult) -> bool {
    use snow_draw_engine_document::{ElementData, Operation};

    // History of edits to existing badges must not turn their values into
    // creation counters. The inverse retains removed data and identifies
    // inserted/restored badges even when the transaction also updates them.
    result
        .inverse
        .operations()
        .iter()
        .any(|operation| match operation {
            Operation::RestoreElement { element, .. } => {
                matches!(element.data, ElementData::SerialNumber(_))
            }
            Operation::RemoveElement { id } => model.serial_number(*id).is_ok(),
            _ => false,
        })
}

fn angle_updates(
    transaction: &Transaction,
) -> Option<Vec<(ElementId, &snow_draw_engine_document::ArrowData)>> {
    let mut arrows = Vec::new();
    let mut texts = Vec::new();
    for operation in transaction.operations() {
        match operation {
            Operation::UpdateElementData {
                id,
                data: ElementData::Arrow(arrow),
            } if arrow.is_angle() => arrows.push((*id, arrow)),
            Operation::UpdateElementData {
                id,
                data: ElementData::Text(_),
            } => texts.push(*id),
            _ => return None,
        }
    }
    let label_ids: HashSet<_> = arrows
        .iter()
        .filter_map(|(_, arrow)| arrow.text_element_id)
        .collect();
    if arrows.is_empty() || texts.iter().any(|id| !label_ids.contains(id)) {
        return None;
    }
    arrows.sort_by_key(|(id, _)| (id.index, id.generation));
    Some(arrows)
}
fn angle_wheel_key(undo: &Transaction, redo: &Transaction) -> Option<Vec<ElementId>> {
    let undo = angle_updates(undo)?;
    let redo = angle_updates(redo)?;
    let ids: Vec<_> = undo.iter().map(|(id, _)| *id).collect();
    (ids == redo.iter().map(|(id, _)| *id).collect::<Vec<_>>()).then_some(ids)
}
fn angle_updates_equal(left: &Transaction, right: &Transaction) -> bool {
    let (Some(left), Some(right)) = (angle_updates(left), angle_updates(right)) else {
        return false;
    };
    left.len() == right.len()
        && left.iter().zip(right).all(|((id, a), (other, b))| {
            id == &other
                && a.angle == b.angle
                && a.stroke == b.stroke
                && a.stroke_width == b.stroke_width
                && a.opacity == b.opacity
                && a.rotation == b.rotation
                && a.global_points()
                    .iter()
                    .zip(b.global_points())
                    .all(|(a, b)| (a.x - b.x).hypot(a.y - b.y) <= 1e-8)
        })
}

#[derive(Clone, Debug, PartialEq, Eq)]
struct FilterCoalesceKey {
    ids: Vec<ElementId>,
    property: u8,
}

fn filter_updates(transaction: &Transaction) -> Option<Vec<(ElementId, FilterData)>> {
    if transaction.is_empty() {
        return None;
    }
    transaction
        .operations()
        .iter()
        .map(|operation| match operation {
            Operation::UpdateElementData {
                id,
                data: ElementData::Filter(filter),
            } => Some((*id, *filter)),
            _ => None,
        })
        .collect()
}

fn filter_coalesce_key(undo: &Transaction, redo: &Transaction) -> Option<FilterCoalesceKey> {
    let updates_auto_fill = redo.operations().iter().any(|op| match op {
        Operation::UpdateElementData {
            data: ElementData::Filter(fill),
            ..
        } => fill.auto_region_id.is_some(),
        _ => false,
    });
    if updates_auto_fill {
        return None;
    }
    let mut old_updates = filter_updates(undo)?;
    let mut new_updates = filter_updates(redo)?;
    if old_updates.len() != new_updates.len() {
        return None;
    }
    old_updates.sort_by_key(|(id, _)| *id);
    new_updates.sort_by_key(|(id, _)| *id);
    let mut ids = Vec::with_capacity(old_updates.len());
    let mut common_property = None;
    for ((old_id, old), (new_id, new)) in old_updates.iter().zip(new_updates.iter()) {
        if old_id != new_id {
            return None;
        }
        let property = filter_single_changed_property(old, new)?;
        if common_property.is_some_and(|current| current != property) {
            return None;
        }
        common_property = Some(property);
        ids.push(*old_id);
    }
    Some(FilterCoalesceKey {
        ids,
        property: common_property?,
    })
}

fn filter_single_changed_property(old: &FilterData, new: &FilterData) -> Option<u8> {
    if old == new {
        return None;
    }
    let mut normalized = *old;
    normalized.filter_type = new.filter_type;
    if normalized == *new {
        return Some(0);
    }
    normalized = *old;
    normalized.strength = new.strength;
    if normalized == *new {
        return Some(1);
    }
    normalized = *old;
    normalized.opacity = new.opacity;
    (normalized == *new).then_some(2)
}

fn filter_update_data_equal(lhs: &Transaction, rhs: &Transaction) -> bool {
    let Some(mut lhs_updates) = filter_updates(lhs) else {
        return false;
    };
    let Some(mut rhs_updates) = filter_updates(rhs) else {
        return false;
    };
    lhs_updates.sort_by_key(|(id, _)| *id);
    rhs_updates.sort_by_key(|(id, _)| *id);
    lhs_updates == rhs_updates
}

fn watermark_config(transaction: &Transaction) -> Option<&WatermarkConfig> {
    match transaction.operations() {
        [Operation::UpdateWatermark { config }] => Some(config),
        _ => None,
    }
}

fn watermark_text_only_change(undo: &Transaction, redo: &Transaction) -> bool {
    let (Some(old), Some(new)) = (watermark_config(undo), watermark_config(redo)) else {
        return false;
    };
    old.text != new.text
        && old.mirrored == new.mirrored
        && old.canvas_axes == new.canvas_axes
        && old.color == new.color
        && old.template_value == new.template_value
        && old.template_application_time == new.template_application_time
        && old.font_size == new.font_size
        && old.font_family == new.font_family
        && old.angle == new.angle
        && old.gap == new.gap
        && old.opacity == new.opacity
        && old.bold == new.bold
        && old.italic == new.italic
        && old.horizontal_align == new.horizontal_align
}

fn spotlight_config(transaction: &Transaction) -> Option<&SpotlightConfig> {
    match transaction.operations() {
        [Operation::UpdateSpotlight { config }] => Some(config),
        _ => None,
    }
}

fn spotlight_opacity_change(undo: &Transaction, redo: &Transaction) -> bool {
    let Some(old) = spotlight_config(undo) else {
        return false;
    };
    let Some(new) = spotlight_config(redo) else {
        return false;
    };
    old.color == new.color && old.opacity != new.opacity
}

fn serial_number_step_coalesce_key(
    undo: &Transaction,
    redo: &Transaction,
) -> Option<Vec<ElementId>> {
    let mut old_updates = serial_number_updates(undo)?;
    let mut new_updates = serial_number_updates(redo)?;
    if old_updates.len() != new_updates.len() {
        return None;
    }

    old_updates.sort_by_key(|(id, _)| *id);
    new_updates.sort_by_key(|(id, _)| *id);
    let mut ids = Vec::with_capacity(old_updates.len());
    for ((old_id, old_serial), (new_id, new_serial)) in old_updates.iter().zip(new_updates.iter()) {
        if old_id != new_id || !serial_number_step_only_changed(old_serial, new_serial) {
            return None;
        }
        ids.push(*old_id);
    }
    Some(ids)
}

fn serial_number_updates(transaction: &Transaction) -> Option<Vec<(ElementId, SerialNumberData)>> {
    if transaction.is_empty() {
        return None;
    }

    transaction
        .operations()
        .iter()
        .map(|operation| match operation {
            Operation::UpdateElementData {
                id,
                data: ElementData::SerialNumber(serial),
            } => Some((*id, serial.clone())),
            _ => None,
        })
        .collect()
}

fn serial_number_update_data_equal(lhs: &Transaction, rhs: &Transaction) -> bool {
    let Some(mut lhs_updates) = serial_number_updates(lhs) else {
        return false;
    };
    let Some(mut rhs_updates) = serial_number_updates(rhs) else {
        return false;
    };
    lhs_updates.sort_by_key(|(id, _)| *id);
    rhs_updates.sort_by_key(|(id, _)| *id);
    lhs_updates == rhs_updates
}

fn serial_number_step_only_changed(old: &SerialNumberData, new: &SerialNumberData) -> bool {
    let mut normalized = old.clone();
    normalized.number = new.number;
    normalized.diameter = new.diameter;
    normalized == *new
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_draw_engine_core::{ColorRgba8, EngineConfig};
    use snow_draw_engine_editor::Editor;
    use snow_draw_engine_model::DocumentModel;

    fn id(index: u32) -> ElementId {
        ElementId {
            index,
            generation: 0,
        }
    }

    fn serial(number: i64) -> SerialNumberData {
        SerialNumberData {
            number,
            diameter: 21.0 + number as f64,
            ..SerialNumberData::default()
        }
    }

    fn serial_step_transaction(id: ElementId, number: i64) -> Transaction {
        let mut transaction = Transaction::new("serial step");
        transaction.update_serial_number(id, serial(number));
        transaction
    }

    fn serial_color_transaction(id: ElementId, number: i64, color: ColorRgba8) -> Transaction {
        let mut updated = serial(number);
        updated.color = color;
        let mut transaction = Transaction::new("serial color");
        transaction.update_serial_number(id, updated);
        transaction
    }

    fn snapshot() -> DocumentSyncSnapshot {
        let document = DocumentModel::new();
        Editor::new(EngineConfig::default())
            .unwrap()
            .capture_document_sync_snapshot(&document)
    }

    fn watermark_text_transaction(text: &str) -> Transaction {
        let mut transaction = Transaction::new("Update watermark");
        transaction.update_watermark(WatermarkConfig {
            text: text.to_owned(),
            ..WatermarkConfig::default()
        });
        transaction
    }

    fn filter_strength_transaction(filter_id: ElementId, strength: f64) -> Transaction {
        let mut transaction = Transaction::new("Update filter style");
        transaction.update_filter(
            filter_id,
            FilterData {
                strength,
                ..FilterData::default()
            },
        );
        transaction
    }

    fn spotlight_transaction(opacity: f64, color: ColorRgba8) -> Transaction {
        let mut transaction = Transaction::new("Update spotlight");
        transaction.update_spotlight(SpotlightConfig { color, opacity });
        transaction
    }

    fn watermark_font_size_transaction(font_size: f64) -> Transaction {
        let mut transaction = Transaction::new("Update watermark");
        transaction.update_watermark(WatermarkConfig {
            font_size,
            ..WatermarkConfig::default()
        });
        transaction
    }

    #[test]
    fn rapid_spotlight_opacity_commits_coalesce_but_color_changes_do_not() {
        let black = ColorRgba8 {
            r: 0,
            g: 0,
            b: 0,
            a: 255,
        };
        let red = ColorRgba8 {
            r: 255,
            g: 0,
            b: 0,
            a: 255,
        };
        let mut history = HistoryStore::default();
        history.push_committed(
            "Update spotlight",
            spotlight_transaction(0.7, black),
            spotlight_transaction(0.64, black),
            snapshot(),
            snapshot(),
        );
        history.push_committed(
            "Update spotlight",
            spotlight_transaction(0.8, black),
            spotlight_transaction(0.7, black),
            snapshot(),
            snapshot(),
        );
        assert_eq!(history.undo_stack.len(), 1);
        assert_eq!(
            history.undo_stack[0].undo,
            spotlight_transaction(0.64, black)
        );
        assert_eq!(
            history.undo_stack[0].redo,
            spotlight_transaction(0.8, black)
        );

        history.push_committed(
            "Update spotlight",
            spotlight_transaction(0.8, red),
            spotlight_transaction(0.8, black),
            snapshot(),
            snapshot(),
        );
        assert_eq!(history.undo_stack.len(), 2);
    }

    #[test]
    fn rapid_filter_strength_commits_coalesce_to_latest_redo() {
        let filter_id = id(8);
        let mut history = HistoryStore::default();
        history.push_committed(
            "Update filter style",
            filter_strength_transaction(filter_id, 0.6),
            filter_strength_transaction(filter_id, 0.5),
            snapshot(),
            snapshot(),
        );
        history.push_committed(
            "Update filter style",
            filter_strength_transaction(filter_id, 0.9),
            filter_strength_transaction(filter_id, 0.6),
            snapshot(),
            snapshot(),
        );

        assert_eq!(history.undo_stack.len(), 1);
        assert_eq!(
            history.undo_stack[0].undo,
            filter_strength_transaction(filter_id, 0.5)
        );
        assert_eq!(
            history.undo_stack[0].redo,
            filter_strength_transaction(filter_id, 0.9)
        );
    }

    #[test]
    fn rapid_watermark_text_commits_coalesce_to_latest_redo() {
        let mut history = HistoryStore::default();
        history.push_committed(
            "Update watermark",
            watermark_text_transaction("DR"),
            watermark_text_transaction(""),
            snapshot(),
            snapshot(),
        );
        history.push_committed(
            "Update watermark",
            watermark_text_transaction("DRAFT"),
            watermark_text_transaction("DR"),
            snapshot(),
            snapshot(),
        );
        assert_eq!(history.undo_stack.len(), 1);
        assert_eq!(history.undo_stack[0].undo, watermark_text_transaction(""));
        assert_eq!(
            history.undo_stack[0].redo,
            watermark_text_transaction("DRAFT")
        );
    }

    #[test]
    fn watermark_non_text_commits_remain_separate_history_entries() {
        let mut history = HistoryStore::default();
        history.push_committed(
            "Update watermark",
            watermark_font_size_transaction(18.0),
            watermark_font_size_transaction(16.0),
            snapshot(),
            snapshot(),
        );
        history.push_committed(
            "Update watermark",
            watermark_font_size_transaction(20.0),
            watermark_font_size_transaction(18.0),
            snapshot(),
            snapshot(),
        );

        assert_eq!(history.undo_stack.len(), 2);
        assert_eq!(
            history.undo_stack[0].redo,
            watermark_font_size_transaction(18.0)
        );
        assert_eq!(
            history.undo_stack[1].redo,
            watermark_font_size_transaction(20.0)
        );
    }

    #[test]
    fn serial_number_steps_for_same_ids_coalesce_to_latest_redo() {
        let serial_id = id(1);
        let mut history = HistoryStore::default();

        history.push_committed(
            "increase serial number",
            serial_step_transaction(serial_id, 2),
            serial_step_transaction(serial_id, 1),
            snapshot(),
            snapshot(),
        );
        history.push_committed(
            "increase serial number",
            serial_step_transaction(serial_id, 3),
            serial_step_transaction(serial_id, 2),
            snapshot(),
            snapshot(),
        );

        assert_eq!(history.undo_stack.len(), 1);
        assert_eq!(
            history.undo_stack[0].undo,
            serial_step_transaction(serial_id, 1)
        );
        assert_eq!(
            history.undo_stack[0].redo,
            serial_step_transaction(serial_id, 3)
        );
        assert!(history.redo_stack.is_empty());
    }

    #[test]
    fn serial_number_step_back_to_original_removes_coalesced_entry() {
        let serial_id = id(1);
        let mut history = HistoryStore::default();

        history.push_committed(
            "increase serial number",
            serial_step_transaction(serial_id, 2),
            serial_step_transaction(serial_id, 1),
            snapshot(),
            snapshot(),
        );
        history.push_committed(
            "decrease serial number",
            serial_step_transaction(serial_id, 1),
            serial_step_transaction(serial_id, 2),
            snapshot(),
            snapshot(),
        );

        assert!(history.undo_stack.is_empty());
        assert!(history.redo_stack.is_empty());
    }

    #[test]
    fn serial_number_steps_for_same_multi_selection_coalesce() {
        let first_id = id(1);
        let second_id = id(2);
        let mut first_redo = Transaction::new("serial step");
        first_redo.update_serial_number(first_id, serial(2));
        first_redo.update_serial_number(second_id, serial(6));
        let mut first_undo = Transaction::new("serial step");
        first_undo.update_serial_number(first_id, serial(1));
        first_undo.update_serial_number(second_id, serial(5));
        let mut second_redo = Transaction::new("serial step");
        second_redo.update_serial_number(second_id, serial(7));
        second_redo.update_serial_number(first_id, serial(3));
        let mut second_undo = Transaction::new("serial step");
        second_undo.update_serial_number(second_id, serial(6));
        second_undo.update_serial_number(first_id, serial(2));

        let mut history = HistoryStore::default();
        history.push_committed(
            "increase serial number",
            first_redo,
            first_undo.clone(),
            snapshot(),
            snapshot(),
        );
        history.push_committed(
            "increase serial number",
            second_redo.clone(),
            second_undo,
            snapshot(),
            snapshot(),
        );

        assert_eq!(history.undo_stack.len(), 1);
        assert_eq!(history.undo_stack[0].undo, first_undo);
        assert_eq!(history.undo_stack[0].redo, second_redo);
    }

    #[test]
    fn serial_number_non_step_style_update_does_not_coalesce() {
        let serial_id = id(1);
        let mut history = HistoryStore::default();

        history.push_committed(
            "increase serial number",
            serial_step_transaction(serial_id, 2),
            serial_step_transaction(serial_id, 1),
            snapshot(),
            snapshot(),
        );
        history.push_committed(
            "update serial number style",
            serial_color_transaction(
                serial_id,
                2,
                ColorRgba8 {
                    r: 255,
                    g: 0,
                    b: 0,
                    a: 255,
                },
            ),
            serial_step_transaction(serial_id, 2),
            snapshot(),
            snapshot(),
        );

        assert_eq!(history.undo_stack.len(), 2);
        assert!(history.redo_stack.is_empty());
    }
}

#[cfg(test)]
mod host_history_tests {
    use super::*;

    #[test]
    fn host_history_states_include_only_reachable_branch_tokens() {
        let mut history = HistoryStore::default();
        let mut model = DocumentModel::default();
        let snapshot =
            snow_draw_engine_editor::Editor::new(snow_draw_engine_core::EngineConfig::default())
                .unwrap()
                .capture_document_sync_snapshot(&model);
        assert_eq!(history.host_history_states(true), [0]);
        history.push_host_state(40, snapshot.clone());
        history.push_host_state(10, snapshot.clone());
        assert_eq!(history.host_history_states(true), [0, 10, 40]);
        history.undo(&mut model).unwrap();
        assert_eq!(history.host_history_states(true), [0, 10, 40]);
        assert_eq!(history.host_history_states(false), [0, 40]);
        assert!(history.can_redo());
        history.push_host_state(30, snapshot);
        assert_eq!(history.host_history_states(true), [0, 30, 40]);
        assert!(!history.can_redo());
        history.undo(&mut model).unwrap();
        history.undo(&mut model).unwrap();
        assert_eq!(history.host_history_states(true), [0, 30, 40]);
        assert_eq!(history.host_history_states(false), [0]);
        let restored: HistoryStore =
            serde_json::from_value(serde_json::to_value(&history).unwrap()).unwrap();
        assert_eq!(restored.host_history_states(true), [0]);
    }

    #[test]
    fn host_history_generations_do_not_repeat_after_replacing_history() {
        let mut history = HistoryStore::default();
        let model = DocumentModel::default();
        let snapshot =
            snow_draw_engine_editor::Editor::new(snow_draw_engine_core::EngineConfig::default())
                .unwrap()
                .capture_document_sync_snapshot(&model);
        history.push_host_state(1, snapshot.clone());
        let previous = history.mutation_generation();
        history = HistoryStore::default();
        history.push_host_state(1, snapshot);
        assert_ne!(history.mutation_generation(), previous);
    }

    #[test]
    fn host_history_is_ordered_reversible_and_runtime_only() {
        let mut history = HistoryStore::default();
        let mut model = DocumentModel::default();
        let snapshot =
            snow_draw_engine_editor::Editor::new(snow_draw_engine_core::EngineConfig::default())
                .unwrap()
                .capture_document_sync_snapshot(&model);
        history.push_host_state(1, snapshot.clone());
        let mut drawing = Transaction::new("drawing");
        drawing.update_watermark(WatermarkConfig {
            text: "test".into(),
            ..Default::default()
        });
        let inverse = model.apply_transaction(drawing.clone()).unwrap().inverse;
        history.push_committed(
            "drawing",
            drawing,
            inverse,
            snapshot.clone(),
            snapshot.clone(),
        );
        history.push_host_state(2, snapshot.clone());
        assert_eq!(history.next_host_state(false), 1);
        history.undo(&mut model).unwrap();
        assert_eq!(history.host_state(), 1);
        assert_eq!(history.next_host_state(false), 1);
        history.undo(&mut model).unwrap();
        assert_eq!(history.host_state(), 1);
        history.undo(&mut model).unwrap();
        assert_eq!(history.host_state(), 0);
        assert_eq!(history.next_host_state(true), 1);
        history.redo(&mut model).unwrap();
        history.redo(&mut model).unwrap();
        history.redo(&mut model).unwrap();
        assert_eq!(history.host_state(), 2);
        let json = serde_json::to_value(&history).unwrap();
        assert_eq!(json["undoStack"].as_array().unwrap().len(), 1);
        assert!(json.get("hostState").is_none());
        let restored: HistoryStore = serde_json::from_value(json).unwrap();
        assert_eq!(restored.host_state(), 0);
        assert_eq!(restored.undo_stack.len(), 1);
        history.undo(&mut model).unwrap();
        history.push_host_state(3, snapshot);
        assert!(!history.can_redo());
        assert_eq!(history.next_host_state(false), 1);
        assert!(history.last_filter_commit.is_none());
        assert!(history.last_angle_commit.is_none());
    }
}
