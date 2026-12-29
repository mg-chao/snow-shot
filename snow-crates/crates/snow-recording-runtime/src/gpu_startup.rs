//! Shared capture/encoder negotiation. A successful probe must emit real video packets.
use snow_recording_export::{StreamingEncoder, StreamingEncoderReport, VideoStartupReport};
use std::path::Path;

use crate::error::{Result, ScreenRecorderError};
#[cfg(windows)]
use snow_capture::first_frame::{self, FirstFrameDeadline};

#[derive(Default)]
pub(crate) struct Negotiation {
    pub adapter: Option<String>,
    pub encoder_attempts: Vec<String>,
    pub stage: Option<String>,
    reason: Option<String>,
    #[cfg(windows)]
    capture_deadline: Option<FirstFrameDeadline>,
}

impl Negotiation {
    #[cfg(windows)]
    pub fn take_capture_deadline(&mut self) -> Option<FirstFrameDeadline> {
        self.capture_deadline.take()
    }

    #[cfg(windows)]
    pub fn fallback_reason(&self) -> Option<String> {
        self.reason.clone()
    }
    /// Terminal capture, permission and cancellation errors must never become fallbacks.
    pub fn fallback<T>(&mut self, result: Result<Option<T>>) -> Result<Option<T>> {
        #[cfg(windows)]
        if matches!(&result, Err(error) if !matches!(error, ScreenRecorderError::Capture(_))) {
            self.capture_deadline = None;
        }
        match result {
            Err(error) if error.first_frame_timeout_kind().is_some() => Err(error),
            Err(ScreenRecorderError::Capture(error)) if !error.allows_backend_fallback() => {
                Err(error.into())
            }
            Err(
                error @ (ScreenRecorderError::PermissionDenied(_)
                | ScreenRecorderError::ExportCanceled),
            ) => Err(error),
            Err(error) => {
                self.reason = Some(error.to_string());
                Ok(None)
            }
            result => result,
        }
    }

    pub fn apply(self, report: &mut StreamingEncoderReport) {
        let mut attempts = self.encoder_attempts;
        if attempts.last() != Some(&report.video_encoder) {
            attempts.push(report.video_encoder.clone());
        }
        // A capture or composition fallback can still feed a hardware encoder.
        // Keep the actual encoder outcome reported by the streaming layer.
        report.startup = VideoStartupReport {
            adapter: self.adapter,
            encoder_attempts: attempts,
            fallback_stage: self.reason.as_ref().and(self.stage),
            fallback_reason: self.reason,
        };
    }
}

fn probe_error(cause: impl std::fmt::Display) -> ScreenRecorderError {
    ScreenRecorderError::Encode(format!("GPU startup probe: {cause}"))
}

fn finish_probe(
    encoder: StreamingEncoder,
    path: &Path,
    diagnostics: &mut Negotiation,
) -> Result<()> {
    diagnostics.stage = Some("packet_probe".into());
    encoder.finish_at_pts(4)?;
    let mut media = ffmpeg_next::format::input(path).map_err(probe_error)?;
    if !media.packets().any(|(stream, packet)| {
        stream.parameters().medium() == ffmpeg_next::media::Type::Video && packet.size() != 0
    }) {
        return Err(probe_error(
            "hardware encoder startup probe produced no video packet",
        ));
    }
    diagnostics.stage = None;
    Ok(())
}

#[cfg(any(windows, test))]
fn probe_directory(root: Option<&Path>) -> std::io::Result<tempfile::TempDir> {
    let Some(root) = root else {
        return tempfile::tempdir();
    };
    // An explicitly unavailable storage layout must never select the working directory.
    if root.as_os_str().is_empty() {
        return Err(std::io::Error::new(
            std::io::ErrorKind::InvalidInput,
            "encoder probe directory is unavailable",
        ));
    }
    std::fs::create_dir_all(root)?;
    if !std::fs::symlink_metadata(root)?.is_dir() {
        return Err(std::io::Error::new(
            std::io::ErrorKind::InvalidInput,
            "encoder probe directory must not be a link",
        ));
    }
    tempfile::tempdir_in(root)
}

#[cfg(windows)]
pub(crate) fn probe_encoder(
    settings: &snow_recording_export::StreamingEncoderBuilder,
    temporary_directory: Option<&Path>,
    device: snow_d3d11::SharedDevice,
    diagnostics: &mut Negotiation,
    mut compose: impl FnMut(u64, &snow_recording_export::gpu::GpuEncoderFrame) -> Result<()>,
) -> Result<()> {
    use snow_recording_export::gpu::{GpuInputConfig, encoder_name};

    diagnostics.stage = Some("encoder_startup".into());
    if let Some(name) = encoder_name(device.identity().vendor, settings.video_codec()) {
        diagnostics.encoder_attempts.push(name.into());
    }
    let directory = probe_directory(temporary_directory)?;
    let path = directory.path().join("probe.mp4");
    let mut encoder = settings
        .clone()
        .video_only(path.clone())
        .gpu_input(GpuInputConfig { device })
        .create()?;
    for pts in 0..4 {
        diagnostics.stage = Some("surface_allocation".into());
        let surface = encoder
            .allocate_gpu_frame()?
            .ok_or_else(|| probe_error("startup encoder exhausted its surface pool"))?;
        diagnostics.stage = Some("composition_probe".into());
        compose(pts, &surface)?;
        diagnostics.stage = Some("submission_probe".into());
        encoder.push_gpu_frame_at_pts(pts, surface)?;
    }
    finish_probe(encoder, &path, diagnostics)
}

