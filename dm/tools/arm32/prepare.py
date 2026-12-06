"""Compile-stage helpers for the ARM32 path; no guest execution."""
import hashlib
import json
import struct
from pathlib import Path


def digest(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as f:
        for b in iter(lambda: f.read(4 << 20), b''):
            h.update(b)
    return h.hexdigest()


def write_changed(path, data):
    path = Path(path)
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)


def module_inputs(module, base):
    """Read ELF32 dynamic symbols and explicit initializers from a validated NSO."""
    image = module.image
    def unpack(fmt, at):
        if at < 0 or at + struct.calcsize(fmt) > len(image):
            raise ValueError('ELF32 table outside module image')
        return struct.unpack_from(fmt, image, at)
    mod0, = unpack('<I', 4)
    if image[mod0:mod0 + 4] != b'MOD0':
        raise ValueError('missing MOD0')
    relative, = unpack('<i', mod0 + 4)
    dyn, tags = mod0 + relative, {}
    for at in range(dyn, len(image) - 7, 8):
        tag, value = unpack('<II', at)
        if not tag:
            break
        tags[tag] = value
    else:
        raise ValueError('unterminated ELF32 dynamic table')
    if tags.get(11) != 16:
        raise ValueError('module does not have ELF32 symbols')
    if not {4, 6}.issubset(tags):
        raise ValueError('missing ELF32 symbol/hash tables')
    symbols, htable = tags[6], tags[4]
    count, = unpack('<I', htable + 4)
    if count > len(image) // 16:
        raise ValueError('ELF32 symbol count exceeds image')
    if base & 0xfff or base + len(image) + module.bss > 0x100000000:
        raise ValueError('invalid ARM32 module layout')
    seeds = set()
    def seed(value):
        if (value & ~1) < module.text_end:
            seeds.add(base + (value & ~1) | ((value & 1) << 32))
    for i in range(count):
        name, value, size, info, other, section = unpack('<IIIBBH', symbols + i * 16)
        if section and info & 15 == 2:
            seed(value)
    init, size = tags.get(25, 0), tags.get(27, 0)
    if size % 4 or init + size > len(image):
        raise ValueError('invalid ELF32 initializer table')
    for at in range(init, init + size, 4):
        value, = unpack('<I', at)
        if value:
            seed(value)
    if not seeds:
        raise ValueError('no function or initializer entry points found')
    return sorted(seeds)


def validate_object(path, link_target_count):
    """Check every emitted record and relocation before accepting a cached object."""
    data = Path(path).read_bytes()
    if data[:8] != b'NXA32OB1' or len(data) < 16:
        raise ValueError('invalid ARM32 object magic')
    pos = 8
    def number():
        nonlocal pos
        if pos + 8 > len(data):
            raise ValueError('truncated ARM32 object')
        value, = struct.unpack_from('<Q', data, pos)
        pos += 8
        return value
    if number() != 1:
        raise ValueError('unsupported ARM32 object version')
    count = native_bytes = relocations = 0
    descriptors = set()
    while pos < len(data):
        desc, end, size, nrel, nlinks = [number() for _ in range(5)]
        if desc in descriptors or size == 0 or size % 4 or pos + size > len(data):
            raise ValueError('invalid ARM64 code record')
        descriptors.add(desc)
        pos += size
        for _ in range(nrel):
            offset, target = number(), number()
            if offset % 4 or offset + 4 > size or target >= link_target_count:
                raise ValueError('invalid runtime relocation')
        for _ in range(nlinks):
            target, n = number(), number()
            for _ in range(n):
                offset, kind = number(), number()
                if offset % 4 or offset + (8 if kind == 1 else 4) > size or kind not in (0, 1):
                    raise ValueError('invalid block relocation')
        count += 1
        native_bytes += size
        relocations += nrel
    if count == 0:
        raise ValueError('empty ARM32 object')
    return {'blocks': count, 'native_bytes': native_bytes, 'runtime_relocations': relocations,
            'object_bytes': len(data), 'sha256': digest(path)}


def cache_key(image, seeds, compiler):
    return hashlib.sha256(json.dumps([digest(image), digest(seeds), digest(compiler)], sort_keys=True).encode()).hexdigest()
