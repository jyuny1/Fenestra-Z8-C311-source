#!/usr/bin/env python3
"""Build standalone Nikon Z8 C3.11 stock shared.locale base WLM (locale_base.wlm).

Exports only `camera.locale.text` pointing to the unmodified stock C3.11
locale tables (36 languages, 3136 strings, 0x4327c5a0 / 0x439daf58) with
zero hooks, so standalone plugins like af_assist.wlm can cold-boot without
requiring other official base plugins on the card.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'host'))

from build_sdk_module import main as build_frontend
from wlm_bundle import decode_bundle, encode_bundle
from wlm_native import compose_components, decode_component, encode_component
from z8_native_arena import arena_profile
from z8_native_capsule import EXEC, WRITE, Patch, decode, encode
from z8_native_profile import BASE, STOCK_BYTES, STOCK_SHA256

MODULE = 'locale_base'
COMPONENT = 'shared.locale'
SLOT = 0x40930000
RANK = 90
SELECTOR = 0  # shared component (flags=1 in WLM component table)
TARGET = bytes.fromhex(STOCK_SHA256)

STOCK_LOCALE = {
    'languages': 36,
    'text_count': 3136,
    'offsets_directory': 0x4327c5a0,
    'pools_directory': 0x439daf58,
}


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def find_llvm_bin(explicit: str | None) -> Path:
    if explicit:
        return Path(explicit)
    for cand in ('/usr/lib/llvm-18/bin', '/usr/lib/llvm-19/bin', '/usr/lib/llvm-20/bin', '/usr/bin'):
        p = Path(cand)
        if (p / 'clang').is_file() and (p / 'ld.lld').is_file() and (p / 'llvm-nm').is_file():
            return p
    raise FileNotFoundError('clang + ld.lld + llvm-nm not found; pass --llvm-bin')


def load_elf_segments(elf: bytes, base: int) -> tuple[int, list[dict]]:
    if elf[:4] != b'\x7fELF' or elf[4] != 2 or elf[5] != 1:
        raise ValueError('expected 64-bit little-endian ELF')
    entry, phoff = struct.unpack_from('<QQ', elf, 24)
    phentsize, phnum = struct.unpack_from('<HH', elf, 54)
    segs: list[dict] = []
    for i in range(phnum):
        p_type, p_flags, p_offset, p_vaddr, _p_paddr, p_filesz, p_memsz, _p_align = struct.unpack_from(
            '<IIQQQQQQ', elf, phoff + i * phentsize
        )
        if p_type != 1 or p_memsz == 0:
            continue
        if p_vaddr & 0xfff:
            raise ValueError(f'unaligned segment vaddr {p_vaddr:#x}')
        if p_vaddr < base or p_vaddr + p_memsz > base + 0x10000:
            raise ValueError(f'segment {p_vaddr:#x}..{p_vaddr + p_memsz:#x} outside 64KB slot')
        page_bytes = (p_memsz + 0xfff) & ~0xfff
        data = elf[p_offset:p_offset + p_filesz] + bytes(page_bytes - p_filesz)
        if p_flags == 5:
            cap_flags = EXEC
        elif p_flags == 4:
            cap_flags = 0
        elif p_flags == 6:
            cap_flags = WRITE
        else:
            raise ValueError(f'unsupported PT_LOAD flags {p_flags:#x}')
        segs.append(dict(vaddr=p_vaddr, bytes=page_bytes, flags=cap_flags, data=data))
    if not segs:
        raise ValueError('no PT_LOAD segments in ELF')
    return entry, segs


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument('--stock', type=Path, required=True, help='Path to Z8 C3.11 stock_main.bi')
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / MODULE)
    ap.add_argument('--llvm-bin', type=str, default=None)
    args = ap.parse_args()

    llvm = find_llvm_bin(args.llvm_bin)
    stock = args.stock.read_bytes()
    if len(stock) != STOCK_BYTES or sha(stock) != STOCK_SHA256:
        raise ValueError('stock_main.bi SHA-256 or size mismatch for Z8 C3.11')

    out = args.out.resolve()
    native_dir = out / 'native'
    frontend_dir = out / 'frontend'
    if out.exists():
        shutil.rmtree(out)
    native_dir.mkdir(parents=True)

    # 1. Generate fx_wlm_locale.h with exact stock C3.11 read-only locale tables.
    hdr_lines = [
        '/* Stock Z8 C3.11 read-only locale descriptor. */',
        f"#define FX_WLM_LANGUAGES {STOCK_LOCALE['languages']}u",
        f"#define FX_WLM_TEXT_COUNT {STOCK_LOCALE['text_count']}u",
        f"#define FX_WLM_OFFSETS_DIRECTORY UINT64_C({STOCK_LOCALE['offsets_directory']:#x})",
        f"#define FX_WLM_POOLS_DIRECTORY UINT64_C({STOCK_LOCALE['pools_directory']:#x})",
    ]
    (native_dir / 'fx_wlm_locale.h').write_text('\n'.join(hdr_lines) + '\n', encoding='utf-8')

    # 2. Compile & link nativepacks/wlm_controls/locale.c at 0x40930000.
    obj = native_dir / 'locale.o'
    elf_path = native_dir / 'locale.elf'
    cc = str(llvm / 'clang')
    ld = str(llvm / 'ld.lld')
    nm = str(llvm / 'llvm-nm')
    subprocess.run([
        cc, '--target=aarch64-none-elf', '-std=c11', '-O2',
        '-Wall', '-Wextra', '-Werror', '-Wconversion', '-Wshadow',
        '-ffreestanding', '-fno-builtin', '-mgeneral-regs-only', '-mstrict-align',
        '-mno-outline-atomics', '-fno-stack-protector',
        '-fno-unwind-tables', '-fno-asynchronous-unwind-tables',
        '-ffunction-sections', '-fdata-sections',
        '-I', str(ROOT / 'include'),
        '-I', str(ROOT / 'nativepacks/wlm_controls'),
        '-I', str(native_dir),
        '-DFX_FREESTANDING=1', '-DFX_WLM_FEATURE=0', '-DFX_WLM_SUITE_V051=1',
        '-c', str(ROOT / 'nativepacks/wlm_controls/locale.c'),
        '-o', str(obj),
    ], check=True)
    subprocess.run([
        ld, '-m', 'aarch64elf', '-z', 'max-page-size=4096',
        '-T', str(ROOT / 'nativepacks/wlm_controls/controls.ld'),
        '--gc-sections',
        f'--defsym=fx_wlm_base={SLOT:#x}',
        '--defsym=fx_native_pack_entry=fx_wlm_locale_entry',
        '--defsym=fx_native_pack_feature_mask=0',
        '--undefined=fx_wlm_component_metadata',
        str(obj), '-o', str(elf_path),
    ], check=True)

    elf = elf_path.read_bytes()
    entry, segments = load_elf_segments(elf, SLOT)
    syms = {
        parts[2]: int(parts[0], 16)
        for line in subprocess.check_output([nm, '--defined-only', '--extern-only', str(elf_path)], text=True).splitlines()
        if len(parts := line.split()) == 3
    }

    # Verify fx_wlm_locale is in the non-writable (RO) segment and matches STOCK_LOCALE.
    locale_addr = syms['fx_wlm_locale']
    if locale_addr & 7:
        raise ValueError(f'fx_wlm_locale not 8-byte aligned: {locale_addr:#x}')
    ro_seg = next((s for s in segments if s['flags'] == 0 and s['vaddr'] <= locale_addr and locale_addr + 32 <= s['vaddr'] + s['bytes']), None)
    if ro_seg is None:
        raise ValueError(f'fx_wlm_locale ({locale_addr:#x}) not inside read-only IMAGE segment')
    loc_off = locale_addr - ro_seg['vaddr']
    abi, lbytes, langs, tcnt, odir, pdir = struct.unpack_from('<IIIIQQ', ro_seg['data'], loc_off)
    if (abi, lbytes, langs, tcnt, odir, pdir) != (1, 32, 36, 3136, 0x4327c5a0, 0x439daf58):
        raise ValueError(f'unexpected FxNativeLocale payload: {(abi, lbytes, langs, tcnt, hex(odir), hex(pdir))}')

    # 3. Build capsule (IMAGE records only, zero HOOKs).
    patches = []
    for seg in segments:
        off = seg['vaddr'] - BASE
        old_bytes = stock[off:off + seg['bytes']]
        patches.append(Patch(kind=1, flags=seg['flags'], address=seg['vaddr'], old=old_bytes, new=seg['data']))

    required = int(arena_profile()['requires_id'])
    pkg_id = int.from_bytes(bytes.fromhex(sha(elf))[:8], 'little') or 1
    capsule = encode(patches, pkg_id, required, entry)
    component = encode_component(
        COMPONENT, 1, SELECTOR, RANK,
        [dict(mask=0, value=0, capsule=capsule)],
        target=TARGET, requires_id=required,
    )
    plan, composed = compose_components([component], target=TARGET, requires_id=required)
    if decode(plan)['patches'] != patches or composed['entries'] != [entry]:
        raise ValueError('composed plan mismatch')

    (native_dir / 'shared.locale.wnc').write_bytes(component)
    (out / f'{MODULE}.fnc').write_bytes(plan)

    # 4. Build minimal frontend SDK module & wrap into WLM v4 bundle.
    build_frontend([
        str(ROOT / 'modules' / MODULE / 'module.c'),
        '--id', MODULE,
        '--target', 'z8-c311',
        '--required', '0',
        '--output-dir', str(frontend_dir),
        '--llvm-bin', str(llvm),
        '--optimize', 's',
    ])
    frontend = (frontend_dir / f'{MODULE}.wlm').read_bytes()
    bundle = encode_bundle(frontend, MODULE, [component], TARGET)
    parsed = decode_bundle(bundle, module_id=MODULE, target=TARGET)
    if parsed['frontend'] != frontend or [r['data'] for r in parsed['components']] != [component]:
        raise ValueError('bundle round-trip mismatch')

    wlm_path = out / f'{MODULE}.wlm'
    wlm_path.write_bytes(bundle)

    report = {
        'schema': 'fenestra.locale-base-build/v1',
        'module': MODULE,
        'component': COMPONENT,
        'slot': hex(SLOT),
        'entry': hex(entry),
        'fx_wlm_locale': hex(locale_addr),
        'locale': STOCK_LOCALE,
        'segments': [dict(vaddr=hex(s['vaddr']), bytes=s['bytes'], flags=s['flags']) for s in segments],
        'hooks': 0,
        'wlm': {'file': f'{MODULE}.wlm', 'bytes': len(bundle), 'sha256': sha(bundle)},
    }
    (out / 'module.json').write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()