//! RGB differences are determined before quantization, so replacing a local
//! palette cannot invalidate unchanged pixels or turn a small update into a
//! complete image. FFmpeg still owns packet timing, looping and publication.

use std::borrow::Cow;

use ffmpeg_next as ffmpeg;

use crate::animation::RgbaFrame;
use crate::error::{RecordingExportError, Result};

mod palette;
mod update;

use palette::{GifPalette, Histogram};
use update::{GifCanvas, GifUpdate};

/// GIF's muxer consumes complete GIF packets and needs no opened FFmpeg encoder.
/// Describe their decoded canvas independently of the RGBA input transport.
pub(crate) fn muxer_parameters(width: u32, height: u32) -> Result<ffmpeg::codec::Parameters> {
    if width == 0 || height == 0 || width > u32::from(u16::MAX) || height > u32::from(u16::MAX) {
        return Err(RecordingExportError::InvalidConfig(
            "GIF dimensions must fit in 16 bits".into(),
        ));
    }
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
    Ok(parameters)
}

pub(crate) struct GifEncoder {
    canvas: GifCanvas,
    histogram: Histogram,
    palette: GifPalette,
    writer: Option<GifWriter>,
}

impl GifEncoder {
    pub(crate) fn new(quality: u8) -> Self {
        Self {
            canvas: GifCanvas::default(),
            histogram: Histogram::default(),
            palette: GifPalette::new(quality),
            writer: None,
        }
    }

    pub(crate) fn encode(&mut self, input: &RgbaFrame<'_>) -> Result<ffmpeg::Packet> {
        let update = self.canvas.analyze(input, &mut self.histogram);
        if update.is_some() {
            self.palette.select(&mut self.histogram);
        }
        // The first image covers the whole canvas and defines the global table.
        let writer = match &mut self.writer {
            Some(writer) => writer,
            None => self
                .writer
                .insert(GifWriter::new(input.dimensions(), self.palette.colors())?),
        };
        let packet = writer.write(update.as_ref(), &mut self.palette)?;
        if let Some(delta) = update {
            delta.commit();
        }
        Ok(packet)
    }
}

/// The header and its global color table are fixed for the stream. The
/// quantizer may later choose a different set of colors for any one image.
struct GifWriter {
    encoder: gif::Encoder<Vec<u8>>,
    global: Vec<[u8; 3]>,
    indexed: Vec<u8>,
}

impl GifWriter {
    fn new((width, height): (usize, usize), colors: &[[u8; 3]]) -> Result<Self> {
        debug_assert!((1..=255).contains(&colors.len()));
        let mut global = Vec::with_capacity(colors.len() + 1);
        global.extend_from_slice(colors);
        global.push([0; 3]); // Reserved for transparent gaps and future holds.
        let encoder = gif::Encoder::new(
            Vec::new(),
            width as u16,
            height as u16,
            global.as_flattened(),
        )
        .map_err(encode_error)?;
        Ok(Self {
            encoder,
            global,
            indexed: Vec::new(),
        })
    }

    fn write(
        &mut self,
        update: Option<&GifUpdate<'_>>,
        palette: &mut GifPalette,
    ) -> Result<ffmpeg::Packet> {
        let transparent = self.global.len() - 1;
        let mut frame = gif::Frame {
            dispose: gif::DisposalMethod::Keep,
            transparent: Some(transparent as u8),
            ..gif::Frame::default()
        };
        if let Some(delta) = update {
            frame.left = delta.columns.start as u16;
            frame.top = delta.rows.start as u16;
            frame.width = delta.columns.len() as u16;
            frame.height = delta.rows.len() as u16;
            if palette.colors() == &self.global[..transparent] {
                delta.write_indices(&mut self.indexed, transparent as u8, |rgb| {
                    palette.index(rgb)
                });
            } else {
                frame.transparent = delta.has_gaps.then_some(0);
                frame.palette = Some(local_color_table(delta, palette, &mut self.indexed));
            }
        } else {
            // A timed transparent pixel keeps the last displayed image,
            // including after a frame that used a local table.
            frame.width = 1;
            frame.height = 1;
            self.indexed.clear();
            self.indexed.push(transparent as u8);
        }
        frame.buffer = Cow::Borrowed(&self.indexed);
        self.encoder.write_frame(&frame).map_err(encode_error)?;
        // The muxer inserts delays and the loop extension and writes the trailer.
        let packet = ffmpeg::Packet::copy(self.encoder.get_ref());
        self.encoder.get_mut().clear();
        Ok(packet)
    }
}

/// Assign local indices on first use while writing the rectangle. The active
/// quantizer's indices and cache remain valid for later frames. Local tables
/// live for one image, so only a rectangle with gaps needs a transparent slot.
fn local_color_table(
    update: &GifUpdate<'_>,
    palette: &mut GifPalette,
    output: &mut Vec<u8>,
) -> Vec<u8> {
    let mut mapping = [None; 256];
    let mut table = Vec::with_capacity(palette.colors().len() + 1);
    if update.has_gaps {
        table.push([0; 3]);
    }
    update.write_indices(output, 0, |rgb| {
        let index = usize::from(palette.index(rgb));
        *mapping[index].get_or_insert_with(|| {
            let local = table.len() as u8;
            table.push(palette.colors()[index]);
            local
        })
    });
    table.into_flattened()
}

fn encode_error(error: gif::EncodingError) -> RecordingExportError {
    RecordingExportError::Encode(format!("GIF frame encoding: {error}"))
}
