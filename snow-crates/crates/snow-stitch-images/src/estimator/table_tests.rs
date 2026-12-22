use super::*;
use crate::{StitchOptions, stitch};

fn match_viewport(
    previous: &Frame,
    incoming: &Frame,
    options: StitchOptions,
) -> Option<MotionEstimate> {
    let mut estimator =
        VerticalMotionEstimator::new_for_axis(previous.geometry(), options.axis, options.estimator)
            .unwrap();
    let step = estimator.probe(
        ReferenceMode::Viewport,
        &mut Comparison::new(previous),
        previous,
        incoming,
    )?;
    step.motion.offset().map(|_| step.motion)
}

fn ambiguous_offsets(diagnostics: &MotionDiagnostics) -> &[i32] {
    let MotionEvidence::Ambiguous(offsets) = &diagnostics.evidence else {
        panic!("expected competing offsets, got {diagnostics:?}");
    };
    offsets
}

fn gray_view(axis: StitchAxis, cross: u32, extent: u32, pixel: impl Fn(u32, u32) -> u8) -> Frame {
    let (width, height) = match axis {
        StitchAxis::Vertical => (cross, extent),
        StitchAxis::Horizontal => (extent, cross),
    };
    let mut pixels = Vec::with_capacity((width * height) as usize);
    for y in 0..height {
        for x in 0..width {
            pixels.push(match axis {
                StitchAxis::Vertical => pixel(x, y),
                StitchAxis::Horizontal => pixel(y, x),
            });
        }
    }
    Frame::new(width, height, PixelFormat::Gray8, pixels).unwrap()
}

// A 24-pixel grid with a row identifier in the seven pixels before the full search's
// first proposal column. A 379-pixel scroll also aligns the grid at 91 pixels.
fn marked_grid(axis: StitchAxis, position: u32, extent: u32, period: Option<u32>) -> Frame {
    gray_view(axis, 1024, extent, |cross, y| {
        let row = y + position;
        if cross < 7 {
            let id = period.map_or(row, |p| row % p);
            (id.wrapping_mul(0x9e37_79b9) >> 24) as u8
        } else if row.is_multiple_of(24) || cross.is_multiple_of(64) {
            175
        } else if (6..17).contains(&(row % 24)) && (9..38).contains(&(cross % 64)) && cross % 5 != 0
        {
            48
        } else {
            248
        }
    })
}

#[test]
fn disjoint_overlaps_in_a_pane_between_sample_columns_cannot_grow_the_canvas() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let frame = |position| {
            gray_view(axis, 256, 256, |x, y| {
                if !(65..95).contains(&x) {
                    return 240;
                }
                // Only one half has unique patches, but both halves match exactly.
                let row = (y + position) % 256;
                let id = if row < 128 { row % 32 } else { row };
                (id * 37) as u8
            })
        };
        let a = frame(0);
        let b = frame(128);
        for (first, next) in [(&a, &b), (&b, &a)] {
            let mut stitcher = crate::Stitcher::new(StitchOptions {
                axis,
                ..Default::default()
            })
            .unwrap();
            stitcher.push(first.clone()).unwrap();
            let decision = stitcher.push(next.clone()).unwrap().unwrap();
            assert_eq!(decision.accepted_offset, None, "{axis:?}");
            assert_eq!(decision.growth, 0);
            let diagnostics = decision.motion_diagnostics.unwrap();
            assert_eq!(ambiguous_offsets(&diagnostics), [-128, 128]);
            assert_eq!(diagnostics.fast.exact, crate::FastCheck::Ambiguous);
            assert_eq!(stitcher.finish().unwrap(), *first);
        }
    }
}

#[test]
fn repeated_rows_with_a_marker_leaving_the_viewport_have_one_exact_shift() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let frame = |position, extent| {
            gray_view(axis, 512, extent, |x, y| {
                let row = y + position;
                let marker = (112..184).contains(&x) && ((184..208).contains(&row) || row >= 428);
                let id = if marker { row } else { row % 24 };
                (id * 37) as u8
            })
        };
        let a = frame(0, 768);
        let b = frame(217, 768);
        for (first, next, expected) in [(&a, &b, -217), (&b, &a, 217)] {
            let mut stitcher = crate::Stitcher::new(StitchOptions {
                axis,
                ..Default::default()
            })
            .unwrap();
            stitcher.push(first.clone()).unwrap();
            let decision = stitcher.push(next.clone()).unwrap().unwrap();
            assert_eq!(decision.accepted_offset, Some(expected), "{axis:?}");
            assert_eq!(decision.growth, 217);
            assert_eq!(stitcher.finish().unwrap(), frame(0, 985));
        }
    }
}

#[test]
fn exposure_changes_cannot_hide_the_true_periodic_shift() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let frame = |position, bias| {
            gray_view(axis, 256, 256, |x, y| {
                let row = y + position;
                // One level of exposure makes the next period look identical
                // everywhere except the nonrepeating first column of tiles.
                let level = if x < 32 {
                    row * 37 % 128
                } else {
                    (row % 24) * 37 % 128 + row / 24
                };
                (level + bias) as u8
            })
        };
        let a = frame(0, 1);
        let b = frame(35, 0);
        for (first, next, expected) in [(&a, &b, -35), (&b, &a, 35)] {
            let mut estimator =
                VerticalMotionEstimator::new_for_axis(first.geometry(), axis, Default::default())
                    .unwrap();
            let estimate = estimator.estimate(first, first, next).unwrap();
            assert_eq!(estimate.offset(), Some(expected), "{axis:?} {estimate:?}");
        }
    }
}

