//! Verify competing translations on native pixels sampled independently of the feature matches.

mod ambiguity;
mod fast;
mod full_overlap;
mod search;
pub(super) use search::RegistrationSearch;

use super::{
    Frame, INLIER_TOLERANCE, MAX_CANDIDATES, MIN_INLIER_TILES, MIN_RESIDUAL_GAIN, StitchAxis,
};
use crate::{MotionDiagnostics, MotionEstimate, MotionEvidence, VerifiedOverlap};
use rayon::prelude::*;

// Sampling budgets apply to both axes and are independent of the screenshot layout.
const PROPOSAL_COLUMNS: usize = 64;
const LANES: usize = 8;
const VERIFICATION_COLUMNS: usize = 128;
const VERIFICATION_ROWS: usize = 256;
const MIN_SUPPORTED_BANDS: usize = LANES / 2;
type Color = [u8; 3];

#[derive(Debug)]
#[cfg_attr(test, derive(PartialEq))]
pub(super) enum Registration {
    Unavailable,
    Ambiguous(Vec<i32>),
    Verified(VerifiedMatch),
}

impl VerifiedOverlap {
    pub fn spatial_coverage(&self) -> f32 {
        self.blocks as f32 / (LANES * LANES) as f32
    }
}

#[derive(Debug, PartialEq)]
pub(super) struct VerifiedMatch {
    pub(super) overlap: VerifiedOverlap,
    confidence: f32,
    cross_supported: bool,
}

impl VerifiedMatch {
    fn new(offset: i32, fit: &Fit, confidence: f32) -> Self {
        let residual_gain = 1.0 - fit.overlap.loss;
        Self {
            overlap: VerifiedOverlap {
                offset,
                blocks: fit.blocks,
                alignment_error: fit.error,
                residual_gain,
            },
            confidence: confidence.min(residual_gain),
            cross_supported: fit.cross_supported,
        }
    }

    pub(super) fn estimate(self, mut diagnostics: MotionDiagnostics) -> MotionEstimate {
        diagnostics.evidence = MotionEvidence::Verified(self.overlap);
        MotionEstimate::motion(self.overlap.offset, self.confidence, diagnostics)
    }
}

// Store both orientations in scroll order. Alpha does not contribute to registration.
struct View<'a> {
    pixels: &'a [u8],
    channels: usize,
    along_stride: usize,
    cross_stride: usize,
    height: usize,
    width: usize,
    columns: usize,
    samples: Vec<Color>,
}

impl<'a> View<'a> {
    #[cfg(test)]
    fn new(frame: &'a Frame, axis: StitchAxis) -> Self {
        let mut view = Self::native_only(frame, axis);
        view.sample();
        view
    }

    fn sample(&mut self) {
        let columns: [usize; PROPOSAL_COLUMNS] =
            std::array::from_fn(|i| ((2 * i + 1) * self.width) / (2 * self.columns));
        self.samples.clear();
        self.samples.reserve_exact(self.height * self.columns);
        for y in 0..self.height {
            for &x in &columns[..self.columns] {
                self.samples.push(self.native(y, x));
            }
        }
    }

    // The exact search and the independent verification grid read the original pixels.
    fn native_only(frame: &'a Frame, axis: StitchAxis) -> Self {
        let frame_width = frame.width() as usize;
        let frame_height = frame.height() as usize;
        let channels = frame.pixel_format().channels() as usize;
        let row_stride = frame_width * channels;
        let (height, width, along_stride, cross_stride) = match axis {
            StitchAxis::Vertical => (frame_height, frame_width, row_stride, channels),
            StitchAxis::Horizontal => (frame_width, frame_height, channels, row_stride),
        };
        Self {
            pixels: frame.pixels(),
            channels,
            along_stride,
            cross_stride,
            height,
            width,
            columns: PROPOSAL_COLUMNS.min(width),
            samples: Vec::new(),
        }
    }

