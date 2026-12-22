use super::*;
use crate::{FastCheck, MotionStage, PixelFormat};
use std::sync::Arc;

fn texture(axis: StitchAxis, cross: u32, position: u32, format: PixelFormat, seed: u32) -> Frame {
    let (width, height) = match axis {
        StitchAxis::Vertical => (cross, 256),
        StitchAxis::Horizontal => (256, cross),
    };
    let mut pixels = Vec::with_capacity((width * height * format.channels()) as usize);
    for y in 0..height {
        for x in 0..width {
            let (cross, primary) = match axis {
                StitchAxis::Vertical => (x, y + position),
                StitchAxis::Horizontal => (y, x + position),
            };
            let mut hash = (cross / 4).wrapping_mul(0xc2b2_ae35)
                ^ (primary / 4).wrapping_mul(0x27d4_eb2d)
                ^ seed;
            hash ^= hash >> 16;
            hash = hash.wrapping_mul(0x7feb_352d);
            let gray = (hash >> 24) as u8;
            pixels.extend(std::iter::repeat_n(gray, format.channels() as usize));
        }
    }
    Frame::new(width, height, format, pixels).unwrap()
}

fn animated(frame: &Frame, value: u8) -> Frame {
    let mut changed = frame.clone();
    let channels = frame.pixel_format().channels() as usize;
    for y in 32..56 {
        for x in 32..56 {
            let byte = (y * frame.width() as usize + x) * channels;
            changed.pixels_mut()[byte..byte + channels.min(3)].fill(value);
        }
    }
    changed
}

fn uncached(frames: &[Frame], options: StitchOptions) -> StitchResult {
    let mut stitcher = Stitcher::new(options).unwrap();
    let mut decisions = Vec::new();
    for frame in frames {
        if let Some(accumulator) = &mut stitcher.accumulator {
            accumulator.estimation_cache = EstimationCache::default();
            accumulator.canvas_window = None;
        }
        decisions.extend(stitcher.push(frame.clone()).unwrap());
    }
    StitchResult {
        image: stitcher.finish().unwrap(),
        decisions,
    }
}

#[test]
fn cached_stitching_preserves_decisions_and_pixels_across_reference_transitions() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        for cross in [320, 1024] {
            for format in [PixelFormat::Gray8, PixelFormat::Rgb8, PixelFormat::Rgba8] {
                let frame = |position| texture(axis, cross, position, format, 0);
                let initial = frame(128);
                let mut border = initial.clone();
                border.pixels_mut()[0] ^= 0xff;
                let mut frames = vec![
                    initial.clone(),
                    animated(&initial, 0),
                    animated(&initial, 255),
                    animated(&initial, 255),
                    border,
                    initial.clone(),
                    frame(64),
                    frame(0),
                    initial.clone(),
                    animated(&initial, 0),
                    animated(&initial, 255),
                    frame(256),
                    frame(128),
                    frame(256),
                ];
                // Mixed shared and owned inputs must obey the same cache lifecycle.
                for index in (0..frames.len()).step_by(2) {
                    let source = &frames[index];
                    frames[index] = Frame::from_shared_buffer(
                        source.width(),
                        source.height(),
                        format,
                        Arc::new(source.pixels().to_vec()),
                    )
                    .unwrap();
                }
                let options = StitchOptions {
                    axis,
                    record_decisions: true,
                    ..Default::default()
                };
                let expected = uncached(&frames, options);
                let actual = stitch(&frames, options).unwrap();
                assert_eq!(actual, expected, "{axis:?} {cross} {format:?}");
                for branch in [
                    StitchBranch::Skip,
                    StitchBranch::NoMovement,
                    StitchBranch::Append,
                    StitchBranch::Prepend,
                    StitchBranch::Contained,
                ] {
                    assert!(
                        actual.decisions.iter().any(|d| d.branch == branch),
                        "missing {branch:?}"
                    );
                }
                assert!(actual.decisions.iter().any(|d| {
                    d.motion_diagnostics
                        .as_ref()
                        .is_some_and(|m| m.stage == MotionStage::IdenticalInterior)
                }));
                assert!(actual.decisions.iter().any(|d| {
                    d.motion_diagnostics
                        .as_ref()
                        .is_some_and(|m| m.stage == MotionStage::FastMatch)
                }));
                let mut streaming = Stitcher::new(options).unwrap();
                for (index, input) in frames.iter().enumerate() {
                    if index == 3 {
                        let wrong = Frame::new(5, 5, PixelFormat::Gray8, vec![0; 25]).unwrap();
                        assert!(streaming.push(wrong).is_err());
                    }
                    let decision = streaming.push(input.clone()).unwrap();
                    assert_eq!(
                        decision.as_ref(),
                        index.checked_sub(1).map(|i| &expected.decisions[i])
                    );
                }
                assert_eq!(streaming.finish().unwrap(), expected.image);
            }
        }
    }
}

