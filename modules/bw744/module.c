/* SPDX-License-Identifier: GPL-3.0-only */
/* Pure EL0 SDK Blackwater 744 (Bird) DRAM model hot-loader for Nikon Z8 C 3.11.
 * Reads <card>:\FENESTRA\bw744.bin (1,543,726 bytes = 0x178e2e) and writes it
 * into the live PCNNP 744 (Bird) body slot in DSP shared DRAM, with instant
 * ROM restore (0x423100b0) back to stock Bird 744.
 */
#include "fenestra_sdk.h"
#include "fenestra_machine.h"
#include "fenestra_file_sdk.h"
#include "bw_icons.h"

enum {
    BW_HDR_BYTES = 0xb0u,
    BW_BODY_BYTES = 0x178e2eu,
    BW_TOTAL_MIN = 0x178edeu,
    BW_NUM_PCNNP = 9u,
    BW_CHUNK_BYTES = 65536u,
    BW_READ_STEP = 640u,
    BW_BUF_ALLOC = 69632u, /* 64 KiB + 4 KiB alignment slack */
    BW_FINGERPRINT_OFF = 0x176c88u, /* 8-byte aligned inside Batch 112 weights */
    BW_HASH_TAIL_OFF = 0x178e20u,   /* 8-byte aligned tail inside body */
    BW_HASH_POINTS = 26u,           /* 0..23: idx*64K, 24: 0x176c88, 25: 0x178e20 */
    ICON_STOCK_ENTRIES = 6242u,     /* stock Z8 C 3.11 PNG icon count (0x1862) */
    ICON_MAX_ENTRIES = 8500u,
    ICON_ENTRY_BYTES = 24u,
    ICON_PNG_BASE = 204800u,        /* >= ICON_MAX_ENTRIES * 24 (204000) */
    ICON_BUF_ALLOC = 212992u,       /* 208 KiB: table + 64B pad + BW PNGs */
    ICACHE_RING_MAX = 512u,
    ICACHE_HUD_MAX = 128u
};

#define ADDR_LOAD_COUNT  UINT64_C(0xa02e901a8)
#define ADDR_DRAM_BASE   UINT64_C(0xa02e90120)
#define ADDR_LAYOUT_PTR  UINT64_C(0xa02e901a0)
#define ADDR_PCNNP_DESC  UINT64_C(0xa02813258)
#define ADDR_PCNNP_STAT  UINT64_C(0xa02813330)
#define ADDR_ICON_ROOT   UINT64_C(0xa02f2ab80)
#define ADDR_ICON_COUNT  UINT64_C(0xa0281cd58)
#define ADDR_ICACHE_RING UINT64_C(0xa02e8cff8) /* 300-entry ring decoded PNG cache */
#define ADDR_ICACHE_HUD  UINT64_C(0xa02e8d048) /* 40-entry pinned HUD PNG cache */
#define ADDR_HUD_PAGE3   UINT64_C(0xa0282ef68) /* Live View HUD page 3 (subj icon) */
#define ADDR_MEMCPY     UINT64_C(0x4127a900)
#define ROM_744         UINT64_C(0x42310000)
#define PTR_LO          UINT64_C(0xa00000000)
#define PTR_HI          UINT64_C(0xa80000000)
#define PCNNP_MAGIC_U64 UINT64_C(0x000000504e4e4350) /* "PCNNP\0\0\0" LE */
#define STOCK_FP_U64    UINT64_C(0xa163a1d825df267b) /* stock body+0x176c88 LE */

enum {
    ID_PAGE = 1u,
    ID_STATUS = 2u,
    ID_INFO = 3u,
    ID_LOAD_BW = 4u,
    ID_RESTORE_STOCK = 5u,
    ID_REPROBE = 6u
};

enum {
    BI_MEMORY = 0u,
    BI_MACHINE,
    BI_SCHEDULE,
    BI_FILES,
    BI_COUNT
};

static const char *const builtin_names[BI_COUNT] = {
    "core.memory",
    "core.machine",
    "core.schedule",
    "card.files"
};

static const uint8_t expected_744_body_hdr[16] = {
    0x80u, 0x40u, 0x00u, 0x70u, 0x80u, 0x44u, 0x3cu, 0x4cu,
    0x60u, 0x00u, 0x0cu, 0x20u, 0x00u, 0x00u, 0x00u, 0x00u
};

static const FxBindingInfo decl_memcpy = {
    .name = "bw744.memcpy",
    .kind = FX_BIND_FUNCTION,
    .abi = FX_CALL_U64_8,
    .version = 1u,
    .flags = 0u,
    .capabilities = FX_SDK_NATIVE,
    .bytes = 0u,
    .original = {
        0x20u, 0x00u, 0x80u, 0xf9u, 0x24u, 0x00u, 0x02u, 0x8bu,
        0x05u, 0x00u, 0x02u, 0x8bu, 0x5fu, 0x40u, 0x00u, 0xf1u
    },
    .address = ADDR_MEMCPY
};

enum {
    ST_CONFIGURE = 0u,
    ST_OPEN_BUILTIN,
    ST_VERIFY_PREFIX,
    ST_DECLARE,
    ST_OPEN_DECL,
    ST_ALLOC_BUF,
    ST_SCHED_TICKET,

    /* DRAM probe sequence (read-only) */
    ST_PROBE_LOAD_CNT,
    ST_PROBE_DRAM_BASE,
    ST_PROBE_LAYOUT_PTR,
    ST_PROBE_SEC_OFF,
    ST_PROBE_DESC_ROM,
    ST_PROBE_DESC_SIZE,
    ST_PROBE_STAT_FLAG,
    ST_PROBE_HDR_MAGIC,
    ST_PROBE_HDR_OFF,
    ST_PROBE_HDR_SIZE,
    ST_PROBE_FP,
    ST_PROBE_HASH,

    /* UI publish & event loop */
    ST_UI_PAGE,
    ST_UI_STATUS,
    ST_UI_INFO,
    ST_UI_LOAD_BW,
    ST_UI_RESTORE_STOCK,
    ST_UI_REPROBE,
    ST_POLL,
    ST_WAIT,

    /* Load bw744.bin from card */
    ST_LOAD_OPEN,
    ST_LOAD_SEEK_END,
    ST_LOAD_SEEK_SET,
    ST_LOAD_READ,
    ST_LOAD_MEM_WRITE,
    ST_LOAD_COPY_DRAM,
    ST_LOAD_CLEAN_DRAM,
    ST_LOAD_BARRIER,
    ST_LOAD_CLOSE,

    /* Restore stock 744 from ROM */
    ST_RESTORE_COPY_DRAM,
    ST_RESTORE_CLEAN_DRAM,
    ST_RESTORE_BARRIER,

    /* Dynamic Bird -> BW icon table swap */
    ST_ICON_READ_ROOT,
    ST_ICON_READ_COUNT,
    ST_ICON_ALLOC,
    ST_ICON_COPY_TBL,
    ST_ICON_WRITE_PNG,
    ST_ICON_PATCH_ENTRY,
    ST_ICON_CLEAN,
    ST_ICON_SET_BW,
    ST_ICON_BARRIER,
    ST_ICON_RESTORE_ROOT,
    ST_ICON_RESTORE_BARRIER,

