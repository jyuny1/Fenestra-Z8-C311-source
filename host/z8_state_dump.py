"""Read-only diagnostic dump of Fenestra Z8 C3.11 runtime State over USB PTP.

Strictly read-only: only invokes Client.hello(), z8_status.read_status(), and
RtosDebug.read(). Never writes camera RAM, never runs RTOS shell commands, and
never invokes camera functions.

Usage:
    python3 Fenestra-Z8-C311-source/host/z8_state_dump.py
    python3 Fenestra-Z8-C311-source/host/z8_state_dump.py --json
"""
import argparse
import json
import struct
import sys
from pathlib import Path

HOST_DIR = Path(__file__).resolve().parent
if str(HOST_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_DIR))

from ptp_client import Client
from ptp_rtos import RtosDebug
from ptp_transport import open_native_transport, open_transport
from z8_status import read_status
import z8_ui_profile

CODE_BEGIN = 0x401A0000
CODE_END = 0x40200000
RAM_BEGIN = 0xA00000000
RAM_END = 0xA40000000
MAGIC_FZ8M = 0x465A384D  # 'FZ8M'
TAG_FXS8 = 0x46585338    # fx_z8_startup_metadata
TAG_FXCB = 0x46584342    # fx_z8_cold_bootstrap_metadata
TAG_FXCP = 0x46584350    # fx_native_capsule_metadata
TAG_FXR8 = 0x46585238    # fx_z8_resume_metadata
TAG_FXRD = 0x46585244    # fx_z8_resume_diagnostic_metadata

PAGE_BYTES = 96
PAGE_DESCRIPTOR_OFFSET = 80
DESCRIPTOR_BYTES = 64
READ_CHUNK = 1008

FX_RESULTS = [
    'FX_OK', 'FX_ARGUMENT', 'FX_STATE', 'FX_CAPABILITY', 'FX_BUDGET',
    'FX_BUSY', 'FX_STALE', 'FX_TIMEOUT', 'FX_IO', 'FX_BOUNDS',
    'FX_INTEGRITY', 'FX_CLOSE', 'FX_EMPTY', 'FX_INTERRUPTED',
]
COLD_PHASES = [
    'EMPTY', 'CLAIMED', 'WAITING', 'LOADING',
    'INSTALLING', 'READY', 'FAILED', 'CANCELLED',
]
STARTUP_PHASES = [
    'UNCHECKED', 'READY', 'ABNORMAL', 'IO_ERROR',
    'ARMED', 'RUNNING', 'FAULT', 'STOPPED',
]
CAPSULE_PHASES = [
    'EMPTY', 'VALIDATING', 'PREPARED', 'COMMITTING',
    'ROLLING_BACK', 'READY', 'FAILED', 'RETAINED', 'DISARMED',
]
RESUME_STAGES = [
    'QUEUED', 'STOP_DONE', 'STOP_ACK', 'GATE',
    'TICKET', 'GUI_MUTEX', 'MANAGER', 'NATIVE',
    'PHOTO', 'PUBLISH', 'DONE', 'BLOCKED',
]
CAPSULE_OPS = {0: 'COMMIT', 1: 'DISARM', 2: 'REARM'}
STORAGE_SLOTS = {0: 'none', 1: 'A:', 2: 'B:'}

# Sub-offsets inside FxZ8Capsules (verified against AArch64 LP64 headers)
CAP_CONTROL_STATUS = 320
CAP_CONTROL_UNREACHABLE = 408
CAP_STATUS_FIELDS = {
    'phase': 8,
    'error': 12,
    'rollback_error': 16,
    'failed_record': 20,
    'validated_records': 24,
    'applied_records': 28,
    'retained_records': 32,
    'image_records': 36,
}
CAP_TAIL_FIELDS = {
    'boot_attempted': 26372,
    'lock_held': 26376,
    'parked': 26380,
    'prepared': 26384,
    'error': 26388,
    'present': 26392,
    'operation': 26728,
    'entered': 26732,
    'revoked': 26736,
    'revoked_error': 26740,
    'unreachable_boot': 26744,
    'ingress_error': 26748,
    'ingress_busy': 26752,
    'composed_bytes': 26756,
}
STORAGE_PREFIX_OFFSET = 88
FROZEN_OFFSETS = {
    'native_count': 2264,
    'attempted': 2268,
    'prepared': 2272,
    'sealed': 2276,
    'error': 2280,
    'retained': 2284,
    'bytes': 2288,
}


