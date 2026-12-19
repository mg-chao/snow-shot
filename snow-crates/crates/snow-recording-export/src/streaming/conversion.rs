//! Select one conversion backend for the negotiated encoder layout. Changing
//! worker count must preserve the input color policy, including the default of zero.
use super::{ExportFormat, RecordingExportError, Result};
use crate::frame_converter::{
    FrameConverter, configure_bt709_scaler, is_supported_yuv420, swscale_thread_count,
};
use crate::output_scaler::OutputScaler;
use ffmpeg_next::{format::Pixel, frame::Video, software::scaling::Flags};
use snow_memory::RasterBuffer;

pub(super) enum Conversion {
    Surface,
    DirectRgba,
    Cpu {
        converter: CpuConverter,
        frame: Video,
    },
}

pub(super) enum CpuConverter {
    Scaler(OutputScaler),
    Frames(FrameConverter),
}

impl Conversion {
    pub(super) fn details(&self) -> (&'static str, Option<usize>) {
        match self {
            Self::Surface if cfg!(target_os = "macos") => ("native_surface", None),
            Self::Surface => ("d3d11_video_processor", None),
            Self::DirectRgba => ("direct_rgba", None),
            Self::Cpu { converter, .. } => converter.details(),
        }
    }
}

impl CpuConverter {
    pub(super) fn new(
        format: ExportFormat,
        width: u32,
        height: u32,
        pixel: Pixel,
        threads: u8,
    ) -> Result<Self> {
        // The matrix and sample grid are identical for sRGB and BT.709
        // transfer tags. Match both native writers even with zero workers.
        if format == ExportFormat::Mp4 && is_supported_yuv420(pixel) {
            return FrameConverter::bt709_420(width, height, pixel, threads.max(1))
                .map(Self::Frames);
        }
        if threads > 0 {
            let mut converter = FrameConverter::new(width, height, pixel, threads)?;
            if !format.is_animated_image() {
                converter.use_bt709()?;
            }
            return Ok(Self::Frames(converter));
        }
        let mut scaler = OutputScaler::get(
            Pixel::RGBA,
            width,
            height,
            pixel,
            width,
            height,
            Flags::BICUBIC,
        )
        .map_err(|error| RecordingExportError::Encode(format!("streaming scaler: {error}")))?;
        if !format.is_animated_image() {
            // SAFETY: the scaler exclusively owns this initialized context.
            unsafe { configure_bt709_scaler(scaler.as_mut_ptr())? };
        }
        Ok(Self::Scaler(scaler))
    }

    fn details(&self) -> (&'static str, Option<usize>) {
        match self {
            Self::Frames(converter) => ("owned_sws_scale_frame", converter.thread_count()),
            // SAFETY: the initialized context lives as long as the scaler.
            Self::Scaler(scaler) => ("legacy_sws_scale", unsafe {
                swscale_thread_count(scaler.as_ptr())
            }),
        }
    }

    pub(super) fn run(&mut self, frame: &Video, output: &mut Video) -> Result<()> {
        match self {
            Self::Frames(converter) => converter.convert_frame(frame, output),
            Self::Scaler(scaler) => scaler
                .run(frame, output)
                .map_err(|e| RecordingExportError::Encode(e.to_string())),
        }
    }

    pub(super) fn run_owned(
        &mut self,
        pixels: &mut RasterBuffer,
        output: &mut Video,
    ) -> Result<()> {
        match self {
            Self::Frames(converter) => {
                *pixels = converter.convert(std::mem::take(pixels), output)?;
                Ok(())
            }
            Self::Scaler(scaler) => scaler.run_owned_rgba(pixels, output),
        }
    }
}
