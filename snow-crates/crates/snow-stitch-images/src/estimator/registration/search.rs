use std::{cell::OnceCell, collections::BTreeMap};

use crate::{FastCheck, FastMatchDiagnostics, ReferenceMode};
use rayon::prelude::*;

use super::{
    Fit, FitGrid, Frame, MIN_INLIER_TILES, MIN_RESIDUAL_GAIN, OverlapResiduals, Pair, Registration,
    StitchAxis, VerificationGrid, VerifiedMatch, View, ambiguity, candidate_shifts, exposure, fast,
    full_overlap::ChangesByBias, pixel_proposals,
};

struct OffsetFit {
    offset: i32,
    bias: [i16; 3],
    proposal: Fit,
    gradient: OnceCell<Fit>,
    full: OnceCell<OverlapResiduals>,
}

impl OffsetFit {
    fn new(pair: &Pair, offset: i32) -> Option<Self> {
        let bias = exposure(&pair.reference, &pair.incoming, offset);
        let proposal = pair.fit::<false>(offset, bias, FitGrid::Proposal);
        if proposal.blocks < MIN_INLIER_TILES || 1.0 - proposal.overlap.loss < MIN_RESIDUAL_GAIN {
            return None;
        }
        Some(Self {
            offset,
            bias,
            proposal,
            gradient: OnceCell::new(),
            full: OnceCell::new(),
        })
    }

    fn gradient(&self, pair: &Pair) -> &Fit {
        self.gradient
            .get_or_init(|| pair.fit::<true>(self.offset, [0; 3], FitGrid::Proposal))
    }

    fn full(&self, pair: &Pair, changes: &mut ChangesByBias) -> &OverlapResiduals {
        self.full
            .get_or_init(|| pair.full_overlap(self.offset, self.bias, changes))
    }

    fn compare(
        &self,
        other: &Self,
        pair: &Pair,
        changes: &mut ChangesByBias,
        threshold: f32,
    ) -> f32 {
        if self.offset.abs_diff(other.offset) % 2 == 1
            && (self.bias != [0; 3] || other.bias != [0; 3])
            && let Some(preference) = pair.compare_row_exposure(self.offset, other.offset)
        {
            return preference;
        }
        // A short intersection can lie entirely inside a repaint. First rule out a
        // hypothesis contradicted across its own overlap, even after dropping the worst band.
        let absolute = self
            .proposal
            .overlap
            .separate_preference(&other.proposal.overlap);
        if absolute.abs() >= threshold {
            return absolute;
        }
        let a = self.gradient(pair);
        let b = other.gradient(pair);
        if a.blocks >= MIN_INLIER_TILES && b.blocks >= MIN_INLIER_TILES {
            // Axial gradients also work across exposure changes in a composed reference.
            let gradient = a.overlap.separate_preference(&b.overlap);
            if gradient.abs() >= threshold {
                return gradient;
            }
        }
        let shared = self.proposal.overlap.preference(&other.proposal.overlap);
        if shared.abs() >= threshold {
            return shared;
        }
        let native = self
            .full(pair, changes)
            .compare(other.full(pair, changes), threshold);
        if native.abs() >= threshold {
            native
        } else {
            a.overlap.preference(&b.overlap)
        }
    }
}

// Feature extraction can be retried at a different resolution. Pixels, exposure and
// the shift limit belong to this frame pair, while eligibility is evaluated per pass.
pub(crate) struct RegistrationSearch<'a> {
    pair: Pair<'a>,
    /// Original viewport coordinates for both pixel verification and composition.
    pub(in crate::estimator) active_span: Option<std::ops::Range<u32>>,
    pub(in crate::estimator) limit: i32,
    threshold: f32,
    pixel_offsets: Option<Vec<i32>>,
    verification: VerificationGrid,
    offsets: BTreeMap<i32, Option<OffsetFit>>,
    changes: ChangesByBias,
    repeats: BTreeMap<usize, bool>,
}

