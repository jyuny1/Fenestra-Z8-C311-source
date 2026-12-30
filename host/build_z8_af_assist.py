#!/usr/bin/env python3
"""Build the Z8 C3.11 af_assist WLM v4 plugin (AF Focus Peaking + Focus Distance OSD).

Produces:
  <out>/native/af_assist.wnc   native component
  <out>/af_assist.fnc          composed capsule plan
  <out>/af_assist.wlm          WLM v4 bundle (ready for FENESTRA/ on card)
  <out>/module.json            build manifest
"""
import argparse
import hashlib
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
from wlm_native import compose_components, encode_component
from z8_native_arena import ARENA_BEGIN, ARENA_END, BASE, arena_profile
from z8_native_capsule import (EXEC, HOOK, IMAGE, INSTRUCTION, V051_ARENA_PERMISSIONS, WRITE,
                               Patch, branch_word, decode, encode, sha)
from z8_native_profile import STOCK_SHA256
from z8_wlm_v051_validation import PEER_ARENA, budget, foundation_gate, image_bytes, validate_record

MODULE = 'af_assist'
VERSION = 1
SELECTOR = 1 << 11
RANK = 98
SLOT = 0x409C0000
DATA_PAGE = 0x409C1000
SLOT2 = 0x409C2000
SLOT3 = 0x409C3000
LIMIT = SLOT + 0x10000
PAGE = 4096
TARGET = bytes.fromhex(STOCK_SHA256)
SCHEMA = 'fenestra.af-assist-build/v1'

ENTRY_VA = 0x409C0000
SET_FLAGS_VA = 0x409C0100
HOOK_PEAKING_VA = 0x409C013C
HOOK_DIST_VA = 0x409C0158
HOOK_BAR_VA = 0x409C01B8
HOOK_LIMIT_ST5_STOP_VA = 0x409C0580
HOOK_SHOW_VA = 0x409C05A8
HOOK_DOF_CURSOR_VA = 0x409C05E4
HOOK_DOF_TEXT_VA = 0x409C2070
HELPER_LIMIT_VA = 0x409C0648
HOOK_LIMIT_SOFT_BOUNDS_VA = 0x409C06F0
HOOK_LIMIT_CAF_MIN_VA = 0x409C0718
HOOK_LIMIT_CAF_MAX_VA = 0x409C0738
HOOK_LIMIT_DRIVE_CLAMP_VA = 0x409C0758
HOOK_LIMIT_CMD5_GATE_VA = 0x409C0784
HOOK_LIMIT_ST4_DIR_VA = 0x409C0824
HOOK_LIMIT_ENDSTOP_PDAF_VA = 0x409C0850
HOOK_LIMIT_ENDSTOP_CAF_VA = 0x409C0950
HOOK_LIMIT_ENDSTOP_C0_VA = 0x409C099C
HELPER_PROFILE_VA = 0x409C0A40
HELPER_60MM_Z3_VA = 0x409C0E50
HOOK_LIMIT_SEARCH_DIR_VA = 0x409C0EC0
HOOK_LIMIT_DIR_FILTER_VA = 0x409C0EF0
HOOK_LIMIT_FAIL_PARK_VA = 0x409C0F40
HOOK_LIMIT_ST5_MARGIN_VA = 0x409C00C0
HOOK_LIMIT_ST5_ES_MASK_VA = 0x409C083C
TRAP_LV_TICK_VA = 0x409C3000
Z50MC_DETECT_VA = 0x409C3280
Z50MC_GET_BOUNDS_VA = 0x409C330C
Z50MC_SYNC_LIM_VA = 0x409C3370
HOOK_LIMIT_Z50_SET_VA = 0x409C33C8
HOOK_LIMIT_Z50_DRIVE_VA = 0x409C3410

