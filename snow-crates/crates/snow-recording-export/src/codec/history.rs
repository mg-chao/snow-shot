//! Hints for CPU-fed hardware encoders. Native surfaces are adapter-bound and
//! must never participate. No encoder, device or frame survives a session here.
use super::{EncoderOpenError, VideoEncoderPurpose};
use std::sync::{Mutex, MutexGuard};
use std::time::{Duration, Instant};

pub(super) fn cpu_encoders() -> MutexGuard<'static, History> {
    static HISTORY: Mutex<History> = Mutex::new(History(Vec::new()));
    HISTORY.lock().unwrap_or_else(|e| e.into_inner())
}

// A removable device can return. A hardware-only request always probes it.
const RETRY_AFTER: Duration = Duration::from_secs(30);

struct Probe {
    name: String,
    purpose: VideoEncoderPurpose,
    missing_since: Option<Instant>,
}

// At most one record per compiled encoder name and purpose. Each encoder name
// identifies a single codec. Keep the most recent successes first.
pub(super) struct History(Vec<Probe>);

impl History {
    pub(super) fn record(
        &mut self,
        name: &str,
        purpose: VideoEncoderPurpose,
        error: Option<&EncoderOpenError>,
        now: Instant,
    ) {
        let missing_since = match error {
            None => None,
            Some(EncoderOpenError::Unavailable(_)) => Some(now),
            Some(_) => return,
        };
        self.0
            .retain(|probe| probe.name != name || probe.purpose != purpose);
        self.0.insert(
            0,
            Probe {
                name: name.into(),
                purpose,
                missing_since,
            },
        );
    }

    /// Reorder only the requested candidates. An absent backend still gets
    /// a chance if the software fallback is missing or fails to open.
    pub(super) fn order(
        &self,
        names: &mut [&str],
        purpose: VideoEncoderPurpose,
        captured: Option<&str>,
        software: &str,
        now: Instant,
    ) {
        // Stable ordering keeps vendor priority for untried devices.
        #[derive(PartialEq, Eq, PartialOrd, Ord)]
        enum Priority {
            Capture,
            Proven,
            Default,
            Software,
            Absent,
        }
        let probes = self.0.iter().filter(|probe| probe.purpose == purpose);
        let preferred = probes
            .clone()
            .find(|probe| probe.missing_since.is_none() && names.contains(&probe.name.as_str()))
            .map(|probe| probe.name.as_str());
        names.sort_by_key(|&name| {
            if name == software {
                Priority::Software
            } else if Some(name) == captured {
                Priority::Capture
            } else if Some(name) == preferred {
                Priority::Proven
            } else if probes.clone().any(|probe| {
                probe.name == name
                    && probe
                        .missing_since
                        .is_some_and(|at| now.saturating_duration_since(at) < RETRY_AFTER)
            }) {
                Priority::Absent
            } else {
                Priority::Default
            }
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use VideoEncoderPurpose::{LiveOutput, OfflineOutput};

    #[test]
    fn cpu_probes_prefer_the_last_success_without_overriding_the_request() {
        let mut history = History(Vec::new());
        let now = Instant::now();
        history.record("h264_qsv", LiveOutput, None, now);
        history.record("hevc_nvenc", LiveOutput, None, now);
        let original = ["h264_nvenc", "h264_amf", "h264_qsv", "libx264"];
        for (purpose, captured, expected) in [
            (LiveOutput, None, "h264_qsv"),
            (LiveOutput, Some("libx264"), "h264_qsv"),
            (LiveOutput, Some("h264_amf"), "h264_amf"),
            (OfflineOutput, None, "h264_nvenc"),
        ] {
            let mut names = original.to_vec();
            history.order(&mut names, purpose, captured, "libx264", now);
            assert_eq!(names.last(), Some(&"libx264"));
            assert_eq!(names[0], expected);
            assert_eq!(names.len(), original.len());
        }
    }

    #[test]
    fn cpu_probes_only_defer_explicit_absence_and_expire_it() {
        let mut history = History(Vec::new());
        let now = Instant::now();
        for (name, code) in [
            ("h264_nvenc", ffmpeg_next::error::ENODEV),
            ("h264_qsv", ffmpeg_next::error::EIO),
            ("h264_amf", ffmpeg_next::error::EINVAL),
        ] {
            let error = EncoderOpenError::from_ffmpeg(name, ffmpeg_next::Error::from(-code));
            history.record(name, LiveOutput, Some(&error), now);
        }
        let original = ["h264_nvenc", "h264_qsv", "h264_amf", "libx264"];
        let order = |history: &History, captured, time| {
            let mut names = original;
            history.order(&mut names, LiveOutput, captured, "libx264", time);
            names
        };
        assert_eq!(
            order(&history, None, now),
            ["h264_qsv", "h264_amf", "libx264", "h264_nvenc"]
        );
        assert_eq!(order(&history, Some("h264_nvenc"), now), original);
        assert_eq!(order(&history, None, now + RETRY_AFTER), original);
        let mut hardware_only = original[..3].to_vec();
        history.order(&mut hardware_only, LiveOutput, None, "libx264", now);
        assert_eq!(hardware_only, ["h264_qsv", "h264_amf", "h264_nvenc"]);
        history.record("h264_nvenc", LiveOutput, None, now);
        assert_eq!(order(&history, None, now), original);
    }
}
