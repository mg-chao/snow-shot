"""Run first-screenshot trials serially against one stationary Windows fixture."""

import argparse
import collections
import csv
import itertools
import json
import math
import os
import pathlib
import random
import subprocess
import sys
import time


METRICS = (
    "prepare_ms", "setup_ms", "first_ms", "base_ws", "base_private",
    "prepared_ws", "prepared_private", "prepared_peak_ws", "prepared_peak_commit",
    "frame_ws", "frame_private", "peak_ws", "peak_commit", "parked_ws", "parked_private",
)
KEYS = ("variant", "target", "backend", "scenario")
FIELDS = (*KEYS, "trial", "status", "selected", *METRICS, "error")


def percentile(values, p):
    return sorted(values)[max(0, math.ceil(len(values) * p) - 1)]


def summarize(path, rows):
    groups = collections.defaultdict(list)
    for row in rows:
        groups[tuple(row[key] for key in KEYS)].append(row)
    summary = []
    for key, trials in sorted(groups.items()):
        ok = [row for row in trials if row["status"] == "ok"]
        failures = collections.Counter(row["status"] for row in trials if row["status"] != "ok")
        chosen = collections.Counter(row["selected"] for row in ok)
        values = {metric: [float(row[metric]) for row in ok] for metric in METRICS}
        record = dict(zip(KEYS, key))
        record.update(
            attempts=len(trials), failures=len(trials) - len(ok),
            failure_summary=" ".join(f"{name}:{n}" for name, n in sorted(failures.items())),
            selected=" ".join(f"{name}:{n}" for name, n in sorted(chosen.items())),
        )
        quantiles = {
            "p50_ms": ("first_ms", .50), "p95_ms": ("first_ms", .95),
            "setup_p50_ms": ("setup_ms", .50),
            "prepare_p50_ms": ("prepare_ms", .50), "prepare_p95_ms": ("prepare_ms", .95),
            "base_ws_p50": ("base_ws", .50), "base_private_p50": ("base_private", .50),
            "prepared_ws_p50": ("prepared_ws", .50), "prepared_private_p50": ("prepared_private", .50),
            "prepared_peak_ws_p95": ("prepared_peak_ws", .95),
            "prepared_peak_commit_p95": ("prepared_peak_commit", .95),
            "frame_ws_p50": ("frame_ws", .50), "frame_private_p50": ("frame_private", .50),
            "parked_ws_p50": ("parked_ws", .50), "parked_private_p50": ("parked_private", .50),
            "peak_ws_p95": ("peak_ws", .95), "peak_commit_p95": ("peak_commit", .95),
        }
        for label, (metric, p) in quantiles.items():
            record[label] = round(percentile(values[metric], p), 4) if ok else ""
        summary.append(record)
    with path.open("w", newline="", encoding="utf-8") as output:
        writer = csv.DictWriter(output, fieldnames=list(summary[0]))
        writer.writeheader()
        writer.writerows(summary)
    for row in summary:
        print(f"{row['variant']:>10} {row['target']:>7} {row['backend']:>4} {row['scenario']:>8}"
              f" | {row['p50_ms']:>8} {row['p95_ms']:>8} ms"
              f" | {row['parked_ws_p50']:>7} {row['peak_ws_p95']:>7} MiB"
              f" | {row['failures']}/{row['attempts']} failed | {row['selected']}")


