//! CoreAudio device selection and AVAudioEngine input taps with a fixed buffer pool.
use crate::{
    MacError, MacResult,
    audio::{AudioCallbackSender, AudioSamples},
};
use block2::RcBlock;
use crossbeam_channel::Receiver;
use objc2::rc::Retained;
use objc2_av_foundation::{AVAuthorizationStatus, AVCaptureDevice, AVMediaTypeAudio};
use objc2_avf_audio::{AVAudioPCMBuffer, AVAudioTime};
use objc2_core_audio::*;
use objc2_core_foundation::{CFRetained, CFString};
use objc2_core_media::CMClock;
use objc2_foundation::{NSError, NSOSStatusErrorDomain};
use snow_media::time::{ClockDomain, MediaTime};
use std::{ffi::c_void, ptr::NonNull, sync::Mutex, time::Duration};

#[derive(Clone, Debug)]
pub struct InputDevice {
    pub id: u32,
    pub uid: String,
    pub name: String,
    pub is_default: bool,
}
fn address(selector: u32, scope: u32) -> AudioObjectPropertyAddress {
    AudioObjectPropertyAddress {
        mSelector: selector,
        mScope: scope,
        mElement: kAudioObjectPropertyElementMain,
    }
}
fn check_property_status(status: i32, selector: u32) -> MacResult<()> {
    if status == 0 {
        return Ok(());
    }
    Err(classify_microphone_error(MacError::Native {
        domain: unsafe { NSOSStatusErrorDomain }.to_string(),
        code: status as isize,
        message: format!("reading CoreAudio property {selector:#x} failed"),
    }))
}

