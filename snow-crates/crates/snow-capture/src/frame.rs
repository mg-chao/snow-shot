use snow_memory::RasterBuffer;
use std::sync::Arc;
use std::time::{Duration, Instant};

use crate::backend::CaptureBackendKind;

use crossbeam_channel as mpsc;

use crate::error::{CaptureError, CaptureResult};
#[cfg(feature = "stage-timing")]
use crate::timing::StageTiming;
use snow_core::event::{DeliveryLane, StreamEvent};
use snow_core::timestamp::{StreamTimestamp, TickFormat};
use snow_cursor::AttachedCursorSample;

/// Packed 8-bit pixel layout used by captured frames.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum CapturePixelFormat {
    /// Bytes are ordered red, green, blue, alpha.
    #[default]
    Rgba8,
    /// Bytes are ordered blue, green, red, alpha.
    Bgra8,
}

/// Color space / transfer function describing the frame's pixel data.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ColorSpace {
    /// Standard sRGB (BT.709 primaries, sRGB transfer function).
    /// This is the default for SDR captures and tonemapped HDR output.
    #[default]
    Srgb,
    /// Scene-referred linear light (BT.709 primaries, linear gamma).
    /// Produced when the DXGI backend captures an HDR surface without
    /// tonemapping.
    LinearSrgb,
    /// HDR10 / PQ (BT.2020 primaries, SMPTE ST 2084 transfer function).
    Hdr10Pq,
    /// Hybrid Log-Gamma (BT.2020 primaries, ARIB STD-B67).
    Hlg,
}

/// A rectangle describing a dirty (changed) region of the screen.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DirtyRect {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
}

/// Metadata attached to each captured frame for recording pipelines.
#[derive(Clone, Debug, Default)]
pub struct FrameMetadata {
    pub(crate) configuration_generation: u64,
    pub(crate) capture_transform: Option<snow_media::geometry::DesktopTransform>,
    pub(crate) follow_sample: Option<snow_media::follow_mouse::FollowSample>,
    pub(crate) source_times: Vec<snow_media::time::MediaTime>,
    /// Publication after readback and cursor sampling. Schedulers use this to
    /// avoid rendering a newer cursor observation at an earlier output time.
    pub(crate) queued_at: Option<Instant>,
    /// Start of the stream observation, used to reject an in-flight capture
    /// spanning pause/resume even when its desktop source image is unchanged.
    pub(crate) observation_started_at: Option<Instant>,
    /// Stream-local image generation, unchanged for duplicates. Unlike a
    /// duplicate flag, this survives dropped or intentionally superseded frames.
    pub(crate) content_generation: Option<u64>,
    /// Wall-clock time spent inside the capture call (GPU readback,
    /// staging copy, pixel conversion). Lets recorders detect when the
    /// capture pipeline itself is the bottleneck vs. the encoder.
    /// Only present in builds with the `stage-timing` feature.
    #[cfg(feature = "stage-timing")]
    pub(crate) capture_duration: Option<Duration>,
    /// Whether this frame's content is identical to the previous frame.
    /// `true` means no new desktop present occurred - a recorder can skip
    /// encoding this frame to save bitrate.
    pub(crate) is_duplicate: bool,
    /// Dirty rectangles describing which regions changed since the last
    /// frame. Empty when the backend doesn't support damage tracking or
    /// when the entire frame changed.
    pub(crate) dirty_rects: Vec<DirtyRect>,
    /// Monotonic sequence number incremented for each capture call.
    /// Useful for correlating frames across threads.
    pub(crate) sequence: u64,
    /// Color space / transfer function of the pixel data. Defaults to
    /// `Srgb` for standard dynamic range captures. HDR pipelines can
    /// check this to decide whether tonemapping or passthrough is needed.
    pub(crate) color_space: ColorSpace,
    /// Unified timestamp. GPU backends use either raw QPC ticks (DXGI) or
    /// 100-nanosecond system-relative ticks (WGC).
    pub(crate) stream_timestamp: Option<StreamTimestamp>,
    /// Cursor state sampled for this frame on the capture thread.
    pub(crate) cursor: Option<AttachedCursorSample>,
    /// Concrete backend that produced this frame. `Auto` means the producer
    /// did not report a concrete backend.
    pub(crate) backend_kind: CaptureBackendKind,
    /// Per-stage timing breakdown of the capture call. Empty unless the
    /// session was opened with `CaptureOptions::record_stage_timings`.
    /// Only present in builds with the `stage-timing` feature.
    #[cfg(feature = "stage-timing")]
    pub(crate) stage_timings: Vec<StageTiming>,
}

impl FrameMetadata {
    pub fn configuration_generation(&self) -> u64 {
        self.configuration_generation
    }
    pub fn capture_transform(&self) -> Option<snow_media::geometry::DesktopTransform> {
        self.capture_transform
    }

    /// Motion observation that selected this frame's crop, preserved through readback.
    pub fn follow_sample(&self) -> Option<snow_media::follow_mouse::FollowSample> {
        self.follow_sample
    }
    pub fn source_times(&self) -> &[snow_media::time::MediaTime] {
        &self.source_times
    }
    pub fn queued_at(&self) -> Option<Instant> {
        self.queued_at
    }

    pub fn observation_started_at(&self) -> Option<Instant> {
        self.observation_started_at
    }

    pub fn content_generation(&self) -> Option<u64> {
        self.content_generation
    }

    pub fn backend_kind(&self) -> CaptureBackendKind {
        self.backend_kind
    }

    /// Wall-clock time spent inside the capture call. Only present in
    /// builds with the `stage-timing` feature.
    #[cfg(feature = "stage-timing")]
    pub fn capture_duration(&self) -> Option<Duration> {
        self.capture_duration
    }

    pub fn is_duplicate(&self) -> bool {
        self.is_duplicate
    }

    pub fn sequence(&self) -> u64 {
        self.sequence
    }

    pub fn dirty_rects(&self) -> &[DirtyRect] {
        &self.dirty_rects
    }

    pub fn color_space(&self) -> ColorSpace {
        self.color_space
    }

    pub fn stream_timestamp(&self) -> Option<&StreamTimestamp> {
        self.stream_timestamp.as_ref()
    }

    /// Per-stage timing breakdown recorded inside the backend. Empty unless
    /// the session was opened with `CaptureOptions::record_stage_timings`.
    /// Only present in builds with the `stage-timing` feature.
    ///
    /// Entries produced by `record` (OS-call detail such as
    /// `dxgi.sys.acquire_next_frame`, or frame-age metrics) may overlap the
    /// additive `mark`-based entries; consumers interested in an additive
    /// breakdown should select the mark-based stages for the backend.
    #[cfg(feature = "stage-timing")]
    pub fn stage_timings(&self) -> &[StageTiming] {
        &self.stage_timings
    }

