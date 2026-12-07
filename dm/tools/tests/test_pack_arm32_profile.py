"""Registered ARM32 build matching and runtime defaults, without game data."""
import importlib
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'scripts'))
pack = importlib.import_module('pack_arm32_app')


def args(**overrides):
    return SimpleNamespace(**dict(dict(direct_memory=None, core_executor=None,
                                      cached_cpu_maps=None, core_handoff=None), **overrides))


def env(profile, options=None):
    return dict(line.split('=', 1) for line in
                pack.runtime_env(profile, options or args()).decode().splitlines())


class RegisteredRuntime(unittest.TestCase):
    def setUp(self):
        self.pikmin = REPO / 'dm/games/0100F4C009322000'
        self.game = pack.game.Game(self.pikmin)
        build = self.game.builds()['v327680']
        self.modules = {k: v for k, v in build.items() if k != 'display'}

    def test_registered_pikmin_defaults(self):
        profile = pack.matching_profile(self.pikmin, '1.2.0', self.modules)
        self.assertIsNotNone(profile)
        self.assertEqual(env(profile), {
            'DM_ARM32': '1', 'DM_ARM32_DIRECT_MEMORY': '1',
            'DM_ARM32_TARGETED_SCHEDULER': '1', 'DM_ARM32_CORE_SEMAPHORE': '1',
            'DM_ARM32_CORE_EXECUTOR': '1', 'DM_ARM32_CACHED_CPU_MAPS': '1',
            'DM_ARM32_INLINE_RECORD': '1', 'DM_LOCAL_QUEUE_BATCH': '32',
            'DM_LOCAL_QUEUE_BATCH_US': '250', 'DM_NVN_BARRIER': 'full',
            'DM_ARM32_INLINE_LIFECYCLE': '1', 'DM_ARM32_OBJECT_MUTEX': '1',
            'DM_NVN_SUB_STREAM_READY': '1', 'DM_NVN_SUB_WALL_ONLY': '1',
            'DM_NVN_SUB_STREAM': '1', 'DM_PSO_PREPARE': '0',
        })

    def test_unknown_or_partial_build_does_not_inherit_settings(self):
        for version, modules in [
            ('1.2.1', self.modules),
            ('1.2.0', dict(self.modules, sdk='0' * 32)),
            ('1.2.0', {k: v for k, v in self.modules.items() if k != 'subsdk0'}),
            ('1.2.0', dict(self.modules, subsdk1='0' * 32)),
        ]:
            with self.subTest(version=version, modules=modules):
                profile = pack.matching_profile(self.pikmin, version, modules)
                self.assertIsNone(profile)
                self.assertEqual(env(profile), env(None))

    def test_explicit_cpu_options_override_defaults(self):
        profile = pack.matching_profile(self.pikmin, '1.2.0', self.modules)
        actual = env(profile, args(direct_memory=False, core_executor=False,
                                   cached_cpu_maps=False, core_handoff='broadcast'))
        for key in ('DM_ARM32_DIRECT_MEMORY', 'DM_ARM32_TARGETED_SCHEDULER',
                    'DM_ARM32_CORE_SEMAPHORE', 'DM_ARM32_CORE_EXECUTOR',
                    'DM_ARM32_CACHED_CPU_MAPS'):
            self.assertEqual(actual[key], '0')

    def test_registered_mario_defaults_match_the_tested_mac_build(self):
        path = REPO / 'dm/games/0100EA80032EA000'
        build = pack.game.Game(path).builds()['v131072']
        profile = pack.matching_profile(path, build['display'],
                                       {k: v for k, v in build.items() if k != 'display'})
        self.assertIsNotNone(profile)
        self.assertEqual(env(profile), {
            'DM_ARM32': '1', 'DM_ARM32_DIRECT_MEMORY': '1',
            'DM_ARM32_TARGETED_SCHEDULER': '1', 'DM_ARM32_CORE_SEMAPHORE': '1',
            'DM_ARM32_CORE_EXECUTOR': '1', 'DM_ARM32_CACHED_CPU_MAPS': '1',
        })
        self.assertEqual(env(profile, args(core_handoff='semaphore', core_executor=True,
                                           cached_cpu_maps=True)),
                         env(None, args(core_handoff='semaphore', core_executor=True,
                                        cached_cpu_maps=True)))

    def test_invalid_settings_rejected(self):
        for row in ('DM_ARM32=0', 'DYLD_INSERT_LIBRARIES=foo', 'DM_LOCAL_QUEUE_BATCH=33',
                    'DM_LOCAL_QUEUE_BATCH_US=-1', 'DM_NVN_BARRIER=relaxed',
                    'DM_ARM32_OBJECT_MUTEX=maybe',
                    'DM_ARM32_OBJECT_MUTEX=1 DM_ARM32_OBJECT_MUTEX=0'):
            with self.subTest(row=row), tempfile.TemporaryDirectory() as directory:
                path = Path(directory)
                (path / 'game.tsv').write_text('arm32_env\t' + row + '\n')
                with self.assertRaises(ValueError):
                    env(pack.game.Game(path))
