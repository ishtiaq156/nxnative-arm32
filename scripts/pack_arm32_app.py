#!/usr/bin/env python3
"""Pack the ARM32 host, original module images and verified offline cache.
This consumes an existing compile-stage cache; it never recompiles the game's code.
Game and version support is documented in the project README.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

REPO = Path(__file__).resolve().parents[1]
SOURCE = REPO / 'dm/tools/arm32'
sys.path[:0] = [str(REPO / 'dm/tools'), str(SOURCE), str(REPO / 'dm/games'), str(REPO / 'scripts')]
import nso
import nacp
import game
import shader_lib
from prepare import digest, validate_object, write_changed


def run(cmd, log, env=None):
    with Path(log).open('w') as f:
        r = subprocess.run([str(p) for p in cmd], stdout=f, stderr=subprocess.STDOUT, env=env)
    if r.returncode:
        raise RuntimeError(f'command failed ({r.returncode}); see {log}')


def runtime_dependencies(deps):
    from build_arm32 import dependencies
    dependencies(deps, runtime=True)


def inputs(compile_work, stage, exefs=None):
    exefs = exefs if exefs is not None else compile_work/'extract/ExeFS'
    report = json.loads((compile_work/'compilation.json').read_text())
    if report['dependency_patch'] not in {digest(SOURCE/'dynarmic-arm32.patch'), digest(SOURCE/'dynarmic-combined-runtime.patch')}:
        raise ValueError('offline cache was produced with an unrecognized generator patch')
    if report['state_layout'] != {'state_size': 368, 'tpidrurw_offset': 356, 'tpidruro_offset': 360,
                                  'exception_target': 33, 'counter_target': 37, 'link_target_count': 40}:
        raise ValueError('offline cache uses a different CPU ABI')
    stage.mkdir(parents=True, exist_ok=True)
    rows = []
    for name, meta in report['modules'].items():
        if not re.fullmatch('[a-z0-9_]+', name):
            raise ValueError('invalid module name')
        src = exefs/name
        if digest(src) != meta['source_sha256']:
            raise ValueError(f'cached source module changed: {name}')
        module = nso.read(src)
        image, obj = compile_work/(name+'.image'), compile_work/(name+'.a32obj')
        image_hash = hashlib.sha256(module.image).hexdigest()
        if digest(image) != image_hash or digest(obj) != meta['sha256']:
            raise ValueError(f'offline module/cache changed: {name}')
        validate_object(obj, 40)
        for p in (image, obj):
            target = stage/p.name
            if target.exists() and digest(target) == digest(p):
                continue
            partial = target.with_suffix(target.suffix + '.partial')
            partial.unlink(missing_ok=True)
            subprocess.run(['/bin/cp', '-c', str(p), str(partial)], check=True)
            partial.replace(target)
        rows.append(f'{name}\t{meta["guest_base"]}\t{module.text_end}\t{module.segments[2][0]}\t{module.bss}\t{image_hash}\t{meta["sha256"]}\t{meta["blocks"]}\n')
    write_changed(stage/'modules.tsv', ''.join(rows).encode())
    shutil.copy2(exefs/'main.npdm', stage/'main.npdm')
    provenance = {'offline_compiler': report['compiler'], 'generator_patch': report['dependency_patch'],
                  'runtime_patch': digest(SOURCE/'dynarmic-combined-runtime.patch'), 'modules': report['modules'],
                  'architecture': 'arm32'}
    write_changed(stage/'runtime-provenance.json', json.dumps(provenance, sort_keys=True, indent=2).encode())
    return report


def runtime_env(registered, args=None):
    """Only an exact registered build may supply tested runtime defaults."""
    env = dict(DM_ARM32='1', DM_ARM32_DIRECT_MEMORY='1',
               DM_ARM32_TARGETED_SCHEDULER='0', DM_ARM32_CORE_SEMAPHORE='0',
               DM_ARM32_CORE_EXECUTOR='0', DM_ARM32_CACHED_CPU_MAPS='0')
    boolean = set(env) - {'DM_ARM32'} | {
        'DM_ARM32_INLINE_RECORD', 'DM_ARM32_INLINE_LIFECYCLE',
        'DM_ARM32_OBJECT_MUTEX', 'DM_NVN_SUB_STREAM_READY',
        'DM_NVN_SUB_WALL_ONLY', 'DM_NVN_SUB_STREAM', 'DM_PSO_PREPARE'}
    seen = set()
    if registered is not None:
        for token in registered.words('arm32_env', ''):
            key, sep, value = token.partition('=')
            valid = (key in boolean and value in ('0', '1')
                     or key == 'DM_LOCAL_QUEUE_BATCH' and value.isascii() and value.isdecimal() and 1 <= int(value) <= 32
                     or key == 'DM_LOCAL_QUEUE_BATCH_US' and value.isascii() and value.isdecimal() and 0 <= int(value) <= 1000
                     or key == 'DM_NVN_BARRIER' and value == 'full')
            if not sep or not valid or key in seen:
                raise ValueError(f'invalid or duplicate ARM32 profile runtime setting: {token}')
            seen.add(key)
            env[key] = value
    if args is not None:
        for key, value in (('DM_ARM32_DIRECT_MEMORY', args.direct_memory),
                       ('DM_ARM32_CORE_EXECUTOR', args.core_executor),
                       ('DM_ARM32_CACHED_CPU_MAPS', args.cached_cpu_maps)):
            if value is not None:
                env[key] = str(int(value))
        if args.core_handoff is not None:
            env['DM_ARM32_TARGETED_SCHEDULER'] = env['DM_ARM32_CORE_SEMAPHORE'] = str(int(args.core_handoff == 'semaphore'))
    return ''.join(f'{key}={value}\n' for key, value in env.items()).encode()


def matching_profile(registered, display_version, version_modules):
    if (registered/'game.tsv').is_file():
        profile = game.Game(registered)
        if {'display': display_version, **version_modules} in profile.builds().values():
            return profile
    return None


def build_runtime(deps, work, run_step, jobs):
    runtime_dependencies(deps)
    runtime_build = work/'runtime-build'
    run_step(['cmake', '-S', SOURCE, '-B', runtime_build, '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_OSX_DEPLOYMENT_TARGET=26.6',
              '-DCMAKE_POLICY_VERSION_MINIMUM=3.5', '-DDYNARMIC_SOURCE_DIR='+str(deps/'dynarmic'),
              '-DFMT_SOURCE_DIR='+str(deps/'fmt'), '-DBOOST_ROOT='+str(deps/'boost_1_84_0'), '-DBoost_NO_SYSTEM_PATHS=ON'], 'runtime-configure.log')
    run_step(['cmake', '--build', runtime_build, '--target', 'nx_arm32_runtime', '-j', str(jobs)], 'runtime-build.log')
    return runtime_build


def main():
    from build_ipa_from_nsp import EMPTY_TABLES
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--compile-work', type=Path, required=True)
    ap.add_argument('--deps-dir', type=Path, required=True)
    ap.add_argument('--work-dir', type=Path, required=True)
    ap.add_argument('--romfs', type=Path, required=True)
    ap.add_argument('--msl', type=Path, help='reuse a completed Mac shader directory b-<chain>')
    destination = ap.add_mutually_exclusive_group(required=True)
    destination.add_argument('--out', type=Path)
    destination.add_argument('--prepare-profile', action='store_true',
                             help='write the profile needed to build matching shaders, then stop')
    ap.add_argument('--title-id', required=True)
    ap.add_argument('--prewarm-upload-url', help='override the default contribution inbox URL (empty disables uploads)')
    ap.add_argument('--direct-memory', action=argparse.BooleanOptionalAction, default=None,
                    help='use checked direct-memory trampolines with the original CPU cache')
    ap.add_argument('--core-handoff', choices=('broadcast', 'semaphore'), default=None,
                    help='choose the ARM32 virtual-CPU FIFO handoff; preserves the instruction quantum')
    ap.add_argument('--core-executor', action=argparse.BooleanOptionalAction, default=None,
                    help='use cooperative software CPU-context dispatch; native services retain their submitting threads')
    ap.add_argument('--cached-cpu-maps', action=argparse.BooleanOptionalAction, default=None,
                    help='reuse validated CPU-map conversions with mapping/object lifetime invalidation')
    a = ap.parse_args()
    if not re.fullmatch('[0-9A-Fa-f]{16}', a.title_id):
        raise ValueError('invalid title ID')
    work, deps, cached = a.work_dir.resolve(), a.deps_dir.resolve(), a.compile_work.resolve()
    work.mkdir(parents=True, exist_ok=True)
    report = json.loads((cached/'compilation.json').read_text())
    name = nacp.name(cached/'extract/control.nacp').replace('\n', ' ').replace('\t', ' ').strip()
    npdm = (cached/'extract/ExeFS/main.npdm').read_bytes()
    if npdm[:4] != b'META' or npdm[12]&15 != 4:
        raise ValueError('unsupported ARM32 address-space type')
    sysres = int.from_bytes(npdm[0x14:0x18], 'little')
    aci = npdm.find(b'ACI0')
    if aci < 0 or int.from_bytes(npdm[aci+0x10:aci+0x18], 'little') != int(a.title_id, 16):
        raise ValueError('title ID does not match the NPDM program')
    control = (cached/'extract/control.nacp').read_bytes()
    display_version = control[0x3060:0x3070].split(b'\0')[0].decode('ascii')

    profile = work/'profile'/a.title_id.upper()
    profile.mkdir(parents=True, exist_ok=True)
    build = report['modules']
    version_modules = {module: meta['build_id'] for module, meta in build.items()}
    registered = REPO/'dm/games'/a.title_id.upper()
    selected = matching_profile(registered, display_version, version_modules)
    env_bytes = runtime_env(selected, a)
    if selected is not None:
        text = (registered/'game.tsv').read_text(encoding='utf-8')
        profile_source = 'registered'
    else:
        text = f'''# ARM32 runtime profile.
name\t{name}
title_id\t{a.title_id.upper()}
program_id\t{a.title_id.upper()}
modules\t{' '.join(build)}
romfs_marker\t
shader_groups\t
shader_note\tLocal ARM32 build
mem_reserve\t0x100000000
mem_alias\t0
mem_stack\t0x800000
app_pool\t0xc0000000
mem_used\t0x2000000
sys_resource\t{sysres}
build\tlocal\t{display_version}\t{chr(9).join(f'{module}={ident}' for module, ident in version_modules.items())}
'''
        profile_source = 'generated'
    write_changed(profile/'game.tsv', text.encode())
    env_file = work/'arm32-env.txt'
    write_changed(env_file, env_bytes)
    print(f'Using {profile_source} ARM32 profile: {profile}', flush=True)
    for table, content in EMPTY_TABLES.items():
        if not (profile/table).exists(): (profile/table).write_text(content)
    if a.prepare_profile:
        print(f'Shader profile prepared: {profile}', flush=True)
        return
    print('Validating and reusing compiled ARM32 modules', flush=True)
    stage = work/'module-stage'
    inputs(cached, stage)
    print('Building ARM32 execution bridge; offline code cache preserved', flush=True)
    runtime_build = build_runtime(deps, work, lambda cmd, log: run(cmd, work/log), 6)
    env = dict(os.environ, DM_GAMES_DIR=str(profile.parent), DM_GAMES_FIRST='1')
    env['PATH'] = str(Path(sys.executable).parent)+os.pathsep+env.get('PATH', '')
    g = game.Game(profile)
    shader_dir = a.msl.resolve() if a.msl else work/'empty-shaders'
    if a.msl:
        sys.path.insert(0, str(REPO/'dm/gfx/tools'))
        import dmsh_chain
        chain = re.search(r'#define DMSH_CHAIN "([0-9a-f]+)"', (REPO/'dm/gfx/nvn/dmsh_chain.h').read_text())
        if chain is None or shader_lib.name_of(shader_dir) != 'b-'+chain.group(1) or not shader_lib.has_app_library(shader_dir):
            raise ValueError('cached shaders are missing or use a different translation chain')
        stamp = shader_lib.read_stamp(shader_dir)
        if stamp.get('game') != a.title_id.upper() or stamp.get('inputs') != dmsh_chain.inputs(g):
            raise ValueError('cached shader stamp does not match this game profile')
    else:
        shader_dir.mkdir(exist_ok=True)
    print('Linking the latest NXNative Mac host with the ARM32 bridge', flush=True)
    host_dir = REPO/'dm/host'
    with (work/'mac_host_build.log').open('w') as log:
        subprocess.run(['/usr/bin/make', '-s', '-C', str(host_dir), f'GAME={a.title_id.upper()}',
                        f'ARM32_LIB_DIR={runtime_build}', f'PYTHON={sys.executable}', 'arm32_host'],
                       env=env, check=True, stdout=log, stderr=subprocess.STDOUT)
    host = host_dir/'gen'/a.title_id.upper()/'dmhost-arm32'
    print('Validating relocation of the cached blocks without executing the game', flush=True)
    run([host, stage], work/'validate-engine.log', dict(env, DM_ARM32='1', DM_ARM32_VALIDATE_ONLY='1'))
    font = work/'font'; font.mkdir(exist_ok=True)
    control_nacp = cached/'extract/control.nacp'
    settings = work/'launcher.json'
    run([sys.executable, REPO/'dm/games/settings.py', a.title_id.upper(), stage, control_nacp, settings],
        work/'mac_settings.log', dict(env, GFXAPI='nvn', SETTINGS_PLATFORM='mac', DM_LANG='en-US'))
    cmd = [sys.executable, REPO/'dm/mac/pack_app.py', a.out, '--arm32', '--host', host,
           '--patched', stage, '--romfs', a.romfs.resolve(), '--msl', shader_dir, '--msl-name', shader_lib.name_of(shader_dir) if a.msl else 'arm32',
           '--tables', profile, '--font', font, '--env-file', env_file,
           '--settings', settings, '--control-nacp', control_nacp,
           '--title-id', a.title_id, '--name', name, '--version', display_version,
           '--bundle-id', 'org.nxnative.arm32.'+a.title_id.lower(), '--icon', cached/'extract/icon.jpg']
    if a.prewarm_upload_url is not None:
        cmd += ['--prewarm-upload-url', a.prewarm_upload_url]
    print('Packing the Mac app with the NXNative settings launcher', flush=True)
    run(cmd, work/'pack-app.log', env)
    print(f'App created: {a.out}\nCompiled blocks reused: {sum(m["blocks"] for m in build.values())}', flush=True)


if __name__ == '__main__':
    try:
        main()
    except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as exc:
        sys.exit(f'[RED] {exc}')