    pub fn cursor(&self) -> Option<&AttachedCursorSample> {
        self.cursor.as_ref()
    }

    /// Set timing fields from a capture operation.
    ///
    /// Populates `stream_timestamp` from the capture time and QPC value.
    #[cfg(any(windows, test))]
    pub(crate) fn set_timing(&mut self, capture_time: Option<Instant>, raw_os_ticks: Option<i64>) {
        self.set_timing_with_format(capture_time, raw_os_ticks, TickFormat::RawQpc);
    }

    pub(crate) fn set_timing_with_format(
        &mut self,
        capture_time: Option<Instant>,
        raw_os_ticks: Option<i64>,
        tick_format: TickFormat,
    ) {
        self.stream_timestamp = Some(StreamTimestamp {
            instant: capture_time.unwrap_or_else(Instant::now),
            raw_os_ticks,
            tick_format,
        });
    }
}

/// Query the current QPC counter value. Returns `None` on non-Windows
/// or if the call fails.
#[cfg(target_os = "windows")]
pub(crate) fn query_qpc_now() -> Option<i64> {
    use windows::Win32::System::Performance::QueryPerformanceCounter;
    let mut ticks = 0i64;
    let ok = unsafe { QueryPerformanceCounter(&mut ticks) };
    if ok.is_ok() { Some(ticks) } else { None }
}

pub struct Frame {
    data: FrameBuffer,
    // A region readback can replace shared history with this allocation.
    // It belongs only to the producer and never follows a clone or lease.
    recycled_buffer: Option<Arc<RasterBuffer>>,
    width: u32,
    height: u32,
    pixel_format: CapturePixelFormat,
    /// Per-frame metadata for recording pipelines.
    pub(crate) metadata: FrameMetadata,
}

impl Clone for Frame {
    fn clone(&self) -> Self {
        Self {
            recycled_buffer: None,
            data: self.data.clone(),
            width: self.width,
            height: self.height,
            pixel_format: self.pixel_format,
            metadata: self.metadata.clone(),
        }
    }
}

#[cfg(windows)]
use crate::platform::windows::gdi::DetachedBitmap as MappedPackedPixels;
#[cfg(target_os = "macos")]
use snow_media::macos::MappedPackedPixels;

/// Reference-counted CPU pixels. Writable buffers recycle their capacity.
/// Writes detach from shared or read-only storage.
#[derive(Clone)]
enum FrameBuffer {
    Owned(Arc<RasterBuffer>),
    #[cfg(any(windows, target_os = "macos"))]
    Mapped(Arc<MappedFrame>),
}

#[cfg(any(windows, target_os = "macos"))]
struct MappedFrame {
    pixels: MappedPackedPixels,
    owned: std::sync::OnceLock<Arc<RasterBuffer>>,
}

fn allocate_frame_buffer_storage(len: usize) -> RasterBuffer {
    let capacity = len.checked_add(len / 8).expect("frame capacity overflow");
    let mut storage = RasterBuffer::with_capacity(capacity);
    storage.resize_for_overwrite(len);
    storage
}

impl FrameBuffer {
    fn new() -> Self {
        Self::Owned(Arc::new(RasterBuffer::new()))
    }

    fn len(&self) -> usize {
        self.as_slice().len()
    }

    fn unique_storage(&mut self) -> Option<&mut RasterBuffer> {
        match self {
            Self::Owned(storage) => Arc::get_mut(storage),
            #[cfg(any(windows, target_os = "macos"))]
            Self::Mapped(_) => None,
        }
    }

    fn make_unique_with_len(
        &mut self,
        len: usize,
        preserve_pixels: bool,
        returned: Option<Arc<RasterBuffer>>,
    ) {
        if let Some(storage) = self.unique_storage() {
            if storage.len() == len {
                #[cfg(feature = "stage-timing")]
                crate::timing::stage_record("buffer.writable_reuse", Duration::ZERO);
                return;
            }
            if len <= storage.capacity() {
                storage.resize_for_overwrite(len);
                return;
            }
        }

        // A consumer can release the previous image between capture and the first write.
        // Only detach if the current buffer was still shared at the check above.
        if let Some(mut buffer) = returned.filter(|buffer| buffer.len() == len) {
            if preserve_pixels {
                Arc::get_mut(&mut buffer)
                    .expect("a recycled buffer has exclusive ownership")
                    .copy_from_slice(self.as_slice());
            }
            *self = Self::Owned(buffer);
            return;
        }

        let allocation_started = crate::timing::stage_checkpoint();
        let mut storage = allocate_frame_buffer_storage(len);
        if preserve_pixels {
            let copy_len = self.len().min(len);
            storage[..copy_len].copy_from_slice(&self.as_slice()[..copy_len]);
        }
        *self = Self::Owned(Arc::new(storage));
        crate::timing::stage_record_since("buffer.allocate", allocation_started);
    }

    fn shared_bytes(&self) -> Arc<RasterBuffer> {
        match self {
            Self::Owned(storage) => Arc::clone(storage),
            #[cfg(any(windows, target_os = "macos"))]
            Self::Mapped(mapped) => Arc::clone(mapped.owned.get_or_init(|| {
                let source = mapped.pixels.as_ref();
                let mut storage = allocate_frame_buffer_storage(source.len());
                storage.copy_from_slice(source);
                Arc::new(storage)
            })),
        }
    }

    fn as_slice(&self) -> &[u8] {
        match self {
            Self::Owned(storage) => storage.as_slice(),
            #[cfg(any(windows, target_os = "macos"))]
            Self::Mapped(mapped) => mapped.pixels.as_ref(),
        }
    }

    fn as_mut_slice(&mut self, returned: Option<Arc<RasterBuffer>>) -> &mut [u8] {
        self.make_unique_with_len(self.len(), true, returned);
        self.unique_storage()
            .expect("writable frame buffer is unique")
            .as_mut_slice()
    }
}

impl Frame {
    pub(crate) fn offer_recycled_buffer(&mut self, returned: Frame) {
        if let FrameBuffer::Owned(current) = &self.data
            && Arc::strong_count(current) > 1
            && let FrameBuffer::Owned(mut buffer) = returned.data
            && buffer.len() == current.len()
            && Arc::get_mut(&mut buffer).is_some()
        {
            self.recycled_buffer = Some(buffer);
        }
    }

    #[cfg(test)]
    pub(crate) fn has_recycled_buffer(&self) -> bool {
        self.recycled_buffer.is_some()
    }

    pub(crate) fn discard_recycled_buffer(&mut self) {
        self.recycled_buffer = None;
    }

    pub fn empty() -> Self {
        Self {
            recycled_buffer: None,
            data: FrameBuffer::new(),
            width: 0,
            height: 0,
            pixel_format: CapturePixelFormat::Rgba8,
            metadata: FrameMetadata::default(),
        }
    }

