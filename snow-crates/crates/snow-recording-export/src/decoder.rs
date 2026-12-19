use crate::codec::configure_codec_threads;
use crate::config::{ExportExecutionMode, ExportPerformanceConfig};
use crate::error::{RecordingExportError as ScreenRecorderError, Result};
use ffmpeg::color::{Range, Space};
use ffmpeg::frame::Video;
use ffmpeg::software::scaling::Flags;
use ffmpeg_next as ffmpeg;
use std::{ffi::c_void, ptr};

pub(crate) struct SdrScaler {
    context: *mut ffmpeg::ffi::SwsContext,
}

impl Drop for SdrScaler {
    fn drop(&mut self) {
        // SAFETY: this converter exclusively owns the context.
        unsafe { ffmpeg::ffi::sws_free_context(&mut self.context) };
    }
}

impl SdrScaler {
    pub(crate) fn new(threads: u8) -> Result<Self> {
        // SAFETY: the dynamic frame API initializes and caches the scaler
        // from each frame's format, dimensions, range, matrix and chroma location.
        let context = unsafe { ffmpeg::ffi::sws_alloc_context() };
        if context.is_null() {
            return Err(ScreenRecorderError::Decode(
                "failed to allocate SDR scaler".into(),
            ));
        }
        // SAFETY: this new context is exclusively owned by the decoder.
        unsafe { (*context).threads = i32::from(threads) };
        Ok(Self { context })
    }

    fn colors(&self, frame: &Video) -> (Space, Range) {
        if crate::color::is_rgb(frame.format()) {
            return (Space::RGB, Range::JPEG);
        }
        let matrix = match frame.color_space() {
            Space::RGB | Space::Unspecified | Space::Reserved => Space::BT709,
            matrix => matrix,
        };
        let range = match frame.color_range() {
            Range::Unspecified => Range::MPEG,
            range => range,
        };
        (matrix, range)
    }

    pub(crate) fn convert(
        &mut self,
        frame: &Video,
        output: &mut Video,
        size: (u32, u32),
        filter: Flags,
    ) -> Result<()> {
        let (matrix, range) = self.colors(frame);
        let mut tagged;
        let input = if (frame.color_space(), frame.color_range()) != (matrix, range) {
            // Apply fallback tags to a temporary reference, leaving the decoder's
            // picture intact for other consumers and repeated observations.
            tagged = Video::empty();
            // SAFETY: tagged is empty and frame owns a live decoded picture.
            let code = unsafe { ffmpeg::ffi::av_frame_ref(tagged.as_mut_ptr(), frame.as_ptr()) };
            if code < 0 {
                return Err(ScreenRecorderError::Decode(
                    ffmpeg::Error::from(code).to_string(),
                ));
            }
            tagged.set_color_space(matrix);
            tagged.set_color_range(range);
            &tagged
        } else {
            frame
        };
        let mut flags = crate::output_scaler::recording_scale_flags(
            (input.width(), input.height()),
            size,
            filter,
        );
        if crate::frame_converter::is_supported_yuv420(input.format())
            && input.chroma_location() == ffmpeg::chroma::Location::Left
        {
            // Avoid the unscaled shortcut that duplicates each sample onto
            // two columns. Reconstruct odd columns between their even neighbors.
            flags |= Flags::FULL_CHR_H_INT | Flags::ACCURATE_RND;
        }
        Self::prepare_output(output, ffmpeg::format::Pixel::RGBA, size)?;
        output.set_color_space(Space::RGB);
        output.set_color_range(Range::JPEG);
        output.set_color_primaries(input.color_primaries());
        output.set_color_transfer_characteristic(input.color_transfer_characteristic());
        self.scale(input, output, flags)
    }

    pub(crate) fn resize_yuv(
        &mut self,
        input: &Video,
        output: &mut Video,
        target: ffmpeg::format::Pixel,
        size: (u32, u32),
    ) -> Result<()> {
        Self::prepare_output(output, target, size)?;
        crate::color::frame(output, input.color_transfer_characteristic());
        if (input.width(), input.height()) == size && input.format() == target {
            // Copy just the planes into writable output. The source may be a
            // clean resized picture reused across many progress updates.
            let code = unsafe { ffmpeg::ffi::av_frame_copy(output.as_mut_ptr(), input.as_ptr()) };
            if code < 0 {
                return Err(ScreenRecorderError::Decode(
                    ffmpeg::Error::from(code).to_string(),
                ));
            }
            return Ok(());
        }
        self.scale(input, output, Flags::AREA)
    }

