use crate::{Frame, StitchAxis, StitchError};

pub fn band_height(viewport_height: u32, shift: u32) -> Result<u32, StitchError> {
    let quarter_plus_shift =
        (viewport_height / 4)
            .checked_add(shift)
            .ok_or(StitchError::Arithmetic {
                operation: "calculating repaint band",
            })?;
    let band = (viewport_height / 2).max(quarter_plus_shift);
    if band > viewport_height {
        return Err(StitchError::CheckedCrop {
            x: 0,
            y: 0,
            width: 1,
            height: band,
            image_width: 1,
            image_height: viewport_height,
        });
    }
    Ok(band)
}

fn validate_pair(old: &Frame, incoming: &Frame) -> Result<(), StitchError> {
    if old.width() != incoming.width() || old.pixel_format() != incoming.pixel_format() {
        return Err(StitchError::InvalidFrame {
            message: format!(
                "cannot compose {} with {}",
                old.geometry(),
                incoming.geometry()
            ),
        });
    }
    Ok(())
}

pub fn append_and_repaint(
    old: &Frame,
    incoming: &Frame,
    growth: u32,
) -> Result<Frame, StitchError> {
    validate_pair(old, incoming)?;
    let viewport_height = incoming.height();
    let band = band_height(viewport_height, growth)?;
    let overlap = band.checked_sub(growth).ok_or(StitchError::Arithmetic {
        operation: "calculating append overlap",
    })?;
    let old_end = old
        .height()
        .checked_sub(overlap)
        .ok_or(StitchError::CheckedCrop {
            x: 0,
            y: 0,
            width: old.width(),
            height: overlap,
            image_width: old.width(),
            image_height: old.height(),
        })?;
    let incoming_start = viewport_height
        .checked_sub(band)
        .ok_or(StitchError::Arithmetic {
            operation: "calculating incoming append band",
        })?;
    Frame::from_row_ranges(
        old.width(),
        old.pixel_format(),
        &[
            (old, 0..old_end),
            (incoming, incoming_start..viewport_height),
        ],
    )
}

#[cfg(test)]
pub(crate) fn append_and_repaint_in_place(
    old: &mut Frame,
    incoming: &Frame,
    growth: u32,
) -> Result<(), StitchError> {
    validate_pair(old, incoming)?;
    let viewport_height = incoming.height();
    let band = band_height(viewport_height, growth)?;
    let overlap = band.checked_sub(growth).ok_or(StitchError::Arithmetic {
        operation: "calculating append overlap",
    })?;
    let old_end = old
        .height()
        .checked_sub(overlap)
        .ok_or(StitchError::CheckedCrop {
            x: 0,
            y: 0,
            width: old.width(),
            height: overlap,
            image_width: old.width(),
            image_height: old.height(),
        })?;
    let incoming_start = viewport_height
        .checked_sub(band)
        .ok_or(StitchError::Arithmetic {
            operation: "calculating incoming append band",
        })?;
    let width = old.width();
    let pixel_format = old.pixel_format();
    let row_len = usize::try_from(width)
        .ok()
        .and_then(|value| value.checked_mul(pixel_format.channels() as usize))
        .ok_or(StitchError::Arithmetic {
            operation: "calculating packed row length",
        })?;
    let retained_len = (old_end as usize)
        .checked_mul(row_len)
        .ok_or(StitchError::Arithmetic {
            operation: "calculating retained append length",
        })?;
    let incoming_start =
        (incoming_start as usize)
            .checked_mul(row_len)
            .ok_or(StitchError::Arithmetic {
                operation: "calculating incoming append byte offset",
            })?;
    let final_height = old
        .height()
        .checked_add(growth)
        .ok_or(StitchError::Arithmetic {
            operation: "calculating appended height",
        })?;
    let final_len =
        (final_height as usize)
            .checked_mul(row_len)
            .ok_or(StitchError::Arithmetic {
                operation: "calculating appended buffer length",
            })?;
    let incoming_pixels = incoming.pixels();
    old.pixels_mut().truncate(retained_len);
    old.pixels_mut()
        .extend_from_slice(&incoming_pixels[incoming_start..]);
    debug_assert_eq!(old.pixels().len(), final_len);
    old.set_height(final_height);
    Ok(())
}