def fx_name(code):
    if 0 <= code < len(FX_RESULTS):
        return f'{FX_RESULTS[code]} (E{code:02X})'
    return f'UNKNOWN (0x{code:x})'


def enum_name(table, value):
    if 0 <= value < len(table):
        return f'{table[value]} ({value})'
    return f'UNKNOWN ({value})'


def read_bytes(reader, address, count):
    out = bytearray()
    while len(out) < count:
        n = min(READ_CHUNK, count - len(out))
        out.extend(reader(address + len(out), n))
    return bytes(out)


def read_u32(reader, address):
    return struct.unpack('<I', read_bytes(reader, address, 4))[0]


def read_u64(reader, address):
    return struct.unpack('<Q', read_bytes(reader, address, 8))[0]


def scan_metadata(reader, code_begin=CODE_BEGIN, code_end=CODE_END):
    """Locate embedded fx_*_metadata tables directly in running firmware."""
    want = {'menu', 'install', 'startup', 'cold', 'capsule', 'resume', 'resume_diag'}
    found = {}
    tail = b''
    addr = code_begin
    while addr < code_end and len(found) < len(want):
        n = min(READ_CHUNK, code_end - addr)
        chunk = reader(addr, n)
        buf = tail + chunk
        base = addr - len(tail)
        # All metadata tables are 4-byte aligned uint32_t arrays.
        start_align = (-base) & 3
        limit = len(buf) - 64
        for pos in range(start_align, max(start_align, limit), 4):
            tag, ver = struct.unpack_from('<II', buf, pos)
            if tag == MAGIC_FZ8M and ver == 4 and 'menu' not in found:
                vals = struct.unpack_from('<14I', buf, pos)
                if 1024 <= vals[2] <= 262144 and vals[3] < 512:
                    found['menu'] = {
                        'state_size': vals[2], 'magic': vals[3], 'phase': vals[4],
                        'activation': vals[5], 'error': vals[6], 'modules': vals[7],
                    }
            elif tag == MAGIC_FZ8M and ver == 1 and 'install' not in found:
                vals = struct.unpack_from('<12I', buf, pos)
                if 1024 <= vals[2] <= 262144 and vals[3] == 0 and vals[4] == DESCRIPTOR_BYTES:
                    found['install'] = {
                        'state_size': vals[2], 'anchor': vals[3], 'setup': vals[4],
                        'installed': vals[5], 'installation': vals[6],
                        'shutdown': vals[7], 'error': vals[8],
                        'startup_shutdown': vals[9],
                    }
            elif tag == TAG_FXS8 and ver == 1 and 'startup' not in found:
                vals = struct.unpack_from('<9I', buf, pos)
                if vals[2] < 262144:
                    found['startup'] = {
                        'base': vals[2], 'phase': vals[3], 'desired': vals[4],
                        'error': vals[5], 'shutdown_done': vals[6],
                        'flag_known': vals[7], 'files_native_error': vals[8],
                    }
            elif tag == TAG_FXCB and ver == 1 and 'cold' not in found:
                vals = struct.unpack_from('<14I', buf, pos)
                if vals[3] == 20 and vals[2] < 262144:
                    found['cold'] = {
                        'base': vals[2], 'size': vals[3],
                        'phase': vals[4], 'error': vals[5],
                        'generation': vals[6], 'attempts': vals[7],
                        'storage_base': vals[8], 'storage_selected': vals[9],
                        'storage_native_error': vals[10], 'storage_attempts': vals[11],
                        'storage_latched_error': vals[12], 'retries': vals[13],
                    }
            elif tag == TAG_FXCP and ver == 1 and 'capsule' not in found:
                vals = struct.unpack_from('<8I', buf, pos)
                if vals[3] >= 416 and vals[2] < 262144:
                    found['capsule'] = {
                        'base': vals[2], 'size': vals[3],
                        'control': vals[4], 'registry': vals[5],
                        'error': vals[6], 'present': vals[7],
                    }
            elif tag == TAG_FXR8 and ver == 1 and 'resume' not in found:
                vals = struct.unpack_from('<11I', buf, pos)
                if vals[2] < 262144:
                    found['resume'] = {
                        'resume_requested': vals[2], 'resume_count': vals[3],
                        'last_system_event': vals[4], 'runtime_generation': vals[5],
                        'stop_sequence': vals[6], 'resume_gui_page': vals[7],
                        'resume_gui_runs': vals[8], 'resume_gui_result': vals[9],
                        'ui_resume_pending': vals[10],
                    }
            elif tag == TAG_FXRD and ver == 1 and 'resume_diag' not in found:
                vals = struct.unpack_from('<6I', buf, pos)
                if 1024 <= vals[2] <= 262144 and vals[4] == 8:
                    found['resume_diag'] = {
                        'state_size': vals[2], 'resume_diagnostic': vals[3],
                    }
        tail = buf[-64:]
        addr += n
    return found


