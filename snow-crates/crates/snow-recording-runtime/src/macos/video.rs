//! The recording worker owns conversion and its bounded leases. Only complete
//! NV12 surfaces are handed to the asynchronous native encoder.
use super::native_error;
use crate::{ScreenRecorderError, error::Result};
use snow_macos::{MacError, compositor::Nv12Writer};
use snow_media::{PixelFormat, geometry::PixelSize, macos::PixelBuffer};
use snow_memory::RasterBuffer;
use snow_recording_export::{
    ExportExecutionMode, ExportFormat, StreamingEncoder, StreamingEncoderConfig,
};

pub(super) enum VideoOutput {
    Nv12(Nv12Writer),
    CpuSdr(RasterBuffer),
}

impl VideoOutput {
    pub fn open(
        config: StreamingEncoderConfig,
        playback_source: bool,
    ) -> Result<(StreamingEncoder, Self)> {
        let mode = config.execution_mode;
        let mp4 = config.format == ExportFormat::Mp4;
        let size = PixelSize {
            width: config.width,
            height: config.height,
        };
        let mut builder = StreamingEncoder::builder(config);
        if playback_source {
            builder = builder.playback_source();
        }
        let needs_padding = mp4 && (size.width | size.height) & 1 != 0;
        if needs_padding {
            if mode == ExportExecutionMode::HardwareOnly {
                return Err(ScreenRecorderError::InvalidConfig(
                    "native NV12 input requires even dimensions".into(),
                ));
            }
            builder = builder.pad_animation_canvas();
        } else if mp4 && mode != ExportExecutionMode::SoftwareOnly {
            let native = Nv12Writer::new(size).map_err(native_error);
            let result = native.and_then(|writer| {
                Ok((
                    builder.clone().native_input(PixelFormat::Nv12).create()?,
                    Self::Nv12(writer),
                ))
            });
            if result.is_ok() || mode == ExportExecutionMode::HardwareOnly {
                return result;
            }
        }
        let builder = builder.software_only();
        let builder = if mp4 { builder.srgb_input() } else { builder };
        Ok((builder.create()?, Self::CpuSdr(RasterBuffer::new())))
    }

    pub fn is_cpu(&self) -> bool {
        matches!(self, Self::CpuSdr(_))
    }

    /// Return false on transient pool pressure. The caller can retry or
    /// supersede the image without committing its revision to the encoder.
    pub fn try_submit(
        &mut self,
        encoder: &mut StreamingEncoder,
        pts: u64,
        image: PixelBuffer,
    ) -> Result<bool> {
        match self {
            Self::Nv12(writer) => {
                let frame = match writer.convert(&image) {
                    Ok(frame) => frame,
                    Err(MacError::Timeout) => return Ok(false),
                    Err(error) => return Err(native_error(error)),
                };
                encoder.push_native_frame_at_pts(pts, frame)?;
            }
            Self::CpuSdr(pixels) => {
                let size = image.size();
                pixels.resize(size.width as usize * size.height as usize * 4, 0);
                image
                    .copy_packed(pixels, image.format() == PixelFormat::Bgra8)
                    .map_err(|error| ScreenRecorderError::Encode(error.to_string()))?;
                *pixels = encoder.push_raster_rgba_frame_at_pts(pts, std::mem::take(pixels))?;
            }
        }
        Ok(true)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_macos::compositor::Compositor;
    use snow_recording_export::{SoftwareH264Priority, VideoCodec};

    #[test]
    fn odd_animation_capture_preserves_srgb_canvas_without_native_surfaces() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = StreamingEncoderConfig::mp4(directory.path().join("odd.mp4"), 33, 25, 10);
        config.execution_mode = ExportExecutionMode::HardwareOnly;
        assert!(VideoOutput::open(config.clone(), true).is_err());
        config.execution_mode = ExportExecutionMode::HardwarePreferred;
        config.prefer_hardware_encoder = true;
        let (mut encoder, output) = VideoOutput::open(config.clone(), true).unwrap();
        assert!(output.is_cpu());
        encoder
            .push_rgba_frame_at_pts(0, &[160; 33 * 25 * 4])
            .unwrap();
        let report = encoder.finish_at_duration_ms(500).unwrap();
        let capture = report.playback_source.unwrap();
        assert_eq!(capture.path, config.output_path);
        capture.original.open_verified(&capture.path).unwrap();
        let clip =
            snow_recording_export::clip::ClipSource::open(&config.output_path, config.clone())
                .unwrap();
        assert_eq!(clip.canvas(), (33, 25));
    }

    #[test]
    #[ignore = "requires Metal and hardware VideoToolbox H.264"]
    fn full_nv12_pool_can_retry_without_admitting_an_extra_frame() {
        let directory = tempfile::tempdir().unwrap();
        let size = PixelSize::new(320, 240).unwrap();
        let config = StreamingEncoderConfig {
            output_path: directory.path().join("retry.mp4"),
            format: ExportFormat::Mp4,
            width: size.width,
            height: size.height,
            fps: 30,
            codec: VideoCodec::H264,
            prefer_hardware_encoder: true,
            execution_mode: ExportExecutionMode::HardwareOnly,
            software_h264_priority: SoftwareH264Priority::X264First,
            video: Default::default(),
            encode_threads: 1,
            audio: Vec::new(),
            loop_animated_images: false,
        };
        let (mut encoder, mut output) = VideoOutput::open(config, false).unwrap();
        let image = Compositor::new(size, PixelFormat::Bgra8, 2)
            .unwrap()
            .compose(&[], true)
            .unwrap();
        assert!(output.try_submit(&mut encoder, 0, image.clone()).unwrap());
        let VideoOutput::Nv12(writer) = &mut output else {
            panic!("expected native NV12 output");
        };
        // The pending first frame already holds one of the four leases.
        let held: Vec<_> = (0..3).map(|_| writer.convert(&image).unwrap()).collect();
        assert!(!output.try_submit(&mut encoder, 1, image.clone()).unwrap());
        drop(held);
        assert!(output.try_submit(&mut encoder, 1, image).unwrap());
        let report = encoder.finish_at_pts(2).unwrap();
        assert!(report.used_hardware_video_encoder);
        assert_eq!(report.encoded_frames, 2);
        assert_eq!(report.coalesced_frames, 0);
    }
}
