//! Shared cursor policy for CPU, GPU and follow-mouse frames.

use snow_cursor::{
    AttachedCursorSample, CursorProjector, CursorSampler, CursorShape, CursorShapeState,
    CursorSnapshot, CursorTargetInfo,
};

use crate::backend::CaptureMode;
use crate::frame::FrameMetadata;

/// Cursor-attach diagnostics for one frame. Only populated in builds
/// with the `stage-timing` feature. All fields disappear otherwise.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub(crate) struct CursorAttachStats {
    #[cfg(feature = "stage-timing")]
    pub used_native: bool,
    #[cfg(feature = "stage-timing")]
    pub used_fallback: bool,
    #[cfg(feature = "stage-timing")]
    pub shape_cache_hit: bool,
    #[cfg(feature = "stage-timing")]
    pub shape_cache_miss: bool,
}

#[derive(Default)]
pub(crate) struct FrameCursor {
    fallback: Option<CursorSampler>,
    #[cfg(all(test, windows))]
    fallback_fixture: Option<fn() -> CursorSnapshot>,
    projector: CursorProjector,
    retained: Option<CursorShape>,
}

impl FrameCursor {
    /// Backend position and visibility belong to the frame. Consult the global
    /// sampler only for an absent observation or a missing visible image.
    pub(crate) fn attach(
        &mut self,
        metadata: &mut FrameMetadata,
        target: &CursorTargetInfo,
        native: Option<CursorSnapshot>,
        mode: CaptureMode,
    ) -> CursorAttachStats {
        let mut stats = CursorAttachStats::default();
        let Some(snapshot) = resolve_snapshot(native, || self.sample_fallback(), &mut stats) else {
            metadata.cursor = None;
            return stats;
        };
        let mut sample = self.projector.project(target, snapshot);
        #[cfg(feature = "stage-timing")]
        match sample.shape {
            CursorShapeState::Embedded(_) => stats.shape_cache_miss = true,
            CursorShapeState::Cached(_) => stats.shape_cache_hit = true,
            CursorShapeState::Unavailable => {}
        }
        if mode == CaptureMode::Continuous {
            self.retain_pixels(&mut sample);
        }
        metadata.cursor = Some(sample);
        stats
    }

    /// Follow-mouse has already sampled the pointer to choose the frame's crop.
    #[cfg(windows)]
    pub(crate) fn project_stream(
        &mut self,
        target: &CursorTargetInfo,
        snapshot: CursorSnapshot,
    ) -> AttachedCursorSample {
        let mut sample = self.projector.project(target, snapshot);
        self.retain_pixels(&mut sample);
        sample
    }

    // A lossy queue can drop the original shape transition. Retain one image
    // and share its Arc-backed pixels with every observation of that shape.
    fn retain_pixels(&mut self, sample: &mut AttachedCursorSample) {
        match &sample.shape {
            CursorShapeState::Embedded(shape) => self.retained = Some(shape.clone()),
            CursorShapeState::Cached(id) => {
                if let Some(shape) = self.retained.as_ref().filter(|shape| shape.shape_id == *id) {
                    sample.shape = CursorShapeState::Embedded(shape.clone());
                }
            }
            CursorShapeState::Unavailable => {}
        }
    }

    fn sample_fallback(&mut self) -> Option<CursorSnapshot> {
        #[cfg(all(test, windows))]
        if let Some(sample) = self.fallback_fixture {
            return Some(sample());
        }
        if self.fallback.is_none() {
            self.fallback = CursorSampler::new().ok();
        }
        self.fallback.as_mut()?.sample().ok()
    }

    #[cfg(all(test, windows))]
    pub(crate) fn with_fallback(sample: fn() -> CursorSnapshot) -> Self {
        Self {
            fallback_fixture: Some(sample),
            ..Self::default()
        }
    }

    #[cfg(all(test, windows))]
    pub(crate) fn fallback_initialized(&self) -> bool {
        self.fallback.is_some()
    }
}