    pub fn from_rgba8(width: u32, height: u32, data: Vec<u8>) -> CaptureResult<Self> {
        let expected = packed_8bit_len(width, height)?;
        if data.len() != expected {
            return Err(CaptureError::InvalidConfig(format!(
                "RGBA frame data length mismatch: got {}, expected {} for {}x{}",
                data.len(),
                expected,
                width,
                height
            )));
        }

        Ok(Self {
            recycled_buffer: None,
            data: FrameBuffer::Owned(Arc::new(RasterBuffer::from(data))),
            width,
            height,
            pixel_format: CapturePixelFormat::Rgba8,
            metadata: FrameMetadata::default(),
        })
    }

    pub fn from_bgra8(width: u32, height: u32, data: Vec<u8>) -> CaptureResult<Self> {
        let expected = packed_8bit_len(width, height)?;
        if data.len() != expected {
            return Err(CaptureError::InvalidConfig(format!(
                "BGRA frame data length mismatch: got {}, expected {} for {}x{}",
                data.len(),
                expected,
                width,
                height
            )));
        }

        Ok(Self {
            recycled_buffer: None,
            data: FrameBuffer::Owned(Arc::new(RasterBuffer::from(data))),
            width,
            height,
            pixel_format: CapturePixelFormat::Bgra8,
            metadata: FrameMetadata::default(),
        })
    }

    /// Transfer initialized packed pixels without converting their allocator.
    pub fn from_buffer(
        width: u32,
        height: u32,
        pixel_format: CapturePixelFormat,
        data: RasterBuffer,
    ) -> CaptureResult<Self> {
        let expected = packed_8bit_len(width, height)?;
        if data.len() != expected {
            return Err(CaptureError::InvalidConfig(format!(
                "frame data length mismatch: got {}, expected {} for {}x{}",
                data.len(),
                expected,
                width,
                height
            )));
        }
        Ok(Self {
            recycled_buffer: None,
            data: FrameBuffer::Owned(Arc::new(data)),
            width,
            height,
            pixel_format,
            metadata: FrameMetadata::default(),
        })
    }

    #[cfg(any(windows, target_os = "macos"))]
    pub(crate) fn from_mapped_bgra(
        width: u32,
        height: u32,
        pixels: MappedPackedPixels,
    ) -> CaptureResult<Self> {
        crate::admit_raster(width, height)?;
        if pixels.as_ref().len() != packed_8bit_len(width, height)? {
            return Err(CaptureError::BufferOverflow);
        }
        Ok(Self {
            recycled_buffer: None,
            data: FrameBuffer::Mapped(Arc::new(MappedFrame {
                pixels,
                owned: std::sync::OnceLock::new(),
            })),
            width,
            height,
            pixel_format: CapturePixelFormat::Bgra8,
            metadata: FrameMetadata::default(),
        })
    }

    pub fn width(&self) -> u32 {
        self.width
    }

    pub fn height(&self) -> u32 {
        self.height
    }

    pub fn dimensions(&self) -> (u32, u32) {
        (self.width, self.height)
    }

    pub fn pixel_format(&self) -> CapturePixelFormat {
        self.pixel_format
    }

    pub fn as_bytes(&self) -> &[u8] {
        self.data.as_slice()
    }

    /// Lease the pixels as an owned raster. A mapped snapshot materializes that
    /// raster on the first call. Frame writes preserve any existing leases.
    pub fn shared_bytes(&self) -> Arc<RasterBuffer> {
        self.data.shared_bytes()
    }

    pub fn as_mut_bytes(&mut self) -> &mut [u8] {
        self.data.as_mut_slice(self.recycled_buffer.take())
    }

    pub fn as_rgba_bytes(&self) -> &[u8] {
        self.as_bytes()
    }

    pub fn as_mut_rgba_bytes(&mut self) -> &mut [u8] {
        self.as_mut_bytes()
    }

    pub fn metadata(&self) -> &FrameMetadata {
        &self.metadata
    }

    /// Permanently composites the cursor sample attached to this frame.
    ///
    /// Returns `true` when at least one in-bounds cursor pixel changed or
    /// blended with the frame. Missing, hidden, or unusable cursor samples
    /// leave the frame unchanged and return `false`.
    pub fn composite_attached_cursor(&mut self) -> bool {
        let Some(cursor) = self.metadata.cursor.clone() else {
            return false;
        };
        crate::cursor_compositor::composite(self, &cursor)
    }

    #[cfg(windows)]
    pub(crate) fn as_mut_rgba_ptr(&mut self) -> *mut u8 {
        self.as_mut_bytes().as_mut_ptr()
    }

    pub fn ensure_capacity(
        &mut self,
        width: u32,
        height: u32,
        pixel_format: CapturePixelFormat,
    ) -> CaptureResult<()> {
        crate::admit_raster(width, height)?;
        let len = packed_8bit_len(width, height)?;
        self.data
            .make_unique_with_len(len, true, self.recycled_buffer.take());
        self.width = width;
        self.height = height;
        self.pixel_format = pixel_format;
        Ok(())
    }

    /// Prepare initialized packed storage for a producer that replaces every pixel.
    ///
    /// Unshared storage is reused without clearing it. Shared storage detaches without
    /// copying the old pixels, preserving every existing frame and pixel lease. The
    /// destination's pixel contents are unspecified until the producer overwrites them;
    /// callers that update only part of a frame must use `ensure_capacity` instead.
    pub fn prepare_for_overwrite(
        &mut self,
        width: u32,
        height: u32,
        pixel_format: CapturePixelFormat,
    ) -> CaptureResult<()> {
        crate::admit_raster(width, height)?;
        let len = packed_8bit_len(width, height)?;
        self.data
            .make_unique_with_len(len, false, self.recycled_buffer.take());
        self.width = width;
        self.height = height;
        self.pixel_format = pixel_format;
        Ok(())
    }

    /// Resize this frame's RGBA storage for `width` by `height` pixels while
    /// retaining an existing allocation when it is large enough.
    ///
    /// This is useful for preparing a reusable destination before a latency-
    /// sensitive capture. Existing pixel contents are unspecified when the
    /// dimensions change; capture code is expected to overwrite them.
    pub fn ensure_rgba_capacity(&mut self, width: u32, height: u32) -> CaptureResult<()> {
        self.ensure_capacity(width, height, CapturePixelFormat::Rgba8)
    }

    #[cfg(test)]
    pub(crate) fn copy_from_frame(&mut self, source: &Frame) -> CaptureResult<()> {
        self.prepare_for_overwrite(source.width, source.height, source.pixel_format)?;
        self.as_mut_bytes().copy_from_slice(source.as_bytes());
        self.metadata = source.metadata.clone();
        Ok(())
    }

