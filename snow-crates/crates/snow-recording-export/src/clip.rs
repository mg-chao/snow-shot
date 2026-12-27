//! Immutable recording sources shared by preview and non-destructive trim exports.
mod compact;
mod discard;
mod options;
mod render;
mod yuv;
use crate::decoder::{
    SdrScaler, SourceVideoDecoder, normalize_decoded_video_frame, open_source_video_decoder,
};
use crate::error::{RecordingExportError as Error, Result};
use crate::{ExportPerformanceConfig, StreamingEncoderConfig};
use ffmpeg::Rescale;
use ffmpeg_next as ffmpeg;
pub use options::{
    ClipExportArtifact, ClipExportOptions, ClipExportOutcome, ClipExportPlan, ClipExportPreset,
    ClipExportTarget, ClipVolume,
};
use snow_core::cancellation::CancellationToken;
use snow_memory::RasterBuffer;
use snow_recording_model::{FixedFrameTimeline, PlaybackSpeed, RetimedFrameTiming, TrimRange};
use std::path::{Path, PathBuf};
use std::sync::Arc;

#[derive(Clone, Debug, PartialEq, Eq)]
/// Identity of a finalized capture, including its length and last modification time.
pub struct CaptureFile {
    volume: u64,
    file_id: u128,
    length: u64,
    modified: std::time::SystemTime,
}

impl CaptureFile {
    pub fn read(path: &Path) -> std::io::Result<Self> {
        Self::from_file(&std::fs::File::open(path)?)
    }

    #[cfg(unix)]
    fn from_file(file: &std::fs::File) -> std::io::Result<Self> {
        Self::from_metadata(&file.metadata()?)
    }

    #[cfg(windows)]
    fn from_file(file: &std::fs::File) -> std::io::Result<Self> {
        use std::os::windows::io::AsRawHandle;
        use windows::Win32::Foundation::HANDLE;
        use windows::Win32::Storage::FileSystem::{
            FILE_ID_INFO, FileIdInfo, GetFileInformationByHandleEx,
        };

        let metadata = file.metadata()?;
        let mut info = FILE_ID_INFO::default();
        // The file owns a live handle and the buffer is the layout for FileIdInfo.
        unsafe {
            GetFileInformationByHandleEx(
                HANDLE(file.as_raw_handle()),
                FileIdInfo,
                (&raw mut info).cast(),
                std::mem::size_of_val(&info) as u32,
            )
        }
        .map_err(std::io::Error::other)?;
        Ok(Self {
            volume: info.VolumeSerialNumber,
            file_id: u128::from_ne_bytes(info.FileId.Identifier),
            length: metadata.len(),
            modified: metadata.modified()?,
        })
    }

    #[cfg(unix)]
    fn from_metadata(metadata: &std::fs::Metadata) -> std::io::Result<Self> {
        use std::os::unix::fs::MetadataExt;
        Ok(Self {
            volume: metadata.dev(),
            file_id: u128::from(metadata.ino()),
            length: metadata.len(),
            modified: metadata.modified()?,
        })
    }

    pub fn open_verified(&self, path: &Path) -> Result<std::fs::File> {
        let file = match std::fs::File::open(path) {
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => {
                return Err(Error::SourceChanged);
            }
            result => result?,
        };
        if Self::from_file(&file)? != *self {
            return Err(Error::SourceChanged);
        }
        Ok(file)
    }
}

fn media_error(error: impl std::fmt::Display) -> Error {
    Error::Decode(error.to_string())
}
fn source_start_us(pts: i64, time_base: ffmpeg::Rational) -> i64 {
    // Presentation starts share ClipSource::boundary's floor convention. Nearest
    // rounding can put a native picture one microsecond after its editor boundary.
    pts.rescale_with(time_base, (1, 1_000_000), ffmpeg::Rounding::Down)
}
pub(crate) fn check_cancel(token: &CancellationToken) -> Result<()> {
    if token.is_canceled() {
        Err(Error::ExportCanceled)
    } else {
        Ok(())
    }
}

fn read_audio_tracks(input: &ffmpeg::format::context::Input, config: &mut StreamingEncoderConfig) {
    let recorded_rates: Vec<_> = input
        .metadata()
        .get(crate::codec::AUDIO_BITRATES_METADATA)
        .map(|rates| {
            rates
                .split(',')
                .take(input.nb_streams() as usize)
                .map(|rate| {
                    rate.parse::<u16>()
                        .ok()
                        .filter(|value| (8..=192).contains(value))
                })
                .collect()
        })
        .unwrap_or_default();
    config.audio = input
        .streams()
        .filter(|s| s.parameters().medium() == ffmpeg::media::Type::Audio)
        .enumerate()
        .map(|(index, stream)| {
            let parameters = stream.parameters();
            // Prefer the recorded target; average bitrate underestimates sparse
            // speech. Legacy files fall back to their container bitrate.
            let (bitrate, channels) = unsafe {
                let audio = &*parameters.as_ptr();
                (audio.bit_rate, audio.ch_layout.nb_channels)
            };
            crate::StreamingAudioConfig {
                track_id: format!("clip-audio-{index}"),
                bitrate_kbps: recorded_rates
                    .get(index)
                    .copied()
                    .flatten()
                    .or_else(|| {
                        config.audio.get(index).map(|track| {
                            crate::codec::effective_audio_bitrate_kbps(track.bitrate_kbps)
                        })
                    })
                    .unwrap_or_else(|| {
                        if bitrate > 0 {
                            ((bitrate.saturating_add(500) / 1000).clamp(8, 192)) as u16
                        } else {
                            crate::StreamingAudioConfig::default().bitrate_kbps
                        }
                    }),
                // Replay normalizes multichannel material to stereo, but a mono
                // recording must not become a larger stereo encode after trimming.
                channels: if channels == 1 { 1 } else { 2 },
                title: {
                    let metadata = stream.metadata();
                    metadata
                        .get("title")
                        .or_else(|| metadata.get("handler_name"))
                        .unwrap_or("Audio")
                        .into()
                },
                default: stream
                    .disposition()
                    .contains(ffmpeg::format::stream::Disposition::DEFAULT),
                ..Default::default()
            }
        })
        .collect();
}

#[derive(Clone)]
pub struct ClipSource {
    pub path: PathBuf,
    pub config: StreamingEncoderConfig,
    pub duration_us: u64,
    /// Whole-file playback duration for delivery, including track offsets.
    pub(crate) playback_duration_us: u64,
    original_video: Option<crate::presets::OriginalVideo>,
    capture_file: Option<CaptureFile>,
    /// The encoded dimensions stay in config for decoder and MP4 validation.
    animation_canvas: Option<(u32, u32)>,
    /// Only animated containers need an explicit variable-delay frame index.
    boundaries: Arc<[u64]>,
    /// Fixed presentation slots and the unrounded native media endpoint.
    fixed_timeline: Option<FixedFrameTimeline>,
}

impl ClipSource {
    fn open_verified_capture(&self) -> Result<std::fs::File> {
        self.capture_file
            .as_ref()
            .ok_or(Error::SourceChanged)?
            .open_verified(&self.path)
    }

    pub fn open(path: &Path, config: StreamingEncoderConfig) -> Result<Self> {
        let capture_file = (config.format == crate::ExportFormat::Mp4)
            .then(|| CaptureFile::read(path).ok())
            .flatten();
        Self::open_file(path, config, capture_file)
    }

    /// A capture already has a trusted identity from publication. Verify it
    /// around opening FFmpeg and keep it for every subsequent export.
    pub fn open_capture(config: StreamingEncoderConfig, original: &CaptureFile) -> Result<Self> {
        let path = config.output_path.clone();
        original.open_verified(&path)?;
        Self::open_file(&path, config, Some(original.clone()))
    }

    fn open_file(
        path: &Path,
        mut config: StreamingEncoderConfig,
        capture_file: Option<CaptureFile>,
    ) -> Result<Self> {
        crate::ffmpeg_util::ensure_ffmpeg_initialized()?;
        let mut input = open_input(path)?;
        let container_duration_us = input.duration().max(0) as u64;
        if let Some(original) = &capture_file
            && CaptureFile::read(path).as_ref().ok() != Some(original)
        {
            return Err(Error::SourceChanged);
        }
        read_audio_tracks(&input, &mut config);
        if config.format == crate::ExportFormat::M4a {
            if input
                .streams()
                .any(|s| s.parameters().medium() != ffmpeg::media::Type::Audio)
            {
                return Err(media_error("unexpected non-audio stream in M4A"));
            }
            // Use the audio presentation endpoint, including a partial final millisecond.
            let stream = input
                .streams()
                .filter(|s| s.duration() > 0)
                .max_by_key(|s| s.duration().rescale(s.time_base(), (1, 1_000_000)))
                .ok_or_else(|| media_error("recording has no audio duration"))?;
            let base = stream.time_base();
            config.width = 0;
            config.height = 0;
            config.fps = 0;
            const AUDIO_TIMELINE_TICKS_PER_SECOND: u32 = 1000;
            config.validate().map_err(Error::InvalidConfig)?;
            let timeline = FixedFrameTimeline::from_time_base(
                stream.duration() as u64,
                base.numerator() as u32,
                base.denominator() as u32,
                AUDIO_TIMELINE_TICKS_PER_SECOND,
            )
            .map_err(media_error)?;
            return Ok(Self {
                path: path.into(),
                config,
                duration_us: timeline.duration_us(),
                playback_duration_us: container_duration_us.max(timeline.duration_us()),
                original_video: None,
                capture_file: None,
                animation_canvas: None,
                boundaries: Arc::default(),
                fixed_timeline: Some(timeline),
            });
        }
        let stream = input
            .streams()
            .best(ffmpeg::media::Type::Video)
            .ok_or_else(|| media_error("recording has no video stream"))?;
        let video_index = stream.index();
        let time_base = stream.time_base();
        let native_timeline = if !config.format.is_animated_image()
            && stream.duration() > 0
            && time_base.numerator() > 0
            && time_base.denominator() > 0
        {
            // Decoder timestamps and audio share the movie clock. A capture can
            // start with an empty edit before the first picture. Hold that picture
            // through the gap and retain the full native endpoint for trims.
            let end = stream.duration() as u64 + stream.start_time().max(0) as u64;
            Some(
                FixedFrameTimeline::from_time_base(
                    end,
                    time_base.numerator() as u32,
                    time_base.denominator() as u32,
                    config.fps,
                )
                .map_err(media_error)?,
            )
        } else {
            None
        };
        let parameters = stream.parameters();
        // Container parameters already describe a finalized recording. Opening a
        // second decoder just for metadata would allocate unnecessary worker state.
        let (width, height) = unsafe {
            let video = &*parameters.as_ptr();
            if matches!(
                video.color_trc,
                ffmpeg::ffi::AVColorTransferCharacteristic::AVCOL_TRC_SMPTE2084
                    | ffmpeg::ffi::AVColorTransferCharacteristic::AVCOL_TRC_ARIB_STD_B67
            ) {
                return Err(media_error("expected an SDR recording"));
            }
            (video.width.max(0) as u32, video.height.max(0) as u32)
        };
        let original_video = crate::presets::OriginalVideo::read(&input, &stream, &config);
        let animation_canvas = input
            .metadata()
            .get(crate::streaming::CANVAS_METADATA)
            .filter(|_| config.format == crate::ExportFormat::Mp4)
            .and_then(|value| {
                crate::streaming::parse_animation_canvas(value, parameters.id(), (width, height))
            });
        config.width = width;
        config.height = height;
        let mut boundaries = Vec::new();
        let mut duration_us = native_timeline
            .map(FixedFrameTimeline::duration_us)
            .unwrap_or(container_duration_us);
        if config.format.is_animated_image() {
            let mut end = 0;
            for (stream, packet) in input.packets() {
                if stream.index() != video_index {
                    continue;
                }
                let start = packet
                    .pts()
                    .map(|pts| source_start_us(pts, time_base).max(0) as u64)
                    .unwrap_or(end);
                let delay = packet.duration().rescale(time_base, (1, 1_000_000)).max(1) as u64;
                if boundaries.last().is_none_or(|last| *last < start) {
                    boundaries.push(start);
                }
                end = start.saturating_add(delay);
            }
            duration_us = end;
            boundaries.push(end);
        }
        if duration_us == 0 || config.width == 0 || config.height == 0 {
            return Err(media_error("recording is empty"));
        }
        config.validate().map_err(Error::InvalidConfig)?;
        let fixed_timeline = if !config.format.is_animated_image() {
            Some(match native_timeline {
                Some(timeline) => timeline,
                None => FixedFrameTimeline::new(duration_us, config.fps).map_err(media_error)?,
            })
        } else {
            None
        };
        Ok(Self {
            path: path.into(),
            config,
            duration_us,
            // An unedited copy or preset upgrade preserves the container's
            // presentation span, which may exclude the leading empty edit.
            playback_duration_us: if container_duration_us > 0 {
                container_duration_us
            } else {
                duration_us
            },
            original_video,
            capture_file,
            animation_canvas,
            boundaries: boundaries.into(),
            fixed_timeline,
        })
    }

    pub fn canvas(&self) -> (u32, u32) {
        self.animation_canvas
            .unwrap_or((self.config.width, self.config.height))
    }

    pub fn frame_count(&self) -> u64 {
        if let Some(timeline) = self.fixed_timeline {
            timeline.frame_count()
        } else {
            self.boundaries.len().saturating_sub(1) as u64
        }
    }

    pub fn boundary(&self, frame: u64) -> u64 {
        if frame >= self.frame_count() {
            return self.duration_us;
        }
        if let Some(timeline) = self.fixed_timeline {
            timeline.boundary_us(frame)
        } else {
            self.boundaries[frame as usize]
        }
    }

    pub fn frame_at(&self, at: u64) -> u64 {
        if let Some(timeline) = self.fixed_timeline {
            timeline.frame_at(at)
        } else {
            self.boundaries
                .partition_point(|value| *value <= at)
                .saturating_sub(1)
                .min(self.boundaries.len().saturating_sub(2)) as u64
        }
    }

    pub fn range(&self, first: u64, end: u64) -> Result<TrimRange> {
        if first >= end || end > self.frame_count() {
            return Err(Error::InvalidConfig("invalid clip frame range".into()));
        }
        TrimRange::new(self.boundary(first), self.boundary(end), self.duration_us)
            .map_err(Error::InvalidConfig)
    }

    pub fn output_timing(
        &self,
        range: TrimRange,
        speed: PlaybackSpeed,
    ) -> Result<RetimedFrameTiming> {
        TrimRange::new(range.start_us, range.end_us, self.duration_us)
            .map_err(Error::InvalidConfig)?;
        match self.fixed_timeline {
            Some(timeline) => timeline.retime(range, speed),
            None => RetimedFrameTiming::from_range_us(range, speed, self.config.fps),
        }
        .map_err(Error::InvalidConfig)
    }

    pub fn export(
        &self,
        range: TrimRange,
        destination: &Path,
        token: &CancellationToken,
        progress: impl FnMut(f32),
    ) -> Result<()> {
        self.export_with_speed(
            range,
            PlaybackSpeed::default(),
            destination,
            token,
            progress,
        )
    }

    pub fn export_with_speed(
        &self,
        range: TrimRange,
        speed: PlaybackSpeed,
        destination: &Path,
        token: &CancellationToken,
        progress: impl FnMut(f32),
    ) -> Result<()> {
        self.export_with_options(
            range,
            &ClipExportOptions {
                speed,
                ..Default::default()
            },
            destination,
            token,
            progress,
        )
    }

    pub fn export_with_options(
        &self,
        range: TrimRange,
        options: &ClipExportOptions,
        destination: &Path,
        token: &CancellationToken,
        progress: impl FnMut(f32),
    ) -> Result<()> {
        ClipExportPlan::new(Arc::new(self.clone()), range, options)?.export(
            destination,
            token,
            progress,
        )?;
        Ok(())
    }
}

fn open_input(path: &Path) -> Result<ffmpeg::format::context::Input> {
    let mut options = ffmpeg::Dictionary::new();
    options.set("ignore_loop", "1");
    ffmpeg::format::input_with_dictionary(path, options).map_err(media_error)
}

