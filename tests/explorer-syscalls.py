#!/usr/bin/env python3
"""Summarize an Explorer syscall trace over a device-clock measurement interval."""

import argparse
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path
import statistics
import struct


HEADER = struct.Struct("<8sQQII")
EVENT_LAYOUTS = {
    b"PNTEXPL1": struct.Struct("<QQII48s"),
    b"PNTEXPL2": struct.Struct("<QQII48sQQQQ"),
}


@dataclass
class Call:
    begin: int
    end: int
    number: int
    name: str
    started_in_interval: bool
    exclusive: int
    bridge_entry: int
    bridge_resume: int


def overlap(begin, end, start, finish):
    return max(0, min(end, finish) - max(begin, start))


def read_calls(path, start_ms, end_ms):
    data = path.read_bytes()
    if len(data) < HEADER.size:
        raise ValueError("trace header is incomplete")
    magic, realtime, monotonic, claimed, capacity = HEADER.unpack_from(data)
    event = EVENT_LAYOUTS.get(magic)
    if not event or len(data) != HEADER.size + capacity * event.size:
        raise ValueError("invalid Explorer trace")
    if claimed > capacity:
        raise ValueError("trace filled before it was collected; capture closer to Explorer startup")
    start = start_ms * 1_000_000 - realtime + monotonic
    end = end_ms * 1_000_000 - realtime + monotonic
    if start < monotonic:
        raise ValueError("interval starts before Explorer tracing began")

    threads = defaultdict(list)
    for index in range(claimed):
        began, finished, tid, number, name, *bridge = event.unpack_from(data, HEADER.size + index * event.size)
        if not began or began >= end or (finished and finished <= start):
            continue
        clipped_begin, clipped_end = max(start, began), min(end, finished or end)
        if clipped_begin >= clipped_end:
            continue
        label = name.split(b"\0", 1)[0].decode("ascii") or f"#{number:x}"
        entry = resume = 0
        if bridge:
            trapped, dispatched, resuming, restored = bridge
            if 0 < trapped <= dispatched <= began <= finished <= resuming <= restored:
                entry = overlap(trapped, dispatched, start, end)
                resume = overlap(resuming, restored, start, end)
        threads[tid].append(Call(clipped_begin, clipped_end, number, label, began >= start,
                                 clipped_end - clipped_begin, entry, resume))
    return threads


def summarize(calls):
    # A Win32k call can execute a guest callback, which can issue more calls on the same thread.
    stack = []
    for call in sorted(calls, key=lambda call: (call.begin, -call.end)):
        while stack and call.begin >= stack[-1].end:
            stack.pop()
        if stack:
            enclosing = stack[-1]
            if call.end > enclosing.end:
                raise ValueError("overlapping calls on one thread do not have a valid nesting order")
            enclosing.exclusive -= call.end - call.begin
        stack.append(call)

    by_name = defaultdict(lambda: [0, 0, 0])
    for call in calls:
        totals = by_name[call.name]
        totals[0] += call.started_in_interval
        totals[1] += call.end - call.begin
        totals[2] += call.exclusive
    return by_name


def started(calls):
    return sum(call.started_in_interval for call in calls)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--start-ms", type=int, required=True, help="device Unix timestamp of tap in milliseconds")
    parser.add_argument("--end-ms", type=int, required=True, help="device Unix timestamp of first visible drive list")
    parser.add_argument("--tid", type=int, help="show per-syscall costs only for this Windows thread")
    args = parser.parse_args()
    if args.end_ms <= args.start_ms:
        parser.error("end must follow start")
    try:
        threads = read_calls(args.trace, args.start_ms, args.end_ms)
        if not threads or (args.tid is not None and args.tid not in threads):
            raise ValueError("no calls in the selected interval and thread")
        summaries = {tid: summarize(calls) for tid, calls in threads.items()}
    except (ValueError, OSError) as error:
        parser.error(str(error))

    print(f"Sample interval {(args.end_ms - args.start_ms) / 1000:.3f} s")
    print(f"{'Thread':>8} {'NT calls':>10} {'Win32k':>10} {'Call time (ms)':>15}")
    ordered = sorted(threads, key=lambda tid: started(threads[tid]), reverse=True)
    for tid in ordered:
        calls = threads[tid]
        win32k = sum(call.started_in_interval for call in calls if call.number & 0x1000)
        print(f"{tid:8d} {started(calls) - win32k:10d} {win32k:10d} {sum(c.exclusive for c in calls) / 1e6:15.3f}")
    print(f"Total calls started {sum(started(calls) for calls in threads.values())}")

    tid = args.tid if args.tid is not None else ordered[0]
    print(f"\nThread {tid}")
    bridged = [call for call in threads[tid] if call.bridge_entry and call.bridge_resume]
    if bridged:
        entry = sum(call.bridge_entry for call in bridged)
        resume = sum(call.bridge_resume for call in bridged)
        median_us = statistics.median(call.bridge_entry + call.bridge_resume for call in bridged) / 1000
        print(f"Win32k transitions for {len(bridged)} calls: "
              f"entry {entry / 1e6:.3f} ms, resume {resume / 1e6:.3f} ms, "
              f"combined median {median_us:.3f} us per call")
    print(f"{'Service':<36} {'Calls':>8} {'Wall (ms)':>12} {'Exclusive (ms)':>15}")
    for name, (calls, wall, exclusive) in sorted(summaries[tid].items(), key=lambda item: -item[1][2])[:30]:
        print(f"{name:<36} {calls:8d} {wall / 1e6:12.3f} {exclusive / 1e6:15.3f}")


if __name__ == "__main__":
    main()
