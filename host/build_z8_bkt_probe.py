#!/usr/bin/env python3
"""Build the Z8 C3.11 bkt_probe Stage 1.5 WLM v4 telemetry & Arrival Gate probe."""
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
from z8_native_arena import ARENA_BEGIN, ARENA_END, arena_profile
from z8_native_capsule import (EXEC, HOOK, IMAGE, INSTRUCTION, V051_ARENA_PERMISSIONS, WRITE,
                               Patch, branch_word, decode, encode, sha)
from z8_native_profile import STOCK_SHA256
from z8_wlm_v051_validation import PEER_ARENA, budget, foundation_gate, image_bytes, validate_record

MODULE = 'bkt_probe'
VERSION = 1
SELECTOR = 1 << 12
RANK = 99
SLOT = 0x409D0000
DATA_PAGE = 0x409D1000
LIMIT = SLOT + 0x8000
PAGE = 4096
TARGET = bytes.fromhex(STOCK_SHA256)
SCHEMA = 'fenestra.bkt-probe-build/v1'

ENTRY_VA = 0x409D0000
SET_CFG_VA = 0x409D0100
LOG_VA = 0x409D0180
HOOK_CAP_STATE_VA = 0x409D0240
HOOK_494_VA = 0x409D0400
TIMER_CB_VA = 0x409D0500
HOOK_EVT_LOOP_VA = 0x409D0540
HOOK_REL_CTRL_VA = 0x409D0680
HOOK_LENS_CMD_VA = 0x409D0780
HOOK_LENS_CB_VA = 0x409D08C0
HOOK_UNLOCK_VA = 0x409D0A00
HOOK_FSM2_VA = 0x409D0B00
HOOK_ONVD_VA = 0x409D0C40

HOOK_SITES = (
    ('cap_state',     0x40F77004, bytes.fromhex('5f440071'), HOOK_CAP_STATE_VA),
    ('state0e_494',   0x40F77494, bytes.fromhex('885a84d2'), HOOK_494_VA),
    ('barrier_gate',  0x40F86B34, bytes.fromhex('1f013c6a'), HOOK_ONVD_VA),
    ('evt_loop',      0x40F6B470, bytes.fromhex('53010836'), HOOK_EVT_LOOP_VA),
    ('rel_ctrl',      0x40FDB664, bytes.fromhex('97ce80d2'), HOOK_REL_CTRL_VA),
    ('lens_cmd_ret',  0x4106B254, bytes.fromhex('60020012'), HOOK_LENS_CMD_VA),
    ('lens_cb_entry', 0x4106B260, bytes.fromhex('ffc300d1'), HOOK_LENS_CB_VA),
    ('lens_unlock',   0x41068A3C, bytes.fromhex('f37bbfa9'), HOOK_UNLOCK_VA),
    ('fsm2_state',    0x40F8A39C, bytes.fromhex('160300b9'), HOOK_FSM2_VA),
)

BITS = {'framing': 1, 'prores': 2, 'h265': 4, 'log_colour': 8, 'photo_tools': 16}
SHARED_SELECTORS = {'shared.locale': 2, 'shared.menu': 31, 'shared.quality': 6}
SLOTS = {
    'shared.movie': 0x408d0000, 'prores': 0x408e0000, 'h265': 0x408f0000,
    'log_colour': 0x40900000, 'framing': 0x40910000, 'photo_tools': 0x40920000,
    'shared.locale': 0x40930000, 'sp_af': 0x409B0000, 'af_assist': 0x409C0000,
}
PEER_SELECTORS = {
    'card_wav': 'build_z8_card_wav.py',
    'portrait_video': 'build_z8_portrait_video.py',
    'sp_af': 'build_z8_sp_af.py',
    'af_assist': 'build_z8_af_assist.py',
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
    src = ROOT / 'nativepacks/bkt_probe/bkt_probe.S'
    ld = ROOT / 'nativepacks/bkt_probe/bkt_probe.ld'
    obj = work / 'bkt_probe.o'
    elf = work / 'bkt_probe.elf'
    run_tool(llvm, 'clang', '--target=aarch64-none-elf', '-c', src, '-o', obj)
    run_tool(llvm, 'ld.lld', '-m', 'aarch64elf', '--no-dynamic-linker', '-T', ld, obj, '-o', elf)
    undef = run_tool(llvm, 'llvm-nm', '-u', elf).strip()
    if undef:
        raise ValueError(f'unresolved symbols: {undef}')
    syms = {parts[2]: int(parts[0], 16) for line in run_tool(llvm, 'llvm-nm', '-n', elf).splitlines()
            if len(parts := line.split()) == 3}
    expected = {
        'bkt_probe_init': ENTRY_VA,
        'bkt_probe_set_cfg': SET_CFG_VA,
        'bkt_probe_log': LOG_VA,
        'bkt_probe_hook_cap_state': HOOK_CAP_STATE_VA,
        'bkt_probe_hook_494': HOOK_494_VA,
        'bkt_probe_hook_onvd': HOOK_ONVD_VA,
        'bkt_probe_hook_rel_ctrl': HOOK_REL_CTRL_VA,
        'bkt_probe_hook_lens_cmd': HOOK_LENS_CMD_VA,
        'bkt_probe_hook_lens_cb': HOOK_LENS_CB_VA,
        'bkt_probe_hook_unlock': HOOK_UNLOCK_VA,
        'bkt_probe_hook_fsm2': HOOK_FSM2_VA,
        'bkt_probe_timer_cb': TIMER_CB_VA,
        'bkt_probe_hook_evt_loop': HOOK_EVT_LOOP_VA,
    }
    for name, addr in expected.items():
        if syms.get(name) != addr:
            raise ValueError(f'symbol {name} linked at {syms.get(name)} != {addr:#x}')
    raw_bin = work / 'exec.bin'
    run_tool(llvm, 'llvm-objcopy', '-O', 'binary', elf, raw_bin)
    code = raw_bin.read_bytes()
    if len(code) > PAGE:
        raise ValueError(f'EXEC image {len(code)} exceeds 1 page ({PAGE})')
    return code.ljust(PAGE, b'\x00')


def build_frontend(llvm, work):
    out_dir = work / 'frontend'
    cmd = [
        sys.executable, str(ROOT / 'fenestra_z8.py'), 'build-module',
        str(ROOT / 'modules/bkt_probe/module.c'),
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
        exec_img = assemble_exec_page(llvm, work)
        data_img = bytes(PAGE)
        rec_exec = Patch(IMAGE, EXEC, SLOT, bytes(PAGE), exec_img)
        rec_data = Patch(IMAGE, WRITE, DATA_PAGE, bytes(PAGE), data_img)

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

        patches = sorted([rec_exec, rec_data, *hooks], key=lambda p: (p.kind, p.address))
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
            records=dict(image=2, hook=len(hooks), total=len(decoded['patches'])),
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