    /// Reset metadata fields to defaults, preserving the pixel buffer.
    /// Called at the start of each capture to avoid stale metadata from
    /// a reused frame leaking into the new result.
    pub(crate) fn reset_metadata(&mut self) {
        self.metadata.queued_at = None;
        self.metadata.observation_started_at = None;
        self.metadata.content_generation = None;
        self.metadata.stream_timestamp = None;
        #[cfg(feature = "stage-timing")]
        {
            self.metadata.capture_duration = None;
        }
        self.metadata.is_duplicate = false;
        self.metadata.dirty_rects.clear();
        self.metadata.color_space = ColorSpace::default();
        self.metadata.cursor = None;
        self.metadata.backend_kind = CaptureBackendKind::Auto;
        #[cfg(feature = "stage-timing")]
        self.metadata.stage_timings.clear();
        // sequence is set by the session, not reset here
    }
}

#[derive(Clone)]
pub(crate) struct FrameRecycleSender {
    tx: mpsc::Sender<Frame>,
}

impl FrameRecycleSender {
    pub(crate) fn new(tx: mpsc::Sender<Frame>) -> Self {
        Self { tx }
    }

    fn recycle(&self, mut frame: Frame) {
        frame.reset_metadata();
        let _ = self.tx.try_send(frame);
    }
}

/// Producer-side reuse for a single capture session. Only the session can
/// decide whether the newest returned frame still represents its history.
pub(crate) struct FrameRecyclePool {
    recycler: FrameRecycleSender,
    returned: mpsc::Receiver<Frame>,
    local: Option<Frame>,
    spares: Vec<Frame>,
}

impl FrameRecyclePool {
    pub(crate) fn new(capacity: usize) -> Self {
        let (tx, returned) = mpsc::bounded(capacity);
        Self {
            recycler: FrameRecycleSender::new(tx),
            returned,
            local: None,
            spares: Vec::new(),
        }
    }

    pub(crate) fn lease(&self, frame: Frame) -> CapturedFrame {
        CapturedFrame::from_frame_with_recycler(frame, self.recycler.clone())
    }

    /// Preallocated and displaced frames are already on the producer thread.
    pub(crate) fn put_local(&mut self, frame: Frame) {
        self.local = Some(frame);
    }

    pub(crate) fn take(&mut self) -> Option<Frame> {
        // Snapshot the bounded queue so concurrent returns cannot grow this batch.
        let returned = self.returned.try_iter().take(self.returned.len());
        let mut batch = self.local.take().into_iter().chain(returned);
        let Some(mut newest) = batch.next() else {
            return self.spares.pop();
        };

        // Retain spare allocations only until fresh returns resume. A duplicate
        // can share the newest frame's pixels and would force a copy on write.
        self.spares.clear();
        for mut older in batch {
            if older.metadata.sequence > newest.metadata.sequence {
                std::mem::swap(&mut newest, &mut older);
            }
            if older.data.unique_storage().is_some() {
                self.spares.push(older);
            }
        }
        Some(newest)
    }
}

struct CapturedFrameInner {
    frame: Frame,
    recycler: Option<FrameRecycleSender>,
}

/// Immutable, shareable frame view used by streaming/recording paths.
///
/// When created by the streaming pipeline, the underlying owned `Frame`
/// is returned to an internal recycle pool once the last handle drops.
pub struct CapturedFrame {
    inner: Option<Arc<CapturedFrameInner>>,
}

impl CapturedFrame {
    pub(crate) fn from_frame_with_recycler(frame: Frame, recycler: FrameRecycleSender) -> Self {
        Self {
            inner: Some(Arc::new(CapturedFrameInner {
                frame,
                recycler: Some(recycler),
            })),
        }
    }

    pub fn width(&self) -> u32 {
        self.frame().width()
    }

    pub fn height(&self) -> u32 {
        self.frame().height()
    }

    pub fn dimensions(&self) -> (u32, u32) {
        self.frame().dimensions()
    }

    pub fn pixel_format(&self) -> CapturePixelFormat {
        self.frame().pixel_format()
    }

    pub fn as_bytes(&self) -> &[u8] {
        self.frame().as_bytes()
    }

    pub fn as_rgba_bytes(&self) -> &[u8] {
        self.frame().as_rgba_bytes()
    }

    pub fn metadata(&self) -> &FrameMetadata {
        &self.frame().metadata
    }

    pub fn into_owned(mut self) -> Result<Frame, Self> {
        let Some(inner) = self.inner.take() else {
            unreachable!("captured frame missing inner storage")
        };
        match Arc::try_unwrap(inner) {
            Ok(mut inner) => {
                inner.recycler = None;
                Ok(inner.frame)
            }
            Err(inner) => {
                self.inner = Some(inner);
                Err(self)
            }
        }
    }

    fn frame(&self) -> &Frame {
        &self
            .inner
            .as_ref()
            .expect("captured frame missing inner storage")
            .frame
    }
}

impl Clone for CapturedFrame {
    fn clone(&self) -> Self {
        Self {
            inner: self.inner.clone(),
        }
    }
}

impl Drop for CapturedFrame {
    fn drop(&mut self) {
        let Some(inner) = self.inner.take() else {
            return;
        };

        let Ok(mut inner) = Arc::try_unwrap(inner) else {
            return;
        };

        if let Some(recycler) = inner.recycler.take() {
            recycler.recycle(inner.frame);
        }
    }
}

impl From<Frame> for CapturedFrame {
    fn from(frame: Frame) -> Self {
        Self {
            inner: Some(Arc::new(CapturedFrameInner {
                frame,
                recycler: None,
            })),
        }
    }
}

impl std::fmt::Debug for CapturedFrame {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("CapturedFrame")
            .field("width", &self.width())
            .field("height", &self.height())
            .field("data_len", &self.as_rgba_bytes().len())
            .field("metadata", self.metadata())
            .finish()
    }
}

/// Notification sent through the streaming channel when the capture
/// source changes in a way that affects the output.
#[derive(Debug)]
pub enum CaptureEvent {
    /// A new frame is available.
    Frame(CapturedFrame),
    /// The capture source resolution changed. A recorder should
    /// reconfigure its encoder with the new dimensions.
    ResolutionChanged {
        old_width: u32,
        old_height: u32,
        new_width: u32,
        new_height: u32,
    },
    /// One or more frames were dropped due to backpressure (the
    /// receiver couldn't keep up). A recorder should insert duplicate
    /// frames to maintain correct A/V timing.
    FramesDropped {
        /// Number of dropped frames since the last drop notice.
        count: u32,
    },
    /// The stream was paused. Contains the `Instant` at which the
    /// pause took effect. Recorders can use this to account for the
    /// gap in their muxer timeline.
    Paused { at: Instant },
    /// The stream was resumed after a pause. Contains the `Instant`
    /// of resumption and the total duration of the pause gap.
    Resumed { at: Instant, gap: Duration },
    /// The stream thread is about to exit cleanly (stop was requested).
    /// Sent after the last frame so the consumer knows no more events
    /// will arrive. Useful for flushing encoder queues.
    StreamEnded,
    /// The stream encountered a fatal error and is about to exit.
    /// After receiving this event the channel will disconnect.
    Error(CaptureError),
}

