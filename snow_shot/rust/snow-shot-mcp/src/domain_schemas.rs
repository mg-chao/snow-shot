//! Application-domain contracts. Qt validates registry keys and resource invariants.
use super::*;

macro_rules! input {
    ($name:ident { $($(#[$attribute:meta])* $field:ident : $ty:ty),* $(,)? }) => {
        #[derive(Deserialize, JsonSchema)]
        #[serde(deny_unknown_fields)]
        struct $name { $($(#[$attribute])* $field: $ty),* }
    };
}
macro_rules! choices {
    ($name:ident { $($(#[$attribute:meta])* $variant:ident),* $(,)? }) => {
        #[derive(Deserialize, JsonSchema)]
        #[serde(rename_all = "snake_case")]
        enum $name { $($(#[$attribute])* $variant),* }
    };
}
macro_rules! limited_integer {
    ($name:ident, $minimum:expr, $maximum:expr) => {
        struct $name(u32);
        impl<'de> Deserialize<'de> for $name {
            fn deserialize<D:serde::Deserializer<'de>>(deserializer:D)->Result<Self,D::Error> {
                let value=u32::deserialize(deserializer)?;
                if ($minimum..=$maximum).contains(&value) {Ok(Self(value))}
                else {Err(serde::de::Error::custom(concat!(stringify!($name)," is outside the supported range")))}
            }
        }
        impl JsonSchema for $name {
            fn schema_name()->std::borrow::Cow<'static,str>{ stringify!($name).into() }
            fn json_schema(_: &mut schemars::SchemaGenerator)->schemars::Schema {
                schemars::json_schema!({"type":"integer","minimum":$minimum,"maximum":$maximum})
            }
        }
    };
}
macro_rules! integer_choices {
    ($name:ident, [$($allowed:expr),*]) => {
        struct $name(u32);
        impl<'de> Deserialize<'de> for $name {
            fn deserialize<D:serde::Deserializer<'de>>(deserializer:D)->Result<Self,D::Error> {
                let value=u32::deserialize(deserializer)?;
                if [$($allowed),*].contains(&value) {Ok(Self(value))}
                else {Err(serde::de::Error::custom(concat!("Unsupported ", stringify!($name))))}
            }
        }
        impl JsonSchema for $name {
            fn schema_name()->std::borrow::Cow<'static,str>{ stringify!($name).into() }
            fn json_schema(_: &mut schemars::SchemaGenerator)->schemars::Schema {
                schemars::json_schema!({"type":"integer","enum":[$($allowed),*]})
            }
        }
    };
}
struct AudioGainDb(i32);
impl<'de> Deserialize<'de> for AudioGainDb {
    fn deserialize<D: serde::Deserializer<'de>>(deserializer: D) -> Result<Self, D::Error> {
        let value = i32::deserialize(deserializer)?;
        if (-24..=24).contains(&value) {
            Ok(Self(value))
        } else {
            Err(serde::de::Error::custom(
                "Audio gain must be between -24 and 24 dB",
            ))
        }
    }
}
impl JsonSchema for AudioGainDb {
    fn schema_name() -> std::borrow::Cow<'static, str> {
        "AudioGainDb".into()
    }
    fn json_schema(_: &mut schemars::SchemaGenerator) -> schemars::Schema {
        schemars::json_schema!({"type":"integer","minimum":-24,"maximum":24})
    }
}
limited_integer!(DelaySeconds, 0, 10);
limited_integer!(HistoryPageSize, 1, 200);
limited_integer!(TrailDuration, 100, 2000);
limited_integer!(KeyboardSize, 32, 128);
limited_integer!(WebcamSize, 50, 500);
limited_integer!(WebcamFrameRate, 1, 30);
limited_integer!(ProgressBarSize, 3, 32);
limited_integer!(MouseHighlightRadius, 8, 128);
limited_integer!(Percentage, 0, 100);
limited_integer!(PinnedOpacityPercent, 10, 100);
limited_integer!(PinnedScalePercent, 10, 500);
limited_integer!(ArtifactChunkSize, 1, 262144);
limited_integer!(ExportQuality, 1, 100);
integer_choices!(FrameRate, [5, 10, 15, 24, 30, 60, 120, 83]);
integer_choices!(AnimatedFrameRate, [5, 10, 15, 24]);
struct DocumentScale(f64);
impl<'de> Deserialize<'de> for DocumentScale {
    fn deserialize<D: serde::Deserializer<'de>>(deserializer: D) -> Result<Self, D::Error> {
        let value = f64::deserialize(deserializer)?;
        if (0.1..=4.0).contains(&value) {
            Ok(Self(value))
        } else {
            Err(serde::de::Error::custom(
                "Document scale must be between 0.1 and 4",
            ))
        }
    }
}
impl JsonSchema for DocumentScale {
    fn schema_name() -> std::borrow::Cow<'static, str> {
        "DocumentScale".into()
    }
    fn json_schema(_: &mut schemars::SchemaGenerator) -> schemars::Schema {
        schemars::json_schema!({"type":"number","minimum":0.1,"maximum":4})
    }
}
#[derive(Deserialize, JsonSchema)]
#[serde(deny_unknown_fields)]
struct Revision<T> {
    expected_revision: u64,
    idempotency_key: Option<String>,
    #[serde(flatten)]
    options: T,
}
#[derive(Deserialize, JsonSchema)]
#[serde(deny_unknown_fields)]
struct DocumentMutation<T> {
    document_id: String,
    expected_revision: u64,
    idempotency_key: Option<String>,
    #[serde(flatten)]
    options: T,
}
#[derive(Deserialize, JsonSchema)]
#[serde(untagged)]
#[schemars(extend("type" = "object"))]
enum DocumentToolStyleMutation {
    Magnifier(DocumentMutation<MagnifierToolStyle>),
    Standard(Box<DocumentMutation<StandardToolStyle>>),
    BrushEraser(DocumentMutation<BrushEraserToolStyle>),
    Angle(DocumentMutation<AngleToolStyle>),
    Bracket(DocumentMutation<BracketToolStyle>),
}
input!(Section { section: Option<String> });
choices!(AppAction {
    ShowMain,
    ShowSettings,
    ShowHistory,
    ShowPinned,
    #[cfg(not(feature = "mini"))]
    ShowTranslation,
    Restart,
    Quit
});
input!(AppActionInput { action: AppAction, page_id: Option<String>, section_id: Option<String> });
input!(SettingsUpdate { values: Map<String, Value> });
input!(SettingsReset {
    page_id: String,
    section_id: String
});
input!(SettingsAction { field_id: String, path: Option<String> });
#[cfg(not(feature = "mini"))]
choices!(ModelProvider {
    Openai,
    Qwen,
    Deepseek,
    Doubao,
    Kimi,
    Gemini,
    Glm
});
#[cfg(not(feature = "mini"))]
input!(Model { id: String, name: String, base_url: String, model: String, supports_vision: Option<bool>, supports_reasoning: Option<bool>, api_key: Option<String>, credential_set: Option<bool>, provider: Option<ModelProvider> });
#[cfg(not(feature = "mini"))]
input!(ModelsUpdate { models: Vec<Model> });
#[cfg(not(feature = "mini"))]
input!(Credential {
    provider: String,
    secret: String
});
input!(HistoryList { cursor: Option<String>, limit: Option<HistoryPageSize>, query: Option<String> });
input!(HistoryGet { history_id: String, include_image: Option<bool> });
input!(HistoryId { history_id: String });
choices!(HistoryAction { Edit, Pin });
input!(HistoryActionInput {
    history_id: String,
    action: HistoryAction
});
input!(FilePath { path: String });
choices!(CleanupKind {
    ThumbnailCache,
    TemporaryFiles,
    History,
    Pinned
});
input!(Cleanup { kind: CleanupKind });
input!(Permission { permission: String, open_settings: Option<bool> });
choices!(UpdateAction {
    Check,
    Download,
    Cancel,
    Apply
});
input!(UpdateInput {
    action: UpdateAction
});
choices!(TemplateKind { Drawing, Watermark });
input!(TemplateList { kind: TemplateKind });
input!(Template { name: String, payload: Option<Map<String, Value>>, text: Option<String> });
input!(TemplateUpdate { kind: TemplateKind, templates: Vec<Template> });
#[cfg(not(feature = "mini"))]
choices!(TranslationSource { Selection });
#[cfg(not(feature = "mini"))]
input!(TranslationStart { texts: Option<Vec<String>>, source: Option<TranslationSource>, source_language: Option<String>, target_language: Option<String>, model_id: Option<String>, retry_job_id: Option<String>, idempotency_key: Option<String> });

choices!(DocumentSource {
    File,
    History,
    Pinned,
    Clipboard,
    Capture,
    Text,
    Html
});
choices!(DocumentTarget {
    CurrentMonitor,
    FocusedWindow,
    Monitor
});
input!(DocumentOpen { path: Option<String>, source: Option<DocumentSource>, source_id: Option<String>, target: Option<DocumentTarget>, monitor_id: Option<String>, scale: Option<DocumentScale>, delay_seconds: Option<DelaySeconds>, text: Option<String>, html: Option<String>, idempotency_key: Option<String>, as_job: Option<bool> });
input!(DocumentRecapture { path: Option<String>, source: Option<DocumentSource>, source_id: Option<String>, target: Option<DocumentTarget>, monitor_id: Option<String>, scale: Option<DocumentScale>, delay_seconds: Option<DelaySeconds>, text: Option<String>, html: Option<String> });
input!(DocumentId {
    document_id: String
});
input!(DocumentPoint { point: [f64; 2] });
choices!(DocumentCanvasTool {
    SpeechBubble,
    Magnifier,
    Distance,
    Angle,
    Bracket,
    Select,
    Rectangle,
    Arrow,
    Line,
    Freehand,
    RectangleHighlight,
    PenHighlight,
    Eraser,
    RectangleFilter,
    PenFilter,
    Text,
    SerialNumber,
    Watermark,
    Spotlight,
    AutoFilter,
    RectangleEraser,
    BrushEraser,
    SmartEraser
});
input!(DocumentTool {
    tool: DocumentCanvasTool
});
#[derive(Deserialize, JsonSchema)]
#[serde(deny_unknown_fields)]
struct DocumentSave {
    path: String,
    scale: Option<DocumentScale>,
    format: Option<Format>,
    quality: Option<ExportQuality>,
    compression_level: Option<CompressionLevel>,
    #[serde(default)]
    pdf_page_size: PdfPageSize,
    #[serde(default)]
    #[schemars(length(max = 1024))]
    pdf_title: String,
}
choices!(DocumentElementAction {
    Select,
    Order,
    Align,
    Opacity,
    Duplicate,
    Delete,
    DeleteAll,
    AdjustSerialNumbers,
    CreateSerialText,
    ErasePath
});
#[derive(Deserialize, JsonSchema)]
#[serde(deny_unknown_fields)]
struct DocumentElementEdit {
    action: DocumentElementAction,
    id: Option<ElementId>,
    order: Option<Order>,
    alignment: Option<Alignment>,
    opacity: Option<f64>,
    delta: Option<i32>,
    #[schemars(length(min = 1, max = 8192))]
    points: Option<Vec<[f64; 2]>>,
}
input!(DocumentRecognitionEdit {
    expected_recognition_revision: u64,
    action: RecognitionAction,
    text: Option<String>,
    #[cfg(not(feature = "mini"))]
    value: Option<String>,
    #[cfg(not(feature = "mini"))]
    range: Option<[u32;4]>,
    #[cfg(not(feature = "mini"))]
    row: Option<u32>,
    #[cfg(not(feature = "mini"))]
    column: Option<u32>,
    #[cfg(not(feature = "mini"))]
    enabled: Option<bool>
});
choices!(OriginalContentFormat { Json, Text, Html });
input!(OriginalContentOutput { output: RecognitionOutput, format: Option<OriginalContentFormat>, path: Option<String> });
input!(DocumentSelection { operation: Option<RegionOperation>, r#type: Option<RegionType>, bounds: Option<[f64; 4]>, points: Option<Vec<[f64; 2]>> });
input!(DocumentRecognize {
    kind: RecognitionKind
});
input!(JobId { job_id: String });
input!(ArtifactRead {artifact_id:String,offset:Option<u64>,max_bytes:Option<ArtifactChunkSize>});
input!(ArtifactRelease {artifact_id:String,idempotency_key:Option<String>});

choices!(MicrophoneNoiseReduction {
    Disabled,
    Low,
    Medium,
    High
});
choices!(AudioQuality {
    Medium,
    High,
    Highest
});
choices!(RecordingFormat {
    Mp4,
    M4a,
    Gif,
    Apng,
    Webp
});
choices!(Encoder {
    H264,
    H265,
    H264Hw,
    H265Hw
});
#[derive(Deserialize, JsonSchema)]
enum Clarity {
    #[serde(rename = "4k")]
    Uhd,
    #[serde(rename = "2k")]
    Qhd,
    #[serde(rename = "1080p")]
    FullHd,
    #[serde(rename = "720p")]
    Hd,
    #[serde(rename = "480p")]
    Sd,
}
#[derive(Deserialize, JsonSchema)]
enum AnimatedClarity {
    #[serde(rename = "1080p")]
    FullHd,
    #[serde(rename = "720p")]
    Hd,
    #[serde(rename = "480p")]
    Sd,
}
choices!(EncodingPreset {
    Ultrafast,
    Veryfast,
    Medium,
    Veryslow,
    Placebo
});
choices!(ExportEncodingPreset {
    Disabled,
    Ultrafast,
    Veryfast,
    Medium,
    Veryslow,
    Placebo
});
choices!(PostProcessingEffect {
    ProgressBar,
    PlaybackTime
});
choices!(WebcamShape { Square, Circle });
// Missing overrides use application preferences. A supplied override must have
// the declared value type; JSON null is not a request to reset that preference.
#[derive(JsonSchema)]
#[schemars(with = "T", inline)]
struct SuppliedRecordingOption<T>(Option<T>);
impl<T> Default for SuppliedRecordingOption<T> {
    fn default() -> Self {
        Self(None)
    }
}
impl<'de, T: Deserialize<'de>> Deserialize<'de> for SuppliedRecordingOption<T> {
    fn deserialize<D: serde::Deserializer<'de>>(deserializer: D) -> Result<Self, D::Error> {
        T::deserialize(deserializer).map(|value| Self(Some(value)))
    }
}
macro_rules! recording_options {
    ($($field:ident: $ty:ty),* $(,)?) => {
        #[derive(Deserialize, JsonSchema)]
        #[serde(deny_unknown_fields)]
        struct RecordingOptions {
            $(#[serde(default)] $field: SuppliedRecordingOption<$ty>),*
        }
    };
}
recording_options! {
    path: String,
    format: RecordingFormat,
    quality: Percentage,
    audio_quality: AudioQuality,
    start_delay_seconds: DelaySeconds,
    microphone: bool,
    system_audio: bool,
    system_audio_gain_db: AudioGainDb,
    microphone_gain_db: AudioGainDb,
    microphone_noise_reduction: MicrophoneNoiseReduction,
    separate_audio_tracks: bool,
    frame_rate: FrameRate,
    animated_frame_rate: AnimatedFrameRate,
    clarity: Clarity,
    animated_clarity: AnimatedClarity,
    encoder: Encoder,
    encoding_preset: EncodingPreset,
    export_encoding_preset: ExportEncodingPreset,
    r#loop: bool,
    capture_toolbar: bool,
    post_processing: bool,
    post_processing_effect: PostProcessingEffect,
    progress_bar_size: ProgressBarSize,
    progress_bar_color: String,
    show_cursor: bool,
    follow_mouse: bool,
    show_keyboard: bool,
    record_number_keys: bool,
    record_letters_and_symbols: bool,
    record_control_keys: bool,
    preserve_keyboard_shortcuts: bool,
    merge_consecutive_text: bool,
    mouse_highlight: bool,
    webcam: bool,
    webcam_size: WebcamSize,
    webcam_frame_rate: WebcamFrameRate,
    webcam_shape: WebcamShape,
    record_mouse_clicks: bool,
    record_mouse_scrolling: bool,
    mouse_trail_duration_ms: TrailDuration,
    keyboard_size: KeyboardSize,
    keyboard_background: String,
    keyboard_foreground: String,
    mouse_trail: String,
    mouse_click: String,
    mouse_highlight_color: String,
    mouse_highlight_radius: MouseHighlightRadius,
}
input!(RecordingStart { #[serde(default)] region: SuppliedRecordingOption<[f64; 4]>, options: Option<RecordingOptions>, idempotency_key: Option<String> });
choices!(RecordingAction {
    Pause,
    Resume,
    Stop,
    Cancel,
    CancelRender,
    Copy,
    Close,
    Retry,
    KeepSource,
    UseOriginalRecording,
    Discard,
    Annotations,
    Undo,
    Redo,
    Reset
});
input!(RecordingState { task_id: Option<String> });
input!(RecordingControl { recording_id: String, task_id: Option<String>, action: RecordingAction, payload: Option<Annotations> });
input!(PinnedId { id: String });
input!(PinnedList { offset: Option<u32>, limit: Option<HistoryPageSize> });
#[derive(Deserialize, JsonSchema)]
#[serde(tag = "kind", rename_all = "snake_case", deny_unknown_fields)]
enum PinnedSource {
    File { path: String },
    Clipboard,
    Text { text: String },
    Html { html: String },
}
input!(PinnedCreate { source: PinnedSource, group_id: Option<String>, idempotency_key: Option<String> });
input!(PinnedReplace {
    id: String,
    source: PinnedSource
});
choices!(Rotation {
    Clockwise,
    Counterclockwise,
    Reset
});
choices!(Flip {
    Horizontal,
    Vertical
});
input!(PinnedProperties {
    geometry: Option<[f64; 4]>,
    scale_percent: Option<PinnedScalePercent>,
    opacity_percent: Option<PinnedOpacityPercent>,
    click_through: Option<bool>,
    click_through_opacity_percent: Option<Percentage>,
    always_on_top: Option<bool>,
    show_border: Option<bool>,
    show_shadow: Option<bool>,
    thumbnail: Option<bool>,
    hide_to_top: Option<bool>,
    rotation: Option<Rotation>,
    flip: Option<Flip>
});
input!(PinnedUpdate {
    id: String,
    properties: PinnedProperties
});
choices!(PinnedAction {
    Show,
    Hide,
    Close,
    Destroy,
    RestoreLast,
    ShowAll,
    HideOthers,
    CloseOthers,
    CloseAll
});
input!(PinnedActionInput { action: PinnedAction, id: Option<String> });
choices!(PinnedOutput { Copy, Save });
input!(PinnedExport { id: String, output: PinnedOutput, path: Option<String>, original: Option<bool> });
choices!(PinnedEditAction {
    Annotations,
    Undo,
    Redo,
    Reset,
    Recognize,
    #[cfg(not(feature = "mini"))]
    Translate,
    RecognitionEdit,
    Duplicate,
    Delete,
    Order,
    Align,
    Opacity,
    SerialText,
    SerialAdjust,
    TemplateInsert,
    TemplateExport,
    AutoFilter,
    Tool,
    ToolStyle,
    Editing
});
input!(Editing { enabled: bool });
input!(Duplicate { offset:Option<[f64;2]> });
input!(Ordering { order: Order });
input!(Aligning {
    alignment: Alignment
});
input!(Opacity { opacity: f64 });
input!(SerialAdjust { delta: i32 });
input!(TemplateInsert {
    payload: String,
    center: [f64; 2]
});
choices!(FilterCategory {
    Text,
    TextInBox,
    Image,
    Avatar,
    Icon,
    MessageBox,
    TextBlock
});
input!(PinnedAutoFilter { categories:Vec<FilterCategory> });
#[derive(Deserialize, JsonSchema)]
#[serde(untagged)]
enum PinnedPayload {
    Annotations(Annotations),
    Recognize(DocumentRecognize),
    RecognitionEdit(EditRecognition),
    Duplicate(Duplicate),
    Ordering(Ordering),
    Aligning(Aligning),
    Opacity(Opacity),
    SerialAdjust(SerialAdjust),
    TemplateInsert(TemplateInsert),
    AutoFilter(PinnedAutoFilter),
    Tool(DocumentTool),
    ToolStyle(Box<ToolStyle>),
    Editing(Editing),
}
input!(PinnedEdit { id: String, action: PinnedEditAction, payload: Option<PinnedPayload> });
choices!(GroupAction {
    Create,
    Activate,
    Move,
    Delete,
    DeleteEmpty
});
input!(GroupUpdate { action: GroupAction, name: Option<String>, group_id: Option<String>, id: Option<String> });

pub const TOOLS: &[(&str, &str, bool)] = &[
    (
        "snow_shot_artifact_list",
        "List owned retained artifacts with MIME, size, digest and expiry metadata.",
        true,
    ),
    (
        "snow_shot_artifact_read",
        "Read an owned artifact in bounded base64 chunks; continue with next_offset until eof.",
        true,
    ),
    (
        "snow_shot_artifact_release",
        "Release an owned retained artifact.",
        false,
    ),
    (
        "snow_shot_app_status",
        "Read application status and available feature domains.",
        true,
    ),
    (
        "snow_shot_app_displays",
        "List capture displays and their coordinate mappings.",
        true,
    ),
    (
        "snow_shot_app_action",
        "Open an application page, restart, or quit Snow Shot.",
        false,
    ),
    (
        "snow_shot_settings_get",
        "Read settings and typed options without credentials. Use section \"screen-recording\" to refresh microphones. An empty microphone ID follows the system default.",
        true,
    ),
    (
        "snow_shot_settings_update",
        "Update settings by field ID with an expected settings revision.",
        false,
    ),
    (
        "snow_shot_settings_reset",
        "Reset the specified settings section.",
        false,
    ),
    (
        "snow_shot_settings_action",
        "Run a settings action with explicit arguments.",
        false,
    ),
    #[cfg(not(feature = "mini"))]
    (
        "snow_shot_models_list",
        "Read configured model metadata without credentials.",
        true,
    ),
    #[cfg(not(feature = "mini"))]
    (
        "snow_shot_models_update",
        "Update model definitions, retaining omitted credentials.",
        false,
    ),
    #[cfg(not(feature = "mini"))]
    (
        "snow_shot_credentials_set",
        "Replace a model credential without returning its value.",
        false,
    ),
    (
        "snow_shot_history_list",
        "Search screenshot history using a bounded page and opaque cursor.",
        true,
    ),
    (
        "snow_shot_history_get",
        "Read a history entry, optionally including its image.",
        true,
    ),
    (
        "snow_shot_history_delete",
        "Delete a history entry at the expected history revision.",
        false,
    ),
    (
        "snow_shot_history_clear",
        "Clear screenshot history at the expected history revision.",
        false,
    ),
    (
        "snow_shot_history_action",
        "Open a history image in the editor or pin it.",
        false,
    ),
    (
        "snow_shot_configuration_export",
        "Export configuration to an explicit absolute path.",
        false,
    ),
    (
        "snow_shot_configuration_import",
        "Import configuration from an explicit absolute path.",
        false,
    ),
    (
        "snow_shot_storage_status",
        "Read cache and storage usage.",
        true,
    ),
    (
        "snow_shot_storage_cleanup",
        "Clean an explicitly selected storage category.",
        false,
    ),
    (
        "snow_shot_permissions_get",
        "Read native capture and accessibility permission state.",
        true,
    ),
    (
        "snow_shot_permissions_request",
        "Request an OS permission or open its settings page.",
        false,
    ),
    (
        "snow_shot_updates_status",
        "Read application update state.",
        true,
    ),
    (
        "snow_shot_updates_action",
        "Check, download, cancel, or apply an application update.",
        false,
    ),
    (
        "snow_shot_templates_list",
        "List drawing or watermark templates.",
        true,
    ),
    (
        "snow_shot_templates_update",
        "Replace a validated drawing or watermark template collection.",
        false,
    ),
    #[cfg(not(feature = "mini"))]
    (
        "snow_shot_translation_catalog",
        "Read translation models, languages, and preferences without credentials.",
        true,
    ),
    #[cfg(not(feature = "mini"))]
    (
        "snow_shot_translation_start",
        "Translate explicit text using configured providers and return an owned job handle.",
        false,
    ),
    (
        "snow_shot_document_open",
        "Open an isolated background image document; file is the default source.",
        false,
    ),
    (
        "snow_shot_document_list",
        "List background documents owned by this client.",
        true,
    ),
    (
        "snow_shot_document_state",
        "Read an owned background document and its revision.",
        true,
    ),
    (
        "snow_shot_document_clone",
        "Clone an owned background document.",
        false,
    ),
    (
        "snow_shot_document_apply_annotations",
        "Apply one typed annotation transaction to a background document.",
        false,
    ),
    (
        "snow_shot_document_set_tool",
        "Select the active background document canvas tool.",
        false,
    ),
    (
        "snow_shot_document_set_tool_style",
        "Set background document drawing defaults or selected styles.",
        false,
    ),
    (
        "snow_shot_document_edit_elements",
        "Select, duplicate, order, align or edit background document elements.",
        false,
    ),
    (
        "snow_shot_document_draw_template",
        "Insert or export a background document drawing template.",
        false,
    ),
    (
        "snow_shot_document_sample_color",
        "Read the rendered color at a canvas point.",
        true,
    ),
    (
        "snow_shot_document_recapture",
        "Replace the source of an owned document, preserving valid annotations and selection.",
        false,
    ),
    (
        "snow_shot_document_present",
        "Explicitly present an owned document in the visible editor.",
        false,
    ),
    (
        "snow_shot_document_set_selection",
        "Change a background document selection in canvas coordinates.",
        false,
    ),
    (
        "snow_shot_document_undo",
        "Undo the last background document edit.",
        false,
    ),
    (
        "snow_shot_document_redo",
        "Redo a background document edit.",
        false,
    ),
    (
        "snow_shot_document_render",
        "Render an immutable snapshot of a background document.",
        true,
    ),
    (
        "snow_shot_document_copy",
        "Copy a background document snapshot to the clipboard.",
        false,
    ),
    (
        "snow_shot_document_pin",
        "Pin a background document snapshot.",
        false,
    ),
    (
        "snow_shot_document_set_selection_style",
        "Set background document selection decoration and aspect ratio.",
        false,
    ),
    (
        "snow_shot_document_save",
        "Save a background document to an explicit absolute path.",
        false,
    ),
    (
        "snow_shot_document_close",
        "Close an owned background document.",
        false,
    ),
    (
        "snow_shot_document_recognize",
        "Start background recognition and return an owned job handle.",
        false,
    ),
    (
        "snow_shot_document_recognition_state",
        "Read retained recognition state at the expected document revision.",
        true,
    ),
    (
        "snow_shot_document_auto_filter",
        "Detect and filter selected categories in an owned background document through a cancelable job.",
        false,
    ),
    (
        "snow_shot_document_edit_recognition",
        if crate::edition::MINI {
            "Edit retained text recognition using its own revision."
        } else {
            "Edit retained text or table recognition using its own revision."
        },
        false,
    ),
    (
        "snow_shot_document_export_recognition",
        "Return, copy or save retained document recognition.",
        false,
    ),
    (
        "snow_shot_document_original_content",
        "Return, copy or save original source text or HTML.",
        false,
    ),
    (
        "snow_shot_job_list",
        "List background jobs owned by this client.",
        true,
    ),
    (
        "snow_shot_job_get",
        "Read an owned background job status and result.",
        true,
    ),
    (
        "snow_shot_job_cancel",
        "Request cancellation of an owned background job.",
        false,
    ),
    (
        "snow_shot_recording_state",
        "Read the current recording and list owned export tasks, or inspect one export by task_id.",
        true,
    ),
    (
        "snow_shot_recording_start",
        "Start a recording with explicit options. Video requires a region. M4A can start with only audio sources. post_processing enables rendering after Stop; post_processing_effect selects progress_bar or playback_time. progress_bar_color uses #RRGGBBAA (alpha last); #RRGGBB and color names are also accepted.",
        false,
    ),
    (
        "snow_shot_recording_control",
        "Control the current recording or supply an owned task_id, its recording_id and its revision to control an earlier export; cancel_render stops rendering, retry repeats it, keep_source preserves files, use_original_recording delivers the retained original after a preset upgrade fails, and discard explicitly removes them.",
        false,
    ),
    (
        "snow_shot_pinned_list",
        "List pinned images and their revisions.",
        true,
    ),
    (
        "snow_shot_pinned_get",
        "Read a pinned image state by stable ID.",
        true,
    ),
    (
        "snow_shot_pinned_create",
        "Pin a file, clipboard image, text, or HTML.",
        false,
    ),
    (
        "snow_shot_pinned_replace",
        "Replace a pinned image from a typed source.",
        false,
    ),
    (
        "snow_shot_pinned_update",
        "Update pinned image geometry and presentation properties.",
        false,
    ),
    (
        "snow_shot_pinned_action",
        "Show, hide, close, restore, or destroy pinned windows.",
        false,
    ),
    (
        "snow_shot_pinned_export",
        "Save or copy a pinned image.",
        false,
    ),
    (
        "snow_shot_pinned_edit",
        "Edit pinned annotations and recognized content.",
        false,
    ),
    ("snow_shot_group_list", "List pinned window groups.", true),
    (
        "snow_shot_group_update",
        "Create, activate, move to, or delete a pinned window group.",
        false,
    ),
];

pub fn schema(name: &str, input: Option<Value>) -> Result<Map<String, Value>, serde_json::Error> {
    if !crate::edition::method_enabled(name)
        || input
            .as_ref()
            .is_some_and(|value| !crate::edition::input_enabled(name, value))
    {
        return Err(serde::de::Error::custom(
            "This operation is unavailable in the compiled edition",
        ));
    }
    match name {
        "snow_shot_artifact_list" => model::<Empty>(input),
        "snow_shot_artifact_read" => model::<ArtifactRead>(input),
        "snow_shot_artifact_release" => model::<ArtifactRelease>(input),
        "snow_shot_app_status"
        | "snow_shot_app_displays"
        | "snow_shot_storage_status"
        | "snow_shot_permissions_get"
        | "snow_shot_updates_status"
        | "snow_shot_document_list"
        | "snow_shot_job_list"
        | "snow_shot_group_list" => model::<Empty>(input),
        #[cfg(not(feature = "mini"))]
        "snow_shot_models_list" | "snow_shot_translation_catalog" => model::<Empty>(input),
        "snow_shot_app_action" => model::<AppActionInput>(input),
        "snow_shot_settings_get" => model::<Section>(input),
        "snow_shot_settings_update" => model::<Revision<SettingsUpdate>>(input),
        "snow_shot_settings_reset" => model::<Revision<SettingsReset>>(input),
        "snow_shot_settings_action" => model::<Revision<SettingsAction>>(input),
        #[cfg(not(feature = "mini"))]
        "snow_shot_models_update" => model::<Revision<ModelsUpdate>>(input),
        #[cfg(not(feature = "mini"))]
        "snow_shot_credentials_set" => model::<Revision<Credential>>(input),
        "snow_shot_history_list" => model::<HistoryList>(input),
        "snow_shot_history_get" => model::<HistoryGet>(input),
        "snow_shot_history_delete" => model::<Revision<HistoryId>>(input),
        "snow_shot_history_clear" => model::<Revision<Empty>>(input),
        "snow_shot_history_action" => model::<HistoryActionInput>(input),
        "snow_shot_configuration_export" => model::<FilePath>(input),
        "snow_shot_configuration_import" => model::<Revision<FilePath>>(input),
        "snow_shot_storage_cleanup" => model::<Revision<Cleanup>>(input),
        "snow_shot_permissions_request" => model::<Permission>(input),
        "snow_shot_updates_action" => model::<UpdateInput>(input),
        "snow_shot_templates_list" => model::<TemplateList>(input),
        "snow_shot_templates_update" => model::<Revision<TemplateUpdate>>(input),
        #[cfg(not(feature = "mini"))]
        "snow_shot_translation_start" => {
            let exclusive = [
                "texts",
                "source",
                "source_language",
                "target_language",
                "model_id",
            ];
            if input.as_ref().is_some_and(|v| {
                v.get("retry_job_id").is_some() && exclusive.iter().any(|key| v.get(key).is_some())
            }) {
                return Err(<serde_json::Error as serde::de::Error>::custom(
                    "retry_job_id cannot be combined with new translation input",
                ));
            }
            let listing = input.is_none();
            let mut schema = model::<TranslationStart>(input)?;
            if listing {
                schema.insert("allOf".into(), serde_json::json!([{"if":{"required":["retry_job_id"]},"then":{"not":{"anyOf":exclusive.iter().map(|key|serde_json::json!({"required":[key]})).collect::<Vec<_>>()}}}]));
            }
            Ok(schema)
        }
        "snow_shot_document_open" => model::<DocumentOpen>(input),
        "snow_shot_document_state" => model::<DocumentId>(input),
        "snow_shot_document_clone"
        | "snow_shot_document_close"
        | "snow_shot_document_undo"
        | "snow_shot_document_redo" => model::<DocumentMutation<Empty>>(input),
        "snow_shot_document_apply_annotations" => model::<DocumentMutation<Annotations>>(input),
        "snow_shot_document_set_tool" => model::<DocumentMutation<DocumentTool>>(input),
        "snow_shot_document_set_tool_style" => model::<DocumentToolStyleMutation>(input),
        "snow_shot_document_edit_elements" => {
            if input.as_ref().is_some_and(|v| {
                v.get("action").and_then(Value::as_str) == Some("erase_path")
                    && !v
                        .get("points")
                        .and_then(Value::as_array)
                        .is_some_and(|p| (1..=8192).contains(&p.len()))
            }) {
                return Err(serde::de::Error::custom(
                    "erase_path requires 1 to 8192 points",
                ));
            }
            model::<DocumentMutation<DocumentElementEdit>>(input)
        }
        "snow_shot_document_draw_template" => model::<DocumentMutation<DrawTemplate>>(input),
        "snow_shot_document_sample_color" => model::<DocumentMutation<DocumentPoint>>(input),
        "snow_shot_document_recapture" => model::<DocumentMutation<DocumentRecapture>>(input),
        "snow_shot_document_present" => model::<DocumentMutation<Empty>>(input),
        "snow_shot_document_set_selection" => model::<DocumentMutation<DocumentSelection>>(input),
        "snow_shot_document_render" | "snow_shot_document_copy" | "snow_shot_document_pin" => {
            model::<DocumentMutation<Render>>(input)
        }
        "snow_shot_document_set_selection_style" => {
            model::<DocumentMutation<SelectionStyle>>(input)
        }
        "snow_shot_document_save" => model::<DocumentMutation<DocumentSave>>(input),
        "snow_shot_document_recognize" => model::<DocumentMutation<DocumentRecognize>>(input),
        "snow_shot_document_auto_filter" => model::<DocumentMutation<PinnedAutoFilter>>(input),
        "snow_shot_document_recognition_state" => model::<DocumentMutation<Empty>>(input),
        "snow_shot_document_edit_recognition" => {
            model::<DocumentMutation<DocumentRecognitionEdit>>(input)
        }
        "snow_shot_document_export_recognition" => {
            model::<DocumentMutation<ExportRecognition>>(input)
        }
        "snow_shot_document_original_content" => {
            model::<DocumentMutation<OriginalContentOutput>>(input)
        }
        "snow_shot_job_get" | "snow_shot_job_cancel" => model::<JobId>(input),
        "snow_shot_recording_start" => {
            let Some(value) = input else {
                return model::<RecordingStart>(None);
            };
            let request: RecordingStart = serde_json::from_value(value)?;
            if request.region.0.is_none()
                && request
                    .options
                    .and_then(|o| o.format.0)
                    .is_some_and(|f| !matches!(f, RecordingFormat::M4a))
            {
                return Err(serde::de::Error::custom(
                    "video recording requires a region",
                ));
            }
            Ok(Map::new())
        }
        "snow_shot_recording_state" => model::<RecordingState>(input),
        "snow_shot_recording_control" => model::<Revision<RecordingControl>>(input),
        "snow_shot_pinned_get" => model::<PinnedId>(input),
        "snow_shot_pinned_list" => model::<PinnedList>(input),
        "snow_shot_pinned_create" => model::<PinnedCreate>(input),
        "snow_shot_pinned_replace" => model::<Revision<PinnedReplace>>(input),
        "snow_shot_pinned_update" => model::<Revision<PinnedUpdate>>(input),
        "snow_shot_pinned_action" => {
            if input.as_ref().is_some_and(|v| {
                v.get("action").and_then(Value::as_str) != Some("restore_last")
                    && !v
                        .get("id")
                        .and_then(Value::as_str)
                        .is_some_and(|id| !id.is_empty())
            }) {
                return Err(serde::de::Error::custom("Pinned action requires an id"));
            }
            let generating = input.is_none();
            let mut schema = model::<Revision<PinnedActionInput>>(input)?;
            if generating {
                schema.insert("allOf".into(), serde_json::json!([{"if":{"properties":{"action":{"const":"restore_last"}},"required":["action"]},"then":{},"else":{"required":["id"]}}]));
            }
            Ok(schema)
        }
        "snow_shot_pinned_export" => model::<Revision<PinnedExport>>(input),
        "snow_shot_pinned_edit" => model::<Revision<PinnedEdit>>(input),
        "snow_shot_group_update" => model::<Revision<GroupUpdate>>(input),
        _ => Err(<serde_json::Error as serde::de::Error>::custom(
            "unknown tool",
        )),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;
    #[test]
    fn recording_task_selectors_preserve_legacy_requests() {
        for args in [json!({}), json!({"task_id": "export"})] {
            assert!(schema("snow_shot_recording_state", Some(args)).is_ok());
        }
        let mut args =
            json!({"recording_id": "recording", "action": "retry", "expected_revision": 4});
        assert!(schema("snow_shot_recording_control", Some(args.clone())).is_ok());
        args["task_id"] = json!("export");
        assert!(schema("snow_shot_recording_control", Some(args.clone())).is_ok());
        args["task_id"] = json!(4);
        assert!(schema("snow_shot_recording_control", Some(args)).is_err());
        assert!(schema("snow_shot_recording_state", Some(json!({"task_id": 4}))).is_err());
    }

    #[test]
    fn recording_schema_matches_application_validation() {
        assert!(
            schema(
                "snow_shot_recording_start",
                Some(json!({"options":{"format":"mp4"}}))
            )
            .is_err()
        );
        assert!(
            schema(
                "snow_shot_recording_start",
                Some(json!({"region":null,"options":{"format":"m4a"}}))
            )
            .is_err()
        );
        assert!(
            schema(
                "snow_shot_recording_start",
                Some(json!({"options":{"format":"m4a","microphone":true}}))
            )
            .is_ok()
        );

        fn primitive_contract(root: &Value, schema: &Value) -> Value {
            if let Some(reference) = schema.get("$ref").and_then(Value::as_str) {
                return primitive_contract(root, root.pointer(&reference[1..]).unwrap());
            }
            let mut result = Map::new();
            for key in ["type", "minimum", "maximum", "enum"] {
                if let Some(value) = schema.get(key) {
                    result.insert(key.into(), value.clone());
                }
            }
            if let Some(choices) = result.get_mut("enum").and_then(Value::as_array_mut) {
                choices.sort_unstable_by_key(Value::to_string);
            }
            Value::Object(result)
        }

        let catalog: Value =
            serde_json::from_str(include_str!("../../../mcp-capabilities.json")).unwrap();
        // Qt consumes this canonical contract through its generated header;
        // these Rust input types and serde validation remain independent.
        let expected = catalog["surface_contracts"]["recording_options"]["validation"]
            .as_object()
            .unwrap();
        let published = Value::Object(model::<RecordingOptions>(None).unwrap());
        let actual: Map<String, Value> = published["properties"]
            .as_object()
            .unwrap()
            .iter()
            .map(|(name, schema)| (name.clone(), primitive_contract(&published, schema)))
            .collect();
        assert!(
            actual.keys().eq(expected.keys()),
            "Rust and Qt recording fields differ"
        );
        assert!(
            published.get("required").is_none(),
            "All recording overrides are optional"
        );
        assert!(model::<RecordingOptions>(Some(json!({}))).is_ok());

        for (name, contract) in expected {
            assert_eq!(
                actual[name],
                primitive_contract(&catalog, contract),
                "Rust recording field {name} differs from Qt validation"
            );
            let accepts = |value: Value| {
                model::<RecordingOptions>(Some(Value::Object(Map::from_iter([(
                    name.clone(),
                    value,
                )]))))
                .is_ok()
            };
            assert!(
                !accepts(Value::Null),
                "{name} must reject a supplied null override"
            );
            let wrong_type = match contract["type"].as_str().unwrap() {
                "integer" => json!(8.5),
                "boolean" => json!("true"),
                "string" => json!(true),
                kind => panic!("Unsupported application primitive: {kind}"),
            };
            assert!(
                !accepts(wrong_type),
                "{name} must reject the wrong input type"
            );
            if let Some(choices) = contract.get("enum").and_then(Value::as_array) {
                for choice in choices {
                    assert!(accepts(choice.clone()), "{name} must accept {choice}");
                }
                let invalid = if contract["type"] == "integer" {
                    json!(0)
                } else {
                    json!("unsupported_recording_option")
                };
                assert!(!accepts(invalid), "{name} must reject an unknown choice");
            } else if contract["type"] == "integer" {
                let minimum = contract["minimum"].as_i64().unwrap();
                let maximum = contract["maximum"].as_i64().unwrap();
                assert!(accepts(json!(minimum)), "{name} must accept its minimum");
                assert!(accepts(json!(maximum)), "{name} must accept its maximum");
                assert!(
                    !accepts(json!(minimum - 1)),
                    "{name} must enforce its minimum"
                );
                assert!(
                    !accepts(json!(maximum + 1)),
                    "{name} must enforce its maximum"
                );
            }
        }
    }
    #[test]
    fn recording_mouse_highlight_radius_matches_application_bounds() {
        for radius in [8, 24, 128] {
            assert!(
                schema(
                    "snow_shot_recording_start",
                    Some(json!({
                        "region": [0, 0, 320, 240],
                        "options": {"mouse_highlight": true, "mouse_highlight_radius": radius}
                    }))
                )
                .is_ok(),
                "supported radius {radius}"
            );
        }
        for radius in [
            json!(-1),
            json!(7),
            json!(129),
            json!(8.5),
            json!("24"),
            json!(true),
        ] {
            assert!(
                schema(
                    "snow_shot_recording_start",
                    Some(json!({
                        "region": [0, 0, 320, 240],
                        "options": {"mouse_highlight_radius": radius}
                    }))
                )
                .is_err(),
                "invalid radius {radius}"
            );
        }
        let published = schema("snow_shot_recording_start", None).unwrap();
        let radius = &published["$defs"]["MouseHighlightRadius"];
        assert_eq!(radius["type"], "integer");
        assert_eq!(radius["minimum"], 8);
        assert_eq!(radius["maximum"], 128);
    }
    #[test]
    fn recording_capability_catalogs_match_typed_options_without_duplicates() {
        let published = model::<RecordingOptions>(None).unwrap();
        let properties = published["properties"].as_object().unwrap();
        let expected: std::collections::BTreeSet<_> =
            properties.keys().map(String::as_str).collect();
        for (edition, source) in [
            ("full", include_str!("../../../mcp-capabilities.json")),
            ("mini", include_str!("../../../mcp-capabilities-mini.json")),
        ] {
            let catalog: Value = serde_json::from_str(source).unwrap();
            let members = catalog["surface_contracts"]["recording_options"]["members"]
                .as_array()
                .unwrap();
            let actual: std::collections::BTreeSet<_> = members
                .iter()
                .map(|member| member.as_str().unwrap())
                .collect();
            assert_eq!(actual.len(), members.len(), "{edition}: duplicate options");
            assert_eq!(
                actual, expected,
                "{edition}: recording options differ from schema"
            );
        }
    }
    #[test]
    fn recording_post_processing_options_and_retained_source_actions_are_typed() {
        for effect in ["progress_bar", "playback_time"] {
            assert!(
                schema(
                    "snow_shot_recording_start",
                    Some(json!({
                        "region": [0, 0, 320, 240],
                        "options": {"post_processing": true, "post_processing_effect": effect,
                                    "progress_bar_color": "#1464C880", "quality": 70,
                                    "separate_audio_tracks": true}
                    }))
                )
                .is_ok()
            );
        }
        for (key, value) in [
            ("post_processing", json!(1)),
            ("post_processing_effect", json!("both")),
            ("progress_bar_color", json!(42)),
            ("render_mode", json!("post_recording")),
            ("quality", json!(101)),
        ] {
            let mut input = json!({"region": [0,0,320,240], "options": {}});
            input["options"][key] = value;
            assert!(
                schema("snow_shot_recording_start", Some(input)).is_err(),
                "{key}"
            );
        }
        for action in [
            "cancel",
            "cancel_render",
            "retry",
            "keep_source",
            "use_original_recording",
            "discard",
        ] {
            assert!(
                schema(
                    "snow_shot_recording_control",
                    Some(json!({
                        "recording_id": "recording", "expected_revision": 1, "action": action
                    }))
                )
                .is_ok(),
                "{action}"
            );
        }
    }
    #[test]
    fn recording_accepts_only_known_microphone_noise_reduction_levels() {
        for value in ["disabled", "low", "medium", "high"] {
            assert!(
                serde_json::from_value::<RecordingOptions>(
                    json!({"microphone_noise_reduction": value})
                )
                .is_ok()
            );
        }
        for value in [
            json!("off"),
            json!("LOW"),
            json!(1),
            json!(false),
            json!(null),
        ] {
            assert!(
                serde_json::from_value::<RecordingOptions>(
                    json!({"microphone_noise_reduction": value})
                )
                .is_err()
            );
        }
    }

    #[test]
    fn recording_accepts_only_boolean_separate_audio_tracks() {
        for value in [serde_json::json!(true), serde_json::json!(false)] {
            assert!(
                schema(
                    "snow_shot_recording_start",
                    Some(serde_json::json!({
                        "region": [0, 0, 320, 240], "options": {"separate_audio_tracks": value}
                    }))
                )
                .is_ok()
            );
        }
        assert!(
            schema(
                "snow_shot_recording_start",
                Some(serde_json::json!({
                    "region": [0, 0, 320, 240], "options": {"separate_audio_tracks": 1}
                }))
            )
            .is_err()
        );
    }

    #[test]
    fn recording_accepts_only_boolean_record_mouse_scrolling() {
        for value in [serde_json::json!(true), serde_json::json!(false)] {
            assert!(
                schema(
                    "snow_shot_recording_start",
                    Some(serde_json::json!({
                        "region": [0, 0, 320, 240], "options": {"record_mouse_scrolling": value}
                    }))
                )
                .is_ok()
            );
        }
        assert!(
            schema(
                "snow_shot_recording_start",
                Some(serde_json::json!({
                    "region": [0, 0, 320, 240], "options": {"record_mouse_scrolling": 1}
                }))
            )
            .is_err()
        );
    }

    #[test]
    fn all_domain_contracts_have_unique_schemas_and_mutations_are_revisioned() {
        let mut names = std::collections::HashSet::new();
        for (name, _, _) in TOOLS
            .iter()
            .filter(|(name, _, _)| crate::edition::method_enabled(name))
        {
            assert!(names.insert(name), "{name}");
            assert!(
                schema(name, None).unwrap().get("type") == Some(&json!("object")),
                "{name}"
            );
        }
        assert!(schema("snow_shot_settings_update", Some(json!({"values":{}}))).is_err());
        assert!(schema("snow_shot_document_apply_annotations",Some(json!({"document_id":"d","expected_revision":1,"operations":[{"type":"execute"}]}))).is_err());
        assert!(schema("snow_shot_document_apply_annotations",Some(json!({"document_id":"d","expected_revision":1,"operations":[{"type":"rectangle","bounds":[0,0,20,20],"style":{}}]}))).is_ok());
        assert!(
            schema(
                "snow_shot_settings_update",
                Some(json!({"expected_revision":2,"values":{"general.language":"en_US"}}))
            )
            .is_ok()
        );
        assert!(
            schema(
                "snow_shot_document_open",
                Some(json!({"source":"capture","target":"focused_window","delay_seconds":10}))
            )
            .is_ok()
        );
        assert!(
            schema(
                "snow_shot_document_open",
                Some(json!({"source":"capture","delay_seconds":11}))
            )
            .is_err()
        );
    }
    #[test]
    fn recording_limits_and_nested_pin_operations_are_validated() {
        for action in [
            "show",
            "hide",
            "close",
            "destroy",
            "show_all",
            "hide_others",
            "close_others",
            "close_all",
        ] {
            assert!(
                schema(
                    "snow_shot_pinned_action",
                    Some(json!({"id":"pin","expected_revision":1,"action":action}))
                )
                .is_ok(),
                "{action}"
            );
            assert!(
                schema(
                    "snow_shot_pinned_action",
                    Some(json!({"expected_revision":1,"action":action}))
                )
                .is_err(),
                "{action}"
            );
        }
        assert!(
            schema(
                "snow_shot_pinned_action",
                Some(json!({"expected_revision":1,"action":"restore_last"}))
            )
            .is_ok()
        );
        let input = json!({"region":[0,0,1920,1080],"options":{"frame_rate":60,"clarity":"1080p","keyboard_size":32,"quality":100,"path":"C:/capture.mp4"}});
        assert!(schema("snow_shot_recording_start", Some(input.clone())).is_ok());
        for (key, value) in [
            ("frame_rate", json!(240)),
            ("quality", json!(101)),
            ("quality", json!(-1)),
            ("quality", json!(1.5)),
            ("clarity", json!("8k")),
            ("keyboard_size", json!(256)),
            ("surprise", json!(true)),
        ] {
            let mut invalid = input.clone();
            invalid["options"][key] = value;
            assert!(
                schema("snow_shot_recording_start", Some(invalid)).is_err(),
                "{key}"
            );
        }
        assert!(
            schema(
                "snow_shot_pinned_create",
                Some(json!({"source":{"kind":"file","path":"C:/image.png","command":"bad"}}))
            )
            .is_err()
        );
        assert!(schema("snow_shot_pinned_edit",Some(json!({"id":"p","expected_revision":1,"action":"recognize","payload":{"kind":"text"}}))).is_ok());
    }

    #[test]
    fn pinned_percentage_ranges_match_the_window() {
        let published = Value::Object(model::<PinnedProperties>(None).unwrap());
        for (key, min, max) in [
            ("scale_percent", 10, 500),
            ("opacity_percent", 10, 100),
            ("click_through_opacity_percent", 0, 100),
        ] {
            let choices = published["properties"][key]["anyOf"].as_array().unwrap();
            let reference = choices
                .iter()
                .find_map(|choice| choice["$ref"].as_str())
                .unwrap();
            assert_eq!(
                published
                    .pointer(reference.strip_prefix('#').unwrap())
                    .unwrap(),
                &json!({"type":"integer", "minimum":min, "maximum":max}),
                "published range for {key}"
            );
            for (value, valid) in [
                (json!(min - 1), false),
                (json!(min), true),
                (json!(max), true),
                (json!(max + 1), false),
                (json!(25.5), false),
            ] {
                let input = json!({"id":"pin", "expected_revision":1, "properties":{(key):value}});
                assert_eq!(
                    schema("snow_shot_pinned_update", Some(input)).is_ok(),
                    valid,
                    "{key} {value}"
                );
            }
        }
    }

    #[test]
    fn pinned_shadow_visibility_is_an_independent_boolean_property() {
        for border in [false, true] {
            for shadow in [false, true] {
                assert!(
                    schema(
                        "snow_shot_pinned_update",
                        Some(json!({"id":"pin", "expected_revision":1,
                            "properties":{"show_border":border,"show_shadow":shadow}}))
                    )
                    .is_ok()
                );
            }
        }
        for invalid in [json!(1), json!("true")] {
            assert!(
                schema(
                    "snow_shot_pinned_update",
                    Some(json!({"id":"pin", "expected_revision":1,
                        "properties":{"show_shadow":invalid}}))
                )
                .is_err()
            );
        }
    }
    #[test]
    fn pdf_page_size_accepts_standard_and_custom_paper() {
        for paper in ["a3", "a4", "a5", "b5", "letter", "legal"] {
            let page = json!({"paper": paper, "orientation": "portrait", "margin_mm": 2.5});
            assert!(serde_json::from_value::<PdfPageSize>(page).is_ok());
        }
        for page in [
            json!("image_size"),
            json!("a4_landscape"),
            json!("a4_portrait"),
            json!({"paper":"image_size"}),
            json!({"paper":"a3"}),
            json!({"paper":"custom","width_mm":300.5,"height_mm":150,"margin_mm":0}),
        ] {
            assert!(serde_json::from_value::<PdfPageSize>(page).is_ok());
        }
        assert!(schema("snow_shot_document_save", Some(json!({
            "document_id": "d", "expected_revision": 1, "path": "C:/custom.pdf", "format": "pdf",
            "pdf_page_size": {"paper": "custom", "width_mm": 300.5, "height_mm": 150}
        }))).is_ok());
        assert!(
            serde_json::from_value::<PdfPageSize>(json!({"paper":"a4","orientation":"landscape"}))
                .is_ok()
        );
        for page in [
            json!(null),
            json!({"paper":"unknown"}),
            json!({"paper":"a3","width_mm":20,"height_mm":10}),
            json!({"paper":"a4","orientation":null}),
            json!({"paper":"custom","width_mm":20}),
            json!({"paper":"custom","width_mm":20,"height_mm":10,"orientation":"portrait"}),
            json!({"paper":"custom","width_mm":20,"height_mm":10,"margin_mm":null}),
            json!({"paper":"image_size","margin_mm":0}),
            json!({"paper":"image_size","width_mm":20}),
            json!({"paper":"image_size","orientation":"landscape"}),
            json!({"paper":"a4","width_mm":"wide"}),
            json!({"paper":"a3","orientation":"auto"}),
            json!({"paper":"a3","orientation":"unknown"}),
        ] {
            assert!(serde_json::from_value::<PdfPageSize>(page).is_err());
        }
    }

    #[test]
    fn document_capture_recognition_and_artifact_contracts_have_distinct_bounds() {
        assert!(
            schema(
                "snow_shot_document_save",
                Some(json!({"document_id":"d","expected_revision":1,"automatic_path":true}))
            )
            .is_err()
        );
        assert!(schema("snow_shot_document_save", Some(json!({"document_id":"d","expected_revision":1,"path":"C:/output.pdf","format":"pdf","quality":90,"compression_level":"medium","pdf_page_size":"a4_landscape","pdf_title":"Fixture"}))).is_ok());
        assert!(schema("snow_shot_document_edit_elements", Some(json!({"document_id":"d","expected_revision":1,"action":"erase_path","points":[[1,2],[3,4]]}))).is_ok());
        assert!(schema("snow_shot_document_edit_elements", Some(json!({"document_id":"d","expected_revision":1,"action":"erase_path","points":[]}))).is_err());
        assert!(super::super::schema("snow_shot_screenshot_edit_elements", Some(json!({"session_id":"s","expected_revision":1,"action":"erase_path","points":[[1,2]]}))).is_err());
        assert!(schema("snow_shot_pinned_edit", Some(json!({"id":"p","expected_revision":1,"action":"tool_style","payload":{"target":"arrow","style":{"arrow_ratio":2}}}))).is_ok());
        assert!(
            schema(
                "snow_shot_document_open",
                Some(
                    json!({"source":"capture","target":"monitor","monitor_id":"primary","scale":4})
                )
            )
            .is_ok()
        );
        assert!(
            schema(
                "snow_shot_document_open",
                Some(json!({"source":"capture","scale":4.01}))
            )
            .is_err()
        );
        assert!(schema("snow_shot_document_recapture", Some(json!({"document_id":"one","expected_revision":1,"idempotency_key":"repeat","source":"file","path":"C:/source.png"}))).is_ok());
        assert!(
            schema(
                "snow_shot_document_set_tool",
                Some(json!({"document_id":"one","expected_revision":1,"tool":"ocr"}))
            )
            .is_err()
        );
        assert!(schema("snow_shot_document_edit_recognition", Some(json!({"document_id":"one","expected_revision":1,"expected_recognition_revision":2,"action":"set_text","text":"edited"}))).is_ok());
        assert!(schema("snow_shot_document_edit_recognition", Some(json!({"document_id":"one","expected_revision":1,"action":"set_text","text":"edited"}))).is_err());
        for bytes in [0, 262145] {
            assert!(
                schema(
                    "snow_shot_artifact_read",
                    Some(json!({"artifact_id":"a","max_bytes":bytes}))
                )
                .is_err()
            );
        }
        assert!(
            schema(
                "snow_shot_artifact_read",
                Some(json!({"artifact_id":"a","offset":262144,"max_bytes":262144}))
            )
            .is_ok()
        );
        assert_eq!(
            schema(
                "snow_shot_translation_start",
                Some(json!({"source":"selection"}))
            )
            .is_ok(),
            !crate::edition::MINI
        );
        assert_eq!(
            schema(
                "snow_shot_translation_start",
                Some(json!({"retry_job_id":"prior"}))
            )
            .is_ok(),
            !crate::edition::MINI
        );
        assert!(
            schema(
                "snow_shot_translation_start",
                Some(json!({"retry_job_id":"prior","texts":["new"]}))
            )
            .is_err()
        );
    }
}

#[cfg(test)]
mod audio_gain_tests {
    use super::*;
    #[test]
    fn recording_audio_gains_validate_signed_integer_bounds() {
        for value in [-24, 0, 24] {
            let options: RecordingOptions = serde_json::from_value(
                serde_json::json!({"microphone_gain_db":value,"system_audio_gain_db":-value}),
            )
            .unwrap();
            assert_eq!(options.microphone_gain_db.0.unwrap().0, value);
            assert_eq!(options.system_audio_gain_db.0.unwrap().0, -value);
        }
        for value in [
            serde_json::json!(-25),
            serde_json::json!(25),
            serde_json::json!(0.5),
            serde_json::json!("0"),
            serde_json::json!(true),
        ] {
            assert!(
                serde_json::from_value::<RecordingOptions>(
                    serde_json::json!({"system_audio_gain_db":value})
                )
                .is_err()
            );
        }
    }
}

#[cfg(test)]
mod keyboard_filter_tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn recording_keyboard_filters_accept_only_supplied_boolean_values() {
        let omitted: RecordingOptions = serde_json::from_value(json!({})).unwrap();
        assert!(omitted.record_number_keys.0.is_none());
        assert!(omitted.record_letters_and_symbols.0.is_none());
        assert!(omitted.record_control_keys.0.is_none());
        assert!(omitted.preserve_keyboard_shortcuts.0.is_none());
        assert!(omitted.merge_consecutive_text.0.is_none());
        let published = model::<RecordingOptions>(None).unwrap();
        for key in [
            "record_number_keys",
            "record_letters_and_symbols",
            "record_control_keys",
            "preserve_keyboard_shortcuts",
            "merge_consecutive_text",
        ] {
            assert_eq!(published["properties"][key]["type"], "boolean", "{key}");
            for value in [json!(true), json!(false)] {
                let options = Value::Object(Map::from_iter([(key.into(), value)]));
                assert!(serde_json::from_value::<RecordingOptions>(options.clone()).is_ok());
                assert!(
                    schema(
                        "snow_shot_recording_start",
                        Some(json!({"region": [0, 0, 320, 240], "options": options}))
                    )
                    .is_ok(),
                    "{key}"
                );
            }
            for value in [json!(1), json!("true"), Value::Null, json!([]), json!({})] {
                let options = Value::Object(Map::from_iter([(key.into(), value)]));
                assert!(serde_json::from_value::<RecordingOptions>(options.clone()).is_err());
                assert!(
                    schema(
                        "snow_shot_recording_start",
                        Some(json!({"region": [0, 0, 320, 240], "options": options}))
                    )
                    .is_err(),
                    "{key}"
                );
            }
        }
    }
}

#[cfg(test)]
mod webcam_tests {
    use super::*;
    use serde_json::json;
    #[test]
    fn recording_webcam_options_validate_types_and_style_boundaries() {
        for size in [50, 150, 500] {
            for shape in ["square", "circle"] {
                assert!(
                    schema(
                        "snow_shot_recording_start",
                        Some(json!({
                            "region": [0, 0, 320, 240],
                            "options": {"webcam": true, "webcam_size": size, "webcam_shape": shape,
                                        "webcam_frame_rate": 12}
                        }))
                    )
                    .is_ok()
                );
            }
        }
        for (key, value) in [
            ("webcam", json!(1)),
            ("webcam_size", json!(49)),
            ("webcam_size", json!(501)),
            ("webcam_size", json!(150.5)),
            ("webcam_frame_rate", json!(0)),
            ("webcam_frame_rate", json!(31)),
            ("webcam_frame_rate", json!(12.5)),
            ("webcam_shape", json!("oval")),
        ] {
            let mut input = json!({"region": [0, 0, 320, 240], "options": {}});
            input["options"][key] = value;
            assert!(
                schema("snow_shot_recording_start", Some(input)).is_err(),
                "{key}"
            );
        }
    }
}
