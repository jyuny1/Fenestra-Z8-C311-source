#!/usr/bin/env python3
"""Build the Z8 C:3.11 Strict Focus Confirm WLM v4 bundle."""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'host'))

from wlm_bundle import decode_bundle, encode_bundle
from wlm_native import compose_components, decode_component, encode_component
from z8_native_arena import ARENA_BEGIN, ARENA_END, BASE, STOCK_SHA256, arena_profile, verify_arena
from z8_native_capsule import (EXEC, HOOK, IMAGE, INSTRUCTION, V051_ARENA_PERMISSIONS, WRITE,
                               Patch, _word_branch, decode, encode, sha)
from z8_wlm_v051_validation import PEER_ARENA, budget, foundation_gate, image_bytes, validate_record

MODULE = 'strict_af'
VERSION = 1
SELECTOR = 1 << 15
RANK = 101
SLOT = 0x40BC0000
ENTRY_VA = 0x40BC0000
SET_MODE_VA = 0x40BC0100
DATA_PAGE = 0x40BC3000
LIMIT = SLOT + 0x8000
PAGE = 4096
TARGET = bytes.fromhex(STOCK_SHA256)
SCHEMA = 'fenestra.strict-af-build/v1'
SOURCE = ROOT / 'modules/strict_af'

# Z8 C:3.11 hook sites: address -> (symbol_name, expected_u32_word, is_bl)
HOOKS = {
    0x40daffd0: ('saf_hook_fps1',         0x79440108, False),
    0x40db0370: ('saf_hook_fps2',         0x7944014d, False),
    0x40db02c8: ('saf_hook_cdaf_recheck', 0x321f03ea, False),
    0x40db03d8: ('saf_hook_vote_win',     0x1a8f018c, False),
    0x40db042c: ('saf_hook_tie_reject',   0x1a8c33ec, False),
    0x40e2d590: ('saf_hook_grade3_a1',    0x54000480, False),
    0x40e2d6a4: ('saf_hook_defocus_gate', 0xb900174a, False),
}

RESUME_SYMS = {
    'saf_hook1_resume':      0x40daffd4,
    'saf_hook2_resume':      0x40db0374,
    'saf_hook3_resume':      0x40db02cc,
    'saf_hook4_resume':      0x40db03dc,
    'saf_hook5_resume':      0x40db0434,
    'saf_hook6_resume':      0x40e2d594,
    'saf_hook6_stock_taken': 0x40e2d620,
    'saf_hook7_resume':      0x40e2d6a8,
}

BITS = {'framing': 1, 'prores': 2, 'h265': 4, 'log_colour': 8, 'photo_tools': 16}
SHARED_SELECTORS = {'shared.locale': 2, 'shared.menu': 31, 'shared.quality': 6}
SLOTS = {
    'shared.movie': 0x408d0000, 'prores': 0x408e0000, 'h265': 0x408f0000,
    'log_colour': 0x40900000, 'framing': 0x40910000, 'photo_tools': 0x40920000,
    'shared.locale': 0x40930000, 'sp_af': 0x409B0000, 'af_assist': 0x409C0000,
    'bkt_probe': 0x409D0000, 'focus_bkt': 0x409E0000,
    'shadow_gap_fix': 0x40BB0000,
}
PEER_SELECTORS = {
    'card_wav': 'build_z8_card_wav.py',
    'portrait_video': 'build_z8_portrait_video.py',
    'sp_af': 'build_z8_sp_af.py',
    'af_assist': 'build_z8_af_assist.py',
    'bkt_probe': 'build_z8_bkt_probe.py',
    'focus_bkt': 'build_z8_focus_bkt.py',
    'jpeg_lut': 'build_z8_jpeg_lut.py',
    'lut_preview': 'build_z8_lut_preview.py',
    'shadow_gap_fix': 'build_z8_shadow_gap_fix.py',
}


def default_llvm_bin():
    if os.environ.get('FENESTRA_LLVM_BIN'):
        return Path(os.environ['FENESTRA_LLVM_BIN'])
    for candidate in (Path('/usr/lib/llvm-19/bin'), Path('/usr/lib/llvm-18/bin'), Path('/usr/bin')):
        if (candidate / 'clang').is_file() and (candidate / 'ld.lld').is_file():
            return candidate
    return Path('/usr/bin')