#[test]
#[cfg(feature = "perf-instrumentation")]
fn shared_reference_needs_only_one_zero_shift_map_on_a_cold_start() {
    use crate::perf::{Stage, capture};
    let frame = |value| Frame::new(256, 192, PixelFormat::Gray8, vec![value; 256 * 192]).unwrap();
    let first = frame(70);
    let incoming = frame(76);
    let mut estimator = VerticalMotionEstimator::new(first.geometry(), Default::default()).unwrap();
    let (shared, work) = capture(|| estimator.estimate(&first, &first, &incoming).unwrap());
    assert_eq!(work.calls[Stage::Grayscale as usize], 1);
    assert_eq!(work.calls[Stage::SimilarityMaps as usize], 1);
    let (separate, work) = capture(|| {
        estimator
            .estimate(&first, &first.clone(), &incoming)
            .unwrap()
    });
    assert_eq!(work.calls[Stage::SimilarityMaps as usize], 2);
    assert_eq!(shared, separate);
}

#[test]
fn exact_visible_color_match_ignores_alpha_and_resets_scene_cut_history() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let frame = |position| texture(axis, 320, position, PixelFormat::Rgba8, 0);
        let first = frame(0);
        let mut next = frame(64);
        for pixel in next.pixels_mut().chunks_exact_mut(4) {
            pixel[3] ^= 255;
        }
        let mut estimator =
            VerticalMotionEstimator::new_for_axis(first.geometry(), axis, Default::default())
                .unwrap();
        estimator.restore_scene_cut_streak(2);
        let result = estimator.estimate(&first, &first, &next).unwrap();
        assert_eq!(result.offset(), Some(-64));
        assert_eq!(result.diagnostics.stage, MotionStage::FastMatch);
        assert_eq!(result.diagnostics.fast.exact, FastCheck::Matched);
        assert_eq!(result.diagnostics.fast.edges, FastCheck::Skipped);
        assert_eq!(estimator.scene_cut_streak(), 0);

        // A difference in a visible channel at every pixel precludes an exact match.
        for difference in [1, 3, 4, 7, 8, 9] {
            let mut repainted = next.clone();
            for pixel in repainted.pixels_mut().chunks_exact_mut(4) {
                pixel[2] = if pixel[2] >= difference {
                    pixel[2] - difference
                } else {
                    pixel[2] + difference
                };
            }
            let result = estimator.estimate(&first, &first, &repainted).unwrap();
            assert_ne!(result.diagnostics.fast.exact, FastCheck::Matched);
            assert_ne!(result.diagnostics.fast.edges, FastCheck::Matched);
            if difference <= 8 {
                assert_eq!(result.diagnostics.fast.color, FastCheck::Matched);
                assert_eq!(result.diagnostics.reference_keypoints, 0);
            } else {
                assert_ne!(result.diagnostics.stage, MotionStage::FastMatch);
                assert!(result.diagnostics.reference_keypoints > 0);
            }
            assert_eq!(result.offset(), Some(-64));
        }
    }
}

#[test]
fn an_exact_tie_advances_only_the_raw_input_and_recovery_uses_the_committed_reference() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        for format in [PixelFormat::Gray8, PixelFormat::Rgb8, PixelFormat::Rgba8] {
            let frame = |position| texture(axis, 320, position, format, 0);
            let initial = frame(0);
            // Swapping the two halves admits both +128 and -128.
            let mut tied = initial.clone();
            let row_bytes = initial.width() as usize * format.channels() as usize;
            match axis {
                StitchAxis::Vertical => tied.pixels_mut().rotate_left(row_bytes * 128),
                StitchAxis::Horizontal => {
                    for row in tied.pixels_mut().chunks_exact_mut(row_bytes) {
                        row.rotate_left(row_bytes / 2);
                    }
                }
            }
            let shared = Frame::from_shared_buffer(
                tied.width(),
                tied.height(),
                format,
                Arc::new(tied.into_buffer()),
            )
            .unwrap();
            let mut stitcher = Stitcher::new(StitchOptions {
                axis,
                ..Default::default()
            })
            .unwrap();
            stitcher.push(initial.clone()).unwrap();
            let rejected = stitcher.push(shared).unwrap().unwrap();
            assert_eq!(rejected.growth, 0);
            assert_eq!(rejected.after.viewport_position, 0);
            assert_eq!(rejected.motion, Some(crate::MotionOutcome::Indeterminate));
            let diagnostics = rejected.motion_diagnostics.unwrap();
            assert_eq!(
                diagnostics.evidence,
                crate::MotionEvidence::Ambiguous(vec![-128, 128])
            );
            assert_eq!(diagnostics.stage, MotionStage::LowConfidence);
            assert!(stitcher.image().unwrap() == initial);
            let recovered = stitcher.push(frame(148)).unwrap().unwrap();
            assert_eq!(recovered.previous_raw_index, 1);
            assert_eq!(recovered.accepted_offset, Some(-148));
            assert_eq!(recovered.growth, 148);
            assert_eq!(recovered.reference_mode, ReferenceMode::CanvasWindow);
            let reverse = stitcher.push(frame(52)).unwrap().unwrap();
            assert_eq!(reverse.accepted_offset, Some(96));
            assert_eq!(reverse.growth, 0);
            assert_eq!(reverse.after.viewport_position, 52);
        }
    }
}