    /* Decoded PNG cache eviction (ring 0xa02e8cff8 + HUD 0xa02e8d048) */
    ST_ICACHE_HEAD,
    ST_ICACHE_COUNT,
    ST_ICACHE_NODE_NEXT,
    ST_ICACHE_NODE_ELEM,
    ST_ICACHE_ELEM_ID,
    ST_ICACHE_ZAP,
    ST_ICACHE_BARRIER,

    /* Live View HUD page-3 subject-icon widget dirty mark */
    ST_HUD_READ_ELEMS,
    ST_HUD_READ_WIDGET,
    ST_HUD_READ_ID,
    ST_HUD_WRITE_DIRTY,
    ST_HUD_READ_PARENT,
    ST_HUD_WRITE_PARENT,
    ST_HUD_BARRIER
};

static struct {
    FxSdkClient client;
    uint32_t stage;
    uint32_t builtin_idx;
    uint32_t verify_byte;

    uint64_t builtins[BI_COUNT];
    uint64_t memcpy_binding;
    uint64_t mem_handle;
    uint64_t native_buf;
    uint32_t buf_base_off;
    uint64_t sched_ticket;

    uint32_t init_disabled;
    uint32_t files_disabled;
    uint32_t dram_ready;
    uint32_t is_bw_loaded;
    uint32_t ui_dirty;

    uint32_t rev_load;
    uint32_t rev_restore;
    uint32_t rev_reprobe;
    uint32_t pub_ctl[3];

    /* Probe scratch */
    uint32_t probe_load_cnt;
    uint64_t probe_dram_base;
    uint64_t probe_layout_ptr;
    uint32_t probe_sec_off;
    uint32_t probe_idx;
    uint32_t probe_running;
    uint32_t probe_cur_size;
    uint64_t probe_cur_rom;
    uint32_t slot744_idx;
    uint64_t dst744_hdr;
    uint64_t dst744_body;
    uint64_t fp_val;
    uint32_t hash_idx;
    uint32_t dram_hash;

    /* Load/restore state */
    uint64_t file_handle;
    uint32_t file_done;
    uint32_t chunk_filled;
    uint32_t chunk_dst_off;
    uint32_t last_read_len;
    uint8_t  read_tmp[BW_READ_STEP];
    uint32_t restore_off;
    uint32_t op_ms;
    uint64_t op_start_ms;
    uint32_t load_err_close;
    const char *status_err;

    /* Icon table swap state */
    uint64_t orig_icon_root;
    uint64_t icon_mem_handle;
    uint64_t icon_native_buf;
    uint32_t icon_base_off;
    uint32_t icon_entries;
    uint32_t icon_tbl_bytes;
    uint32_t icon_copy_off;
    uint32_t icon_idx;
    uint32_t icon_buf_ready;
    uint32_t icon_is_bw;

    /* PNG cache eviction + Live View HUD widget refresh state */
    uint32_t icache_list_idx;
    uint32_t icache_rem;
    uint32_t icache_zapped;
    uint64_t icache_head;
    uint64_t icache_node;
    uint64_t icache_next;
    uint64_t icache_elem;
    uint64_t hud_elems_ptr;
    uint64_t hud_widget;
    uint64_t hud_parent;
    uint32_t hud_elem_idx;
    uint32_t hud_dirtied;
} st;

static int is_dram_ptr(uint64_t p) {
    return (p >= PTR_LO && p < PTR_HI && (p & 7u) == 0u);
}

static int is_bird_icon_id(uint32_t id) {
    return id == 0x1682u || id == 0x1690u || id == 0x1691u || id == 0x1692u;
}

static uint64_t icache_list_addr(uint32_t idx) {
    return idx == 0u ? ADDR_ICACHE_RING : ADDR_ICACHE_HUD;
}

static void start_icache_inval(void) {
    st.icache_list_idx = 0u;
    st.icache_zapped = 0u;
    st.icache_head = 0u;
    st.icache_node = 0u;
    st.icache_next = 0u;
    st.icache_elem = 0u;
    st.icache_rem = 0u;
    st.hud_elems_ptr = 0u;
    st.hud_widget = 0u;
    st.hud_parent = 0u;
    st.hud_elem_idx = 2u;
    st.hud_dirtied = 0u;
    st.stage = ST_ICACHE_HEAD;
}

static void advance_icache_list(void) {
    if (++st.icache_list_idx < 2u) {
        st.stage = ST_ICACHE_HEAD;
    } else {
        st.stage = ST_ICACHE_BARRIER;
    }
}

static void advance_icache_node(void) {
    if (st.icache_rem == 0u || !is_dram_ptr(st.icache_next) || st.icache_next == st.icache_head) {
        advance_icache_list();
    } else {
        st.icache_node = st.icache_next;
        st.stage = ST_ICACHE_NODE_NEXT;
    }
}

static void advance_hud_elem(void) {
    if (++st.hud_elem_idx <= 3u) {
        st.stage = ST_HUD_READ_WIDGET;
    } else {
        st.stage = ST_HUD_BARRIER;
    }
}

static void copy_bytes(void *dst, const void *src, uint32_t bytes) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0u; i < bytes; ++i) d[i] = s[i];
}

static void zero_bytes(void *dst, uint32_t bytes) {
    uint8_t *d = (uint8_t *)dst;
    for (uint32_t i = 0u; i < bytes; ++i) d[i] = 0u;
}

static uint32_t append_str(char *out, uint32_t pos, uint32_t cap, const char *s) {
    uint32_t i = 0u;
    while (pos + 1u < cap && s[i]) out[pos++] = s[i++];
    out[pos] = '\0';
    return pos;
}

static uint32_t append_u32(char *out, uint32_t pos, uint32_t cap, uint32_t v) {
    char rev[10];
    uint32_t n = 0u;
    do { rev[n++] = (char)('0' + (int)(v % 10u)); v /= 10u; } while (v);
    while (n && pos + 1u < cap) out[pos++] = rev[--n];
    out[pos] = '\0';
    return pos;
}

static uint32_t append_hex_u64(char *out, uint32_t pos, uint32_t cap, uint64_t v) {
    static const char hex[] = "0123456789abcdef";
    pos = append_str(out, pos, cap, "0x");
    if (!v) return append_str(out, pos, cap, "0");
    char rev[16];
    uint32_t n = 0u;
    while (v) { rev[n++] = hex[v & 0xfu]; v >>= 4u; }
    while (n && pos + 1u < cap) out[pos++] = rev[--n];
    out[pos] = '\0';
    return pos;
}

static FxResult machine_read(const FxServiceModule *api, uint64_t addr, uint32_t bytes) {
    FxMachineRequest req = {.address = addr, .bytes = bytes};
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_MACHINE],
                           FX_MACHINE_READ, 0u, &req, (uint32_t)sizeof(req));
}

static FxResult machine_write(const FxServiceModule *api, uint64_t addr, uint32_t bytes, uint64_t value) {
    FxMachineRequest req = {.address = addr, .value = value, .bytes = bytes};
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_MACHINE],
                           FX_MACHINE_WRITE, 0u, &req, (uint32_t)sizeof(req));
}

static FxResult machine_clean(const FxServiceModule *api, uint64_t addr, uint32_t bytes) {
    FxMachineRequest req = {.address = addr, .bytes = bytes};
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_MACHINE],
                           FX_MACHINE_CLEAN_INVALIDATE, 0u, &req, (uint32_t)sizeof(req));
}

static FxResult machine_barrier(const FxServiceModule *api) {
    FxMachineRequest req = {0};
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_MACHINE],
                           FX_MACHINE_BARRIER, 0u, &req, (uint32_t)sizeof(req));
}

