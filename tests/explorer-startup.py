#!/usr/bin/env python3
"""Report phases and sampled calls from one Explorer cold start."""

import argparse
from bisect import bisect_right
from collections import Counter
from dataclasses import dataclass
from pathlib import Path
import re
import shlex
import subprocess
import sys
from time import monotonic, sleep


@dataclass(frozen=True)
class Phase:
    name: str
    pid: int
    tid: int
    child: int
    start: int
    wall: int
    cpu: int
    detail: str

    @property
    def end(self):
        return self.start + self.wall


def read_phases(log):
    fields = re.findall(
        r"\[explorer-phase\] (\S+) (\d+) (\d+) (-?\d+) (\d+) (\d+) (\d+)(?: ([^\r\n]*))?", log
    )
    return [Phase(name, *map(int, values), detail.strip()) for name, *values, detail in fields]


def read_syscalls(log, pid):
    rows = []
    for path, name, calls, samples, elapsed in re.findall(
        rf"\[explorer-call\] {pid} (direct|trap) (\S+) (\d+) (\d+) (\d+)", log
    ):
        rows.append((path, name, int(calls), int(samples), int(elapsed)))
    return rows


def input_window(capture):
    marks = dict(re.findall(r"^(BEFORE|AFTER)=(\d+)$", capture, flags=re.M))
    return int(marks["BEFORE"]) * 1_000_000, int(marks["AFTER"]) * 1_000_000


def frame_window(capture, first_frame):
    if first_frame is None:
        return None
    frame = {
        (kind, int(index)): int(stamp) * 1_000_000
        for kind, index, stamp in re.findall(r"(START|END)-(\d+)-(\d+)", capture)
    }
    return frame.get(("START", first_frame - 1), input_window(capture)[1]), frame["END", first_frame]


def cpu_without_recorded_children(phases):
    cpu = {phase: phase.cpu for phase in phases}
    stack = []
    for phase in sorted(phases, key=lambda p: (p.pid, p.tid, p.start, -p.end)):
        while stack:
            parent = stack[-1]
            if (parent.pid, parent.tid) == (phase.pid, phase.tid) and phase.end <= parent.end:
                break
            stack.pop()
        if stack:
            cpu[stack[-1]] -= phase.cpu
        stack.append(phase)
    return {phase: max(0, ns) for phase, ns in cpu.items()}


def print_window_work(phases, pid, input_start, end):
    callbacks = [phase for phase in phases if phase.name == "window-procedure" and phase.pid == pid]
    work = [phase for phase in phases if phase.pid == pid and phase.end <= end
            and phase.name in {"window-procedure", "slow-service"}]
    if callbacks:
        cpu = cpu_without_recorded_children(work)
        grouped = Counter()
        for phase in callbacks:
            if phase in cpu:
                message = phase.detail.split()[0].removeprefix("message=")
                grouped[message] += cpu[phase] / 1e6
        if grouped:
            print("Window procedure CPU excluding recorded nested callbacks and services")
            for message, elapsed in grouped.most_common(8):
                print(f"  {message:<8} {elapsed:8.1f} ms")

    fills = [phase for phase in phases if phase.pid == pid and phase.name == "gdi-window-surface-fill"]
    if fills:
        for visibility in ("hidden", "visible"):
            matches = [phase for phase in fills if phase.detail.endswith(f" {visibility}")]
            if matches:
                elapsed = sum(phase.wall for phase in matches) / 1e6
                print(f"{len(matches)} recorded {visibility} window surface fills took {elapsed:.1f} ms.")

    visible = next((phase for phase in phases if phase.pid == pid and phase.name == "window-visible"), None)
    if not visible:
        return
    waits = [
        phase for phase in phases
        if phase.pid == pid and phase.tid == visible.tid and phase.end <= end
        and (phase.name == "message-queue-sleep" or (
            phase.name == "slow-service" and phase.detail == "NtUserMsgWaitForMultipleObjectsEx"
        ))
    ]
    if waits:
        print(f"Message waits on the first window thread (TID {visible.tid})")
        for phase in waits:
            print(f"  {(phase.start-input_start)/1e6:7.1f} ms after input  {phase.wall/1e6:7.1f} ms wall  "
                  f"{phase.cpu/1e6:7.1f} ms CPU  {phase.name} {phase.detail}")


