//! One exact delta per frame. FFmpeg's APNG muxer fills in the delays, frame
//! count and loop controls. Keep the composed canvas, without disposal trials.
use crate::animation::{RgbaFrame, png_chunk};
use crate::error::{RecordingExportError, Result};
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

/// Only the outer edges of a changed row can expand the APNG rectangle.
/// Skip equal blocks first, then trim the two partial blocks pixel by pixel.
fn changed_columns(row: &[[u8; 4]], prior: &[[u8; 4]]) -> Range<usize> {
    const BLOCK: usize = 32;
    let mut start = 0;
    let mut end = row.len();
    while end - start >= BLOCK && row[start..start + BLOCK] == prior[start..start + BLOCK] {
        start += BLOCK;
    }
    while end - start >= BLOCK && row[end - BLOCK..end] == prior[end - BLOCK..end] {
        end -= BLOCK;
    }
    while start < end && row[start] == prior[start] {
        start += 1;
    }
    while start < end && row[end - 1] == prior[end - 1] {
        end -= 1;
    }
    start..end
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

    pub(crate) fn encode(&mut self, source: &RgbaFrame<'_>) -> Result<ffmpeg::Packet> {
        let update = self.find_update(source);
        self.filter(&update, source);
        self.packet(update)
    }

    fn find_update(&mut self, source: &RgbaFrame<'_>) -> Update {
        let (width, height) = source.dimensions();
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
            let row = source.row(y);
            if row == prior {
                continue;
            }
            let (row, _) = row.as_chunks::<4>();
            let (prior, _) = prior.as_chunks::<4>();
            let columns = changed_columns(row, prior);
            left = left.min(columns.start);
            right = right.max(columns.end);
            top = top.min(y);
            bottom = y + 1;
            // Partial alpha and erasures require replacement. So does a
            // change covering half the canvas, whatever the final bounds.
            // Once decided, only the edges matter for the remaining rows.
            if over {
                let mut opaque = true;
                let mut count = 0;
                for (pixel, old) in row[columns.clone()].iter().zip(&prior[columns]) {
                    let different = pixel != old;
                    count += usize::from(different);
                    opaque &= !different || pixel[3] == 255;
                }
                changes += count;
                over = opaque && changes * 2 < width * height;
            }
        }
        if top == height {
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

    fn filter(&mut self, update: &Update, source: &RgbaFrame<'_>) {
        let (width, _) = source.dimensions();
        let columns = &update.columns;
        let stride = columns.len() * 4;
        let lines = update.rows.len();
        self.filtered.resize((stride + 1) * lines, 0);
        for (line, y) in update.rows.clone().enumerate() {
            let row = &source.row(y)[columns.start * 4..columns.end * 4];
            let prior = &mut self.previous[(y * width + columns.start) * 4..][..stride];
            let dst = &mut self.filtered[line * (stride + 1)..][..stride + 1];
            if update.over {
                let (output, _) = dst[1..].as_chunks_mut::<4>();
                let (pixels, _) = row.as_chunks::<4>();
                let (previous, _) = prior.as_chunks::<4>();
                for ((out, pixel), old) in output.iter_mut().zip(pixels).zip(previous) {
                    *out = if pixel == old { [0; 4] } else { *pixel };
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn apng_blending_uses_the_exact_changed_area_and_only_changed_alpha() {
        let (width, height) = (137, 6);
        // Test both sides of the half-area threshold for a full canvas and
        // a cropped rectangle with edges inside the first and last blocks.
        for (columns, rows) in [(0..width, 0..height), (31..106, 1..5)] {
            let area = columns.len() * rows.len();
            for count in [2, area / 2 - 1, area / 2, area] {
                let mut encoder = ApngEncoder::new(3);
                encoder.previous = [20, 40, 60, 128].repeat(width * height);
                let mut pixels = encoder.previous.clone();
                // Keep both corners in the update even at the lowest density.
                for offset in (0..count - 1).chain([area - 1]) {
                    let x = columns.start + offset % columns.len();
                    let y = rows.start + offset / columns.len();
                    pixels[(y * width + x) * 4 + 3] = 255;
                }
                let frame = RgbaFrame::Packed {
                    pixels: &pixels,
                    width,
                    height,
                };
                let update = encoder.find_update(&frame);
                assert_eq!(update.columns, columns);
                assert_eq!(update.rows, rows);
                assert_eq!(update.over, count * 2 < area);
                encoder.filter(&update, &frame);
                assert_eq!(encoder.previous, pixels);
            }
        }
    }

    #[test]
    fn apng_tracks_alpha_changes_across_block_edges_and_empty_rows() {
        let (width, height) = (137, 5);
        let mut pixels = [50, 80, 120, 255].repeat(width * height);
        let mut encoder = ApngEncoder::new(3);
        encoder.previous = pixels.clone();
        for (x, y, alpha) in [(32, 1, 0), (136, 3, 128)] {
            pixels[(y * width + x) * 4 + 3] = alpha;
        }
        let frame = RgbaFrame::Packed {
            pixels: &pixels,
            width,
            height,
        };
        let update = encoder.find_update(&frame);
        assert_eq!(update.columns, 32..137);
        assert_eq!(update.rows, 1..4);
        assert!(!update.over);
        encoder.filter(&update, &frame);
        assert_eq!(encoder.previous, pixels);
        let hold = encoder.find_update(&frame);
        assert_eq!(hold.columns, 0..1);
        assert_eq!(hold.rows, 0..1);
        assert!(hold.over);
    }
}
