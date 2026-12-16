use std::path::{Path, PathBuf};

use crate::compositor::{synthesize_append_axis_in_place, synthesize_prepend_axis_in_place};
use crate::{
    Frame, MotionEstimate, MotionOutcome, ReferenceMode, StitchAxis, StitchBranch, StitchDecision,
    StitchError, StitchOptions, StitchProgressState, TiledCanvas, VerticalMotionEstimator,
    ViewportState, band_height,
    estimator::{EstimationCache, validate_estimator_options},
};

#[derive(Debug, Clone, PartialEq)]
pub struct StitchResult {
    pub image: Frame,
    pub decisions: Vec<StitchDecision>,
}

pub struct Stitcher {
    options: StitchOptions,
    max_output_pixels: u64,
    accumulator: Option<StitchAccumulator>,
    estimator: Option<VerticalMotionEstimator>,
    next_index: usize,
    decisions: Vec<StitchDecision>,
}

impl std::fmt::Debug for Stitcher {
    fn fmt(&self, formatter: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        formatter
            .debug_struct("Stitcher")
            .field("options", &self.options)
            .field("initialized", &self.accumulator.is_some())
            .field("next_index", &self.next_index)
            .finish()
    }
}

impl Stitcher {
    pub fn new(options: StitchOptions) -> Result<Self, StitchError> {
        Self::new_with_pixel_limit(options, u64::MAX)
    }

    /// Sets an inclusive limit on total output pixels.
    pub fn new_with_pixel_limit(
        options: StitchOptions,
        max_output_pixels: u64,
    ) -> Result<Self, StitchError> {
        validate_options(options)?;
        Ok(Self {
            options,
            max_output_pixels,
            accumulator: None,
            estimator: None,
            next_index: 0,
            decisions: Vec::new(),
        })
    }

    pub fn push(&mut self, frame: Frame) -> Result<Option<StitchDecision>, StitchError> {
        let decision = self.push_streaming(frame)?;
        if !self.options.record_decisions {
            return Ok(None);
        }
        if let Some(decision) = &decision {
            self.decisions.push(decision.clone());
        }
        Ok(decision)
    }

    /// Returns the current decision by value without retaining it in the history.
    /// The first frame initializes the canvas and returns `None`.
    pub fn push_streaming(&mut self, frame: Frame) -> Result<Option<StitchDecision>, StitchError> {
        let _perf = crate::perf::Scope::new(crate::perf::Stage::PushTotal);
        if self.accumulator.is_none() {
            let _perf = crate::perf::Scope::new(crate::perf::Stage::Initialization);
            validate_first(&frame, self.options)?;
            let estimator = VerticalMotionEstimator::new_for_axis(
                frame.geometry(),
                self.options.axis,
                self.options.estimator,
            )?;
            self.accumulator = Some(StitchAccumulator::new(
                frame,
                self.options,
                self.max_output_pixels,
            )?);
            self.estimator = Some(estimator);
            self.next_index = 1;
            return Ok(None);
        }

        let accumulator = self
            .accumulator
            .as_mut()
            .expect("initialized stitcher has an accumulator");
        let estimator = self
            .estimator
            .as_mut()
            .expect("initialized stitcher has an estimator");
        let scene_cut_streak = estimator.scene_cut_streak();
        let decision = match accumulator.process(
            self.next_index,
            frame,
            &mut |reference, previous_raw, incoming, cache| {
                estimator.estimate_cached(reference, previous_raw, incoming, cache)
            },
        ) {
            Ok(decision) => decision,
            Err(error) => {
                if matches!(error, StitchError::OutputTooLarge { .. }) {
                    // Estimation cached the rejected input as the previous frame. Rebuild the
                    // cache from the retained frames and restore the estimator's scene history.
                    accumulator.estimation_cache = EstimationCache::default();
                    estimator.restore_scene_cut_streak(scene_cut_streak);
                }
                return Err(error);
            }
        };
        self.next_index = self
            .next_index
            .checked_add(1)
            .ok_or(StitchError::Arithmetic {
                operation: "incrementing input-frame index",
            })?;
        Ok(Some(decision))
    }

    pub fn image(&self) -> Option<Frame> {
        self.accumulator
            .as_ref()
            .and_then(|accumulator| accumulator.canvas.materialize().ok())
    }

    pub fn image_dimensions(&self) -> Option<(u32, u32)> {
        self.accumulator
            .as_ref()
            .map(|accumulator| (accumulator.canvas.width(), accumulator.canvas.height()))
    }

    pub fn materialize_rows(&self, top: u32, bottom: u32) -> Result<Frame, StitchError> {
        if self.options.axis != StitchAxis::Vertical {
            return Err(StitchError::InvalidOptions {
                message: "row materialization requires vertical stitching".to_owned(),
            });
        }
        self.materialize_axis(top, bottom)
    }

