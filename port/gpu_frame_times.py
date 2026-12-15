#!/usr/bin/env python3
"""GPU time per frame for one process, from a Metal System Trace export.

    xcrun xctrace export --input X.trace \
        --xpath '/trace-toc/run[@number="1"]/data/table[@schema="metal-gpu-intervals"]' > X-gpu.xml
    python3 -I port/gpu_frame_times.py X-gpu.xml [process-name] [timedemo-seconds game-frames]

Prints the process's total GPU busy time (union of all its GPU intervals, so overlapping vertex/fragment
work counts once), the span from its first to last GPU interval and the utilization. With the timedemo's
duration and frame count (from its result line) it estimates GPU time per game frame from the densest
window with plausible coverage. The trace has no timedemo markers, so these checks can reject obvious
truncation but cannot establish exact alignment. GL-on-Metal can split a frame into several passes.
Metal uploads, GPU wakes and late presents can also add submissions. The last line uses trace frames.
"""
from decimal import Decimal, InvalidOperation
import statistics
import sys
import xml.etree.ElementTree as ET

COLS = ["start", "duration", "channel", "frame", "latency", "depth", "label", "state", "uuid", "color",
        "process", "gpu", "subtitle", "iosurface", "bytes", "cmdbuffer", "encoder", "submission"]


def union_ns(intervals):
    """Total length of a set of (start, end) intervals, counting overlaps once."""
    intervals = sorted(intervals)
    total, cur_s, cur_e = 0, intervals[0][0], intervals[0][1]
    for s, e in intervals[1:]:
        if s > cur_e:
            total += cur_e - cur_s
            cur_s, cur_e = s, e
        else:
            cur_e = max(cur_e, e)
    return total + cur_e - cur_s


def timedemo_window(starts, seconds, game_frames):
    """Choose a half-open window [start, end) from sorted trace frame starts in ns."""
    try:
        duration = Decimal(seconds)
        if not duration.is_finite() or game_frames <= 0:
            raise ValueError
        demo_ns = round(duration * 10**9)
        if demo_ns <= 0:
            raise ValueError
    except (InvalidOperation, ValueError):
        sys.exit("expected a positive timedemo duration and game frame count")

    # CL_DemoCompleted prints tenths of a second. Honor more precise input
    # when available. Try the upper rounding boundary only if needed.
    precision = max(1, -duration.as_tuple().exponent)
    rounding_ns = round(0.5 * 10**(9 - precision))
    # CL_SetCGameTime can count the last tick before reading end-of-demo.
    # Require at least N-1 trace frames and a span within one game period of
    # the shortest plausible duration. Extra submissions cannot prove coverage.
    min_count = max(2, game_frames - 1) if game_frames > 1 else 1
    period_ns = demo_ns // game_frames
    min_span = demo_ns - rounding_ns - period_ns
    for width in (demo_ns, demo_ns + rounding_ns):
        best_count = right = 0
        for left, start in enumerate(starts):
            end = start + width
            while right < len(starts) and starts[right] < end:
                right += 1
            count = right - left
            # A missing end-of-demo submission shortens the observable span by one more period.
            required_span = min_span - (period_ns if count == game_frames - 1 else 0)
            if count >= min_count and count > best_count and starts[right - 1] - start >= required_span:
                best_start, best_count = start, count
        if best_count:
            return best_start, best_start + width, best_count
    sys.exit(f"insufficient GPU trace coverage for {game_frames} game frames in {seconds} seconds")


def main():
    if len(sys.argv) not in (2, 3, 5):
        sys.exit("usage: gpu_frame_times.py trace.xml [process-name [timedemo-seconds game-frames]]")
    path = sys.argv[1]
    proc_name = sys.argv[2] if len(sys.argv) > 2 else "mohreloaded"
    ids = {}            # xctrace writes repeated values once (id=) and then refers to them (ref=)
    frames = {}         # frame number -> list of (start, end) in ns
    for _, elem in ET.iterparse(path, events=("end",)):
        if elem.tag != "row":
            continue
        values = {}
        for col, child in zip(COLS, list(elem)):
            if "ref" in child.attrib:
                tag, fmt, text = ids[child.attrib["ref"]]
            else:
                tag, fmt, text = child.tag, child.attrib.get("fmt", ""), child.text or ""
                # remember every element with an id, including nested ones (e.g. the pid inside a process)
                for sub in child.iter():
                    if "id" in sub.attrib:
                        ids[sub.attrib["id"]] = (sub.tag, sub.attrib.get("fmt", ""), sub.text or "")
            values[col] = (tag, fmt, text)
        elem.clear()
        if values.get("process", ("", "", ""))[1].split(" (")[0] != proc_name:
            continue
        if values["frame"][0] == "sentinel" or values["depth"][2] not in ("0", ""):
            continue
        start = int(values["start"][2])
        duration = int(values["duration"][2])
        if duration > 0:
            frames.setdefault(values["frame"][2], []).append((start, start + duration))

    busy, first_start = [], []
    for intervals in frames.values():
        busy.append(union_ns(intervals) / 1e6)
        first_start.append(min(intervals)[0])
    if not busy:
        sys.exit(f"no GPU intervals for process '{proc_name}'")
    everything = [iv for intervals in frames.values() for iv in intervals]
    span = (max(e for _, e in everything) - min(s for s, _ in everything)) / 1e6
    total_busy = union_ns(everything) / 1e6
    print(f"{proc_name}: GPU busy {total_busy:.1f} ms over a {span:.1f} ms span "
          f"({100 * total_busy / span:.1f}% utilization)")
    first_start.sort()
    if len(sys.argv) > 4:
        try:
            game_frames = int(sys.argv[4])
        except ValueError:
            sys.exit("expected a positive game frame count")
        start, end, count = timedemo_window(first_start, sys.argv[3], game_frames)
        window = [(max(s, start), min(e, end)) for s, e in everything if e > start and s < end]
        window_busy = union_ns(window) / 1e6
        window_ms = (end - start) / 1e6
        print(f"{proc_name}: estimated timedemo window {window_ms:.0f} ms: GPU busy {window_busy:.1f} ms "
              f"({100 * window_busy / window_ms:.1f}% utilization), "
              f"{window_busy / game_frames:.3f} ms GPU per game frame ({game_frames} game frames, {count} trace frames)")
    busy.sort()
    gaps = [(b - a) / 1e6 for a, b in zip(first_start, first_start[1:])]
    interval = f"{statistics.median(gaps):.3f} ms" if gaps else "unavailable"
    pct = lambda p: busy[min(len(busy) - 1, int(len(busy) * p))]
    print(f"{proc_name}: {len(busy)} trace frames, GPU busy per trace frame median {statistics.median(busy):.3f} ms, "
          f"mean {statistics.mean(busy):.3f} ms, p95 {pct(0.95):.3f} ms, p99 {pct(0.99):.3f} ms; "
          f"median frame interval {interval}")


if __name__ == "__main__":
    main()
