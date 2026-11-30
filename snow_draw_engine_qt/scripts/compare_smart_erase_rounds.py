#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compare paired Release runs, rendered patches, and composites from Smart Erase."""

import argparse
import csv
import hashlib
import math
import os
from pathlib import Path
from statistics import median
import subprocess

from compare_filter_rounds import positive, write_rows


def sample(binary, scenario, options, output):
    command = [str(binary.resolve()), "--scenario", scenario,
               "--warmup", str(options.warmup), "--repeat", str(options.iterations)]
    if output is not None:
        command.append(str(output))
    result = subprocess.run(command, capture_output=True, text=True,
                            env=dict(os.environ, QT_QPA_PLATFORM="offscreen"))
    if result.returncode:
        raise SystemExit(f"{binary} failed on {scenario}:\n{result.stderr}")
    rows = list(csv.DictReader(result.stdout.splitlines()))
    if len(rows) != options.iterations:
        raise SystemExit(f"{binary} reported {len(rows)} samples for {scenario}, "
                         f"expected {options.iterations}")
    last = rows[-1]
    times = sorted(float(row["elapsed_ms"]) for row in rows)
    stats = {
        "p50_ms": median(times),
        "p95_ms": times[math.ceil(len(times) * 0.95) - 1],
        "peak_rss_bytes": int(last["peak_working_bytes"]),
        "rss_after_bytes": int(last["retained_rss_bytes"]),
        "footprint_after_bytes": int(last["retained_footprint_bytes"]),
        "search_ms": median(float(row["search_ms"]) for row in rows),
        "vote_ms": median(float(row["vote_ms"]) for row in rows),
    }
    return rows, stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("before", type=Path)
    parser.add_argument("--candidate", type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--warmup", type=positive, default=2)
    parser.add_argument("--iterations", type=positive, default=3)
    parser.add_argument("--repetitions", type=positive, default=5)
    parser.add_argument("scenario", nargs="+")
    options = parser.parse_intermixed_args()
    options.output.mkdir(parents=True, exist_ok=True)
    binaries = {"before": options.before}
    if options.candidate:
        binaries["after"] = options.candidate
    all_rows = []
    summaries = []
    for name in options.scenario:
        runs = {variant: [] for variant in binaries}
        checksums = set()
        composites = set()
        for repetition in range(options.repetitions):
            order = list(binaries) if repetition % 2 == 0 else list(reversed(binaries))
            for variant in order:
                output = options.output / variant if repetition == 0 else None
                rows, stats = sample(binaries[variant], name, options, output)
                runs[variant].append(stats)
                if output is not None:
                    composite = output / f"{name}-result.png"
                    composites.add(hashlib.sha256(composite.read_bytes()).digest())
                checksums.update(row["checksum"] for row in rows)
                all_rows.extend(dict(variant=variant, repetition=repetition + 1, **row)
                                for row in rows)
        summary = dict(scenario=name, exact_output=len(checksums) == len(composites) == 1)
        for variant, samples in runs.items():
            for metric in samples[0]:
                summary[f"{variant}_{metric}"] = median(sample[metric] for sample in samples)
        if options.candidate:
            times = [(b["p50_ms"], a["p50_ms"]) for b, a in zip(runs["before"], runs["after"])]
            summary["p50_improvement_pct"] = round(median(100 * (b - a) / b for b, a in times), 2)
            summary["faster_pairs"] = sum(a < b for b, a in times)
            print(f"{name:40} {summary['p50_improvement_pct']:+7.2f}%  "
                  f"{summary['faster_pairs']}/{options.repetitions} faster  "
                  f"exact={summary['exact_output']}", flush=True)
        else:
            print(f"{name:40} {summary['before_p50_ms']:8.3f} ms", flush=True)
        summaries.append(summary)
    write_rows(options.output / "summary.csv", summaries)
    write_rows(options.output / "samples.csv", all_rows)
    return 0 if all(row["exact_output"] for row in summaries) else 1


if __name__ == "__main__":
    raise SystemExit(main())
