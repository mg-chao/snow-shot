//! Detect exact aliases before either the pixel or feature shortlist can drop a rival.

use super::{LANES, MIN_SUPPORTED_BANDS, View, overlap, source};

// Reuse one changed edge across all shifts of a given sign. Its two rows
// belong to even the shortest overlap, so a mismatch always rules out a shift.
fn anchor(reference: &View, incoming: &View, end: i32) -> (usize, usize) {
    let common = overlap(incoming.height, end);
    let count = (LANES * LANES).min(common.len() - 1);
    let mut fallback = (common.start, 0);
    for row in 0..count {
        let y = common.start + (2 * row + 1) * (common.len() - 1) / (2 * count);
        for lane in 0..LANES {
            let x = lane * incoming.width / LANES;
            let pixel = incoming.native(y, x);
            if pixel != incoming.native(y + 1, x) {
                if pixel != reference.native(y, x) {
                    return (y, x);
                }
                fallback = (y, x);
            }
        }
    }
    fallback
}

// Samples can disprove equality. Absence of texture in these columns says
// nothing about the rest of the image, in particular a narrow scrolling pane.
fn possible(reference: &View, incoming: &View, d: i32) -> bool {
    let rows = overlap(incoming.height, d);
    (0..LANES).all(|band| {
        let y = rows.start + (2 * band + 1) * rows.len() / (2 * LANES);
        let r = source(y, d);
        reference.native(r, incoming.width - 1) == incoming.native(y, incoming.width - 1)
            && (0..LANES).all(|lane| {
                let x = (lane * LANES + band) * incoming.width / (LANES * LANES);
                reference.native(r, x) == incoming.native(y, x)
            })
    })
}

// A translation equates a prefix of one view with a suffix of the other.
// Use the Knuth-Morris-Pratt prefix table on whole visible rows. Following
// suffix links lists every shorter overlap without rescanning a periodic grid
// for each displacement. Each direction takes O(height) row comparisons.
fn exact_shifts(prefix: &View, suffix: &View, limit: i32) -> impl Iterator<Item = i32> + use<> {
    let height = prefix.height;
    let mut links = vec![0; height];
    let extend = |view: &View, y: usize, mut len: usize, links: &[usize]| loop {
        if prefix.same_row(len, view, y) {
            return len + 1;
        }
        if len == 0 {
            return 0;
        }
        len = links[len - 1];
    };
    for y in 1..height {
        links[y] = extend(prefix, y, links[y - 1], &links);
    }
    // Skip the first row to exclude displacement zero.
    let mut matched = 0;
    for y in 1..height {
        matched = extend(suffix, y, matched, &links);
    }
    let minimum = (height - limit as usize).max(MIN_SUPPORTED_BANDS);
    std::iter::from_fn(move || {
        if matched < minimum {
            return None;
        }
        let shift = height - matched;
        matched = links[matched - 1];
        Some(shift as i32)
    })
}

pub(super) fn check(reference: &View, incoming: &View, limit: i32) -> Option<[i32; 2]> {
    // Most pairs have at most one possible shift. Keep this path allocation-free.
    let limit = limit.min(incoming.height.saturating_sub(MIN_SUPPORTED_BANDS) as i32);
    if limit <= 0 {
        return None;
    }
    let mut candidates = [-1, 1].into_iter().flat_map(|sign| {
        let (y, x) = anchor(reference, incoming, sign * limit);
        let first = incoming.native(y, x);
        let second = incoming.native(y + 1, x);
        (1..=limit).map(move |step| step * sign).filter(move |&d| {
            let r = source(y, d);
            reference.native(r, x) == first
                && reference.native(r + 1, x) == second
                && possible(reference, incoming, d)
        })
    });
    candidates.nth(1)?;

    let mut exact = exact_shifts(incoming, reference, limit)
        .map(|step| -step)
        .chain(exact_shifts(reference, incoming, limit));
    let first = exact.next()?;
    let second = exact.next()?;

    // A blank strip can match exactly without supporting motion. Prefix counts
    // let all overlaps query texture and distributed change across the full width.
    let height = incoming.height;
    let mut changes = vec![0; height + 1];
    let mut edges = vec![0; height + 1];
    for y in 0..height {
        changes[y + 1] = changes[y] + usize::from(!incoming.same_row(y, reference, y));
        edges[y + 1] = edges[y] + usize::from(y > 0 && !incoming.same_row(y, incoming, y - 1));
    }
    let mut supported = [first, second].into_iter().chain(exact).filter(|&d| {
        let rows = overlap(height, d);
        let boundary = |band| rows.start + band * rows.len() / LANES;
        edges[rows.end] > edges[rows.start + 1]
            && (0..LANES)
                .filter(|&band| changes[boundary(band + 1)] > changes[boundary(band)])
                .count()
                >= MIN_SUPPORTED_BANDS
    });
    Some([supported.next()?, supported.next()?])
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{Frame, PixelFormat, StitchAxis};

    #[test]
    fn prefix_search_matches_exhaustive_visible_overlaps() {
        // Exhaust all pairs of eight-row binary sequences, including constant
        // and overlapping periodic runs. Alpha differs at every displacement.
        for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
            let (width, height) = match axis {
                StitchAxis::Vertical => (1, 8),
                StitchAxis::Horizontal => (8, 1),
            };
            let frames: Vec<_> = (0..=u8::MAX)
                .map(|bits| {
                    let pixels = (0..8).flat_map(|y| [0, 0, (bits >> y) & 1, y]).collect();
                    Frame::new(width, height, PixelFormat::Rgba8, pixels).unwrap()
                })
                .collect();
            for (a, prefix) in frames.iter().enumerate() {
                let prefix = View::native_only(prefix, axis);
                for (b, suffix) in frames.iter().enumerate() {
                    let suffix = View::native_only(suffix, axis);
                    let expected = (1..=8 - MIN_SUPPORTED_BANDS)
                        .filter(|&d| a & (255 >> d) == b >> d)
                        .map(|d| d as i32);
                    assert!(
                        exact_shifts(&prefix, &suffix, 7).eq(expected),
                        "{axis:?} {a} {b}"
                    );
                }
            }
        }
    }
}
