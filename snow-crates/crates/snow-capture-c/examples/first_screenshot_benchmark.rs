//! First usable Windows screenshot in a fresh process. The driver supplies
//! a stationary, borderless four-color fixture and aggregates process trials.

#[cfg(windows)]
mod windows_benchmark {
    use std::ffi::CStr;
    use std::mem::{MaybeUninit, size_of, transmute};
    use std::ptr;
    use std::time::{Duration, Instant};

    use anyhow::{Context, Result, bail, ensure};
    use snow_capture::backend::CaptureBackendKind;
    use snow_capture::color_effect::ScreenColorQuery;
    use snow_capture::exclusions::SnowCaptureExclusions;
    use snow_capture::frame::{CapturePixelFormat, Frame};
    use snow_capture::{
        CaptureOptions, CaptureRegion, CaptureSession, CaptureSystem, CaptureTarget,
        CaptureWorkload, ScreenshotBackendPreference, WindowId,
    };
    use snow_capture_c::*;
    use windows::Win32::System::ProcessStatus::{
        K32GetProcessMemoryInfo, PROCESS_MEMORY_COUNTERS, PROCESS_MEMORY_COUNTERS_EX,
    };
    use windows::Win32::System::Threading::GetCurrentProcess;

    const BGRA8: u8 = 1;
    const RESTORE_ORIGINAL_COLORS: u32 = 1 << 1;
    const DISPLAY_AUTO: u8 = 5;
    const MIB: f64 = 1024.0 * 1024.0;
    const FIXTURE_COLORS: [[u8; 3]; 4] =
        [[211, 37, 64], [38, 155, 87], [40, 91, 212], [215, 173, 56]];

    struct Fixture {
        handle: isize,
        x: i32,
        y: i32,
        width: u32,
        height: u32,
        primary_size: Option<(u32, u32)>,
    }

    // This is the public C header layout. The Rust ABI type's configuration
    // fields are private so the example can construct it only as a C caller.
    #[repr(C)]
    struct DesktopConfig {
        capture_retry_count: usize,
        wgc_update_mode: u8,
        capture_backend: u8,
        pixel_format: u8,
        reserved: [u8; 29],
        exclusions: SnowCaptureExclusions,
    }

    struct Desktop(*mut SnowCaptureDesktopSessionImpl);
    struct Layout(*mut SnowCaptureDesktopLayoutImpl);
    struct Screenshot(*mut SnowCaptureScreenshotResultImpl);

    impl Drop for Desktop {
        fn drop(&mut self) {
            unsafe { snow_capture_desktop_session_destroy(self.0) };
        }
    }

    impl Drop for Layout {
        fn drop(&mut self) {
            unsafe { snow_capture_desktop_layout_destroy(self.0) };
        }
    }

    impl Drop for Screenshot {
        fn drop(&mut self) {
            unsafe { snow_capture_screenshot_result_destroy(self.0) };
        }
    }

    fn failed_ffi() -> String {
        unsafe { CStr::from_ptr(snow_capture_last_error_message()) }
            .to_string_lossy()
            .into_owned()
    }

    fn elapsed_ms(start: Instant) -> f64 {
        start.elapsed().as_secs_f64() * 1000.0
    }

    fn memory() -> Result<PROCESS_MEMORY_COUNTERS_EX> {
        let mut out = PROCESS_MEMORY_COUNTERS_EX::default();
        unsafe {
            K32GetProcessMemoryInfo(
                GetCurrentProcess(),
                (&mut out as *mut PROCESS_MEMORY_COUNTERS_EX).cast::<PROCESS_MEMORY_COUNTERS>(),
                size_of::<PROCESS_MEMORY_COUNTERS_EX>() as u32,
            )
        }
        .ok()?;
        Ok(out)
    }

