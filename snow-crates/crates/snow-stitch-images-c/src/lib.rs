use std::cell::RefCell;
use std::ffi::{CString, c_char, c_void};
use std::mem::size_of;
use std::ptr;
use std::slice;
use std::sync::Arc;

use snow_stitch_images::{
    Frame, MotionDiagnostics, MotionEvidence, MotionStage, PixelFormat, StitchAxis, StitchBranch,
    StitchDecision, StitchError, StitchOptions, Stitcher, TiledCanvasSnapshot,
};

mod execution;

#[cfg(feature = "perf-instrumentation")]
#[unsafe(no_mangle)]
pub extern "C" fn snow_stitch_perf_reset_thread() {
    snow_stitch_images::perf::reset();
}

#[cfg(feature = "perf-instrumentation")]
#[unsafe(no_mangle)]
/// # Safety
/// `output` must be null or point to writable storage of `output_size` bytes.
pub unsafe extern "C" fn snow_stitch_perf_read_thread(
    output: *mut snow_stitch_images::perf::Snapshot,
    output_size: usize,
) -> u8 {
    if output.is_null() || output_size != size_of::<snow_stitch_images::perf::Snapshot>() {
        return 0;
    }
    unsafe { output.write(snow_stitch_images::perf::snapshot()) };
    1
}

#[cfg(all(test, feature = "perf-instrumentation"))]
mod perf_ffi_tests {
    use super::*;
    use snow_stitch_images::perf::{Scope, Snapshot, Stage};

    #[test]
    fn snapshot_checks_size_and_preserves_counters() {
        snow_stitch_perf_reset_thread();
        Scope::new(Stage::FrameFreeze).finish();
        let mut output = Snapshot::default();
        assert_eq!(
            unsafe { snow_stitch_perf_read_thread(ptr::null_mut(), size_of::<Snapshot>()) },
            0
        );
        assert_eq!(unsafe { snow_stitch_perf_read_thread(&mut output, 1) }, 0);
        assert_eq!(output, Snapshot::default());
        assert_eq!(
            unsafe { snow_stitch_perf_read_thread(&mut output, size_of::<Snapshot>()) },
            1
        );
        assert_eq!(output.calls[Stage::FrameFreeze as usize], 1);
        assert_eq!(output, snow_stitch_images::perf::snapshot());
    }
}
const DEFAULT_MAX_OUTPUT_PIXELS: u64 = 3_840 * 2_160 * 512;

struct ExternalRgbaPixels {
    bytes: *const u8,
    length: usize,
    context: *mut c_void,
    release: unsafe extern "C" fn(*mut c_void),
}

// The external-frame ABI requires immutable pixels and a release callback that
// may run on any thread. No mutable slice is ever exposed for this storage.
unsafe impl Send for ExternalRgbaPixels {}
unsafe impl Sync for ExternalRgbaPixels {}

impl AsRef<[u8]> for ExternalRgbaPixels {
    fn as_ref(&self) -> &[u8] {
        // Construction validates the slice; the owner's callback keeps it live.
        unsafe { slice::from_raw_parts(self.bytes, self.length) }
    }
}

impl Drop for ExternalRgbaPixels {
    fn drop(&mut self) {
        unsafe { (self.release)(self.context) };
    }
}

#[derive(Clone)]
struct RgbaImage {
    frame: Frame,
}

impl RgbaImage {
    fn width(&self) -> u32 {
        self.frame.width()
    }

    fn height(&self) -> u32 {
        self.frame.height()
    }

    fn as_rgba_bytes(&self) -> &[u8] {
        self.frame.pixels()
    }
}

#[derive(Clone)]
struct StitchImageSnapshot {
    canvas: TiledCanvasSnapshot,
}

impl StitchImageSnapshot {
    fn width(&self) -> u32 {
        self.canvas.width()
    }

    fn height(&self) -> u32 {
        self.canvas.height()
    }

    fn rgba_len(&self) -> Result<usize, StitchError> {
        self.width()
            .checked_mul(self.height())
            .and_then(|pixels| pixels.checked_mul(4))
            .and_then(|length| usize::try_from(length).ok())
            .ok_or(StitchError::Arithmetic {
                operation: "calculating snapshot RGBA length",
            })
    }

    fn materialize(&self) -> Result<RgbaImage, StitchError> {
        Ok(RgbaImage {
            frame: self.canvas.materialize()?,
        })
    }
}

struct StitchSession {
    axis: StitchAxis,
    stitcher: Stitcher,
    execution: execution::Execution,
}

impl StitchSession {
    fn new(config: &SnowStitchConfig) -> Result<Self, StitchError> {
        let axis = match config.axis {
            value if value == SnowStitchAxis::Vertical as u32 => StitchAxis::Vertical,
            value if value == SnowStitchAxis::Horizontal as u32 => StitchAxis::Horizontal,
            value => {
                return Err(StitchError::InvalidOptions {
                    message: format!("unknown SnowStitchAxis value {value}"),
                });
            }
        };
        if config.max_output_pixels == 0 {
            return Err(StitchError::InvalidOptions {
                message: "output pixel limit must be greater than zero".to_owned(),
            });
        }
        Ok(Self {
            stitcher: Stitcher::new_with_pixel_limit(
                StitchOptions {
                    axis,
                    ..StitchOptions::default()
                },
                config.max_output_pixels,
            )?,
            axis,
            execution: execution::Execution::default(),
        })
    }

    fn reset(&mut self) {
        self.stitcher.reset();
    }

