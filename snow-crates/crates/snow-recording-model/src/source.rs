use crate::{RecordingModelError, RenderMetadata, SessionManifest};

impl RenderMetadata {
    pub fn validate_source(&self, manifest: &SessionManifest) -> crate::Result<()> {
        self.validate().map_err(RecordingModelError::Decode)?;
        if manifest.media.color == snow_media::ColorDescription::HDR10 {
            return Err(RecordingModelError::Decode(
                "expected an SDR recording".into(),
            ));
        }
        if (self.render.output_width, self.render.output_height)
            != (manifest.width, manifest.height)
            || self.coded_width < manifest.width
            || self.coded_height < manifest.height
            || self.coded_width - manifest.width > 1
            || self.coded_height - manifest.height > 1
            || !self.coded_width.is_multiple_of(2)
            || !self.coded_height.is_multiple_of(2)
        {
            return Err(RecordingModelError::Decode(
                "clean source crop disagrees with its rendering metadata".into(),
            ));
        }
        let timeline = self.timeline;
        if timeline.fps() != manifest.fps
            || manifest.width == 0
            || manifest.height == 0
            || manifest.width > 32768
            || manifest.height > 32768
        {
            return Err(RecordingModelError::Decode(
                "source dimensions or frame rate disagree with its timeline".into(),
            ));
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{FinalizedTimeline, RenderConfig, VideoCodec};

    fn manifest() -> SessionManifest {
        SessionManifest {
            media: crate::media::RecordedMedia::new(
                snow_media::ColorDescription::SRGB,
                snow_media::CursorMode::Separate,
                Vec::new(),
            ),
            video_codec: VideoCodec::H264,
            session_id: "source".into(),
            output_dir: Default::default(),
            keep_temp_files: false,
            fps: 30,
            intermediate_profile: crate::IntermediateRecordingProfile::EditFast,
            recording_video: Default::default(),
            width: 33,
            height: 25,
            capture_origin_x: 0,
            capture_origin_y: 0,
            audio_tracks: Vec::new(),
            pause_intervals: Vec::new(),
        }
    }

    #[test]
    fn deferred_source_checks_timing_and_logical_crop() {
        let manifest = manifest();
        let timeline = FinalizedTimeline::new(1001, manifest.fps).unwrap();
        let metadata = RenderMetadata {
            render: RenderConfig {
                output_width: 33,
                output_height: 25,
                output_fps: 30,
                effects: Default::default(),
                playback_overlay: Default::default(),
            },
            timeline,
            coded_width: 34,
            coded_height: 26,
        };
        metadata.validate_source(&manifest).unwrap();
        let mut hdr = manifest.clone();
        hdr.media.color = snow_media::ColorDescription::HDR10;
        assert!(metadata.validate_source(&hdr).is_err());
        for coded_width in [33, 36] {
            assert!(
                RenderMetadata {
                    coded_width,
                    ..metadata.clone()
                }
                .validate_source(&manifest)
                .is_err()
            );
        }
        let mut mismatched = manifest;
        mismatched.fps = 24;
        assert!(metadata.validate_source(&mismatched).is_err());
    }
}