    // Every conversion overwrites all visible planes. If the encoder still holds the
    // previous picture, release our reference without copying its pixels or properties.
    fn prepare_output(
        output: &mut Video,
        target: ffmpeg::format::Pixel,
        size: (u32, u32),
    ) -> Result<()> {
        // SAFETY: output owns a live frame. Only its shell is exclusively borrowed,
        // so reuse its buffers only when FFmpeg confirms exclusive ownership.
        if (output.width(), output.height()) == size
            && output.format() == target
            && unsafe { ffmpeg::ffi::av_frame_is_writable(output.as_mut_ptr()) } != 0
        {
            return Ok(());
        }
        // SAFETY: unref resets the shell and leaves any other references intact.
        unsafe { ffmpeg::ffi::av_frame_unref(output.as_mut_ptr()) };
        output.set_format(target);
        output.set_width(size.0);
        output.set_height(size.1);
        // SAFETY: the empty frame has a specified pixel format and dimensions.
        let code = unsafe { ffmpeg::ffi::av_frame_get_buffer(output.as_mut_ptr(), 0) };
        if code < 0 {
            return Err(ScreenRecorderError::Decode(
                ffmpeg::Error::from(code).to_string(),
            ));
        }
        Ok(())
    }

    fn scale(&mut self, input: &Video, output: &mut Video, flags: Flags) -> Result<()> {
        // SAFETY: both frames have live buffers and the destination and
        // dynamic context are exclusively borrowed for this synchronous call.
        let code = unsafe {
            (*self.context).flags = flags.bits() as u32;
            ffmpeg::ffi::sws_scale_frame(self.context, output.as_mut_ptr(), input.as_ptr())
        };
        if code < 0 {
            return Err(ScreenRecorderError::Decode(format!(
                "source SDR color conversion: {}",
                ffmpeg::Error::from(code)
            )));
        }
        Ok(())
    }
}

pub(crate) fn hardware_video_decode_allowed(mode: ExportExecutionMode) -> bool {
    matches!(
        mode,
        ExportExecutionMode::HardwarePreferred | ExportExecutionMode::HardwareOnly
    )
}

pub(crate) struct HardwareDecodeSelection {
    pub(crate) hw_pix_fmt: ffmpeg::ffi::AVPixelFormat,
}

pub(crate) struct HardwareDecodeState {
    pub(crate) device_ctx: *mut ffmpeg::ffi::AVBufferRef,
    pub(crate) _selection: Box<HardwareDecodeSelection>,
    pub(crate) hw_pixel_format: ffmpeg::format::Pixel,
}

impl Drop for HardwareDecodeState {
    fn drop(&mut self) {
        unsafe {
            if !self.device_ctx.is_null() {
                ffmpeg::ffi::av_buffer_unref(&mut self.device_ctx);
            }
        }
    }
}

pub(crate) struct SourceVideoDecoder<Decoder = ffmpeg::decoder::Video> {
    // Fields drop in declaration order. Codec shutdown joins decoding threads
    // before the hardware state's selection, referenced by AVCodecContext::opaque,
    // can be released.
    pub(crate) decoder: Decoder,
    pub(crate) hardware: Option<HardwareDecodeState>,
}

pub(crate) fn prepare_hardware_decoder_context(
    mut hardware: HardwareDecodeState,
    perf_config: &ExportPerformanceConfig,
    create_context: impl FnOnce() -> std::result::Result<ffmpeg::codec::context::Context, ffmpeg::Error>,
) -> Result<SourceVideoDecoder<ffmpeg::codec::context::Context>> {
    // Own the device before any fallible decoder setup. Both context creation and
    // codec opening can fail after native hardware resources have been allocated.
    let mut context = create_context().map_err(|err| {
        ScreenRecorderError::Export(format!(
            "failed to create source video decoder context: {err}"
        ))
    })?;
    configure_codec_threads(
        &mut context,
        perf_config.decode_threads,
        ffmpeg::codec::threading::Type::Frame,
    );
    unsafe {
        let device_ref = ffmpeg::ffi::av_buffer_ref(hardware.device_ctx);
        if device_ref.is_null() {
            return Err(ScreenRecorderError::Export(
                "failed to retain source video decoder device".into(),
            ));
        }
        let codec_ctx = context.as_mut_ptr();
        (*codec_ctx).get_format = Some(select_hardware_decoder_pixel_format);
        (*codec_ctx).opaque =
            hardware._selection.as_mut() as *mut HardwareDecodeSelection as *mut c_void;
        (*codec_ctx).hw_device_ctx = device_ref;
    }
    Ok(SourceVideoDecoder {
        decoder: context,
        hardware: Some(hardware),
    })
}

