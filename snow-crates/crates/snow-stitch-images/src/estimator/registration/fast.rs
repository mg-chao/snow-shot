//! Spatially distributed matches for a single translation. Any doubt leaves the
//! decision to the full search, including its comparison of competing periodic offsets.

use std::collections::BTreeMap;

use rayon::prelude::*;

use super::{
    Color, FitGrid, LANES, MAX_CANDIDATES, MIN_SUPPORTED_BANDS, Pair, VerificationGrid,
    VerifiedMatch, View, color_delta,
};
use crate::FastCheck;

pub(super) const BANDS: usize = 12;
const COLUMNS: usize = 16;
const MAX_ROWS: usize = 40;
// Both the fraction of agreeing patches and the independent verification must
// clear this floor, even when the full search permits weaker matches.
pub(super) const MIN_AGREEMENT: f32 = 0.75;

#[derive(PartialEq, Eq)]
struct Patch {
    band: usize,
    start: usize,
    rows: usize,
    columns: [usize; COLUMNS],
}

#[derive(Clone, Copy)]
pub(super) enum Layout {
    Primary,
    Interleaved,
}

impl Layout {
    fn patches(self, view: &View) -> impl Iterator<Item = Patch> {
        (0..BANDS * LANES).filter_map(move |index| self.patch(view, index))
    }

    fn patch(self, view: &View, index: usize) -> Option<Patch> {
        let band = index / LANES;
        let lane = index % LANES;
        let rows = (view.height / BANDS).min(MAX_ROWS);
        let top = band * view.height / BANDS;
        let bottom = (band + 1) * view.height / BANDS;
        // Reverse the stagger in adjacent bands to sample different parts of a row.
        let phase = if band.is_multiple_of(2) {
            lane
        } else {
            LANES - 1 - lane
        };
        let sample = |phase, subcolumn| Patch {
            band,
            start: top + (bottom - top - rows) * (2 * phase + 1) / (2 * LANES),
            rows,
            columns: std::array::from_fn(|i| {
                ((lane * COLUMNS + i) * BANDS + subcolumn) * view.width / (LANES * COLUMNS * BANDS)
            }),
        };
        let primary = sample(phase, band);
        match self {
            Self::Primary => Some(primary),
            Self::Interleaved => {
                // Shift both phases by half a cycle within the same band and lane.
                // On small views rounding can reproduce the original patch exactly.
                let other = sample((phase + LANES / 2) % LANES, (band + BANDS / 2) % BANDS);
                (other != primary).then_some(other)
            }
        }
    }
}

struct Edge {
    dy: usize,
    x: usize,
    color: Color,
    next: Color,
}

// The same exposure change at both ends can make a stationary ramp match a
// translation exactly. Only a change in the edge itself is evidence of motion.
fn changed_edges<'a>(
    pair: &'a Pair,
    patch: &'a Patch,
    contrast: u8,
) -> impl Iterator<Item = Edge> + 'a {
    (0..patch.rows - 1).flat_map(move |dy| {
        patch.columns.iter().filter_map(move |&x| {
            let y = patch.start + dy;
            let color = pair.incoming.native(y, x);
            let next = pair.incoming.native(y + 1, x);
            if difference(color, next) < contrast {
                return None;
            }
            let a = pair.reference.native(y, x);
            if difference(color, a) < contrast {
                return None;
            }
            let b = pair.reference.native(y + 1, x);
            (color_delta(color, a) != color_delta(next, b)).then_some(Edge { dy, x, color, next })
        })
    })
}

// Screen for a competing shift with the same nonzero exposure change across
// two bands. One changed edge per band keeps this linear in the scroll extent.
pub(super) fn has_exposure_rival(pair: &Pair, limit: i32, winner: i32) -> bool {
    let mut seen = vec![[0_i16; 3]; 2 * limit as usize + 1];
    let mut next_band = 0;
    for patch in Layout::Primary.patches(&pair.incoming) {
        if patch.band < next_band {
            continue;
        }
        let Some(Edge { dy, x, color, next }) = changed_edges(pair, &patch, 1).next() else {
            continue;
        };
        next_band = patch.band + 1;
        let y = patch.start + dy;
        let first = y.saturating_sub(limit as usize);
        let last = (y + limit as usize).min(pair.reference.height - 2);
        for r in first..=last {
            if r == y || y as i64 - r as i64 == i64::from(winner) {
                continue;
            }
            let a = pair.reference.native(r, x);
            if a == color {
                continue;
            }
            let delta = color_delta(color, a);
            if delta != color_delta(next, pair.reference.native(r + 1, x)) {
                continue;
            }
            let previous = &mut seen[y + limit as usize - r];
            if *previous == delta {
                return true;
            }
            *previous = delta;
        }
    }
    false
}