fn resolve_snapshot(
    native: Option<CursorSnapshot>,
    fallback: impl FnOnce() -> Option<CursorSnapshot>,
    _stats: &mut CursorAttachStats,
) -> Option<CursorSnapshot> {
    #[cfg(feature = "stage-timing")]
    {
        _stats.used_native = native.is_some();
    }
    let Some(mut native) = native else {
        let snapshot = fallback()?;
        #[cfg(feature = "stage-timing")]
        {
            _stats.used_fallback = true;
        }
        return Some(snapshot);
    };
    if native.visible
        && native.shape.shape().is_none()
        && let Some(global) = fallback()
        && global.shape.shape().is_some()
    {
        native.shape = global.shape;
        #[cfg(feature = "stage-timing")]
        {
            _stats.used_fallback = true;
        }
    }
    Some(native)
}

#[cfg(test)]
mod tests {
    use super::*;
    use snow_cursor::{CursorCompositionMode, CursorShapeCapture};

    fn observed() -> CursorSnapshot {
        CursorSnapshot {
            absolute_x: 12,
            absolute_y: 7,
            visible: true,
            shape: CursorShapeCapture::Captured(CursorShape::from_rgba(
                1,
                0,
                2,
                2,
                CursorCompositionMode::AlphaBlend,
                vec![255; 16],
            )),
        }
    }

    #[test]
    fn complete_or_hidden_native_pointer_skips_global_sampling() {
        let mut stats = CursorAttachStats::default();
        for input in [
            observed(),
            CursorSnapshot {
                visible: false,
                shape: CursorShapeCapture::Unavailable,
                ..observed()
            },
        ] {
            let actual = resolve_snapshot(
                Some(input.clone()),
                || panic!("unexpected global sample"),
                &mut stats,
            );
            assert_eq!(actual, Some(input));
        }
        #[cfg(feature = "stage-timing")]
        assert!(stats.used_native && !stats.used_fallback);
    }

    #[test]
    fn fallback_supplies_only_the_missing_image_or_the_whole_observation() {
        let mut stats = CursorAttachStats::default();
        let native = CursorSnapshot {
            absolute_x: -200,
            absolute_y: 70,
            visible: true,
            shape: CursorShapeCapture::Unavailable,
        };
        let sample = resolve_snapshot(
            Some(native.clone()),
            || {
                Some(CursorSnapshot {
                    visible: false,
                    ..observed()
                })
            },
            &mut stats,
        );
        assert_eq!(
            sample,
            Some(CursorSnapshot {
                shape: observed().shape,
                ..native.clone()
            })
        );
        #[cfg(feature = "stage-timing")]
        assert!(stats.used_native && stats.used_fallback);
        assert_eq!(
            resolve_snapshot(Some(native.clone()), || None, &mut stats),
            Some(native)
        );
        assert_eq!(
            resolve_snapshot(None, || Some(observed()), &mut stats),
            Some(observed())
        );
        assert!(resolve_snapshot(None, || None, &mut stats).is_none());
    }

    #[test]
    fn cursor_pixels_survive_superseding_the_first_shape_observation() {
        let mut cursor = FrameCursor::default();
        let target = CursorTargetInfo {
            origin_x: 10,
            origin_y: 5,
            width: 100,
            height: 100,
        };
        let first = observed();
        for x in [12, 13] {
            let mut metadata = FrameMetadata::default();
            let stats = cursor.attach(
                &mut metadata,
                &target,
                Some(CursorSnapshot {
                    absolute_x: x,
                    ..first.clone()
                }),
                CaptureMode::Continuous,
            );
            #[cfg(feature = "stage-timing")]
            {
                assert_eq!(stats.shape_cache_hit, x == 13);
                assert_eq!(stats.shape_cache_miss, x == 12);
            }
            #[cfg(not(feature = "stage-timing"))]
            let _ = stats;
            let sample = metadata.cursor.unwrap();
            assert_eq!((sample.x, sample.y), (x - 10, 2));
            assert!(std::sync::Arc::ptr_eq(
                &sample.shape.embedded_shape().unwrap().shape_rgba,
                &first.shape.shape().unwrap().shape_rgba,
            ));
        }
        assert!(cursor.fallback.is_none());
    }
}