impl<'a> RegistrationSearch<'a> {
    pub(crate) fn new(
        reference: &'a Frame,
        previous: &'a Frame,
        incoming: &'a Frame,
        axis: StitchAxis,
        maximum_shift: i32,
        min_confidence: f32,
    ) -> Self {
        let pair = Pair {
            reference: View::native_only(reference, axis),
            raw: View::native_only(previous, axis),
            incoming: View::native_only(incoming, axis),
        };
        Self::from_pair(pair, maximum_shift, min_confidence)
    }

    fn from_pair(pair: Pair<'a>, maximum_shift: i32, min_confidence: f32) -> Self {
        let limit = maximum_shift.min(pair.incoming.height.saturating_sub(1) as i32);
        Self {
            pair,
            active_span: None,
            limit,
            threshold: min_confidence.max(MIN_RESIDUAL_GAIN),
            pixel_offsets: None,
            verification: VerificationGrid::default(),
            offsets: BTreeMap::new(),
            changes: ChangesByBias::new(),
            repeats: BTreeMap::new(),
        }
    }

    pub(in crate::estimator) fn ambiguity(&self) -> Option<[i32; 2]> {
        ambiguity::check(&self.pair.reference, &self.pair.incoming, self.limit)
    }

    // Only remove identical outer rows. A sparse label may be the only thing
    // distinguishing two periods, so sampling a few columns is insufficient.
    fn moving_span(&self) -> std::ops::Range<usize> {
        let a = &self.pair.reference;
        let b = &self.pair.incoming;
        let full = 0..a.height;
        let mut rows = full.clone();
        let Some(first) = rows.find(|&y| !a.same_row(y, b, y)) else {
            return full;
        };
        let last = rows.rfind(|&y| !a.same_row(y, b, y)).unwrap_or(first);
        // Keep the original sampling grid if the margins cost less than a
        // band of evidence. Also avoid promoting a localized animation.
        let extent = last + 1 - first;
        if a.height - extent < a.height.div_ceil(fast::BANDS) || extent < a.height.div_ceil(2) {
            return full;
        }
        first..last + 1
    }

    /// Establish one grid for all pixel checks, including verification of
    /// feature proposals. An exact alias in either view is a terminal tie.
    pub(in crate::estimator) fn prepare(self) -> Result<Self, [i32; 2]> {
        if let Some(offsets) = self.ambiguity() {
            return Err(offsets);
        }
        let span = self.moving_span();
        if span.len() == self.pair.incoming.height {
            return Ok(self);
        }
        let mut cropped = Self::from_pair(
            Pair {
                reference: self.pair.reference.rows(span.clone()),
                raw: self.pair.raw.rows(span.clone()),
                incoming: self.pair.incoming.rows(span.clone()),
            },
            self.limit,
            self.threshold,
        );
        if let Some(offsets) = cropped.ambiguity() {
            return Err(offsets);
        }
        cropped.active_span = Some(span.start as u32..span.end as u32);
        Ok(cropped)
    }

    pub(in crate::estimator) fn match_pixels(
        &mut self,
        reference: ReferenceMode,
        checks: &mut FastMatchDiagnostics,
    ) -> Option<VerifiedMatch> {
        // A narrow scrolling pane must span the original raw viewport.
        if self.active_span.is_some() {
            self.match_either_direction(checks)
                .filter(|m| m.cross_supported)
        } else if reference == ReferenceMode::Viewport {
            self.verification.allow_pane = true;
            let matched = self.match_either_direction(checks);
            self.verification.allow_pane = false;
            matched
        } else {
            self.fast_match(checks).ok()
        }
    }