    fn native(&self, along: usize, cross: usize) -> Color {
        self.color_at(along * self.along_stride + cross * self.cross_stride)
    }

    fn color_at(&self, i: usize) -> Color {
        if self.channels == 1 {
            [self.pixels[i]; 3]
        } else {
            *self.pixels[i..]
                .first_chunk::<3>()
                .expect("complete color pixel")
        }
    }

    fn rows(&self, rows: std::ops::Range<usize>) -> Self {
        Self {
            pixels: &self.pixels[rows.start * self.along_stride..],
            height: rows.len(),
            samples: Vec::new(),
            ..*self
        }
    }

    // A logical row is a physical column when scrolling horizontally.
    fn same_row(&self, y: usize, other: &Self, r: usize) -> bool {
        if self.cross_stride != self.channels {
            return (0..self.width).all(|x| self.native(y, x) == other.native(r, x));
        }
        let a = &self.pixels[y * self.along_stride..(y + 1) * self.along_stride];
        let b = &other.pixels[r * other.along_stride..(r + 1) * other.along_stride];
        if self.channels == 4 {
            crate::frame::rgba_visible_equal(a, b)
        } else {
            a == b
        }
    }

    // If two copies are visible, shifting this entire input by the difference
    // between two hypotheses gives identical predictions. A repaint visible only
    // in the longer overlap cannot provide evidence for the shorter displacement.
    fn repeats_at(&self, shift: usize) -> bool {
        shift > 0
            && shift <= self.height / 2
            && (0..self.height - shift).all(|y| self.row(y) == self.row(y + shift))
            && (0..self.height - shift).all(|y| self.same_row(y, self, y + shift))
    }

    fn pixel(&self, y: usize, x: usize, native: bool) -> Color {
        if native {
            self.native(y, x)
        } else {
            self.row(y)[x]
        }
    }

    fn signal<const GRADIENT: bool>(&self, y: usize, x: usize, native: bool) -> [i16; 3] {
        let value = self.pixel(y, x, native).map(i16::from);
        if GRADIENT {
            let previous = self.pixel(y - 1, x, native);
            return std::array::from_fn(|c| value[c] - i16::from(previous[c]));
        }
        value
    }

    fn row(&self, y: usize) -> &[Color] {
        &self.samples[y * self.columns..(y + 1) * self.columns]
    }
}

// A two-line difference cancels alternating shading as well as constant exposure.
// Keep each signed channel in its own field. Sign-extending into the whole hash
// can give opposite changes in two channels identical votes.
fn row_gradient(view: &View, y: usize, columns: std::ops::Range<usize>) -> u64 {
    let base = view.row(y);
    let next = view.row(y + 2);
    let mut signature = 0_u64;
    for x in columns.step_by(2) {
        let [r, g, b] = color_delta(next[x], base[x]).map(|v| u64::from(v as u16));
        let rgb = r | (g << 16) | (b << 32);
        signature = signature.wrapping_mul(16_777_619) ^ rgb;
    }
    signature
}

// Four consecutive differences cover a six-line patch. Use a different
// multiplier along each axis so rows and columns contribute independently.
fn patch_signature(rows: [u64; 4]) -> u64 {
    rows.into_iter().fold(0, |hash, row| {
        hash.wrapping_mul(0x9e37_79b9_7f4a_7c15) ^ row
    })
}

