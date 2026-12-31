#!/usr/bin/env python3
"""Summarize desktop submissions and long frame intervals from display.log."""

import argparse
from collections import Counter
from pathlib import Path
from statistics import median, quantiles


def measure(path, size, trim):
    frames = [dict(field.split("=", 1) for field in line.split()[1:])
              for line in path.read_text().splitlines() if line.startswith("frame ")]
    if size:
        # Keep every submission between the window's first and last matching
        # updates. Extra damage, cursor movement and long gaps still count.
        matches = [i for i, frame in enumerate(frames) if int(frame["copied_bytes"]) == size]
        if len(matches) <= 2 * trim:
            raise ValueError("too few updates matching --bytes")
        frames = frames[matches[trim]:matches[-1 - trim] + 1]
    elif trim:
        frames = frames[trim:-trim]
    if len(frames) < 3:
        raise ValueError("need at least three submissions from one session")
    times = [int(frame["time_us"]) for frame in frames]
    intervals = [b - a for a, b in zip(times, times[1:])]
    if min(intervals) <= 0:
        raise ValueError("expected increasing timestamps from one session")
    paths = Counter(frame.get("upload", frame["backend"]) for frame in frames)
    print(path, " ".join(f"{key}={n}" for key, n in paths.items()))
    late = [i for i, dt in enumerate(intervals, 1) if dt > 25000]
    print(f"desktop_fps={1e6 * len(intervals) / sum(intervals):.2f}",
          f"over_25ms={len(late)}/{len(intervals)}")
    if late and all("checks" in frame for frame in frames):
        # Count callbacks which had no frame to submit separately from
        # gaps spanning only one callback. Neither identifies a cause alone.
        extra = sum(int(frames[i]["checks"]) - int(frames[i-1]["checks"]) > 1 for i in late)
        print(f"over_25ms_with_unsubmitted_callback={extra}/{len(late)}")
    for label, values in [
        ("interval", intervals),
        ("submit", [int(f["submit_us"]) for f in frames]),
        ("queue", [int(f["queue_us"]) for f in frames]),
    ]:
        p95 = quantiles(values, n=20, method="inclusive")[-1]
        print(f"{label} median_ms={median(values)/1000:.3f} p95_ms={p95/1000:.3f}")
    print(" ".join(f"{k}={int(frames[-1][k]) - int(frames[0][k])}"
                   for k in ("waits", "races", "gpu_busy") if k in frames[0] and k in frames[-1]))


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("logs", nargs="+", type=Path)
    cli.add_argument("--bytes", type=int, default=0, help="bound the interval by updates of this size")
    cli.add_argument("--trim", type=int, default=0, help="skip this many matching updates on each end")
    args = cli.parse_args()
    if min(args.bytes, args.trim) < 0:
        cli.error("update size and trim must be nonnegative")
    for path in args.logs:
        try:
            measure(path, args.bytes, args.trim)
        except (OSError, KeyError, ValueError) as exc:
            cli.error(f"{path}: {exc}")


if __name__ == "__main__":
    main()
