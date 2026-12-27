//! Shared animation input, compression policy and container timing.
use crate::codec::VideoEncoderPurpose;
use crate::config::{ExportFormat, VideoEncodingSpeed};
use crate::error::{RecordingExportError, Result};
use crate::ffmpeg_util::CpuVideoFrame;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::Path;

/// Borrow the visible RGBA rows of a pending animation frame. Prepared frames
/// may have padding or a negative stride, packed input has neither.
pub(crate) enum RgbaFrame<'a> {
    Packed {
        pixels: &'a [u8],
        width: usize,
        height: usize,
    },
    Prepared(CpuVideoFrame<'a>),
}

impl RgbaFrame<'_> {
    pub(crate) fn dimensions(&self) -> (usize, usize) {
        match self {
            Self::Packed { width, height, .. } => (*width, *height),
            Self::Prepared(frame) => frame.dimensions(),
        }
    }

    pub(crate) fn row(&self, y: usize) -> &[u8] {
        match self {
            Self::Packed { pixels, width, .. } => {
                let stride = width * 4;
                &pixels[y * stride..][..stride]
            }
            Self::Prepared(frame) => frame.row(0, y),
        }
    }
}

/// Map the recording speed to the native compression range. Keep medium at
/// the normal zlib and libwebp levels. GIF uses a palette budget instead.
pub(crate) fn compression_level(
    format: ExportFormat,
    speed: VideoEncodingSpeed,
    purpose: VideoEncoderPurpose,
) -> Option<usize> {
    use VideoEncodingSpeed::*;
    let (png, webp) = match speed {
        UltraFast => (1, 0),
        SuperFast => (2, 1),
        VeryFast => (3, 2),
        Faster | Fast => (4, 3),
        Medium => (6, 4),
        Slow | Slower => (7, 5),
        VerySlow => (8, 5),
        Placebo => (9, 6),
    };
    // The live worker also services capture. High zlib levels and WebP method
    // 6 can each exceed a whole frame interval even at 10 fps. Keep the full
    // effort range for offline renders without reducing the requested quality.
    let (level, live_limit) = match format {
        ExportFormat::Apng => (png, 6),
        ExportFormat::Webp => (webp, 5),
        _ => return None,
    };
    Some(match purpose {
        VideoEncoderPurpose::LiveOutput => level.min(live_limit),
        VideoEncoderPurpose::OfflineOutput => level,
    })
}

pub(super) fn png_chunk(
    output: &mut impl Write,
    kind: &[u8; 4],
    data: &[u8],
) -> std::io::Result<()> {
    output.write_all(&(data.len() as u32).to_be_bytes())?;
    output.write_all(kind)?;
    output.write_all(data)?;
    let crc = zlib_rs::crc32::crc32(0, kind);
    output.write_all(&zlib_rs::crc32::crc32(crc, data).to_be_bytes())
}

