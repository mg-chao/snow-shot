//! CoreAudio discovery is best-effort. Opening a microphone is a strict
//! lookup of just that input and must preserve its permission errors.
use super::classify_microphone_error;
use crate::{MacError, MacResult};
use objc2_core_audio::*;
use objc2_core_foundation::{CFRetained, CFString};
use objc2_foundation::NSOSStatusErrorDomain;
use std::ptr::NonNull;

#[derive(Clone, Debug)]
pub struct InputDevice {
    pub uid: String,
    pub name: String,
    pub is_default: bool,
}

pub(super) struct InputTarget {
    pub id: u32,
    pub uid: String,
    follows_default: bool,
}

trait Hardware {
    fn device_ids(&self) -> MacResult<Vec<u32>>;
    fn default_input(&self) -> MacResult<u32>;
    fn translate_uid(&self, uid: &str) -> MacResult<u32>;
    fn alive(&self, id: u32) -> MacResult<bool>;
    fn input_uid(&self, id: u32) -> MacResult<String>;
    fn name(&self, id: u32) -> MacResult<String>;
}

fn active_input(hardware: &impl Hardware, id: u32) -> MacResult<String> {
    if id == kAudioObjectUnknown || !hardware.alive(id)? {
        return Err(MacError::TargetUnavailable);
    }
    let uid = hardware.input_uid(id)?;
    if uid.is_empty() {
        return Err(MacError::TargetUnavailable);
    }
    Ok(uid)
}

pub fn input_devices() -> MacResult<Vec<InputDevice>> {
    enumerate(&CoreAudio)
}

fn enumerate(hardware: &impl Hardware) -> MacResult<Vec<InputDevice>> {
    let default = hardware.default_input().ok();
    let mut devices = Vec::new();
    let mut failure = None;
    for id in hardware.device_ids()? {
        let uid = match active_input(hardware, id) {
            Ok(uid) => uid,
            Err(MacError::TargetUnavailable) => continue,
            Err(error) => {
                failure.get_or_insert(error);
                continue;
            }
        };
        let name = hardware
            .name(id)
            .ok()
            .filter(|name| !name.is_empty())
            .unwrap_or_else(|| uid.clone());
        devices.push(InputDevice {
            uid,
            name,
            is_default: Some(id) == default,
        });
    }
    // Preserve the last good list in the UI if no input could be read.
    if devices.is_empty()
        && let Some(error) = failure
    {
        return Err(error);
    }
    Ok(devices)
}

impl InputTarget {
    pub fn resolve(uid: Option<&str>) -> MacResult<Self> {
        Self::lookup(&CoreAudio, uid)
    }

    fn lookup(hardware: &impl Hardware, requested: Option<&str>) -> MacResult<Self> {
        let id = match requested {
            Some(uid) => hardware.translate_uid(uid)?,
            None => hardware.default_input()?,
        };
        let uid = active_input(hardware, id)?;
        // The endpoint might have been replaced between translation and validation.
        if requested.is_some_and(|requested| requested != uid) {
            return Err(MacError::TargetUnavailable);
        }
        Ok(Self {
            id,
            uid,
            follows_default: requested.is_none(),
        })
    }

    pub fn is_current(&self) -> MacResult<bool> {
        self.check(&CoreAudio)
    }

    fn check(&self, hardware: &impl Hardware) -> MacResult<bool> {
        if self.follows_default && hardware.default_input()? != self.id {
            return Ok(false);
        }
        match hardware.alive(self.id) {
            Err(MacError::TargetUnavailable) => Ok(false),
            result => result,
        }
    }
}

const SYSTEM: u32 = kAudioObjectSystemObject as u32;
struct CoreAudio;

impl Hardware for CoreAudio {
    fn default_input(&self) -> MacResult<u32> {
        property(SYSTEM, kAudioHardwarePropertyDefaultInputDevice, None)
    }

    fn translate_uid(&self, uid: &str) -> MacResult<u32> {
        let uid = CFString::from_str(uid);
        property(
            SYSTEM,
            kAudioHardwarePropertyTranslateUIDToDevice,
            Some(&uid),
        )
    }

