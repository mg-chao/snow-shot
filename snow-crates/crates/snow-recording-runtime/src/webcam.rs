use crate::DirectRecordingConfig;
#[cfg(test)]
use std::time::{Duration, Instant};

fn webcam_fps(fps: u32) -> u32 {
    fps.min(30)
}

/// Owns recording capture independently of the host UI; teardown never blocks that UI.
pub(crate) struct CaptureLease(Option<snow_webcam::Source>);
impl CaptureLease {
    pub fn new(config: &DirectRecordingConfig) -> Self {
        Self::with_options(config.webcam.as_ref(), config.output_fps)
    }
    pub fn with_options(config: Option<&snow_webcam::Config>, fps: u32) -> Self {
        if let Some(webcam) = config {
            webcam.source.retry_failed();
            let _ = webcam
                .source
                .set_recording_options(Some(snow_webcam::CaptureOptions {
                    size: webcam.style.size,
                    fps: webcam_fps(fps),
                }));
            webcam.source.set_active(true);
        }
        Self(config.map(|webcam| webcam.source.clone()))
    }
    pub fn stop(&mut self) {
        if let Some(source) = self.0.take() {
            source.set_recording_active(false);
            let _ = source.set_recording_options(None);
        }
    }
}
impl Drop for CaptureLease {
    fn drop(&mut self) {
        self.stop();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::{
        Arc,
        atomic::{AtomicUsize, Ordering},
    };

    struct Camera(Arc<AtomicUsize>);
    impl snow_webcam::CameraBackend for Camera {
        fn poll(
            &mut self,
            timeout: Duration,
        ) -> std::result::Result<Option<snow_webcam::RawFrame>, String> {
            std::thread::sleep(timeout);
            Ok(None)
        }
    }
    impl Drop for Camera {
        fn drop(&mut self) {
            self.0.fetch_sub(1, Ordering::AcqRel);
        }
    }
    fn wait_for(mut condition: impl FnMut() -> bool) {
        let deadline = Instant::now() + Duration::from_secs(3);
        while !condition() {
            assert!(Instant::now() < deadline, "camera did not retire");
            std::thread::yield_now();
        }
    }

    #[test]
    fn stopping_capture_releases_device_before_encoder_finalization() {
        let active = Arc::new(AtomicUsize::new(0));
        let observed = active.clone();
        let source = snow_webcam::Source::with_backend(
            snow_webcam::CaptureOptions { size: 150, fps: 30 },
            move |_| {
                assert_eq!(observed.fetch_add(1, Ordering::AcqRel), 0);
                Ok(Box::new(Camera(observed.clone())))
            },
        )
        .unwrap();
        let config = snow_webcam::Config {
            source: source.clone(),
            style: Default::default(),
        };
        let mut capture = CaptureLease::with_options(Some(&config), 30);
        wait_for(|| active.load(Ordering::Acquire) == 1);
        capture.stop();
        capture.stop();
        wait_for(|| active.load(Ordering::Acquire) == 0);
        assert!(source.snapshot(Instant::now()).frame.is_none());
        // A retained configuration/preview and an encoder still finalizing must not keep
        // the hardware running. A later recording can explicitly acquire it again.
        let next = CaptureLease::with_options(Some(&config), 30);
        wait_for(|| active.load(Ordering::Acquire) == 1);
        drop(next);
        wait_for(|| active.load(Ordering::Acquire) == 0);
    }
}
