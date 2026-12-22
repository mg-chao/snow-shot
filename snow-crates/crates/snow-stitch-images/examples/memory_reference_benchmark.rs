//! Contained motion from either the previous capture or a canvas window.
//! The fallback fixture alternates exposure beyond the fast color tolerance.
//! Input cloning remains in total latency. Instrumented scopes are inclusive.
//!
//! Run the release build with perf-instrumentation. The four scenarios below
//! also accept a -4k suffix for a 31.6 MiB viewport.

#[path = "../../../benchmark-support/memory.rs"]
mod memory;

use snow_stitch_images::{
    Frame, PixelFormat, ReferenceMode, StitchAxis, StitchBranch, StitchOptions, Stitcher, perf,
};

fn texture(width: u32, height: u32, position: u32, axis: StitchAxis, exposure: u8) -> Frame {
    let mut pixels = Vec::with_capacity(width as usize * height as usize * 4);
    for y in 0..height {
        for x in 0..width {
            let (cross, primary) = match axis {
                StitchAxis::Vertical => (x, y + position),
                StitchAxis::Horizontal => (y, x + position),
            };
            let mut value =
                (cross / 4).wrapping_mul(0xc2b2_ae35) ^ (primary / 4).wrapping_mul(0x27d4_eb2d);
            value ^= value >> 16;
            value = value.wrapping_mul(0x7feb_352d);
            let gray = ((value >> 24) as u8).saturating_add(exposure);
            pixels.extend_from_slice(&[gray, gray, gray, 255]);
        }
    }
    Frame::new(width, height, PixelFormat::Rgba8, pixels).unwrap()
}

fn full_checksum(bytes: &[u8]) -> u64 {
    // Full output verification occurs outside all latency samples.
    bytes.iter().fold(bytes.len() as u64, |hash, byte| {
        hash.wrapping_mul(0x100_0000_01b3) ^ u64::from(*byte)
    })
}

