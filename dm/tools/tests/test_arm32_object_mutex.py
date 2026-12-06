"""Exercise the opt-in Apple registry mutex without game inputs."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


@unittest.skipUnless(sys.platform == 'darwin', 'Apple unfair lock required')
class Arm32ObjectMutex(unittest.TestCase):
    def test_recursive_registry_lock_and_concurrent_thread_reuse(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'object-mutex'
            build = subprocess.run(['c++', '-std=c++20', '-O2', '-pthread',
                                    '-I'+str(ROOT/'dm/tools/arm32'),
                                    str(ROOT/'dm/tools/tests/fixtures/Arm32ObjectMutex.cpp'),
                                    '-o', str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('Recursive registry mutex and concurrent reuse passed in both modes', result.stdout)