    struct Raster<'a> {
        bytes: &'a [u8],
        stride: usize,
        width: u32,
        height: u32,
    }

    impl Raster<'_> {
        fn check_dimensions(&self) -> Result<()> {
            ensure!(
                self.width > 0
                    && self.height > 0
                    && self.stride >= self.width as usize * 4
                    && self.bytes.len() >= self.stride * self.height as usize,
                "invalid screenshot raster"
            );
            Ok(())
        }

        fn check_fixture(&self, origin_x: i32, origin_y: i32, fixture: &Fixture) -> Result<()> {
            self.check_dimensions()?;
            for (i, expected) in FIXTURE_COLORS.iter().enumerate() {
                let x = origin_x + (i % 2 * 2 + 1) as i32 * fixture.width as i32 / 4;
                let y = origin_y + (i / 2 * 2 + 1) as i32 * fixture.height as i32 / 4;
                ensure!(
                    x >= 0 && y >= 0 && x < self.width as i32 && y < self.height as i32,
                    "fixture sample outside raster at {x},{y}"
                );
                let offset = y as usize * self.stride + x as usize * 4;
                let pixel = &self.bytes[offset..offset + 4];
                ensure!(
                    pixel[3] == 255
                        && pixel[0].abs_diff(expected[2]) <= 5
                        && pixel[1].abs_diff(expected[1]) <= 5
                        && pixel[2].abs_diff(expected[0]) <= 5,
                    "fixture sample {i} at {x},{y} is {pixel:?}; expected RGB {expected:?}"
                );
            }
            Ok(())
        }
    }

    fn capture_desktop(
        session: &Desktop,
        fixture: &Fixture,
        restore: bool,
    ) -> Result<(Screenshot, u8)> {
        let layout = Layout(snow_capture_desktop_session_layout_snapshot(session.0, 0));
        ensure!(!layout.0.is_null(), "{}", failed_ffi());
        let request = SnowCaptureScreenshotRequest {
            version: SCREENSHOT_REQUEST_VERSION,
            struct_size: size_of::<SnowCaptureScreenshotRequest>() as u32,
            flags: if restore { RESTORE_ORIGINAL_COLORS } else { 0 },
            reserved0: 0,
            focused_window: 0,
            cancellation_token: ptr::null(),
            reserved: [0; 32],
        };
        let screenshot = Screenshot(unsafe {
            snow_capture_desktop_session_capture_with_layout(session.0, &request, layout.0)
        });
        ensure!(!screenshot.0.is_null(), "{}", failed_ffi());
        let count = unsafe { snow_capture_screenshot_result_display_count(screenshot.0) };
        let mut primary = None;
        for i in 0..count {
            let mut out = MaybeUninit::<SnowCaptureFrameInfo>::uninit();
            let ok = unsafe {
                snow_capture_screenshot_result_display_info(screenshot.0, i, out.as_mut_ptr())
            };
            ensure!(ok != 0, "{}", failed_ffi());
            let info = unsafe { out.assume_init() };
            ensure!(
                !info.rgba_bytes.is_null() && info.pixel_format == BGRA8,
                "invalid frame format"
            );
            let raster = Raster {
                bytes: unsafe { std::slice::from_raw_parts(info.rgba_bytes, info.rgba_len) },
                stride: info.stride_bytes as usize,
                width: info.width,
                height: info.height,
            };
            raster.check_dimensions()?;
            if info.is_primary != 0 {
                if let Some(expected) = fixture.primary_size {
                    let dimensions = (info.width, info.height);
                    ensure!(
                        dimensions == expected,
                        "invalid screenshot primary size {dimensions:?}, expected {expected:?}"
                    );
                }
                raster.check_fixture(fixture.x - info.x, fixture.y - info.y, fixture)?;
                primary = Some(info.backend_kind);
            }
        }
        Ok((screenshot, primary.context("missing primary display")?))
    }

    enum Session {
        Desktop(Desktop),
        Target(Box<CaptureSession>),
    }

    // Retain ownership through the in-frame peak memory sample.
    struct Shot {
        _desktop: Option<Screenshot>,
        _frame: Option<Frame>,
    }

    impl Session {
        fn open(target: &str, backend: &str, fixture: &Fixture) -> Result<Self> {
            let (kind, code) = match backend {
                "auto" => (
                    CaptureBackendKind::Auto,
                    if target == "window" { 0 } else { DISPLAY_AUTO },
                ),
                "dxgi" => (CaptureBackendKind::DxgiDuplication, 1),
                "wgc" => (CaptureBackendKind::WindowsGraphicsCapture, 2),
                "gdi" => (CaptureBackendKind::Gdi, 3),
                _ => bail!("unknown backend {backend}"),
            };
            if target == "desktop" {
                let config = DesktopConfig {
                    capture_retry_count: 1,
                    wgc_update_mode: 0,
                    capture_backend: code,
                    pixel_format: BGRA8,
                    reserved: [0; 29],
                    exclusions: SnowCaptureExclusions::default(),
                };
                // Both structures match the published desktop configuration ABI.
                let config: SnowCaptureDesktopSessionConfig = unsafe { transmute(config) };
                let session = Desktop(snow_capture_desktop_session_create(&config));
                ensure!(!session.0.is_null(), "{}", failed_ffi());
                return Ok(Self::Desktop(session));
            }
            let target = match target {
                "monitor" => CaptureTarget::PrimaryMonitor,
                "window" => CaptureTarget::Window(WindowId::from_windows_handle(fixture.handle)),
                "region" => CaptureTarget::Region(CaptureRegion::new(
                    fixture.x + 114,
                    fixture.y + 66,
                    fixture.width - 228,
                    fixture.height - 132,
                )?),
                _ => bail!("unknown target {target}"),
            };
            let preference = if code == DISPLAY_AUTO {
                ScreenshotBackendPreference::DisplayAuto
            } else {
                ScreenshotBackendPreference::Backend(kind)
            };
            let system = CaptureSystem::for_screenshots(preference)?;
            let options = CaptureOptions {
                workload: CaptureWorkload::Snapshot,
                output_pixel_format: CapturePixelFormat::Bgra8,
                capture_retry_count: 1,
                ..Default::default()
            };
            Ok(Self::Target(Box::new(
                system.open_session(target, options)?,
            )))
        }

        fn prepare(&mut self) -> Result<()> {
            match self {
                Self::Desktop(session) => {
                    ensure!(
                        snow_capture_desktop_session_prepare(session.0) != 0,
                        "{}",
                        failed_ffi()
                    );
                }
                Self::Target(session) => {
                    session.prewarm_environment()?;
                }
            }
            Ok(())
        }

        fn capture(&mut self, fixture: &Fixture, restore: bool) -> Result<(Shot, &'static str)> {
            match self {
                Self::Desktop(session) => {
                    let (screenshot, primary) = capture_desktop(session, fixture, restore)?;
                    let backend = match primary {
                        1 => "dxgi",
                        2 => "wgc",
                        3 => "gdi",
                        _ => bail!("unexpected primary backend {primary:?}"),
                    };
                    let shot = Shot {
                        _desktop: Some(screenshot),
                        _frame: None,
                    };
                    Ok((shot, backend))
                }
                Self::Target(session) => {
                    let frame = if restore {
                        let query = ScreenColorQuery::start_current()?;
                        session.capture_snapshot_with_color_query(
                            false,
                            Default::default(),
                            query.snapshot(),
                        )?
                    } else {
                        session.capture_snapshot(false, Default::default())?
                    };
                    ensure!(
                        frame.pixel_format() == CapturePixelFormat::Bgra8
                            && !frame.metadata().is_duplicate()
                            && session.active_capture_access_count() == 0,
                        "invalid screenshot format, duplicate frame or active access"
                    );
                    let raster = Raster {
                        bytes: frame.as_bytes(),
                        stride: frame.width() as usize * 4,
                        width: frame.width(),
                        height: frame.height(),
                    };
                    let (x, y) = match session.target() {
                        CaptureTarget::Window(_) => {
                            ensure!(
                                frame.dimensions() == (fixture.width, fixture.height),
                                "unexpected window size {:?}",
                                frame.dimensions()
                            );
                            (0, 0)
                        }
                        CaptureTarget::Region(region) => {
                            ensure!(
                                frame.dimensions() == (region.width, region.height),
                                "unexpected region size {:?}",
                                frame.dimensions()
                            );
                            (fixture.x - region.x, fixture.y - region.y)
                        }
                        _ => {
                            let bounds = session.target_info()?;
                            (fixture.x - bounds.origin_x, fixture.y - bounds.origin_y)
                        }
                    };
                    raster.check_fixture(x, y, fixture)?;
                    let backend = frame.metadata().backend_kind().as_str();
                    let shot = Shot {
                        _desktop: None,
                        _frame: Some(frame),
                    };
                    Ok((shot, backend))
                }
            }
        }
    }

    pub fn main() -> Result<()> {
        ensure!(!cfg!(debug_assertions), "run this benchmark in Release");
        let args = std::env::args().skip(1).collect::<Vec<_>>();
        let [
            target,
            backend,
            scenario,
            handle,
            x,
            y,
            width,
            height,
            settle,
            color,
        ] = args.as_slice()
        else {
            bail!(
                "expected target backend cold|prepared handle x y width height settle-ms restore|native"
            );
        };
        let primary_size = std::env::var("SNOW_CAPTURE_PRIMARY_SIZE")
            .ok()
            .map(|size| -> Result<_> {
                let (width, height) = size.split_once('x').context("expected WIDTHxHEIGHT")?;
                Ok((width.parse()?, height.parse()?))
            })
            .transpose()?;
        let fixture = Fixture {
            handle: handle.parse()?,
            x: x.parse()?,
            y: y.parse()?,
            width: width.parse()?,
            height: height.parse()?,
            primary_size,
        };
        let settle = Duration::from_millis(settle.parse()?);
        let prepared = match scenario.as_str() {
            "cold" => false,
            "prepared" => true,
            _ => bail!("unknown scenario {scenario}"),
        };
        let restore = match color.as_str() {
            "restore" => true,
            "native" => false,
            _ => bail!("unknown color policy {color}"),
        };
        let baseline = memory()?;
        let mut prepare_ms = 0.0;
        let mut warm = if prepared {
            let start = Instant::now();
            let mut session = Session::open(target, backend, &fixture).context("prewarm setup")?;
            session.prepare().context("prewarm resources")?;
            prepare_ms = elapsed_ms(start);
            std::thread::sleep(settle);
            Some(session)
        } else {
            None
        };
        let before = memory()?;
        let start = Instant::now();
        let mut session = match warm.take() {
            Some(session) => session,
            None => Session::open(target, backend, &fixture).context("cold setup")?,
        };
        let setup_ms = elapsed_ms(start);
        let (shot, selected) = session
            .capture(&fixture, restore)
            .context("first screenshot")?;
        let first_ms = elapsed_ms(start);
        let with_pixels = memory()?;
        drop(shot);
        std::thread::sleep(settle);
        let parked = memory()?;
        drop(session);
        let mib = |bytes| bytes as f64 / MIB;
        println!(
            "{selected},{prepare_ms:.4},{setup_ms:.4},{first_ms:.4},{:.3},{:.3},{:.3},{:.3},{:.3},{:.3},{:.3},{:.3},{:.3},{:.3},{:.3},{:.3}",
            mib(baseline.WorkingSetSize),
            mib(baseline.PrivateUsage),
            mib(before.WorkingSetSize),
            mib(before.PrivateUsage),
            mib(before.PeakWorkingSetSize),
            mib(before.PeakPagefileUsage),
            mib(with_pixels.WorkingSetSize),
            mib(with_pixels.PrivateUsage),
            mib(parked.PeakWorkingSetSize),
            mib(parked.PeakPagefileUsage),
            mib(parked.WorkingSetSize),
            mib(parked.PrivateUsage),
        );
        Ok(())
    }
}

#[cfg(windows)]
fn main() -> anyhow::Result<()> {
    windows_benchmark::main()
}

#[cfg(not(windows))]
fn main() {
    eprintln!("This benchmark requires Windows.");
}