#[test]
fn alternating_exposure_cannot_reverse_a_periodic_scroll() {
    // The two shifts (-85 and +216) agree between the proposal columns.
    // At the wrong period a constant exposure change even explains the shading.
    let panel = |x: u32, row: u32, phase: u32, marked: bool| {
        let id = if marked && (254..258).contains(&x) {
            row
        } else {
            row % 301
        };
        let seed = id.wrapping_mul(0x27d4_eb2d) ^ x.wrapping_mul(0x85eb_ca6b);
        let level = (seed ^ (seed >> 15)).wrapping_mul(0xc2b2_ae35) % 205;
        (20 + level + 11 * phase + (row + phase) % 2) as u8
    };
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        for extent in [461, 512] {
            for (marked, repaint) in [(false, false), (false, true), (true, false)] {
                let a = gray_view(axis, 512, extent, |x, y| panel(x, y, 0, marked));
                let b = gray_view(axis, 512, extent, |x, y| {
                    let level = panel(x, y + 85, 1, marked);
                    if repaint && y == 250 && x == 255 {
                        255 - level
                    } else {
                        level
                    }
                });
                for (first, next, shift) in [(&a, &b, -85), (&b, &a, 85)] {
                    let mut stream = crate::Stitcher::new(StitchOptions {
                        axis,
                        ..Default::default()
                    })
                    .unwrap();
                    stream.push(first.clone()).unwrap();
                    let d = stream.push(next.clone()).unwrap().unwrap();
                    assert_eq!(
                        d.accepted_offset,
                        marked.then_some(shift),
                        "{axis:?} {extent} {d:?}"
                    );
                    let diagnostics = d.motion_diagnostics.unwrap();
                    if !marked {
                        assert_eq!(d.growth, 0);
                        assert!(ambiguous_offsets(&diagnostics).contains(&shift));
                        assert_eq!(stream.finish().unwrap(), *first);
                        continue;
                    }
                    assert_eq!(d.growth, 85);
                    assert_eq!(diagnostics.stage, MotionStage::Registered);
                    assert!(diagnostics.mutual_matches > 0);
                    let MotionEvidence::Verified(overlap) = diagnostics.evidence else {
                        panic!("expected verified pixels, got {diagnostics:?}");
                    };
                    assert_eq!(overlap.offset, shift);
                    assert!(overlap.blocks > 0 && overlap.alignment_error > 0.0);
                    assert!(overlap.residual_gain >= d.confidence.unwrap());
                    let band = d.canvas_band_height.unwrap();
                    let seam = if shift < 0 { extent + 85 - band } else { band };
                    let expected = gray_view(axis, 512, extent + 85, |x, y| {
                        panel(x, y, u32::from(y >= seam), true)
                    });
                    assert!(
                        stream.finish().unwrap() == expected,
                        "{axis:?} {extent} {shift}"
                    );
                }
            }
        }
    }
}

#[test]
fn brightening_a_stationary_gradient_cannot_create_motion() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let a = gray_view(axis, 256, 240, |_, y| y as u8);
        let b = gray_view(axis, 256, 240, |_, y| y as u8 + 5);
        let mut estimator =
            VerticalMotionEstimator::new_for_axis(a.geometry(), axis, Default::default()).unwrap();
        assert_eq!(estimator.estimate(&a, &a, &b).unwrap().offset(), None);
    }
}

#[test]
fn exact_patches_resolve_a_grid_before_features_in_all_directions() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let first = marked_grid(axis, 0, 768, None);
        let second = marked_grid(axis, 379, 768, None);
        let expected = marked_grid(axis, 0, 768 + 379, None);
        for (a, b, offset) in [(&first, &second, -379), (&second, &first, 379)] {
            let mut stitcher = crate::Stitcher::new(StitchOptions {
                axis,
                ..Default::default()
            })
            .unwrap();
            stitcher.push(a.clone()).unwrap();
            #[cfg(feature = "perf-instrumentation")]
            crate::perf::reset();
            let decision = stitcher.push(b.clone()).unwrap().unwrap();
            let diagnostics = decision.motion_diagnostics.unwrap();
            assert_eq!(
                diagnostics.stage,
                MotionStage::FastMatch,
                "{axis:?} {offset}"
            );
            let MotionEvidence::Verified(overlap) = diagnostics.evidence else {
                panic!("expected a verified overlap");
            };
            assert_eq!(overlap.offset, offset);
            assert_eq!(decision.accepted_offset, Some(offset));
            assert_eq!(overlap.alignment_error, 0.0);
            assert_eq!(diagnostics.reference_keypoints, 0);
            #[cfg(feature = "perf-instrumentation")]
            {
                use crate::perf::{Stage, snapshot};
                for stage in [
                    Stage::Grayscale,
                    Stage::SimilarityMaps,
                    Stage::FeatureExtraction,
                    Stage::DescriptorMatching,
                    Stage::CandidateScoring,
                    Stage::Refinement,
                ] {
                    assert_eq!(snapshot().calls[stage as usize], 0);
                }
            }
            assert_eq!(stitcher.finish().unwrap(), expected);
        }
    }
}

#[test]
fn exact_band_scans_agree_in_serial_and_parallel_pools() {
    let pool = |threads| {
        rayon::ThreadPoolBuilder::new()
            .num_threads(threads)
            .build()
            .unwrap()
    };
    let serial = pool(1);
    let parallel = pool(4);
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let a = marked_grid(axis, 0, 768, None);
        let b = marked_grid(axis, 379, 768, None);
        let estimate = || {
            VerticalMotionEstimator::new_for_axis(a.geometry(), axis, Default::default())
                .unwrap()
                .estimate(&a, &a, &b)
                .unwrap()
        };
        let expected = serial.install(estimate);
        assert_eq!(expected.diagnostics.fast.exact, crate::FastCheck::Matched);
        assert_eq!(expected, parallel.install(estimate));
    }
}

#[test]
fn interleaved_patches_pool_distinct_bands_before_verifying_motion() {
    use crate::FastCheck::{Matched, Skipped, TooFewBands};

    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        // At this width the primary layout samples even columns in the upper
        // half and odd columns below. Only four bands contain unique labels,
        // all in even columns. Neither layout can establish motion alone.
        let frame = |position: u32, bias: u8| {
            gray_view(axis, 256, 192, |x, y| {
                let row = y + position;
                let value = if x.is_multiple_of(2) && (80..144).contains(&row) {
                    let seed = (row * 317 + x).wrapping_mul(0x9e37_79b9);
                    (((seed ^ (seed >> 16)).wrapping_mul(0x7feb_352d) >> 28) * 10) as u8
                } else {
                    [40, 120, 200][row as usize % 3]
                };
                value + bias
            })
        };
        let first = frame(0, 0);
        for bias in [0, 4] {
            let second = frame(16, bias);
            for (a, b, shift) in [(&first, &second, -16), (&second, &first, 16)] {
                let estimate =
                    VerticalMotionEstimator::new_for_axis(a.geometry(), axis, Default::default())
                        .unwrap()
                        .estimate(a, a, b)
                        .unwrap();
                assert_eq!(
                    estimate.offset(),
                    Some(shift),
                    "{axis:?} {bias} {estimate:?}"
                );
                assert_eq!(
                    estimate.diagnostics.stage,
                    MotionStage::FastMatch,
                    "{estimate:?}"
                );
                let checks = estimate.diagnostics.fast;
                assert_eq!(checks.exact, TooFewBands);
                assert_eq!(checks.edges, TooFewBands);
                assert_eq!(checks.color, TooFewBands);
                assert_eq!(
                    checks.interleaved_edges,
                    if bias == 0 { Matched } else { TooFewBands }
                );
                assert_eq!(
                    checks.interleaved_color,
                    if bias == 0 { Skipped } else { Matched }
                );
            }
        }
    }
}