def print_message_deliveries(phases, input_start, end):
    deliveries = {}
    for phase in phases:
        if phase.name == "message-dispatch":
            mark = re.search(r"\benqueue=(\d+)\b", phase.detail)
            if mark:
                deliveries[int(mark[1])] = phase
    sends = [phase for phase in phases if phase.name == "message-send" and phase.end <= end]
    if not sends:
        return
    services = [phase for phase in phases if phase.name == "slow-service"]
    print("Cross-thread synchronous window messages (top 12 by sender wait)")
    for send in sorted(sends, key=lambda phase: -phase.wall)[:12]:
        line = (f"  {(send.start-input_start)/1e6:7.1f} ms after input  {send.detail}  "
                f"sender {send.pid}/{send.tid}  elapsed {send.wall/1e6:.1f} ms")
        target = deliveries.get(send.start)
        if not target:
            print(line)
            continue
        queue = (target.start - send.start) / 1e6
        print(line + f"  receiver {target.pid}/{target.tid}  queue {queue:.1f} ms  "
              f"dispatch {target.wall/1e6:.1f} ms ({target.cpu/1e6:.1f} ms CPU)")
        waits = [
            phase for phase in services if (phase.pid, phase.tid) == (target.pid, target.tid)
            and target.start <= phase.start and phase.end <= min(target.end, send.end)
            and phase.wall - phase.cpu >= 1_000_000
        ]
        for phase in sorted(waits, key=lambda phase: phase.cpu - phase.wall)[:3]:
            print(f"    Receiver {phase.detail}  {(phase.wall-phase.cpu)/1e6:.1f} ms off CPU")


def print_loading_stage(phases, pid, label, end):
    resume = next((phase for phase in phases if phase.name == "parent-resume" and phase.child == pid), None)
    if resume is None or end <= resume.start:
        return
    intervals = sorted(
        (max(resume.start, phase.start), min(end, phase.end))
        for phase in phases
        if phase.name == "map-image" and phase.pid == pid and phase.start < end and phase.end > resume.start
    )
    covered = 0
    previous_end = resume.start
    for start, stop in intervals:
        covered += max(0, stop - max(start, previous_end))
        previous_end = max(stop, previous_end)
    elapsed = (end - resume.start) / 1e6
    print(f"{label}: {elapsed:.1f} ms elapsed, image mappings active during {covered/1e6:.1f} ms.")

def print_guest_usage(log, phases, pid, activation, launch, end):
    usage = {}
    initial = {}
    window = {}
    rows = re.findall(r"\[explorer-usage\] (\S+) ((?:-?\d+ ){11}-?\d+)", log)
    for label, values in rows:
        owner, tid, stamp, *counters = map(int, values.split())
        if label == "guest-entry":
            initial[owner] = tid, counters
            continue
        if owner not in initial:
            continue
        initial_tid, baseline = initial[owner]
        diff = [end_value - start_value if min(end_value, start_value) >= 0 else -1
                for start_value, end_value in zip(baseline, counters)]
        if tid != initial_tid:
            diff[3:5] = [-1, -1]
            diff[7:] = [-1, -1]
        if owner == pid and label in {"window-create", "window-visible"} and (label == "window-visible" or stamp <= end):
            usage.setdefault(label, diff)
            window.setdefault(label, (tid, stamp, counters))
        elif activation and launch and owner == activation.child and label == "com-reply" and stamp <= launch.start:
            usage[label] = diff
    if not usage:
        return
    print("Resource usage from guest entry to each checkpoint")
    print(f"{'Checkpoint':<18} {'Wall (ms)':>10} {'Process U/S (ms)':>19} {'Main U/S (ms)':>17} "
          f"{'Minor/Major faults':>20} {'Main context switches':>23}")
    for label, row in usage.items():
        wall, user, system, thread_user, thread_system, minor, major, sleep, preempt = row
        process_ms = f"{user/1e6:.1f}/{system/1e6:.1f}" if user >= 0 else "-"
        thread_ms = f"{thread_user/1e6:.1f}/{thread_system/1e6:.1f}" if thread_user >= 0 else "-"
        faults = f"{minor}/{major}" if minor >= 0 else "-"
        switches = f"{sleep}/{preempt}" if sleep >= 0 else "-"
        print(f"{label:<18} {wall/1e6:10.1f} {process_ms:>19} {thread_ms:>17} "
              f"{faults:>20} {switches:>23}")
    create = window.get("window-create")
    visible = window.get("window-visible")
    if create and visible and create[0] == visible[0]:
        start, stop = create[2], visible[2]
        if min(*start[3:5], *stop[3:5]) >= 0:
            lower_bound = max((phase.cpu for phase in phases if (phase.pid, phase.tid) == (pid, create[0])
                               and create[1] <= phase.start and phase.end <= visible[1]), default=0)
            user, system = stop[3]-start[3], stop[4]-start[4]
            if user + system + 1_000_000 < lower_bound:
                print("Window thread getrusage and phase CPU clocks disagree.")
            else:
                print(f"Window thread from create to visible: {(stop[0]-start[0])/1e6:.1f} ms wall, "
                      f"{user/1e6:.1f} ms user CPU, {system/1e6:.1f} ms system CPU.")


