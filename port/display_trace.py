#!/usr/bin/env python3
"""Surface swaps recorded by the compositor, from an Instruments Metal System Trace (port/latency.sh with TRACE=1).

  display_trace.py <trace> [game log written with cl_latencyStats 2]

Per display: cadence of distinct swap starts and starts with a game frame, whether they went direct to display
(and the reason Core Animation gives when not), and the status of the game's presented handlers (2 = shown
with a time, 3 = reported as never shown). Check drawable IDs against handlers separately from the
nearest request's surface at a swap. The latter is a heuristic because surfaces are reused. On traces
without surface IDs the fallback assumes frames start at 1 and wrap at 1000, which can be wrong.
PROCESS=<name> looks at another process's frames instead of the game's (mohreloaded; openmohaa for a build from before the rename; e.g. a test program).
"""
import bisect
import collections
import os
import re
import subprocess
import sys
import xml.etree.ElementTree as ET

PROCESS = os.environ.get('PROCESS', 'mohreloaded')  # the process whose frames are looked at (openmohaa: a build from before the rename)


def table(trace, schema):
    xml = subprocess.run(['xcrun', 'xctrace', 'export', '--input', trace, '--xpath',
                          f'/trace-toc/run[@number="1"]/data/table[@schema="{schema}"]'],
                         capture_output=True, check=True).stdout
    root = ET.fromstring(xml)
    names = [c.find('mnemonic').text for c in root.iter('col')]
    ids, out = {}, []
    for row in root.iter('row'):
        vals = {}
        for name, el in zip(names, row):
            if 'ref' in el.attrib:
                el = ids[el.attrib['ref']]
            else:
                for sub in el.iter():
                    if 'id' in sub.attrib:
                        ids[sub.attrib['id']] = sub
            vals[name] = el
        out.append(vals)
    return out


def fmt(el):
    return el.attrib.get('fmt') or el.text or ''


def pct(a, f):
    return a[min(len(a) - 1, int(f * len(a)))]


def cadence(rows):
    # Multiple surfaces can share a swap. N distinct starts span N - 1 intervals.
    starts = sorted({int(row['start'].text) for row in rows})
    if len(starts) < 2:
        return f'{len(starts)} starts (rate unavailable)'
    span = (starts[-1] - starts[0]) / 1e9
    return f'{len(starts)} starts in {span:.3f} s ({(len(starts) - 1) / span:.1f}/s)'