def resolve_tool(llvm, name):
    for suffix in ('', '-19', '-18', '.exe'):
        p = Path(llvm) / (name + suffix)
        if p.is_file():
            return p
    found = shutil.which(name) or shutil.which(name + '-18')
    if found:
        return Path(found)
    raise FileNotFoundError(f'missing tool {name} in {llvm}')


def run_tool(llvm, name, *args):
    cmd = [str(resolve_tool(llvm, name)), *(str(a) for a in args)]
    return subprocess.check_output(cmd, text=True, stderr=subprocess.STDOUT)


def parse_peer_selector(path):
    text = path.read_text(encoding='utf-8')
    match = re.search(r'^SELECTOR = (?:1 << (\d+)|(0x[0-9a-fA-F]+|\d+))$', text, re.M)
    if not match:
        raise ValueError(f'unable to parse SELECTOR from {path.name}')
    return 1 << int(match.group(1)) if match.group(1) else int(match.group(2), 0)


def check_selector():
    occupied = dict(BITS)
    occupied.update({'shared:' + k: v for k, v in SHARED_SELECTORS.items()})
    for name, fname in PEER_SELECTORS.items():
        p = ROOT / 'host' / fname
        if p.is_file():
            occupied[name] = parse_peer_selector(p)
    clashes = sorted(name for name, mask in occupied.items() if mask & SELECTOR)
    if clashes:
        raise ValueError(f'selector {SELECTOR:#x} collides with {", ".join(clashes)}')
    return dict(occupied, **{MODULE: SELECTOR})


def check_overlaps(patches):
    windows = [(begin, begin + 0x10000, name) for name, begin in SLOTS.items()]
    windows += [(begin, end, 'v0.5.1 arena') for begin, end in V051_ARENA_PERMISSIONS]
    windows += [(begin, end, name) for begin, end, name in PEER_ARENA if name != MODULE]
    spans = [(f'record at {p.address:#x}', p.address, p.address + len(p.new)) for p in patches]
    spans.append(('slot', SLOT, LIMIT))
    for label, begin, end in spans:
        for a, b, owner in windows:
            if a < end and begin < b:
                raise ValueError(f'{MODULE} {label} overlaps {owner} window {a:#x}-{b:#x}')


def build_frontend(llvm, work):
    out_dir = work / 'frontend'
    cmd = [
        sys.executable, str(ROOT / 'fenestra_z8.py'), 'build-module',
        str(SOURCE / 'module.c'),
        '--id', MODULE,
        '--output-dir', str(out_dir),
        '--llvm-bin', str(llvm),
    ]
    subprocess.check_output(cmd, text=True, stderr=subprocess.STDOUT, timeout=60)
    wlm = out_dir / f'{MODULE}.wlm'
    if not wlm.is_file():
        raise ValueError(f'frontend build did not produce {wlm}')
    return wlm.read_bytes()


