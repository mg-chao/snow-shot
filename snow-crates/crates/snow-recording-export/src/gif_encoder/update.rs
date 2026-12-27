//! Compare source RGB before quantization. A new palette must never change a
//! pixel that was left on the canvas by an earlier frame.

use super::palette::Histogram;
use crate::animation::RgbaFrame;
use std::ops::Range;

/// A horizontal run of changed blocks, trimmed to the first and last changed
/// pixel. It can contain unchanged pixels between the endpoints.
struct RowSpan {
    y: usize,
    columns: Range<usize>,
}

#[derive(Default)]
pub(super) struct GifCanvas {
    previous: Vec<u8>,
    spans: Vec<RowSpan>,
}

/// Borrow the source and the canvas together so indexing and committing
/// always refer to the same comparison. The canvas reuses its span storage.
pub(super) struct GifUpdate<'a> {
    pub columns: Range<usize>,
    pub rows: Range<usize>,
    pub has_gaps: bool,
    spans: &'a [RowSpan],
    source: &'a RgbaFrame<'a>,
    previous: &'a mut Vec<u8>,
}

impl GifCanvas {
    pub(super) fn analyze<'a>(
        &'a mut self,
        source: &'a RgbaFrame<'a>,
        histogram: &mut Histogram,
    ) -> Option<GifUpdate<'a>> {
        histogram.clear();
        self.spans.clear();
        let (width, height) = source.dimensions();
        let stride = width * 4;
        debug_assert!(self.previous.is_empty() || self.previous.len() == stride * height);
        let (mut left, mut right) = (width, 0);
        for y in 0..height {
            let row = source.row(y);
            let prior = self.previous.get(y * stride..(y + 1) * stride);
            if prior == Some(row) {
                continue;
            }
            for span in changed_spans(row, prior) {
                let mut first = span.end;
                let mut end = span.start;
                for x in span {
                    if let Some(color) = changed_rgb(row, prior, x) {
                        first = first.min(x);
                        end = x + 1;
                        histogram.add(color);
                    }
                }
                debug_assert!(first < end);
                left = left.min(first);
                right = right.max(end);
                self.spans.push(RowSpan {
                    y,
                    columns: first..end,
                });
            }
        }
        let rows = self.spans.first()?.y..self.spans.last()?.y + 1;
        let columns = left..right;
        Some(GifUpdate {
            has_gaps: histogram.pixels() < (columns.len() * rows.len()) as u64,
            columns,
            rows,
            spans: &self.spans,
            source,
            previous: &mut self.previous,
        })
    }
}

impl GifUpdate<'_> {
    /// Initialize transparent gaps just once. The caller chooses global or
    /// local indices before writing the first pixel.
    pub(super) fn write_indices(
        &self,
        output: &mut Vec<u8>,
        transparent: u8,
        mut index: impl FnMut([u8; 3]) -> u8,
    ) {
        let stride = self.source.dimensions().0 * 4;
        let width = self.columns.len();
        if self.has_gaps {
            output.clear();
        }
        output.resize(width * self.rows.len(), transparent);
        for span in self.spans {
            let row = self.source.row(span.y);
            // Dense rectangles can be indexed without reading the old canvas.
            let prior = self
                .has_gaps
                .then(|| &self.previous[span.y * stride..(span.y + 1) * stride]);
            let start =
                (span.y - self.rows.start) * width + (span.columns.start - self.columns.start);
            let dst = &mut output[start..][..span.columns.len()];
            for (out, x) in dst.iter_mut().zip(span.columns.clone()) {
                if let Some(color) = changed_rgb(row, prior, x) {
                    *out = index(color);
                }
            }
        }
    }

    /// Called only after the writer accepts the complete image.
    pub(super) fn commit(self) {
        let (width, height) = self.source.dimensions();
        self.previous.resize(width * height * 4, 0);
        for span in self.spans {
            let start = span.columns.start * 4;
            let bytes = span.columns.len() * 4;
            let target = span.y * width * 4 + start;
            self.previous[target..][..bytes]
                .copy_from_slice(&self.source.row(span.y)[start..][..bytes]);
        }
    }
}

fn changed_rgb(row: &[u8], prior: Option<&[u8]>, x: usize) -> Option<[u8; 3]> {
    let at = x * 4;
    let pixel = &row[at..at + 3];
    if prior.is_some_and(|old| pixel == &old[at..at + 3]) {
        return None;
    }
    Some([pixel[0], pixel[1], pixel[2]])
}

/// Alpha-only differences never enter the histogram or create a run. Reduce
/// the XORs in each block so the compiler can compare several pixels at once.
fn rgb_differs(row: &[u8], prior: &[u8]) -> bool {
    let (pixels, _) = row.as_chunks::<4>();
    let (old, _) = prior.as_chunks::<4>();
    let diff = pixels.iter().zip(old).fold(0, |diff, (&a, &b)| {
        diff | (u32::from_le_bytes(a) ^ u32::from_le_bytes(b))
    });
    diff & 0x00ff_ffff != 0
}