pub fn preserve_timing(
    path: &Path,
    format: ExportFormat,
    size: (u32, u32),
    duration_us: u64,
    loops: bool,
) -> Result<()> {
    if !matches!(format, ExportFormat::Apng | ExportFormat::Webp) {
        return Ok(());
    }
    let mut input = File::open(path)?;
    let create_staging =
        || tempfile::NamedTempFile::new_in(path.parent().unwrap_or(Path::new(".")));
    let mut temporary;
    match format {
        ExportFormat::Apng => {
            let mut header = [0; 33]; // signature + IHDR
            input.read_exact(&mut header)?;
            if &header[..8] != b"\x89PNG\r\n\x1a\n" || &header[12..16] != b"IHDR" {
                return Err(RecordingExportError::Encode(
                    "invalid APNG staging header".into(),
                ));
            }
            loop {
                let mut chunk = [0; 8];
                input.read_exact(&mut chunk)?;
                if &chunk[4..] == b"acTL" {
                    return Ok(());
                }
                if &chunk[4..] == b"IDAT" {
                    break;
                }
                input.seek(SeekFrom::Current(
                    i64::from(u32::from_be_bytes(chunk[..4].try_into().unwrap())) + 4,
                ))?;
            }
            temporary = create_staging()?;
            temporary.write_all(&header)?;
            let mut control = [0; 8];
            control[..4].copy_from_slice(&1u32.to_be_bytes());
            control[4..].copy_from_slice(&u32::from(!loops).to_be_bytes());
            png_chunk(&mut temporary, b"acTL", &control)?;
            let mut frame = [0; 26];
            frame[4..8].copy_from_slice(&size.0.to_be_bytes());
            frame[8..12].copy_from_slice(&size.1.to_be_bytes());
            let mut numerator = 0;
            let mut denominator = 0;
            unsafe {
                ffmpeg_next::ffi::av_reduce(
                    &mut numerator,
                    &mut denominator,
                    duration_us.min(i64::MAX as u64) as i64,
                    1_000_000,
                    65535,
                );
            }
            frame[20..22].copy_from_slice(&(numerator as u16).to_be_bytes());
            frame[22..24].copy_from_slice(&(denominator as u16).to_be_bytes());
            png_chunk(&mut temporary, b"fcTL", &frame)?;
            input.seek(SeekFrom::Start(33))?;
            std::io::copy(&mut input, &mut temporary)?;
        }
        ExportFormat::Webp => {
            let mut header = [0; 12];
            input.read_exact(&mut header)?;
            if &header[..4] != b"RIFF" || &header[8..] != b"WEBP" {
                return Err(RecordingExportError::Encode(
                    "invalid WebP staging header".into(),
                ));
            }
            let mut animated = false;
            let mut last_frame = None;
            let mut previous_duration_ms = 0u64;
            let mut last_duration_ms = 0u32;
            let mut payload = Vec::new();
            let mut payload_len = 0u32;
            // Read only chunk headers and frame durations, skipping compressed
            // data in one seek. Keep the position without querying the OS.
            let mut position = 12u64;
            let end = 8 + u64::from(u32::from_le_bytes(header[4..8].try_into().unwrap()));
            while position < end {
                let mut chunk = [0; 8];
                input.read_exact(&mut chunk)?;
                let length = u32::from_le_bytes(chunk[4..].try_into().unwrap());
                let padded = length
                    .checked_add(length & 1)
                    .and_then(|n| n.checked_add(8))
                    .filter(|&n| position + u64::from(n) <= end)
                    .ok_or_else(|| {
                        RecordingExportError::Encode("invalid WebP chunk size".into())
                    })?;
                match &chunk[..4] {
                    b"ANIM" => animated = true,
                    b"ANMF" if length >= 16 => {
                        let mut frame = [0; 16];
                        input.read_exact(&mut frame)?;
                        previous_duration_ms += u64::from(last_duration_ms);
                        last_duration_ms = u32::from_le_bytes([frame[12], frame[13], frame[14], 0]);
                        last_frame = Some(position + 8 + 12);
                    }
                    b"VP8 " | b"VP8L" | b"ALPH" => {
                        payload.push((position, padded));
                        payload_len = payload_len.checked_add(padded).ok_or_else(|| {
                            RecordingExportError::Encode("WebP size overflow".into())
                        })?;
                    }
                    _ => {}
                }
                position += u64::from(padded);
                input.seek(SeekFrom::Start(position))?;
            }
            if animated {
                if let Some(offset) = last_frame {
                    drop(input);
                    let mut file = std::fs::OpenOptions::new().write(true).open(path)?;
                    file.seek(SeekFrom::Start(offset))?;
                    let delay = duration_us
                        .div_ceil(1000)
                        .saturating_sub(previous_duration_ms)
                        .clamp(1, 0xffffff) as u32;
                    file.write_all(&delay.to_le_bytes()[..3])?;
                }
                return Ok(());
            }
            if payload.is_empty() {
                return Err(RecordingExportError::Encode("WebP image is missing".into()));
            }
            temporary = create_staging()?;
            let mut extended = [0; 10];
            extended[0] = 0x12; // animation + alpha
            extended[4..7].copy_from_slice(&(size.0 - 1).to_le_bytes()[..3]);
            extended[7..10].copy_from_slice(&(size.1 - 1).to_le_bytes()[..3]);
            temporary.write_all(b"RIFF")?;
            temporary.write_all(&(4 + 18 + 14 + 24 + payload_len).to_le_bytes())?;
            temporary.write_all(b"WEBPVP8X\x0a\0\0\0")?;
            temporary.write_all(&extended)?;
            temporary.write_all(b"ANIM\x06\0\0\0\0\0\0\0")?;
            temporary.write_all(&u16::from(!loops).to_le_bytes())?;
            temporary.write_all(b"ANMF")?;
            temporary.write_all(&(payload_len + 16).to_le_bytes())?;
            let mut frame = [0; 16];
            frame[6..9].copy_from_slice(&(size.0 - 1).to_le_bytes()[..3]);
            frame[9..12].copy_from_slice(&(size.1 - 1).to_le_bytes()[..3]);
            frame[12..15].copy_from_slice(
                &(duration_us.div_ceil(1000).clamp(1, 0xffffff) as u32).to_le_bytes()[..3],
            );
            frame[15] = 2; // replace, no alpha blending with the background
            temporary.write_all(&frame)?;
            for (offset, length) in payload {
                input.seek(SeekFrom::Start(offset))?;
                std::io::copy(&mut (&mut input).take(u64::from(length)), &mut temporary)?;
            }
        }
        _ => unreachable!(),
    }
    drop(input);
    temporary.flush()?;
    temporary.persist(path).map_err(|error| error.error)?;
    Ok(())
}