impl StreamEvent for CaptureEvent {
    fn is_paused(&self) -> bool {
        matches!(self, CaptureEvent::Paused { .. })
    }

    fn is_resumed(&self) -> bool {
        matches!(self, CaptureEvent::Resumed { .. })
    }

    fn is_stream_ended(&self) -> bool {
        matches!(self, CaptureEvent::StreamEnded)
    }

    fn is_error(&self) -> bool {
        matches!(self, CaptureEvent::Error(_))
    }

    fn delivery_lane(&self) -> DeliveryLane {
        match self {
            CaptureEvent::Frame(_) => DeliveryLane::Data,
            CaptureEvent::ResolutionChanged { .. }
            | CaptureEvent::FramesDropped { .. }
            | CaptureEvent::Paused { .. }
            | CaptureEvent::Resumed { .. }
            | CaptureEvent::StreamEnded
            | CaptureEvent::Error(_) => DeliveryLane::Control,
        }
    }

    fn timestamp(&self) -> Option<&StreamTimestamp> {
        match self {
            CaptureEvent::Frame(frame) => frame.metadata().stream_timestamp(),
            _ => None,
        }
    }
}

fn packed_8bit_len(width: u32, height: u32) -> CaptureResult<usize> {
    let w = usize::try_from(width).map_err(|_| CaptureError::BufferOverflow)?;
    let h = usize::try_from(height).map_err(|_| CaptureError::BufferOverflow)?;
    w.checked_mul(h)
        .and_then(|px| px.checked_mul(4))
        .ok_or(CaptureError::BufferOverflow)
}

impl std::fmt::Debug for Frame {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("Frame")
            .field("width", &self.width)
            .field("height", &self.height)
            .field("pixel_format", &self.pixel_format)
            .field("data_len", &self.data.len())
            .field("metadata", &self.metadata)
            .finish()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crossbeam_channel as mpsc;
    use proptest::prelude::*;
    use snow_core::timestamp::TickFormat;

    #[test]
    fn overwrite_preparation_detaches_without_preserving_old_pixels_and_reuses_storage() {
        for (width, height) in [(8, 16), (1024, 256)] {
            let mut frame = Frame::empty();
            frame
                .prepare_for_overwrite(width, height, CapturePixelFormat::Rgba8)
                .unwrap();
            assert!(frame.as_bytes().iter().all(|&byte| byte == 0));
            frame.as_mut_bytes().fill(0x5a);
            let old = frame.clone();
            let lease = frame.shared_bytes();
            let old_pointer = frame.as_bytes().as_ptr();

            frame
                .prepare_for_overwrite(width, height, CapturePixelFormat::Bgra8)
                .unwrap();
            assert_ne!(frame.as_bytes().as_ptr(), old_pointer);
            assert!(frame.as_bytes().iter().all(|&byte| byte == 0));
            assert!(old.as_bytes().iter().all(|&byte| byte == 0x5a));
            assert!(lease.iter().all(|&byte| byte == 0x5a));
            assert_eq!(old.pixel_format(), CapturePixelFormat::Rgba8);
            assert_eq!(frame.pixel_format(), CapturePixelFormat::Bgra8);

            frame.as_mut_bytes().fill(0x7f);
            let pointer = frame.as_bytes().as_ptr();
            frame
                .prepare_for_overwrite(width, height / 2, CapturePixelFormat::Bgra8)
                .unwrap();
            frame
                .prepare_for_overwrite(width, height, CapturePixelFormat::Bgra8)
                .unwrap();
            assert_eq!(frame.as_bytes().as_ptr(), pointer);
            assert!(frame.as_bytes().iter().all(|&byte| byte == 0x7f));

            let old_len = frame.as_bytes().len();
            frame
                .prepare_for_overwrite(width, height + 1, CapturePixelFormat::Bgra8)
                .unwrap();
            // Both test dimensions have enough headroom for one more initialized row.
            assert_eq!(frame.as_bytes().as_ptr(), pointer);
            assert!(frame.as_bytes()[old_len..].iter().all(|&byte| byte == 0));
        }
    }

    #[test]
    fn recycled_buffer_detaches_only_when_partial_edits_need_it() {
        for retain_history in [false, true] {
            for prepare in [false, true] {
                let mut frame = Frame::from_rgba8(2, 2, (0..16).collect()).unwrap();
                let current = frame.as_bytes().as_ptr();
                let mut history = Some(frame.shared_bytes());
                let recycled = Frame::from_rgba8(2, 2, vec![200; 16]).unwrap();
                let spare = recycled.as_bytes().as_ptr();
                frame.offer_recycled_buffer(recycled);
                assert_eq!(frame.as_bytes().as_ptr(), current);
                if !retain_history {
                    drop(history.take());
                }
                if prepare {
                    frame.ensure_rgba_capacity(2, 2).unwrap();
                }
                frame.as_mut_bytes()[7] = 220;
                let mut expected: Vec<u8> = (0..16).collect();
                if let Some(held) = history {
                    assert_eq!(held.as_slice(), expected.as_slice());
                }
                expected[7] = 220;
                assert_eq!(frame.as_bytes(), expected);
                assert_eq!(
                    frame.as_bytes().as_ptr(),
                    if retain_history { spare } else { current }
                );
            }
        }
    }

    #[test]
    fn recycled_overwrite_never_borrows_a_lease_or_changes_history_on_error() {
        let mut frame = Frame::from_rgba8(2, 2, vec![1; 16]).unwrap();
        let history = frame.shared_bytes();
        let shared = Frame::from_rgba8(2, 2, vec![2; 16]).unwrap();
        let leased = shared.shared_bytes();
        frame.offer_recycled_buffer(shared);
        assert!(frame.recycled_buffer.is_none());
        frame.offer_recycled_buffer(Frame::from_rgba8(1, 1, vec![3; 4]).unwrap());
        assert!(frame.recycled_buffer.is_none());
        let recycled = Frame::from_rgba8(2, 2, vec![4; 16]).unwrap();
        let pointer = recycled.as_bytes().as_ptr();
        frame.offer_recycled_buffer(recycled);
        assert!(frame.clone().recycled_buffer.is_none());
        assert!(
            frame
                .prepare_for_overwrite(u32::MAX, u32::MAX, CapturePixelFormat::Bgra8)
                .is_err()
        );
        assert_eq!(frame.as_bytes().as_ptr(), history.as_ptr());
        frame
            .prepare_for_overwrite(2, 2, CapturePixelFormat::Bgra8)
            .unwrap();
        assert_eq!(frame.as_bytes().as_ptr(), pointer);
        frame.as_mut_bytes().fill(5);
        assert_eq!(history.as_slice(), &[1; 16]);
        assert_eq!(leased.as_slice(), &[2; 16]);
    }

