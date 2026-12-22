//! Order-sensitive measurements. One CSV row per push after initialization.
//! Recorded positions, visit history and order are never sent to the estimator.
use std::{
    error::Error,
    fs,
    io::{BufWriter, Write},
    path::Path,
    time::Instant,
};

use snow_stitch_images::{Frame, MotionStage, Stitcher, VerticalMotionEstimator};

use super::{decode, discover_corpus};

// Start at the later middle frame for even lengths. Leg k crosses k - 1
// previously seen frames and reaches exactly one new endpoint.
fn alternating(len: usize) -> impl Iterator<Item = usize> {
    let mid = len / 2;
    std::iter::once(mid)
        .take(len)
        .chain((1..len).flat_map(move |leg| {
            (1..=leg).map(move |step| {
                if leg % 2 == 1 {
                    mid + leg / 2 - step
                } else {
                    mid - leg / 2 + step
                }
            })
        }))
}

fn replay(
    frames: &[Frame],
    mut order: impl Iterator<Item = usize>,
    path: &Path,
    isolated: bool,
) -> Result<(), Box<dyn Error>> {
    let mut csv = BufWriter::new(fs::File::create(path)?);
    writeln!(
        csv,
        "step,from,to,revisit,ns,offset,position,growth,reference,stage,exact,edges,color,interleaved_edges,interleaved_color,viewport,reversed"
    )?;
    let mut stitcher = Stitcher::new(Default::default())?;
    let mut prev = order.next().ok_or("empty sequence")?;
    let mut seen = vec![false; frames.len()];
    seen[prev] = true;
    if !isolated {
        stitcher.push(frames[prev].clone())?;
    }
    let mut hits = [0; 2];
    let mut totals = [0; 2];
    let mut steps = 0;
    let mut elapsed = 0;
    for i in order {
        steps += 1;
        let (ns, offset, diagnostics, state) = if isolated {
            let raw = &frames[prev];
            let mut estimator = VerticalMotionEstimator::new(raw.geometry(), Default::default())?;
            let start = Instant::now();
            let result = estimator.estimate(raw, raw, &frames[i])?;
            (
                start.elapsed().as_nanos(),
                result.offset(),
                Some(result.diagnostics),
                None,
            )
        } else {
            let frame = frames[i].clone();
            let start = Instant::now();
            let result = stitcher.push(frame)?.unwrap();
            (
                start.elapsed().as_nanos(),
                result.accepted_offset,
                result.motion_diagnostics,
                Some((
                    result.after.viewport_position,
                    result.growth,
                    result.reference_mode,
                )),
            )
        };
        elapsed += ns;
        let revisit = usize::from(std::mem::replace(&mut seen[i], true));
        totals[revisit] += 1;
        write!(
            csv,
            "{steps},{prev},{i},{revisit},{ns},{},",
            offset.unwrap_or(0)
        )?;
        if let Some((position, growth, reference)) = state {
            write!(csv, "{position},{growth},{reference:?},")?;
        } else {
            write!(csv, ",,Raw,")?;
        }
        if let Some(d) = diagnostics {
            let f = d.fast;
            hits[revisit] += usize::from(d.stage == MotionStage::FastMatch && offset.is_some());
            writeln!(
                csv,
                "{:?},{:?},{:?},{:?},{:?},{:?},{},{}",
                d.stage,
                f.exact,
                f.edges,
                f.color,
                f.interleaved_edges,
                f.interleaved_color,
                f.viewport,
                f.reversed
            )?;
        } else {
            writeln!(csv, "Duplicate,,,,,,,")?;
        }
        prev = i;
    }
    csv.flush()?;
    if !isolated {
        let image = stitcher.finish()?;
        let checksum = image
            .pixels()
            .iter()
            .fold(0xcbf2_9ce4_8422_2325_u64, |hash, value| {
                (hash ^ u64::from(*value)).wrapping_mul(0x100_0000_01b3)
            });
        fs::write(
            path.with_extension("txt"),
            format!("{} {} {checksum:016x}\n", image.width(), image.height()),
        )?;
    }
    println!(
        "{} FastMatch before placement checks, first {}/{}, revisits {}/{}, {:.3} s",
        path.display(),
        hits[0],
        totals[0],
        hits[1],
        totals[1],
        elapsed as f64 / 1e9
    );
    Ok(())
}

pub(super) fn run(mode: &str, input: &Path, output: &Path) -> Result<(), Box<dyn Error>> {
    if !matches!(mode, "all" | "straight" | "alternating" | "pairs") {
        return Err("expected all, straight, alternating or pairs".into());
    }
    fs::create_dir_all(output)?;
    for group in discover_corpus(input, output, None)? {
        let frames = decode(&group.paths)?;
        let path = |suffix: &str| output.join(format!("{}-{suffix}.csv", group.name));
        let range = 0..frames.len();
        if mode == "all" || mode == "straight" {
            replay(&frames, range.clone(), &path("forward"), false)?;
            replay(&frames, range.clone().rev(), &path("reverse"), false)?;
        }
        if mode == "all" || mode == "pairs" {
            replay(&frames, range.clone(), &path("pairs-forward"), true)?;
            replay(&frames, range.rev(), &path("pairs-reverse"), true)?;
        }
        if mode == "all" || mode == "alternating" {
            replay(
                &frames,
                alternating(frames.len()),
                &path("alternating"),
                false,
            )?;
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reverses_after_each_new_frame_and_visits_every_intermediate_frame() {
        assert_eq!(alternating(0).count(), 0);
        assert!(alternating(1).eq([0]));
        assert!(alternating(4).eq([2, 1, 2, 3, 2, 1, 0]));
        assert!(alternating(5).eq([2, 1, 2, 3, 2, 1, 0, 1, 2, 3, 4]));
    }

    #[test]
    fn duplicate_pixels_still_count_as_separate_inputs_and_visits() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("walk.csv");
        let frame = Frame::new(
            128,
            96,
            snow_stitch_images::PixelFormat::Gray8,
            vec![7; 128 * 96],
        )
        .unwrap();
        let frames = vec![frame; 4];
        replay(&frames, alternating(frames.len()), &path, false).unwrap();
        let text = fs::read_to_string(&path).unwrap();
        let mut lines = text.lines();
        let fields = lines.next().unwrap().split(',').count();
        let mut visits = Vec::new();
        for line in lines {
            let columns: Vec<_> = line.split(',').collect();
            assert_eq!(columns.len(), fields);
            assert_eq!(&columns[5..8], ["0", "0", "0"]);
            assert_eq!(columns[9], "Duplicate");
            visits.push((columns[2], columns[3]));
        }
        assert_eq!(
            visits,
            [
                ("1", "0"),
                ("2", "1"),
                ("3", "0"),
                ("2", "1"),
                ("1", "1"),
                ("0", "0")
            ]
        );
        assert!(
            fs::read_to_string(path.with_extension("txt"))
                .unwrap()
                .starts_with("128 96 ")
        );
    }
}