// Equal patches split their vote. A repeating texture can propose several
// shifts, but only independent pixel verification can settle which one to use.
fn pixel_proposals(reference: &View, incoming: &View, limit: i32) -> Vec<i32> {
    let mut votes = vec![0.0_f32; 2 * limit as usize + 1];
    let lanes = LANES.min(reference.columns);
    let rows = incoming.height.saturating_sub(5);
    let vote_stride = (rows / 32).max(1);
    // Prepare independent lanes concurrently. Cast the votes in the original
    // order so floating-point ties are independent of worker scheduling.
    let signatures: Vec<_> = (0..lanes)
        .into_par_iter()
        .map(|lane| {
            let columns = lane * reference.columns / lanes..(lane + 1) * reference.columns / lanes;
            // Neighboring reference patches share three of their four gradients.
            let gradients: Vec<_> = (0..reference.height.saturating_sub(2))
                .map(|y| row_gradient(reference, y, columns.clone()))
                .collect();
            let signatures: Vec<_> = gradients
                .array_windows()
                .copied()
                .map(patch_signature)
                .collect();
            (columns, signatures)
        })
        .collect();
    for (columns, signatures) in signatures {
        for y in (0..rows).step_by(vote_stride) {
            let signature = patch_signature(std::array::from_fn(|i| {
                row_gradient(incoming, y + i, columns.clone())
            }));
            if signature == 0 {
                continue;
            }
            let start = y.saturating_sub(limit as usize);
            let end = (y + limit as usize + 1).min(rows);
            let matches = || (start..end).filter(|&r| signatures[r] == signature);
            let n = matches().count();
            if n == 0 {
                continue;
            }
            let weight = 1.0 / n as f32;
            for r in matches() {
                votes[y + limit as usize - r] += weight;
            }
        }
    }
    let mut peaks = votes
        .into_iter()
        .enumerate()
        .filter(|(_, w)| *w > 0.0)
        .collect::<Vec<_>>();
    peaks.sort_unstable_by(|a, b| b.1.total_cmp(&a.1).then(a.0.cmp(&b.0)));
    peaks
        .iter()
        .take(MAX_CANDIDATES)
        .map(|(i, _)| *i as i32 - limit)
        .collect()
}

fn candidate_shifts(pixels: &[i32], features: &[i32], limit: i32) -> Vec<i32> {
    let mut offsets = pixels.to_vec();
    for &d in features.iter().filter(|&&d| d != 0) {
        offsets.extend(
            d.saturating_sub(INLIER_TOLERANCE).max(-limit)
                ..=d.saturating_add(INLIER_TOLERANCE).min(limit),
        );
    }
    offsets.sort_unstable();
    offsets.dedup();
    offsets.retain(|&d| d != 0);
    offsets
}

fn overlap(height: usize, d: i32) -> std::ops::Range<usize> {
    d.max(0) as usize..height - (-d).max(0) as usize
}

fn source(y: usize, d: i32) -> usize {
    (y as i64 - i64::from(d)) as usize
}

fn color_delta(a: Color, b: Color) -> [i16; 3] {
    std::array::from_fn(|c| i16::from(a[c]) - i16::from(b[c]))
}

#[derive(Clone, Copy)]
enum FitGrid {
    Proposal,
    Verification,
}

// Vary the sample inside each cross-axis bin from row to row. A periodic pattern
// aligned with the fixed proposal grid must also explain these native pixels.
fn verification_column(y: usize, x: usize, width: usize) -> usize {
    if width <= VERIFICATION_COLUMNS {
        return x;
    }
    let phase = ((y as u32).wrapping_mul(0x9e37_79b9) ^ (x as u32).wrapping_mul(0x85eb_ca6b)) >> 24;
    let position = (256 * x as u64 + u64::from(phase)) * width as u64;
    (position / (256 * VERIFICATION_COLUMNS as u64)) as usize
}

// Fit a constant exposure change. Equal saturated samples constrain no unique bias.
fn exposure(reference: &View, incoming: &View, d: i32) -> [i16; 3] {
    let mut counts = [[0u16; 511]; 3];
    let rows = overlap(incoming.height, d);
    for y in rows.clone().step_by((rows.len() / 32).max(1)) {
        for x in (0..incoming.columns).step_by(4) {
            let a = reference.row(source(y, d))[x];
            let b = incoming.row(y)[x];
            for c in 0..3 {
                if a[c] != b[c] || (a[c] != 0 && a[c] != 255) {
                    counts[c][(255 + i16::from(b[c]) - i16::from(a[c])) as usize] += 1;
                }
            }
        }
    }
    counts.map(|hist| {
        let mut mode = 255;
        for (i, &count) in hist.iter().enumerate() {
            if count > hist[mode] || (count == hist[mode] && i.abs_diff(255) < mode.abs_diff(255)) {
                mode = i;
            }
        }
        mode as i16 - 255
    })
}