#[test]
fn clipping_the_search_window_does_not_make_a_repeating_marker_unique() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        // Both -97 and (period - 97) align the visible pattern. With longer
        // periods the central rows can appear only once in the reference.
        for period in [384, 480, 528, 552] {
            let a = marked_grid(axis, 0, 768, Some(period));
            let b = marked_grid(axis, 97, 768, Some(period));
            for (reference, next) in [(&a, &b), (&b, &a)] {
                let result = RegistrationSearch::new(reference, reference, next, axis, 460, 0.65)
                    .fast_match(&mut Default::default());
                assert!(result.is_err(), "{axis:?}, {period}, {result:?}");
            }
        }
    }
}

#[test]
fn indistinguishable_grid_offsets_cannot_win_by_shortlist_order() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        for step in [97, 139, 179, 201, 233, 275, 323, 379] {
            for repeating in [false, true] {
                let frame = |position| {
                    let mut frame = marked_grid(axis, position, 768, None);
                    if repeating {
                        // Only the seven marker columns differ from the unique control.
                        // Their 384-row period is invisible to the 64 proposal columns.
                        for y in 0..768 {
                            let row = y + position;
                            for x in 0..7 {
                                let index = match axis {
                                    StitchAxis::Vertical => y * 1024 + x,
                                    StitchAxis::Horizontal => x * 768 + y,
                                };
                                frame.pixels_mut()[index as usize] = ((row * 29) ^ (row / 3)) as u8;
                            }
                        }
                    }
                    frame
                };
                let first = frame(0);
                let mut stitcher = crate::Stitcher::new(StitchOptions {
                    axis,
                    ..Default::default()
                })
                .unwrap();
                stitcher.push(first.clone()).unwrap();
                let decision = stitcher.push(frame(step)).unwrap().unwrap();
                let diagnostics = decision.motion_diagnostics.unwrap();
                if repeating {
                    assert_eq!(decision.accepted_offset, None, "{axis:?} {step}");
                    assert_eq!(decision.growth, 0);
                    assert_eq!(diagnostics.stage, MotionStage::LowConfidence);
                    for offset in [-(step as i32), 384 - step as i32] {
                        assert!(
                            ambiguous_offsets(&diagnostics).contains(&offset),
                            "{axis:?} {step} {diagnostics:?}"
                        );
                    }
                    assert!(stitcher.finish().unwrap() == first);
                } else {
                    assert_eq!(decision.accepted_offset, Some(-(step as i32)));
                    assert_eq!(diagnostics.stage, MotionStage::FastMatch);
                    assert!(stitcher.finish().unwrap() == marked_grid(axis, 0, 768 + step, None));
                }
            }
        }
    }
}

#[test]
fn a_single_interior_marker_can_rule_out_many_periodic_rivals() {
    let frame = |position| {
        let mut frame = marked_grid(StitchAxis::Vertical, position, 768, Some(24));
        for row in 0..768 {
            // Neither the outer columns nor the common anchor sees this marker.
            frame.pixels_mut()[row * 1024 + 87] =
                ((row as u32 + position).wrapping_mul(0x9e37_79b9) >> 24) as u8;
        }
        frame
    };
    let first = frame(0);
    let second = frame(49);
    for (reference, next) in [(&first, &second), (&second, &first)] {
        let search =
            RegistrationSearch::new(reference, reference, next, StitchAxis::Vertical, 460, 0.65);
        assert!(search.ambiguity().is_none());
    }
}

#[test]
fn a_single_repaint_cannot_hide_two_exact_overlaps_beyond_it() {
    let mut reference = marked_grid(StitchAxis::Vertical, 0, 768, Some(24));
    let incoming = marked_grid(StitchAxis::Vertical, 1, 768, Some(24));
    // Each of the first 18 candidates contradicts the same reference pixel.
    // The two remaining negative displacements exclude it entirely.
    reference.pixels_mut()[410 * 1024 + 87] ^= 255;
    let mut estimator =
        VerticalMotionEstimator::new(reference.geometry(), Default::default()).unwrap();
    let estimate = estimator
        .estimate(&reference, &reference, &incoming)
        .unwrap();
    assert_eq!(estimate.outcome, crate::MotionOutcome::Indeterminate);
    assert_eq!(estimate.diagnostics.stage, MotionStage::LowConfidence);
    assert_eq!(estimate.diagnostics.fast.exact, crate::FastCheck::Ambiguous);
    assert_eq!(ambiguous_offsets(&estimate.diagnostics), [-433, -457]);
}

#[test]
fn a_repeating_narrow_pane_has_two_credible_shifts() {
    let frame = |position: u32| {
        let mut pixels = vec![224; 256 * 256];
        for y in 0..256 {
            let value = ((y + position) % 192).wrapping_mul(0x9e37_79b9) >> 24;
            let start = y as usize * 256 + 118;
            pixels[start..start + 20].fill(value as u8);
        }
        Frame::new(256, 256, PixelFormat::Gray8, pixels).unwrap()
    };
    let first = frame(0);
    let next = frame(81);
    let mut estimator = VerticalMotionEstimator::new(first.geometry(), Default::default()).unwrap();
    let estimate = estimator.estimate(&first, &first, &next).unwrap();
    assert_eq!(ambiguous_offsets(&estimate.diagnostics), [-81, 111]);
    assert_eq!(estimate.diagnostics.fast.exact, crate::FastCheck::Ambiguous);
    assert_eq!(estimate.outcome, crate::MotionOutcome::Indeterminate);
}

#[test]
fn exact_rivals_need_texture_even_when_their_overlaps_are_disjoint() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let a = marked_grid(axis, 0, 768, Some(912));
        let b = marked_grid(axis, 453, 768, Some(912));
        for (reference, incoming, expected) in [(&a, &b, [-453, 459]), (&b, &a, [-459, 453])] {
            let mut estimator = VerticalMotionEstimator::new_for_axis(
                reference.geometry(),
                axis,
                Default::default(),
            )
            .unwrap();
            let estimate = estimator.estimate(reference, reference, incoming).unwrap();
            assert_eq!(ambiguous_offsets(&estimate.diagnostics), expected);
            assert_eq!(estimate.outcome, crate::MotionOutcome::Indeterminate);
        }
        // Both halves line up exactly, but one is blank. Only the textured
        // overlap supplies evidence of a displacement.
        let half = |upper: bool| {
            let pixels = (0..256_u32)
                .flat_map(|y| {
                    (0..256_u32).map(move |x| {
                        let row = if axis == StitchAxis::Vertical { y } else { x };
                        if (row < 128) == upper {
                            (row % 128) as u8
                        } else {
                            240
                        }
                    })
                })
                .collect();
            Frame::new(256, 256, PixelFormat::Gray8, pixels).unwrap()
        };
        let reference = half(false);
        let incoming = half(true);
        let search = RegistrationSearch::new(&reference, &reference, &incoming, axis, 153, 0.65);
        assert!(search.ambiguity().is_none());
    }
}

