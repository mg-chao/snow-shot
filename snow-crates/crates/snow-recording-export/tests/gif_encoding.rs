use std::path::Path;

use ffmpeg_next as ffmpeg;
use snow_recording_export::{
    ExportExecutionMode, ExportFormat, StreamingEncoder, StreamingEncoderConfig, VideoCodec,
};
use snow_recording_model::VideoEncodeConfig;

fn config(path: &Path, width: u32, height: u32) -> StreamingEncoderConfig {
    StreamingEncoderConfig {
        output_path: path.into(),
        format: ExportFormat::Gif,
        width,
        height,
        fps: 20,
        loop_animated_images: true,
        codec: VideoCodec::H264,
        execution_mode: ExportExecutionMode::SoftwareOnly,
        video: VideoEncodeConfig::default(),
        encode_threads: 1,
        audio: Vec::new(),
    }
}

#[derive(Clone, Copy, Debug)]
enum Scene {
    Ui,
    Gradient,
    ScrollingGradient,
}

fn frame(width: u32, height: u32, index: usize, scene: Scene) -> Vec<u8> {
    let mut rgba = Vec::with_capacity(width as usize * height as usize * 4);
    for y in 0..height {
        for x in 0..width {
            let (gx, gy) = if matches!(scene, Scene::ScrollingGradient) {
                (
                    (x + index as u32 * 7) % width,
                    (y + index as u32 * 3) % height,
                )
            } else {
                (x, y)
            };
            let color = if x.abs_diff((index as u32 * 7) % width) < width / 16
                && y > height / 3
                && y < height * 2 / 3
            {
                [215, 139, 71]
            } else if !matches!(scene, Scene::Ui) {
                [
                    (gx * 220 / width + 17) as u8,
                    (gy * 190 / height + 23) as u8,
                    ((gx + gy) * 180 / (width + height) + 31) as u8,
                ]
            } else if y % 27 < 3 && x > width / 6 {
                [181, 197, 211]
            } else if x < width / 6 {
                [37, 49, 61]
            } else {
                [73, 85, 97]
            };
            rgba.extend_from_slice(&[color[0], color[1], color[2], 255]);
        }
    }
    rgba
}

fn decode(path: &Path) -> Vec<(i64, Vec<u8>)> {
    // Composite frame rectangles and transparency into the displayed canvas.
    let mut options = gif::DecodeOptions::new();
    options.set_color_output(gif::ColorOutput::RGBA);
    let mut decoder = options
        .read_info(std::fs::File::open(path).unwrap())
        .unwrap();
    let width = usize::from(decoder.width());
    let mut canvas = vec![0; width * usize::from(decoder.height()) * 4];
    let mut pts = 0;
    let mut frames = Vec::new();
    while let Some(frame) = decoder.read_next_frame().unwrap() {
        assert!(matches!(
            frame.dispose,
            gif::DisposalMethod::Keep | gif::DisposalMethod::Any
        ));
        for y in 0..usize::from(frame.height) {
            for x in 0..usize::from(frame.width) {
                let source = (y * usize::from(frame.width) + x) * 4;
                let destination =
                    ((y + usize::from(frame.top)) * width + x + usize::from(frame.left)) * 4;
                if frame.buffer[source + 3] != 0 {
                    canvas[destination..destination + 4]
                        .copy_from_slice(&frame.buffer[source..source + 4]);
                }
            }
        }
        frames.push((pts, canvas.clone()));
        pts += i64::from(frame.delay);
    }
    frames
}

fn mse(path: &Path, width: u32, height: u32, count: usize, scene: Scene) -> f64 {
    let decoded = decode(path);
    assert_eq!(decoded.len(), count);
    let mut error = 0u64;
    for (index, (_, pixels)) in decoded.into_iter().enumerate() {
        for (actual, expected) in pixels
            .chunks_exact(4)
            .zip(frame(width, height, index, scene).chunks_exact(4))
        {
            assert_eq!(actual[3], 255, "opaque recording must stay opaque");
            for c in 0..3 {
                error += (i64::from(actual[c]) - i64::from(expected[c])).pow(2) as u64;
            }
        }
    }
    error as f64 / (u64::from(width) * u64::from(height) * count as u64 * 3) as f64
}

