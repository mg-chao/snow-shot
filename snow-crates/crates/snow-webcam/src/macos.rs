use crate::{Capture, CaptureOptions, resize::CropResize};
use snow_macos::webcam;
use std::time::{Duration, Instant};

pub(super) struct Camera {
    square: Vec<u8>,
    options: CaptureOptions,
    stream: Option<webcam::Stream>,
    permission: Option<crossbeam_channel::Receiver<bool>>,
}
pub(super) fn open(options: CaptureOptions) -> Result<Camera, String> {
    match webcam::authorization() {
        Some(false) => {
            Err("Camera access was denied. Enable camera access in System Settings.".into())
        }
        Some(true) => Ok(Camera {
            square: Vec::new(),
            options,
            stream: Some(webcam::Stream::open(options.size, options.fps)?),
            permission: None,
        }),
        None => Ok(Camera {
            square: Vec::new(),
            options,
            stream: None,
            permission: Some(webcam::request_access()),
        }),
    }
}
impl Capture for Camera {
    type Sample = webcam::Sample;
    fn starting(&self) -> bool {
        self.permission.is_some()
    }
    fn poll_sample(
        &mut self,
        timeout: Duration,
    ) -> Result<Option<(Instant, webcam::Sample)>, String> {
        if let Some(permission) = &self.permission {
            match permission.recv_timeout(timeout) {
                Ok(true) => {
                    self.permission = None;
                    self.stream = Some(webcam::Stream::open(self.options.size, self.options.fps)?);
                }
                Ok(false) | Err(crossbeam_channel::RecvTimeoutError::Disconnected) => {
                    return Err(
                        "Camera access was denied. Enable camera access in System Settings.".into(),
                    );
                }
                Err(crossbeam_channel::RecvTimeoutError::Timeout) => return Ok(None),
            }
        }
        self.stream.as_ref().unwrap().poll_sample(timeout)
    }

    fn convert(
        &mut self,
        sample: webcam::Sample,
        filter: &mut CropResize,
        size: u32,
        pixels: &mut Vec<u8>,
    ) -> Result<(), String> {
        let side = sample.copy_center_bgra(&mut self.square)?;
        drop(sample);
        filter.convert_bgra(&self.square, side, size, pixels);
        Ok(())
    }
}
