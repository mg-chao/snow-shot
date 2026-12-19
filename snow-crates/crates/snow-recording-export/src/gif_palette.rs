//! Bounded GIF quantization of changed RGB pixels, without dithering. Unchanged
//! source pixels retain their previously displayed colors across palette changes.

use crate::ffmpeg_util::CpuVideoFrame;
use std::ops::Range;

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

pub(crate) struct GifPalette {
    max_colors: usize,
    histogram: Vec<Bin>,
    colors: Vec<[u8; 3]>,
    lookup: Vec<u16>,
    endpoints: [([u8; 3], u8); 2],
}

impl GifPalette {
    pub(crate) fn new(quality: u8) -> Self {
        Self {
            // Map the existing 0..=100 quality setting to 16..=256 total
            // entries, including one transparent entry (208 at quality 80).
            max_colors: 15 + (usize::from(quality.min(100)) * 240 + 50) / 100,
            histogram: Vec::new(),
            colors: Vec::new(),
            lookup: Vec::new(),
            endpoints: [([0; 3], 0); 2],
        }
    }

    pub(crate) fn rgb_palette(&self) -> Vec<u8> {
        let mut palette: Vec<_> = self.colors.iter().flatten().copied().collect();
        palette.extend_from_slice(&[0; 3]); // Compact transparent entry.
        palette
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

    fn rebuild(&mut self, darkest: [u8; 3], lightest: [u8; 3]) {
        let mut endpoints = vec![darkest, lightest];
        endpoints.sort_unstable();
        endpoints.dedup();
        // Only the children of the chosen box acquire new extents. Keep the
        // original box order for deterministic ties and palette assignment.
        let mut boxes = vec![ColorBox::new(
            // There are 32³ keys and at most 65535² pixels in a GIF canvas.
            self.histogram
                .iter()
                .enumerate()
                .filter(|(_, bin)| bin.count != 0)
                .map(|(key, bin)| PaletteSample {
                    key: key as u16,
                    count: bin.count as u32,
                    color: bin.color(),
                })
                .collect(),
        )];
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
                    let bin = &self.histogram[usize::from(sample.key)];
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

    pub(crate) fn convert(
        &mut self,
        rgb: &CpuVideoFrame<'_>,
        output: &mut Vec<u8>,
        previous: &[u8],
    ) -> Option<(Range<usize>, Range<usize>)> {
        self.histogram.resize(BINS, Bin::default());
        self.histogram.fill(Bin::default());
        self.lookup.resize(BINS, u16::MAX);
        let (width, height) = rgb.dimensions();
        assert!(previous.is_empty() || previous.len() == width * height * 3);
        let (mut left, mut top, mut right, mut bottom) = (width, height, 0, 0);
        let mut changed = 0u64;
        let mut darkest = (luma([255; 3]), [255; 3]);
        let mut lightest = (0, [0; 3]);
        for y in 0..height {
            let row = rgb.row(0, y);
            let prior = previous.get(y * width * 3..(y + 1) * width * 3);
            if prior == Some(row) {
                continue;
            }
            let span = prior.map_or(0..width, |prev| {
                crate::animation::changed_span::<3>(row, prev)
            });
            for x in span {
                let at = x * 3;
                let pixel = &row[at..at + 3];
                if prior.is_some_and(|prior| pixel == &prior[at..at + 3]) {
                    continue;
                }
                left = left.min(x);
                top = top.min(y);
                right = right.max(x + 1);
                bottom = bottom.max(y + 1);
                changed += 1;
                let color = [pixel[0], pixel[1], pixel[2]];
                let value = luma(color);
                if value < darkest.0 {
                    darkest = (value, color);
                }
                if value > lightest.0 {
                    lightest = (value, color);
                }
                let bin = &mut self.histogram[key(color)];
                bin.count += 1;
                for (sum, channel) in bin.sum.iter_mut().zip(color) {
                    *sum += u64::from(channel);
                }
            }
        }
        // Retain a palette below eight RGB levels RMS, but refresh even for a
        // small newly introduced UI color if any occupied bin is badly represented.
        let range_expanded =
            darkest.0 < luma(self.endpoints[0].0) || lightest.0 > luma(self.endpoints[1].0);
        // Error is monotonic. Stop testing the old palette as soon as either
        // limit fails, including when a single stroke extends contrast.
        let mut error = 0u64;
        if changed != 0
            && (self.colors.is_empty()
                || range_expanded
                || self
                    .histogram
                    .iter()
                    .filter(|bin| bin.count != 0)
                    .any(|bin| {
                        let (_, distance) = self.nearest(bin.color());
                        error += u64::from(distance) * bin.count;
                        distance > 3 * BIN_RMS_LIMIT.pow(2)
                            || error > changed * 3 * PALETTE_RMS_LIMIT.pow(2)
                    }))
        {
            self.rebuild(darkest.1, lightest.1);
        }

        // Write only the GIF update, with the compact transparent index.
        // Repeated observations still need a transparent 1x1 frame for timing.
        let transparent = self.colors.len() as u8;
        if changed == 0 {
            output.clear();
            output.push(transparent);
            return None;
        }
        let stride = right - left;
        output.resize(stride * (bottom - top), transparent);
        for y in top..bottom {
            let row = rgb.row(0, y);
            let dst = &mut output[(y - top) * stride..][..stride];
            let prior = previous.get(y * width * 3..(y + 1) * width * 3);
            if prior == Some(row) {
                dst.fill(transparent);
                continue;
            }
            for x in left..right {
                let at = x * 3;
                let pixel = &row[at..at + 3];
                if prior.is_some_and(|prior| pixel == &prior[at..at + 3]) {
                    dst[x - left] = transparent;
                    continue;
                }
                let color = [pixel[0], pixel[1], pixel[2]];
                dst[x - left] = self.index(color);
            }
        }
        Some((left..right, top..bottom))
    }

    fn index(&mut self, color: [u8; 3]) -> u8 {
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
    use ffmpeg_next as ffmpeg;

    fn rows(frame: &ffmpeg::frame::Video) -> CpuVideoFrame<'_> {
        crate::ffmpeg_util::validate_cpu_video_frame(frame).unwrap()
    }

    #[test]
    fn gif_palette_respects_inverted_stride_and_partial_blocks() {
        crate::ffmpeg_util::ensure_ffmpeg_initialized().unwrap();
        let mut frame = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGB24, 103, 3);
        let stride = frame.stride(0);
        frame.data_mut(0).fill(0);
        frame.data_mut(0)[102 * 3..][..3].fill(255);
        // SAFETY: start at the last allocated row and keep all visible rows
        // inside the original reference-counted frame.
        unsafe {
            let raw = &mut *frame.as_mut_ptr();
            raw.data[0] = raw.data[0].add(2 * stride);
            raw.linesize[0] *= -1;
        }
        let mut palette = GifPalette::new(100);
        let mut indices = Vec::new();
        assert_eq!(
            palette.convert(&rows(&frame), &mut indices, &[0; 103 * 3 * 3]),
            Some((102..103, 2..3))
        );
        assert_eq!(indices.len(), 1);
        assert_eq!(palette.colors[indices[0] as usize], [255; 3]);
    }

    #[test]
    fn gif_nearest_color_keeps_the_first_match_on_ties() {
        let mut palette = GifPalette::new(100);
        palette.colors = vec![[0; 3], [2; 3], [254; 3]];
        assert_eq!(palette.nearest([1; 3]), (0, 3));
        assert_eq!(palette.nearest([255; 3]), (2, 3));
    }

    #[test]
    fn gif_palette_bounds_track_visible_changes_on_padded_rows() {
        crate::ffmpeg_util::ensure_ffmpeg_initialized().unwrap();
        let (width, height) = (17, 9);
        let mut rgb = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGB24, width, height);
        let mut indexed = Vec::new();
        let mut palette = GifPalette::new(80);
        rgb.data_mut(0).fill(128);
        assert_eq!(
            palette.convert(&rows(&rgb), &mut indexed, &[]),
            Some((0..17, 0..9))
        );
        let mut previous = vec![128; 17 * 9 * 3];
        assert_eq!(palette.convert(&rows(&rgb), &mut indexed, &previous), None);
        let stride = rgb.stride(0);
        for (x, y) in [(12, 2), (3, 6)] {
            rgb.data_mut(0)[y * stride + x * 3..][..3].fill(200);
        }
        assert_eq!(
            palette.convert(&rows(&rgb), &mut indexed, &previous),
            Some((3..13, 2..7))
        );
        assert_eq!(indexed[2 * 10], palette.colors.len() as u8);
        for (x, y) in [(12, 2), (3, 6)] {
            previous[(y * 17 + x) * 3..][..3].fill(200);
        }
        assert_eq!(palette.convert(&rows(&rgb), &mut indexed, &previous), None);
    }

