//! Refcounted raster ownership for swscale's bounded row workers, without an input copy.
use std::sync::Arc;

use crate::error::{RecordingExportError, Result};
use crate::{ExportExecutionMode, ExportFormat, StreamingEncoderConfig, VideoCodec};
use ffmpeg::format::Pixel;
use ffmpeg_next as ffmpeg;
use snow_memory::RasterBuffer;

const YUV420_FORMATS: [Pixel; 2] = [Pixel::YUV420P, Pixel::NV12];

pub(crate) fn is_supported_yuv420(pixel: Pixel) -> bool {
    YUV420_FORMATS.contains(&pixel)
}

pub(crate) fn srgb_pixel_format(
    codec: ffmpeg::codec::Video,
    hint: Option<Pixel>,
    mode: ExportExecutionMode,
) -> Result<Pixel> {
    let hint = hint.filter(|&pixel| is_supported_yuv420(pixel));
    let Some(formats) = codec.formats() else {
        return Ok(hint.unwrap_or(Pixel::YUV420P));
    };
    let mut preferred = YUV420_FORMATS;
    if mode != ExportExecutionMode::SoftwareOnly {
        preferred.swap(0, 1);
    }
    let available: Vec<_> = formats.collect();
    hint.into_iter()
        .chain(preferred)
        .find(|pixel| available.contains(pixel))
        .ok_or_else(|| {
            RecordingExportError::InvalidConfig(
                "selected video encoder has no compatible sRGB 4:2:0 format".into(),
            )
        })
}

fn parallel_conversion((width, height): (u32, u32), cores: usize) -> bool {
    let pixels = u64::from(width) * u64::from(height);
    cores >= 6 && (1280 * 720..=4096 * 2160).contains(&pixels)
}

pub(crate) fn live_srgb_conversion_threads(config: &StreamingEncoderConfig, cores: usize) -> u8 {
    // Save CPU time on common 1080p24/30 recordings. At 1080p60 and
    // equivalent pixel rates, prioritize shorter frame submission times.
    const MIN_PIXELS_PER_SECOND: u64 = 1920 * 1080 * 60;
    if cfg!(all(target_os = "macos", target_arch = "aarch64"))
        && config.format == ExportFormat::Mp4
        && config.codec == VideoCodec::H264
        && parallel_conversion((config.width, config.height), cores)
        && u64::from(config.width) * u64::from(config.height) * u64::from(config.fps)
            >= MIN_PIXELS_PER_SECOND
    {
        // Leave CPU time for the software encoder and the capture worker.
        3
    } else {
        0
    }
}

pub(crate) struct OfflineConversionThreads {
    /// Opt in to software decoding for eligible codecs independently of scaling.
    pub software_decode: Option<u8>,
    pub source_scaler: u8,
    pub from_rgba: u8,
}

pub(crate) fn offline_conversion_threads(
    config: &StreamingEncoderConfig,
    source_format: ExportFormat,
    source: (u32, u32),
    cores: usize,
    hardware: bool,
) -> OfflineConversionThreads {
    // Zero selects the encoder's default converter. The dynamic decoder
    // scaler needs an explicit one to avoid automatic thread selection.
    let mut threads = OfflineConversionThreads {
        software_decode: None,
        source_scaler: 1,
        from_rgba: 0,
    };
    let output = (config.width, config.height);
    if cfg!(windows) {
        let workers = if cores >= 12 { 4 } else { 2 };
        if config.format == ExportFormat::Mp4 {
            // Even small MP4 exports benefit from avoiding device readback.
            if cores >= 6 && u64::from(source.0) * u64::from(source.1) <= 4096 * 2160 {
                threads.software_decode = Some(workers);
                threads.source_scaler = workers;
            }
            if parallel_conversion(output, cores) {
                threads.from_rgba = workers;
            }
        } else if config.format == ExportFormat::Gif
            && source_format == ExportFormat::Mp4
            && parallel_conversion(source, cores)
        {
            // Conversion to RGBA happens at source resolution before resizing.
            // Leave the reader's choice of hardware decoder intact.
            threads.source_scaler = workers;
        }
        return threads;
    }
    if !parallel_conversion(output, cores) {
        return threads;
    }
    if config.format != ExportFormat::Mp4 {
        // Parallelize decoded MP4 to RGBA for animated replay. The final
        // encoder still gets the original packed pixels at the requested PTS.
        if cfg!(all(target_os = "macos", target_arch = "aarch64"))
            && cores >= 8
            && config.format.is_animated_image()
        {
            threads.source_scaler = 4;
        }
        return threads;
    }
    if cfg!(all(target_os = "macos", target_arch = "aarch64")) {
        if !hardware && cores >= 8 {
            // The two conversions run sequentially. More workers on the
            // VideoToolbox path increase CPU use without speeding up export.
            threads.source_scaler = 4;
            threads.from_rgba = 4;
        } else if config.codec == VideoCodec::H264 {
            threads.from_rgba = 2;
        }
    }
    threads
}