type Placements = (i32, Option<i32>);

fn patch_offsets(pair: &Pair, patch: &Patch) -> Option<Placements> {
    let reference = &pair.reference;
    let Edge { dy, x, color, next } = changed_edges(pair, patch, 1).next()?;
    // Check uniqueness across the entire reference. A repeated row does not become
    // distinctive just because its second copy falls outside the allowed movement.
    // One changing component rules out most rows. The full patch comparison
    // still checks every visible channel, including both pixels of the edge.
    let channel = (0..3).find(|&c| color[c] != next[c])?;
    // The same sampled columns are checked on every row of every placement.
    // Both views use the same format and physical strides, also after a crop.
    let columns = patch.columns.map(|x| x * reference.cross_stride);
    let anchor = dy * reference.along_stride + x * reference.cross_stride + channel;
    placements(
        patch.start,
        (0..=reference.height - patch.rows).filter(|&r| {
            let i = anchor + r * reference.along_stride;
            reference.pixels[i] == color[channel]
                && reference.pixels[i + reference.along_stride] == next[channel]
                && (0..patch.rows).all(|i| {
                    let a = (r + i) * reference.along_stride;
                    let b = (patch.start + i) * pair.incoming.along_stride;
                    columns
                        .iter()
                        .all(|&x| reference.color_at(a + x) == pair.incoming.color_at(b + x))
                })
        }),
    )
}

fn placements(start: usize, mut matches: impl Iterator<Item = usize>) -> Option<Placements> {
    let shift = |r: usize| (start as i64 - r as i64) as i32;
    let first = shift(matches.next()?);
    let second = matches.next().map(shift);
    // Two matches can expose a long period even when the middle of the viewport
    // looks unique. Very repetitive patches cannot narrow down the displacement.
    if second.is_some() && matches.next().is_some() {
        return None;
    }
    Some((first, second))
}

fn difference(a: Color, b: Color) -> u8 {
    a[0].abs_diff(b[0])
        .max(a[1].abs_diff(b[1]))
        .max(a[2].abs_diff(b[2]))
}

struct EdgePatch {
    patch: Patch,
    edges: [Edge; 3],
}

// Choose the same three changed edges for every displacement and both retries.
// A uniform background, including a low-contrast gradient, cannot vote by itself.
fn select_edges(pair: &Pair, patch: &Patch) -> Option<[Edge; 3]> {
    const CONTRAST: u8 = 20;
    let mut edges = changed_edges(pair, patch, CONTRAST);
    Some([edges.next()?, edges.next()?, edges.next()?])
}

#[derive(Default)]
pub(super) struct EdgePatches {
    selected: Vec<EdgePatch>,
    bands: u16,
}

impl EdgePatches {
    // Retain sparse patches even if the first layout alone cannot support
    // a match. Both layouts contribute to the same set of spatial bands.
    pub(super) fn extend(&mut self, pair: &Pair, layout: Layout) -> bool {
        let previous = self.selected.len();
        self.selected
            .par_extend((0..BANDS * LANES).into_par_iter().filter_map(|index| {
                let patch = layout.patch(&pair.incoming, index)?;
                let edges = select_edges(pair, &patch)?;
                Some(EdgePatch { patch, edges })
            }));
        for item in &self.selected[previous..] {
            self.bands |= 1 << item.patch.band;
        }
        self.selected.len() > previous && self.bands.count_ones() >= MIN_SUPPORTED_BANDS as u32
    }
}

fn retry_offsets<const TOLERANCE: u8>(
    pair: &Pair,
    candidates: &[i32],
    selected: &EdgePatch,
) -> Option<Placements> {
    let Patch {
        start,
        rows,
        ref columns,
        ..
    } = selected.patch;
    let matches = |r: usize| {
        selected.edges.iter().all(|&Edge { dy, x, color, next }| {
            difference(pair.reference.native(r + dy, x), color) <= TOLERANCE
                && difference(pair.reference.native(r + dy + 1, x), next) <= TOLERANCE
        }) && (TOLERANCE == 0
            || (0..rows).all(|i| {
                columns.iter().all(|&x| {
                    difference(
                        pair.reference.native(r + i, x),
                        pair.incoming.native(start + i, x),
                    ) <= TOLERANCE
                })
            }))
    };
    let last = pair.reference.height - rows;
    // Only a proposed shift may win. All reference positions, even those outside
    // the allowed scroll range, can demonstrate that a patch is not distinctive.
    let found = candidates
        .iter()
        .filter(|&&d| d != 0)
        .filter_map(|&d| start.checked_add_signed(-(d as isize)))
        .find(|&r| r <= last && matches(r))?;
    placements(
        start,
        std::iter::once(found).chain((0..=last).filter(|&r| r != found && matches(r))),
    )
}

