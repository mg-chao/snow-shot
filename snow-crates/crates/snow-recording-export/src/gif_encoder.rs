//! RGB differences are determined before quantization, so replacing a local
//! palette cannot invalidate unchanged pixels or turn a small update into a
//! complete image. FFmpeg still owns packet timing, looping and publication.

use std::borrow::Cow;

use ffmpeg_next as ffmpeg;

use crate::error::{RecordingExportError, Result};
use crate::ffmpeg_util::validate_cpu_video_frame;
use crate::gif_palette::GifPalette;

/// GIF's muxer consumes complete GIF packets and needs no opened FFmpeg encoder.
/// Describe their decoded canvas independently of the RGB input transport.
pub(crate) fn muxer_parameters(width: u32, height: u32) -> ffmpeg::codec::Parameters {
    let mut parameters = ffmpeg::codec::Parameters::new();
    parameters.set_medium(ffmpeg::media::Type::Video);
    parameters.set_id(ffmpeg::codec::Id::GIF);
    // SAFETY: parameters owns this newly allocated codec parameter block.
    unsafe {
        let raw = parameters.as_mut_ptr();
        (*raw).width = width as i32;
        (*raw).height = height as i32;
        (*raw).format = ffmpeg::ffi::AVPixelFormat::AV_PIX_FMT_PAL8 as i32;
    }
    parameters
}

pub(crate) struct GifEncoder {
    palette: GifPalette,
    previous_rgb: Vec<u8>,
    indexed: Vec<u8>,
    writer: Option<gif::Encoder<Vec<u8>>>,
    global_palette: Vec<u8>,
}

impl GifEncoder {
    pub(crate) fn new(width: u32, height: u32, quality: u8) -> Result<Self> {
        if width == 0 || height == 0 || width > u32::from(u16::MAX) || height > u32::from(u16::MAX)
        {
            return Err(RecordingExportError::InvalidConfig(
                "GIF dimensions must fit in 16 bits".into(),
            ));
        }
        Ok(Self {
            palette: GifPalette::new(quality),
            previous_rgb: Vec::new(),
            indexed: Vec::new(),
            writer: None,
            global_palette: Vec::new(),
        })
    }

    pub(crate) fn encode(&mut self, rgb: &ffmpeg::frame::Video) -> Result<ffmpeg::Packet> {
        debug_assert_eq!(rgb.format(), ffmpeg::format::Pixel::RGB24);
        let input = validate_cpu_video_frame(rgb)?;
        let (width, height) = input.dimensions();
        // A repeated observation still needs its timing when callers preserve
        // every PTS. A transparent 1x1 image leaves the composed canvas intact.
        let (columns, rows) = self
            .palette
            .convert(&input, &mut self.indexed, &self.previous_rgb)
            .unwrap_or((0..1, 0..1));
        let palette = self.palette.rgb_palette();
        let transparent = (palette.len() / 3 - 1) as u8;
        if self.writer.is_none() {
            self.writer = Some(
                gif::Encoder::new(Vec::new(), width as u16, height as u16, &palette)
                    .map_err(encode_error)?,
            );
            self.global_palette = palette.clone();
        }
        let frame = gif::Frame {
            left: columns.start as u16,
            top: rows.start as u16,
            width: columns.len() as u16,
            height: rows.len() as u16,
            dispose: gif::DisposalMethod::Keep,
            transparent: Some(transparent),
            palette: (palette != self.global_palette).then_some(palette),
            buffer: Cow::Borrowed(&self.indexed),
            ..gif::Frame::default()
        };
        let writer = self.writer.as_mut().expect("initialized GIF writer");
        writer.write_frame(&frame).map_err(encode_error)?;
        // Each packet starts with a GCE; the first also carries the GIF header.
        // The muxer inserts delays and the loop extension and writes the trailer.
        let packet = ffmpeg::Packet::copy(writer.get_ref());
        writer.get_mut().clear();
        self.previous_rgb.resize(width * height * 3, 0);
        // Pixels outside the update rectangle were already equal in RGB.
        let bytes = columns.len() * 3;
        for y in rows {
            let target = (y * width + columns.start) * 3;
            self.previous_rgb[target..][..bytes]
                .copy_from_slice(&input.row(0, y)[columns.start * 3..][..bytes]);
        }
        Ok(packet)
    }
}

fn encode_error(error: gif::EncodingError) -> RecordingExportError {
    RecordingExportError::Encode(format!("GIF frame encoding: {error}"))
}