    pub fn materialize_axis(&self, start: u32, end: u32) -> Result<Frame, StitchError> {
        self.accumulator
            .as_ref()
            .ok_or(StitchError::EmptyInput)?
            .canvas
            .materialize_axis(start, end)
    }

    pub fn copy_rows(
        &self,
        top: u32,
        rows: u32,
        destination: &mut [u8],
    ) -> Result<(), StitchError> {
        self.accumulator
            .as_ref()
            .ok_or(StitchError::EmptyInput)?
            .canvas
            .copy_rows(top, rows, destination)
    }

    pub fn render_scaled_rows(
        &self,
        top: u32,
        rows: u32,
        width: u32,
        height: u32,
    ) -> Result<Frame, StitchError> {
        if self.options.axis != StitchAxis::Vertical {
            return Err(StitchError::InvalidOptions {
                message: "scaled row rendering requires vertical stitching".to_owned(),
            });
        }
        self.render_scaled_axis(top, rows, width, height)
    }

    pub fn render_scaled_axis(
        &self,
        start: u32,
        span: u32,
        width: u32,
        height: u32,
    ) -> Result<Frame, StitchError> {
        let end = start.checked_add(span).ok_or(StitchError::Arithmetic {
            operation: "calculating scaled axis range",
        })?;
        self.accumulator
            .as_ref()
            .ok_or(StitchError::EmptyInput)?
            .canvas
            .snapshot_axis(start, end)?
            .render_scaled(width, height)
    }

    pub fn snapshot_rows(
        &self,
        top: u32,
        bottom: u32,
    ) -> Result<crate::TiledCanvasSnapshot, StitchError> {
        if self.options.axis != StitchAxis::Vertical {
            return Err(StitchError::InvalidOptions {
                message: "row snapshot requires vertical stitching".to_owned(),
            });
        }
        self.snapshot_axis(top, bottom)
    }

    pub fn snapshot_axis(
        &self,
        start: u32,
        end: u32,
    ) -> Result<crate::TiledCanvasSnapshot, StitchError> {
        self.accumulator
            .as_ref()
            .ok_or(StitchError::EmptyInput)?
            .canvas
            .snapshot_axis(start, end)
    }

    pub fn decisions(&self) -> &[StitchDecision] {
        &self.decisions
    }

    pub fn clear_decisions(&mut self) {
        self.decisions.clear();
    }

    pub fn input_count(&self) -> usize {
        self.next_index
    }

    pub fn reset(&mut self) {
        self.accumulator = None;
        self.estimator = None;
        self.next_index = 0;
        self.decisions.clear();
    }

    pub fn finish(self) -> Result<StitchResult, StitchError> {
        self.accumulator
            .map(|accumulator| accumulator.finish(self.decisions))
            .ok_or(StitchError::EmptyInput)
    }
}

fn check_output_pixels(width: u32, height: u32, max_output_pixels: u64) -> Result<(), StitchError> {
    if u64::from(width) * u64::from(height) > max_output_pixels {
        return Err(StitchError::OutputTooLarge { width, height });
    }
    Ok(())
}

struct StitchAccumulator {
    estimation_cache: EstimationCache,
    viewport_extent: u32,
    expected_geometry: crate::Geometry,
    canvas: TiledCanvas,
    previous_raw: Frame,
    previous_raw_index: usize,
    synthetic_reference: Frame,
    reference_mode: ReferenceMode,
    loaded_canvas_window: Option<i64>,
    state: ViewportState,
    processed_count: usize,
    accepted_count: usize,
    options: StitchOptions,
    max_output_pixels: u64,
}

fn validate_options(options: StitchOptions) -> Result<(), StitchError> {
    validate_estimator_options(options.estimator)
}

fn validate_first(frame: &Frame, options: StitchOptions) -> Result<(), StitchError> {
    validate_options(options)?;
    if frame.width() <= 4 || frame.height() <= 4 {
        return Err(StitchError::InvalidFirstGeometry {
            width: frame.width(),
            height: frame.height(),
        });
    }
    Ok(())
}

impl StitchAccumulator {
    fn new(
        first: Frame,
        options: StitchOptions,
        max_output_pixels: u64,
    ) -> Result<Self, StitchError> {
        validate_first(&first, options)?;
        check_output_pixels(first.width(), first.height(), max_output_pixels)?;
        Ok(Self {
            estimation_cache: EstimationCache::default(),
            viewport_extent: options.axis.primary_extent(first.width(), first.height()),
            expected_geometry: first.geometry(),
            canvas: TiledCanvas::new_from_frame(&first, options.axis)?,
            previous_raw: first.clone(),
            previous_raw_index: 0,
            synthetic_reference: first,
            reference_mode: ReferenceMode::Synthetic,
            loaded_canvas_window: None,
            state: ViewportState::default(),
            processed_count: 0,
            accepted_count: 0,
            options,
            max_output_pixels,
        })
    }