static FxResult call_memcpy(const FxServiceModule *api, uint64_t dst, uint64_t src, uint32_t len) {
    uint64_t args[8] = {dst, src, (uint64_t)len, 0u, 0u, 0u, 0u, 0u};
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.memcpy_binding,
                           0u, 0u, args, (uint32_t)sizeof(args));
}

static FxResult mem_write_chunk(const FxServiceModule *api, uint32_t off, const uint8_t *src, uint32_t bytes) {
    uint8_t buf[sizeof(FxMemoryRequest) + BW_READ_STEP];
    FxMemoryRequest req = {.handle = st.mem_handle, .bytes = bytes, .offset = st.buf_base_off + off};
    copy_bytes(buf, &req, (uint32_t)sizeof(req));
    copy_bytes(buf + sizeof(req), src, bytes);
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_MEMORY],
                           FX_MEMORY_WRITE, 0u, buf, (uint32_t)sizeof(req) + bytes);
}

static FxResult mem_write_icon(const FxServiceModule *api, uint32_t off, const uint8_t *src, uint32_t bytes) {
    uint8_t buf[sizeof(FxMemoryRequest) + BW_READ_STEP];
    FxMemoryRequest req = {.handle = st.icon_mem_handle, .bytes = bytes, .offset = st.icon_base_off + off};
    copy_bytes(buf, &req, (uint32_t)sizeof(req));
    copy_bytes(buf + sizeof(req), src, bytes);
    return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_MEMORY],
                           FX_MEMORY_WRITE, 0u, buf, (uint32_t)sizeof(req) + bytes);
}

static uint32_t ui_ctl_state(uint32_t id) {
    uint32_t s = 1u;
    if (id == ID_LOAD_BW) {
        if (!st.init_disabled && !st.files_disabled && st.dram_ready) s |= 2u;
    } else if (id == ID_RESTORE_STOCK) {
        if (!st.init_disabled && st.dram_ready) s |= 2u;
    } else if (id == ID_REPROBE) {
        if (!st.init_disabled) s |= 2u;
    }
    return s;
}

static uint32_t next_ui_stage(uint32_t first_id) {
    for (uint32_t id = first_id; id <= ID_REPROBE; ++id) {
        if (st.pub_ctl[id - ID_LOAD_BW] != ui_ctl_state(id)) {
            return ST_UI_PAGE + (id - ID_PAGE);
        }
    }
    st.ui_dirty = 0u;
    return ST_POLL;
}

static void format_status_text(char out[FX_UI_TEXT]) {
    uint32_t p = 0u;
    zero_bytes(out, FX_UI_TEXT);
    if (st.init_disabled) {
        p = append_str(out, p, FX_UI_TEXT, "DISABLED:");
        append_str(out, p, FX_UI_TEXT, st.status_err ? st.status_err : "Init err");
        return;
    }
    if (st.status_err) {
        p = append_str(out, p, FX_UI_TEXT, "ERR:");
        append_str(out, p, FX_UI_TEXT, st.status_err);
        return;
    }
    if (!st.dram_ready) {
        append_str(out, p, FX_UI_TEXT, "744 NOT READY");
        return;
    }
    p = append_str(out, p, FX_UI_TEXT, st.is_bw_loaded ? (st.icon_is_bw ? "BW+ICO" : "BW LOADED") : "STOCK 744");
    if (st.icache_zapped) {
        p = append_str(out, p, FX_UI_TEXT, " z");
        p = append_u32(out, p, FX_UI_TEXT, st.icache_zapped);
    }
    if (st.op_ms) {
        p = append_str(out, p, FX_UI_TEXT, " (");
        p = append_u32(out, p, FX_UI_TEXT, st.op_ms);
        append_str(out, p, FX_UI_TEXT, "ms)");
    }
}

static void format_info_text(char out[FX_UI_TEXT]) {
    uint32_t p = 0u;
    zero_bytes(out, FX_UI_TEXT);
    if (!st.dram_ready) {
        p = append_str(out, p, FX_UI_TEXT, "cnt=");
        p = append_u32(out, p, FX_UI_TEXT, st.probe_load_cnt);
        p = append_str(out, p, FX_UI_TEXT, " base=");
        append_hex_u64(out, p, FX_UI_TEXT, st.probe_dram_base);
        return;
    }
    p = append_str(out, p, FX_UI_TEXT, "h=");
    static const char hx[] = "0123456789abcdef";
    for (int s = 28; s >= 0 && p + 1u < FX_UI_TEXT; s -= 4) out[p++] = hx[(st.dram_hash >> s) & 0xfu];
    out[p] = '\0';
    p = append_str(out, p, FX_UI_TEXT, " ");
    append_hex_u64(out, p, FX_UI_TEXT, st.dst744_body);
}

static void fail_init(const char *reason) {
    st.init_disabled = 1u;
    st.status_err = reason;
    st.stage = st.builtins[BI_SCHEDULE] ? ST_SCHED_TICKET : ST_UI_PAGE;
}

static void start_probe(void) {
    st.dram_ready = 0u;
    st.probe_idx = 0u;
    st.probe_running = 0u;
    st.dst744_hdr = 0u;
    st.dst744_body = 0u;
    st.stage = ST_PROBE_LOAD_CNT;
}

static void fail_probe(const char *reason) {
    st.dram_ready = 0u;
    st.status_err = reason;
    st.ui_dirty = 1u;
    st.stage = st.pub_ctl[0] ? ST_UI_STATUS : ST_UI_PAGE;
}

static void fail_load(const char *reason) {
    st.status_err = reason;
    st.load_err_close = 1u;
    if (st.file_handle) {
        st.stage = ST_LOAD_CLOSE;
    } else {
        st.ui_dirty = 1u;
        st.stage = ST_UI_STATUS;
    }
}

