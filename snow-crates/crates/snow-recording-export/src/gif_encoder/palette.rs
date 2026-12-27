//! Bounded quantization of changed RGB pixels, without dithering. The quantizer
//! persists across frames independently of the indices written to each image.

const BINS: usize = 32 * 32 * 32;
const PALETTE_RMS_LIMIT: u64 = 8;
const BIN_RMS_LIMIT: u32 = 32;

#[derive(Clone, Copy, Default)]
struct Bin {
    count: u64,
    sum: [u64; 3],
}

impl Bin {
    fn color(self) -> [u8; 3] {
        self.sum
            .map(|sum| ((sum + self.count / 2) / self.count) as u8)
    }
}

/// Reuse the 32,768 bins, but reset and inspect only those used by this update.
pub(super) struct Histogram {
    bins: Vec<Bin>,
    occupied: Vec<u16>,
    pixels: u64,
    darkest: (u32, [u8; 3]),
    lightest: (u32, [u8; 3]),
}

impl Default for Histogram {
    fn default() -> Self {
        Self {
            bins: vec![Bin::default(); BINS],
            occupied: Vec::new(),
            pixels: 0,
            darkest: (u32::MAX, [0; 3]),
            lightest: (0, [0; 3]),
        }
    }
}

impl Histogram {
    pub(super) fn clear(&mut self) {
        self.pixels = 0;
        self.darkest = (u32::MAX, [0; 3]);
        self.lightest = (0, [0; 3]);
        for key in self.occupied.drain(..) {
            self.bins[usize::from(key)] = Bin::default();
        }
    }

    pub(super) fn pixels(&self) -> u64 {
        self.pixels
    }

    pub(super) fn add(&mut self, color: [u8; 3]) {
        self.pixels += 1;
        let value = luma(color);
        if value < self.darkest.0 {
            self.darkest = (value, color);
        }
        if value > self.lightest.0 {
            self.lightest = (value, color);
        }
        let key = key(color);
        let bin = &mut self.bins[key];
        if bin.count == 0 {
            self.occupied.push(key as u16);
        }
        bin.count += 1;
        for (sum, channel) in bin.sum.iter_mut().zip(color) {
            *sum += u64::from(channel);
        }
    }

    fn samples(&mut self) -> Vec<PaletteSample> {
        // Start box splitting in key order so tied colors are assigned
        // deterministically, independent of where they first appeared.
        self.occupied.sort_unstable();
        self.occupied
            .iter()
            .map(|&key| {
                let bin = self.bins[usize::from(key)];
                PaletteSample {
                    key,
                    count: bin.count as u32, // At most 65535 * 65535 pixels in a GIF.
                    color: bin.color(),
                }
            })
            .collect()
    }
}

struct PaletteSample {
    key: u16,
    count: u32,
    color: [u8; 3],
}

struct ColorBox {
    bins: Vec<PaletteSample>,
    count: u64,
    axis: usize,
    score: u64,
}

impl ColorBox {
    fn new(bins: Vec<PaletteSample>) -> Self {
        let mut low = [255u8; 3];
        let mut high = [0u8; 3];
        let mut count = 0;
        for bin in &bins {
            let color = bin.color;
            count += u64::from(bin.count);
            for c in 0..3 {
                low[c] = low[c].min(color[c]);
                high[c] = high[c].max(color[c]);
            }
        }
        let axis = (0..3).max_by_key(|&c| high[c] - low[c]).unwrap();
        Self {
            bins,
            count,
            axis,
            score: count * u64::from(high[axis] - low[axis]).pow(2),
        }
    }
}

fn key(rgb: [u8; 3]) -> usize {
    (usize::from(rgb[0] >> 3) << 10) | (usize::from(rgb[1] >> 3) << 5) | usize::from(rgb[2] >> 3)
}

fn distance(a: [u8; 3], b: [u8; 3]) -> u32 {
    a.into_iter()
        .zip(b)
        .map(|(a, b)| (i32::from(a) - i32::from(b)).pow(2) as u32)
        .sum()
}

// Encoded RGB luma is sufficient for ordering the palette's contrast endpoints.
// Keep the actual source colors: averaging an endpoint can only narrow its range.
fn luma(rgb: [u8; 3]) -> u32 {
    2126 * u32::from(rgb[0]) + 7152 * u32::from(rgb[1]) + 722 * u32::from(rgb[2])
}