#[cfg(windows)]
pub(crate) fn prepare_capture(
    config: &crate::DirectRecordingConfig,
    include_cursor: bool,
    follow: Option<snow_media::follow_mouse::FollowViewport>,
    diagnostics: &mut Negotiation,
) -> snow_capture::error::CaptureResult<
    Option<(
        snow_capture::gpu::GpuCaptureStream,
        snow_capture::gpu::GpuCapturedFrame,
    )>,
> {
    use snow_capture::gpu::GpuCaptureStream;
    let region = snow_capture::CaptureRegion {
        x: config.region.x,
        y: config.region.y,
        width: config.region.width,
        height: config.region.height,
    };
    let deadline = FirstFrameDeadline::continuous(&snow_capture::CaptureTarget::Region(region));
    diagnostics.capture_deadline = Some(deadline.clone());
    let captured = crate::capture_policy::try_recording_gpu_capture(
        config.capture_backend,
        &deadline,
        |backend| {
            diagnostics.stage = Some("capture_startup".into());
            let stream_config = crate::direct::capture::stream_config(config, include_cursor);
            let (stream, frame) = GpuCaptureStream::start_with_viewport(
                region,
                backend,
                stream_config,
                follow,
                deadline.clone(),
            )?;
            diagnostics.adapter = Some(stream.device().identity().description.clone());
            Ok((stream, frame))
        },
    )
    .inspect_err(first_frame::report_timeout);
    if matches!(captured, Ok(Some(_))) {
        diagnostics.capture_deadline = None;
    }
    captured
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_recording_export::{
        ExportExecutionMode, ExportFormat, StreamingEncoderConfig, VideoCodec,
    };

    #[test]
    fn encoder_probe_uses_supplied_directory_and_cleans_up() -> std::io::Result<()> {
        let fixture = tempfile::tempdir()?;
        let root = fixture.path().join("portable/temp");
        let dir = probe_directory(Some(&root))?;
        assert!(dir.path().starts_with(&root));
        std::fs::write(dir.path().join("probe.mp4"), b"video")?;
        drop(dir);
        assert!(std::fs::read_dir(root)?.next().is_none());
        Ok(())
    }

    #[test]
    fn encoder_probe_rejects_unavailable_scratch_without_redirecting() -> std::io::Result<()> {
        let fixture = tempfile::tempdir()?;
        let blocked = fixture.path().join("temp");
        std::fs::write(&blocked, b"keep")?;
        assert!(probe_directory(Some(&blocked)).is_err());
        assert_eq!(std::fs::read(blocked)?, b"keep");
        assert!(probe_directory(Some(Path::new(""))).is_err());
        Ok(())
    }

    fn settings(path: std::path::PathBuf) -> StreamingEncoderConfig {
        StreamingEncoderConfig {
            output_path: path,
            loop_animated_images: true,
            format: ExportFormat::Mp4,
            width: 16,
            height: 16,
            fps: 30,
            codec: VideoCodec::H264,
            execution_mode: ExportExecutionMode::SoftwareOnly,
            video: Default::default(),
            encode_threads: 1,
            audio: Vec::new(),
        }
    }

    #[cfg(windows)]
    #[test]
    #[ignore = "requires an offscreen D3D11 device and a native H.264 encoder"]
    fn hardware_probe_submits_composited_frames() -> anyhow::Result<()> {
        use crate::gpu::{Nv12Writer, shader::Graphics};
        use snow_d3d11::SharedDevice;
        use windows::Win32::Graphics::Direct3D11::*;
        use windows::Win32::Graphics::Dxgi::Common::DXGI_FORMAT_R8G8B8A8_UNORM;
        use windows::Win32::Graphics::Dxgi::{CreateDXGIFactory1, IDXGIFactory1};
        use windows::core::Interface;

        let factory: IDXGIFactory1 = unsafe { CreateDXGIFactory1()? };
        let adapter = unsafe { factory.EnumAdapters1(0)? }.cast()?;
        let device = SharedDevice::create(&adapter)?;
        // The software fixture's 16x16 frames are below AMF's supported encode size.
        let size = (128, 128);
        let texture = device.texture(
            size.0,
            size.1,
            DXGI_FORMAT_R8G8B8A8_UNORM,
            (D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET).0 as u32,
        )?;
        let video = Nv12Writer::new(Graphics::new(&device)?)?;
        // A smaller input fits the allocation but leaves visible pixels unwritten.
        let undersized = device.texture(
            size.0 - 2,
            size.1,
            DXGI_FORMAT_R8G8B8A8_UNORM,
            D3D11_BIND_SHADER_RESOURCE.0 as u32,
        )?;
        let directory = tempfile::tempdir()?;
        let mut config = settings(directory.path().join("unused.mp4"));
        config.width = size.0;
        config.height = size.1;
        config.execution_mode = ExportExecutionMode::HardwarePreferred;
        let mut diagnostics = Negotiation::default();
        probe_encoder(
            &StreamingEncoder::builder(config),
            Some(directory.path()),
            device.clone(),
            &mut diagnostics,
            |pts, output| {
                let _lock = device.lock();
                if pts == 0 {
                    assert!(video.convert(&undersized, output).is_err());
                }
                let pixels = [pts as u8 * 50, 32, 210, 255].repeat((size.0 * size.1) as usize);
                unsafe {
                    device.context().UpdateSubresource(
                        texture.raw(),
                        0,
                        None,
                        pixels.as_ptr().cast(),
                        size.0 * 4,
                        0,
                    )
                };
                video.convert(&texture, output)
            },
        )?;
        assert!(diagnostics.stage.is_none());
        assert_eq!(diagnostics.encoder_attempts.len(), 1);
        // Probe media never publishes to the caller's recording destination.
        assert_eq!(std::fs::read_dir(directory.path())?.count(), 0);
        Ok(())
    }

    #[test]
    fn startup_fallback_preserves_stage_adapter_and_attempts_in_capture_report() {
        let mut diagnostics = Negotiation {
            adapter: Some("test adapter".into()),
            encoder_attempts: vec!["hardware".into()],
            stage: Some("composition_probe".into()),
            ..Default::default()
        };
        assert!(
            diagnostics
                .fallback::<()>(Err(probe_error("injected composition failure")))
                .unwrap()
                .is_none()
        );
        let mut report = StreamingEncoderReport {
            video_encoder: "h264_mf".into(),
            used_hardware_video_encoder: true,
            ..Default::default()
        };
        diagnostics.apply(&mut report);
        assert!(!report.hardware_fallback);
        assert_eq!(report.startup.adapter.as_deref(), Some("test adapter"));
        assert_eq!(report.startup.encoder_attempts, ["hardware", "h264_mf"]);
        assert_eq!(
            report.startup.fallback_stage.as_deref(),
            Some("composition_probe")
        );
        assert!(
            report
                .startup
                .fallback_reason
                .unwrap()
                .contains("injected composition failure")
        );
        assert_eq!(report.recovery_count, 0);
        assert!(report.recovery_reason.is_none());
    }

    #[test]
    fn terminal_errors_never_trigger_startup_fallback() {
        for cause in [
            ScreenRecorderError::ExportCanceled,
            ScreenRecorderError::PermissionDenied(crate::MediaPermission::Screen),
            snow_capture::error::CaptureError::Canceled.into(),
            snow_capture::error::CaptureError::InvalidTarget("invalid region".into()).into(),
        ] {
            let mut diagnostics = Negotiation::default();
            assert!(diagnostics.fallback::<()>(Err(cause)).is_err());
            assert!(diagnostics.reason.is_none());
        }
    }

    #[cfg(windows)]
    #[test]
    fn first_frame_recording_fallback_inherits_only_pending_capture_deadline() {
        let original = FirstFrameDeadline::continuous(&snow_capture::CaptureTarget::PrimaryMonitor);
        let mut negotiation = Negotiation {
            capture_deadline: Some(original.clone()),
            ..Default::default()
        };
        assert!(
            negotiation
                .fallback::<()>(Err(snow_capture::error::CaptureError::AccessLost.into()))
                .unwrap()
                .is_none()
        );
        assert_eq!(
            negotiation.take_capture_deadline().unwrap().expires_at(),
            original.expires_at()
        );
        negotiation.capture_deadline = Some(original.clone());
        assert!(negotiation.fallback::<()>(Ok(None)).unwrap().is_none());
        assert_eq!(
            negotiation.take_capture_deadline().unwrap().expires_at(),
            original.expires_at()
        );
        negotiation.capture_deadline = Some(original);
        assert!(
            negotiation
                .fallback::<()>(Err(probe_error("compositor failed")))
                .unwrap()
                .is_none()
        );
        assert!(negotiation.take_capture_deadline().is_none());
    }

    #[test]
    fn packet_probe_requires_encoded_media_and_clears_stage_only_after_success() {
        let directory = tempfile::tempdir().unwrap();
        for frames in [0, 4] {
            let path = directory.path().join(format!("probe-{frames}.mp4"));
            let mut encoder = StreamingEncoder::builder(settings(path.clone()))
                .software_only()
                .create()
                .unwrap();
            for pts in 0..frames {
                encoder
                    .push_raster_rgba_frame_at_pts(pts, vec![pts as u8 * 50; 16 * 16 * 4].into())
                    .unwrap();
            }
            let mut diagnostics = Negotiation::default();
            let result = finish_probe(encoder, &path, &mut diagnostics);
            assert_eq!(result.is_ok(), frames > 0);
            assert_eq!(
                diagnostics.stage.as_deref(),
                (frames == 0).then_some("packet_probe")
            );
        }
    }
}