#[derive(Default)]
struct Support {
    patches: usize,
    unique_bands: u16,
    possible_bands: u16,
}

#[derive(Default)]
struct Votes {
    offsets: BTreeMap<i32, Support>,
    total: usize,
}

impl Votes {
    // Patch cost varies with the number of plausible placements. Distribute
    // the searches but reduce their votes in deterministic spatial order.
    fn gather(
        &mut self,
        limit: i32,
        count: usize,
        find: impl Fn(usize) -> Option<(usize, Placements)> + Sync,
    ) {
        if rayon::current_num_threads() == 1 {
            for (band, offsets) in (0..count).filter_map(find) {
                self.add(band, offsets, limit);
            }
            return;
        }
        // Both layouts can reach the first retry together.
        let mut matches = [None; 2 * BANDS * LANES];
        let pending = &mut matches[..count];
        pending
            .par_iter_mut()
            .enumerate()
            .for_each(|(i, result)| *result = find(i));
        for &(band, offsets) in pending.iter().flatten() {
            self.add(band, offsets, limit);
        }
    }

    fn add(&mut self, band: usize, (first, second): Placements, limit: i32) {
        for offset in [Some(first), second].into_iter().flatten() {
            if offset.unsigned_abs() > limit as u32 {
                continue;
            }
            let support = self.offsets.entry(offset).or_default();
            support.possible_bands |= 1 << band;
            if second.is_none() {
                support.patches += 1;
                support.unique_bands |= 1 << band;
                self.total += 1;
            }
        }
    }
}

pub(super) fn exact(
    pair: &Pair,
    limit: i32,
    threshold: f32,
    verification: &mut VerificationGrid,
) -> Result<VerifiedMatch, FastCheck> {
    let view = &pair.incoming;
    if view.height / BANDS < 8 || view.width < LANES * COLUMNS || limit <= 0 {
        return Err(FastCheck::Skipped);
    }
    let mut votes = Votes::default();
    votes.gather(limit, BANDS * LANES, |index| {
        let patch = Layout::Primary.patch(view, index)?;
        Some((patch.band, patch_offsets(pair, &patch)?))
    });
    consensus(pair, threshold, verification, &votes)
}

// Each tolerance has its own evidence for one frame pair and one fixed shortlist.
// Extending the layout only requires searching the newly appended patches.
#[derive(Default)]
pub(super) struct Retry<const TOLERANCE: u8> {
    evaluated: usize,
    votes: Votes,
}

impl<const TOLERANCE: u8> Retry<TOLERANCE> {
    pub(super) fn evaluate(
        &mut self,
        pair: &Pair,
        limit: i32,
        threshold: f32,
        verification: &mut VerificationGrid,
        candidates: &[i32],
        patches: &EdgePatches,
    ) -> Result<VerifiedMatch, FastCheck> {
        if !candidates.iter().any(|&d| d != 0) {
            return Err(FastCheck::NoCandidates);
        }
        let pending = &patches.selected[self.evaluated..];
        self.votes.gather(limit, pending.len(), |index| {
            let item = &pending[index];
            Some((
                item.patch.band,
                retry_offsets::<TOLERANCE>(pair, candidates, item)?,
            ))
        });
        self.evaluated = patches.selected.len();
        consensus(pair, threshold, verification, &self.votes)
    }
}

