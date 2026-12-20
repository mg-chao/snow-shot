//! Keep the original 4:2:0 samples outside playback overlays. Converting the full desktop
//! to RGB and back filters every colored edge a second time.
use crate::resize::RecordingResizePlan;
use ffmpeg_next::{chroma::Location, color::Range, format::Pixel, frame::Video};
use snow_recording_effects::{keyboard_overlay::Keycap, playback::PROGRESS_TRACK_RGBA};

pub(super) fn can_edit(frame: &Video, canvas: (u32, u32)) -> bool {
    // Padded animation intermediates must first be cropped to their logical canvas.
    (frame.width(), frame.height()) == canvas
        && frame.chroma_location() == Location::Left
        && frame.color_range() == Range::MPEG
        && !frame.is_interlaced()
}

fn ink([r, g, b, a]: [u8; 4]) -> ([f32; 3], f32) {
    (
        snow_media::color::limited_bt709([r, g, b].map(|value| f32::from(value) / 255.0)),
        f32::from(a) / 255.0,
    )
}

pub(super) fn draw_bar(frame: &mut Video, height: u32, filled: usize, rgba: [u8; 4]) {
    let (fill, alpha) = ink(rgba);
    let (track, opacity) = ink(PROGRESS_TRACK_RGBA);
    let width = frame.width() as usize;
    let top = frame.height().saturating_sub(height) as usize;
    let nv12 = frame.format() == Pixel::NV12;
    // Constant-alpha blending commutes with the affine RGB to YUV matrix.
    // At partial footprints weight fill and track separately, leaving the
    // original sample untouched above the top edge.
    let blend = |pixel: &mut u8, c: usize, coverage: f32, proportion: f32| {
        let value = f32::from(*pixel);
        let fg = alpha * proportion * (fill[c] - value);
        let bg = opacity * (1.0 - proportion) * (track[c] - value);
        *pixel = (value + coverage * (fg + bg)).round() as u8;
    };
    // Only the fill boundary and a partial top chroma row need weighted blending.
    // Reuse the same rounded result for every other occurrence of an input byte.
    let table = |c, ratio| -> [u8; 256] {
        std::array::from_fn(|i| {
            let mut pixel = i as u8;
            blend(&mut pixel, c, 1.0, ratio);
            pixel
        })
    };
    let stride = frame.stride(0);
    let ink = table(0, 1.0);
    let track = table(0, 0.0);
    for row in frame.data_mut(0).chunks_exact_mut(stride).skip(top) {
        let (left, right) = row[..width].split_at_mut(filled.min(width));
        for pixel in left {
            *pixel = ink[usize::from(*pixel)];
        }
        for pixel in right {
            *pixel = track[usize::from(*pixel)];
        }
    }
    for c in 1..=2 {
        let plane = if nv12 { 1 } else { c };
        let ink = table(c, 1.0);
        let track = table(c, 0.0);
        let stride = frame.stride(plane);
        for (y, row) in frame
            .data_mut(plane)
            .chunks_exact_mut(stride)
            .enumerate()
            .skip(top / 2)
        {
            let coverage = if y * 2 < top { 0.5 } else { 1.0 };
            for x in (0..width).step_by(2) {
                // Even-column chroma uses [1 2 1] with left-edge replication.
                let proportion = if x + 1 < filled {
                    1.0
                } else if x < filled {
                    0.75
                } else if x == filled && x > 0 {
                    0.25
                } else {
                    0.0
                };
                let index = if nv12 { x + c - 1 } else { x / 2 };
                let pixel = &mut row[index];
                if coverage == 1.0 && proportion == 1.0 {
                    *pixel = ink[usize::from(*pixel)];
                } else if coverage == 1.0 && proportion == 0.0 {
                    *pixel = track[usize::from(*pixel)];
                } else {
                    blend(pixel, c, coverage, proportion);
                }
            }
        }
    }
}

/// One renderer and one fixed canvas belong to this export. A new second
/// invalidates the projected badge, even when the decoded picture is held.
#[derive(Default)]
pub(super) struct Timer {
    projected: Option<(u64, Keycap, i32, i32)>,
}