#[inline]
fn distance<const GRADIENT: bool>(a: [i16; 3], b: [i16; 3], bias: [i16; 3]) -> u32 {
    if GRADIENT || bias == [0; 3] {
        return u32::from(a[0].abs_diff(b[0]))
            + u32::from(a[1].abs_diff(b[1]))
            + u32::from(a[2].abs_diff(b[2]));
    }
    (0..3)
        .map(|c| u32::from((a[c] + bias[c]).clamp(0, 255).abs_diff(b[c])))
        .sum()
}

struct Pair<'a> {
    reference: View<'a>,
    raw: View<'a>,
    incoming: View<'a>,
}

#[derive(Clone, Copy, Default)]
#[cfg_attr(test, derive(Debug, PartialEq))]
struct Residual {
    aligned: u32,
    change: u32,
}

// At most 16 samples of three signed channel differences per patch.
// Even a gradient error of 510 per channel fits comfortably in i32.
struct PatchFit {
    residual: Residual,
    gain: i32,
    cross_gain: i32,
}

#[cfg_attr(test, derive(Debug, PartialEq))]
struct Fit {
    overlap: OverlapResiduals,
    error: f32,
    blocks: u32,
    supported_bands: usize,
    dominant: bool,
    cross_supported: bool,
    scrolling_pane: bool,
}

#[cfg_attr(test, derive(Debug, PartialEq))]
struct OverlapResiduals {
    rows: Vec<[Residual; LANES]>,
    loss: f32,
    lower_loss: f32,
    absolute: u64,
    worst_row: u64,
}

impl OverlapResiduals {
    fn new(
        rows: Vec<[Residual; LANES]>,
        stripe_residual: [u64; LANES],
        budget: u64,
        absolute: u64,
        worst_row: u64,
    ) -> Self {
        let residual: u64 = stripe_residual.iter().sum();
        Self {
            rows,
            loss: if budget == 0 {
                1.0
            } else {
                residual as f32 / budget as f32
            },
            lower_loss: (residual - stripe_residual.into_iter().max().unwrap()) as f32
                / budget.max(1) as f32,
            absolute,
            worst_row,
        }
    }

    fn advantages(&self, other: &Self, rows: std::ops::Range<usize>) -> (u64, u64) {
        let mut better = 0u64;
        let mut worse = 0u64;
        for (a, b) in self.rows[rows.clone()]
            .iter()
            .flatten()
            .zip(other.rows[rows].iter().flatten())
        {
            // Both alignments must be observable at these incoming coordinates.
            let change = a.change.min(b.change);
            better += u64::from(b.aligned.saturating_sub(a.aligned).min(change));
            worse += u64::from(a.aligned.saturating_sub(b.aligned).min(change));
        }
        (better, worse)
    }

    fn preference(&self, other: &Self) -> f32 {
        let (better, worse) = self.advantages(other, 0..self.rows.len());
        if better == worse {
            return 0.0;
        }
        (better as f32 - worse as f32) / better.max(worse) as f32
    }