#[test]
fn exact_edges_match_over_a_stationary_gradient_without_features() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let frame = |position: u32, repeat: bool| {
            let mut pixels = Vec::new();
            for y in 0..288_u32 {
                for x in 0..288_u32 {
                    let (along, cross) = if axis == StitchAxis::Vertical {
                        (y, x)
                    } else {
                        (x, y)
                    };
                    let row = along + position;
                    // Every patch contains a background pixel whose shifted color
                    // changes. The foreground and its immediate edges are unchanged.
                    pixels.push(match row % 12 {
                        0..=3 => {
                            let seed = (row * 317 + cross).wrapping_mul(0x9e37_79b9);
                            let value = if repeat {
                                seed
                            } else {
                                (seed ^ (seed >> 16)).wrapping_mul(0x7feb_352d)
                            };
                            (value >> 25) as u8
                        }
                        7 => 225 + (along % 17) as u8,
                        _ => 232,
                    });
                }
            }
            Frame::new(288, 288, PixelFormat::Gray8, pixels).unwrap()
        };
        // Nearly repeating foregrounds can match more than one displacement.
        // A failed separation check must not open the more permissive retry.
        let reference = frame(65, true);
        let similar = frame(0, true);
        let mut estimator =
            VerticalMotionEstimator::new_for_axis(reference.geometry(), axis, Default::default())
                .unwrap();
        let ambiguous = estimator
            .estimate(&reference, &reference, &similar)
            .unwrap();
        assert_eq!(
            ambiguous.diagnostics.fast.edges,
            crate::FastCheck::Ambiguous
        );
        assert_eq!(ambiguous.diagnostics.fast.color, crate::FastCheck::Skipped);
        assert_eq!(
            ambiguous.diagnostics.fast.interleaved_edges,
            crate::FastCheck::Skipped
        );
        assert_eq!(
            ambiguous.diagnostics.fast.interleaved_color,
            crate::FastCheck::Skipped
        );
        assert_eq!(ambiguous.outcome, crate::MotionOutcome::Indeterminate);

        let first = frame(0, false);
        let second = frame(65, false);
        for (a, b, shift) in [(&first, &second, -65), (&second, &first, 65)] {
            let mut estimator =
                VerticalMotionEstimator::new_for_axis(a.geometry(), axis, Default::default())
                    .unwrap();
            #[cfg(feature = "perf-instrumentation")]
            crate::perf::reset();
            let estimate = estimator.estimate(a, a, b).unwrap();
            assert_eq!(estimate.offset(), Some(shift), "{axis:?} {estimate:?}");
            assert_eq!(
                estimate.diagnostics.fast.exact,
                crate::FastCheck::TooFewBands
            );
            assert_eq!(estimate.diagnostics.fast.edges, crate::FastCheck::Matched);
            assert_eq!(estimate.diagnostics.fast.color, crate::FastCheck::Skipped);
            assert_eq!(
                estimate.diagnostics.fast.interleaved_edges,
                crate::FastCheck::Skipped
            );
            assert!(estimate.confidence >= 0.75);
            #[cfg(feature = "perf-instrumentation")]
            for stage in [
                crate::perf::Stage::FeatureExtraction,
                crate::perf::Stage::Grayscale,
            ] {
                assert_eq!(crate::perf::snapshot().calls[stage as usize], 0);
            }
        }
    }
}

// Several short repeating labels in each column, with different periods across columns.
// Matching a single cell or even a whole row of grid corners admits several displacements.
fn table(axis: StitchAxis, extent: u32, scroll: u32) -> Frame {
    let across = 544;
    let (width, height) = match axis {
        StitchAxis::Vertical => (across, extent),
        StitchAxis::Horizontal => (extent, across),
    };
    let mut pixels = Vec::with_capacity((width * height) as usize);
    for y in 0..height {
        for x in 0..width {
            let (cross, along) = match axis {
                StitchAxis::Vertical => (x, y),
                StitchAxis::Horizontal => (y, x),
            };
            let value = if along < 40 || along >= extent - 24 {
                110 + ((cross / 13 + along.min(extent - along) / 3) % 5) as u8 * 12
            } else {
                let page = along - 40 + scroll;
                let row = page / 22;
                let col = cross / 68;
                let x = cross % 68;
                let y = page % 22;
                if x == 0 || y == 0 {
                    190
                } else if (6..53).contains(&x) && (5..16).contains(&y) {
                    let label = if col == 1 {
                        row
                    } else {
                        row % [3, 4, 5, 2][col as usize % 4]
                    };
                    let bits =
                        ((col * 61 + label * 17 + x / 7) * 701 + y / 2).wrapping_mul(0x9e37_79b9);
                    if x % 7 < 5 && (bits >> (x % 7)) & 1 != 0 {
                        48
                    } else {
                        248
                    }
                } else {
                    248
                }
            };
            pixels.push(value);
        }
    }
    Frame::new(width, height, PixelFormat::Gray8, pixels).unwrap()
}