HOOK_SITES = (
    ('af_peaking_gate',    0x40F09CF4, bytes.fromhex('a2000034'), HOOK_PEAKING_VA),
    ('focus_dist_osd',     0x404268B0, bytes.fromhex('48f9ff34'), HOOK_DIST_VA),
    ('focus_dist_bar',     0x40425810, bytes.fromhex('cbb20c39'), HOOK_BAR_VA),
    ('focus_dist_show',    0x4043674C, bytes.fromhex('09040037'), HOOK_SHOW_VA),
    ('limit_soft_bounds_scan', 0x40DF1FB8, bytes.fromhex('09209d52'), HOOK_LIMIT_SOFT_BOUNDS_VA),
    ('limit_soft_bounds',      0x40DF1FDC, bytes.fromhex('09209d52'), HOOK_LIMIT_SOFT_BOUNDS_VA),
    ('limit_caf_min',      0x40DD5CE4, bytes.fromhex('288840b9'), HOOK_LIMIT_CAF_MIN_VA),
    ('limit_caf_max',      0x40DD5D7C, bytes.fromhex('289440b9'), HOOK_LIMIT_CAF_MAX_VA),
    ('limit_drive_clamp',  0x40DEF08C, bytes.fromhex('092440b9'), HOOK_LIMIT_DRIVE_CLAMP_VA),
    ('limit_cmd5_gate',    0x40DEE0F8, bytes.fromhex('08e383d2'), HOOK_LIMIT_CMD5_GATE_VA),
    ('limit_endstop_pdaf', 0x4107A3C8, bytes.fromhex('75001837'), HOOK_LIMIT_ENDSTOP_PDAF_VA),
    ('limit_endstop_caf',  0x40DF2248, bytes.fromhex('e0031f2a'), HOOK_LIMIT_ENDSTOP_CAF_VA),
    ('limit_endstop_c0',       0x40DF09B8, bytes.fromhex('084b85d2'), HOOK_LIMIT_ENDSTOP_C0_VA),
    ('limit_search_dir',       0x40DCDF94, bytes.fromhex('22010036'), HOOK_LIMIT_SEARCH_DIR_VA),
    ('limit_dir_filter',       0x40DD00F8, bytes.fromhex('1f040071'), HOOK_LIMIT_DIR_FILTER_VA),
    ('limit_fail_park',        0x40DD0CE4, bytes.fromhex('7f7600b9'), HOOK_LIMIT_FAIL_PARK_VA),
    ('limit_st5_es_mask',      0x40DD41D0, bytes.fromhex('68274229'), HOOK_LIMIT_ST5_ES_MASK_VA),
    ('limit_st5_margin',       0x40DD454C, bytes.fromhex('4a434b39'), HOOK_LIMIT_ST5_MARGIN_VA),
    ('limit_st5_stop',         0x40DD49E0, bytes.fromhex('1f6d0094'), HOOK_LIMIT_ST5_STOP_VA),
    ('limit_st4_dir',          0x40DD0524, bytes.fromhex('a8ffff34'), HOOK_LIMIT_ST4_DIR_VA),
    ('dof_cursor',             0x403250C4, bytes.fromhex('08b14039'), HOOK_DOF_CURSOR_VA),
    ('dof_text',               0x4041DA98, bytes.fromhex('e3030091'), HOOK_DOF_TEXT_VA),
    ('limit_z50_set',          0x40DD5F70, bytes.fromhex('f553bea9'), HOOK_LIMIT_Z50_SET_VA),
    ('limit_z50_drive',        0x40DEEC38, bytes.fromhex('822640b9'), HOOK_LIMIT_Z50_DRIVE_VA),
)

BITS = {'framing': 1, 'prores': 2, 'h265': 4, 'log_colour': 8, 'photo_tools': 16}
SHARED_SELECTORS = {'shared.locale': 2, 'shared.menu': 31, 'shared.quality': 6}
SLOTS = {
    'shared.movie': 0x408d0000, 'prores': 0x408e0000, 'h265': 0x408f0000,
    'log_colour': 0x40900000, 'framing': 0x40910000, 'photo_tools': 0x40920000,
    'shared.locale': 0x40930000, 'sp_af': 0x409B0000,
}
PEER_SELECTORS = {
    'card_wav': 'build_z8_card_wav.py',
    'portrait_video': 'build_z8_portrait_video.py',
    'sp_af': 'build_z8_sp_af.py',
    'jpeg_lut': 'build_z8_jpeg_lut.py',
    'lut_preview': 'build_z8_lut_preview.py',
}


def default_llvm_bin():
    if os.environ.get('FENESTRA_LLVM_BIN'):
        return Path(os.environ['FENESTRA_LLVM_BIN'])
    for candidate in (Path('/usr/lib/llvm-19/bin'), Path('/usr/lib/llvm-18/bin'), Path('/usr/bin')):
        if (candidate / 'clang').is_file() and (candidate / 'ld.lld').is_file() and (candidate / 'llvm-objcopy').is_file():
            return candidate
    return Path('/usr/bin')


