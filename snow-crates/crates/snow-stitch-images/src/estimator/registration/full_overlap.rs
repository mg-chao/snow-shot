use std::collections::BTreeMap;

use rayon::prelude::*;

use super::{
    LANES, OverlapResiduals, Pair, Residual, View, color_delta, distance, overlap, source,
};

type LaneSums = [u32; LANES];
pub(super) type ChangesByBias = BTreeMap<[i16; 3], Vec<LaneSums>>;

fn differences(reference: &View, incoming: &View, offset: i32, bias: [i16; 3]) -> Vec<LaneSums> {
    match incoming.channels {
        1 => packed_differences::<1>(reference, incoming, offset, bias),
        3 => packed_differences::<3>(reference, incoming, offset, bias),
        4 => packed_differences::<4>(reference, incoming, offset, bias),
        _ => unreachable!("unsupported pixel layout"),
    }
}

// A contiguous run along a physical row, even when a logical row is a column.
fn scanline<'a, const N: usize>(
    view: &View<'a>,
    along: usize,
    cross: usize,
    count: usize,
) -> &'a [[u8; N]] {
    let start = along * view.along_stride + cross * view.cross_stride;
    view.pixels[start..start + count * N].as_chunks::<N>().0
}

fn packed_differences<const N: usize>(
    reference: &View,
    incoming: &View,
    offset: i32,
    bias: [i16; 3],
) -> Vec<LaneSums> {
    let mut sums = vec![[0; LANES]; incoming.height];
    let included = overlap(incoming.height, offset);
    let rows = &mut sums[included.clone()];
    let first_source = source(included.start, offset);
    let columns = |lane| lane * incoming.width / LANES..(lane + 1) * incoming.width / LANES;
    let color = |p: &[u8; N]| {
        if N == 1 {
            [i16::from(p[0]); 3]
        } else {
            [p[0], p[1], p[2]].map(i16::from)
        }
    };
    let difference = |(a, b)| distance::<false>(color(a), color(b), bias);
    const CHUNK_ROWS: usize = 64;
    rows.par_chunks_mut(CHUNK_ROWS)
        .enumerate()
        .for_each(|(chunk, rows)| {
            let start = chunk * CHUNK_ROWS;
            let r = first_source + start;
            let y = included.start + start;
            if incoming.along_stride == N {
                // Accumulate columns contiguously, then transpose the small
                // table once per lane instead of scattering every pixel.
                for lane in 0..LANES {
                    let mut totals = [0u32; CHUNK_ROWS];
                    for x in columns(lane) {
                        let a = scanline::<N>(reference, r, x, rows.len());
                        let b = scanline::<N>(incoming, y, x, rows.len());
                        for (total, pair) in totals.iter_mut().zip(a.iter().zip(b)) {
                            *total += difference(pair);
                        }
                    }
                    for (row, total) in rows.iter_mut().zip(totals) {
                        row[lane] = total;
                    }
                }
            } else {
                for (i, patches) in rows.iter_mut().enumerate() {
                    if bias == [0; 3] && reference.same_row(r + i, incoming, y + i) {
                        continue;
                    }
                    let a = scanline::<N>(reference, r + i, 0, incoming.width);
                    let b = scanline::<N>(incoming, y + i, 0, incoming.width);
                    for (lane, patch) in patches.iter_mut().enumerate() {
                        *patch = a[columns(lane)]
                            .iter()
                            .zip(&b[columns(lane)])
                            .map(difference)
                            .sum();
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
    fn cropped_views_keep_the_physical_stride_for_every_lane() {
        for format in [PixelFormat::Gray8, PixelFormat::Rgb8, PixelFormat::Rgba8] {
            let bytes = (0..153 * 119 * format.channels() as usize)
                .map(|i| ((i * 17 + i / 47) % 256) as u8)
                .collect();
            let frame = Frame::new(153, 119, format, bytes).unwrap();
            for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
                let view = View::native_only(&frame, axis);
                let cropped = view.rows(3..view.height - 5);
                for offset in [1, -7, 38] {
                    let bias = [-21, 0, 238];
                    let observed = differences(&cropped, &cropped, offset, bias);
                    let mut expected = vec![[0; LANES]; cropped.height];
                    for y in overlap(cropped.height, offset) {
                        for (lane, sum) in expected[y].iter_mut().enumerate() {
                            for x in
                                lane * cropped.width / LANES..(lane + 1) * cropped.width / LANES
                            {
                                let a = view.native(source(y, offset) + 3, x);
                                let b = view.native(y + 3, x);
                                *sum += distance::<false>(a.map(i16::from), b.map(i16::from), bias);
                            }
                        }
                    }
                    assert_eq!(observed, expected);
                }
            }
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
