use snow_stitch_images::{
    Frame, MotionEvidence, MotionOutcome, PixelFormat, ReferenceMode, StitchAxis, StitchOptions,
    Stitcher,
};
use std::sync::Arc;

fn texture(cross: u32, row: u32) -> u8 {
    let seed = row.wrapping_mul(0x27d4_eb2d) ^ cross.wrapping_mul(0x85eb_ca6b);
    ((seed ^ (seed >> 15)).wrapping_mul(0xc2b2_ae35) >> 24) as u8
}

fn view(axis: StitchAxis, width: u32, extent: u32, pixel: impl Fn(u32, u32) -> u8) -> Frame {
    let (w, h) = match axis {
        StitchAxis::Vertical => (width, extent),
        StitchAxis::Horizontal => (extent, width),
    };
    let mut bytes = Vec::with_capacity((w * h * 4) as usize);
    for y in 0..h {
        for x in 0..w {
            let gray = match axis {
                StitchAxis::Vertical => pixel(x, y),
                StitchAxis::Horizontal => pixel(y, x),
            };
            bytes.extend_from_slice(&[gray, gray, gray, 255]);
        }
    }
    Frame::from_shared_buffer(w, h, PixelFormat::Rgba8, Arc::new(bytes)).unwrap()
}

fn start(axis: StitchAxis, first: Frame) -> Stitcher {
    let mut s = Stitcher::new(StitchOptions {
        axis,
        ..Default::default()
    })
    .unwrap();
    assert!(s.push(first).unwrap().is_none());
    s
}

fn ambiguous_panel(axis: StitchAxis) {
    // Both -304 and +112 explain all moving pixels. Neither exceeds the 307-pixel limit.
    let frame = |position| {
        view(axis, 256, 512, |x, y| {
            texture(
                x,
                if (48..464).contains(&y) {
                    (y + position) % 416
                } else {
                    y + 10_000
                },
            )
        })
    };
    for (a, b) in [(0, 304), (304, 0)] {
        let first = frame(a);
        let mut s = start(axis, first.clone());
        let d = s.push(frame(b)).unwrap().unwrap();
        assert_eq!(d.accepted_offset, None, "{axis:?} {a} to {b} {d:?}");
        assert_eq!((d.growth, d.after.viewport_position), (0, 0));
        let MotionEvidence::Ambiguous(offsets) = d.motion_diagnostics.unwrap().evidence else {
            panic!("missing exact aliases");
        };
        let expected = a as i32 - b as i32;
        assert!(offsets.contains(&expected));
        assert!(offsets.contains(&(expected - expected.signum() * 416)));
        // A different ambiguous frame must also be rejected after the first
        // input has made the previous raw capture unsafe for matching.
        let again = s
            .push(frame(if a == 0 { 303 } else { 1 }))
            .unwrap()
            .unwrap();
        assert_eq!(again.accepted_offset, None, "{axis:?} from {a} {again:?}");
        assert_eq!(again.reference_mode, ReferenceMode::CanvasWindow);
        assert!(s.finish().unwrap() == first);
    }
}

fn fixed_header(axis: StitchAxis) {
    let frame = |position| {
        view(axis, 256, 512, |x, y| {
            texture(x, if y < 200 { y } else { y + position })
        })
    };
    let expected = view(axis, 256, 704, texture);
    for (a, b) in [(0, 192), (192, 0)] {
        let mut s = start(axis, frame(a));
        let d = s.push(frame(b)).unwrap().unwrap();
        assert_eq!(d.accepted_offset, Some(a as i32 - b as i32));
        let image = s.finish().unwrap();
        assert_eq!(image.geometry(), expected.geometry());
        let wrong: Vec<_> = (0..704)
            .filter(|&row| {
                (0..256).any(|x| {
                    let pixel = match axis {
                        StitchAxis::Vertical => row * 256 + x,
                        StitchAxis::Horizontal => x * 704 + row,
                    };
                    let i = pixel * 4;
                    image.pixels()[i..i + 4] != expected.pixels()[i..i + 4]
                })
            })
            .collect();
        assert!(
            wrong.is_empty(),
            "{axis:?} {a} to {b} mismatched lines {wrong:?}"
        );
    }
}