static FxResult handle_reply(const FxServiceModule *api, const FxServiceReply *r) {
    if (r->result == FX_BUSY) return FX_OK;

    switch (st.stage) {
    case ST_CONFIGURE:
        if (r->result != FX_OK && r->result != FX_STATE) return (FxResult)r->result;
        st.builtin_idx = 0u;
        st.stage = ST_OPEN_BUILTIN;
        return FX_OK;

    case ST_OPEN_BUILTIN:
        if (r->result != FX_OK || !r->value[0] ||
            r->value[1] != FX_BIND_DEVICE || r->value[2] != FX_CALL_DEVICE) {
            if (st.builtin_idx == BI_FILES) {
                st.files_disabled = 1u;
            } else if (st.builtin_idx != BI_SCHEDULE) {
                fail_init("Core bind err");
                return FX_OK;
            }
        } else {
            st.builtins[st.builtin_idx] = r->value[0];
        }
        if (++st.builtin_idx == BI_COUNT) {
            st.verify_byte = 0u;
            st.stage = ST_VERIFY_PREFIX;
        }
        return FX_OK;

    case ST_VERIFY_PREFIX:
        if (r->result != FX_OK || r->value[0] != (uint64_t)decl_memcpy.original[st.verify_byte]) {
            fail_init("Prefix mismatch");
            return FX_OK;
        }
        if (++st.verify_byte == 16u) st.stage = ST_DECLARE;
        return FX_OK;

    case ST_DECLARE:
        if (r->result != FX_OK) { fail_init("Declare err"); return FX_OK; }
        st.stage = ST_OPEN_DECL;
        return FX_OK;

    case ST_OPEN_DECL:
        if (r->result != FX_OK || !r->value[0]) { fail_init("Open decl err"); return FX_OK; }
        st.memcpy_binding = r->value[0];
        st.stage = ST_ALLOC_BUF;
        return FX_OK;

    case ST_ALLOC_BUF: {
        if (r->result != FX_OK || !r->value[0] || !r->value[1] || r->value[2] < BW_BUF_ALLOC) {
            fail_init("Alloc err");
            return FX_OK;
        }
        uint64_t raw = r->value[1];
        uint32_t pad = (uint32_t)((64u - (raw & 63u)) & 63u);
        st.mem_handle = r->value[0];
        st.native_buf = raw + pad;
        st.buf_base_off = pad;
        st.stage = st.builtins[BI_SCHEDULE] ? ST_SCHED_TICKET : ST_PROBE_LOAD_CNT;
        return FX_OK;
    }

    case ST_SCHED_TICKET:
        if (r->result == FX_OK) st.sched_ticket = r->value[0];
        else st.builtins[BI_SCHEDULE] = 0u;
        if (st.init_disabled) st.stage = ST_UI_PAGE;
        else start_probe();
        return FX_OK;

    /* ---- Read-only DRAM 744 probe ---- */
    case ST_PROBE_LOAD_CNT:
        if (r->result != FX_OK) { fail_probe("LoadCnt rd err"); return FX_OK; }
        st.probe_load_cnt = (uint32_t)r->value[0];
        if (st.probe_load_cnt == 0u) { fail_probe("AI not loaded"); return FX_OK; }
        st.stage = ST_PROBE_DRAM_BASE;
        return FX_OK;

    case ST_PROBE_DRAM_BASE:
        if (r->result != FX_OK) { fail_probe("DramBase rd err"); return FX_OK; }
        st.probe_dram_base = r->value[0];
        if (st.probe_dram_base < PTR_LO || st.probe_dram_base >= PTR_HI) {
            fail_probe("Bad dram_base");
            return FX_OK;
        }
        st.stage = ST_PROBE_LAYOUT_PTR;
        return FX_OK;

    case ST_PROBE_LAYOUT_PTR:
        if (r->result != FX_OK) { fail_probe("Layout rd err"); return FX_OK; }
        st.probe_layout_ptr = r->value[0];
        if (st.probe_layout_ptr < PTR_LO || st.probe_layout_ptr >= PTR_HI) {
            fail_probe("Bad layout_ptr");
            return FX_OK;
        }
        st.stage = ST_PROBE_SEC_OFF;
        return FX_OK;

    case ST_PROBE_SEC_OFF:
        if (r->result != FX_OK) { fail_probe("SecOff rd err"); return FX_OK; }
        st.probe_sec_off = (uint32_t)r->value[0];
        st.probe_idx = 0u;
        st.probe_running = 0u;
        st.stage = ST_PROBE_DESC_ROM;
        return FX_OK;

    case ST_PROBE_DESC_ROM:
        if (r->result != FX_OK) { fail_probe("Desc rom err"); return FX_OK; }
        st.probe_cur_rom = r->value[0];
        st.stage = ST_PROBE_DESC_SIZE;
        return FX_OK;

    case ST_PROBE_DESC_SIZE:
        if (r->result != FX_OK) { fail_probe("Desc sz err"); return FX_OK; }
        st.probe_cur_size = (uint32_t)r->value[0];
        if (st.probe_cur_rom == ROM_744) {
            if (st.probe_cur_size < BW_TOTAL_MIN) { fail_probe("744 size small"); return FX_OK; }
            st.slot744_idx = st.probe_idx;
            st.dst744_hdr = st.probe_dram_base + (uint64_t)st.probe_sec_off + (uint64_t)st.probe_running;
            st.dst744_body = st.dst744_hdr + BW_HDR_BYTES;
            st.stage = ST_PROBE_STAT_FLAG;
            return FX_OK;
        }
        st.probe_running += st.probe_cur_size;
        if (++st.probe_idx >= BW_NUM_PCNNP) {
            fail_probe("744 not found");
            return FX_OK;
        }
        st.stage = ST_PROBE_DESC_ROM;
        return FX_OK;

    case ST_PROBE_STAT_FLAG:
        if (r->result != FX_OK) { fail_probe("Stat rd err"); return FX_OK; }
        if (r->value[0] == 0u) { fail_probe("744 flag=0"); return FX_OK; }
        st.stage = ST_PROBE_HDR_MAGIC;
        return FX_OK;

    case ST_PROBE_HDR_MAGIC:
        if (r->result != FX_OK || r->value[0] != PCNNP_MAGIC_U64) {
            fail_probe("Bad PCNNP hdr");
            return FX_OK;
        }
        st.stage = ST_PROBE_HDR_OFF;
        return FX_OK;

    case ST_PROBE_HDR_OFF:
        if (r->result != FX_OK || r->value[0] != (uint64_t)BW_HDR_BYTES) {
            fail_probe("Bad body_off");
            return FX_OK;
        }
        st.stage = ST_PROBE_HDR_SIZE;
        return FX_OK;

    case ST_PROBE_HDR_SIZE:
        if (r->result != FX_OK || r->value[0] != (uint64_t)BW_BODY_BYTES) {
            fail_probe("Bad body_sz");
            return FX_OK;
        }
        st.stage = ST_PROBE_FP;
        return FX_OK;

    case ST_PROBE_FP:
        if (r->result != FX_OK) { fail_probe("FP rd err"); return FX_OK; }
        st.fp_val = r->value[0];
        st.hash_idx = 0u;
        st.dram_hash = UINT32_C(0x811c9dc5);
        st.stage = ST_PROBE_HASH;
        return FX_OK;

    case ST_PROBE_HASH: {
        if (r->result != FX_OK) { fail_probe("Hash rd err"); return FX_OK; }
        uint64_t v = r->value[0];
        uint32_t h = st.dram_hash;
        for (uint32_t b = 0u; b < 8u; ++b) {
            h ^= (uint32_t)((v >> (8u * b)) & 0xffu);
            h *= UINT32_C(0x01000193);
        }
        st.dram_hash = h;
        if (++st.hash_idx < BW_HASH_POINTS) return FX_OK;
        st.dram_ready = 1u;
        st.is_bw_loaded = (st.fp_val != STOCK_FP_U64) ? 1u : 0u;
        st.status_err = 0;
        st.ui_dirty = 1u;
        st.stage = st.pub_ctl[0] ? ST_UI_STATUS : ST_UI_PAGE;
        return FX_OK;
    }

    /* ---- UI replies ---- */
    case ST_UI_PAGE:
        if (r->result != FX_OK) return (FxResult)r->result;
        st.stage = ST_UI_STATUS;
        return FX_OK;
    case ST_UI_STATUS:
        if (r->result != FX_OK) return (FxResult)r->result;
        st.stage = ST_UI_INFO;
        return FX_OK;
    case ST_UI_INFO:
        if (r->result != FX_OK) return (FxResult)r->result;
        st.stage = next_ui_stage(ID_LOAD_BW);
        return FX_OK;
    case ST_UI_LOAD_BW:
        if (r->result != FX_OK) return (FxResult)r->result;
        st.rev_load = (uint32_t)r->value[0];
        st.pub_ctl[0] = ui_ctl_state(ID_LOAD_BW);
        st.stage = next_ui_stage(ID_RESTORE_STOCK);
        return FX_OK;
    case ST_UI_RESTORE_STOCK:
        if (r->result != FX_OK) return (FxResult)r->result;
        st.rev_restore = (uint32_t)r->value[0];
        st.pub_ctl[1] = ui_ctl_state(ID_RESTORE_STOCK);
        st.stage = next_ui_stage(ID_REPROBE);
        return FX_OK;
    case ST_UI_REPROBE:
        if (r->result != FX_OK) return (FxResult)r->result;
        st.rev_reprobe = (uint32_t)r->value[0];
        st.pub_ctl[2] = ui_ctl_state(ID_REPROBE);
        st.stage = next_ui_stage(ID_REPROBE + 1u);
        return FX_OK;

    case ST_POLL:
        if (r->result == FX_OK) {
            if (r->bytes != sizeof(FxUiEvent)) return FX_INTEGRITY;
            FxUiEvent ev;
            copy_bytes(&ev, r->data, (uint32_t)sizeof(ev));
            if (ev.control == ID_LOAD_BW && ev.event == FX_INPUT_ACTIVATE &&
                ev.reserved == st.rev_load && !st.init_disabled && !st.files_disabled && st.dram_ready) {
                st.status_err = 0;
                st.file_handle = 0u;
                st.file_done = 0u;
                st.chunk_filled = 0u;
                st.chunk_dst_off = 0u;
                st.load_err_close = 0u;
                st.op_start_ms = api->time_ms;
                st.stage = ST_LOAD_OPEN;
                return FX_OK;
            }
            if (ev.control == ID_RESTORE_STOCK && ev.event == FX_INPUT_ACTIVATE &&
                ev.reserved == st.rev_restore && !st.init_disabled && st.dram_ready) {
                st.status_err = 0;
                st.restore_off = 0u;
                st.op_start_ms = api->time_ms;
                st.stage = ST_RESTORE_COPY_DRAM;
                return FX_OK;
            }
            if (ev.control == ID_REPROBE && ev.event == FX_INPUT_ACTIVATE &&
                ev.reserved == st.rev_reprobe && !st.init_disabled) {
                st.status_err = 0;
                st.op_ms = 0u;
                start_probe();
                return FX_OK;
            }
            return FX_OK;
        }
        if (r->result != FX_EMPTY) return (FxResult)r->result;
        if (st.ui_dirty) { st.stage = ST_UI_STATUS; return FX_OK; }
        if (st.builtins[BI_SCHEDULE]) { st.stage = ST_WAIT; return FX_OK; }
        return FX_OK;

    case ST_WAIT:
        if (r->result == FX_OK) st.sched_ticket = r->value[0];
        else st.builtins[BI_SCHEDULE] = 0u;
        st.stage = ST_POLL;
        return FX_OK;

    /* ---- Load bw744.bin from card ---- */
    case ST_LOAD_OPEN:
        if (r->result != FX_OK || !r->value[0]) { fail_load("Open bw744.bin err"); return FX_OK; }
        st.file_handle = r->value[0];
        st.stage = ST_LOAD_SEEK_END;
        return FX_OK;

    case ST_LOAD_SEEK_END:
        if (r->result != FX_OK) { fail_load("Seek end err"); return FX_OK; }
        if (r->value[0] != (uint64_t)BW_BODY_BYTES) { fail_load("Bad file size"); return FX_OK; }
        st.stage = ST_LOAD_SEEK_SET;
        return FX_OK;

    case ST_LOAD_SEEK_SET:
        if (r->result != FX_OK || r->value[0] != 0u) { fail_load("Seek 0 err"); return FX_OK; }
        st.file_done = 0u;
        st.chunk_filled = 0u;
        st.chunk_dst_off = 0u;
        st.stage = ST_LOAD_READ;
        return FX_OK;

    case ST_LOAD_READ: {
        if (r->result != FX_OK) { fail_load("File read err"); return FX_OK; }
        uint32_t got = (uint32_t)r->value[0];
        if (got == 0u || got > BW_READ_STEP || got != r->bytes) {
            fail_load("Short/bad read");
            return FX_OK;
        }
        if (st.file_done == 0u && st.chunk_filled == 0u) {
            if (got < 16u) { fail_load("Short hdr"); return FX_OK; }
            for (uint32_t i = 0u; i < 16u; ++i) {
                if (r->data[i] != expected_744_body_hdr[i]) {
                    fail_load("Bad 744 hdr");
                    return FX_OK;
                }
            }
        }
        copy_bytes(st.read_tmp, r->data, got);
        st.last_read_len = got;
        st.stage = ST_LOAD_MEM_WRITE;
        return FX_OK;
    }

    case ST_LOAD_MEM_WRITE:
        if (r->result != FX_OK) { fail_load("Mem wr err"); return FX_OK; }
        st.chunk_filled += st.last_read_len;
        st.file_done += st.last_read_len;
        if (st.chunk_filled >= BW_CHUNK_BYTES || st.file_done >= BW_BODY_BYTES) {
            st.stage = ST_LOAD_COPY_DRAM;
        } else {
            st.stage = ST_LOAD_READ;
        }
        return FX_OK;

    case ST_LOAD_COPY_DRAM:
        if (r->result != FX_OK) { fail_load("Memcpy err"); return FX_OK; }
        st.stage = ST_LOAD_CLEAN_DRAM;
        return FX_OK;

    case ST_LOAD_CLEAN_DRAM:
        if (r->result != FX_OK) { fail_load("Clean err"); return FX_OK; }
        st.chunk_dst_off += st.chunk_filled;
        st.chunk_filled = 0u;
        if (st.file_done < BW_BODY_BYTES) {
            st.stage = ST_LOAD_READ;
        } else {
            st.stage = ST_LOAD_BARRIER;
        }
        return FX_OK;

    case ST_LOAD_BARRIER:
        if (r->result != FX_OK) { fail_load("Barrier err"); return FX_OK; }
        st.stage = ST_LOAD_CLOSE;
        return FX_OK;

    case ST_LOAD_CLOSE:
        st.file_handle = 0u;
        if (st.load_err_close) {
            st.ui_dirty = 1u;
            st.stage = ST_UI_STATUS;
            return FX_OK;
        }
        st.stage = st.icon_buf_ready ? ST_ICON_SET_BW : ST_ICON_READ_ROOT;
        return FX_OK;

    /* ---- Restore Stock 744 from ROM ---- */
    case ST_RESTORE_COPY_DRAM:
        if (r->result != FX_OK) { st.status_err = "Restore cp err"; st.ui_dirty = 1u; st.stage = ST_UI_STATUS; return FX_OK; }
        st.stage = ST_RESTORE_CLEAN_DRAM;
        return FX_OK;

    case ST_RESTORE_CLEAN_DRAM: {
        if (r->result != FX_OK) { st.status_err = "Restore cln err"; st.ui_dirty = 1u; st.stage = ST_UI_STATUS; return FX_OK; }
        uint32_t rem = BW_BODY_BYTES - st.restore_off;
        uint32_t step = rem > BW_CHUNK_BYTES ? BW_CHUNK_BYTES : rem;
        st.restore_off += step;
        if (st.restore_off < BW_BODY_BYTES) {
            st.stage = ST_RESTORE_COPY_DRAM;
        } else {
            st.stage = ST_RESTORE_BARRIER;
        }
        return FX_OK;
    }

    case ST_RESTORE_BARRIER:
        if (r->result != FX_OK) { st.status_err = "Restore bar err"; st.ui_dirty = 1u; st.stage = ST_UI_STATUS; return FX_OK; }
        if (st.orig_icon_root) {
            st.stage = ST_ICON_RESTORE_ROOT;
            return FX_OK;
        }
        start_icache_inval();
        return FX_OK;

    /* ---- Dynamic Bird -> BW icon swap (best-effort; never breaks 744 load) ---- */
    case ST_ICON_READ_ROOT:
        if (r->result != FX_OK || !r->value[0]) {
            st.op_ms = (uint32_t)(api->time_ms - st.op_start_ms);
            st.stage = ST_PROBE_FP;
            return FX_OK;
        }
        st.orig_icon_root = r->value[0];
        st.stage = ST_ICON_READ_COUNT;
        return FX_OK;

    case ST_ICON_READ_COUNT: {
        uint32_t cnt = (r->result == FX_OK) ? (uint32_t)r->value[0] : 0u;
        if (cnt < 0x1693u || cnt > ICON_MAX_ENTRIES) cnt = ICON_STOCK_ENTRIES;
        st.icon_entries = cnt;
        st.icon_tbl_bytes = (st.icon_entries + 1u) * ICON_ENTRY_BYTES;
        st.stage = ST_ICON_ALLOC;
        return FX_OK;
    }

    case ST_ICON_ALLOC: {
        if (r->result != FX_OK || !r->value[0] || !r->value[1] || r->value[2] < ICON_BUF_ALLOC) {
            st.op_ms = (uint32_t)(api->time_ms - st.op_start_ms);
            st.stage = ST_PROBE_FP;
            return FX_OK;
        }
        uint64_t raw = r->value[1];
        uint32_t pad = (uint32_t)((64u - (raw & 63u)) & 63u);
        st.icon_mem_handle = r->value[0];
        st.icon_native_buf = raw + pad;
        st.icon_base_off = pad;
        st.icon_copy_off = 0u;
        st.stage = ST_ICON_COPY_TBL;
        return FX_OK;
    }

    case ST_ICON_COPY_TBL: {
        if (r->result != FX_OK) {
            st.op_ms = (uint32_t)(api->time_ms - st.op_start_ms);
            st.stage = ST_PROBE_FP;
            return FX_OK;
        }
        uint32_t rem = st.icon_tbl_bytes - st.icon_copy_off;
        uint32_t step = rem > BW_CHUNK_BYTES ? BW_CHUNK_BYTES : rem;
        st.icon_copy_off += step;
        if (st.icon_copy_off >= st.icon_tbl_bytes) {
            st.icon_idx = 0u;
            st.stage = ST_ICON_WRITE_PNG;
        }
        return FX_OK;
    }

    case ST_ICON_WRITE_PNG:
        if (r->result != FX_OK) {
            st.op_ms = (uint32_t)(api->time_ms - st.op_start_ms);
            st.stage = ST_PROBE_FP;
            return FX_OK;
        }
        if (++st.icon_idx >= 4u) {
            st.icon_idx = 0u;
            st.stage = ST_ICON_PATCH_ENTRY;
        }
        return FX_OK;

    case ST_ICON_PATCH_ENTRY:
        if (r->result != FX_OK) {
            st.op_ms = (uint32_t)(api->time_ms - st.op_start_ms);
            st.stage = ST_PROBE_FP;
            return FX_OK;
        }
        if (++st.icon_idx >= 4u) {
            st.stage = ST_ICON_CLEAN;
        }
        return FX_OK;

    case ST_ICON_CLEAN:
        if (r->result != FX_OK) {
            st.op_ms = (uint32_t)(api->time_ms - st.op_start_ms);
            st.stage = ST_PROBE_FP;
            return FX_OK;
        }
        st.icon_buf_ready = 1u;
        st.stage = ST_ICON_SET_BW;
        return FX_OK;

    case ST_ICON_SET_BW:
        if (r->result != FX_OK) {
            st.op_ms = (uint32_t)(api->time_ms - st.op_start_ms);
            st.stage = ST_PROBE_FP;
            return FX_OK;
        }
        st.stage = ST_ICON_BARRIER;
        return FX_OK;

    case ST_ICON_BARRIER:
        if (r->result == FX_OK) st.icon_is_bw = 1u;
        start_icache_inval();
        return FX_OK;

    case ST_ICON_RESTORE_ROOT:
        if (r->result != FX_OK) {
            start_icache_inval();
            return FX_OK;
        }
        st.stage = ST_ICON_RESTORE_BARRIER;
        return FX_OK;

    case ST_ICON_RESTORE_BARRIER:
        if (r->result == FX_OK) st.icon_is_bw = 0u;
        start_icache_inval();
        return FX_OK;

    /* ---- Evict cached Bird/BW PNG bitmaps in ring & pinned HUD caches ---- */
    case ST_ICACHE_HEAD:
        if (r->result != FX_OK || !is_dram_ptr(r->value[0])) {
            advance_icache_list();
            return FX_OK;
        }
        st.icache_head = r->value[0];
        st.icache_node = r->value[0];
        st.stage = ST_ICACHE_COUNT;
        return FX_OK;

    case ST_ICACHE_COUNT: {
        uint32_t cnt = (r->result == FX_OK) ? (uint32_t)r->value[0] : 0u;
        uint32_t cap = (st.icache_list_idx == 0u) ? ICACHE_RING_MAX : ICACHE_HUD_MAX;
        if (cnt == 0u) {
            advance_icache_list();
            return FX_OK;
        }
        st.icache_rem = cnt > cap ? cap : cnt;
        st.stage = ST_ICACHE_NODE_NEXT;
        return FX_OK;
    }

    case ST_ICACHE_NODE_NEXT:
        if (r->result != FX_OK) {
            advance_icache_list();
            return FX_OK;
        }
        st.icache_next = r->value[0];
        st.icache_rem--;
        st.stage = ST_ICACHE_NODE_ELEM;
        return FX_OK;

    case ST_ICACHE_NODE_ELEM:
        if (r->result != FX_OK || !is_dram_ptr(r->value[0])) {
            advance_icache_node();
            return FX_OK;
        }
        st.icache_elem = r->value[0];
        st.stage = ST_ICACHE_ELEM_ID;
        return FX_OK;

    case ST_ICACHE_ELEM_ID:
        if (r->result == FX_OK && is_bird_icon_id((uint32_t)r->value[0])) {
            st.stage = ST_ICACHE_ZAP;
            return FX_OK;
        }
        advance_icache_node();
        return FX_OK;

    case ST_ICACHE_ZAP:
        if (r->result == FX_OK) st.icache_zapped++;
        advance_icache_node();
        return FX_OK;

    case ST_ICACHE_BARRIER:
        st.stage = ST_HUD_READ_ELEMS;
        return FX_OK;

    /* ---- Mark Live View page-3 subject-icon widgets dirty for immediate redraw ---- */
    case ST_HUD_READ_ELEMS:
        if (r->result != FX_OK || !is_dram_ptr(r->value[0])) {
            st.op_ms = (uint32_t)(api->time_ms - st.op_start_ms);
            st.stage = ST_PROBE_FP;
            return FX_OK;
        }
        st.hud_elems_ptr = r->value[0];
        st.hud_elem_idx = 2u;
        st.stage = ST_HUD_READ_WIDGET;
        return FX_OK;

    case ST_HUD_READ_WIDGET:
        if (r->result != FX_OK || !is_dram_ptr(r->value[0])) {
            advance_hud_elem();
            return FX_OK;
        }
        st.hud_widget = r->value[0];
        st.stage = ST_HUD_READ_ID;
        return FX_OK;

    case ST_HUD_READ_ID: {
        uint32_t cid = (r->result == FX_OK) ? (uint32_t)r->value[0] : 0u;
        if (cid == 0x1690u || cid == 0x1691u) {
            st.stage = ST_HUD_WRITE_DIRTY;
            return FX_OK;
        }
        advance_hud_elem();
        return FX_OK;
    }

    case ST_HUD_WRITE_DIRTY:
        if (r->result == FX_OK) st.hud_dirtied++;
        st.stage = ST_HUD_READ_PARENT;
        return FX_OK;

    case ST_HUD_READ_PARENT:
        if (r->result == FX_OK && is_dram_ptr(r->value[0])) {
            st.hud_parent = r->value[0];
            st.stage = ST_HUD_WRITE_PARENT;
            return FX_OK;
        }
        advance_hud_elem();
        return FX_OK;

    case ST_HUD_WRITE_PARENT:
        advance_hud_elem();
        return FX_OK;

    case ST_HUD_BARRIER:
        st.op_ms = (uint32_t)(api->time_ms - st.op_start_ms);
        st.stage = ST_PROBE_FP;
        return FX_OK;

    default:
        return FX_STATE;
    }
}