def build(stock_path, output, llvm, *, foundation_path=None, frontend_path=None, fxlog=True):
    output = Path(output).resolve()
    if not output.is_relative_to(ROOT / 'build'):
        raise ValueError('output directory must be under build/')
    if output.exists():
        raise FileExistsError('new output directory required: ' + str(output))
    selectors = check_selector()
    stock = Path(stock_path).read_bytes()
    verify_arena(stock)
    if foundation_path is not None:
        foundation = foundation_gate(stock, foundation_path)
    else:
        foundation = stock
        if any(image_bytes(stock, ARENA_BEGIN, ARENA_END - ARENA_BEGIN)):
            raise ValueError('stock arena is not empty')

    work = output / 'native'
    work.mkdir(parents=True)
    try:
        arch = '--target=aarch64-none-elf'
        defines = []
        build_id = 0
        if fxlog:
            from fxlog import FXLOG_DIR, directory_page, shared_component

            page = directory_page()
            offset = FXLOG_DIR - BASE
            if foundation[offset:offset + len(page)] != bytes(len(page)):
                raise ValueError('shared fxlog directory slot is occupied')
            build_sources = [SOURCE / name for name in ('native.c', 'native.ld', 'hooks.S')]
            build_sources += [ROOT / 'include' / 'fenestra_fxlog.h']
            source_id = sha(b''.join(bytes.fromhex(sha(path.read_bytes().replace(b'\r\n', b'\n')))
                                     for path in build_sources))
            build_id = int(source_id[:16], 16) or 1
            defines = ['-DSAF_FXLOG', f'-DSAF_BUILD_ID=0x{build_id:016x}ULL']

        run_tool(llvm, 'clang', arch, '-O2', '-Wall', '-Wextra', '-Werror',
                 '-ffreestanding', '-fno-builtin', '-fno-stack-protector',
                 '-fno-unwind-tables', '-fno-asynchronous-unwind-tables',
                 '-mstrict-align', '-mgeneral-regs-only', '-mno-outline-atomics',
                 '-I', ROOT / 'include', *defines,
                 '-c', SOURCE / 'native.c', '-o', work / 'native.o')
        run_tool(llvm, 'clang', arch, '-c', SOURCE / 'hooks.S', '-o', work / 'hooks.o')
        linker = work / 'native.ld'
        linker.write_text(
            run_tool(llvm, 'clang', arch, '-E', '-P', '-x', 'c', *defines, SOURCE / 'native.ld'),
            encoding='ascii', newline='\n')
        elf = work / 'native.elf'
        defsyms = [f'--defsym={k}={v:#x}' for k, v in RESUME_SYMS.items()]
        run_tool(llvm, 'ld.lld', '-m', 'aarch64elf', '--build-id=none', '-z', 'max-page-size=4096',
                 '-T', linker, *defsyms, work / 'native.o', work / 'hooks.o', '-o', elf)
        undef = run_tool(llvm, 'llvm-nm', '-u', elf).strip()
        if undef:
            raise ValueError(f'unresolved symbols: {undef}')
        symbols = {parts[2]: int(parts[0], 16)
                   for line in run_tool(llvm, 'llvm-nm', '-n', elf).splitlines()
                   if len(parts := line.split()) == 3}
        if symbols.get('fx_native_pack_entry') != ENTRY_VA:
            raise ValueError(f'fx_native_pack_entry at {symbols.get("fx_native_pack_entry")} != {ENTRY_VA:#x}')
        if symbols.get('saf_set_mode') != SET_MODE_VA:
            raise ValueError(f'saf_set_mode at {symbols.get("saf_set_mode")} != {SET_MODE_VA:#x}')
        if symbols.get('saf_state') != DATA_PAGE:
            raise ValueError(f'saf_state at {symbols.get("saf_state")} != {DATA_PAGE:#x}')

        data = elf.read_bytes()
        entry = symbols['fx_native_pack_entry']
        kind, machine, _, elf_entry, table, _, _, _, stride, count, *_ = struct.unpack_from('<HHIQQQIHHHHHH', data, 16)
        segments = [(5, EXEC, SLOT, 2 * PAGE), (4, 0, SLOT + 2 * PAGE, PAGE), (6, WRITE, DATA_PAGE, PAGE)]
        if fxlog:
            segments.append((6, WRITE, DATA_PAGE + PAGE, PAGE))
        if (data[:7], kind, machine, elf_entry, stride, count) != (b'\x7fELF\x02\x01\x01', 2, 183, entry, 56, len(segments)):
            raise ValueError(f'unexpected fixed AArch64 ELF layout (count={count}, expected={len(segments)})')

        image_patches = []
        for i, (permission, flags, address, max_size) in enumerate(segments):
            p_type, actual, at, va, pa, n, size, align = struct.unpack_from('<II6Q', data, table + i * stride)
            if ((p_type, actual, va, pa, align) != (1, permission, address, address, PAGE) or
                    not 0 < size <= max_size or n > size or at + n > len(data) or
                    (i == 0 and not va <= entry < va + n)):
                raise ValueError(f'native segment {i} out of reserved slot {address:#x}')
            if i == 3:
                size = PAGE
            old = foundation[va - BASE:va - BASE + size]
            if old != bytes(size):
                raise ValueError(f'native slot {va:#x} is occupied')
            image_patches.append(Patch(IMAGE, flags, va, old, data[at:at + n].ljust(size, b'\0')))

        hook_patches = []
        hook_meta = []
        for address, (name, word, link) in HOOKS.items():
            old = struct.pack('<I', word)
            actual = image_bytes(foundation, address, 4)
            if actual != old or image_bytes(stock, address, 4) != old:
                raise ValueError(f'hook {name} at {address:#x}: preimage {actual.hex()} != {old.hex()}')
            target = symbols[name]
            if not SLOT <= target < SLOT + len(image_patches[0].new):
                raise ValueError(f'hook target outside code: {name}')
            new = _word_branch(address, target)
            if link:
                new = struct.pack('<I', struct.unpack('<I', new)[0] | 0x80000000)
            hook_patches.append(Patch(HOOK, INSTRUCTION, address, old, new))
            hook_meta.append(dict(name=name, address=hex(address), target=hex(target),
                                  link=link, old=old.hex(), new=new.hex()))

        patches = sorted([*image_patches, *hook_patches], key=lambda p: (p.kind, p.address))
        for patch in patches:
            validate_record(patch, stock, foundation, candidate=foundation_path is not None)
        check_overlaps(patches)

        required = arena_profile()['requires_id']
        identity = int.from_bytes(bytes.fromhex(sha(data))[:8], 'little') or 1
        capsule = encode(patches, identity, required, entry)
        decoded = decode(capsule)
        measured = budget(patches, len(capsule))
        component = encode_component(MODULE, VERSION, SELECTOR, RANK,
                                     [dict(mask=SELECTOR, value=SELECTOR, capsule=capsule)],
                                     target=TARGET, requires_id=required)
        components = [component]
        if fxlog:
            components.append(shared_component(TARGET, required))

        plan, meta = compose_components(components, target=TARGET, requires_id=required)
        if meta['entries'] != [ENTRY_VA] or meta['selection'] != SELECTOR:
            raise ValueError('composed plan metadata mismatch')
        (output / f'{MODULE}.fnc').write_bytes(plan)

        front = Path(frontend_path).read_bytes() if frontend_path else build_frontend(llvm, work)
        bundle = encode_bundle(front, MODULE, components, TARGET)
        parsed = decode_bundle(bundle, module_id=MODULE, target=TARGET)
        if parsed['frontend'] != front or [c['data'] for c in parsed['components']] != components:
            raise ValueError('bundle round-trip mismatch')
        wlm_out = output / f'{MODULE}.wlm'
        wlm_out.write_bytes(bundle)

        manifest = dict(
            schema=SCHEMA, module=MODULE, version=VERSION, selector=SELECTOR, rank=RANK,
            slot=hex(SLOT), data_page=hex(DATA_PAGE), limit=hex(LIMIT), entry=hex(ENTRY_VA),
            set_mode=hex(SET_MODE_VA), stock_sha256=STOCK_SHA256, requires_id=hex(required),
            selectors=selectors,
            records=dict(image=len(image_patches), hook=len(hook_patches), total=len(decoded['patches'])),
            hooks=hook_meta, budget=measured,
            wlm=dict(file=wlm_out.name, bytes=len(bundle), sha256=sha(bundle)),
            fxlog=fxlog,
            physical_qualified=False,
        )
        if fxlog:
            manifest['fxlog_build_id'] = f'{build_id:016x}'
            manifest['composed_records'] = len(decode(plan)['patches'])
            manifest['components'] = []
            for raw in components:
                info = decode_component(raw, target=TARGET, requires_id=required, selection=meta['selection'])
                recs = [dict(address=f'{p.address:#x}', bytes=len(p.new), kind=p.kind, flags=p.flags)
                        for p in decode(info['capsule'])['patches']]
                manifest['components'].append(dict(id=info['id'], sha256=info['sha256'], records=recs))

        (output / 'module.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
        return manifest
    except BaseException:
        shutil.rmtree(output, ignore_errors=True)
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock', type=Path, default=ROOT / 'build/z8-3.11-uw/z8-c311-main.bin',
                        help='official Z8 C:3.11 MAIN (z8-c311-main.bin)')
    parser.add_argument('--foundation', type=Path, help='optional cold-retry3 foundation MAIN')
    parser.add_argument('--frontend', type=Path, help='optional prebuilt frontend .wlm')
    parser.add_argument('--out', type=Path, default=ROOT / 'build/strict_af_v1',
                        help='new output directory under build/')
    parser.add_argument('--llvm-bin', type=Path, default=default_llvm_bin())
    parser.add_argument('--no-fxlog', action='store_true', help='build without fxlog page/component')
    args = parser.parse_args()
    manifest = build(args.stock, args.out, args.llvm_bin,
                     foundation_path=args.foundation, frontend_path=args.frontend,
                     fxlog=not args.no_fxlog)
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()