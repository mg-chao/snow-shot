//! Native keycap geometry in pixels at unit scale, shared by all text adapters.
pub const HEIGHT: u32 = 64;
pub const FONT_SIZE: f32 = 32.0;
pub const COUNT_SCALE: f32 = 0.72;
pub const PADDING: u32 = 20;
pub const COUNT_GAP: u32 = 8;

/// The optional second run and the pixel budget for the entire keycap.
/// Native layout drops the count before rasterization if the two runs do not fit.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct InlineCount<'a> {
    pub text: &'a str,
    pub max_width: u32,
}

/// Measure each run at FONT_SIZE and compact it independently. Scaling after
/// fitting keeps the count at its original size regardless of the shortcut.
pub fn fit(measured: f32, text_scale: f32) -> (u32, f32) {
    let measured = measured.max(1.0);
    let content = if measured <= FONT_SIZE {
        measured
    } else {
        FONT_SIZE * (measured / FONT_SIZE).powf(0.85)
    };
    (
        (content * text_scale).ceil() as u32 + 2 * PADDING,
        FONT_SIZE * content / measured * text_scale,
    )
}

/// Both run boxes include padding. Overlap their inner padding so only the
/// small gap separates the glyphs, with one outer inset on either side.
pub fn count_offset(label_width: u32) -> u32 {
    label_width - 2 * PADDING + COUNT_GAP
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn short_legends_keep_font_size_and_long_legends_compact() {
        assert_eq!(fit(24.0, 1.0), (64, 32.0));
        assert_eq!(fit(32.0, 1.0), (72, 32.0));
        let (width, font) = fit(128.0, 1.0);
        assert_eq!(width, 144);
        assert!(font < FONT_SIZE);
        assert!((128.0 * font / FONT_SIZE + 40.0 - width as f32).abs() < 1.0);
    }

    #[test]
    fn inline_count_keeps_its_fitted_size_and_one_gap() {
        for measured in [24.0, 48.0, 96.0] {
            let (width, font) = fit(measured, COUNT_SCALE);
            assert_eq!(font, fit(measured, 1.0).1 * 0.72);
            for label in [20.0, 125.0, 400.0] {
                let (label_width, _) = fit(label, 1.0);
                let start = count_offset(label_width);
                assert_eq!(start + PADDING - (label_width - PADDING), 8);
                assert_eq!(
                    start + width,
                    label_width + 8 + (measured * font / FONT_SIZE).ceil() as u32
                );
            }
        }
    }
}
