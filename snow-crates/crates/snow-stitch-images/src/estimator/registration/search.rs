use std::{cell::OnceCell, collections::BTreeMap};

use crate::{FastCheck, FastMatchDiagnostics};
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
    limit: i32,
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
        let limit = maximum_shift.min(pair.incoming.height.saturating_sub(1) as i32);
        Self {
            pair,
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
    ) -> Option<VerifiedMatch> {
        fn record(
            check: &mut FastCheck,
            result: Result<VerifiedMatch, FastCheck>,
        ) -> Option<VerifiedMatch> {
            *check = result.as_ref().err().copied().unwrap_or(FastCheck::Matched);
            result.ok()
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
        if checks.exact != FastCheck::TooFewBands {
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
            if *edge_check != FastCheck::TooFewBands {
                return estimate;
            }
            let estimate = record(color_check, self.retry(&mut color, &patches));
            if *color_check != FastCheck::TooFewBands {
                return estimate;
            }
        }
        None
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
                let separation = best.compare(fit, pair, &mut self.changes, threshold);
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
        Registration::Verified(VerifiedMatch::new(best.offset, verified, confidence))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::PixelFormat;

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
        assert!(search.fast_match(&mut Default::default()).is_none());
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
    fn a_flat_repaint_leaves_sampling_to_parallel_fallback() {
        let gray =
            |level| Frame::new(192, 192, PixelFormat::Gray8, vec![level; 192 * 192]).unwrap();
        let a = gray(70);
        let b = gray(76);
        let mut search = RegistrationSearch::new(&a, &a, &b, StitchAxis::Vertical, 96, 0.65);
        let mut checks = FastMatchDiagnostics::default();
        assert!(search.fast_match(&mut checks).is_none());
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