pub(crate) unsafe extern "C" fn select_hardware_decoder_pixel_format(
    codec_ctx: *mut ffmpeg::ffi::AVCodecContext,
    pixel_formats: *const ffmpeg::ffi::AVPixelFormat,
) -> ffmpeg::ffi::AVPixelFormat {
    if codec_ctx.is_null() || pixel_formats.is_null() {
        return ffmpeg::ffi::AVPixelFormat::AV_PIX_FMT_NONE;
    }

    let selection = unsafe { (*codec_ctx).opaque as *const HardwareDecodeSelection };
    if !selection.is_null() {
        let wanted = unsafe { (*selection).hw_pix_fmt };
        let mut current = pixel_formats;
        loop {
            let pixel_format = unsafe { *current };
            if pixel_format == ffmpeg::ffi::AVPixelFormat::AV_PIX_FMT_NONE {
                break;
            }
            if pixel_format == wanted {
                return wanted;
            }
            current = unsafe { current.add(1) };
        }
    }

    unsafe { ffmpeg::ffi::avcodec_default_get_format(codec_ctx, pixel_formats) }
}

pub(crate) fn preferred_hardware_decode_device_types() -> &'static [ffmpeg::ffi::AVHWDeviceType] {
    #[cfg(target_os = "windows")]
    {
        &[
            ffmpeg::ffi::AVHWDeviceType::AV_HWDEVICE_TYPE_D3D11VA,
            ffmpeg::ffi::AVHWDeviceType::AV_HWDEVICE_TYPE_DXVA2,
            ffmpeg::ffi::AVHWDeviceType::AV_HWDEVICE_TYPE_QSV,
        ]
    }
    #[cfg(target_os = "macos")]
    {
        &[ffmpeg::ffi::AVHWDeviceType::AV_HWDEVICE_TYPE_VIDEOTOOLBOX]
    }
    #[cfg(all(unix, not(target_os = "macos")))]
    {
        &[
            ffmpeg::ffi::AVHWDeviceType::AV_HWDEVICE_TYPE_VAAPI,
            ffmpeg::ffi::AVHWDeviceType::AV_HWDEVICE_TYPE_QSV,
            ffmpeg::ffi::AVHWDeviceType::AV_HWDEVICE_TYPE_CUDA,
        ]
    }
    #[cfg(not(any(target_os = "windows", target_os = "macos", unix)))]
    {
        &[]
    }
}

pub(crate) fn find_hardware_decoder_pixel_format(
    codec: ffmpeg::Codec,
    device_type: ffmpeg::ffi::AVHWDeviceType,
) -> Option<ffmpeg::ffi::AVPixelFormat> {
    let mut index = 0;
    loop {
        let config = unsafe { ffmpeg::ffi::avcodec_get_hw_config(codec.as_ptr(), index) };
        if config.is_null() {
            return None;
        }

        let config_ref = unsafe { &*config };
        let supports_device_ctx =
            (config_ref.methods & ffmpeg::ffi::AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX as i32) != 0;
        if supports_device_ctx && config_ref.device_type == device_type {
            return Some(config_ref.pix_fmt);
        }

        index += 1;
    }
}

pub(crate) fn try_open_hardware_video_decoder(
    parameters: &ffmpeg::codec::Parameters,
    perf_config: &ExportPerformanceConfig,
) -> Result<Option<SourceVideoDecoder>> {
    if !hardware_video_decode_allowed(perf_config.mode) {
        return Ok(None);
    }

    let Some(codec) = ffmpeg::codec::decoder::find(parameters.id()) else {
        return Ok(None);
    };

    for device_type in preferred_hardware_decode_device_types() {
        let Some(hw_pix_fmt) = find_hardware_decoder_pixel_format(codec, *device_type) else {
            continue;
        };

        let mut hardware = HardwareDecodeState {
            device_ctx: ptr::null_mut(),
            _selection: Box::new(HardwareDecodeSelection { hw_pix_fmt }),
            hw_pixel_format: ffmpeg::format::Pixel::from(hw_pix_fmt),
        };
        let create_status = unsafe {
            ffmpeg::ffi::av_hwdevice_ctx_create(
                &mut hardware.device_ctx,
                *device_type,
                ptr::null(),
                ptr::null_mut(),
                0,
            )
        };
        if create_status < 0 || hardware.device_ctx.is_null() {
            continue;
        }

        let SourceVideoDecoder {
            decoder: decode_context,
            hardware,
        } = prepare_hardware_decoder_context(hardware, perf_config, || {
            ffmpeg::codec::context::Context::from_parameters(parameters.clone())
        })?;

        let decoder = match decode_context
            .decoder()
            .open_as(codec)
            .and_then(|opened| opened.video())
        {
            Ok(decoder) => decoder,
            Err(_) => continue,
        };

        return Ok(Some(SourceVideoDecoder { decoder, hardware }));
    }

    Ok(None)
}