/// Read the initialized context's worker setting. Zero/unknown automatic
/// settings remain unknown instead of being reported as zero active workers.
///
/// # Safety
/// `context` must refer to a live initialized SwsContext for the duration of this call.
pub(crate) unsafe fn swscale_thread_count(
    context: *const ffmpeg::ffi::SwsContext,
) -> Option<usize> {
    let mut count = 0i64;
    // SAFETY: the caller keeps the SwsContext alive; FFmpeg only reads options.
    let code = unsafe {
        ffmpeg::ffi::av_opt_get_int(
            context.cast_mut().cast(),
            c"threads".as_ptr(),
            0,
            &mut count,
        )
    };
    if code >= 0 && count > 0 {
        usize::try_from(count).ok()
    } else {
        None
    }
}

/// # Safety
/// `context` is a live, exclusively owned, initialized SwsContext.
pub(crate) unsafe fn configure_bt709_scaler(context: *mut ffmpeg::ffi::SwsContext) -> Result<()> {
    let code = unsafe {
        let matrix = ffmpeg::ffi::sws_getCoefficients(ffmpeg::ffi::SWS_CS_ITU709);
        ffmpeg::ffi::sws_setColorspaceDetails(context, matrix, 1, matrix, 0, 0, 1 << 16, 1 << 16)
    };
    if code < 0 {
        return Err(RecordingExportError::Encode(format!(
            "BT.709 conversion setup: {}",
            ffmpeg::Error::from(code)
        )));
    }
    Ok(())
}

pub(crate) struct FrameConverter {
    context: *mut ffmpeg::ffi::SwsContext,
    input: ffmpeg::frame::Video,
    width: u32,
    height: u32,
    output_format: ffmpeg::format::Pixel,
    left_sited: bool,
}

impl Drop for FrameConverter {
    fn drop(&mut self) {
        // SAFETY: this converter exclusively owns the context, including failed initialization.
        unsafe { ffmpeg::ffi::sws_freeContext(self.context) };
    }
}

unsafe extern "C" fn release_raster(opaque: *mut std::ffi::c_void, _: *mut u8) {
    // SAFETY: bind_input transfers one Arc into the AVBuffer. FFmpeg invokes
    // this callback exactly once, after the last AVBufferRef is released.
    drop(unsafe { Arc::from_raw(opaque.cast::<RasterBuffer>()) });
}

impl FrameConverter {
    pub(crate) fn use_bt709(&mut self) -> Result<()> {
        unsafe { configure_bt709_scaler(self.context) }
    }

    pub(crate) fn thread_count(&self) -> Option<usize> {
        // SAFETY: this converter owns its initialized context.
        unsafe { swscale_thread_count(self.context) }
    }

    pub(crate) fn new(
        width: u32,
        height: u32,
        pixel: ffmpeg::format::Pixel,
        threads: u8,
    ) -> Result<Self> {
        Self::create(width, height, pixel, threads, false)
    }

    pub(crate) fn bt709_420(
        width: u32,
        height: u32,
        pixel: ffmpeg::format::Pixel,
        threads: u8,
    ) -> Result<Self> {
        if !width.is_multiple_of(2) || !height.is_multiple_of(2) || !is_supported_yuv420(pixel) {
            return Err(RecordingExportError::InvalidConfig(
                "BT.709 recording conversion requires even-sized 8-bit 4:2:0 video".into(),
            ));
        }
        let mut converter = Self::create(width, height, pixel, threads, true)?;
        converter.use_bt709()?;
        Ok(converter)
    }