/// The active quantizer and its lookup cache persist across updates. Its
/// indices remain stable even when the writer packs a smaller local table.
pub(super) struct GifPalette {
    max_colors: usize,
    colors: Vec<[u8; 3]>,
    lookup: Vec<u16>,
    endpoints: [([u8; 3], u8); 2],
}

impl GifPalette {
    pub(super) fn new(quality: u8) -> Self {
        Self {
            // Map the existing 0..=100 quality setting to 16..=256 total
            // entries, including one transparent entry (208 at quality 80).
            max_colors: 15 + (usize::from(quality.min(100)) * 240 + 50) / 100,
            colors: Vec::new(),
            lookup: vec![u16::MAX; BINS],
            endpoints: [([0; 3], 0); 2],
        }
    }

    pub(super) fn colors(&self) -> &[[u8; 3]] {
        &self.colors
    }

    fn nearest(&self, rgb: [u8; 3]) -> (usize, u32) {
        // A squared RGB distance fits in 18 bits. Appending the 8-bit index
        // preserves first-match ties and lets LLVM reduce a single minimum.
        let best = self
            .colors
            .iter()
            .enumerate()
            .map(|(index, color)| distance(rgb, *color) << 8 | index as u32)
            .min()
            .expect("initialized GIF palette");
        ((best & 255) as usize, best >> 8)
    }

    pub(super) fn select(&mut self, histogram: &mut Histogram) {
        debug_assert!(histogram.pixels > 0);
        // Retain a palette below eight RGB levels RMS, but refresh even for a
        // small newly introduced UI color if any occupied bin is badly represented.
        let range_expanded = histogram.darkest.0 < luma(self.endpoints[0].0)
            || histogram.lightest.0 > luma(self.endpoints[1].0);
        // Error is monotonic. Stop testing the old palette as soon as either
        // limit fails, including when a single stroke extends contrast.
        let mut error = 0u64;
        if self.colors.is_empty()
            || range_expanded
            || histogram.occupied.iter().any(|&key| {
                let bin = histogram.bins[usize::from(key)];
                let (_, distance) = self.nearest(bin.color());
                error += u64::from(distance) * bin.count;
                distance > 3 * BIN_RMS_LIMIT.pow(2)
                    || error > histogram.pixels * 3 * PALETTE_RMS_LIMIT.pow(2)
            })
        {
            self.rebuild(histogram);
        }
    }

    fn rebuild(&mut self, histogram: &mut Histogram) {
        let (darkest, lightest) = (histogram.darkest.1, histogram.lightest.1);
        let mut endpoints = vec![darkest, lightest];
        endpoints.sort_unstable();
        endpoints.dedup();
        // Only the children of the chosen box acquire new extents. Keep the
        // original box order for deterministic ties and palette assignment.
        let mut boxes = vec![ColorBox::new(histogram.samples())];
        while boxes.len() < self.max_colors - endpoints.len() {
            let Some((index, chosen)) = boxes
                .iter()
                .enumerate()
                .filter(|(_, group)| group.bins.len() > 1)
                .max_by_key(|(_, group)| group.score)
            else {
                break;
            };
            let axis = chosen.axis;
            let half = chosen.count.div_ceil(2);
            let bins = &mut boxes[index].bins;
            bins.sort_unstable_by_key(|bin| bin.color[axis]);
            let mut count = 0;
            let split = bins
                .iter()
                .position(|bin| {
                    count += u64::from(bin.count);
                    count >= half
                })
                .unwrap()
                + 1;
            let tail = bins.split_off(split.min(bins.len() - 1));
            boxes[index] = ColorBox::new(std::mem::take(bins));
            boxes.push(ColorBox::new(tail));
        }
        self.colors = boxes
            .iter()
            .map(|group| {
                let mut combined = Bin::default();
                for sample in &group.bins {
                    let bin = &histogram.bins[usize::from(sample.key)];
                    combined.count += bin.count;
                    for c in 0..3 {
                        combined.sum[c] += bin.sum[c];
                    }
                }
                combined.color()
            })
            .collect();
        self.colors.extend(endpoints);
        self.colors.sort_unstable();
        self.colors.dedup();
        self.endpoints = [darkest, lightest]
            .map(|color| (color, self.colors.binary_search(&color).unwrap() as u8));
        self.lookup.fill(u16::MAX);
    }