    fn push_frame(&mut self, frame: Frame) -> Result<(SnowStitchFrameOutcome, u32), StitchError> {
        let initial = self.stitcher.input_count() == 0;
        // The seed frame only initializes the canvas. Start workers when
        // motion estimation can first use them.
        let decision = if initial {
            self.stitcher.push(frame)?
        } else {
            self.execution.install(|| self.stitcher.push(frame))??
        };
        let (width, height) = self
            .stitcher
            .image_dimensions()
            .expect("a successful push initializes the stitcher");
        let Some(decision) = decision else {
            let extent = self.axis.primary_extent(width, height);
            let outcome = SnowStitchFrameOutcome {
                event: SnowStitchFrameEvent::Initial,
                unmatched_reason: SnowStitchUnmatchedReason::None,
                metrics: SnowStitchMatchMetrics::default(),
                added_rows: extent,
                output_width: width,
                output_height: height,
                delta_top: 0,
                delta_rows: extent,
            };
            return Ok((outcome, 0));
        };
        let viewport_start = u32::try_from(decision.after.viewport_position).map_err(|_| {
            StitchError::Arithmetic {
                operation: "converting committed viewport position",
            }
        })?;
        Ok((
            frame_outcome(&decision, width, height, self.axis),
            viewport_start,
        ))
    }

    fn snapshot(&self, start: u32, end: u32) -> Result<StitchImageSnapshot, StitchError> {
        Ok(StitchImageSnapshot {
            canvas: self.stitcher.snapshot_axis(start, end)?,
        })
    }

    fn materialize_axis(&self, start: u32, end: u32) -> Result<RgbaImage, StitchError> {
        Ok(RgbaImage {
            frame: self.stitcher.materialize_axis(start, end)?,
        })
    }

    fn render_scaled_axis(
        &self,
        start: u32,
        span: u32,
        width: u32,
        height: u32,
    ) -> Result<RgbaImage, StitchError> {
        Ok(RgbaImage {
            frame: self
                .stitcher
                .render_scaled_axis(start, span, width, height)?,
        })
    }
}

fn frame_outcome(
    event: &StitchDecision,
    width: u32,
    height: u32,
    axis: StitchAxis,
) -> SnowStitchFrameOutcome {
    let frame_event = match (axis, event.branch) {
        (StitchAxis::Vertical, StitchBranch::Append) => SnowStitchFrameEvent::ExtendedBottom,
        (StitchAxis::Vertical, StitchBranch::Prepend) => SnowStitchFrameEvent::ExtendedTop,
        (StitchAxis::Horizontal, StitchBranch::Append) => SnowStitchFrameEvent::ExtendedRight,
        (StitchAxis::Horizontal, StitchBranch::Prepend) => SnowStitchFrameEvent::ExtendedLeft,
        (_, StitchBranch::Contained) => SnowStitchFrameEvent::Covered,
        (_, StitchBranch::Skip) => SnowStitchFrameEvent::Duplicate,
        (_, StitchBranch::NoMovement) => SnowStitchFrameEvent::Unmatched,
    };
    let unmatched_reason = if event.branch == StitchBranch::NoMovement {
        unmatched_reason(event.motion_diagnostics.as_ref())
    } else {
        SnowStitchUnmatchedReason::None
    };
    let metrics = event
        .motion_diagnostics
        .as_ref()
        .map(|diagnostics| match_metrics(event.confidence, diagnostics))
        .unwrap_or_default();
    let band = event.canvas_band_height.unwrap_or(0);
    let delta_start = match event.branch {
        StitchBranch::Append => event
            .before
            .canvas_height
            .saturating_sub(band.saturating_sub(event.growth)),
        StitchBranch::Prepend => 0,
        StitchBranch::Contained | StitchBranch::Skip | StitchBranch::NoMovement => 0,
    };
    SnowStitchFrameOutcome {
        event: frame_event,
        unmatched_reason,
        metrics,
        added_rows: event.growth,
        output_width: width,
        output_height: height,
        delta_top: delta_start,
        delta_rows: band,
    }
}

fn unmatched_reason(diagnostics: Option<&MotionDiagnostics>) -> SnowStitchUnmatchedReason {
    match diagnostics.map(|diagnostics| diagnostics.stage) {
        Some(MotionStage::InputTooSmall | MotionStage::NoFeatureMatches) => {
            SnowStitchUnmatchedReason::LowInformation
        }
        Some(MotionStage::LowConfidence) => SnowStitchUnmatchedReason::Ambiguous,
        Some(
            MotionStage::SceneCut
            | MotionStage::SelectedNoMotion
            | MotionStage::IdenticalInterior
            | MotionStage::FastMatch
            | MotionStage::Registered
            | MotionStage::Selected,
        )
        | None => SnowStitchUnmatchedReason::VerificationFailed,
    }
}

fn match_metrics(
    confidence: Option<f32>,
    diagnostics: &MotionDiagnostics,
) -> SnowStitchMatchMetrics {
    let mut metrics = SnowStitchMatchMetrics {
        score: confidence.unwrap_or_default(),
        reference_count: 1,
        ..Default::default()
    };
    match &diagnostics.evidence {
        MotionEvidence::Verified(overlap) => metrics.content_coverage = overlap.spatial_coverage(),
        MotionEvidence::Features(scored) => {
            if let Some(selected) = scored.first() {
                metrics.content_coverage = selected.spatial_coverage;
                metrics.inlier_ratio = selected.weighted_inlier_share;
                metrics.feature_support = selected.raw_inliers;
            }
            // Refinement can move a lower-scoring candidate to the front.
            let mut highest = 0.0_f32;
            for candidate in scored {
                metrics.second_score = metrics.second_score.max(highest.min(candidate.score));
                highest = highest.max(candidate.score);
            }
        }
        MotionEvidence::Ambiguous(_) | MotionEvidence::None => {}
    }
    metrics
}