def locate_state(reader, state_size=65536, magic_offset=128, setup_offset=DESCRIPTOR_BYTES):
    """Replicate menu.c:owner() read-only to find State * in RAM."""
    profile = z8_ui_profile.PROFILE
    page_roots = profile['native_pages']['page_roots']
    setup = profile['setup']
    root = read_u64(reader, page_roots + 2 * 8)
    if not root:
        return None, {'reason': 'group 2 page root is null', 'page_roots': hex(page_roots)}
    page_addr = root + (setup['id'] & 0xFFFF) * PAGE_BYTES
    pointer = read_u64(reader, page_addr + PAGE_DESCRIPTOR_OFFSET)
    info = {
        'page_roots': hex(page_roots),
        'group2_root': hex(root),
        'setup_page': hex(page_addr),
        'descriptor_ptr': hex(pointer),
        'stock_descriptor': hex(setup['descriptor']),
    }
    if pointer == setup['descriptor']:
        info['reason'] = 'setup page still points to stock descriptor (Fenestra not installed)'
        return None, info
    if pointer & 7:
        info['reason'] = 'unaligned descriptor pointer'
        return None, info
    for active, off in ((0, 0), (1, setup_offset)):
        cand = pointer - off
        if cand < RAM_BEGIN or cand > RAM_END - state_size:
            continue
        desc = read_bytes(reader, cand, 32)
        _, _, header, rows, events = struct.unpack('<IIQQQ', desc)
        magic = read_u32(reader, cand + magic_offset)
        if (magic == MAGIC_FZ8M and header == setup['header'] and
                rows == setup['rows'] and events == setup['events']):
            info['active_descriptor'] = bool(active)
            info['state_address'] = hex(cand)
            return cand, info
    info['reason'] = 'magic/anchor verification failed'
    return None, info