#[test]
fn pixel_verification_requires_a_unique_supported_displacement_in_range() {
    let viewport = 256;
    let make_frame = |shift: u32, period: u32, cross_range: std::ops::Range<u32>| {
        let pixels = (0..viewport)
            .flat_map(|y| {
                let band = y >= 16 && y < viewport - 16;
                let cross_range = cross_range.clone();
                (0..viewport).map(move |x| {
                    let row = if band && cross_range.contains(&x) {
                        (y + shift) % period
                    } else {
                        y
                    };
                    ((row * 31) ^ (x * 7 + row / 3)) as u8
                })
            })
            .collect();
        Frame::new(viewport, viewport, PixelFormat::Gray8, pixels).unwrap()
    };
    let check = |reference, previous, incoming, limit| {
        RegistrationSearch::new(
            reference,
            previous,
            incoming,
            StitchAxis::Vertical,
            limit,
            MotionEstimatorOptions::default().min_confidence,
        )
        .register(&[])
    };
    let first = make_frame(0, 1000, 0..viewport);
    let second = make_frame(71, 1000, 0..viewport);
    let third = make_frame(96, 1000, 0..viewport);
    use registration::Registration::*;
    assert!(matches!(
        check(&first, &second, &third, 96),
        Verified(m) if m.overlap.offset == -96 && m.overlap.alignment_error == 0.0
    ));
    // The last raw input is only 25 pixels away. The window limit and offset
    // apply to the active reference, which may be older after a rejection.
    let fast = |limit| {
        RegistrationSearch::new(&first, &second, &third, StitchAxis::Vertical, limit, 0.65)
            .fast_match(&mut Default::default())
    };
    assert_eq!(fast(96).unwrap().overlap.offset, -96);
    assert!(fast(95).is_err());
    let out_of_range = check(&first, &second, &third, 95);
    assert!(!matches!(out_of_range, Verified(_)), "{out_of_range:?}");
    assert!(matches!(
        check(&third, &second, &first, 96),
        Verified(m) if m.overlap.offset == 96 && m.overlap.alignment_error == 0.0
    ));
    assert!(matches!(check(&first, &first, &first, 120), Unavailable));
    let periodic = make_frame(0, 37, 0..viewport);
    let shifted = make_frame(71, 37, 0..viewport);
    assert!(matches!(
        check(&periodic, &periodic, &shifted, 120),
        Ambiguous(_)
    ));
    let animated = make_frame(71, 1000, 96..160);
    assert!(matches!(check(&first, &first, &animated, 120), Unavailable));
    let mut split = second.clone();
    for y in 0..viewport as usize {
        let start = (y * viewport as usize) + viewport as usize / 2;
        let end = (y + 1) * viewport as usize;
        split.pixels_mut()[start..end].copy_from_slice(&third.pixels()[start..end]);
    }
    assert!(
        RegistrationSearch::new(&first, &first, &split, StitchAxis::Vertical, 120, 0.65)
            .fast_match(&mut Default::default())
            .is_err()
    );
    let mut noisy = second.clone();
    noisy.pixels_mut()[128 * viewport as usize..129 * viewport as usize].fill(255);
    assert!(matches!(
        check(&first, &first, &noisy, 120),
        Verified(m) if m.overlap.offset == -71 && m.overlap.alignment_error > 0.0
    ));
}

#[test]
fn sparse_row_labels_survive_a_dense_highlight_and_reversals() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let view = |start: u32, extent| {
            gray_view(axis, 1024, extent, |x, y| {
                let row = y + start;
                if x >= 16 && !(288..352).contains(&row) {
                    return 245;
                }
                let seed = row.wrapping_mul(0x27d4_eb2d) ^ x.wrapping_mul(0x85eb_ca6b);
                ((seed ^ (seed >> 15)).wrapping_mul(0xc2b2_ae35) >> 24) as u8
            })
        };
        let positions = [96, 52, 96, 153, 96, 52, 0, 52, 96, 153, 201];
        let frames = positions.map(|position| view(position, 640));
        let options = StitchOptions {
            axis,
            record_decisions: true,
            ..Default::default()
        };
        let result = stitch(&frames, options).unwrap();
        for (decision, pair) in result.decisions.iter().zip(positions.windows(2)) {
            assert_eq!(
                decision.accepted_offset,
                Some(pair[0] as i32 - pair[1] as i32)
            );
            let diagnostics = decision.motion_diagnostics.as_ref().unwrap();
            assert_eq!(
                diagnostics.stage,
                MotionStage::FastMatch,
                "{axis:?} {pair:?}"
            );
            assert_eq!(decision.reference_mode, crate::ReferenceMode::Viewport);
        }
        assert!(result.image == view(0, 841), "{axis:?}");
    }
}

#[test]
fn reversing_a_sparse_proposal_still_verifies_the_requested_displacement() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let view = |position: u32| {
            gray_view(axis, 384, 384, |x, y| {
                // Only the first four primary bands sample this column. The
                // top two leave the overlap in one direction. Keep contrast
                // below the edge retry's floor so only exact matches vote.
                if x != 3 {
                    return 240;
                }
                let hash = (y + position).wrapping_mul(0x27d4_eb2d);
                200 + ((hash ^ (hash >> 15)).wrapping_mul(0xc2b2_ae35) >> 28) as u8
            })
        };
        let options = StitchOptions {
            axis,
            ..Default::default()
        };
        for (from, to) in [(0, 64), (64, 0)] {
            let motion = match_viewport(&view(from), &view(to), options).unwrap();
            let expected = from as i32 - to as i32;
            assert_eq!(motion.offset(), Some(expected));
            assert_eq!(motion.diagnostics.fast.reversed, expected > 0);
            let MotionEvidence::Verified(overlap) = motion.diagnostics.evidence else {
                panic!("missing native verification");
            };
            assert_eq!(overlap.offset, expected);
            assert_eq!(overlap.alignment_error, 0.0);
        }
    }
}

#[test]
fn opposing_panes_cannot_win_by_reversing_the_samples() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let view = |reversed| {
            gray_view(axis, 384, 384, |x, y| {
                let row = if (x < 192) == reversed { y + 48 } else { y };
                let seed = row.wrapping_mul(0x27d4_eb2d) ^ x.wrapping_mul(0x85eb_ca6b);
                ((seed ^ (seed >> 15)).wrapping_mul(0xc2b2_ae35) >> 24) as u8
            })
        };
        let options = StitchOptions {
            axis,
            ..Default::default()
        };
        let a = view(false);
        let b = view(true);
        for (from, to) in [(&a, &b), (&b, &a)] {
            assert!(match_viewport(from, to, options).is_none());
        }
    }
}

#[test]
fn a_scrolling_pane_must_extend_across_the_viewport_to_outvote_fixed_panels() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let view = |position, active: std::ops::Range<u32>| {
            gray_view(axis, 512, 512, |x, y| {
                let row = if (128..256).contains(&x) && active.contains(&y) {
                    y + position
                } else {
                    y
                };
                let seed = row.wrapping_mul(0x27d4_eb2d) ^ x.wrapping_mul(0x85eb_ca6b);
                ((seed ^ (seed >> 15)).wrapping_mul(0xc2b2_ae35) >> 24) as u8
            })
        };
        let options = StitchOptions {
            axis,
            ..Default::default()
        };
        let initial = view(0, 0..512);
        let scrolled = view(48, 0..512);
        for (from, to, expected) in [(&initial, &scrolled, -48), (&scrolled, &initial, 48)] {
            let motion = match_viewport(from, to, options).unwrap();
            assert_eq!(motion.offset(), Some(expected));
        }
        assert!(match_viewport(&initial, &view(48, 160..352), options).is_none());
        assert!(match_viewport(&initial, &view(48, 112..400), options).is_none());
    }
}

