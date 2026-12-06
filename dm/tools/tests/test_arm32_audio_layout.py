"""Authored wire-format fixtures for the shared ARM32 audio decoder."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class Arm32AudioLayout(unittest.TestCase):
    def test_both_formats_and_bounds(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'audio-layout'
            build = subprocess.run(['c++', '-std=c++20', '-I'+str(ROOT/'dm/tools/arm32'),
                                    str(ROOT/'dm/tools/tests/fixtures/Arm32AudioCommandLayout.cpp'), '-o', str(binary)],
                                   capture_output=True, text=True, timeout=30)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('both ARM32 audio command formats', result.stdout)