def collect_state(reader, code_begin=CODE_BEGIN, code_end=CODE_END):
    meta = scan_metadata(reader, code_begin, code_end)
    state_size = meta.get('install', meta.get('menu', {})).get('state_size', 65536)
    magic_off = meta.get('menu', {}).get('magic', 128)
    setup_off = meta.get('install', {}).get('setup', DESCRIPTOR_BYTES)
    state_addr, loc = locate_state(reader, state_size, magic_off, setup_off)
    report = {'location': loc, 'metadata_found': sorted(meta.keys())}
    if state_addr is None:
        return report

    def u32(off):
        return read_u32(reader, state_addr + off)

    def u64(off):
        return read_u64(reader, state_addr + off)

    if 'menu' in meta:
        m = meta['menu']
        core = {
            'activation': u32(m['activation']),
            'phase': u32(m['phase']),
            'error': u32(m['error']),
            'error_name': fx_name(u32(m['error'])),
            'modules': u32(m['modules']),
        }
        if 'install' in meta:
            ins = meta['install']
            core['installed'] = u32(ins['installed'])
            core['installation'] = u32(ins['installation'])
            core['shutdown'] = u32(ins['shutdown'])
            core['startup_shutdown'] = u32(ins['startup_shutdown'])
        report['state'] = core

    if 'cold' in meta:
        c = meta['cold']
        cb = c['base']
        cold_phase = u32(cb + c['phase'])
        cold_error = u32(cb + c['error'])
        report['cold_bootstrap'] = {
            'phase': cold_phase,
            'phase_name': enum_name(COLD_PHASES, cold_phase),
            'error': cold_error,
            'error_name': fx_name(cold_error),
            'generation': u32(cb + c['generation']),
            'attempts': u32(cb + c['attempts']),
            'retries': u32(cb + c['retries']),
        }
        if 'state' in report and report['state']['error']:
            e = report['state']['error']
            report['banner'] = f'Card error E{e:02X} B{cold_phase}'
        elif cold_error:
            report['banner'] = f'Card error E{cold_error:02X} B{cold_phase}'

        sb = c['storage_base']
        sel = u32(sb + c['storage_selected'])
        nat_err = u32(sb + c['storage_native_error'])
        lat_err = u32(sb + c['storage_latched_error'])
        raw_prefix = read_bytes(reader, state_addr + sb + STORAGE_PREFIX_OFFSET, 16)
        prefix = raw_prefix.split(b'\x00', 1)[0].decode('ascii', errors='replace')
        report['storage'] = {
            'selected': sel,
            'slot': STORAGE_SLOTS.get(sel, f'unknown({sel})'),
            'prefix': prefix,
            'attempts': u32(sb + c['storage_attempts']),
            'native_error': f'0x{nat_err:08x}',
            'latched_error': lat_err,
            'latched_error_name': fx_name(lat_err),
        }

        # FxFrozenModules immediately follows FxColdBootstrap (align 8)
        fm_base = (cb + c['size'] + 7) & ~7
        nc = u32(fm_base + FROZEN_OFFSETS['native_count'])
        if nc <= 32:
            fm_err = u32(fm_base + FROZEN_OFFSETS['error'])
            report['frozen_modules'] = {
                'native_count': nc,
                'attempted': u32(fm_base + FROZEN_OFFSETS['attempted']),
                'prepared': u32(fm_base + FROZEN_OFFSETS['prepared']),
                'sealed': u32(fm_base + FROZEN_OFFSETS['sealed']),
                'error': fm_err,
                'error_name': fx_name(fm_err),
                'retained': u32(fm_base + FROZEN_OFFSETS['retained']),
                'bytes': u32(fm_base + FROZEN_OFFSETS['bytes']),
            }

    if 'startup' in meta:
        st = meta['startup']
        sb = st['base']
        sp = u32(sb + st['phase'])
        se = u32(sb + st['error'])
        fne = u32(st['files_native_error'])
        report['startup'] = {
            'phase': sp,
            'phase_name': enum_name(STARTUP_PHASES, sp),
            'desired': u32(sb + st['desired']),
            'error': se,
            'error_name': fx_name(se),
            'shutdown_done': u32(sb + st['shutdown_done']),
            'flag_known': u32(sb + st['flag_known']),
            'files_native_error': f'0x{fne:08x}',
        }

    if 'capsule' in meta:
        cp = meta['capsule']
        cb = cp['base']
        cap_err = u32(cb + cp['error'])
        cap = {
            'size': cp['size'],
            'error': cap_err,
            'error_name': fx_name(cap_err),
            'present': u32(cb + cp['present']),
        }
        ctrl_base = cb + cp['control']
        st_base = ctrl_base + CAP_CONTROL_STATUS
        cphase = u32(st_base + CAP_STATUS_FIELDS['phase'])
        cerr = u32(st_base + CAP_STATUS_FIELDS['error'])
        rerr = u32(st_base + CAP_STATUS_FIELDS['rollback_error'])
        cap['control_status'] = {
            'phase': cphase,
            'phase_name': enum_name(CAPSULE_PHASES, cphase),
            'error': cerr,
            'error_name': fx_name(cerr),
            'rollback_error': rerr,
            'rollback_error_name': fx_name(rerr),
            'failed_record': u32(st_base + CAP_STATUS_FIELDS['failed_record']),
            'validated_records': u32(st_base + CAP_STATUS_FIELDS['validated_records']),
            'applied_records': u32(st_base + CAP_STATUS_FIELDS['applied_records']),
            'retained_records': u32(st_base + CAP_STATUS_FIELDS['retained_records']),
            'image_records': u32(st_base + CAP_STATUS_FIELDS['image_records']),
            'images_unreachable': u32(ctrl_base + CAP_CONTROL_UNREACHABLE),
        }
        if cp['size'] == 26792:
            for k, off in CAP_TAIL_FIELDS.items():
                if k not in ('error', 'present'):
                    val = u32(cb + off)
                    cap[k] = val
            cap['operation_name'] = CAPSULE_OPS.get(cap['operation'], f'unknown({cap["operation"]})')
            cap['revoked_error_name'] = fx_name(cap['revoked_error'])
            cap['ingress_error_name'] = fx_name(cap['ingress_error'])
        report['capsules'] = cap

    if 'resume' in meta:
        r = meta['resume']
        res = {
            'resume_requested': u32(r['resume_requested']),
            'resume_count': u32(r['resume_count']),
            'last_system_event': f'0x{u32(r["last_system_event"]):08x}',
            'runtime_generation': u32(r['runtime_generation']),
            'stop_sequence': u32(r['stop_sequence']),
            'resume_gui_page': u32(r['resume_gui_page']),
            'resume_gui_runs': u32(r['resume_gui_runs']),
            'resume_gui_result': f'0x{u64(r["resume_gui_result"]):016x}',
            'ui_resume_pending': u32(r['ui_resume_pending']),
        }
        if 'resume_diag' in meta:
            word = u64(meta['resume_diag']['resume_diagnostic'])
            stage = (word >> 32) & 0xFFFFFFFF
            err = word & 0xFFFFFFFF
            res['resume_diagnostic'] = {
                'raw': f'0x{word:016x}',
                'stage': stage,
                'stage_name': enum_name(RESUME_STAGES, stage),
                'error': err,
                'error_name': fx_name(err),
                'label': f'Resuming R{stage:X} E{err:02X}',
            }
        report['resume'] = res

    return report


