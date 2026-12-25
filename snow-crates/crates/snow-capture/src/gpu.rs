//! Opt-in GPU recording capture. CPU `Frame` and screenshot APIs remain byte-backed.
use std::sync::Arc;
use std::time::Instant;

use snow_cursor::{CursorSnapshot, CursorTargetInfo};
use snow_d3d11::{AdapterIdentity, Rect, SharedDevice, Texture, VideoLayer};
use windows::core::Interface;

use crate::CaptureRegion;
use crate::backend::{CaptureBackendKind, CaptureMode};
use crate::cursor_attachment::FrameCursor;
use crate::error::{CaptureError, CaptureResult};
use crate::first_frame::Acquisition;
use crate::frame::FrameMetadata;
use crate::monitor::MonitorKey;
use crate::platform::windows::{duplication, monitor, wgc};

mod stream;
pub use stream::{GpuCaptureEvent, GpuCaptureStream};

/// Immutable output textures per source. Recording can retain the current frame,
/// two inbox frames, and two stream frames while the next acquisition runs.
pub const OUTPUT_TEXTURE_LEASES: usize = 6;

#[derive(Clone)]
pub struct GpuCapturedFrame {
    pub layers: Vec<VideoLayer>,
    dimensions: (u32, u32),
    pub(crate) metadata: Arc<FrameMetadata>,
}

impl GpuCapturedFrame {
    /// Build an observation from owned immutable layers without a host pixel buffer.
    pub fn from_layers(
        layers: Vec<VideoLayer>,
        dimensions: (u32, u32),
        metadata: FrameMetadata,
    ) -> CaptureResult<Self> {
        if dimensions.0 == 0 || dimensions.1 == 0 {
            return Err(CaptureError::InvalidConfig("empty GPU observation".into()));
        }
        if let Some(first) = layers.first()
            && layers
                .iter()
                .any(|layer| !first.texture.device().same_device(layer.texture.device()))
        {
            return Err(CaptureError::InvalidConfig(
                "GPU observation spans devices".into(),
            ));
        }
        Ok(Self {
            layers,
            dimensions,
            metadata: Arc::new(metadata),
        })
    }
    pub fn dimensions(&self) -> (u32, u32) {
        self.dimensions
    }
    pub fn metadata(&self) -> &FrameMetadata {
        &self.metadata
    }
}

#[derive(Clone)]
pub(crate) struct GpuMonitorFrame {
    pub texture: Texture,
    /// Native coordinates within the owned surface, after any capture-time crop.
    pub source: Rect,
    pub rotation: u32,
    pub metadata: FrameMetadata,
}

enum Source {
    Dxgi(Box<duplication::GpuDxgiCapturer>),
    Wgc(Box<wgc::GpuWgcCapturer>),
    #[cfg(test)]
    Offscreen(Box<tests::OffscreenOutput>),
}

impl Source {
    fn kind(&self) -> CaptureBackendKind {
        match self {
            Self::Dxgi(_) => CaptureBackendKind::DxgiDuplication,
            Self::Wgc(_) => CaptureBackendKind::WindowsGraphicsCapture,
            #[cfg(test)]
            Self::Offscreen(output) => output.frame.metadata.backend_kind,
        }
    }

    fn capture(
        &mut self,
        crop: Rect,
        acquisition: &Acquisition,
        capture_pointer: bool,
    ) -> CaptureResult<GpuMonitorFrame> {
        let scope = acquisition.source(self.kind())?;
        match self {
            Self::Dxgi(source) => source.capture(crop, &scope, capture_pointer),
            Self::Wgc(source) => source.capture(crop, &scope),
            #[cfg(test)]
            Self::Offscreen(output) => Ok(output.capture(capture_pointer)),
        }
        .map_err(|error| scope.after_error(error))
    }

    fn sample_cursor(&mut self, origin: (i32, i32)) -> Option<CursorSnapshot> {
        match self {
            Self::Dxgi(source) => source.sample_cursor(origin),
            Self::Wgc(_) => None,
            #[cfg(test)]
            Self::Offscreen(output) => output.sample_cursor(origin),
        }
    }
}

