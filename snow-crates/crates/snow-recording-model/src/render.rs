//! Portable rendering policy and an explicitly finalized, pause-free media timeline.
use std::collections::BTreeMap;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct KeyboardOverlayConfig {
    pub font: Option<KeyboardOverlayFont>,
    pub keycap_size: u32,
    pub merge_consecutive_text: bool,
    pub background_rgba: [u8; 4],
    pub text_rgba: [u8; 4],
    pub border_rgba: [u8; 4],
    pub labels: BTreeMap<u16, String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct KeyboardOverlayFont {
    pub family: String,
    pub cjk_family: String,
    pub weight: u32,
}

impl KeyboardOverlayFont {
    pub fn new(family: &str, cjk_family: &str, weight: u32) -> Result<Self, String> {
        if !(1..=999).contains(&weight)
            || [family, cjk_family].iter().any(|name| {
                name.trim().is_empty() || name.len() > 256 || name.chars().any(char::is_control)
            })
        {
            return Err("invalid keyboard font family or weight".into());
        }
        Ok(Self {
            family: family.into(),
            cjk_family: cjk_family.into(),
            weight,
        })
    }
}

pub const DEFAULT_MOUSE_HIGHLIGHT_RADIUS: u32 = 41;
pub const MOUSE_HIGHLIGHT_RADIUS_RANGE: std::ops::RangeInclusive<u32> = 8..=128;
pub const DEFAULT_MOUSE_TRAIL_DURATION_MS: u64 = 500;
pub const MOUSE_TRAIL_DURATION_MS: std::ops::RangeInclusive<u64> = 100..=2000;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct EffectsConfig {
    pub show_cursor: bool,
    pub keyboard: Option<KeyboardOverlayConfig>,
    pub show_keyboard: bool,
    pub record_mouse_clicks: bool,
    pub record_mouse_scrolling: bool,
    pub mouse_trail_rgba: [u8; 4],
    pub mouse_trail_duration_ms: u64,
    pub mouse_click_rgba: [u8; 4],
    pub mouse_highlight_rgba: [u8; 4],
    pub mouse_highlight_radius: u32,
}

impl Default for EffectsConfig {
    fn default() -> Self {
        Self {
            show_cursor: true,
            keyboard: None,
            show_keyboard: false,
            record_mouse_clicks: false,
            record_mouse_scrolling: false,
            mouse_trail_rgba: [0; 4],
            mouse_trail_duration_ms: DEFAULT_MOUSE_TRAIL_DURATION_MS,
            mouse_click_rgba: [0; 4],
            mouse_highlight_rgba: [0; 4],
            mouse_highlight_radius: DEFAULT_MOUSE_HIGHLIGHT_RADIUS,
        }
    }
}

impl EffectsConfig {
    pub fn validate(&self) -> Result<(), String> {
        if !MOUSE_HIGHLIGHT_RADIUS_RANGE.contains(&self.mouse_highlight_radius) {
            return Err("mouse highlight radius must be between 8 and 128 pixels".into());
        }
        if !MOUSE_TRAIL_DURATION_MS.contains(&self.mouse_trail_duration_ms) {
            return Err("trail duration must be between 100 and 2000 ms".into());
        }
        if let Some(style) = &self.keyboard {
            if !(32..=128).contains(&style.keycap_size) {
                return Err("keycap size must be between 32 and 128 pixels".into());
            }
            if let Some(font) = &style.font {
                KeyboardOverlayFont::new(&font.family, &font.cjk_family, font.weight)?;
            }
            if style.labels.len() > 1024 || style.labels.values().any(|label| label.len() > 1024) {
                return Err("keyboard labels exceed the rendering limits".into());
            }
        }
        Ok(())
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum PlaybackOverlay {
    #[default]
    None,
    ProgressBar {
        rgba: [u8; 4],
        height: u32,
    },
    PlaybackTime {
        rgba: [u8; 4],
    },
}

impl PlaybackOverlay {
    pub const DEFAULT_BAR_HEIGHT: u32 = 12;

    pub fn validate(self) -> Result<(), String> {
        if let Self::ProgressBar { height, .. } = self
            && !(3..=32).contains(&height)
        {
            return Err("progress bar height must be between 3 and 32 pixels".into());
        }
        Ok(())
    }

    pub fn enabled(self) -> bool {
        !matches!(self, Self::None)
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct RenderFrame {
    pub index: u64,
    pub pts: u64,
    pub timestamp_ms: u64,
    pub progress: f64,
}

/// A compact rational schedule. Its memory use does not depend on duration or FPS.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FinalizedTimeline {
    duration_ms: u64,
    fps: u32,
    frames: u64,
}

impl FinalizedTimeline {
    /// Keep the exact output grid. Rounding a partial final frame to milliseconds first
    /// can move the last timer tick or prevent the bar from reaching the right edge.
    pub fn for_output(timing: crate::RetimedFrameTiming, fps: u32) -> Result<Self, String> {
        let mut timeline = Self::new((timing.duration_us()? / 1000).max(1), fps)?;
        timeline.frames = timing.frame_count_at(fps)?;
        Ok(timeline)
    }

    pub fn new(duration_ms: u64, fps: u32) -> Result<Self, String> {
        if duration_ms == 0 || fps == 0 || fps > 1000 {
            return Err(
                "finalized timeline requires a positive duration and FPS in 1..=1000".into(),
            );
        }
        let frames = (u128::from(duration_ms) * u128::from(fps)).div_ceil(1000);
        let frames = u64::try_from(frames)
            .map_err(|_| "finalized timeline frame count overflow".to_string())?;
        Ok(Self {
            duration_ms,
            fps,
            frames,
        })
    }

    pub fn duration_ms(self) -> u64 {
        self.duration_ms
    }

    pub fn fps(self) -> u32 {
        self.fps
    }

    pub fn frame_count(self) -> u64 {
        self.frames
    }

    pub fn frame(self, index: u64) -> Option<RenderFrame> {
        if index >= self.frames {
            return None;
        }
        Some(RenderFrame {
            index,
            pts: index,
            timestamp_ms: ((u128::from(index) * 1000) / u128::from(self.fps)) as u64,
            progress: if self.frames == 1 {
                1.0
            } else {
                index as f64 / (self.frames - 1) as f64
            },
        })
    }

    pub fn iter(self) -> TimelineFrames {
        TimelineFrames {
            timeline: self,
            next: 0,
        }
    }
}

pub struct TimelineFrames {
    timeline: FinalizedTimeline,
    next: u64,
}

impl Iterator for TimelineFrames {
    type Item = RenderFrame;
    fn next(&mut self) -> Option<Self::Item> {
        let frame = self.timeline.frame(self.next)?;
        self.next += 1;
        Some(frame)
    }
    fn size_hint(&self) -> (usize, Option<usize>) {
        match usize::try_from(self.timeline.frames - self.next) {
            Ok(count) => (count, Some(count)),
            Err(_) => (usize::MAX, None),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rational_timeline_is_compact_and_has_exact_endpoints() {
        for fps in [1, 24, 30, 60, 144, 1000] {
            let timeline = FinalizedTimeline::new(3_600_001, fps).unwrap();
            assert_eq!(timeline.frame_count(), u64::from(fps) * 3600 + 1);
            assert_eq!(timeline.frame(0).unwrap().progress, 0.0);
            assert_eq!(
                timeline.frame(u64::from(fps) * 3600).unwrap().timestamp_ms,
                3_600_000
            );
            assert_eq!(
                timeline.frame(timeline.frame_count() - 1).unwrap().progress,
                1.0
            );
            assert!(timeline.frame(timeline.frame_count()).is_none());
        }
        assert_eq!(
            FinalizedTimeline::new(1, 30)
                .unwrap()
                .frame(0)
                .unwrap()
                .progress,
            1.0
        );
        assert!(FinalizedTimeline::new(u64::MAX, 1000).is_ok());
        assert!(FinalizedTimeline::new(0, 30).is_err());
    }
    #[test]
    fn timeline_iteration_does_not_round_accumulate() {
        let frames: Vec<_> = FinalizedTimeline::new(1001, 30).unwrap().iter().collect();
        assert_eq!(frames.len(), 31);
        assert_eq!(frames[30].timestamp_ms, 1000);
        assert_eq!(frames[1].timestamp_ms, 33);
    }
}