    #[test]
    fn gif_palette_preserves_flat_colors_and_refreshes_after_scene_change() {
        crate::ffmpeg_util::ensure_ffmpeg_initialized().unwrap();
        // Odd widths exercise AVFrame stride padding.
        let mut rgb = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGB24, 17, 9);
        let mut output = Vec::new();
        let mut quantizer = GifPalette::new(80);
        for colors in [
            [[23, 37, 51], [209, 151, 77]],
            [[250, 17, 180], [12, 239, 221]],
        ] {
            let stride = rgb.stride(0);
            for y in 0..9 {
                for x in 0..17 {
                    rgb.data_mut(0)[y * stride + x * 3..][..3].copy_from_slice(&colors[x % 2]);
                }
            }
            quantizer.convert(&rows(&rgb), &mut output, &[]);
            let palette = quantizer.colors.clone();
            for y in 0..9 {
                for x in 0..17 {
                    assert_eq!(palette[output[y * 17 + x] as usize], colors[x % 2]);
                }
            }
            let indices = output.to_vec();
            quantizer.convert(&rows(&rgb), &mut output, &[]);
            assert_eq!(quantizer.colors, palette);
            assert_eq!(output, indices);
            assert_eq!(quantizer.histogram.len(), BINS);
            assert_eq!(quantizer.lookup.len(), BINS);
        }
    }

    #[test]
    fn gif_palette_preserves_endpoints_inside_averaged_bins() {
        crate::ffmpeg_util::ensure_ffmpeg_initialized().unwrap();
        let mut rgb = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGB24, 17, 9);
        let mut output = Vec::new();
        let stride = rgb.stride(0);
        let colors = [[0; 3], [3; 3], [7; 3], [248; 3], [252; 3], [255; 3]];
        for y in 0..9 {
            for x in 0..17 {
                rgb.data_mut(0)[y * stride + x * 3..][..3]
                    .copy_from_slice(&colors[x % colors.len()]);
            }
        }
        let mut quantizer = GifPalette::new(80);
        quantizer.convert(&rows(&rgb), &mut output, &[]);
        for y in 0..9 {
            for x in 0..17 {
                let color = colors[x % colors.len()];
                if color == [0; 3] || color == [255; 3] {
                    assert_eq!(quantizer.colors[usize::from(output[y * 17 + x])], color);
                }
            }
        }
        assert!(quantizer.colors.len() <= quantizer.max_colors);
    }

    #[test]
    fn gif_palette_refreshes_when_sparse_details_extend_contrast() {
        crate::ffmpeg_util::ensure_ffmpeg_initialized().unwrap();
        let mut rgb = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGB24, 17, 9);
        let mut output = Vec::new();
        rgb.data_mut(0).fill(128);
        let mut quantizer = GifPalette::new(80);
        for endpoints in [[[16; 3], [239; 3]], [[0; 3], [255; 3]]] {
            rgb.data_mut(0)[..3].copy_from_slice(&endpoints[0]);
            rgb.data_mut(0)[3..6].copy_from_slice(&endpoints[1]);
            quantizer.convert(&rows(&rgb), &mut output, &[]);
            for (x, endpoint) in endpoints.iter().enumerate() {
                assert_eq!(quantizer.colors[usize::from(output[x])], *endpoint);
            }
            let palette = quantizer.colors.clone();
            let indices = output.to_vec();
            quantizer.convert(&rows(&rgb), &mut output, &[]);
            assert_eq!(quantizer.colors, palette);
            assert_eq!(output, indices);
        }
    }

    #[test]
    fn gif_quantization_does_not_dither_flat_regions() {
        crate::ffmpeg_util::ensure_ffmpeg_initialized().unwrap();
        let mut rgb = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGB24, 256, 9);
        let mut output = Vec::new();
        let stride = rgb.stride(0);
        for y in 0..9 {
            for x in 0..256 {
                rgb.data_mut(0)[y * stride + x * 3..][..3].fill(x as u8);
            }
        }
        let mut quantizer = GifPalette::new(0);
        quantizer.convert(&rows(&rgb), &mut output, &[]);
        for y in 1..9 {
            assert_eq!(&output[..256], &output[y * 256..][..256]);
        }
    }
}