/// Group consecutive differing blocks, including a partial last block.
fn changed_spans<'a>(
    row: &'a [u8],
    prior: Option<&'a [u8]>,
) -> impl Iterator<Item = Range<usize>> + 'a {
    const BLOCK: usize = 32;
    let width = row.len() / 4;
    let mut blocks = (0..width).step_by(BLOCK);
    let different = move |&x: &usize| {
        let bytes = x * 4..(x + BLOCK).min(width) * 4;
        prior.is_none_or(|old| rgb_differs(&row[bytes.clone()], &old[bytes]))
    };
    std::iter::from_fn(move || {
        let start = blocks.find(different)?;
        let end = blocks.find(|x| !different(x)).unwrap_or(width);
        Some(start..end)
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use ffmpeg_next as ffmpeg;

    #[test]
    fn gif_changes_respect_padding_inverted_stride_and_partial_blocks() {
        crate::ffmpeg_util::ensure_ffmpeg_initialized().unwrap();
        let mut frame = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 103, 3);
        let stride = frame.stride(0);
        frame.data_mut(0).fill(42);
        for row in frame.data_mut(0).chunks_exact_mut(stride) {
            row[..103 * 4].fill(0);
        }
        frame.data_mut(0)[102 * 4..][..3].fill(255);
        // SAFETY: reverse the three visible rows inside the retained allocation.
        unsafe {
            let raw = &mut *frame.as_mut_ptr();
            raw.data[0] = raw.data[0].add(2 * stride);
            raw.linesize[0] *= -1;
        }
        let input =
            RgbaFrame::Prepared(crate::ffmpeg_util::validate_cpu_video_frame(&frame).unwrap());
        let mut canvas = GifCanvas {
            previous: vec![0; 103 * 3 * 4],
            ..Default::default()
        };
        let mut histogram = Histogram::default();
        let update = canvas.analyze(&input, &mut histogram).unwrap();
        assert_eq!(update.columns, 102..103);
        assert_eq!(update.rows, 2..3);
        assert!(!update.has_gaps);
        let mut indices = vec![7; 103 * 3];
        update.write_indices(&mut indices, 0, |rgb| rgb[0]);
        assert_eq!(indices, [255]);
        update.commit();
        assert!(canvas.analyze(&input, &mut histogram).is_none());
    }

    #[test]
    fn gif_sparse_updates_preserve_gaps_and_commit_only_on_success() {
        let (width, height) = (137, 5);
        let previous = [80, 80, 80, 255].repeat(width * height);
        let mut pixels = previous.clone();
        pixels[3] = 0;
        for (x, y, level) in [(3, 1, 0), (7, 1, 192), (129, 1, 255), (64, 4, 192)] {
            pixels[(y * width + x) * 4..][..3].fill(level);
        }
        let input = RgbaFrame::Packed {
            pixels: &pixels,
            width,
            height,
        };
        let mut canvas = GifCanvas {
            previous,
            ..Default::default()
        };
        let mut histogram = Histogram::default();
        // Discarding an update leaves the same changes to be encoded next time.
        assert!(canvas.analyze(&input, &mut histogram).is_some());
        let update = canvas.analyze(&input, &mut histogram).unwrap();
        assert_eq!(histogram.pixels(), 4);
        assert_eq!(update.columns, 3..130);
        assert_eq!(update.rows, 1..5);
        assert!(update.has_gaps);
        let runs: Vec<_> = update
            .spans
            .iter()
            .map(|span| (span.y, span.columns.clone()))
            .collect();
        assert_eq!(runs, [(1, 3..8), (1, 129..130), (4, 64..65)]);
        let mut indices = vec![17; 137 * 5];
        update.write_indices(&mut indices, 1, |rgb| rgb[0]);
        let mut expected = vec![1; 127 * 4];
        for (offset, level) in [(0, 0), (4, 192), (126, 255), (3 * 127 + 61, 192)] {
            expected[offset] = level;
        }
        assert_eq!(indices, expected);
        update.commit();
        assert!(canvas.analyze(&input, &mut histogram).is_none());
        assert_eq!(histogram.pixels(), 0);
        assert!(canvas.spans.is_empty());
    }

    #[test]
    fn gif_alpha_only_changes_never_enter_the_pixel_scan() {
        for width in [1, 31, 32, 33, 63, 64, 65, 137] {
            let old = [30, 50, 70, 0].repeat(width);
            let mut row = [30, 50, 70, 255].repeat(width);
            assert!(changed_spans(&row, Some(&old)).next().is_none());
            for x in 0..width {
                for channel in 0..3 {
                    row[x * 4 + channel] ^= 1;
                    let start = x / 32 * 32;
                    assert!(
                        changed_spans(&row, Some(&old))
                            .eq(std::iter::once(start..(start + 32).min(width)))
                    );
                    row[x * 4 + channel] ^= 1;
                }
            }
        }
    }
}