fn consensus(
    pair: &Pair,
    threshold: f32,
    verification: &mut VerificationGrid,
    votes: &Votes,
) -> Result<VerifiedMatch, FastCheck> {
    let threshold = threshold.max(MIN_AGREEMENT);
    // A newly exposed strip can contain an isolated copy of an earlier label. Require
    // three quarters of unique patches to agree, spread along the scrolling direction.
    let (&offset, winner) = votes
        .offsets
        .iter()
        .max_by_key(|(_, v)| v.patches)
        .ok_or(FastCheck::TooFewBands)?;
    // Scattered matches to one or two labels are insufficient evidence. Check
    // for disagreement only once a hypothesis has distributed support.
    if winner.unique_bands.count_ones() < MIN_SUPPORTED_BANDS as u32 {
        return Err(FastCheck::TooFewBands);
    }
    if (winner.patches as f32) < votes.total as f32 * MIN_AGREEMENT {
        // A different sampling direction can resolve a split vote, but it
        // must account for plausible rivals from the original view too.
        for (&shift, support) in &votes.offsets {
            if support.possible_bands.count_ones() > 1 {
                if verification.rivals.len() >= MAX_CANDIDATES {
                    return Err(FastCheck::BudgetExceeded);
                }
                verification.rivals.push(shift);
            }
        }
        return Err(FastCheck::ConflictingVotes);
    }
    let fit = verification
        .verify(pair, offset, [0; 3], threshold)
        .ok_or(FastCheck::VerificationFailed)?;
    let mut confidence = 1.0 - fit.overlap.loss;
    let rivals = votes
        .offsets
        .iter()
        .filter(|&(&other, support)| other != offset && support.possible_bands.count_ones() > 1);
    for (index, (&other, _)) in rivals.enumerate() {
        // Bound the work on highly repetitive inputs. Compare only shared pixels,
        // so excluding a repaint cannot resolve a tie.
        if index >= MAX_CANDIDATES {
            return Err(FastCheck::BudgetExceeded);
        }
        let rival = pair.fit::<false>(other, [0; 3], FitGrid::Verification);
        confidence = confidence.min(fit.overlap.preference(&rival.overlap));
        if confidence < threshold {
            return Err(FastCheck::Ambiguous);
        }
    }
    Ok(VerifiedMatch::new(offset, fit, confidence))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{Frame, PixelFormat, StitchAxis};

    #[test]
    fn exact_placements_check_every_visible_channel_with_both_strides() {
        for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
            for format in [PixelFormat::Gray8, PixelFormat::Rgb8, PixelFormat::Rgba8] {
                let channels = format.channels() as usize;
                let frame = |shift: usize| {
                    let mut data = Vec::new();
                    for y in 0..151 {
                        for x in 0..167 {
                            let (row, col) = if axis == StitchAxis::Vertical {
                                (y, x)
                            } else {
                                (x, y)
                            };
                            for c in 0..channels {
                                data.push(if c == 3 {
                                    shift as u8
                                } else {
                                    ((row + shift) * 37 + col * 11 + c * 13) as u8
                                });
                            }
                        }
                    }
                    Frame::new(167, 151, format, data).unwrap()
                };
                let reference = frame(0);
                let mut incoming = frame(3);
                let view = View::native_only(&incoming, axis);
                let patch = Layout::Primary.patch(&view, 3 * LANES + 2).unwrap();
                let last = (patch.start + patch.rows - 1) * view.along_stride
                    + patch.columns[COLUMNS - 1] * view.cross_stride;
                let placements = |image: &Frame| {
                    let pair = Pair {
                        reference: View::native_only(&reference, axis),
                        raw: View::native_only(&reference, axis),
                        incoming: View::native_only(image, axis),
                    };
                    patch_offsets(&pair, &patch)
                };
                assert_eq!(placements(&incoming), Some((-3, None)));
                for c in 0..channels.min(3) {
                    incoming.pixels_mut()[last + c] ^= 1;
                    assert!(placements(&incoming).is_none());
                    incoming.pixels_mut()[last + c] ^= 1;
                }
            }
        }
    }

    #[test]
    fn interleaving_skips_duplicate_patches_at_minimum_resolution() {
        let width = LANES * COLUMNS;
        let height = BANDS * 8;
        let frame = Frame::new(
            width as u32,
            height as u32,
            PixelFormat::Gray8,
            vec![0; width * height],
        )
        .unwrap();
        let view = View::native_only(&frame, StitchAxis::Vertical);
        assert_eq!(Layout::Primary.patches(&view).count(), BANDS * LANES);
        assert_eq!(Layout::Interleaved.patches(&view).count(), 0);
    }

    #[test]
    fn retry_counts_each_patch_once_and_preserves_band_identity() {
        // Use distinct columns in both layouts but cover only three bands.
        // Voting twice for a band must not bypass independent verification.
        let frame = |position: u32| {
            let pixels = (0..192)
                .flat_map(|y| {
                    (0..256).map(move |x| {
                        let row = y + position;
                        if (64..112).contains(&row) {
                            ((row * 317 + x).wrapping_mul(0x9e37_79b9) >> 24) as u8
                        } else {
                            0
                        }
                    })
                })
                .collect();
            Frame::new(256, 192, PixelFormat::Gray8, pixels).unwrap()
        };
        let a = frame(0);
        let b = frame(16);
        let pair = Pair {
            reference: View::native_only(&a, StitchAxis::Vertical),
            raw: View::native_only(&a, StitchAxis::Vertical),
            incoming: View::native_only(&b, StitchAxis::Vertical),
        };
        let mut patches = EdgePatches::default();
        let mut retry = Retry::<0>::default();
        let mut verification = VerificationGrid::default();
        for layout in [Layout::Primary, Layout::Interleaved] {
            patches.extend(&pair, layout);
            assert!(matches!(
                retry.evaluate(&pair, 96, 0.65, &mut verification, &[-16], &patches),
                Err(FastCheck::TooFewBands)
            ));
            assert_eq!(retry.votes.offsets[&-16].unique_bands.count_ones(), 3);
            assert_eq!(retry.votes.total, patches.selected.len());
        }
        assert_eq!(retry.votes.total, 2 * 3 * LANES);
        assert!(verification.fits.is_empty());
    }

    #[test]
    fn retries_preserve_both_layouts_in_one_pass_across_worker_counts() {
        let frame = |position: u32| {
            let pixels = (0..384)
                .flat_map(|y| {
                    (0..256).map(move |x| {
                        let index = (y + position) * 256 + x;
                        let mixed = index.wrapping_mul(0x9e37_79b9);
                        ((mixed ^ (mixed >> 11)).wrapping_mul(0x85eb_ca6b) >> 24) as u8
                    })
                })
                .collect();
            Frame::new(256, 384, PixelFormat::Gray8, pixels).unwrap()
        };
        let a = frame(0);
        let b = frame(13);
        let pair = Pair {
            reference: View::native_only(&a, StitchAxis::Vertical),
            raw: View::native_only(&a, StitchAxis::Vertical),
            incoming: View::native_only(&b, StitchAxis::Vertical),
        };
        let run = |workers| {
            rayon::ThreadPoolBuilder::new()
                .num_threads(workers)
                .build()
                .unwrap()
                .install(|| {
                    let mut patches = EdgePatches::default();
                    for layout in [Layout::Primary, Layout::Interleaved] {
                        patches.extend(&pair, layout);
                    }
                    assert_eq!(patches.selected.len(), 2 * BANDS * LANES);
                    let mut verification = VerificationGrid::default();
                    let mut retry = Retry::<8>::default();
                    let result =
                        retry.evaluate(&pair, 128, 0.65, &mut verification, &[-13, 13], &patches);
                    assert_eq!(retry.evaluated, patches.selected.len());
                    let support: Vec<_> = retry
                        .votes
                        .offsets
                        .into_iter()
                        .map(|(offset, s)| (offset, s.patches, s.unique_bands, s.possible_bands))
                        .collect();
                    assert!(!support.is_empty());
                    (result, support)
                })
        };
        assert_eq!(run(1), run(4));
    }

    #[test]
    fn color_retry_checks_every_visible_channel_and_counts_unlisted_rivals() {
        // Two copies of the patch in the reference. Both have exactly matching
        // edges, but a single blue pixel near the end distinguishes the copies.
        let solve = |first: u8, second: u8| {
            let frame = |reference: bool| {
                let mut pixels = Vec::new();
                for y in 0..32 {
                    for x in 0..COLUMNS {
                        let mut rgba = [110, 110, 110, 0];
                        if (!reference && y < 8) || (reference && (y / 8 == 1 || y / 8 == 3)) {
                            rgba = if y % 8 == 0 {
                                [0, 255, 0, 0]
                            } else {
                                [255, 0, 255, 0]
                            };
                            if reference {
                                rgba[3] = 255;
                                if x == COLUMNS - 1 && y % 8 == 7 {
                                    rgba[2] -= if y < 16 { first } else { second };
                                }
                            }
                        }
                        pixels.extend_from_slice(&rgba);
                    }
                }
                Frame::new(COLUMNS as u32, 32, PixelFormat::Rgba8, pixels).unwrap()
            };
            let a = frame(true);
            let b = frame(false);
            let pair = Pair {
                reference: View::native_only(&a, StitchAxis::Vertical),
                raw: View::native_only(&a, StitchAxis::Vertical),
                incoming: View::native_only(&b, StitchAxis::Vertical),
            };
            let patch = Patch {
                band: 0,
                start: 0,
                rows: 8,
                columns: std::array::from_fn(|i| i),
            };
            let edges = select_edges(&pair, &patch).unwrap();
            retry_offsets::<8>(&pair, &[-8], &EdgePatch { patch, edges })
        };
        assert_eq!(solve(7, 9), Some((-8, None)));
        assert_eq!(solve(8, 9), Some((-8, None)));
        assert_eq!(solve(8, 8), Some((-8, Some(-24))));
        assert_eq!(solve(9, 8), None);
    }
}
