/// Limited-range BT.709 Cb/Cr in 8-bit code units at an even column of two
/// nonlinear sRGB RGBA8 rows. Mirrors recording_color.hlsl and nv12.metal.
/// Replicate the first column when the left tap lies outside the image.
///
/// # Panics
/// Both rows must contain complete pixels through column `x + 1`.
pub fn left_sited_chroma(rows: [&[u8]; 2], x: usize) -> [f32; 2] {
    let [r, g, b] = [0, 1, 2].map(|c| {
        let sum: u32 = rows
            .iter()
            .map(|row| {
                let sample = |col: usize| u32::from(row[col * 4 + c]);
                sample(x.saturating_sub(1)) + 2 * sample(x) + sample(x + 1)
            })
            .sum();
        sum as f32 / (8.0 * 255.0)
    });
    let y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
    [
        128.0 + 112.0 * (b - y) / (1.0 - 0.0722),
        128.0 + 112.0 * (r - y) / (1.0 - 0.2126),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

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