fn create_gpu_source<T>(
    backend: CaptureBackendKind,
    acquisition: &Acquisition,
    mut create: impl FnMut(CaptureBackendKind, &Acquisition) -> CaptureResult<T>,
) -> CaptureResult<T> {
    let mut attempt = |kind| {
        let source = acquisition.source(kind)?;
        create(kind, &source).map_err(|error| source.after_error(error))
    };
    if backend == CaptureBackendKind::Auto {
        match attempt(CaptureBackendKind::WindowsGraphicsCapture) {
            Err(error) if error.allows_backend_fallback() => {
                attempt(CaptureBackendKind::DxgiDuplication)
            }
            result => result,
        }
    } else {
        attempt(backend)
    }
}

struct LayerSource {
    source: Source,
    desktop: Rect,
    intersection: Rect,
    delivered: Option<u64>,
}

#[derive(Clone, Copy)]
pub(crate) struct PreparedMonitor {
    pub key: MonitorKey,
    pub bounds: Rect,
}

impl PreparedMonitor {
    fn accepts(self, key: MonitorKey, bounds: Rect) -> CaptureResult<bool> {
        if key != self.key {
            return Ok(false);
        }
        if bounds != self.bounds {
            return Err(CaptureError::ResolutionChanged(bounds.width, bounds.height));
        }
        Ok(true)
    }
}

/// Construct and use on the capture thread; WGC apartment lifetime stays there.
pub struct GpuCaptureSession {
    device: SharedDevice,
    sources: Vec<LayerSource>,
    region: CaptureRegion,
    sequence: u64,
    generation: u64,
    cursor: FrameCursor,
}

impl GpuCaptureSession {
    fn pool_pressure(&self) -> u64 {
        self.sources
            .iter()
            .map(|source| match &source.source {
                Source::Dxgi(source) => source.pool_pressure(),
                Source::Wgc(source) => source.pool_pressure(),
                #[cfg(test)]
                Source::Offscreen(_) => 0,
            })
            .sum()
    }
    pub fn open(region: CaptureRegion, backend: CaptureBackendKind) -> CaptureResult<Self> {
        Self::open_impl(region, backend, None, None, &Acquisition::default())
    }

    pub(crate) fn open_follow(
        region: CaptureRegion,
        backend: CaptureBackendKind,
        device: Option<SharedDevice>,
        monitor: PreparedMonitor,
        acquisition: &Acquisition,
    ) -> CaptureResult<Self> {
        Self::open_impl(region, backend, device, Some(monitor), acquisition)
    }

    fn open_impl(
        region: CaptureRegion,
        backend: CaptureBackendKind,
        device: Option<SharedDevice>,
        prepared: Option<PreparedMonitor>,
        acquisition: &Acquisition,
    ) -> CaptureResult<Self> {
        let acquisition = acquisition.source(if backend == CaptureBackendKind::Auto {
            CaptureBackendKind::WindowsGraphicsCapture
        } else {
            backend
        })?;
        let monitors = monitor::enumerate_resolved()?;
        let mut overlapping = Vec::new();
        for monitor in monitors {
            let desc = unsafe { monitor.output.GetDesc() }.map_err(CaptureError::platform)?;
            let rect = desc.DesktopCoordinates;
            let desktop = Rect {
                x: rect.left,
                y: rect.top,
                width: (rect.right - rect.left) as u32,
                height: (rect.bottom - rect.top) as u32,
            };
            if let Some(prepared) = prepared
                && !prepared.accepts(monitor.key, desktop)?
            {
                continue;
            }
            if let Some(intersection) = intersect(region, desktop)? {
                overlapping.push((monitor, desktop, intersection));
            }
        }
        let first = overlapping.first().ok_or_else(|| {
            if prepared.is_some() {
                CaptureError::MonitorLost
            } else {
                CaptureError::InvalidTarget(
                    "GPU recording region does not intersect a display".into(),
                )
            }
        })?;
        let identity =
            AdapterIdentity::inspect(&first.0.adapter).map_err(CaptureError::platform)?;
        for (monitor, _, _) in &overlapping {
            let other =
                AdapterIdentity::inspect(&monitor.adapter).map_err(CaptureError::platform)?;
            if other.luid != identity.luid {
                return Err(CaptureError::BackendUnavailable(
                    "GPU recording region spans different adapters".into(),
                ));
            }
        }
        let device = match device {
            Some(device)
                if backend == CaptureBackendKind::WindowsGraphicsCapture
                    || device.identity().luid == identity.luid =>
            {
                device
            }
            _ => acquisition.blocking_call(|| {
                SharedDevice::create(&first.0.adapter).map_err(CaptureError::platform)
            })?,
        };
        let mut sources = Vec::new();
        for (monitor, desktop, intersection) in overlapping {
            let source = create_gpu_source(backend, &acquisition, |kind, source| match kind {
                CaptureBackendKind::DxgiDuplication => {
                    let mut source =
                        duplication::GpuDxgiCapturer::new(&monitor, device.clone(), source)?;
                    if prepared.is_some() {
                        source.enable_following((desktop.width, desktop.height));
                    }
                    Ok(Source::Dxgi(Box::new(source)))
                }
                CaptureBackendKind::WindowsGraphicsCapture => {
                    let mut source = wgc::GpuWgcCapturer::new(&monitor, device.clone(), source)?;
                    if prepared.is_some() {
                        source.enable_following((desktop.width, desktop.height));
                    }
                    Ok(Source::Wgc(Box::new(source)))
                }
                _ => Err(CaptureError::BackendUnavailable(
                    "selected backend has no GPU frame delivery".into(),
                )),
            })?;
            sources.push(LayerSource {
                source,
                desktop,
                intersection,
                delivered: None,
            });
        }
        Ok(Self {
            device,
            sources,
            region,
            sequence: 0,
            generation: 0,
            cursor: FrameCursor::default(),
        })
    }

