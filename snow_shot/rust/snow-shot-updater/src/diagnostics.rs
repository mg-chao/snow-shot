use std::ffi::OsStr;
#[cfg(not(all(windows, feature = "crash-diagnostics")))]
use std::io::Write;

#[cfg(all(windows, feature = "crash-diagnostics"))]
mod native {
    use std::ffi::{CString, c_char};
    use std::sync::mpsc::{self, RecvTimeoutError};
    use std::thread;
    use std::time::Duration;

    const REGISTRATION_GRACE_PERIOD: Duration = Duration::from_secs(1);

    unsafe extern "C" {
        fn snow_diag_prepare_updater(
            session: *const c_char,
            version: *const c_char,
            product: *const c_char,
            phase: *const c_char,
        ) -> i32;
        fn snow_diag_connect_updater(pipe: *const c_char) -> i32;
    }

    pub fn initialize(session: &str, phase: &str) {
        let session = CString::new(session).expect("session is a hex identifier");
        let phase = CString::new(phase).expect("phase is a static identifier");
        let product = if cfg!(feature = "mini") {
            c"Snow Shot Mini"
        } else {
            c"Snow Shot"
        };
        let version = CString::new(env!("CARGO_PKG_VERSION")).expect("package version has no NUL");
        let prepared = unsafe {
            snow_diag_prepare_updater(
                session.as_ptr(),
                version.as_ptr(),
                product.as_ptr(),
                phase.as_ptr(),
            ) != 0
        };
        let registration = if prepared { connect() } else { Ok(false) };
        let status = match registration {
            Ok(true) => "registered",
            Err(RecvTimeoutError::Timeout) => "registration timed out",
            _ => "registration failed",
        };
        eprintln!("snow.diagnostics: crash capture {status}");
    }

    fn connect() -> Result<bool, RecvTimeoutError> {
        let Some(pipe) = std::env::var("SNOW_SHOT_CRASHPAD_PIPE")
            .ok()
            .filter(|pipe| pipe.starts_with(r"\\.\pipe\"))
            .and_then(|pipe| CString::new(pipe).ok())
        else {
            return Ok(false);
        };
        let (send, receive) = mpsc::channel();
        // Let a responsive collector attach before the earliest crashes. The updater can
        // serve IPC or exit while a stalled connection is still waiting on the OS.
        if thread::Builder::new()
            .spawn(move || {
                let registered = unsafe { snow_diag_connect_updater(pipe.as_ptr()) } != 0;
                let _ = send.send(registered);
            })
            .is_err()
        {
            return Ok(false);
        }
        receive.recv_timeout(REGISTRATION_GRACE_PERIOD)
    }

    #[cfg(panic = "abort")]
    pub extern "C" fn abort_with_dump(location: *const u8, length: usize) {
        unsafe extern "C" {
            fn snow_diag_panic(location: *const u8, length: usize);
        }
        // The Rust hook lends this buffer for the synchronous native callback.
        unsafe { snow_diag_panic(location, length) };
    }
}

pub fn initialize(mode: Option<&OsStr>) -> bool {
    // The app supervises these invocations. The elevated installer and its worker have
    // separate ownership and must not register with a collector from the caller's environment.
    let phase = match mode.and_then(OsStr::to_str) {
        Some("--service") => "service",
        Some("--transaction-state") => "transaction_state",
        Some("--launch") => "launch",
        Some("--broker") => "broker",
        _ => return false,
    };
    let session = std::env::var("SNOW_SHOT_DIAGNOSTICS_SESSION").unwrap_or_default();
    let managed = session.len() == 32 && session.bytes().all(|byte| byte.is_ascii_hexdigit());
    #[cfg(all(windows, feature = "crash-diagnostics"))]
    if managed {
        native::initialize(&session, phase);
    }
    #[cfg(not(all(windows, feature = "crash-diagnostics")))]
    let _ = phase;

    // A development build can unwind through a task boundary and report a recoverable error.
    #[cfg(all(windows, feature = "crash-diagnostics", panic = "abort"))]
    let callback: snow_diagnostics::PanicCallback = if managed {
        native::abort_with_dump
    } else {
        report_panic
    };
    #[cfg(not(all(windows, feature = "crash-diagnostics", panic = "abort")))]
    let callback = report_panic;
    snow_diagnostics::install_panic_hook(callback);
    managed
}

#[cfg(all(windows, feature = "crash-diagnostics"))]
extern "C" fn report_panic(location: *const u8, length: usize) {
    unsafe extern "C" {
        fn snow_diag_report_updater_panic(location: *const u8, length: usize);
    }
    unsafe { snow_diag_report_updater_panic(location, length) };
}

#[cfg(not(all(windows, feature = "crash-diagnostics")))]
extern "C" fn report_panic(location: *const u8, length: usize) {
    // The hook excludes the panic payload and supplies a bounded basename and line/column.
    let location = unsafe { std::slice::from_raw_parts(location, length) };
    let mut stderr = std::io::stderr().lock();
    let _ = stderr.write_all(b"updater.runtime_panic ");
    let _ = stderr.write_all(location.strip_prefix(b"rust.panic ").unwrap_or(location));
    let _ = stderr.write_all(b"\n");
}
