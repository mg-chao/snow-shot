//! The recording worker owns conversion and its bounded leases. Only complete
//! NV12 or P010 surfaces are handed to the asynchronous native encoder.
use super::native_error;
use crate::{ScreenRecorderError, error::Result};
use snow_macos::{MacError, compositor::Nv12Writer};
use snow_media::{DynamicRange, PixelFormat, geometry::PixelSize, macos::PixelBuffer};
use snow_memory::RasterBuffer;
use snow_recording_export::{
    ExportExecutionMode, ExportFormat, StreamingEncoder, StreamingEncoderConfig,
};

pub(super) enum VideoOutput {
    Nv12(Nv12Writer),
    CpuSdr(RasterBuffer),
    #[cfg(feature = "hdr-encoding")]
    P010,
    #[cfg(feature = "hdr-encoding")]
    CpuHdr,
}

impl VideoOutput {
    pub fn open(
        config: StreamingEncoderConfig,
        range: DynamicRange,
        source: bool,
    ) -> Result<(StreamingEncoder, Self)> {
        let mode = config.execution_mode;
        let mp4 = config.format == ExportFormat::Mp4;
        if mode == ExportExecutionMode::HardwareOnly && config.format == ExportFormat::Avi {
            return Err(ScreenRecorderError::InvalidConfig(
                "native input requires hardware MP4".into(),
            ));
        }
        let size = PixelSize {
            width: config.width,
            height: config.height,
        };
        let mut builder = StreamingEncoder::builder(config);
        if source {
            builder = builder.recording_source();
        }
        if mp4 && mode != ExportExecutionMode::SoftwareOnly {
            let native = match range {
                #[cfg(feature = "hdr-encoding")]
                DynamicRange::Hdr => Ok((PixelFormat::P010, Self::P010)),
                _ => Nv12Writer::new(size)
                    .map(|writer| (PixelFormat::Nv12, Self::Nv12(writer)))
                    .map_err(native_error),
            };
            let result = native.and_then(|(format, output)| {
                Ok((builder.clone().native_input(format).create()?, output))
            });
            if result.is_ok() || mode == ExportExecutionMode::HardwareOnly {
                return result;
            }
        }
        let builder = builder.software_only();
        #[cfg(feature = "hdr-encoding")]
        if range == DynamicRange::Hdr {
            return Ok((builder.hdr10_cpu_input().create()?, Self::CpuHdr));
        }
        let builder = if mp4 { builder.srgb_input() } else { builder };
        Ok((builder.create()?, Self::CpuSdr(RasterBuffer::new())))
    }

    pub fn composition_format(&self) -> PixelFormat {
        match self {
            Self::Nv12(_) | Self::CpuSdr(_) => PixelFormat::Bgra8,
            #[cfg(feature = "hdr-encoding")]
            Self::P010 | Self::CpuHdr => PixelFormat::P010,
        }
    }

    pub fn is_cpu(&self) -> bool {
        match self {
            Self::CpuSdr(_) => true,
            #[cfg(feature = "hdr-encoding")]
            Self::CpuHdr => true,
            _ => false,
        }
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
            #[cfg(feature = "hdr-encoding")]
            Self::P010 => encoder.push_native_frame_at_pts(pts, image)?,
            #[cfg(feature = "hdr-encoding")]
            Self::CpuHdr => {
                let cpu = image
                    .to_cpu()
                    .map_err(|e| ScreenRecorderError::Encode(e.to_string()))?;
                encoder.push_cpu_hdr_frame_at_pts(pts, &cpu)?;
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
            prefer_hardware_h264: true,
            execution_mode: ExportExecutionMode::HardwareOnly,
            software_h264_priority: SoftwareH264Priority::X264First,
            video: Default::default(),
            encode_threads: 1,
            audio: Vec::new(),
            loop_animated_images: false,
        };
        let (mut encoder, mut output) =
            VideoOutput::open(config, DynamicRange::Sdr, false).unwrap();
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
