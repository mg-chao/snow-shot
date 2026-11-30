#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Record isolated Release benchmark processes and compare paired filter runs."""

import argparse
import csv
import fnmatch
import hashlib
import os
from pathlib import Path
import statistics
import subprocess
import tempfile


METRICS = (
    "p50_ms",
    "p95_ms",
    "peak_rss_bytes",
    "rss_after_bytes",
    "footprint_after_bytes",
    "retained_bytes",
    "retained_source_bytes",
    "retained_pen_atlas_bytes",
    "retained_reference_bytes",
)


def run(binary, *arguments):
    return subprocess.check_output(
        [str(binary.resolve()), *map(str, arguments)],
        env=dict(os.environ, QT_QPA_PLATFORM="offscreen"),
        text=True,
    )


def write_rows(path, rows):
    with path.open("w", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=list(rows[0]))
        writer.writeheader()
        writer.writerows(rows)


def one_sample(binary, scenario, options, scratch, image):
    arguments = ["--scenario", scenario, "--warmup", options.warmup,
                 "--iterations", options.iterations, "--csv", scratch]
    if image is not None:
        arguments.extend(("--image", image))
    run(binary, *arguments)
    with scratch.open(newline="") as source:
        row, = csv.DictReader(source)
    if row.get("format_version") != "3":
        raise SystemExit(f"{binary}: rebuild with filter benchmark CSV format 3")
    return row


def summarize(scenario, samples):
    row = {"scenario": scenario}
    checksums = {"checksum": set(), "alternate_checksum": set()}
    for variant, runs in samples.items():
        for field, values in checksums.items():
            values.update(run[field] for run in runs)
        for metric in METRICS:
            value_type = float if metric.endswith("_ms") else int
            row[f"{variant}_{metric}"] = statistics.median(value_type(run[metric]) for run in runs)
    row["exact_output"] = all(len(values) == 1 for values in checksums.values())
    if "after" in samples:
        before = [float(run["p50_ms"]) for run in samples["before"]]
        after = [float(run["p50_ms"]) for run in samples["after"]]
        paired = [(b - a) / b * 100 for b, a in zip(before, after) if b]
        row["p50_improvement_pct"] = round(statistics.median(paired), 2) if paired else 0
        row["faster_pairs"] = sum(a < b for b, a in zip(before, after))
    return row


def positive(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("expected a positive count")
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("--candidate", type=Path)
    parser.add_argument("--scenario", action="append", help="glob pattern, repeatable")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--warmup", type=positive, default=8)
    parser.add_argument("--iterations", type=positive, default=35)
    parser.add_argument("--repetitions", type=positive, default=5)
    parser.add_argument("--images", action="store_true")
    options = parser.parse_args()

    binaries = {"before": options.before}
    if options.candidate:
        binaries["after"] = options.candidate
    catalog = [line.split()[0] for line in run(options.before, "--list").splitlines()]
    scenarios = [name for name in catalog if not options.scenario or
                 any(fnmatch.fnmatchcase(name, pattern) for pattern in options.scenario)]
    if not scenarios or any(not any(fnmatch.fnmatchcase(name, pattern) for name in catalog)
                            for pattern in options.scenario or ()):
        parser.error("each --scenario pattern must match the benchmark catalog")
    options.output.mkdir(parents=True, exist_ok=True)
    raw = []
    summary = []
    with tempfile.TemporaryDirectory() as directory:
        scratch = Path(directory) / "run.csv"
        for scenario in scenarios:
            samples = {variant: [] for variant in binaries}
            for repetition in range(options.repetitions):
                # Adjacent pairs on otherwise idle hardware, with order reversed every repeat.
                order = list(binaries) if repetition % 2 == 0 else list(reversed(binaries))
                for variant in order:
                    image = None
                    if options.images and repetition == 0:
                        image = options.output / variant / f"{scenario}.png"
                        image.parent.mkdir(exist_ok=True)
                    row = one_sample(binaries[variant], scenario, options, scratch, image)
                    samples[variant].append(row)
                    raw.append({"variant": variant, "repetition": repetition + 1, **row})
            result = summarize(scenario, samples)
            if options.images and options.candidate:
                images = (options.output / variant / f"{scenario}.png" for variant in binaries)
                result["exact_png"] = len({hashlib.sha256(image.read_bytes()).digest()
                                           for image in images}) == 1
            summary.append(result)
            if options.candidate:
                print(f"{scenario:58} {result['p50_improvement_pct']:+7.2f}%  "
                      f"{result['faster_pairs']}/{options.repetitions} faster  "
                      f"pixels={'exact' if result['exact_output'] else 'changed'}", flush=True)
            else:
                print(f"{scenario:58} {result['before_p50_ms']:8.3f} ms", flush=True)
    write_rows(options.output / "samples.csv", raw)
    write_rows(options.output / "summary.csv", summary)
    return 0 if all(row["exact_output"] and row.get("exact_png", True) for row in summary) else 1


if __name__ == "__main__":
    raise SystemExit(main())
