//! One exact delta per frame. FFmpeg's APNG muxer fills in the delays, frame
//! count and loop controls. Keep the composed canvas, without disposal trials.
use crate::animation::{changed_span, png_chunk};
use crate::error::{RecordingExportError, Result};
use crate::ffmpeg_util::validate_cpu_video_frame;
use ffmpeg_next as ffmpeg;
use std::ops::Range;
use zlib_rs::{DeflateConfig, ReturnCode, compress_bound, compress_slice};

pub(crate) fn muxer_parameters(width: u32, height: u32) -> Result<ffmpeg::codec::Parameters> {
    // SAFETY: only checks dimensions. Limit the packed buffers and packet size
    // to what the FFmpeg frame and packet APIs can represent.
    if unsafe { ffmpeg::ffi::av_image_check_size(width, height, 0, std::ptr::null_mut()) } < 0 {
        return Err(RecordingExportError::InvalidConfig(
            "invalid APNG dimensions".into(),
        ));
    }
    let mut ihdr = [0; 13];
    ihdr[..4].copy_from_slice(&width.to_be_bytes());
    ihdr[4..8].copy_from_slice(&height.to_be_bytes());
    ihdr[8] = 8;
    ihdr[9] = 6; // RGBA
    let mut header = Vec::new();
    png_chunk(&mut header, b"IHDR", &ihdr)?;
    let mut parameters = ffmpeg::codec::Parameters::new();
    parameters.set_medium(ffmpeg::media::Type::Video);
    parameters.set_id(ffmpeg::codec::Id::APNG);
    // SAFETY: the parameter block owns extradata allocated with av_mallocz,
    // including the decoder's required zero padding. set_parameters copies it.
    unsafe {
        let raw = &mut *parameters.as_mut_ptr();
        raw.width = width as i32;
        raw.height = height as i32;
        raw.format = ffmpeg::ffi::AVPixelFormat::AV_PIX_FMT_RGBA as i32;
        let padding = ffmpeg::ffi::AV_INPUT_BUFFER_PADDING_SIZE as usize;
        raw.extradata = ffmpeg::ffi::av_mallocz(header.len() + padding).cast();
        if raw.extradata.is_null() {
            return Err(RecordingExportError::Encode(
                "APNG header allocation failed".into(),
            ));
        }
        std::ptr::copy_nonoverlapping(header.as_ptr(), raw.extradata, header.len());
        raw.extradata_size = header.len() as i32;
    }
    Ok(parameters)
}

struct Update {
    columns: Range<usize>,
    rows: Range<usize>,
    over: bool,
}

pub(crate) struct ApngEncoder {
    pub(super) level: usize,
    sequence: u32,
    previous: Vec<u8>,
    filtered: Vec<u8>,
    compressed: Vec<u8>,
}

impl ApngEncoder {
    pub(crate) fn new(level: usize) -> Self {
        Self {
            level,
            sequence: 0,
            previous: Vec::new(),
            filtered: Vec::new(),
            compressed: Vec::new(),
        }
    }

    pub(crate) fn encode(&mut self, rgba: &ffmpeg::frame::Video) -> Result<ffmpeg::Packet> {
        debug_assert_eq!(rgba.format(), ffmpeg::format::Pixel::RGBA);
        let input = validate_cpu_video_frame(rgba)?;
        let (width, height) = input.dimensions();
        self.encode_rows(width, height, |y| input.row(0, y))
    }

    pub(crate) fn encode_packed(
        &mut self,
        pixels: &[u8],
        width: usize,
        height: usize,
    ) -> Result<ffmpeg::Packet> {
        let stride = width * 4;
        self.encode_rows(width, height, |y| &pixels[y * stride..][..stride])
    }