def run_tool(llvm, name, *args):
    p = Path(llvm) / name
    if not p.is_file() and (Path(llvm) / (name + '.exe')).is_file():
        p = Path(llvm) / (name + '.exe')
    return subprocess.check_output([str(p), *map(str, args)], text=True, timeout=60, stderr=subprocess.STDOUT)


def declared_selector(filename):
    text = (ROOT / 'host' / filename).read_text(encoding='utf-8')
    match = re.search(r'^SELECTOR = (?:1 << (\d+)|(0x[0-9a-fA-F]+|\d+))$', text, re.M)
    if match is None:
        raise ValueError('peer builder selector constant missing: ' + filename)
    return 1 << int(match.group(1)) if match.group(1) else int(match.group(2), 0)


def check_selector():
    occupied = dict(BITS)
    occupied.update({'shared:' + k: v for k, v in SHARED_SELECTORS.items()})
    for name, fname in PEER_SELECTORS.items():
        occupied[name] = declared_selector(fname)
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


def assemble_exec_page(llvm, work):
    src = ROOT / 'nativepacks/af_assist/af_assist.S'
    ld = ROOT / 'nativepacks/af_assist/af_assist.ld'
    obj = work / 'af_assist.o'
    elf = work / 'af_assist.elf'
    run_tool(llvm, 'clang', '--target=aarch64-none-elf', '-c', src, '-o', obj)
    run_tool(llvm, 'ld.lld', '-m', 'aarch64elf', '--no-dynamic-linker', '-T', ld, obj, '-o', elf)
    undef = run_tool(llvm, 'llvm-nm', '-u', elf).strip()
    if undef:
        raise ValueError(f'unresolved symbols: {undef}')
    syms = {parts[2]: int(parts[0], 16) for line in run_tool(llvm, 'llvm-nm', '-n', elf).splitlines()
            if len(parts := line.split()) == 3}
    expected = {
        'af_assist_init': ENTRY_VA,
        'af_assist_set_flags': SET_FLAGS_VA,
        'af_assist_hook_peaking': HOOK_PEAKING_VA,
        'af_assist_hook_dist': HOOK_DIST_VA,
        'af_assist_hook_bar': HOOK_BAR_VA,
        'af_assist_hook_show': HOOK_SHOW_VA,
        'af_limit_get_bounds': HELPER_LIMIT_VA,
        'af_limit_hook_soft_bounds': HOOK_LIMIT_SOFT_BOUNDS_VA,
        'af_limit_hook_caf_min': HOOK_LIMIT_CAF_MIN_VA,
        'af_limit_hook_caf_max': HOOK_LIMIT_CAF_MAX_VA,
        'af_limit_hook_drive_clamp': HOOK_LIMIT_DRIVE_CLAMP_VA,
        'af_limit_hook_cmd5_gate': HOOK_LIMIT_CMD5_GATE_VA,
        'af_limit_hook_endstop_pdaf': HOOK_LIMIT_ENDSTOP_PDAF_VA,
        'af_limit_hook_endstop_caf': HOOK_LIMIT_ENDSTOP_CAF_VA,
        'af_limit_hook_endstop_c0': HOOK_LIMIT_ENDSTOP_C0_VA,
        'af_assist_get_profile': HELPER_PROFILE_VA,
        'af_60mm_z3_offset': HELPER_60MM_Z3_VA,
        'af_limit_hook_search_dir': HOOK_LIMIT_SEARCH_DIR_VA,
        'af_limit_hook_dir_filter': HOOK_LIMIT_DIR_FILTER_VA,
        'af_limit_hook_fail_park': HOOK_LIMIT_FAIL_PARK_VA,
        'af_limit_hook_st5_es_mask': HOOK_LIMIT_ST5_ES_MASK_VA,
        'af_limit_hook_st5_margin': HOOK_LIMIT_ST5_MARGIN_VA,
        'af_limit_hook_st5_stop': HOOK_LIMIT_ST5_STOP_VA,
        'af_limit_hook_st4_dir': HOOK_LIMIT_ST4_DIR_VA,
        'af_dof_hook_cursor': HOOK_DOF_CURSOR_VA,
        'af_dof_hook_text': HOOK_DOF_TEXT_VA,
        'af_trap_lv_tick': TRAP_LV_TICK_VA,
        'af_z50mc_detect': Z50MC_DETECT_VA,
        'af_z50mc_get_bounds': Z50MC_GET_BOUNDS_VA,
        'af_z50mc_sync_native_lim': Z50MC_SYNC_LIM_VA,
        'af_limit_hook_z50_set': HOOK_LIMIT_Z50_SET_VA,
        'af_limit_hook_z50_drive': HOOK_LIMIT_Z50_DRIVE_VA,
    }
    for name, addr in expected.items():
        if syms.get(name) != addr:
            raise ValueError(f'symbol {name} linked at {syms.get(name)} != {addr:#x}')
    raw_bin = work / 'exec.bin'
    raw_bin2 = work / 'exec2.bin'
    raw_bin3 = work / 'exec3.bin'
    run_tool(llvm, 'llvm-objcopy', '-O', 'binary', '--remove-section=.text.af_exec2', '--remove-section=.text.af_exec3', elf, raw_bin)
    run_tool(llvm, 'llvm-objcopy', '-O', 'binary', '--only-section=.text.af_exec2', elf, raw_bin2)
    run_tool(llvm, 'llvm-objcopy', '-O', 'binary', '--only-section=.text.af_exec3', elf, raw_bin3)
    code1 = raw_bin.read_bytes()
    code2 = raw_bin2.read_bytes()
    code3 = raw_bin3.read_bytes()
    if len(code1) > PAGE:
        raise ValueError(f'EXEC1 image {len(code1)} exceeds 1 page ({PAGE})')
    if len(code2) > PAGE:
        raise ValueError(f'EXEC2 image {len(code2)} exceeds 1 page ({PAGE})')
    if len(code3) > PAGE:
        raise ValueError(f'EXEC3 image {len(code3)} exceeds 1 page ({PAGE})')
    return code1.ljust(PAGE, b'\x00'), code2.ljust(PAGE, b'\x00'), code3.ljust(PAGE, b'\x00')


