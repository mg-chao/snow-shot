use std::collections::BTreeMap;

use rayon::prelude::*;

use super::{
    LANES, OverlapResiduals, Pair, Residual, View, color_delta, distance, overlap, source,
};

type LaneSums = [u32; LANES];
pub(super) type ChangesByBias = BTreeMap<[i16; 3], Vec<LaneSums>>;

// Visit the native buffer in physical row order on either scroll axis, while accumulating
// the same eight cross-axis patches used by the sampled comparison.
fn differences(reference: &View, incoming: &View, offset: i32, bias: [i16; 3]) -> Vec<LaneSums> {
    let mut sums = vec![[0; LANES]; incoming.height];
    let included = overlap(incoming.height, offset);
    let rows = &mut sums[included.clone()];
    let first_source = source(included.start, offset);
    let columns = |lane| lane * incoming.width / LANES..(lane + 1) * incoming.width / LANES;
    let at = |row, x| {
        let a = reference.native(first_source + row, x);
        let b = incoming.native(included.start + row, x);
        distance::<false>(a.map(i16::from), b.map(i16::from), bias)
    };
    // Each chunk owns its output rows. Horizontal scrolling visits contiguous
    // stretches of physical pixels within each chunk instead of striding down columns.
    const CHUNK_ROWS: usize = 64;
    rows.par_chunks_mut(CHUNK_ROWS)
        .enumerate()
        .for_each(|(chunk, rows)| {
            let start = chunk * CHUNK_ROWS;
            if incoming.along_stride == incoming.channels {
                for lane in 0..LANES {
                    for x in columns(lane) {
                        for (row, patches) in rows.iter_mut().enumerate() {
                            patches[lane] += at(start + row, x);
                        }
                    }
                }
            } else {
                for (row, patches) in rows.iter_mut().enumerate() {
                    let row = start + row;
                    if bias == [0; 3]
                        && reference.same_row(first_source + row, incoming, included.start + row)
                    {
                        continue;
                    }
                    for (lane, patch) in patches.iter_mut().enumerate() {
                        *patch = columns(lane).map(|x| at(row, x)).sum();
                    }
                }
            }
        });
    sums
}

