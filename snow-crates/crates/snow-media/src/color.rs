/// Limited-range BT.709 Cb/Cr in 8-bit code units at an even column of two
/// nonlinear sRGB RGBA8 rows. Mirrors recording_color.hlsl and nv12.metal.
/// Replicate the first column when the left tap lies outside the image.
///
/// # Panics
/// Both rows must contain complete pixels through column `x + 1`.
pub fn left_sited_chroma(rows: [&[u8]; 2], x: usize) -> [f32; 2] {
    let rgb = [0, 1, 2].map(|c| {
        let sum: u32 = rows
            .iter()
            .map(|row| {
                let sample = |col: usize| u32::from(row[col * 4 + c]);
                sample(x.saturating_sub(1)) + 2 * sample(x) + sample(x + 1)
            })
            .sum();
        sum as f32 / (8.0 * 255.0)
    });
    let [_, cb, cr] = limited_bt709(rgb);
    [cb, cr]
}

/// Convert nonlinear RGB in 0..=1 to limited-range BT.709 Y, Cb and Cr code values.
pub fn limited_bt709([r, g, b]: [f32; 3]) -> [f32; 3] {
    let y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
    [
        16.0 + 219.0 * y,
        128.0 + 112.0 * (b - y) / (1.0 - 0.0722),
        128.0 + 112.0 * (r - y) / (1.0 - 0.2126),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn limited_bt709_maps_black_white_and_primaries_to_video_levels() {
        for (rgb, yuv) in [
            ([0.0, 0.0, 0.0], [16, 128, 128]),
            ([1.0, 1.0, 1.0], [235, 128, 128]),
            ([1.0, 0.0, 0.0], [63, 102, 240]),
            ([0.0, 1.0, 0.0], [173, 42, 26]),
            ([0.0, 0.0, 1.0], [32, 240, 118]),
        ] {
            assert_eq!(limited_bt709(rgb).map(|c| c.round() as u8), yuv);
        }
    }

    #[test]
    fn left_sited_chroma_replicates_the_border_and_shares_odd_strokes() {
        let row = [
            [0, 0, 255, 255],
            [255, 0, 0, 255],
            [255, 0, 0, 255],
            [0, 0, 255, 255],
            [255, 0, 0, 255],
            [255, 0, 0, 255],
        ]
        .concat();
        for (x, expected) in [(0, [206, 148]), (2, [137, 209]), (4, [137, 209])] {
            assert_eq!(
                left_sited_chroma([&row, &row], x).map(|c| c.round() as u8),
                expected
            );
        }
    }
}