#[test]
fn cached_scene_cut_streak_and_reset_match_uncached_estimation() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let frames: Vec<_> = (0..5)
            .map(|seed| texture(axis, 1024, 0, PixelFormat::Rgba8, seed * 0x1234_5678))
            .collect();
        let options = StitchOptions {
            axis,
            record_decisions: true,
            ..Default::default()
        };
        let expected = uncached(&frames, options);
        assert!(expected.decisions.iter().any(|d| {
            d.motion_diagnostics
                .as_ref()
                .is_some_and(|m| m.stage == MotionStage::SceneCut)
        }));
        let mut streaming = Stitcher::new(options).unwrap();
        let mut decisions = Vec::new();
        for frame in &frames {
            decisions.extend(streaming.push(frame.clone()).unwrap());
        }
        assert_eq!(decisions, expected.decisions);
        streaming.reset();
        // A new reference of the same geometry must not reuse the old scene.
        let new_frames: Vec<_> = frames.into_iter().rev().collect();
        let expected = uncached(&new_frames, options);
        decisions.clear();
        for frame in &new_frames {
            decisions.extend(streaming.push(frame.clone()).unwrap());
        }
        assert_eq!(decisions, expected.decisions);
        assert_eq!(streaming.finish().unwrap(), expected.image);
    }
}

#[test]
fn rejected_growth_leaves_the_next_estimate_unchanged() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let options = StitchOptions {
            axis,
            record_decisions: true,
            ..Default::default()
        };
        let frame = |position, seed| texture(axis, 320, position, PixelFormat::Gray8, seed);
        let stitcher_at_limit = || {
            let mut stitcher = Stitcher::new_with_pixel_limit(options, 320 * 256).unwrap();
            stitcher.push(frame(128, 0)).unwrap();
            for seed in 1..=2 {
                stitcher.push(frame(0, seed * 0x1234_5678)).unwrap();
            }
            stitcher
        };
        let mut control = stitcher_at_limit();
        let mut retried = stitcher_at_limit();
        assert!(matches!(
            retried.push(frame(192, 0)),
            Err(StitchError::OutputTooLarge { .. })
        ));

        let next = frame(0, 3 * 0x1234_5678);
        let expected = control.push(next.clone()).unwrap().unwrap();
        assert_eq!(
            expected.motion_diagnostics.as_ref().unwrap().stage,
            MotionStage::SceneCut,
            "{axis:?}"
        );
        assert_eq!(retried.push(next).unwrap(), Some(expected), "{axis:?}");
        assert_eq!(retried.finish().unwrap(), control.finish().unwrap());
    }
}

#[test]
#[cfg(feature = "perf-instrumentation")]
fn canvas_windows_are_loaded_once_per_position_and_only_on_demand() {
    use crate::perf::{Stage, capture};
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let frame = |position| texture(axis, 320, position, PixelFormat::Gray8, 0);
        let first = frame(128);
        let blank = |level| {
            Frame::new(
                first.width(),
                first.height(),
                PixelFormat::Gray8,
                vec![level; 320 * 256],
            )
            .unwrap()
        };
        let mut stitcher = Stitcher::new(StitchOptions {
            axis,
            ..Default::default()
        })
        .unwrap();
        stitcher.push(first.clone()).unwrap();
        let mut check = |input, expected_offset, reads| {
            let (decision, work) = capture(|| stitcher.push(input).unwrap().unwrap());
            assert_eq!(
                decision.accepted_offset, expected_offset,
                "{axis:?} {decision:?}"
            );
            assert_eq!(work.calls[Stage::ReferencePreparation as usize], reads);
            assert_eq!(
                work.calls[Stage::CanvasComposition as usize],
                u64::from(decision.growth > 0)
            );
            decision
        };
        check(frame(192), Some(-64), 0);
        check(frame(160), Some(32), 0);
        check(blank(17), None, 1);
        check(blank(18), None, 0);
        let stationary = check(frame(160), None, 0);
        assert_eq!(
            stationary.motion_diagnostics.unwrap().stage,
            MotionStage::IdenticalInterior
        );
        let moved = check(frame(96), Some(64), 0);
        assert_eq!(moved.reference_mode, ReferenceMode::Viewport);
        // Both prepends end at position zero. They still change the window.
        for position in [64, 32] {
            check(blank(19), None, 1);
            let recovered = check(frame(position), Some(32), 0);
            assert_eq!(recovered.reference_mode, ReferenceMode::CanvasWindow);
            assert_eq!(recovered.after.viewport_position, 0);
        }
    }
}