    pub fn device(&self) -> &SharedDevice {
        &self.device
    }

    pub(crate) fn set_follow_region(&mut self, region: CaptureRegion) -> CaptureResult<()> {
        if self.region == region {
            return Ok(());
        }
        if self.sources.len() != 1 {
            return Err(CaptureError::InvalidTarget(
                "following requires one monitor".into(),
            ));
        }
        let source = &mut self.sources[0];
        let intersection = intersect(region, source.desktop)?.ok_or_else(|| {
            CaptureError::InvalidTarget("following crop left its prepared monitor".into())
        })?;
        if intersection.width != region.width || intersection.height != region.height {
            return Err(CaptureError::InvalidTarget(
                "following crop exceeds its monitor".into(),
            ));
        }
        source.intersection = intersection;
        source.delivered = None;
        self.region = region;
        Ok(())
    }

    pub fn capture(&mut self) -> CaptureResult<GpuCapturedFrame> {
        self.capture_impl(true, &Acquisition::default())
    }

    pub(crate) fn capture_follow(
        &mut self,
        acquisition: &Acquisition,
    ) -> CaptureResult<GpuCapturedFrame> {
        // The follow owner has already sampled the exact pointer observation
        // used to choose this crop; decoding another shape here wastes GDI work
        // and could attach a pointer from a different observation.
        self.capture_impl(false, acquisition)
    }

    fn capture_impl(
        &mut self,
        sample_cursor: bool,
        acquisition: &Acquisition,
    ) -> CaptureResult<GpuCapturedFrame> {
        let started = Instant::now();
        let mut layers = Vec::with_capacity(self.sources.len());
        let mut generations = Vec::with_capacity(self.sources.len());
        let mut metadata = FrameMetadata {
            is_duplicate: self.sequence != 0,
            observation_started_at: Some(started),
            ..Default::default()
        };
        // Match CPU region capture: a single DXGI output has frame-aligned
        // pointer metadata. For mixed or spanning regions take one global sample.
        let capture_native = sample_cursor
            && matches!(self.sources.as_slice(), [only]
                if only.source.kind() == CaptureBackendKind::DxgiDuplication);
        let mut native_cursor = None;
        for source in &mut self.sources {
            let crop = Rect {
                x: source.intersection.x - source.desktop.x,
                y: source.intersection.y - source.desktop.y,
                width: source.intersection.width,
                height: source.intersection.height,
            };
            let frame = source.source.capture(crop, acquisition, capture_native)?;
            if capture_native {
                native_cursor = source
                    .source
                    .sample_cursor((source.desktop.x, source.desktop.y));
            }
            layers.push(VideoLayer {
                texture: frame.texture,
                source: frame.source,
                destination: Rect {
                    x: source.intersection.x - self.region.x,
                    y: source.intersection.y - self.region.y,
                    width: source.intersection.width,
                    height: source.intersection.height,
                },
                rotation: frame.rotation,
                alpha: false,
            });
            let generation = frame.metadata.content_generation.unwrap_or(0);
            metadata.is_duplicate &= source.delivered == Some(generation);
            generations.push(generation);
            metadata.backend_kind = frame.metadata.backend_kind;
            if metadata.stream_timestamp.as_ref().is_none_or(|old| {
                frame
                    .metadata
                    .stream_timestamp
                    .as_ref()
                    .is_some_and(|new| new.instant > old.instant)
            }) {
                metadata.stream_timestamp = frame.metadata.stream_timestamp;
            }
        }
        self.sequence = self.sequence.wrapping_add(1);
        for (source, generation) in self.sources.iter_mut().zip(generations) {
            source.delivered = Some(generation);
        }
        if !metadata.is_duplicate {
            self.generation = self.generation.wrapping_add(1);
        }
        metadata.sequence = self.sequence;
        metadata.content_generation = Some(self.generation);
        if sample_cursor {
            self.cursor.attach(
                &mut metadata,
                &CursorTargetInfo {
                    origin_x: self.region.x,
                    origin_y: self.region.y,
                    width: self.region.width,
                    height: self.region.height,
                },
                native_cursor,
                CaptureMode::Continuous,
            );
        }
        metadata.queued_at = Some(Instant::now());
        #[cfg(feature = "stage-timing")]
        {
            metadata.capture_duration = Some(started.elapsed());
        }
        GpuCapturedFrame::from_layers(layers, (self.region.width, self.region.height), metadata)
    }
}