/// Decoder state is confined to its worker. Only owned pixels cross the UI boundary.
pub struct VideoReader {
    source: ClipSource,
    input: ffmpeg::format::context::Input,
    decoder: SourceVideoDecoder,
    stream: usize,
    time_base: ffmpeg::Rational,
    first_picture_us: u64,
    input_eof: bool,
    decoder_drained: bool,
    current: Option<(u64, ffmpeg::frame::Video)>,
    next: Option<(u64, ffmpeg::frame::Video)>,
    scaler: SdrScaler,
    converted: ffmpeg::frame::Video,
    hardware: bool,
    decode_threads: u8,
    rgba_threads: u8,
}

impl VideoReader {
    pub fn open(source: ClipSource, hardware: bool) -> Result<Self> {
        Self::open_with_decoder(source, 1, |_, _| (hardware, 2))
    }

    fn open_with_decoder(
        source: ClipSource,
        rgba_threads: u8,
        decode: impl FnOnce(&ClipSource, ffmpeg::codec::Id) -> (bool, u8),
    ) -> Result<Self> {
        let input = open_input(&source.path)?;
        let stream = input
            .streams()
            .best(ffmpeg::media::Type::Video)
            .ok_or_else(|| media_error("missing video"))?;
        let parameters = stream.parameters();
        let (hardware, decode_threads) = decode(&source, parameters.id());
        // Device creation and readback dominate tiny clips; some native decoders also
        // accept undersized coded surfaces without producing valid pixels.
        let hardware =
            hardware && u64::from(source.canvas().0) * u64::from(source.canvas().1) >= 256 * 256;
        let decoder = open_source_video_decoder(
            &parameters,
            &ExportPerformanceConfig {
                mode: crate::ExportExecutionMode::HardwarePreferred,
                decode_threads,
                ..Default::default()
            },
            hardware,
        )?;
        Ok(Self {
            stream: stream.index(),
            time_base: stream.time_base(),
            first_picture_us: source_start_us(stream.start_time().max(0), stream.time_base()).max(0)
                as u64,
            scaler: SdrScaler::new(rgba_threads)?,
            source,
            input,
            decoder,
            input_eof: false,
            decoder_drained: false,
            current: None,
            next: None,
            converted: ffmpeg::frame::Video::empty(),
            hardware,
            decode_threads,
            rgba_threads,
        })
    }

    fn reopen(&mut self, hardware: bool) -> Result<()> {
        // Seeking and decoder fallback keep the worker counts chosen for this export or preview.
        *self = Self::open_with_decoder(self.source.clone(), self.rgba_threads, |_, _| {
            (hardware, self.decode_threads)
        })?;
        Ok(())
    }

    fn decode_next(
        &mut self,
        token: &CancellationToken,
    ) -> Result<Option<(u64, ffmpeg::frame::Video)>> {
        loop {
            check_cancel(token)?;
            let mut frame = ffmpeg::frame::Video::empty();
            match self.decoder.decoder.receive_frame(&mut frame) {
                Ok(()) => {
                    let at = source_start_us(frame.timestamp().unwrap_or(0), self.time_base).max(0)
                        as u64;
                    return Ok(Some((at, frame)));
                }
                Err(ffmpeg::Error::Eof) => {
                    self.decoder_drained = true;
                    return Ok(None);
                }
                Err(error) if crate::ffmpeg_util::is_eagain(&error) && !self.input_eof => {}
                Err(error) => return Err(media_error(error)),
            }
            loop {
                check_cancel(token)?;
                let mut packet = ffmpeg::Packet::empty();
                match packet.read(&mut self.input) {
                    Ok(()) if packet.stream() == self.stream => {
                        self.decoder
                            .decoder
                            .send_packet(&packet)
                            .map_err(media_error)?;
                        break;
                    }
                    Ok(()) => {}
                    Err(ffmpeg::Error::Eof) => {
                        self.decoder.decoder.send_eof().map_err(media_error)?;
                        self.input_eof = true;
                        break;
                    }
                    Err(error) => return Err(media_error(error)),
                }
            }
        }
    }

    pub fn read(&mut self, at: u64, token: &CancellationToken) -> Result<()> {
        let result = self.read_inner(at, token);
        if result.is_err() && self.hardware && !token.is_canceled() {
            self.reopen(false)?;
            return self.read_inner(at, token);
        }
        result
    }

    fn read_next(&mut self, token: &CancellationToken) -> Result<Option<i64>> {
        let previous = self.current.as_ref().map(|(at, _)| *at);
        let result = self.read_next_inner(token);
        if result.is_err() && self.hardware && !token.is_canceled() {
            self.reopen(false)?;
            if let Some(at) = previous {
                self.read_inner(at, token)?;
                if self.current.as_ref().map(|(pts, _)| *pts) != Some(at) {
                    return Err(media_error("could not resume decoding the original video"));
                }
            }
            return self.read_next_inner(token);
        }
        result
    }

    fn read_next_inner(&mut self, token: &CancellationToken) -> Result<Option<i64>> {
        let next = match self.next.take() {
            some @ Some(_) => some,
            None if self.decoder_drained => None,
            None => self.decode_next(token)?,
        };
        let Some((at, frame)) = next else {
            return Ok(None);
        };
        let pts = frame
            .timestamp()
            .or(frame.pts())
            .ok_or_else(|| media_error("decoded frame has no timestamp"))?;
        self.current = Some((at, frame));
        self.normalize_current_frame()?;
        Ok(Some(pts))
    }

    fn needs_seek(&self, at: u64) -> bool {
        let Some((current, _)) = &self.current else {
            return at > 1_000_000;
        };
        // A canceled lookahead can leave an empty slot even while the decoder has more frames.
        let covers_target = self
            .next
            .as_ref()
            .map_or(self.decoder_drained, |(next, _)| at < *next);
        at < *current || (at > current.saturating_add(1_000_000) && !covers_target)
    }

    fn read_inner(&mut self, at: u64, token: &CancellationToken) -> Result<()> {
        // Don't seek back into an empty edit for each leading playback slot.
        let at = at.max(self.first_picture_us);
        if self.needs_seek(at) {
            // Animation frames depend on previous disposal/composition state.
            if self.source.config.format.is_animated_image() {
                self.reopen(self.hardware)?;
            } else {
                self.input
                    .seek(at as i64, ..at as i64)
                    .map_err(media_error)?;
                self.decoder.decoder.flush();
                self.input_eof = false;
                self.decoder_drained = false;
                self.current = None;
                self.next = None;
            }
        }
        if self.next.is_none() && !self.decoder_drained {
            self.next = self.decode_next(token)?;
        }
        while self
            .next
            .as_ref()
            .is_some_and(|(next, _)| *next <= at || self.current.is_none())
        {
            self.current = self.next.take();
            self.next = self.decode_next(token)?;
        }
        self.normalize_current_frame()
    }

    fn normalize_current_frame(&mut self) -> Result<()> {
        let frame = &mut self
            .current
            .as_mut()
            .ok_or_else(|| media_error("recording has no decoded frames"))?
            .1;
        // A checkpoint seek decodes many discarded pictures. Transfer only the
        // selected image from the GPU; readback of every discarded frame is costly.
        let mut transferred = ffmpeg::frame::Video::empty();
        normalize_decoded_video_frame(frame, &mut transferred, self.decoder.hardware.as_ref())?;
        if transferred.width() != 0 {
            *frame = transferred;
        }
        Ok(())
    }

    fn current_frame(&self) -> Result<&ffmpeg::frame::Video> {
        self.current
            .as_ref()
            .map(|(_, frame)| frame)
            .ok_or_else(|| media_error("no current frame"))
    }

    pub fn copy_rgba(&mut self, pixels: &mut Vec<u8>) -> Result<()> {
        self.prepare_rgba()?;
        pixels.resize(
            self.source.canvas().0 as usize * self.source.canvas().1 as usize * 4,
            0,
        );
        self.copy_prepared_rgba(pixels);
        Ok(())
    }

    pub fn copy_rgba_buffer(&mut self, pixels: &mut RasterBuffer) -> Result<()> {
        self.prepare_rgba()?;
        pixels.resize(
            self.source.canvas().0 as usize * self.source.canvas().1 as usize * 4,
            0,
        );
        self.copy_prepared_rgba(pixels);
        Ok(())
    }

    fn prepare_rgba(&mut self) -> Result<()> {
        let frame = &self
            .current
            .as_ref()
            .ok_or_else(|| media_error("no current frame"))?
            .1;
        let (width, height) = self.source.canvas();
        if frame.width() < width || frame.height() < height {
            return Err(media_error(
                "decoded picture is smaller than the recording canvas",
            ));
        }
        self.scaler.convert(
            frame,
            &mut self.converted,
            (frame.width(), frame.height()),
            ffmpeg::software::scaling::Flags::BILINEAR,
        )
    }

    /// Borrow tightly packed decoded rows, copying only when the coded stride
    /// includes padding. The caller may paint a timer before resizing.
    fn packed_rgba<'a>(&'a mut self, scratch: &'a mut RasterBuffer) -> &'a mut [u8] {
        let (width, height) = self.source.canvas();
        let row = width as usize * 4;
        let len = row * height as usize;
        if self.converted.stride(0) == row {
            &mut self.converted.data_mut(0)[..len]
        } else {
            scratch.resize_for_overwrite(len);
            self.copy_prepared_rgba(scratch);
            scratch
        }
    }

    fn copy_prepared_rgba(&self, pixels: &mut [u8]) {
        let (width, height) = self.source.canvas();
        for y in 0..height as usize {
            let stride = self.converted.stride(0);
            let len = width as usize * 4;
            pixels[y * len..(y + 1) * len]
                .copy_from_slice(&self.converted.data(0)[y * stride..y * stride + len]);
        }
    }
}

pub(crate) mod audio;
pub use audio::AudioReader;

#[cfg(test)]
mod tests {
    use super::*;
    use crate::StreamingEncoder;
    use crate::{ExportExecutionMode, ExportFormat};
    use snow_recording_model::{
        PlaybackOverlay, VideoCodec, VideoEncodeConfig, VideoEncodingSpeed,
    };

    fn fixture(directory: &Path, format: ExportFormat) -> StreamingEncoderConfig {
        StreamingEncoderConfig {
            output_path: directory.join(format!("source.{}", format.file_extension())),
            format,
            width: 32,
            height: 24,
            fps: 10,
            codec: VideoCodec::H264,
            execution_mode: ExportExecutionMode::SoftwareOnly,
            video: VideoEncodeConfig {
                quality: 100,
                speed: VideoEncodingSpeed::UltraFast,
            },
            encode_threads: 1,
            audio: Vec::new(),
            loop_animated_images: true,
        }
    }

    fn encoder_preset(source: &ClipSource) -> &crate::presets::AppliedPreset {
        source
            .original_video
            .as_ref()
            .unwrap()
            .encoder
            .as_ref()
            .unwrap()
    }

    fn artifact_with_preset(
        plan: ClipExportPlan,
        preset: &crate::presets::AppliedPreset,
    ) -> ClipExportArtifact {
        let name = preset.encoder_name();
        ClipExportArtifact {
            plan,
            video: Some(options::EncodedVideo {
                name: name.to_owned(),
                hardware: !matches!(name, "libx264" | "libx265"),
                applied_preset: Some(preset.clone()),
            }),
        }
    }

    // A capture can contain frequent intra pictures (e.g. around recovery boundaries).
    // Retain the same detailed background so fresh inter prediction has a measurable benefit.
    fn push_intra_picture(
        encoder: &mut StreamingEncoder,
        config: &StreamingEncoderConfig,
        pts: u64,
    ) {
        let mut picture =
            ffmpeg::frame::Video::new(encoder.input_pixel_format(), config.width, config.height);
        for plane in 0..picture.planes() {
            picture.data_mut(plane).fill(128);
        }
        let stride = picture.stride(0);
        for y in 0..config.height as usize {
            for x in 0..config.width as usize {
                picture.data_mut(0)[y * stride + x] = 16 + ((x * y + 17 * x + 31 * y) % 219) as u8;
            }
        }
        picture.data_mut(0)[0] = pts as u8;
        picture.set_kind(ffmpeg::picture::Type::I);
        encoder
            .push_prepared_video_frame_at_pts(pts, picture)
            .unwrap();
    }

    #[test]
    fn full_mp4_preset_upgrade_preserves_audio_and_original_until_commit() {
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        config.video.speed = VideoEncodingSpeed::VeryFast;
        config.audio = ["System", "Microphone"]
            .into_iter()
            .enumerate()
            .map(|(i, name)| crate::StreamingAudioConfig {
                track_id: name.into(),
                title: name.into(),
                default: i == 0,
                ..Default::default()
            })
            .collect();
        let matrix: crate::presets::DisplayMatrix = [0i32, -65536, 0, 65536, 0, 0, 0, 0, 1 << 30]
            .map(i32::to_ne_bytes)
            .as_flattened()
            .try_into()
            .unwrap();
        let mut encoder = StreamingEncoder::builder(config.clone())
            .source_encoding(Some(crate::presets::SourceVideoEncoding {
                preferred_encoder: None,
                target_rate: None,
                srgb: false,
                display_matrix: Some(matrix),
            }))
            .create()
            .unwrap();
        for i in 0..6 {
            push_intra_picture(&mut encoder, &config, i);
            for track in &config.audio {
                encoder
                    .push_audio_track_pcm_i16_at_frame(
                        &track.track_id,
                        i * 4800,
                        &[i as i16 * 40; 9600],
                    )
                    .unwrap();
            }
        }
        encoder.finish_at_duration_ms(563).unwrap();
        let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
        let full = source.range(0, source.frame_count()).unwrap();
        let plan = |speed: Option<VideoEncodingSpeed>, range| {
            ClipExportPlan::new(
                source.clone(),
                range,
                &ClipExportOptions {
                    export_preset: speed
                        .map_or(ClipExportPreset::Disabled, ClipExportPreset::HigherEffort),
                    ..Default::default()
                },
            )
            .unwrap()
        };
        let base = encoder_preset(&source);
        assert!(base.matches_tier(VideoEncodingSpeed::VeryFast));
        assert!(plan(None, full).reuses_source());
        for speed in [VideoEncodingSpeed::UltraFast, VideoEncodingSpeed::VeryFast] {
            assert!(plan(Some(speed), full).is_preset_upgrade());
        }
        let cut_range = source.range(1, 3).unwrap();
        let disabled_cut = plan(None, cut_range);
        let compact_cut = plan(Some(VideoEncodingSpeed::VeryFast), cut_range);
        assert!(!compact_cut.same_output(&disabled_cut));
        let disabled_artifact = artifact_with_preset(disabled_cut, base);
        assert!(!disabled_artifact.matches(&compact_cut));
        let upgrade = plan(Some(VideoEncodingSpeed::Medium), full);
        assert!(upgrade.is_preset_upgrade());
        let with_medium = |capture: ClipSource, range| {
            ClipExportPlan::new(
                Arc::new(capture),
                range,
                &ClipExportOptions {
                    export_preset: ClipExportPreset::HigherEffort(VideoEncodingSpeed::Medium),
                    ..Default::default()
                },
            )
            .unwrap()
        };
        let mut untagged = (*source).clone();
        untagged.original_video.as_mut().unwrap().encoder = None;
        let legacy = with_medium(untagged, full);
        assert!(legacy.is_preset_upgrade());
        let legacy_output = dir.path().join("legacy-export.mp4");
        assert!(matches!(
            legacy
                .deliver(&legacy_output, false, &Default::default(), |_| {})
                .unwrap(),
            ClipExportOutcome::Written(_)
        ));
        assert!(
            legacy_output.metadata().unwrap().len() < config.output_path.metadata().unwrap().len()
        );
        let mut other_base = (*source).clone();
        other_base.config.video.speed = VideoEncodingSpeed::Placebo;
        assert!(with_medium(other_base.clone(), full).is_preset_upgrade());
        assert!(
            with_medium(other_base, source.range(1, 3).unwrap())
                .render_preset()
                .is_some()
        );
        let original = std::fs::read(&config.output_path).unwrap();
        let token = CancellationToken::default();
        assert!(
            upgrade
                .upgrade_original(&token, |_| token.cancel())
                .is_err()
        );
        assert_eq!(std::fs::read(&config.output_path).unwrap(), original);
        let read_packets = |path: &Path| {
            let mut input = ffmpeg::format::input(path).unwrap();
            input
                .packets()
                .filter(|(s, _)| s.parameters().medium() == ffmpeg::media::Type::Audio)
                .map(|(s, p)| (s.index(), p.pts(), p.duration(), p.data().unwrap().to_vec()))
                .collect::<Vec<_>>()
        };
        let audio = read_packets(&config.output_path);
        let overlay = ClipExportPlan::new(
            source.clone(),
            full,
            &ClipExportOptions {
                playback_overlay: PlaybackOverlay::ProgressBar {
                    rgba: [255; 4],
                    height: 4,
                },
                export_preset: ClipExportPreset::HigherEffort(VideoEncodingSpeed::Medium),
                ..Default::default()
            },
        )
        .unwrap();
        assert!(!overlay.reuses_source() && !overlay.is_preset_upgrade());
        assert!(!overlay.same_output(&upgrade));
        let overlay_path = dir.path().join("overlay.mp4");
        let cancel = CancellationToken::default();
        assert!(
            overlay
                .clone()
                .export(&overlay_path, &cancel, |_| cancel.cancel())
                .is_err()
        );
        assert!(!overlay_path.exists());
        overlay
            .export(&overlay_path, &Default::default(), |_| {})
            .unwrap();
        let rendered = ClipSource::open(&overlay_path, config.clone()).unwrap();
        assert!(encoder_preset(&rendered).matches_tier(VideoEncodingSpeed::Medium));
        assert_eq!(rendered.duration_us, source.duration_us);
        assert_eq!(read_packets(&overlay_path), audio);
        assert_eq!(std::fs::read(&config.output_path).unwrap(), original);
        let cut = plan(
            Some(VideoEncodingSpeed::Medium),
            source.range(1, 3).unwrap(),
        );
        assert!(!cut.is_preset_upgrade() && !cut.reuses_source());
        let edited_path = dir.path().join("edited.mp4");
        cut.clone()
            .export(&edited_path, &Default::default(), |_| {})
            .unwrap();
        let edited = ClipSource::open(&edited_path, config.clone()).unwrap();
        assert_eq!(
            edited.original_video.as_ref().unwrap().display_matrix,
            Some(matrix)
        );
        assert!(encoder_preset(&edited).matches_tier(VideoEncodingSpeed::Medium));
        assert_eq!(edited.duration_us, 200_000);
        assert!(cut.same_output(&plan(
            Some(VideoEncodingSpeed::Medium),
            source.range(1, 3).unwrap()
        )));
        assert!(!cut.same_output(&upgrade));
        assert_eq!(std::fs::read(&config.output_path).unwrap(), original);
        upgrade
            .upgrade_original(&Default::default(), |_| {})
            .unwrap();
        let result = ClipSource::open(&config.output_path, config.clone()).unwrap();
        assert_eq!(
            result.original_video.as_ref().unwrap().display_matrix,
            Some(matrix)
        );
        assert_eq!(
            result.original_video.as_ref().unwrap().export_preset,
            Some(VideoEncodingSpeed::Medium)
        );
        assert!(with_medium(result.clone(), full).reuses_source());
        assert!(encoder_preset(&result).higher_than(base));
        assert!(config.output_path.metadata().unwrap().len() < original.len() as u64);
        assert_eq!(result.duration_us, source.duration_us);
        assert!(!audio.is_empty());
        assert_eq!(read_packets(&config.output_path), audio);
        let committed = std::fs::read(&config.output_path).unwrap();
        assert!(matches!(
            upgrade.upgrade_original(&Default::default(), |_| {}),
            Err(Error::SourceChanged)
        ));
        assert_eq!(std::fs::read(&config.output_path).unwrap(), committed);
    }