    // Rasterization can round the same translation differently in different
    // regions. Only resolve a one-pixel tie if the native pixels still prefer
    // the proposed shift after removing its single most favorable band.
    fn neighboring_support(&self, other: &Self, shared: std::ops::Range<usize>) -> f32 {
        let boundary = |i| shared.start + shared.len() * i / LANES;
        let bands: [_; LANES] =
            std::array::from_fn(|i| self.advantages(other, boundary(i)..boundary(i + 1)));
        let mut advantage = 0_i64;
        let mut strongest = 0_i64;
        let mut total = 0;
        for (better, worse) in bands {
            let net = better as i64 - worse as i64;
            advantage += net;
            strongest = strongest.max(net);
            total += better.max(worse);
        }
        if advantage <= strongest {
            return 0.0;
        }
        let minimum = total.div_ceil(4 * LANES as u64);
        let votes = bands
            .into_iter()
            .filter(|&(better, worse)| {
                better >= minimum && better as f32 * (1.0 - MIN_RESIDUAL_GAIN) >= worse as f32
            })
            .count();
        votes as f32 / LANES as f32
    }

    fn separate_preference(&self, other: &Self) -> f32 {
        // When the two displacements leave disjoint overlaps, each still predicts
        // its own observed pixels. Require contradictions beyond a single repaint.
        if other.lower_loss > self.loss {
            1.0 - self.loss / other.lower_loss
        } else if self.lower_loss > other.loss {
            other.loss / self.lower_loss - 1.0
        } else if self.absolute == 0 && other.absolute > other.worst_row {
            1.0
        } else if other.absolute == 0 && self.absolute > self.worst_row {
            -1.0
        } else {
            0.0
        }
    }

    fn compare(&self, other: &Self, threshold: f32) -> f32 {
        let margin = self.preference(other);
        if margin.abs() >= threshold {
            margin
        } else {
            self.separate_preference(other)
        }
    }
}

// The same native measurement can fail the fast floor but pass the full search's
// threshold. Cache measurements, never the accept/reject decision.
#[derive(Default)]
struct VerificationGrid {
    fits: std::collections::BTreeMap<(i32, [i16; 3]), Fit>,
    allow_pane: bool,
    rivals: Vec<i32>,
}

impl VerificationGrid {
    fn verify(&mut self, pair: &Pair, offset: i32, bias: [i16; 3], threshold: f32) -> Option<&Fit> {
        use std::collections::btree_map::Entry;
        let fit = match self.fits.entry((offset, bias)) {
            Entry::Occupied(entry) => entry.into_mut(),
            Entry::Vacant(entry) => {
                // Never cache a partial measurement. A later search may
                // require the same shift at a lower confidence threshold.
                let fit = if bias == [0; 3] {
                    pair.fit::<false>(offset, bias, FitGrid::Verification)
                } else {
                    pair.fit_grid::<false, true, true>(offset, bias, threshold)?
                };
                entry.insert(fit)
            }
        };
        if fit.blocks < MIN_INLIER_TILES
            || fit.supported_bands < MIN_SUPPORTED_BANDS
            || 1.0 - fit.overlap.loss < threshold
            || !(fit.dominant
                || (self.allow_pane && fit.scrolling_pane)
                || pair
                    .fit::<true>(offset, [0; 3], FitGrid::Verification)
                    .dominant)
        {
            return None;
        }
        Some(fit)
    }
}

