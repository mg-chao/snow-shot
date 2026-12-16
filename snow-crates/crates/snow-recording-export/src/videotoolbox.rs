//! FFmpeg frame ownership for CoreVideo surfaces. AVBufferRef owns the lease,
//! including while VideoToolbox asynchronously retains a submitted frame.
use crate::error::{RecordingExportError, Result};
use ffmpeg_next as ffmpeg;
use snow_media::{PixelFormat, macos::PixelBuffer};

pub(crate) fn configure(encoder: &mut ffmpeg::codec::encoder::video::Video, format: PixelFormat) {
    let pixel = if cfg!(feature = "hdr-encoding") && format == PixelFormat::P010 {
        crate::hdr::context(encoder, ffmpeg::color::TransferCharacteristic::SMPTE2084);
        ffmpeg::ffi::AVPixelFormat::AV_PIX_FMT_P010LE
    } else {
        crate::hdr::srgb_video_context(encoder);
        ffmpeg::ffi::AVPixelFormat::AV_PIX_FMT_NV12
    };
    unsafe { (*encoder.as_mut_ptr()).sw_pix_fmt = pixel };
}

/// Only completed, encoder-ready YUV surfaces cross the FFmpeg boundary.
pub(crate) fn frame(image: PixelBuffer) -> Result<ffmpeg::frame::Video> {
    let hdr = match image.format() {
        PixelFormat::Nv12 if image.is_srgb_nv12() => false,
        #[cfg(feature = "hdr-encoding")]
        PixelFormat::P010 if image.color() == snow_media::ColorDescription::HDR10 => true,
        _ => {
            return Err(RecordingExportError::InvalidConfig(
                "expected left-sited sRGB NV12 or BT.2020/PQ P010 video".into(),
            ));
        }
    };
    let size = image.size();
    unsafe extern "C" fn release(opaque: *mut std::ffi::c_void, _data: *mut u8) {
        unsafe {
            drop(Box::from_raw(opaque.cast::<PixelBuffer>()));
        }
    }
    unsafe {
        let native = image.native_buffer() as *const _ as *mut u8;
        let owner = Box::into_raw(Box::new(image));
        let buffer = ffmpeg::ffi::av_buffer_create(
            native,
            1,
            Some(release),
            owner.cast(),
            ffmpeg::ffi::AV_BUFFER_FLAG_READONLY,
        );
        if buffer.is_null() {
            drop(Box::from_raw(owner));
            return Err(RecordingExportError::Encode(
                "native frame reference allocation failed".into(),
            ));
        }
        let mut frame = ffmpeg::frame::Video::empty();
        let raw = frame.as_mut_ptr();
        (*raw).format = ffmpeg::ffi::AVPixelFormat::AV_PIX_FMT_VIDEOTOOLBOX as i32;
        (*raw).width = size.width as i32;
        (*raw).height = size.height as i32;
        (*raw).data[3] = native;
        (*raw).buf[0] = buffer;
        if hdr {
            crate::hdr::frame(&mut frame, true);
        } else {
            crate::hdr::srgb_video_frame(&mut frame);
        }
        Ok(frame)
    }
}
