"""Check software context dispatch independently of a game's translated code."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class Arm32CoreExecutor(unittest.TestCase):
    def test_software_contexts_native_services_errors_and_concurrent_reuse(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'core-executor'
            build = subprocess.run(['c++', '-std=c++20', '-pthread', '-I'+str(ROOT/'dm/tools/arm32'),
                                    str(ROOT/'dm/tools/tests/fixtures/Arm32CoreExecutor.cpp'), '-o', str(binary)],
                                   capture_output=True, text=True, timeout=30)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('Software FIFO, native service identity, independent cores, errors and concurrent reuse passed', result.stdout)