    fn create(
        width: u32,
        height: u32,
        pixel: ffmpeg::format::Pixel,
        threads: u8,
        left_sited: bool,
    ) -> Result<Self> {
        use ffmpeg::software::scaling::Flags;
        if width == 0
            || height == 0
            || width > i32::MAX as u32 / 4
            || height > i32::MAX as u32
            || !(1..=4).contains(&threads)
        {
            return Err(RecordingExportError::InvalidConfig(
                "invalid frame converter geometry or worker count".into(),
            ));
        }
        // SAFETY: all options are initialized before use; Drop releases the context on error.
        unsafe {
            let context = ffmpeg::ffi::sws_alloc_context();
            if context.is_null() {
                return Err(RecordingExportError::Encode(
                    "failed to allocate frame converter".into(),
                ));
            }
            let result = Self {
                context,
                input: ffmpeg::frame::Video::empty(),
                width,
                height,
                output_format: pixel,
                left_sited,
            };
            let rgba: ffmpeg::ffi::AVPixelFormat = ffmpeg::format::Pixel::RGBA.into();
            let output: ffmpeg::ffi::AVPixelFormat = pixel.into();
            // Average full-resolution chroma over a two-pixel footprint
            // centered on the even column, halfway between rows. This gives
            // horizontal [1 2 1]/4 and vertical [1 1]/2 like the GPU writers.
            let flags = if left_sited {
                (*context).dst_h_chr_pos = 0;
                (*context).dst_v_chr_pos = 128;
                Flags::AREA | Flags::FULL_CHR_H_INP
            } else {
                Flags::BICUBIC
            };
            for (key, value) in [
                (c"srcw", i64::from(width)),
                (c"srch", i64::from(height)),
                (c"dstw", i64::from(width)),
                (c"dsth", i64::from(height)),
                (c"src_format", rgba as i64),
                (c"dst_format", output as i64),
                (c"sws_flags", i64::from(flags.bits())),
                (c"threads", i64::from(threads)),
            ] {
                let code = ffmpeg::ffi::av_opt_set_int(context.cast(), key.as_ptr(), value, 0);
                if code < 0 {
                    return Err(RecordingExportError::Encode(format!(
                        "frame converter option {key:?}: {}",
                        ffmpeg::Error::from(code)
                    )));
                }
            }
            let code =
                ffmpeg::ffi::sws_init_context(context, std::ptr::null_mut(), std::ptr::null_mut());
            if code < 0 {
                return Err(RecordingExportError::Encode(format!(
                    "frame converter initialization: {}",
                    ffmpeg::Error::from(code)
                )));
            }
            Ok(result)
        }
    }

    fn bind_input(&mut self, pixels: Arc<RasterBuffer>) -> Result<()> {
        let data = pixels.as_ptr().cast_mut();
        let len = pixels.len();
        let opaque = Arc::into_raw(pixels).cast_mut().cast();
        // SAFETY: the AVBuffer owns the raster through its Arc callback. Its
        // initialized SIMD padding is part of len. READONLY prevents FFmpeg
        // from treating this shared input as writable storage.
        unsafe {
            let buffer = ffmpeg::ffi::av_buffer_create(
                data,
                len,
                Some(release_raster),
                opaque,
                ffmpeg::ffi::AV_BUFFER_FLAG_READONLY,
            );
            if buffer.is_null() {
                release_raster(opaque, data);
                return Err(RecordingExportError::Encode(
                    "failed to retain conversion raster".into(),
                ));
            }
            ffmpeg::ffi::av_frame_unref(self.input.as_mut_ptr());
            let frame = &mut *self.input.as_mut_ptr();
            frame.format = ffmpeg::ffi::AVPixelFormat::AV_PIX_FMT_RGBA as i32;
            frame.width = self.width as i32;
            frame.height = self.height as i32;
            frame.buf[0] = buffer;
            frame.data[0] = data;
            frame.linesize[0] = (self.width * 4) as i32;
            frame.extended_data = frame.data.as_mut_ptr();
        }
        Ok(())
    }

    pub(crate) fn convert(
        &mut self,
        pixels: RasterBuffer,
        output: &mut ffmpeg::frame::Video,
    ) -> Result<RasterBuffer> {
        let required = (self.width as usize)
            .checked_mul(self.height as usize)
            .and_then(|n| n.checked_mul(4))
            .and_then(|n| n.checked_add(ffmpeg::ffi::AV_INPUT_BUFFER_PADDING_SIZE as usize));
        if required.is_none_or(|required| pixels.len() < required)
            || output.format() != self.output_format
            || (output.width(), output.height()) != (self.width, self.height)
        {
            return Err(RecordingExportError::InvalidConfig(
                "invalid owned frame conversion layout".into(),
            ));
        }
        let owner = Arc::new(pixels);
        self.bind_input(Arc::clone(&owner))?;
        let converted = self.scale(&self.input, output);
        // SAFETY: the slice workers have joined and the converter owns the frame.
        unsafe { ffmpeg::ffi::av_frame_unref(self.input.as_mut_ptr()) };
        converted?;
        // Never recycle storage while a foreign reference could still read it.
        Arc::try_unwrap(owner).map_err(|_| {
            RecordingExportError::Encode(
                "frame converter retained its input after completion".into(),
            )
        })
    }