static FxResult submit_next(const FxServiceModule *api) {
    switch (st.stage) {
    case ST_CONFIGURE:
        return fx_sdk_lifecycle(&st.client, api, FX_LIFE_CONFIGURE, FX_MODULE_EXTENSION);
    case ST_OPEN_BUILTIN:
        return fx_sdk_open(&st.client, api, builtin_names[st.builtin_idx], 1u);
    case ST_VERIFY_PREFIX:
        return machine_read(api, decl_memcpy.address + st.verify_byte, 1u);
    case ST_DECLARE:
        return fx_sdk_declare(&st.client, api, &decl_memcpy);
    case ST_OPEN_DECL:
        return fx_sdk_open(&st.client, api, decl_memcpy.name, 1u);
    case ST_ALLOC_BUF:
        return fx_sdk_memory_allocate(&st.client, api, st.builtins[BI_MEMORY], BW_BUF_ALLOC, 1u);
    case ST_SCHED_TICKET:
        return fx_sdk_wait(&st.client, api, st.builtins[BI_SCHEDULE], 0u, 0u);

    case ST_PROBE_LOAD_CNT:
        return machine_read(api, ADDR_LOAD_COUNT, 4u);
    case ST_PROBE_DRAM_BASE:
        return machine_read(api, ADDR_DRAM_BASE, 8u);
    case ST_PROBE_LAYOUT_PTR:
        return machine_read(api, ADDR_LAYOUT_PTR, 8u);
    case ST_PROBE_SEC_OFF:
        return machine_read(api, st.probe_layout_ptr + 0x80u, 4u);
    case ST_PROBE_DESC_ROM:
        return machine_read(api, ADDR_PCNNP_DESC + (uint64_t)st.probe_idx * 0x18u, 8u);
    case ST_PROBE_DESC_SIZE:
        return machine_read(api, ADDR_PCNNP_DESC + (uint64_t)st.probe_idx * 0x18u + 0x10u, 4u);
    case ST_PROBE_STAT_FLAG:
        return machine_read(api, ADDR_PCNNP_STAT + (uint64_t)st.slot744_idx * 0x14u + 0x10u, 4u);
    case ST_PROBE_HDR_MAGIC:
        return machine_read(api, st.dst744_hdr, 8u);
    case ST_PROBE_HDR_OFF:
        return machine_read(api, st.dst744_hdr + 0x18u, 8u);
    case ST_PROBE_HDR_SIZE:
        return machine_read(api, st.dst744_hdr + 0x20u, 8u);
    case ST_PROBE_FP:
        return machine_read(api, st.dst744_body + BW_FINGERPRINT_OFF, 8u);
    case ST_PROBE_HASH: {
        uint64_t off;
        if (st.hash_idx < 24u) {
            off = (uint64_t)st.hash_idx * 0x10000u;
        } else if (st.hash_idx == 24u) {
            off = (uint64_t)BW_FINGERPRINT_OFF;
        } else {
            off = (uint64_t)BW_HASH_TAIL_OFF;
        }
        return machine_read(api, st.dst744_body + off, 8u);
    }

    case ST_UI_PAGE:
    case ST_UI_STATUS:
    case ST_UI_INFO:
    case ST_UI_LOAD_BW:
    case ST_UI_RESTORE_STOCK:
    case ST_UI_REPROBE: {
        uint32_t id = (st.stage - ST_UI_PAGE) + ID_PAGE;
        FxUiControl c;
        zero_bytes(&c, (uint32_t)sizeof(c));
        c.abi = FX_PLATFORM_ABI;
        c.bytes = (uint32_t)sizeof(c);
        c.id = id;
        c.parent = id == ID_PAGE ? 0u : ID_PAGE;
        c.flags = FX_UI_VISIBLE;
        if (id == ID_PAGE) {
            c.kind = FX_UI_PAGE;
            c.flags |= FX_UI_ENABLED;
            append_str(c.label, 0u, FX_UI_TEXT, "BW 744 Bird AF");
        } else if (id == ID_STATUS) {
            c.kind = FX_UI_ACTION;
            append_str(c.label, 0u, FX_UI_TEXT, "Status");
            format_status_text(c.text);
        } else if (id == ID_INFO) {
            c.kind = FX_UI_ACTION;
            append_str(c.label, 0u, FX_UI_TEXT, "744 DRAM");
            format_info_text(c.text);
        } else if (id == ID_LOAD_BW) {
            c.kind = FX_UI_ACTION;
            if (ui_ctl_state(id) & 2u) c.flags |= FX_UI_ENABLED;
            append_str(c.label, 0u, FX_UI_TEXT, "Load bw744.bin");
            append_str(c.text, 0u, FX_UI_TEXT, "\\FENESTRA\\bw744.bin");
        } else if (id == ID_RESTORE_STOCK) {
            c.kind = FX_UI_ACTION;
            if (ui_ctl_state(id) & 2u) c.flags |= FX_UI_ENABLED;
            append_str(c.label, 0u, FX_UI_TEXT, "Restore Stock 744");
            append_str(c.text, 0u, FX_UI_TEXT, "From ROM");
        } else {
            c.kind = FX_UI_ACTION;
            if (ui_ctl_state(id) & 2u) c.flags |= FX_UI_ENABLED;
            append_str(c.label, 0u, FX_UI_TEXT, "Re-probe DRAM");
        }
        return fx_sdk_ui(&st.client, api, &c);
    }

    case ST_POLL:
        return fx_sdk_events(&st.client, api);

    case ST_WAIT:
        return fx_sdk_wait(&st.client, api, st.builtins[BI_SCHEDULE], st.sched_ticket, UINT32_MAX);

    case ST_LOAD_OPEN: {
        FxFileRequest req;
        zero_bytes(&req, (uint32_t)sizeof(req));
        req.mode = FX_FILE_READ_ONLY;
        append_str(req.name, 0u, (uint32_t)sizeof(req.name), "bw744.bin");
        return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_FILES],
                               FX_FILE_OPEN, 0u, &req, (uint32_t)sizeof(req));
    }

    case ST_LOAD_SEEK_END:
        return fx_sdk_file_seek(&st.client, api, st.builtins[BI_FILES], st.file_handle, 0, FX_SEEK_END);

    case ST_LOAD_SEEK_SET:
        return fx_sdk_file_seek(&st.client, api, st.builtins[BI_FILES], st.file_handle, 0, FX_SEEK_SET);

    case ST_LOAD_READ: {
        uint32_t rem_file = BW_BODY_BYTES - st.file_done;
        uint32_t rem_chunk = BW_CHUNK_BYTES - st.chunk_filled;
        uint32_t want = rem_file < rem_chunk ? rem_file : rem_chunk;
        if (want > BW_READ_STEP) want = BW_READ_STEP;
        FxFileRequest req;
        zero_bytes(&req, (uint32_t)sizeof(req));
        req.handle = st.file_handle;
        req.bytes = want;
        return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_FILES],
                               FX_FILE_READ, 0u, &req, (uint32_t)sizeof(req));
    }

    case ST_LOAD_MEM_WRITE:
        return mem_write_chunk(api, st.chunk_filled, st.read_tmp, st.last_read_len);

    case ST_LOAD_COPY_DRAM:
        return call_memcpy(api, st.dst744_body + (uint64_t)st.chunk_dst_off,
                           st.native_buf, st.chunk_filled);

    case ST_LOAD_CLEAN_DRAM:
        return machine_clean(api, st.dst744_body + (uint64_t)st.chunk_dst_off, st.chunk_filled);

    case ST_LOAD_BARRIER:
        return machine_barrier(api);

    case ST_LOAD_CLOSE: {
        FxFileRequest req;
        zero_bytes(&req, (uint32_t)sizeof(req));
        req.handle = st.file_handle;
        return fx_sdk_platform(&st.client, api, FX_BIND_CALL, st.builtins[BI_FILES],
                               FX_FILE_CLOSE, 0u, &req, (uint32_t)sizeof(req));
    }

    case ST_RESTORE_COPY_DRAM: {
        uint32_t rem = BW_BODY_BYTES - st.restore_off;
        uint32_t step = rem > BW_CHUNK_BYTES ? BW_CHUNK_BYTES : rem;
        return call_memcpy(api, st.dst744_body + (uint64_t)st.restore_off,
                           ROM_744 + (uint64_t)BW_HDR_BYTES + (uint64_t)st.restore_off, step);
    }

    case ST_RESTORE_CLEAN_DRAM: {
        uint32_t rem = BW_BODY_BYTES - st.restore_off;
        uint32_t step = rem > BW_CHUNK_BYTES ? BW_CHUNK_BYTES : rem;
        return machine_clean(api, st.dst744_body + (uint64_t)st.restore_off, step);
    }

    case ST_RESTORE_BARRIER:
        return machine_barrier(api);

    case ST_ICON_READ_ROOT:
        return machine_read(api, ADDR_ICON_ROOT, 8u);

    case ST_ICON_READ_COUNT:
        return machine_read(api, ADDR_ICON_COUNT, 4u);

    case ST_ICON_ALLOC:
        return fx_sdk_memory_allocate(&st.client, api, st.builtins[BI_MEMORY], ICON_BUF_ALLOC, 1u);

    case ST_ICON_COPY_TBL: {
        uint32_t rem = st.icon_tbl_bytes - st.icon_copy_off;
        uint32_t step = rem > BW_CHUNK_BYTES ? BW_CHUNK_BYTES : rem;
        return call_memcpy(api, st.icon_native_buf + (uint64_t)st.icon_copy_off,
                           st.orig_icon_root + (uint64_t)st.icon_copy_off, step);
    }

    case ST_ICON_WRITE_PNG: {
        const BwIconSpec *sp = &bw_icon_specs[st.icon_idx];
        return mem_write_icon(api, ICON_PNG_BASE + sp->off, sp->data, sp->len);
    }

    case ST_ICON_PATCH_ENTRY: {
        const BwIconSpec *sp = &bw_icon_specs[st.icon_idx];
        struct { uint32_t kind, len, r0, r1; uint64_t ptr; } ent = {
            .kind = 0x100u,
            .len = sp->len,
            .r0 = 0u,
            .r1 = 0u,
            .ptr = st.icon_native_buf + (uint64_t)ICON_PNG_BASE + (uint64_t)sp->off
        };
        return mem_write_icon(api, sp->id * ICON_ENTRY_BYTES, (const uint8_t *)&ent, (uint32_t)sizeof(ent));
    }

    case ST_ICON_CLEAN:
        return machine_clean(api, st.icon_native_buf, ICON_PNG_BASE + BW_ICON_PNG_TOTAL_BYTES);

    case ST_ICON_SET_BW:
        return machine_write(api, ADDR_ICON_ROOT, 8u, st.icon_native_buf);

    case ST_ICON_BARRIER:
        return machine_barrier(api);

    case ST_ICON_RESTORE_ROOT:
        return machine_write(api, ADDR_ICON_ROOT, 8u, st.orig_icon_root);

    case ST_ICON_RESTORE_BARRIER:
        return machine_barrier(api);

    case ST_ICACHE_HEAD:
        return machine_read(api, icache_list_addr(st.icache_list_idx), 8u);

    case ST_ICACHE_COUNT:
        return machine_read(api, icache_list_addr(st.icache_list_idx) + 0x10u, 4u);

    case ST_ICACHE_NODE_NEXT:
        return machine_read(api, st.icache_node + 0x08u, 8u);

    case ST_ICACHE_NODE_ELEM:
        return machine_read(api, st.icache_node + 0x10u, 8u);

    case ST_ICACHE_ELEM_ID:
        return machine_read(api, st.icache_elem, 4u);

    case ST_ICACHE_ZAP:
        return machine_write(api, st.icache_elem, 4u, UINT64_C(0xffffffff));

    case ST_ICACHE_BARRIER:
        return machine_barrier(api);

    case ST_HUD_READ_ELEMS:
        return machine_read(api, ADDR_HUD_PAGE3 + 0x08u, 8u);

    case ST_HUD_READ_WIDGET:
        return machine_read(api, st.hud_elems_ptr + (uint64_t)st.hud_elem_idx * 0x50u + 0x40u, 8u);

    case ST_HUD_READ_ID:
        return machine_read(api, st.hud_widget + 0x08u, 4u);

    case ST_HUD_WRITE_DIRTY:
        return machine_write(api, st.hud_widget + 0x3cu, 1u, 1u);

    case ST_HUD_READ_PARENT:
        return machine_read(api, st.hud_widget + 0x40u, 8u);

    case ST_HUD_WRITE_PARENT:
        return machine_write(api, st.hud_parent + 0x3cu, 1u, 1u);

    case ST_HUD_BARRIER:
        return machine_barrier(api);

    default:
        return FX_STATE;
    }
}

int fenestra_module_entry(const FxModuleServices *base) {
    if (!base || base->bytes != sizeof(FxServiceModule)) return 1;
    const FxServiceModule *api = (const FxServiceModule *)base;
    if (api->service_abi != FX_SERVICE_ABI || !api->exchange) return 2;

    if (st.client.pending) {
        FxServiceReply reply;
        FxResult taken = fx_sdk_take(&st.client, api, &reply);
        if (taken == FX_BUSY) return 0;
        if (taken != FX_OK) return 3;
        if (handle_reply(api, &reply) != FX_OK) return 4;
    }

    FxResult result = submit_next(api);
    return (result == FX_OK || result == FX_BUSY) ? 0 : 5;
}