fn intersect(region: CaptureRegion, desktop: Rect) -> CaptureResult<Option<Rect>> {
    let x = i64::from(region.x).max(i64::from(desktop.x));
    let y = i64::from(region.y).max(i64::from(desktop.y));
    let right = (i64::from(region.x) + i64::from(region.width))
        .min(i64::from(desktop.x) + i64::from(desktop.width));
    let bottom = (i64::from(region.y) + i64::from(region.height))
        .min(i64::from(desktop.y) + i64::from(desktop.height));
    if x >= right || y >= bottom {
        return Ok(None);
    }
    let convert = || -> Option<Rect> {
        Some(Rect {
            x: x.try_into().ok()?,
            y: y.try_into().ok()?,
            width: (right - x).try_into().ok()?,
            height: (bottom - y).try_into().ok()?,
        })
    };
    convert().map(Some).ok_or(CaptureError::BufferOverflow)
}

pub(crate) fn native_crop(crop: Rect, size: (u32, u32), rotation: u32) -> CaptureResult<Rect> {
    let x = i64::from(crop.x);
    let y = i64::from(crop.y);
    let w = i64::from(crop.width);
    let h = i64::from(crop.height);
    let (x, y, w, h) = match rotation {
        0 => (x, y, w, h),
        1 => (y, i64::from(size.1) - x - w, h, w),
        2 => (i64::from(size.0) - x - w, i64::from(size.1) - y - h, w, h),
        3 => (i64::from(size.0) - y - h, x, h, w),
        _ => {
            return Err(CaptureError::InvalidConfig(
                "invalid GPU source rotation".into(),
            ));
        }
    };
    if x < 0 || y < 0 || w == 0 || h == 0 || x + w > i64::from(size.0) || y + h > i64::from(size.1)
    {
        return Err(CaptureError::InvalidTarget(
            "display geometry changed during GPU capture".into(),
        ));
    }
    Ok(Rect {
        x: x as i32,
        y: y as i32,
        width: w as u32,
        height: h as u32,
    })
}

/// A moving source is tied to the monitor geometry used to prepare it. Detect
/// native resizes before crop validation, including resizes whose notification
/// has not reached display discovery yet. Invalid crops remain terminal errors.
pub(crate) fn follow_native_crop(
    crop: Rect,
    size: (u32, u32),
    rotation: u32,
    expected: (u32, u32),
) -> CaptureResult<Rect> {
    if rotation > 3 {
        return native_crop(crop, size, rotation);
    }
    let oriented = if rotation.is_multiple_of(2) {
        size
    } else {
        (size.1, size.0)
    };
    if oriented != expected {
        return Err(CaptureError::ResolutionChanged(oriented.0, oriented.1));
    }
    native_crop(crop, size, rotation)
}

