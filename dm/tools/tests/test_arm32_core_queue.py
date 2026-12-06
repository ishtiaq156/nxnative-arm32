"""Exercise the real per-core handoff with authored concurrent callers."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class Arm32CoreQueue(unittest.TestCase):
    def test_fifo_exclusion_independence_and_reused_waiter_progress(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'core-turn-queue'
            build = subprocess.run(['c++', '-std=c++20', '-pthread', '-I'+str(ROOT/'dm/tools/arm32'),
                                    str(ROOT/'dm/tools/tests/fixtures/Arm32CoreTurnQueue.cpp'), '-o', str(binary)],
                                   capture_output=True, text=True, timeout=30)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('FIFO handoff, no barging, independent cores and contended waiter reuse passed', result.stdout)
