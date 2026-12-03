use std::fs::{File, OpenOptions};
use std::io::{BufReader, BufWriter, Read, Seek, SeekFrom, Write};
use std::path::Path;

use serde::{Deserialize, Serialize};

use crate::artifact::SessionManifest;
use crate::error::{RecordingModelError, Result};

mod audio;
pub use audio::BundleAudioReader;

const BUNDLE_FOOTER_MAGIC: &[u8; 16] = b"SNOWREC_BUNDLE\0\x03";
const BUNDLE_FOOTER_MAGIC_V4: &[u8; 16] = b"SNOWREC_BUNDLE\0\x04";
const BUNDLE_FOOTER_MAGIC_V2: &[u8; 16] = b"SNOWREC_BUNDLE\0\x02";
const MAX_BUNDLE_FOOTER_BYTES: u64 = 64 * 1024 * 1024;
const BUNDLE_COPY_BUFFER_BYTES: usize = 256 * 1024;

/// Kind of an auxiliary asset stored after the video payload of a bundle.
///
/// Every asset occupies a byte range described by its `BundleAssetRecord`.
#[derive(Clone, Copy, Debug, Serialize, Deserialize, PartialEq, Eq, Hash)]
pub enum BundleAssetKind {
    /// Frame index for the video payload.
    VideoIndex,
    /// Raw interleaved PCM samples of one audio track.  The encoding, channel
    /// count and sample rate come exclusively from the matching
    /// `AudioTrackManifest` (looked up by `asset_id`); the asset carries no
    /// header, so `len / AudioTrackManifest::frame_bytes()` is the frame count.
    AudioTrack,
    /// Serialized mouse/cursor event store.
    MouseStore,
    /// Versioned, length-prefixed input observations with bounded-memory replay.
    InputEvents,
    /// Portable rendering policy and exact finalized media timeline.
    RenderMetadata,
    /// Export-owned, typed encoder/audio/loop snapshot for the deferred output.
    OutputSettings,
    /// Independently encoded, square webcam video on the pause-free recording clock.
    WebcamVideo,
    WebcamIndex,
    WebcamMetadata,
    /// Seekable, independently compressed PCM blocks.
    PackedAudioTrack,
}

#[derive(Clone, Debug, Serialize, Deserialize, PartialEq, Eq)]
pub struct BundleAssetRecord {
    pub kind: BundleAssetKind,
    pub asset_id: Option<String>,
    pub offset: u64,
    pub len: u64,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct RecordingBundleFooter {
    pub manifest: SessionManifest,
    pub video_payload_len: u64,
    pub assets: Vec<BundleAssetRecord>,
}

#[derive(Clone, Copy, Debug)]
pub struct RecordingBundleAsset<'a> {
    pub kind: BundleAssetKind,
    pub asset_id: Option<&'a str>,
    pub path: &'a Path,
}

impl RecordingBundleFooter {
    pub fn audio_track(&self, asset_id: &str) -> Option<&BundleAssetRecord> {
        self.asset(BundleAssetKind::AudioTrack, Some(asset_id))
            .or_else(|| self.asset(BundleAssetKind::PackedAudioTrack, Some(asset_id)))
    }

    pub fn asset(
        &self,
        kind: BundleAssetKind,
        asset_id: Option<&str>,
    ) -> Option<&BundleAssetRecord> {
        self.assets
            .iter()
            .find(|asset| asset.kind == kind && asset.asset_id.as_deref() == asset_id)
    }
}