pub fn prepend_and_repaint(
    old: &Frame,
    incoming: &Frame,
    growth: u32,
) -> Result<Frame, StitchError> {
    validate_pair(old, incoming)?;
    let band = band_height(incoming.height(), growth)?;
    let old_start = band.checked_sub(growth).ok_or(StitchError::Arithmetic {
        operation: "calculating prepend overlap",
    })?;
    Frame::from_row_ranges(
        old.width(),
        old.pixel_format(),
        &[(incoming, 0..band), (old, old_start..old.height())],
    )
}

#[cfg(test)]
pub(crate) fn prepend_and_repaint_in_place(
    old: &mut Frame,
    incoming: &Frame,
    growth: u32,
) -> Result<(), StitchError> {
    validate_pair(old, incoming)?;
    let band = band_height(incoming.height(), growth)?;
    let old_start = band.checked_sub(growth).ok_or(StitchError::Arithmetic {
        operation: "calculating prepend overlap",
    })?;
    let width = old.width();
    let pixel_format = old.pixel_format();
    let row_len = usize::try_from(width)
        .ok()
        .and_then(|value| value.checked_mul(pixel_format.channels() as usize))
        .ok_or(StitchError::Arithmetic {
            operation: "calculating packed row length",
        })?;
    let incoming_len = (band as usize)
        .checked_mul(row_len)
        .ok_or(StitchError::Arithmetic {
            operation: "calculating incoming prepend length",
        })?;
    let old_start = (old_start as usize)
        .checked_mul(row_len)
        .ok_or(StitchError::Arithmetic {
            operation: "calculating retained prepend byte offset",
        })?;
    let original_len = old.pixels().len();
    let final_height = old
        .height()
        .checked_add(growth)
        .ok_or(StitchError::Arithmetic {
            operation: "calculating prepended height",
        })?;
    let final_len =
        (final_height as usize)
            .checked_mul(row_len)
            .ok_or(StitchError::Arithmetic {
                operation: "calculating prepended buffer length",
            })?;
    old.pixels_mut().resize(final_len, 0);
    old.pixels_mut()
        .copy_within(old_start..original_len, incoming_len);
    old.pixels_mut()[..incoming_len].copy_from_slice(&incoming.pixels()[..incoming_len]);
    old.set_height(final_height);
    Ok(())
}

/// Shift the retained part of the reference and repaint the exposed band.
/// Offsets use the estimator's sign convention (negative appends, positive prepends).
/// Return the band size in pixels along the scroll axis.
pub(crate) fn synthesize_reference(
    reference: &mut Frame,
    incoming: &Frame,
    axis: StitchAxis,
    offset: i32,
) -> Result<u32, StitchError> {
    if reference.geometry() != incoming.geometry() || reference.pixels().is_empty() {
        return Err(StitchError::InvalidFrame {
            message: format!(
                "cannot compose reference {} with {}",
                reference.geometry(),
                incoming.geometry()
            ),
        });
    }
    let extent = axis.primary_extent(reference.width(), reference.height());
    let shift = offset.unsigned_abs();
    let band = band_height(extent, shift)?;

    // A vertical shift moves whole rows in one contiguous buffer. A horizontal
    // shift applies the same ranges independently within each packed row.
    // Frame construction validates the buffer size. The band calculation
    // guarantees shift <= band <= extent, so all byte ranges fit that buffer.
    let channels = reference.pixel_format().channels() as usize;
    let row_bytes = reference.width() as usize * channels;
    let (span, unit) = match axis {
        StitchAxis::Vertical => (reference.pixels().len(), row_bytes),
        StitchAxis::Horizontal => (row_bytes, channels),
    };
    let shift_bytes = shift as usize * unit;
    let repaint = band as usize * unit;
    let keep = span - repaint;
    let (start, destination, exposed) = if offset < 0 {
        (shift_bytes, 0, keep..span)
    } else {
        (repaint - shift_bytes, repaint, 0..repaint)
    };
    let retained = start..start + keep;

    // The incoming lease already contains the entire new reference when all
    // retained bytes match, including alpha. Avoid detaching the old buffer.
    if incoming.has_shared_pixels()
        && reference
            .pixels()
            .chunks_exact(span)
            .zip(incoming.pixels().chunks_exact(span))
            .all(|(old, new)| old[retained.clone()] == new[destination..destination + keep])
    {
        *reference = incoming.clone();
    } else {
        for (old, new) in reference
            .pixels_mut()
            .chunks_exact_mut(span)
            .zip(incoming.pixels().chunks_exact(span))
        {
            old.copy_within(retained.clone(), destination);
            old[exposed.clone()].copy_from_slice(&new[exposed.clone()]);
        }
    }
    Ok(band)
}