impl Pair<'_> {
    // An odd period swaps the shading of alternating rows. A single exposure
    // correction (and even the axial gradient) can then favor the wrong copy.
    // Check both phases at native width so a narrow marker cannot be missed.
    pub(super) fn compare_row_exposure(&self, first: i32, second: i32) -> Option<f32> {
        let a = overlap(self.incoming.height, first);
        let b = overlap(self.incoming.height, second);
        let shared = a.start.max(b.start)..a.end.min(b.end);
        if shared.len() < super::MIN_SUPPORTED_BANDS {
            return None;
        }
        let contradictions = |offset| {
            let mut exposure = [None; 2];
            let mut count = 0;
            for y in shared.clone() {
                let r = source(y, offset);
                let delta =
                    |x| color_delta(self.incoming.native(y, x), self.reference.native(r, x));
                let initial = delta(0);
                if (1..self.incoming.width).any(|x| delta(x) != initial) {
                    count += 1;
                    if count == 2 {
                        break;
                    }
                } else if *exposure[y % 2].get_or_insert(initial) != initial {
                    return None;
                }
            }
            Some(count)
        };
        // Only prefer a perfect explanation over multiple contradictions.
        // One repainted line cannot break a tie.
        match (contradictions(first)?, contradictions(second)?) {
            (0, 2) => Some(1.0),
            (2, 0) => Some(-1.0),
            (0..=1, 0..=1) => Some(0.0),
            _ => None,
        }
    }

    pub(super) fn full_overlap(
        &self,
        offset: i32,
        bias: [i16; 3],
        changes: &mut ChangesByBias,
    ) -> OverlapResiduals {
        // A raw-to-incoming patch sum depends only on its row and exposure bias.
        // A displacement selects two rows from this same table.
        let change_rows = changes
            .entry(bias)
            .or_insert_with(|| differences(&self.raw, &self.incoming, 0, bias));
        let aligned_rows = differences(&self.reference, &self.incoming, offset, bias);
        let included = overlap(self.incoming.height, offset);
        let mut rows = vec![[Residual::default(); LANES]; self.incoming.height];
        let mut stripe_residual = [0; LANES];
        let mut budget = 0;
        let mut absolute = 0;
        let mut worst_row = 0;
        for y in included.clone() {
            let band = (y - included.start) * LANES / included.len();
            let r = source(y, offset);
            let mut row_error = 0;
            for (lane, patch) in rows[y].iter_mut().enumerate() {
                let aligned = aligned_rows[y][lane];
                let change = change_rows[y][lane].min(change_rows[r][lane]);
                *patch = Residual { aligned, change };
                stripe_residual[band] += u64::from(aligned.min(change));
                budget += u64::from(change);
                row_error += u64::from(aligned);
            }
            absolute += row_error;
            worst_row = worst_row.max(row_error);
        }
        OverlapResiduals::new(rows, stripe_residual, budget, absolute, worst_row)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{Frame, PixelFormat, StitchAxis, estimator::registration::FitGrid};

    #[test]
    fn neighboring_shifts_require_a_distributed_native_preference() {
        let texture = |x: u32, y: u32| {
            let seed = x.wrapping_mul(0x85eb_ca6b) ^ y.wrapping_mul(0x27d4_eb2d);
            ((seed ^ (seed >> 15)).wrapping_mul(0xc2b2_ae35) >> 24) as u8
        };
        let frame = |shift: &dyn Fn(u32) -> u32| {
            let pixels = (0..288)
                .flat_map(|y| (0..256).map(move |x| texture(x, y + shift(y))))
                .collect();
            Frame::new(256, 288, PixelFormat::Gray8, pixels).unwrap()
        };
        let reference = frame(&|_| 0);
        for split in [64, 128, 192] {
            let incoming = frame(&|y| if y < split { 31 } else { 32 });
            let view = |frame| View::new(frame, StitchAxis::Vertical);
            let pair = Pair {
                reference: view(&reference),
                raw: view(&reference),
                incoming: view(&incoming),
            };
            let mut changes = ChangesByBias::new();
            let a = pair.full_overlap(-31, [0; 3], &mut changes);
            let b = pair.full_overlap(-32, [0; 3], &mut changes);
            assert_eq!(a.neighboring_support(&b, 0..256) >= 0.75, split == 192);
            assert_eq!(b.neighboring_support(&a, 0..256) >= 0.75, split == 64);
        }
    }

    #[test]
    fn native_residuals_match_a_verification_grid_covering_every_pixel() {
        for format in [PixelFormat::Gray8, PixelFormat::Rgb8, PixelFormat::Rgba8] {
            let make = |seed: usize| {
                let pixels = (0..117 * 103 * format.channels() as usize)
                    .map(|i| ((i * 37 + (i / 7) * seed) % 256) as u8)
                    .collect();
                Frame::new(117, 103, format, pixels).unwrap()
            };
            let [reference, raw, incoming] = [1, 3, 17].map(make);
            for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
                for previous in [&raw, &reference] {
                    let pair = Pair {
                        reference: View::new(&reference, axis),
                        raw: View::new(previous, axis),
                        incoming: View::new(&incoming, axis),
                    };
                    let mut changes = ChangesByBias::new();
                    for offset in [-19, -1, 0, 8, 17] {
                        for bias in [[0; 3], [23, -13, 47], [-255, 255, 1]] {
                            assert_eq!(
                                pair.full_overlap(offset, bias, &mut changes),
                                pair.fit::<false>(offset, bias, FitGrid::Verification)
                                    .overlap,
                                "{format:?}, {axis:?}, {offset}, {bias:?}"
                            );
                        }
                    }
                }
            }
        }
    }
}