#[test]
fn gif_palette_preserves_screen_colors_and_compresses_gradients() {
    let directory = tempfile::tempdir().unwrap();
    // Bound the size of each 12-frame fixture without requiring a second encoder.
    // Moving the whole gradient changes many more pixels than moving a single block.
    for (scene, max_kib) in [
        (Scene::Ui, 3),
        (Scene::Gradient, 12),
        (Scene::ScrollingGradient, 90),
    ] {
        let path = directory.path().join(format!("{scene:?}.gif"));
        let (width, height, count) = (192, 108, 12);
        let mut encoder = StreamingEncoder::create(config(&path, width, height)).unwrap();
        for index in 0..count {
            encoder
                .push_rgba_frame_at_pts(index as u64, &frame(width, height, index, scene))
                .unwrap();
        }
        let report = encoder.finish_at_pts(count as u64).unwrap();
        assert_eq!(report.encoded_frames, count as u64);
        let error = mse(&path, width, height, count, scene);
        if matches!(scene, Scene::Ui) {
            assert_eq!(error, 0.0);
        } else {
            assert!(error < 25.0, "{scene:?}: MSE={error}");
        }
        let bytes = path.metadata().unwrap().len();
        assert!(bytes <= max_kib * 1024, "{scene:?}: {bytes} bytes");
    }
}

#[test]
fn gif_preserves_screen_contrast_with_colorful_content() {
    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("screen-contrast.gif");
    let (width, height) = (960usize, 540usize);
    let mut rgba = vec![255; width * height * 4];
    // A white desktop, a thin black text stroke, and an image with many colors.
    // A population-weighted palette used to average the stroke into image
    // colors, decoding pure black as a brighter, tinted color.
    for x in 100..200 {
        rgba[(100 * width + x) * 4..][..3].fill(0);
    }
    for y in 0..180 {
        for x in 0..width {
            let pixel = &mut rgba[((y + 360) * width + x) * 4..][..3];
            pixel.copy_from_slice(&[
                ((x * 73 + y * 19) % 256) as u8,
                ((x * 13 + y * 107) % 256) as u8,
                ((x * 37 + y * 43) % 256) as u8,
            ]);
        }
    }
    let mut encoder = StreamingEncoder::create(config(&path, width as u32, height as u32)).unwrap();
    for pts in 0..2 {
        encoder.push_rgba_frame_at_pts(pts, &rgba).unwrap();
    }
    encoder.finish_at_pts(2).unwrap();
    let frames = decode(&path);
    assert_eq!(frames.len(), 2);
    for (_, pixels) in frames {
        assert!(pixels[..width * 4].chunks_exact(4).all(|p| p == [255; 4]));
        for x in 100..200 {
            assert_eq!(&pixels[(100 * width + x) * 4..][..4], &[0, 0, 0, 255]);
        }
    }
}

#[test]
fn gif_preserves_variable_delays_last_hold_and_single_frame() {
    let directory = tempfile::tempdir().unwrap();
    for points in [&[0u64][..], &[0, 1, 9][..], &[0, 1, 9, 13][..]] {
        let path = directory.path().join(format!("{}.gif", points.len()));
        let mut encoder = StreamingEncoder::create(config(&path, 17, 9)).unwrap();
        let colors = [
            [23, 37, 51, 255],
            [220, 139, 71, 255],
            [12, 239, 221, 255],
            [23, 37, 51, 255],
        ];
        for (index, &pts) in points.iter().enumerate() {
            let color = colors[index];
            encoder
                .push_rgba_frame_at_pts(pts, &color.repeat(17 * 9))
                .unwrap();
        }
        encoder.finish_at_pts(15).unwrap();
        let decoded = decode(&path);
        assert_eq!(
            decoded.iter().map(|f| f.0).collect::<Vec<_>>(),
            points.iter().map(|p| (*p * 5) as i64).collect::<Vec<_>>()
        );
        for (index, (_, pixels)) in decoded.iter().enumerate() {
            for pixel in pixels.chunks_exact(4) {
                assert_eq!(pixel, colors[index]);
            }
        }
        let mut input = gif::DecodeOptions::new()
            .read_info(std::fs::File::open(&path).unwrap())
            .unwrap();
        let mut end = 0;
        while let Some(frame) = input.read_next_frame().unwrap() {
            end += u64::from(frame.delay);
        }
        assert_eq!(end, 75);
    }
}