    fn snapshot(&self) -> Result<StitchProgressState, StitchError> {
        Ok(StitchProgressState {
            viewport_position: self.state.position,
            max_viewport_position: self.state.max_position,
            canvas_height: self.state.canvas_height(self.viewport_extent)?,
            processed_count: self.processed_count,
            accepted_count: self.accepted_count,
        })
    }

    fn validate_incoming(&self, index: usize, incoming: &Frame) -> Result<(), StitchError> {
        let actual = incoming.geometry();
        if actual != self.expected_geometry {
            return Err(StitchError::ViewportMismatch {
                index,
                expected: self.expected_geometry,
                actual,
            });
        }
        Ok(())
    }

    fn prepare_comparison_reference(&mut self) -> Result<(), StitchError> {
        match self.reference_mode {
            ReferenceMode::Synthetic => Ok(()),
            ReferenceMode::CanvasWindow => {
                if self.loaded_canvas_window == Some(self.state.position) {
                    return Ok(());
                }
                let start =
                    u32::try_from(self.state.position).map_err(|_| StitchError::Arithmetic {
                        operation: "converting canvas-window position",
                    })?;
                let end =
                    start
                        .checked_add(self.viewport_extent)
                        .ok_or(StitchError::Arithmetic {
                            operation: "calculating canvas-window end",
                        })?;
                self.canvas
                    .copy_axis(start, end, self.synthetic_reference.pixels_mut())?;
                self.loaded_canvas_window = Some(self.state.position);
                Ok(())
            }
        }
    }

    fn process(
        &mut self,
        index: usize,
        incoming: Frame,
        estimator: &mut impl FnMut(
            &Frame,
            &Frame,
            &Frame,
            &mut EstimationCache,
        ) -> Result<MotionEstimate, StitchError>,
    ) -> Result<StitchDecision, StitchError> {
        self.validate_incoming(index, &incoming)?;
        let before = self.snapshot()?;
        let previous_raw_index = self.previous_raw_index;
        let comparison_mode = self.reference_mode;
        if self.previous_raw.visible_pixels_equal(&incoming) {
            return Ok(StitchDecision {
                input_index: index,
                previous_raw_index,
                exact_duplicate: true,
                reference_mode: comparison_mode,
                motion: None,
                confidence: None,
                accepted_offset: None,
                branch: StitchBranch::Skip,
                before,
                after: before,
                growth: 0,
                canvas_band_height: None,
                synthetic_reference_band_height: None,
                motion_diagnostics: None,
            });
        }

        let processed_count =
            self.processed_count
                .checked_add(1)
                .ok_or(StitchError::Arithmetic {
                    operation: "incrementing processed-frame count",
                })?;
        let reference_perf = crate::perf::Scope::new(crate::perf::Stage::ReferencePreparation);
        self.prepare_comparison_reference()?;
        reference_perf.finish();
        let estimate = estimator(
            &self.synthetic_reference,
            &self.previous_raw,
            &incoming,
            &mut self.estimation_cache,
        )?;

        let maximum_shift = self.viewport_extent as f32 * self.options.estimator.max_motion_ratio;
        let accepted_offset = match estimate.outcome {
            MotionOutcome::Motion { offset }
                if offset != 0 && offset.unsigned_abs() as f32 <= maximum_shift =>
            {
                Some(offset)
            }
            MotionOutcome::Motion { .. }
            | MotionOutcome::NoMotion
            | MotionOutcome::Indeterminate => None,
        };
        let Some(offset) = accepted_offset else {
            self.processed_count = processed_count;
            self.previous_raw = incoming;
            self.previous_raw_index = index;
            let after = self.snapshot()?;
            return Ok(StitchDecision {
                input_index: index,
                previous_raw_index,
                exact_duplicate: false,
                reference_mode: comparison_mode,
                motion: Some(estimate.outcome),
                confidence: Some(estimate.confidence),
                accepted_offset: None,
                branch: StitchBranch::NoMovement,
                before,
                after,
                growth: 0,
                canvas_band_height: None,
                synthetic_reference_band_height: None,
                motion_diagnostics: Some(estimate.diagnostics),
            });
        };

        let transition = self.state.transition(offset)?;
        let extent = transition.next.canvas_height(self.viewport_extent)?;
        let (width, height) = match self.options.axis {
            StitchAxis::Vertical => (self.canvas.width(), extent),
            StitchAxis::Horizontal => (extent, self.canvas.height()),
        };
        check_output_pixels(width, height, self.max_output_pixels)?;
        self.processed_count = processed_count;
        self.accepted_count =
            self.accepted_count
                .checked_add(1)
                .ok_or(StitchError::Arithmetic {
                    operation: "incrementing accepted-motion count",
                })?;
        self.estimation_cache.invalidate_reference();
        self.previous_raw = incoming;
        self.previous_raw_index = index;
        // Every accepted movement changes the loaded position or composes a
        // boundary band. Stationary animation leaves this window reusable.
        self.loaded_canvas_window = None;
        let shift = offset.unsigned_abs();
        let mut canvas_band = None;
        let mut synthetic_band = None;
        match transition.branch {
            StitchBranch::Append => {
                canvas_band = Some(band_height(self.viewport_extent, transition.growth)?);
                synthetic_band = Some(band_height(self.viewport_extent, shift)?);
                let band = band_height(self.viewport_extent, transition.growth)?;
                let overlap = band - transition.growth;
                let canvas_perf = crate::perf::Scope::new(crate::perf::Stage::CanvasComposition);
                let repaint_start = self.viewport_extent - band;
                let added_start = self.viewport_extent - transition.growth;
                let copy_from =
                    if self
                        .canvas
                        .tail_matches_rows(&self.previous_raw, repaint_start, added_start)
                    {
                        added_start
                    } else {
                        self.canvas.truncate_end(self.canvas.extent() - overlap)?;
                        repaint_start
                    };
                self.canvas
                    .append_axis(&self.previous_raw, copy_from, self.viewport_extent)?;
                canvas_perf.finish();
                let _perf = crate::perf::Scope::new(crate::perf::Stage::ReferenceSynthesis);
                synthesize_append_axis_in_place(
                    &mut self.synthetic_reference,
                    &self.previous_raw,
                    self.options.axis,
                    shift,
                )?;
                self.reference_mode = ReferenceMode::Synthetic;
            }
            StitchBranch::Prepend => {
                canvas_band = Some(band_height(self.viewport_extent, transition.growth)?);
                synthetic_band = Some(band_height(self.viewport_extent, shift)?);
                let band = band_height(self.viewport_extent, transition.growth)?;
                let canvas_perf = crate::perf::Scope::new(crate::perf::Stage::CanvasComposition);
                let old_start = band - transition.growth;
                self.canvas.truncate_start(old_start)?;
                self.canvas.prepend_axis(&self.previous_raw, 0, band)?;
                canvas_perf.finish();
                let _perf = crate::perf::Scope::new(crate::perf::Stage::ReferenceSynthesis);
                synthesize_prepend_axis_in_place(
                    &mut self.synthetic_reference,
                    &self.previous_raw,
                    self.options.axis,
                    shift,
                )?;
                self.reference_mode = ReferenceMode::Synthetic;
            }
            StitchBranch::Contained => {
                self.reference_mode = ReferenceMode::CanvasWindow;
            }
            StitchBranch::Skip | StitchBranch::NoMovement => unreachable!("tracker branch"),
        }
        self.state = transition.next;
        self.assert_invariants()?;
        let after = self.snapshot()?;
        Ok(StitchDecision {
            input_index: index,
            previous_raw_index,
            exact_duplicate: false,
            reference_mode: comparison_mode,
            motion: Some(estimate.outcome),
            confidence: Some(estimate.confidence),
            accepted_offset: Some(offset),
            branch: transition.branch,
            before,
            after,
            growth: transition.growth,
            canvas_band_height: canvas_band,
            synthetic_reference_band_height: synthetic_band,
            motion_diagnostics: Some(estimate.diagnostics),
        })
    }

