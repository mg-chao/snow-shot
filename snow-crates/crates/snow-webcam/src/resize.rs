use crate::RawFrame;

/// Cached separable area filter. Crop before filtering, so portrait/wide sources never stretch.
#[derive(Default)]
pub(crate) struct CropResize {
    #[cfg(feature = "bench-timing")]
    pub native_copy_finished: Option<std::time::Instant>,
    geometry: (usize, usize),
    weights: Vec<Vec<(usize, f32)>>,
    horizontal: Vec<[f32; 4]>,
    vertical: Vec<[f32; 4]>,
}
impl CropResize {
    pub fn convert(
        &mut self,
        frame: &RawFrame,
        size: u32,
        pixels: &mut Vec<u8>,
    ) -> Result<(), String> {
        if frame.width == 0
            || frame.height == 0
            || frame.width > 8192
            || frame.height > 8192
            || frame.stride < frame.width as usize * 4
            || frame
                .stride
                .checked_mul(frame.height.saturating_sub(1) as usize)
                .and_then(|len| len.checked_add(frame.width as usize * 4))
                .is_none_or(|len| len > frame.rgba.len())
        {
            return Err("Invalid webcam frame dimensions or stride.".into());
        }
        let side = frame.width.min(frame.height) as usize;
        let offset_x = (frame.width as usize - side) / 2;
        let offset_y = (frame.height as usize - side) / 2;
        let start = offset_y * frame.stride + offset_x * 4;
        self.filter::<false>(
            &frame.rgba[start..],
            frame.stride,
            side,
            size as usize,
            pixels,
        );
        Ok(())
    }

    #[cfg(any(windows, target_os = "macos", test))]
    pub fn convert_bgra(&mut self, square: &[u8], side: u32, size: u32, pixels: &mut Vec<u8>) {
        #[cfg(feature = "bench-timing")]
        {
            self.native_copy_finished = Some(std::time::Instant::now());
        }
        let side = side as usize;
        self.filter::<true>(square, side * 4, side, size as usize, pixels);
    }

    fn filter<const BGRA: bool>(
        &mut self,
        source: &[u8],
        stride: usize,
        side: usize,
        n: usize,
        pixels: &mut Vec<u8>,
    ) {
        pixels.resize(n * n * 4, 255);
        if side == n {
            for (src, dst) in source.chunks(stride).zip(pixels.chunks_exact_mut(n * 4)) {
                for (input, output) in src.chunks_exact(4).zip(dst.chunks_exact_mut(4)) {
                    let rgba = if BGRA {
                        [input[2], input[1], input[0], 255]
                    } else {
                        [input[0], input[1], input[2], 255]
                    };
                    output.copy_from_slice(&rgba);
                }
            }
            return;
        }
        if self.geometry != (side, n) {
            self.geometry = (side, n);
            self.weights = (0..n)
                .map(|out| {
                    let begin = out as f32 * side as f32 / n as f32;
                    let end = (out + 1) as f32 * side as f32 / n as f32;
                    (begin.floor() as usize..end.ceil() as usize)
                        .map(|i| {
                            (
                                i.min(side - 1),
                                (end.min((i + 1) as f32) - begin.max(i as f32)) / (end - begin),
                            )
                        })
                        .collect()
                })
                .collect();
        }
        // Integrate channels together in native order. Adjacent output rows may
        // share the last input row. Two rows suffice even for a large camera.
        self.horizontal.resize(n, [0.0; 4]);
        self.vertical.resize(n, [0.0; 4]);
        let mut cached = None;
        for (row, weights) in pixels.chunks_exact_mut(n * 4).zip(&self.weights) {
            self.vertical.fill([0.0; 4]);
            for &(sy, weight) in weights {
                if cached != Some(sy) {
                    let start = sy * stride;
                    let src = &source[start..start + side * 4];
                    for (out, taps) in self.horizontal.iter_mut().zip(&self.weights) {
                        let mut sum = [0.0; 4];
                        for &(sx, w) in taps {
                            let px = &src[sx * 4..sx * 4 + 4];
                            for c in 0..4 {
                                sum[c] += f32::from(px[c]) * w;
                            }
                        }
                        *out = sum;
                    }
                    cached = Some(sy);
                }
                for (sum, px) in self.vertical.iter_mut().zip(&self.horizontal) {
                    for c in 0..4 {
                        sum[c] += px[c] * weight;
                    }
                }
            }
            for (dst, sum) in row.chunks_exact_mut(4).zip(&self.vertical) {
                for c in 0..3 {
                    dst[c] = sum[if BGRA { 2 - c } else { c }].round().clamp(0.0, 255.0) as u8;
                }
                dst[3] = 255;
            }
        }
    }
}
