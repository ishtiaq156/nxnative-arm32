#!/usr/bin/env python3
"""Compile ARM32 Switch code into relocatable objects for the Mac packer.
Inputs are a user's base/update NSP and keys, or the already extracted ExeFS.
All proprietary inputs/outputs stay under the external work directory. No guest code is run.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

REPO = Path(__file__).resolve().parents[1]
SOURCE = REPO / 'dm/tools/arm32'
sys.path[:0] = [str(REPO / 'dm/tools'), str(SOURCE)]
import nso
from prepare import cache_key, digest, module_inputs, validate_object, write_changed


def run(cmd, log):
    log = Path(log)
    with log.open('w') as f:
        p = subprocess.run([str(c) for c in cmd], stdout=f, stderr=subprocess.STDOUT)
    if p.returncode:
        raise RuntimeError(f'command failed ({p.returncode}); see {log}')


def dependencies(root, runtime=False):
    pins = json.loads((SOURCE / 'dependencies.json').read_text())
    for name in ('dynarmic', 'fmt'):
        path = root / name
        if not (path / '.git').exists():
            raise ValueError(f'missing pinned {name} source at {path}; see dm/tools/arm32/README.md')
        head = subprocess.check_output(['git', '-C', str(path), 'rev-parse', 'HEAD'], text=True).strip()
        if head != pins[name]['commit']:
            raise ValueError(f'{name} source is not the pinned revision')
    generator = SOURCE / 'dynarmic-arm32.patch'
    combined = SOURCE / 'dynarmic-combined-runtime.patch'
    actual_patch = subprocess.check_output(['git', '-C', str(root/'dynarmic'), 'diff', 'HEAD', '--binary'], text=True)
    approved = (generator.read_text(), combined.read_text())
    if actual_patch and actual_patch not in approved:
        raise ValueError('Dynarmic has tracked changes beyond the reviewed ARM32 patches')
    patch = None
    if not actual_patch:
        patch = combined if runtime else generator
    elif runtime and actual_patch == approved[0]:
        patch = SOURCE/'dynarmic-runtime.patch'
    if patch:
        cmd = ['git', '-C', str(root/'dynarmic'), 'apply']
        subprocess.run([*cmd, '--check', str(patch)], check=True, capture_output=True)
        subprocess.run([*cmd, str(patch)], check=True)
    expected = combined.read_text() if runtime else None
    actual_patch = subprocess.check_output(['git', '-C', str(root/'dynarmic'), 'diff', 'HEAD', '--binary'], text=True)
    if expected and actual_patch != expected:
        raise ValueError('runtime dependency does not match the reviewed combined patch')
    if subprocess.run(['git', '-C', str(root / 'fmt'), 'diff', '--quiet', 'HEAD']).returncode:
        raise ValueError('fmt has unreviewed tracked source changes')
    boost = root / 'boost_1_84_0'
    if not (boost / 'boost/version.hpp').is_file():
        raise ValueError(f'missing Boost 1.84.0 headers at {boost}')
    return pins, boost


def extraction(args, work):
    if args.exefs:
        return args.exefs.resolve()
    if not args.base or not args.keys:
        raise ValueError('provide --exefs, or --base and --keys (and optionally --update)')
    # The source NSPs are read-only; the extractor retains all integrity checks.
    stamp = {'base': digest(args.base), 'update': digest(args.update) if args.update else None,
             'extractor': digest(REPO / 'dm/tools/nx_extract/Program.cs'),
             'project': digest(REPO / 'dm/tools/nx_extract/nx_extract.csproj')}
    target, cache = work / 'extract', work / 'extraction.json'
    if cache.exists() and json.loads(cache.read_text()) == stamp and (target / 'ExeFS/main.npdm').exists():
        print('Extraction reused', flush=True)
        return target / 'ExeFS'
    tool = work / 'nx_extract'
    run(['dotnet', 'build', REPO / 'dm/tools/nx_extract', '-c', 'Release', '-o', tool, '-v', 'quiet'], work / 'extractor-build.log')
    run(['dotnet', tool / 'nx_extract.dll', args.keys.resolve(), args.base.resolve(), args.update.resolve() if args.update else '-', target, '--manifest'], work / 'extract.log')
    cache.write_text(json.dumps(stamp, indent=2))
    return target / 'ExeFS'


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    inputs = ap.add_mutually_exclusive_group(required=True)
    inputs.add_argument('--exefs', type=Path)
    inputs.add_argument('--base', type=Path)
    ap.add_argument('--update', type=Path)
    ap.add_argument('-k', '--keys', type=Path)
    ap.add_argument('--work-dir', required=True, type=Path)
    ap.add_argument('--deps-dir', required=True, type=Path)
    ap.add_argument('--jobs', type=int, default=6)
    args = ap.parse_args()
    work, deps = args.work_dir.resolve(), args.deps_dir.resolve()
    if work == Path.home() or work.is_relative_to(REPO):
        raise ValueError('work directory must be outside the repository and inside the game folder')
    work.mkdir(parents=True, exist_ok=True)
    print('Compiling ARM32 modules into relocatable CPU blocks', flush=True)
    pins, boost = dependencies(deps)
    exefs = extraction(args, work)
    npdm = (exefs / 'main.npdm').read_bytes()
    if len(npdm) < 16 or npdm[:4] != b'META' or npdm[12] & 1:
        raise ValueError('input is not a verified ARM32 ExeFS')
    build = work / 'build'
    run(['cmake', '-S', SOURCE, '-B', build, '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_POLICY_VERSION_MINIMUM=3.5',
         '-DDYNARMIC_SOURCE_DIR=' + str(deps / 'dynarmic'), '-DFMT_SOURCE_DIR=' + str(deps / 'fmt'),
         '-DBOOST_ROOT=' + str(boost), '-DBoost_NO_SYSTEM_PATHS=ON'], work / 'configure.log')
    run(['cmake', '--build', build, '--target', 'nx_arm32_compile', '-j', str(args.jobs)], work / 'build.log')
    compiler = build / 'nx_arm32_compile'
    layout = json.loads(subprocess.check_output([str(compiler), '--layout'], text=True))
    modules = sorted((p for p in exefs.iterdir() if p.name != 'rtld' and p.is_file() and p.read_bytes()[:4] == b'NSO0'), key=lambda p: (p.name != 'main', p.name))
    report = {'stage': 'arm32-compile', 'guest_executed': False, 'playable_app_created': False,
              'dependencies': pins, 'dependency_patch': hashlib.sha256(subprocess.check_output(['git', '-C', str(deps/'dynarmic'), 'diff', 'HEAD', '--binary'])).hexdigest(),
              'compiler': digest(compiler), 'state_layout': layout, 'modules': {}}
    # Keep the three established cache bases where they fit. Further
    # modules share the remaining code region below Runtime's application heap.
    end = 0
    for index, src in enumerate(modules):
        module = nso.read(src)
        preferred = 0x08000000 + min(index, 2) * 0x10000000
        base = max(preferred, (end + 0xfff) & ~0xfff)
        end = base + len(module.image) + module.bss
        if end > 0x30000000:   # HeapBase in dm/tools/arm32/runtime.cpp
            raise ValueError(f'ARM32 module {src.name} does not fit below the application heap')
        seeds = module_inputs(module, base)
        prefix = work / src.name
        image, entry, obj = Path(str(prefix) + '.image'), Path(str(prefix) + '.seeds'), Path(str(prefix) + '.a32obj')
        stamp = Path(str(prefix) + '.cache.json')
        write_changed(image, bytes(module.image))
        write_changed(entry, ''.join(f'{value:x}\n' for value in seeds).encode())
        key = cache_key(image, entry, compiler)
        reused = False
        if stamp.exists() and obj.exists():
            previous = json.loads(stamp.read_text())
            reused = previous.get('key') == key and previous.get('sha256') == digest(obj)
        if not reused:
            print(f'Compiling {src.name}: {len(seeds)} function / initializer entry points', flush=True)
            run([compiler, image, module.text_end, base, entry, obj], Path(str(prefix) + '.compile.log'))
        result = validate_object(obj, layout['link_target_count'])
        stamp.write_text(json.dumps({'key': key, 'sha256': result['sha256']}, indent=2))
        result.update(source_sha256=digest(src), build_id=module.build_id[:16].hex(), guest_base=base,
                      text_size=module.text_end, bss=module.bss, seeds=len(seeds), reused=reused)
        report['modules'][src.name] = result
        print(f'{src.name}: {result["blocks"]} compiled blocks; {"cache reused" if reused else "object verified"}', flush=True)
    if not report['modules']:
        raise ValueError('no ARM32 modules found')
    report['limits'] = ['Relocatable blocks only: use pack_arm32_app.py to package the ARM32 runtime and compatible shaders.',
                        'Static roots and their direct control-flow closure; indirect targets and different CPU modes can require later translation.',
                        'Unavailable coprocessors produce architectural undefined-instruction faults, not successful no-ops.',
                        'No shader rebuild, save access, or game execution in this stage.']
    (work / 'compilation.json').write_text(json.dumps(report, indent=2))
    print(f'Compile-stage report: {work / "compilation.json"}', flush=True)


if __name__ == '__main__':
    try:
        main()
    except (ValueError, RuntimeError, OSError, subprocess.SubprocessError) as exc:
        sys.exit(f'[RED] {exc}')