def trial(name, executable, task, fixture, args):
    target, backend, scenario = task
    color = args.variant_colors.get(name, args.color)
    cmd = [executable, target, backend, scenario, *[str(fixture[key]) for key in
           ("handle", "x", "y", "width", "height")], str(args.settle_ms), color]
    trial_env = os.environ.copy()
    trial_env["__COMPAT_LAYER"] = "HIGHDPIAWARE"
    trial_env["SNOW_CAPTURE_PRIMARY_SIZE"] = f"{fixture['primary_width']}x{fixture['primary_height']}"
    try:
        result = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=20,
                                creationflags=subprocess.CREATE_NO_WINDOW, env=trial_env)
    except subprocess.TimeoutExpired:
        return {"status": "process-timeout", "error": "process exceeded 20 seconds"}
    if result.returncode:
        error = result.stderr.strip().replace("\n", " ")
        status = "capture-error"
        if "prewarm setup" in error or "prewarm resources" in error:
            status = "prewarm-error"
        elif any(term in error for term in ("fixture sample ", "window size", "region size",
                                           "invalid screenshot", "missing primary display")):
            status = "invalid-frame"
        elif "panicked at" in error:
            status = "panic"
        return {"status": status, "error": error or f"exit {result.returncode}"}
    lines = result.stdout.strip().splitlines()
    items = lines[-1].split(",") if lines else []
    if len(items) != 1 + len(METRICS):
        return {"status": "probe-error", "error": result.stdout.strip()}
    return {"status": "ok", "selected": items[0], **dict(zip(METRICS, items[1:]))}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", action="append", required=True, metavar="LABEL=EXE")
    parser.add_argument("--variant-color", action="append", default=[], metavar="LABEL=MODE")
    parser.add_argument("--output", type=pathlib.Path, required=True)
    parser.add_argument("--targets", default="desktop,window,region")
    parser.add_argument("--backends", default="auto,gdi,wgc,dxgi")
    parser.add_argument("--scenarios", default="cold,prepared")
    parser.add_argument("--samples", type=int, default=30)
    parser.add_argument("--settle-ms", type=int, default=60)
    parser.add_argument("--seed", type=int, default=7044)
    parser.add_argument("--color", choices=("restore", "native"), default="restore")
    parser.add_argument("--motion", action="store_true")
    args = parser.parse_args()
    if sys.platform != "win32":
        parser.error("the capture trials require an interactive Windows desktop")
    args.variant_colors = dict(spec.split("=", 1) for spec in args.variant_color)
    if any(mode not in ("restore", "native") for mode in args.variant_colors.values()):
        parser.error("each --variant-color mode must be restore or native")
    if args.samples < 1:
        parser.error("--samples must be positive")

    variants = []
    for spec in args.exe:
        name, executable = spec.split("=", 1)
        variants.append((name, str(pathlib.Path(executable).resolve(strict=True))))
    matrix = list(itertools.product(args.targets.split(","), args.backends.split(","),
                                    args.scenarios.split(",")))
    rng = random.Random(args.seed)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    ready = args.output.with_suffix(".fixture.json")
    stop = args.output.with_suffix(".fixture.stop")
    ready.unlink(missing_ok=True)
    stop.unlink(missing_ok=True)
    fixture_script = pathlib.Path(__file__).with_name("fixture.py")
    fixture_args = [sys.executable, fixture_script, ready, stop]
    if args.motion:
        fixture_args.append("--motion")
    fixture_proc = subprocess.Popen(fixture_args,
                                    creationflags=subprocess.CREATE_NO_WINDOW)
    rows = []
    try:
        for _ in range(100):
            if ready.exists() or fixture_proc.poll() is not None:
                break
            time.sleep(.05)
        fixture = json.loads(ready.read_text(encoding="utf-8"))
        time.sleep(.25)
        with args.output.open("w", newline="", encoding="utf-8") as output:
            writer = csv.DictWriter(output, fieldnames=FIELDS)
            writer.writeheader()
            for index in range(args.samples):
                rng.shuffle(matrix)
                for task in matrix:
                    order = list(variants)
                    rng.shuffle(order)
                    for name, executable in order:
                        row = dict(zip(KEYS, (name, *task)))
                        row.update(trial=index, **trial(name, executable, task, fixture, args))
                        rows.append(row)
                        writer.writerow(row)
                        output.flush()
                if (index + 1) % 10 == 0:
                    print(f"{index + 1}/{args.samples} blocks", flush=True)
    finally:
        stop.touch()
        try:
            fixture_proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            fixture_proc.terminate()
            fixture_proc.wait()
    summarize(args.output.with_suffix(".summary.csv"), rows)


if __name__ == "__main__":
    main()