    fn assert_invariants(&self) -> Result<(), StitchError> {
        let expected_extent = self.state.canvas_height(self.viewport_extent)?;
        let actual_extent = self
            .options
            .axis
            .primary_extent(self.canvas.width(), self.canvas.height());
        let expected_cross = match self.options.axis {
            StitchAxis::Vertical => self.expected_geometry.width,
            StitchAxis::Horizontal => self.expected_geometry.height,
        };
        let actual_cross = match self.options.axis {
            StitchAxis::Vertical => self.canvas.width(),
            StitchAxis::Horizontal => self.canvas.height(),
        };
        if actual_cross != expected_cross
            || actual_extent != expected_extent
            || self.state.position < 0
            || self.state.position > self.state.max_position
            || self.synthetic_reference.geometry() != self.expected_geometry
        {
            return Err(StitchError::InvalidFrame {
                message: "internal canvas, reference, or viewport invariant failed".to_owned(),
            });
        }
        Ok(())
    }

    fn finish(self, decisions: Vec<StitchDecision>) -> StitchResult {
        StitchResult {
            image: self
                .canvas
                .materialize()
                .expect("valid tiled canvas materializes"),
            decisions,
        }
    }
}

fn stitch_owned_with_estimator<I, F>(
    mut frames: I,
    options: StitchOptions,
    mut estimator: F,
) -> Result<StitchResult, StitchError>
where
    I: Iterator<Item = Result<Frame, StitchError>>,
    F: FnMut(&Frame, &Frame, &Frame, &mut EstimationCache) -> Result<MotionEstimate, StitchError>,
{
    let first = frames.next().ok_or(StitchError::EmptyInput)??;
    let mut accumulator = StitchAccumulator::new(first, options, u64::MAX)?;
    let mut decisions = Vec::new();
    for (index, incoming) in frames.enumerate() {
        let decision = accumulator.process(index + 1, incoming?, &mut estimator)?;
        if options.record_decisions {
            decisions.push(decision);
        }
    }
    Ok(accumulator.finish(decisions))
}