impl Pair<'_> {
    fn fit<const GRADIENT: bool>(&self, offset: i32, bias: [i16; 3], grid: FitGrid) -> Fit {
        let apply_exposure = !GRADIENT && bias != [0; 3];
        match (grid, apply_exposure) {
            (FitGrid::Proposal, false) => {
                self.fit_grid::<GRADIENT, false, false>(offset, bias, 0.0)
            }
            (FitGrid::Proposal, true) => self.fit_grid::<GRADIENT, false, true>(offset, bias, 0.0),
            (FitGrid::Verification, false) => {
                self.fit_grid::<GRADIENT, true, false>(offset, bias, 0.0)
            }
            (FitGrid::Verification, true) => {
                self.fit_grid::<GRADIENT, true, true>(offset, bias, 0.0)
            }
        }
        .expect("an unrestricted fit always measures the full grid")
    }

    #[inline]
    fn measure_patch<const GRADIENT: bool, const NATIVE: bool>(
        &self,
        y: usize,
        r: usize,
        columns: std::ops::Range<usize>,
        bias: [i16; 3],
        same_raw: bool,
    ) -> PatchFit {
        let mut gain = 0;
        let mut cross_gain = 0;
        let mut aligned = 0u32;
        let mut target_change = 0u32;
        let mut source_change = 0u32;
        let mut last = None;
        for x in columns {
            let x = if NATIVE {
                verification_column(y, x, self.incoming.width)
            } else {
                x
            };
            let next = self.incoming.signal::<GRADIENT>(y, x, NATIVE);
            let source_pixel = self.reference.signal::<GRADIENT>(r, x, NATIVE);
            let moved = distance::<GRADIENT>(source_pixel, next, bias);
            let stationary =
                distance::<GRADIENT>(self.reference.signal::<GRADIENT>(y, x, NATIVE), next, bias);
            let advantage = stationary as i32 - moved as i32;
            gain += advantage;
            if last.is_some_and(|v| v != next) {
                cross_gain += advantage;
            }
            last = Some(next);
            aligned += moved;
            target_change += if same_raw {
                stationary
            } else {
                distance::<GRADIENT>(self.raw.signal::<GRADIENT>(y, x, NATIVE), next, bias)
            };
            source_change += distance::<GRADIENT>(
                if same_raw {
                    source_pixel
                } else {
                    self.raw.signal::<GRADIENT>(r, x, NATIVE)
                },
                self.incoming.signal::<GRADIENT>(r, x, NATIVE),
                bias,
            );
        }
        // Limit the influence of the whole patch, including pixels that
        // keep their old color but contradict a displacement of nearby text.
        PatchFit {
            residual: Residual {
                aligned,
                change: source_change.min(target_change),
            },
            gain,
            cross_gain,
        }
    }

    fn fit_grid<const GRADIENT: bool, const NATIVE: bool, const BIASED: bool>(
        &self,
        offset: i32,
        bias: [i16; 3],
        threshold: f32,
    ) -> Option<Fit> {
        let height = self.incoming.height;
        let width = self.incoming.width;
        let (count, stride) = if NATIVE {
            (
                width.min(VERIFICATION_COLUMNS),
                height.div_ceil(VERIFICATION_ROWS),
            )
        } else {
            (self.incoming.columns, (height / 256).max(1))
        };
        let bias = if BIASED { bias } else { [0; 3] };
        let mut rows = vec![[Residual::default(); LANES]; height.div_ceil(stride)];
        let mut stripe_residual = [0_u64; LANES];
        let mut band_gain = [0_u64; LANES];
        let mut residual = 0u64;
        let mut budget = 0u64;
        let mut exact_rows = [0usize; LANES];
        let mut absolute = 0u64;
        let mut worst_row = 0u64;
        let mut observed_error = 0u64;
        let mut samples = 0usize;
        // Give each spatial tile a vote against the stationary model. A small
        // moving widget can fit perfectly inside an otherwise stationary viewport.
        // Also check the votes at cross-axis texture: motion of uniform stripes
        // alone cannot explain a stationary, textured surround.
        let mut gain = [0_i64; LANES * LANES];
        let mut cross_gain = [0_i64; LANES * LANES];
        let mut occupied = 0u64;
        let overlap = overlap(height, offset);
        // For a committed capture, the reference and raw signals coincide.
        // Reuse the native reads and the distance to the stationary model.
        let same_raw = NATIVE && std::ptr::eq(self.raw.pixels, self.reference.pixels);
        // Anchor the grid in the incoming viewport, independently of the shift.
        let range = overlap.start / stride..overlap.end.div_ceil(stride);
        let columns = |lane: usize| lane * count / LANES..(lane + 1) * count / LANES;
        let measure = |row: usize| {
            let start = row * stride;
            let y = if NATIVE {
                let span = stride.min(height - start);
                start + (((row as u32).wrapping_mul(0x9e37_79b9) >> 16) as usize % span)
            } else {
                start
            };
            if !overlap.contains(&y) {
                return None;
            }
            let r = source(y, offset);
            if GRADIENT && (y == 0 || r == 0) {
                return None;
            }
            let patches: [_; LANES] = std::array::from_fn(|lane| {
                self.measure_patch::<GRADIENT, NATIVE>(y, r, columns(lane), bias, same_raw)
            });
            Some((y, patches))
        };
        // Proposals already run in parallel. Keep exposure checks lazy so the
        // residual bound can end the scan early. Collect native rows in grid
        // order and reduce them identically across thread counts.
        let measured = if NATIVE && !BIASED && rayon::current_num_threads() > 1 {
            let results: Vec<_> = range
                .clone()
                .into_par_iter()
                .with_min_len(16)
                .map(measure)
                .collect();
            rayon::iter::Either::Left(results.into_iter())
        } else {
            rayon::iter::Either::Right(range.clone().map(measure))
        };
        for (row, result) in range.zip(measured) {
            let Some((y, patches)) = result else {
                continue;
            };
            let band = (y - overlap.start) * LANES / overlap.len();
            let mut row_error = 0u64;
            let mut changed = false;
            for (lane, patch) in patches.into_iter().enumerate() {
                let tile = y * LANES / height * LANES + lane;
                gain[tile] += i64::from(patch.gain);
                cross_gain[tile] += i64::from(patch.cross_gain);
                let Residual { aligned, change } = patch.residual;
                rows[row][lane] = patch.residual;
                row_error += u64::from(aligned);
                if change != 0 {
                    changed = true;
                    samples += columns(lane).len();
                    observed_error += u64::from(aligned);
                    let loss = u64::from(aligned.min(change));
                    budget += u64::from(change);
                    residual += loss;
                    stripe_residual[band] += loss;
                    band_gain[band] += u64::from(change) - loss;
                    if aligned < change {
                        occupied |= 1 << tile;
                    }
                }
            }
            absolute += row_error;
            if NATIVE && changed && row_error == 0 {
                exact_rows[band] += 1;
            }
            worst_row = worst_row.max(row_error);
            // Bound the best possible gain of an exposure rival. Even
            // perfect remaining samples add at most 3 * 255 each to the
            // change budget and cannot remove residual already observed.
            if NATIVE && BIASED && threshold > 0.0 {
                let remaining = overlap.end.div_ceil(stride) - row - 1;
                let maximum = budget + (remaining * count) as u64 * 765;
                if 1.0 - residual as f32 / (maximum.max(1) as f32) < threshold {
                    return None;
                }
            }
        }
        let explained = budget - residual;
        // Dense pictures must not drown out thin strokes in other bands.
        // Count a changed row only once, and only if every native sample
        // across its full width aligned, including the unchanged patches.
        let minimum_band_gain = explained.div_ceil(4 * LANES as u64).max(1);
        let supported_bands = band_gain
            .iter()
            .zip(exact_rows)
            .filter(|&(&gain, rows)| gain >= minimum_band_gain || rows >= MIN_SUPPORTED_BANDS)
            .count();
        let cross_support = cross_gain.iter().map(|v| v.signum()).sum::<i64>();
        let dominant = gain.iter().map(|v| v.signum()).sum::<i64>() > 0 && cross_support >= 0;
        // A fixed, textured sidebar can outvote a full-height scrolling pane.
        // Require neighboring lanes with changes, motion and cross-axis detail
        // all supporting the shift over three quarters of the viewport.
        let scrolling_pane = NATIVE && !dominant && {
            let mut lanes = 0_u32;
            for lane in 0..LANES {
                let supporting = (lane..LANES * LANES)
                    .step_by(LANES)
                    .filter(|&tile| {
                        occupied & (1 << tile) != 0 && gain[tile] > 0 && cross_gain[tile] > 0
                    })
                    .count();
                if supporting * 4 >= 3 * LANES {
                    lanes |= 1 << lane;
                }
            }
            lanes & (lanes >> 1) != 0
        };
        Some(Fit {
            overlap: OverlapResiduals::new(rows, stripe_residual, budget, absolute, worst_row),
            error: if samples == 0 {
                1.0
            } else {
                observed_error as f32 / (765.0 * samples as f32)
            },
            dominant,
            cross_supported: cross_support > 0 || scrolling_pane,
            scrolling_pane,
            blocks: occupied.count_ones(),
            supported_bands,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::PixelFormat;

    #[test]
    fn native_fits_are_independent_of_worker_count() {
        let pool = |threads| {
            rayon::ThreadPoolBuilder::new()
                .num_threads(threads)
                .build()
                .unwrap()
        };
        let serial = pool(1);
        let parallel = pool(4);
        for format in [PixelFormat::Gray8, PixelFormat::Rgb8, PixelFormat::Rgba8] {
            let frame = |seed: usize| {
                let pixels = (0..277 * 259 * format.channels() as usize)
                    .map(|i| ((i * 73 + (i / 11) * seed) % 256) as u8)
                    .collect();
                Frame::new(277, 259, format, pixels).unwrap()
            };
            let [reference, raw, incoming] = [3, 17, 89].map(frame);
            for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
                for previous in [&reference, &raw] {
                    let pair = Pair {
                        reference: View::native_only(&reference, axis),
                        raw: View::native_only(previous, axis),
                        incoming: View::native_only(&incoming, axis),
                    };
                    for offset in [-97, -1, 1, 63] {
                        let measure = || {
                            [
                                pair.fit::<false>(offset, [0; 3], FitGrid::Verification),
                                pair.fit::<true>(offset, [0; 3], FitGrid::Verification),
                            ]
                        };
                        assert_eq!(serial.install(measure), parallel.install(measure));
                    }
                }
            }
        }
    }

    #[test]
    fn opposite_color_changes_cannot_vote_for_the_same_patch() {
        let frame = |level| {
            let mut pixels = vec![100; 6 * 3];
            pixels[6..8].fill(level);
            Frame::new(1, 6, PixelFormat::Rgb8, pixels).unwrap()
        };
        let a = frame(101);
        let b = frame(99);
        let a = View::new(&a, StitchAxis::Vertical);
        let b = View::new(&b, StitchAxis::Vertical);
        assert_eq!(pixel_proposals(&a, &a, 3), [0]);
        assert!(pixel_proposals(&a, &b, 3).is_empty());
    }

    #[test]
    fn only_voting_rows_contribute_the_final_six_pixel_patch() {
        for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
            for (extent, expected) in [(37, Some(31)), (68, Some(62)), (69, None), (70, Some(64))] {
                let frame = |bright_row| {
                    let (width, height) = match axis {
                        StitchAxis::Vertical => (7, extent),
                        StitchAxis::Horizontal => (extent, 7),
                    };
                    let pixels = (0..height)
                        .flat_map(|y| {
                            (0..width).map(move |x| {
                                let along = if axis == StitchAxis::Vertical { y } else { x };
                                if along == bright_row { 255 } else { 0 }
                            })
                        })
                        .collect();
                    Frame::new(width, height, PixelFormat::Gray8, pixels).unwrap()
                };
                let reference = frame(5);
                let incoming = frame(extent - 1);
                let offsets = pixel_proposals(
                    &View::new(&reference, axis),
                    &View::new(&incoming, axis),
                    extent as i32 - 1,
                );
                assert_eq!(
                    offsets,
                    expected.into_iter().collect::<Vec<_>>(),
                    "{axis:?}, {extent}"
                );
            }
        }
    }
}
