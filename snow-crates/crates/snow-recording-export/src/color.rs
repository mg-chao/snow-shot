//! Color metadata for Snow Shot video and animation output.
use ffmpeg_next as ffmpeg;

pub(crate) fn context(
    encoder: &mut ffmpeg::codec::encoder::video::Video,
    transfer: ffmpeg::color::TransferCharacteristic,
) {
    encoder.set_color_transfer_characteristic(transfer);
    unsafe {
        let c = encoder.as_mut_ptr();
        (*c).color_range = ffmpeg::ffi::AVColorRange::AVCOL_RANGE_MPEG;
        (*c).colorspace = ffmpeg::ffi::AVColorSpace::AVCOL_SPC_BT709;
        (*c).color_primaries = ffmpeg::ffi::AVColorPrimaries::AVCOL_PRI_BT709;
        if left_sited(encoder.format()) {
            (*c).chroma_sample_location = ffmpeg::ffi::AVChromaLocation::AVCHROMA_LOC_LEFT;
        }
    }
}

// The only native VideoToolbox input is our left-sited NV12 surface.
fn left_sited(format: ffmpeg::format::Pixel) -> bool {
    crate::frame_converter::is_supported_yuv420(format)
        || format == ffmpeg::format::Pixel::VIDEOTOOLBOX
}

pub(crate) fn is_rgb(format: ffmpeg::format::Pixel) -> bool {
    unsafe {
        let desc = ffmpeg::ffi::av_pix_fmt_desc_get(format.into());
        !desc.is_null()
            && (*desc).flags
                & (ffmpeg::ffi::AV_PIX_FMT_FLAG_RGB as u64
                    | ffmpeg::ffi::AV_PIX_FMT_FLAG_PAL as u64)
                != 0
    }
}

pub(crate) fn frame(
    frame: &mut ffmpeg::frame::Video,
    transfer: ffmpeg::color::TransferCharacteristic,
) {
    unsafe {
        let f = frame.as_mut_ptr();
        (*f).color_range = if is_rgb(frame.format()) {
            ffmpeg::ffi::AVColorRange::AVCOL_RANGE_JPEG
        } else {
            ffmpeg::ffi::AVColorRange::AVCOL_RANGE_MPEG
        };
        (*f).colorspace = ffmpeg::ffi::AVColorSpace::AVCOL_SPC_BT709;
        (*f).color_primaries = ffmpeg::ffi::AVColorPrimaries::AVCOL_PRI_BT709;
        (*f).color_trc = transfer.into();
        if left_sited(frame.format()) {
            (*f).chroma_location = ffmpeg::ffi::AVChromaLocation::AVCHROMA_LOC_LEFT;
        }
    }
}