#[test]
fn reversing_inside_a_list_with_fixed_controls_preserves_fast_matches() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let view = |position: u32| {
            gray_view(axis, 384, 512, |x, y| {
                // Most of the viewport is stationary. Repeated separators alone
                // cannot identify a row, and its label covers only a few columns.
                let row = if !(112..432).contains(&y) {
                    y
                } else {
                    let row = y + position;
                    if row.is_multiple_of(32) {
                        return 180;
                    }
                    if x >= 136 || row % 32 >= 24 {
                        return 248;
                    }
                    row
                };
                let seed = row.wrapping_mul(0x27d4_eb2d) ^ x.wrapping_mul(0x85eb_ca6b);
                ((seed ^ (seed >> 15)).wrapping_mul(0xc2b2_ae35) >> 24) as u8
            })
        };
        for positions in [
            &[0, 51, 98, 160, 207][..],
            &[207, 160, 98, 51, 0],
            &[98, 51, 98, 160, 98, 51, 0, 51, 98, 160, 207],
        ] {
            let mut stream = crate::Stitcher::new(StitchOptions {
                axis,
                ..Default::default()
            })
            .unwrap();
            let mut low = positions[0];
            let mut high = low;
            stream.push(view(low)).unwrap();
            for pair in positions.windows(2) {
                let [from, to] = [pair[0], pair[1]];
                let decision = stream.push(view(to)).unwrap().unwrap();
                let growth = low.saturating_sub(to) + to.saturating_sub(high);
                low = low.min(to);
                high = high.max(to);
                assert_eq!(decision.accepted_offset, Some(from as i32 - to as i32));
                assert_eq!(decision.growth, growth);
                assert_eq!(decision.after.viewport_position, i64::from(to - low));
                let diagnostics = decision.motion_diagnostics.unwrap();
                assert_eq!(
                    diagnostics.stage,
                    MotionStage::FastMatch,
                    "{axis:?} {pair:?}: {diagnostics:?}"
                );
            }
        }
    }
}

#[test]
fn repeated_table_cells_stitch_to_the_source_in_both_directions() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        for positions in [[0, 187, 408, 577], [577, 408, 187, 0]] {
            let frames = positions.map(|position| table(axis, 512, position));
            let result = stitch(
                &frames,
                StitchOptions {
                    axis,
                    record_decisions: true,
                    ..Default::default()
                },
            )
            .unwrap();
            for (d, pair) in result.decisions.iter().zip(positions.windows(2)) {
                assert_eq!(
                    d.accepted_offset,
                    Some(pair[0] as i32 - pair[1] as i32),
                    "{axis:?}: {d:?}"
                );
            }
            assert!(result.decisions.iter().any(|d| {
                matches!(
                    d.motion_diagnostics.as_ref().unwrap().evidence,
                    MotionEvidence::Verified(_)
                )
            }));
            assert!(
                result.image == table(axis, 512 + 577, 0),
                "{axis:?} {positions:?}"
            );
        }
    }
}

fn color_view(axis: StitchAxis, position: u32, marker: bool, dirty_line: bool) -> Frame {
    let size = 512;
    let mut pixels = Vec::new();
    for y in 0..size {
        for x in 0..size {
            let (along, cross) = match axis {
                StitchAxis::Vertical => (y, x),
                StitchAxis::Horizontal => (x, y),
            };
            let page = along + position;
            let mut seed = (page % 256).wrapping_mul(0x27d4_eb2d) ^ cross.wrapping_mul(0x85eb_ca6b);
            seed ^= seed >> 15;
            let value = (seed.wrapping_mul(0xc2b2_ae35) >> 24) as u8;
            let rgb = if marker && cross == 0 {
                if page % 509 < 255 {
                    [255, 0, 0]
                } else {
                    [0, 131, 0]
                }
            } else if dirty_line && along == 200 {
                [255 - value; 3]
            } else {
                [value; 3]
            };
            pixels.extend(rgb);
            // Alpha changes everywhere, independently of the motion.
            pixels.push(position as u8);
        }
    }
    Frame::new(size, size, PixelFormat::Rgba8, pixels).unwrap()
}

#[test]
fn periodic_aliases_preserve_the_canvas_and_a_full_color_marker_resolves_them() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        for dirty in [false, true] {
            let first = color_view(axis, 0, false, false);
            let incoming = color_view(axis, 275, false, dirty);
            let result = stitch(
                &[first.clone(), incoming],
                StitchOptions {
                    axis,
                    record_decisions: true,
                    ..Default::default()
                },
            )
            .unwrap();
            let d = &result.decisions[0];
            assert_eq!(
                d.motion,
                Some(crate::MotionOutcome::Indeterminate),
                "{axis:?}, dirty={dirty}: {d:?}"
            );
            assert_eq!(d.growth, 0);
            assert_eq!(result.image, first);
            assert!(ambiguous_offsets(d.motion_diagnostics.as_ref().unwrap()).len() >= 2);
        }
        let first = color_view(axis, 0, true, false);
        let incoming = color_view(axis, 275, true, false);
        let mut estimator =
            VerticalMotionEstimator::new_for_axis(first.geometry(), axis, Default::default())
                .unwrap();
        assert_eq!(
            estimator
                .estimate(&first, &first, &incoming)
                .unwrap()
                .offset(),
            Some(-275)
        );
        assert_eq!(
            estimator
                .estimate(&incoming, &incoming, &first)
                .unwrap()
                .offset(),
            Some(275)
        );
    }
}

#[test]
fn excluding_a_repaint_from_a_shorter_overlap_cannot_disambiguate_periodic_motion() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let first = color_view(axis, 0, false, false);
        let mut incoming = color_view(axis, 275, false, false);
        for along in 200..224 {
            for cross in 129..153 {
                let (x, y) = match axis {
                    StitchAxis::Vertical => (cross, along),
                    StitchAxis::Horizontal => (along, cross),
                };
                let start = (512 * y + x) * 4;
                for channel in &mut incoming.pixels_mut()[start..start + 3] {
                    *channel ^= 255;
                }
            }
        }
        for confidence in [MotionEstimatorOptions::default().min_confidence, 1.0] {
            let options = MotionEstimatorOptions {
                min_confidence: confidence,
                ..Default::default()
            };
            let mut estimator =
                VerticalMotionEstimator::new_for_axis(first.geometry(), axis, options).unwrap();
            for (reference, next) in [(&first, &incoming), (&incoming, &first)] {
                let result = estimator.estimate(reference, reference, next).unwrap();
                assert_eq!(
                    result.outcome,
                    crate::MotionOutcome::Indeterminate,
                    "{result:?}"
                );
                assert!(ambiguous_offsets(&result.diagnostics).len() >= 2);
            }
        }
    }
}

