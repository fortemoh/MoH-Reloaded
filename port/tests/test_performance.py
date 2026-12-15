"""Offline checks. Run python3 -m unittest discover -s port/tests."""
import contextlib
import io
import os
from pathlib import Path
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from xml.etree.ElementTree import Element

PORT = Path(__file__).resolve().parents[1]
DEMO = 'bench_mohdm6.dm_8'


class Benchmark(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.port = root / 'port'
        self.home = root / 'home.noindex/main'
        (self.port / 'bench').mkdir(parents=True)
        for name in ['env.sh', 'bench.sh', 'bench/' + DEMO]:
            shutil.copy(PORT / name, self.port / name)
        runner = self.port / 'run.sh'
        runner.write_text(r'''#!/bin/bash
while [ "$1" != cl_timedemoLog ]; do shift || exit 1; done
log="$OMM_HOME/main/$2"
mkdir -p "$(dirname "$log")"
n=${log##*-}
if [ "$n" = trace.txt ]; then kind="$CASES"; else kind=$(echo "$CASES" | cut -d, -f"${n%.txt}"); fi
[ "$kind" = empty ] && exit 0
echo "${FAKE_FRAMES:-2398} frames 2.4 seconds 999.6 fps 1.0/1.0/2.0/0.0 ms"
[ "$kind" = legacy ] || echo 'timedemo work: 0.200 ms/frame (wall 1.000, frame limiter wait 0.800)'
[ "$kind" = missing ] && exit 0
awk -v k="$kind" 'BEGIN {
    print "# fixture"
    for (i=0; i<2397-(k=="short"); ++i)
        print (k=="legacy" ? "1" : k=="bad" ? "1 5x" : k=="ok" ? "1 200" : "1 900")
}' > "$log"
[ "$kind" != crash ] || exit 42
''')
        runner.chmod(0o700)

    def bench(self, cases, **env):
        return subprocess.run(['/bin/bash', str(self.port / 'bench.sh'), 'run', 'metal', str(len(cases.split(',')))],
                              env=dict(os.environ, CASES=cases, BENCH_LEGACY_MS='0') | env,
                              text=True, capture_output=True, timeout=15)

    def test_success(self):
        r = self.bench('ok,ok')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('200/200/200/200/200 us (4794 frames)', r.stdout)

    def test_failed_trials_excluded_and_later_runs_attempted(self):
        r = self.bench('crash,ok,short,empty,bad,ok')
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(r.stdout.count('FAILED'), 4, r.stdout)
        self.assertIn('200/200/200/200/200 us (4794 frames)', r.stdout)

    def test_missing_and_stale(self):
        self.assertEqual(self.bench('ok').returncode, 0)
        self.assertNotEqual(self.bench('missing').returncode, 0)
        self.assertNotEqual(self.bench('ok', FAKE_FRAMES='2397').returncode, 0)
        (self.home / 'demos' / DEMO).write_bytes(b'stale')
        self.assertNotEqual(self.bench('ok').returncode, 0)
        (self.port / 'bench' / DEMO).write_bytes(b'stale')
        self.assertNotEqual(self.bench('ok').returncode, 0)

    def test_trace_rejects_a_crash_before_export(self):
        # This stub never records a system trace or launches a game.
        with (self.port / 'env.sh').open('a') as env:
            env.write('\nsleep() { :; }\nxcrun() { echo "$*" >> "$OMM_PORT/calls"; }\n')
        r = subprocess.run(['/bin/bash', str(self.port / 'bench.sh'), 'trace', 'metal'],
                           env=dict(os.environ, CASES='crash'), capture_output=True, text=True, timeout=10)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('FAILED (exit 42', r.stderr)
        self.assertNotIn('export', (self.port / 'calls').read_text())

    def test_legacy_explicit_only(self):
        self.assertNotEqual(self.bench('legacy').returncode, 0)
        r = self.bench('legacy', BENCH_LEGACY_MS='1')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn('p50', r.stdout)


class Trace(unittest.TestCase):
    def run_trace(self, rows, requests=(1000,), log='tag 1 commit 1000 gpu 1200 present 2000', ids=False, drawable=1559):
        def field(x):
            el = Element('value')
            el.text = str(x)
            return el

        tables = {
            'time-info': [{'mabs-epoch': field(0)}],
            'displayed-surfaces-interval': [
                {'display-name': field(name), 'start': field(us * 1000),
                 'event-label': field(f'mohreloaded (123):Frame {ids}'),
                 'direct-to-display': field('yes'), 'resolution': field('1920x1080')}
                for name, us, ids in rows],
            'ca-client-presented-handler': [],
            'ca-client-present-request': [{'process': field('mohreloaded (123)'), 'timestamp': field(1000 * t)}
                                          for t in requests],
        }
        if ids:
            tables['ca-client-present-request'][0]['surface-id'] = field(37)
            tables['ca-client-presented-handler'].append(
                {'process': field('mohreloaded (123)'), 'status': field(2), 'drawable-id': field(drawable)})
        out = io.StringIO()
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(out):
            path = Path(d) / 'trace.log'
            path.write_text('cl_latencyStats frame: ' + log + '\n')
            with patch.object(sys, 'argv', ['display_trace.py', 'stub', str(path)]):
                main = runpy.run_path(str(PORT / 'display_trace.py'))['main']
                main.__globals__.update(PROCESS='mohreloaded', table=lambda trace, schema: tables[schema])
                main()
        return out.getvalue()

    def test_swap_cadence_and_first_drawable(self):
        rows = [('A', 2000, '1'), ('A', 2000, '2'), ('A', 5125, '3, 4'), ('B', 1000, '1')]
        out = self.run_trace(rows, ids=True, drawable=0)
        self.assertIn('game swaps 2 starts in 0.003 s (320.0/s)', out)
        self.assertIn('game swaps 1 starts (rate unavailable)', out)
        self.assertNotIn('one shown handler', out)
        out = self.run_trace(rows, log='tag 1 commit 1000 gpu 1200 present 2000 drawable 0',
                             ids=True, drawable=0)
        self.assertIn('one shown handler in trace: 1/1', out)

    def test_all_displays_and_full_window(self):
        exact = ('A', 2000, '1')
        for offset in (0, -2, 2):
            for rows in ([exact, ('B', 2000 + offset, '2')], [('B', 2000 + offset, '2'), exact]):
                out = self.run_trace(rows)
                self.assertIn("fallback matches 1, by display: {'A': 1}", out)
                self.assertIn('tied requests): 1', out)
                self.assertIn('p50 0', out)

    def test_boundary_ids_ties_and_invalid(self):
        out = self.run_trace([('A', 1999, '2'), ('B', 2002, '3, 1'), ('B', 2002, '4')])
        self.assertIn("by display: {'B': 1}", out)
        self.assertIn('p50 1', out)
        self.assertIn('game swap: 0', self.run_trace([('A', 1997, '1')]))
        for requests in [(900, 1100), (1000, 1000), (990, 990)]:
            out = self.run_trace([('A', 2000, '1,2')], requests)
            self.assertIn('tied requests): 1', out)
            self.assertIn('fallback matches 0', out)
        self.assertIn('valid probe presents: 0', self.run_trace([], log='tag 0 commit 10 gpu 11 present -1'))
        self.assertIn('without a nearby request: 1', self.run_trace([], requests=()))

    def test_late_submit(self):
        out = self.run_trace([('A', 2000, '2')], (1000, 1650),
                             'tag 1 commit 1000 gpu 1200 present 2000 lateCommit 1640 lateGpu 1800')
        self.assertIn("by display: {'A': 1}", out)


    def test_trace_start_offset_and_surface_reuse(self):
        log = 'tag 1 commit 1000 gpu 1200 present 2000 lateCommit 0 lateGpu 0 drawable 1559'
        out = self.run_trace([('A', 2000, '2:Surface 37'), ('B', 2000, '1:Surface 39')], log=log, ids=True)
        self.assertIn('one shown handler in trace: 1/1', out)
        self.assertIn('surface matches 1/1', out)
        self.assertIn("by display: {'A': 1}", out)
        out = self.run_trace([('B', 2000, '1:Surface 39')], log=log.replace('1559', '1560'), ids=True)
        self.assertIn('one shown handler in trace: 0/1', out)
        self.assertIn('surface matches 0/1', out)
        self.assertIn('by display: {}', out)
