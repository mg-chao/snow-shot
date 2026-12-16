use crate::config::ExportFormat;
use std::path::PathBuf;

#[derive(Clone, Debug)]
pub struct ExportResult {
    pub output_path: PathBuf,
    pub duration_ms: u64,
    pub format: ExportFormat,
    pub runtime_report: ExportRuntimeReport,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum ExportPathKind {
    DirectCopy,
    PacketCopy,
    #[default]
    FullTranscode,
}

#[derive(Clone, Debug, Default)]
pub struct ExportStageDurationsMs {
    pub plan: u64,
    pub decode: u64,
    pub compose: u64,
    pub video_encode: u64,
    pub audio_encode: u64,
    pub mux: u64,
    pub finalize: u64,
}

#[derive(Clone, Debug, Default)]
pub struct ExportRuntimeReport {
    pub path: ExportPathKind,
    pub used_hardware_decode: bool,
    pub used_hardware_compose: bool,
    pub used_hardware_encode: bool,
    pub video_decoder: Option<String>,
    pub video_encoder: Option<String>,
    pub audio_encoder: Option<String>,
    pub stage_durations_ms: ExportStageDurationsMs,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ExportStage {
    Plan,
    Decode,
    Compose,
    VideoEncode,
    AudioEncode,
    Mux,
    Finalize,
}