impl Timer {
    pub(super) fn draw(
        &mut self,
        frame: &mut Video,
        second: u64,
        badge: &Keycap,
        (x, y): (i32, i32),
        resize: Option<&RecordingResizePlan>,
    ) {
        let Some(plan) = resize else {
            return draw_badge(frame, badge, x, y);
        };
        if !matches!(self.projected, Some((at, ..)) if at == second) {
            let (pixels, rect) =
                plan.resize_overlay(&badge.pixels, (badge.width, badge.height), (x, y));
            let scaled = Keycap {
                width: rect.width,
                height: rect.height,
                pixels,
            };
            self.projected = Some((second, scaled, rect.x as i32, rect.y as i32));
        }
        if let Some((_, scaled, dx, dy)) = &self.projected {
            draw_badge(frame, scaled, *dx, *dy);
        }
    }
}

fn draw_badge(frame: &mut Video, badge: &Keycap, x0: i32, y0: i32) {
    let w = frame.width() as i32;
    let h = frame.height() as i32;
    let x1 = (x0 + badge.width as i32).clamp(0, w);
    let y1 = (y0 + badge.height as i32).clamp(0, h);
    let left = x0.max(0);
    let top = y0.max(0);
    if left >= x1 || top >= y1 {
        return;
    }
    // Outside the badge the overlay is transparent. Only the left edge of
    // the video itself replicates column zero for the chroma filter.
    let read = |x: i32, y: i32| {
        let x = x.max(0);
        if x < left || x >= x1 || y < top || y >= y1 {
            return [0.0; 4];
        }
        let i = (((y - y0) as usize) * badge.width as usize + (x - x0) as usize) * 4;
        [0, 1, 2, 3].map(|c| f32::from(badge.pixels[i + c]))
    };
    // The RGB channels are premultiplied. Remove the matrix's constant
    // offset before compositing, then restore its alpha-weighted contribution.
    let blend = |pixel: &mut u8, component: f32, alpha: f32, black: f32| {
        let p = f32::from(*pixel);
        *pixel = (p + (component - black) + alpha * (black - p)).round() as u8;
    };
    let stride = frame.stride(0);
    let luma = frame.data_mut(0);
    for y in top..y1 {
        for x in left..x1 {
            let [r, g, b, a] = read(x, y).map(|v| v / 255.0);
            let [value, _, _] = snow_media::color::limited_bt709([r, g, b]);
            blend(&mut luma[y as usize * stride + x as usize], value, a, 16.0);
        }
    }
    let nv12 = frame.format() == Pixel::NV12;
    // Filter alpha and color together on the same left-sited grid as capture.
    // An odd last column contributes to the next even sample as its left tap.
    for y in ((top & !1)..y1).step_by(2) {
        for x in ((left & !1)..(x1 + 1).min(w)).step_by(2) {
            let mut sum = [0.0; 4];
            for yy in [y, y + 1] {
                let a = read(x - 1, yy);
                let b = read(x, yy);
                let c = read(x + 1, yy);
                for k in 0..4 {
                    sum[k] += a[k] + 2.0 * b[k] + c[k];
                }
            }
            let [r, g, b, a] = sum.map(|v| v / (8.0 * 255.0));
            let [_, u, v] = snow_media::color::limited_bt709([r, g, b]);
            for (i, value) in [u, v].into_iter().enumerate() {
                let (plane, col) = if nv12 {
                    (1, x as usize + i)
                } else {
                    (i + 1, x as usize / 2)
                };
                let offset = y as usize / 2 * frame.stride(plane) + col;
                blend(&mut frame.data_mut(plane)[offset], value, a, 128.0);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use ffmpeg_next::color::TransferCharacteristic;
    use snow_recording_effects::{playback::PlaybackRenderer, surface::RgbaSurface};
    use snow_recording_model::{FinalizedTimeline, PlaybackOverlay};

    fn check_pixels(frame: &Video, rgb: &[u8]) {
        let format = frame.format();
        let rows = rgb
            .chunks_exact(4 * frame.width() as usize)
            .collect::<Vec<_>>();
        for (y, row) in rows.iter().enumerate() {
            for (x, pixel) in row.chunks_exact(4).enumerate() {
                let reference = snow_media::color::limited_bt709(
                    [pixel[0], pixel[1], pixel[2]].map(|v| f32::from(v) / 255.0),
                )[0];
                let sample = frame.data(0)[y * frame.stride(0) + x];
                assert!(sample.abs_diff(reference.round() as u8) <= 1);
                if y % 2 == 0 && x % 2 == 0 {
                    let uv = snow_media::color::left_sited_chroma([row, rows[y + 1]], x);
                    for (c, expected) in uv.into_iter().enumerate() {
                        let (plane, offset) = if format == Pixel::NV12 {
                            (1, x + c)
                        } else {
                            (1 + c, x / 2)
                        };
                        let value = frame.data(plane)[y / 2 * frame.stride(plane) + offset];
                        assert!(
                            value.abs_diff(expected.round() as u8) <= 1,
                            "{format:?} at {x},{y}, channel {c}"
                        );
                    }
                }
            }
        }
    }

    #[test]
    fn progress_matches_rgb_reference_across_partial_chroma_footprints() {
        // A neutral background avoids any initial chroma reconstruction loss.
        let size = (30, 16);
        let timeline = FinalizedTimeline::new(1000, 31).unwrap();
        for format in [Pixel::YUV420P, Pixel::NV12] {
            for (height, alpha) in [(3, 128), (8, 0), (20, 255)] {
                let rgba = [225, 40, 86, alpha];
                let mut renderer = PlaybackRenderer::new(
                    PlaybackOverlay::ProgressBar { height, rgba },
                    size,
                    None,
                )
                .unwrap();
                for count in [0, 1, 2, 15, 16, 29, 30] {
                    let current = timeline.frame(count).unwrap();
                    let mut rgb = [128, 128, 128, 255].repeat((size.0 * size.1) as usize);
                    renderer
                        .draw_to(
                            &mut RgbaSurface {
                                pixels: &mut rgb,
                                dimensions: size,
                            },
                            current,
                            Some(timeline),
                        )
                        .unwrap();
                    let mut frame = Video::new(format, size.0, size.1);
                    frame.data_mut(0).fill(126);
                    for plane in 1..frame.planes() {
                        frame.data_mut(plane).fill(128);
                    }
                    draw_bar(&mut frame, height, count as usize, rgba);
                    check_pixels(&frame, &rgb);
                }
            }
        }
    }

    #[test]
    fn premultiplied_badge_matches_rgb_at_partial_and_clipped_chroma_samples() {
        let (width, height) = (20usize, 12usize);
        let mut badge = Keycap {
            width: 9,
            height: 7,
            pixels: vec![],
        };
        for i in 0..badge.width * badge.height {
            let a = [0, 17, 120, 216, 255][i as usize % 5];
            badge.pixels.extend([a, a / 2, a / 5, a]);
        }
        // Use a colored background so incorrect chroma alpha also changes the result.
        let background = [37u8, 138, 191];
        let [luma, cb, cr] =
            snow_media::color::limited_bt709(background.map(|v| f32::from(v) / 255.0))
                .map(|v| v.round() as u8);
        for format in [Pixel::YUV420P, Pixel::NV12] {
            for (x, y) in [(0, 0), (1, 3), (3, 4), (-5, 2), (17, 9), (9, 14), (-12, 0)] {
                let mut frame = Video::new(format, width as u32, height as u32);
                frame.data_mut(0).fill(luma);
                if format == Pixel::NV12 {
                    for uv in frame.data_mut(1).chunks_exact_mut(2) {
                        uv.copy_from_slice(&[cb, cr]);
                    }
                } else {
                    frame.data_mut(1).fill(cb);
                    frame.data_mut(2).fill(cr);
                }
                draw_badge(&mut frame, &badge, x, y);
                let mut rgb =
                    [background[0], background[1], background[2], 255].repeat(width * height);
                for j in 0..height {
                    for i in 0..width {
                        let sx = i as i32 - x;
                        let sy = j as i32 - y;
                        if !(0..badge.width as i32).contains(&sx)
                            || !(0..badge.height as i32).contains(&sy)
                        {
                            continue;
                        }
                        let start = (sy as usize * badge.width as usize + sx as usize) * 4;
                        let src = &badge.pixels[start..start + 4];
                        for c in 0..3 {
                            let base =
                                (u32::from(background[c]) * (255 - u32::from(src[3])) + 127) / 255;
                            rgb[(j * width + i) * 4 + c] = src[c] + base as u8;
                        }
                    }
                }
                check_pixels(&frame, &rgb);
            }
        }
    }

    #[test]
    fn editing_requires_explicit_siting_range_and_an_uncropped_canvas() {
        let mut frame = Video::new(Pixel::YUV420P, 32, 16);
        frame.set_color_range(Range::MPEG);
        assert!(!can_edit(&frame, (32, 16)));
        crate::color::frame(&mut frame, TransferCharacteristic::BT709);
        assert!(can_edit(&frame, (32, 16)));
        assert!(!can_edit(&frame, (31, 15)));
        frame.set_color_range(Range::JPEG);
        assert!(!can_edit(&frame, (32, 16)));
    }
}