def format_report(status, report):
    lines = []
    if status:
        lines.append(
            f"Device: {status['model']} {status['firmware']} "
            f"(active={status['fenestra_active']}, build={status['build_identity']})"
        )
    loc = report['location']
    if 'state_address' not in loc:
        lines.append(f"State: NOT FOUND ({loc.get('reason', 'unknown')})")
        lines.append(f"  descriptor_ptr={loc.get('descriptor_ptr')} stock={loc.get('stock_descriptor')}")
        return '\n'.join(lines)

    lines.append(
        f"State @ {loc['state_address']} "
        f"(active_descriptor={loc['active_descriptor']}, metadata={','.join(report['metadata_found'])})"
    )
    if 'banner' in report:
        lines.append(f"Banner: {report['banner']}")
    if 'state' in report:
        s = report['state']
        lines.append(
            f"Core: installed={s.get('installed')} installation={s.get('installation')} "
            f"activation={s['activation']} phase={s['phase']} error={s['error_name']} "
            f"shutdown={s.get('shutdown')}/{s.get('startup_shutdown')} modules={s['modules']}"
        )
    if 'cold_bootstrap' in report:
        c = report['cold_bootstrap']
        lines.append(
            f"ColdBootstrap: phase={c['phase_name']} error={c['error_name']} "
            f"gen={c['generation']} attempts={c['attempts']} retries={c['retries']}"
        )
    if 'storage' in report:
        st = report['storage']
        lines.append(
            f"Storage: slot={st['slot']} prefix={st['prefix']!r} attempts={st['attempts']} "
            f"native_error={st['native_error']} latched={st['latched_error_name']}"
        )
    if 'startup' in report:
        su = report['startup']
        lines.append(
            f"Startup: phase={su['phase_name']} desired={su['desired']} error={su['error_name']} "
            f"shutdown_done={su['shutdown_done']} flag_known={su['flag_known']} "
            f"files_native_error={su['files_native_error']}"
        )
    if 'frozen_modules' in report:
        fm = report['frozen_modules']
        lines.append(
            f"FrozenModules: count={fm['native_count']} attempted={fm['attempted']} "
            f"prepared={fm['prepared']} sealed={fm['sealed']} retained={fm['retained']} "
            f"bytes={fm['bytes']} error={fm['error_name']}"
        )
    if 'capsules' in report:
        cp = report['capsules']
        cs = cp['control_status']
        lines.append(
            f"Capsules: present={cp['present']} error={cp['error_name']} "
            f"boot_attempted={cp.get('boot_attempted')} prepared={cp.get('prepared')} "
            f"composed_bytes={cp.get('composed_bytes')} op={cp.get('operation_name')} "
            f"revoked={cp.get('revoked')} ingress_err={cp.get('ingress_error_name')}"
        )
        lines.append(
            f"  ControlStatus: phase={cs['phase_name']} error={cs['error_name']} "
            f"rollback={cs['rollback_error_name']} failed_rec={cs['failed_record']} "
            f"records(val/app/ret/img)={cs['validated_records']}/{cs['applied_records']}/"
            f"{cs['retained_records']}/{cs['image_records']} unreachable={cs['images_unreachable']}"
        )
    if 'resume' in report:
        r = report['resume']
        rd = r.get('resume_diagnostic', {})
        lines.append(
            f"Resume: req={r['resume_requested']} count={r['resume_count']} "
            f"gen={r['runtime_generation']} stop_seq={r['stop_sequence']} "
            f"last_ev={r['last_system_event']} ui_pending={r['ui_resume_pending']} "
            f"diag={rd.get('label', 'n/a')} ({rd.get('stage_name', 'n/a')})"
        )
    return '\n'.join(lines)


def main():
    p = argparse.ArgumentParser(description='Read-only Fenestra Z8 C3.11 runtime State dump')
    p.add_argument('--json', action='store_true', help='Output structured JSON')
    p.add_argument('--transport-env', action='store_true', help='Use FENESTRA_PTP_* transport env instead of native z8-c311')
    p.add_argument('--code-begin', type=lambda x: int(x, 0), default=CODE_BEGIN)
    p.add_argument('--code-end', type=lambda x: int(x, 0), default=CODE_END)
    args = p.parse_args()

    transport_cm = open_transport() if args.transport_env else open_native_transport('z8-c311')
    with transport_cm as transport:
        client = Client(transport)
        status = read_status(client)
        debug = RtosDebug(client)
        report = collect_state(debug.read, args.code_begin, args.code_end)

    if args.json:
        print(json.dumps({'status': status, 'report': report}, indent=2, ensure_ascii=False))
    else:
        print(format_report(status, report))


if __name__ == '__main__':
    main()