def read_navigation_samples(path):
    samples = re.findall(
        r"EXPLORER_NAV sample=(\d+) .*?input_unix_ns=(\d+) bars_unix_ns=(\d+)", path.read_text()
    )
    if not samples:
        raise ValueError("no completed drive navigation samples")
    return [tuple(map(int, sample)) for sample in samples]


def print_navigation_services(log, samples):
    phases = sorted(read_phases(log), key=lambda phase: phase.start)
    tracked = {"workstation-pipe", "workstation-launch", "workstation-listening"}
    bootstrap = {"child-prepare", "guest-entry-to-first-signal", "guest-initial-loader"}
    print(f"{'Navigation phase':<25} {'PID':>7} {'After click (ms)':>16} {'Wall (ms)':>11} {'CPU (ms)':>10}")
    for sample, start, stop in samples:
        print(f"This PC sample {sample} reached both drive capacity bars in {(stop-start)/1e6:.1f} ms")
        relevant = [phase for phase in phases if start <= phase.start < stop and phase.name in tracked]
        if not relevant:
            print("  Recorded 0 Workstation startup phases.")
            continue
        starters = {phase.child for phase in relevant if phase.name == "workstation-launch"}
        images = {(pid, "sc.exe") for pid in starters}
        images.update((phase.pid, "wkssvc.dll") for phase in relevant if phase.name == "workstation-listening")
        for phase in phases:
            if not start <= phase.start < stop:
                continue
            image = phase.name == "map-image" and (phase.pid, phase.detail.lower()) in images
            preparing = phase.name in bootstrap and phase.pid in starters
            if phase.name not in tracked and not (image or preparing):
                continue
            print(f"{phase.name:<25} {phase.pid:7} {(phase.start-start)/1e6:16.1f} "
                  f"{phase.wall/1e6:11.1f} {phase.cpu/1e6:10.1f} {phase.detail}")


def frequency_during(intervals, start, end):
    """Return elapsed nanoseconds with a known frequency and the nanosecond-kHz sum."""
    index = bisect_right(intervals, (start, float("inf")))
    khz = intervals[index - 1][1] if index else 0
    covered = weighted = 0
    for i in range(index, len(intervals)):
        timestamp, frequency = intervals[i]
        if timestamp >= end:
            break
        if khz:
            covered += timestamp - start
            weighted += (timestamp - start) * khz
        start, khz = timestamp, frequency
    if khz:
        covered += end - start
        weighted += (end - start) * khz
    return covered, weighted