#[test]
fn featureless_translation_survives_a_redrawn_line_in_both_directions() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let make = |position: u32, dirty| {
            let size = 256;
            let mut pixels = Vec::new();
            for y in 0..size {
                for x in 0..size {
                    let along = match axis {
                        StitchAxis::Vertical => y,
                        StitchAxis::Horizontal => x,
                    };
                    let hash = (along + position).wrapping_mul(0x27d4_eb2d);
                    let value = ((hash ^ (hash >> 15)).wrapping_mul(0xc2b2_ae35) >> 24) as u8;
                    pixels.push(if dirty && along == 80 {
                        255 - value
                    } else {
                        value
                    });
                }
            }
            Frame::new(size, size, PixelFormat::Gray8, pixels).unwrap()
        };
        let first = make(0, false);
        let next = make(71, true);
        let mut estimator =
            VerticalMotionEstimator::new_for_axis(first.geometry(), axis, Default::default())
                .unwrap();
        for (reference, incoming, d) in [(&first, &next, -71), (&next, &first, 71)] {
            let estimate = estimator.estimate(reference, reference, incoming).unwrap();
            assert_eq!(estimate.offset(), Some(d), "{estimate:?}");
            assert_eq!(estimate.diagnostics.mutual_matches, 0);
            let MotionEvidence::Verified(overlap) = estimate.diagnostics.evidence else {
                panic!("expected a verified overlap");
            };
            assert!(overlap.alignment_error > 0.0 && overlap.alignment_error < 1.0);
        }
        let mut strict = VerticalMotionEstimator::new_for_axis(
            first.geometry(),
            axis,
            MotionEstimatorOptions {
                min_confidence: 1.0,
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(
            strict.estimate(&first, &first, &next).unwrap().offset(),
            None
        );
        assert_eq!(
            strict
                .estimate(&first, &first, &make(71, false))
                .unwrap()
                .offset(),
            Some(-71)
        );
    }
}

#[test]
fn translating_a_small_widget_preserves_a_stationary_viewport() {
    let axis = StitchAxis::Vertical;
    let first = color_view(axis, 0, true, false);
    let mut incoming = first.clone();
    for y in 192..320 {
        let from = 192 + (y - 192 + 15) % 128;
        let source = (from * 512 + 192) * 4;
        let target = (y * 512 + 192) * 4;
        incoming.pixels_mut()[target..target + 128 * 4]
            .copy_from_slice(&first.pixels()[source..source + 128 * 4]);
    }
    let result = stitch(
        &[first.clone(), incoming],
        StitchOptions {
            axis,
            record_decisions: true,
            ..Default::default()
        },
    )
    .unwrap();
    assert_eq!(result.decisions[0].accepted_offset, None);
    assert_eq!(result.image, first);
}

#[test]
fn pixel_verification_distinguishes_local_animation_from_narrow_scroll() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let make = |position: u32, local_animation| {
            let extent = 512;
            let active = if local_animation { 206..306 } else { 25..487 };
            let mut pixels = Vec::with_capacity((extent * extent) as usize);
            for y in 0..extent {
                for x in 0..extent {
                    let (along, cross) = match axis {
                        StitchAxis::Vertical => (y, x),
                        StitchAxis::Horizontal => (x, y),
                    };
                    let value = if active.contains(&along) && (224..288).contains(&cross) {
                        let hash = (along + position).wrapping_mul(0x27d4_eb2d_u32);
                        let stripe = (hash ^ (hash >> 15)).wrapping_mul(0xc2b2_ae35) >> 24;
                        20 + (stripe % 210) as u8
                    } else if local_animation && (18..50).contains(&x) && (20..52).contains(&y) {
                        // A small anchor confirms that the surrounding viewport is stationary.
                        (((y - 20) * 29 + (x - 18) * 37) % 251) as u8
                    } else {
                        248
                    };
                    pixels.push(value);
                }
            }
            Frame::new(extent, extent, PixelFormat::Gray8, pixels).unwrap()
        };
        let options = StitchOptions {
            axis,
            record_decisions: true,
            ..Default::default()
        };

        let first = make(0, true);
        let next = make(15, true);
        for (reference, incoming) in [(&first, &next), (&next, &first)] {
            let result = stitch(&[reference.clone(), incoming.clone()], options).unwrap();
            let decision = &result.decisions[0];
            assert_eq!(decision.accepted_offset, None, "{axis:?}: {decision:?}");
            assert_eq!(decision.growth, 0);
            assert_eq!(result.image, *reference);
        }

        let first = make(0, false);
        let next = make(15, false);
        for (reference, incoming, offset) in [(&first, &next, -15), (&next, &first, 15)] {
            let result = stitch(&[reference.clone(), incoming.clone()], options).unwrap();
            let decision = &result.decisions[0];
            assert_eq!(
                decision.accepted_offset,
                Some(offset),
                "{axis:?}: {decision:?}"
            );
            assert_eq!(decision.growth, 15);
            assert!(matches!(
                decision.motion_diagnostics.as_ref().unwrap().evidence,
                MotionEvidence::Verified(_)
            ));
        }
    }
}

fn striped_motion_frames(axis: StitchAxis, background_shift: u32) -> [Frame; 2] {
    let size = 512_u32;
    let frame = |stripe_shift: u32, background_shift: u32| {
        let pixels = (0..size)
            .flat_map(|y| {
                (0..size).map(move |x| {
                    let (along, cross) = match axis {
                        StitchAxis::Vertical => (y, x),
                        StitchAxis::Horizontal => (x, y),
                    };
                    // Every eighth pixel is the center of a proposal sampling column.
                    let shift = if cross % 8 == 4 {
                        stripe_shift
                    } else {
                        background_shift
                    };
                    let hash =
                        (along + shift).wrapping_mul(0x27d4_eb2d) ^ cross.wrapping_mul(0x85eb_ca6b);
                    ((hash ^ (hash >> 15)).wrapping_mul(0xc2b2_ae35) >> 24) as u8
                })
            })
            .collect();
        Frame::new(size, size, PixelFormat::Gray8, pixels).unwrap()
    };
    [frame(0, 0), frame(71, background_shift)]
}

#[test]
fn sampled_stripes_do_not_extend_a_stationary_canvas() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let frames = striped_motion_frames(axis, 0);
        let result = stitch(
            &frames,
            StitchOptions {
                axis,
                record_decisions: true,
                ..Default::default()
            },
        )
        .unwrap();
        let decision = &result.decisions[0];
        assert_eq!(decision.accepted_offset, None, "{axis:?}: {decision:?}");
        assert_eq!(result.image, frames[0]);
    }
}