pub fn write_recording_bundle(
    bundle_path: &Path,
    manifest: &SessionManifest,
    assets: &[RecordingBundleAsset<'_>],
) -> Result<()> {
    write_bundle(bundle_path, manifest, assets, false)
}

/// Packs large PCM assets losslessly and writes a version-4 footer when an asset shrinks.
pub fn write_recording_bundle_with_compact_audio(
    bundle_path: &Path,
    manifest: &SessionManifest,
    assets: &[RecordingBundleAsset<'_>],
) -> Result<()> {
    write_bundle(bundle_path, manifest, assets, true)
}

fn write_bundle(
    bundle_path: &Path,
    manifest: &SessionManifest,
    assets: &[RecordingBundleAsset<'_>],
    pack_audio: bool,
) -> Result<()> {
    manifest
        .media
        .validate()
        .map_err(RecordingModelError::Decode)?;
    let mut bundle = OpenOptions::new()
        .create(true)
        .read(true)
        .write(true)
        .truncate(false)
        .open(bundle_path)?;
    let video_payload_len = bundle.metadata()?.len();
    bundle.seek(SeekFrom::Start(video_payload_len))?;

    let mut bundle_writer = BufWriter::with_capacity(BUNDLE_COPY_BUFFER_BYTES, bundle);
    let mut records = Vec::with_capacity(assets.len());
    let mut copy_buffer = vec![0u8; BUNDLE_COPY_BUFFER_BYTES];
    let mut next_offset = video_payload_len;

    for asset in assets {
        let mut kind = asset.kind;
        let packed = if pack_audio && kind == BundleAssetKind::AudioTrack {
            audio::write_packed_audio(asset.path, &mut bundle_writer)?
        } else {
            None
        };
        let asset_len = if let Some(len) = packed {
            kind = BundleAssetKind::PackedAudioTrack;
            len
        } else {
            copy_asset_into_bundle(&mut bundle_writer, asset.path, &mut copy_buffer)?
        };
        records.push(BundleAssetRecord {
            kind,
            asset_id: asset.asset_id.map(ToOwned::to_owned),
            offset: next_offset,
            len: asset_len,
        });
        next_offset = next_offset.saturating_add(asset_len);
    }

    let footer = RecordingBundleFooter {
        manifest: manifest.clone(),
        video_payload_len,
        assets: records,
    };
    let magic = if footer
        .assets
        .iter()
        .any(|asset| asset.kind == BundleAssetKind::PackedAudioTrack)
    {
        BUNDLE_FOOTER_MAGIC_V4
    } else {
        BUNDLE_FOOTER_MAGIC
    };
    let footer_bytes = bincode::serialize(&footer).map_err(|err| {
        RecordingModelError::Decode(format!("failed to encode bundle footer: {err}"))
    })?;
    let footer_len = u64::try_from(footer_bytes.len())
        .map_err(|_| RecordingModelError::Decode("bundle footer exceeds u64 length".to_string()))?;

    bundle_writer.write_all(&footer_bytes)?;
    bundle_writer.write_all(&footer_len.to_le_bytes())?;
    bundle_writer.write_all(magic)?;
    bundle_writer.flush()?;
    if pack_audio {
        // Keep the footer at EOF if an audio asset shrank before its raw fallback was copied.
        let end = bundle_writer.stream_position()?;
        bundle_writer.get_ref().set_len(end)?;
    }
    Ok(())
}

pub fn read_recording_bundle_footer(bundle_path: &Path) -> Result<RecordingBundleFooter> {
    let mut bundle = File::open(bundle_path)?;
    let bundle_len = bundle.metadata()?.len();
    let trailer_len = bundle_footer_trailer_len();
    if bundle_len < trailer_len {
        return Err(RecordingModelError::Decode(format!(
            "bundle footer trailer missing from {}",
            bundle_path.display()
        )));
    }

    bundle.seek(SeekFrom::End(-(BUNDLE_FOOTER_MAGIC.len() as i64)))?;
    let mut magic = [0u8; BUNDLE_FOOTER_MAGIC.len()];
    bundle.read_exact(&mut magic)?;
    if &magic == b"SNOWREC_BUNDLE\0\0" {
        return Err(RecordingModelError::Decode(
            "unsupported recording format version 1; expected 2 through 4".into(),
        ));
    }
    if &magic != BUNDLE_FOOTER_MAGIC
        && &magic != BUNDLE_FOOTER_MAGIC_V2
        && &magic != BUNDLE_FOOTER_MAGIC_V4
    {
        return Err(RecordingModelError::Decode(format!(
            "invalid bundle footer magic in {}",
            bundle_path.display()
        )));
    }

    bundle.seek(SeekFrom::End(-((BUNDLE_FOOTER_MAGIC.len() + 8) as i64)))?;
    let mut footer_len_bytes = [0u8; 8];
    bundle.read_exact(&mut footer_len_bytes)?;
    let footer_len = u64::from_le_bytes(footer_len_bytes);
    if footer_len > bundle_len.saturating_sub(trailer_len) || footer_len > MAX_BUNDLE_FOOTER_BYTES {
        return Err(RecordingModelError::Decode(format!(
            "corrupt bundle footer length in {}",
            bundle_path.display()
        )));
    }

    let footer_offset = bundle_len - trailer_len - footer_len;
    bundle.seek(SeekFrom::Start(footer_offset))?;
    let mut footer_bytes = vec![0u8; footer_len as usize];
    bundle.read_exact(&mut footer_bytes)?;
    use bincode::Options;
    let footer: RecordingBundleFooter = bincode::DefaultOptions::new()
        .with_fixint_encoding()
        .with_limit(MAX_BUNDLE_FOOTER_BYTES)
        .reject_trailing_bytes()
        .deserialize(&footer_bytes)
        .map_err(|err| {
            RecordingModelError::Decode(format!("failed to decode bundle footer: {err}"))
        })?;
    footer
        .manifest
        .media
        .validate()
        .map_err(RecordingModelError::Decode)?;
    if &magic == BUNDLE_FOOTER_MAGIC_V2
        && footer.assets.iter().any(|asset| {
            matches!(
                asset.kind,
                BundleAssetKind::InputEvents
                    | BundleAssetKind::RenderMetadata
                    | BundleAssetKind::OutputSettings
            )
        })
    {
        return Err(RecordingModelError::Decode(
            "version-2 bundle contains version-3 assets".into(),
        ));
    }
    if &magic != BUNDLE_FOOTER_MAGIC_V4
        && footer
            .assets
            .iter()
            .any(|asset| asset.kind == BundleAssetKind::PackedAudioTrack)
    {
        return Err(RecordingModelError::Decode(
            "packed audio requires a version-4 bundle".into(),
        ));
    }
    validate_bundle_footer(bundle_path, footer_offset, &footer)?;
    Ok(footer)
}

pub fn read_recording_bundle_asset(
    bundle_path: &Path,
    kind: BundleAssetKind,
    asset_id: Option<&str>,
) -> Result<Option<Vec<u8>>> {
    let footer = read_recording_bundle_footer(bundle_path)?;
    if kind == BundleAssetKind::AudioTrack
        && let Some(asset) = footer.asset(BundleAssetKind::PackedAudioTrack, asset_id)
        && footer.asset(kind, asset_id).is_none()
    {
        let mut reader = BundleAudioReader::open(bundle_path, asset)?;
        let mut bytes = Vec::new();
        let mut chunk = vec![0; BUNDLE_COPY_BUFFER_BYTES];
        let mut offset = 0;
        while offset < reader.len() {
            let len = (reader.len() - offset).min(chunk.len() as u64) as usize;
            reader.read_exact_at(offset, &mut chunk[..len])?;
            bytes.try_reserve(len).map_err(|_| {
                RecordingModelError::Decode("audio asset exceeds addressable memory".into())
            })?;
            bytes.extend_from_slice(&chunk[..len]);
            offset += len as u64;
        }
        return Ok(Some(bytes));
    }
    let Some(asset) = footer.asset(kind, asset_id) else {
        return Ok(None);
    };
    let mut bundle = File::open(bundle_path)?;
    bundle.seek(SeekFrom::Start(asset.offset))?;
    let mut bytes = vec![0u8; asset.len as usize];
    bundle.read_exact(&mut bytes)?;
    Ok(Some(bytes))
}

fn copy_asset_into_bundle(
    bundle_writer: &mut BufWriter<File>,
    asset_path: &Path,
    copy_buffer: &mut [u8],
) -> Result<u64> {
    let asset_file = File::open(asset_path)?;
    let mut asset_reader = BufReader::with_capacity(BUNDLE_COPY_BUFFER_BYTES, asset_file);
    let mut written = 0u64;

    loop {
        let read = asset_reader.read(copy_buffer)?;
        if read == 0 {
            break;
        }
        bundle_writer.write_all(&copy_buffer[..read])?;
        written = written.saturating_add(read as u64);
    }

    Ok(written)
}

fn validate_bundle_footer(
    bundle_path: &Path,
    footer_offset: u64,
    footer: &RecordingBundleFooter,
) -> Result<()> {
    if footer.video_payload_len > footer_offset {
        return Err(RecordingModelError::Decode(format!(
            "bundle video payload exceeds file length in {}",
            bundle_path.display()
        )));
    }

    let mut expected_offset = footer.video_payload_len;
    for asset in &footer.assets {
        if asset.offset != expected_offset {
            return Err(RecordingModelError::Decode(format!(
                "bundle asset layout is non-contiguous in {}",
                bundle_path.display()
            )));
        }
        expected_offset = expected_offset
            .checked_add(asset.len)
            .ok_or_else(|| RecordingModelError::Decode("bundle asset length overflow".into()))?;
    }

    if expected_offset != footer_offset {
        return Err(RecordingModelError::Decode(format!(
            "bundle asset payload exceeds footer boundary in {}",
            bundle_path.display()
        )));
    }

    Ok(())
}

#[inline]
const fn bundle_footer_trailer_len() -> u64 {
    8 + BUNDLE_FOOTER_MAGIC.len() as u64
}

#[cfg(test)]
mod tests {
    use std::fs;

    use uuid::Uuid;

    use super::*;
    use crate::{
        AudioSampleFormat, AudioTrackManifest, AudioTrackRole, IntermediateRecordingProfile,
        VideoEncodeConfig,
    };

    #[test]
    fn legacy_footer_is_rejected_before_decoding() {
        let path = std::env::temp_dir().join(format!("snow-legacy-{}.snowrec", Uuid::new_v4()));
        let mut bytes = vec![0; 8];
        bytes.extend_from_slice(b"SNOWREC_BUNDLE\0\0");
        fs::write(&path, bytes).unwrap();
        let error = read_recording_bundle_footer(&path).unwrap_err().to_string();
        fs::remove_file(path).unwrap();
        assert!(error.contains("unsupported"), "{error}");
    }

    #[test]
    fn bundle_footer_roundtrip_and_asset_reads() {
        let root = std::env::temp_dir().join(format!(
            "snow-recording-model-bundle-{}",
            Uuid::new_v4().simple()
        ));
        fs::create_dir_all(&root).unwrap();

        let bundle_path = root.join("session.snowrec");
        let video_bytes = b"matroska-video-payload";
        fs::write(&bundle_path, video_bytes).unwrap();

        let video_index_path = root.join("video_index.bin");
        let mouse_path = root.join("mouse.bin");
        fs::write(&video_index_path, b"video-index").unwrap();
        fs::write(&mouse_path, b"mouse-store").unwrap();

        let manifest = SessionManifest {
            video_codec: crate::VideoCodec::H264,
            media: crate::media::RecordedMedia::new(
                snow_media::ColorDescription::SRGB,
                snow_media::CursorMode::Separate,
                vec![],
            ),
            session_id: "session".to_string(),
            output_dir: root.clone(),
            keep_temp_files: false,
            fps: 30,
            intermediate_profile: IntermediateRecordingProfile::EditFast,
            recording_video: VideoEncodeConfig::default(),
            width: 1920,
            height: 1080,
            capture_origin_x: 0,
            capture_origin_y: 0,
            audio_tracks: vec![AudioTrackManifest {
                track_id: "system".to_string(),
                role: AudioTrackRole::SystemOutput,
                asset_id: "audio/system.pcm".to_string(),
                sample_rate_hz: 48_000,
                channels: 2,
                sample_format: AudioSampleFormat::PcmS16Le,
                duration_frames: 4_800,
                recorded: true,
            }],
            pause_intervals: Vec::new(),
        };

        write_recording_bundle(
            &bundle_path,
            &manifest,
            &[
                RecordingBundleAsset {
                    kind: BundleAssetKind::VideoIndex,
                    asset_id: None,
                    path: &video_index_path,
                },
                RecordingBundleAsset {
                    kind: BundleAssetKind::MouseStore,
                    asset_id: None,
                    path: &mouse_path,
                },
            ],
        )
        .unwrap();

        let footer = read_recording_bundle_footer(&bundle_path).unwrap();
        assert_eq!(footer.video_payload_len, video_bytes.len() as u64);
        assert_eq!(footer.manifest.session_id, "session");
        assert_eq!(footer.assets.len(), 2);
        assert_eq!(
            read_recording_bundle_asset(&bundle_path, BundleAssetKind::VideoIndex, None)
                .unwrap()
                .unwrap(),
            b"video-index"
        );
        assert_eq!(
            read_recording_bundle_asset(&bundle_path, BundleAssetKind::MouseStore, None)
                .unwrap()
                .unwrap(),
            b"mouse-store"
        );
        // Version 2 has the same original manifest/asset wire. Its reader remains
        // explicit rather than accidentally depending on the current writer version.
        let mut legacy = fs::read(&bundle_path).unwrap();
        let magic_offset = legacy.len() - BUNDLE_FOOTER_MAGIC.len();
        legacy[magic_offset..].copy_from_slice(BUNDLE_FOOTER_MAGIC_V2);
        fs::write(&bundle_path, legacy).unwrap();
        let legacy_footer = read_recording_bundle_footer(&bundle_path).unwrap();
        assert_eq!(legacy_footer.assets, footer.assets);
        assert_eq!(legacy_footer.manifest.width, 1920);

        // A track that cannot shrink keeps the original asset and footer encoding.
        let pcm_path = root.join("uncompressible.pcm");
        let mut random = 0x6673_ded5u32;
        let pcm = (0..3 * 64 * 1024)
            .map(|_| {
                random ^= random << 13;
                random ^= random >> 17;
                random ^= random << 5;
                random.to_le_bytes()[0]
            })
            .collect::<Vec<_>>();
        fs::write(&pcm_path, &pcm).unwrap();
        let raw_path = root.join("raw.snowrec");
        fs::write(&raw_path, video_bytes).unwrap();
        let asset_id = &manifest.audio_tracks[0].asset_id;
        write_recording_bundle_with_compact_audio(
            &raw_path,
            &manifest,
            &[RecordingBundleAsset {
                kind: BundleAssetKind::AudioTrack,
                asset_id: Some(asset_id),
                path: &pcm_path,
            }],
        )
        .unwrap();
        let raw = fs::read(&raw_path).unwrap();
        assert!(raw.ends_with(BUNDLE_FOOTER_MAGIC));
        assert_eq!(
            read_recording_bundle_asset(&raw_path, BundleAssetKind::AudioTrack, Some(asset_id))
                .unwrap()
                .unwrap(),
            pcm
        );
        fs::remove_dir_all(root).unwrap();
    }
}