    fn alive(&self, id: u32) -> MacResult<bool> {
        Ok(property::<u32>(id, kAudioDevicePropertyDeviceIsAlive, None)? != 0)
    }

    fn name(&self, id: u32) -> MacResult<String> {
        string_property(id, kAudioObjectPropertyName)
    }

    fn device_ids(&self) -> MacResult<Vec<u32>> {
        let mut addr = address(
            kAudioHardwarePropertyDevices,
            kAudioObjectPropertyScopeGlobal,
        );
        let mut size = 0;
        let status = unsafe {
            AudioObjectGetPropertyDataSize(
                SYSTEM,
                NonNull::from(&mut addr),
                0,
                std::ptr::null(),
                NonNull::from(&mut size),
            )
        };
        check_property_status(status, kAudioHardwarePropertyDevices)?;
        if !(size as usize).is_multiple_of(size_of::<u32>()) {
            return Err(MacError::TargetUnavailable);
        }
        let mut ids = vec![0u32; size as usize / size_of::<u32>()];
        if ids.is_empty() {
            return Ok(vec![]);
        }
        let status = unsafe {
            AudioObjectGetPropertyData(
                SYSTEM,
                NonNull::from(&mut addr),
                0,
                std::ptr::null(),
                NonNull::from(&mut size),
                NonNull::new(ids.as_mut_ptr().cast()).unwrap(),
            )
        };
        check_property_status(status, kAudioHardwarePropertyDevices)?;
        if size as usize > size_of_val(ids.as_slice())
            || !(size as usize).is_multiple_of(size_of::<u32>())
        {
            return Err(MacError::TargetUnavailable);
        }
        ids.truncate(size as usize / size_of::<u32>());
        Ok(ids)
    }

    fn input_uid(&self, id: u32) -> MacResult<String> {
        let mut addr = address(kAudioDevicePropertyStreams, kAudioObjectPropertyScopeInput);
        let mut size = 0;
        let status = unsafe {
            AudioObjectGetPropertyDataSize(
                id,
                NonNull::from(&mut addr),
                0,
                std::ptr::null(),
                NonNull::from(&mut size),
            )
        };
        if status == kAudioHardwareUnknownPropertyError {
            return Err(MacError::TargetUnavailable);
        }
        check_property_status(status, kAudioDevicePropertyStreams)?;
        if size == 0 {
            return Err(MacError::TargetUnavailable);
        }
        string_property(id, kAudioDevicePropertyDeviceUID)
    }
}

fn address(selector: u32, scope: u32) -> AudioObjectPropertyAddress {
    AudioObjectPropertyAddress {
        mSelector: selector,
        mScope: scope,
        mElement: kAudioObjectPropertyElementMain,
    }
}
pub(super) fn check_property_status(status: i32, selector: u32) -> MacResult<()> {
    if status == 0 {
        return Ok(());
    }
    Err(classify_microphone_error(MacError::Native {
        domain: unsafe { NSOSStatusErrorDomain }.to_string(),
        code: status as isize,
        message: format!("reading CoreAudio property {selector:#x} failed"),
    }))
}

