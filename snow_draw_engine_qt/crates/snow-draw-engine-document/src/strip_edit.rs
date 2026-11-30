use std::collections::{HashMap, HashSet};

use snow_draw_engine_core::{DrawRect, ErrorCode, Point};

use crate::{
    AutoFilterRegionRecord, CanvasFilterType, Document, DocumentDelta, ElementData, ElementId,
    FilterData, Operation, Transaction,
};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImageStripAxis {
    Rows,
    Columns,
}

/// All distances and bounds are in canvas coordinates. Positive offsets insert
/// pixels and negative offsets remove them.
#[derive(Clone, Copy, Debug)]
pub struct ImageStripEdit {
    pub axis: ImageStripAxis,
    pub dividing_line: f64,
    pub offset: f64,
    pub image_bounds_after: DrawRect,
}

/// Only document-generated geometry edits and their inverses may move locked layers.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct ImageStripTransaction(pub(crate) Transaction);

impl ImageStripTransaction {
    pub fn changes_regions(&self) -> bool {
        self.0
            .operations()
            .iter()
            .any(|op| matches!(op, Operation::UpdateAutoFilterRegions { .. }))
    }
}

pub struct AppliedImageStrip {
    pub changes: DocumentDelta,
    pub inverse: ImageStripTransaction,
}

impl ImageStripAxis {
    fn coordinate(self, point: Point<f64>) -> f64 {
        match self {
            Self::Rows => point.y,
            Self::Columns => point.x,
        }
    }

    fn interval(self, bounds: DrawRect) -> (f64, f64) {
        match self {
            Self::Rows => (bounds.min_y, bounds.max_y),
            Self::Columns => (bounds.min_x, bounds.max_x),
        }
    }

    fn offset(self, amount: f64) -> Point<f64> {
        match self {
            Self::Rows => Point::new(0.0, amount),
            Self::Columns => Point::new(amount, 0.0),
        }
    }
}

impl ImageStripEdit {
    fn image_bounds_before(self) -> DrawRect {
        let mut bounds = self.image_bounds_after;
        match self.axis {
            ImageStripAxis::Rows => bounds.max_y -= self.offset,
            ImageStripAxis::Columns => bounds.max_x -= self.offset,
        }
        bounds
    }

    fn validate(self) -> Result<(), ErrorCode> {
        let before = self.image_bounds_before();
        let after = self.image_bounds_after;
        let valid_bounds = |rect: DrawRect| {
            [rect.min_x, rect.min_y, rect.max_x, rect.max_y]
                .into_iter()
                .all(f64::is_finite)
                && rect.width().is_finite()
                && rect.height().is_finite()
                && rect.width() > 0.0
                && rect.height() > 0.0
        };
        if !self.dividing_line.is_finite()
            || !self.offset.is_finite()
            || self.offset == 0.0
            || !valid_bounds(before)
            || !valid_bounds(after)
        {
            return Err(ErrorCode::InvalidArgument);
        }
        let (start, end) = self.axis.interval(before);
        let (_, after_end) = self.axis.interval(after);
        // Reconstructing the original edge from scaled pixel distances can lose a few ulps.
        let tolerance = 4.0
            * f64::EPSILON
            * start
                .abs()
                .max(end.abs())
                .max(after_end.abs())
                .max(self.offset.abs());
        if self.dividing_line < start || self.dividing_line - end.min(after_end) > tolerance {
            return Err(ErrorCode::InvalidArgument);
        }
        Ok(())
    }

    fn intersects_strip(self, bounds: DrawRect) -> bool {
        // Strip edits leave the perpendicular image bounds unchanged.
        let image = self.image_bounds_after;
        let overlaps_across_strip = match self.axis {
            ImageStripAxis::Rows => bounds.max_x > image.min_x && bounds.min_x < image.max_x,
            ImageStripAxis::Columns => bounds.max_y > image.min_y && bounds.min_y < image.max_y,
        };
        let (low, high) = self.axis.interval(bounds);
        overlaps_across_strip
            && high > self.dividing_line
            && low < self.dividing_line - self.offset.min(0.0)
    }

    fn remap_filter(self, filter: &FilterData) -> Result<FilterData, ErrorCode> {
        let mut next = *filter;
        let bounds = crate::filter_bounds(filter);
        if !self.intersects_strip(bounds) {
            if self.axis.coordinate(filter.center) > self.dividing_line {
                let delta = self.axis.offset(self.offset);
                next.center.x += delta.x;
                next.center.y += delta.y;
            }
            return Ok(next);
        }
        // A rotated mask straddling the seam cannot be represented by one rotated rectangle.
        if filter.rotation != 0.0 {
            return Err(ErrorCode::Unsupported);
        }
        let (low, high) = self.axis.interval(bounds);
        let seam = self.dividing_line;
        let surviving = seam - self.offset.min(0.0);
        // Keep wholly cropped annotations with their Auto Filter bindings. A restoration
        // mask must collapse at the seam: translating it would reveal unrelated source pixels.
        let (start, end) = if low >= seam
            && high <= surviving
            && filter.filter_type != CanvasFilterType::RestoreBackground
        {
            (low + self.offset, high + self.offset)
        } else {
            (low.min(seam), (high + self.offset).max(seam))
        };
        match self.axis {
            ImageStripAxis::Rows => {
                next.center.y = start + (end - start) / 2.0;
                next.height = end - start;
            }
            ImageStripAxis::Columns => {
                next.center.x = start + (end - start) / 2.0;
                next.width = end - start;
            }
        }
        Ok(next)
    }