fn main() {
    let (scenario, repetitions) = memory::arguments("stitch-reference-vertical");
    let name = scenario.strip_suffix("-4k").unwrap_or(&scenario);
    let (axis, reference) = match name {
        "stitch-reference-vertical" => (StitchAxis::Vertical, ReferenceMode::Viewport),
        "stitch-reference-horizontal" => (StitchAxis::Horizontal, ReferenceMode::Viewport),
        "stitch-fallback-vertical" => (StitchAxis::Vertical, ReferenceMode::CanvasWindow),
        "stitch-fallback-horizontal" => (StitchAxis::Horizontal, ReferenceMode::CanvasWindow),
        _ => panic!("unknown reference scenario: {scenario}"),
    };
    let fallback = reference == ReferenceMode::CanvasWindow;
    let (cross, extent) = if scenario.ends_with("-4k") {
        (3840, 2160)
    } else {
        (1024, 512)
    };
    let (width, height) = match axis {
        StitchAxis::Vertical => (cross, extent),
        StitchAxis::Horizontal => (extent, cross),
    };
    const CONTAINED_POSITIONS: [u32; 4] = [32, 64, 48, 80];
    assert!(axis.primary_extent(width, height) > 128);
    assert!(CONTAINED_POSITIONS.iter().all(|position| *position < 128));
    memory::phase(&scenario, "empty", width, height, 0);
    let mut stitcher = Stitcher::new(StitchOptions {
        axis,
        ..StitchOptions::default()
    })
    .unwrap();
    stitcher.push(texture(width, height, 0, axis, 0)).unwrap();
    let boundary = stitcher
        .push(texture(width, height, 128, axis, 0))
        .unwrap()
        .unwrap();
    assert_eq!(boundary.branch, StitchBranch::Append);
    assert_eq!(boundary.accepted_offset, Some(-128));
    let completed_dimensions = stitcher.image_dimensions().unwrap();
    let frames: Vec<_> = CONTAINED_POSITIONS
        .into_iter()
        .enumerate()
        .map(|(index, position)| {
            let exposure = if fallback && index % 2 == 0 { 16 } else { 0 };
            texture(width, height, position, axis, exposure)
        })
        .collect();
    // Establish contained motion before the measured three warm-up pushes.
    for (frame, position) in frames.iter().zip(CONTAINED_POSITIONS) {
        let decision = stitcher.push(frame.clone()).unwrap().unwrap();
        assert_eq!(decision.branch, StitchBranch::Contained);
        assert_eq!(decision.after.viewport_position, i64::from(position));
        assert_eq!(stitcher.image_dimensions(), Some(completed_dimensions));
    }
    let expected_output = stitcher.image().unwrap();
    let output_checksum = full_checksum(expected_output.pixels())
        .wrapping_add(memory::checksum(expected_output.pixels()));
    let canvas_dimensions = stitcher.image_dimensions().unwrap();
    let viewport_bytes = width as usize * height as usize * 4;
    // Fixtures, previous raw input, canvas and independent validation
    // output. Scratch storage is measured by the allocator and RSS counters.
    let logical_bytes = viewport_bytes * (frames.len() + 1) + expected_output.pixels().len() * 2;
    memory::phase(&scenario, "setup", width, height, logical_bytes);
    let mut scopes = Vec::with_capacity(repetitions + 3);
    let mut next = 0;
    memory::measure(&scenario, width, height, repetitions, logical_bytes, || {
        perf::reset();
        let decision = stitcher
            .push(frames[next % frames.len()].clone())
            .unwrap()
            .unwrap();
        next += 1;
        let recorded = perf::snapshot();
        assert_eq!(decision.branch, StitchBranch::Contained);
        assert_eq!(decision.reference_mode, reference);
        assert_eq!(
            decision.after.viewport_position,
            i64::from(CONTAINED_POSITIONS[(next - 1) % frames.len()])
        );
        assert_eq!(recorded.calls[perf::Stage::CanvasComposition as usize], 0);
        assert_eq!(
            recorded.calls[perf::Stage::ReferencePreparation as usize],
            u64::from(fallback)
        );
        let diagnostics = decision.motion_diagnostics.as_ref().unwrap();
        let checksum = output_checksum
            ^ u64::from(decision.accepted_offset.unwrap() as u32)
            ^ (u64::from(diagnostics.reference_keypoints) << 16)
            ^ (u64::from(diagnostics.incoming_keypoints) << 32)
            ^ (u64::from(diagnostics.mutual_matches) << 48);
        scopes.push((recorded, checksum));
        checksum
    });
    // Emit the calling-thread snapshot captured after each complete production push.
    // The preparation suffix retains the identity used by the original campaign.
    // Other scopes are inclusive and can overlap (for example PushTotal contains
    // the whole estimator); parallel work is timed around its join in production.
    // Skip the same three warm-up operations as the total-latency helper.
    for (iteration, (recorded, checksum)) in scopes.into_iter().skip(3).enumerate() {
        for (stage, label) in [
            (perf::Stage::FrameFreeze, "frame-freeze"),
            (perf::Stage::DuplicateCheck, "duplicate-check"),
            (perf::Stage::ReferencePreparation, "preparation"),
            (perf::Stage::Grayscale, "grayscale"),
            (perf::Stage::SimilarityMaps, "similarity-maps"),
            (perf::Stage::FeatureExtraction, "feature-extraction"),
            (perf::Stage::DescriptorMatching, "descriptor-matching"),
            (perf::Stage::CandidateScoring, "candidate-scoring"),
            (perf::Stage::Refinement, "refinement"),
            (perf::Stage::CanvasComposition, "canvas-composition"),
            (perf::Stage::PixelRegistration, "pixel-registration"),
            (perf::Stage::PreviewScaling, "preview-scaling"),
            (perf::Stage::PushTotal, "push-total"),
            (perf::Stage::Initialization, "initialization"),
        ] {
            let elapsed_ns = recorded.elapsed_ns[stage as usize];
            let scope_calls = recorded.calls[stage as usize];
            if scope_calls != 0 {
                println!(
                    "{{\"record\":\"sample\",\"scenario\":\"{scenario}-{label}\",\"stage\":\"{label}\",\"scope_calls\":{scope_calls},\"width\":{width},\"height\":{height},\"iteration\":{iteration},\"elapsed_ns\":{elapsed_ns},\"checksum\":{checksum},\"logical_bytes\":{logical_bytes}}}"
                );
            }
        }
    }
    assert_eq!(stitcher.image_dimensions(), Some(canvas_dimensions));
    assert_eq!(stitcher.image().unwrap(), expected_output);
    drop(expected_output);
    drop(frames);
    if scenario.ends_with("-4k") {
        // With fixture and validation owners released, isolate the active
        // session's residency, including any retained comparison viewport.
        let canvas_bytes = canvas_dimensions.0 as usize * canvas_dimensions.1 as usize * 4;
        memory::phase(
            &scenario,
            "session",
            width,
            height,
            viewport_bytes + canvas_bytes,
        );
    }
    drop(stitcher);
    memory::phase(&scenario, "drop", width, height, 0);
}