    fn match_either_direction(
        &mut self,
        checks: &mut FastMatchDiagnostics,
    ) -> Option<VerifiedMatch> {
        // Reversing changes which patches are sampled. Only inconclusive
        // votes merit another proposal, which must pass forward verification.
        match self.fast_match(checks) {
            Ok(verified) => return Some(verified),
            Err(FastCheck::TooFewBands | FastCheck::NoCandidates | FastCheck::ConflictingVotes) => {
            }
            Err(_) => return None,
        }
        let rows = 0..self.pair.incoming.height;
        let mut reverse = Self::from_pair(
            Pair {
                reference: self.pair.incoming.rows(rows.clone()),
                raw: self.pair.incoming.rows(rows.clone()),
                incoming: self.pair.reference.rows(rows),
            },
            self.limit,
            self.threshold,
        );
        reverse.verification.allow_pane = self.verification.allow_pane;
        let mut backward = FastMatchDiagnostics::default();
        let candidate = reverse.fast_match(&mut backward).ok()?;
        let offset = -candidate.overlap.offset;
        let threshold = self.threshold.max(fast::MIN_AGREEMENT);
        let rivals = std::mem::take(&mut self.verification.rivals);
        let fit = self
            .verification
            .verify(&self.pair, offset, [0; 3], threshold)?;
        let mut confidence = candidate.confidence;
        for rival in rivals.into_iter().filter(|&other| other != offset) {
            let other = self.pair.fit::<false>(rival, [0; 3], FitGrid::Verification);
            confidence = confidence.min(fit.overlap.preference(&other.overlap));
            if confidence < threshold {
                return None;
            }
        }
        let verified = VerifiedMatch::new(offset, fit, confidence);
        let matched = self.confirm(verified).ok()?;
        *checks = backward;
        checks.reversed = true;
        Some(matched)
    }

    fn prepare_proposals(&mut self) {
        self.pixel_offsets.get_or_insert_with(|| {
            rayon::join(
                || self.pair.reference.sample(),
                || self.pair.incoming.sample(),
            );
            pixel_proposals(&self.pair.reference, &self.pair.incoming, self.limit)
        });
    }

    pub(in crate::estimator) fn prepare_fallback(&mut self) {
        self.prepare_proposals();
        if self.pair.raw.samples.is_empty() {
            self.pair.raw.sample();
        }
    }

    // An exposure change can make the wrong period match exactly in most
    // patches. Gradient proposals are independent of those votes. Only defer
    // when compensation gives a rival at least as much verified support.
    fn confirm(&mut self, candidate: VerifiedMatch) -> Result<VerifiedMatch, FastCheck> {
        let overlap = candidate.overlap;
        if overlap.alignment_error == 0.0
            || !fast::has_exposure_rival(&self.pair, self.limit, overlap.offset)
        {
            return Ok(candidate);
        }
        self.prepare_proposals();
        let mut compensated_gain = |offset| {
            let bias = exposure(&self.pair.reference, &self.pair.incoming, offset);
            if bias == [0; 3] {
                return None;
            }
            self.verification
                .verify(&self.pair, offset, bias, overlap.residual_gain)
                .map(|fit| 1.0 - fit.overlap.loss)
        };
        let rival = self
            .pixel_offsets
            .as_ref()
            .unwrap()
            .iter()
            .copied()
            .filter(|&d| d != 0 && d != overlap.offset)
            .filter_map(&mut compensated_gain)
            .max_by(f32::total_cmp);
        // Give the proposed shift the same opportunity to explain a repaint.
        if let Some(gain) = rival
            && gain >= compensated_gain(overlap.offset).unwrap_or(overlap.residual_gain)
        {
            return Err(FastCheck::Ambiguous);
        }
        Ok(candidate)
    }

    fn retry<const TOLERANCE: u8>(
        &mut self,
        retry: &mut fast::Retry<TOLERANCE>,
        patches: &fast::EdgePatches,
    ) -> Result<VerifiedMatch, FastCheck> {
        self.prepare_proposals();
        retry
            .evaluate(
                &self.pair,
                self.limit,
                self.threshold,
                &mut self.verification,
                self.pixel_offsets.as_deref().unwrap(),
                patches,
            )
            .and_then(|candidate| self.confirm(candidate))
    }