    #[test]
    fn preserving_edits_keep_shared_pixels_and_failed_overwrite_keeps_the_frame() {
        let mut frame = Frame::from_rgba8(2, 2, vec![0x5a; 16]).unwrap();
        let old = frame.clone();
        frame.ensure_rgba_capacity(2, 2).unwrap();
        frame.as_mut_bytes()[0] = 0x7f;
        assert_eq!(old.as_bytes(), &[0x5a; 16]);
        assert_eq!(&frame.as_bytes()[1..], &[0x5a; 15]);

        let pointer = frame.as_bytes().as_ptr();
        let pixels = frame.as_bytes().to_vec();
        assert!(matches!(
            frame.prepare_for_overwrite(u32::MAX, u32::MAX, CapturePixelFormat::Bgra8),
            Err(CaptureError::BufferOverflow)
        ));
        assert_eq!(frame.dimensions(), (2, 2));
        assert_eq!(frame.pixel_format(), CapturePixelFormat::Rgba8);
        assert_eq!(frame.as_bytes().as_ptr(), pointer);
        assert_eq!(frame.as_bytes(), pixels);
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn mapped_frame_detaches_on_write_and_its_shared_lease_outlives_the_mapping() {
        use objc2_core_foundation::CFRetained;
        use objc2_core_video::{CVPixelBufferCreateWithBytes, kCVPixelFormatType_32BGRA};
        use snow_media::{ColorDescription, macos::PixelBuffer};
        use std::ptr::{NonNull, null_mut};

        let pixel = [0x56, 0x34, 0x12, 0xff];
        let mut source = [u32::from_ne_bytes(pixel); 4];
        let source_ptr = NonNull::from(&mut source).cast();
        let mut native = null_mut();
        // The stack pixels remain initialized and untouched until all native leases are dropped.
        let status = unsafe {
            CVPixelBufferCreateWithBytes(
                None,
                2,
                2,
                kCVPixelFormatType_32BGRA,
                source_ptr,
                8,
                None,
                null_mut(),
                None,
                NonNull::from(&mut native),
            )
        };
        assert_eq!(status, 0);
        let native = unsafe { CFRetained::from_raw(NonNull::new(native).unwrap()) };
        let buffer = unsafe { PixelBuffer::from_retained(native, ColorDescription::SRGB) }.unwrap();
        let pixels = buffer.try_into_mapped_bgra().ok().expect("packed mapping");
        let mut frame = Frame::from_mapped_bgra(2, 2, pixels).unwrap();
        let clone = frame.clone();
        assert_eq!(frame.as_bytes().as_ptr(), source_ptr.as_ptr().cast::<u8>());
        assert_eq!(frame.as_bytes().as_ptr(), clone.as_bytes().as_ptr());
        let lease = clone.shared_bytes();
        assert!(Arc::ptr_eq(&lease, &frame.shared_bytes()));

        let expected = pixel.repeat(4);
        frame.as_mut_bytes()[0] = 0x7f;
        assert_eq!(frame.as_bytes()[0], 0x7f);
        assert_eq!(&frame.as_bytes()[1..], &expected[1..]);
        assert_eq!(clone.as_bytes(), expected);
        drop(clone);
        assert_eq!(lease.as_slice(), expected);
    }

    #[cfg(any(windows, target_os = "macos"))]
    #[test]
    fn large_frame_shares_recycles_detaches_and_releases_pages() {
        use crate::frame_pages::is_mapped;
        const CHILD: &str = "SNOW_CAPTURE_RELEASE_TEST_CHILD";
        if std::env::var_os(CHILD).is_none() {
            let status = std::process::Command::new(std::env::current_exe().unwrap())
                .args([
                    "--exact",
                    "frame::tests::large_frame_shares_recycles_detaches_and_releases_pages",
                    "--test-threads=1",
                ])
                .env(CHILD, "1")
                .status()
                .unwrap();
            assert!(status.success());
            return;
        }
        let mut frame = Frame::empty();
        frame
            .ensure_capacity(1024, 512, CapturePixelFormat::Rgba8)
            .unwrap();
        frame.as_mut_bytes().fill(0x5a);
        let pointer = frame.as_bytes().as_ptr();
        let middle = unsafe { pointer.add(frame.as_bytes().len() / 2) };
        frame
            .ensure_capacity(1024, 512, CapturePixelFormat::Rgba8)
            .unwrap();
        assert_eq!(
            frame.as_bytes().as_ptr(),
            pointer,
            "unshared frame must recycle storage"
        );
        let original = frame.clone();
        frame.as_mut_bytes()[0] = 0x7f;
        assert_ne!(frame.as_bytes().as_ptr(), pointer);
        assert_eq!(original.as_bytes()[0], 0x5a);
        assert_eq!(frame.as_bytes()[0], 0x7f);
        assert!(is_mapped(middle));
        drop(original);
        assert!(
            !is_mapped(middle),
            "last shared frame must release its VM allocation"
        );
        let detached = unsafe { frame.as_bytes().as_ptr().add(frame.as_bytes().len() / 2) };
        let retained = frame.shared_bytes();
        frame
            .prepare_for_overwrite(1024, 512, CapturePixelFormat::Rgba8)
            .unwrap();
        assert!(is_mapped(detached));
        assert_eq!(retained[0], 0x7f);
        assert!(frame.as_bytes().iter().all(|&byte| byte == 0));
        drop(retained);
        assert!(
            !is_mapped(detached),
            "overwrite detachment must release pages after the final old lease"
        );
        let overwritten = unsafe { frame.as_bytes().as_ptr().add(frame.as_bytes().len() / 2) };
        drop(frame);
        assert!(!is_mapped(overwritten));
    }

    #[cfg(feature = "stage-timing")]
    #[test]
    fn frame_metadata_stage_timings_roundtrip_and_reset() {
        let mut frame = Frame::empty();
        assert!(frame.metadata().stage_timings().is_empty());

        frame.metadata.stage_timings = vec![StageTiming {
            name: "dxgi.acquire_loop",
            duration: Duration::from_micros(10),
        }];
        assert_eq!(frame.metadata().stage_timings().len(), 1);
        assert_eq!(
            frame.metadata().stage_timings()[0].name,
            "dxgi.acquire_loop"
        );

        frame.reset_metadata();
        assert!(frame.metadata().stage_timings().is_empty());
    }

    // **Validates: Requirements 1.2, 1.3**
    //
    // Property 2: Tick format matches source type
    //
    // For any `FrameMetadata` with timing set (any combination of
    // `capture_time` and QPC values including `None`),
    // `stream_timestamp.tick_format` SHALL be `TickFormat::RawQpc`.
    proptest! {
        #![proptest_config(ProptestConfig::with_cases(100))]
        #[test]
        fn prop_frame_metadata_tick_format_always_rawqpc(
            has_capture_time in proptest::bool::ANY,
            has_qpc in proptest::bool::ANY,
            qpc_value in proptest::num::i64::ANY,
        ) {
            let capture_time = if has_capture_time { Some(Instant::now()) } else { None };
            let qpc = if has_qpc { Some(qpc_value) } else { None };

            let mut meta = FrameMetadata::default();
            meta.set_timing(capture_time, qpc);

            let ts = meta.stream_timestamp.as_ref()
                .expect("stream_timestamp must be Some after set_timing");
            prop_assert_eq!(ts.tick_format, TickFormat::RawQpc,
                "FrameMetadata tick_format must always be RawQpc, got {:?}", ts.tick_format);
        }
    }

    #[test]
    fn hns_timing_preserves_tick_format_and_raw_value() {
        let capture_time = Instant::now();
        let mut metadata = FrameMetadata::default();
        metadata.set_timing_with_format(Some(capture_time), Some(123_456_789), TickFormat::Hns100);

        let timestamp = metadata
            .stream_timestamp()
            .expect("set_timing_with_format should populate a timestamp");
        assert_eq!(timestamp.instant, capture_time);
        assert_eq!(timestamp.raw_os_ticks, Some(123_456_789));
        assert_eq!(timestamp.tick_format, TickFormat::Hns100);
    }

    // **Validates: Requirements 1.6, 1.7, 7.2**
    //
    // Property 1: Leaf metadata always populates stream_timestamp
    //
    // For any call to `FrameMetadata::set_timing` with any combination of
    // `capture_time` (Some/None) and QPC values (Some/None), the resulting
    // `stream_timestamp` SHALL be `Some` with a valid `Instant`.
    proptest! {
        #![proptest_config(ProptestConfig::with_cases(100))]

        #[test]
        fn prop_frame_metadata_always_populates_stream_timestamp(
            has_capture_time in proptest::bool::ANY,
            has_qpc in proptest::bool::ANY,
            qpc_value in proptest::num::i64::ANY,
        ) {
            let capture_time = if has_capture_time { Some(Instant::now()) } else { None };
            let qpc = if has_qpc { Some(qpc_value) } else { None };

            let mut meta = FrameMetadata::default();
            let before = Instant::now();
            meta.set_timing(capture_time, qpc);
            let after = Instant::now();

            // stream_timestamp must always be Some
            let ts = meta.stream_timestamp.as_ref();
            prop_assert!(ts.is_some(), "stream_timestamp must always be Some after set_timing");

            let ts = ts.unwrap();

            // instant must be valid (between before and after, or equal to capture_time)
            if let Some(ct) = capture_time {
                prop_assert_eq!(ts.instant, ct,
                    "instant should equal the provided capture_time");
            } else {
                // When capture_time is None, instant is Instant::now() at call time
                prop_assert!(ts.instant >= before,
                    "instant should be >= time before set_timing call");
                prop_assert!(ts.instant <= after,
                    "instant should be <= time after set_timing call");
            }

            // raw_os_ticks should match the provided QPC
            prop_assert_eq!(ts.raw_os_ticks, qpc,
                "raw_os_ticks should match the provided QPC value");
        }
    }

    // ── Strategies for generating random CaptureEvent variants ──

    /// Build a `Frame` with an optional `stream_timestamp`.
    fn arb_frame(has_timestamp: bool) -> Frame {
        let mut frame = Frame::empty();
        if has_timestamp {
            frame.metadata.set_timing(Some(Instant::now()), Some(42));
        }
        frame
    }

    /// Strategy that produces random `CaptureEvent` variants.
    fn arb_capture_event() -> impl Strategy<Value = CaptureEvent> {
        prop_oneof![
            // Frame with stream_timestamp set
            Just(()).prop_map(|_| CaptureEvent::Frame(arb_frame(true).into())),
            // Frame without stream_timestamp
            Just(()).prop_map(|_| CaptureEvent::Frame(arb_frame(false).into())),
            // ResolutionChanged with random dimensions
            (1u32..4096, 1u32..4096, 1u32..4096, 1u32..4096).prop_map(|(ow, oh, nw, nh)| {
                CaptureEvent::ResolutionChanged {
                    old_width: ow,
                    old_height: oh,
                    new_width: nw,
                    new_height: nh,
                }
            }),
            // FramesDropped with random drop counts
            (1u32..8, any::<u64>()).prop_map(|(count, _seq)| CaptureEvent::FramesDropped { count }),
            // Paused
            Just(()).prop_map(|_| CaptureEvent::Paused { at: Instant::now() }),
            // Resumed
            (0u64..10_000).prop_map(|gap_ms| CaptureEvent::Resumed {
                at: Instant::now(),
                gap: Duration::from_millis(gap_ms),
            }),
            // StreamEnded
            Just(()).prop_map(|_| CaptureEvent::StreamEnded),
            // Error
            Just(()).prop_map(|_| CaptureEvent::Error(CaptureError::Timeout)),
        ]
    }

    // **Validates: Requirements 3.3, 3.6**
    //
    // Property 3: StreamEvent lifecycle consistency (CaptureEvent)
    //
    // For lifecycle variants (Paused, Resumed, StreamEnded, Error), exactly
    // one lifecycle method returns true. For data/control variants (Frame,
    // FramesDropped, ResolutionChanged), all lifecycle methods return false.
    proptest! {
        #![proptest_config(ProptestConfig::with_cases(100))]

        #[test]
        fn prop_capture_event_lifecycle_consistency(event in arb_capture_event()) {
            let lifecycle_results = [
                event.is_paused(),
                event.is_resumed(),
                event.is_stream_ended(),
                event.is_error(),
            ];
            let true_count = lifecycle_results.iter().filter(|&&v| v).count();

            let is_lifecycle_variant = matches!(
                event,
                CaptureEvent::Paused { .. }
                    | CaptureEvent::Resumed { .. }
                    | CaptureEvent::StreamEnded
                    | CaptureEvent::Error(_)
            );

            if is_lifecycle_variant {
                // Exactly one lifecycle method returns true
                prop_assert_eq!(
                    true_count, 1,
                    "lifecycle variant should have exactly one true method, got {}",
                    true_count
                );
            } else {
                // Data/control variants: all lifecycle methods return false
                prop_assert_eq!(
                    true_count, 0,
                    "data/control variant should have all false lifecycle methods, got {} true",
                    true_count
                );
            }

            // Verify specific lifecycle method matches the variant
            match &event {
                CaptureEvent::Paused { .. } => {
                    prop_assert!(event.is_paused());
                    prop_assert!(!event.is_resumed());
                    prop_assert!(!event.is_stream_ended());
                    prop_assert!(!event.is_error());
                }
                CaptureEvent::Resumed { .. } => {
                    prop_assert!(!event.is_paused());
                    prop_assert!(event.is_resumed());
                    prop_assert!(!event.is_stream_ended());
                    prop_assert!(!event.is_error());
                }
                CaptureEvent::StreamEnded => {
                    prop_assert!(!event.is_paused());
                    prop_assert!(!event.is_resumed());
                    prop_assert!(event.is_stream_ended());
                    prop_assert!(!event.is_error());
                }
                CaptureEvent::Error(_) => {
                    prop_assert!(!event.is_paused());
                    prop_assert!(!event.is_resumed());
                    prop_assert!(!event.is_stream_ended());
                    prop_assert!(event.is_error());
                }
                _ => {}
            }

            // Verify timestamp() behavior:
            // - Frame with stream_timestamp set → Some
            // - All other variants → None
            match &event {
                CaptureEvent::Frame(frame) => {
                    if frame.metadata().stream_timestamp.is_some() {
                        prop_assert!(event.timestamp().is_some(),
                            "Frame with stream_timestamp should return Some from timestamp()");
                    } else {
                        prop_assert!(event.timestamp().is_none(),
                            "Frame without stream_timestamp should return None from timestamp()");
                    }
                }
                _ => {
                    prop_assert!(event.timestamp().is_none(),
                        "Non-Frame variant should return None from timestamp()");
                }
            }
        }
    }

    #[test]
    fn frame_clone_shares_pixels_until_mutated() {
        let mut source = Frame::empty();
        source.ensure_rgba_capacity(2, 2).unwrap();
        source
            .as_mut_rgba_bytes()
            .copy_from_slice(&[1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]);
        source.metadata.sequence = 7;

        let mut cloned = source.clone();
        cloned.metadata.sequence = 99;
        cloned.as_mut_rgba_bytes()[0] = 200;
        cloned.as_mut_rgba_bytes()[15] = 210;

        assert_eq!(source.dimensions(), cloned.dimensions());
        assert_eq!(source.metadata.sequence, 7);
        assert_eq!(cloned.metadata.sequence, 99);
        assert_eq!(source.as_rgba_bytes()[0], 1);
        assert_eq!(source.as_rgba_bytes()[15], 16);
        assert_eq!(cloned.as_rgba_bytes()[0], 200);
        assert_eq!(cloned.as_rgba_bytes()[15], 210);
    }

    #[test]
    fn frame_copy_from_frame_clones_pixels_and_metadata() {
        let mut source = Frame::empty();
        source.ensure_rgba_capacity(3, 2).unwrap();
        for (idx, byte) in source.as_mut_rgba_bytes().iter_mut().enumerate() {
            *byte = (idx as u8).wrapping_mul(17).wrapping_add(9);
        }
        source.metadata.sequence = 42;
        source.metadata.is_duplicate = true;
        source.metadata.dirty_rects = vec![DirtyRect {
            x: 1,
            y: 0,
            width: 2,
            height: 1,
        }];

        let mut dest = Frame::empty();
        dest.copy_from_frame(&source).unwrap();

        assert_eq!(dest.dimensions(), (3, 2));
        assert_eq!(dest.as_rgba_bytes(), source.as_rgba_bytes());
        assert_eq!(dest.metadata.sequence, 42);
        assert!(dest.metadata.is_duplicate);
        assert_eq!(dest.metadata.dirty_rects, source.metadata.dirty_rects);
    }

    fn sequenced_frame(sequence: u8) -> Frame {
        let mut frame = Frame::from_rgba8(1, 1, vec![sequence; 4]).unwrap();
        frame.metadata.sequence = u64::from(sequence);
        frame
    }

    #[test]
    fn recycled_frames_prefer_newest_sequence_and_keep_independent_spares() {
        for [displaced, first, second] in [[1, 2, 3], [2, 3, 1], [3, 1, 2]] {
            let mut pool = FrameRecyclePool::new(2);
            pool.put_local(sequenced_frame(displaced));
            drop(pool.lease(sequenced_frame(first)));
            drop(pool.lease(sequenced_frame(second)));
            let newest = pool.take().unwrap();
            assert_eq!(newest.as_bytes(), &[3; 4]);
            let mut spares = [(); 2].map(|_| pool.take().unwrap().metadata.sequence);
            spares.sort_unstable();
            assert_eq!(spares, [1, 2]);
            assert!(pool.take().is_none());
        }
    }

    #[test]
    fn recycled_duplicates_do_not_pin_the_newest_pixels() {
        let mut pool = FrameRecyclePool::new(2);
        let mut frame = sequenced_frame(1);
        let storage = frame.as_bytes().as_ptr();
        drop(pool.lease(frame.clone()));
        frame.metadata.sequence = 2;
        drop(pool.lease(frame));
        let mut newest = pool.take().unwrap();
        assert_eq!(newest.metadata.sequence, 2);
        assert_eq!(newest.as_mut_bytes().as_ptr(), storage);
        assert!(pool.take().is_none());
    }

    #[test]
    fn fresh_returns_release_unused_spares() {
        let mut pool = FrameRecyclePool::new(2);
        drop(pool.lease(sequenced_frame(1)));
        drop(pool.lease(sequenced_frame(2)));
        assert_eq!(pool.take().unwrap().metadata.sequence, 2);
        drop(pool.lease(sequenced_frame(3)));
        assert_eq!(pool.take().unwrap().metadata.sequence, 3);
        assert!(pool.take().is_none());
    }

    #[test]
    fn captured_frame_recycles_underlying_frame_on_last_drop() {
        let (tx, rx) = mpsc::bounded(1);
        let recycler = FrameRecycleSender::new(tx);

        let mut frame = Frame::empty();
        frame.ensure_rgba_capacity(4, 4).unwrap();
        frame.metadata.is_duplicate = true;

        let captured = CapturedFrame::from_frame_with_recycler(frame, recycler);
        let clone = captured.clone();

        drop(captured);
        assert!(
            rx.try_recv().is_err(),
            "frame recycled before last handle dropped"
        );

        drop(clone);
        let recycled = rx
            .try_recv()
            .expect("expected recycled frame after final drop");
        assert_eq!(recycled.dimensions(), (4, 4));
        assert!(!recycled.metadata.is_duplicate);
    }

    #[test]
    fn captured_frame_into_owned_skips_recycler() {
        let (tx, rx) = mpsc::bounded(1);
        let recycler = FrameRecycleSender::new(tx);

        let mut frame = Frame::empty();
        frame.ensure_rgba_capacity(2, 2).unwrap();

        let captured = CapturedFrame::from_frame_with_recycler(frame, recycler);
        let owned = captured
            .into_owned()
            .expect("expected unique captured frame to unwrap");
        assert_eq!(owned.dimensions(), (2, 2));
        assert!(rx.try_recv().is_err(), "into_owned should detach recycler");
    }
}