#[test]
fn gif_palette_changes_keep_sparse_frames_and_unchanged_background() {
    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("sparse-palettes.gif");
    let (width, height) = (193u32, 109u32);
    let mut encoder = StreamingEncoder::create(config(&path, width, height)).unwrap();
    let mut sources = Vec::new();
    for (index, color) in [
        [64, 64, 64],
        [224, 32, 32],
        [224, 32, 32],
        [32, 64, 224],
        [64, 64, 64],
    ]
    .into_iter()
    .enumerate()
    {
        let mut pixels = frame(width, height, 0, Scene::Gradient);
        for y in 40..48usize {
            for x in (50 + index * 4)..(58 + index * 4) {
                pixels[(y * width as usize + x) * 4..][..3].copy_from_slice(&color);
            }
        }
        encoder
            .push_rgba_frame_at_pts(index as u64, &pixels)
            .unwrap();
        sources.push(pixels);
    }
    encoder.finish_at_pts(sources.len() as u64).unwrap();
    let decoded = decode(&path);
    for index in 1..sources.len() {
        for pixel in 0..(width * height) as usize {
            let at = pixel * 4;
            if sources[index][at..at + 3] == sources[index - 1][at..at + 3] {
                assert_eq!(
                    decoded[index].1[at..at + 4],
                    decoded[index - 1].1[at..at + 4],
                    "unchanged source pixel changed after palette replacement, frame {index}"
                );
            }
        }
    }
    let mut input = gif::DecodeOptions::new()
        .read_info(std::fs::File::open(&path).unwrap())
        .unwrap();
    let mut index = 0;
    while let Some(frame) = input.read_next_frame().unwrap() {
        if index > 0 {
            assert!(
                u32::from(frame.width) * u32::from(frame.height) <= 12 * 8,
                "small RGB changes must stay cropped after palette replacement"
            );
            assert_eq!(frame.dispose, gif::DisposalMethod::Keep);
        }
        index += 1;
    }
    assert_eq!(index, sources.len());
}

#[test]
fn gif_compacts_sparse_local_palettes_without_changing_later_frames() {
    // Put the same two edits on distant rows and then on a single wide row.
    for (width, height) in [(16, 8), (128, 1)] {
        check_sparse_local_palettes(width, height);
    }
}

fn check_sparse_local_palettes(width: u32, height: u32) {
    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("compact-local.gif");
    let mut encoder = StreamingEncoder::create(config(&path, width, height)).unwrap();
    // Separate RGB bins give the first scene 64 exact colors and the second
    // 128. The same sparse swap should only need a table in the second scene.
    let scene: Vec<_> = (0..128u8)
        .map(|i| [i % 8 * 32, i / 8 % 8 * 32, i / 64 * 32, 255])
        .collect();
    let global: Vec<_> = scene.iter().map(|&[r, g, _, a]| [r, g, 255, a]).collect();
    let mut global_update = global.clone();
    global_update.swap(1, 126);
    let mut update = scene.clone();
    update.swap(1, 126);
    let mut later = update.clone();
    later.swap(3, 117);
    let sources = [global, global_update, scene, update.clone(), update, later];
    for (pts, pixels) in sources.iter().enumerate() {
        encoder
            .push_rgba_frame_at_pts(pts as u64, pixels.as_flattened())
            .unwrap();
    }
    encoder.finish_at_pts(sources.len() as u64).unwrap();

    let decoded = decode(&path);
    assert_eq!(decoded.len(), sources.len());
    for (i, ((pts, pixels), source)) in decoded.iter().zip(&sources).enumerate() {
        assert_eq!(*pts, i as i64 * 5);
        assert_eq!(pixels, source.as_flattened(), "frame {i}");
    }
    let mut input = gif::DecodeOptions::new()
        .read_info(std::fs::File::open(&path).unwrap())
        .unwrap();
    // The new scene uses all 128 entries for color. Two colors plus
    // transparency pad to four entries. A hold needs no local table.
    for entries in [0, 0, 128, 4, 0, 4] {
        let frame = input.read_next_frame().unwrap().unwrap();
        assert_eq!(frame.palette.as_ref().map_or(0, Vec::len), entries * 3);
    }
}

#[test]
fn gif_local_tables_fit_the_used_colors_and_only_reserve_transparency_for_gaps() {
    let directory = tempfile::tempdir().unwrap();
    let path = directory.path().join("local-boundaries.gif");
    // Fill the 253 quantizer bins and both protected endpoints. Repeating
    // the two bin centers keeps their averages exact alongside black and white.
    let mut row = vec![[0, 0, 0, 255], [4, 4, 4, 255]];
    for i in 0..251u8 {
        row.push([16 + i % 8 * 24, 16 + i / 8 % 8 * 24, 16 + i / 64 * 48, 255]);
    }
    row.extend([[252, 252, 252, 255], [255; 4]]);
    row.extend([[4, 4, 4, 255]; 8]);
    row.extend([[252, 252, 252, 255]; 8]);
    let scene = row.repeat(2);
    let mut settings = config(&path, row.len() as u32, 2);
    settings.video.quality = 100;
    let mut encoder = StreamingEncoder::create(settings).unwrap();
    let mut sources = vec![vec![[30, 40, 250, 255]; scene.len()], scene.clone()];
    let mut tables = vec![(0, Some(1)), (256, None)];
    for count in [2usize, 3, 63, 64, 65, 127, 128, 129, 255] {
        for gaps in [false, true] {
            let mut changed = scene.clone();
            changed[..count].rotate_left(1);
            if gaps {
                changed[row.len()] = changed[0];
            }
            let size = (count + usize::from(gaps)).next_power_of_two();
            let table = (size, gaps.then_some(0));
            sources.extend([changed.clone(), changed, scene.clone()]);
            tables.extend([table, (0, Some(1)), table]);
        }
    }
    for (pts, source) in sources.iter().enumerate() {
        encoder
            .push_rgba_frame_at_pts(pts as u64, source.as_flattened())
            .unwrap();
    }
    encoder.finish_at_pts(sources.len() as u64).unwrap();

    let decoded = decode(&path);
    assert_eq!(decoded.len(), sources.len());
    let mut input = gif::DecodeOptions::new()
        .read_info(std::fs::File::open(&path).unwrap())
        .unwrap();
    for (i, (entries, transparent)) in tables.into_iter().enumerate() {
        let frame = input.read_next_frame().unwrap().unwrap();
        assert_eq!(
            frame.palette.as_ref().map_or(0, Vec::len),
            entries * 3,
            "table {i}"
        );
        assert_eq!(frame.transparent, transparent, "transparency {i}");
        assert_eq!(decoded[i].0, i as i64 * 5);
        assert_eq!(decoded[i].1, sources[i].as_flattened(), "pixels {i}");
    }
}