    pub(in crate::estimator) fn fast_match(
        &mut self,
        checks: &mut FastMatchDiagnostics,
    ) -> Result<VerifiedMatch, FastCheck> {
        fn record(
            check: &mut FastCheck,
            result: Result<VerifiedMatch, FastCheck>,
        ) -> Result<VerifiedMatch, FastCheck> {
            *check = result.as_ref().err().copied().unwrap_or(FastCheck::Matched);
            result
        }

        let exact = record(
            &mut checks.exact,
            fast::exact(
                &self.pair,
                self.limit,
                self.threshold,
                &mut self.verification,
            )
            .and_then(|candidate| self.confirm(candidate)),
        );
        if !matches!(exact, Err(FastCheck::TooFewBands)) {
            return exact;
        }
        // Only insufficient support permits widening the color range or
        // extending the layout. Conflicts and failed verification are final.
        const COLOR_LIMIT: u8 = 8;
        let mut patches = fast::EdgePatches::default();
        let mut edges = fast::Retry::<0>::default();
        let mut color = fast::Retry::<COLOR_LIMIT>::default();
        for (layout, edge_check, color_check) in [
            (fast::Layout::Primary, &mut checks.edges, &mut checks.color),
            (
                fast::Layout::Interleaved,
                &mut checks.interleaved_edges,
                &mut checks.interleaved_color,
            ),
        ] {
            if !patches.extend(&self.pair, layout) {
                *edge_check = FastCheck::TooFewBands;
                continue;
            }
            let estimate = record(edge_check, self.retry(&mut edges, &patches));
            if !matches!(estimate, Err(FastCheck::TooFewBands)) {
                return estimate;
            }
            let estimate = record(color_check, self.retry(&mut color, &patches));
            if !matches!(estimate, Err(FastCheck::TooFewBands)) {
                return estimate;
            }
        }
        Err(FastCheck::TooFewBands)
    }