pub struct SnowStitchSessionImpl {
    session: StitchSession,
}

pub struct SnowStitchSnapshotImpl {
    snapshot: StitchImageSnapshot,
}

pub struct SnowStitchOwnedImageImpl {
    image: RgbaImage,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub enum SnowStitchFrameEvent {
    Initial = 0,
    ExtendedTop = 1,
    ExtendedBottom = 2,
    Covered = 3,
    Duplicate = 4,
    Unmatched = 5,
    ExtendedLeft = 6,
    ExtendedRight = 7,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub enum SnowStitchAxis {
    Vertical = 0,
    Horizontal = 1,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub enum SnowStitchUnmatchedReason {
    None = 0,
    LowInformation = 2,
    Ambiguous = 3,
    VerificationFailed = 5,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct SnowStitchConfig {
    struct_size: u32,
    axis: u32,
    max_output_pixels: u64,
}

impl Default for SnowStitchConfig {
    fn default() -> Self {
        Self {
            struct_size: size_of::<Self>() as u32,
            axis: SnowStitchAxis::Vertical as u32,
            max_output_pixels: DEFAULT_MAX_OUTPUT_PIXELS,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct SnowStitchMatchMetrics {
    score: f32,
    second_score: f32,
    content_coverage: f32,
    inlier_ratio: f32,
    feature_support: u32,
    reference_count: u32,
}

#[repr(C)]
pub struct SnowStitchImageInfo {
    width: u32,
    height: u32,
    stride_bytes: u32,
    rgba_bytes: *const u8,
    rgba_len: usize,
}

#[repr(C)]
pub struct SnowStitchFrameOutcome {
    event: SnowStitchFrameEvent,
    unmatched_reason: SnowStitchUnmatchedReason,
    metrics: SnowStitchMatchMetrics,
    added_rows: u32,
    output_width: u32,
    output_height: u32,
    delta_top: u32,
    delta_rows: u32,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(C)]
pub enum SnowStitchErrorKind {
    Other = 0,
    OutputTooLarge = 1,
}

thread_local! {
    static LAST_ERROR: RefCell<(CString, SnowStitchErrorKind)> =
        RefCell::new((CString::default(), SnowStitchErrorKind::Other));
}

fn sanitize_cstring(value: impl AsRef<str>) -> CString {
    let bytes = value
        .as_ref()
        .as_bytes()
        .iter()
        .copied()
        .filter(|byte| *byte != 0)
        .collect::<Vec<_>>();
    CString::new(bytes).expect("interior NUL bytes were removed")
}

fn set_last_error(error: impl ToString) {
    set_last_error_with_kind(error, SnowStitchErrorKind::Other);
}

fn set_last_error_with_kind(error: impl ToString, kind: SnowStitchErrorKind) {
    LAST_ERROR.with(|slot| *slot.borrow_mut() = (sanitize_cstring(error.to_string()), kind));
}

fn set_last_push_error(error: StitchError) {
    let kind = match error {
        StitchError::OutputTooLarge { .. } => SnowStitchErrorKind::OutputTooLarge,
        _ => SnowStitchErrorKind::Other,
    };
    set_last_error_with_kind(error, kind);
}

fn clear_last_error() {
    LAST_ERROR.with(|slot| *slot.borrow_mut() = (CString::default(), SnowStitchErrorKind::Other));
}

#[unsafe(no_mangle)]
/// # Safety
/// `out_config` must point to writable storage for one
/// `SnowStitchConfig`.
pub unsafe extern "C" fn snow_stitch_config_default(out_config: *mut SnowStitchConfig) -> u8 {
    if out_config.is_null() {
        set_last_error("stitch config is null");
        return 0;
    }
    unsafe { *out_config = SnowStitchConfig::default() };
    clear_last_error();
    1
}

#[unsafe(no_mangle)]
/// # Safety
/// `config` must be null or start with a readable size field. A matching size
/// requires an initialized `SnowStitchConfig` for the duration of the call.
pub unsafe extern "C" fn snow_stitch_session_create(
    config: *const SnowStitchConfig,
) -> *mut SnowStitchSessionImpl {
    if config.is_null()
        || unsafe { config.cast::<u32>().read() } != size_of::<SnowStitchConfig>() as u32
    {
        set_last_error("missing or incorrectly sized stitch config");
        return ptr::null_mut();
    }
    match StitchSession::new(unsafe { &*config }) {
        Ok(session) => {
            clear_last_error();
            Box::into_raw(Box::new(SnowStitchSessionImpl { session }))
        }
        Err(error) => {
            set_last_error(error);
            ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `session` must be null or a live session handle that has not already been
/// destroyed.
pub unsafe extern "C" fn snow_stitch_session_destroy(session: *mut SnowStitchSessionImpl) {
    if !session.is_null() {
        drop(unsafe { Box::from_raw(session) });
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `session` must point to a live, exclusively accessed session.
pub unsafe extern "C" fn snow_stitch_session_reset(session: *mut SnowStitchSessionImpl) -> u8 {
    let Some(session) = (unsafe { session.as_mut() }) else {
        set_last_error("stitch session is null");
        return 0;
    };
    session.session.reset();
    clear_last_error();
    1
}

#[unsafe(no_mangle)]
/// # Safety
/// `session` must be live and exclusively accessed, and `out_outcome` writable
/// when non-null. `rgba_bytes` must describe `rgba_len` initialized, immutable
/// bytes that remain valid until `release(context)` runs. The callback must be
/// callable on any thread. A non-null callback transfers the context even when
/// validation or stitching fails, and is called exactly once after the last lease.
/// When non-null, `out_viewport_start` must be writable and disjoint from `out_outcome`.
pub unsafe extern "C" fn snow_stitch_session_push_external_rgba_with_viewport(
    session: *mut SnowStitchSessionImpl,
    width: u32,
    height: u32,
    rgba_bytes: *const u8,
    rgba_len: usize,
    release: Option<unsafe extern "C" fn(*mut c_void)>,
    context: *mut c_void,
    out_outcome: *mut SnowStitchFrameOutcome,
    out_viewport_start: *mut u32,
) -> u8 {
    let Some(release) = release else {
        set_last_error("external frame release callback is null");
        return 0;
    };
    let preparation =
        snow_stitch_images::perf::Scope::new(snow_stitch_images::perf::Stage::FrameFreeze);
    let pixels = Arc::new(ExternalRgbaPixels {
        bytes: rgba_bytes,
        length: rgba_len,
        context,
        release,
    });
    let expected = (width as usize)
        .checked_mul(height as usize)
        .and_then(|pixels| pixels.checked_mul(4));
    if rgba_bytes.is_null()
        || rgba_len == 0
        || rgba_len > isize::MAX as usize
        || expected != Some(rgba_len)
        || out_outcome.is_null()
    {
        set_last_error("external frame requires packed RGBA pixels and a writable outcome");
        return 0;
    }
    let Some(session) = (unsafe { session.as_mut() }) else {
        set_last_error("stitch session is null");
        return 0;
    };
    let frame = Frame::from_shared_buffer(width, height, PixelFormat::Rgba8, pixels);
    preparation.finish();
    match frame.and_then(|frame| session.session.push_frame(frame)) {
        Ok((outcome, viewport_start)) => {
            unsafe {
                *out_outcome = outcome;
                if !out_viewport_start.is_null() {
                    *out_viewport_start = viewport_start;
                }
            }
            clear_last_error();
            1
        }
        Err(error) => {
            set_last_push_error(error);
            0
        }
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `session` must remain live and unmodified during the call.
pub unsafe extern "C" fn snow_stitch_session_materialize_axis(
    session: *const SnowStitchSessionImpl,
    start: u32,
    end: u32,
) -> *mut SnowStitchOwnedImageImpl {
    let Some(session) = (unsafe { session.as_ref() }) else {
        set_last_error("stitch session is null");
        return ptr::null_mut();
    };
    owned_image(session.session.materialize_axis(start, end))
}

#[unsafe(no_mangle)]
/// # Safety
/// `session` must remain live and unmodified during the call.
pub unsafe extern "C" fn snow_stitch_session_render_scaled_axis(
    session: *const SnowStitchSessionImpl,
    start: u32,
    span: u32,
    width: u32,
    height: u32,
) -> *mut SnowStitchOwnedImageImpl {
    let Some(session) = (unsafe { session.as_ref() }) else {
        set_last_error("stitch session is null");
        return ptr::null_mut();
    };
    owned_image(
        session
            .session
            .render_scaled_axis(start, span, width, height),
    )
}

#[unsafe(no_mangle)]
/// # Safety
/// `session` must remain live and unmodified for the duration of the call.
pub unsafe extern "C" fn snow_stitch_session_snapshot_axis(
    session: *const SnowStitchSessionImpl,
    start: u32,
    end: u32,
) -> *mut SnowStitchSnapshotImpl {
    let Some(session) = (unsafe { session.as_ref() }) else {
        set_last_error("stitch session is null");
        return ptr::null_mut();
    };
    match session.session.snapshot(start, end) {
        Ok(snapshot) => {
            clear_last_error();
            Box::into_raw(Box::new(SnowStitchSnapshotImpl { snapshot }))
        }
        Err(error) => {
            set_last_error(error);
            ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `snapshot` must be null or a live snapshot handle that has not already been
/// destroyed.
pub unsafe extern "C" fn snow_stitch_snapshot_destroy(snapshot: *mut SnowStitchSnapshotImpl) {
    if !snapshot.is_null() {
        drop(unsafe { Box::from_raw(snapshot) });
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `snapshot` must remain live during the call and `out_info` must point to
/// writable storage for one `SnowStitchImageInfo`.
pub unsafe extern "C" fn snow_stitch_snapshot_info(
    snapshot: *const SnowStitchSnapshotImpl,
    out_info: *mut SnowStitchImageInfo,
) -> u8 {
    if out_info.is_null() {
        set_last_error("snapshot image info is null");
        return 0;
    }
    let Some(snapshot) = (unsafe { snapshot.as_ref() }) else {
        set_last_error("stitch snapshot is null");
        return 0;
    };
    unsafe {
        *out_info = SnowStitchImageInfo {
            width: snapshot.snapshot.width(),
            height: snapshot.snapshot.height(),
            stride_bytes: snapshot.snapshot.width() * 4,
            rgba_bytes: ptr::null(),
            rgba_len: snapshot.snapshot.rgba_len().unwrap_or(0),
        };
    }
    clear_last_error();
    1
}

#[unsafe(no_mangle)]
/// # Safety
/// `snapshot` must remain live and unmodified during the call. `destination`
/// must be writable for `destination_len` bytes.
pub unsafe extern "C" fn snow_stitch_snapshot_copy_rows(
    snapshot: *const SnowStitchSnapshotImpl,
    top: u32,
    rows: u32,
    destination_stride: usize,
    destination: *mut u8,
    destination_len: usize,
) -> u8 {
    if destination.is_null() {
        set_last_error("snapshot row destination is null");
        return 0;
    }
    let Some(snapshot) = (unsafe { snapshot.as_ref() }) else {
        set_last_error("stitch snapshot is null");
        return 0;
    };
    let bytes = unsafe { slice::from_raw_parts_mut(destination, destination_len) };
    match snapshot
        .snapshot
        .canvas
        .copy_rows_strided(top, rows, destination_stride, bytes)
    {
        Ok(()) => {
            clear_last_error();
            1
        }
        Err(error) => {
            set_last_error(error);
            0
        }
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `snapshot` must remain live during the call. `out_opaque` must point to
/// writable storage for one byte.
pub unsafe extern "C" fn snow_stitch_snapshot_rows_opaque(
    snapshot: *const SnowStitchSnapshotImpl,
    top: u32,
    rows: u32,
    out_opaque: *mut u8,
) -> u8 {
    if out_opaque.is_null() {
        set_last_error("snapshot opacity output is null");
        return 0;
    }
    let Some(snapshot) = (unsafe { snapshot.as_ref() }) else {
        set_last_error("stitch snapshot is null");
        return 0;
    };
    match snapshot.snapshot.canvas.rows_are_opaque(top, rows) {
        Ok(opaque) => {
            unsafe { *out_opaque = u8::from(opaque) };
            clear_last_error();
            1
        }
        Err(error) => {
            set_last_error(error);
            0
        }
    }
}

fn owned_image(image: Result<RgbaImage, impl ToString>) -> *mut SnowStitchOwnedImageImpl {
    match image {
        Ok(image) => {
            clear_last_error();
            Box::into_raw(Box::new(SnowStitchOwnedImageImpl { image }))
        }
        Err(error) => {
            set_last_error(error);
            ptr::null_mut()
        }
    }
}

#[unsafe(no_mangle)]
/// # Safety
/// `snapshot` must remain live and unmodified for the duration of the call.
pub unsafe extern "C" fn snow_stitch_snapshot_materialize(
    snapshot: *const SnowStitchSnapshotImpl,
) -> *mut SnowStitchOwnedImageImpl {
    let Some(snapshot) = (unsafe { snapshot.as_ref() }) else {
        set_last_error("stitch snapshot is null");
        return ptr::null_mut();
    };
    owned_image(snapshot.snapshot.materialize())
}

#[unsafe(no_mangle)]
/// # Safety
/// `image` must remain live during the call and `out_info` must point to
/// writable storage for one `SnowStitchImageInfo`.
pub unsafe extern "C" fn snow_stitch_owned_image_info(
    image: *const SnowStitchOwnedImageImpl,
    out_info: *mut SnowStitchImageInfo,
) -> u8 {
    if out_info.is_null() {
        set_last_error("owned image info is null");
        return 0;
    }
    let Some(image) = (unsafe { image.as_ref() }) else {
        set_last_error("owned image is null");
        return 0;
    };
    let bytes = image.image.as_rgba_bytes();
    unsafe {
        *out_info = SnowStitchImageInfo {
            width: image.image.width(),
            height: image.image.height(),
            stride_bytes: image.image.width() * 4,
            rgba_bytes: bytes.as_ptr(),
            rgba_len: bytes.len(),
        };
    }
    clear_last_error();
    1
}

#[unsafe(no_mangle)]
/// # Safety
/// `image` must be null or a live owned-image handle that has not already been
/// destroyed.
pub unsafe extern "C" fn snow_stitch_owned_image_destroy(image: *mut SnowStitchOwnedImageImpl) {
    if !image.is_null() {
        drop(unsafe { Box::from_raw(image) });
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_stitch_last_error_message() -> *const c_char {
    LAST_ERROR.with(|slot| slot.borrow().0.as_ptr())
}

#[unsafe(no_mangle)]
pub extern "C" fn snow_stitch_last_error_kind() -> SnowStitchErrorKind {
    LAST_ERROR.with(|slot| slot.borrow().1)
}

#[cfg(test)]
fn push_test_frame(session: *mut SnowStitchSessionImpl) -> SnowStitchFrameOutcome {
    static PIXELS: [u8; 100] = [0x7f; 100];
    unsafe extern "C" fn release_static_pixels(_: *mut c_void) {}
    let mut outcome = std::mem::MaybeUninit::uninit();
    let mut viewport = u32::MAX;
    assert_eq!(
        unsafe {
            snow_stitch_session_push_external_rgba_with_viewport(
                session,
                5,
                5,
                PIXELS.as_ptr(),
                PIXELS.len(),
                Some(release_static_pixels),
                ptr::null_mut(),
                outcome.as_mut_ptr(),
                &mut viewport,
            )
        },
        1
    );
    assert_eq!(viewport, 0);
    unsafe { outcome.assume_init() }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::{AtomicUsize, Ordering};

    #[test]
    fn indistinguishable_rows_report_ambiguous_without_changing_the_viewport() {
        let frame = |scroll: u32| {
            let pixels = (0..256_u32)
                .flat_map(|y| {
                    (0..256_u32).flat_map(move |x| {
                        let row = ((y + scroll) % 192).wrapping_mul(0x9e37_79b9);
                        [(row >> 24) as u8, (row >> 16) as u8, x as u8, 255]
                    })
                })
                .collect();
            Frame::new(256, 256, PixelFormat::Rgba8, pixels).unwrap()
        };
        let mut session = StitchSession::new(&SnowStitchConfig::default()).unwrap();
        session.push_frame(frame(0)).unwrap();
        // Both -81 and +111 have a complete visible overlap.
        let (outcome, viewport) = session.push_frame(frame(81)).unwrap();
        assert!(matches!(outcome.event, SnowStitchFrameEvent::Unmatched));
        assert!(matches!(
            outcome.unmatched_reason,
            SnowStitchUnmatchedReason::Ambiguous
        ));
        assert_eq!(
            (viewport, outcome.added_rows, outcome.delta_rows),
            (0, 0, 0)
        );
        assert_eq!((outcome.output_width, outcome.output_height), (256, 256));
    }

    #[test]
    fn preview_delta_includes_the_entire_repaint_next_to_fixed_controls() {
        for (axis, width, height) in [
            (SnowStitchAxis::Vertical, 256_u32, 512_u32),
            (SnowStitchAxis::Horizontal, 512, 256),
        ] {
            let frame = |position| {
                let mut pixels = Vec::new();
                for y in 0..height {
                    for x in 0..width {
                        let (cross, along) = match axis {
                            SnowStitchAxis::Vertical => (x, y),
                            SnowStitchAxis::Horizontal => (y, x),
                        };
                        let row: u32 = if along < 200 { along } else { along + position };
                        let hash = row.wrapping_mul(0x27d4_eb2d) ^ cross.wrapping_mul(0x85eb_ca6b);
                        pixels.extend_from_slice(&[
                            (hash >> 24) as u8,
                            (hash >> 16) as u8,
                            cross as u8,
                            255,
                        ]);
                    }
                }
                Frame::new(width, height, PixelFormat::Rgba8, pixels).unwrap()
            };
            for (first, second, start, band) in [(0, 192, 392, 312), (192, 0, 0, 392)] {
                let mut session = StitchSession::new(&SnowStitchConfig {
                    axis: axis as u32,
                    ..Default::default()
                })
                .unwrap();
                session.push_frame(frame(first)).unwrap();
                let (outcome, position) = session.push_frame(frame(second)).unwrap();
                assert_eq!(position, second);
                assert_eq!(outcome.added_rows, 192);
                assert_eq!((outcome.delta_top, outcome.delta_rows), (start, band));
            }
        }
    }

    #[test]
    fn exact_match_reports_motion_and_pixel_coverage_without_feature_counts() {
        let frame = |scroll: u32| {
            let pixels = (0..256_u32)
                .flat_map(|y| {
                    (0..256_u32).flat_map(move |x| {
                        let row = (y + scroll).wrapping_mul(0x9e37_79b9);
                        [(row >> 24) as u8, (row >> 16) as u8, x as u8, 255]
                    })
                })
                .collect();
            Frame::new(256, 256, PixelFormat::Rgba8, pixels).unwrap()
        };
        let mut session = StitchSession::new(&SnowStitchConfig::default()).unwrap();
        session.push_frame(frame(0)).unwrap();
        let (outcome, viewport) = session.push_frame(frame(81)).unwrap();
        assert!(matches!(
            outcome.event,
            SnowStitchFrameEvent::ExtendedBottom
        ));
        assert!(matches!(
            outcome.unmatched_reason,
            SnowStitchUnmatchedReason::None
        ));
        assert_eq!(
            (viewport, outcome.added_rows, outcome.output_height),
            (81, 81, 337)
        );
        assert_eq!(outcome.metrics.score, 1.0);
        assert!(outcome.metrics.content_coverage > 0.0);
        assert_eq!(outcome.metrics.feature_support, 0);
    }

    fn diagnostics(stage: MotionStage, evidence: MotionEvidence) -> MotionDiagnostics {
        MotionDiagnostics {
            stage,
            fast: Default::default(),
            reference_keypoints: 0,
            incoming_keypoints: 0,
            mutual_matches: 0,
            direct_similarity: 0.0,
            evidence,
        }
    }

    #[test]
    fn registration_reports_verified_coverage_without_feature_scores() {
        let overlap = snow_stitch_images::VerifiedOverlap {
            offset: -85,
            blocks: 32,
            alignment_error: 0.01,
            residual_gain: 0.95,
        };
        let mut d = diagnostics(MotionStage::Registered, MotionEvidence::Verified(overlap));
        d.mutual_matches = 87;
        let metrics = match_metrics(Some(0.9), &d);
        assert_eq!(metrics.score, 0.9);
        assert_eq!(metrics.content_coverage, 0.5);
        assert_eq!(metrics.feature_support, 0);
        assert_eq!(metrics.inlier_ratio, 0.0);
        assert_eq!(metrics.second_score, 0.0);
    }

    #[test]
    fn feature_metrics_follow_refinement_and_keep_the_second_highest_score() {
        let candidate = |offset, score, raw_inliers| snow_stitch_images::CandidateDiagnostics {
            offset,
            raw_inliers,
            inlier_tiles: 6,
            weighted_support: 5.0,
            weighted_inlier_share: 0.8,
            spatial_coverage: 0.5,
            alignment_error: 0.1,
            precise_alignment_error: None,
            residual_gain: 0.8,
            score,
        };
        let d = diagnostics(
            MotionStage::Selected,
            MotionEvidence::Features(vec![
                candidate(-85, 0.6, 12),
                candidate(-86, 0.9, 23),
                candidate(0, 0.7, 42),
            ]),
        );
        let metrics = match_metrics(Some(0.85), &d);
        assert_eq!(metrics.score, 0.85);
        assert_eq!(metrics.content_coverage, 0.5);
        assert_eq!(metrics.feature_support, 12);
        assert_eq!(metrics.inlier_ratio, 0.8);
        assert_eq!(metrics.second_score, 0.7);
    }

    #[test]
    fn scene_cuts_do_not_report_fixed_content_classification() {
        let diagnostics = diagnostics(MotionStage::SceneCut, MotionEvidence::None);
        assert!(matches!(
            unmatched_reason(Some(&diagnostics)),
            SnowStitchUnmatchedReason::VerificationFailed
        ));
        let metrics = match_metrics(Some(0.25), &diagnostics);
        assert_eq!(metrics.score, 0.25);
    }

    struct ExternalTestPixels {
        pixels: Vec<u8>,
        released: Arc<AtomicUsize>,
    }

    unsafe extern "C" fn release_test_pixels(context: *mut c_void) {
        let owner = unsafe { Box::from_raw(context.cast::<ExternalTestPixels>()) };
        owner.released.fetch_add(1, Ordering::SeqCst);
    }

    #[test]
    fn default_limits_allow_tall_and_wide_results_beyond_the_old_axis_limit() {
        for (axis, width, height) in [
            (SnowStitchAxis::Vertical, 5, 70_901),
            (SnowStitchAxis::Horizontal, 70_901, 5),
        ] {
            let config = SnowStitchConfig {
                axis: axis as u32,
                ..SnowStitchConfig::default()
            };
            assert_eq!(config.max_output_pixels, 4_246_732_800);
            let mut session = StitchSession::new(&config).unwrap();
            let frame = Frame::new(
                width,
                height,
                PixelFormat::Rgba8,
                vec![0x5a; (width * height * 4) as usize],
            );
            let (outcome, viewport_start) = session.push_frame(frame.unwrap()).unwrap();
            assert_eq!(viewport_start, 0);
            assert_eq!(outcome.output_width, width);
            assert_eq!(outcome.output_height, height);
        }
    }

    #[test]
    fn oversized_external_frame_reports_typed_error() {
        let config = SnowStitchConfig {
            max_output_pixels: 24,
            ..Default::default()
        };
        let session = unsafe { snow_stitch_session_create(&config) };
        let released = Arc::new(AtomicUsize::new(0));
        let (bytes, context) = external_test_pixels(&released);
        let mut outcome: SnowStitchFrameOutcome = unsafe { std::mem::zeroed() };
        let mut viewport = u32::MAX;
        assert_eq!(
            unsafe {
                snow_stitch_session_push_external_rgba_with_viewport(
                    session,
                    5,
                    5,
                    bytes,
                    100,
                    Some(release_test_pixels),
                    context,
                    &mut outcome,
                    &mut viewport,
                )
            },
            0
        );
        assert_eq!(
            snow_stitch_last_error_kind(),
            SnowStitchErrorKind::OutputTooLarge
        );
        assert_eq!(viewport, u32::MAX);
        assert_eq!(released.load(Ordering::SeqCst), 1);
        assert_eq!(unsafe { snow_stitch_session_reset(session) }, 1);
        assert_eq!(snow_stitch_last_error_kind(), SnowStitchErrorKind::Other);
        unsafe { snow_stitch_session_destroy(session) };
    }

    fn external_test_pixels(released: &Arc<AtomicUsize>) -> (*const u8, *mut c_void) {
        let owner = Box::new(ExternalTestPixels {
            pixels: vec![0x5a; 5 * 5 * 4],
            released: Arc::clone(released),
        });
        (owner.pixels.as_ptr(), Box::into_raw(owner).cast())
    }

    #[test]
    fn external_frame_retains_pixels_until_reset_and_snapshot_outlives_input() {
        for axis in [SnowStitchAxis::Vertical, SnowStitchAxis::Horizontal] {
            let config = SnowStitchConfig {
                axis: axis as u32,
                ..Default::default()
            };
            let session = unsafe { snow_stitch_session_create(&config) };
            let released = Arc::new(AtomicUsize::new(0));
            let (bytes, context) = external_test_pixels(&released);
            let mut viewport = u32::MAX;
            let mut outcome: SnowStitchFrameOutcome = unsafe { std::mem::zeroed() };
            assert_eq!(
                unsafe {
                    snow_stitch_session_push_external_rgba_with_viewport(
                        session,
                        5,
                        5,
                        bytes,
                        100,
                        Some(release_test_pixels),
                        context,
                        &mut outcome,
                        &mut viewport,
                    )
                },
                1
            );
            assert_eq!(released.load(Ordering::SeqCst), 0);
            assert_eq!(viewport, 0);
            // Initial reference and previous input share exactly the supplied allocation.
            let snapshot = unsafe { snow_stitch_session_snapshot_axis(session, 0, 5) };
            let (duplicate, duplicate_context) = external_test_pixels(&released);
            assert_eq!(
                unsafe {
                    snow_stitch_session_push_external_rgba_with_viewport(
                        session,
                        5,
                        5,
                        duplicate,
                        100,
                        Some(release_test_pixels),
                        duplicate_context,
                        &mut outcome,
                        ptr::null_mut(),
                    )
                },
                1
            );
            assert_eq!(released.load(Ordering::SeqCst), 1);
            assert_eq!(unsafe { snow_stitch_session_reset(session) }, 1);
            assert_eq!(released.load(Ordering::SeqCst), 2);
            unsafe { snow_stitch_session_destroy(session) };
            let image = unsafe { snow_stitch_snapshot_materialize(snapshot) };
            assert!(!image.is_null());
            assert!(
                unsafe { &*image }
                    .image
                    .frame
                    .pixels()
                    .iter()
                    .all(|&pixel| pixel == 0x5a)
            );
            unsafe {
                snow_stitch_owned_image_destroy(image);
                snow_stitch_snapshot_destroy(snapshot);
            }
        }
    }

    #[test]
    fn external_frame_failure_releases_context_exactly_once() {
        let config = SnowStitchConfig::default();
        let session = unsafe { snow_stitch_session_create(&config) };
        let released = Arc::new(AtomicUsize::new(0));
        for case in 0..6 {
            let (bytes, context) = external_test_pixels(&released);
            let mut outcome: SnowStitchFrameOutcome = unsafe { std::mem::zeroed() };
            let status = unsafe {
                snow_stitch_session_push_external_rgba_with_viewport(
                    if case == 0 { ptr::null_mut() } else { session },
                    if case == 1 {
                        4
                    } else if case == 5 {
                        u32::MAX
                    } else {
                        5
                    },
                    if case == 1 {
                        4
                    } else if case == 5 {
                        u32::MAX
                    } else {
                        5
                    },
                    if case == 2 { ptr::null() } else { bytes },
                    if case == 1 {
                        64
                    } else if case == 3 {
                        99
                    } else {
                        100
                    },
                    Some(release_test_pixels),
                    context,
                    if case == 4 {
                        ptr::null_mut()
                    } else {
                        &mut outcome
                    },
                    ptr::null_mut(),
                )
            };
            assert_eq!(status, 0);
            assert_eq!(released.load(Ordering::SeqCst), case + 1);
        }
        unsafe { snow_stitch_session_destroy(session) };
    }

    #[test]
    fn config_rejects_wrong_sizes_before_reading_fields_and_rejects_zero_limit() {
        assert!(unsafe { snow_stitch_session_create(ptr::null()) }.is_null());
        let size = size_of::<SnowStitchConfig>() as u32;
        for bad_size in [4, size - 1, size + 1] {
            assert!(unsafe { snow_stitch_session_create((&raw const bad_size).cast()) }.is_null());
        }
        let config = SnowStitchConfig {
            max_output_pixels: 0,
            ..Default::default()
        };
        assert!(unsafe { snow_stitch_session_create(&config) }.is_null());
    }

    #[test]
    fn config_defaults_vertical_and_rejects_unknown_axis() {
        let mut config = SnowStitchConfig::default();
        assert_eq!(config.axis, SnowStitchAxis::Vertical as u32);
        config.axis = 99;
        let session = unsafe { snow_stitch_session_create(&config) };
        assert!(session.is_null());
    }

    #[test]
    fn snapshot_rows_and_scaled_image_survive_session() {
        let config = SnowStitchConfig::default();
        let session = unsafe { snow_stitch_session_create(&config) };
        assert!(!session.is_null());
        push_test_frame(session);
        let snapshot = unsafe { snow_stitch_session_snapshot_axis(session, 0, 5) };
        assert!(!snapshot.is_null());
        let slice = unsafe { snow_stitch_session_snapshot_axis(session, 0, 1) };
        assert!(!slice.is_null());
        assert!(unsafe { snow_stitch_session_snapshot_axis(session, 1, 1) }.is_null());
        let scaled = unsafe { snow_stitch_session_render_scaled_axis(session, 0, 1, 1, 3) };
        unsafe { snow_stitch_session_destroy(session) };
        let mut opaque = 42;
        unsafe {
            assert_eq!(
                snow_stitch_snapshot_rows_opaque(ptr::null(), 0, 1, &mut opaque),
                0
            );
            assert_eq!(
                snow_stitch_snapshot_rows_opaque(slice, 0, 1, ptr::null_mut()),
                0
            );
            assert_eq!(
                snow_stitch_snapshot_rows_opaque(slice, 0, 2, &mut opaque),
                0
            );
            assert_eq!(opaque, 42);
            assert_eq!(
                snow_stitch_snapshot_rows_opaque(slice, 0, 1, &mut opaque),
                1
            );
            assert_eq!(opaque, 0);
        }
        let mut copied = [0_u8; 24];
        assert_eq!(
            unsafe {
                snow_stitch_snapshot_copy_rows(
                    slice,
                    0,
                    1,
                    copied.len(),
                    copied.as_mut_ptr(),
                    copied.len(),
                )
            },
            1
        );
        assert!(copied[..20].iter().all(|byte| *byte == 0x7f));
        assert!(copied[20..].iter().all(|byte| *byte == 0));
        let image = unsafe { snow_stitch_snapshot_materialize(snapshot) };
        assert!(!image.is_null());
        assert!(!scaled.is_null());
        let mut scaled_info = SnowStitchImageInfo {
            width: 0,
            height: 0,
            stride_bytes: 0,
            rgba_bytes: ptr::null(),
            rgba_len: 0,
        };
        assert_eq!(
            unsafe { snow_stitch_owned_image_info(scaled, &mut scaled_info) },
            1
        );
        assert_eq!((scaled_info.width, scaled_info.height), (1, 3));
        assert!(
            unsafe { slice::from_raw_parts(scaled_info.rgba_bytes, scaled_info.rgba_len) }
                .iter()
                .all(|byte| *byte == 0x7f)
        );
        unsafe {
            snow_stitch_owned_image_destroy(scaled);
            snow_stitch_owned_image_destroy(image);
            snow_stitch_snapshot_destroy(slice);
            snow_stitch_snapshot_destroy(snapshot);
        }
    }
}