fn property<T: Copy + Default>(id: u32, selector: u32) -> MacResult<T> {
    let mut result = T::default();
    let mut size = size_of::<T>() as u32;
    let mut addr = address(selector, kAudioObjectPropertyScopeGlobal);
    let status = unsafe {
        AudioObjectGetPropertyData(
            id,
            NonNull::from(&mut addr),
            0,
            std::ptr::null(),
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
    let pointer: *mut CFString = property(id, selector)?;
    let pointer = NonNull::new(pointer).ok_or(MacError::TargetUnavailable)?;
    // CoreAudio transfers a retained CFString for name/UID properties.
    Ok(unsafe { CFRetained::from_raw(pointer) }.to_string())
}
pub fn input_devices() -> MacResult<Vec<InputDevice>> {
    let default: u32 = property(
        kAudioObjectSystemObject as u32,
        kAudioHardwarePropertyDefaultInputDevice,
    )?;
    let mut addr = address(
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
    );
    let mut size = 0;
    let status = unsafe {
        AudioObjectGetPropertyDataSize(
            kAudioObjectSystemObject as u32,
            NonNull::from(&mut addr),
            0,
            std::ptr::null(),
            NonNull::from(&mut size),
        )
    };
    check_property_status(status, kAudioHardwarePropertyDevices)?;
    if size % 4 != 0 {
        return Err(MacError::TargetUnavailable);
    }
    let mut ids = vec![0u32; size as usize / 4];
    if ids.is_empty() {
        return Ok(vec![]);
    }
    let status = unsafe {
        AudioObjectGetPropertyData(
            kAudioObjectSystemObject as u32,
            NonNull::from(&mut addr),
            0,
            std::ptr::null(),
            NonNull::from(&mut size),
            NonNull::new(ids.as_mut_ptr().cast()).unwrap(),
        )
    };
    check_property_status(status, kAudioHardwarePropertyDevices)?;
    if size as usize > ids.len() * 4 || size % 4 != 0 {
        return Err(MacError::TargetUnavailable);
    }
    let mut devices = Vec::new();
    for &id in &ids[..size as usize / 4] {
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
            continue;
        }
        // Skip endpoints that disappeared during the scan. Other failures must reach
        // the caller so that permission errors cannot trigger an input substitution.
        match check_property_status(status, kAudioDevicePropertyStreams) {
            Ok(()) if size == 0 => continue,
            Ok(()) => {}
            Err(MacError::TargetUnavailable) => continue,
            Err(error) => return Err(error),
        }
        let uid = match string_property(id, kAudioDevicePropertyDeviceUID) {
            Ok(uid) => uid,
            Err(MacError::TargetUnavailable) => continue,
            Err(error) => return Err(error),
        };
        if uid.is_empty() {
            continue;
        }
        let name = string_property(id, kAudioObjectPropertyName)
            .ok()
            .filter(|name| !name.is_empty())
            .unwrap_or_else(|| uid.clone());
        devices.push(InputDevice {
            id,
            uid,
            name,
            is_default: id == default,
        });
    }
    Ok(devices)
}
pub fn microphone_authorized() -> bool {
    unsafe {
        AVCaptureDevice::authorizationStatusForMediaType(
            AVMediaTypeAudio.expect("AVMediaTypeAudio is available on macOS 15"),
        ) == AVAuthorizationStatus::Authorized
    }
}
/// Explicit asynchronous permission request. The host must provide microphone usage metadata.
pub fn request_microphone_access(completion: impl Fn(bool) + Send + 'static) {
    let block = RcBlock::new(move |granted: objc2::runtime::Bool| completion(granted.as_bool()));
    unsafe {
        AVCaptureDevice::requestAccessForMediaType_completionHandler(
            AVMediaTypeAudio.expect("AVMediaTypeAudio is available on macOS 15"),
            &block,
        );
    }
}

/// Called synchronously on the capture worker. Copy the UTF-8 message before
/// returning. The callback must remain valid for the process lifetime.
pub type MicrophoneDiagnosticCallback = extern "C" fn(*const u8, usize);
static DIAGNOSTICS: Mutex<Option<MicrophoneDiagnosticCallback>> = Mutex::new(None);

pub fn set_diagnostic_callback(callback: Option<MicrophoneDiagnosticCallback>) {
    *DIAGNOSTICS.lock().unwrap_or_else(|e| e.into_inner()) = callback;
}

fn report_native_error(error: &MacError) {
    let callback = *DIAGNOSTICS.lock().unwrap_or_else(|e| e.into_inner());
    let message = error.to_string();
    if let Some(callback) = callback {
        callback(message.as_ptr(), message.len());
    } else {
        eprintln!("{message}");
    }
}

#[repr(C)]
#[derive(Default)]
struct MicrophoneFormat {
    sample_rate: f64,
    channels: u32,
}

unsafe extern "C" {
    fn snow_microphone_create(
        device: u32,
        format: *mut MicrophoneFormat,
        error: *mut *mut NSError,
    ) -> *mut c_void;
    fn snow_microphone_start(
        capture: *mut c_void,
        tap: *const c_void,
        error: *mut *mut NSError,
    ) -> bool;
    fn snow_microphone_is_running(capture: *mut c_void, error: *mut *mut NSError) -> bool;
    fn snow_microphone_destroy(capture: *mut c_void, error: *mut *mut NSError);
}

// Owns the native engine and tracks its installed tap even if prepare/start
// fails. All throwing operations and cleanup stay inside the native boundary.
struct NativeCapture(NonNull<c_void>);

// Only known CoreAudio device failures allow retrying with another input. Preserve
// other domains (including Objective-C exceptions) and the original diagnostics.
fn classify_microphone_error(error: MacError) -> MacError {
    let MacError::Native { domain, code, .. } = &error else {
        return error;
    };
    if *domain != unsafe { NSOSStatusErrorDomain }.to_string() {
        return error;
    }
    let Ok(status) = i32::try_from(*code) else {
        return error;
    };
    if [
        kAudioHardwareBadDeviceError,
        kAudioHardwareBadObjectError,
        kAudioHardwareNotRunningError,
        kAudioHardwareNotReadyError,
    ]
    .contains(&status)
    {
        MacError::TargetUnavailable
    } else if [
        kAudioDevicePermissionsError,
        objc2_audio_toolbox::kAudioUnitErr_Unauthorized,
    ]
    .contains(&status)
    {
        MacError::MicrophonePermissionDenied
    } else {
        error
    }
}

fn native_result(error: *mut NSError) -> MacResult<()> {
    // SAFETY: the bridge transfers a retained NSError, or null on success.
    let Some(error) = (unsafe { Retained::from_raw(error) }) else {
        return Ok(());
    };
    let error = MacError::from_native(&error);
    report_native_error(&error);
    Err(classify_microphone_error(error))
}

impl NativeCapture {
    fn create(device: u32) -> MacResult<(Self, MicrophoneFormat)> {
        let mut format = MicrophoneFormat::default();
        let mut error = std::ptr::null_mut();
        let capture = unsafe { snow_microphone_create(device, &mut format, &mut error) };
        native_result(error)?;
        let capture = NonNull::new(capture).ok_or(MacError::TargetUnavailable)?;
        Ok((Self(capture), format))
    }

    fn start(&self, tap: *const c_void) -> MacResult<()> {
        let mut error = std::ptr::null_mut();
        unsafe { snow_microphone_start(self.0.as_ptr(), tap, &mut error) };
        native_result(error)
    }

    fn is_running(&self) -> bool {
        let mut error = std::ptr::null_mut();
        let running = unsafe { snow_microphone_is_running(self.0.as_ptr(), &mut error) };
        native_result(error).is_ok() && running
    }
}

impl Drop for NativeCapture {
    fn drop(&mut self) {
        let mut error = std::ptr::null_mut();
        unsafe { snow_microphone_destroy(self.0.as_ptr(), &mut error) };
        let _ = native_result(error);
    }
}

const TAP_BUFFER_COUNT: usize = 8;
const MAX_TAP_DURATION: Duration = Duration::from_millis(400);

pub struct MicrophoneStream {
    uid: String,
    capture: NativeCapture,
    samples: Receiver<(AudioSamples, bool)>,
}
// SAFETY: engine control has one owner; the callback communicates through bounded channels.
unsafe impl Send for MicrophoneStream {}
impl MicrophoneStream {
    pub fn start(uid: Option<&str>) -> MacResult<Self> {
        Self::start_cancelable(uid, &crate::CancellationToken::default())
    }
    pub fn start_cancelable(
        uid: Option<&str>,
        cancellation: &crate::CancellationToken,
    ) -> MacResult<Self> {
        if cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        if !microphone_authorized() {
            return Err(MacError::MicrophonePermissionDenied);
        }
        let device = input_devices()?
            .into_iter()
            .find(|d| uid.map_or(d.is_default, |uid| d.uid == uid))
            .ok_or(MacError::TargetUnavailable)?;
        if cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        let (capture, format) = NativeCapture::create(device.id)?;
        let (sender, samples) = AudioCallbackSender::bounded(TAP_BUFFER_COUNT);
        let tap = input_tap(format, sender)?;
        let result = Self {
            uid: device.uid,
            capture,
            samples,
        };
        if cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        result.capture.start(RcBlock::as_ptr(&tap).cast())?;
        if cancellation.is_canceled() {
            return Err(MacError::Canceled);
        }
        Ok(result)
    }
    pub fn device_uid(&self) -> &str {
        &self.uid
    }
    pub fn is_running(&self) -> bool {
        self.capture.is_running()
    }
    /// Number of callback buffers already waiting for the capture worker.
    pub fn pending_samples(&self) -> usize {
        self.samples.len()
    }

    /// Read queued PCM before classifying an inactive input at the stop deadline.
    pub fn final_samples(&self) -> MacResult<AudioSamples> {
        final_microphone_read(|| self.next_samples(Duration::ZERO), || self.is_running())
    }

    pub fn next_samples(&self, timeout: Duration) -> MacResult<AudioSamples> {
        let (mut result, discontinuity) =
            self.samples.recv_timeout(timeout).map_err(|e| match e {
                crossbeam_channel::RecvTimeoutError::Timeout => MacError::Timeout,
                crossbeam_channel::RecvTimeoutError::Disconnected => MacError::TargetUnavailable,
            })?;
        result.discontinuity = discontinuity;
        Ok(result)
    }
}

fn final_microphone_read<T>(
    read: impl FnOnce() -> MacResult<T>,
    running: impl FnOnce() -> bool,
) -> MacResult<T> {
    match read() {
        Err(MacError::Timeout) if !running() => Err(MacError::TargetUnavailable),
        result => result,
    }
}

type InputTap = dyn Fn(NonNull<AVAudioPCMBuffer>, NonNull<AVAudioTime>);

fn input_tap(
    format: MicrophoneFormat,
    sender: AudioCallbackSender<AudioSamples>,
) -> MacResult<RcBlock<InputTap>> {
    let channels = format.channels as usize;
    let rate = format.sample_rate;
    // AVAudioEngine may batch 100–400 ms even when the tap requested 1024 frames.
    // Preallocate for the device rate so a 96 kHz or 192 kHz tap fits without
    // allocating on the audio thread.
    let max_frames = ((rate * MAX_TAP_DURATION.as_secs_f64()).ceil() as usize).max(8192);
    let capacity = max_frames
        .checked_mul(channels)
        .ok_or_else(|| MacError::InvalidConfig("microphone tap buffer size overflow".into()))?;
    let (recycle, available) = crossbeam_channel::bounded(TAP_BUFFER_COUNT);
    for _ in 0..TAP_BUFFER_COUNT {
        let mut data = Vec::<f32>::new();
        data.try_reserve_exact(capacity)
            .map_err(|e| MacError::InvalidConfig(format!("microphone tap buffer: {e}")))?;
        let _ = recycle.try_send(data);
    }
    Ok(RcBlock::new(
        move |buffer: NonNull<AVAudioPCMBuffer>, when: NonNull<AVAudioTime>| unsafe {
            let buffer = buffer.as_ref();
            let when = when.as_ref();
            let frames = buffer.frameLength() as usize;
            let ptr = buffer.floatChannelData();
            if ptr.is_null()
                || frames > max_frames
                || !when.isHostTimeValid()
                || buffer.format().channelCount() as usize != channels
                || buffer.format().sampleRate() != rate
            {
                sender.mark_dropped();
                return;
            }
            let Ok(mut data) = available.try_recv() else {
                sender.mark_dropped();
                return;
            };
            let stride = buffer.stride();
            data.clear();
            for frame in 0..frames {
                for channel in 0..channels {
                    data.push(*(*ptr.add(channel)).as_ptr().add(frame * stride));
                }
            }
            let time = CMClock::make_host_time_from_system_units(when.hostTime());
            let sample = AudioSamples {
                data,
                channels: channels as u16,
                sample_rate: rate as u32,
                timestamp: MediaTime {
                    value: time.value,
                    timescale: time.timescale as u32,
                    domain: ClockDomain::MacHostTime,
                    epoch: time.epoch,
                },
                discontinuity: false,
                recycle: Some(recycle.clone()),
            };
            sender.send(sample);
        },
    ))
}

#[cfg(test)]
mod tests {
    #[test]
    fn final_read_returns_queued_pcm_before_reporting_a_stopped_input() {
        use super::*;
        assert_eq!(
            final_microphone_read(|| Ok(42), || panic!("queued input")).unwrap(),
            42
        );
        assert!(matches!(
            final_microphone_read::<()>(|| Err(MacError::Timeout), || true),
            Err(MacError::Timeout)
        ));
        assert!(matches!(
            final_microphone_read::<()>(|| Err(MacError::Timeout), || false),
            Err(MacError::TargetUnavailable)
        ));
    }

    #[test]
    fn high_rate_microphone_tap_accepts_native_blocks_and_preserves_both_channels() {
        use super::*;
        use objc2::AnyThread;
        use objc2_avf_audio::AVAudioFormat;

        for (rate, frames) in [(96_000, 9_600), (192_000, 76_800)] {
            let (sender, receiver) = AudioCallbackSender::bounded(TAP_BUFFER_COUNT);
            let tap = input_tap(
                MicrophoneFormat {
                    sample_rate: f64::from(rate),
                    channels: 2,
                },
                sender,
            )
            .unwrap();
            unsafe {
                let format = AVAudioFormat::initStandardFormatWithSampleRate_channels(
                    AVAudioFormat::alloc(),
                    f64::from(rate),
                    2,
                )
                .unwrap();
                let buffer = AVAudioPCMBuffer::initWithPCMFormat_frameCapacity(
                    AVAudioPCMBuffer::alloc(),
                    &format,
                    frames,
                )
                .unwrap();
                buffer.setFrameLength(frames);
                let planes = buffer.floatChannelData();
                for i in 0..frames as usize {
                    *(*planes).as_ptr().add(i) = i as f32;
                    *(*planes.add(1)).as_ptr().add(i) = -(i as f32);
                }
                let when = AVAudioTime::timeWithHostTime(1);
                tap.call((NonNull::from(&*buffer), NonNull::from(&*when)));
            }
            let (samples, discontinuity) = receiver.try_recv().unwrap();
            assert!(!discontinuity);
            assert_eq!(samples.data.len(), frames as usize * 2);
            for (i, frame) in samples.data.chunks_exact(2).enumerate() {
                assert_eq!(frame, [i as f32, -(i as f32)]);
            }
        }
    }

    #[test]
    fn microphone_startup_classifies_only_known_core_audio_errors() {
        use super::*;
        let native = |status: i32| MacError::Native {
            domain: unsafe { NSOSStatusErrorDomain }.to_string(),
            code: status as isize,
            message: "selecting input device failed".into(),
        };
        for status in [
            kAudioHardwareBadDeviceError,
            kAudioHardwareBadObjectError,
            kAudioHardwareNotRunningError,
            kAudioHardwareNotReadyError,
        ] {
            assert!(matches!(
                classify_microphone_error(native(status)),
                MacError::TargetUnavailable
            ));
        }
        for status in [
            kAudioDevicePermissionsError,
            objc2_audio_toolbox::kAudioUnitErr_Unauthorized,
        ] {
            assert!(matches!(
                classify_microphone_error(native(status)),
                MacError::MicrophonePermissionDenied
            ));
            assert!(matches!(
                check_property_status(status, kAudioDevicePropertyDeviceUID),
                Err(MacError::MicrophonePermissionDenied)
            ));
        }
        assert!(matches!(
            classify_microphone_error(native(kAudioHardwareUnspecifiedError)),
            MacError::Native { .. }
        ));
        let exception = MacError::Native {
            domain: "snow.microphone.exception".into(),
            code: kAudioHardwareBadDeviceError as isize,
            message: "exception".into(),
        };
        assert!(matches!(
            classify_microphone_error(exception),
            MacError::Native { .. }
        ));
    }

    #[test]
    fn microphone_native_reason_reaches_diagnostics_and_error() {
        use objc2::rc::Retained;
        use objc2_foundation::{NSDictionary, NSError, NSLocalizedDescriptionKey, NSString};
        static MESSAGES: std::sync::Mutex<Vec<String>> = std::sync::Mutex::new(Vec::new());
        extern "C" fn receive(bytes: *const u8, length: usize) {
            let message = unsafe { std::slice::from_raw_parts(bytes, length) };
            MESSAGES
                .lock()
                .unwrap()
                .push(String::from_utf8_lossy(message).into_owned());
            // The diagnostic callback runs outside the registration lock.
            super::set_diagnostic_callback(None);
        }
        let reason =
            NSString::from_str("microphone install-tap: hardware format — 音频; device=123");
        let reason_object: &objc2::runtime::AnyObject = &reason;
        let info =
            NSDictionary::from_slices(&[unsafe { NSLocalizedDescriptionKey }], &[reason_object]);
        let error = unsafe {
            NSError::errorWithDomain_code_userInfo(
                &NSString::from_str("com.apple.coreaudio.avfaudio"),
                0,
                Some(&info),
            )
        };
        super::set_diagnostic_callback(Some(receive));
        let result = super::native_result(Retained::into_raw(error));
        let message = result.unwrap_err().to_string();
        assert!(message.contains("com.apple.coreaudio.avfaudio"));
        assert!(message.contains("install-tap: hardware format — 音频; device=123"));
        assert_eq!(*MESSAGES.lock().unwrap(), [message]);
    }

    #[test]
    fn canceled_microphone_start_never_checks_permission_or_opens_a_device() {
        let cancellation = crate::CancellationToken::default();
        cancellation.cancel();
        assert!(matches!(
            super::MicrophoneStream::start_cancelable(None, &cancellation),
            Err(crate::MacError::Canceled)
        ));
    }
}
