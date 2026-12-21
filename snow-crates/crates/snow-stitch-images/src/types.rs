#[cfg(any(test, feature = "full-image-io"))]
use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
#[cfg_attr(any(test, feature = "full-image-io"), serde(rename_all = "kebab-case"))]
pub enum StitchAxis {
    #[default]
    Vertical,
    Horizontal,
}

impl StitchAxis {
    pub const fn primary_delta(self, dx: i32, dy: i32) -> i32 {
        match self {
            Self::Vertical => dy,
            Self::Horizontal => dx,
        }
    }

    pub const fn cross_delta(self, dx: i32, dy: i32) -> i32 {
        match self {
            Self::Vertical => dx,
            Self::Horizontal => dy,
        }
    }

    pub const fn primary_extent(self, width: u32, height: u32) -> u32 {
        match self {
            Self::Vertical => height,
            Self::Horizontal => width,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
#[cfg_attr(any(test, feature = "full-image-io"), serde(rename_all = "kebab-case"))]
pub enum StitchBranch {
    Append,
    Prepend,
    Contained,
    Skip,
    NoMovement,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
#[cfg_attr(any(test, feature = "full-image-io"), serde(rename_all = "kebab-case"))]
pub enum ReferenceMode {
    Synthetic,
    CanvasWindow,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
#[cfg_attr(
    any(test, feature = "full-image-io"),
    serde(tag = "kind", rename_all = "kebab-case")
)]
pub enum MotionOutcome {
    Motion { offset: i32 },
    NoMotion,
    Indeterminate,
}

impl MotionOutcome {
    pub const fn offset(self) -> Option<i32> {
        match self {
            Self::Motion { offset } => Some(offset),
            Self::NoMotion | Self::Indeterminate => None,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
#[cfg_attr(any(test, feature = "full-image-io"), serde(rename_all = "kebab-case"))]
pub enum MotionStage {
    InputTooSmall,
    IdenticalInterior,
    EmptyDescriptors,
    NoMatches,
    NoCandidates,
    SelectedNoMotion,
    LowConfidence,
    SceneCut,
    /// Independently verified pixel match before feature extraction.
    FastMatch,
    Selected,
}

#[derive(Debug, Clone, PartialEq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
pub struct CandidateDiagnostics {
    pub offset: i32,
    pub raw_inliers: u32,
    pub inlier_tiles: u32,
    pub weighted_support: f32,
    pub weighted_inlier_share: f32,
    pub spatial_coverage: f32,
    pub alignment_error: f32,
    pub precise_alignment_error: Option<f32>,
    /// Spatial tiles supporting the selected displacement in independent pixel verification.
    #[cfg_attr(
        any(test, feature = "full-image-io"),
        serde(default, skip_serializing_if = "Option::is_none")
    )]
    pub overlap_blocks: Option<u32>,
    pub residual_gain: f32,
    pub score: f32,
}

#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
#[cfg_attr(any(test, feature = "full-image-io"), serde(rename_all = "kebab-case"))]
pub enum FastCheck {
    #[default]
    Skipped,
    NoCandidates,
    TooFewBands,
    ConflictingVotes,
    VerificationFailed,
    Ambiguous,
    BudgetExceeded,
    Matched,
}

/// Each check records why it deferred, even if a later check recovers the shift.
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
pub struct FastMatchDiagnostics {
    pub exact: FastCheck,
    pub edges: FastCheck,
    pub color: FastCheck,
    /// Edge votes across both layouts after insufficient spatial support.
    #[cfg_attr(any(test, feature = "full-image-io"), serde(default))]
    pub interleaved_edges: FastCheck,
    /// Color retry across both layouts, with the original per-channel limit.
    #[cfg_attr(any(test, feature = "full-image-io"), serde(default))]
    pub interleaved_color: FastCheck,
}

#[derive(Debug, Clone, PartialEq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
pub struct MotionDiagnostics {
    pub stage: MotionStage,
    // Corpus baselines recorded before fast matching ran none of these checks.
    #[cfg_attr(any(test, feature = "full-image-io"), serde(default))]
    pub fast: FastMatchDiagnostics,
    pub reference_keypoints: u32,
    pub incoming_keypoints: u32,
    pub mutual_matches: u32,
    pub direct_similarity: f32,
    pub selected_offset: Option<i32>,
    /// Competing displacements that the observed overlap could not distinguish.
    #[cfg_attr(
        any(test, feature = "full-image-io"),
        serde(default, skip_serializing_if = "Vec::is_empty")
    )]
    pub ambiguous_offsets: Vec<i32>,
    pub candidates: Vec<CandidateDiagnostics>,
}

impl MotionDiagnostics {
    pub(crate) fn at(stage: MotionStage) -> Self {
        Self {
            stage,
            fast: FastMatchDiagnostics::default(),
            reference_keypoints: 0,
            incoming_keypoints: 0,
            mutual_matches: 0,
            direct_similarity: 0.0,
            selected_offset: None,
            ambiguous_offsets: Vec::new(),
            candidates: Vec::new(),
        }
    }
}

#[derive(Debug, Clone, PartialEq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
pub struct MotionEstimate {
    pub outcome: MotionOutcome,
    pub confidence: f32,
    pub diagnostics: MotionDiagnostics,
}

impl MotionEstimate {
    pub const fn offset(&self) -> Option<i32> {
        self.outcome.offset()
    }

    pub(crate) fn motion(offset: i32, confidence: f32, diagnostics: MotionDiagnostics) -> Self {
        debug_assert_ne!(offset, 0);
        Self {
            outcome: MotionOutcome::Motion { offset },
            confidence,
            diagnostics,
        }
    }

    pub(crate) fn no_motion(confidence: f32, diagnostics: MotionDiagnostics) -> Self {
        Self {
            outcome: MotionOutcome::NoMotion,
            confidence,
            diagnostics,
        }
    }

    pub(crate) fn indeterminate(confidence: f32, diagnostics: MotionDiagnostics) -> Self {
        Self {
            outcome: MotionOutcome::Indeterminate,
            confidence,
            diagnostics,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
pub struct MotionEstimatorOptions {
    pub tile_size: u32,
    pub max_features: u32,
    pub max_motion_ratio: f32,
    pub min_confidence: f32,
}

impl Default for MotionEstimatorOptions {
    fn default() -> Self {
        Self {
            tile_size: 32,
            max_features: 2_500,
            max_motion_ratio: 0.6,
            min_confidence: 0.65,
        }
    }
}

#[derive(Debug, Clone, Copy, Default, PartialEq)]
#[cfg_attr(any(test, feature = "full-image-io"), derive(Serialize, Deserialize))]
pub struct StitchOptions {
    pub axis: StitchAxis,
    pub estimator: MotionEstimatorOptions,
    /// Collect the trace when processing a batch of files.
    #[cfg(any(test, feature = "full-image-io"))]
    pub record_decisions: bool,
}
