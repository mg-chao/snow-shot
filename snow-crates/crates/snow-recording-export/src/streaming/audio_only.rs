//! AAC-only MPEG-4 output on the active audio sample clock.
use super::*;
use snow_core::cancellation::CancellationToken;

pub struct AudioOnlyEncoder {
    // Close the muxer before releasing its staging file on Windows.
    output: ffmpeg::format::context::Output,
    tracks: Vec<StreamingAudioState>,
    staging: StagedOutput,
    report: StreamingEncoderReport,
}

impl AudioOnlyEncoder {
    pub fn create(config: &StreamingEncoderConfig) -> Result<Self> {
        ensure_ffmpeg_initialized()?;
        config
            .validate()
            .map_err(RecordingExportError::InvalidConfig)?;
        if config.format != ExportFormat::M4a {
            return Err(RecordingExportError::InvalidConfig(
                "expected M4A output".into(),
            ));
        }
        let staging = StagedOutput::create(&config.output_path)?;
        // The product FFmpeg profile includes the MP4 muxer. Extension guessing
        // would select the separately packaged ipod muxer for .m4a.
        let mut output = ffmpeg::format::output_as(&staging.path(), "mp4").map_err(encode_error)?;
        let global = output
            .format()
            .flags()
            .contains(ffmpeg::format::Flags::GLOBAL_HEADER);
        let mut tracks = create_audio_states(
            &mut output,
            &config.output_path,
            config.format,
            global,
            &config.audio,
            config.encode_threads,
            Some(2),
        )?;
        crate::codec::write_audio_bitrate_metadata(&mut output, &config.audio);
        let mut options = ffmpeg::Dictionary::new();
        options.set("brand", "M4A ");
        options.set("movflags", "use_metadata_tags");
        output.write_header_with(options).map_err(encode_error)?;
        for track in &mut tracks {
            track.stream_time_base = output
                .stream(track.stream_index)
                .ok_or_else(|| RecordingExportError::Encode("missing AAC stream".into()))?
                .time_base();
        }
        Ok(Self {
            output,
            tracks,
            staging,
            report: StreamingEncoderReport {
                audio_encoder: Some("aac".into()),
                ..Default::default()
            },
        })
    }

    /// Live capture has no input file from which to repeat a failed export.
    pub fn retain_failed_output(&mut self) {
        self.staging.retain_on_failure = true;
    }

    pub fn push(&mut self, id: &str, sample_frame: u64, pcm: &[i16]) -> Result<()> {
        let track = self
            .tracks
            .iter_mut()
            .find(|track| track.track_id == id)
            .ok_or_else(|| {
                RecordingExportError::InvalidConfig(format!("unknown audio track {id}"))
            })?;
        track.push_pcm_at_frame(sample_frame, pcm, &mut self.output, &mut self.report)
    }

    pub fn finish(
        self,
        duration_us: u64,
        token: Option<&CancellationToken>,
    ) -> Result<StreamingEncoderReport> {
        self.finish_inner(duration_us, token, None)
    }

    pub fn preserve_failure(
        self,
        duration_us: u64,
        cause: String,
        token: &CancellationToken,
    ) -> RecordingExportError {
        self.finish_inner(
            duration_us,
            Some(token),
            Some(RecordingExportError::Encode(cause)),
        )
        .expect_err("failed recording cannot publish")
    }

    fn finish_inner(
        mut self,
        duration_us: u64,
        token: Option<&CancellationToken>,
        failure: Option<RecordingExportError>,
    ) -> Result<StreamingEncoderReport> {
        if token.is_some_and(CancellationToken::is_canceled) {
            return Err(RecordingExportError::ExportCanceled);
        }
        let flush = self
            .tracks
            .iter_mut()
            .try_for_each(|track| {
                track.finish(&mut self.output, &mut self.report, Some(duration_us))
            })
            .and_then(|()| self.output.write_trailer().map_err(encode_error));
        drop(self.output);
        let timeline = || {
            format!(
                "duration_us={duration_us}\naudio_frames={}\n",
                self.report.encoded_audio_frames
            )
        };
        if let Some(error) = failure.or_else(|| flush.err()) {
            return Err(if self.report.encoded_audio_frames > 0 {
                self.staging.fail(error, token, timeline)
            } else {
                error
            });
        }
        self.staging.publish(token, false, timeline)?;
        Ok(self.report)
    }
}

fn encode_error(error: ffmpeg::Error) -> RecordingExportError {
    RecordingExportError::Encode(error.to_string())
}
