use crate::{Frame, StitchError, TiledCanvas, tiled_canvas::CanvasEdge};

fn band_height(viewport_height: u32, growth: u32) -> Result<u32, StitchError> {
    if growth > viewport_height {
        return Err(StitchError::CheckedCrop {
            x: 0,
            y: 0,
            width: 1,
            height: growth,
            image_width: 1,
            image_height: viewport_height,
        });
    }
    // Large legal shifts can leave less than a quarter viewport of overlap.
    let preferred = growth.saturating_add(viewport_height / 4);
    Ok(preferred.clamp(viewport_height / 2, viewport_height))
}

/// Paint just the growing edge. The seam must lie inside the moving content
/// of both captures. After a reversal the shift can exceed the new growth.
pub(crate) fn compose(
    canvas: &mut TiledCanvas,
    incoming: &Frame,
    offset: i32,
    growth: u32,
    moving_span: Option<std::ops::Range<u32>>,
) -> Result<u32, StitchError> {
    let _perf = crate::perf::Scope::new(crate::perf::Stage::CanvasComposition);
    let extent = canvas
        .axis()
        .primary_extent(incoming.width(), incoming.height());
    let shift = offset.unsigned_abs();
    let mut band = band_height(extent, growth)?;
    if let Some(span) = moving_span {
        debug_assert!(growth <= shift && shift <= span.end - span.start && span.end <= extent);
        band = if offset < 0 {
            band.clamp(extent - span.end + shift, extent - span.start)
        } else {
            band.clamp(span.start + shift, span.end)
        };
    }
    let (edge, strip) = if offset < 0 {
        (CanvasEdge::End, extent - band..extent)
    } else {
        (CanvasEdge::Start, 0..band)
    };
    canvas.replace_edge(edge, incoming, strip, band - growth)?;
    Ok(band)
}

#[cfg(test)]
mod tests {
    use proptest::prelude::*;

    use super::*;
    use crate::{PixelFormat, StitchAxis};

    fn repaint(axis: StitchAxis, old: &[u8], incoming: &[u8], offset: i32, growth: u32) -> Frame {
        let strip = |values: &[u8]| {
            let extent = values.len() as u32;
            let (width, height) = match axis {
                StitchAxis::Vertical => (1, extent),
                StitchAxis::Horizontal => (extent, 1),
            };
            Frame::new(width, height, PixelFormat::Gray8, values.to_vec()).unwrap()
        };
        let mut canvas = TiledCanvas::new_for_axis(strip(old), axis).unwrap();
        compose(&mut canvas, &strip(incoming), offset, growth, None).unwrap();
        canvas.materialize().unwrap()
    }

    #[test]
    fn append_matches_specification_example() {
        let appended = repaint(
            StitchAxis::Vertical,
            &[10, 11, 12, 13],
            &[100, 101, 102, 103],
            -2,
            2,
        );
        assert_eq!(appended.pixels(), &[10, 11, 12, 101, 102, 103]);
    }

    #[test]
    fn prepend_matches_specification_example() {
        let prepended = repaint(
            StitchAxis::Vertical,
            &[10, 11, 12, 13],
            &[100, 101, 102, 103],
            1,
            1,
        );
        assert_eq!(prepended.pixels(), &[100, 101, 11, 12, 13]);
    }

    #[test]
    fn repaint_never_exceeds_the_viewport() {
        assert_eq!(band_height(256, 200).unwrap(), 256);
        assert!(band_height(256, 257).is_err());
        assert_eq!(band_height(u32::MAX, u32::MAX).unwrap(), u32::MAX);
    }

    proptest! {
        #[test]
        fn tiled_repaint_matches_packed_strips(
            extent in 5_usize..500,
            covered in 0_usize..500,
            ratio in 1_usize..=90,
        ) {
            let shift = extent * ratio / 100;
            prop_assume!(shift > 0);
            let growth = shift - covered.min(shift / 2);
            let old: Vec<_> = (0..extent + covered).map(|y| y as u8).collect();
            let incoming: Vec<_> = (0..extent).map(|y| !(y as u8)).collect();
            let band = (extent / 2).max(extent / 4 + growth).min(extent);
            let overlap = band - growth;
            let appended = [&old[..old.len() - overlap], &incoming[extent - band..]].concat();
            let prepended = [&incoming[..band], &old[overlap..]].concat();
            for axis in [StitchAxis::Vertical, StitchAxis::Horizontal] {
                for (offset, expected) in [(-(shift as i32), &appended), (shift as i32, &prepended)] {
                    let actual = repaint(axis, &old, &incoming, offset, growth as u32);
                    prop_assert_eq!(actual.pixels(), expected.as_slice());
                }
            }
        }
    }
}