/// Copy while the acquisition/canonical source is still owned. The shared
/// context orders this before later VideoProcessor operations and pool reuse.
#[cfg(test)]
pub(crate) fn copy_texture(
    device: &SharedDevice,
    pool: &mut snow_d3d11::TexturePool,
    source: &windows::Win32::Graphics::Direct3D11::ID3D11Texture2D,
) -> CaptureResult<Texture> {
    let mut desc = windows::Win32::Graphics::Direct3D11::D3D11_TEXTURE2D_DESC::default();
    unsafe { source.GetDesc(&mut desc) };
    copy_texture_region(device, pool, source, Rect::full((desc.Width, desc.Height)))
}

pub(crate) fn copy_texture_region(
    device: &SharedDevice,
    pool: &mut snow_d3d11::TexturePool,
    source: &windows::Win32::Graphics::Direct3D11::ID3D11Texture2D,
    crop: Rect,
) -> CaptureResult<Texture> {
    use windows::Win32::Graphics::Direct3D11::*;
    let mut desc = D3D11_TEXTURE2D_DESC::default();
    unsafe { source.GetDesc(&mut desc) };
    let crop = native_crop(crop, (desc.Width, desc.Height), 0)?;
    let texture = pool
        .acquire(
            crop.width,
            crop.height,
            desc.Format,
            (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
        )
        .map_err(CaptureError::platform)?
        .ok_or(CaptureError::Timeout)?;
    let src: ID3D11Resource = source.cast().map_err(CaptureError::platform)?;
    let dst: ID3D11Resource = texture.raw().cast().map_err(CaptureError::platform)?;
    unsafe {
        if crop == Rect::full((desc.Width, desc.Height)) {
            device.context().CopyResource(&dst, &src);
        } else {
            device.context().CopySubresourceRegion(
                &dst,
                0,
                0,
                0,
                0,
                &src,
                0,
                Some(&D3D11_BOX {
                    left: crop.x as u32,
                    top: crop.y as u32,
                    front: 0,
                    right: crop.x as u32 + crop.width,
                    bottom: crop.y as u32 + crop.height,
                    back: 1,
                }),
            );
        }
    }
    Ok(texture)
}

/// Acquire the final shader destination rather than copying a temporary output.
pub(crate) fn acquire_conversion_output(
    pool: &mut snow_d3d11::TexturePool,
    width: u32,
    height: u32,
) -> CaptureResult<Texture> {
    use windows::Win32::Graphics::Direct3D11::{
        D3D11_BIND_RENDER_TARGET, D3D11_BIND_SHADER_RESOURCE, D3D11_BIND_UNORDERED_ACCESS,
    };
    use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT_R8G8B8A8_UNORM;
    pool.acquire(
        width,
        height,
        DXGI_FORMAT_R8G8B8A8_UNORM,
        (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS).0
            as u32,
    )
    .map_err(CaptureError::platform)?
    .ok_or(CaptureError::Timeout)
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_cursor::{CursorCompositionMode, CursorShape, CursorShapeCapture};

    pub(super) struct OffscreenOutput {
        pub(super) frame: GpuMonitorFrame,
        expect_pointer: bool,
        pointer: Option<CursorSnapshot>,
    }

    impl OffscreenOutput {
        pub(super) fn capture(&self, capture_pointer: bool) -> GpuMonitorFrame {
            assert_eq!(capture_pointer, self.expect_pointer);
            self.frame.clone()
        }

        pub(super) fn sample_cursor(&mut self, origin: (i32, i32)) -> Option<CursorSnapshot> {
            assert!(self.expect_pointer, "unexpected per-output cursor sample");
            assert_eq!(origin, (-100, 25));
            // The pointer can move even if desktop content is unchanged.
            let pointer = self.pointer.as_mut()?;
            let sample = pointer.clone();
            pointer.absolute_x += 1;
            Some(sample)
        }
    }

    fn pointer(x: i32, color: u8, visible: bool) -> CursorSnapshot {
        CursorSnapshot {
            absolute_x: x,
            absolute_y: 34,
            visible,
            shape: CursorShapeCapture::Captured(CursorShape::from_rgba(
                0,
                0,
                1,
                1,
                CursorCompositionMode::AlphaBlend,
                vec![color, 0, 0, 255],
            )),
        }
    }

    #[test]
    fn fixed_gpu_frames_select_cursor_by_output_count_and_backend() -> anyhow::Result<()> {
        use CaptureBackendKind::{DxgiDuplication as Dxgi, WindowsGraphicsCapture as Wgc};
        use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT_B8G8R8A8_UNORM;
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIAdapter, IDXGIFactory4};

        let factory: IDXGIFactory4 = unsafe { CreateDXGIFactory1()? };
        let adapter: IDXGIAdapter = unsafe { factory.EnumWarpAdapter()? };
        let device = SharedDevice::create_compute(&adapter)?;
        let texture = device.texture(16, 16, DXGI_FORMAT_B8G8R8A8_UNORM, 0)?;
        let native = pointer(-93, 17, true);
        let hidden = pointer(-93, 17, false);
        let global = || pointer(-85, 82, true);
        // A hidden DXGI observation is authoritative. Only an absent one
        // should fall back to the independently sampled, visible pointer.
        for (outputs, observation, expect_pointer, expected) in [
            (&[Dxgi][..], Some(&native), true, native.clone()),
            (&[Dxgi], Some(&hidden), true, hidden.clone()),
            (&[Dxgi], None, true, global()),
            (&[Wgc], Some(&native), false, global()),
            (&[Dxgi, Dxgi], Some(&native), false, global()),
            (&[Dxgi, Wgc], Some(&native), false, global()),
        ] {
            let sources = outputs
                .iter()
                .enumerate()
                .map(|(i, &backend_kind)| {
                    let intersection = Rect {
                        x: -96 + 16 * i as i32,
                        y: 30,
                        width: 16,
                        height: 16,
                    };
                    let frame = GpuMonitorFrame {
                        texture: texture.clone(),
                        source: Rect::full((16, 16)),
                        rotation: 0,
                        metadata: FrameMetadata {
                            backend_kind,
                            content_generation: Some(1),
                            ..Default::default()
                        },
                    };
                    LayerSource {
                        source: Source::Offscreen(Box::new(OffscreenOutput {
                            frame,
                            expect_pointer,
                            pointer: observation.cloned(),
                        })),
                        desktop: Rect {
                            x: if i == 0 { -100 } else { -80 },
                            y: 25,
                            width: 20,
                            height: 24,
                        },
                        intersection,
                        delivered: None,
                    }
                })
                .collect();
            let use_native = expect_pointer && observation.is_some();
            let mut session = GpuCaptureSession {
                device: device.clone(),
                sources,
                region: CaptureRegion::new(-96, 30, 16 * outputs.len() as u32, 16)?,
                sequence: 0,
                generation: 0,
                cursor: FrameCursor::with_fallback(if use_native {
                    || panic!("unexpected global cursor sample")
                } else {
                    global
                }),
            };
            for duplicate in [false, true] {
                let frame = session.capture()?;
                assert_eq!(frame.metadata().is_duplicate(), duplicate);
                let sample = frame.metadata().cursor().expect("fixed cursor observation");
                let movement = i32::from(duplicate && use_native);
                assert_eq!(
                    (sample.x, sample.y),
                    (expected.absolute_x + 96 + movement, 4)
                );
                assert_eq!(sample.visible, expected.visible);
                assert_eq!(sample.shape.embedded_shape(), expected.shape.shape());
            }
        }
        Ok(())
    }

    #[test]
    fn follow_mouse_native_resize_is_recoverable_before_validating_the_old_crop() {
        let crop = Rect::full((1600, 900));
        assert!(matches!(
            follow_native_crop(crop, (1280, 720), 0, (1920, 1080)),
            Err(CaptureError::ResolutionChanged(1280, 720))
        ));
        assert!(matches!(
            native_crop(crop, (1280, 720), 0),
            Err(CaptureError::InvalidTarget(_))
        ));
        // Even a small crop that still fits cannot publish stale geometry.
        assert!(matches!(
            follow_native_crop(Rect::full((10, 10)), (1280, 720), 0, (1920, 1080)),
            Err(CaptureError::ResolutionChanged(1280, 720))
        ));
        for rotation in 0..4 {
            let size = if rotation % 2 == 0 {
                (1920, 1080)
            } else {
                (1080, 1920)
            };
            assert_eq!(
                follow_native_crop(crop, size, rotation, (1920, 1080)).unwrap(),
                native_crop(crop, size, rotation).unwrap()
            );
        }
        assert!(matches!(
            follow_native_crop(Rect::full((2000, 1000)), (1920, 1080), 0, (1920, 1080)),
            Err(CaptureError::InvalidTarget(_))
        ));
        assert!(matches!(
            follow_native_crop(crop, (1280, 720), 4, (1920, 1080)),
            Err(CaptureError::InvalidConfig(_))
        ));
    }

    #[test]
    fn follow_mouse_open_requires_the_prepared_monitor_identity_and_bounds() {
        let key = MonitorKey {
            adapter_luid: 1,
            output_id: 2,
        };
        let prepared = PreparedMonitor {
            key,
            bounds: Rect::full((1920, 1080)),
        };
        assert!(prepared.accepts(key, prepared.bounds).unwrap());
        assert!(
            !prepared
                .accepts(
                    MonitorKey {
                        output_id: 3,
                        ..key
                    },
                    prepared.bounds
                )
                .unwrap()
        );
        assert!(matches!(
            prepared.accepts(key, Rect::full((1280, 720))),
            Err(CaptureError::ResolutionChanged(1280, 720))
        ));
        assert!(matches!(
            prepared.accepts(
                key,
                Rect {
                    x: -1920,
                    ..prepared.bounds
                }
            ),
            Err(CaptureError::ResolutionChanged(1920, 1080))
        ));
    }

    #[test]
    fn gpu_auto_initialization_prefers_wgc_and_falls_back_to_dxgi() {
        use CaptureBackendKind::{Auto, DxgiDuplication as Dxgi, WindowsGraphicsCapture as Wgc};
        for failures in 0..=2 {
            let mut attempted = Vec::new();
            let result = create_gpu_source(Auto, &Acquisition::default(), |kind, _| {
                attempted.push(kind);
                if attempted.len() <= failures {
                    Err(CaptureError::BackendUnavailable(
                        "injected startup failure".into(),
                    ))
                } else {
                    Ok(kind)
                }
            });
            assert_eq!(
                attempted,
                if failures == 0 {
                    vec![Wgc]
                } else {
                    vec![Wgc, Dxgi]
                }
            );
            if failures == 2 {
                assert!(matches!(result, Err(CaptureError::BackendUnavailable(_))));
            } else {
                assert_eq!(result.unwrap(), if failures == 0 { Wgc } else { Dxgi });
            }
        }
    }

    #[test]
    fn gpu_explicit_backend_initialization_does_not_switch_backends() {
        for preferred in [
            CaptureBackendKind::DxgiDuplication,
            CaptureBackendKind::WindowsGraphicsCapture,
        ] {
            let mut attempted = Vec::new();
            let result = create_gpu_source::<()>(preferred, &Acquisition::default(), |kind, _| {
                attempted.push(kind);
                Err(CaptureError::Timeout)
            });
            assert!(matches!(result, Err(CaptureError::Timeout)));
            assert_eq!(attempted, vec![preferred]);
        }
    }

    #[test]
    fn gpu_cursor_observations_survive_drops_and_shape_switches() {
        let mut cursor = FrameCursor::default();
        let target = CursorTargetInfo {
            origin_x: -10,
            origin_y: -20,
            width: 100,
            height: 100,
        };
        let a = CursorShape::from_rgba(0, 0, 2, 2, CursorCompositionMode::AlphaBlend, vec![50; 16]);
        let b = CursorShape::from_rgba(
            0,
            0,
            2,
            2,
            CursorCompositionMode::MaskedColor,
            vec![255; 16],
        );
        for shape in [&a, &b, &a, &a] {
            let frame = cursor.project_stream(
                &target,
                CursorSnapshot {
                    absolute_x: 0,
                    absolute_y: 0,
                    visible: true,
                    shape: CursorShapeCapture::Captured(shape.clone()),
                },
            );
            assert_eq!(frame.shape.embedded_shape(), Some(shape));
            assert_eq!((frame.x, frame.y, frame.visible), (10, 20, true));
        }
        let frame = cursor.project_stream(
            &target,
            CursorSnapshot {
                absolute_x: 0,
                absolute_y: 0,
                visible: true,
                shape: CursorShapeCapture::Unavailable,
            },
        );
        assert_eq!(frame.shape.embedded_shape(), Some(&a));
    }

    #[test]
    fn region_intersection_preserves_negative_origins() {
        let region = CaptureRegion::new(-50, -20, 100, 80).unwrap();
        assert_eq!(
            intersect(
                region,
                Rect {
                    x: -1920,
                    y: 0,
                    width: 1920,
                    height: 1080
                }
            )
            .unwrap(),
            Some(Rect {
                x: -50,
                y: 0,
                width: 50,
                height: 60
            })
        );
    }
    #[test]
    fn rotations_map_crop_to_native_surface() {
        let crop = Rect {
            x: 10,
            y: 20,
            width: 30,
            height: 40,
        };
        assert_eq!(
            native_crop(crop, (200, 100), 1).unwrap(),
            Rect {
                x: 20,
                y: 60,
                width: 40,
                height: 30
            }
        );
        assert_eq!(
            native_crop(crop, (200, 100), 3).unwrap(),
            Rect {
                x: 140,
                y: 10,
                width: 40,
                height: 30
            }
        );
        assert!(native_crop(Rect::full((1000, 1000)), (200, 100), 0).is_err());
        assert!(native_crop(Rect::full((0, 1)), (200, 100), 0).is_err());
    }

    #[test]
    fn region_copies_preserve_pixels_and_bounded_immutable_leases() -> anyhow::Result<()> {
        use windows::Win32::Graphics::Direct3D11::*;
        use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT_B8G8R8A8_UNORM;
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIAdapter, IDXGIFactory4};
        let factory: IDXGIFactory4 = unsafe { CreateDXGIFactory1()? };
        let adapter: IDXGIAdapter = unsafe { factory.EnumWarpAdapter()? };
        let device = SharedDevice::create_compute(&adapter)?;
        let _lock = device.lock();
        let source = device.texture(
            8,
            6,
            DXGI_FORMAT_B8G8R8A8_UNORM,
            D3D11_BIND_SHADER_RESOURCE.0 as u32,
        )?;
        let original: Vec<u8> = (0..48).flat_map(|i| [i, i + 1, i + 2, 255]).collect();
        for rotation in 0..4 {
            unsafe {
                device.context().UpdateSubresource(
                    source.raw(),
                    0,
                    None,
                    original.as_ptr().cast(),
                    32,
                    0,
                );
            }
            let crop = native_crop(
                Rect {
                    x: 1,
                    y: 1,
                    width: 3,
                    height: 2,
                },
                (8, 6),
                rotation,
            )?;
            let mut pool = snow_d3d11::TexturePool::new(device.clone(), 2);
            let held = copy_texture_region(&device, &mut pool, source.raw(), crop)?;
            assert_eq!(held.dimensions(), (crop.width, crop.height));
            let changed = [99u8; 8 * 6 * 4];
            unsafe {
                device.context().UpdateSubresource(
                    source.raw(),
                    0,
                    None,
                    changed.as_ptr().cast(),
                    32,
                    0,
                );
            }
            let next = copy_texture_region(&device, &mut pool, source.raw(), crop)?;
            assert!(matches!(
                copy_texture_region(&device, &mut pool, source.raw(), crop),
                Err(CaptureError::Timeout)
            ));
            let mut desc = held.desc();
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ.0 as u32;
            let mut staging = None;
            unsafe {
                device
                    .device()
                    .CreateTexture2D(&desc, None, Some(&mut staging))?
            };
            let staging = staging.unwrap();
            for (texture, changed) in [(&held, false), (&next, true)] {
                let mut mapped = D3D11_MAPPED_SUBRESOURCE::default();
                unsafe {
                    device.context().CopyResource(&staging, texture.raw());
                    device
                        .context()
                        .Map(&staging, 0, D3D11_MAP_READ, 0, Some(&mut mapped))?;
                    for y in 0..crop.height as usize {
                        let row = std::slice::from_raw_parts(
                            mapped.pData.cast::<u8>().add(y * mapped.RowPitch as usize),
                            crop.width as usize * 4,
                        );
                        if changed {
                            assert!(row.iter().all(|byte| *byte == 99));
                        } else {
                            let offset = ((crop.y as usize + y) * 8 + crop.x as usize) * 4;
                            assert_eq!(row, &original[offset..offset + row.len()]);
                        }
                    }
                    device.context().Unmap(&staging, 0);
                }
            }
            drop(next);
            assert!(copy_texture_region(&device, &mut pool, source.raw(), crop).is_ok());
        }
        Ok(())
    }
}