    fn encode_rows<'a>(
        &mut self,
        width: usize,
        height: usize,
        source: impl Fn(usize) -> &'a [u8],
    ) -> Result<ffmpeg::Packet> {
        let update = self.find_update(width, height, &source);
        self.filter(width, &update, source);
        self.packet(update)
    }

    fn find_update<'a>(
        &mut self,
        width: usize,
        height: usize,
        source: impl Fn(usize) -> &'a [u8],
    ) -> Update {
        if self.previous.is_empty() {
            self.previous.resize(width * height * 4, 0);
            return Update {
                columns: 0..width,
                rows: 0..height,
                over: false,
            };
        }
        let mut over = true;
        let (mut left, mut top, mut right, mut bottom) = (width, height, 0, 0);
        let mut changes = 0;
        for (y, prior) in self.previous.chunks_exact(width * 4).enumerate() {
            let row = source(y);
            if row == prior {
                continue;
            }
            top = top.min(y);
            bottom = y + 1;
            for x in changed_span::<4>(row, prior) {
                let i = x * 4;
                if row[i..i + 4] != prior[i..i + 4] {
                    changes += 1;
                    left = left.min(x);
                    right = right.max(x + 1);
                    // Partial alpha and erasures must replace the old pixel.
                    over &= row[i + 3] == 255;
                }
            }
        }
        if changes == 0 {
            // A transparent hold preserves the canvas and the requested PTS.
            return Update {
                columns: 0..1,
                rows: 0..1,
                over: true,
            };
        }
        // Dense replacements usually predict better without transparent holes.
        over &= changes * 2 < (right - left) * (bottom - top);
        Update {
            columns: left..right,
            rows: top..bottom,
            over,
        }
    }

    fn filter<'a>(&mut self, width: usize, update: &Update, source: impl Fn(usize) -> &'a [u8]) {
        let columns = &update.columns;
        let stride = columns.len() * 4;
        let lines = update.rows.len();
        self.filtered.resize((stride + 1) * lines, 0);
        for (line, y) in update.rows.clone().enumerate() {
            let row = &source(y)[columns.start * 4..columns.end * 4];
            let prior = &mut self.previous[(y * width + columns.start) * 4..][..stride];
            let dst = &mut self.filtered[line * (stride + 1)..][..stride + 1];
            if update.over {
                for ((out, pixel), old) in dst[1..]
                    .chunks_exact_mut(4)
                    .zip(row.chunks_exact(4))
                    .zip(prior.chunks_exact(4))
                {
                    if pixel == old {
                        out.fill(0);
                    } else {
                        out.copy_from_slice(pixel);
                    }
                }
            } else {
                dst[1..].copy_from_slice(row);
            }
            prior.copy_from_slice(row);
        }
        // Up, bottom to top so the preceding row is still unfiltered.
        for y in (1..lines).rev() {
            let (before, after) = self.filtered.split_at_mut(y * (stride + 1));
            after[0] = 2;
            for (out, &above) in after[1..=stride]
                .iter_mut()
                .zip(&before[before.len() - stride..])
            {
                *out = out.wrapping_sub(above);
            }
        }
        // The first row has no vertical predictor. Use the previous pixel.
        self.filtered[0] = 1;
        for i in (5..=stride).rev() {
            self.filtered[i] = self.filtered[i].wrapping_sub(self.filtered[i - 4]);
        }
    }

    fn packet(&mut self, update: Update) -> Result<ffmpeg::Packet> {
        // FFmpeg fills in delay_num and delay_den. Disposal is always NONE.
        let mut control = [0; 26];
        let fields = [
            self.sequence,
            update.columns.len() as u32,
            update.rows.len() as u32,
            update.columns.start as u32,
            update.rows.start as u32,
        ];
        for (field, number) in control.chunks_exact_mut(4).zip(fields) {
            field.copy_from_slice(&number.to_be_bytes());
        }
        control[25] = u8::from(update.over);
        let first = self.sequence == 0;
        self.compressed
            .resize(4 + compress_bound(self.filtered.len()), 0);
        let (seq, output) = self.compressed.split_at_mut(4);
        let (data, status) = compress_slice(
            output,
            &self.filtered,
            DeflateConfig::new(self.level as i32),
        );
        if status != ReturnCode::Ok {
            return Err(RecordingExportError::Encode(format!(
                "APNG compression: {status:?}"
            )));
        }
        let len = data.len();
        let (kind, payload) = if first {
            self.sequence = 1;
            (b"IDAT", &self.compressed[4..4 + len])
        } else {
            self.sequence = self
                .sequence
                .checked_add(2)
                .ok_or_else(|| RecordingExportError::Encode("APNG sequence overflow".into()))?;
            seq.copy_from_slice(&(self.sequence - 1).to_be_bytes());
            (b"fdAT", &self.compressed[..4 + len])
        };
        // Two chunks each have a 4-byte length, type and CRC. Write into
        // the final packet so a noisy frame needs no second payload buffer.
        let mut packet = ffmpeg::Packet::new(control.len() + payload.len() + 24);
        let mut bytes = packet
            .data_mut()
            .ok_or_else(|| RecordingExportError::Encode("APNG packet allocation failed".into()))?;
        png_chunk(&mut bytes, b"fcTL", &control)?;
        png_chunk(&mut bytes, kind, payload)?;
        Ok(packet)
    }
}