fn border_repaint(axis: StitchAxis) {
    let frame = |position, repaint| {
        view(axis, 512, 512, |x, y| {
            let v = texture(
                x,
                if (128..256).contains(&x) {
                    y + position
                } else {
                    y
                },
            );
            if repaint && x == 0 && y == 0 {
                v ^ 255
            } else {
                v
            }
        })
    };
    for repaint in [false, true] {
        let mut s = start(axis, frame(0, false));
        if repaint {
            let still = s.push(frame(0, true)).unwrap().unwrap();
            assert_eq!(still.motion, Some(MotionOutcome::NoMotion));
        }
        for position in (48..=336).step_by(48) {
            let d = s.push(frame(position, true)).unwrap().unwrap();
            assert_eq!(
                d.accepted_offset,
                Some(-48),
                "{axis:?} repaint={repaint} step={position}"
            );
            assert_eq!(d.after.viewport_position, i64::from(position));
            assert_eq!(d.reference_mode, ReferenceMode::Viewport);
        }
    }
}

#[test]
fn repeated_panel_vertical() {
    ambiguous_panel(StitchAxis::Vertical)
}
#[test]
fn repeated_panel_horizontal() {
    ambiguous_panel(StitchAxis::Horizontal)
}
#[test]
fn fixed_header_vertical() {
    fixed_header(StitchAxis::Vertical)
}
#[test]
fn fixed_header_horizontal() {
    fixed_header(StitchAxis::Horizontal)
}
#[test]
fn border_repaint_vertical() {
    border_repaint(StitchAxis::Vertical)
}
#[test]
fn border_repaint_horizontal() {
    border_repaint(StitchAxis::Horizontal)
}

fn motion_limit_recovery(axis: StitchAxis) {
    let frame = |position| view(axis, 256, 256, |x, y| texture(x, y + position));
    let mut options = StitchOptions {
        axis,
        ..Default::default()
    };
    options.estimator.max_motion_ratio = 0.9;
    let mut s = Stitcher::new(options).unwrap();
    s.push(frame(0)).unwrap();
    let large = s.push(frame(200)).unwrap().unwrap();
    assert_eq!(large.accepted_offset, Some(-200));
    assert_eq!(large.canvas_band_height, Some(256));
    let next = s.push(frame(48)).unwrap().unwrap();
    assert_eq!(next.accepted_offset, Some(152));
    assert_eq!(next.after.viewport_position, 48);
    assert_eq!(next.before.accepted_count, 1);
    assert_eq!(next.previous_raw_index, 1);
    assert!(s.finish().unwrap() == view(axis, 256, 456, texture));
}

#[test]
fn motion_limit_recovery_vertical() {
    motion_limit_recovery(StitchAxis::Vertical)
}
#[test]
fn motion_limit_recovery_horizontal() {
    motion_limit_recovery(StitchAxis::Horizontal)
}

#[test]
fn partial_growth_after_reversals_keeps_both_fixed_margins_at_the_edges() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        for (head, foot) in [(200, 0), (0, 200), (160, 64), (64, 160), (112, 80), (0, 0)] {
            let document = |first, last| {
                let extra = last - first;
                view(axis, 256, 512 + extra, |x, y| {
                    let row = if y < head {
                        y + 10_000
                    } else if y >= 512 + extra - foot {
                        y - extra + 10_000
                    } else {
                        y + first
                    };
                    texture(x, row)
                })
            };
            // Cross each boundary from a position inside the existing canvas.
            for positions in [[96, 48, 114, 192, 120, 0], [96, 144, 48, 0, 64, 192]] {
                let mut low = positions[0];
                let mut high = low;
                let mut stitcher = start(axis, document(low, high));
                for pair in positions.windows(2) {
                    let position = pair[1];
                    let step = stitcher
                        .push(document(position, position))
                        .unwrap()
                        .unwrap();
                    let old_range = high - low;
                    low = low.min(position);
                    high = high.max(position);
                    assert_eq!(step.accepted_offset, Some(pair[0] as i32 - position as i32));
                    assert_eq!(step.growth, high - low - old_range);
                    assert!(
                        stitcher.image().unwrap() == document(low, high),
                        "{axis:?} margins {head}/{foot} at {pair:?} {step:?}"
                    );
                }
            }
        }
    }
}

#[test]
fn stationary_margins_survive_an_exposure_change() {
    for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
        let frame = |position, bias| {
            view(axis, 256, 512, |x, y| {
                if y < 200 {
                    255
                } else {
                    texture(x, y + position) / 2 + bias
                }
            })
        };
        for (a, b) in [(0, 192), (192, 0)] {
            let mut stitcher = start(axis, frame(a, 0));
            let step = stitcher.push(frame(b, 16)).unwrap().unwrap();
            assert_eq!(
                step.accepted_offset,
                Some(a as i32 - b as i32),
                "{axis:?} {a} {b} {step:?}"
            );
            let band = step.canvas_band_height.unwrap();
            assert!(
                if a < b { band <= 312 } else { band >= 392 },
                "{axis:?} {step:?}"
            );
        }
    }
}