def build_frontend(llvm, work):
    out_dir = work / 'frontend'
    cmd = [
        sys.executable, str(ROOT / 'fenestra_z8.py'), 'build-module',
        str(ROOT / 'modules/af_assist/module.c'),
        '--id', MODULE,
        '--output-dir', str(out_dir),
        '--llvm-bin', str(llvm),
    ]
    subprocess.check_output(cmd, text=True, stderr=subprocess.STDOUT, timeout=60)
    wlm = out_dir / f'{MODULE}.wlm'
    if not wlm.is_file():
        raise ValueError(f'frontend build did not produce {wlm}')
    return wlm.read_bytes()


def build(stock_path, output, llvm, *, foundation_path=None, frontend_path=None):
    output = Path(output).resolve()
    if not output.is_relative_to(ROOT / 'build'):
        raise ValueError('output directory must be under build/')
    if output.exists():
        raise FileExistsError('new output directory required: ' + str(output))
    selectors = check_selector()
    stock = Path(stock_path).read_bytes()
    if sha(stock) != STOCK_SHA256:
        raise ValueError(f'stock MAIN sha256 mismatch: {sha(stock)}')
    if foundation_path is not None:
        foundation = foundation_gate(stock, foundation_path)
    else:
        foundation = stock
        if any(image_bytes(stock, ARENA_BEGIN, ARENA_END - ARENA_BEGIN)):
            raise ValueError('stock arena is not empty')

    work = output / 'native'
    work.mkdir(parents=True)
    try:
        exec_img, exec2_img, exec3_img = assemble_exec_page(llvm, work)
        data_buf = bytearray(PAGE)
        # Pre-populate Page 0x41 DoF/stock text rects at DATA_PAGE + 0x60..0x9f
        struct.pack_into('<4H4H4H4H4H4H', data_buf, 0x60,
            210, 338, 282, 362,  # +0x60: DoF elem[8] EVF (LEFT = dist)
            428, 630, 514, 658,  # +0x68: DoF elem[8] LCD (LEFT = dist)
            290, 338, 486, 362,  # +0x70: DoF elem[9] EVF (CENTER+RIGHT = DoF + dynamic spaces + mag)
            525, 630, 834, 658,  # +0x78: DoF elem[9] LCD (CENTER+RIGHT = DoF + dynamic spaces + mag)
            318, 338, 382, 362,  # +0x80: Stock elem[8] EVF (center)
            590, 630, 666, 658,  # +0x88: Stock elem[8] LCD (center)
        )
        data_img = bytes(data_buf)
        rec_exec = Patch(IMAGE, EXEC, SLOT, bytes(PAGE), exec_img)
        rec_data = Patch(IMAGE, WRITE, DATA_PAGE, bytes(PAGE), data_img)
        rec_exec2 = Patch(IMAGE, EXEC, SLOT2, bytes(PAGE), exec2_img)
        rec_exec3 = Patch(IMAGE, EXEC, SLOT3, bytes(PAGE), exec3_img)

        hooks = []
        hook_meta = []
        for name, va, expected_old, target_va in HOOK_SITES:
            actual = image_bytes(foundation, va, 4)
            if actual != expected_old:
                raise ValueError(f'hook {name} at {va:#x}: preimage {actual.hex()} != {expected_old.hex()}')
            new_word = branch_word(va, target_va)
            hooks.append(Patch(HOOK, INSTRUCTION, va, actual, new_word))
            hook_meta.append(dict(name=name, address=hex(va), target=hex(target_va),
                                  old=actual.hex(), new=new_word.hex()))

        patches = sorted([rec_exec, rec_data, rec_exec2, rec_exec3, *hooks], key=lambda p: (p.kind, p.address))
        for patch in patches:
            validate_record(patch, stock, foundation, candidate=foundation_path is not None)
        check_overlaps(patches)

        required = arena_profile()['requires_id']
        identity = hashlib.sha256(MODULE.encode() + b'\0' + b''.join(
            struct.pack('<IIQI', p.kind, p.flags, p.address, len(p.new)) + p.old + p.new for p in patches
        )).digest()
        capsule = encode(patches, int.from_bytes(identity[:8], 'little') or 1, required, ENTRY_VA)
        decoded = decode(capsule)
        measured = budget(patches, len(capsule))
        component = encode_component(MODULE, VERSION, SELECTOR, RANK,
                                     [dict(mask=SELECTOR, value=SELECTOR, capsule=capsule)],
                                     target=TARGET, requires_id=required)
        (work / f'{MODULE}.wnc').write_bytes(component)
        plan, meta = compose_components([component], target=TARGET, requires_id=required)
        if meta['entries'] != [ENTRY_VA] or meta['selection'] != SELECTOR:
            raise ValueError('composed plan metadata mismatch')
        (output / f'{MODULE}.fnc').write_bytes(plan)

        front = Path(frontend_path).read_bytes() if frontend_path else build_frontend(llvm, work)
        components = [component]
        locale_wnc = ROOT / 'build/locale_base/native/shared.locale.wnc'
        if locale_wnc.is_file():
            components.insert(0, locale_wnc.read_bytes())
        bundle = encode_bundle(front, MODULE, components, TARGET)
        parsed = decode_bundle(bundle, module_id=MODULE, target=TARGET)
        if parsed['frontend'] != front or [c['data'] for c in parsed['components']] != components:
            raise ValueError('bundle round-trip mismatch')
        wlm_out = output / f'{MODULE}.wlm'
        wlm_out.write_bytes(bundle)

        manifest = dict(
            schema=SCHEMA, module=MODULE, version=VERSION, selector=SELECTOR, rank=RANK,
            slot=hex(SLOT), data_page=hex(DATA_PAGE), limit=hex(LIMIT), entry=hex(ENTRY_VA),
            stock_sha256=STOCK_SHA256, requires_id=hex(required), selectors=selectors,
            records=dict(image=4, hook=len(hooks), total=len(decoded['patches'])),
            hooks=hook_meta, budget=measured,
            wlm=dict(file=wlm_out.name, bytes=len(bundle), sha256=sha(bundle)),
            physical_qualified=False,
        )
        (output / 'module.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
        return manifest
    except BaseException:
        shutil.rmtree(output, ignore_errors=True)
        raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock', type=Path, required=True, help='official Z8 C3.11 MAIN (stock_main.bi)')
    parser.add_argument('--foundation', type=Path, help='optional cold-retry3 foundation MAIN')
    parser.add_argument('--frontend', type=Path, help='optional prebuilt frontend .wlm')
    parser.add_argument('--out', type=Path, required=True, help='new output directory under build/')
    parser.add_argument('--llvm-bin', type=Path, default=default_llvm_bin())
    args = parser.parse_args()
    manifest = build(args.stock, args.out, args.llvm_bin,
                     foundation_path=args.foundation, frontend_path=args.frontend)
    print(json.dumps(manifest, indent=2))


if __name__ == '__main__':
    main()