#[cfg(test)]
mod tests {
    use proptest::prelude::*;

    use super::*;
    use crate::PixelFormat;

    // Independent pixel-by-pixel oracle for both axes, with no overlapping copies.
    fn expected_reference(
        reference: &Frame,
        incoming: &Frame,
        axis: StitchAxis,
        offset: i32,
    ) -> Frame {
        let (width, height) = (reference.width(), reference.height());
        let channels = reference.pixel_format().channels() as usize;
        let extent = axis.primary_extent(width, height);
        let band = band_height(extent, offset.unsigned_abs()).unwrap();
        let mut expected = incoming.clone();
        for y in 0..height {
            for x in 0..width {
                let along = match axis {
                    StitchAxis::Vertical => y,
                    StitchAxis::Horizontal => x,
                };
                if (offset < 0 && along >= extent - band) || (offset > 0 && along < band) {
                    continue;
                }
                let (source_x, source_y) = match axis {
                    StitchAxis::Vertical => (x, y.checked_add_signed(-offset).unwrap()),
                    StitchAxis::Horizontal => (x.checked_add_signed(-offset).unwrap(), y),
                };
                let from = (source_y * width + source_x) as usize * channels;
                let to = (y * width + x) as usize * channels;
                expected.pixels_mut()[to..to + channels]
                    .copy_from_slice(&reference.pixels()[from..from + channels]);
            }
        }
        expected
    }

    fn rows(values: &[u8]) -> Frame {
        Frame::new(1, values.len() as u32, PixelFormat::Gray8, values.to_vec()).unwrap()
    }

    #[test]
    fn append_matches_specification_example() {
        let old = rows(&[10, 11, 12, 13]);
        let incoming = rows(&[100, 101, 102, 103]);
        assert_eq!(
            append_and_repaint(&old, &incoming, 2).unwrap().pixels(),
            &[10, 11, 12, 101, 102, 103]
        );
    }

    #[test]
    fn prepend_matches_specification_example() {
        let old = rows(&[10, 11, 12, 13]);
        let incoming = rows(&[100, 101, 102, 103]);
        assert_eq!(
            prepend_and_repaint(&old, &incoming, 1).unwrap().pixels(),
            &[100, 101, 11, 12, 13]
        );
    }

    #[test]
    fn append_reference_matches_specification_example() {
        let mut reference = rows(&[10, 11, 12, 13, 14, 15, 16, 17]);
        let incoming = rows(&[100, 101, 102, 103, 104, 105, 106, 107]);
        synthesize_reference(&mut reference, &incoming, StitchAxis::Vertical, -3).unwrap();
        assert_eq!(reference.pixels(), &[13, 14, 15, 103, 104, 105, 106, 107]);
    }

    #[test]
    fn prepend_reference_matches_specification_example() {
        let mut reference = rows(&[10, 11, 12, 13, 14, 15, 16, 17]);
        let incoming = rows(&[100, 101, 102, 103, 104, 105, 106, 107]);
        synthesize_reference(&mut reference, &incoming, StitchAxis::Vertical, 3).unwrap();
        assert_eq!(reference.pixels(), &[100, 101, 102, 103, 104, 12, 13, 14]);
    }

    #[test]
    fn in_place_composition_matches_allocating_composition() {
        let old = rows(&[10, 11, 12, 13, 14, 15]);
        let incoming = rows(&[100, 101, 102, 103]);

        let expected = append_and_repaint(&old, &incoming, 2).unwrap();
        let mut actual = old.clone();
        append_and_repaint_in_place(&mut actual, &incoming, 2).unwrap();
        assert_eq!(actual, expected);

        let expected = prepend_and_repaint(&old, &incoming, 2).unwrap();
        let mut actual = old;
        prepend_and_repaint_in_place(&mut actual, &incoming, 2).unwrap();
        assert_eq!(actual, expected);
    }