fn stitch_owned<I>(mut frames: I, options: StitchOptions) -> Result<StitchResult, StitchError>
where
    I: Iterator<Item = Result<Frame, StitchError>>,
{
    let first = frames.next().ok_or(StitchError::EmptyInput)??;
    validate_first(&first, options)?;
    let mut estimator =
        VerticalMotionEstimator::new_for_axis(first.geometry(), options.axis, options.estimator)?;
    let all_frames = std::iter::once(Ok(first)).chain(frames);
    stitch_owned_with_estimator(
        all_frames,
        options,
        |reference, previous_raw, incoming, cache| {
            estimator.estimate_cached(reference, previous_raw, incoming, cache)
        },
    )
}

pub fn stitch(frames: &[Frame], options: StitchOptions) -> Result<StitchResult, StitchError> {
    if frames.is_empty() {
        return Err(StitchError::EmptyInput);
    }
    validate_first(&frames[0], options)?;
    let expected = frames[0].geometry();
    for (index, frame) in frames.iter().enumerate().skip(1) {
        if frame.geometry() != expected {
            return Err(StitchError::ViewportMismatch {
                index,
                expected,
                actual: frame.geometry(),
            });
        }
    }
    stitch_owned(frames.iter().cloned().map(Ok), options)
}

pub fn stitch_files(
    paths: &[PathBuf],
    options: StitchOptions,
) -> Result<StitchResult, StitchError> {
    let decoded = paths.iter().map(|path| Frame::decode(Path::new(path)));
    stitch_owned(decoded, options)
}

pub fn stitch_iter<I>(frames: I, options: StitchOptions) -> Result<StitchResult, StitchError>
where
    I: IntoIterator<Item = Result<Frame, StitchError>>,
{
    stitch_owned(frames.into_iter(), options)
}

#[cfg(test)]
#[path = "stitcher_cache_tests.rs"]
mod cache_tests;

#[cfg(test)]
mod tests {
    use std::{cell::Cell, collections::VecDeque};

    use super::*;
    use crate::{MotionDiagnostics, MotionStage, PixelFormat};

    fn solid(value: u8, width: u32, height: u32) -> Frame {
        Frame::new(
            width,
            height,
            PixelFormat::Gray8,
            vec![value; (width * height) as usize],
        )
        .unwrap()
    }

    fn estimate(outcome: MotionOutcome) -> MotionEstimate {
        MotionEstimate {
            outcome,
            confidence: 1.0,
            diagnostics: MotionDiagnostics::at(MotionStage::Selected),
        }
    }