    /// Convert a frame that already has FFmpeg-owned storage, such as a decoded RGBA plane.
    pub(crate) fn convert_frame(
        &mut self,
        input: &ffmpeg::frame::Video,
        output: &mut ffmpeg::frame::Video,
    ) -> Result<()> {
        crate::ffmpeg_util::validate_rgba_frame(input)?;
        self.scale(input, output)
    }

    fn scale(&self, input: &ffmpeg::frame::Video, output: &mut ffmpeg::frame::Video) -> Result<()> {
        let context = self.context;
        // SAFETY: both frames have refcounted buffers and this context is exclusively owned.
        // sws_scale_frame joins its workers before returning. frame_end releases any
        // input retained when sws_frame_start failed partway through initialization.
        let code = unsafe {
            let result = ffmpeg::ffi::sws_scale_frame(context, output.as_mut_ptr(), input.as_ptr());
            ffmpeg::ffi::sws_frame_end(context);
            result
        };
        if code < 0 {
            return Err(RecordingExportError::Encode(format!(
                "frame conversion: {}",
                ffmpeg::Error::from(code)
            )));
        }
        if self.left_sited {
            correct_border(input, output);
        }
        Ok(())
    }
}

// swscale renormalizes the truncated first footprint instead of replicating
// column zero. Extremely small images also truncate the interior filter.
// Leave the vectorized, threaded converter responsible for all other samples.
fn correct_border(input: &ffmpeg::frame::Video, output: &mut ffmpeg::frame::Video) {
    use ffmpeg::format::Pixel;
    let width = input.width() as usize;
    let height = input.height() as usize;
    let columns = if width < 6 || height < 4 { width } else { 2 };
    let stride = input.stride(0);
    for (y, rows) in input.data(0).chunks_exact(2 * stride).enumerate() {
        let (a, b) = rows.split_at(stride);
        for x in (0..columns).step_by(2) {
            let chroma = snow_media::color::left_sited_chroma([a, b], x);
            for (c, sample) in chroma.into_iter().enumerate() {
                let (plane, index) = match output.format() {
                    Pixel::NV12 => (1, x + c),
                    _ => (1 + c, x / 2),
                };
                let row = y * output.stride(plane);
                output.data_mut(plane)[row + index] = sample.round() as u8;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[cfg(windows)]
    #[test]
    fn mp4_source_and_output_workers_follow_their_own_pixel_counts() {
        let mut config = StreamingEncoderConfig::mp4("test.mp4".into(), 960, 540, 60);
        for (cores, expected) in [(5, 1), (6, 2), (11, 2), (12, 4)] {
            for hardware in [false, true] {
                for size in [(448, 280), (1200, 720), (3840, 2160)] {
                    let workers = offline_conversion_threads(
                        &config,
                        ExportFormat::Mp4,
                        size,
                        cores,
                        hardware,
                    );
                    assert_eq!(workers.software_decode, (expected > 1).then_some(expected));
                    assert_eq!((workers.source_scaler, workers.from_rgba), (expected, 0));
                }
            }
        }
        config.width = 1920;
        config.height = 1080;
        let workers =
            offline_conversion_threads(&config, ExportFormat::Mp4, (5120, 2880), 12, false);
        assert_eq!((workers.source_scaler, workers.from_rgba), (1, 4));
    }

    #[test]
    #[cfg(windows)]
    fn gif_replay_scales_large_mp4_sources_without_changing_the_decoder() {
        let mut config = StreamingEncoderConfig::mp4("test.gif".into(), 640, 360, 30);
        config.format = ExportFormat::Gif;
        for (format, size, cores, expected) in [
            (ExportFormat::Mp4, (1280, 720), 5, 1),
            (ExportFormat::Mp4, (1280, 720), 6, 2),
            (ExportFormat::Mp4, (1920, 1080), 12, 4),
            (ExportFormat::Mp4, (640, 360), 12, 1),
            (ExportFormat::Mp4, (5120, 2880), 12, 1),
            (ExportFormat::Gif, (1920, 1080), 12, 1),
        ] {
            let workers = offline_conversion_threads(&config, format, size, cores, false);
            assert_eq!(workers.source_scaler, expected);
            assert_eq!(workers.software_decode, None);
            assert_eq!(workers.from_rgba, 0);
        }
    }

    #[test]
    fn animation_replay_workers_only_apply_to_large_decoded_frames() {
        let mut config = StreamingEncoderConfig::mp4("test.mp4".into(), 1920, 1080, 60);
        for format in [ExportFormat::Gif, ExportFormat::Apng, ExportFormat::Webp] {
            config.format = format;
            config.width = 1920;
            assert_eq!(live_srgb_conversion_threads(&config, 8), 0);
            let workers =
                offline_conversion_threads(&config, ExportFormat::Mp4, (1920, 1080), 8, false);
            let apple_silicon = cfg!(all(target_os = "macos", target_arch = "aarch64"));
            let windows_gif = cfg!(windows) && format == ExportFormat::Gif;
            let expected = if windows_gif { 2 } else { 1 };
            assert_eq!(
                workers.source_scaler,
                if apple_silicon { 4 } else { expected }
            );
            assert_eq!(workers.from_rgba, 0);
            assert_eq!(
                offline_conversion_threads(&config, ExportFormat::Mp4, (1920, 1080), 6, false)
                    .source_scaler,
                expected
            );
            config.width = 640;
            assert_eq!(
                offline_conversion_threads(&config, ExportFormat::Mp4, (1920, 1080), 8, false)
                    .source_scaler,
                expected
            );
        }
    }

    #[cfg(all(target_os = "macos", target_arch = "aarch64"))]
    #[test]
    fn mp4_workers_follow_the_opened_encoder_and_cpu_budget() {
        let mut config = StreamingEncoderConfig::mp4("test.mp4".into(), 1920, 1080, 60);
        config.execution_mode = ExportExecutionMode::HardwarePreferred;
        let offline = |config: &StreamingEncoderConfig, cores, hardware| {
            let workers = offline_conversion_threads(
                config,
                ExportFormat::Mp4,
                (config.width, config.height),
                cores,
                hardware,
            );
            (workers.source_scaler, workers.from_rgba)
        };
        assert_eq!(offline(&config, 8, true), (1, 2));
        assert_eq!(offline(&config, 8, false), (4, 4));
        assert_eq!(offline(&config, 4, false), (1, 0));
        assert_eq!(live_srgb_conversion_threads(&config, 8), 3);
        assert_eq!(live_srgb_conversion_threads(&config, 4), 0);
        config.codec = VideoCodec::H265;
        assert_eq!(offline(&config, 8, true), (1, 0));
        assert_eq!(offline(&config, 8, false), (4, 4));
        assert_eq!(live_srgb_conversion_threads(&config, 8), 0);
        (config.width, config.height) = (640, 360);
        assert_eq!(offline(&config, 8, false), (1, 0));
    }

    #[cfg(all(target_os = "macos", target_arch = "aarch64"))]
    #[test]
    fn live_srgb_workers_follow_the_coded_pixel_rate() {
        for (width, height, fps, expected) in [
            (1280, 720, 60, 0),
            (1920, 1080, 24, 0),
            (1920, 1080, 30, 0),
            (2560, 1440, 30, 0),
            (1920, 1080, 59, 0),
            (1920, 1080, 60, 3),
            (1080, 1920, 60, 3),
            (3840, 2160, 15, 3),
            (3840, 2160, 24, 3),
            (4096, 2160, 60, 3),
            (4096, 2162, 60, 0),
        ] {
            let config = StreamingEncoderConfig::mp4("test.mp4".into(), width, height, fps);
            assert_eq!(
                live_srgb_conversion_threads(&config, 6),
                expected,
                "{width}x{height} at {fps} fps"
            );
        }
    }

    #[test]
    fn bt709_420_rejects_ten_bit_conversion() {
        for format in [Pixel::YUV420P10LE, Pixel::P010LE] {
            assert!(matches!(
                FrameConverter::bt709_420(32, 24, format, 1),
                Err(RecordingExportError::InvalidConfig(_))
            ));
        }
    }

    #[test]
    fn bt709_420_matches_reference_chroma_across_odd_strokes_edges_and_strides() {
        use ffmpeg::format::Pixel;
        for (w, h) in [
            (2, 2),
            (4, 6),
            (6, 4),
            (8, 2),
            (10, 10),
            (30, 6),
            (318, 190),
            (640, 360),
        ] {
            let mut input = ffmpeg::frame::Video::new(Pixel::RGBA, w, h);
            let stride = input.stride(0);
            let mut seed = 7u32;
            for row in input.data_mut(0).chunks_exact_mut(stride) {
                for pixel in row[..w as usize * 4].chunks_exact_mut(4) {
                    seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
                    pixel.copy_from_slice(&seed.to_le_bytes());
                    pixel[3] = 255;
                }
            }
            for format in YUV420_FORMATS {
                for threads in [1, 2, 3, 4] {
                    let mut converter = FrameConverter::bt709_420(w, h, format, threads).unwrap();
                    let mut output = ffmpeg::frame::Video::new(format, w, h);
                    converter.convert_frame(&input, &mut output).unwrap();
                    let rows = input.data(0).chunks_exact(stride).collect::<Vec<_>>();
                    for y in (0..h as usize).step_by(2) {
                        for x in (0..w as usize).step_by(2) {
                            let expected =
                                snow_media::color::left_sited_chroma([rows[y], rows[y + 1]], x);
                            for (c, expected) in expected.into_iter().enumerate() {
                                let (p, col) = match format {
                                    Pixel::NV12 => (1, x + c),
                                    _ => (c + 1, x / 2),
                                };
                                let row = &output.data(p)[y / 2 * output.stride(p)..];
                                let value = f32::from(row[col]);
                                assert!(
                                    (value - expected).abs() <= 1.0,
                                    "{w}x{h} {format:?} workers={threads} ({x},{y}) channel={c}: {value} vs {expected}"
                                );
                            }
                        }
                    }
                }
            }
        }
    }

    fn pixels(width: usize, height: usize) -> RasterBuffer {
        let mut pixels = RasterBuffer::from(vec![123; width * height * 4]);
        pixels.resize(
            pixels.len() + ffmpeg::ffi::AV_INPUT_BUFFER_PADDING_SIZE as usize,
            0,
        );
        pixels
    }

    #[test]
    fn conversion_recycles_exact_storage_and_releases_frame_references() {
        let mut converter =
            FrameConverter::new(640, 480, ffmpeg::format::Pixel::YUV420P, 4).unwrap();
        let mut output = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::YUV420P, 640, 480);
        let mut raster = pixels(640, 480);
        assert!(raster.is_page_backed());
        let address = raster.as_ptr();
        for value in [123, 80, 20] {
            raster[..640 * 480 * 4].fill(value);
            raster = converter.convert(raster, &mut output).unwrap();
            assert_eq!(raster.as_ptr(), address);
            assert!(raster[..640 * 480 * 4].iter().all(|&v| v == value));
            assert!(raster[640 * 480 * 4..].iter().all(|&v| v == 0));
            assert!(unsafe { (*converter.input.as_ptr()).buf[0].is_null() });
        }
    }

    #[test]
    fn foreign_frame_reference_keeps_raster_alive_after_converter_is_dropped() {
        let mut converter = FrameConverter::new(19, 13, ffmpeg::format::Pixel::NV12, 2).unwrap();
        let owner = Arc::new(pixels(19, 13));
        let weak = Arc::downgrade(&owner);
        let address = owner.as_ptr();
        converter.bind_input(owner).unwrap();
        let mut retained = ffmpeg::frame::Video::empty();
        unsafe {
            assert_eq!(
                ffmpeg::ffi::av_frame_ref(retained.as_mut_ptr(), converter.input.as_ptr()),
                0
            );
            assert_eq!(
                ffmpeg::ffi::av_frame_is_writable(converter.input.as_mut_ptr()),
                0
            );
        }
        drop(converter);
        assert!(weak.upgrade().is_some());
        assert_eq!(retained.data(0).as_ptr(), address);
        assert!(retained.data(0).iter().all(|&v| v == 123));
        drop(retained);
        assert!(weak.upgrade().is_none());
    }

    #[test]
    fn invalid_conversion_layout_does_not_poison_the_next_frame() {
        let mut converter = FrameConverter::new(19, 13, ffmpeg::format::Pixel::NV12, 2).unwrap();
        let mut output = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::NV12, 19, 13);
        assert!(
            converter
                .convert(RasterBuffer::zeroed(19 * 13 * 4), &mut output)
                .is_err()
        );
        let mut wrong = ffmpeg::frame::Video::new(ffmpeg::format::Pixel::RGBA, 19, 13);
        assert!(converter.convert(pixels(19, 13), &mut wrong).is_err());
        converter.convert(pixels(19, 13), &mut output).unwrap();
    }
}
