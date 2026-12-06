"""Exercise the real mapping lock with authored concurrent readers and writers."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]


class Arm32MemoryLock(unittest.TestCase):
    def test_concurrent_readers_and_recursive_exclusive_mutation(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / 'memory-lock'
            build = subprocess.run(['c++', '-std=c++20', '-pthread', '-I'+str(ROOT/'dm/tools/arm32'),
                                    str(ROOT/'dm/tools/tests/fixtures/Arm32MemoryLock.cpp'), '-o', str(binary)],
                                   capture_output=True, text=True, timeout=30)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('overlapping readers and exclusive mutation passed', result.stdout)