    #[test]
    fn pixel_limit_allows_exact_boundary_and_rejects_growth_on_both_axes() {
        for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
            for offset in [-3, 3] {
                let boundary = match axis {
                    StitchAxis::Vertical => (12, 13),
                    StitchAxis::Horizontal => (15, 10),
                };
                let options = StitchOptions {
                    axis,
                    record_decisions: true,
                    ..StitchOptions::default()
                };
                let max_output_pixels = u64::from(boundary.0) * u64::from(boundary.1);
                let mut accumulator =
                    StitchAccumulator::new(solid(0, 12, 10), options, max_output_pixels).unwrap();
                let mut motion = |_: &Frame, _: &Frame, _: &Frame, _: &mut EstimationCache| {
                    Ok(estimate(MotionOutcome::Motion { offset }))
                };
                let accepted = accumulator
                    .process(1, solid(1, 12, 10), &mut motion)
                    .unwrap();
                assert_eq!(
                    (accumulator.canvas.width(), accumulator.canvas.height()),
                    boundary
                );
                let image = accumulator.canvas.materialize().unwrap();
                let state = accumulator.snapshot().unwrap();
                assert!(matches!(
                    accumulator.process(2, solid(2, 12, 10), &mut motion),
                    Err(StitchError::OutputTooLarge { .. })
                ));
                assert_eq!(accumulator.snapshot().unwrap(), state);
                assert_eq!(accumulator.canvas.materialize().unwrap(), image);
                assert_eq!(accumulator.previous_raw_index, 1);
                assert_eq!(state, accepted.after);
            }
        }
    }

    fn run_outcomes(frames: &[Frame], outcomes: &[MotionOutcome]) -> StitchResult {
        run_outcomes_for_axis(frames, outcomes, StitchAxis::Vertical)
    }

    fn run_outcomes_for_axis(
        frames: &[Frame],
        outcomes: &[MotionOutcome],
        axis: StitchAxis,
    ) -> StitchResult {
        let mut outcomes = VecDeque::from(outcomes.to_vec());
        stitch_owned_with_estimator(
            frames.iter().cloned().map(Ok),
            StitchOptions {
                axis,
                record_decisions: true,
                ..StitchOptions::default()
            },
            |_, _, _, _| Ok(estimate(outcomes.pop_front().unwrap())),
        )
        .unwrap()
    }

    fn horizontal_row(values: &[u8], height: u32) -> Frame {
        let pixels = (0..height).flat_map(|_| values.iter().copied()).collect();
        Frame::new(values.len() as u32, height, PixelFormat::Gray8, pixels).unwrap()
    }

    #[test]
    fn canvas_window_reference_reuses_existing_storage_for_both_axes() {
        for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
            let first = Frame::new(
                12,
                12,
                PixelFormat::Rgba8,
                (0..12 * 12 * 4).map(|i| i as u8).collect(),
            )
            .unwrap();
            let mut accumulator = StitchAccumulator::new(
                first.clone(),
                StitchOptions {
                    axis,
                    ..StitchOptions::default()
                },
                u64::MAX,
            )
            .unwrap();
            accumulator.canvas.append_axis(&first, 0, 12).unwrap();
            accumulator.reference_mode = ReferenceMode::CanvasWindow;
            let pointer = accumulator.synthetic_reference.pixels().as_ptr();
            for position in [1, 7, 3, 12] {
                accumulator.state.position = i64::from(position);
                let expected = accumulator
                    .canvas
                    .materialize_axis(position, position + 12)
                    .unwrap();
                accumulator.prepare_comparison_reference().unwrap();
                assert_eq!(accumulator.synthetic_reference.pixels().as_ptr(), pointer);
                assert_eq!(accumulator.synthetic_reference, expected);
            }
        }
    }

    #[test]
    fn stationary_frames_reuse_loaded_window_and_motion_invalidates_it() {
        for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
            let mut accumulator = StitchAccumulator::new(
                solid(0, 12, 12),
                StitchOptions {
                    axis,
                    ..StitchOptions::default()
                },
                u64::MAX,
            )
            .unwrap();
            accumulator
                .process(1, solid(1, 12, 12), &mut |_, _, _, _| {
                    Ok(estimate(MotionOutcome::Motion { offset: -4 }))
                })
                .unwrap();
            accumulator
                .process(2, solid(2, 12, 12), &mut |_, _, _, _| {
                    Ok(estimate(MotionOutcome::Motion { offset: 2 }))
                })
                .unwrap();
            assert_eq!(accumulator.reference_mode, ReferenceMode::CanvasWindow);
            assert_eq!(accumulator.loaded_canvas_window, None);
            let expected = accumulator.canvas.materialize_axis(2, 14).unwrap();
            for (index, outcome) in [
                (3, MotionOutcome::NoMotion),
                (4, MotionOutcome::Indeterminate),
            ] {
                accumulator
                    .process(
                        index,
                        solid(index as u8, 12, 12),
                        &mut |reference, _, _, _| {
                            assert_eq!(*reference, expected);
                            Ok(estimate(outcome))
                        },
                    )
                    .unwrap();
                assert_eq!(accumulator.loaded_canvas_window, Some(2));
                assert_eq!(accumulator.state.position, 2);
            }
            accumulator
                .process(5, solid(5, 12, 12), &mut |reference, _, _, _| {
                    assert_eq!(*reference, expected);
                    Ok(estimate(MotionOutcome::Motion { offset: 1 }))
                })
                .unwrap();
            assert_eq!(accumulator.loaded_canvas_window, None);
            let moved = accumulator.canvas.materialize_axis(1, 13).unwrap();
            accumulator
                .process(6, solid(6, 12, 12), &mut |reference, _, _, _| {
                    assert_eq!(*reference, moved);
                    Ok(estimate(MotionOutcome::NoMotion))
                })
                .unwrap();
            assert_eq!(accumulator.loaded_canvas_window, Some(1));
            accumulator
                .process(7, solid(7, 12, 12), &mut |_, _, _, _| {
                    Ok(estimate(MotionOutcome::Motion { offset: -6 }))
                })
                .unwrap();
            assert_eq!(accumulator.reference_mode, ReferenceMode::Synthetic);
            assert_eq!(accumulator.loaded_canvas_window, None);
        }
    }

    #[test]
    fn one_frame_returns_clone_without_trace() {
        let first = solid(1, 5, 8);
        let result = stitch(std::slice::from_ref(&first), StitchOptions::default()).unwrap();
        assert_eq!(result.image, first);
        assert!(result.decisions.is_empty());
    }

    #[test]
    fn iterator_stitches_frames_without_retaining_a_frame_slice() {
        let first = solid(1, 5, 8);
        let result =
            stitch_iter(std::iter::once(Ok(first.clone())), StitchOptions::default()).unwrap();
        assert_eq!(result.image, first);
    }

    #[test]
    fn incremental_stitcher_matches_batch_stitching() {
        let frames = vec![solid(1, 5, 8), solid(1, 5, 8)];
        let options = StitchOptions {
            record_decisions: true,
            ..StitchOptions::default()
        };
        let batch = stitch(&frames, options).unwrap();
        let mut incremental = Stitcher::new(options).unwrap();
        assert_eq!(incremental.push(frames[0].clone()).unwrap(), None);
        assert_eq!(
            incremental.push(frames[1].clone()).unwrap(),
            batch.decisions.first().cloned()
        );
        assert_eq!(incremental.finish().unwrap(), batch);
    }

    #[test]
    fn repainting_horizontal_stripes_does_not_extend_the_canvas() {
        let make_frame = |phase| {
            let mut pixels = Vec::new();
            for y in 0..256 {
                for x in 0..192 {
                    let value = if (16..240).contains(&y) {
                        let row = y - 16 + phase;
                        ((73 * row + 17 * row * row) % 251) as u8
                    } else if (x / 13 + y / 3) % 2 == 0 {
                        30
                    } else {
                        220
                    };
                    pixels.extend([value, value, value, 255]);
                }
            }
            Frame::new(192, 256, PixelFormat::Rgba8, pixels).unwrap()
        };
        let first = make_frame(0);
        let result = stitch(
            &[first.clone(), make_frame(29)],
            StitchOptions {
                record_decisions: true,
                ..StitchOptions::default()
            },
        )
        .unwrap();
        assert_eq!(result.decisions[0].branch, StitchBranch::NoMovement);
        assert_eq!(result.image, first);
    }

    #[test]
    fn empty_and_too_small_inputs_have_structured_errors() {
        assert!(matches!(
            stitch(&[], StitchOptions::default()).unwrap_err(),
            StitchError::EmptyInput
        ));
        assert!(matches!(
            stitch(&[solid(1, 4, 8)], StitchOptions::default()).unwrap_err(),
            StitchError::InvalidFirstGeometry {
                width: 4,
                height: 8
            }
        ));
    }

    #[test]
    fn mismatched_viewport_is_rejected_before_estimation() {
        let frames = [solid(1, 5, 8), solid(2, 6, 8)];
        let error = stitch(&frames, StitchOptions::default()).unwrap_err();
        assert!(matches!(
            error,
            StitchError::ViewportMismatch { index: 1, .. }
        ));
    }

    #[test]
    fn duplicate_skip_retains_previous_raw_index_and_does_not_estimate() {
        let calls = Cell::new(0);
        let frames = vec![solid(1, 5, 8), solid(1, 5, 8), solid(1, 5, 8)];
        let result = stitch_owned_with_estimator(
            frames.into_iter().map(Ok),
            StitchOptions {
                record_decisions: true,
                ..StitchOptions::default()
            },
            |_, _, _, _| {
                calls.set(calls.get() + 1);
                Ok(estimate(MotionOutcome::NoMotion))
            },
        )
        .unwrap();
        assert_eq!(calls.get(), 0);
        assert_eq!(result.decisions.len(), 2);
        assert!(
            result
                .decisions
                .iter()
                .all(|event| event.branch == StitchBranch::Skip)
        );
        assert!(
            result
                .decisions
                .iter()
                .all(|event| event.previous_raw_index == 0)
        );
    }

    #[test]
    fn non_skip_advances_previous_raw_even_without_motion() {
        let calls = Cell::new(0);
        let frames = vec![solid(1, 5, 8), solid(2, 5, 8), solid(2, 5, 8)];
        let result = stitch_owned_with_estimator(
            frames.into_iter().map(Ok),
            StitchOptions {
                record_decisions: true,
                ..StitchOptions::default()
            },
            |_, _, _, _| {
                calls.set(calls.get() + 1);
                Ok(estimate(MotionOutcome::NoMotion))
            },
        )
        .unwrap();
        assert_eq!(calls.get(), 1);
        assert_eq!(result.decisions[0].branch, StitchBranch::NoMovement);
        assert_eq!(result.decisions[1].branch, StitchBranch::Skip);
        assert_eq!(result.decisions[1].previous_raw_index, 1);
        assert_eq!(result.decisions[1].before.processed_count, 1);
        assert_eq!(result.decisions[1].after.processed_count, 1);
    }

    #[test]
    fn append_contained_and_prepend_each_apply_once() {
        let frames = vec![
            solid(1, 5, 8),
            solid(2, 5, 8),
            solid(3, 5, 8),
            solid(4, 5, 8),
        ];
        let result = run_outcomes(
            &frames,
            &[
                MotionOutcome::Motion { offset: -3 },
                MotionOutcome::Motion { offset: 2 },
                MotionOutcome::Motion { offset: 3 },
            ],
        );
        assert_eq!(result.image.height(), 13);
        assert_eq!(
            result
                .decisions
                .iter()
                .map(|event| event.branch)
                .collect::<Vec<_>>(),
            vec![
                StitchBranch::Append,
                StitchBranch::Contained,
                StitchBranch::Prepend
            ]
        );
        assert_eq!(
            result.decisions[1].before.canvas_height,
            result.decisions[1].after.canvas_height
        );
        assert_eq!(
            result.decisions[2].reference_mode,
            ReferenceMode::CanvasWindow
        );
        assert_eq!(result.decisions[2].growth, 2);
        assert_eq!(result.decisions[2].canvas_band_height, Some(4));
        assert_eq!(result.decisions[2].synthetic_reference_band_height, Some(5));
    }

    #[test]
    fn horizontal_append_and_prepend_preserve_exact_seam_columns() {
        let frames = [
            horizontal_row(&[1, 2, 3, 4, 5, 6, 7, 8], 5),
            horizontal_row(&[11, 12, 13, 14, 15, 16, 17, 18], 5),
            horizontal_row(&[21, 22, 23, 24, 25, 26, 27, 28], 5),
        ];
        let result = run_outcomes_for_axis(
            &frames,
            &[
                MotionOutcome::Motion { offset: -3 },
                MotionOutcome::Motion { offset: 4 },
            ],
            StitchAxis::Horizontal,
        );
        assert_eq!((result.image.width(), result.image.height()), (12, 5));
        assert_eq!(
            result.image.row(0).unwrap(),
            &[21, 22, 23, 24, 4, 5, 6, 14, 15, 16, 17, 18]
        );
        assert_eq!(
            result
                .decisions
                .iter()
                .map(|event| event.branch)
                .collect::<Vec<_>>(),
            vec![StitchBranch::Append, StitchBranch::Prepend]
        );
    }

    #[test]
    fn defensive_motion_limit_is_strict() {
        let height = 10;
        let accepted = run_outcomes(
            &[solid(1, 5, height), solid(2, 5, height)],
            &[MotionOutcome::Motion { offset: -6 }],
        );
        assert_eq!(accepted.decisions[0].branch, StitchBranch::Append);
        let rejected = run_outcomes(
            &[solid(1, 5, height), solid(2, 5, height)],
            &[MotionOutcome::Motion { offset: -7 }],
        );
        assert_eq!(rejected.decisions[0].branch, StitchBranch::NoMovement);
        assert_eq!(rejected.decisions[0].accepted_offset, None);
    }

    #[test]
    fn no_motion_and_indeterminate_preserve_canvas_window_state() {
        let frames = vec![
            solid(1, 5, 8),
            solid(2, 5, 8),
            solid(3, 5, 8),
            solid(4, 5, 8),
            solid(5, 5, 8),
        ];
        let result = run_outcomes(
            &frames,
            &[
                MotionOutcome::Motion { offset: -3 },
                MotionOutcome::Motion { offset: 2 },
                MotionOutcome::NoMotion,
                MotionOutcome::Indeterminate,
            ],
        );
        assert_eq!(result.decisions[1].branch, StitchBranch::Contained);
        assert_eq!(result.decisions[2].branch, StitchBranch::NoMovement);
        assert_eq!(result.decisions[3].branch, StitchBranch::NoMovement);
        assert_eq!(
            result.decisions[2].reference_mode,
            ReferenceMode::CanvasWindow
        );
        assert_eq!(
            result.decisions[3].reference_mode,
            ReferenceMode::CanvasWindow
        );
        for event in &result.decisions[2..] {
            assert_eq!(
                event.after.viewport_position,
                result.decisions[1].after.viewport_position
            );
            assert_eq!(
                event.after.max_viewport_position,
                result.decisions[1].after.max_viewport_position
            );
            assert_eq!(
                event.after.canvas_height,
                result.decisions[1].after.canvas_height
            );
            assert_eq!(
                event.after.accepted_count,
                result.decisions[1].after.accepted_count
            );
        }
    }

    #[test]
    fn invalid_estimator_options_are_rejected() {
        let frame = solid(1, 5, 8);
        for estimator in [
            crate::MotionEstimatorOptions {
                max_motion_ratio: -0.1,
                ..crate::MotionEstimatorOptions::default()
            },
            crate::MotionEstimatorOptions {
                min_confidence: f32::NAN,
                ..crate::MotionEstimatorOptions::default()
            },
        ] {
            let error = stitch(
                std::slice::from_ref(&frame),
                StitchOptions {
                    axis: StitchAxis::Vertical,
                    estimator,
                    record_decisions: false,
                },
            )
            .unwrap_err();
            assert!(matches!(error, StitchError::InvalidOptions { .. }));
        }
    }
}
