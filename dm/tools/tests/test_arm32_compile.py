"""Compile-only ARM32 coverage; fixtures are authored assembly, never game bytes.
Set NX_ARM32_COMPILER to the ARM32 compiler built outside the repository.
No generated ARM64 code is executed by these tests.
"""
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools/arm32'))
from prepare import cache_key, validate_object

COMPILER = os.environ.get('NX_ARM32_COMPILER', '')


@unittest.skipUnless(COMPILER and shutil.which('clang'), 'external ARM32 compiler and clang required')
class Arm32Compile(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.layout = json.loads(subprocess.check_output([COMPILER, '--layout'], text=True))

    def assemble(self, text):
        source, elf = self.root / 'fixture.s', self.root / 'fixture.o'
        source.write_text('.syntax unified\n.text\n' + text + '\n')
        r = subprocess.run(['clang', '-target', 'armv7-none-eabi', '-c', str(source), '-o', str(elf)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        data = elf.read_bytes()
        offset, = struct.unpack_from('<I', data, 32)
        size, count, strings = struct.unpack_from('<HHH', data, 46)
        sections = [struct.unpack_from('<10I', data, offset + size*i) for i in range(count)]
        names = data[sections[strings][4]:sections[strings][4]+sections[strings][5]]
        sec = next(s for s in sections if names[s[0]:].split(b'\0')[0] == b'.text')
        return data[sec[4]:sec[4]+sec[5]]

    def compile(self, text, thumb=False):
        image, seeds, obj = self.root / 'image', self.root / 'seeds', self.root / 'code.a32obj'
        image.write_bytes(self.assemble(text))
        seeds.write_text('100000000\n' if thumb else '0\n')
        r = subprocess.run([COMPILER, str(image), str(image.stat().st_size), '0', str(seeds), str(obj)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        summary = validate_object(obj, self.layout['link_target_count'])
        self.assertGreater(summary['blocks'], 0)
        raw = obj.read_bytes()
        desc, end, nbytes, nrel, nlinks = struct.unpack_from('<5Q', raw, 16)
        code = list(struct.unpack_from('<' + 'I'*(nbytes//4), raw, 56))
        at = 56 + nbytes
        rels = [struct.unpack_from('<QQ', raw, at+i*16) for i in range(nrel)]
        return obj, code, rels

    def test_arm_arithmetic_and_return(self):
        self.compile('.arm\nmov r0, #7\nadd r0, r0, #5\nbx lr')

    def test_thumb_arithmetic_and_return(self):
        self.compile('.thumb\nmovs r0, #7\nadds r0, #5\nbx lr\nnop', thumb=True)

    def test_thread_read_only_register_has_no_embedded_host_pointer(self):
        _, code, _ = self.compile('.arm\nmrc p15, 0, r0, c13, c0, 3\nbx lr')
        loads = [((v>>10)&0xfff)*4 for v in code if v&0xffc00000 == 0xb9400000]
        self.assertIn(self.layout['tpidruro_offset'], loads)

    def test_thread_read_write_register(self):
        _, code, _ = self.compile('.arm\nmcr p15, 0, r0, c13, c0, 2\nmrc p15, 0, r1, c13, c0, 2\nbx lr')
        stores = [((v>>10)&0xfff)*4 for v in code if v&0xffc00000 == 0xb9000000]
        self.assertIn(self.layout['tpidrurw_offset'], stores)

    def test_counter_uses_symbolic_runtime_binding(self):
        _, _, rels = self.compile('.arm\nmrrc p15, 0, r0, r1, c14\nbx lr')
        self.assertIn(self.layout['counter_target'], [target for _, target in rels])

    def test_legacy_barrier_keeps_native_ordering(self):
        _, code, _ = self.compile('.arm\nmcr p15, 0, r0, c7, c10, 5\nbx lr')
        self.assertIn(0xd5033fbf, code)  # DMB SY

    def test_absent_coprocessor_raises_conditional_exception(self):
        _, code, rels = self.compile('.arm\nstceq p2, c4, [r0], #48\nbx lr')
        self.assertIn(self.layout['exception_target'], [target for _, target in rels])
        self.assertTrue(any(v&0xff000010 == 0x54000000 for v in code))

    def test_truncated_object_is_rejected(self):
        obj, _, _ = self.compile('.arm\nsvc #1\nbx lr')
        obj.write_bytes(obj.read_bytes()[:-1])
        with self.assertRaises(ValueError):
            validate_object(obj, self.layout['link_target_count'])

    def test_cache_key_tracks_source_and_compiler(self):
        a, b, c = [self.root / n for n in ('image', 'seeds', 'compiler')]
        for p in (a, b, c):
            p.write_bytes(b'initial')
        key = cache_key(a, b, c)
        self.assertEqual(cache_key(a, b, c), key)
        for p in (a, b, c):
            p.write_bytes(b'changed')
            self.assertNotEqual(cache_key(a, b, c), key)
            p.write_bytes(b'initial')

    def test_invalid_text_extent_does_not_publish_object(self):
        image, seeds, obj = [self.root / n for n in ('image', 'seeds', 'code')]
        image.write_bytes(b'\0'*4); seeds.write_text('0\n')
        r = subprocess.run([COMPILER, str(image), '4096', '0', str(seeds), str(obj)], capture_output=True)
        self.assertNotEqual(r.returncode, 0)
        self.assertFalse(obj.exists())


if __name__ == '__main__': unittest.main()