    pub(super) fn index(&mut self, color: [u8; 3]) -> u8 {
        // The 5-bit lookup uses bin centers. A center can be nearer an averaged
        // entry than the endpoint itself, so bypass it for protected colors.
        for &(endpoint, index) in &self.endpoints {
            if color == endpoint {
                return index;
            }
        }
        let key = key(color);
        if self.lookup[key] == u16::MAX {
            let center = [
                ((key >> 10) * 8 + 4) as u8,
                (((key >> 5) & 31) * 8 + 4) as u8,
                ((key & 31) * 8 + 4) as u8,
            ];
            self.lookup[key] = self.nearest(center).0 as u16;
        }
        self.lookup[key] as u8
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn quantize(palette: &mut GifPalette, colors: &[[u8; 3]]) -> Vec<u8> {
        let mut histogram = Histogram::default();
        for &color in colors {
            histogram.add(color);
        }
        palette.select(&mut histogram);
        colors.iter().map(|&color| palette.index(color)).collect()
    }

    #[test]
    fn gif_histogram_reuses_only_occupied_bins_in_key_order() {
        let mut histogram = Histogram::default();
        for color in [[192; 3], [0; 3], [194; 3]] {
            histogram.add(color);
        }
        assert_eq!(histogram.pixels(), 3);
        let samples = histogram.samples();
        assert_eq!(samples.len(), 2);
        assert_eq!(samples[0].color, [0; 3]);
        assert_eq!(samples[1].color, [193; 3]);
        assert_eq!(samples[1].count, 2);
        histogram.clear();
        assert!(histogram.occupied.is_empty());
        assert_eq!(histogram.bins[key([192; 3])].count, 0);
        histogram.add([192; 3]);
        assert_eq!(histogram.pixels(), 1);
        assert_eq!(histogram.samples()[0].color, [192; 3]);
        assert_eq!(histogram.darkest.1, [192; 3]);
        assert_eq!(histogram.lightest.1, [192; 3]);
    }

    #[test]
    fn gif_nearest_color_keeps_the_first_match_on_ties() {
        let mut palette = GifPalette::new(100);
        palette.colors = vec![[0; 3], [2; 3], [254; 3]];
        assert_eq!(palette.nearest([1; 3]), (0, 3));
        assert_eq!(palette.nearest([255; 3]), (2, 3));
    }

    #[test]
    fn gif_palette_preserves_flat_colors_and_refreshes_after_scene_change() {
        let mut palette = GifPalette::new(80);
        for colors in [
            [[23, 37, 51], [209, 151, 77]],
            [[250, 17, 180], [12, 239, 221]],
        ] {
            let indices = quantize(&mut palette, &colors);
            for (&index, color) in indices.iter().zip(colors) {
                assert_eq!(palette.colors[usize::from(index)], color);
            }
            let table = palette.colors.clone();
            assert_eq!(quantize(&mut palette, &colors), indices);
            assert_eq!(palette.colors, table);
            assert_eq!(palette.lookup.len(), BINS);
        }
    }

    #[test]
    fn gif_palette_preserves_endpoints_inside_averaged_bins() {
        let mut palette = GifPalette::new(80);
        let colors = [[0; 3], [3; 3], [7; 3], [248; 3], [252; 3], [255; 3]];
        let indices = quantize(&mut palette, &colors);
        assert_eq!(palette.colors[usize::from(indices[0])], [0; 3]);
        assert_eq!(palette.colors[usize::from(indices[5])], [255; 3]);
        assert!(palette.colors.len() <= palette.max_colors);
    }

    #[test]
    fn gif_palette_refreshes_when_sparse_details_extend_contrast() {
        let mut palette = GifPalette::new(80);
        let mut pixels = [[128; 3]; 153];
        for endpoints in [[[16; 3], [239; 3]], [[0; 3], [255; 3]]] {
            pixels[..2].copy_from_slice(&endpoints);
            let indices = quantize(&mut palette, &pixels);
            for (&index, color) in indices.iter().zip(endpoints) {
                assert_eq!(palette.colors[usize::from(index)], color);
            }
            let table = palette.colors.clone();
            assert_eq!(quantize(&mut palette, &pixels), indices);
            assert_eq!(palette.colors, table);
        }
    }

    #[test]
    fn gif_quantization_does_not_dither_flat_regions() {
        let mut palette = GifPalette::new(0);
        let row: Vec<_> = (0..=255).map(|x| [x; 3]).collect();
        let indices = quantize(&mut palette, &row.repeat(9));
        for line in indices.chunks_exact(256) {
            assert_eq!(line, &indices[..256]);
        }
    }
}
