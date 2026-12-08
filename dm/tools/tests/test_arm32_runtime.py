"""Execute authored ARM/Thumb code through imported offline blocks, never game bytes."""
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest

COMPILER = os.environ.get('NX_ARM32_COMPILER', '')
RUNTIME = os.environ.get('NX_ARM32_RUNTIME', '')
CALLBACK_HOST = os.environ.get('NX_ARM32_CALLBACK_HOST', '')


@unittest.skipUnless(COMPILER and RUNTIME, 'external ARM32 compiler and runtime required')
class Arm32Runtime(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def fixture(self, assembly, mutate=None, *, name='fixture', base=0x08000000, append=False, extra_seeds=(), extended=False):
        src, elf = self.root / 'source.s', self.root / 'source.o'
        src.write_text('.syntax unified\n.text\n.arm\n' + assembly + '\n')
        subprocess.run(['clang', '-target', 'armv7-none-eabi', '-c', str(src), '-o', str(elf)], check=True, capture_output=True)
        raw = elf.read_bytes()
        off, = struct.unpack_from('<I', raw, 32)
        size, count, strings = struct.unpack_from('<HHH', raw, 46)
        sections = [struct.unpack_from('<10I', raw, off+size*i) for i in range(count)]
        names = raw[sections[strings][4]:sections[strings][4]+sections[strings][5]]
        sec = next(s for s in sections if names[s[0]:].split(b'\0')[0] == b'.text')
        code = raw[sec[4]:sec[4]+sec[5]]
        dynamic, strings, symbols, hashes, data = (0x400, 0x500, 0x900, 0xb00, 0x1000) if extended else (0x100, 0x200, 0x400, 0x600, 0x800)
        self.assertLessEqual(len(code), dynamic-0x40)
        image = bytearray(data*2)
        struct.pack_into('<I', image, 4, 8)
        struct.pack_into('<II', image, 8, 0x30444f4d, dynamic-8)
        entries = [(4, hashes), (5, strings), (6, symbols), (11, 16), (0, 0)]
        for i, row in enumerate(entries): struct.pack_into('<II', image, dynamic+i*8, *row)
        start_name = b'\0_ZN2nn4init5StartEjjPFvvES2_\0'
        image[strings:strings+len(start_name)] = start_name
        struct.pack_into('<IIIBBH', image, symbols+16, 1, 0x40, len(code), 0x12, 0, 1)
        struct.pack_into('<5I', image, hashes, 1, 2, 1, 0, 0)
        image[0x40:0x40+len(code)] = code
        if mutate: mutate(image)
        (self.root / (name+'.image')).write_bytes(image)
        (self.root / (name+'.seeds')).write_text(''.join(f'{base+offset:x}\n' for offset in (0x40, *extra_seeds)))
        result = subprocess.run([COMPILER, str(self.root/(name+'.image')), str(dynamic), str(base), str(self.root/(name+'.seeds')), str(self.root/(name+'.a32obj'))], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        image_hash = hashlib.sha256((self.root/(name+'.image')).read_bytes()).hexdigest()
        obj_hash = hashlib.sha256((self.root/(name+'.a32obj')).read_bytes()).hexdigest()
        with (self.root/'modules.tsv').open('a' if append else 'w') as manifest:
            manifest.write(f'{name}\t{base}\t{dynamic}\t{data}\t4096\t{image_hash}\t{obj_hash}\n')

    def boot(self):
        return subprocess.run([RUNTIME, str(self.root)], capture_output=True, text=True, timeout=30)

    def test_cached_arithmetic_executes_without_retranslating_the_module(self):
        self.fixture('mov r0, #7\nadd r0, r0, #5\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xc', r.stderr)
        self.assertIn('module reads=0', r.stderr)

    def test_diagnostic_ticks_are_preserved_across_slices(self):
        self.fixture('mov r0, #0\nmovw r1, #4096\nloop:\nadd r0, r0, #1\nsubs r1, r1, #1\nbne loop\nbx lr')
        for executor in ('0', '1'):
            with self.subTest(executor=executor):
                r = subprocess.run([RUNTIME, str(self.root)], capture_output=True,
                                   text=True, timeout=30,
                                   env=dict(os.environ, DM_ARM32_CORE_EXECUTOR=executor))
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x1000', r.stderr)
                self.assertIn('ticks=12292\n', r.stderr)

    def test_thread_register_read(self):
        self.fixture('mrc p15, 0, r0, c13, c0, 3\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xf0000000', r.stderr)

    def test_thread_register_write_is_per_cpu(self):
        self.fixture('mov r0, #123\nmcr p15, 0, r0, c13, c0, 2\nmrc p15, 0, r0, c13, c0, 2\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x7b', r.stderr)

    def test_counter_link_is_callable(self):
        self.fixture('mrrc p15, 0, r0, r1, c14\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('ARM32 Start returned', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_clock_query_preserves_flags_and_unrelated_registers_on_both_paths(self):
        self.fixture('''push {r4, lr}
mov r4, #19
mov r2, #5
vmov.f32 s16, #0.5
cmp r4, r4
svc #0x1e
moveq r0, #7
movne r0, #0
add r0, r0, r2
add r0, r0, r4
vmov r1, s16
lsr r1, r1, #28
add r0, r0, r1
pop {r4, pc}''')
        for inline in ('0', '1'):
            with self.subTest(inline=inline):
                r = subprocess.run([CALLBACK_HOST, str(self.root)], capture_output=True,
                                   text=True, timeout=30,
                                   env=dict(os.environ, DM_ARM32_INLINE_TICK=inline))
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x22', r.stderr)

    def test_memory_barrier_is_executable(self):
        self.fixture('mcr p15, 0, r0, c7, c10, 5\nmov r0, #1\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    def test_unavailable_coprocessor_condition_false_does_not_fault(self):
        self.fixture('cmp r0, #0\nstceq p2, c4, [r0], #48\nmov r0, #12\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xc', r.stderr)

    def test_unavailable_coprocessor_condition_true_faults(self):
        self.fixture('mov r0, #0\ncmp r0, #0\nstceq p2, c4, [r0], #48\nbx lr')
        r = self.boot()
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('ARM32 exception', r.stderr)

    def test_unimplemented_service_fails_instead_of_returning_success(self):
        self.fixture('svc #0x123\nbx lr')
        r = self.boot()
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('SVC 0x123', r.stderr)

    def test_guest_break_reports_result_without_hiding_the_abort(self):
        self.fixture('mov r0, #0\nadr r1, result\nmov r2, #4\nsvc #0x26\nbx lr\nresult: .word 0x202')
        r = self.boot()
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('Guest Break reason=0x0 Result=0x202', r.stderr)

    def test_guest_break_with_unmapped_result_still_reports_abort(self):
        self.fixture('mov r0, #0\nmov r1, #4\nmov r2, #4\nsvc #0x26\nbx lr')
        r = self.boot()
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('Guest Break reason=0x0 Result=<unreadable>', r.stderr)

    def test_get_info_returns_u64_in_r1_r2(self):
        self.fixture('mov r0, #0\nmov r1, #13\nmov r2, #0\nmov r3, #0\nsvc #0x29\nmov r0, r1\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xffe00000', r.stderr)

    def test_get_info_non_system_total_matches_application_pool(self):
        self.fixture('mov r0, #0\nmov r1, #21\nmovw r2, #0x8001\nmovt r2, #0xffff\nmov r3, #0\nsvc #0x29\nmov r0, r1\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xc0000000', r.stderr)

    def test_get_info_non_system_used_tracks_heap_and_matches_used_memory(self):
        self.fixture('''mov r0, #0
mov r1, #22
mov r2, #0
mov r3, #0
svc #0x29
mov r4, r1
mov r1, #0x200000
svc #1
mov r0, #0
mov r1, #22
mov r2, #0
mov r3, #0
svc #0x29
mov r5, r1
mov r0, #0
mov r1, #7
mov r2, #0
mov r3, #0
svc #0x29
cmp r1, r5
subeq r0, r5, r4
movne r0, #0
bx lr''')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x200000', r.stderr)

    def test_query_memory_uses_40_byte_ilp32_layout_and_ignores_r3(self):
        self.fixture('sub sp, sp, #64\nmov r0, sp\nadd r1, sp, #48\nmov r2, sp\nmov r3, #123\nsvc #6\nldr r0, [sp, #16]\nldr r1, [sp, #24]\nadd r0, r0, r1\nadd sp, sp, #64\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xe', r.stderr)  # stack state 11, RW permission 3

    def test_jump_slot_replaces_resolver_addend(self):
        def reloc(image):
            struct.pack_into('<6I', image, 0x120, 17, 0x700, 18, 8, 0, 0)
            struct.pack_into('<II', image, 0x700, 0x820, (1 << 8) | 22)
            struct.pack_into('<I', image, 0x820, 0x5555)
        self.fixture('movw r1, #0x820\nmovt r1, #0x800\nldr r0, [r1]\nbx lr', reloc)
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x8000040', r.stderr)

    def test_horizon_subsdk_symbol_precedes_sdk_despite_cache_order(self):
        def symbols(image, defined):
            raw = b'duplicate_codec\0'
            image[0x240:0x240+len(raw)] = raw
            struct.pack_into('<IIIBBH', image, 0x420, 0x40, 0x40 if defined else 0, 8 if defined else 0, 0x12, 0, int(defined))
            struct.pack_into('<I', image, 0x604, 3)
            if defined:
                # Only main exports Start, the other modules export the codec.
                struct.pack_into('<IIIBBH', image, 0x410, 1, 0, 0, 0x10, 0, 0)
            else:
                struct.pack_into('<6I', image, 0x120, 17, 0x700, 18, 8, 0, 0)
                struct.pack_into('<II', image, 0x700, 0x820, (2 << 8) | 22)
        self.fixture('push {lr}\nmovw ip, #0x820\nmovt ip, #0x800\nldr ip, [ip]\nblx ip\npop {pc}', lambda image: symbols(image, False), name='main')
        self.fixture('mov r0, #17\nbx lr', lambda image: symbols(image, True), name='sdk', base=0x18000000, append=True)
        self.fixture('mov r0, #19\nbx lr', lambda image: symbols(image, True), name='subsdk10', base=0x28000000, append=True)
        self.fixture('mov r0, #42\nbx lr', lambda image: symbols(image, True), name='subsdk2', base=0x20000000, append=True)
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x2a', r.stderr)

    def test_horizon_initializes_sdk_then_subsdk_then_main(self):
        def init(image, main):
            struct.pack_into('<II', image, 0x120, 12, 0x40 if not main else 0x50)
            struct.pack_into('<II', image, 0x128, 0, 0)
            if not main:
                struct.pack_into('<IIIBBH', image, 0x410, 1, 0, 0, 0x10, 0, 0)
        self.fixture('push {lr}\nblx r3\nmov r0, #7\npop {pc}\nbx lr', lambda image: init(image, True), name='main', extra_seeds=(0x50,))
        self.fixture('bx lr', lambda image: init(image, False), name='sdk', base=0x18000000, append=True)
        self.fixture('bx lr', lambda image: init(image, False), name='subsdk0', base=0x28000000, append=True)
        self.fixture('bx lr', lambda image: init(image, False), name='subsdk2', base=0x20000000, append=True)
        self.fixture('bx lr', lambda image: init(image, False), name='subsdk10', base=0x10000000, append=True)
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertLess(r.stderr.index('sdk: DT_INIT'), r.stderr.index('subsdk10: DT_INIT'))
        self.assertLess(r.stderr.index('subsdk10: DT_INIT'), r.stderr.index('subsdk2: DT_INIT'))
        self.assertLess(r.stderr.index('subsdk2: DT_INIT'), r.stderr.index('subsdk0: DT_INIT'))
        self.assertLess(r.stderr.index('subsdk0: DT_INIT'), r.stderr.index('main: DT_INIT'))
        self.assertIn('returned r0=0x7', r.stderr)

    def test_newer_start_receives_rtld_finalizers_on_the_stack(self):
        def lifecycle(image, main):
            struct.pack_into('<6I', image, 0x120, 12, 0x60 if main else 0x40,
                             13, 0x60 if main else 0x40, 0, 0)
            if main:
                symbol = b'\0_ZN2nn4init5StartEjjPFvvES2_S2_\0'
                image[0x200:0x200+len(symbol)] = symbol
            else:
                struct.pack_into('<IIIBBH', image, 0x410, 1, 0, 0, 0x10, 0, 0)
        self.fixture("""push {r4, lr}
ldr r4, [sp, #8]
blx r2
blx r3
blx r4
mov r0, #42
pop {r4, pc}
nop
nop
bx lr""", lambda image: lifecycle(image, True), name='main', extra_seeds=(0x60,))
        self.fixture('bx lr', lambda image: lifecycle(image, False), name='sdk', base=0x18000000, append=True)
        self.fixture('bx lr', lambda image: lifecycle(image, False), name='subsdk0', base=0x28000000, append=True)
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        order = ['rtld initialization callback', 'sdk: DT_INIT', 'subsdk0: DT_INIT', 'main: DT_INIT',
                 'main: DT_FINI', 'subsdk0: DT_FINI', 'sdk: DT_FINI', 'returned r0=0x2a']
        positions = [r.stderr.index(line) for line in order]
        self.assertEqual(positions, sorted(positions))

    def test_read_only_module_write_stops(self):
        self.fixture('mov r0, #0x8000000\nstr r0, [r0]\nbx lr')
        r = self.boot()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('read-only module', r.stderr)

    def test_signal_key_clears_aligned_guest_word_without_waiters(self):
        self.fixture('movw r0, #0x821\nmovt r0, #0x800\nmov r2, #1\nstr r2, [r0, #-1]\nmvn r1, #0\nsvc #0x1d\nldr r0, [r0, #-1]\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x0', r.stderr)

    def test_signal_key_cannot_write_unmapped_memory(self):
        self.fixture('mov r0, #0\nmov r1, #1\nsvc #0x1d\nbx lr')
        r = self.boot()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('invalid guest write', r.stderr)

    def test_three_gb_heap_stops_before_thread_local_region(self):
        self.fixture('mrc p15, 0, r3, c13, c0, 3\nmov r0, #13\nstr r0, [r3]\nmov r1, #0xc0000000\nsvc #1\nmovw r2, #0xfffc\nmovt r2, #0xbfff\nadd r2, r2, r1\nmov r0, #31\nstr r0, [r2]\nldr r0, [r3]\nldr r1, [r2]\nadd r0, r0, r1\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x2c', r.stderr)

    def test_oversized_heap_returns_out_of_memory(self):
        self.fixture('movw r1, #0\nmovt r1, #0xc020\nsvc #1\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xd001', r.stderr)

    def test_thread_priority_round_trip(self):
        self.fixture('movw r0, #0x1001\nmov r1, #29\nsvc #0xd\nmovw r1, #0x1001\nsvc #0xc\nmov r0, r1\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1d', r.stderr)

    def test_thread_affinity_round_trip_uses_split_u64_output(self):
        self.fixture('movw r0, #0x1001\nmov r1, #2\nmov r2, #4\nmov r3, #0\nsvc #0xf\nmovw r2, #0x1001\nsvc #0xe\nadd r0, r1, r2\nadd r0, r0, r3\nbx lr')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x6', r.stderr)

    @staticmethod
    def transfer_program(tail, permission=0):
        return ('mov r1, #0x200000\nsvc #1\nmov r4, r1\nmov r0, #85\nstr r0, [r4]\n'
                f'mov r2, #0x1000\nmov r3, #{permission}\nsvc #0x15\n' + tail)

    def test_transfer_none_revokes_owner_reads(self):
        self.fixture(self.transfer_program('ldr r0, [r4]\nbx lr'))
        r = self.boot()
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('transfer-memory owner permission denied', r.stderr)

    def test_transfer_close_restores_owner_memory_and_contents(self):
        self.fixture(self.transfer_program('mov r0, r1\nsvc #0x16\nldr r0, [r4]\nbx lr'))
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x55', r.stderr)

    def test_transfer_read_permission_preserves_owner_reads(self):
        self.fixture(self.transfer_program('ldr r0, [r4]\nbx lr', 1))
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x55', r.stderr)

    def test_transfer_read_permission_revokes_owner_writes(self):
        self.fixture(self.transfer_program('ldr r0, [r4]\nstr r0, [r4]\nbx lr', 1))
        r = self.boot()
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('transfer-memory owner permission denied', r.stderr)

    def test_cross_page_vector_read_cannot_reuse_the_first_pages_permission(self):
        self.fixture('''.fpu neon
mov r1, #0x200000
svc #1
mov r4, r1
add r1, r4, #0x1000
mov r2, #0x1000
mov r3, #0
svc #0x15
ldr r0, [r4]
add r4, r4, #0x1000
sub r4, r4, #4
vld1.64 {d0}, [r4]
bx lr''')
        r = self.boot()
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('transfer-memory owner permission denied', r.stderr)

    def test_distinct_heap_pages_keep_their_own_bytes_after_cache_conflicts(self):
        self.fixture('''mov r1, #0x800000
svc #1
mov r4, r1
movw r5, #0x1000
movt r5, #0x41
add r5, r4, r5
movw r6, #0x1000
movt r6, #4
add r6, r4, r6
mov r0, #17
str r0, [r4]
mov r0, #29
str r0, [r5]
mov r0, #43
str r0, [r6]
ldr r0, [r4]
ldr r1, [r5]
ldr r2, [r6]
add r0, r0, r1
add r0, r0, r2
bx lr''')
        for compact in (False, True):
            with self.subTest(compact=compact):
                env = dict(os.environ)
                env.pop('DM_ARM32_PAGE_CACHE_64', None)
                if compact: env['DM_ARM32_PAGE_CACHE_64'] = '1'
                r = subprocess.run([RUNTIME, str(self.root)], capture_output=True,
                                   text=True, timeout=30, env=env)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x59', r.stderr)

    def test_direct_memory_reuses_offline_blocks_and_bypasses_scalar_callbacks(self):
        self.fixture('''movw r4, #0x1900
movt r4, #0x800
mov r0, #7
str r0, [r4]
mov r3, #100
mov r0, #0
1: ldr r1, [r4]
add r0, r0, r1
subs r3, r3, #1
bne 1b
bx lr''')
        for direct in ('0', '1'):
            with self.subTest(direct=direct):
                r = subprocess.run([RUNTIME, str(self.root)], capture_output=True,
                                   text=True, timeout=30,
                                   env=dict(os.environ, DM_ARM32_DIRECT_MEMORY=direct,
                                            DM_ARM32_MEMORY_PROFILE='1'))
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x2bc', r.stderr)
                self.assertIn('module reads=0', r.stderr)
                self.assertIn('main_callback_reads=' + ('0' if direct == '1' else '100'), r.stderr)
                self.assertIn('main_callback_writes=' + ('0' if direct == '1' else '1'), r.stderr)

    def test_direct_memory_retains_unaligned_accesses_and_adjacent_bytes(self):
        self.fixture('''movw r4, #0x901
movt r4, #0x800
movw r0, #0x1234
strh r0, [r4]
ldrh r1, [r4]
ldrb r2, [r4, #-1]
ldrb r3, [r4, #2]
add r0, r1, r2
add r0, r0, r3
bx lr''')
        r = subprocess.run([RUNTIME, str(self.root)], capture_output=True,
                           text=True, timeout=30,
                           env=dict(os.environ, DM_ARM32_DIRECT_MEMORY='1',
                                    DM_ARM32_MEMORY_PROFILE='1'))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1234', r.stderr)
        self.assertIn('main_callback_reads=1', r.stderr)
        self.assertIn('main_callback_writes=1', r.stderr)

    def test_heap_shrink_invalidates_a_previously_accessed_page(self):
        self.fixture('''mov r1, #0x200000
svc #1
mov r4, r1
mov r0, #85
str r0, [r4]
ldr r0, [r4]
mov r1, #0
svc #1
ldr r0, [r4]
bx lr''')
        r = self.boot()
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('unmapped guest read', r.stderr)

    def test_transfer_permission_validation(self):
        self.fixture(self.transfer_program('bx lr', 4))
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xd801', r.stderr)

    def test_transfer_blocks_heap_shrink_while_memory_is_owned(self):
        self.fixture(self.transfer_program('mov r1, #0\nsvc #1\nbx lr'))
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xd401', r.stderr)

    def test_transfer_query_reports_locked_owner_mapping(self):
        self.fixture(self.transfer_program('sub sp, sp, #64\nmov r0, sp\nadd r1, sp, #48\nmov r2, r4\nsvc #6\nldr r0, [sp, #16]\nldr r1, [sp, #20]\nldr r2, [sp, #24]\nadd r0, r0, r1\nadd r0, r0, r2\nadd sp, sp, #64\nbx lr'))
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x6', r.stderr)

    def test_transfer_memory_accepts_writable_module_pages(self):
        self.fixture("""movw r4, #0x1000
movt r4, #0x800
mov r0, #42
str r0, [r4]
mov r1, r4
mov r2, #0x1000
mov r3, #0
svc #0x15
cmp r0, #0
bxne lr
mov r5, r1
mov r1, #0
svc #1
cmp r0, #0
bxne lr
mov r0, r5
svc #0x16
cmp r0, #0
ldreq r0, [r4]
bx lr""", extended=True)
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x2a', r.stderr)

    def test_transfer_overlap_is_rejected(self):
        self.fixture(self.transfer_program('mov r1, r4\nsvc #0x15\nbx lr', 3))
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xd401', r.stderr)

    def test_stack_alias_retains_bytes_and_unmap_restores_source(self):
        self.fixture('''mov r1, #0x200000
svc #1
mov r4, r1
mov r0, #85
str r0, [r4]
mov r0, #0xf9000000
mov r2, #0x1000
svc #4
mov r0, #0xf9000000
ldr r3, [r0]
add r3, r3, #14
str r3, [r0]
mov r1, r4
svc #5
ldr r0, [r4]
bx lr''')
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x63', r.stderr)

    def test_stack_alias_borrows_writable_module_pages(self):
        self.fixture("""movw r4, #0x1000
movt r4, #0x800
mov r5, #0xf9000000
mov r6, #0x1000
mov r0, #19
str r0, [r4]
mov r0, r5
mov r1, r4
mov r2, r6
svc #4
cmp r0, #0
bxne lr
mov r1, #0x200000
svc #1
cmp r0, #0
bxne lr
ldr r3, [r5]
add r3, r3, #23
str r3, [r5]
mov r0, r5
mov r1, r4
mov r2, r6
svc #5
cmp r0, #0
ldreq r0, [r4]
bx lr""", extended=True)
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x2a', r.stderr)

    def test_stack_alias_revokes_access_through_original_heap_mapping(self):
        self.fixture('mov r1, #0x200000\nsvc #1\nmov r4, r1\nmov r0, #0xf9000000\nmov r2, #0x1000\nsvc #4\nldr r0, [r4]\nbx lr')
        r = self.boot()
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('mapped-memory source permission denied', r.stderr)

    def test_transfer_memory_cannot_be_borrowed_as_a_stack(self):
        self.fixture(self.transfer_program('mov r1, r4\nmov r0, #0xf9000000\nsvc #4\nbx lr', 3))
        r = self.boot()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xd401', r.stderr)

    def callback_fixture(self, name, assembly=None, env=None, mutate=None, *, extended=False, extra_seeds=()):
        def symbols(image):
            names = [name] if isinstance(name, str) else name
            dynamic, strings, symtab, hashes, rel, got = (0x400, 0x500, 0x900, 0xb00, 0xc00, 0x1020) if extended else (0x100, 0x200, 0x400, 0x600, 0x700, 0x820)
            pos = strings+0x40
            for i, symbol in enumerate(names):
                raw = symbol.encode()+b'\0'
                image[pos:pos+len(raw)] = raw
                struct.pack_into('<IIIBBH', image, symtab+32+16*i, pos-strings, dynamic-16, 4, 0x12, 0, 1)
                struct.pack_into('<II', image, rel+8*i, got+4*i, ((2+i) << 8) | 22)
                pos += len(raw)
            self.assertLess(pos, symtab)
            struct.pack_into('<I', image, dynamic-16, 0xe7f000f0)  # The original must not be called.
            struct.pack_into('<I', image, hashes+4, 2+len(names))
            struct.pack_into('<6I', image, dynamic+0x20, 17, rel, 18, 8*len(names), 0, 0)
            if mutate: mutate(image)
        self.fixture(assembly or 'push {lr}\nmov r0, #7\nmovw r3, #0x820\nmovt r3, #0x800\nldr r3, [r3]\nblx r3\npop {pc}', symbols, extended=extended, extra_seeds=extra_seeds)
        return subprocess.run([CALLBACK_HOST, str(self.root)], capture_output=True, text=True, timeout=30, env=env)

    @staticmethod
    def authored_vulkan_device(image):
        """Guest AArch32 create infos shared by the pipeline/descriptor callback tests."""
        struct.pack_into('<8I', image, 0x1100, 1, 0, 7, 0x8001140, 0, 0, 1, 0x8001180)
        struct.pack_into('<7I', image, 0x1140, 0, 0, 0x80011a0, 4, 0, 0, (1 << 22) | (1 << 12))
        struct.pack_into('<I', image, 0x1180, 0x80011b0)
        image[0x11a0:0x11a6] = b'Guest\0'
        image[0x11b0:0x11bf] = b'VK_KHR_surface\0'
        struct.pack_into('<10I', image, 0x1200, 3, 0, 0, 1, 0x8001240, 0, 0, 1, 0x8001280, 0x8001300)
        struct.pack_into('<6I', image, 0x1240, 2, 0, 0, 2, 1, 0x8001260)
        struct.pack_into('<f', image, 0x1260, 0.5)
        struct.pack_into('<I', image, 0x1280, 0x8001290)
        image[0x1290:0x12a1] = b'VK_KHR_swapchain\0'
        struct.pack_into('<I', image, 0x1300, 1)
        struct.pack_into('<4I', image, 0x1580, 31, 0, 0, 1)
        struct.pack_into('<f', image, 0x1580 + 60, 4.)
        struct.pack_into('<5I', image, 0x1600, 32, 0, 0, 1, 0x8001640)
        struct.pack_into('<5I', image, 0x1640, 2, 1, 1, 16, 0x8001680)

    @staticmethod
    def authored_vulkan_device_calls():
        return r""".macro call offset
ldr ip, [r4, #\offset]
blx ip
.endm
push {r4-r8, lr}
sub sp, sp, #80
movw r4, #0x1020
movt r4, #0x800
movw r0, #0x1100
movt r0, #0x800
mov r1, #0
add r2, sp, #32
call 0
cmp r0, #0
bne bad
ldr r0, [sp, #32]
mov r1, #1
str r1, [sp, #36]
add r1, sp, #36
add r2, sp, #40
call 4
cmp r0, #0
bne bad
ldr r0, [sp, #40]
movw r1, #0x1200
movt r1, #0x800
mov r2, #0
add r3, sp, #44
call 8
cmp r0, #0
bne bad
ldr r5, [sp, #44]
mov r0, r5
movw r1, #0x1580
movt r1, #0x800
mov r2, #0
add r3, sp, #48
call 12
cmp r0, #0
bne bad
ldrd r2, r3, [sp, #48]
movw r0, #0x1680
movt r0, #0x800
strd r2, r3, [r0]
mov r0, r5
movw r1, #0x1600
movt r1, #0x800
mov r2, #0
add r3, sp, #48
call 16
cmp r0, #0
bne bad
"""

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_vulkan_graphics_pipeline_translates_nested_aarch32_structures(self):
        def data(image):
            self.authored_vulkan_device(image)
            # Render pass with one color attachment and matching subpass.
            struct.pack_into('<9I', image, 0x1400, 38, 0, 0, 1, 0x8001440, 1, 0x8001460, 0, 0)
            struct.pack_into('<9I', image, 0x1440, 0, 37, 1, 1, 0, 2, 1, 0, 2)
            struct.pack_into('<10I', image, 0x1460, 0, 0, 0, 0, 1, 0x80014a0, 0, 0, 0, 0)
            struct.pack_into('<2I', image, 0x14a0, 0, 2)
            struct.pack_into('<5I', image, 0x14c0, 16, 0, 0, 20, 0x80014e0)
            struct.pack_into('<5I', image, 0x14e0, 0x07230203, 0x10000, 0, 1, 0)
            struct.pack_into('<7I', image, 0x16a0, 30, 0, 0, 1, 0x80016e0, 1, 0x8001700)
            struct.pack_into('<3I', image, 0x1700, 16, 4, 8)
            # Native Vulkan aligns embedded non-dispatchable handles to eight bytes
            # on AArch32; the guest record is 96 bytes, not a host sizeof().
            struct.pack_into('<14I', image, 0x1740, 28, 0, 0x20, 1, 0x80017b0,
                             0x8001840, 0x80018a0, 0, 0x80018c0, 0x8001920,
                             0x8001960, 0x8001990, 0x80019f0, 0x8001a60)
            struct.pack_into('<QQIIQii', image, 0x1778, 0, 0, 0, 0, 0, -1, 0)
            struct.pack_into('<4IQ2I', image, 0x17b0, 18, 0, 0, 1, 0, 0x8001810, 0x80017e0)
            struct.pack_into('<4I', image, 0x17e0, 1, 0x80017f0, 4, 0x8001800)
            struct.pack_into('<3I', image, 0x17f0, 7, 0, 4)
            struct.pack_into('<I', image, 0x1800, 0x12345678)
            image[0x1810:0x1815] = b'main\0'
            struct.pack_into('<7I', image, 0x1840, 19, 0, 0, 1, 0x8001870, 1, 0x8001880)
            struct.pack_into('<3I', image, 0x1870, 0, 24, 0)
            struct.pack_into('<4I', image, 0x1880, 0, 0, 103, 0)
            struct.pack_into('<5I', image, 0x18a0, 20, 0, 0, 3, 0)
            struct.pack_into('<7I', image, 0x18c0, 22, 0, 0, 1, 0x80018e0, 1, 0x8001900)
            struct.pack_into('<6f', image, 0x18e0, 0, 0, 640, 480, 0, 1)
            struct.pack_into('<4i', image, 0x1900, 0, 0, 640, 480)
            struct.pack_into('<9I4f', image, 0x1920, 23, 0, 0, 0, 0, 0, 0, 0, 0,
                             0, 0, 0, 1.5)
            struct.pack_into('<5If3I', image, 0x1960, 24, 0, 0, 1, 0, 0., 0, 0, 0)
            struct.pack_into('<8I', image, 0x1990, 25, 0, 0, 1, 1, 1, 0, 0)
            struct.pack_into('<7I4f', image, 0x19f0, 26, 0, 0, 0, 0, 1, 0x8001a20,
                             0.25, 0, 0, 0)
            struct.pack_into('<8I', image, 0x1a20, 0, 0, 0, 0, 0, 0, 0, 15)
            struct.pack_into('<5I', image, 0x1a60, 27, 0, 0, 2, 0x8001a80)
            struct.pack_into('<2I', image, 0x1a80, 0, 1)

        names = ('vkCreateInstance', 'vkEnumeratePhysicalDevices', 'vkCreateDevice',
                 'vkCreateSampler', 'vkCreateDescriptorSetLayout', 'vkCreateRenderPass',
                 'vkCreateShaderModule', 'vkCreatePipelineLayout', 'vkCreateGraphicsPipelines')
        assembly = self.authored_vulkan_device_calls() + r"""ldrd r2, r3, [sp, #48]
movw r0, #0x16e0
movt r0, #0x800
strd r2, r3, [r0]
mov r0, r5
movw r1, #0x1400
movt r1, #0x800
mov r2, #0
add r3, sp, #48
call 20
cmp r0, #0
bne bad
ldrd r2, r3, [sp, #48]
movw r0, #0x1780
movt r0, #0x800
strd r2, r3, [r0]
mov r0, r5
movw r1, #0x14c0
movt r1, #0x800
mov r2, #0
add r3, sp, #48
call 24
cmp r0, #0
bne bad
ldrd r2, r3, [sp, #48]
movw r0, #0x17c0
movt r0, #0x800
strd r2, r3, [r0]
mov r0, r5
movw r1, #0x16a0
movt r1, #0x800
mov r2, #0
add r3, sp, #48
call 28
cmp r0, #0
bne bad
ldrd r2, r3, [sp, #48]
movw r0, #0x1778
movt r0, #0x800
strd r2, r3, [r0]
mov r0, #1
str r0, [sp]
movw r0, #0x1740
movt r0, #0x800
str r0, [sp, #4]
mov r0, #0
str r0, [sp, #8]
add r0, sp, #48
str r0, [sp, #12]
mov r0, r5
mov r1, #0
mov r2, #0
mov r3, #0
call 32
cmp r0, #0
bne bad
ldr r0, [sp, #48]
movw r1, #0x80
movt r1, #0xf100
cmp r0, r1
blo bad
ldr r0, [sp, #52]
cmp r0, #0
bne bad
mov r0, #1
b done
bad:
mov r0, #0
done:
add sp, sp, #80
pop {r4-r8, pc}"""
        r = self.callback_fixture(names, assembly, mutate=data, extended=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored Vulkan graphics pipeline created', r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_vulkan_descriptor_set_tokens_extend_beyond_4096_entries(self):
        def data(image):
            self.authored_vulkan_device(image)
            struct.pack_into('<6I', image, 0x1500, 33, 0, 0, 4100, 1, 0x8001520)
            struct.pack_into('<2I', image, 0x1520, 1, 4100)
            struct.pack_into('<IIQII', image, 0x1700, 34, 0, 0, 4100, 0)

        names = ('vkCreateInstance', 'vkEnumeratePhysicalDevices', 'vkCreateDevice',
                 'vkCreateSampler', 'vkCreateDescriptorSetLayout', 'vkCreateDescriptorPool',
                 'vkAllocateDescriptorSets')
        assembly = self.authored_vulkan_device_calls() + r"""ldrd r2, r3, [sp, #48]
mov r7, r2
mov r0, r5
movw r1, #0x1500
movt r1, #0x800
mov r2, #0
add r3, sp, #48
call 20
cmp r0, #0
bne bad
ldrd r2, r3, [sp, #48]
movw r0, #0x1708
movt r0, #0x800
strd r2, r3, [r0]
mov r1, #0x200000
svc #1
mov r8, r1
movw r6, #4100
mov r2, r8
mov r3, #0
fill:
str r7, [r2]
str r3, [r2, #4]
add r2, r2, #8
subs r6, r6, #1
bne fill
movw r1, #0x1700
movt r1, #0x800
str r8, [r1, #20]
mov r0, r5
add r2, r8, #0x10000
call 24
cmp r0, #0
bne bad
add r0, r8, #0x10000
ldr r7, [r0]
movw r1, #32792
ldr r2, [r0, r1]
cmp r2, r7
bls bad
movw r1, #0
movt r1, #0xf101
cmp r2, r1
blo bad
movw r1, #32796
ldr r0, [r0, r1]
cmp r0, #0
bne bad
mov r0, #1
b done
bad:
mov r0, #0
done:
add sp, sp, #80
pop {r4-r8, pc}"""
        r = self.callback_fixture(names, assembly, mutate=data, extended=True,
                                  env=dict(os.environ, ARM32_TEST_MANY_DESCRIPTOR_SETS='1'))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored Vulkan descriptor sets allocated count=4100', r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_vulkan_descriptor_sets_reject_pnext_before_native_call(self):
        def data(image):
            struct.pack_into('<IIQII', image, 0x1700, 34, 0x8001800, 0, 1, 0)
        r = self.callback_fixture('vkAllocateDescriptorSets', '''push {lr}
mov r0, #0
movw r1, #0x1700
movt r1, #0x800
mov r2, #0
movw r3, #0x1020
movt r3, #0x800
ldr r3, [r3]
blx r3
pop {pc}''', mutate=data, extended=True)
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('descriptor set allocation has unsupported pNext', r.stderr)
        self.assertNotIn('authored Vulkan descriptor sets allocated', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_glslc_capture_calls_the_original_and_reads_32_bit_results(self):
        def layout(image):
            struct.pack_into('<II', image, 0xf0, 0xe3a00001, 0xe12fff1e)  # return true
            struct.pack_into('<I', image, 0x850, 0x8000860)
            struct.pack_into('<III', image, 0x860, 0x8000880, 0, 0x80008a0)
            image[0x88c] = 1
            struct.pack_into('<I', image, 0x8a0, 0x19866891)
            struct.pack_into('<I', image, 0x8e4, 0x48)
        r = self.callback_fixture('glslcCompile', """push {r4, lr}
movw r0, #0x850
movt r0, #0x800
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
pop {r4, pc}""", env=dict(os.environ, DM_GLSLC_CAPTURE=str(self.root)),
                                  mutate=layout, extra_seeds=(0xf0,))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored GLSLC output captured', r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_opus_decode_returns_a_32_bit_consumed_count(self):
        symbol = '_ZN2nn5codec33DecodeOpusInterleavedWithHardwareEPNS0_23HardwareOpusDecoderTypeEPjPiPsjPKvj'
        r = self.callback_fixture(symbol, """push {r4, lr}
sub sp, sp, #16
movw r4, #0x800
movt r4, #0x800
mov r0, #37
str r0, [r4, #0x54]
mov r0, #8
str r0, [sp]
add r0, r4, #0x80
str r0, [sp, #4]
mov r0, #17
str r0, [sp, #8]
add r0, r4, #0x40
add r1, r4, #0x50
add r2, r4, #0x58
add r3, r4, #0x60
ldr ip, [r4, #0x20]
blx ip
cmp r0, #0
bne 1f
ldr r0, [r4, #0x50]
ldr r1, [r4, #0x54]
add r0, r0, r1
ldr r1, [r4, #0x58]
add r0, r0, r1
ldrh r1, [r4, #0x60]
add r0, r0, r1
1: add sp, sp, #16
pop {r4, pc}""")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x51', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_native_memory_copy_spellings_return_guest_pointer_and_preserve_guards(self):
        for name in ('memcpy', 'memmove', '__aeabi_memcpy', '__aeabi_memcpy4',
                     '__aeabi_memcpy8', '__aeabi_memmove', '__aeabi_memmove4', '__aeabi_memmove8'):
            with self.subTest(name=name):
                r = self.callback_fixture(name, '''push {r4, lr}
sub sp, sp, #32
mov r0, #73
str r0, [sp]
mov r0, #99
str r0, [sp, #12]
add r4, sp, #8
mov r0, r4
mov r1, sp
mov r2, #4
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
cmp r0, r4
ldreq r0, [sp, #8]
ldr r1, [sp, #12]
add r0, r0, r1
add sp, sp, #32
pop {r4, pc}''')
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0xac', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_native_memmove_handles_both_overlap_directions(self):
        for delta, initial, expected in ((1, 0x44332211, 0x33221111), (-1, 0x44332211, 0x44443322)):
            with self.subTest(delta=delta):
                src, dst = ('sp', 'sp, #1') if delta == 1 else ('sp, #1', 'sp')
                r = self.callback_fixture('memmove', f'''push {{lr}}
sub sp, sp, #16
movw r0, #{initial & 65535}
movt r0, #{initial >> 16}
str r0, [sp]
add r0, {dst}, #0
add r1, {src}, #0
mov r2, #3
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
ldr r0, [sp]
add sp, sp, #16
pop {{pc}}'''.replace(', #1, #0', ', #1'))
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn(f'returned r0={expected:#x}', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_native_memory_set_aeabi_order_and_clear_spellings(self):
        for name in ('memset', '__aeabi_memset', '__aeabi_memset4', '__aeabi_memset8',
                     '__aeabi_memclr', '__aeabi_memclr4', '__aeabi_memclr8'):
            with self.subTest(name=name):
                clear = 'memclr' in name
                args = 'mov r1, #0x1ab\nmov r2, #4' if name == 'memset' else 'mov r1, #4\nmov r2, #0x1ab'
                r = self.callback_fixture(name, f'''push {{r4, lr}}
sub sp, sp, #16
mov r0, #99
str r0, [sp, #4]
mov r4, sp
mov r0, r4
{args}
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
cmp r0, r4
ldreq r0, [sp]
ldr r1, [sp, #4]
add r0, r0, r1
add sp, sp, #16
pop {{r4, pc}}''')
                self.assertEqual(r.returncode, 0, r.stderr)
                expected = 99 if clear else (0xabababab + 99) & 0xffffffff
                self.assertIn(f'returned r0={expected:#x}', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_native_copy_checks_full_source_before_touching_destination(self):
        def original(image):
            # A deliberately identifiable fallback; the destination must remain unchanged.
            struct.pack_into('<II', image, 0xf0, 0xe3a00055, 0xe12fff1e)
        r = self.callback_fixture('memcpy', '''push {lr}
sub sp, sp, #16
mov r0, #37
str r0, [sp]
mov r0, sp
movw r1, #0x1ffe
movt r1, #0x800
mov r2, #8
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
ldr r1, [sp]
add r0, r0, r1
add sp, sp, #16
pop {pc}''', mutate=original)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x7a', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_native_set_rejects_read_only_destination_before_mutation(self):
        def original(image):
            struct.pack_into('<II', image, 0xf0, 0xe3a00055, 0xe12fff1e)
        r = self.callback_fixture('memset', '''push {lr}
movw r0, #0xf0
movt r0, #0x800
mov r1, #0
mov r2, #8
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
pop {pc}''', mutate=original)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x55', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_native_memory_zero_length_does_not_dereference_null(self):
        r = self.callback_fixture('memcpy', '''push {lr}
mov r0, #0
mov r1, #0
mov r2, #0
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
pop {pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x0', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_native_memory_dispatch_preserves_flags_and_callee_saved_registers(self):
        for inline in ('0', '1'):
            with self.subTest(inline=inline):
                r = self.callback_fixture('__aeabi_memclr4', '''push {r4, lr}
sub sp, sp, #16
mov r4, #39
vmov.f32 s16, #0.5
mov r0, sp
mov r1, #4
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
cmp r4, r4
blx ip
moveq r0, #7
movne r0, #0
vmov r1, s16
lsr r1, r1, #28
add r0, r0, r1
add r0, r0, r4
add sp, sp, #16
pop {r4, pc}''', env=dict(os.environ, DM_ARM32_INLINE_MEMORY=inline))
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x31', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_system_data_size_preserves_u64_id_and_adjacent_output(self):
        r = self.callback_fixture('_ZN2nn2fs29QueryMountSystemDataCacheSizeEPjNS_3ncm12SystemDataIdE', '''push {r4, lr}
movw r4, #0x880
movt r4, #0x800
mov r0, #99
str r0, [r4, #4]
mov r0, r4
mov r1, #7
movw r2, #0x802
mov r3, #0x1000000
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
ldr r0, [r4]
ldr r1, [r4, #4]
add r0, r0, r1
pop {r4, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1063', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_system_data_mount_converts_stack_buffer_after_aligned_id(self):
        r = self.callback_fixture('_ZN2nn2fs15MountSystemDataEPKcNS_3ncm12SystemDataIdEPvj', '''push {r4, lr}
sub sp, sp, #8
movw r4, #0x880
movt r4, #0x800
movw r1, #0x696d
movt r1, #0x69
str r1, [r4]
add r1, r4, #16
str r1, [sp]
mov r1, #4
str r1, [sp, #4]
mov r0, r4
mov r1, #7
movw r2, #0x802
mov r3, #0x1000000
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
ldrb r0, [r4, #16]
add sp, sp, #8
pop {r4, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x44', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_mii_get_converts_array_and_fifth_source_argument(self):
        r = self.callback_fixture('_ZN2nn3mii8Database3GetEPiPNS0_15CharInfoElementEii', '''push {r4, lr}
sub sp, sp, #8
mov r3, #2
str r3, [sp]
movw r0, #0x850
movt r0, #0x800
add r1, r0, #16
add r2, r0, #48
mov r4, #99
str r4, [r1, #4]
movw r4, #0x820
movt r4, #0x800
ldr r4, [r4]
blx r4
movw r4, #0x860
movt r4, #0x800
ldr r0, [r4]
ldr r1, [r4, #4]
add r0, r0, r1
ldrb r1, [r4, #32]
add r0, r0, r1
ldrb r1, [r4, #124]
add r0, r0, r1
add sp, sp, #8
pop {r4, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x98', r.stderr)

    def test_process_cache_flush_validates_ilp32_split_arguments(self):
        for handle, high_address, high_size, size, expected in [
            (0xffff8001, 0, 0, 4, '0x0'),
            (0xffff8001, 1, 0, 4, '0xd401'),
            (0xffff8001, 0, 1, 4, '0xd401'),
            (7, 0, 0, 4, '0xe401'),
            (0xffff8001, 0, 0, 0, '0xca01'),
        ]:
            with self.subTest(handle=handle, high_address=high_address, high_size=high_size, size=size):
                self.fixture(f'''movw r0, #{handle & 65535}
movt r0, #{handle >> 16}
mov r1, #{size}
movw r2, #0x880
movt r2, #0x800
mov r3, #{high_address}
mov r4, #{high_size}
svc #0x5f
bx lr''')
                r = self.boot()
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0='+expected, r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_file_create_aligns_signed_64_bit_size(self):
        r = self.callback_fixture('_ZN2nn2fs10CreateFileEPKcx', '''push {r4, lr}
movw r0, #0x880
movt r0, #0x800
movw r1, #0x5958
movt r1, #0x5a
str r1, [r0]
mov r1, #99
mov r2, #5
mov r3, #1
movw r4, #0x820
movt r4, #0x800
ldr r4, [r4]
blx r4
pop {r4, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored file create passed', r.stderr)
        self.assertIn('returned r0=0x42', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_file_write_resize_flush_preserve_native_handle_and_stack_arguments(self):
        r = self.callback_fixture([
            '_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci',
            '_ZN2nn2fs9WriteFileENS0_10FileHandleExPKvjRKNS0_11WriteOptionE',
            '_ZN2nn2fs11SetFileSizeENS0_10FileHandleEx',
            '_ZN2nn2fs9FlushFileENS0_10FileHandleE',
        ], '''push {r4, r5, r6, lr}
sub sp, sp, #16
movw r4, #0x880
movt r4, #0x800
movw r5, #0x820
movt r5, #0x800
mov r0, r4
add r1, r4, #16
mov r2, #1
ldr r3, [r5]
blx r3
ldr r6, [r4]
add r0, r4, #16
movw r1, #0x5958
movt r1, #0x5a
str r1, [r0]
str r0, [sp]
mov r1, #3
str r1, [sp, #4]
add r0, r4, #32
mov r1, #1
str r1, [r0]
str r0, [sp, #8]
mov r0, r6
mov r2, #5
mov r3, #1
ldr ip, [r5, #4]
blx ip
mov r0, r6
mov r2, #7
mov r3, #2
ldr ip, [r5, #8]
blx ip
mov r0, r6
ldr ip, [r5, #12]
blx ip
add sp, sp, #16
pop {r4, r5, r6, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        for operation in ('write', 'resize', 'flush'):
            self.assertIn('authored file '+operation+' passed', r.stderr)
        self.assertIn('returned r0=0x77', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_both_save_commit_spellings_use_the_host_transaction(self):
        def mount(image):
            image[0x850:0x859] = b'SaveData\0'
        for symbol in ('_ZN2nn2fs6CommitEPKc', '_ZN2nn2fs14CommitSaveDataEPKc'):
            with self.subTest(symbol=symbol):
                r = self.callback_fixture(symbol, """push {r4, lr}
movw r0, #0x850
movt r0, #0x800
movw r4, #0x820
movt r4, #0x800
ldr ip, [r4]
blx ip
pop {r4, pc}""", mutate=mount)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x62', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_report_save_converts_self_and_full_uid(self):
        r = self.callback_fixture('_ZN2nn5prepo10PlayReport4SaveERKNS_7account3UidE', '''push {r4, lr}
movw r0, #0x850
movt r0, #0x800
add r1, r0, #16
mov r2, #0x44
strb r2, [r0]
mov r2, #0x55
strb r2, [r1]
mov r2, #0x66
strb r2, [r1, #15]
movw r4, #0x820
movt r4, #0x800
ldr r4, [r4]
blx r4
pop {r4, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored report save passed', r.stderr)
        self.assertIn('returned r0=0x42', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_float_service_uses_s0_s1(self):
        r = self.callback_fixture('_ZN2nn2oe24SetExpectedVolumeBalanceEff', '''push {r4, lr}
vmov.f32 s0, #0.5
vmov.f32 s1, #1.25
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
pop {r4, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored float service passed', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_successful_audio_open_requires_a_real_output_bridge(self):
        def original(image):
            struct.pack_into('<2I', image, 0xf0, 0xe3a00000, 0xe12fff1e)
        r = self.callback_fixture('_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvj', '''push {r4, lr}
sub sp, sp, #8
mov r0, #0
str r0, [sp]
movw r0, #0x850
movt r0, #0x800
mov r1, #0
add r2, r0, #48
mov r3, #0
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
add sp, sp, #8
pop {r4, pc}''', mutate=original)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('ARM32 audio output bridge is unavailable', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_vulkan_create_instance_converts_guest_structures_and_handle(self):
        def data(image):
            struct.pack_into('<8I', image, 0x900, 1, 0, 7, 0x8000940, 0, 0, 1, 0x8000980)
            struct.pack_into('<7I', image, 0x940, 0, 0, 0x80009a0, 4, 0, 0, (1 << 22) | (1 << 12))
            struct.pack_into('<I', image, 0x980, 0x80009b0)
            image[0x9a0:0x9a6] = b'Guest\0'
            image[0x9b0:0x9bf] = b'VK_KHR_surface\0'
        r = self.callback_fixture('vkCreateInstance', """push {r4, lr}
sub sp, sp, #8
mov r4, #77
str r4, [sp, #4]
movw r0, #0x900
movt r0, #0x800
mov r1, #0
mov r2, sp
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
cmp r0, #0
ldreq r1, [sp, #4]
cmpeq r1, #77
ldreq r1, [sp]
movw r2, #0x10
movt r2, #0xf100
cmpeq r1, r2
moveq r0, #1
movne r0, #0
add sp, sp, #8
pop {r4, pc}""", mutate=data)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored Vulkan instance created', r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_vulkan_physical_device_uses_arm32_property_layout(self):
        def data(image):
            struct.pack_into('<8I', image, 0x1100, 1, 0, 7, 0x8001140, 0, 0, 1, 0x8001180)
            struct.pack_into('<7I', image, 0x1140, 0, 0, 0x80011a0, 4, 0, 0, (1 << 22) | (1 << 12))
            struct.pack_into('<I', image, 0x1180, 0x80011b0)
            image[0x11a0:0x11a6] = b'Guest\0'
            image[0x11b0:0x11bf] = b'VK_KHR_surface\0'
            struct.pack_into('<10I', image, 0x1200, 3, 0, 0, 1, 0x8001240, 0, 0, 1, 0x8001280, 0x8001300)
            struct.pack_into('<6I', image, 0x1240, 2, 0, 0, 2, 1, 0x8001260)
            struct.pack_into('<f', image, 0x1260, 0.5)
            struct.pack_into('<I', image, 0x1280, 0x8001290)
            image[0x1290:0x12a1] = b'VK_KHR_swapchain\0'
            struct.pack_into('<I', image, 0x1300, 1)
            struct.pack_into('<6I', image, 0x1400, 33, 0, 0, 3, 1, 0x8001420)
            struct.pack_into('<2I', image, 0x1420, 6, 7)
            struct.pack_into('<4I', image, 0x1440, 39, 0, 2, 2)
            struct.pack_into('<IIQII', image, 0x1460, 40, 0, 0, 0, 2)
            struct.pack_into('<3I', image, 0x1480, 8, 0, 1)
            struct.pack_into('<9I', image, 0x1500, 38, 0, 0, 1, 0x8001540, 1, 0x8001580, 0, 0)
            struct.pack_into('<9I', image, 0x1540, 0, 37, 1, 1, 0, 2, 1, 0, 2)
            struct.pack_into('<10I', image, 0x1580, 0, 0, 0, 0, 1, 0x80015c0, 0, 0, 0, 0)
            struct.pack_into('<2I', image, 0x15c0, 0, 2)
            struct.pack_into('<5I', image, 0x1600, 16, 0, 0, 20, 0x8001640)
            struct.pack_into('<5I', image, 0x1640, 0x07230203, 0x10000, 0, 1, 0)
        names = ('vkCreateInstance', 'vkEnumeratePhysicalDevices', 'vkGetPhysicalDeviceProperties',
                 'vkGetPhysicalDeviceMemoryProperties', 'vkGetPhysicalDeviceQueueFamilyProperties',
                 'vkGetPhysicalDeviceFeatures', 'vkCreateDevice', 'vkGetDeviceQueue', 'vkCreateDescriptorPool',
                 'vkCreateCommandPool', 'vkAllocateCommandBuffers', 'vkCreateFence',
                 'vkWaitForFences', 'vkDestroyFence', 'vkCreateRenderPass', 'vkCreateShaderModule',
                 'vkDestroyShaderModule', 'vkGetFenceStatus')
        r = self.callback_fixture(names, """push {r4-r6, lr}
sub sp, sp, #0x350
movw r4, #0x1020
movt r4, #0x800
movw r0, #0x1100
movt r0, #0x800
mov r1, #0
mov r2, sp
ldr ip, [r4]
blx ip
cmp r0, #0
bne bad
ldr r0, [sp]
mov r6, #1
str r6, [sp, #4]
add r1, sp, #4
add r2, sp, #8
ldr ip, [r4, #4]
blx ip
cmp r0, #0
bne bad
ldr r5, [sp, #8]
mov r0, r5
add r6, sp, #16
mov r1, r6
ldr ip, [r4, #8]
blx ip
ldr r0, [r6, #592]
cmp r0, #5
ldreq r0, [r6, #596]
cmpeq r0, #128
ldreq r0, [r6, #600]
cmpeq r0, #256
ldreq r0, [r6, #808]
cmpeq r0, #1
bne bad
mov r0, r5
mov r1, r6
ldr ip, [r4, #12]
blx ip
ldr r0, [r6, #260]
cmp r0, #1
ldreq r0, [r6, #264]
cmpeq r0, #2
ldreq r0, [r6, #268]
cmpeq r0, #1
bne bad
mov r0, r5
add r1, sp, #4
mov r2, r6
ldr ip, [r4, #16]
blx ip
ldr r0, [r6, #4]
cmp r0, #1
ldreq r0, [r6, #20]
cmpeq r0, #3
bne bad
mov r0, r5
mov r1, r6
ldr ip, [r4, #20]
blx ip
ldr r0, [r6]
cmp r0, #1
ldreq r0, [r6, #216]
cmpeq r0, #1
bne bad
mov r0, r5
movw r1, #0x1200
movt r1, #0x800
mov r2, #0
mov r3, sp
ldr ip, [r4, #24]
blx ip
cmp r0, #0
bne bad
ldr r0, [sp]
mov r1, #2
mov r2, #0
add r3, sp, #4
ldr ip, [r4, #28]
blx ip
ldr r0, [sp, #4]
movw r1, #0x40
movt r1, #0xf100
cmp r0, r1
bne bad
ldr r0, [sp]
movw r1, #0x1400
movt r1, #0x800
mov r2, #0
str r1, [sp, #12]
add r3, sp, #8
ldr ip, [r4, #32]
blx ip
cmp r0, #0
ldreq r0, [sp, #12]
cmpeq r0, #0
ldreq r0, [sp, #8]
movw r1, #0x50
movt r1, #0xf100
cmpeq r0, r1
bne bad
ldr r0, [sp]
movw r1, #0x1440
movt r1, #0x800
mov r2, #0
add r3, sp, #8
ldr ip, [r4, #36]
blx ip
cmp r0, #0
bne bad
ldr r0, [sp]
movw r1, #0x1460
movt r1, #0x800
ldrd r2, r3, [sp, #8]
strd r2, r3, [r1, #8]
add r2, sp, #8
ldr ip, [r4, #40]
blx ip
cmp r0, #0
ldreq r0, [sp, #8]
movw r1, #0x70
movt r1, #0xf100
cmpeq r0, r1
ldreq r0, [sp, #12]
addeq r1, r1, #0x10
cmpeq r0, r1
bne bad
ldr r5, [sp]
mov r0, r5
movw r1, #0x1480
movt r1, #0x800
mov r2, #0
add r3, sp, #8
ldr ip, [r4, #44]
blx ip
cmp r0, #0
bne bad
mov r0, r5
mov r1, #1
add r2, sp, #8
mov r3, #1
sub sp, sp, #8
mov r6, #2
str r6, [sp]
str r1, [sp, #4]
ldr ip, [r4, #48]
blx ip
add sp, sp, #8
cmp r0, #2
bne bad
mov r0, r5
ldrd r2, r3, [sp, #8]
ldr ip, [r4, #68]
blx ip
cmp r0, #1
bne bad
mov r0, r5
ldrd r2, r3, [sp, #8]
ldr ip, [r4, #52]
blx ip
mov r0, r5
movw r1, #0x1500
movt r1, #0x800
mov r2, #0
add r3, sp, #8
ldr ip, [r4, #56]
blx ip
cmp r0, #0
ldreq r1, [sp, #12]
cmpeq r1, #0
bne bad
mov r0, r5
movw r1, #0x1600
movt r1, #0x800
mov r2, #0
add r3, sp, #8
ldr ip, [r4, #60]
blx ip
cmp r0, #0
bne bad
mov r0, r5
ldrd r2, r3, [sp, #8]
ldr ip, [r4, #64]
blx ip
mov r0, #1
b done
bad:
mov r0, #0
done:
add sp, sp, #0x350
pop {r4-r6, pc}""", mutate=data, extended=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)
        self.assertIn('authored Vulkan fence destroyed', r.stderr)
        self.assertIn('authored Vulkan shader module destroyed', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_vulkan_surface_uses_native_window_and_aapcs_handle_arguments(self):
        def data(image):
            struct.pack_into('<8I', image, 0x1100, 1, 0, 7, 0x8001140, 0, 0, 1, 0x8001180)
            struct.pack_into('<7I', image, 0x1140, 0, 0, 0x80011a0, 4, 0, 0, (1 << 22) | (1 << 12))
            struct.pack_into('<I', image, 0x1180, 0x80011b0)
            image[0x11a0:0x11a6] = b'Guest\0'
            image[0x11b0:0x11bf] = b'VK_KHR_surface\0'
            struct.pack_into('<4I', image, 0x1200, 1000062000, 0, 0, 0)
            struct.pack_into('<10I', image, 0x1280, 3, 0, 0, 1, 0x80012c0, 0, 0, 1, 0x80012e4, 0x8001320)
            struct.pack_into('<6I', image, 0x12c0, 2, 0, 0, 2, 1, 0x80012e0)
            struct.pack_into('<fI', image, 0x12e0, 0.5, 0x80012f0)
            image[0x12f0:0x1301] = b'VK_KHR_swapchain\0'
            struct.pack_into('<I', image, 0x1320, 1)
            struct.pack_into('<IIIIQ14IQ', image, 0x1450, 1000001000, 0, 0, 0, 0,
                             2, 37, 0, 1280, 720, 1, 16, 1, 1, 0x80014c0, 1, 1, 2, 1, 0)
            struct.pack_into('<I', image, 0x14c0, 2)
            struct.pack_into('<3I', image, 0x1500, 9, 0, 0)
            struct.pack_into('<4I', image, 0x1540, 31, 0, 0, 1)
            struct.pack_into('<f', image, 0x1540 + 60, 4.0)
            struct.pack_into('<5I', image, 0x1590, 32, 0, 0, 1, 0x80015b0)
            struct.pack_into('<5I', image, 0x15b0, 2, 0, 1, 16, 0x80015d0)
            struct.pack_into('<IIIIQ11I', image, 0x1600, 15, 0, 0, 0, 0, 1, 37, 0, 0, 0, 0, 1, 0, 1, 0, 1)
            struct.pack_into('<9I', image, 0x1680, 38, 0, 0, 1, 0x80016c0, 1, 0x8001700, 0, 0)
            struct.pack_into('<9I', image, 0x16c0, 0, 37, 1, 1, 0, 2, 1, 0, 2)
            struct.pack_into('<10I', image, 0x1700, 0, 0, 0, 0, 1, 0x8001740, 0, 0, 0, 0)
            struct.pack_into('<2I', image, 0x1740, 0, 2)
            struct.pack_into('<IIIIQ5I', image, 0x1780, 37, 0, 0, 0, 0, 1, 0x80017c0, 1280, 720, 1)
            struct.pack_into('<7I', image, 0x1800, 30, 0, 0, 1, 0x8001840, 1, 0x8001850)
            struct.pack_into('<3I', image, 0x1850, 16, 4, 8)
        names = ('vkCreateInstance', 'vkEnumeratePhysicalDevices', '_ZN2nn2vi18OpenDefaultDisplayEPPNS0_7DisplayE',
                 '_ZN2nn2vi11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE', '_ZN2nn2vi15GetNativeWindowEPPvPNS0_5LayerE',
                 'vkCreateViSurfaceNN', 'vkGetPhysicalDeviceSurfaceSupportKHR', 'vkGetPhysicalDeviceSurfaceFormatsKHR',
                 'vkCreateDevice', 'vkCreateSemaphore', 'vkCreateSwapchainKHR', 'vkGetSwapchainImagesKHR',
                 'vkCreateSampler', 'vkCreateDescriptorSetLayout', 'vkCreateImageView', 'vkDestroyImageView',
                 'vkCreateRenderPass', 'vkCreateFramebuffer', 'vkCreatePipelineLayout')
        assembly = r""".macro hostcall offset
ldr ip, [r4, #\offset]
blx ip
.endm
push {r4-r6, lr}
sub sp, sp, #40
movw r4, #0x1020
movt r4, #0x800
movw r0, #0x1100
movt r0, #0x800
mov r1, #0
add r2, sp, #8
hostcall 0
ldr r0, [sp, #8]
mov r5, r0
mov r6, #1
str r6, [sp, #12]
add r1, sp, #12
add r2, sp, #16
hostcall 4
ldr r6, [sp, #16]
add r0, sp, #20
hostcall 8
ldr r1, [sp, #20]
add r0, sp, #20
hostcall 12
ldr r1, [sp, #20]
add r0, sp, #20
hostcall 16
movw r1, #0x1200
movt r1, #0x800
ldr r0, [sp, #20]
str r0, [r1, #12]
mov r0, r5
mov r2, #0
add r3, sp, #24
hostcall 20
cmp r0, #0
bne bad
mov r0, r6
mov r1, #0
ldrd r2, r3, [sp, #24]
add r5, sp, #32
str r5, [sp]
hostcall 24
cmp r0, #0
ldreq r1, [sp, #32]
cmpeq r1, #1
bne bad
mov r0, r6
mov r1, #0
ldrd r2, r3, [sp, #24]
add r5, sp, #12
str r5, [sp]
add r5, sp, #32
str r5, [sp, #4]
hostcall 28
cmp r0, #5
ldreq r1, [sp, #32]
cmpeq r1, #37
bne bad
mov r0, r6
movw r1, #0x1280
movt r1, #0x800
mov r2, #0
add r3, sp, #8
hostcall 32
cmp r0, #0
bne bad
ldr r5, [sp, #8]
mov r0, r5
movw r1, #0x1500
movt r1, #0x800
mov r2, #0
add r3, sp, #16
hostcall 36
cmp r0, #0
bne bad
mov r0, r5
movw r1, #0x1450
movt r1, #0x800
ldrd r2, r3, [sp, #24]
strd r2, r3, [r1, #16]
mov r2, #0
add r3, sp, #16
hostcall 40
cmp r0, #0
bne bad
mov r0, r5
ldrd r2, r3, [sp, #16]
mov r1, #2
str r1, [sp, #12]
add r1, sp, #12
str r1, [sp]
add r1, sp, #24
str r1, [sp, #4]
hostcall 44
cmp r0, #0
ldreq r1, [sp, #28]
cmpeq r1, #0
ldreq r1, [sp, #36]
cmpeq r1, #0
ldreq r1, [sp, #24]
ldreq r2, [sp, #32]
subeq r1, r2, r1
cmpeq r1, #16
bne bad
mov r0, r5
movw r1, #0x1540
movt r1, #0x800
mov r2, #0
add r3, sp, #16
hostcall 48
cmp r0, #0
bne bad
movw r1, #0x15d0
movt r1, #0x800
ldrd r2, r3, [sp, #16]
strd r2, r3, [r1]
mov r0, r5
movw r1, #0x1590
movt r1, #0x800
mov r2, #0
add r3, sp, #16
hostcall 52
cmp r0, #0
bne bad
movw r1, #0x1840
movt r1, #0x800
ldrd r2, r3, [sp, #16]
strd r2, r3, [r1]
mov r0, r5
movw r1, #0x1800
movt r1, #0x800
mov r2, #0
add r3, sp, #16
hostcall 72
cmp r0, #0
bne bad
mov r0, r5
movw r1, #0x1600
movt r1, #0x800
ldrd r2, r3, [sp, #24]
strd r2, r3, [r1, #16]
mov r2, #0
add r3, sp, #16
hostcall 56
cmp r0, #0
bne bad
mov r0, r5
movw r1, #0x1680
movt r1, #0x800
mov r2, #0
add r3, sp, #24
hostcall 64
cmp r0, #0
bne bad
movw r1, #0x17c0
movt r1, #0x800
ldrd r2, r3, [sp, #16]
strd r2, r3, [r1]
mov r0, r5
movw r1, #0x1780
movt r1, #0x800
ldrd r2, r3, [sp, #24]
strd r2, r3, [r1, #16]
mov r2, #0
add r3, sp, #24
hostcall 68
cmp r0, #0
bne bad
mov r0, r5
ldrd r2, r3, [sp, #16]
hostcall 60
mov r0, #1
b done
bad:
mov r0, #0
done:
add sp, sp, #40
pop {r4-r6, pc}"""
        r = self.callback_fixture(names, assembly, mutate=data, extended=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)
        self.assertIn('authored Vulkan image view destroyed', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_vulkan_buffer_allocation_and_binding_preserve_64_bit_fields(self):
        def data(image):
            struct.pack_into('<8I', image, 0x1100, 1, 0, 7, 0x8001140, 0, 0, 1, 0x8001180)
            struct.pack_into('<7I', image, 0x1140, 0, 0, 0x80011a0, 4, 0, 0, (1 << 22) | (1 << 12))
            struct.pack_into('<I', image, 0x1180, 0x80011b0)
            image[0x11a0:0x11a6] = b'Guest\0'
            image[0x11b0:0x11bf] = b'VK_KHR_surface\0'
            struct.pack_into('<10I', image, 0x1200, 3, 0, 0, 1, 0x8001240, 0, 0, 1, 0x8001280, 0x8001300)
            struct.pack_into('<6I', image, 0x1240, 2, 0, 0, 2, 1, 0x8001260)
            struct.pack_into('<f', image, 0x1260, 0.5)
            struct.pack_into('<I', image, 0x1280, 0x8001290)
            image[0x1290:0x12a1] = b'VK_KHR_swapchain\0'
            struct.pack_into('<I', image, 0x1300, 1)
            struct.pack_into('<IIIIQ4I', image, 0x1400, 12, 0, 0, 0, 0x100000004, 128, 0, 0, 0)
            struct.pack_into('<IIQI', image, 0x1440, 5, 0, 0x200000000, 1)
        names = ('vkCreateInstance', 'vkEnumeratePhysicalDevices', 'vkCreateDevice', 'vkCreateBuffer',
                 'vkGetBufferMemoryRequirements', 'vkAllocateMemory', 'vkBindBufferMemory',
                 'vkMapMemory', 'vkUnmapMemory')
        assembly = r""".macro hostcall offset
ldr ip, [r4, #\offset]
blx ip
.endm
push {r4-r6, lr}
sub sp, sp, #64
movw r4, #0x1020
movt r4, #0x800
movw r0, #0x1100
movt r0, #0x800
mov r1, #0
add r2, sp, #16
hostcall 0
ldr r0, [sp, #16]
mov r6, #1
str r6, [sp, #20]
add r1, sp, #20
add r2, sp, #24
hostcall 4
ldr r0, [sp, #24]
movw r1, #0x1200
movt r1, #0x800
mov r2, #0
add r3, sp, #16
hostcall 8
ldr r5, [sp, #16]
mov r0, r5
movw r1, #0x1400
movt r1, #0x800
mov r2, #0
add r3, sp, #24
hostcall 12
cmp r0, #0
bne bad
mov r0, r5
ldrd r2, r3, [sp, #24]
add r6, sp, #40
str r6, [sp]
hostcall 16
ldr r0, [r6]
cmp r0, #256
ldreq r0, [r6, #4]
cmpeq r0, #1
ldreq r0, [r6, #16]
cmpeq r0, #6
bne bad
mov r0, r5
movw r1, #0x1440
movt r1, #0x800
mov r2, #0
add r3, sp, #32
hostcall 20
cmp r0, #0
bne bad
ldrd r0, r1, [sp, #32]
strd r0, r1, [sp]
ldrd r0, r1, [r6]
strd r0, r1, [sp, #8]
mov r0, r5
ldrd r2, r3, [sp, #24]
hostcall 24
cmp r0, #0
bne bad
ldrd r0, r1, [r6]
strd r0, r1, [sp]
mov r0, #16
mov r1, #0
strd r0, r1, [sp, #8]
str r1, [sp, #16]
add r1, sp, #24
str r1, [sp, #20]
mov r0, r5
ldrd r2, r3, [sp, #32]
hostcall 28
cmp r0, #0
bne bad
ldr r1, [sp, #24]
ldrb r0, [r1]
cmp r0, #0x42
bne bad
mov r0, #0x77
strb r0, [r1, #15]
mov r0, r5
ldrd r2, r3, [sp, #32]
hostcall 32
mov r0, #1
b done
bad:
mov r0, #0
done:
add sp, sp, #64
pop {r4-r6, pc}"""
        r = self.callback_fixture(names, assembly, mutate=data, extended=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)
        self.assertIn('authored Vulkan shared memory write observed', r.stderr)

        for old, new in (
            ('strb r0, [r1, #15]', 'strb r0, [r1, #16]'),
            ('hostcall 32\nmov r0, #1', 'hostcall 32\nldr r1, [sp, #24]\nldrb r0, [r1]'),
        ):
            with self.subTest(guest_instruction=new):
                r = self.callback_fixture(names, assembly.replace(old, new), mutate=data, extended=True,
                                          env=dict(os.environ, DM_ARM32_DIRECT_MEMORY='1'))
                self.assertEqual(r.returncode, 1, r.stderr)
                self.assertRegex(r.stderr, 'invalid guest write|unmapped guest read')

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_vibration_info_writes_both_guest_fields(self):
        name = '_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE'
        r = self.callback_fixture(name, """push {lr}
sub sp, sp, #12
mov r0, sp
add r1, sp, #8
movw r2, #0x301
str r2, [r1]
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
ldr r1, [sp]
cmp r1, #1
ldreq r1, [sp, #4]
cmpeq r1, #2
moveq r0, #1
movne r0, #0
add sp, sp, #12
pop {pc}""")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_vibration_batch_converts_both_guest_arrays(self):
        r = self.callback_fixture('_ZN2nn3hid6detail19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi', '''push {lr}
movw r0, #0x880
movt r0, #0x800
mov r2, #17
str r2, [r0]
add r2, r2, #1
str r2, [r0, #4]
add r1, r0, #16
movw r2, #0
movt r2, #0x3f00
str r2, [r1]
movt r2, #0x3f80
str r2, [r1, #16]
mov r2, #2
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
pop {pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x42', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_notification_queue_returns_boolean_and_preserves_empty_output(self):
        r = self.callback_fixture('_ZN2nn2oe25TryPopNotificationMessageEPj', '''push {r4, r5, r6, lr}
sub sp, sp, #8
mov r0, #99
str r0, [sp, #4]
movw r4, #0x820
movt r4, #0x800
ldr r4, [r4]
mov r0, sp
blx r4
mov r5, r0
ldr r6, [sp]
mov r0, sp
blx r4
add r0, r0, r5
add r0, r0, r6
ldr r1, [sp]
add r0, r0, r1
ldr r1, [sp, #4]
add r0, r0, r1
add sp, sp, #8
pop {r4, r5, r6, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xa2', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_audio_cpu_parameter_is_copied_without_changing_caller_memory(self):
        def original(image):
            # Authored original: return renderingDevice + executionMode.
            struct.pack_into('<4I', image, 0xf0, 0xe590102c, 0xe5900030, 0xe0800001, 0xe12fff1e)
        r = self.callback_fixture('_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE', '''push {r4, lr}
movw r4, #0x880
movt r4, #0x800
mov r0, #0
str r0, [r4, #44]
mov r0, #3
str r0, [r4, #48]
mov r0, r4
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
ldr r1, [r4, #44]
ldr r2, [r4, #48]
add r0, r0, r1
add r0, r0, r2
pop {r4, pc}''', mutate=original)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x5', r.stderr)
        self.assertNotIn('authored result service invoked', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_original_audio_callback_receives_fifth_argument_on_guest_stack(self):
        def original(image):
            struct.pack_into('<I', image, 0x424, 0xe0)
            # Authored original: return the fifth argument only for CPU mode.
            struct.pack_into('<5I', image, 0xe0, 0xe592c02c, 0xe35c0001, 0x059d0000, 0x13a00000, 0xe12fff1e)
        r = self.callback_fixture('_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvj', '''push {r4, lr}
sub sp, sp, #8
movw r0, #0x123
str r0, [sp]
movw r0, #0x850
movt r0, #0x800
mov r1, #0
add r2, r0, #48
mov r3, #0
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
add sp, sp, #8
pop {r4, pc}''', mutate=original)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x123', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_hid_controller_support_layout_and_overloads(self):
        for name, args in (
            ('_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE', 'mov r0, sp\nadd r1, sp, #12'),
            ('_ZN2nn3hid21ShowControllerSupportERKNS0_20ControllerSupportArgE', 'add r0, sp, #12'),
        ):
            with self.subTest(name=name):
                r = self.callback_fixture(name, f"""push {{r4,lr}}
sub sp, sp, #24
mov r4, #0x77
str r4, [sp,#8]
movw r4, #0x402
strh r4, [sp,#12]
{args}
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
cmp r0, #0x42
bne bad
ldr r0, [sp,#8]
cmp r0, #0x77
bne bad
{('ldr r0,[sp]'+chr(10)+'cmp r0,#2'+chr(10)+'bne bad'+chr(10)+'ldr r0,[sp,#4]'+chr(10)+'cmp r0,#1'+chr(10)+'bne bad') if 'ResultInfo' in name else ''}
mov r0, #42
b done
bad:
mov r0, #0
done:
add sp, sp, #24
pop {{r4,pc}}""")
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('authored controller support invoked', r.stderr)
                self.assertIn('returned r0=0x2a', r.stderr)
        for name in ('_ZN2nn3hid24GetSupportedNpadStyleSetEv', '_ZN2nn3hid18GetNpadJoyHoldTypeEv'):
            r = self.callback_fixture(name)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn('returned r0=0x1f', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_hid_style_event_and_single_state_pointer_arguments(self):
        for name, size, bind in (('_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE', 0x40, True),
                                 ('_ZN2nn3hid12GetNpadStateEPNS0_16NpadJoyDualStateERKj', 0x28, False),
                                 ('_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE', 0x60, False)):
            with self.subTest(name=name):
                args = 'mov r0, sp\nadd r1, sp, #8\nmov r2, #1' if bind else 'add r0, sp, #8\nmov r1, sp'
                r = self.callback_fixture(name, f'''push {{r4, lr}}
sub sp, sp, #112
mov r0, #7
str r0, [sp]
mov r0, #0x77
strb r0, [sp, #{8+size}]
{args}
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
ldrb r0, [sp, #{7+size}]
ldrb r1, [sp, #{8+size}]
add r0, r0, r1
add sp, sp, #112
pop {{r4, pc}}''')
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0xb9', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_hid_handheld_and_single_joy_states_preserve_0x28_guest_bytes(self):
        for state in ('NpadHandheldState', 'NpadJoyLeftState', 'NpadJoyRightState'):
            with self.subTest(state=state):
                name = f'_ZN2nn3hid12GetNpadStateEPNS0_{len(state)}{state}ERKj'
                r = self.callback_fixture(name, '''push {r4-r8, lr}
sub sp, sp, #64
mov r0, #7
str r0, [sp]
mov r5, #0xa5
strb r5, [sp, #48]
add r0, sp, #8
mov r1, sp
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
add r4, sp, #8
mov r6, #0
loop:
ldrb r7, [r4, r6]
eor r8, r6, #0x5a
cmp r7, r8
bne bad
add r6, r6, #1
cmp r6, #40
bne loop
ldrb r7, [sp, #48]
cmp r7, #0xa5
bne bad
ldr r7, [sp]
cmp r7, #7
bne bad
mov r0, #42
b done
bad:
mov r0, #0
done:
add sp, sp, #64
pop {r4-r8, pc}''')
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('authored handheld controller state wrote 0x28 bytes', r.stderr)
                self.assertIn('returned r0=0x2a', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_hid_swap_receives_two_guest_references(self):
        r = self.callback_fixture('_ZN2nn3hid18SwapNpadAssignmentERKjS2_', '''push {r4, lr}
sub sp, sp, #8
mov r0, #7
str r0, [sp]
mov r0, #8
str r0, [sp, #4]
mov r0, sp
add r1, sp, #4
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
mov r0, #1
add sp, sp, #8
pop {r4, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_hid_debug_keyboard_and_mouse_output_extents(self):
        for name, size, count in (('_ZN2nn3hid16GetDebugPadStateEPNS0_13DebugPadStateE', 0x20, 0),
                                  ('_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE', 0x30, 0),
                                  ('_ZN2nn3hid14GetMouseStatesEPNS0_10MouseStateEi', 0x50, 2)):
            with self.subTest(name=name):
                r = self.callback_fixture(name, f'''push {{r4, lr}}
sub sp, sp, #96
mov r4, #0x77
strb r4, [sp, #{size}]
mov r0, sp
mov r1, #{count}
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
ldrb r0, [sp, #{size-1}]
ldrb r1, [sp, #{size}]
add r0, r0, r1
add sp, sp, #96
pop {{r4, pc}}''')
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0xb9', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_nvn_extended_shader_records_widen_control_and_extension(self):
        def records(image):
            struct.pack_into('<QIIQII', image, 0x900, 0x1122334455667788, 0x8000a00, 0xf1234567,
                             0x8877665544332211, 0, 0x1234)
            image[0xa00] = 0x42
            image[0x980:0x980+len(b'nvnProgramInitialize\0')] = b'nvnProgramInitialize\0'
            image[0x9b0:0x9b0+len(b'nvnProgramSetShadersExt\0')] = b'nvnProgramSetShadersExt\0'
        r = self.callback_fixture('nvnBootstrapLoader', '''push {r4-r6, lr}
sub sp, sp, #8
movw r4, #0x820
movt r4, #0x800
ldr r4, [r4]
movw r0, #0x980
movt r0, #0x800
blx r4
mov r5, r0
mov r0, sp
mov r1, #0
blx r5
movw r0, #0x9b0
movt r0, #0x800
blx r4
mov r5, r0
mov r0, sp
mov r1, #2
movw r2, #0x900
movt r2, #0x800
blx r5
add sp, sp, #8
pop {r4-r6, pc}''', mutate=records)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_nvn_texture_copy_gpu_address_and_stack_arguments(self):
        def data(image):
            for i, name in enumerate(('nvnCommandBufferInitialize', 'nvnCommandBufferCopyBufferToTexture', 'nvnCommandBufferCopyTextureToBuffer')):
                raw = name.encode() + b'\0'
                at = 0x1100 + 0x40 * i
                image[at:at+len(raw)] = raw
            struct.pack_into('<I', image, 0x1200, 0x42)
            struct.pack_into('<I', image, 0x1280, 0x12345678)
            struct.pack_into('<6i', image, 0x12a0, 3, 0, 0, 1280, 720, 1)
        r = self.callback_fixture('nvnBootstrapLoader', """push {r4-r8, lr}
sub sp, sp, #24
movw r4, #0x1020
movt r4, #0x800
ldr r4, [r4]
movw r5, #0x1100
movt r5, #0x800
mov r0, r5
blx r4
mov r8, r0
add r7, sp, #16
mov r0, r7
mov r1, #0
blx r8
add r0, r5, #0x40
blx r4
mov r8, r0
add r6, r5, #0x100
str r6, [sp]
mov r0, #0
str r0, [sp, #4]
add r0, r6, #0xa0
str r0, [sp, #8]
mov r0, #7
str r0, [sp, #12]
mov r0, r7
mov r1, #99
movw r2, #0x7788
movt r2, #0x5566
movw r3, #0x3344
movt r3, #0x1122
blx r8
add r0, r5, #0x80
blx r4
mov r8, r0
movw r2, #0x7788
movt r2, #0x5566
movw r3, #0x3344
movt r3, #0x1122
str r2, [sp]
str r3, [sp, #4]
mov r0, #9
str r0, [sp, #8]
mov r0, r7
mov r1, r6
add r2, r6, #0x80
add r3, r6, #0xa0
blx r8
mov r0, #42
add sp, sp, #24
pop {r4-r8, pc}""", mutate=data, extended=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored texture upload invoked', r.stderr)
        self.assertIn('authored texture readback invoked', r.stderr)
        self.assertIn('returned r0=0x2a', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_nvn_window_active_texture_count_round_trip(self):
        def names(image):
            for i, name in enumerate(('nvnWindowBuilderSetDefaults', 'nvnWindowBuilderSetNumActiveTextures',
                                      'nvnWindowBuilderGetNumActiveTextures', 'nvnWindowInitialize',
                                      'nvnWindowSetNumActiveTextures', 'nvnWindowGetNumActiveTextures')):
                raw = name.encode() + b'\0'
                at = 0x900 + 0x40 * i
                image[at:at+len(raw)] = raw
        r = self.callback_fixture('nvnBootstrapLoader', '''push {r4-r8, lr}
sub sp, sp, #16
movw r4, #0x820
movt r4, #0x800
ldr r4, [r4]
movw r5, #0x900
movt r5, #0x800
mov r0, r5
blx r4
mov r6, r0
mov r0, sp
blx r6
add r0, r5, #0x40
blx r4
mov r6, r0
mov r0, sp
mov r1, #2
blx r6
add r0, r5, #0x80
blx r4
mov r6, r0
mov r0, sp
blx r6
mov r7, r0
add r0, r5, #0xc0
blx r4
mov r6, r0
add r0, sp, #8
mov r1, sp
blx r6
add r0, r5, #0x100
blx r4
mov r6, r0
add r0, sp, #8
mov r1, #3
blx r6
add r0, r5, #0x140
blx r4
mov r6, r0
add r0, sp, #8
blx r6
add r0, r0, r7
add sp, sp, #16
pop {r4-r8, pc}''', mutate=names)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x5', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_nvn_hard_float_argument_does_not_shift_integer_registers(self):
        r = self.callback_fixture('nvnBootstrapLoader', '''.fpu neon
push {r4, lr}
adr r0, function_name
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
mov r4, r0
mov r0, #0
mov r1, #1
mov r2, #7
mov r3, #255
vmov.f32 s0, #0.5
blx r4
mov r0, #12
pop {r4, pc}
function_name: .asciz "nvnCommandBufferClearDepthStencil"
.align 2''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored hard-float NVN call passed', r.stderr)
        self.assertIn('returned r0=0xc', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_inline_nvn_state_preserves_flags_registers_and_result(self):
        for enabled in ('0', '1'):
            with self.subTest(inline_nvn=enabled):
                r = self.callback_fixture('nvnBootstrapLoader', '''push {r4, r5, r6, lr}
sub sp, sp, #16
adr r0, defaults_name
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
mov r4, r0
adr r0, format_name
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
mov r5, r0
mov r0, sp
blx r4
mov r6, #7
cmp r6, #7
mov r0, sp
blx r5
moveq r1, #1
movne r1, #99
add r0, r0, r1
add r0, r0, r6
add sp, sp, #16
pop {r4, r5, r6, pc}
defaults_name: .asciz "nvnVertexAttribStateSetDefaults"
format_name: .asciz "nvnVertexAttribStateGetStreamIndex"
.align 2''', env=dict(os.environ, DM_ARM32_INLINE_NVN=enabled))
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x2d', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_inline_nvn_buffer_address_preserves_wide_result(self):
        for inline in ('0', '1'):
            with self.subTest(inline=inline):
                r = self.callback_fixture('nvnBootstrapLoader', """push {r4-r7,lr}
sub sp, sp, #20
movw r4, #0x1020
movt r4, #0x800
ldr r4, [r4]
adr r0, init_name
blx r4
mov r5, r0
adr r0, address_name
blx r4
mov r6, r0
mov r0, sp
mov r1, #0
blx r5
cmp r0, #1
bne bad
mov r7, #3
loop:
cmp r7, #3
mov r0, sp
blx r6
movw r2, #0xdef0
movt r2, #0x9abc
cmp r0, r2
bne bad
movw r2, #0x5678
movt r2, #0x1234
cmp r1, r2
bne bad
subs r7, r7, #1
bne loop
mov r0, #42
b done
bad: mov r0, #0
done:
add sp, sp, #20
pop {r4-r7,pc}
init_name: .asciz "nvnBufferInitialize"
address_name: .asciz "nvnBufferGetAddress"
.align 2""", env=dict(os.environ, DM_ARM32_INLINE_NVN=inline, DM_ARM32_DIRECT_MEMORY='1'), extended=True)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x2a', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_callback_free_command_buffer_lifecycle(self):
        for inline in ('0', '1'):
            for retired in (False, True):
                with self.subTest(inline=inline, retired=retired):
                    tail = ('mov r0, r7\nblx r6\n' if retired else '')
                    r = self.callback_fixture('nvnBootstrapLoader', """push {r4-r8,lr}
sub sp, sp, #48
movw r4, #0x1020
movt r4, #0x800
ldr r4, [r4]
adr r0, init_name
blx r4
mov r5, r0
add r7, sp, #16
mov r0, r7
mov r1, #0
blx r5
cmp r0, #1
bne bad
adr r0, begin_name
blx r4
mov r6, r0
mov r0, r7
cmp r7, r7
blx r6
bne bad
adr r0, control_name
blx r4
mov r5, r0
mov r0, r7
add r1, sp, #24
mov r2, #16
blx r5
ldr r0, [sp, #36]
movw r1, #0x1234
cmp r0, r1
bne bad
adr r0, final_name
blx r4
mov r5, r0
mov r0, r7
blx r5
""" + tail + """mov r0, #42
b done
bad: mov r0, #0
done:
add sp, sp, #48
pop {r4-r8,pc}
init_name: .asciz "nvnCommandBufferInitialize"
begin_name: .asciz "nvnCommandBufferBeginRecording"
control_name: .asciz "nvnCommandBufferAddControlMemory"
final_name: .asciz "nvnCommandBufferFinalize"
.align 2""", env=dict(os.environ, DM_ARM32_INLINE_LIFECYCLE=inline,
                    DM_ARM32_CORE_EXECUTOR='1', DM_ARM32_DIRECT_MEMORY='1'), extended=True)
                    self.assertIn('authored record finalized', r.stderr)
                    if retired:
                        self.assertNotEqual(r.returncode, 0, r.stderr)
                        self.assertIn('NVN object not initialized', r.stderr)
                    else:
                        self.assertEqual(r.returncode, 0, r.stderr)
                        self.assertIn('returned r0=0x2a', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_inline_nvn_record_guard_preserves_guest_callback_fallback(self):
        r = self.callback_fixture('nvnBootstrapLoader', """push {r4-r8,lr}
sub sp, sp, #48
movw r4, #0x1020
movt r4, #0x800
ldr r4, [r4]
adr r0, init_name
blx r4
mov r5, r0
adr r0, bind_name
blx r4
mov r6, r0
add r7, sp, #16
mov r0, r7
mov r1, #0
blx r5
adr r0, cb_name
blx r4
mov r5, r0
mov r0, r7
adr r1, callback
blx r5
adr r0, data_name
blx r4
mov r5, r0
mov r0, r7
add r8, sp, #12
mov r1, #0
str r1, [r8]
mov r1, r8
blx r5
movw r0, #0xdef0
movt r0, #0x9abc
str r0, [sp]
movw r0, #0x5678
movt r0, #0x1234
str r0, [sp, #4]
mov r0, r7
mov r1, #1
mov r2, #3
blx r6
ldr r0, [r8]
cmp r0, #0
bne bad
mov r0, r7
mov r1, #1
mov r2, #3
blx r6
ldr r0, [r8]
cmp r0, #64
bne bad
mov r0, #42
b done
bad: mov r0, #0
done:
add sp, sp, #48
pop {r4-r8,pc}
init_name: .asciz "nvnCommandBufferInitialize"
bind_name: .asciz "nvnCommandBufferBindTexture"
cb_name: .asciz "nvnCommandBufferSetMemoryCallback"
data_name: .asciz "nvnCommandBufferSetMemoryCallbackData"
.align 2
.org 0x2c0
callback:
str r2, [r3]
bx lr
""", env=dict(os.environ, DM_ARM32_INLINE_RECORD='1', DM_ARM32_CORE_EXECUTOR='1',
                 DM_ARM32_DIRECT_MEMORY='1', DM_ARM32_INLINE_LIFECYCLE='1', ARM32_TEST_INLINE_RECORD='1'), extended=True, extra_seeds=(0x300,))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored record 1 complete', r.stderr)
        self.assertIn('authored record 2 complete', r.stderr)
        self.assertIn('returned r0=0x2a', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_null_texture_query_fails_before_native_host(self):
        r = self.callback_fixture('nvnBootstrapLoader', '''push {r4, lr}
adr r0, function_name
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
mov r4, r0
mov r0, #0
blx r4
pop {r4, pc}
function_name: .asciz "nvnTextureGetFlags"
.align 2''')
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('null ARM32 texture argument in nvnTextureGetFlags', r.stderr)
        self.assertNotIn('invalid texture reached native host', r.stderr)

    def cached_map_fixture(self, tail, *, mode='mapped', pool=False,
                           heap_backing=False, heap_object=False, cached='1'):
        kind = 'MemoryPool' if pool else 'Buffer'
        def names(image):
            for at, text in ((0x900, 'nvnDeviceGetInteger'),
                             (0x930, f'nvn{kind}Initialize'), (0x950, f'nvn{kind}Map'),
                             (0x970, f'nvn{kind}Finalize'), (0x9a0, 'nvnMemoryPoolInitialize')):
                raw = text.encode()+b'\0';image[at:at+len(raw)] = raw
        heap = 'mov r1, #0x200000\nsvc #1\nmov r8, r1\n' if heap_backing or heap_object else ''
        out = 'mov r2, r8\n' if heap_backing else 'mov r2, sp\n'
        obj = 'add r4, r8, #128\n' if heap_object else 'add r4, sp, #128\n'
        assembly = '''push {r4, r5, r6, r7, r8, lr}
sub sp, sp, #256
''' + heap + '''movw r6, #0x820
movt r6, #0x800
ldr r6, [r6]
movw r0, #0x900
movt r0, #0x800
blx r6
mov r7, r0
mov r0, #0
mov r1, #0
''' + out + '''blx r7
movw r0, #0x930
movt r0, #0x800
blx r6
mov r5, r0
''' + obj + '''mov r0, r4
mov r1, #0
blx r5
movw r0, #0x950
movt r0, #0x800
blx r6
mov r7, r0
''' + tail + '''
add sp, sp, #256
pop {r4, r5, r6, r7, r8, pc}'''
        return self.callback_fixture('nvnBootstrapLoader', assembly,
                                     env=dict(os.environ, ARM32_TEST_BUFFER_MAP=mode,
                                              ARM32_TEST_REPORT_MAP_CALLS='1',
                                              DM_ARM32_INLINE_BUFFER_MAP='1',
                                              DM_ARM32_CACHED_CPU_MAPS=cached,
                                              DM_ARM32_BUFFER_MAP_PROFILE='1'), mutate=names)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_native_nvn_reverse_lookup_tracks_pool_lifetime(self):
        for mode in ('live', 'retired', 'reinitialized', 'retyped'):
            with self.subTest(mode=mode):
                tail = ''
                if mode in ('retired', 'reinitialized'):
                    tail += """adr r0, finalize_name
blx r4
mov r8, r0
mov r0, r7
blx r8
"""
                if mode == 'reinitialized':
                    tail += "mov r0, r7\nmov r1, #0\nblx r5\n"
                if mode == 'retyped':
                    tail += "mov r0, r7\nmov r1, #0\nblx r6\n"
                r = self.callback_fixture('nvnBootstrapLoader', """push {r4-r8,lr}
sub sp, sp, #48
movw r4, #0x1020
movt r4, #0x800
ldr r4, [r4]
adr r0, pool_name
blx r4
mov r5, r0
adr r0, buffer_name
blx r4
mov r6, r0
add r7, sp, #16
mov r0, r7
mov r1, #0
blx r5
mov r0, sp
mov r1, #0
blx r6
adr r0, get_name
blx r4
mov r8, r0
mov r0, sp
blx r8
cmp r0, r7
bne bad
""" + tail + """adr r0, get_name
blx r4
mov r8, r0
mov r0, sp
blx r8
cmp r0, r7
bne bad
mov r0, #42
b done
bad: mov r0, #0
done:
add sp, sp, #48
pop {r4-r8,pc}
pool_name: .asciz "nvnMemoryPoolInitialize"
buffer_name: .asciz "nvnBufferInitialize"
get_name: .asciz "nvnBufferGetMemoryPool"
finalize_name: .asciz "nvnMemoryPoolFinalize"
.align 2""", extended=True)
                if mode in ('retired', 'retyped'):
                    self.assertNotEqual(r.returncode, 0, r.stderr)
                    self.assertIn('NVN returned an unregistered native object', r.stderr)
                else:
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertIn('returned r0=0x2a', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_cached_map_calls_native_query_again_when_pointer_changes(self):
        for cached in ('0', '1'):
            for pool in (False, True):
                with self.subTest(cached=cached, pool=pool):
                    r = self.cached_map_fixture('''mov r5, #3
mov r8, #0
1: mov r0, r4
blx r7
sub r0, r0, sp
add r8, r8, r0
subs r5, r5, #1
bne 1b
mov r0, r8''', mode='alternating', pool=pool, cached=cached)
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertIn('returned r0=0x10', r.stderr)
                    self.assertIn('authored native map calls=3', r.stderr)
                    if cached == '1': self.assertIn('context=0 hits=2 misses=1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_cached_map_does_not_reuse_pointer_when_native_query_returns_null(self):
        for pool in (False, True):
            r = self.cached_map_fixture('mov r0, r4\nblx r7\nmov r0, r4\nblx r7', mode='second_null', pool=pool)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn('returned r0=0x0', r.stderr)
            self.assertIn('authored native map calls=2', r.stderr)
            self.assertIn('context=0 hits=1 misses=1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_cached_map_rejects_finalized_object_before_native_query(self):
        for pool in (False, True):
            r = self.cached_map_fixture('''mov r0, r4
blx r7
movw r0, #0x970
movt r0, #0x800
blx r6
mov r8, r0
mov r0, r4
blx r8
mov r0, r4
blx r7''', pool=pool)
            self.assertNotEqual(r.returncode, 0, r.stderr)
            self.assertIn('NVN object not initialized', r.stderr)
            self.assertIn('authored native map calls=1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_cached_map_revalidates_reinitialized_object_at_same_guest_address(self):
        for pool in (False, True):
            r = self.cached_map_fixture('''mov r0, r4
blx r7
movw r0, #0x970
movt r0, #0x800
blx r6
mov r8, r0
mov r0, r4
blx r8
mov r0, r4
mov r1, #0
blx r5
mov r0, r4
blx r7
sub r0, r0, sp''', pool=pool)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertIn('returned r0=0x4', r.stderr)
            self.assertIn('authored native map calls=2', r.stderr)
            self.assertIn('context=0 hits=0 misses=2', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_cached_map_rejects_guest_address_reused_for_another_object_type(self):
        r = self.cached_map_fixture('''mov r0, r4
blx r7
movw r0, #0x9a0
movt r0, #0x800
blx r6
mov r8, r0
mov r0, r4
mov r1, #0
blx r8
mov r0, r4
blx r7''')
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('NVN object type mismatch', r.stderr)
        self.assertIn('authored native map calls=1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_cached_map_rechecks_object_and_result_transfer_permissions(self):
        for object_revoked in (False, True):
            with self.subTest(object_revoked=object_revoked):
                r = self.cached_map_fixture('''mov r0, r4
blx r7
mov r0, sp
mov r1, r8
mov r2, #0x1000
mov r3, #0
svc #0x15
mov r0, r4
blx r7''', heap_object=object_revoked, heap_backing=not object_revoked)
                self.assertNotEqual(r.returncode, 0, r.stderr)
                self.assertIn('transfer-memory owner permission denied' if object_revoked else
                              'host callback pointer is not guest-backed', r.stderr)
                self.assertIn('authored native map calls='+('1' if object_revoked else '2'), r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_cached_map_recomputes_reverse_address_after_stack_loan(self):
        r = self.cached_map_fixture('''mov r0, r4
blx r7
mov r0, #0xf9000000
mov r1, r8
mov r2, #0x1000
svc #4
cmp r0, #0
bne bad
mov r0, r4
blx r7
sub r0, r0, #0xf9000000
b done
bad: udf #0
done:''', heap_backing=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x4', r.stderr)
        self.assertIn('context=0 hits=0 misses=2', r.stderr)

    def buffer_map_fixture(self, mode, inline, pool=False):
        def names(image):
            kind = 'MemoryPool' if pool else 'Buffer'
            for at, text in ((0x900, 'nvnDeviceGetInteger'), (0x930, f'nvn{kind}Initialize'), (0x950, f'nvn{kind}Map')):
                raw = text.encode()+b'\0'
                image[at:at+len(raw)] = raw
        result = 'sub r0, r0, sp\n' if mode == 'mapped' else ''
        if mode == 'guarded': result = 'mov r2, #51\nstr r2, [r0]\nldr r0, [r0]\n'
        return self.callback_fixture('nvnBootstrapLoader', '''push {r4, r5, r6, r7, lr}
sub sp, sp, #256
movw r6, #0x820
movt r6, #0x800
ldr r6, [r6]
movw r0, #0x900
movt r0, #0x800
blx r6
mov r7, r0
mov r0, #0
mov r1, #0
mov r2, sp
blx r7
movw r0, #0x930
movt r0, #0x800
blx r6
mov r7, r0
add r4, sp, #128
mov r0, r4
mov r1, #0
blx r7
movw r0, #0x950
movt r0, #0x800
blx r6
mov r7, r0
mov r5, #3
vmov.f32 s16, #0.5
cmp r5, #3
mov r0, r4
blx r7
moveq r3, #7
movne r3, #99
''' + result + '''add r0, r0, r3
add r0, r0, r5
vmov r1, s16
lsr r1, r1, #28
add r0, r0, r1
add sp, sp, #256
pop {r4, r5, r6, r7, pc}''',
                                     env=dict(os.environ, ARM32_TEST_BUFFER_MAP=mode,
                                              DM_ARM32_INLINE_BUFFER_MAP=inline), mutate=names)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_buffer_map_preserves_guest_pointer_null_flags_and_callee_saved_registers(self):
        for inline in ('0', '1'):
            for pool in (False, True):
                for mode, expected in (('mapped', 0x11), ('null', 0xd)):
                    with self.subTest(inline=inline, mode=mode, pool=pool):
                        r = self.buffer_map_fixture(mode, inline, pool)
                        self.assertEqual(r.returncode, 0, r.stderr)
                        self.assertIn(f'returned r0={expected:#x}', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_direct_memory_does_not_write_valid_memory_after_a_guest_fault(self):
        for direct in ('0', '1'):
            with self.subTest(direct=direct):
                r = self.callback_fixture('nvnBootstrapLoader', '''push {r4, lr}
sub sp, sp, #64
adr r0, query_name
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
mov r4, r0
mov r0, #0
mov r1, #0
mov r2, sp
blx r4
mov r1, #0x8000000
mov r2, #119
str r2, [r1]
str r2, [sp]
add sp, sp, #64
pop {r4, pc}
query_name: .asciz "nvnDeviceGetInteger"
.align 2''', env=dict(os.environ, DM_ARM32_DIRECT_MEMORY=direct,
                     ARM32_TEST_REPORT_MAP_WORD='1'))
                self.assertNotEqual(r.returncode, 0, r.stderr)
                self.assertIn('read-only module', r.stderr)
                self.assertIn('authored mapped word after execution 0x55', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_callback_only_cpu_leaves_native_write_faults_to_the_host(self):
        for inline in ('0', '1'):
            for pool in (False, True):
                with self.subTest(inline=inline, pool=pool):
                    r = self.buffer_map_fixture('guarded', inline, pool)
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertIn('returned r0=0x40', r.stderr)
                    self.assertIn('authored native write guard handled 1 fault(s)', r.stderr)
                    self.assertNotIn('Unhandled EXC_BAD_ACCESS', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_buffer_map_rejects_native_pointer_without_guest_backing_on_both_paths(self):
        for inline in ('0', '1'):
            for pool in (False, True):
                with self.subTest(inline=inline, pool=pool):
                    r = self.buffer_map_fixture('foreign', inline, pool)
                    self.assertNotEqual(r.returncode, 0, r.stderr)
                    self.assertIn('host callback pointer is not guest-backed', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_nvn_float_result_is_returned_in_s0(self):
        r = self.callback_fixture('nvnBootstrapLoader', '''.fpu neon
push {r4, lr}
adr r0, function_name
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
mov r4, r0
mov r0, #0
blx r4
vmov r0, s0
pop {r4, pc}
function_name: .asciz "nvnSamplerBuilderGetLodBias"
.align 2''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x3fa00000', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_nvn_trampoline_writes_state_in_guest_backing(self):
        r = self.callback_fixture('nvnBootstrapLoader', '''push {r4, lr}
sub sp, sp, #24
mov r0, #29
str r0, [sp, #16]
adr r0, function_name
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
mov r3, r0
mov r0, sp
blx r3
ldr r0, [sp]
ldr r1, [sp, #16]
add r0, r0, r1
add sp, sp, #24
pop {r4, pc}
function_name: .asciz "nvnTextureViewSetDefaults"
.align 2''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x12345695', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_file_read_converts_handle_offset_and_size_without_overwriting_neighbor(self):
        r = self.callback_fixture(['_ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci',
                                  '_ZN2nn2fs8ReadFileEPjNS0_10FileHandleExPvj'], '''push {r4, lr}
sub sp, sp, #8
movw r4, #0x850
movt r4, #0x800
mov r0, #13
str r0, [r4, #4]
add r0, r4, #8
add r1, r4, #48
mov r2, #1
ldr r3, [r4, #-48]
blx r3
mov r0, r4
ldr r1, [r4, #8]
mov r2, #5
mov r3, #1
add ip, r4, #16
str ip, [sp]
mov ip, #3
str ip, [sp, #4]
ldr ip, [r4, #-44]
blx ip
ldr r0, [r4]
ldr r1, [r4, #4]
ldrb r2, [r4, #16]
add r0, r0, r1
add r0, r0, r2
add sp, sp, #8
pop {r4, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x68', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_bounded_trace_poll_observes_live_enable_and_disable(self):
        for bounded in ('0', '1'):
            with self.subTest(bounded=bounded):
                env = dict(os.environ, DM_ARM32_BOUND_TRACE_POLL=bounded,
                           ARM32_TEST_FIXED_CLOCK='1', ARM32_TEST_TRACE_TOGGLE='1')
                env.pop('DM_ARM32_PC_TRACE', None)
                r = self.callback_fixture('_ZN2nn2oe10InitializeEv', '''push {r4, r5, lr}
movw r4, #0x820
movt r4, #0x800
ldr r4, [r4]
blx r4
movw r5, #0x27c0
movt r5, #9
1: subs r5, r5, #1
bne 1b
blx r4
movw r5, #0x27c0
movt r5, #9
2: subs r5, r5, #1
bne 2b
mov r0, #7
pop {r4, r5, pc}''', env=env)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x7', r.stderr)
                self.assertIn('module reads=0', r.stderr)
                self.assertEqual(r.stderr.count('snapshot context=0 time='), 1, r.stderr)
                self.assertIn('snapshot context=0 time=12 ', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_counter_and_svc_follow_external_clock_not_instruction_count(self):
        r = self.callback_fixture('_ZN2nn2oe10InitializeEv', '''push {r4, r5, lr}
mrrc p15, 0, r4, r5, c14
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
svc #0x1e
mrrc p15, 0, r2, r3, c14
cmp r0, r2
cmpeq r1, r3
bne bad
subs r0, r0, r4
sbc r1, r1, r5
cmp r1, #0
bne bad
pop {r4, r5, pc}
bad: udf #0''', env=dict(os.environ, ARM32_TEST_FIXED_CLOCK='1'))
        self.assertEqual(r.returncode, 0, r.stderr)
        # The authored host callback advanced exactly 10 ms: 192,000 ticks at
        # Horizon's 19.2 MHz, shared by MRRC and GetSystemTick.
        self.assertIn('returned r0=0x2ee00', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_address_arbiter_wait_converts_split_timeout_and_preserves_r4(self):
        for infinite in (False, True):
            with self.subTest(infinite=infinite):
                timeout = 'mvn r3, #0\nmvn r4, #0' if infinite else 'movw r3, #0x4321\nmovt r3, #0x8765\nmovw r4, #0x5678\nmovt r4, #0x1234'
                self.fixture('push {r4, lr}\nsub sp, sp, #8\nmov r0, #7\nstr r0, [sp]\nmov r0, sp\nmov r1, #2\nmov r2, #7\n'+timeout+'''
svc #0x34
movw r1, #0xea01
cmp r0, r1
bne bad
mov r0, r4
add sp, sp, #8
pop {r4, pc}
bad: udf #0''')
                env = dict(os.environ, ARM32_TEST_THREADS='1')
                if infinite:
                    env['ARM32_TEST_INFINITE_WAIT'] = '1'
                r = subprocess.run([CALLBACK_HOST, str(self.root)], capture_output=True, text=True, timeout=30, env=env)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('authored address-arbiter wait passed', r.stderr)
                self.assertIn('returned r0='+('0xffffffff' if infinite else '0x12345678'), r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_address_arbiter_signal_converts_address_and_count(self):
        self.fixture('''push {lr}
sub sp, sp, #4
mov r0, #7
str r0, [sp]
mov r0, sp
mov r1, #1
mov r2, #7
mvn r3, #0
svc #0x35
ldr r0, [sp]
add sp, sp, #4
pop {pc}''')
        r = subprocess.run([CALLBACK_HOST, str(self.root)], capture_output=True, text=True, timeout=30,
                           env=dict(os.environ, ARM32_TEST_THREADS='1'))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored address-arbiter signal passed', r.stderr)
        self.assertIn('returned r0=0x8', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_address_arbiter_rejects_bad_addresses_before_native_backend(self):
        for svc in ('0x34', '0x35'):
            for address, expected in ((1, '0xcc01'), (0, '0xd401')):
                with self.subTest(svc=svc, address=address):
                    self.fixture(f'mov r0, #{address}\nmov r1, #2\nsvc #{svc}\nbx lr')
                    r = subprocess.run([CALLBACK_HOST, str(self.root)], capture_output=True, text=True, timeout=30,
                                       env=dict(os.environ, ARM32_TEST_THREADS='1'))
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertIn('returned r0='+expected, r.stderr)
                    self.assertNotIn('authored address-arbiter', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_worker_shares_cache_but_preserves_each_threads_registers(self):
        self.fixture('''.fpu neon
push {r4, r5, lr}
mrc p15, 0, r4, c13, c0, 3
mov r0, #77
mcr p15, 0, r0, c13, c0, 2
mov r0, #7
vmov s0, r0
mov r1, #0x200000
svc #1
add r3, r1, #0x10000
adr r1, worker
mov r2, r4
mov r0, #30
mov r4, #0
svc #8
str r1, [sp, #-4]!
mov r0, r1
svc #9
mov r1, sp
mov r2, #1
mvn r0, #0
mvn r3, #0
svc #0x18
add sp, sp, #4
mrc p15, 0, r1, c13, c0, 2
mrc p15, 0, r2, c13, c0, 3
ldr r0, [r2]
add r0, r0, r1
vmov r1, s0
add r0, r0, r1
pop {r4, r5, pc}
worker:
mrc p15, 0, r1, c13, c0, 3
cmp r1, r0
beq broken
mrc p15, 0, r2, c13, c0, 2
cmp r2, #0
bne broken
mov r2, #91
str r2, [r0]
mcr p15, 0, r2, c13, c0, 2
vmov s0, r2
bx lr
broken: udf #0''')
        r = subprocess.run([CALLBACK_HOST, str(self.root)], capture_output=True, text=True, timeout=30,
                           env=dict(os.environ, ARM32_TEST_THREADS='1'))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xaf', r.stderr)
        self.assertEqual(r.stderr.count('linked '), 3, r.stderr)
        self.assertIn('virtual CPU=1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_movie_decoder_shadow_event_and_wide_timestamp(self):
        names = [
            '_ZN5movie7DecoderC1ENS_11DecoderTypeENS_19DecoderOutputFormatENS_11DecoderModeEi',
            '_ZN5movie7Decoder20RegisterClientEventsEPNS_13DecoderEventsE',
            '_ZN5movie7Decoder24SendInputBufferForDecodeEiiixj',
            '_ZN5movie7Decoder24AcquireOutputBufferIndexEPiPxPjS1_',
            '_ZN5movie7DecoderD1Ev', '_ZTVN5movie7DecoderE',
            '_ZN2nn2os11SignalEventEPNS0_9EventTypeE',
            '_ZN5movie7Decoder14GetInputBufferEiPNS_6BufferE',
            '_ZN5movie6Buffer18SetDataAndCapacityEPvj', '_ZN5movie6Buffer8SetRangeEii']
        def mutate(image):
            # The event callback is original ARM code, not a native pointer.
            struct.pack_into('<I', image, 0x900+32+16*5+4, 0x1080)
            struct.pack_into('<I', image, 0x900+32+16*6+4, 0x380)
            struct.pack_into('<III', image, 0x380, 0xe3a01042, 0xe5801000, 0xe12fff1e)
            # Original callbacks must retain first-defined lookup, including
            # a local definition before a later global definition. The latter
            # points at the trap, so confusing it with the global lookup fails.
            event_symbol = 0x900+32+16*6
            image[event_symbol+12] = 0x02
            name_offset, = struct.unpack_from('<I', image, event_symbol)
            struct.pack_into('<IIIBBH', image, 0x900+32+16*len(names), name_offset, 0x3f0, 4, 0x12, 0, 1)
            struct.pack_into('<I', image, 0xb04, 3+len(names))
            struct.pack_into('<I', image, 0x900+32+16*8+4, 0x390)
            struct.pack_into('<III', image, 0x390, 0xe5801000, 0xe5802004, 0xe12fff1e)
            struct.pack_into('<I', image, 0x900+32+16*9+4, 0x3a0)
            struct.pack_into('<III', image, 0x3a0, 0xe5801008, 0xe580200c, 0xe12fff1e)
        # Use the fixture's original code path for the SDK signal callback.
        r = self.callback_fixture(names, """push {r4-r8,lr}
sub sp, sp, #64
movw r4, #0x1020
movt r4, #0x800
add r5, sp, #16
add r6, sp, #32
mov r0, #0x77
str r0, [r5, #8]
mov r0, #31
str r0, [sp]
mov r0, r5
mov r1, #1
mov r2, #4
mov r3, #1
ldr ip, [r4]
blx ip
cmp r0, r5
bne bad
ldr r0, [r5]
movw r1, #0x1088
movt r1, #0x800
cmp r0, r1
bne bad
ldr r0, [r5, #4]
cmp r0, r5
bne bad
ldr r0, [r5, #8]
cmp r0, #0x77
bne bad
add r7, sp, #48
mov r0, #0
str r0, [r7]
str r0, [r6, #4]
str r0, [r6, #8]
str r0, [r6, #12]
str r7, [r6]
mov r0, r5
mov r1, r6
ldr ip, [r4, #4]
blx ip
ldr r0, [r7]
cmp r0, #0x42
bne bad
mov r0, r5
mov r1, #3
mov r2, r6
ldr ip, [r4, #28]
blx ip
cmp r0, #0
bne bad
ldr r8, [r6]
ldr r0, [r6, #4]
cmp r0, #4096
bne bad
ldr r0, [r6, #8]
cmp r0, #0
bne bad
ldr r0, [r6, #12]
cmp r0, #4
bne bad
ldr r0, [r8]
movw r1, #0x4f4d
movt r1, #0x4956
cmp r0, r1
bne bad
movw r0, #0x4144
movt r0, #0x4154
str r0, [r8]
movw r0, #0xdef0
movt r0, #0x9abc
str r0, [sp]
movw r0, #0x5678
movt r0, #0x1234
str r0, [sp, #4]
mov r0, #4
str r0, [sp, #8]
mov r0, r5
mov r1, #3
mov r2, #7
mov r3, #99
ldr ip, [r4, #8]
blx ip
cmp r0, #0x42
bne bad
add r0, r6, #4
str r0, [sp]
mov r0, r5
mov r1, r6
mov r2, r7
add r3, r6, #8
ldr ip, [r4, #12]
blx ip
cmp r0, #0
bne bad
ldr r0, [r6]
cmp r0, #8
bne bad
ldr r0, [r6, #4]
cmp r0, #2
bne bad
ldr r0, [r6, #8]
cmp r0, #4
bne bad
ldr r0, [r7]
movw r1, #0x7788
movt r1, #0x5566
cmp r0, r1
bne bad
ldr r0, [r7, #4]
movw r1, #0x3344
movt r1, #0x1122
cmp r0, r1
bne bad
mov r0, r5
ldr ip, [r4, #16]
blx ip
ldr r0, [r5, #4]
cmp r0, #0
bne bad
mov r0, #0x42
b done
bad:
mov r0, #0
done:
add sp, sp, #64
pop {r4-r8,pc}""", env=dict(os.environ, ARM32_TEST_MOVIE='1'), mutate=mutate, extended=True, extra_seeds=(0x380,0x390,0x3a0))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored movie decoder ABI passed', r.stderr)
        self.assertIn('returned r0=0x42', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_audio_out_descriptor_lifecycle(self):
        names = ['_ZN2nn5audio19OpenDefaultAudioOutEPNS0_8AudioOutERKNS0_17AudioOutParameterE', '_ZN2nn5audio15GetAudioOutNameEPKNS0_8AudioOutE', '_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE', '_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE', '_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE', '_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE', '_ZN2nn5audio28GetAudioOutPlayedSampleCountEPKNS0_8AudioOutE', '_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE']
        r = self.callback_fixture(names, '''push {r4-r8,lr}
sub sp, sp, #0x200
movw r4, #0x1020
movt r4, #0x800
mov r5, sp
add r6, sp, #0x160
add r7, sp, #0x120
movw r0, #48000
str r0, [r7]
mov r0, #2
str r0, [r7, #4]
mov r0, #0x77
str r0, [r5, #0x110]
mov r0, r5
mov r1, r7
ldr ip, [r4]
blx ip
cmp r0, #0
bne bad
ldr r0, [r5]
movw r1, #48000
cmp r0, r1
bne bad
ldr r0, [r5, #0x110]
cmp r0, #0x77
bne bad
mov r0, r5
ldr ip, [r4, #4]
blx ip
add r1, r5, #16
cmp r0, r1
bne bad
ldrb r0, [r0]
cmp r0, #68
bne bad
mov r0, r5
ldr ip, [r4, #8]
blx ip
cmp r0, #0
bne bad
ldr r0, [r5, #12]
cmp r0, #0
bne bad
mov r0, #0
str r0, [r6]
str r0, [r6, #4]
str r0, [r6, #12]
str r0, [r6, #20]
str r0, [r6, #28]
str r0, [r6, #36]
add r8, sp, #0x190
str r8, [r6, #8]
movw r0, #0x4241
movt r0, #0x4443
str r0, [r8, #4]
mov r0, #8
str r0, [r6, #16]
mov r0, #4
str r0, [r6, #24]
str r0, [r6, #32]
mov r0, r5
mov r1, r6
ldr ip, [r4, #16]
blx ip
cmp r0, #1
bne bad
mov r0, #0
str r0, [r8, #4]
mov r0, r5
mov r1, r6
ldr ip, [r4, #16]
blx ip
cmp r0, #0
bne bad
mov r0, r5
ldr ip, [r4, #20]
blx ip
cmp r0, r6
bne bad
mov r0, r5
ldr ip, [r4, #20]
blx ip
cmp r0, #0
bne bad
mov r0, r5
ldr ip, [r4, #24]
blx ip
movw r2, #0xdef0
movt r2, #0x9abc
cmp r0, r2
bne bad
movw r2, #0x5678
movt r2, #0x1234
cmp r1, r2
bne bad
mov r0, r5
ldr ip, [r4, #12]
blx ip
ldr r0, [r5, #12]
cmp r0, #1
bne bad
mov r0, r5
ldr ip, [r4, #28]
blx ip
mov r0, #42
b done
bad:
mov r0, #0
done:
add sp, sp, #0x200
pop {r4-r8,pc}''', extended=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored AudioOut lifecycle passed', r.stderr)
        self.assertIn('returned r0=0x2a', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_audio_device_notifications_and_name_layouts(self):
        for name, size, is_list, result in (
                ('_ZN2nn5audio39AcquireAudioDeviceNotificationForOutputEPNS_2os11SystemEventE', 0x40, False, 0x499),
                ('_ZN2nn5audio36AcquireAudioOutputDeviceNotificationEPNS_2os11SystemEventE', 0x40, False, 0x499),
                ('_ZN2nn5audio19ListAudioDeviceNameEPNS0_15AudioDeviceNameEi', 0x100, True, 1),
                ('_ZN2nn5audio25ListAudioOutputDeviceNameEPNS0_15AudioDeviceNameEi', 0x100, True, 1),
                ('_ZN2nn5audio24GetActiveAudioDeviceNameEPNS0_15AudioDeviceNameE', 0x100, False, None),
                ('_ZN2nn5audio30GetActiveAudioOutputDeviceNameEPNS0_15AudioDeviceNameE', 0x100, False, None)):
            with self.subTest(name=name):
                check = f'movw r2, #{result}\ncmp r0, r2\nbne bad' if result is not None else ''
                r = self.callback_fixture(name, f'''push {{r4, lr}}
sub sp, sp, #0x300
mov r0, #0x77
strb r0, [sp, #{size}]
mov r0, sp
mov r1, #2
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
{check}
ldrb r0, [sp, #{size-1}]
ldrb r1, [sp, #{size}]
add r0, r0, r1
b done
bad:
mov r0, #0
done:
add sp, sp, #0x300
pop {{r4, pc}}''')
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0xb9', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_time_posix_and_calendar_guest_layouts(self):
        r = self.callback_fixture(['_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE',
                                   '_ZN2nn4time14ToCalendarTimeEPNS0_12CalendarTimeEPNS0_22CalendarAdditionalInfoERKNS0_9PosixTimeE',
                                   '_ZN2nn4time19ToCalendarTimeInUtcERKNS0_9PosixTimeE'], '''push {r4-r6, lr}
sub sp, sp, #64
movw r4, #0x820
movt r4, #0x800
mov r0, sp
ldr ip, [r4]
blx ip
mov r0, #0x77
str r0, [sp, #16]
str r0, [sp, #44]
add r0, sp, #8
add r1, sp, #20
mov r2, sp
ldr ip, [r4, #4]
blx ip
cmp r0, #0
bne bad
ldrb r0, [sp, #15]
cmp r0, #0x42
bne bad
ldrb r0, [sp, #43]
cmp r0, #0x43
bne bad
ldr r0, [sp, #16]
cmp r0, #0x77
bne bad
ldr r0, [sp, #44]
cmp r0, #0x77
bne bad
mov r0, #0
mov r1, #0
mov r2, sp
ldr ip, [r4, #4]
blx ip
cmp r0, #0
bne bad
add r0, sp, #48
mov r1, sp
ldr ip, [r4, #8]
blx ip
ldr r0, [sp, #48]
ldr r1, [sp, #52]
eor r0, r0, r1
b done
bad:
mov r0, #0
done:
add sp, sp, #64
pop {r4-r6, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x444444cc', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_clock_snapshot_and_hidden_time_span_output(self):
        r = self.callback_fixture([
            '_ZN2nn4time13ClockSnapshot29CreateWithStandardSystemClockEPS1_',
            '_ZN2nn4time48CalculateStandardUserSystemClockDifferenceByUserERKNS0_13ClockSnapshotES3_',
        ], """push {r4, lr}
sub sp, sp, #0xe0
mov r0, #37
str r0, [sp, #0xd0]
movw r4, #0x820
movt r4, #0x800
mov r0, sp
ldr ip, [r4]
blx ip
mov r1, sp
mov r2, sp
add r0, sp, #0xd8
ldr ip, [r4, #4]
blx ip
ldr r0, [sp, #0xd8]
ldr r1, [sp, #0xdc]
add r0, r0, r1
ldr r1, [sp, #0xd0]
add r0, r0, r1
add sp, sp, #0xe0
pop {r4, pc}""")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x51', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_language_comparison_adapts_both_reference_orders(self):
        for reverse, name in ((False, '_ZN2nn8settingseqERKNS0_8LanguageERKNS0_12LanguageCodeE'),
                              (True, '_ZN2nn8settingseqERKNS0_12LanguageCodeERKNS0_8LanguageE')):
            for lang, expected in ((1, 1), (2, 0)):
                with self.subTest(reverse=reverse, lang=lang):
                    args = 'mov r1, sp\nadd r0, sp, #8' if reverse else 'mov r0, sp\nadd r1, sp, #8'
                    r = self.callback_fixture(name, f'''push {{r4, lr}}
sub sp, sp, #16
mov r0, #{lang}
str r0, [sp]
movw r0, #0x6e65
movt r0, #0x552d
str r0, [sp, #8]
mov r0, #0x53
str r0, [sp, #12]
{args}
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
add sp, sp, #16
pop {{r4, pc}}''')
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertIn(f'returned r0=0x{expected:x}', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_offline_web_event_pointer_and_message_size(self):
        r = self.callback_fixture([
            '_ZN2nn3web17OfflineWebSession5StartEPPNS_2os15SystemEventTypeERKNS0_22ShowOfflineHtmlPageArgE',
            '_ZN2nn3web17OfflineWebSession24TryReceiveContentMessageEPjPcj',
        ], """push {r4, r5, lr}
sub sp, sp, #0x2000
sub sp, sp, #32
mov r0, #0x44
str r0, [sp]
mov r0, #0x55
str r0, [sp, #32]
mov r0, #0x77
str r0, [sp, #8]
mov r0, sp
add r1, sp, #4
add r2, sp, #32
movw r4, #0x1020
movt r4, #0x800
ldr ip, [r4]
blx ip
cmp r0, #0
bne bad
ldr r5, [sp, #4]
ldr r0, [r5]
cmp r0, #0x66
bne bad
mov r0, sp
add r1, sp, #4
add r2, sp, #12
mov r3, #4
ldr ip, [r4, #4]
blx ip
cmp r0, #1
bne bad
ldr r0, [sp, #4]
cmp r0, #3
bne bad
ldr r0, [sp, #8]
cmp r0, #0x77
bne bad
ldr r0, [sp, #12]
movw r1, #0x6261
movt r1, #0x63
cmp r0, r1
bne bad
mov r0, #42
b done
bad:
mov r0, #0
done:
add sp, sp, #32
add sp, sp, #0x2000
pop {r4, r5, pc}""", extended=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored web start event passed', r.stderr)
        self.assertIn('returned r0=0x2a', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_aggregate_language_result_uses_hidden_output_pointer(self):
        r = self.callback_fixture('_ZN2nn2oe18GetDesiredLanguageEv',
            'push {lr}\nsub sp, sp, #16\nmov r0, #37\nstr r0, [sp, #8]\nmov r0, sp\n'
            'movw r3, #0x820\nmovt r3, #0x800\nldr r3, [r3]\nblx r3\n'
            'ldr r0, [sp]\nldr r1, [sp, #4]\nldr r2, [sp, #8]\nadd r0, r0, r1\nadd r0, r0, r2\nadd sp, sp, #16\npop {pc}')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x552d6edd', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_aggregate_result_shifts_explicit_argument_to_r1(self):
        r = self.callback_fixture('_ZN2nn8settings12LanguageCode4MakeENS0_8LanguageE',
            'push {lr}\nsub sp, sp, #16\nmov r0, sp\nmov r1, #7\n'
            'movw r3, #0x820\nmovt r3, #0x800\nldr r3, [r3]\nblx r3\n'
            'ldr r0, [sp]\nldr r1, [sp, #4]\nadd r0, r0, r1\nadd sp, sp, #16\npop {pc}')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1122334b', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_result_service_uses_typed_host_callback(self):
        r = self.callback_fixture('_ZN2nn2sf4hipc31InitializeHipcServiceResolutionEv')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored result service invoked', r.stderr)
        self.assertIn('returned r0=0x1234', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_void_service_uses_typed_host_callback(self):
        r = self.callback_fixture('_ZN2nn2oe10InitializeEv')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored void service invoked', r.stderr)
        self.assertIn('returned r0=0x7', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_size_output_conversion_preserves_adjacent_32_bit_word(self):
        r = self.callback_fixture('_ZN2nn2fs22QueryMountRomCacheSizeEPj', 'push {r4, lr}\nmovw r4, #0x850\nmovt r4, #0x800\nmov r0, #13\nstr r0, [r4, #4]\nmov r0, r4\nmovw r3, #0x820\nmovt r3, #0x800\nldr r3, [r3]\nblx r3\nldr r0, [r4]\nldr r1, [r4, #4]\nadd r0, r0, r1\npop {r4, pc}')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x100d', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_size_conversion_rejects_unrepresentable_native_value(self):
        r = self.callback_fixture('_ZN2nn2fs22QueryMountRomCacheSizeEPj', 'push {lr}\nmovw r0, #0x850\nmovt r0, #0x800\nmovw r3, #0x820\nmovt r3, #0x800\nldr r3, [r3]\nblx r3\npop {pc}', dict(os.environ, ARM32_TEST_LARGE_SIZE='1'))
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('native service size exceeds ARM32', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_applet_id_uses_hidden_aggregate_output_pointer(self):
        r = self.callback_fixture('_ZN2nn6applet23GetAppletResourceUserIdEv', 'push {lr}\nsub sp, sp, #16\nmov r0, sp\nmovw r3, #0x820\nmovt r3, #0x800\nldr r3, [r3]\nblx r3\nldr r0, [sp]\nldr r1, [sp, #4]\nadd r0, r0, r1\nadd sp, sp, #16\npop {pc}')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0xacf13568', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_account_try_open_preserves_inline_uid_and_session(self):
        r = self.callback_fixture(['_ZN2nn7account22TryOpenPreselectedUserEPNS0_10UserHandleE',
                                   '_ZN2nn7account9GetUserIdEPNS0_3UidERKNS0_10UserHandleE',
                                   '_ZN2nn7account9CloseUserERKNS0_10UserHandleE'], '''push {r4, lr}
sub sp, sp, #48
movw r4, #0x820
movt r4, #0x800
mov r0, #0x77
str r0, [sp, #20]
mov r0, sp
ldr ip, [r4]
blx ip
cmp r0, #1
bne bad
ldrb r0, [sp]
cmp r0, #0x88
bne bad
ldrb r0, [sp, #15]
cmp r0, #0x88
bne bad
ldr r0, [sp, #20]
cmp r0, #0x77
bne bad
add r0, sp, #24
mov r1, sp
ldr ip, [r4, #4]
blx ip
ldrb r0, [sp, #39]
cmp r0, #0x88
bne bad
mov r0, sp
ldr ip, [r4, #8]
blx ip
mov r0, sp
ldr ip, [r4, #8]
blx ip
mov r0, #1
b done
bad:
mov r0, #0
done:
add sp, sp, #48
pop {r4, pc}''')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)
        self.assertEqual(r.stderr.count('authored account close passed'), 1)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_get_last_opened_user_writes_only_the_uid(self):
        r = self.callback_fixture('_ZN2nn7account17GetLastOpenedUserEPNS0_3UidE', """push {r4, lr}
sub sp, sp, #24
mov r0, #37
str r0, [sp, #16]
mov r0, sp
movw r4, #0x820
movt r4, #0x800
ldr ip, [r4]
blx ip
cmp r0, #0
bne 1f
ldrb r0, [sp]
ldrb r1, [sp, #15]
add r0, r0, r1
ldr r1, [sp, #16]
add r0, r0, r1
1: add sp, sp, #24
pop {r4, pc}""")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x135', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_filesystem_priority_and_access_log_mask(self):
        r = self.callback_fixture('_ZN2nn2fs26SetPriorityOnCurrentThreadENS0_8PriorityE')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored filesystem priority passed', r.stderr)
        r = self.callback_fixture('_ZN2nn2fs6detail18IsEnabledAccessLogEj')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x0', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_directory_handles_and_wide_counts_preserve_entry_layout(self):
        def data(image):
            image[0x1100:0x110a] = b'rom:/test\0'
        names = [
            '_ZN2nn2fs13OpenDirectoryEPNS0_15DirectoryHandleEPKci',
            '_ZN2nn2fs22GetDirectoryEntryCountEPxNS0_15DirectoryHandleE',
            '_ZN2nn2fs13ReadDirectoryEPxPNS0_14DirectoryEntryENS0_15DirectoryHandleEx',
            '_ZN2nn2fs14CloseDirectoryENS0_15DirectoryHandleE',
        ]
        r = self.callback_fixture(names, '''push {r4-r8, lr}
sub sp, sp, #0x650
movw r4, #0x1020
movt r4, #0x800
mov r8, #0x55
str r8, [sp, #4]
mov r0, sp
movw r1, #0x1100
movt r1, #0x800
mov r2, #3
ldr ip, [r4]
blx ip
cmp r0, #0
bne bad
ldr r5, [sp]
ldr r0, [sp, #4]
cmp r0, r8
bne bad
add r0, sp, #8
mov r1, r5
ldr ip, [r4, #4]
blx ip
cmp r0, #0
bne bad
ldrd r6, r7, [sp, #8]
cmp r6, #2
cmpeq r7, #0
bne bad
add r6, sp, #16
str r8, [r6, #0x620]
add r0, sp, #8
mov r1, r6
mov r2, r5
mov r3, #0xff
sub sp, sp, #8
mov r7, #2
str r7, [sp]
mov r7, #0
str r7, [sp, #4]
ldr ip, [r4, #8]
blx ip
add sp, sp, #8
cmp r0, #0
bne bad
ldrd r0, r1, [sp, #8]
cmp r0, #2
cmpeq r1, #0
bne bad
ldrb r0, [r6]
cmp r0, #102
bne bad
ldrb r0, [r6, #0x304]
cmp r0, #1
bne bad
ldr r0, [r6, #0x308]
movw r1, #0x6789
movt r1, #0x2345
cmp r0, r1
bne bad
ldr r0, [r6, #0x30c]
cmp r0, #1
bne bad
ldrb r0, [r6, #0x310]
cmp r0, #115
bne bad
ldr r0, [r6, #0x620]
cmp r0, r8
bne bad
mov r0, r5
ldr ip, [r4, #12]
blx ip
mov r0, #42
b done
bad:
mov r0, #0
done:
add sp, sp, #0x650
pop {r4-r8, pc}''', mutate=data, extended=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x2a', r.stderr)
        self.assertIn('authored directory closed', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_save_data_application_id_alignment_and_uid(self):
        def data(image):
            image[0x900:0x905] = b'save\0'
            image[0x920] = 0x42
            image[0x92f] = 0x77
        for name, args in (
            ('_ZN2nn2fs14EnsureSaveDataERKNS_7account3UidE', 'mov r0, r4'),
            ('_ZN2nn2fs18IsSaveDataExistingERKNS_7account3UidE', 'mov r0, r4'),
            ('_ZN2nn2fs18IsSaveDataExistingENS_13ApplicationIdERKNS_7account3UidE', 'movw r0, #0xdef0\nmovt r0, #0x9abc\nmovw r1, #0x5678\nmovt r1, #0x1234\nmov r2, r4'),
            ('_ZN2nn2fs21MountSaveDataReadOnlyEPKcNS_13ApplicationIdERKNS_7account3UidE', 'sub sp, sp, #8\nstr r4, [sp]\nsub r0, r4, #0x20\nmov r1, #0x55\nmovw r2, #0xdef0\nmovt r2, #0x9abc\nmovw r3, #0x5678\nmovt r3, #0x1234')):
            with self.subTest(name=name):
                cleanup = 'add sp, sp, #8' if 'MountSaveDataReadOnly' in name else ''
                r = self.callback_fixture(name, f'''push {{r4, lr}}
movw r4, #0x920
movt r4, #0x800
{args}
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
{cleanup}
pop {{r4, pc}}''', mutate=data)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('returned r0=0x42', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_legacy_and_current_cpu_boost_use_native_policy(self):
        for name in ('_ZN2nn6applet15SetCpuBoostModeEi', '_ZN2nn2oe15SetCpuBoostModeENS0_12CpuBoostModeE'):
            with self.subTest(name=name):
                r = self.callback_fixture(name, 'push {lr}\nmov r0, #1\nmovw r3, #0x820\nmovt r3, #0x800\nldr r3, [r3]\nblx r3\npop {pc}')
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn('authored CPU boost invoked', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_disable_recording_uses_the_native_policy(self):
        r = self.callback_fixture('_ZN2nn2oe16DisableRecordingEv')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored recording policy invoked', r.stderr)
        self.assertIn('returned r0=0x7', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_launch_parameter_writes_only_the_arm32_size_on_success(self):
        assembly = """push {r4, lr}
sub sp, sp, #8
mov r4, #99
str r4, [sp]
str r4, [sp, #4]
mov r0, sp
add r1, sp, #4
mov r2, #4
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
ldr r1, [sp]
ldr r2, [sp, #4]
mov r4, #0
cmp r0, #1
bne empty
cmp r1, #16
bne done
movw r3, #0x6574
movt r3, #0x7473
cmp r2, r3
moveq r4, #1
b done
empty:
cmp r0, #0
bne done
cmp r1, #99
cmpeq r2, #99
moveq r4, #2
done:
mov r0, r4
add sp, sp, #8
pop {r4, pc}"""
        name = '_ZN2nn2oe21TryPopLaunchParameterEPjPvj'
        r = self.callback_fixture(name, assembly)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)
        r = self.callback_fixture(name, assembly, env=dict(os.environ, ARM32_TEST_NO_LAUNCH_PARAM='1'))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x2', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_oe_execute_program_passes_guest_index_bytes_and_32_bit_size(self):
        def data(image):
            image[0x900:0x908] = b'GALAXY\x00\x42'
        r = self.callback_fixture('_ZN2nn2oe14ExecuteProgramEiPKvj', '''push {lr}
mov r0, #7
rsb r0, r0, #0
movw r1, #0x900
movt r1, #0x800
mov r2, #8
movw ip, #0x820
movt ip, #0x800
ldr ip, [ip]
blx ip
pop {pc}''', mutate=data)
        # The authored native callback intentionally returns; a real program
        # handoff never resumes its guest caller.
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored ExecuteProgram index=-7 bytes=8 passed', r.stderr)
        self.assertIn('ARM32 ExecuteProgram returned unexpectedly', r.stderr)
        self.assertNotIn('guest ABI mismatch', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_popped_open_users_keep_guest_stride_and_session_token(self):
        r = self.callback_fixture(('_ZN2nn7account12PopOpenUsersEPiPNS0_10UserHandleEi',
                                   '_ZN2nn7account9CloseUserERKNS0_10UserHandleE'), """push {r4, lr}
sub sp, sp, #56
mov r0, sp
add r1, sp, #8
mov r2, #2
movw r4, #0x820
movt r4, #0x800
ldr ip, [r4]
blx ip
ldr r0, [sp]
cmp r0, #2
bne bad
ldrb r0, [sp, #32]
cmp r0, #0x99
bne bad
add r0, sp, #8
ldr ip, [r4, #4]
blx ip
mov r0, #1
b done
bad:
mov r0, #0
done:
add sp, sp, #56
pop {r4, pc}""")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored account close passed', r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_account_nickname_passes_uid_and_terminates_output(self):
        r = self.callback_fixture('_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE', """push {lr}
sub sp, sp, #60
mov r0, sp
add r1, sp, #40
mov r2, #0x77
strb r2, [r1, #15]
strb r2, [r0, #32]
movw r3, #0x820
movt r3, #0x800
ldr r3, [r3]
blx r3
cmp r0, #0
ldrbeq r1, [sp, #31]
cmpeq r1, #0x50
ldrbeq r1, [sp, #32]
cmpeq r1, #0
moveq r0, #1
movne r0, #0
add sp, sp, #60
pop {pc}""")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('returned r0=0x1', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_inactivity_extension_uses_the_native_policy(self):
        r = self.callback_fixture('_ZN2nn2oe38SetUserInactivityDetectionTimeExtendedEb', """push {r4, lr}
movw r4, #0x820
movt r4, #0x800
mov r0, #1
ldr ip, [r4]
blx ip
mov r0, #0
ldr ip, [r4]
blx ip
pop {r4, pc}""")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored inactivity extension 1\n', r.stderr)
        self.assertIn('authored inactivity extension 0\n', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_two_scalar_service_arguments(self):
        r = self.callback_fixture('_ZN2nn2oe27SetPerformanceConfigurationENS0_15PerformanceModeEi', 'push {lr}\nmov r0, #7\nmov r1, #9\nmovw r3, #0x820\nmovt r3, #0x800\nldr r3, [r3]\nblx r3\npop {pc}')
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn('authored scalar args 7/9', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_invalid_output_pointer_stops_before_host_service(self):
        r = self.callback_fixture('_ZN2nn2fs22QueryMountRomCacheSizeEPj')
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('invalid ARM32 host-adapter buffer', r.stderr)
        self.assertNotIn('authored size service invoked', r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_deferred_host_pointer_respects_direct_page_permission_changes(self):
        for direct in ('0', '1'):
            for revoke in (False, True):
                with self.subTest(direct=direct, revoke=revoke):
                    tail = ('mov r1, r4\nmov r2, #0x1000\nmov r3, #1\nsvc #0x15\n'
                            if revoke else '')
                    r = self.callback_fixture('_ZN2nn2fs22QueryMountRomCacheSizeEPj', '''push {r4, r5, r6, lr}
mov r1, #0x200000
svc #1
mov r4, r1
movw r5, #0x820
movt r5, #0x800
ldr r5, [r5]
mov r0, r4
blx r5
ldr r6, [r4]
''' + tail + '''mov r0, r4
blx r5
ldr r0, [r4]
add r0, r0, r6
pop {r4, r5, r6, pc}''', env=dict(os.environ, DM_ARM32_DIRECT_MEMORY=direct))
                    if revoke:
                        self.assertNotEqual(r.returncode, 0, r.stderr)
                        self.assertIn('transfer-memory owner permission denied', r.stderr)
                        self.assertEqual(r.stderr.count('authored size service invoked'), 1, r.stderr)
                    else:
                        self.assertEqual(r.returncode, 0, r.stderr)
                        self.assertIn('returned r0=0x2000', r.stderr)
                        self.assertEqual(r.stderr.count('authored size service invoked'), 2, r.stderr)

    @unittest.skipUnless(CALLBACK_HOST, 'authored callback host required')
    def test_host_adapter_cannot_write_read_only_guest_code(self):
        r = self.callback_fixture('_ZN2nn2fs22QueryMountRomCacheSizeEPj', 'push {lr}\nmov r0, #0x8000000\nmovw r3, #0x820\nmovt r3, #0x800\nldr r3, [r3]\nblx r3\npop {pc}')
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn('host-adapter write to read-only module', r.stderr)
        self.assertNotIn('authored size service invoked', r.stderr)

    def test_truncated_cache_fails_validation(self):
        self.fixture('mov r0, #1\nbx lr')
        p = self.root / 'fixture.a32obj'
        p.write_bytes(p.read_bytes()[:-1])
        r = subprocess.run([RUNTIME, str(self.root), '--validate'], capture_output=True, text=True, timeout=30)
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertRegex(r.stderr, 'truncated|hash mismatch')


if __name__ == '__main__': unittest.main()