    pub(crate) fn register(&mut self, features: &[i32]) -> Registration {
        self.prepare_fallback();
        let pair = &self.pair;
        let threshold = self.threshold;
        let active = candidate_shifts(self.pixel_offsets.as_ref().unwrap(), features, self.limit);
        let missing: Vec<_> = active
            .iter()
            .copied()
            .filter(|d| !self.offsets.contains_key(d))
            .collect();
        self.offsets.extend(
            missing
                .into_par_iter()
                .with_min_len(2)
                .map(|d| (d, OffsetFit::new(pair, d)))
                .collect::<Vec<_>>(),
        );

        // A feature-only candidate from the first pass may disappear on retry.
        // Keep its cached evidence out of both the election and the ambiguity checks.
        let mut fits: Vec<_> = active
            .iter()
            .filter_map(|d| self.offsets[d].as_ref())
            .collect();
        let eligible = |fit: &OffsetFit| 1.0 - fit.proposal.overlap.loss >= threshold;
        if !fits.iter().any(|fit| eligible(fit)) {
            return Registration::Unavailable;
        }
        fits.sort_unstable_by(|a, b| {
            a.proposal
                .overlap
                .loss
                .total_cmp(&b.proposal.overlap.loss)
                .then(a.offset.cmp(&b.offset))
        });
        let mut best = fits[0];
        for &fit in fits.iter().skip(1).filter(|fit| eligible(fit)) {
            if fit.compare(best, pair, &mut self.changes, threshold) >= threshold {
                best = fit;
            }
        }
        if !best.proposal.dominant && !best.gradient(pair).dominant {
            return Registration::Unavailable;
        }
        let mut confidence = 1.0 - best.proposal.overlap.loss;
        let mut ambiguous = Vec::new();
        for fit in fits.into_iter().filter(|fit| fit.offset != best.offset) {
            let delta = best.offset.abs_diff(fit.offset) as usize;
            // Even a weaker proposal can give identical predictions on a repeating input.
            if *self.repeats.entry(delta).or_insert_with(|| {
                pair.reference.repeats_at(delta) || pair.incoming.repeats_at(delta)
            }) {
                ambiguous.push(fit.offset);
            } else if eligible(fit) {
                let mut separation = best.compare(fit, pair, &mut self.changes, threshold);
                // Only corroborate the elected displacement. Exact aliases,
                // different periods and exposure changes remain ambiguous.
                if separation.abs() < threshold
                    && delta == 1
                    && best.bias == [0; 3]
                    && fit.bias == [0; 3]
                    && best.offset.signum() == fit.offset.signum()
                {
                    let a = super::overlap(pair.incoming.height, best.offset);
                    let b = super::overlap(pair.incoming.height, fit.offset);
                    let shared = a.start.max(b.start)..a.end.min(b.end);
                    let support = best
                        .full(pair, &mut self.changes)
                        .neighboring_support(fit.full(pair, &mut self.changes), shared);
                    if support >= fast::MIN_AGREEMENT {
                        separation = support;
                    }
                }
                confidence = confidence.min(separation);
                if separation < threshold {
                    ambiguous.push(fit.offset);
                }
            }
        }
        if !ambiguous.is_empty() {
            ambiguous.push(best.offset);
            return Registration::Ambiguous(ambiguous);
        }
        let Some(verified) = self
            .verification
            .verify(pair, best.offset, best.bias, threshold)
        else {
            return Registration::Unavailable;
        };
        if self.active_span.is_some() && !verified.cross_supported {
            return Registration::Unavailable;
        }
        Registration::Verified(VerifiedMatch::new(best.offset, verified, confidence))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::PixelFormat;

    #[test]
    fn only_substantial_fixed_controls_change_the_sampling_grid() {
        let frame = |active: std::ops::Range<usize>| {
            let pixels = (0..192 * 128)
                .map(|i| u8::from(active.contains(&(i / 128)) && i % 128 == 127))
                .collect();
            Frame::new(128, 192, PixelFormat::Gray8, pixels).unwrap()
        };
        let a = frame(0..0);
        for (active, span) in [(4..188, 0..192), (32..160, 32..160), (80..112, 0..192)] {
            let b = frame(active);
            let search = RegistrationSearch::new(&a, &a, &b, StitchAxis::Vertical, 96, 0.65);
            assert_eq!(search.moving_span(), span);
        }
    }

    #[test]
    fn fast_and_full_search_share_data_but_apply_their_own_thresholds() {
        let make = |offset: u32, bias: u8| {
            let pixels = (0..192_u32)
                .flat_map(|y| {
                    (0..192_u32).map(move |x| {
                        let seed = (x ^ ((y + offset) * 143)).wrapping_mul(0x9e37_79b9);
                        ((seed >> 25) as u8) + bias
                    })
                })
                .collect();
            Frame::new(192, 192, PixelFormat::Gray8, pixels).unwrap()
        };
        let reference = make(0, 0);
        let incoming = make(24, 9);
        let mut search = RegistrationSearch::new(
            &reference,
            &reference,
            &incoming,
            StitchAxis::Vertical,
            100,
            0.65,
        );
        assert!(search.fast_match(&mut Default::default()).is_err());
        let proposals = search.pixel_offsets.as_deref().unwrap();
        assert!(proposals.contains(&-24));
        let allocated = proposals.as_ptr();
        assert!(search.pair.raw.samples.is_empty());
        let grid = &mut search.verification;
        assert!(grid.verify(&search.pair, -24, [0; 3], 1.0).is_none());
        assert!(grid.verify(&search.pair, -24, [0; 3], 0.65).is_some());
        assert_eq!(grid.fits.len(), 1);
        assert!(matches!(
            search.register(&[]),
            Registration::Verified(m) if m.overlap.offset == -24
        ));
        assert_eq!(search.pixel_offsets.as_ref().unwrap().as_ptr(), allocated);
        assert_eq!(search.verification.fits.len(), 2);
        assert_eq!(search.verification.fits[&(-24, [9; 3])].error, 0.0);
    }

    #[test]
    fn a_pruned_exposure_rival_can_still_pass_at_its_exact_gain() {
        let make = |start: u32, bias: u8| {
            let pixels = (0..256 * 160)
                .map(|i| {
                    let seed = (i + start * 160).wrapping_mul(0x9e37_79b9);
                    ((seed >> 24) as u8).saturating_add(bias)
                })
                .collect();
            Frame::new(160, 256, PixelFormat::Gray8, pixels).unwrap()
        };
        let a = make(0, 0);
        let b = make(19, 12);
        for (reference, incoming, offset, bias) in [(&a, &b, -19, 11), (&b, &a, 19, -11)] {
            let mut search = RegistrationSearch::new(
                reference,
                reference,
                incoming,
                StitchAxis::Vertical,
                100,
                0.65,
            );
            let pair = &search.pair;
            let grid = &mut search.verification;
            let bias = [bias; 3];
            let full = pair.fit::<false>(offset, bias, FitGrid::Verification);
            let gain = 1.0 - full.overlap.loss;
            assert!(gain > 0.9 && gain < 1.0);
            assert!(grid.verify(pair, offset, bias, 1.0).is_none());
            assert!(grid.fits.is_empty());
            let measured = grid.verify(pair, offset, bias, gain).unwrap();
            assert_eq!(measured.overlap, full.overlap);
        }
    }

    #[test]
    fn a_flat_repaint_leaves_sampling_to_parallel_fallback() {
        let gray =
            |level| Frame::new(192, 192, PixelFormat::Gray8, vec![level; 192 * 192]).unwrap();
        let a = gray(70);
        let b = gray(76);
        let mut search = RegistrationSearch::new(&a, &a, &b, StitchAxis::Vertical, 96, 0.65);
        let mut checks = FastMatchDiagnostics::default();
        assert!(search.fast_match(&mut checks).is_err());
        assert_eq!(checks.edges, FastCheck::TooFewBands);
        assert_eq!(checks.color, FastCheck::Skipped);
        assert!(search.pixel_offsets.is_none());
        assert!(search.verification.fits.is_empty());
    }

    #[test]
    fn retry_uses_only_current_feature_proposals() {
        // A three-line repaint breaks gradient signatures while preserving
        // a strong pixel fit at the true offset. Only a feature proposal can introduce it.
        let frame = |shift: u32| {
            let (width, height) = (96_u32, 128_u32);
            let pixels = (0..height)
                .flat_map(|y| {
                    (0..width).map(move |x| {
                        let seed =
                            (y + shift).wrapping_mul(0x27d4_eb2d) ^ x.wrapping_mul(0x85eb_ca6b_u32);
                        let value =
                            ((seed ^ (seed >> 15)).wrapping_mul(0xc2b2_ae35) >> 24) as u8 & 0xfc;
                        value + if shift == 0 { 0 } else { (y % 3) as u8 }
                    })
                })
                .collect();
            Frame::new(width, height, PixelFormat::Gray8, pixels).unwrap()
        };
        let reference = frame(0);
        let incoming = frame(17);
        let new_search = || {
            RegistrationSearch::new(
                &reference,
                &reference,
                &incoming,
                StitchAxis::Vertical,
                64,
                0.65,
            )
        };
        let mut retry = new_search();
        for features in [&[30][..], &[-17, 30][..], &[30][..], &[-17][..]] {
            let decision = retry.register(features);
            assert_eq!(decision, new_search().register(features));
            if features.contains(&-17) {
                assert!(matches!(
                    decision,
                    Registration::Verified(m) if m.overlap.offset == -17
                ));
            } else {
                assert_eq!(decision, Registration::Unavailable);
            }
        }
    }
}
