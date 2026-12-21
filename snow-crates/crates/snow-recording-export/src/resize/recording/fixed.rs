//! Exact area reductions with short, repeating footprints. Work on one output
//! row at a time so worker boundaries can fall at any vertical sampling phase.
use super::AreaResizePlan;
use std::arch::x86_64::*;

#[derive(Clone, Copy, Debug)]
pub(super) enum Filter {
    TwoThirds,
    ThreeQuarters,
    OneThird,
}

impl Filter {
    pub(super) fn new(source: (u32, u32), output: (u32, u32)) -> Option<Self> {
        let exact = |n: u64, d: u64| {
            u64::from(source.0) * n == u64::from(output.0) * d
                && u64::from(source.1) * n == u64::from(output.1) * d
        };
        if exact(2, 3) {
            Some(Self::TwoThirds)
        } else if exact(3, 4) {
            Some(Self::ThreeQuarters)
        } else if exact(1, 3) {
            Some(Self::OneThird)
        } else {
            None
        }
    }

    pub(super) fn resize_rows(
        self,
        plan: &AreaResizePlan,
        source: &[u8],
        first_y: usize,
        output: &mut [u8],
    ) {
        let row = |y: usize| &source[y * plan.source_stride..(y + 1) * plan.source_stride];
        for (dy, dst) in output.chunks_exact_mut(plan.x.spans.len() * 4).enumerate() {
            let span = &plan.y.spans[first_y + dy];
            let y = span.first;
            let weight = plan.y.weights[span.weights.start];
            match self {
                Self::TwoThirds => {
                    // The two vertical phases are [2,1] and [1,2].
                    if weight == 2 {
                        two_thirds(row(y), row(y + 1), dst);
                    } else {
                        two_thirds(row(y + 1), row(y), dst);
                    }
                }
                Self::ThreeQuarters => three_quarters(row(y), row(y + 1), weight, dst),
                Self::OneThird => one_third(row(y), row(y + 1), row(y + 2), dst),
            }
        }
    }
}

// The two horizontal footprints are [2,1,0] and [0,1,2]. For a 3:1
// reduction only the low pixel of the [1,1,1] sum is used.
#[inline]
fn horizontal_three<const PAIR: bool>(src: &[u8; 12]) -> __m128i {
    let pixel = |i: usize| i32::from_le_bytes(src[i..i + 4].try_into().unwrap());
    // SAFETY: SSE2 is mandatory on x86-64. All operations are register-only.
    unsafe {
        let ac = _mm_set_epi32(0, 0, pixel(8), pixel(0));
        let ends = _mm_unpacklo_epi8(ac, _mm_setzero_si128());
        let middle = _mm_unpacklo_epi8(_mm_set1_epi32(pixel(4)), _mm_setzero_si128());
        let other = if PAIR {
            ends
        } else {
            _mm_srli_si128::<8>(ends)
        };
        _mm_add_epi16(_mm_add_epi16(ends, other), middle)
    }
}

#[inline]
fn round_ninths(sums: __m128i) -> __m128i {
    // 7282 * 9 = 65536 + 2. For n <= 9*255+4, the error in n*7282/65536
    // is less than 1/9, so the high word is exactly floor(n/9).
    // SAFETY: SSE2 is mandatory on x86-64. All lane sums fit in 16 bits.
    unsafe {
        let n = _mm_add_epi16(sums, _mm_set1_epi16(4));
        let pixels = _mm_mulhi_epu16(n, _mm_set1_epi16(7282));
        _mm_packus_epi16(pixels, pixels)
    }
}

fn two_thirds(heavy: &[u8], light: &[u8], dst: &mut [u8]) {
    for ((a, b), out) in heavy
        .as_chunks::<12>()
        .0
        .iter()
        .zip(light.as_chunks::<12>().0)
        .zip(dst.as_chunks_mut::<8>().0)
    {
        let a = horizontal_three::<true>(a);
        let b = horizontal_three::<true>(b);
        // SAFETY: SSE2 is mandatory on x86-64. Each lane is at most 9*255.
        unsafe {
            let sum = _mm_add_epi16(_mm_add_epi16(a, a), b);
            *out = _mm_cvtsi128_si64(round_ninths(sum)).to_le_bytes();
        }
    }
}

fn one_third(top: &[u8], middle: &[u8], bottom: &[u8], dst: &mut [u8]) {
    for (((a, b), c), out) in top
        .as_chunks::<12>()
        .0
        .iter()
        .zip(middle.as_chunks::<12>().0)
        .zip(bottom.as_chunks::<12>().0)
        .zip(dst.as_chunks_mut::<4>().0)
    {
        let a = horizontal_three::<false>(a);
        let b = horizontal_three::<false>(b);
        let c = horizontal_three::<false>(c);
        // SAFETY: SSE2 is mandatory on x86-64. Each lane is at most 9*255.
        unsafe {
            let sum = _mm_add_epi16(_mm_add_epi16(a, b), c);
            *out = _mm_cvtsi128_si32(round_ninths(sum)).to_le_bytes();
        }
    }
}

fn three_quarters(top: &[u8], bottom: &[u8], weight: u32, dst: &mut [u8]) {
    debug_assert!((1..=3).contains(&weight));
    for ((a, b), out) in top
        .as_chunks::<16>()
        .0
        .iter()
        .zip(bottom.as_chunks::<16>().0)
        .zip(dst.as_chunks_mut::<12>().0)
    {
        // SAFETY: SSE2 is mandatory on x86-64. Each load reads exactly one
        // complete 16-byte chunk, including at the end of an unaligned row.
        // The maximum rounded numerator is 16*255+8.
        unsafe {
            let split = |src: &[u8; 16]| {
                // Put the outside pixels (A,D) and inside pixels (B,C) together.
                let abcd = _mm_loadu_si128(src.as_ptr().cast());
                let adbc = _mm_shuffle_epi32::<0b10_01_11_00>(abcd);
                (
                    _mm_unpacklo_epi8(adbc, _mm_setzero_si128()),
                    _mm_unpackhi_epi8(adbc, _mm_setzero_si128()),
                )
            };
            let (outer_a, inner_a) = split(a);
            let (outer_b, inner_b) = split(b);
            let vertical = |a, b| {
                _mm_add_epi16(
                    _mm_mullo_epi16(a, _mm_set1_epi16(weight as i16)),
                    _mm_mullo_epi16(b, _mm_set1_epi16((4 - weight) as i16)),
                )
            };
            let outer = vertical(outer_a, outer_b);
            let inner = vertical(inner_a, inner_b);
            // Horizontal sums are [3A+B, 2B+2C, C+3D]. Round only here.
            let sides = _mm_add_epi16(_mm_mullo_epi16(outer, _mm_set1_epi16(3)), inner);
            let middle = _mm_add_epi16(inner, _mm_srli_si128::<8>(inner));
            let round = |sum| _mm_srli_epi16::<4>(_mm_add_epi16(sum, _mm_set1_epi16(8)));
            let packed = _mm_packus_epi16(round(sides), round(_mm_add_epi16(middle, middle)));
            let ordered = _mm_shuffle_epi32::<0b11_01_10_00>(packed);
            out[..8].copy_from_slice(&_mm_cvtsi128_si64(ordered).to_le_bytes());
            out[8..]
                .copy_from_slice(&_mm_cvtsi128_si32(_mm_srli_si128::<8>(ordered)).to_le_bytes());
        }
    }
}