    #[test]
    fn shared_reference_reuses_only_an_exact_retained_band() {
        use std::sync::Arc;
        for (axis, width, height) in [(StitchAxis::Vertical, 1, 8), (StitchAxis::Horizontal, 8, 3)]
        {
            let pixels = |start: u8| {
                (start..start + 8)
                    .flat_map(|v| [v, v, v, 255])
                    .collect::<Vec<_>>()
                    .repeat(if axis == StitchAxis::Vertical {
                        1
                    } else {
                        height as usize
                    })
            };
            for (offset, first, next) in [(-2, 0, 2), (2, 2, 0)] {
                let original =
                    Frame::new(width, height, PixelFormat::Rgba8, pixels(first)).unwrap();
                for mismatch in [false, true] {
                    let mut bytes = pixels(next);
                    if mismatch {
                        // Change only alpha in the retained half of the last block.
                        let block = bytes.last_chunk_mut::<32>().unwrap();
                        block[if offset < 0 { 3 } else { 31 }] = 0;
                    }
                    let incoming = Frame::from_shared_buffer(
                        width,
                        height,
                        PixelFormat::Rgba8,
                        Arc::new(bytes),
                    )
                    .unwrap();
                    let mut actual = original.clone();
                    let expected = expected_reference(&original, &incoming, axis, offset);
                    assert_eq!(
                        synthesize_reference(&mut actual, &incoming, axis, offset).unwrap(),
                        4
                    );
                    assert_eq!(actual, expected);
                    assert_eq!(std::ptr::eq(actual.pixels(), incoming.pixels()), !mismatch);
                    actual.pixels_mut()[0] ^= 1;
                    assert_ne!(actual.pixels()[0], expected.pixels()[0]);
                    assert_eq!(incoming.pixels()[0], next);
                }
            }
        }
    }

    proptest! {
        #[test]
        fn in_place_references_match_source_pixels(
            extent in 5_u32..300,
            cross in 1_u32..10,
            ratio in 1_u32..=60,
        ) {
            let shift = (extent * ratio / 100) as i32;
            prop_assume!(shift > 0);
            for format in [PixelFormat::Gray8, PixelFormat::Rgb8, PixelFormat::Rgba8] {
                let length = (extent * cross * format.channels()) as usize;
                for (axis,width,height) in [(StitchAxis::Horizontal,extent,cross),(StitchAxis::Vertical,cross,extent)] {
                    let reference = Frame::new(width, height, format,
                        (0..length).map(|i| i as u8).collect()).unwrap();
                    let incoming = Frame::new(width, height, format,
                        (0..length).map(|i| (i as u8).wrapping_add(71)).collect()).unwrap();
                    for offset in [-shift,shift] {
                        let expected = expected_reference(&reference, &incoming, axis, offset);
                        let mut actual = reference.clone();
                        let pointer = actual.pixels().as_ptr();
                        synthesize_reference(&mut actual, &incoming, axis, offset).unwrap();
                        prop_assert_eq!(actual.pixels().as_ptr(), pointer);
                        prop_assert_eq!(actual, expected);
                    }
                }
            }
        }

        #[test]
        fn legal_compositions_preserve_dimensions(
            height in 5_u32..500,
            old_extra in 0_u32..500,
            ratio_numerator in 1_u32..=60,
        ) {
            let shift = ((u64::from(height) * u64::from(ratio_numerator)) / 100) as u32;
            prop_assume!(shift > 0);
            let old_height = height + old_extra;
            let old = rows(&vec![1; old_height as usize]);
            let incoming = rows(&vec![2; height as usize]);
            let appended = append_and_repaint(&old, &incoming, shift).unwrap();
            let prepended = prepend_and_repaint(&old, &incoming, shift).unwrap();
            let mut append_reference = incoming.clone();
            let mut prepend_reference = incoming.clone();
            synthesize_reference(&mut append_reference, &incoming, StitchAxis::Vertical, -(shift as i32)).unwrap();
            synthesize_reference(&mut prepend_reference, &incoming, StitchAxis::Vertical, shift as i32).unwrap();
            prop_assert_eq!(appended.height(), old_height + shift);
            prop_assert_eq!(prepended.height(), old_height + shift);
            prop_assert_eq!(append_reference.height(), height);
            prop_assert_eq!(prepend_reference.height(), height);

            let mut appended_in_place = old.clone();
            append_and_repaint_in_place(&mut appended_in_place, &incoming, shift).unwrap();
            prop_assert_eq!(appended_in_place, appended);

            let mut prepended_in_place = old;
            prepend_and_repaint_in_place(&mut prepended_in_place, &incoming, shift).unwrap();
            prop_assert_eq!(prepended_in_place, prepended);
        }
    }
}