def main():
    trace = sys.argv[1]
    info = table(trace, 'time-info')[0]
    scale = fmt(info['timebase-info']) if 'timebase-info' in info else '125/3'  # older Apple Silicon exports
    numer, denom = map(int, scale.split('/'))
    epoch_us = int(info['mabs-epoch'].text) * numer / denom / 1000
    game = re.compile(r'(?<![\w.-])' + re.escape(PROCESS) + r' \(\d+\)')
    frame = re.compile(game.pattern + r':Frame (\d+(?:,\s*\d+)*)(?::Surface (\d+))?')

    swaps = table(trace, 'displayed-surfaces-interval')
    by_display = collections.defaultdict(list)
    for v in swaps:
        by_display[fmt(v['display-name'])].append(v)
    frames_at = collections.defaultdict(list)  # rounded host us -> all (display, frame IDs) rows
    for name, vs in sorted(by_display.items()):
        ours = [v for v in vs if game.search(fmt(v['event-label']))]
        direct = collections.Counter(fmt(v['direct-to-display']) for v in ours)
        reasons = collections.Counter()
        for v in ours:
            for m in re.finditer(re.escape(PROCESS) + r' \(\d+\):[^/]*?cannot go direct to display due to ([^/)]*)', fmt(v['event-label'])):
                reasons[m.group(1).strip()] += 1
            t = round(epoch_us + int(v['start'].text) / 1000)
            labels = list(frame.finditer(fmt(v['event-label'])))
            frames = {int(f) for m in labels for f in m[1].split(',')}
            surfaces = {int(m[2]) for m in labels if m[2]}
            frames_at[t].append((name, frames, surfaces))
        res = collections.Counter(fmt(v['resolution']) for v in vs)
        print(f'{name} {", ".join(res)}: all swaps {cadence(vs)}, game swaps {cadence(ours)}; '
              f'game rows by direct-to-display status: {dict(direct)}')
        for r, c in reasons.most_common(3):
            print(f'    not direct ({c}x): {r}')

    handlers = [v for v in table(trace, 'ca-client-presented-handler') if game.fullmatch(fmt(v['process']))]
    print('the game\'s presented handlers by status (2 = shown with a time, 3 = never shown):',
          dict(collections.Counter(v['status'].text for v in handlers)))

    if len(sys.argv) < 3:
        return
    # Real traces can start at Frame 2 (or later). A request's IOSurface can
    # distinguish simultaneous swaps even when the ordinal estimate is wrong.
    rows = sorted((v for v in table(trace, 'ca-client-present-request') if game.fullmatch(fmt(v['process']))),
                  key=lambda v: int(v['timestamp'].text))
    requests = [epoch_us + int(v['timestamp'].text) / 1000 for v in rows]
    surfaces = [int(v['surface-id'].text) if 'surface-id' in v and v['surface-id'].text else None for v in rows]
    shown = collections.Counter(int(v['drawable-id'].text) for v in handlers
                                if v['status'].text == '2' and 'drawable-id' in v and v['drawable-id'].text)
    probe = []
    with open(sys.argv[2], errors='replace') as log:
        for line in log:
            m = re.match(r'cl_latencyStats frame: tag -?\d+ commit (\d+) gpu (-?\d+) present (-?\d+)'
                         r'(?: lateCommit (\d+) lateGpu \d+)?(?: drawable (\d+))?', line)
            if m:
                # A late drawable's request belongs to the final pass, not the scene submission.
                commit, present, late = int(m[1]), int(m[3]), int(m[4] or 0)
                if present > 0 and present >= (late or commit) >= commit > 0:
                    probe.append((late or commit, present, int(m[5]) if m[5] is not None else None))
    times = sorted(frames_at)
    matched = same_frame = ambiguous = outside = 0
    drawable_hits = drawable_count = surface_hits = surface_count = 0
    nearest = []
    by_match = collections.Counter()
    for commit, present, drawable in probe:
        i = bisect.bisect_left(requests, commit)
        near = [(abs(requests[j] - commit), j) for j in (i - 1, i) if 0 <= j < len(requests)]
        if not near or min(near)[0] > 2000:
            outside += 1
            continue
        if drawable is not None:
            drawable_count += 1
            drawable_hits += shown[drawable] == 1
        _, k = min(near)
        tied = (len(near) == 2 and near[0][0] == near[1][0])
        tied |= k + 1 < len(requests) and requests[k + 1] == requests[k]
        tied |= k > 0 and requests[k - 1] == requests[k]
        j = bisect.bisect_left(times, present)
        if times:
            nearest.append(min((present - times[x] for x in (j - 1, j) if 0 <= x < len(times)), key=abs))
        lo = bisect.bisect_left(times, present - 2)
        hi = bisect.bisect_right(times, present + 2)
        rows = [row for t in times[lo:hi] for row in frames_at[t]]
        if not rows:
            continue
        matched += 1
        ambiguous += tied or len(rows) > 1
        if tied:
            continue
        if surfaces[k] is not None and any(ids for _, _, ids in rows):
            displays = {name for name, _, ids in rows if surfaces[k] in ids}
            surface_count += 1
            surface_hits += bool(displays)
        else:
            displays = {name for name, frames, _ in rows if (k + 1) % 1000 in frames}
            same_frame += bool(displays)
        by_match.update(displays)

    print(f'valid probe presents: {len(probe)}, without a nearby request: {outside}, '
          f'within 2 us of a game swap: {matched}, ambiguous (multiple swaps or tied requests): {ambiguous}')
    if drawable_count:
        print(f'probe drawable IDs with one shown handler in trace: {drawable_hits}/{drawable_count}')
    print(f'nearest request heuristic (including ambiguous swaps, excluding request ties): '
          f'surface matches {surface_hits}/{surface_count}, ordinal fallback matches {same_frame}, '
          f'by display: {dict(sorted(by_match.items()))}')
    if nearest:
        nearest.sort()
        print(f'present - nearest game swap (us) p5 {pct(nearest, .05):.0f} '
              f'p50 {pct(nearest, .5):.0f} p95 {pct(nearest, .95):.0f}')


if __name__ == '__main__':
    main()