fn property<T: Copy + Default>(
    id: u32,
    selector: u32,
    qualifier: Option<&CFString>,
) -> MacResult<T> {
    let mut result = T::default();
    let mut size = size_of::<T>() as u32;
    let mut addr = address(selector, kAudioObjectPropertyScopeGlobal);
    // A UID qualifier is the address of a CFStringRef. The borrowed CFString
    // and this pointer both remain live for the synchronous property read.
    let uid = qualifier.map(std::ptr::from_ref);
    let (qualifier_size, qualifier_ptr) = match uid.as_ref() {
        Some(pointer) => (
            size_of::<*const CFString>() as u32,
            std::ptr::from_ref(pointer).cast(),
        ),
        None => (0, std::ptr::null()),
    };
    let status = unsafe {
        AudioObjectGetPropertyData(
            id,
            NonNull::from(&mut addr),
            qualifier_size,
            qualifier_ptr,
            NonNull::from(&mut size),
            NonNull::from(&mut result).cast(),
        )
    };
    check_property_status(status, selector)?;
    if size != size_of::<T>() as u32 {
        return Err(MacError::TargetUnavailable);
    }
    Ok(result)
}
fn string_property(id: u32, selector: u32) -> MacResult<String> {
    let pointer: *mut CFString = property(id, selector, None)?;
    let pointer = NonNull::new(pointer).ok_or(MacError::TargetUnavailable)?;
    // CoreAudio transfers a retained CFString for name/UID properties.
    Ok(unsafe { CFRetained::from_raw(pointer) }.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::Cell;

    struct Fixture {
        default: u32,
        alive: bool,
        scans: Cell<usize>,
        uid_reads: Cell<usize>,
        default_reads: Cell<usize>,
    }

    impl Fixture {
        fn new() -> Self {
            Self {
                default: 11,
                alive: true,
                scans: Cell::new(0),
                uid_reads: Cell::new(0),
                default_reads: Cell::new(0),
            }
        }
    }

    impl Hardware for Fixture {
        fn device_ids(&self) -> MacResult<Vec<u32>> {
            self.scans.set(self.scans.get() + 1);
            Ok(vec![11, 22, 33, 44])
        }
        fn default_input(&self) -> MacResult<u32> {
            self.default_reads.set(self.default_reads.get() + 1);
            Ok(self.default)
        }
        fn translate_uid(&self, uid: &str) -> MacResult<u32> {
            Ok(match uid {
                " USB Ω " | "stale" => 11,
                "denied" => 22,
                "disconnected" => 33,
                _ => kAudioObjectUnknown,
            })
        }
        fn alive(&self, id: u32) -> MacResult<bool> {
            Ok(id != 33 && (id != 11 || self.alive))
        }
        fn input_uid(&self, id: u32) -> MacResult<String> {
            self.uid_reads.set(self.uid_reads.get() + 1);
            match id {
                11 => Ok(" USB Ω ".into()),
                22 => Err(MacError::MicrophonePermissionDenied),
                44 => Err(MacError::Native {
                    domain: "test".into(),
                    code: 1,
                    message: "driver failed".into(),
                }),
                _ => panic!("inactive device must not be queried"),
            }
        }
        fn name(&self, id: u32) -> MacResult<String> {
            assert_eq!(id, 11);
            Ok("Working input".into())
        }
    }

    #[test]
    fn discovery_isolates_failed_endpoints_but_open_preserves_denial() {
        let mut hardware = Fixture::new();
        let inputs = enumerate(&hardware).unwrap();
        assert_eq!(inputs.len(), 1);
        assert_eq!(inputs[0].uid, " USB Ω ");
        assert!(inputs[0].is_default);
        assert!(matches!(
            InputTarget::lookup(&hardware, Some("denied")),
            Err(MacError::MicrophonePermissionDenied)
        ));
        for uid in ["disconnected", "missing", "stale", "USB Ω"] {
            assert!(matches!(
                InputTarget::lookup(&hardware, Some(uid)),
                Err(MacError::TargetUnavailable)
            ));
        }
        assert_eq!(hardware.scans.get(), 1);
        hardware.alive = false;
        assert!(matches!(
            enumerate(&hardware),
            Err(MacError::MicrophonePermissionDenied)
        ));
    }

    #[test]
    fn only_default_follows_changes_and_health_checks_do_not_enumerate_or_read_uids() {
        let mut hardware = Fixture::new();
        let pinned = InputTarget::lookup(&hardware, Some(" USB Ω ")).unwrap();
        assert!(pinned.check(&hardware).unwrap());
        assert_eq!(hardware.default_reads.get(), 0);
        let default = InputTarget::lookup(&hardware, None).unwrap();
        assert!(default.check(&hardware).unwrap());
        hardware.default = 22;
        assert!(!default.check(&hardware).unwrap());
        assert!(pinned.check(&hardware).unwrap());
        hardware.alive = false;
        assert!(!pinned.check(&hardware).unwrap());
        assert_eq!(hardware.scans.get(), 0);
        assert_eq!(hardware.uid_reads.get(), 2);
    }
}