    fn remap_unfilled_region(self, region: DrawRect) -> Option<DrawRect> {
        let before = self.image_bounds_before();
        let min = Point::new(
            region.min_x.max(before.min_x),
            region.min_y.max(before.min_y),
        );
        let max = Point::new(
            region.max_x.min(before.max_x),
            region.max_y.min(before.max_y),
        );
        if max.x <= min.x || max.y <= min.y {
            return None;
        }
        let bounds = DrawRect::new(min.x, min.y, max.x, max.y);
        if self.axis.coordinate(max) <= self.dividing_line {
            return Some(bounds);
        }
        let surviving_edge = self.dividing_line - self.offset.min(0.0);
        (self.axis.coordinate(min) >= surviving_edge)
            .then(|| bounds.translate(self.axis.offset(self.offset)))
    }
}

impl Document {
    pub fn host_strip_transaction(
        &self,
        edit: ImageStripEdit,
    ) -> Result<ImageStripTransaction, ErrorCode> {
        edit.validate()?;
        let mut transaction = Transaction::new("image strip edit");
        let mut filled_regions = HashMap::new();
        let mut resized_filters = HashSet::new();
        let mut moving = HashSet::new();
        let mut label_owners: HashMap<ElementId, Option<ElementId>> = HashMap::new();
        let mut derived_labels = HashSet::new();
        for &id in self.paint_order() {
            let element = self.element(id)?;
            let (center, label) = match &element.data {
                ElementData::Rectangle(rect) => (rect.center, rect.text_element_id),
                ElementData::SpeechBubble(bubble) => (bubble.body.center, bubble.text_element_id),
                ElementData::Magnifier(lens) => (lens.source_center, None),
                ElementData::Filter(filter) => {
                    let next = edit.remap_filter(filter)?;
                    if let Some(region) = next.auto_region_id {
                        filled_regions.insert(
                            region,
                            DrawRect::from_center(next.center, next.width, next.height),
                        );
                    }
                    if next != *filter {
                        transaction.update_filter(id, next);
                    }
                    if next.width != filter.width || next.height != filter.height {
                        resized_filters.insert(id);
                    }
                    (filter.center, None)
                }
                ElementData::Arrow(arrow) => {
                    (element.data.state_rect().center(), arrow.text_element_id)
                }
                ElementData::Text(text) => (text.center, None),
                ElementData::SerialNumber(serial) => (serial.center, serial.text_element_id),
                ElementData::PenFilter(filter)
                    if edit.intersects_strip(crate::pen_filter_bounds(filter)) =>
                {
                    return Err(ErrorCode::Unsupported);
                }
                ElementData::PenFilter(_) | ElementData::FreeDraw(_) => {
                    (element.data.state_rect().center(), None)
                }
            };
            if edit.axis.coordinate(center) > edit.dividing_line {
                moving.insert(element.id);
            }
            if let Some(label) = label
                && self.text(label).is_ok()
            {
                label_owners
                    .entry(label)
                    .and_modify(|owner| *owner = None)
                    .or_insert(Some(element.id));
                if matches!(
                    element.data,
                    ElementData::Arrow(_) | ElementData::SpeechBubble(_)
                ) {
                    derived_labels.insert(label);
                }
            }
        }
        for (label, owner) in label_owners {
            if let Some(owner) = owner {
                if moving.contains(&owner) {
                    moving.insert(label);
                } else {
                    moving.remove(&label);
                }
            }
        }

        let delta = edit.axis.offset(edit.offset);
        for &id in self.paint_order() {
            let element = self.element(id)?;
            let moves = moving.contains(&id);
            let shift = |p: Point<f64>| Point::new(p.x + delta.x, p.y + delta.y);
            match &element.data {
                ElementData::Arrow(arrow) => {
                    // Endpoint bindings are target-local. A resized mask or a target moving
                    // independently can no longer keep the same attachment coordinates.
                    let detach = |target| {
                        resized_filters.contains(&target) || moving.contains(&target) != moves
                    };
                    let start = arrow
                        .start_binding
                        .as_ref()
                        .is_some_and(|b| detach(b.element_id));
                    let end = arrow
                        .end_binding
                        .as_ref()
                        .is_some_and(|b| detach(b.element_id));
                    if moves || start || end {
                        let mut next = arrow.clone();
                        if moves {
                            next.x += delta.x;
                            next.y += delta.y;
                        }
                        if start {
                            next.start_binding = None;
                            next.start_is_special = None;
                        }
                        if end {
                            next.end_binding = None;
                            next.end_is_special = None;
                        }
                        transaction.update_arrow(id, next);
                    }
                }
                ElementData::Filter(_) => {} // Remapped with its detection record above.
                _ if !moves || derived_labels.contains(&id) => {}
                ElementData::PenFilter(stroke) => {
                    transaction.push(Operation::SetStripStrokeOrigin {
                        id,
                        origin: shift(Point::new(stroke.x, stroke.y)),
                    });
                }
                ElementData::FreeDraw(stroke) => {
                    transaction.push(Operation::SetStripStrokeOrigin {
                        id,
                        origin: shift(Point::new(stroke.x, stroke.y)),
                    });
                }
                ElementData::Rectangle(rect) => {
                    transaction.update_rectangle(
                        id,
                        crate::RectangleData {
                            center: shift(rect.center),
                            ..*rect
                        },
                    );
                }
                ElementData::SpeechBubble(bubble) => {
                    let mut next = bubble.clone();
                    next.body.center = shift(bubble.body.center);
                    transaction.update_speech_bubble(id, next);
                }
                ElementData::Magnifier(lens) => {
                    transaction.update_magnifier(id, lens.translated(delta));
                }
                ElementData::Text(text) => {
                    transaction.update_text(
                        id,
                        crate::TextData {
                            center: shift(text.center),
                            ..text.clone()
                        },
                    );
                }
                ElementData::SerialNumber(serial) => {
                    transaction.update_serial_number(
                        id,
                        crate::SerialNumberData {
                            center: shift(serial.center),
                            ..serial.clone()
                        },
                    );
                }
            }
        }

        if let Some(record) = self.auto_filter_regions() {
            let regions: Vec<_> = record
                .regions
                .iter()
                .filter_map(|region| {
                    let bounds = filled_regions
                        .get(&region.id)
                        .copied()
                        .or_else(|| edit.remap_unfilled_region(region.bounds))?;
                    let mut region = region.clone();
                    region.bounds = bounds;
                    Some(region)
                })
                .collect();
            transaction.push(Operation::UpdateAutoFilterRegions {
                record: (!regions.is_empty()).then_some(AutoFilterRegionRecord {
                    source_bounds: edit.image_bounds_after,
                    regions,
                }),
            });
        }
        Ok(ImageStripTransaction(transaction))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{ElementMeta, PenFilterData};

    #[test]
    fn host_strip_clips_rectangular_masks_to_the_surviving_source() {
        for axis in [ImageStripAxis::Rows, ImageStripAxis::Columns] {
            let crop = ImageStripEdit {
                axis,
                dividing_line: 30.0,
                offset: -10.0,
                image_bounds_after: DrawRect::new(0.0, 0.0, 90.0, 90.0),
            };
            // Left overlap, right overlap, both edges, and a fully cropped restore mask.
            for (low, high, expected) in [
                (20.0, 36.0, (20.0, 30.0)),
                (34.0, 50.0, (30.0, 40.0)),
                (20.0, 50.0, (20.0, 40.0)),
                (32.0, 36.0, (30.0, 30.0)),
            ] {
                let filter = FilterData {
                    center: Point::new((low + high) / 2.0, (low + high) / 2.0),
                    width: high - low,
                    height: high - low,
                    filter_type: CanvasFilterType::RestoreBackground,
                    strength: 1.0,
                    ..Default::default()
                };
                let next = crop.remap_filter(&filter).unwrap();
                assert_eq!(axis.interval(crate::filter_bounds(&next)), expected);
            }
        }
    }

    #[test]
    fn host_strip_stroke_history_keeps_only_the_origin_and_restores_it_exactly() {
        let mut document = Document::default();
        let id = ElementId {
            index: 0,
            generation: 1,
        };
        let stroke = PenFilterData {
            x: 30.1,
            points: vec![[0.0, 0.0], [0.5, 0.25], [1.0, 1.0]],
            ..Default::default()
        };
        let mut create = Transaction::new("locked stroke");
        create.insert_pen_filter(
            id,
            ElementMeta {
                locked: true,
                visible: true,
            },
            stroke.clone(),
        );
        document.apply(&create).unwrap();
        let edit = document
            .host_strip_transaction(ImageStripEdit {
                axis: ImageStripAxis::Columns,
                dividing_line: 10.0,
                offset: 64.0,
                image_bounds_after: DrawRect::new(0.0, 0.0, 164.0, 100.0),
            })
            .unwrap();
        assert!(matches!(
            edit.0.operations(),
            [Operation::SetStripStrokeOrigin { .. }]
        ));
        assert!(document.apply(&edit.0).is_err());
        let inverse = document
            .apply_host_strip_transaction(&edit)
            .unwrap()
            .inverse;
        assert_eq!(document.pen_filter(id).unwrap().x, stroke.x + 64.0);
        assert!(matches!(
            inverse.0.operations(),
            [Operation::SetStripStrokeOrigin { .. }]
        ));
        document.apply_host_strip_transaction(&inverse).unwrap();
        assert_eq!(document.pen_filter(id).unwrap(), &stroke);
    }
}
