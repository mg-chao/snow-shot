#[cfg(feature = "full-image-io")]
use std::path::PathBuf;

use crate::{
    Frame, ReferenceMode, StitchAxis, StitchBranch, StitchDecision, StitchError, StitchOptions,
    StitchProgressState, TiledCanvas, VerticalMotionEstimator, ViewportState,
    compositor::compose,
    estimator::{EstimationCache, StepEstimate, validate_estimator_options},
};
#[cfg(test)]
use crate::{MotionEstimate, MotionOutcome};

#[cfg(any(test, feature = "full-image-io"))]
#[derive(Debug, Clone, PartialEq)]
pub struct StitchResult {
    pub image: Frame,
    pub decisions: Vec<StitchDecision>,
}

pub struct Stitcher {
    options: StitchOptions,
    max_output_pixels: u64,
    accumulator: Option<StitchAccumulator>,
    next_index: usize,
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
            next_index: 0,
        })
    }

    /// Returns the current decision by value without retaining it in the history.
    /// The first frame initializes the canvas and returns `None`.
    pub fn push(&mut self, frame: Frame) -> Result<Option<StitchDecision>, StitchError> {
        let _perf = crate::perf::Scope::new(crate::perf::Stage::PushTotal);
        if self.accumulator.is_none() {
            let _perf = crate::perf::Scope::new(crate::perf::Stage::Initialization);
            self.accumulator = Some(StitchAccumulator::new(
                frame,
                self.options,
                self.max_output_pixels,
            )?);
            self.next_index = 1;
            return Ok(None);
        }

        let accumulator = self
            .accumulator
            .as_mut()
            .expect("initialized stitcher has an accumulator");
        let next_index = self
            .next_index
            .checked_add(1)
            .ok_or(StitchError::Arithmetic {
                operation: "incrementing input-frame index",
            })?;
        let scene_cut_streak = accumulator.estimator.scene_cut_streak();
        let decision = match accumulator.process(self.next_index, frame) {
            Ok(decision) => decision,
            Err(error) => {
                // A failed push retains both frames and the viewport. Discard
                // any work prepared for the incoming frame before retrying.
                accumulator.estimation_cache = EstimationCache::default();
                accumulator
                    .estimator
                    .restore_scene_cut_streak(scene_cut_streak);
                return Err(error);
            }
        };
        self.next_index = next_index;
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

    pub fn materialize_axis(&self, start: u32, end: u32) -> Result<Frame, StitchError> {
        self.accumulator
            .as_ref()
            .ok_or(StitchError::EmptyInput)?
            .canvas
            .materialize_axis(start, end)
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
        self.snapshot_axis(start, end)?.render_scaled(width, height)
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

    pub fn input_count(&self) -> usize {
        self.next_index
    }

    pub fn reset(&mut self) {
        self.accumulator = None;
        self.next_index = 0;
    }

    pub fn finish(self) -> Result<Frame, StitchError> {
        self.accumulator
            .ok_or(StitchError::EmptyInput)?
            .canvas
            .materialize()
    }
}

fn check_output_pixels(width: u32, height: u32, max_output_pixels: u64) -> Result<(), StitchError> {
    if u64::from(width) * u64::from(height) > max_output_pixels {
        return Err(StitchError::OutputTooLarge { width, height });
    }
    Ok(())
}

struct StitchAccumulator {
    estimator: VerticalMotionEstimator,
    estimation_cache: EstimationCache,
    viewport_extent: u32,
    expected_geometry: crate::Geometry,
    canvas: TiledCanvas,
    previous_raw: Frame,
    previous_raw_index: usize,
    previous_at_position: bool,
    // Valid only at the current committed position. Movement invalidates it
    // even when a prepend leaves the numerical position at zero.
    canvas_window: Option<Frame>,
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
            estimator: VerticalMotionEstimator::new_for_axis(
                first.geometry(),
                options.axis,
                options.estimator,
            )?,
            estimation_cache: EstimationCache::default(),
            viewport_extent: options.axis.primary_extent(first.width(), first.height()),
            expected_geometry: first.geometry(),
            canvas: TiledCanvas::new_from_frame(&first, options.axis)?,
            previous_raw: first,
            previous_raw_index: 0,
            previous_at_position: true,
            canvas_window: None,
            state: ViewportState::default(),
            processed_count: 0,
            accepted_count: 0,
            options,
            max_output_pixels,
        })
    }

    fn snapshot(&self) -> StitchProgressState {
        debug_assert_eq!(
            self.state.canvas_height(self.viewport_extent).ok(),
            Some(self.canvas.extent())
        );
        StitchProgressState {
            viewport_position: self.state.position,
            max_viewport_position: self.state.max_position,
            canvas_height: self.canvas.extent(),
            processed_count: self.processed_count,
            accepted_count: self.accepted_count,
        }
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

    fn estimate(&mut self, incoming: &Frame) -> Result<StepEstimate, StitchError> {
        self.estimator.estimate_step(
            &self.previous_raw,
            incoming,
            self.previous_at_position,
            &mut self.estimation_cache,
            || {
                if self.previous_raw_index == 0 {
                    return Ok(&self.previous_raw);
                }
                if self.canvas_window.is_none() {
                    let _perf = crate::perf::Scope::new(crate::perf::Stage::ReferencePreparation);
                    // The tracker checked the entire output extent before commit.
                    let start = self.state.position as u32;
                    self.canvas_window = Some(
                        self.canvas
                            .materialize_axis(start, start + self.viewport_extent)?,
                    );
                }
                Ok(self.canvas_window.as_ref().expect("prepared canvas window"))
            },
        )
    }

    fn process(&mut self, index: usize, incoming: Frame) -> Result<StitchDecision, StitchError> {
        self.validate_incoming(index, &incoming)?;
        if self.previous_raw.visible_pixels_equal(&incoming) {
            let before = self.snapshot();
            return Ok(StitchDecision {
                input_index: index,
                previous_raw_index: self.previous_raw_index,
                exact_duplicate: true,
                reference_mode: ReferenceMode::Viewport,
                motion: None,
                confidence: None,
                accepted_offset: None,
                branch: StitchBranch::Skip,
                before,
                after: before,
                growth: 0,
                canvas_band_height: None,
                motion_diagnostics: None,
            });
        }

        let step = self.estimate(&incoming)?;
        self.commit(index, incoming, step)
    }

    fn commit(
        &mut self,
        index: usize,
        incoming: Frame,
        step: StepEstimate,
    ) -> Result<StitchDecision, StitchError> {
        let before = self.snapshot();
        let previous_raw_index = self.previous_raw_index;
        let maximum_shift = self.viewport_extent as f32 * self.options.estimator.max_motion_ratio;
        let accepted_offset = step
            .motion
            .offset()
            .filter(|offset| *offset != 0 && offset.unsigned_abs() as f32 <= maximum_shift);
        let mut branch = StitchBranch::NoMovement;
        let mut growth = 0;
        let mut canvas_band_height = None;
        if let Some(offset) = accepted_offset {
            let transition = self.state.transition(offset)?;
            let extent = transition.next.canvas_height(self.viewport_extent)?;
            let (width, height) = match self.options.axis {
                StitchAxis::Vertical => (self.canvas.width(), extent),
                StitchAxis::Horizontal => (extent, self.canvas.height()),
            };
            check_output_pixels(width, height, self.max_output_pixels)?;
            branch = transition.branch;
            growth = transition.growth;
            if growth != 0 {
                canvas_band_height = Some(compose(
                    &mut self.canvas,
                    &incoming,
                    offset,
                    growth,
                    step.moving_span,
                )?);
            }

            // All fallible work is complete. Contained motion also changes
            // the window, but never needs to read or repaint the canvas.
            self.state = transition.next;
            self.canvas_window = None;
            self.estimation_cache.invalidate_reference();
            self.accepted_count += 1;
        }

        // Both counts are bounded by the checked input index. Only a proven
        // stationary frame can anchor another raw match without a placement.
        self.processed_count += 1;
        self.previous_at_position = accepted_offset.is_some() || step.stationary;
        let old = std::mem::replace(&mut self.previous_raw, incoming);
        if previous_raw_index == 0 && accepted_offset.is_none() {
            self.canvas_window = Some(old);
        }
        self.previous_raw_index = index;
        Ok(StitchDecision {
            input_index: index,
            previous_raw_index,
            exact_duplicate: false,
            reference_mode: step.reference,
            motion: Some(step.motion.outcome),
            confidence: Some(step.motion.confidence),
            accepted_offset,
            branch,
            before,
            after: self.snapshot(),
            growth,
            canvas_band_height,
            motion_diagnostics: Some(step.motion.diagnostics),
        })
    }
}

