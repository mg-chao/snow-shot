#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DeviceFlow {
    Render,
    Capture,
}

/// The recording request is immutable. Only startup may substitute the default
/// when the preferred microphone is unavailable.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub enum MicrophoneSelection {
    #[default]
    Default,
    Preferred(String),
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AudioDeviceInfo {
    pub id: String,
    pub name: String,
    pub is_default: bool,
    pub flow: DeviceFlow,
}