pub(crate) fn open_source_video_decoder(
    parameters: &ffmpeg::codec::Parameters,
    perf_config: &ExportPerformanceConfig,
    allow_hardware_decode: bool,
) -> Result<SourceVideoDecoder> {
    if allow_hardware_decode
        && let Some(decoder) = try_open_hardware_video_decoder(parameters, perf_config)?
    {
        return Ok(decoder);
    }

    let mut decode_context = ffmpeg::codec::context::Context::from_parameters(parameters.clone())
        .map_err(|err| {
        ScreenRecorderError::Export(format!(
            "failed to create source video decoder context: {err}"
        ))
    })?;
    configure_codec_threads(
        &mut decode_context,
        perf_config.decode_threads,
        ffmpeg::codec::threading::Type::Frame,
    );
    let decoder = decode_context.decoder().video().map_err(|err| {
        ScreenRecorderError::Export(format!("failed to open source video decoder: {err}"))
    })?;
    Ok(SourceVideoDecoder {
        decoder,
        hardware: None,
    })
}

pub(crate) fn normalize_decoded_video_frame<'a>(
    decoded: &'a mut ffmpeg::frame::Video,
    transferred: &'a mut ffmpeg::frame::Video,
    hw_state: Option<&HardwareDecodeState>,
) -> Result<&'a mut ffmpeg::frame::Video> {
    let Some(hw_state) = hw_state else {
        return Ok(decoded);
    };
    if decoded.format() != hw_state.hw_pixel_format {
        return Ok(decoded);
    }

    unsafe {
        ffmpeg::ffi::av_frame_unref(transferred.as_mut_ptr());
        let transfer_status =
            ffmpeg::ffi::av_hwframe_transfer_data(transferred.as_mut_ptr(), decoded.as_ptr(), 0);
        if transfer_status < 0 {
            return Err(ScreenRecorderError::Export(format!(
                "failed to transfer hardware-decoded video frame to system memory: {}",
                ffmpeg::Error::from(transfer_status)
            )));
        }

        let copy_props_status =
            ffmpeg::ffi::av_frame_copy_props(transferred.as_mut_ptr(), decoded.as_ptr());
        if copy_props_status < 0 {
            return Err(ScreenRecorderError::Export(format!(
                "failed to copy hardware-decoded video frame properties: {}",
                ffmpeg::Error::from(copy_props_status)
            )));
        }
    }

    Ok(transferred)
}

#[cfg(test)]
mod tests {
    use super::*;
    use ffmpeg::format::Pixel;

    #[test]
    fn yuv_output_reuses_exclusive_storage_and_discards_shared_contents() {
        let mut scaler = SdrScaler::new(1).unwrap();
        let size = (32, 16);
        let mut input = Video::new(Pixel::YUV420P, size.0, size.1);
        crate::color::frame(&mut input, ffmpeg::color::TransferCharacteristic::BT709);
        input.data_mut(0).fill(42);
        input.data_mut(1).fill(128);
        input.data_mut(2).fill(128);
        let mut output = Video::empty();
        let mut convert = |input: &Video, output: &mut Video| {
            scaler
                .resize_yuv(input, output, Pixel::YUV420P, size)
                .unwrap();
        };
        convert(&input, &mut output);
        let original = output.data(0).as_ptr();
        convert(&input, &mut output);
        assert_eq!(output.data(0).as_ptr(), original);

        output.set_pts(Some(17));
        let mut retained = Video::empty();
        // SAFETY: retain the allocated output in a separate, empty frame as the encoder does.
        let status = unsafe { ffmpeg::ffi::av_frame_ref(retained.as_mut_ptr(), output.as_ptr()) };
        assert_eq!(status, 0);
        input.data_mut(0).fill(200);
        convert(&input, &mut output);
        assert_ne!(output.data(0).as_ptr(), original);
        assert_eq!(output.pts(), None);
        assert_eq!(output.data(0)[0], 200);
        assert_eq!(retained.pts(), Some(17));
        assert_eq!(retained.data(0)[0], 42);
    }