#[test]
fn sampled_stripes_do_not_override_the_viewport_displacement() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let result = stitch(
            &striped_motion_frames(axis, 83),
            StitchOptions {
                axis,
                record_decisions: true,
                ..Default::default()
            },
        )
        .unwrap();
        let decision = &result.decisions[0];
        assert_eq!(
            decision.accepted_offset,
            Some(-83),
            "{axis:?}: {decision:?}"
        );
        assert_eq!(decision.growth, 83);
    }
}

#[test]
fn alternating_lines_preserve_table_and_featureless_scroll_steps() {
    let positions = [0, 187, 408, 577];
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        for featureless in [false, true] {
            let mut stream = crate::Stitcher::new(StitchOptions {
                axis,
                ..Default::default()
            })
            .unwrap();
            for (index, &position) in positions.iter().enumerate() {
                let mut frame = if featureless {
                    gray_view(axis, 544, 512, |_, y| {
                        ((y + position).wrapping_mul(0x9e37_79b9) >> 25) as u8
                    })
                } else {
                    table(axis, 512, position)
                };
                if index % 2 == 1 {
                    let width = frame.width() as usize;
                    for (i, pixel) in frame.pixels_mut().iter_mut().enumerate() {
                        let row = match axis {
                            StitchAxis::Vertical => i / width,
                            StitchAxis::Horizontal => i % width,
                        };
                        *pixel += u8::from(row % 2 == 0);
                    }
                }
                if let Some(d) = stream.push(frame).unwrap() {
                    let step = position - positions[index - 1];
                    assert_eq!(
                        d.accepted_offset,
                        Some(-(step as i32)),
                        "{axis:?} {featureless} {d:?}"
                    );
                    assert_eq!(d.growth, step);
                    assert_eq!(d.after.viewport_position, i64::from(position));
                }
            }
        }
    }
}

#[test]
fn repeated_table_cells_keep_their_offsets_across_local_repaints() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let positions = [0, 187, 408, 577];
        let mut frames = positions.map(|p| table(axis, 512, p));
        for (index, frame) in frames.iter_mut().enumerate().skip(1) {
            let width = frame.width() as usize;
            let line = 80 + index * 7;
            for cross in 0..544 {
                let pixel = match axis {
                    StitchAxis::Vertical => line * width + cross,
                    StitchAxis::Horizontal => cross * width + line,
                };
                frame.pixels_mut()[pixel] ^= 255;
            }
        }
        let result = stitch(
            &frames,
            StitchOptions {
                axis,
                record_decisions: true,
                ..Default::default()
            },
        )
        .unwrap();
        assert_eq!(
            axis.primary_extent(result.image.width(), result.image.height()),
            1089
        );
        for (d, pair) in result.decisions.iter().zip(positions.windows(2)) {
            assert_eq!(
                d.accepted_offset,
                Some(pair[0] as i32 - pair[1] as i32),
                "{axis:?}: {d:?}"
            );
        }
    }
}

#[test]
fn competing_offsets_are_refined_inside_a_narrow_scrolling_pane() {
    // Only the central pane scrolls. Most of its texture repeats every 40 pixels.
    // A narrow column of nonrepeating content distinguishes the neighbouring copies.
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let make = |position: u32, repaint: bool| {
            let mut pixels = Vec::new();
            for y in 0..320 {
                for x in 0..320 {
                    let (along, cross) = match axis {
                        StitchAxis::Vertical => (y, x),
                        StitchAxis::Horizontal => (x, y),
                    };
                    let page = along + position;
                    let mut value = if (16..304).contains(&along) && (108..212).contains(&cross) {
                        let row = if (139..151).contains(&cross) {
                            page
                        } else {
                            page % 40
                        };
                        let hash = (row * 19 + cross).wrapping_mul(0x9e37_79b9);
                        (hash ^ (hash >> 17)) as u8
                    } else {
                        196
                    };
                    if repaint {
                        value = value.saturating_add(6);
                        if (72..86).contains(&along) && (166..182).contains(&cross) {
                            value ^= 255;
                        }
                    }
                    pixels.push(value);
                }
            }
            Frame::new(320, 320, PixelFormat::Gray8, pixels).unwrap()
        };
        let first = make(0, false);
        let next = make(69, true);
        for (reference, incoming, truth) in [(&first, &next, -69), (&next, &first, 69)] {
            let decision = RegistrationSearch::new(
                reference,
                reference,
                incoming,
                axis,
                150,
                MotionEstimatorOptions::default().min_confidence,
            )
            .register(&[0, truth + 40, truth - 1]);
            assert!(
                matches!(&decision, registration::Registration::Verified(m) if m.overlap.offset == truth),
                "{axis:?}: {decision:?}"
            );
            let mut estimator = VerticalMotionEstimator::new_for_axis(
                reference.geometry(),
                axis,
                Default::default(),
            )
            .unwrap();
            let estimate = estimator.estimate(reference, reference, incoming).unwrap();
            assert_eq!(estimate.offset(), Some(truth), "{axis:?}: {estimate:?}");
            assert_eq!(estimate.diagnostics.fast.color, crate::FastCheck::Matched);
            assert_eq!(
                estimate.diagnostics.fast.interleaved_edges,
                crate::FastCheck::Skipped
            );
            assert_eq!(estimate.diagnostics.stage, MotionStage::FastMatch);
        }
    }
}

#[test]
fn scrolling_keeps_its_offsets_across_exposure_changes_and_repaints() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        for positions in [[0, 187, 408, 577], [577, 408, 187, 0]] {
            let mut frames = positions.map(|position| table(axis, 512, position));
            for (index, frame) in frames.iter_mut().enumerate() {
                if index % 2 == 1 {
                    for value in frame.pixels_mut().iter_mut() {
                        *value = value.saturating_add(1);
                    }
                }
                let width = frame.width() as usize;
                for y in 72..96 {
                    let start = y * width + 150 + index * 11;
                    for value in &mut frame.pixels_mut()[start..start + 24] {
                        *value ^= 255;
                    }
                }
            }
            let result = stitch(
                &frames,
                StitchOptions {
                    axis,
                    record_decisions: true,
                    ..Default::default()
                },
            )
            .unwrap();
            for (decision, pair) in result.decisions.iter().zip(positions.windows(2)) {
                assert_eq!(
                    decision.accepted_offset,
                    Some(pair[0] as i32 - pair[1] as i32),
                    "{axis:?}: {decision:?}"
                );
            }
        }
    }
}