#[cfg(test)]
pub(crate) fn stitch(
    frames: &[Frame],
    options: StitchOptions,
) -> Result<StitchResult, StitchError> {
    stitch_iter(frames.iter().cloned().map(Ok), options)
}

#[cfg(feature = "full-image-io")]
pub fn stitch_files(
    paths: &[PathBuf],
    options: StitchOptions,
) -> Result<StitchResult, StitchError> {
    stitch_iter(paths.iter().map(Frame::decode), options)
}

#[cfg(any(test, feature = "full-image-io"))]
pub fn stitch_iter<I>(frames: I, options: StitchOptions) -> Result<StitchResult, StitchError>
where
    I: IntoIterator<Item = Result<Frame, StitchError>>,
{
    let mut stitcher = Stitcher::new(options)?;
    let mut decisions = Vec::new();
    for frame in frames {
        let decision = stitcher.push(frame?)?;
        if options.record_decisions {
            decisions.extend(decision);
        }
    }
    Ok(StitchResult {
        image: stitcher.finish()?,
        decisions,
    })
}

#[cfg(test)]
#[path = "stitcher_cache_tests.rs"]
mod cache_tests;

#[cfg(test)]
mod tests {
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

    fn estimate(outcome: MotionOutcome) -> StepEstimate {
        StepEstimate {
            motion: MotionEstimate {
                outcome,
                confidence: 1.0,
                diagnostics: MotionDiagnostics::at(MotionStage::Selected),
            },
            reference: ReferenceMode::CanvasWindow,
            moving_span: None,
            stationary: false,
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
                let motion = || estimate(MotionOutcome::Motion { offset });
                let accepted = accumulator.commit(1, solid(1, 12, 10), motion()).unwrap();
                assert_eq!(
                    (accumulator.canvas.width(), accumulator.canvas.height()),
                    boundary
                );
                let image = accumulator.canvas.materialize().unwrap();
                let state = accumulator.snapshot();
                assert!(matches!(
                    accumulator.commit(2, solid(2, 12, 10), motion()),
                    Err(StitchError::OutputTooLarge { .. })
                ));
                assert_eq!(accumulator.snapshot(), state);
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
        assert_eq!(frames.len(), outcomes.len() + 1);
        let options = StitchOptions {
            axis,
            ..StitchOptions::default()
        };
        let mut accumulator = StitchAccumulator::new(frames[0].clone(), options, u64::MAX).unwrap();
        let decisions = outcomes
            .iter()
            .enumerate()
            .map(|(i, &outcome)| {
                accumulator
                    .commit(i + 1, frames[i + 1].clone(), estimate(outcome))
                    .unwrap()
            })
            .collect();
        StitchResult {
            image: accumulator.canvas.materialize().unwrap(),
            decisions,
        }
    }

    fn horizontal_row(values: &[u8], height: u32) -> Frame {
        let pixels = (0..height).flat_map(|_| values.iter().copied()).collect();
        Frame::new(values.len() as u32, height, PixelFormat::Gray8, pixels).unwrap()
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
    fn default_incremental_stitcher_returns_the_recorded_batch_decision() {
        let frames = vec![solid(1, 5, 8), solid(1, 5, 8)];
        let options = StitchOptions {
            record_decisions: true,
            ..StitchOptions::default()
        };
        let batch = stitch(&frames, options).unwrap();
        let mut incremental = Stitcher::new(StitchOptions::default()).unwrap();
        assert_eq!(incremental.push(frames[0].clone()).unwrap(), None);
        let decision = incremental.push(frames[1].clone()).unwrap().unwrap();
        assert_eq!(batch.decisions, [decision]);
        assert_eq!(incremental.finish().unwrap(), batch.image);
    }

    #[test]
    fn axis_exports_select_the_same_nonzero_range() {
        let frame = Frame::new(7, 5, PixelFormat::Rgba8, (0..140).collect()).unwrap();
        for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
            let mut stitcher = Stitcher::new(StitchOptions {
                axis,
                ..StitchOptions::default()
            })
            .unwrap();
            stitcher.push(frame.clone()).unwrap();
            let expected = match axis {
                StitchAxis::Vertical => frame.crop(0, 1, 7, 3),
                StitchAxis::Horizontal => frame.crop(1, 0, 3, 5),
            }
            .unwrap();
            let snapshot = stitcher.snapshot_axis(1, 4).unwrap();
            assert_eq!(snapshot.materialize().unwrap(), expected);
            assert_eq!(stitcher.materialize_axis(1, 4).unwrap(), expected);
            let scaled = stitcher
                .render_scaled_axis(1, 3, expected.width(), expected.height())
                .unwrap();
            assert_eq!(scaled, expected);
        }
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
        let frames = vec![solid(1, 5, 8); 3];
        let run = || {
            stitch(
                &frames,
                StitchOptions {
                    record_decisions: true,
                    ..Default::default()
                },
            )
            .unwrap()
        };
        #[cfg(feature = "perf-instrumentation")]
        let result = {
            let (result, work) = crate::perf::capture(run);
            assert_eq!(
                work.calls[crate::perf::Stage::PixelRegistration as usize],
                0
            );
            result
        };
        #[cfg(not(feature = "perf-instrumentation"))]
        let result = run();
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
        let frames = [solid(1, 5, 8), solid(2, 5, 8), solid(2, 5, 8)];
        let result = stitch(
            &frames,
            StitchOptions {
                record_decisions: true,
                ..Default::default()
            },
        )
        .unwrap();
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
        assert_eq!(result.decisions[2].growth, 2);
        assert_eq!(result.decisions[2].canvas_band_height, Some(4));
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