    #[test]
    fn left_sited_yuv_resize_preserves_line_energy_and_chroma_phase() {
        let mut scaler = SdrScaler::new(1).unwrap();
        for format in [Pixel::YUV420P, Pixel::NV12] {
            let mut source = Video::new(format, 128, 64);
            crate::color::frame(&mut source, ffmpeg::color::TransferCharacteristic::BT709);
            let stride = source.stride(0);
            for row in source.data_mut(0).chunks_exact_mut(stride) {
                row.fill(16);
                row[21] = 216;
            }
            for plane in 1..source.planes() {
                source.data_mut(plane).fill(128);
            }
            let stride = source.stride(1);
            for row in source.data_mut(1).chunks_exact_mut(stride) {
                row[if format == Pixel::NV12 { 34 } else { 17 }] = 208;
            }
            for target in [Pixel::YUV420P, Pixel::NV12] {
                let mut output = Video::empty();
                scaler
                    .resize_yuv(&source, &mut output, target, (64, 32))
                    .unwrap();
                assert_eq!(output.chroma_location(), ffmpeg::chroma::Location::Left);
                assert_eq!(output.color_range(), Range::MPEG);
                assert_eq!(
                    output.color_transfer_characteristic(),
                    ffmpeg::color::TransferCharacteristic::BT709
                );
                assert_eq!(&output.data(0)[9..12], &[16, 116, 16]);
                // At 2:1 the left-sited destination center is 1/4 of a
                // source chroma step past the even sample. The impulse
                // thus contributes 3/8 and 1/8 to neighboring samples.
                let step = if target == Pixel::NV12 { 2 } else { 1 };
                let uv = [7, 8, 9, 10].map(|x| output.data(1)[x * step]);
                for (sample, expected) in uv.into_iter().zip([128, 158, 138, 128]) {
                    assert!(
                        sample.abs_diff(expected) <= 1,
                        "{format:?} to {target:?} {uv:?}"
                    );
                }
            }
        }
    }

    #[test]
    fn parallel_yuv_resize_preserves_visible_samples_across_worker_boundaries() {
        let mut serial = SdrScaler::new(1).unwrap();
        for threads in [2, 4] {
            let mut parallel = SdrScaler::new(threads).unwrap();
            for format in [Pixel::YUV420P, Pixel::NV12] {
                let mut input = Video::new(format, 1280, 722);
                crate::color::frame(&mut input, ffmpeg::color::TransferCharacteristic::BT709);
                for plane in 0..input.planes() {
                    for (i, byte) in input.data_mut(plane).iter_mut().enumerate() {
                        *byte = (i * 137 + i / 29 + plane * 47) as u8;
                    }
                }
                for target in [Pixel::YUV420P, Pixel::NV12] {
                    let size = (854, 482);
                    let mut expected = Video::empty();
                    let mut actual = Video::empty();
                    serial
                        .resize_yuv(&input, &mut expected, target, size)
                        .unwrap();
                    parallel
                        .resize_yuv(&input, &mut actual, target, size)
                        .unwrap();
                    let pixels = crate::ffmpeg_util::validate_cpu_video_frame(&expected).unwrap();
                    assert!(
                        pixels.matches(&actual),
                        "{format:?} to {target:?}, threads {threads}"
                    );
                }
            }
        }
    }

    #[test]
    fn parallel_sdr_conversion_preserves_every_visible_pixel() {
        // Include unaligned row widths, partial worker slices and high chroma contrast.
        let size = (1278, 722);
        let mut serial = SdrScaler::new(1).unwrap();
        let mut parallel = SdrScaler::new(4).unwrap();
        for format in [Pixel::YUV420P, Pixel::NV12] {
            let mut input = Video::new(format, size.0, size.1);
            crate::color::frame(
                &mut input,
                ffmpeg::color::TransferCharacteristic::IEC61966_2_1,
            );
            for plane in 0..input.planes() {
                for (i, byte) in input.data_mut(plane).iter_mut().enumerate() {
                    *byte = (i * 137 + i / 29 + plane * 47) as u8;
                }
            }
            let mut expected = Video::empty();
            let mut actual = Video::empty();
            serial
                .convert(&input, &mut expected, size, Flags::BILINEAR)
                .unwrap();
            parallel
                .convert(&input, &mut actual, size, Flags::BILINEAR)
                .unwrap();
            let row_bytes = size.0 as usize * 4;
            for (row, (a, b)) in expected
                .data(0)
                .chunks_exact(expected.stride(0))
                .zip(actual.data(0).chunks_exact(actual.stride(0)))
                .enumerate()
            {
                assert!(a[..row_bytes] == b[..row_bytes], "{format:?} row {row}");
            }
        }
    }
}
