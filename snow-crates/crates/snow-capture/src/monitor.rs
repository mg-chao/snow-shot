use std::fmt;

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub(crate) struct MonitorKey {
    pub(crate) adapter_luid: u64,
    pub(crate) output_id: u64,
}

impl MonitorKey {
    pub(crate) fn from_device_name(adapter_luid: u64, device_name: &str) -> Self {
        Self {
            adapter_luid,
            output_id: fnv1a_64(device_name.as_bytes()),
        }
    }
}

fn fnv1a_64(bytes: &[u8]) -> u64 {
    const OFFSET_BASIS: u64 = 0xcbf2_9ce4_8422_2325;
    const PRIME: u64 = 0x0000_0001_0000_01b3;

    let mut hash = OFFSET_BASIS;
    for byte in bytes {
        hash ^= u64::from(*byte);
        hash = hash.wrapping_mul(PRIME);
    }
    hash
}

/// Desktop coordinate bounds and oriented backing pixels captured in one enumeration.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct MonitorDesktopGeometry {
    pub x: f64,
    pub y: f64,
    pub width: f64,
    pub height: f64,
    pub pixel_width: u32,
    pub pixel_height: u32,
}

#[derive(Clone, Debug)]
enum MonitorObservation {
    Frame(MonitorDesktopGeometry),
    #[cfg(target_os = "macos")]
    Quartz(snow_macos::display::DisplayInfo),
}

#[derive(Clone, Debug)]
pub struct MonitorId {
    pub(crate) key: MonitorKey,

    pub(crate) handle: isize,

    name: String,

    is_primary: bool,
    observation: Option<MonitorObservation>,
}

impl MonitorId {
    pub fn from_parts(
        adapter_luid: u64,
        output_id: u64,
        raw_handle: isize,
        name: impl Into<String>,
        is_primary: bool,
    ) -> Self {
        Self {
            key: MonitorKey {
                adapter_luid,
                output_id,
            },
            handle: raw_handle,
            name: name.into(),
            is_primary,
            observation: None,
        }
    }

    pub fn from_name(raw_handle: isize, name: impl Into<String>, is_primary: bool) -> Self {
        let name = name.into();
        Self {
            key: MonitorKey::from_device_name(0, &name),
            handle: raw_handle,
            name,
            is_primary,
            observation: None,
        }
    }

    pub(crate) fn raw_handle(&self) -> isize {
        self.handle
    }

    /// Native Quartz display identity; absent on other platforms.
    pub fn macos_display_id(&self) -> Option<u32> {
        if cfg!(target_os = "macos") {
            u32::try_from(self.handle).ok()
        } else {
            None
        }
    }

    /// Logical desktop bounds and oriented pixel dimensions from the same native enumeration.
    pub fn desktop_geometry(&self) -> Option<MonitorDesktopGeometry> {
        match self.observation.as_ref()? {
            MonitorObservation::Frame(geometry) => Some(*geometry),
            #[cfg(target_os = "macos")]
            MonitorObservation::Quartz(display) => Some(MonitorDesktopGeometry {
                x: display.bounds.x,
                y: display.bounds.y,
                width: display.bounds.width,
                height: display.bounds.height,
                pixel_width: display.pixels.width,
                pixel_height: display.pixels.height,
            }),
        }
    }

    #[cfg(target_os = "macos")]
    pub fn macos_display(&self) -> Option<&snow_macos::display::DisplayInfo> {
        match &self.observation {
            Some(MonitorObservation::Quartz(display)) => Some(display),
            _ => None,
        }
    }

    #[cfg(target_os = "macos")]
    pub(crate) fn from_display(display: snow_macos::display::DisplayInfo) -> Self {
        let mut id = Self::from_parts(
            0,
            u64::from(display.id),
            display.id as isize,
            format!("display:{}", display.id),
            display.primary,
        );
        id.observation = Some(MonitorObservation::Quartz(display));
        id
    }

    /// A direct capture can describe its frame without a second live enumeration.
    pub fn with_desktop_geometry(mut self, bounds: MonitorDesktopGeometry) -> Self {
        self.observation = Some(MonitorObservation::Frame(bounds));
        self
    }

    pub fn name(&self) -> &str {
        &self.name
    }

    pub fn is_primary(&self) -> bool {
        self.is_primary
    }

    pub fn stable_id(&self) -> String {
        format!("{:016x}-{:016x}", self.key.adapter_luid, self.key.output_id)
    }

    pub(crate) fn key(&self) -> MonitorKey {
        self.key
    }
}

impl fmt::Display for MonitorId {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.name)
    }
}

pub fn enumerate_monitors() -> crate::error::CaptureResult<Vec<MonitorId>> {
    crate::system::CaptureSystem::builder()
        .build()?
        .enumerate_monitors()
}

pub fn primary_monitor() -> crate::error::CaptureResult<MonitorId> {
    crate::system::CaptureSystem::builder()
        .build()?
        .primary_monitor()
}

// Native handles, names and primary status are mutable observations of a display.
// Identity remains stable across reconfiguration and refreshed enumeration.
impl PartialEq for MonitorId {
    fn eq(&self, other: &Self) -> bool {
        self.key == other.key
    }
}
impl Eq for MonitorId {}
impl std::hash::Hash for MonitorId {
    fn hash<H: std::hash::Hasher>(&self, state: &mut H) {
        self.key.hash(state);
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn display_identity_excludes_mutable_enumeration_metadata() {
        let first = MonitorId::from_parts(1, 2, 3, "first", true);
        let refreshed = MonitorId::from_parts(1, 2, 4, "renamed", false);
        assert_eq!(first, refreshed);
        assert_eq!(first.stable_id(), refreshed.stable_id());
        assert_eq!(std::collections::HashSet::from([first, refreshed]).len(), 1);
        assert_ne!(
            MonitorId::from_parts(1, 2, 3, "same", false),
            MonitorId::from_parts(1, 3, 3, "same", false)
        );
    }
}