def print_scheduler_time(log, trace_path, navigation_samples=()):
    checkpoints = re.findall(
        r"\[explorer-usage\] (guest-entry|com-reply|window-create|window-visible) (\d+) (\d+) (\d+) (\d+)", log
    )
    phases = read_phases(log)
    visible = next((phase for phase in phases if phase.name == "window-visible"), None)
    if not visible:
        raise ValueError("no Explorer window visibility event")
    create = next((phase for phase in phases if phase.name == "create-window" and phase.pid == visible.pid), None)
    begin = next((phase for phase in phases if phase.name == "parent-resume" and phase.child == visible.pid), None)
    helper = next((phase for phase in phases if phase.name == "parent-resume" and phase.detail == "rundll32.exe"), None)
    stages = []
    if helper and begin:
        request = next((phase for phase in phases if phase.name == "launch-child" and phase.child == visible.pid), None)
        if request:
            stages.append(("COM helper main thread", helper.child, helper.start, request.start))
    if begin and create:
        stages.append(("Explorer loader thread", begin.child, begin.start, create.start))
    if create:
        stages.append(("Explorer window thread", visible.tid, create.start, visible.start))
    stages.extend((f"This PC sample {sample}", visible.tid, start, stop)
                  for sample, start, stop in navigation_samples)
    if not stages:
        raise ValueError("no scheduler intervals match this session log")

    # ftrace reports switch timestamps in the configured trace clock. A task
    # leaves the CPU either runnable or blocked. A wakeup ends a blocked interval.
    line_event = re.compile(r"\[\s*(\d+)\]\s+(?:\S+\s+)?(\d+)\.(\d+): sched_(switch|wakeup(?:_new)?): (.*)")
    cpu_frequency = re.compile(r"(\d+)\.(\d+): cpu_frequency: state=(\d+) cpu_id=(\d+)\b")
    clock_sync = re.compile(r"(\d+)\.(\d+): tracing_mark_write: trace_event_clock_sync: parent_ts=(\d+)\.(\d+)")
    real_clock_sync = re.compile(r"(\d+)\.(\d+): tracing_mark_write: trace_event_clock_sync: realtime_ts=(\d+)")
    switch = re.compile(r"\bprev_pid=(\d+).*?\bprev_state=(\S+).*?\bnext_pid=(\d+)")
    wake = re.compile(r"\bpid=(\d+)")
    events = {tid: [] for _, tid, _, _ in stages}
    frequencies = {}
    low = high = None

    def timestamp(seconds, fraction):
        return int(seconds) * 1_000_000_000 + int(fraction.ljust(9, "0"))

    # atrace emits a monotonic clock marker even when its timestamps use
    # the suspend-inclusive boot clock. hitrace can record directly in mono.
    clock_delta = 0
    real_offset = None
    with trace_path.open(errors="replace") as trace:
        for line in trace:
            sync = clock_sync.search(line)
            if sync:
                seconds, fraction, parent_seconds, parent_fraction = sync.groups()
                clock_delta = timestamp(parent_seconds, parent_fraction) - timestamp(seconds, fraction)
            real_sync = real_clock_sync.search(line)
            if real_sync:
                seconds, fraction, milliseconds = real_sync.groups()
                real_offset = int(milliseconds) * 1_000_000 - timestamp(seconds, fraction)
            frequency = cpu_frequency.search(line)
            if frequency:
                seconds, fraction, khz, cpu = frequency.groups()
                frequencies.setdefault(int(cpu), []).append((timestamp(seconds, fraction), int(khz)))
                continue
            match = line_event.search(line)
            if not match:
                continue
            cpu, seconds, fraction, kind, data = match.groups()
            stamp = timestamp(seconds, fraction)
            if kind == "switch":
                fields = switch.search(data)
                if not fields:
                    continue
                prev, state, following = fields.groups()
                prev, following = int(prev), int(following)
                if prev in events:
                    events[prev].append((stamp, "runnable" if state.startswith("R") else "blocked", None))
                if following in events:
                    events[following].append((stamp, "running", int(cpu)))
            else:
                fields = wake.search(data)
                if fields and int(fields[1]) in events:
                    events[int(fields[1])].append((stamp, "wakeup", None))
            low = stamp if low is None else min(stamp, low)
            high = stamp if high is None else max(stamp, high)

    if low is None:
        raise ValueError("no scheduler events found")
    for intervals in frequencies.values():
        intervals.sort()
    if checkpoints:
        clock = sorted(int(real) - int(mono) for _, _, _, real, mono in checkpoints)
        if clock[-1] - clock[0] > 1_000_000:
            raise ValueError("device realtime and monotonic clocks changed during the capture")
        offset = clock[len(clock) // 2] + clock_delta
    elif real_offset is not None:
        offset = real_offset
    else:
        marker = re.search(rf"(\d+)\.(\d{{3}}) \[explorer-phase\] window-visible {visible.pid} {visible.tid}\b", log)
        if not marker:
            raise ValueError("no clock marker for aligning the scheduler trace")
        # The log prefixes are monotonic timestamps in milliseconds, modulo
        # 10,000 seconds. The trace and log come from the same short capture.
        modulo = 10_000 * 1_000_000_000
        partial = timestamp(*marker.groups())
        time = partial + modulo * round(((low + high) // 2 - partial) / modulo)
        offset = visible.start - time

    print(f"{'Scheduler stage':<25} {'TID':>7} {'Running':>9} {'Runnable':>9} {'Blocked':>9} {'Unknown':>9}")
    for label, tid, start, end in stages:
        start, end = start - offset, end - offset
        if not (low <= start <= end <= high):
            print(f"{label:<25} {tid:7} outside the trace interval")
            continue
        totals = Counter()
        cpus = Counter()
        covered = weighted = 0

        def account_running(cpu, start, end):
            nonlocal covered, weighted
            if end <= start:
                return
            cpus[cpu] += end - start
            ns, ns_khz = frequency_during(frequencies.get(cpu, ()), start, end)
            covered += ns
            weighted += ns_khz

        state, cpu, last = "unknown", None, start
        for stamp, new_state, new_cpu in sorted(events[tid], key=lambda event: event[0]):
            left, right = max(last, start), min(stamp, end)
            elapsed = max(0, right - left)
            totals[state] += elapsed
            if state == "running":
                account_running(cpu, left, right)
            last = stamp
            if stamp >= end:
                break
            if new_state != "wakeup":
                state, cpu = new_state, new_cpu
            elif state != "running":
                state, cpu = "runnable", None
        if last < end:
            elapsed = end - max(start, last)
            totals[state] += elapsed
            if state == "running":
                account_running(cpu, max(start, last), end)
        times = " ".join(f"{totals[key] / 1e6:8.1f}" for key in ("running", "runnable", "blocked", "unknown"))
        print(f"{label:<25} {tid:7} {times} ms")
        if cpus:
            print("  Running by CPU " + ", ".join(f"{cpu}={time/1e6:.1f} ms" for cpu, time in cpus.most_common()))
        if covered:
            print(f"  Time-weighted CPU frequency {weighted/covered/1e6:.2f} GHz "
                  f"over {100*covered/totals['running']:.0f}% of running time")


def print_report(log, capture, first_frame):
    phases = read_phases(log)
    cabinet = next((phase for phase in phases if phase.name == "create-window"), None)
    if cabinet is None:
        raise ValueError("No Explorer CabinetWClass creation in this session")
    pid = cabinet.pid
    input_start, input_end = input_window(capture)
    visible = frame_window(capture, first_frame)
    if cabinet.end < input_start or (visible and visible[1] < input_start):
        raise ValueError("The Explorer session and input capture do not share the same device clock")
    enter = next((phase for phase in phases if phase.name == "input-enter"
                  and input_start <= phase.start < cabinet.start), None)
    if enter:
        print(f"Enter reached the Windows input queue {(enter.start-input_start)/1e6:.1f} ms after capture began.")
        input_start = input_end = enter.start

    activation = next((phase for phase in phases if phase.name == "launch-child"
                       and phase.detail == "rundll32.exe" and input_start <= phase.start < cabinet.start), None)
    launch = next((phase for phase in phases if phase.name == "launch-child" and phase.child == pid), None)
    chosen = {pid}
    if activation:
        chosen.add(activation.child)
    if launch:
        chosen.add(launch.pid)
    end = next((phase.start for phase in phases if phase.pid == pid and phase.name == "window-visible"),
               cabinet.end)
    phases = sorted(
        (phase for phase in phases if phase.start >= input_start
         and (phase.start <= end or phase.name == "first-client-paint" and phase.pid == pid)
         and (phase.pid in chosen or phase.child in chosen or phase.name in {"slow-service", "message-dispatch"}
              or phase.name.startswith(("image-", "map-image", "directory-")))),
        key=lambda phase: phase.start,
    )

    print(f"Explorer pid {pid}. Phase durations overlap where a call invokes a callback.")
    print(f"{'Phase':<25} {'PID':>7} {'After input (ms)':>16} {'Wall (ms)':>11} {'CPU (ms)':>10} {'Off CPU (ms)':>13}")
    for phase in phases:
        if phase.name.startswith(("image-", "map-image", "directory-")) or phase.name in {
            "slow-service", "loader-service", "message-queue-sleep", "message-send", "message-dispatch",
        }:
            continue
        low = (phase.start - input_end) / 1e6
        high = (phase.start - input_start) / 1e6
        when = f"{low:.1f}" if enter else f"{low:.1f}–{high:.1f}"
        print(f"{phase.name:<25} {phase.pid:7} {when:>16} {phase.wall/1e6:11.1f} {phase.cpu/1e6:10.1f} "
              f"{max(0, phase.wall-phase.cpu)/1e6:13.1f} {phase.detail}")
    if visible:
        print(f"First visible host frame after input: {(visible[0]-input_end)/1e6:.1f}–"
              f"{(visible[1]-input_start)/1e6:.1f} ms")
    prep = next((phase for phase in phases if phase.name == "child-prepare" and phase.pid == pid), None)
    if prep and prep.end < cabinet.start:
        print(f"Guest loader and shell before the top-level window: {(cabinet.start-prep.end)/1e6:.1f} ms")
    if activation and launch:
        print_loading_stage(phases, activation.child, "COM helper resume to Explorer creation request", launch.start)
    print_loading_stage(phases, pid, "Explorer resume to window creation", cabinet.start)
    print_guest_usage(log, phases, pid, activation, launch, end)
    if visible:
        first_paint = next((phase for phase in phases if phase.name == "first-client-paint"), None)
        if first_paint:
            print(f"First client paint to observed host frame: {(visible[0]-first_paint.end)/1e6:.1f}–"
                  f"{(visible[1]-first_paint.end)/1e6:.1f} ms")

    for label, kinds in (("First guest loader calls", {"loader-service"}),
                         ("Slow service bodies", {"slow-service"}),
                         ("Slow directory enumeration phases", {"directory-read", "directory-snapshot", "directory-entries"})):
        relevant = [phase for phase in phases if phase.name in kinds and phase.end <= end]
        if relevant:
            slow = kinds == {"slow-service"}
            own_cpu = cpu_without_recorded_children(relevant) if slow else {}
            grouped = {}
            for phase in relevant:
                detail = f"{phase.name} {phase.detail}" if phase.name.startswith("directory-") else phase.detail
                key = (phase.pid, detail)
                count, elapsed, cpu, own = grouped.get(key, (0, 0, 0, 0))
                grouped[key] = count + 1, elapsed + phase.wall, cpu + phase.cpu, own + own_cpu.get(phase, phase.cpu)
            print(f"{label} (top 12 by CPU)")
            columns = f"{'PID':>7} {'Service':<30} {'Calls':>8} {'Wall (ms)':>11} {'CPU (ms)':>11}"
            print(f"{columns} {'CPU excl. (ms)':>15}" if slow else columns)
            for (owner, name), (count, elapsed, cpu, own) in sorted(grouped.items(), key=lambda item: -item[1][3])[:12]:
                row = f"{owner:7} {name:<30} {count:8} {elapsed/1e6:11.1f} {cpu/1e6:11.1f}"
                print(f"{row} {own/1e6:15.1f}" if slow else row)
            if slow:
                print("CPU excl. subtracts recorded nested service calls on the same thread.")

    print_window_work(phases, pid, input_start, end)
    print_message_deliveries(phases, input_start, end)

    groups = {"Explorer": lambda phase: phase.pid == pid}
    if activation:
        groups["COM activation helper"] = lambda phase: phase.pid == activation.child
    groups["Other processes before Explorer launch"] = (
        lambda phase: phase.pid not in {pid, activation.child if activation else -1}
        and launch is not None and phase.start < launch.start
    )
    for label, belongs in groups.items():
        stages = Counter()
        stage_cpu = Counter()
        mib = Counter()
        inherited = Counter()
        for phase in phases:
            if belongs(phase) and phase.name.startswith(("image-", "map-image")):
                stages[phase.name] += phase.wall / 1e6
                stage_cpu[phase.name] += phase.cpu / 1e6
                if phase.name in {"image-inherited-view", "image-inherited-synced-code", "image-template-in-place"}:
                    inherited[phase.name] += 1
                if (phase.name in {"image-executable-copy", "image-private-code", "image-prefault",
                                  "image-source-read", "image-shared-code-inherited"}
                        and phase.detail.isdecimal()):
                    mib[phase.name] += int(phase.detail) / 2**20
        if stages:
            print(f"{label} image timings (ms, accumulated across threads)")
            print(f"  {'Phase':<26} {'Wall':>8} {'CPU':>8}")
            for stage, elapsed in stages.most_common():
                detail = f" ({mib[stage]:.1f} MiB)" if stage in mib else ""
                if stage in inherited:
                    detail = f" ({inherited[stage]} images)"
                print(f"  {stage:<26} {elapsed:8.1f} {stage_cpu[stage]:8.1f}{detail}")

    images = [phase for phase in phases if phase.name == "map-image" and phase.pid == pid]
    if images:
        total = sum(image.wall for image in images) / 1e6
        print(f"{len(images)} image mappings took {total:.1f} ms in total across threads.")
        print(f"{'Image':<44} {'Wall (ms)':>11} {'CPU (ms)':>11}")
        for image in sorted(images, key=lambda phase: -phase.wall)[:10]:
            print(f"{image.detail:<44} {image.wall/1e6:11.1f} {image.cpu/1e6:11.1f}")

    calls = read_syscalls(log, pid)
    if not calls:
        return
    totals = Counter()
    for path, _, count, _, _ in calls:
        totals[path] += count
    print(f"{sum(totals.values())} calls were counted during startup "
          f"({totals['direct']} direct and {totals['trap']} trapped).")
    print(f"{'Service':<34} {'Path':<7} {'Calls':>8} {'Samples':>8} {'Mean (µs)':>10}")
    for path, name, count, num_samples, elapsed in sorted(calls, key=lambda row: -row[2])[:30]:
        mean = f"{elapsed/num_samples/1000:.2f}" if num_samples else "-"
        print(f"{name:<34} {path:<7} {count:8} {num_samples:8} {mean:>10}")
    print("Call samples time the body of each service and include nested work. The phase clocks include signal delivery.")


def capture(args):
    harmony = args.platform == "harmony"
    tool = args.tool or ("hdc" if harmony else "adb")
    target = [tool, "-t" if harmony else "-s", args.device]
    shell = target + ["shell"]
    device_log = "data/storage/el2/base/haps/entry/files/hondows/session.log" if harmony else "files/pocketnt.log"

    def get_log(destination):
        if harmony:
            subprocess.run(target + ["file", "recv", "-b", args.package, device_log, str(destination)],
                           check=True, stdout=subprocess.DEVNULL)
        else:
            with destination.open("wb") as out:
                subprocess.run(target + ["exec-out", "run-as", args.package, "cat", device_log], check=True, stdout=out)

    args.output.mkdir(parents=True, exist_ok=True)
    before = args.output / "before.log"
    get_log(before)
    if re.search(r"\[process\] started.*\\explorer\.exe as child", before.read_text(), re.I):
        raise ValueError("Explorer is already running. Open a fresh Windows session first.")

    click = f"uitest uiInput click {args.x} {args.y}" if harmony else f"input tap {args.x} {args.y}"
    enter = "uitest uiInput keyEvent 2054" if harmony else "input keyevent 66"
    command = f"set -e; {click}; echo BEFORE=$(date +%s%3N); {enter}; echo AFTER=$(date +%s%3N); "
    timeline = args.output / "timeline"
    session = args.output / "session.log"
    if args.guest_only:
        with timeline.open("w") as out:
            subprocess.run(shell + [command], stdout=out, check=True)
        deadline = monotonic() + 30
        sleep(3)
        while monotonic() < deadline:
            get_log(session)
            log = session.read_text()
            if "[explorer-phase] window-visible " in log:
                print_report(log, timeline.read_text(), None)
                return
            sleep(1)
        raise ValueError("Explorer did not report a visible Windows window within 30 seconds")

    from PIL import Image

    remote = subprocess.check_output(
        shell + ["mktemp -d /data/local/tmp/parallelwin-explorer.XXXXXXXX"], text=True,
    ).strip()
    if not re.fullmatch(r"/data/local/tmp/parallelwin-explorer\.[A-Za-z0-9]+", remote):
        raise ValueError(f"Could not create the device capture directory ({remote})")

    try:
        screenshot = "uitest screenCap -p" if harmony else "screencap -p"
        screenshots = (
            f"for i in $(seq 1 {args.frames}); do echo START-$i-$(date +%s%3N); "
            f'{screenshot} "{remote}/$i.png" >/dev/null; echo END-$i-$(date +%s%3N); done'
        )
        with timeline.open("w") as out:
            subprocess.run(shell + [command + screenshots], stdout=out, check=True)
        get_log(session)

        def shows_window(index):
            screenshot_path = args.output / f"{index}.png"
            fetch = ["file", "recv"] if harmony else ["pull"]
            subprocess.run(target + fetch + [f"{remote}/{index}.png", str(screenshot_path)],
                           check=True, stdout=subprocess.DEVNULL)
            with Image.open(screenshot_path) as image:
                w, h = image.size
                center = image.convert("RGB").crop((w * 34 // 100, h * 24 // 100, w * 66 // 100, h * 73 // 100))
                small = center.resize((60, 60))
                pixels = getattr(small, "get_flattened_data", small.getdata)()
                return sum(min(pixel) > 230 for pixel in pixels) * 10 > 7 * len(pixels)

        # This capture is for the centered light-theme Recycle Bin. Keep the
        # device untouched while sampling so the new window stays visible.
        first_frame = None
        if shows_window(args.frames):
            low, high = 0, args.frames
            while high - low > 1:
                middle = (low + high) // 2
                if shows_window(middle):
                    high = middle
                else:
                    low = middle
            first_frame = high
        print_report(session.read_text(), timeline.read_text(), first_frame)
        if first_frame:
            (args.output / "first-visible-frame").write_text(f"{first_frame}\n")
        else:
            print("No light Recycle Bin window was detected in the sampled screen region.")
    finally:
        subprocess.run(shell + [f"rm -r {shlex.quote(remote)}"], check=False)


def capture_cli(argv):
    parser = argparse.ArgumentParser(description="Capture one Recycle Bin launch on a connected device.")
    parser.add_argument("platform", choices=["harmony", "android"])
    parser.add_argument("device")
    parser.add_argument("output", type=Path)
    parser.add_argument("--x", required=True, type=int, help="screen x coordinate of the Recycle Bin")
    parser.add_argument("--y", required=True, type=int, help="screen y coordinate of the Recycle Bin")
    parser.add_argument("--package")
    parser.add_argument("--tool")
    parser.add_argument("--frames", default=24, type=int)
    parser.add_argument("--guest-only", action="store_true", help="record Windows visibility without taking screenshots")
    args = parser.parse_args(argv)
    if args.frames < 2:
        parser.error("at least two screenshots are required")
    if args.package is None:
        args.package = "app.hackeris.parallelwin" if args.platform == "harmony" else "com.pocketnt.app"
    try:
        capture(args)
    except (ImportError, KeyError, OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


def main():
    if sys.argv[1:2] == ["capture"]:
        return capture_cli(sys.argv[2:])
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("session_log", type=Path)
    parser.add_argument("capture_timeline", type=Path, help="device-clock input and screen capture timestamps")
    parser.add_argument("--first-visible-frame", type=int, help="index of the first screenshot showing the window")
    parser.add_argument("--scheduler-trace", type=Path, help="monotonic hitrace or Android atrace text with scheduling events")
    parser.add_argument("--navigation-log", type=Path, help="add sample intervals from the guest ExplorerNavigation.txt")
    args = parser.parse_args()
    try:
        session = args.session_log.read_text()
        print_report(session, args.capture_timeline.read_text(), args.first_visible_frame)
        navigation_samples = read_navigation_samples(args.navigation_log) if args.navigation_log else ()
        if navigation_samples:
            print_navigation_services(session, navigation_samples)
        if args.scheduler_trace:
            print_scheduler_time(session, args.scheduler_trace, navigation_samples)
    except (KeyError, OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
