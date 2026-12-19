//! Keep the original 4:2:0 samples outside the bar. Converting the full desktop
//! to RGB and back filters every colored edge a second time.
use ffmpeg_next::{chroma::Location, color::Range, format::Pixel, frame::Video};
use snow_recording_effects::playback::PROGRESS_TRACK_RGBA;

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
    let stride = frame.stride(0);
    for row in frame.data_mut(0).chunks_exact_mut(stride).skip(top) {
        for (x, pixel) in row[..width].iter_mut().enumerate() {
            blend(pixel, 0, 1.0, if x < filled { 1.0 } else { 0.0 });
        }
    }
    for c in 1..=2 {
        let plane = if nv12 { 1 } else { c };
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
                blend(&mut row[index], c, coverage, proportion);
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
                    let rows = rgb.chunks_exact(4 * size.0 as usize).collect::<Vec<_>>();
                    for (y, row) in rows.iter().enumerate() {
                        for (x, pixel) in row.chunks_exact(4).enumerate() {
                            let reference = snow_media::color::limited_bt709(
                                [pixel[0], pixel[1], pixel[2]].map(|v| f32::from(v) / 255.0),
                            )[0];
                            let sample = frame.data(0)[y * frame.stride(0) + x];
                            assert!(sample.abs_diff(reference.round() as u8) <= 1);
                            if y % 2 == 0 && x % 2 == 0 {
                                let uv =
                                    snow_media::color::left_sited_chroma([row, rows[y + 1]], x);
                                for (c, expected) in uv.into_iter().enumerate() {
                                    let (plane, offset) = if format == Pixel::NV12 {
                                        (1, x + c)
                                    } else {
                                        (1 + c, x / 2)
                                    };
                                    let value =
                                        frame.data(plane)[y / 2 * frame.stride(plane) + offset];
                                    assert!(
                                        value.abs_diff(expected.round() as u8) <= 1,
                                        "{format:?} at {x},{y}, width {count}, height {height}, channel {c}"
                                    );
                                }
                            }
                        }
                    }
                }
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