    #[test]
    fn full_mp4_keeps_the_original_when_the_muxed_candidate_is_larger() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Mp4);
        config.video.speed = VideoEncodingSpeed::Medium;
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[32; 32 * 24 * 4])
            .unwrap();
        encoder.finish_at_pts(1).unwrap();
        let original = std::fs::read(&config.output_path).unwrap();
        let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
        let range = source.range(0, source.frame_count()).unwrap();
        let plan = ClipExportPlan::new(
            source,
            range,
            &ClipExportOptions {
                export_preset: ClipExportPreset::HigherEffort(VideoEncodingSpeed::Medium),
                ..Default::default()
            },
        )
        .unwrap();
        let copy = directory.path().join("copy.mp4");
        assert!(matches!(
            plan.deliver(&copy, false, &Default::default(), |_| {})
                .unwrap(),
            ClipExportOutcome::ReusedSource
        ));
        assert!(!copy.exists());
        plan.upgrade_original(&Default::default(), |_| {}).unwrap();
        plan.export(&copy, &Default::default(), |_| {}).unwrap();
        assert_eq!(std::fs::read(&config.output_path).unwrap(), original);
        assert_eq!(std::fs::read(copy).unwrap(), original);
    }

    #[test]
    fn upgrade_tasks_report_a_missing_original() {
        let dir = tempfile::tempdir().unwrap();
        let config = fixture(dir.path(), ExportFormat::Mp4);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[50; 32 * 24 * 4])
            .unwrap();
        encoder.finish_at_pts(3).unwrap();
        let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
        let range = source.range(0, source.frame_count()).unwrap();
        let upgrade = ClipExportPlan::new(
            source,
            range,
            &ClipExportOptions {
                export_preset: ClipExportPreset::HigherEffort(VideoEncodingSpeed::Medium),
                ..Default::default()
            },
        )
        .unwrap();
        assert!(upgrade.is_preset_upgrade());
        std::fs::remove_file(&config.output_path).unwrap();

        let copy = dir.path().join("clip.mp4");
        let trim =
            crate::playback::ClipExportTask::start_delivery(upgrade.clone(), copy.clone(), true)
                .unwrap();
        let render = crate::playback::ClipExportTask::start_upgrade(upgrade).unwrap();
        let started = std::time::Instant::now();
        loop {
            let trim_progress = trim.snapshot();
            let render_progress = render.snapshot();
            if trim_progress.state != 0 && render_progress.state != 0 {
                assert_eq!(trim_progress.state, 3);
                assert_eq!(render_progress.state, 3);
                assert!(trim_progress.source_changed && render_progress.source_changed);
                break;
            }
            assert!(started.elapsed() < std::time::Duration::from_secs(10));
            std::thread::sleep(std::time::Duration::from_millis(1));
        }
        assert!(!copy.exists() && !config.output_path.exists());
    }

    #[test]
    fn upgrade_and_fallback_reject_a_replacement_with_the_same_size_and_mtime() {
        let directory = tempfile::tempdir().unwrap();
        let config = fixture(directory.path(), ExportFormat::Mp4);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[32; 32 * 24 * 4])
            .unwrap();
        encoder.finish_at_pts(3).unwrap();
        let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
        let range = source.range(0, source.frame_count()).unwrap();
        let plan = ClipExportPlan::new(
            source,
            range,
            &ClipExportOptions {
                export_preset: ClipExportPreset::HigherEffort(VideoEncodingSpeed::Medium),
                ..Default::default()
            },
        )
        .unwrap();
        assert!(plan.is_preset_upgrade());

        let replacement = directory.path().join("replacement.mp4");
        let saved = directory.path().join("saved.mp4");
        let moved = directory.path().join("original.mp4");
        std::fs::write(&saved, b"existing export").unwrap();
        let original = CaptureFile::read(&config.output_path).unwrap();
        std::fs::copy(&config.output_path, &replacement).unwrap();
        std::fs::OpenOptions::new()
            .write(true)
            .open(&replacement)
            .unwrap()
            .set_times(std::fs::FileTimes::new().set_modified(original.modified))
            .unwrap();
        std::fs::rename(&config.output_path, &moved).unwrap();
        std::fs::rename(replacement, &config.output_path).unwrap();
        let current = CaptureFile::read(&config.output_path).unwrap();
        assert_eq!(current.length, original.length);
        assert_eq!(current.modified, original.modified);
        assert_ne!(current.file_id, original.file_id);
        let bytes = std::fs::read(&config.output_path).unwrap();

        assert!(matches!(
            plan.upgrade_original(&CancellationToken::default(), |_| {}),
            Err(Error::SourceChanged)
        ));
        for destination in [None, Some(saved.as_path())] {
            assert!(matches!(
                plan.deliver_original(destination, &CancellationToken::default(), |_| {}),
                Err(Error::SourceChanged)
            ));
        }
        assert_eq!(std::fs::read(&config.output_path).unwrap(), bytes);
        assert_eq!(std::fs::read(&saved).unwrap(), b"existing export");

        std::fs::remove_file(&config.output_path).unwrap();
        std::fs::rename(&moved, &config.output_path).unwrap();
        let mut replaced_during_copy = false;
        assert!(matches!(
            plan.deliver_original(Some(&saved), &CancellationToken::default(), |_| {
                if !replaced_during_copy {
                    std::fs::rename(&config.output_path, &moved).unwrap();
                    std::fs::write(&config.output_path, b"replacement during the copy").unwrap();
                    replaced_during_copy = true;
                }
            }),
            Err(Error::SourceChanged)
        ));
        assert!(replaced_during_copy);
        assert_eq!(std::fs::read(&saved).unwrap(), b"existing export");
        std::fs::remove_file(&config.output_path).unwrap();
        std::fs::rename(&moved, &config.output_path).unwrap();
        for destination in [None, Some(saved.as_path())] {
            assert!(matches!(
                plan.deliver_original(destination, &CancellationToken::default(), |_| {}),
                Ok(ClipExportOutcome::ReusedSource)
            ));
        }
        assert_eq!(std::fs::read(&saved).unwrap(), bytes);
    }

    fn chroma_stripe(config: &StreamingEncoderConfig) -> ffmpeg::frame::Video {
        use ffmpeg::format::Pixel;
        // A single Cb column exposes any horizontal shift from a YUV -> RGB -> YUV round trip.
        let mut frame = ffmpeg::frame::Video::new(Pixel::YUV420P, config.width, config.height);
        frame.data_mut(0).fill(126);
        frame.data_mut(1).fill(128);
        frame.data_mut(2).fill(128);
        let stride = frame.stride(1);
        for row in frame.data_mut(1).chunks_exact_mut(stride) {
            row[32] = 176;
        }
        frame
    }

    #[test]
    fn playback_export_preserves_chroma_strokes_outside_the_overlay() {
        use ffmpeg::color::TransferCharacteristic;
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        (config.width, config.height) = (320, 192);
        config.video.speed = VideoEncodingSpeed::VeryFast;
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        let frame = chroma_stripe(&config);
        encoder.push_prepared_video_frame_at_pts(0, frame).unwrap();
        encoder.finish_at_pts(5).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let token = CancellationToken::default();
        let progress = PlaybackOverlay::ProgressBar {
            height: 7,
            rgba: [22, 119, 255, 255],
        };
        for (name, playback_overlay) in [
            ("progress", progress),
            #[cfg(any(windows, target_os = "macos"))]
            ("timer", PlaybackOverlay::PlaybackTime { rgba: [255; 4] }),
        ] {
            let output = dir.path().join(format!("{name}.mp4"));
            let options = ClipExportOptions {
                playback_overlay,
                ..Default::default()
            };
            source
                .export_with_options(
                    source.range(0, 5).unwrap(),
                    &options,
                    &output,
                    &token,
                    |_| {},
                )
                .unwrap();
            let clip = ClipSource::open(&output, config.clone()).unwrap();
            assert_eq!(clip.frame_count(), 5);
            let mut reader = VideoReader::open(clip, false).unwrap();
            for at in [0, 200_000, 400_000] {
                reader.read(at, &token).unwrap();
                let decoded = reader.current_frame().unwrap();
                assert_eq!(
                    decoded.color_transfer_characteristic(),
                    TransferCharacteristic::BT709
                );
                assert_eq!(decoded.chroma_location(), ffmpeg::chroma::Location::Left);
                let stripe = &decoded.data(1)[31..34];
                for (&sample, expected) in stripe.iter().zip([128, 176, 128]) {
                    assert!(
                        sample.abs_diff(expected) <= 3,
                        "{name} at {at} changed Cb samples {stripe:?}"
                    );
                }
            }
        }
    }

    #[cfg(target_os = "macos")]
    #[test]
    fn ordinary_srgb_trim_preserves_left_sited_chroma() {
        use ffmpeg::format::Pixel;
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        (config.width, config.height) = (320, 192);
        config.video.speed = VideoEncodingSpeed::VeryFast;
        let mut encoder = StreamingEncoder::builder(config.clone())
            .srgb_input()
            .create()
            .unwrap();
        assert_eq!(encoder.input_pixel_format(), Pixel::YUV420P);
        let frame = chroma_stripe(&config);
        for pts in 0..4 {
            encoder
                .push_prepared_video_frame_ref_at_pts(pts, &frame)
                .unwrap();
        }
        encoder.finish_at_pts(4).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let token = CancellationToken::default();
        let output = dir.path().join("trim.mp4");
        source
            .export(source.range(1, 4).unwrap(), &output, &token, |_| {})
            .unwrap();
        let trimmed = ClipSource::open(&output, config).unwrap();
        let mut reader = VideoReader::open(trimmed, false).unwrap();
        reader.read(0, &token).unwrap();
        let decoded = reader.current_frame().unwrap();
        assert_eq!(
            decoded.color_transfer_characteristic(),
            ffmpeg::color::TransferCharacteristic::IEC61966_2_1
        );
        assert_eq!(decoded.chroma_location(), ffmpeg::chroma::Location::Left);
        assert_eq!(decoded.format(), Pixel::YUV420P);
        let stripe = &decoded.data(1)[31..34];
        for (&sample, expected) in stripe.iter().zip([128, 176, 128]) {
            assert!(
                sample.abs_diff(expected) <= 3,
                "trimmed Cb samples {stripe:?}"
            );
        }
        let mut rgba = Vec::new();
        reader.copy_rgba(&mut rgba).unwrap();
        let blue = [63, 64, 65].map(|x: usize| rgba[4 * x + 2]);
        assert!(
            blue[0].abs_diff(blue[2]) <= 6 && blue[1] > blue[0].saturating_add(30),
            "preview blue samples {blue:?}"
        );
    }

    #[test]
    fn compact_trim_budgets_busy_excerpt_and_preserves_srgb() {
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        (config.width, config.height) = (192, 128);
        let mut encoder = StreamingEncoder::builder(config.clone())
            .source_encoding(Some(crate::presets::SourceVideoEncoding {
                preferred_encoder: None,
                target_rate: None,
                srgb: true,
                display_matrix: None,
            }))
            .create()
            .unwrap();
        let mut rgba = vec![255; 192 * 128 * 4];
        encoder.push_rgba_frame_at_pts(0, &rgba).unwrap();
        let mut random = 1u32;
        for pts in 400..410 {
            for pixel in rgba.chunks_exact_mut(4) {
                random = random.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                pixel[..3].copy_from_slice(&random.to_be_bytes()[..3]);
            }
            encoder.push_rgba_frame_at_pts(pts, &rgba).unwrap();
        }
        encoder.finish_at_pts(410).unwrap();
        let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
        let options = ClipExportOptions {
            export_preset: ClipExportPreset::HigherEffort(VideoEncodingSpeed::Medium),
            ..Default::default()
        };
        let plan = |range, options: &ClipExportOptions| {
            ClipExportPlan::new(Arc::clone(&source), range, options).unwrap()
        };
        let busy = plan(source.range(400, 410).unwrap(), &options);
        let quiet = plan(source.range(5, 25).unwrap(), &options);
        let token = CancellationToken::default();
        let rate = |plan: &ClipExportPlan| {
            let hint = plan.trim_encoding(&config, &token).unwrap().unwrap();
            assert!(hint.srgb && hint.preferred_encoder.is_none());
            hint.target_rate.unwrap()
        };
        assert!(rate(&busy) > rate(&quiet));
        let disabled = plan(busy.range, &ClipExportOptions::default());
        assert!(disabled.trim_encoding(&config, &token).unwrap().is_none());
        #[cfg(target_os = "macos")]
        {
            let ordinary = dir.path().join("ordinary-trim.mp4");
            disabled.export(&ordinary, &token, |_| {}).unwrap();
            let trimmed = ClipSource::open(&ordinary, config.clone()).unwrap();
            assert!(trimmed.original_video.unwrap().srgb);
        }
        let mut resized = config.clone();
        resized.width /= 2;
        assert!(busy.trim_encoding(&resized, &token).unwrap().is_none());
        let output = dir.path().join("trim.mp4");
        quiet.clone().export(&output, &token, |_| {}).unwrap();
        let trimmed = ClipSource::open(&output, config.clone()).unwrap();
        assert!(trimmed.original_video.unwrap().srgb);
        assert_eq!(trimmed.duration_us, quiet.range.duration_us());

        let full = source.range(0, source.frame_count()).unwrap();
        let high = |speed| {
            plan(
                full,
                &ClipExportOptions {
                    export_preset: ClipExportPreset::HigherEffort(speed),
                    ..Default::default()
                },
            )
        };
        for (encoder, equivalent) in [
            ("hevc_videotoolbox:2", true),
            ("h264_mf:1", true),
            ("h264_nvenc:6", false),
        ] {
            let previous = artifact_with_preset(
                high(VideoEncodingSpeed::VerySlow),
                &crate::presets::AppliedPreset::parse(encoder).unwrap(),
            );
            assert!(previous.matches(&high(VideoEncodingSpeed::VerySlow)));
            assert_eq!(
                previous.matches(&high(VideoEncodingSpeed::Placebo)),
                equivalent
            );
        }
    }

    #[test]
    fn maximum_uses_one_compact_pass_and_publishes_the_smaller_video() {
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        (config.width, config.height, config.fps) = (256, 144, 30);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        let mut pixels = vec![255; (256 * 144) * 4];
        let mut random = 1u32;
        for pts in 0..20 {
            for pixel in pixels.chunks_exact_mut(4) {
                random = random.wrapping_mul(1_664_525).wrapping_add(1_013_904_223);
                pixel[..3].fill((random >> 24) as u8);
            }
            encoder.push_rgba_frame_at_pts(pts, &pixels).unwrap();
        }
        encoder.finish_at_pts(20).unwrap();
        let original = std::fs::read(&config.output_path).unwrap();
        let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
        let full = source.range(0, source.frame_count()).unwrap();
        let plan = |speed| {
            ClipExportPlan::new(
                Arc::clone(&source),
                full,
                &ClipExportOptions {
                    export_preset: ClipExportPreset::HigherEffort(speed),
                    ..Default::default()
                },
            )
            .unwrap()
        };
        let token = CancellationToken::default();
        for preset in [VideoEncodingSpeed::VerySlow, VideoEncodingSpeed::Placebo] {
            let output = dir.path().join(format!("{preset:?}.mp4"));
            let mut progress = Vec::new();
            let outcome = plan(preset)
                .deliver(&output, false, &token, |value| progress.push(value))
                .unwrap();
            assert!(matches!(outcome, ClipExportOutcome::Written(_)));
            assert!(output.metadata().unwrap().len() < original.len() as u64);
            let result = ClipSource::open(&output, config.clone()).unwrap();
            assert!(encoder_preset(&result).matches_tier(preset));
            let input = ffmpeg::format::input(&output).unwrap();
            assert_eq!(
                input
                    .streams()
                    .best(ffmpeg::media::Type::Video)
                    .unwrap()
                    .frames(),
                20
            );
            assert!(progress.windows(2).all(|v| v[0] <= v[1]));
            assert_eq!(progress.last(), Some(&100.0));
        }
        assert_eq!(std::fs::read(&config.output_path).unwrap(), original);

        // Automatic replacement keeps the configured quality. On high-entropy
        // input, a forced bitrate cap can exhaust the buffer halfway through.
        let reference = dir.path().join("reference.mp4");
        std::fs::write(&reference, original).unwrap();
        let open = |path: &Path| {
            let clip = ClipSource::open(path, config.clone()).unwrap();
            VideoReader::open(clip, false).unwrap()
        };
        plan(VideoEncodingSpeed::Placebo)
            .upgrade_original(&token, |_| {})
            .unwrap();
        let (mut before, mut after) = (open(&reference), open(&config.output_path));
        let (mut a, mut b) = (Vec::new(), Vec::new());
        for i in 0..20 {
            let at = source.boundary(i);
            before.read(at, &token).unwrap();
            after.read(at, &token).unwrap();
            before.copy_rgba(&mut a).unwrap();
            after.copy_rgba(&mut b).unwrap();
            // This grayscale fixture needs only one channel. Bound gross detail
            // loss without tying the test to exact bytes from one x264 version.
            let squared_error: u64 = a
                .iter()
                .zip(&b)
                .step_by(4)
                .map(|(x, y)| u64::from(x.abs_diff(*y)).pow(2))
                .sum();
            assert!(squared_error <= 8 * 8 * (a.len() / 4) as u64, "picture {i}");
        }
    }

    #[test]
    fn full_mp4_reuses_only_known_base_preset_aliases() {
        use VideoEncodingSpeed::{Medium, Placebo, UltraFast, VeryFast, VerySlow};
        let dir = tempfile::tempdir().unwrap();
        let config = fixture(dir.path(), ExportFormat::Mp4);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[32; 32 * 24 * 4])
            .unwrap();
        encoder.finish_at_pts(3).unwrap();
        let mut capture = ClipSource::open(&config.output_path, config.clone()).unwrap();
        capture.config.execution_mode = ExportExecutionMode::HardwarePreferred;
        let full = capture.range(0, capture.frame_count()).unwrap();
        for (name, base, target, alias) in [
            ("h264_amf:0", VeryFast, UltraFast, true),
            ("h264_mf:1", VerySlow, Placebo, true),
            ("h264_videotoolbox:2", Placebo, VerySlow, true),
            ("h264_videotoolbox:11", Medium, Placebo, true),
            ("h264_nvenc:6", VerySlow, Placebo, false),
            ("libx264:8", VerySlow, Placebo, false),
            ("unknown", VerySlow, Placebo, false),
        ] {
            capture.config.video.speed = base;
            capture.original_video.as_mut().unwrap().encoder =
                crate::presets::AppliedPreset::parse(name);
            let mut config = capture.config.clone();
            config.video.speed = target;
            let plan = |export_preset| {
                ClipExportPlan::from_config(
                    Arc::new(capture.clone()),
                    full,
                    config.clone(),
                    &ClipExportOptions {
                        export_preset,
                        ..Default::default()
                    },
                )
                .unwrap()
            };
            assert_eq!(
                plan(ClipExportPreset::Disabled).reuses_source(),
                alias,
                "{name}"
            );
            // Even an alias needs the first requested compact pass.
            assert_eq!(
                plan(ClipExportPreset::HigherEffort(target)).is_preset_upgrade(),
                alias,
                "{name}"
            );
        }
    }

    #[test]
    fn hardware_and_software_fallback_cache_respect_the_new_base_preset() {
        use VideoEncodingSpeed::{Medium, Placebo, UltraFast, VeryFast, VerySlow};

        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Mp4);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[32; 32 * 24 * 4])
            .unwrap();
        encoder.finish_at_pts(3).unwrap();
        let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
        let range = source.range(0, 2).unwrap();
        config.execution_mode = ExportExecutionMode::HardwarePreferred;
        let plan = |base, export_preset| {
            let mut config = config.clone();
            config.video.speed = base;
            ClipExportPlan::from_config(
                source.clone(),
                range,
                config,
                &ClipExportOptions {
                    export_preset,
                    ..Default::default()
                },
            )
            .unwrap()
        };
        let compact = ClipExportPreset::HigherEffort(Medium);
        for encoder in ["libx264:5", "h264_nvenc:4", "h264_amf:1"] {
            let artifact = artifact_with_preset(
                plan(VeryFast, compact),
                &crate::presets::AppliedPreset::parse(encoder).unwrap(),
            );
            assert!(artifact.matches(&plan(UltraFast, compact)));
            assert!(!artifact.matches(&plan(VerySlow, compact)));
        }
        let disabled = ClipExportPreset::Disabled;
        let artifact = artifact_with_preset(
            plan(VerySlow, disabled),
            &crate::presets::AppliedPreset::parse("h264_mf:2").unwrap(),
        );
        assert!(artifact.matches(&plan(Placebo, disabled)));
        assert!(!artifact.matches(&plan(Medium, disabled)));
        assert!(!artifact.matches(&plan(Placebo, compact)));
        let capped = artifact_with_preset(
            plan(VerySlow, compact),
            &crate::presets::AppliedPreset::parse("h264_mf:1").unwrap(),
        );
        assert!(capped.matches(&plan(VerySlow, ClipExportPreset::HigherEffort(Placebo))));
        assert!(!capped.matches(&plan(VerySlow, disabled)));
    }

    #[test]
    fn full_mp4_preset_upgrade_keeps_late_video_frames_on_the_movie_clock() {
        for (fps, with_audio, frames, end_ms) in [
            (10, false, &[3, 7, 9][..], 975),
            (30, true, &[5, 13, 28][..], 975),
            (24, true, &[1, 2, 6, 10, 11, 12][..], 597),
            (24, false, &[0, 1, 5, 9, 10, 11][..], 555),
        ] {
            let dir = tempfile::tempdir().unwrap();
            let mut config = fixture(dir.path(), ExportFormat::Mp4);
            config.fps = fps;
            config.video.speed = VideoEncodingSpeed::VeryFast;
            if with_audio {
                config.audio.push(crate::StreamingAudioConfig::default());
            }
            let mut encoder = StreamingEncoder::builder(config.clone())
                .recoverable()
                .create()
                .unwrap();
            for (index, &pts) in frames.iter().enumerate() {
                encoder
                    .push_rgba_frame_at_pts(pts, &[20 + index as u8 * 13; 32 * 24 * 4])
                    .unwrap();
            }
            if let Some(audio) = config.audio.first() {
                encoder
                    .push_audio_track_pcm_i16_at_frame(&audio.track_id, 0, &[0; 48_000 * 2])
                    .unwrap();
            }
            encoder.finish_at_duration_ms(end_ms).unwrap();

            let read_timing = |path: &Path| {
                let mut input = ffmpeg::format::input(path).unwrap();
                let duration = input.duration();
                let video = input.streams().best(ffmpeg::media::Type::Video).unwrap();
                let index = video.index();
                let micros = |pts: i64| pts.rescale(video.time_base(), (1, 1_000_000));
                let start = micros(video.start_time());
                let end = micros(video.start_time() + video.duration());
                let audio = input.streams().best(ffmpeg::media::Type::Audio).map(|s| {
                    (
                        s.start_time().rescale(s.time_base(), (1, 1_000_000)),
                        s.duration(),
                    )
                });
                let mut pictures: Vec<_> = input
                    .packets()
                    .filter(|(stream, _)| stream.index() == index)
                    .map(|(stream, packet)| {
                        packet
                            .pts()
                            .unwrap()
                            .rescale(stream.time_base(), (1, 1_000_000))
                    })
                    .collect();
                pictures.sort_unstable();
                (start, end, audio, pictures, duration)
            };
            // Reserve a valid MP4 free box so even these tiny sparse fixtures take the
            // publish branch. Size selection is exercised independently below.
            use std::io::Write;
            let mut padding = [0; 4096];
            padding[..4].copy_from_slice(&4096u32.to_be_bytes());
            padding[4..8].copy_from_slice(b"free");
            std::fs::OpenOptions::new()
                .append(true)
                .open(&config.output_path)
                .unwrap()
                .write_all(&padding)
                .unwrap();
            let original = read_timing(&config.output_path);
            assert_eq!(original.0 > 0, frames[0] > 0);
            assert_eq!(original.3.len(), frames.len());
            assert_eq!(original.2.map(|(start, _)| start), with_audio.then_some(0));
            let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
            let duration_ms = original.4 as u64 / 1000;
            assert_eq!(source.duration_us, original.1 as u64);
            let range = source.range(0, source.frame_count()).unwrap();
            let plan = |preset| {
                ClipExportPlan::new(
                    source.clone(),
                    range,
                    &ClipExportOptions {
                        export_preset: ClipExportPreset::HigherEffort(preset),
                        ..Default::default()
                    },
                )
                .unwrap()
            };
            for preset in [
                VideoEncodingSpeed::UltraFast,
                VideoEncodingSpeed::Medium,
                VideoEncodingSpeed::Placebo,
            ] {
                let request = plan(preset);
                assert!(request.is_preset_upgrade());
                let copy = dir.path().join(format!("upgraded-{preset:?}.mp4"));
                request.export(&copy, &Default::default(), |_| {}).unwrap();
                assert_eq!(read_timing(&copy), original);
                let reopened = ClipSource::open(&copy, config.clone()).unwrap();
                let video = reopened.original_video.unwrap();
                assert_eq!(video.export_preset, Some(preset));
                assert_eq!(
                    video.export_base,
                    (config.video.speed > preset).then_some(config.video.speed)
                );
            }
            let task =
                crate::playback::ClipExportTask::start_upgrade(plan(VideoEncodingSpeed::Medium))
                    .unwrap();
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(10);
            while task.snapshot().state == 0 {
                assert!(std::time::Instant::now() < deadline);
                std::thread::sleep(std::time::Duration::from_millis(1));
            }
            assert_eq!(task.snapshot().state, 1);
            assert_eq!(plan(VideoEncodingSpeed::Medium).duration_ms(), duration_ms);
            assert_eq!(read_timing(&config.output_path), original);
            let result = ClipSource::open(&config.output_path, config.clone()).unwrap();
            assert!(encoder_preset(&result).matches_tier(VideoEncodingSpeed::Medium));
        }
    }

    #[test]
    fn mp4_clip_targets_preserve_the_requested_execution_mode() {
        let dir = tempfile::tempdir().unwrap();
        let source = Arc::new(still_recording(dir.path(), 128, 128));
        let range = source.range(0, source.frame_count()).unwrap();
        for mode in [
            ExportExecutionMode::HardwareOnly,
            ExportExecutionMode::HardwarePreferred,
            ExportExecutionMode::SoftwareOnly,
        ] {
            let options = ClipExportOptions {
                target: Some(ClipExportTarget {
                    format: ExportFormat::Mp4,
                    maximum_size: (64, 64),
                    fps: source.config.fps,
                    codec: source.config.codec,
                    video: source.config.video,
                    execution_mode: mode,
                    loop_images: false,
                    audio_bitrate_kbps: 160,
                }),
                ..Default::default()
            };
            let plan = ClipExportPlan::new(source.clone(), range, &options).unwrap();
            assert!(!plan.reuses_source());
            assert_eq!(plan.config.execution_mode, mode);
        }
    }

    #[test]
    fn whole_mp4_export_honors_an_explicit_base_preset() {
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        config.video.speed = VideoEncodingSpeed::VeryFast;
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[50; 32 * 24 * 4])
            .unwrap();
        encoder.finish_at_pts(3).unwrap();
        let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
        let range = source.range(0, source.frame_count()).unwrap();
        let mut target = ClipExportTarget {
            format: config.format,
            maximum_size: source.canvas(),
            fps: config.fps,
            codec: config.codec,
            video: config.video,
            execution_mode: config.execution_mode,
            loop_images: config.loop_animated_images,
            audio_bitrate_kbps: 160,
        };
        let passthrough = ClipExportPlan::new(
            source.clone(),
            range,
            &ClipExportOptions {
                target: Some(target.clone()),
                ..Default::default()
            },
        )
        .unwrap();
        assert!(passthrough.reuses_source());
        target.video.speed = VideoEncodingSpeed::Medium;
        let render = ClipExportPlan::new(
            source.clone(),
            range,
            &ClipExportOptions {
                target: Some(target),
                ..Default::default()
            },
        )
        .unwrap();
        let upgrade = ClipExportPlan::new(
            source,
            range,
            &ClipExportOptions {
                export_preset: ClipExportPreset::HigherEffort(VideoEncodingSpeed::Medium),
                ..Default::default()
            },
        )
        .unwrap();
        assert!(!render.reuses_source() && !render.is_preset_upgrade());
        assert!(!render.same_output(&passthrough) && !render.same_output(&upgrade));
        let output = dir.path().join("rendered.custom");
        std::fs::write(&output, b"previous export").unwrap();
        let token = CancellationToken::default();
        assert!(matches!(
            render.deliver(&output, true, &token, |_| token.cancel()),
            Err(Error::ExportCanceled)
        ));
        assert_eq!(std::fs::read(&output).unwrap(), b"previous export");
        let ClipExportOutcome::Written(result) = render
            .deliver(&output, true, &Default::default(), |_| {})
            .unwrap()
        else {
            panic!("the selected base preset requires a render");
        };
        assert!(result.matches(&render));
        assert_eq!(result.opened_video_encoder(), Some(("libx264", false)));
        let competing = dir.path().join("competing.mp4");
        let mut started = false;
        let result = render.deliver(&competing, false, &Default::default(), |_| {
            if !started {
                started = true;
                std::fs::write(&competing, b"another writer").unwrap();
            }
        });
        assert!(result.is_err());
        assert_eq!(std::fs::read(competing).unwrap(), b"another writer");
        let result = ClipSource::open(&output, config).unwrap();
        assert!(encoder_preset(&result).matches_tier(VideoEncodingSpeed::Medium));
    }

    #[cfg(target_os = "macos")]
    #[test]
    #[ignore = "requires a VideoToolbox encoder with two confirmed compression tiers"]
    fn videotoolbox_upgrade_and_edited_cache_use_the_device_tier() {
        use VideoEncodingSpeed::{Placebo, VeryFast, VerySlow};
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        config.width = 320;
        config.height = 240;
        config.execution_mode = ExportExecutionMode::HardwareOnly;
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        for i in 0..5 {
            push_intra_picture(&mut encoder, &config, i);
        }
        encoder.finish_at_duration_ms(500).unwrap();
        let source = Arc::new(ClipSource::open(&config.output_path, config.clone()).unwrap());
        let captured = encoder_preset(&source);
        assert_eq!(captured.encoder_name(), "h264_videotoolbox");
        let plan = |speed, range| {
            ClipExportPlan::new(
                source.clone(),
                range,
                &ClipExportOptions {
                    export_preset: ClipExportPreset::HigherEffort(speed),
                    ..Default::default()
                },
            )
            .unwrap()
        };
        let full = source.range(0, source.frame_count()).unwrap();
        assert!(plan(VeryFast, full).is_preset_upgrade());
        let upgraded_path = dir.path().join("upgraded.mp4");
        plan(VerySlow, full)
            .export(&upgraded_path, &Default::default(), |_| {})
            .unwrap();
        let upgraded = ClipSource::open(&upgraded_path, config).unwrap();
        assert!(encoder_preset(&upgraded).higher_than(captured));
        assert_eq!(upgraded.duration_us, source.duration_us);
        let range = source.range(1, 3).unwrap();
        let edited = plan(VerySlow, range);
        let ClipExportOutcome::Written(published) = edited
            .deliver(
                &dir.path().join("edited.mp4"),
                false,
                &Default::default(),
                |_| {},
            )
            .unwrap()
        else {
            panic!("an edited clip requires a render");
        };
        assert!(!edited.same_output(&plan(Placebo, range)));
        assert!(published.matches(&plan(Placebo, range)));
        assert!(!published.matches(&plan(VeryFast, range)));
    }

    #[test]
    fn a_fixed_rate_target_samples_variable_animation_delays_at_the_requested_times() {
        let directory = tempfile::tempdir().unwrap();
        let config = fixture(directory.path(), ExportFormat::Gif);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        let colors = [[220, 20, 20, 255], [20, 220, 20, 255], [20, 20, 220, 255]];
        for (slot, color) in [0, 2, 5].into_iter().zip(colors) {
            encoder
                .push_rgba_frame_at_pts(slot, &color.repeat(32 * 24))
                .unwrap();
        }
        encoder.finish_at_pts(9).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let range = TrimRange::new(150_000, 650_000, source.duration_us).unwrap();
        let options = ClipExportOptions {
            target: Some(ClipExportTarget {
                format: ExportFormat::Mp4,
                maximum_size: (32, 24),
                fps: 10,
                codec: config.codec,
                video: config.video,
                execution_mode: ExportExecutionMode::SoftwareOnly,
                loop_images: false,
                audio_bitrate_kbps: 128,
            }),
            ..Default::default()
        };
        let output = fixture(directory.path(), ExportFormat::Mp4);
        let token = CancellationToken::default();
        source
            .export_with_options(range, &options, &output.output_path, &token, |_| {})
            .unwrap();
        let result = ClipSource::open(&output.output_path, output.clone()).unwrap();
        assert_eq!(result.duration_us, 500_000);
        let mut video = VideoReader::open(result, false).unwrap();
        let mut rgba = Vec::new();
        for (slot, channel) in [0, 1, 1, 1, 2].into_iter().enumerate() {
            video.read(slot as u64 * 100_000, &token).unwrap();
            video.copy_rgba(&mut rgba).unwrap();
            assert!(rgba[channel] > 180, "slot {slot}: {:?}", &rgba[..4]);
        }
    }

    fn export_full_clip_as_apng(source: &ClipSource, directory: &Path) -> ClipSource {
        let mut output = fixture(directory, ExportFormat::Apng);
        output.fps = source.config.fps;
        let options = ClipExportOptions {
            target: Some(ClipExportTarget {
                format: ExportFormat::Apng,
                maximum_size: source.canvas(),
                fps: output.fps,
                codec: source.config.codec,
                video: source.config.video,
                execution_mode: ExportExecutionMode::SoftwareOnly,
                loop_images: true,
                audio_bitrate_kbps: 0,
            }),
            ..Default::default()
        };
        source
            .export_with_options(
                source.range(0, source.frame_count()).unwrap(),
                &options,
                &output.output_path,
                &CancellationToken::default(),
                |_| {},
            )
            .unwrap();
        ClipSource::open(&output.output_path, output.clone()).unwrap()
    }

    #[test]
    fn hevc_to_apng_preserves_alpha_from_the_decoded_frames() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Mp4);
        config.codec = VideoCodec::H265;
        std::fs::write(
            &config.output_path,
            include_bytes!("../tests/fixtures/hevc-alpha.mp4"),
        )
        .unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let output = export_full_clip_as_apng(&source, directory.path());
        assert_eq!(output.canvas(), (64, 64));
        assert_eq!(output.frame_count(), 2);

        let token = CancellationToken::default();
        let mut reader = VideoReader::open(output, false).unwrap();
        let mut rgba = Vec::new();
        for (timestamp, alpha) in [(0, [64, 192]), (100_000, [192, 64])] {
            reader.read(timestamp, &token).unwrap();
            reader.copy_rgba(&mut rgba).unwrap();
            assert!(
                rgba.chunks_exact(4)
                    .enumerate()
                    .all(|(index, pixel)| pixel[3] == alpha[(index % 64) / 32]),
                "unexpected alpha at {timestamp} microseconds"
            );
        }
    }

    #[test]
    fn apng_preserves_partial_alpha_erasures_and_unchanged_rows() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Apng);
        (config.width, config.height) = (103, 53);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        let mut pixels = [17, 41, 77, 255].repeat(103 * 53);
        let mut expected = Vec::new();
        // Cover the last partial block, two far corners with transparent
        // gaps, identical frames, and an erasure followed by a repaint.
        for (i, color) in [
            [0, 0, 0, 0],
            [88, 66, 44, 128],
            [88, 66, 44, 128],
            [0, 0, 0, 0],
            [11, 44, 99, 255],
        ]
        .into_iter()
        .enumerate()
        {
            let center = (25 * 103 + 32) * 4;
            pixels[center..][..4].copy_from_slice(&color);
            if i == 3 {
                let last = pixels.len() - 4;
                pixels[last..].copy_from_slice(&[33, 44, 55, 128]);
            }
            if i == 4 {
                pixels[..4].fill(255);
                let last = pixels.len() - 4;
                pixels[last..].fill(255);
            }
            encoder.push_rgba_frame_at_pts(i as u64, &pixels).unwrap();
            expected.push(pixels.clone());
        }
        encoder.finish_at_pts(expected.len() as u64).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let mut reader = VideoReader::open(source, false).unwrap();
        let mut actual = Vec::new();
        for (index, rgba) in expected.iter().enumerate() {
            reader
                .read(index as u64 * 100_000, &CancellationToken::default())
                .unwrap();
            reader.copy_rgba(&mut actual).unwrap();
            assert!(actual == *rgba, "APNG composition changed at frame {index}");
        }
    }

    #[test]
    fn sparse_mp4_to_apng_reuses_unchanged_pixels_between_distant_updates() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Mp4);
        (config.width, config.height) = (320, 180);
        let (width, height) = (config.width as usize, config.height as usize);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        let mut pixels = Vec::with_capacity(width * height * 4);
        let mut state = 42u32;
        for _ in 0..width * height {
            state ^= state << 13;
            state ^= state >> 17;
            state ^= state << 5;
            let gray = state as u8;
            pixels.extend([gray, gray, gray, 255]);
        }
        for pts in 0..12 {
            for (left, top) in [(4, 4), (width - 20, height - 20)] {
                for y in top..top + 16 {
                    for x in left..left + 16 {
                        let offset = (y * width + x) * 4;
                        pixels[offset..offset + 3].fill((pts * 20) as u8);
                    }
                }
            }
            encoder.push_rgba_frame_at_pts(pts, &pixels).unwrap();
        }
        encoder.finish_at_pts(12).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let output = export_full_clip_as_apng(&source, directory.path());
        assert_eq!(output.frame_count(), 12);

        // The first update spans both corners. Check that it blends over the retained
        // background. Later H.264 frames can also change pixels outside the two patches.
        let mut input = open_input(&output.path).unwrap();
        let mut packets = input.packets();
        let (_, first) = packets.next().unwrap();
        let (_, update) = packets.next().unwrap();
        // The demuxer starts each packet with fcTL. Its last two fields are dispose_op
        // and blend_op, following the 8-byte chunk header and 24 bytes of frame data.
        let control = |packet: &ffmpeg::Packet| {
            let data = packet.data().unwrap();
            assert_eq!(&data[4..8], b"fcTL");
            (data[32], data[33])
        };
        assert_eq!(control(&first).0, 0, "APNG_DISPOSE_OP_NONE");
        assert_eq!(control(&update).1, 1, "APNG_BLEND_OP_OVER");

        let token = CancellationToken::default();
        let mut original = VideoReader::open(source, false).unwrap();
        let mut exported = VideoReader::open(output, false).unwrap();
        let (mut expected, mut actual) = (Vec::new(), Vec::new());
        for index in 0..12 {
            let at = index * 100_000;
            original.read(at, &token).unwrap();
            exported.read(at, &token).unwrap();
            original.copy_rgba(&mut expected).unwrap();
            exported.copy_rgba(&mut actual).unwrap();
            assert!(
                actual == expected,
                "APNG differs from decoded MP4 at frame {index}"
            );
        }
    }

    #[test]
    fn exporting_a_sparse_mp4_preserves_long_holds_in_each_animation() {
        for width in [32, 36] {
            let directory = tempfile::tempdir().unwrap();
            let mut config = fixture(directory.path(), ExportFormat::Mp4);
            config.width = width;
            let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
            for (pts, color) in [(0, [255, 0, 0, 255]), (25, [0, 255, 0, 255])] {
                encoder
                    .push_rgba_frame_at_pts(pts, &color.repeat(width as usize * 24))
                    .unwrap();
            }
            encoder.finish_at_pts(34).unwrap();
            let clip = ClipSource::open(&config.output_path, config.clone()).unwrap();
            let token = CancellationToken::default();
            for format in [ExportFormat::Gif, ExportFormat::Apng, ExportFormat::Webp] {
                let mut output = fixture(directory.path(), format);
                output.fps = 20;
                let options = ClipExportOptions {
                    target: Some(ClipExportTarget {
                        format,
                        maximum_size: (width / 2, 12),
                        fps: output.fps,
                        codec: config.codec,
                        video: config.video,
                        execution_mode: ExportExecutionMode::SoftwareOnly,
                        loop_images: true,
                        audio_bitrate_kbps: 0,
                    }),
                    ..Default::default()
                };
                clip.export_with_options(
                    clip.range(0, 34).unwrap(),
                    &options,
                    &output.output_path,
                    &token,
                    |_| {},
                )
                .unwrap();
                let result = ClipSource::open(&output.output_path, output.clone()).unwrap();
                assert_eq!(
                    &*result.boundaries,
                    &[0, 2_500_000, 3_400_000],
                    "{format:?}"
                );
                assert_eq!((result.config.width, result.config.height), (width / 2, 12));
            }
        }
    }

    #[test]
    fn canceled_lookahead_preserves_long_seeks_and_known_holds() {
        let directory = tempfile::tempdir().unwrap();
        let config = fixture(directory.path(), ExportFormat::Mp4);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        for (pts, color) in [
            (0, [220, 20, 20, 255]),
            (1, [20, 220, 20, 255]),
            (23, [20, 20, 220, 255]),
        ] {
            encoder
                .push_rgba_frame_at_pts(pts, &color.repeat(32 * 24))
                .unwrap();
        }
        encoder.finish_at_pts(42).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let mut reader = VideoReader::open(source, false).unwrap();
        let token = CancellationToken::default();
        reader.read(0, &token).unwrap();

        let canceled = CancellationToken::default();
        canceled.cancel();
        assert!(matches!(
            reader.read(100_000, &canceled),
            Err(Error::ExportCanceled)
        ));
        assert!(reader.next.is_none());
        assert!(reader.needs_seek(2_000_000));
        reader.read(2_000_000, &token).unwrap();
        assert_eq!(reader.current.as_ref().unwrap().0, 100_000);
        assert!(!reader.needs_seek(2_200_000));

        reader.read(2_300_000, &token).unwrap();
        assert_eq!(reader.current.as_ref().unwrap().0, 2_300_000);
        assert!(reader.decoder_drained);
        assert!(!reader.needs_seek(4_000_000));
    }

    #[test]
    fn m4a_failed_publication_retains_only_live_recordings() {
        for live in [true, false] {
            let directory = tempfile::tempdir().unwrap();
            let mut config = fixture(directory.path(), ExportFormat::M4a);
            config.audio = vec![crate::StreamingAudioConfig::default()];
            let mut encoder = crate::streaming::AudioOnlyEncoder::create(&config).unwrap();
            if live {
                encoder.retain_failed_output();
            }
            encoder.push("mixed", 0, &vec![123; 4800 * 2]).unwrap();
            std::fs::create_dir(&config.output_path).unwrap();
            let error = encoder.finish(100_000, None).unwrap_err();
            assert!(config.output_path.is_dir());
            if live {
                let message = error.to_string();
                let retained = Path::new(
                    message
                        .split_once("recoverable media is retained in ")
                        .unwrap()
                        .1,
                );
                let path = retained.join(config.output_path.file_name().unwrap());
                let source = ClipSource::open(&path, config).unwrap();
                assert_eq!(source.duration_us, 100_000);
                assert_eq!(source.config.fps, 0);
                assert!(retained.join("timeline.txt").is_file());
            } else {
                assert_eq!(directory.path().read_dir().unwrap().count(), 1);
            }
        }
    }

    #[test]
    fn m4a_tracks_survive_trimming_and_tempo_changes() {
        fn amplitude(stereo: &[i16], hz: f64) -> f64 {
            let mut sin = 0.0;
            let mut cos = 0.0;
            for (i, sample) in stereo.iter().step_by(2).enumerate() {
                let phase = i as f64 * std::f64::consts::TAU * hz / 48_000.0;
                sin += f64::from(*sample) * phase.sin();
                cos += f64::from(*sample) * phase.cos();
            }
            sin.hypot(cos) / (stereo.len() / 2) as f64
        }
        for (bitrate, separate) in [(128, false), (160, true), (192, true)] {
            let dir = tempfile::tempdir().unwrap();
            let mut config = fixture(dir.path(), ExportFormat::M4a);
            let names: &[&str] = if separate {
                &["Speaker audio", "Microphone"]
            } else {
                &["Audio"]
            };
            config.audio = names
                .iter()
                .enumerate()
                .map(|(index, name)| crate::StreamingAudioConfig {
                    track_id: name.to_string(),
                    title: name.to_string(),
                    bitrate_kbps: bitrate,
                    default: index == 0,
                    ..Default::default()
                })
                .collect();
            let mut encoder = crate::streaming::AudioOnlyEncoder::create(&config).unwrap();
            for (track, name) in names.iter().enumerate() {
                let pcm: Vec<_> = (0..48_000)
                    .flat_map(|i| {
                        let tone = |hz: f64| {
                            6000.0 * (i as f64 * std::f64::consts::TAU * hz / 48_000.0).sin()
                        };
                        let value = if !separate {
                            tone(440.0) + tone(880.0)
                        } else if track == 0 {
                            tone(440.0)
                        } else {
                            tone(880.0)
                        };
                        [value as i16; 2]
                    })
                    .collect();
                encoder.push(name, 0, &pcm).unwrap();
            }
            encoder.finish(1_000_000, None).unwrap();
            let token = CancellationToken::default();
            let inspect = |path: &Path| {
                let input = open_input(path).unwrap();
                assert_eq!(input.metadata().get("major_brand"), Some("M4A "));
                let rates = vec![bitrate.to_string(); names.len()].join(",");
                assert_eq!(
                    input.metadata().get(crate::codec::AUDIO_BITRATES_METADATA),
                    Some(rates.as_str())
                );
                assert_eq!(input.nb_streams() as usize, names.len());
                assert!(
                    input
                        .streams()
                        .all(|s| s.parameters().id() == ffmpeg::codec::Id::AAC)
                );
            };
            inspect(&config.output_path);
            let original = ClipSource::open(&config.output_path, config.clone()).unwrap();
            assert_eq!(original.frame_count(), 1000);
            assert_eq!(original.boundary(137), 137_000);
            for speed in [100, 200] {
                let dest = dir.path().join(format!("trim-{speed}.m4a"));
                original
                    .export_with_speed(
                        original.range(137, 937).unwrap(),
                        PlaybackSpeed::from_percent(speed).unwrap(),
                        &dest,
                        &token,
                        |_| {},
                    )
                    .unwrap();
                inspect(&dest);
                let clip = ClipSource::open(&dest, config.clone()).unwrap();
                assert_eq!((clip.config.width, clip.config.height), (0, 0));
                assert_eq!(clip.duration_us, 800_000 * 100 / u64::from(speed));
                let mut reader = AudioReader::open(&clip).unwrap();
                let pcm = reader.read(4800, 4800, &token).unwrap();
                for (i, track) in clip.config.audio.iter().enumerate() {
                    assert_eq!(track.bitrate_kbps, bitrate);
                    assert_eq!(track.title, names[i]);
                    assert_eq!(track.default, i == 0);
                    for (source, hz) in [440.0, 880.0].into_iter().enumerate() {
                        let amplitude = amplitude(&pcm[i], hz);
                        if !separate || i == source {
                            assert!(
                                amplitude > 1500.0,
                                "missing {hz} Hz at {speed}%: {amplitude}"
                            );
                        } else {
                            assert!(amplitude < 150.0, "leaked {hz} Hz at {speed}%: {amplitude}");
                        }
                    }
                }
            }
        }
    }

    #[test]
    fn partial_mp4_trim_preserves_sparse_pictures_and_endpoint() {
        for codec in [VideoCodec::H264, VideoCodec::H265] {
            let directory = tempfile::tempdir().unwrap();
            let mut config = fixture(directory.path(), ExportFormat::Mp4);
            config.codec = codec;
            config.fps = 30;
            config.video.speed = VideoEncodingSpeed::Medium;
            let colors = [[220, 20, 20, 255], [20, 220, 20, 255], [20, 20, 220, 255]];
            let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
            for (index, color) in colors.iter().enumerate() {
                encoder
                    .push_rgba_frame_at_pts(index as u64 * 30, &color.repeat(32 * 24))
                    .unwrap();
            }
            encoder.finish_at_pts(90).unwrap();
            let original = std::fs::read(&config.output_path).unwrap();
            let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
            let destination = directory.path().join("sparse-trim.mp4");
            let token = CancellationToken::default();
            source
                .export(source.range(15, 75).unwrap(), &destination, &token, |_| {})
                .unwrap();
            let mut input = ffmpeg::format::input(&destination).unwrap();
            let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
            let time_base = stream.time_base();
            let mut timestamps: Vec<_> = input
                .packets()
                .map(|(_, packet)| packet.pts().unwrap().rescale(time_base, (1, 30)))
                .collect();
            timestamps.sort_unstable();
            assert_eq!(
                timestamps,
                [0, 15, 45],
                "{codec:?}: trim must retain sparse picture holds"
            );
            let trimmed = ClipSource::open(&destination, config.clone()).unwrap();
            assert_eq!(trimmed.duration_us, 2_000_000);
            assert_eq!(
                trimmed.frame_count(),
                60,
                "presentation slots remain seekable"
            );
            let mut reader = VideoReader::open(trimmed, false).unwrap();
            let mut pixels = Vec::new();
            for (at, color) in [
                (0, colors[0]),
                (499_999, colors[0]),
                (500_000, colors[1]),
                (1_499_999, colors[1]),
                (1_500_000, colors[2]),
                (1_999_999, colors[2]),
            ] {
                reader.read(at, &token).unwrap();
                reader.copy_rgba(&mut pixels).unwrap();
                assert!(
                    pixels[..3]
                        .iter()
                        .zip(color)
                        .all(|(a, b)| a.abs_diff(b) <= 15),
                    "{codec:?}: wrong picture at {at}: {:?}",
                    &pixels[..4]
                );
            }
            assert_eq!(std::fs::read(&config.output_path).unwrap(), original);
        }
    }

    #[test]
    fn partial_mp4_trim_preserves_audio_encoding_budget_and_mono() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Mp4);
        config.audio = [("System", 2, 160), ("Speech", 1, 96)]
            .into_iter()
            .map(|(id, channels, bitrate_kbps)| crate::StreamingAudioConfig {
                track_id: id.into(),
                title: id.into(),
                channels,
                bitrate_kbps,
                default: id == "System",
                ..Default::default()
            })
            .collect();
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[80; 32 * 24 * 4])
            .unwrap();
        for index in 0..150 {
            for track in &config.audio {
                let samples: Vec<_> = (index * 960..(index + 1) * 960)
                    .flat_map(|sample| {
                        let value = if (25..75).contains(&index) {
                            ((sample as f64 * std::f64::consts::TAU * 440.0 / 48_000.0).sin()
                                * 6000.0) as i16
                        } else {
                            0
                        };
                        std::iter::repeat_n(value, usize::from(track.channels))
                    })
                    .collect();
                encoder
                    .push_audio_track_pcm_i16_at_frame(&track.track_id, index * 960, &samples)
                    .unwrap();
            }
        }
        encoder.finish_at_duration_ms(3000).unwrap();
        let mut replay_config = config.clone();
        replay_config.audio.clear(); // Match the C API, which receives video options only.
        let source = ClipSource::open(&config.output_path, replay_config.clone()).unwrap();
        let mut input = ffmpeg::format::input(&config.output_path).unwrap();
        let expected_rates: Vec<_> = input
            .streams()
            .filter(|s| s.parameters().medium() == ffmpeg::media::Type::Audio)
            .map(|s| unsafe { ((*s.parameters().as_ptr()).bit_rate + 500) / 1000 })
            .collect();
        for (track, original) in source.config.audio.iter().zip(&config.audio) {
            assert_eq!(track.bitrate_kbps, original.bitrate_kbps);
        }
        assert!(
            expected_rates[1] < 64,
            "silence must not lower the next encode target"
        );
        // Legacy recordings lack target metadata. Preserve their measured budget.
        let legacy_path = directory.path().join("legacy-audio.mp4");
        let mut legacy = ffmpeg::format::output(&legacy_path).unwrap();
        for stream in input.streams() {
            let mut target = legacy
                .add_stream(ffmpeg::encoder::find(ffmpeg::codec::Id::None))
                .unwrap();
            target.set_parameters(stream.parameters());
            target.set_time_base(stream.time_base());
        }
        legacy.write_header().unwrap();
        for (stream, mut packet) in input.packets() {
            packet.rescale_ts(
                stream.time_base(),
                legacy.stream(stream.index()).unwrap().time_base(),
            );
            packet.set_position(-1);
            packet.write_interleaved(&mut legacy).unwrap();
        }
        legacy.write_trailer().unwrap();
        drop(legacy);
        let legacy_source = ClipSource::open(&legacy_path, replay_config).unwrap();
        for (track, rate) in legacy_source.config.audio.iter().zip(expected_rates) {
            assert_eq!(i64::from(track.bitrate_kbps), rate.clamp(8, 192));
        }
        assert_eq!(source.config.audio[1].channels, 1);
        assert!(
            source.config.audio[1].bitrate_kbps < 128,
            "speech bitrate must not be raised to 128 kbps"
        );
        for percent in [100, 200] {
            let destination = directory.path().join(format!("audio-trim-{percent}.mp4"));
            source
                .export_with_speed(
                    source.range(5, 25).unwrap(),
                    PlaybackSpeed::from_percent(percent).unwrap(),
                    &destination,
                    &CancellationToken::default(),
                    |_| {},
                )
                .unwrap();
            let mut output_config = config.clone();
            output_config.audio.clear();
            let trimmed = ClipSource::open(&destination, output_config).unwrap();
            assert_eq!(trimmed.config.audio[1].channels, 1);
            assert_eq!(trimmed.config.audio[1].title, "Speech");
            assert!(trimmed.config.audio[0].default);
            assert!(!trimmed.config.audio[1].default);
            assert_eq!(trimmed.duration_us, 2_000_000 * 100 / u64::from(percent));
            for (original, output) in source.config.audio.iter().zip(&trimmed.config.audio) {
                assert_eq!(output.bitrate_kbps, original.bitrate_kbps);
            }
            let mut reader = AudioReader::open(&trimmed).unwrap();
            let audio = reader
                .read(4800, 960, &CancellationToken::default())
                .unwrap();
            assert!(
                audio
                    .iter()
                    .all(|track| track.iter().any(|sample| sample.abs() > 1000)),
                "audio must survive trim and tempo conversion"
            );
        }
    }

    #[test]
    fn fractional_microsecond_boundaries_select_the_requested_picture_at_every_speed() {
        let colors = [
            [220, 20, 20, 255],
            [20, 220, 20, 255],
            [20, 20, 220, 255],
            [20, 220, 220, 255],
            [220, 20, 220, 255],
            [220, 220, 20, 255],
            [220, 220, 220, 255],
        ];
        for (fps, first) in [(60, 1), (144, 2)] {
            let directory = tempfile::tempdir().unwrap();
            let mut config = fixture(directory.path(), ExportFormat::Mp4);
            config.fps = fps;
            let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
            for (index, color) in colors.iter().enumerate() {
                encoder
                    .push_rgba_frame_at_pts(index as u64, &color.repeat(32 * 24))
                    .unwrap();
            }
            encoder.finish_at_pts(colors.len() as u64).unwrap();
            let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
            let token = CancellationToken::default();
            let mut reader = VideoReader::open(source.clone(), false).unwrap();
            let mut pixels = Vec::new();
            for (index, expected) in colors.iter().enumerate() {
                reader.read(source.boundary(index as u64), &token).unwrap();
                reader.copy_rgba(&mut pixels).unwrap();
                assert!(
                    pixels[..3]
                        .iter()
                        .zip(expected)
                        .all(|(a, b)| a.abs_diff(*b) <= 12),
                    "{fps} FPS boundary {index} chose the preceding picture: {:?} vs {expected:?}",
                    &pixels[..4]
                );
            }
            for percent in [25, 50, 75, 100, 125, 150, 175, 200, 300] {
                let destination = directory.path().join(format!("trim-{percent}.mp4"));
                source
                    .export_with_speed(
                        source.range(first, first + 4).unwrap(),
                        PlaybackSpeed::from_percent(percent).unwrap(),
                        &destination,
                        &token,
                        |_| {},
                    )
                    .unwrap();
                let output = ClipSource::open(&destination, config.clone()).unwrap();
                let mut reader = VideoReader::open(output, false).unwrap();
                reader.read(0, &token).unwrap();
                reader.copy_rgba(&mut pixels).unwrap();
                assert!(
                    pixels[..3]
                        .iter()
                        .zip(colors[first as usize])
                        .all(|(a, b)| a.abs_diff(b) <= 12),
                    "{fps} FPS {percent}% non-keyframe cut lost its first selected picture: {:?}",
                    &pixels[..4]
                );
            }
        }
    }

    fn still_recording(dir: &Path, width: u32, height: u32) -> ClipSource {
        let mut config = fixture(dir, ExportFormat::Mp4);
        (config.width, config.height) = (width, height);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[40, 40, 40, 255].repeat((width * height) as usize))
            .unwrap();
        encoder.finish_at_duration_ms(5000).unwrap();
        ClipSource::open(&config.output_path, config.clone()).unwrap()
    }

    #[test]
    fn playback_export_keeps_late_pictures_on_the_audio_clock() {
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        config.audio.push(crate::StreamingAudioConfig::default());
        let mut encoder = StreamingEncoder::builder(config.clone())
            .recoverable()
            .create()
            .unwrap();
        for (pts, gray) in [(3, 50), (7, 130), (9, 210)] {
            encoder
                .push_rgba_frame_at_pts(pts, &[gray; 32 * 24 * 4])
                .unwrap();
        }
        encoder
            .push_audio_track_pcm_i16_at_frame(&config.audio[0].track_id, 0, &[0; 96_000])
            .unwrap();
        encoder.finish_at_duration_ms(1000).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        assert_eq!(source.frame_count(), 10);
        assert_eq!(source.range(7, 10).unwrap().start_us, 700_000);
        let output = dir.path().join("bar.mp4");
        source
            .export_with_options(
                source.range(0, source.frame_count()).unwrap(),
                &ClipExportOptions {
                    playback_overlay: PlaybackOverlay::ProgressBar {
                        rgba: [255, 0, 0, 255],
                        height: 4,
                    },
                    ..Default::default()
                },
                &output,
                &Default::default(),
                |_| {},
            )
            .unwrap();
        config.output_path = output.clone();
        let clip = ClipSource::open(&output, config).unwrap();
        assert_eq!(clip.duration_us, 1_000_000);
        assert_eq!(clip.config.audio.len(), 1);
        let mut reader = VideoReader::open(clip, false).unwrap();
        let mut pixels = vec![];
        for (at, gray) in [(0, 50), (600_000, 50), (700_000, 130), (900_000, 210)] {
            reader.read(at, &Default::default()).unwrap();
            reader.copy_rgba(&mut pixels).unwrap();
            assert!(pixels[0].abs_diff(gray) < 12, "at {at} got {}", pixels[0]);
        }
    }

    #[test]
    fn animation_canvas_survives_reopening_hevc_with_default_mp4_settings() {
        for (width, height, speed, coded) in [
            (319, 239, VideoEncodingSpeed::UltraFast, (320, 240)),
            (11, 9, VideoEncodingSpeed::UltraFast, (16, 16)),
            (11, 9, VideoEncodingSpeed::Placebo, (32, 32)),
        ] {
            let dir = tempfile::tempdir().unwrap();
            let mut config = fixture(dir.path(), ExportFormat::Mp4);
            (config.width, config.height) = (width, height);
            config.codec = VideoCodec::H265;
            config.video.speed = speed;
            let path = config.output_path.clone();
            let profile = StreamingEncoderConfig::mp4(path.clone(), 0, 0, config.fps);
            let mut encoder = StreamingEncoder::builder(config)
                .pad_animation_canvas()
                .create()
                .unwrap();
            encoder
                .push_rgba_frame_at_pts(0, &vec![128; (width * height * 4) as usize])
                .unwrap();
            encoder.finish_at_duration_ms(500).unwrap();

            let source = ClipSource::open(&path, profile).unwrap();
            assert_eq!((source.config.width, source.config.height), coded);
            assert_eq!(source.canvas(), (width, height));
        }
    }

    #[test]
    fn animation_intermediate_preserves_odd_edges_through_playback_export() {
        for (width, height, codec) in [
            (33, 25, VideoCodec::H264),
            (33, 24, VideoCodec::H264),
            (32, 25, VideoCodec::H264),
            (11, 9, VideoCodec::H265),
        ] {
            let dir = tempfile::tempdir().unwrap();
            let mut config = fixture(dir.path(), ExportFormat::Mp4);
            config.codec = codec;
            (config.width, config.height) = (width, height);
            let mut encoder = StreamingEncoder::builder(config.clone())
                .pad_animation_canvas()
                .create()
                .unwrap();
            let mut pixels = [32, 32, 32, 255].repeat((width * height) as usize);
            for row in pixels.chunks_exact_mut(4 * width as usize) {
                row[4 * (width as usize - 1)..].fill(225);
            }
            pixels[4 * (width * (height - 1)) as usize..].fill(225);
            let returned = encoder
                .push_raster_rgba_frame_at_pts(0, pixels.clone().into())
                .unwrap();
            assert_eq!(&returned[..], &pixels);
            encoder.push_rgba_frame_at_pts(2, &pixels).unwrap();
            encoder.finish_at_duration_ms(500).unwrap();
            let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
            assert_eq!(source.canvas(), (width, height));
            let coded = if codec == VideoCodec::H265 {
                (16, 16)
            } else {
                (width.next_multiple_of(2), height.next_multiple_of(2))
            };
            assert_eq!((source.config.width, source.config.height), coded);
            let mut reader = VideoReader::open(source.clone(), false).unwrap();
            reader.read(0, &Default::default()).unwrap();
            let mut decoded = vec![];
            reader.copy_rgba(&mut decoded).unwrap();
            assert_eq!(decoded.len(), pixels.len());
            assert!(decoded[4 * (width - 1) as usize] > 170);
            assert!(decoded[4 * (width * (height - 1)) as usize] > 170);
            for format in [ExportFormat::Gif, ExportFormat::Apng, ExportFormat::Webp] {
                let output = dir.path().join(format!("bar.{}", format.file_extension()));
                let options = ClipExportOptions {
                    playback_overlay: PlaybackOverlay::ProgressBar {
                        rgba: [255, 0, 0, 255],
                        height: 4,
                    },
                    target: Some(ClipExportTarget {
                        format,
                        maximum_size: (320, 240),
                        fps: 10,
                        codec,
                        video: config.video,
                        execution_mode: format.encoder_mode(true),
                        loop_images: false,
                        audio_bitrate_kbps: 160,
                    }),
                    ..Default::default()
                };
                source
                    .export_with_options(
                        source.range(0, source.frame_count()).unwrap(),
                        &options,
                        &output,
                        &Default::default(),
                        |_| {},
                    )
                    .unwrap();
                let mut profile = config.clone();
                profile.format = format;
                profile.output_path = output.clone();
                let clip = ClipSource::open(&output, profile).unwrap();
                assert_eq!(clip.canvas(), (width, height));
                assert!(clip.frame_count() > 1);
            }
        }
    }

    #[cfg(any(windows, target_os = "macos"))]
    #[test]
    fn resized_playback_timer_respects_the_recorded_keyboard_reservation() {
        use snow_recording_effects::keyboard_overlay::{
            KeyEvent, KeyboardOverlay, KeyboardOverlayConfig,
        };
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        (config.width, config.height) = (1920, 180);
        let style = KeyboardOverlayConfig {
            font: None,
            keycap_size: 64,
            merge_consecutive_text: false,
            background_rgba: [255, 0, 0, 255],
            text_rgba: [255; 4],
            border_rgba: [255; 4],
            labels: Default::default(),
        };
        let rasterizer = snow_recording_effects::keyboard_rasterizer::create(&style).unwrap();
        let mut keyboard = KeyboardOverlay::new((1920, 180), rasterizer)
            .with_keycap_size(64)
            .reserve_playback_time(true, &style)
            .unwrap();
        keyboard.model.event(KeyEvent {
            action: snow_recording_model::input::KeyAction::Plain,
            key: 65,
            down: true,
            at_ms: 0,
            modifiers: vec![],
            label: "A".into(),
        });
        let mut image = [24, 24, 24, 255].repeat(1920 * 180);
        keyboard.draw(&mut image, 200).unwrap();
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder.push_rgba_frame_at_pts(0, &image).unwrap();
        encoder.finish_at_duration_ms(2000).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        for format in [ExportFormat::Apng, ExportFormat::Mp4] {
            let output = dir
                .path()
                .join("timer")
                .with_extension(format.file_extension());
            let options = ClipExportOptions {
                playback_overlay: PlaybackOverlay::PlaybackTime { rgba: [255; 4] },
                target: Some(ClipExportTarget {
                    format,
                    maximum_size: (854, 480),
                    fps: 10,
                    codec: VideoCodec::H264,
                    video: config.video,
                    execution_mode: ExportExecutionMode::SoftwareOnly,
                    loop_images: false,
                    audio_bitrate_kbps: 160,
                }),
                ..Default::default()
            };
            source
                .export_with_options(
                    source.range(0, source.frame_count()).unwrap(),
                    &options,
                    &output,
                    &Default::default(),
                    |_| {},
                )
                .unwrap();
            let mut config = config.clone();
            config.format = format;
            config.output_path = output.clone();
            let clip = ClipSource::open(&output, config).unwrap();
            assert_eq!(clip.canvas(), (854, 80));
            let mut reader = VideoReader::open(clip, false).unwrap();
            let mut pixels = vec![];
            reader.read(0, &Default::default()).unwrap();
            reader.copy_rgba(&mut pixels).unwrap();
            let (timer, keys) = pixels.split_at(854 * 30 * 4);
            assert!(timer.chunks_exact(4).any(|p| p[0] > 140 && p[1] > 140));
            assert!(
                keys.chunks_exact(4)
                    .filter(|p| p[0] > 150 && p[1] < 80)
                    .count()
                    > 400
            );
            let initial: Vec<_> = timer.chunks_exact(4).map(|p| p[1] > 140).collect();
            reader.read(1_000_000, &Default::default()).unwrap();
            reader.copy_rgba(&mut pixels).unwrap();
            let changed = pixels
                .chunks_exact(4)
                .zip(initial)
                .filter(|(p, lit)| (p[1] > 140) != *lit)
                .count();
            assert!(
                changed > 5,
                "{format:?} must refresh the resized timer on a hold"
            );
        }
    }

    #[test]
    fn playback_bar_reuses_only_the_clean_background_of_each_held_picture() {
        let dir = tempfile::tempdir().unwrap();
        let mut config = fixture(dir.path(), ExportFormat::Mp4);
        // Padded decode rows use the same scratch buffer as the held resized image.
        (config.width, config.height) = (318, 190);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        for (pts, gray) in [(0, 64), (5, 192)] {
            encoder
                .push_rgba_frame_at_pts(pts, &[gray, gray, gray, 255].repeat(318 * 190))
                .unwrap();
        }
        encoder.finish_at_pts(10).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let token = CancellationToken::default();
        for maximum_size in [(318, 190), (160, 96)] {
            let output = dir.path().join(format!("bar-{}.mp4", maximum_size.0));
            let options = ClipExportOptions {
                speed: PlaybackSpeed::from_percent(50).unwrap(),
                playback_overlay: PlaybackOverlay::ProgressBar {
                    rgba: [255, 0, 0, 128],
                    height: 8,
                },
                target: Some(ClipExportTarget {
                    format: ExportFormat::Mp4,
                    maximum_size,
                    fps: config.fps,
                    codec: config.codec,
                    video: config.video,
                    execution_mode: ExportExecutionMode::SoftwareOnly,
                    loop_images: false,
                    audio_bitrate_kbps: 160,
                }),
                ..Default::default()
            };
            source
                .export_with_options(
                    source.range(0, 10).unwrap(),
                    &options,
                    &output,
                    &token,
                    |_| {},
                )
                .unwrap();
            let clip = ClipSource::open(&output, config.clone()).unwrap();
            let (width, height) = clip.canvas();
            assert_eq!(clip.frame_count(), 20);
            let mut reader = VideoReader::open(clip, false).unwrap();
            let mut pixels = vec![];
            for index in 0..20 {
                reader.read(index * 100_000, &token).unwrap();
                reader.copy_rgba(&mut pixels).unwrap();
                let gray: u8 = if index < 10 { 64 } else { 192 };
                assert!(pixels[0].abs_diff(gray) < 12, "stale background at {index}");
                if index >= 2 {
                    // Translucent paint must be applied once, even late in a hold.
                    let at = (((height - 4) * width + 4) * 4) as usize;
                    assert!(pixels[at].abs_diff(128 + gray / 2) < 16, "red at {index}");
                    assert!(pixels[at + 1].abs_diff(gray / 2) < 16, "green at {index}");
                }
            }
        }
    }

    #[test]
    fn playback_bar_advances_over_a_held_picture_on_the_final_output_grid() {
        let dir = tempfile::tempdir().unwrap();
        let source = still_recording(dir.path(), 128, 96);
        let range = source.range(5, 45).unwrap();
        for format in [
            ExportFormat::Mp4,
            ExportFormat::Gif,
            ExportFormat::Apng,
            ExportFormat::Webp,
        ] {
            let output = dir.path().join(format!("bar.{}", format.file_extension()));
            let options = ClipExportOptions {
                speed: PlaybackSpeed::from_percent(200).unwrap(),
                playback_overlay: PlaybackOverlay::ProgressBar {
                    rgba: [255, 0, 0, 255],
                    height: 6,
                },
                target: Some(ClipExportTarget {
                    format,
                    maximum_size: (64, 48),
                    fps: 5,
                    codec: VideoCodec::H264,
                    video: source.config.video,
                    execution_mode: ExportExecutionMode::SoftwareOnly,
                    loop_images: false,
                    audio_bitrate_kbps: 160,
                }),
                ..Default::default()
            };
            source
                .export_with_options(range, &options, &output, &Default::default(), |_| {})
                .unwrap();
            let mut profile = source.config.clone();
            profile.format = format;
            profile.fps = 5;
            profile.output_path = output.clone();
            let clip = ClipSource::open(&output, profile).unwrap();
            assert_eq!(clip.canvas(), (64, 48));
            assert!(
                clip.duration_us.abs_diff(2_000_000) <= 10_000,
                "{format:?} {}",
                clip.duration_us
            );
            let mut reader = VideoReader::open(clip, false).unwrap();
            let mut pixels = vec![];
            for (at, min, max) in [(0, 0, 1), (1_000_000, 30, 38), (1_800_000, 63, 64)] {
                reader.read(at, &Default::default()).unwrap();
                reader.copy_rgba(&mut pixels).unwrap();
                let red = |y: usize| {
                    pixels
                        .chunks_exact(4)
                        .skip(64 * y)
                        .take(64)
                        .filter(|p| p[0] > 160 && p[1] < 90)
                        .count()
                };
                let filled = red(43);
                assert!((min..=max).contains(&filled), "{format:?} {at}: {filled}");
                assert_eq!(red(40), 0);
            }
        }
    }

    #[cfg(any(windows, target_os = "macos"))]
    #[test]
    fn playback_timer_reaches_the_exact_retimed_end_on_a_static_desktop() {
        let dir = tempfile::tempdir().unwrap();
        let source = still_recording(dir.path(), 480, 128);
        let output = dir.path().join("timer.mp4");
        let options = ClipExportOptions {
            speed: PlaybackSpeed::from_percent(200).unwrap(),
            playback_overlay: PlaybackOverlay::PlaybackTime { rgba: [255; 4] },
            ..Default::default()
        };
        source
            .export_with_options(
                source.range(5, 45).unwrap(),
                &options,
                &output,
                &Default::default(),
                |_| {},
            )
            .unwrap();
        let clip = ClipSource::open(&output, source.config.clone()).unwrap();
        assert_eq!(clip.duration_us, 2_000_000);
        let mut reader = VideoReader::open(clip, false).unwrap();
        let mut badge = |at| {
            let mut pixels = vec![];
            reader.read(at, &Default::default()).unwrap();
            reader.copy_rgba(&mut pixels).unwrap();
            let mask: Vec<_> = pixels
                .chunks_exact(4)
                .take(480 * 80)
                .map(|p| p[0] > 140)
                .collect();
            assert!(mask.iter().filter(|&&b| b).count() > 100);
            mask
        };
        let start = badge(0);
        let second = badge(1_000_000);
        let end = badge(1_900_000);
        for (a, b) in [(&start, &second), (&second, &end), (&start, &end)] {
            assert!(a.iter().zip(b).filter(|(a, b)| a != b).count() > 20);
        }
    }

    #[test]
    fn clip_trim_preserves_frames_and_sources_in_every_recording_format() {
        for format in [
            ExportFormat::Mp4,
            ExportFormat::Gif,
            ExportFormat::Apng,
            ExportFormat::Webp,
        ] {
            let directory = tempfile::tempdir().unwrap();
            let config = fixture(directory.path(), format);
            let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
            for (pts, color) in [
                (0, [220, 20, 20, 255]),
                (2, [20, 220, 20, 255]),
                (5, [20, 20, 220, 255]),
            ] {
                let pixels = color.repeat(32 * 24);
                encoder.push_rgba_frame_at_pts(pts, &pixels).unwrap();
            }
            encoder.finish_at_duration_ms(900).unwrap();
            let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
            assert!(
                source.duration_us.abs_diff(900_000) <= 10_000,
                "{format:?}: {}",
                source.duration_us
            );
            let first = source.frame_at(200_000);
            let end = source.frame_at(500_000);
            let range = source.range(first, end).unwrap();
            let path = directory
                .path()
                .join(format!("trim.{}", format.file_extension()));
            source
                .export(range, &path, &CancellationToken::default(), |_| {})
                .unwrap();
            assert!(
                config.output_path.exists(),
                "export must preserve its source"
            );
            let trimmed = ClipSource::open(&path, config.clone()).unwrap();
            assert!(
                trimmed.duration_us.abs_diff(300_000) <= 10_000,
                "{format:?}: {}",
                trimmed.duration_us
            );
            let mut reader = VideoReader::open(trimmed, false).unwrap();
            reader.read(0, &CancellationToken::default()).unwrap();
            let mut pixels = Vec::new();
            reader.copy_rgba(&mut pixels).unwrap();
            assert!(
                pixels[1] > pixels[0] + 80 && pixels[1] > pixels[2] + 80,
                "first trimmed frame must be green: {:?}",
                &pixels[..4]
            );
            let second = directory
                .path()
                .join(format!("again.{}", format.file_extension()));
            source
                .export(
                    source.range(0, 1).unwrap(),
                    &second,
                    &CancellationToken::default(),
                    |_| {},
                )
                .unwrap();
            assert!(second.exists());
            let one = ClipSource::open(&second, config.clone()).unwrap();
            assert!(
                one.duration_us.abs_diff(source.boundary(1)) < 2000,
                "one-frame {format:?}: {}",
                one.duration_us
            );
            if format.is_animated_image() {
                assert_eq!(one.frame_count(), 1);
            }
            let copy = directory
                .path()
                .join(format!("full.{}", format.file_extension()));
            source
                .export(
                    source.range(0, source.frame_count()).unwrap(),
                    &copy,
                    &CancellationToken::default(),
                    |_| {},
                )
                .unwrap();
            assert_eq!(
                std::fs::read(&copy).unwrap(),
                std::fs::read(&config.output_path).unwrap()
            );
        }
    }

    #[test]
    fn trim_speed_preserves_selected_start_and_retimes_every_container() {
        for format in [
            ExportFormat::Mp4,
            ExportFormat::Gif,
            ExportFormat::Apng,
            ExportFormat::Webp,
        ] {
            let directory = tempfile::tempdir().unwrap();
            let config = fixture(directory.path(), format);
            let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
            for index in 0..9 {
                let color = [20 + index as u8 * 20, 220 - index as u8 * 20, 40, 255];
                encoder
                    .push_rgba_frame_at_pts(index, &color.repeat(32 * 24))
                    .unwrap();
            }
            encoder.finish_at_duration_ms(900).unwrap();
            let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
            let range = source.range(1, 8).unwrap();
            for percent in [25, 50, 75, 100, 125, 150, 175, 200, 300] {
                let speed = PlaybackSpeed::from_percent(percent).unwrap();
                let path = directory
                    .path()
                    .join(format!("speed-{percent}.{}", format.file_extension()));
                let mut progress = Vec::new();
                source
                    .export_with_speed(
                        range,
                        speed,
                        &path,
                        &CancellationToken::default(),
                        |value| progress.push(value),
                    )
                    .unwrap();
                assert_eq!(progress.last(), Some(&100.0));
                assert!(progress.windows(2).all(|pair| pair[0] <= pair[1]));
                let trimmed = ClipSource::open(&path, config.clone()).unwrap();
                let expected = speed.output_duration_us(range.duration_us()).unwrap();
                assert!(
                    trimmed.duration_us.abs_diff(expected) <= 10_000,
                    "{format:?} {percent}%: {} vs {expected}",
                    trimmed.duration_us
                );
                let mut reader = VideoReader::open(trimmed, false).unwrap();
                reader.read(0, &CancellationToken::default()).unwrap();
                let mut pixels = Vec::new();
                reader.copy_rgba(&mut pixels).unwrap();
                assert!(
                    pixels[1] > pixels[0] + 100,
                    "{format:?} {percent}% changed the selected first picture"
                );
            }
            assert!(source.path.exists());
        }
    }

    #[test]
    fn fast_gif_collapses_sub_tick_boundaries_without_drift_or_losing_first_picture() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Gif);
        config.fps = 100;
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        for index in 0..9 {
            let color = if index == 0 {
                [220, 20, 20, 255]
            } else {
                [20, 220, 20, 255]
            };
            encoder
                .push_rgba_frame_at_pts(index, &color.repeat(32 * 24))
                .unwrap();
        }
        encoder.finish_at_duration_ms(90).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let path = directory.path().join("fast.gif");
        source
            .export_with_speed(
                source.range(0, source.frame_count()).unwrap(),
                PlaybackSpeed::from_percent(300).unwrap(),
                &path,
                &CancellationToken::default(),
                |_| {},
            )
            .unwrap();
        let trimmed = ClipSource::open(&path, config).unwrap();
        assert_eq!(trimmed.duration_us, 30_000);
        let mut reader = VideoReader::open(trimmed, false).unwrap();
        reader.read(0, &CancellationToken::default()).unwrap();
        let mut pixels = Vec::new();
        reader.copy_rgba(&mut pixels).unwrap();
        assert!(pixels[0] > pixels[1] + 100);
    }

    #[test]
    fn retimed_mp4_keeps_the_recording_frame_rate_without_extra_endpoint_slots() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Mp4);
        config.fps = 60;
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        for index in 0..60 {
            encoder
                .push_rgba_frame_at_pts(
                    index,
                    &[20 + index as u8 * 3, 80, 200, 255].repeat(32 * 24),
                )
                .unwrap();
        }
        encoder.finish_at_duration_ms(1000).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        for percent in [25, 300] {
            let path = directory.path().join(format!("retimed-{percent}.mp4"));
            source
                .export_with_speed(
                    source.range(0, source.frame_count()).unwrap(),
                    PlaybackSpeed::from_percent(percent).unwrap(),
                    &path,
                    &CancellationToken::default(),
                    |_| {},
                )
                .unwrap();
            let mut input = open_input(&path).unwrap();
            let stream = input.streams().best(ffmpeg::media::Type::Video).unwrap();
            let index = stream.index();
            let rate = stream.rate();
            let average = stream.avg_frame_rate();
            let packets = input
                .packets()
                .filter(|(stream, _)| stream.index() == index)
                .count();
            assert_eq!(
                rate,
                ffmpeg::Rational(60, 1),
                "nominal={rate:?}, average={average:?}, packets={packets}"
            );
            assert_eq!(
                average,
                ffmpeg::Rational(60, 1),
                "nominal={rate:?}, average={average:?}, packets={packets}"
            );
            assert_eq!(
                packets as u64,
                PlaybackSpeed::from_percent(percent)
                    .unwrap()
                    .output_frame_count(1_000_000, 60)
                    .unwrap()
            );
            let mut config = config.clone();
            config.output_path = path.clone();
            let exported = ClipSource::open(&path, config).unwrap();
            assert_eq!(exported.frame_count(), packets as u64);
        }
        let path = directory.path().join("four-slots.mp4");
        source
            .export_with_speed(
                source.range(0, 5).unwrap(),
                PlaybackSpeed::from_percent(125).unwrap(),
                &path,
                &CancellationToken::default(),
                |_| {},
            )
            .unwrap();
        let mut output_config = config.clone();
        output_config.output_path = path.clone();
        let exported = ClipSource::open(&path, output_config).unwrap();
        assert_eq!(
            exported.frame_count(),
            4,
            "microsecond import rounding must not add a presentation slot"
        );
        assert!(exported.range(4, 5).is_err());
    }

    #[test]
    fn retimed_fractional_frame_ranges_keep_exact_slot_counts() {
        for fps in [60, 144] {
            let directory = tempfile::tempdir().unwrap();
            let mut config = fixture(directory.path(), ExportFormat::Mp4);
            config.fps = fps;
            let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
            for index in 0..12 {
                encoder
                    .push_rgba_frame_at_pts(index, &[220, 20, 40, 255].repeat(32 * 24))
                    .unwrap();
            }
            encoder.finish_at_pts(12).unwrap();
            let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
            for (first, end) in [(1, 2), (2, 4), (1, 6), (11, 12), (0, 12)] {
                for percent in [25, 50, 75, 100, 125, 150, 175, 200, 300] {
                    let destination = directory
                        .path()
                        .join(format!("exact-{first}-{end}-{percent}.mp4"));
                    source
                        .export_with_speed(
                            source.range(first, end).unwrap(),
                            PlaybackSpeed::from_percent(percent).unwrap(),
                            &destination,
                            &CancellationToken::default(),
                            |_| {},
                        )
                        .unwrap();
                    let mut input = open_input(&destination).unwrap();
                    let video = input.streams().best(ffmpeg::media::Type::Video).unwrap();
                    let id = video.index();
                    let time_base = video.time_base();
                    let duration = video.duration().rescale(time_base, (1, 1_000_000));
                    let packets: Vec<_> = input
                        .packets()
                        .filter(|(stream, _)| stream.index() == id)
                        .map(|(_, packet)| {
                            packet.pts().unwrap().rescale(time_base, (1, fps as i32))
                        })
                        .collect();
                    let expected_frames = ((end - first) * 100).div_ceil(u64::from(percent));
                    if percent == 100 && (first != 0 || end != 12) {
                        assert_eq!(packets, vec![0], "unchanged pictures share one sample");
                    } else {
                        assert_eq!(
                            packets,
                            (0..expected_frames as i64).collect::<Vec<_>>(),
                            "{fps} FPS [{first}, {end}) at {percent}% must not gain rounded slots"
                        );
                    }
                    let expected_us = ((end - first) * 100 * 1_000_000)
                        .div_ceil(u64::from(fps) * u64::from(percent));
                    assert!(duration.abs_diff(expected_us as i64) <= 100);
                    let exported = ClipSource::open(&destination, config.clone()).unwrap();
                    assert_eq!(exported.frame_count(), expected_frames);
                }
            }
        }
    }

    #[test]
    fn retimed_final_native_frame_keeps_its_partial_duration() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Mp4);
        config.fps = 60;
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        for index in 0..7 {
            encoder
                .push_rgba_frame_at_pts(index, &[220, 20, 40, 255].repeat(32 * 24))
                .unwrap();
        }
        encoder
            .finish_at_duration_us_cancelable(101_000, &CancellationToken::default())
            .unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        assert_eq!(source.frame_count(), 7);
        for percent in [25, 50, 75, 100, 125, 150, 175, 200, 300] {
            let speed = PlaybackSpeed::from_percent(percent).unwrap();
            let range = source.range(6, 7).unwrap();
            let timing = source.output_timing(range, speed).unwrap();
            assert_eq!(timing.frame_count().unwrap(), 1);
            assert!(
                timing
                    .duration_us()
                    .unwrap()
                    .abs_diff((100_000u64).div_ceil(u64::from(percent)))
                    <= 100
            );
            let destination = directory.path().join(format!("partial-{percent}.mp4"));
            source
                .export_with_speed(
                    range,
                    speed,
                    &destination,
                    &CancellationToken::default(),
                    |_| {},
                )
                .unwrap();
            let output = ClipSource::open(&destination, config.clone()).unwrap();
            assert_eq!(output.frame_count(), 1);
            assert!(output.duration_us.abs_diff(timing.duration_us().unwrap()) <= 100);
        }
    }

    #[test]
    fn prepared_sdr_repeats_preserve_the_existing_encoder_color_conversion() {
        let directory = tempfile::tempdir().unwrap();
        let config = fixture(directory.path(), ExportFormat::Mp4);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        for index in 0..10 {
            let pixels: Vec<u8> = (0..32 * 24)
                .flat_map(|pixel| {
                    [
                        ((pixel * 17 + index * 13) % 256) as u8,
                        ((pixel * 43 + index * 29) % 256) as u8,
                        ((pixel * 71 + index * 7) % 256) as u8,
                        255,
                    ]
                })
                .collect();
            encoder.push_rgba_frame_at_pts(index, &pixels).unwrap();
        }
        encoder.finish_at_duration_ms(1000).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let range = source.range(2, 8).unwrap();
        let mut expected = Vec::new();
        for percent in [100, 25, 300] {
            let output = directory.path().join(format!("colors-{percent}.mp4"));
            source
                .export_with_speed(
                    range,
                    PlaybackSpeed::from_percent(percent).unwrap(),
                    &output,
                    &CancellationToken::default(),
                    |_| {},
                )
                .unwrap();
            let mut output_config = config.clone();
            output_config.output_path = output.clone();
            let output_source = ClipSource::open(&output, output_config).unwrap();
            let mut reader = VideoReader::open(output_source, false).unwrap();
            reader.read(0, &CancellationToken::default()).unwrap();
            let mut pixels = Vec::new();
            reader.copy_rgba(&mut pixels).unwrap();
            if percent == 100 {
                expected = pixels;
            } else {
                assert_eq!(
                    pixels, expected,
                    "prepared frame changed SDR color at {percent}%"
                );
            }
        }
    }

    #[test]
    fn clips_reject_hdr_input_before_export() {
        let directory = tempfile::tempdir().unwrap();
        let config = fixture(directory.path(), ExportFormat::Mp4);
        std::fs::write(
            &config.output_path,
            include_bytes!("../tests/fixtures/hdr10-sparse.mp4"),
        )
        .unwrap();
        assert!(matches!(
            ClipSource::open(&config.output_path, config.clone()),
            Err(Error::Decode(_))
        ));
    }

    #[test]
    fn trim_rebases_separate_audio_tracks_and_preserves_silence() {
        let directory = tempfile::tempdir().unwrap();
        let mut config = fixture(directory.path(), ExportFormat::Mp4);
        config.audio = ["System", "Microphone"]
            .into_iter()
            .enumerate()
            .map(|(i, title)| crate::StreamingAudioConfig {
                track_id: title.into(),
                title: title.into(),
                default: i == 0,
                ..Default::default()
            })
            .collect();
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        for index in 0..20 {
            encoder
                .push_rgba_frame_at_pts(index, &[20, 80, 140, 255].repeat(32 * 24))
                .unwrap();
            for (track, hz) in config.audio.iter().zip([440.0, 880.0]) {
                let samples: Vec<i16> = (index * 4800..(index + 1) * 4800)
                    .flat_map(|sample| {
                        let value = if sample >= 72_000 {
                            0
                        } else {
                            ((sample as f64 * std::f64::consts::TAU * hz / 48_000.0).sin() * 6000.0)
                                as i16
                        };
                        [value, value]
                    })
                    .collect();
                encoder
                    .push_audio_track_pcm_i16_at_frame(&track.track_id, index * 4800, &samples)
                    .unwrap();
            }
        }
        encoder.finish_at_duration_ms(2000).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        assert_eq!(
            source.duration_us, 2_000_000,
            "audio codec padding must not extend the video timeline"
        );
        let destination = directory.path().join("audio-trim.mp4");
        let token = CancellationToken::default();
        source
            .export(source.range(3, 13).unwrap(), &destination, &token, |_| {})
            .unwrap();
        let trimmed = ClipSource::open(&destination, config.clone()).unwrap();
        assert_eq!(trimmed.duration_us, 1_000_000);
        assert_eq!(trimmed.config.audio.len(), 2);
        assert_eq!(trimmed.config.audio[1].title, "Microphone");
        let mut original = AudioReader::open(&source).unwrap();
        let mut cut = AudioReader::open(&trimmed).unwrap();
        let expected = original.read(14_400 + 4000, 4000, &token).unwrap();
        let actual = cut.read(4000, 4000, &token).unwrap();
        for (a, b) in expected.iter().zip(actual) {
            let dot: f64 = a
                .iter()
                .zip(b)
                .map(|(x, y)| f64::from(*x) * f64::from(*y))
                .sum();
            let norm = (a.iter().map(|x| f64::from(*x).powi(2)).sum::<f64>()
                * b.iter().map(|x| f64::from(*x).powi(2)).sum::<f64>())
            .sqrt();
            assert!(
                dot / norm > 0.95,
                "trim audio must stay aligned with the source: {}",
                dot / norm
            );
        }
        let silence = directory.path().join("silence.mp4");
        source
            .export(source.range(17, 20).unwrap(), &silence, &token, |_| {})
            .unwrap();
        let silent = ClipSource::open(&silence, config).unwrap();
        let mut reader = AudioReader::open(&silent).unwrap();
        assert!(
            reader
                .read(2000, 960, &token)
                .unwrap()
                .iter()
                .flatten()
                .all(|sample| sample.abs() < 10)
        );
    }

    #[test]
    fn preview_rejects_decoded_frames_smaller_than_the_recording_canvas() {
        let directory = tempfile::tempdir().unwrap();
        let config = fixture(directory.path(), ExportFormat::Mp4);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[20, 220, 20, 255].repeat(32 * 24))
            .unwrap();
        encoder.finish_at_duration_ms(500).unwrap();
        let mut source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        source.config.height += 1;
        let mut reader = VideoReader::open(source, false).unwrap();
        reader.read(0, &CancellationToken::default()).unwrap();
        assert!(matches!(
            reader.copy_rgba(&mut Vec::new()),
            Err(Error::Decode(_))
        ));
    }

    #[test]
    fn animation_seeks_keep_export_workers_and_restore_the_selected_picture() {
        let directory = tempfile::tempdir().unwrap();
        let config = fixture(directory.path(), ExportFormat::Gif);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        for (pts, color) in [(0, [220, 20, 20, 255]), (12, [20, 220, 20, 255])] {
            encoder
                .push_rgba_frame_at_pts(pts, &color.repeat(32 * 24))
                .unwrap();
        }
        encoder.finish_at_pts(18).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let mut reader = VideoReader::open_with_decoder(source, 4, |_, _| (false, 1)).unwrap();
        let token = CancellationToken::default();
        let mut pixels = Vec::new();
        for (at, channel) in [(1_200_000, 1), (0, 0)] {
            assert!(reader.needs_seek(at));
            reader.read(at, &token).unwrap();
            reader.copy_rgba(&mut pixels).unwrap();
            assert_eq!((reader.decode_threads, reader.rgba_threads), (1, 4));
            assert!(pixels[channel] > 180);
        }
    }

    #[test]
    fn decoder_failure_reopens_software_without_reusing_stale_frames() {
        let directory = tempfile::tempdir().unwrap();
        let config = fixture(directory.path(), ExportFormat::Mp4);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[20, 220, 20, 255].repeat(32 * 24))
            .unwrap();
        encoder
            .push_rgba_frame_at_pts(2, &[220, 20, 20, 255].repeat(32 * 24))
            .unwrap();
        encoder.finish_at_duration_ms(500).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let mut reader = VideoReader::open_with_decoder(source, 4, |_, _| (false, 1)).unwrap();
        // Inject a decoder failure before its first frame, through the same recovery
        // path used when a native decoder rejects a surface or device disappears.
        reader.hardware = true;
        reader.stream = usize::MAX;
        let token = CancellationToken::default();
        reader.read(0, &token).unwrap();
        assert!(!reader.hardware);
        assert_eq!((reader.decode_threads, reader.rgba_threads), (1, 4));
        let mut pixels = Vec::new();
        reader.copy_rgba(&mut pixels).unwrap();
        assert!(pixels[1] > 180);

        // The original-video export reads sequentially. A missing timestamp in its
        // lookahead must also reopen in software and resume after the first picture.
        reader.hardware = true;
        let (_, next) = reader.next.as_mut().unwrap();
        let expected_pts = next.timestamp().unwrap();
        *next = ffmpeg::frame::Video::empty();
        assert_eq!(reader.read_next(&token).unwrap(), Some(expected_pts));
        assert!(!reader.hardware);
        assert_eq!((reader.decode_threads, reader.rgba_threads), (1, 4));
        reader.copy_rgba(&mut pixels).unwrap();
        assert!(pixels[0] > 180);
    }

    #[test]
    fn clip_cancellation_and_existing_destination_never_modify_originals() {
        let directory = tempfile::tempdir().unwrap();
        let config = fixture(directory.path(), ExportFormat::Mp4);
        let mut encoder = StreamingEncoder::create(config.clone()).unwrap();
        encoder
            .push_rgba_frame_at_pts(0, &[255; 32 * 24 * 4])
            .unwrap();
        encoder.finish_at_duration_ms(500).unwrap();
        let source = ClipSource::open(&config.output_path, config.clone()).unwrap();
        let original = std::fs::read(&config.output_path).unwrap();
        let token = CancellationToken::default();
        token.cancel();
        let path = directory.path().join("cancelled.mp4");
        assert!(matches!(
            source.export(
                source.range(0, source.frame_count()).unwrap(),
                &path,
                &token,
                |_| {}
            ),
            Err(Error::ExportCanceled)
        ));
        assert!(!path.exists());
        assert!(
            source
                .export(
                    source.range(0, 1).unwrap(),
                    &config.output_path,
                    &CancellationToken::default(),
                    |_| {}
                )
                .is_err()
        );
        assert_eq!(std::fs::read(&config.output_path).unwrap(), original);
    }
}
