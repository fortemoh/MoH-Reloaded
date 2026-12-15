"""In-memory xctrace rows for the offline GPU summary."""
import contextlib
import io
from pathlib import Path
import runpy
import sys
import unittest
from unittest.mock import patch


GPU = runpy.run_path(str(Path(__file__).resolve().parents[1] / 'gpu_frame_times.py'))
MS = 1_000_000


class GPUFrameTimes(unittest.TestCase):
    def summary(self, intervals, *demo):
        rows = []
        for frame, start, duration in intervals:
            rows.append(f'<row><start>{start}</start><duration>{duration}</duration>'
                        f'<channel/><frame>{frame}</frame><latency/><depth>0</depth>'
                        '<label/><state/><uuid/><color/><process fmt="game (123)"/></row>')
        xml = io.StringIO('<data>' + ''.join(rows) + '</data>')
        output = io.StringIO()
        with patch.object(sys, 'argv', ['gpu_frame_times.py', xml, 'game', *demo]), contextlib.redirect_stdout(output):
            GPU['main']()
        return output.getvalue()

    def test_densest_window_includes_last_interval_and_excludes_next_start(self):
        # The startup and tail frames are outside the first four-frame window.
        rows = [(0, 0, MS)] + [(i, (i + 10) * MS, MS // 2) for i in range(1, 5)]
        rows.append((5, 15 * MS, MS))
        text = self.summary(rows, '0.004', '4')
        self.assertIn('estimated timedemo window 4 ms: GPU busy 2.0 ms', text)
        self.assertIn('0.500 ms GPU per game frame (4 game frames, 4 trace frames)', text)

    def test_extra_passes_overlap_and_late_work_is_clipped(self):
        # Two trace frames per game frame, plus overlapping work in one trace frame.
        rows = [(i, i * MS // 2, MS // 4) for i in range(8)]
        rows.extend([(1, MS // 2, MS // 8), (7, 3 * MS + MS // 2, MS)])
        text = self.summary(rows, '0.004', '4')
        self.assertIn('0.562 ms GPU per game frame (4 game frames, 8 trace frames)', text)

    def test_incomplete_trace_rejected_by_count_and_span(self):
        # Missing almost the entire demo, sparse but long, and many passes in a short burst.
        for starts in ([0, MS], [0, 2397 * MS], range(0, 240 * MS, MS // 10)):
            with self.subTest(last=starts[-1]), self.assertRaisesRegex(SystemExit, 'insufficient GPU trace'):
                self.summary([(i, s, 50_000) for i, s in enumerate(starts)], '2.4', '2398')

    def test_rounded_duration_and_final_tick(self):
        window = GPU['timedemo_window']
        # A real run slightly shorter than 2.4 s, with no submission for the final tick.
        starts = [i * MS for i in range(2397)]
        self.assertEqual(window(starts, '2.4', 2398), (0, 2400 * MS, 2397))
        self.assertEqual(window(starts, '2.398', 2398), (0, 2398 * MS, 2397))
        # Conversely, a run rounded down can extend through 2.45 s.
        starts = [i * 1_020_000 for i in range(2398)]
        self.assertEqual(window(starts, '2.4', 2398), (0, 2450 * MS, 2398))
        with self.assertRaisesRegex(SystemExit, 'insufficient GPU trace'):
            window(starts, '2.400', 2398)

    def test_one_frame_has_no_interval(self):
        rows = [(1, MS, MS // 2)]
        self.assertIn('median frame interval unavailable', self.summary(rows))
        self.assertIn('0.500 ms GPU per game frame', self.summary(rows, '0.001', '1'))
        with self.assertRaisesRegex(SystemExit, 'insufficient GPU trace'):
            self.summary(rows, '2.4', '2398')

    def test_empty_or_invalid_duration(self):
        with self.assertRaisesRegex(SystemExit, 'no GPU intervals'):
            self.summary([(1, 0, 0)])
        for demo in [('0', '4'), ('2.4', '0'), ('NaN', '4'), ('bad', '4'), ('2.4', 'bad')]:
            with self.subTest(demo=demo), self.assertRaisesRegex(SystemExit, 'expected a positive'):
                self.summary([(1, 0, MS)], *demo)