#[test]
fn gif_quality_controls_color_budget_and_size() {
    let directory = tempfile::tempdir().unwrap();
    let mut measurements = Vec::new();
    for (quality, max_entries) in [(0, 16), (80, 208), (100, 256)] {
        let path = directory.path().join(format!("quality-{quality}.gif"));
        let mut settings = config(&path, 192, 108);
        settings.video.quality = quality;
        let mut encoder = StreamingEncoder::create(settings).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &frame(192, 108, 0, Scene::Gradient))
            .unwrap();
        encoder.finish_at_pts(1).unwrap();
        let mut input = gif::DecodeOptions::new()
            .read_info(std::fs::File::open(&path).unwrap())
            .unwrap();
        let first = input.read_next_frame().unwrap().unwrap();
        let used = first
            .buffer
            .iter()
            .copied()
            .collect::<std::collections::BTreeSet<_>>();
        assert!(
            used.len() < max_entries,
            "reserve one color for transparent differences"
        );
        measurements.push((
            std::fs::metadata(&path).unwrap().len(),
            mse(&path, 192, 108, 1, Scene::Gradient),
        ));
    }
    assert!(measurements[0].0 < measurements[2].0);
    assert!(measurements[0].1 > measurements[1].1);
    assert!(measurements[1].1 > measurements[2].1);
}

#[test]
fn gif_prepared_and_rgba_paths_share_quality_deltas_and_replacement_timing() {
    let directory = tempfile::tempdir().unwrap();
    let mut outputs = Vec::new();
    for prepared in [false, true] {
        let path = directory.path().join(format!("prepared-{prepared}.gif"));
        let mut settings = config(&path, 193, 109);
        settings.video.quality = 17;
        let mut encoder = StreamingEncoder::create(settings).unwrap();
        // Preparing a frame that is subsequently replaced must not advance
        // palette or RGB-difference state. Repeat the last source as a hold.
        for (index, pts) in [0, 0, 3, 8, 13].into_iter().enumerate() {
            let mut pixels = frame(193, 109, index.min(3), Scene::Gradient);
            if prepared {
                // Changing only source alpha must leave both the indexed
                // updates and the final transparent hold identical.
                for (i, alpha) in pixels.iter_mut().skip(3).step_by(4).enumerate() {
                    *alpha = (i + index) as u8;
                }
                let mut rgba = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 193, 109);
                let stride = rgba.stride(0);
                for y in 0..109 {
                    rgba.data_mut(0)[y * stride..][..193 * 4]
                        .copy_from_slice(&pixels[y * 193 * 4..][..193 * 4]);
                }
                assert_eq!(encoder.input_pixel_format(), rgba.format());
                encoder
                    .push_prepared_video_frame_ref_at_pts(pts, &rgba)
                    .unwrap();
            } else {
                encoder.push_rgba_frame_at_pts(pts, &pixels).unwrap();
            }
        }
        assert_eq!(encoder.finish_at_pts(20).unwrap().encoded_frames, 4);
        let frames = decode(&path);
        assert_eq!(
            frames.iter().map(|f| f.0).collect::<Vec<_>>(),
            [0, 15, 40, 65]
        );
        assert_eq!(frames[2].1, frames[3].1);
        let mut input = gif::DecodeOptions::new()
            .read_info(std::fs::File::open(&path).unwrap())
            .unwrap();
        let mut duration = 0;
        while let Some(frame) = input.read_next_frame().unwrap() {
            duration += frame.delay;
        }
        assert_eq!(duration, 100);
        outputs.push(std::fs::read(path).unwrap());
    }
    assert_eq!(outputs[0], outputs[1]);
}
